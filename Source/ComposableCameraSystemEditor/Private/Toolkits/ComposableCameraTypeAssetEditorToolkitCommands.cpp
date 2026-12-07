// Copyright 2026 Sulley. All Rights Reserved.

#include "Toolkits/ComposableCameraTypeAssetEditorToolkit.h"
#include "ComposableCameraEditorStyle.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EditorHooks/EditorHooks.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraRuntimePreviewerViewportClient.h"
#include "Editors/ComposableCameraSystemEditWindow.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraCompositionFramingNode.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "ComposableCameraSystemEditorModule.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/SComposableCameraRuntimeDebugPanel.h"
#include "Widgets/SComposableCameraRuntimePreviewer.h"

#include "EdGraph/EdGraph.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphUtilities.h"
#include "Editor.h"
#include "GraphEditorActions.h"
#include "HAL/PlatformApplicationMisc.h"
#include "SNodePanel.h"
#include "Framework/Docking/LayoutExtender.h"
#include "PropertyEditorModule.h"
#include "IDetailsView.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Images/SImage.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "ScopedTransaction.h"
#include "ToolMenus.h"
#include "Styling/AppStyle.h"
#include "Containers/Ticker.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"


#define LOCTEXT_NAMESPACE "ComposableCameraTypeAssetEditorToolkit"

void FComposableCameraTypeAssetEditorToolkit::CreateGraphEditorCommands()
{
	if (GraphEditorCommands.IsValid())
	{
		return;
	}

	GraphEditorCommands = MakeShared<FUICommandList>();

	GraphEditorCommands->MapAction(FGenericCommands::Get().Delete,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::DeleteSelectedNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanDeleteSelectedNodes));

	GraphEditorCommands->MapAction(FGenericCommands::Get().Copy,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CopySelectedNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanCopySelectedNodes));

	GraphEditorCommands->MapAction(FGenericCommands::Get().Paste,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::PasteNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanPasteNodes));

	GraphEditorCommands->MapAction(FGenericCommands::Get().Cut,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CutSelectedNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanCutSelectedNodes));

	GraphEditorCommands->MapAction(FGenericCommands::Get().Duplicate,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::DuplicateSelectedNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanCopySelectedNodes));

	GraphEditorCommands->MapAction(FGenericCommands::Get().SelectAll,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SelectAllNodes),
		FCanExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::CanSelectAllNodes));

	GraphEditorCommands->MapAction(FGraphEditorCommands::Get().CreateComment,
		FExecuteAction::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::OnCreateComment));
}

void FComposableCameraTypeAssetEditorToolkit::DeleteSelectedNodes()
{
	if (!GraphEditorWidget.IsValid() || !NodeGraph)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("DeleteSelectedNodes", "Delete Selected Camera Nodes"));
	NodeGraph->Modify();

	const FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
	GraphEditorWidget->ClearSelectionSet();

	bool bAnyDeleted = false;
	for (UObject* NodeObj: SelectedNodes)
	{
		UEdGraphNode* Node = Cast<UEdGraphNode>(NodeObj);
		if (!Node || !Node->CanUserDeleteNode())
		{
			continue;
		}

		Node->Modify();
		Node->DestroyNode();
		bAnyDeleted = true;
	}

	if (bAnyDeleted)
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}
}

bool FComposableCameraTypeAssetEditorToolkit::CanDeleteSelectedNodes() const
{
	if (!GraphEditorWidget.IsValid())
	{
		return false;
	}

	const FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
	for (UObject* NodeObj: SelectedNodes)
	{
		if (const UEdGraphNode* Node = Cast<UEdGraphNode>(NodeObj))
		{
			if (Node->CanUserDeleteNode())
			{
				return true;
			}
		}
	}
	return false;
}

