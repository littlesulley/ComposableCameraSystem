// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"

#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "UObject/LinkerLoad.h"
#include "UObject/UnrealType.h"
#if WITH_EDITOR
#include "UObject/ObjectSaveContext.h"
#endif

namespace
{
	void PreloadInstancedSubobjectsRecursive(
		const UStruct* StructType,
		const void* ContainerPtr,
		TSet<const UObject*>& Visited,
		const TFunctionRef<void(UObject*)>& PreloadFn);

	void PreloadInstancedPropertyValue(
		const FProperty* Property,
		const void* ValuePtr,
		TSet<const UObject*>& Visited,
		const TFunctionRef<void(UObject*)>& PreloadFn)
	{
		if (!Property || !ValuePtr)
		{
			return;
		}

		if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
		{
			if (Property->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				if (UObject* Subobject = ObjProp->GetObjectPropertyValue(ValuePtr))
				{
					if (!Visited.Contains(Subobject))
					{
						Visited.Add(Subobject);
						PreloadFn(Subobject);
						PreloadInstancedSubobjectsRecursive(Subobject->GetClass(), Subobject, Visited, PreloadFn);
					}
				}
			}
			return;
		}

		if (const FStructProperty* StructProp = CastField<FStructProperty>(Property))
		{
			if (Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference) && StructProp->Struct)
			{
				PreloadInstancedSubobjectsRecursive(StructProp->Struct, ValuePtr, Visited, PreloadFn);
			}
			return;
		}

		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Property))
		{
			if (Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference) && ArrayProp->Inner)
			{
				FScriptArrayHelper Helper(ArrayProp, ValuePtr);
				for (int32 Index = 0; Index < Helper.Num(); ++Index)
				{
					PreloadInstancedPropertyValue(ArrayProp->Inner, Helper.GetRawPtr(Index), Visited, PreloadFn);
				}
			}
			return;
		}

		if (const FSetProperty* SetProp = CastField<FSetProperty>(Property))
		{
			if (Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference) && SetProp->ElementProp)
			{
				FScriptSetHelper Helper(SetProp, ValuePtr);
				for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				{
					if (Helper.IsValidIndex(Index))
					{
						PreloadInstancedPropertyValue(SetProp->ElementProp, Helper.GetElementPtr(Index), Visited, PreloadFn);
					}
				}
			}
			return;
		}

		if (const FMapProperty* MapProp = CastField<FMapProperty>(Property))
		{
			if (Property->HasAnyPropertyFlags(CPF_ContainsInstancedReference))
			{
				FScriptMapHelper Helper(MapProp, ValuePtr);
				for (int32 Index = 0; Index < Helper.GetMaxIndex(); ++Index)
				{
					if (!Helper.IsValidIndex(Index))
					{
						continue;
					}
					if (MapProp->KeyProp)
					{
						PreloadInstancedPropertyValue(MapProp->KeyProp, Helper.GetKeyPtr(Index), Visited, PreloadFn);
					}
					if (MapProp->ValueProp)
					{
						PreloadInstancedPropertyValue(MapProp->ValueProp, Helper.GetValuePtr(Index), Visited, PreloadFn);
					}
				}
			}
			return;
		}
	}

	void PreloadInstancedSubobjectsRecursive(
		const UStruct* StructType,
		const void* ContainerPtr,
		TSet<const UObject*>& Visited,
		const TFunctionRef<void(UObject*)>& PreloadFn)
	{
		if (!StructType || !ContainerPtr)
		{
			return;
		}

		for (TFieldIterator<FProperty> PropIt(StructType); PropIt; ++PropIt)
		{
			const FProperty* Property = *PropIt;
			if (!Property
				|| !Property->HasAnyPropertyFlags(CPF_Edit)
				|| !Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
			{
				continue;
			}
			for (int32 ArrayIdx = 0; ArrayIdx < Property->ArrayDim; ++ArrayIdx)
			{
				const void* ValuePtr = Property->ContainerPtrToValuePtr<void>(ContainerPtr, ArrayIdx);
				PreloadInstancedPropertyValue(Property, ValuePtr, Visited, PreloadFn);
			}
		}
	}
}
const FName FComposableCameraInternalVariable::InitialValuePropertyName(TEXT("InitialValue"));

