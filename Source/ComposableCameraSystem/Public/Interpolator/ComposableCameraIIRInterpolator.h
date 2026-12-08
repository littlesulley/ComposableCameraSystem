// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "ComposableCameraIIRInterpolator.generated.h"

template <typename ValueType>
struct TIIRInterpolatorTraits {};

template <>
struct TIIRInterpolatorTraits<double>
{
	static double InterpTo(double CurrentValue, double TargetValue, float DeltaTime, double Speed)
	{
		return FMath::FInterpTo(CurrentValue, TargetValue, DeltaTime, Speed);
	}
};

template <>
struct TIIRInterpolatorTraits<FVector3d>
{
	static FVector3d InterpTo(const FVector3d& CurrentValue, const FVector3d& TargetValue, float DeltaTime, double Speed)
	{
		return FMath::VInterpTo(CurrentValue, TargetValue, DeltaTime, Speed);
	}
};

template <>
struct TIIRInterpolatorTraits<FRotator>
{
	static FRotator InterpTo(const FRotator& CurrentValue, const FRotator& TargetValue, float DeltaTime, double Speed)
	{
		return FMath::RInterpTo(CurrentValue, TargetValue, DeltaTime, Speed);
	}
};

/**
 * IIR interpolator.
 */
UCLASS(BlueprintType, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraIIRInterpolator
	: public UComposableCameraInterpolatorBase
{
	GENERATED_BODY()

	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_INTERPOLATOR()

public:
	UPROPERTY(EditAnywhere, BlueprintReadOnly,  Category = "Interpolator")
	float Speed = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadOnly,  Category = "Interpolator")
	bool bUseFixedStep = true;
};

template <typename ValueType>
class TIIRInterpolator : public TCameraInterpolator<TValueTypeWrapper<ValueType>>
{
public:
	TIIRInterpolator(const UComposableCameraIIRInterpolator* Interpolator)
		: TCameraInterpolator<TValueTypeWrapper<ValueType>>()
		, IIRInterpolator(Interpolator)
		, Speed(Interpolator ? Interpolator->Speed : 1.f)
		, bUseFixedStep(Interpolator ? Interpolator->bUseFixedStep : false)
	{}

	TIIRInterpolator(const float InSpeed, const bool InUseFixedStep)
		: TCameraInterpolator<TValueTypeWrapper<ValueType>>()
		, IIRInterpolator(nullptr)
		, Speed(InSpeed)
		, bUseFixedStep(InUseFixedStep)
	{}

	using ConstValueType = typename TCameraInterpolator<TValueTypeWrapper<ValueType>>::ConstValueType;
	using WrappedValueType = typename TCameraInterpolator<TValueTypeWrapper<ValueType>>::WrappedValueType;
	
	virtual ValueType Run(const float DeltaTime) override
	{
		if (const UComposableCameraIIRInterpolator* Interp = IIRInterpolator.Get())
		{
			Speed = Interp->Speed;
			bUseFixedStep = Interp->bUseFixedStep;
		}
		if (!FMath::IsFinite(DeltaTime) || DeltaTime <= KINDA_SMALL_NUMBER)
		{
			LastTargetValue = this->TargetValue;
			bHasLastTarget = true;
			return (this->CurrentValue).Value;
		}
		
		if (bUseFixedStep)
		{
			float RemainingTime = DeltaTime;
			const float EffectiveStepLimit = FMath::Max(MaxSubstepTime, RemainingTime / static_cast<float>(MaxSubsteps));
			const WrappedValueType StartTarget = bHasLastTarget ? LastTargetValue : this->TargetValue;
			const WrappedValueType LastTargetToTargetValue = this->TargetValue - StartTarget;
			const WrappedValueType EquilibriumStepRate = LastTargetToTargetValue * (1.f / RemainingTime);
			WrappedValueType LerpedTargetValue = StartTarget;

			int32 StepCount = 0;
			while (RemainingTime > KINDA_SMALL_NUMBER && StepCount < MaxSubsteps)
			{
				++StepCount;
				const float StepTime = (StepCount == MaxSubsteps)
					? RemainingTime
					: FMath::Min(EffectiveStepLimit, RemainingTime);

				LerpedTargetValue = EquilibriumStepRate * StepTime + LerpedTargetValue;
				RemainingTime -= StepTime;
				this->CurrentValue = RunSubstep(LerpedTargetValue.Value, StepTime);
			}

			LastTargetValue = this->TargetValue;
			bHasLastTarget = true;
		}
		else
		{
			this->CurrentValue = RunSubstep((this->TargetValue).Value, DeltaTime);
			LastTargetValue = this->TargetValue;
			bHasLastTarget = true;
		}

		return (this->CurrentValue).Value;
	}

	virtual void ResetState() override
	{
		bHasLastTarget = false;
	}
	
protected:
	virtual void OnReset(ConstValueType OldCurrentValue, ConstValueType OldTargetValue, ConstValueType NewCurrentValue, ConstValueType NewTargetValue) override
	{
		if (!bHasLastTarget)
		{
			LastTargetValue = NewTargetValue;
			bHasLastTarget = true;
		}
		else
		{
			LastTargetValue = OldTargetValue;
		}
	}

	ValueType RunSubstep(ValueType SubstepTargetValue, float DeltaTime)
	{
		return TIIRInterpolatorTraits<ValueType>::InterpTo((this->CurrentValue).Value, SubstepTargetValue, DeltaTime, Speed);
	}

private:
	static constexpr float MaxSubstepTime = 1.f / 120.f;
	static constexpr int32 MaxSubsteps = 64;

	TWeakObjectPtr<const UComposableCameraIIRInterpolator> IIRInterpolator;
	float Speed = 1.f;
	bool bUseFixedStep = false;
	bool bHasLastTarget = false;

	WrappedValueType LastTargetValue {};
};
