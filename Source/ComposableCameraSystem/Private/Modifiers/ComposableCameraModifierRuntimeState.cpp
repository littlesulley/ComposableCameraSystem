// Copyright 2026 Sulley. All Rights Reserved.

#include "Modifiers/ComposableCameraModifierRuntimeState.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierTransition.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	EComposableCameraModifierValueKind ClassifyModifierProperty(const FProperty* Property)
	{
		if (!Property)
		{
			return EComposableCameraModifierValueKind::PodBytes;
		}
		if (Property->IsA<FFloatProperty>())
		{
			return EComposableCameraModifierValueKind::Float;
		}
		if (Property->IsA<FDoubleProperty>())
		{
			return EComposableCameraModifierValueKind::Double;
		}
		if (Property->IsA<FBoolProperty>())
		{
			return EComposableCameraModifierValueKind::Bool;
		}
		if (Property->IsA<FObjectProperty>() || Property->IsA<FClassProperty>())
		{
			return Property->HasAnyPropertyFlags(CPF_InstancedReference)
				? EComposableCameraModifierValueKind::InstancedObject
				: EComposableCameraModifierValueKind::Object;
		}
		if (const FStructProperty* StructProperty = CastField<FStructProperty>(Property))
		{
			const UScriptStruct* Struct = StructProperty->Struct;
			if (Struct == TBaseStructure<FVector2D>::Get())    return EComposableCameraModifierValueKind::Vector2D;
			if (Struct == TBaseStructure<FVector>::Get())      return EComposableCameraModifierValueKind::Vector3D;
			if (Struct == TBaseStructure<FVector4>::Get())     return EComposableCameraModifierValueKind::Vector4;
			if (Struct == TBaseStructure<FRotator>::Get())     return EComposableCameraModifierValueKind::Rotator;
			if (Struct == TBaseStructure<FTransform>::Get())   return EComposableCameraModifierValueKind::Transform;
			if (Struct == TBaseStructure<FLinearColor>::Get()) return EComposableCameraModifierValueKind::LinearColor;
			return IsBytewiseSafeStruct(Struct)
				? EComposableCameraModifierValueKind::PodBytes
				: EComposableCameraModifierValueKind::NonPodStruct;
		}
		if (Property->HasAnyPropertyFlags(CPF_IsPlainOldData))
		{
			return EComposableCameraModifierValueKind::PodBytes;
		}
		return EComposableCameraModifierValueKind::GenericProperty;
	}

	const UComposableCameraCameraNodeBase* ResolveRefNode(const FComposableCameraModifierNodeState& NodeState)
	{
		return NodeState.Node
			? static_cast<const UComposableCameraCameraNodeBase*>(NodeState.Node.Get())
			: NodeState.TemplateNode.Get();
	}

	bool IsSnapshotCompatibleWithProperty(
		const FComposableCameraModifierPropertyValue& Snapshot,
		const FProperty* Property,
		EComposableCameraModifierValueKind Kind)
	{
		if (!Snapshot.bValid || !Property)
		{
			return false;
		}
		switch (Kind)
		{
		case EComposableCameraModifierValueKind::Float:
		case EComposableCameraModifierValueKind::Double:
		case EComposableCameraModifierValueKind::Vector2D:
		case EComposableCameraModifierValueKind::Vector3D:
		case EComposableCameraModifierValueKind::Vector4:
		case EComposableCameraModifierValueKind::Rotator:
		case EComposableCameraModifierValueKind::Transform:
		case EComposableCameraModifierValueKind::LinearColor:
		case EComposableCameraModifierValueKind::PodBytes:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
			{
				if (!StructProp->Struct || !IsBytewiseSafeStruct(StructProp->Struct))
				{
					return false;
				}
			}
			return Property->GetSize() > 0 && Snapshot.PodBytes.Num() == Property->GetSize();
		case EComposableCameraModifierValueKind::Bool:
			return Snapshot.PodBytes.Num() == 1;
		case EComposableCameraModifierValueKind::Object:
		case EComposableCameraModifierValueKind::InstancedObject:
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
			{
				if (Snapshot.ObjectValue && ObjProp->PropertyClass && !Snapshot.ObjectValue->IsA(ObjProp->PropertyClass))
				{
					return false;
				}
				return true;
			}
			return false;
		case EComposableCameraModifierValueKind::NonPodStruct:
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
			{
				return StructProp->Struct != nullptr
					&& Snapshot.StructValue.IsValid()
					&& Snapshot.StructValue.GetScriptStruct() == StructProp->Struct;
			}
			return false;
		case EComposableCameraModifierValueKind::GenericProperty:
			return false;
		default:
			return false;
		}
	}

#if WITH_EDITOR
	bool DoesPropertyReferenceStruct(const FProperty* Prop, const UScriptStruct* Target)
	{
		if (!Prop || !Target)
		{
			return false;
		}
		if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
		{
			TSet<const UScriptStruct*> Visited;
			return FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(StructProp->Struct.Get(), Target, Visited);
		}
		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(ArrayProp->Inner, Target);
		}
		if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(SetProp->ElementProp, Target);
		}
		if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
		{
			return DoesPropertyReferenceStruct(MapProp->KeyProp, Target)
				|| DoesPropertyReferenceStruct(MapProp->ValueProp, Target);
		}
		return false;
	}
