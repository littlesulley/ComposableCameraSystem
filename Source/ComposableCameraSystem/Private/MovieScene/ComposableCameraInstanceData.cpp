// Copyright 2026 Sulley. All Rights Reserved.
#include "MovieScene/ComposableCameraInstanceData.h"

#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "GameFramework/Actor.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "Nodes/ComposableCameraCompositionFramingNode.h"
#include "UObject/LinkerLoad.h"
#include "UObject/UnrealType.h"

namespace UE::ComposableCameras::InstanceData
{
static void Gather(UStruct* Struct, void* Memory, const FString& Prefix, TArray<FComposableCameraInstanceField>& Fields)
{
	if (!Struct || !Memory) return;
	for (TFieldIterator<FProperty> It(Struct); It; ++It)
	{
		FProperty* Property = *It;
		if (!Property->HasAnyPropertyFlags(CPF_Edit) || Property->HasAnyPropertyFlags(CPF_Transient)) continue;
		void* Value = Property->ContainerPtrToValuePtr<void>(Memory);
		const FString Path = Prefix + TEXT(".") + Property->GetName();
		if (FStructProperty* Nested = CastField<FStructProperty>(Property))
		{
			Gather(Nested->Struct, Value, Path, Fields);
			continue;
		}
		EComposableCameraInstanceFieldType Type;
		if (CastField<FBoolProperty>(Property)) Type = EComposableCameraInstanceFieldType::Boolean;
		else if (CastField<FEnumProperty>(Property)) Type = EComposableCameraInstanceFieldType::Integer;
		else if (const FNumericProperty* Numeric = CastField<FNumericProperty>(Property))
		{
			// Integer channels are int32; do not silently narrow arbitrary 64-bit inputs.
			if (Numeric->IsInteger() && Property->GetElementSize() > sizeof(int32)) continue;
			Type = Numeric->IsFloatingPoint() ? EComposableCameraInstanceFieldType::Number : EComposableCameraInstanceFieldType::Integer;
		}
		else if (CastField<FObjectPropertyBase>(Property)) Type = EComposableCameraInstanceFieldType::Object;
		else continue;
		Fields.Add({ FName(*Path), Property, Value, Type });
	}
}
}

double FComposableCameraInstanceField::ReadNumber() const
{
	if (const FBoolProperty* Boolean = CastField<FBoolProperty>(Property)) return Boolean->GetPropertyValue(Value) ? 1.0 : 0.0;
	if (const FEnumProperty* Enum = CastField<FEnumProperty>(Property)) return static_cast<double>(Enum->GetUnderlyingProperty()->GetSignedIntPropertyValue(Value));
	if (const FNumericProperty* Numeric = CastField<FNumericProperty>(Property))
		return Numeric->IsFloatingPoint() ? Numeric->GetFloatingPointPropertyValue(Value) : static_cast<double>(Numeric->GetSignedIntPropertyValue(Value));
	return 0.0;
}

void FComposableCameraInstanceField::WriteNumber(double Number) const
{
	if (!FMath::IsFinite(Number)) return;
	if (FBoolProperty* Boolean = CastField<FBoolProperty>(Property)) Boolean->SetPropertyValue(Value, Number != 0.0);
	else if (FEnumProperty* Enum = CastField<FEnumProperty>(Property)) Enum->GetUnderlyingProperty()->SetIntPropertyValue(Value, static_cast<int64>(Number));
	else if (FNumericProperty* Numeric = CastField<FNumericProperty>(Property))
	{
		if (Numeric->IsFloatingPoint()) Numeric->SetFloatingPointPropertyValue(Value, Number);
		else Numeric->SetIntPropertyValue(Value, static_cast<int64>(Number));
	}
}