bool FComposableCameraInternalVariable::HasTypedInitialValue() const
{
	const FPropertyBagPropertyDesc* Desc = InitialValueBag.FindPropertyDescByName(InitialValuePropertyName);
	return Desc && UE::ComposableCameras::ExposedBag::MatchesPinType(*Desc, VariableType, StructType, EnumType);
}

bool FComposableCameraInternalVariable::MigrateLegacyInitialValueString()
{
	if (HasTypedInitialValue() || InitialValueString.IsEmpty())
	{
		return false;
	}

	if (UE::ComposableCameras::ExposedBag::SetBagValueFromString(
		InitialValueBag, InitialValuePropertyName, VariableType, StructType, EnumType, InitialValueString))
	{
		InitialValueString.Reset();
		return true;
	}
	return false;
}

FString FComposableCameraInternalVariable::GetInitialValueAsString() const
{
	FString Out;
	if (UE::ComposableCameras::ExposedBag::CopyBagValueToString(
		InitialValueBag, InitialValuePropertyName, VariableType, StructType, EnumType, Out))
	{
		return Out;
	}
	return InitialValueString;
}

bool FComposableCameraInternalVariable::CopyInitialValueIntoBlock(
	FComposableCameraParameterBlock& OutBlock,
	FString* OutError) const
{
	if (HasTypedInitialValue())
	{
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
			InitialValueBag,
			InitialValuePropertyName,
			VariableType,
			StructType,
			EnumType,
			OutBlock,
			VariableName);
		return true;
	}

	if (InitialValueString.IsEmpty())
	{
		return false;
	}

	return FComposableCameraParameterBlock::ApplyStringValue(
		OutBlock,
		VariableName,
		VariableType,
		StructType,
		EnumType,
		InitialValueString,
		OutError);
}


FString UComposableCameraTypeAsset::GetExposedParameterDefaultValue(
	const FComposableCameraExposedParameter& Param) const
{
	const UComposableCameraCameraNodeBase* Node = nullptr;
	const TArray<FComposableCameraPinOverride>* OverridesPtr = nullptr;

	if (NodeTemplates.IsValidIndex(Param.TargetNodeIndex))
	{
		Node = NodeTemplates[Param.TargetNodeIndex];
		if (NodePinOverrides.IsValidIndex(Param.TargetNodeIndex))
		{
			OverridesPtr = &NodePinOverrides[Param.TargetNodeIndex].Overrides;
		}
	}
	else
	{
		const int32 ComputeIdx = Param.TargetNodeIndex - NodeTemplates.Num();
		if (ComputeNodeTemplates.IsValidIndex(ComputeIdx))
		{
			Node = ComputeNodeTemplates[ComputeIdx];
			if (ComputeNodePinOverrides.IsValidIndex(ComputeIdx))
			{
				OverridesPtr = &ComputeNodePinOverrides[ComputeIdx].Overrides;
			}
		}
	}

	if (!Node)
	{
		return FString();
	}

	// Priority 1: per-instance pin override authored in the graph.
	if (OverridesPtr)
	{
		for (const FComposableCameraPinOverride& Override : *OverridesPtr)
		{
			if (Override.PinName == Param.TargetPinName && Override.bHasDefaultOverride)
			{
				return Override.DefaultValueOverride;
			}
		}
	}

	TArray<FComposableCameraNodePinDeclaration> Pins;
	Node->GatherAllPinDeclarations(Pins);
	const FComposableCameraNodePinDeclaration* MatchedDecl = nullptr;
	for (const FComposableCameraNodePinDeclaration& Decl : Pins)
	{
		if (Decl.PinName == Param.TargetPinName && Decl.Direction == EComposableCameraPinDirection::Input)
		{
			MatchedDecl = &Decl;
			break;
		}
	}

	// Priority 2: live reflected property on NodeTemplate if modified from CDO
	// or if the pin declaration lacks a default string.
	if (Param.PinType != EComposableCameraPinType::Actor
		&& Param.PinType != EComposableCameraPinType::Delegate)
	{
		const auto BindingTable = Node->GetOrBuildPinBindings();
		for (const FComposableCameraNodePinBinding& Binding : BindingTable->InputBindings)
		{
			if (Binding.PinName == Param.TargetPinName
				&& Binding.BackingProperty != nullptr
				&& Binding.PinType == Param.PinType)
			{
				const UObject* CDO = Node->GetClass()->GetDefaultObject();
				const bool bDiffersFromCDO = !CDO || !Binding.BackingProperty->Identical_InContainer(Node, CDO);
				const bool bDeclEmpty = !MatchedDecl || MatchedDecl->DefaultValueString.IsEmpty();
				if (bDiffersFromCDO || bDeclEmpty)
				{
					if (Param.PinType == EComposableCameraPinType::Object)
					{
						if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Binding.BackingProperty))
						{
							const UObject* ObjVal = ObjProp->GetObjectPropertyValue_InContainer(Node);
							return ObjVal ? ObjVal->GetPathName() : FString();
						}
					}
					else if (Param.PinType == EComposableCameraPinType::Enum && Param.EnumType)
					{
						int64 RawEnumVal = 0;
						if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Binding.BackingProperty))
						{
							if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
							{
								RawEnumVal = Underlying->GetSignedIntPropertyValue(
									EnumProp->ContainerPtrToValuePtr<void>(Node));
							}
						}
						else if (const FByteProperty* ByteProp = CastField<FByteProperty>(Binding.BackingProperty))
						{
							RawEnumVal = ByteProp->GetPropertyValue_InContainer(Node);
						}
						return Param.EnumType->GetNameStringByValue(RawEnumVal);
					}
					else
					{
						FString Exported;
						Binding.BackingProperty->ExportText_InContainer(
							0,
							Exported,
							Node,
							Node,
							const_cast<UComposableCameraCameraNodeBase*>(Node),
							PPF_None);
						if (!Exported.IsEmpty())
						{
							return Exported;
						}
					}
				}
				break;
			}
		}
	}

	return MatchedDecl ? MatchedDecl->DefaultValueString : FString();
}