#endif

	template<typename T>
	FORCEINLINE const T& ReadPodAtOffset(const UObject* Container, int32 FieldOffset)
	{
		return *reinterpret_cast<const T*>(reinterpret_cast<const uint8*>(Container) + FieldOffset);
	}

	template<typename T>
	FORCEINLINE void WritePodAtOffset(UObject* Container, int32 FieldOffset, const T& Value)
	{
		*reinterpret_cast<T*>(reinterpret_cast<uint8*>(Container) + FieldOffset) = Value;
	}

	template<typename T>
	FORCEINLINE T ReadSnapshotPod(const FComposableCameraModifierPropertyValue& Snapshot)
	{
		T Result{};
		if (Snapshot.bValid && Snapshot.PodBytes.Num() == sizeof(T))
		{
			FMemory::Memcpy(&Result, Snapshot.PodBytes.GetData(), sizeof(T));
		}
		return Result;
	}

	void CapturePropertySnapshot(
		const FProperty* Property,
		int32 FieldOffset,
		EComposableCameraModifierValueKind Kind,
		const UObject* SourceContainer,
		UObject* InstancedOuter,
		FComposableCameraModifierPropertyValue& OutValue)
	{
		OutValue.Reset();
		if (!Property || !SourceContainer || FieldOffset < 0)
		{
			return;
		}

		switch (Kind)
		{
		case EComposableCameraModifierValueKind::Float:
		case EComposableCameraModifierValueKind::Double:
		case EComposableCameraModifierValueKind::Vector2D:
		case EComposableCameraModifierValueKind::Vector3D:
		case EComposableCameraModifierValueKind::Vector4:
		case EComposableCameraModifierValueKind::Rotator:
		case EComposableCameraModifierValueKind::Transform:
		case EComposableCameraModifierValueKind::LinearColor:
		case EComposableCameraModifierValueKind::PodBytes:
		{
			const int32 ByteSize = Property->GetSize();
			if (ByteSize <= 0 || FieldOffset + ByteSize > SourceContainer->GetClass()->GetPropertiesSize())
			{
				return;
			}
			OutValue.PodBytes.SetNumUninitialized(ByteSize);
			FMemory::Memcpy(
				OutValue.PodBytes.GetData(),
				reinterpret_cast<const uint8*>(SourceContainer) + FieldOffset,
				ByteSize);
			OutValue.bValid = true;
			return;
		}
		case EComposableCameraModifierValueKind::Bool:
		{
			const FBoolProperty* BoolProperty = CastFieldChecked<FBoolProperty>(Property);
			const uint8 Value = BoolProperty->GetPropertyValue_InContainer(SourceContainer) ? 1u : 0u;
			OutValue.PodBytes.SetNumUninitialized(1);
			OutValue.PodBytes[0] = Value;
			OutValue.bValid = true;
			return;
		}
		case EComposableCameraModifierValueKind::Object:
		{
			const FObjectPropertyBase* ObjectProperty = CastFieldChecked<FObjectPropertyBase>(Property);
			OutValue.ObjectValue = ObjectProperty->GetObjectPropertyValue_InContainer(SourceContainer);
			OutValue.bValid = true;
			return;
		}
		case EComposableCameraModifierValueKind::InstancedObject:
		{
			const FObjectPropertyBase* ObjectProperty = CastFieldChecked<FObjectPropertyBase>(Property);
			UObject* SourceObject = ObjectProperty->GetObjectPropertyValue_InContainer(SourceContainer);
			OutValue.ObjectValue = (SourceObject && InstancedOuter)
				? StaticDuplicateObject(SourceObject, InstancedOuter)
				: SourceObject;
			OutValue.bValid = true;
			return;
		}
		case EComposableCameraModifierValueKind::NonPodStruct:
		{
			const FStructProperty* StructProperty = CastFieldChecked<FStructProperty>(Property);
			if (StructProperty->Struct)
			{
				OutValue.StructValue.InitializeAs(
					StructProperty->Struct,
					reinterpret_cast<const uint8*>(SourceContainer) + FieldOffset);
				OutValue.bValid = true;
			}
			return;
		}
		case EComposableCameraModifierValueKind::GenericProperty:
		{
			// Route ALL GenericProperty snapshots (containers, FString, FText, interfaces, soft refs)
			// through a blank transient Shell UObject of SourceContainer->GetClass() held in
			// UPROPERTY(Transient) ObjectValue (NOT DuplicateObject, so sibling instanced subobjects
			// are never cloned). FBlueprintCompileReinstancer destroys/migrates the Shell using the
			// old class layout before UClass::PurgeClass frees the old FProperty chain, and standard
			// GC manages lifetime and nested UObject references without raw heap allocations.
			const UClass* OwnerClass = Property->GetOwnerClass();
			if (!OwnerClass
				|| !SourceContainer->IsA(OwnerClass)
				|| SourceContainer->GetClass()->HasAnyClassFlags(CLASS_Abstract))
			{
				return;
			}
			UObject* ShellOuter = InstancedOuter ? InstancedOuter : static_cast<UObject*>(GetTransientPackage());
			UObject* Shell = NewObject<UObject>(ShellOuter, SourceContainer->GetClass(), NAME_None, RF_Transient);
			Property->CopyCompleteValue_InContainer(Shell, SourceContainer);
			OutValue.ObjectValue = Shell;
			OutValue.bValid = true;
			return;
		}
		}
	}

	void ApplySnapshotToContainer(
		const FProperty* Property,
		int32 FieldOffset,
		EComposableCameraModifierValueKind Kind,
		UObject* Destination,
		const FComposableCameraModifierPropertyValue& Snapshot)
	{
		if (!Property || !Destination || !Snapshot.bValid || FieldOffset < 0)
		{
			return;
		}

		switch (Kind)
		{
		case EComposableCameraModifierValueKind::Float:
		case EComposableCameraModifierValueKind::Double:
		case EComposableCameraModifierValueKind::Vector2D:
		case EComposableCameraModifierValueKind::Vector3D:
		case EComposableCameraModifierValueKind::Vector4:
		case EComposableCameraModifierValueKind::Rotator:
		case EComposableCameraModifierValueKind::Transform:
		case EComposableCameraModifierValueKind::LinearColor:
		case EComposableCameraModifierValueKind::PodBytes:
		{
			const int32 ByteSize = Property->GetSize();
			if (ByteSize > 0
				&& Snapshot.PodBytes.Num() == ByteSize
				&& FieldOffset + ByteSize <= Destination->GetClass()->GetPropertiesSize())
			{
				FMemory::Memcpy(
					reinterpret_cast<uint8*>(Destination) + FieldOffset,
					Snapshot.PodBytes.GetData(),
					ByteSize);
			}
			return;
		}
		case EComposableCameraModifierValueKind::Bool:
		{
			if (Snapshot.PodBytes.Num() == 1)
			{
				const FBoolProperty* BoolProperty = CastFieldChecked<FBoolProperty>(Property);
				BoolProperty->SetPropertyValue_InContainer(Destination, Snapshot.PodBytes[0] != 0);
			}
			return;
		}
		case EComposableCameraModifierValueKind::Object:
		{
			const FObjectPropertyBase* ObjectProperty = CastFieldChecked<FObjectPropertyBase>(Property);
			ObjectProperty->SetObjectPropertyValue_InContainer(Destination, Snapshot.ObjectValue.Get());
			return;
		}
		case EComposableCameraModifierValueKind::InstancedObject:
		{
			const FObjectPropertyBase* ObjectProperty = CastFieldChecked<FObjectPropertyBase>(Property);
			UObject* Duplicate = Snapshot.ObjectValue
				? StaticDuplicateObject(Snapshot.ObjectValue.Get(), Destination)
				: nullptr;
			ObjectProperty->SetObjectPropertyValue_InContainer(Destination, Duplicate);
			return;
		}
		case EComposableCameraModifierValueKind::NonPodStruct:
		{
			const FStructProperty* StructProperty = CastFieldChecked<FStructProperty>(Property);
			if (StructProperty->Struct && Snapshot.StructValue.IsValid())
			{
				StructProperty->Struct->CopyScriptStruct(
					reinterpret_cast<uint8*>(Destination) + FieldOffset,
					Snapshot.StructValue.GetMemory());
			}
			return;
		}
		case EComposableCameraModifierValueKind::GenericProperty:
		{
			const UClass* OwnerClass = Property->GetOwnerClass();
			if (Snapshot.ObjectValue
				&& OwnerClass
				&& Snapshot.ObjectValue->IsA(OwnerClass)
				&& Destination->IsA(OwnerClass)
				&& Snapshot.ObjectValue->GetClass() == Destination->GetClass())
			{
				Property->CopyCompleteValue_InContainer(Destination, Snapshot.ObjectValue.Get());
			}
			return;
		}
		}
	}

	void CopyPropertyFromTemplate(
		const FProperty* Property,
		int32 FieldOffset,
		EComposableCameraModifierValueKind Kind,
		UObject* Destination,
		const UObject* SourceTemplate)
	{
		if (!Property || !Destination || !SourceTemplate || FieldOffset < 0)
		{
			return;
		}

		if (Kind == EComposableCameraModifierValueKind::InstancedObject)
		{
			const FObjectPropertyBase* ObjectProperty = CastFieldChecked<FObjectPropertyBase>(Property);
			UObject* SourceObject = ObjectProperty->GetObjectPropertyValue_InContainer(SourceTemplate);
			UObject* Duplicate = SourceObject
				? StaticDuplicateObject(SourceObject, Destination)
				: nullptr;
			ObjectProperty->SetObjectPropertyValue_InContainer(Destination, Duplicate);
			return;
		}

		if (Destination->GetClass() != SourceTemplate->GetClass())
		{
			return;
		}

		if (Kind != EComposableCameraModifierValueKind::Bool
			&& Kind != EComposableCameraModifierValueKind::Object
			&& Kind != EComposableCameraModifierValueKind::NonPodStruct
			&& Kind != EComposableCameraModifierValueKind::GenericProperty)
		{
			const int32 ByteSize = Property->GetSize();
			if (ByteSize > 0 && FieldOffset + ByteSize <= Destination->GetClass()->GetPropertiesSize())
			{
				FMemory::Memcpy(
					reinterpret_cast<uint8*>(Destination) + FieldOffset,
					reinterpret_cast<const uint8*>(SourceTemplate) + FieldOffset,
					ByteSize);
			}
			return;
		}

		Property->CopyCompleteValue_InContainer(Destination, SourceTemplate);
	}

	template<typename T>
	FORCEINLINE void StorePodIntoSnapshotAndDataSlot(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState,
		const T& Value)
	{
		PropertyState.CurrentValue.PodBytes.SetNumUninitialized(sizeof(T));
		FMemory::Memcpy(PropertyState.CurrentValue.PodBytes.GetData(), &Value, sizeof(T));
		PropertyState.CurrentValue.bValid = true;

		if (NodeState.Node)
		{
			if (PropertyState.FieldOffset >= 0
				&& PropertyState.FieldOffset + static_cast<int32>(sizeof(T)) <= NodeState.Node->GetClass()->GetPropertiesSize())
			{
				WritePodAtOffset<T>(NodeState.Node.Get(), PropertyState.FieldOffset, Value);
			}
		}
		else if (NodeState.OwningEvaluator
			&& NodeState.OwningEvaluator->OwnedRuntimeDataBlock
			&& PropertyState.ModifierDataSlotOffset >= 0)
		{
			FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
			const auto* Shape = DB.SlotShapes.Find(PropertyState.ModifierDataSlotOffset);
			if (Shape
				&& !DB.IsStructSlotOffset(PropertyState.ModifierDataSlotOffset)
				&& Shape->Size == static_cast<int32>(sizeof(T))
				&& (!PropertyState.Property || PropertyState.Property->GetSize() == static_cast<int32>(sizeof(T)))
				&& PropertyState.ModifierDataSlotOffset + static_cast<int32>(sizeof(T)) <= DB.Storage.Num())
			{
				FMemory::Memcpy(DB.Storage.GetData() + PropertyState.ModifierDataSlotOffset, &Value, sizeof(T));
			}
		}
	}

	void WriteSnapshotToNativeEvaluatorSlot(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState,
		const FComposableCameraModifierPropertyValue& Snapshot)
	{
		PropertyState.CurrentValue = Snapshot;
		if (!NodeState.OwningEvaluator || !Snapshot.bValid || !PropertyState.Property)
		{
			return;
		}

		FComposableCameraNodeEvaluator* NodeEval =
			NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex);

		if (PropertyState.ValueKind == EComposableCameraModifierValueKind::InstancedObject)
		{
			if (NodeEval)
			{
				NodeEval->SetInstancedSubobjectOverride(PropertyState.PropertyName, Snapshot.ObjectValue.Get());
			}
			return;
		}

		if (!PropertyState.bHasInputPin
			|| PropertyState.ModifierDataSlotOffset < 0
			|| !NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
		{
			return;
		}

		FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
		const int32 SlotOff = PropertyState.ModifierDataSlotOffset;

		switch (PropertyState.InputPin.PinType)
		{
		case EComposableCameraPinType::Bool:
		{
			const auto* Shape = DB.SlotShapes.Find(SlotOff);
			if (Shape
				&& !DB.IsStructSlotOffset(SlotOff)
				&& Shape->PinType == EComposableCameraPinType::Bool
				&& Shape->Size == 1
				&& Snapshot.PodBytes.Num() == 1
				&& SlotOff + 1 <= DB.Storage.Num())
			{
				DB.Storage.GetData()[SlotOff] = Snapshot.PodBytes[0];
			}
			break;
		}
		case EComposableCameraPinType::Enum:
		{
			const auto* Shape = DB.SlotShapes.Find(SlotOff);
			if (Shape
				&& !DB.IsStructSlotOffset(SlotOff)
				&& Shape->PinType == EComposableCameraPinType::Enum
				&& Shape->Size == static_cast<int32>(sizeof(int64))
				&& SlotOff + static_cast<int32>(sizeof(int64)) <= DB.Storage.Num()
				&& Snapshot.PodBytes.Num() > 0)
			{
				int64 CanonicalEnum = 0;
				if (Snapshot.PodBytes.Num() == 1)      { uint8 V = 0; FMemory::Memcpy(&V, Snapshot.PodBytes.GetData(), 1); CanonicalEnum = V; }
				else if (Snapshot.PodBytes.Num() == 2) { int16 V = 0; FMemory::Memcpy(&V, Snapshot.PodBytes.GetData(), 2); CanonicalEnum = V; }
				else if (Snapshot.PodBytes.Num() == 4) { int32 V = 0; FMemory::Memcpy(&V, Snapshot.PodBytes.GetData(), 4); CanonicalEnum = V; }
				else if (Snapshot.PodBytes.Num() >= 8) { FMemory::Memcpy(&CanonicalEnum, Snapshot.PodBytes.GetData(), 8); }
				FMemory::Memcpy(DB.Storage.GetData() + SlotOff, &CanonicalEnum, sizeof(int64));
			}
			break;
		}
		case EComposableCameraPinType::Actor:
			DB.WriteValue<AActor*>(SlotOff, Cast<AActor>(Snapshot.ObjectValue.Get()));
			break;
		case EComposableCameraPinType::Object:
			DB.WriteValue<UObject*>(SlotOff, Snapshot.ObjectValue.Get());
			break;
		case EComposableCameraPinType::Struct:
			if (DB.IsStructSlotOffset(SlotOff))
			{
				if (Snapshot.StructValue.IsValid())
				{
					if (FInstancedStruct* Dst = DB.TryGetStructSlotMutable(SlotOff, Snapshot.StructValue.GetScriptStruct()))
					{
						Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), Snapshot.StructValue.GetMemory());
					}
				}
			}
			else if (PropertyState.InputPin.StructType
				&& IsBytewiseSafeStruct(PropertyState.InputPin.StructType)
				&& Snapshot.PodBytes.Num() > 0
				&& Snapshot.PodBytes.Num() == PropertyState.InputPin.StructType->GetStructureSize())
			{
				const auto* Shape = DB.SlotShapes.Find(SlotOff);
				if (Shape
					&& Shape->PinType == EComposableCameraPinType::Struct
					&& Shape->StructType == PropertyState.InputPin.StructType
					&& Shape->Size == Snapshot.PodBytes.Num()
					&& PropertyState.Property->GetSize() == Snapshot.PodBytes.Num()
					&& SlotOff >= 0
					&& SlotOff + Snapshot.PodBytes.Num() <= DB.Storage.Num())
				{
					FMemory::Memcpy(DB.Storage.GetData() + SlotOff, Snapshot.PodBytes.GetData(), Snapshot.PodBytes.Num());
				}
			}
			break;
		default:
		{
			const auto* Shape = DB.SlotShapes.Find(SlotOff);
			if (Shape
				&& !DB.IsStructSlotOffset(SlotOff)
				&& Shape->PinType == PropertyState.InputPin.PinType
				&& Shape->Size == Snapshot.PodBytes.Num()
				&& PropertyState.Property->GetSize() == Snapshot.PodBytes.Num()
				&& Snapshot.PodBytes.Num() > 0
				&& SlotOff >= 0
				&& SlotOff + Snapshot.PodBytes.Num() <= DB.Storage.Num())
			{
				FMemory::Memcpy(DB.Storage.GetData() + SlotOff, Snapshot.PodBytes.GetData(), Snapshot.PodBytes.Num());
			}
			break;
		}
		}
	}

	template<typename T>
	T ReadLowerOrBaseline(
		const FComposableCameraModifierNodeState& NodeState,
		const FComposableCameraModifierPropertyState& PropertyState)
	{
		T Value{};
		if (PropertyState.bHasInputPin)
		{
			if (NodeState.Node)
			{
				if constexpr (std::is_same_v<T, FLinearColor>)
				{
					if (NodeState.Node->TryCopyUnderlyingInputPinToProperty(
						PropertyState.InputPin,
						PropertyState.Property,
						NodeState.Node.Get()))
					{
						return ReadPodAtOffset<FLinearColor>(NodeState.Node.Get(), PropertyState.FieldOffset);
					}
				}
				else if (NodeState.Node->TryResolveUnderlyingInputPin<T>(
					PropertyState.InputPin.PinName, Value))
				{
					return Value;
				}
			}
			else if (NodeState.OwningEvaluator && NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
			{
				if constexpr (std::is_same_v<T, FLinearColor>)
				{
					const FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
					int32 LowerOffset = INDEX_NONE;
					if (DB.ResolveInputPinOffset(NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName, LowerOffset)
						&& LowerOffset >= 0)
					{
						if (DB.IsStructSlotOffset(LowerOffset))
						{
							if (const FInstancedStruct* Slot = DB.TryGetStructSlot(LowerOffset, TBaseStructure<FLinearColor>::Get()))
							{
								FLinearColor ColorValue;
								FMemory::Memcpy(&ColorValue, Slot->GetMemory(), sizeof(FLinearColor));
								return ColorValue;
							}
						}
						else if (const FComposableCameraRuntimeDataBlock::FSlotShape* Shape = DB.SlotShapes.Find(LowerOffset);
							Shape && Shape->PinType == EComposableCameraPinType::Struct
							&& Shape->StructType == TBaseStructure<FLinearColor>::Get()
							&& Shape->Size == static_cast<int32>(sizeof(FLinearColor))
							&& LowerOffset + static_cast<int32>(sizeof(FLinearColor)) <= DB.Storage.Num())
						{
							FLinearColor ColorValue;
							FMemory::Memcpy(&ColorValue, DB.Storage.GetData() + LowerOffset, sizeof(FLinearColor));
							return ColorValue;
						}
					}
				}
				else if (NodeState.OwningEvaluator->OwnedRuntimeDataBlock->TryResolveInputPin<T>(
					NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName, Value))
				{
					return Value;
				}
			}
		}
		return ReadSnapshotPod<T>(PropertyState.BaselineValue);
	}

	template<typename T>
	T ResolveSourceEndpoint(
		const FComposableCameraModifierNodeState& NodeState,
		const FComposableCameraModifierPropertyState& PropertyState)
	{
		if (PropertyState.bSourceUsesLiveLower)
		{
			return ReadLowerOrBaseline<T>(NodeState, PropertyState);
		}
		return PropertyState.SourceValue.bValid
			? ReadSnapshotPod<T>(PropertyState.SourceValue)
			: ReadSnapshotPod<T>(PropertyState.BaselineValue);
	}

	template<typename T>
	T ResolveTargetEndpoint(
		const FComposableCameraModifierNodeState& NodeState,
		const FComposableCameraModifierPropertyState& PropertyState,
		bool bTargetUsesLower)
	{
		if (bTargetUsesLower)
		{
			return ReadLowerOrBaseline<T>(NodeState, PropertyState);
		}
		return (PropertyState.TargetTemplate
			&& PropertyState.FieldOffset >= 0
			&& PropertyState.FieldOffset + static_cast<int32>(sizeof(T)) <= PropertyState.TargetTemplate->GetClass()->GetPropertiesSize())
			? ReadPodAtOffset<T>(PropertyState.TargetTemplate.Get(), PropertyState.FieldOffset)
			: T{};
	}

	bool ApplyContinuousValue(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState,
		float Weight)
	{
		if ((!NodeState.Node && !NodeState.TemplateNode) || !PropertyState.Property || PropertyState.FieldOffset < 0)
		{
			return false;
		}

		const bool bTargetUsesLower =
			PropertyState.Phase == EComposableCameraModifierPropertyPhase::Exiting;

		switch (PropertyState.ValueKind)
		{
		case EComposableCameraModifierValueKind::Float:
		{
			const float Source = ResolveSourceEndpoint<float>(NodeState, PropertyState);
			const float Target = ResolveTargetEndpoint<float>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<float>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Double:
		{
			const double Source = ResolveSourceEndpoint<double>(NodeState, PropertyState);
			const double Target = ResolveTargetEndpoint<double>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<double>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector2D:
		{
			const FVector2D Source = ResolveSourceEndpoint<FVector2D>(NodeState, PropertyState);
			const FVector2D Target = ResolveTargetEndpoint<FVector2D>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<FVector2D>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector3D:
		{
			const FVector Source = ResolveSourceEndpoint<FVector>(NodeState, PropertyState);
			const FVector Target = ResolveTargetEndpoint<FVector>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<FVector>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector4:
		{
			const FVector4 Source = ResolveSourceEndpoint<FVector4>(NodeState, PropertyState);
			const FVector4 Target = ResolveTargetEndpoint<FVector4>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<FVector4>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Rotator:
		{
			const FRotator Source = ResolveSourceEndpoint<FRotator>(NodeState, PropertyState);
			const FRotator Target = ResolveTargetEndpoint<FRotator>(NodeState, PropertyState, bTargetUsesLower);
			const FRotator Result = FQuat::Slerp(Source.Quaternion(), Target.Quaternion(), Weight).Rotator();
			StorePodIntoSnapshotAndDataSlot<FRotator>(NodeState, PropertyState, Result);
			return true;
		}
		case EComposableCameraModifierValueKind::Transform:
		{
			const FTransform Source = ResolveSourceEndpoint<FTransform>(NodeState, PropertyState);
			const FTransform Target = ResolveTargetEndpoint<FTransform>(NodeState, PropertyState, bTargetUsesLower);
			FTransform Result;
			Result.Blend(Source, Target, Weight);
			StorePodIntoSnapshotAndDataSlot<FTransform>(NodeState, PropertyState, Result);
			return true;
		}
		case EComposableCameraModifierValueKind::LinearColor:
		{
			const FLinearColor Source = ResolveSourceEndpoint<FLinearColor>(NodeState, PropertyState);
			const FLinearColor Target = ResolveTargetEndpoint<FLinearColor>(NodeState, PropertyState, bTargetUsesLower);
			StorePodIntoSnapshotAndDataSlot<FLinearColor>(NodeState, PropertyState, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		default:
			return false;
		}
	}

	void ApplyLowerOrBaseline(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState)
	{
		if (NodeState.Node)
		{
			if (PropertyState.bHasInputPin
				&& NodeState.Node->TryCopyUnderlyingInputPinToProperty(
					PropertyState.InputPin,
					PropertyState.Property,
					NodeState.Node.Get()))
			{
				return;
			}
			ApplySnapshotToContainer(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				NodeState.Node.Get(),
				PropertyState.BaselineValue);
			return;
		}

		// Native non-UObject Node Evaluator: copy underlying DataBlock wire/param/default into ModifierDataSlotOffset
		// while held during discrete transitions, or fall back to BaselineValue.
		if (PropertyState.bHasInputPin
			&& PropertyState.ModifierDataSlotOffset >= 0
			&& NodeState.OwningEvaluator
			&& NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
		{
			FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
			int32 LowerOffset = INDEX_NONE;
			if (DB.ResolveInputPinOffset(NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName, LowerOffset)
				&& LowerOffset >= 0)
			{
				if (DB.IsStructSlotOffset(LowerOffset) && DB.IsStructSlotOffset(PropertyState.ModifierDataSlotOffset))
				{
					const FInstancedStruct* Src = DB.TryGetStructSlot(LowerOffset, PropertyState.InputPin.StructType);
					FInstancedStruct* Dst = DB.TryGetStructSlotMutable(PropertyState.ModifierDataSlotOffset, PropertyState.InputPin.StructType);
					if (Src && Dst && Src->GetScriptStruct() == Dst->GetScriptStruct())
					{
						Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), Src->GetMemory());
						PropertyState.CurrentValue.Reset();
						PropertyState.CurrentValue.StructValue = *Src;
						PropertyState.CurrentValue.bValid = true;
						return;
					}
				}
				else if (!DB.IsStructSlotOffset(LowerOffset) && !DB.IsStructSlotOffset(PropertyState.ModifierDataSlotOffset))
				{
					if (PropertyState.InputPin.PinType == EComposableCameraPinType::Actor)
					{
						AActor* ActorVal = DB.ReadValue<AActor*>(LowerOffset);
						DB.WriteValue<AActor*>(PropertyState.ModifierDataSlotOffset, ActorVal);
						PropertyState.CurrentValue.Reset();
						PropertyState.CurrentValue.ObjectValue = ActorVal;
						PropertyState.CurrentValue.bValid = true;
						return;
					}
					if (PropertyState.InputPin.PinType == EComposableCameraPinType::Object)
					{
						UObject* ObjVal = DB.ReadValue<UObject*>(LowerOffset);
						DB.WriteValue<UObject*>(PropertyState.ModifierDataSlotOffset, ObjVal);
						PropertyState.CurrentValue.Reset();
						PropertyState.CurrentValue.ObjectValue = ObjVal;
						PropertyState.CurrentValue.bValid = true;
						return;
					}
					const bool bPodAllowed = PropertyState.InputPin.PinType != EComposableCameraPinType::Struct
						|| (PropertyState.InputPin.StructType && IsBytewiseSafeStruct(PropertyState.InputPin.StructType));
					const int32 Size = bPodAllowed
						? GetPinTypeSize(PropertyState.InputPin.PinType, PropertyState.InputPin.StructType)
						: 0;
					const auto* SrcShape = DB.SlotShapes.Find(LowerOffset);
					const auto* DstShape = DB.SlotShapes.Find(PropertyState.ModifierDataSlotOffset);
					if (bPodAllowed && Size > 0
						&& SrcShape && DstShape
						&& SrcShape->PinType == PropertyState.InputPin.PinType
						&& DstShape->PinType == PropertyState.InputPin.PinType
						&& SrcShape->Size == Size && DstShape->Size == Size
						&& (PropertyState.InputPin.PinType != EComposableCameraPinType::Struct
							|| (SrcShape->StructType == PropertyState.InputPin.StructType
								&& DstShape->StructType == PropertyState.InputPin.StructType))
						&& LowerOffset >= 0 && LowerOffset + Size <= DB.Storage.Num()
						&& PropertyState.ModifierDataSlotOffset >= 0 && PropertyState.ModifierDataSlotOffset + Size <= DB.Storage.Num())
					{
						FMemory::Memcpy(
							DB.Storage.GetData() + PropertyState.ModifierDataSlotOffset,
							DB.Storage.GetData() + LowerOffset,
							Size);
						PropertyState.CurrentValue.Reset();
						PropertyState.CurrentValue.PodBytes.SetNumUninitialized(Size);
						FMemory::Memcpy(PropertyState.CurrentValue.PodBytes.GetData(), DB.Storage.GetData() + LowerOffset, Size);
						PropertyState.CurrentValue.bValid = true;
						return;
					}
				}
			}
		}

		WriteSnapshotToNativeEvaluatorSlot(NodeState, PropertyState, PropertyState.BaselineValue);
	}

	void NotifyNodeModifierChanged(const FComposableCameraModifierNodeState& NodeState, FName PropertyName)
	{
		if (NodeState.Node)
		{
			NodeState.Node->NotifyModifierPropertyChanged(PropertyName);
		}
		else if (NodeState.OwningEvaluator)
		{
			if (FComposableCameraNodeEvaluator* NodeEval =
				NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
			{
				NodeEval->NotifyModifierPropertyChanged(PropertyName);
			}
		}
	}

	enum class EModifierPropertyTransitionKind : uint8
	{
		Enter,
		Replace,
		Exit
	};

	UComposableCameraModifierTransitionBase* ResolvePropertyTransition(
		EModifierPropertyTransitionKind Kind,
		const UComposableCameraNodeModifierDataAsset* PreviousAsset,
		const UComposableCameraNodeModifierDataAsset* DesiredAsset,
		UComposableCameraModifierTransitionBase* TransitionOverride,
		bool bResolveTransitionsFromAssets)
	{
		if (!bResolveTransitionsFromAssets)
		{
			return TransitionOverride;
		}

		switch (Kind)
		{
		case EModifierPropertyTransitionKind::Enter:
			return DesiredAsset
				? DesiredAsset->OverrideEnterValueTransition.Get()
				: nullptr;
		case EModifierPropertyTransitionKind::Replace:
			if (!DesiredAsset)
			{
				return nullptr;
			}
			if (DesiredAsset->OverrideReplaceValueTransition)
			{
				return DesiredAsset->OverrideReplaceValueTransition.Get();
			}
			if (!PreviousAsset
				|| DesiredAsset->Priority >= PreviousAsset->Priority)
			{
				return DesiredAsset->OverrideEnterValueTransition.Get();
			}
			return PreviousAsset->OverrideExitValueTransition.Get();
		case EModifierPropertyTransitionKind::Exit:
			return PreviousAsset
				? PreviousAsset->OverrideExitValueTransition.Get()
				: nullptr;
		}
		return nullptr;
	}

	ComposableCameraModifier::T_EffectiveModifier ExpandLegacyEffectiveModifiers(
		const ComposableCameraModifier::T_NodeModifier& EffectiveModifiers)
	{
		ComposableCameraModifier::T_EffectiveModifier Result;
		for (const auto& NodePair : EffectiveModifiers)
		{
			const ComposableCameraModifier::FModifierEntry& Entry = NodePair.Value;
			if (!Entry.Modifier)
			{
				continue;
			}

			ComposableCameraModifier::T_PropertyModifier& Properties =
				Result.FindOrAdd(NodePair.Key);
			if (!Entry.Modifier->UsesNodeTemplateOverride())
			{
				Properties.Add(NAME_None, Entry);
				continue;
			}

			for (const FName PropertyName : Entry.Modifier->OverrideProperties)
			{
				if (!PropertyName.IsNone())
				{
					Properties.Add(PropertyName, Entry);
				}
			}
			if (Properties.IsEmpty())
			{
				Result.Remove(NodePair.Key);
			}
		}
		return Result;
	}

	const ComposableCameraModifier::FModifierEntry* FindInPlacePropertyEntry(
		const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers,
		FName PropertyName)
	{
		const ComposableCameraModifier::FModifierEntry* Entry =
			DesiredModifiers
				? DesiredModifiers->Find(PropertyName)
				: nullptr;
		return Entry
			&& Entry->Asset
			&& Entry->Asset->ApplyMode
				== EComposableCameraModifierApplyMode::ModifyExistingInstance
			&& Entry->Modifier
			&& Entry->Modifier->UsesNodeTemplateOverride()
				? Entry
				: nullptr;
	}

	bool HasInPlacePropertyEntry(
		const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers)
	{
		if (!DesiredModifiers)
		{
			return false;
		}
		for (const auto& PropertyPair : *DesiredModifiers)
		{
			if (!PropertyPair.Key.IsNone()
				&& FindInPlacePropertyEntry(DesiredModifiers, PropertyPair.Key))
			{
				return true;
			}
		}
		return false;
	}
}

void UComposableCameraModifierRuntimeState::ApplyInitialEffectiveModifiers(
	FComposableCameraEvaluator& Evaluator,
	const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers)
{
	bSuppressNotifications = true;
	ReconcileModifiersInternal(Evaluator, EffectiveModifiers, nullptr, true, true);
	bSuppressNotifications = false;
}

void UComposableCameraModifierRuntimeState::ReconcileEffectiveModifiersFromAssets(
	FComposableCameraEvaluator& Evaluator,
	const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers)
{
	ReconcileModifiersInternal(Evaluator, EffectiveModifiers, nullptr, true, false);
}

void UComposableCameraModifierRuntimeState::ReconcileModifiersFromAssets(
	FComposableCameraEvaluator& Evaluator,
	const ComposableCameraModifier::T_NodeModifier& EffectiveModifiers)
{
	ReconcileEffectiveModifiersFromAssets(
		Evaluator, ExpandLegacyEffectiveModifiers(EffectiveModifiers));
}

void UComposableCameraModifierRuntimeState::ReconcileModifiers(
	FComposableCameraEvaluator& Evaluator,
	const ComposableCameraModifier::T_NodeModifier& EffectiveModifiers,
	UComposableCameraModifierTransitionBase* TransitionOverride)
{
	ReconcileModifiersInternal(
		Evaluator,
		ExpandLegacyEffectiveModifiers(EffectiveModifiers),
		TransitionOverride,
		false,
		false);
}

void UComposableCameraModifierRuntimeState::ReconcileModifiersInternal(
	FComposableCameraEvaluator& Evaluator,
	const ComposableCameraModifier::T_EffectiveModifier& EffectiveModifiers,
	UComposableCameraModifierTransitionBase* TransitionOverride,
	bool bResolveTransitionsFromAssets,
	bool bImmediate)
{
	const int32 NumNodeSlots = Evaluator.GetNumCameraNodeSlots();
	for (int32 NodeIdx = 0; NodeIdx < NumNodeSlots; ++NodeIdx)
	{
		const UComposableCameraCameraNodeBase* TemplateNode = Evaluator.GetCameraNodeTemplate(NodeIdx);
		UComposableCameraCameraNodeBase* MutableNode = Evaluator.GetMutableCameraNodeUObject(NodeIdx);
		if (!TemplateNode)
		{
			continue;
		}

		const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers =
			EffectiveModifiers.Find(TemplateNode->GetClass());
		const ComposableCameraModifier::FModifierEntry* WholeNodeEntry =
			DesiredModifiers
				? DesiredModifiers->Find(NAME_None)
				: nullptr;
		if (WholeNodeEntry
			&& WholeNodeEntry->Asset
			&& WholeNodeEntry->Asset->ApplyMode
				== EComposableCameraModifierApplyMode::ModifyExistingInstance)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("In-place Modifier '%s' targets '%s' through a Custom Modifier. "
					"Custom side effects cannot be transitioned or restored; entry skipped."),
				*GetNameSafe(WholeNodeEntry->Asset.Get()),
				*GetNameSafe(TemplateNode->GetClass()));
		}

		FComposableCameraModifierNodeState* NodeState = FindNodeStateByIndex(NodeIdx);
		if (!NodeState && MutableNode)
		{
			NodeState = FindNodeState(MutableNode);
		}
		if (!NodeState && !HasInPlacePropertyEntry(DesiredModifiers))
		{
			continue;
		}
		if (!NodeState)
		{
			FComposableCameraModifierNodeState& NewState = NodeStates.AddDefaulted_GetRef();
			NewState.RuntimeNodeIndex = NodeIdx;
			NewState.Node = MutableNode;
			NewState.TemplateNode = TemplateNode;
			NewState.OwningEvaluator = &Evaluator;
			NewState.CachedClassLayoutHash =
				UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(TemplateNode->GetClass());
			NodeState = &NewState;
		}
		else
		{
			NodeState->RuntimeNodeIndex = NodeIdx;
			NodeState->Node = MutableNode;
			NodeState->TemplateNode = TemplateNode;
			NodeState->OwningEvaluator = &Evaluator;
		}

		ReconcileNode(
			*NodeState,
			DesiredModifiers,
			TransitionOverride,
			bResolveTransitionsFromAssets,
			bImmediate);
	}

	PruneEmptyNodeStates();
}

FComposableCameraModifierNodeState*
UComposableCameraModifierRuntimeState::FindNodeState(
	UComposableCameraCameraNodeBase* Node)
{
	if (!Node)
	{
		return nullptr;
	}
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		if (NodeState.Node == Node)
		{
			return &NodeState;
		}
	}
	return nullptr;
}

FComposableCameraModifierNodeState*
UComposableCameraModifierRuntimeState::FindNodeStateByIndex(
	int32 RuntimeNodeIndex)
{
	if (RuntimeNodeIndex < 0)
	{
		return nullptr;
	}
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		if (NodeState.RuntimeNodeIndex == RuntimeNodeIndex)
		{
			return &NodeState;
		}
	}
	return nullptr;
}

void UComposableCameraModifierRuntimeState::RevalidateNodePropertyBindings(
	FComposableCameraModifierNodeState& NodeState,
	const UComposableCameraCameraNodeBase* RefNode)
{
#if !WITH_EDITORONLY_DATA
	(void)NodeState;
	(void)RefNode;
	return;
#else
	// Invariant: NEVER remove elements from NodeState.Properties here — callers may hold
	// live references to PropertyState entries (e.g. ReleaseProperty or range-for loops).
	if (!RefNode)
	{
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			PropertyState.Property = nullptr;
			PropertyState.FieldOffset = INDEX_NONE;
			PropertyState.BaselineValue.Reset();
			PropertyState.SourceValue.Reset();
			PropertyState.CurrentValue.Reset();
			PropertyState.bPendingRemoval = true;
		}
		NodeState.CachedClassLayoutHash = 0;
		return;
	}

	const UClass* NodeClass = RefNode->GetClass();
	const uint64 CurrentHash = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(NodeClass);
	if (NodeState.CachedClassLayoutHash == CurrentHash)
	{
		return;
	}

	if (NodeState.Node)
	{
		NodeState.Node->RevalidateInPlaceModifierOverrides();
	}

	bool bNeedNativeBindPins = false;
	const UComposableCameraCameraNodeBase* BaselineSource = NodeState.TemplateNode
		? NodeState.TemplateNode.Get()
		: RefNode;

	for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
	{
		auto MarkPropertyInvalid = [&]()
		{
			if (!NodeState.Node && NodeState.OwningEvaluator)
			{
				if (PropertyState.bHasInputPin
					&& !PropertyState.InputPin.PinName.IsNone()
					&& NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
				{
					NodeState.OwningEvaluator->OwnedRuntimeDataBlock->ReleaseOverrideSlot(
						NodeState.OwningEvaluator->OwnedRuntimeDataBlock->ModifierOverrideOffsets,
						FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName });
				}
				if (PropertyState.ValueKind == EComposableCameraModifierValueKind::InstancedObject)
				{
					if (FComposableCameraNodeEvaluator* NodeEval =
						NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
					{
						NodeEval->ClearInstancedSubobjectOverride(PropertyState.PropertyName);
					}
				}
				bNeedNativeBindPins = true;
			}
			PropertyState.ModifierDataSlotOffset = INDEX_NONE;
			PropertyState.Property = nullptr;
			PropertyState.FieldOffset = INDEX_NONE;
			PropertyState.BaselineValue.Reset();
			PropertyState.SourceValue.Reset();
			PropertyState.CurrentValue.Reset();
			PropertyState.bTargetApplied = false;
			PropertyState.bDiscreteSourceApplied = false;
			PropertyState.bPendingRemoval = true;
		};

		FProperty* FreshProp = !PropertyState.PropertyName.IsNone()
			? FindFProperty<FProperty>(NodeClass, PropertyState.PropertyName)
			: nullptr;
		if (!FreshProp || !UComposableCameraModifierBase::IsNodePropertyOverridable(FreshProp))
		{
			MarkPropertyInvalid();
			continue;
		}
		if (PropertyState.TargetTemplate && PropertyState.TargetTemplate->GetClass() != NodeClass)
		{
			MarkPropertyInvalid();
			continue;
		}

		FComposableCameraNodePinDeclaration FreshInputPin;
		const bool bFreshHasInputPin = RefNode->FindInputPinForModifierProperty(FreshProp, FreshInputPin);
		const bool bIsInstancedSubobject =
			FreshProp->HasAnyPropertyFlags(CPF_InstancedReference) && FreshProp->IsA<FObjectPropertyBase>();
		const bool bNativeEvaluatorSupportsNonPin = !NodeState.Node && bIsInstancedSubobject;
		if ((!bFreshHasInputPin && !RefNode->SupportsInPlaceModifierProperty(PropertyState.PropertyName) && !bNativeEvaluatorSupportsNonPin)
			|| (bFreshHasInputPin && FreshInputPin.PinType == EComposableCameraPinType::Delegate))
		{
			MarkPropertyInvalid();
			continue;
		}

		const EComposableCameraModifierValueKind NewKind = ClassifyModifierProperty(FreshProp);
		const int32 NewOffset = FreshProp->GetOffset_ForInternal();
		const bool bHadInputPin = PropertyState.bHasInputPin;
		const FName OldPinName = PropertyState.InputPin.PinName;
		const bool bShapeChanged =
			(NewKind != PropertyState.ValueKind)
			|| (bFreshHasInputPin != PropertyState.bHasInputPin)
			|| (bFreshHasInputPin
				&& (FreshInputPin.PinType != PropertyState.InputPin.PinType
					|| FreshInputPin.StructType != PropertyState.InputPin.StructType));

		PropertyState.Property = FreshProp;
		PropertyState.FieldOffset = NewOffset;
		PropertyState.ValueKind = NewKind;
		PropertyState.bHasInputPin = bFreshHasInputPin;
		PropertyState.InputPin = FreshInputPin;
		PropertyState.bContinuous = UComposableCameraModifierBase::IsNodePropertyContinuouslyBlendable(FreshProp);

		if (bShapeChanged || !IsSnapshotCompatibleWithProperty(PropertyState.BaselineValue, FreshProp, NewKind))
		{
			CapturePropertySnapshot(
				FreshProp,
				NewOffset,
				NewKind,
				BaselineSource,
				static_cast<UObject*>(this),
				PropertyState.BaselineValue);
		}
		if (bShapeChanged
			|| (PropertyState.SourceValue.bValid && !IsSnapshotCompatibleWithProperty(PropertyState.SourceValue, FreshProp, NewKind)))
		{
			PropertyState.SourceValue.Reset();
		}
		if (bShapeChanged
			|| !PropertyState.CurrentValue.bValid
			|| !IsSnapshotCompatibleWithProperty(PropertyState.CurrentValue, FreshProp, NewKind))
		{
			PropertyState.CurrentValue.Reset();
			PropertyState.bTargetApplied = false;
			PropertyState.bDiscreteSourceApplied = false;
		}

		if (NodeState.Node)
		{
			NodeState.Node->RegisterInPlaceModifierOverride(
				FreshProp,
				bFreshHasInputPin ? FreshInputPin.PinName : NAME_None);
		}
		else if (NodeState.OwningEvaluator && NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
		{
			FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
			if (bHadInputPin && (!bFreshHasInputPin || OldPinName != FreshInputPin.PinName) && !OldPinName.IsNone())
			{
				DB.ReleaseOverrideSlot(
					DB.ModifierOverrideOffsets,
					FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, OldPinName });
				PropertyState.ModifierDataSlotOffset = INDEX_NONE;
				bNeedNativeBindPins = true;
			}
			if (bFreshHasInputPin && !PropertyState.bPendingRemoval)
			{
				const int32 OldSlotOff = PropertyState.ModifierDataSlotOffset;
				PropertyState.ModifierDataSlotOffset = DB.GetOrAllocateOverrideSlot(
					DB.ModifierOverrideOffsets,
					FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, FreshInputPin.PinName },
					FreshInputPin.PinType,
					FreshInputPin.StructType);
				if (PropertyState.ModifierDataSlotOffset != OldSlotOff || bShapeChanged)
				{
					bNeedNativeBindPins = true;
					PropertyState.bTargetApplied = false;
					PropertyState.bDiscreteSourceApplied = false;
				}
			}
		}
	}

	NodeState.CachedClassLayoutHash = CurrentHash;

	if (bNeedNativeBindPins && !NodeState.Node && NodeState.OwningEvaluator)
	{
		if (FComposableCameraNodeEvaluator* NodeEval =
			NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
		{
			NodeEval->BindPins();
		}
	}
#endif
}

#if WITH_EDITOR
bool UComposableCameraModifierRuntimeState::HasPropertyReferencingStruct(const UScriptStruct* TargetStruct) const
{
	const bool bWildcard = (TargetStruct == nullptr);
	for (const FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		const UComposableCameraCameraNodeBase* RefNode = ResolveRefNode(NodeState);
		const UClass* NodeClass = RefNode ? RefNode->GetClass() : nullptr;
		const uint64 CurrentHash = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(NodeClass);
		const bool bLayoutChanged = (!NodeClass || NodeState.CachedClassLayoutHash != CurrentHash);
		if (bWildcard && !NodeState.Properties.IsEmpty())
		{
			return true;
		}
		if (bLayoutChanged && !NodeState.Properties.IsEmpty())
		{
			return true;
		}

		TSet<const UScriptStruct*> Visited;
		for (const FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			if (DoesPropertyReferenceStruct(PropertyState.Property, TargetStruct))
			{
				return true;
			}
			if (PropertyState.bHasInputPin
				&& PropertyState.InputPin.PinType == EComposableCameraPinType::Struct
				&& PropertyState.InputPin.StructType)
			{
				Visited.Reset();
				if (FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(
					PropertyState.InputPin.StructType.Get(), TargetStruct, Visited))
				{
					return true;
				}
			}
			if (FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.BaselineValue.StructValue, TargetStruct)
				|| FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.SourceValue.StructValue, TargetStruct)
				|| FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.CurrentValue.StructValue, TargetStruct))
			{
				return true;
			}
		}
	}
	return false;
}

