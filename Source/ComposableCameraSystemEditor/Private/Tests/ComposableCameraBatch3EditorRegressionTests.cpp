// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Actions/ComposableCameraMoveToAction.h"
#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "Factories/ComposableCameraMeshProfileFactory.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "K2Node_ActivateComposableCamera.h"
#include "K2Node_ActivateComposableCameraFromDataTable.h"
#include "K2Node_AddCameraAction.h"
#include "K2Node_Event.h"
#include "K2Node_PlayCutsceneSequence.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h"
#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerEditPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerShapes.h"
#include "MeshCamera/ComposableCameraMeshLayerStrokeCoverage.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Tests/ComposableCameraMeshLayerTestHarness.h"
#include "Misc/AutomationTest.h"
#include "Misc/DefaultValueHelper.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Nodes/ComposableCameraBlueprintCameraNode.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/StrongObjectPtr.h"

// ============================================================================
// Batch 3 Editor UX & Polish Regression Suite:
// - UComposableCameraMeshProfileFactory asset creation
// - Schema drag-off-pin auto-connection for newly spawned Camera/Compute nodes
// - Actionable Float <-> Double conversion diagnostic message
// - K2Node CanJumpToDefinition() & DataTable live OnDataTableChanged refresh
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3EditorUXRegressionTest,
	"ComposableCameraSystem.Batch3.Editor.FactorySchemaAutoWireAndK2LiveRefresh",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3EditorUXRegressionTest::RunTest(const FString& Parameters)
{
	// 1. UComposableCameraMeshProfileFactory creates valid UComposableCameraMeshProfile assets.
	{
		TStrongObjectPtr<UComposableCameraMeshProfileFactory> Factory(NewObject<UComposableCameraMeshProfileFactory>());
		UTEST_TRUE("MeshProfileFactory should show in New menu", Factory->ShouldShowInNewMenu());
		UObject* Created = Factory->FactoryCreateNew(
			UComposableCameraMeshProfile::StaticClass(),
			GetTransientPackage(),
			TEXT("TestMeshProfileAsset"),
			RF_Transient,
			nullptr,
			GWarn);
		UTEST_NOT_NULL("MeshProfileFactory created UComposableCameraMeshProfile", Cast<UComposableCameraMeshProfile>(Created));
	}

	// 2. Schema Float <-> Double diagnostic message + drag-from-pin NewNode auto-wire.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(TypeAsset.Get());
		Graph->OwningTypeAsset = TypeAsset.Get();
		Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		TypeAsset->EditorGraph = Graph;

		const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
		Schema->CreateDefaultNodesForGraph(*Graph);

		UComposableCameraStartGraphNode* StartNode = nullptr;
		for (UEdGraphNode* Node : Graph->Nodes)
		{
			StartNode = Cast<UComposableCameraStartGraphNode>(Node);
			if (StartNode) break;
		}
		UTEST_NOT_NULL("Start sentinel exists", StartNode);
		UEdGraphPin* StartExecOut = StartNode->FindPin(TEXT("ExecOut"), EGPD_Output);
		UTEST_NOT_NULL("Start ExecOut pin exists", StartExecOut);

		// Simulate dragging off Start.ExecOut onto empty canvas and picking CompareNode via schema context action!
		FGraphContextMenuBuilder MenuBuilder(Graph);
		Schema->GetGraphContextActions(MenuBuilder);
		TSharedPtr<FEdGraphSchemaAction> FoundCompareAction;
		for (int32 i = 0; i < MenuBuilder.GetNumActions(); ++i)
		{
			TSharedPtr<FEdGraphSchemaAction> Act = MenuBuilder.GetSchemaAction(i);
			if (Act.IsValid() && Act->GetMenuDescription().ToString().Contains(TEXT("Math: Compare")))
			{
				FoundCompareAction = Act;
				break;
			}
		}
		UTEST_TRUE("Math: Compare appears in Camera Nodes palette", FoundCompareAction.IsValid());

		UEdGraphNode* SpawnedCompare = FoundCompareAction->PerformAction(Graph, StartExecOut, FVector2f(250.0f, 0.0f), false);
		UTEST_NOT_NULL("Math: Compare spawned via PerformAction", SpawnedCompare);
		UTEST_TRUE("Dragging from Start.ExecOut auto-wired into SpawnedCompare.ExecIn",
			StartExecOut->LinkedTo.Num() == 1 && StartExecOut->LinkedTo[0]->GetOwningNode() == SpawnedCompare);

		// Verify Float <-> Double diagnostic mentions explicit conversion nodes.
		UComposableCameraNodeGraphNode* ClampNode = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraClampNode::StaticClass(), FVector2D(400.0, 0.0)));
		UComposableCameraNodeGraphNode* DoubleInNode = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraDoubleToFloatNode::StaticClass(), FVector2D(600.0, 0.0)));
		UTEST_NOT_NULL("ClampNode added", ClampNode);
		UTEST_NOT_NULL("DoubleInNode added", DoubleInNode);

		const FPinConnectionResponse FloatToDoubleResp = Schema->CanCreateConnection(
			ClampNode->FindPin(TEXT("Result"), EGPD_Output),
			DoubleInNode->FindPin(TEXT("Value"), EGPD_Input));
		UTEST_EQUAL("Float -> Double direct wire still disallowed",
			static_cast<int32>(FloatToDoubleResp.Response), static_cast<int32>(CONNECT_RESPONSE_DISALLOW));
		UTEST_TRUE("Float -> Double disallow message guides user to Math conversion node",
			FloatToDoubleResp.Message.ToString().Contains(TEXT("Float To Double")));
	}

	// 3. K2Node CanJumpToDefinition() & DataTable live OnDataTableChanged refresh.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamType1(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* FOV1 = NewObject<UComposableCameraFieldOfViewNode>(CamType1.Get());
		CamType1->NodeTemplates.Add(FOV1);
		CamType1->ExecutionOrder.Add(0);
		FComposableCameraExposedParameter& ReqParam1 = CamType1->ExposedParameters.AddDefaulted_GetRef();
		ReqParam1.ParameterName = TEXT("FirstAssetFOV");
		ReqParam1.PinType = EComposableCameraPinType::Float;
		ReqParam1.TargetNodeIndex = 0;
		ReqParam1.TargetPinName = TEXT("FieldOfView");
		ReqParam1.bRequired = true;
		CamType1->Build(false);

		TStrongObjectPtr<UComposableCameraTypeAsset> CamType2(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* FOV2 = NewObject<UComposableCameraFieldOfViewNode>(CamType2.Get());
		CamType2->NodeTemplates.Add(FOV2);
		CamType2->ExecutionOrder.Add(0);
		FComposableCameraExposedParameter& ReqParam2 = CamType2->ExposedParameters.AddDefaulted_GetRef();
		ReqParam2.ParameterName = TEXT("SwappedAssetFOV");
		ReqParam2.PinType = EComposableCameraPinType::Float;
		ReqParam2.TargetNodeIndex = 0;
		ReqParam2.TargetPinName = TEXT("FieldOfView");
		ReqParam2.bRequired = true;
		CamType2->Build(false);

		TStrongObjectPtr<UDataTable> Table(NewObject<UDataTable>(GetTransientPackage()));
		Table->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
		FComposableCameraParameterTableRow Row;
		Row.CameraType = CamType1.Get();
		Table->AddRow(TEXT("MainCam"), Row);

		UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			GetTransientPackage(),
			FName(TEXT("BP_CCSBatch3K2LiveRefreshTest")),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		UTEST_NOT_NULL("Test Blueprint created", BP);
		UEdGraph* EventGraph = BP->UbergraphPages[0];

		UK2Node_ActivateComposableCameraFromDataTable* DTNode = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(EventGraph);
		EventGraph->AddNode(DTNode, false, false);
		DTNode->PostPlacedNewNode();
		DTNode->AllocateDefaultPins();

		UEdGraphPin* TablePin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName);
		UEdGraphPin* RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
		TablePin->DefaultObject = Table.Get();
		DTNode->PinDefaultValueChanged(TablePin);
		RowPin->DefaultValue = TEXT("MainCam");
		DTNode->PinDefaultValueChanged(RowPin);

		UTEST_TRUE("K2 DataTable node supports JumpToDefinition when bound", DTNode->CanJumpToDefinition());
		UTEST_TRUE("K2 DataTable node created FirstAssetFOV required pin",
			DTNode->GetDynamicParameterPinNames().Contains(TEXT("FirstAssetFOV")));

		// Mutate the DataTable row's CameraType to CamType2 and broadcast OnDataTableChanged -> K2 node live-refreshes!
		if (FComposableCameraParameterTableRow* MutableRow = Table->FindRow<FComposableCameraParameterTableRow>(TEXT("MainCam"), TEXT("Batch3Test")))
		{
			MutableRow->CameraType = CamType2.Get();
		}
		Table->HandleDataTableChanged(TEXT("MainCam"));

		UTEST_FALSE("Old FirstAssetFOV pin removed on live DataTable edit",
			DTNode->GetDynamicParameterPinNames().Contains(TEXT("FirstAssetFOV")));
		UTEST_TRUE("New SwappedAssetFOV pin created on live DataTable edit",
			DTNode->GetDynamicParameterPinNames().Contains(TEXT("SwappedAssetFOV")));
	}

	// 4. Compact binary FComposableCameraMeshSurfaceEditorPreview serialization + Mesh Layer Probe diagnostic evaluation.
	{
		FComposableCameraMeshSurfaceEditorPreview SrcPreview;
		SrcPreview.Version = 2;
		SrcPreview.CellSize = 25.0;
		SrcPreview.Bounds = FBox2D(FVector2D(-500.0, -500.0), FVector2D(500.0, 500.0));
		const FGuid SharedLayerA = FGuid::NewGuid();
		const FGuid SharedLayerB = FGuid::NewGuid();
		for (int32 i = 0; i < 64; ++i)
		{
			FComposableCameraMeshPreviewCell& Cell = SrcPreview.Cells.AddDefaulted_GetRef();
			Cell.LayerId = (i % 2 == 0) ? SharedLayerA : SharedLayerB;
			Cell.Position = FVector(i * 12.3456789, -i * 3.25, 100.125);
			Cell.Normal = FVector(0.0, 0.0, 1.0);
			Cell.bFullCoverage = (i != 0);
		}
		FComposableCameraMeshPreviewPatch& Patch = SrcPreview.Cells[0].Patches.AddDefaulted_GetRef();
		Patch.LayerId = SharedLayerA;
		Patch.Normal = FVector(0.0, 0.0, 1.0);
		Patch.Vertices = { FVector(0.0, 0.0, 10.0), FVector(100.0, 0.0, 10.0), FVector(0.0, 100.0, 10.0) };

		TArray<uint8> Bytes;
		{
			FMemoryWriter RawWriter(Bytes, true);
			FObjectAndNameAsStringProxyArchive Writer(RawWriter, false);
			FComposableCameraMeshSurfaceEditorPreview::StaticStruct()->SerializeItem(Writer, &SrcPreview, nullptr);
		}
		// 64 cells with FPropertyTag tagged serialization would exceed ~15 KB; compact binary format stays < 4.5 KB!
		UTEST_TRUE("Compact binary preview serialization strips tagged property overhead (< 4500 B for 64 cells)",
			Bytes.Num() > 0 && Bytes.Num() < 4500);

		FComposableCameraMeshSurfaceEditorPreview DstPreview;
		{
			FMemoryReader RawReader(Bytes, true);
			FObjectAndNameAsStringProxyArchive Reader(RawReader, false);
			FComposableCameraMeshSurfaceEditorPreview::StaticStruct()->SerializeItem(Reader, &DstPreview, nullptr);
		}
		UTEST_EQUAL("Version round-tripped", DstPreview.Version, SrcPreview.Version);
		UTEST_EQUAL("Cells count round-tripped", DstPreview.Cells.Num(), 64);
		UTEST_EQUAL("Exact 64-bit FVector Position preserved", DstPreview.Cells[37].Position, SrcPreview.Cells[37].Position);
		UTEST_EQUAL("LayerPalette GUID deduplication preserved LayerIds", DstPreview.Cells[37].LayerId, SharedLayerB);
		UTEST_EQUAL("Preview Patches round-tripped", DstPreview.Cells[0].Patches.Num(), 1);
		UTEST_EQUAL("Exact Patch Vertices preserved", DstPreview.Cells[0].Patches[0].Vertices[1], SrcPreview.Cells[0].Patches[0].Vertices[1]);

		// Probe diagnostic evaluation on working Mesh Layer document: active match + height-tolerance miss!
		FTestableMeshLayerEdMode EdMode;
		EdMode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage());
		UComposableCameraMeshLayerToolSettings* Settings = EdMode.GetSettings();
		UTEST_NOT_NULL("EdMode Settings initialized", Settings);
		Settings->DocumentRevision = FGuid::NewGuid();

		FComposableCameraMeshLayerDefinition TopMatchLayer;
		TopMatchLayer.LayerId = FGuid::NewGuid();
		TopMatchLayer.Name = TEXT("ActiveBridge");
		TopMatchLayer.bEnabled = true;

		FComposableCameraMeshLayerDefinition FarBelowLayer;
		FarBelowLayer.LayerId = FGuid::NewGuid();
		FarBelowLayer.Name = TEXT("FarBasement");
		FarBelowLayer.bEnabled = true;

		Settings->Layers = { TopMatchLayer, FarBelowLayer };
		Settings->WorkingData.Vertices = {
			FVector3f(-100.f, -100.f, 100.f), FVector3f(100.f, -100.f, 100.f), FVector3f(-100.f, 100.f, 100.f),
			FVector3f(-100.f, -100.f, 0.f),   FVector3f(100.f, -100.f, 0.f),   FVector3f(-100.f, 100.f, 0.f)
		};
		Settings->WorkingData.Indices = { 0, 1, 2, 3, 4, 5 };
		Settings->WorkingData.TriangleLayerIds = { TopMatchLayer.LayerId, FarBelowLayer.LayerId };

		FHitResult ProbeHit;
		ProbeHit.bBlockingHit = true;
		ProbeHit.ImpactPoint = FVector(-25.0, -25.0, 101.0);
		ProbeHit.ImpactNormal = FVector::UpVector;

		FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult ProbeRes;
		EdMode.EvaluateProbeAtWorldHit(ProbeHit, /*SurfaceTolerance=*/15.0, ProbeRes);
		UTEST_TRUE("Probe ground hit recorded", ProbeRes.bHasGroundHit);
		UTEST_EQUAL("Probe matched 1 active layer within 15 cm tolerance", ProbeRes.MatchedLayers.Num(), 1);
		UTEST_EQUAL("Matched layer is ActiveBridge", ProbeRes.MatchedLayers[0].LayerName, FName(TEXT("ActiveBridge")));

		// Now probe at Z=150 (both layers outside 15 cm tolerance) -> nearest rejected layer is ActiveBridge at Z=100!
		ProbeHit.ImpactPoint = FVector(-25.0, -25.0, 150.0);
		FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult MissRes;
		EdMode.EvaluateProbeAtWorldHit(ProbeHit, /*SurfaceTolerance=*/15.0, MissRes);
		UTEST_EQUAL("Probe at Z=150 matched 0 layers", MissRes.MatchedLayers.Num(), 0);
		UTEST_EQUAL("Probe identified ActiveBridge as nearest height-rejected layer", MissRes.NearestRejectedLayerName, FName(TEXT("ActiveBridge")));
		UTEST_TRUE("Probe recorded exact 50 cm height delta", FMath::IsNearlyEqual(MissRes.NearestRejectedDistance, 50.0, 0.1));
	}

	// 5. Graph data-pin drag filtering, PromotePinToVariable, RenameExposedPinParameter & K2 PlayCutsceneSequence OnCancelled pin.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(TypeAsset.Get());
		Graph->OwningTypeAsset = TypeAsset.Get();
		Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
		TypeAsset->EditorGraph = Graph;

		const UComposableCameraNodeGraphSchema* Schema = GetDefault<UComposableCameraNodeGraphSchema>();
		Schema->CreateDefaultNodesForGraph(*Graph);

		UComposableCameraNodeGraphNode* ClampGraphNode = Cast<UComposableCameraNodeGraphNode>(
			UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraClampNode::StaticClass(), FVector2D(100.0, 0.0)));
		UTEST_NOT_NULL("ClampGraphNode created", ClampGraphNode);
		UEdGraphPin* FloatResultPin = ClampGraphNode->FindPin(TEXT("Result"), EGPD_Output);
		UTEST_NOT_NULL("Clamp Float Result pin exists", FloatResultPin);

		// Dragging from a Float output pin filters out incompatible nodes (e.g. BreakVector expects Vector3D input, while FloatToDouble accepts Float input)!
		FGraphContextMenuBuilder FilteredBuilder(Graph);
		FilteredBuilder.FromPin = FloatResultPin;
		Schema->GetGraphContextActions(FilteredBuilder);
		bool bHasFloatToDouble = false;
		bool bHasBreakVector = false;
		for (int32 i = 0; i < FilteredBuilder.GetNumActions(); ++i)
		{
			if (TSharedPtr<FEdGraphSchemaAction> Act = FilteredBuilder.GetSchemaAction(i))
			{
				const FString Desc = Act->GetMenuDescription().ToString();
				if (Desc.Contains(TEXT("Float To Double"))) { bHasFloatToDouble = true; }
				if (Desc.Contains(TEXT("Break Vector")))    { bHasBreakVector = true; }
			}
		}
		UTEST_TRUE("Data-pin drag from Float output includes compatible 'Math: Float To Double'", bHasFloatToDouble);
		UTEST_FALSE("Data-pin drag from Float output filters out incompatible 'Math: Break Vector'", bHasBreakVector);

		// Promote Clamp.Minimum input pin to an Exposed Variable -> creates variable + spawns wired Get variable node!
		UEdGraphPin* MinPin = ClampGraphNode->FindPin(TEXT("Minimum"), EGPD_Input);
		UTEST_NOT_NULL("Clamp Minimum input pin exists", MinPin);
		MinPin->DefaultValue = TEXT("3.5");
		UComposableCameraVariableGraphNode* SpawnedGetVar = UComposableCameraNodeGraphSchema::PromotePinToVariable(
			ClampGraphNode, TEXT("Minimum"), EGPD_Input, /*bExposedVariable=*/true);
		UTEST_NOT_NULL("PromotePinToVariable spawned Get variable node", SpawnedGetVar);
		UTEST_FALSE("Input pin promotion creates Get variable node (bIsSetter == false)", SpawnedGetVar->bIsSetter);
		UTEST_EQUAL("TypeAsset gained 1 ExposedVariable", TypeAsset->ExposedVariables.Num(), 1);
		UTEST_TRUE("Promoted variable wired directly into Clamp.Minimum",
			MinPin->LinkedTo.Num() == 1 && MinPin->LinkedTo[0]->GetOwningNode() == SpawnedGetVar);

		// Expose Clamp.Maximum as parameter and rename it in-place without unexposing!
		ClampGraphNode->ExposePinAsParameter(TEXT("Maximum"));
		UTEST_TRUE("Clamp.Maximum exposed", ClampGraphNode->IsInputPinExposed(TEXT("Maximum")));
		const FName AssignedParamName = ClampGraphNode->RenameExposedPinParameter(TEXT("Maximum"), TEXT("MaxZoomClamp"));
		UTEST_EQUAL("RenameExposedPinParameter assigned MaxZoomClamp", AssignedParamName, FName(TEXT("MaxZoomClamp")));
		UTEST_EQUAL("GetExposedPinParameterName reflects renamed parameter",
			ClampGraphNode->GetExposedPinParameterName(TEXT("Maximum")), FName(TEXT("MaxZoomClamp")));

		// K2Node_PlayCutsceneSequence allocates both OnFinished and OnCancelled exec output pins.
		UBlueprint* BP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			GetTransientPackage(),
			FName(TEXT("BP_CCSBatch3CutsceneK2PinTest")),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		UTEST_NOT_NULL("Cutscene K2 test BP created", BP);
		UK2Node_PlayCutsceneSequence* CutsceneK2 = NewObject<UK2Node_PlayCutsceneSequence>(BP->UbergraphPages[0]);
		BP->UbergraphPages[0]->AddNode(CutsceneK2, false, false);
		CutsceneK2->AllocateDefaultPins();
		UTEST_NOT_NULL("K2 PlayCutsceneSequence allocates OnFinished pin",
			CutsceneK2->FindPin(UK2Node_PlayCutsceneSequence::PN_OnFinished, EGPD_Output));
		UTEST_NOT_NULL("K2 PlayCutsceneSequence allocates OnCancelled pin",
			CutsceneK2->FindPin(UK2Node_PlayCutsceneSequence::PN_OnCancelled, EGPD_Output));
	}

	// 6. ML-E4: ReplayAndPruneShapeErasures prunes both superseded inner erasures and out-of-bounds erasures on shape resize.
	{
		using namespace UE::ComposableCamera::MeshEditor;

		FComposableCameraMeshAuthoredShape Shape;
		Shape.ShapeId = FGuid::NewGuid();
		Shape.LayerId = FGuid::NewGuid();
		Shape.Type = EComposableCameraMeshShapeType::Rectangle;
		Shape.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(120.0, 120.0) };

		// E0 at (50, 50) Radius=10 is strictly enclosed by E1 at (50, 50) Radius=35; E2 at (180, 180) Radius=15 is outside [0..120, 0..120]!
		FComposableCameraMeshEraseStamp InnerSuperseded;
		InnerSuperseded.Center = FVector(50.0, 50.0, 0.0);
		InnerSuperseded.Radius = 10.0;
		InnerSuperseded.Depth = 20.0;

		FComposableCameraMeshEraseStamp EnclosingActive;
		EnclosingActive.Center = FVector(50.0, 50.0, 0.0);
		EnclosingActive.Radius = 35.0;
		EnclosingActive.Depth = 40.0;

		FComposableCameraMeshEraseStamp DisjointOutOfBounds;
		DisjointOutOfBounds.Center = FVector(180.0, 180.0, 0.0);
		DisjointOutOfBounds.Radius = 15.0;
		DisjointOutOfBounds.Depth = 20.0;

		Shape.Erasures = { InnerSuperseded, EnclosingActive, DisjointOutOfBounds };

		TArray<FVector2D> Outline;
		BuildShapeOutline(Shape, Outline);
		FComposableCameraMeshSurfaceAuthoringData RebuiltGeometry;
		UTEST_TRUE("Projected shrunk rectangle [0..120, 0..120]",
			BuildProjectedShape(
				Outline,
				60.0,
				Shape.LayerId,
				[](const FVector2D& Pt, FVector& OutPos) { OutPos = FVector(Pt.X, Pt.Y, 0.0); return true; },
				RebuiltGeometry) == EShapeBuildResult::Success);

		UTEST_TRUE("ReplayAndPruneShapeErasures succeeded", ReplayAndPruneShapeErasures(Shape, RebuiltGeometry));
		UTEST_EQUAL("Pruned both inner superseded stamp and disjoint out-of-bounds stamp, retaining 1 active stamp",
			Shape.Erasures.Num(), 1);
		UTEST_TRUE("Retained stamp is EnclosingActive (Radius=35)",
			FMath::IsNearlyEqual(Shape.Erasures[0].Radius, 35.0, 1e-4));

		FComposableCameraMeshSurfaceAuthoringData Doc;
		AppendShapeGeometry(Doc, RebuiltGeometry, Shape.ShapeId);
		Doc.Shapes.Add(Shape);
		UTEST_FALSE("Erased hole at (50, 50) remains cut out",
			FindShapeOnRay(Doc, Shape.LayerId, FVector(50.0, 50.0, 500.0), -FVector::UpVector).IsValid());
		UTEST_EQUAL("Uncut corner at (105, 105) remains covered by Shape",
			FindShapeOnRay(Doc, Shape.LayerId, FVector(105.0, 105.0, 500.0), -FVector::UpVector), Shape.ShapeId);
	}

	// 7. Regional first-publish StrokeCoverage checkpoint splice & RemoveShapeGeometry unowned-GUID O(1) fast-path.
	{
		using namespace UE::ComposableCamera::MeshEditor;

		FComposableCameraMeshLayerDefinition LayerDef;
		LayerDef.LayerId = FGuid::NewGuid();
		LayerDef.Name = TEXT("FastInteractiveLayer");
		LayerDef.bEnabled = true;
		TArray<FComposableCameraMeshLayerDefinition> Layers { LayerDef };

		// Build a multi-tile surface (> 2,048 10cm cells: 600x600 cm = 3,600 cells) so RegionalCache fast-path triggers!
		FComposableCameraMeshSurfaceAuthoringData Doc;
		Doc.Vertices = {
			FVector3f(0.f,   0.f,   0.f),
			FVector3f(600.f, 0.f,   0.f),
			FVector3f(600.f, 600.f, 0.f),
			FVector3f(0.f,   600.f, 0.f),
		};
		Doc.Indices = { 0, 1, 2, 0, 2, 3 };
		Doc.TriangleLayerIds = { LayerDef.LayerId, LayerDef.LayerId };
		Doc.TriangleShapeIds = { FGuid(), FGuid() };

		const FVector3f* VerticesPtrBefore = Doc.Vertices.GetData();
		RemoveShapeGeometry(Doc, FGuid::NewGuid());
		UTEST_TRUE("RemoveShapeGeometry is an O(1) no-op without reallocating when ShapeId owns 0 triangles",
			Doc.Vertices.GetData() == VerticesPtrBefore && Doc.TriangleLayerIds.Num() == 2);

		auto Checkpoint = MakeShared<FEditPreviewCheckpoint, ESPMode::ThreadSafe>();
		Checkpoint->Revision = FGuid::NewGuid();
		BuildAuthoringVisualization(Doc, Layers, Checkpoint->Visualization);
		Checkpoint->Index.Build(Doc);
		UTEST_TRUE("Large multi-tile fixture exceeds 2,048 cells (3,600 cells)",
			Checkpoint->Visualization.Cells.Num() >= 3500);

		FComposableCameraMeshEraseStamp EraseStamp;
		EraseStamp.Center = FVector(80.0, 80.0, 0.0);
		EraseStamp.Radius = 25.0;
		EraseStamp.Depth = 50.0;
		FBox2D DirtyBounds(ForceInit);
		UTEST_TRUE("Regional Erase cut succeeded",
			EraseShapeGeometry(Doc, LayerDef.LayerId, EraseStamp, false, nullptr, &DirtyBounds, &Checkpoint->Index));

		FMeshLayerStrokeCoverage Coverage;
		Coverage.EnablePreparedPreview();
		Coverage.UseCheckpoint(Checkpoint);
		Coverage.Queue(Doc, Layers, Checkpoint->Index, DirtyBounds, INDEX_NONE, Checkpoint->Visualization.CellSize, false);

		FResolvedSurfaceVisualization SplicedVis;
		FBox2D OutDirty(ForceInit);
		bool bOutFull = false;
		// Start async worker, drain prepared regional tile, and finish background splice.
		Coverage.Advance(SplicedVis, OutDirty, bOutFull, /*bFlush=*/false);
		const double WaitDeadline = FPlatformTime::Seconds() + 5.0;
		bool bGotRegionalTile = false;
		while (FPlatformTime::Seconds() < WaitDeadline)
		{
			FPreparedEditPreview Prepared;
			bool bPrepFull = false;
			while (Coverage.TakePrepared(Prepared, bPrepFull))
			{
				bGotRegionalTile |= !Prepared.Tiles.IsEmpty() && !bPrepFull;
			}
			if (Coverage.Advance(SplicedVis, OutDirty, bOutFull, /*bFlush=*/false))
			{
				break;
			}
			FPlatformProcess::SleepNoStats(0.001f);
		}

		FResolvedSurfaceVisualization ReferenceVis;
		BuildAuthoringVisualization(Doc, Layers, ReferenceVis);
		UTEST_TRUE("Regional first-publish enqueued non-full regional tile", bGotRegionalTile);
		UTEST_EQUAL("Spliced full cache matches independent full resolver CellSize", SplicedVis.CellSize, ReferenceVis.CellSize);
		UTEST_EQUAL("Spliced full cache matches independent full resolver Cells count", SplicedVis.Cells.Num(), ReferenceVis.Cells.Num());
	}

	// 8. Cook-time K2 PreloadRequiredAssets recovery + K2 vector default normalization + clean Blueprint compile.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TalkAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraReceivePivotActorNode* PivotNode = NewObject<UComposableCameraReceivePivotActorNode>(TalkAsset.Get());
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(TalkAsset.Get());
		OffsetNode->CameraOffset = FVector(-120.0, 35.0, 15.0);
		TalkAsset->NodeTemplates.Add(PivotNode);
		TalkAsset->NodeTemplates.Add(OffsetNode);
		TalkAsset->ExecutionOrder = { 0, 1 };

		FComposableCameraExposedParameter& ReqNpc = TalkAsset->ExposedParameters.AddDefaulted_GetRef();
		ReqNpc.ParameterName = TEXT("Npc");
		ReqNpc.PinType = EComposableCameraPinType::Actor;
		ReqNpc.TargetNodeIndex = 0;
		ReqNpc.TargetPinName = TEXT("PivotActor");
		ReqNpc.bRequired = true;

		FComposableCameraExposedParameter& OptOffset = TalkAsset->ExposedParameters.AddDefaulted_GetRef();
		OptOffset.ParameterName = TEXT("CameraOffset");
		OptOffset.PinType = EComposableCameraPinType::Vector3D;
		OptOffset.StructType = TBaseStructure<FVector>::Get();
		OptOffset.TargetNodeIndex = 1;
		OptOffset.TargetPinName = TEXT("CameraOffset");
		OptOffset.bRequired = false;
		TalkAsset->Build(false);

		UBlueprint* CookSimBP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			GetTransientPackage(),
			FName(TEXT("BP_CCSCookPreloadK2Test")),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		UTEST_NOT_NULL("CookSimBP created", CookSimBP);
		UEdGraph* EventGraph = CookSimBP->UbergraphPages[0];

		UK2Node_ActivateComposableCamera* ActivateK2 = NewObject<UK2Node_ActivateComposableCamera>(EventGraph);
		EventGraph->AddNode(ActivateK2, false, false);
		ActivateK2->PostPlacedNewNode();
		ActivateK2->AllocateDefaultPins();

		// Assign DefaultObject directly on PN_CameraTypeAsset without triggering PinDefaultValueChanged
		// (simulating uncached/pre-compile load state), call PreloadRequiredAssets(), then add CameraOffset override and compile!
		UEdGraphPin* AssetPin = ActivateK2->FindPin(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset, EGPD_Input);
		UTEST_NOT_NULL("PN_CameraTypeAsset pin exists", AssetPin);
		AssetPin->DefaultObject = TalkAsset.Get();

		ActivateK2->PreloadRequiredAssets();
		ActivateK2->AddOverridePin(TEXT("CameraOffset"));

		UEdGraphPin* NpcPin = ActivateK2->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Npc")), EGPD_Input);
		UEdGraphPin* OffsetPin = ActivateK2->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input);
		UTEST_NOT_NULL("Required Npc pin materialized after PreloadRequiredAssets", NpcPin);
		UTEST_NOT_NULL("Optional CameraOffset override pin materialized", OffsetPin);
		UTEST_TRUE("CameraOffset K2 pin default satisfies FDefaultValueHelper::IsStringValidVector",
			FDefaultValueHelper::IsStringValidVector(OffsetPin->DefaultValue));

		// Wire ReceiveBeginPlay -> ActivateK2 so ExpandNode + MakeLiteralVector compile end-to-end!
		int32 EventY = 0;
		UK2Node_Event* BeginPlayNode = FKismetEditorUtilities::AddDefaultEventNode(
			CookSimBP, EventGraph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UTEST_NOT_NULL("ReceiveBeginPlay event node created", BeginPlayNode);
		BeginPlayNode->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(ActivateK2->GetExecPin());

		FKismetEditorUtilities::CompileBlueprint(CookSimBP);
		UTEST_EQUAL("CookSimBP compiled with BS_UpToDate (0 errors)",
			static_cast<int32>(CookSimBP->Status), static_cast<int32>(BS_UpToDate));

		// Also verify UK2Node_AddCameraAction::PreloadRequiredAssets() recovers CachedActionAsset from pin DefaultObject.
		TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
		ActionAsset->ActionTemplate = NewObject<UComposableCameraMoveToAction>(ActionAsset.Get());

		UK2Node_AddCameraAction* ActionK2 = NewObject<UK2Node_AddCameraAction>(EventGraph);
		EventGraph->AddNode(ActionK2, false, false);
		ActionK2->AllocateDefaultPins();
		UEdGraphPin* ActionAssetPin = ActionK2->FindPin(TEXT("ActionAsset"), EGPD_Input);
		UTEST_NOT_NULL("ActionAsset pin exists", ActionAssetPin);
		ActionAssetPin->DefaultObject = ActionAsset.Get();
		ActionK2->PreloadRequiredAssets();
		ActionK2->ReconstructNode();
		UTEST_NOT_NULL("AddCameraAction dynamic TargetPosition pin materialized after PreloadRequiredAssets",
			ActionK2->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBlueprintNodeImplicitPinsTest,
	"ComposableCameraSystem.Batch3.Editor.BlueprintNodeInstanceEditableImplicitPins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBlueprintNodeImplicitPinsTest::RunTest(const FString& Parameters)
{
	UBlueprint* NodeBP = FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraBlueprintCameraNode::StaticClass(),
		GetTransientPackage(),
		FName(TEXT("BP_TestImplicitPinCameraNode")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	UTEST_NOT_NULL("NodeBP created", NodeBP);

	FEdGraphPinType DoublePinType;
	DoublePinType.PinCategory = UEdGraphSchema_K2::PC_Real;
	DoublePinType.PinSubCategory = UEdGraphSchema_K2::PC_Double;

	// 1. Private variable (Instance Editable = false) must NOT become a pin.
	UTEST_TRUE("Added PrivateRate variable",
		FBlueprintEditorUtils::AddMemberVariable(NodeBP, TEXT("PrivateRate"), DoublePinType, TEXT("5.0")));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP, TEXT("PrivateRate"), /*bNewBlueprintOnly=*/true);

	// 2. Instance Editable variable (Instance Editable = true) MUST auto-declare as an input pin with bDefaultAsPin = true.
	UTEST_TRUE("Added EditableBoost variable",
		FBlueprintEditorUtils::AddMemberVariable(NodeBP, TEXT("EditableBoost"), DoublePinType, TEXT("42.5")));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP, TEXT("EditableBoost"), /*bNewBlueprintOnly=*/false);

	FKismetEditorUtilities::CompileBlueprint(NodeBP);
	UTEST_EQUAL("NodeBP compiled cleanly", static_cast<int32>(NodeBP->Status), static_cast<int32>(BS_UpToDate));
	UTEST_NOT_NULL("GeneratedClass valid", NodeBP->GeneratedClass.Get());

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(TypeAsset.Get());
	Graph->OwningTypeAsset = TypeAsset.Get();
	TypeAsset->EditorGraph = Graph;
	GetDefault<UComposableCameraNodeGraphSchema>()->CreateDefaultNodesForGraph(*Graph);

	UComposableCameraCameraNodeBase* BPNodeInstance =
		NewObject<UComposableCameraCameraNodeBase>(TypeAsset.Get(), NodeBP->GeneratedClass);
	UTEST_NOT_NULL("BPNodeInstance spawned", BPNodeInstance);

	TArray<FComposableCameraNodePinDeclaration> Decls;
	BPNodeInstance->GatherAllPinDeclarations(Decls);
	const FComposableCameraNodePinDeclaration* BoostDecl = Decls.FindByPredicate([](const FComposableCameraNodePinDeclaration& D)
	{
		return D.PinName == TEXT("EditableBoost");
	});
	const FComposableCameraNodePinDeclaration* PrivateDecl = Decls.FindByPredicate([](const FComposableCameraNodePinDeclaration& D)
	{
		return D.PinName == TEXT("PrivateRate");
	});
	UTEST_NOT_NULL("Instance Editable variable auto-declared as pin", BoostDecl);
	UTEST_NULL("Non-Instance-Editable variable excluded from pins", PrivateDecl);
	UTEST_EQUAL("EditableBoost pin type is Double", static_cast<uint8>(BoostDecl->PinType), static_cast<uint8>(EComposableCameraPinType::Double));
	UTEST_TRUE("EditableBoost defaults to bDefaultAsPin == true", BoostDecl->bDefaultAsPin);

	// 3. Place on UComposableCameraNodeGraphNode -> verify pin materializes, AsPin toggle works, ExposeParameter works, and runtime auto-resolves into the BP variable!
	UComposableCameraNodeGraphNode* GraphNode = NewObject<UComposableCameraNodeGraphNode>(Graph);
	GraphNode->CreateNewGuid();
	GraphNode->TemplateGuid = FGuid::NewGuid();
	GraphNode->NodeTemplate = BPNodeInstance;
	Graph->AddNode(GraphNode, false, false);
	GraphNode->AllocateDefaultPins();

	UTEST_NOT_NULL("EditableBoost UEdGraphPin materialized on graph node",
		GraphNode->FindPin(TEXT("EditableBoost"), EGPD_Input));
	UTEST_NULL("PrivateRate UEdGraphPin absent on graph node",
		GraphNode->FindPin(TEXT("PrivateRate"), EGPD_Input));

	// Toggle As Pin OFF -> pin disappears; toggle As Pin ON -> pin reappears!
	GraphNode->SetPinAsPin(TEXT("EditableBoost"), false);
	GraphNode->ReconstructPins(true);
	UTEST_NULL("EditableBoost hidden when As Pin is unchecked",
		GraphNode->FindPin(TEXT("EditableBoost"), EGPD_Input));

	GraphNode->SetPinAsPin(TEXT("EditableBoost"), true);
	GraphNode->ReconstructPins(true);
	UTEST_NOT_NULL("EditableBoost restored when As Pin is re-checked",
		GraphNode->FindPin(TEXT("EditableBoost"), EGPD_Input));

	// Wire Start -> GraphNode, sync, expose EditableBoost, and verify runtime PinCopyOps writes caller parameter straight into the BP UPROPERTY!
	UComposableCameraStartGraphNode* StartNode = nullptr;
	for (UEdGraphNode* N : Graph->Nodes)
	{
		if (auto* Candidate = Cast<UComposableCameraStartGraphNode>(N))
		{
			StartNode = Candidate;
			break;
		}
	}
	UTEST_NOT_NULL("StartNode found", StartNode);
	StartNode->Pins[0]->MakeLinkTo(GraphNode->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input));

	Graph->SyncToTypeAsset();
	GraphNode->ExposePinAsParameter(TEXT("EditableBoost"));
	Graph->SyncToTypeAsset();
	UTEST_EQUAL("ExposedParameters contains EditableBoost", TypeAsset->ExposedParameters.Num(), 1);

	FComposableCameraParameterBlock CallerParams;
	CallerParams.SetDouble(TEXT("EditableBoost"), 99.25);

	FComposableCameraEvaluator Eval;
	Eval.BindContext(nullptr, GetTransientPackage());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), CallerParams);
	Eval.BeginPlayEvaluator();
	const FComposableCameraPose OutPose = Eval.TickEvaluator(0.016f);
	(void)OutPose;

	UComposableCameraCameraNodeBase* RuntimeBPNode = Eval.GetMutableCameraNodeUObject(0);
	UTEST_NOT_NULL("Blueprint node wrapped by FLegacyUObjectCameraNodeEvaluator", RuntimeBPNode);
	const FDoubleProperty* BoostProp = FindFProperty<FDoubleProperty>(RuntimeBPNode->GetClass(), TEXT("EditableBoost"));
	UTEST_NOT_NULL("FDoubleProperty found on runtime BP node", BoostProp);
	UTEST_TRUE("Runtime PinCopyOps resolved exposed parameter 99.25 straight into BP member variable",
		FMath::IsNearlyEqual(BoostProp->GetPropertyValue_InContainer(RuntimeBPNode), 99.25, 1e-4));

	Eval.StopEvaluation();
	Eval.TeardownNodes();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
