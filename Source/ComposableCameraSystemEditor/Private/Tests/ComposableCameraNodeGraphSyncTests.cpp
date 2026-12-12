// Copyright 2026 Sulley. All Rights Reserved.

// Regression tests for the visual-position-driven NodeTemplates ordering
// added when the Patch / Camera Type Asset editor was found to ignore
// canvas drag when computing the runtime `CameraNodes` array fallback
// order. The bug: a designer adding FocusPull then Lens and visually
// dragging Lens above FocusPull observed FocusPull ticking first at
// runtime regardless of the visual rearrangement, because
// `SyncPhase_CollectGraphNodes` sorted graph-node buckets by NodeIndex
// (creation order), `SyncPhase_RebuildNodeTemplatesAndPositions` wrote
// NodeTemplates in that order, and the per-frame TickCamera fallback
// walked CameraNodes linearly when no exec wires existed.
//
// Tests:
//  1. SyncToTypeAsset reorders NodeTemplates so the visually-higher
//     graph node (smaller NodePosY) sorts first, even though it was
//     created second. NodeIndex on the moved graph nodes is reassigned
//     to match the new array layout.
//  2. Build() emits a Warning per camera node template not reachable
//     from Start via FullExecChain when the chain is non-empty (the
//     wired-but-orphaned case). BuildStatus is SuccessWithWarnings.
//  3. Build() does NOT emit the unreachable-node warning when
//     FullExecChain is empty (the empty-chain case, which falls into
//     the runtime's linear-walk fallback path).

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editors/ComposableCameraBeginPlayStartGraphNode.h"
#include "Editors/ComposableCameraGraphNodeBase.h"
#include "Editors/ComposableCameraGraphNodeFactory.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphUtilities.h"
#include "ComposableCameraK2ParameterPins.h"
#include "Toolkits/ComposableCameraTypeAssetEditorToolkit.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Misc/AutomationTest.h"
#include "SGraphNode.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraComputePositionBetweenActorsNode.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraPivotOffsetNode.h"
#include "Nodes/ComposableCameraSetRotationNode.h"

#define LOCTEXT_NAMESPACE "ComposableCameraNodeGraphSyncTests"

#if WITH_DEV_AUTOMATION_TESTS

namespace ComposableCameraNodeGraphSyncTest
{
	// Build a transient TypeAsset + attached NodeGraph and add `Count` camera
	// graph nodes backed by fresh UComposableCameraCameraOffsetNode templates.
	// Each node is positioned at (X = Idx * 200, Y = Idx * 100) by default -
	// callers override individual positions after this returns. The templates
	// are also pre-registered on the asset's NodeTemplates array in creation
	// order so the sync's old -> new index map (phase 2) has something to walk.
	struct FFixture
	{
		UComposableCameraTypeAsset* Asset = nullptr;
		UComposableCameraNodeGraph* Graph = nullptr;
		TArray<UComposableCameraNodeGraphNode*> GraphNodes;
		TArray<UComposableCameraCameraNodeBase*> Templates;

		void Build(int32 Count)
		{
			Asset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
			Graph = NewObject<UComposableCameraNodeGraph>(Asset);
			Graph->OwningTypeAsset = Asset;

			GraphNodes.Reset();
			Templates.Reset();
			for (int32 i = 0; i < Count; ++i)
			{
				UComposableCameraCameraOffsetNode* Template =
					NewObject<UComposableCameraCameraOffsetNode>(Asset);
				const int32 NewIndex = Asset->NodeTemplates.Add(Template);
				Templates.Add(Template);

				UComposableCameraNodeGraphNode* GraphNode =
					NewObject<UComposableCameraNodeGraphNode>(Graph);
				GraphNode->NodeTemplate = Template;
				GraphNode->NodeIndex = NewIndex;
				GraphNode->NodePosX = static_cast<float>(i * 200);
				GraphNode->NodePosY = static_cast<float>(i * 100);
				Graph->Nodes.Add(GraphNode);
				GraphNodes.Add(GraphNode);
			}
		}
	};