void UComposableCameraModifierRuntimeState::HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct)
{
	const bool bWildcard = (ChangedStruct == nullptr);
	TSet<const UScriptStruct*> Visited;

	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		const UComposableCameraCameraNodeBase* RefNode = ResolveRefNode(NodeState);
		const UClass* NodeClass = RefNode ? RefNode->GetClass() : nullptr;
		const uint64 CurrentHash = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(NodeClass);
		const bool bLayoutChanged = (!NodeClass || NodeState.CachedClassLayoutHash != CurrentHash);

		bool bNodeAffected = bWildcard || bLayoutChanged;
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			bool bMatches = bWildcard || bLayoutChanged;
			if (!bMatches)
			{
				const FProperty* Prop = PropertyState.Property;
				if (DoesPropertyReferenceStruct(Prop, ChangedStruct))
				{
					bMatches = true;
				}
				else if (PropertyState.bHasInputPin
					&& PropertyState.InputPin.PinType == EComposableCameraPinType::Struct
					&& PropertyState.InputPin.StructType)
				{
					Visited.Reset();
					bMatches = FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(
						PropertyState.InputPin.StructType.Get(), ChangedStruct, Visited);
				}
				if (!bMatches)
				{
					bMatches =
						FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.BaselineValue.StructValue, ChangedStruct)
						|| FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.SourceValue.StructValue, ChangedStruct)
						|| FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(PropertyState.CurrentValue.StructValue, ChangedStruct);
				}
			}

			if (bMatches)
			{
				PropertyState.BaselineValue.Reset();
				PropertyState.SourceValue.Reset();
				PropertyState.CurrentValue.Reset();
				PropertyState.bTargetApplied = false;
				PropertyState.bDiscreteSourceApplied = false;
				PropertyState.Property = nullptr;

				if (!NodeState.Node
					&& PropertyState.bHasInputPin
					&& !PropertyState.InputPin.PinName.IsNone()
					&& NodeState.OwningEvaluator
					&& NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
				{
					FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
					DB.ReleaseOverrideSlot(
						DB.ModifierOverrideOffsets,
						FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName });
				}
				PropertyState.ModifierDataSlotOffset = INDEX_NONE;
				bNodeAffected = true;
			}
		}

		if (bNodeAffected)
		{
			NodeState.CachedClassLayoutHash = 0;
		}
	}
}
#endif

