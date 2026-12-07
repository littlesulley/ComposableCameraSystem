// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCameraNodeBase.h"

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "ComposableCameraSystemModule.h"
#if WITH_EDITOR
#include "Serialization/ArchiveReplaceObjectRef.h"
#endif

namespace
{
	/**
	 * Verify that `V` (resolved from an Object/Actor pin's data block slot)
	 * actually satisfies the target FObjectProperty's class constraint
	 * before writing it through `SetObjectPropertyValue`. The auto-resolve
	 * pipeline collapses every object-class pin into the generic Object /
	 * Actor `EComposableCameraPinType` for storage, so the runtime data
	 * block has no record of the original PropertyClass. A stale asset,
	 * a hand-edited connection, or a BP wildcard mismatch could deliver,
	 * say, a `UCurveVector` to a `TObjectPtr<UCurveFloat>` field. The raw
	 * `SetObjectPropertyValue` writes any UObject*-shaped pointer into
	 * the field's memory regardless of class; the next typed C++ access
	 * (`GetCurrentValue` etc.) then reinterprets bytes of the wrong type
	 * and crashes or corrupts state.
	 *
	 * Returns true if the assignment is type-safe and writes the value.
	 * On a mismatch, logs once and writes nullptr (the field's documented
	 * unset state) so the consumer's existing nullcheck path takes over
	 * rather than seeing a wrong-class instance.
	 */
	static void AssignObjectPropertyChecked(
		const FObjectPropertyBase* ObjectProp,
		void* ValuePtr,
		UObject* V,
		const TCHAR* PinKind,
		FName PinName)
	{
		UObject* WriteValue = IsValid(V) ? V : nullptr;
		if (WriteValue && ObjectProp)
		{
			if (const FClassProperty* ClassProp = CastField<FClassProperty>(ObjectProp))
			{
				// FClassProperty stores a UClass*. The "class constraint"
				// is `MetaClass` (the base class the stored UClass* must
				// inherit from). `IsChildOf(nullptr)` returns true so an
				// unset MetaClass means "any class".
				UClass* AsClass = Cast<UClass>(WriteValue);
				const bool bOk = AsClass
					&& (!ClassProp->MetaClass || AsClass->IsChildOf(ClassProp->MetaClass));
				if (!bOk)
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("ResolveAllInputPins: %s pin '%s' got a class '%s' that does not derive from required '%s'. Writing nullptr."),
						PinKind, *PinName.ToString(),
						AsClass ? *AsClass->GetName() : TEXT("(non-class UObject)"),
						ClassProp->MetaClass ? *ClassProp->MetaClass->GetName() : TEXT("UClass"));
					WriteValue = nullptr;
				}
			}
			else if (ObjectProp->PropertyClass && !WriteValue->IsA(ObjectProp->PropertyClass))
			{
				// Plain object-class constraint (FObjectProperty / Actor /
				// soft-object base). `IsA` walks the runtime class chain;
				// fails for sibling types or unrelated UObjects. Writing
				// the wrong-class instance through SetObjectPropertyValue
				// would corrupt the field. Its consumers cast back to
				// the typed pointer and dereference.
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ResolveAllInputPins: %s pin '%s' got a '%s' but field expects '%s'. Writing nullptr."),
					PinKind, *PinName.ToString(),
					*WriteValue->GetClass()->GetName(),
					*ObjectProp->PropertyClass->GetName());
				WriteValue = nullptr;
			}
		}
		if (ObjectProp)
		{
			ObjectProp->SetObjectPropertyValue(ValuePtr, WriteValue);
		}
	}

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

namespace ComposableCameraSystem::Private
{
#if WITH_EDITORONLY_DATA
	static uint64 ComputeClassChainLayoutHash(const UClass* Cls)
	{
		uint64 Hash = 0xCBF29CE484222325ULL;
		for (; Cls; Cls = Cls->GetSuperClass())
		{
			Hash ^= reinterpret_cast<UPTRINT>(Cls) + 0x9E3779B97F4A7C15ULL + (Hash << 6) + (Hash >> 2);
			Hash ^= static_cast<uint64>(Cls->FieldPathSerialNumber) + 0x9E3779B97F4A7C15ULL + (Hash << 6) + (Hash >> 2);
		}
		return Hash;
	}
#endif

	/** Blueprint compilation rebuilds fields in the SAME UClass. Match the whole
	 * inheritance chain before touching any cached FProperty or byte offset. */
	struct FPinBindingCacheEntry
	{
		TSharedRef<FComposableCameraNodePinBindingTable> Table = MakeShared<FComposableCameraNodePinBindingTable>();
#if WITH_EDITORONLY_DATA
		TArray<TPair<TWeakObjectPtr<UClass>, int32>> Layouts;
		void CaptureLayout(UClass* Class)
		{
			for (; Class; Class = Class->GetSuperClass()) Layouts.Emplace(TWeakObjectPtr<UClass>(Class), Class->FieldPathSerialNumber);
		}
		bool MatchesLayout(UClass* Class) const
		{
			for (const auto& Layout : Layouts)
			{
				if (!Class || Layout.Key.Get() != Class || Layout.Value != Class->FieldPathSerialNumber) return false;
				Class = Class->GetSuperClass();
			}
			return Class == nullptr;
		}
#else
		void CaptureLayout(UClass*) {}
		bool MatchesLayout(UClass*) const { return true; }
#endif
	};
	static FCriticalSection GPinBindingCacheCS;
	static TMap<TWeakObjectPtr<UClass>, FPinBindingCacheEntry> GPinBindingCache;

	/**
	 * Narrow-cast a normalized int64 enum value into the actual backing FProperty's
	 * underlying storage width and write it at ValuePtr.
	 *
	 * Supports both `FEnumProperty` (C++ `enum class`, whose underlying numeric
	 * property tells us the real width) and `FByteProperty` (legacy TEnumAsByte,
	 * always uint8). Silently no-ops on unknown property kinds. The binding
	 * builder already rejects anything else.
	 */
	inline void WriteEnumInt64ToProperty(const FProperty* Property, void* ValuePtr, int64 Value)
	{
		if (!Property || !ValuePtr)
		{
			return;
		}
		if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Property))
		{
			if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
			{
				Underlying->SetIntPropertyValue(ValuePtr, Value);
			}
			return;
		}
		if (const FByteProperty* ByteProp = CastField<FByteProperty>(Property))
		{
			// Narrow to uint8 (TEnumAsByte storage). Values outside 0..255 are
			// already filtered at write time by the editor, but clamp defensively.
			ByteProp->SetIntPropertyValue(ValuePtr, Value);
			return;
		}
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
		bHasBlueprintFirstTickOverride = false;
		bHasBlueprintTickOverride = false;
		return;
	}
	static const FName NAME_OnFirstTickNode(TEXT("OnFirstTickNode"));
	static const FName NAME_OnTickNode(TEXT("OnTickNode"));
	bHasBlueprintFirstTickOverride = HasBlueprintImplementedFunction(NodeClass, NAME_OnFirstTickNode);
	bHasBlueprintTickOverride = HasBlueprintImplementedFunction(NodeClass, NAME_OnTickNode);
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

	OnInitialize();
}

