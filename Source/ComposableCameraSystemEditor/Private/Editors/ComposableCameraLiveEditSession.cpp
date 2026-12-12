// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraLiveEditSession.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "Editor.h"
#include "EdGraphSchema_K2.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ScopedTransaction.h"
#include "Serialization/ArchiveUObject.h"
#include "Serialization/StructuredArchiveAdapters.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/LazyObjectPtr.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "ComposableCameraLiveEditSession"

namespace
{
	FString ExportValue(const FProperty* Property, const UObject* Object)
	{
		FString Result;
		Property->ExportTextItem_Direct(Result, Property->ContainerPtrToValuePtr<void>(Object), nullptr, const_cast<UObject*>(Object), PPF_None);
		return Result;
	}

	FString ExportValueFromContainer(const FProperty* Property, const void* Container, const UObject* Owner)
	{
		FString Result;
		Property->ExportTextItem_Direct(Result, Property->ContainerPtrToValuePtr<void>(Container), nullptr, const_cast<UObject*>(Owner), PPF_None);
		return Result;
	}

	bool ResolveEditablePropertyPath(
		const UStruct* RootStruct,
		void* RootContainer,
		const FString& DotPath,
		FProperty*& OutLeafProperty,
		void*& OutLeafContainer)
	{
		OutLeafProperty = nullptr;
		OutLeafContainer = nullptr;
		if (!RootStruct || !RootContainer || DotPath.IsEmpty())
		{
			return false;
		}
		TArray<FString> Segments;
		DotPath.ParseIntoArray(Segments, TEXT("."), /*InCullEmpty=*/true);
		if (Segments.IsEmpty())
		{
			return false;
		}
		const UStruct* CurrStruct = RootStruct;
		void* CurrContainer = RootContainer;
		for (int32 i = 0; i < Segments.Num(); ++i)
		{
			FProperty* Prop = FindFProperty<FProperty>(CurrStruct, FName(*Segments[i]));
			if (!Prop)
			{
				return false;
			}
			if (i == Segments.Num() - 1)
			{
				OutLeafProperty = Prop;
				OutLeafContainer = CurrContainer;
				return true;
			}
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				CurrContainer = StructProp->ContainerPtrToValuePtr<void>(CurrContainer);
				CurrStruct = StructProp->Struct;
				continue;
			}
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
			{
				if (!ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
				{
					return false;
				}
				UObject* SubObj = ObjProp->GetObjectPropertyValue_InContainer(CurrContainer);
				if (!SubObj)
				{
					return false;
				}
				CurrContainer = SubObj;
				CurrStruct = SubObj->GetClass();
				continue;
			}
			return false;
		}
		return false;
	}

	int32 ResolveUnderlyingNonLiveEditPinOffset(
		const FComposableCameraRuntimeDataBlock* DataBlock,
		int32 NodeIndex,
		FName PinName)
	{
		if (!DataBlock)
		{
			return INDEX_NONE;
		}
		const FComposableCameraPinKey Key{ NodeIndex, PinName };
		if (const int32* Wire = DataBlock->InputPinSourceOffsets.Find(Key))
		{
			return *Wire;
		}
		if (const int32* Exposed = DataBlock->ExposedInputPinOffsets.Find(Key))
		{
			return *Exposed;
		}
		if (const int32* Def = DataBlock->DefaultValueOffsets.Find(Key))
		{
			return *Def;
		}
		return INDEX_NONE;
	}

