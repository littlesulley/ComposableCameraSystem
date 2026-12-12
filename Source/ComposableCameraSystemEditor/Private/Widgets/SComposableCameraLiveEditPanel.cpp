// Copyright 2026 Sulley. All Rights Reserved.

#include "Widgets/SComposableCameraLiveEditPanel.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Application/SlateApplication.h"
#include "Fonts/FontMeasure.h"
#include "IDetailsView.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Modules/ModuleManager.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "PropertyEditorModule.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/AppStyle.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SComposableCameraLiveEditPanel"

void SComposableCameraLiveEditPanel::Construct(const FArguments& /*InArgs*/)
{
	constexpr float ActionButtonWidth = 132.f;
	constexpr float ActionButtonHeight = 28.f;
	const FMargin ActionButtonPadding(8, 4);
	CameraLabel = LOCTEXT("ChooseCamera", "Choose PIE camera");
	RuntimeParameterLabel = LOCTEXT("RuntimeParameters", "Runtime Parameters");
	NodeChainGraph = NewObject<UComposableCameraNodeGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	NodeChainGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	NodeChainGraph->bEditable = false;
	SGraphEditor::FGraphEditorEvents GraphEvents;
	GraphEvents.OnSelectionChanged = SGraphEditor::FOnSelectionChanged::CreateSP(this, &SComposableCameraLiveEditPanel::OnNodeSelectionChanged);
	FGraphAppearanceInfo GraphAppearance;
	GraphAppearance.InstructionText = LOCTEXT("EmptyChain", "Choose a PIE camera with a connected Start chain.");
	PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddRaw(this, &SComposableCameraLiveEditPanel::OnObjectPropertyChanged);
	PIEStartedHandle = FEditorDelegates::PostPIEStarted.AddRaw(this, &SComposableCameraLiveEditPanel::OnPIEStarted);
	PIEEndingHandle = FEditorDelegates::PrePIEEnded.AddRaw(this, &SComposableCameraLiveEditPanel::OnPIEEnding);
	Session.OnSessionInvalidated.BindSP(this, &SComposableCameraLiveEditPanel::OnSessionInvalidated);
	const TWeakPtr<SComposableCameraLiveEditPanel> WeakPanel = SharedThis(this);
	auto ResolveBoundTypeAsset = [WeakPanel]() -> UComposableCameraTypeAsset*
	{
		const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
		if (!Self.IsValid())
		{
			return nullptr;
		}
		if (const UComposableCameraInstance* LiveCam = Self->Session.GetCamera())
		{
			if (UComposableCameraTypeAsset* LiveAsset = LiveCam->GetSourceTypeAsset())
			{
				return LiveAsset;
			}
		}
		return Self->LastBoundSourceAsset.Get();
	};
	ChildSlot
	[
		SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
		[SNew(STextBlock).AutoWrapText(true).ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("Intro", "Select a node to tune its runtime parameters. Apply to Asset keeps edited defaults; save the asset afterward."))]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 0, 0, 8)
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot().FillWidth(1).VAlign(VAlign_Center).Padding(0, 0, 12, 0)
			[
				SNew(SComboButton).IsEnabled_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					return Self.IsValid() && !Self->Session.HasChanges();
				})
				.ToolTipText(LOCTEXT("CameraScope", "Apply or Reset pending values before switching PIE cameras."))
				.OnGetMenuContent(this, &SComposableCameraLiveEditPanel::BuildCameraMenu)
				.ButtonContent()[SNew(STextBlock).Text_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					return Self.IsValid() ? Self->CameraLabel : FText::GetEmpty();
				})]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(SBox).WidthOverride(ActionButtonWidth).HeightOverride(ActionButtonHeight)
				[
				SNew(SButton)
				.Tag(TEXT("LiveEdit.ToggleMute")).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.ContentPadding(ActionButtonPadding)
				.ToolTipText(LOCTEXT("ToggleMuteTip", "Mute / bypass the selected node live in PIE without reactivating the camera (Shortcut: D)."))
				.IsEnabled_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					return Self.IsValid() && Self->Session.IsLive() && Self->Session.GetSelectedNodeIndex() != INDEX_NONE;
				})
				.Text_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					if (!Self.IsValid())
					{
						return LOCTEXT("MuteNodeBtn", "Mute Node (D)");
					}
					const int32 SelIdx = Self->Session.GetSelectedNodeIndex();
					return (SelIdx != INDEX_NONE && Self->Session.IsNodeMuted(SelIdx))
						? LOCTEXT("UnmuteNodeBtn", "Unmute Node (D)")
						: LOCTEXT("MuteNodeBtn", "Mute Node (D)");
				})
				.OnClicked_Lambda([WeakPanel]()
				{
					if (const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin())
					{
						FString Reason;
						Self->Session.ToggleSelectedNodeMuted(Reason);
						Self->Status = FText::FromString(Reason);
						Self->RefreshDescriptions();
					}
					return FReply::Handled();
				})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(SBox).WidthOverride(ActionButtonWidth).HeightOverride(ActionButtonHeight)
				[
				SNew(SButton).Text(LOCTEXT("OpenAsset", "Open Asset")).ContentPadding(ActionButtonPadding)
				.Tag(TEXT("LiveEdit.OpenAsset")).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.ToolTipText(LOCTEXT("OpenAssetTip", "Open the bound Camera Type Asset in the Type Asset Editor."))
				.IsEnabled_Lambda([ResolveBoundTypeAsset]() { return IsValid(ResolveBoundTypeAsset()); })
				.OnClicked_Lambda([ResolveBoundTypeAsset]()
				{
					if (UComposableCameraTypeAsset* Asset = ResolveBoundTypeAsset(); IsValid(Asset) && GEditor)
					{
						if (UAssetEditorSubsystem* AssetEditorSub = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
						{
							AssetEditorSub->OpenEditorForAsset(Asset);
						}
					}
					return FReply::Handled();
				})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0, 0, 8, 0)
			[
				SNew(SBox).WidthOverride(ActionButtonWidth).HeightOverride(ActionButtonHeight)
				[
				SNew(SButton).ButtonColorAndOpacity(FLinearColor(0.025f, 0.24f, 0.62f))
				.Tag(TEXT("LiveEdit.ApplyToAsset")).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.IsEnabled_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					return Self.IsValid() && Self->Session.HasChanges();
				})
				.ForegroundColor(FLinearColor::White).ContentPadding(ActionButtonPadding).Text(LOCTEXT("Apply", "Apply to Asset"))
				.ToolTipText(LOCTEXT("ApplyTip", "Commit all edited node defaults in one Undo transaction. Trial stays active until Reset."))
				.OnClicked_Lambda([WeakPanel]()
				{
					if (const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin())
					{
						FString Reason;
						Self->Session.ApplyToAsset(Reason);
						Self->Status = FText::FromString(Reason);
						Self->RefreshDescriptions();
					}
					return FReply::Handled();
				})
				]
			]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[
				SNew(SBox).WidthOverride(ActionButtonWidth).HeightOverride(ActionButtonHeight)
				[
				SNew(SButton).Text(LOCTEXT("Reset", "Reset Trial")).ContentPadding(ActionButtonPadding)
				.Tag(TEXT("LiveEdit.ResetTrial")).HAlign(HAlign_Center).VAlign(VAlign_Center)
				.IsEnabled_Lambda([WeakPanel]()
				{
					const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
					return Self.IsValid() && Self->Session.HasOverrides();
				})
				.OnClicked_Lambda([WeakPanel]()
				{
					if (const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin())
					{
						Self->Status = Self->Session.Reset() ? LOCTEXT("ResetDone", "Trial cleared. Current graph / Modifier drivers restored.")
							: LOCTEXT("ResetBlocked", "Runtime node unavailable. Pending values retained.");
						for (const auto& Panel : Self->NodePanels) Panel->Details->ForceRefresh();
						Self->RefreshDescriptions();
					}
					return FReply::Handled();
				})
				]
			]
		]
		+ SVerticalBox::Slot().FillHeight(1)
		[
			SNew(SSplitter).Orientation(Orient_Vertical).PhysicalSplitterHandleSize(4).HitDetectionSplitterHandleSize(6)
			+ SSplitter::Slot().Value(0.35f).MinSize(140)
			[
				SNew(SBorder).BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder")).Padding(6)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(4, 2, 4, 6)
					[SNew(STextBlock).Font(FAppStyle::GetFontStyle("NormalFontBold")).Text(LOCTEXT("NodeChain", "Node Chain (Click Node to Select — Topology Read-Only)"))]
					+ SVerticalBox::Slot().FillHeight(1)
					[
						SAssignNew(NodeChainEditor, SGraphEditor).GraphToEdit(NodeChainGraph).GraphEvents(GraphEvents)
						.IsEditable(false).ShowGraphStateOverlay(false).Appearance(GraphAppearance)
					]
				]
			]
			+ SSplitter::Slot().Value(0.65f).MinSize(160)
			[
				SNew(SBorder).BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder")).Padding(6)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(4, 2, 4, 6)
					[SNew(STextBlock).AutoWrapText(true).Font(FAppStyle::GetFontStyle("NormalFontBold"))
						.ToolTipText_Lambda([WeakPanel]()
						{
							const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
							return Self.IsValid() ? Self->PropertyDescriptions : FText::GetEmpty();
						})
						.Text_Lambda([WeakPanel]()
						{
							const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
							return Self.IsValid() ? Self->RuntimeParameterLabel : FText::GetEmpty();
						})]
					+ SVerticalBox::Slot().FillHeight(1)[SAssignNew(ParameterHost, SBox)]
				]
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0, 6, 0, 0)
		[SNew(STextBlock).AutoWrapText(true).Text_Lambda([WeakPanel]()
		{
			const TSharedPtr<SComposableCameraLiveEditPanel> Self = WeakPanel.Pin();
			return Self.IsValid() ? Self->Status : FText::GetEmpty();
		})]
	];
	RebuildNodePanels();
	TryAutoBindCamera();
	RefreshDescriptions();
}

