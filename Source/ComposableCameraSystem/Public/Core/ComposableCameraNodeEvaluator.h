// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraNodeEvaluatorStorage.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "GameplayTagContainer.h"
#include "Interpolator/ComposableCameraInterpolatorState.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtr.h"

class AComposableCameraPlayerCameraManager;
class APlayerController;
class FComposableCameraDebugDrawSink;
class FComposableCameraNodeEvaluator;
class FReferenceCollector;
class UCanvas;
class UComposableCameraCameraNodeBase;
class UComposableCameraComputeNodeBase;
class UComposableCameraInstance;
struct FComposableCameraEvaluator;
struct FComposableCameraLensViewConfig;

using FComposableCameraNodeEvaluatorStorage = TComposableCameraNodeEvaluatorStorage<FComposableCameraNodeEvaluator>;

/**
 * Capability & lifecycle flags declared on FComposableCameraNodeEvaluator subclasses.
 */
enum class EComposableCameraNodeEvaluatorFlags : uint8
{
	None = 0,
	WantsPreTick = 1 << 0,
	WantsPostTick = 1 << 1,
	NeedsAddReferencedObjects = 1 << 2,
	IsLegacyUObjectWrapper = 1 << 3
};
ENUM_CLASS_FLAGS(EComposableCameraNodeEvaluatorFlags)

// ---------------------------------------------------------------------------
// Zero-Reflection Compiled Pin Handles (Bound Once at Activation / Event Time)
// ---------------------------------------------------------------------------

template <typename T>
struct TComposableCameraNodeInput
{
	int32 DataOffset = INDEX_NONE;
	T Fallback{};

	FORCEINLINE T Get(const FComposableCameraRuntimeDataBlock* DataBlock) const
	{
		if (DataOffset >= 0 && DataBlock)
		{
			if constexpr (std::is_same_v<T, bool>)
			{
				if (DataOffset + 1 <= DataBlock->Storage.Num())
				{
					return DataBlock->Storage.GetData()[DataOffset] != 0;
				}
			}
			else
			{
				if (DataOffset + static_cast<int32>(sizeof(T)) <= DataBlock->Storage.Num())
				{
					T Result;
					FMemory::Memcpy(&Result, DataBlock->Storage.GetData() + DataOffset, sizeof(T));
					return Result;
				}
			}
		}
		return Fallback;
	}
};

template <typename EnumType>
struct TComposableCameraNodeEnumInput
{
	int32 DataOffset = INDEX_NONE;
	EnumType Fallback{};

	FORCEINLINE EnumType Get(const FComposableCameraRuntimeDataBlock* DataBlock) const
	{
		if (DataOffset >= 0 && DataBlock
			&& DataOffset + static_cast<int32>(sizeof(int64)) <= DataBlock->Storage.Num())
		{
			int64 RawValue = 0;
			FMemory::Memcpy(&RawValue, DataBlock->Storage.GetData() + DataOffset, sizeof(int64));
			return static_cast<EnumType>(RawValue);
		}
		return Fallback;
	}
};

template <typename ActorType = AActor>
struct TComposableCameraNodeActorInput
{
	int32 DataOffset = INDEX_NONE;
	TWeakObjectPtr<ActorType> Fallback;

	FORCEINLINE ActorType* Get(const FComposableCameraRuntimeDataBlock* DataBlock) const
	{
		if (DataOffset >= 0 && DataBlock)
		{
			return DataBlock->ReadValue<ActorType*>(DataOffset);
		}
		ActorType* Resolved = Fallback.Get();
		return IsValid(Resolved) ? Resolved : nullptr;
	}
};

template <typename ObjectType = UObject>
struct TComposableCameraNodeObjectInput
{
	int32 DataOffset = INDEX_NONE;
	TWeakObjectPtr<ObjectType> Fallback;

	FORCEINLINE ObjectType* Get(const FComposableCameraRuntimeDataBlock* DataBlock) const
	{
		if (DataOffset >= 0 && DataBlock)
		{
			return DataBlock->ReadValue<ObjectType*>(DataOffset);
		}
		ObjectType* Resolved = Fallback.Get();
		return IsValid(Resolved) ? Resolved : nullptr;
	}
};

