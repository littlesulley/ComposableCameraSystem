// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Customizations/ComposableCameraShotTargetIndexCombo.h"
#include "Customizations/ComposableCameraTargetInfoCustomization.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "EditorHooks/EditorHooks.h"
#include "Editors/ComposableCameraLiveEditSession.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Editors/ComposableCameraShotEditor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailTreeNode.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "IPropertyRowGenerator.h"
#include "ISequencer.h"
#include "ISequencerModule.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/StructureEditorUtils.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "Nodes/ComposableCameraBlueprintCameraNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "SSearchableComboBox.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Tests/ComposableCameraTestSequencerSpawnRegister.h"
#include "TickableEditorObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SShotEditorRoot.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	template <typename TWidget>
	TSharedPtr<TWidget> FindFirstBatch7WidgetOfType(const TSharedPtr<SWidget>& Root, FName WidgetType)
	{
		if (!Root.IsValid())
		{
			return nullptr;
		}
		TSharedPtr<TWidget> Found;
		TFunction<void(const TSharedRef<SWidget>&)> Walk = [&](const TSharedRef<SWidget>& Widget)
		{
			if (Found.IsValid())
			{
				return;
			}
			if (Widget->GetType() == WidgetType)
			{
				Found = StaticCastSharedRef<TWidget>(Widget);
				return;
			}
			FChildren* Children = Widget->GetChildren();
			if (!Children)
			{
				return;
			}
			for (int32 i = 0; i < Children->Num(); ++i)
			{
				Walk(Children->GetChildAt(i));
			}
		};
		Walk(Root.ToSharedRef());
		return Found;
	}

	TSharedPtr<IPropertyHandle> FindBatch7PropertyHandle(
		const TArray<TSharedRef<IDetailTreeNode>>& Nodes,
		FName PropertyName)
	{
		for (const TSharedRef<IDetailTreeNode>& Node : Nodes)
		{
			if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
				Handle.IsValid() && Handle->IsValidHandle() && Handle->GetProperty()
				&& Handle->GetProperty()->GetFName() == PropertyName)
			{
				return Handle;
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			if (const TSharedPtr<IPropertyHandle> Found = FindBatch7PropertyHandle(Children, PropertyName))
			{
				return Found;
			}
		}
		return nullptr;
	}
}