SComposableCameraLiveEditPanel::~SComposableCameraLiveEditPanel()
{
	Session.OnSessionInvalidated.Unbind();
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
	FEditorDelegates::PostPIEStarted.Remove(PIEStartedHandle);
	FEditorDelegates::PrePIEEnded.Remove(PIEEndingHandle);
	for (const auto& Panel : NodePanels)
	{
		Panel->Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible());
		Panel->Details->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly());
		Panel->Details->SetObject(nullptr);
	}
}

void SComposableCameraLiveEditPanel::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(NodeChainGraph);
}

const FProperty* SComposableCameraLiveEditPanel::FindTopProperty(const FPropertyAndParent& Property)
{
	for (int32 Index = Property.ParentProperties.Num() - 1; Index >= 0; --Index)
		if (FComposableCameraLiveEditSession::IsLiveEditProperty(Property.ParentProperties[Index])) return Property.ParentProperties[Index];
	return &Property.Property;
}

TSharedRef<SWidget> SComposableCameraLiveEditPanel::BuildCameraMenu()
{
	FMenuBuilder Menu(true, nullptr);
	int32 Count = 0;
	if (GEngine)
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			UWorld* World = Context.World();
			if (!World || World->WorldType != EWorldType::PIE || World->bIsTearingDown) continue;
			Menu.BeginSection(NAME_None, FText::FromString(World->GetName()));
			for (TObjectIterator<UComposableCameraInstance> It; It; ++It)
			{
				UComposableCameraInstance* Instance = *It;
				if (!IsValid(Instance) || Instance->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
					|| Instance->IsRetired() || Instance->GetWorld() != World || !Instance->GetSourceTypeAsset())
				{
					continue;
				}
				const TWeakObjectPtr<UComposableCameraInstance> WeakCamera(Instance);
				const FString Label = FString::Printf(TEXT("%s (%s)"), *Instance->GetSourceTypeAsset()->GetName(), *Instance->GetName());
				Menu.AddMenuEntry(FText::FromString(Label), FText::FromString(Instance->GetSourceTypeAsset()->GetPathName()), FSlateIcon(),
					FUIAction(FExecuteAction::CreateSP(this, &SComposableCameraLiveEditPanel::SelectCamera, WeakCamera)));
				++Count;
			}
			Menu.EndSection();
		}
	if (!Count) Menu.AddMenuEntry(LOCTEXT("NoCamera", "Start PIE and activate a camera"), FText(), FSlateIcon(), FUIAction());
	return Menu.MakeWidget();
}

