// Copyright 2026 Sulley. All Rights Reserved.

#include "LevelSequence/ComposableCameraExposedBagUtils.h"

#include "Core/ComposableCameraParameterBlock.h"
#include "GameFramework/Actor.h"
#include "LevelSequence/ComposableCameraPinTypeUtils.h"

namespace UE::ComposableCameras::ExposedBag
{
	bool AddDescIfSupported(
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		TArray<FPropertyBagPropertyDesc>& OutDescs,
		const FInstancedPropertyBag* ExistingBag)
	{
		EPropertyBagPropertyType BagType = EPropertyBagPropertyType::None;
		const UObject* ValueObj = nullptr;
		if (!UE::ComposableCameras::PinTypeToPropertyBagType(PinType, StructType, EnumType, BagType, ValueObj))
		{
			return false;
		}
		FPropertyBagPropertyDesc Desc(Name, EPropertyBagContainerType::None, BagType, ValueObj,
			static_cast<EPropertyFlags>(CPF_Edit | CPF_Interp));
		if (ExistingBag)
		{
			if (const FPropertyBagPropertyDesc* OldDesc = ExistingBag->FindPropertyDescByName(Name))
			{
				if (MatchesPinType(*OldDesc, PinType, StructType, EnumType))
				{
					Desc.ID = OldDesc->ID;
				}
			}
		}
		OutDescs.Add(MoveTemp(Desc));
		return true;
	}

