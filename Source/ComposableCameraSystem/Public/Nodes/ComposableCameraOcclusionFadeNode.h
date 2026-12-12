// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraCameraNodeBase.h"
#include "Engine/EngineTypes.h"
#include "Engine/OverlapResult.h"
#include "Utils/ComposableCameraActorInputSource.h"
#include "Templates/SubclassOf.h"
#include "UObject/WeakObjectPtr.h"
#include "WorldCollision.h"
#include "ComposableCameraOcclusionFadeNode.generated.h"

class UMaterialInterface;
class UPrimitiveComponent;

/**
 * Per-primitive record of materials replaced while the primitive is in the
 * faded set. The shared slot-ownership registry retains original materials
 * and all owners' overrides through FGCObject. This node record identifies
 * its acquired slots and also pins its override materials through UPROPERTY.
 */
USTRUCT()
struct FComposableCameraOcclusionMaterialOverride
{
	GENERATED_BODY()

	/** The primitive whose material slots we swapped. Weak ref so actor
	 *  destruction (e.g. NPC pooled away) cleans itself up. We prune stale
	 *  entries each tick. */
	UPROPERTY()
	TWeakObjectPtr<UPrimitiveComponent> Component;

	/** MIDs we created from the occlusion material per element index.
	 *  Recorded so the node holds a hard GC reference to them for the
	 *  lifetime of the override. */
	UPROPERTY()
	TArray<TObjectPtr<UMaterialInterface>> OverrideMaterials;

	/** Current scalar fade alpha [0..1] driven onto OverrideMaterials when FadeParameterName is set. */
	float CurrentFadeAlpha { 1.f };

	/** True while smoothly fading back to 0 after leaving the occluded/proximate set. */
	bool bFadingOut { false };
};