	void CopyDataBlockPinIntoProperty(
		const FComposableCameraRuntimeDataBlock* DataBlock,
		int32 Offset,
		const FComposableCameraNodePinDeclaration& Pin,
		FProperty* LeafProp,
		void* LeafContainer)
	{
		if (!DataBlock || Offset < 0 || !LeafProp || !LeafContainer || LeafProp->ArrayDim != 1)
		{
			return;
		}
		const FComposableCameraRuntimeDataBlock::FSlotShape* Shape = DataBlock->SlotShapes.Find(Offset);
		if (!Shape || Shape->PinType != Pin.PinType)
		{
			return;
		}

		auto AssignObjectChecked = [](const FObjectPropertyBase* ObjProp, void* DestPtr, UObject* RawVal)
		{
			UObject* WriteValue = IsValid(RawVal) ? RawVal : nullptr;
			if (WriteValue)
			{
				if (const FClassProperty* ClassProp = CastField<FClassProperty>(ObjProp))
				{
					UClass* AsClass = Cast<UClass>(WriteValue);
					if (!AsClass || (ClassProp->MetaClass && !AsClass->IsChildOf(ClassProp->MetaClass)))
					{
						WriteValue = nullptr;
					}
				}
				else if (const FSoftClassProperty* SoftClassProp = CastField<FSoftClassProperty>(ObjProp))
				{
					UClass* AsClass = Cast<UClass>(WriteValue);
					if (!AsClass || (SoftClassProp->MetaClass && !AsClass->IsChildOf(SoftClassProp->MetaClass)))
					{
						WriteValue = nullptr;
					}
				}
				else if (ObjProp->PropertyClass && !WriteValue->IsA(ObjProp->PropertyClass))
				{
					WriteValue = nullptr;
				}
			}
			ObjProp->SetObjectPropertyValue(DestPtr, WriteValue);
		};

		void* Dest = LeafProp->ContainerPtrToValuePtr<void>(LeafContainer);
		switch (Pin.PinType)
		{
		case EComposableCameraPinType::Bool:
			if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(LeafProp))
			{
				BoolProp->SetPropertyValue(Dest, DataBlock->ReadValue<bool>(Offset));
			}
			break;
		case EComposableCameraPinType::Int32:
			if (const FNumericProperty* NumProp = CastField<FNumericProperty>(LeafProp);
				NumProp && NumProp->IsInteger())
			{
				NumProp->SetIntPropertyValue(Dest, static_cast<int64>(DataBlock->ReadValue<int32>(Offset)));
			}
			break;
		case EComposableCameraPinType::Float:
			if (const FFloatProperty* FloatProp = CastField<FFloatProperty>(LeafProp))
			{
				FloatProp->SetPropertyValue(Dest, DataBlock->ReadValue<float>(Offset));
			}
			else if (const FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(LeafProp))
			{
				DoubleProp->SetPropertyValue(Dest, static_cast<double>(DataBlock->ReadValue<float>(Offset)));
			}
			break;
		case EComposableCameraPinType::Double:
			if (const FDoubleProperty* DoubleProp = CastField<FDoubleProperty>(LeafProp))
			{
				DoubleProp->SetPropertyValue(Dest, DataBlock->ReadValue<double>(Offset));
			}
			else if (const FFloatProperty* FloatProp = CastField<FFloatProperty>(LeafProp))
			{
				FloatProp->SetPropertyValue(Dest, static_cast<float>(DataBlock->ReadValue<double>(Offset)));
			}
			break;
		case EComposableCameraPinType::Vector2D:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp);
				StructProp && StructProp->Struct == TBaseStructure<FVector2D>::Get()
				&& StructProp->GetSize() == sizeof(FVector2D))
			{
				*static_cast<FVector2D*>(Dest) = DataBlock->ReadValue<FVector2D>(Offset);
			}
			break;
		case EComposableCameraPinType::Vector3D:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp);
				StructProp && StructProp->Struct == TBaseStructure<FVector>::Get()
				&& StructProp->GetSize() == sizeof(FVector))
			{
				*static_cast<FVector*>(Dest) = DataBlock->ReadValue<FVector>(Offset);
			}
			break;
		case EComposableCameraPinType::Vector4:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp);
				StructProp && StructProp->Struct == TBaseStructure<FVector4>::Get()
				&& StructProp->GetSize() == sizeof(FVector4))
			{
				*static_cast<FVector4*>(Dest) = DataBlock->ReadValue<FVector4>(Offset);
			}
			break;
		case EComposableCameraPinType::Rotator:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp);
				StructProp && StructProp->Struct == TBaseStructure<FRotator>::Get()
				&& StructProp->GetSize() == sizeof(FRotator))
			{
				*static_cast<FRotator*>(Dest) = DataBlock->ReadValue<FRotator>(Offset);
			}
			break;
		case EComposableCameraPinType::Transform:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp);
				StructProp && StructProp->Struct == TBaseStructure<FTransform>::Get()
				&& StructProp->GetSize() == sizeof(FTransform))
			{
				*static_cast<FTransform*>(Dest) = DataBlock->ReadValue<FTransform>(Offset);
			}
			break;
		case EComposableCameraPinType::Name:
			if (const FNameProperty* NameProp = CastField<FNameProperty>(LeafProp))
			{
				NameProp->SetPropertyValue(Dest, DataBlock->ReadValue<FName>(Offset));
			}
			break;
		case EComposableCameraPinType::Enum:
			{
				const int64 Val = DataBlock->ReadValue<int64>(Offset);
				if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(LeafProp))
				{
					if (const FNumericProperty* UnderlyingProp = EnumProp->GetUnderlyingProperty();
						UnderlyingProp && UnderlyingProp->IsInteger()
						&& (!Pin.EnumType || EnumProp->GetEnum() == Pin.EnumType))
					{
						UnderlyingProp->SetIntPropertyValue(Dest, Val);
					}
				}
				else if (const FNumericProperty* NumProp = CastField<FNumericProperty>(LeafProp);
					NumProp && NumProp->IsInteger()
					&& (!Pin.EnumType || !NumProp->IsEnum() || NumProp->GetIntPropertyEnum() == Pin.EnumType))
				{
					NumProp->SetIntPropertyValue(Dest, Val);
				}
				break;
			}
		case EComposableCameraPinType::Actor:
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(LeafProp);
				ObjProp && !ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				AssignObjectChecked(ObjProp, Dest, DataBlock->ReadValue<AActor*>(Offset));
			}
			break;
		case EComposableCameraPinType::Object:
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(LeafProp);
				ObjProp && !ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				AssignObjectChecked(ObjProp, Dest, DataBlock->ReadValue<UObject*>(Offset));
			}
			break;
		case EComposableCameraPinType::Struct:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(LeafProp); StructProp && StructProp->Struct)
			{
				if (DataBlock->IsStructSlotOffset(Offset))
				{
					if (Shape->StructType == StructProp->Struct)
					{
						if (const FInstancedStruct* Slot = DataBlock->TryGetStructSlot(Offset, StructProp->Struct))
						{
							StructProp->Struct->CopyScriptStruct(Dest, Slot->GetMemory());
						}
					}
				}
				else if (Shape->StructType == StructProp->Struct
					&& Shape->Size == StructProp->GetSize()
					&& StructProp->Struct->GetStructureSize() == Shape->Size
					&& IsBytewiseSafeStruct(StructProp->Struct)
					&& Offset >= 0
					&& Shape->Size > 0
					&& Offset <= DataBlock->Storage.Num() - Shape->Size)
				{
					FMemory::Memcpy(Dest, DataBlock->Storage.GetData() + Offset, Shape->Size);
				}
			}
			break;
		default:
			break;
		}
	}

	void SyncUnderlyingPinsToProxy(
		const FComposableCameraRuntimeDataBlock* DataBlock,
		int32 NodeIndex,
		const FProperty* RootProperty,
		UComposableCameraCameraNodeBase* Proxy)
	{
		if (!DataBlock || !RootProperty || !Proxy)
		{
			return;
		}
		TArray<FComposableCameraNodePinDeclaration> AllPins;
		Proxy->GatherAllPinDeclarations(AllPins);
		const FName RootName = RootProperty->GetFName();
		const FString RootPrefix = RootName.ToString() + TEXT(".");
		for (const FComposableCameraNodePinDeclaration& Pin : AllPins)
		{
			if (Pin.Direction != EComposableCameraPinDirection::Input)
			{
				continue;
			}
			const FString PinStr = Pin.PinName.ToString();
			if (Pin.PinName != RootName && !PinStr.StartsWith(RootPrefix))
			{
				continue;
			}
			const FComposableCameraPinKey Key{ NodeIndex, Pin.PinName };
			if (DataBlock->ModifierOverrideOffsets.Contains(Key))
			{
				continue;
			}
			const int32 Offset = ResolveUnderlyingNonLiveEditPinOffset(DataBlock, NodeIndex, Pin.PinName);
			if (Offset < 0)
			{
				continue;
			}
			FProperty* LeafProp = nullptr;
			void* LeafContainer = nullptr;
			if (ResolveEditablePropertyPath(Proxy->GetClass(), Proxy, PinStr, LeafProp, LeafContainer))
			{
				CopyDataBlockPinIntoProperty(DataBlock, Offset, Pin, LeafProp, LeafContainer);
			}
		}
	}

	// Owned object paths differ between proxies. Compare editable contents instead.
	FString ValueSignature(const FProperty* Property, const void* Value, const UObject* Owner, int32 Depth = 0, bool bElement = false)
	{
		if (Depth > 24) return TEXT("<recursive>");
		if (!bElement && Property->ArrayDim > 1)
		{
			FString Result;
			for (int32 Index = 0; Index < Property->ArrayDim; ++Index)
				Result += TEXT("[") + ValueSignature(Property, static_cast<const uint8*>(Value) + Index * Property->GetElementSize(), Owner, Depth + 1, true) + TEXT("]");
			return Result;
		}
		if (const auto* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			const UObject* Object = ObjectProperty->GetObjectPropertyValue(Value);
			if (Object && Property->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				FString Result = Object->GetClass()->GetPathName();
				for (TFieldIterator<FProperty> It(Object->GetClass()); It; ++It)
					if (It->HasAnyPropertyFlags(CPF_Edit) && !It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated))
						Result += TEXT("|") + It->GetName() + TEXT("=") + ValueSignature(*It, It->ContainerPtrToValuePtr<void>(Object), Object, Depth + 1);
				return Result;
			}
		}
		if (const auto* Struct = CastField<FStructProperty>(Property))
		{
			// Structs with custom text export (FInstancedStruct, FInstancedPropertyBag,
			// FDateTime, FTimespan) carry their payload outside reflected fields.
			const bool bCustomExport = Struct->Struct
				&& (Struct->Struct->StructFlags & STRUCT_ExportTextItemNative) != 0
				&& !Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference);
			FString Result;
			bool bHasReflectedFields = false;
			if (!bCustomExport && Struct->Struct)
			{
				for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
				{
					if (!It->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated))
					{
						bHasReflectedFields = true;
						Result += TEXT("|") + It->GetName() + TEXT("=") + ValueSignature(*It, It->ContainerPtrToValuePtr<void>(Value), Owner, Depth + 1);
					}
				}
			}
			if (bHasReflectedFields)
			{
				return Result;
			}
		}
		if (const auto* Array = CastField<FArrayProperty>(Property))
		{
			FScriptArrayHelper Helper(Array, Value);
			FString Result;
			for (int32 Index = 0; Index < Helper.Num(); ++Index)
				Result += TEXT("[") + ValueSignature(Array->Inner, Helper.GetRawPtr(Index), Owner, Depth + 1) + TEXT("]");
			return Result;
		}
		if (const auto* Map = CastField<FMapProperty>(Property))
		{
			FScriptMapHelper Helper(Map, Value);
			TArray<FString> Entries;
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				if (Helper.IsValidIndex(Index)) Entries.Add(ValueSignature(Map->KeyProp, Helper.GetKeyPtr(Index), Owner, Depth + 1) + TEXT("=") + ValueSignature(Map->ValueProp, Helper.GetValuePtr(Index), Owner, Depth + 1));
			Entries.Sort();
			return FString::Join(Entries, TEXT("|"));
		}
		if (const auto* Set = CastField<FSetProperty>(Property))
		{
			FScriptSetHelper Helper(Set, Value);
			TArray<FString> Entries;
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				if (Helper.IsValidIndex(Index)) Entries.Add(ValueSignature(Set->ElementProp, Helper.GetElementPtr(Index), Owner, Depth + 1));
			Entries.Sort();
			return FString::Join(Entries, TEXT("|"));
		}
		FString Result;
		Property->ExportTextItem_Direct(Result, Value, nullptr, const_cast<UObject*>(Owner), PPF_None);
		return Result;
	}
	FString Signature(const FProperty* Property, const UObject* Object)
	{
		return ValueSignature(Property, Property->ContainerPtrToValuePtr<void>(Object), Object);
	}
	void CopyValue(FProperty* Property, UObject* Source, UObject* Destination)
	{
		UComposableCameraCameraNodeBase::CopyLiveEditProperty(Property, Source, Destination);
	}
	// Reference-bearing map keys / set elements need fresh hashes after remapping.
	void RehashContainers(const FProperty* Property, void* Value)
	{
		for (int32 Element = 0; Element < Property->ArrayDim; ++Element)
		{
			void* Item = static_cast<uint8*>(Value) + Element * Property->GetElementSize();
			if (const auto* Struct = CastField<FStructProperty>(Property))
				for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It) RehashContainers(*It, It->ContainerPtrToValuePtr<void>(Item));
			else if (const auto* Array = CastField<FArrayProperty>(Property))
			{
				FScriptArrayHelper Helper(Array, Item);
				for (int32 Index = 0; Index < Helper.Num(); ++Index) RehashContainers(Array->Inner, Helper.GetRawPtr(Index));
			}
			else if (const auto* Map = CastField<FMapProperty>(Property))
			{
				FScriptMapHelper Helper(Map, Item);
				for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
					if (Helper.IsValidIndex(Index)) { RehashContainers(Map->KeyProp, Helper.GetKeyPtr(Index)); RehashContainers(Map->ValueProp, Helper.GetValuePtr(Index)); }
				Helper.Rehash();
			}
			else if (const auto* Set = CastField<FSetProperty>(Property))
			{
				FScriptSetHelper Helper(Set, Item);
				for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
					if (Helper.IsValidIndex(Index)) RehashContainers(Set->ElementProp, Helper.GetElementPtr(Index));
				Helper.Rehash();
			}
		}
	}
	class FWorldReferenceRemapper final : public FArchiveUObject
	{
	public:
		FWorldReferenceRemapper(UObject* InRoot, bool bInToRuntime, bool bInClearMissing, UWorld* InWorld)
			: Root(InRoot), TargetWorld(InWorld), bToRuntime(bInToRuntime), bClearMissing(bInClearMissing)
		{
			ArIsObjectReferenceCollector = true;
			ArIsModifyingWeakAndStrongReferences = true;
			ArIgnoreOuterRef = true;
			ArIgnoreArchetypeRef = true;
			Owned.Add(Root);
		}
		using FArchiveUObject::operator<<;
		virtual FArchive& operator<<(UObject*& Reference) override
		{
			if (!Reference || Reference == Root) return *this;
			if (Reference->IsIn(Root)) { Owned.AddUnique(Reference); return *this; }
			AActor* Actor = Cast<AActor>(Reference);
			if (!Actor) Actor = Reference->GetTypedOuter<AActor>();
			if (Actor && Actor->GetWorld())
			{
				const bool bIsPIE = Actor->GetWorld()->WorldType == EWorldType::PIE
					|| (!bToRuntime && bClearMissing && TargetWorld && Actor->GetWorld() == TargetWorld);
				if (bToRuntime ? (bIsPIE && (!TargetWorld || Actor->GetWorld() == TargetWorld)) : !bIsPIE) return *this;
				AActor* Counterpart = bToRuntime ? EditorUtilities::GetSimWorldCounterpartActor(Actor) : EditorUtilities::GetEditorWorldCounterpartActor(Actor);
				if (bToRuntime && TargetWorld && (!Counterpart || Counterpart->GetWorld() != TargetWorld))
				{
					Counterpart = nullptr;
					for (TActorIterator<AActor> It(TargetWorld); It; ++It)
						if (Actor->GetActorGuid().IsValid() && It->GetActorGuid() == Actor->GetActorGuid()) { Counterpart = *It; break; }
				}
				UObject* Replacement = Reference == Actor ? Counterpart : Counterpart ? FindObject<UObject>(Counterpart, *Reference->GetPathName(Actor)) : nullptr;
				if (Replacement) Reference = Replacement;
				else { bAllMapped = false; if (bClearMissing) Reference = nullptr; }
				return *this;
			}
			// Non-Actor PIE-world-outered UObject (e.g. UWorld, ULevel, UWorldSubsystem, runtime camera/node).
			UWorld* RefWorld = Cast<UWorld>(Reference);
			if (!RefWorld) RefWorld = Reference->GetTypedOuter<UWorld>();
			if (!RefWorld) RefWorld = Reference->GetWorld();
			const bool bMatchesSourceWorld = TargetWorld
				&& (Reference == TargetWorld || Reference->IsIn(TargetWorld) || RefWorld == TargetWorld);
			const bool bIsPIEWorldObject = (RefWorld && RefWorld->WorldType == EWorldType::PIE) || bMatchesSourceWorld;
			if (!bToRuntime && bIsPIEWorldObject)
			{
				bAllMapped = false;
				if (bClearMissing)
				{
					Reference = nullptr;
				}
			}
			return *this;
		}
		virtual FArchive& operator<<(FLazyObjectPtr& Value) override
		{
			if (UObject* Object = Value.Get()) { *this << Object; Value = Object; }
			return *this;
		}
		virtual FArchive& operator<<(FSoftObjectPtr& Value) override
		{
			if (UObject* Object = Value.Get())
			{
				*this << Object;
				Value = Object;
				return *this;
			}
			FSoftObjectPath Path = Value.ToSoftObjectPath();
			if (RemapUnresolvedSoftPath(Path))
			{
				if (Path.IsNull())
				{
					Value.Reset();
				}
				else
				{
					Value = FSoftObjectPtr(Path);
				}
			}
			return *this;
		}
		virtual FArchive& operator<<(FSoftObjectPath& Value) override
		{
			if (UObject* Object = Value.ResolveObject())
			{
				*this << Object;
				Value = FSoftObjectPath(Object);
				return *this;
			}
			RemapUnresolvedSoftPath(Value);
			return *this;
		}
		bool RemapUnresolvedSoftPath(FSoftObjectPath& Path)
		{
			if (bToRuntime || Path.IsNull())
			{
				return false;
			}
			int32 PieId = INDEX_NONE;
			const FString LongPkg = Path.GetLongPackageName();
			const FString StrippedPkg = UWorld::RemovePIEPrefix(LongPkg, &PieId);
			int32 AssetPieId = INDEX_NONE;
			const FString AssetName = Path.GetAssetName();
			const FString StrippedAsset = UWorld::RemovePIEPrefix(AssetName, &AssetPieId);
			const bool bMatchesTargetWorldPkg = TargetWorld
				&& TargetWorld->GetOutermost()
				&& LongPkg == TargetWorld->GetOutermost()->GetName()
				&& (TargetWorld->GetOutermost() != GetTransientPackage()
					|| Path.GetAssetPath().GetAssetName() == TargetWorld->GetFName());
			const bool bIsPiePath = (PieId != INDEX_NONE) || (AssetPieId != INDEX_NONE) || bMatchesTargetWorldPkg;
			if (!bIsPiePath)
			{
				return false;
			}
			if (PieId != INDEX_NONE || AssetPieId != INDEX_NONE)
			{
				const FSoftObjectPath StrippedPath(
					FTopLevelAssetPath(FName(*StrippedPkg), FName(*StrippedAsset)),
					Path.GetSubPathUtf8String());
				if (StrippedPath != Path)
				{
					if (UObject* EditorCounterpart = StrippedPath.ResolveObject())
					{
						UWorld* CounterpartWorld = Cast<UWorld>(EditorCounterpart);
						if (!CounterpartWorld) CounterpartWorld = EditorCounterpart->GetTypedOuter<UWorld>();
						if (!CounterpartWorld) CounterpartWorld = EditorCounterpart->GetWorld();
						if (!CounterpartWorld || CounterpartWorld->WorldType != EWorldType::PIE)
						{
							Path = FSoftObjectPath(EditorCounterpart);
							return true;
						}
					}
				}
			}
			bAllMapped = false;
			if (bClearMissing)
			{
				Path.Reset();
				return true;
			}
			return false;
		}
		bool Remap(FProperty* Property)
		{
			if (Property)
			{
				for (int32 Index = 0; Index < Property->ArrayDim; ++Index)
					Property->SerializeItem(FStructuredArchiveFromArchive(*this).GetSlot(), Property->ContainerPtrToValuePtr<void>(Root.Get(), Index), nullptr);
				RehashContainers(Property, Property->ContainerPtrToValuePtr<void>(Root.Get()));
			}
			else Root->Serialize(*this);
			for (int32 Index = Property ? 1 : 0; Index < Owned.Num(); ++Index)
			{
				if (!IsValid(Owned[Index])) continue;
				if (Index > 0) Owned[Index]->Serialize(*this);
				for (TFieldIterator<FProperty> It(Owned[Index]->GetClass()); It; ++It)
					RehashContainers(*It, It->ContainerPtrToValuePtr<void>(Owned[Index].Get()));
			}
			return bAllMapped;
		}
	private:
		TObjectPtr<UObject> Root;
		TObjectPtr<UWorld> TargetWorld;
		TArray<TObjectPtr<UObject>> Owned;
		bool bToRuntime;
		bool bClearMissing;
		bool bAllMapped = true;
	};
	bool RemapWorldReferences(UObject* Root, bool bToRuntime, bool bClearMissing, UWorld* TargetWorld = nullptr, FProperty* Property = nullptr)
	{
		if (!IsValid(Root))
		{
			return true;
		}
		return FWorldReferenceRemapper(Root, bToRuntime, bClearMissing, TargetWorld).Remap(Property);
	}
	bool ContainsObject(const FProperty* Property, const void* Value, const UObject* Object, bool bElement = false)
	{
		if (!bElement && Property->ArrayDim > 1)
		{
			for (int32 Index = 0; Index < Property->ArrayDim; ++Index)
				if (ContainsObject(Property, static_cast<const uint8*>(Value) + Index * Property->GetElementSize(), Object, true)) return true;
			return false;
		}
		if (const auto* Reference = CastField<FObjectPropertyBase>(Property))
		{
			const UObject* Target = Reference->GetObjectPropertyValue(Value);
			return Target && (Target == Object || Object->IsIn(Target));
		}
		if (const auto* Struct = CastField<FStructProperty>(Property))
			for (TFieldIterator<FProperty> It(Struct->Struct); It; ++It)
				if (ContainsObject(*It, It->ContainerPtrToValuePtr<void>(Value), Object)) return true;
		if (const auto* Array = CastField<FArrayProperty>(Property))
		{
			FScriptArrayHelper Helper(Array, Value);
			for (int32 Index = 0; Index < Helper.Num(); ++Index) if (ContainsObject(Array->Inner, Helper.GetRawPtr(Index), Object)) return true;
		}
		if (const auto* Map = CastField<FMapProperty>(Property))
		{
			FScriptMapHelper Helper(Map, Value);
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				if (Helper.IsValidIndex(Index) && (ContainsObject(Map->KeyProp, Helper.GetKeyPtr(Index), Object) || ContainsObject(Map->ValueProp, Helper.GetValuePtr(Index), Object))) return true;
		}
		if (const auto* Set = CastField<FSetProperty>(Property))
		{
			FScriptSetHelper Helper(Set, Value);
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				if (Helper.IsValidIndex(Index) && ContainsObject(Set->ElementProp, Helper.GetElementPtr(Index), Object)) return true;
		}
		return false;
	}
	bool FindPin(const UComposableCameraCameraNodeBase* Node, const FProperty* Property, FComposableCameraNodePinDeclaration& Pin)
	{
		return Node && Property && Node->FindInputPinForModifierProperty(Property, Pin);
	}
	FString SourceDefault(const UComposableCameraTypeAsset* Asset, const UComposableCameraCameraNodeBase* Template, FName Name)
	{
		TArray<FComposableCameraNodePinDeclaration> Pins;
		Template->GatherAllPinDeclarations(Pins);
		const FString Prefix = Name.ToString() + TEXT(".");
		const auto* Graph = Cast<UComposableCameraNodeGraph>(Asset->EditorGraph);
		const UComposableCameraNodeGraphNode* GraphNode = nullptr;
		if (Graph)
			for (const UEdGraphNode* Raw : Graph->Nodes)
			{
				const auto* Node = Cast<UComposableCameraNodeGraphNode>(Raw);
				if (Node && Node->NodeTemplate == Template) { GraphNode = Node; break; }
			}
		const int32 Index = Asset->NodeTemplates.IndexOfByPredicate([Template](const TObjectPtr<UComposableCameraCameraNodeBase>& Node) { return Node.Get() == Template; });
		FString Result;
		for (const auto& Pin : Pins)
		{
			if (Pin.PinName != Name && !Pin.PinName.ToString().StartsWith(Prefix)) continue;
			FString Value = GraphNode ? GraphNode->GetEffectivePinDefault(Pin) : Pin.DefaultValueString;
			if (!GraphNode && Asset->NodePinOverrides.IsValidIndex(Index))
				for (const auto& Override : Asset->NodePinOverrides[Index].Overrides)
					if (Override.PinName == Pin.PinName && Override.bHasDefaultOverride) { Value = Override.DefaultValueOverride; break; }
			Result += Pin.PinName.ToString() + TEXT("=") + Value + TEXT("|");
		}
		return Result;
	}
	bool PreservesDrivenPins(const UComposableCameraTypeAsset* Asset, const UComposableCameraCameraNodeBase* Template,
		const UComposableCameraCameraNodeBase* Candidate, const UComposableCameraNodeGraphNode* Target)
	{
		TArray<FComposableCameraNodePinDeclaration> OldPins, NewPins;
		Template->GatherAllPinDeclarations(OldPins);
		Candidate->GatherAllPinDeclarations(NewPins);
		const int32 Index = Asset->NodeTemplates.IndexOfByPredicate([Template](const auto& Node) { return Node.Get() == Template; });
		auto KeepsPin = [&](FName Name, EEdGraphPinDirection Direction, const FEdGraphPinType& OldType)
		{
			const auto* NewPin = NewPins.FindByPredicate([&](const auto& Pin)
			{
				return Pin.PinName == Name && (Pin.Direction == EComposableCameraPinDirection::Input ? EGPD_Input : EGPD_Output) == Direction;
			});
			if (!NewPin || ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(NewPin->PinType, NewPin->StructType, NewPin->EnumType, NewPin->SignatureFunction) != OldType) return false;
			if (Direction == EGPD_Output) return true;
			if (Target)
			{
				if (const auto* Override = Target->FindPinOverride(Name)) return Override->bAsPin;
			}
			else if (Asset->NodePinOverrides.IsValidIndex(Index))
				for (const auto& Override : Asset->NodePinOverrides[Index].Overrides)
					if (Override.PinName == Name) return Override.bAsPin;
			return NewPin->bDefaultAsPin;
		};
		auto KeepsDeclaredPin = [&](FName Name, EComposableCameraPinDirection Direction)
		{
			const auto* OldPin = OldPins.FindByPredicate([&](const auto& Pin) { return Pin.PinName == Name && Pin.Direction == Direction; });
			return OldPin && KeepsPin(Name, Direction == EComposableCameraPinDirection::Input ? EGPD_Input : EGPD_Output,
				ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(OldPin->PinType, OldPin->StructType, OldPin->EnumType, OldPin->SignatureFunction));
		};
		if (Target)
		{
			for (const UEdGraphPin* Pin : Target->Pins)
				if (!Pin->LinkedTo.IsEmpty() && Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec && !KeepsPin(Pin->PinName, Pin->Direction, Pin->PinType)) return false;
		}
		else
		{
			for (const auto& Connection : Asset->PinConnections)
			{
				if (Connection.SourceNodeIndex == Index && !KeepsDeclaredPin(Connection.SourcePinName, EComposableCameraPinDirection::Output)) return false;
				if (Connection.TargetNodeIndex == Index && !KeepsDeclaredPin(Connection.TargetPinName, EComposableCameraPinDirection::Input)) return false;
			}
			for (const auto& Variable : Asset->VariableNodes)
				for (const auto& Connection : Variable.Connections)
					if (!Connection.bIsComputeChain && Connection.CameraNodeIndex == Index
						&& !KeepsDeclaredPin(Connection.CameraPinName, Variable.bIsSetter ? EComposableCameraPinDirection::Output : EComposableCameraPinDirection::Input)) return false;
		}
		for (const auto& Parameter : Asset->ExposedParameters)
			if (Parameter.TargetNodeIndex == Index && !KeepsDeclaredPin(Parameter.TargetPinName, EComposableCameraPinDirection::Input)) return false;
		return true;
	}
}

