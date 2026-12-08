// Copyright 2026 Sulley. All Rights Reserved.

#include "AssetTools/AssetDefinition_ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraMeshProfile.h"

#define LOCTEXT_NAMESPACE "AssetDefinition_ComposableCameraMeshProfile"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetDefinition_ComposableCameraMeshProfile)

FText UAssetDefinition_ComposableCameraMeshProfile::GetAssetDisplayName() const
{
	return LOCTEXT("AssetDisplayName", "Camera Mesh Profile");
}

FLinearColor UAssetDefinition_ComposableCameraMeshProfile::GetAssetColor() const
{
	return FLinearColor(FColor(50, 165, 235));
}

TSoftClassPtr<UObject> UAssetDefinition_ComposableCameraMeshProfile::GetAssetClass() const
{
	return UComposableCameraMeshProfile::StaticClass();
}

TConstArrayView<FAssetCategoryPath> UAssetDefinition_ComposableCameraMeshProfile::GetAssetCategories() const
{
	static const auto Categories = { FAssetCategoryPath(FText::FromString("Composable Camera System")) };
	return Categories;
}

#undef LOCTEXT_NAMESPACE
