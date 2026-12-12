// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Actions/ComposableCameraMoveToAction.h"
#include "AssetTools/ComposableCameraTypeAssetEditor.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Curves/CurveFloat.h"
#include "Customizations/ComposableCameraInternalVariableCustomization.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "Customizations/ComposableCameraStringValueWidgets.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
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
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Editors/ComposableCameraShotEditorViewportClient.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Editors/SComposableCameraGraphNode.h"
#include "Editors/SComposableCameraVariableGraphNode.h"
#include "Engine/UserDefinedEnum.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "HAL/FileManager.h"
#include "IDetailTreeNode.h"
#include "IDetailsView.h"
#include "ISequencer.h"
#include "ISequencerModule.h"
#include "IStructureDetailsView.h"
#include "Input/HittestGrid.h"
#include "IPropertyRowGenerator.h"
#include "Kismet2/EnumEditorUtils.h"
#include "Kismet2/StructureEditorUtils.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/ITransaction.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/TransactionObjectEvent.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieScene/MovieSceneComposableCameraInstanceParameterTrack.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraHitchcockZoomNode.h"
#include "PropertyEditorModule.h"
#include "Rendering/DrawElements.h"
#include "ScopedTransaction.h"
#include "StructUtils/UserDefinedStruct.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Sequencer/ComposableCameraPatchTrackEditor.h"
#include "Tests/ComposableCameraTestSequencerSpawnRegister.h"
#include "TickableEditorObject.h"
#include "Toolkits/ComposableCameraTypeAssetEditorToolkit.h"
#include "Types/PaintArgs.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"
#include "Widgets/IToolTip.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/SShotEditorRoot.h"
#include "Widgets/SShotEditorViewport.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	UComposableCameraNodeGraph* CreateBatch4TestGraph(UComposableCameraTypeAsset* Asset)
	{
		UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset, NAME_None, RF_Transactional);
		Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		Graph->OwningTypeAsset = Asset;
		Asset->EditorGraph = Graph;

		UComposableCameraStartGraphNode* StartNode = NewObject<UComposableCameraStartGraphNode>(Graph, NAME_None, RF_Transactional);
		StartNode->CreateNewGuid();
		StartNode->AllocateDefaultPins();
		Graph->AddNode(StartNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);

		UComposableCameraOutputGraphNode* OutputNode = NewObject<UComposableCameraOutputGraphNode>(Graph, NAME_None, RF_Transactional);
		OutputNode->CreateNewGuid();
		OutputNode->AllocateDefaultPins();
		Graph->AddNode(OutputNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);

		return Graph;
	}
}

// ============================================================================
// [P0-MS-06] FComposableCameraPatchSectionInterface channel handle & Ctrl-drag
// -> plain resize safety.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4PatchSectionChannelHandleTest,
	"ComposableCameraSystem.Batch4.Editor.PatchSectionChannelHandleAndDilateSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4PatchSectionChannelHandleTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> Section(
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage(), NAME_None, RF_Transient));
	Section->SetRange(TRange<FFrameNumber>(
		TRangeBound<FFrameNumber>::Inclusive(FFrameNumber(0)),
		TRangeBound<FFrameNumber>::Exclusive(FFrameNumber(100))));
	Section->AddScalarParameterKey(TEXT("Intensity"), FFrameNumber(50), 1.0f);

	FComposableCameraPatchSectionInterface Interface(*Section.Get(), /*InSequencer=*/nullptr);

	// 1. Snapshot keys, then force channel proxy reallocation before ResizeSection.
	Interface.BeginResizeSection();
	for (int32 i = 0; i < 8; ++i)
	{
		const FName ExtraName(*FString::Printf(TEXT("ExtraParam_%d"), i));
		Section->AddScalarParameterKey(ExtraName, FFrameNumber(20 + i), static_cast<float>(i));
	}

	// Must not crash or dereference stale FMovieSceneChannel* after proxy reallocation.
	Interface.ResizeSection(ESequencerSectionResizeMode::SSRM_TrailingEdge, FFrameNumber(200));
	UTEST_EQUAL("Section trailing bound updated safely after stale channel proxy reallocation",
		Section->GetExclusiveEndFrame(), FFrameNumber(200));

	// 2. Ctrl-drag (BeginDilateSection) followed by plain ResizeSection must use fresh handles & range.
	Section->SetRange(TRange<FFrameNumber>(
		TRangeBound<FFrameNumber>::Inclusive(FFrameNumber(0)),
		TRangeBound<FFrameNumber>::Exclusive(FFrameNumber(100))));
	Interface.BeginDilateSection();
	Interface.ResizeSection(ESequencerSectionResizeMode::SSRM_TrailingEdge, FFrameNumber(200));

	const TArray<FScalarParameterNameAndCurve>& ScalarCurves = Section->GetScalarParameterNamesAndCurves();
	const FScalarParameterNameAndCurve* IntensityCurve = ScalarCurves.FindByPredicate(
		[](const FScalarParameterNameAndCurve& Entry) { return Entry.ParameterName == TEXT("Intensity"); });
	UTEST_NOT_NULL("Intensity curve present", IntensityCurve);
	const TArrayView<const FFrameNumber> KeyTimes = IntensityCurve->ParameterCurve.GetData().GetTimes();
	UTEST_EQUAL("Intensity curve retains single key", KeyTimes.Num(), 1);
	UTEST_EQUAL("Key at frame 50 dilates to frame 100 after BeginDilateSection snapshot",
		KeyTimes[0], FFrameNumber(100));

	return true;
}

// ============================================================================
// [P0-MS-07][P0-MS-08] SShotEditorRoot GC invalidation & NotifyHook teardown.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ShotEditorRootTeardownAndGCTest,
	"ComposableCameraSystem.Batch4.Editor.ShotEditorRootTeardownAndGCSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ShotEditorRootTeardownAndGCTest::RunTest(const FString& /*Parameters*/)
{
	TSharedPtr<SShotEditorRoot> Root = SNew(SShotEditorRoot).PersistViewState(false);

	// 1. Bind a transient ShotAsset, mark it garbage, run GC -> root clears immediately via Pre/PostGC delegates.
	UComposableCameraShotAsset* EphemeralShot =
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient);
	Root->SetActiveShot(&EphemeralShot->Shot, EphemeralShot);
	UTEST_EQUAL("ShotEditorRoot bound ephemeral host", Root->GetActiveHost(), static_cast<UObject*>(EphemeralShot));

	EphemeralShot->MarkAsGarbage();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	UTEST_NULL("GC delegates cleared stale ActiveHost without waiting for Tick", Root->GetActiveHost());

	// 2. Bind a live ShotAsset, exercise NotifyHook while alive, then tear down cleanly.
	TStrongObjectPtr<UComposableCameraShotAsset> LiveShot(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	Root->SetActiveShot(&LiveShot->Shot, LiveShot.Get());
	UTEST_EQUAL("ShotEditorRoot bound live host", Root->GetActiveHost(), static_cast<UObject*>(LiveShot.Get()));

	Root->NotifyPreChange(nullptr);
	FPropertyChangedEvent DummyEvent(nullptr, EPropertyChangeType::ValueSet);
	Root->NotifyPostChange(DummyEvent, nullptr);

	// Tear down root widget: clears StructureDetailsView/InstanceDetailsView/AuthoringPanel and detaches ChildSlot first.
	Root.Reset();
	UTEST_FALSE("ShotEditorRoot released cleanly", Root.IsValid());

	return true;
}

// ============================================================================
// [P1-MS-11][P1-MS-12] SShotEditorViewport teardown order & ActiveShot liveness.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ShotEditorViewportTeardownTest,
	"ComposableCameraSystem.Batch4.Editor.ShotEditorViewportTeardownOrderAndLiveness",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ShotEditorViewportTeardownTest::RunTest(const FString& /*Parameters*/)
{
	TSharedPtr<SShotEditorViewport> Viewport = SNew(SShotEditorViewport);
	TWeakPtr<FComposableCameraShotEditorViewportClient> WeakClient = Viewport->GetClientForTesting();
	UTEST_TRUE("ViewportClient created", WeakClient.IsValid());

	TStrongObjectPtr<UComposableCameraShotAsset> ShotAsset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	Viewport->SetActiveShot(&ShotAsset->Shot, ShotAsset.Get());

	{
		TSharedPtr<FComposableCameraShotEditorViewportClient> Client = WeakClient.Pin();
		UTEST_TRUE("HasValidActiveShot true while host alive", Client->HasValidActiveShot());

		// Simulate host invalidated between ticks while raw ActiveShot pointer is still non-null.
		Client->ResetActiveHostForTesting();
		UTEST_FALSE("HasValidActiveShot false once host invalidated", Client->HasValidActiveShot());
		UTEST_FALSE("ShowFollowHandle guards stale host", Client->ShowFollowHandle());
		UTEST_FALSE("ShowLookAtHandle guards stale host", Client->ShowLookAtHandle());
		UTEST_EQUAL("DiagnoseReverseSolveCurrentCamera returns NoActiveShot for stale host",
			Client->DiagnoseReverseSolveCurrentCamera(), EShotEditorReverseSolveStatus::NoActiveShot);
		UTEST_FALSE("TryAdjustDistanceFromMouseWheel guards stale host",
			Client->TryAdjustDistanceFromMouseWheel(/*bScrollUp=*/true));

		FComposableCameraShot OutShot;
		UTEST_FALSE("BuildEffectiveShotForPreview guards stale host", Client->BuildEffectiveShotForPreview(OutShot));
	}

	// Destroying SShotEditorViewport must release both ViewportClient and base SEditorViewport::Client
	// before PreviewScene destructs.
	Viewport.Reset();
	UTEST_FALSE("ViewportClient destroyed during SShotEditorViewport teardown", WeakClient.IsValid());

	return true;
}

// ============================================================================
// [P1-DC-07] CanCreateConnection Input->Output returns CONNECT_RESPONSE_BREAK_OTHERS_A.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4SchemaConnectionDirectionTest,
	"ComposableCameraSystem.Batch4.Editor.SchemaCanCreateConnectionDirectionResponse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4SchemaConnectionDirectionTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	FComposableCameraInternalVariable VarA;
	VarA.VariableGuid = FGuid::NewGuid();
	VarA.VariableName = TEXT("VarA");
	VarA.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(VarA);

	FComposableCameraInternalVariable VarB;
	VarB.VariableGuid = FGuid::NewGuid();
	VarB.VariableName = TEXT("VarB");
	VarB.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(VarB);

	auto MakeGetVarNode = [Graph](const FComposableCameraInternalVariable& Var)
	{
		UComposableCameraVariableGraphNode* Node =
			NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
		Node->CreateNewGuid();
		Node->VariableGuid = Var.VariableGuid;
		Node->VariableName = Var.VariableName;
		Node->bIsSetter = false;
		Node->CachedVariableType = Var.VariableType;
		Node->bHasValidCachedType = true;
		Graph->AddNode(Node, false, false);
		Node->AllocateDefaultPins();
		return Node;
	};

	UComposableCameraVariableGraphNode* GetA = MakeGetVarNode(VarA);
	UComposableCameraVariableGraphNode* GetB = MakeGetVarNode(VarB);

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates.Add(FovTemplate);
	Asset->NodeTemplateGuids.Add(FGuid::NewGuid());

	UComposableCameraNodeGraphNode* FovGraphNode =
		NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	FovGraphNode->CreateNewGuid();
	FovGraphNode->NodeTemplate = FovTemplate;
	FovGraphNode->NodeIndex = 0;
	FovGraphNode->TemplateGuid = Asset->NodeTemplateGuids[0];
	Graph->AddNode(FovGraphNode, false, false);
	FovGraphNode->AllocateDefaultPins();

	UEdGraphPin* OutPinA = GetA->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UEdGraphPin* OutPinB = GetB->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UEdGraphPin* InPin = FovGraphNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
	UTEST_NOT_NULL("OutPinA exists", OutPinA);
	UTEST_NOT_NULL("OutPinB exists", OutPinB);
	UTEST_NOT_NULL("FieldOfView input pin exists", InPin);

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
	UTEST_EQUAL("Output -> Input returns BREAK_OTHERS_B",
		Schema->CanCreateConnection(OutPinA, InPin).Response, CONNECT_RESPONSE_BREAK_OTHERS_B);
	UTEST_EQUAL("Input -> Output returns BREAK_OTHERS_A",
		Schema->CanCreateConnection(InPin, OutPinA).Response, CONNECT_RESPONSE_BREAK_OTHERS_A);

	// Connect OutPinA -> InPin, then connect InPin -> OutPinB (reversed drag direction).
	UTEST_TRUE("Connect OutPinA -> InPin", Schema->TryCreateConnection(OutPinA, InPin));
	UTEST_EQUAL("InPin linked to OutPinA", InPin->LinkedTo.Num(), 1);
	UTEST_TRUE("Connect InPin -> OutPinB replaces input link via BREAK_OTHERS_A",
		Schema->TryCreateConnection(InPin, OutPinB));
	UTEST_EQUAL("InPin has single connection after reversed drag", InPin->LinkedTo.Num(), 1);
	UTEST_EQUAL("InPin now points to OutPinB", InPin->LinkedTo[0], OutPinB);
	UTEST_EQUAL("OutPinA unlinked cleanly", OutPinA->LinkedTo.Num(), 0);

	return true;
}