void FComposableCameraInstanceField::WriteObject(UObject* Object) const
{
	if (FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		ObjectProperty->SetObjectPropertyValue(Value, Object && Object->IsA(ObjectProperty->PropertyClass) ? Object : nullptr);
}

void UComposableCameraInstanceData::InitializeFromType(UComposableCameraTypeAsset* Type)
{
	bComposition = false;
	SourcePreset = nullptr;
	BuiltInType = nullptr;
	Subjects.Reset();
	Camera = FComposableCameraTypeAssetReference();
	Camera.TypeAsset = Type;
	Camera.RebuildBagsFromTypeAsset();
	if (!Type) { RefreshTypeInterface(); return; }
	{
		// First-wins seeding (matching UPropertyBag::GetOrCreateFromDescs): a later duplicate
		// name must never overwrite the surviving descriptor's type.
		TSet<FName> SeededParameters;
		for (const FComposableCameraExposedParameter& Parameter : Type->ExposedParameters)
		{
			bool bAlreadySeeded = false;
			if (Parameter.ParameterName.IsNone()
				|| Parameter.PinType == EComposableCameraPinType::Delegate
				|| (Parameter.PinType == EComposableCameraPinType::Struct && !Parameter.StructType))
			{
				continue;
			}
			SeededParameters.Add(Parameter.ParameterName, &bAlreadySeeded);
			if (!bAlreadySeeded)
			{
				UE::ComposableCameras::ExposedBag::SetBagValueFromString(
					Camera.Parameters, Parameter.ParameterName, Parameter.PinType, Parameter.StructType, Parameter.EnumType, Type->GetExposedParameterDefaultValue(Parameter));
			}
		}
		TSet<FName> SeededVariables;
		for (const FComposableCameraInternalVariable& Variable : Type->ExposedVariables)
		{
			bool bAlreadySeeded = false;
			if (Variable.VariableName.IsNone()
				|| Variable.VariableType == EComposableCameraPinType::Delegate
				|| (Variable.VariableType == EComposableCameraPinType::Struct && !Variable.StructType))
			{
				continue;
			}
			SeededVariables.Add(Variable.VariableName, &bAlreadySeeded);
			if (!bAlreadySeeded)
			{
				UE::ComposableCameras::ExposedBag::SetBagValueFromString(
					Camera.Variables, Variable.VariableName, Variable.VariableType, Variable.StructType, Variable.EnumType, Variable.GetInitialValueAsString());
			}
		}
	}
	RefreshTypeInterface();
	RefreshSubjectSlots();
}

void UComposableCameraInstanceData::InitializeFromShot(const FComposableCameraShot& InShot, UComposableCameraShotAsset* Preset)
{
	BuiltInType = NewObject<UComposableCameraTypeAsset>(this, NAME_None, RF_Transactional);
	UComposableCameraCompositionFramingNode* Node = NewObject<UComposableCameraCompositionFramingNode>(BuiltInType, NAME_None, RF_Transactional);
	BuiltInType->NodeTemplates.Add(Node);
	BuiltInType->NodePinOverrides.AddDefaulted();
	FComposableCameraExecEntry Entry;
	Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
	Entry.CameraNodeIndex = 0;
	BuiltInType->FullExecChain.Add(Entry);
	BuiltInType->ExecutionOrder.Add(0);
	Camera = FComposableCameraTypeAssetReference();
	Camera.TypeAsset = BuiltInType;
	Camera.RebuildBagsFromTypeAsset();
	bComposition = true;
	SourcePreset = Preset;
	RefreshTypeInterface();
	Shot = InShot;
	Subjects.Reset();
	EnsureSubjectIdentities();
	// Sequence actor identity is supplied exclusively by Subjects, never by a preset's world paths.
	for (FComposableCameraShotTarget& Target : Shot.Targets) Target.Target.Actor.Reset();
	RefreshSubjectSlots();
}

void UComposableCameraInstanceData::CopyConfiguration(const UComposableCameraInstanceData& Source)
{
	Camera = Source.Camera;
	bComposition = Source.bComposition;
	Shot = Source.Shot;
	Subjects = Source.Subjects;
	SourcePreset = Source.SourcePreset;
	ValidatedType = Source.ValidatedType;
	ValidatedRevision = Source.ValidatedRevision;
	TypeInterfaceError = Source.TypeInterfaceError;
}

void UComposableCameraInstanceData::CopyForAuthoring(const UComposableCameraInstanceData& Source)
{
	CopyConfiguration(Source);
	BuiltInType = Source.BuiltInType ? DuplicateObject<UComposableCameraTypeAsset>(Source.BuiltInType, this) : nullptr;
	if (BuiltInType) Camera.TypeAsset = BuiltInType;
	RefreshTypeInterface();
	EnsureSubjectIdentities();
	RefreshSubjectSlots();
}

void UComposableCameraInstanceData::RefreshSubjectSlots()
{
	TArray<FComposableCameraInstanceField> Fields;
	GatherFields(Fields);
	for (const auto& Field : Fields)
	{
		const auto* Property = CastField<FObjectPropertyBase>(Field.Property);
		if (!Property || !Property->PropertyClass->IsChildOf(AActor::StaticClass())) continue;
		if (!Subjects.ContainsByPredicate([&](const auto& Slot) { return Slot.Input == Field.Path; }))
			Subjects.AddDefaulted_GetRef().Input = Field.Path;
	}
	// Removed fields retain their binding, just like orphaned animation channels. Undo or
	// restoring a graph input can recover the binding without silently assigning it elsewhere.
}

void UComposableCameraInstanceData::EnsureSubjectIdentities()
{
	TSet<FGuid> Seen;
	for (FComposableCameraShotTarget& Target : Shot.Targets)
	{
		if (!Target.SubjectId.IsValid() || Seen.Contains(Target.SubjectId)) Target.SubjectId = FGuid::NewGuid();
		Seen.Add(Target.SubjectId);
	}
}

void UComposableCameraInstanceData::GatherFields(TArray<FComposableCameraInstanceField>& OutFields)
{
	using namespace UE::ComposableCameras::InstanceData;
	OutFields.Reset();
	Gather(const_cast<UPropertyBag*>(Camera.Parameters.GetPropertyBagStruct()), Camera.Parameters.GetMutableValue().GetMemory(), TEXT("Parameters"), OutFields);
	Gather(const_cast<UPropertyBag*>(Camera.Variables.GetPropertyBagStruct()), Camera.Variables.GetMutableValue().GetMemory(), TEXT("Variables"), OutFields);
	if (Camera.TypeAsset)
		for (const auto& Parameter : Camera.TypeAsset->ExposedParameters)
			if (Parameter.bRequired)
			{
				const FName Path(*(TEXT("Parameters.") + Parameter.ParameterName.ToString()));
				for (auto& Field : OutFields)
					if (const auto* Object = CastField<FObjectPropertyBase>(Field.Property); Field.Path == Path && Object
						&& Object->PropertyClass->IsChildOf(AActor::StaticClass())) Field.bRequiredActor = true;
			}
	if (!bComposition) return;
	Gather(FComposableCameraShot::StaticStruct(), &Shot, TEXT("Shot"), OutFields);
	for (FComposableCameraShotTarget& Target : Shot.Targets)
	{
		if (!Target.SubjectId.IsValid()) continue;
		Gather(FComposableCameraShotTarget::StaticStruct(), &Target,
			TEXT("Shot.Targets.") + Target.SubjectId.ToString(EGuidFormats::Digits), OutFields);
	}
}

void UComposableCameraInstanceData::PostLoad()
{
	Super::PostLoad();
	EnsureSubjectIdentities();
	if (Camera.TypeAsset)
	{
		if (Camera.TypeAsset->HasAnyFlags(RF_NeedLoad))
		{
			if (FLinkerLoad* Linker = Camera.TypeAsset->GetLinker())
			{
				Linker->Preload(Camera.TypeAsset);
			}
		}
		if (!Camera.TypeAsset->HasAnyFlags(RF_NeedLoad)
			&& (IsInGameThread() || Camera.TypeAsset->IsPostLoadThreadSafe()))
		{
			Camera.TypeAsset->ConditionalPostLoad();
		}
	}
	RefreshTypeInterface();
	RefreshSubjectSlots();
}

#if WITH_EDITOR
void UComposableCameraInstanceData::PostEditUndo()
{
	Super::PostEditUndo();
	// Undo restores serialized bags, not the process-local validation cache.
	ValidatedType = nullptr; ValidatedRevision = 0; TypeInterfaceError.Reset();
	if (UMovieSceneComposableCameraInstanceTrack* Track = GetTypedOuter<UMovieSceneComposableCameraInstanceTrack>())
	{
		Track->MarkAsChanged();
	}
}

void UComposableCameraInstanceData::PostEditChangeProperty(FPropertyChangedEvent& Event)
{
	Super::PostEditChangeProperty(Event);
	EnsureSubjectIdentities();
	const FName PropertyName = Event.GetPropertyName();
	const FName MemberName = Event.MemberProperty ? Event.MemberProperty->GetFName() : NAME_None;
	const bool bIsTypeAssetEdit = PropertyName == GET_MEMBER_NAME_CHECKED(FComposableCameraTypeAssetReference, TypeAsset)
		|| (MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraInstanceData, Camera) && Camera.TypeAsset != ValidatedType);
	if (bIsTypeAssetEdit)
	{
		// Explicit asset swap to a different UComposableCameraTypeAsset: migrate matching
		// name+type overrides and seed new inputs instead of failing compatibility against
		// removed inputs from the previous asset.
		if (Camera.TypeAsset && Camera.TypeAsset != ValidatedType)
		{
			FComposableCameraTypeAssetReference Candidate;
			Candidate.TypeAsset = Camera.TypeAsset;
			Candidate.RebuildBagsFromTypeAsset();
			const auto CopyMatchingValues = [](const FInstancedPropertyBag& Old, FInstancedPropertyBag& Next)
			{
				if (const UPropertyBag* Layout = Old.GetPropertyBagStruct())
				{
					for (const FPropertyBagPropertyDesc& Desc : Layout->GetPropertyDescs())
					{
						const FPropertyBagPropertyDesc* NewDesc = Next.FindPropertyDescByName(Desc.Name);
						if (NewDesc && Desc.CachedProperty && NewDesc->CachedProperty
							&& NewDesc->ValueType == Desc.ValueType
							&& NewDesc->ValueTypeObject == Desc.ValueTypeObject
							&& NewDesc->ContainerTypes == Desc.ContainerTypes)
						{
							NewDesc->CachedProperty->CopyCompleteValue(
								NewDesc->CachedProperty->ContainerPtrToValuePtr<void>(Next.GetMutableValue().GetMemory()),
								Desc.CachedProperty->ContainerPtrToValuePtr<void>(Old.GetValue().GetMemory()));
						}
					}
				}
			};
			CopyMatchingValues(Camera.Parameters, Candidate.Parameters);
			CopyMatchingValues(Camera.Variables, Candidate.Variables);
			Camera.Parameters = MoveTemp(Candidate.Parameters);
			Camera.Variables = MoveTemp(Candidate.Variables);
		}
		RefreshTypeInterface();
	}
	RefreshSubjectSlots();
	if (UMovieSceneComposableCameraInstanceTrack* Track = GetTypedOuter<UMovieSceneComposableCameraInstanceTrack>()) Track->MarkAsChanged();
}
#endif

