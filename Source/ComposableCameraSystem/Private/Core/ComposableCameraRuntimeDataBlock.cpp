// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraRuntimeDataBlock.h"

#include "Templates/AlignmentTemplates.h"
#include "UObject/GCObject.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "StructUtils/UserDefinedStruct.h"
#endif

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
			const bool bExpectStructSlot = (PinType == EComposableCameraPinType::Struct
				&& StructType != nullptr
				&& !IsBytewiseSafeStruct(StructType));
			const bool bExistingIsStructSlot = IsStructSlotOffset(*Existing);
			const int32 ExpectedByteSize = bExpectStructSlot ? 0 : GetPinTypeSize(PinType, StructType);
			const bool bByteShapeMatches = bExpectStructSlot
				|| (ExpectedByteSize > 0
					&& Shape->Size == ExpectedByteSize
					&& *Existing >= 0
					&& *Existing + ExpectedByteSize <= Storage.Num());

			if (Shape->PinType == PinType
				&& (PinType != EComposableCameraPinType::Struct || Shape->StructType == StructType)
				&& bExistingIsStructSlot == bExpectStructSlot
				&& bByteShapeMatches)
			{
				if (bExistingIsStructSlot && StructType != nullptr)
				{
					const int32 SlotIdx = GetStructSlotIndex(*Existing);
					if (StructSlots.IsValidIndex(SlotIdx)
						&& (!StructSlots[SlotIdx].IsValid() || StructSlots[SlotIdx].GetScriptStruct() != StructType))
					{
						StructSlots[SlotIdx].InitializeAs(StructType);
					}
				}
				return *Existing;
			}
		}
		// Existing entry has a mismatched shape, storage class, or byte size; release it so its slot & strong refs are not leaked.
		ReleaseOverrideSlot(OverrideMap, Key);
	}

	if (PinType == EComposableCameraPinType::Struct
		&& StructType != nullptr
		&& !IsBytewiseSafeStruct(StructType))
	{
		for (int32 FreeIdx = FreeOverrideSlots.Num() - 1; FreeIdx >= 0; --FreeIdx)
		{
			const FReleasedOverrideSlot& Free = FreeOverrideSlots[FreeIdx];
			if (Free.bIsStructSlot && Free.PinType == PinType && Free.StructType == StructType)
			{
				const int32 ReuseOffset = Free.Offset;
				const int32 SlotIdx = GetStructSlotIndex(ReuseOffset);
				if (IsStructSlotOffset(ReuseOffset) && StructSlots.IsValidIndex(SlotIdx))
				{
					FreeOverrideSlots.RemoveAtSwap(FreeIdx, 1, EAllowShrinking::No);
					StructSlots[SlotIdx].InitializeAs(StructType);
					SlotShapes.Add(ReuseOffset, FSlotShape{ PinType, /*Size=*/0, StructType });
					OverrideMap.Add(Key, ReuseOffset);
					return ReuseOffset;
				}
			}
		}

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

	UScriptStruct* RecordStructType = (PinType == EComposableCameraPinType::Struct) ? StructType : nullptr;
	for (int32 FreeIdx = FreeOverrideSlots.Num() - 1; FreeIdx >= 0; --FreeIdx)
	{
		const FReleasedOverrideSlot& Free = FreeOverrideSlots[FreeIdx];
		if (!Free.bIsStructSlot
			&& Free.PinType == PinType
			&& Free.Size == Size
			&& Free.StructType == RecordStructType
			&& Free.Offset >= 0
			&& Free.Offset + Size <= Storage.Num())
		{
			const int32 ReuseOffset = Free.Offset;
			FreeOverrideSlots.RemoveAtSwap(FreeIdx, 1, EAllowShrinking::No);
			FMemory::Memzero(Storage.GetData() + ReuseOffset, Size);
			RegisterReferenceSlot(PinType, ReuseOffset);
			SlotShapes.Add(ReuseOffset, FSlotShape{ PinType, Size, RecordStructType });
			OverrideMap.Add(Key, ReuseOffset);
			return ReuseOffset;
		}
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
	SlotShapes.Add(BaseOffset, FSlotShape{ PinType, Size, RecordStructType });
	OverrideMap.Add(Key, BaseOffset);
	return BaseOffset;
}

void FComposableCameraRuntimeDataBlock::ReleaseOverrideSlot(
	TMap<FComposableCameraPinKey, int32>& OverrideMap,
	const FComposableCameraPinKey& Key)
{
	int32 Offset = INDEX_NONE;
	if (!OverrideMap.RemoveAndCopyValue(Key, Offset) || Offset < 0)
	{
		return;
	}

	const FSlotShape* Shape = SlotShapes.Find(Offset);
	if (!Shape)
	{
		return;
	}

	const EComposableCameraPinType PinType = Shape->PinType;
	const int32 Size = Shape->Size;
	UScriptStruct* StructType = Shape->StructType.Get();
	const bool bIsStructSlot = IsStructSlotOffset(Offset);

	if (bIsStructSlot)
	{
		const int32 SlotIdx = GetStructSlotIndex(Offset);
		if (StructSlots.IsValidIndex(SlotIdx))
		{
			StructSlots[SlotIdx].Reset();
		}
	}
	else
	{
		if (PinType == EComposableCameraPinType::Actor)
		{
			if (TObjectPtr<AActor>* ActorSlot = ActorReferenceSlots.Find(Offset))
			{
				*ActorSlot = nullptr;
			}
		}
		else if (PinType == EComposableCameraPinType::Object)
		{
			if (TObjectPtr<UObject>* ObjectSlot = ObjectReferenceSlots.Find(Offset))
			{
				*ObjectSlot = nullptr;
			}
		}

		if (Size > 0 && Offset + Size <= Storage.Num())
		{
			FMemory::Memzero(Storage.GetData() + Offset, Size);
		}
	}

	const bool bRecycleSlot = bIsStructSlot
		|| PinType != EComposableCameraPinType::Struct
		|| (StructType != nullptr && IsBytewiseSafeStruct(StructType) && Size == StructType->GetStructureSize());

	if (!bRecycleSlot)
	{
		SlotShapes.Remove(Offset);
		return;
	}

	const bool bAlreadyQueued = FreeOverrideSlots.ContainsByPredicate(
		[Offset](const FReleasedOverrideSlot& Entry) { return Entry.Offset == Offset; });
	if (!bAlreadyQueued)
	{
		FReleasedOverrideSlot Released;
		Released.Offset = Offset;
		Released.PinType = PinType;
		Released.Size = Size;
		Released.StructType = StructType;
		Released.bIsStructSlot = bIsStructSlot;
		FreeOverrideSlots.Add(MoveTemp(Released));
	}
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

bool FComposableCameraRuntimeDataBlock::CopySlotFrom(
	const FComposableCameraRuntimeDataBlock& SourceBlock,
	int32 SourceOffset,
	int32 DestOffset)
{
	if (SourceOffset < 0 || DestOffset < 0)
	{
		return false;
	}

	const FSlotShape* SrcShape = SourceBlock.SlotShapes.Find(SourceOffset);
	const FSlotShape* DstShape = SlotShapes.Find(DestOffset);
	if (!SrcShape || !DstShape
		|| SrcShape->PinType != DstShape->PinType
		|| SrcShape->Size != DstShape->Size
		|| SrcShape->StructType != DstShape->StructType)
	{
		return false;
	}

	// Non-POD struct slot path
	if (SourceBlock.IsStructSlotOffset(SourceOffset) || IsStructSlotOffset(DestOffset))
	{
		if (!SourceBlock.IsStructSlotOffset(SourceOffset) || !IsStructSlotOffset(DestOffset))
		{
			return false;
		}
		const UScriptStruct* ExpectedStruct = DstShape->StructType.Get();
		const FInstancedStruct* SrcStruct = SourceBlock.TryGetStructSlot(SourceOffset, ExpectedStruct);
		FInstancedStruct* DstStruct = TryGetStructSlotMutable(DestOffset, ExpectedStruct);
		if (!ExpectedStruct || !SrcStruct || !DstStruct)
		{
			return false;
		}
		ExpectedStruct->CopyScriptStruct(DstStruct->GetMutableMemory(), SrcStruct->GetMemory());
		return true;
	}

	const int32 ByteSize = DstShape->Size;
	if (ByteSize <= 0
		|| SourceOffset + ByteSize > SourceBlock.Storage.Num()
		|| DestOffset + ByteSize > Storage.Num())
	{
		return false;
	}

	// Canonical Actor / Object reference tables (never reconstruct pointers from raw Storage bytes!)
	if (DstShape->PinType == EComposableCameraPinType::Actor)
	{
		const TObjectPtr<AActor>* SrcActor = SourceBlock.ActorReferenceSlots.Find(SourceOffset);
		TObjectPtr<AActor>* DstActor = ActorReferenceSlots.Find(DestOffset);
		if (!SrcActor || !DstActor)
		{
			return false;
		}
		*DstActor = *SrcActor;
		RefreshReferenceSlot(DestOffset);
		return true;
	}
	if (DstShape->PinType == EComposableCameraPinType::Object)
	{
		const TObjectPtr<UObject>* SrcObj = SourceBlock.ObjectReferenceSlots.Find(SourceOffset);
		TObjectPtr<UObject>* DstObj = ObjectReferenceSlots.Find(DestOffset);
		if (!SrcObj || !DstObj)
		{
			return false;
		}
		*DstObj = *SrcObj;
		RefreshReferenceSlot(DestOffset);
		return true;
	}

	if (DstShape->PinType == EComposableCameraPinType::Struct)
	{
		const UScriptStruct* PodStruct = DstShape->StructType.Get();
		if (!PodStruct || !IsBytewiseSafeStruct(PodStruct) || PodStruct->GetStructureSize() != ByteSize)
		{
			return false;
		}
	}

	FMemory::Memcpy(Storage.GetData() + DestOffset, SourceBlock.Storage.GetData() + SourceOffset, ByteSize);
	return true;
}

bool FComposableCameraRuntimeDataBlock::CopySlotFromIncludingResetSeed(
	const FComposableCameraRuntimeDataBlock& SourceBlock,
	int32 SourceOffset,
	int32 DestOffset)
{
	if (!CopySlotFrom(SourceBlock, SourceOffset, DestOffset))
	{
		return false;
	}

	if (IsStructSlotOffset(DestOffset))
	{
		const int32 SlotIdx = GetStructSlotIndex(DestOffset);
		if (StructSlots.IsValidIndex(SlotIdx) && ResetSeedStructSlots.IsValidIndex(SlotIdx))
		{
			const FInstancedStruct& LiveSlot = StructSlots[SlotIdx];
			FInstancedStruct& ResetSlot = ResetSeedStructSlots[SlotIdx];
			if (LiveSlot.IsValid() && ResetSlot.IsValid() && LiveSlot.GetScriptStruct() == ResetSlot.GetScriptStruct())
			{
				ResetSlot.GetScriptStruct()->CopyScriptStruct(ResetSlot.GetMutableMemory(), LiveSlot.GetMemory());
			}
		}
		return true;
	}

	const FSlotShape* DstShape = SlotShapes.Find(DestOffset);
	if (!DstShape)
	{
		return true;
	}

	if (DstShape->PinType == EComposableCameraPinType::Actor)
	{
		if (const TObjectPtr<AActor>* LiveActor = ActorReferenceSlots.Find(DestOffset))
		{
			if (TObjectPtr<AActor>* SeedActor = ResetSeedActorRefs.Find(DestOffset))
			{
				*SeedActor = *LiveActor;
			}
			else
			{
				ResetSeedActorRefs.Add(DestOffset, *LiveActor);
			}
		}
		return true;
	}

	if (DstShape->PinType == EComposableCameraPinType::Object)
	{
		if (const TObjectPtr<UObject>* LiveObj = ObjectReferenceSlots.Find(DestOffset))
		{
			if (TObjectPtr<UObject>* SeedObj = ResetSeedObjectRefs.Find(DestOffset))
			{
				*SeedObj = *LiveObj;
			}
			else
			{
				ResetSeedObjectRefs.Add(DestOffset, *LiveObj);
			}
		}
		return true;
	}

	if (DstShape->Size > 0
		&& DestOffset >= 0
		&& DestOffset + DstShape->Size <= Storage.Num()
		&& DestOffset + DstShape->Size <= ResetSeedStorage.Num())
	{
		FMemory::Memcpy(
			ResetSeedStorage.GetData() + DestOffset,
			Storage.GetData() + DestOffset,
			DstShape->Size);
	}
	return true;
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
		Slot.AddStructReferencedObjects(Collector);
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

	for (FReleasedOverrideSlot& FreeSlot : FreeOverrideSlots)
	{
		if (FreeSlot.StructType)
		{
			Collector.AddReferencedObject(FreeSlot.StructType);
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
		Slot.AddStructReferencedObjects(Collector);
	}

	// DelegateBindings is not a UPROPERTY: surface bound targets so transient
	// listeners survive GC, and follow BP-reinstancing redirects (FArchiveReplaceObjectRef).
	for (auto& Pair : DelegateBindings)
	{
		if (UObject* Bound = Pair.Value.GetUObject())
		{
			TObjectPtr<UObject> StrongRef = Bound;
			Collector.AddReferencedObject(StrongRef);
			if (StrongRef.Get() != Bound)
			{
				if (UObject* Redirected = StrongRef.Get())
				{
					Pair.Value.BindUFunction(Redirected, Pair.Value.GetFunctionName());
				}
				else
				{
					Pair.Value.Unbind();
				}
			}
		}
	}
}

#if WITH_EDITOR
namespace ComposableCameraRuntimeDataBlockPrivate
{
	constexpr int32 MaxDynamicStructWalkDepth = 32;

	static bool MatchesStructOrPrimary(const UScriptStruct* A, const UScriptStruct* B)
	{
		if (!A || !B)
		{
			return false;
		}
		if (A == B || A->IsChildOf(B))
		{
			return true;
		}
#if WITH_EDITORONLY_DATA
		const UUserDefinedStruct* UdsA = Cast<UUserDefinedStruct>(A);
		const UUserDefinedStruct* UdsB = Cast<UUserDefinedStruct>(B);
		const UScriptStruct* PrimA = (UdsA && UdsA->PrimaryStruct.IsValid()) ? UdsA->PrimaryStruct.Get() : A;
		const UScriptStruct* PrimB = (UdsB && UdsB->PrimaryStruct.IsValid()) ? UdsB->PrimaryStruct.Get() : B;
		if (PrimA && PrimB && (PrimA == PrimB || PrimA->IsChildOf(PrimB)))
		{
			return true;
		}
#endif
		return false;
	}

	static bool DoesPropertyReferenceStruct(
		const FProperty* Prop,
		const UScriptStruct* Target,
		TSet<const UScriptStruct*>& Visited)
	{
		if (!Prop || !Target)
		{
			return false;
		}
		if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
		{
			return FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(StructProp->Struct.Get(), Target, Visited);
		}
		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(ArrayProp->Inner, Target, Visited);
		}
		if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(SetProp->ElementProp, Target, Visited);
		}
		if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(MapProp->KeyProp, Target, Visited)
				|| DoesPropertyReferenceStruct(MapProp->ValueProp, Target, Visited);
		}
		return false;
	}

	static bool DoesStructMemoryContainDynamicStructRef(
		const UStruct* StructType,
		const void* ContainerPtr,
		const UScriptStruct* Target,
		int32 Depth);

	static bool DoesPropertyMemoryContainDynamicStructRef(
		const FProperty* Prop,
		const void* ValuePtr,
		const UScriptStruct* Target,
		int32 Depth)
	{
		if (!Prop || !ValuePtr || !Target || Depth > MaxDynamicStructWalkDepth)
		{
			return false;
		}
		if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
		{
			const UScriptStruct* InnerStruct = StructProp->Struct.Get();
			if (!InnerStruct)
			{
				return false;
			}
			if (InnerStruct == FInstancedStruct::StaticStruct())
			{
				const FInstancedStruct* Nested = static_cast<const FInstancedStruct*>(ValuePtr);
				if (Nested && Nested->IsValid())
				{
					TSet<const UScriptStruct*> Visited;
					if (FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(Nested->GetScriptStruct(), Target, Visited))
					{
						return true;
					}
					return DoesStructMemoryContainDynamicStructRef(
						Nested->GetScriptStruct(), Nested->GetMemory(), Target, Depth + 1);
				}
				return false;
			}
			return DoesStructMemoryContainDynamicStructRef(InnerStruct, ValuePtr, Target, Depth + 1);
		}
		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
		{
			if (!ArrayProp->Inner)
			{
				return false;
			}
			FScriptArrayHelper Helper(ArrayProp, ValuePtr);
			for (int32 Index = 0; Index < Helper.Num(); ++Index)
			{
				if (DoesPropertyMemoryContainDynamicStructRef(ArrayProp->Inner, Helper.GetRawPtr(Index), Target, Depth + 1))
				{
					return true;
				}
			}
			return false;
		}
		if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
		{
			if (!SetProp->ElementProp)
			{
				return false;
			}
			FScriptSetHelper Helper(SetProp, ValuePtr);
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
			{
				if (Helper.IsValidIndex(Index)
					&& DoesPropertyMemoryContainDynamicStructRef(SetProp->ElementProp, Helper.GetElementPtr(Index), Target, Depth + 1))
				{
					return true;
				}
			}
			return false;
		}
		if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
		{
			FScriptMapHelper Helper(MapProp, ValuePtr);
			for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
			{
				if (!Helper.IsValidIndex(Index))
				{
					continue;
				}
				if (MapProp->KeyProp
					&& DoesPropertyMemoryContainDynamicStructRef(MapProp->KeyProp, Helper.GetKeyPtr(Index), Target, Depth + 1))
				{
					return true;
				}
				if (MapProp->ValueProp
					&& DoesPropertyMemoryContainDynamicStructRef(MapProp->ValueProp, Helper.GetValuePtr(Index), Target, Depth + 1))
				{
					return true;
				}
			}
			return false;
		}
		return false;
	}

	static bool DoesStructMemoryContainDynamicStructRef(
		const UStruct* StructType,
		const void* ContainerPtr,
		const UScriptStruct* Target,
		int32 Depth)
	{
		if (!StructType || !ContainerPtr || !Target || Depth > MaxDynamicStructWalkDepth)
		{
			return false;
		}
		for (TFieldIterator<FProperty> PropIt(StructType); PropIt; ++PropIt)
		{
			const FProperty* Prop = *PropIt;
			if (!Prop)
			{
				continue;
			}
			for (int32 ArrayIdx = 0; ArrayIdx < Prop->ArrayDim; ++ArrayIdx)
			{
				const void* ValuePtr = Prop->ContainerPtrToValuePtr<void>(ContainerPtr, ArrayIdx);
				if (DoesPropertyMemoryContainDynamicStructRef(Prop, ValuePtr, Target, Depth + 1))
				{
					return true;
				}
			}
		}
		return false;
	}
}