namespace UE::ComposableCameras::Private
{
	template <typename T, typename = void>
	struct TNodePinScriptStructResolver
	{
		static const UScriptStruct* Get() { return TBaseStructure<T>::Get(); }
	};

	template <typename T>
	struct TNodePinScriptStructResolver<T, std::void_t<decltype(T::StaticStruct())>>
	{
		static const UScriptStruct* Get() { return T::StaticStruct(); }
	};
}

template <typename StructType>
struct TComposableCameraNodeStructInput
{
	int32 DataOffset = INDEX_NONE;
	const StructType* FallbackPtr = nullptr;

	/**
	 * Zero-copy struct reader for non-POD StructSlots (copies into ScratchPod only when backed by POD byte storage).
	 */
	const StructType& GetRef(const FComposableCameraRuntimeDataBlock* DataBlock, StructType& ScratchPod) const
	{
		if (DataOffset >= 0 && DataBlock)
		{
			if (DataBlock->IsStructSlotOffset(DataOffset))
			{
				const UScriptStruct* ExpectedStruct = UE::ComposableCameras::Private::TNodePinScriptStructResolver<StructType>::Get();
				if (const FInstancedStruct* Slot = DataBlock->TryGetStructSlot(DataOffset, ExpectedStruct))
				{
					return Slot->template Get<StructType>();
				}
			}
			else if (DataOffset + static_cast<int32>(sizeof(StructType)) <= DataBlock->Storage.Num())
			{
				FMemory::Memcpy(&ScratchPod, DataBlock->Storage.GetData() + DataOffset, sizeof(StructType));
				return ScratchPod;
			}
		}
		return FallbackPtr ? *FallbackPtr : ScratchPod;
	}
};

struct TComposableCameraNodeDelegateInput
{
	FName PinName = NAME_None;
	const FScriptDelegate* FallbackPtr = nullptr;

	const FScriptDelegate* Get(const FComposableCameraRuntimeDataBlock* DataBlock, int32 RuntimeNodeIndex) const
	{
		if (DataBlock && !PinName.IsNone())
		{
			if (const FScriptDelegate* Bound = DataBlock->DelegateBindings.Find(FComposableCameraPinKey{ RuntimeNodeIndex, PinName }))
			{
				return Bound;
			}
		}
		return FallbackPtr;
	}
};

template <typename ValueType>
struct TComposableCameraNodeInterpolatorInput
{
	TCameraInterpolatorState<ValueType> State;
	TComposableCameraNodeInput<float> PrimaryRate;
	TComposableCameraNodeInput<float> SecondaryParam;
	TComposableCameraNodeInput<bool> bUseFixedStep;

	void RefreshParams(const FComposableCameraRuntimeDataBlock* DataBlock)
	{
		FComposableCameraInterpolatorParams& Mutable = State.GetMutableParams();
		switch (Mutable.Kind)
		{
		case EComposableCameraInterpolatorKind::IIR:
			Mutable.PrimaryRate = PrimaryRate.Get(DataBlock);
			Mutable.bUseFixedStep = bUseFixedStep.Get(DataBlock);
			break;
		case EComposableCameraInterpolatorKind::SimpleSpring:
			Mutable.SecondaryParam = SecondaryParam.Get(DataBlock);
			break;
		case EComposableCameraInterpolatorKind::SpringDamper:
			Mutable.PrimaryRate = PrimaryRate.Get(DataBlock);
			Mutable.SecondaryParam = SecondaryParam.Get(DataBlock);
			break;
		default:
			break;
		}
	}

	bool IsActive() const { return State.IsActive(); }
	void ResetState() { State.ResetState(); }
	void ShiftLastTarget(const ValueType& Offset) { State.ShiftLastTarget(Offset); }

	ValueType Run(const FComposableCameraRuntimeDataBlock* DataBlock, const ValueType& Current, const ValueType& Target, float DeltaTime)
	{
		if (!State.IsActive())
		{
			return Target;
		}
		RefreshParams(DataBlock);
		return State.Run(Current, Target, DeltaTime);
	}

	ValueType DampDelta(const FComposableCameraRuntimeDataBlock* DataBlock, const ValueType& RemainingDelta, float DeltaTime)
	{
		if (!State.IsActive())
		{
			return RemainingDelta;
		}
		RefreshParams(DataBlock);
		return State.DampDelta(RemainingDelta, DeltaTime);
	}
};

