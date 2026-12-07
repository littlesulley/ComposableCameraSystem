// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_ComposableCameraParameterizedBase.h"

#include "Containers/Ticker.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CallFunction.h"
#include "K2Node_TemporaryVariable.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "KismetCompiler.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "ToolMenu.h"
#include "ToolMenuSection.h"
#include "UObject/UObjectGlobals.h"

#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "ComposableCameraK2ParameterPins.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_ComposableCameraParameterizedBase"

namespace
{
	void CollectAssetParameterNames(const UComposableCameraTypeAsset* Asset, TSet<FName>& OutNames)
	{
		if (!Asset)
		{
			return;
		}
		OutNames.Reserve(Asset->ExposedParameters.Num() + Asset->ExposedVariables.Num());
		for (const FComposableCameraExposedParameter& Param : Asset->ExposedParameters)
		{
			if (!Param.ParameterName.IsNone())
			{
				OutNames.Add(Param.ParameterName);
			}
		}
		for (const FComposableCameraInternalVariable& Var : Asset->ExposedVariables)
		{
			if (!Var.VariableName.IsNone())
			{
				OutNames.Add(Var.VariableName);
			}
		}
	}
}

void UK2Node_ComposableCameraParameterizedBase::PostLoad()
{
	Super::PostLoad();

	OnPrePostLoadParameterSetup();
	SubscribeToAssetChangeDelegate();

	UClass* ExpectedReturnClass = GetExpectedReturnValueClass();
	const FName ReturnPinName = GetReturnValuePinName();

	bool bNeedsDeferredReconstruct = false;
	for (UEdGraphPin* Pin : Pins)
	{
		if (!Pin)
		{
			continue;
		}
		if (Pin->bOrphanedPin)
		{
			bNeedsDeferredReconstruct = true;
		}
		if (ExpectedReturnClass && Pin->PinName == ReturnPinName && Pin->PinType.PinSubCategoryObject != ExpectedReturnClass)
		{
			if (Pin->LinkedTo.Num() == 0)
			{
				Pin->PinType.PinSubCategoryObject = ExpectedReturnClass;
			}
			else
			{
				bNeedsDeferredReconstruct = true;
			}
		}
	}

	if (bNeedsDeferredReconstruct)
	{
		TWeakObjectPtr<UK2Node_ComposableCameraParameterizedBase> WeakThis(this);
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakThis](float) -> bool
		{
			if (UK2Node_ComposableCameraParameterizedBase* StrongThis = WeakThis.Get())
			{
				if (IsValid(StrongThis))
				{
					if (UComposableCameraTypeAsset* SourceAsset = StrongThis->GetParameterSourceAsset())
					{
						SourceAsset->ConditionalPostLoad();
					}
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("K2 %s deferred PostLoad recovery: orphan/legacy pin detected; reconstructing now."),
						*StrongThis->GetClass()->GetName());
					StrongThis->ReconstructNode();
				}
			}
			return false;
		}), 0.0f);
	}
}

void UK2Node_ComposableCameraParameterizedBase::BeginDestroy()
{
	UnsubscribeFromAssetChangeDelegate();
	Super::BeginDestroy();
}

void UK2Node_ComposableCameraParameterizedBase::PostPlacedNewNode()
{
	Super::PostPlacedNewNode();
	SubscribeToAssetChangeDelegate();
}

FSlateIcon UK2Node_ComposableCameraParameterizedBase::GetIconAndTint(FLinearColor& OutColor) const
{
	OutColor = FLinearColor(0.823f, 0.823f, 0.823f);
	return FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.CameraComponent");
}

FText UK2Node_ComposableCameraParameterizedBase::GetContextMenuSectionLabel() const
{
	return LOCTEXT("DefaultOverridesSectionLabel", "Composable Camera");
}

FText UK2Node_ComposableCameraParameterizedBase::GetAssetKindDisplayName() const
{
	return LOCTEXT("DefaultAssetKindDisplayName", "Camera Type Asset");
}

