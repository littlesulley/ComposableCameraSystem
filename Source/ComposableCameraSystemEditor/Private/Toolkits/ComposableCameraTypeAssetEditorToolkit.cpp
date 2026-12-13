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
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "ComposableCameraSystemEditorModule.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/SComposableCameraFindInGraph.h"
#include "Widgets/SComposableCameraRuntimeDebugPanel.h"
#include "Widgets/SComposableCameraRuntimePreviewer.h"

#include "EdGraph/EdGraph.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphUtilities.h"
#include "Editor.h"
#include "Framework/Application/SlateApplication.h"
#include "GraphEditorActions.h"
#include "HAL/PlatformApplicationMisc.h"
#include "SNodePanel.h"
#include "Framework/Docking/LayoutExtender.h"
#include "PropertyEditorModule.h"
#include "IDetailsView.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Images/SImage.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "Misc/ITransaction.h"
#include "Misc/TransactionObjectEvent.h"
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

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraTypeAssetEditorToolkit)

#define LOCTEXT_NAMESPACE "ComposableCameraTypeAssetEditorToolkit"

namespace ComposableCameraTypeAssetEditorToolkitPrivate
{
	/** Weak forwarder handed to NodeDetailsView instead of raw `this` (SDetailsViewBase and
	 *  IPropertyHandle cache raw FNotifyHook*; Slate deferred deletion can outlive the toolkit). */
	struct FWeakToolkitNotifyHook final : public FNotifyHook
	{
		TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit;
		FNotifyHook* RawToolkit = nullptr;
		FNotifyHook* Resolve() const
		{
			if (RawToolkit) { return RawToolkit; }
			const TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Pinned = WeakToolkit.Pin();
			return Pinned.IsValid() ? static_cast<FNotifyHook*>(Pinned.Get()) : nullptr;
		}
		virtual void NotifyPreChange(FProperty* PropertyAboutToChange) override
		{
			if (FNotifyHook* Hook = Resolve()) { Hook->NotifyPreChange(PropertyAboutToChange); }
		}
		virtual void NotifyPreChange(FEditPropertyChain* PropertyAboutToChange) override
		{
			if (FNotifyHook* Hook = Resolve()) { Hook->NotifyPreChange(PropertyAboutToChange); }
		}
		virtual void NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FProperty* PropertyThatChanged) override
		{
			if (FNotifyHook* Hook = Resolve()) { Hook->NotifyPostChange(PropertyChangedEvent, PropertyThatChanged); }
		}
		virtual void NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FEditPropertyChain* PropertyThatChanged) override
		{
			if (FNotifyHook* Hook = Resolve()) { Hook->NotifyPostChange(PropertyChangedEvent, PropertyThatChanged); }
		}
	};
}

// Tab IDs 

const FName FComposableCameraTypeAssetEditorToolkit::GraphEditorTabId(TEXT("ComposableCameraTypeAsset_GraphEditor"));
const FName FComposableCameraTypeAssetEditorToolkit::DetailsTabId(TEXT("ComposableCameraTypeAsset_Details"));
const FName FComposableCameraTypeAssetEditorToolkit::BuildMessagesTabId(TEXT("ComposableCameraTypeAsset_BuildMessages"));
const FName FComposableCameraTypeAssetEditorToolkit::FindInGraphTabId(TEXT("ComposableCameraTypeAsset_FindInGraph"));
const FName FComposableCameraTypeAssetEditorToolkit::RuntimeDebugTabId(TEXT("ComposableCameraTypeAsset_RuntimeDebug"));
const FName FComposableCameraTypeAssetEditorToolkit::RuntimePreviewerTabId(TEXT("ComposableCameraTypeAsset_RuntimePreviewer"));

// Construction 

FComposableCameraTypeAssetEditorToolkit::FComposableCameraTypeAssetEditorToolkit(UAssetEditor* InAssetEditor)
	: FBaseAssetToolkit(InAssetEditor)
{
	// Override FBaseAssetToolkit's default layout with our custom dock layout.
	// Must be set in the constructor - FBaseAssetToolkit reads this during InitAssetEditor().
	//
	// v4 registers FindInGraphTabId alongside BuildMessagesTabId in the bottom stack.
	StandaloneDefaultLayout = FTabManager::NewLayout("ComposableCameraTypeAssetEditor_Layout_v4")
		->AddArea
		(FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Vertical)
			->Split
			(FTabManager::NewSplitter()
				->SetOrientation(Orient_Horizontal)
				->SetSizeCoefficient(0.75f)
				->Split
				(FTabManager::NewStack()
					->SetSizeCoefficient(0.23f)
					->AddTab(RuntimeDebugTabId, ETabState::OpenedTab)
					->AddTab(RuntimePreviewerTabId, ETabState::ClosedTab)
				)
				->Split
				(FTabManager::NewStack()
					->SetSizeCoefficient(0.52f)
					->AddTab(GraphEditorTabId, ETabState::OpenedTab)
				)
				->Split
				(FTabManager::NewStack()
					->SetSizeCoefficient(0.25f)
					->AddTab(DetailsTabId, ETabState::OpenedTab)
				)
			)
			->Split
			(FTabManager::NewStack()
				->SetSizeCoefficient(0.18f)
				->AddTab(BuildMessagesTabId, ETabState::OpenedTab)
				->AddTab(FindInGraphTabId, ETabState::ClosedTab)
			)
		);
}

FComposableCameraTypeAssetEditorToolkit::~FComposableCameraTypeAssetEditorToolkit()
{
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
	// Cancel any deferred details-panel update so the ticker doesn't fire into
	// a destroyed toolkit (FTickerDelegate::CreateRaw holds a raw `this`).
	if (PendingSelectionTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(PendingSelectionTickerHandle);
		PendingSelectionTickerHandle.Reset();
	}
	bHasPendingSelection = false;

	// Debug monitoring cleanup 
	if (DebugTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(DebugTickerHandle);
		DebugTickerHandle.Reset();
	}
	if (PIEStartedHandle.IsValid())
	{
		FEditorDelegates::PostPIEStarted.Remove(PIEStartedHandle);
		PIEStartedHandle.Reset();
	}
	if (PIEEndedHandle.IsValid())
	{
		FEditorDelegates::PrePIEEnded.Remove(PIEEndedHandle);
		PIEEndedHandle.Reset();
	}
	if (BlueprintCompiledHandle.IsValid())
	{
		if (GEditor)
		{
			GEditor->OnBlueprintCompiled().Remove(BlueprintCompiledHandle);
		}
		BlueprintCompiledHandle.Reset();
	}
	ClearRuntimePreviewer(ERuntimePreviewerStatus::NoPIE);
	RuntimePreviewerWidget.Reset();
	RuntimeDebugWidget.Reset();
	FindInGraphWidget.Reset();

	if (NodeGraph)
	{
		if (RuntimeDebugRequestHandle.IsValid())
		{
			NodeGraph->OnRequestShowRuntimeDebug().Remove(RuntimeDebugRequestHandle);
			RuntimeDebugRequestHandle.Reset();
		}
		if (GraphChangedDelegateHandle.IsValid())
		{
			NodeGraph->RemoveOnGraphChangedHandler(GraphChangedDelegateHandle);
			GraphChangedDelegateHandle.Reset();
		}
	}

	// Unbind the AddRaw(this) hook on NodeDetailsView's property-changed
	// delegate. Without this, the details widget - which Slate's deferred
	// deletion can keep alive past this destructor - would fire the
	// delegate against a freed `this` on the next property edit. Belt-and-
	// braces: try the saved handle path first; fall back to RemoveAll(this)
	// in case the handle was somehow lost (e.g. NodeDetailsView was reset
	// and re-created without us re-saving the handle).
	if (NodeDetailsView.IsValid())
	{
		if (DetailsNotifyHook.IsValid())
		{
			static_cast<ComposableCameraTypeAssetEditorToolkitPrivate::FWeakToolkitNotifyHook*>(DetailsNotifyHook.Get())->RawToolkit = nullptr;
			static_cast<ComposableCameraTypeAssetEditorToolkitPrivate::FWeakToolkitNotifyHook*>(DetailsNotifyHook.Get())->WeakToolkit.Reset();
		}
		if (NodeDetailsPropertyChangedHandle.IsValid())
		{
			NodeDetailsView->OnFinishedChangingProperties().Remove(NodeDetailsPropertyChangedHandle);
			NodeDetailsPropertyChangedHandle.Reset();
		}
		NodeDetailsView->OnFinishedChangingProperties().RemoveAll(this);
		NodeDetailsView->SetObject(nullptr);
	}
	NodeDetailsView.Reset();
	DetailsView.Reset();
}

