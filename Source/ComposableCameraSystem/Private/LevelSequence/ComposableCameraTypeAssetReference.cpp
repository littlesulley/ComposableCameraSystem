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
				&& (ValA->Data.Num() == 0
					|| FMemory::Memcmp(ValA->Data.GetData(), ValB->Data.GetData(), ValA->Data.Num()) == 0);
		}

		const FInstancedStruct* StructA = A.StructValues.Find(Name);
		const FInstancedStruct* StructB = B.StructValues.Find(Name);
		if ((StructA != nullptr) != (StructB != nullptr))
		{
			return false;
		}
		if (StructA && StructB)
		{
			if (!StructA->IsValid() || !StructB->IsValid())
			{
				return StructA->IsValid() == StructB->IsValid();
			}
			if (StructA->GetScriptStruct() != StructB->GetScriptStruct())
			{
				return false;
			}
			return StructA->GetScriptStruct()->CompareScriptStruct(
				StructA->GetMemory(), StructB->GetMemory(), PPF_None);
		}
		return A.HasValue(Name) == B.HasValue(Name);
	}

	void CopyTypeAssetReferenceBlockEntry(
		const FComposableCameraParameterBlock& Src,
		FName Name,
		FComposableCameraParameterBlock& Dst)
	{
		if (const FComposableCameraParameterValue* Val = Src.Values.Find(Name))
		{
			FComposableCameraParameterValue Copy = *Val;
			Dst.StoreValue(Name, MoveTemp(Copy));
			return;
		}
		if (const FInstancedStruct* StructVal = Src.StructValues.Find(Name))
		{
			if (StructVal->IsValid())
			{
				Dst.SetStruct(Name, StructVal->GetScriptStruct(), StructVal->GetMemory());
			}
			else
			{
				Dst.RemoveValue(Name);
			}
			return;
		}
		if (const FScriptDelegate* DelVal = Src.DelegateValues.Find(Name))
		{
			Dst.SetDelegate(Name, *DelVal);
			return;
		}
		Dst.RemoveValue(Name);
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
	// Linker->Preload clears RF_NeedLoad but leaves RF_NeedPostLoad: UDS/UDE types and legacy
	// ExposedVariables are only migrated in TypeAsset::PostLoad (same pattern as PatchSection /
	// InstanceData). Never run this from GC / save / nested BP compile.
	if (TypeAsset->HasAnyFlags(RF_NeedPostLoad)
		&& (IsInGameThread() || TypeAsset->IsPostLoadThreadSafe())
		&& !IsGarbageCollecting()
		&& !UE::IsSavingPackage(nullptr))
	{
		TypeAsset->ConditionalPostLoad();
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

	// First-wins (matching UPropertyBag::GetOrCreateFromDescs and BuildRuntimeDataLayout):
	// a later duplicate name must never overwrite the surviving descriptor's type.
	TSet<FName> SeededParameters;
	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone()
			|| Param.PinType == EComposableCameraPinType::Delegate
			|| (Param.PinType == EComposableCameraPinType::Struct && !Param.StructType))
		{
			continue;
		}
		bool bAlreadySeeded = false;
		SeededParameters.Add(Param.ParameterName, &bAlreadySeeded);
		if (!bAlreadySeeded && !SurvivingParameters.Contains(Param.ParameterName))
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

	TSet<FName> SeededVariables;
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone()
			|| Var.VariableType == EComposableCameraPinType::Delegate
			|| (Var.VariableType == EComposableCameraPinType::Struct && !Var.StructType))
		{
			continue;
		}
		bool bAlreadySeeded = false;
		SeededVariables.Add(Var.VariableName, &bAlreadySeeded);
		if (!bAlreadySeeded && !SurvivingVariables.Contains(Var.VariableName))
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
	// Legacy merged block (parameters then variables). Callers that apply the result to a
	// RuntimeDataBlock must use BuildParameterAndVariableBlocks: ExposedParameters and
	// ExposedVariables are separate slot namespaces and may legally share a name.
	FComposableCameraParameterBlock VariablesBlock;
	BuildParameterAndVariableBlocks(OutBlock, VariablesBlock, InOutLastVariablesSnapshot);
	if (!TypeAsset)
	{
		return;
	}
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (!Var.VariableName.IsNone() && VariablesBlock.HasValue(Var.VariableName))
		{
			CopyTypeAssetReferenceBlockEntry(VariablesBlock, Var.VariableName, OutBlock);
		}
	}
}

void FComposableCameraTypeAssetReference::BuildParameterAndVariableBlocks(
	FComposableCameraParameterBlock& OutParameters,
	FComposableCameraParameterBlock& OutVariables,
	FComposableCameraParameterBlock* InOutLastVariablesSnapshot) const
{
	if (!TypeAsset)
	{
		return;
	}

	TSet<FName, DefaultKeyFuncs<FName>, TInlineSetAllocator<16>> SeenParams;
	for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		bool bAlreadySeen = false;
		SeenParams.Add(Param.ParameterName, &bAlreadySeen);
		if (bAlreadySeen)
		{
			continue;
		}
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Parameters, Param.ParameterName, Param.PinType, Param.StructType, Param.EnumType, OutParameters);
	}

	TSet<FName, DefaultKeyFuncs<FName>, TInlineSetAllocator<16>> SeenVars;
	FComposableCameraParameterBlock CurrentVarEntry;
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		bool bAlreadySeen = false;
		SeenVars.Add(Var.VariableName, &bAlreadySeen);
		if (bAlreadySeen)
		{
			continue;
		}

		if (!InOutLastVariablesSnapshot)
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, OutVariables);
			continue;
		}

		if (Var.bResetEveryFrame)
		{
			// Per-frame variables are always re-applied and never pinned in the snapshot
			// (a stale Actor/Object ref there would stay GC-rooted for the component's lifetime).
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, OutVariables);
			InOutLastVariablesSnapshot->RemoveValue(Var.VariableName);
			continue;
		}

		CurrentVarEntry.Reset();
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
			Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, CurrentVarEntry);

		if (!AreParameterBlockEntriesEqual(*InOutLastVariablesSnapshot, CurrentVarEntry, Var.VariableName))
		{
			if (CurrentVarEntry.HasValue(Var.VariableName))
			{
				CopyTypeAssetReferenceBlockEntry(CurrentVarEntry, Var.VariableName, OutVariables);
				CopyTypeAssetReferenceBlockEntry(CurrentVarEntry, Var.VariableName, *InOutLastVariablesSnapshot);
			}
			else
			{
				InOutLastVariablesSnapshot->RemoveValue(Var.VariableName);
			}
		}
	}
}
