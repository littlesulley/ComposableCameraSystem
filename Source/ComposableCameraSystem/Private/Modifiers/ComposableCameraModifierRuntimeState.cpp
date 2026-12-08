// Copyright 2026 Sulley. All Rights Reserved.

#include "Modifiers/ComposableCameraModifierRuntimeState.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierTransition.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "UObject/FieldPath.h"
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
			TArray<const FStructProperty*> EncounteredStructProps;
			if (Property->ContainsObjectReference(EncounteredStructProps) && InstancedOuter)
			{
				// Rare container/interface property holding UObject references (e.g. TArray<TObjectPtr<...>>):
				// allocate a blank transient shell (NOT DuplicateObject, so sibling instanced subobjects are never cloned)
				// and copy only this single property so standard UObject GC tracks all nested references.
				UObject* Shell = NewObject<UObject>(InstancedOuter, SourceContainer->GetClass(), NAME_None, RF_Transient);
				Property->CopyCompleteValue_InContainer(Shell, SourceContainer);
				OutValue.ObjectValue = Shell;
				OutValue.bValid = true;
				return;
			}

			void* RawMem = FMemory::Malloc(Property->GetSize(), Property->GetMinAlignment());
			Property->InitializeValue(RawMem);
			Property->CopyCompleteValue(RawMem, Property->ContainerPtrToValuePtr<void>(SourceContainer));
			TFieldPath<const FProperty> SafeProperty(Property);
			OutValue.DynamicPropertyStorage = TSharedPtr<void>(
				RawMem,
				[SafeProperty](void* Ptr)
				{
					if (Ptr)
					{
						if (const FProperty* Resolved = SafeProperty.Get())
						{
							Resolved->DestroyValue(Ptr);
						}
						FMemory::Free(Ptr);
					}
				});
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
			if (Snapshot.PodBytes.Num() == ByteSize)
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
			if (Snapshot.ObjectValue && Snapshot.ObjectValue->GetClass() == Destination->GetClass())
			{
				Property->CopyCompleteValue_InContainer(Destination, Snapshot.ObjectValue.Get());
			}
			else if (Snapshot.DynamicPropertyStorage.IsValid())
			{
				Property->CopyCompleteValue(
					Property->ContainerPtrToValuePtr<void>(Destination),
					Snapshot.DynamicPropertyStorage.Get());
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

		if (Kind != EComposableCameraModifierValueKind::Bool
			&& Kind != EComposableCameraModifierValueKind::Object
			&& Kind != EComposableCameraModifierValueKind::NonPodStruct
			&& Kind != EComposableCameraModifierValueKind::GenericProperty)
		{
			FMemory::Memcpy(
				reinterpret_cast<uint8*>(Destination) + FieldOffset,
				reinterpret_cast<const uint8*>(SourceTemplate) + FieldOffset,
				Property->GetSize());
			return;
		}

		Property->CopyCompleteValue_InContainer(Destination, SourceTemplate);
	}

	template<typename T>
	T ReadLowerOrBaseline(
		const FComposableCameraModifierNodeState& NodeState,
		const FComposableCameraModifierPropertyState& PropertyState)
	{
		T Value{};
		if (PropertyState.bHasInputPin && NodeState.Node)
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
		return PropertyState.TargetTemplate
			? ReadPodAtOffset<T>(PropertyState.TargetTemplate.Get(), PropertyState.FieldOffset)
			: T{};
	}

	bool ApplyContinuousValue(
		FComposableCameraModifierNodeState& NodeState,
		FComposableCameraModifierPropertyState& PropertyState,
		float Weight)
	{
		UComposableCameraCameraNodeBase* Node = NodeState.Node.Get();
		if (!Node || !PropertyState.Property || PropertyState.FieldOffset < 0)
		{
			return false;
		}

		const bool bTargetUsesLower =
			PropertyState.Phase == EComposableCameraModifierPropertyPhase::Exiting;
		const int32 Offset = PropertyState.FieldOffset;

		switch (PropertyState.ValueKind)
		{
		case EComposableCameraModifierValueKind::Float:
		{
			const float Source = ResolveSourceEndpoint<float>(NodeState, PropertyState);
			const float Target = ResolveTargetEndpoint<float>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<float>(Node, Offset, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Double:
		{
			const double Source = ResolveSourceEndpoint<double>(NodeState, PropertyState);
			const double Target = ResolveTargetEndpoint<double>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<double>(Node, Offset, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector2D:
		{
			const FVector2D Source = ResolveSourceEndpoint<FVector2D>(NodeState, PropertyState);
			const FVector2D Target = ResolveTargetEndpoint<FVector2D>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<FVector2D>(Node, Offset, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector3D:
		{
			const FVector Source = ResolveSourceEndpoint<FVector>(NodeState, PropertyState);
			const FVector Target = ResolveTargetEndpoint<FVector>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<FVector>(Node, Offset, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Vector4:
		{
			const FVector4 Source = ResolveSourceEndpoint<FVector4>(NodeState, PropertyState);
			const FVector4 Target = ResolveTargetEndpoint<FVector4>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<FVector4>(Node, Offset, FMath::Lerp(Source, Target, Weight));
			return true;
		}
		case EComposableCameraModifierValueKind::Rotator:
		{
			const FRotator Source = ResolveSourceEndpoint<FRotator>(NodeState, PropertyState);
			const FRotator Target = ResolveTargetEndpoint<FRotator>(NodeState, PropertyState, bTargetUsesLower);
			const FRotator Result = FQuat::Slerp(Source.Quaternion(), Target.Quaternion(), Weight).Rotator();
			WritePodAtOffset<FRotator>(Node, Offset, Result);
			return true;
		}
		case EComposableCameraModifierValueKind::Transform:
		{
			const FTransform Source = ResolveSourceEndpoint<FTransform>(NodeState, PropertyState);
			const FTransform Target = ResolveTargetEndpoint<FTransform>(NodeState, PropertyState, bTargetUsesLower);
			FTransform Result;
			Result.Blend(Source, Target, Weight);
			WritePodAtOffset<FTransform>(Node, Offset, Result);
			return true;
		}
		case EComposableCameraModifierValueKind::LinearColor:
		{
			const FLinearColor Source = ResolveSourceEndpoint<FLinearColor>(NodeState, PropertyState);
			const FLinearColor Target = ResolveTargetEndpoint<FLinearColor>(NodeState, PropertyState, bTargetUsesLower);
			WritePodAtOffset<FLinearColor>(Node, Offset, FMath::Lerp(Source, Target, Weight));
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
		if (PropertyState.bHasInputPin
			&& NodeState.Node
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
	for (UComposableCameraCameraNodeBase* Node : Evaluator.CameraNodes)
	{
		if (!Node)
		{
			continue;
		}

		const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers =
			EffectiveModifiers.Find(Node->GetClass());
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
				*GetNameSafe(Node->GetClass()));
		}

		FComposableCameraModifierNodeState* NodeState = FindNodeState(Node);
		if (!NodeState && !HasInPlacePropertyEntry(DesiredModifiers))
		{
			continue;
		}
		if (!NodeState)
		{
			FComposableCameraModifierNodeState& NewState = NodeStates.AddDefaulted_GetRef();
			NewState.Node = Node;
			NodeState = &NewState;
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
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		if (NodeState.Node == Node)
		{
			return &NodeState;
		}
	}
	return nullptr;
}

void UComposableCameraModifierRuntimeState::ReconcileNode(
	FComposableCameraModifierNodeState& NodeState,
	const ComposableCameraModifier::T_PropertyModifier* DesiredModifiers,
	UComposableCameraModifierTransitionBase* TransitionOverride,
	bool bResolveTransitionsFromAssets,
	bool bImmediate)
{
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
			if (bImmediate || !NodeState.Node || !PropertyState.Property)
			{
				PropertyState.SourceValue.Reset();
				return false;
			}
			CapturePropertySnapshot(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				NodeState.Node.Get(),
				this,
				PropertyState.SourceValue);
			return PropertyState.SourceValue.bValid;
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
	UComposableCameraCameraNodeBase* Node = NodeState.Node.Get();
	if (!Node || !TargetTemplate || TargetTemplate->GetClass() != Node->GetClass())
	{
		return nullptr;
	}

	FProperty* Property = FindFProperty<FProperty>(Node->GetClass(), PropertyName);
	if (!UComposableCameraModifierBase::IsNodePropertyOverridable(Property))
	{
		return nullptr;
	}

	FComposableCameraNodePinDeclaration InputPin;
	const bool bHasInputPin = Node->FindInputPinForModifierProperty(Property, InputPin);
	if ((!bHasInputPin && !Node->SupportsInPlaceModifierProperty(PropertyName))
		|| (bHasInputPin && InputPin.PinType == EComposableCameraPinType::Delegate))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("In-place Modifier skipped unsupported property '%s.%s'. "
				"Use an input pin or opt the node property into runtime mutation."),
			*GetNameSafe(Node->GetClass()), *PropertyName.ToString());
		return nullptr;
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
		Node,
		this,
		PropertyState.BaselineValue);

	Node->RegisterInPlaceModifierOverride(
		Property,
		bHasInputPin ? InputPin.PinName : NAME_None);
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

void UComposableCameraModifierRuntimeState::ReapplyAfterNodeReset()
{
	TGuardValue<bool> Suppress(bSuppressNotifications, true);
	for (FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		for (FComposableCameraModifierPropertyState& PropertyState : NodeState.Properties)
		{
			PropertyState.bTargetApplied = false;
			PropertyState.bDiscreteSourceApplied = false;
			ApplyProperty(NodeState, PropertyState);
		}
	}
}

void UComposableCameraModifierRuntimeState::ApplyProperty(
	FComposableCameraModifierNodeState& NodeState,
	FComposableCameraModifierPropertyState& PropertyState)
{
	if (!NodeState.Node || !PropertyState.Property)
	{
		PropertyState.bPendingRemoval = true;
		return;
	}

	if (PropertyState.bPendingRemoval)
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
			NodeState.Node->NotifyModifierPropertyChanged(PropertyState.PropertyName);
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
			ApplySnapshotToContainer(
				PropertyState.Property,
				PropertyState.FieldOffset,
				PropertyState.ValueKind,
				NodeState.Node.Get(),
				PropertyState.SourceValue);
			PropertyState.bDiscreteSourceApplied = true;
		}
		return;
	}

	if (bUseTarget)
	{
		CopyPropertyFromTemplate(
			PropertyState.Property,
			PropertyState.FieldOffset,
			PropertyState.ValueKind,
			NodeState.Node.Get(),
			PropertyState.TargetTemplate.Get());
		if (!bSuppressNotifications)
		{
			NodeState.Node->NotifyModifierPropertyChanged(PropertyState.PropertyName);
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
				NodeState.Node->NotifyModifierPropertyChanged(PropertyState.PropertyName);
			}
		}
	}
	else if (PropertyState.SourceValue.bValid && !PropertyState.bDiscreteSourceApplied)
	{
		ApplySnapshotToContainer(
			PropertyState.Property,
			PropertyState.FieldOffset,
			PropertyState.ValueKind,
			NodeState.Node.Get(),
			PropertyState.SourceValue);
		PropertyState.bDiscreteSourceApplied = true;
	}
}

void UComposableCameraModifierRuntimeState::ReleaseProperty(
	FComposableCameraModifierNodeState& NodeState,
	FComposableCameraModifierPropertyState& PropertyState)
{
	ApplyLowerOrBaseline(NodeState, PropertyState);
	if (NodeState.Node)
	{
		NodeState.Node->UnregisterInPlaceModifierOverride(PropertyState.FieldOffset);
		if (!bSuppressNotifications)
		{
			NodeState.Node->NotifyModifierPropertyChanged(PropertyState.PropertyName);
		}
	}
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

void UComposableCameraModifierRuntimeState::BuildDebugSnapshot(
	TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const
{
#if !UE_BUILD_SHIPPING
	for (const FComposableCameraModifierNodeState& NodeState : NodeStates)
	{
		const UComposableCameraCameraNodeBase* Node = NodeState.Node.Get();
		if (!Node)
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
			Item.NodeClassPath = Node->GetClass()->GetPathName();
			Item.NodeClassName = FName::NameToDisplayString(Node->GetClass()->GetName(), false);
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
			Property->ExportTextItem_Direct(
				Item.CurrentValue,
				Property->ContainerPtrToValuePtr<void>(Node),
				nullptr, nullptr, PPF_None);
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