// ============================================================================
// [Cycle-7 P0-6] LiveEdit ApplyToAsset after BP node reinstancing with a newly
// added property populates SourceDefaults/SourceValues and avoids FindChecked.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7LiveEditReinstancedNewPropTest,
	"ComposableCameraSystem.Batch7.Editor.LiveEditApplyToAssetSafeAfterReinstancedNewProperty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7LiveEditReinstancedNewPropTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || GEditor->IsTransactionActive())
	{
		return false;
	}

	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* BPPkg = CreatePackage(*(TEXT("/Temp/Batch7LiveEditReinstBP_") + Suffix));
	UTEST_NOT_NULL("Dedicated transient BP package created", BPPkg);
	BPPkg->SetFlags(RF_Transient);

	TStrongObjectPtr<UBlueprint> NodeBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraBlueprintCameraNode::StaticClass(),
		BPPkg,
		FName(*(TEXT("BP_Batch7LiveEditNode_") + Suffix)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	UTEST_NOT_NULL("Blueprint camera node created", NodeBP.Get());

	FEdGraphPinType DoublePinType;
	DoublePinType.PinCategory = UEdGraphSchema_K2::PC_Real;
	DoublePinType.PinSubCategory = UEdGraphSchema_K2::PC_Double;

	UTEST_TRUE("Add initial Blueprint variable",
		FBlueprintEditorUtils::AddMemberVariable(NodeBP.Get(), TEXT("InitialGain"), DoublePinType, TEXT("1.5")));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP.Get(), TEXT("InitialGain"), /*bNewBlueprintOnly=*/false);

	FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
	UTEST_EQUAL("Initial NodeBP compiled cleanly", static_cast<int32>(NodeBP->Status), static_cast<int32>(BS_UpToDate));
	UTEST_NOT_NULL("Initial GeneratedClass valid", NodeBP->GeneratedClass.Get());

	UWorld* PieWorld = UWorld::CreateWorld(EWorldType::PIE, false);
	UTEST_NOT_NULL("PIE world created", PieWorld);

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraCameraNodeBase* InitialTemplate =
		NewObject<UComposableCameraCameraNodeBase>(TypeAsset.Get(), NodeBP->GeneratedClass, NAME_None, RF_Transactional);
	UTEST_NOT_NULL("Initial BP template created", InitialTemplate);
	TypeAsset->NodeTemplates.Add(InitialTemplate);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);

	TStrongObjectPtr<UComposableCameraInstance> Camera(
		NewObject<UComposableCameraInstance>(PieWorld));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), TypeAsset.Get(), FComposableCameraParameterBlock());

	ON_SCOPE_EXIT
	{
		if (Camera.IsValid())
		{
			Camera->Retire();
		}
		if (PieWorld)
		{
			PieWorld->DestroyWorld(false);
		}
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	FComposableCameraLiveEditSession Session;
	UTEST_TRUE("LiveEdit session bound to PIE camera", Session.BindCamera(Camera.Get()));
	const uint64 RevBeforeRecompile = Session.GetSessionRevision();

	// Add a brand-new Blueprint variable and recompile while LiveEditSession is active.
	UTEST_TRUE("Add newly introduced Blueprint variable",
		FBlueprintEditorUtils::AddMemberVariable(NodeBP.Get(), TEXT("AddedGain"), DoublePinType, TEXT("10.0")));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP.Get(), TEXT("AddedGain"), /*bNewBlueprintOnly=*/false);
	FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
	UTEST_EQUAL("Recompiled NodeBP cleanly", static_cast<int32>(NodeBP->Status), static_cast<int32>(BS_UpToDate));
	UTEST_TRUE("SessionRevision bumped by reinstancing", Session.GetSessionRevision() > RevBeforeRecompile);

	UComposableCameraCameraNodeBase* ReinstancedEditing = Session.GetEditingNode(0);
	UTEST_NOT_NULL("Editing proxy survived reinstancing", ReinstancedEditing);
	FDoubleProperty* AddedProp = FindFProperty<FDoubleProperty>(ReinstancedEditing->GetClass(), TEXT("AddedGain"));
	UTEST_NOT_NULL("Newly added BP property present on reinstanced EditingNode", AddedProp);
	UTEST_TRUE("Newly added BP property is live-editable", FComposableCameraLiveEditSession::IsLiveEditProperty(AddedProp));

	// Edit the newly discovered property, apply to PIE trial, then commit via ApplyToAsset.
	FString Reason;
	AddedProp->SetPropertyValue_InContainer(ReinstancedEditing, 42.5);
	UTEST_TRUE("ApplyProperty accepts newly discovered BP property", Session.ApplyProperty(TEXT("AddedGain"), Reason));
	UTEST_TRUE("ApplyToAsset succeeds without FindChecked crash", Session.ApplyToAsset(Reason));

	UComposableCameraCameraNodeBase* CommittedTemplate = TypeAsset->NodeTemplates[0].Get();
	UTEST_NOT_NULL("Committed template valid", CommittedTemplate);
	FDoubleProperty* TemplateAddedProp = FindFProperty<FDoubleProperty>(CommittedTemplate->GetClass(), TEXT("AddedGain"));
	UTEST_NOT_NULL("Template has AddedGain property", TemplateAddedProp);
	UTEST_EQUAL("Committed AddedGain value written to source template",
		TemplateAddedProp->GetPropertyValue_InContainer(CommittedTemplate), 42.5);

	// Concurrent source edit on the newly added property must still be detected cleanly as a conflict.
	TemplateAddedProp->SetPropertyValue_InContainer(CommittedTemplate, 12.0);
	AddedProp->SetPropertyValue_InContainer(ReinstancedEditing, 77.0);
	UTEST_TRUE("Second trial edit on AddedGain accepted", Session.ApplyProperty(TEXT("AddedGain"), Reason));
	UTEST_FALSE("Concurrent source edit on newly added property rejected cleanly", Session.ApplyToAsset(Reason));
	UTEST_FALSE("Conflict reason populated", Reason.IsEmpty());
	UTEST_EQUAL("Conflict leaves source template untouched",
		TemplateAddedProp->GetPropertyValue_InContainer(CommittedTemplate), 12.0);

	Session.DetachRuntime();
	return true;
}

