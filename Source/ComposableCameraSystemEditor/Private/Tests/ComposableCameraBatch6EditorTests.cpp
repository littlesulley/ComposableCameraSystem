// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Curves/CurveFloat.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraModifierDetails.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editors/ComposableCameraInstanceEditorSession.h"
#include "Editors/ComposableCameraLiveEditSession.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "IDetailTreeNode.h"
#include "IDetailsView.h"
#include "IPropertyRowGenerator.h"
#include "ISequencer.h"
#include "ISequencerModule.h"
#include "Kismet2/StructureEditorUtils.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/NotifyHook.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraHitchcockZoomNode.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Tests/ComposableCameraTestSequencerSpawnRegister.h"
#include "TickableEditorObject.h"
#include "Toolkits/ComposableCameraTypeAssetEditorToolkit.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/SComposableCameraLiveEditPanel.h"

namespace
{
	void ExpandAllBatch6TreeNodes(const TSharedRef<IPropertyRowGenerator>& Generator)
	{
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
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

	bool RowGeneratorHasNodeNamed(const TSharedRef<IPropertyRowGenerator>& Generator, FName TargetName)
	{
		bool bFound = false;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (bFound)
			{
				return;
			}
			if (Node->GetNodeName() == TargetName)
			{
				bFound = true;
				return;
			}
			if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle(); Handle.IsValid())
			{
				if (const FProperty* Prop = Handle->GetProperty(); Prop && Prop->GetFName() == TargetName)
				{
					bFound = true;
					return;
				}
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
		return bFound;
	}
}

// ============================================================================
// [Cycle-6 P0 #1] Graph nodes reject Blueprint schema & foreign-outer paste.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6GraphNodesSchemaAndPasteTest,
	"ComposableCameraSystem.Batch6.Editor.GraphNodesRejectBlueprintSchemaAndForeignPaste",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6GraphNodesSchemaAndPasteTest::RunTest(const FString& /*Parameters*/)
{
	const UEdGraphSchema* K2Schema = GetDefault<UEdGraphSchema_K2>();
	const UEdGraphSchema* CamSchema = GetDefault<UComposableCameraNodeGraphSchema>();
	UTEST_NOT_NULL("UEdGraphSchema_K2 CDO available", K2Schema);
	UTEST_NOT_NULL("UComposableCameraNodeGraphSchema CDO available", CamSchema);

	const UEdGraphNode* PipelineNodeCDO = GetDefault<UComposableCameraNodeGraphNode>();
	const UEdGraphNode* StartNodeCDO = GetDefault<UComposableCameraStartGraphNode>();
	const UEdGraphNode* VariableNodeCDO = GetDefault<UComposableCameraVariableGraphNode>();
	const UEdGraphNode* RerouteNodeCDO = GetDefault<UComposableCameraRerouteGraphNode>();

	for (const UEdGraphNode* NodeCDO : { PipelineNodeCDO, StartNodeCDO, VariableNodeCDO, RerouteNodeCDO })
	{
		UTEST_NOT_NULL("Graph node CDO available", NodeCDO);
		UTEST_FALSE("Rejects null schema", NodeCDO->CanCreateUnderSpecifiedSchema(nullptr));
		UTEST_FALSE("Rejects UEdGraphSchema_K2", NodeCDO->CanCreateUnderSpecifiedSchema(K2Schema));
		UTEST_TRUE("Accepts UComposableCameraNodeGraphSchema", NodeCDO->CanCreateUnderSpecifiedSchema(CamSchema));
	}

	// PostPasteNode inside a foreign (non-TypeAsset) graph must discard cargo instead of reparenting.
	TStrongObjectPtr<UComposableCameraShotAsset> ForeignOuter(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UEdGraph* ForeignGraph = NewObject<UEdGraph>(ForeignOuter.Get(), NAME_None, RF_Transient);
	ForeignGraph->Schema = UEdGraphSchema_K2::StaticClass();

	UComposableCameraNodeGraphNode* ForeignPastedNode =
		NewObject<UComposableCameraNodeGraphNode>(ForeignGraph, NAME_None, RF_Transient);
	ForeignGraph->AddNode(ForeignPastedNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);

	UComposableCameraFieldOfViewNode* CargoTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(ForeignPastedNode, NAME_None, RF_Transient);
	ForeignPastedNode->CopyPasteNodeTemplate = CargoTemplate;
	FComposableCameraPinOverride CargoOverride;
	CargoOverride.PinName = TEXT("FieldOfView");
	CargoOverride.bHasDefaultOverride = true;
	CargoOverride.DefaultValueOverride = TEXT("65.0");
	ForeignPastedNode->CopyPastePinOverrides.Add(CargoOverride);

	ForeignPastedNode->PostPasteNode();

	UTEST_NULL("Foreign paste leaves NodeTemplate null", ForeignPastedNode->NodeTemplate.Get());
	UTEST_NULL("Foreign paste discards CopyPasteNodeTemplate", ForeignPastedNode->CopyPasteNodeTemplate.Get());
	UTEST_TRUE("Foreign paste clears CopyPastePinOverrides", ForeignPastedNode->CopyPastePinOverrides.IsEmpty());
	UTEST_TRUE("Foreign paste does not hydrate RuntimePinOverrides", ForeignPastedNode->RuntimePinOverrides.IsEmpty());
	UTEST_TRUE("Cargo template is never reparented into foreign outer",
		CargoTemplate->GetOuter() != ForeignOuter.Get());

	// Contrast: valid paste into a UComposableCameraTypeAsset-outered graph reparents cleanly.
	TStrongObjectPtr<UComposableCameraTypeAsset> ValidAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UComposableCameraNodeGraph* ValidGraph =
		NewObject<UComposableCameraNodeGraph>(ValidAsset.Get(), NAME_None, RF_Transient);
	ValidGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	ValidGraph->OwningTypeAsset = ValidAsset.Get();

	UComposableCameraNodeGraphNode* ValidPastedNode =
		NewObject<UComposableCameraNodeGraphNode>(ValidGraph, NAME_None, RF_Transient);
	ValidGraph->AddNode(ValidPastedNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);

	UComposableCameraFieldOfViewNode* ValidCargoTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(ValidPastedNode, NAME_None, RF_Transient);
	ValidPastedNode->CopyPasteNodeTemplate = ValidCargoTemplate;
	ValidPastedNode->CopyPastePinOverrides.Add(CargoOverride);

	ValidPastedNode->PostPasteNode();

	UTEST_EQUAL("Valid paste adopts cargo template", ValidPastedNode->NodeTemplate.Get(), static_cast<UComposableCameraCameraNodeBase*>(ValidCargoTemplate));
	UTEST_EQUAL("Valid paste reparents template to owning TypeAsset",
		ValidCargoTemplate->GetOuter(), static_cast<UObject*>(ValidAsset.Get()));
	UTEST_NULL("Valid paste clears CopyPasteNodeTemplate", ValidPastedNode->CopyPasteNodeTemplate.Get());
	UTEST_TRUE("Valid paste clears CopyPastePinOverrides", ValidPastedNode->CopyPastePinOverrides.IsEmpty());
	UTEST_EQUAL("Valid paste transfers RuntimePinOverrides", ValidPastedNode->RuntimePinOverrides.Num(), 1);

	return true;
}

// ============================================================================
// [Cycle-6 P1 #6] ReconstructPins marks matched old UEdGraphPins as garbage.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6ReconstructPinsTrashTest,
	"ComposableCameraSystem.Batch6.Editor.ReconstructPinsMarksMatchedOldPinsAsGarbage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6ReconstructPinsTrashTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph =
		NewObject<UComposableCameraNodeGraph>(Asset.Get(), NAME_None, RF_Transactional);
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = Asset.Get();
	Asset->EditorGraph = Graph;

	// 1. UComposableCameraNodeGraphNode::ReconstructPins
	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates.Add(FovTemplate);
	Asset->NodeTemplateGuids.Add(FGuid::NewGuid());

	UComposableCameraNodeGraphNode* CamNode =
		NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	CamNode->CreateNewGuid();
	CamNode->NodeTemplate = FovTemplate;
	CamNode->NodeIndex = 0;
	Graph->AddNode(CamNode, false, false);
	CamNode->AllocateDefaultPins();

	const TArray<UEdGraphPin*> OldCamPins = CamNode->Pins;
	UTEST_TRUE("Camera node allocated initial pins", OldCamPins.Num() >= 3);
	for (const UEdGraphPin* OldPin : OldCamPins)
	{
		UTEST_NOT_NULL("Initial camera pin valid", OldPin);
		UTEST_FALSE("Initial camera pin not trashed before ReconstructPins", static_cast<bool>(OldPin->bWasTrashed));
	}

	CamNode->ReconstructPins(/*bPreservePinDefaults=*/true);

	UTEST_EQUAL("Camera node pin count preserved", CamNode->Pins.Num(), OldCamPins.Num());
	for (const UEdGraphPin* OldPin : OldCamPins)
	{
		UTEST_TRUE("Matched old camera pin marked trashed (MarkAsGarbage)", static_cast<bool>(OldPin->bWasTrashed));
	}
	for (const UEdGraphPin* NewPin : CamNode->Pins)
	{
		UTEST_NOT_NULL("Reconstructed camera pin valid", NewPin);
		UTEST_FALSE("Reconstructed camera pin is live (not trashed)", static_cast<bool>(NewPin->bWasTrashed));
	}

	// 2. UComposableCameraVariableGraphNode::ReconstructPins
	FComposableCameraInternalVariable Var;
	Var.VariableGuid = FGuid::NewGuid();
	Var.VariableName = TEXT("PinTrashVar");
	Var.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(Var);

	UComposableCameraVariableGraphNode* VarNode =
		NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
	VarNode->CreateNewGuid();
	VarNode->VariableGuid = Var.VariableGuid;
	VarNode->VariableName = Var.VariableName;
	VarNode->bIsSetter = true;
	Graph->AddNode(VarNode, false, false);
	VarNode->AllocateDefaultPins();

	const TArray<UEdGraphPin*> OldVarPins = VarNode->Pins;
	UTEST_EQUAL("Variable setter allocated 3 pins (ExecIn, ExecOut, Value)", OldVarPins.Num(), 3);
	for (const UEdGraphPin* OldPin : OldVarPins)
	{
		UTEST_FALSE("Initial variable pin not trashed before ReconstructPins", static_cast<bool>(OldPin->bWasTrashed));
	}

	VarNode->ReconstructPins();

	UTEST_EQUAL("Variable node pin count preserved", VarNode->Pins.Num(), OldVarPins.Num());
	for (const UEdGraphPin* OldPin : OldVarPins)
	{
		UTEST_TRUE("Matched old variable pin marked trashed (MarkAsGarbage)", static_cast<bool>(OldPin->bWasTrashed));
	}
	for (const UEdGraphPin* NewPin : VarNode->Pins)
	{
		UTEST_NOT_NULL("Reconstructed variable pin valid", NewPin);
		UTEST_FALSE("Reconstructed variable pin is live (not trashed)", static_cast<bool>(NewPin->bWasTrashed));
	}

	return true;
}

// ============================================================================
// [Cycle-6 P0 #2] LiveEditSession & LiveEditPanel survive proxy reinstancing.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6LiveEditReinstancingTest,
	"ComposableCameraSystem.Batch6.Editor.LiveEditSessionSurvivesProxyReinstancing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6LiveEditReinstancingTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	UWorld* PieWorld = UWorld::CreateWorld(EWorldType::PIE, false);
	UTEST_NOT_NULL("PIE world created", PieWorld);

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraFieldOfViewNode* Template =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates.Add(Template);
	Asset->ExecutionOrder = { 0 };
	Asset->NodePinOverrides.SetNum(1);