FComposableCameraLiveEditSession::FComposableCameraLiveEditSession()
{
	ObjectsReinstancedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddRaw(
		this, &FComposableCameraLiveEditSession::HandleObjectsReinstanced);
}

FComposableCameraLiveEditSession::~FComposableCameraLiveEditSession()
{
	if (ObjectsReinstancedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReinstancedHandle);
		ObjectsReinstancedHandle.Reset();
	}
}

void FComposableCameraLiveEditSession::HandleObjectsReinstanced(
	const FCoreUObjectDelegates::FReplacementObjectMap& ReplacementMap)
{
	if (Nodes.IsEmpty() && SourceTemplates.IsEmpty() && RuntimeNodes.IsEmpty())
	{
		return;
	}

	bool bAnyChanged = false;

	auto RemapWeak = [&ReplacementMap, &bAnyChanged](TWeakObjectPtr<UComposableCameraCameraNodeBase>& WeakNode) -> bool
	{
		UObject* Raw = WeakNode.Get(/*bEvenIfPendingKill=*/true);
		if (!Raw)
		{
			return false;
		}
		if (UObject* const* Replacement = ReplacementMap.Find(Raw))
		{
			UComposableCameraCameraNodeBase* NewNode = Cast<UComposableCameraCameraNodeBase>(*Replacement);
			WeakNode = IsValid(NewNode) ? NewNode : nullptr;
			bAnyChanged = true;
			return true;
		}
		if (!IsValid(Raw))
		{
			WeakNode.Reset();
			bAnyChanged = true;
			return true;
		}
		return false;
	};

	auto RemapStrong = [&ReplacementMap, &bAnyChanged](TObjectPtr<UComposableCameraCameraNodeBase>& StrongNode, bool& bOutStateMutated) -> bool
	{
		UObject* Raw = StrongNode.Get();
		if (!Raw)
		{
			return false;
		}
		if (UObject* const* Replacement = ReplacementMap.Find(Raw))
		{
			UComposableCameraCameraNodeBase* NewNode = Cast<UComposableCameraCameraNodeBase>(*Replacement);
			if (IsValid(NewNode))
			{
				NewNode->SetFlags(RF_Transient);
				NewNode->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
				StrongNode = NewNode;
				bAnyChanged = true;
				bOutStateMutated = true;
				return true;
			}
			StrongNode = nullptr;
			bAnyChanged = true;
			bOutStateMutated = true;
			return false;
		}
		if (!IsValid(Raw))
		{
			StrongNode = nullptr;
			bAnyChanged = true;
			bOutStateMutated = true;
			return false;
		}
		return true;
	};

	for (TWeakObjectPtr<UComposableCameraCameraNodeBase>& WeakTemplate : SourceTemplates)
	{
		RemapWeak(WeakTemplate);
	}
	for (TWeakObjectPtr<UComposableCameraCameraNodeBase>& WeakRuntime : RuntimeNodes)
	{
		RemapWeak(WeakRuntime);
	}

	for (FNodeState& State : Nodes)
	{
		bool bStateMutated = false;
		bStateMutated |= RemapWeak(State.SourceTemplate);
		bStateMutated |= RemapWeak(State.RuntimeNode);

		const bool bEditValid = RemapStrong(State.EditingNode, bStateMutated);
		const bool bBaseValid = RemapStrong(State.BaselineNode, bStateMutated);
		const bool bAccValid = RemapStrong(State.AcceptedNode, bStateMutated);

		const bool bProxiesValid = bEditValid && bBaseValid && bAccValid
			&& IsValid(State.EditingNode) && IsValid(State.BaselineNode) && IsValid(State.AcceptedNode)
			&& State.EditingNode->GetClass() == State.BaselineNode->GetClass()
			&& State.EditingNode->GetClass() == State.AcceptedNode->GetClass();

		if (!bProxiesValid)
		{
			if (State.EditingNode || State.BaselineNode || State.AcceptedNode
				|| !State.ChangedProperties.IsEmpty() || !State.OverrideProperties.IsEmpty()
				|| State.bMuteChanged || State.bMuteOverridden)
			{
				bAnyChanged = true;
			}
			State.EditingNode = nullptr;
			State.BaselineNode = nullptr;
			State.AcceptedNode = nullptr;
			State.SourceDefaults.Reset();
			State.SourceValues.Reset();
			State.AcceptedValues.Reset();
			State.ChangedProperties.Reset();
			State.OverrideProperties.Reset();
			State.bMuteChanged = false;
			State.bMuteOverridden = false;
		}
		else if (bStateMutated)
		{
			UClass* ProxyClass = State.EditingNode->GetClass();
			auto PruneMap = [ProxyClass](TMap<FName, FString>& Map)
			{
				for (auto It = Map.CreateIterator(); It; ++It)
				{
					if (!IsLiveEditProperty(FindFProperty<FProperty>(ProxyClass, It.Key())))
					{
						It.RemoveCurrent();
					}
				}
			};
			auto PruneSet = [ProxyClass](TSet<FName>& Set)
			{
				for (auto It = Set.CreateIterator(); It; ++It)
				{
					if (!IsLiveEditProperty(FindFProperty<FProperty>(ProxyClass, *It)))
					{
						It.RemoveCurrent();
					}
				}
			};
			PruneMap(State.SourceDefaults);
			PruneMap(State.SourceValues);
			PruneMap(State.AcceptedValues);
			PruneSet(State.ChangedProperties);
			PruneSet(State.OverrideProperties);

			const UComposableCameraTypeAsset* Asset = SourceAsset.Get();
			const UComposableCameraCameraNodeBase* Template = State.SourceTemplate.Get();
			for (TFieldIterator<FProperty> It(ProxyClass); It; ++It)
			{
				if (!IsLiveEditProperty(*It))
				{
					continue;
				}
				const FName PropName = It->GetFName();
				if (!State.AcceptedValues.Contains(PropName))
				{
					State.AcceptedValues.Add(PropName, Signature(*It, State.EditingNode.Get()));
				}
				if (!State.SourceDefaults.Contains(PropName) || !State.SourceValues.Contains(PropName))
				{
					const FProperty* TemplateProp = (IsValid(Asset) && IsValid(Template))
						? FindFProperty<FProperty>(Template->GetClass(), PropName)
						: nullptr;
					if (TemplateProp)
					{
						if (!State.SourceDefaults.Contains(PropName))
						{
							State.SourceDefaults.Add(PropName, SourceDefault(Asset, Template, PropName));
						}
						if (!State.SourceValues.Contains(PropName))
						{
							State.SourceValues.Add(PropName, Signature(TemplateProp, Template));
						}
					}
					else
					{
						if (!State.SourceDefaults.Contains(PropName))
						{
							State.SourceDefaults.Add(PropName, FString());
						}
						if (!State.SourceValues.Contains(PropName))
						{
							State.SourceValues.Add(PropName, Signature(*It, State.EditingNode.Get()));
						}
					}
				}
			}
		}
	}

	if (bAnyChanged)
	{
		++SessionRevision;
		OnSessionInvalidated.ExecuteIfBound();
	}
}