template <typename T>
struct TComposableCameraNodeOutput
{
	int32 DataOffset = INDEX_NONE;

	FORCEINLINE void Write(FComposableCameraRuntimeDataBlock* DataBlock, const T& Value) const
	{
		if (!DataBlock || DataOffset < 0)
		{
			return;
		}
		constexpr EComposableCameraPinType ExpectedType = UE::ComposableCameras::Private::ExpectedPinTypeFor<T>();
		if constexpr (ExpectedType != EComposableCameraPinType::Actor
			&& ExpectedType != EComposableCameraPinType::Object
			&& ExpectedType != EComposableCameraPinType::Struct)
		{
			if (DataOffset + static_cast<int32>(sizeof(T)) <= DataBlock->Storage.Num())
			{
				FMemory::Memcpy(DataBlock->Storage.GetData() + DataOffset, &Value, sizeof(T));
			}
		}
		else
		{
			DataBlock->WriteValue<T>(DataOffset, Value);
		}
	}
};

// ---------------------------------------------------------------------------
// Event-Time Pin Binder
// ---------------------------------------------------------------------------

struct COMPOSABLECAMERASYSTEM_API FComposableCameraNodePinBinder
{
	const FComposableCameraRuntimeDataBlock* DataBlock = nullptr;
	int32 RuntimeNodeIndex = INDEX_NONE;

	FComposableCameraNodePinBinder(const FComposableCameraRuntimeDataBlock* InDataBlock, int32 InRuntimeNodeIndex)
		: DataBlock(InDataBlock)
		, RuntimeNodeIndex(InRuntimeNodeIndex)
	{
	}

	int32 ResolveValidatedInputOffset(FName PinName, EComposableCameraPinType ExpectedType, int32 ExpectedSize, const UScriptStruct* ExpectedStruct = nullptr) const;
	int32 ResolveValidatedOutputOffset(FName PinName, EComposableCameraPinType ExpectedType, int32 ExpectedSize, const UScriptStruct* ExpectedStruct = nullptr) const;

	template <typename T>
	void BindInput(FName PinName, TComposableCameraNodeInput<T>& OutHandle, const T& FallbackValue) const
	{
		constexpr EComposableCameraPinType PinType = UE::ComposableCameras::Private::ExpectedPinTypeFor<T>();
		OutHandle.Fallback = FallbackValue;
		OutHandle.DataOffset = ResolveValidatedInputOffset(PinName, PinType, static_cast<int32>(sizeof(T)));
	}

	template <typename EnumType>
	void BindEnumInput(FName PinName, TComposableCameraNodeEnumInput<EnumType>& OutHandle, EnumType FallbackValue) const
	{
		OutHandle.Fallback = FallbackValue;
		OutHandle.DataOffset = ResolveValidatedInputOffset(PinName, EComposableCameraPinType::Enum, static_cast<int32>(sizeof(int64)));
	}

	template <typename ActorType>
	void BindActorInput(FName PinName, TComposableCameraNodeActorInput<ActorType>& OutHandle, ActorType* FallbackActor) const
	{
		OutHandle.Fallback = FallbackActor;
		OutHandle.DataOffset = ResolveValidatedInputOffset(PinName, EComposableCameraPinType::Actor, static_cast<int32>(sizeof(AActor*)));
	}

	template <typename ObjectType>
	void BindObjectInput(FName PinName, TComposableCameraNodeObjectInput<ObjectType>& OutHandle, ObjectType* FallbackObject) const
	{
		OutHandle.Fallback = FallbackObject;
		OutHandle.DataOffset = ResolveValidatedInputOffset(PinName, EComposableCameraPinType::Object, static_cast<int32>(sizeof(UObject*)));
	}

	template <typename StructType>
	void BindStructInput(FName PinName, TComposableCameraNodeStructInput<StructType>& OutHandle, const StructType* FallbackStructPtr) const
	{
		OutHandle.FallbackPtr = FallbackStructPtr;
		OutHandle.DataOffset = ResolveValidatedInputOffset(
			PinName,
			EComposableCameraPinType::Struct,
			static_cast<int32>(sizeof(StructType)),
			UE::ComposableCameras::Private::TNodePinScriptStructResolver<StructType>::Get());
	}