	TStrongObjectPtr<UComposableCameraInstance> Camera(
		NewObject<UComposableCameraInstance>(PieWorld));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), Asset.Get(), FComposableCameraParameterBlock());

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
	};

	TSharedRef<SComposableCameraLiveEditPanel> Panel = SNew(SComposableCameraLiveEditPanel);
	Panel->SelectCamera(Camera.Get());

	FComposableCameraLiveEditSession& Session = Panel->GetSessionForTesting();
	UTEST_TRUE("LiveEdit session bound to PIE camera", Session.IsLive());
	UComposableCameraCameraNodeBase* OldEditing = Session.GetEditingNode(0);
	UTEST_NOT_NULL("Initial EditingNode created", OldEditing);

	// Apply a trial value so OverrideProperties / ChangedProperties are populated before reinstancing.
	FString Reason;
	CastChecked<UComposableCameraFieldOfViewNode>(OldEditing)->FieldOfView = 105.f;
	UTEST_TRUE("Applied initial trial edit", Session.ApplyProperty(TEXT("FieldOfView"), Reason));
	UTEST_TRUE("Session tracks active overrides", Session.HasOverrides());

	// 1. Replace EditingNode via OnObjectsReinstanced -> remaps pointer and bumps revision.
	const uint64 RevBeforeReplace = Session.GetSessionRevision();
	UComposableCameraFieldOfViewNode* ReplacedEditing =
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage(), NAME_None, RF_Transient);
	ReplacedEditing->FieldOfView = 105.f;

	FCoreUObjectDelegates::FReplacementObjectMap ReplaceMap;
	ReplaceMap.Add(OldEditing, ReplacedEditing);
	OldEditing->MarkAsGarbage();
	FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast(ReplaceMap);

	UTEST_EQUAL("EditingNode remapped to replacement proxy",
		Session.GetEditingNode(0), static_cast<UComposableCameraCameraNodeBase*>(ReplacedEditing));
	UTEST_TRUE("SessionRevision bumped on replacement", Session.GetSessionRevision() > RevBeforeReplace);

	Panel->RefreshDescriptionsForTesting();
	Panel->Tick(FGeometry(), 1.0, 0.016f);
	UTEST_TRUE("Reset succeeds cleanly after EditingNode replacement", Session.Reset());

	// 2. Invalidate EditingNode (replaced with nullptr / garbage) -> clears FNodeState cleanly without crash.
	CastChecked<UComposableCameraFieldOfViewNode>(ReplacedEditing)->FieldOfView = 112.f;
	UTEST_TRUE("Applied second trial edit", Session.ApplyProperty(TEXT("FieldOfView"), Reason));

	const uint64 RevBeforeInvalidate = Session.GetSessionRevision();
	FCoreUObjectDelegates::FReplacementObjectMap InvalidateMap;
	InvalidateMap.Add(ReplacedEditing, nullptr);
	ReplacedEditing->MarkAsGarbage();
	FCoreUObjectDelegates::OnObjectsReinstanced.Broadcast(InvalidateMap);

	UTEST_NULL("Invalidated EditingNode cleared to nullptr", Session.GetEditingNode(0));
	UTEST_TRUE("SessionRevision bumped on invalidation", Session.GetSessionRevision() > RevBeforeInvalidate);

	// None of these may crash when EditingNode / BaselineNode / AcceptedNode are null/garbage.
	Panel->RefreshDescriptionsForTesting();
	Panel->Tick(FGeometry(), 2.0, 0.016f);
	UTEST_FALSE("ApplyProperty returns false safely after invalidation",
		Session.ApplyProperty(TEXT("FieldOfView"), Reason));
	UTEST_TRUE("Reset clears invalidated state without crashing", Session.Reset());
	Session.DetachRuntime();

	return true;
}