void SComposableCameraLiveEditPanel::SelectCamera(TWeakObjectPtr<UComposableCameraInstance> Camera)
{
	if (Camera.IsValid() && Session.GetCamera() == Camera.Get()) return;
	if (!Session.BindCamera(Camera.Get())) { Status = LOCTEXT("CannotSwitch", "Camera unavailable, or pending defaults need Apply / Reset before switching."); return; }
	bAllowAutoRebind = true;
	LastBoundSourceAsset = Camera->GetSourceTypeAsset();
	const FString InstanceLabel = Camera->GetSourceTypeAsset()
		? FString::Printf(TEXT("%s (%s)"), *Camera->GetSourceTypeAsset()->GetName(), *Camera->GetName())
		: Camera->GetName();
	CameraLabel = FText::FromString(Camera->GetWorld()->GetName() + TEXT(" / ") + InstanceLabel);
	Status = FText();
	RebuildNodePanels();
	RefreshDescriptions();
}

void SComposableCameraLiveEditPanel::TryAutoBindCamera()
{
	if (!bAllowAutoRebind || Session.IsLive() || Session.HasChanges() || !GEngine)
	{
		return;
	}
	TArray<UComposableCameraInstance*> AllLive;
	TArray<UComposableCameraInstance*> MatchingAssetLive;
	const UComposableCameraTypeAsset* PreferredAsset = LastBoundSourceAsset.Get();
	for (const FWorldContext& Context : GEngine->GetWorldContexts())
	{
		UWorld* World = Context.World();
		if (!World || World->WorldType != EWorldType::PIE || World->bIsTearingDown)
		{
			continue;
		}
		for (TObjectIterator<UComposableCameraInstance> It; It; ++It)
		{
			UComposableCameraInstance* Instance = *It;
			if (!IsValid(Instance) || Instance->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
				|| Instance->IsRetired() || Instance->GetWorld() != World || !Instance->GetSourceTypeAsset())
			{
				continue;
			}
			AllLive.Add(Instance);
			if (PreferredAsset && Instance->GetSourceTypeAsset() == PreferredAsset)
			{
				MatchingAssetLive.Add(Instance);
			}
		}
	}
	if (MatchingAssetLive.Num() == 1)
	{
		const bool bWasPreviouslyBound = Session.GetCamera() != nullptr;
		SelectCamera(MatchingAssetLive[0]);
		if (bWasPreviouslyBound && Session.IsLive())
		{
			Status = LOCTEXT("AutoRebound", "Camera reactivated; rebound to active PIE instance.");
		}
	}
	else if (!PreferredAsset && AllLive.Num() == 1)
	{
		SelectCamera(AllLive[0]);
	}
}

