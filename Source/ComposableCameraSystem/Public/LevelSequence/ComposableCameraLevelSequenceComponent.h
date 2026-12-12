// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraShot.h"
#include "Debug/ComposableCameraTrace.h"
#include "LevelSequence/ComposableCameraTypeAssetReference.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "ComposableCameraLevelSequenceComponent.generated.h"

class UCineCameraComponent;
class FComposableCameraCompositionFramingNodeEvaluator;
class UComposableCameraCompositionFramingNode;
class UComposableCameraTransitionDataAsset;
class UComposableCameraInstanceData;
class UMovieSceneComposableCameraInstanceTrack;
class UMovieSceneSequencePlayer;
class UMovieSceneComposableCameraPatchSection;
struct FComposableCameraEvaluator;
struct FComposableCameraPose;

/**
 * Per-section editor-preview overlay state owned by
 * UComposableCameraLevelSequenceComponent::SequencerPatchOverlays.
 *
 * Top-level USTRUCT (not nested) because UHT rejects USTRUCT-inside-UCLASS.
 * One entry per active patch section; map key is the section pointer.
 */
USTRUCT()
struct FComposableCameraSequencerPatchOverlay
{
	GENERATED_BODY()

	/** Lazy-constructed non-Actor evaluator for this section (zero SpawnActor).
	 *  GC references inside Evaluator are walked via UComposableCameraLevelSequenceComponent::AddReferencedObjects. */
	TSharedPtr<FComposableCameraEvaluator> Evaluator;

	/** Latest parameter block sampled from the section's channels at the
	 *  current playhead frame; re-pushed every frame the section is in-range
	 *  so per-tick application sees animated values. */
	UPROPERTY()
	FComposableCameraParameterBlock LatestParameters;

	/** Latest ExposedVariables block sampled for this section. Kept separate from LatestParameters:
	 *  parameters and variables are distinct slot namespaces and may share a name. */
	UPROPERTY()
	FComposableCameraParameterBlock LatestVariables;

	/** Snapshot of last-applied persistent (!bResetEveryFrame) exposed variables
	 *  so unchanged Sequencer channel values do not clobber runtime graph mutations.
	 *  Walked via UComposableCameraLevelSequenceComponent::AddReferencedObjects. */
	UPROPERTY()
	FComposableCameraParameterBlock LastAppliedVariablesSnapshot;

	/** Envelope alpha at the current frame, computed by the caller via
	 *  PatchEnvelope::ComputeStatelessAlpha. 0 = no contribution, 1 = full. */
	float Alpha = 0.f;

	/** PatchAsset and compiled EvaluationRevision used to build Evaluator. Rebuilt on mismatch. */
	TWeakObjectPtr<class UComposableCameraPatchTypeAsset> BuiltPatchAsset;
	uint32 BuiltRevision = 0;

	/** True once initial persistent exposed variables have been snapshotted for Evaluator. */
	bool bHasAppliedInitialVariables = false;
};

/**
 * Actor component that drives a composable camera in the Level Sequence path.
 *
 * Holds a FComposableCameraTypeAssetReference (TypeAsset + editable Parameters
 * / Variables bags) and references an OutputCineCameraComponent on the same
 * Actor. On activation, the component spawns a transient
 * AComposableCameraCameraBase, runs its nodes each tick (without a
 * PlayerCameraManager), and projects the resulting pose onto the CineCamera
 * so Sequencer's Camera Cut Track and viewport Pilot both see the CCS camera
 * natively via the standard UCameraComponent path.
 *
 * Pure UActorComponent, not a USceneComponent. The component holds no
 * transform of its own; it is a logic-and-data driver. The owning Actor is
 * expected to provide a UCineCameraComponent as its RootComponent (that's
 * what AComposableCameraLevelSequenceActor does), and to hand us the
 * reference via OutputCineCameraComponent during construction. If a designer
 * adds this component to an arbitrary Actor (BlueprintSpawnableComponent),
 * OnRegister falls back to FindComponentByClass<UCineCameraComponent>(GetOwner())
 *. The component will then drive whatever CineCamera is first found on the
 * owning Actor, or be a no-op if none exists.
 *
 * Why ActorComponent not SceneComponent
 * -------------------------------------
 * Previously this was a USceneComponent whose RootComponent role doubled as
 * a parent for the CineCamera child. That arrangement collided with UE's
 * DefaultSubobject semantics (a component creating its own
 * CreateDefaultSubobject<UCineCameraComponent> registered the CineCamera as
 * a sub-subobject of the component, invisible to the Actor's component tree
 * and therefore invisible to USceneComponent::GetChildrenComponents and
 * AActor::FindComponentByClass<UCameraComponent>). PCM::SetViewTarget's
 * implicit-activation filter relies on that traversal and silently bailed,
 * which manifested as "second camera never activates" for blended Camera
 * Cut sections. See the diagnostic log that uncovered it.
 *
 * With the CineCamera as the Actor's RootComponent and this component as a
 * plain sibling UActorComponent, the engine's standard "find a CameraComponent
 * on the actor" path trivially finds the root, PCM::SetViewTarget creates
 * the proxy, and we go down the same fast path ACineCameraActor uses. No
 * special-case walks needed.
 *
 * Compatibility & responsibilities remain unchanged:
 *   - PCM-independent evaluation (via UE::ComposableCameras::ConstructCameraFromTypeAsset).
 *   - Per-tick bag ->RuntimeDataBlock re-sync before TickCamera.
 *   - Pose projection to OutputCineCameraComponent (position + rotation only).
 *   - On-demand tick gating via SetEvaluationEnabled.
 */