#if WITH_EDITOR
void UComposableCameraTypeAsset::PreSave(FObjectPreSaveContext SaveContext)
{
	EnsureTemplateGuids();
	RebuildCompiledVariableReads();
	Super::PreSave(SaveContext);
}

void UComposableCameraTypeAsset::EnsureInternalVariableGuids()
{
	bool bDirtied = false;
	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (!Var.VariableGuid.IsValid())
		{
			Var.VariableGuid = FGuid::NewGuid();
			bDirtied = true;
		}
	}
	if (bDirtied)
	{
		// Legacy migration. Don't dirty the package on load; the save will
		// pick up the new GUIDs the next time the user edits the asset.
	}
}

void UComposableCameraTypeAsset::EnsureTemplateGuids()
{
#if WITH_EDITORONLY_DATA
	auto EnsureArray = [](TArray<FGuid>& Guids, int32 TargetCount)
	{
		Guids.SetNum(TargetCount);
		TSet<FGuid> Seen;
		Seen.Reserve(TargetCount);
		for (FGuid& Id : Guids)
		{
			if (!Id.IsValid() || Seen.Contains(Id))
			{
				Id = FGuid::NewGuid();
			}
			Seen.Add(Id);
		}
	};
	EnsureArray(NodeTemplateGuids, NodeTemplates.Num());
	EnsureArray(ComputeNodeTemplateGuids, ComputeNodeTemplates.Num());
#endif
}

void UComposableCameraTypeAsset::EnsureExposedVariableGuids()
{
	// Mirror of EnsureInternalVariableGuids(). ExposedVariables share the
	// same struct type and the same GUID-based identity rules (editor graph
	// nodes resolve them by VariableGuid primary, VariableName fallback), so
	// they need the exact same migration pass.
	bool bDirtied = false;
	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (!Var.VariableGuid.IsValid())
		{
			Var.VariableGuid = FGuid::NewGuid();
			bDirtied = true;
		}
	}
	if (bDirtied)
	{
		// Same rationale as the internal variant. PostLoad migration should
		// not mark the package dirty; the next user edit will persist the new
		// GUIDs naturally.
	}
}