	void BindDelegateInput(FName PinName, TComposableCameraNodeDelegateInput& OutHandle, const FScriptDelegate* FallbackDelegatePtr) const
	{
		OutHandle.PinName = PinName;
		OutHandle.FallbackPtr = FallbackDelegatePtr;
	}

	template <typename ValueType>
	void BindInterpolator(
		const TCHAR* SubobjectPathPrefix,
		TComposableCameraNodeInterpolatorInput<ValueType>& OutInterp,
		const UComposableCameraInterpolatorBase* TemplateAsset) const
	{
		OutInterp.State.ConfigureFromAsset(TemplateAsset);
		const FComposableCameraInterpolatorParams& BaseParams = OutInterp.State.GetParams();
		OutInterp.PrimaryRate = { INDEX_NONE, BaseParams.PrimaryRate };
		OutInterp.SecondaryParam = { INDEX_NONE, BaseParams.SecondaryParam };
		OutInterp.bUseFixedStep = { INDEX_NONE, BaseParams.bUseFixedStep };

		if (!SubobjectPathPrefix || !*SubobjectPathPrefix || !BaseParams.IsActive())
		{
			return;
		}

		const FString Prefix = FString(SubobjectPathPrefix) + TEXT(".");
		switch (BaseParams.Kind)
		{
		case EComposableCameraInterpolatorKind::IIR:
			BindInput<float>(FName(*(Prefix + TEXT("Speed"))), OutInterp.PrimaryRate, BaseParams.PrimaryRate);
			BindInput<bool>(FName(*(Prefix + TEXT("bUseFixedStep"))), OutInterp.bUseFixedStep, BaseParams.bUseFixedStep);
			break;
		case EComposableCameraInterpolatorKind::SimpleSpring:
			BindInput<float>(FName(*(Prefix + TEXT("DampTime"))), OutInterp.SecondaryParam, BaseParams.SecondaryParam);
			break;
		case EComposableCameraInterpolatorKind::SpringDamper:
			BindInput<float>(FName(*(Prefix + TEXT("Frequency"))), OutInterp.PrimaryRate, BaseParams.PrimaryRate);
			BindInput<float>(FName(*(Prefix + TEXT("DampRatio"))), OutInterp.SecondaryParam, BaseParams.SecondaryParam);
			break;
		default:
			break;
		}
	}

	template <typename T>
	void BindOutput(FName PinName, TComposableCameraNodeOutput<T>& OutHandle) const
	{
		constexpr EComposableCameraPinType PinType = UE::ComposableCameras::Private::ExpectedPinTypeFor<T>();
		const UScriptStruct* StructType = nullptr;
		if constexpr (PinType == EComposableCameraPinType::Struct)
		{
			StructType = UE::ComposableCameras::Private::TNodePinScriptStructResolver<T>::Get();
		}
		OutHandle.DataOffset = ResolveValidatedOutputOffset(PinName, PinType, static_cast<int32>(sizeof(T)), StructType);
	}
};

// ---------------------------------------------------------------------------
// Node Evaluator Builder
// ---------------------------------------------------------------------------

struct COMPOSABLECAMERASYSTEM_API FComposableCameraNodeEvaluatorBuilder
{
	FComposableCameraNodeEvaluatorStorage& Storage;
	FComposableCameraEvaluator* OwningEvaluator = nullptr;
	UObject* SubobjectOuter = nullptr;
	int32 RuntimeNodeIndex = INDEX_NONE;
	/** True when wrapping an already-instantiated ad-hoc UObject node (e.g. unit-test `GetCameraNodes().Add(Node)`). */
	bool bWrapExistingInstanceInPlace = false;

	FComposableCameraNodeEvaluatorBuilder(
		FComposableCameraNodeEvaluatorStorage& InStorage,
		FComposableCameraEvaluator* InOwningEvaluator,
		UObject* InSubobjectOuter,
		int32 InRuntimeNodeIndex,
		bool bInWrapExisting = false)
		: Storage(InStorage)
		, OwningEvaluator(InOwningEvaluator)
		, SubobjectOuter(InSubobjectOuter)
		, RuntimeNodeIndex(InRuntimeNodeIndex)
		, bWrapExistingInstanceInPlace(bInWrapExisting)
	{
	}