void FComposableCameraTypeAssetEditorToolkit::SetTypeAsset(UComposableCameraTypeAsset* InTypeAsset)
{
	TypeAsset = InTypeAsset;
}

// Tab Spawners 

void FComposableCameraTypeAssetEditorToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	// Skip FBaseAssetToolkit::RegisterTabSpawners - we don't want the default viewport tab.
	// Call FAssetEditorToolkit directly to get the base tab infrastructure.
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);

	const TSharedRef<FWorkspaceItem> LocalWorkspaceMenuCategory =
		InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenu_TypeAssetEditor", "Camera Type Asset Editor"));

	InTabManager->RegisterTabSpawner(GraphEditorTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_GraphEditor))
		.SetDisplayName(LOCTEXT("GraphEditorTab", "Node Graph"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Viewports"));

	InTabManager->RegisterTabSpawner(DetailsTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_Details))
		.SetDisplayName(LOCTEXT("DetailsTab", "Details"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Details"));

	InTabManager->RegisterTabSpawner(BuildMessagesTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_BuildMessages))
		.SetDisplayName(LOCTEXT("BuildMessagesTab", "Build Messages"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.StatsViewer"));

	InTabManager->RegisterTabSpawner(FindInGraphTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_FindInGraph))
		.SetDisplayName(LOCTEXT("FindInGraphTab", "Find Results"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "Kismet.Tabs.FindResults"));

	InTabManager->RegisterTabSpawner(RuntimeDebugTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_RuntimeDebug))
		.SetDisplayName(LOCTEXT("RuntimeDebugTab", "Runtime Debug"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Info"));

	InTabManager->RegisterTabSpawner(RuntimePreviewerTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::SpawnTab_RuntimePreviewer))
		.SetDisplayName(LOCTEXT("RuntimePreviewerTab", "Runtime Previewer"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.CameraComponent"));
}

void FComposableCameraTypeAssetEditorToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	InTabManager->UnregisterTabSpawner(GraphEditorTabId);
	InTabManager->UnregisterTabSpawner(DetailsTabId);
	InTabManager->UnregisterTabSpawner(BuildMessagesTabId);
	InTabManager->UnregisterTabSpawner(FindInGraphTabId);
	InTabManager->UnregisterTabSpawner(RuntimeDebugTabId);
	InTabManager->UnregisterTabSpawner(RuntimePreviewerTabId);

	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
}

// Tab Content 

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_GraphEditor(const FSpawnTabArgs& Args)
{
	EnsureEditorGraph();
	CreateGraphEditorCommands();

	// Build the graph editor widget.
	SGraphEditor::FGraphEditorEvents GraphEvents;
	GraphEvents.OnSelectionChanged =
		SGraphEditor::FOnSelectionChanged::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::OnGraphSelectionChanged);
	GraphEvents.OnNodeDoubleClicked =
		FSingleNodeEvent::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::OnGraphNodeDoubleClicked);
	GraphEvents.OnTextCommitted =
		FOnNodeTextCommitted::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::OnNodeTitleCommitted);

	GraphEditorWidget = SNew(SGraphEditor)
		.AdditionalCommands(GraphEditorCommands)
		.GraphToEdit(NodeGraph)
		.GraphEvents(GraphEvents)
		.IsEditable(true);

	// Subscribe to graph changes for syncing (remove any previous handle first in case the tab is respawned).
	if (NodeGraph)
	{
		if (GraphChangedDelegateHandle.IsValid())
		{
			NodeGraph->RemoveOnGraphChangedHandler(GraphChangedDelegateHandle);
			GraphChangedDelegateHandle.Reset();
		}
		GraphChangedDelegateHandle = NodeGraph->AddOnGraphChangedHandler(FOnGraphChanged::FDelegate::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::OnGraphChanged));
	}

	return SNew(SDockTab)
		.Label(LOCTEXT("GraphEditorTabLabel", "Node Graph"))
		[GraphEditorWidget.ToSharedRef()];
}

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_Details(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab)
		.Label(LOCTEXT("DetailsTabLabel", "Details"))
		[NodeDetailsView.IsValid()
				? NodeDetailsView->AsShared()
				: SNullWidget::NullWidget];
}

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_BuildMessages(const FSpawnTabArgs& Args)
{
	return SNew(SDockTab)
		.Label(LOCTEXT("BuildMessagesTabLabel", "Build Messages"))
		[BuildBuildMessagesWidget()];
}

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_FindInGraph(const FSpawnTabArgs& Args)
{
	EnsureEditorGraph();
	const TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = SharedThis(this);

	FindInGraphWidget = SNew(SComposableCameraFindInGraph)
		.TypeAsset(TypeAsset)
		.NodeGraph(NodeGraph)
		.OnJumpToNode_Lambda([WeakToolkit](UEdGraphNode* TargetNode)
		{
			if (const TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				if (IsValid(TargetNode) && Toolkit->NodeGraph && Toolkit->NodeGraph->Nodes.Contains(TargetNode) && Toolkit->GraphEditorWidget.IsValid())
				{
					Toolkit->GraphEditorWidget->JumpToNode(TargetNode, /*bRequestRename=*/false, /*bSelectNode=*/true);
				}
			}
		})
		.OnFocusTypeAssetRoot_Lambda([WeakToolkit]()
		{
			if (const TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				if (Toolkit->GraphEditorWidget.IsValid())
				{
					Toolkit->GraphEditorWidget->ClearSelectionSet();
				}
				if (Toolkit->NodeDetailsView.IsValid() && Toolkit->TypeAsset)
				{
					Toolkit->NodeDetailsView->SetObject(Toolkit->TypeAsset);
					Toolkit->CurrentDetailsObject = Toolkit->TypeAsset;
				}
			}
		})
		.OnDismissSearch_Lambda([WeakToolkit]()
		{
			if (const TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				if (Toolkit->GraphEditorWidget.IsValid() && FSlateApplication::IsInitialized())
				{
					FSlateApplication::Get().SetKeyboardFocus(Toolkit->GraphEditorWidget, EFocusCause::SetDirectly);
				}
			}
		});

	return SNew(SDockTab)
		.Label(LOCTEXT("FindInGraphTabLabel", "Find Results"))
		.OnTabClosed_Lambda([WeakToolkit](TSharedRef<SDockTab>)
		{
			if (const TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				Toolkit->FindInGraphWidget.Reset();
			}
		})
		[FindInGraphWidget.ToSharedRef()];
}

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_RuntimeDebug(const FSpawnTabArgs& Args)
{
	if (!NodeGraph)
	{
		EnsureEditorGraph();
	}
	RuntimeDebugWidget = SNew(SComposableCameraRuntimeDebugPanel)
		.NodeGraph(NodeGraph);
	TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = SharedThis(this);

	return SNew(SDockTab)
		.Label(LOCTEXT("RuntimeDebugTabLabel", "Runtime Debug"))
		.OnTabClosed_Lambda([WeakToolkit](TSharedRef<SDockTab>)
		{
			if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				Toolkit->RuntimeDebugWidget.Reset();
			}
		})
		[RuntimeDebugWidget.ToSharedRef()];
}

