// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraTransitionBase.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "Curves/CurveFloat.h"
#include "Math/ComposableCameraMath.h"
#include <type_traits>
#include <utility>
#include "ComposableCameraInertializedTransition.generated.h"

template <size_t Order, typename ElementType>
class ComposableCameraPolynomial
{
public:
	template <class... CoefficientTypes>
	ComposableCameraPolynomial(CoefficientTypes&&... coefficients)
	{
		Coefficients = TStaticArray<ElementType, Order + 1>(coefficients...);
	}

	ElementType Evaluate(float TimeStamp)
	{
		ElementType Result = ElementType { 0.0f };
		for (auto index = 0; index < Order + 1; ++index)
		{
			Result = Result * TimeStamp + Coefficients[index]; 
		}
		return Result;
	}
	
private:
	TStaticArray<ElementType, Order + 1> Coefficients;
};

template <typename DataType, typename ConcreteInertializerType>
struct ComposableCameraInitializer
{
	static_assert(std::is_constructible_v<
		ConcreteInertializerType,
		const FComposableCameraPose&,
		const FComposableCameraPose&,
		const FComposableCameraPose&,
		float,
		float>,
		"ConcreteInertializerType must be constructible from camera poses and blend timing.");

	static_assert(std::is_convertible_v<
		decltype(std::declval<ConcreteInertializerType&>().Evaluate(0.0f, std::declval<DataType>())),
		DataType>,
		"ConcreteInertializerType::Evaluate(TimeStamp, DataType) must return DataType.");

	static_assert(std::is_convertible_v<
		decltype(std::declval<ConcreteInertializerType&>().Evaluate(0.0f, std::declval<DataType>(), 0.0f, 0.0f)),
		DataType>,
		"ConcreteInertializerType::Evaluate(TimeStamp, DataType, BlendCurveValue, BlendWeight) must return DataType.");

	ComposableCameraInitializer()
		: ConcreteInertializer{}
	{ }
	ComposableCameraInitializer(
		const FComposableCameraPose& LastSourceCameraPose,
		const FComposableCameraPose& ThisSourceCameraPose,
		const FComposableCameraPose& ThisTargetCameraPose,
		float BlendTime,
		float DeltaTime)
		: ConcreteInertializer(LastSourceCameraPose, ThisSourceCameraPose, ThisTargetCameraPose, BlendTime, DeltaTime)
	{ }

	DataType Evaluate(float TimeStamp, DataType TargetData)
	{
		return ConcreteInertializer.Evaluate(TimeStamp, TargetData);
	}

	DataType Evaluate(float TimeStamp, DataType TargetData, float BlendPct, UCurveFloat* Curve, float CurveWeight, float CurveShape)
	{
		auto [BlendCurveValue, BlendWeight] = GetBlendCurveValue(BlendPct, Curve, CurveWeight, CurveShape);
		return ConcreteInertializer.Evaluate(TimeStamp, TargetData, BlendCurveValue, BlendWeight);
	}

private:
	ConcreteInertializerType ConcreteInertializer;

	static std::pair<float, float> GetBlendCurveValue(float BlendPct, UCurveFloat* Curve, float CurveWeight, float CurveShape)
	{
		if (!Curve)
		{
			return { 0.f, 0.f };
		}
		const float CurveValue = Curve->GetFloatValue(BlendPct);
		float Weight = 0.f;

		if (BlendPct > 0.5f)
		{
			BlendPct = 1.0f - BlendPct;
		}
		BlendPct = FMath::Clamp(BlendPct * 2.0f, 0.0f, 1.0f);
		const float BlendPoly = FMath::Pow(BlendPct, 4) * (35.f - 84.f * BlendPct + 70.f * FMath::Pow(BlendPct, 2) - 20.f * FMath::Pow(BlendPct, 3));
		if (FMath::Abs(CurveShape) <= UE_KINDA_SMALL_NUMBER || CurveShape <= -1.0f + UE_KINDA_SMALL_NUMBER)
		{
			Weight = CurveWeight * BlendPoly;
		}
		else
		{
			const float Denom = FMath::Loge(1.0f + CurveShape);
			Weight = (FMath::Abs(Denom) > UE_KINDA_SMALL_NUMBER)
				? (CurveWeight * FMath::Loge(FMath::Max(UE_KINDA_SMALL_NUMBER, 1.0f + BlendPoly * CurveShape)) / Denom)
				: (CurveWeight * BlendPoly);
		}

		return { CurveValue, Weight };
	}
};

