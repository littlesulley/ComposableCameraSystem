// Copyright 2026 Sulley. All Rights Reserved.

#include "AssetTools/AssetDefinition_ComposableCameraTransitionTable.h"
#include "ComposableCameraSystemEditorModule.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "Modules/ModuleManager.h"

#define LOCTEXT_NAMESPACE "AssetDefinition_ComposableCameraTransitionTable"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetDefinition_ComposableCameraTransitionTable)

FText UAssetDefinition_ComposableCameraTransitionTable::GetAssetDisplayName() const
{
	return LOCTEXT("AssetDisplayName", "Camera Transition Table");
}

FLinearColor UAssetDefinition_ComposableCameraTransitionTable::GetAssetColor() const
{
	// Orange to distinguish from the teal camera type assets.
	return FLinearColor(FColor(200, 120, 40));
}

TSoftClassPtr<UObject> UAssetDefinition_ComposableCameraTransitionTable::GetAssetClass() const
{
	return UComposableCameraTransitionTableDataAsset::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_ComposableCameraTransitionTable::GetAssetCategories() const
{
	static const auto Categories = { FAssetCategoryPath(FText::FromString("Composable Camera System")) };
	return Categories;
}

FAssetOpenSupport UAssetDefinition_ComposableCameraTransitionTable::GetAssetOpenSupport(
	const FAssetOpenSupportArgs& OpenSupportArgs) const
{
	return FAssetOpenSupport(
		OpenSupportArgs.OpenMethod,
		OpenSupportArgs.OpenMethod == EAssetOpenMethod::Edit,
		EToolkitMode::Standalone);
}

EAssetCommandResult UAssetDefinition_ComposableCameraTransitionTable::OpenAssets(const FAssetOpenArgs& OpenArgs) const
{
	FComposableCameraSystemEditorModule& EditorModule =
		FModuleManager::LoadModuleChecked<FComposableCameraSystemEditorModule>("ComposableCameraSystemEditor");
	for (UComposableCameraTransitionTableDataAsset* Table : OpenArgs.LoadObjects<UComposableCameraTransitionTableDataAsset>())
	{
		EditorModule.CreateComposableCameraTransitionTableEditor(OpenArgs.GetToolkitMode(), OpenArgs.ToolkitHost, Table);
	}
	return EAssetCommandResult::Handled;
}

#undef LOCTEXT_NAMESPACE