TSharedRef<SDockTab> FComposableCameraTypeAssetEditorToolkit::SpawnTab_RuntimePreviewer(const FSpawnTabArgs& Args)
{
	RuntimePreviewerWidget = SNew(SComposableCameraRuntimePreviewer);
	RuntimePreviewerWidget->ClearPreviewData(
		bIsPIEActive ? ERuntimePreviewerStatus::NoCamera : ERuntimePreviewerStatus::NoPIE);
	TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = SharedThis(this);

	return SNew(SDockTab)
		.Label(LOCTEXT("RuntimePreviewerTabLabel", "Runtime Previewer"))
		.OnTabClosed_Lambda([WeakToolkit](TSharedRef<SDockTab>)
		{
			if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
			{
				Toolkit->RuntimePreviewerWidget.Reset();
			}
		})
		[RuntimePreviewerWidget.ToSharedRef()];
}

// Widgets 

void FComposableCameraTypeAssetEditorToolkit::CreateWidgets()
{
	// Skip FBaseAssetToolkit::CreateWidgets() - we don't need the default viewport tab.
	// But we MUST call RegisterToolbar() and set the base class's DetailsView member,
	// otherwise FBaseAssetToolkit crashes in SetObjectsToEdit.
	RegisterToolbar();
	LayoutExtender = MakeShared<FLayoutExtender>();

	// Create the details panel.
	FPropertyEditorModule& PropertyModule =
		FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.bAllowSearch = true;
	// Never hand Slate a raw `this` NotifyHook: SDetailsViewBase / IPropertyHandle cache the
	// raw FNotifyHook* and Slate deferred deletion can keep NodeDetailsView alive past this
	// toolkit's destructor. The weak forwarder is kept alive by a delegate bound on the view.
	{
		using ComposableCameraTypeAssetEditorToolkitPrivate::FWeakToolkitNotifyHook;
		TSharedRef<FWeakToolkitNotifyHook> Hook = MakeShared<FWeakToolkitNotifyHook>();
		if (DoesSharedInstanceExist())
		{
			Hook->WeakToolkit = SharedThis(this);
		}
		else
		{
			// Headless tests constructing the toolkit without a shared owner; detached in ~Toolkit.
			Hook->RawToolkit = this;
		}
		DetailsNotifyHook = Hook;
		DetailsArgs.NotifyHook = &Hook.Get();
	}

	NodeDetailsView = PropertyModule.CreateDetailView(DetailsArgs);
	// Keep the weak forwarder alive exactly as long as NodeDetailsView (and its cached
	// IPropertyHandles) exist. This binding is intentionally NOT removed in ~Toolkit.
	NodeDetailsView->OnFinishedChangingProperties().AddLambda(
		[KeepAlive = DetailsNotifyHook](const FPropertyChangedEvent&) {});

	// FBaseAssetToolkit requires DetailsView to be set, otherwise it crashes
	// when SetObjectsToEdit is called during initialization.
	DetailsView = NodeDetailsView;

	// Listen for property changes on whatever is currently shown in the details
	// panel. This is how we learn about InternalVariables edits on the type
	// asset so we can refresh any Get/Set variable graph nodes that reference
	// the affected variable (Issue 2 - variable rename/retype doesn't propagate
	// to existing variable graph nodes).
	NodeDetailsPropertyChangedHandle = NodeDetailsView->OnFinishedChangingProperties().AddRaw(this, &FComposableCameraTypeAssetEditorToolkit::OnTypeAssetPropertyChanged);

	// Set the type asset as the initial details object.
	if (TypeAsset)
	{
		NodeDetailsView->SetObject(TypeAsset);
		CurrentDetailsObject = TypeAsset;
	}
}

