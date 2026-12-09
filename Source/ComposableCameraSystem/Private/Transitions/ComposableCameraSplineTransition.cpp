// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraSplineTransition.h"

#include "Kismet/KismetMathLibrary.h"
#include "Math/ComposableCameraMath.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowSplineTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Spline"),
		0,
		TEXT("Show SplineTransition gizmo:\n")
		TEXT("  - The standard source/target/progress triplet in sky-blue accent.\n")
		TEXT("  - The full spline curve sampled as a 32-segment polyline so you\n")
		TEXT("    can see the shape you authored with the current SplineType /\n")
		TEXT("    tangent / control-point settings.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	FRotator MakeStableChordRotation(const FVector& Chord)
	{
		const FVector XAxis = Chord.GetSafeNormal();
		if (XAxis.IsNearlyZero())
		{
			return FRotator::ZeroRotator;
		}
		const double AbsZ = FMath::Abs(XAxis.Z);
		FVector ReferenceUp = FVector::UpVector;
		if (AbsZ > 0.98)
		{
			const double Alpha = FMath::Clamp((AbsZ - 0.98) / 0.0199, 0.0, 1.0);
			const FVector AltUp = (XAxis.Z >= 0.0) ? FVector(-1.0, 0.0, 0.0) : FVector(1.0, 0.0, 0.0);
			ReferenceUp = FMath::Lerp(FVector::UpVector, AltUp, Alpha).GetSafeNormal();
		}
		return FRotationMatrix::MakeFromXZ(XAxis, ReferenceUp).Rotator();
	}

	float ComputeSplineBlendWeightAt(
		EComposableCameraSplineTransitionEvaluationCurveType CurveType,
		float NormalizedTime)
	{
		const float T = FMath::Clamp(NormalizedTime, 0.f, 1.f);
		switch (CurveType)
		{
		case EComposableCameraSplineTransitionEvaluationCurveType::Linear:
			return T;
		case EComposableCameraSplineTransitionEvaluationCurveType::Cubic:
			return FMath::CubicInterp(0.f, 0.f, 1.f, 0.f, T);
		case EComposableCameraSplineTransitionEvaluationCurveType::Smooth:
			return ComposableCameraSystem::SmoothStep(T);
		case EComposableCameraSplineTransitionEvaluationCurveType::Smoother:
			return ComposableCameraSystem::SmootherStep(T);
		default:
			return T;
		}
	}

	FVector EvaluateSplineTransitionPositionOnCurve(
		EComposableCameraSplineTransitionType SplineType,
		const FVector& StartTangent,
		const FVector& EndTangent,
		const FVector& StartControlPoint,
		const FVector& EndControlPoint,
		TConstArrayView<FVector> ControlPoints,
		float ArcAngle,
		float ArcRoll,
		float t,
		const FVector& StartPos,
		const FVector& EndPos)
	{
		switch (SplineType)
		{
		case EComposableCameraSplineTransitionType::Hermite:
			{
				const FVector P0 = StartPos;
				const FVector P1 = EndPos;
				const FRotator R = MakeStableChordRotation(P1 - P0);
				const FVector V0 = R.RotateVector(StartTangent);
				const FVector V1 = R.RotateVector(EndTangent);

				const FVector A =  V0 + V1 + 2.f * P0 - 2.f * P1;
				const FVector B = -2.f * V0 - V1 - 3.f * P0 + 3.f * P1;
				const FVector C =  V0;
				const FVector D =  P0;
				return (((A * t) + B) * t + C) * t + D;
			}
		case EComposableCameraSplineTransitionType::Bezier:
			{
				const FVector P0 = StartPos;
				const FVector P3 = EndPos;
				const FRotator R = MakeStableChordRotation(P3 - P0);
				const FVector P1 = R.RotateVector(StartControlPoint) + P0;
				const FVector P2 = R.RotateVector(EndControlPoint) + P3;

				const float M1 = 1.f - t;
				const float M2 = M1 * M1;
				const float M3 = M2 * M1;
				const float N1 = t;
				const float N2 = N1 * N1;
				const float N3 = N2 * N1;
				return M3 * P0 + 3.f * M2 * N1 * P1 + 3.f * M1 * N2 * P2 + N3 * P3;
			}
		case EComposableCameraSplineTransitionType::CatmullRom:
			{
				const FVector EndVec = FVector{ (EndPos - StartPos).Length(), 0., 0. };
				const int32 NumVirtual = ControlPoints.Num() + 2;

				auto GetVirtual = [&](int32 Idx) -> FVector
				{
					if (Idx <= 0)              { return FVector::ZeroVector; }
					if (Idx >= NumVirtual - 1) { return EndVec; }
					return ControlPoints[Idx - 1];
				};

				const float SegmentFloat = t * (NumVirtual - 1);
				const int32 SegmentIndex = FMath::Clamp(FMath::FloorToInt(SegmentFloat), 0, NumVirtual - 2);

				const FRotator R = MakeStableChordRotation(EndPos - StartPos);
				const FVector P0 = StartPos + R.RotateVector(GetVirtual(FMath::Clamp(SegmentIndex - 1, 0, NumVirtual - 1)));
				const FVector P1 = StartPos + R.RotateVector(GetVirtual(SegmentIndex));
				const FVector P2 = StartPos + R.RotateVector(GetVirtual(SegmentIndex + 1));
				const FVector P3 = StartPos + R.RotateVector(GetVirtual(FMath::Clamp(SegmentIndex + 2, 0, NumVirtual - 1)));

				const float Tau  = SegmentFloat - SegmentIndex;
				const float Tau2 = Tau * Tau;
				const float Tau3 = Tau2 * Tau;

				return 0.5f * ((2.f * P1) +
							   (-P0 + P2) * Tau +
							   (2.f * P0 - 5.f * P1 + 4.f * P2 - P3) * Tau2 +
							   (-P0 + 3.f * P1 - 3.f * P2 + P3) * Tau3);
			}
		case EComposableCameraSplineTransitionType::Arc:
			{
				const FVector P0 = StartPos;
				const FVector P1 = EndPos;
				const float D = FVector::Dist(P0, P1);
				if (D <= UE_KINDA_SMALL_NUMBER)
				{
					return P0;
				}
				float EffectiveArcAngle = ArcAngle;
				if (EffectiveArcAngle <= 180.f && FMath::IsNearlyEqual(EffectiveArcAngle, 180.f, 0.1f))
				{
					EffectiveArcAngle = 179.f;
				}
				else if (EffectiveArcAngle >= 180.f && FMath::IsNearlyEqual(EffectiveArcAngle, 180.f, 0.1f))
				{
					EffectiveArcAngle = 181.f;
				}
				const float CosHalf = UKismetMathLibrary::DegCos(EffectiveArcAngle / 2.f);
				const float SinHalf = UKismetMathLibrary::DegSin(EffectiveArcAngle / 2.f);
				if (FMath::IsNearlyZero(SinHalf))
				{
					return FMath::Lerp(P0, P1, t);
				}
				const FVector Cpt = FVector{ D / 2.f, -D / 2.f * CosHalf / SinHalf, 0 };
				const FVector V0  = FVector::ZeroVector - Cpt;
				const FVector V1  = FVector{ D, 0., 0. } - Cpt;
				FVector       L   = ComposableCameraSystem::Slerp(V0, V1, t);
				L += Cpt;
				const FRotator R = (MakeStableChordRotation(P1 - P0).Quaternion() * FRotator{ 0., 0., ArcRoll }.Quaternion()).Rotator();
				return P0 + R.RotateVector(L);
			}
		}
		return FMath::Lerp(StartPos, EndPos, t);
	}

	class FSplineTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FSplineTransitionEvaluator(
			const UComposableCameraSplineTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraSplineTransition::StaticClass())
			, SplineType(InTemplate ? InTemplate->SplineType : EComposableCameraSplineTransitionType::Hermite)
			, EvaluationCurveType(InTemplate ? InTemplate->EvaluationCurveType : EComposableCameraSplineTransitionEvaluationCurveType::Smoother)
			, StartTangent(InTemplate ? InTemplate->StartTangent : FVector(0.f, 100.f, 0.f))
			, EndTangent(InTemplate ? InTemplate->EndTangent : FVector(0.f, 100.f, 0.f))
			, StartControlPoint(InTemplate ? InTemplate->StartControlPoint : FVector(0.f, 100.f, 0.f))
			, EndControlPoint(InTemplate ? InTemplate->EndControlPoint : FVector(0.f, 100.f, 0.f))
			, ControlPoints(InTemplate ? InTemplate->ControlPoints : TArray<FVector>{})
			, ArcAngle(InTemplate ? InTemplate->ArcAngle : 180.f)
			, ArcRoll(InTemplate ? InTemplate->ArcRoll : 0.f)
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FSplineTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return ComputeSplineBlendWeightAt(EvaluationCurveType, NormalizedTime);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowSplineTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionSpline();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

			constexpr int32 NumSamples = 32;
			const FVector StartPos = LastDebugSource.Position;
			const FVector EndPos   = LastDebugTarget.Position;
			FVector PrevPoint = SampleCurve(0.f, StartPos, EndPos);
			for (int32 i = 1; i <= NumSamples; ++i)
			{
				const float t = static_cast<float>(i) / static_cast<float>(NumSamples);
				const FVector NextPoint = SampleCurve(t, StartPos, EndPos);
				Draw.DrawLine(PrevPoint, NextPoint, AccentColor, /*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
				PrevPoint = NextPoint;
			}
		}
#endif

	protected:
		virtual void OnEvaluate(
			float /*DeltaTime*/,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose,
			FComposableCameraPose& OutPose) override
		{
			const float TotalTransitionTime = GetTransitionTime();
			const float DurationPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
				: 1.f;
			const float BlendWeight = GetBlendWeightAt(DurationPct);
			Percentage = BlendWeight;

			BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendWeight, OutPose);
			OutPose.Position = SampleCurve(BlendWeight, CurrentSourcePose.Position, CurrentTargetPose.Position);
		}

	private:
		FVector SampleCurve(float t, const FVector& StartPos, const FVector& EndPos) const
		{
			return EvaluateSplineTransitionPositionOnCurve(
				SplineType, StartTangent, EndTangent, StartControlPoint, EndControlPoint,
				ControlPoints, ArcAngle, ArcRoll, t, StartPos, EndPos);
		}

		EComposableCameraSplineTransitionType SplineType;
		EComposableCameraSplineTransitionEvaluationCurveType EvaluationCurveType;
		FVector StartTangent;
		FVector EndTangent;
		FVector StartControlPoint;
		FVector EndControlPoint;
		TArray<FVector> ControlPoints;
		float ArcAngle = 180.f;
		float ArcRoll = 0.f;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraSplineTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FSplineTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraSplineTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	const float TotalTransitionTime = GetTransitionTime();
	const float DurationPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
		: 1.f;
	const float BlendWeight = GetBlendWeightAt(DurationPct);
	Percentage = BlendWeight;

	FComposableCameraPose ResultPose = BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
	ResultPose.Position = EvaluatePositionOnCurve(BlendWeight, CurrentSourcePose.Position, CurrentTargetPose.Position);
	return ResultPose;
}

float UComposableCameraSplineTransition::GetBlendWeightAt(float NormalizedTime) const
{
	return ComputeSplineBlendWeightAt(EvaluationCurveType, NormalizedTime);
}

FVector UComposableCameraSplineTransition::EvaluatePositionOnCurve(
	float t, const FVector& StartPos, const FVector& EndPos) const
{
	return EvaluateSplineTransitionPositionOnCurve(
		SplineType, StartTangent, EndTangent, StartControlPoint, EndControlPoint,
		ControlPoints, ArcAngle, ArcRoll, t, StartPos, EndPos);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraSplineTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowSplineTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionSpline();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	constexpr int32 NumSamples = 32;
	const FVector StartPos = LastDebugSource.Position;
	const FVector EndPos   = LastDebugTarget.Position;

	FVector PrevPoint = EvaluatePositionOnCurve(0.f, StartPos, EndPos);
	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const float t = static_cast<float>(i) / static_cast<float>(NumSamples);
		const FVector NextPoint = EvaluatePositionOnCurve(t, StartPos, EndPos);
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif // !UE_BUILD_SHIPPING
