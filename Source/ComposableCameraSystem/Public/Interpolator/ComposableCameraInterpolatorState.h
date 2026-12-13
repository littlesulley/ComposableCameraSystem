// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "Interpolator/ComposableCameraSimpleSpringInterpolator.h"
#include "Interpolator/ComposableCameraSpringDamperInterpolator.h"

/**
 * Runtime algorithm family for zero-heap, non-virtual inline interpolator states
 * embedded directly inside FComposableCameraNodeEvaluator Arena memory.
 */
enum class EComposableCameraInterpolatorKind : uint8
{
	None = 0,
	IIR,
	SimpleSpring,
	SpringDamper
};

template <>
struct TIIRInterpolatorTraits<FVector2D>
{
	static FVector2D InterpTo(const FVector2D& CurrentValue, const FVector2D& TargetValue, float DeltaTime, double Speed)
	{
		return FMath::Vector2DInterpTo(CurrentValue, TargetValue, DeltaTime, static_cast<float>(Speed));
	}
};

/**
 * Authored / pin-resolved tuning parameters for TCameraInterpolatorState.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraInterpolatorParams
{
	EComposableCameraInterpolatorKind Kind = EComposableCameraInterpolatorKind::None;
	/** Speed (IIR) or Frequency (SpringDamper). */
	float PrimaryRate = 1.f;
	/** DampTime (SimpleSpring) or DampRatio (SpringDamper). */
	float SecondaryParam = 1.f;
	/** Fixed-substep equilibrium integration flag (IIR). */
	bool bUseFixedStep = true;

	static FComposableCameraInterpolatorParams FromAsset(const UComposableCameraInterpolatorBase* Asset)
	{
		FComposableCameraInterpolatorParams Out;
		if (!Asset)
		{
			return Out;
		}
		if (const auto* IIR = Cast<UComposableCameraIIRInterpolator>(Asset))
		{
			Out.Kind = EComposableCameraInterpolatorKind::IIR;
			Out.PrimaryRate = IIR->Speed;
			Out.bUseFixedStep = IIR->bUseFixedStep;
		}
		else if (const auto* Simple = Cast<UComposableCameraSimpleSpringInterpolator>(Asset))
		{
			Out.Kind = EComposableCameraInterpolatorKind::SimpleSpring;
			Out.SecondaryParam = Simple->DampTime;
		}
		else if (const auto* Spring = Cast<UComposableCameraSpringDamperInterpolator>(Asset))
		{
			Out.Kind = EComposableCameraInterpolatorKind::SpringDamper;
			Out.PrimaryRate = Spring->Frequency;
			Out.SecondaryParam = Spring->DampRatio;
		}
		return Out;
	}

	bool IsActive() const
	{
		return Kind != EComposableCameraInterpolatorKind::None;
	}
};

/**
 * Zero-heap, non-virtual, Arena-embeddable interpolator state replacing
 * per-activation DuplicateObject(UComposableCameraInterpolatorBase) + MakeUnique<TCameraInterpolator>.
 *
 * Separates genuine world-space target tracking (`Run`) from per-frame residual
 * error damping (`DampDelta`) so fixed-step IIR substeps never synthesize a fake
 * backward target velocity when damping a shrinking error toward a stationary target.
 */
template <typename ValueType>
class TCameraInterpolatorState
{
public:
	using WrappedValueType = TValueTypeWrapper<ValueType>;
	using IntermediateValueType = typename TSpringDamperInterpolatorTraits<ValueType>::IntermediateValueType;
	using WrappedIntermediateValueType = TValueTypeWrapper<IntermediateValueType>;

	TCameraInterpolatorState() = default;

	explicit TCameraInterpolatorState(const UComposableCameraInterpolatorBase* Asset)
	{
		ConfigureFromAsset(Asset);
	}

	void ConfigureFromAsset(const UComposableCameraInterpolatorBase* Asset)
	{
		const FComposableCameraInterpolatorParams NewParams = FComposableCameraInterpolatorParams::FromAsset(Asset);
		if (NewParams.Kind != Params.Kind)
		{
			ResetState();
		}
		Params = NewParams;
	}

