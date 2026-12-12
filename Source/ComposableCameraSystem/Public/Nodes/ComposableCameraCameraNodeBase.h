// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "UObject/Object.h"
#include "UObject/UnrealType.h"
#include "Templates/Function.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "ComposableCameraCameraNodeBase.generated.h"

class AComposableCameraPlayerCameraManager;
class FComposableCameraDebugDrawSink;
struct FComposableCameraPose;
struct FComposableCameraRuntimeDataBlock;

/**
 * Cached description of a single pin ->UPROPERTY binding on a camera node class.
 *
 * Produced per concrete class layout by UComposableCameraCameraNodeBase::GetOrBuildPinBindings()
 * and reused by every instance of that class to resolve declared input pins without
 * per-frame reflection. Bindings are indexed by raw byte offset into the node UObject,
 * with backing FProperty metadata for object, enum and struct validation.
 *
 * Only top-level pins matched to a top-level UPROPERTY on the node are recorded here.
 * Subobject property pins (compound "Subobject.Field" names) are still handled by
 * ApplySubobjectPinValues and are NOT included.
 */
struct FComposableCameraNodePinBinding
{
	/** Pin name as declared in GetPinDeclarations and matched against a UPROPERTY FName. */
	FName PinName;

	/** Pin type for typed dispatch at resolve time. */
	EComposableCameraPinType PinType = EComposableCameraPinType::Float;

	/** For PinType == Struct: the specific USTRUCT type. Ignored otherwise. */
	UScriptStruct* StructType = nullptr;

	/** Backing FProperty captured when the binding table is built. Enum dispatch
	 *  uses it to narrow-cast canonical int64 values; object and struct dispatch
	 *  use it for reflected type validation. */
	const FProperty* BackingProperty = nullptr;

	/** Byte offset of the backing UPROPERTY into the node UObject (via FProperty::GetOffset_ForInternal). */
	int32 FieldOffset = 0;
};

/**
 * Class-level binding table for a camera node UClass.
 *
 * Built lazily per concrete class layout and cached module-locally. Editor
 * recompilation invalidates the cached layout before its fields are consumed.
 * The node's TickNode prologue uses this to re-resolve every input pin into its
 * matching UPROPERTY field each frame, so subclass code can just read members
 * directly instead of calling GetInputPinValue<T>(FName).
 */
struct FComposableCameraNodePinBindingTable
{
	/** All input pins that have a matched top-level UPROPERTY on the node. */
	TArray<FComposableCameraNodePinBinding> InputBindings;
};

/** Cached pin/property identity for an active Modifier override. */
struct FComposableCameraModifierPinOverrideBinding
{
	FName PinName;
	const FProperty* Property = nullptr;
	int32 FieldOffset = INDEX_NONE;
	FName PropertyName = NAME_None;
};

/**
 * How a node class behaves when evaluated in a Level-Sequence context, where
 * the camera is driven by a UComposableCameraLevelSequenceComponent and no
 * UComposableCameraPlayerCameraManager is present.
 *
 * Queried by the LS Details-panel customization (to warn the designer) and by
 * the LS component's tick path (to decide whether to evaluate the node at all).
 *
 * Default is Compatible; override in node classes that cannot run without a
 * PCM, or on compute-chain nodes that are never evaluated in LS by design.
 */
UENUM()
enum class EComposableCameraNodeLevelSequenceCompatibility : uint8
{
	/** Node evaluates correctly without a PCM. Safe in Level Sequence. */
	Compatible,

	/** Node requires a live PCM (viewport, player controller, HUD, spawn new cameras
	 *  mid-init, etc.). In LS the node is a no-op and the Details panel warns. */
	RequiresPCM,

	/** Node lives on the BeginPlay compute chain and is never per-frame-evaluated
	 *  in LS (LS skips the compute chain). Warning is informational. */
	ComputeOnly,
};

/**
 * Declares how a node behaves when placed in a Camera Patch graph (per
 * PatchSystemProposal Section 11). A Patch evaluator receives an upstream pose each
 * frame and expects its nodes to read-modify-write that pose. Nodes that
 * synthesize pose from scratch or delegate to external sources produce
 * surprising results in a Patch context.
 *
 * Queried by the Patch asset's editor-time validation (to warn the designer
 * via Build messages) and by future runtime tooling (no current runtime gate,
 * so Incompatible nodes do run. They just produce wrong output). The
 * classification is authoring-side guidance, not a runtime safety net.
 *
 * Default is Compatible; override in nodes that have surprising semantics.
 */
UENUM()
enum class EComposableCameraNodePatchCompatibility : uint8
{
	/** Reads upstream pose, mutates it. Safe in a Patch graph. */
	Compatible,

	/** Initializes pose from scratch or delegates to external sources. Ignores
	 *  InPose. Meaningless in a Patch context; editor emits an error build message. */
	Incompatible,

	/** Works but with surprising semantics (e.g. overrides a single pose field
	 *  in a way that may discard useful upstream data). Editor emits a warning
	 *  build message so the author can confirm intent. */
	CompatibleWithCaveat,
};

/**
 * Base node for all camera nodes.
 */
