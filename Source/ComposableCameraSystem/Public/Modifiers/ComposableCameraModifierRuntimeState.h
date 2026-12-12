// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraNamespaces.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Object.h"
#include "ComposableCameraModifierRuntimeState.generated.h"

struct FComposableCameraEvaluator;
class FProperty;
class UComposableCameraCameraNodeBase;
class UComposableCameraModifierBase;
class UComposableCameraModifierTransitionBase;
class UComposableCameraNodeModifierDataAsset;

enum class EComposableCameraModifierPropertyPhase : uint8
{
	Entering,
	Replacing,
	Active,
	Exiting
};

/** Pre-classified property storage & blend category cached once when a binding is created. */
UENUM()
enum class EComposableCameraModifierValueKind : uint8
{
	Float,
	Double,
	Vector2D,
	Vector3D,
	Vector4,
	Rotator,
	Transform,
	LinearColor,
	Bool,
	Object,
	InstancedObject,
	PodBytes,
	NonPodStruct,
	GenericProperty
};

/**
 * Compact per-property snapshot replacing whole-node DuplicateObject clones.
 *
 * Continuous and POD values (up to FTransform 96B) live inline in PodBytes with
 * zero heap and zero UObject allocations; UObject, non-POD USTRUCT, and generic
 * properties (containers, FString, FText, interfaces, soft refs via a transient
 * Shell UObject) use reflected ObjectValue / StructValue fields so GC and
 * FBlueprintCompileReinstancer track and destroy them safely.
 */
USTRUCT()
struct FComposableCameraModifierPropertyValue
{
	GENERATED_BODY()

	TArray<uint8, TInlineAllocator<96>> PodBytes;

	UPROPERTY(Transient)
	FInstancedStruct StructValue;

	UPROPERTY(Transient)
	TObjectPtr<UObject> ObjectValue;

	bool bValid = false;

	void Reset()
	{
		PodBytes.Reset();
		StructValue.Reset();
		ObjectValue = nullptr;
		bValid = false;
	}
};

/** Owned, display-ready values. Built only when the runtime debug panel is visible. */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraModifierPropertyDebugSnapshot
{
	FString NodeClassPath;
	FString NodeClassName;
	FString PropertyName;
	FString OwnerName;
	FString CurrentValue;
	FString TargetValue;
	EComposableCameraModifierPropertyPhase Phase =
		EComposableCameraModifierPropertyPhase::Active;
	float Progress = 1.f;
};

/** One cached property operation. Reflection and pin discovery happen only when this is built. */
USTRUCT()
struct FComposableCameraModifierPropertyState
{
	GENERATED_BODY()

	FName PropertyName;
	FProperty* Property = nullptr;
	int32 FieldOffset = INDEX_NONE;
	EComposableCameraModifierValueKind ValueKind = EComposableCameraModifierValueKind::PodBytes;

	bool bHasInputPin = false;
	UPROPERTY(Transient)
	FComposableCameraNodePinDeclaration InputPin;
	bool bContinuous = false;
	bool bSourceUsesLiveLower = false;
	bool bDiscreteSourceApplied = false;
	bool bTargetApplied = false;
	bool bPendingRemoval = false;

	EComposableCameraModifierPropertyPhase Phase =
		EComposableCameraModifierPropertyPhase::Entering;
	float ElapsedTime = 0.f;

	/** Original un-modified value captured when this property binding was first created. */
	UPROPERTY(Transient)
	FComposableCameraModifierPropertyValue BaselineValue;

	/** Live value captured on Replace / Exit transition start (invalid when bSourceUsesLiveLower). */
	UPROPERTY(Transient)
	FComposableCameraModifierPropertyValue SourceValue;

	/** Latest applied snapshot for native non-UObject Node Evaluators (used by Replace/Exit capture & Debug snapshots). */
	UPROPERTY(Transient)
	FComposableCameraModifierPropertyValue CurrentValue;

	/** Offset inside DataBlock (`ModifierOverrideOffsets`) when targeting a native FComposableCameraNodeEvaluator. */
	int32 ModifierDataSlotOffset = INDEX_NONE;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraCameraNodeBase> TargetTemplate;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraModifierTransitionBase> Transition;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraModifierBase> DesiredModifier;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraNodeModifierDataAsset> DesiredAsset;
};

/** Per-runtime-node state. Multiple nodes of the same exact class remain independent. */
USTRUCT()
struct FComposableCameraModifierNodeState
{
	GENERATED_BODY()

	int32 RuntimeNodeIndex = INDEX_NONE;

	/** Non-null ONLY when the target node runs via FLegacyUObjectCameraNodeEvaluator. */
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraCameraNodeBase> Node;

	/** Read-only authored node template (always valid for both native Node Evaluators and legacy UObject nodes). */
	UPROPERTY(Transient)
	TObjectPtr<const UComposableCameraCameraNodeBase> TemplateNode;

	FComposableCameraEvaluator* OwningEvaluator = nullptr;

	/** Cached class-chain layout hash for detecting BP/UDS recompiles before dereferencing cached FProperty* or FieldOffset. */
	uint64 CachedClassLayoutHash = 0;

	UPROPERTY(Transient)
	TArray<FComposableCameraModifierPropertyState> Properties;
};

/**
 * Camera-owned state for ModifyExistingInstance assets.
 *
 * Selection stays in the PCM Modifier Manager. This object owns only
 * per-camera baselines, transition progress, and cached property bindings.
 */
UCLASS(Transient)
class COMPOSABLECAMERASYSTEM_API UComposableCameraModifierRuntimeState : public UObject
{
	GENERATED_BODY()

public:
	void ApplyInitialEffectiveModifiers(
		FComposableCameraEvaluator& Evaluator,
		const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers);

	void ReconcileEffectiveModifiersFromAssets(
		FComposableCameraEvaluator& Evaluator,
		const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers);

	/** Legacy one-entry-per-node compatibility overload. */
	void ReconcileModifiersFromAssets(
		FComposableCameraEvaluator& Evaluator,
		const ComposableCameraModifier::T_NodeModifier& EffectiveModifiers);

	void ReconcileModifiers(
		FComposableCameraEvaluator& Evaluator,
		const ComposableCameraModifier::T_NodeModifier& EffectiveModifiers,
		UComposableCameraModifierTransitionBase* TransitionOverride);

	void BeginCameraTick(float DeltaTime);
	void ApplyForNode(UComposableCameraCameraNodeBase* Node);
	void ApplyForNodeIndex(FComposableCameraEvaluator& Evaluator, int32 RuntimeNodeIndex);
	void EndCameraTick();
	void ReapplyAfterNodeReset(FComposableCameraEvaluator& Evaluator);
	void ReapplyAfterNodeReset();

	bool HasBindings() const;
	bool HasBindingsForNodeIndex(int32 RuntimeNodeIndex) const;

	/** Read-only, on-demand view of live per-property bindings. */
	void BuildDebugSnapshot(
		TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const;

#if WITH_EDITOR
	/** Clear cached snapshots and override slots referencing ChangedStruct (or stale layouts) before in-place UserDefinedStruct edits mutate memory layout. */
	void HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct);
	/** Returns true when any active property binding references TargetStruct or has a stale class layout hash. */
	bool HasPropertyReferencingStruct(const UScriptStruct* TargetStruct) const;
#endif

private:
#if WITH_DEV_AUTOMATION_TESTS
	friend class FComposableCameraBatch7ModifierRuntimeStateRevalidationTest;
	friend class FComposableCameraBatch9ModifierGenericPropertyShellTest;
#endif
	UPROPERTY(Transient)
	TArray<FComposableCameraModifierNodeState> NodeStates;

	bool bSuppressNotifications = false;

	/** Validate cached FProperty* / FieldOffset / snapshots against RefNode->GetClass() layout hash without resizing NodeState.Properties. */
	void RevalidateNodePropertyBindings(
		FComposableCameraModifierNodeState& NodeState,
		const UComposableCameraCameraNodeBase* RefNode);

	void ReconcileModifiersInternal(
		FComposableCameraEvaluator& Evaluator,
		const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers,
		UComposableCameraModifierTransitionBase* TransitionOverride,
		bool bResolveTransitionsFromAssets,
		bool bImmediate);

	FComposableCameraModifierNodeState* FindNodeState(
		UComposableCameraCameraNodeBase* Node);
	FComposableCameraModifierNodeState* FindNodeStateByIndex(
		int32 RuntimeNodeIndex);

	void ReconcileNode(
		FComposableCameraModifierNodeState& NodeState,
		const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers,
		UComposableCameraModifierTransitionBase* TransitionOverride,
		bool bResolveTransitionsFromAssets,
		bool bImmediate);

	FComposableCameraModifierPropertyState* AddPropertyBinding(
		FComposableCameraModifierNodeState& NodeState,
		FName PropertyName,
		UComposableCameraCameraNodeBase* TargetTemplate,
		UComposableCameraModifierTransitionBase* Transition,
		bool bImmediate);

	void StartTransitionToModifier(
		FComposableCameraModifierPropertyState& PropertyState,
		bool bHasCapturedSource,
		UComposableCameraCameraNodeBase* TargetTemplate,
		UComposableCameraModifierTransitionBase* Transition,
		bool bUseLiveLowerSource,
		bool bImmediate);

	void StartExitTransition(
		FComposableCameraModifierPropertyState& PropertyState,
		UComposableCameraModifierTransitionBase* Transition,
		bool bImmediate);

	void ApplyProperty(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState);

	void ReleaseProperty(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState);

	void PruneEmptyNodeStates();
};
