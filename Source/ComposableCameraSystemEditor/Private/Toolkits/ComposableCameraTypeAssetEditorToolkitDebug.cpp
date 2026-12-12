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

void FComposableCameraTypeAssetEditorToolkit::OnPIEStarted(bool bIsSimulating)
{
	bIsPIEActive = true;
	ClearRuntimePreviewer(ERuntimePreviewerStatus::NoCamera);

	// Start the debug ticker - remove any prior handle first so repeated
	// OnPIEStarted calls never leak an orphaned ticker.
	if (DebugTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(DebugTickerHandle);
		DebugTickerHandle.Reset();
	}
	DebugTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
		FTickerDelegate::CreateSP(this, &FComposableCameraTypeAssetEditorToolkit::DebugTick));

	// Auto-bind if exactly one matching camera instance is found.
	TArray<TWeakObjectPtr<UComposableCameraInstance>> Instances = FindMatchingCameraInstances();
	if (Instances.Num() == 1 && Instances[0].IsValid())
	{
		BindToCamera(Instances[0].Get());
	}
}

void FComposableCameraTypeAssetEditorToolkit::OnPIEEnded(bool bIsSimulating)
{
	bIsPIEActive = false;

	// Stop the debug ticker.
	if (DebugTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(DebugTickerHandle);
		DebugTickerHandle.Reset();
	}

	DebuggedCamera.Reset();
	ClearGraphNodeDebugState();
	ClearRuntimePreviewer(ERuntimePreviewerStatus::NoPIE);
}

bool FComposableCameraTypeAssetEditorToolkit::DebugTick(float DeltaTime)
{
	if (!GEditor || !GEditor->PlayWorld)
	{
		ClearGraphNodeDebugState();
		ClearRuntimePreviewer(ERuntimePreviewerStatus::NoPIE);
		return false; // Unregister ticker.
	}

	// If the debugged camera was retired/destroyed mid-PIE, clear and keep ticking.
	if (!DebuggedCamera.IsValid() || DebuggedCamera->IsRetired())
	{
		ClearGraphNodeDebugState();
		ClearRuntimePreviewer(ERuntimePreviewerStatus::NoCamera);
		return true;
	}

	// Pull a debug snapshot from the runtime camera.
	FComposableCameraDebugSnapshot Snapshot = DebuggedCamera->SnapshotDebugState();
	if (!Snapshot.bIsValid)
	{
		ClearGraphNodeDebugState();
		ClearRuntimePreviewer(ERuntimePreviewerStatus::NoCamera);
		return true;
	}

	PushRuntimePreviewData(Snapshot);

	// Push snapshot data into graph nodes by correlating NodeIndex.
	// Also push variable values into Get/Set variable graph nodes.
	if (NodeGraph)
	{
		// Build a quick name -> value lookup for internal + exposed variable values.
		TMap<FName, FString> VarValueMap;
		VarValueMap.Reserve(Snapshot.InternalVariableValues.Num());
		for (const TPair<FName, FString>& Pair: Snapshot.InternalVariableValues)
		{
			VarValueMap.Add(Pair.Key, Pair.Value);
		}

		for (UEdGraphNode* RawNode: NodeGraph->Nodes)
		{
			// Camera nodes: per-node pose, parameters, and output pin values. Runtime debug
			// snapshots only contain CameraNodes; compute nodes have a separate
			// authoring index space and are not per-frame ticked, so do not map
			// them by bare NodeIndex here.
			if (UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(RawNode))
			{
				if (GraphNode->NodeTemplate &&
					GraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
				{
					GraphNode->DebugState.Reset();
					continue;
				}

				const FComposableCameraNodeDebugEntry* MatchingEntry = nullptr;
				for (const FComposableCameraNodeDebugEntry& Entry: Snapshot.NodeEntries)
				{
					if (Entry.NodeIndex == GraphNode->NodeIndex)
					{
						MatchingEntry = &Entry;
						break;
					}
				}

				if (MatchingEntry)
				{
					GraphNode->DebugState.bHasRuntimeData = true;
					GraphNode->DebugState.bIsActive = MatchingEntry->bWasTicked;
					GraphNode->DebugState.PoseAfterNode = MatchingEntry->PoseAfterNode;
					GraphNode->DebugState.ParameterDisplayValues.Reset();
					GraphNode->DebugState.ParameterDisplayValues.Reserve(MatchingEntry->ParameterValues.Num());
					for (const FComposableCameraNodeParameterDebugValue& ParameterValue: MatchingEntry->ParameterValues)
					{
						GraphNode->DebugState.ParameterDisplayValues.Emplace(
							ParameterValue.DisplayName, ParameterValue.Value);
					}
					GraphNode->DebugState.OutputPinDisplayValues.Reset();
					for (const TPair<FName, FString>& PinValue: MatchingEntry->OutputPinValues)
					{
						GraphNode->DebugState.OutputPinDisplayValues.Add(PinValue.Key, PinValue.Value);
					}
				}
				else
				{
					GraphNode->DebugState.Reset();
				}
				continue;
			}

			// Variable nodes: current variable value 
			if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(RawNode))
			{
				if (const FString* Value = VarValueMap.Find(VarNode->VariableName))
				{
					VarNode->DebugState.bIsActive = true;
					VarNode->DebugState.DisplayValue = *Value;
				}
				else
				{
					VarNode->DebugState.Reset();
				}
				continue;
			}
		}
	}

	return true; // Keep ticking.
}

