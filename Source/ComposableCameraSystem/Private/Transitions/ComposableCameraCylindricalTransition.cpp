// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraCylindricalTransition.h"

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
	static TAutoConsoleVariable<int32> CVarShowCylindricalTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Cylindrical"),
		0,
		TEXT("Show CylindricalTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in aqua accent.\n")
		TEXT("  - The actual curved cylindrical path sampled as a 32-segment polyline.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);

	FVector SampleCylindricalPathPosition(
		float t,
		const FVector& SrcPos, const FRotator& SrcRot,
		const FVector& TgtPos, const FRotator& TgtRot,
		float MinimumDistanceFromOrigin)
	{
		FComposableCameraRayDefinition StartRay { SrcPos,
			SrcRot.RotateVector(FVector::ForwardVector), MinimumDistanceFromOrigin };
		FComposableCameraRayDefinition TargetRay { TgtPos,
			TgtRot.RotateVector(FVector::ForwardVector), MinimumDistanceFromOrigin };
		FComposableCameraNearestPointsOnRaysResult Result = StartRay.FindNearestPointsByOtherRay(TargetRay);

		const FVector StartPivot  = Result.FirstPoint;
		const FVector TargetPivot = Result.SecondPoint;

		const FVector StartDirection  = FVector::VectorPlaneProject(SrcPos - StartPivot,  FVector::UpVector);
		const FVector TargetDirection = FVector::VectorPlaneProject(TgtPos - TargetPivot, FVector::UpVector);
		const FVector ResultVector    = ComposableCameraSystem::Slerp(StartDirection, TargetDirection, t);

		const FVector StartResultPosition  = SrcPos + (ResultVector - StartDirection);
		const FVector TargetResultPosition = TgtPos + (ResultVector - TargetDirection);
		return FMath::Lerp(StartResultPosition, TargetResultPosition, t);
	}
}
#endif

namespace
{
	void EvaluateCylindricalPoseCommon(
		float BlendPct,
		float MinimumDistanceFromOrigin,
		bool bLockToPivot,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		FComposableCameraPose& InOutBlendedPose)
	{
		FComposableCameraRayDefinition StartRay {
			CurrentSourcePose.Position,
			CurrentSourcePose.Rotation.RotateVector(FVector::ForwardVector),
			MinimumDistanceFromOrigin
		};
		FComposableCameraRayDefinition TargetRay {
			CurrentTargetPose.Position,
			CurrentTargetPose.Rotation.RotateVector(FVector::ForwardVector),
			MinimumDistanceFromOrigin
		};
		const FComposableCameraNearestPointsOnRaysResult Result = StartRay.FindNearestPointsByOtherRay(TargetRay);

		const FVector StartPosition = CurrentSourcePose.Position;
		const FVector StartPivot = Result.FirstPoint;
		const FVector TargetPosition = CurrentTargetPose.Position;
		const FVector TargetPivot = Result.SecondPoint;

		const FVector StartDirection = FVector::VectorPlaneProject(StartPosition - StartPivot, FVector::UpVector);
		const FVector TargetDirection = FVector::VectorPlaneProject(TargetPosition - TargetPivot, FVector::UpVector);
		const FVector ResultVector = ComposableCameraSystem::Slerp(StartDirection, TargetDirection, BlendPct);

		const FVector StartResultPosition = StartPosition + (ResultVector - StartDirection);
		const FVector TargetResultPosition = TargetPosition + (ResultVector - TargetDirection);
		const FVector ResultPosition = FMath::Lerp(StartResultPosition, TargetResultPosition, BlendPct);

		InOutBlendedPose.Position = ResultPosition;
		if (bLockToPivot)
		{
			const FVector ResultPivot = FMath::Lerp(StartPivot, TargetPivot, BlendPct);
			InOutBlendedPose.Rotation = UKismetMathLibrary::FindLookAtRotation(ResultPosition, ResultPivot);
		}
	}

	class FCylindricalTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FCylindricalTransitionEvaluator(
			const UComposableCameraCylindricalTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraCylindricalTransition::StaticClass())
			, MinimumDistanceFromOrigin(InTemplate ? InTemplate->MinimumDistanceFromOrigin : 10.f)
			, bLockToPivot(InTemplate ? InTemplate->bLockToPivot : true)
		{
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FCylindricalTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return ComposableCameraSystem::SmootherStep(FMath::Clamp(NormalizedTime, 0.f, 1.f));
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowCylindricalTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCylindrical();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

			constexpr int32 NumSamples = 32;
			FVector PrevPoint = SampleCylindricalPathPosition(
				0.f, LastDebugSource.Position, LastDebugSource.Rotation,
				LastDebugTarget.Position, LastDebugTarget.Rotation, MinimumDistanceFromOrigin);
			for (int32 i = 1; i <= NumSamples; ++i)
			{
				const float t = static_cast<float>(i) / static_cast<float>(NumSamples);
				const FVector NextPoint = SampleCylindricalPathPosition(
					t, LastDebugSource.Position, LastDebugSource.Rotation,
					LastDebugTarget.Position, LastDebugTarget.Rotation, MinimumDistanceFromOrigin);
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
			const float TotalTime = GetTransitionTime();
			float BlendPct = (TotalTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTime - GetRemainingTime()) / TotalTime, 0.f, 1.f)
				: 1.f;
			BlendPct = ComposableCameraSystem::SmootherStep(BlendPct);
			Percentage = BlendPct;

			BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendPct, OutPose);
			EvaluateCylindricalPoseCommon(
				BlendPct, MinimumDistanceFromOrigin, bLockToPivot,
				CurrentSourcePose, CurrentTargetPose, OutPose);
		}

	private:
		float MinimumDistanceFromOrigin = 10.f;
		bool bLockToPivot = true;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraCylindricalTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FCylindricalTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

FComposableCameraPose UComposableCameraCylindricalTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	float BlendPct = (TransitionTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TransitionTime - RemainingTime) / TransitionTime, 0.f, 1.f)
		: 1.f;
	BlendPct = ComposableCameraSystem::SmootherStep(BlendPct);
	Percentage = BlendPct;

	FComposableCameraPose ResultPose = BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendPct);
	EvaluateCylindricalPoseCommon(BlendPct, MinimumDistanceFromOrigin, bLockToPivot, CurrentSourcePose, CurrentTargetPose, ResultPose);
	return ResultPose;
}

float UComposableCameraCylindricalTransition::GetBlendWeightAt(float NormalizedTime) const
{
	return ComposableCameraSystem::SmootherStep(FMath::Clamp(NormalizedTime, 0.f, 1.f));
}

#if !UE_BUILD_SHIPPING
void UComposableCameraCylindricalTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowCylindricalTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCylindrical();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	constexpr int32 NumSamples = 32;
	const FVector SrcPos = LastDebugSource.Position;
	const FVector TgtPos = LastDebugTarget.Position;
	const FRotator SrcRot = LastDebugSource.Rotation;
	const FRotator TgtRot = LastDebugTarget.Rotation;

	FVector PrevPoint = SampleCylindricalPathPosition(0.f, SrcPos, SrcRot, TgtPos, TgtRot, MinimumDistanceFromOrigin);
	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const float t = static_cast<float>(i) / static_cast<float>(NumSamples);
		const FVector NextPoint = SampleCylindricalPathPosition(t, SrcPos, SrcRot, TgtPos, TgtRot, MinimumDistanceFromOrigin);
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif
