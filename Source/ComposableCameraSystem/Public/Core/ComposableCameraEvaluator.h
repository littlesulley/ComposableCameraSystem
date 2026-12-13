// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "GameplayTagContainer.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

class AComposableCameraPlayerCameraManager;
class FComposableCameraDebugDrawSink;
class FReferenceCollector;
class UCanvas;
class UComposableCameraActionBase;
class UComposableCameraCameraNodeBase;
class UComposableCameraComputeNodeBase;
class UComposableCameraInstance;
class UComposableCameraModifierRuntimeState;
class UComposableCameraModifierTransitionBase;
class UComposableCameraTransitionBase;
class UComposableCameraTypeAsset;
struct FComposableCameraDebugSnapshot;
struct FComposableCameraModifierPropertyDebugSnapshot;

/**
 * Lightweight lens / aspect-ratio configuration previously stored only on UCameraComponent.
 * Allows pure Actor-less FComposableCameraEvaluator instances to run FOV, ScreenSpacePivot,
 * ScreenSpaceConstraints, and ViewTargetProxy nodes identically to ACameraActor-backed cameras.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraLensViewConfig
{
	float AspectRatio = 1.777778f;
	float PostProcessBlendWeight = 1.0f;
	bool bConstrainAspectRatio = false;
	bool bOverrideAspectRatioAxisConstraint = false;
	TEnumAsByte<EAspectRatioAxisConstraint> AspectRatioAxisConstraint = AspectRatio_MaintainYFOV;
};

/**
 * Unified non-Actor camera evaluation kernel for the entire ComposableCameraSystem plugin.
 *
 * Powers Gameplay cameras (via UComposableCameraInstance), Camera Patches, Level Sequence camera
 * instances & patch overlays, MixingCameraNode children, and PathGuidedTransition spline evaluation
 * with zero World->SpawnActor overhead and a single canonical implementation of node ticking,
 * compiled RuntimeDataBlock execution, Modifiers, Actions, and Editor debug snapshots.
 *
 * Owners holding a FComposableCameraEvaluator outside UPROPERTY reflection MUST invoke
 * AddReferencedObjects(Collector) from their UObject::AddReferencedObjects / FGCObject hook.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraEvaluator
{
public:
	FComposableCameraEvaluator() = default;
	~FComposableCameraEvaluator();

	FComposableCameraEvaluator(const FComposableCameraEvaluator&) = delete;
	FComposableCameraEvaluator& operator=(const FComposableCameraEvaluator&) = delete;

	/** Bind manager and outer UObject without triggering an immediate InitializeNodes pass. */
	void BindContext(
		AComposableCameraPlayerCameraManager* InManager,
		UObject* InContextOwner)
	{
		CameraManager = InManager;
		ContextOwner = InContextOwner;
	}

	/** Bind manager and outer UObject for node/world/owner resolution and initialize nodes. */
	void Initialize(
		AComposableCameraPlayerCameraManager* InManager,
		UObject* InContextOwner);

	/** Populate nodes and compiled RuntimeDataBlock from a UComposableCameraTypeAsset (zero SpawnActor). */
	void BuildFromTypeAsset(
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock);

	void BuildFromTypeAsset(
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock,
		TFunctionRef<void(FComposableCameraEvaluator&)> PreInitializeNodeCallback);

	/** Populate nodes by cloning templates from a legacy AComposableCameraCameraBase class CDO (zero SpawnActor). */
	void BuildFromCameraClass(TSubclassOf<AComposableCameraCameraBase> CameraClass);

	/** Initialize all CameraNodes and ComputeNodes and collect PreTick/PostTick opt-in lists. */
	void InitializeNodes();

	/** Execute one-shot BeginPlay compute chain. */
	void BeginPlayEvaluator();

	/** Seed supported nodes on a newly activated TypeAsset from another camera's last evaluation. */
	void TransferNodeStatesFrom(const FComposableCameraEvaluator& Source);

	/** Evaluate one frame (idempotent within the same GFrameCounter unless InvalidateTickCache() is called). */
	[[nodiscard]] FComposableCameraPose TickEvaluator(float DeltaTime);

	/** Seed CameraPose with InputPose (preserving COW post-process payload) and evaluate one frame. */
	[[nodiscard]] FComposableCameraPose TickWithInputPose(float DeltaTime, const FComposableCameraPose& InputPose);

	/**
	 * Fast in-place cold-start reset for Sequencer seeks and discontinuous jumps.
	 * Restores node template properties, reseeds RuntimeDataBlock from pre-baked SeedStorage
	 * via Memcpy, resets pose history to InitialTransform, and re-runs InitializeNodes() with
	 * ZERO World->SpawnActor and ZERO DuplicateObject allocations.
	 */
	void ResetState(
		const FTransform& InitialTransform,
		const FComposableCameraParameterBlock* OptionalParameters = nullptr);

	void ResetState(
		const FTransform& InitialTransform,
		const FComposableCameraParameterBlock* OptionalParameters,
		TFunctionRef<void(FComposableCameraEvaluator&)> PreInitializeNodeCallback);

	/** Overwrite current and previous pose Position + Rotation from Transform. */
	void ForcePoses(const FTransform& Transform);

	/** Allow a manual evaluator outside the EvaluationTree DAG to re-evaluate within the same GFrameCounter. */
	void InvalidateTickCache() { LastTickedFrameCounter = MAX_uint64; }

	/** Release reversible world side-effects on nodes (e.g. OcclusionFade material swaps). */
	void StopEvaluation();

	/** Permanently tear down node-owned helper objects/components outside GC. */
	void TeardownNodes();

	/** Refresh pre-allocated Insights trace scope name from CameraTags. */
	void RefreshCameraTags();

	// --- Modifiers -------------------------------------------------------

	void ApplyEffectiveModifiers(
		const ComposableCameraModifier::T_EffectiveModifier& Modifiers,
		bool bApplyNodeTemplateModifiers = true,
		bool bApplyLegacyBlueprintModifiers = true);

	void ReconcileInPlaceEffectiveModifiersFromAssets(
		const ComposableCameraModifier::T_EffectiveModifier& Modifiers);

	void ReconcileInPlaceModifiersFromAssets(
		const ComposableCameraModifier::T_NodeModifier& Modifiers);

	void ReconcileInPlaceModifiers(
		const ComposableCameraModifier::T_NodeModifier& Modifiers,
		UComposableCameraModifierTransitionBase* TransitionOverride);

	void BuildModifierDebugSnapshot(
		TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const;

	// --- Actions ---------------------------------------------------------

	void RegisterCameraAction(UComposableCameraActionBase* Action);
	void UnregisterCameraAction(UComposableCameraActionBase* Action);
	void RegisterNodeAction(UComposableCameraActionBase* Action);
	void UnregisterNodeAction(UComposableCameraActionBase* Action);
	void ClearActionBindings();

	// --- Queries ---------------------------------------------------------

	bool IsEvaluationActive() const { return bEvaluationActive; }
	bool IsTransient() const { return bIsTransient; }
	bool IsFinished() const { return bIsTransient && RemainingLifeTime <= 0.f; }
	float GetLifeTime() const { return bIsTransient ? LifeTime : -1.f; }
	float GetRemainingLifeTime() const { return bIsTransient ? RemainingLifeTime : -1.f; }
	uint64 GetResetGeneration() const { return ResetGeneration; }

	UObject* GetContextOwner() const { return ContextOwner.Get(); }
	UComposableCameraInstance* GetOwningCameraInstance() const;
	AComposableCameraPlayerCameraManager* GetOwningPlayerCameraManager() const { return CameraManager.Get(); }
	UWorld* GetWorld() const;

	UComposableCameraCameraNodeBase* GetNodeByClass(TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const;
	bool HasCameraNodeOfClass(TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const;

	int32 GetNumCameraNodeSlots() const;
	FComposableCameraNodeEvaluator* GetCameraNodeEvaluator(int32 NodeIndex) const;
	const UComposableCameraCameraNodeBase* GetCameraNodeTemplate(int32 NodeIndex) const;
	UComposableCameraCameraNodeBase* GetMutableCameraNodeUObject(int32 NodeIndex) const;
	FComposableCameraNodeEvaluator* EnsureCameraNodeEvaluatorForSlot(int32 NodeIndex);

	int32 GetNumComputeNodeSlots() const;
	FComposableCameraNodeEvaluator* GetComputeNodeEvaluator(int32 ComputeIndex) const;
	const UComposableCameraComputeNodeBase* GetComputeNodeTemplate(int32 ComputeIndex) const;

	bool IsCameraNodeMuted(int32 NodeIndex) const;
	bool IsComputeNodeMuted(int32 ComputeIndex) const;
	void SetCameraNodeMuted(int32 NodeIndex, bool bMuted);

	template <typename EvaluatorType>
	EvaluatorType* FindCameraNodeEvaluatorOfClass(TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const
	{
		const int32 NumSlots = GetNumCameraNodeSlots();
		for (int32 i = 0; i < NumSlots; ++i)
		{
			FComposableCameraNodeEvaluator* Eval = GetCameraNodeEvaluator(i);
			if (Eval && Eval->GetNodeClass() == NodeClass)
			{
				if constexpr (!std::is_same_v<EvaluatorType, FComposableCameraNodeEvaluator>)
				{
					if (Eval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::IsLegacyUObjectWrapper))
					{
						continue;
					}
				}
				return static_cast<EvaluatorType*>(Eval);
			}
		}
		return nullptr;
	}

#if WITH_EDITOR
	bool SetNodeLiveEditProperty(int32 NodeIndex, FProperty* Property, UComposableCameraCameraNodeBase* Values);
	void RemoveNodeLiveEditProperty(int32 NodeIndex, FName PropertyName);
	void RefreshNodeLiveEditState(int32 NodeIndex, FName PropertyName);
	bool NodeHasLiveEditOverrides(int32 NodeIndex) const;
	/** Reset struct slots, parameter struct values, affected compiled layout, and nested evaluators before an in-place UserDefinedStruct layout edit. Returns true iff this evaluator or any child evaluator referenced/reset ChangedStruct (or ChangedStruct == nullptr). */
	bool HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct);
	/** Re-acquire CompiledLayout and rebind pins after an in-place UserDefinedStruct edit completes (only for evaluators invalidated during PreChange). */
	void HandleUserDefinedStructPostChange(const UScriptStruct* ChangedStruct);
#endif

	void AddReferencedObjects(FReferenceCollector& Collector);

#if !UE_BUILD_SHIPPING
	void DrawDebug(UWorld* World, bool bDrawFrustum) const;
	void DrawDebug(FComposableCameraDebugDrawSink& Draw, bool bDrawFrustum) const;
	void DrawDebug2D(UCanvas* Canvas, APlayerController* PC) const;
#endif

#if WITH_EDITOR
	FComposableCameraDebugSnapshot SnapshotDebugState() const;
#endif

public:
	FGameplayTagContainer CameraTags;
	FString CameraTagsTraceName{ TEXT("(none)") };

	FComposableCameraLensViewConfig LensViewConfig;

	/** Contiguous 32B-aligned Arena owning all active FComposableCameraNodeEvaluator instances. */
	FComposableCameraNodeEvaluatorStorage NodeEvaluatorStorage;
	TArray<FComposableCameraNodeEvaluator*> CameraNodeEvaluators;
	TArray<FComposableCameraNodeEvaluator*> ComputeNodeEvaluators;
	TArray<FComposableCameraNodeEvaluator*> PreTickNodeEvaluators;
	TArray<FComposableCameraNodeEvaluator*> PostTickNodeEvaluators;
	TArray<FComposableCameraNodeEvaluator*> GCReferencedNodeEvaluators;

	/**
	 * Legacy / Blueprint UObject node slots.
	 * Entries are nullptr for all native C++ FComposableCameraNodeEvaluator nodes (zero DuplicateObject),
	 * and non-null ONLY for FLegacyUObjectCameraNodeEvaluator slots (Blueprint camera nodes, unmigrated
	 * external subclasses, or ad-hoc unit-test nodes added before Initialize()).
	 */
	TArray<TObjectPtr<UComposableCameraCameraNodeBase>> CameraNodes;
	TArray<TObjectPtr<UComposableCameraComputeNodeBase>> ComputeNodes;
	TArray<int32> ComputeNodeTemplateIndices;
	TBitArray<TInlineAllocator<2>> MutedCameraNodes;
	TBitArray<TInlineAllocator<2>> MutedComputeNodes;

	/** Retained for legacy external signature compatibility; populated only for legacy UObject pre/post-tick nodes. */
	TArray<TObjectPtr<UComposableCameraCameraNodeBase>> PreTickNodes;
	TArray<TObjectPtr<UComposableCameraCameraNodeBase>> PostTickNodes;

	TArray<TWeakObjectPtr<UComposableCameraActionBase>> PreCameraTickActions;
	TArray<TWeakObjectPtr<UComposableCameraActionBase>> PostCameraTickActions;
	TArray<TWeakObjectPtr<UComposableCameraActionBase>> PreNodeTickActions;
	TArray<TWeakObjectPtr<UComposableCameraActionBase>> PostNodeTickActions;

	TUniquePtr<FComposableCameraRuntimeDataBlock> OwnedRuntimeDataBlock;
	TSharedPtr<const FComposableCameraCompiledLayout> CompiledLayout;

	TObjectPtr<UComposableCameraTypeAsset> SourceTypeAsset = nullptr;
	TObjectPtr<UClass> SourceCameraClass = nullptr;
	FComposableCameraParameterBlock SourceParameterBlock;
	TObjectPtr<UComposableCameraModifierRuntimeState> ModifierRuntimeState = nullptr;
	ComposableCameraModifier::T_EffectiveModifier AppliedEffectiveModifiers;
	/** GC-tracked transient clones of instanced subobject overrides produced by whole-node custom modifiers. */
	TMap<FComposableCameraPinKey, TObjectPtr<UObject>> OwnedModifierSubobjectOverrides;
	TObjectPtr<UComposableCameraTransitionBase> EnterTransition = nullptr;

	FComposableCameraPose CameraPose;
	FComposableCameraPose LastFrameCameraPose;
	uint8 ValidPoseHistoryCount = 0;
	bool bDefaultPreserveCameraPose = true;

	bool bIsTransient = false;
	float LifeTime = -1.f;
	float RemainingLifeTime = -1.f;

	/** External amplitude multiplier applied by Patch Scale (> 1.0 boost) or Spatial Shake attenuation. */
	float ExternalAmplitudeScale = 1.f;

	/** Optional external play-space override (e.g. AddWorldCameraPatch orienting shakes toward epicenter). */
	bool bHasExternalPlaySpaceOverride = false;
	FRotator ExternalPlaySpaceRotation = FRotator::ZeroRotator;

	uint64 LastTickedFrameCounter = MAX_uint64;
	uint64 ResetGeneration = 1;
	bool bLastTickFramingFailed = false;
	bool bEvaluationActive = false;
#if WITH_EDITOR
	TSet<TWeakObjectPtr<const UScriptStruct>> PendingStructChanges;
	bool bPendingWildcardStructRefresh = false;
	/** Derived mirror of (bPendingWildcardStructRefresh || !PendingStructChanges.IsEmpty()) kept in sync for callers/tests. */
	bool bNeedsCompiledLayoutRefreshAfterStructChange = false;
#endif

private:
#if !UE_BUILD_SHIPPING
	void ClearNodeDebugFlags();
#endif
#if WITH_EDITOR
	void ReplayLiveEditOverridesToDataBlock();
	void ClearPendingStructChanges();
	void SyncPendingStructRefreshFlag();
#endif
	void ReplayAppliedEffectiveModifiersToDataBlock(bool bNativeEvaluatorsOnly = false);
	void ApplyOneShotModifiersToSlot(
		int32 NodeIndex,
		const ComposableCameraModifier::T_PropertyModifier& PropertyModifiers,
		bool bApplyNodeTemplateModifiers,
		bool bApplyLegacyBlueprintModifiers);
	void RebuildEvaluatorLists();
	FComposableCameraPose TickEvaluatorInternal(float DeltaTime, bool bPreserveInputPostProcess);
	UObject* ResolveSubobjectOuter() const;

	TWeakObjectPtr<UObject> ContextOwner;
	TObjectPtr<AComposableCameraPlayerCameraManager> CameraManager = nullptr;
};
