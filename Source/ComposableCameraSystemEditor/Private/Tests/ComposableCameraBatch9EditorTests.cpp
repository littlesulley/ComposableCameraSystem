// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "Curves/CurveFloat.h"
#include "Customizations/ComposableCameraInternalVariableCustomization.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DragAndDrop/AssetDragDropOp.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/StaticMesh.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "IDetailTreeNode.h"
#include "Input/DragAndDrop.h"
#include "Input/Events.h"
#include "IPropertyRowGenerator.h"
#include "Layout/Children.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraComputePositionBetweenActorsNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraTwoPointMoveNode.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "StructUtils/PropertyBag.h"
#include "TickableEditorObject.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/SWidget.h"

namespace
{
	template <typename TWidget>
	TSharedPtr<TWidget> FindFirstBatch9WidgetOfType(const TSharedPtr<SWidget>& Root, FName WidgetType)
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
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				Walk(Children->GetChildAt(Index));
			}
		};
		Walk(Root.ToSharedRef());
		return Found;
	}
}

// ============================================================================
// [Cycle-9 P1] Schema blocks Actor <-> Object cross-domain wires and prevents
// fanned-out UComposableCameraRerouteGraphNode knots from bypassing cross-chain,
// covariant PC_Object downcast, and exposed-input connection checks.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9SchemaAndRerouteFanOutTest,
	"ComposableCameraSystem.Batch9.Editor.SchemaBlocksActorToObjectWireAndRerouteFanOutBypasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9SchemaAndRerouteFanOutTest::RunTest(const FString& /*Parameters*/)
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

	auto SpawnTempPinNode = [&](const FEdGraphPinType& OutType, const FEdGraphPinType& InType) -> UEdGraphNode*
	{
		UEdGraphNode* Node = NewObject<UEdGraphNode>(Graph, NAME_None, RF_Transient);
		Graph->AddNode(Node, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		Node->CreateNewGuid();
		Node->CreatePin(EGPD_Output, OutType, TEXT("Out"));
		Node->CreatePin(EGPD_Input, InType, TEXT("In"));
		return Node;
	};

	// ------------------------------------------------------------------------
	// 1. Actor <-> Object domain separation & covariance in ArePinTypesCompatible.
	// ------------------------------------------------------------------------
	FEdGraphPinType ActorPinType;
	ActorPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ActorPinType.PinSubCategoryObject = AActor::StaticClass();

	FEdGraphPinType PawnPinType;
	PawnPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	PawnPinType.PinSubCategoryObject = APawn::StaticClass();

	FEdGraphPinType ObjectPinType;
	ObjectPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ObjectPinType.PinSubCategoryObject = UObject::StaticClass();

	FEdGraphPinType CurvePinType;
	CurvePinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	CurvePinType.PinSubCategoryObject = UCurveFloat::StaticClass();

	{
		UEdGraphNode* ActorNode = SpawnTempPinNode(ActorPinType, ActorPinType);
		UEdGraphNode* PawnNode = SpawnTempPinNode(PawnPinType, PawnPinType);
		UEdGraphNode* ObjectNode = SpawnTempPinNode(ObjectPinType, ObjectPinType);
		UEdGraphNode* CurveNode = SpawnTempPinNode(CurvePinType, CurvePinType);

		UTEST_TRUE("APawn* -> AActor* covariant Actor upcast ALLOWED",
			Schema->CanCreateConnection(PawnNode->FindPin(TEXT("Out")), ActorNode->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_EQUAL("AActor* -> APawn* unsafe Actor downcast REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ActorNode->FindPin(TEXT("Out")), PawnNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("AActor* -> UObject* cross-domain wire REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ActorNode->FindPin(TEXT("Out")), ObjectNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("APawn* -> UObject* cross-domain wire REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(PawnNode->FindPin(TEXT("Out")), ObjectNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("UObject* -> AActor* cross-domain wire REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ObjectNode->FindPin(TEXT("Out")), ActorNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("UCurveFloat* -> UObject* non-Actor covariant upcast ALLOWED",
			Schema->CanCreateConnection(CurveNode->FindPin(TEXT("Out")), ObjectNode->FindPin(TEXT("In"))).Response != CONNECT_RESPONSE_DISALLOW);
		UTEST_EQUAL("UObject* -> UCurveFloat* non-Actor unsafe downcast REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ObjectNode->FindPin(TEXT("Out")), CurveNode->FindPin(TEXT("In"))).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	// ------------------------------------------------------------------------
	// 2. Reroute fan-out cross-chain bypass:
	//    GetVar -> Reroute -> { CameraNodeB, ComputeNodeC }, break GetVar,
	//    then CameraNodeA.Out -> Reroute.In MUST be rejected.
	// ------------------------------------------------------------------------
	{
		FComposableCameraInternalVariable SharedVar;
		SharedVar.VariableGuid = FGuid::NewGuid();
		SharedVar.VariableName = TEXT("SharedFloat");
		SharedVar.VariableType = EComposableCameraPinType::Float;
		TypeAsset->InternalVariables.Add(SharedVar);

		UComposableCameraVariableGraphNode* GetVar =
			NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
		GetVar->CreateNewGuid();
		GetVar->VariableGuid = SharedVar.VariableGuid;
		GetVar->VariableName = SharedVar.VariableName;
		GetVar->bIsSetter = false;
		Graph->AddNode(GetVar, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		GetVar->AllocateDefaultPins();

		UComposableCameraNodeGraphNode* CameraNodeA = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraScalarMathNode::StaticClass(), FVector2D::ZeroVector));
		UComposableCameraNodeGraphNode* CameraNodeB = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(200.0, 0.0)));
		UComposableCameraNodeGraphNode* ComputeNodeC = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraComputePositionBetweenActorsNode::StaticClass(), FVector2D(200.0, 200.0)));
		UComposableCameraNodeGraphNode* ComputeNodeD = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraComputeDistanceToActorNode::StaticClass(), FVector2D(0.0, 200.0)));
		UTEST_NOT_NULL("CameraNodeA created", CameraNodeA);
		UTEST_NOT_NULL("CameraNodeB created", CameraNodeB);
		UTEST_NOT_NULL("ComputeNodeC created", ComputeNodeC);
		UTEST_NOT_NULL("ComputeNodeD created", ComputeNodeD);

		ComputeNodeC->SetPinAsPin(TEXT("Alpha"), true);
		ComputeNodeC->ReconstructPins(/*bPreservePinDefaults=*/true);

		UEdGraphPin* GetVarOut = GetVar->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Output);
		UEdGraphPin* CameraAOut = CameraNodeA->FindPin(TEXT("Result"), EGPD_Output);
		UEdGraphPin* CameraBIn = CameraNodeB->FindPin(TEXT("FieldOfView"), EGPD_Input);
		UEdGraphPin* ComputeCIn = ComputeNodeC->FindPin(TEXT("Alpha"), EGPD_Input);
		UEdGraphPin* ComputeDOut = ComputeNodeD->FindPin(TEXT("Distance"), EGPD_Output);
		UTEST_NOT_NULL("GetVar output pin valid", GetVarOut);
		UTEST_NOT_NULL("CameraNodeA Result output pin valid", CameraAOut);
		UTEST_NOT_NULL("CameraNodeB FieldOfView input pin valid", CameraBIn);
		UTEST_NOT_NULL("ComputeNodeC Alpha input pin valid", ComputeCIn);
		UTEST_NOT_NULL("ComputeNodeD Distance output pin valid", ComputeDOut);

		UComposableCameraRerouteGraphNode* FanOutReroute =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		FanOutReroute->CreateNewGuid();
		Graph->AddNode(FanOutReroute, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		FanOutReroute->AllocateDefaultPins();

		UTEST_TRUE("GetVar -> Reroute allowed", Schema->TryCreateConnection(GetVarOut, FanOutReroute->GetInputPin()));
		UTEST_TRUE("Reroute -> CameraNodeB allowed (first fan-out branch)", Schema->TryCreateConnection(FanOutReroute->GetOutputPin(), CameraBIn));
		UTEST_TRUE("Reroute -> ComputeNodeC allowed (second fan-out branch from GetVar)", Schema->TryCreateConnection(FanOutReroute->GetOutputPin(), ComputeCIn));

		// Even before breaking GetVar, replacing Reroute.In with CameraNodeA.Out must be disallowed.
		UTEST_EQUAL("CameraNodeA.Out -> Reroute.In rejected while fanned out to ComputeNodeC",
			static_cast<int32>(Schema->CanCreateConnection(CameraAOut, FanOutReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		// Break GetVar -> Reroute and re-test both chains against the fanned-out reroute.
		Schema->BreakSinglePinLink(GetVarOut, FanOutReroute->GetInputPin());
		UTEST_EQUAL("CameraNodeA.Out -> Reroute.In REJECTED after breaking GetVar (cross-chain to ComputeNodeC)",
			static_cast<int32>(Schema->CanCreateConnection(CameraAOut, FanOutReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_EQUAL("ComputeNodeD.Out -> Reroute.In REJECTED after breaking GetVar (cross-chain to CameraNodeB)",
			static_cast<int32>(Schema->CanCreateConnection(ComputeDOut, FanOutReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("Reconnecting GetVar.Out -> Reroute.In remains ALLOWED",
			Schema->CanCreateConnection(GetVarOut, FanOutReroute->GetInputPin()).Response != CONNECT_RESPONSE_DISALLOW);

		// Exposed input pin behind a reroute must also be rejected.
		UComposableCameraNodeGraphNode* ExposedCamNode = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraFieldOfViewNode::StaticClass(), FVector2D(400.0, 0.0)));
		UTEST_NOT_NULL("ExposedCamNode created", ExposedCamNode);
		UEdGraphPin* ExposedFovIn = ExposedCamNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
		UTEST_NOT_NULL("ExposedCamNode FieldOfView pin valid", ExposedFovIn);
		ExposedCamNode->ExposePinAsParameter(TEXT("FieldOfView"));
		UTEST_TRUE("ExposedCamNode FieldOfView marked exposed", ExposedCamNode->IsInputPinExposed(TEXT("FieldOfView")));
		// Re-fetch pin after ExposePinAsParameter (which reconstructs pins and marks old pin garbage).
		ExposedFovIn = ExposedCamNode->FindPin(TEXT("FieldOfView"), EGPD_Input);
		UTEST_NOT_NULL("ExposedCamNode FieldOfView pin valid after expose", ExposedFovIn);

		UComposableCameraRerouteGraphNode* ExposedReroute =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		ExposedReroute->CreateNewGuid();
		Graph->AddNode(ExposedReroute, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		ExposedReroute->AllocateDefaultPins();
		ExposedReroute->GetOutputPin()->MakeLinkTo(ExposedFovIn);
		ExposedReroute->PropagatePinType();

		UTEST_EQUAL("Wiring into reroute whose downstream pin is exposed is REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(CameraAOut, ExposedReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
	}

	// ------------------------------------------------------------------------
	// 3. Reroute fan-out covariant PC_Object downcast bypass & most-derived
	//    consumer class resolution in PropagatePinTypeInternal:
	//    PawnProducer -> Reroute -> { ActorConsumer, PawnConsumer }, break PawnProducer,
	//    verify Reroute adopts APawn (most-derived) AND ActorProducer -> Reroute.In REJECTED.
	// ------------------------------------------------------------------------
	{
		UEdGraphNode* PawnProducer = SpawnTempPinNode(PawnPinType, PawnPinType);
		UEdGraphNode* PawnProducer2 = SpawnTempPinNode(PawnPinType, PawnPinType);
		UEdGraphNode* ActorProducer = SpawnTempPinNode(ActorPinType, ActorPinType);
		UEdGraphNode* ActorConsumer = SpawnTempPinNode(ActorPinType, ActorPinType);
		UEdGraphNode* PawnConsumer = SpawnTempPinNode(PawnPinType, PawnPinType);

		UComposableCameraRerouteGraphNode* ObjReroute =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		ObjReroute->CreateNewGuid();
		Graph->AddNode(ObjReroute, /*bUserAction=*/false, /*bSelectNewNode=*/false);
		ObjReroute->AllocateDefaultPins();

		UTEST_TRUE("PawnProducer -> ObjReroute allowed",
			Schema->TryCreateConnection(PawnProducer->FindPin(TEXT("Out")), ObjReroute->GetInputPin()));
		// Deliberately wire ActorConsumer BEFORE PawnConsumer so LinkedTo[0] is the looser base class.
		UTEST_TRUE("ObjReroute -> ActorConsumer allowed",
			Schema->TryCreateConnection(ObjReroute->GetOutputPin(), ActorConsumer->FindPin(TEXT("In"))));
		UTEST_TRUE("ObjReroute -> PawnConsumer allowed",
			Schema->TryCreateConnection(ObjReroute->GetOutputPin(), PawnConsumer->FindPin(TEXT("In"))));

		// Break PawnProducer -> ObjReroute; PropagatePinType must adopt most-derived consumer (APawn).
		Schema->BreakSinglePinLink(PawnProducer->FindPin(TEXT("Out")), ObjReroute->GetInputPin());
		UTEST_EQUAL("ObjReroute InputPin remains PC_Object",
			ObjReroute->GetInputPin()->PinType.PinCategory, UEdGraphSchema_K2::PC_Object);
		UTEST_EQUAL("ObjReroute InputPin adopts most-derived consumer class APawn",
			ObjReroute->GetInputPin()->PinType.PinSubCategoryObject.Get(), static_cast<UObject*>(APawn::StaticClass()));
		UTEST_EQUAL("ObjReroute OutputPin adopts most-derived consumer class APawn",
			ObjReroute->GetOutputPin()->PinType.PinSubCategoryObject.Get(), static_cast<UObject*>(APawn::StaticClass()));

		UTEST_EQUAL("ActorProducer (AActor*) -> ObjReroute.In REJECTED",
			static_cast<int32>(Schema->CanCreateConnection(ActorProducer->FindPin(TEXT("Out")), ObjReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("PawnProducer2 (APawn*) -> ObjReroute.In ALLOWED",
			Schema->CanCreateConnection(PawnProducer2->FindPin(TEXT("Out")), ObjReroute->GetInputPin()).Response != CONNECT_RESPONSE_DISALLOW);

		// Defense in depth: even if ObjReroute's cached pin type were downgraded to AActor*,
		// CanCreateConnection's UpstreamRealPins x DownstreamRealPins check still rejects ActorProducer.
		ObjReroute->GetInputPin()->PinType = ActorPinType;
		ObjReroute->GetOutputPin()->PinType = ActorPinType;
		UTEST_EQUAL("Pairwise downstream pin check still rejects ActorProducer -> ObjReroute.In even if knot pin is AActor*",
			static_cast<int32>(Schema->CanCreateConnection(ActorProducer->FindPin(TEXT("Out")), ObjReroute->GetInputPin()).Response),
			static_cast<int32>(CONNECT_RESPONSE_DISALLOW));

		// Chained reroutes: upstream producer class (APawn*) must win over looser consumer (AActor*)
		// regardless of which knot triggers PropagatePinType().
		UEdGraphNode* ChainPawnProducer = SpawnTempPinNode(PawnPinType, PawnPinType);
		UEdGraphNode* ChainActorConsumer = SpawnTempPinNode(ActorPinType, ActorPinType);
		UComposableCameraRerouteGraphNode* Knot1 =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		UComposableCameraRerouteGraphNode* Knot2 =
			NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
		Knot1->CreateNewGuid();
		Knot2->CreateNewGuid();
		Graph->AddNode(Knot1, false, false);
		Graph->AddNode(Knot2, false, false);
		Knot1->AllocateDefaultPins();
		Knot2->AllocateDefaultPins();

		UTEST_TRUE("ChainPawnProducer -> Knot1 allowed",
			Schema->TryCreateConnection(ChainPawnProducer->FindPin(TEXT("Out")), Knot1->GetInputPin()));
		UTEST_TRUE("Knot1 -> Knot2 allowed",
			Schema->TryCreateConnection(Knot1->GetOutputPin(), Knot2->GetInputPin()));
		UTEST_TRUE("Knot2 -> ChainActorConsumer allowed",
			Schema->TryCreateConnection(Knot2->GetOutputPin(), ChainActorConsumer->FindPin(TEXT("In"))));
		Knot2->PropagatePinType();
		UTEST_EQUAL("Chained Knot2 retains upstream APawn* over looser AActor* consumer",
			Knot2->GetOutputPin()->PinType.PinSubCategoryObject.Get(), static_cast<UObject*>(APawn::StaticClass()));
	}

	return true;
}

// ============================================================================
// [Cycle-9 P1] FComposableCameraInternalVariableCustomization refreshes on
// non-Struct Undo/Redo when VariableType/StructType/EnumType changes AND rejects
// stale pre-refresh widget writes so InitialValueBag is never corrupted.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9InternalVariableUndoRefreshAndStaleWriteTest,
	"ComposableCameraSystem.Batch9.Editor.InternalVariableCustomizationRefreshesOnNonStructUndoAndRejectsStaleWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9InternalVariableUndoRefreshAndStaleWriteTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized() || !GEditor || GEditor->IsTransactionActive())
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

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
	{
		FComposableCameraInternalVariable Var;
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = TEXT("NonStructUndoVar");
		Var.VariableType = EComposableCameraPinType::Float;
		Var.InitialValueBag.AddProperty(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EPropertyBagPropertyType::Float);
		Var.InitialValueBag.SetValueFloat(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			5.0f);
		Asset->InternalVariables.Add(MoveTemp(Var));
	}

	// Record a real transaction changing VariableType from Float -> Bool so Undo restores Float + 5.0f.
	{
		const FScopedTransaction Tx(FText::FromString(TEXT("ChangeInternalVarFloatToBool")));
		Asset->Modify();
		Asset->InternalVariables[0].VariableType = EComposableCameraPinType::Bool;
	}
	UTEST_EQUAL("Precondition: VariableType is Bool before Undo",
		Asset->InternalVariables[0].VariableType, EComposableCameraPinType::Bool);

	int32 CustomizationBuildCount = 0;
	int32 RowsRefreshedCount = 0;
	TWeakPtr<FComposableCameraInternalVariableCustomization> WeakCustom;

	TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Generator->OnRowsRefreshed().AddLambda([&RowsRefreshedCount]()
	{
		++RowsRefreshedCount;
	});
	Generator->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraInternalVariable::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom, &CustomizationBuildCount]() -> TSharedRef<IPropertyTypeCustomization>
		{
			++CustomizationBuildCount;
			TSharedRef<FComposableCameraInternalVariableCustomization> Instance =
				MakeShared<FComposableCameraInternalVariableCustomization>();
			WeakCustom = Instance;
			return Instance;
		}));

	Generator->SetObjects({ Asset.Get() });

	auto CaptureInitialValueRow = [&](TSharedPtr<SWidget>& OutValueWidget, TSharedPtr<SCheckBox>& OutBoolCheckBox)
	{
		OutValueWidget.Reset();
		OutBoolCheckBox.Reset();
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			TArray<FString> Filters;
			Node->GetFilterStrings(Filters);
			if (Filters.Contains(TEXT("Initial Value")))
			{
				const FNodeWidgets Widgets = Node->CreateNodeWidgets();
				OutValueWidget = Widgets.ValueWidget;
				OutBoolCheckBox = FindFirstBatch9WidgetOfType<SCheckBox>(Widgets.ValueWidget, FName(TEXT("SCheckBox")));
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
	};

	TSharedPtr<SWidget> InitialBoolValueWidget;
	TSharedPtr<SCheckBox> StaleBoolCheckBox;
	CaptureInitialValueRow(InitialBoolValueWidget, StaleBoolCheckBox);

	UTEST_TRUE("InternalVariable customization instantiated for Bool variable", WeakCustom.IsValid());
	UTEST_FALSE("Precondition: non-Struct variable has null StructDefaultValueScope",
		WeakCustom.Pin()->GetStructDefaultValueScopeForTesting().IsValid());
	UTEST_TRUE("Precondition: Bool customization built an SCheckBox widget", StaleBoolCheckBox.IsValid());

	// Control: broadcasting PostUndoRedo when VariableType/StructType/EnumType did NOT change must not trigger RequestForceRefresh() / customization rebuild.
	const int32 BuildCountBeforeNoOp = CustomizationBuildCount;
	FEditorDelegates::PostUndoRedo.Broadcast();
	FTickableEditorObject::TickObjects(0.016f);
	UTEST_EQUAL("No-op PostUndoRedo without type change does not rebuild customization", CustomizationBuildCount, BuildCountBeforeNoOp);
	UTEST_TRUE("No-op PostUndoRedo keeps existing customization instance alive", WeakCustom.IsValid());

	// Undo Float -> Bool transaction: reverts VariableType to Float (InitialValueBag = Float 5.0f) and fires PostUndoRedo.
	const int32 RowsRefreshedBeforeUndo = RowsRefreshedCount;
	const int32 BuildCountBeforeUndo = CustomizationBuildCount;
	UTEST_TRUE("Undo reverts VariableType back to Float", GEditor->UndoTransaction());
	UTEST_EQUAL("VariableType restored to Float after Undo",
		Asset->InternalVariables[0].VariableType, EComposableCameraPinType::Float);

	// BEFORE ticking the deferred refresh, invoke the stale pre-undo Bool checkbox while handles are still live:
	// SetValueString must detect Var->VariableType != PinType and reject the write without corrupting InitialValueBag.
	StaleBoolCheckBox->ToggleCheckedState();
	{
		const FPropertyBagPropertyDesc* DescAfterStaleWrite =
			Asset->InternalVariables[0].InitialValueBag.FindPropertyDescByName(FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_NOT_NULL("InitialValueBag still has InitialValue descriptor after stale Bool write", DescAfterStaleWrite);
		UTEST_EQUAL("Stale Bool widget write did NOT corrupt InitialValueBag type away from Float",
			static_cast<int32>(DescAfterStaleWrite->ValueType), static_cast<int32>(EPropertyBagPropertyType::Float));
		const TValueOrError<float, EPropertyBagResult> FloatRes =
			Asset->InternalVariables[0].InitialValueBag.GetValueFloat(FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_TRUE("InitialValueBag Float value readable after rejected stale Bool write", FloatRes.HasValue());
		UTEST_TRUE("InitialValueBag preserved seeded 5.0f after rejected stale Bool write",
			FMath::IsNearlyEqual(FloatRes.GetValue(), 5.0f, 1e-4f));
		UTEST_TRUE("Legacy InitialValueString stayed empty after rejected stale Bool write",
			Asset->InternalVariables[0].InitialValueString.IsEmpty());
	}

	// Tick deferred refresh queued by HandlePostUndoRedo -> RequestForceRefresh.
	FTickableEditorObject::TickObjects(0.016f);
	UTEST_TRUE("PostUndoRedo on non-Struct VariableType change triggered RequestForceRefresh",
		RowsRefreshedCount > RowsRefreshedBeforeUndo);

	TSharedPtr<SWidget> RefreshedValueWidget;
	TSharedPtr<SCheckBox> RefreshedBoolCheckBox;
	CaptureInitialValueRow(RefreshedValueWidget, RefreshedBoolCheckBox);
	UTEST_TRUE("PostUndoRedo on non-Struct VariableType change rebuilt customization",
		CustomizationBuildCount > BuildCountBeforeUndo);
	UTEST_TRUE("Refreshed Initial Value row rebuilt value widget", RefreshedValueWidget.IsValid());
	UTEST_FALSE("Refreshed Initial Value row is no longer an SCheckBox after reverting to Float",
		RefreshedBoolCheckBox.IsValid());

	// Re-invoking the retained pre-refresh checkbox after refresh (stale handles) must also be a safe no-op.
	StaleBoolCheckBox->ToggleCheckedState();
	{
		const TValueOrError<float, EPropertyBagResult> FloatRes =
			Asset->InternalVariables[0].InitialValueBag.GetValueFloat(FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_TRUE("Post-refresh stale checkbox click preserves Float 5.0f cleanly",
			FloatRes.HasValue() && FMath::IsNearlyEqual(FloatRes.GetValue(), 5.0f, 1e-4f));
	}

	Generator.Reset();
	return true;
}

// ============================================================================
// [Cycle-9 P1] FComposableCameraParameterTableRowCustomization Mesh Layer
// Object/Actor override rebuilds stale PropertyBag descriptor when ValueTypeObject,
// ContainerTypes, or CachedProperty does not match LiveAllowedClass, and only
// removes fallback Values[ParameterName] when SetValueObject succeeds.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9ParameterTableRowObjectOverrideDescriptorTest,
	"ComposableCameraSystem.Batch9.Editor.ParameterTableRowObjectOverrideRebuildsBagDescriptorOnClassChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9ParameterTableRowObjectOverrideDescriptorTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized())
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

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// Build a CameraType asset with exposed Object parameter TargetObj backed by UComposableCameraTwoPointMoveNode::Curve (UCurveFloat*).
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UComposableCameraTwoPointMoveNode* MoveTemplate =
		NewObject<UComposableCameraTwoPointMoveNode>(TypeAsset.Get(), NAME_None, RF_Transient);
	TypeAsset->NodeTemplates.Add(MoveTemplate);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);

	FComposableCameraExposedParameter TargetObjParam;
	TargetObjParam.ParameterName = TEXT("TargetObj");
	TargetObjParam.DisplayName = FText::FromString(TEXT("Target Obj"));
	TargetObjParam.PinType = EComposableCameraPinType::Object;
	TargetObjParam.TargetNodeIndex = 0;
	TargetObjParam.TargetPinName = TEXT("Curve");
	TypeAsset->ExposedParameters.Add(MoveTemp(TargetObjParam));

	auto RunObjectOverrideDropCheck = [&](UComposableCameraMeshLayerSelection* LayerSelection, UCurveFloat* PickedCurve, const TCHAR* PhaseLabel) -> bool
	{
		TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Generator->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
		Generator->SetObjects({ LayerSelection });

		TSharedPtr<SWidget> EntryBox;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!EntryBox.IsValid())
			{
				TArray<FString> Filters;
				Node->GetFilterStrings(Filters);
				if (Filters.Contains(TEXT("Target Obj")))
				{
					const FNodeWidgets Widgets = Node->CreateNodeWidgets();
					EntryBox = FindFirstBatch9WidgetOfType<SWidget>(Widgets.ValueWidget, FName(TEXT("SObjectPropertyEntryBox")));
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

		UTEST_TRUE(FString::Printf(TEXT("[%s] Target Obj row built SObjectPropertyEntryBox"), PhaseLabel), EntryBox.IsValid());
		TSharedPtr<SWidget> DropTarget = FindFirstBatch9WidgetOfType<SWidget>(EntryBox, FName(TEXT("SAssetDropTarget")));
		UTEST_TRUE(FString::Printf(TEXT("[%s] SObjectPropertyEntryBox contains SAssetDropTarget"), PhaseLabel), DropTarget.IsValid());

		const FAssetData CurveAssetData(PickedCurve);
		UTEST_EQUAL(FString::Printf(TEXT("[%s] FAssetData resolves transient PickedCurve"), PhaseLabel),
			CurveAssetData.GetAsset(), static_cast<UObject*>(PickedCurve));

		const FDragDropEvent DropEvent(FPointerEvent(), FAssetDragDropOp::New(CurveAssetData));
		DropTarget->OnDragEnter(FGeometry(), DropEvent);
		const FReply DragOverReply = DropTarget->OnDragOver(FGeometry(), DropEvent);
		UTEST_TRUE(FString::Printf(TEXT("[%s] SAssetDropTarget accepts UCurveFloat drag-over"), PhaseLabel), DragOverReply.IsEventHandled());
		const FReply DropReply = DropTarget->OnDrop(FGeometry(), DropEvent);
		UTEST_TRUE(FString::Printf(TEXT("[%s] SAssetDropTarget handles UCurveFloat drop"), PhaseLabel), DropReply.IsEventHandled());

		const FComposableCameraExposedParameterValues& Overrides = LayerSelection->Layer.ParameterOverrides;
		const FPropertyBagPropertyDesc* UpdatedDesc =
			Overrides.PropertyBag.FindPropertyDescByName(TEXT("TargetObj"));
		UTEST_NOT_NULL(FString::Printf(TEXT("[%s] PropertyBag contains TargetObj descriptor"), PhaseLabel), UpdatedDesc);
		UTEST_EQUAL(FString::Printf(TEXT("[%s] Descriptor ValueType is Object"), PhaseLabel),
			static_cast<int32>(UpdatedDesc->ValueType), static_cast<int32>(EPropertyBagPropertyType::Object));
		UTEST_EQUAL(FString::Printf(TEXT("[%s] Descriptor ContainerTypes is scalar (Num == 0)"), PhaseLabel),
			static_cast<int32>(UpdatedDesc->ContainerTypes.Num()), 0);
		UTEST_EQUAL(FString::Printf(TEXT("[%s] Descriptor ValueTypeObject rebuilt to UCurveFloat"), PhaseLabel),
			UpdatedDesc->ValueTypeObject.Get(), static_cast<const UObject*>(UCurveFloat::StaticClass()));
		UTEST_NOT_NULL(FString::Printf(TEXT("[%s] Descriptor CachedProperty is non-null"), PhaseLabel),
			UpdatedDesc->CachedProperty);

		const TValueOrError<UObject*, EPropertyBagResult> StoredObj =
			Overrides.PropertyBag.GetValueObject(TEXT("TargetObj"));
		UTEST_TRUE(FString::Printf(TEXT("[%s] SetValueObject succeeded and GetValueObject has value"), PhaseLabel),
			StoredObj.HasValue());
		UTEST_EQUAL(FString::Printf(TEXT("[%s] GetValueObject returns picked UCurveFloat"), PhaseLabel),
			StoredObj.GetValue(), static_cast<UObject*>(PickedCurve));
		UTEST_FALSE(FString::Printf(TEXT("[%s] Fallback Values['TargetObj'] removed after successful bag write"), PhaseLabel),
			Overrides.Values.Contains(TEXT("TargetObj")));

		Generator.Reset();
		return true;
	};

	// Phase 1: Stale Object class mismatch (UStaticMesh -> UCurveFloat) on Mesh Layer ParameterOverrides.
	{
		TStrongObjectPtr<UCurveFloat> PickedCurve(
			NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient));
		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = TypeAsset.Get();

		TStrongObjectPtr<UComposableCameraMeshLayerSelection> Selection(
			NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional));
		Selection->Layer.Profile = Profile.Get();
		Selection->Layer.ParameterOverrides.PropertyBag.AddProperty(
			TEXT("TargetObj"), EPropertyBagPropertyType::Object, UStaticMesh::StaticClass(), /*bOverwrite=*/true);
		Selection->Layer.ParameterOverrides.Values.Add(TEXT("TargetObj"), TEXT("/Engine/BasicShapes/Cube.Cube"));

		const FPropertyBagPropertyDesc* SeedDesc =
			Selection->Layer.ParameterOverrides.PropertyBag.FindPropertyDescByName(TEXT("TargetObj"));
		UTEST_NOT_NULL("Phase 1 precondition: stale UStaticMesh descriptor seeded", SeedDesc);
		UTEST_EQUAL("Phase 1 precondition: stale descriptor class is UStaticMesh",
			SeedDesc->ValueTypeObject.Get(), static_cast<const UObject*>(UStaticMesh::StaticClass()));

		if (!RunObjectOverrideDropCheck(Selection.Get(), PickedCurve.Get(), TEXT("ClassChange")))
		{
			return false;
		}
	}

	// Phase 2: Stale container descriptor (Array<UCurveFloat*> -> scalar UCurveFloat*) on Mesh Layer ParameterOverrides.
	{
		TStrongObjectPtr<UCurveFloat> PickedCurve2(
			NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient));
		TStrongObjectPtr<UComposableCameraMeshProfile> Profile2(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile2->Type = EComposableCameraMeshProfileType::CameraType;
		Profile2->Camera.CameraType = TypeAsset.Get();

		TStrongObjectPtr<UComposableCameraMeshLayerSelection> Selection2(
			NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional));
		Selection2->Layer.Profile = Profile2.Get();
		Selection2->Layer.ParameterOverrides.PropertyBag.AddContainerProperty(
			TEXT("TargetObj"), EPropertyBagContainerType::Array, EPropertyBagPropertyType::Object, UCurveFloat::StaticClass(), /*bOverwrite=*/true);
		Selection2->Layer.ParameterOverrides.Values.Add(TEXT("TargetObj"), TEXT("LegacyArrayFallback"));

		const FPropertyBagPropertyDesc* SeedArrayDesc =
			Selection2->Layer.ParameterOverrides.PropertyBag.FindPropertyDescByName(TEXT("TargetObj"));
		UTEST_NOT_NULL("Phase 2 precondition: stale Array descriptor seeded", SeedArrayDesc);
		UTEST_TRUE("Phase 2 precondition: stale descriptor has ContainerTypes.Num() > 0",
			SeedArrayDesc->ContainerTypes.Num() > 0);

		if (!RunObjectOverrideDropCheck(Selection2.Get(), PickedCurve2.Get(), TEXT("ContainerToScalar")))
		{
			return false;
		}
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