void SComposableCameraLiveEditPanel::OnSessionInvalidated()
{
	// Synchronously detach any stale/reinstanced EditingNode pointers from live IDetailsViews;
	// Tick() / RefreshDescriptions() detects ObservedSessionRevision != Session.GetSessionRevision()
	// and rebuilds the Details panels cleanly.
	for (const auto& Panel : NodePanels)
	{
		if (Panel.IsValid() && Panel->Details.IsValid())
		{
			Panel->Details->SetObject(nullptr);
		}
	}
}

void SComposableCameraLiveEditPanel::RebuildNodePanels()
{
	ObservedSessionRevision = Session.GetSessionRevision();
	TGuardValue<bool> SelectionGuard(bUpdatingNodeSelection, true);
	NodeChainEditor->ClearSelectionSet();
	ParameterHost->SetContent(SNullWidget::NullWidget);
	for (const auto& Panel : NodePanels)
	{
		Panel->Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible());
		Panel->Details->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly());
		Panel->Details->SetObject(nullptr);
	}
	NodePanels.Reset();
	SelectedPanelIndex = INDEX_NONE;
	NodeChainGraph->Nodes.Reset();
	const TArray<int32> NodeIndices = Session.GetNodeIndices();
	UEdGraphPin* PreviousOutput = nullptr;
	int32 NodeX = 40;
	const auto AddChainNode = [this, &NodeX](UComposableCameraGraphNodeBase* Node)
	{
		Node->CreateNewGuid();
		Node->NodePosX = NodeX;
		Node->NodePosY = 32;
		NodeChainGraph->AddNode(Node, false, false);
		const FSlateFontInfo& TitleFont = FAppStyle::GetWidgetStyle<FTextBlockStyle>("Graph.Node.NodeTitle").Font;
		const double TitleWidth = (FSlateApplication::IsInitialized() && FSlateApplication::Get().GetRenderer())
			? FSlateApplication::Get().GetRenderer()->GetFontMeasureService()->Measure(Node->GetNodeTitle(ENodeTitleType::FullTitle), TitleFont).X
			: 220.0;
		NodeX += FMath::Max(220, FMath::CeilToInt(TitleWidth + 100)) + 40;
	};
	if (!NodeIndices.IsEmpty())
	{
		auto* Start = NewObject<UComposableCameraStartGraphNode>(NodeChainGraph, NAME_None, RF_Transient);
		Start->AllocateDefaultPins();
		AddChainNode(Start);
		PreviousOutput = Start->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	}
	for (int32 Index : NodeIndices)
	{
		auto* EditingNode = Session.GetEditingNode(Index);
		if (!IsValid(EditingNode)) continue;
		auto Panel = MakeShared<FNodePanel>();
		Panel->Index = Index;
		Panel->Label = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(EditingNode->GetClass());
		FDetailsViewArgs Args;
		Args.bAllowSearch = true;
		Args.bUpdatesFromSelection = false;
		Args.bLockable = false;
		Args.bHideSelectionTip = true;
		Args.DefaultsOnlyVisibility = EEditDefaultsOnlyNodeVisibility::Show;
		Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		Panel->Details = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor")).CreateDetailView(Args);
		Panel->Details->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Property)
		{ return FComposableCameraLiveEditSession::IsLiveEditProperty(FindTopProperty(Property)); }));
		const TWeakPtr<FNodePanel> WeakPanel = Panel;
		Panel->Details->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateLambda([WeakPanel](const FPropertyAndParent& Property)
		{
			auto Row = WeakPanel.Pin();
			return !Row || !Row->EditableProperties.Contains(FindTopProperty(Property)->GetFName());
		}));
		NodePanels.Add(Panel);
		Session.SelectNode(Index);
		for (TFieldIterator<FProperty> It(EditingNode->GetClass()); It; ++It)
		{
			FString Reason;
			if (Session.CanEditProperty(It->GetFName(), Reason)) Panel->EditableProperties.Add(It->GetFName());
		}
		Panel->Details->SetObject(EditingNode, true);
		auto* ChainNode = NewObject<UComposableCameraNodeGraphNode>(NodeChainGraph, NAME_None, RF_Transient);
		ChainNode->NodeTemplate = EditingNode;
		ChainNode->NodeIndex = Index;
		// This graph is an exec-only presentation. Parameters live in the lower section.
		FEdGraphPinType ExecType;
		ExecType.PinCategory = UEdGraphSchema_K2::PC_Exec;
		UEdGraphPin* Input = ChainNode->CreatePin(EGPD_Input, ExecType, UComposableCameraGraphNodeBase::PN_ExecIn);
		UEdGraphPin* Output = ChainNode->CreatePin(EGPD_Output, ExecType, UComposableCameraGraphNodeBase::PN_ExecOut);
		Input->PinFriendlyName = Output->PinFriendlyName = LOCTEXT("ChainExecLabel", "");
		if (PreviousOutput) PreviousOutput->MakeLinkTo(Input);
		PreviousOutput = Output;
		AddChainNode(ChainNode);
	}
	if (PreviousOutput)
	{
		auto* Output = NewObject<UComposableCameraOutputGraphNode>(NodeChainGraph, NAME_None, RF_Transient);
		Output->AllocateDefaultPins();
		PreviousOutput->MakeLinkTo(Output->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input));
		AddChainNode(Output);
	}
	NodeChainGraph->NotifyGraphChanged();
	NodeChainEditor->SetViewLocation(FVector2f::ZeroVector, 1.f);
	if (!NodePanels.IsEmpty())
	{
		NodeChainEditor->SetNodeSelection(NodeChainGraph->Nodes[1], true);
		ShowNodeParameters(0);
	}
	else ShowNodeParameters(INDEX_NONE);
}