UCLASS(ClassGroup = (ComposableCameraSystem), meta = (BlueprintSpawnableComponent))
class COMPOSABLECAMERASYSTEM_API UComposableCameraLevelSequenceComponent : public UActorComponent
{
	GENERATED_BODY()
	friend class FCCSReviewLegacyVariableTest;
	friend class FComposableCameraBatch7LevelSequenceSubGraphUDSPreChangeTest;
	friend class FComposableCameraBatch7InstanceInputsNoResetEveryFramePinTest;
	friend class FComposableCameraBatch10WeakObjectPtrKeyFuncsTest;
	friend class FComposableCameraBatch10SequencerPatchPersistentVariableTest;

public:
	UComposableCameraLevelSequenceComponent();

	/** The TypeAsset reference + its per-instance parameter and variable bags.
	 *  Editing TypeAsset from the Details panel rebuilds the bags on
	 *  PostEditChangeProperty; editing individual parameter values rebuilds
	 *  the internal camera so the new values are reflected in the pose.
	 *  Not BlueprintReadWrite: the nested FInstancedPropertyBag fields are not
	 *  Blueprint-supported (see the struct comment). */
	UPROPERTY(EditAnywhere, Category = "Composable Camera")
	FComposableCameraTypeAssetReference TypeAssetReference;

	/** Managed outputs are evaluated by MovieScene, including subframe render samples. */
	UPROPERTY()
	bool bCameraInstanceDriven = false;
	/** Persistent ownership also distinguishes a copied track from the original output. */
	UPROPERTY()
	TObjectPtr<UMovieSceneComposableCameraInstanceTrack> CameraInstanceOwner;
	void EvaluateCameraInstance(const UComposableCameraInstanceData& Values, float DeltaTime, bool bReset);
	void FlushPendingSequencerPatchOverlays();
	void ReleaseCameraInstance();
	bool HasCameraInstanceResult() const { return bHasCameraInstanceResult; }
	void InvalidateCameraInstanceResult() { bHasCameraInstanceResult = false; }

	/** Reference to the Actor's UCineCameraComponent used as the viewport
	 *  terminal. Assigned by the owning Actor's constructor (primary path)
	 *  or resolved in OnRegister via FindComponentByClass (fallback for
	 *  arbitrary Actor hosts). The component does not own lifetime of the
	 *  CineCamera. The Actor does.
	 *
	 *  No edit/visible specifier on purpose: `AComposableCameraLevelSequenceActor`
	 *  exposes the same `UCineCameraComponent` via its own `OutputCineCameraComponent`
	 *  UPROPERTY (the surface designers actually use to author optics). Adding
	 *  Visible/EditAnywhere here would create TWO UPROPERTY paths reaching the
	 *  same component instance. When the Details panel walks the actor's
	 *  property map, `UpdateSinglePropertyMapRecursive` follows both paths,
	 *  hits the component on the second path, and recurses without cycle
	 *  detection (StackOverflow inside SDetailsView::SetObjects on Track / actor
	 *  selection). Plain `UPROPERTY()` keeps GC tracking + retains the value
	 *  through serialization but skips Details panel walking. */
	UPROPERTY()
	TObjectPtr<UCineCameraComponent> OutputCineCameraComponent;

