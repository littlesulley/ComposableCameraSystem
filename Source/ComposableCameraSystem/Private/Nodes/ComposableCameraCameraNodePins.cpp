// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCameraNodeBase.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Misc/ScopeExit.h"
#include "UObject/FieldPath.h"
#include "UObject/FieldPathProperty.h"
#include "UObject/Script.h"
#include "UObject/ScriptInterface.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/Stack.h"
#include "UObject/StructOnScope.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"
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
}

namespace ComposableCameraSystem::Private
{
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

void UComposableCameraCameraNodeBase::GatherAllPinDeclarations(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Step 1: subclass-declared pins (virtual chain).
	GetPinDeclarations(OutPins);

	// Step 2: auto-discover Instance Editable Blueprint variables on BP node subclasses.
	AutoDeclareBlueprintPropertyPins(OutPins);

	// Step 3: auto-discover Instanced subobject pins.
	AutoDeclareSubobjectPins(OutPins);
}

void UComposableCameraCameraNodeBase::AutoDeclareBlueprintPropertyPins(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	const UClass* NodeClass = GetClass();
	if (!NodeClass || NodeClass->HasAnyClassFlags(CLASS_Native))
	{
		return;
	}

	TSet<FName> AlreadyDeclared;
	AlreadyDeclared.Reserve(OutPins.Num());
	for (const FComposableCameraNodePinDeclaration& Existing : OutPins)
	{
		AlreadyDeclared.Add(Existing.PinName);
	}

	for (TFieldIterator<FProperty> PropIt(NodeClass); PropIt; ++PropIt)
	{
		const FProperty* Property = *PropIt;
		if (!Property)
		{
			continue;
		}

		// Only variables authored on non-native Blueprint classes qualify as implicit BP pins.
		const UClass* OwnerClass = Property->GetOwnerClass();
		if (!OwnerClass || OwnerClass->HasAnyClassFlags(CLASS_Native))
		{
			continue;
		}

		// Require "Instance Editable" (CPF_Edit without CPF_DisableEditOnInstance) and skip read-only/transient/instanced internals.
		if (!Property->HasAnyPropertyFlags(CPF_Edit)
			|| Property->HasAnyPropertyFlags(CPF_DisableEditOnInstance | CPF_EditConst | CPF_Transient | CPF_InstancedReference))
		{
			continue;
		}

#if WITH_METADATA
		if (Property->HasMetaData(TEXT("NoPinExposure")))
		{
			continue;
		}
#endif

		const FName PropName = Property->GetFName();
		if (AlreadyDeclared.Contains(PropName))
		{
			continue;
		}

		EComposableCameraPinType PinType;
		UScriptStruct* StructType = nullptr;
		UEnum* EnumType = nullptr;
		UFunction* SignatureFunction = nullptr;
		if (!TryMapPropertyToPinType(Property, PinType, StructType, EnumType, &SignatureFunction))
		{
			continue;
		}

		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = PropName;
#if WITH_METADATA
		PinDecl.DisplayName = Property->GetDisplayNameText();
		PinDecl.Tooltip = Property->GetToolTipText();
#else
		PinDecl.DisplayName = FText::FromString(FName::NameToDisplayString(Property->GetName(), Property->IsA<FBoolProperty>()));
		PinDecl.Tooltip = FText::GetEmpty();
#endif
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = PinType;
		PinDecl.StructType = StructType;
		PinDecl.EnumType = EnumType;
		PinDecl.SignatureFunction = SignatureFunction;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = true;

		if (PinType != EComposableCameraPinType::Delegate)
		{
			FString ValueString;
			Property->ExportTextItem_Direct(
				ValueString,
				Property->ContainerPtrToValuePtr<void>(this),
				nullptr,
				nullptr,
				PPF_None);
			PinDecl.DefaultValueString = MoveTemp(ValueString);
		}

		AlreadyDeclared.Add(PropName);
		OutPins.Add(MoveTemp(PinDecl));
	}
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

		if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
		{
			if (!Property->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				continue;
			}
			const UObject* Subobject = ObjProp->GetObjectPropertyValue(
				ObjProp->ContainerPtrToValuePtr<void>(this));
			DeclareSubobjectPins(Property->GetFName(), Subobject, OutPins);
			continue;
		}

		if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
		{
			if (!Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference) || !StructProp->Struct)
			{
				continue;
			}
			const void* StructMemory = StructProp->ContainerPtrToValuePtr<void>(this);
			const FString StructPrefix = Property->GetName() + TEXT(".");
			for (TFieldIterator<FProperty> InnerIt(StructProp->Struct); InnerIt; ++InnerIt)
			{
				const FProperty* InnerProp = *InnerIt;
				if (!InnerProp || !InnerProp->HasAnyPropertyFlags(CPF_Edit)
					|| !InnerProp->HasAnyPropertyFlags(CPF_InstancedReference))
				{
					continue;
				}
				if (const FObjectPropertyBase* InnerObjProp = CastField<FObjectPropertyBase>(InnerProp))
				{
					const UObject* Subobject = InnerObjProp->GetObjectPropertyValue(
						InnerObjProp->ContainerPtrToValuePtr<void>(StructMemory));
					DeclareSubobjectPins(FName(*(StructPrefix + InnerProp->GetName())), Subobject, OutPins);
				}
			}
		}
	}
}