bool FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(
	const UScriptStruct* Candidate,
	const UScriptStruct* Target,
	TSet<const UScriptStruct*>& Visited)
{
	if (!Candidate || !Target)
	{
		return false;
	}
	if (ComposableCameraRuntimeDataBlockPrivate::MatchesStructOrPrimary(Candidate, Target))
	{
		return true;
	}
	if (!::IsValid(Candidate) || Visited.Contains(Candidate))
	{
		return false;
	}
	Visited.Add(Candidate);

#if WITH_EDITORONLY_DATA
	if (const UUserDefinedStruct* UdsCandidate = Cast<UUserDefinedStruct>(Candidate))
	{
		if (const UUserDefinedStruct* Primary = UdsCandidate->PrimaryStruct.Get();
			Primary && Primary != Candidate && DoesStructReferenceStruct(Primary, Target, Visited))
		{
			return true;
		}
	}
#endif

	for (TFieldIterator<FProperty> PropIt(Candidate); PropIt; ++PropIt)
	{
		if (ComposableCameraRuntimeDataBlockPrivate::DoesPropertyReferenceStruct(*PropIt, Target, Visited))
		{
			return true;
		}
	}
	return false;
}

bool FComposableCameraRuntimeDataBlock::DoesUStructReferenceStruct(
	const UStruct* Candidate,
	const UScriptStruct* Target,
	TSet<const UScriptStruct*>& Visited)
{
	if (!Candidate || !Target)
	{
		return false;
	}
	if (const UScriptStruct* AsScriptStruct = Cast<UScriptStruct>(Candidate))
	{
		return DoesStructReferenceStruct(AsScriptStruct, Target, Visited);
	}
	if (!::IsValid(Candidate))
	{
		return false;
	}
	for (TFieldIterator<FProperty> PropIt(Candidate); PropIt; ++PropIt)
	{
		if (ComposableCameraRuntimeDataBlockPrivate::DoesPropertyReferenceStruct(*PropIt, Target, Visited))
		{
			return true;
		}
	}
	return false;
}