// ============================================================================
// [Cycle-7 P0-7] FShotTargetIndexCombo safely handles stale IPropertyHandle
// after IPropertyRowGenerator teardown.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7ShotTargetIndexComboStaleHandleTest,
	"ComposableCameraSystem.Batch7.Editor.ShotTargetIndexComboSafeOnStalePropertyHandle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7ShotTargetIndexComboStaleHandleTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraShotAsset> ShotAsset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	ShotAsset->Shot.Targets.SetNum(2);
	ShotAsset->Shot.Placement.PlacementAnchor.TargetIndex = 0;

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Generator->SetStructure(MakeShared<FStructOnScope>(
		FComposableCameraShot::StaticStruct(),
		reinterpret_cast<uint8*>(&ShotAsset->Shot)));

	TSharedPtr<IPropertyHandle> IndexHandle;
	{
		const TSharedPtr<IPropertyHandle> PlacementHandle =
			FindBatch7PropertyHandle(Generator->GetRootTreeNodes(), GET_MEMBER_NAME_CHECKED(FComposableCameraShot, Placement));
		UTEST_TRUE("Placement property handle resolved", PlacementHandle.IsValid() && PlacementHandle->IsValidHandle());
		const TSharedPtr<IPropertyHandle> AnchorHandle =
			PlacementHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FShotPlacement, PlacementAnchor));
		UTEST_TRUE("PlacementAnchor property handle resolved", AnchorHandle.IsValid() && AnchorHandle->IsValidHandle());
		IndexHandle = AnchorHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraAnchorSpec, TargetIndex));
	}
	UTEST_TRUE("TargetIndex handle valid before teardown", IndexHandle.IsValid() && IndexHandle->IsValidHandle());

	TSharedRef<SWidget> ComboWidget = FShotTargetIndexCombo::Build(IndexHandle.ToSharedRef(), ShotAsset.Get());
	TSharedRef<SComboButton> ComboButton = StaticCastSharedRef<SComboButton>(ComboWidget);
	TSharedPtr<STextBlock> ButtonText = FindFirstBatch7WidgetOfType<STextBlock>(ComboWidget, FName(TEXT("STextBlock")));
	UTEST_TRUE("ShotTargetIndexCombo contains button STextBlock", ButtonText.IsValid());

	TSharedRef<SBox> WidgetHost = SNew(SBox)[ComboWidget];
	WidgetHost->SlatePrepass(1.0f);
	UTEST_TRUE("Live combo button renders Subject A", ButtonText->GetText().ToString().Contains(TEXT("Subject A")));
	UTEST_TRUE("Live ResolveTargetsArrayUpwards succeeds", FShotTargetIndexCombo::ResolveTargetsArrayUpwards(IndexHandle).IsValid());

	// Tear down the generator so IndexHandle's underlying FPropertyNode goes stale.
	Generator->SetStructure(TSharedPtr<FStructOnScope>());
	FTickableEditorObject::TickObjects(0.016f);
	UTEST_FALSE("TargetIndex handle is stale after SetStructure(nullptr)", IndexHandle->IsValidHandle());

	// Direct helper calls and Slate text / menu callbacks must all degrade safely with zero null-deref.
	UTEST_FALSE("ResolveTargetsArrayUpwards returns null on stale handle",
		FShotTargetIndexCombo::ResolveTargetsArrayUpwards(IndexHandle).IsValid());
	UTEST_EQUAL("GetCurrentSelectionText falls back to (no handle)",
		FShotTargetIndexCombo::GetCurrentSelectionText(IndexHandle, nullptr, ShotAsset.Get()).ToString(),
		FString(TEXT("(no handle)")));

	WidgetHost->Invalidate(EInvalidateWidgetReason::Prepass);
	WidgetHost->SlatePrepass(1.0f);
	ComboWidget->Tick(FGeometry(), 0.0, 0.016f);
	UTEST_EQUAL("Button Text_Lambda falls back to (no handle) on stale handle",
		ButtonText->GetText().ToString(), FString(TEXT("(no handle)")));

	ComboButton->SetIsOpen(true);
	ComboButton->SetIsOpen(false);

	FMenuBuilder StaleMenu(true, nullptr);
	FShotTargetIndexCombo::BuildIndexMenu(StaleMenu, IndexHandle, nullptr, ShotAsset.Get());
	TSharedRef<SWidget> StaleMenuWidget = StaleMenu.MakeWidget();
	StaleMenuWidget->SlatePrepass(1.0f);

	Generator.Reset();
	return true;
}

