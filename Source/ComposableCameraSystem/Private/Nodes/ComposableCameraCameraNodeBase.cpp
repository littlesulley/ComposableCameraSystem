// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCameraNodeBase.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#if WITH_EDITOR
#include "Serialization/ArchiveReplaceObjectRef.h"
#endif

namespace
{
	static bool HasBlueprintImplementedFunction(const UClass* NodeClass, FName FunctionName)
	{
		if (!NodeClass || NodeClass->HasAnyClassFlags(CLASS_Native))
		{
			return false;
		}
		const UFunction* Func = NodeClass->FindFunctionByName(FunctionName);
		return Func && Func->GetOwnerClass() && !Func->GetOwnerClass()->HasAnyClassFlags(CLASS_Native);
	}
}

void UComposableCameraCameraNodeBase::PostInitProperties()
{
	Super::PostInitProperties();
	CacheBlueprintDispatchFlags();
#if CPUPROFILERTRACE_ENABLED
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		CachedNodeClassName = GetClass()->GetName();
	}
#endif
}

void UComposableCameraCameraNodeBase::CacheBlueprintDispatchFlags()
{
	const UClass* NodeClass = GetClass();
	if (!NodeClass || NodeClass->HasAnyClassFlags(CLASS_Native))
	{
		bHasBlueprintInitOverride = false;
		bHasBlueprintFirstTickOverride = false;
		bHasBlueprintTickOverride = false;
		return;
	}
	static const FName NAME_OnInitialize(TEXT("OnInitialize"));
	static const FName NAME_OnFirstTickNode(TEXT("OnFirstTickNode"));
	static const FName NAME_OnTickNode(TEXT("OnTickNode"));
	bHasBlueprintInitOverride = HasBlueprintImplementedFunction(NodeClass, NAME_OnInitialize);
	bHasBlueprintFirstTickOverride = HasBlueprintImplementedFunction(NodeClass, NAME_OnFirstTickNode);
	bHasBlueprintTickOverride = HasBlueprintImplementedFunction(NodeClass, NAME_OnTickNode);
}

FComposableCameraNodeEvaluatorSizeInfo UComposableCameraCameraNodeBase::GetNodeEvaluatorSizeInfo() const
{
	return FComposableCameraNodeEvaluatorSizeInfo::For<FLegacyUObjectCameraNodeEvaluator>();
}

FComposableCameraNodeEvaluator* UComposableCameraCameraNodeBase::BuildNodeEvaluator(
	FComposableCameraNodeEvaluatorBuilder& Builder) const
{
	return Builder.Build<FLegacyUObjectCameraNodeEvaluator>(
		this,
		this,
		Builder.SubobjectOuter,
		Builder.bWrapExistingInstanceInPlace);
}

FComposableCameraNodeEvaluator* UComposableCameraCameraNodeBase::EnsureStandaloneNodeEvaluator()
{
	if (!HasNativeNodeEvaluator())
	{
		return nullptr;
	}
	if (!StandaloneEvaluatorStorage)
	{
		StandaloneEvaluatorStorage = MakeUnique<FComposableCameraNodeEvaluatorStorage>();
	}
	if (!StandaloneNodeEvaluator)
	{
		const FComposableCameraNodeEvaluatorSizeInfo SizeInfo = GetNodeEvaluatorSizeInfo();
		StandaloneEvaluatorStorage->ReserveSingleSlab(SizeInfo.Size, SizeInfo.Alignment, 1);
		FComposableCameraNodeEvaluatorBuilder Builder(
			*StandaloneEvaluatorStorage,
			OwningEvaluator,
			GetOuter(),
			RuntimeNodeIndex,
			/*bInWrapExisting=*/true);
		StandaloneNodeEvaluator = BuildNodeEvaluator(Builder);
		if (StandaloneNodeEvaluator)
		{
			StandaloneNodeEvaluator->AssignIdentity(this, OwningEvaluator, RuntimeNodeIndex, RuntimeDataBlock);
			StandaloneNodeEvaluator->Initialize();
		}
	}
	else
	{
		StandaloneNodeEvaluator->AssignIdentity(this, OwningEvaluator, RuntimeNodeIndex, RuntimeDataBlock);
	}
	return StandaloneNodeEvaluator;
}

UWorld* UComposableCameraCameraNodeBase::GetWorld() const
{
	if (HasAllFlags(RF_ClassDefaultObject))
	{
		return nullptr;
	}
	if (OwningEvaluator)
	{
		if (UWorld* EvalWorld = OwningEvaluator->GetWorld())
		{
			return EvalWorld;
		}
	}
	if (IsValid(OwningPlayerCameraManager))
	{
		if (UWorld* PCMWorld = OwningPlayerCameraManager->GetWorld())
		{
			return PCMWorld;
		}
	}
	return Super::GetWorld();
}