void SComposableCameraLiveEditPanel::OnNodeSelectionChanged(const FGraphPanelSelectionSet& Selection)
{
	if (bUpdatingNodeSelection) return;
	int32 PanelIndex = INDEX_NONE;
	UComposableCameraNodeGraphNode* SelectedNode = nullptr;
	for (UObject* Object : Selection)
	{
		auto* Node = Cast<UComposableCameraNodeGraphNode>(Object);
		if (!Node || Node->GetGraph() != NodeChainGraph) continue;
		const int32 Candidate = NodePanels.IndexOfByPredicate([Node](const auto& Panel) { return Panel->Index == Node->NodeIndex; });
		if (Candidate == INDEX_NONE) continue;
		PanelIndex = Candidate;
		SelectedNode = Node;
		if (Candidate != SelectedPanelIndex) break;
	}
	if (SelectedNode && Selection.Num() > 1)
	{
		TGuardValue<bool> SelectionGuard(bUpdatingNodeSelection, true);
		NodeChainEditor->ClearSelectionSet();
		NodeChainEditor->SetNodeSelection(SelectedNode, true);
	}
	ShowNodeParameters(PanelIndex);
}

void SComposableCameraLiveEditPanel::ShowNodeParameters(int32 PanelIndex)
{
	SelectedPanelIndex = NodePanels.IsValidIndex(PanelIndex) ? PanelIndex : INDEX_NONE;
	if (SelectedPanelIndex == INDEX_NONE)
	{
		RuntimeParameterLabel = LOCTEXT("RuntimeParameters", "Runtime Parameters");
		ParameterHost->SetContent(SNew(STextBlock).AutoWrapText(true)
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Text(LOCTEXT("SelectNode", "Select a camera node in the chain to inspect its parameters.")));
		return;
	}
	const auto& Panel = NodePanels[SelectedPanelIndex];
	if (Session.IsLive()) Session.SelectNode(Panel->Index);
	RuntimeParameterLabel = Panel->Label;
	ParameterHost->SetContent(Panel->Details.ToSharedRef());
	RefreshDescriptions();
}