	template <typename EvaluatorType, typename... ArgTypes>
	EvaluatorType* Build(const UComposableCameraCameraNodeBase* TemplateNode, ArgTypes&&... InArgs)
	{
		EvaluatorType* Built = Storage.BuildEvaluator<EvaluatorType>(Forward<ArgTypes>(InArgs)...);
		Built->AssignIdentity(TemplateNode, OwningEvaluator, RuntimeNodeIndex);
		return Built;
	}
};

// ---------------------------------------------------------------------------
// FComposableCameraNodeEvaluator Base Class
// ---------------------------------------------------------------------------

/**
 * Lightweight non-UObject runtime execution state for a single camera or compute node,
 * allocated inside FComposableCameraEvaluator's contiguous 32B-aligned Arena.
 *
 * Authored node properties live read-only on `TemplateNode` (zero DuplicateObject);
 * dynamic wires, exposed parameters, modifiers, and PIE LiveEdit overrides resolve via
 * `TComposableCameraNodeInput<T>` offsets into `FComposableCameraRuntimeDataBlock`.
 */
class COMPOSABLECAMERASYSTEM_API FComposableCameraNodeEvaluator
{
public:
	FComposableCameraNodeEvaluator();
	virtual ~FComposableCameraNodeEvaluator();

	FComposableCameraNodeEvaluator(const FComposableCameraNodeEvaluator&) = delete;
	FComposableCameraNodeEvaluator& operator=(const FComposableCameraNodeEvaluator&) = delete;

	void AssignIdentity(
		const UComposableCameraCameraNodeBase* InTemplateNode,
		FComposableCameraEvaluator* InOwningEvaluator,
		int32 InRuntimeNodeIndex,
		FComposableCameraRuntimeDataBlock* InExplicitDataBlock = nullptr);

	void BindPins();
	void Initialize();
	void RestoreBaselineBeforeReset() { OnRestoreBaseline(); }
	void Reset();
	void Tick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose);
	void PreTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose);
	void PostTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose);
	void ExecuteBeginPlay();
	void StopEvaluation();
	void Teardown();
	bool IsTornDown() const { return bTornDown; }
	/** Opt-in, cooked identity for transferring a node's motion history across camera activations. */
	virtual FName GetStateTransferKey() const { return NAME_None; }
	void StageStateTransfer(const FComposableCameraNodeEvaluator& Source);
	void AddReferencedObjects(FReferenceCollector& Collector);
	/** Report TemplateNode to GC and FArchiveReplaceObjectRef (keeps template alive and updated across BP reinstancing). */
	void AddTemplateReference(FReferenceCollector& Collector);
#if WITH_EDITOR
	/** Editor hook invoked before a UserDefinedStruct changes layout in-place (override in nested-evaluator nodes). Returns true if affected. */
	virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct) { return false; }
	/** Editor hook invoked after a UserDefinedStruct finishes recompiling. */
	virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct) {}
#endif

	void NotifyModifierPropertyChanged(FName PropertyName) { OnModifierPropertyChanged(PropertyName); }

	/** Set an instanced-subobject template override (including explicit nullptr to disable an authored subobject) without cloning UObjects. */
	void SetInstancedSubobjectOverride(FName PropertyName, const UObject* OverrideTemplate);
	void ClearInstancedSubobjectOverride(FName PropertyName);
	void ClearInstancedSubobjectOverrides();
	bool TryFindInstancedSubobjectOverride(FName PropertyName, const UObject*& OutOverride) const;
	const UObject* FindInstancedSubobjectOverride(FName PropertyName) const;

#if WITH_EDITOR
	const UComposableCameraCameraNodeBase* GetEffectiveTemplateBase() const;
	UComposableCameraCameraNodeBase* EnsureLiveEditOverrideTemplate();
	void ClearLiveEditOverrideTemplate();
	bool HasLiveEditOverrideTemplate() const { return LiveEditOverrideTemplate.IsValid(); }
	void AddLiveEditPropertyName(FName PropertyName)
	{
		if (!PropertyName.IsNone())
		{
			LiveEditPropertyNames.Add(PropertyName);
		}
	}
	void RemoveLiveEditPropertyName(FName PropertyName)
	{
		LiveEditPropertyNames.Remove(PropertyName);
	}
	const TSet<FName>& GetLiveEditPropertyNames() const { return LiveEditPropertyNames; }
	void RefreshLiveEdit(FName PropertyName)
	{
		BindPins();
		OnLiveEditRefresh(PropertyName);
	}
