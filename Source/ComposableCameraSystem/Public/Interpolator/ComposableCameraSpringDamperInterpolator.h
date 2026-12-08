// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraInterpolatorBase.h"
#include "ComposableCameraSpringDamperInterpolator.generated.h"

template <typename ValueType>
struct TSpringDamperInterpolatorTraits
{
	using IntermediateValueType = ValueType;
	
	static TValueTypeWrapper<ValueType>& ConvertTo(TValueTypeWrapper<ValueType>& WrappedValue)
	{
		return WrappedValue;
	}

	static TValueTypeWrapper<ValueType>& ConvertFrom(TValueTypeWrapper<ValueType>& WrappedValue)
	{
		return WrappedValue;
	}
};

template <>
struct TSpringDamperInterpolatorTraits<FRotator>
{
	using IntermediateValueType = FVector;
	
	static TValueTypeWrapper<FVector> ConvertTo(TValueTypeWrapper<FRotator>& WrappedValue)
	{
		FVector IntermediateValue { WrappedValue.Value.Pitch, WrappedValue.Value.Yaw, WrappedValue.Value.Roll };
		return IntermediateValue;
	}

	static TValueTypeWrapper<FRotator> ConvertFrom(TValueTypeWrapper<FVector>& WrappedValue)
	{
		FRotator IntermediateValue { WrappedValue.Value[0], WrappedValue.Value[1], WrappedValue.Value[2] };
		return IntermediateValue;
	}
};

/**
 * Spring damper interpolator. 
 */