void UComposableCameraModifierRuntimeState::ReconcileNode(
	FComposableCameraModifierNodeState& NodeState,
	const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers,
	UComposableCameraModifierTransitionBase* TransitionOverride,
	bool bResolveTransitionsFromAssets,
	bool bImmediate)
{
	RevalidateNodePropertyBindings(NodeState, ResolveRefNode(NodeState));
	for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
	{
		UComposableCameraModifierBase* PreviousModifier =
			PropertyState.DesiredModifier.Get();
		UComposableCameraNodeModifierDataAsset* PreviousAsset =
			PropertyState.DesiredAsset.Get();
		const ComposableCameraModifier::FModifierEntry* DesiredEntry =
			FindInPlacePropertyEntry(DesiredModifiers, PropertyState.PropertyName);
		UComposableCameraModifierBase* DesiredModifier =
			DesiredEntry ? DesiredEntry->Modifier.Get() : nullptr;
		UComposableCameraNodeModifierDataAsset* DesiredAsset =
			DesiredEntry ? DesiredEntry->Asset.Get() : nullptr;
		if (PreviousModifier == DesiredModifier
			&& PreviousAsset == DesiredAsset)
		{
			continue;
		}

		auto CaptureLiveSourceIfNeeded = [&]() -> bool
		{
			if (bImmediate || !PropertyState.Property)
			{
				PropertyState.SourceValue.Reset();
				return false;
			}
			if (NodeState.Node)
			{
				CapturePropertySnapshot(
					PropertyState.Property,
					PropertyState.FieldOffset,
					PropertyState.ValueKind,
					NodeState.Node.Get(),
					this,
					PropertyState.SourceValue);
				return PropertyState.SourceValue.bValid;
			}
			if (PropertyState.CurrentValue.bValid)
			{
				PropertyState.SourceValue = PropertyState.CurrentValue;
				return true;
			}
			return false;
		};

		if (DesiredModifier)
		{
			const EModifierPropertyTransitionKind TransitionKind =
				PreviousModifier
					? EModifierPropertyTransitionKind::Replace
					: EModifierPropertyTransitionKind::Enter;
			const bool bCapturedSource = CaptureLiveSourceIfNeeded();
			StartTransitionToModifier(
				PropertyState,
				bCapturedSource,
				DesiredModifier->NodeTemplate.Get(),
				ResolvePropertyTransition(
					TransitionKind,
					PreviousAsset,
					DesiredAsset,
					TransitionOverride,
					bResolveTransitionsFromAssets),
				false,
				bImmediate);
		}
		else if (PreviousModifier)
		{
			CaptureLiveSourceIfNeeded();
			StartExitTransition(
				PropertyState,
				ResolvePropertyTransition(
					EModifierPropertyTransitionKind::Exit,
					PreviousAsset,
					DesiredAsset,
					TransitionOverride,
					bResolveTransitionsFromAssets),
				bImmediate);
		}
		// Neither previous nor desired owns this property: preserve an
		// already-running exit instead of restarting its clock.

		PropertyState.DesiredModifier = DesiredModifier;
		PropertyState.DesiredAsset = DesiredAsset;
	}

	if (DesiredModifiers)
	{
		for (const auto& DesiredProperty : *DesiredModifiers)
		{
			const FName PropertyName = DesiredProperty.Key;
			const ComposableCameraModifier::FModifierEntry* DesiredEntry =
				PropertyName.IsNone()
					? nullptr
					: FindInPlacePropertyEntry(DesiredModifiers, PropertyName);
			if (!DesiredEntry)
			{
				continue;
			}

			const bool bAlreadyBound = NodeState.Properties.ContainsByPredicate(
				[PropertyName](const FComposableCameraModifierPropertyState& PropertyState)
				{
					return PropertyState.PropertyName == PropertyName;
				});
			if (!bAlreadyBound)
			{
				FComposableCameraModifierPropertyState* NewProperty =
					AddPropertyBinding(
						NodeState,
						PropertyName,
						DesiredEntry->Modifier->NodeTemplate.Get(),
						ResolvePropertyTransition(
							EModifierPropertyTransitionKind::Enter,
							nullptr,
							DesiredEntry->Asset.Get(),
							TransitionOverride,
							bResolveTransitionsFromAssets),
						bImmediate);
				if (NewProperty)
				{
					NewProperty->DesiredModifier = DesiredEntry->Modifier.Get();
					NewProperty->DesiredAsset = DesiredEntry->Asset.Get();
				}
			}
		}
	}

	if (bImmediate)
	{
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			ApplyProperty(NodeState, PropertyState);
		}

		for (int32 Index = NodeState.Properties.Num() - 1; Index >= 0; --Index)
		{
			if (NodeState.Properties[Index].bPendingRemoval)
			{
				NodeState.Properties.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
		}

		if (!NodeState.Node && NodeState.OwningEvaluator)
		{
			if (FComposableCameraNodeEvaluator* NodeEval =
				NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
			{
				NodeEval->BindPins();
			}
		}
	}
}

FComposableCameraModifierPropertyState*
UComposableCameraModifierRuntimeState::AddPropertyBinding(
	FComposableCameraModifierNodeState& NodeState,
	FName PropertyName,
	UComposableCameraCameraNodeBase* TargetTemplate,
	UComposableCameraModifierTransitionBase* Transition,
	bool bImmediate)
{
	const UComposableCameraCameraNodeBase* RefNode = NodeState.Node
		? static_cast<const UComposableCameraCameraNodeBase*>(NodeState.Node.Get())
		: NodeState.TemplateNode.Get();
	if (!RefNode || !TargetTemplate || TargetTemplate->GetClass() != RefNode->GetClass())
	{
		return nullptr;
	}

	FProperty* Property = FindFProperty<FProperty>(RefNode->GetClass(), PropertyName);
	if (!UComposableCameraModifierBase::IsNodePropertyOverridable(Property))
	{
		return nullptr;
	}

	FComposableCameraNodePinDeclaration InputPin;
	const bool bHasInputPin = RefNode->FindInputPinForModifierProperty(Property, InputPin);
	const bool bIsInstancedSubobject =
		Property->HasAnyPropertyFlags(CPF_InstancedReference) && Property->IsA<FObjectPropertyBase>();
	const bool bNativeEvaluatorSupportsNonPin = !NodeState.Node && bIsInstancedSubobject;
	if ((!bHasInputPin && !RefNode->SupportsInPlaceModifierProperty(PropertyName) && !bNativeEvaluatorSupportsNonPin)
		|| (bHasInputPin && InputPin.PinType == EComposableCameraPinType::Delegate))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("In-place Modifier skipped unsupported property '%s.%s'. "
				"Use an input pin or opt the node property into runtime mutation."),
			*GetNameSafe(RefNode->GetClass()), *PropertyName.ToString());
		return nullptr;
	}

	if (NodeState.CachedClassLayoutHash == 0)
	{
		NodeState.CachedClassLayoutHash =
			UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(RefNode->GetClass());
	}

	FComposableCameraModifierPropertyState& PropertyState =
		NodeState.Properties.AddDefaulted_GetRef();
	PropertyState.PropertyName = PropertyName;
	PropertyState.Property = Property;
	PropertyState.FieldOffset = Property->GetOffset_ForInternal();
	PropertyState.ValueKind = ClassifyModifierProperty(Property);
	PropertyState.bHasInputPin = bHasInputPin;
	PropertyState.InputPin = InputPin;
	PropertyState.bContinuous =
		UComposableCameraModifierBase::IsNodePropertyContinuouslyBlendable(Property);

	CapturePropertySnapshot(
		Property,
		PropertyState.FieldOffset,
		PropertyState.ValueKind,
		RefNode,
		static_cast<UObject*>(this),
		PropertyState.BaselineValue);

	if (NodeState.Node)
	{
		NodeState.Node->RegisterInPlaceModifierOverride(
			Property,
			bHasInputPin ? InputPin.PinName : NAME_None);
	}
	else if (bHasInputPin && NodeState.OwningEvaluator)
	{
		if (!NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
		{
			NodeState.OwningEvaluator->OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
		}
		FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
		PropertyState.ModifierDataSlotOffset = DB.GetOrAllocateOverrideSlot(
			DB.ModifierOverrideOffsets,
			FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, InputPin.PinName },
			InputPin.PinType,
			InputPin.StructType);
		ApplyLowerOrBaseline(NodeState, PropertyState);
		if (FComposableCameraNodeEvaluator* NodeEval =
			NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
		{
			NodeEval->BindPins();
		}
	}

	StartTransitionToModifier(
		PropertyState,
		false,
		TargetTemplate,
		Transition,
		true,
		bImmediate);
	return &PropertyState;
}