	// UActorComponent.
	virtual void OnRegister() override;
	virtual void OnUnregister() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void BeginDestroy() override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	/** Tear down or scrub any internal/overlay evaluators and cached structs referencing ChangedStruct before in-place layout recompile. */
	void HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct);
#endif

	// --- Sequencer-facing API --------------------------------------------

	/**
	 * Enable or disable component-driven evaluation.
	 *
	 * Level Sequence Spawn Tracks own actor lifetime. This flag is a local
	 * component switch used by teardown / external hosts; disabling destroys the
	 * transient internal camera, and enabling evaluates lazily on the next tick.
	 */
	void SetEvaluationEnabled(bool bEnabled);

	/** Access the internal non-Actor evaluator for editor-side inspection / testing. */
	FComposableCameraEvaluator* GetInternalEvaluator() const { return InternalEvaluator.Get(); }

	/** External "TypeAsset was just swapped" entry for non-Details-panel paths
	 *  (e.g. the Sequencer track editor's "Camera Type Asset" picker). Performs
	 *  the same chain `PostEditChangeProperty` does on a TypeAsset edit:
	 *  rebuild parameter / variable bag layouts from the new asset, then
	 *  destroy + respawn the InternalCamera so the next tick reflects the
	 *  new TypeAsset. Caller is responsible for setting `TypeAssetReference.TypeAsset`
	 *  before calling this. Marks the component dirty for transaction tracking. */
	void NotifyTypeAssetExternallyChanged();

	// --- Sequencer Patch Overlay (driven by Patch TrackInstance) ---------
	//
	// Per-frame the Patch track's TrackInstance::OnAnimate walks its in-range
	// sections, resolves each section's TargetActorBinding to its bound LS
	// Actor, and pushes (section, sampled parameter block, envelope alpha)
	// here. This LS Component's own TickComponent walks the registered overlays
	// after ticking InternalCamera, runs each overlay's cached evaluator with
	// the running pose as input, and blends the result by alpha. Final patched
	// pose (Position + Rotation + FOV) is projected onto the CineCamera.
	//
	// Same path runs in BOTH editor preview (Sequencer scrub in the editor
	// viewport) AND PIE (Camera Cut Track targets the LS Actor). Spawn Tracks
	// own LS Actor lifetime; patches naturally apply only while their host
	// component exists and ticks.
	//
	// Patches added via the BP library `AddCameraPatch(PlayerIndex, ContextName, ...)`
	// are a separate path that lives on the gameplay PCM/Director, not here.
	// The two surfaces are intentionally orthogonal.
	//
	// 1-frame lag note: TrackInstance::OnAnimate may run AFTER this component's
	// TickComponent within a given frame, in which case the overlay state used
	// for projection is the previous frame's. Visually imperceptible during
	// scrub / playback; intentional trade-off vs. a more invasive ordering hack.

	/** Push (or refresh) an overlay registration for `Section`. Called every
	 *  frame the section is in-range. The pre-computed `EnvelopeAlpha` (from
	 *  the section's playhead position via `PatchEnvelope::ComputeStatelessAlpha`)
	 *  drives the BlendBy. The component caches a transient evaluator actor
	 *  per section (lazy-spawned on first use, destroyed on Remove or component
	 *  teardown). Intentionally accepts the parameter block by value. Caller
	 *  builds it per-frame from the section's channel curves. */
	void SetSequencerPatchOverlay(
		UMovieSceneComposableCameraPatchSection* Section,
		const FComposableCameraParameterBlock& Parameters,
		float EnvelopeAlpha);
	/** Same as above with separate ExposedParameters / ExposedVariables blocks. */
	void SetSequencerPatchOverlay(
		UMovieSceneComposableCameraPatchSection* Section,
		const FComposableCameraParameterBlock& Parameters,
		const FComposableCameraParameterBlock& Variables,
		float EnvelopeAlpha);

	/** Remove an overlay registration when the section leaves its range or
	 *  when the TrackInstance shuts down. Destroys the cached evaluator actor.
	 *  Idempotent. Safe to call on a section that wasn't registered. */
	void RemoveSequencerPatchOverlay(UMovieSceneComposableCameraPatchSection* Section);
	void RemoveSequencerPatchOverlay(const TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>& SectionKey);

	/** Prune any overlay entries whose section weak key has become stale/invalid. */
	void RemoveStaleSequencerPatchOverlays();

	/** Capture this LS Component's currently-registered Sequencer patch overlays
	 *  as Debug Panel snapshot rows. Called by the panel's `BuildPatchesLines`
	 *  (it walks every LS Component in the world and merges results with the
	 *  PatchManager-side snapshot). One snapshot row per overlay, sorted by
	 *  the section's resolved LayerIndex (matches the per-tick apply order so
	 *  the panel rows reflect actual composition order). Each entry has
	 *  `Source = EComposableCameraPatchSource::Sequencer` and `HostActorName`
	 *  populated so the renderer can prefix "[Seq]" / suffix "on Actor". */
	void BuildSequencerPatchSnapshot(TArray<struct FComposableCameraPatchSnapshot>& OutPatches) const;

	using FRegisteredComponentSet = TSet<
		TWeakObjectPtr<UComposableCameraLevelSequenceComponent>,
		TWeakObjectPtrSetKeyFuncs<TWeakObjectPtr<UComposableCameraLevelSequenceComponent>>>;

	/** Active registered LS components (game-thread only), avoiding GetObjectsOfClass scans in debug inspectors. */
	static const FRegisteredComponentSet& GetRegisteredComponents();

	// --- Sequencer Shot Override (driven by Shot TrackInstance) -----------
	//
	// Per-frame the Shot track's TrackInstance::OnAnimate walks its in-range
	// sections, resolves the parent-binding's bound LS Actor, and pushes
	// (Section, Shot, RowIndex) here. This LS Component's TickComponent
	// applies the active override BEFORE InternalCamera->TickCamera, by
	// pushing the primary Shot and optional secondary overlap Shot into the
	// first found UComposableCameraCompositionFramingNode inside the
	// InternalCamera's CameraNodes array.
	//
	// Section exit: CompositionFramingNode::Shot retains the last-written
	// value when no override is active (gap between sections / past the
	// final section). Camera holds last framing.
	//
	// 1-frame lag: TrackInstance::OnAnimate may run AFTER this component's
	/** Clear all active patch overlays (used when stopping or tearing down). */
