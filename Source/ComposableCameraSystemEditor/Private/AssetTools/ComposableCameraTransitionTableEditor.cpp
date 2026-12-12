// Copyright 2026 Sulley. All Rights Reserved.

#include "AssetTools/ComposableCameraTransitionTableEditor.h"

#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "Toolkits/ComposableCameraTransitionTableEditorToolkit.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraTransitionTableEditor)

void UComposableCameraTransitionTableEditor::Initialize(TObjectPtr<UComposableCameraTransitionTableDataAsset> InTransitionTable)
{
	TransitionTable = InTransitionTable;
	Super::Initialize();
}

void UComposableCameraTransitionTableEditor::GetObjectsToEdit(TArray<UObject*>& InObjectsToEdit)
{
	if (TransitionTable)
	{
		InObjectsToEdit.Add(TransitionTable.Get());
	}
}

TSharedPtr<FBaseAssetToolkit> UComposableCameraTransitionTableEditor::CreateToolkit()
{
	TSharedPtr<FComposableCameraTransitionTableEditorToolkit> Toolkit =
		MakeShared<FComposableCameraTransitionTableEditorToolkit>(this);
	Toolkit->SetTransitionTable(TransitionTable.Get());
	return Toolkit;
}
