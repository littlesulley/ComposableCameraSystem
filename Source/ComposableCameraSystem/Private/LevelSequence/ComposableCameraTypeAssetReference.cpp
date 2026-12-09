// Copyright 2026 Sulley. All Rights Reserved.

#include "LevelSequence/ComposableCameraTypeAssetReference.h"

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "UObject/LinkerLoad.h"

namespace
{
	bool AreParameterBlockEntriesEqual(
		const FComposableCameraParameterBlock& A,
		const FComposableCameraParameterBlock& B,
		FName Name)
	{
		const FComposableCameraParameterValue* ValA = A.Values.Find(Name);
		const FComposableCameraParameterValue* ValB = B.Values.Find(Name);
		if ((ValA != nullptr) != (ValB != nullptr))
		{
			return false;
		}
		if (ValA && ValB)
		{
			if (ValA->PinType != ValB->PinType
				|| ValA->StructType != ValB->StructType
				|| ValA->bHasObjectReference != ValB->bHasObjectReference)
			{
				return false;
			}
			if (ValA->bHasObjectReference)
			{
				return ValA->ObjectReference == ValB->ObjectReference;
			}
			return ValA->Data.Num() == ValB->Data.Num()
				&& FMemory::Memcmp(ValA->Data.GetData(), ValB->Data.GetData(), ValA->Data.Num()) == 0;
		}

		const FInstancedStruct* StructA = A.StructValues.Find(Name);
		const FInstancedStruct* StructB = B.StructValues.Find(Name);
		if ((StructA != nullptr) != (StructB != nullptr))
		{
			return false;
		}
		if (StructA && StructB)
		{
			if (!StructA->IsValid() || !StructB->IsValid()
				|| StructA->GetScriptStruct() != StructB->GetScriptStruct())
			{
				return StructA->IsValid() == StructB->IsValid();
			}
			return StructA->GetScriptStruct()->CompareScriptStruct(
				StructA->GetMemory(), StructB->GetMemory(), PPF_None);
		}
		return A.HasValue(Name) == B.HasValue(Name);
	}
}

void FComposableCameraTypeAssetReference::RebuildBagsFromTypeAsset()
{
	if (!TypeAsset)
	{
		Parameters.Reset();
		Variables.Reset();
		return;
	}

	if (TypeAsset->HasAnyFlags(RF_NeedLoad))
	{
		if (FLinkerLoad* Linker = TypeAsset->GetLinker())
		{
			Linker->Preload(TypeAsset);
		}
		if (TypeAsset->HasAnyFlags(RF_NeedLoad))
		{
			// Referenced TypeAsset is still an unserialized stub; preserve existing serialized bag overrides.
			return;
		}
	}

	// Parameters bag: one descriptor per entry in TypeAsset->ExposedParameters.
	TArray<FPropertyBagPropertyDesc> ParameterDescs;
	ParameterDescs.Reserve(TypeAsset->ExposedParameters.Num());
	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		UE::ComposableCameras::ExposedBag::AddDescIfSupported(Param.ParameterName, Param.PinType, Param.StructType, Param.EnumType, ParameterDescs, &Parameters);
	}

	// Variables bag: one descriptor per entry in TypeAsset->ExposedVariables.
	// InternalVariables are node-private (not caller-overridable). They do not
	// appear in the bag and are driven purely by the TypeAsset's InitialValueString.
	TArray<FPropertyBagPropertyDesc> VariableDescs;
	VariableDescs.Reserve(TypeAsset->ExposedVariables.Num());
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		UE::ComposableCameras::ExposedBag::AddDescIfSupported(Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, VariableDescs, &Variables);
	}

	// Snapshot inputs whose name + pin type already match before migration so we
	// preserve their authored overrides while seeding newly exposed or type-changed
	// entries from the TypeAsset's defaults instead of leaving them zero-initialized.
	TSet<FName> SurvivingParameters;
	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		if (const FPropertyBagPropertyDesc* OldDesc = Parameters.FindPropertyDescByName(Param.ParameterName))
		{
			if (UE::ComposableCameras::ExposedBag::MatchesPinType(*OldDesc, Param.PinType, Param.StructType, Param.EnumType))
			{
				SurvivingParameters.Add(Param.ParameterName);
			}
		}
	}

	TSet<FName> SurvivingVariables;
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (const FPropertyBagPropertyDesc* OldDesc = Variables.FindPropertyDescByName(Var.VariableName))
		{
			if (UE::ComposableCameras::ExposedBag::MatchesPinType(*OldDesc, Var.VariableType, Var.StructType, Var.EnumType))
			{
				SurvivingVariables.Add(Var.VariableName);
			}
		}
	}

	if (const UPropertyBag* NewParamStruct = UPropertyBag::GetOrCreateFromDescs(ParameterDescs))
	{
		Parameters.MigrateToNewBagStruct(NewParamStruct);
	}
	else
	{
		Parameters.Reset();
	}

	if (const UPropertyBag* NewVarStruct = UPropertyBag::GetOrCreateFromDescs(VariableDescs))
	{
		Variables.MigrateToNewBagStruct(NewVarStruct);
	}
	else
	{
		Variables.Reset();
	}

	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (!Param.ParameterName.IsNone() && !SurvivingParameters.Contains(Param.ParameterName))
		{
			UE::ComposableCameras::ExposedBag::SetBagValueFromString(
				Parameters,
				Param.ParameterName,
				Param.PinType,
				Param.StructType,
				Param.EnumType,
				TypeAsset->GetExposedParameterDefaultValue(Param));
		}
	}

	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (!Var.VariableName.IsNone() && !SurvivingVariables.Contains(Var.VariableName))
		{
			UE::ComposableCameras::ExposedBag::SetBagValueFromString(
				Variables,
				Var.VariableName,
				Var.VariableType,
				Var.StructType,
				Var.EnumType,
				Var.GetInitialValueAsString());
		}
	}
}

void FComposableCameraTypeAssetReference::BuildParameterBlock(
	FComposableCameraParameterBlock& OutBlock,
	FComposableCameraParameterBlock* InOutLastVariablesSnapshot) const
{
	if (!TypeAsset)
	{
		return;
	}

	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Parameters, Param.ParameterName, Param.PinType, Param.StructType, Param.EnumType, OutBlock);
	}

	if (!InOutLastVariablesSnapshot)
	{
		for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
		{
			if (Var.VariableName.IsNone())
			{
				continue;
			}
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, OutBlock);
		}
		return;
	}

	FComposableCameraParameterBlock CurrentVarEntry;
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}

		CurrentVarEntry.Reset();
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
			Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, CurrentVarEntry);

		const bool bChanged = !AreParameterBlockEntriesEqual(*InOutLastVariablesSnapshot, CurrentVarEntry, Var.VariableName);
		if (Var.bResetEveryFrame || bChanged)
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, OutBlock);
			if (bChanged)
			{
				UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
					Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, *InOutLastVariablesSnapshot);
			}
		}
	}
}