bool UComposableCameraInstanceData::IsTypeInterfaceCurrent() const
{
	return ValidatedType == Camera.TypeAsset
		&& ValidatedRevision == (Camera.TypeAsset ? Camera.TypeAsset->GetEvaluationRevision() : 0);
}

bool UComposableCameraInstanceData::RefreshTypeInterface()
{
	TypeInterfaceError.Reset();
	if (!Camera.TypeAsset)
	{
		ValidatedType = nullptr;
		ValidatedRevision = 0;
		TypeInterfaceError = TEXT("Camera Type is unavailable. Existing values and bindings were retained.");
		return false;
	}
	if (Camera.TypeAsset->HasAnyFlags(RF_NeedLoad))
	{
		if (FLinkerLoad* Linker = Camera.TypeAsset->GetLinker())
		{
			Linker->Preload(Camera.TypeAsset);
		}
	}
	if (Camera.TypeAsset->HasAnyFlags(RF_NeedLoad))
	{
		// Referenced TypeAsset is still RF_NeedLoad; do not latch ValidatedRevision or wipe serialized bags.
		ValidatedType = nullptr;
		ValidatedRevision = 0;
		return false;
	}
	if (IsInGameThread() || Camera.TypeAsset->IsPostLoadThreadSafe())
	{
		Camera.TypeAsset->ConditionalPostLoad();
	}
	ValidatedType = Camera.TypeAsset;
	ValidatedRevision = Camera.TypeAsset->GetEvaluationRevision();
#if WITH_EDITORONLY_DATA
	if (Camera.TypeAsset->BuildStatus == EComposableCameraBuildStatus::Failed)
	{
		TypeInterfaceError = TEXT("Camera Type has build errors. Fix and build its graph to resume this instance. Existing data was retained.");
		return false;
	}
#endif
	// Build a candidate layout before touching authored storage. A removal/rename/type
	// change must not silently discard overrides during PostLoad or an editor refresh.
	FComposableCameraTypeAssetReference Candidate;
	Candidate.TypeAsset = Camera.TypeAsset;
	Candidate.RebuildBagsFromTypeAsset();
	auto Compatible = [this](const FInstancedPropertyBag& Old, const FInstancedPropertyBag& Next, const TCHAR* Prefix)
	{
		if (const UPropertyBag* Layout = Old.GetPropertyBagStruct())
			for (const auto& Desc : Layout->GetPropertyDescs())
			{
				const auto* NewDesc = Next.FindPropertyDescByName(Desc.Name);
				if (!NewDesc || !Desc.CachedProperty || !NewDesc->CachedProperty
					|| NewDesc->ValueType != Desc.ValueType || NewDesc->ValueTypeObject != Desc.ValueTypeObject
					|| NewDesc->ContainerTypes != Desc.ContainerTypes)
				{
					TypeInterfaceError = FString::Printf(TEXT("Camera Type input %s.%s was removed, renamed or changed type. Restore the source interface or create a new draft. Existing values, keys and bindings were retained."), Prefix, *Desc.Name.ToString());
					return false;
				}
			}
		return true;
	};
	if (!Compatible(Camera.Parameters, Candidate.Parameters, TEXT("Parameters"))
		|| !Compatible(Camera.Variables, Candidate.Variables, TEXT("Variables"))) return false;

	// UE bag migration matches descriptor GUIDs. Newly assembled layouts can have
	// different GUIDs even for the same name/type. Copy only the fields validated
	// above, by their input names, before swapping either bag. This also preserves
	// saved overrides whose bag GUIDs came from a previous editor process.
	const auto CopyValues = [](const FInstancedPropertyBag& Old, FInstancedPropertyBag& Next)
	{
		if (const UPropertyBag* Layout = Old.GetPropertyBagStruct())
			for (const auto& Desc : Layout->GetPropertyDescs())
			{
				const auto* NewDesc = Next.FindPropertyDescByName(Desc.Name);
				if (!NewDesc || !NewDesc->CachedProperty || !Desc.CachedProperty
					|| !NewDesc->CachedProperty->SameType(Desc.CachedProperty))
				{
					continue;
				}
				NewDesc->CachedProperty->CopyCompleteValue(
					NewDesc->CachedProperty->ContainerPtrToValuePtr<void>(Next.GetMutableValue().GetMemory()),
					Desc.CachedProperty->ContainerPtrToValuePtr<void>(Old.GetValue().GetMemory()));
			}
	};
	CopyValues(Camera.Parameters, Candidate.Parameters);
	CopyValues(Camera.Variables, Candidate.Variables);
	TSet<FName> SeededRefreshParameters;
	for (const auto& Parameter : Camera.TypeAsset->ExposedParameters)
	{
		bool bAlreadySeeded = false;
		if (Parameter.ParameterName.IsNone()) continue;
		SeededRefreshParameters.Add(Parameter.ParameterName, &bAlreadySeeded);
		if (!bAlreadySeeded && !Camera.Parameters.FindPropertyDescByName(Parameter.ParameterName))
			UE::ComposableCameras::ExposedBag::SetBagValueFromString(
				Candidate.Parameters, Parameter.ParameterName, Parameter.PinType, Parameter.StructType, Parameter.EnumType, Camera.TypeAsset->GetExposedParameterDefaultValue(Parameter));
	}
	TSet<FName> SeededRefreshVariables;
	for (const auto& Variable : Camera.TypeAsset->ExposedVariables)
	{
		bool bAlreadySeeded = false;
		if (Variable.VariableName.IsNone()) continue;
		SeededRefreshVariables.Add(Variable.VariableName, &bAlreadySeeded);
		if (!bAlreadySeeded && !Camera.Variables.FindPropertyDescByName(Variable.VariableName))
			UE::ComposableCameras::ExposedBag::SetBagValueFromString(
				Candidate.Variables, Variable.VariableName, Variable.VariableType, Variable.StructType, Variable.EnumType, Variable.GetInitialValueAsString());
	}
	Camera.Parameters = MoveTemp(Candidate.Parameters);
	Camera.Variables = MoveTemp(Candidate.Variables);
	// Sequence Actor identity always comes from Subjects, including newly added inputs.
	TArray<FComposableCameraInstanceField> Fields;
	GatherFields(Fields);
	for (const auto& Field : Fields)
		if (const auto* Object = CastField<FObjectPropertyBase>(Field.Property); Object && Object->PropertyClass->IsChildOf(AActor::StaticClass()))
			Field.WriteObject(nullptr);
	RefreshSubjectSlots();
	return true;
}
