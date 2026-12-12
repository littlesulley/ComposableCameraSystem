// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraShotEditorViewportClient.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Animation/SkeletalMeshActor.h"
#include "CineCameraComponent.h"
#include "ComposableCameraSystemEditorModule.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotTarget.h"
#include "Editor.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "ISequencer.h"
#include "Math/ComposableCameraMath.h"
#include "Math/ComposableCameraShotSolver.h"
#include "Modules/ModuleManager.h"
#include "MovieSceneObjectBindingID.h"
#include "MovieSceneSequence.h"
#include "PreviewScene.h"
#include "ScopedTransaction.h"
#include "SEditorViewport.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/ComposableCameraShotViewportDisplayUtils.h"

#define LOCTEXT_NAMESPACE "ComposableCameraShotEditorViewportClient"

namespace
{
	FProperty* ResolveShotEditorProperty(UObject* Host, FComposableCameraShot* /*Shot*/)
	{
		return Host ? Host->GetClass()->FindPropertyByName(TEXT("Shot")) : nullptr;
	}
}

FComposableCameraShotEditorViewportClient::FComposableCameraShotEditorViewportClient(FPreviewScene* InPreviewScene,
	const TSharedRef<SEditorViewport>& InEditorViewportWidget)
	: FEditorViewportClient(/*InModeTools=*/nullptr, InPreviewScene, InEditorViewportWidget)
	, PreviewScene(InPreviewScene)
{
	// Render camera output without editor-only collision shapes, selection or component helpers.
	SetViewMode(VMI_Lit);
	SetGameView(true);
	ComposableCameraSystem::ShotViewportDisplay::ConfigurePreviewFlags(EngineShowFlags, bUseLevelWorld);

	// Realtime: solver-driven camera needs a tick every frame even without input.
	SetRealtime(true);
	CachedHandles.Reserve(19); // Two anchors, eight edges each, plus one orbit control.

	// Force horizontal-FOV-locked aspect handling so the renderer's projection
	// stays in lockstep with the solver's math. Without this, the renderer
	// reads `ULevelEditorViewportSettings::AspectRatioAxisConstraint` (a global
	// editor preference, often `AspectRatio_MajorAxisFOV` by default) which
	// FLIPS the interpretation of `ViewFOV` between H-FOV and V-FOV when the
	// viewport's aspect crosses 1.0 (taller than wide -> treats ViewFOV as
	// V-FOV; wider than tall->H-FOV). Our solver always treats `ViewFOV` as
	// H-FOV, so the flip causes pivot drift on viewport resize.
	//
	// The override is only honored when `bUseControllingActorViewInfo == true`
	// (per `EditorViewportClient.cpp:1043-1046`), so we have to opt into the
	// "controlling actor" code path. That path uses `ControllingActorViewInfo`
	// (an FMinimalViewInfo) for the projection matrix; ViewLocation / Rotation
	// still flow from `SetViewLocation` / `SetViewRotation` via the shared
	// `ViewTransform` member, so we keep using those. FOV however must be set
	// on `ControllingActorViewInfo.FOV` to participate (see Tick).
	bUseControllingActorViewInfo = true;
	ControllingActorViewInfo.bConstrainAspectRatio = true;
	ControllingActorViewInfo.AspectRatio = GetCameraAspectRatio();
	ControllingActorAspectRatioAxisConstraint = AspectRatio_MaintainXFOV;

	// Post-process injection path. With bUseControllingActorViewInfo=true,
	// the engine routes post-process through
	// `ControllingActorViewInfo.PostProcessSettings` at weight
	// `ControllingActorViewInfo.PostProcessBlendWeight` (default 0 - i.e.,
	// no contribution unless we opt in). The virtual `OverridePostProcessSettings`
	// hook is the OTHER branch (only fires when bUseControllingActorViewInfo
	// is false), so we can't rely on it here. Set blend weight to 1 so our
	// per-frame DoF writes (RunSolverAndDriveCamera) actually take effect.
	ControllingActorViewInfo.PostProcessBlendWeight = 1.f;

	// Sane initial pose so the viewport isn't staring at the world origin
	// before any Shot is bound. Looks at the origin from a 3/4 angle.
	SetViewLocation(FVector(-400.f, -400.f, 200.f));
	SetViewRotation(FRotator(-15.f, 45.f, 0.f));

	// Default FOV - overridden by solver once a Shot is bound. Set both
	// `ViewFOV` (used by stat widgets / culling) and `ControllingActorViewInfo.FOV`
	// (used by the projection matrix because of `bUseControllingActorViewInfo`).
	ViewFOV = 79.f;
	ControllingActorViewInfo.FOV = 79.f;

	// Listener position is meaningless for a non-game preview.
	bSetListenerPosition = false;
}