void UK2Node_ComposableCameraParameterizedBase::ReallocatePinsDuringReconstruction(TArray<UEdGraphPin*>& OldPins)
{
	TGuardValue<bool> ReconstructionGuard(bIsReconstructing, true);

	if (!bDynamicPinsNamespaced)
	{
		TArray<FName, TInlineAllocator<8>> FixedInputs;
		GetFixedInputPinNames(FixedInputs);
		ComposableCameraK2ParameterPins::MigrateLegacyPins(OldPins, DynamicParameterPinNames, FixedInputs);
	}
	bDynamicPinsNamespaced = true;

	if (GetParameterSourceAsset() == nullptr)
	{
		RecoverParameterSourceAssetFromOldPins(OldPins);
	}

	if (const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset())
	{
		TSet<FName> AssetNames;
		CollectAssetParameterNames(SourceAsset, AssetNames);

		for (UEdGraphPin* OldPin : OldPins)
		{
			if (!OldPin || OldPin->Direction != EGPD_Input || OldPin->LinkedTo.Num() == 0)
			{
				continue;
			}
			const FName OldParameterName = ComposableCameraK2ParameterPins::ParameterName(OldPin->PinName);
			if (!AssetNames.Contains(OldParameterName) || IsNameRequiredParameter(OldParameterName))
			{
				continue;
			}
			UserOverrideNames.AddUnique(OldParameterName);
		}
	}

	if (UClass* ExpectedReturnClass = GetExpectedReturnValueClass())
	{
		const FName ReturnPinName = GetReturnValuePinName();
		for (UEdGraphPin* OldPin : OldPins)
		{
			if (OldPin && OldPin->PinName == ReturnPinName && OldPin->LinkedTo.IsEmpty())
			{
				OldPin->PinType.PinSubCategoryObject = ExpectedReturnClass;
			}
		}
	}

	DynamicParameterPinNames.Reset();
	Super::ReallocatePinsDuringReconstruction(OldPins);
}

void UK2Node_ComposableCameraParameterizedBase::PruneOverridesAndReconstruct(bool bMarkBlueprintModified)
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (SourceAsset && UserOverrideNames.Num() > 0)
	{
		TSet<FName> AssetNames;
		CollectAssetParameterNames(SourceAsset, AssetNames);
		UserOverrideNames.RemoveAll([&AssetNames](FName Name)
		{
			return !AssetNames.Contains(Name);
		});
	}
	else if (!SourceAsset)
	{
		UserOverrideNames.Reset();
	}

	ReconstructNode();

	if (bMarkBlueprintModified)
	{
		if (UBlueprint* Blueprint = GetBlueprint())
		{
			if (!Blueprint->bBeingCompiled)
			{
				FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
			}
		}
	}
}

void UK2Node_ComposableCameraParameterizedBase::PopulateAllOptionalOverridesFromAsset()
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset)
	{
		return;
	}

	UserOverrideNames.Reset();

	for (const FComposableCameraExposedParameter& Param : SourceAsset->ExposedParameters)
	{
		if (!Param.ParameterName.IsNone() && !Param.bRequired)
		{
			UserOverrideNames.AddUnique(Param.ParameterName);
		}
	}
	for (const FComposableCameraInternalVariable& Var : SourceAsset->ExposedVariables)
	{
		if (!Var.VariableName.IsNone())
		{
			UserOverrideNames.AddUnique(Var.VariableName);
		}
	}
}

bool UK2Node_ComposableCameraParameterizedBase::IsNameRequiredParameter(FName Name) const
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset || Name.IsNone())
	{
		return false;
	}
	for (const FComposableCameraExposedParameter& Param : SourceAsset->ExposedParameters)
	{
		if (Param.ParameterName == Name)
		{
			return Param.bRequired;
		}
	}
	return false;
}

bool UK2Node_ComposableCameraParameterizedBase::IsNameInCachedAsset(FName Name) const
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset || Name.IsNone())
	{
		return false;
	}
	for (const FComposableCameraExposedParameter& Param : SourceAsset->ExposedParameters)
	{
		if (Param.ParameterName == Name)
		{
			return true;
		}
	}
	for (const FComposableCameraInternalVariable& Var : SourceAsset->ExposedVariables)
	{
		if (Var.VariableName == Name)
		{
			return true;
		}
	}
	return false;
}