bool FComposableCameraLiveEditSession::IsLiveEditProperty(const FProperty* Property)
{
	return Property && Property->GetOwnerClass() != UComposableCameraCameraNodeBase::StaticClass()
		&& Property->HasAnyPropertyFlags(CPF_Edit)
		&& !Property->HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated);
}

bool FComposableCameraLiveEditSession::BindCamera(UComposableCameraInstance* InCamera)
{
	if (HasChanges() || !IsValid(InCamera) || InCamera->IsRetired() || !InCamera->GetWorld()
		|| InCamera->GetWorld()->WorldType != EWorldType::PIE || InCamera->GetWorld()->bIsTearingDown || !InCamera->GetSourceTypeAsset()) return false;
	const FComposableCameraEvaluator& Eval = InCamera->GetEvaluator();
	Reset();
	Nodes.Reset();
	Camera = InCamera;
	SourceAsset = InCamera->GetSourceTypeAsset();
	SourceTemplates.Reset();
	RuntimeNodes.Reset();
	StartNodeOrder.Reset();
	const int32 NumSlots = FMath::Max(Eval.GetNumCameraNodeSlots(), SourceAsset->NodeTemplates.Num());
	for (int32 Index = 0; Index < NumSlots; ++Index)
	{
		const UComposableCameraCameraNodeBase* EvalTemplate = Eval.GetCameraNodeTemplate(Index);
		UComposableCameraCameraNodeBase* Runtime = Eval.GetMutableCameraNodeUObject(Index);
		auto* Template = SourceAsset->NodeTemplates.IsValidIndex(Index) ? SourceAsset->NodeTemplates[Index].Get() : nullptr;
		const bool bMatches = Template && (EvalTemplate == Template
			|| (Runtime && Runtime->GetClass() == Template->GetClass() && Runtime->GetFName() == Template->GetFName()));
		SourceTemplates.Add(bMatches ? Template : nullptr);
		RuntimeNodes.Add(bMatches ? Runtime : nullptr);
	}
	// Start exec-wire order, never template-array or canvas-position order.
	if (!SourceAsset->FullExecChain.IsEmpty())
	{
		for (const auto& Step : SourceAsset->FullExecChain)
			if (Step.EntryType == EComposableCameraExecEntryType::CameraNode) StartNodeOrder.AddUnique(Step.CameraNodeIndex);
	}
	else if (!SourceAsset->ExecutionOrder.IsEmpty())
	{
		StartNodeOrder = SourceAsset->ExecutionOrder;
	}
	else
	{
		for (int32 Index = 0; Index < SourceTemplates.Num(); ++Index)
		{
			StartNodeOrder.Add(Index);
		}
	}
	StartNodeOrder.RemoveAll([this](int32 Index) { return !SourceTemplates.IsValidIndex(Index) || !SourceTemplates[Index].IsValid(); });
	SelectedNodeIndex = INDEX_NONE;
	for (int32 Index : StartNodeOrder) SelectNode(Index);
	SelectedNodeIndex = StartNodeOrder.IsEmpty() ? INDEX_NONE : StartNodeOrder[0];
	++SessionRevision;
	return true;
}
TArray<int32> FComposableCameraLiveEditSession::GetNodeIndices() const { return StartNodeOrder; }
bool FComposableCameraLiveEditSession::SelectNode(int32 Index)
{
	if (!IsLive() || !StartNodeOrder.Contains(Index)) return false;
	SelectedNodeIndex = Index;
	if (const FNodeState* Existing = FindSelectedState()) return IsValid(Existing->EditingNode);
	if (!SourceTemplates.IsValidIndex(Index) || !SourceTemplates[Index].IsValid()) return false;
	const FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
	FNodeState& State = Nodes.AddDefaulted_GetRef();
	State.RuntimeIndex = Index;
	State.SourceTemplate = SourceTemplates[Index];
	State.RuntimeNode = RuntimeNodes[Index];
	State.EditingNode = DuplicateObject<UComposableCameraCameraNodeBase>(State.SourceTemplate.Get(), GetTransientPackage());
	State.BaselineNode = DuplicateObject<UComposableCameraCameraNodeBase>(State.SourceTemplate.Get(), GetTransientPackage());
	State.AcceptedNode = DuplicateObject<UComposableCameraCameraNodeBase>(State.SourceTemplate.Get(), GetTransientPackage());
	for (auto* Proxy : { State.EditingNode.Get(), State.BaselineNode.Get(), State.AcceptedNode.Get() })
	{
		Proxy->SetFlags(RF_Transient);
		Proxy->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
	}
	if (State.RuntimeNode.IsValid())
	{
		for (TFieldIterator<FProperty> It(State.EditingNode->GetClass()); It; ++It)
		{
			if (!IsLiveEditProperty(*It)) continue;
			CopyValue(*It, State.RuntimeNode.Get(), State.EditingNode.Get());
			FComposableCameraNodePinDeclaration Pin;
			if (FindPin(State.RuntimeNode.Get(), *It, Pin) && !State.RuntimeNode->HasModifierOverrideFieldOffset(It->GetOffset_ForInternal()))
				State.RuntimeNode->TryCopyUnderlyingInputPinToProperty(Pin, *It, State.EditingNode.Get());
		}
	}
	else
	{
		const FComposableCameraNodeEvaluator* NodeEval = Eval.GetCameraNodeEvaluator(Index);
		const UComposableCameraCameraNodeBase* EffectiveTemplate = NodeEval ? NodeEval->GetEffectiveTemplateBase() : State.SourceTemplate.Get();
		for (TFieldIterator<FProperty> It(State.EditingNode->GetClass()); It; ++It)
		{
			if (!IsLiveEditProperty(*It)) continue;
			if (EffectiveTemplate)
			{
				CopyValue(*It, const_cast<UComposableCameraCameraNodeBase*>(EffectiveTemplate), State.EditingNode.Get());
			}
			SyncUnderlyingPinsToProxy(Eval.OwnedRuntimeDataBlock.Get(), Index, *It, State.EditingNode.Get());
		}
	}
	RemapWorldReferences(State.EditingNode.Get(), false, false);
	for (TFieldIterator<FProperty> It(State.EditingNode->GetClass()); It; ++It)
	{
		if (!IsLiveEditProperty(*It)) continue;
		CopyValue(*It, State.EditingNode.Get(), State.BaselineNode.Get());
		CopyValue(*It, State.EditingNode.Get(), State.AcceptedNode.Get());
		State.AcceptedValues.Add(It->GetFName(), Signature(*It, State.EditingNode.Get()));
	}
	const bool bRuntimeMuted = Eval.IsCameraNodeMuted(Index);
	State.EditingNode->bIsMuted = bRuntimeMuted;
	State.BaselineNode->bIsMuted = bRuntimeMuted;
	State.AcceptedNode->bIsMuted = bRuntimeMuted;
	State.bBaselineMuted = bRuntimeMuted;
	CaptureSourceValues(State);
	return true;
}
FComposableCameraLiveEditSession::FNodeState* FComposableCameraLiveEditSession::FindSelectedState()
{
	return Nodes.FindByPredicate([this](const FNodeState& State) { return State.RuntimeIndex == SelectedNodeIndex; });
}
const FComposableCameraLiveEditSession::FNodeState* FComposableCameraLiveEditSession::FindSelectedState() const
{
	return Nodes.FindByPredicate([this](const FNodeState& State) { return State.RuntimeIndex == SelectedNodeIndex; });
}
UComposableCameraCameraNodeBase* FComposableCameraLiveEditSession::GetEditingNode() const { return GetEditingNode(SelectedNodeIndex); }
UComposableCameraCameraNodeBase* FComposableCameraLiveEditSession::GetEditingNode(int32 Index) const
{
	const auto* State = Nodes.FindByPredicate([Index](const FNodeState& Entry) { return Entry.RuntimeIndex == Index; });
	return (State && IsValid(State->EditingNode)) ? State->EditingNode.Get() : nullptr;
}
int32 FComposableCameraLiveEditSession::FindEditingNode(UObject* Object, FName& Name) const
{
	if (!IsValid(Object)) return INDEX_NONE;
	for (const FNodeState& State : Nodes)
	{
		if (!IsValid(State.EditingNode)) continue;
		if (Object == State.EditingNode) return State.RuntimeIndex;
		if (!Object->IsIn(State.EditingNode.Get())) continue;
		for (TFieldIterator<FProperty> It(State.EditingNode->GetClass()); It; ++It)
		{
			if (!IsLiveEditProperty(*It)) continue;
			if (ContainsObject(*It, It->ContainerPtrToValuePtr<void>(State.EditingNode.Get()), Object)) { Name = It->GetFName(); return State.RuntimeIndex; }
		}
	}
	return INDEX_NONE;
}
bool FComposableCameraLiveEditSession::HasChanges() const
{
	return Nodes.ContainsByPredicate([](const FNodeState& State)
	{
		return !State.ChangedProperties.IsEmpty() || State.bMuteChanged;
	});
}
bool FComposableCameraLiveEditSession::HasOverrides() const
{
	return Nodes.ContainsByPredicate([](const FNodeState& State)
	{
		return !State.OverrideProperties.IsEmpty() || State.bMuteOverridden;
	});
}