FName UComposableCameraTypeAsset::MakeUniqueExposedName(FName BaseName, FName NameAlreadyOwned) const
{
	// Empty / None names cannot be made unique. Bail out and let the caller
	// decide what to do (typically they shouldn't be calling us with NAME_None
	// in the first place, but defending against it keeps the helper safe).
	if (BaseName.IsNone())
	{
		return BaseName;
	}

	// Build the set of currently-used names across all three collections.
	// The cross-set uniqueness invariant is enforced at Build() time, but
	// PostLoad migration may be running on legacy assets where it has not
	// yet been satisfied. That's exactly why this helper exists.
	TSet<FName> UsedNames;
	UsedNames.Reserve(ExposedParameters.Num() + ExposedVariables.Num() + InternalVariables.Num());

	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (!Param.ParameterName.IsNone() && Param.ParameterName != NameAlreadyOwned)
		{
			UsedNames.Add(Param.ParameterName);
		}
	}
	for (const FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (!Var.VariableName.IsNone() && Var.VariableName != NameAlreadyOwned)
		{
			UsedNames.Add(Var.VariableName);
		}
	}
	for (const FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (!Var.VariableName.IsNone() && Var.VariableName != NameAlreadyOwned)
		{
			UsedNames.Add(Var.VariableName);
		}
	}

	// Fast path: BaseName is already free.
	if (!UsedNames.Contains(BaseName))
	{
		return BaseName;
	}

	// Suffix path: try BaseName_2, BaseName_3, ... until we find a free slot.
	// Start at 2 because the unsuffixed BaseName is conceptually "_1" and is
	// what the user typed; matching the convention humans use when naming
	// duplicates by hand.
	const FString BaseString = BaseName.ToString();
	for (int32 Suffix = 2; Suffix < TNumericLimits<int32>::Max(); ++Suffix)
	{
		const FName Candidate(*FString::Printf(TEXT("%s_%d"), *BaseString, Suffix));
		if (!UsedNames.Contains(Candidate))
		{
			return Candidate;
		}
	}

	// Pathological. Couldn't find a free name in 2 billion tries. Return the
	// base and let downstream validation flag it. This branch is unreachable
	// in any sane authoring scenario.
	return BaseName;
}

bool UComposableCameraTypeAsset::DeduplicateExposedNames()
{
	// We walk all three collections in a fixed order and track every name
	// we've already seen. The first occurrence of any name is preserved
	// untouched; subsequent occurrences get suffixed.
	//
	// Order matters: ExposedParameters->ExposedVariables ->InternalVariables.
	// ExposedParameters come first because they're directly user-facing on K2
	// nodes. Preserving their authored names preserves any existing K2 node
	// override-pin selections (UK2Node_ActivateComposableCamera::UserOverrideNames
	// keys on these names).
	TSet<FName> SeenNames;
	SeenNames.Reserve(ExposedParameters.Num() + ExposedVariables.Num() + InternalVariables.Num());
	bool bAnyRenamed = false;
	TMap<FGuid, FName> RenamedVariableGuids;

	auto Suffix = [&SeenNames](FName BaseName) -> FName
	{
		// Local mirror of the MakeUniqueExposedName suffix loop, but keyed on
		// SeenNames (the names we've already committed to during this pass)
		// rather than the live asset state. This avoids the case where two
		// duplicates of the same name would both look free against the asset
		// (because we haven't renamed either yet) and end up colliding with
		// each other after the rename.
		const FString BaseString = BaseName.ToString();
		for (int32 SuffixIndex = 2; SuffixIndex < TNumericLimits<int32>::Max(); ++SuffixIndex)
		{
			const FName Candidate(*FString::Printf(TEXT("%s_%d"), *BaseString, SuffixIndex));
			if (!SeenNames.Contains(Candidate))
			{
				return Candidate;
			}
		}
		return BaseName;
	};

	for (FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Param.ParameterName))
		{
			const FName OldName = Param.ParameterName;
			const FName NewName = Suffix(OldName);
			Param.ParameterName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate exposed parameter name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Param.ParameterName);
		}
	}

	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Var.VariableName))
		{
			const FName OldName = Var.VariableName;
			const FName NewName = Suffix(OldName);
			Var.VariableName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			if (Var.VariableGuid.IsValid())
			{
				RenamedVariableGuids.Add(Var.VariableGuid, NewName);
			}
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate exposed variable name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Var.VariableName);
		}
	}

	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Var.VariableName))
		{
			const FName OldName = Var.VariableName;
			const FName NewName = Suffix(OldName);
			Var.VariableName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			RenamedVariableGuids.Add(Var.VariableGuid, NewName);
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate internal variable name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Var.VariableName);
		}
	}

	// Propagate variable renames to SetVariable exec entries (and editor Get/Set records)
	// by GUID so writes keep targeting the renamed declaration instead of the first-wins name.
	if (!RenamedVariableGuids.IsEmpty())
	{
		for (TArray<FComposableCameraExecEntry>* Chain : { &FullExecChain, &ComputeFullExecChain })
		{
			for (FComposableCameraExecEntry& Entry : *Chain)
			{
				if (Entry.EntryType == EComposableCameraExecEntryType::SetVariable && Entry.VariableGuid.IsValid())
				{
					if (const FName* NewName = RenamedVariableGuids.Find(Entry.VariableGuid))
					{
						Entry.VariableName = *NewName;
					}
				}
			}
		}
#if WITH_EDITORONLY_DATA
		for (FComposableCameraVariableNodeRecord& Record : VariableNodes)
		{
			if (Record.VariableGuid.IsValid())
			{
				if (const FName* NewName = RenamedVariableGuids.Find(Record.VariableGuid))
				{
					Record.VariableName = *NewName;
				}
			}
		}
#endif
	}

	return bAnyRenamed;
}