// ============================================================================
// [Cycle-6 P0 #3] FComposableCameraInstanceEditorSession PreChange invalidates
// CachedFields and Signature on direct and nested UUserDefinedStruct edits.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6InstanceEditorSessionUDSPreChangeTest,
	"ComposableCameraSystem.Batch6.Editor.InstanceEditorSessionPreChangeInvalidatesCachedFields",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6InstanceEditorSessionUDSPreChangeTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || GEditor->IsTransactionActive() || !FSlateApplication::IsInitialized())
	{
		return false;
	}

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

	// UE 5.6's FUserDefinedStructureCompilerInner::ReplaceStructWithTempDuplicate
	// (UserDefinedStructureCompilerUtils.cpp:146) logs this engine-internal error
	// whenever any live UPropertyBag holds an FStructProperty to a recompiled UDS.
	AddExpectedError(
		TEXT("ReplaceStructWithTempDuplicate unknown owner"),
		EAutomationExpectedErrorFlags::Contains,
		/*Occurrences=*/-1,
		/*IsRegex=*/false);

	// Create Inner and Outer UUserDefinedStructs in dedicated transient packages
	// (not GetTransientPackage()) so UE 5.6's ReplaceStructWithTempDuplicate
	// treats OuterStruct as a valid dependent struct and recompiles/reinstances it
	// alongside InnerStruct (UserDefinedStructureCompilerUtils.cpp:128 skips
	// OwnerStruct->GetOutermost() == GetTransientPackage()).
	const FString PackageSuffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* InnerPkg = CreatePackage(*(TEXT("/Temp/Batch6InstanceSessionUDSInner_") + PackageSuffix));
	UPackage* OuterPkg = CreatePackage(*(TEXT("/Temp/Batch6InstanceSessionUDSOuter_") + PackageSuffix));
	UTEST_NOT_NULL("Inner transient UPackage created", InnerPkg);
	UTEST_NOT_NULL("Outer transient UPackage created", OuterPkg);
	InnerPkg->SetFlags(RF_Transient);
	OuterPkg->SetFlags(RF_Transient);

	TStrongObjectPtr<UUserDefinedStruct> InnerStruct(
		FStructureEditorUtils::CreateUserDefinedStruct(InnerPkg, NAME_None, RF_Transient));
	UTEST_NOT_NULL("Inner UUserDefinedStruct created", InnerStruct.Get());
	UTEST_TRUE("Add initial float to Inner UDS", FStructureEditorUtils::AddVariable(InnerStruct.Get(), FloatPinType));

	TStrongObjectPtr<UUserDefinedStruct> OuterStruct(
		FStructureEditorUtils::CreateUserDefinedStruct(OuterPkg, NAME_None, RF_Transient));
	UTEST_NOT_NULL("Outer UUserDefinedStruct created", OuterStruct.Get());
	const FEdGraphPinType NestedStructPinType(
		UEdGraphSchema_K2::PC_Struct, NAME_None, InnerStruct.Get(), EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add Inner UDS member to Outer UDS", FStructureEditorUtils::AddVariable(OuterStruct.Get(), NestedStructPinType));
	const int32 InitialOuterStructSize = OuterStruct->GetStructureSize();

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get(), NAME_None, RF_Transactional);
	TypeAsset->NodeTemplates.Add(FovNode);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);

	FComposableCameraInternalVariable ExposedStructVar;
	ExposedStructVar.VariableGuid = FGuid::NewGuid();
	ExposedStructVar.VariableName = TEXT("NestedStructVar");
	ExposedStructVar.VariableType = EComposableCameraPinType::Struct;
	ExposedStructVar.StructType = OuterStruct.Get();
	TypeAsset->ExposedVariables.Add(MoveTemp(ExposedStructVar));

	TStrongObjectPtr<ULevelSequence> Sequence(
		NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transactional));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);

	const FGuid Binding = Scene->AddPossessable(TEXT("UDSSessionShot"), AActor::StaticClass());
	UMovieSceneComposableCameraInstanceTrack* Track =
		Scene->AddTrack<UMovieSceneComposableCameraInstanceTrack>(Binding);
	UTEST_NOT_NULL("CameraInstance track created", Track);
	Track->Instance->InitializeFromType(TypeAsset.Get());
	Track->OutputBinding = UE::MovieScene::FRelativeObjectBindingID(Binding);

	UMovieSceneComposableCameraInstanceSection* Activation =
		CastChecked<UMovieSceneComposableCameraInstanceSection>(Track->CreateNewSection());
	Activation->SetRange(TRange<FFrameNumber>(0, 100));
	Track->AddSection(*Activation);

	FSequencerInitParams Params;
	Params.RootSequence = Sequence.Get();
	Params.SpawnRegister = MakeComposableCameraTestSpawnRegister();
	Params.ViewParams.UniqueName = TEXT("Batch6InstanceSessionUDSPreChange");
	TSharedPtr<ISequencer> Sequencer =
		FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer").CreateSequencer(Params);
	UTEST_TRUE("Sequencer created", Sequencer.IsValid());

	const EAutoChangeMode PreviousMode = Sequencer->GetAutoChangeMode();
	ON_SCOPE_EXIT
	{
		if (Sequencer.IsValid())
		{
			Sequencer->SetAutoChangeMode(PreviousMode);
			Sequencer->Close();
		}
	};

	Sequencer->SetAutoChangeMode(EAutoChangeMode::None);
	Sequencer->SetLocalTimeDirectly(FFrameTime(0));

	FComposableCameraInstanceEditorSession Session;
	Session.Bind(Track, Sequencer);
	UTEST_FALSE("Initial CachedFields populated for nested UDS variable",
		Session.GetCachedFieldsForTesting().IsEmpty());
	UTEST_TRUE("Initial Signature valid after Bind", Session.GetSignatureForTesting().IsValid());
	const int32 InitialFieldCount = Session.GetCachedFieldsForTesting().Num();

	// 1. Mutate nested InnerStruct -> UE 5.6 recompiles OuterStruct too, and PreChange must clear CachedFields & invalidate Signature.
	UTEST_TRUE("Add double variable to nested Inner UDS",
		FStructureEditorUtils::AddVariable(InnerStruct.Get(), DoublePinType));
	UTEST_TRUE("Nested Inner UDS edit recompiled and grew dependent Outer UDS",
		OuterStruct->GetStructureSize() > InitialOuterStructSize);
	UTEST_TRUE("CachedFields cleared immediately on nested UDS PreChange",
		Session.GetCachedFieldsForTesting().IsEmpty());
	UTEST_FALSE("Signature invalidated on nested UDS PreChange/PostChange",
		Session.GetSignatureForTesting().IsValid());

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	const FComposableCameraInstanceEditorSession::ERefreshResult AfterNestedRefresh = Session.Refresh();
	UTEST_EQUAL("Refresh after nested UDS edit returns Source",
		AfterNestedRefresh, FComposableCameraInstanceEditorSession::ERefreshResult::Source);
	UTEST_TRUE("Rebuilt CachedFields includes newly added nested member",
		Session.GetCachedFieldsForTesting().Num() > InitialFieldCount);

	// 2. Mutate direct OuterStruct -> PreChange must clear CachedFields & invalidate Signature again.
	const int32 MidFieldCount = Session.GetCachedFieldsForTesting().Num();
	UTEST_TRUE("Add double variable to direct Outer UDS",
		FStructureEditorUtils::AddVariable(OuterStruct.Get(), DoublePinType));
	UTEST_TRUE("CachedFields cleared immediately on direct UDS PreChange",
		Session.GetCachedFieldsForTesting().IsEmpty());
	UTEST_FALSE("Signature invalidated on direct UDS PreChange/PostChange",
		Session.GetSignatureForTesting().IsValid());

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	const FComposableCameraInstanceEditorSession::ERefreshResult AfterDirectRefresh = Session.Refresh();
	UTEST_EQUAL("Refresh after direct UDS edit returns Source",
		AfterDirectRefresh, FComposableCameraInstanceEditorSession::ERefreshResult::Source);
	UTEST_TRUE("Rebuilt CachedFields includes newly added direct member",
		Session.GetCachedFieldsForTesting().Num() > MidFieldCount);

	return true;
}

