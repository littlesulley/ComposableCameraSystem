// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotTarget.h"
#include "Math/Interval.h"

/**
 * Composition Solver for `FComposableCameraShot`.
 * Three-layer pipeline (Placement -> Aim -> Lens) plus independent Focus and Roll composition.
 */
namespace ComposableCameraSystem::ShotSolver
{
	struct FShotSolveContext
	{
		float ViewportAspectRatio = 16.f / 9.f;
		float PreviousFrameFOV = 79.f;
		/** Suppresses per-frame solver UE_LOG warnings when caller throttles or renders UI diagnostics. */
		bool bLogWarnings = true;
	};

	struct FShotSolveResult
	{
		bool bValid = false;
		FVector CameraPosition = FVector::ZeroVector;
		FRotator CameraRotation = FRotator::ZeroRotator;
		float FieldOfView = 79.f;
		float FocusDistance = 200.f;
		float Aperture = 2.8f;
		float EffectiveDistance = -1.f;
	};

	struct FShotPriorPose
	{
		FVector Position = FVector::ZeroVector;
		FRotator Rotation = FRotator::ZeroRotator;
		float LastDistance = -1.f;
		float LastFOV = -1.f;
		float LastRoll = TNumericLimits<float>::Max();
	};

	inline constexpr float ShotSolverScreenClampLimit = 0.49f;

	inline bool ClampAuthoredScreenPosition(FVector2D& InOutScreenPos)
	{
		const FVector2D Original = InOutScreenPos;
		InOutScreenPos.X = FMath::Clamp(InOutScreenPos.X, -ShotSolverScreenClampLimit, ShotSolverScreenClampLimit);
		InOutScreenPos.Y = FMath::Clamp(InOutScreenPos.Y, -ShotSolverScreenClampLimit, ShotSolverScreenClampLimit);
		return !InOutScreenPos.Equals(Original, UE_KINDA_SMALL_NUMBER);
	}

	inline FVector2D PreRotateScreenForRoll(
		const FVector2D& Authored, float CosRoll, float SinRoll, float AspectRatio)
	{
		if (FMath::IsNearlyZero(SinRoll, 1e-6f))
		{
			return FVector2D(Authored.X * CosRoll, Authored.Y * CosRoll);
		}
		const float SafeAspect = (FMath::IsFinite(AspectRatio) && AspectRatio > 1e-3f) ? AspectRatio : (16.f / 9.f);
		return FVector2D(
			Authored.X * CosRoll + (Authored.Y / SafeAspect) * SinRoll,
			-Authored.X * SafeAspect * SinRoll + Authored.Y * CosRoll);
	}

	inline float DampAngleDeg(float LastDeg, float TargetDeg, float DeltaTime, float Speed)
	{
		if (Speed <= 0.f)
		{
			return FRotator::NormalizeAxis(TargetDeg);
		}
		if (DeltaTime <= 0.f)
		{
			return FRotator::NormalizeAxis(LastDeg);
		}
		const float Delta = FRotator::NormalizeAxis(TargetDeg - LastDeg);
		const float Step = FMath::Clamp(DeltaTime * Speed, 0.f, 1.f);
		return FRotator::NormalizeAxis(LastDeg + Delta * Step);
	}

	COMPOSABLECAMERASYSTEM_API FQuat ResolvePlacementBasis(const FComposableCameraShot& Shot, bool bLogWarnings = true);

	COMPOSABLECAMERASYSTEM_API FVector SolveAnchorOrbitPosition(
		const FVector& AnchorPos,
		const FQuat& BasisQuat,
		float Distance,
		const FVector2D& LocalCameraDirection,
		const FVector2D& ScreenPosition,
		float TanHalfHOR,
		float AspectRatio);

	COMPOSABLECAMERASYSTEM_API FVector2D ApplyScreenZones(
		const FVector2D& CurrentScreen,
		const FVector2D& AuthoredScreenPos,
		const FShotScreenZones& Zones,
		float DeltaTime);

	COMPOSABLECAMERASYSTEM_API FVector2D ResolveEffectiveScreenTarget(
		const FComposableCameraAnchorSpec& Anchor,
		TConstArrayView<FComposableCameraShotTarget> Targets,
		const FVector2D& AuthoredScreenPos,
		const FShotScreenZones& Zones,
		const FShotPriorPose& PriorPose,
		float TanHalfHOR,
		float AspectRatio,
		float DeltaTime);

	COMPOSABLECAMERASYSTEM_API bool SolveAnchorAtScreenPos(
		const FVector& PlacementAnchorPos,
		FVector2D ScreenPos,
		float Distance,
		float TanHalfHOR,
		float AspectRatio,
		const FRotator& AssumedRot,
		FVector& OutCamPos,
		bool bLogWarnings = true);

	COMPOSABLECAMERASYSTEM_API FRotator SolveLookAtAnchorRotation(
		const FVector& CamPos,
		const FVector& AimAnchorPos,
		const FVector2D& AimScreenPosition,
		float RollRad,
		float TanHalfHOR,
		float AspectRatio,
		float FallbackYaw = 0.f);

	COMPOSABLECAMERASYSTEM_API bool SolveAnchorAtScreenLookAtJointSeed(
		const FVector& PlacementAnchorPos,
		const FVector& AimAnchorPos,
		FVector2D PlacementScreenPos,
		const FVector2D& AimScreenPos,
		float Distance,
		float EffectiveRollDeg,
		float TanHalfHOR,
		float AspectRatio,
		const FRotator& InitialAssumedRot,
		FVector& OutCamPos,
		FRotator& OutCamRot,
		bool bLogWarnings = true);

	COMPOSABLECAMERASYSTEM_API bool SolvePlacement(
		const FComposableCameraShot& Shot,
		float EffectiveDistance,
		float TanHalfHOR,
		float AspectRatio,
		FVector& OutCamPos,
		bool bLogWarnings = true);

	COMPOSABLECAMERASYSTEM_API bool SolveAim(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FVector2D& EffectiveAimScreenPos,
		float EffectiveRollDeg,
		float TanHalfHOR,
		float AspectRatio,
		FRotator& OutRot,
		bool bLogWarnings = true);

	COMPOSABLECAMERASYSTEM_API float SolvePerceptualUnionBoxFOV(
		const FVector& CameraPos,
		const FRotator& CameraRot,
		TConstArrayView<FComposableCameraShotTarget> Targets,
		float DesiredViewportFillRatio,
		float CurrentFOVDeg,
		float AspectRatio,
		const FFloatInterval& FOVClamp);

	COMPOSABLECAMERASYSTEM_API float SolveLens(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FRotator& CamRot,
		const FShotSolveContext& Context);

	COMPOSABLECAMERASYSTEM_API float SolveFocus(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FRotator& CamRot);

	COMPOSABLECAMERASYSTEM_API FShotSolveResult SolveShot(
		const FComposableCameraShot& Shot,
		const FShotSolveContext& Context,
		const FShotPriorPose* PriorPose = nullptr,
		float DeltaTime = 0.f);
} // namespace ComposableCameraSystem::ShotSolver
