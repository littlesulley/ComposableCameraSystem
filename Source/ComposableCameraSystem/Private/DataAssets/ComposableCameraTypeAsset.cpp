// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#if WITH_EDITOR
#include "UObject/ObjectSaveContext.h"
#endif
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
	// Validate target node index.
	if (!NodeTemplates.IsValidIndex(Param.TargetNodeIndex))
	{
		return FString();
	}

	const UComposableCameraCameraNodeBase* Node = NodeTemplates[Param.TargetNodeIndex];
	if (!Node)
	{
		return FString();
	}

	// Check per-instance override first.
	if (NodePinOverrides.IsValidIndex(Param.TargetNodeIndex))
	{
		for (const FComposableCameraPinOverride& Override : NodePinOverrides[Param.TargetNodeIndex].Overrides)
		{
			if (Override.PinName == Param.TargetPinName && Override.bHasDefaultOverride)
			{
				return Override.DefaultValueOverride;
			}
		}
	}

	// Fall back to the class-level pin declaration default.
	TArray<FComposableCameraNodePinDeclaration> Pins;
	Node->GatherAllPinDeclarations(Pins);
	for (const FComposableCameraNodePinDeclaration& Decl : Pins)
	{
		if (Decl.PinName == Param.TargetPinName)
		{
			return Decl.DefaultValueString;
		}
	}

	return FString();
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
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate internal variable name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Var.VariableName);
		}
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

	if (CameraTag.IsValid())
	{
		if (CameraTags.IsEmpty())
		{
			CameraTags.AddTag(CameraTag);
		}
		CameraTag = FGameplayTag::EmptyTag;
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

	if (!HasAnyFlags(RF_ClassDefaultObject | RF_NeedLoad))
	{
		for (UComposableCameraCameraNodeBase* Node : NodeTemplates)
		{
			if (Node)
			{
				Node->ConditionalPostLoad();
			}
		}
		for (UComposableCameraComputeNodeBase* Node : ComputeNodeTemplates)
		{
			if (Node)
			{
				Node->ConditionalPostLoad();
			}
		}
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			if (Param.StructType) { Param.StructType->ConditionalPostLoad(); }
			if (Param.EnumType) { Param.EnumType->ConditionalPostLoad(); }
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			if (Var.StructType) { Var.StructType->ConditionalPostLoad(); }
			if (Var.EnumType) { Var.EnumType->ConditionalPostLoad(); }
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			if (Var.StructType) { Var.StructType->ConditionalPostLoad(); }
			if (Var.EnumType) { Var.EnumType->ConditionalPostLoad(); }
		}
		CachedCompiledLayout.Reset();
		(void)GetCompiledLayout();
	}
}

FPrimaryAssetId UComposableCameraTypeAsset::GetPrimaryAssetId() const
{
	return FPrimaryAssetId("ComposableCameraType", GetFName());
}