struct ComposableCameraIndependentPositionalInertializer
{
public:
	ComposableCameraIndependentPositionalInertializer() = default;
	ComposableCameraIndependentPositionalInertializer(const ComposableCameraIndependentPositionalInertializer&) = default;
	ComposableCameraIndependentPositionalInertializer(ComposableCameraIndependentPositionalInertializer&&) = default;
	ComposableCameraIndependentPositionalInertializer& operator=(const ComposableCameraIndependentPositionalInertializer&) = default;
	ComposableCameraIndependentPositionalInertializer& operator=(ComposableCameraIndependentPositionalInertializer&&) = default;
	
	ComposableCameraIndependentPositionalInertializer(
		const FComposableCameraPose& LastSourceCameraPose,
		const FComposableCameraPose& ThisSourceCameraPose,
		const FComposableCameraPose& ThisTargetCameraPose,
		float BlendTime,
		float DeltaTime)
	{
		const FVector LastSourceCameraPosition = LastSourceCameraPose.Position;
		const FVector ThisSourceCameraPosition = ThisSourceCameraPose.Position;
		const FVector ThisTargetCameraPosition = ThisTargetCameraPose.Position;

		const FVector InitialDirection = ThisSourceCameraPosition - ThisTargetCameraPosition;
		_InitialDirection = InitialDirection;

		if (BlendTime <= UE_KINDA_SMALL_NUMBER)
		{
			Poly = ComposableCameraPolynomial<5, FVector>{
				FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector,
				FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
			return;
		}

		const FVector InitialVelocity = (DeltaTime > UE_KINDA_SMALL_NUMBER)
			? ((ThisSourceCameraPosition - LastSourceCameraPosition) / DeltaTime)
			: FVector::ZeroVector;

		const FVector PositionInitialAcceleration = (-8.0 * InitialVelocity * BlendTime - 20.0 * InitialDirection) / (BlendTime * BlendTime);
		const FVector PositionA = -(PositionInitialAcceleration * BlendTime * BlendTime + 6.0 * InitialVelocity * BlendTime + 12.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 5.0));
		const FVector PositionB = (3.0 * PositionInitialAcceleration * BlendTime * BlendTime + 16.0 * InitialVelocity * BlendTime + 30.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 4.0));
		const FVector PositionC = -(3.0 * PositionInitialAcceleration * BlendTime * BlendTime + 12.0 * InitialVelocity * BlendTime + 20.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 3.0));
		const FVector PositionD = PositionInitialAcceleration / 2.0;
		const FVector PositionE = InitialVelocity;
		const FVector PositionF = InitialDirection;
		Poly = ComposableCameraPolynomial<5, FVector>{PositionA, PositionB, PositionC, PositionD, PositionE, PositionF};
	}

	FVector Evaluate(float BlendDuration, FVector TargetLocation)
	{
		FVector NewPosition = Poly.Evaluate(BlendDuration);
		return NewPosition + TargetLocation;
	}

	FVector Evaluate(float BlendDuration, FVector TargetLocation, float BlendCurveValue, float BlendWeight)
	{
		FVector NewPosition = Poly.Evaluate(BlendDuration);
		NewPosition = (1.f - BlendWeight) * NewPosition + BlendWeight * (BlendCurveValue * _InitialDirection);
		return NewPosition + TargetLocation;
	}

private:
	FVector _InitialDirection;
	ComposableCameraPolynomial<5, FVector> Poly;
};

struct ComposableCameraRotationalInertializer
{
public:
	ComposableCameraRotationalInertializer() = default;
	ComposableCameraRotationalInertializer(const ComposableCameraRotationalInertializer&) = default;
	ComposableCameraRotationalInertializer(ComposableCameraRotationalInertializer&&) = default;
	ComposableCameraRotationalInertializer& operator=(const ComposableCameraRotationalInertializer&) = default;
	ComposableCameraRotationalInertializer& operator=(ComposableCameraRotationalInertializer&&) = default;
	