DECLARE_CYCLE_STAT(TEXT("Node TickNode"),            STAT_CCS_Node_TickNode,            STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("Node ResolveAllInputPins"), STAT_CCS_Node_ResolveAllInputPins, STATGROUP_CCS);

void UComposableCameraCameraNodeBase::TickNode(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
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

	if (bHasBlueprintTickOverride)
	{
		OnTickNode(DeltaTime, SafeCurrentPose, OutCameraPose);
	}
	else
	{
		OnTickNode_Implementation(DeltaTime, SafeCurrentPose, OutCameraPose);
	}

#if WITH_EDITOR
	DebugPoseAfterTick = OutCameraPose;
	// Never retain PostProcessPayload on non-UPROPERTY debug snapshots: avoids both
	// GC-untracked UTexture/UMaterialInterface retention and PIE COW refcount inflation.
	DebugPoseAfterTick.ClearPostProcessSettings();
	bDebugWasTickedThisFrame = true;
	SwapLiveEditValues(); // Restore the current driven layer; never restore a stale trial baseline.
#endif
}

#if WITH_EDITOR
void UComposableCameraCameraNodeBase::CopyLiveEditProperty(FProperty* Property, UObject* Source, UObject* Destination)
{
	Property->CopyCompleteValue(Property->ContainerPtrToValuePtr<void>(Destination), Property->ContainerPtrToValuePtr<void>(Source));
	if (!Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference)) return;

	// Ordinary InstanceSubobjects can reuse a same-name destination without copying
	// the latest source contents. Give each edited configuration a fresh owned copy.
	TMap<UObject*, UObject*> Replacements;
	Replacements.Add(Source, Destination);
	for (TPropertyValueIterator<FObjectPropertyBase> It(Source->GetClass(), Source); It; ++It)
	{
		if (!It.Key()->HasAnyPropertyFlags(CPF_InstancedReference)) continue;
		TArray<const FProperty*> Chain;
		It.GetPropertyChain(Chain);
		if (Chain.IsEmpty() || Chain.Last() != Property) continue;
		UObject* Child = It.Key()->GetObjectPropertyValue(It.Value());
		if (!Child || !Child->IsIn(Source) || Replacements.Contains(Child)) continue;

		TMap<UObject*, UObject*> Created;
		FObjectDuplicationParameters Params = InitStaticDuplicateObjectParams(Child, Destination,
			MakeUniqueObjectName(Destination, Child->GetClass(), Child->GetFName()));
		Params.FlagMask &= ~(RF_Transient | RF_Public | RF_Standalone | RF_ArchetypeObject | RF_Transactional);
		Params.ApplyFlags |= Destination->GetMaskedFlags(RF_PropagateToSubObjects);
		Params.DuplicationSeed = Replacements;
		Params.CreatedObjects = &Created;
		UObject* Copy = StaticDuplicateObjectEx(Params);
		Replacements.Append(Created);
		Replacements.Add(Child, Copy);
	}
	FArchiveReplaceObjectRef<UObject> Replace(Destination, Replacements,
		EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
	// The first pass replaces root pointers. A second pass walks the fresh owned
	// objects too, fixing references to siblings copied later in this operation.
	FArchiveReplaceObjectRef<UObject> ReplaceChildren(Destination, Replacements,
		EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
}

void UComposableCameraCameraNodeBase::SetLiveEditProperty(FProperty* Property, UComposableCameraCameraNodeBase* Values)
{
	if (!Property || !Values || Values->GetClass() != GetClass() || bLiveEditValuesApplied) return;
	if (!LiveEditValues)
	{
		LiveEditValues = NewObject<UComposableCameraCameraNodeBase>(this, GetClass(), NAME_None, RF_Transient);
	}
	CopyLiveEditProperty(Property, Values, LiveEditValues.Get());
	if (!HasLiveEditProperty(Property->GetFName()))
	{
		LiveEditProperties.Add({ Property->GetFName(), Property, Property->GetOffset_ForInternal() });
	}
	LiveEditPinProperties = LiveEditProperties;
	LiveEditSubobjectPins.Reset();
	TArray<FComposableCameraNodePinDeclaration> Pins;
	LiveEditValues->GatherAllPinDeclarations(Pins);
	for (const FComposableCameraModifierPinOverrideBinding& Root : LiveEditProperties)
	{
		const FObjectPropertyBase* Parent = CastField<FObjectPropertyBase>(Root.Property);
		UObject* Subobject = Parent ? Parent->GetObjectPropertyValue_InContainer(LiveEditValues.Get()) : nullptr;
		if (!Subobject) continue;
		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			FString ParentName, ChildName;
			if (!Pin.PinName.ToString().Split(TEXT("."), &ParentName, &ChildName) || FName(*ParentName) != Root.PinName) continue;
			if (FProperty* Child = FindFProperty<FProperty>(Subobject->GetClass(), FName(*ChildName)))
			{
				LiveEditPinProperties.Add({ Pin.PinName, Child, Child->GetOffset_ForInternal() });
				LiveEditSubobjectPins.Add(Pin.PinName, Parent);
			}
		}
	}
}

void UComposableCameraCameraNodeBase::RemoveLiveEditProperty(FName Name)
{
	if (!bLiveEditValuesApplied)
	{
		LiveEditProperties.RemoveAll([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
		const FProperty* Root = FindFProperty<FProperty>(GetClass(), Name);
		const FObjectPropertyBase* Parent = CastField<FObjectPropertyBase>(Root);
		LiveEditPinProperties.RemoveAll([this, Name, Parent](const FComposableCameraModifierPinOverrideBinding& Binding)
		{
			const FObjectPropertyBase* const* Found = LiveEditSubobjectPins.Find(Binding.PinName);
			return Binding.PinName == Name || (Found && *Found == Parent);
		});
		for (auto It = LiveEditSubobjectPins.CreateIterator(); It; ++It)
		{
			if (It.Value() == Parent) It.RemoveCurrent();
		}
		if (LiveEditProperties.IsEmpty()) LiveEditValues = nullptr;
	}
}

bool UComposableCameraCameraNodeBase::HasLiveEditProperty(FName Name) const
{
	return LiveEditProperties.ContainsByPredicate([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
}

void UComposableCameraCameraNodeBase::SwapLiveEditValues()
{
	if (!LiveEditValues || LiveEditProperties.IsEmpty()) return;
	for (const FComposableCameraModifierPinOverrideBinding& Binding : LiveEditProperties)
	{
		void* Runtime = Binding.Property->ContainerPtrToValuePtr<void>(this);
		void* Trial = Binding.Property->ContainerPtrToValuePtr<void>(LiveEditValues.Get());
		if (const FBoolProperty* Bool = CastField<FBoolProperty>(Binding.Property))
		{
			for (int32 Index = 0; Index < Binding.Property->ArrayDim; ++Index)
			{
				void* RuntimeElement = static_cast<uint8*>(Runtime) + Index * Binding.Property->GetElementSize();
				void* TrialElement = static_cast<uint8*>(Trial) + Index * Binding.Property->GetElementSize();
				const bool Previous = Bool->GetPropertyValue(RuntimeElement);
				Bool->SetPropertyValue(RuntimeElement, Bool->GetPropertyValue(TrialElement));
				Bool->SetPropertyValue(TrialElement, Previous);
			}
		}
		else
		{
			// UE reflected value storage is relocatable. Swap owned array/struct/object
			// storage rather than copying/allocating complex values every frame.
			FMemory::Memswap(Runtime, Trial, Binding.Property->GetSize());
		}
	}
	bLiveEditValuesApplied = !bLiveEditValuesApplied;
}

void UComposableCameraCameraNodeBase::RefreshLiveEditState(FName PropertyName)
{
	if (bLiveEditValuesApplied) return;
	ResolveAllInputPins();
	SwapLiveEditValues();
	AutoApplySubobjectPinValues();
	bHasHadFirstTick = false;
	OnLiveEditRefresh(PropertyName); // Rebuild only this node's derived state, at editor event time.
	SwapLiveEditValues();
}
#endif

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
	// Intentionally empty. Override in C++ subclasses if pre-tick behavior is needed.
}

void UComposableCameraCameraNodeBase::OnPostTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// Intentionally empty. Override in C++ subclasses if post-tick behavior is needed.
}

// --- Pin Gathering -----------------------------------------------------

void UComposableCameraCameraNodeBase::GatherAllPinDeclarations(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Step 1: subclass-declared pins (virtual chain).
	GetPinDeclarations(OutPins);

	// Step 2: auto-discover Instanced subobject pins.
	AutoDeclareSubobjectPins(OutPins);
}

void UComposableCameraCameraNodeBase::AutoDeclareSubobjectPins(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	for (TFieldIterator<FProperty> PropIt(GetClass()); PropIt; ++PropIt)
	{
		FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}
		if (!Property->HasAnyPropertyFlags(CPF_InstancedReference))
		{
			continue;
		}

		const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property);
		if (!ObjProp)
		{
			continue;
		}

		const UObject* Subobject = ObjProp->GetObjectPropertyValue(
			ObjProp->ContainerPtrToValuePtr<void>(this));

		DeclareSubobjectPins(Property->GetFName(), Subobject, OutPins);
	}
}