TArray<TWeakObjectPtr<UComposableCameraInstance>> FComposableCameraTypeAssetEditorToolkit::FindMatchingCameraInstances() const
{
	TArray<TWeakObjectPtr<UComposableCameraInstance>> Result;

	if (!TypeAsset || !GEditor)
	{
		UE_LOG(LogComposableCameraSystemEditor, Verbose,
			TEXT("[DebugPicker] Early-out: TypeAsset=%p GEditor=%p"),
			TypeAsset, GEditor);
		return Result;
	}

	UE_LOG(LogComposableCameraSystemEditor, Verbose,
		TEXT("[DebugPicker] Searching for cameras with SourceTypeAsset == '%s' (%p)"),
		*TypeAsset->GetName(), TypeAsset);

	// Collect all PIE/Game worlds. GEditor->PlayWorld is the primary PIE world;
	// we also walk GEngine->GetWorldContexts() to catch multiple-client PIE.
	TArray<UWorld*, TInlineAllocator<4>> PIEWorlds;
	if (GEditor->PlayWorld)
	{
		PIEWorlds.AddUnique(GEditor->PlayWorld);
	}
	for (const FWorldContext& WorldContext: GEngine->GetWorldContexts())
	{
		UWorld* World = WorldContext.World();
		if (World && (WorldContext.WorldType == EWorldType::PIE || WorldContext.WorldType == EWorldType::Game))
		{
			PIEWorlds.AddUnique(World);
		}
	}

	UE_LOG(LogComposableCameraSystemEditor, Verbose,
		TEXT("[DebugPicker] Found %d PIE world(s), PlayWorld=%p"),
		PIEWorlds.Num(), GEditor->PlayWorld.Get());

	for (UWorld* World: PIEWorlds)
	{
		int32 TotalCamerasInWorld = 0;
		for (TObjectIterator<UComposableCameraInstance> It; It; ++It)
		{
			UComposableCameraInstance* Camera = *It;
			if (!IsValid(Camera) || Camera->HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
				|| Camera->IsRetired() || Camera->GetWorld() != World)
			{
				continue;
			}
			++TotalCamerasInWorld;

			UComposableCameraTypeAsset* CamSource = Camera->GetSourceTypeAsset();
			UE_LOG(LogComposableCameraSystemEditor, Verbose,
				TEXT("[DebugPicker] Camera '%s' - SourceTypeAsset='%s' (%p), match=%s"),
				*Camera->GetName(),
				CamSource ? *CamSource->GetName() : TEXT("null"),
				CamSource,
				(CamSource == TypeAsset) ? TEXT("YES") : TEXT("NO"));

			if (CamSource == TypeAsset)
			{
				Result.Add(Camera);
			}
		}

		UE_LOG(LogComposableCameraSystemEditor, Verbose,
			TEXT("[DebugPicker] World '%s': %d total camera(s), %d matched"),
			*World->GetName(), TotalCamerasInWorld, Result.Num());
	}

	return Result;
}