#else
	const UComposableCameraCameraNodeBase* GetEffectiveTemplateBase() const { return TemplateNode.Get(); }
#endif

	const UComposableCameraCameraNodeBase* GetTemplateNode() const { return TemplateNode.Get(); }
	UClass* GetNodeClass() const;
	int32 GetRuntimeNodeIndex() const { return RuntimeNodeIndex; }
	FComposableCameraEvaluator* GetOwningEvaluator() const { return OwningEvaluator; }
	EComposableCameraNodeEvaluatorFlags GetEvaluatorFlags() const { return EvaluatorFlags; }
	bool HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags InFlags) const
	{
		return EnumHasAllFlags(EvaluatorFlags, InFlags);
	}

	/** Non-null ONLY on FLegacyUObjectCameraNodeEvaluator (Blueprint camera nodes & legacy unmigrated C++ nodes). */
	virtual UComposableCameraCameraNodeBase* GetMutableUObjectNode() const { return nullptr; }

	// --- Context Accessors (Mirroring UComposableCameraCameraNodeBase) ---
	UWorld* GetWorld() const;
	AComposableCameraPlayerCameraManager* GetOwningPlayerCameraManager() const;
	UComposableCameraInstance* GetOwningCamera() const;
	const UObject* GetEvaluationContextOwner() const;
	FComposableCameraRuntimeDataBlock* GetDataBlock() const;
	FComposableCameraPose GetEvaluatedCameraPose() const;
	void SetEvaluatedCameraPosePosition(const FVector& NewPosition) const;
	bool SetEvaluatedInitialRotation(const FRotator& TargetRotation) const;
	void SetLastTickFramingFailed(bool bFailed) const;
	FComposableCameraLensViewConfig GetLensViewConfig() const;
	void SetLensViewConfig(const FComposableCameraLensViewConfig& InConfig) const;
	FGameplayTagContainer GetOwningCameraTags() const;

#if !UE_BUILD_SHIPPING
	FComposableCameraPose DebugPoseBeforeTick;
	FComposableCameraPose DebugPoseAfterTick;
	bool bDebugWasTickedThisFrame = false;

	void DrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
	{
		OnDrawDebug(Draw, bViewerIsOutsideCamera);
	}
	void DrawDebug2D(UCanvas* Canvas, APlayerController* PC) const
	{
		OnDrawDebug2D(Canvas, PC);
	}
#endif

protected:
	void SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags InFlags) { EvaluatorFlags = InFlags; }
	void AddEvaluatorFlags(EComposableCameraNodeEvaluatorFlags InFlags) { EvaluatorFlags |= InFlags; }

	virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) {}
	virtual void OnInitialize() {}
	virtual void OnRestoreBaseline() {}
	virtual void OnReset() { OnInitialize(); }
	/** Called before first Tick, after matching unique keys and exact native node classes.
	 * Copy values only. The source can retire immediately or continue evaluating during a blend. */
	virtual void OnStageStateTransfer(const FComposableCameraNodeEvaluator& Source) {}
	virtual void OnFirstTick() {}
	virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) {}
	virtual void OnPreTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) {}
	virtual void OnPostTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) {}
	virtual void OnExecuteBeginPlay() {}
	virtual void OnEvaluationStopped() {}
	virtual void OnTeardown() {}
	virtual void OnAddReferencedObjects(FReferenceCollector& Collector) {}
	virtual void OnModifierPropertyChanged(FName PropertyName) { BindPins(); }

#if WITH_EDITOR
	virtual void OnLiveEditRefresh(FName PropertyName) {}
#endif

#if !UE_BUILD_SHIPPING
	virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const {}
	virtual void OnDrawDebug2D(UCanvas* Canvas, APlayerController* PC) const {}
#endif

