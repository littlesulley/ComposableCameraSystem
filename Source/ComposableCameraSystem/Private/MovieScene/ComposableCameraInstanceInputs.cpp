// Copyright 2026 Sulley. All Rights Reserved.
#include "MovieScene/ComposableCameraInstanceData.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "UObject/UnrealType.h"

namespace UE::ComposableCameras::InstanceInputs
{
template<typename T>
static void CopyStruct(const FInstancedPropertyBag& Bag, FName Name, FComposableCameraRuntimeDataBlock& Block, int32 Offset)
{
	if (auto Value = Bag.GetValueStruct<T>(Name); Value.HasValue()) Block.WriteValue<T>(Offset, *Value.GetValue());
}
static void Apply(const FInstancedPropertyBag& Bag, FName Name, EComposableCameraPinType Type,
	UScriptStruct* Struct, UEnum* Enum, FComposableCameraRuntimeDataBlock& Block, int32 Offset)
{
	const auto* Shape = Block.SlotShapes.Find(Offset);
	if (!Shape || Shape->PinType != Type) return;
	switch (Type)
	{
	case EComposableCameraPinType::Bool: if (auto Value = Bag.GetValueBool(Name); Value.HasValue()) Block.WriteValue<bool>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Int32: if (auto Value = Bag.GetValueInt32(Name); Value.HasValue()) Block.WriteValue<int32>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Float: if (auto Value = Bag.GetValueFloat(Name); Value.HasValue()) Block.WriteValue<float>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Double: if (auto Value = Bag.GetValueDouble(Name); Value.HasValue()) Block.WriteValue<double>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Name: if (auto Value = Bag.GetValueName(Name); Value.HasValue()) Block.WriteValue<FName>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Enum: if (Enum) { if (auto Value = Bag.GetValueEnum(Name, Enum); Value.HasValue()) Block.WriteValue<int64>(Offset, Value.GetValue()); } break;
	case EComposableCameraPinType::Actor: if (auto Value = Bag.GetValueObject(Name, AActor::StaticClass()); Value.HasValue()) Block.WriteValue<AActor*>(Offset, Cast<AActor>(Value.GetValue())); break;
	case EComposableCameraPinType::Object: if (auto Value = Bag.GetValueObject(Name); Value.HasValue()) Block.WriteValue<UObject*>(Offset, Value.GetValue()); break;
	case EComposableCameraPinType::Vector2D: CopyStruct<FVector2D>(Bag, Name, Block, Offset); break;
	case EComposableCameraPinType::Vector3D: CopyStruct<FVector>(Bag, Name, Block, Offset); break;
	case EComposableCameraPinType::Vector4: CopyStruct<FVector4>(Bag, Name, Block, Offset); break;
	case EComposableCameraPinType::Rotator: CopyStruct<FRotator>(Bag, Name, Block, Offset); break;
	case EComposableCameraPinType::Transform: CopyStruct<FTransform>(Bag, Name, Block, Offset); break;
	case EComposableCameraPinType::Struct:
	{
		if (!Struct || Shape->StructType != Struct) break;
		auto Value = Bag.GetValueStruct(Name, Struct);
		if (!Value.HasValue() || Value.GetValue().GetScriptStruct() != Struct) break;
		if (Block.IsStructSlotOffset(Offset))
		{
			const int32 Index = Block.GetStructSlotIndex(Offset);
			if (!Block.StructSlots.IsValidIndex(Index)) break;
			FInstancedStruct& Slot = Block.StructSlots[Index];
			if (Slot.GetScriptStruct() != Struct) break;
			// Reuses the slot; a variable-sized member can allocate only when its authored
			// content grows. Numeric animation and object binding do not resize members.
			Struct->CopyScriptStruct(Slot.GetMutableMemory(), Value.GetValue().GetMemory());
		}
		else if (Shape->Size == Struct->GetStructureSize() && Offset >= 0 && Offset <= Block.Storage.Num() - Shape->Size)
		{
			uint8* DstPtr = Block.Storage.GetData() + Offset;
			const int32 Alignment = FMath::Max(1, Struct->GetMinAlignment());
			if (Shape->Size > 0 && (reinterpret_cast<UPTRINT>(DstPtr) % static_cast<UPTRINT>(Alignment)) != 0)
			{
				void* AlignedScratch = FMemory::Malloc(Shape->Size, Alignment);
				Struct->InitializeStruct(AlignedScratch);
				Struct->CopyScriptStruct(AlignedScratch, Value.GetValue().GetMemory());
				FMemory::Memcpy(DstPtr, AlignedScratch, Shape->Size);
				Struct->DestroyStruct(AlignedScratch);
				FMemory::Free(AlignedScratch);
			}
			else
			{
				Struct->CopyScriptStruct(DstPtr, Value.GetValue().GetMemory());
			}
		}
		break;
	}
	case EComposableCameraPinType::Delegate: break;
	default: break;
	}
}
static bool IsBagPropertyUnchanged(
	const FInstancedPropertyBag& CurrentBag,
	const FInstancedPropertyBag& PreviousBag,
	FName Name)
{
	const UPropertyBag* CurrStruct = CurrentBag.GetPropertyBagStruct();
	const UPropertyBag* PrevStruct = PreviousBag.GetPropertyBagStruct();
	if (!CurrStruct || !PrevStruct)
	{
		return false;
	}
	const FProperty* CurrProp = CurrStruct->FindPropertyByName(Name);
	const FProperty* PrevProp = PrevStruct->FindPropertyByName(Name);
	if (!CurrProp || !PrevProp || !CurrProp->SameType(PrevProp))
	{
		return false;
	}
	const FConstStructView CurrView = CurrentBag.GetValue();
	const FConstStructView PrevView = PreviousBag.GetValue();
	if (!CurrView.IsValid() || !PrevView.IsValid())
	{
		return false;
	}
	return CurrProp->Identical(
		CurrProp->ContainerPtrToValuePtr<void>(CurrView.GetMemory()),
		PrevProp->ContainerPtrToValuePtr<void>(PrevView.GetMemory()),
		PPF_None);
}

static void CopyBagPropertyToSnapshot(
	const FInstancedPropertyBag& CurrentBag,
	FInstancedPropertyBag& SnapshotBag,
	FName Name)
{
	const UPropertyBag* CurrStruct = CurrentBag.GetPropertyBagStruct();
	const UPropertyBag* SnapStruct = SnapshotBag.GetPropertyBagStruct();
	if (!CurrStruct)
	{
		return;
	}
	if (SnapStruct != CurrStruct)
	{
		SnapshotBag = CurrentBag;
		return;
	}
	const FProperty* Prop = CurrStruct->FindPropertyByName(Name);
	const FConstStructView CurrView = CurrentBag.GetValue();
	FStructView SnapView = SnapshotBag.GetMutableValue();
	if (Prop && CurrView.IsValid() && SnapView.IsValid())
	{
		Prop->CopyCompleteValue(
			Prop->ContainerPtrToValuePtr<void>(SnapView.GetMemory()),
			Prop->ContainerPtrToValuePtr<void>(CurrView.GetMemory()));
	}
}
}