void UComposableCameraCameraNodeBase::Initialize(UComposableCameraInstance* InOwningCamera, AComposableCameraPlayerCameraManager* InPlayerCameraManager)
{
	InitializeForEvaluator(
		InOwningCamera ? &InOwningCamera->GetEvaluator() : nullptr,
		InOwningCamera,
		InPlayerCameraManager);
}

void UComposableCameraCameraNodeBase::InitializeForEvaluator(
	FComposableCameraEvaluator* InOwningEvaluator,
	UComposableCameraInstance* InOwningCamera,
	AComposableCameraPlayerCameraManager* InPlayerCameraManager)
{
	OwningEvaluator = InOwningEvaluator;
	OwningCamera = InOwningCamera;
	OwningPlayerCameraManager = InPlayerCameraManager;
	CacheBlueprintDispatchFlags();
#if CPUPROFILERTRACE_ENABLED
	CachedNodeClassName = GetClass()->GetName();
#endif

	// Auto-apply subobject pin values before the subclass's OnInitialize,
	// so that interpolator/subobject properties reflect any wired or exposed
	// overrides before the subclass builds typed instances from them.
	AutoApplySubobjectPinValues();

	// Resolve exposed/wired/overridden pin values into matching UPROPERTYs so
	// that OnInitialize implementations can read members directly. Same as
	// the TickNode prologue does before OnTickNode.
	ResolveAllInputPins();

	// Reset so OnFirstTickNode fires again on the first tick of this activation.
	bHasHadFirstTick = false;

	if (HasNativeNodeEvaluator())
	{
		StandaloneNodeEvaluator = nullptr;
		if (StandaloneEvaluatorStorage)
		{
			StandaloneEvaluatorStorage->DestroyObjects(/*bFreeMemory=*/false);
		}
		EnsureStandaloneNodeEvaluator();
		return;
	}

	OnInitialize();
}

DECLARE_CYCLE_STAT(TEXT("Node TickNode"),            STAT_CCS_Node_TickNode,            STATGROUP_CCS);

void UComposableCameraCameraNodeBase::TickNode(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	const bool bHasLegacyUObjectOverrides =
		!ModifierOverrideFieldOffsets.IsEmpty()
		|| !InPlaceModifierPinOverrides.IsEmpty()
#if WITH_EDITOR
		|| HasAnyLiveEditOverrides()
#endif
		;
	if (HasNativeNodeEvaluator() && !bHasLegacyUObjectOverrides)
	{
		if (FComposableCameraNodeEvaluator* NativeEval = EnsureStandaloneNodeEvaluator())
		{
			// Re-bind pins against `this` + `RuntimeDataBlock` so direct unit-test field mutations
			// (`Node->FieldOfView = 75.f; Node->TickNode(...)`) take effect immediately.
			NativeEval->BindPins();
			NativeEval->Tick(DeltaTime, CurrentCameraPose, OutCameraPose);
#if !UE_BUILD_SHIPPING
			DebugPoseBeforeTick = NativeEval->DebugPoseBeforeTick;
			DebugPoseAfterTick = NativeEval->DebugPoseAfterTick;
			bDebugWasTickedThisFrame = NativeEval->bDebugWasTickedThisFrame;
#endif
			return;
		}
	}

	SCOPE_CYCLE_COUNTER(STAT_CCS_Node_TickNode);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Node_TickNode);
#if CPUPROFILERTRACE_ENABLED
	FCpuProfilerTrace::FEventScope __NodeClassScope(CachedProfilerSpecId, *CachedNodeClassName, true, __FILE__, __LINE__);
#endif

	// Auto-resolve declared input pins into their matching UPROPERTY fields so
	// that OnTickNode can read members directly instead of calling GetInputPinValue<T>().
	// Subclasses that manage their own pin reads can opt out via ShouldAutoResolveInputPins.
	if (ShouldAutoResolveInputPins())
	{
		ResolveAllInputPins();
		if (!CachedActiveSubobjectPinBindings.IsEmpty())
		{
			ResolveCachedSubobjectPins();
		}
	}

#if WITH_EDITOR
	SwapLiveEditValues();