FComposableCameraShotEditorViewportClient::~FComposableCameraShotEditorViewportClient()
{
	// Note: NOT clearing `Viewport` here - the SShotEditorViewport widget does
	// it in its own destructor BEFORE this destructor fires (see research Q7).
	//
	// Note: NOT calling DestroyProxies() here either - by the time this
	// destructor runs, the owning widget's PreviewScene member may already
	// be dead. The widget's destructor calls ReleaseSceneResources() while
	// the scene is still alive. Reaching this destructor with proxies still
	// in ProxyActors would mean someone built a client without the standard
	// widget host - defensive no-op rather than risk Proxy->Destroy() on a
	// dead world.
	ProxyActors.Reset();
}

void FComposableCameraShotEditorViewportClient::ReleaseSceneResources()
{
	DestroyProxies();
	// Drop ActiveShot too so any straggler tick before the destructor runs
	// (Slate paint between widget destructor and base destructor) can't try
	// to drive a now-orphaned scene.
	ActiveShot = nullptr;
	ActiveHost = nullptr;
	LastRebuiltHost = nullptr;
	bCachedDoFValid = false;

	// D.4: close any in-flight drag transaction. Idempotent - the destructor
	// handles cleanup if the editor was torn down mid-drag.
	DragTransaction.Reset();
	ActiveDragHandleType = EHandleType::None;
	bOrbitDragChanged = false;
	bSubjectDragChanged = false;
	ActiveSubjectHandle = {};
	bActiveDragIsZoneEdge = false;
	ActiveDragZoneIsSoft = false;
	ActiveDragZoneEdgeIndex = -1;
	bHoveredIsZoneEdge = false;
	HoveredZoneIsSoft = false;
	HoveredZoneEdgeIndex = -1;
	CachedHandles.Reset();

	// Same cleanup for any in-flight Alt+RMB Roll drag.
	RollTransaction.Reset();
	bRollDragActive = false;
	PreviewScene = nullptr;
}

void FComposableCameraShotEditorViewportClient::SetMode(EShotEditorMode InMode)
{
	if (CurrentMode != InMode) { EndDrag(); EndRollDrag(); }
	CurrentMode = InMode;
}

void FComposableCameraShotEditorViewportClient::SetShowDiagnosticHud(bool bInShowDiagnosticHud)
{
	bShowDiagnosticHud = bInShowDiagnosticHud;
	Invalidate(false, false);
}

void FComposableCameraShotEditorViewportClient::SetShowCompositionGuides(bool bInShowCompositionGuides)
{
	bShowCompositionGuides = bInShowCompositionGuides;
	if (!bShowCompositionGuides)
	{
		EndDrag();
		CachedHandles.Reset();
		HoveredHandleType = EHandleType::None;
		bHoveredIsZoneEdge = false;
		HoveredZoneIsSoft = false;
		HoveredZoneEdgeIndex = -1;
	}
	Invalidate(false, false);
}