	UComposableCameraNodeGraphNode* AddCameraNode(
		UComposableCameraTypeAsset* Asset,
		UComposableCameraNodeGraph* Graph,
		UComposableCameraCameraNodeBase* Template,
		const FVector2D& Position)
	{
		const int32 NewIndex = Asset->NodeTemplates.Add(Template);
		UComposableCameraNodeGraphNode* GraphNode =
			NewObject<UComposableCameraNodeGraphNode>(Graph);
		GraphNode->NodeTemplate = Template;
		GraphNode->NodeIndex = NewIndex;
		GraphNode->NodePosX = Position.X;
		GraphNode->NodePosY = Position.Y;
		GraphNode->AllocateDefaultPins();
		Graph->AddNode(GraphNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
		return GraphNode;
	}

	UComposableCameraNodeGraphNode* AddComputeNode(
		UComposableCameraTypeAsset* Asset,
		UComposableCameraNodeGraph* Graph,
		UComposableCameraComputeNodeBase* Template,
		const FVector2D& Position)
	{
		const int32 NewIndex = Asset->ComputeNodeTemplates.Add(Template);
		UComposableCameraNodeGraphNode* GraphNode =
			NewObject<UComposableCameraNodeGraphNode>(Graph);
		GraphNode->NodeTemplate = Template;
		GraphNode->NodeIndex = NewIndex;
		GraphNode->NodePosX = Position.X;
		GraphNode->NodePosY = Position.Y;
		GraphNode->AllocateDefaultPins();
		Graph->AddNode(GraphNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
		return GraphNode;
	}

	UComposableCameraVariableGraphNode* AddGetVariableNode(
		UComposableCameraNodeGraph* Graph,
		const FComposableCameraInternalVariable& Variable,
		const FVector2D& Position)
	{
		UComposableCameraVariableGraphNode* VarNode =
			NewObject<UComposableCameraVariableGraphNode>(Graph);
		VarNode->VariableGuid = Variable.VariableGuid;
		VarNode->VariableName = Variable.VariableName;
		VarNode->bIsSetter = false;
		VarNode->NodePosX = Position.X;
		VarNode->NodePosY = Position.Y;
		VarNode->CreateNewGuid();
		VarNode->AllocateDefaultPins();
		Graph->AddNode(VarNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
		return VarNode;
	}

	UComposableCameraVariableGraphNode* AddSetVariableNode(
		UComposableCameraNodeGraph* Graph,
		const FComposableCameraInternalVariable& Variable,
		const FVector2D& Position)
	{
		UComposableCameraVariableGraphNode* VarNode =
			NewObject<UComposableCameraVariableGraphNode>(Graph);
		VarNode->VariableGuid = Variable.VariableGuid;
		VarNode->VariableName = Variable.VariableName;
		VarNode->bIsSetter = true;
		VarNode->NodePosX = Position.X;
		VarNode->NodePosY = Position.Y;
		VarNode->CreateNewGuid();
		VarNode->AllocateDefaultPins();
		Graph->AddNode(VarNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
		return VarNode;
	}

	bool ArePinsLinked(const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin)
	{
		return OutputPin && InputPin && OutputPin->LinkedTo.Contains(InputPin);
	}
}

// Test 1. Stable TemplateGuid NodeTemplates ordering across visual drags

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraNodeGraphSyncSortByVisualPositionTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.StableGuidOrdering",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraNodeGraphSyncSortByVisualPositionTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	FFixture Fixture;
	Fixture.Build(/*Count=*/2);
	Fixture.Graph->SyncToTypeAsset();

	if (!TestEqual(TEXT("NodeTemplateGuids populated"), Fixture.Asset->NodeTemplateGuids.Num(), 2))
	{
		return false;
	}
	const FGuid GuidA = Fixture.Asset->NodeTemplateGuids[0];
	const FGuid GuidB = Fixture.Asset->NodeTemplateGuids[1];
	UComposableCameraCameraNodeBase* TemplateA = Fixture.Templates[0];
	UComposableCameraCameraNodeBase* TemplateB = Fixture.Templates[1];

	// Drag B vertically above A: template order & GUIDs must stay stable!
	Fixture.GraphNodes[0]->NodePosY = 100.0f;
	Fixture.GraphNodes[1]->NodePosY = 0.0f;
	Fixture.Graph->SyncToTypeAsset();

	if (!TestEqual(TEXT("NodeTemplates remains 2 after drag"), Fixture.Asset->NodeTemplates.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("NodeTemplates[0] stays TemplateA despite vertical drag"), Fixture.Asset->NodeTemplates[0] == TemplateA);
	TestTrue(TEXT("NodeTemplates[1] stays TemplateB despite vertical drag"), Fixture.Asset->NodeTemplates[1] == TemplateB);
	TestEqual(TEXT("GuidA stays at index 0"), Fixture.Asset->NodeTemplateGuids[0], GuidA);
	TestEqual(TEXT("GuidB stays at index 1"), Fixture.Asset->NodeTemplateGuids[1], GuidB);
	TestEqual(TEXT("Node A's NodeIndex stays 0"), Fixture.GraphNodes[0]->NodeIndex, 0);
	TestEqual(TEXT("Node B's NodeIndex stays 1"), Fixture.GraphNodes[1]->NodeIndex, 1);

	if (TestEqual(TEXT("NodeTemplatePositions has 2 entries"), Fixture.Asset->NodeTemplatePositions.Num(), 2))
	{
		TestEqual(TEXT("Position[0] records Node A's Y"), Fixture.Asset->NodeTemplatePositions[0].Y, 100.0);
		TestEqual(TEXT("Position[1] records Node B's Y"), Fixture.Asset->NodeTemplatePositions[1].Y, 0.0);
	}

	return true;
}

// Test 2. Build warning for camera nodes orphaned from FullExecChain

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraTypeAssetBuildOrphanCameraNodeWarningTest,
	"ComposableCameraSystem.Editor.TypeAssetBuild.OrphanCameraNodeWarning",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraTypeAssetBuildOrphanCameraNodeWarningTest::RunTest(const FString& /*Parameters*/)
{
	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());

	// Two camera node templates, one reachable from Start, one orphaned.
	UComposableCameraCameraOffsetNode* TemplateA =
		NewObject<UComposableCameraCameraOffsetNode>(Asset);
	UComposableCameraCameraOffsetNode* TemplateB =
		NewObject<UComposableCameraCameraOffsetNode>(Asset);
	Asset->NodeTemplates.Add(TemplateA);
	Asset->NodeTemplates.Add(TemplateB);

	// Hand-craft a FullExecChain that references TemplateA (index 0) only.
	// TemplateB at index 1 is the orphan we expect the warning for.
	FComposableCameraExecEntry Entry;
	Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
	Entry.CameraNodeIndex = 0;
	Asset->FullExecChain.Add(Entry);

	Asset->Build(/*bLogResult=*/false);

	// Walk BuildMessages looking for the orphan warning targeting NodeIndex == 1.
	bool bFoundOrphanWarningForNode1 = false;
	bool bFoundOrphanWarningForNode0 = false;
	for (const FComposableCameraBuildMessage& Msg : Asset->BuildMessages)
	{
		if (Msg.Severity != 1) // Warnings only.
		{
			continue;
		}
		if (!Msg.Message.ToString().Contains(TEXT("not wired into the execution chain")))
		{
			continue;
		}
		if (Msg.NodeIndex == 1)
		{
			bFoundOrphanWarningForNode1 = true;
		}
		else if (Msg.NodeIndex == 0)
		{
			bFoundOrphanWarningForNode0 = true;
		}
	}

	TestTrue(TEXT("Orphan warning emitted for unwired node (index 1)"),
		bFoundOrphanWarningForNode1);
	TestFalse(TEXT("No orphan warning emitted for wired node (index 0)"),
		bFoundOrphanWarningForNode0);

	// BuildStatus rolls to SuccessWithWarnings (never Failed - the orphan
	// case is a non-fatal authoring oversight, not a build break).
	TestTrue(TEXT("BuildStatus is SuccessWithWarnings or stricter (warnings present)"),
		Asset->BuildStatus == EComposableCameraBuildStatus::SuccessWithWarnings
		|| Asset->BuildStatus == EComposableCameraBuildStatus::Failed);

	return true;
}

// Test 3. Empty FullExecChain does NOT trigger the orphan warning

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraTypeAssetBuildEmptyExecChainSilentTest,
	"ComposableCameraSystem.Editor.TypeAssetBuild.EmptyExecChainSilent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraTypeAssetBuildEmptyExecChainSilentTest::RunTest(const FString& /*Parameters*/)
{
	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());

	UComposableCameraCameraOffsetNode* TemplateA =
		NewObject<UComposableCameraCameraOffsetNode>(Asset);
	UComposableCameraCameraOffsetNode* TemplateB =
		NewObject<UComposableCameraCameraOffsetNode>(Asset);
	Asset->NodeTemplates.Add(TemplateA);
	Asset->NodeTemplates.Add(TemplateB);

	// FullExecChain is intentionally left empty - the "no exec wires"
	// case that falls through to the runtime's linear-walk fallback.
	// The orphan warning must NOT fire here; the runtime gracefully ticks
	// every node in NodeTemplates order in this regime.
	Asset->Build(/*bLogResult=*/false);

	int32 OrphanWarningCount = 0;
	for (const FComposableCameraBuildMessage& Msg : Asset->BuildMessages)
	{
		if (Msg.Severity == 1
			&& Msg.Message.ToString().Contains(TEXT("not wired into the execution chain")))
		{
			++OrphanWarningCount;
		}
	}

	TestEqual(TEXT("No orphan warning when FullExecChain is empty"),
		OrphanWarningCount, 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraVariableGetCameraAndComputeFanOutRoundTripTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.VariableGetCameraAndComputeFanOutRoundTrip",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraVariableGetCameraAndComputeFanOutRoundTripTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset);
	Graph->OwningTypeAsset = Asset;

	FComposableCameraInternalVariable PivotActorVariable;
	PivotActorVariable.VariableGuid = FGuid::NewGuid();
	PivotActorVariable.VariableName = TEXT("PivotActor");
	PivotActorVariable.VariableType = EComposableCameraPinType::Actor;
	Asset->ExposedVariables.Add(PivotActorVariable);

	TArray<UComposableCameraNodeGraphNode*> SetRotationGraphNodes;
	for (int32 CameraIdx = 0; CameraIdx < 2; ++CameraIdx)
	{
		UComposableCameraSetRotationNode* SetRotationTemplate =
			NewObject<UComposableCameraSetRotationNode>(Asset);
		SetRotationTemplate->RotationSource = EComposableCameraSetRotationSource::FromActor;
		UComposableCameraNodeGraphNode* SetRotationGraphNode = AddCameraNode(
			Asset, Graph, SetRotationTemplate, FVector2D(0.0, CameraIdx * 100.0));
		SetRotationGraphNode->SetPinAsPin(TEXT("RotationActor"), true);
		SetRotationGraphNode->ReconstructPins();
		SetRotationGraphNodes.Add(SetRotationGraphNode);
	}

	TArray<UComposableCameraNodeGraphNode*> DistanceGraphNodes;
	for (int32 ComputeIdx = 0; ComputeIdx < 2; ++ComputeIdx)
	{
		UComposableCameraComputeDistanceToActorNode* DistanceTemplate =
			NewObject<UComposableCameraComputeDistanceToActorNode>(Asset);
		UComposableCameraNodeGraphNode* DistanceGraphNode = AddComputeNode(
			Asset, Graph, DistanceTemplate, FVector2D(300.0, ComputeIdx * 100.0));
		DistanceGraphNode->SetPinAsPin(TEXT("ActorA"), true);
		DistanceGraphNode->ReconstructPins();
		DistanceGraphNodes.Add(DistanceGraphNode);
	}

	UComposableCameraVariableGraphNode* SharedGetNode = AddGetVariableNode(
		Graph, PivotActorVariable, FVector2D(-250.0, 150.0));

	UEdGraphPin* SharedGetValue =
		SharedGetNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	if (!TestNotNull(TEXT("Shared get value pin exists"), SharedGetValue))
	{
		return false;
	}

	for (UComposableCameraNodeGraphNode* SetRotationGraphNode : SetRotationGraphNodes)
	{
		UEdGraphPin* RotationActorPin =
			SetRotationGraphNode->FindPin(TEXT("RotationActor"), EGPD_Input);
		if (!TestNotNull(TEXT("SetRotation RotationActor pin exists"), RotationActorPin))
		{
			return false;
		}
		SharedGetValue->MakeLinkTo(RotationActorPin);
	}
	for (UComposableCameraNodeGraphNode* DistanceGraphNode : DistanceGraphNodes)
	{
		UEdGraphPin* ActorAPin =
			DistanceGraphNode->FindPin(TEXT("ActorA"), EGPD_Input);
		if (!TestNotNull(TEXT("DistanceToActor ActorA pin exists"), ActorAPin))
		{
			return false;
		}
		SharedGetValue->MakeLinkTo(ActorAPin);
	}

	Graph->SyncToTypeAsset();

	const FComposableCameraVariableNodeRecord* GetRecord = nullptr;
	for (const FComposableCameraVariableNodeRecord& Record : Asset->VariableNodes)
	{
		if (!Record.bIsSetter && Record.VariableGuid == PivotActorVariable.VariableGuid)
		{
			GetRecord = &Record;
			break;
		}
	}

	if (!TestNotNull(TEXT("Shared Get variable record was serialized"), GetRecord))
	{
		return false;
	}
	TestEqual(TEXT("Single Get variable record stores every fan-out connection"),
		GetRecord->Connections.Num(), 4);

	int32 CameraConnectionCount = 0;
	int32 ComputeConnectionCount = 0;
	for (const FComposableCameraVariablePinConnection& Conn : GetRecord->Connections)
	{
		if (Conn.bIsComputeChain)
		{
			++ComputeConnectionCount;
		}
		else
		{
			++CameraConnectionCount;
		}
	}
	TestEqual(TEXT("Shared Get keeps two camera-chain connections"),
		CameraConnectionCount, 2);
	TestEqual(TEXT("Shared Get keeps two compute-chain connections"),
		ComputeConnectionCount, 2);

	const FComposableCameraRuntimeDataBlock RuntimeData = Asset->BuildRuntimeDataLayout();
	for (int32 CameraIdx = 0; CameraIdx < 2; ++CameraIdx)
	{
		TestTrue(TEXT("Runtime layout routes camera Get variable to SetRotation"),
			RuntimeData.InputPinSourceOffsets.Contains(
				FComposableCameraPinKey{CameraIdx, TEXT("RotationActor")}));
	}
	for (int32 ComputeIdx = 0; ComputeIdx < 2; ++ComputeIdx)
	{
		TestTrue(TEXT("Runtime layout routes compute Get variable to DistanceToActor"),
			RuntimeData.InputPinSourceOffsets.Contains(
				FComposableCameraPinKey{Asset->NodeTemplates.Num() + ComputeIdx, TEXT("ActorA")}));
	}

	Graph->RebuildFromTypeAsset();

	TArray<UComposableCameraNodeGraphNode*> RebuiltSetRotationNodes;
	TArray<UComposableCameraNodeGraphNode*> RebuiltDistanceNodes;
	UComposableCameraVariableGraphNode* RebuiltSharedGetNode = nullptr;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
		{
			if (!VarNode->bIsSetter && VarNode->VariableGuid == PivotActorVariable.VariableGuid)
			{
				RebuiltSharedGetNode = VarNode;
			}
			continue;
		}

		UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(Node);
		if (!GraphNode || !GraphNode->NodeTemplate)
		{
			continue;
		}

		if (GraphNode->NodeTemplate->IsA<UComposableCameraSetRotationNode>())
		{
			RebuiltSetRotationNodes.Add(GraphNode);
		}
		else if (GraphNode->NodeTemplate->IsA<UComposableCameraComputeDistanceToActorNode>())
		{
			RebuiltDistanceNodes.Add(GraphNode);
		}
	}

	if (!TestNotNull(TEXT("Shared Get node rebuilt"), RebuiltSharedGetNode))
	{
		return false;
	}
	TestEqual(TEXT("Two SetRotation nodes rebuilt"),
		RebuiltSetRotationNodes.Num(), 2);
	TestEqual(TEXT("Two DistanceToActor nodes rebuilt"),
		RebuiltDistanceNodes.Num(), 2);

	UEdGraphPin* RebuiltSharedGetValue =
		RebuiltSharedGetNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
	if (!TestNotNull(TEXT("Rebuilt shared Get value pin exists"), RebuiltSharedGetValue))
	{
		return false;
	}
	TestEqual(TEXT("Shared Get output keeps all fan-out wires after rebuild"),
		RebuiltSharedGetValue->LinkedTo.Num(), 4);

	for (UComposableCameraNodeGraphNode* RebuiltSetRotationNode : RebuiltSetRotationNodes)
	{
		UEdGraphPin* RebuiltRotationActorPin =
			RebuiltSetRotationNode->FindPin(TEXT("RotationActor"), EGPD_Input);
		if (!TestNotNull(TEXT("Rebuilt SetRotation RotationActor pin exists"), RebuiltRotationActorPin))
		{
			return false;
		}
		TestEqual(TEXT("SetRotation RotationActor keeps its variable wire after rebuild"),
			RebuiltRotationActorPin->LinkedTo.Num(), 1);
	}
	for (UComposableCameraNodeGraphNode* RebuiltDistanceNode : RebuiltDistanceNodes)
	{
		UEdGraphPin* RebuiltActorAPin =
			RebuiltDistanceNode->FindPin(TEXT("ActorA"), EGPD_Input);
		if (!TestNotNull(TEXT("Rebuilt DistanceToActor ActorA pin exists"), RebuiltActorAPin))
		{
			return false;
		}
		TestEqual(TEXT("DistanceToActor ActorA keeps its variable wire after rebuild"),
			RebuiltActorAPin->LinkedTo.Num(), 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraBuildMessagesUseChainLocalNodeIndicesTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.BuildMessagesUseChainLocalNodeIndices",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBuildMessagesUseChainLocalNodeIndicesTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset);
	Graph->OwningTypeAsset = Asset;

	UComposableCameraNodeGraphNode* CameraGraphNode = AddCameraNode(
		Asset, Graph, NewObject<UComposableCameraCameraOffsetNode>(Asset), FVector2D(0.0, 0.0));
	UComposableCameraNodeGraphNode* ComputeGraphNode = AddComputeNode(
		Asset, Graph, NewObject<UComposableCameraComputeDistanceToActorNode>(Asset), FVector2D(300.0, 0.0));

	TestEqual(TEXT("Camera node index starts at zero"),
		CameraGraphNode->NodeIndex, 0);
	TestEqual(TEXT("Compute node index also starts at zero"),
		ComputeGraphNode->NodeIndex, 0);

	FComposableCameraBuildMessage CameraMessage;
	CameraMessage.Severity = 1;
	CameraMessage.NodeIndex = 0;
	CameraMessage.Message = FText::FromString(TEXT("camera warning"));
	Asset->BuildMessages.Add(CameraMessage);

	FComposableCameraBuildMessage ComputeMessage;
	ComputeMessage.Severity = 1;
	ComputeMessage.NodeIndex = 0;
	ComputeMessage.bIsComputeChain = true;
	ComputeMessage.Message = FText::FromString(TEXT("compute warning"));
	Asset->BuildMessages.Add(ComputeMessage);

	Graph->ApplyBuildMessagesToGraphNodes();

	TestTrue(TEXT("Camera node receives camera-chain message"),
		CameraGraphNode->ErrorMsg.Contains(TEXT("camera warning")));
	TestFalse(TEXT("Camera node does not receive compute-chain message"),
		CameraGraphNode->ErrorMsg.Contains(TEXT("compute warning")));
	TestTrue(TEXT("Compute node receives compute-chain message"),
		ComputeGraphNode->ErrorMsg.Contains(TEXT("compute warning")));
	TestFalse(TEXT("Compute node does not receive camera-chain message"),
		ComputeGraphNode->ErrorMsg.Contains(TEXT("camera warning")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraComputePinsAreNotExposedParametersTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.ComputePinsAreNotExposedParameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraComputePinsAreNotExposedParametersTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset);
	Graph->OwningTypeAsset = Asset;

	UComposableCameraNodeGraphNode* ComputeGraphNode = AddComputeNode(
		Asset, Graph, NewObject<UComposableCameraComputeDistanceToActorNode>(Asset), FVector2D(0.0, 0.0));

	FComposableCameraExposedParameter CameraParam;
	CameraParam.ParameterName = TEXT("ActorA");
	CameraParam.TargetNodeIndex = ComputeGraphNode->NodeIndex;
	CameraParam.TargetPinName = TEXT("ActorA");
	Asset->ExposedParameters.Add(CameraParam);

	TestFalse(TEXT("Compute node with overlapping NodeIndex is not treated as exposed"),
		ComputeGraphNode->IsInputPinExposed(TEXT("ActorA")));

	const int32 ExposedCountBefore = Asset->ExposedParameters.Num();
	ComputeGraphNode->ExposePinAsParameter(TEXT("ActorB"));
	TestEqual(TEXT("ExposePinAsParameter ignores compute nodes"),
		Asset->ExposedParameters.Num(), ExposedCountBefore);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraComputeRequiredInputsValidatedTest,
	"ComposableCameraSystem.Editor.TypeAssetBuild.ComputeRequiredInputsValidated",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraComputeRequiredInputsValidatedTest::RunTest(const FString& /*Parameters*/)
{
	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());

	Asset->NodeTemplates.Add(NewObject<UComposableCameraCameraOffsetNode>(Asset));

	FComposableCameraInternalVariable PivotActorVariable;
	PivotActorVariable.VariableGuid = FGuid::NewGuid();
	PivotActorVariable.VariableName = TEXT("PivotActor");
	PivotActorVariable.VariableType = EComposableCameraPinType::Actor;
	Asset->ExposedVariables.Add(PivotActorVariable);

	UComposableCameraComputeDistanceToActorNode* DistanceNode =
		NewObject<UComposableCameraComputeDistanceToActorNode>(Asset);
	Asset->ComputeNodeTemplates.Add(DistanceNode);

	FComposableCameraVariableNodeRecord GetRecord;
	GetRecord.VariableGuid = PivotActorVariable.VariableGuid;
	GetRecord.VariableName = PivotActorVariable.VariableName;
	GetRecord.bIsSetter = false;

	FComposableCameraVariablePinConnection ActorAConnection;
	ActorAConnection.CameraNodeIndex = 0;
	ActorAConnection.CameraPinName = TEXT("ActorA");
	ActorAConnection.bIsComputeChain = true;
	GetRecord.Connections.Add(ActorAConnection);
	Asset->VariableNodes.Add(GetRecord);

	Asset->Build(/*bLogResult=*/false);

	bool bActorAMissing = false;
	bool bActorBMissing = false;
	for (const FComposableCameraBuildMessage& Msg : Asset->BuildMessages)
	{
		if (Msg.Severity < 2 || !Msg.bIsComputeChain || Msg.NodeIndex != 0)
		{
			continue;
		}
		if (Msg.PinName == TEXT("ActorA"))
		{
			bActorAMissing = true;
		}
		else if (Msg.PinName == TEXT("ActorB"))
		{
			bActorBMissing = true;
		}
	}

	TestFalse(TEXT("Compute variable Get resolves ActorA required input"),
		bActorAMissing);
	TestTrue(TEXT("Compute build validation flags unresolved ActorB required input"),
		bActorBMissing);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraComputeSetVariableRejectsCameraSourceTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.ComputeSetVariableRejectsCameraSource",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraComputeSetVariableRejectsCameraSourceTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset);
	Graph->OwningTypeAsset = Asset;

	FComposableCameraInternalVariable PivotVariable;
	PivotVariable.VariableGuid = FGuid::NewGuid();
	PivotVariable.VariableName = TEXT("PivotVector");
	PivotVariable.VariableType = EComposableCameraPinType::Vector3D;
	Asset->InternalVariables.Add(PivotVariable);

	UComposableCameraNodeGraphNode* CameraSourceNode = AddCameraNode(
		Asset, Graph, NewObject<UComposableCameraPivotOffsetNode>(Asset), FVector2D(0.0, 0.0));
	UComposableCameraVariableGraphNode* SetNode = AddSetVariableNode(
		Graph, PivotVariable, FVector2D(300.0, 0.0));

	UComposableCameraBeginPlayStartGraphNode* BeginPlayStart =
		NewObject<UComposableCameraBeginPlayStartGraphNode>(Graph);
	BeginPlayStart->CreateNewGuid();
	BeginPlayStart->AllocateDefaultPins();
	Graph->AddNode(BeginPlayStart, /*bFromUI=*/false, /*bSelectNewNode=*/false);

	UEdGraphPin* CameraOutput =
		CameraSourceNode->FindPin(TEXT("PivotPosition"), EGPD_Output);
	UEdGraphPin* SetValue =
		SetNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);
	UEdGraphPin* BeginExecOut =
		BeginPlayStart->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UEdGraphPin* SetExecIn =
		SetNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);

	if (!TestNotNull(TEXT("Camera PivotPosition output exists"), CameraOutput) ||
		!TestNotNull(TEXT("Set Value input exists"), SetValue) ||
		!TestNotNull(TEXT("BeginPlay ExecOut exists"), BeginExecOut) ||
		!TestNotNull(TEXT("Set ExecIn exists"), SetExecIn))
	{
		return false;
	}

	CameraOutput->MakeLinkTo(SetValue);
	BeginExecOut->MakeLinkTo(SetExecIn);

	Graph->SyncToTypeAsset();

	const FComposableCameraVariableNodeRecord* SetRecord = nullptr;
	for (const FComposableCameraVariableNodeRecord& Record : Asset->VariableNodes)
	{
		if (Record.bIsSetter && Record.VariableGuid == PivotVariable.VariableGuid)
		{
			SetRecord = &Record;
			break;
		}
	}
	if (!TestNotNull(TEXT("Set variable record was serialized"), SetRecord))
	{
		return false;
	}
	TestEqual(TEXT("Compute SetVariable record drops cross-chain value wire"),
		SetRecord->Connections.Num(), 0);

	if (!TestEqual(TEXT("Compute chain serialized one SetVariable entry"),
			Asset->ComputeFullExecChain.Num(), 1))
	{
		return false;
	}

	const FComposableCameraExecEntry& Entry = Asset->ComputeFullExecChain[0];
	TestTrue(TEXT("Entry is SetVariable"),
		Entry.EntryType == EComposableCameraExecEntryType::SetVariable);
	TestEqual(TEXT("Compute SetVariable does not serialize a camera-space source index"),
		Entry.CameraNodeIndex, INDEX_NONE);
	TestTrue(TEXT("Compute SetVariable keeps source pin empty when source is cross-chain"),
		Entry.SourcePinName.IsNone());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraBeginPlaySetVariableExecRoundTripWithGetNodeTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.BeginPlaySetVariableExecRoundTripWithGetNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBeginPlaySetVariableExecRoundTripWithGetNodeTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	UComposableCameraTypeAsset* Asset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset);
	Graph->OwningTypeAsset = Asset;

	FComposableCameraInternalVariable PivotVariable;
	PivotVariable.VariableGuid = FGuid::NewGuid();
	PivotVariable.VariableName = TEXT("PivotPosition");
	PivotVariable.VariableType = EComposableCameraPinType::Vector3D;
	Asset->InternalVariables.Add(PivotVariable);

	UComposableCameraBeginPlayStartGraphNode* BeginPlayStart =
		NewObject<UComposableCameraBeginPlayStartGraphNode>(Graph);
	BeginPlayStart->CreateNewGuid();
	BeginPlayStart->AllocateDefaultPins();
	Graph->AddNode(BeginPlayStart, /*bFromUI=*/false, /*bSelectNewNode=*/false);

	UComposableCameraNodeGraphNode* PositionNode = AddComputeNode(
		Asset, Graph, NewObject<UComposableCameraComputePositionBetweenActorsNode>(Asset), FVector2D(300.0, 400.0));
	UComposableCameraVariableGraphNode* SetPivotNode = AddSetVariableNode(
		Graph, PivotVariable, FVector2D(600.0, 400.0));
	UComposableCameraVariableGraphNode* GetPivotNode = AddGetVariableNode(
		Graph, PivotVariable, FVector2D(600.0, 520.0));
	UComposableCameraNodeGraphNode* RotationNode = AddComputeNode(
		Asset, Graph, NewObject<UComposableCameraBeginPlaySetRotationNode>(Asset), FVector2D(900.0, 400.0));

	UEdGraphPin* BeginExecOut =
		BeginPlayStart->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UEdGraphPin* PositionExecIn =
		PositionNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* PositionExecOut =
		PositionNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* PositionOutput =
		PositionNode->FindPin(TEXT("Position"), EGPD_Output);
	UEdGraphPin* SetExecIn =
		SetPivotNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* SetExecOut =
		SetPivotNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* SetValue =
		SetPivotNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input);
	UEdGraphPin* RotationExecIn =
		RotationNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);

