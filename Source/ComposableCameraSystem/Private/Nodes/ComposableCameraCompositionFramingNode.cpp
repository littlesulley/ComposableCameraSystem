// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCompositionFramingNode.h"

#include "ComposableCameraSystemModule.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "Engine/EngineTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Math/ComposableCameraShotSolver.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Utils/ComposableCameraViewportUtils.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowCompositionFramingGizmo(
		TEXT("CCS.Debug.Viewport.CompositionFraming"),
		0,
		TEXT("Show CompositionFramingNode debug: orange sphere at the resolved\n")
		TEXT("anchor world position; small white spheres at each tracked\n")
		TEXT("Target's pivot. Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}

// Per-process registry consulted by the LS / PIE viewport overlay.
// Static linkage; only the `GetActiveInstances` accessor is exposed.
// Lifetime: bound by individual OnInitialize / BeginDestroy hooks.
TSet<TWeakObjectPtr<UComposableCameraCompositionFramingNode>>
GComposableCameraFramingActiveSet;

TSet<const FComposableCameraCompositionFramingNodeEvaluator*>
GComposableCameraFramingActiveEvaluators;

const TSet<TWeakObjectPtr<UComposableCameraCompositionFramingNode>>&
UComposableCameraCompositionFramingNode::GetActiveInstances()
{
	return GComposableCameraFramingActiveSet;
}

const TSet<const FComposableCameraCompositionFramingNodeEvaluator*>&
FComposableCameraCompositionFramingNodeEvaluator::GetActiveEvaluators()
{
	return GComposableCameraFramingActiveEvaluators;
}

void UComposableCameraCompositionFramingNode::PruneStaleActiveInstances()
{
	for (auto It = GComposableCameraFramingActiveSet.CreateIterator(); It; ++It)
	{
		if (!It->IsValid())
		{
			It.RemoveCurrent();
		}
	}
}
#endif

void UComposableCameraCompositionFramingNode::OnEvaluationStopped()
{
#if !UE_BUILD_SHIPPING
	GComposableCameraFramingActiveSet.Remove(this);
#endif
	Super::OnEvaluationStopped();
}

void UComposableCameraCompositionFramingNode::OnTeardown()
{
#if !UE_BUILD_SHIPPING
	GComposableCameraFramingActiveSet.Remove(this);
#endif
	Super::OnTeardown();
}

void UComposableCameraCompositionFramingNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	// Seed bounds caches for all AutoFromComponentBounds targets. Covers
	// StaticSnapshot policy entirely, and primes Periodic / Live so their
	// first OnTickNode pass uses fresh data instead of zero-extent.
	for (FComposableCameraShotTarget& T : Shot.Targets)
	{
		if (T.BoundsShape == EShotTargetBoundsShape::AutoFromComponentBounds)
		{
			T.RefreshAutoBoundsCache();
		}
	}

	LocalFrameCounter = 0;
	bLastTickWasUnresolved = false;
	LastUnresolvedTargetCount = INDEX_NONE;
	bHasLastPrimaryOutputPose = false;
	bHasLastSecondaryOutputPose = false;

#if !UE_BUILD_SHIPPING
	// Join the LS-overlay registry. Idempotent - `TSet` ignores duplicate
	// inserts. Removed in BeginDestroy.
	GComposableCameraFramingActiveSet.Add(this);
#endif

	// Drop any stale framing-zone prior-pose state. The next OnTickNode
	// will hard-seed a fresh pose for whichever Shot is active. Required
	// because OnInitialize fires on every camera reactivation; carrying an
	// old prior pose across a deactivate / reactivate cycle would project
	// the anchor against a pose whose context (target list, screen position,
	// FOV authoring) may have shifted, producing a one-frame visible snap
	// even when the new shot's hard solve would have landed exactly where
	// the previous activation ended.
	bHasLastPrimaryOutputPose   = false;
	bHasLastSecondaryOutputPose = false;
	LastPrimaryDistance         = -1.f;
	LastSecondaryDistance       = -1.f;
	LastPrimaryFOV              = -1.f;
	LastSecondaryFOV            = -1.f;
	LastPrimaryRoll             = TNumericLimits<float>::Max();
	LastSecondaryRoll           = TNumericLimits<float>::Max();
}

namespace
{
	using namespace ComposableCameraSystem::ShotSolver;

	/** Refresh the AutoFromComponentBounds cache on every applicable target
	 *  in `InOutShot` according to per-target policy + the shared frame
	 *  counter snapshot. Static helper so primary + secondary use the same
	 *  code path with identical phase alignment. */
	void RefreshShotBoundsCaches(FComposableCameraShot& InOutShot, int32 RefreshSnapshot)
	{
		for (FComposableCameraShotTarget& T : InOutShot.Targets)
		{
			if (T.BoundsShape != EShotTargetBoundsShape::AutoFromComponentBounds)
			{
				continue;
			}
			const bool bRefresh =
				T.BoundsCachePolicy == EBoundsCachePolicy::Live
				|| (T.BoundsCachePolicy == EBoundsCachePolicy::Periodic
					&& T.BoundsRefreshIntervalFrames > 0
					&& (RefreshSnapshot % T.BoundsRefreshIntervalFrames) == 0);
			if (bRefresh)
			{
				T.RefreshAutoBoundsCache();
			}
		}
	}

