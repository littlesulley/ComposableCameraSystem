// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

// The runtime header must declare its persisted editor graph before graph headers are included.
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraConditionalGraphRoundTripTest,
	"ComposableCameraSystem.Editor.NodeGraphSync.ConditionalSubGraph",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraConditionalGraphRoundTripTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Child(NewObject<UComposableCameraTypeAsset>());
	Child->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Child.Get()));
	auto& Input = Child->ExposedParameters.AddDefaulted_GetRef();
	Input.ParameterName = TEXT("Zoom");
	Input.TargetNodeIndex = 0;
	Input.TargetPinName = TEXT("FieldOfView");
	Input.PinType = EComposableCameraPinType::Float;

	TStrongObjectPtr<UComposableCameraTypeAsset> Parent(NewObject<UComposableCameraTypeAsset>());
	auto* Template = NewObject<UComposableCameraConditionalSubGraphNode>(Parent.Get());
	Template->SubGraphAsset = Child.Get();
	Template->FalseSubGraphAsset = Child.Get();
	Parent->NodeTemplates.Add(Template);
	Parent->ExecutionOrder.Add(0);
	Parent->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 });
	auto* Graph = NewObject<UComposableCameraNodeGraph>(Parent.Get());
	Parent->EditorGraph = Graph;
	Graph->OwningTypeAsset = Parent.Get();
	Graph->RebuildFromTypeAsset();
	TArray<UComposableCameraNodeGraphNode*> Nodes;
	Graph->GetNodesOfClass(Nodes);
	UTEST_EQUAL("One conditional node", Nodes.Num(), 1);
	const FGuid OriginalGuid = Nodes[0]->TemplateGuid;
	UTEST_TRUE("Has a template identity", OriginalGuid.IsValid());
	UTEST_NOT_NULL("Condition is wireable", Nodes[0]->FindPin(TEXT("bCondition"), EGPD_Input));
	UTEST_NOT_NULL("True input", Nodes[0]->FindPin(TEXT("True_Zoom"), EGPD_Input));
	UTEST_NOT_NULL("False input", Nodes[0]->FindPin(TEXT("False_Zoom"), EGPD_Input));

	Template->FalseSubGraphAsset = nullptr;
	Nodes[0]->ReconstructPins(true);
	TestNull(TEXT("Clearing false only removes its pin"), Nodes[0]->FindPin(TEXT("False_Zoom"), EGPD_Input));
	UTEST_NOT_NULL("True input retained", Nodes[0]->FindPin(TEXT("True_Zoom"), EGPD_Input));
	Template->FalseSubGraphAsset = Child.Get();
	Nodes[0]->ReconstructPins(true);
	Graph->SyncToTypeAsset();
	Graph->RebuildFromTypeAsset();
	Graph->SyncToTypeAsset();
	Nodes.Reset();
	Graph->GetNodesOfClass(Nodes);
	UTEST_EQUAL("One rebuilt node", Nodes.Num(), 1);
	TestTrue(TEXT("Persisted editor graph still owns the conditional node"), Parent->EditorGraph.Get() == Nodes[0]->GetGraph());
	UTEST_EQUAL("Template GUID survives sync and rebuild", Nodes[0]->TemplateGuid, OriginalGuid);
	UTEST_NOT_NULL("False pin restored", Nodes[0]->FindPin(TEXT("False_Zoom"), EGPD_Input));
	UTEST_NOT_NULL("True pin restored", Nodes[0]->FindPin(TEXT("True_Zoom"), EGPD_Input));
	return true;
}

#endif