bool FComposableCameraLiveEditSession::IsNodeMuted(int32 NodeIndex) const
{
	if (const FNodeState* State = Nodes.FindByPredicate([NodeIndex](const FNodeState& Entry) { return Entry.RuntimeIndex == NodeIndex; }))
	{
		return IsValid(State->EditingNode) && State->EditingNode->bIsMuted;
	}
	if (IsLive())
	{
		return Camera->GetEvaluator().IsCameraNodeMuted(NodeIndex);
	}
	return false;
}

bool FComposableCameraLiveEditSession::SetNodeMuted(int32 NodeIndex, bool bMuted, FString& OutReason)
{
	if (!IsLive())
	{
		OutReason = TEXT("PIE ended or camera unavailable");
		return false;
	}
	if (!SelectNode(NodeIndex))
	{
		OutReason = TEXT("Runtime node unavailable");
		return false;
	}
	FNodeState* State = FindSelectedState();
	if (!State || !State->SourceTemplate.IsValid() || !IsValid(State->EditingNode) || !IsValid(State->AcceptedNode))
	{
		OutReason = TEXT("Runtime node unavailable");
		return false;
	}
	FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
	if (Eval.GetCameraNodeTemplate(State->RuntimeIndex) != State->SourceTemplate.Get())
	{
		OutReason = TEXT("Runtime node unavailable");
		return false;
	}

	Eval.SetCameraNodeMuted(State->RuntimeIndex, bMuted);
	State->EditingNode->bIsMuted = bMuted;
	State->AcceptedNode->bIsMuted = bMuted;
	State->bMuteOverridden = true;
	State->bMuteChanged = (bMuted != State->bBaselineMuted);
	OutReason = bMuted
		? TEXT("Node muted in PIE trial. Apply to Asset saves mute state; Reset resumes baseline.")
		: TEXT("Node unmuted in PIE trial. Apply to Asset saves state; Reset resumes baseline.");
	return true;
}