void FComposableCameraTypeAssetEditorToolkit::RegisterToolbar()
{
	const FName ToolbarName = GetToolMenuToolbarName();

	UToolMenu* ToolbarMenu = UToolMenus::Get()->ExtendMenu(ToolbarName);
	if (!ToolbarMenu)
	{
		return;
	}

	FToolMenuSection& Section = ToolbarMenu->FindOrAddSection("CameraTypeAsset");

	FToolUIAction BuildAction;
	BuildAction.ExecuteAction = FToolMenuExecuteAction::CreateStatic(
		&FComposableCameraTypeAssetEditorToolkit::StaticOnBuildClicked);
	Section.AddEntry(FToolMenuEntry::InitToolBarButton(
		"BuildCameraTypeAsset",
		BuildAction,
		LOCTEXT("BuildToolbarLabel", "Build"),
		LOCTEXT("BuildToolbarTooltip", "Validate the node graph, compile the runtime execution layout, and refresh Build Messages."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Kismet.Status.Good")
	));

	// Debug instance picker - shown as a combo button in the toolbar.
	//
	// IMPORTANT: We use InitWidget + MakeWidget instead of InitComboButton so
	// that the widget factory receives the per-instance FToolMenuContext.
	// The UToolMenu system is GLOBAL - all editors of the same type share the
	// same UToolMenu. InitComboButton captures an FOnGetContent delegate at
	// registration time, so the last editor to call RegisterToolbar() would
	// overwrite the delegate for all instances, routing every Debug dropdown
	// to the wrong toolkit. MakeWidget is called at render time with the
	// correct context for the specific editor, avoiding this bug entirely.
	FToolMenuEntry DebugEntry = FToolMenuEntry::InitWidget(
		"DebugInstancePicker",
		SNullWidget::NullWidget,
		LOCTEXT("DebugInstanceLabel", "Debug")
	);
	DebugEntry.MakeCustomWidget.BindStatic(
		&FComposableCameraTypeAssetEditorToolkit::MakeDebugInstancePickerWidget);
	Section.AddEntry(DebugEntry);

	FToolUIAction LiveEditingAction;
	LiveEditingAction.ExecuteAction = FToolMenuExecuteAction::CreateStatic(
		&FComposableCameraTypeAssetEditorToolkit::StaticOnLiveEditingClicked);
	LiveEditingAction.CanExecuteAction = FToolMenuCanExecuteAction::CreateStatic(
		&FComposableCameraTypeAssetEditorToolkit::StaticCanLiveEdit);
	Section.AddEntry(FToolMenuEntry::InitToolBarButton(
		"LiveEditing", LiveEditingAction, LOCTEXT("LiveEditLabel", "Live Edit"),
		LOCTEXT("LiveEditTooltip", "Open PIE live tuning for this editor's selected Debug camera instance."),
		FSlateIcon(FComposableCameraEditorStyle::Get()->GetStyleSetName(),
			"ComposableCamera.EditWindow", "ComposableCamera.EditWindow.Small")));

	// "Shot Editor" entry - opens the Shot Editor tab for the
	// currently selected CompositionFraming graph node in this editor.
	// FToolUIAction (vs FUIAction) so handlers receive the FToolMenuContext
	// and can resolve the per-instance toolkit, sidestepping the
	// "last-registered-toolkit-wins" bug that the Debug entry's comment
	// above documents (UToolMenu is global; per-instance state must thread
	// through the FToolMenuContext registered in InitToolMenuContext).
	FToolUIAction ShotEditorAction;
	ShotEditorAction.ExecuteAction = FToolMenuExecuteAction::CreateStatic(
		&FComposableCameraTypeAssetEditorToolkit::StaticOnOpenShotEditorClicked);
	ShotEditorAction.CanExecuteAction = FToolMenuCanExecuteAction::CreateStatic(
		&FComposableCameraTypeAssetEditorToolkit::StaticCanOpenShotEditor);

	Section.AddEntry(FToolMenuEntry::InitToolBarButton(
		"OpenShotEditor",
		ShotEditorAction,
		LOCTEXT("ShotEditorToolbarLabel", "Shot Editor"),
		LOCTEXT("ShotEditorToolbarTooltip",
			"Open the Shot Editor for the selected CompositionFramingNode in this graph. "
			"Disabled when no Composition Framing node is selected."),
		FSlateIcon(FComposableCameraEditorStyle::Get()->GetStyleSetName(), "ComposableCamera.ShotEditor", "ComposableCamera.ShotEditor.Small")
	));
}

void FComposableCameraTypeAssetEditorToolkit::StaticOnBuildClicked(const FToolMenuContext& Context)
{
	if (const auto* MenuContext = Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>())
	{
		if (const auto Toolkit = MenuContext->Toolkit.Pin())
		{
			Toolkit->OnBuild();
		}
	}
}

void FComposableCameraTypeAssetEditorToolkit::StaticOnLiveEditingClicked(const FToolMenuContext& Context)
{
	if (const auto* MenuContext = Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>())
	{
		if (const auto Toolkit = MenuContext->Toolkit.Pin())
		{
			if (Toolkit->DebuggedCamera.IsValid()) FComposableCameraSystemEditWindow::OpenLiveEditing(Toolkit->DebuggedCamera.Get());
		}
	}
}

bool FComposableCameraTypeAssetEditorToolkit::StaticCanLiveEdit(const FToolMenuContext& Context)
{
	if (const auto* MenuContext = Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>())
	{
		if (const auto Toolkit = MenuContext->Toolkit.Pin())
		{
			return Toolkit->bIsPIEActive && Toolkit->DebuggedCamera.IsValid() && !Toolkit->DebuggedCamera->IsRetired();
		}
	}
	return false;
}

void FComposableCameraTypeAssetEditorToolkit::InitToolMenuContext(FToolMenuContext& MenuContext)
{
	FBaseAssetToolkit::InitToolMenuContext(MenuContext);

	UComposableCameraTypeAssetEditorMenuContext* Context =
		NewObject<UComposableCameraTypeAssetEditorMenuContext>();
	Context->Toolkit = SharedThis(this);
	MenuContext.AddObject(Context);
}

void FComposableCameraTypeAssetEditorToolkit::PostInitAssetEditor()
{
	if (GEditor)
	{
		GEditor->RegisterForUndo(this);
	}
	EnsureEditorGraph();
	if (NodeGraph && !RuntimeDebugRequestHandle.IsValid())
	{
		RuntimeDebugRequestHandle = NodeGraph->OnRequestShowRuntimeDebug().AddSP(
			this,
			&FComposableCameraTypeAssetEditorToolkit::ShowRuntimeDebugForNode);
	}

	// Subscribe to PIE lifecycle for runtime debug monitoring 
	PIEStartedHandle = FEditorDelegates::PostPIEStarted.AddRaw(this, &FComposableCameraTypeAssetEditorToolkit::OnPIEStarted);
	PIEEndedHandle = FEditorDelegates::PrePIEEnded.AddRaw(this, &FComposableCameraTypeAssetEditorToolkit::OnPIEEnded);
	if (GEditor)
	{
		BlueprintCompiledHandle = GEditor->OnBlueprintCompiled().AddRaw(this, &FComposableCameraTypeAssetEditorToolkit::OnBlueprintCompiled);
	}

	// If PIE is already running when this editor opens, catch up immediately
	// so the debug ticker starts and the instance picker works.
	if (GEditor && GEditor->PlayWorld)
	{
		OnPIEStarted(GEditor->bIsSimulatingInEditor);
	}
}

void FComposableCameraTypeAssetEditorToolkit::PostRegenerateMenusAndToolbars()
{
}

void FComposableCameraTypeAssetEditorToolkit::SaveAsset_Execute()
{
	// OnBuild() syncs the current visual graph state (including dragged node
	// positions) into the TypeAsset and runs one logged validation + layout
	// compile pass before saving the package.
	OnBuild();

	FBaseAssetToolkit::SaveAsset_Execute();
}

void FComposableCameraTypeAssetEditorToolkit::SaveAssetAs_Execute()
{
	OnBuild();

	FBaseAssetToolkit::SaveAssetAs_Execute();
}

bool FComposableCameraTypeAssetEditorToolkit::MatchesContext(
	const FTransactionContext& InContext,
	const TArray<TPair<UObject*, FTransactionObjectEvent>>& TransactionObjectContexts) const
{
	if (!TypeAsset && !NodeGraph)
	{
		return false;
	}

	auto MatchesOwnedObject = [this](const UObject* Obj) -> bool
	{
		return Obj != nullptr
			&& (Obj == TypeAsset
				|| Obj == NodeGraph
				|| (TypeAsset && Obj->IsIn(TypeAsset))
				|| (NodeGraph && Obj->IsIn(NodeGraph)));
	};

	if (MatchesOwnedObject(InContext.PrimaryObject))
	{
		return true;
	}

	for (const TPair<UObject*, FTransactionObjectEvent>& Pair : TransactionObjectContexts)
	{
		if (MatchesOwnedObject(Pair.Key))
		{
			return true;
		}
	}

	return false;
}

void FComposableCameraTypeAssetEditorToolkit::PostUndo(bool bSuccess)
{
	if (!bSuccess || !NodeGraph || !TypeAsset)
	{
		return;
	}

	const bool bHydrated = NodeGraph->HydrateFromTypeAsset();
	if (bHydrated)
	{
		// Reconcile variable and camera node pins AFTER FTransaction::Apply() has finished
		// resolving all sibling pin references, so Details edits to InternalVariables,
		// ExposedVariables, and ExposedParameters stay in sync across Undo/Redo.
		{
			FComposableCameraDetailsRebuildScope RebuildScope(NodeGraph);
			for (UEdGraphNode* EdNode : NodeGraph->Nodes)
			{
				if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(EdNode))
				{
					VarNode->ReconstructPins();
				}
				else if (UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(EdNode))
				{
					CameraNode->ReconstructPins(/*bPreservePinDefaults=*/false);
				}
			}
			NodeGraph->bPendingSyncDuringDetailsRebuild = false;
		}
		NodeGraph->SyncAndNotifyGraphChanged(/*bLogBuildResult=*/false);
	}
	else
	{
		// Hydration failed (e.g. unhydrated graph nodes with null templates or mismatched GUIDs).
		// Rebuild directly from the authoritative TypeAsset rather than syncing broken graph
		// state back onto TypeAsset and wiping its templates.
		NodeGraph->RebuildFromTypeAsset();
		{
			TGuardValue<bool> SyncGuard(NodeGraph->bIsSyncingToTypeAsset, true);
			NodeGraph->NotifyGraphChanged();
		}
	}
	ReconcileSelectionAndDetails();

	if (TabManager.IsValid())
	{
		if (TSharedPtr<SDockTab> BuildTab = TabManager->FindExistingLiveTab(BuildMessagesTabId))
		{
			BuildTab->SetContent(BuildBuildMessagesWidget());
		}
	}
	if (NodeDetailsView.IsValid())
	{
		NodeDetailsView->ForceRefresh();
	}
	if (FindInGraphWidget.IsValid())
	{
		FindInGraphWidget->SetSearchTargets(TypeAsset, NodeGraph);
	}
}

void FComposableCameraTypeAssetEditorToolkit::PostRedo(bool bSuccess)
{
	PostUndo(bSuccess);
}

// IToolkit Interface 

FText FComposableCameraTypeAssetEditorToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("AppLabel", "Camera Type Asset Editor");
}

FName FComposableCameraTypeAssetEditorToolkit::GetToolkitFName() const
{
	static FName ToolkitName("ComposableCameraTypeAssetEditor");
	return ToolkitName;
}

FString FComposableCameraTypeAssetEditorToolkit::GetWorldCentricTabPrefix() const
{
	return LOCTEXT("WorldCentricTabPrefix", "Camera Type ").ToString();
}