void UComposableCameraCameraNodeBase::AutoApplySubobjectPinValues()
{
	if (!RuntimeDataBlock)
	{
		return;
	}

	for (TFieldIterator<FProperty> PropIt(GetClass()); PropIt; ++PropIt)
	{
		FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}
		if (!Property->HasAnyPropertyFlags(CPF_InstancedReference))
		{
			continue;
		}
#if WITH_EDITOR
		// The whole trial subobject owns its edited children during cache refresh.
		if (bLiveEditValuesApplied && HasLiveEditProperty(Property->GetFName())) continue;
#endif
		if (ModifierOverrideFieldOffsets.Contains(Property->GetOffset_ForInternal()))
		{
			// Whole-subobject modifier overrides own their authored values. Do not
			// apply subobject pin defaults / wires before OnInitialize builds its
			// typed runtime helper from this object.
			continue;
		}

		FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property);
		if (!ObjProp)
		{
			continue;
		}

		UObject* Subobject = ObjProp->GetObjectPropertyValue(
			ObjProp->ContainerPtrToValuePtr<void>(this));

		ApplySubobjectPinValues(Property->GetFName(), Subobject);
	}
}

// --- Top-level Pin Auto-Resolution --------------------------------------

TSharedRef<const FComposableCameraNodePinBindingTable> UComposableCameraCameraNodeBase::GetOrBuildPinBindings() const
{
	using namespace ComposableCameraSystem::Private;

	UClass* Class = GetClass();
	if (CachedNativePinBindings.IsValid() && Class && Class->HasAnyClassFlags(CLASS_Native))
	{
		return CachedNativePinBindings.ToSharedRef();
	}

	const TWeakObjectPtr<UClass> ClassKey(Class);

	{
		FScopeLock Lock(&GPinBindingCacheCS);
		if (const FPinBindingCacheEntry* Existing = GPinBindingCache.Find(ClassKey); Existing && Existing->MatchesLayout(Class))
		{
			if (Class && Class->HasAnyClassFlags(CLASS_Native))
			{
				CachedNativePinBindings = Existing->Table;
			}
			return Existing->Table;
		}
	}

	// Build outside the lock first (GetPinDeclarations can run arbitrary native/BP
	// logic), then insert under the lock. If two threads race to build the same
	// class, we just discard the later table. The cached one is equally valid.
	FPinBindingCacheEntry NewEntry;
	NewEntry.CaptureLayout(Class);
	const TSharedRef<FComposableCameraNodePinBindingTable> NewTable = NewEntry.Table;

	// 1. Gather pin declarations from the CDO. GetPinDeclarations is `const` and,
	//    by convention, should only read class-default state. This is the same
	//    assumption the editor relies on when building node asset palettes.
	const UComposableCameraCameraNodeBase* CDO = GetDefault<UComposableCameraCameraNodeBase>(Class);
	if (!CDO)
	{
		FScopeLock Lock(&GPinBindingCacheCS);
		GPinBindingCache.Add(ClassKey, MoveTemp(NewEntry));
		return NewTable;
	}

	TArray<FComposableCameraNodePinDeclaration> Pins;
	CDO->GetPinDeclarations(Pins);

	// 2. Index UPROPERTYs on the class by FName for O(1) lookup. Only top-level
	//    edit-visible properties that are NOT Instanced subobjects qualify -
	//    Instanced refs are handled by AutoApplySubobjectPinValues.
	TMap<FName, const FProperty*> PropertiesByName;
	PropertiesByName.Reserve(32);
	for (TFieldIterator<FProperty> PropIt(Class); PropIt; ++PropIt)
	{
		const FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}
		if (Property->HasAnyPropertyFlags(CPF_InstancedReference))
		{
			continue;
		}
		PropertiesByName.Add(Property->GetFName(), Property);
	}

	// 3. For every declared Input pin, look up the matching UPROPERTY and. If
	//    the types align. Record a binding. Silently skip pins that have no
	//    backing UPROPERTY (those nodes fall back to GetInputPinValue<T>()).
	for (const FComposableCameraNodePinDeclaration& Pin : Pins)
	{
		if (Pin.Direction != EComposableCameraPinDirection::Input)
		{
			continue;
		}

		const FProperty* const* FoundProperty = PropertiesByName.Find(Pin.PinName);
		if (!FoundProperty || !*FoundProperty)
		{
			continue;
		}

		EComposableCameraPinType MappedType;
		UScriptStruct* MappedStruct = nullptr;
		UEnum* MappedEnum = nullptr;
		if (!TryMapPropertyToPinType(*FoundProperty, MappedType, MappedStruct, MappedEnum))
		{
			continue;
		}

		// Type mismatch between the declared pin and the UPROPERTY is a silent
		// skip. The existing pin validator (in the editor build) already flags
		// this loudly at asset-save time; we just refuse to write into the
		// wrong slot at runtime.
		if (MappedType != Pin.PinType)
		{
			continue;
		}
		if (Pin.PinType == EComposableCameraPinType::Struct && MappedStruct != Pin.StructType)
		{
			continue;
		}
		if (Pin.PinType == EComposableCameraPinType::Enum && MappedEnum != Pin.EnumType)
		{
			continue;
		}

		FComposableCameraNodePinBinding Binding;
		Binding.PinName = Pin.PinName;
		Binding.PinType = MappedType;
		Binding.StructType = MappedStruct;
		// Keep the backing property for every type. Auto-resolution needs it
		// only for complex dispatch, while in-place Modifier explicit pin reads
		// also use it for primitive property access without reflection.
		Binding.BackingProperty = *FoundProperty;
		Binding.FieldOffset = (*FoundProperty)->GetOffset_ForInternal();
		NewTable->InputBindings.Add(MoveTemp(Binding));
	}

	// 4. Publish under the lock. If a concurrent builder inserted first, prefer
	//    the earlier entry (deterministic; both tables describe the same class).
	{
		FScopeLock Lock(&GPinBindingCacheCS);
		if (const FPinBindingCacheEntry* Existing = GPinBindingCache.Find(ClassKey); Existing && Existing->MatchesLayout(Class))
		{
			return Existing->Table;
		}
		// Cold path only. Weak identity also prevents address reuse from aliasing a dead class.
		for (auto It = GPinBindingCache.CreateIterator(); It; ++It)
		{
			if (!It.Key().IsValid()) It.RemoveCurrent();
		}
		GPinBindingCache.Add(ClassKey, MoveTemp(NewEntry));
		if (Class && Class->HasAnyClassFlags(CLASS_Native))
		{
			CachedNativePinBindings = NewTable;
		}
		return NewTable;
	}
}

