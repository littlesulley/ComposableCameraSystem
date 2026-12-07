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
#include "MovieScene/MovieSceneComposableCameraShotSection.h"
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
	template <typename T> T* ResolveSourceMesh(AActor* Actor, FName Name)
	{
		if (!Actor) return nullptr;
		if (Name.IsNone()) return Actor->FindComponentByClass<T>();
		for (UActorComponent* Component : Actor->GetComponents())
			if (Component && Component->GetFName() == Name) return Cast<T>(Component);
		return nullptr;
	}
	/** UE's "BasicShapes" cylinder is 100uu x 100uu (XY x Z). To approximate
	 * a 1.7m x 0.34m character capsule, scale (0.7, 0.7, 1.8) -> 70uu wide,
	 * 180uu tall. Close enough as a stand-in for Targets that aren't backed
	 * by a SkeletalMesh / StaticMesh source. */
	const FVector kCapsuleFallbackScale(0.7f, 0.7f, 1.8f);
	const TCHAR* const kCapsuleFallbackMeshPath = TEXT("/Engine/BasicShapes/Cylinder.Cylinder");


	FProperty* ResolveShotEditorProperty(UObject* Host, FComposableCameraShot* Shot)
	{
		if (!Host)
		{
			return nullptr;
		}
		if (UMovieSceneComposableCameraShotSection* Section =
				Cast<UMovieSceneComposableCameraShotSection>(Host))
		{
			if (Shot == &Section->InlineShot)
			{
				return Section->GetClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMovieSceneComposableCameraShotSection, InlineShot));
			}
			if (Shot == &Section->ShotOverrides)
			{
				return Section->GetClass()->FindPropertyByName(GET_MEMBER_NAME_CHECKED(UMovieSceneComposableCameraShotSection, ShotOverrides));
			}
		}
		return Host->GetClass()->FindPropertyByName(TEXT("Shot"));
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
	return ActiveShot && ComposableCameraSystem::ShotViewportDisplay::ShowFollowHandle(*ActiveShot,
		Session && Session->bShowFollowGuide);
}

bool FComposableCameraShotEditorViewportClient::ShowLookAtHandle() const
{
	const auto Session = AuthoringSession.Pin();
	return ActiveShot && ComposableCameraSystem::ShotViewportDisplay::ShowLookAtHandle(*ActiveShot,
		Session && Session->bShowLookAtGuide);
}