void FComposableCameraTypeAssetEditorToolkit::BindToCamera(UComposableCameraInstance* Camera)
{
	DebuggedCamera = Camera;
	if (!Camera)
	{
		ClearRuntimePreviewer(ERuntimePreviewerStatus::NoCamera);
	}
}

void FComposableCameraTypeAssetEditorToolkit::ClearGraphNodeDebugState()
{
	if (!NodeGraph)
	{
		return;
	}

	for (UEdGraphNode* RawNode: NodeGraph->Nodes)
	{
		if (UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(RawNode))
		{
			GraphNode->DebugState.Reset();
		}
		else if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(RawNode))
		{
			VarNode->DebugState.Reset();
		}
	}

	// No explicit repaint needed - the custom SGraphNode OnPaint overlays are
	// re-evaluated by Slate on the next paint pass automatically.
	if (RuntimeDebugWidget.IsValid())
	{
		RuntimeDebugWidget->Refresh();
	}
}

void FComposableCameraTypeAssetEditorToolkit::ShowRuntimeDebugForNode(
	UComposableCameraNodeGraphNode* GraphNode)
{
	if (!GraphNode || !GraphNode->DebugState.bHasRuntimeData ||
		!GraphNode->DebugState.bIsActive)
	{
		return;
	}

	const TSharedPtr<FTabManager> LocalTabManager = GetTabManager();
	if (!LocalTabManager.IsValid())
	{
		return;
	}

	LocalTabManager->TryInvokeTab(FTabId(RuntimeDebugTabId));
	if (RuntimeDebugWidget.IsValid())
	{
		RuntimeDebugWidget->FocusNode(GraphNode);
	}
}

void FComposableCameraTypeAssetEditorToolkit::PushRuntimePreviewData(
	const FComposableCameraDebugSnapshot& Snapshot)
{
	if (!RuntimePreviewerWidget.IsValid())
	{
		return;
	}

	FComposableCameraRuntimePreviewData PreviewData;
	PreviewData.CameraPosition = Snapshot.FinalPose.Position;
	PreviewData.CameraRotation = Snapshot.FinalPose.Rotation;
	PreviewData.CameraFieldOfView = Snapshot.FinalPose.GetEffectiveFieldOfView();
	PreviewData.bHasValidCameraPose = Snapshot.bIsValid;
	PreviewData.ContextName = Snapshot.ContextName;
	PreviewData.bIsActiveCamera = Snapshot.bIsActiveCamera;

	if (AActor* PawnActor = ResolveDebuggedControlledPawn())
	{
		PreviewData.ControlledPawn = PawnActor;
		PreviewData.SubjectWorldTransform = PawnActor->GetActorTransform();
		bool bHasVisualSubject = false;
		if (USkeletalMeshComponent* SourceSK = PawnActor->FindComponentByClass<USkeletalMeshComponent>())
		{
			if (SourceSK->GetSkeletalMeshAsset())
			{
				PreviewData.SubjectWorldTransform =
					ComposableCameraSystem::RuntimePreviewer::MakeSkeletalSubjectWorldTransform(
						SourceSK->GetComponentTransform(),
						SourceSK->GetComponentSpaceTransforms());
				bHasVisualSubject = true;
			}
		}
		if (!bHasVisualSubject)
		{
			if (UStaticMeshComponent* SourceSM = PawnActor->FindComponentByClass<UStaticMeshComponent>())
			{
				if (SourceSM->GetStaticMesh())
				{
					PreviewData.SubjectWorldTransform = SourceSM->GetComponentTransform();
				}
			}
		}
		PreviewData.SubjectWorldTransform.SetScale3D(FVector::OneVector);
		PreviewData.PawnVelocity = PawnActor->GetVelocity();
	}

	RuntimePreviewerWidget->SetPreviewData(PreviewData);
}

void FComposableCameraTypeAssetEditorToolkit::ClearRuntimePreviewer(
	ERuntimePreviewerStatus Status)
{
	if (RuntimePreviewerWidget.IsValid())
	{
		RuntimePreviewerWidget->ClearPreviewData(Status);
	}
}

