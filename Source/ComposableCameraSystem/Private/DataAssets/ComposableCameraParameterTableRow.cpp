// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraParameterTableRow.h"

#include "ComposableCameraSystemModule.h"
#include "Actions/ComposableCameraActionBase.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "UObject/UnrealType.h"

bool FComposableCameraExposedParameterValues::HasTypedValue(
	FName Name,
	EComposableCameraPinType PinType,
	const UScriptStruct* StructType,
	const UEnum* EnumType) const
{
	const FPropertyBagPropertyDesc* Desc = PropertyBag.FindPropertyDescByName(Name);
	return Desc && UE::ComposableCameras::ExposedBag::MatchesPinType(*Desc, PinType, StructType, EnumType);
}

bool FComposableCameraExposedParameterValues::HasAnyOverride(FName Name) const
{
	return PropertyBag.FindPropertyDescByName(Name) != nullptr || Values.Contains(Name);
}

bool FComposableCameraExposedParameterValues::IsEmpty() const
{
	return PropertyBag.GetNumPropertiesInBag() == 0 && Values.IsEmpty();
}

void FComposableCameraExposedParameterValues::ApplyOverridesToTypeParameterBlock(
	const UComposableCameraTypeAsset& TypeAsset,
	FComposableCameraParameterBlock& InOutParameters,
	const FString& SourceDescription) const
{
	if (IsEmpty())
	{
		return;
	}

	for (const FComposableCameraExposedParameter& Parameter : TypeAsset.GetExposedParameters())
	{
		if (HasTypedValue(Parameter.ParameterName, Parameter.PinType, Parameter.StructType, Parameter.EnumType))
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				PropertyBag,
				Parameter.ParameterName,
				Parameter.PinType,
				Parameter.StructType,
				Parameter.EnumType,
				InOutParameters);
			continue;
		}
		if (const FString* AuthoredValue = Values.Find(Parameter.ParameterName))
		{
			if (!AuthoredValue->IsEmpty())
			{
				FString ParseError;
				if (!FComposableCameraParameterBlock::ApplyStringValue(
					InOutParameters,
					Parameter.ParameterName,
					Parameter.PinType,
					Parameter.StructType,
					Parameter.EnumType,
					*AuthoredValue,
					&ParseError))
				{
					UE_LOG(LogComposableCameraSystem, Warning, TEXT(
						"Layer parameter override '%s': parameter '%s' parse failed (%s)."),
						*SourceDescription,
						*Parameter.ParameterName.ToString(),
						*ParseError);
				}
			}
		}
	}

	for (const FComposableCameraInternalVariable& Variable : TypeAsset.ExposedVariables)
	{
		if (Variable.VariableName.IsNone())
		{
			continue;
		}
		if (HasTypedValue(Variable.VariableName, Variable.VariableType, Variable.StructType, Variable.EnumType))
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				PropertyBag,
				Variable.VariableName,
				Variable.VariableType,
				Variable.StructType,
				Variable.EnumType,
				InOutParameters);
			continue;
		}
		if (const FString* AuthoredValue = Values.Find(Variable.VariableName))
		{
			if (!AuthoredValue->IsEmpty())
			{
				FString ParseError;
				FComposableCameraParameterBlock::ApplyStringValue(
					InOutParameters,
					Variable.VariableName,
					Variable.VariableType,
					Variable.StructType,
					Variable.EnumType,
					*AuthoredValue,
					&ParseError);
			}
		}
	}
}

void FComposableCameraExposedParameterValues::ApplyOverridesToActionParameterBlock(
	const UComposableCameraActionTypeAsset& ActionAsset,
	FComposableCameraParameterBlock& InOutParameters) const
{
	if (IsEmpty() || !IsValid(ActionAsset.ActionTemplate))
	{
		return;
	}

	for (TFieldIterator<FProperty> It(ActionAsset.ActionTemplate->GetClass()); It; ++It)
	{
		const FProperty* Property = *It;
		if (!UComposableCameraActionTypeAsset::IsExposableProperty(Property))
		{
			continue;
		}
		EComposableCameraPinType PinType;
		UScriptStruct* StructType = nullptr;
		UEnum* EnumType = nullptr;
		if (!TryMapPropertyToPinType(Property, PinType, StructType, EnumType))
		{
			continue;
		}
		const FName Name = Property->GetFName();
		if (HasTypedValue(Name, PinType, StructType, EnumType))
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				PropertyBag, Name, PinType, StructType, EnumType, InOutParameters);
		}
		else if (const FString* AuthoredValue = Values.Find(Name))
		{
			if (!AuthoredValue->IsEmpty())
			{
				FComposableCameraParameterBlock::ApplyStringValue(
					InOutParameters, Name, PinType, StructType, EnumType, *AuthoredValue, nullptr);
			}
		}
	}
}