void UComposableCameraCameraNodeBase::AutoApplySubobjectPinValues()
{
#if WITH_EDITORONLY_DATA
	if (!InPlaceModifierPinOverrides.IsEmpty()
		&& ComputeClassChainLayoutHash(GetClass()) != InPlaceModifierLayoutHash)
	{
		RevalidateInPlaceModifierOverrides();
	}
#endif
	CachedActiveSubobjectPinBindings.Reset();
#if WITH_EDITORONLY_DATA
	CachedSubobjectBindingsOwnerLayoutHash = ComputeClassChainLayoutHash(GetClass());
#endif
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
#if WITH_EDITOR
		// The whole trial subobject owns its edited children during cache refresh.
		if (bLiveEditValuesApplied && HasLiveEditProperty(Property->GetFName())) continue;
#endif
		const int32 TopOffset = Property->GetOffset_ForInternal();
		if (ModifierOverrideFieldOffsets.Contains(TopOffset))
		{
			continue;
		}

		if (FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
		{
			if (!Property->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				continue;
			}
			UObject* Subobject = ObjProp->GetObjectPropertyValue(
				ObjProp->ContainerPtrToValuePtr<void>(this));
			ApplySubobjectPinValuesAndCache(Property->GetFName(), Property->GetFName(), TopOffset, Subobject);
			continue;
		}

		if (FStructProperty* StructProp = CastField<FStructProperty>(Property))
		{
			if (!Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference) || !StructProp->Struct)
			{
				continue;
			}
			void* StructMemory = StructProp->ContainerPtrToValuePtr<void>(this);
			const FString StructPrefix = Property->GetName() + TEXT(".");
			for (TFieldIterator<FProperty> InnerIt(StructProp->Struct); InnerIt; ++InnerIt)
			{
				FProperty* InnerProp = *InnerIt;
				if (!InnerProp || !InnerProp->HasAnyPropertyFlags(CPF_Edit)
					|| !InnerProp->HasAnyPropertyFlags(CPF_InstancedReference))
				{
					continue;
				}
				if (FObjectPropertyBase* InnerObjProp = CastField<FObjectPropertyBase>(InnerProp))
				{
					UObject* Subobject = InnerObjProp->GetObjectPropertyValue(
						InnerObjProp->ContainerPtrToValuePtr<void>(StructMemory));
					ApplySubobjectPinValuesAndCache(
						FName(*(StructPrefix + InnerProp->GetName())),
						Property->GetFName(),
						TopOffset,
						Subobject);
				}
			}
		}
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
	CDO->AutoDeclareBlueprintPropertyPins(Pins);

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
	TConstArrayView<FComposableCameraCompiledOutputPinSlot> InOutputPins,
	TSharedPtr<const FComposableCameraCompiledLayout> InCompiledLayoutOwner,
	uint64 InCompiledClassChainLayoutHash)
{
	if (!InCompiledLayoutOwner.IsValid())
	{
		ClearCompiledPinSlices();
		return;
	}
	CompiledPinLayoutOwner = MoveTemp(InCompiledLayoutOwner);
	CompiledPinCopyOps = InPinCopyOps;
	CompiledOutputPins = InOutputPins;
	bHasCompiledPinSlices = true;
#if WITH_EDITORONLY_DATA
	CompiledClassChainLayoutHash = InCompiledClassChainLayoutHash;
#else
	(void)InCompiledClassChainLayoutHash;
#endif
}