UCLASS(BlueprintType, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraSpringDamperInterpolator
	: public UComposableCameraInterpolatorBase
{
	GENERATED_BODY()

	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_INTERPOLATOR()

public:
	/** Controls the frequency of oscillation and the speed of decay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interpolator", Meta = (ClampMin = "0.0001"))
	float Frequency{ 3.1415926 };

	/** Controls whether the spring is undamped (=0), underdamped (<1), critically damped (=1), or overdamped (>1). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Interpolator", Meta = (ClampMin = "0"))
	float DampRatio{ 1.0 };
};

template <typename ValueType>
class TSpringDamperInterpolator
	: public TCameraInterpolator<TValueTypeWrapper<ValueType>>
{
public:
	TSpringDamperInterpolator(const UComposableCameraSpringDamperInterpolator* Interpolator)
		: TCameraInterpolator<TValueTypeWrapper<ValueType>>()
		, SpringDamperInterpolator(Interpolator)
		, Frequency(Interpolator ? Interpolator->Frequency : 3.1415926f)
		, DampRatio(Interpolator ? Interpolator->DampRatio : 1.0f)
	{}

	using ConstValueType = typename TCameraInterpolator<TValueTypeWrapper<ValueType>>::ConstValueType;
	using WrappedValueType = typename TCameraInterpolator<TValueTypeWrapper<ValueType>>::WrappedValueType;
	using IntermediateValueType = typename TSpringDamperInterpolatorTraits<ValueType>::IntermediateValueType;
	using WrappedIntermediateValueType = TValueTypeWrapper<IntermediateValueType>;
	
	virtual ValueType Run(const float DeltaTime) override
	{
		if (const UComposableCameraSpringDamperInterpolator* Interp = SpringDamperInterpolator.Get())
		{
			Frequency = Interp->Frequency;
			DampRatio = Interp->DampRatio;
		}
		if (!FMath::IsFinite(DeltaTime) || DeltaTime <= UE_KINDA_SMALL_NUMBER
			|| !FMath::IsFinite(Frequency) || Frequency <= UE_KINDA_SMALL_NUMBER)
		{
			return this->CurrentValue.Value;
		}
		const float ClampedDampRatio = FMath::IsFinite(DampRatio) ? FMath::Max(0.f, DampRatio) : 1.f;

		WrappedValueType StartValue = this->TargetValue - this->CurrentValue;
		WrappedIntermediateValueType Value = TSpringDamperInterpolatorTraits<ValueType>::ConvertTo(StartValue);
		WrappedIntermediateValueType Output;
		
		// Critically damped (includes near-critical band to guarantee velocity continuity without 1e-5f bias)
		if (FMath::Abs(ClampedDampRatio - 1.0f) <= 1e-3f)
		{
			const float Exp = FMath::Exp(-Frequency * DeltaTime);
			WrappedIntermediateValueType Inner = Velocity + Frequency * Value;
			WrappedIntermediateValueType XCoefficient = Value + Inner * DeltaTime;
			WrappedIntermediateValueType X = XCoefficient * Exp;
			WrappedIntermediateValueType VCoefficient = Velocity - Inner * Frequency * DeltaTime;
			Velocity = VCoefficient * Exp;
			Output = Value.Value - X.Value;
		}
		// Underdamped
		else if (ClampedDampRatio < 1.0f && ClampedDampRatio > 1e-4f)
		{
			const float SqrtOfOneMinusSquare = FMath::Sqrt(1.0f - ClampedDampRatio * ClampedDampRatio);
			const float OmegaDotSqrt = Frequency * SqrtOfOneMinusSquare;
			const float Inner = OmegaDotSqrt * DeltaTime;
			const float OmegaDotZeta = Frequency * ClampedDampRatio;
			const float Cosine = FMath::Cos(Inner);
			const float Sine = FMath::Sin(Inner);

			const float Decay = FMath::Exp(-OmegaDotZeta * DeltaTime);
			WrappedIntermediateValueType C1 = Value;
			WrappedIntermediateValueType C2 = (Velocity + OmegaDotZeta * Value) / OmegaDotSqrt;
			WrappedIntermediateValueType X = C1 * Decay * Cosine + C2 * Decay * Sine;
			Velocity = -OmegaDotZeta * X + (Velocity + OmegaDotZeta * Value) * Decay * Cosine - Value * OmegaDotSqrt * Decay * Sine;
			Output = Value.Value - X.Value;
		}
		// Overdamped
		else if (ClampedDampRatio > 1.0f)
		{
			const float SqrtOfSquareMinusOne = FMath::Sqrt(ClampedDampRatio * ClampedDampRatio - 1.0f);
			const float ZetaPlusSqrt = ClampedDampRatio + SqrtOfSquareMinusOne;
			const float ZetaMinusSqrt = ClampedDampRatio - SqrtOfSquareMinusOne;
			const float NegOmegaDotPlus = -Frequency * ZetaPlusSqrt;
			const float NegOmegaDotMinus = -Frequency * ZetaMinusSqrt;

			WrappedIntermediateValueType C1 = (Velocity * (-1.0 / Frequency) - ZetaMinusSqrt * Value) / (2.0 * SqrtOfSquareMinusOne);
			WrappedIntermediateValueType C2 = Value - C1;
			WrappedIntermediateValueType T1 = C1 * FMath::Exp(DeltaTime * NegOmegaDotPlus);
			WrappedIntermediateValueType T2 = C2 * FMath::Exp(DeltaTime * NegOmegaDotMinus);
			WrappedIntermediateValueType X = T1 + T2;
			Velocity = NegOmegaDotPlus * T1 + NegOmegaDotMinus * T2;
			Output = Value.Value - X.Value;
		}
		// Undamped
		else
		{
			const float Cosine = FMath::Cos(Frequency * DeltaTime);
			const float Sine = FMath::Sin(Frequency * DeltaTime);
			WrappedIntermediateValueType X = (Velocity / Frequency) * Sine + Value * Cosine;
			Velocity = Velocity * Cosine - Frequency * Value * Sine;
			Output = Value.Value - X.Value;
		}

		return TSpringDamperInterpolatorTraits<ValueType>::ConvertFrom(Output).Value + this->CurrentValue.Value;
	}

	void ResetVelocity()
	{
		Velocity = WrappedIntermediateValueType{};
	}

	virtual void ResetState() override
	{
		ResetVelocity();
	}

protected:
	virtual void OnReset(ConstValueType OldCurrentValue, ConstValueType OldTargetValue, ConstValueType NewCurrentValue, ConstValueType NewTargetValue) override
	{}
	
private:
	TWeakObjectPtr<const UComposableCameraSpringDamperInterpolator> SpringDamperInterpolator;
	float Frequency;
	float DampRatio;

	WrappedIntermediateValueType Velocity {}; 
};