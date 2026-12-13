// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_AddWorldCameraPatch.h"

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

#define LOCTEXT_NAMESPACE "K2Node_AddWorldCameraPatch"

const FName UK2Node_AddWorldCameraPatch::PN_PatchAsset(TEXT("PatchAsset"));
const FName UK2Node_AddWorldCameraPatch::PN_Epicenter(TEXT("Epicenter"));
const FName UK2Node_AddWorldCameraPatch::PN_InnerRadius(TEXT("InnerRadius"));
const FName UK2Node_AddWorldCameraPatch::PN_OuterRadius(TEXT("OuterRadius"));
const FName UK2Node_AddWorldCameraPatch::PN_Falloff(TEXT("Falloff"));
const FName UK2Node_AddWorldCameraPatch::PN_bOrientTowardsEpicenter(TEXT("bOrientTowardsEpicenter"));
const FName UK2Node_AddWorldCameraPatch::PN_Params(TEXT("Params"));
const FName UK2Node_AddWorldCameraPatch::PN_ReturnValue(TEXT("ReturnValue"));
const FName UK2Node_AddWorldCameraPatch::PN_PatchHandles(TEXT("PatchHandles"));

void UK2Node_AddWorldCameraPatch::AllocateDefaultPins()
{
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraPatchTypeAsset::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_PatchAsset);
	}

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = TBaseStructure<FVector>::Get();
		UEdGraphPin* EpicenterPin = CreatePin(EGPD_Input, PinType, PN_Epicenter);
		EpicenterPin->DefaultValue = TEXT("0, 0, 0");
	}

	UEdGraphPin* InnerPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, PN_InnerRadius);
	InnerPin->DefaultValue = TEXT("100.0");

	UEdGraphPin* OuterPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, PN_OuterRadius);
	OuterPin->DefaultValue = TEXT("1000.0");

	UEdGraphPin* FalloffPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, PN_Falloff);
	FalloffPin->DefaultValue = TEXT("1.0");

	UEdGraphPin* OrientPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Boolean, PN_bOrientTowardsEpicenter);
	OrientPin->DefaultValue = TEXT("false");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = FComposableCameraPatchActivateParams::StaticStruct();
		CreatePin(EGPD_Input, PinType, PN_Params);
	}

	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Int, PN_ReturnValue);
	EnsurePatchOutputs();

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

void UK2Node_AddWorldCameraPatch::EnsurePatchOutputs()
{
	// Upgrade count-only nodes in place. Preserve the saved pin identity and its links.
	UEdGraphPin* CountPin = FindPin(PN_ReturnValue, EGPD_Output);
	if (!CountPin)
	{
		return;
	}
	CountPin->PinFriendlyName = LOCTEXT("AffectedPlayers", "Affected Players");
	CountPin->PinToolTip = LOCTEXT("AffectedPlayersTooltip", "Number of local players that received this patch.").ToString();
	if (!FindPin(PN_PatchHandles, EGPD_Output))
	{
		FEdGraphPinType HandleArray;
		HandleArray.PinCategory = UEdGraphSchema_K2::PC_Object;
		HandleArray.PinSubCategoryObject = UComposableCameraPatchHandle::StaticClass();
		HandleArray.ContainerType = EPinContainerType::Array;
		UEdGraphPin* Handles = CreatePin(EGPD_Output, HandleArray, PN_PatchHandles);
		Handles->PinToolTip = LOCTEXT("PatchHandlesTooltip",
			"One handle per affected player. Save this array for Expire World Camera Patch or pass one element to Expire Camera Patch.").ToString();
	}
}

FText UK2Node_AddWorldCameraPatch::GetTooltipText() const
{
	if (CachedPatchAsset)
	{
		return FText::Format(
			LOCTEXT("TooltipWithAsset", "Play Camera Patch '{0}' for local cameras in range. Distance to Epicenter is sampled each frame. At or beyond Outer Radius, shake strength is zero. Save Patch Handles to stop it with Expire World Camera Patch."),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("TooltipGeneric", "Play a world Camera Patch for local cameras in range. Distance to Epicenter is sampled each frame. At or beyond Outer Radius, shake strength is zero. Save Patch Handles to stop it with Expire World Camera Patch.");
}

FText UK2Node_AddWorldCameraPatch::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (CachedPatchAsset && (TitleType == ENodeTitleType::FullTitle || TitleType == ENodeTitleType::EditableTitle))
	{
		return FText::Format(
			LOCTEXT("NodeTitleWithAsset", "Add World Camera Patch\n{0}"),
			FText::FromString(CachedPatchAsset->GetName()));
	}
	return LOCTEXT("NodeTitleGeneric", "Add World Camera Patch");
}

FLinearColor UK2Node_AddWorldCameraPatch::GetNodeTitleColor() const
{
	return FLinearColor(FColor(224, 96, 32));
}

void UK2Node_AddWorldCameraPatch::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* NodeSpawner = UBlueprintNodeSpawner::Create(GetClass());
		NodeSpawner->DefaultMenuSignature.Category = GetMenuCategory();
		NodeSpawner->DefaultMenuSignature.MenuName = LOCTEXT("GenericMenuName", "Add World Camera Patch (Spatial Shake)");
		ActionRegistrar.AddBlueprintAction(ActionKey, NodeSpawner);
	}
}