	/** Apply a successful `FShotSolveResult` onto `OutPose`, starting from
	 *  `UpstreamPose` so untouched fields persist. Same write set the
	 *  single-Shot path produces Position / Rotation / FOV / sentinels
	 *  for the renderer's dual-mode FOV + DoF routing. */
	void ApplySolverResultToPose(
		const FShotSolveResult& Result,
		const FComposableCameraPose& UpstreamPose,
		FComposableCameraPose& OutPose)
	{
		OutPose = UpstreamPose;
		OutPose.Position                  = Result.CameraPosition;
		OutPose.Rotation                  = Result.CameraRotation;
		OutPose.FieldOfView               = Result.FieldOfView;
		OutPose.FocalLength               = -1.f;
		OutPose.Aperture                  = Result.Aperture;
		OutPose.FocusDistance             = Result.FocusDistance;
		OutPose.PhysicalCameraBlendWeight = 1.f;
	}
}

void UComposableCameraCompositionFramingNode::OnTickNode_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	using namespace ComposableCameraSystem::ShotSolver;

	// --- 1. Per-target bounds-cache refresh per policy ---------------
	// Snapshot the counter so primary + secondary refreshes share
	// the same "this tick is N" decision. Counter advances once at the end.
	const int32 RefreshSnapshot = LocalFrameCounter;
	RefreshShotBoundsCaches(Shot, RefreshSnapshot);

	// --- 2. Build solve context (shared between both solvers) --------
	FShotSolveContext Context;

	// Aspect ratio resolves through the existing helper for the PCM-bound
	// path (TechDoc Section 3.18). The LS Component path pushes a CineCam-aware
	// override via `SetExternalAspectRatioOverride` each tick. That path
	// honors `bConstrainAspectRatio` (filmback letterbox) AND queries the
	// editor active viewport in scrub mode, both of which the bare
	// `GetEffectiveViewportAspectRatio` helper can't address from the
	// node's perspective (no CineCam reference here). When the override
	// is set (> 0) it wins; otherwise fall back.
	Context.ViewportAspectRatio = (ExternalAspectRatioOverride > 0.f)
		? ExternalAspectRatioOverride
		: UE::ComposableCameras::GetEffectiveViewportAspectRatio(OwningPlayerCameraManager);

	// PreviousFrameFOV: the upstream pose's FOV is the most recent committed
	// value (last frame's solve, or whatever upstream nodes wrote). Falls
	// back to primary Shot's ManualFOV / 79 deg when invalid (first tick edge
	// case where the pose is still at default sentinel).
	//
	// In a two-Shot blend both solvers see the same upstream FOV;
	// the previous-frame blended output is implicit in the upstream pose.
	const float UpstreamFOV = static_cast<float>(CurrentCameraPose.GetEffectiveFieldOfView());
	Context.PreviousFrameFOV =
		(UpstreamFOV > 0.f)
			? UpstreamFOV
			: ((Shot.Lens.FOVMode == EShotFOVMode::Manual) ? Shot.Lens.ManualFOV : 79.f);

	// Compose the prior-pose snapshot for zone preprocessing. Passing
	// `nullptr` to SolveShot disables zones for that pass. Used on the
	// first tick after activation/reseed, when no valid prior pose exists
	// yet and the solver should hard-seed the cache instead.
	FShotPriorPose PrimaryPrior;
	const FShotPriorPose* PrimaryPriorPtr = nullptr;
	if (bHasLastPrimaryOutputPose)
	{
		PrimaryPrior.Position     = LastPrimaryOutputPosition;
		PrimaryPrior.Rotation     = LastPrimaryOutputRotation;
		PrimaryPrior.LastDistance = LastPrimaryDistance;
		PrimaryPrior.LastFOV      = LastPrimaryFOV;
		PrimaryPrior.LastRoll     = LastPrimaryRoll;
		PrimaryPriorPtr           = &PrimaryPrior;
	}

	// --- 3. Primary solver pass --------------------------------------
	Context.bLogWarnings = !bLastTickWasUnresolved || LastUnresolvedTargetCount != Shot.Targets.Num();
	const FShotSolveResult PrimaryResult = SolveShot(Shot, Context, PrimaryPriorPtr, DeltaTime);

	if (!PrimaryResult.bValid)
	{
		// Primary anchor unresolvable. Solver already logged a generic
		// warning; emit a richer one (gated to once-per-owner-per-state-
		// change) so the failing Shot can be identified without a debugger
		// attach. Tracks the prior printed state per node so a steady-state
		// failure logs once instead of every frame, and recovery (anchor
		// becomes resolvable again) re-arms the warn for the next failure.
		const bool bShouldEmitDetailedWarn =
			!bLastTickWasUnresolved
			|| LastUnresolvedTargetCount != Shot.Targets.Num();
		if (bShouldEmitDetailedWarn)
		{
			const UObject* OwnerObj = GetEvaluationContextOwner();
			const UObject* OwnerObjOuter = OwnerObj ? OwnerObj->GetOuter() : nullptr;
			FString TargetsDump;
			if (Shot.Targets.Num() == 0)
			{
				TargetsDump = TEXT("Targets[] is EMPTY (Shot has no targets -SingleTarget anchor mode will fail with TargetIndex out of range)");
			}
			else
			{
				for (int32 i = 0; i < Shot.Targets.Num(); ++i)
				{
					const FComposableCameraTargetInfo& T = Shot.Targets[i].Target;
					AActor* Resolved = T.Actor.Get();
					const FString PathStr = T.Actor.ToSoftObjectPath().ToString();
					const UWorld* ResolvedWorld = Resolved ? Resolved->GetWorld() : nullptr;
					const TCHAR* WorldTypeStr = TEXT("<none>");
					if (ResolvedWorld)
					{
						switch (ResolvedWorld->WorldType)
						{
							case EWorldType::Editor:        WorldTypeStr = TEXT("Editor");        break;
							case EWorldType::EditorPreview: WorldTypeStr = TEXT("EditorPreview"); break;
							case EWorldType::PIE:           WorldTypeStr = TEXT("PIE");           break;
							case EWorldType::Game:          WorldTypeStr = TEXT("Game");          break;
							case EWorldType::GamePreview:   WorldTypeStr = TEXT("GamePreview");   break;
							default: break;
						}
					}
					TargetsDump += FString::Printf(
						TEXT("\n    Targets[%d]: SoftPath='%s' Actor.Get()=%s%s%s"),
						i,
						*PathStr,
						Resolved ? *Resolved->GetName() : TEXT("<null>"),
						Resolved ? *FString::Printf(TEXT(" (in %s world)"), WorldTypeStr) : TEXT(""),
						T.bUseBoneAsPivot ? *FString::Printf(TEXT(" Bone='%s'"), *T.BoneName.ToString()) : TEXT(""));
				}
			}

			const TCHAR* AnchorModeStr = TEXT("?");
			switch (Shot.Placement.PlacementAnchor.Mode)
			{
				case EShotAnchorMode::SingleTarget:           AnchorModeStr = TEXT("SingleTarget"); break;
				case EShotAnchorMode::WeightedWorldCentroid:  AnchorModeStr = TEXT("WeightedWorldCentroid"); break;
				case EShotAnchorMode::FixedWorldPosition:     AnchorModeStr = TEXT("FixedWorldPosition"); break;
			}

			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("CompositionFramingNode: Primary SolveShot FAILED on '%s' (outer='%s'). "
				     "PlacementAnchor.Mode=%s, TargetIndex=%d, Targets.Num()=%d.%s\n"
				     "  -> Camera will fall back to upstream pose (default identity for fresh InternalCamera, last good pose otherwise). "
				     "If you see camera-at-origin in PIE: TargetActorOverrides binding likely failed to resolve in PIE. Verify the Possessable's level-actor exists in the PIE world, or check Sequencer binding remap timing."),
				OwnerObj ? *OwnerObj->GetName() : TEXT("<no owner>"),
				OwnerObjOuter ? *OwnerObjOuter->GetName() : TEXT("<none>"),
				AnchorModeStr,
				Shot.Placement.PlacementAnchor.TargetIndex,
				Shot.Targets.Num(),
				*TargetsDump);
		}
		bLastTickWasUnresolved = true;
		LastUnresolvedTargetCount = Shot.Targets.Num();

		// Signal to the LS Component projection path: this tick produced no
		// valid framing pose, so don't write the upstream-default pose over
		// the CineCamera's current transform. Critical if evaluation runs
		// before the Shot TrackInstance pushes its first override and would
		// otherwise burn an origin pose
		// onto a freshly-spawned LSShotActor's CineCam, which then leaks
		// to the PCM ViewTarget POV and renders one frame at world origin.
		// With the flag set, ProjectPoseToCineCamera holds the CineCam's
		// last-valid transform; the second EvaluateOnce triggered by the
		// TrackInstance push (via SetSequencerShotOverride's first-entry
		// re-eval) writes the correct pose before the renderer captures.
		SetLastTickFramingFailed(true);

		// Primary anchor unresolvable. Solver already logged a warning; pass
		// the upstream pose through unchanged (camera holds its previous
		// frame's state until the Shot becomes resolvable again). Secondary
		// solve is intentionally NOT attempted in this fallback. The
		// "hold last frame" semantic is preserved when the active
		// primary framing breaks. Designer can fix the Shot data.
		//
		// Prior-pose cache is intentionally NOT cleared here. When the
		// shot becomes resolvable again, projecting through the last
		// good pose is a better starting point for the zone math than a
		// hard-seed, because the user-visible camera position is still
		// holding at that pose.
		OutCameraPose = CurrentCameraPose;
		++LocalFrameCounter;
		return;
	}

	// Recovery. Clear the unresolved-state tracker so the next failure
	// re-arms the detailed warn (don't accumulate stale state across runs).
	bLastTickWasUnresolved = false;
	LastUnresolvedTargetCount = INDEX_NONE;
	SetLastTickFramingFailed(false);

	FComposableCameraPose PrimaryPose;
	ApplySolverResultToPose(PrimaryResult, CurrentCameraPose, PrimaryPose);

	// Cache the primary's solved pose for next-frame zone preprocessing.
	// Done unconditionally on bValid. Even when zones are currently
	// disabled, a future authoring change to enable them (or a second-shot
	// blend) should have a valid prior pose immediately,
	// not require a one-frame seed.
	LastPrimaryOutputPosition   = PrimaryResult.CameraPosition;
	LastPrimaryOutputRotation   = PrimaryResult.CameraRotation;
	LastPrimaryDistance         = PrimaryResult.EffectiveDistance;
	LastPrimaryFOV              = PrimaryResult.FieldOfView;
	LastPrimaryRoll             = PrimaryResult.CameraRotation.Roll;
	bHasLastPrimaryOutputPose   = true;

	// --- 4. Secondary solver pass + transition pose blend -------------
	// Active iff the LSComponent pushed both a secondary Shot AND a
	// resolved EnterTransition (decided in
	// `SetActiveShotsFromSequencer`). Inner `Transition` UPROPERTY may
	// still be null if the data asset was authored without a transition
	// instance. Defensive null-check below.
	UComposableCameraTransitionBase* TransInst =
		(bHasSecondaryShot && ActiveBlendTransition)
			? ActiveBlendTransition->Transition.Get()
			: nullptr;

	if (TransInst)
	{
		// Same per-target bounds policy + same RefreshSnapshot as primary:
		// keeps periodic refresh phases aligned across both shots.
		RefreshShotBoundsCaches(SecondaryShot, RefreshSnapshot);

		FShotPriorPose SecondaryPrior;
		const FShotPriorPose* SecondaryPriorPtr = nullptr;
		if (bHasLastSecondaryOutputPose)
		{
			SecondaryPrior.Position     = LastSecondaryOutputPosition;
			SecondaryPrior.Rotation     = LastSecondaryOutputRotation;
			SecondaryPrior.LastDistance = LastSecondaryDistance;
			SecondaryPrior.LastFOV      = LastSecondaryFOV;
			SecondaryPrior.LastRoll     = LastSecondaryRoll;
			SecondaryPriorPtr           = &SecondaryPrior;
		}

		FShotSolveContext SecondaryContext = Context;
		SecondaryContext.bLogWarnings = false;
		const FShotSolveResult SecondaryResult = SolveShot(SecondaryShot, SecondaryContext,
			SecondaryPriorPtr, DeltaTime);
		if (SecondaryResult.bValid)
		{
			FComposableCameraPose SecondaryPose;
			ApplySolverResultToPose(SecondaryResult, CurrentCameraPose, SecondaryPose);

			LastSecondaryOutputPosition   = SecondaryResult.CameraPosition;
			LastSecondaryOutputRotation   = SecondaryResult.CameraRotation;
			LastSecondaryDistance         = SecondaryResult.EffectiveDistance;
			LastSecondaryFOV              = SecondaryResult.FieldOfView;
			LastSecondaryRoll             = SecondaryResult.CameraRotation.Roll;
			bHasLastSecondaryOutputPose   = true;

			// The transition asset's ease curve is the only contribution
			// taken from it - `GetBlendWeightAt` is a pure-math sample of
			// that curve at the overlap-window-driven NormalizedTime. The
			// transition's own time-based state (RemainingTime / Percentage)
			// is intentionally bypassed because the Section overlap window
			// is the authoritative duration source.
			const float EasedAlpha = FMath::Clamp(
				TransInst->GetBlendWeightAt(ActiveBlendAlpha), 0.0f, 1.0f);

			OutCameraPose = PrimaryPose;
			OutCameraPose.BlendBy(SecondaryPose, EasedAlpha);
			++LocalFrameCounter;
			return;
		}
		// Secondary anchor unresolvable while primary resolved: fall through
		// to primary-only output. Avoids visible pop when the secondary
		// Shot has transient unresolved state (Spawnable not yet in world,
		// per-target binding override doesn't resolve, etc.). Designer
		// sees primary framing for the frame.
	}

	OutCameraPose = PrimaryPose;
	++LocalFrameCounter;
}

void UComposableCameraCompositionFramingNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& /*OutPins*/) const
{
	// No pins. Shot is authored in Details or pushed from Sequencer.
	// FComposableCameraShot contains TArray<FShotTarget> which violates the
	// pin data block's POD-only contract. Sequencer Shot Sections push Shot
	// updates via a separate runtime mutator API, not via the pin system.
}

EComposableCameraNodePatchCompatibility
UComposableCameraCompositionFramingNode::GetPatchCompatibility_Implementation() const
{
	// This node OVERWRITES the pose by design. It doesn't read upstream
	// pose, it generates a fresh one from the authored Shot. Layering a
	// Patch on top has no defined semantics. Same classification as
	// RelativeFixedPoseNode / MixingCameraNode / ViewTargetProxyNode.
	return EComposableCameraNodePatchCompatibility::Incompatible;
}

void UComposableCameraCompositionFramingNode::SetActiveShotsFromSequencer(
	const FComposableCameraShot& InPrimaryShot,
	const FComposableCameraShot* InSecondaryShot,
	UComposableCameraTransitionDataAsset* InTransition,
	float InAlpha,
	bool bPrimaryChanged,
	bool bPrimaryWasPreviousSecondary,
	bool bSecondaryChanged)
{
	const bool bWillBeInBlend = (InSecondaryShot != nullptr && InTransition != nullptr);

	// Primary prior state follows Section identity:
	//
	//   1. **Authored overlap exit** (A+B->B). The LSComponent knows
	//      the current primary was last frame's secondary, so we promote
	//      `LastSecondaryOutputPose -> LastPrimaryOutputPose` and keep
	//      zone / damping state continuous.
	//
	//   2. **Section A -> B cut, no overlap** (`bPrimaryChanged` set by
	//      the LSComponent). Without reseeding, damping (Distance /
	//      FOV / Roll) carries the previous shot's pose values into the
	//      new shot's first frame. The camera glides from Shot A's
	//      framing toward Shot B's authored values over the IIR window
	//      instead of cutting cleanly. Reseeding here keeps cuts as cuts.
	//
	// Designer-visible cost on true hard cuts: one hard-seed frame where
	// the anchor snaps to the authored screen position instead of riding
	// the previous shot's soft-zone trajectory.
	if (bPrimaryChanged)
	{
		if (bPrimaryWasPreviousSecondary && bHasLastSecondaryOutputPose)
		{
			LastPrimaryOutputPosition = LastSecondaryOutputPosition;
			LastPrimaryOutputRotation = LastSecondaryOutputRotation;
			LastPrimaryDistance       = LastSecondaryDistance;
			LastPrimaryFOV            = LastSecondaryFOV;
			LastPrimaryRoll           = LastSecondaryRoll;
			bHasLastPrimaryOutputPose = true;
		}
		else
		{
			bHasLastPrimaryOutputPose = false;
			LastPrimaryDistance       = -1.f;
			LastPrimaryFOV            = -1.f;
			LastPrimaryRoll           = TNumericLimits<float>::Max();
		}
	}

	if (bWillBeInBlend && bSecondaryChanged)
	{
		// A+B->A+C: C must not inherit B's zone / damping prior.
		bHasLastSecondaryOutputPose = false;
		LastSecondaryDistance       = -1.f;
		LastSecondaryFOV            = -1.f;
		LastSecondaryRoll           = TNumericLimits<float>::Max();
	}

	Shot = InPrimaryShot;

	// Secondary state is active only when both a secondary Shot AND a
	// transition asset are provided. A null transition with a secondary
	// Shot collapses to primary-only behavior: primary is the sole solver
	// input, secondary is silently ignored. Null `EnterTransition` = hard cut,
	// equivalent to no blending at the section boundary (incoming snaps in only when
	// the outgoing's range ends and removes itself from the override map).
	if (bWillBeInBlend)
	{
		SecondaryShot         = *InSecondaryShot;
		bHasSecondaryShot     = true;
		ActiveBlendTransition = InTransition;
		ActiveBlendAlpha      = FMath::Clamp(InAlpha, 0.0f, 1.0f);
	}
	else
	{
		// Reset secondary state so OnTickNode takes the single-Shot
		// path. Clearing the TObjectPtr also lets the asset GC if the
		// LSComponent has no other entry holding it.
		bHasSecondaryShot     = false;
		ActiveBlendTransition = nullptr;
		ActiveBlendAlpha      = 0.0f;
		// SecondaryShot's content is left as-is (cheap value type; will be
		// overwritten on the next overlap activation).

		// Drop the secondary prior-pose cache too. The next blend the
		// LSComponent triggers will likely be a *different* secondary Shot
		// than the one this cache was derived from, and projecting the new
		// shot's anchor through the old shot's pose would NaN the zone math
		// in the worst case (anchor behind camera) or just produce a one-
		// frame visible glitch in the best.
		bHasLastSecondaryOutputPose = false;
		LastSecondaryDistance       = -1.f;
		LastSecondaryFOV            = -1.f;
		LastSecondaryRoll           = TNumericLimits<float>::Max();
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraCompositionFramingNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowCompositionFramingGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos())
	{
		return;
	}

	constexpr uint8 KForeground = 1;

	// Orange sphere at the resolved Placement anchor; cyan sphere at the
	// resolved Aim anchor (when distinct). Re-resolves each frame so the
	// gizmo always shows the current world point even when the solver
	// decided to skip the pose update for the frame.
	FVector PlacementAnchorPos;
	if (Shot.Placement.PlacementAnchor.ResolveWorldPosition(Shot.Targets, PlacementAnchorPos))
	{
		Draw.DrawSphere(
			PlacementAnchorPos, /*Radius=*/12.f,
			FComposableCameraViewportDebugColors::CompositionFramingPlacement(),
			/*Alpha=*/120, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Shot Placement"));
	}
	FVector AimAnchorPos;
	if (Shot.Aim.AimAnchor.ResolveWorldPosition(Shot.Targets, AimAnchorPos))
	{
		Draw.DrawSphere(
			AimAnchorPos, /*Radius=*/10.f,
			FComposableCameraViewportDebugColors::CompositionFramingAim(),
			/*Alpha=*/120, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Shot Aim"));
	}

	// Smaller white spheres at each tracked Target's pivot. Useful for
	// confirming "right actor + right bone + right offset" before the
	// solver sees them.
	for (const FComposableCameraShotTarget& T : Shot.Targets)
	{
		FVector Pivot;
		if (T.Target.ResolveWorldPoint(Pivot))
		{
			Draw.DrawSphere(
				Pivot, /*Radius=*/6.f,
				FComposableCameraViewportDebugColors::CompositionFramingTarget(),
				/*Alpha=*/100, KForeground, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Shot Target"));
		}
	}
}
#endif

// ============================================================================
// FComposableCameraCompositionFramingNodeEvaluator
// ============================================================================

FComposableCameraCompositionFramingNodeEvaluator::FComposableCameraCompositionFramingNodeEvaluator()
{
	SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects);
}

FComposableCameraCompositionFramingNodeEvaluator::~FComposableCameraCompositionFramingNodeEvaluator()
{
#if !UE_BUILD_SHIPPING
	GComposableCameraFramingActiveEvaluators.Remove(this);
#endif
}

void FComposableCameraCompositionFramingNodeEvaluator::OnInitialize()
{
	const auto* T = GetNodeTemplate();
	PrimaryShot = T ? T->Shot : FComposableCameraShot{};
	bDrivenBySequencer = false;
	bHasSecondaryShot = false;
	ActiveBlendTransition = nullptr;
	ActiveBlendAlpha = 0.0f;

	for (FComposableCameraShotTarget& Target : PrimaryShot.Targets)
	{
		if (Target.BoundsShape == EShotTargetBoundsShape::AutoFromComponentBounds)
		{
			Target.RefreshAutoBoundsCache();
		}
	}

	LocalFrameCounter = 0;
	bLastTickWasUnresolved = false;
	LastUnresolvedTargetCount = INDEX_NONE;
	bHasLastPrimaryOutputPose = false;
	bHasLastSecondaryOutputPose = false;
	LastPrimaryDistance = -1.f;
	LastSecondaryDistance = -1.f;
	LastPrimaryFOV = -1.f;
	LastSecondaryFOV = -1.f;
	LastPrimaryRoll = TNumericLimits<float>::Max();
	LastSecondaryRoll = TNumericLimits<float>::Max();

#if !UE_BUILD_SHIPPING
	GComposableCameraFramingActiveEvaluators.Add(this);
#endif
}

void FComposableCameraCompositionFramingNodeEvaluator::OnEvaluationStopped()
{
#if !UE_BUILD_SHIPPING
	GComposableCameraFramingActiveEvaluators.Remove(this);
#endif
	ActiveBlendTransition = nullptr;
	bHasSecondaryShot = false;
}

void FComposableCameraCompositionFramingNodeEvaluator::OnTeardown()
{
	OnEvaluationStopped();
}

void FComposableCameraCompositionFramingNodeEvaluator::OnAddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(ActiveBlendTransition);
}

#if WITH_EDITOR
void FComposableCameraCompositionFramingNodeEvaluator::OnLiveEditRefresh(FName /*PropertyName*/)
{
	if (!bDrivenBySequencer)
	{
		if (const auto* T = GetNodeTemplate())
		{
			PrimaryShot = T->Shot;
			for (FComposableCameraShotTarget& Target : PrimaryShot.Targets)
			{
				if (Target.BoundsShape == EShotTargetBoundsShape::AutoFromComponentBounds)
				{
					Target.RefreshAutoBoundsCache();
				}
			}
		}
	}
}
#endif

void FComposableCameraCompositionFramingNodeEvaluator::SetActiveShotsFromSequencer(
	const FComposableCameraShot& InPrimaryShot,
	const FComposableCameraShot* InSecondaryShot,
	UComposableCameraTransitionDataAsset* InTransition,
	float InAlpha,
	bool bPrimaryChanged,
	bool bPrimaryWasPreviousSecondary,
	bool bSecondaryChanged)
{
	bDrivenBySequencer = true;
	const bool bWillBeInBlend = (InSecondaryShot != nullptr && InTransition != nullptr);

	if (bPrimaryChanged)
	{
		if (bPrimaryWasPreviousSecondary && bHasLastSecondaryOutputPose)
		{
			LastPrimaryOutputPosition = LastSecondaryOutputPosition;
			LastPrimaryOutputRotation = LastSecondaryOutputRotation;
			LastPrimaryDistance = LastSecondaryDistance;
			LastPrimaryFOV = LastSecondaryFOV;
			LastPrimaryRoll = LastSecondaryRoll;
			bHasLastPrimaryOutputPose = true;
		}
		else
		{
			bHasLastPrimaryOutputPose = false;
			LastPrimaryDistance = -1.f;
			LastPrimaryFOV = -1.f;
			LastPrimaryRoll = TNumericLimits<float>::Max();
		}
	}

	if (bWillBeInBlend && bSecondaryChanged)
	{
		bHasLastSecondaryOutputPose = false;
		LastSecondaryDistance = -1.f;
		LastSecondaryFOV = -1.f;
		LastSecondaryRoll = TNumericLimits<float>::Max();
	}

	PrimaryShot = InPrimaryShot;

	if (bWillBeInBlend)
	{
		SecondaryShot = *InSecondaryShot;
		bHasSecondaryShot = true;
		ActiveBlendTransition = InTransition;
		ActiveBlendAlpha = FMath::Clamp(InAlpha, 0.0f, 1.0f);
	}
	else
	{
		bHasSecondaryShot = false;
		ActiveBlendTransition = nullptr;
		ActiveBlendAlpha = 0.0f;
		bHasLastSecondaryOutputPose = false;
		LastSecondaryDistance = -1.f;
		LastSecondaryFOV = -1.f;
		LastSecondaryRoll = TNumericLimits<float>::Max();
	}
}

void FComposableCameraCompositionFramingNodeEvaluator::OnTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	using namespace ComposableCameraSystem::ShotSolver;

	const int32 RefreshSnapshot = LocalFrameCounter;
	RefreshShotBoundsCaches(PrimaryShot, RefreshSnapshot);

	FShotSolveContext Context;
	Context.ViewportAspectRatio = (ExternalAspectRatioOverride > 0.f)
		? ExternalAspectRatioOverride
		: UE::ComposableCameras::GetEffectiveViewportAspectRatio(GetOwningPlayerCameraManager());

	const float UpstreamFOV = static_cast<float>(CurrentCameraPose.GetEffectiveFieldOfView());
	Context.PreviousFrameFOV =
		(UpstreamFOV > 0.f)
			? UpstreamFOV
			: ((PrimaryShot.Lens.FOVMode == EShotFOVMode::Manual) ? PrimaryShot.Lens.ManualFOV : 79.f);

	FShotPriorPose PrimaryPrior;
	const FShotPriorPose* PrimaryPriorPtr = nullptr;
	if (bHasLastPrimaryOutputPose)
	{
		PrimaryPrior.Position = LastPrimaryOutputPosition;
		PrimaryPrior.Rotation = LastPrimaryOutputRotation;
		PrimaryPrior.LastDistance = LastPrimaryDistance;
		PrimaryPrior.LastFOV = LastPrimaryFOV;
		PrimaryPrior.LastRoll = LastPrimaryRoll;
		PrimaryPriorPtr = &PrimaryPrior;
	}

	Context.bLogWarnings = !bLastTickWasUnresolved || LastUnresolvedTargetCount != PrimaryShot.Targets.Num();
	const FShotSolveResult PrimaryResult = SolveShot(PrimaryShot, Context, PrimaryPriorPtr, DeltaTime);

	if (!PrimaryResult.bValid)
	{
		const bool bShouldEmitDetailedWarn =
			!bLastTickWasUnresolved
			|| LastUnresolvedTargetCount != PrimaryShot.Targets.Num();
		if (bShouldEmitDetailedWarn)
		{
			const UObject* OwnerObj = GetEvaluationContextOwner();
			const UObject* OwnerObjOuter = OwnerObj ? OwnerObj->GetOuter() : nullptr;
			FString TargetsDump;
			if (PrimaryShot.Targets.Num() == 0)
			{
				TargetsDump = TEXT("Targets[] is EMPTY (Shot has no targets -SingleTarget anchor mode will fail with TargetIndex out of range)");
			}
			else
			{
				for (int32 i = 0; i < PrimaryShot.Targets.Num(); ++i)
				{
					const FComposableCameraTargetInfo& T = PrimaryShot.Targets[i].Target;
					AActor* Resolved = T.ResolveActor();
					const FString PathStr = T.Actor.ToSoftObjectPath().ToString();
					const UWorld* ResolvedWorld = Resolved ? Resolved->GetWorld() : nullptr;
					const TCHAR* WorldTypeStr = TEXT("<none>");
					if (ResolvedWorld)
					{
						switch (ResolvedWorld->WorldType)
						{
						case EWorldType::Editor:        WorldTypeStr = TEXT("Editor");        break;
						case EWorldType::EditorPreview: WorldTypeStr = TEXT("EditorPreview"); break;
						case EWorldType::PIE:           WorldTypeStr = TEXT("PIE");           break;
						case EWorldType::Game:          WorldTypeStr = TEXT("Game");          break;
						case EWorldType::GamePreview:   WorldTypeStr = TEXT("GamePreview");   break;
						default: break;
						}
					}
					TargetsDump += FString::Printf(
						TEXT("\n    Targets[%d]: SoftPath='%s' Resolved=%s%s%s"),
						i,
						*PathStr,
						Resolved ? *Resolved->GetName() : TEXT("<null>"),
						Resolved ? *FString::Printf(TEXT(" (in %s world)"), WorldTypeStr) : TEXT(""),
						T.bUseBoneAsPivot ? *FString::Printf(TEXT(" Bone='%s'"), *T.BoneName.ToString()) : TEXT(""));
				}
			}

			const TCHAR* AnchorModeStr = TEXT("?");
			switch (PrimaryShot.Placement.PlacementAnchor.Mode)
			{
			case EShotAnchorMode::SingleTarget:          AnchorModeStr = TEXT("SingleTarget"); break;
			case EShotAnchorMode::WeightedWorldCentroid: AnchorModeStr = TEXT("WeightedWorldCentroid"); break;
			case EShotAnchorMode::FixedWorldPosition:    AnchorModeStr = TEXT("FixedWorldPosition"); break;
			}

			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("CompositionFramingNode: Primary SolveShot FAILED on '%s' (outer='%s'). "
				     "PlacementAnchor.Mode=%s, TargetIndex=%d, Targets.Num()=%d.%s\n"
				     "  -> Camera will fall back to upstream pose."),
				OwnerObj ? *OwnerObj->GetName() : TEXT("<no owner>"),
				OwnerObjOuter ? *OwnerObjOuter->GetName() : TEXT("<none>"),
				AnchorModeStr,
				PrimaryShot.Placement.PlacementAnchor.TargetIndex,
				PrimaryShot.Targets.Num(),
				*TargetsDump);
		}
		bLastTickWasUnresolved = true;
		LastUnresolvedTargetCount = PrimaryShot.Targets.Num();
		SetLastTickFramingFailed(true);
		OutCameraPose = CurrentCameraPose;
		++LocalFrameCounter;
		return;
	}

	bLastTickWasUnresolved = false;
	LastUnresolvedTargetCount = INDEX_NONE;
	SetLastTickFramingFailed(false);

	FComposableCameraPose PrimaryPose;
	ApplySolverResultToPose(PrimaryResult, CurrentCameraPose, PrimaryPose);

	LastPrimaryOutputPosition = PrimaryResult.CameraPosition;
	LastPrimaryOutputRotation = PrimaryResult.CameraRotation;
	LastPrimaryDistance = PrimaryResult.EffectiveDistance;
	LastPrimaryFOV = PrimaryResult.FieldOfView;
	LastPrimaryRoll = PrimaryResult.CameraRotation.Roll;
	bHasLastPrimaryOutputPose = true;

	UComposableCameraTransitionBase* TransInst =
		(bHasSecondaryShot && ActiveBlendTransition)
			? ActiveBlendTransition->Transition.Get()
			: nullptr;

	if (TransInst)
	{
		RefreshShotBoundsCaches(SecondaryShot, RefreshSnapshot);

		FShotPriorPose SecondaryPrior;
		const FShotPriorPose* SecondaryPriorPtr = nullptr;
		if (bHasLastSecondaryOutputPose)
		{
			SecondaryPrior.Position = LastSecondaryOutputPosition;
			SecondaryPrior.Rotation = LastSecondaryOutputRotation;
			SecondaryPrior.LastDistance = LastSecondaryDistance;
			SecondaryPrior.LastFOV = LastSecondaryFOV;
			SecondaryPrior.LastRoll = LastSecondaryRoll;
			SecondaryPriorPtr = &SecondaryPrior;
		}

		FShotSolveContext SecondaryContext = Context;
		SecondaryContext.bLogWarnings = false;
		const FShotSolveResult SecondaryResult = SolveShot(SecondaryShot, SecondaryContext, SecondaryPriorPtr, DeltaTime);
		if (SecondaryResult.bValid)
		{
			FComposableCameraPose SecondaryPose;
			ApplySolverResultToPose(SecondaryResult, CurrentCameraPose, SecondaryPose);

			LastSecondaryOutputPosition = SecondaryResult.CameraPosition;
			LastSecondaryOutputRotation = SecondaryResult.CameraRotation;
			LastSecondaryDistance = SecondaryResult.EffectiveDistance;
			LastSecondaryFOV = SecondaryResult.FieldOfView;
			LastSecondaryRoll = SecondaryResult.CameraRotation.Roll;
			bHasLastSecondaryOutputPose = true;

			const float EasedAlpha = FMath::Clamp(TransInst->GetBlendWeightAt(ActiveBlendAlpha), 0.0f, 1.0f);
			OutCameraPose = PrimaryPose;
			OutCameraPose.BlendBy(SecondaryPose, EasedAlpha);
			++LocalFrameCounter;
			return;
		}
	}

	OutCameraPose = PrimaryPose;
	++LocalFrameCounter;
}