void FComposableCameraParameterTableRow::BuildParameterBlock(
	const UComposableCameraTypeAsset& TypeAsset,
	FComposableCameraParameterBlock& OutParameters,
	const FString& SourceDescription) const
{
	OutParameters = FComposableCameraParameterBlock();

	const TArray<FComposableCameraExposedParameter>& Exposed =
		TypeAsset.GetExposedParameters();
	const TArray<FComposableCameraInternalVariable>& ExposedVariables =
		TypeAsset.ExposedVariables;

	TSet<FName> KnownNames;
	KnownNames.Reserve(Exposed.Num() + ExposedVariables.Num());

	for (const FComposableCameraExposedParameter& Parameter : Exposed)
	{
		KnownNames.Add(Parameter.ParameterName);

		if (Parameters.HasTypedValue(Parameter.ParameterName, Parameter.PinType, Parameter.StructType, Parameter.EnumType))
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				Parameters.PropertyBag,
				Parameter.ParameterName,
				Parameter.PinType,
				Parameter.StructType,
				Parameter.EnumType,
				OutParameters);
			continue;
		}

		const FString* AuthoredValue = Parameters.Values.Find(Parameter.ParameterName);
		const FString DefaultValue = TypeAsset.GetExposedParameterDefaultValue(Parameter);
		const FString& ValueString = AuthoredValue ? *AuthoredValue : DefaultValue;
		if (ValueString.IsEmpty())
		{
			continue;
		}

		FString ParseError;
		const bool bParsed = FComposableCameraParameterBlock::ApplyStringValue(
			OutParameters,
			Parameter.ParameterName,
			Parameter.PinType,
			Parameter.StructType,
			Parameter.EnumType,
			ValueString,
			&ParseError);
		if (!bParsed)
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT(
				"Camera activation source '%s': parameter '%s' parse failed (%s). "
				"Falling back to CameraType default."),
				*SourceDescription,
				*Parameter.ParameterName.ToString(),
				*ParseError);

			if (AuthoredValue
				&& !DefaultValue.IsEmpty()
				&& !DefaultValue.Equals(ValueString))
			{
				FString FallbackError;
				FComposableCameraParameterBlock::ApplyStringValue(
					OutParameters,
					Parameter.ParameterName,
					Parameter.PinType,
					Parameter.StructType,
					Parameter.EnumType,
					DefaultValue,
					&FallbackError);
			}
		}
	}

	for (const FComposableCameraInternalVariable& Variable : ExposedVariables)
	{
		if (Variable.VariableName.IsNone())
		{
			continue;
		}

		KnownNames.Add(Variable.VariableName);

		if (Parameters.HasTypedValue(Variable.VariableName, Variable.VariableType, Variable.StructType, Variable.EnumType))
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				Parameters.PropertyBag,
				Variable.VariableName,
				Variable.VariableType,
				Variable.StructType,
				Variable.EnumType,
				OutParameters);
			continue;
		}

		if (const FString* AuthoredValue = Parameters.Values.Find(Variable.VariableName))
		{
			if (AuthoredValue->IsEmpty())
			{
				continue;
			}

			FString ParseError;
			const bool bParsed = FComposableCameraParameterBlock::ApplyStringValue(
				OutParameters,
				Variable.VariableName,
				Variable.VariableType,
				Variable.StructType,
				Variable.EnumType,
				*AuthoredValue,
				&ParseError);
			if (!bParsed)
			{
				UE_LOG(LogComposableCameraSystem, Warning, TEXT(
					"Camera activation source '%s': exposed variable '%s' parse failed (%s). "
					"Falling back to variable initial value."),
					*SourceDescription,
					*Variable.VariableName.ToString(),
					*ParseError);
				Variable.CopyInitialValueIntoBlock(OutParameters);
			}
			continue;
		}

		FString InitError;
		if (!Variable.CopyInitialValueIntoBlock(OutParameters, &InitError) && !InitError.IsEmpty())
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT(
				"Camera activation source '%s': exposed variable '%s' initial value parse failed (%s)."),
				*SourceDescription,
				*Variable.VariableName.ToString(),
				*InitError);
		}
	}

	for (const TPair<FName, FString>& Entry : Parameters.Values)
	{
		if (!KnownNames.Contains(Entry.Key))
		{
			UE_LOG(LogComposableCameraSystem, Verbose, TEXT(
				"Camera activation source '%s': orphaned entry '%s' is not present on CameraType '%s'."),
				*SourceDescription,
				*Entry.Key.ToString(),
				*TypeAsset.GetName());
		}
	}

	if (const UPropertyBag* BagStruct = Parameters.PropertyBag.GetPropertyBagStruct())
	{
		for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
		{
			if (!KnownNames.Contains(Desc.Name))
			{
				UE_LOG(LogComposableCameraSystem, Verbose, TEXT(
					"Camera activation source '%s': orphaned PropertyBag entry '%s' is not present on CameraType '%s'."),
					*SourceDescription,
					*Desc.Name.ToString(),
					*TypeAsset.GetName());
			}
		}
	}
}