FText UK2Node_AddWorldCameraPatch::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Patch");
}

void UK2Node_AddWorldCameraPatch::PinDefaultValueChanged(UEdGraphPin* Pin)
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

void UK2Node_AddWorldCameraPatch::PinConnectionListChanged(UEdGraphPin* Pin)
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

void UK2Node_AddWorldCameraPatch::OnPatchAssetChanged()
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

UComposableCameraTypeAsset* UK2Node_AddWorldCameraPatch::GetParameterSourceAsset() const
{
	return CachedPatchAsset.Get();
}

void UK2Node_AddWorldCameraPatch::RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins)
{
	CachedPatchAsset = RecoverAssetFromObjectPin<UComposableCameraPatchTypeAsset>(OldPins, PN_PatchAsset, /*bSkipIfLinked=*/true);
}

void UK2Node_AddWorldCameraPatch::GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const
{
	OutFixedInputNames.Append({
		UEdGraphSchema_K2::PN_Execute,
		ComposableCameraK2ParameterPins::PN_WorldContextObject,
		PN_PatchAsset,
		PN_Epicenter,
		PN_InnerRadius,
		PN_OuterRadius,
		PN_Falloff,
		PN_bOrientTowardsEpicenter,
		PN_Params
	});
}

void UK2Node_AddWorldCameraPatch::OnPrePostLoadParameterSetup()
{
	EnsurePatchOutputs();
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

FText UK2Node_AddWorldCameraPatch::GetContextMenuSectionLabel() const
{
	return LOCTEXT("OverridesSectionLabel", "Composable World Camera Patch");
}

FText UK2Node_AddWorldCameraPatch::GetAssetKindDisplayName() const
{
	return LOCTEXT("AssetKindDisplayName", "Patch Type Asset");
}

void UK2Node_AddWorldCameraPatch::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	if (!CachedPatchAsset && DynamicParameterPinNames.Num() > 0)
	{
		CompilerContext.MessageLog.Error(
			*LOCTEXT("ErrorNoAsset",
				"AddWorldCameraPatch node @@ has dynamic parameter pins but no Patch Type Asset assigned.").ToString(),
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
	UEdGraphPin* HandlesPin = FindPin(PN_PatchHandles, EGPD_Output);
	const bool bCollectHandles = HandlesPin && !HandlesPin->LinkedTo.IsEmpty();
	const FName FunctionName = bCollectHandles
		? GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddWorldCameraPatchAndGetHandles)
		: GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddWorldCameraPatch);
	CallNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(FunctionName));
	CallNode->AllocateDefaultPins();

	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, CallNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PatchAsset), *CallNode->FindPinChecked(TEXT("PatchAsset")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_Epicenter), *CallNode->FindPinChecked(TEXT("Epicenter")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_InnerRadius), *CallNode->FindPinChecked(TEXT("InnerRadius")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_OuterRadius), *CallNode->FindPinChecked(TEXT("OuterRadius")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_Falloff), *CallNode->FindPinChecked(TEXT("Falloff")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_bOrientTowardsEpicenter), *CallNode->FindPinChecked(TEXT("bOrientTowardsEpicenter")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_Params), *CallNode->FindPinChecked(TEXT("Params")));
	TempBlockVarPin->MakeLinkTo(CallNode->FindPinChecked(TEXT("Parameters")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ReturnValue, EGPD_Output), *CallNode->GetReturnValuePin());
	if (bCollectHandles)
	{
		CompilerContext.MovePinLinksToIntermediate(*HandlesPin, *CallNode->FindPinChecked(PN_PatchHandles, EGPD_Output));
	}

	FinalizeExpandedCallNode(CompilerContext, SourceGraph, CallNode, TempBlockVarPin, FirstSetterExec, LastSetterThen);
}

#undef LOCTEXT_NAMESPACE
