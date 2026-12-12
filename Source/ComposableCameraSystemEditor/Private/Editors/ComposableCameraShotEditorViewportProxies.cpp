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

}

void FComposableCameraShotEditorViewportClient::RebuildProxies()
{
	DestroyProxies();
	AttemptedPreviewMeshLoads.Reset();
	LastRebuiltHost = ActiveHost;

	if (!HasValidActiveShot() || !PreviewScene)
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
	if (!GExitPurge && !IsGarbageCollecting())
	{
		for (TWeakObjectPtr<AActor>& WeakProxy: ProxyActors)
		{
			if (AActor* Proxy = WeakProxy.Get(); IsValid(Proxy))
			{
				if (UWorld* World = Proxy->GetWorld(); World && !World->IsBeingCleanedUp())
				{
					Proxy->Destroy();
				}
			}
		}
	}
	ProxyActors.Reset();
	LastResolvedSources.Reset();
	LastResolvedPreviewMeshes.Reset();
	LastResolvedComponentNames.Reset();
}

void FComposableCameraShotEditorViewportClient::SyncProxyTransforms()
{
	if (!HasValidActiveShot())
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
			if (HasValidActiveShot() && EnsureEffectiveShotCache())
				PreviewDiagnostic = DiagnoseShotPreview(CachedEffectiveShot, true, false, ViewFOV, true);
			else if (HasValidActiveShot()) PreviewDiagnostic.Issue = EShotEditorDiagnosticIssue::SourceUnavailable;
			return;
		}
	}
	if (!HasValidActiveShot()) return;
	// Detached templates and free inspection retain the configured camera aspect.
	ControllingActorViewInfo.bConstrainAspectRatio = true;
	ControllingActorViewInfo.AspectRatio = GetCameraAspectRatio();

	FShotSolveContext Context;
	Context.ViewportAspectRatio = GetCameraAspectRatio();
	// Use the current ViewFOV as the previous-frame FOV - the solver's
	// SolvedFromBoundsFit mode converges in 1-2 frames; Manual mode ignores it.
	Context.PreviousFrameFOV = ViewFOV;
	// Preview diagnostics are rendered directly in the Shot Editor HUD/status bar;
	// suppress 60Hz Output Log warnings when targets/Sequencer bindings are unbound.
	Context.bLogWarnings = false;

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
		const float TargetRoll = HasValidActiveShot() ? ActiveShot->Roll: 0.f;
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
	if (!HasValidActiveShot() || !ActiveShot->Targets.IsValidIndex(TargetIndex))
	{
		return nullptr;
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
	if (!HasValidActiveShot() || !ActiveShot->Targets.IsValidIndex(TargetIndex))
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
	if (!HasValidActiveShot() || !ActiveShot->Targets.IsValidIndex(TargetIndex))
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

	if (!HasValidActiveShot())
	{
		bEffectiveShotCacheValid = true;
		bEffectiveShotCacheBuiltOk = false;
		return false;
	}

	// Keep one resolved value buffer per frame. Read-only HUD cards borrow it;
	// solver and existing callers still receive independent mutable copies.
	CachedEffectiveShot = *ActiveShot;
	for (int32 i = 0; i < CachedEffectiveShot.Targets.Num(); ++i)
	{
		bool bExplicitBinding = false;
		if (const auto Session = AuthoringSession.Pin()) bExplicitBinding = Session->GetTargetBinding(i).IsValid();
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