void UK2Node_ComposableCameraParameterizedBase::AddOverridePin(FName Name)
{
	if (Name.IsNone() || UserOverrideNames.Contains(Name) || IsNameRequiredParameter(Name))
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("AddOverridePinTransaction", "Add Override Pin"));
	Modify();

	UserOverrideNames.Add(Name);
	ReconstructNode();

	if (UBlueprint* Blueprint = GetBlueprint())
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
}

void UK2Node_ComposableCameraParameterizedBase::RemoveOverridePin(FName Name)
{
	if (Name.IsNone() || IsNameRequiredParameter(Name) || !UserOverrideNames.Contains(Name))
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("RemoveOverridePinTransaction", "Remove Override Pin"));
	Modify();

	UserOverrideNames.Remove(Name);
	ReconstructNode();

	if (UBlueprint* Blueprint = GetBlueprint())
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
}

void UK2Node_ComposableCameraParameterizedBase::CleanUpOrphanOverrides()
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset || UserOverrideNames.Num() == 0)
	{
		return;
	}

	TSet<FName> AssetNames;
	CollectAssetParameterNames(SourceAsset, AssetNames);

	bool bHasOrphans = false;
	for (const FName& Name : UserOverrideNames)
	{
		if (!AssetNames.Contains(Name))
		{
			bHasOrphans = true;
			break;
		}
	}
	if (!bHasOrphans)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("CleanUpOrphanOverridesTransaction", "Clean Up Orphan Overrides"));
	Modify();

	UserOverrideNames.RemoveAll([&AssetNames](FName Name)
	{
		return !AssetNames.Contains(Name);
	});
	ReconstructNode();

	if (UBlueprint* Blueprint = GetBlueprint())
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
}

void UK2Node_ComposableCameraParameterizedBase::SubscribeToAssetChangeDelegate()
{
	if (HasAnyFlags(RF_ClassDefaultObject) || ObjectPropertyChangedHandle.IsValid())
	{
		return;
	}
	ObjectPropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(
		this, &UK2Node_ComposableCameraParameterizedBase::HandleObjectPropertyChanged);
}

void UK2Node_ComposableCameraParameterizedBase::UnsubscribeFromAssetChangeDelegate()
{
	if (ObjectPropertyChangedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(ObjectPropertyChangedHandle);
		ObjectPropertyChangedHandle.Reset();
	}
}

void UK2Node_ComposableCameraParameterizedBase::HandleObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& /*Event*/)
{
	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (Object == nullptr || Object != SourceAsset || bIsReconstructing)
	{
		return;
	}

	if (!GetGraph() || !GetOuter())
	{
		return;
	}

	PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/false);
}