void UComposableCameraModifierRuntimeState::StartTransitionToModifier(
	FComposableCameraModifierPropertyState& PropertyState,
	bool bHasCapturedSource,
	UComposableCameraCameraNodeBase* TargetTemplate,
	UComposableCameraModifierTransitionBase* Transition,
	bool bUseLiveLowerSource,
	bool bImmediate)
{
	if (!bHasCapturedSource)
	{
		PropertyState.SourceValue.Reset();
	}
	PropertyState.TargetTemplate = TargetTemplate;
	PropertyState.Transition = bImmediate ? nullptr : Transition;
	PropertyState.ElapsedTime = 0.f;
	PropertyState.bSourceUsesLiveLower = bUseLiveLowerSource;
	PropertyState.bDiscreteSourceApplied = false;
	PropertyState.bTargetApplied = false;
	PropertyState.bPendingRemoval = false;
	PropertyState.Phase = bHasCapturedSource
		? EComposableCameraModifierPropertyPhase::Replacing
		: EComposableCameraModifierPropertyPhase::Entering;

	if (bImmediate || !Transition || Transition->Duration <= 0.f)
	{
		PropertyState.Phase = EComposableCameraModifierPropertyPhase::Active;
		PropertyState.Transition = nullptr;
	}
}

void UComposableCameraModifierRuntimeState::StartExitTransition(
	FComposableCameraModifierPropertyState& PropertyState,
	UComposableCameraModifierTransitionBase* Transition,
	bool bImmediate)
{
	PropertyState.TargetTemplate = nullptr;
	PropertyState.Transition = bImmediate ? nullptr : Transition;
	PropertyState.ElapsedTime = 0.f;
	PropertyState.bSourceUsesLiveLower = false;
	PropertyState.bDiscreteSourceApplied = false;
	PropertyState.bTargetApplied = false;
	PropertyState.bPendingRemoval = false;
	PropertyState.Phase = EComposableCameraModifierPropertyPhase::Exiting;

	if (bImmediate || !Transition || Transition->Duration <= 0.f)
	{
		PropertyState.bPendingRemoval = true;
	}
}