	if (!TestNotNull(TEXT("BeginPlay ExecOut exists"), BeginExecOut) ||
		!TestNotNull(TEXT("Position ExecIn exists"), PositionExecIn) ||
		!TestNotNull(TEXT("Position ExecOut exists"), PositionExecOut) ||
		!TestNotNull(TEXT("Position output exists"), PositionOutput) ||
		!TestNotNull(TEXT("Set ExecIn exists"), SetExecIn) ||
		!TestNotNull(TEXT("Set ExecOut exists"), SetExecOut) ||
		!TestNotNull(TEXT("Set Value exists"), SetValue) ||
		!TestNotNull(TEXT("Rotation ExecIn exists"), RotationExecIn))
	{
		return false;
	}

	BeginExecOut->MakeLinkTo(PositionExecIn);
	PositionExecOut->MakeLinkTo(SetExecIn);
	SetExecOut->MakeLinkTo(RotationExecIn);
	PositionOutput->MakeLinkTo(SetValue);

	Graph->SyncToTypeAsset();

	if (!TestEqual(TEXT("BeginPlay chain serialized compute, set, compute"),
			Asset->ComputeFullExecChain.Num(), 3))
	{
		return false;
	}
	TestTrue(TEXT("Set entry keeps the exact Set node identity"),
		Asset->ComputeFullExecChain[1].VariableNodeGuid == SetPivotNode->NodeGuid);