void UK2Node_ComposableCameraParameterizedBase::GetNodeContextMenuActions(UToolMenu* Menu, UGraphNodeContextMenuContext* Context) const
{
	Super::GetNodeContextMenuActions(Menu, Context);

	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!Menu || !Context || !SourceAsset)
	{
		return;
	}

	UK2Node_ComposableCameraParameterizedBase* MutableThis =
		const_cast<UK2Node_ComposableCameraParameterizedBase*>(this);
	const FText SectionLabel = GetContextMenuSectionLabel();

	if (Context->Pin != nullptr)
	{
		const FName PinName = ComposableCameraK2ParameterPins::ParameterName(Context->Pin->PinName);
		if (!DynamicParameterPinNames.Contains(PinName) || IsNameRequiredParameter(PinName))
		{
			return;
		}

		FToolMenuSection& PinSection = Menu->FindOrAddSection(TEXT("ComposableCameraOverridePin"), SectionLabel);
		PinSection.AddMenuEntry(
			TEXT("RemoveOverridePin"),
			LOCTEXT("RemoveOverridePinLabel", "Remove Override Pin"),
			LOCTEXT("RemoveOverridePinTooltip", "Remove this override pin so activation uses the asset or row default."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateUObject(
				MutableThis,
				&UK2Node_ComposableCameraParameterizedBase::RemoveOverridePin,
				PinName)));
		return;
	}

	if (Context->Node != this)
	{
		return;
	}

	FToolMenuSection& NodeSection = Menu->FindOrAddSection(TEXT("ComposableCameraOverrides"), SectionLabel);
	const TSet<FName> OverrideSet(UserOverrideNames);

	TArray<FName> AddableOptionalParams;
	TArray<FName> AddableExposedVariables;
	TSet<FName> SeenMenuNames;
	SeenMenuNames.Reserve(SourceAsset->ExposedParameters.Num() + SourceAsset->ExposedVariables.Num());

	for (const FComposableCameraExposedParameter& Param : SourceAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone() || Param.bRequired || OverrideSet.Contains(Param.ParameterName) || SeenMenuNames.Contains(Param.ParameterName))
		{
			continue;
		}
		AddableOptionalParams.Add(Param.ParameterName);
		SeenMenuNames.Add(Param.ParameterName);
	}
	for (const FComposableCameraInternalVariable& Var : SourceAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone() || OverrideSet.Contains(Var.VariableName) || SeenMenuNames.Contains(Var.VariableName))
		{
			continue;
		}
		AddableExposedVariables.Add(Var.VariableName);
		SeenMenuNames.Add(Var.VariableName);
	}

	if (AddableOptionalParams.Num() > 0 || AddableExposedVariables.Num() > 0)
	{
		TWeakObjectPtr<UK2Node_ComposableCameraParameterizedBase> WeakThis(MutableThis);
		NodeSection.AddSubMenu(
			TEXT("AddOverridePin"),
			LOCTEXT("AddOverridePinLabel", "Add Override Pin"),
			LOCTEXT("AddOverridePinTooltip", "Add an override pin for an exposed parameter or exposed variable."),
			FNewToolMenuDelegate::CreateLambda(
				[WeakThis, AddableOptionalParams, AddableExposedVariables](UToolMenu* SubMenu)
				{
					UK2Node_ComposableCameraParameterizedBase* TargetNode = WeakThis.Get();
					if (!SubMenu || !TargetNode)
					{
						return;
					}

					if (AddableOptionalParams.Num() > 0)
					{
						FToolMenuSection& ParamSection = SubMenu->AddSection(
							TEXT("AddableExposedParameters"),
							LOCTEXT("AddableExposedParametersLabel", "Exposed Parameters"));
						for (const FName& Name : AddableOptionalParams)
						{
							ParamSection.AddMenuEntry(
								Name,
								FText::FromName(Name),
								LOCTEXT("AddOverrideParamEntryTooltip", "Add an override pin for this exposed parameter."),
								FSlateIcon(),
								FUIAction(FExecuteAction::CreateUObject(
									TargetNode,
									&UK2Node_ComposableCameraParameterizedBase::AddOverridePin,
									Name)));
						}
					}

					if (AddableExposedVariables.Num() > 0)
					{
						FToolMenuSection& VarSection = SubMenu->AddSection(
							TEXT("AddableExposedVariables"),
							LOCTEXT("AddableExposedVariablesLabel", "Exposed Variables"));
						for (const FName& Name : AddableExposedVariables)
						{
							VarSection.AddMenuEntry(
								Name,
								FText::FromName(Name),
								LOCTEXT("AddOverrideVarEntryTooltip", "Add an override pin for this exposed variable."),
								FSlateIcon(),
								FUIAction(FExecuteAction::CreateUObject(
									TargetNode,
									&UK2Node_ComposableCameraParameterizedBase::AddOverridePin,
									Name)));
						}
					}
				}));
	}

	bool bHasOrphans = false;
	for (const FName& Name : UserOverrideNames)
	{
		if (!IsNameInCachedAsset(Name))
		{
			bHasOrphans = true;
			break;
		}
	}
	if (bHasOrphans)
	{
		NodeSection.AddMenuEntry(
			TEXT("CleanUpOrphanOverrides"),
			LOCTEXT("CleanUpOrphanOverridesLabel", "Clean Up Orphan Overrides"),
			LOCTEXT("CleanUpOrphanOverridesTooltip", "Remove override entries that no longer exist on the bound asset."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateUObject(
				MutableThis,
				&UK2Node_ComposableCameraParameterizedBase::CleanUpOrphanOverrides)));
	}
}

