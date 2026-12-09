// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraCubicTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowCubicTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Cubic"),
		0,
		TEXT("Show CubicTransition gizmo (source/target/progress in lavender accent).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	class FCubicTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FCubicTransitionEvaluator(
			const UComposableCameraCubicTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraCubicTransition::StaticClass())
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FCubicTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return FMath::CubicInterp(0.f, 0.f, 1.f, 0.f, FMath::Clamp(NormalizedTime, 0.f, 1.f));
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowCubicTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCubic();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
			Draw.DrawLine(LastDebugSource.Position, LastDebugTarget.Position, AccentColor,
				/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
		}
#endif

	protected:
		virtual void OnEvaluate(
			float /*DeltaTime*/,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose,
			FComposableCameraPose& OutPose) override
		{
			const float TotalTime = GetTransitionTime();
			const float DurationPct = (TotalTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
				: 1.f;
			const float BlendWeight = GetBlendWeightAt(DurationPct);
			Percentage = BlendWeight;
			BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendWeight, OutPose);
		}
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraCubicTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FCubicTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraCubicTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	const float TotalTime = GetTransitionTime();
	const float DurationPct = (TotalTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
		: 1.f;
	const float BlendWeight = FMath::CubicInterp(0.f, 0.f, 1.f, 0.f, DurationPct);
	Percentage = BlendWeight;
	return BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
}

float UComposableCameraCubicTransition::GetBlendWeightAt(float NormalizedTime) const
{
	return FMath::CubicInterp(0.f, 0.f, 1.f, 0.f, FMath::Clamp(NormalizedTime, 0.f, 1.f));
}

#if !UE_BUILD_SHIPPING
void UComposableCameraCubicTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowCubicTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCubic();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
	Draw.DrawLine(LastDebugSource.Position, LastDebugTarget.Position, AccentColor,
		/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
}
#endif