void UComposableCameraCameraNodeBase::SetCompiledPinSlices(
	TConstArrayView<FComposableCameraCompiledPinCopyOp> InPinCopyOps,
	TConstArrayView<FComposableCameraCompiledOutputPinSlot> InOutputPins)
{
	CompiledPinCopyOps = InPinCopyOps;
	CompiledOutputPins = InOutputPins;
	bHasCompiledPinSlices = true;
#if WITH_EDITORONLY_DATA
	const UClass* Cls = GetClass();
	CompiledClassChainLayoutHash = (Cls && !Cls->HasAnyClassFlags(CLASS_Native))
		? ComposableCameraSystem::Private::ComputeClassChainLayoutHash(Cls)
		: 0;
#endif
}

#if WITH_EDITORONLY_DATA
bool UComposableCameraCameraNodeBase::MatchesCompiledClassLayout() const
{
	const UClass* Cls = GetClass();
	if (!Cls || Cls->HasAnyClassFlags(CLASS_Native))
	{
		return true;
	}
	return ComposableCameraSystem::Private::ComputeClassChainLayoutHash(Cls) == CompiledClassChainLayoutHash;
}
#endif

void UComposableCameraCameraNodeBase::ResolveAllInputPins()
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_Node_ResolveAllInputPins);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Node_ResolveAllInputPins);

	if (!RuntimeDataBlock)
	{
		return;
	}

	const bool bUseCompiledFastPath = bHasCompiledPinSlices &&
#if WITH_EDITORONLY_DATA
		MatchesCompiledClassLayout() &&
#endif
#if WITH_EDITOR
		RuntimeDataBlock->HasUnmodifiedCompiledBindings();
#else
		(RuntimeDataBlock->CompiledBindingMapCount != INDEX_NONE);