void UK2Node_ComposableCameraParameterizedBase::ValidateNodeDuringCompilation(FCompilerResultsLog& MessageLog) const
{
	Super::ValidateNodeDuringCompilation(MessageLog);

	const UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset)
	{
		return;
	}

	TSet<FName> AssetNames;
	CollectAssetParameterNames(SourceAsset, AssetNames);

	const FText AssetKindLabel = GetAssetKindDisplayName();
	for (const FName& Name : UserOverrideNames)
	{
		if (!AssetNames.Contains(Name))
		{
			MessageLog.Warning(
				*FText::Format(
					LOCTEXT("OrphanOverrideWarning",
						"@@ has an override for '{0}', which no longer exists on {1} '{2}'. The override will be ignored and removed on the next node refresh."),
					FText::FromName(Name),
					AssetKindLabel,
					FText::FromString(SourceAsset->GetName())).ToString(),
				this);
		}
	}
}

void UK2Node_ComposableCameraParameterizedBase::RemoveDynamicParameterPins()
{
	for (const FName& PinName : DynamicParameterPinNames)
	{
		if (UEdGraphPin* Pin = FindPin(ComposableCameraK2ParameterPins::PinName(PinName), EGPD_Input))
		{
			Pin->BreakAllPinLinks();
			Pins.Remove(Pin);
		}
	}
	DynamicParameterPinNames.Empty();
}