#if WITH_EDITORONLY_DATA
bool UComposableCameraCameraNodeBase::MatchesCompiledClassLayout() const
{
	const UClass* Cls = GetClass();
	return Cls != nullptr && ComputeClassChainLayoutHash(Cls) == CompiledClassChainLayoutHash;
}
#endif

DECLARE_CYCLE_STAT(TEXT("Node ResolveAllInputPins"), STAT_CCS_Node_ResolveAllInputPins, STATGROUP_CCS);

void UComposableCameraCameraNodeBase::ResolveAllInputPins()
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_Node_ResolveAllInputPins);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Node_ResolveAllInputPins);

	if (!RuntimeDataBlock)
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	if (!InPlaceModifierPinOverrides.IsEmpty()
		&& ComputeClassChainLayoutHash(GetClass()) != InPlaceModifierLayoutHash)
	{
		RevalidateInPlaceModifierOverrides();
	}
#endif

	const bool bUseCompiledFastPath = bHasCompiledPinSlices
		&& CompiledPinLayoutOwner.IsValid()
		&& (!OwningEvaluator || OwningEvaluator->CompiledLayout.Get() == CompiledPinLayoutOwner.Get())
#if WITH_EDITORONLY_DATA
		&& MatchesCompiledClassLayout()
#endif
#if WITH_EDITOR
		&& RuntimeDataBlock->HasUnmodifiedCompiledBindings();