protected:
	TObjectPtr<const UComposableCameraCameraNodeBase> TemplateNode = nullptr;
	FComposableCameraEvaluator* OwningEvaluator = nullptr;
	FComposableCameraRuntimeDataBlock* ExplicitDataBlock = nullptr;
	int32 RuntimeNodeIndex = INDEX_NONE;
	EComposableCameraNodeEvaluatorFlags EvaluatorFlags = EComposableCameraNodeEvaluatorFlags::None;
	bool bHasHadFirstTick = false;
	bool bTornDown = false;

	/** Optional event-time subobject template overrides (e.g. Modifier overriding an Instanced Interpolator) — zero UObject clones. */
	TArray<TPair<FName, TWeakObjectPtr<const UObject>>, TInlineAllocator<2>> InstancedSubobjectOverrides;

#if WITH_EDITOR
	/** Populated ONLY while a PIE LiveEdit trial actively edits this specific node; null in all normal PIE/Game frames. */
	TStrongObjectPtr<UComposableCameraCameraNodeBase> LiveEditOverrideTemplate;
	/** Explicit set of properties actively overridden by PIE LiveEdit (preserved even when value equals TemplateNode). */
	TSet<FName> LiveEditPropertyNames;
#endif

#if CPUPROFILERTRACE_ENABLED
	FString CachedProfilerName;
	uint32 CachedProfilerSpecId = 0;
#endif
};

/**
 * Typed CRTP-style convenience base providing `GetNodeTemplate()` (authored or LiveEdit-overridden).
 */
template <typename NodeClass>
class TComposableCameraNodeEvaluator : public FComposableCameraNodeEvaluator
{
public:
	const NodeClass* GetNodeTemplate() const
	{
		return static_cast<const NodeClass*>(GetEffectiveTemplateBase());
	}

	const UComposableCameraInterpolatorBase* ResolveInterpolatorTemplate(
		FName PropertyName,
		const UComposableCameraInterpolatorBase* AuthoredSubobject) const
	{
		const UObject* OverrideObj = nullptr;
		if (TryFindInstancedSubobjectOverride(PropertyName, OverrideObj))
		{
			return Cast<UComposableCameraInterpolatorBase>(OverrideObj);
		}
		return AuthoredSubobject;
	}
};

// ---------------------------------------------------------------------------
// Blueprint & Legacy UObject Fallback Evaluator
// ---------------------------------------------------------------------------

/**
 * Fallback node evaluator wrapping a mutable `UComposableCameraCameraNodeBase` UObject.
 *
 * Used for `UComposableCameraBlueprintCameraNode` subclasses, ad-hoc C++ unit-test nodes
 * (`GetCameraNodes().Add(Node)`), and external C++ node subclasses that have not overridden
 * `BuildNodeEvaluator`. All built-in C++ camera, math, and compute nodes bypass this class.
 */
class COMPOSABLECAMERASYSTEM_API FLegacyUObjectCameraNodeEvaluator : public FComposableCameraNodeEvaluator
{
public:
	FLegacyUObjectCameraNodeEvaluator(
		const UComposableCameraCameraNodeBase* InTemplate,
		UObject* InOuter,
		bool bWrapExistingInPlace);

	virtual UComposableCameraCameraNodeBase* GetMutableUObjectNode() const override
	{
		return RuntimeInstance.Get();
	}

#if WITH_EDITOR
	virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct) override;
	virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct) override;
#endif

protected:
	virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override;
	virtual void OnInitialize() override;
	virtual void OnRestoreBaseline() override;
	virtual void OnReset() override;
	virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) override;
	virtual void OnPreTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) override;
	virtual void OnPostTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) override;
	virtual void OnExecuteBeginPlay() override;
	virtual void OnEvaluationStopped() override;
	virtual void OnTeardown() override;
	virtual void OnAddReferencedObjects(FReferenceCollector& Collector) override;

#if !UE_BUILD_SHIPPING
	virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
	virtual void OnDrawDebug2D(UCanvas* Canvas, APlayerController* PC) const override;
#endif

private:
#if WITH_EDITOR
	void EnsureRuntimeInstanceBound();
#endif
	TObjectPtr<UComposableCameraCameraNodeBase> RuntimeInstance = nullptr;
	bool bOwnsClonedInstance = false;
};