#if !UE_BUILD_SHIPPING
void FComposableCameraCompositionFramingNodeEvaluator::OnDrawDebug(
	FComposableCameraDebugDrawSink& Draw,
	bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowCompositionFramingGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos())
	{
		return;
	}

	constexpr uint8 KForeground = 1;

	FVector PlacementAnchorPos;
	if (PrimaryShot.Placement.PlacementAnchor.ResolveWorldPosition(PrimaryShot.Targets, PlacementAnchorPos))
	{
		Draw.DrawSphere(
			PlacementAnchorPos, /*Radius=*/12.f,
			FComposableCameraViewportDebugColors::CompositionFramingPlacement(),
			/*Alpha=*/120, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Shot Placement"));
	}
	FVector AimAnchorPos;
	if (PrimaryShot.Aim.AimAnchor.ResolveWorldPosition(PrimaryShot.Targets, AimAnchorPos))
	{
		Draw.DrawSphere(
			AimAnchorPos, /*Radius=*/10.f,
			FComposableCameraViewportDebugColors::CompositionFramingAim(),
			/*Alpha=*/120, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Shot Aim"));
	}

	for (const FComposableCameraShotTarget& T : PrimaryShot.Targets)
	{
		FVector Pivot;
		if (T.Target.ResolveWorldPoint(Pivot))
		{
			Draw.DrawSphere(
				Pivot, /*Radius=*/6.f,
				FComposableCameraViewportDebugColors::CompositionFramingTarget(),
				/*Alpha=*/100, KForeground, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Shot Target"));
		}
	}
}
#endif

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraCompositionFramingNode, FComposableCameraCompositionFramingNodeEvaluator)