void SComposableCameraLiveEditPanel::OnObjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event)
{
	const FProperty* Property = Event.MemberProperty ? Event.MemberProperty : Event.Property;
	if (!Property) return;
	FName Name = Property->GetFName();
	const int32 Index = Session.FindEditingNode(Object, Name);
	if (Index == INDEX_NONE || !Session.SelectNode(Index)) return;
	FString Reason;
	Status = Session.ApplyProperty(Name, Reason) ? LOCTEXT("TrialApplied", "Trial active. Apply to Asset keeps defaults; Reset resumes current drivers.") : FText::FromString(Reason);
}

void SComposableCameraLiveEditPanel::OnPIEStarted(bool /*bSimulating*/)
{
	bAllowAutoRebind = true;
	TryAutoBindCamera();
	RefreshDescriptions();
}

void SComposableCameraLiveEditPanel::OnPIEEnding(bool /*bSimulating*/)
{
	bAllowAutoRebind = false;
	Session.DetachRuntime();
	Status = Session.HasChanges()
		? LOCTEXT("PendingAfterPIE", "PIE ended (parameters read-only). Pending defaults remain available for Apply to Asset.")
		: LOCTEXT("PIEEnded", "PIE ended (parameters read-only). Start PIE or choose a camera in the next session.");
	RefreshDescriptions();
}