bool FComposableCameraShotEditorViewportClient::ShowOrbitControl() const
{
	const auto Session = AuthoringSession.Pin();
	return ActiveShot && ActiveHost.IsValid() && ComposableCameraSystem::ShotViewportDisplay::ShowOrbitControl(*ActiveShot,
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
	if (!ActiveShot)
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

void FComposableCameraShotEditorViewportClient::RebuildProxies()
{
	DestroyProxies();
	AttemptedPreviewMeshLoads.Reset();
	LastRebuiltHost = ActiveHost;

	if (!ActiveShot || !PreviewScene)
	{
		return;
	}

	ProxyActors.Reserve(ActiveShot->Targets.Num());
	LastResolvedSources.Reset(ActiveShot->Targets.Num());
	LastResolvedPreviewMeshes.Reset(ActiveShot->Targets.Num());
	LastResolvedComponentNames.Reset(ActiveShot->Targets.Num());
	for (int32 i = 0; i < ActiveShot->Targets.Num(); ++i)
	{
		AActor* Source = ResolveSourceActorForTargetIndex(i);
		USkeletalMesh* PreviewMesh = ResolvePreviewMeshForTargetIndex(i);
		const FTransform PreviewTransform = ResolvePreviewTransformForTargetIndex(i);
		FTransform MeshRelative = FTransform::Identity;
#if WITH_EDITORONLY_DATA
		MeshRelative = ActiveShot->Targets[i].Target.EditorPreviewMeshRelativeTransform;
#endif
		AActor* Proxy = SpawnProxyForTarget(Source, PreviewMesh, PreviewTransform, ActiveShot->Targets[i].Target.ComponentName, MeshRelative);
		ProxyActors.Add(Proxy);
		LastResolvedSources.Add(Source);
		LastResolvedPreviewMeshes.Add(PreviewMesh);
		LastResolvedComponentNames.Add(ActiveShot->Targets[i].Target.ComponentName);
	}
}

void FComposableCameraShotEditorViewportClient::DestroyProxies()
{
	for (TWeakObjectPtr<AActor>& WeakProxy: ProxyActors)
	{
		if (AActor* Proxy = WeakProxy.Get())
		{
			Proxy->Destroy();
		}
	}
	ProxyActors.Reset();
	LastResolvedSources.Reset();
	LastResolvedPreviewMeshes.Reset();
	LastResolvedComponentNames.Reset();
}

void FComposableCameraShotEditorViewportClient::SyncProxyTransforms()
{
	if (!ActiveShot)
	{
		return;
	}

	const int32 N = FMath::Min(ProxyActors.Num(), ActiveShot->Targets.Num());
	for (int32 i = 0; i < N; ++i)
	{
		AActor* Proxy = ProxyActors[i].Get();
		if (!Proxy)
		{
			continue;
		}
		// Use the same override-aware resolver as RebuildProxies so a
		// Section's TargetActorOverrides actually drive per-frame transform
		// sync. The previous direct read of `Targets[i].Target.Actor.Get()`
		// hit the placeholder (which is None for binding-driven sections)
		// and parked the proxy at z=-100000, making the preview useless.
		AActor* Source = ResolveSourceActorForTargetIndex(i);
		if (!Source)
		{
			// Template SKM preview has no live source actor. Drive the proxy
			// from editor-authored preview transform so pure ShotAsset
			// authoring can arrange multiple targets in space.
			const FTransform PreviewTransform =
				ResolvePreviewTransformForTargetIndex(i);
			if (ResolvePreviewMeshForTargetIndex(i))
			{
				Proxy->SetActorTransform(PreviewTransform);
#if WITH_EDITORONLY_DATA
				if (USkeletalMeshComponent* Mesh = Proxy->FindComponentByClass<USkeletalMeshComponent>())
					Mesh->SetRelativeTransform(ActiveShot->Targets[i].Target.EditorPreviewMeshRelativeTransform);
#endif
			}
			else
			{
				Proxy->SetActorLocationAndRotation(PreviewTransform.GetLocation(),
					PreviewTransform.GetRotation());
			}
			continue;
		}

		// Source-mesh-component-aware transform sync - same rationale as in
		// SpawnProxyForTarget: ACharacter offsets its Mesh component by
		// (0, 0, -88) within the actor, so source mesh world transform !=
		// source actor world transform. ASkeletalMeshActor / AStaticMeshActor
		// proxies have mesh-as-root, so syncing proxy actor transform to
		// SOURCE MESH world transform keeps the proxy mesh aligned with the
		// source mesh on every frame (without this, ACharacter sources end
		// up 88cm higher in the preview than they are in the level).
		FTransform SrcTransform;
		if (USkeletalMeshComponent* SrcSK = ResolveSourceMesh<USkeletalMeshComponent>(Source, ActiveShot->Targets[i].Target.ComponentName))
		{
			SrcTransform = SrcSK->GetComponentTransform();

			// Direct component-space pose copy: read source's CST array
			// (post-anim-eval bone transforms in component space), write
			// onto proxy's editable CST, flip the double buffer. Skips
			// both LeaderPose and AnimBP entirely on the proxy side, so
			// Sequencer's transient bone-array resets on the source can't
			// surface as A-pose flashes on the proxy - the next frame's
			// SyncProxyTransforms reads whatever the source has settled
			// to AFTER Sequencer finishes its evaluation pass. Requires
			// matching skeleton (same SkeletalMeshAsset on both sides);
			// SpawnProxyForTarget sets ProxySK->SetSkeletalMeshAsset(Mesh)
			// from SrcSK's mesh asset so this holds.
			if (USkeletalMeshComponent* ProxySK = Cast<USkeletalMeshComponent>(Proxy->GetRootComponent()))
			{
				const TArray<FTransform>& SrcCST = SrcSK->GetComponentSpaceTransforms();
				TArray<FTransform>& ProxyCST = ProxySK->GetEditableComponentSpaceTransforms();
				if (SrcCST.Num() > 0 && SrcCST.Num() == ProxyCST.Num())
				{
					ProxyCST = SrcCST;
					ProxySK->ApplyEditedComponentSpaceTransforms();
				}
			}
		}
		else if (UStaticMeshComponent* SrcSM = ResolveSourceMesh<UStaticMeshComponent>(Source, ActiveShot->Targets[i].Target.ComponentName))
		{
			SrcTransform = SrcSM->GetComponentTransform();
		}
		else
		{
			// No mesh component (cylinder fallback case) - use actor transform
			// directly since the proxy was authored against actor location.
			SrcTransform = Source->GetActorTransform();
		}

		// Proxy's scale is preserved on a per-proxy basis (the capsule
		// fallback sets a non-unit scale; SK / SM proxies stay at unit).
		// So we copy location + rotation only.
		Proxy->SetActorLocationAndRotation(SrcTransform.GetLocation(), SrcTransform.GetRotation());
	}
}

void FComposableCameraShotEditorViewportClient::RunSolverAndDriveCamera(float DeltaSeconds)
{
	using namespace ComposableCameraSystem::ShotSolver;
	bEffectiveShotCacheValid = false;
	bEffectiveShotCacheBuiltOk = false;
	PreviewDiagnostic = {};

	if (!Viewport)
	{
		return;
	}
	if (bUseLevelWorld && CurrentMode != EShotEditorMode::Free)
	{
		if (UCineCameraComponent* Camera = OutputCamera.Get())
		{
			FMinimalViewInfo ViewInfo;
			Camera->GetCameraView(0.f, ViewInfo);
			ControllingActorViewInfo = ViewInfo;
			ControllingActorViewInfo.bConstrainAspectRatio = true;
			ControllingActorViewInfo.AspectRatio = GetCameraAspectRatio();
			SetViewLocation(ViewInfo.Location);
			SetViewRotation(ViewInfo.Rotation);
			ViewFOV = ViewInfo.FOV;
			CachedFocusDistance = Camera->CurrentFocusDistance;
			CachedAperture = Camera->CurrentAperture;
			bCachedDoFValid = true;
			if (ActiveShot && EnsureEffectiveShotCache())
				PreviewDiagnostic = DiagnoseShotPreview(CachedEffectiveShot, true, false, ViewFOV, true);
			else if (ActiveShot) PreviewDiagnostic.Issue = EShotEditorDiagnosticIssue::SourceUnavailable;
			return;
		}
	}
	if (!ActiveShot) return;
	// Detached templates and free inspection retain the configured camera aspect.
	ControllingActorViewInfo.bConstrainAspectRatio = true;
	ControllingActorViewInfo.AspectRatio = GetCameraAspectRatio();

	FShotSolveContext Context;
	Context.ViewportAspectRatio = GetCameraAspectRatio();
	// Use the current ViewFOV as the previous-frame FOV - the solver's
	// SolvedFromBoundsFit mode converges in 1-2 frames; Manual mode ignores it.
	Context.PreviousFrameFOV = ViewFOV;

	// Apply per-section TargetActorOverrides before solving so the camera
	// follows the bound LS actor instead of the Shot's placeholder. Without
	// this, an Inline shot whose Targets[i].Actor is None would always
	// produce an UNRESOLVED solve in the preview viewport even though the
	// runtime evaluation (LSComponent's TrackInstance push) does see the
	// override-resolved actors.
	FComposableCameraShot EffectiveShot;
	if (!BuildEffectiveShotForPreview(EffectiveShot))
	{
		PreviewDiagnostic = { EShotEditorDiagnosticIssue::SourceUnavailable, EShotEditorDiagnosticPage::Follow,
			INDEX_NONE, CurrentMode == EShotEditorMode::Drag };
		return;
	}

	// Seed AutoFromComponentBounds caches on the EffectiveShot copy. Editor
	// preview can't honor `EBoundsCachePolicy::StaticSnapshot` cleanly: the
	// runtime node refreshes once in `OnInitialize` against its own Shot
	// instance, but here EffectiveShot is rebuilt every tick from ActiveShot,
	// AND Sequencer binding overrides may resolve to a different Actor than
	// ActiveShot.Target.Actor (which is often None for binding-driven Shot
	// Sections) - so a seed-once-on-host-change pass against ActiveShot would
	// silently no-op for the override case. Refreshing per-tick on the
	// EffectiveShot copy mirrors `EBoundsCachePolicy::Live` semantics and
	// trades a `GetComponentsBoundingBox` call per AutoFromComponentBounds
	// target per tick (O(actor component count), single-actor scope) for
	// "bounds-fit FOV actually works in the editor preview". The cache write
	// lives on the discarded local; ActiveShot is not touched.
	for (FComposableCameraShotTarget& T: EffectiveShot.Targets)
	{
		if (T.BoundsShape == EShotTargetBoundsShape::AutoFromComponentBounds)
		{
			T.RefreshAutoBoundsCache();
		}
	}

	// Hand the solver a prior-pose snapshot when zones may need it. Null
	// on the first solve after Shot bind / cache invalidation - the solver
	// then takes the hard-constraint path to seed an initial pose.
	FShotPriorPose PriorPose;
	const FShotPriorPose* PriorPosePtr = nullptr;
	if (bHasCachedPriorPose)
	{
		PriorPose.Position = CachedPriorPos;
		PriorPose.Rotation = CachedPriorRot;
		PriorPose.LastDistance = CachedPriorDistance;
		PriorPose.LastFOV = CachedPriorFOV;
		PriorPose.LastRoll = CachedPriorRoll;
		PriorPosePtr = &PriorPose;
	}

	const FShotSolveResult Result = SolveShot(EffectiveShot, Context, PriorPosePtr, DeltaSeconds);
	PreviewDiagnostic = DiagnoseShotPreview(EffectiveShot, Result.bValid,
		!Result.bValid && CurrentMode == EShotEditorMode::Drag, Result.FieldOfView);

	// LENS (FOV) - always applied, regardless of `Result.bValid` AND
	// regardless of editor mode. The solver pre-fills `R.FieldOfView`
	// before the pose-failure exits (Manual mode -> ManualFOV exactly;
	// SolvedFromBoundsFit on pose-fail -> PreviousFrameFOV best-effort),
	// so this assignment is meaningful even when an anchor can't resolve.
	// Without this, dragging the
	// Manual FOV slider (or any Details-panel value) is invisible to the
	// designer whenever the Shot is in an unsolvable state - they have
	// no way to escape because the slider that would fix it appears
	// frozen.
	ViewFOV = Result.FieldOfView;
	ControllingActorViewInfo.FOV = Result.FieldOfView;

	if (!Result.bValid)
	{
		// Pose unresolvable - leave camera where it was so the designer
		// can still see whatever proxies are spawned. Lens (above) was
		// already applied so Details-panel slider drags stay live and
		// the designer can drag toward a solvable configuration. Skip
		// the DoF push (focus distance from a stale pose would be wrong)
		// and the pose write.
		//
		// Prior-pose cache is not cleared here - when the shot becomes
		// resolvable again, projecting through the last known good pose
		// is a better starting point for the zone math than a hard-seed,
		// because the visible camera pose is still that pose. (Mirrors
		// the runtime FramingNode's `OnTickNode` behavior.)
		bCachedDoFValid = false;
		return;
	}

	// Cache the solved pose for next-frame zone preprocessing. Done
	// regardless of mode so that switching from Free -> Drag still has
	// a usable prior.
	CachedPriorPos = Result.CameraPosition;
	CachedPriorRot = Result.CameraRotation;
	CachedPriorDistance = Result.EffectiveDistance;
	CachedPriorFOV = Result.FieldOfView;
	CachedPriorRoll = Result.CameraRotation.Roll;
	bHasCachedPriorPose = true;

	if (CurrentMode != EShotEditorMode::Free)
	{
		SetViewLocation(Result.CameraPosition);
		SetViewRotation(Result.CameraRotation);
	}
	else
	{
		FRotator FreeRot = GetViewRotation();
		const float TargetRoll = ActiveShot ? ActiveShot->Roll: 0.f;
		if (!FMath::IsNearlyEqual(FreeRot.Roll, TargetRoll, 1e-3f))
		{
			FreeRot.Roll = TargetRoll;
			SetViewRotation(FreeRot);
		}
	}

	float EffectiveFocusDistance = Result.FocusDistance;
	if (CurrentMode == EShotEditorMode::Free)
	{
		EffectiveFocusDistance = SolveFocus(
			*ActiveShot, GetViewLocation(), GetViewRotation());
	}

	// Cache for HUD readout.
	CachedFocusDistance = EffectiveFocusDistance;
	CachedAperture = Result.Aperture;
	bCachedDoFValid = true;

	// CineCamera-style DoF injection. Writes directly into
	// `ControllingActorViewInfo.PostProcessSettings` because that's the
	// route the engine reads when `bUseControllingActorViewInfo == true`
	// (see EditorViewportClient.cpp:1444-1448). The virtual
	// `OverridePostProcessSettings` hook is the OTHER branch (fires only
	// when bUseControllingActorViewInfo is false) and would never be
	// called in our setup.
	//
	// Mirrors the subset of fields `UCineCameraComponent::GetCameraView`
	// populates: FocalDistance + Fstop drive the bokeh circle radius (the
	// visible "out-of-focus" amount), SensorWidth scales the relationship
	// between f-stop and bokeh size (smaller sensor = less bokeh per f-stop).
	// Shot does not currently expose sensor width. Defaulting to 35mm
	// full-frame (36mm horizontal) matches CineCamera's default
	// `Filmback.SensorWidth` so the preview matches stock CineCamera playback.
	FPostProcessSettings& PP = ControllingActorViewInfo.PostProcessSettings;

	PP.bOverride_DepthOfFieldFocalDistance = true;
	PP.DepthOfFieldFocalDistance = FMath::Max(EffectiveFocusDistance, 1.f);

	PP.bOverride_DepthOfFieldFstop = true;
	PP.DepthOfFieldFstop = FMath::Max(Result.Aperture, 0.5f);

	PP.bOverride_DepthOfFieldSensorWidth = true;
	PP.DepthOfFieldSensorWidth = 36.f; // 35mm full-frame
}

AActor* FComposableCameraShotEditorViewportClient::ResolveSourceActorForTargetIndex(int32 TargetIndex) const
{
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin()) return Session->ResolveTarget(TargetIndex);
	if (!ActiveShot || !ActiveShot->Targets.IsValidIndex(TargetIndex))
	{
		return nullptr;
	}

	// Per-section TargetActorOverrides take precedence over the Shot's
	// authored TSoftObjectPtr<AActor>. Only meaningful when the host is a
	// UMovieSceneComposableCameraShotSection - for ShotAsset / direct
	// CompositionFramingNode hosts, no override mechanism applies.
	if (UObject* Host = ActiveHost.Get())
	{
		if (UMovieSceneComposableCameraShotSection* Section = Cast<UMovieSceneComposableCameraShotSection>(Host))
		{
			for (const FComposableCameraShotTargetActorOverride& Override: Section->TargetActorOverrides)
			{
				if (Override.TargetIndex != TargetIndex || !Override.Binding.IsValid())
				{
					continue;
				}

				// Locate the open Sequencer for this section's owning
				// sequence. Without an open Sequencer there's no playback
				// context to resolve binding GUIDs against - fall through
				// to the Shot's authored placeholder. Same edge case as
				// "user closed the Sequencer window before opening the
				// Shot Editor".
				UMovieSceneSequence* Sequence = Section->GetTypedOuter<UMovieSceneSequence>();
				if (!Sequence)
				{
					continue;
				}

				FComposableCameraSystemEditorModule& EditorModule =
					FModuleManager::GetModuleChecked<FComposableCameraSystemEditorModule>("ComposableCameraSystemEditor");
				const TSharedPtr<ISequencer> OpenSequencer = EditorModule.FindOpenSequencerForSequence(Sequence);
				if (!OpenSequencer.IsValid())
				{
					continue;
				}

				// FindBoundObjects walks the sequence instance's binding map.
				// Possessables resolve immediately to their level-world actor;
				// Spawnables resolve only while their binding's section is
				// active in the timeline (so user must scrub the playhead
				// inside the spawnable's range to see it in the preview).
				// FocusedTemplateID handles sub-sequences correctly (binding
				// GUIDs are namespaced per-sub-sequence).
				const TArrayView<TWeakObjectPtr<>> Bound =
					OpenSequencer->FindBoundObjects(Override.Binding.GetGuid(), OpenSequencer->GetFocusedTemplateID());
				for (TWeakObjectPtr<UObject> Weak: Bound)
				{
					if (AActor* Actor = Cast<AActor>(Weak.Get()))
					{
						return Actor;
					}
				}
				// Override entry exists but binding doesn't resolve this
				// frame - fall back to placeholder so the proxy doesn't
				// flicker between live actor and cylinder.
				break;
			}
		}
	}

	// Authored runtime actor / placeholder.
	if (AActor* AuthoredActor = ActiveShot->Targets[TargetIndex].Target.Actor.Get())
	{
		return AuthoredActor;
	}

	return nullptr;
}

USkeletalMesh* FComposableCameraShotEditorViewportClient::ResolvePreviewMeshForTargetIndex(int32 TargetIndex) const
{
#if WITH_EDITORONLY_DATA
	if (!ActiveShot || !ActiveShot->Targets.IsValidIndex(TargetIndex))
	{
		return nullptr;
	}
	const TSoftObjectPtr<USkeletalMesh>& PreviewMesh =
		ActiveShot->Targets[TargetIndex].Target.EditorPreviewMesh;
	if (PreviewMesh.IsNull())
	{
		return nullptr;
	}
	if (USkeletalMesh* AlreadyLoaded = PreviewMesh.Get())
	{
		return AlreadyLoaded;
	}
	const FSoftObjectPath MeshPath = PreviewMesh.ToSoftObjectPath();
	if (AttemptedPreviewMeshLoads.Contains(MeshPath))
	{
		return nullptr;
	}
	AttemptedPreviewMeshLoads.Add(MeshPath);
	return PreviewMesh.LoadSynchronous();
#else
	return nullptr;
#endif
}

FTransform FComposableCameraShotEditorViewportClient::ResolvePreviewTransformForTargetIndex(int32 TargetIndex) const
{
#if WITH_EDITORONLY_DATA
	if (!ActiveShot || !ActiveShot->Targets.IsValidIndex(TargetIndex))
	{
		return FTransform::Identity;
	}
	return ActiveShot->Targets[TargetIndex].Target.EditorPreviewTransform;
#else
	return FTransform::Identity;
#endif
}

bool FComposableCameraShotEditorViewportClient::EnsureEffectiveShotCache() const
{
	if (bEffectiveShotCacheValid) return bEffectiveShotCacheBuiltOk;

	if (!ActiveShot)
	{
		bEffectiveShotCacheValid = true;
		bEffectiveShotCacheBuiltOk = false;
		return false;
	}

	// Keep one resolved value buffer per frame. Read-only HUD cards borrow it;
	// solver and existing callers still receive independent mutable copies.
	if (UMovieSceneComposableCameraShotSection* Section =
			Cast<UMovieSceneComposableCameraShotSection>(ActiveHost.Get()))
	{
		if (!Section->BuildEffectiveShotWithoutBindings(CachedEffectiveShot))
		{
			bEffectiveShotCacheValid = true;
			bEffectiveShotCacheBuiltOk = false;
			return false;
		}
	}
	else
	{
		CachedEffectiveShot = *ActiveShot;
	}
	for (int32 i = 0; i < CachedEffectiveShot.Targets.Num(); ++i)
	{
		bool bExplicitBinding = false;
		if (const auto Session = AuthoringSession.Pin()) bExplicitBinding = Session->GetTargetBinding(i).IsValid();
		if (const auto* Section = Cast<UMovieSceneComposableCameraShotSection>(ActiveHost.Get()))
			for (const auto& Override : Section->TargetActorOverrides)
				bExplicitBinding |= Override.TargetIndex == i && Override.Binding.IsValid();
		CachedEffectiveShot.Targets[i].Target.Actor.Reset();
		// `ResolveSourceActorForTargetIndex` already encapsulates the
		// override->placeholder -> null fallback chain. Assigning a raw
		// AActor* into the soft-pointer captures the actor's path so the
		// solver's downstream `.Get()` resolves to the same instance.
		// When the resolver returns nullptr we leave the field as-is from
		// the placeholder copy (which may also be null - solver will
		// UNRESOLVED gracefully in that case).
		if (AActor* Resolved = ResolveSourceActorForTargetIndex(i))
		{
			CachedEffectiveShot.Targets[i].Target.Actor = Resolved;
		}
#if WITH_EDITORONLY_DATA
		else if (!bUseLevelWorld && !bExplicitBinding && ResolvePreviewMeshForTargetIndex(i) && ProxyActors.IsValidIndex(i))
		{
			if (AActor* Proxy = ProxyActors[i].Get())
			{
				CachedEffectiveShot.Targets[i].Target.Actor = Proxy;
				// A template proxy has a single mesh; the named source component does not exist in this world.
				if (!CachedEffectiveShot.Targets[i].Target.ComponentName.IsNone())
					if (const USkeletalMeshComponent* Mesh = Proxy->FindComponentByClass<USkeletalMeshComponent>()) CachedEffectiveShot.Targets[i].Target.ComponentName = Mesh->GetFName();
			}
		}
#endif
	}

	bEffectiveShotCacheValid = true;
	bEffectiveShotCacheBuiltOk = true;
	return true;
}

bool FComposableCameraShotEditorViewportClient::BuildEffectiveShotForPreview(FComposableCameraShot& OutShot) const
{
	if (!EnsureEffectiveShotCache()) return false;
	OutShot = CachedEffectiveShot;
	return true;
}

AActor* FComposableCameraShotEditorViewportClient::SpawnProxyForTarget(AActor* SourceActor,
	USkeletalMesh* PreviewMesh,
	const FTransform& PreviewTransform, FName ComponentName, const FTransform& MeshRelativeTransform)
{
	if (!PreviewScene)
	{
		return nullptr;
	}
	UWorld* PreviewWorld = PreviewScene->GetWorld();
	if (!PreviewWorld)
	{
		return nullptr;
	}

	FActorSpawnParameters Params;
	Params.ObjectFlags = RF_Transient;
	Params.bNoFail = true;

	// 1. Skeletal mesh? Highest fidelity stand-in - copy the SK mesh asset
	// PLUS the AnimBP class so the proxy plays whatever idle / locomotion
	// animation the source actor has (e.g. ABP_Manny in the UE5 third-
	// person template gives a clean default Idle pose instead of the
	// SkeletalMesh's raw A-pose). `SetUpdateAnimationInEditor(true)` is
	// REQUIRED - without it AnimBP doesn't tick in editor preview worlds.
	//
	// Note: `SetLeaderPoseComponent` was tried as a way to mirror the
	// SOURCE actor's live Sequencer-driven pose into the preview, but
	// cross-world leader-follower (source in level / PIE world, follower
	// in our AdvancedPreviewScene's world) doesn't propagate into the
	// follower's render-scene registration - the follower stays
	// invisible. Fall back to the proxy's own AnimBP tick (independent
	// Idle / locomotion) until a per-bone copy alternative is wired up.
	if (SourceActor)
	{
		if (USkeletalMeshComponent* SourceSK = ResolveSourceMesh<USkeletalMeshComponent>(SourceActor, ComponentName))
		{
			if (USkeletalMesh* Mesh = SourceSK->GetSkeletalMeshAsset())
			{
				ASkeletalMeshActor* Proxy = PreviewWorld->SpawnActor<ASkeletalMeshActor>(Params);
				if (Proxy && Proxy->GetSkeletalMeshComponent())
				{
					USkeletalMeshComponent* ProxySK = Proxy->GetSkeletalMeshComponent();

					// CRITICAL: place the actor at the source's MESH world
					// transform FIRST, before any SetSkeletalMeshAsset / anim
					// init / bounds work. Doing it in the other order leaves
					// the SceneProxy initialized against world-origin bounds;
					// the subsequent transform change marks bounds dirty but
					// the cached SceneProxy in the FScene's static array is
					// already established and frustum culling against camera
					// (155, 619, 164) misses the world-origin sphere->mesh
					// is silently culled and never drawn. Transform-first
					// keeps bounds and SceneProxy aligned from the start.
					//
					// Why source MESH transform, not source ACTOR transform:
					// `ACharacter` defaults Mesh component to RelativeLocation
					// (0, 0, -88) so the mesh's feet align with the capsule's
					// bottom; `ASkeletalMeshActor` (our proxy class) has
					// SkeletalMeshComponent as its ROOT (no -88 offset). If
					// we used the source's actor transform, the proxy mesh
					// would render 88cm higher than the source mesh, and any
					// bone (including head) would project to a different
					// screen position than the solver expects.
					Proxy->SetActorTransform(SourceSK->GetComponentTransform());

					ProxySK->SetSkeletalMeshAsset(Mesh);

					// Disable BOTH the anim graph AND the component tick.
					// Notes after reading SkeletalMeshComponent.cpp ShouldTickPose:
					// - SetUpdateAnimationInEditor(false) only short-
					// circuits when WorldType==Editor. AdvancedPreviewScene
					// uses WorldType::EditorPreview, so that flag is
					// IGNORED and the AnimSingleNode AnimInstance ticks
					// every frame, outputting ref pose which overwrites
					// the CST we manually copy in SyncProxyTransforms.
					// - SetComponentTickEnabled(false) is the unconditional
					// gate - no component tick -> no TickPose -> no anim
					// graph eval -> no CST overwrite. The component still
					// renders, transform changes propagate via
					// SetActorTransform, and we drive the bones via
					// ApplyEditedComponentSpaceTransforms each frame from
					// our viewport's own Tick. No need for the proxy's
					// own tick at all.
					ProxySK->SetAnimationMode(EAnimationMode::AnimationSingleNode);
					ProxySK->SetComponentTickEnabled(false);
					Proxy->SetActorTickEnabled(false);
					ProxySK->UpdateBounds();
					ProxySK->MarkRenderTransformDirty();
					ProxySK->MarkRenderStateDirty();

					return Proxy;
				}
			}
		}

		// 2. Static mesh? Mid fidelity - copy the SM asset.
		if (UStaticMeshComponent* SourceSM = ResolveSourceMesh<UStaticMeshComponent>(SourceActor, ComponentName))
		{
			if (UStaticMesh* Mesh = SourceSM->GetStaticMesh())
			{
				AStaticMeshActor* Proxy = PreviewWorld->SpawnActor<AStaticMeshActor>(Params);
				if (Proxy && Proxy->GetStaticMeshComponent())
				{
					Proxy->GetStaticMeshComponent()->SetStaticMesh(Mesh);
					// Same alignment principle as the SkelMesh path: match
					// the source's MESH COMPONENT world transform so any
					// bone-equivalent reference (e.g. a static-mesh socket)
					// projects faithfully under the solver-driven camera.
					Proxy->SetActorTransform(SourceSM->GetComponentTransform());
					return Proxy;
				}
			}
		}
	}

	// 3. Template preview mesh? Asset-only ShotAsset authoring path.
	if (PreviewMesh)
	{
		ASkeletalMeshActor* Proxy = PreviewWorld->SpawnActor<ASkeletalMeshActor>(Params);
		if (Proxy && Proxy->GetSkeletalMeshComponent())
		{
			USkeletalMeshComponent* ProxySK = Proxy->GetSkeletalMeshComponent();
			USceneComponent* ActorRoot = NewObject<USceneComponent>(Proxy, TEXT("PreviewActorRoot"), RF_Transient);
			Proxy->SetRootComponent(ActorRoot);
			ActorRoot->RegisterComponent();
			ProxySK->AttachToComponent(ActorRoot, FAttachmentTransformRules::KeepRelativeTransform);
			ProxySK->SetRelativeTransform(MeshRelativeTransform);
			Proxy->SetActorTransform(PreviewTransform);
			ProxySK->SetSkeletalMeshAsset(PreviewMesh);
			ProxySK->SetAnimationMode(EAnimationMode::AnimationSingleNode);
			ProxySK->SetComponentTickEnabled(false);
			Proxy->SetActorTickEnabled(false);
			ProxySK->UpdateBounds();
			ProxySK->MarkRenderTransformDirty();
			ProxySK->MarkRenderStateDirty();
			return Proxy;
		}
	}

	// 4. Fallback: capsule-ish cylinder at the source's transform (or origin).
	UStaticMesh* CapsuleMesh = CachedCapsuleFallbackMesh.Get();
	if (!CapsuleMesh)
	{
		CapsuleMesh = LoadObject<UStaticMesh>(nullptr, kCapsuleFallbackMeshPath);
		CachedCapsuleFallbackMesh = CapsuleMesh;
	}
	AStaticMeshActor* Proxy = PreviewWorld->SpawnActor<AStaticMeshActor>(Params);
	if (Proxy && Proxy->GetStaticMeshComponent())
	{
		if (CapsuleMesh)
		{
			Proxy->GetStaticMeshComponent()->SetStaticMesh(CapsuleMesh);
		}
		Proxy->SetActorScale3D(kCapsuleFallbackScale);
		if (SourceActor)
		{
			Proxy->SetActorLocationAndRotation(SourceActor->GetActorLocation(), SourceActor->GetActorRotation());
		}
		else
		{
			Proxy->SetActorLocationAndRotation(PreviewTransform.GetLocation(),
				PreviewTransform.GetRotation());
		}
	}
	return Proxy;
}

#undef LOCTEXT_NAMESPACE
