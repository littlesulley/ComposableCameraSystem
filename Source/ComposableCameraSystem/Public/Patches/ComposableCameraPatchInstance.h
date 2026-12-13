// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "ComposableCameraPatchInstance.generated.h"

class UComposableCameraInstance;
class FReferenceCollector;
class UComposableCameraPatchTypeAsset;
class UComposableCameraPatchConditionBase;
struct FComposableCameraEvaluator;

/** Per-listener state of one emission. Scale and the envelope stay independent of distance. */
struct FComposableCameraWorldPatchState
{
	FVector Epicenter = FVector::ZeroVector;
	float InnerRadius = 0.f;
	float OuterRadius = 0.f;
	float Falloff = 1.f;
	bool bOrientTowardsEpicenter = false;
	float Attenuation = 1.f;
};

/**
 * Runtime per-Patch state, owned by UComposableCameraPatchManager.
 *
 * Holds the source asset reference, non-Actor evaluator, layer / push
 * sequence ordering, schedule fields, and envelope state.
 */
UCLASS()
class COMPOSABLECAMERASYSTEM_API UComposableCameraPatchInstance : public UObject
{
	GENERATED_BODY()

public:
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	/** Source patch asset.
	 *
	 *  STRONG ref by design (not weak). The schedule's Condition channel - one of the two ways a Patch normally exits. Calls
	 *  `Asset->CanRemain(...)` every Apply tick to decide whether to flip
	 *  to Exiting. A weak ref that nullifies (asset only loaded
	 *  transiently. Soft path, DataTable row, BP local that fell out of
	 *  scope) silently disables the Condition check in
	 *  CheckPatchScheduleExpiration and, for a Patch whose ONLY exit
	 *  channel is Condition, leaves the instance live in `ActivePatches`
	 *  forever (and the spawned Evaluator actor with it). Strong ref
	 *  keeps the asset reachable for the instance's lifetime, which the
	 *  instance was always going to need anyway -`Apply` reads
	 *  `Asset->Layer / Duration / Envelope...` on every tick, so a "weak
	 *  ref + survive cleanly when null" model would have to either
	 *  early-expire or no-op every Apply call, both of which are user-
	 *  visible regressions worse than the strong-ref cost. */
	UPROPERTY()
	TObjectPtr<UComposableCameraPatchTypeAsset> SourcePatchAsset;

	/** Cached `Asset->GetName()` populated at AddPatch time. Reused by the
	 *  per-Apply `TRACE_CPUPROFILER_EVENT_SCOPE_STR` so the dynamic Insights
	 *  label doesn't allocate an FString per patch per frame. The asset
	 *  identity is immutable for the lifetime of the instance, so we
	 *  compute it once when the instance is constructed. */
	FString PatchAssetTraceName;

	/** Non-Actor Patch evaluator built from the patch asset (zero SpawnActor).
	 *  GC references inside Evaluator are walked via UComposableCameraPatchInstance::AddReferencedObjects. */
	TSharedPtr<FComposableCameraEvaluator> Evaluator;

	/** Effective composition order. Resolved from the asset default and the per-AddPatch
	 *  override (Params.bOverrideLayerIndex true ->use Params.LayerIndex). */
	UPROPERTY()
	int32 LayerIndex = 0;

	/** Monotonic insertion sequence. Tiebreaker for equal LayerIndex. Older first. */
	UPROPERTY()
	int32 PushSequence = 0;

	// --- Schedule ----------------------------------------------------------

	/** Bitmask of EComposableCameraPatchExpirationType channels that may fire. */
	UPROPERTY()
	uint8 ExpirationType = 0;

	UPROPERTY()
	float Duration = 0.f;

	UPROPERTY()
	bool bExpireOnCameraChange = false;

	// --- Envelope ----------------------------------------------------------

	UPROPERTY()
	float EnterDuration = 0.f;

	UPROPERTY()
	float ExitDuration = 0.f;

	UPROPERTY()
	EComposableCameraPatchEase EaseType = EComposableCameraPatchEase::EaseInOut;

	UPROPERTY()
	EComposableCameraPatchPhase Phase = EComposableCameraPatchPhase::Entering;

	/** Time spent in the current Phase. Reset to 0 on every phase transition. */
	UPROPERTY()
	float ElapsedInPhase = 0.f;

	/** Cumulative time spent in the Active phase (used by the Duration channel). */
	UPROPERTY()
	float ElapsedTimeActive = 0.f;

	UPROPERTY()
	float CurrentAlpha = 0.f;

	/** Base intensity before world attenuation. Values above one can boost procedural amplitude. */
	UPROPERTY()
	float Scale = 1.f;

	/** Set only for an accepted world patch. No additional allocations in Apply. */
	TOptional<FComposableCameraWorldPatchState> WorldPatch;

	/** True when managed by RequestPatchThisFrame: automatically transitions to Exiting on the first Apply pass without a fresh poll. */
	UPROPERTY()
	bool bFramePolled = false;

	/** Set to true on each RequestPatchThisFrame call and consumed during non-duplicate Apply passes. */
	bool bPolledSinceLastApply = false;

	/** The CurrentAlpha at the moment Phase flipped to Exiting. The exit ramp
	 *  scales the eased curve by this value so a Patch retired mid-Entering
	 *  fades out from wherever it had reached, instead of popping to 1 first.
	 *  Stays at 1 by default for the common case (Active ->Exiting transition). */
	UPROPERTY()
	float ExitStartAlpha = 1.f;

	// --- Camera Change Tracking --------------------------------------------

	/** RunningCamera observed on the owning Director at AddPatch time. When
	 *  bExpireOnCameraChange is true, the schedule check compares this against
	 *  the Director's current RunningCamera each frame and flips the Patch to
	 *  Exiting if they differ (per-patch tracking. A Patch born during camera
	 *  A never treats its own birth as a "change"). */
	UPROPERTY()
	TWeakObjectPtr<UComposableCameraInstance> RunningCameraAtAdd;

	/** Per-instance duplicated condition subobject when SourcePatchAsset->RemainCondition is authored. */
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraPatchConditionBase> ConditionInstance;
};