FLinearColor FComposableCameraTypeAssetEditorToolkit::GetWorldCentricTabColorScale() const
{
	// Teal to match the asset color.
	return FLinearColor(FColor(20, 150, 140));
}

// Graph Management 

void FComposableCameraTypeAssetEditorToolkit::EnsureEditorGraph()
{
	if (!TypeAsset)
	{
		return;
	}

#if WITH_EDITORONLY_DATA
	// The EditorGraph UPROPERTY is Transient - it is never serialized, so on
	// every editor session it starts null and we create + rebuild it from the
	// durable type-asset state. Creating a new UObject in the already-loaded
	// package (NewObject with TypeAsset as Outer) and running
	// RebuildFromTypeAsset both mark the package dirty as a side-effect.
	// That spurious dirty flag causes the asset to show an asterisk in the
	// Content Browser immediately after editor launch, even though nothing
	// actually changed. Snapshot the package's dirty state and restore it
	// after the transient graph is set up.
	UPackage* Package = TypeAsset->GetOutermost();
	bool bKeepDirty = Package && Package->IsDirty();

	bool bNeedsRebuild = false;
	if (!TypeAsset->EditorGraph)
	{
		UComposableCameraNodeGraph* NewGraph = NewObject<UComposableCameraNodeGraph>(TypeAsset, NAME_None, RF_Transactional);
		NewGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		NewGraph->OwningTypeAsset = TypeAsset;
		TypeAsset->EditorGraph = NewGraph;
		bNeedsRebuild = true;
	}

	NodeGraph = Cast<UComposableCameraNodeGraph>(TypeAsset->EditorGraph);
	if (NodeGraph)
	{
		// TypeAsset->EditorGraph is a UPROPERTY on TypeAsset (kept alive by the asset editor's
		// EditingObjects), so AddToRoot() is unnecessary and avoided to prevent GC leaks on crash/reload.
		NodeGraph->OwningTypeAsset = TypeAsset;

		if (bNeedsRebuild || !NodeGraph->HydrateFromTypeAsset())
		{
			NodeGraph->RebuildFromTypeAsset();
		}
		else
		{
			// Reconcile persisted Blueprint node pins in case the Blueprint gained/lost/retoggled
			// Instance Editable variables while this TypeAsset was closed.
			bool bAnyBlueprintPinLayoutChanged = false;
			for (UEdGraphNode* EdNode : NodeGraph->Nodes)
			{
				UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(EdNode);
				if (!GraphNode || !GraphNode->NodeTemplate)
				{
					continue;
				}
				const bool bHasDynamicExternalPins =
					!GraphNode->NodeTemplate->GetClass()->HasAnyClassFlags(CLASS_Native)
					|| GraphNode->NodeTemplate->IsA<UComposableCameraSubGraphNode>();
				if (!bHasDynamicExternalPins)
				{
					continue;
				}

				struct FPinShapeSnapshot
				{
					FName Name;
					EEdGraphPinDirection Direction = EGPD_Input;
					FEdGraphPinType Type;
					bool operator==(const FPinShapeSnapshot& Other) const
					{
						return Name == Other.Name && Direction == Other.Direction && Type == Other.Type;
					}
				};
				auto CapturePinShapes = [](const UComposableCameraNodeGraphNode* InNode)
				{
					TArray<FPinShapeSnapshot> Out;
					Out.Reserve(InNode->Pins.Num());
					for (const UEdGraphPin* P : InNode->Pins)
					{
						if (P)
						{
							Out.Add({ P->PinName, P->Direction, P->PinType });
						}
					}
					return Out;
				};

				const TArray<FPinShapeSnapshot> BeforePins = CapturePinShapes(GraphNode);
				GraphNode->ReconstructPins(/*bPreservePinDefaults=*/true);
				if (CapturePinShapes(GraphNode) != BeforePins)
				{
					bAnyBlueprintPinLayoutChanged = true;
				}
			}

			if (bAnyBlueprintPinLayoutChanged)
			{
				NodeGraph->SyncToTypeAsset(/*bLogBuildResult=*/false);
				bKeepDirty = true;
			}
		}
	}

	if (Package && !bKeepDirty)
	{
		Package->SetDirtyFlag(false);
	}
#endif
}

void FComposableCameraTypeAssetEditorToolkit::OnGraphSelectionChanged(const TSet<UObject*>& SelectedNodes)
{
	if (!NodeDetailsView.IsValid())
	{
		return;
	}

	// We intentionally do NOT update the details panel synchronously here.
	//
	// SGraphEditor fires OnSelectionChanged BEFORE it calls the schema's
	// GetContextMenuActions on a right-click - which means that when the
	// user right-clicks a pin, we see a selection-change event that looks
	// identical to a real node selection. If we updated the details panel
	// immediately, the Details view would flip to the node's template
	// properties just from opening a pin context menu, which is jarring
	// and unwanted (Issue 3 in EditorDesignDoc).
	//
	// Instead we snapshot the selection and schedule an apply-pass on the
	// next tick. The schema's GetContextMenuActions (which runs AFTER this
	// callback on the same frame) will have called
	// UComposableCameraNodeGraph::MarkPinContextMenuRequested if a pin was
	// right-clicked, and ApplyPendingSelectionToDetails consumes that signal
	// via ConsumePinContextMenuRequested before touching NodeDetailsView.
	// This lets a plain click still update the details as expected, while a
	// pin right-click leaves them alone.

	PendingSelection.Reset();
	PendingSelection.Reserve(SelectedNodes.Num());
	for (UObject* Obj: SelectedNodes)
	{
		PendingSelection.Add(Obj);
	}

	if (!bHasPendingSelection)
	{
		bHasPendingSelection = true;
		PendingSelectionTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::ApplyPendingSelectionToDetails),
			0.0f);
	}
}