void UComposableCameraInstanceData::ApplyInputs(
	FComposableCameraRuntimeDataBlock& Block,
	bool bApplyPersistentVariables,
	FInstancedPropertyBag* InOutLastAppliedVariables) const
{
	if (!Camera.TypeAsset) return;
	// First-wins slot ownership must match BuildRuntimeDataLayout / ApplyParameterBlockInternal:
	// duplicate ExposedParameters are skipped, and ExposedVariables never write a slot owned by a
	// same-named InternalVariable. Inline allocators keep this per-frame path allocation-free.
	auto CanOwnVariableSlot = [](const FComposableCameraInternalVariable& Var)
	{
		return !Var.VariableName.IsNone()
			&& Var.VariableType != EComposableCameraPinType::Delegate
			&& (Var.VariableType != EComposableCameraPinType::Struct || Var.StructType != nullptr);
	};
	TSet<FName, DefaultKeyFuncs<FName>, TInlineSetAllocator<16>> ClaimedParamNames;
	for (const auto& Parameter : Camera.TypeAsset->ExposedParameters)
	{
		if (Parameter.PinType == EComposableCameraPinType::Delegate
			|| (Parameter.PinType == EComposableCameraPinType::Struct && !Parameter.StructType))
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedParamNames.Add(Parameter.ParameterName, &bAlreadyClaimed);
		if (bAlreadyClaimed)
		{
			continue;
		}
		if (const int32* Offset = Block.ExposedParameterOffsets.Find(Parameter.ParameterName))
			UE::ComposableCameras::InstanceInputs::Apply(Camera.Parameters, Parameter.ParameterName, Parameter.PinType, Parameter.StructType, Parameter.EnumType, Block, *Offset);
	}
	TSet<FName, DefaultKeyFuncs<FName>, TInlineSetAllocator<16>> ClaimedVarNames;
	for (const FComposableCameraInternalVariable& InternalVar : Camera.TypeAsset->InternalVariables)
	{
		if (CanOwnVariableSlot(InternalVar))
		{
			ClaimedVarNames.Add(InternalVar.VariableName);
		}
	}
	const bool bHasPerFrameResetSeeds = !Block.ResetSeedStorage.IsEmpty() || !Block.ResetSeedStructSlots.IsEmpty();
	const bool bSnapshotLayoutMismatch = InOutLastAppliedVariables
		&& (InOutLastAppliedVariables->GetPropertyBagStruct() != Camera.Variables.GetPropertyBagStruct());
	bool bSawPersistentVariable = false;

	for (const auto& Variable : Camera.TypeAsset->ExposedVariables)
	{
		if (!CanOwnVariableSlot(Variable))
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedVarNames.Add(Variable.VariableName, &bAlreadyClaimed);
		if (bAlreadyClaimed)
		{
			continue;
		}
		const int32* Offset = Block.InternalVariableOffsets.Find(Variable.VariableName);
		if (!Offset) continue;
		const int32 SlotOff = *Offset;
		if (!Variable.bResetEveryFrame)
		{
			bSawPersistentVariable = true;
		}
		const bool bShouldApply = Variable.bResetEveryFrame
			|| bApplyPersistentVariables
			|| !InOutLastAppliedVariables
			|| !UE::ComposableCameras::InstanceInputs::IsBagPropertyUnchanged(
				Camera.Variables, *InOutLastAppliedVariables, Variable.VariableName);
		if (!bShouldApply)
		{
			continue;
		}
		UE::ComposableCameras::InstanceInputs::Apply(Camera.Variables, Variable.VariableName, Variable.VariableType, Variable.StructType, Variable.EnumType, Block, SlotOff);
		if (InOutLastAppliedVariables && !Variable.bResetEveryFrame && !bSnapshotLayoutMismatch)
		{
			UE::ComposableCameras::InstanceInputs::CopyBagPropertyToSnapshot(
				Camera.Variables, *InOutLastAppliedVariables, Variable.VariableName);
		}
		if (Variable.bResetEveryFrame && bHasPerFrameResetSeeds)
		{
			if (Block.IsStructSlotOffset(SlotOff))
			{
				const int32 Idx = Block.GetStructSlotIndex(SlotOff);
				if (Block.StructSlots.IsValidIndex(Idx) && Block.ResetSeedStructSlots.IsValidIndex(Idx))
				{
					const FInstancedStruct& LiveSlot = Block.StructSlots[Idx];
					FInstancedStruct& ResetSlot = Block.ResetSeedStructSlots[Idx];
					if (LiveSlot.IsValid() && ResetSlot.IsValid() && LiveSlot.GetScriptStruct() == ResetSlot.GetScriptStruct())
					{
						ResetSlot.GetScriptStruct()->CopyScriptStruct(ResetSlot.GetMutableMemory(), LiveSlot.GetMemory());
					}
				}
			}
			else if (Variable.VariableType == EComposableCameraPinType::Actor)
			{
				Block.ResetSeedActorRefs.Add(SlotOff, Block.ReadValue<AActor*>(SlotOff));
			}
			else if (Variable.VariableType == EComposableCameraPinType::Object)
			{
				Block.ResetSeedObjectRefs.Add(SlotOff, Block.ReadValue<UObject*>(SlotOff));
			}
			else if (const auto* Shape = Block.SlotShapes.Find(SlotOff))
			{
				if (Shape->Size > 0 && SlotOff >= 0
					&& SlotOff + Shape->Size <= Block.Storage.Num()
					&& SlotOff + Shape->Size <= Block.ResetSeedStorage.Num())
				{
					FMemory::Memcpy(
						Block.ResetSeedStorage.GetData() + SlotOff,
						Block.Storage.GetData() + SlotOff,
						Shape->Size);
				}
			}
		}
	}

	if (bSnapshotLayoutMismatch && bSawPersistentVariable)
	{
		*InOutLastAppliedVariables = Camera.Variables;
		const UPropertyBag* SnapStruct = InOutLastAppliedVariables->GetPropertyBagStruct();
		FStructView SnapView = InOutLastAppliedVariables->GetMutableValue();
		if (SnapStruct && SnapView.IsValid())
		{
			for (const FComposableCameraInternalVariable& Variable : Camera.TypeAsset->ExposedVariables)
			{
				if (!Variable.bResetEveryFrame || Variable.VariableName.IsNone())
				{
					continue;
				}
				if (const FPropertyBagPropertyDesc* Desc = SnapStruct->FindPropertyDescByName(Variable.VariableName);
					Desc && Desc->CachedProperty)
				{
					Desc->CachedProperty->ClearValue(
						Desc->CachedProperty->ContainerPtrToValuePtr<void>(SnapView.GetMemory()));
				}
			}
		}
	}
}
