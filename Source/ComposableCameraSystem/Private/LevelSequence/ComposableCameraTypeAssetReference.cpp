// Copyright 2026 Sulley. All Rights Reserved.

#include "LevelSequence/ComposableCameraTypeAssetReference.h"

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"

void FComposableCameraTypeAssetReference::RebuildBagsFromTypeAsset()
{
	if (!TypeAsset)
	{
		Parameters.Reset();
		Variables.Reset();
		return;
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

void FComposableCameraTypeAssetReference::BuildParameterBlock(FComposableCameraParameterBlock& OutBlock) const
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

	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, OutBlock);
	}
}