void UComposableCameraTypeAsset::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	++EvaluationRevision;
	CachedCompiledLayout.Reset();
	const FName PropertyName = PropertyChangedEvent.PropertyChain.GetActiveMemberNode()
		? PropertyChangedEvent.PropertyChain.GetActiveMemberNode()->GetValue()->GetFName()
		: NAME_None;

	if (PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, InternalVariables))
	{
		EnsureInternalVariableGuids();
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, ExposedVariables))
	{
		EnsureExposedVariableGuids();
	}

	RebuildCompiledVariableReads();
	Super::PostEditChangeChainProperty(PropertyChangedEvent);
}

bool UComposableCameraTypeAsset::DoesAssetReferenceStruct(
	const UScriptStruct* TargetStruct,
	bool bIncludeNestedAssets) const
{
	if (!TargetStruct)
	{
		return false;
	}
	TSet<const UComposableCameraTypeAsset*> VisitedAssets;
	return DoesAssetReferenceStructInternal(TargetStruct, VisitedAssets, bIncludeNestedAssets);
}

bool UComposableCameraTypeAsset::DoesAssetReferenceStructInternal(
	const UScriptStruct* TargetStruct,
	TSet<const UComposableCameraTypeAsset*>& VisitedAssets,
	bool bIncludeNestedAssets) const
{
	if (!TargetStruct || VisitedAssets.Contains(this))
	{
		return false;
	}
	VisitedAssets.Add(this);

	// 1. Check cached compiled layout (slot shapes, struct slots, reset seeds, variable seed slots).
	if (CachedCompiledLayout.IsValid())
	{
		if (CachedCompiledLayout->BaseLayoutDataBlock.DoesReferenceStruct(TargetStruct))
		{
			return true;
		}
		for (const FInstancedStruct& SeedSlot : CachedCompiledLayout->SeedStructSlotsWithVariables)
		{
			if (FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(SeedSlot, TargetStruct))
			{
				return true;
			}
		}
	}

	TSet<const UScriptStruct*> VisitedStructs;
	auto CheckStruct = [&](const UScriptStruct* Candidate) -> bool
	{
		if (!Candidate)
		{
			return false;
		}
		VisitedStructs.Reset();
		return FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(Candidate, TargetStruct, VisitedStructs);
	};

	// 2. Check ExposedParameters.
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (CheckStruct(Param.StructType.Get()))
		{
			return true;
		}
	}

	// 3. Check InternalVariables and ExposedVariables (including InitialValueBag).
	auto CheckVariables = [&](const TArray<FComposableCameraInternalVariable>& Vars) -> bool
	{
		for (const FComposableCameraInternalVariable& Var : Vars)
		{
			if (CheckStruct(Var.StructType.Get()))
			{
				return true;
			}
			if (const UPropertyBag* BagStruct = Var.InitialValueBag.GetPropertyBagStruct())
			{
				if (CheckStruct(BagStruct))
				{
					return true;
				}
				const FConstStructView BagView = Var.InitialValueBag.GetValue();
				if (BagView.IsValid()
					&& FComposableCameraRuntimeDataBlock::DoesStructMemoryReferenceStruct(
						BagStruct, BagView.GetMemory(), TargetStruct))
				{
					return true;
				}
			}
		}
		return false;
	};
	if (CheckVariables(InternalVariables) || CheckVariables(ExposedVariables))
	{
		return true;
	}

	// 4. Check NodeTemplates and ComputeNodeTemplates (including class fields, native pin decls,
	//    instanced subobjects, and optional recursive SubGraph / MixingCamera child assets).
	TSet<const UObject*> VisitedObjects;
	auto CheckObjectTree = [&](const UObject* RootObj, auto& CheckObjectRef) -> bool
	{
		if (!RootObj || VisitedObjects.Contains(RootObj))
		{
			return false;
		}
		VisitedObjects.Add(RootObj);

		const UClass* ObjClass = RootObj->GetClass();
		if (FComposableCameraRuntimeDataBlock::DoesStructMemoryReferenceStruct(ObjClass, RootObj, TargetStruct))
		{
			return true;
		}

		for (TFieldIterator<FProperty> PropIt(ObjClass); PropIt; ++PropIt)
		{
			const FProperty* Prop = *PropIt;
			if (!Prop || !Prop->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				continue;
			}
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
			{
				for (int32 ArrayIdx = 0; ArrayIdx < Prop->ArrayDim; ++ArrayIdx)
				{
					const UObject* SubObj = ObjProp->GetObjectPropertyValue(
						ObjProp->ContainerPtrToValuePtr<void>(RootObj, ArrayIdx));
					if (SubObj && CheckObjectRef(SubObj, CheckObjectRef))
					{
						return true;
					}
				}
			}
		}
		return false;
	};

	auto CheckNodeTemplate = [&](const UComposableCameraCameraNodeBase* Node) -> bool
	{
		if (!Node)
		{
			return false;
		}
		if (CheckObjectTree(Node, CheckObjectTree))
		{
			return true;
		}
		if (Node->GetClass()->HasAnyClassFlags(CLASS_Native) && !Node->IsA<UComposableCameraSubGraphNode>())
		{
			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);
			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (CheckStruct(Pin.StructType.Get()))
				{
					return true;
				}
			}
		}
		if (bIncludeNestedAssets)
		{
			if (const UComposableCameraSubGraphNode* SubNode = Cast<UComposableCameraSubGraphNode>(Node))
			{
				for (int32 Branch = 0; Branch < SubNode->GetBranchCount(); ++Branch)
				{
					const UComposableCameraTypeAsset* Child = SubNode->GetBranchAsset(Branch);
					if (Child && Child->DoesAssetReferenceStructInternal(TargetStruct, VisitedAssets, true))
					{
						return true;
					}
				}
			}
			else if (const UComposableCameraMixingCameraNode* MixNode = Cast<UComposableCameraMixingCameraNode>(Node))
			{
				for (const FComposableCameraMixingCameraNodeCameraDefinition& Def : MixNode->Cameras)
				{
					if (Def.CameraTypeAsset
						&& Def.CameraTypeAsset->DoesAssetReferenceStructInternal(TargetStruct, VisitedAssets, true))
					{
						return true;
					}
					if (*Def.CameraClass)
					{
						if (const AComposableCameraCameraBase* CamCDO = Def.CameraClass->GetDefaultObject<AComposableCameraCameraBase>())
						{
							for (const UComposableCameraCameraNodeBase* CamNode : CamCDO->CameraNodes)
							{
								if (CamNode && CheckObjectTree(CamNode, CheckObjectTree))
								{
									return true;
								}
							}
							for (const UComposableCameraComputeNodeBase* CompNode : CamCDO->ComputeNodes)
							{
								if (CompNode && CheckObjectTree(CompNode, CheckObjectTree))
								{
									return true;
								}
							}
						}
					}
				}
			}
		}
		return false;
	};

	for (const UComposableCameraCameraNodeBase* Node : NodeTemplates)
	{
		if (CheckNodeTemplate(Node))
		{
			return true;
		}
	}
	for (const UComposableCameraComputeNodeBase* ComputeNode : ComputeNodeTemplates)
	{
		if (CheckNodeTemplate(ComputeNode))
		{
			return true;
		}
	}

	return false;
}