void FComposableCameraShotEditorViewportClient::SetActiveShot(FComposableCameraShot* InShot, UObject* InHost)
{
	PreviewDiagnostic = {};
	if (ActiveShot != InShot || ActiveHost.Get() != InHost)
	{
		EndDrag();
		EndRollDrag();
		CachedHandles.Reset();
	}
	LastRebuiltHost = nullptr;
	bEffectiveShotCacheValid = false;
	ActiveShot = InShot;
	ActiveHost = InHost;
	if (ActiveShot) CachedHandles.Reserve(19 + 9 * ActiveShot->Targets.Num());

	// Drop the framing-zone prior-pose cache when the bound Shot changes -
	// projecting the new shot's anchors through the previous shot's pose
	// would either NaN the zone math (anchor behind camera) or produce a
	// visible one-frame glitch. The next valid solve hard-seeds a fresh
	// prior. Cleared unconditionally because we have no cheap way to tell
	// "is this the same Shot pointer pointing at semantically-identical
	// data" - a swap-host call with the same backing pointer is the
	// degenerate case where the clear is harmless (next solve re-seeds
	// to the same value).
	bHasCachedPriorPose = false;

	// Don't rebuild here synchronously - Tick() will detect the host change
	// and rebuild on next frame. Avoids reentrancy if SetActiveShot is called
	// from a Slate paint pass.
}

void FComposableCameraShotEditorViewportClient::SetAuthoringSession(TSharedPtr<FComposableCameraShotAuthoringSession> Session)
{
	AuthoringSession = Session;
}

#if WITH_DEV_AUTOMATION_TESTS
void FComposableCameraShotEditorViewportClient::SetOutputCameraForTesting(UCineCameraComponent* InCam)
{
	OutputCamera = InCam;
}
#endif

UWorld* FComposableCameraShotEditorViewportClient::GetWorld() const
{
	if (bUseLevelWorld)
	{
		if (const UCineCameraComponent* Camera = OutputCamera.Get()) return Camera->GetWorld();
		if (GEditor) return GEditor->GetEditorWorldContext().World();
	}
	return FEditorViewportClient::GetWorld();
}

float FComposableCameraShotEditorViewportClient::GetCameraAspectRatio() const
{
	if (const auto Session = AuthoringSession.Pin()) return Session->GetPreviewAspectRatio();
	return ComposableCameraSystem::ShotViewportDisplay::CameraAspectRatio(OutputCamera.Get());
}

FIntRect FComposableCameraShotEditorViewportClient::GetRenderRect() const
{
	if (!Viewport) return FIntRect(0, 0, 16, 9);
	const FIntPoint Size = Viewport->GetSizeXY();
	if (Size.X <= 0 || Size.Y <= 0) return FIntRect(0, 0, 16, 9);
	return Viewport->CalculateViewExtents(GetCameraAspectRatio(), FIntRect(FIntPoint::ZeroValue, Size));
}

FIntPoint FComposableCameraShotEditorViewportClient::GetRenderSize() const
{
	return GetRenderRect().Size();
}

bool FComposableCameraShotEditorViewportClient::ShowFollowHandle() const
{
	const auto Session = AuthoringSession.Pin();
	return HasValidActiveShot() && ComposableCameraSystem::ShotViewportDisplay::ShowFollowHandle(*ActiveShot,
		Session && Session->bShowFollowGuide);
}

bool FComposableCameraShotEditorViewportClient::ShowLookAtHandle() const
{
	const auto Session = AuthoringSession.Pin();
	return HasValidActiveShot() && ComposableCameraSystem::ShotViewportDisplay::ShowLookAtHandle(*ActiveShot,
		Session && Session->bShowLookAtGuide);
}

bool FComposableCameraShotEditorViewportClient::ShowOrbitControl() const
{
	const auto Session = AuthoringSession.Pin();
	return HasValidActiveShot() && ComposableCameraSystem::ShotViewportDisplay::ShowOrbitControl(*ActiveShot,
		Session && Session->bShowFollowGuide);
}

bool FComposableCameraShotEditorViewportClient::IsEditingGesture() const
{
	return ActiveDragHandleType != EHandleType::None || bRollDragActive;
}

void FComposableCameraShotEditorViewportClient::NotifyInteractiveEdit()
{
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin()) Session->Changed();
	bEffectiveShotCacheValid = false;
}

void FComposableCameraShotEditorViewportClient::NotifyCommittedEdit()
{
	bEffectiveShotCacheValid = false;
	const auto Session = AuthoringSession.Pin();
	if (Session && Session->GetShot() == ActiveShot && Session->GetHost() == ActiveHost.Get())
	{
		Session->NotifyViewportValueCommit();
		return;
	}
	// Legacy direct viewport binding still receives the outer property event.
	if (UObject* Host = ActiveHost.Get())
	{
		if (FProperty* Property = ResolveShotEditorProperty(Host, ActiveShot))
		{
			FPropertyChangedEvent Event(Property, EPropertyChangeType::ValueSet);
			Host->PostEditChangeProperty(Event);
		}
		Host->MarkPackageDirty();
	}
}

