// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Tools/UAssetEditor.h"
#include "ComposableCameraTransitionTableEditor.generated.h"

class FBaseAssetToolkit;
class UComposableCameraTransitionTableDataAsset;

/**
 * UAssetEditor bridge for UComposableCameraTransitionTableDataAsset.
 * Spawns FComposableCameraTransitionTableEditorToolkit (2D Routing Matrix + Details).
 */
UCLASS(Transient, Experimental)
class COMPOSABLECAMERASYSTEMEDITOR_API UComposableCameraTransitionTableEditor : public UAssetEditor
{
	GENERATED_BODY()

public:
	void Initialize(TObjectPtr<UComposableCameraTransitionTableDataAsset> InTransitionTable);

	virtual void GetObjectsToEdit(TArray<UObject*>& InObjectsToEdit) override;
	virtual TSharedPtr<FBaseAssetToolkit> CreateToolkit() override;

private:
	UPROPERTY()
	TObjectPtr<UComposableCameraTransitionTableDataAsset> TransitionTable = nullptr;
};