#else
		&& (RuntimeDataBlock->CompiledBindingMapCount != INDEX_NONE);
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
				else
				{
					const FStructProperty* StructProp = CastField<FStructProperty>(Op.BackingProperty);
					const UScriptStruct* DestStruct = StructProp ? StructProp->Struct.Get() : nullptr;
					const auto* Shape = RuntimeDataBlock->SlotShapes.Find(Op.SourceDataOffset);
					if (DestStruct
						&& IsBytewiseSafeStruct(DestStruct)
						&& Op.ByteSize > 0
						&& DestStruct->GetStructureSize() == Op.ByteSize
						&& Op.SourceDataOffset >= 0
						&& StorageSize - Op.SourceDataOffset >= Op.ByteSize
						&& Shape
						&& Shape->PinType == EComposableCameraPinType::Struct
						&& Shape->StructType == DestStruct
						&& Shape->Size == Op.ByteSize)
					{
						FMemory::Memcpy(ValuePtr, StorageData + Op.SourceDataOffset, Op.ByteSize);
					}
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
					if (IsBytewiseSafeStruct(StructProp->Struct)
						&& Shape && Shape->PinType == EComposableCameraPinType::Struct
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


bool UComposableCameraCameraNodeBase::FindInputPinForModifierProperty(
	const FProperty* Property,
	FComposableCameraNodePinDeclaration& OutPin) const
{
	if (!Property)
	{
		return false;
	}

	EComposableCameraPinType MappedType = EComposableCameraPinType::Float;
	UScriptStruct* MappedStruct = nullptr;
	UEnum* MappedEnum = nullptr;
	if (!TryMapPropertyToPinType(Property, MappedType, MappedStruct, MappedEnum))
	{
		return false;
	}

	TArray<FComposableCameraNodePinDeclaration> Pins;
	GatherAllPinDeclarations(Pins);
	for (const FComposableCameraNodePinDeclaration& Pin : Pins)
	{
		if (Pin.Direction == EComposableCameraPinDirection::Input
			&& Pin.PinName == Property->GetFName()
			&& Pin.PinType == MappedType
			&& (Pin.PinType != EComposableCameraPinType::Struct || Pin.StructType == MappedStruct)
			&& (Pin.PinType != EComposableCameraPinType::Enum || Pin.EnumType == MappedEnum))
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
	const UClass* OwnerClass = Property ? Property->GetOwnerClass() : nullptr;
	if (!RuntimeDataBlock || !Property || !Destination
		|| !OwnerClass || !Destination->IsA(OwnerClass)
		|| !Property->IsInContainer(Destination->GetClass()))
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
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		if (!StructProp || StructProp->Struct != TBaseStructure<FVector2D>::Get()
			|| StructProp->GetSize() != static_cast<int32>(sizeof(FVector2D)))
		{
			return false;
		}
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
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		if (!StructProp || StructProp->Struct != TBaseStructure<FVector>::Get()
			|| StructProp->GetSize() != static_cast<int32>(sizeof(FVector)))
		{
			return false;
		}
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
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		if (!StructProp || StructProp->Struct != TBaseStructure<FVector4>::Get()
			|| StructProp->GetSize() != static_cast<int32>(sizeof(FVector4)))
		{
			return false;
		}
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
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		if (!StructProp || StructProp->Struct != TBaseStructure<FRotator>::Get()
			|| StructProp->GetSize() != static_cast<int32>(sizeof(FRotator)))
		{
			return false;
		}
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
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		if (!StructProp || StructProp->Struct != TBaseStructure<FTransform>::Get()
			|| StructProp->GetSize() != static_cast<int32>(sizeof(FTransform)))
		{
			return false;
		}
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
		const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property);
		if (!ObjProp)
		{
			return false;
		}
		AActor* Value = nullptr;
		if (!RuntimeDataBlock->TryResolveInputPin<AActor*>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		AssignObjectPropertyChecked(
			ObjProp,
			ValuePtr, Value, TEXT("Modifier Actor"), Pin.PinName);
		return true;
	}
	case EComposableCameraPinType::Object:
	{
		const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property);
		if (!ObjProp)
		{
			return false;
		}
		UObject* Value = nullptr;
		if (!RuntimeDataBlock->TryResolveInputPin<UObject*>(
			RuntimeNodeIndex, Pin.PinName, Value))
		{
			return false;
		}
		AssignObjectPropertyChecked(
			ObjProp,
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
		if (!IsBytewiseSafeStruct(StructProperty->Struct)
			|| StructProperty->GetSize() != Size
			|| !Shape || Shape->PinType != EComposableCameraPinType::Struct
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
	ApplySubobjectPinValuesAndCache(SubobjectPropertyName, SubobjectPropertyName, INDEX_NONE, Subobject);
}

void UComposableCameraCameraNodeBase::ApplySubobjectPinValuesAndCache(
	FName SubobjectPropertyName,
	FName TopLevelPropertyName,
	int32 TopLevelPropertyOffset,
	UObject* Subobject)
{
	if (!Subobject || !RuntimeDataBlock)
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	if (CachedSubobjectBindingsOwnerLayoutHash == 0)
	{
		CachedSubobjectBindingsOwnerLayoutHash = ComputeClassChainLayoutHash(GetClass());
	}
	const uint64 SubobjectClassHash = ComputeClassChainLayoutHash(Subobject->GetClass());
#endif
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
		int32 ResolvedOffset = INDEX_NONE;
		if (!RuntimeDataBlock->ResolveInputPinOffset(RuntimeNodeIndex, CompoundPinName, ResolvedOffset))
		{
			continue;
		}

		FCachedSubobjectPinBinding& Cached = CachedActiveSubobjectPinBindings.AddDefaulted_GetRef();
		Cached.Subobject = Subobject;
		Cached.Property = Property;
		Cached.TopLevelPropertyOffset = TopLevelPropertyOffset;
		Cached.TopLevelPropertyName = TopLevelPropertyName;
		Cached.PinName = CompoundPinName;
		Cached.PinType = PinType;
		Cached.StructType = StructType;
#if WITH_EDITORONLY_DATA
		Cached.SubobjectLayoutHash = SubobjectClassHash;
#endif
	}

	if (!CachedActiveSubobjectPinBindings.IsEmpty())
	{
		ResolveCachedSubobjectPins();
	}
}

void UComposableCameraCameraNodeBase::ResolveCachedSubobjectPins()
{
	if (!RuntimeDataBlock || CachedActiveSubobjectPinBindings.IsEmpty())
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	if (!InPlaceModifierPinOverrides.IsEmpty()
		&& ComputeClassChainLayoutHash(GetClass()) != InPlaceModifierLayoutHash)
	{
		RevalidateInPlaceModifierOverrides();
	}
#endif

#if WITH_EDITORONLY_DATA
	if (!bIsRebuildingSubobjectPinBindings)
	{
		bool bLayoutStale = (CachedSubobjectBindingsOwnerLayoutHash != ComputeClassChainLayoutHash(GetClass()));
		if (!bLayoutStale)
		{
			for (const FCachedSubobjectPinBinding& Binding : CachedActiveSubobjectPinBindings)
			{
				if (UObject* Subobject = Binding.Subobject.Get(); IsValid(Subobject))
				{
					if (ComputeClassChainLayoutHash(Subobject->GetClass()) != Binding.SubobjectLayoutHash)
					{
						bLayoutStale = true;
						break;
					}
				}
			}
		}
		if (bLayoutStale)
		{
			TGuardValue<bool> RebuildGuard(bIsRebuildingSubobjectPinBindings, true);
			AutoApplySubobjectPinValues();
			return;
		}
	}
#endif

	for (const FCachedSubobjectPinBinding& Binding : CachedActiveSubobjectPinBindings)
	{
		UObject* Subobject = Binding.Subobject.Get();
		FProperty* Property = Binding.Property;
		if (!IsValid(Subobject) || !Property)
		{
			continue;
		}
#if WITH_EDITOR
		if (bLiveEditValuesApplied && !Binding.TopLevelPropertyName.IsNone()
			&& HasLiveEditProperty(Binding.TopLevelPropertyName))
		{
			continue;
		}
#endif
		if (Binding.TopLevelPropertyOffset != INDEX_NONE
			&& ModifierOverrideFieldOffsets.Contains(Binding.TopLevelPropertyOffset))
		{
			continue;
		}

		const FName CompoundPinName = Binding.PinName;
		void* ValuePtr = Property->ContainerPtrToValuePtr<void>(Subobject);

		switch (Binding.PinType)
		{
		case EComposableCameraPinType::Bool:
			{
				bool V = false;
				if (RuntimeDataBlock->TryResolveInputPin<bool>(RuntimeNodeIndex, CompoundPinName, V))
				{
					if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Property); BoolProp && !BoolProp->IsNativeBool())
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
					if (IsBytewiseSafeStruct(StructProp->Struct)
						&& Shape && Shape->PinType == EComposableCameraPinType::Struct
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

UComposableCameraCameraNodeBase::EBPEnumThunkStepResult
UComposableCameraCameraNodeBase::StepBPEnumThunkInput(FFrame& Stack, int64& OutValue) const
{
	OutValue = 0;
	Stack.MostRecentProperty = nullptr;
	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;

	if (Stack.Code != nullptr)
	{
		const EExprToken NextToken = static_cast<EExprToken>(Stack.PeekCode());
		switch (NextToken)
		{
		case EX_ByteConst:
		{
			uint8 ByteVal = 0;
			Stack.StepCompiledIn<FByteProperty>(&ByteVal);
			OutValue = static_cast<int64>(ByteVal);
			return EBPEnumThunkStepResult::ResolvedValue;
		}
		case EX_IntConst:
		case EX_IntConstByte:
		case EX_IntZero:
		case EX_IntOne:
		{
			int32 IntVal = 0;
			Stack.StepCompiledIn<FIntProperty>(&IntVal);
			OutValue = static_cast<int64>(IntVal);
			return EBPEnumThunkStepResult::ResolvedValue;
		}
		case EX_Int64Const:
		{
			int64 Int64Val = 0;
			Stack.StepCompiledIn<FInt64Property>(&Int64Val);
			OutValue = Int64Val;
			return EBPEnumThunkStepResult::ResolvedValue;
		}
		case EX_UInt64Const:
		{
			uint64 UInt64Val = 0;
			Stack.StepCompiledIn<FUInt64Property>(&UInt64Val);
			OutValue = static_cast<int64>(UInt64Val);
			return EBPEnumThunkStepResult::ResolvedValue;
		}
		case EX_True:
		case EX_False:
		{
			bool DummyBool = false;
			Stack.StepCompiledIn<FBoolProperty>(&DummyBool);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_ObjectConst:
		case EX_NoObject:
		case EX_Self:
		{
			UObject* DummyObj = nullptr;
			Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_NoInterface:
		{
			FScriptInterface DummyInterface;
			Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_NameConst:
		{
			FName DummyName = NAME_None;
			Stack.StepCompiledIn<FNameProperty>(&DummyName);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_FloatConst:
		{
			float DummyFloat = 0.f;
			Stack.StepCompiledIn<FFloatProperty>(&DummyFloat);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_DoubleConst:
		{
			double DummyDouble = 0.0;
			Stack.StepCompiledIn<FDoubleProperty>(&DummyDouble);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_StringConst:
		case EX_UnicodeStringConst:
		{
			FString DummyString;
			Stack.StepCompiledIn<FStrProperty>(&DummyString);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_VectorConst:
		{
			FVector DummyVector = FVector::ZeroVector;
			Stack.StepCompiledIn<FStructProperty>(&DummyVector);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_Vector3fConst:
		{
			FVector3f DummyVector3f = FVector3f::ZeroVector;
			Stack.StepCompiledIn<FStructProperty>(&DummyVector3f);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_RotationConst:
		{
			FRotator DummyRotator = FRotator::ZeroRotator;
			Stack.StepCompiledIn<FStructProperty>(&DummyRotator);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_TransformConst:
		{
			FTransform DummyTransform = FTransform::Identity;
			Stack.StepCompiledIn<FStructProperty>(&DummyTransform);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_TextConst:
		{
			FText DummyText;
			Stack.StepCompiledIn<FTextProperty>(&DummyText);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_SoftObjectConst:
		{
			FSoftObjectPtr DummySoftObject;
			Stack.StepCompiledIn<FSoftObjectProperty>(&DummySoftObject);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_FieldPathConst:
		{
			FFieldPath DummyFieldPath;
			Stack.StepCompiledIn<FFieldPathProperty>(&DummyFieldPath);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_PropertyConst:
		{
			FProperty* DummyProp = nullptr;
			Stack.StepCompiledIn<FProperty>(&DummyProp);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_SkipOffsetConst:
		{
			int32 DummySkip = 0;
			Stack.StepCompiledIn<FIntProperty>(&DummySkip);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_InstanceDelegate:
		{
			FScriptDelegate DummyDelegate;
			Stack.StepCompiledIn<FDelegateProperty>(&DummyDelegate);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_BitFieldConst:
		{
			uint64 DummyBitField = 0;
			Stack.StepCompiledIn<FBoolProperty>(&DummyBitField);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_StructConst:
		{
			uint8* const SavedCode = Stack.Code;
			Stack.SkipCode(1);
			const UScriptStruct* LiteralStruct = Cast<UScriptStruct>(Stack.ReadObject());
			Stack.Code = SavedCode;
			if (LiteralStruct && LiteralStruct->GetStructureSize() > 0)
			{
				FStructOnScope DummyStruct(LiteralStruct);
				Stack.StepCompiledIn<FStructProperty>(DummyStruct.GetStructMemory());
			}
			else
			{
				Stack.StepCompiledIn<FStructProperty>(nullptr);
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_SwitchValue:
		{
			constexpr int32 MaxSwitchRecursionDepth = 32;
			thread_local int32 SwitchRecursionDepth = 0;

			Stack.SkipCode(1);
			const int32 NumCases = Stack.ReadWord();
			const CodeSkipSizeType OffsetToEnd = Stack.ReadCodeSkipCount();
			if (!Stack.Node
				|| OffsetToEnd > static_cast<CodeSkipSizeType>(Stack.Node->Script.Num())
				|| SwitchRecursionDepth >= MaxSwitchRecursionDepth)
			{
				if (Stack.Node && OffsetToEnd <= static_cast<CodeSkipSizeType>(Stack.Node->Script.Num()))
				{
					Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
				}
				return EBPEnumThunkStepResult::MissingProperty;
			}

			TGuardValue<int32> DepthGuard(SwitchRecursionDepth, SwitchRecursionDepth + 1);

			Stack.MostRecentProperty = nullptr;
			Stack.MostRecentPropertyAddress = nullptr;
			Stack.MostRecentPropertyContainer = nullptr;
			Stack.Step(Stack.Object, nullptr);

			const FProperty* IndexProperty = Stack.MostRecentProperty;
			const uint8* IndexAddress = Stack.MostRecentPropertyAddress;
			if (!IndexProperty || IndexProperty->GetSize() <= 0)
			{
				Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
				return EBPEnumThunkStepResult::MissingProperty;
			}

			const int32 IndexSize = IndexProperty->GetSize();
			const int32 IndexAlign = FMath::Max(IndexProperty->GetMinAlignment(), 1);
			alignas(16) uint8 InlineTempIndexMem[64];
			uint8* LocalTempIndexMem = InlineTempIndexMem;
			bool bHeapAllocatedIndexMem = false;
			if (IndexSize > static_cast<int32>(sizeof(InlineTempIndexMem)) || IndexAlign > 16)
			{
				LocalTempIndexMem = static_cast<uint8*>(FMemory::Malloc(IndexSize, IndexAlign));
				bHeapAllocatedIndexMem = true;
			}
			IndexProperty->InitializeValue(LocalTempIndexMem);
			ON_SCOPE_EXIT
			{
				IndexProperty->DestroyValue(LocalTempIndexMem);
				if (bHeapAllocatedIndexMem)
				{
					FMemory::Free(LocalTempIndexMem);
				}
			};

			bool bMatchedCase = false;
			EBPEnumThunkStepResult CaseResult = EBPEnumThunkStepResult::MissingProperty;
			for (int32 CaseIndex = 0; CaseIndex < NumCases; ++CaseIndex)
			{
				Stack.Step(Stack.Object, LocalTempIndexMem);
				const CodeSkipSizeType OffsetToNextCase = Stack.ReadCodeSkipCount();

				if (IndexAddress && IndexProperty->Identical(IndexAddress, LocalTempIndexMem))
				{
					CaseResult = StepBPEnumThunkInput(Stack, OutValue);
					bMatchedCase = true;
					break;
				}

				if (OffsetToNextCase >= static_cast<CodeSkipSizeType>(Stack.Node->Script.Num()))
				{
					Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
					return EBPEnumThunkStepResult::MissingProperty;
				}
				Stack.Code = Stack.Node->Script.GetData() + OffsetToNextCase;
			}

			if (bMatchedCase)
			{
				Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
				return CaseResult;
			}

			CaseResult = StepBPEnumThunkInput(Stack, OutValue);
			Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
			return CaseResult;
		}
		case EX_ObjToInterfaceCast:
		case EX_CrossInterfaceCast:
		{
			FScriptInterface DummyInterface;
			Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_MetaCast:
		case EX_InterfaceToObjCast:
		{
			UObject* DummyObj = nullptr;
			Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_DynamicCast:
		{
			uint8* const SavedCode = Stack.Code;
			Stack.SkipCode(1);
			const UClass* TargetClass = Cast<UClass>(Stack.ReadObject());
			Stack.Code = SavedCode;
			if (TargetClass && TargetClass->HasAnyClassFlags(CLASS_Interface))
			{
				FScriptInterface DummyInterface;
				Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
			}
			else
			{
				UObject* DummyObj = nullptr;
				Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_Cast:
		{
			const ECastToken CastToken = static_cast<ECastToken>(Stack.Code[1]);
			switch (CastToken)
			{
			case CST_ObjectToInterface:
			{
				FScriptInterface DummyInterface;
				Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
				break;
			}
			case CST_FloatToDouble:
			{
				double DummyDouble = 0.0;
				Stack.StepCompiledIn<FDoubleProperty>(&DummyDouble);
				break;
			}
			case CST_DoubleToFloat:
			{
				float DummyFloat = 0.f;
				Stack.StepCompiledIn<FFloatProperty>(&DummyFloat);
				break;
			}
			case CST_ObjectToBool:
			case CST_InterfaceToBool:
			{
				bool DummyBool = false;
				Stack.StepCompiledIn<FBoolProperty>(&DummyBool);
				break;
			}
			default:
			{
				alignas(16) uint8 DummyCastScratch[32] = {};
				Stack.StepCompiledIn<FProperty>(DummyCastScratch);
				break;
			}
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_ArrayConst:
		{
			uint8* const SavedCode = Stack.Code;
			Stack.SkipCode(1);
			FProperty* InnerProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
			Stack.Code = SavedCode;
			Stack.MostRecentProperty = nullptr;

			FScriptArray DummyArray;
			Stack.StepCompiledIn<FArrayProperty>(&DummyArray);
			if (InnerProp)
			{
				FScriptArrayHelper ArrayHelper = FScriptArrayHelper::CreateHelperFormInnerProperty(InnerProp, &DummyArray);
				ArrayHelper.EmptyValues();
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_SetConst:
		{
			uint8* const SavedCode = Stack.Code;
			Stack.SkipCode(1);
			FProperty* ElemProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
			Stack.Code = SavedCode;
			Stack.MostRecentProperty = nullptr;

			FScriptSet DummySet;
			Stack.StepCompiledIn<FSetProperty>(&DummySet);
			if (ElemProp)
			{
				FScriptSetHelper SetHelper = FScriptSetHelper::CreateHelperFormElementProperty(ElemProp, &DummySet);
				SetHelper.EmptyElements();
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		case EX_MapConst:
		{
			uint8* const SavedCode = Stack.Code;
			Stack.SkipCode(1);
			FProperty* KeyProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
			FProperty* ValProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
			Stack.Code = SavedCode;
			Stack.MostRecentProperty = nullptr;

			FScriptMap DummyMap;
			Stack.StepCompiledIn<FMapProperty>(&DummyMap);
			if (KeyProp && ValProp)
			{
				FScriptMapHelper MapHelper = FScriptMapHelper::CreateHelperFormInnerProperties(KeyProp, ValProp, &DummyMap);
				MapHelper.EmptyValues();
			}
			return EBPEnumThunkStepResult::InvalidNonEnumLiteral;
		}
		default:
			break;
		}
	}

	Stack.StepCompiledIn<FProperty>(nullptr);
	const FProperty* ValueProperty = Stack.MostRecentProperty;
	const void* ValuePtr = Stack.MostRecentPropertyAddress;
	if (ValueProperty == nullptr || ValuePtr == nullptr)
	{
		return EBPEnumThunkStepResult::MissingProperty;
	}
	return ReadBPEnumPropertyAsInt64(ValueProperty, ValuePtr, OutValue)
		? EBPEnumThunkStepResult::ResolvedValue
		: EBPEnumThunkStepResult::InvalidPropertyType;
}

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