void UK2Node_ComposableCameraParameterizedBase::CreateDynamicParameterPins()
{
	RemoveDynamicParameterPins();
	bDynamicPinsNamespaced = true;

	UComposableCameraTypeAsset* SourceAsset = GetParameterSourceAsset();
	if (!SourceAsset)
	{
		AdvancedPinDisplay = ENodeAdvancedPins::NoPins;
		return;
	}

	const bool bSeedAutogeneratedDefault = ShouldSeedAutogeneratedDefaultOnDynamicPins();
	const TSet<FName> OverrideSet(UserOverrideNames);

	TSet<FName> CreatedPinNames;
	CreatedPinNames.Reserve(SourceAsset->ExposedParameters.Num() + SourceAsset->ExposedVariables.Num());

	for (const FComposableCameraExposedParameter& Param : SourceAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}

		const bool bShouldCreate = Param.bRequired || OverrideSet.Contains(Param.ParameterName);
		if (!bShouldCreate)
		{
			continue;
		}

		if (CreatedPinNames.Contains(Param.ParameterName))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] K2 %s: skipping duplicate exposed parameter '%s'."),
				*SourceAsset->GetName(), *GetClass()->GetName(), *Param.ParameterName.ToString());
			continue;
		}

		const FEdGraphPinType PinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			Param.PinType, Param.StructType, Param.EnumType, Param.SignatureFunction);
		UEdGraphPin* NewPin = CreatePin(EGPD_Input, PinType, ComposableCameraK2ParameterPins::PinName(Param.ParameterName));
		NewPin->PinFriendlyName = FText::FromName(Param.ParameterName);

		if (Param.ParameterName != Param.TargetPinName)
		{
			const FString ParamNameStr = Param.ParameterName.ToString();
			const FString TargetNameStr = Param.TargetPinName.ToString();
			FString SuffixStr;
			if (ParamNameStr.StartsWith(TargetNameStr))
			{
				SuffixStr = ParamNameStr.RightChop(TargetNameStr.Len());
			}

			if (!Param.DisplayName.IsEmpty() && !SuffixStr.IsEmpty())
			{
				NewPin->PinFriendlyName = FText::Format(
					LOCTEXT("ExposedParamFriendlyNameWithSuffix", "{0}{1}"),
					Param.DisplayName,
					FText::FromString(SuffixStr));
			}
			else
			{
				NewPin->PinFriendlyName = FText::FromName(Param.ParameterName);
			}
		}
		else if (!Param.DisplayName.IsEmpty())
		{
			NewPin->PinFriendlyName = Param.DisplayName;
		}

		if (!Param.Tooltip.IsEmpty())
		{
			NewPin->PinToolTip = Param.Tooltip.ToString();
		}

		if (Param.PinType != EComposableCameraPinType::Delegate)
		{
			const FString PinDefault = SourceAsset->GetExposedParameterDefaultValue(Param);
			if (!PinDefault.IsEmpty())
			{
				NewPin->DefaultValue = PinDefault;
				if (bSeedAutogeneratedDefault)
				{
					NewPin->AutogeneratedDefaultValue = PinDefault;
				}
			}
		}

		NewPin->bAdvancedView = !Param.bRequired;
		DynamicParameterPinNames.Add(Param.ParameterName);
		CreatedPinNames.Add(Param.ParameterName);
	}

	for (const FComposableCameraInternalVariable& Var : SourceAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone() || !OverrideSet.Contains(Var.VariableName))
		{
			continue;
		}

		if (CreatedPinNames.Contains(Var.VariableName))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] K2 %s: skipping duplicate exposed variable '%s'."),
				*SourceAsset->GetName(), *GetClass()->GetName(), *Var.VariableName.ToString());
			continue;
		}

		const FEdGraphPinType PinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			Var.VariableType, Var.StructType, Var.EnumType);
		UEdGraphPin* NewPin = CreatePin(EGPD_Input, PinType, ComposableCameraK2ParameterPins::PinName(Var.VariableName));
		NewPin->PinFriendlyName = FText::FromName(Var.VariableName);

		if (!Var.Tooltip.IsEmpty())
		{
			NewPin->PinToolTip = Var.Tooltip.ToString();
		}

		const FString InitialValueStr = Var.GetInitialValueAsString();
		if (!InitialValueStr.IsEmpty())
		{
			NewPin->DefaultValue = InitialValueStr;
			if (bSeedAutogeneratedDefault)
			{
				NewPin->AutogeneratedDefaultValue = InitialValueStr;
			}
		}

		NewPin->bAdvancedView = true;
		DynamicParameterPinNames.Add(Var.VariableName);
		CreatedPinNames.Add(Var.VariableName);
	}

	int32 NumAdvancedPins = 0;
	for (const FName& PinName : DynamicParameterPinNames)
	{
		if (const UEdGraphPin* Pin = FindPin(ComposableCameraK2ParameterPins::PinName(PinName), EGPD_Input))
		{
			if (Pin->bAdvancedView)
			{
				++NumAdvancedPins;
			}
		}
	}

	if (NumAdvancedPins == 0)
	{
		AdvancedPinDisplay = ENodeAdvancedPins::NoPins;
	}
	else if (AdvancedPinDisplay == ENodeAdvancedPins::NoPins)
	{
		AdvancedPinDisplay = ENodeAdvancedPins::Hidden;
	}
}