bool FComposableCameraTypeAssetEditorToolkit::ApplyPendingSelectionToDetails(float /*DeltaTime*/)
{
	// Always reset the pending-flag and handle first, so an early-out doesn't
	// leave the toolkit in a state where future selections fail to enqueue.
	bHasPendingSelection = false;
	PendingSelectionTickerHandle.Reset();

	if (!NodeDetailsView.IsValid())
	{
		return false; // don't reschedule
	}

	// If the schema set the "pin context menu" flag since we were queued, the
	// selection change was incidental - caused by SGraphEditor auto-selecting
	// the pin's owning node to show a right-click menu - and we must NOT move
	// the details panel. ConsumePinContextMenuRequested returns true exactly
	// once per MarkPinContextMenuRequested call and clears the flag as a side
	// effect, so we don't touch the field directly.
	if (NodeGraph && NodeGraph->ConsumePinContextMenuRequested())
	{
		PendingSelection.Reset();
		return false;
	}

	const int32 NumSelected = PendingSelection.Num();

	// When all nodes are deselected, show the type asset so its
	// InternalVariables / ExposedVariables / ExposedParameters remain editable.
	if (NumSelected == 0)
	{
		if (TypeAsset && CurrentDetailsObject.Get() != TypeAsset)
		{
			NodeDetailsView->SetObject(TypeAsset);
			CurrentDetailsObject = TypeAsset;
		}
		PendingSelection.Reset();
		return false;
	}

	// Single selection 
	//
	// For a single camera graph node, show the GRAPH NODE itself - not the
	// underlying NodeTemplate. The GraphNode is where per-instance pin
	// overrides (bAsPin, DefaultValueOverride) live via the transient
	// RuntimePinOverrides cache, and FComposableCameraNodeGraphNodeDetails is
	// registered as an IDetailCustomization on UComposableCameraNodeGraphNode
	// specifically so it can synthesize per-pin rows from the GraphNode's
	// accessors. The customization surfaces the NodeTemplate's class-level
	// UPROPERTYs in the same unified "Properties" category via
	// AddExternalObjectProperty, so designers retain access to legacy
	// class-level fields (e.g. FieldOfView on
	// UComposableCameraFieldOfViewNode) despite the subject swap.
	//
	// For any OTHER selected UEdGraphNode (Begin / Tick / Output / Set / Get /
	// variable-bind nodes), push the raw node object into the details view so
	// the default property grid renders its own UPROPs. Previously this branch
	// only fired for camera graph nodes, so clicking a Start node or a Get
	// node left the details pinned to the last camera node the user looked at
	// - visually confusing because the details no longer match the graph
	// selection highlight. Treating "single selection" as "push whatever
	// UObject is selected" makes the details track selection for every node
	// type uniformly.
	if (NumSelected == 1)
	{
		// PendingSelection is a TSet<TWeakObjectPtr<UObject>> - there's no
		// indexed access, so grab the sole element via a range-for and break.
		UObject* Obj = nullptr;
		for (const TWeakObjectPtr<UObject>& WeakObj: PendingSelection)
		{
			Obj = WeakObj.Get();
			break;
		}
		if (Obj && CurrentDetailsObject.Get() != Obj)
		{
			NodeDetailsView->SetObject(Obj);
			CurrentDetailsObject = Obj;
		}
	}
	// Multi-selection 
	//
	// Two or more nodes selected at once. We don't yet support a proper
	// multi-object details experience for camera graph nodes - the pin-row
	// customization is strictly single-object because different nodes have
	// different pin declarations and per-pin state isn't meaningful across a
	// heterogeneous selection. Previously this case was a silent no-op, which
	// meant ctrl-clicking a second node left the panel showing the first
	// node's info - visually stale and confusing.
	//
	// Fall back to the type asset instead. The type asset's details view is
	// always a coherent target: ExposedParameters, InternalVariables, and
	// ExposedVariables stay editable, and the panel clearly no longer claims
	// to represent a specific node. Once we want to support multi-node editing
	// (e.g. bulk-toggling As Pin across nodes of the same class) this branch
	// is the place to add a SetObjects(...) path instead of the fallback.
	else
	{
		if (TypeAsset && CurrentDetailsObject.Get() != TypeAsset)
		{
			NodeDetailsView->SetObject(TypeAsset);
			CurrentDetailsObject = TypeAsset;
		}
	}

	PendingSelection.Reset();
	return false;
}

void FComposableCameraTypeAssetEditorToolkit::OnGraphNodeDoubleClicked(UEdGraphNode* Node)
{
	if (UComposableCameraNodeGraphNode* CameraNode =
		Cast<UComposableCameraNodeGraphNode>(Node))
	{
		if (!bIsPIEActive)
		{
			if (const UComposableCameraSubGraphNode* SubGraphNode = Cast<UComposableCameraSubGraphNode>(CameraNode->NodeTemplate))
			{
				if (GEditor)
				{
					if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
					{
						for (int32 Branch = 0; Branch < SubGraphNode->GetBranchCount(); ++Branch)
						{
							if (UComposableCameraTypeAsset* Child = SubGraphNode->GetBranchAsset(Branch))
							{
								AssetEditorSubsystem->OpenEditorForAsset(Child);
								return;
							}
						}
					}
				}
			}
		}
		ShowRuntimeDebugForNode(CameraNode);
	}
}

void FComposableCameraTypeAssetEditorToolkit::OnGraphChanged(const FEdGraphEditAction& Action)
{
	if (!NodeGraph || NodeGraph->bIsRebuildingFromTypeAsset)
	{
		return;
	}

	if (!NodeGraph->bIsSyncingToTypeAsset)
	{
		if (NodeGraph->DetailsRebuildScopeDepth > 0)
		{
			NodeGraph->bPendingSyncDuringDetailsRebuild = true;
			return;
		}

		NodeGraph->SyncToTypeAsset();
	}

	ReconcileSelectionAndDetails();
	RefreshBuildMessagesTab();
	if (FindInGraphWidget.IsValid())
	{
		FindInGraphWidget->RefreshSearchResults();
	}
}

void FComposableCameraTypeAssetEditorToolkit::ReconcileSelectionAndDetails()
{
	if (!NodeGraph || !TypeAsset)
	{
		return;
	}

	if (GraphEditorWidget.IsValid())
	{
		const FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
		bool bHasOrphanedSelection = false;
		TArray<UEdGraphNode*> SurvivingNodes;
		SurvivingNodes.Reserve(SelectedNodes.Num());

		for (UObject* SelectedObj : SelectedNodes)
		{
			UEdGraphNode* EdNode = Cast<UEdGraphNode>(SelectedObj);
			if (!EdNode || !IsValid(EdNode) || !NodeGraph->Nodes.Contains(EdNode))
			{
				bHasOrphanedSelection = true;
			}
			else
			{
				SurvivingNodes.Add(EdNode);
			}
		}

		if (bHasOrphanedSelection)
		{
			GraphEditorWidget->ClearSelectionSet();
			for (UEdGraphNode* SurvivingNode : SurvivingNodes)
			{
				GraphEditorWidget->SetNodeSelection(SurvivingNode, true);
			}
		}
	}

	bool bPendingHadOrphan = false;
	for (auto It = PendingSelection.CreateIterator(); It; ++It)
	{
		UObject* PendingObj = It->Get();
		const UEdGraphNode* PendingEdNode = Cast<UEdGraphNode>(PendingObj);
		if (!IsValid(PendingObj) || (PendingEdNode && !NodeGraph->Nodes.Contains(PendingEdNode)))
		{
			It.RemoveCurrent();
			bPendingHadOrphan = true;
		}
	}
	if (bPendingHadOrphan && PendingSelection.IsEmpty() && bHasPendingSelection)
	{
		bHasPendingSelection = false;
		if (PendingSelectionTickerHandle.IsValid())
		{
			FTSTicker::GetCoreTicker().RemoveTicker(PendingSelectionTickerHandle);
			PendingSelectionTickerHandle.Reset();
		}
	}

	bool bDetailsOrphaned = false;
	if (UObject* DetailsObj = CurrentDetailsObject.Get())
	{
		if (const UEdGraphNode* DetailsEdNode = Cast<UEdGraphNode>(DetailsObj))
		{
			if (!IsValid(DetailsEdNode) || !NodeGraph->Nodes.Contains(DetailsEdNode))
			{
				bDetailsOrphaned = true;
			}
		}
	}
	else if (CurrentDetailsObject.IsStale())
	{
		bDetailsOrphaned = true;
	}

	if (bDetailsOrphaned)
	{
		if (NodeDetailsView.IsValid())
		{
			NodeDetailsView->SetObject(TypeAsset);
		}
		CurrentDetailsObject = TypeAsset;
	}
}

#if WITH_DEV_AUTOMATION_TESTS
void FComposableCameraTypeAssetEditorToolkit::SetDetailsObjectForTesting(UObject* InObject)
{
	CurrentDetailsObject = InObject;
	if (NodeDetailsView.IsValid())
	{
		NodeDetailsView->SetObject(InObject);
	}
}
#endif

void FComposableCameraTypeAssetEditorToolkit::NotifyPostChange(
	const FPropertyChangedEvent& PropertyChangedEvent,
	FProperty* PropertyThatChanged)
{
	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::Interactive)
	{
		return;
	}

	if (ReconcileDetailsPropertyChange(PropertyChangedEvent, PropertyThatChanged, /*bDeferDetailsRefresh=*/true))
	{
		const FProperty* EffectiveProp = PropertyChangedEvent.MemberProperty
			? PropertyChangedEvent.MemberProperty
			: (PropertyThatChanged ? PropertyThatChanged : PropertyChangedEvent.Property);
		LastNotifyHookReconciledMember = EffectiveProp ? EffectiveProp->GetFName() : NAME_None;
		LastNotifyHookReconciledFrame = GFrameCounter;
	}
}