UCLASS(Abstract, DefaultToInstanced, EditInlineNew, BlueprintType, Blueprintable, CollapseCategories, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraCameraNodeBase
	: public UObject
{
	GENERATED_BODY()
	friend class FLegacyUObjectCameraNodeEvaluator;

public:
	// --- Editor Metadata -------------------------------------------------

	/** Palette category in the camera-editor "Add Node" context menu.
	 *  The schema reads this off the CDO and nests it under the existing
	 *  "Camera Nodes" / "Compute Nodes" root via UE's "|"-separated category
	 *  path, so a value of "Rotation" surfaces as Camera Nodes->Rotation.
	 *  C++ nodes set this in their constructor; Blueprint nodes (subclasses
	 *  of UComposableCameraBlueprintCameraNode) set it in Class Defaults.
	 *  Default "Misc" is intentional. Unset nodes still appear, but they
	 *  cluster in one bucket so the author notices and assigns a real
	 *  category. Stored as FName for POD comparison and pool reuse; mapped
	 *  to FText at palette-build time via FText::FromName. */
	UPROPERTY(EditDefaultsOnly, Category = "Node Metadata", meta = (NoPinExposure))
	FName PaletteCategory = TEXT("Misc");

	/** When true, this node is bypassed (muted) during evaluation; upstream pose passes through unchanged. */
	UPROPERTY()
	bool bIsMuted = false;

	virtual void PostInitProperties() override;
	virtual UWorld* GetWorld() const override;
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	// --- Node-Level Evaluator Construction -------------------------------

	/** True when this node instance is a Blueprint subclass overriding lifecycle hooks and therefore requires FLegacyUObjectCameraNodeEvaluator. */
	bool UsesBlueprintNodeEvaluator() const
	{
		return bHasBlueprintInitOverride || bHasBlueprintFirstTickOverride || bHasBlueprintTickOverride || !GetClass()->HasAnyClassFlags(CLASS_Native);
	}

	/** Overridden to true on native C++ node classes migrated to FComposableCameraNodeEvaluator. */
	virtual bool HasNativeNodeEvaluator() const { return false; }

	/** Byte size and alignment required to construct this node's FComposableCameraNodeEvaluator in Arena storage. */
	virtual FComposableCameraNodeEvaluatorSizeInfo GetNodeEvaluatorSizeInfo() const;

	/** Construct this node's runtime evaluator inside Builder.Storage (zero UObject duplication for native C++ nodes). */
	virtual FComposableCameraNodeEvaluator* BuildNodeEvaluator(FComposableCameraNodeEvaluatorBuilder& Builder) const;

	void Initialize(UComposableCameraInstance* InOwningCamera, AComposableCameraPlayerCameraManager* InPlayerCameraManager);
	void InitializeForEvaluator(
		FComposableCameraEvaluator* InOwningEvaluator,
		UComposableCameraInstance* InOwningCamera,
		AComposableCameraPlayerCameraManager* InPlayerCameraManager);
	void TickNode(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);

	/** Capability flags gating per-camera OnPreTick / OnPostTick multicast binding.
	 *  Override to return true on C++ nodes that implement OnPreTick / OnPostTick. */
	virtual bool WantsPreTick() const { return false; }
	virtual bool WantsPostTick() const { return false; }

	/** Release reversible world effects when this camera stops evaluating or
	 *  ends play. Must be idempotent; resuming evaluation reuses node state. */
	virtual void OnEvaluationStopped();

	/** Permanent teardown hook invoked when the owning camera actor ends play or
	 *  is destroyed outside garbage collection. Destroy node-owned helper actors here,
	 *  NEVER inside UObject::BeginDestroy(). */
	virtual void OnTeardown();

#if WITH_EDITOR
	/** Editor hook invoked before a UserDefinedStruct mutates layout in-place. Returns true if this node or any nested evaluator was affected. */
	virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct);
	/** Editor hook invoked after a UserDefinedStruct finishes recompiling. */
	virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct);
#endif
	
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Node",
		meta = (DeprecatedFunction, DeprecationMessage = "Use GetOwningCameraTags instead."))
	FGameplayTag GetOwningCameraTag() const;

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Node")
	FGameplayTagContainer GetOwningCameraTags() const;

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Node")
	UComposableCameraInstance* GetOwningCamera() const { return OwningCamera.Get(); }

	/** Unified pose, framing, owner, and lens-config accessors backed by FComposableCameraEvaluator. */
	FComposableCameraPose GetEvaluatedCameraPose() const;
	void SetEvaluatedCameraPosePosition(const FVector& NewPosition);
	bool SetEvaluatedInitialRotation(const FRotator& TargetRotation);
	void SetLastTickFramingFailed(bool bFailed);
	const UObject* GetEvaluationContextOwner() const;
	FComposableCameraLensViewConfig GetLensViewConfig() const;
	void SetLensViewConfig(const FComposableCameraLensViewConfig& InConfig);

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Node")
	AComposableCameraPlayerCameraManager* GetOwningPlayerCameraManager() const { return OwningPlayerCameraManager.Get(); }

	/**
	 * Declare how this node behaves when evaluated without a PCM (Level Sequence path).
	 * Default: Compatible. Override on nodes that need the viewport / player controller
	 * / HUD, or that spawn new cameras through the PCM. See the enum comment.
	 *
	 * BlueprintNativeEvent so BP-authored camera nodes (subclasses of
	 * UComposableCameraBlueprintCameraNode) can declare their compatibility
	 * alongside native nodes. C++ overrides go on the _Implementation below;
	 * Blueprint subclasses override via a "Get Level Sequence Compatibility"
	 * BlueprintImplementableEvent node in their graph. External callers use
	 * the plain method name. The generated dispatcher routes to the BP
	 * override if present, else the _Implementation.
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintPure, Category = "ComposableCameraSystem|Node")
	EComposableCameraNodeLevelSequenceCompatibility GetLevelSequenceCompatibility() const;
	virtual EComposableCameraNodeLevelSequenceCompatibility GetLevelSequenceCompatibility_Implementation() const
	{
		return EComposableCameraNodeLevelSequenceCompatibility::Compatible;
	}

	/**
	 * Declare how this node behaves when placed in a Camera Patch graph
	 * (PatchSystemProposal Section 11). Default: Compatible. Override on nodes that
	 * synthesize pose from scratch (Incompatible) or have surprising semantics
	 * when reading from an upstream pose (CompatibleWithCaveat).
	 *
	 * BlueprintNativeEvent to mirror GetLevelSequenceCompatibility's idiom -
	 * BP-authored camera nodes (subclasses of UComposableCameraBlueprintCameraNode)
	 * can declare their own compatibility alongside native nodes. C++ overrides
	 * go on the _Implementation below; BP subclasses override via a "Get Patch
	 * Compatibility" BlueprintImplementableEvent in their graph.
	 */
	UFUNCTION(BlueprintNativeEvent, BlueprintPure, Category = "ComposableCameraSystem|Node")
	EComposableCameraNodePatchCompatibility GetPatchCompatibility() const;
	virtual EComposableCameraNodePatchCompatibility GetPatchCompatibility_Implementation() const
	{
		return EComposableCameraNodePatchCompatibility::Compatible;
	}

	// --- Pin System ------------------------------------------------------

	/**
	 * Declare this node's input and output data pins.
	 * Override in subclasses to define pins. The editor reads these to generate
	 * visual pins, and the runtime uses them to allocate the RuntimeDataBlock.
	 *
	 * Default implementation returns empty (no pins).
	 */
	UFUNCTION(BlueprintNativeEvent, Category = "ComposableCameraSystem|Node|Pins")
	void GetPinDeclarations(TArray<FComposableCameraNodePinDeclaration>& OutPins) const;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const {}

	/** Set the runtime data block for this node. Called during camera instantiation from type assets. */
	void SetRuntimeDataBlock(FComposableCameraRuntimeDataBlock* InDataBlock, int32 InNodeIndex)
	{
		RuntimeDataBlock = InDataBlock;
		RuntimeNodeIndex = InNodeIndex;
		ClearCompiledPinSlices();
		CachedActiveSubobjectPinBindings.Reset();
#if WITH_EDITORONLY_DATA
		CachedSubobjectBindingsOwnerLayoutHash = 0;
#endif
	}

	FComposableCameraRuntimeDataBlock* GetRuntimeDataBlock() const { return RuntimeDataBlock; }
	int32 GetRuntimeNodeIndex() const { return RuntimeNodeIndex; }
	FComposableCameraEvaluator* GetOwningEvaluator() const { return OwningEvaluator; }

	void ClearCompiledPinSlices()
	{
		CompiledPinCopyOps = {};
		CompiledOutputPins = {};
		CompiledPinLayoutOwner.Reset();
		bHasCompiledPinSlices = false;
#if WITH_EDITORONLY_DATA
		CompiledClassChainLayoutHash = 0;
#endif
	}

	bool HasCompiledPinSlices() const
	{
		return bHasCompiledPinSlices && CompiledPinLayoutOwner.IsValid();
	}

	/** Bind evaluator/camera/PCM/DataBlock context onto a transient scratch node without running OnInitialize(). */
	void BindContextForModifierScratch(
		FComposableCameraEvaluator* InOwningEvaluator,
		UComposableCameraInstance* InOwningCamera,
		AComposableCameraPlayerCameraManager* InPlayerCameraManager,
		FComposableCameraRuntimeDataBlock* InDataBlock,
		int32 InNodeIndex)
	{
		OwningEvaluator = InOwningEvaluator;
		OwningCamera = InOwningCamera;
		OwningPlayerCameraManager = InPlayerCameraManager;
		SetRuntimeDataBlock(InDataBlock, InNodeIndex);
	}

	/** A retained Blueprint node can outlive the evaluator and its runtime data block. */
	void ClearEvaluatorContext()
	{
		OwningEvaluator = nullptr;
		OwningCamera = nullptr;
		OwningPlayerCameraManager = nullptr;
		SetRuntimeDataBlock(nullptr, INDEX_NONE);
	}

	void ClearContextForModifierScratch() { ClearEvaluatorContext(); }

	/** Layout hash across a UStruct/UClass inheritance chain (pointer + FieldPathSerialNumber in editor builds). */
	static uint64 ComputeStructChainLayoutHash(const UStruct* Struct);
	static uint64 ComputeClassChainLayoutHash(const UClass* Class);

	/** Re-resolve cached raw FProperty* entries in InPlaceModifierPinOverrides after a class layout change. */
	void RevalidateInPlaceModifierOverrides();

	// --- Pin Gathering (preferred entry point) --------------------------

	/**
	 * Gather ALL pin declarations: calls GetPinDeclarations() (the virtual chain),
	 * then auto-appends pins for every Instanced subobject UPROPERTY on this node.
	 *
	 * All external callers (editor, type-asset builder, runtime data-block allocator)
	 * should call this instead of GetPinDeclarations() directly, so that subobject
	 * pins are included without per-node boilerplate.
	 */
	void GatherAllPinDeclarations(TArray<FComposableCameraNodePinDeclaration>& OutPins) const;

	// --- Top-level Pin Auto-Resolution -----------------------------------

	/**
	 * Re-resolve every declared top-level input pin into its matching UPROPERTY
	 * field on this node. Called automatically by TickNode() before OnTickNode()
	 * when ShouldAutoResolveInputPins() returns true.
	 *
	 * The binding between a pin and a UPROPERTY is by exact FName match against
	 * the name declared in GetPinDeclarations(). Each matched UPROPERTY must map
	 * cleanly to an EComposableCameraPinType (via TryMapPropertyToPinType). If
	 * a pin has no backing UPROPERTY or the types don't align, the pin is skipped
	 * here and subclass code must use GetInputPinValue<T>() for it.
	 *
	 * Subobject property pins ("Subobject.Field" compound names) are NOT touched
	 * by this method. They are handled once at Initialize() via AutoApplySubobjectPinValues().
	 *
	 * Performance: the per-class binding table is built once on first use and
	 * cached module-locally. Per-frame cost is a tight switch-dispatch loop with
	 * no reflection, one raw memory write per matched pin.
	 */
	void ResolveAllInputPins();