// ============================================================================
// [P1-DC-05][P1-DC-07] Reroute PropagatePinType calls Modify() and Undo/Redo
// restores pin types cleanly without mutating sibling links mid-transaction.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4RerouteUndoModifyTest,
	"ComposableCameraSystem.Batch4.Editor.ReroutePropagatePinTypeModifyAndUndo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4RerouteUndoModifyTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	FComposableCameraInternalVariable FloatVar;
	FloatVar.VariableGuid = FGuid::NewGuid();
	FloatVar.VariableName = TEXT("TestFloat");
	FloatVar.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(FloatVar);

	UComposableCameraVariableGraphNode* GetVar =
		NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
	GetVar->CreateNewGuid();
	GetVar->VariableGuid = FloatVar.VariableGuid;
	GetVar->VariableName = FloatVar.VariableName;
	GetVar->bIsSetter = false;
	GetVar->CachedVariableType = FloatVar.VariableType;
	GetVar->bHasValidCachedType = true;
	Graph->AddNode(GetVar, false, false);
	GetVar->AllocateDefaultPins();

	UComposableCameraRerouteGraphNode* Knot =
		NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
	Knot->CreateNewGuid();
	Graph->AddNode(Knot, false, false);
	Knot->AllocateDefaultPins();

	UEdGraphPin* FloatOut = GetVar->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	UTEST_NOT_NULL("FloatOut pin exists", FloatOut);
	UTEST_EQUAL("Reroute starts as Wildcard", Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
	{
		const FScopedTransaction Tx(NSLOCTEXT("Batch4Test", "WireReroute", "Wire Reroute"));
		GetVar->Modify();
		UTEST_TRUE("Connect FloatOut -> Reroute", Schema->TryCreateConnection(FloatOut, Knot->GetInputPin()));
	}

	UTEST_EQUAL("Reroute adopted PC_Real after wiring", Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Real);
	UTEST_EQUAL("Reroute output adopted PC_Real", Knot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Real);

	UTEST_TRUE("Undo wire transaction succeeds", GEditor->UndoTransaction());
	UTEST_EQUAL("Undo restores Reroute input to Wildcard (Modify was called)",
		Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
	UTEST_EQUAL("Undo restores Reroute output to Wildcard",
		Knot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
	UTEST_EQUAL("Undo removes Reroute link", Knot->GetInputPin()->LinkedTo.Num(), 0);

	UTEST_TRUE("Redo wire transaction succeeds", GEditor->RedoTransaction());
	UTEST_EQUAL("Redo restores Reroute input to PC_Real",
		Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Real);
	UTEST_EQUAL("Redo restores Reroute link", Knot->GetInputPin()->LinkedTo.Num(), 1);

	return true;
}

// ============================================================================
// [#17] SyncPhase_MigrateExposedParameters prunes removed & type-changed pins.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4MigrateExposedParametersPruneTest,
	"ComposableCameraSystem.Batch4.Editor.MigrateExposedParametersPrunesStaleAndTypeChanged",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4MigrateExposedParametersPruneTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates.Add(FovTemplate);
	Asset->NodeTemplateGuids.Add(FGuid::NewGuid());

	UComposableCameraNodeGraphNode* FovGraphNode =
		NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	FovGraphNode->CreateNewGuid();
	FovGraphNode->NodeTemplate = FovTemplate;
	FovGraphNode->NodeIndex = 0;
	FovGraphNode->TemplateGuid = Asset->NodeTemplateGuids[0];
	Graph->AddNode(FovGraphNode, false, false);
	FovGraphNode->AllocateDefaultPins();

	// Wire Start -> FovGraphNode -> Output so FovTemplate is synced at index 0.
	UEdGraphPin* StartOut = nullptr;
	UEdGraphPin* OutputIn = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* S = Cast<UComposableCameraStartGraphNode>(Node))
		{
			StartOut = S->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
		}
		else if (auto* O = Cast<UComposableCameraOutputGraphNode>(Node))
		{
			OutputIn = O->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);
		}
	}
	UTEST_NOT_NULL("StartOut found", StartOut);
	UTEST_NOT_NULL("OutputIn found", OutputIn);
	StartOut->MakeLinkTo(FovGraphNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input));
	FovGraphNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output)->MakeLinkTo(OutputIn);

	// Seed 3 exposed parameters: 1 valid, 1 removed pin name, 1 mismatched pin type.
	FComposableCameraExposedParameter ValidParam;
	ValidParam.ParameterName = TEXT("ValidFOV");
	ValidParam.PinType = EComposableCameraPinType::Float;
	ValidParam.TargetNodeIndex = 0;
	ValidParam.TargetPinName = TEXT("FieldOfView");
	Asset->ExposedParameters.Add(ValidParam);

	FComposableCameraExposedParameter RemovedPinParam;
	RemovedPinParam.ParameterName = TEXT("StaleRemoved");
	RemovedPinParam.PinType = EComposableCameraPinType::Float;
	RemovedPinParam.TargetNodeIndex = 0;
	RemovedPinParam.TargetPinName = TEXT("DeletedPinName");
	Asset->ExposedParameters.Add(RemovedPinParam);

	FComposableCameraExposedParameter TypeChangedParam;
	TypeChangedParam.ParameterName = TEXT("StaleTypeChanged");
	TypeChangedParam.PinType = EComposableCameraPinType::Vector3D;
	TypeChangedParam.TargetNodeIndex = 0;
	TypeChangedParam.TargetPinName = TEXT("FieldOfView");
	Asset->ExposedParameters.Add(TypeChangedParam);

	Graph->SyncToTypeAsset(/*bLogBuildResult=*/false);

	UTEST_EQUAL("Only valid exposed parameter survives migration", Asset->ExposedParameters.Num(), 1);
	UTEST_EQUAL("Surviving parameter is ValidFOV", Asset->ExposedParameters[0].ParameterName, FName(TEXT("ValidFOV")));

	return true;
}

// ============================================================================
// [#15] FWorldReferenceRemapper clears non-Actor PIE-world-outered UObjects on DetachRuntime.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4WorldRemapperNonActorPIETest,
	"ComposableCameraSystem.Batch4.Editor.WorldReferenceRemapperClearsNonActorPIEObjects",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4WorldRemapperNonActorPIETest::RunTest(const FString& /*Parameters*/)
{
	UWorld* PIEWorld = UWorld::CreateWorld(EWorldType::PIE, false);
	UTEST_NOT_NULL("PIE world created", PIEWorld);

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraHitchcockZoomNode* Template =
		NewObject<UComposableCameraHitchcockZoomNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates = { Template };
	Asset->NodeTemplateGuids = { FGuid::NewGuid() };
	Asset->NodePinOverrides.SetNum(1);
	Asset->ExecutionOrder = { 0 };

	TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(PIEWorld));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), Asset.Get(), FComposableCameraParameterBlock());

	FComposableCameraLiveEditSession Session;
	UTEST_TRUE("LiveEditSession bound PIE camera", Session.BindCamera(Camera.Get()));
	UTEST_TRUE("Selected node 0", Session.SelectNode(0));

	UComposableCameraHitchcockZoomNode* EditingNode =
		Cast<UComposableCameraHitchcockZoomNode>(Session.GetEditingNode(0));
	UTEST_NOT_NULL("EditingNode available", EditingNode);

	// Non-Actor UObject outered directly to the PIE world (not an AActor or component).
	UCurveFloat* PIEWorldCurve = NewObject<UCurveFloat>(PIEWorld, NAME_None, RF_Transient);
	EditingNode->FOVDeltaCurve = PIEWorldCurve;
	FString Reason;
	UTEST_TRUE("Applying non-Actor PIE curve to live trial succeeds",
		Session.ApplyProperty(TEXT("FOVDeltaCurve"), Reason));

	// ApplyToAsset must reject saving a PIE-world-outered non-Actor UObject into the asset.
	UTEST_FALSE("ApplyToAsset rejects non-Actor PIE-world UObject reference",
		Session.ApplyToAsset(Reason));

	// DetachRuntime must strip the non-Actor PIE-world UObject from FGCObject-rooted proxies.
	Session.DetachRuntime();
	UTEST_NULL("DetachRuntime cleared non-Actor PIE-world UObject reference from EditingNode",
		EditingNode->FOVDeltaCurve.Get());

	Camera->Retire();
	PIEWorld->DestroyWorld(false);
	return true;
}