#endif

	// Preserve non-aliasing contract when callers pass the same pose slot for Current and Out
	// (e.g. TickNode(dt, NewCameraPose, NewCameraPose)), while avoiding any copy when distinct.
	FComposableCameraPose InputPoseSnapshot;
	const FComposableCameraPose& SafeCurrentPose = (&CurrentCameraPose == &OutCameraPose)
		? (InputPoseSnapshot = CurrentCameraPose)
		: CurrentCameraPose;

	// OnFirstTickNode fires exactly once per activation, after pins are resolved
	// but before the main tick. The correct place to seed state from live pin values.
	if (!bHasHadFirstTick)
	{
		bHasHadFirstTick = true;
		if (bHasBlueprintFirstTickOverride)
		{
			OnFirstTickNode();
		}
		else
		{
			OnFirstTickNode_Implementation();
		}
	}

#if !UE_BUILD_SHIPPING
	DebugPoseBeforeTick = SafeCurrentPose;
	DebugPoseBeforeTick.ClearPostProcessSettings();
#endif

	if (bHasBlueprintTickOverride)
	{
		OnTickNode(DeltaTime, SafeCurrentPose, OutCameraPose);
	}
	else
	{
		OnTickNode_Implementation(DeltaTime, SafeCurrentPose, OutCameraPose);
	}

#if !UE_BUILD_SHIPPING
	DebugPoseAfterTick = OutCameraPose;
	// Never retain PostProcessPayload on non-UPROPERTY debug snapshots: avoids both
	// GC-untracked UTexture/UMaterialInterface retention and PIE COW refcount inflation.
	DebugPoseAfterTick.ClearPostProcessSettings();
	bDebugWasTickedThisFrame = true;
#endif
#if WITH_EDITOR
	SwapLiveEditValues(); // Restore the current driven layer; never restore a stale trial baseline.
#endif
}


FGameplayTag UComposableCameraCameraNodeBase::GetOwningCameraTag() const
{
	if (OwningEvaluator && !OwningEvaluator->CameraTags.IsEmpty())
	{
		return OwningEvaluator->CameraTags.First();
	}
	return FGameplayTag::EmptyTag;
}

FGameplayTagContainer UComposableCameraCameraNodeBase::GetOwningCameraTags() const
{
	return OwningEvaluator ? OwningEvaluator->CameraTags : FGameplayTagContainer();
}

FComposableCameraPose UComposableCameraCameraNodeBase::GetEvaluatedCameraPose() const
{
	return OwningEvaluator ? OwningEvaluator->CameraPose : FComposableCameraPose{};
}

void UComposableCameraCameraNodeBase::SetEvaluatedCameraPosePosition(const FVector& NewPosition)
{
	if (OwningEvaluator)
	{
		OwningEvaluator->CameraPose.Position = NewPosition;
	}
}

bool UComposableCameraCameraNodeBase::SetEvaluatedInitialRotation(const FRotator& TargetRotation)
{
	if (OwningEvaluator)
	{
		OwningEvaluator->CameraPose.Rotation = TargetRotation;
		OwningEvaluator->LastFrameCameraPose.Rotation = TargetRotation;
		return true;
	}
	return false;
}

void UComposableCameraCameraNodeBase::SetLastTickFramingFailed(bool bFailed)
{
	if (OwningEvaluator)
	{
		OwningEvaluator->bLastTickFramingFailed = bFailed;
	}
}

const UObject* UComposableCameraCameraNodeBase::GetEvaluationContextOwner() const
{
	if (OwningEvaluator)
	{
		if (const UObject* CtxOwner = OwningEvaluator->GetContextOwner())
		{
			return CtxOwner;
		}
	}
	return GetOuter();
}

FComposableCameraLensViewConfig UComposableCameraCameraNodeBase::GetLensViewConfig() const
{
	return OwningEvaluator ? OwningEvaluator->LensViewConfig : FComposableCameraLensViewConfig{};
}

void UComposableCameraCameraNodeBase::SetLensViewConfig(const FComposableCameraLensViewConfig& InConfig)
{
	if (OwningEvaluator)
	{
		OwningEvaluator->LensViewConfig = InConfig;
	}
}

void UComposableCameraCameraNodeBase::OnPreTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (HasNativeNodeEvaluator())
	{
		if (FComposableCameraNodeEvaluator* NativeEval = EnsureStandaloneNodeEvaluator())
		{
			NativeEval->BindPins();
			NativeEval->PreTick(DeltaTime, CurrentCameraPose, OutCameraPose);
		}
	}
}

void UComposableCameraCameraNodeBase::OnPostTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (HasNativeNodeEvaluator())
	{
		if (FComposableCameraNodeEvaluator* NativeEval = EnsureStandaloneNodeEvaluator())
		{
			NativeEval->BindPins();
			NativeEval->PostTick(DeltaTime, CurrentCameraPose, OutCameraPose);
		}
	}
}

