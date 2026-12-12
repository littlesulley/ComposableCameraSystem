// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "EditorUndoClient.h"
#include "Tools/BaseAssetToolkit.h"

class IDetailsView;
class SComposableCameraTransitionMatrix;
class UAssetEditor;
class UComposableCameraTransitionTableDataAsset;
struct FPropertyChangedEvent;

/**
 * Custom asset editor toolkit for UComposableCameraTransitionTableDataAsset.
 *
 * Left/Center: SComposableCameraTransitionMatrix (2D Source x Target routing matrix & conflict detector).
 * Right:       IDetailsView (full rule list, FGameplayTagQuery wildcards, inline transition properties)
 *              with a focused-rule header bar synced to matrix cell clicks.
 */
class COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraTransitionTableEditorToolkit
	: public FBaseAssetToolkit
	, public FEditorUndoClient
{
public:
	explicit FComposableCameraTransitionTableEditorToolkit(UAssetEditor* InAssetEditor);
	virtual ~FComposableCameraTransitionTableEditorToolkit() override;

	void SetTransitionTable(UComposableCameraTransitionTableDataAsset* InTable);

protected:
	virtual void RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager) override;
	virtual void CreateWidgets() override;
	virtual void PostInitAssetEditor() override;

	virtual FText GetBaseToolkitName() const override;
	virtual FName GetToolkitFName() const override;
	virtual FString GetWorldCentricTabPrefix() const override;
	virtual FLinearColor GetWorldCentricTabColorScale() const override;

	virtual void PostUndo(bool bSuccess) override;
	virtual void PostRedo(bool bSuccess) override;

private:
	TSharedRef<SDockTab> SpawnTab_Matrix(const FSpawnTabArgs& Args);
	TSharedRef<SDockTab> SpawnTab_Details(const FSpawnTabArgs& Args);

	void OnDetailsPropertyChanged(const FPropertyChangedEvent& Event);
	void OnMatrixRuleSelected(int32 EntryIndex);

private:
	TWeakObjectPtr<UComposableCameraTransitionTableDataAsset> TransitionTable;
	TSharedPtr<SComposableCameraTransitionMatrix> MatrixWidget;
	TSharedPtr<IDetailsView> TableDetailsView;
	FDelegateHandle DetailsChangedHandle;
	int32 FocusedRuleIndex = INDEX_NONE;

	static const FName MatrixTabId;
	static const FName DetailsTabId;
};