// ============================================================================
// [Cycle-1 P1 #1] NewNode PerformAction auto-wire lives inside the same
// FScopedTransaction as node creation so Ctrl+Z restores prior FromPin links
// with zero dangling pointers.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4NewNodeAutoWireUndoTest,
	"ComposableCameraSystem.Batch4.Editor.NewNodeAutoWireUndoRestoresLinks",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4NewNodeAutoWireUndoTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	UEdGraphPin* StartOut = nullptr;
	UEdGraphPin* OutputIn = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* StartNode = Cast<UComposableCameraStartGraphNode>(Node))
		{
			StartOut = StartNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
		}
		else if (auto* OutputNode = Cast<UComposableCameraOutputGraphNode>(Node))
		{
			OutputIn = OutputNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);
		}
	}
	UTEST_NOT_NULL("StartOut pin exists", StartOut);
	UTEST_NOT_NULL("OutputIn pin exists", OutputIn);

	// Establish initial baseline link Start -> Output before invoking the schema action.
	StartOut->MakeLinkTo(OutputIn);
	UTEST_EQUAL("Baseline StartOut has 1 link", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("Baseline StartOut links to OutputIn", StartOut->LinkedTo[0], OutputIn);

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
	FGraphContextMenuBuilder ContextMenuBuilder(Graph);
	ContextMenuBuilder.FromPin = StartOut;
	Schema->GetGraphContextActions(ContextMenuBuilder);

	const FText TargetMenuDesc =
		UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(UComposableCameraFieldOfViewNode::StaticClass());
	TSharedPtr<FEdGraphSchemaAction> NewFovAction;
	for (int32 Index = 0; Index < ContextMenuBuilder.GetNumActions(); ++Index)
	{
		const TSharedPtr<FEdGraphSchemaAction>& Action = ContextMenuBuilder.GetSchemaAction(Index);
		if (Action.IsValid() && Action->GetMenuDescription().EqualTo(TargetMenuDesc))
		{
			NewFovAction = Action;
			break;
		}
	}
	UTEST_TRUE("Found NewNode schema action for FieldOfView", NewFovAction.IsValid());

	UEdGraphNode* NewNode = NewFovAction->PerformAction(Graph, StartOut, FVector2f(200.f, 0.f), /*bSelectNewNode=*/true);
	UTEST_NOT_NULL("PerformAction spawned new camera node", NewNode);

	UEdGraphPin* NewExecIn = NewNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);
	UTEST_NOT_NULL("New node has ExecIn pin", NewExecIn);
	UTEST_EQUAL("TypeAsset gained 1 node template", Asset->NodeTemplates.Num(), 1);
	UTEST_EQUAL("StartOut auto-wired to NewNode ExecIn", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("StartOut links to NewNode ExecIn", StartOut->LinkedTo[0], NewExecIn);
	UTEST_EQUAL("OutputIn unlinked by BREAK_OTHERS_AB during auto-wire", OutputIn->LinkedTo.Num(), 0);

	// A single Ctrl+Z must undo both node creation and auto-wiring, restoring Start -> Output.
	UTEST_TRUE("Single UndoTransaction succeeds", GEditor->UndoTransaction());
	UTEST_FALSE("NewNode removed from graph on Undo", Graph->Nodes.Contains(NewNode));
	UTEST_EQUAL("TypeAsset NodeTemplates restored to 0 on Undo", Asset->NodeTemplates.Num(), 0);
	UTEST_EQUAL("StartOut restored to 1 link on Undo", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("StartOut restored prior OutputIn link with zero dangling pointers", StartOut->LinkedTo[0], OutputIn);
	UTEST_EQUAL("OutputIn restored reciprocal link to StartOut", OutputIn->LinkedTo.Num(), 1);
	UTEST_EQUAL("OutputIn links back to StartOut", OutputIn->LinkedTo[0], StartOut);

	return true;
}

// ============================================================================
// [Cycle-1 P1 #2] SComposableCameraVariableGraphNode uses TWeakObjectPtr and
// safely guards all dereferences after GC.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4VariableGraphNodeWeakPtrTest,
	"ComposableCameraSystem.Batch4.Editor.VariableGraphNodeWeakPointerSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4VariableGraphNodeWeakPtrTest::RunTest(const FString& /*Parameters*/)
{
	UComposableCameraNodeGraph* EphemeralGraph =
		NewObject<UComposableCameraNodeGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	EphemeralGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();

	UComposableCameraVariableGraphNode* EphemeralVarNode =
		NewObject<UComposableCameraVariableGraphNode>(EphemeralGraph, NAME_None, RF_Transient);
	EphemeralVarNode->CreateNewGuid();
	EphemeralVarNode->VariableName = TEXT("EphemeralFloat");
	EphemeralVarNode->bIsSetter = false;
	EphemeralVarNode->CachedVariableType = EComposableCameraPinType::Float;
	EphemeralVarNode->bHasValidCachedType = true;
	EphemeralVarNode->DebugState.bIsActive = true;
	EphemeralVarNode->DebugState.DisplayValue = TEXT("42.0");
	EphemeralGraph->AddNode(EphemeralVarNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	EphemeralVarNode->AllocateDefaultPins();

	TSharedPtr<SComposableCameraVariableGraphNode> Widget =
		SNew(SComposableCameraVariableGraphNode, EphemeralVarNode);
	UTEST_TRUE("Weak ref valid while variable node is alive", Widget->IsVariableGraphNodeValidForTesting());
	UTEST_TRUE("IsDebugActive returns true while variable node is alive", Widget->IsDebugActiveForTesting());

	// Destroy the backing UObject and collect garbage while Slate widget outlives it.
	EphemeralVarNode->MarkAsGarbage();
	EphemeralGraph->MarkAsGarbage();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	UTEST_FALSE("Weak ref invalidated after GC", Widget->IsVariableGraphNodeValidForTesting());
	UTEST_FALSE("IsDebugActive safely returns false after GC", Widget->IsDebugActiveForTesting());

	// Calling PaintDebugFooter after GC must early-out without touching the freed node.
	FSlateWindowElementList DrawElements(TSharedPtr<SWindow>{});
	const FGeometry DummyGeometry;
	const FSlateRect DummyCullingRect;
	Widget->PaintDebugFooterForTesting(DummyGeometry, DummyCullingRect, DrawElements, 0);

	Widget.Reset();
	return true;
}

// ============================================================================
// [Cycle-1 P1 #3] FComposableCameraTypeAssetEditorToolkit::PostUndo rebuilds
// from authoritative TypeAsset instead of wiping NodeTemplates when
// HydrateFromTypeAsset() fails.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4PostUndoHydrateFailureTest,
	"ComposableCameraSystem.Batch4.Editor.PostUndoHydrateFailureRebuildsWithoutWipingTemplates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4PostUndoHydrateFailureTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	const FGuid AuthoritativeGuid = FGuid::NewGuid();
	Asset->NodeTemplates = { FovTemplate };
	Asset->NodeTemplateGuids = { AuthoritativeGuid };
	Asset->NodePinOverrides.SetNum(1);
	Asset->ExecutionOrder = { 0 };

	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	// Open the toolkit on the clean authoritative asset first.
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	UTEST_NOT_NULL("AssetEditorSubsystem available", AssetEditorSubsystem);

	Asset->EditorGraph = Graph;
	UTEST_TRUE("OpenEditorForAsset opens TypeAsset toolkit", AssetEditorSubsystem->OpenEditorForAsset(Asset.Get()));
	ON_SCOPE_EXIT
	{
		AssetEditorSubsystem->CloseAllEditorsForAsset(Asset.Get());
	};

	IAssetEditorInstance* EditorInst = AssetEditorSubsystem->FindEditorForAsset(Asset.Get(), /*bFocusIfOpen=*/false);
	UTEST_NOT_NULL("Editor instance registered", EditorInst);
	FComposableCameraTypeAssetEditorToolkit* Toolkit =
		static_cast<FComposableCameraTypeAssetEditorToolkit*>(EditorInst);

	// Simulate FTransaction::Apply() restoring a broken unhydrated graph node WITHOUT calling
	// UEdGraph::AddNode() (which would fire OnGraphChanged -> SyncToTypeAsset before PostUndo).
	Graph->Nodes.Reset();
	UComposableCameraNodeGraphNode* BrokenPostOpenNode =
		NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	BrokenPostOpenNode->CreateNewGuid();
	BrokenPostOpenNode->NodeTemplate = nullptr;
	BrokenPostOpenNode->NodeIndex = 0;
	BrokenPostOpenNode->TemplateGuid = FGuid::NewGuid();
	Graph->Nodes.Add(BrokenPostOpenNode);
	BrokenPostOpenNode->AllocateDefaultPins();
	UTEST_EQUAL("Precondition: TypeAsset retains NodeTemplate before PostUndo", Asset->NodeTemplates.Num(), 1);
	UTEST_FALSE("Precondition: HydrateFromTypeAsset fails on mismatched unhydrated graph",
		Graph->HydrateFromTypeAsset());
	Toolkit->SetNodeGraphForTesting(Graph);

	// PostUndo must rebuild from TypeAsset rather than running SyncToTypeAsset with null templates.
	Toolkit->TriggerPostUndoForTesting(/*bSuccess=*/true);

	UTEST_EQUAL("TypeAsset retains its authoritative NodeTemplate", Asset->NodeTemplates.Num(), 1);
	UTEST_EQUAL("TypeAsset NodeTemplate[0] is untouched FovTemplate",
		Asset->NodeTemplates[0].Get(), static_cast<UComposableCameraCameraNodeBase*>(FovTemplate));

	UComposableCameraNodeGraphNode* RebuiltFovNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* CameraNode = Cast<UComposableCameraNodeGraphNode>(Node))
		{
			RebuiltFovNode = CameraNode;
			break;
		}
	}
	UTEST_NOT_NULL("Graph rebuilt camera node from TypeAsset", RebuiltFovNode);
	UTEST_EQUAL("Rebuilt node bound to FovTemplate",
		RebuiltFovNode->NodeTemplate.Get(), static_cast<UComposableCameraCameraNodeBase*>(FovTemplate));
	UTEST_EQUAL("Rebuilt node preserves authoritative TemplateGuid", RebuiltFovNode->TemplateGuid, AuthoritativeGuid);

	return true;
}

