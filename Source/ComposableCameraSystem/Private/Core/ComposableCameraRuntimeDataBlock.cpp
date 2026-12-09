// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraRuntimeDataBlock.h"

#include "Templates/AlignmentTemplates.h"
#include "UObject/GCObject.h"
#include "UObject/UObjectGlobals.h"

int32 FComposableCameraRuntimeDataBlock::GetOrAllocateOverrideSlot(
	TMap<FComposableCameraPinKey, int32>& OverrideMap,
	const FComposableCameraPinKey& Key,
	EComposableCameraPinType PinType,
	UScriptStruct* StructType)
{
	if (const int32* Existing = OverrideMap.Find(Key))
	{
		if (const FSlotShape* Shape = SlotShapes.Find(*Existing))
		{
			if (Shape->PinType == PinType
				&& (PinType != EComposableCameraPinType::Struct || Shape->StructType == StructType))
			{
				return *Existing;
			}
		}
	}

	if (PinType == EComposableCameraPinType::Struct
		&& StructType != nullptr
		&& !IsBytewiseSafeStruct(StructType))
	{
		const int32 StructOffset = RegisterStructSlot(StructType);
		SlotShapes.Add(StructOffset, FSlotShape{ PinType, /*Size=*/0, StructType });
		OverrideMap.Add(Key, StructOffset);
		return StructOffset;
	}

	const int32 Size = GetPinTypeSize(PinType, StructType);
	const int32 Alignment = GetPinTypeAlignment(PinType, StructType);
	if (Size <= 0)
	{
		return INDEX_NONE;
	}

	int32 BaseOffset = FMath::Max(TotalSize, Storage.Num());
	if (Alignment > 1)
	{
		BaseOffset = Align(BaseOffset, Alignment);
	}
	const int32 NewEnd = BaseOffset + Size;
	if (Storage.Num() < NewEnd)
	{
		Storage.SetNumZeroed(NewEnd);
	}
	TotalSize = Storage.Num();

	RegisterReferenceSlot(PinType, BaseOffset);
	UScriptStruct* RecordStructType = (PinType == EComposableCameraPinType::Struct) ? StructType : nullptr;
	SlotShapes.Add(BaseOffset, FSlotShape{ PinType, Size, RecordStructType });
	OverrideMap.Add(Key, BaseOffset);
	return BaseOffset;
}

void FComposableCameraRuntimeDataBlock::RegisterReferenceSlot(EComposableCameraPinType PinType, int32 Offset)
{
	if (Offset < 0)
	{
		return;
	}
	// Struct slots own their own GC story via AddPropertyReferencesWithStructARO
	// in AddReferencedObjects -- don't double-track them in the Actor / Object
	// mirror maps. Mirror maps are scoped to raw-pointer slots in Storage.
	if (IsStructSlotOffset(Offset))
	{
		return;
	}

	if (PinType == EComposableCameraPinType::Actor)
	{
		ActorReferenceSlots.Add(Offset, nullptr);
	}
	else if (PinType == EComposableCameraPinType::Object)
	{
		ObjectReferenceSlots.Add(Offset, nullptr);
	}
}

void FComposableCameraRuntimeDataBlock::RefreshReferenceSlot(int32 Offset)
{
	// Only export canonical references. Importing this snapshot after GC would
	// resurrect an eliminated pointer. All reference writes use WriteValue.
	if (IsStructSlotOffset(Offset))
	{
		return;
	}

	if (ActorReferenceSlots.Num() == 0 && ObjectReferenceSlots.Num() == 0)
	{
		return;
	}

	if (TObjectPtr<AActor>* ActorSlot = ActorReferenceSlots.Find(Offset))
	{
		AActor* ActorValue = ActorSlot->Get();
		if (Offset >= 0 && Offset + static_cast<int32>(sizeof(AActor*)) <= Storage.Num())
		{
			FMemory::Memcpy(Storage.GetData() + Offset, &ActorValue, sizeof(AActor*));
		}
	}

	if (TObjectPtr<UObject>* ObjectSlot = ObjectReferenceSlots.Find(Offset))
	{
		UObject* ObjectValue = ObjectSlot->Get();
		if (Offset >= 0 && Offset + static_cast<int32>(sizeof(UObject*)) <= Storage.Num())
		{
			FMemory::Memcpy(Storage.GetData() + Offset, &ObjectValue, sizeof(UObject*));
		}
	}
}

