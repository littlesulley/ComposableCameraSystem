// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraEaseTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowEaseTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Ease"),
		0,
		TEXT("Show EaseTransition gizmo (source/target/progress in orange accent).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	class FEaseTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FEaseTransitionEvaluator(
			const UComposableCameraEaseTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraEaseTransition::StaticClass())
			, Exp(InTemplate ? InTemplate->Exp : 1.f)
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FEaseTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			const float SafeExp = FMath::IsFinite(Exp) ? FMath::Max(Exp, UE_SMALL_NUMBER) : 2.f;
			return FMath::InterpEaseInOut(0.f, 1.f, FMath::Clamp(NormalizedTime, 0.f, 1.f), SafeExp);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowEaseTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionEase();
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
		float Exp = 1.f;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraEaseTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FEaseTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraEaseTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	const float TotalTime = GetTransitionTime();
	const float DurationPct = (TotalTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
		: 1.f;
	const float SafeExp = FMath::IsFinite(Exp) ? FMath::Max(Exp, UE_SMALL_NUMBER) : 2.f;
	const float BlendWeight = FMath::InterpEaseInOut(0.f, 1.f, DurationPct, SafeExp);
	Percentage = BlendWeight;
	return BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
}

float UComposableCameraEaseTransition::GetBlendWeightAt(float NormalizedTime) const
{
	const float SafeExp = FMath::IsFinite(Exp) ? FMath::Max(Exp, UE_SMALL_NUMBER) : 2.f;
	return FMath::InterpEaseInOut(0.f, 1.f, FMath::Clamp(NormalizedTime, 0.f, 1.f), SafeExp);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraEaseTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowEaseTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionEase();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);
	Draw.DrawLine(LastDebugSource.Position, LastDebugTarget.Position, AccentColor,
		/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
}
#endif