// ============================================================================
// [Cycle-1 P1 #4] FComposableCameraParameterTableRowCustomization checks
// FSoftObjectProperty before FObjectPropertyBase so unloaded soft assets load
// via LoadSynchronous() across CameraType, PatchAsset, and ActionAsset.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4SoftObjectCustomizationLoadTest,
	"ComposableCameraSystem.Batch4.Editor.SoftObjectPropertyCustomizationLoadsUnloadedAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4SoftObjectCustomizationLoadTest::RunTest(const FString& /*Parameters*/)
{
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4SoftLoad_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4SoftLoad_%s"), *UniqueId));

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	const FString CameraPkgName = MountRoot + TEXT("SoftTestCamera");
	const FString PatchPkgName = MountRoot + TEXT("SoftTestPatch");
	const FString ActionPkgName = MountRoot + TEXT("SoftTestAction");

	ON_SCOPE_EXIT
	{
		for (const FString& PkgName : { CameraPkgName, PatchPkgName, ActionPkgName })
		{
			if (UPackage* LoadedPkg = FindPackage(nullptr, *PkgName))
			{
				ResetLoaders(LoadedPkg);
				LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
				LoadedPkg->MarkAsGarbage();
			}
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	auto SaveAndUnloadAsset = [this](const FString& PkgName, UObject* AssetObj, UPackage* Pkg, FSoftObjectPath& OutPath) -> bool
	{
		const FString Filename = FPackageName::LongPackageNameToFilename(PkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(*FString::Printf(TEXT("Save temp package %s"), *PkgName),
				UPackage::SavePackage(Pkg, AssetObj, *Filename, SaveArgs)))
		{
			return false;
		}
		OutPath = FSoftObjectPath(AssetObj);

		ResetLoaders(Pkg);
		TArray<UObject*> ObjectsInPkg;
		GetObjectsWithPackage(Pkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
		for (UObject* Obj : ObjectsInPkg)
		{
			if (Obj)
			{
				Obj->ClearFlags(RF_Public | RF_Standalone);
				Obj->MarkAsGarbage();
			}
		}
		Pkg->ClearFlags(RF_Public | RF_Standalone);
		Pkg->MarkAsGarbage();
		return true;
	};

	FSoftObjectPath CameraPath;
	{
		UPackage* Pkg = CreatePackage(*CameraPkgName);
		UComposableCameraTypeAsset* CamAsset = NewObject<UComposableCameraTypeAsset>(Pkg, TEXT("SoftTestCamera"), RF_Public | RF_Standalone);
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(CamAsset, TEXT("FovTemplate"));
		CamAsset->NodeTemplates.Add(FovNode);
		CamAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		CamAsset->NodePinOverrides.SetNum(1);
		CamAsset->ExecutionOrder = { 0 };
		FComposableCameraExposedParameter Param;
		Param.ParameterName = TEXT("SoftCameraFOV");
		Param.DisplayName = FText::FromString(TEXT("Soft Camera FOV"));
		Param.PinType = EComposableCameraPinType::Float;
		Param.TargetNodeIndex = 0;
		Param.TargetPinName = TEXT("FieldOfView");
		CamAsset->ExposedParameters.Add(Param);
		CamAsset->Build(/*bLogResult=*/false);
		if (!SaveAndUnloadAsset(CameraPkgName, CamAsset, Pkg, CameraPath))
		{
			return false;
		}
	}

	FSoftObjectPath PatchPath;
	{
		UPackage* Pkg = CreatePackage(*PatchPkgName);
		UComposableCameraPatchTypeAsset* PatchAsset = NewObject<UComposableCameraPatchTypeAsset>(Pkg, TEXT("SoftTestPatch"), RF_Public | RF_Standalone);
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(PatchAsset, TEXT("FovTemplate"));
		PatchAsset->NodeTemplates.Add(FovNode);
		PatchAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		PatchAsset->NodePinOverrides.SetNum(1);
		PatchAsset->ExecutionOrder = { 0 };
		FComposableCameraExposedParameter Param;
		Param.ParameterName = TEXT("SoftPatchStrength");
		Param.DisplayName = FText::FromString(TEXT("Soft Patch Strength"));
		Param.PinType = EComposableCameraPinType::Float;
		Param.TargetNodeIndex = 0;
		Param.TargetPinName = TEXT("FieldOfView");
		PatchAsset->ExposedParameters.Add(Param);
		PatchAsset->Build(/*bLogResult=*/false);
		if (!SaveAndUnloadAsset(PatchPkgName, PatchAsset, Pkg, PatchPath))
		{
			return false;
		}
	}

	FSoftObjectPath ActionPath;
	{
		UPackage* Pkg = CreatePackage(*ActionPkgName);
		UComposableCameraActionTypeAsset* ActionAsset = NewObject<UComposableCameraActionTypeAsset>(Pkg, TEXT("SoftTestAction"), RF_Public | RF_Standalone);
		ActionAsset->ActionTemplate = NewObject<UComposableCameraMoveToAction>(ActionAsset, TEXT("MoveToTemplate"));
		if (!SaveAndUnloadAsset(ActionPkgName, ActionAsset, Pkg, ActionPath))
		{
			return false;
		}
	}

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_NULL("CameraType asset is unloaded before customization", CameraPath.ResolveObject());
	UTEST_NULL("PatchAsset is unloaded before customization", PatchPath.ResolveObject());
	UTEST_NULL("ActionAsset is unloaded before customization", ActionPath.ResolveObject());

	TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transient));
	Profile->Camera.CameraType = TSoftObjectPtr<UComposableCameraTypeAsset>(CameraPath);
	Profile->Camera.Parameters.Values.Add(TEXT("SoftCameraFOV"), TEXT("72.0"));
	Profile->Patch.PatchAsset = TSoftObjectPtr<UComposableCameraPatchTypeAsset>(PatchPath);
	Profile->Patch.Parameters.Values.Add(TEXT("SoftPatchStrength"), TEXT("0.5"));
	Profile->Action.ActionAsset = TSoftObjectPtr<UComposableCameraActionTypeAsset>(ActionPath);

	auto GatherRowLabels = [](const TSharedRef<IPropertyRowGenerator>& Generator) -> TSet<FString>
	{
		TSet<FString> Labels;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			TArray<FString> FilterStrings;
			Node->GetFilterStrings(FilterStrings);
			for (const FString& Label : FilterStrings)
			{
				Labels.Add(Label);
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};
		for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
		{
			Visit(Root);
		}
		return Labels;
	};

	auto MakeGenerator = []() -> TSharedRef<IPropertyRowGenerator>
	{
		FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		TSharedRef<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Generator->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		Generator->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
		return Generator;
	};

	// 1. Unloaded CameraType soft reference
	{
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		const TSharedRef<IPropertyRowGenerator> Generator = MakeGenerator();
		Generator->SetObjects({ Profile.Get() });
		const TSet<FString> Labels = GatherRowLabels(Generator);
		UTEST_NOT_NULL("Customization synchronously loaded unloaded CameraType asset", CameraPath.ResolveObject());
		UTEST_TRUE("CameraType exposed parameter row rendered", Labels.Contains(TEXT("Soft Camera FOV")));
		UTEST_TRUE("Existing CameraType override preserved", Profile->Camera.Parameters.Values.Contains(TEXT("SoftCameraFOV")));
	}

	// 2. Unloaded PatchAsset soft reference
	{
		Profile->Type = EComposableCameraMeshProfileType::Patch;
		const TSharedRef<IPropertyRowGenerator> Generator = MakeGenerator();
		Generator->SetObjects({ Profile.Get() });
		const TSet<FString> Labels = GatherRowLabels(Generator);
		UTEST_NOT_NULL("Customization synchronously loaded unloaded PatchAsset", PatchPath.ResolveObject());
		UTEST_TRUE("PatchAsset exposed parameter row rendered", Labels.Contains(TEXT("Soft Patch Strength")));
		UTEST_TRUE("Existing PatchAsset override preserved", Profile->Patch.Parameters.Values.Contains(TEXT("SoftPatchStrength")));
	}

	// 3. Unloaded ActionAsset soft reference
	{
		Profile->Type = EComposableCameraMeshProfileType::Action;
		const TSharedRef<IPropertyRowGenerator> Generator = MakeGenerator();
		Generator->SetObjects({ Profile.Get() });
		const TSet<FString> Labels = GatherRowLabels(Generator);
		UTEST_NOT_NULL("Customization synchronously loaded unloaded ActionAsset", ActionPath.ResolveObject());
		UTEST_TRUE("ActionAsset exposed property row rendered", Labels.Contains(TEXT("Target Position")));
	}

	return true;
}

// ============================================================================
// [Cycle-2 P1 #1] Schema BreakSinglePinLink / BreakPinLinks / BreakNodeLinks
// open an FScopedTransaction so GEditor->UndoTransaction() restores wires.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4SchemaBreakPinLinkUndoTest,
	"ComposableCameraSystem.Batch4.Editor.SchemaBreakPinLinkCreatesUndoTransaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4SchemaBreakPinLinkUndoTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	UComposableCameraStartGraphNode* StartNode = nullptr;
	UComposableCameraOutputGraphNode* OutputNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* S = Cast<UComposableCameraStartGraphNode>(Node))
		{
			StartNode = S;
		}
		else if (auto* O = Cast<UComposableCameraOutputGraphNode>(Node))
		{
			OutputNode = O;
		}
	}
	UTEST_NOT_NULL("StartNode found", StartNode);
	UTEST_NOT_NULL("OutputNode found", OutputNode);

	UEdGraphPin* StartOut = StartNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UEdGraphPin* OutputIn = OutputNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);
	UTEST_NOT_NULL("StartOut pin exists", StartOut);
	UTEST_NOT_NULL("OutputIn pin exists", OutputIn);

	StartOut->MakeLinkTo(OutputIn);
	UTEST_EQUAL("Baseline wire established", StartOut->LinkedTo.Num(), 1);

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();

	// 1. BreakSinglePinLink creates its own undo transaction.
	Schema->BreakSinglePinLink(StartOut, OutputIn);
	UTEST_EQUAL("BreakSinglePinLink removed StartOut link", StartOut->LinkedTo.Num(), 0);
	UTEST_EQUAL("BreakSinglePinLink removed OutputIn link", OutputIn->LinkedTo.Num(), 0);
	UTEST_TRUE("Undo restores wire after BreakSinglePinLink", GEditor->UndoTransaction());
	UTEST_EQUAL("StartOut link count restored after BreakSinglePinLink undo", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("StartOut points back to OutputIn after undo", StartOut->LinkedTo[0], OutputIn);

	// 2. BreakPinLinks creates its own undo transaction.
	Schema->BreakPinLinks(*StartOut, /*bSendsNodeNotification=*/true);
	UTEST_EQUAL("BreakPinLinks removed StartOut link", StartOut->LinkedTo.Num(), 0);
	UTEST_TRUE("Undo restores wire after BreakPinLinks", GEditor->UndoTransaction());
	UTEST_EQUAL("StartOut link count restored after BreakPinLinks undo", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("StartOut points back to OutputIn after BreakPinLinks undo", StartOut->LinkedTo[0], OutputIn);

	// 3. BreakNodeLinks creates its own undo transaction.
	Schema->BreakNodeLinks(*StartNode);
	UTEST_EQUAL("BreakNodeLinks removed StartOut link", StartOut->LinkedTo.Num(), 0);
	UTEST_TRUE("Undo restores wire after BreakNodeLinks", GEditor->UndoTransaction());
	UTEST_EQUAL("StartOut link count restored after BreakNodeLinks undo", StartOut->LinkedTo.Num(), 1);
	UTEST_EQUAL("StartOut points back to OutputIn after BreakNodeLinks undo", StartOut->LinkedTo[0], OutputIn);

	return true;
}

// ============================================================================
// [Cycle-2 P1 #2] Toolkit PostUndo reconciles orphaned selection & Details
// panel object back to TypeAsset instead of dangling UEdGraphNode.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ToolkitPostUndoReconcilesDetailsTest,
	"ComposableCameraSystem.Batch4.Editor.ToolkitPostUndoReconcilesOrphanedDetailsObject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ToolkitPostUndoReconcilesDetailsTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates = { FovTemplate };
	Asset->NodeTemplateGuids = { FGuid::NewGuid() };
	Asset->NodePinOverrides.SetNum(1);
	Asset->ExecutionOrder = { 0 };

	UComposableCameraNodeGraph* Graph = CreateBatch4TestGraph(Asset.Get());

	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	UTEST_NOT_NULL("AssetEditorSubsystem available", AssetEditorSubsystem);

	Asset->EditorGraph = Graph;
	UTEST_TRUE("OpenEditorForAsset opens TypeAsset toolkit", AssetEditorSubsystem->OpenEditorForAsset(Asset.Get()));
	ON_SCOPE_EXIT
	{
		AssetEditorSubsystem->CloseAllEditorsForAsset(Asset.Get());
	};

	IAssetEditorInstance* EditorInst = AssetEditorSubsystem->FindEditorForAsset(Asset.Get(), /*bFocusIfOpen=*/false);
	UTEST_NOT_NULL("Editor instance registered", EditorInst);
	FComposableCameraTypeAssetEditorToolkit* Toolkit =
		static_cast<FComposableCameraTypeAssetEditorToolkit*>(EditorInst);

	// Create an unhydrated node that will be orphaned when PostUndo triggers RebuildFromTypeAsset().
	Graph->Nodes.Reset();
	UComposableCameraNodeGraphNode* OrphanedNode =
		NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	OrphanedNode->CreateNewGuid();
	OrphanedNode->NodeTemplate = nullptr;
	OrphanedNode->NodeIndex = 0;
	OrphanedNode->TemplateGuid = FGuid::NewGuid();
	Graph->Nodes.Add(OrphanedNode);
	OrphanedNode->AllocateDefaultPins();

	Toolkit->SetNodeGraphForTesting(Graph);
	Toolkit->SetDetailsObjectForTesting(OrphanedNode);
	UTEST_EQUAL("Precondition: Details bound to soon-to-be-orphaned node",
		Toolkit->GetCurrentDetailsObjectForTesting(), static_cast<UObject*>(OrphanedNode));

	Toolkit->TriggerPostUndoForTesting(/*bSuccess=*/true);

	UTEST_FALSE("OrphanedNode is no longer in Graph->Nodes after rebuild", Graph->Nodes.Contains(OrphanedNode));
	UTEST_EQUAL("CurrentDetailsObject repointed to TypeAsset after PostUndo",
		Toolkit->GetCurrentDetailsObjectForTesting(), static_cast<UObject*>(Asset.Get()));

	if (TSharedPtr<IDetailsView> DetailsView = Toolkit->GetNodeDetailsViewForTesting())
	{
		const TArray<TWeakObjectPtr<UObject>>& Selected = DetailsView->GetSelectedObjects();
		UTEST_EQUAL("NodeDetailsView holds single selected object", Selected.Num(), 1);
		UTEST_EQUAL("NodeDetailsView repointed to TypeAsset", Selected[0].Get(), static_cast<UObject*>(Asset.Get()));
	}

	return true;
}

// ============================================================================
// [Cycle-2 P1 #3] SComposableCameraGraphNode::GetToolTip() returns null and
// OnPaint() skips SGraphNode::OnPaint safely after backing node is GC'd.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4GraphNodeWidgetDestroyedSafetyTest,
	"ComposableCameraSystem.Batch4.Editor.GraphNodeWidgetSafeWhenNodeDestroyed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4GraphNodeWidgetDestroyedSafetyTest::RunTest(const FString& /*Parameters*/)
{
	UComposableCameraNodeGraph* EphemeralGraph =
		NewObject<UComposableCameraNodeGraph>(GetTransientPackage(), NAME_None, RF_Transient);
	EphemeralGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();

	UComposableCameraFieldOfViewNode* EphemeralTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(EphemeralGraph, NAME_None, RF_Transient);

	UComposableCameraNodeGraphNode* EphemeralNode =
		NewObject<UComposableCameraNodeGraphNode>(EphemeralGraph, NAME_None, RF_Transient);
	EphemeralNode->CreateNewGuid();
	EphemeralNode->NodeTemplate = EphemeralTemplate;
	EphemeralNode->DebugState.bIsActive = true;
	EphemeralNode->DebugState.bHasRuntimeData = true;
	EphemeralGraph->AddNode(EphemeralNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);
	EphemeralNode->AllocateDefaultPins();

	TSharedPtr<SComposableCameraGraphNode> Widget = SNew(SComposableCameraGraphNode, EphemeralNode);
	UTEST_TRUE("GetToolTip returns runtime tooltip while backing node is alive", Widget->GetToolTip().IsValid());

	// Destroy backing node and collect garbage while Slate widget outlives it.
	EphemeralNode->MarkAsGarbage();
	EphemeralTemplate->MarkAsGarbage();
	EphemeralGraph->MarkAsGarbage();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	UTEST_FALSE("GetToolTip returns nullptr after backing node is destroyed", Widget->GetToolTip().IsValid());

	FHittestGrid HitTestGrid;
	const FPaintArgs PaintArgs(nullptr, HitTestGrid, FVector2f::ZeroVector, 0.0, 0.0f);
	FSlateWindowElementList DrawElements(TSharedPtr<SWindow>{});
	const int32 InputLayerId = 7;
	const int32 OutputLayerId = Widget->OnPaint(
		PaintArgs, FGeometry(), FSlateRect(), DrawElements, InputLayerId, FWidgetStyle(), /*bParentEnabled=*/true);
	UTEST_EQUAL("OnPaint skips SGraphNode::OnPaint and returns unchanged LayerId", OutputLayerId, InputLayerId);

	Widget.Reset();
	return true;
}

