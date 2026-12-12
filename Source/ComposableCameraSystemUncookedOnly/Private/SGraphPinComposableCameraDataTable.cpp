// Copyright 2026 Sulley. All Rights Reserved.

#include "SGraphPinComposableCameraDataTable.h"

#include "AssetRegistry/AssetData.h"
#include "ComposableCameraK2ParameterPins.h"
#include "ContentBrowserModule.h"
#include "Engine/DataTable.h"
#include "IContentBrowserSingleton.h"
#include "Misc/PackageName.h"
#include "Modules/ModuleManager.h"
#include "UObject/Class.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Layout/SBox.h"

#include "K2Node_ActivateComposableCameraFromDataTable.h"

namespace ComposableCameraDataTablePin
{
	// Asset-registry tag names used across UE versions to record a
	// DataTable's row struct. We check all of them to stay robust across
	// engine changes: "RowStructurePath" holds a full soft-object path
	// (newer), and "RowStructure" has historically held either the full
	// path name or just the struct's short name depending on version.
	static const FName RowStructurePathTag(TEXT("RowStructurePath"));
	static const FName RowStructureTag(TEXT("RowStructure"));

	/** Return true if the tag value refers to the required struct. */
	static bool DoesTagValueMatchStruct(const FString& TagValue, const UScriptStruct* RequiredStruct)
	{
		if (TagValue.IsEmpty() || RequiredStruct == nullptr)
		{
			return false;
		}

		// Full path name comparison - the most common modern form.
		const FString RequiredPath = RequiredStruct->GetStructPathName().ToString();
		if (TagValue == RequiredPath)
		{
			return true;
		}

		// Short-name comparison - the legacy form.
		const FString RequiredShortName = RequiredStruct->GetName();
		if (TagValue == RequiredShortName)
		{
			return true;
		}

		// Path-like tag whose object name portion matches. Handles any
		// stray variation like "/Script/Foo.Bar" where Bar is the short
		// name but the tag happens to contain the full path.
		int32 DotIdx = INDEX_NONE;
		if (TagValue.FindLastChar(TEXT('.'), DotIdx))
		{
			const FString TagObjectName = TagValue.Mid(DotIdx + 1);
			if (TagObjectName == RequiredShortName)
			{
				return true;
			}
		}

		return false;
	}

	/** Resolve a RowStructure/RowStructurePath tag to an already-loaded UScriptStruct without triggering any disk load. */
	static const UScriptStruct* ResolveStructFromTagInMemory(const FString& TagValue)
	{
		FString CleanTag = TagValue.TrimStartAndEnd();
		CleanTag.TrimQuotesInline();
		CleanTag = FPackageName::ExportTextPathToObjectPath(CleanTag);
		CleanTag.TrimQuotesInline();
		if (CleanTag.Len() >= 2 && CleanTag[0] == TEXT('\'') && CleanTag[CleanTag.Len() - 1] == TEXT('\''))
		{
			CleanTag.MidInline(1, CleanTag.Len() - 2);
		}
		if (CleanTag.IsEmpty() || CleanTag.Equals(TEXT("None"), ESearchCase::IgnoreCase))
		{
			return nullptr;
		}

		if (const UScriptStruct* DirectStruct = FindObject<UScriptStruct>(nullptr, *CleanTag))
		{
			return DirectStruct;
		}
		if (FPackageName::IsValidObjectPath(CleanTag))
		{
			if (const UScriptStruct* ResolvedStruct = Cast<UScriptStruct>(FSoftObjectPath(CleanTag).ResolveObject()))
			{
				return ResolvedStruct;
			}
		}
		return FindFirstObjectSafe<UScriptStruct>(*CleanTag);
	}
}