#if WITH_EDITOR
	/** Copy a configuration field with fresh owned subobjects. Event-time only. */
	static void CopyLiveEditProperty(FProperty* Property, UObject* Source, UObject* Destination);
	/** PIE trial layer. Event-time setup only; values remain separate from all authored/driven layers. */
	void SetLiveEditProperty(FProperty* Property, UComposableCameraCameraNodeBase* Values);
	void RemoveLiveEditProperty(FName PropertyName);
	bool HasLiveEditProperty(FName PropertyName) const;
	void RefreshLiveEditState(FName PropertyName);
	/** Re-resolve LiveEditProperties / LiveEditPinProperties / LiveEditSubobjectPinPaths after class/struct layout changes. */
	void RevalidateLiveEditPropertyCaches();
#endif

	/**
	 * Run a one-shot Custom Modifier after initialization and retain only the
	 * non-wired pin-backed properties it actually changes. Wired inputs may
	 * still be waiting for BeginPlay compute output and stay live.
	 * Called at camera activation, never from the evaluation hot path.
	 */
	void ApplyCustomModifierWithPinOwnership(TFunctionRef<void()> ApplyModifier);

	/**
	 * Marks one top-level property as a PCM modifier override. Matching input
	 * pins no longer write this field during initialization or tick, so the
	 * modifier remains higher priority than authored wires and parameters.
	 * Called only while a camera is constructed / reactivated.
	 */
	void RegisterModifierOverrideFieldOffset(int32 FieldOffset);

	/** Returns true when a PCM modifier already owns this field for this camera instance. */
	bool HasModifierOverrideFieldOffset(int32 FieldOffset) const;

	/** Clear one-shot and in-place modifier ownership records when resetting node properties back to template defaults. */
	void ClearModifierOverrideFieldOffsets()
	{
		ModifierOverrideFieldOffsets.Reset();
		InPlaceModifierPinOverrides.Reset();
#if WITH_EDITORONLY_DATA
		InPlaceModifierLayoutHash = 0;
#endif
	}

	/**
	 * Register a modifier override with both property and pin identity.
	 * In-place values and changed one-shot Custom fields use the same lookup so
	 * explicit GetInputPinValue calls honor their ownership.
	 */
	void RegisterInPlaceModifierOverride(const FProperty* Property, FName PinName);

	/** Release an in-place override so the live lower pin layer is visible again. */
	void UnregisterInPlaceModifierOverride(int32 FieldOffset);

	/**
	 * Event-time lookup used while a Modifier binding plan is built. Returns
	 * the exact top-level input pin whose name matches Property.
	 */
	bool FindInputPinForModifierProperty(
		const FProperty* Property,
		FComposableCameraNodePinDeclaration& OutPin) const;

	/**
	 * Copy the lower RuntimeDataBlock value into Property on Destination.
	 * Modifier state uses this for discrete values and live exit targets.
	 */
	bool TryCopyUnderlyingInputPinToProperty(
		const FComposableCameraNodePinDeclaration& Pin,
		const FProperty* Property,
		UObject* Destination) const;

	/**
	 * Non-pin properties are rejected by default. A node can opt a specific
	 * live-read or reconfigurable property into in-place Modifier ownership.
	 * Called only when building a binding plan, never per frame.
	 */
	virtual bool SupportsInPlaceModifierProperty(FName PropertyName) const
	{
		return false;
	}

	/** Notify a node after an in-place value write. Default: live-read property, no cache work. */
	void NotifyModifierPropertyChanged(FName PropertyName)
	{
		OnModifierPropertyChanged(PropertyName);
	}