bool FComposableCameraLiveEditSession::ToggleSelectedNodeMuted(FString& OutReason)
{
	if (SelectedNodeIndex == INDEX_NONE)
	{
		OutReason = TEXT("Select a node first");
		return false;
	}
	return SetNodeMuted(SelectedNodeIndex, !IsNodeMuted(SelectedNodeIndex), OutReason);
}
bool FComposableCameraLiveEditSession::IsLive() const
{
	const auto* Cam = Camera.Get();
	return IsValid(Cam) && !Cam->IsRetired() && Cam->GetWorld() && Cam->GetWorld()->WorldType == EWorldType::PIE && !Cam->GetWorld()->bIsTearingDown;
}
bool FComposableCameraLiveEditSession::CanEditProperty(FName Name, FString& Reason) const
{
	const auto* State = FindSelectedState();
	if (!IsLive() || !State || !State->SourceTemplate.IsValid() || !IsValid(State->EditingNode)) { Reason = TEXT("PIE ended or camera unavailable"); return false; }
	const FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
	const FProperty* Property = FindFProperty<FProperty>(State->SourceTemplate->GetClass(), Name);
	const bool bSlotMatches = Eval.GetCameraNodeTemplate(State->RuntimeIndex) == State->SourceTemplate.Get()
		&& (!State->RuntimeNode.IsValid() || Eval.GetMutableCameraNodeUObject(State->RuntimeIndex) == State->RuntimeNode.Get());
	if (!IsLiveEditProperty(Property) || !bSlotMatches) { Reason = TEXT("Runtime node unavailable"); return false; }
	Reason = TEXT("Trial overrides all driven layers; Reset resumes current driver");
	return true;
}
bool FComposableCameraLiveEditSession::WriteRuntimeProperty(FNodeState& State, FName Name, UObject* Values, bool bRestoring)
{
	if (!IsLive() || !State.SourceTemplate.IsValid() || !IsValid(State.EditingNode)) return false;
	FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
	if (Eval.GetCameraNodeTemplate(State.RuntimeIndex) != State.SourceTemplate.Get()) return false;
	if (State.RuntimeNode.IsValid() && Eval.GetMutableCameraNodeUObject(State.RuntimeIndex) != State.RuntimeNode.Get()) return false;
	FProperty* Property = FindFProperty<FProperty>(State.EditingNode->GetClass(), Name);
	if (!IsLiveEditProperty(Property)) return false;
	if (bRestoring)
	{
		Eval.RemoveNodeLiveEditProperty(State.RuntimeIndex, Name);
	}
	else
	{
		if (!IsValid(Values)) return false;
		TStrongObjectPtr<UComposableCameraCameraNodeBase> Candidate(NewObject<UComposableCameraCameraNodeBase>(GetTransientPackage(), Values->GetClass(), NAME_None, RF_Transient));
		CopyValue(Property, Values, Candidate.Get());
		if (!RemapWorldReferences(Candidate.Get(), true, false, Camera->GetWorld(), Property)) return false;
		if (!Eval.SetNodeLiveEditProperty(State.RuntimeIndex, Property, Candidate.Get())) return false;
	}
	Eval.RefreshNodeLiveEditState(State.RuntimeIndex, Name);
	return true;
}
bool FComposableCameraLiveEditSession::ApplyProperty(FName Name, FString& Reason)
{
	auto* State = FindSelectedState();
	if (!State || !IsValid(State->EditingNode) || !IsValid(State->AcceptedNode) || !IsValid(State->BaselineNode)
		|| !State->AcceptedValues.Contains(Name))
	{
		Reason = TEXT("Runtime node unavailable");
		return false;
	}
	FProperty* Property = FindFProperty<FProperty>(State->EditingNode->GetClass(), Name);
	if (!Property)
	{
		Reason = TEXT("Runtime node property unavailable");
		return false;
	}
	if (!CanEditProperty(Name, Reason))
	{
		CopyValue(Property, State->AcceptedNode.Get(), State->EditingNode.Get());
		return false;
	}
	if (!WriteRuntimeProperty(*State, Name, State->EditingNode.Get(), false))
	{
		Reason = TEXT("Runtime node changed, or actor reference has no counterpart in the selected PIE world");
		CopyValue(Property, State->AcceptedNode.Get(), State->EditingNode.Get());
		return false;
	}
	CopyValue(Property, State->EditingNode.Get(), State->AcceptedNode.Get());
	State->ScrubbedPieSignatures.Remove(Name);
	State->AcceptedValues[Name] = Signature(Property, State->EditingNode.Get());
	State->OverrideProperties.Add(Name);
	if (Signature(Property, State->EditingNode.Get()) == Signature(Property, State->BaselineNode.Get())) State->ChangedProperties.Remove(Name);
	else State->ChangedProperties.Add(Name);
	return true;
}
void FComposableCameraLiveEditSession::CaptureSourceValues(FNodeState& State)
{
	const auto* Asset = SourceAsset.Get();
	const auto* Template = State.SourceTemplate.Get();
	if (!IsValid(Asset) || !IsValid(Template)) return;
	State.bSourceMuted = Template->bIsMuted;
	for (const auto& Pair : State.AcceptedValues)
	{
		const FProperty* Property = FindFProperty<FProperty>(Template->GetClass(), Pair.Key);
		if (!Property) continue;
		State.SourceDefaults.Add(Pair.Key, SourceDefault(Asset, Template, Pair.Key));
		State.SourceValues.Add(Pair.Key, Signature(Property, Template));
	}
}
bool FComposableCameraLiveEditSession::ApplyToAsset(FString& Reason)
{
	auto* Asset = SourceAsset.Get();
	if (!Asset || !HasChanges()) { Reason = TEXT("No pending changes or source asset unavailable"); return false; }

	// Phase 1: Pure read-only validation against Asset and any already-hydrated graph nodes.
	// Never rebuild or materialize Asset->EditorGraph before validation passes so failed Apply
	// leaves existing Comment/Reroute nodes and null EditorGraph completely untouched.
	auto* ExistingGraph = Cast<UComposableCameraNodeGraph>(Asset->EditorGraph);
	TArray<TStrongObjectPtr<UComposableCameraCameraNodeBase>> Candidates;
	Candidates.SetNum(Nodes.Num());
	for (int32 Index = 0; Index < Nodes.Num(); ++Index)
	{
		const FNodeState& State = Nodes[Index];
		if (State.ChangedProperties.IsEmpty() && !State.bMuteChanged) continue;
		const auto* Template = State.SourceTemplate.Get();
		if (!Template || !Asset->NodeTemplates.Contains(Template) || !IsValid(State.EditingNode) || !IsValid(State.BaselineNode)) { Reason = TEXT("Source node removed or rebuilt; pending values retained"); return false; }
		if (State.bMuteChanged && Template->bIsMuted != State.bSourceMuted) { Reason = TEXT("Source value changed since trial began; pending values retained"); return false; }
		Candidates[Index].Reset(DuplicateObject<UComposableCameraCameraNodeBase>(State.SourceTemplate.Get(), GetTransientPackage()));
		auto* Candidate = Candidates[Index].Get();
		Candidate->SetFlags(RF_Transient);
		Candidate->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
		if (State.bMuteChanged)
		{
			Candidate->bIsMuted = State.EditingNode->bIsMuted;
		}
		for (FName Name : State.ChangedProperties)
		{
			FProperty* Property = FindFProperty<FProperty>(Template->GetClass(), Name);
			const FString* SavedSourceDefault = State.SourceDefaults.Find(Name);
			const FString* SavedSourceValue = State.SourceValues.Find(Name);
			if (!IsLiveEditProperty(Property)
				|| !SavedSourceDefault
				|| !SavedSourceValue
				|| SourceDefault(Asset, Template, Name) != *SavedSourceDefault
				|| Signature(Property, Template) != *SavedSourceValue)
			{
				Reason = (!SavedSourceDefault || !SavedSourceValue)
					? TEXT("Source baseline snapshot missing for edited property (node class changed since trial began); pending values retained")
					: TEXT("Source value changed since trial began; pending values retained");
				return false;
			}
			if (const FString* ScrubbedSig = State.ScrubbedPieSignatures.Find(Name);
				ScrubbedSig && *ScrubbedSig == Signature(Property, State.EditingNode.Get()))
			{
				Reason = TEXT("An edited PIE-only actor/object was cleared when PIE ended. Choose an authoring actor/asset before Apply.");
				return false;
			}
			CopyValue(Property, State.EditingNode.Get(), Candidate);
			if (!RemapWorldReferences(Candidate, false, false, Camera.IsValid() ? Camera->GetWorld() : nullptr, Property)) { Reason = TEXT("An edited PIE-only actor/object has no saved counterpart. Choose an authoring actor/asset before Apply."); return false; }
		}
		const UComposableCameraNodeGraphNode* Target = nullptr;
		if (ExistingGraph)
		{
			for (const UEdGraphNode* Raw : ExistingGraph->Nodes)
			{
				const auto* Node = Cast<UComposableCameraNodeGraphNode>(Raw);
				if (Node && Node->NodeTemplate == Template) { Target = Node; break; }
			}
		}
		if (!PreservesDrivenPins(Asset, Template, Candidate, Target)) { Reason = TEXT("Apply would remove or change a wired / exposed pin. Reset this schema change first; pending values retained."); return false; }
	}

	// Phase 2: Prepare graph & resolve targets. Existing graph rebuilds are deferred until
	// inside the transaction so Undo / Cancel can roll them back atomically.
	UComposableCameraNodeGraph* Graph = ExistingGraph;
	bool bNeedsExistingGraphRebuild = false;
	TArray<UComposableCameraNodeGraphNode*> Targets;

	auto ResolveTargets = [&](UComposableCameraNodeGraph* InGraph, bool bValidateDrivenPins) -> bool
	{
		Targets.Reset();
		Targets.Reserve(Nodes.Num());
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			const FNodeState& State = Nodes[Index];
			UComposableCameraNodeGraphNode* Target = nullptr;
			if (!State.ChangedProperties.IsEmpty() || State.bMuteChanged)
			{
				for (UEdGraphNode* Raw : InGraph->Nodes)
				{
					auto* Node = Cast<UComposableCameraNodeGraphNode>(Raw);
					if (Node && Node->NodeTemplate == State.SourceTemplate.Get()) { Target = Node; break; }
				}
				if (!Target)
				{
					Reason = TEXT("Source graph node unavailable; pending values retained");
					return false;
				}
				if (bValidateDrivenPins && !PreservesDrivenPins(Asset, State.SourceTemplate.Get(), Candidates[Index].Get(), Target))
				{
					Reason = TEXT("Apply would remove or change a wired / exposed pin. Reset this schema change first; pending values retained.");
					return false;
				}
			}
			Targets.Add(Target);
		}
		return true;
	};

	// A lazily materialized graph is built and validated OUTSIDE the transaction and attached
	// only on success: it is derived from the unchanged asset, so Undo must keep it (with all
	// its nodes) instead of nulling EditorGraph out from under open editors / later Apply calls.
	// A failed validation simply discards it (never assigned).
	const bool bMaterializeGraph = (Graph == nullptr);
	if (bMaterializeGraph)
	{
		UComposableCameraNodeGraph* NewGraph = NewObject<UComposableCameraNodeGraph>(Asset, NAME_None, RF_Transactional);
		NewGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		NewGraph->OwningTypeAsset = Asset;
		NewGraph->RebuildFromTypeAsset();
		if (!ResolveTargets(NewGraph, /*bValidateDrivenPins=*/false))
		{
			return false;
		}
		Asset->EditorGraph = NewGraph;
		Graph = NewGraph;
	}

	// Graph hydration / rebuild / pin writes run inside the transaction so Undo and Phase 2
	// failures roll back graph state atomically.
	FScopedTransaction Transaction(LOCTEXT("ApplyTrial", "Apply PIE camera trial to asset"));
	if (bMaterializeGraph)
	{
		Asset->Modify();
		Graph->Modify();
	}
	else
	{
		Asset->Modify();
		Graph->Modify();
		if (Graph->HydrateFromTypeAsset())
		{
			if (!ResolveTargets(Graph, /*bValidateDrivenPins=*/true))
			{
				Transaction.Cancel();
				return false;
			}
		}
		else
		{
			bNeedsExistingGraphRebuild = true;
		}
	}

	if (bNeedsExistingGraphRebuild)
	{
		Graph->RebuildFromTypeAsset();
		if (!ResolveTargets(Graph, /*bValidateDrivenPins=*/false))
		{
			Transaction.Cancel();
			return false;
		}
	}
	{
		TGuardValue<bool> SyncGuard(Graph->bIsSyncingToTypeAsset, true);
		for (int32 Index = 0; Index < Nodes.Num(); ++Index)
		{
			FNodeState& State = Nodes[Index];
			if (!Targets[Index]) continue;
			Targets[Index]->Modify();
			auto* Template = State.SourceTemplate.Get();
			Template->Modify();
			if (State.bMuteChanged)
			{
				Template->bIsMuted = Candidates[Index]->bIsMuted;
			}
			for (FName Name : State.ChangedProperties)
			{
				FProperty* Property = FindFProperty<FProperty>(Template->GetClass(), Name);
				CopyValue(Property, Candidates[Index].Get(), Template);
				FComposableCameraNodePinDeclaration Pin;
				if (FindPin(Template, Property, Pin) && Pin.PinType != EComposableCameraPinType::Delegate)
					Targets[Index]->SetPinDefaultOverride(Name, ExportValue(Property, Template));
				if (Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
				{
					TArray<FComposableCameraNodePinDeclaration> Pins;
					Template->GatherAllPinDeclarations(Pins);
					const FString RootPrefix = Name.ToString() + TEXT(".");
					for (const auto& ChildPin : Pins)
					{
						if (ChildPin.Direction != EComposableCameraPinDirection::Input
							|| ChildPin.PinType == EComposableCameraPinType::Delegate)
						{
							continue;
						}
						const FString ChildPinStr = ChildPin.PinName.ToString();
						if (!ChildPinStr.StartsWith(RootPrefix))
						{
							continue;
						}
						FProperty* LeafProp = nullptr;
						void* LeafContainer = nullptr;
						if (ResolveEditablePropertyPath(Template->GetClass(), Template, ChildPinStr, LeafProp, LeafContainer) && LeafProp)
						{
							const UObject* LeafOwner = Cast<UObject>(static_cast<UObject*>(nullptr));
							(void)LeafOwner;
							Targets[Index]->SetPinDefaultOverride(ChildPin.PinName, ExportValueFromContainer(LeafProp, LeafContainer, Template));
						}
					}
					Targets[Index]->PruneObsoletePinOverrides(Name);
				}
			}
			Targets[Index]->ReconstructPins();
		}
	}
	Graph->SyncAndNotifyGraphChanged();
	Asset->PostEditChange();
	Asset->MarkPackageDirty();
	for (FNodeState& State : Nodes)
	{
		if (IsValid(State.EditingNode) && IsValid(State.BaselineNode))
		{
			for (FName Name : State.ChangedProperties)
			{
				if (FProperty* Property = FindFProperty<FProperty>(State.EditingNode->GetClass(), Name))
				{
					CopyValue(Property, State.EditingNode.Get(), State.BaselineNode.Get());
				}
			}
			if (State.bMuteChanged)
			{
				State.bBaselineMuted = State.EditingNode->bIsMuted;
				State.BaselineNode->bIsMuted = State.bBaselineMuted;
			}
		}
		State.ChangedProperties.Reset();
		State.ScrubbedPieSignatures.Reset();
		State.bMuteChanged = false;
		CaptureSourceValues(State);
	}
	Reason = TEXT("Applied authoring defaults. Save the asset. Trial stays active; Reset resumes graph / Modifier drivers.");
	return true;
}
bool FComposableCameraLiveEditSession::Reset()
{
	for (FNodeState& State : Nodes)
	{
		const bool bHasValidProxies = IsValid(State.EditingNode) && IsValid(State.BaselineNode) && IsValid(State.AcceptedNode);
		if (State.bMuteOverridden)
		{
			if (IsLive() && State.SourceTemplate.IsValid())
			{
				FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
				if (Eval.GetCameraNodeTemplate(State.RuntimeIndex) == State.SourceTemplate.Get())
				{
					Eval.SetCameraNodeMuted(State.RuntimeIndex, State.bBaselineMuted);
				}
			}
			if (IsValid(State.EditingNode)) State.EditingNode->bIsMuted = State.bBaselineMuted;
			if (IsValid(State.AcceptedNode)) State.AcceptedNode->bIsMuted = State.bBaselineMuted;
			if (IsValid(State.BaselineNode)) State.BaselineNode->bIsMuted = State.bBaselineMuted;
			State.bMuteChanged = false;
			State.bMuteOverridden = false;
		}
		for (FName Name : State.OverrideProperties.Array())
		{
			if (!bHasValidProxies)
			{
				if (IsLive() && State.SourceTemplate.IsValid())
				{
					FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
					if (Eval.GetCameraNodeTemplate(State.RuntimeIndex) == State.SourceTemplate.Get())
					{
						Eval.RemoveNodeLiveEditProperty(State.RuntimeIndex, Name);
						Eval.RefreshNodeLiveEditState(State.RuntimeIndex, Name);
					}
				}
				State.ChangedProperties.Remove(Name);
				State.OverrideProperties.Remove(Name);
				continue;
			}
			const bool bWroteRuntime = IsLive() && WriteRuntimeProperty(State, Name, State.BaselineNode.Get(), true);
			FProperty* Property = FindFProperty<FProperty>(State.EditingNode->GetClass(), Name);
			if (!Property)
			{
				State.ChangedProperties.Remove(Name);
				State.OverrideProperties.Remove(Name);
				continue;
			}
			if (bWroteRuntime)
			{
				if (State.RuntimeNode.IsValid())
				{
					CopyValue(Property, State.RuntimeNode.Get(), State.EditingNode.Get());
					FComposableCameraNodePinDeclaration Pin;
					if (FindPin(State.RuntimeNode.Get(), Property, Pin) && !State.RuntimeNode->HasModifierOverrideFieldOffset(Property->GetOffset_ForInternal()))
						State.RuntimeNode->TryCopyUnderlyingInputPinToProperty(Pin, Property, State.EditingNode.Get());
				}
				else if (Camera.IsValid())
				{
					const FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
					const FComposableCameraNodeEvaluator* NodeEval = Eval.GetCameraNodeEvaluator(State.RuntimeIndex);
					const UComposableCameraCameraNodeBase* EffectiveTemplate = NodeEval ? NodeEval->GetEffectiveTemplateBase() : State.SourceTemplate.Get();
					if (EffectiveTemplate)
					{
						CopyValue(Property, const_cast<UComposableCameraCameraNodeBase*>(EffectiveTemplate), State.EditingNode.Get());
					}
					SyncUnderlyingPinsToProxy(Eval.OwnedRuntimeDataBlock.Get(), State.RuntimeIndex, Property, State.EditingNode.Get());
				}
				RemapWorldReferences(State.EditingNode.Get(), false, false, nullptr, Property);
			}
			else
			{
				CopyValue(Property, State.BaselineNode.Get(), State.EditingNode.Get());
			}
			CopyValue(Property, State.EditingNode.Get(), State.BaselineNode.Get());
			CopyValue(Property, State.BaselineNode.Get(), State.AcceptedNode.Get());
			State.AcceptedValues.FindOrAdd(Name) = Signature(Property, State.EditingNode.Get());
			State.ChangedProperties.Remove(Name);
			State.OverrideProperties.Remove(Name);
			State.ScrubbedPieSignatures.Remove(Name);
		}
	}
	if (HasOverrides()) return false;
	// Undo / concurrent source edits invalidate old conflict snapshots. A complete
	// Reset starts a fresh trial against the current authoring state.
	for (FNodeState& State : Nodes) CaptureSourceValues(State);
	return true;
}
void FComposableCameraLiveEditSession::DetachRuntime()
{
	UWorld* SourceWorld = Camera.IsValid() ? Camera->GetWorld() : nullptr;
	Camera.Reset();
	for (auto& Node : RuntimeNodes) Node.Reset();
	for (FNodeState& State : Nodes)
	{
		State.RuntimeNode.Reset();
		// Record per-property PIE-only scrubs on the editing proxy so a post-PIE Apply never
		// silently overwrites authored Editor references with the cleared (null) value.
		if (UComposableCameraCameraNodeBase* Editing = State.EditingNode.Get(); IsValid(Editing))
		{
			for (FName Name : State.ChangedProperties)
			{
				if (FProperty* Prop = FindFProperty<FProperty>(Editing->GetClass(), Name))
				{
					if (!RemapWorldReferences(Editing, false, true, SourceWorld, Prop))
					{
						State.ScrubbedPieSignatures.Add(Name, Signature(Prop, Editing));
					}
				}
			}
		}
		for (auto* Proxy : { State.EditingNode.Get(), State.BaselineNode.Get(), State.AcceptedNode.Get() })
		{
			if (IsValid(Proxy))
			{
				RemapWorldReferences(Proxy, false, true, SourceWorld);
			}
		}
	}
}
FString FComposableCameraLiveEditSession::DescribeProperties() const
{
	return IsLive() ? TEXT("All editable Start-chain parameters. Trial overrides wires / Modifiers; Reset resumes their current values.") : TEXT("Choose a PIE camera. Only Start-chain nodes appear; pending defaults can be applied after PIE.");
}
void FComposableCameraLiveEditSession::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (FNodeState& State : Nodes)
	{
		Collector.AddReferencedObject(State.EditingNode);
		Collector.AddReferencedObject(State.BaselineNode);
		Collector.AddReferencedObject(State.AcceptedNode);
	}
}
#undef LOCTEXT_NAMESPACE