namespace ComposableCameraK2ParameterPins
{
	bool ShouldFilterDataTableAsset(const FAssetData& AssetData, const UScriptStruct* RequiredStruct)
	{
		// Fast-reject anything that's not a DataTable.
		if (!AssetData.IsInstanceOf(UDataTable::StaticClass()))
		{
			return true;
		}

		if (!RequiredStruct)
		{
			return false;
		}

		// Fast path: AssetRegistry tag comparison + in-memory UScriptStruct lookup (zero disk loads
		// for all known unrelated or derived row structs).
		auto TryFilterByTag = [&AssetData, RequiredStruct](FName TagName, bool& OutShouldFilter) -> bool
		{
			FString TagValue;
			if (!AssetData.GetTagValue(TagName, TagValue) || TagValue.IsEmpty())
			{
				return false;
			}
			if (ComposableCameraDataTablePin::DoesTagValueMatchStruct(TagValue, RequiredStruct))
			{
				OutShouldFilter = false;
				return true;
			}
			if (const UScriptStruct* FoundStruct = ComposableCameraDataTablePin::ResolveStructFromTagInMemory(TagValue))
			{
				OutShouldFilter = !FoundStruct->IsChildOf(RequiredStruct);
				return true;
			}
			return false;
		};

		bool bShouldFilterByTag = true;
		if (TryFilterByTag(ComposableCameraDataTablePin::RowStructurePathTag, bShouldFilterByTag)
			|| TryFilterByTag(ComposableCameraDataTablePin::RowStructureTag, bShouldFilterByTag))
		{
			return bShouldFilterByTag;
		}

		// Fallback when tags are missing or reference an unloaded struct: check already-loaded
		// DataTable first, and only sync-load when CanSynchronouslyLoadAsset() permits.
		const UDataTable* DataTable = Cast<UDataTable>(AssetData.FastGetAsset(/*bLoad=*/false));
		if (!DataTable && CanSynchronouslyLoadAsset())
		{
			DataTable = Cast<UDataTable>(AssetData.GetAsset());
		}
		if (DataTable)
		{
			const UScriptStruct* RowStruct = DataTable->GetRowStruct();
			if (RowStruct && RowStruct->IsChildOf(RequiredStruct))
			{
				return false;
			}
		}

		return true;
	}
}

void SGraphPinComposableCameraDataTable::Construct(const FArguments& InArgs, UEdGraphPin* InGraphPinObj)
{
	SGraphPinObject::Construct(SGraphPinObject::FArguments(), InGraphPinObj);
}

TSharedRef<SWidget> SGraphPinComposableCameraDataTable::GenerateAssetPicker()
{
	// Build our own FAssetPickerConfig so we can install a custom
	// OnShouldFilterAsset delegate. The base class's OnShouldFilterAsset
	// is non-virtual, so overriding it from a subclass doesn't change
	// the filter that its own GenerateAssetPicker installs - we have to
	// replace the whole thing.
	FAssetPickerConfig AssetPickerConfig;

	// Only list DataTables (and subclasses) from the content browser.
	AssetPickerConfig.Filter.ClassPaths.Add(UDataTable::StaticClass()->GetClassPathName());
	AssetPickerConfig.Filter.bRecursiveClasses = true;

	AssetPickerConfig.bAllowNullSelection = true;
	AssetPickerConfig.bFocusSearchBoxWhenOpened = true;
	AssetPickerConfig.bAllowDragging = false;
	AssetPickerConfig.InitialAssetViewType = EAssetViewType::List;
	AssetPickerConfig.SelectionMode = ESelectionMode::Single;
	AssetPickerConfig.SaveSettingsName = TEXT("SGraphPinComposableCameraDataTable");

	AssetPickerConfig.OnShouldFilterAsset = FOnShouldFilterAsset::CreateSP(this, &SGraphPinComposableCameraDataTable::ShouldFilterDataTable);
	AssetPickerConfig.OnAssetSelected = FOnAssetSelected::CreateSP(this, &SGraphPinComposableCameraDataTable::HandleAssetSelected);
	AssetPickerConfig.OnAssetEnterPressed = FOnAssetEnterPressed::CreateSP(this, &SGraphPinComposableCameraDataTable::HandleAssetEnterPressed);

	FContentBrowserModule& ContentBrowserModule =
		FModuleManager::LoadModuleChecked<FContentBrowserModule>(TEXT("ContentBrowser"));

	// Dimensions match what SGraphPinObject uses for its default picker so
	// the combo layout doesn't shift when the custom picker appears.
	return SNew(SBox)
		.HeightOverride(300.f)
		.WidthOverride(300.f)
		[ContentBrowserModule.Get().CreateAssetPicker(AssetPickerConfig)];
}

void SGraphPinComposableCameraDataTable::HandleAssetSelected(const FAssetData& AssetData)
{
	// Forward to the base's virtual so the canonical pin write + combo
	// close path runs unchanged. Called through the derived pointer so
	// if the base is virtual we still land on the base implementation
	// (we don't override it); if a future engine version makes it
	// non-virtual we still reach it via the explicit scope qualifier.
	SGraphPinObject::OnAssetSelectedFromPicker(AssetData);
}

void SGraphPinComposableCameraDataTable::HandleAssetEnterPressed(const TArray<FAssetData>& InSelectedAssets)
{
	SGraphPinObject::OnAssetEnterPressedInPicker(InSelectedAssets);
}

bool SGraphPinComposableCameraDataTable::ShouldFilterDataTable(const FAssetData& AssetData) const
{
	return ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(
		AssetData,
		UK2Node_ActivateComposableCameraFromDataTable::GetRequiredRowStruct());
}