bool FComposableCameraRuntimeDataBlock::DoesStructMemoryReferenceStruct(
	const UStruct* StructType,
	const void* StructMemory,
	const UScriptStruct* Target)
{
	if (!StructType || !Target)
	{
		return false;
	}
	TSet<const UScriptStruct*> Visited;
	if (DoesUStructReferenceStruct(StructType, Target, Visited))
	{
		return true;
	}
	if (!StructMemory)
	{
		return false;
	}
	return ComposableCameraRuntimeDataBlockPrivate::DoesStructMemoryContainDynamicStructRef(
		StructType, StructMemory, Target, 0);
}

bool FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(
	const FInstancedStruct& Slot,
	const UScriptStruct* Target)
{
	if (!Slot.IsValid())
	{
		return false;
	}
	if (!Target)
	{
		return true;
	}
	return DoesStructMemoryReferenceStruct(Slot.GetScriptStruct(), Slot.GetMemory(), Target);
}

bool FComposableCameraRuntimeDataBlock::DoesReferenceStruct(const UScriptStruct* Target) const
{
	if (!Target)
	{
		return !StructSlots.IsEmpty() || !ResetSeedStructSlots.IsEmpty();
	}

	TSet<const UScriptStruct*> Visited;
	for (const TPair<int32, FSlotShape>& Pair : SlotShapes)
	{
		if (Pair.Value.PinType == EComposableCameraPinType::Struct && Pair.Value.StructType)
		{
			Visited.Reset();
			if (DoesStructReferenceStruct(Pair.Value.StructType.Get(), Target, Visited))
			{
				return true;
			}
		}
	}
	for (const FInstancedStruct& Slot : StructSlots)
	{
		if (DoesInstancedStructReferenceStruct(Slot, Target))
		{
			return true;
		}
	}
	for (const FInstancedStruct& Slot : ResetSeedStructSlots)
	{
		if (DoesInstancedStructReferenceStruct(Slot, Target))
		{
			return true;
		}
	}
	for (const FReleasedOverrideSlot& FreeSlot : FreeOverrideSlots)
	{
		if (FreeSlot.StructType)
		{
			Visited.Reset();
			if (DoesStructReferenceStruct(FreeSlot.StructType.Get(), Target, Visited))
			{
				return true;
			}
		}
	}
	return false;
}