void FComposableCameraTypeAssetEditorToolkit::CopySelectedNodes()
{
	if (!GraphEditorWidget.IsValid())
	{
		return;
	}

	// Collect the copiable subset of the selection. PrepareForCopying
	// snapshots Transient state (NodeTemplate, RuntimePinOverrides) into
	// the non-Transient copy-paste transport fields before the export
	// serializes the graph nodes to text.
	FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
	for (FGraphPanelSelectionSet::TIterator It(SelectedNodes); It; ++It)
	{
		UEdGraphNode* Node = Cast<UEdGraphNode>(*It);
		if (!Node || !Node->CanDuplicateNode())
		{
			It.RemoveCurrent();
			continue;
		}
		Node->PrepareForCopying();
	}

	FString ExportedText;
	FEdGraphUtilities::ExportNodesToText(SelectedNodes, /*out*/ ExportedText);
	FPlatformApplicationMisc::ClipboardCopy(*ExportedText);

	// Clear copy/paste cargo immediately after clipboard export so duplicated
	// templates never linger on source nodes when the persisted EditorGraph is saved.
	for (UObject* NodeObj : SelectedNodes)
	{
		if (UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(NodeObj))
		{
			CameraNode->ClearCopyPasteCargo();
		}
	}
}

bool FComposableCameraTypeAssetEditorToolkit::CanCopySelectedNodes() const
{
	if (!GraphEditorWidget.IsValid())
	{
		return false;
	}

	const FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
	for (UObject* NodeObj: SelectedNodes)
	{
		if (const UEdGraphNode* Node = Cast<UEdGraphNode>(NodeObj))
		{
			if (Node->CanDuplicateNode())
			{
				return true;
			}
		}
	}
	return false;
}

void FComposableCameraTypeAssetEditorToolkit::PasteNodes()
{
 if (!GraphEditorWidget.IsValid() || !NodeGraph)
 {
 return;
 }

 FString ClipboardText;
 FPlatformApplicationMisc::ClipboardPaste(ClipboardText);

 // Where to drop the paste. SGraphEditor::GetPasteLocation returns the
 // mouse position in graph-space when the cursor is over the graph
 // editor, otherwise the graph view's center. Either way it's a
 // position the user just looked at, so the paste lands somewhere
 // they'll find immediately rather than stacked behind the source
 // nodes (the old `+50, +50` offset placed copies inside the originals'
 // outline at typical zoom levels - easy to miss). Captured BEFORE the
 // transaction begins so any UI hit-test is against the pre-import
 // state.
 // UE 5.6 deprecated the FVector2D-returning GetPasteLocation in favor of
 // GetPasteLocation2f. The new function returns FDeprecateVector2DResult - 
 // a bridge type that converts to FVector2D without triggering the
 // deprecation warning, so the rest of the function (Centroid / Delta math
 // in FVector2D) stays intact through the migration window.
 const FVector2D PasteLocation = GraphEditorWidget->GetPasteLocation2f();

 const FScopedTransaction Transaction(LOCTEXT("PasteNodes", "Paste Camera Nodes"));
 NodeGraph->Modify();

 // Import the serialized graph nodes into the graph. This reconstructs
 // the UEdGraphNode subclass instances (with their non-Transient fields)
 // and any inter-node pin connections that existed at copy time. Imported
 // nodes carry their ORIGINAL NodePos values from the source graph; we
 // re-anchor below so multi-node pastes preserve their relative layout
 // while landing centered on the cursor.
 TSet<UEdGraphNode*> PastedNodes;
 FEdGraphUtilities::ImportNodesFromText(NodeGraph, ClipboardText, /*out*/ PastedNodes);

 if (PastedNodes.Num() > 0)
 {
 // Compute the source-side centroid of the paste, then translate the
 // whole cluster so the centroid lands at PasteLocation. Multi-node
 // pastes preserve relative spatial layout; single-node pastes drop
 // the node exactly at the cursor.
 FVector2D Centroid(0.0, 0.0);
 for (const UEdGraphNode* Node: PastedNodes)
 {
 Centroid.X += Node->NodePosX;
 Centroid.Y += Node->NodePosY;
 }
 Centroid /= static_cast<double>(PastedNodes.Num());

 const FVector2D Delta = PasteLocation - Centroid;
 for (UEdGraphNode* Node: PastedNodes)
 {
 Node->NodePosX = FMath::RoundToInt(static_cast<double>(Node->NodePosX) + Delta.X);
 Node->NodePosY = FMath::RoundToInt(static_cast<double>(Node->NodePosY) + Delta.Y);
 }
 }

 // Run post-paste fixup on each node. For camera graph nodes this
 // adopts the copy-paste transport template as the live NodeTemplate
 // and reparents it under the TypeAsset (see
 // UComposableCameraNodeGraphNode::PostPasteNode). SnapToGrid runs
 // after the cursor-anchor translation so the final position is on
 // grid even when the cursor wasn't.
 for (UEdGraphNode* Node: PastedNodes)
 {
 Node->PostPasteNode();
 Node->SnapToGrid(SNodePanel::GetSnapGridSize());
 }

 // Sync the updated graph back to the type asset so the new nodes
 // get slots in NodeTemplates / PinConnections / VariableNodes.
 NodeGraph->SyncAndNotifyGraphChanged();

 // Select only the pasted nodes so the user can immediately drag them.
 GraphEditorWidget->ClearSelectionSet();
 for (UEdGraphNode* Node: PastedNodes)
 {
 GraphEditorWidget->SetNodeSelection(Node, true);
 }
}