	ComposableCameraRotationalInertializer(
		const FComposableCameraPose& LastSourceCameraPose,
		const FComposableCameraPose& ThisSourceCameraPose,
		const FComposableCameraPose& ThisTargetCameraPose,
		float BlendTime,
		float DeltaTime)
	{
		const FRotator LastSourceCameraRotation = LastSourceCameraPose.Rotation;
		const FRotator ThisSourceCameraRotation = ThisSourceCameraPose.Rotation;
		const FRotator ThisTargetCameraRotation = ThisTargetCameraPose.Rotation;

		const FVector InitialDirection(
			FRotator::NormalizeAxis(ThisSourceCameraRotation.Yaw - ThisTargetCameraRotation.Yaw),
			FRotator::NormalizeAxis(ThisSourceCameraRotation.Pitch - ThisTargetCameraRotation.Pitch),
			FRotator::NormalizeAxis(ThisSourceCameraRotation.Roll - ThisTargetCameraRotation.Roll));
		_InitialDirection = InitialDirection;

		if (BlendTime <= UE_KINDA_SMALL_NUMBER)
		{
			Poly = ComposableCameraPolynomial<5, FVector>{
				FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector,
				FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector };
			return;
		}

		const FVector InitialVelocity = (DeltaTime > UE_KINDA_SMALL_NUMBER)
			? (FVector(
				FRotator::NormalizeAxis(ThisSourceCameraRotation.Yaw - LastSourceCameraRotation.Yaw),
				FRotator::NormalizeAxis(ThisSourceCameraRotation.Pitch - LastSourceCameraRotation.Pitch),
				FRotator::NormalizeAxis(ThisSourceCameraRotation.Roll - LastSourceCameraRotation.Roll)) / DeltaTime)
			: FVector::ZeroVector;

		const FVector RotInitialAcceleration = (-8.0 * InitialVelocity * BlendTime - 20.0 * InitialDirection) / (BlendTime * BlendTime);
		const FVector RotA = -(RotInitialAcceleration * BlendTime * BlendTime + 6.0 * InitialVelocity * BlendTime + 12.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 5.0));
		const FVector RotB = (3.0 * RotInitialAcceleration * BlendTime * BlendTime + 16.0 * InitialVelocity * BlendTime + 30.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 4.0));
		const FVector RotC = -(3.0 * RotInitialAcceleration * BlendTime * BlendTime + 12.0 * InitialVelocity * BlendTime + 20.0 * InitialDirection) / (2.0 * FMath::Pow(BlendTime, 3.0));
		const FVector RotD = RotInitialAcceleration / 2.0;
		const FVector RotE = InitialVelocity;
		const FVector RotF = InitialDirection;
		Poly = ComposableCameraPolynomial<5, FVector>{RotA, RotB, RotC, RotD, RotE, RotF};
	}

	FRotator Evaluate(float BlendDuration, FRotator TargetRotation)
	{
		FVector NewRot = Poly.Evaluate(BlendDuration) + FVector(TargetRotation.Yaw, TargetRotation.Pitch, TargetRotation.Roll);
		return FRotator(NewRot.Y, NewRot.X, NewRot.Z);
	}

	FRotator Evaluate(float BlendDuration, FRotator TargetRotation, float BlendCurveValue, float BlendWeight)
	{
		FVector NewRot = Poly.Evaluate(BlendDuration);
		NewRot = (1.f - BlendWeight) * NewRot + BlendWeight * (BlendCurveValue * _InitialDirection);
		NewRot += FVector(TargetRotation.Yaw, TargetRotation.Pitch, TargetRotation.Roll);
		return FRotator(NewRot.Y, NewRot.X, NewRot.Z);
	}

private:
	FVector _InitialDirection;
	ComposableCameraPolynomial<5, FVector> Poly;
};