void FComposableCameraShotEditorViewportClient::Tick(float DeltaSeconds)
{
	FEditorViewportClient::Tick(DeltaSeconds);
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin())
	{
		OutputCamera = Session->GetOutputCamera();
		if (bUseLevelWorld != Session->bUseLevelWorld)
		{
			bUseLevelWorld = Session->bUseLevelWorld;
			ComposableCameraSystem::ShotViewportDisplay::ConfigurePreviewFlags(EngineShowFlags, bUseLevelWorld);
			DestroyProxies();
			LastRebuiltHost = nullptr;
		}
	}

	// Polish P.2 - invalidate the per-frame `BuildEffectiveShotForPreview`
	// cache at the start of each tick. Subsequent paint-time callers (HUD,
	// 3D wire BBs, handles, hover tooltip, etc.) within this frame share
	// a single override-resolution pass through the cache.
	bEffectiveShotCacheValid = false;
	bEffectiveShotCacheBuiltOk = false;

	// First-frame guard (research Q7) - Viewport is null until after the
	// SEditorViewport::Construct returns and the FSceneViewport is created.
	if (Viewport == nullptr)
	{
		return;
	}

	// Liveness guard: host UObject was destroyed (Type Asset closed, GC swept).
	// Drop the raw Shot pointer to avoid dangling reads.
	if (ActiveShot && !ActiveHost.IsValid())
	{
		if (ActiveDragHandleType != EHandleType::None)
		{
			if (DragTransaction) DragTransaction->Cancel();
			DragTransaction.Reset();
			ActiveDragHandleType = EHandleType::None;
			bOrbitDragChanged = false;
			bSubjectDragChanged = false;
			ActiveSubjectHandle = {};
		}
		if (RollTransaction) RollTransaction->Cancel();
		RollTransaction.Reset();
		bRollDragActive = false;
		ActiveShot = nullptr;
		DestroyProxies();
		LastRebuiltHost = nullptr;
		bCachedDoFValid = false;
		return;
	}

	if (!ActiveShot)
	{
		if (const auto Session = AuthoringSession.Pin(); Session && Session->IsGenericInstance())
		{ RunSolverAndDriveCamera(DeltaSeconds); return; }
		// No Shot to drive camera with - leave camera where the user (or
		// the default ctor pose) put it. Proxies were cleared on detach.
		bCachedDoFValid = false;
		return;
	}
	if (const auto Session = AuthoringSession.Pin(); Session && !Session->CanEdit())
	{
		// Preserve values authored before locking, but stop every captured writer.
		EndDrag();
		EndRollDrag();
	}
	if (ActiveDragHandleType == EHandleType::PlacementAnchor && !ShowFollowHandle()) EndDrag();
	if (ActiveDragHandleType == EHandleType::OrbitDirection)
	{
		const auto Session = AuthoringSession.Pin();
		if (!ShowOrbitControl() || !bShowCompositionGuides || CurrentMode != EShotEditorMode::Drag || (Session && !Session->CanEdit())) EndDrag();
	}
	if (ActiveDragHandleType == EHandleType::SubjectOffsetAxis || ActiveDragHandleType == EHandleType::SubjectBoundsFace)
	{
		const auto Session = AuthoringSession.Pin();
		if (!IsSubjectHandleValid(ActiveSubjectHandle) || !bShowCompositionGuides || CurrentMode != EShotEditorMode::Drag || (Session && !Session->CanEdit())) EndDrag();
	}
	// Capacity grows only after a structural subject-count change; painting never reallocates the hit cache.
	if (CachedHandles.Max() < 19 + 9 * ActiveShot->Targets.Num()) CachedHandles.Reserve(19 + 9 * ActiveShot->Targets.Num());
	if (bUseLevelWorld)
	{
		RunSolverAndDriveCamera(DeltaSeconds);
		return;
	}

	// Rebuild proxies on host change OR Targets count drift OR per-target
	// source actor / preview mesh identity change. The third check catches the
	// "designer just picked an Actor for an existing Target" path - count
	// is unchanged and host is unchanged, but the cylinder fallback proxy
	// from the null-actor moment needs to upgrade to SkelMesh / StaticMesh.
	const bool bHostChanged = (LastRebuiltHost != ActiveHost);
	const bool bCountDrift = (ProxyActors.Num() != ActiveShot->Targets.Num());
	bool bSourceDrift = false;
	if (!bHostChanged && !bCountDrift)
	{
		const int32 N = ActiveShot->Targets.Num();
		if (LastResolvedSources.Num() != N || LastResolvedPreviewMeshes.Num() != N || LastResolvedComponentNames.Num() != N)
		{
			bSourceDrift = true;
		}
		else
		{
			for (int32 i = 0; i < N; ++i)
			{
				const AActor* Now = ResolveSourceActorForTargetIndex(i);
				const AActor* Then = LastResolvedSources[i].Get();
				const USkeletalMesh* PreviewNow = ResolvePreviewMeshForTargetIndex(i);
				const USkeletalMesh* PreviewThen = LastResolvedPreviewMeshes[i].Get();
				if (Now != Then || PreviewNow != PreviewThen || LastResolvedComponentNames[i] != ActiveShot->Targets[i].Target.ComponentName)
				{
					bSourceDrift = true;
					break;
				}
			}
		}
	}
	if (bHostChanged || bCountDrift || bSourceDrift)
	{
		RebuildProxies();
	}

	SyncProxyTransforms();

	// Solver runs in all modes - lens parameters (FOV / Aperture /
	// FocusDistance) are always Shot-data-driven so designer's lens edits in
	// the Details panel take effect regardless of mode. Camera pose is mode-
	// specific: Drag honors solver pose; Free preserves user camera pose.
	RunSolverAndDriveCamera(DeltaSeconds);
}