void UComposableCameraTypeAsset::InvalidateCompiledLayoutForStructChange(const UScriptStruct* ChangedStruct)
{
	if (ChangedStruct != nullptr && !DoesAssetReferenceStruct(ChangedStruct, /*bIncludeNestedAssets=*/true))
	{
		return;
	}
	CachedCompiledLayout.Reset();
	++EvaluationRevision;
}

void UComposableCameraTypeAsset::PostEditUndo()
{
	Super::PostEditUndo();
	++EvaluationRevision;
	CachedCompiledLayout.Reset();
	RebuildCompiledVariableReads();
}
#endif

void UComposableCameraTypeAsset::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraTypeAsset* This = CastChecked<UComposableCameraTypeAsset>(InThis);
	if (This->CachedCompiledLayout.IsValid())
	{
		This->CachedCompiledLayout->AddReferencedObjects(Collector);
	}
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraTypeAsset::PostLoad()
{
	Super::PostLoad();

	const auto PreloadAndPostLoadDependency = [](UObject* Dependency)
	{
		if (!Dependency)
		{
			return;
		}
		if (Dependency->HasAnyFlags(RF_NeedLoad))
		{
			if (FLinkerLoad* Linker = Dependency->GetLinker())
			{
				Linker->Preload(Dependency);
			}
		}
		if (!Dependency->HasAnyFlags(RF_NeedLoad)
			&& (IsInGameThread() || Dependency->IsPostLoadThreadSafe()))
		{
			Dependency->ConditionalPostLoad();
		}
	};

	if (CameraTag.IsValid())
	{
		if (CameraTags.IsEmpty())
		{
			CameraTags.AddTag(CameraTag);
		}
		CameraTag = FGameplayTag::EmptyTag;
	}

	const bool bLoadedInstance = !HasAnyFlags(RF_ClassDefaultObject | RF_NeedLoad);
	if (bLoadedInstance)
	{
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			PreloadAndPostLoadDependency(Var.StructType);
			PreloadAndPostLoadDependency(Var.EnumType);
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			PreloadAndPostLoadDependency(Var.StructType);
			PreloadAndPostLoadDependency(Var.EnumType);
		}
	}

	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		Var.MigrateLegacyInitialValueString();
	}
	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		Var.MigrateLegacyInitialValueString();
	}

