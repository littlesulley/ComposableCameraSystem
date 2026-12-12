// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"

class SSearchBox;
class UComposableCameraNodeGraph;
class UComposableCameraTypeAsset;
class UEdGraphNode;

/** Classification of an item matched by Find in Graph (`Ctrl+F`). */
enum class EComposableCameraGraphSearchMatchKind : uint8
{
	CategoryHeader,
	Node,
	Pin,
	ExposedParameter,
	Variable,
	CommentOrReroute
};

/** Single tree node in SComposableCameraFindInGraph's results hierarchy. */
struct COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraGraphSearchResult
{
	EComposableCameraGraphSearchMatchKind Kind = EComposableCameraGraphSearchMatchKind::Node;
	FText Title;
	FText Subtitle;
	FText BadgeText;
	FLinearColor BadgeColor = FLinearColor(0.25f, 0.25f, 0.28f, 1.0f);
	TWeakObjectPtr<UEdGraphNode> TargetNode;
	bool bFocusTypeAssetDetails = false;
	TArray<TSharedPtr<FComposableCameraGraphSearchResult>> Children;
};

DECLARE_DELEGATE_OneParam(FOnComposableCameraJumpToGraphNode, UEdGraphNode* /*TargetNode*/);
DECLARE_DELEGATE(FOnComposableCameraFocusTypeAssetRoot);
DECLARE_DELEGATE(FOnComposableCameraDismissFindInGraph);

/**
 * Dockable `Ctrl+F` Find Results widget for the Composable Camera Type Asset Editor.
 *
 * Searches across:
 *   1. Camera & Compute Nodes (display title, C++/BP class name, PaletteCategory, comments, "muted"/"error" tokens)
 *   2. Pins & Per-Instance Default Overrides (pin name, type/struct/enum name, override string, exposed param mapping)
 *   3. Exposed Parameters, Internal Variables & Exposed Variables (asset definitions + Get/Set variable graph nodes)
 *   4. Canvas Comments & Reroute Knots
 */
class COMPOSABLECAMERASYSTEMEDITOR_API SComposableCameraFindInGraph : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SComposableCameraFindInGraph) {}
		SLATE_ARGUMENT(UComposableCameraTypeAsset*, TypeAsset)
		SLATE_ARGUMENT(UComposableCameraNodeGraph*, NodeGraph)
		SLATE_EVENT(FOnComposableCameraJumpToGraphNode, OnJumpToNode)
		SLATE_EVENT(FOnComposableCameraFocusTypeAssetRoot, OnFocusTypeAssetRoot)
		SLATE_EVENT(FOnComposableCameraDismissFindInGraph, OnDismissSearch)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Focus the search box and select existing query text (invoked on Ctrl+F). */
	void FocusSearchBox();

	/** Re-bind graph/asset pointers if the editor rebuilt its transient graph. */
	void SetSearchTargets(UComposableCameraTypeAsset* InTypeAsset, UComposableCameraNodeGraph* InNodeGraph);

	/** Re-run the active query against current graph state. */
	void RefreshSearchResults();

#if WITH_DEV_AUTOMATION_TESTS
	/** Headless test entry point returning flat leaf match count for Query. */
	int32 ExecuteSearchForTesting(const FString& Query, TArray<TSharedPtr<FComposableCameraGraphSearchResult>>* OutLeafMatches = nullptr);
#endif

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

private:
	void OnSearchTextChanged(const FText& InFilterText);
	void OnSearchTextCommitted(const FText& InFilterText, ETextCommit::Type CommitInfo);
	void RebuildResults(const FString& RawQuery);
	void ActivateSearchResult(const TSharedPtr<FComposableCameraGraphSearchResult>& Item);

	TSharedRef<ITableRow> OnGenerateRow(
		TSharedPtr<FComposableCameraGraphSearchResult> InItem,
		const TSharedRef<STableViewBase>& OwnerTable);
	void OnGetChildren(
		TSharedPtr<FComposableCameraGraphSearchResult> InItem,
		TArray<TSharedPtr<FComposableCameraGraphSearchResult>>& OutChildren);
	void OnTreeSelectionChanged(
		TSharedPtr<FComposableCameraGraphSearchResult> Item,
		ESelectInfo::Type SelectInfo);
	void OnTreeMouseButtonDoubleClick(TSharedPtr<FComposableCameraGraphSearchResult> Item);

private:
	TWeakObjectPtr<UComposableCameraTypeAsset> WeakTypeAsset;
	TWeakObjectPtr<UComposableCameraNodeGraph> WeakNodeGraph;

	FOnComposableCameraJumpToGraphNode OnJumpToNode;
	FOnComposableCameraFocusTypeAssetRoot OnFocusTypeAssetRoot;
	FOnComposableCameraDismissFindInGraph OnDismissSearch;

	TSharedPtr<SSearchBox> SearchBox;
	TSharedPtr<STreeView<TSharedPtr<FComposableCameraGraphSearchResult>>> TreeView;

	FText CurrentSearchText;
	FText HighlightText;
	FText SummaryStatusText;

	TArray<TSharedPtr<FComposableCameraGraphSearchResult>> RootItems;
	int32 TotalLeafMatchCount = 0;
};