void FComposableCameraShotEditorViewportClient::ResetViewToShot()
{
	const EShotEditorMode SavedMode = CurrentMode;
	CurrentMode = EShotEditorMode::Drag;
	RunSolverAndDriveCamera(/*DeltaSeconds=*/0.f);
	CurrentMode = SavedMode;
}

EShotEditorReverseSolveStatus FComposableCameraShotEditorViewportClient::DiagnoseReverseSolveCurrentCamera() const
{
	if (!HasValidActiveShot())
	{
		return EShotEditorReverseSolveStatus::NoActiveShot;
	}
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin(); Session && !Session->CanEdit()) return EShotEditorReverseSolveStatus::SourceReadOnly;

	FComposableCameraShot EffectiveShot;
	if (!BuildEffectiveShotForPreview(EffectiveShot))
	{
		return EShotEditorReverseSolveStatus::EffectiveShotInvalid;
	}

	FVector PlacementAnchorWorld;
	if (!EffectiveShot.Placement.PlacementAnchor.ResolveWorldPosition(EffectiveShot.Targets, PlacementAnchorWorld))
	{
		return EShotEditorReverseSolveStatus::PlacementAnchorUnresolvable;
	}

	FVector AimAnchorWorld;
	if (!EffectiveShot.Aim.AimAnchor.ResolveWorldPosition(EffectiveShot.Targets, AimAnchorWorld))
	{
		return EShotEditorReverseSolveStatus::AimAnchorUnresolvable;
	}

	if (EffectiveShot.Placement.Mode == EShotPlacementMode::AnchorAtScreen)
	{
		const FVector CameraPosition = GetViewLocation();
		const FRotator CameraRotation = GetViewRotation();
		const FVector PlacementAnchorCameraSpace =
			CameraRotation.UnrotateVector(PlacementAnchorWorld - CameraPosition);
		if (PlacementAnchorCameraSpace.X <= UE_KINDA_SMALL_NUMBER)
		{
			return EShotEditorReverseSolveStatus::PlacementAnchorBehindCamera;
		}
	}

	return EShotEditorReverseSolveStatus::Ok;
}