void FComposableCameraTypeAssetEditorToolkit::OnTypeAssetPropertyChanged(const FPropertyChangedEvent& PropertyChangedEvent)
{
	const FProperty* EffectiveProp = PropertyChangedEvent.MemberProperty
		? PropertyChangedEvent.MemberProperty
		: PropertyChangedEvent.Property;
	const FName MemberName = EffectiveProp ? EffectiveProp->GetFName() : NAME_None;

	if (LastNotifyHookReconciledMember != NAME_None
		&& LastNotifyHookReconciledMember == MemberName
		&& LastNotifyHookReconciledFrame == GFrameCounter)
	{
		LastNotifyHookReconciledMember = NAME_None;
		LastNotifyHookReconciledFrame = MAX_uint64;
		if (bPendingDetailsRefreshAfterNotifyHook)
		{
			bPendingDetailsRefreshAfterNotifyHook = false;
			if (NodeDetailsView.IsValid())
			{
				NodeDetailsView->ForceRefresh();
			}
		}
		return;
	}

	LastNotifyHookReconciledMember = NAME_None;
	LastNotifyHookReconciledFrame = MAX_uint64;
	bPendingDetailsRefreshAfterNotifyHook = false;

	if (PropertyChangedEvent.ChangeType == EPropertyChangeType::Interactive)
	{
		return;
	}

	ReconcileDetailsPropertyChange(PropertyChangedEvent, /*PropertyThatChanged=*/nullptr, /*bDeferDetailsRefresh=*/false);
}

bool FComposableCameraTypeAssetEditorToolkit::ReconcileDetailsPropertyChange(
	const FPropertyChangedEvent& PropertyChangedEvent,
	FProperty* PropertyThatChanged,
	bool bDeferDetailsRefresh)
{
	if (!TypeAsset || !NodeGraph)
	{
		return false;
	}

	const FProperty* EffectiveProp = PropertyChangedEvent.MemberProperty
		? PropertyChangedEvent.MemberProperty
		: (PropertyThatChanged ? PropertyThatChanged : PropertyChangedEvent.Property);
	const FName MemberName = EffectiveProp ? EffectiveProp->GetFName() : NAME_None;
	if (MemberName.IsNone())
	{
		return false;
	}

	if (UComposableCameraNodeGraphNode* SelectedCameraNode = Cast<UComposableCameraNodeGraphNode>(CurrentDetailsObject.Get()))
	{
		if (SelectedCameraNode->NodeTemplate
			&& SelectedCameraNode->NodeTemplate->IsA<UComposableCameraSubGraphNode>()
			&& (MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraSubGraphNode, SubGraphAsset)
				|| MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraConditionalSubGraphNode, FalseSubGraphAsset)))
		{
			{
				FComposableCameraDetailsRebuildScope RebuildScope(NodeGraph);
				SelectedCameraNode->ReconstructPins(/*bPreservePinDefaults=*/true);
			}
			NodeGraph->SyncAndNotifyGraphChanged();
			RefreshBuildMessagesTab();
			if (bDeferDetailsRefresh)
			{
				bPendingDetailsRefreshAfterNotifyHook = true;
			}
			else if (NodeDetailsView.IsValid())
			{
				NodeDetailsView->ForceRefresh();
			}
			return true;
		}
		return false;
	}

	if (CurrentDetailsObject.Get() != TypeAsset)
	{
		return false;
	}

	// Issue 2: When InternalVariables or ExposedVariables changes (name, type,
	// etc.), refresh every Get/Set variable graph node that references a
	// variable from either array. Identity is GUID-based, so renames survive
	// and the node's title / pin type will pick up the new values via
	// FindVariable() - which now searches both arrays uniformly.
	// Runs inside Details' already-open transaction via NotifyPostChange so
	// property mutation + pin reconstruction + graph sync land in ONE atomic
	// Undo transaction without splitting Undo history.
	const bool bInternalVarsEdit = (MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, InternalVariables));
	const bool bExposedVarsEdit = (MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, ExposedVariables));
	const bool bExposedParamsEdit = (MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, ExposedParameters));
	if (bInternalVarsEdit || bExposedVarsEdit)
	{
		{
			FComposableCameraDetailsRebuildScope RebuildScope(NodeGraph);
			for (UEdGraphNode* GraphNode : NodeGraph->Nodes)
			{
				if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(GraphNode))
				{
					// ReconstructPins is wire-preserving (see the matching fix for
					// Issue 4), so wires survive unless the variable's type actually
					// changed - in which case we deliberately drop the incompatible
					// link.
					VarNode->ReconstructPins();
				}
			}
		}

		// Persist the refreshed layout back to the type asset. This is a no-op
		// for the variable records themselves (names/types live on
		// InternalVariables / ExposedVariables, not on the records) but it
		// keeps the editor in sync with any side-effects of the reconstruct.
		NodeGraph->SyncAndNotifyGraphChanged();
		return true;
	}
	if (bExposedParamsEdit)
	{
		{
			FComposableCameraDetailsRebuildScope RebuildScope(NodeGraph);
			for (UEdGraphNode* GraphNode : NodeGraph->Nodes)
			{
				if (UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(GraphNode))
				{
					CameraNode->ReconstructPins(/*bPreservePinDefaults=*/true);
				}
			}
		}

		NodeGraph->SyncAndNotifyGraphChanged();
		return true;
	}

	return false;
}

// Graph Editor Commands 


void FComposableCameraTypeAssetEditorToolkit::RefreshBuildMessagesTab()
{
	if (TabManager.IsValid())
	{
		if (TSharedPtr<SDockTab> BuildTab = TabManager->FindExistingLiveTab(BuildMessagesTabId))
		{
			BuildTab->SetContent(BuildBuildMessagesWidget());
		}
	}
}

void FComposableCameraTypeAssetEditorToolkit::OnBuild()
{
#if WITH_EDITOR
	if (TypeAsset)
	{
		if (NodeGraph)
		{
			NodeGraph->SyncToTypeAsset(/*bLogBuildResult=*/true);
		}
		else
		{
			TypeAsset->Build(/*bLogResult=*/true);
		}

		RefreshBuildMessagesTab();
	}
#endif
}

// Widget Builders 

