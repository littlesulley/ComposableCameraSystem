// Copyright 2026 Sulley. All Rights Reserved.

#include "ComposableCameraK2ParameterPins.h"
#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "K2Node_ActivateComposableCamera.h"
#include "K2Node_ActivateComposableCameraFromDataTable.h"
#include "K2Node_AddCameraPatch.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "Modifiers/ComposableCameraModifierTransition.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"

#if WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase4ParameterBlockTest,
	"ComposableCameraSystem.Phase4.ParameterBlock.InlineStorageAndReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase4ParameterBlockTest::RunTest(const FString& /*Parameters*/)
{
	FComposableCameraParameterBlock Block;
	Block.Reserve(4);

	// Empty-map RemoveValue must safely no-op without allocating parallel maps.
	Block.RemoveValue(TEXT("NonExistent"));
	TestTrue(TEXT("Block stays empty after RemoveValue on empty maps"), Block.IsEmpty());

	const FTransform ExpectedTransform(
		FRotator(15.f, -45.f, 10.f).Quaternion(),
		FVector(120.0, -340.0, 560.0),
		FVector(1.5, 2.0, 0.75));
	Block.SetTransform(TEXT("SpawnTransform"), ExpectedTransform);
	Block.SetFloat(TEXT("FovOverride"), 92.5f);

	const FComposableCameraParameterValue* StoredTransform = Block.Values.Find(TEXT("SpawnTransform"));
	if (!TestNotNull(TEXT("Transform entry stored in inline 96B buffer"), StoredTransform))
	{
		return false;
	}
	TestEqual(TEXT("Transform byte length is sizeof(FTransform)"), StoredTransform->Data.Num(), static_cast<int32>(sizeof(FTransform)));

	FTransform RoundTripped = FTransform::Identity;
	TestTrue(TEXT("Transform Get succeeds"), StoredTransform->Get<FTransform>(RoundTripped));
	TestTrue(TEXT("Transform round-trips through inline 96B buffer"), RoundTripped.Equals(ExpectedTransform, 1e-4));

	float OutFov = 0.f;
	TestTrue(TEXT("Float Get succeeds"), Block.Get<float>(TEXT("FovOverride"), OutFov));
	TestEqual(TEXT("Float round-trips accurately"), OutFov, 92.5f);

	Block.Reset();
	TestTrue(TEXT("Reset clears all stored entries"), Block.IsEmpty());
	TestFalse(TEXT("Transform entry cleared after Reset"), Block.HasValue(TEXT("SpawnTransform")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase4ModifierSnapshotTest,
	"ComposableCameraSystem.Phase4.ModifierRuntimeState.ZeroDuplicateSnapshotAndSteadyState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase4ModifierSnapshotTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovTemplate = NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovTemplate->FieldOfView = 70.f;
	TypeAsset->NodeTemplates.Add(FovTemplate);
	TypeAsset->ExecutionOrder = { 0 };

	TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(GetTransientPackage()));
	const FComposableCameraParameterBlock EmptyParams;
	UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), TypeAsset.Get(), EmptyParams);
	if (!TestEqual(TEXT("Camera constructed one runtime FOV node slot"), Camera->GetEvaluator().GetNumCameraNodeSlots(), 1))
	{
		return false;
	}
	TestNull(TEXT("Built-in FOV node runs in Arena with zero DuplicateObject UObject clone"), Camera->GetCameraNodes()[0].Get());
	FComposableCameraNodeEvaluator* FovEval = Camera->GetEvaluator().GetCameraNodeEvaluator(0);
	if (!TestNotNull(TEXT("Arena FOV node evaluator exists"), FovEval))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;

	UComposableCameraModifierTransitionBase* EnterTrans = NewObject<UComposableCameraModifierTransitionBase>(ModAsset.Get());
	EnterTrans->Duration = 0.2f;
	EnterTrans->BlendFunction = EComposableCameraModifierBlendFunction::Linear;
	ModAsset->OverrideEnterValueTransition = EnterTrans;

	UComposableCameraModifierTransitionBase* ExitTrans = NewObject<UComposableCameraModifierTransitionBase>(ModAsset.Get());
	ExitTrans->Duration = 0.1f;
	ExitTrans->BlendFunction = EComposableCameraModifierBlendFunction::Linear;
	ModAsset->OverrideExitValueTransition = ExitTrans;

	UComposableCameraModifierBase* ModEntry = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
	UComposableCameraFieldOfViewNode* ModFovTemplate = NewObject<UComposableCameraFieldOfViewNode>(ModEntry);
	ModFovTemplate->FieldOfView = 110.f;
	ModEntry->NodeTemplate = ModFovTemplate;
	ModEntry->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	ModAsset->Modifiers.Add(ModEntry);

	TStrongObjectPtr<UComposableCameraModifierRuntimeState> RuntimeState(
		NewObject<UComposableCameraModifierRuntimeState>(GetTransientPackage()));

	ComposableCameraModifier::T_NodeModifier DesiredModifiers;
	DesiredModifiers.Add(UComposableCameraFieldOfViewNode::StaticClass(), { ModEntry, ModAsset.Get(), 0 });
	RuntimeState->ReconcileModifiersFromAssets(Camera->GetEvaluator(), DesiredModifiers);
	TestTrue(TEXT("RuntimeState captures and claims FieldOfView"), RuntimeState->HasBindings());

	auto CountClonedNodeSubobjects = [&RuntimeState]() -> int32
	{
		TArray<UObject*> Subobjects;
		GetObjectsWithOuter(RuntimeState.Get(), Subobjects, /*bIncludeNestedObjects=*/true);
		int32 ClonedNodeCount = 0;
		for (UObject* Obj : Subobjects)
		{
			if (Obj && Obj->IsA<UComposableCameraCameraNodeBase>())
			{
				++ClonedNodeCount;
			}
		}
		return ClonedNodeCount;
	};

	auto StepModifierTick = [&RuntimeState, &Camera](float Dt)
	{
		RuntimeState->BeginCameraTick(Dt);
		RuntimeState->ApplyForNodeIndex(Camera->GetEvaluator(), 0);
		RuntimeState->EndCameraTick();
	};

	auto EvaluateCurrentFov = [&FovEval]() -> float
	{
		FComposableCameraPose Pose;
		FovEval->Tick(1.f / 60.f, Pose, Pose);
		return static_cast<float>(Pose.FieldOfView);
	};

	TestEqual(TEXT("Zero DuplicateObject camera node clones during Enter"), CountClonedNodeSubobjects(), 0);

	// Mid-enter blend (0.1s / 0.2s -> weight 0.5 -> FOV ~ 90).
	StepModifierTick(0.1f);
	TestTrue(TEXT("Mid-enter linear interpolation moves FOV halfway"), FMath::IsNearlyEqual(EvaluateCurrentFov(), 90.f, 0.5f));

	// Settle to Active (weight 1.0 -> FOV == 110).
	StepModifierTick(0.15f);
	TestTrue(TEXT("Settled Active phase applies exact target FOV"), FMath::IsNearlyEqual(EvaluateCurrentFov(), 110.f, 0.01f));

	// Steady-state Active early-out: since bTargetApplied is true, mutating the modifier DataBlock slot directly
	// without a modifier change will NOT be overwritten by steady-state Tick(dt), proving ApplyProperty early-outs.
	FComposableCameraRuntimeDataBlock* DataBlock = Camera->GetEvaluator().OwnedRuntimeDataBlock.Get();
	const int32* ModSlotPtr = DataBlock ? DataBlock->ModifierOverrideOffsets.Find(FComposableCameraPinKey{ 0, TEXT("FieldOfView") }) : nullptr;
	if (!TestNotNull(TEXT("Modifier override slot allocated in DataBlock"), ModSlotPtr))
	{
		return false;
	}
	DataBlock->WriteValue<float>(*ModSlotPtr, 108.5f);
	StepModifierTick(0.016f);
	TestTrue(TEXT("Steady-state Active skips redundant property re-application"), FMath::IsNearlyEqual(EvaluateCurrentFov(), 108.5f, 0.01f));
	DataBlock->WriteValue<float>(*ModSlotPtr, 110.f);

	// Exit back to baseline (70.0).
	const ComposableCameraModifier::T_NodeModifier EmptyModifiers;
	RuntimeState->ReconcileModifiersFromAssets(Camera->GetEvaluator(), EmptyModifiers);
	TestEqual(TEXT("Zero DuplicateObject camera node clones during Exit"), CountClonedNodeSubobjects(), 0);

	StepModifierTick(0.05f);
	TestTrue(TEXT("Mid-exit linear interpolation blends back toward baseline"), FMath::IsNearlyEqual(EvaluateCurrentFov(), 90.f, 0.5f));

	StepModifierTick(0.1f);
	TestTrue(TEXT("Completed Exit restores exact baseline FOV"), FMath::IsNearlyEqual(EvaluateCurrentFov(), 70.f, 0.01f));
	TestFalse(TEXT("RuntimeState has no active bindings after Exit completes"), RuntimeState->HasBindings());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase4K2ParameterizedBaseTest,
	"ComposableCameraSystem.Phase4.K2ParameterizedBase.OverridePinParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase4K2ParameterizedBaseTest::RunTest(const FString& /*Parameters*/)
{
	auto PopulateTestSchema = [](UComposableCameraTypeAsset* Asset)
	{
		FComposableCameraExposedParameter ReqParam;
		ReqParam.ParameterName = TEXT("RequiredDist");
		ReqParam.PinType = EComposableCameraPinType::Float;
		ReqParam.bRequired = true;
		Asset->ExposedParameters.Add(ReqParam);

		FComposableCameraExposedParameter OptParam;
		OptParam.ParameterName = TEXT("OptionalFov");
		OptParam.PinType = EComposableCameraPinType::Float;
		OptParam.bRequired = false;
		Asset->ExposedParameters.Add(OptParam);

		FComposableCameraInternalVariable ExpVar;
		ExpVar.VariableGuid = FGuid::NewGuid();
		ExpVar.VariableName = TEXT("InitialOffset");
		ExpVar.VariableType = EComposableCameraPinType::Vector3D;
		ExpVar.InitialValueString = FVector(10.0, 20.0, 30.0).ToString();
		Asset->ExposedVariables.Add(ExpVar);
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> CameraType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	PopulateTestSchema(CameraType.Get());

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchType(NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	PopulateTestSchema(PatchType.Get());

	TStrongObjectPtr<UDataTable> Table(NewObject<UDataTable>(GetTransientPackage()));
	Table->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
	FComposableCameraParameterTableRow Row;
	Row.CameraType = CameraType.Get();
	Table->AddRow(TEXT("MainRow"), Row);

	TStrongObjectPtr<UBlueprint> Blueprint(FKismetEditorUtilities::CreateBlueprint(
		AActor::StaticClass(),
		GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("CCSPhase4K2BaseBP")),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	UEdGraph* Graph = Blueprint->UbergraphPages.Num() > 0 ? Blueprint->UbergraphPages[0] : nullptr;
	if (!TestNotNull(TEXT("Blueprint ubergraph exists"), Graph))
	{
		return false;
	}

	auto* ActivateNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(ActivateNode);
	ActivateNode->CreateNewGuid();
	ActivateNode->PostPlacedNewNode();
	ActivateNode->AllocateDefaultPins();
	ActivateNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = CameraType.Get();
	ActivateNode->PinDefaultValueChanged(ActivateNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	auto* DataTableNode = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
	Graph->AddNode(DataTableNode);
	DataTableNode->CreateNewGuid();
	DataTableNode->PostPlacedNewNode();
	DataTableNode->AllocateDefaultPins();
	DataTableNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName)->DefaultObject = Table.Get();
	DataTableNode->PinDefaultValueChanged(DataTableNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName));
	DataTableNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName)->DefaultValue = TEXT("MainRow");
	DataTableNode->PinDefaultValueChanged(DataTableNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName));

	auto* PatchNode = NewObject<UK2Node_AddCameraPatch>(Graph);
	Graph->AddNode(PatchNode);
	PatchNode->CreateNewGuid();
	PatchNode->PostPlacedNewNode();
	PatchNode->AllocateDefaultPins();
	PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset)->DefaultObject = PatchType.Get();
	PatchNode->PinDefaultValueChanged(PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset));

	const TArray<UK2Node_ComposableCameraParameterizedBase*> Nodes = { ActivateNode, DataTableNode, PatchNode };
	for (UK2Node_ComposableCameraParameterizedBase* Node : Nodes)
	{
		TestNotNull(TEXT("Required pin is force-created"),
			Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RequiredDist")), EGPD_Input));
		TestNull(TEXT("Optional parameter pin hidden until opted in"),
			Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptionalFov")), EGPD_Input));

		Node->AddOverridePin(TEXT("RequiredDist"));
		TestFalse(TEXT("Required parameter rejected from UserOverrideNames"),
			Node->GetUserOverrideNames().Contains(TEXT("RequiredDist")));

		Node->AddOverridePin(TEXT("OptionalFov"));
		Node->AddOverridePin(TEXT("InitialOffset"));
		TestNotNull(TEXT("Opted-in optional parameter pin materialized"),
			Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptionalFov")), EGPD_Input));
		TestNotNull(TEXT("Opted-in exposed variable pin materialized"),
			Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("InitialOffset")), EGPD_Input));

		Node->RemoveOverridePin(TEXT("OptionalFov"));
		TestNull(TEXT("Removed optional parameter pin disappears"),
			Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptionalFov")), EGPD_Input));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase4NodeGraphSingleSyncTest,
	"ComposableCameraSystem.Phase4.NodeGraph.SyncAndNotifySinglePass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase4NodeGraphSingleSyncTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset.Get());
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = Asset.Get();

	int32 NotificationCount = 0;
	TWeakObjectPtr<UComposableCameraNodeGraph> WeakGraph(Graph);
	FDelegateHandle Handler = Graph->AddOnGraphChangedHandler(
		FOnGraphChanged::FDelegate::CreateLambda([WeakGraph, &NotificationCount](const FEdGraphEditAction&)
		{
			++NotificationCount;
			if (UComposableCameraNodeGraph* G = WeakGraph.Get())
			{
				if (!G->bIsSyncingToTypeAsset && !G->bIsRebuildingFromTypeAsset)
				{
					G->SyncToTypeAsset();
				}
			}
		}));

	UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraCameraOffsetNode::StaticClass(), FVector2D(100.0, 0.0));
	UComposableCameraNodeGraphSchema::AddNodeToGraph(Graph, UComposableCameraComputeDistanceToActorNode::StaticClass(), FVector2D(100.0, 400.0));

	const uint64 RevisionBefore = Asset->GetEvaluationRevision();
	const int32 NotificationsBefore = NotificationCount;
	Graph->SyncAndNotifyGraphChanged();

	TestEqual(TEXT("NotifyGraphChanged still notifies Slate once"), NotificationCount - NotificationsBefore, 1);
	TestEqual(TEXT("SyncAndNotifyGraphChanged runs Build exactly once instead of double-syncing"),
		Asset->GetEvaluationRevision() - RevisionBefore, static_cast<uint64>(1));
	TestEqual(TEXT("Camera chain template synced"), Asset->NodeTemplates.Num(), 1);
	TestEqual(TEXT("Compute chain template synced"), Asset->ComputeNodeTemplates.Num(), 1);

	Graph->RebuildFromTypeAsset();
	TestEqual(TEXT("Rebuilt graph preserves Start + BeginPlayStart + Output + 1 Camera + 1 Compute = 5 nodes"),
		Graph->Nodes.Num(), 5);

	Graph->RemoveOnGraphChangedHandler(Handler);
	return true;
}

#endif