// ============================================================================
// [Cycle-7 P1-6] FComposableCameraTargetInfoCustomization safely handles stale
// StructHandle / ComponentNameHandle across Effective Actor and BoneCombo.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7TargetInfoCustomizationStaleHandleTest,
	"ComposableCameraSystem.Batch7.Editor.TargetInfoCustomizationSafeOnStaleStructHandle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7TargetInfoCustomizationStaleHandleTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraShotAsset> ShotAsset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	ShotAsset->Shot.Targets.SetNum(1);
	ShotAsset->Shot.Targets[0].Target.bUseBoneAsPivot = true;

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());

	// Keep the customization instance alive across generator teardown so WeakSelf.Pin()
	// succeeds in Slate callbacks and actually exercises ResolveTargetIndex /
	// ResolveLSOverrideContext / ResolveSkeletalMesh against the stale handles.
	TSharedPtr<IPropertyTypeCustomization> CapturedCustomization;
	Generator->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraTargetInfo::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([&CapturedCustomization]() -> TSharedRef<IPropertyTypeCustomization>
		{
			TSharedRef<IPropertyTypeCustomization> Instance = FComposableCameraTargetInfoCustomization::MakeInstance();
			CapturedCustomization = Instance;
			return Instance;
		}));

	Generator->SetStructure(MakeShared<FStructOnScope>(
		FComposableCameraShot::StaticStruct(),
		reinterpret_cast<uint8*>(&ShotAsset->Shot)));

	TSharedPtr<STextBlock> EffectiveActorLabel;
	TSharedPtr<SSearchableComboBox> BoneCombo;
	TSharedPtr<IPropertyHandle> TargetStructHandle;
	{
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!TargetStructHandle.IsValid())
			{
				if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
					Handle.IsValid() && Handle->IsValidHandle() && Handle->GetProperty()
					&& Handle->GetProperty()->GetFName() == GET_MEMBER_NAME_CHECKED(FComposableCameraShotTarget, Target))
				{
					TargetStructHandle = Handle;
				}
			}

			const FNodeWidgets Widgets = Node->CreateNodeWidgets();
			if (!EffectiveActorLabel.IsValid() && Widgets.NameWidget.IsValid() && Widgets.ValueWidget.IsValid())
			{
				if (const TSharedPtr<STextBlock> NameText =
						FindFirstBatch7WidgetOfType<STextBlock>(Widgets.NameWidget, FName(TEXT("STextBlock")));
					NameText.IsValid() && NameText->GetText().ToString() == TEXT("Effective Actor"))
				{
					EffectiveActorLabel = FindFirstBatch7WidgetOfType<STextBlock>(Widgets.ValueWidget, FName(TEXT("STextBlock")));
				}
			}
			if (!BoneCombo.IsValid() && Widgets.ValueWidget.IsValid())
			{
				BoneCombo = FindFirstBatch7WidgetOfType<SSearchableComboBox>(
					Widgets.ValueWidget, FName(TEXT("SSearchableComboBox")));
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};

		for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
		{
			Visit(Root);
		}
	}

	UTEST_TRUE("FComposableCameraTargetInfoCustomization instantiated", CapturedCustomization.IsValid());
	UTEST_TRUE("TargetInfo StructHandle valid before teardown",
		TargetStructHandle.IsValid() && TargetStructHandle->IsValidHandle());
	UTEST_TRUE("Effective Actor label widget captured", EffectiveActorLabel.IsValid());
	UTEST_TRUE("BoneCombo widget captured", BoneCombo.IsValid());

	TSharedRef<SBox> EffectiveHost = SNew(SBox)[EffectiveActorLabel.ToSharedRef()];
	TSharedRef<SBox> BoneHost = SNew(SBox)[BoneCombo.ToSharedRef()];
	EffectiveHost->SlatePrepass(1.0f);
	BoneHost->SlatePrepass(1.0f);

	// Tear down generator while widgets + customization remain alive -> handles become stale.
	Generator->SetStructure(TSharedPtr<FStructOnScope>());
	FTickableEditorObject::TickObjects(0.016f);
	UTEST_FALSE("TargetInfo StructHandle is stale after SetStructure(nullptr)", TargetStructHandle->IsValidHandle());

	// Evaluate Effective Actor Text_Lambda and ColorAndOpacity_Lambda on stale StructHandle.
	EffectiveHost->Invalidate(EInvalidateWidgetReason::Prepass);
	EffectiveHost->SlatePrepass(1.0f);
	UTEST_EQUAL("Effective Actor label degrades cleanly to (no override)",
		EffectiveActorLabel->GetText().ToString(), FString(TEXT("(no override)")));
	const FSlateColor StaleColor = EffectiveActorLabel->GetColorAndOpacity();
	UTEST_TRUE("Effective Actor ColorAndOpacity_Lambda evaluates cleanly",
		StaleColor == FSlateColor::UseSubduedForeground());

	// Evaluate BoneCombo IsEnabled_Lambda, Text_Lambda, OnComboBoxOpening_Lambda, and OnSelectionChanged_Lambda.
	BoneHost->Invalidate(EInvalidateWidgetReason::Prepass);
	BoneHost->SlatePrepass(1.0f);
	static_cast<SWidget&>(*BoneCombo).Tick(FGeometry(), 0.0, 0.016f);
	UTEST_FALSE("BoneCombo disables cleanly on stale handle", BoneCombo->IsEnabled());
	if (const TSharedPtr<STextBlock> BoneText =
			FindFirstBatch7WidgetOfType<STextBlock>(BoneCombo, FName(TEXT("STextBlock"))))
	{
		UTEST_EQUAL("BoneCombo text falls back to (none)", BoneText->GetText().ToString(), FString(TEXT("(none)")));
	}

	// Trigger SSearchableComboBox::OnButtonClicked -> OnComboBoxOpening -> RefreshBoneOptions().
	static_cast<SWidget&>(*BoneCombo).OnKeyDown(FGeometry(), FKeyEvent(EKeys::Enter, FModifierKeysState(), 0, false, 0, 0));
	BoneCombo->SetIsOpen(false);
	BoneCombo->SetSelectedItem(MakeShared<FString>(TEXT("Pelvis")), ESelectInfo::OnMouseClick);

	CapturedCustomization.Reset();
	Generator.Reset();
	return true;
}