protected:
	/**
	 * Opt-out hook for the auto-resolve-before-tick behavior. Override and return
	 * false on nodes that manage their own pin reads (e.g. nodes whose UPROPERTYs
	 * must survive across frames or are written by external actors mid-tick).
	 *
	 * Default: true. Any node with a pin + matching UPROPERTY gets the member
	 * refreshed before every OnTickNode call.
	 */
	virtual bool ShouldAutoResolveInputPins() const { return true; }

	/** Override when a supported Modifier property owns derived runtime caches. */
	virtual void OnModifierPropertyChanged(FName PropertyName) {}

#if WITH_EDITOR
	/** Default refresh rebuilds cached configuration without wiping scalar animation timers unless subobjects or full state changed. */
	virtual void OnLiveEditRefresh(FName PropertyName);
#endif

private:
	/** Set to true after the first TickNode call. Cleared by Initialize() so
	 *  re-activation re-triggers OnFirstTickNode on the new first frame. */
	bool bHasHadFirstTick = false;

	/** True after OnInitialize() ran for the legacy UObject tick path. Ensures
	 *  native nodes falling back to the legacy path (due to legacy UObject overrides)
	 *  always run OnInitialize() before their first OnTickNode(). */
	bool bHasInitializedLegacyUObject = false;

	/** Cached once at construction/init so native C++ nodes call _Implementation
	 *  directly via vtable instead of UHT's per-frame FindFunctionChecked + ProcessEvent. */
	bool bHasBlueprintInitOverride = false;
	bool bHasBlueprintFirstTickOverride = false;
	bool bHasBlueprintTickOverride = false;
	void CacheBlueprintDispatchFlags();

	/** Lazy standalone evaluator allocated ONLY when unit-test / legacy C++ code calls TickNode() directly on a standalone UObject outside FComposableCameraEvaluator. Null on all TypeAsset templates. */
	TUniquePtr<FComposableCameraNodeEvaluatorStorage> StandaloneEvaluatorStorage;
	FComposableCameraNodeEvaluator* StandaloneNodeEvaluator = nullptr;

protected:
	FComposableCameraNodeEvaluator* EnsureStandaloneNodeEvaluator();

private:

	/**
	 * Field offsets protected from per-frame pin auto-resolution by the active
	 * PCM modifier. Inline storage covers normal modifier sizes without a heap
	 * allocation; populated only during camera construction.
	 */
	TArray<int32, TInlineAllocator<4>> ModifierOverrideFieldOffsets;

	/** Explicit pin reader cache shared by in-place and one-shot Custom modifiers. */
	TArray<FComposableCameraModifierPinOverrideBinding, TInlineAllocator<4>>
		InPlaceModifierPinOverrides;
#if WITH_EDITORONLY_DATA
	uint64 InPlaceModifierLayoutHash = 0;
#endif

#if WITH_EDITORONLY_DATA
	UPROPERTY(Transient, DuplicateTransient)
	TObjectPtr<UComposableCameraCameraNodeBase> LiveEditValues;
#endif
#if WITH_EDITOR
	struct FLiveEditPropertyPathStep
	{
		const FProperty* Property = nullptr;
		bool bIsInstancedObject = false;
	};
	TArray<FComposableCameraModifierPinOverrideBinding> LiveEditProperties;
	TArray<FComposableCameraModifierPinOverrideBinding> LiveEditPinProperties;
	TMap<FName, TArray<FLiveEditPropertyPathStep>> LiveEditSubobjectPinPaths;
	TArray<TWeakObjectPtr<const UStruct>, TInlineAllocator<4>> LiveEditTrackedStructs;
	uint64 LiveEditLayoutHash = 0;
	bool bLiveEditValuesApplied = false;
	uint64 ComputeLiveEditLayoutHash() const;
	void RebuildLiveEditSubobjectPinCaches();
	void SwapLiveEditValues();
#endif

#if CPUPROFILERTRACE_ENABLED
	/** Cached class name for the one-shot spec ID registration on first tick. */
	FString CachedNodeClassName;
	/** Per-instance Insights spec ID. Starts at 0; lazily registered by
	 *  FEventScope::BeginEventCommon on the first tick, then reused with
	 *  zero string work on every subsequent tick. */
	uint32 CachedProfilerSpecId = 0;
