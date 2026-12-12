// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "Widgets/SCompoundWidget.h"

class SGridPanel;
class UComposableCameraTransitionTableDataAsset;
class UComposableCameraTypeAsset;

DECLARE_DELEGATE_OneParam(FOnComposableCameraTransitionRuleSelected, int32 /*EntryIndex*/);

/**
 * 2D visual routing matrix (`Source x Target`) and conflict diagnostic editor
 * for UComposableCameraTransitionTableDataAsset.
 *
 * - Evaluates every cell using UComposableCameraTransitionTableDataAsset::EvaluatePairDetailed
 *   (identical 4-tier endpoint scoring `2..8` + Exit/Enter/Cut fallbacks as runtime).
 * - Flags equal-score shadowed rules and missing-transition rules with amber `⚠` badges.
 * - Click an explicit-rule cell to select and highlight that rule; click an empty/fallback
 *   cell (or right-click any cell) to create `A -> B` or `A <-> B` rules inside FScopedTransaction.
 */
class COMPOSABLECAMERASYSTEMEDITOR_API SComposableCameraTransitionMatrix : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SComposableCameraTransitionMatrix) {}
		SLATE_ARGUMENT(UComposableCameraTransitionTableDataAsset*, TransitionTable)
		SLATE_EVENT(FOnComposableCameraTransitionRuleSelected, OnRuleSelected)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Rebuild camera list, re-evaluate all cells, and refresh diagnostics. */
	void RebuildMatrix();

	int32 GetSelectedEntryIndex() const { return SelectedEntryIndex; }
	void SetSelectedEntryIndex(int32 InEntryIndex);

#if WITH_DEV_AUTOMATION_TESTS
	int32 GetTotalConflictCellCountForTesting() const { return CachedConflictCellCount; }
	int32 GetTotalIncompleteRuleCountForTesting() const { return CachedIncompleteRuleCount; }
	int32 CreateRuleForPairForTesting(UComposableCameraTypeAsset* Source, UComposableCameraTypeAsset* Target, bool bBidirectional);
#endif

private:
	struct FCameraEndpointItem
	{
		/** Nullptr represents the `* Any` wildcard row/column. */
		TWeakObjectPtr<UComposableCameraTypeAsset> Asset;
		FString ShortName;
		FString FullPath;
		bool bIsAnyWildcard = false;
	};

	void GatherEndpoints(TArray<FCameraEndpointItem>& OutEndpoints) const;
	TSharedRef<SWidget> BuildCellWidget(const FCameraEndpointItem& RowSource, const FCameraEndpointItem& ColTarget);
	void OpenCellActionMenu(const FCameraEndpointItem& RowSource, const FCameraEndpointItem& ColTarget, const FComposableCameraTransitionPairEvaluation& Eval);
	int32 CreateNewRule(UComposableCameraTypeAsset* Source, bool bAnySource, UComposableCameraTypeAsset* Target, bool bAnyTarget, bool bBidirectional);
	void ToggleRuleBidirectional(int32 EntryIndex);
	void DeleteRule(int32 EntryIndex);

private:
	TWeakObjectPtr<UComposableCameraTransitionTableDataAsset> WeakTable;
	FOnComposableCameraTransitionRuleSelected OnRuleSelected;

	TSharedPtr<SGridPanel> MatrixGrid;
	FString CameraFilterText;
	bool bIncludeAllProjectCameraTypes = false;
	int32 SelectedEntryIndex = INDEX_NONE;

	FText DiagnosticSummaryText;
	bool bHasAnyDiagnosticWarning = false;
	int32 CachedConflictCellCount = 0;
	int32 CachedIncompleteRuleCount = 0;
};