// ============================================================================
// [Cycle-2 P1 #5] Owning FStructOnScope inside ParameterTableRow and
// InternalVariable customizations roots referenced UObjects across GC.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4CustomizationStructScopeGCRootTest,
	"ComposableCameraSystem.Batch4.Editor.ParameterAndVariableStructScopeRootsUObjectsAcrossGC",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4CustomizationStructScopeGCRootTest::RunTest(const FString& /*Parameters*/)
{
	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto ExpandAllTreeNodes = [](const TSharedRef<IPropertyRowGenerator>& Generator)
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
	};

	// 1. FComposableCameraInternalVariableCustomization roots StructDefaultValueScope.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		UCurveFloat* TransientVarCurve = NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient);
		TWeakObjectPtr<UCurveFloat> WeakVarCurve(TransientVarCurve);

		FComposableCameraInternalVariable Var;
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = TEXT("CurveVar");
		Var.VariableType = EComposableCameraPinType::Struct;
		Var.StructType = FRuntimeFloatCurve::StaticStruct();
		Var.InitialValueBag.AddProperty(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EPropertyBagPropertyType::Struct,
			FRuntimeFloatCurve::StaticStruct());
		FRuntimeFloatCurve CurveStruct;
		CurveStruct.ExternalCurve = TransientVarCurve;
		Var.InitialValueBag.SetValueStruct(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			FConstStructView::Make(CurveStruct));
		Asset->InternalVariables.Add(MoveTemp(Var));

		TSharedPtr<IPropertyRowGenerator> VarGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		VarGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraInternalVariable::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraInternalVariableCustomization::MakeInstance));
		VarGen->SetObjects({ Asset.Get() });
		ExpandAllTreeNodes(VarGen.ToSharedRef());

		// Remove the bag's reference so only the customization's FStructOnScope holds TransientVarCurve.
		Asset->InternalVariables[0].InitialValueBag.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_TRUE("InternalVariable customization FStructOnScope keeps transient UObject alive across GC",
			WeakVarCurve.IsValid());

		VarGen.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Transient UObject collected once InternalVariable customization is destroyed",
			WeakVarCurve.IsValid());
	}

	// 2. FComposableCameraParameterTableRowCustomization roots StructScopes.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable ExposedVar;
		ExposedVar.VariableGuid = FGuid::NewGuid();
		ExposedVar.VariableName = TEXT("ExposedCurve");
		ExposedVar.VariableType = EComposableCameraPinType::Struct;
		ExposedVar.StructType = FRuntimeFloatCurve::StaticStruct();
		CamAsset->ExposedVariables.Add(MoveTemp(ExposedVar));

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transient));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = CamAsset.Get();

		UCurveFloat* TransientParamCurve = NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient);
		TWeakObjectPtr<UCurveFloat> WeakParamCurve(TransientParamCurve);

		Profile->Camera.Parameters.PropertyBag.AddProperty(
			TEXT("ExposedCurve"),
			EPropertyBagPropertyType::Struct,
			FRuntimeFloatCurve::StaticStruct());
		FRuntimeFloatCurve CurveStruct;
		CurveStruct.ExternalCurve = TransientParamCurve;
		Profile->Camera.Parameters.PropertyBag.SetValueStruct(
			TEXT("ExposedCurve"),
			FConstStructView::Make(CurveStruct));

		TSharedPtr<IPropertyRowGenerator> ParamGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		ParamGen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		ParamGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
		ParamGen->SetObjects({ Profile.Get() });
		ExpandAllTreeNodes(ParamGen.ToSharedRef());

		// Remove the bag's reference so only the customization's FStructOnScope holds TransientParamCurve.
		Profile->Camera.Parameters.PropertyBag.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_TRUE("ParameterTableRow customization FStructOnScope keeps transient UObject alive across GC",
			WeakParamCurve.IsValid());

		ParamGen.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Transient UObject collected once ParameterTableRow customization is destroyed",
			WeakParamCurve.IsValid());
	}

	return true;
}

// ============================================================================
// [Cycle-2 P1 #4] Session->Bind() / StartTemplateDraft() fires
// OnBeforeSourceChange BEFORE resetting previous sources so SShotEditorRoot
// clears non-owning FStructOnScope synchronously before GC.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ShotAuthoringSessionSourceChangeTest,
	"ComposableCameraSystem.Batch4.Editor.ShotAuthoringSessionSourceChangeClearsBoundShotBeforeReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ShotAuthoringSessionSourceChangeTest::RunTest(const FString& /*Parameters*/)
{
	TSharedPtr<SShotEditorRoot> Root = SNew(SShotEditorRoot).PersistViewState(false);
	TSharedPtr<FComposableCameraShotAuthoringSession> Session = Root->GetAuthoringSession();
	UTEST_TRUE("AuthoringSession created", Session.IsValid());

	TStrongObjectPtr<UComposableCameraShotAsset> ShotA(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UComposableCameraShotAsset> ShotB(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));

	Root->SetActiveShot(&ShotA->Shot, ShotA.Get());
	UTEST_EQUAL("Root bound ShotA", Root->GetActiveShotForTesting(), &ShotA->Shot);
	UTEST_EQUAL("Root bound ShotA host", Root->GetActiveHost(), static_cast<UObject*>(ShotA.Get()));

	const TFunction<void()> OriginalBefore = Session->OnBeforeSourceChange;
	const TFunction<void()> OriginalRebound = Session->OnSourceRebound;

	// 1. Direct Session->Bind() clears SShotEditorRoot BEFORE replacing old host and rebinds synchronously.
	{
		bool bBeforeFired = false;
		bool bOldHostStillAliveDuringBefore = false;
		bool bRootClearedDuringBefore = false;
		int32 ReboundCount = 0;

		Session->OnBeforeSourceChange = [&]()
		{
			if (!bBeforeFired)
			{
				bBeforeFired = true;
				bOldHostStillAliveDuringBefore = (Session->GetHost() == ShotA.Get());
			}
			if (OriginalBefore) OriginalBefore();
			bRootClearedDuringBefore = (Root->GetActiveShotForTesting() == nullptr && Root->GetActiveHost() == nullptr);
		};
		Session->OnSourceRebound = [&]()
		{
			++ReboundCount;
			if (OriginalRebound) OriginalRebound();
		};

		Session->Bind(&ShotB->Shot, ShotB.Get());

		UTEST_TRUE("Direct Session->Bind fired OnBeforeSourceChange", bBeforeFired);
		UTEST_TRUE("OnBeforeSourceChange fired before Session replaced old host", bOldHostStillAliveDuringBefore);
		UTEST_TRUE("SShotEditorRoot cleared ActiveShot/ActiveHost synchronously during OnBeforeSourceChange", bRootClearedDuringBefore);
		UTEST_EQUAL("OnSourceRebound fired once after direct Bind", ReboundCount, 1);
		UTEST_EQUAL("Root rebound to ShotB synchronously", Root->GetActiveShotForTesting(), &ShotB->Shot);
		UTEST_EQUAL("Root host rebound to ShotB synchronously", Root->GetActiveHost(), static_cast<UObject*>(ShotB.Get()));
	}

	// 2. Direct Session->StartTemplateDraft() fires OnBeforeSourceChange before replacing Scratch/Draft,
	// fires OnSourceRebound once after nested Bind completes, and old Scratch can be GC'd cleanly.
	{
		Session->OnBeforeSourceChange = OriginalBefore;
		Session->OnSourceRebound = OriginalRebound;

		FString Reason;
		UTEST_TRUE("First standalone StartTemplateDraft succeeds",
			Session->StartTemplateDraft(FComposableCameraShot(), FText::FromString(TEXT("Draft1")), nullptr, Reason));
		TWeakObjectPtr<UObject> WeakFirstScratch(Session->GetHost());
		UTEST_TRUE("First standalone draft created Scratch host", WeakFirstScratch.IsValid());
		UTEST_EQUAL("Root synced to first draft Scratch", Root->GetActiveHost(), WeakFirstScratch.Get());

		bool bBeforeFired = false;
		bool bOldScratchAliveDuringBefore = false;
		bool bRootClearedDuringBefore = false;
		int32 ReboundCount = 0;

		Session->OnBeforeSourceChange = [&]()
		{
			if (!bBeforeFired)
			{
				bBeforeFired = true;
				bOldScratchAliveDuringBefore = (Session->GetHost() == WeakFirstScratch.Get());
			}
			if (OriginalBefore) OriginalBefore();
			bRootClearedDuringBefore = (Root->GetActiveShotForTesting() == nullptr && Root->GetActiveHost() == nullptr);
		};
		Session->OnSourceRebound = [&]()
		{
			++ReboundCount;
			if (OriginalRebound) OriginalRebound();
		};

		UTEST_TRUE("Second standalone StartTemplateDraft replaces Scratch",
			Session->StartTemplateDraft(FComposableCameraShot(), FText::FromString(TEXT("Draft2")), nullptr, Reason));

		UTEST_TRUE("StartTemplateDraft fired OnBeforeSourceChange", bBeforeFired);
		UTEST_TRUE("OnBeforeSourceChange fired before Scratch was overwritten", bOldScratchAliveDuringBefore);
		UTEST_TRUE("SShotEditorRoot cleared bound shot before Scratch overwrite", bRootClearedDuringBefore);
		UTEST_EQUAL("OnSourceRebound fired exactly once across StartTemplateDraft->Bind", ReboundCount, 1);
		UTEST_EQUAL("Root synced to second draft host", Root->GetActiveHost(), Session->GetHost());
		UTEST_EQUAL("Root synced to second draft shot", Root->GetActiveShotForTesting(), Session->GetShot());

		// Restore original callbacks before stack locals go out of scope, then verify old Scratch GCs safely.
		Session->OnBeforeSourceChange = OriginalBefore;
		Session->OnSourceRebound = OriginalRebound;

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Previous unrooted Scratch collected cleanly with no dangling SShotEditorRoot references",
			WeakFirstScratch.IsValid());
		UTEST_EQUAL("Root still holds valid second draft host after GC", Root->GetActiveHost(), Session->GetHost());
	}

	Root.Reset();
	return true;
}