#endif

	/** Auto-iterate all Instanced UPROPERTY fields and declare their child pins. */
	void AutoDeclareBlueprintPropertyPins(TArray<FComposableCameraNodePinDeclaration>& OutPins) const;
	void AutoDeclareSubobjectPins(TArray<FComposableCameraNodePinDeclaration>& OutPins) const;
	void DeclareSubobjectPins(
		FName SubobjectPropertyName,
		const UObject* Subobject,
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const;

	/** Auto-iterate all Instanced UPROPERTY fields and apply resolved pin values. */
	void AutoApplySubobjectPinValues();
	void ApplySubobjectPinValues(
		FName SubobjectPropertyName,
		UObject* Subobject);
	void ApplySubobjectPinValuesAndCache(
		FName SubobjectPropertyName,
		FName TopLevelPropertyName,
		int32 TopLevelPropertyOffset,
		UObject* Subobject);
	void ResolveCachedSubobjectPins();

	struct FCachedSubobjectPinBinding
	{
		TWeakObjectPtr<UObject> Subobject;
		FProperty* Property = nullptr;
		int32 TopLevelPropertyOffset = INDEX_NONE;
		FName TopLevelPropertyName = NAME_None;
		FName PinName = NAME_None;
		EComposableCameraPinType PinType = EComposableCameraPinType::Float;
		UScriptStruct* StructType = nullptr;
#if WITH_EDITORONLY_DATA
		uint64 SubobjectLayoutHash = 0;
#endif
	};
	TArray<FCachedSubobjectPinBinding> CachedActiveSubobjectPinBindings;
#if WITH_EDITORONLY_DATA
	uint64 CachedSubobjectBindingsOwnerLayoutHash = 0;
	bool bIsRebuildingSubobjectPinBindings = false;
#endif

public:
	/**
	 * Get or lazily build the pin binding table for this node's concrete UClass.
	 * Editor lookups validate every class's field-layout serial in the inheritance
	 * chain. The returned owner keeps a table alive across cache replacement; it
	 * does not keep reflected fields alive across Blueprint compilation. Consumers
	 * must finish before recompiling. UObject evaluation/compilation remains game-thread-only.
	 */
	TSharedRef<const FComposableCameraNodePinBindingTable> GetOrBuildPinBindings() const;

	void SetCompiledPinSlices(
		TConstArrayView<struct FComposableCameraCompiledPinCopyOp> InPinCopyOps,
		TConstArrayView<struct FComposableCameraCompiledOutputPinSlot> InOutputPins,
		TSharedPtr<const struct FComposableCameraCompiledLayout> InCompiledLayoutOwner = nullptr,
		uint64 InCompiledClassChainLayoutHash = 0);

#if WITH_EDITOR
	bool HasAnyLiveEditOverrides() const { return !LiveEditProperties.IsEmpty() || !LiveEditPinProperties.IsEmpty(); }
#endif

private:
	/** Strong lifetime anchor for CompiledPinCopyOps / CompiledOutputPins views so they can never dangle if OwningEvaluator drops CompiledLayout. */
	TSharedPtr<const struct FComposableCameraCompiledLayout> CompiledPinLayoutOwner;
	TConstArrayView<struct FComposableCameraCompiledPinCopyOp> CompiledPinCopyOps;
	TConstArrayView<struct FComposableCameraCompiledOutputPinSlot> CompiledOutputPins;
	bool bHasCompiledPinSlices = false;
#if WITH_EDITORONLY_DATA
	uint64 CompiledClassChainLayoutHash = 0;
	bool MatchesCompiledClassLayout() const;
#endif
	mutable TSharedPtr<const FComposableCameraNodePinBindingTable> CachedNativePinBindings;

#if WITH_DEV_AUTOMATION_TESTS
	friend class FCCSReviewPinRecompileTest;
	friend class FComposableCameraBatch7InPlaceModifierRevalidateTest;
	friend class FComposableCameraBatch7CompiledPinSlicesSafetyTest;
#endif

public:

	// --- Pin Value Accessors (C++ template) ------------------------------

	/** Read PIE trial -> Modifier -> wired -> exposed -> default. */
	template<typename T>
	T GetInputPinValue(FName PinName) const;

	/** Read only the lower pin layer, ignoring active in-place Modifier ownership. */
	template<typename T>
	bool TryResolveUnderlyingInputPin(FName PinName, T& OutValue) const
	{
		return RuntimeDataBlock
			&& RuntimeDataBlock->TryResolveInputPin<T>(RuntimeNodeIndex, PinName, OutValue);
	}

	/** Write an output pin's value to the RuntimeDataBlock. */
	template<typename T>
	void SetOutputPinValue(FName PinName, const T& Value);

	/** Read a camera-level internal variable. */
	template<typename T>
	T GetInternalVariable(FName VariableName) const;

	/** Write a camera-level internal variable. */
	template<typename T>
	void SetInternalVariable(FName VariableName, const T& Value);

	// --- Pin Value Accessors (Blueprint-callable, type-specific) ---------

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	bool GetInputPinValueBool(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	int32 GetInputPinValueInt32(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	float GetInputPinValueFloat(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	double GetInputPinValueDouble(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	FVector GetInputPinValueVector(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	FRotator GetInputPinValueRotator(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	FTransform GetInputPinValueTransform(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	AActor* GetInputPinValueActor(FName PinName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	FName GetInputPinValueName(FName PinName) const;

	/** Read an enum input pin's resolved value into a wildcard enum out parameter.
	 *  The runtime data block stores enum slots as a normalized int64 (see
	 *  GetPinTypeSize / WriteEnumInt64ToProperty). The Blueprint-facing property
	 *  bound to OutValue may be FEnumProperty (underlying numeric width may be
	 *  uint8/int32/int64) or FByteProperty (always uint8). We narrow-cast the
	 *  int64 into the caller's property at execution time to keep the BP thunk
	 *  symmetric with SetParameterBlockValue in ComposableCameraBlueprintLibrary. */
	UFUNCTION(BlueprintCallable, CustomThunk, Category = "ComposableCameraSystem|Node|Pins", meta = (CustomStructureParam = "OutValue"))
	void GetInputPinValueEnum(FName PinName, int32& OutValue) const;
	DECLARE_FUNCTION(execGetInputPinValueEnum)
	{
		P_GET_PROPERTY(FNameProperty, PinName);

		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;
		Stack.StepCompiledIn<FProperty>(nullptr);

		const FProperty* OutValueProperty = Stack.MostRecentProperty;
		void* OutValuePtr = Stack.MostRecentPropertyAddress;

		P_FINISH;

		if (OutValueProperty == nullptr || OutValuePtr == nullptr)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AbortExecution,
				NSLOCTEXT("ComposableCameraSystem", "InvalidGetInputPinValueEnum", "Failed to resolve OutValue for GetInputPinValueEnum")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}

		P_NATIVE_BEGIN
		const int64 Value = P_THIS->GetInputPinValue<int64>(PinName);
		P_THIS->WriteEnumInt64ToBPProperty(OutValueProperty, OutValuePtr, Value);
		P_NATIVE_END
	}

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueBool(FName PinName, bool Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueInt32(FName PinName, int32 Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueFloat(FName PinName, float Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueDouble(FName PinName, double Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueVector(FName PinName, FVector Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueRotator(FName PinName, FRotator Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueTransform(FName PinName, FTransform Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueActor(FName PinName, AActor* Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Pins")
	void SetOutputPinValueName(FName PinName, FName Value);

	/** Write a wildcard enum value to an output pin. Mirrors GetInputPinValueEnum -
	 *  reads the enum from the caller's property (FEnumProperty or FByteProperty)
	 *  via the numeric-property API, normalizes to int64, and stores it in the
	 *  data block slot. Callers on the consumer side read it back through the
	 *  same int64 channel (see ResolveAllInputPins). */
	UFUNCTION(BlueprintCallable, CustomThunk, Category = "ComposableCameraSystem|Node|Pins", meta = (CustomStructureParam = "Value", AutoCreateRefTerm = "Value"))
	void SetOutputPinValueEnum(FName PinName, const int32& Value);
	DECLARE_FUNCTION(execSetOutputPinValueEnum)
	{
		P_GET_PROPERTY(FNameProperty, PinName);

		int64 Normalized = 0;
		const EBPEnumThunkStepResult StepResult = P_THIS->StepBPEnumThunkInput(Stack, Normalized);

		P_FINISH;

		if (StepResult == EBPEnumThunkStepResult::InvalidNonEnumLiteral)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AccessViolation,
				NSLOCTEXT("ComposableCameraSystem", "InvalidLiteralSetOutputPinValueEnum", "SetOutputPinValueEnum received a non-enum literal value")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}
		if (StepResult == EBPEnumThunkStepResult::MissingProperty)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AbortExecution,
				NSLOCTEXT("ComposableCameraSystem", "InvalidSetOutputPinValueEnum", "Failed to resolve Value for SetOutputPinValueEnum")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}
		if (StepResult != EBPEnumThunkStepResult::ResolvedValue)
		{
			return;
		}

		P_NATIVE_BEGIN
		P_THIS->SetOutputPinValue<int64>(PinName, Normalized);
		P_NATIVE_END
	}

	// Internal variable Blueprint accessors
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	float GetInternalVariableFloat(FName VariableName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	FVector GetInternalVariableVector(FName VariableName) const;

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	FName GetInternalVariableName(FName VariableName) const;

	/** Read an enum internal variable into a wildcard enum out parameter. Storage
	 *  is a normalized int64; the thunk narrow-casts into the caller's property
	 *  width. See GetInputPinValueEnum for the same pattern on the pin surface. */
	UFUNCTION(BlueprintCallable, CustomThunk, Category = "ComposableCameraSystem|Node|Variables", meta = (CustomStructureParam = "OutValue"))
	void GetInternalVariableEnum(FName VariableName, int32& OutValue) const;
	DECLARE_FUNCTION(execGetInternalVariableEnum)
	{
		P_GET_PROPERTY(FNameProperty, VariableName);

		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;
		Stack.StepCompiledIn<FProperty>(nullptr);

		const FProperty* OutValueProperty = Stack.MostRecentProperty;
		void* OutValuePtr = Stack.MostRecentPropertyAddress;

		P_FINISH;

		if (OutValueProperty == nullptr || OutValuePtr == nullptr)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AbortExecution,
				NSLOCTEXT("ComposableCameraSystem", "InvalidGetInternalVariableEnum", "Failed to resolve OutValue for GetInternalVariableEnum")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}

		P_NATIVE_BEGIN
		const int64 Value = P_THIS->GetInternalVariable<int64>(VariableName);
		P_THIS->WriteEnumInt64ToBPProperty(OutValueProperty, OutValuePtr, Value);
		P_NATIVE_END
	}

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	void SetInternalVariableFloat(FName VariableName, float Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	void SetInternalVariableVector(FName VariableName, FVector Value);

	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node|Variables")
	void SetInternalVariableName(FName VariableName, FName Value);

	/** Write a wildcard enum value to an internal variable. Normalizes to int64
	 *  via the caller's FEnumProperty/FByteProperty and stores in the data block
	 *  slot. The same representation every other enum consumer reads. */
	UFUNCTION(BlueprintCallable, CustomThunk, Category = "ComposableCameraSystem|Node|Variables", meta = (CustomStructureParam = "Value", AutoCreateRefTerm = "Value"))
	void SetInternalVariableEnum(FName VariableName, const int32& Value);
	DECLARE_FUNCTION(execSetInternalVariableEnum)
	{
		P_GET_PROPERTY(FNameProperty, VariableName);

		int64 Normalized = 0;
		const EBPEnumThunkStepResult StepResult = P_THIS->StepBPEnumThunkInput(Stack, Normalized);

		P_FINISH;

		if (StepResult == EBPEnumThunkStepResult::InvalidNonEnumLiteral)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AccessViolation,
				NSLOCTEXT("ComposableCameraSystem", "InvalidLiteralSetInternalVariableEnum", "SetInternalVariableEnum received a non-enum literal value")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}
		if (StepResult == EBPEnumThunkStepResult::MissingProperty)
		{
			FBlueprintExceptionInfo ExceptionInfo(
				EBlueprintExceptionType::AbortExecution,
				NSLOCTEXT("ComposableCameraSystem", "InvalidSetInternalVariableEnum", "Failed to resolve Value for SetInternalVariableEnum")
			);
			FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
			return;
		}
		if (StepResult != EBPEnumThunkStepResult::ResolvedValue)
		{
			return;
		}

		P_NATIVE_BEGIN
		P_THIS->SetInternalVariable<int64>(VariableName, Normalized);
		P_NATIVE_END
	}

private:
	enum class EBPEnumThunkStepResult : uint8
	{
		ResolvedValue,
		InvalidNonEnumLiteral,
		MissingProperty,
		InvalidPropertyType
	};

	/** Step the wildcard `Value` argument off `Stack` safely without ever passing `nullptr`
	 *  to literal-constant Kismet VM opcodes (which write unconditionally to RESULT_PARAM). */
	EBPEnumThunkStepResult StepBPEnumThunkInput(FFrame& Stack, int64& OutValue) const;

	/** Shared helper used by all enum CustomThunks to normalize a Blueprint-side
	 *  enum property (FEnumProperty or FByteProperty) into the data block's
	 *  canonical int64 representation. Returns false if the property is not an
	 *  enum-backed numeric type. */
	bool ReadBPEnumPropertyAsInt64(const FProperty* ValueProperty, const void* ValuePtr, int64& OutValue) const;

	/** Inverse of ReadBPEnumPropertyAsInt64: narrow-cast a normalized int64 into
	 *  the caller's enum property (FEnumProperty underlying numeric width, or
	 *  FByteProperty uint8). No-op on unknown kinds. Non-const because
	 *  DECLARE_FUNCTION inline thunks need a matching this-pointer. The write
	 *  itself is into the caller's memory, not the node. */
	void WriteEnumInt64ToBPProperty(const FProperty* OutValueProperty, void* OutValuePtr, int64 Value) const;

public:
	virtual void OnPreTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);
	virtual void OnPostTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);
	
protected:
	/**
	 * Per-activation one-shot initialization. Called exactly once per camera
	 * activation, after OwningCamera / OwningPlayerCameraManager / RuntimeDataBlock
	 * have all been wired. This is the hook for caching refs, instantiating
	 * internal objects, reading exposed parameters, and seeding any per-activation
	 * state the node needs before the first Tick.
	 *
	 * Nodes that need the outgoing camera's pose (what BeginPlayNode used to
	 * receive as CurrentCameraPose) should read it via
	 * OwningPlayerCameraManager->GetCurrentCameraPose(). This is the same value
	 * AActor::BeginPlay was passing in when it called BeginPlayCamera.
	 *
	 * BlueprintNativeEvent: Blueprint subclasses can override "InitializeNode"
	 * to replace the C++ implementation. C++ subclasses override
	 * OnInitialize_Implementation and should call Super when chaining.
	 *
	 * NOTE: Input pin values are NOT yet resolved when this is called. Do not
	 * read pin-backed UPROPERTYs here to seed per-frame state. Use
	 * OnFirstTickNode instead, which runs after the first ResolveAllInputPins().
	 */
	UFUNCTION(BlueprintNativeEvent, DisplayName = "InitializeNode", Category = "ComposableCameraSystem|Node")
	void OnInitialize();
	virtual void OnInitialize_Implementation() {}

	/**
	 * Called exactly once on the first TickNode after activation, immediately
	 * after ResolveAllInputPins() and immediately before OnTickNode().
	 *
	 * This is the correct place to seed per-frame state that depends on live
	 * input pin values (e.g. initializing a "last position" tracker to the
	 * actual runtime position rather than the UPROPERTY default). By the time
	 * this fires, all pin-backed UPROPERTYs on this node already hold their
	 * resolved runtime values.
	 *
	 * The flag is reset in Initialize(), so re-activating the camera triggers
	 * this hook again on the new first frame.
	 *
	 * Default implementation is empty. C++ subclasses override
	 * OnFirstTickNode_Implementation. Blueprint subclasses override
	 * "FirstTickNode".
	 */
	UFUNCTION(BlueprintNativeEvent, DisplayName = "FirstTickNode", Category = "ComposableCameraSystem|Node")
	void OnFirstTickNode();
	virtual void OnFirstTickNode_Implementation() {}

	/**
	 * Main node logic implemented here. This node can read/write pin values and/or CameraPose.
	 * @param DeltaTime Delta time for this frame.
	 * @param CurrentCameraPose Current camera pose.
	 * @param OutCameraPose Output camera pose for this node.
	 */
	UFUNCTION(BlueprintNativeEvent, DisplayName = "TickNode", Category = "ComposableCameraSystem|Node")
	void OnTickNode(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) {}

protected:
	UPROPERTY(BlueprintReadOnly, Transient, Category = "ComposableCameraSystem|Node")
	TObjectPtr<UComposableCameraInstance> OwningCamera { nullptr };

	/** Non-Actor evaluator owning this node when running outside AComposableCameraCameraBase. */
	FComposableCameraEvaluator* OwningEvaluator = nullptr;

	UPROPERTY(BlueprintReadOnly, Transient, Category = "ComposableCameraSystem|Node")
	TObjectPtr<AComposableCameraPlayerCameraManager> OwningPlayerCameraManager { nullptr };

	/** Runtime data block for the pin system. Set when running from a camera type asset. */
	FComposableCameraRuntimeDataBlock* RuntimeDataBlock = nullptr;

	/** This node's index in the camera type asset's NodeTemplates array. */
	int32 RuntimeNodeIndex = INDEX_NONE;

#if !UE_BUILD_SHIPPING
public:
	/** Snapshot of the camera pose captured immediately before and after this
	 *  node's TickNode completed. Written by TickNode's debug wrapper; read by
	 *  the runtime debug panel / dump commands and the editor's debug ticker.
	 *  Zero-cost in shipping builds (compiled out). */
	FComposableCameraPose DebugPoseBeforeTick;
	FComposableCameraPose DebugPoseAfterTick;

	/** Set to true each frame this node is ticked, cleared at the start of
	 *  TickCamera so debug surfaces can distinguish active vs. skipped nodes. */
	bool bDebugWasTickedThisFrame = false;

	/**
	 * Called each frame when the `CCS.Debug.Viewport` CVar is enabled, for
	 * every node on the currently running camera. Override to draw world-space
	 * debug gizmos via `FComposableCameraDebugDrawSink`
	 * that visualise this node's runtime state. E.g. a pivot sphere for
	 * PivotOffsetNode, a look-at line for LookAtNode, the collision trace for
	 * CollisionPushNode, a sampled spline path for SplineNode.
	 *
	 * Access the owning camera via `OwningCamera` and current-frame pin values
	 * via the usual `GetInputPinValue<T>()` / member-read path. This hook
	 * fires AFTER TickNode, so pin-backed UPROPERTYs still hold the resolved
	 * values from the most recent evaluation.
	 *
	 * `bViewerIsOutsideCamera` mirrors the ticker's frustum-draw flag: true
	 * when the viewer is observing the camera from outside (F8 eject, SIE, or
	 * `CCS.Debug.Viewport.AlwaysShow`), false when the player is looking
	 * through the camera. Most gizmos (pivot spheres at distant characters,
	 * lines to look-at targets, spline polylines far in the world) can ignore
	 * this and draw unconditionally. Gizmos that sit AT the camera's own
	 * position (e.g. `CollisionPushNode`'s self-collision sphere) should gate
	 * on this bool so they don't hermetically seal the player inside the
	 * wireframe during live gameplay.
	 *
	 * Default implementation does nothing. Compiled out in shipping builds.
	 */
	virtual void DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const {}

	/**
	 * 2D counterpart to DrawNodeDebug. Fires from a separate UDebugDrawService
	 * hook on the "Game" channel. Which means it runs during PIE-possessed
	 * play (and standalone), NOT during F8 eject (editor viewport doesn't
	 * route through the game channel). That lines up with what 2D overlays
	 * are good for: screen-space debug that the player-eye perspective
	 * answers and an external view cannot (safe-zone rectangles, projected
	 * pivot markers, HUD-space gizmos).
	 *
	 * Canvas provides the 2D surface; PC is the local player controller
	 * whose view is being rendered (for ProjectWorldToScreen and aspect
	 * ratio queries). Either may be null in edge cases. Always check.
	 *
	 * Default implementation does nothing. Compiled out in shipping builds.
	 */
	virtual void DrawNodeDebug2D(class UCanvas* Canvas, class APlayerController* PC) const {}
#endif
};

// --- Template Implementations ------------------------------------------

template<typename T>
T UComposableCameraCameraNodeBase::GetInputPinValue(FName PinName) const
{
#if WITH_EDITOR
	if ((!LiveEditProperties.IsEmpty() || !LiveEditPinProperties.IsEmpty())
		&& ComputeLiveEditLayoutHash() != LiveEditLayoutHash)
	{
		const_cast<UComposableCameraCameraNodeBase*>(this)->RevalidateLiveEditPropertyCaches();
	}
#endif
#if WITH_EDITORONLY_DATA
	if (!InPlaceModifierPinOverrides.IsEmpty()
		&& ComputeClassChainLayoutHash(GetClass()) != InPlaceModifierLayoutHash)
	{
		const_cast<UComposableCameraCameraNodeBase*>(this)->RevalidateInPlaceModifierOverrides();
	}
#endif

	// A trial supersedes Modifier / wire / parameter layers without changing their storage.
	const int32 LayerCount =
#if WITH_EDITOR
		2;
#else
		1;
#endif
	for (int32 Layer = 0; Layer < LayerCount; ++Layer)
	{
		const UObject* ValueObject = this;
		TConstArrayView<FComposableCameraModifierPinOverrideBinding> Overrides = InPlaceModifierPinOverrides;
#if WITH_EDITOR
		if (Layer == 0)
		{
			Overrides = LiveEditPinProperties;
			ValueObject = bLiveEditValuesApplied ? this : LiveEditValues.Get();
		}
#endif
		for (const FComposableCameraModifierPinOverrideBinding& Override : Overrides)
		{
			if (Override.PinName != PinName || !Override.Property || !ValueObject)
			{
				continue;
			}

			const void* LeafContainer = ValueObject;
#if WITH_EDITOR
			if (Layer == 0)
			{
				if (const TArray<FLiveEditPropertyPathStep>* PathSteps = LiveEditSubobjectPinPaths.Find(PinName))
				{
					for (const FLiveEditPropertyPathStep& Step : *PathSteps)
					{
						if (!Step.Property || !LeafContainer)
						{
							LeafContainer = nullptr;
							break;
						}
						if (Step.bIsInstancedObject)
						{
							const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Step.Property);
							const UObject* SubObj = ObjProp
								? ObjProp->GetObjectPropertyValue_InContainer(LeafContainer)
								: nullptr;
							if (!SubObj)
							{
								LeafContainer = nullptr;
								break;
							}
							LeafContainer = SubObj;
						}
						else if (const FStructProperty* StructProp = CastField<FStructProperty>(Step.Property))
						{
							LeafContainer = StructProp->ContainerPtrToValuePtr<void>(LeafContainer);
						}
						else
						{
							LeafContainer = nullptr;
							break;
						}
					}
				}
			}
#endif
			if (!LeafContainer) continue;
			const void* ValuePtr = Override.Property->ContainerPtrToValuePtr<void>(LeafContainer);
			if constexpr (std::is_same_v<T, bool>)
			{
				if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Override.Property))
				{
					return BoolProperty->GetPropertyValue(ValuePtr);
				}
			}
			else if constexpr (std::is_same_v<T, int32> || std::is_same_v<T, int64>)
			{
				const FNumericProperty* NumericProperty = nullptr;
				if (const FEnumProperty* EnumProperty = CastField<FEnumProperty>(Override.Property))
				{
					NumericProperty = EnumProperty->GetUnderlyingProperty();
				}
				else
				{
					NumericProperty = CastField<FNumericProperty>(Override.Property);
				}
				// FFloatProperty/FDoubleProperty are FNumericProperty too; GetSignedIntPropertyValue
				// on them hits check(TIsIntegral<TCppType>::Value). Only integer storage is read here.
				if (NumericProperty && NumericProperty->IsInteger())
				{
					const int64 Value =
						NumericProperty->GetSignedIntPropertyValue(ValuePtr);
					return static_cast<T>(Value);
				}
			}
			else if constexpr (std::is_same_v<T, float>)
			{
				if (const FFloatProperty* FloatProperty = CastField<FFloatProperty>(Override.Property))
				{
					return FloatProperty->GetPropertyValue(ValuePtr);
				}
			}
			else if constexpr (std::is_same_v<T, double>)
			{
				if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Override.Property))
				{
					return DoubleProperty->GetPropertyValue(ValuePtr);
				}
			}
			else if constexpr (std::is_same_v<T, FName>)
			{
				if (const FNameProperty* NameProperty = CastField<FNameProperty>(Override.Property))
				{
					return NameProperty->GetPropertyValue(ValuePtr);
				}
			}
			else if constexpr (std::is_pointer_v<T>
				&& std::is_base_of_v<UObject, std::remove_pointer_t<T>>)
			{
				if (const FObjectPropertyBase* ObjectProperty =
					CastField<FObjectPropertyBase>(Override.Property))
				{
					return Cast<std::remove_pointer_t<T>>(
						ObjectProperty->GetObjectPropertyValue(ValuePtr));
				}
			}
			else if constexpr (std::is_same_v<T, FVector2D>
				|| std::is_same_v<T, FVector>
				|| std::is_same_v<T, FVector4>
				|| std::is_same_v<T, FRotator>
				|| std::is_same_v<T, FTransform>)
			{
				if (const FStructProperty* StructProperty =
					CastField<FStructProperty>(Override.Property);
					StructProperty
					&& StructProperty->Struct == TBaseStructure<T>::Get())
				{
					T Result {};
					StructProperty->Struct->CopyScriptStruct(&Result, ValuePtr);
					return Result;
				}
			}
			else if constexpr (TModels_V<CStaticStructProvider, T>)
			{
				if (const FStructProperty* StructProperty =
					CastField<FStructProperty>(Override.Property);
					StructProperty && StructProperty->Struct == T::StaticStruct())
				{
					T Result;
					StructProperty->Struct->CopyScriptStruct(&Result, ValuePtr);
					return Result;
				}
			}
		}
	}

	if (RuntimeDataBlock)
	{
		T Result{};
		if (RuntimeDataBlock->TryResolveInputPin<T>(RuntimeNodeIndex, PinName, Result))
		{
			return Result;
		}
	}
	return T{};
}

template<typename T>
void UComposableCameraCameraNodeBase::SetOutputPinValue(FName PinName, const T& Value)
{
	if (!RuntimeDataBlock)
	{
		return;
	}
	if (bHasCompiledPinSlices
		&& CompiledPinLayoutOwner.IsValid()
		&& (!OwningEvaluator || OwningEvaluator->CompiledLayout.Get() == CompiledPinLayoutOwner.Get())
#if WITH_EDITORONLY_DATA
		&& MatchesCompiledClassLayout()
#endif
		&& !CompiledOutputPins.IsEmpty())
	{
		constexpr EComposableCameraPinType ExpectedType = UE::ComposableCameras::Private::ExpectedPinTypeFor<T>();
		if constexpr (ExpectedType != EComposableCameraPinType::Actor
			&& ExpectedType != EComposableCameraPinType::Object
			&& ExpectedType != EComposableCameraPinType::Struct)
		{
			for (const FComposableCameraCompiledOutputPinSlot& Slot : CompiledOutputPins)
			{
				if (Slot.PinName == PinName)
				{
					if (Slot.PinType == ExpectedType
						&& Slot.ByteSize == static_cast<int32>(sizeof(T))
						&& Slot.Offset >= 0
						&& RuntimeDataBlock->Storage.Num() - Slot.Offset >= static_cast<int32>(sizeof(T)))
					{
						FMemory::Memcpy(RuntimeDataBlock->Storage.GetData() + Slot.Offset, &Value, sizeof(T));
					}
					return;
				}
			}
		}
	}
	RuntimeDataBlock->WriteOutputPin<T>(RuntimeNodeIndex, PinName, Value);
}

template<typename T>
T UComposableCameraCameraNodeBase::GetInternalVariable(FName VariableName) const
{
	if (RuntimeDataBlock && RuntimeDataBlock->HasInternalVariable(VariableName))
	{
		return RuntimeDataBlock->ReadInternalVariable<T>(VariableName);
	}
	return T{};
}

template<typename T>
void UComposableCameraCameraNodeBase::SetInternalVariable(FName VariableName, const T& Value)
{
	if (RuntimeDataBlock)
	{
		RuntimeDataBlock->WriteInternalVariable<T>(VariableName, Value);
	}
}

/**
 * Place inside a native UComposableCameraCameraNodeBase / UComposableCameraComputeNodeBase
 * subclass declaration (public section) and pair with COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR
 * in its .cpp file so the concrete F*NodeEvaluator class can remain private to the translation unit.
 */
#define COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR() \
	virtual bool HasNativeNodeEvaluator() const override; \
	virtual FComposableCameraNodeEvaluatorSizeInfo GetNodeEvaluatorSizeInfo() const override; \
	virtual FComposableCameraNodeEvaluator* BuildNodeEvaluator(FComposableCameraNodeEvaluatorBuilder& Builder) const override;

#define COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(NodeClass, EvaluatorClass) \
	bool NodeClass::HasNativeNodeEvaluator() const \
	{ \
		return !UsesBlueprintNodeEvaluator() && GetClass() == NodeClass::StaticClass(); \
	} \
	FComposableCameraNodeEvaluatorSizeInfo NodeClass::GetNodeEvaluatorSizeInfo() const \
	{ \
		return (UsesBlueprintNodeEvaluator() || GetClass() != NodeClass::StaticClass()) \
			? Super::GetNodeEvaluatorSizeInfo() \
			: FComposableCameraNodeEvaluatorSizeInfo::For<EvaluatorClass>(); \
	} \
	FComposableCameraNodeEvaluator* NodeClass::BuildNodeEvaluator(FComposableCameraNodeEvaluatorBuilder& Builder) const \
	{ \
		return (UsesBlueprintNodeEvaluator() || GetClass() != NodeClass::StaticClass()) \
			? Super::BuildNodeEvaluator(Builder) \
			: Builder.Build<EvaluatorClass>(this); \
	}