void UK2Node_ComposableCameraParameterizedBase::ExpandParameterBlockSetters(
	FKismetCompilerContext& CompilerContext,
	UEdGraph* SourceGraph,
	UEdGraphPin*& OutTempBlockVarPin,
	UEdGraphPin*& OutFirstSetterExec,
	UEdGraphPin*& OutLastSetterThen)
{
	UK2Node_TemporaryVariable* TempBlockNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_TemporaryVariable>(this, SourceGraph);
	TempBlockNode->VariableType.PinCategory = UEdGraphSchema_K2::PC_Struct;
	TempBlockNode->VariableType.PinSubCategoryObject = FComposableCameraParameterBlock::StaticStruct();
	TempBlockNode->AllocateDefaultPins();

	OutTempBlockVarPin = TempBlockNode->GetVariablePin();
	OutFirstSetterExec = nullptr;
	OutLastSetterThen = nullptr;

	const bool bSkipUnmodifiedRequiredPins = ShouldSkipUnmodifiedRequiredPinsInExpansion();
	const TSet<FName> ExplicitOverrideSet = bSkipUnmodifiedRequiredPins ? TSet<FName>(UserOverrideNames) : TSet<FName>();

	for (const FName& ParamPinName : DynamicParameterPinNames)
	{
		UEdGraphPin* DynamicPin = FindPin(ComposableCameraK2ParameterPins::PinName(ParamPinName), EGPD_Input);
		if (!DynamicPin)
		{
			continue;
		}

		if (DynamicPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate && DynamicPin->LinkedTo.Num() == 0)
		{
			continue;
		}

		if (bSkipUnmodifiedRequiredPins
			&& DynamicPin->LinkedTo.Num() == 0
			&& !ExplicitOverrideSet.Contains(ParamPinName)
			&& DynamicPin->DefaultValue == DynamicPin->AutogeneratedDefaultValue
			&& DynamicPin->DefaultObject == nullptr)
		{
			continue;
		}

		const FName SetterFunctionName =
			ComposableCameraEdGraphPinTypeUtils::ResolveTypedSetterFunctionName(DynamicPin->PinType);
		UK2Node_CallFunction* SetterNode =
			CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
		SetterNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(SetterFunctionName));
		SetterNode->AllocateDefaultPins();

		UEdGraphPin* SetterExecPin = SetterNode->GetExecPin();
		UEdGraphPin* SetterThenPin = SetterNode->GetThenPin();
		UEdGraphPin* SetterBlockPin = SetterNode->FindPinChecked(TEXT("ParameterBlock"));
		UEdGraphPin* SetterNamePin = SetterNode->FindPinChecked(TEXT("ParameterName"));
		UEdGraphPin* SetterValuePin = SetterNode->FindPinChecked(TEXT("Value"));

		OutTempBlockVarPin->MakeLinkTo(SetterBlockPin);
		SetterNamePin->DefaultValue = ParamPinName.ToString();
		SetterValuePin->PinType = DynamicPin->PinType;

		if (DynamicPin->LinkedTo.Num() > 0)
		{
			CompilerContext.MovePinLinksToIntermediate(*DynamicPin, *SetterValuePin);
		}
		else if (UK2Node_CallFunction* MakeLiteral =
			ComposableCameraK2ParameterPins::MakeLiteralValueForPin(CompilerContext, SourceGraph, this, DynamicPin))
		{
			MakeLiteral->GetReturnValuePin()->MakeLinkTo(SetterValuePin);
		}
		else
		{
			SetterValuePin->DefaultValue = DynamicPin->DefaultValue;
			SetterValuePin->DefaultObject = DynamicPin->DefaultObject;
		}

		if (!OutFirstSetterExec)
		{
			OutFirstSetterExec = SetterExecPin;
		}
		if (OutLastSetterThen)
		{
			OutLastSetterThen->MakeLinkTo(SetterExecPin);
		}
		OutLastSetterThen = SetterThenPin;
	}
}

void UK2Node_ComposableCameraParameterizedBase::FinalizeExpandedCallNode(
	FKismetCompilerContext& CompilerContext,
	UK2Node_CallFunction* FinalCallNode,
	UEdGraphPin* FirstSetterExec,
	UEdGraphPin* LastSetterThen)
{
	UEdGraphPin* ExecPin = GetExecPin();
	UEdGraphPin* ThenPin = FindPinChecked(UEdGraphSchema_K2::PN_Then);
	UEdGraphPin* CallExecPin = FinalCallNode->GetExecPin();
	UEdGraphPin* CallThenPin = FinalCallNode->GetThenPin();

	if (FirstSetterExec)
	{
		CompilerContext.MovePinLinksToIntermediate(*ExecPin, *FirstSetterExec);
		LastSetterThen->MakeLinkTo(CallExecPin);
		CompilerContext.MovePinLinksToIntermediate(*ThenPin, *CallThenPin);
	}
	else
	{
		CompilerContext.MovePinLinksToIntermediate(*ExecPin, *CallExecPin);
		CompilerContext.MovePinLinksToIntermediate(*ThenPin, *CallThenPin);
	}

	BreakAllNodeLinks();
}

#undef LOCTEXT_NAMESPACE