// ============================================================================
// [Cycle-6 P0 #4] Module-level INotifyOnStructChanged invalidates TypeAsset
// CachedCompiledLayout in PreChange before UUserDefinedStruct layout growth.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6TypeAssetUDSCompiledLayoutTest,
	"ComposableCameraSystem.Batch6.Editor.TypeAssetUDSRecompileInvalidatesCompiledLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6TypeAssetUDSCompiledLayoutTest::RunTest(const FString& /*Parameters*/)
{
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	TStrongObjectPtr<UUserDefinedStruct> UserStruct(
		FStructureEditorUtils::CreateUserDefinedStruct(GetTransientPackage(), NAME_None, RF_Transient));
	UTEST_NOT_NULL("Transient UUserDefinedStruct created", UserStruct.Get());

	const FEdGraphPinType FloatPinType(
		UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add initial float variable to UDS",
		FStructureEditorUtils::AddVariable(UserStruct.Get(), FloatPinType));
	const int32 InitialStructSize = UserStruct->GetStructureSize();

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transient);
	Asset->NodeTemplates.Add(FovNode);
	Asset->ExecutionOrder = { 0 };
	Asset->NodePinOverrides.SetNum(1);

	FComposableCameraInternalVariable StructVar;
	StructVar.VariableGuid = FGuid::NewGuid();
	StructVar.VariableName = TEXT("CompiledLayoutUDSVar");
	StructVar.VariableType = EComposableCameraPinType::Struct;
	StructVar.StructType = UserStruct.Get();
	Asset->InternalVariables.Add(MoveTemp(StructVar));

	// Compile layout and observe it via TWeakPtr so only Asset->CachedCompiledLayout owns it.
	TWeakPtr<const FComposableCameraCompiledLayout> WeakLayoutBefore;
	{
		TSharedRef<const FComposableCameraCompiledLayout> LayoutBefore = Asset->GetCompiledLayout();
		WeakLayoutBefore = LayoutBefore;
	}
	UTEST_TRUE("TypeAsset caches compiled layout prior to UDS edit", WeakLayoutBefore.IsValid());
	const uint32 RevBefore = Asset->GetEvaluationRevision();

	// Mutate UserStruct in-place (grow layout with FString + UCurveFloat* so old SeedStorage would OOB if retained).
	const FEdGraphPinType StringPinType(
		UEdGraphSchema_K2::PC_String, NAME_None, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add FString variable to UDS",
		FStructureEditorUtils::AddVariable(UserStruct.Get(), StringPinType));

	const FEdGraphPinType ObjPinType(
		UEdGraphSchema_K2::PC_Object, NAME_None, UCurveFloat::StaticClass(), EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add UCurveFloat* variable to UDS",
		FStructureEditorUtils::AddVariable(UserStruct.Get(), ObjPinType));

	UTEST_TRUE("UDS structure size grew in-place", UserStruct->GetStructureSize() > InitialStructSize);
	UTEST_FALSE("Module PreChange hook dropped old CachedCompiledLayout before UDS grew",
		WeakLayoutBefore.IsValid());
	UTEST_TRUE("EvaluationRevision bumped by InvalidateCompiledLayoutForStructChange",
		Asset->GetEvaluationRevision() > RevBefore);

	// Subsequent GC and fresh GetCompiledLayout() must run cleanly with zero heap OOB.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	TSharedRef<const FComposableCameraCompiledLayout> LayoutAfter = Asset->GetCompiledLayout();
	UTEST_TRUE("Recompiled layout allocated struct slot for grown UDS",
		LayoutAfter->SeedStructSlotsWithVariables.Num() >= 1);
	UTEST_EQUAL("Recompiled layout struct slot references grown UDS",
		LayoutAfter->SeedStructSlotsWithVariables[0].GetScriptStruct(),
		static_cast<const UScriptStruct*>(UserStruct.Get()));

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