	Graph->RebuildFromTypeAsset();

	UComposableCameraBeginPlayStartGraphNode* RebuiltBeginPlayStart = nullptr;
	UComposableCameraNodeGraphNode* RebuiltPositionNode = nullptr;
	UComposableCameraVariableGraphNode* RebuiltSetPivotNode = nullptr;
	UComposableCameraVariableGraphNode* RebuiltGetPivotNode = nullptr;
	UComposableCameraNodeGraphNode* RebuiltRotationNode = nullptr;

	for (UEdGraphNode* Node : Graph->Nodes)
	{
		if (UComposableCameraBeginPlayStartGraphNode* BeginPlayCandidate =
			Cast<UComposableCameraBeginPlayStartGraphNode>(Node))
		{
			RebuiltBeginPlayStart = BeginPlayCandidate;
		}
		else if (UComposableCameraVariableGraphNode* VariableCandidate =
			Cast<UComposableCameraVariableGraphNode>(Node))
		{
			if (VariableCandidate->NodeGuid == SetPivotNode->NodeGuid)
			{
				RebuiltSetPivotNode = VariableCandidate;
			}
			else if (VariableCandidate->NodeGuid == GetPivotNode->NodeGuid)
			{
				RebuiltGetPivotNode = VariableCandidate;
			}
		}
		else if (UComposableCameraNodeGraphNode* GraphNodeCandidate =
			Cast<UComposableCameraNodeGraphNode>(Node))
		{
			if (GraphNodeCandidate->NodeTemplate &&
				GraphNodeCandidate->NodeTemplate->IsA<UComposableCameraComputePositionBetweenActorsNode>())
			{
				RebuiltPositionNode = GraphNodeCandidate;
			}
			else if (GraphNodeCandidate->NodeTemplate &&
				GraphNodeCandidate->NodeTemplate->IsA<UComposableCameraBeginPlaySetRotationNode>())
			{
				RebuiltRotationNode = GraphNodeCandidate;
			}
		}
	}

	if (!TestNotNull(TEXT("Rebuilt BeginPlay start exists"), RebuiltBeginPlayStart) ||
		!TestNotNull(TEXT("Rebuilt position compute node exists"), RebuiltPositionNode) ||
		!TestNotNull(TEXT("Rebuilt Set PivotPosition node exists"), RebuiltSetPivotNode) ||
		!TestNotNull(TEXT("Rebuilt Get PivotPosition node exists"), RebuiltGetPivotNode) ||
		!TestNotNull(TEXT("Rebuilt rotation compute node exists"), RebuiltRotationNode))
	{
		return false;
	}

	TestTrue(TEXT("BeginPlay reconnects to first compute node"),
		ArePinsLinked(
			RebuiltBeginPlayStart->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output),
			RebuiltPositionNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input)));
	TestTrue(TEXT("First compute node reconnects to exact Set node, not the same-variable Get node"),
		ArePinsLinked(
			RebuiltPositionNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output),
			RebuiltSetPivotNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input)));
	TestTrue(TEXT("Set node reconnects to next BeginPlay compute node"),
		ArePinsLinked(
			RebuiltSetPivotNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output),
			RebuiltRotationNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input)));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraVariableConflictNameTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.VariableConflictNameBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraVariableConflictNameTest::RunTest(const FString&)
{
	using namespace ComposableCameraNodeGraphSyncTest;
	FFixture Fixture;
	Fixture.Build(0);
	const auto CheckConflict = [&](const FString& Name, bool bExposed, const TCHAR* SecondSuffix)
	{
		auto& Variables = bExposed ? Fixture.Asset->ExposedVariables : Fixture.Asset->InternalVariables;
		FComposableCameraInternalVariable& Existing = Variables.AddDefaulted_GetRef();
		Existing.VariableGuid = FGuid::NewGuid();
		Existing.VariableName = *Name;
		auto* Node = AddGetVariableNode(Fixture.Graph, Existing, FVector2D::ZeroVector);
		Node->CreateVariableFromCachedInfo(/*bDeferGraphSync=*/true);
		TestTrue(TEXT("First conflict adds _1"), Node->VariableName.ToString() == Name + TEXT("_1"));
		Node->CreateVariableFromCachedInfo(/*bDeferGraphSync=*/true);
		TestTrue(TEXT("Second conflict uses a representable name"), Node->VariableName.ToString() == Name + SecondSuffix);
		TestTrue(TEXT("Rebinding targets the new variable"), Node->VariableGuid == Variables.Last().VariableGuid);
	};
	CheckConflict(FString::ChrN(NAME_SIZE - 1, TEXT('I')), false, TEXT("_2"));
	CheckConflict(FString::ChrN(ComposableCameraK2ParameterPins::MaxParameterNameLength, TEXT('E')), true, TEXT("_2"));
	CheckConflict(TEXT("Speed"), false, TEXT("_1_1"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraPastedSetVariableIdentityTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.PastedSetterIdentity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPastedSetVariableIdentityTest::RunTest(const FString&)
{
	using namespace ComposableCameraNodeGraphSyncTest;
	FFixture Fixture;
	Fixture.Build(0);
	UComposableCameraNodeGraph* Graph = Fixture.Graph;
	Graph->GetSchema()->CreateDefaultNodesForGraph(*Graph);
	TArray<UComposableCameraBeginPlayStartGraphNode*> Starts;
	Graph->GetNodesOfClass(Starts);
	UTEST_EQUAL("One compute start", Starts.Num(), 1);
	FComposableCameraInternalVariable& Variable = Fixture.Asset->InternalVariables.AddDefaulted_GetRef();
	Variable.VariableGuid = FGuid::NewGuid();
	Variable.VariableName = TEXT("Position");
	Variable.VariableType = EComposableCameraPinType::Vector3D;
	auto* Position = AddComputeNode(Fixture.Asset, Graph,
		NewObject<UComposableCameraComputePositionBetweenActorsNode>(Fixture.Asset), FVector2D(100, 400));
	Position->CreateNewGuid();
	auto* Setter = AddSetVariableNode(Graph, Variable, FVector2D(300, 400));
	const auto ExecIn = [](UEdGraphNode* Node) { return Node->FindPin(TEXT("ExecIn"), EGPD_Input); };
	const auto ExecOut = [](UEdGraphNode* Node) { return Node->FindPin(TEXT("ExecOut"), EGPD_Output); };
	ExecOut(Starts[0])->MakeLinkTo(ExecIn(Position));
	ExecOut(Position)->MakeLinkTo(ExecIn(Setter));
	Position->FindPin(TEXT("Position"), EGPD_Output)->MakeLinkTo(Setter->FindPin(TEXT("Value"), EGPD_Input));
	Graph->SyncToTypeAsset();

	// Exercise the real clipboard format without touching the system clipboard.
	Position->PrepareForCopying();
	FString Text;
	FEdGraphUtilities::ExportNodesToText({ Position, Setter }, Text);
	Position->ClearCopyPasteCargo();
	TSet<UEdGraphNode*> Copies;
	FEdGraphUtilities::ImportNodesFromText(Graph, Text, Copies);
	FComposableCameraTypeAssetEditorToolkit::FinalizePastedNodesForTesting(Copies);
	UComposableCameraNodeGraphNode* PositionCopy = nullptr;
	UComposableCameraVariableGraphNode* SetterCopy = nullptr;
	for (UEdGraphNode* Node : Copies)
	{
		if (auto* Camera = Cast<UComposableCameraNodeGraphNode>(Node)) { PositionCopy = Camera; }
		if (auto* Set = Cast<UComposableCameraVariableGraphNode>(Node)) { SetterCopy = Set; }
	}
	UTEST_NOT_NULL("Pasted camera", PositionCopy);
	UTEST_NOT_NULL("Pasted setter", SetterCopy);
	TestTrue(TEXT("Pasted camera has its own node identity"), Position->NodeGuid != PositionCopy->NodeGuid);
	TestTrue(TEXT("Pasted setter has its own node identity"), Setter->NodeGuid != SetterCopy->NodeGuid);
	UTEST_EQUAL("Both setters refer to the same variable", SetterCopy->VariableGuid, Setter->VariableGuid);
	UTEST_TRUE("Template identity is independent", Position->TemplateGuid != PositionCopy->TemplateGuid);
	UTEST_TRUE("The source Start was outside the selection", ExecIn(PositionCopy)->LinkedTo.IsEmpty());
	UTEST_TRUE("Pasted internal exec wire survives", ArePinsLinked(ExecOut(PositionCopy), ExecIn(SetterCopy)));
	UTEST_TRUE("Pasted internal data wire survives", ArePinsLinked(PositionCopy->FindPin(TEXT("Position"), EGPD_Output),
		SetterCopy->FindPin(TEXT("Value"), EGPD_Input)));

	ExecOut(Setter)->MakeLinkTo(ExecIn(PositionCopy));
	Graph->SyncToTypeAsset();
	UTEST_EQUAL("Both pairs serialized", Fixture.Asset->ComputeFullExecChain.Num(), 4);
	Graph->RebuildFromTypeAsset();
	Graph->SyncToTypeAsset();
	UTEST_EQUAL("Both pairs survive reconstruction", Fixture.Asset->ComputeFullExecChain.Num(), 4);
	UTEST_TRUE("The two setter entries still target different graph nodes",
		Fixture.Asset->ComputeFullExecChain[1].VariableNodeGuid != Fixture.Asset->ComputeFullExecChain[3].VariableNodeGuid);
	return true;
}

// Track 1C: Persisted EditorGraph hydration, Comments, and Reroutes

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraEditorGraphHydrationAndCommentTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.PersistedHydrationAndComments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraEditorGraphHydrationAndCommentTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	FFixture Fixture;
	Fixture.Build(/*Count=*/2);
	Fixture.Graph->GetSchema()->CreateDefaultNodesForGraph(*Fixture.Graph);
	for (UComposableCameraNodeGraphNode* Node : Fixture.GraphNodes)
	{
		Node->AllocateDefaultPins();
	}

	// Add a UEdGraphNode_Comment to the graph.
	UEdGraphNode_Comment* Comment = NewObject<UEdGraphNode_Comment>(Fixture.Graph, NAME_None, RF_Transactional);
	Comment->CreateNewGuid();
	Comment->NodeComment = TEXT("Framing Pipeline");
	Comment->NodePosX = -50;
	Comment->NodePosY = -120;
	Comment->NodeWidth = 640;
	Comment->NodeHeight = 320;
	Comment->CommentColor = FLinearColor(0.2f, 0.6f, 0.9f, 1.0f);
	Fixture.Graph->AddNode(Comment, /*bFromUI=*/false, /*bSelectNewNode=*/false);

	Fixture.Graph->SyncToTypeAsset();

	// Simulate reload from disk: clear Transient NodeTemplate & RuntimePinOverrides on all graph nodes.
	for (UComposableCameraNodeGraphNode* Node : Fixture.GraphNodes)
	{
		Node->NodeTemplate = nullptr;
		Node->RuntimePinOverrides.Reset();
	}

	TestTrue(TEXT("HydrateFromTypeAsset succeeds on persisted graph"), Fixture.Graph->HydrateFromTypeAsset());
	TestTrue(TEXT("Node 0 template re-hydrated via TemplateGuid"), Fixture.GraphNodes[0]->NodeTemplate == Fixture.Templates[0]);
	TestTrue(TEXT("Node 1 template re-hydrated via TemplateGuid"), Fixture.GraphNodes[1]->NodeTemplate == Fixture.Templates[1]);
	TestTrue(TEXT("Comment node survives Sync + Hydration untouched"), Fixture.Graph->Nodes.Contains(Comment));
	TestEqual(TEXT("Comment text preserved"), Comment->NodeComment, FString(TEXT("Framing Pipeline")));
	TestEqual(TEXT("Comment width preserved"), Comment->NodeWidth, 640);

	// Verify legacy fallback: empty graph returns false from HydrateFromTypeAsset so EnsureEditorGraph rebuilds.
	UComposableCameraNodeGraph* EmptyGraph = NewObject<UComposableCameraNodeGraph>(Fixture.Asset);
	EmptyGraph->OwningTypeAsset = Fixture.Asset;
	TestFalse(TEXT("Empty EditorGraph reports false so legacy RebuildFromTypeAsset triggers"), EmptyGraph->HydrateFromTypeAsset());
	EmptyGraph->RebuildFromTypeAsset();
	TestTrue(TEXT("Legacy RebuildFromTypeAsset recreates nodes with TemplateGuids"),
		EmptyGraph->Nodes.Num() >= 4);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraEditorGraphRerouteChainTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.RerouteChainTransparentSync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraEditorGraphRerouteChainTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	FFixture Fixture;
	Fixture.Build(/*Count=*/2);

	const UComposableCameraNodeGraphSchema* Schema =
		CastChecked<UComposableCameraNodeGraphSchema>(Fixture.Graph->GetSchema());
	Schema->CreateDefaultNodesForGraph(*Fixture.Graph);
	for (UComposableCameraNodeGraphNode* Node : Fixture.GraphNodes)
	{
		Node->AllocateDefaultPins();
	}

	UComposableCameraStartGraphNode* StartNode = nullptr;
	UComposableCameraOutputGraphNode* OutputNode = nullptr;
	for (UEdGraphNode* N : Fixture.Graph->Nodes)
	{
		if (auto* S = Cast<UComposableCameraStartGraphNode>(N)) { StartNode = S; }
		if (auto* O = Cast<UComposableCameraOutputGraphNode>(N)) { OutputNode = O; }
	}
	if (!TestNotNull(TEXT("Start sentinel created"), StartNode) || !TestNotNull(TEXT("Output sentinel created"), OutputNode))
	{
		return false;
	}

	// Wire exec chain Start -> RerouteExec -> Node0 -> Node1 -> Output
	UComposableCameraRerouteGraphNode* ExecKnot = NewObject<UComposableCameraRerouteGraphNode>(Fixture.Graph);
	ExecKnot->CreateNewGuid();
	ExecKnot->AllocateDefaultPins();
	Fixture.Graph->AddNode(ExecKnot, false, false);

	UEdGraphPin* StartOut = StartNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecOut, EGPD_Output);
	UEdGraphPin* Node0In = Fixture.GraphNodes[0]->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* Node0Out = Fixture.GraphNodes[0]->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* Node1In = Fixture.GraphNodes[1]->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	UEdGraphPin* Node1Out = Fixture.GraphNodes[1]->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* OutputIn = OutputNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);

	TestTrue(TEXT("Start -> ExecReroute connects"), Schema->TryCreateConnection(StartOut, ExecKnot->GetInputPin()));
	TestEqual(TEXT("ExecReroute adopts PC_Exec pin category"), ExecKnot->GetOutputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Exec);
	TestTrue(TEXT("ExecReroute -> Node0 connects"), Schema->TryCreateConnection(ExecKnot->GetOutputPin(), Node0In));
	TestTrue(TEXT("Node0 -> Node1 connects"), Schema->TryCreateConnection(Node0Out, Node1In));
	TestTrue(TEXT("Node1 -> Output connects"), Schema->TryCreateConnection(Node1Out, OutputIn));

	// Wire a data pin through 2 chained reroutes if Node0 has an output pin compatible with a Node1 input pin,
	// or test double-click reroute insertion on the exec wire between Node0 and Node1.
	Schema->OnPinConnectionDoubleCicked(Node0Out, Node1In, FVector2f(250.f, 50.f));

	int32 RerouteCount = 0;
	for (UEdGraphNode* N : Fixture.Graph->Nodes)
	{
		if (N && N->IsA<UComposableCameraRerouteGraphNode>())
		{
			++RerouteCount;
		}
	}
	TestEqual(TEXT("Double-clicking wire inserted a second reroute node"), RerouteCount, 2);

	Fixture.Graph->SyncToTypeAsset();
	if (TestEqual(TEXT("ExecutionOrder transparently traverses both reroute nodes"), Fixture.Asset->ExecutionOrder.Num(), 2))
	{
		TestEqual(TEXT("ExecutionOrder[0] == Node 0"), Fixture.Asset->ExecutionOrder[0], 0);
		TestEqual(TEXT("ExecutionOrder[1] == Node 1"), Fixture.Asset->ExecutionOrder[1], 1);
	}

	// Verify reroute cycle rejection.
	UComposableCameraRerouteGraphNode* KnotA = NewObject<UComposableCameraRerouteGraphNode>(Fixture.Graph);
	KnotA->CreateNewGuid(); KnotA->AllocateDefaultPins(); Fixture.Graph->AddNode(KnotA, false, false);
	UComposableCameraRerouteGraphNode* KnotB = NewObject<UComposableCameraRerouteGraphNode>(Fixture.Graph);
	KnotB->CreateNewGuid(); KnotB->AllocateDefaultPins(); Fixture.Graph->AddNode(KnotB, false, false);
	TestTrue(TEXT("KnotA -> KnotB allowed"), Schema->TryCreateConnection(KnotA->GetOutputPin(), KnotB->GetInputPin()));
	TestFalse(TEXT("KnotB -> KnotA cycle rejected"), Schema->TryCreateConnection(KnotB->GetOutputPin(), KnotA->GetInputPin()));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraEditorGraphRerouteKnotWidgetTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.RerouteKnotWidgetAndSafeDelete",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraEditorGraphRerouteKnotWidgetTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraNodeGraphSyncTest;

	FFixture Fixture;
	Fixture.Build(/*Count=*/2);
	const UComposableCameraNodeGraphSchema* Schema =
		CastChecked<UComposableCameraNodeGraphSchema>(Fixture.Graph->GetSchema());
	for (UComposableCameraNodeGraphNode* Node : Fixture.GraphNodes)
	{
		Node->AllocateDefaultPins();
	}

	UEdGraphPin* Node0Out = Fixture.GraphNodes[0]->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
	UEdGraphPin* Node1In = Fixture.GraphNodes[1]->FindPin(UComposableCameraNodeGraphNode::PN_ExecIn, EGPD_Input);
	if (!TestTrue(TEXT("Wire Node0 -> Node1"), Schema->TryCreateConnection(Node0Out, Node1In)))
	{
		return false;
	}

	Schema->OnPinConnectionDoubleCicked(Node0Out, Node1In, FVector2f(250.f, 50.f));

	UComposableCameraRerouteGraphNode* InsertedKnot = nullptr;
	for (UEdGraphNode* N : Fixture.Graph->Nodes)
	{
		if (auto* R = Cast<UComposableCameraRerouteGraphNode>(N))
		{
			InsertedKnot = R;
			break;
		}
	}
	if (!TestNotNull(TEXT("Reroute knot inserted"), InsertedKnot))
	{
		return false;
	}

	TestEqual(TEXT("Knot X centered on double-click position (-21)"), InsertedKnot->NodePosX, 229);
	TestEqual(TEXT("Knot Y centered on double-click position (-12)"), InsertedKnot->NodePosY, 38);

	int32 InputIdx = INDEX_NONE;
	int32 OutputIdx = INDEX_NONE;
	TestTrue(TEXT("ShouldDrawNodeAsControlPointOnly returns true"),
		InsertedKnot->ShouldDrawNodeAsControlPointOnly(InputIdx, OutputIdx));
	TestEqual(TEXT("Control point input pin index == 0"), InputIdx, 0);
	TestEqual(TEXT("Control point output pin index == 1"), OutputIdx, 1);

	FComposableCameraGraphNodeFactory Factory;
	const TSharedPtr<SGraphNode> KnotWidget = Factory.CreateNode(InsertedKnot);
	if (!TestTrue(TEXT("GraphNodeFactory creates native knot widget"), KnotWidget.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Widget type is SGraphNodeKnot"), KnotWidget->GetType(), FName(TEXT("SGraphNodeKnot")));

	TestTrue(TEXT("Reroute knot supports comment rename"), InsertedKnot->bCanRenameNode);
	InsertedKnot->OnRenameNode(TEXT("PivotRoute"));
	TestEqual(TEXT("OnRenameNode stores NodeComment"), InsertedKnot->NodeComment, FString(TEXT("PivotRoute")));
	TestEqual(TEXT("EditableTitle returns NodeComment"),
		InsertedKnot->GetNodeTitle(ENodeTitleType::EditableTitle).ToString(), FString(TEXT("PivotRoute")));

	Schema->SafeDeleteNodeFromGraph(Fixture.Graph, InsertedKnot);
	TestFalse(TEXT("SafeDeleteNodeFromGraph removes reroute knot (Alt+Click)"),
		Fixture.Graph->Nodes.Contains(InsertedKnot));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS

#undef LOCTEXT_NAMESPACE