void FComposableCameraRuntimeDataBlock::RefreshAllReferenceSlots()
{
	for (const auto& Pair : ActorReferenceSlots)
	{
		RefreshReferenceSlot(Pair.Key);
	}
	for (const auto& Pair : ObjectReferenceSlots)
	{
		RefreshReferenceSlot(Pair.Key);
	}
}

void FComposableCameraRuntimeDataBlock::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (auto& Pair : ActorReferenceSlots)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
	for (auto& Pair : ObjectReferenceSlots)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
	// Struct slots: two refs per slot to keep GC-safe.
	//
	//  (a) The slot's STORAGE -`AddPropertyReferencesWithStructARO` walks
	//      the script-struct's reflected property graph so embedded
	//      UObject / Actor references inside the user's USTRUCT are kept
	//      alive. FInstancedStruct itself is not a UObject; this ARO API
	//      is the only path to surface those.
	//
	//  (b) The slot's TYPE. The `UScriptStruct*` itself. For Blueprint
	//      `UserDefinedStruct` types (which ARE GC-eligible. Unlike
	//      native USTRUCTs which live in the type registry forever), the
	//      runtime DataBlock is NOT a UPROPERTY container, and even
	//      though the camera now strongly owns its `SourceTypeAsset`
	//      (`TObjectPtr<UComposableCameraTypeAsset>`), the type asset's
	//      strong ref does not transitively keep individual
	//      UserDefinedStruct slot types alive. Those are independent
	//      asset references reachable from the type asset's reflected
	//      pin metadata only. The runtime DataBlock has to mark slot
	//      types itself; a GC pass would otherwise reclaim a
	//      UserDefinedStruct mid-blend and the next
	//      `Slot.GetScriptStruct()` / `CopyScriptStruct(...)` would
	//      dereference a freed type pointer. Heap corruption inside
	//      the property walk. Using a `TObjectPtr<UScriptStruct>` local
	//      satisfies the C4996-clean overload of `AddReferencedObject`.
	for (FInstancedStruct& Slot : StructSlots)
	{
		if (Slot.IsValid())
		{
			if (const UScriptStruct* ConstStruct = Slot.GetScriptStruct())
			{
				// AddReferencedObject expects a non-const ref; the slot's
				// type identity stays the same across the call (collector
				// only marks reachable in the mark phase, doesn't mutate).
				TObjectPtr<UScriptStruct> TypeRef = const_cast<UScriptStruct*>(ConstStruct);
				Collector.AddReferencedObject(TypeRef);
				Collector.AddPropertyReferencesWithStructARO(ConstStruct, Slot.GetMutableMemory());
			}
		}
	}

	// SlotShapes.StructType: walk and mark each recorded UScriptStruct so
	// shape metadata stays valid even for slots that aren't currently
	// populated in StructSlots (e.g. an exposed-parameter slot whose value
	// hasn't been assigned this activation). Same UserDefinedStruct
	// concern as above.
	for (auto& Pair : SlotShapes)
	{
		if (Pair.Value.StructType)
		{
			Collector.AddReferencedObject(Pair.Value.StructType);
		}
	}

	for (auto& Pair : ResetSeedActorRefs)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
	for (auto& Pair : ResetSeedObjectRefs)
	{
		Collector.AddReferencedObject(Pair.Value);
	}
	for (FInstancedStruct& Slot : ResetSeedStructSlots)
	{
		if (Slot.IsValid())
		{
			if (const UScriptStruct* ConstStruct = Slot.GetScriptStruct())
			{
				TObjectPtr<UScriptStruct> TypeRef = const_cast<UScriptStruct*>(ConstStruct);
				Collector.AddReferencedObject(TypeRef);
				Collector.AddPropertyReferencesWithStructARO(ConstStruct, Slot.GetMutableMemory());
			}
		}
	}
}