#endif
	if (bUseCompiledFastPath)
	{
		if (CompiledPinCopyOps.IsEmpty())
		{
			return;
		}

		uint8* const NodeBase = reinterpret_cast<uint8*>(this);
		const int32 NodePropertiesSize = GetClass()->GetPropertiesSize();
		const uint8* const StorageData = RuntimeDataBlock->Storage.GetData();
		const int32 StorageSize = RuntimeDataBlock->Storage.Num();
		const bool bHasModifierOverrides = !ModifierOverrideFieldOffsets.IsEmpty();

		for (const FComposableCameraCompiledPinCopyOp& Op : CompiledPinCopyOps)
		{
			if (bHasModifierOverrides && ModifierOverrideFieldOffsets.Contains(Op.DestPropertyOffset))
			{
				continue;
			}
			const int32 RequiredDstBytes = Op.BackingProperty ? Op.BackingProperty->GetSize() : Op.ByteSize;
			if (Op.DestPropertyOffset < 0 || RequiredDstBytes <= 0
				|| NodePropertiesSize - Op.DestPropertyOffset < RequiredDstBytes)
			{
				continue;
			}

			void* const ValuePtr = NodeBase + Op.DestPropertyOffset;
			switch (Op.PinType)
			{
			case EComposableCameraPinType::Bool:
			{
				if (Op.SourceDataOffset >= 0 && StorageSize - Op.SourceDataOffset >= static_cast<int32>(sizeof(bool)))
				{
					uint8 RawByte = 0;
					FMemory::Memcpy(&RawByte, StorageData + Op.SourceDataOffset, sizeof(uint8));
					const bool bVal = (RawByte != 0);
					if (Op.bIsNativeBool)
					{
						*static_cast<bool*>(ValuePtr) = bVal;
					}
					else if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Op.BackingProperty))
					{
						BoolProp->SetPropertyValue(ValuePtr, bVal);
					}
				}
				break;
			}
			case EComposableCameraPinType::Actor:
			{
				AActor* V = RuntimeDataBlock->ReadValue<AActor*>(Op.SourceDataOffset);
				AssignObjectPropertyChecked(
					CastField<FObjectPropertyBase>(Op.BackingProperty),
					ValuePtr, V, TEXT("Actor"), Op.PinName);
				break;
			}
			case EComposableCameraPinType::Object:
			{
				UObject* V = RuntimeDataBlock->ReadValue<UObject*>(Op.SourceDataOffset);
				AssignObjectPropertyChecked(
					CastField<FObjectPropertyBase>(Op.BackingProperty),
					ValuePtr, V, TEXT("Object"), Op.PinName);
				break;
			}
			case EComposableCameraPinType::Enum:
			{
				if (Op.SourceDataOffset >= 0 && StorageSize - Op.SourceDataOffset >= static_cast<int32>(sizeof(int64)))
				{
					int64 V = 0;
					FMemory::Memcpy(&V, StorageData + Op.SourceDataOffset, sizeof(int64));
					switch (Op.EnumDestWidth)
					{
					case 1: *static_cast<uint8*>(ValuePtr) = static_cast<uint8>(V); break;
					case 2: *static_cast<int16*>(ValuePtr) = static_cast<int16>(V); break;
					case 4: *static_cast<int32*>(ValuePtr) = static_cast<int32>(V); break;
					case 8: *static_cast<int64*>(ValuePtr) = V; break;
					default: ComposableCameraSystem::Private::WriteEnumInt64ToProperty(Op.BackingProperty, ValuePtr, V); break;
					}
				}
				break;
			}
			case EComposableCameraPinType::Struct:
			{
				if (RuntimeDataBlock->IsStructSlotOffset(Op.SourceDataOffset))
				{
					const FStructProperty* StructProp = CastField<FStructProperty>(Op.BackingProperty);
					if (StructProp && StructProp->Struct)
					{
						if (const FInstancedStruct* Slot = RuntimeDataBlock->TryGetStructSlot(Op.SourceDataOffset, StructProp->Struct))
						{
							StructProp->Struct->CopyScriptStruct(ValuePtr, Slot->GetMemory());
						}
					}
				}
				else if (Op.SourceDataOffset >= 0 && Op.ByteSize > 0 && StorageSize - Op.SourceDataOffset >= Op.ByteSize)
				{
					FMemory::Memcpy(ValuePtr, StorageData + Op.SourceDataOffset, Op.ByteSize);
				}
				break;
			}
			default:
			{
				if (Op.SourceDataOffset >= 0 && Op.ByteSize > 0 && StorageSize - Op.SourceDataOffset >= Op.ByteSize)
				{
					FMemory::Memcpy(ValuePtr, StorageData + Op.SourceDataOffset, Op.ByteSize);
				}
				break;
			}
			}
		}
		return;
	}

	const auto TableOwner = GetOrBuildPinBindings();
	const FComposableCameraNodePinBindingTable& Table = TableOwner.Get();
	if (Table.InputBindings.Num() == 0)
	{
		return;
	}

	uint8* const NodeBase = reinterpret_cast<uint8*>(this);

	for (const FComposableCameraNodePinBinding& Binding : Table.InputBindings)
	{
		// A PCM modifier is the highest-priority authored layer. Its selected
		// fields must not be overwritten by an exposed parameter or graph wire
		// during this node's initialization or later TickNode prologues.
		if (ModifierOverrideFieldOffsets.Contains(Binding.FieldOffset))
		{
			continue;
		}

		void* const ValuePtr = NodeBase + Binding.FieldOffset;

		// Type-dispatch: read from the data block and write into the node's UPROPERTY.
		// Mirrors ApplySubobjectPinValues; keep the two switches in sync when
		// adding new pin types.
		switch (Binding.PinType)
		{
		case EComposableCameraPinType::Bool:
			{
				bool V = false;
				if (RuntimeDataBlock->TryResolveInputPin<bool>(RuntimeNodeIndex, Binding.PinName, V))
				{
					if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Binding.BackingProperty); BoolProp && !BoolProp->IsNativeBool())
					{
						BoolProp->SetPropertyValue(ValuePtr, V);
					}
					else
					{
						*static_cast<bool*>(ValuePtr) = V;
					}
				}
			}
			break;
		case EComposableCameraPinType::Int32:
			{ int32 V; if (RuntimeDataBlock->TryResolveInputPin<int32>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<int32*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Float:
			{ float V; if (RuntimeDataBlock->TryResolveInputPin<float>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<float*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Double:
			{ double V; if (RuntimeDataBlock->TryResolveInputPin<double>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<double*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector2D:
			{ FVector2D V; if (RuntimeDataBlock->TryResolveInputPin<FVector2D>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FVector2D*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector3D:
			{ FVector V; if (RuntimeDataBlock->TryResolveInputPin<FVector>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FVector*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector4:
			{ FVector4 V; if (RuntimeDataBlock->TryResolveInputPin<FVector4>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FVector4*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Rotator:
			{ FRotator V; if (RuntimeDataBlock->TryResolveInputPin<FRotator>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FRotator*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Transform:
			{ FTransform V; if (RuntimeDataBlock->TryResolveInputPin<FTransform>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FTransform*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Actor:
			{
				// Route through FObjectPropertyBase::SetObjectPropertyValue
				// instead of `*static_cast<AActor**>(ValuePtr) = V`. The field
				// is declared `TObjectPtr<AActor>` per project rule; the
				// TObjectPtr storage layout may differ from a raw `AActor*`
				// in some engine configurations, and the GC integrity-token
				// bookkeeping (UE_GC_TRACK_OBJ_AVAILABLE in dev builds)
				// updates from inside SetObjectPropertyValue. A raw cast
				// write skips both, producing false-positive GC warnings and
				// (in TObjectPtr-instrumented builds) the wrong stored bytes.
				//
				// AssignObjectPropertyChecked also verifies V satisfies the
				// FObjectProperty's PropertyClass constraint before writing
				//. Auto-resolve storage is class-erased to "Actor / Object",
				// so wrong-class deliveries (stale asset, BP wildcard) would
				// otherwise corrupt the typed field.
				AActor* V = nullptr;
				if (RuntimeDataBlock->TryResolveInputPin<AActor*>(RuntimeNodeIndex, Binding.PinName, V))
				{
					AssignObjectPropertyChecked(
						CastField<FObjectPropertyBase>(Binding.BackingProperty),
						ValuePtr, V, TEXT("Actor"), Binding.PinName);
				}
			}
			break;
		case EComposableCameraPinType::Object:
			{
				UObject* V = nullptr;
				if (RuntimeDataBlock->TryResolveInputPin<UObject*>(RuntimeNodeIndex, Binding.PinName, V))
				{
					AssignObjectPropertyChecked(
						CastField<FObjectPropertyBase>(Binding.BackingProperty),
						ValuePtr, V, TEXT("Object"), Binding.PinName);
				}
			}
			break;
		case EComposableCameraPinType::Name:
			{ FName V; if (RuntimeDataBlock->TryResolveInputPin<FName>(RuntimeNodeIndex, Binding.PinName, V)) { *static_cast<FName*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Enum:
			{
				// Data block always stores the normalized int64. Narrow-cast into
				// the actual backing FProperty's storage width via its numeric
				// property helper; supports both FEnumProperty (enum class) and
				// FByteProperty (TEnumAsByte).
				int64 V = 0;
				if (RuntimeDataBlock->TryResolveInputPin<int64>(RuntimeNodeIndex, Binding.PinName, V))
				{
					ComposableCameraSystem::Private::WriteEnumInt64ToProperty(Binding.BackingProperty, ValuePtr, V);
				}
			}
			break;
		case EComposableCameraPinType::Struct:
			{
				// Struct pins dispatch on the resolved source offset's storage
				// class. POD structs (where IsBytewiseSafeStruct accepts) live
				// in the byte-array Storage and Memcpy is correct; non-POD
				// structs (FString / TArray / object refs / delegates inside)
				// live in the typed FInstancedStruct slot pool and must use
				// CopyScriptStruct so embedded heap-owned members get a proper
				// per-property copy through their FProperty operator=.
				int32 Offset = INDEX_NONE;
				if (!RuntimeDataBlock->ResolveInputPinOffset(RuntimeNodeIndex, Binding.PinName, Offset))
				{
					break;
				}
				const FStructProperty* StructProp = CastField<FStructProperty>(Binding.BackingProperty);
				if (!StructProp || !StructProp->Struct)
				{
					break;
				}

				if (RuntimeDataBlock->IsStructSlotOffset(Offset))
				{
					// `TryGetStructSlot` over `GetStructSlotChecked`:
					// the offset comes from `ResolveInputPinOffset` /
					// the resolved pin source, which COULD be stale
					// across a runtime layout edit; a wrong offset
					// would otherwise hit Checked's fatal-error path
					// in Shipping (or a `check()`-strip out-of-bounds
					// read in old builds). Try-form fails-skip + the
					// silent no-op below is the same degradation the
					// templated `ReadValue<T>` path uses on shape
					// mismatch.
					if (const FInstancedStruct* Slot =
						RuntimeDataBlock->TryGetStructSlot(Offset, StructProp->Struct))
					{
						// CopyScriptStruct iterates the struct's properties and
						// invokes per-property operator= -- FString reuses its
						// existing allocator if capacity already fits, so the
						// per-frame steady state is no-alloc for stable values.
						// First-tick or grow events allocate once; documented
						// in TechDoc.md Section 7.2 alloc characteristic.
						StructProp->Struct->CopyScriptStruct(ValuePtr, Slot->GetMemory());
					}
				}
				else
				{
					// POD struct: byte-storage path.
					const int32 Size = StructProp->Struct->GetStructureSize();
					const auto* Shape = RuntimeDataBlock->SlotShapes.Find(Offset);
					if (Shape && Shape->PinType == EComposableCameraPinType::Struct
						&& Shape->StructType == StructProp->Struct && Shape->Size == Size
						&& Size > 0
						&& Offset >= 0
						&& Offset + Size <= RuntimeDataBlock->Storage.Num())
					{
						FMemory::Memcpy(ValuePtr, RuntimeDataBlock->Storage.GetData() + Offset, Size);
					}
				}
			}
			break;
		case EComposableCameraPinType::Delegate:
			// Delegates are not POD. They bypass the data block entirely and are
			// written directly into the node's UPROPERTY at activation time via
			// ApplyDelegateBindings. Nothing to resolve per-frame here.
			break;
		}
	}
}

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

bool UComposableCameraCameraNodeBase::FindInputPinForModifierProperty(
	const FProperty* Property,
	FComposableCameraNodePinDeclaration& OutPin) const
{
	if (!Property)
	{
		return false;
	}

	TArray<FComposableCameraNodePinDeclaration> Pins;
	GatherAllPinDeclarations(Pins);
	for (const FComposableCameraNodePinDeclaration& Pin : Pins)
	{
		if (Pin.Direction == EComposableCameraPinDirection::Input
			&& Pin.PinName == Property->GetFName())
		{
			OutPin = Pin;
			return true;
		}
	}
	return false;
}

bool UComposableCameraCameraNodeBase::TryCopyUnderlyingInputPinToProperty(
	const FComposableCameraNodePinDeclaration& Pin,
	const FProperty* Property,
	UObject* Destination) const
{
	if (!RuntimeDataBlock || !Property || !Destination)
	{
		return false;
	}

	void* const ValuePtr = Property->ContainerPtrToValuePtr<void>(Destination);
	switch (Pin.PinType)
	{
	case EComposableCameraPinType::Bool:
	{
		bool Value = false;
		if (!RuntimeDataBlock->TryResolveInputPin<bool>(RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		if (const FBoolProperty* BoolProperty = CastField<FBoolProperty>(Property))
		{
			BoolProperty->SetPropertyValue(ValuePtr, Value);
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Int32:
	{
		int32 Value = 0;
		if (!RuntimeDataBlock->TryResolveInputPin<int32>(RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		if (const FIntProperty* IntProperty = CastField<FIntProperty>(Property))
		{
			IntProperty->SetPropertyValue(ValuePtr, Value);
			return true;
		}
		ComposableCameraSystem::Private::WriteEnumInt64ToProperty(Property, ValuePtr, Value);
		return Property->IsA<FEnumProperty>() || Property->IsA<FByteProperty>();
	}
	case EComposableCameraPinType::Float:
	{
		float Value = 0.f;
		if (const FFloatProperty* FloatProperty = CastField<FFloatProperty>(Property);
			FloatProperty
			&& RuntimeDataBlock->TryResolveInputPin<float>(
				RuntimeNodeIndex, Pin.PinName, Value))
		{
			FloatProperty->SetPropertyValue(ValuePtr, Value);
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Double:
	{
		double Value = 0.0;
		if (const FDoubleProperty* DoubleProperty = CastField<FDoubleProperty>(Property);
			DoubleProperty
			&& RuntimeDataBlock->TryResolveInputPin<double>(
				RuntimeNodeIndex, Pin.PinName, Value))
		{
			DoubleProperty->SetPropertyValue(ValuePtr, Value);
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Vector2D:
	{
		FVector2D Value = FVector2D::ZeroVector;
		if (RuntimeDataBlock->TryResolveInputPin<FVector2D>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			*static_cast<FVector2D*>(ValuePtr) = Value;
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Vector3D:
	{
		FVector Value = FVector::ZeroVector;
		if (RuntimeDataBlock->TryResolveInputPin<FVector>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			*static_cast<FVector*>(ValuePtr) = Value;
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Vector4:
	{
		FVector4 Value = FVector4(0.f, 0.f, 0.f, 0.f);
		if (RuntimeDataBlock->TryResolveInputPin<FVector4>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			*static_cast<FVector4*>(ValuePtr) = Value;
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Rotator:
	{
		FRotator Value = FRotator::ZeroRotator;
		if (RuntimeDataBlock->TryResolveInputPin<FRotator>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			*static_cast<FRotator*>(ValuePtr) = Value;
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Transform:
	{
		FTransform Value = FTransform::Identity;
		if (RuntimeDataBlock->TryResolveInputPin<FTransform>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			*static_cast<FTransform*>(ValuePtr) = Value;
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Actor:
	{
		AActor* Value = nullptr;
		if (!RuntimeDataBlock->TryResolveInputPin<AActor*>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		AssignObjectPropertyChecked(
			CastField<FObjectPropertyBase>(Property),
			ValuePtr, Value, TEXT("Modifier Actor"), Pin.PinName);
		return true;
	}
	case EComposableCameraPinType::Object:
	{
		UObject* Value = nullptr;
		if (!RuntimeDataBlock->TryResolveInputPin<UObject*>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		AssignObjectPropertyChecked(
			CastField<FObjectPropertyBase>(Property),
			ValuePtr, Value, TEXT("Modifier Object"), Pin.PinName);
		return true;
	}
	case EComposableCameraPinType::Name:
	{
		FName Value = NAME_None;
		if (const FNameProperty* NameProperty = CastField<FNameProperty>(Property);
			NameProperty
			&& RuntimeDataBlock->TryResolveInputPin<FName>(
				RuntimeNodeIndex, Pin.PinName, Value))
		{
			NameProperty->SetPropertyValue(ValuePtr, Value);
			return true;
		}
		return false;
	}
	case EComposableCameraPinType::Enum:
	{
		int64 Value = 0;
		if (!RuntimeDataBlock->TryResolveInputPin<int64>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		ComposableCameraSystem::Private::WriteEnumInt64ToProperty(Property, ValuePtr, Value);
		return Property->IsA<FEnumProperty>() || Property->IsA<FByteProperty>();
	}
	case EComposableCameraPinType::Struct:
	{
		const FStructProperty* StructProperty = CastField<FStructProperty>(Property);
		if (!StructProperty || StructProperty->Struct != Pin.StructType)
		{
			return false;
		}

		int32 Offset = INDEX_NONE;
		if (!RuntimeDataBlock->ResolveInputPinOffset(RuntimeNodeIndex, Pin.PinName, Offset))
		{
			return false;
		}
		if (RuntimeDataBlock->IsStructSlotOffset(Offset))
		{
			if (const FInstancedStruct* Slot =
				RuntimeDataBlock->TryGetStructSlot(Offset, StructProperty->Struct))
			{
				StructProperty->Struct->CopyScriptStruct(ValuePtr, Slot->GetMemory());
				return true;
			}
			return false;
		}

		const int32 Size = StructProperty->Struct->GetStructureSize();
		const auto* Shape = RuntimeDataBlock->SlotShapes.Find(Offset);
		if (!Shape || Shape->PinType != EComposableCameraPinType::Struct
			|| Shape->StructType != StructProperty->Struct || Shape->Size != Size
			|| Size <= 0 || Offset < 0 || Offset + Size > RuntimeDataBlock->Storage.Num())
		{
			return false;
		}
		FMemory::Memcpy(ValuePtr, RuntimeDataBlock->Storage.GetData() + Offset, Size);
		return true;
	}
	case EComposableCameraPinType::Delegate:
	default:
		return false;
	}
}

// --- Subobject Pin Helpers ----------------------------------------------

void UComposableCameraCameraNodeBase::DeclareSubobjectPins(
	FName SubobjectPropertyName,
	const UObject* Subobject,
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	if (!Subobject)
	{
		return;
	}

	const FString SubobjectPrefix = SubobjectPropertyName.ToString() + TEXT(".");
	const FText SubobjectDisplayName = FText::FromString(
		FName::NameToDisplayString(SubobjectPropertyName.ToString(), /*bIsBool=*/ false));

	for (TFieldIterator<FProperty> PropIt(Subobject->GetClass()); PropIt; ++PropIt)
	{
		const FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}

#if WITH_METADATA
		// Opt-out: subobject authors can tag properties with NoPinExposure.
		if (Property->HasMetaData(TEXT("NoPinExposure")))
		{
			continue;
		}
#endif

		EComposableCameraPinType PinType;
		UScriptStruct* StructType = nullptr;
		UEnum* EnumType = nullptr;
		if (!TryMapPropertyToPinType(Property, PinType, StructType, EnumType))
		{
			continue;
		}

		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = FName(*(SubobjectPrefix + Property->GetName()));
		PinDecl.DisplayName = FText::Format(
			NSLOCTEXT("ComposableCameraSystem", "SubobjectPinDisplayFmt", "{0} > {1}"),
			SubobjectDisplayName,
#if WITH_METADATA
			Property->GetDisplayNameText());
#else
			FText::FromString(FName::NameToDisplayString(Property->GetName(), false)));
#endif
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = PinType;
		PinDecl.StructType = StructType;
		PinDecl.EnumType = EnumType;
#if WITH_METADATA
		PinDecl.Tooltip = Property->GetToolTipText();
#else
		PinDecl.Tooltip = FText::GetEmpty();
#endif

		// Serialize the current property value as the default string.
		FString ValueString;
		Property->ExportTextItem_Direct(ValueString, Property->ContainerPtrToValuePtr<void>(Subobject), nullptr, nullptr, PPF_None);
		PinDecl.DefaultValueString = MoveTemp(ValueString);

		OutPins.Add(MoveTemp(PinDecl));
	}
}

void UComposableCameraCameraNodeBase::ApplySubobjectPinValues(
	FName SubobjectPropertyName,
	UObject* Subobject)
{
	if (!Subobject || !RuntimeDataBlock)
	{
		return;
	}

	const FString SubobjectPrefix = SubobjectPropertyName.ToString() + TEXT(".");

	for (TFieldIterator<FProperty> PropIt(Subobject->GetClass()); PropIt; ++PropIt)
	{
		FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}

#if WITH_METADATA
		if (Property->HasMetaData(TEXT("NoPinExposure")))
		{
			continue;
		}
#endif

		EComposableCameraPinType PinType;
		UScriptStruct* StructType = nullptr;
		UEnum* EnumType = nullptr;
		if (!TryMapPropertyToPinType(Property, PinType, StructType, EnumType))
		{
			continue;
		}

		const FName CompoundPinName(*(SubobjectPrefix + Property->GetName()));
		void* ValuePtr = Property->ContainerPtrToValuePtr<void>(Subobject);

		// Type-dispatch: read from the data block and write into the subobject property.
		switch (PinType)
		{
		case EComposableCameraPinType::Bool:
			{ bool V; if (RuntimeDataBlock->TryResolveInputPin<bool>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<bool*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Int32:
			{ int32 V; if (RuntimeDataBlock->TryResolveInputPin<int32>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<int32*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Float:
			{ float V; if (RuntimeDataBlock->TryResolveInputPin<float>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<float*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Double:
			{ double V; if (RuntimeDataBlock->TryResolveInputPin<double>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<double*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector2D:
			{ FVector2D V; if (RuntimeDataBlock->TryResolveInputPin<FVector2D>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FVector2D*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector3D:
			{ FVector V; if (RuntimeDataBlock->TryResolveInputPin<FVector>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FVector*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Vector4:
			{ FVector4 V; if (RuntimeDataBlock->TryResolveInputPin<FVector4>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FVector4*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Rotator:
			{ FRotator V; if (RuntimeDataBlock->TryResolveInputPin<FRotator>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FRotator*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Transform:
			{ FTransform V; if (RuntimeDataBlock->TryResolveInputPin<FTransform>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FTransform*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Actor:
			{
				AActor* V = nullptr;
				if (RuntimeDataBlock->TryResolveInputPin<AActor*>(RuntimeNodeIndex, CompoundPinName, V))
				{
					// Route through AssignObjectPropertyChecked for
					// TObjectPtr-storage / GC-token correctness AND class
					// constraint verification. See the matching comment in
					// the top-level ResolveAllInputPins switch above.
					// Property is the iterator's current FProperty (we're
					// walking subobject members) so the typed accessor is
					// already in hand.
					AssignObjectPropertyChecked(
						CastField<FObjectPropertyBase>(Property),
						ValuePtr, V, TEXT("Subobject Actor"), CompoundPinName);
				}
			}
			break;
		case EComposableCameraPinType::Object:
			{
				UObject* V = nullptr;
				if (RuntimeDataBlock->TryResolveInputPin<UObject*>(RuntimeNodeIndex, CompoundPinName, V))
				{
					AssignObjectPropertyChecked(
						CastField<FObjectPropertyBase>(Property),
						ValuePtr, V, TEXT("Subobject Object"), CompoundPinName);
				}
			}
			break;
		case EComposableCameraPinType::Name:
			{ FName V; if (RuntimeDataBlock->TryResolveInputPin<FName>(RuntimeNodeIndex, CompoundPinName, V)) { *static_cast<FName*>(ValuePtr) = V; } }
			break;
		case EComposableCameraPinType::Enum:
			{
				// Mirrors ResolveAllInputPins: read the normalized int64 from the
				// data block and narrow-cast into the subobject property's actual
				// underlying width. Property is known here (we're iterating), so
				// we pass it directly to the narrow-cast helper.
				int64 V = 0;
				if (RuntimeDataBlock->TryResolveInputPin<int64>(RuntimeNodeIndex, CompoundPinName, V))
				{
					ComposableCameraSystem::Private::WriteEnumInt64ToProperty(Property, ValuePtr, V);
				}
			}
			break;
		case EComposableCameraPinType::Struct:
			{
				// Struct subobject pins follow the same POD-vs-typed dispatch
				// as the top-level auto-resolve loop above. The Property here
				// is the subobject's struct field (we're iterating subobject
				// properties), so its FStructProperty drives CopyScriptStruct.
				int32 Offset = INDEX_NONE;
				if (!RuntimeDataBlock->ResolveInputPinOffset(RuntimeNodeIndex, CompoundPinName, Offset))
				{
					break;
				}
				const FStructProperty* StructProp = CastField<FStructProperty>(Property);
				if (!StructProp || !StructProp->Struct)
				{
					break;
				}

				if (RuntimeDataBlock->IsStructSlotOffset(Offset))
				{
					// Try-form fails-skip on stale layout. See the
					// matching call site above for rationale.
					if (const FInstancedStruct* Slot =
						RuntimeDataBlock->TryGetStructSlot(Offset, StructProp->Struct))
					{
						StructProp->Struct->CopyScriptStruct(ValuePtr, Slot->GetMemory());
					}
				}
				else
				{
					const int32 Size = StructProp->Struct->GetStructureSize();
					const auto* Shape = RuntimeDataBlock->SlotShapes.Find(Offset);
					if (Shape && Shape->PinType == EComposableCameraPinType::Struct
						&& Shape->StructType == StructProp->Struct && Shape->Size == Size
						&& Size > 0
						&& Offset >= 0
						&& Offset + Size <= RuntimeDataBlock->Storage.Num())
					{
						FMemory::Memcpy(ValuePtr, RuntimeDataBlock->Storage.GetData() + Offset, Size);
					}
				}
			}
			break;
		case EComposableCameraPinType::Delegate:
			// Delegates are not POD. They bypass the data block entirely and are
			// written directly into the node's UPROPERTY at activation time via
			// ApplyDelegateBindings. Nothing to resolve per-frame here.
			break;
		}
	}
}

// --- Blueprint-callable Pin Value Accessors -----------------------------

bool UComposableCameraCameraNodeBase::GetInputPinValueBool(FName PinName) const
{
	return GetInputPinValue<bool>(PinName);
}

int32 UComposableCameraCameraNodeBase::GetInputPinValueInt32(FName PinName) const
{
	return GetInputPinValue<int32>(PinName);
}

float UComposableCameraCameraNodeBase::GetInputPinValueFloat(FName PinName) const
{
	return GetInputPinValue<float>(PinName);
}

double UComposableCameraCameraNodeBase::GetInputPinValueDouble(FName PinName) const
{
	return GetInputPinValue<double>(PinName);
}

FVector UComposableCameraCameraNodeBase::GetInputPinValueVector(FName PinName) const
{
	return GetInputPinValue<FVector>(PinName);
}

FRotator UComposableCameraCameraNodeBase::GetInputPinValueRotator(FName PinName) const
{
	return GetInputPinValue<FRotator>(PinName);
}

FTransform UComposableCameraCameraNodeBase::GetInputPinValueTransform(FName PinName) const
{
	return GetInputPinValue<FTransform>(PinName);
}

AActor* UComposableCameraCameraNodeBase::GetInputPinValueActor(FName PinName) const
{
	return GetInputPinValue<AActor*>(PinName);
}

FName UComposableCameraCameraNodeBase::GetInputPinValueName(FName PinName) const
{
	return GetInputPinValue<FName>(PinName);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueBool(FName PinName, bool Value)
{
	SetOutputPinValue<bool>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueInt32(FName PinName, int32 Value)
{
	SetOutputPinValue<int32>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueFloat(FName PinName, float Value)
{
	SetOutputPinValue<float>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueDouble(FName PinName, double Value)
{
	SetOutputPinValue<double>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueVector(FName PinName, FVector Value)
{
	SetOutputPinValue<FVector>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueRotator(FName PinName, FRotator Value)
{
	SetOutputPinValue<FRotator>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueTransform(FName PinName, FTransform Value)
{
	SetOutputPinValue<FTransform>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueActor(FName PinName, AActor* Value)
{
	SetOutputPinValue<AActor*>(PinName, Value);
}

void UComposableCameraCameraNodeBase::SetOutputPinValueName(FName PinName, FName Value)
{
	SetOutputPinValue<FName>(PinName, Value);
}

// --- Blueprint-callable Internal Variable Accessors ---------------------

float UComposableCameraCameraNodeBase::GetInternalVariableFloat(FName VariableName) const
{
	return GetInternalVariable<float>(VariableName);
}

FVector UComposableCameraCameraNodeBase::GetInternalVariableVector(FName VariableName) const
{
	return GetInternalVariable<FVector>(VariableName);
}

FName UComposableCameraCameraNodeBase::GetInternalVariableName(FName VariableName) const
{
	return GetInternalVariable<FName>(VariableName);
}

void UComposableCameraCameraNodeBase::SetInternalVariableFloat(FName VariableName, float Value)
{
	SetInternalVariable<float>(VariableName, Value);
}

void UComposableCameraCameraNodeBase::SetInternalVariableVector(FName VariableName, FVector Value)
{
	SetInternalVariable<FVector>(VariableName, Value);
}

void UComposableCameraCameraNodeBase::SetInternalVariableName(FName VariableName, FName Value)
{
	SetInternalVariable<FName>(VariableName, Value);
}

// --- Enum CustomThunk Helpers ------------------------------------------
//
// Shared plumbing for the four inline DECLARE_FUNCTION thunks in the header
// (GetInputPinValueEnum / SetOutputPinValueEnum / GetInternalVariableEnum /
// SetInternalVariableEnum). The thunks each step a wildcard FProperty off the
// script stack and must normalize to/from the data block's canonical int64
// representation without caring whether the caller's property is FEnumProperty
// (enum class, underlying width uint8/int32/int64) or FByteProperty
// (TEnumAsByte, always uint8). Mirrors the enum branch of SetParameterBlockValue
// in ComposableCameraBlueprintLibrary.h.

bool UComposableCameraCameraNodeBase::ReadBPEnumPropertyAsInt64(const FProperty* ValueProperty, const void* ValuePtr, int64& OutValue) const
{
	if (!ValueProperty || !ValuePtr)
	{
		return false;
	}
	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(ValueProperty))
	{
		if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
		{
			OutValue = Underlying->GetSignedIntPropertyValue(ValuePtr);
			return true;
		}
		return false;
	}
	if (const FByteProperty* ByteProp = CastField<FByteProperty>(ValueProperty))
	{
		if (ByteProp->GetIntPropertyEnum() != nullptr)
		{
			OutValue = ByteProp->GetSignedIntPropertyValue(ValuePtr);
			return true;
		}
	}
	return false;
}

void UComposableCameraCameraNodeBase::WriteEnumInt64ToBPProperty(const FProperty* OutValueProperty, void* OutValuePtr, int64 Value) const
{
	// Delegate to the private-namespace helper that the ResolveAllInputPins /
	// ApplySubobjectPinValues branches already use, so the narrow-cast logic
	// lives in exactly one place.
	ComposableCameraSystem::Private::WriteEnumInt64ToProperty(OutValueProperty, OutValuePtr, Value);
}