TSharedRef<SWidget> FComposableCameraTypeAssetEditorToolkit::BuildBuildMessagesWidget()
{
	TSharedRef<SVerticalBox> VBox = SNew(SVerticalBox);

#if WITH_EDITORONLY_DATA
	if (!TypeAsset)
	{
		return SNew(STextBlock)
			.Text(LOCTEXT("NoBuildData", "No type asset loaded."))
			.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"));
	}

	// Status header with icon 

	FText StatusText;
	FSlateColor StatusColor;
	const FSlateBrush* StatusIcon = nullptr;
	switch (TypeAsset->BuildStatus)
	{
	case EComposableCameraBuildStatus::NotBuilt:
		StatusText = LOCTEXT("StatusNotBuilt", "Not Built");
		StatusColor = FSlateColor(FLinearColor(0.5f, 0.5f, 0.5f));
		StatusIcon = FAppStyle::GetBrush("Icons.Help");
		break;
	case EComposableCameraBuildStatus::Success:
		StatusText = FText::Format(LOCTEXT("StatusSuccessFmt", "Build Succeeded ({0} nodes, {1} connections)"),
			FText::AsNumber(TypeAsset->NodeTemplates.Num()),
			FText::AsNumber(TypeAsset->PinConnections.Num()));
		StatusColor = FSlateColor(FLinearColor(0.0f, 0.8f, 0.2f));
		StatusIcon = FAppStyle::GetBrush("Icons.SuccessWithColor");
		break;
	case EComposableCameraBuildStatus::SuccessWithWarnings:
		StatusText = FText::Format(LOCTEXT("StatusWarningsFmt", "Build Succeeded with {0} Warning(s)"),
			FText::AsNumber(TypeAsset->BuildMessages.Num()));
		StatusColor = FSlateColor(FLinearColor(1.0f, 0.8f, 0.0f));
		StatusIcon = FAppStyle::GetBrush("Icons.WarningWithColor");
		break;
	case EComposableCameraBuildStatus::Failed:
	{
		int32 ErrorCount = 0;
		for (const FComposableCameraBuildMessage& Msg: TypeAsset->BuildMessages)
		{
			if (Msg.Severity >= 2) { ++ErrorCount; }
		}
		StatusText = FText::Format(LOCTEXT("StatusFailedFmt", "Build Failed ({0} Error(s))"),
			FText::AsNumber(ErrorCount));
		StatusColor = FSlateColor(FLinearColor(1.0f, 0.15f, 0.15f));
		StatusIcon = FAppStyle::GetBrush("Icons.ErrorWithColor");
		break;
	}
	}

	VBox->AddSlot()
	.AutoHeight()
	.Padding(6.0f, 4.0f)
	[SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.0f, 0.0f, 6.0f, 0.0f)
		[SNew(SImage)
			.Image(StatusIcon)
			.DesiredSizeOverride(FVector2D(16.0f, 16.0f))]
		+ SHorizontalBox::Slot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[SNew(STextBlock)
			.Text(StatusText)
			.Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
			.ColorAndOpacity(StatusColor)]];

	// Separator 

	if (TypeAsset->BuildMessages.Num() > 0)
	{
		VBox->AddSlot()
		.AutoHeight()
		.Padding(6.0f, 0.0f)
		[SNew(SSeparator)];
	}

	// Messages 

	if (TypeAsset->BuildMessages.Num() == 0 && TypeAsset->BuildStatus != EComposableCameraBuildStatus::NotBuilt)
	{
		VBox->AddSlot()
		.AutoHeight()
		.Padding(10.0f, 4.0f)
		[SNew(STextBlock)
			.Text(LOCTEXT("NoMessages", "No issues found."))
			.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
			.ColorAndOpacity(FSlateColor(FLinearColor(0.5f, 0.5f, 0.5f)))];
	}
	else
	{
		for (const FComposableCameraBuildMessage& Msg: TypeAsset->BuildMessages)
		{
			FSlateColor MsgColor;
			const FSlateBrush* MsgIcon = nullptr;
			switch (Msg.Severity)
			{
			case 0:
				MsgColor = FSlateColor(FLinearColor(0.7f, 0.7f, 0.7f));
				MsgIcon = FAppStyle::GetBrush("Icons.Info");
				break;
			case 1:
				MsgColor = FSlateColor(FLinearColor(1.0f, 0.85f, 0.0f));
				MsgIcon = FAppStyle::GetBrush("Icons.Warning");
				break;
			default:
				MsgColor = FSlateColor(FLinearColor(1.0f, 0.3f, 0.3f));
				MsgIcon = FAppStyle::GetBrush("Icons.Error");
				break;
			}

			TSharedRef<SWidget> RowContent = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Top)
				.Padding(0.0f, 1.0f, 6.0f, 0.0f)
				[SNew(SImage)
					.Image(MsgIcon)
					.DesiredSizeOverride(FVector2D(14.0f, 14.0f))
					.ColorAndOpacity(MsgColor)]
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[SNew(STextBlock)
					.Text(Msg.Message)
					.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
					.ColorAndOpacity(MsgColor)
					.AutoWrapText(true)];

			if (Msg.NodeIndex != INDEX_NONE)
			{
				const int32 TargetNodeIndex = Msg.NodeIndex;
				const bool bTargetIsCompute = Msg.bIsComputeChain;
				TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = SharedThis(this);
				RowContent = SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.ContentPadding(FMargin(0.0f))
					.ToolTipText(LOCTEXT("JumpToBuildMessageNodeTooltip", "Click to focus the offending node in the Node Graph."))
					.OnClicked_Lambda([WeakToolkit, TargetNodeIndex, bTargetIsCompute]() -> FReply
					{
						if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = WeakToolkit.Pin())
						{
							if (Toolkit->NodeGraph && Toolkit->GraphEditorWidget.IsValid())
							{
								for (UEdGraphNode* GraphNode : Toolkit->NodeGraph->Nodes)
								{
									if (UComposableCameraNodeGraphNode* CameraGraphNode = Cast<UComposableCameraNodeGraphNode>(GraphNode))
									{
										const bool bIsCompute = CameraGraphNode->NodeTemplate && CameraGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>();
										if (CameraGraphNode->NodeIndex == TargetNodeIndex && bIsCompute == bTargetIsCompute)
										{
											Toolkit->GraphEditorWidget->JumpToNode(CameraGraphNode, /*bRequestRename=*/false, /*bSelectNode=*/true);
											break;
										}
									}
								}
							}
						}
						return FReply::Handled();
					})
					[RowContent];
			}

			VBox->AddSlot()
			.AutoHeight()
			.Padding(10.0f, 2.0f)
			[RowContent];
		}
	}
#endif

	return SNew(SScrollBox)
		+ SScrollBox::Slot()
		[VBox];
}

// Runtime Debug Monitoring 

void FComposableCameraTypeAssetEditorToolkit::OnBlueprintCompiled()
{
	if (!NodeGraph || !TypeAsset)
	{
		return;
	}

	bool bHasBlueprintNode = false;
	for (UEdGraphNode* EdNode : NodeGraph->Nodes)
	{
		const UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(EdNode);
		if (!GraphNode)
		{
			continue;
		}
		if (GraphNode->NodeTemplate && !GraphNode->NodeTemplate->GetClass()->HasAnyClassFlags(CLASS_Native))
		{
			bHasBlueprintNode = true;
			break;
		}
	}
	if (!bHasBlueprintNode)
	{
		for (const TObjectPtr<UComposableCameraCameraNodeBase>& Tmpl : TypeAsset->NodeTemplates)
		{
			if (Tmpl && !Tmpl->GetClass()->HasAnyClassFlags(CLASS_Native))
			{
				bHasBlueprintNode = true;
				break;
			}
		}
		if (!bHasBlueprintNode)
		{
			for (const TObjectPtr<UComposableCameraComputeNodeBase>& Tmpl : TypeAsset->ComputeNodeTemplates)
			{
				if (Tmpl && !Tmpl->GetClass()->HasAnyClassFlags(CLASS_Native))
				{
					bHasBlueprintNode = true;
					break;
				}
			}
		}
	}
	if (!bHasBlueprintNode)
	{
		return;
	}

	// Re-hydrate Transient GraphNode->NodeTemplate pointers from freshly reinstanced TypeAsset arrays,
	// falling back to RebuildFromTypeAsset if hydration cannot resolve every template.
	if (!NodeGraph->HydrateFromTypeAsset())
	{
		NodeGraph->RebuildFromTypeAsset();
	}
	{
		FComposableCameraDetailsRebuildScope RebuildScope(NodeGraph);
		for (UEdGraphNode* EdNode : NodeGraph->Nodes)
		{
			UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(EdNode);
			if (GraphNode && GraphNode->NodeTemplate
				&& !GraphNode->NodeTemplate->GetClass()->HasAnyClassFlags(CLASS_Native))
			{
				GraphNode->ReconstructPins(/*bPreservePinDefaults=*/true);
			}
		}
	}

	NodeGraph->SyncToTypeAsset();
	NodeGraph->NotifyGraphChanged();
	ReconcileSelectionAndDetails();
	if (TabManager.IsValid())
	{
		if (TSharedPtr<SDockTab> BuildTab = TabManager->FindExistingLiveTab(BuildMessagesTabId))
		{
			BuildTab->SetContent(BuildBuildMessagesWidget());
		}
	}
	if (NodeDetailsView.IsValid())
	{
		NodeDetailsView->ForceRefresh();
	}
}

#undef LOCTEXT_NAMESPACE