// ============================================================================
// [Cycle-7 P1-5] FComposableCameraShotEditor::UnregisterTabSpawner detaches
// OnCanCloseTab and Content before RequestCloseTab so modified drafts never
// prompt or leave live SShotEditorRoot / FGCObject behind on module unload.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7ShotEditorUnregisterTabTest,
	"ComposableCameraSystem.Batch7.Editor.ShotEditorUnregisterTabSpawnerClosesModifiedDraftWithoutPrompt",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7ShotEditorUnregisterTabTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || !GEngine || GEditor->IsTransactionActive() || !FSlateApplication::IsInitialized())
	{
		return false;
	}

	UWorld* DraftWorld = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Draft world created", DraftWorld);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(DraftWorld);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(DraftWorld);
		DraftWorld->DestroyWorld(false);
	};
	DraftWorld->InitializeActorsForPlay(FURL());
	DraftWorld->BeginPlay();

	if (!FGlobalTabmanager::Get()->HasTabSpawner(FComposableCameraShotEditor::TabId))
	{
		FComposableCameraShotEditor::RegisterTabSpawner();
	}

	ON_SCOPE_EXIT
	{
		FComposableCameraShotEditor::UnregisterTabSpawner();
		FComposableCameraShotEditor::RegisterTabSpawner();
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	TStrongObjectPtr<ULevelSequence> Sequence(
		NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transactional));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);
	Scene->SetTickResolutionDirectly(FFrameRate(24, 1));
	Scene->SetDisplayRate(FFrameRate(24, 1));
	Scene->SetPlaybackRange(0, 240);

	FSequencerInitParams SeqParams;
	SeqParams.RootSequence = Sequence.Get();
	SeqParams.PlaybackContext = MakeComposableCameraTestPlaybackContext(DraftWorld);
	SeqParams.SpawnRegister = MakeComposableCameraTestSpawnRegister();
	SeqParams.ViewParams.UniqueName = TEXT("Batch7ShotEditorUnregisterTab");
	TSharedPtr<ISequencer> Sequencer =
		FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer").CreateSequencer(SeqParams);
	UTEST_TRUE("Sequencer created", Sequencer.IsValid());

	ON_SCOPE_EXIT
	{
		if (Sequencer.IsValid())
		{
			Sequencer->Close();
		}
	};

	FComposableCameraShotEditor::OpenForSequenceDraft(Sequencer.ToSharedRef());

	TWeakPtr<SShotEditorRoot> WeakRoot;
	TWeakPtr<SDockTab> WeakTab;
	{
		TSharedPtr<SDockTab> LiveTab = FComposableCameraShotEditor::FindLiveTab();
		UTEST_TRUE("Shot Editor nomad tab spawned", LiveTab.IsValid());
		WeakTab = LiveTab;

		TSharedRef<SWidget> TabContent = LiveTab->GetContent();
		UTEST_EQUAL("Shot Editor tab hosts SShotEditorRoot", TabContent->GetType(), FName(TEXT("SShotEditorRoot")));
		TSharedRef<SShotEditorRoot> Root = StaticCastSharedRef<SShotEditorRoot>(TabContent);
		WeakRoot = Root;

		TSharedPtr<FComposableCameraShotAuthoringSession> AuthoringSession = Root->GetAuthoringSession();
		UTEST_TRUE("Sequence draft active in Shot Editor",
			AuthoringSession.IsValid() && AuthoringSession->IsSequenceDraft());

		// Dirty the draft so ConfirmDiscardDraft() would block / prompt if still bound.
		AuthoringSession->Changed(/*bStructural=*/false);
		UTEST_TRUE("Draft marked modified", AuthoringSession->HasModifiedDraft());
		UTEST_NOT_NULL("Live host reported before UnregisterTabSpawner", FComposableCameraShotEditor::GetCurrentLiveHost());
	}

	// UnregisterTabSpawner must clear OnCanCloseTab + Content and close cleanly without prompting.
	FComposableCameraShotEditor::UnregisterTabSpawner();

	UTEST_FALSE("No live Shot Editor tab remains after UnregisterTabSpawner",
		FComposableCameraShotEditor::FindLiveTab().IsValid());
	UTEST_FALSE("SShotEditorRoot (and FGCObject viewport client) destroyed immediately",
		WeakRoot.IsValid());
	if (TSharedPtr<SDockTab> PinnedTab = WeakTab.Pin())
	{
		UTEST_TRUE("Closed tab content detached to SNullWidget",
			PinnedTab->GetContent() == SNullWidget::NullWidget);
	}
	UTEST_NULL("Current live host cleared", FComposableCameraShotEditor::GetCurrentLiveHost());
	UTEST_FALSE("FOpenShotEditor delegate unbound", FOpenShotEditor::OpenShotEditorDelegate.IsBound());

	return true;
}