	void CopyBagValueIntoBlock(
		const FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		FComposableCameraParameterBlock& OutBlock,
		FName TargetBlockName)
	{
		const FName BlockKey = TargetBlockName.IsNone() ? Name : TargetBlockName;

		switch (PinType)
		{
		case EComposableCameraPinType::Bool:
			if (auto R = Bag.GetValueBool(Name); R.HasValue())
			{
				OutBlock.SetBool(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Int32:
			if (auto R = Bag.GetValueInt32(Name); R.HasValue())
			{
				OutBlock.SetInt32(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Float:
			if (auto R = Bag.GetValueFloat(Name); R.HasValue())
			{
				OutBlock.SetFloat(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Double:
			if (auto R = Bag.GetValueDouble(Name); R.HasValue())
			{
				OutBlock.SetDouble(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Name:
			if (auto R = Bag.GetValueName(Name); R.HasValue())
			{
				OutBlock.SetName(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Vector2D:
			if (auto R = Bag.GetValueStruct<FVector2D>(Name); R.HasValue())
			{
				FVector2D Value = *R.GetValue();
				FComposableCameraParameterValue Entry;
				Entry.Set<FVector2D>(EComposableCameraPinType::Vector2D, Value);
				OutBlock.StoreValue(BlockKey, MoveTemp(Entry));
			}
			return;

		case EComposableCameraPinType::Vector3D:
			if (auto R = Bag.GetValueStruct<FVector>(Name); R.HasValue())
			{
				OutBlock.SetVector(BlockKey, *R.GetValue());
			}
			return;

		case EComposableCameraPinType::Vector4:
			if (auto R = Bag.GetValueStruct<FVector4>(Name); R.HasValue())
			{
				FVector4 Value = *R.GetValue();
				FComposableCameraParameterValue Entry;
				Entry.Set<FVector4>(EComposableCameraPinType::Vector4, Value);
				OutBlock.StoreValue(BlockKey, MoveTemp(Entry));
			}
			return;

		case EComposableCameraPinType::Rotator:
			if (auto R = Bag.GetValueStruct<FRotator>(Name); R.HasValue())
			{
				OutBlock.SetRotator(BlockKey, *R.GetValue());
			}
			return;

		case EComposableCameraPinType::Transform:
			if (auto R = Bag.GetValueStruct<FTransform>(Name); R.HasValue())
			{
				OutBlock.SetTransform(BlockKey, *R.GetValue());
			}
			return;

		case EComposableCameraPinType::Struct:
		{
			if (!StructType)
			{
				return;
			}
			if (auto R = Bag.GetValueStruct(Name, StructType); R.HasValue())
			{
				const FStructView View = R.GetValue();
				if (!View.IsValid() || View.GetScriptStruct() != StructType)
				{
					return;
				}

				if (IsBytewiseSafeStruct(StructType))
				{
					const int32 Size = StructType->GetStructureSize();
					if (Size > 0)
					{
						FComposableCameraParameterValue Entry;
						Entry.PinType = EComposableCameraPinType::Struct;
						Entry.StructType = const_cast<UScriptStruct*>(StructType);
						Entry.Data.SetNumUninitialized(Size);
						FMemory::Memcpy(Entry.Data.GetData(), View.GetMemory(), Size);
						OutBlock.StoreValue(BlockKey, MoveTemp(Entry));
					}
				}
				else
				{
					OutBlock.SetStruct(BlockKey, StructType, View.GetMemory());
				}
			}
			return;
		}

		case EComposableCameraPinType::Actor:
			if (auto R = Bag.GetValueObject(Name, AActor::StaticClass()); R.HasValue())
			{
				OutBlock.SetActor(BlockKey, Cast<AActor>(R.GetValue()));
			}
			return;

		case EComposableCameraPinType::Object:
			if (auto R = Bag.GetValueObject(Name); R.HasValue())
			{
				OutBlock.SetObject(BlockKey, R.GetValue());
			}
			return;

		case EComposableCameraPinType::Enum:
			if (EnumType)
			{
				if (auto R = Bag.GetValueEnum(Name, const_cast<UEnum*>(EnumType)); R.HasValue())
				{
					OutBlock.SetEnum(BlockKey, static_cast<int64>(R.GetValue()));
				}
			}
			return;

		case EComposableCameraPinType::Delegate:
		default:
			return;
		}
	}

	bool MatchesPinType(
		const FPropertyBagPropertyDesc& Desc,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType)
	{
		EPropertyBagPropertyType ExpectedType = EPropertyBagPropertyType::None;
		const UObject* ExpectedObj = nullptr;
		if (!UE::ComposableCameras::PinTypeToPropertyBagType(PinType, StructType, EnumType, ExpectedType, ExpectedObj))
		{
			return false;
		}
		if (Desc.ValueType != ExpectedType || Desc.ContainerTypes.Num() > 0)
		{
			return false;
		}
		if (ExpectedType == EPropertyBagPropertyType::Object)
		{
			const UClass* StoredClass = Cast<UClass>(Desc.ValueTypeObject);
			const UClass* TargetClass = Cast<UClass>(ExpectedObj);
			return StoredClass && TargetClass && StoredClass->IsChildOf(TargetClass);
		}
		return Desc.ValueTypeObject == ExpectedObj;
	}

	bool SetBagValueFromString(
		FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		const FString& ValueString,
		FString* OutError)
	{
		EPropertyBagPropertyType BagType = EPropertyBagPropertyType::None;
		const UObject* ValueObj = nullptr;
		if (!UE::ComposableCameras::PinTypeToPropertyBagType(PinType, StructType, EnumType, BagType, ValueObj))
		{
			if (OutError)
			{
				*OutError = TEXT("Pin type is not supported in FInstancedPropertyBag.");
			}
			return false;
		}

		const FPropertyBagPropertyDesc* Existing = Bag.FindPropertyDescByName(Name);
		const bool bHasContainer = Existing && Existing->ContainerTypes.Num() > 0;
		const bool bNeedsRebuild = !Existing
			|| bHasContainer
			|| !Existing->CachedProperty
			|| Existing->ValueType != BagType
			|| Existing->ValueTypeObject != ValueObj
			|| !MatchesPinType(*Existing, PinType, StructType, EnumType);
		if (bNeedsRebuild)
		{
			// FInstancedPropertyBag::AddProperties(..., bOverwrite=true) only updates
			// ValueType/ValueTypeObject in place and retains stale ContainerTypes (Array/Set).
			// Remove container or broken descriptors first so AddProperty builds a clean scalar slot.
			const bool bRemoved = bHasContainer || (Existing && !Existing->CachedProperty);
			const FGuid PreservedId = (Existing && !bRemoved) ? Existing->ID : FGuid();
			if (bRemoved)
			{
				Bag.RemovePropertyByName(Name);
			}
			// Keep CPF_Interp (Sequencer CanKeyProperty) like AddDescIfSupported; the plain
			// AddProperty overload builds a CPF_Edit-only descriptor.
			FPropertyBagPropertyDesc Desc(Name, EPropertyBagContainerType::None, BagType, ValueObj,
				static_cast<EPropertyFlags>(CPF_Edit | CPF_Interp));
			if (PreservedId.IsValid())
			{
				Desc.ID = PreservedId;
			}
			const EPropertyBagAlterationResult AddResult = Bag.AddProperties({ Desc }, /*bOverwrite=*/true);
			const FPropertyBagPropertyDesc* Rebuilt = Bag.FindPropertyDescByName(Name);
			if (AddResult != EPropertyBagAlterationResult::Success
				|| !Rebuilt
				|| !Rebuilt->CachedProperty
				|| Rebuilt->ContainerTypes.Num() > 0)
			{
				if (OutError)
				{
					*OutError = TEXT("Failed to configure scalar property descriptor in FInstancedPropertyBag.");
				}
				return false;
			}
		}

		if (ValueString.IsEmpty())
		{
			return true;
		}

		FComposableCameraParameterBlock Scratch;
		if (!FComposableCameraParameterBlock::ApplyStringValue(
			Scratch, Name, PinType, const_cast<UScriptStruct*>(StructType), const_cast<UEnum*>(EnumType), ValueString, OutError))
		{
			return false;
		}

		switch (PinType)
		{
		case EComposableCameraPinType::Bool:
		{
			bool Val = false;
			return Scratch.Get<bool>(Name, Val) && Bag.SetValueBool(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Int32:
		{
			int32 Val = 0;
			return Scratch.Get<int32>(Name, Val) && Bag.SetValueInt32(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Float:
		{
			float Val = 0.f;
			return Scratch.Get<float>(Name, Val) && Bag.SetValueFloat(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Double:
		{
			double Val = 0.0;
			return Scratch.Get<double>(Name, Val) && Bag.SetValueDouble(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Name:
		{
			FName Val = NAME_None;
			return Scratch.Get<FName>(Name, Val) && Bag.SetValueName(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Vector2D:
		{
			FVector2D Val = FVector2D::ZeroVector;
			return Scratch.Get<FVector2D>(Name, Val) && Bag.SetValueStruct(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Vector3D:
		{
			FVector Val = FVector::ZeroVector;
			return Scratch.Get<FVector>(Name, Val) && Bag.SetValueStruct(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Vector4:
		{
			FVector4 Val = FVector4(0, 0, 0, 0);
			return Scratch.Get<FVector4>(Name, Val) && Bag.SetValueStruct(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Rotator:
		{
			FRotator Val = FRotator::ZeroRotator;
			return Scratch.Get<FRotator>(Name, Val) && Bag.SetValueStruct(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Transform:
		{
			FTransform Val = FTransform::Identity;
			return Scratch.Get<FTransform>(Name, Val) && Bag.SetValueStruct(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Struct:
		{
			if (!StructType)
			{
				return false;
			}
			if (const FInstancedStruct* NonPod = Scratch.StructValues.Find(Name))
			{
				return NonPod->IsValid()
					&& NonPod->GetScriptStruct() == StructType
					&& Bag.SetValueStruct(Name, FConstStructView(*NonPod)) == EPropertyBagResult::Success;
			}
			if (const FComposableCameraParameterValue* Pod = Scratch.Values.Find(Name))
			{
				const int32 StructSize = StructType->GetStructureSize();
				if (Pod->StructType != StructType || Pod->Data.Num() != StructSize)
				{
					return false;
				}
				const int32 Alignment = FMath::Max(16, StructType->GetMinAlignment());
				const uint8* SrcPtr = Pod->Data.GetData();
				if (StructSize > 0 && (reinterpret_cast<UPTRINT>(SrcPtr) % static_cast<UPTRINT>(Alignment)) != 0)
				{
					void* AlignedBuf = FMemory::Malloc(StructSize, Alignment);
					FMemory::Memcpy(AlignedBuf, SrcPtr, StructSize);
					const bool bOk = Bag.SetValueStruct(Name, FConstStructView(StructType, static_cast<const uint8*>(AlignedBuf))) == EPropertyBagResult::Success;
					FMemory::Free(AlignedBuf);
					return bOk;
				}
				return Bag.SetValueStruct(Name, FConstStructView(StructType, SrcPtr)) == EPropertyBagResult::Success;
			}
			return false;
		}
		case EComposableCameraPinType::Actor:
		{
			AActor* Val = nullptr;
			return Scratch.Get<AActor*>(Name, Val) && Bag.SetValueObject(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Object:
		{
			UObject* Val = nullptr;
			return Scratch.Get<UObject*>(Name, Val) && Bag.SetValueObject(Name, Val) == EPropertyBagResult::Success;
		}
		case EComposableCameraPinType::Enum:
		{
			int64 Val = 0;
			if (!EnumType || !Scratch.Get<int64>(Name, Val))
			{
				return false;
			}
			if (Val < 0 || Val > MAX_uint8)
			{
				if (OutError)
				{
					*OutError = FString::Printf(TEXT("Enum value %lld exceeds uint8 bag storage."), Val);
				}
				return false;
			}
			return Bag.SetValueEnum(Name, static_cast<uint8>(Val), EnumType) == EPropertyBagResult::Success;
		}
		default:
			return false;
		}
	}

	bool CopyBagValueToString(
		const FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		FString& OutString)
	{
		const FPropertyBagPropertyDesc* Desc = Bag.FindPropertyDescByName(Name);
		if (!Desc || !MatchesPinType(*Desc, PinType, StructType, EnumType))
		{
			return false;
		}

		if (PinType == EComposableCameraPinType::Object || PinType == EComposableCameraPinType::Actor)
		{
			if (auto R = Bag.GetValueObject(Name); R.HasValue())
			{
				const UObject* Obj = R.GetValue();
				OutString = Obj ? Obj->GetPathName() : TEXT("None");
				return true;
			}
			return false;
		}

		if (PinType == EComposableCameraPinType::Enum && EnumType)
		{
			if (auto R = Bag.GetValueEnum(Name, const_cast<UEnum*>(EnumType)); R.HasValue())
			{
				OutString = EnumType->GetNameStringByValue(static_cast<int64>(R.GetValue()));
				return true;
			}
			return false;
		}

		TValueOrError<FString, EPropertyBagResult> Serialized = Bag.GetValueSerializedString(Name);
		if (Serialized.HasValue())
		{
			OutString = Serialized.GetValue();
			return true;
		}
		return false;
	}
}