bool FComposableCameraShotEditorViewportClient::CanReverseSolveCurrentCamera() const
{
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin(); Session && !Session->CanEdit()) return false;
	return DiagnoseReverseSolveCurrentCamera() == EShotEditorReverseSolveStatus::Ok;
}

FText ShotEditorReverseSolveStatusToText(EShotEditorReverseSolveStatus Status)
{
	switch (Status)
	{
	case EShotEditorReverseSolveStatus::Ok:
		return FText::GetEmpty();
	case EShotEditorReverseSolveStatus::NoActiveShot:
		return LOCTEXT("ReverseSolveStatus_NoActiveShot",
			"No Shot is bound to the editor.");
	case EShotEditorReverseSolveStatus::EffectiveShotInvalid:
		return LOCTEXT("ReverseSolveStatus_EffectiveShotInvalid",
			"Shot data could not be resolved (binding overrides may be incomplete).");
	case EShotEditorReverseSolveStatus::PlacementAnchorUnresolvable:
		return LOCTEXT("ReverseSolveStatus_PlacementAnchorUnresolvable",
			"Placement anchor is unresolvable - assign a valid Target to the Placement layer.");
	case EShotEditorReverseSolveStatus::AimAnchorUnresolvable:
		return LOCTEXT("ReverseSolveStatus_AimAnchorUnresolvable",
			"Aim anchor is unresolvable - assign a valid Target to the Aim layer.");
	case EShotEditorReverseSolveStatus::PlacementAnchorBehindCamera:
		return LOCTEXT("ReverseSolveStatus_PlacementAnchorBehindCamera",
			"Placement anchor is at or behind the camera - move the camera so the anchor is in front of it.");
	case EShotEditorReverseSolveStatus::SourceReadOnly:
		return LOCTEXT("ReverseSolveStatus_SourceReadOnly", "The Shot section or its sequence is locked.");
	}
	return FText::GetEmpty();
}