// ============================================================================
// [Cycle-7] Module-level FComposableCameraUserDefinedStructChangeListener
// preserves unrelated TypeAssets & evaluators while invalidating affected
// layouts in PreChange and refreshing live evaluators in PostChange.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7ModuleUDSChangeListenerTest,
	"ComposableCameraSystem.Batch7.Editor.ModuleUDSChangeListenerPreservesUnrelatedTypeAssetAndRefreshesAffected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7ModuleUDSChangeListenerTest::RunTest(const FString& /*Parameters*/)
{
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	const FEdGraphPinType FloatPinType(
		UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	const FEdGraphPinType DoublePinType(
		UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Double, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	const FEdGraphPinType StringPinType(
		UEdGraphSchema_K2::PC_String, NAME_None, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());

	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* AffectedPkg = CreatePackage(*(TEXT("/Temp/Batch7UDSAffected_") + Suffix));
	UPackage* UnrelatedPkg = CreatePackage(*(TEXT("/Temp/Batch7UDSUnrelated_") + Suffix));
	UTEST_NOT_NULL("Affected UDS package created", AffectedPkg);
	UTEST_NOT_NULL("Unrelated UDS package created", UnrelatedPkg);
	AffectedPkg->SetFlags(RF_Transient);
	UnrelatedPkg->SetFlags(RF_Transient);

	TStrongObjectPtr<UUserDefinedStruct> AffectedStruct(
		FStructureEditorUtils::CreateUserDefinedStruct(AffectedPkg, NAME_None, RF_Transient));
	TStrongObjectPtr<UUserDefinedStruct> UnrelatedStruct(
		FStructureEditorUtils::CreateUserDefinedStruct(UnrelatedPkg, NAME_None, RF_Transient));
	UTEST_NOT_NULL("Affected UUserDefinedStruct created", AffectedStruct.Get());
	UTEST_NOT_NULL("Unrelated UUserDefinedStruct created", UnrelatedStruct.Get());

	UTEST_TRUE("Add float to AffectedStruct", FStructureEditorUtils::AddVariable(AffectedStruct.Get(), FloatPinType));
	UTEST_TRUE("Add FString to AffectedStruct", FStructureEditorUtils::AddVariable(AffectedStruct.Get(), StringPinType));
	UTEST_TRUE("Add float to UnrelatedStruct", FStructureEditorUtils::AddVariable(UnrelatedStruct.Get(), FloatPinType));
	UTEST_TRUE("Add FString to UnrelatedStruct", FStructureEditorUtils::AddVariable(UnrelatedStruct.Get(), StringPinType));

	auto MakeStructTypeAsset = [](UUserDefinedStruct* StructType, FName VarName) -> UComposableCameraTypeAsset*
	{
		UComposableCameraTypeAsset* Asset =
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient);
		UComposableCameraFieldOfViewNode* FovNode =
			NewObject<UComposableCameraFieldOfViewNode>(Asset, NAME_None, RF_Transient);
		Asset->NodeTemplates.Add(FovNode);
		Asset->ExecutionOrder = { 0 };
		Asset->NodePinOverrides.SetNum(1);

		FComposableCameraInternalVariable StructVar;
		StructVar.VariableGuid = FGuid::NewGuid();
		StructVar.VariableName = VarName;
		StructVar.VariableType = EComposableCameraPinType::Struct;
		StructVar.StructType = StructType;
		Asset->InternalVariables.Add(MoveTemp(StructVar));
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> AffectedAsset(
		MakeStructTypeAsset(AffectedStruct.Get(), TEXT("AffectedStructVar")));
	TStrongObjectPtr<UComposableCameraTypeAsset> UnrelatedAsset(
		MakeStructTypeAsset(UnrelatedStruct.Get(), TEXT("UnrelatedStructVar")));

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Transient game world created", TestWorld);

	TStrongObjectPtr<UComposableCameraInstance> AffectedCamera(NewObject<UComposableCameraInstance>(TestWorld));
	TStrongObjectPtr<UComposableCameraInstance> UnrelatedCamera(NewObject<UComposableCameraInstance>(TestWorld));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(
		AffectedCamera.Get(), AffectedAsset.Get(), FComposableCameraParameterBlock());
	UE::ComposableCameras::ConstructCameraFromTypeAsset(
		UnrelatedCamera.Get(), UnrelatedAsset.Get(), FComposableCameraParameterBlock());

	ON_SCOPE_EXIT
	{
		if (AffectedCamera.IsValid())
		{
			AffectedCamera->Retire();
		}
		if (UnrelatedCamera.IsValid())
		{
			UnrelatedCamera->Retire();
		}
		if (TestWorld)
		{
			TestWorld->DestroyWorld(false);
		}
	};

	// Phase 1: Broadcast PreChange + PostChange for UnrelatedStruct -> AffectedAsset & AffectedCamera
	// must stay completely untouched, while UnrelatedCamera drops in PreChange and refreshes in PostChange.
	{
		const FComposableCameraCompiledLayout* AffectedLayoutBefore = &AffectedAsset->GetCompiledLayout().Get();
		const uint32 AffectedRevBefore = AffectedAsset->GetEvaluationRevision();
		const uint32 UnrelatedRevBefore = UnrelatedAsset->GetEvaluationRevision();
		UTEST_EQUAL("AffectedCamera shares AffectedAsset CompiledLayout initially",
			AffectedCamera->GetEvaluator().CompiledLayout.Get(), AffectedLayoutBefore);
		UTEST_TRUE("UnrelatedCamera has CompiledLayout initially",
			UnrelatedCamera->GetEvaluator().CompiledLayout.IsValid());

		FStructureEditorUtils::FStructEditorManager::Get().PreChange(
			UnrelatedStruct.Get(), FStructureEditorUtils::EStructureEditorChangeInfo::AddedVariable);

		UTEST_EQUAL("PreChange(UnrelatedStruct) preserves AffectedAsset EvaluationRevision",
			AffectedAsset->GetEvaluationRevision(), AffectedRevBefore);
		UTEST_EQUAL("PreChange(UnrelatedStruct) preserves AffectedAsset CachedCompiledLayout",
			&AffectedAsset->GetCompiledLayout().Get(), AffectedLayoutBefore);
		UTEST_EQUAL("PreChange(UnrelatedStruct) preserves AffectedCamera CompiledLayout",
			AffectedCamera->GetEvaluator().CompiledLayout.Get(), AffectedLayoutBefore);
		UTEST_TRUE("PreChange(UnrelatedStruct) bumps UnrelatedAsset EvaluationRevision",
			UnrelatedAsset->GetEvaluationRevision() > UnrelatedRevBefore);
		UTEST_FALSE("PreChange(UnrelatedStruct) clears UnrelatedCamera CompiledLayout before recompile",
			UnrelatedCamera->GetEvaluator().CompiledLayout.IsValid());

		FStructureEditorUtils::FStructEditorManager::Get().PostChange(
			UnrelatedStruct.Get(), FStructureEditorUtils::EStructureEditorChangeInfo::AddedVariable);

		UTEST_TRUE("PostChange(UnrelatedStruct) refreshes UnrelatedCamera CompiledLayout",
			UnrelatedCamera->GetEvaluator().CompiledLayout.IsValid());
		UTEST_EQUAL("PostChange(UnrelatedStruct) binds fresh UnrelatedAsset layout to UnrelatedCamera",
			UnrelatedCamera->GetEvaluator().CompiledLayout.Get(), &UnrelatedAsset->GetCompiledLayout().Get());
		UTEST_EQUAL("PostChange(UnrelatedStruct) keeps AffectedCamera CompiledLayout intact",
			AffectedCamera->GetEvaluator().CompiledLayout.Get(), AffectedLayoutBefore);
	}

	// Phase 2: Real in-place UDS layout edit on AffectedStruct via AddVariable -> old AffectedAsset
	// layout is dropped in PreChange, AffectedCamera refreshes to fresh layout in PostChange, and
	// UnrelatedAsset / UnrelatedCamera remain completely preserved.
	{
		const FComposableCameraCompiledLayout* UnrelatedLayoutBefore = &UnrelatedAsset->GetCompiledLayout().Get();
		const uint32 UnrelatedRevBefore = UnrelatedAsset->GetEvaluationRevision();
		const uint32 AffectedRevBefore = AffectedAsset->GetEvaluationRevision();
		const int32 AffectedSizeBefore = AffectedStruct->GetStructureSize();
		TWeakPtr<const FComposableCameraCompiledLayout> WeakAffectedLayoutBefore =
			AffectedCamera->GetEvaluator().CompiledLayout;
		UTEST_TRUE("Precondition: WeakAffectedLayoutBefore valid", WeakAffectedLayoutBefore.IsValid());

		UTEST_TRUE("Add double variable to AffectedStruct in-place",
			FStructureEditorUtils::AddVariable(AffectedStruct.Get(), DoublePinType));
		UTEST_TRUE("AffectedStruct grew in-place", AffectedStruct->GetStructureSize() > AffectedSizeBefore);

		UTEST_FALSE("Old AffectedAsset/AffectedCamera CompiledLayout dropped during PreChange",
			WeakAffectedLayoutBefore.IsValid());
		UTEST_TRUE("AffectedAsset EvaluationRevision bumped",
			AffectedAsset->GetEvaluationRevision() > AffectedRevBefore);
		UTEST_TRUE("PostChange refreshed AffectedCamera CompiledLayout after real UDS edit",
			AffectedCamera->GetEvaluator().CompiledLayout.IsValid());
		UTEST_EQUAL("AffectedCamera CompiledLayout matches freshly compiled AffectedAsset layout",
			AffectedCamera->GetEvaluator().CompiledLayout.Get(), &AffectedAsset->GetCompiledLayout().Get());

		UTEST_EQUAL("UnrelatedAsset EvaluationRevision untouched by AffectedStruct edit",
			UnrelatedAsset->GetEvaluationRevision(), UnrelatedRevBefore);
		UTEST_EQUAL("UnrelatedAsset CachedCompiledLayout preserved by AffectedStruct edit",
			&UnrelatedAsset->GetCompiledLayout().Get(), UnrelatedLayoutBefore);
		UTEST_EQUAL("UnrelatedCamera CompiledLayout preserved by AffectedStruct edit",
			UnrelatedCamera->GetEvaluator().CompiledLayout.Get(), UnrelatedLayoutBefore);
	}

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