// ============================================================================
// [Cycle-3 P1] FStructOnScope::AddReferencedObjects must not gate on
// Scope->IsValid() during GC mark phase, otherwise non-root UScriptStructs
// (such as UUserDefinedStruct) marked Unreachable at GC start are skipped and
// UObjects stored inside the struct scope are erroneously collected.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4UserDefinedStructScopeGCTest,
	"ComposableCameraSystem.Batch4.Editor.StructScopeAddReferencedObjectsWorksForUserDefinedStructDuringGC",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4UserDefinedStructScopeGCTest::RunTest(const FString& /*Parameters*/)
{
	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto ExpandAllTreeNodes = [](const TSharedRef<IPropertyRowGenerator>& Generator)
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
	};

	auto MakeTransientUserStructWithCurveRef = [this](
		UUserDefinedStruct*& OutUserStruct,
		UCurveFloat*& OutCurve,
		FString& OutExportedText) -> bool
	{
		OutUserStruct = FStructureEditorUtils::CreateUserDefinedStruct(
			GetTransientPackage(), NAME_None, RF_Transient);
		UTEST_NOT_NULL("Transient UUserDefinedStruct created", OutUserStruct);
		UTEST_FALSE("Transient UUserDefinedStruct is not RF_RootSet", OutUserStruct->IsRooted());

		const FEdGraphPinType ObjPinType(
			UEdGraphSchema_K2::PC_Object,
			NAME_None,
			UCurveFloat::StaticClass(),
			EPinContainerType::None,
			/*bInIsReference=*/false,
			FEdGraphTerminalType());
		UTEST_TRUE("Added UCurveFloat* member variable to UUserDefinedStruct",
			FStructureEditorUtils::AddVariable(OutUserStruct, ObjPinType));

		// Clear editor undo transactions recorded by AddVariable so GEditor->Trans
		// does not keep OutUserStruct (via EditorData) strongly rooted across GC.
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}

		FObjectProperty* CurveProp = nullptr;
		for (TFieldIterator<FObjectProperty> It(OutUserStruct); It; ++It)
		{
			if (It->PropertyClass && It->PropertyClass->IsChildOf(UCurveFloat::StaticClass()))
			{
				CurveProp = *It;
				break;
			}
		}
		UTEST_NOT_NULL("Compiled UUserDefinedStruct contains UCurveFloat* FObjectProperty", CurveProp);

		OutCurve = NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient);
		UTEST_NOT_NULL("Transient UCurveFloat created", OutCurve);

		FStructOnScope SeedScope(OutUserStruct);
		UTEST_TRUE("Seed FStructOnScope initialized", SeedScope.IsValid());
		CurveProp->SetObjectPropertyValue_InContainer(SeedScope.GetStructMemory(), OutCurve);

		OutExportedText.Reset();
		OutUserStruct->ExportText(
			OutExportedText,
			SeedScope.GetStructMemory(),
			/*Defaults=*/nullptr,
			/*OwnerObject=*/nullptr,
			PPF_None,
			/*ExportRootScope=*/nullptr);
		UTEST_FALSE("Exported UUserDefinedStruct text is non-empty", OutExportedText.IsEmpty());

		FStructOnScope VerifyScope(OutUserStruct);
		OutUserStruct->ImportText(
			*OutExportedText,
			VerifyScope.GetStructMemory(),
			/*OwnerObject=*/nullptr,
			PPF_None,
			GLog,
			OutUserStruct->GetName(),
			/*bAllowNativeOverride=*/true);
		UTEST_EQUAL("Round-trip ImportText restores transient UCurveFloat* into UUserDefinedStruct",
			CurveProp->GetObjectPropertyValue_InContainer(VerifyScope.GetStructMemory()),
			static_cast<UObject*>(OutCurve));
		return true;
	};

	// 1. FComposableCameraInternalVariableCustomization roots non-root UUserDefinedStruct & its UObject* during GC.
	{
		UUserDefinedStruct* UserStruct = nullptr;
		UCurveFloat* TransientVarCurve = nullptr;
		FString ExportedText;
		if (!MakeTransientUserStructWithCurveRef(UserStruct, TransientVarCurve, ExportedText))
		{
			return false;
		}
		TWeakObjectPtr<UUserDefinedStruct> WeakUserStruct(UserStruct);
		TWeakObjectPtr<UCurveFloat> WeakVarCurve(TransientVarCurve);

		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable Var;
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = TEXT("UserStructVar");
		Var.VariableType = EComposableCameraPinType::Struct;
		Var.StructType = UserStruct;
		Var.InitialValueString = ExportedText;
		Asset->InternalVariables.Add(MoveTemp(Var));

		TSharedPtr<IPropertyRowGenerator> VarGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		VarGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraInternalVariable::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraInternalVariableCustomization::MakeInstance));
		VarGen->SetObjects({ Asset.Get() });
		ExpandAllTreeNodes(VarGen.ToSharedRef());

		// Remove all strong references on the asset so UserStruct starts GC marked Unreachable
		// and ONLY the customization's FStructOnScope::AddReferencedObjects can root both objects.
		Asset->InternalVariables[0].StructType = nullptr;
		Asset->InternalVariables[0].InitialValueString.Reset();

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_TRUE("InternalVariable customization keeps non-root UUserDefinedStruct alive during GC",
			WeakUserStruct.IsValid());
		UTEST_TRUE("InternalVariable customization keeps transient UObject* inside UUserDefinedStruct alive during GC",
			WeakVarCurve.IsValid());

		VarGen.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Transient UObject* collected once InternalVariable customization is destroyed",
			WeakVarCurve.IsValid());
		UTEST_FALSE("Transient UUserDefinedStruct collected once InternalVariable customization is destroyed",
			WeakUserStruct.IsValid());
	}

	// 2. FComposableCameraParameterTableRowCustomization roots non-root UUserDefinedStruct & its UObject* during GC.
	{
		UUserDefinedStruct* UserStruct = nullptr;
		UCurveFloat* TransientParamCurve = nullptr;
		FString ExportedText;
		if (!MakeTransientUserStructWithCurveRef(UserStruct, TransientParamCurve, ExportedText))
		{
			return false;
		}
		TWeakObjectPtr<UUserDefinedStruct> WeakUserStruct(UserStruct);
		TWeakObjectPtr<UCurveFloat> WeakParamCurve(TransientParamCurve);

		TStrongObjectPtr<UComposableCameraTypeAsset> CamAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable ExposedVar;
		ExposedVar.VariableGuid = FGuid::NewGuid();
		ExposedVar.VariableName = TEXT("ExposedUserStruct");
		ExposedVar.VariableType = EComposableCameraPinType::Struct;
		ExposedVar.StructType = UserStruct;
		CamAsset->ExposedVariables.Add(MoveTemp(ExposedVar));

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transient));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = CamAsset.Get();
		Profile->Camera.Parameters.Values.Add(TEXT("ExposedUserStruct"), ExportedText);

		TSharedPtr<IPropertyRowGenerator> ParamGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		ParamGen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		ParamGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
		ParamGen->SetObjects({ Profile.Get() });
		ExpandAllTreeNodes(ParamGen.ToSharedRef());

		// Remove all strong references on the assets so UserStruct starts GC marked Unreachable
		// and ONLY the customization's FStructOnScope::AddReferencedObjects can root both objects.
		CamAsset->ExposedVariables[0].StructType = nullptr;
		Profile->Camera.Parameters.Values.Reset();

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_TRUE("ParameterTableRow customization keeps non-root UUserDefinedStruct alive during GC",
			WeakUserStruct.IsValid());
		UTEST_TRUE("ParameterTableRow customization keeps transient UObject* inside UUserDefinedStruct alive during GC",
			WeakParamCurve.IsValid());

		ParamGen.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Transient UObject* collected once ParameterTableRow customization is destroyed",
			WeakParamCurve.IsValid());
		UTEST_FALSE("Transient UUserDefinedStruct collected once ParameterTableRow customization is destroyed",
			WeakUserStruct.IsValid());
	}

	return true;
}

// ============================================================================
// [Cycle-5 P0 #1] UUserDefinedStruct in-place recompile detaches owning
// FStructOnScope & IStructureDetailsView cleanly in PreChange before mutation
// so DestroyStruct / GC never read OOB past old SampleStructMemory.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4UserDefinedStructRecompileDetachesTest,
	"ComposableCameraSystem.Batch4.Editor.UserDefinedStructRecompileDetachesStructScopeSafely",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4UserDefinedStructRecompileDetachesTest::RunTest(const FString& /*Parameters*/)
{
	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto ExpandAllTreeNodes = [](const TSharedRef<IPropertyRowGenerator>& Generator)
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
	};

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
	const int32 InitialStructSize = UserStruct->GetStructureSize();

	// 1. Setup InternalVariableCustomization on UserStruct.
	TStrongObjectPtr<UComposableCameraTypeAsset> VarAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	FComposableCameraInternalVariable Var;
	Var.VariableGuid = FGuid::NewGuid();
	Var.VariableName = TEXT("RecompileVar");
	Var.VariableType = EComposableCameraPinType::Struct;
	Var.StructType = UserStruct.Get();
	VarAsset->InternalVariables.Add(MoveTemp(Var));

	TWeakPtr<FComposableCameraInternalVariableCustomization> WeakVarCustom;
	TSharedPtr<IPropertyRowGenerator> VarGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	VarGen->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraInternalVariable::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakVarCustom]() -> TSharedRef<IPropertyTypeCustomization>
		{
			TSharedRef<FComposableCameraInternalVariableCustomization> Instance =
				MakeShared<FComposableCameraInternalVariableCustomization>();
			WeakVarCustom = Instance;
			return Instance;
		}));
	VarGen->SetObjects({ VarAsset.Get() });
	ExpandAllTreeNodes(VarGen.ToSharedRef());
	UTEST_TRUE("InternalVariable customization created active struct scope",
		WeakVarCustom.IsValid() && WeakVarCustom.Pin()->GetStructDefaultValueScopeForTesting().IsValid());

	// 2. Setup ParameterTableRowCustomization on UserStruct.
	TStrongObjectPtr<UComposableCameraTypeAsset> ParamCamAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	FComposableCameraInternalVariable ExposedVar;
	ExposedVar.VariableGuid = FGuid::NewGuid();
	ExposedVar.VariableName = TEXT("RecompileParam");
	ExposedVar.VariableType = EComposableCameraPinType::Struct;
	ExposedVar.StructType = UserStruct.Get();
	ParamCamAsset->ExposedVariables.Add(MoveTemp(ExposedVar));

	TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transient));
	Profile->Type = EComposableCameraMeshProfileType::CameraType;
	Profile->Camera.CameraType = ParamCamAsset.Get();

	TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakParamCustom;
	TSharedPtr<IPropertyRowGenerator> ParamGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	ParamGen->RegisterInstancedCustomPropertyLayout(
		UComposableCameraMeshProfile::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
	ParamGen->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakParamCustom]() -> TSharedRef<IPropertyTypeCustomization>
		{
			TSharedRef<FComposableCameraParameterTableRowCustomization> Instance =
				MakeShared<FComposableCameraParameterTableRowCustomization>();
			WeakParamCustom = Instance;
			return Instance;
		}));
	ParamGen->SetObjects({ Profile.Get() });
	ExpandAllTreeNodes(ParamGen.ToSharedRef());
	UTEST_TRUE("ParameterTableRow customization created active struct scope",
		WeakParamCustom.IsValid() && !WeakParamCustom.Pin()->GetStructScopesForTesting().IsEmpty());

	// 3. Mutate UUserDefinedStruct in-place by adding an FString and a UObject* field (grows struct layout).
	const FEdGraphPinType StringPinType(
		UEdGraphSchema_K2::PC_String, NAME_None, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add FString member variable to UUserDefinedStruct",
		FStructureEditorUtils::AddVariable(UserStruct.Get(), StringPinType));

	const FEdGraphPinType ObjPinType(
		UEdGraphSchema_K2::PC_Object, NAME_None, UCurveFloat::StaticClass(), EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add UCurveFloat* member variable to UUserDefinedStruct",
		FStructureEditorUtils::AddVariable(UserStruct.Get(), ObjPinType));

	UTEST_TRUE("UUserDefinedStruct layout grew in-place", UserStruct->GetStructureSize() > InitialStructSize);

	// PreChange must have detached old scopes before layout growth; GC must not read OOB.
	UTEST_TRUE("InternalVariable detached old struct scope during PreChange",
		!WeakVarCustom.IsValid() || !WeakVarCustom.Pin()->GetStructDefaultValueScopeForTesting().IsValid());
	UTEST_TRUE("ParameterTableRow detached old struct scopes during PreChange",
		!WeakParamCustom.IsValid() || WeakParamCustom.Pin()->GetStructScopesForTesting().IsEmpty());

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	// Tick pending deferred refresh from PostChange so both generators rebuild safely on the grown layout.
	FTickableEditorObject::TickObjects(0.016f);
	ExpandAllTreeNodes(VarGen.ToSharedRef());
	ExpandAllTreeNodes(ParamGen.ToSharedRef());
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	VarGen.Reset();
	ParamGen.Reset();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	return true;
}