// --- Pin Gathering -----------------------------------------------------


void UComposableCameraCameraNodeBase::ApplyCustomModifierWithPinOwnership(
	TFunctionRef<void()> ApplyModifier)
{
	// Custom callbacks run once, after the activation ParameterBlock and node
	// initialization have resolved their input pins. Snapshot only pin-backed
	// fields so we can preserve actual callback changes without freezing the
	// other inputs on this node.
	struct FPinValueBeforeModifier
	{
		const FProperty* Property = nullptr;
		FName PinName;
		void* Value = nullptr;
	};

	TArray<FPinValueBeforeModifier, TInlineAllocator<8>> BeforeValues;
	if (RuntimeDataBlock)
	{
		const auto TableOwner = GetOrBuildPinBindings();
		const FComposableCameraNodePinBindingTable& Table = TableOwner.Get();
		BeforeValues.Reserve(Table.InputBindings.Num());
		for (const FComposableCameraNodePinBinding& Binding : Table.InputBindings)
		{
			// A wired source may not have produced its first value yet (BeginPlay
			// compute nodes run after this callback). Do not freeze its initial
			// zero/placeholder value as a one-shot modifier result.
			const FComposableCameraPinKey Key{ RuntimeNodeIndex, Binding.PinName };
			if (RuntimeDataBlock->InputPinSourceOffsets.Contains(Key))
			{
				continue;
			}

			const FProperty* Property = Binding.BackingProperty;
			if (!Property || HasModifierOverrideFieldOffset(Binding.FieldOffset)
				|| Property->GetSize() <= 0)
			{
				continue;
			}

			void* Value = FMemory::Malloc(Property->GetSize(), Property->GetMinAlignment());
			Property->InitializeValue(Value);
			Property->CopyCompleteValue(
				Value, Property->ContainerPtrToValuePtr<void>(this));
			BeforeValues.Add({ Property, Binding.PinName, Value });
		}
	}

	ApplyModifier();

	for (const FPinValueBeforeModifier& Before : BeforeValues)
	{
		bool bChanged = false;
		for (int32 ArrayIndex = 0; ArrayIndex < Before.Property->ArrayDim; ++ArrayIndex)
		{
			const void* Current = Before.Property->ContainerPtrToValuePtr<void>(this, ArrayIndex);
			const uint8* Old = static_cast<const uint8*>(Before.Value)
				+ ArrayIndex * Before.Property->GetElementSize();
			if (!Before.Property->Identical(Current, Old))
			{
				bChanged = true;
				break;
			}
		}
		if (bChanged)
		{
			RegisterInPlaceModifierOverride(Before.Property, Before.PinName);
		}
		Before.Property->DestroyValue(Before.Value);
		FMemory::Free(Before.Value);
	}
}

void UComposableCameraCameraNodeBase::RegisterModifierOverrideFieldOffset(int32 FieldOffset)
{
	if (FieldOffset >= 0)
	{
		ModifierOverrideFieldOffsets.AddUnique(FieldOffset);
	}
}

bool UComposableCameraCameraNodeBase::HasModifierOverrideFieldOffset(int32 FieldOffset) const
{
	return ModifierOverrideFieldOffsets.Contains(FieldOffset);
}

void UComposableCameraCameraNodeBase::RegisterInPlaceModifierOverride(
	const FProperty* Property,
	FName PinName)
{
	if (!Property)
	{
		return;
	}

	const int32 FieldOffset = Property->GetOffset_ForInternal();
	RegisterModifierOverrideFieldOffset(FieldOffset);

	if (PinName.IsNone())
	{
		return;
	}

	for (FComposableCameraModifierPinOverrideBinding& Existing : InPlaceModifierPinOverrides)
	{
		if (Existing.FieldOffset == FieldOffset)
		{
			Existing.PinName = PinName;
			Existing.Property = Property;
			return;
		}
	}

	InPlaceModifierPinOverrides.Add({ PinName, Property, FieldOffset });
}

void UComposableCameraCameraNodeBase::UnregisterInPlaceModifierOverride(int32 FieldOffset)
{
	ModifierOverrideFieldOffsets.RemoveSingle(FieldOffset);
	InPlaceModifierPinOverrides.RemoveAll(
		[FieldOffset](const FComposableCameraModifierPinOverrideBinding& Binding)
		{
			return Binding.FieldOffset == FieldOffset;
		});
}

