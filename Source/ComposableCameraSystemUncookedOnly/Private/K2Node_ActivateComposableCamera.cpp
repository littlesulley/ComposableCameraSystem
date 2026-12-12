// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_ActivateComposableCamera.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CallFunction.h"
#include "KismetCompiler.h"

#include "ComposableCameraK2ParameterPins.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_ActivateComposableCamera"

const FName UK2Node_ActivateComposableCamera::PN_PlayerIndex(TEXT("PlayerIndex"));
const FName UK2Node_ActivateComposableCamera::PN_CameraTypeAsset(TEXT("CameraTypeAsset"));
const FName UK2Node_ActivateComposableCamera::PN_ContextName(TEXT("ContextName"));
const FName UK2Node_ActivateComposableCamera::PN_TransitionOverride(TEXT("TransitionOverride"));
const FName UK2Node_ActivateComposableCamera::PN_ActivationParams(TEXT("ActivationParams"));
const FName UK2Node_ActivateComposableCamera::PN_ReturnValue(TEXT("ReturnValue"));

void UK2Node_ActivateComposableCamera::AllocateDefaultPins()
{
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	UEdGraphPin* PlayerIndexPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Int, PN_PlayerIndex);
	PlayerIndexPin->DefaultValue = TEXT("0");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraTypeAsset::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_CameraTypeAsset);
	}

	UEdGraphPin* ContextPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Name, PN_ContextName);
	ContextPin->DefaultValue = TEXT("None");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraTransitionDataAsset::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_TransitionOverride);
	}

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = FComposableCameraActivateParams::StaticStruct();
		CreatePin(EGPD_Input, PinType, PN_ActivationParams);
	}

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraInstance::StaticClass();
		CreatePin(EGPD_Output, PinType, PN_ReturnValue);
	}

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

FText UK2Node_ActivateComposableCamera::GetTooltipText() const
{
	if (CachedTypeAsset)
	{
		return FText::Format(
			LOCTEXT("TooltipWithAsset", "Activate camera from type asset '{0}' with exposed parameters."),
			FText::FromString(CachedTypeAsset->GetName()));
	}
	return LOCTEXT("TooltipGeneric", "Activate a composable camera from a Camera Type Asset with typed parameter pins.");
}

FText UK2Node_ActivateComposableCamera::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (CachedTypeAsset && (TitleType == ENodeTitleType::FullTitle || TitleType == ENodeTitleType::EditableTitle))
	{
		return FText::Format(
			LOCTEXT("NodeTitleWithAsset", "Activate Camera\n{0}"),
			FText::FromString(CachedTypeAsset->GetName()));
	}
	return LOCTEXT("NodeTitleGeneric", "Activate Camera (Type Asset)");
}

FLinearColor UK2Node_ActivateComposableCamera::GetNodeTitleColor() const
{
	return FLinearColor::FromSRGBColor(FColor(20, 150, 140));
}

void UK2Node_ActivateComposableCamera::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* NodeSpawner = UBlueprintNodeSpawner::Create(GetClass());
		NodeSpawner->DefaultMenuSignature.Category = GetMenuCategory();
		NodeSpawner->DefaultMenuSignature.MenuName = LOCTEXT("GenericMenuName", "Activate Camera (Type Asset)");
		ActionRegistrar.AddBlueprintAction(ActionKey, NodeSpawner);
	}
}

FText UK2Node_ActivateComposableCamera::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Camera");
}

void UK2Node_ActivateComposableCamera::PinDefaultValueChanged(UEdGraphPin* Pin)
{
	Super::PinDefaultValueChanged(Pin);

	if (bIsReconstructing)
	{
		return;
	}

	if (Pin && Pin->PinName == PN_CameraTypeAsset)
	{
		OnCameraTypeAssetChanged();
	}
}

void UK2Node_ActivateComposableCamera::PinConnectionListChanged(UEdGraphPin* Pin)
{
	Super::PinConnectionListChanged(Pin);

	if (bIsReconstructing)
	{
		return;
	}

	if (Pin && Pin->PinName == PN_CameraTypeAsset)
	{
		if (!Pin->LinkedTo.IsEmpty())
		{
			if (CachedTypeAsset != nullptr || UserOverrideNames.Num() > 0 || DynamicParameterPinNames.Num() > 0)
			{
				CachedTypeAsset = nullptr;
				PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/true);
			}
		}
		else
		{
			OnCameraTypeAssetChanged();
		}
	}
}