void SComposableCameraLiveEditPanel::RefreshDescriptions()
{
	if (ObservedSessionRevision != Session.GetSessionRevision())
	{
		RebuildNodePanels();
	}
	const bool bLive = Session.IsLive();
	if (!bLive && Session.GetCamera() != nullptr)
	{
		// Bound camera retired mid-PIE: detach runtime pointers and strip PIE world actor
		// references from FGCObject-rooted proxy nodes immediately instead of retaining them until PIE ends.
		Session.DetachRuntime();
	}
	PropertyDescriptions = FText::FromString(Session.DescribeProperties());
	if (!bLive && !NodePanels.IsEmpty() && bAllowAutoRebind && Status.IsEmpty())
	{
		Status = Session.HasChanges()
			? LOCTEXT("RetiredWithChanges", "Parameters read-only: bound camera retired in PIE. Apply to Asset or Reset Trial, then choose an active PIE camera.")
			: LOCTEXT("RetiredNoChanges", "Parameters read-only: bound camera retired in PIE. Choose an active PIE camera above.");
	}
	for (const auto& Panel : NodePanels)
	{
		TSet<FName> Editable;
		if (bLive && Session.SelectNode(Panel->Index))
		{
			UComposableCameraCameraNodeBase* EditingNode = Session.GetEditingNode(Panel->Index);
			if (!IsValid(EditingNode))
			{
				continue;
			}
			for (TFieldIterator<FProperty> It(EditingNode->GetClass()); It; ++It)
			{
				FString Reason;
				if (Session.CanEditProperty(It->GetFName(), Reason)) Editable.Add(It->GetFName());
			}
		}
		if (Panel->EditableProperties.Difference(Editable).Num() || Editable.Difference(Panel->EditableProperties).Num())
		{
			Panel->EditableProperties = MoveTemp(Editable);
			Panel->Details->ForceRefresh();
		}
	}
	if (bLive && NodePanels.IsValidIndex(SelectedPanelIndex)) Session.SelectNode(NodePanels[SelectedPanelIndex]->Index);
}

void SComposableCameraLiveEditPanel::Tick(const FGeometry& Geometry, double CurrentTime, float DeltaTime)
{
	SCompoundWidget::Tick(Geometry, CurrentTime, DeltaTime);
	if (ObservedSessionRevision != Session.GetSessionRevision())
	{
		RebuildNodePanels();
		RefreshDescriptions();
		NextRefreshTime = CurrentTime + 0.25;
		return;
	}
	if (CurrentTime >= NextRefreshTime)
	{
		if (bAllowAutoRebind && !Session.IsLive() && !Session.HasChanges())
		{
			TryAutoBindCamera();
		}
		RefreshDescriptions();
		NextRefreshTime = CurrentTime + 0.25;
	}
}

FReply SComposableCameraLiveEditPanel::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::D
		&& !InKeyEvent.IsControlDown()
		&& !InKeyEvent.IsAltDown()
		&& !InKeyEvent.IsCommandDown()
		&& Session.IsLive()
		&& Session.GetSelectedNodeIndex() != INDEX_NONE)
	{
		FString Reason;
		if (Session.ToggleSelectedNodeMuted(Reason))
		{
			Status = FText::FromString(Reason);
			RefreshDescriptions();
			return FReply::Handled();
		}
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}
#undef LOCTEXT_NAMESPACE