#if WITH_EDITOR
	EnsureInternalVariableGuids();
	EnsureExposedVariableGuids();
	EnsureTemplateGuids();
	DeduplicateExposedNames();
	RebuildCompiledVariableReads();
#endif

	if (bLoadedInstance)
	{
		thread_local TSet<const UComposableCameraTypeAsset*> ActivePostLoadAssets;
		const bool bInsertedSelf = !ActivePostLoadAssets.Contains(this);
		if (bInsertedSelf)
		{
			ActivePostLoadAssets.Add(this);
		}
		ON_SCOPE_EXIT
		{
			if (bInsertedSelf)
			{
				ActivePostLoadAssets.Remove(this);
			}
		};

		TSet<const UObject*> VisitedInstancedObjects;
		VisitedInstancedObjects.Add(this);
		for (UComposableCameraCameraNodeBase* Node : NodeTemplates)
		{
			PreloadAndPostLoadDependency(Node);
			if (Node && !VisitedInstancedObjects.Contains(Node))
			{
				VisitedInstancedObjects.Add(Node);
				PreloadInstancedSubobjectsRecursive(
					Node->GetClass(), Node, VisitedInstancedObjects, PreloadAndPostLoadDependency);
			}
			if (UComposableCameraSubGraphNode* SubGraphNode = Cast<UComposableCameraSubGraphNode>(Node))
			{
				for (int32 Branch = 0; Branch < SubGraphNode->GetBranchCount(); ++Branch)
				{
					UComposableCameraTypeAsset* Child = SubGraphNode->GetBranchAsset(Branch);
					if (Child && Child != this && !ActivePostLoadAssets.Contains(Child))
					{
						PreloadAndPostLoadDependency(Child);
					}
				}
			}
		}
		for (UComposableCameraComputeNodeBase* Node : ComputeNodeTemplates)
		{
			PreloadAndPostLoadDependency(Node);
			if (Node && !VisitedInstancedObjects.Contains(Node))
			{
				VisitedInstancedObjects.Add(Node);
				PreloadInstancedSubobjectsRecursive(
					Node->GetClass(), Node, VisitedInstancedObjects, PreloadAndPostLoadDependency);
			}
		}
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			PreloadAndPostLoadDependency(Param.StructType);
			PreloadAndPostLoadDependency(Param.EnumType);
			PreloadAndPostLoadDependency(Param.SignatureFunction);
		}
		CachedCompiledLayout.Reset();
		(void)GetCompiledLayout();
		++EvaluationRevision;
	}
}

FPrimaryAssetId UComposableCameraTypeAsset::GetPrimaryAssetId() const
{
	return FPrimaryAssetId("ComposableCameraType", GetFName());
}