bool FComposableCameraShotEditorViewportClient::ReverseSolveCurrentCameraToShot()
{
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin(); Session && !Session->CanEdit()) return false;
	using namespace ComposableCameraSystem::ShotSolver;

	if (!Viewport)
	{
		return false;
	}

	const EShotEditorReverseSolveStatus Status = DiagnoseReverseSolveCurrentCamera();
	if (Status != EShotEditorReverseSolveStatus::Ok)
	{
		UE_LOG(LogComposableCameraSystemEditor, Warning,
			TEXT("ShotEditor: reverse-solve aborted - %s"),
			*ShotEditorReverseSolveStatusToText(Status).ToString());
		return false;
	}

	FComposableCameraShot EffectiveShot;
	BuildEffectiveShotForPreview(EffectiveShot);

	FVector PlacementAnchorWorld;
	FVector AimAnchorWorld;
	EffectiveShot.Placement.PlacementAnchor.ResolveWorldPosition(EffectiveShot.Targets, PlacementAnchorWorld);
	EffectiveShot.Aim.AimAnchor.ResolveWorldPosition(EffectiveShot.Targets, AimAnchorWorld);

	const FVector CameraPosition = GetViewLocation();
	const FRotator CameraRotation = GetViewRotation();
	const float FieldOfView = ViewFOV;
	const float ViewportAspectRatio = GetCameraAspectRatio();
	const float TanHalfHorizontalFOV = FMath::Tan(FMath::DegreesToRadians(FieldOfView * 0.5f));
	const float TanHalfVerticalFOV = TanHalfHorizontalFOV / ViewportAspectRatio;

	const EShotPlacementMode PlacementMode = EffectiveShot.Placement.Mode;

	float NewDistance = ActiveShot->Placement.Distance;
	FVector2D NewLocalCameraDirection = ActiveShot->Placement.LocalCameraDirection;
	FVector2D NewPlacementScreenPosition = ActiveShot->Placement.ScreenPosition;
	FVector NewFixedWorldPosition = ActiveShot->Placement.FixedWorldPosition;

	switch (PlacementMode)
	{
	case EShotPlacementMode::AnchorOrbit:
		{
			const FVector AnchorToCamera = CameraPosition - PlacementAnchorWorld;
			NewDistance = FMath::Clamp(static_cast<float>(AnchorToCamera.Length()),
				FShotPlacement::MinDistance, FShotPlacement::MaxDistance);
			const FVector DirectionWorld = (NewDistance > UE_KINDA_SMALL_NUMBER)
				? AnchorToCamera / NewDistance
				: FVector(1.f, 0.f, 0.f);

			const FQuat Basis = ResolvePlacementBasis(EffectiveShot);
			const FVector DirectionLocal = Basis.Inverse().RotateVector(DirectionWorld);

			NewLocalCameraDirection.X =
				FMath::RadiansToDegrees(FMath::Atan2(DirectionLocal.Y, DirectionLocal.X));
			NewLocalCameraDirection.Y =
				FMath::RadiansToDegrees(FMath::Asin(FMath::Clamp(DirectionLocal.Z, -1.f, 1.f)));
			break;
		}

	case EShotPlacementMode::AnchorAtScreen:
		{
			const FVector PlacementAnchorCameraSpace =
				CameraRotation.UnrotateVector(PlacementAnchorWorld - CameraPosition);
			NewDistance = FMath::Clamp(static_cast<float>(PlacementAnchorCameraSpace.X),
				FShotPlacement::MinDistance, FShotPlacement::MaxDistance);
			NewPlacementScreenPosition.X =
				FMath::Clamp(static_cast<float>(PlacementAnchorCameraSpace.Y
					/ (2.f * TanHalfHorizontalFOV * PlacementAnchorCameraSpace.X)), -0.5f, 0.5f);
			NewPlacementScreenPosition.Y =
				FMath::Clamp(static_cast<float>(PlacementAnchorCameraSpace.Z
					/ (2.f * TanHalfVerticalFOV * PlacementAnchorCameraSpace.X)), -0.5f, 0.5f);
			break;
		}

	case EShotPlacementMode::FixedWorldPosition:
		NewFixedWorldPosition = CameraPosition;
		break;
	}

	FVector2D NewAimScreenPosition = ActiveShot->Aim.ScreenPosition;
	if (EffectiveShot.Aim.Mode == EShotAimMode::LookAtAnchor)
	{
		FVector2D ProjectedAimScreenPosition;
		if (ComposableCameraSystem::ProjectWorldPointToScreen(AimAnchorWorld,
			CameraPosition,
			CameraRotation,
			TanHalfHorizontalFOV,
			ViewportAspectRatio,
			ProjectedAimScreenPosition))
		{
			NewAimScreenPosition.X = FMath::Clamp(ProjectedAimScreenPosition.X, -0.5f, 0.5f);
			NewAimScreenPosition.Y = FMath::Clamp(ProjectedAimScreenPosition.Y, -0.5f, 0.5f);
		}
	}

	{
		FScopedTransaction ReverseSolveTransaction(
			LOCTEXT("ReverseSolveCamera", "Save Camera Framing as Shot Params"));

		UObject* Host = ActiveHost.Get();
		if (Host)
		{
			SaveToTransactionBuffer(Host, /*bMarkDirty=*/false);
		}

		switch (PlacementMode)
		{
		case EShotPlacementMode::AnchorOrbit:
			ActiveShot->Placement.Distance = NewDistance;
			ActiveShot->Placement.LocalCameraDirection = NewLocalCameraDirection;
			break;
		case EShotPlacementMode::AnchorAtScreen:
			ActiveShot->Placement.Distance = NewDistance;
			ActiveShot->Placement.ScreenPosition = NewPlacementScreenPosition;
			break;
		case EShotPlacementMode::FixedWorldPosition:
			ActiveShot->Placement.FixedWorldPosition = NewFixedWorldPosition;
			break;
		}

		ActiveShot->Aim.ScreenPosition = NewAimScreenPosition;
		ActiveShot->Roll = FMath::UnwindDegrees(CameraRotation.Roll);

		if (ActiveShot->Lens.FOVMode == EShotFOVMode::Manual)
		{
			ActiveShot->Lens.ManualFOV = FieldOfView;
		}

		NotifyCommittedEdit();
	}

	return true;
}


#undef LOCTEXT_NAMESPACE
