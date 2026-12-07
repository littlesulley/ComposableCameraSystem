// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraInertializedTransition.h"

#include "ComposableCameraSystemModule.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowInertializedTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Inertialized"),
		0,
		TEXT("Show InertializedTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in hot-pink accent.\n")
		TEXT("  - The polynomial path sampled as a 32-segment polyline. Usually\n")
		TEXT("    overshoots the straight source-to-target line. That overshoot\n")
		TEXT("    IS the signature of inertialization.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);

	constexpr int32 InertializedDebugSampleCount = 32;
}
#endif

template struct ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer>;
template struct ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer>;

void UComposableCameraInertializedTransition::OnBeginPlay_Implementation(float DeltaTime,
                                                                         const FComposableCameraPose& CurrentSourcePose,
                                                                         const FComposableCameraPose& CurrentTargetPose)
{
	// Use the previous and current source poses from InitParams for velocity estimation.
	// These are the Director's blended output poses from the previous and current frames.
	const FComposableCameraPose& LastSourceCameraPose = InitParams.PreviousSourcePose;
	const FComposableCameraPose& ThisSourceCameraPose = InitParams.CurrentSourcePose;
	const float InitDeltaTime = InitParams.DeltaTime;

	TransitionTime = GetActualBlendTime(InitDeltaTime, LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose);
	RemainingTime = TransitionTime;

	PositionalInertializer = ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer>{ LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime };
	RotationalInertializer = ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer>{ LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime };

#if !UE_BUILD_SHIPPING
	// Pre-sample the positional polynomial into target-independent offsets.
	// The runtime formula `Evaluate(blendDuration, Target) = Poly(blendDuration) + Target`
	// means passing a zero Target recovers the pure polynomial offset; adding
	// the live target position at draw time reproduces the real camera path.
	// Sampling now (once) keeps the draw path O(NumSamples) line writes per
	// frame with zero math. Critical because the hot-path gizmo walker
	// visits every active transition every tick.
	DebugPathOffsets.Reset();
	DebugPathOffsets.Reserve(InertializedDebugSampleCount + 1);
	for (int32 i = 0; i <= InertializedDebugSampleCount; ++i)
	{
		const float t = static_cast<float>(i) / static_cast<float>(InertializedDebugSampleCount);
		const float BlendDuration = t * TransitionTime;
		// Direct copy of OnEvaluate's `AdditiveCurve ? ... : PositionalInertializer.Evaluate(bd, target)`
		// path for the no-curve branch. For the curve-driven branch the
		// exact path is only defined at evaluation time (depends on target
		// at that tick), so we deliberately show the non-additive baseline
		// curve. Users who care about the additive shape read the debug
		// panel instead.
		DebugPathOffsets.Add(PositionalInertializer.Evaluate(BlendDuration, FVector::ZeroVector));
	}
#endif
}

FComposableCameraPose UComposableCameraInertializedTransition::OnEvaluate_Implementation(float DeltaTime,
                                                                                         const FComposableCameraPose& CurrentSourcePose,
                                                                                         const FComposableCameraPose& CurrentTargetPose)
{
	const float BlendDuration = TransitionTime - RemainingTime;
	const float BlendPct = (TransitionTime > UE_KINDA_SMALL_NUMBER) ? (BlendDuration / TransitionTime) : 1.f;
	Percentage = BlendPct;

	// Blend ALL pose fields (FOV, physical camera, projection, etc.) using the shared rule.
	// Position/Rotation are then overwritten below with inertialized values; rotation still
	// receives the base transition's live endpoint offsets so control input cannot re-path it.
	FComposableCameraPose OutPose = BlendPosesByLockedRotationPath(
		CurrentSourcePose,
		CurrentTargetPose,
		BlendPct);

	if (AdditiveCurve)
	{
		OutPose.Position = PositionalInertializer.Evaluate(BlendDuration, CurrentTargetPose.Position, BlendPct, AdditiveCurve, AdditiveCurveWeight, AdditiveCurveShape);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(
			BlendDuration,
			GetInitialTargetRotation(),
			BlendPct,
			AdditiveCurve,
			AdditiveCurveWeight,
			AdditiveCurveShape);
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}
	else
	{
		OutPose.Position = PositionalInertializer.Evaluate(BlendDuration, CurrentTargetPose.Position);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(
			BlendDuration,
			GetInitialTargetRotation());
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}

	return OutPose;
}

float UComposableCameraInertializedTransition::GetActualBlendTime(float InDeltaTime,
                                                                  const FComposableCameraPose& LastSourceCameraPose,
                                                                  const FComposableCameraPose& ThisSourceCameraPose,
                                                                  const FComposableCameraPose& CurrentTargetPose)
{
	if (bAutoTransitionTime)
	{
		if (MaxAcceleration <= UE_KINDA_SMALL_NUMBER)
		{
			return FMath::Max(TransitionTime, UE_KINDA_SMALL_NUMBER);
		}

		auto [Velocity, Length] = [&]() -> auto
		{
			const FVector LastCameraLocation = LastSourceCameraPose.Position;
			const FVector ThisCameraLocation = ThisSourceCameraPose.Position;
			FVector InitialDirection = ThisCameraLocation - CurrentTargetPose.Position;
			const FVector PreviousDirection = LastCameraLocation - CurrentTargetPose.Position;
			const float InitialMagnitude = InitialDirection.Length();
			InitialDirection.Normalize();
			const float PreviousMagnitude = PreviousDirection.Dot(InitialDirection);
			const float InitialVelocity = (InDeltaTime > UE_KINDA_SMALL_NUMBER)
				? ((InitialMagnitude - PreviousMagnitude) / InDeltaTime)
				: 0.f;
			return std::pair{ InitialVelocity, InitialMagnitude };
		}();

		float AutoBlendTime = 1.f;
		const float VelocitySqTerm = 64.f * Velocity * Velocity;
		float Discriminant = VelocitySqTerm + 80.f * MaxAcceleration * Length;
		if (Discriminant >= 0.f)
		{
			AutoBlendTime = FMath::Max(AutoBlendTime, (8.f * Velocity + FMath::Sqrt(Discriminant)) / (2.f * MaxAcceleration));
		}
		Discriminant = VelocitySqTerm - 80.f * MaxAcceleration * Length;
		if (Discriminant >= 0.f)
		{
			AutoBlendTime = FMath::Max(AutoBlendTime, (-8.f * Velocity + FMath::Sqrt(Discriminant)) / (2.f * MaxAcceleration));
		}

		return AutoBlendTime;
	}
	else
	{
		return TransitionTime;
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraInertializedTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowInertializedTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	// Hot pink. Strongly distinct accent because inertialization's overshoot
	// is the most visually interesting thing the debug draw reveals.
	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionInertialized();

	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	// DebugPathOffsets is populated by OnBeginPlay; if for some reason it
	// is empty (pre-OnBeginPlay frame, or a sub-transition hasn't been
	// initialized yet), skip the polyline rather than drawing garbage.
	if (DebugPathOffsets.Num() < 2)
	{
		return;
	}

	// Reconstitute the world-space path by adding this frame's target
	// position to every cached offset. A moving target during the blend
	// still produces a visually consistent path because offsets are
	// target-relative by construction.
	const FVector TgtPos = LastDebugTarget.Position;
	FVector PrevPoint = DebugPathOffsets[0] + TgtPos;
	for (int32 i = 1; i < DebugPathOffsets.Num(); ++i)
	{
		const FVector NextPoint = DebugPathOffsets[i] + TgtPos;
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif
