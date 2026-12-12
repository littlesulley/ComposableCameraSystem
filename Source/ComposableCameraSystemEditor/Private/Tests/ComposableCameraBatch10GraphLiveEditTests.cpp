// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editors/ComposableCameraBeginPlayStartGraphNode.h"
#include "Editors/ComposableCameraGraphNodeBase.h"
#include "Editors/ComposableCameraLiveEditSession.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraBlueprintCameraNode.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraComputePositionBetweenActorsNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace
{
	UComposableCameraRerouteGraphNode* SpawnBatch10Reroute(UComposableCameraNodeGraph* Graph)
	{
		UComposableCameraRerouteGraphNode* Knot =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		Knot->CreateNewGuid();
		Graph->AddNode(Knot, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		Knot->AllocateDefaultPins();
		return Knot;
	}

	UComposableCameraVariableGraphNode* SpawnBatch10VarNode(
		UComposableCameraNodeGraph* Graph,
		const FGuid& VarGuid,
		FName VarName,
		bool bIsSetter)
	{
		UComposableCameraVariableGraphNode* VarNode =
			NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
		VarNode->CreateNewGuid();
		VarNode->VariableGuid = VarGuid;
		VarNode->VariableName = VarName;
		VarNode->bIsSetter = bIsSetter;
		Graph->AddNode(VarNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		VarNode->AllocateDefaultPins();
		return VarNode;
	}

	UEdGraphNode* SpawnBatch10TempPinNode(
		UComposableCameraNodeGraph* Graph,
		const FEdGraphPinType& OutType,
		const FEdGraphPinType& InType)
	{
		UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, NAME_None, RF_Transient);
		Graph->AddNode(Node, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		Node->CreateNewGuid();
		Node->CreatePin(EGPD_Output, OutType, TEXT("Out"));
		Node->CreatePin(EGPD_Input, InType, TEXT("In"));
		return Node;
	}
}

// ============================================================================
// [Cycle-10 P1 #1 & #2]
//  1) SetVariable cross-chain wiring is rejected across ExecIn, ExecOut, Value,
//     chained SetVariables, and reroutes (while legal single-chain SetVariable
//     and cross-chain GetVariable wiring remain allowed).
//  2) Missing variable PC_Wildcard Value data pin is rejected from connecting
//     to PC_Exec pins (direct or via wildcard reroute) AND ResolveNextExecNodeThroughReroutes
//     ignores corrupted non-exec target pins during SyncToTypeAsset.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10SetVariableCrossChainAndMissingWildcardExecTest,
	"ComposableCameraSystem.Batch10.Editor.SetVariableCrossChainAndMissingWildcardExecRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10SetVariableCrossChainAndMissingWildcardExecTest::RunTest(const FString& /*Parameters*/)
{
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
	UTEST_NOT_NULL("Node graph schema CDO available", Schema);

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph =
		NewObject<UComposableCameraNodeGraph>(TypeAsset.Get(), NAME_None, RF_Transactional);
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = TypeAsset.Get();
	TypeAsset->EditorGraph = Graph;
	Schema->CreateDefaultNodesForGraph(*Graph);

	UComposableCameraStartGraphNode* StartNode = nullptr;
	UComposableCameraBeginPlayStartGraphNode* BeginPlayStart = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* Start = Cast<UComposableCameraStartGraphNode>(Node)) { StartNode = Start; }
		if (auto* Begin = Cast<UComposableCameraBeginPlayStartGraphNode>(Node)) { BeginPlayStart = Begin; }
	}
	UTEST_NOT_NULL("Start sentinel created", StartNode);
	UTEST_NOT_NULL("BeginPlayStart sentinel created", BeginPlayStart);

	UEdGraphPin* StartExecOut = StartNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UEdGraphPin* BeginExecOut = BeginPlayStart->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UTEST_NOT_NULL("Start ExecOut pin valid", StartExecOut);
	UTEST_NOT_NULL("BeginPlayStart ExecOut pin valid", BeginExecOut);

	FComposableCameraInternalVariable SharedVar;
	SharedVar.VariableGuid = FGuid::NewGuid();
	SharedVar.VariableName = TEXT("SharedFloat");
	SharedVar.VariableType = EComposableCameraPinType::Float;
	TypeAsset->InternalVariables.Add(SharedVar);

	UComposableCameraNodeGraphNode* CameraNodeA = Cast<UComposableCameraNodeGraphNode>(
		UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraScalarMathNode::StaticClass(), FVector2D(0.0, 0.0)));
	UComposableCameraNodeGraphNode* CameraNodeB = Cast<UComposableCameraNodeGraphNode>(
		UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(300.0, 0.0)));
	UComposableCameraNodeGraphNode* CameraNodeC = Cast<UComposableCameraNodeGraphNode>(
		UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(600.0, 0.0)));
	UComposableCameraNodeGraphNode* ComputeNodeA = Cast<UComposableCameraNodeGraphNode>(
		UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraComputeDistanceToActorNode::StaticClass(), FVector2D(0.0, 400.0)));
	UComposableCameraNodeGraphNode* ComputeNodeB = Cast<UComposableCameraNodeGraphNode>(
		UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraComputePositionBetweenActorsNode::StaticClass(), FVector2D(300.0, 400.0)));
	UTEST_NOT_NULL("CameraNodeA created", CameraNodeA);
	UTEST_NOT_NULL("CameraNodeB created", CameraNodeB);
	UTEST_NOT_NULL("CameraNodeC created", CameraNodeC);
	UTEST_NOT_NULL("ComputeNodeA created", ComputeNodeA);
	UTEST_NOT_NULL("ComputeNodeB created", ComputeNodeB);

	ComputeNodeB->SetPinAsPin(TEXT("Alpha"), true);
	ComputeNodeB->ReconstructPins(/*bPreservePinDefaults=*/true);

	UEdGraphPin* CameraAOut = CameraNodeA->FindPin(TEXT("Result"), EGPD_Output);
	UEdGraphPin* CameraBExecIn = CameraNodeB->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* CameraBFovIn = CameraNodeB->FindPin(TEXT("FieldOfView"), EGPD_Input);
	UEdGraphPin* CameraCExecIn = CameraNodeC->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* ComputeAExecOut = ComputeNodeA->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* ComputeADistOut = ComputeNodeA->FindPin(TEXT("Distance"), EGPD_Output);
	UEdGraphPin* ComputeBExecIn = ComputeNodeB->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* ComputeBAlphaIn = ComputeNodeB->FindPin(TEXT("Alpha"), EGPD_Input);
	UTEST_NOT_NULL("CameraNodeA Result pin valid", CameraAOut);
	UTEST_NOT_NULL("CameraNodeB ExecIn pin valid", CameraBExecIn);
	UTEST_NOT_NULL("CameraNodeB FieldOfView pin valid", CameraBFovIn);
	UTEST_NOT_NULL("CameraNodeC ExecIn pin valid", CameraCExecIn);
	UTEST_NOT_NULL("ComputeNodeA ExecOut pin valid", ComputeAExecOut);
	UTEST_NOT_NULL("ComputeNodeA Distance pin valid", ComputeADistOut);
	UTEST_NOT_NULL("ComputeNodeB ExecIn pin valid", ComputeBExecIn);
	UTEST_NOT_NULL("ComputeNodeB Alpha pin valid", ComputeBAlphaIn);

	// 1a. VarSet wired to CameraNodeB.ExecIn AND CameraNodeA.Out -> VarSet.Value (ExecIn unwired):
	//     BeginPlayStart.ExecOut -> VarSet.ExecIn and ComputeNodeA.ExecOut -> VarSet.ExecIn MUST be rejected.
	{
		UComposableCameraVariableGraphNode* VarSetCam =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/true);
		UEdGraphPin* SetExecIn = VarSetCam->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);
		UEdGraphPin* SetExecOut = VarSetCam->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
		UEdGraphPin* SetValueIn = VarSetCam->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);
		UTEST_NOT_NULL("VarSetCam pins valid", SetExecIn);
		UTEST_NOT_NULL("VarSetCam ExecOut valid", SetExecOut);
		UTEST_NOT_NULL("VarSetCam Value valid", SetValueIn);

		UTEST_TRUE("VarSetCam.ExecOut -> CameraNodeB.ExecIn allowed", Schema->TryCreateConnection(SetExecOut, CameraBExecIn));
		UTEST_TRUE("CameraNodeA.Result -> VarSetCam.Value allowed", Schema->TryCreateConnection(CameraAOut, SetValueIn));

		UTEST_EQUAL("BeginPlayStart.ExecOut -> VarSetCam.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(BeginExecOut, SetExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("ComputeNodeA.ExecOut -> VarSetCam.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ComputeAExecOut, SetExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("Start.ExecOut -> VarSetCam.ExecIn ALLOWED (same Camera chain)",
			Schema->CanCreateConnection(StartExecOut, SetExecIn).Response != CONNECT_RESPONSE_DISALLOW);
	}

	// 1b. VarSet wired ONLY on Value <- CameraNodeA.Result (ExecIn & ExecOut unwired):
	//     Must reject BeginPlayStart -> ExecIn and ExecOut -> ComputeNodeB.
	{
		UComposableCameraVariableGraphNode* VarSetValOnly =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/true);
		UEdGraphPin* SetExecIn = VarSetValOnly->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);
		UEdGraphPin* SetExecOut = VarSetValOnly->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
		UEdGraphPin* SetValueIn = VarSetValOnly->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);

		UTEST_TRUE("CameraNodeA.Result -> VarSetValOnly.Value allowed", Schema->TryCreateConnection(CameraAOut, SetValueIn));
		UTEST_EQUAL("BeginPlayStart.ExecOut -> VarSetValOnly.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(BeginExecOut, SetExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("VarSetValOnly.ExecOut -> ComputeNodeB.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(SetExecOut, ComputeBExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	// 1c. Reverse: VarSet wired in Compute chain (ExecOut -> ComputeNodeB.ExecIn & ComputeNodeA.Distance -> Value)
	//     rejects Start.ExecOut -> ExecIn, ExecOut -> CameraNodeC.ExecIn, and CameraNodeA.Result -> Value.
	{
		UComposableCameraVariableGraphNode* VarSetComp =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/true);
		UEdGraphPin* SetExecIn = VarSetComp->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);
		UEdGraphPin* SetExecOut = VarSetComp->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
		UEdGraphPin* SetValueIn = VarSetComp->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);

		UTEST_TRUE("VarSetComp.ExecOut -> ComputeNodeB.ExecIn allowed", Schema->TryCreateConnection(SetExecOut, ComputeBExecIn));
		UTEST_TRUE("ComputeNodeA.Distance -> VarSetComp.Value allowed", Schema->TryCreateConnection(ComputeADistOut, SetValueIn));

		UTEST_EQUAL("Start.ExecOut -> VarSetComp.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(StartExecOut, SetExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("VarSetComp.ExecOut -> CameraNodeC.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(SetExecOut, CameraCExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("CameraNodeA.Result -> VarSetComp.Value REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(CameraAOut, SetValueIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("BeginPlayStart.ExecOut -> VarSetComp.ExecIn ALLOWED (same Compute chain)",
			Schema->TryCreateConnection(BeginExecOut, SetExecIn));
	}

	// 1d. Chained SetVariables: VarSet1 -> VarSet2 -> CameraNodeC.ExecIn rejects BeginPlayStart -> VarSet1.ExecIn.
	{
		UComposableCameraVariableGraphNode* VarSet1 =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/true);
		UComposableCameraVariableGraphNode* VarSet2 =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/true);

		UTEST_TRUE("VarSet1.ExecOut -> VarSet2.ExecIn allowed",
			Schema->TryCreateConnection(
				VarSet1->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output),
				VarSet2->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input)));
		UTEST_TRUE("VarSet2.ExecOut -> CameraNodeC.ExecIn allowed",
			Schema->TryCreateConnection(
				VarSet2->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output),
				CameraCExecIn));
		UTEST_EQUAL("BeginPlayStart.ExecOut -> VarSet1.ExecIn REJECTED across chained VarSets",
			static_cast<int32>(Schema->CanCreateConnection(
				BeginExecOut,
				VarSet1->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input)).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	// 1e. Legal GetVariable -> Camera AND GetVariable -> Compute remain allowed.
	{
		UComposableCameraVariableGraphNode* GetVar =
			SpawnBatch10VarNode(Graph, SharedVar.VariableGuid, SharedVar.VariableName, /*bIsSetter=*/false);
		UEdGraphPin* GetValOut = GetVar->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
		UTEST_NOT_NULL("GetVar Value pin valid", GetValOut);
		UTEST_TRUE("GetVar -> CameraNodeB.FieldOfView ALLOWED",
			Schema->CanCreateConnection(GetValOut, CameraBFovIn).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_TRUE("GetVar -> ComputeNodeB.Alpha ALLOWED",
			Schema->CanCreateConnection(GetValOut, ComputeBAlphaIn).Response != CONNECT_RESPONSE_DISALLOW);
	}

	// 2. Missing variable PC_Wildcard data Value pins must NEVER connect to PC_Exec pins
	//    (directly or bridged through a wildcard reroute), and SyncToTypeAsset ignores corrupted exec links.
	{
		const FGuid MissingGuid = FGuid::NewGuid();
		UComposableCameraVariableGraphNode* MissingVarSet =
			SpawnBatch10VarNode(Graph, MissingGuid, TEXT("DeletedVar"), /*bIsSetter=*/true);
		UComposableCameraVariableGraphNode* MissingVarGet =
			SpawnBatch10VarNode(Graph, MissingGuid, TEXT("DeletedVar"), /*bIsSetter=*/false);

		UEdGraphPin* MissingSetValIn = MissingVarSet->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);
		UEdGraphPin* MissingGetValOut = MissingVarGet->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
		UTEST_NOT_NULL("MissingVarSet Value pin exists", MissingSetValIn);
		UTEST_NOT_NULL("MissingVarGet Value pin exists", MissingGetValOut);
		UTEST_EQUAL("MissingVarSet Value pin is PC_Wildcard", MissingSetValIn->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		UTEST_EQUAL("MissingVarGet Value pin is PC_Wildcard", MissingGetValOut->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);

		UTEST_EQUAL("Start.ExecOut -> MissingVarSet.Value REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(StartExecOut, MissingSetValIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("MissingVarGet.Value -> CameraNodeB.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(MissingGetValOut, CameraBExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		// Also reject bridging through a wildcard reroute knot.
		UComposableCameraRerouteGraphNode* BridgeToSet = SpawnBatch10Reroute(Graph);
		UTEST_TRUE("Wildcard Reroute -> MissingVarSet.Value allowed as data",
			Schema->TryCreateConnection(BridgeToSet->GetOutputPin(), MissingSetValIn));
		UTEST_EQUAL("Start.ExecOut -> Reroute(-> MissingVarSet.Value) REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(StartExecOut, BridgeToSet->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		UComposableCameraRerouteGraphNode* BridgeFromGet = SpawnBatch10Reroute(Graph);
		UTEST_TRUE("MissingVarGet.Value -> Wildcard Reroute allowed as data",
			Schema->TryCreateConnection(MissingGetValOut, BridgeFromGet->GetInputPin()));
		UTEST_EQUAL("Reroute(<- MissingVarGet.Value) -> CameraNodeB.ExecIn REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(BridgeFromGet->GetOutputPin(), CameraBExecIn).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		// Defense in depth: ResolveNextExecNodeThroughReroutes rejects a legacy corrupted
		// Start.ExecOut -> MissingVarSet.Value link during SyncToTypeAsset.
		TStrongObjectPtr<UComposableCameraTypeAsset> CorruptAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		UComposableCameraNodeGraph* CorruptGraph =
			NewObject<UComposableCameraNodeGraph>(CorruptAsset.Get(), NAME_None, RF_Transactional);
		CorruptGraph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		CorruptGraph->OwningTypeAsset = CorruptAsset.Get();
		CorruptAsset->EditorGraph = CorruptGraph;
		Schema->CreateDefaultNodesForGraph(*CorruptGraph);

		UComposableCameraStartGraphNode* CorruptStart = nullptr;
		for (UEdGraphNode* Node : CorruptGraph->Nodes)
		{
			if (auto* Start = Cast<UComposableCameraStartGraphNode>(Node)) { CorruptStart = Start; break; }
		}
		UTEST_NOT_NULL("CorruptGraph Start sentinel valid", CorruptStart);
		UComposableCameraVariableGraphNode* CorruptSet =
			SpawnBatch10VarNode(CorruptGraph, FGuid::NewGuid(), TEXT("CorruptMissing"), /*bIsSetter=*/true);
		CorruptStart->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output)
			->MakeLinkTo(CorruptSet->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input));
		CorruptGraph->SyncToTypeAsset(/*bLogBuildResult=*/false);
		UTEST_EQUAL("SyncToTypeAsset ignores non-exec Start.ExecOut -> MissingVarSet.Value link",
			CorruptAsset->FullExecChain.Num(), 0);
	}

	return true;
}

// ============================================================================
// [Cycle-10 P1 #3, #4, #5]
//  3) ArePinTypesCompatible rejects PC_Object/AActor -> PC_Object/nullptr and
//     allows PC_Object/nullptr -> PC_Object/UObject.
//  4) Reroute PropagatePinTypeInternal resolves conflicting consumers
//     ({UObject*, AActor*} or {UStaticMesh*, UTexture2D*}) to PC_Wildcard, and
//     exec fan-out leaves detached knots as PC_Wildcard (NOT PC_Exec).
//  5) ExposePinAsParameter and ReconstructPins call BreakAllPinLinks(true),
//     notifying adjacent Reroute knots so detached 0-link knots reset to PC_Wildcard.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10UntypedObjectRerouteExposePinTest,
	"ComposableCameraSystem.Batch10.Editor.SchemaUntypedObjectDomainAndRerouteConflictsAndExposePinNotify",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10UntypedObjectRerouteExposePinTest::RunTest(const FString& /*Parameters*/)
{
	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
	UTEST_NOT_NULL("Node graph schema CDO available", Schema);

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	UComposableCameraNodeGraph* Graph =
		NewObject<UComposableCameraNodeGraph>(TypeAsset.Get(), NAME_None, RF_Transactional);
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = TypeAsset.Get();
	TypeAsset->EditorGraph = Graph;
	Schema->CreateDefaultNodesForGraph(*Graph);

	UComposableCameraStartGraphNode* StartNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (auto* Start = Cast<UComposableCameraStartGraphNode>(Node)) { StartNode = Start; break; }
	}
	UTEST_NOT_NULL("Start sentinel created", StartNode);

	FEdGraphPinType ActorPinType;
	ActorPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ActorPinType.PinSubCategoryObject = AActor::StaticClass();

	FEdGraphPinType PawnPinType;
	PawnPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	PawnPinType.PinSubCategoryObject = APawn::StaticClass();

	FEdGraphPinType ObjectPinType;
	ObjectPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ObjectPinType.PinSubCategoryObject = UObject::StaticClass();

	FEdGraphPinType UntypedObjectPinType;
	UntypedObjectPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	UntypedObjectPinType.PinSubCategoryObject = nullptr;

	FEdGraphPinType CurvePinType;
	CurvePinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	CurvePinType.PinSubCategoryObject = UCurveFloat::StaticClass();

	FEdGraphPinType MeshPinType;
	MeshPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	MeshPinType.PinSubCategoryObject = UStaticMesh::StaticClass();

	FEdGraphPinType TexturePinType;
	TexturePinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	TexturePinType.PinSubCategoryObject = UTexture2D::StaticClass();

	// 3. Untyped PC_Object (nullptr) domain separation in ArePinTypesCompatible.
	{
		UEdGraphNode* ActorNode = SpawnBatch10TempPinNode(Graph, ActorPinType, ActorPinType);
		UEdGraphNode* PawnNode = SpawnBatch10TempPinNode(Graph, PawnPinType, PawnPinType);
		UEdGraphNode* ObjectNode = SpawnBatch10TempPinNode(Graph, ObjectPinType, ObjectPinType);
		UEdGraphNode* UntypedObjNode = SpawnBatch10TempPinNode(Graph, UntypedObjectPinType, UntypedObjectPinType);
		UEdGraphNode* CurveNode = SpawnBatch10TempPinNode(Graph, CurvePinType, CurvePinType);

		UTEST_EQUAL("PC_Object/AActor -> PC_Object/nullptr REJECTED (cross-domain)",
			static_cast<int32>(Schema->CanCreateConnection(ActorNode->FindPin(TEXT("Out")), UntypedObjNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("PC_Object/APawn -> PC_Object/nullptr REJECTED (cross-domain)",
			static_cast<int32>(Schema->CanCreateConnection(PawnNode->FindPin(TEXT("Out")), UntypedObjNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("PC_Object/nullptr -> PC_Object/AActor REJECTED (cross-domain)",
			static_cast<int32>(Schema->CanCreateConnection(UntypedObjNode->FindPin(TEXT("Out")), ActorNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("PC_Object/nullptr -> PC_Object/UObject ALLOWED",
			Schema->CanCreateConnection(UntypedObjNode->FindPin(TEXT("Out")), ObjectNode->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_TRUE("PC_Object/UObject -> PC_Object/nullptr ALLOWED",
			Schema->CanCreateConnection(ObjectNode->FindPin(TEXT("Out")), UntypedObjNode->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_TRUE("PC_Object/UCurveFloat -> PC_Object/nullptr ALLOWED (covariant non-Actor upcast)",
			Schema->CanCreateConnection(CurveNode->FindPin(TEXT("Out")), UntypedObjNode->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_EQUAL("PC_Object/nullptr -> PC_Object/UCurveFloat REJECTED (unsafe downcast)",
			static_cast<int32>(Schema->CanCreateConnection(UntypedObjNode->FindPin(TEXT("Out")), CurveNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	// 4a. Reroute conflicting consumers resolve to PC_Wildcard regardless of attachment order.
	{
		// Cross-domain: { UObject*, AActor* } and reverse { AActor*, UObject* }
		for (bool bObjectFirst : { true, false })
		{
			UComposableCameraRerouteGraphNode* Knot = SpawnBatch10Reroute(Graph);
			UEdGraphNode* ObjConsumer = SpawnBatch10TempPinNode(Graph, ObjectPinType, ObjectPinType);
			UEdGraphNode* ActConsumer = SpawnBatch10TempPinNode(Graph, ActorPinType, ActorPinType);
			if (bObjectFirst)
			{
				Knot->GetOutputPin()->MakeLinkTo(ObjConsumer->FindPin(TEXT("In")));
				Knot->GetOutputPin()->MakeLinkTo(ActConsumer->FindPin(TEXT("In")));
			}
			else
			{
				Knot->GetOutputPin()->MakeLinkTo(ActConsumer->FindPin(TEXT("In")));
				Knot->GetOutputPin()->MakeLinkTo(ObjConsumer->FindPin(TEXT("In")));
			}
			Knot->PropagatePinType();
			UTEST_EQUAL("Cross-domain {UObject*, AActor*} consumers resolve reroute InputPin to PC_Wildcard",
				Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
			UTEST_EQUAL("Cross-domain {UObject*, AActor*} consumers resolve reroute OutputPin to PC_Wildcard",
				Knot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		}

		// Incompatible sibling classes in same domain: { UStaticMesh*, UTexture2D* } and reverse
		for (bool bMeshFirst : { true, false })
		{
			UComposableCameraRerouteGraphNode* Knot = SpawnBatch10Reroute(Graph);
			UEdGraphNode* MeshConsumer = SpawnBatch10TempPinNode(Graph, MeshPinType, MeshPinType);
			UEdGraphNode* TexConsumer = SpawnBatch10TempPinNode(Graph, TexturePinType, TexturePinType);
			if (bMeshFirst)
			{
				Knot->GetOutputPin()->MakeLinkTo(MeshConsumer->FindPin(TEXT("In")));
				Knot->GetOutputPin()->MakeLinkTo(TexConsumer->FindPin(TEXT("In")));
			}
			else
			{
				Knot->GetOutputPin()->MakeLinkTo(TexConsumer->FindPin(TEXT("In")));
				Knot->GetOutputPin()->MakeLinkTo(MeshConsumer->FindPin(TEXT("In")));
			}
			Knot->PropagatePinType();
			UTEST_EQUAL("Incompatible sibling {UStaticMesh*, UTexture2D*} consumers resolve reroute InputPin to PC_Wildcard",
				Knot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
			UTEST_EQUAL("Incompatible sibling {UStaticMesh*, UTexture2D*} consumers resolve reroute OutputPin to PC_Wildcard",
				Knot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		}
	}

	// 4b. Exec fan-out: K1 -> K2, K1 -> K3, then wire Start.ExecOut -> K1.In.
	//     Detached K3 MUST reset to PC_Wildcard (NOT stale PC_Exec).
	{
		UComposableCameraRerouteGraphNode* K1 = SpawnBatch10Reroute(Graph);
		UComposableCameraRerouteGraphNode* K2 = SpawnBatch10Reroute(Graph);
		UComposableCameraRerouteGraphNode* K3 = SpawnBatch10Reroute(Graph);

		UTEST_TRUE("Wildcard K1 -> K2 allowed", Schema->TryCreateConnection(K1->GetOutputPin(), K2->GetInputPin()));
		UTEST_TRUE("Wildcard K1 -> K3 fan-out allowed", Schema->TryCreateConnection(K1->GetOutputPin(), K3->GetInputPin()));
		UTEST_EQUAL("Precondition: K1 has 2 fanned-out wildcard links", K1->GetOutputPin()->LinkedTo.Num(), 2);

		UEdGraphPin* StartExecOut = StartNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
		UTEST_TRUE("Start.ExecOut -> K1.In connects and trims exec fan-out", Schema->TryCreateConnection(StartExecOut, K1->GetInputPin()));
		UTEST_EQUAL("K1 adopts PC_Exec", K1->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Exec);
		UTEST_EQUAL("K1 trims exec output to 1 link", K1->GetOutputPin()->LinkedTo.Num(), 1);
		UTEST_EQUAL("Surviving K2 adopts PC_Exec", K2->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Exec);
		UTEST_EQUAL("Detached K3 has 0 input links", K3->GetInputPin()->LinkedTo.Num(), 0);
		UTEST_EQUAL("Detached K3 InputPin resets to PC_Wildcard (NOT PC_Exec)",
			K3->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		UTEST_EQUAL("Detached K3 OutputPin resets to PC_Wildcard (NOT PC_Exec)",
			K3->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
	}

	// 5. ExposePinAsParameter & ReconstructPins notify adjacent Reroute so detached 0-link knots reset to PC_Wildcard.
	{
		UComposableCameraNodeGraphNode* FovNode = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(200.0, 0.0)));
		UTEST_NOT_NULL("FovNode created", FovNode);

		UComposableCameraRerouteGraphNode* AdjacentKnot = SpawnBatch10Reroute(Graph);
		UEdGraphPin* FovInPin = FovNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
		UTEST_NOT_NULL("FovNode FieldOfView input pin valid", FovInPin);
		UTEST_TRUE("AdjacentKnot -> FovNode.FieldOfView connects",
			Schema->TryCreateConnection(AdjacentKnot->GetOutputPin(), FovInPin));
		UTEST_EQUAL("Precondition: AdjacentKnot adopted PC_Real",
			AdjacentKnot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Real);

		FovNode->ExposePinAsParameter(TEXT("FieldOfView"));
		UTEST_EQUAL("ExposePinAsParameter broke AdjacentKnot output link", AdjacentKnot->GetOutputPin()->LinkedTo.Num(), 0);
		UTEST_EQUAL("ExposePinAsParameter notified AdjacentKnot InputPin -> PC_Wildcard",
			AdjacentKnot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		UTEST_EQUAL("ExposePinAsParameter notified AdjacentKnot OutputPin -> PC_Wildcard",
			AdjacentKnot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);

		// Also verify ReconstructPins notifies adjacent Reroute when a pin is removed during reconstruction.
		UComposableCameraNodeGraphNode* FovNode2 = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(400.0, 0.0)));
		UTEST_NOT_NULL("FovNode2 created", FovNode2);

		UComposableCameraRerouteGraphNode* ReconstructKnot = SpawnBatch10Reroute(Graph);
		UEdGraphPin* Fov2InPin = FovNode2->FindPin(TEXT("FieldOfView"), EGPD_Input);
		UTEST_TRUE("ReconstructKnot -> FovNode2.FieldOfView connects",
			Schema->TryCreateConnection(ReconstructKnot->GetOutputPin(), Fov2InPin));
		UTEST_EQUAL("Precondition: ReconstructKnot adopted PC_Real",
			ReconstructKnot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Real);

		FComposableCameraPinOverride HideOverride;
		HideOverride.PinName = TEXT("FieldOfView");
		HideOverride.bAsPin = false;
		FovNode2->RuntimePinOverrides.Add(HideOverride);
		FovNode2->ReconstructPins(/*bPreservePinDefaults=*/true);

		UTEST_EQUAL("ReconstructPins broke ReconstructKnot output link", ReconstructKnot->GetOutputPin()->LinkedTo.Num(), 0);
		UTEST_EQUAL("ReconstructPins notified ReconstructKnot InputPin -> PC_Wildcard",
			ReconstructKnot->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
		UTEST_EQUAL("ReconstructPins notified ReconstructKnot OutputPin -> PC_Wildcard",
			ReconstructKnot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Wildcard);
	}

	return true;
}

// ============================================================================
// [Cycle-10 P1 #6]
//  6a) FComposableCameraLiveEditSession::ApplyToAsset rejects unresolved
//      UEDPIE_0_... FSoftObjectPath and TSoftObjectPtr (never committing UEDPIE_
//      into the saved Template), and DetachRuntime scrubs unresolved UEDPIE_
//      soft paths from the editing proxies.
//  6b) ApplyToAsset runs read-only validation before rebuilding EditorGraph, so
//      when an edited template was removed externally (failing validation),
//      existing Comment and Reroute nodes in Asset->EditorGraph are preserved.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10LiveEditPIESoftPathAndAtomicApplyTest,
	"ComposableCameraSystem.Batch10.Editor.LiveEditRejectsUnresolvedPIESoftPathAndKeepsApplyToAssetAtomic",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10LiveEditPIESoftPathAndAtomicApplyTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || GEditor->IsTransactionActive())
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

	// ------------------------------------------------------------------------
	// Part A: Unresolved UEDPIE_0_... FSoftObjectPath & TSoftObjectPtr rejection
	//         in ApplyToAsset and scrubbing in DetachRuntime.
	// ------------------------------------------------------------------------
	{
		const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* BPPkg = CreatePackage(*(TEXT("/Temp/Batch10LiveEditSoftBP_") + Suffix));
		UTEST_NOT_NULL("Dedicated transient BP package created", BPPkg);
		BPPkg->SetFlags(RF_Transient);

		TStrongObjectPtr<UBlueprint> NodeBP(FKismetEditorUtilities::CreateBlueprint(
			UComposableCameraBlueprintCameraNode::StaticClass(),
			BPPkg,
			FName(*(TEXT("BP_Batch10SoftRefNode_") + Suffix)),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()));
		UTEST_NOT_NULL("Blueprint camera node created", NodeBP.Get());

		FEdGraphPinType SoftActorPinType;
		SoftActorPinType.PinCategory = UEdGraphSchema_K2::PC_SoftObject;
		SoftActorPinType.PinSubCategoryObject = AActor::StaticClass();

		FEdGraphPinType SoftPathPinType;
		SoftPathPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		SoftPathPinType.PinSubCategoryObject = TBaseStructure<FSoftObjectPath>::Get();

		UTEST_TRUE("Add SoftActor (TSoftObjectPtr<AActor>) variable",
			FBlueprintEditorUtils::AddMemberVariable(NodeBP.Get(), TEXT("SoftActor"), SoftActorPinType));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP.Get(), TEXT("SoftActor"), /*bNewBlueprintOnly=*/false);

		UTEST_TRUE("Add SoftPath (FSoftObjectPath) variable",
			FBlueprintEditorUtils::AddMemberVariable(NodeBP.Get(), TEXT("SoftPath"), SoftPathPinType));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP.Get(), TEXT("SoftPath"), /*bNewBlueprintOnly=*/false);

		FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
		UTEST_EQUAL("SoftRef NodeBP compiled cleanly", static_cast<int32>(NodeBP->Status), static_cast<int32>(BS_UpToDate));
		UTEST_NOT_NULL("SoftRef GeneratedClass valid", NodeBP->GeneratedClass.Get());

		UWorld* PieWorld = UWorld::CreateWorld(EWorldType::PIE, false);
		UTEST_NOT_NULL("PIE world created", PieWorld);

		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		UComposableCameraCameraNodeBase* Template =
			NewObject<UComposableCameraCameraNodeBase>(Asset.Get(), NodeBP->GeneratedClass, NAME_None, RF_Transactional);
		UTEST_NOT_NULL("SoftRef node template created", Template);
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

		FComposableCameraLiveEditSession Session;
		UTEST_TRUE("LiveEdit binds PIE camera with soft-ref node", Session.BindCamera(Camera.Get()));
		UComposableCameraCameraNodeBase* EditingNode = Session.GetEditingNode(0);
		UTEST_NOT_NULL("EditingNode valid", EditingNode);

		FSoftObjectProperty* SoftActorProp = FindFProperty<FSoftObjectProperty>(EditingNode->GetClass(), TEXT("SoftActor"));
		FStructProperty* SoftPathProp = FindFProperty<FStructProperty>(EditingNode->GetClass(), TEXT("SoftPath"));
		UTEST_NOT_NULL("SoftActor property found", SoftActorProp);
		UTEST_NOT_NULL("SoftPath property found", SoftPathProp);
		UTEST_EQUAL("SoftPath property is FSoftObjectPath", SoftPathProp->Struct.Get(), TBaseStructure<FSoftObjectPath>::Get());

		const FSoftObjectPath UnresolvedPieActorPath(TEXT("/Game/Maps/UEDPIE_0_Batch10Map.Batch10Map:PersistentLevel.GhostSoftActor"));
		const FSoftObjectPath UnresolvedPieRawPath(TEXT("/Game/Maps/UEDPIE_0_Batch10Map.Batch10Map:PersistentLevel.GhostSoftPath"));

		FString Reason;

		// 1) Trial unresolved UEDPIE_0_... FSoftObjectPath alone -> ApplyToAsset MUST reject it.
		*SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(EditingNode) = UnresolvedPieRawPath;
		UTEST_TRUE("ApplyProperty accepts UEDPIE_0_ FSoftObjectPath trial", Session.ApplyProperty(TEXT("SoftPath"), Reason));
		UTEST_FALSE("ApplyToAsset REJECTS unresolved UEDPIE_0_ FSoftObjectPath", Session.ApplyToAsset(Reason));
		UTEST_TRUE("Template SoftPath remains null (no UEDPIE_ leak)",
			SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(Template)->IsNull());

		// Reset so SoftActor is verified independently.
		UTEST_TRUE("Reset clears SoftPath trial", Session.Reset());

		// 2) Trial unresolved UEDPIE_0_... TSoftObjectPtr alone -> ApplyToAsset MUST reject it.
		SoftActorProp->SetPropertyValue_InContainer(EditingNode, FSoftObjectPtr(UnresolvedPieActorPath));
		UTEST_TRUE("ApplyProperty accepts UEDPIE_0_ TSoftObjectPtr trial", Session.ApplyProperty(TEXT("SoftActor"), Reason));
		UTEST_FALSE("ApplyToAsset REJECTS unresolved UEDPIE_0_ TSoftObjectPtr", Session.ApplyToAsset(Reason));
		UTEST_TRUE("Template SoftActor remains null (no UEDPIE_ leak)",
			SoftActorProp->GetPropertyValue_InContainer(Template).IsNull());

		// Re-apply unresolved UEDPIE_0_ FSoftObjectPath too so DetachRuntime scrubs BOTH.
		*SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(EditingNode) = UnresolvedPieRawPath;
		UTEST_TRUE("ApplyProperty re-applies UEDPIE_0_ FSoftObjectPath before DetachRuntime", Session.ApplyProperty(TEXT("SoftPath"), Reason));

		// 3) DetachRuntime MUST scrub unresolved UEDPIE_0_ soft paths from EditingNode!
		Session.DetachRuntime();
		UTEST_TRUE("DetachRuntime scrubs unresolved UEDPIE_0_ FSoftObjectPath",
			SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(EditingNode)->IsNull());
		UTEST_TRUE("DetachRuntime scrubs unresolved UEDPIE_0_ TSoftObjectPtr",
			SoftActorProp->GetPropertyValue_InContainer(EditingNode).IsNull());

		// 4) Sanity check: a normal non-PIE unloaded editor path is NOT falsely rejected.
		const FSoftObjectPath AuthoringPath(TEXT("/Game/Maps/AuthoringMap.AuthoringMap:PersistentLevel.AuthoringActor"));
		*SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(EditingNode) = AuthoringPath;
		SoftActorProp->SetPropertyValue_InContainer(EditingNode, FSoftObjectPtr(AuthoringPath));
		UTEST_TRUE("ApplyToAsset still ALLOWS normal non-PIE unloaded editor soft paths", Session.ApplyToAsset(Reason));
		UTEST_EQUAL("Saved Template SoftPath matches authoring path",
			*SoftPathProp->ContainerPtrToValuePtr<FSoftObjectPath>(Template), AuthoringPath);
		UTEST_EQUAL("Saved Template SoftActor matches authoring path",
			SoftActorProp->GetPropertyValue_InContainer(Template).ToSoftObjectPath(), AuthoringPath);
	}

	// ------------------------------------------------------------------------
	// Part B: ApplyToAsset validation failure when a template was removed
	//         externally MUST NOT rebuild EditorGraph or destroy Comments/Reroutes.
	// ------------------------------------------------------------------------
	{
		UWorld* PieWorld = UWorld::CreateWorld(EWorldType::PIE, false);
		UTEST_NOT_NULL("PIE world created for atomic Apply test", PieWorld);

		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		UComposableCameraFieldOfViewNode* FovTemplate =
			NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
		FovTemplate->FieldOfView = 79.f;
		Asset->NodeTemplates.Add(FovTemplate);
		Asset->ExecutionOrder = { 0 };
		Asset->NodePinOverrides.SetNum(1);

		UComposableCameraNodeGraph* Graph =
			NewObject<UComposableCameraNodeGraph>(Asset.Get(), NAME_None, RF_Transactional);
		Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		Graph->OwningTypeAsset = Asset.Get();
		Asset->EditorGraph = Graph;
		Graph->RebuildFromTypeAsset();

		// Add authoring-only Comment and Reroute nodes that RebuildFromTypeAsset would destroy.
		UEdGraphNode_Comment* CommentNode = NewObject<UEdGraphNode_Comment>(Graph, NAME_None, RF_Transactional);
		CommentNode->CreateNewGuid();
		CommentNode->NodeComment = TEXT("Batch10AtomicComment");
		Graph->AddNode(CommentNode, /*bUserAction=*/false, /*bSelectNewNode=*/false);

		UComposableCameraRerouteGraphNode* RerouteNode = SpawnBatch10Reroute(Graph);
		Graph->SyncToTypeAsset(/*bLogBuildResult=*/false);
		UTEST_TRUE("Precondition: Comment present in EditorGraph", Graph->Nodes.Contains(CommentNode));
		UTEST_TRUE("Precondition: Reroute present in EditorGraph", Graph->Nodes.Contains(RerouteNode));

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

		FComposableCameraLiveEditSession Session;
		UTEST_TRUE("LiveEdit binds PIE camera for atomic Apply test", Session.BindCamera(Camera.Get()));
		CastChecked<UComposableCameraFieldOfViewNode>(Session.GetEditingNode(0))->FieldOfView = 112.f;

		FString Reason;
		UTEST_TRUE("Trial edit applied", Session.ApplyProperty(TEXT("FieldOfView"), Reason));

		// Simulate external removal of the template from Asset->NodeTemplates while EditorGraph still holds Comment/Reroute.
		Asset->NodeTemplates.Empty();

		UTEST_FALSE("ApplyToAsset fails cleanly when edited template was removed externally", Session.ApplyToAsset(Reason));
		UTEST_TRUE("Pending trial changes retained after failed Apply", Session.HasChanges());
		UTEST_EQUAL("Asset->EditorGraph pointer unchanged", Asset->EditorGraph.Get(), static_cast<UEdGraph*>(Graph));
		UTEST_TRUE("Existing Comment node NOT destroyed by failed ApplyToAsset", Graph->Nodes.Contains(CommentNode));
		UTEST_EQUAL("Comment text intact", CommentNode->NodeComment, FString(TEXT("Batch10AtomicComment")));
		UTEST_TRUE("Existing Reroute node NOT destroyed by failed ApplyToAsset", Graph->Nodes.Contains(RerouteNode));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
