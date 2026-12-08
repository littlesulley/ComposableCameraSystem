// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editors/ComposableCameraBeginPlayStartGraphNode.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "K2Node_ActivateComposableCamera.h"
#include "K2Node_Event.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraFilmbackNode.h"
#include "Nodes/ComposableCameraOrthographicNode.h"
#include "UObject/StrongObjectPtr.h"

// ============================================================================
// K2-02 & ED-03: Split Struct Dynamic Pin Compilation + Schema Type/Cycle/Reroute Validation
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2EditorK2AndSchemaTest,
	"ComposableCameraSystem.Batch2.Editor.K2SplitStructAndGraphSchemaRules",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2EditorK2AndSchemaTest::RunTest(const FString& Parameters)
{
	// 1. K2-02: Splitting a dynamic FVector parameter pin on UK2Node_ActivateComposableCamera compiles cleanly.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(TypeAsset.Get());
		TypeAsset->NodeTemplates.Add(OffsetNode);
		TypeAsset->ExecutionOrder.Add(0);

		FComposableCameraExposedParameter& VecParam = TypeAsset->ExposedParameters.AddDefaulted_GetRef();
		VecParam.ParameterName = TEXT("SplitOffset");
		VecParam.PinType = EComposableCameraPinType::Vector3D;
		VecParam.TargetNodeIndex = 0;
		VecParam.TargetPinName = TEXT("CameraOffset");
		VecParam.bRequired = true;
		TypeAsset->Build(false);

		UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			GetTransientPackage(),
			FName(TEXT("BP_CCSBatch2SplitStructTest")),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		UTEST_NOT_NULL("Test Blueprint created", BP);
		UTEST_TRUE("Ubergraph exists", BP->UbergraphPages.Num() > 0 && BP->UbergraphPages[0] != nullptr);
		UEdGraph* EventGraph = BP->UbergraphPages[0];

		UK2Node_Event* BeginPlayNode = nullptr;
		for (UEdGraphNode* Node : EventGraph->Nodes)
		{
			if (UK2Node_Event* Ev = Cast<UK2Node_Event>(Node))
			{
				BeginPlayNode = Ev;
				break;
			}
		}
		if (!BeginPlayNode)
		{
			int32 PosY = 0;
			BeginPlayNode = FKismetEditorUtilities::AddDefaultEventNode(BP, EventGraph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), PosY);
		}
		UTEST_NOT_NULL("BeginPlay event node valid", BeginPlayNode);

		UK2Node_ActivateComposableCamera* ActivateNode = NewObject<UK2Node_ActivateComposableCamera>(EventGraph);
		EventGraph->AddNode(ActivateNode, false, false);
		ActivateNode->CreateNewGuid();
		ActivateNode->PostPlacedNewNode();
		ActivateNode->AllocateDefaultPins();

		if (UEdGraphPin* TypePin = ActivateNode->FindPin(TEXT("CameraTypeAsset"), EGPD_Input))
		{
			GetDefault<UEdGraphSchema_K2>()->TrySetDefaultObject(*TypePin, TypeAsset.Get());
		}
		if (UEdGraphPin* CtxPin = ActivateNode->FindPin(TEXT("ContextName"), EGPD_Input))
		{
			CtxPin->DefaultValue = TEXT("Gameplay");
		}
		BeginPlayNode->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(ActivateNode->GetExecPin());

		UEdGraphPin* DynamicVecPin = ActivateNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("SplitOffset")), EGPD_Input);
		UTEST_NOT_NULL("Dynamic Vector3D parameter pin exists", DynamicVecPin);

		GetDefault<UEdGraphSchema_K2>()->SplitPin(DynamicVecPin, /*bNotify=*/false);
		UTEST_EQUAL("Split Vector3D pin created 3 sub-pins", DynamicVecPin->SubPins.Num(), 3);
		DynamicVecPin->SubPins[2]->DefaultValue = TEXT("250.0");

		FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(BP);
		FKismetEditorUtilities::CompileBlueprint(BP, EBlueprintCompileOptions::SkipGarbageCollection);
		UTEST_EQUAL("Blueprint with split dynamic struct pin compiled with 0 errors",
			static_cast<int32>(BP->Status), static_cast<int32>(BS_UpToDate));
	}

	// 2. ED-03: Schema type-safety (Enum mismatch, Object downcast vs upcast, cycle & reroute rules).
	{
		const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(TypeAsset.Get());
		Graph->OwningTypeAsset = TypeAsset.Get();

		auto SpawnTempPinNode = [&](const FEdGraphPinType& OutType, const FEdGraphPinType& InType) -> UEdGraphNode*
		{
			UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph);
			Graph->AddNode(Node, false, false);
			Node->CreateNewGuid();
			Node->CreatePin(EGPD_Output, OutType, TEXT("Out"));
			Node->CreatePin(EGPD_Input, InType, TEXT("In"));
			return Node;
		};

		// (a) Different UEnums must be rejected; identical UEnums allowed.
		FEdGraphPinType EnumTypeA;
		EnumTypeA.PinCategory = UEdGraphSchema_K2::PC_Byte;
		EnumTypeA.PinSubCategoryObject = StaticEnum<EAspectRatioAxisConstraint>();

		FEdGraphPinType EnumTypeB;
		EnumTypeB.PinCategory = UEdGraphSchema_K2::PC_Byte;
		EnumTypeB.PinSubCategoryObject = StaticEnum<ECameraProjectionMode::Type>();

		UEdGraphNode* EnumNode1 = SpawnTempPinNode(EnumTypeA, EnumTypeA);
		UEdGraphNode* EnumNode2 = SpawnTempPinNode(EnumTypeB, EnumTypeB);
		UEdGraphNode* EnumNode3 = SpawnTempPinNode(EnumTypeA, EnumTypeA);

		UTEST_EQUAL("Unrelated UEnum PC_Byte pins disallowed",
			static_cast<int32>(Schema->CanCreateConnection(EnumNode1->FindPin(TEXT("Out")), EnumNode2->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("Matching UEnum PC_Byte pins allowed",
			Schema->CanCreateConnection(EnumNode1->FindPin(TEXT("Out")), EnumNode3->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);

		// (b) Object upcast (APawn* -> AActor*) allowed; unsafe downcast (AActor* -> APawn*) disallowed.
		FEdGraphPinType ActorPinType;
		ActorPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		ActorPinType.PinSubCategoryObject = AActor::StaticClass();

		FEdGraphPinType PawnPinType;
		PawnPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PawnPinType.PinSubCategoryObject = APawn::StaticClass();

		UEdGraphNode* ActorProvider = SpawnTempPinNode(ActorPinType, ActorPinType);
		UEdGraphNode* PawnConsumer = SpawnTempPinNode(PawnPinType, PawnPinType);

		UTEST_EQUAL("Unsafe downcast AActor* -> APawn* disallowed",
			static_cast<int32>(Schema->CanCreateConnection(ActorProvider->FindPin(TEXT("Out")), PawnConsumer->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("Covariant upcast APawn* -> AActor* allowed",
			Schema->CanCreateConnection(PawnConsumer->FindPin(TEXT("Out")), ActorProvider->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);

		// (c) Self-loop via Reroute (Node1.Out -> Knot -> Node1.In) and 2-node cycle (Node1 -> Node3 -> Node1) disallowed.
		UComposableCameraRerouteGraphNode* Knot = NewObject<UComposableCameraRerouteGraphNode>(Graph);
		Graph->AddNode(Knot, false, false);
		Knot->CreateNewGuid();
		Knot->AllocateDefaultPins();

		UTEST_TRUE("Node1.Out -> Knot.In allowed",
			Schema->TryCreateConnection(EnumNode1->FindPin(TEXT("Out")), Knot->GetInputPin()));
		UTEST_EQUAL("Self-loop through Reroute (Knot.Out -> Node1.In) disallowed",
			static_cast<int32>(Schema->CanCreateConnection(Knot->GetOutputPin(), EnumNode1->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		UTEST_TRUE("Knot.Out -> Node3.In allowed",
			Schema->TryCreateConnection(Knot->GetOutputPin(), EnumNode3->FindPin(TEXT("In"))));
		UTEST_EQUAL("2-node cycle (Node3.Out -> Node1.In) disallowed",
			static_cast<int32>(Schema->CanCreateConnection(EnumNode3->FindPin(TEXT("Out")), EnumNode1->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