void UK2Node_ActivateComposableCamera::PostPlacedNewNode()
{
	bUserOverridesInitialized = true;
	Super::PostPlacedNewNode();
}

void UK2Node_ActivateComposableCamera::OnCameraTypeAssetChanged()
{
	UEdGraphPin* AssetPin = FindPin(PN_CameraTypeAsset);
	UComposableCameraTypeAsset* NewAsset = (AssetPin && AssetPin->LinkedTo.IsEmpty() && AssetPin->DefaultObject)
		? Cast<UComposableCameraTypeAsset>(AssetPin->DefaultObject)
		: nullptr;

	if (NewAsset != CachedTypeAsset)
	{
		CachedTypeAsset = NewAsset;
		PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/true);
	}
}

UComposableCameraTypeAsset* UK2Node_ActivateComposableCamera::GetParameterSourceAsset() const
{
	return CachedTypeAsset.Get();
}

void UK2Node_ActivateComposableCamera::RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins)
{
	CachedTypeAsset = RecoverAssetFromObjectPin<UComposableCameraTypeAsset>(OldPins, PN_CameraTypeAsset, /*bSkipIfLinked=*/true);
}

void UK2Node_ActivateComposableCamera::GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const
{
	OutFixedInputNames.Append({
		UEdGraphSchema_K2::PN_Execute,
		ComposableCameraK2ParameterPins::PN_WorldContextObject,
		PN_PlayerIndex,
		PN_CameraTypeAsset,
		PN_ContextName,
		PN_TransitionOverride,
		PN_ActivationParams
	});
}

void UK2Node_ActivateComposableCamera::OnPrePostLoadParameterSetup()
{
	if (const UEdGraphPin* AssetPin = FindPin(PN_CameraTypeAsset))
	{
		if (!AssetPin->LinkedTo.IsEmpty())
		{
			CachedTypeAsset = nullptr;
		}
	}
	if (!CachedTypeAsset)
	{
		RecoverParameterSourceAssetFromOldPins(Pins);
	}
	EnsureSourceAssetPreloaded(CachedTypeAsset);

	if (!bUserOverridesInitialized)
	{
		if (CachedTypeAsset != nullptr)
		{
			if (!CachedTypeAsset->HasAnyFlags(RF_NeedLoad))
			{
				PopulateAllOptionalOverridesFromAsset();
				bUserOverridesInitialized = true;
			}
		}
		else
		{
			bUserOverridesInitialized = true;
		}
	}
}

UClass* UK2Node_ActivateComposableCamera::GetExpectedReturnValueClass() const
{
	return UComposableCameraInstance::StaticClass();
}

void UK2Node_ActivateComposableCamera::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	if (!CachedTypeAsset && DynamicParameterPinNames.Num() > 0)
	{
		CompilerContext.MessageLog.Error(
			*LOCTEXT("ErrorNoAsset",
				"ActivateComposableCamera node @@ has dynamic parameter pins but no Camera Type Asset assigned.").ToString(),
			this);
		BreakAllNodeLinks();
		return;
	}

	UEdGraphPin* TempBlockVarPin = nullptr;
	UEdGraphPin* FirstSetterExec = nullptr;
	UEdGraphPin* LastSetterThen = nullptr;
	ExpandParameterBlockSetters(CompilerContext, SourceGraph, TempBlockVarPin, FirstSetterExec, LastSetterThen);

	Super::ExpandNode(CompilerContext, SourceGraph);

	UK2Node_CallFunction* ActivateNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	ActivateNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ActivateComposableCameraFromTypeAsset)));
	ActivateNode->AllocateDefaultPins();

	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, ActivateNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlayerIndex), *ActivateNode->FindPinChecked(TEXT("PlayerIndex")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_CameraTypeAsset), *ActivateNode->FindPinChecked(TEXT("CameraTypeAsset")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ContextName), *ActivateNode->FindPinChecked(TEXT("ContextName")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_TransitionOverride), *ActivateNode->FindPinChecked(TEXT("TransitionOverride")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ActivationParams), *ActivateNode->FindPinChecked(TEXT("ActivationParams")));
	TempBlockVarPin->MakeLinkTo(ActivateNode->FindPinChecked(TEXT("Parameters")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ReturnValue), *ActivateNode->GetReturnValuePin());

	FinalizeExpandedCallNode(CompilerContext, SourceGraph, ActivateNode, TempBlockVarPin, FirstSetterExec, LastSetterThen);
}

#undef LOCTEXT_NAMESPACE