// ============================================================================
// [Cycle-5 P0 #2] Enum string value widget uses SComboButton + TWeakObjectPtr<UEnum>
// and remains safe after UUserDefinedEnum deletion + GC.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4EnumWidgetUserDefinedEnumGCTest,
	"ComposableCameraSystem.Batch4.Editor.EnumWidgetSafeAfterUserDefinedEnumGC",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4EnumWidgetUserDefinedEnumGCTest::RunTest(const FString& /*Parameters*/)
{
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	UUserDefinedEnum* UserEnum = Cast<UUserDefinedEnum>(
		FEnumEditorUtils::CreateUserDefinedEnum(GetTransientPackage(), NAME_None, RF_Public | RF_Transient));
	UTEST_NOT_NULL("Transient UUserDefinedEnum created", UserEnum);
	FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum(UserEnum);
	FEnumEditorUtils::AddNewEnumeratorForUserDefinedEnum(UserEnum);

	// Clear transactions so GEditor->Trans does not root UserEnum across GC.
	if (GEditor)
	{
		GEditor->ResetTransaction(FText::GetEmpty());
	}

	TWeakObjectPtr<UUserDefinedEnum> WeakEnum(UserEnum);
	FString CurrentValue = UserEnum->GetNameByIndex(0).ToString();

	TSharedRef<SWidget> EnumWidget = ComposableCameraStringValueWidgets::BuildTypedStringValueWidget(
		EComposableCameraPinType::Enum,
		nullptr,
		UserEnum,
		[&CurrentValue]() { return CurrentValue; },
		[&CurrentValue](const FString& NewValue) { CurrentValue = NewValue; },
		FText::GetEmpty(),
		FText::GetEmpty(),
		FText::FromString(TEXT("Missing Enum")));

	auto FindFirstTextBlock = [](const TSharedRef<SWidget>& Root) -> TSharedPtr<STextBlock>
	{
		TSharedPtr<STextBlock> Found;
		TFunction<void(const TSharedRef<SWidget>&)> Walk = [&](const TSharedRef<SWidget>& Widget)
		{
			if (Found.IsValid())
			{
				return;
			}
			if (Widget->GetType() == FName(TEXT("STextBlock")))
			{
				Found = StaticCastSharedRef<STextBlock>(Widget);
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
		Walk(Root);
		return Found;
	};

	TSharedPtr<STextBlock> ButtonText = FindFirstTextBlock(EnumWidget);
	UTEST_TRUE("Enum SComboButton contains STextBlock button content", ButtonText.IsValid());
	EnumWidget->SlatePrepass(1.0f);
	UTEST_FALSE("Button displays live enumerator text before GC",
		ButtonText->GetText().ToString().Contains(TEXT("Invalid Enum")));

	TSharedRef<SComboButton> ComboButton = StaticCastSharedRef<SComboButton>(EnumWidget);
	if (FSlateApplication::IsInitialized())
	{
		ComboButton->SetIsOpen(true);
		ComboButton->SetIsOpen(false);
	}

	// Destroy and GC the UUserDefinedEnum while widget outlives it.
	UserEnum->ClearFlags(RF_Public | RF_Standalone);
	UserEnum->MarkAsGarbage();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE("Transient UUserDefinedEnum collected by GC", WeakEnum.IsValid());

	// Prepass, tick, button text query, and menu generation must all execute safely with zero UAF.
	EnumWidget->SlatePrepass(1.0f);
	EnumWidget->Tick(FGeometry(), 0.0, 0.016f);
	UTEST_EQUAL("Button text falls back to (Invalid Enum) after GC",
		ButtonText->GetText().ToString(), FString(TEXT("(Invalid Enum)")));
	if (const TSharedPtr<IToolTip> ToolTip = ButtonText->GetToolTip())
	{
		UTEST_TRUE("Button tooltip safely returns empty after GC", ToolTip->IsEmpty());
	}

	if (FSlateApplication::IsInitialized())
	{
		ComboButton->SetIsOpen(true);
		ComboButton->SetIsOpen(false);
	}

	return true;
}

// ============================================================================
// [Cycle-5 P0 #3] FComposableCameraInstanceEditorSession invalidates Signature
// on Commit() early returns and checks backing buffer identity in Refresh() so
// CachedFields never writes into a reallocated Values->Shot.Targets buffer.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4InstanceEditorSessionReallocTest,
	"ComposableCameraSystem.Batch4.Editor.InstanceEditorSessionDetectsReallocatedTargetsAfterCommitEarlyReturn",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4InstanceEditorSessionReallocTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || GEditor->IsTransactionActive() || !FSlateApplication::IsInitialized())
	{
		return false;
	}

	TStrongObjectPtr<ULevelSequence> Sequence(
		NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transactional));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);

	const FGuid Binding = Scene->AddPossessable(TEXT("ReallocShot"), AActor::StaticClass());
	UMovieSceneComposableCameraInstanceTrack* Track =
		Scene->AddTrack<UMovieSceneComposableCameraInstanceTrack>(Binding);
	UTEST_NOT_NULL("CameraInstance track created", Track);

	TStrongObjectPtr<UComposableCameraShotAsset> Preset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	Preset->Shot.Targets.SetNum(2);
	Preset->Shot.Lens.ManualFOV = 50.f;
	Track->Instance->InitializeFromShot(Preset->Shot, Preset.Get());
	Track->OutputBinding = UE::MovieScene::FRelativeObjectBindingID(Binding);

	UMovieSceneComposableCameraInstanceSection* Activation =
		CastChecked<UMovieSceneComposableCameraInstanceSection>(Track->CreateNewSection());
	Activation->SetRange(TRange<FFrameNumber>(0, 100));
	Track->AddSection(*Activation);

	FSequencerInitParams Params;
	Params.RootSequence = Sequence.Get();
	Params.SpawnRegister = MakeComposableCameraTestSpawnRegister();
	Params.ViewParams.UniqueName = TEXT("Batch4InstanceSessionReallocRegression");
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
	UComposableCameraInstanceData* Values = Session.GetValues();
	UTEST_NOT_NULL("Session Values allocated", Values);
	UTEST_EQUAL("Initial Shot.Targets count", Values->Shot.Targets.Num(), 2);

	const FString Target0Prefix =
		TEXT("Shot.Targets.") + Track->Instance->Shot.Targets[0].SubjectId.ToString(EGuidFormats::Digits) + TEXT(".");
	const FName TargetFieldPath(*(Target0Prefix + TEXT("ManualBoundsExtent.X")));

	UMovieSceneComposableCameraInstanceParameterTrack* ParamTrack =
		ComposableCameraSystem::CameraInstanceAuthoring::AddParameterTrack(*Track, TargetFieldPath, FFrameTime(0));
	UTEST_NOT_NULL("Parameter track created for Shot.Targets[0].ManualBoundsExtent.X", ParamTrack);
	UMovieSceneComposableCameraInstanceSection* ParamSection =
		CastChecked<UMovieSceneComposableCameraInstanceSection>(ParamTrack->GetAllSections()[0]);

	TStrongObjectPtr<UComposableCameraInstanceData> Sample(NewObject<UComposableCameraInstanceData>());
	Sample->CopyConfiguration(*Track->Instance);
	TArray<FComposableCameraInstanceField> SampleFields;
	Sample->GatherFields(SampleFields);
	const FComposableCameraInstanceField* TargetField = SampleFields.FindByPredicate(
		[&](const FComposableCameraInstanceField& Item) { return Item.Path == TargetFieldPath; });
	UTEST_NOT_NULL("Found Shot.Targets[0].ManualBoundsExtent.X field", TargetField);
	TargetField->WriteNumber(123.5);
	ParamSection->AddKey(*TargetField, FFrameNumber(10));

	// Sync session to include the new parameter track before testing reallocation.
	Session.Refresh();

	auto VerifyAllTargetCachedFieldsInLiveBuffer = [&](const TCHAR* ContextLabel) -> bool
	{
		const uint8* BeginPtr = reinterpret_cast<const uint8*>(Values->Shot.Targets.GetData());
		const uint8* EndPtr = reinterpret_cast<const uint8*>(Values->Shot.Targets.GetData() + Values->Shot.Targets.Num());
		int32 TargetFieldCount = 0;
		for (const FComposableCameraInstanceField& Field : Session.GetCachedFieldsForTesting())
		{
			if (Field.Path.ToString().StartsWith(TEXT("Shot.Targets.")))
			{
				++TargetFieldCount;
				const uint8* FieldPtr = static_cast<const uint8*>(Field.Value);
				if (!TestTrue(*FString::Printf(TEXT("%s: CachedField %s points inside live Shot.Targets buffer"),
						ContextLabel, *Field.Path.ToString()),
					FieldPtr >= BeginPtr && FieldPtr < EndPtr))
				{
					return false;
				}
			}
		}
		return TestTrue(*FString::Printf(TEXT("%s: CachedFields includes Shot.Targets entries"), ContextLabel),
			TargetFieldCount > 0);
	};

	// 1. Reallocate Values->Shot.Targets and trigger Commit() early return (!CanEdit() via locked activation).
	const void* OldTargetsPtr = Values->Shot.Targets.GetData();
	Values->Shot.Targets.SetNum(32);
	UTEST_TRUE("Shot.Targets reallocated to a new buffer", Values->Shot.Targets.GetData() != OldTargetsPtr);

	Activation->SetIsLocked(true);
	Session.Commit(/*bStructural=*/true);
	Activation->SetIsLocked(false);

	// Seeking + Refresh() must detect invalidated Signature / changed backing and rebuild CachedFields cleanly.
	Sequencer->SetLocalTimeDirectly(FFrameTime(10));
	const FComposableCameraInstanceEditorSession::ERefreshResult AfterCommitResult = Session.Refresh();
	UTEST_EQUAL("Refresh returns Source after Commit early-return reallocation",
		AfterCommitResult, FComposableCameraInstanceEditorSession::ERefreshResult::Source);
	UTEST_EQUAL("Shot.Targets restored from authoritative Track->Instance", Values->Shot.Targets.Num(), 2);
	if (!VerifyAllTargetCachedFieldsInLiveBuffer(TEXT("AfterCommitEarlyReturn")))
	{
		return false;
	}
	UTEST_EQUAL("Refresh evaluated frame 10 key into new live Shot.Targets buffer",
		Values->Shot.Targets[0].ManualBoundsExtent.X, 123.5);

	// 2. Reallocate Values->Shot.Targets WITHOUT Commit() (Signature still matches Scene) -> bBackingChanged catches it.
	Values->Shot.Targets.SetNum(64);
	const FComposableCameraInstanceEditorSession::ERefreshResult DirectBackingResult = Session.Refresh();
	UTEST_EQUAL("Refresh detects direct backing buffer change even when Scene signature is unchanged",
		DirectBackingResult, FComposableCameraInstanceEditorSession::ERefreshResult::Source);
	UTEST_EQUAL("Shot.Targets restored after direct reallocation", Values->Shot.Targets.Num(), 2);
	if (!VerifyAllTargetCachedFieldsInLiveBuffer(TEXT("DirectBackingChange")))
	{
		return false;
	}

	return true;
}

// ============================================================================
// [Cycle-5 P1 #4 & #5] Toolkit MatchesContext filters unrelated undo transactions,
// SyncAndNotifyGraphChanged still reconciles CurrentDetailsObject when nodes
// are removed, and PostUndo on a hydrated graph does not double-sync.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ToolkitMatchesContextAndSyncNotifyTest,
	"ComposableCameraSystem.Batch4.Editor.ToolkitMatchesContextIgnoresUnrelatedUndoAndSyncNotifyReconcilesSelection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ToolkitMatchesContextAndSyncNotifyTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	Asset->NodeTemplates = { FovTemplate };
	Asset->NodeTemplateGuids = { FGuid::NewGuid() };
	Asset->NodePinOverrides.SetNum(1);
	Asset->ExecutionOrder = { 0 };

	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor ? GEditor->GetEditorSubsystem<UAssetEditorSubsystem>() : nullptr;
	UTEST_NOT_NULL("AssetEditorSubsystem available", AssetEditorSubsystem);

	UTEST_TRUE("OpenEditorForAsset opens TypeAsset toolkit", AssetEditorSubsystem->OpenEditorForAsset(Asset.Get()));
	ON_SCOPE_EXIT
	{
		AssetEditorSubsystem->CloseAllEditorsForAsset(Asset.Get());
	};

	IAssetEditorInstance* EditorInst = AssetEditorSubsystem->FindEditorForAsset(Asset.Get(), /*bFocusIfOpen=*/false);
	UTEST_NOT_NULL("Editor instance registered", EditorInst);
	FComposableCameraTypeAssetEditorToolkit* Toolkit =
		static_cast<FComposableCameraTypeAssetEditorToolkit*>(EditorInst);
	const FEditorUndoClient* UndoClient = Toolkit;

	UComposableCameraNodeGraph* Graph = Cast<UComposableCameraNodeGraph>(Asset->EditorGraph);
	UTEST_NOT_NULL("EditorGraph initialized by toolkit", Graph);

	UComposableCameraNodeGraphNode* FovGraphNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* CameraNode = Cast<UComposableCameraNodeGraphNode>(Node))
		{
			FovGraphNode = CameraNode;
			break;
		}
	}
	UTEST_NOT_NULL("FovGraphNode exists in EditorGraph", FovGraphNode);

	// 1. MatchesContext rejects unrelated UObjects and accepts TypeAsset / NodeGraph / subobjects.
	TStrongObjectPtr<UCurveFloat> UnrelatedObj(
		NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transactional));
	const FTransactionContext UnrelatedCtx(
		FGuid::NewGuid(), FGuid::NewGuid(), FText::GetEmpty(), TEXT(""), UnrelatedObj.Get());
	TArray<TPair<UObject*, FTransactionObjectEvent>> UnrelatedObjs;
	UnrelatedObjs.Emplace(UnrelatedObj.Get(), FTransactionObjectEvent());
	UTEST_FALSE("MatchesContext returns false for unrelated UObject transaction",
		UndoClient->MatchesContext(UnrelatedCtx, UnrelatedObjs));

	const FTransactionContext AssetCtx(
		FGuid::NewGuid(), FGuid::NewGuid(), FText::GetEmpty(), TEXT(""), Asset.Get());
	const TArray<TPair<UObject*, FTransactionObjectEvent>> EmptyObjs;
	UTEST_TRUE("MatchesContext returns true when PrimaryObject is TypeAsset",
		UndoClient->MatchesContext(AssetCtx, EmptyObjs));

	const FTransactionContext EmptyCtx;
	TArray<TPair<UObject*, FTransactionObjectEvent>> GraphObjs;
	GraphObjs.Emplace(Graph, FTransactionObjectEvent());
	UTEST_TRUE("MatchesContext returns true when TransactionObjectContexts contains NodeGraph",
		UndoClient->MatchesContext(EmptyCtx, GraphObjs));

	TArray<TPair<UObject*, FTransactionObjectEvent>> NodeSubObj;
	NodeSubObj.Emplace(FovGraphNode, FTransactionObjectEvent());
	UTEST_TRUE("MatchesContext returns true for graph node subobject",
		UndoClient->MatchesContext(EmptyCtx, NodeSubObj));

	TArray<TPair<UObject*, FTransactionObjectEvent>> TemplateSubObj;
	TemplateSubObj.Emplace(FovTemplate, FTransactionObjectEvent());
	UTEST_TRUE("MatchesContext returns true for node template subobject",
		UndoClient->MatchesContext(EmptyCtx, TemplateSubObj));

	// 2. PostUndo on a hydrated graph runs HydrateFromTypeAsset (+1) + SyncAndNotifyGraphChanged (+1) = 2 (no 3rd OnGraphChanged double-sync).
	const uint64 RevBeforePostUndo = Asset->GetEvaluationRevision();
	Toolkit->TriggerPostUndoForTesting(/*bSuccess=*/true);
	UTEST_EQUAL("Hydrated PostUndo avoids redundant OnGraphChanged double-sync (Hydrate + Sync = 2)",
		Asset->GetEvaluationRevision() - RevBeforePostUndo, static_cast<uint64>(2));

	// 3. Removing a selected node and calling SyncAndNotifyGraphChanged reconciles CurrentDetailsObject back to TypeAsset.
	Toolkit->SetDetailsObjectForTesting(FovGraphNode);
	UTEST_EQUAL("Precondition: CurrentDetailsObject points to FovGraphNode",
		Toolkit->GetCurrentDetailsObjectForTesting(), static_cast<UObject*>(FovGraphNode));

	Graph->Nodes.Remove(FovGraphNode);
	const uint64 RevBeforeSyncNotify = Asset->GetEvaluationRevision();
	Graph->SyncAndNotifyGraphChanged(/*bLogBuildResult=*/false);

	UTEST_EQUAL("SyncAndNotifyGraphChanged reconciles CurrentDetailsObject back to TypeAsset",
		Toolkit->GetCurrentDetailsObjectForTesting(), static_cast<UObject*>(Asset.Get()));
	UTEST_EQUAL("SyncAndNotifyGraphChanged runs SyncToTypeAsset exactly once",
		Asset->GetEvaluationRevision() - RevBeforeSyncNotify, static_cast<uint64>(1));

	return true;
}

