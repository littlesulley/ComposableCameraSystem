// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_RequestCameraPatchThisFrame.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CallFunction.h"
#include "KismetCompiler.h"

#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_RequestCameraPatchThisFrame"

const FName UK2Node_RequestCameraPatchThisFrame::PN_PlayerIndex(TEXT("PlayerIndex"));
const FName UK2Node_RequestCameraPatchThisFrame::PN_PatchAsset(TEXT("PatchAsset"));
const FName UK2Node_RequestCameraPatchThisFrame::PN_ContextName(TEXT("ContextName"));
const FName UK2Node_RequestCameraPatchThisFrame::PN_bGlobalPatch(TEXT("bGlobalPatch"));
const FName UK2Node_RequestCameraPatchThisFrame::PN_Params(TEXT("Params"));

void UK2Node_RequestCameraPatchThisFrame::AllocateDefaultPins()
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

	UEdGraphPin* GlobalPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, PN_bGlobalPatch);
	GlobalPin->DefaultValue = TEXT("true");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = FComposableCameraPatchActivateParams::StaticStruct();
		CreatePin(EGPD_Input, PinType, PN_Params);
	}

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

FText UK2Node_RequestCameraPatchThisFrame::GetTooltipText() const
{
	if (CachedPatchAsset)
	{
		return FText::Format(
			LOCTEXT("TooltipWithAsset", "Request continuous Camera Patch '{0}' this frame (fades out automatically when polling stops)."),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("TooltipGeneric", "Request a continuous Camera Patch this frame (auto-exits when no longer called each frame; zero handle management).");
}

FText UK2Node_RequestCameraPatchThisFrame::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (CachedPatchAsset && (TitleType == ENodeTitleType::FullTitle || TitleType == ENodeTitleType::EditableTitle))
	{
		return FText::Format(
			LOCTEXT("NodeTitleWithAsset", "Request Camera Patch This Frame\n{0}"),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("NodeTitleGeneric", "Request Camera Patch This Frame");
}

FLinearColor UK2Node_RequestCameraPatchThisFrame::GetNodeTitleColor() const
{
	return FLinearColor(FColor(224, 128, 32));
}

void UK2Node_RequestCameraPatchThisFrame::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* NodeSpawner = UBlueprintNodeSpawner::Create(GetClass());
		NodeSpawner->DefaultMenuSignature.Category = GetMenuCategory();
		NodeSpawner->DefaultMenuSignature.MenuName = LOCTEXT("GenericMenuName", "Request Camera Patch This Frame");
		ActionRegistrar.AddBlueprintAction(ActionKey, NodeSpawner);
	}
}

FText UK2Node_RequestCameraPatchThisFrame::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Patch");
}

void UK2Node_RequestCameraPatchThisFrame::PinDefaultValueChanged(UEdGraphPin* Pin)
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

void UK2Node_RequestCameraPatchThisFrame::PinConnectionListChanged(UEdGraphPin* Pin)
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

void UK2Node_RequestCameraPatchThisFrame::OnPatchAssetChanged()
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

UComposableCameraTypeAsset* UK2Node_RequestCameraPatchThisFrame::GetParameterSourceAsset() const
{
	return CachedPatchAsset.Get();
}

void UK2Node_RequestCameraPatchThisFrame::RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins)
{
	CachedPatchAsset = RecoverAssetFromObjectPin<UComposableCameraPatchTypeAsset>(OldPins, PN_PatchAsset, /*bSkipIfLinked=*/true);
}

void UK2Node_RequestCameraPatchThisFrame::GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const
{
	OutFixedInputNames.Append({
		UEdGraphSchema_K2::PN_Execute,
		ComposableCameraK2ParameterPins::PN_WorldContextObject,
		PN_PlayerIndex,
		PN_PatchAsset,
		PN_ContextName,
		PN_bGlobalPatch,
		PN_Params
	});
}

void UK2Node_RequestCameraPatchThisFrame::OnPrePostLoadParameterSetup()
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

FText UK2Node_RequestCameraPatchThisFrame::GetContextMenuSectionLabel() const
{
	return LOCTEXT("OverridesSectionLabel", "Composable Camera Patch");
}

FText UK2Node_RequestCameraPatchThisFrame::GetAssetKindDisplayName() const
{
	return LOCTEXT("AssetKindDisplayName", "Patch Type Asset");
}

void UK2Node_RequestCameraPatchThisFrame::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	if (!CachedPatchAsset && DynamicParameterPinNames.Num() > 0)
	{
		CompilerContext.MessageLog.Error(
			*LOCTEXT("ErrorNoAsset",
				"RequestCameraPatchThisFrame node @@ has dynamic parameter pins but no Patch Type Asset assigned.").ToString(),
			this);
		BreakAllNodeLinks();
		return;
	}

	UEdGraphPin* TempBlockVarPin = nullptr;
	UEdGraphPin* FirstSetterExec = nullptr;
	UEdGraphPin* LastSetterThen = nullptr;
	ExpandParameterBlockSetters(CompilerContext, SourceGraph, TempBlockVarPin, FirstSetterExec, LastSetterThen);

	Super::ExpandNode(CompilerContext, SourceGraph);

	UK2Node_CallFunction* CallNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	CallNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, RequestCameraPatchThisFrame)));
	CallNode->AllocateDefaultPins();

	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, CallNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlayerIndex), *CallNode->FindPinChecked(TEXT("PlayerIndex")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PatchAsset), *CallNode->FindPinChecked(TEXT("PatchAsset")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ContextName), *CallNode->FindPinChecked(TEXT("ContextName")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_bGlobalPatch), *CallNode->FindPinChecked(TEXT("bGlobalPatch")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_Params), *CallNode->FindPinChecked(TEXT("Params")));
	TempBlockVarPin->MakeLinkTo(CallNode->FindPinChecked(TEXT("Parameters")));

	FinalizeExpandedCallNode(CompilerContext, SourceGraph, CallNode, TempBlockVarPin, FirstSetterExec, LastSetterThen);
}

#undef LOCTEXT_NAMESPACE