AActor* FComposableCameraTypeAssetEditorToolkit::ResolveDebuggedControlledPawn() const
{
	UComposableCameraInstance* Camera = DebuggedCamera.Get();
	if (!IsValid(Camera) || Camera->IsRetired())
	{
		return nullptr;
	}

	AComposableCameraPlayerCameraManager* PCM = Camera->GetOwningPlayerCameraManager();
	APlayerController* PC = PCM ? PCM->GetOwningPlayerController() : nullptr;
	if (PC && PC->GetPawn())
	{
		return PC->GetPawn();
	}

	if (UWorld* World = Camera->GetWorld())
	{
		if (APlayerController* WorldPC = World->GetFirstPlayerController())
		{
			return WorldPC->GetPawn();
		}
	}

	return nullptr;
}

TSharedRef<SWidget> FComposableCameraTypeAssetEditorToolkit::MakeDebugInstancePickerWidget(const FToolMenuContext& Context, const FToolMenuCustomWidgetContext& /*WidgetContext*/)
{
	UComposableCameraTypeAssetEditorMenuContext* Ctx =
		Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>();
	if (!Ctx)
	{
		return SNullWidget::NullWidget;
	}

	TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = Ctx->Toolkit.Pin();
	if (!Toolkit.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	// Use a weak pointer so the combo button doesn't prevent toolkit destruction.
	TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = Toolkit;

	return SNew(SComboButton)
		.OnGetMenuContent_Lambda([WeakToolkit]() -> TSharedRef<SWidget>
		{
			TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Pinned = WeakToolkit.Pin();
			if (Pinned.IsValid())
			{
				return Pinned->BuildDebugInstancePickerWidget();
			}
			return SNullWidget::NullWidget;
		})
		.ToolTipText(LOCTEXT("DebugInstanceTooltip",
			"Select a running camera instance to debug. Active during PIE."))
		.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button"))
		.ContentPadding(FMargin(4.0f, 2.0f))
		.ButtonContent()
		[SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[SNew(SImage)
				.Image(FAppStyle::GetBrush("PlayWorld.Simulate"))
				.ColorAndOpacity(FSlateColor::UseForeground())]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(4.0f, 0.0f, 0.0f, 0.0f)
			[SNew(STextBlock)
				.Text(LOCTEXT("DebugLabel", "Debug"))]];
}

TSharedRef<SWidget> FComposableCameraTypeAssetEditorToolkit::BuildDebugInstancePickerWidget()
{
	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/ true, nullptr);

	// Query PIE state directly from GEditor rather than relying on bIsPIEActive,
	// which can be stale if the editor was opened after PIE started.
	const bool bCurrentlyInPIE = GEditor && (GEditor->PlayWorld.Get() != nullptr);

	if (!bCurrentlyInPIE)
	{
		MenuBuilder.AddMenuEntry(LOCTEXT("DebugNotInPIE", "Not in PIE"),
			LOCTEXT("DebugNotInPIETooltip", "Start a Play-In-Editor session to debug camera instances."),
			FSlateIcon(),
			FUIAction(),
			NAME_None,
			EUserInterfaceActionType::None);
		return MenuBuilder.MakeWidget();
	}

	TArray<TWeakObjectPtr<UComposableCameraInstance>> Instances = FindMatchingCameraInstances();

	if (Instances.Num() == 0)
	{
		MenuBuilder.AddMenuEntry(LOCTEXT("DebugNoInstances", "No instances found"),
			LOCTEXT("DebugNoInstancesTooltip", "No camera instances matching this type asset were found in the current PIE session."),
			FSlateIcon(),
			FUIAction(),
			NAME_None,
			EUserInterfaceActionType::None);
	}
	else
	{
		TWeakPtr<FComposableCameraTypeAssetEditorToolkit> WeakToolkit = SharedThis(this);

		// "None" entry to unbind.
		MenuBuilder.AddMenuEntry(LOCTEXT("DebugNone", "None"),
			LOCTEXT("DebugNoneTooltip", "Stop debugging any camera instance."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([WeakToolkit]()
			{
				if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Pinned = WeakToolkit.Pin())
				{
					Pinned->DebuggedCamera.Reset();
					Pinned->ClearGraphNodeDebugState();
					Pinned->ClearRuntimePreviewer(ERuntimePreviewerStatus::NoCamera);
				}
			}))
		);

		MenuBuilder.AddSeparator();

		for (int32 i = 0; i < Instances.Num(); ++i)
		{
			if (!Instances[i].IsValid())
			{
				continue;
			}

			UComposableCameraInstance* Camera = Instances[i].Get();
			const FText Label = FText::FromString(Camera->GetName());
			const bool bIsCurrent = (DebuggedCamera == Camera);

			MenuBuilder.AddMenuEntry(Label,
				FText::Format(LOCTEXT("DebugInstanceTooltipFmt", "Debug {0}"), Label),
				bIsCurrent
					? FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Check")
					: FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([WeakToolkit, WeakCamera = Instances[i]]()
				{
					if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Pinned = WeakToolkit.Pin())
					{
						if (WeakCamera.IsValid())
						{
							Pinned->BindToCamera(WeakCamera.Get());
						}
					}
				}))
			);
		}
	}

	return MenuBuilder.MakeWidget();
}