	void SetParams(const FComposableCameraInterpolatorParams& InParams)
	{
		if (InParams.Kind != Params.Kind)
		{
			ResetState();
		}
		Params = InParams;
	}

	const FComposableCameraInterpolatorParams& GetParams() const { return Params; }
	FComposableCameraInterpolatorParams& GetMutableParams() { return Params; }
	bool IsActive() const { return Params.IsActive(); }

	void ResetState()
	{
		bHasLastTarget = false;
		LastTargetValue = WrappedValueType{};
		Velocity = WrappedIntermediateValueType{};
	}

	/** Keep this camera's tuning. Only matching integrators can interpret the same history. */
	void CopyHistoryFrom(const TCameraInterpolatorState& Source)
	{
		if (Params.Kind == Source.Params.Kind)
		{
			bHasLastTarget = Source.bHasLastTarget;
			LastTargetValue = Source.LastTargetValue;
			Velocity = Source.Velocity;
		}
	}

	/** Shift tracked target reference by Offset when wrapping periodic domains (e.g. Spline loop [0, 1)) without losing velocity continuity. */
	void ShiftLastTarget(const ValueType& Offset)
	{
		if (bHasLastTarget)
		{
			LastTargetValue = LastTargetValue + WrappedValueType(Offset);
		}
	}

	/**
	 * Step from CurrentValue toward a genuine world/reference-space TargetValue.
	 * Fixed-step IIR estimates target velocity from (TargetValue - LastTargetValue) / DeltaTime.
	 */
	ValueType Run(const ValueType& CurrentValue, const ValueType& TargetValue, float DeltaTime)
	{
		if (!Params.IsActive())
		{
			return TargetValue;
		}

		switch (Params.Kind)
		{
		case EComposableCameraInterpolatorKind::IIR:
			return StepIIR(CurrentValue, TargetValue, DeltaTime, /*bTrackTargetVelocity=*/true);

		case EComposableCameraInterpolatorKind::SimpleSpring:
			if (!FMath::IsFinite(DeltaTime) || DeltaTime <= UE_KINDA_SMALL_NUMBER)
			{
				return CurrentValue;
			}
			return TSimpleSpringInterpolatorTraits<ValueType>::Damp(
				CurrentValue, TargetValue, DeltaTime, Params.SecondaryParam);

		case EComposableCameraInterpolatorKind::SpringDamper:
			return StepSpringDamper(CurrentValue, TargetValue, DeltaTime);

		default:
			return TargetValue;
		}
	}

	/**
	 * Step from zero toward RemainingDelta (returning the damped step to add to a stored state,
	 * or use `Current + DampDelta(Target - Current, dt)`).
	 * Fixed-step IIR substeps against a stationary target `RemainingDelta` without synthesizing
	 * backward equilibrium velocity from frame-to-frame error shrinkage.
	 */
	ValueType DampDelta(const ValueType& RemainingDelta, float DeltaTime)
	{
		const ValueType ZeroValue = WrappedValueType{}.Value;
		if (!Params.IsActive())
		{
			return RemainingDelta;
		}

		switch (Params.Kind)
		{
		case EComposableCameraInterpolatorKind::IIR:
			return StepIIR(ZeroValue, RemainingDelta, DeltaTime, /*bTrackTargetVelocity=*/false);

		case EComposableCameraInterpolatorKind::SimpleSpring:
			if (!FMath::IsFinite(DeltaTime) || DeltaTime <= UE_KINDA_SMALL_NUMBER)
			{
				return ZeroValue;
			}
			return TSimpleSpringInterpolatorTraits<ValueType>::Damp(
				ZeroValue, RemainingDelta, DeltaTime, Params.SecondaryParam);

		case EComposableCameraInterpolatorKind::SpringDamper:
			return StepSpringDamper(ZeroValue, RemainingDelta, DeltaTime);

		default:
			return RemainingDelta;
		}
	}

private:
	static constexpr float MaxSubstepTime = 1.f / 120.f;
	static constexpr int32 MaxSubsteps = 16;