void UComposableCameraModifierRuntimeState::BeginCameraTick(float DeltaTime)
{
	const float SafeDeltaTime = FMath::Max(0.f, DeltaTime);
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		RevalidateNodePropertyBindings(NodeState, ResolveRefNode(NodeState));
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			if (PropertyState.Phase != EComposableCameraModifierPropertyPhase::Active
				&& !PropertyState.bPendingRemoval)
			{
				PropertyState.ElapsedTime += SafeDeltaTime;
			}
		}
	}
}

void UComposableCameraModifierRuntimeState::ApplyForNode(
	UComposableCameraCameraNodeBase* Node)
{
	FComposableCameraModifierNodeState* NodeState = FindNodeState(Node);
	if (!NodeState)
	{
		return;
	}
	RevalidateNodePropertyBindings(*NodeState, ResolveRefNode(*NodeState));

	for (FComposableCameraModifierPropertyState& PropertyState : NodeState->Properties)
	{
		ApplyProperty(*NodeState, PropertyState);
	}

	for (int32 Index = NodeState->Properties.Num() - 1; Index >= 0; --Index)
	{
		if (NodeState->Properties[Index].bPendingRemoval)
		{
			NodeState->Properties.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
}

void UComposableCameraModifierRuntimeState::ApplyForNodeIndex(
	FComposableCameraEvaluator& Evaluator,
	int32 RuntimeNodeIndex)
{
	FComposableCameraModifierNodeState* NodeState = FindNodeStateByIndex(RuntimeNodeIndex);
	if (!NodeState)
	{
		return;
	}
	NodeState->OwningEvaluator = &Evaluator;
	RevalidateNodePropertyBindings(*NodeState, ResolveRefNode(*NodeState));

	for (FComposableCameraModifierPropertyState& PropertyState : NodeState->Properties)
	{
		ApplyProperty(*NodeState, PropertyState);
	}

	for (int32 Index = NodeState->Properties.Num() - 1; Index >= 0; --Index)
	{
		if (NodeState->Properties[Index].bPendingRemoval)
		{
			NodeState->Properties.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
}

void UComposableCameraModifierRuntimeState::ReapplyAfterNodeReset(FComposableCameraEvaluator& Evaluator)
{
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		NodeState.OwningEvaluator = &Evaluator;
	}
	ReapplyAfterNodeReset();
}

void UComposableCameraModifierRuntimeState::ReapplyAfterNodeReset()
{
	TGuardValue<bool> Suppress(bSuppressNotifications, true);
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		RevalidateNodePropertyBindings(NodeState, ResolveRefNode(NodeState));
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			if (PropertyState.bPendingRemoval || !PropertyState.Property)
			{
				continue;
			}
			// Re-establish pin ownership / ModifierOverrideOffsets slot after Evaluator::ResetState()
			// restored baseline properties and reseeded DataBlock (`[P1-3]`).
			if (NodeState.Node)
			{
				NodeState.Node->RegisterInPlaceModifierOverride(
					PropertyState.Property,
					PropertyState.bHasInputPin ? PropertyState.InputPin.PinName : NAME_None);
			}
			else if (PropertyState.bHasInputPin && NodeState.OwningEvaluator)
			{
				if (!NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
				{
					NodeState.OwningEvaluator->OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
				}
				FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
				PropertyState.ModifierDataSlotOffset = DB.GetOrAllocateOverrideSlot(
					DB.ModifierOverrideOffsets,
					FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName },
					PropertyState.InputPin.PinType,
					PropertyState.InputPin.StructType);
			}

			PropertyState.bTargetApplied = false;
			PropertyState.bDiscreteSourceApplied = false;
			ApplyProperty(NodeState, PropertyState);
		}

		if (!NodeState.Node && NodeState.OwningEvaluator)
		{
			if (FComposableCameraNodeEvaluator* NodeEval =
				NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
			{
				NodeEval->BindPins();
			}
		}
	}
}

void UComposableCameraModifierRuntimeState::ApplyProperty(
	FComposableCameraModifierNodeState& NodeState,
	FComposableCameraModifierPropertyState& PropertyState)
{
	if (!NodeState.Node && !NodeState.TemplateNode)
	{
		PropertyState.bPendingRemoval = true;
		return;
	}

	if (PropertyState.bPendingRemoval || !PropertyState.Property)
	{
		ReleaseProperty(NodeState, PropertyState);
		return;
	}

	const bool bActive =
		PropertyState.Phase == EComposableCameraModifierPropertyPhase::Active;
	if (bActive && PropertyState.bTargetApplied)
	{
		return;
	}
	const float Weight = bActive
		? 1.f
		: PropertyState.Transition
			? PropertyState.Transition->EvaluateWeight(PropertyState.ElapsedTime)
			: 1.f;
	const bool bTimeFinished = bActive
		|| !PropertyState.Transition
		|| PropertyState.ElapsedTime >= PropertyState.Transition->Duration;

	if (PropertyState.bContinuous)
	{
		const float EffectiveWeight = bTimeFinished ? 1.f : Weight;
		ApplyContinuousValue(NodeState, PropertyState, EffectiveWeight);
		if (!bSuppressNotifications)
		{
			NotifyNodeModifierChanged(NodeState, PropertyState.PropertyName);
		}

		if (bTimeFinished)
		{
			if (PropertyState.Phase == EComposableCameraModifierPropertyPhase::Exiting)
			{
				ReleaseProperty(NodeState, PropertyState);
			}
			else
			{
				PropertyState.Phase = EComposableCameraModifierPropertyPhase::Active;
				PropertyState.bTargetApplied = true;
				PropertyState.SourceValue.Reset();
				PropertyState.Transition = nullptr;
			}
		}
		return;
	}

	const float SwitchWeight = PropertyState.Transition
		? PropertyState.Transition->DiscreteSwitchWeight
		: 1.f;
	const bool bUseTarget = bActive || Weight >= SwitchWeight || bTimeFinished;
	if (PropertyState.Phase == EComposableCameraModifierPropertyPhase::Exiting)
	{
		if (bUseTarget)
		{
			ReleaseProperty(NodeState, PropertyState);
		}
		else if (PropertyState.SourceValue.bValid && !PropertyState.bDiscreteSourceApplied)
		{
			if (NodeState.Node)
			{
				ApplySnapshotToContainer(
					PropertyState.Property,
					PropertyState.FieldOffset,
					PropertyState.ValueKind,
					NodeState.Node.Get(),
					PropertyState.SourceValue);
			}
			else
			{
				WriteSnapshotToNativeEvaluatorSlot(NodeState, PropertyState, PropertyState.SourceValue);
			}
			PropertyState.bDiscreteSourceApplied = true;
		}
		return;
	}

	if (bUseTarget)
	{
		if (NodeState.Node)
		{
			CopyPropertyFromTemplate(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				NodeState.Node.Get(),
				PropertyState.TargetTemplate.Get());
		}
		else if (PropertyState.TargetTemplate)
		{
			FComposableCameraModifierPropertyValue TargetSnap;
			CapturePropertySnapshot(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				PropertyState.TargetTemplate.Get(),
				static_cast<UObject*>(this),
				TargetSnap);
			WriteSnapshotToNativeEvaluatorSlot(NodeState, PropertyState, TargetSnap);
		}
		if (!bSuppressNotifications)
		{
			NotifyNodeModifierChanged(NodeState, PropertyState.PropertyName);
		}
		PropertyState.Phase = EComposableCameraModifierPropertyPhase::Active;
		PropertyState.bTargetApplied = true;
		PropertyState.SourceValue.Reset();
		PropertyState.Transition = nullptr;
	}
	else if (PropertyState.bSourceUsesLiveLower)
	{
		if (PropertyState.bHasInputPin || !PropertyState.bDiscreteSourceApplied)
		{
			ApplyLowerOrBaseline(NodeState, PropertyState);
			PropertyState.bDiscreteSourceApplied = true;
			if (!bSuppressNotifications)
			{
				NotifyNodeModifierChanged(NodeState, PropertyState.PropertyName);
			}
		}
	}
	else if (PropertyState.SourceValue.bValid && !PropertyState.bDiscreteSourceApplied)
	{
		if (NodeState.Node)
		{
			ApplySnapshotToContainer(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				NodeState.Node.Get(),
				PropertyState.SourceValue);
		}
		else
		{
			WriteSnapshotToNativeEvaluatorSlot(NodeState, PropertyState, PropertyState.SourceValue);
		}
		PropertyState.bDiscreteSourceApplied = true;
	}
}

void UComposableCameraModifierRuntimeState::ReleaseProperty(
	FComposableCameraModifierNodeState& NodeState,
	FComposableCameraModifierPropertyState& PropertyState)
{
	RevalidateNodePropertyBindings(NodeState, ResolveRefNode(NodeState));
	if (NodeState.Node)
	{
		if (PropertyState.Property)
		{
			ApplyLowerOrBaseline(NodeState, PropertyState);
		}
		if (PropertyState.FieldOffset >= 0)
		{
			NodeState.Node->UnregisterInPlaceModifierOverride(PropertyState.FieldOffset);
		}
		if (!bSuppressNotifications)
		{
			NodeState.Node->NotifyModifierPropertyChanged(PropertyState.PropertyName);
		}
	}
	else if (NodeState.OwningEvaluator)
	{
		if (PropertyState.bHasInputPin && NodeState.OwningEvaluator->OwnedRuntimeDataBlock)
		{
			NodeState.OwningEvaluator->OwnedRuntimeDataBlock->ReleaseOverrideSlot(
				NodeState.OwningEvaluator->OwnedRuntimeDataBlock->ModifierOverrideOffsets,
				FComposableCameraPinKey{ NodeState.RuntimeNodeIndex, PropertyState.InputPin.PinName });
		}
		if (FComposableCameraNodeEvaluator* NodeEval =
			NodeState.OwningEvaluator->GetCameraNodeEvaluator(NodeState.RuntimeNodeIndex))
		{
			if (PropertyState.ValueKind == EComposableCameraModifierValueKind::InstancedObject)
			{
				NodeEval->ClearInstancedSubobjectOverride(PropertyState.PropertyName);
			}
			NodeEval->BindPins();
			if (!bSuppressNotifications)
			{
				NodeEval->NotifyModifierPropertyChanged(PropertyState.PropertyName);
			}
		}
	}
	PropertyState.ModifierDataSlotOffset = INDEX_NONE;
	PropertyState.CurrentValue.Reset();
	PropertyState.bPendingRemoval = true;
}

void UComposableCameraModifierRuntimeState::EndCameraTick()
{
	PruneEmptyNodeStates();
}

void UComposableCameraModifierRuntimeState::PruneEmptyNodeStates()
{
	for (int32 Index = NodeStates.Num() - 1; Index >= 0; --Index)
	{
		FComposableCameraModifierNodeState& NodeState = NodeStates[Index];
		if (NodeState.Properties.IsEmpty())
		{
			NodeStates.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}
}

bool UComposableCameraModifierRuntimeState::HasBindings() const
{
	for (const FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		if (!NodeState.Properties.IsEmpty())
		{
			return true;
		}
	}
	return false;
}

bool UComposableCameraModifierRuntimeState::HasBindingsForNodeIndex(int32 RuntimeNodeIndex) const
{
	if (RuntimeNodeIndex < 0)
	{
		return false;
	}
	for (const FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		if (NodeState.RuntimeNodeIndex == RuntimeNodeIndex && !NodeState.Properties.IsEmpty())
		{
			return true;
		}
	}
	return false;
}

void UComposableCameraModifierRuntimeState::BuildDebugSnapshot(
	TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const
{
#if !UE_BUILD_SHIPPING
	for (const FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		const UComposableCameraCameraNodeBase* RefNode = ResolveRefNode(NodeState);
		const_cast<UComposableCameraModifierRuntimeState*>(this)->RevalidateNodePropertyBindings(
			const_cast<FComposableCameraModifierNodeState&>(NodeState), RefNode);
		if (!RefNode)
		{
			continue;
		}

		for (const FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			if (!PropertyState.Property || PropertyState.bPendingRemoval)
			{
				continue;
			}

			FComposableCameraModifierPropertyDebugSnapshot& Item = Out.AddDefaulted_GetRef();
			Item.NodeClassPath = RefNode->GetClass()->GetPathName();
			Item.NodeClassName = FName::NameToDisplayString(RefNode->GetClass()->GetName(), false);
			Item.PropertyName = PropertyState.PropertyName.ToString();
			Item.OwnerName = PropertyState.DesiredAsset
				? PropertyState.DesiredAsset->GetName()
				: FString();
			Item.Phase = PropertyState.Phase;
			Item.Progress = PropertyState.Phase == EComposableCameraModifierPropertyPhase::Active
				? 1.f
				: PropertyState.Transition && PropertyState.Transition->Duration > 0.f
					? FMath::Clamp(PropertyState.ElapsedTime / PropertyState.Transition->Duration, 0.f, 1.f)
					: 1.f;

			const FProperty* Property = PropertyState.Property;
			if (NodeState.Node)
			{
				Property->ExportTextItem_Direct(
					Item.CurrentValue,
					Property->ContainerPtrToValuePtr<void>(NodeState.Node.Get()),
					nullptr, nullptr, PPF_None);
			}
			else if (NodeState.OwningEvaluator
				&& NodeState.OwningEvaluator->OwnedRuntimeDataBlock
				&& PropertyState.ModifierDataSlotOffset >= 0
				&& PropertyState.bHasInputPin)
			{
				const FComposableCameraRuntimeDataBlock& DB = *NodeState.OwningEvaluator->OwnedRuntimeDataBlock;
				const int32 Off = PropertyState.ModifierDataSlotOffset;
				if (DB.IsStructSlotOffset(Off))
				{
					if (const FInstancedStruct* Slot = DB.TryGetStructSlot(Off, PropertyState.InputPin.StructType))
					{
						Slot->GetScriptStruct()->ExportText(Item.CurrentValue, Slot->GetMemory(), nullptr, nullptr, PPF_None, nullptr);
					}
				}
				else if (PropertyState.InputPin.PinType == EComposableCameraPinType::Actor)
				{
					Item.CurrentValue = GetNameSafe(DB.ReadValue<AActor*>(Off));
				}
				else if (PropertyState.InputPin.PinType == EComposableCameraPinType::Object)
				{
					Item.CurrentValue = GetNameSafe(DB.ReadValue<UObject*>(Off));
				}
				else if (PropertyState.InputPin.PinType == EComposableCameraPinType::Bool)
				{
					// Bool slots are canonical 1-byte values; FBoolProperty bitfield export would
					// apply ByteOffset/FieldMask (and ElementSize) to the slot and read the wrong bit
					// or adjacent pin memory.
					if (Off >= 0 && Off + static_cast<int32>(sizeof(bool)) <= DB.Storage.Num())
					{
						Item.CurrentValue = DB.ReadValue<bool>(Off) ? TEXT("True") : TEXT("False");
					}
				}
				else if (PropertyState.InputPin.PinType == EComposableCameraPinType::Enum)
				{
					// Enum slots are stored as canonical int64, independent of the backing property width.
					if (Off >= 0 && Off + static_cast<int32>(sizeof(int64)) <= DB.Storage.Num())
					{
						const int64 RawEnumValue = DB.ReadValue<int64>(Off);
						const UEnum* EnumType = PropertyState.InputPin.EnumType.Get();
						Item.CurrentValue = EnumType
							? EnumType->GetNameStringByValue(RawEnumValue)
							: LexToString(RawEnumValue);
					}
				}
				else if (Off >= 0
					&& Off + Property->GetSize() <= DB.Storage.Num()
					&& (PropertyState.InputPin.PinType != EComposableCameraPinType::Struct
						|| (PropertyState.InputPin.StructType
							&& IsBytewiseSafeStruct(PropertyState.InputPin.StructType)
							&& Property->GetSize() == PropertyState.InputPin.StructType->GetStructureSize())))
				{
					Property->ExportTextItem_Direct(
						Item.CurrentValue,
						DB.Storage.GetData() + Off,
						nullptr, nullptr, PPF_None);
				}
			}
			else
			{
				Property->ExportTextItem_Direct(
					Item.CurrentValue,
					Property->ContainerPtrToValuePtr<void>(RefNode),
					nullptr, nullptr, PPF_None);
			}

			if (PropertyState.Phase == EComposableCameraModifierPropertyPhase::Exiting)
			{
				Item.TargetValue = PropertyState.bHasInputPin
					? TEXT("Live Lower") : TEXT("Baseline");
			}
			else if (PropertyState.TargetTemplate)
			{
				Property->ExportTextItem_Direct(
					Item.TargetValue,
					Property->ContainerPtrToValuePtr<void>(PropertyState.TargetTemplate.Get()),
					nullptr, nullptr, PPF_None);
			}
			else
			{
				Item.TargetValue = TEXT("(Unavailable)");
			}
		}
	}
#else
	(void)Out;
#endif
}
