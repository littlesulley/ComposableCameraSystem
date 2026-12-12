// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_AddCameraPatch.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CallFunction.h"
#include "KismetCompiler.h"

#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_AddCameraPatch"

const FName UK2Node_AddCameraPatch::PN_PlayerIndex(TEXT("PlayerIndex"));
const FName UK2Node_AddCameraPatch::PN_PatchAsset(TEXT("PatchAsset"));
const FName UK2Node_AddCameraPatch::PN_ContextName(TEXT("ContextName"));
const FName UK2Node_AddCameraPatch::PN_Params(TEXT("Params"));
const FName UK2Node_AddCameraPatch::PN_ReturnValue(TEXT("ReturnValue"));

void UK2Node_AddCameraPatch::AllocateDefaultPins()
{
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	UEdGraphPin* PlayerIndexPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Int, PN_PlayerIndex);
	PlayerIndexPin->DefaultValue = TEXT("0");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraPatchTypeAsset::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_PatchAsset);
	}

	UEdGraphPin* ContextPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Name, PN_ContextName);
	ContextPin->DefaultValue = TEXT("None");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = FComposableCameraPatchActivateParams::StaticStruct();
		CreatePin(EGPD_Input, PinType, PN_Params);
	}

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraPatchHandle::StaticClass();
		CreatePin(EGPD_Output, PinType, PN_ReturnValue);
	}

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

FText UK2Node_AddCameraPatch::GetTooltipText() const
{
	if (CachedPatchAsset)
	{
		return FText::Format(
			LOCTEXT("TooltipWithAsset", "Add Camera Patch from asset '{0}' with exposed parameters."),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("TooltipGeneric", "Add a Camera Patch from a Patch Type Asset with typed parameter pins.");
}

FText UK2Node_AddCameraPatch::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (CachedPatchAsset && (TitleType == ENodeTitleType::FullTitle || TitleType == ENodeTitleType::EditableTitle))
	{
		return FText::Format(
			LOCTEXT("NodeTitleWithAsset", "Add Camera Patch\n{0}"),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("NodeTitleGeneric", "Add Camera Patch");
}

FLinearColor UK2Node_AddCameraPatch::GetNodeTitleColor() const
{
	return FLinearColor(FColor(224, 128, 32));
}

void UK2Node_AddCameraPatch::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* NodeSpawner = UBlueprintNodeSpawner::Create(GetClass());
		NodeSpawner->DefaultMenuSignature.Category = GetMenuCategory();
		NodeSpawner->DefaultMenuSignature.MenuName = LOCTEXT("GenericMenuName", "Add Camera Patch");
		ActionRegistrar.AddBlueprintAction(ActionKey, NodeSpawner);
	}
}

FText UK2Node_AddCameraPatch::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Patch");
}

void UK2Node_AddCameraPatch::PinDefaultValueChanged(UEdGraphPin* Pin)
{
	Super::PinDefaultValueChanged(Pin);

	if (bIsReconstructing)
	{
		return;
	}

	if (Pin && Pin->PinName == PN_PatchAsset)
	{
		OnPatchAssetChanged();
	}
}

void UK2Node_AddCameraPatch::PinConnectionListChanged(UEdGraphPin* Pin)
{
	Super::PinConnectionListChanged(Pin);

	if (bIsReconstructing)
	{
		return;
	}

	if (Pin && Pin->PinName == PN_PatchAsset)
	{
		if (!Pin->LinkedTo.IsEmpty())
		{
			if (CachedPatchAsset != nullptr || UserOverrideNames.Num() > 0 || DynamicParameterPinNames.Num() > 0)
			{
				CachedPatchAsset = nullptr;
				PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/true);
			}
		}
		else
		{
			OnPatchAssetChanged();
		}
	}
}

void UK2Node_AddCameraPatch::OnPatchAssetChanged()
{
	UEdGraphPin* AssetPin = FindPin(PN_PatchAsset);
	UComposableCameraPatchTypeAsset* NewAsset = (AssetPin && AssetPin->LinkedTo.IsEmpty() && AssetPin->DefaultObject)
		? Cast<UComposableCameraPatchTypeAsset>(AssetPin->DefaultObject)
		: nullptr;

	if (NewAsset != CachedPatchAsset)
	{
		CachedPatchAsset = NewAsset;
		PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/true);
	}
}

UComposableCameraTypeAsset* UK2Node_AddCameraPatch::GetParameterSourceAsset() const
{
	return CachedPatchAsset.Get();
}

void UK2Node_AddCameraPatch::RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins)
{
	CachedPatchAsset = RecoverAssetFromObjectPin<UComposableCameraPatchTypeAsset>(OldPins, PN_PatchAsset, /*bSkipIfLinked=*/true);
}

void UK2Node_AddCameraPatch::GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const
{
	OutFixedInputNames.Append({
		UEdGraphSchema_K2::PN_Execute,
		ComposableCameraK2ParameterPins::PN_WorldContextObject,
		PN_PlayerIndex,
		PN_PatchAsset,
		PN_ContextName,
		PN_Params
	});
}

void UK2Node_AddCameraPatch::OnPrePostLoadParameterSetup()
{
	if (const UEdGraphPin* AssetPin = FindPin(PN_PatchAsset))
	{
		if (!AssetPin->LinkedTo.IsEmpty())
		{
			CachedPatchAsset = nullptr;
		}
	}
	if (!CachedPatchAsset)
	{
		RecoverParameterSourceAssetFromOldPins(Pins);
	}
	EnsureSourceAssetPreloaded(CachedPatchAsset);
}

FText UK2Node_AddCameraPatch::GetContextMenuSectionLabel() const
{
	return LOCTEXT("OverridesSectionLabel", "Composable Camera Patch");
}

FText UK2Node_AddCameraPatch::GetAssetKindDisplayName() const
{
	return LOCTEXT("AssetKindDisplayName", "Patch Type Asset");
}

void UK2Node_AddCameraPatch::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	if (!CachedPatchAsset && DynamicParameterPinNames.Num() > 0)
	{
		CompilerContext.MessageLog.Error(
			*LOCTEXT("ErrorNoAsset",
				"AddCameraPatch node @@ has dynamic parameter pins but no Patch Type Asset assigned.").ToString(),
			this);
		BreakAllNodeLinks();
		return;
	}

	UEdGraphPin* TempBlockVarPin = nullptr;
	UEdGraphPin* FirstSetterExec = nullptr;
	UEdGraphPin* LastSetterThen = nullptr;
	ExpandParameterBlockSetters(CompilerContext, SourceGraph, TempBlockVarPin, FirstSetterExec, LastSetterThen);

	Super::ExpandNode(CompilerContext, SourceGraph);

	UK2Node_CallFunction* AddPatchNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	AddPatchNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddCameraPatch)));
	AddPatchNode->AllocateDefaultPins();

	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, AddPatchNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlayerIndex), *AddPatchNode->FindPinChecked(TEXT("PlayerIndex")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PatchAsset), *AddPatchNode->FindPinChecked(TEXT("PatchAsset")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ContextName), *AddPatchNode->FindPinChecked(TEXT("ContextName")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_Params), *AddPatchNode->FindPinChecked(TEXT("Params")));
	TempBlockVarPin->MakeLinkTo(AddPatchNode->FindPinChecked(TEXT("Parameters")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ReturnValue), *AddPatchNode->GetReturnValuePin());

	FinalizeExpandedCallNode(CompilerContext, SourceGraph, AddPatchNode, TempBlockVarPin, FirstSetterExec, LastSetterThen);
}

#undef LOCTEXT_NAMESPACE