private:
	/** Pure non-Actor internal evaluator constructed lazily on first evaluation (zero SpawnActor).
	 *  Tracked via UComposableCameraLevelSequenceComponent::AddReferencedObjects. */
	TSharedPtr<FComposableCameraEvaluator> InternalEvaluator;

	/** Reused across EvaluateOnce ticks so per-frame bag sync does not allocate new TMap buckets. */
	UPROPERTY(Transient)
	FComposableCameraParameterBlock ReusableEvaluationBlock;

	/** Reused ExposedVariables block for EvaluateOnce (separate namespace from ReusableEvaluationBlock). */
	UPROPERTY(Transient)
	FComposableCameraParameterBlock ReusableVariableEvaluationBlock;

	/** TypeAsset EvaluationRevision latched when the free-standing InternalEvaluator was built. */
	uint32 FreeStandingTypeRevision = 0;

	/** Reused across ApplySequencerPatchOverlays ticks so persistent-variable filtering avoids per-frame TMap heap churn. */
	UPROPERTY(Transient)
	FComposableCameraParameterBlock ReusableOverlayEvaluationBlock;

	/** Snapshot of last-applied Variables bag values so un-animated persistent ExposedVariables keep graph mutations across ticks. */
	UPROPERTY(Transient)
	FComposableCameraParameterBlock LastAppliedVariablesSnapshot;

	/** Transient snapshot of last-applied Variables bag for bCameraInstanceDriven mode so
	 *  persistent (!bResetEveryFrame) exposed variables preserve runtime SetVariable mutations. */
	UPROPERTY(Transient)
	FInstancedPropertyBag LastAppliedInstanceVariables;

	/** Cached first CompositionFramingNodeEvaluator in InternalEvaluator's Arena (invalidated with InternalEvaluator). */
	FComposableCameraCompositionFramingNodeEvaluator* CachedFramingEvaluator = nullptr;
	/** Legacy UObject fallback framing node cache. */
	TWeakObjectPtr<UComposableCameraCompositionFramingNode> CachedFramingNode;
	// Stable cold-start seed, independent of the previous evaluated output transform.
	FTransform CameraInstanceInitialTransform = FTransform::Identity;
	bool bHasCameraInstanceInitialTransform = false;
	uint32 CameraInstanceTypeRevision = 0;
	bool bHasCameraInstanceResult = false;
	bool bSequencerPatchOverlayDirty = false;

	/** Local evaluation switch; see SetEvaluationEnabled. */
	bool bEvaluationEnabled = false;

	/** One-shot zero-delta evaluation consumed by TickComponent after enabling. */
	bool bEvaluateNextTickWithZeroDelta = false;

	/** Spawn InternalCamera if it doesn't exist yet, then call
	 *  ConstructCameraFromTypeAsset with the current bag values. Safe to call
	 *  repeatedly; reuses an existing camera when the TypeAsset hasn't changed. */
	void EnsureInternalCamera(const UComposableCameraInstanceData* InstanceValues = nullptr);

	/** Destroy InternalCamera and spawn a fresh one. Called from
	 *  PostEditChangeProperty when TypeAsset changes. */
	void RebuildInternalCamera();

	/** Project a pose into OutputCineCameraComponent. Position and rotation
	 *  are written unconditionally unless framing failed; optics are projected
	 *  for managed CameraInstance outputs or when an active Patch overlay forces FOV. */
	EComposableCameraTraceProjectionStatus ProjectPoseToCineCamera(const FComposableCameraPose& Pose, bool bForceProjectOptics = false);