/**
 * Inertialized transition.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraInertializedTransition : public UComposableCameraTransitionBase
{
	GENERATED_BODY()

public:
	virtual bool HasNativeTransitionEvaluator() const override { return GetClass() == StaticClass(); }
	virtual TSharedPtr<FComposableCameraTransitionEvaluator> BuildTransitionEvaluator(
		UObject* ContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* OwningPCM = nullptr,
		bool bCloneLegacyUObject = true) const override;

	virtual void OnBeginPlay_Implementation(float DeltaTime, const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose) override;
	virtual FComposableCameraPose OnEvaluate_Implementation(float DeltaTime, const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose) override;
	virtual void CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const override;

#if !UE_BUILD_SHIPPING
	// Gated on `CCS.Debug.Viewport.Transitions.Inertialized`. Pure standard
	// visualization. The inertialized path deviates substantially from
	// the white lerp baseline, which is exactly the point of watching it.
	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

public:
	// Whether to use automatic transition time. If true, will compute the transition time according to MaxAcceleration, else, will use TransitionTime.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	bool bAutoTransitionTime { false };

	// Maximum acceleration during transition to determine the actual transition time.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition", meta = (EditCondition = "bAutoTransitionTime == true"))
	float MaxAcceleration { 100.f };

	// Additive curve used to change the "shape" of transition. Must be normalized into [0,1] for both x-axis and y-axis and f(0)=1, f(1)=0. 
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	TObjectPtr<UCurveFloat> AdditiveCurve { nullptr };

	// Weight controlling the overall contribution of AdditiveCurve.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition", meta = (EditCondition = "AdditiveCurve != nullptr"))
	float AdditiveCurveWeight { 0.5f };

	// Factor controlling the contribution of AdditiveCurve to the transition shape.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition", meta = (EditCondition = "AdditiveCurve != nullptr"))
	float AdditiveCurveShape { 10.f };
	
private:
	ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer> RotationalInertializer;
	ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer> PositionalInertializer;

	float GetActualBlendTime(float DeltaTime, const FComposableCameraPose& LastSourceCameraPose, const FComposableCameraPose& ThisSourceCameraPose, const FComposableCameraPose& CurrentTargetPose);

#if !UE_BUILD_SHIPPING
private:
	// 33 polynomial offsets (t = 0/32, 1/32, ..., 32/32) precomputed at
	// OnBeginPlay. They encode "position relative to target". The real
	// runtime formula is `Poly.Evaluate(blendDuration) + CurrentTarget`, so
	// the offset alone is target-independent and therefore safe to cache
	// once. DrawTransitionDebug adds `LastDebugTarget.Position` at draw
	// time to produce the final path in world space.
	//
	// Caching offsets (not full positions) means a moving target pose
	// during the transition is reflected correctly without re-sampling.
	TArray<FVector> DebugPathOffsets;
#endif
};

/**
 * Zero-UObject runtime evaluator for UComposableCameraInertializedTransition.
 * Also embedded directly by value inside FPathGuidedTransitionEvaluator for Enter/Exit rail blends.
 */
class COMPOSABLECAMERASYSTEM_API FComposableCameraInertializedTransitionEvaluator final
	: public FComposableCameraTransitionEvaluator
{
public:
	FComposableCameraInertializedTransitionEvaluator(
		const UComposableCameraInertializedTransition* InTemplate = nullptr,
		UObject* InContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* InOwningPCM = nullptr);

	virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override;
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;

#if !UE_BUILD_SHIPPING
	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

protected:
	virtual void OnBeginPlay(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose) override;

	virtual void OnEvaluate(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		FComposableCameraPose& OutPose) override;

private:
	float ComputeActualBlendTime(
		float InDeltaTime,
		const FComposableCameraPose& LastSourceCameraPose,
		const FComposableCameraPose& ThisSourceCameraPose,
		const FComposableCameraPose& CurrentTargetPose) const;

private:
	bool bAutoTransitionTime = false;
	float MaxAcceleration = 100.f;
	TObjectPtr<UCurveFloat> AdditiveCurve = nullptr;
	float AdditiveCurveWeight = 0.5f;
	float AdditiveCurveShape = 10.f;

	mutable ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer> RotationalInertializer;
	mutable ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer> PositionalInertializer;

#if !UE_BUILD_SHIPPING
	TArray<FVector, TInlineAllocator<33>> DebugPathOffsets;
#endif
};
