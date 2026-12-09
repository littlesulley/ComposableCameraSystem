// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraSmoothTransition.h"
#include "Math/ComposableCameraMath.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowSmoothTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Smooth"),
		0,
		TEXT("Show SmoothTransition gizmo (source/target/progress in gold accent).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	class FSmoothTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FSmoothTransitionEvaluator(
			const UComposableCameraSmoothTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraSmoothTransition::StaticClass())
			, bSmootherStep(InTemplate ? InTemplate->bSmootherStep : false)
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FSmoothTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			const float T = FMath::Clamp(NormalizedTime, 0.f, 1.f);
			return bSmootherStep
				? ComposableCameraSystem::SmootherStep(T)
				: ComposableCameraSystem::SmoothStep(T);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowSmoothTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionSmooth();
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

	private:
		bool bSmootherStep = false;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraSmoothTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FSmoothTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraSmoothTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	const float TotalTime = GetTransitionTime();
	const float DurationPct = (TotalTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
		: 1.f;
	const float BlendWeight = bSmootherStep ? ComposableCameraSystem::SmootherStep(DurationPct) : ComposableCameraSystem::SmoothStep(DurationPct);
	Percentage = BlendWeight;
	return BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
}

float UComposableCameraSmoothTransition::GetBlendWeightAt(float NormalizedTime) const
{
	const float T = FMath::Clamp(NormalizedTime, 0.f, 1.f);
	return bSmootherStep
		? ComposableCameraSystem::SmootherStep(T)
		: ComposableCameraSystem::SmoothStep(T);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraSmoothTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowSmoothTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionSmooth();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
	Draw.DrawLine(LastDebugSource.Position, LastDebugTarget.Position, AccentColor,
		/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
}
#endif
