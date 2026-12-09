// Copyright 2026 Sulley. All Rights Reserved.

#include "Math/ComposableCameraShotSolver.h"

#include "ComposableCameraSystemModule.h"
#include "GameFramework/Actor.h"
#include "Math/ComposableCameraMath.h"

namespace ComposableCameraSystem::ShotSolver
{
	FQuat ResolvePlacementBasis(const FComposableCameraShot& Shot, bool bLogWarnings)
	{
		const FShotPlacement& P = Shot.Placement;
		if (P.BasisFrame == EShotPlacementBasisFrame::World)
		{
			return FQuat::Identity;
		}

		if (P.BasisFrame == EShotPlacementBasisFrame::TwoTargetAxis)
		{
			FVector A, B;
			if (!Shot.Targets.IsValidIndex(P.BasisActorIndex)
				|| !Shot.Targets.IsValidIndex(P.BasisSecondaryTargetIndex)
				|| !Shot.Targets[P.BasisActorIndex].Target.ResolveWorldPoint(A)
				|| !Shot.Targets[P.BasisSecondaryTargetIndex].Target.ResolveWorldPoint(B))
			{
				return FQuat::Identity;
			}
			FVector Forward = B - A;
			Forward.Z = 0.0;
			return Forward.Normalize() ? Forward.Rotation().Quaternion() : FQuat::Identity;
		}

		const int32 Idx = P.BasisActorIndex;
		if (Idx < 0 || Idx >= Shot.Targets.Num())
		{
			if (bLogWarnings)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ShotSolver: Placement.BasisActorIndex=%d out of range [0,%d); falling back to World basis."),
					Idx, Shot.Targets.Num());
			}
			return FQuat::Identity;
		}

		FQuat OutBasis = FQuat::Identity;
		if (Shot.Targets[Idx].Target.ResolveBasisQuat(OutBasis))
		{
			return OutBasis;
		}

		if (bLogWarnings)
		{
			static TSet<FSoftObjectPath> WarnedPaths;
			const FSoftObjectPath Path = Shot.Targets[Idx].Target.Actor.ToSoftObjectPath();
			if (!WarnedPaths.Contains(Path))
			{
				if (WarnedPaths.Num() >= 256)
				{
					WarnedPaths.Reset();
				}
				WarnedPaths.Add(Path);
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ShotSolver: Placement.BasisFrame=InheritFromActor but Targets[%d].Actor (%s) "
					     "is unresolvable; falling back to World basis. Assign a valid Actor to the target "
					     "or switch BasisFrame to World."),
					Idx, Path.IsValid() ? *Path.ToString() : TEXT("<unset>"));
			}
		}
		return FQuat::Identity;
	}

	FVector SolveAnchorOrbitPosition(
		const FVector& AnchorPos,
		const FQuat& BasisQuat,
		float Distance,
		const FVector2D& LocalCameraDirection,
		const FVector2D& ScreenPosition,
		float TanHalfHOR,
		float AspectRatio)
	{
		const float YawRad = FMath::DegreesToRadians(LocalCameraDirection.X);
		const float PitchRad = FMath::DegreesToRadians(LocalCameraDirection.Y);
		const float CosP = FMath::Cos(PitchRad);
		const FVector DirLocal(
			CosP * FMath::Cos(YawRad),
			CosP * FMath::Sin(YawRad),
			FMath::Sin(PitchRad));

		const FVector DirWorld = BasisQuat.RotateVector(DirLocal);
		FVector CamPos = AnchorPos + Distance * DirWorld;

		if (!ScreenPosition.IsNearlyZero())
		{
			const float SafeAspect = (FMath::IsFinite(AspectRatio) && AspectRatio > 1e-3f) ? AspectRatio : (16.f / 9.f);
			const FVector Forward_t = -DirWorld;
			const FVector WorldUp = FVector::UpVector;
			FVector CamRight = FVector::CrossProduct(WorldUp, Forward_t);
			if (CamRight.IsNearlyZero())
			{
				// Zenith / nadir orbit (+/-90 deg pitch): derive horizontal right directly from the orbit azimuth.
				const FVector AzimuthRightLocal(-FMath::Sin(YawRad), FMath::Cos(YawRad), 0.f);
				CamRight = BasisQuat.RotateVector(AzimuthRightLocal);
				CamRight = (CamRight - FVector::DotProduct(CamRight, Forward_t) * Forward_t).GetSafeNormal();
				if (CamRight.IsNearlyZero())
				{
					return CamPos;
				}
			}
			else
			{
				CamRight = CamRight.GetSafeNormal();
			}
			const FVector CamUp = FVector::CrossProduct(Forward_t, CamRight).GetSafeNormal();

			const float TanHalfVOR = TanHalfHOR / SafeAspect;
			const float DRight = -ScreenPosition.X * Distance * 2.f * TanHalfHOR;
			const float DUp = -ScreenPosition.Y * Distance * 2.f * TanHalfVOR;
			CamPos += DRight * CamRight + DUp * CamUp;
		}

		return CamPos;
	}

	FVector2D ApplyScreenZones(
		const FVector2D& CurrentScreen,
		const FVector2D& AuthoredScreenPos,
		const FShotScreenZones& Zones,
		float DeltaTime)
	{
		const FVector2D Err = CurrentScreen - AuthoredScreenPos;

		const float DeadL = Zones.DeadZone.Left;
		const float DeadR = Zones.DeadZone.Right;
		const float DeadT = Zones.DeadZone.Top;
		const float DeadB = Zones.DeadZone.Bottom;

		const float SoftL = FMath::Max(Zones.SoftZone.Left, DeadL);
		const float SoftR = FMath::Max(Zones.SoftZone.Right, DeadR);
		const float SoftT = FMath::Max(Zones.SoftZone.Top, DeadT);
		const float SoftB = FMath::Max(Zones.SoftZone.Bottom, DeadB);

		auto DeadResidual = [](float E, float MinusSide, float PlusSide) -> float
		{
			if (E > PlusSide) { return E - PlusSide; }
			if (E < -MinusSide) { return E + MinusSide; }
			return 0.f;
		};
		const float EffX = DeadResidual(static_cast<float>(Err.X), DeadL, DeadR);
		const float EffY = DeadResidual(static_cast<float>(Err.Y), DeadB, DeadT);

		const float EffAfterX = FMath::FInterpTo(EffX, 0.f, DeltaTime, Zones.HorizontalSpeed);
		const float EffAfterY = FMath::FInterpTo(EffY, 0.f, DeltaTime, Zones.VerticalSpeed);

		const float StepX = EffX - EffAfterX;
		const float StepY = EffY - EffAfterY;

		const float NewErrX = FMath::Clamp(static_cast<float>(Err.X) - StepX, -SoftL, SoftR);
		const float NewErrY = FMath::Clamp(static_cast<float>(Err.Y) - StepY, -SoftB, SoftT);

		return AuthoredScreenPos + FVector2D(NewErrX, NewErrY);
	}

	FVector2D ResolveEffectiveScreenTarget(
		const FComposableCameraAnchorSpec& Anchor,
		TConstArrayView<FComposableCameraShotTarget> Targets,
		const FVector2D& AuthoredScreenPos,
		const FShotScreenZones& Zones,
		const FShotPriorPose& PriorPose,
		float TanHalfHOR,
		float AspectRatio,
		float DeltaTime)
	{
		if (!Zones.bEnabled)
		{
			return AuthoredScreenPos;
		}

		FVector AnchorWorld;
		if (!Anchor.ResolveWorldPosition(Targets, AnchorWorld))
		{
			return AuthoredScreenPos;
		}

		FVector2D CurrentScreen;
		if (!ProjectWorldPointToScreen(AnchorWorld,
				PriorPose.Position, PriorPose.Rotation,
				TanHalfHOR, AspectRatio, CurrentScreen))
		{
			return AuthoredScreenPos;
		}

		return ApplyScreenZones(CurrentScreen, AuthoredScreenPos, Zones, DeltaTime);
	}

	bool SolveAnchorAtScreenPos(
		const FVector& PlacementAnchorPos,
		FVector2D ScreenPos,
		float Distance,
		float TanHalfHOR,
		float AspectRatio,
		const FRotator& AssumedRot,
		FVector& OutCamPos,
		bool bLogWarnings)
	{
		if (Distance < 1.f)
		{
			if (bLogWarnings)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ShotSolver: AnchorAtScreen Distance=%.4f below 1cm floor; skipping pose update."),
					Distance);
			}
			return false;
		}

		if (ClampAuthoredScreenPosition(ScreenPos) && bLogWarnings)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ShotSolver: AnchorAtScreen ScreenPosition clamped to %.2f; authored value was outside the frustum-safe envelope."),
				ShotSolverScreenClampLimit);
		}

		const float SafeAspect = (FMath::IsFinite(AspectRatio) && AspectRatio > 1e-3f) ? AspectRatio : (16.f / 9.f);
		const float TanHalfVOR = TanHalfHOR / SafeAspect;
		const FVector CamAnchor(
			Distance,
			ScreenPos.X * 2.f * TanHalfHOR * Distance,
			ScreenPos.Y * 2.f * TanHalfVOR * Distance);
		OutCamPos = PlacementAnchorPos - AssumedRot.RotateVector(CamAnchor);
		return true;
	}

	FRotator SolveLookAtAnchorRotation(
		const FVector& CamPos,
		const FVector& AimAnchorPos,
		const FVector2D& AimScreenPosition,
		float RollRad,
		float TanHalfHOR,
		float AspectRatio,
		float FallbackYaw)
	{
		const float SafeAspect = (FMath::IsFinite(AspectRatio) && AspectRatio > 1e-3f) ? AspectRatio : (16.f / 9.f);
		const float CosR = FMath::Cos(RollRad);
		const float SinR = FMath::Sin(RollRad);
		const FVector2D PreRotated = PreRotateScreenForRoll(
			AimScreenPosition, CosR, SinR, SafeAspect);

		const FVector AimDir = AimAnchorPos - CamPos;
		auto [PitchDeg, YawDeg] = SolveCameraRotationForScreenTarget(
			TanHalfHOR, SafeAspect, AimDir,
			PreRotated.X, PreRotated.Y, FallbackYaw);

		return FRotator(PitchDeg, YawDeg, 0.f);
	}

	bool SolveAnchorAtScreenLookAtJointSeed(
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
		bool bLogWarnings)
	{
		if ((PlacementAnchorPos - AimAnchorPos).IsNearlyZero())
		{
			if (bLogWarnings)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ShotSolver: AnchorAtScreen with PlacementAnchor == AimAnchor "
					     "is degenerate on the first-frame seed; skipping pose update. "
					     "Switch to AnchorOrbit for single-anchor framing."));
			}
			return false;
		}

		if (ClampAuthoredScreenPosition(PlacementScreenPos) && bLogWarnings)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ShotSolver: AnchorAtScreen ScreenPosition clamped to %.2f; authored value was outside the frustum-safe envelope."),
				ShotSolverScreenClampLimit);
		}

		constexpr int32 MaxIterations = 24;
		constexpr float Relaxation = 0.7f;
		constexpr float ScreenTolerance = 5.e-4f;

		FRotator AssumedRot = InitialAssumedRot;
		const float RollRad = FMath::DegreesToRadians(EffectiveRollDeg);
		bool bHaveCandidate = false;

		for (int32 Iter = 0; Iter < MaxIterations; ++Iter)
		{
			FVector CandidatePos;
			if (!SolveAnchorAtScreenPos(
					PlacementAnchorPos, PlacementScreenPos,
					Distance, TanHalfHOR, AspectRatio,
					AssumedRot, CandidatePos, bLogWarnings))
			{
				return false;
			}

			FRotator CandidateRot = SolveLookAtAnchorRotation(
				CandidatePos, AimAnchorPos, AimScreenPos,
				RollRad, TanHalfHOR, AspectRatio);
			CandidateRot.Roll = EffectiveRollDeg;

			OutCamPos = CandidatePos;
			OutCamRot = CandidateRot;
			bHaveCandidate = true;

			FVector2D ProjectedPlacement;
			FVector2D ProjectedAim;
			const bool bPlacementProjects = ProjectWorldPointToScreen(
				PlacementAnchorPos, CandidatePos, CandidateRot,
				TanHalfHOR, AspectRatio, ProjectedPlacement);
			const bool bAimProjects = ProjectWorldPointToScreen(
				AimAnchorPos, CandidatePos, CandidateRot,
				TanHalfHOR, AspectRatio, ProjectedAim);
			if (bPlacementProjects && bAimProjects)
			{
				const float PlacementErrSq =
					(ProjectedPlacement - PlacementScreenPos).SizeSquared();
				const float AimErrSq =
					(ProjectedAim - AimScreenPos).SizeSquared();
				if (PlacementErrSq + AimErrSq <= ScreenTolerance * ScreenTolerance)
				{
					return true;
				}
			}

			AssumedRot = FQuat::Slerp(
				AssumedRot.Quaternion(),
				CandidateRot.Quaternion(),
				Relaxation).GetNormalized().Rotator();
		}

		return bHaveCandidate;
	}

	bool SolvePlacement(
		const FComposableCameraShot& Shot,
		float EffectiveDistance,
		float TanHalfHOR,
		float AspectRatio,
		FVector& OutCamPos,
		bool bLogWarnings)
	{
		const FShotPlacement& P = Shot.Placement;
		switch (P.Mode)
		{
		case EShotPlacementMode::AnchorOrbit:
			{
				FVector AnchorPos;
				if (!P.PlacementAnchor.ResolveWorldPosition(Shot.Targets, AnchorPos))
				{
					if (bLogWarnings)
					{
						UE_LOG(LogComposableCameraSystem, Warning,
							TEXT("ShotSolver: Placement.PlacementAnchor unresolvable; skipping pose update."));
					}
					return false;
				}
				const FQuat BasisQuat = ResolvePlacementBasis(Shot, bLogWarnings);
				const float SafeDistance = FMath::Max(EffectiveDistance, 1.f);
				OutCamPos = SolveAnchorOrbitPosition(
					AnchorPos, BasisQuat, SafeDistance,
					P.LocalCameraDirection, FVector2D::ZeroVector,
					TanHalfHOR, AspectRatio);
				return true;
			}

		case EShotPlacementMode::AnchorAtScreen:
			ensureMsgf(false,
				TEXT("SolvePlacement should not be called for AnchorAtScreen. Handled inline in SolveShot."));
			return false;

		case EShotPlacementMode::FixedWorldPosition:
			{
				OutCamPos = P.FixedWorldPosition;
				return true;
			}
		}
		return false;
	}

	bool SolveAim(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FVector2D& EffectiveAimScreenPos,
		float EffectiveRollDeg,
		float TanHalfHOR,
		float AspectRatio,
		FRotator& OutRot,
		bool bLogWarnings)
	{
		const FShotAim& A = Shot.Aim;

		if (A.Mode == EShotAimMode::NoOp)
		{
			OutRot = FRotator(0.f, 0.f, EffectiveRollDeg);
			return true;
		}

		FVector AimAnchorPos;
		if (!A.AimAnchor.ResolveWorldPosition(Shot.Targets, AimAnchorPos))
		{
			if (bLogWarnings)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ShotSolver: Aim.AimAnchor unresolvable; skipping pose update."));
			}
			return false;
		}

		switch (A.Mode)
		{
		case EShotAimMode::LookAtAnchor:
			{
				float FallbackYaw = 0.f;
				if (Shot.Placement.Mode == EShotPlacementMode::AnchorOrbit)
				{
					const FQuat BasisQuat = ResolvePlacementBasis(Shot, /*bLogWarnings=*/false);
					const float YawRad = FMath::DegreesToRadians(Shot.Placement.LocalCameraDirection.X);
					const FVector OrbitInwardWorld = -BasisQuat.RotateVector(FVector(FMath::Cos(YawRad), FMath::Sin(YawRad), 0.f));
					if (OrbitInwardWorld.SizeSquared2D() > UE_DOUBLE_KINDA_SMALL_NUMBER)
					{
						FallbackYaw = FRotator::NormalizeAxis(static_cast<float>(FMath::RadiansToDegrees(FMath::Atan2(OrbitInwardWorld.Y, OrbitInwardWorld.X))));
					}
				}
				const float RollRad = FMath::DegreesToRadians(EffectiveRollDeg);
				OutRot = SolveLookAtAnchorRotation(
					CamPos, AimAnchorPos, EffectiveAimScreenPos,
					RollRad, TanHalfHOR, AspectRatio, FallbackYaw);
				OutRot.Roll = EffectiveRollDeg;
				return true;
			}
		case EShotAimMode::NoOp:
			return true;
		}
		return false;
	}

	float SolvePerceptualUnionBoxFOV(
		const FVector& CameraPos,
		const FRotator& CameraRot,
		TConstArrayView<FComposableCameraShotTarget> Targets,
		float DesiredViewportFillRatio,
		float CurrentFOVDeg,
		float AspectRatio,
		const FFloatInterval& FOVClamp)
	{
		const float SafeCurrentFOV = FMath::Clamp(FMath::IsFinite(CurrentFOVDeg) && CurrentFOVDeg > 0.f ? CurrentFOVDeg : 79.f, 1.f, 179.f);
		const float SafeAspect = (FMath::IsFinite(AspectRatio) && AspectRatio > 1e-3f) ? AspectRatio : (16.f / 9.f);
		const float TanHalfHOR = FMath::Tan(FMath::DegreesToRadians(SafeCurrentFOV * 0.5f));

		struct FProj
		{
			FBox2D Box{ ForceInit };
			FVector2D Centroid{ FVector2D::ZeroVector };
			float Weight{ 0.f };
			bool bValid{ false };
		};
		TArray<FProj, TInlineAllocator<8>> Projections;
		Projections.Reserve(Targets.Num());

		float TotalWeight = 0.f;
		float MaxWeight = 0.f;

		for (const FComposableCameraShotTarget& T : Targets)
		{
			FProj P;

			const FVector Extent = T.GetEffectiveBoundsExtent();
			if (Extent.IsZero() || T.BoundsContributionWeight <= 0.f)
			{
				Projections.Add(P);
				continue;
			}

			FVector Pivot;
			if (!T.Target.ResolveWorldPoint(Pivot))
			{
				Projections.Add(P);
				continue;
			}

			const FBox WorldBox(Pivot - Extent, Pivot + Extent);
			FVector Vertices[8];
			WorldBox.GetVertices(Vertices);

			bool bAllOnScreen = true;
			FBox2D ViewportBox(ForceInit);
			for (int32 v = 0; v < 8; ++v)
			{
				FVector2D Screen;
				if (!ProjectWorldPointToScreen(Vertices[v], CameraPos, CameraRot,
					TanHalfHOR, SafeAspect, Screen))
				{
					bAllOnScreen = false;
					break;
				}
				ViewportBox += Screen;
			}

			if (!bAllOnScreen)
			{
				Projections.Add(P);
				continue;
			}

			P.Box = ViewportBox;
			P.Centroid = ViewportBox.GetCenter();
			P.Weight = T.BoundsContributionWeight;
			P.bValid = true;
			Projections.Add(P);

			TotalWeight += P.Weight;
			MaxWeight = FMath::Max(MaxWeight, P.Weight);
		}

		if (TotalWeight < UE_KINDA_SMALL_NUMBER || MaxWeight < UE_KINDA_SMALL_NUMBER)
		{
			return SafeCurrentFOV;
		}

		FVector2D ViewportCentroid = FVector2D::ZeroVector;
		for (const FProj& P : Projections)
		{
			if (P.bValid)
			{
				ViewportCentroid += P.Centroid * (P.Weight / TotalWeight);
			}
		}

		FBox2D PerceptualBox(ViewportCentroid, ViewportCentroid);
		for (const FProj& P : Projections)
		{
			if (!P.bValid)
			{
				continue;
			}
			const float Importance = P.Weight / MaxWeight;
			const FVector2D AdjCenter = FMath::Lerp(ViewportCentroid, P.Centroid, Importance);
			const FVector2D AdjExtents = (P.Box.Max - P.Box.Min) * 0.5f * Importance;
			PerceptualBox += FBox2D(AdjCenter - AdjExtents, AdjCenter + AdjExtents);
		}

		const FVector2D PercSize = PerceptualBox.Max - PerceptualBox.Min;
		const float ApparentSize = FMath::Max(PercSize.X, PercSize.Y);
		if (ApparentSize < UE_KINDA_SMALL_NUMBER)
		{
			return SafeCurrentFOV;
		}

		const float SafeFill = (FMath::IsFinite(DesiredViewportFillRatio) && DesiredViewportFillRatio > 1e-3f)
			? DesiredViewportFillRatio
			: 1e-3f;
		const float ScaleFactor = ApparentSize / SafeFill;
		const float NewHalfFOVTan = TanHalfHOR * ScaleFactor;
		const float NewFOVDeg = FMath::RadiansToDegrees(2.f * FMath::Atan(NewHalfFOVTan));

		const float RawLo = FMath::IsFinite(FOVClamp.Min) ? FOVClamp.Min : 1.f;
		const float RawHi = FMath::IsFinite(FOVClamp.Max) ? FOVClamp.Max : 179.f;
		const float SafeLo = FMath::Clamp(FMath::Min(RawLo, RawHi), 1.f, 179.f);
		const float SafeHi = FMath::Clamp(FMath::Max(RawLo, RawHi), SafeLo, 179.f);
		return FMath::Clamp(NewFOVDeg, SafeLo, SafeHi);
	}

	float SolveLens(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FRotator& CamRot,
		const FShotSolveContext& Context)
	{
		const FShotLens& L = Shot.Lens;
		if (L.FOVMode == EShotFOVMode::Manual)
		{
			const float RawManual = FMath::IsFinite(L.ManualFOV) ? L.ManualFOV : 79.f;
			return FMath::Clamp(RawManual, 1.f, 179.f);
		}
		return SolvePerceptualUnionBoxFOV(
			CamPos, CamRot, Shot.Targets, L.DesiredViewportFillRatio,
			Context.PreviousFrameFOV, Context.ViewportAspectRatio, L.FOVClamp);
	}

	float SolveFocus(
		const FComposableCameraShot& Shot,
		const FVector& CamPos,
		const FRotator& CamRot)
	{
		const FShotFocus& F = Shot.Focus;
		const auto OnAxisDepth = [&](const FVector& WorldPoint) -> float
		{
			const FVector Forward = CamRot.Vector();
			return FMath::Max(static_cast<float>(FVector::DotProduct(WorldPoint - CamPos, Forward)), 1.f);
		};

		const auto ResolveDepth = [&](const FComposableCameraAnchorSpec& Anchor) -> float
		{
			FVector Pos;
			if (Anchor.ResolveWorldPosition(Shot.Targets, Pos))
			{
				return OnAxisDepth(Pos);
			}
			return F.ManualDistance;
		};

		switch (F.Mode)
		{
		case EShotFocusMode::Manual:
			return F.ManualDistance;
		case EShotFocusMode::FollowPlacementAnchor:
			return ResolveDepth(Shot.Placement.PlacementAnchor);
		case EShotFocusMode::FollowAimAnchor:
			return ResolveDepth(Shot.Aim.AimAnchor);
		case EShotFocusMode::FollowCustomAnchor:
			return ResolveDepth(F.FocusAnchor);
		}
		return F.ManualDistance;
	}

	FShotSolveResult SolveShot(
		const FComposableCameraShot& Shot,
		const FShotSolveContext& Context,
		const FShotPriorPose* PriorPose,
		float DeltaTime)
	{
		FShotSolveResult R;
		R.Aperture = Shot.Lens.Aperture;

		FShotSolveContext SafeContext = Context;
		SafeContext.ViewportAspectRatio = (FMath::IsFinite(Context.ViewportAspectRatio) && Context.ViewportAspectRatio > 1e-3f)
			? Context.ViewportAspectRatio
			: (16.f / 9.f);
		SafeContext.PreviousFrameFOV = FMath::Clamp(
			FMath::IsFinite(Context.PreviousFrameFOV) && Context.PreviousFrameFOV > 0.f ? Context.PreviousFrameFOV : 79.f,
			1.f, 179.f);

		const float RawProjFOV = (Shot.Lens.FOVMode == EShotFOVMode::Manual)
			? Shot.Lens.ManualFOV
			: SafeContext.PreviousFrameFOV;
		const float EffectiveProjFOV = FMath::Clamp(
			FMath::IsFinite(RawProjFOV) && RawProjFOV > 0.f ? RawProjFOV : 79.f,
			1.f, 179.f);
		const float TanHalfHOR = FMath::Tan(FMath::DegreesToRadians(EffectiveProjFOV * 0.5f));

		R.FieldOfView = EffectiveProjFOV;
		R.FocusDistance = Shot.Focus.ManualDistance;

		const float AuthoredDistance = Shot.Placement.Distance;
		float EffectiveDistance = AuthoredDistance;
		if (PriorPose != nullptr && PriorPose->LastDistance > 0.f
			&& Shot.Placement.DistanceSpeed > 0.f && DeltaTime > 0.f)
		{
			EffectiveDistance = FMath::FInterpTo(
				PriorPose->LastDistance, AuthoredDistance,
				DeltaTime, Shot.Placement.DistanceSpeed);
		}
		EffectiveDistance = FMath::Max(EffectiveDistance, 1.f);
		R.EffectiveDistance = EffectiveDistance;

		const float AuthoredRoll = Shot.Roll;
		float EffectiveRoll = AuthoredRoll;
		if (PriorPose != nullptr
			&& PriorPose->LastRoll != TNumericLimits<float>::Max()
			&& Shot.RollSpeed > 0.f && DeltaTime > 0.f)
		{
			EffectiveRoll = DampAngleDeg(
				PriorPose->LastRoll, AuthoredRoll, DeltaTime, Shot.RollSpeed);
		}

		const FVector2D EffectiveAimScreen = (PriorPose != nullptr)
			? ResolveEffectiveScreenTarget(
				Shot.Aim.AimAnchor, Shot.Targets,
				Shot.Aim.ScreenPosition, Shot.Aim.AimZones,
				*PriorPose, TanHalfHOR, SafeContext.ViewportAspectRatio, DeltaTime)
			: Shot.Aim.ScreenPosition;

		const FVector2D EffectivePlacementScreen = (PriorPose != nullptr
			&& Shot.Placement.Mode == EShotPlacementMode::AnchorAtScreen)
			? ResolveEffectiveScreenTarget(
				Shot.Placement.PlacementAnchor, Shot.Targets,
				Shot.Placement.ScreenPosition, Shot.Placement.PlacementZones,
				*PriorPose, TanHalfHOR, SafeContext.ViewportAspectRatio, DeltaTime)
			: Shot.Placement.ScreenPosition;

		if (Shot.Placement.Mode == EShotPlacementMode::AnchorAtScreen)
		{
			FVector PlacementAnchorPos;
			if (!Shot.Placement.PlacementAnchor.ResolveWorldPosition(Shot.Targets, PlacementAnchorPos))
			{
				if (Context.bLogWarnings)
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("ShotSolver: Placement.PlacementAnchor unresolvable; skipping pose update."));
				}
				return R;
			}
			const float SafeDistance = EffectiveDistance;

			FRotator AssumedRot;
			bool bSolvedAnchorAtScreenJointSeed = false;
			if (Shot.Aim.Mode == EShotAimMode::NoOp)
			{
				AssumedRot = FRotator(0.f, 0.f, EffectiveRoll);
			}
			else
			{
				if (PriorPose != nullptr)
				{
					AssumedRot = PriorPose->Rotation;
				}
				else
				{
					FVector AimAnchorPosForSeed;
					if (!Shot.Aim.AimAnchor.ResolveWorldPosition(Shot.Targets, AimAnchorPosForSeed))
					{
						if (Context.bLogWarnings)
						{
							UE_LOG(LogComposableCameraSystem, Warning,
								TEXT("ShotSolver: Aim.AimAnchor unresolvable; skipping pose update."));
						}
						return R;
					}
					const FVector A2P = PlacementAnchorPos - AimAnchorPosForSeed;
					if (A2P.IsNearlyZero())
					{
						if (Context.bLogWarnings)
						{
							UE_LOG(LogComposableCameraSystem, Warning,
								TEXT("ShotSolver: AnchorAtScreen with PlacementAnchor == AimAnchor "
								     "is degenerate on the first-frame seed; skipping pose update. "
								     "Switch to AnchorOrbit for single-anchor framing."));
						}
						return R;
					}
					const FVector InitForward = (-A2P).GetSafeNormal();
					AssumedRot = FRotationMatrix::MakeFromX(InitForward).Rotator();
					AssumedRot.Roll = EffectiveRoll;

					if (!SolveAnchorAtScreenLookAtJointSeed(
							PlacementAnchorPos, AimAnchorPosForSeed,
							EffectivePlacementScreen, EffectiveAimScreen,
							SafeDistance, EffectiveRoll,
							TanHalfHOR, SafeContext.ViewportAspectRatio,
							AssumedRot,
							R.CameraPosition, R.CameraRotation,
							SafeContext.bLogWarnings))
					{
						return R;
					}
					bSolvedAnchorAtScreenJointSeed = true;
				}
			}

			if (!bSolvedAnchorAtScreenJointSeed)
			{
				if (!SolveAnchorAtScreenPos(
						PlacementAnchorPos, EffectivePlacementScreen,
						SafeDistance, TanHalfHOR, SafeContext.ViewportAspectRatio,
						AssumedRot,
						R.CameraPosition,
						SafeContext.bLogWarnings))
				{
					return R;
				}

				if (Shot.Aim.Mode == EShotAimMode::NoOp)
				{
					R.CameraRotation = AssumedRot;
				}
				else
				{
					if (!SolveAim(Shot, R.CameraPosition, EffectiveAimScreen,
							EffectiveRoll, TanHalfHOR, SafeContext.ViewportAspectRatio,
							R.CameraRotation, SafeContext.bLogWarnings))
					{
						return R;
					}
				}
			}
		}
		else
		{
			if (!SolvePlacement(Shot, EffectiveDistance,
					TanHalfHOR, SafeContext.ViewportAspectRatio, R.CameraPosition,
					SafeContext.bLogWarnings))
			{
				return R;
			}
			if (!SolveAim(Shot, R.CameraPosition, EffectiveAimScreen,
					EffectiveRoll, TanHalfHOR, SafeContext.ViewportAspectRatio,
					R.CameraRotation, SafeContext.bLogWarnings))
			{
				return R;
			}
		}

		R.FieldOfView = SolveLens(Shot, R.CameraPosition, R.CameraRotation, SafeContext);

		if (PriorPose != nullptr && PriorPose->LastFOV > 0.f
			&& Shot.Lens.FOVSpeed > 0.f && DeltaTime > 0.f)
		{
			R.FieldOfView = FMath::FInterpTo(
				PriorPose->LastFOV, R.FieldOfView,
				DeltaTime, Shot.Lens.FOVSpeed);
		}

		R.FocusDistance = SolveFocus(Shot, R.CameraPosition, R.CameraRotation);

		R.bValid = true;
		return R;
	}
} // namespace ComposableCameraSystem::ShotSolver