	ValueType StepIIR(const ValueType& InCurrent, const ValueType& InTarget, float DeltaTime, bool bTrackTargetVelocity)
	{
		if (!FMath::IsFinite(DeltaTime) || DeltaTime <= UE_KINDA_SMALL_NUMBER)
		{
			if (bTrackTargetVelocity)
			{
				LastTargetValue = WrappedValueType(InTarget);
				bHasLastTarget = true;
			}
			return InCurrent;
		}

		const float Speed = Params.PrimaryRate;
		if (Speed <= 0.f)
		{
			// Note: UE's FInterpTo / VInterpTo / RInterpTo snaps immediately to Target when InterpSpeed <= 0.f.
			// Match existing TIIRInterpolator::RunSubstep semantics unless caller explicitly gated Speed.
			if (bTrackTargetVelocity)
			{
				LastTargetValue = WrappedValueType(InTarget);
				bHasLastTarget = true;
			}
			return TIIRInterpolatorTraits<ValueType>::InterpTo(InCurrent, InTarget, DeltaTime, Speed);
		}

		WrappedValueType WorkingCurrent(InCurrent);
		const WrappedValueType WrappedTarget(InTarget);

		if (Params.bUseFixedStep)
		{
			float RemainingTime = DeltaTime;
			const float EffectiveStepLimit = FMath::Max(MaxSubstepTime, RemainingTime / static_cast<float>(MaxSubsteps));

			const WrappedValueType StartTarget = (bTrackTargetVelocity && bHasLastTarget)
				? LastTargetValue
				: WrappedTarget;
			const WrappedValueType TargetDelta = WrappedTarget - StartTarget;
			const WrappedValueType EquilibriumStepRate = TargetDelta * (1.f / RemainingTime);
			WrappedValueType LerpedTarget = StartTarget;

			int32 StepCount = 0;
			while (RemainingTime > UE_KINDA_SMALL_NUMBER && StepCount < MaxSubsteps)
			{
				++StepCount;
				const float StepTime = (StepCount == MaxSubsteps)
					? RemainingTime
					: FMath::Min(EffectiveStepLimit, RemainingTime);

				LerpedTarget = EquilibriumStepRate * StepTime + LerpedTarget;
				RemainingTime -= StepTime;
				WorkingCurrent = WrappedValueType(
					TIIRInterpolatorTraits<ValueType>::InterpTo(WorkingCurrent.Value, LerpedTarget.Value, StepTime, Speed));
			}
		}
		else
		{
			WorkingCurrent = WrappedValueType(
				TIIRInterpolatorTraits<ValueType>::InterpTo(WorkingCurrent.Value, InTarget, DeltaTime, Speed));
		}

		if (bTrackTargetVelocity)
		{
			LastTargetValue = WrappedTarget;
			bHasLastTarget = true;
		}
		return WorkingCurrent.Value;
	}

	ValueType StepSpringDamper(const ValueType& InCurrent, const ValueType& InTarget, float DeltaTime)
	{
		const float Frequency = Params.PrimaryRate;
		if (!FMath::IsFinite(DeltaTime) || DeltaTime <= UE_KINDA_SMALL_NUMBER
			|| !FMath::IsFinite(Frequency) || Frequency <= UE_KINDA_SMALL_NUMBER)
		{
			return InCurrent;
		}
		const float ClampedDampRatio = FMath::IsFinite(Params.SecondaryParam)
			? FMath::Max(0.f, Params.SecondaryParam)
			: 1.f;

		WrappedValueType StartValue = WrappedValueType(InTarget) - WrappedValueType(InCurrent);
		WrappedIntermediateValueType Value = TSpringDamperInterpolatorTraits<ValueType>::ConvertTo(StartValue);
		WrappedIntermediateValueType Output;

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
		else
		{
			const float Cosine = FMath::Cos(Frequency * DeltaTime);
			const float Sine = FMath::Sin(Frequency * DeltaTime);
			WrappedIntermediateValueType X = (Velocity / Frequency) * Sine + Value * Cosine;
			Velocity = Velocity * Cosine - Frequency * Value * Sine;
			Output = Value.Value - X.Value;
		}

		return (WrappedValueType(InCurrent) + TSpringDamperInterpolatorTraits<ValueType>::ConvertFrom(Output)).Value;
	}

private:
	FComposableCameraInterpolatorParams Params;
	WrappedValueType LastTargetValue{};
	WrappedIntermediateValueType Velocity{};
	bool bHasLastTarget = false;
};