// ============================================================================
// [Cycle-6 P1 #7 & #8] ParameterTableRowCustomization (non-struct swap),
// ModifierDetails (NodeTemplate / ApplyMode), and MeshProfileCustomization
// (Type) refresh cleanly on PostUndoRedo.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6DetailsCustomizationsUndoRedoTest,
	"ComposableCameraSystem.Batch6.Editor.DetailsCustomizationsRefreshOnUndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6DetailsCustomizationsUndoRedoTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	// 1. ParameterTableRowCustomization: non-struct CameraType asset swap -> Undo triggers refresh.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> AssetA(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable VarA;
		VarA.VariableGuid = FGuid::NewGuid();
		VarA.VariableName = TEXT("ScalarParamA");
		VarA.VariableType = EComposableCameraPinType::Float;
		AssetA->ExposedVariables.Add(MoveTemp(VarA));

		TStrongObjectPtr<UComposableCameraTypeAsset> AssetB(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable VarB;
		VarB.VariableGuid = FGuid::NewGuid();
		VarB.VariableName = TEXT("ScalarParamB");
		VarB.VariableType = EComposableCameraPinType::Float;
		AssetB->ExposedVariables.Add(MoveTemp(VarB));

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = AssetA.Get();

		int32 ParamCustomizationBuilds = 0;
		TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakParamCustom;
		TSharedPtr<IPropertyRowGenerator> Gen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Gen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		Gen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&ParamCustomizationBuilds, &WeakParamCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				++ParamCustomizationBuilds;
				TSharedRef<FComposableCameraParameterTableRowCustomization> Instance =
					MakeShared<FComposableCameraParameterTableRowCustomization>();
				WeakParamCustom = Instance;
				return Instance;
			}));

		Gen->SetObjects({ Profile.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("Precondition: non-struct asset has empty StructScopes",
			WeakParamCustom.IsValid() && WeakParamCustom.Pin()->GetStructScopesForTesting().IsEmpty());

		// Swap CameraType from AssetA to AssetB inside a transaction and refresh so WatchedTypeAsset == AssetB.
		{
			const FScopedTransaction Tx(NSLOCTEXT("Batch6Test", "SwapCamType", "Swap Camera Type"));
			Profile->Modify();
			Profile->Camera.CameraType = AssetB.Get();
		}
		Gen->SetObjects({});
		Gen->SetObjects({ Profile.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("Precondition: AssetB still has empty StructScopes",
			WeakParamCustom.IsValid() && WeakParamCustom.Pin()->GetStructScopesForTesting().IsEmpty());

		const int32 BuildsBeforeUndo = ParamCustomizationBuilds;
		UTEST_TRUE("Undo reverts CameraType back to AssetA", GEditor->UndoTransaction());
		UTEST_EQUAL("Profile CameraType reverted to AssetA", Profile->Camera.CameraType.Get(), AssetA.Get());

		FTickableEditorObject::TickObjects(0.016f);
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("ParameterTableRowCustomization refreshed on PostUndoRedo despite empty StructScopes",
			ParamCustomizationBuilds > BuildsBeforeUndo);

		Gen.Reset();
	}

	// 2. ModifierDetails: NodeTemplate undo and ApplyMode undo trigger RequestForceRefresh.
	{
		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;

		UComposableCameraModifierBase* Wrapper =
			NewObject<UComposableCameraModifierBase>(ModAsset.Get(), NAME_None, RF_Transactional);
		UComposableCameraFieldOfViewNode* InitialTemplate =
			NewObject<UComposableCameraFieldOfViewNode>(Wrapper, NAME_None, RF_Transactional);
		Wrapper->NodeTemplate = InitialTemplate;
		Wrapper->NodeClass = UComposableCameraFieldOfViewNode::StaticClass();
		ModAsset->Modifiers.Add(Wrapper);

		int32 ModDetailsBuilds = 0;
		TSharedPtr<IPropertyRowGenerator> Gen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Gen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraNodeModifierDataAsset::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateLambda([&ModDetailsBuilds]() -> TSharedRef<IDetailCustomization>
			{
				++ModDetailsBuilds;
				return FComposableCameraModifierDetails::MakeInstance();
			}));

		Gen->SetObjects({ ModAsset.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());

		// 2a. NodeTemplate change + Undo.
		{
			const FScopedTransaction Tx(NSLOCTEXT("Batch6Test", "SwapModNodeTemplate", "Swap Modifier NodeTemplate"));
			Wrapper->Modify();
			Wrapper->NodeTemplate = NewObject<UComposableCameraHitchcockZoomNode>(Wrapper, NAME_None, RF_Transactional);
			Wrapper->NodeClass = UComposableCameraHitchcockZoomNode::StaticClass();
		}
		Gen->SetObjects({});
		Gen->SetObjects({ ModAsset.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());

		const int32 BuildsBeforeTemplateUndo = ModDetailsBuilds;
		UTEST_TRUE("Undo reverts Modifier NodeTemplate", GEditor->UndoTransaction());
		UTEST_EQUAL("Modifier NodeTemplate reverted to FieldOfViewNode",
			Wrapper->NodeTemplate.Get(), static_cast<UComposableCameraCameraNodeBase*>(InitialTemplate));

		FTickableEditorObject::TickObjects(0.016f);
		UTEST_TRUE("ModifierDetails refreshed on NodeTemplate Undo", ModDetailsBuilds > BuildsBeforeTemplateUndo);

		// 2b. ApplyMode change + Undo.
		{
			const FScopedTransaction Tx(NSLOCTEXT("Batch6Test", "SwapModApplyMode", "Swap Modifier ApplyMode"));
			ModAsset->Modify();
			ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
		}
		Gen->SetObjects({});
		Gen->SetObjects({ ModAsset.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());

		const int32 BuildsBeforeModeUndo = ModDetailsBuilds;
		UTEST_TRUE("Undo reverts Modifier ApplyMode", GEditor->UndoTransaction());
		UTEST_EQUAL("Modifier ApplyMode reverted to ReactivateCamera",
			ModAsset->ApplyMode, EComposableCameraModifierApplyMode::ReactivateCamera);

		FTickableEditorObject::TickObjects(0.016f);
		UTEST_TRUE("ModifierDetails refreshed on ApplyMode Undo", ModDetailsBuilds > BuildsBeforeModeUndo);

		Gen.Reset();
	}

	// 3. MeshProfileCustomization: Type undo triggers RequestForceRefresh and restores family rows.
	{
		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;

		int32 ProfileDetailsBuilds = 0;
		TSharedPtr<IPropertyRowGenerator> Gen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Gen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateLambda([&ProfileDetailsBuilds]() -> TSharedRef<IDetailCustomization>
			{
				++ProfileDetailsBuilds;
				return FComposableCameraMeshProfileCustomization::MakeInstance();
			}));

		Gen->SetObjects({ Profile.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("Initial CameraType profile exposes CameraType row",
			RowGeneratorHasNodeNamed(Gen.ToSharedRef(), GET_MEMBER_NAME_CHECKED(FComposableCameraParameterTableRow, CameraType)));

		{
			const FScopedTransaction Tx(NSLOCTEXT("Batch6Test", "SwapProfileType", "Swap Mesh Profile Type"));
			Profile->Modify();
			Profile->Type = EComposableCameraMeshProfileType::Modifier;
		}
		Gen->SetObjects({});
		Gen->SetObjects({ Profile.Get() });
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("Modifier profile exposes ModifierAssets row",
			RowGeneratorHasNodeNamed(Gen.ToSharedRef(), GET_MEMBER_NAME_CHECKED(UComposableCameraMeshProfile, ModifierAssets)));
		UTEST_FALSE("Modifier profile hides CameraType row",
			RowGeneratorHasNodeNamed(Gen.ToSharedRef(), GET_MEMBER_NAME_CHECKED(FComposableCameraParameterTableRow, CameraType)));

		const int32 BuildsBeforeTypeUndo = ProfileDetailsBuilds;
		UTEST_TRUE("Undo reverts MeshProfile Type to CameraType", GEditor->UndoTransaction());
		UTEST_EQUAL("MeshProfile Type reverted to CameraType", Profile->Type, EComposableCameraMeshProfileType::CameraType);

		FTickableEditorObject::TickObjects(0.016f);
		ExpandAllBatch6TreeNodes(Gen.ToSharedRef());
		UTEST_TRUE("MeshProfileCustomization refreshed on Type Undo", ProfileDetailsBuilds > BuildsBeforeTypeUndo);
		UTEST_TRUE("Restored CameraType profile exposes CameraType row after Undo",
			RowGeneratorHasNodeNamed(Gen.ToSharedRef(), GET_MEMBER_NAME_CHECKED(FComposableCameraParameterTableRow, CameraType)));
		UTEST_FALSE("Restored CameraType profile hides ModifierAssets row after Undo",
			RowGeneratorHasNodeNamed(Gen.ToSharedRef(), GET_MEMBER_NAME_CHECKED(UComposableCameraMeshProfile, ModifierAssets)));

		Gen.Reset();
	}

	return true;
}

// ============================================================================
// [Cycle-6 P1 #5] Toolkit Details edit reconciles inside Details' open
// transaction via FNotifyHook::NotifyPostChange so one Undo restores the wire.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6ToolkitSingleTransactionUndoTest,
	"ComposableCameraSystem.Batch6.Editor.ToolkitDetailsEditSingleUndoPreservesWire",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6ToolkitSingleTransactionUndoTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	UTEST_NOT_NULL("AssetEditorSubsystem available", AssetEditorSubsystem);

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	FComposableCameraInternalVariable FloatVar;
	FloatVar.VariableGuid = FGuid::NewGuid();
	FloatVar.VariableName = TEXT("AtomicUndoFloat");
	FloatVar.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(FloatVar);

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates = { FovTemplate };
	Asset->NodeTemplateGuids = { FGuid::NewGuid() };
	Asset->NodePinOverrides.SetNum(1);
	Asset->ExecutionOrder = { 0 };

	UTEST_TRUE("OpenEditorForAsset opens TypeAsset toolkit", AssetEditorSubsystem->OpenEditorForAsset(Asset.Get()));
	ON_SCOPE_EXIT
	{
		AssetEditorSubsystem->CloseAllEditorsForAsset(Asset.Get());
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	IAssetEditorInstance* EditorInst = AssetEditorSubsystem->FindEditorForAsset(Asset.Get(), /*bFocusIfOpen=*/false);
	UTEST_NOT_NULL("Editor instance registered", EditorInst);
	FComposableCameraTypeAssetEditorToolkit* Toolkit =
		static_cast<FComposableCameraTypeAssetEditorToolkit*>(EditorInst);
	UComposableCameraNodeGraph* Graph = Cast<UComposableCameraNodeGraph>(Asset->EditorGraph);
	UTEST_NOT_NULL("EditorGraph initialized", Graph);

	UComposableCameraNodeGraphNode* FovGraphNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(Node))
		{
			FovGraphNode = CameraNode;
			break;
		}
	}
	UTEST_NOT_NULL("FovGraphNode found in EditorGraph", FovGraphNode);

	UComposableCameraVariableGraphNode* GetVarNode =
		NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
	GetVarNode->CreateNewGuid();
	GetVarNode->VariableGuid = FloatVar.VariableGuid;
	GetVarNode->VariableName = FloatVar.VariableName;
	GetVarNode->bIsSetter = false;
	Graph->AddNode(GetVarNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	GetVarNode->AllocateDefaultPins();

	UEdGraphPin* VarOutPin = GetVarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UEdGraphPin* FovInPin = FovGraphNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
	UTEST_NOT_NULL("Variable Get Value pin exists", VarOutPin);
	UTEST_NOT_NULL("FOV input pin exists", FovInPin);
	VarOutPin->MakeLinkTo(FovInPin);
	Graph->SyncToTypeAsset(/*bLogBuildResult=*/false);
	UTEST_EQUAL("Precondition: wire connected", VarOutPin->LinkedTo.Num(), 1);

	Toolkit->SetDetailsObjectForTesting(Asset.Get());

	FProperty* InternalVarsProp = FindFProperty<FProperty>(
		UComposableCameraTypeAsset::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, InternalVariables));
	UTEST_NOT_NULL("InternalVariables FProperty found", InternalVarsProp);

	FPropertyChangedEvent ChangeEvent(InternalVarsProp, EPropertyChangeType::ValueSet);
	ChangeEvent.SetActiveMemberProperty(InternalVarsProp);

	// Mirror FPropertyValueImpl::ImportText order:
	// NotifyHook::NotifyPostChange fires INSIDE Details' single open transaction;
	// OnFinishedChangingProperties fires AFTER that transaction closes.
	{
		const FScopedTransaction DetailsTx(NSLOCTEXT("Batch6Test", "EditVarType", "Edit VariableType"));
		Asset->Modify();
		Asset->InternalVariables[0].VariableType = EComposableCameraPinType::Vector3D;
		static_cast<FNotifyHook*>(Toolkit)->NotifyPostChange(ChangeEvent, InternalVarsProp);
	}

	if (TSharedPtr<IDetailsView> DetailsView = Toolkit->GetNodeDetailsViewForTesting())
	{
		DetailsView->OnFinishedChangingProperties().Broadcast(ChangeEvent);
	}

	UEdGraphPin* PostEditVarPin = GetVarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UTEST_NOT_NULL("Variable Get Value pin exists after retype", PostEditVarPin);
	UTEST_EQUAL("Type mismatch broke wire during edit", PostEditVarPin->LinkedTo.Num(), 0);

	// ONE single Undo must atomically restore BOTH VariableType and the Float wire.
	UTEST_TRUE("Single Undo succeeds", GEditor->UndoTransaction());
	UTEST_EQUAL("Single Undo restored VariableType to Float",
		Asset->InternalVariables[0].VariableType, EComposableCameraPinType::Float);

	UEdGraphPin* RestoredVarPin = GetVarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UEdGraphPin* RestoredFovPin = FovGraphNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
	UTEST_NOT_NULL("Restored Variable Get Value pin exists", RestoredVarPin);
	UTEST_NOT_NULL("Restored FOV input pin exists", RestoredFovPin);
	UTEST_EQUAL("Single Undo restored variable output wire", RestoredVarPin->LinkedTo.Num(), 1);
	UTEST_EQUAL("Single Undo restored FOV input wire", RestoredFovPin->LinkedTo.Num(), 1);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