bool FComposableCameraRuntimeDataBlock::ResetStructSlotsForStructChange(const UScriptStruct* ChangedStruct)
{
	const bool bWildcard = (ChangedStruct == nullptr);
	bool bAnyReset = false;

	for (FInstancedStruct& Slot : StructSlots)
	{
		if (Slot.IsValid() && (bWildcard || DoesInstancedStructReferenceStruct(Slot, ChangedStruct)))
		{
			Slot.Reset();
			bAnyReset = true;
		}
	}
	for (FInstancedStruct& Slot : ResetSeedStructSlots)
	{
		if (Slot.IsValid() && (bWildcard || DoesInstancedStructReferenceStruct(Slot, ChangedStruct)))
		{
			Slot.Reset();
			bAnyReset = true;
		}
	}

	TSet<const UScriptStruct*> Visited;
	for (int32 FreeIdx = FreeOverrideSlots.Num() - 1; FreeIdx >= 0; --FreeIdx)
	{
		const UScriptStruct* FreeStruct = FreeOverrideSlots[FreeIdx].StructType.Get();
		if (FreeStruct)
		{
			Visited.Reset();
			if (bWildcard || DoesStructReferenceStruct(FreeStruct, ChangedStruct, Visited))
			{
				FreeOverrideSlots.RemoveAtSwap(FreeIdx, 1, EAllowShrinking::No);
				bAnyReset = true;
			}
		}
	}

	// Also sanitize any legacy/in-flight byte-storage Struct slots referencing ChangedStruct so
	// subsequent reads/writes can never memcpy stale struct bytes after layout mutation.
	TSet<int32> RemovedByteOffsets;
	for (auto It = SlotShapes.CreateIterator(); It; ++It)
	{
		const int32 Offset = It.Key();
		const FSlotShape& Shape = It.Value();
		if (IsStructSlotOffset(Offset) || Shape.PinType != EComposableCameraPinType::Struct)
		{
			continue;
		}

		bool bMatches = bWildcard;
		if (!bMatches && Shape.StructType)
		{
			Visited.Reset();
			bMatches = DoesStructReferenceStruct(Shape.StructType.Get(), ChangedStruct, Visited);
		}
		if (bMatches)
		{
			if (Offset >= 0 && Shape.Size > 0)
			{
				if (Offset + Shape.Size <= Storage.Num())
				{
					FMemory::Memzero(Storage.GetData() + Offset, Shape.Size);
				}
				if (Offset + Shape.Size <= ResetSeedStorage.Num())
				{
					FMemory::Memzero(ResetSeedStorage.GetData() + Offset, Shape.Size);
				}
			}
			RemovedByteOffsets.Add(Offset);
			It.RemoveCurrent();
			bAnyReset = true;
		}
	}

	if (!RemovedByteOffsets.IsEmpty())
	{
		for (auto It = ModifierOverrideOffsets.CreateIterator(); It; ++It)
		{
			if (RemovedByteOffsets.Contains(It.Value()))
			{
				It.RemoveCurrent();
			}
		}
		for (auto It = LiveEditOverrideOffsets.CreateIterator(); It; ++It)
		{
			if (RemovedByteOffsets.Contains(It.Value()))
			{
				It.RemoveCurrent();
			}
		}
	}

	return bAnyReset;
}
#endif
