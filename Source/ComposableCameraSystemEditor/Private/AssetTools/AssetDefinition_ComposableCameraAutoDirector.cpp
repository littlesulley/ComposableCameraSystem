// Copyright 2026 Sulley. All Rights Reserved.

#include "AssetTools/AssetDefinition_ComposableCameraAutoDirector.h"

#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"

#define LOCTEXT_NAMESPACE "AssetDefinition_ComposableCameraAutoDirector"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetDefinition_ComposableCameraAutoDirector)

FText UAssetDefinition_ComposableCameraAutoDirector::GetAssetDisplayName() const
{
	return LOCTEXT("AssetDisplayName", "Camera Auto-Director");
}

FLinearColor UAssetDefinition_ComposableCameraAutoDirector::GetAssetColor() const
{
	// Emerald-cyan tint distinguishing Auto-Director rule assets in the Content Browser.
	return FLinearColor(FColor(45, 180, 145));
}

TSoftClassPtr<UObject> UAssetDefinition_ComposableCameraAutoDirector::GetAssetClass() const
{
	return UComposableCameraAutoDirectorDataAsset::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_ComposableCameraAutoDirector::GetAssetCategories() const
{
	static const auto Categories = { FAssetCategoryPath(FText::FromString(TEXT("Composable Camera System"))) };
	return Categories;
}

#undef LOCTEXT_NAMESPACE