bool FComposableCameraTypeAssetEditorToolkit::CanPasteNodes() const
{
	if (!GraphEditorWidget.IsValid() || !NodeGraph)
	{
		return false;
	}

	FString ClipboardText;
	FPlatformApplicationMisc::ClipboardPaste(ClipboardText);
	if (ClipboardText.IsEmpty())
	{
		return false;
	}

	return FEdGraphUtilities::CanImportNodesFromText(NodeGraph, ClipboardText);
}

void FComposableCameraTypeAssetEditorToolkit::CutSelectedNodes()
{
	CopySelectedNodes();
	DeleteSelectedNodes();
}

bool FComposableCameraTypeAssetEditorToolkit::CanCutSelectedNodes() const
{
	return CanCopySelectedNodes() && CanDeleteSelectedNodes();
}

void FComposableCameraTypeAssetEditorToolkit::DuplicateSelectedNodes()
{
	CopySelectedNodes();
	PasteNodes();
}

void FComposableCameraTypeAssetEditorToolkit::SelectAllNodes()
{
	if (GraphEditorWidget.IsValid())
	{
		GraphEditorWidget->SelectAllNodes();
	}
}

bool FComposableCameraTypeAssetEditorToolkit::CanSelectAllNodes() const
{
	return GraphEditorWidget.IsValid();
}

void FComposableCameraTypeAssetEditorToolkit::OnCreateComment()
{
	if (!GraphEditorWidget.IsValid() || !NodeGraph)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("CreateCommentTransaction", "Create Comment"));
	NodeGraph->Modify();

	UEdGraphNode_Comment* CommentNode = NewObject<UEdGraphNode_Comment>(NodeGraph, NAME_None, RF_Transactional);
	CommentNode->CreateNewGuid();

	FSlateRect Bounds;
	if (GraphEditorWidget->GetBoundsForSelectedNodes(Bounds, 50.0f))
	{
		CommentNode->SetBounds(Bounds);
	}
	else
	{
		const FVector2f PasteLoc = GraphEditorWidget->GetPasteLocation2f();
		CommentNode->NodePosX = FMath::RoundToInt(PasteLoc.X);
		CommentNode->NodePosY = FMath::RoundToInt(PasteLoc.Y);
		CommentNode->NodeWidth = 400;
		CommentNode->NodeHeight = 200;
	}
	CommentNode->NodeComment = TEXT("Comment");

	NodeGraph->AddNode(CommentNode, /*bFromUI=*/true, /*bSelectNewNode=*/true);
	if (TypeAsset)
	{
		TypeAsset->MarkPackageDirty();
	}
}

void FComposableCameraTypeAssetEditorToolkit::OnNodeTitleCommitted(
	const FText& NewText,
	ETextCommit::Type /*CommitInfo*/,
	UEdGraphNode* NodeBeingChanged)
{
	if (!NodeBeingChanged)
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("RenameGraphNode", "Rename Node"));
	NodeBeingChanged->Modify();
	NodeBeingChanged->OnRenameNode(NewText.ToString());
	if (TypeAsset)
	{
		TypeAsset->MarkPackageDirty();
	}
}

// Build 


#undef LOCTEXT_NAMESPACE