// Shot Editor toolbar entry.

UComposableCameraCompositionFramingNode*
FComposableCameraTypeAssetEditorToolkit::GetSelectedCompositionFramingNode() const
{
	if (!GraphEditorWidget.IsValid())
	{
		return nullptr;
	}

	// First selected graph node whose template is a CompositionFramingNode wins.
	// Multi-select with multiple Composition nodes selects the first encountered;
	// the toolbar button is single-target by design (the Shot Editor is a
	// single-instance editor).
	const FGraphPanelSelectionSet SelectedNodes = GraphEditorWidget->GetSelectedNodes();
	for (UObject* Selected: SelectedNodes)
	{
		if (UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(Selected))
		{
			if (UComposableCameraCompositionFramingNode* Composition =
				Cast<UComposableCameraCompositionFramingNode>(GraphNode->NodeTemplate))
			{
				return Composition;
			}
		}
	}
	return nullptr;
}

void FComposableCameraTypeAssetEditorToolkit::OpenShotEditorForSelectedNode()
{
	if (UComposableCameraCompositionFramingNode* Composition = GetSelectedCompositionFramingNode())
	{
		// Routes through the runtime -> editor delegate hook
		// (Public/EditorHooks/EditorHooks.h) bound by
		// FComposableCameraSystemEditorModule::StartupModule. Same indirection
		// the now-removed UFUNCTION(CallInEditor) used; keeping it lets the
		// runtime module stay free of editor-only includes.
		FOpenShotEditor::Open(&Composition->Shot, Composition);
	}
}

void FComposableCameraTypeAssetEditorToolkit::StaticOnOpenShotEditorClicked(const FToolMenuContext& Context)
{
	// UToolMenu is global, so the FUIAction registration would otherwise
	// route every editor's button click to whichever toolkit was last to
	// call RegisterToolbar. The MenuContext threaded through
	// InitToolMenuContext carries the per-instance toolkit weak ref;
	// resolving here picks the right one (same pattern the Debug picker
	// uses for its widget factory - see RegisterToolbar comment).
	if (UComposableCameraTypeAssetEditorMenuContext* MenuCtx =
		Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>())
	{
		if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = MenuCtx->Toolkit.Pin())
		{
			Toolkit->OpenShotEditorForSelectedNode();
		}
	}
}

bool FComposableCameraTypeAssetEditorToolkit::StaticCanOpenShotEditor(const FToolMenuContext& Context)
{
	if (UComposableCameraTypeAssetEditorMenuContext* MenuCtx =
		Context.FindContext<UComposableCameraTypeAssetEditorMenuContext>())
	{
		if (TSharedPtr<FComposableCameraTypeAssetEditorToolkit> Toolkit = MenuCtx->Toolkit.Pin())
		{
			return Toolkit->GetSelectedCompositionFramingNode() != nullptr;
		}
	}
	return false;
}

#undef LOCTEXT_NAMESPACE