// ============================================================================
// [Cycle-5 P1 #6] PostUndoRedo refreshes detached FStructOnScope customizations
// so subsequent field edits never resurrect an undone struct field value.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4StructScopeResyncsAfterPostUndoRedoTest,
	"ComposableCameraSystem.Batch4.Editor.StructScopeResyncsAfterPostUndoRedo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4StructScopeResyncsAfterPostUndoRedoTest::RunTest(const FString& /*Parameters*/)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto ExpandAllTreeNodes = [](const TSharedRef<IPropertyRowGenerator>& Generator)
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
	};

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	UScriptStruct* ColorStruct = TBaseStructure<FLinearColor>::Get();
	const FLinearColor InitialColor(1.f, 2.f, 3.f, 4.f);

	// 1. FComposableCameraInternalVariableCustomization Undo resync.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		FComposableCameraInternalVariable Var;
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = TEXT("UndoColorVar");
		Var.VariableType = EComposableCameraPinType::Struct;
		Var.StructType = ColorStruct;
		Var.InitialValueBag.AddProperty(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EPropertyBagPropertyType::Struct,
			ColorStruct);
		Var.InitialValueBag.SetValueStruct(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			FConstStructView::Make(InitialColor));
		Asset->InternalVariables.Add(MoveTemp(Var));

		TWeakPtr<FComposableCameraInternalVariableCustomization> WeakCustom;
		TSharedPtr<IPropertyRowGenerator> VarGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		VarGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraInternalVariable::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<FComposableCameraInternalVariableCustomization> Instance =
					MakeShared<FComposableCameraInternalVariableCustomization>();
				WeakCustom = Instance;
				return Instance;
			}));
		VarGen->SetObjects({ Asset.Get() });
		ExpandAllTreeNodes(VarGen.ToSharedRef());

		TSharedPtr<FComposableCameraInternalVariableCustomization> Custom = WeakCustom.Pin();
		UTEST_TRUE("InternalVariable customization instantiated", Custom.IsValid());
		TSharedPtr<FStructOnScope> Scope = Custom->GetStructDefaultValueScopeForTesting();
		TSharedPtr<IStructureDetailsView> View = Custom->GetStructDefaultValueViewForTesting();
		UTEST_TRUE("InternalVariable struct scope & view created", Scope.IsValid() && View.IsValid());

		// Edit R = 99.f and commit via IStructureDetailsView delegate (records FScopedTransaction).
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->R = 99.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		auto ReadBagColor = [ColorStruct](const FInstancedPropertyBag& Bag, FName Name) -> FLinearColor
		{
			auto R = Bag.GetValueStruct(Name, ColorStruct);
			return (R.HasValue() && R.GetValue().IsValid())
				? *reinterpret_cast<const FLinearColor*>(R.GetValue().GetMemory())
				: FLinearColor::Black;
		};

		UTEST_EQUAL("Bag recorded edited R = 99.f",
			ReadBagColor(Asset->InternalVariables[0].InitialValueBag, FComposableCameraInternalVariable::InitialValuePropertyName).R, 99.f);

		// Undo transaction -> PostUndoRedo must detach stale scope & request refresh.
		UTEST_TRUE("Undo reverts InternalVariable struct edit", GEditor->UndoTransaction());
		UTEST_EQUAL("Bag restored R = 1.f after Undo",
			ReadBagColor(Asset->InternalVariables[0].InitialValueBag, FComposableCameraInternalVariable::InitialValuePropertyName).R, 1.f);
		UTEST_FALSE("Old InternalVariable struct scope detached synchronously on PostUndoRedo",
			Custom->GetStructDefaultValueScopeForTesting().IsValid());

		// Tick deferred refresh and edit sibling field G = 55.f -> R must stay 1.f (not resurrect 99.f).
		FTickableEditorObject::TickObjects(0.016f);
		ExpandAllTreeNodes(VarGen.ToSharedRef());

		TSharedPtr<FComposableCameraInternalVariableCustomization> RefreshedCustom = WeakCustom.Pin();
		UTEST_TRUE("Refreshed InternalVariable customization available", RefreshedCustom.IsValid());
		TSharedPtr<FStructOnScope> RefreshedScope = RefreshedCustom->GetStructDefaultValueScopeForTesting();
		TSharedPtr<IStructureDetailsView> RefreshedView = RefreshedCustom->GetStructDefaultValueViewForTesting();
		UTEST_TRUE("Refreshed InternalVariable struct scope & view created", RefreshedScope.IsValid() && RefreshedView.IsValid());
		UTEST_EQUAL("Refreshed scope resynced R = 1.f from transacted bag",
			reinterpret_cast<const FLinearColor*>(RefreshedScope->GetStructMemory())->R, 1.f);

		reinterpret_cast<FLinearColor*>(RefreshedScope->GetStructMemory())->G = 55.f;
		RefreshedView->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		const FLinearColor FinalColor = ReadBagColor(
			Asset->InternalVariables[0].InitialValueBag, FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_EQUAL("Subsequent edit preserved undone R = 1.f without resurrecting 99.f", FinalColor.R, 1.f);
		UTEST_EQUAL("Subsequent edit applied G = 55.f", FinalColor.G, 55.f);

		VarGen.Reset();
	}

	// 2. FComposableCameraParameterTableRowCustomization Undo resync.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraInternalVariable ExposedVar;
		ExposedVar.VariableGuid = FGuid::NewGuid();
		ExposedVar.VariableName = TEXT("UndoExposedColor");
		ExposedVar.VariableType = EComposableCameraPinType::Struct;
		ExposedVar.StructType = ColorStruct;
		CamAsset->ExposedVariables.Add(MoveTemp(ExposedVar));

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = CamAsset.Get();
		Profile->Camera.Parameters.PropertyBag.AddProperty(
			TEXT("UndoExposedColor"),
			EPropertyBagPropertyType::Struct,
			ColorStruct);
		Profile->Camera.Parameters.PropertyBag.SetValueStruct(
			TEXT("UndoExposedColor"),
			FConstStructView::Make(InitialColor));

		TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakCustom;
		TSharedPtr<IPropertyRowGenerator> ParamGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		ParamGen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		ParamGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<FComposableCameraParameterTableRowCustomization> Instance =
					MakeShared<FComposableCameraParameterTableRowCustomization>();
				WeakCustom = Instance;
				return Instance;
			}));
		ParamGen->SetObjects({ Profile.Get() });
		ExpandAllTreeNodes(ParamGen.ToSharedRef());

		TSharedPtr<FComposableCameraParameterTableRowCustomization> Custom = WeakCustom.Pin();
		UTEST_TRUE("ParameterTableRow customization instantiated", Custom.IsValid());
		UTEST_EQUAL("ParameterTableRow has 1 struct scope", Custom->GetStructScopesForTesting().Num(), 1);
		TSharedPtr<FStructOnScope> Scope = Custom->GetStructScopesForTesting()[0];
		TSharedPtr<IStructureDetailsView> View = Custom->GetStructDetailViewsForTesting()[0];
		UTEST_TRUE("ParameterTableRow struct scope & view created", Scope.IsValid() && View.IsValid());

		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->R = 88.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		auto ReadBagColor = [ColorStruct](const FInstancedPropertyBag& Bag, FName Name) -> FLinearColor
		{
			auto R = Bag.GetValueStruct(Name, ColorStruct);
			return (R.HasValue() && R.GetValue().IsValid())
				? *reinterpret_cast<const FLinearColor*>(R.GetValue().GetMemory())
				: FLinearColor::Black;
		};

		UTEST_EQUAL("ParameterTableRow bag recorded edited R = 88.f",
			ReadBagColor(Profile->Camera.Parameters.PropertyBag, TEXT("UndoExposedColor")).R, 88.f);

		UTEST_TRUE("Undo reverts ParameterTableRow struct edit", GEditor->UndoTransaction());
		UTEST_EQUAL("ParameterTableRow bag restored R = 1.f after Undo",
			ReadBagColor(Profile->Camera.Parameters.PropertyBag, TEXT("UndoExposedColor")).R, 1.f);
		UTEST_TRUE("Old ParameterTableRow struct scopes detached synchronously on PostUndoRedo",
			Custom->GetStructScopesForTesting().IsEmpty());

		FTickableEditorObject::TickObjects(0.016f);
		ExpandAllTreeNodes(ParamGen.ToSharedRef());

		TSharedPtr<FComposableCameraParameterTableRowCustomization> RefreshedCustom = WeakCustom.Pin();
		UTEST_TRUE("Refreshed ParameterTableRow customization available", RefreshedCustom.IsValid());
		UTEST_EQUAL("Refreshed ParameterTableRow rebuilt 1 struct scope", RefreshedCustom->GetStructScopesForTesting().Num(), 1);
		TSharedPtr<FStructOnScope> RefreshedScope = RefreshedCustom->GetStructScopesForTesting()[0];
		TSharedPtr<IStructureDetailsView> RefreshedView = RefreshedCustom->GetStructDetailViewsForTesting()[0];
		UTEST_EQUAL("Refreshed ParameterTableRow scope resynced R = 1.f",
			reinterpret_cast<const FLinearColor*>(RefreshedScope->GetStructMemory())->R, 1.f);

		reinterpret_cast<FLinearColor*>(RefreshedScope->GetStructMemory())->G = 44.f;
		RefreshedView->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		const FLinearColor FinalColor = ReadBagColor(Profile->Camera.Parameters.PropertyBag, TEXT("UndoExposedColor"));
		UTEST_EQUAL("Subsequent ParameterTableRow edit preserved undone R = 1.f without resurrecting 88.f", FinalColor.R, 1.f);
		UTEST_EQUAL("Subsequent ParameterTableRow edit applied G = 44.f", FinalColor.G, 44.f);

		ParamGen.Reset();
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