/**
 * Fades objects between the camera and a target actor (or near the camera)
 * by replacing their materials with a user-supplied transparency material.
 *
 * Two independent detection paths feed the same material-swap pipeline:
 *
 *  A. **Line-of-sight occlusion** (bFadeOccluders). Async multi-sphere sweep
 *     from the camera to the target each frame; every primitive hit that
 *     passes the tag / mesh-type filters is fade-marked.
 *
 *  B. **Proximity fade** (bFadeNearbyActors). Sphere overlap at the camera
 *     position each frame; every actor of class ProximityActorClass within
 *     ProximityRadius has its fade-eligible components fade-marked.
 *
 * Both paths produce a union set of primitives to fade this frame. Delta
 * tracking against AppliedMaterialOverrides means we only call SetMaterial /
 * CreateDynamicMaterialInstance on primitives entering or leaving the set - the steady state is zero per-frame material work.
 *
 * Fade shape and timing are entirely encoded in OcclusionMaterial's shader
 * (dither, fresnel, Time-driven opacity. Your call). The node does instant
 * material swaps; any smooth cross-fade lives in the shader. This follows
 * Epic's UOcclusionMaterialCameraNode design: no material contract beyond
 * "point at the occlusion material asset".
 *
 * Lifecycle:
 *  - OnInitialize seeds state and restores any stale overrides.
 *  - OnTickNode runs both detection paths and applies the delta.
 *  - OnEvaluationStopped releases overrides when the camera stops evaluating
 *    or ends play; FComposableCameraFadeMaterialOwnership also sweeps dead
 *    owners on PostGarbageCollect so GC'd nodes never strand transparent meshes.
 *  - Shared slots retain every owner. Releasing an owner preserves the next
 *    owner's override; final release restores the original material only if
 *    no external system has replaced the installed material.
 *
 * The sweep path uses the async trace API (submit frame N, consume frame
 * N+1). Occluder decisions lag by one frame, which is visually acceptable
 * and keeps the game thread off the physics query's critical path.
 *
 * StaticMeshComponent-only is NOT enforced. Unlike Epic's node, we consider
 * any UPrimitiveComponent subclass (static mesh, skeletal mesh, instanced,
 * geometry collection) subject to bAffectStaticMeshes / bAffectSkeletalMeshes.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (ToolTip = "Fades occluding or proximate primitives by swapping their materials for a user-supplied transparency material."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraOcclusionFadeNode
	: public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraOcclusionFadeNode();
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

public:
	virtual void OnInitialize_Implementation() override;
	virtual void OnEvaluationStopped() override;
	virtual void OnTeardown() override;
	virtual void BeginDestroy() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

#if !UE_BUILD_SHIPPING
	virtual void DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

public:
	// --- Target (aligned with CollisionPushNode's pivot pattern) ----------

	/** Selects whether the fade target actor is the controller's controlled
	 *  pawn or the explicitly supplied PivotActor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	EComposableCameraActorInputSource PivotActorSource { EComposableCameraActorInputSource::ExplicitActor };

	/** Actor whose location (plus PivotZOffset, or bone socket) is the
	 *  "protected end" of the line-of-sight sweep and the hit-test anchor
	 *  for proximity fade. Typically the player pawn. Must be non-null when
	 *  bFadeOccluders is true; otherwise the sweep is skipped with a warning. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (EditCondition = "PivotActorSource == EComposableCameraActorInputSource::ExplicitActor", EditConditionHides))
	TObjectPtr<AActor> PivotActor { nullptr };

	/** World-Z offset added on top of the actor location when bUseBoneForDetection
	 *  is false (or the requested bone can't be found). Typically ~50 to raise
	 *  the target from foot to chest so the sweep line doesn't graze the floor. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (EditCondition = "bUseBoneForDetection == false"))
	float PivotZOffset { 50.f };

	/** When true, the target point is the named bone's world location on the
	 *  actor's skeletal mesh (if present and the bone resolves). Falls back to
	 *  ActorLocation + PivotZOffset on any failure. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	bool bUseBoneForDetection { false };

	/** Bone / socket name sampled on the actor's skeletal mesh when
	 *  bUseBoneForDetection is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (EditCondition = "bUseBoneForDetection == true"))
	FName BoneName;

	// --- Shared fade mechanism --------------------------------------------

	/** Transparency material swapped onto every faded primitive's material
	 *  slots. The shader inside this material owns the fade look. Dither,
	 *  fresnel, opacity. And any smooth fade-in/out animation. Must be set
	 *  or the node no-ops. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	TObjectPtr<UMaterialInterface> OcclusionMaterial { nullptr };

	/** Optional scalar parameter name on OcclusionMaterial MIDs (e.g. "FadeAlpha") driven smoothly 0 -> 1 on fade-in and 1 -> 0 before restoring original materials. Leave None for instant material swap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	FName FadeParameterName;

	/** Scalar fade-in rate (alpha units per second) when FadeParameterName is set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (ClampMin = "0.01", EditCondition = "!FadeParameterName.IsNone()"))
	float FadeInSpeed { 8.f };

	/** Scalar fade-out rate (alpha units per second) before restoring original material when FadeParameterName is set. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (ClampMin = "0.01", EditCondition = "!FadeParameterName.IsNone()"))
	float FadeOutSpeed { 6.f };

	/** Whether static mesh components are eligible for fade. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	bool bAffectStaticMeshes { true };

	/** Whether skeletal mesh components are eligible for fade. Enabled by
	 *  default. Epic's node misses this, but NPCs / characters blocking the
	 *  view are one of the most common fade cases. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	bool bAffectSkeletalMeshes { true };

	/** Extra actors to exclude from both the sweep and the proximity query.
	 *  PivotActor is ignored automatically. This list is for teammates,
	 *  companions, vehicles, or any other actor that must not fade. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	TArray<TObjectPtr<AActor>> ExtraIgnoredActors;

	// --- Scenario A: line-of-sight occlusion ------------------------------

	/** Master switch for line-of-sight occlusion detection. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Occlusion)
	bool bFadeOccluders { true };

	/** Collision channel used by the async sphere sweep from camera to target. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Occlusion, meta = (EditCondition = "bFadeOccluders == true"))
	TEnumAsByte<ECollisionChannel> OcclusionChannel { ECC_Camera };

	/** Radius of the sweep sphere in world units. Widen for short/thin
	 *  occluders that a thin line trace would miss. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Occlusion, meta = (EditCondition = "bFadeOccluders == true", ClampMin = "0.0"))
	float OcclusionSphereRadius { 10.f };

	/** Optional component-tag filter. When NAME_None (default), every primitive
	 *  the sweep hits is eligible (same behaviour as Epic's node, where
	 *  collision channel alone decides). When non-empty, only components
	 *  carrying this tag via UActorComponent::ComponentTags are considered - the usual way to say "walls on ECC_Camera stay solid, tagged foliage
	 *  fades". */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Occlusion, meta = (EditCondition = "bFadeOccluders == true"))
	FName OccluderComponentTag;

	// --- Scenario B: proximity fade ---------------------------------------

	/** Master switch for proximity-based fade. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Proximity)
	bool bFadeNearbyActors { true };

	/** Radius of the proximity overlap centred at the camera location. Actors
	 *  of class ProximityActorClass whose bounding shape intersects this
	 *  sphere are fade-marked. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Proximity, meta = (EditCondition = "bFadeNearbyActors == true", ClampMin = "0.0"))
	float ProximityRadius { 100.f };

	/** Actor class filter for proximity fade. Null = treat as APawn. Use a
	 *  narrower class (e.g. a game-specific ACharacter subclass) to exclude
	 *  vehicles / AI turrets / etc. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Proximity, meta = (EditCondition = "bFadeNearbyActors == true"))
	TSubclassOf<AActor> ProximityActorClass;

	/** When true, PivotActor is excluded from proximity fade even if it lies
	 *  within ProximityRadius. Defaults to false. The typical "fade the
	 *  player when camera vision gets too close" pattern wants PivotActor
	 *  included. Flip on for cameras where the player body must never
	 *  disappear (cinematic, over-shoulder with forced full-body view). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = Proximity, meta = (EditCondition = "bFadeNearbyActors == true"))
	bool bIgnorePivotActorInProximity { false };

private:
	// --- Per-activation state (reset in OnInitialize) ---------------------

	/** Persistent acquisitions; first entry allocates slot records/MIDs, while
	 *  unchanged membership reuses them. This remains an explicit allocation
	 *  exception for material acquisition, not per-frame material work. */
	UPROPERTY(Transient)
	TArray<FComposableCameraOcclusionMaterialOverride> AppliedMaterialOverrides;

	/** Source used by current acquisitions. Changing the live input releases
	 *  the old owners before acquiring overrides from the new source. */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInterface> AppliedOcclusionMaterial;

	/** Async trace handle for the sweep submitted last frame and consumed this
	 *  frame. Invalidated after each successful read. */
	FTraceHandle PendingSweepHandle;

	/** Monotonic owner token used to identify this standalone node instance in FComposableCameraFadeMaterialOwnership. */
	uint64 StandaloneFadeOwnerToken { 0 };

	/** Cached target point resolved this tick. Used both by the sweep submit
	 *  and by debug draw. */
	FVector LastResolvedTargetPoint { FVector::ZeroVector };

	/** Cached camera position resolved this tick. Same reason. */
	FVector LastCameraPosition { FVector::ZeroVector };

	// --- Per-tick scratch buffers (hot-path no-alloc steady state) --------
	//
	// OnTickNode previously declared `TSet<UPrimitiveComponent*>` and
	// `TArray<FOverlapResult>` locals plus a per-actor `TArray<UPrimitive
	// Component*>` and called `Reserve(N)` on each. Every Reserve hits the
	// allocator on first call, and node-enabled = hot path. Member-scoping
	// the buffers amortises the initial allocation across activations and
	// keeps capacity hot in the steady state. The per-actor PrimComps array
	// stays function-local but uses TInlineAllocator<8> so the typical
	// pawn-with-a-handful-of-mesh-components case never touches the heap.
	//
	// Lifetime contract (matches PCM::CameraActionsRemovalScratch in
	// PlayerCameraManager.h): these scratches are intentionally NOT
	// UPROPERTY and NOT TWeakObjectPtr. Raw `UPrimitiveComponent*` entries
	// are valid WITHIN a single OnTickNode call but MUST NOT span GC
	// sweeps. `Reset()` runs both at the top and at the bottom of
	// OnTickNode so no stale raw pointers ever live across frames.
	// ProximityOverlapsScratch holds FOverlapResult which uses
	// TWeakObjectPtr internally and is GC-safe by itself, but is reset
	// the same way for symmetry.
	TSet<UPrimitiveComponent*> DesiredFadedScratch;
	TArray<FOverlapResult> ProximityOverlapsScratch;

	// --- Helpers ----------------------------------------------------------

	/** Resolve the target world location from the selected actor source +
	 *  BoneName / PivotZOffset. Returns false when no actor resolves. */
	bool ResolveTargetPoint(FVector& OutTargetPoint) const;

	/** Consume the result of a sweep submitted on a previous frame (if any)
	 *  and insert its hits into OutFadableComponents after filtering. */
	void ConsumePendingSweep(UWorld* World, TSet<UPrimitiveComponent*>& OutFadableComponents);

	/** Submit a fresh async sphere sweep from camera to target. Handle stored
	 *  in PendingSweepHandle for next frame's consume. */
	void SubmitOcclusionSweep(UWorld* World, const FVector& CameraPos, const FVector& TargetPos);

	/** Run the synchronous proximity overlap at the camera position, collect
	 *  all fadable components on matching actors into OutFadableComponents.
	 *  Non-const because it writes to ProximityOverlapsScratch, the per-tick
	 *  member-scoped scratch buffer (see hot-path allocation note in Section 7.1). */
	void RunProximityQuery(UWorld* World, const FVector& CameraPos, TSet<UPrimitiveComponent*>& OutFadableComponents);

	/** Whether this primitive passes the mesh-type + component-tag filters.
	 *  OccluderContext toggles the component-tag check (proximity fade does
	 *  not use it; only the sweep path does). */
	bool PassesFadeFilters(UPrimitiveComponent* Component, bool bApplyOccluderTagFilter) const;

	/** Gather every UPrimitiveComponent on Actor that passes the mesh-type
	 *  filter into Out. The component-tag filter is deliberately skipped - it's sweep-only. */
	void CollectFadableComponentsOnActor(AActor* Actor, TSet<UPrimitiveComponent*>& Out) const;

	/** Apply the occlusion material to every slot on Component, recording
	 *  originals in AppliedMaterialOverrides. No-op if Component is already
	 *  recorded. */
	void ApplyOcclusionMaterial(UPrimitiveComponent* Component);

	/** Restore originals and remove the record at AppliedMaterialOverrides[Index].
	 *  Index must be valid; caller is responsible. The array is RemoveAtSwap'd
	 *  so Index becomes invalid after the call. Iterate backwards when
	 *  removing many. */
	void RestoreAndRemoveOverrideAt(int32 Index);

	/** Release every acquisition, preserving other owners and external writes. */
	void RestoreAllOverrides();

#if WITH_DEV_AUTOMATION_TESTS
public:
	static bool IsFadeMaterialOwnershipConstructedForTest();
	static uint64 GetFadeMaterialOwnershipGetCountForTest();
	uint64 GetStandaloneFadeOwnerTokenForTest() const { return StandaloneFadeOwnerToken; }
private:
#endif

#if !UE_BUILD_SHIPPING
	/** Frame-snapshot of the sweep endpoints and proximity sphere, written by
	 *  OnTickNode and read by DrawNodeDebug. */
	mutable FVector DebugSweepStart { FVector::ZeroVector };
	mutable FVector DebugSweepEnd   { FVector::ZeroVector };
	mutable bool    bDebugSweepSubmittedThisTick { false };
#endif
};