#if UE_COMPOSABLE_CAMERA_TRACE
	void TraceLevelSequenceEvaluationFrame(
		const FComposableCameraPose& Pose,
		EComposableCameraTraceProjectionStatus ProjectionStatus,
		uint64 FrameCycle);
#endif

	/** Release the internal evaluator and all Sequencer patch/shot overlays. */
	void DestroyInternalCamera();
	void ReleaseInternalEvaluatorOnly();

	/** Apply ExposedParameters, bResetEveryFrame ExposedVariables, and changed/initial persistent
	 *  ExposedVariables from Overlay.LatestParameters onto Overlay.Evaluator's runtime data block. */
	void ApplyOverlayParameterInputs(
		const class UComposableCameraPatchTypeAsset& Asset,
		FComposableCameraSequencerPatchOverlay& Overlay);

	/** Apply every active patch overlay (sorted by the section's resolved LayerIndex)
	 *  onto `InOutPose`. Returns true when at least one overlay with Alpha > 0 applied. */
	bool ApplySequencerPatchOverlays(FComposableCameraPose& InOutPose, float DeltaTime);

	/** Resolve a DeltaTime that follows the owning Level Sequence playback
	 *  speed. Falls back to world DeltaTime when this component is not owned by
	 *  a Sequencer-spawned actor or no player can be found. */
	float ResolveSequencerAwareDeltaTime(float WorldDeltaTime);

	/** Find the runtime sequence player whose spawn register owns this
	 *  component's Actor. Editor preview resolves through EditorHooks instead. */
	UMovieSceneSequencePlayer* ResolveOwningSequencePlayer();

	/** Active overlays keyed by section. Key is `TWeakObjectPtr` (NOT
	 *  `TObjectPtr`) so a stale section that's been GC'd can actually go
	 *  stale. A strong-ref key would keep every Sequencer-side patch
	 *  section alive forever, defeating the prune-on-tick path in
	 *  `ApplySequencerPatchOverlays` that exists precisely to clean up
	 *  overlays whose source section has been destroyed (Sequencer rebuild,
	 *  asset reimport, undo across the section creation, etc.). TMap with
	 *  TWeakObjectPtr keys cannot be UPROPERTY-reflected, so the inner
	 *  `Evaluator` / `LatestParameters` UObject references are walked
	 *  manually in `AddReferencedObjects` below. Without that override,
	 *  the inner Evaluator actor would be GC-blind. The section pointer
	 *  itself stays alive via Sequencer's own TrackInstance / SectionInterface
	 *  ownership while it's a live edit target. */
	using FSequencerPatchOverlayMap = TMap<
		TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>,
		FComposableCameraSequencerPatchOverlay,
		FDefaultSetAllocator,
		TWeakObjectPtrMapKeyFuncs<
			TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>,
			FComposableCameraSequencerPatchOverlay>>;
	FSequencerPatchOverlayMap SequencerPatchOverlays;

	/** Runtime player cache used for Sequencer-aware DeltaTime scaling. Weak
	 *  because players can disappear during Sequencer rebuild / PIE teardown. */
	TWeakObjectPtr<UMovieSceneSequencePlayer> CachedOwningSequencePlayer;

public:
	/** Walk UObject references inside the non-UPROPERTY-reflected
	 *  `SequencerPatchOverlays` map and `InternalEvaluator`. */
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

private:
	/** Run one full evaluation pass (parameter block sync -> InternalEvaluator
	 *  TickEvaluator -> patch overlays -> CineCamera projection). */
	void EvaluateOnce(float DeltaTime);
};
