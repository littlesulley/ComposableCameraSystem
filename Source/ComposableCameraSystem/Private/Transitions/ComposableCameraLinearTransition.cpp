// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowLinearTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Linear"),
		0,
		TEXT("Show LinearTransition gizmo while the blend is active:\n")
		TEXT("  - Green/blue source/target spheres, white 'lerp baseline' line.\n")
		TEXT("  - Light grey progress sphere at the blended pose.\n")
		TEXT("  - In F8/SIE: half-scale green/blue frustums at source and target.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears the instant the\n")
		TEXT("transition finishes (the inner node collapses)."),
		ECVF_Default);

	void DrawLinearTransitionDebugImpl(
		const FComposableCameraTransitionEvaluator* Eval,
		const UComposableCameraTransitionBase* LegacyObj,
		const UComposableCameraTransitionBase::FTransitionDebugSnapshot& Src,
		const UComposableCameraTransitionBase::FTransitionDebugSnapshot& Tgt,
		FComposableCameraDebugDrawSink& Draw,
		bool bViewerIsOutsideCamera)
	{
		if (CVarShowLinearTransitionGizmo.GetValueOnGameThread() == 0
			&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
			&& !Draw.ShouldForceDrawAllTransitionGizmos())
		{
			return;
		}

		const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionLinear();
		if (Eval)
		{
			Eval->DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
		}
		Draw.DrawLine(Src.Position, Tgt.Position, AccentColor, /*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
		(void)LegacyObj;
	}
}
#endif

namespace
{
	class FLinearTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FLinearTransitionEvaluator(
			const UComposableCameraLinearTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraLinearTransition::StaticClass())
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FLinearTransitionEvaluator>(*this);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			DrawLinearTransitionDebugImpl(this, nullptr, LastDebugSource, LastDebugTarget, Draw, bViewerIsOutsideCamera);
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
			const float BlendWeight = (TotalTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
				: 1.f;
			Percentage = BlendWeight;
			BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendWeight, OutPose);
		}
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraLinearTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FLinearTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraLinearTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	const float TotalTime = GetTransitionTime();
	const float BlendWeight = (TotalTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
		: 1.f;
	Percentage = BlendWeight;
	return BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraLinearTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowLinearTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos())
	{
		return;
	}
	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionLinear();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
	Draw.DrawLine(LastDebugSource.Position, LastDebugTarget.Position, AccentColor,
		/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
}
#endif
