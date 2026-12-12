// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Actions/ComposableCameraActionBase.h"
#include "Actions/ComposableCameraMoveToAction.h"
#include "Actions/ComposableCameraResetPitchAction.h"
#include "AssetRegistry/AssetData.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "HAL/FileManager.h"
#include "K2Node_ActivateComposableCamera.h"
#include "K2Node_ActivateComposableCameraFromDataTable.h"
#include "K2Node_AddCameraAction.h"
#include "K2Node_AddCameraModifier.h"
#include "K2Node_AddCameraPatch.h"
#include "K2Node_AddWorldCameraPatch.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_MakeStruct.h"
#include "K2Node_PlayCutsceneSequence.h"
#include "K2Node_RequestCameraPatchThisFrame.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/DefaultValueHelper.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraBlueprintCameraNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/UserDefinedStruct.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/Script.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectThreadContext.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

namespace
{
	UBlueprint* CreateBatch4TestBlueprint(const TCHAR* NamePrefix)
	{
		return FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), NamePrefix),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
	}

	/** Scan compiled UberGraph bytecode for EX_CallMath / EX_FinalFunction offsets targeting TargetFunction. */
	void FindFunctionCallBytecodeOffsets(const UFunction* UberGraphFunc, const UFunction* TargetFunction, TArray<int32>& OutOffsets)
	{
		OutOffsets.Reset();
		if (!UberGraphFunc || !TargetFunction)
		{
			return;
		}
		const TArray<uint8>& Script = UberGraphFunc->Script;
		const int32 PtrSize = static_cast<int32>(sizeof(UFunction*));
		for (int32 i = 0; i + 1 + PtrSize <= Script.Num(); ++i)
		{
			const uint8 Op = Script[i];
			if (Op == EX_CallMath || Op == EX_FinalFunction)
			{
				UFunction* Candidate = nullptr;
				FMemory::Memcpy(&Candidate, &Script[i + 1], PtrSize);
				if (Candidate == TargetFunction)
				{
					OutOffsets.Add(i);
				}
			}
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSSplitParameterPinNameBoundaryTest,
	"ComposableCameraSystem.Editor.Uncooked.SplitParameterPinNameBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSSplitParameterPinNameBoundaryTest::RunTest(const FString&)
{
	using namespace ComposableCameraK2ParameterPins;
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSSplitParameterPinNameBoundary")));
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	auto* Node = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(Node, false, false);
	const FEdGraphPinType VectorType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
		EComposableCameraPinType::Vector3D, TBaseStructure<FVector>::Get(), nullptr);
	const FString AtLimit = FString::ChrN(MaxParameterNameLength, TEXT('P'));
	const auto* Schema = GetDefault<UEdGraphSchema_K2>();
	UEdGraphPin* TooLong = Node->CreatePin(EGPD_Input, VectorType, PinName(FName(*AtLimit)));
	UTEST_FALSE("A valid root cannot split when appending _X would overflow", Node->CanSplitPin(TooLong));
	auto* Legacy = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(Legacy, false, false);
	const TArray<FName> Names{ FName(*AtLimit) };
	UEdGraphPin* LegacyRoot = Legacy->CreatePin(EGPD_Input, VectorType, Names[0]);
	Schema->SplitPin(LegacyRoot, /*bNotify=*/false);
	MigrateLegacyPins(Legacy->Pins, Names, {});
	UTEST_EQUAL("Migrated legacy root still matches", LegacyRoot->PinName, TooLong->PinName);
	RestoreSplitPinsWithoutSyncLoad(Node, Legacy->Pins);
	RestoreSplitPins(Node, Legacy->Pins, /*bAllowSyncLoad=*/true);
	UTEST_TRUE("Reconstruction leaves an unrepresentable split as a usable root", TooLong->SubPins.IsEmpty() && !TooLong->bHidden);

	UEdGraphPin* Fits = Node->CreatePin(EGPD_Input, VectorType, PinName(FName(*AtLimit.LeftChop(2))));
	UTEST_TRUE("A vector with room for _X can still split", Node->CanSplitPin(Fits));
	Schema->SplitPin(Fits, /*bNotify=*/false);
	UTEST_EQUAL("A valid vector splits into components", Fits->SubPins.Num(), 3);
	UTEST_EQUAL("The component fills the available FName text", Fits->SubPins[0]->PinName.ToString().Len(), NAME_SIZE - 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSParameterPinNameBoundaryTest,
	"ComposableCameraSystem.Editor.Uncooked.ParameterPinNameBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSParameterPinNameBoundaryTest::RunTest(const FString&)
{
	using namespace ComposableCameraK2ParameterPins;
	const FString AtLimit = FString::ChrN(MaxParameterNameLength, static_cast<TCHAR>(0x955C));
	const FName Valid(*AtLimit);
	const FName Numbered(*(AtLimit + TEXT("_2")));
	const FName Oversized(*(AtLimit + TEXT("A")));
	UTEST_EQUAL("Unicode name fills the available space", PinName(Valid).ToString().Len(), NAME_SIZE - 1);
	UTEST_EQUAL("Unicode name round trips", ParameterName(PinName(Valid)), Valid);
	UTEST_EQUAL("An automatic numeric suffix remains valid", ParameterName(PinName(Numbered)), Numbered);
	UTEST_TRUE("Oversized names are rejected, never truncated into another pin", PinName(Oversized).IsNone());

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>());
	auto& Param = Asset->ExposedParameters.AddDefaulted_GetRef();
	Param.ParameterName = Oversized;
	Param.bRequired = true;
	auto& Var = Asset->ExposedVariables.AddDefaulted_GetRef();
	Var.VariableName = FName(*FString::ChrN(NAME_SIZE - 1, TEXT('V')));

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSParameterPinNameBoundary")));
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	auto* Node = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(Node, false, false);
	Node->PostPlacedNewNode();
	Node->AllocateDefaultPins();
	auto* AssetPin = Node->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = Asset.Get();
	Node->PinDefaultValueChanged(AssetPin);
	FCompilerResultsLog Required;
	Required.SetSilentMode(true);
	Node->ValidateNodeDuringCompilation(Required);
	UTEST_EQUAL("Only the required oversized input is reported", Required.NumErrors, 1);

	Node->AddOverridePin(Var.VariableName);
	FCompilerResultsLog Requested;
	Requested.SetSilentMode(true);
	Node->ValidateNodeDuringCompilation(Requested);
	UTEST_EQUAL("Requested variable also produces a compiler diagnostic", Requested.NumErrors, 2);
	UTEST_TRUE("No malformed pin was created", Node->GetDynamicParameterPinNames().IsEmpty());
	UTEST_EQUAL("The original parameter remains editable", Param.ParameterName, Oversized);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4DeletedK2NodeUndoSafetyTest,
	"ComposableCameraSystem.Batch4.Uncooked.DeletedK2NodeUndoSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4DeletedK2NodeUndoSafetyTest::RunTest(const FString&)
{
	// 1. Standalone UEdGraph without a UBlueprint outer must not crash GetBlueprint() paths.
	{
		TStrongObjectPtr<UEdGraph> StandaloneGraph(NewObject<UEdGraph>(GetTransientPackage()));
		StandaloneGraph->Schema = UEdGraphSchema_K2::StaticClass();

		TStrongObjectPtr<UComposableCameraTypeAsset> StandaloneAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		{
			FComposableCameraExposedParameter OptParam;
			OptParam.ParameterName = TEXT("OptFloat");
			OptParam.PinType = EComposableCameraPinType::Float;
			OptParam.bRequired = false;
			StandaloneAsset->ExposedParameters.Add(OptParam);
		}

		UK2Node_ActivateComposableCamera* StandaloneCamNode = NewObject<UK2Node_ActivateComposableCamera>(StandaloneGraph.Get());
		StandaloneGraph->AddNode(StandaloneCamNode, false, false);
		StandaloneCamNode->PostPlacedNewNode();
		StandaloneCamNode->AllocateDefaultPins();
		StandaloneCamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = StandaloneAsset.Get();
		StandaloneCamNode->PinDefaultValueChanged(StandaloneCamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));
		StandaloneCamNode->AddOverridePin(TEXT("OptFloat"));
		TestTrue(TEXT("Standalone AddOverridePin succeeded without Blueprint"), StandaloneCamNode->GetUserOverrideNames().Contains(TEXT("OptFloat")));
		StandaloneCamNode->RemoveOverridePin(TEXT("OptFloat"));
		TestFalse(TEXT("Standalone RemoveOverridePin succeeded without Blueprint"), StandaloneCamNode->GetUserOverrideNames().Contains(TEXT("OptFloat")));

		TStrongObjectPtr<UComposableCameraActionTypeAsset> StandaloneAction(NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
		StandaloneAction->ActionTemplate = NewObject<UComposableCameraMoveToAction>(StandaloneAction.Get());
		UK2Node_AddCameraAction* StandaloneActionNode = NewObject<UK2Node_AddCameraAction>(StandaloneGraph.Get());
		StandaloneGraph->AddNode(StandaloneActionNode, false, false);
		StandaloneActionNode->PostPlacedNewNode();
		StandaloneActionNode->AllocateDefaultPins();
		UEdGraphPin* ActionAssetPin = StandaloneActionNode->FindPinChecked(TEXT("ActionAsset"));
		ActionAssetPin->DefaultObject = StandaloneAction.Get();
		StandaloneActionNode->PinDefaultValueChanged(ActionAssetPin);
		TestNotNull(TEXT("Standalone AddCameraAction materialized dynamic pin without Blueprint"),
			StandaloneActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input));
	}

	// 2. Deleted K2Nodes sitting in Undo buffer (removed from Graph->Nodes, still alive with Graph outer)
	//    must ignore OnObjectPropertyChanged and OnDataTableChanged delegates.
	{
		TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4UndoSafety")));
		if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
		UEdGraph* Graph = Blueprint->UbergraphPages[0];

		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		{
			FComposableCameraExposedParameter Param;
			Param.ParameterName = TEXT("Distance");
			Param.PinType = EComposableCameraPinType::Float;
			Param.bRequired = true;
			TypeAsset->ExposedParameters.Add(Param);
		}

		TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
		ActionAsset->ActionTemplate = NewObject<UComposableCameraMoveToAction>(ActionAsset.Get());

		TStrongObjectPtr<UDataTable> Table(NewObject<UDataTable>(GetTransientPackage()));
		Table->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
		FComposableCameraParameterTableRow Row;
		Row.CameraType = TypeAsset.Get();
		Table->AddRow(TEXT("ShotA"), Row);

		TStrongObjectPtr<UK2Node_ActivateComposableCamera> DeletedCamNode(NewObject<UK2Node_ActivateComposableCamera>(Graph));
		Graph->AddNode(DeletedCamNode.Get(), false, false);
		DeletedCamNode->PostPlacedNewNode();
		DeletedCamNode->AllocateDefaultPins();
		DeletedCamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
		DeletedCamNode->PinDefaultValueChanged(DeletedCamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

		TStrongObjectPtr<UK2Node_AddCameraAction> DeletedActionNode(NewObject<UK2Node_AddCameraAction>(Graph));
		Graph->AddNode(DeletedActionNode.Get(), false, false);
		DeletedActionNode->PostPlacedNewNode();
		DeletedActionNode->AllocateDefaultPins();
		DeletedActionNode->FindPinChecked(TEXT("ActionAsset"))->DefaultObject = ActionAsset.Get();
		DeletedActionNode->PinDefaultValueChanged(DeletedActionNode->FindPinChecked(TEXT("ActionAsset")));

		TStrongObjectPtr<UK2Node_ActivateComposableCameraFromDataTable> DeletedDTNode(NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph));
		Graph->AddNode(DeletedDTNode.Get(), false, false);
		DeletedDTNode->PostPlacedNewNode();
		DeletedDTNode->AllocateDefaultPins();
		DeletedDTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName)->DefaultObject = Table.Get();
		DeletedDTNode->PinDefaultValueChanged(DeletedDTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName));
		DeletedDTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName)->DefaultValue = TEXT("ShotA");
		DeletedDTNode->PinDefaultValueChanged(DeletedDTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName));

		// Simulate Undo-buffer deletion: remove from Graph->Nodes while keeping UObjects alive.
		Graph->RemoveNode(DeletedCamNode.Get());
		Graph->RemoveNode(DeletedActionNode.Get());
		Graph->RemoveNode(DeletedDTNode.Get());

		FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
		TestEqual(TEXT("BP compiled cleanly before delegate fires"), static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));

		// Record existing pin pointer identities to verify ReconstructNode() does NOT run on deleted nodes.
		UEdGraphPin* CamDistPinBefore = DeletedCamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Distance")), EGPD_Input);
		UEdGraphPin* ActionPosPinBefore = DeletedActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input);
		UEdGraphPin* DTDistPinBefore = DeletedDTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Distance")), EGPD_Input);

		// Mutate TypeAsset and ActionAsset and fire OnObjectPropertyChanged.
		TypeAsset->ExposedParameters.Reset();
		FPropertyChangedEvent DummyEvent(nullptr);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(TypeAsset.Get(), DummyEvent);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(ActionAsset.Get(), DummyEvent);

		// Mutate DataTable (EmptyTable avoids UE5.6 UDataTable::RemoveRow engine assertion
		// in HandleDataTableChanged(RowName) -> RowMap[RowName]) and fire OnDataTableChanged.
		Table->EmptyTable();
		Table->OnDataTableChanged().Broadcast();

		TestTrue(TEXT("Deleted ActivateComposableCamera did not reconstruct"),
			DeletedCamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Distance")), EGPD_Input) == CamDistPinBefore);
		TestTrue(TEXT("Deleted AddCameraAction did not reconstruct"),
			DeletedActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input) == ActionPosPinBefore);
		TestTrue(TEXT("Deleted ActivateFromDataTable did not reconstruct"),
			DeletedDTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Distance")), EGPD_Input) == DTDistPinBefore);
		TestEqual(TEXT("Deleted nodes did not dirty Blueprint"),
			static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4LinkedAssetPinNoResurrectAndUnlinkRestoreTest,
	"ComposableCameraSystem.Batch4.Uncooked.LinkedAssetPinNoResurrectAndUnlinkRestore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4LinkedAssetPinNoResurrectAndUnlinkRestoreTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4LinkedAssetPin")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	// --- Case A: UK2Node_ActivateComposableCamera ---
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		{
			FComposableCameraExposedParameter ReqParam;
			ReqParam.ParameterName = TEXT("TargetDist");
			ReqParam.PinType = EComposableCameraPinType::Float;
			ReqParam.bRequired = true;
			CamAsset->ExposedParameters.Add(ReqParam);

			FComposableCameraExposedParameter OptParam;
			OptParam.ParameterName = TEXT("ExtraFOV");
			OptParam.PinType = EComposableCameraPinType::Float;
			OptParam.bRequired = false;
			CamAsset->ExposedParameters.Add(OptParam);
		}

		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();

		UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		AssetPin->DefaultObject = CamAsset.Get();
		CamNode->PinDefaultValueChanged(AssetPin);
		CamNode->AddOverridePin(TEXT("ExtraFOV"));
		TestEqual(TEXT("ActivateCamera starts with 2 dynamic pins"), CamNode->GetDynamicParameterPinNames().Num(), 2);

		// Link an external output pin while DefaultObject still holds CamAsset.
		UEdGraphNode* SourceNode = NewObject<UEdGraphNode>(Graph);
		Graph->AddNode(SourceNode, false, false);
		FEdGraphPinType CamAssetPinType;
		CamAssetPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		CamAssetPinType.PinSubCategoryObject = UComposableCameraTypeAsset::StaticClass();
		UEdGraphPin* SourceOutPin = SourceNode->CreatePin(EGPD_Output, CamAssetPinType, TEXT("OutAsset"));

		AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		SourceOutPin->MakeLinkTo(AssetPin);
		CamNode->PinConnectionListChanged(AssetPin);

		TestEqual(TEXT("Linked ActivateCamera clears dynamic pins and does not resurrect DefaultObject"),
			CamNode->GetDynamicParameterPinNames().Num(), 0);
		TestEqual(TEXT("Linked ActivateCamera clears UserOverrideNames"),
			CamNode->GetUserOverrideNames().Num(), 0);

		// Simulate a linked pin that still carries a stale DefaultObject (e.g. saved before link reset):
		// Reconstruct / PreloadRequiredAssets / PinDefaultValueChanged while linked must keep 0 dynamic pins.
		AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		AssetPin->DefaultObject = CamAsset.Get();
		CamNode->ReconstructNode();
		CamNode->PreloadRequiredAssets();
		AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		CamNode->PinDefaultValueChanged(AssetPin);
		TestEqual(TEXT("Linked ActivateCamera stays cleared across Reconstruct/Preload/DefaultValueChanged"),
			CamNode->GetDynamicParameterPinNames().Num(), 0);

		// Unlink while DefaultObject is set -> restores CachedTypeAsset and recreates required dynamic pin!
		AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		AssetPin->DefaultObject = CamAsset.Get();
		AssetPin->BreakAllPinLinks();
		CamNode->PinConnectionListChanged(AssetPin);
		TestEqual(TEXT("Unlinked ActivateCamera restores required dynamic pin from DefaultObject"),
			CamNode->GetDynamicParameterPinNames().Num(), 1);
		TestNotNull(TEXT("Restored TargetDist pin exists"),
			CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetDist")), EGPD_Input));
	}

	// --- Case B: UK2Node_AddCameraPatch ---
	{
		TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
		{
			FComposableCameraExposedParameter ReqParam;
			ReqParam.ParameterName = TEXT("ShakeAmp");
			ReqParam.PinType = EComposableCameraPinType::Float;
			ReqParam.bRequired = true;
			PatchAsset->ExposedParameters.Add(ReqParam);

			FComposableCameraExposedParameter OptParam;
			OptParam.ParameterName = TEXT("ShakeFreq");
			OptParam.PinType = EComposableCameraPinType::Float;
			OptParam.bRequired = false;
			PatchAsset->ExposedParameters.Add(OptParam);
		}

		UK2Node_AddCameraPatch* PatchNode = NewObject<UK2Node_AddCameraPatch>(Graph);
		Graph->AddNode(PatchNode, false, false);
		PatchNode->PostPlacedNewNode();
		PatchNode->AllocateDefaultPins();

		UEdGraphPin* PatchPin = PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset);
		PatchPin->DefaultObject = PatchAsset.Get();
		PatchNode->PinDefaultValueChanged(PatchPin);
		PatchNode->AddOverridePin(TEXT("ShakeFreq"));
		TestEqual(TEXT("AddCameraPatch starts with 2 dynamic pins"), PatchNode->GetDynamicParameterPinNames().Num(), 2);

		UEdGraphNode* SourceNode = NewObject<UEdGraphNode>(Graph);
		Graph->AddNode(SourceNode, false, false);
		FEdGraphPinType PatchPinType;
		PatchPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PatchPinType.PinSubCategoryObject = UComposableCameraPatchTypeAsset::StaticClass();
		UEdGraphPin* SourceOutPin = SourceNode->CreatePin(EGPD_Output, PatchPinType, TEXT("OutPatch"));

		PatchPin = PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset);
		SourceOutPin->MakeLinkTo(PatchPin);
		PatchNode->PinConnectionListChanged(PatchPin);

		TestEqual(TEXT("Linked AddCameraPatch clears dynamic pins and does not resurrect DefaultObject"),
			PatchNode->GetDynamicParameterPinNames().Num(), 0);
		TestEqual(TEXT("Linked AddCameraPatch clears UserOverrideNames"),
			PatchNode->GetUserOverrideNames().Num(), 0);

		PatchPin = PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset);
		PatchPin->DefaultObject = PatchAsset.Get();
		PatchNode->ReconstructNode();
		PatchNode->PreloadRequiredAssets();
		PatchPin = PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset);
		PatchNode->PinDefaultValueChanged(PatchPin);
		TestEqual(TEXT("Linked AddCameraPatch stays cleared across Reconstruct/Preload/DefaultValueChanged"),
			PatchNode->GetDynamicParameterPinNames().Num(), 0);

		PatchPin = PatchNode->FindPinChecked(UK2Node_AddCameraPatch::PN_PatchAsset);
		PatchPin->DefaultObject = PatchAsset.Get();
		PatchPin->BreakAllPinLinks();
		PatchNode->PinConnectionListChanged(PatchPin);
		TestEqual(TEXT("Unlinked AddCameraPatch restores required dynamic pin from DefaultObject"),
			PatchNode->GetDynamicParameterPinNames().Num(), 1);
		TestNotNull(TEXT("Restored ShakeAmp pin exists"),
			PatchNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("ShakeAmp")), EGPD_Input));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4HasAnyModifiedPinDefaultObjectAndSplitStructTest,
	"ComposableCameraSystem.Batch4.Uncooked.HasAnyModifiedPinDefaultObjectAndSplitStruct",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4HasAnyModifiedPinDefaultObjectAndSplitStructTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ModifiedPinDefault")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	UEdGraphNode* TestNode = NewObject<UEdGraphNode>(Graph);
	Graph->AddNode(TestNode, false, false);

	// 1. Object pin with non-null authored default (DataTable required Object pin).
	{
		TStrongObjectPtr<UObject> DefaultObj(NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CCSDefaultObjA")));
		TStrongObjectPtr<UObject> OtherObj(NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CCSDefaultObjB")));

		FEdGraphPinType ObjPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Object, nullptr, nullptr);
		UEdGraphPin* ObjPin = TestNode->CreatePin(EGPD_Input, ObjPinType, TEXT("RequiredObj"));

		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*ObjPin, TestNode, EComposableCameraPinType::Object, nullptr, nullptr,
			DefaultObj->GetPathName(), /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);

		TestTrue(TEXT("Object pin seeded DefaultObject"), ObjPin->DefaultObject == DefaultObj.Get());
		TestEqual(TEXT("Object pin seeded AutogeneratedDefaultValue with path"),
			ObjPin->AutogeneratedDefaultValue, DefaultObj->GetPathName());
		TestFalse(TEXT("Untouched non-null Object pin is NOT considered modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ObjPin));

		// Clearing to None must register as modified so explicit None override is emitted.
		ObjPin->DefaultObject = nullptr;
		ObjPin->DefaultValue.Reset();
		TestTrue(TEXT("Object pin cleared to None IS considered modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ObjPin));

		// Switching to another object must register as modified.
		ObjPin->DefaultObject = OtherObj.Get();
		TestTrue(TEXT("Object pin changed to different object IS considered modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ObjPin));

		// Restoring original default object returns to unmodified.
		ObjPin->DefaultObject = DefaultObj.Get();
		TestFalse(TEXT("Object pin restored to default object is NOT modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ObjPin));
	}

	// 2. Split FVector pin with non-zero authored default (10, 20, 30).
	{
		FEdGraphPinType VecPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Vector3D, TBaseStructure<FVector>::Get(), nullptr);
		UEdGraphPin* VecPin = TestNode->CreatePin(EGPD_Input, VecPinType, TEXT("OffsetVec"));

		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*VecPin, TestNode, EComposableCameraPinType::Vector3D, TBaseStructure<FVector>::Get(), nullptr,
			TEXT("(X=10.0,Y=20.0,Z=30.0)"), /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);

		GetDefault<UEdGraphSchema_K2>()->SplitPin(VecPin, /*bNotify=*/false);
		if (!TestEqual(TEXT("FVector split into 3 sub-pins"), VecPin->SubPins.Num(), 3)) return false;

		TestFalse(TEXT("Untouched split FVector with non-zero default is NOT modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(VecPin));

		// Edit Y sub-pin.
		VecPin->SubPins[1]->DefaultValue = TEXT("25.0");
		TestTrue(TEXT("Edited split FVector sub-pin IS modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(VecPin));

		// Restore Y, then explicitly zero X (from 10.0 to 0.0) -> must detect edit!
		VecPin->SubPins[1]->DefaultValue = TEXT("20.0");
		VecPin->SubPins[0]->DefaultValue = TEXT("0.0");
		TestTrue(TEXT("Zeroing non-zero split FVector X sub-pin IS modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(VecPin));
	}

	// 3. Split FRotator pin with non-zero authored default (Pitch=15, Yaw=45, Roll=5).
	{
		FEdGraphPinType RotPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Rotator, TBaseStructure<FRotator>::Get(), nullptr);
		UEdGraphPin* RotPin = TestNode->CreatePin(EGPD_Input, RotPinType, TEXT("OffsetRot"));

		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*RotPin, TestNode, EComposableCameraPinType::Rotator, TBaseStructure<FRotator>::Get(), nullptr,
			TEXT("(Pitch=15.0,Yaw=45.0,Roll=5.0)"), /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);

		GetDefault<UEdGraphSchema_K2>()->SplitPin(RotPin, /*bNotify=*/false);
		if (!TestEqual(TEXT("FRotator split into 3 sub-pins"), RotPin->SubPins.Num(), 3)) return false;

		TestFalse(TEXT("Untouched split FRotator with non-zero default is NOT modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(RotPin));

		RotPin->SubPins[2]->DefaultValue = TEXT("90.0");
		TestTrue(TEXT("Edited split FRotator Yaw sub-pin IS modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(RotPin));
	}

	// 4. Split FVector2D pin with non-zero authored default (3, 7).
	{
		FEdGraphPinType Vec2PinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Vector2D, TBaseStructure<FVector2D>::Get(), nullptr);
		UEdGraphPin* Vec2Pin = TestNode->CreatePin(EGPD_Input, Vec2PinType, TEXT("Offset2D"));

		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*Vec2Pin, TestNode, EComposableCameraPinType::Vector2D, TBaseStructure<FVector2D>::Get(), nullptr,
			TEXT("(X=3.0,Y=7.0)"), /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);

		GetDefault<UEdGraphSchema_K2>()->SplitPin(Vec2Pin, /*bNotify=*/false);
		if (!TestEqual(TEXT("FVector2D split into 2 sub-pins"), Vec2Pin->SubPins.Num(), 2)) return false;

		TestFalse(TEXT("Untouched split FVector2D with non-zero default is NOT modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(Vec2Pin));

		Vec2Pin->SubPins[0]->DefaultValue = TEXT("4.0");
		TestTrue(TEXT("Edited split FVector2D X sub-pin IS modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(Vec2Pin));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4AddCameraActionClearPinClearsCachedAssetTest,
	"ComposableCameraSystem.Batch4.Uncooked.AddCameraActionClearPinClearsCachedAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4AddCameraActionClearPinClearsCachedAssetTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ClearActionPin")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
	ActionAsset->ActionTemplate = NewObject<UComposableCameraMoveToAction>(ActionAsset.Get());

	UK2Node_AddCameraAction* ActionNode = NewObject<UK2Node_AddCameraAction>(Graph);
	Graph->AddNode(ActionNode, false, false);
	ActionNode->PostPlacedNewNode();
	ActionNode->AllocateDefaultPins();

	UEdGraphPin* AssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"));
	AssetPin->DefaultObject = ActionAsset.Get();
	ActionNode->PinDefaultValueChanged(AssetPin);
	TestNotNull(TEXT("Dynamic TargetPosition pin exists when ActionAsset is set"),
		ActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input));

	// Clear DefaultObject and DefaultValue directly, then reconstruct without RefreshAsset.
	AssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"));
	AssetPin->DefaultObject = nullptr;
	AssetPin->DefaultValue.Reset();
	ActionNode->ReconstructNode();

	TestNull(TEXT("Dynamic TargetPosition pin removed when ActionAsset pin is cleared and reconstructed"),
		ActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPosition")), EGPD_Input));
	TestEqual(TEXT("Node title reverted to generic Add Camera Action"),
		ActionNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString(), FString(TEXT("Add Camera Action")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4LinkedSplitOptionalOverrideSurvivesReconstructTest,
	"ComposableCameraSystem.Batch4.Uncooked.LinkedSplitOptionalOverrideSurvivesReconstruct",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4LinkedSplitOptionalOverrideSurvivesReconstructTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4LinkedSplitOverride")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter OptVec;
		OptVec.ParameterName = TEXT("CameraOffset");
		OptVec.PinType = EComposableCameraPinType::Vector3D;
		OptVec.StructType = TBaseStructure<FVector>::Get();
		OptVec.bRequired = false;
		TypeAsset->ExposedParameters.Add(OptVec);
	}

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();

	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));
	CamNode->AddOverridePin(TEXT("CameraOffset"));

	UEdGraphPin* OffsetPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input);
	if (!TestNotNull(TEXT("Optional CameraOffset pin created"), OffsetPin)) return false;

	GetDefault<UEdGraphSchema_K2>()->SplitPin(OffsetPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("CameraOffset split into 3 sub-pins"), OffsetPin->SubPins.Num(), 3)) return false;

	// Wire only SubPins[0] (root pin LinkedTo remains empty).
	UEdGraphNode* ValueSource = NewObject<UEdGraphNode>(Graph);
	Graph->AddNode(ValueSource, false, false);
	UEdGraphPin* ValueOutPin = ValueSource->CreatePin(EGPD_Output, OffsetPin->SubPins[0]->PinType, TEXT("OutX"));
	ValueOutPin->MakeLinkTo(OffsetPin->SubPins[0]);
	TestTrue(TEXT("Root pin itself has 0 direct links"), OffsetPin->LinkedTo.IsEmpty());

	// Clear UserOverrideNames via reflection so ReallocatePinsDuringReconstruction must re-discover
	// the linked split optional override via HasAnyPinLink(OldPin).
	if (FArrayProperty* OverridesProp = FindFProperty<FArrayProperty>(CamNode->GetClass(), TEXT("UserOverrideNames")))
	{
		FScriptArrayHelper Helper(OverridesProp, OverridesProp->ContainerPtrToValuePtr<void>(CamNode));
		Helper.EmptyValues();
	}

	CamNode->ReconstructNode();

	TestTrue(TEXT("Linked split optional override re-added to UserOverrideNames"),
		CamNode->GetUserOverrideNames().Contains(TEXT("CameraOffset")));
	UEdGraphPin* ReconstructedOffset = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input);
	if (!TestNotNull(TEXT("CameraOffset pin survived reconstruction"), ReconstructedOffset)) return false;
	if (!TestEqual(TEXT("CameraOffset remained split with 3 sub-pins"), ReconstructedOffset->SubPins.Num(), 3)) return false;
	TestTrue(TEXT("SubPin[0] wire link survived reconstruction"),
		ReconstructedOffset->SubPins[0]->LinkedTo.Contains(ValueOutPin));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4ExpandNodeEmitsResetParameterBlockBeforeAndAfterTest,
	"ComposableCameraSystem.Batch4.Uncooked.ExpandNodeEmitsResetParameterBlockBeforeAndAfter",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4ExpandNodeEmitsResetParameterBlockBeforeAndAfterTest::RunTest(const FString&)
{
	UFunction* ResetFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ResetParameterBlock));
	if (!TestNotNull(TEXT("UComposableCameraBlueprintLibrary::ResetParameterBlock UFunction exists"), ResetFn)) return false;

	auto VerifyResetBracketsTarget = [this, ResetFn](UBlueprint* BP, const TCHAR* Label, FName TargetFnName) -> bool
	{
		FKismetEditorUtilities::CompileBlueprint(BP);
		if (!TestEqual(FString::Printf(TEXT("%s compiled with BS_UpToDate"), Label),
			static_cast<int32>(BP->Status), static_cast<int32>(BS_UpToDate)))
		{
			return false;
		}
		UBlueprintGeneratedClass* GenClass = Cast<UBlueprintGeneratedClass>(BP->GeneratedClass);
		if (!TestNotNull(FString::Printf(TEXT("%s has GeneratedClass"), Label), GenClass)) return false;
		UFunction* UberFunc = GenClass->UberGraphFunction;
		if (!TestNotNull(FString::Printf(TEXT("%s has UberGraphFunction"), Label), UberFunc)) return false;
		UFunction* TargetFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(TargetFnName);
		if (!TestNotNull(FString::Printf(TEXT("%s target UFunction found"), Label), TargetFn)) return false;

		TArray<int32> ResetOffsets;
		TArray<int32> TargetOffsets;
		FindFunctionCallBytecodeOffsets(UberFunc, ResetFn, ResetOffsets);
		FindFunctionCallBytecodeOffsets(UberFunc, TargetFn, TargetOffsets);

		if (!TestEqual(FString::Printf(TEXT("%s emitted 1 target call"), Label), TargetOffsets.Num(), 1)) return false;
		if (!TestTrue(FString::Printf(TEXT("%s emitted >= 2 ResetParameterBlock calls"), Label), ResetOffsets.Num() >= 2)) return false;

		const int32 TargetPos = TargetOffsets[0];
		const bool bHasResetBefore = ResetOffsets.ContainsByPredicate([TargetPos](int32 Pos) { return Pos < TargetPos; });
		const bool bHasResetAfter = ResetOffsets.ContainsByPredicate([TargetPos](int32 Pos) { return Pos > TargetPos; });
		TestTrue(FString::Printf(TEXT("%s emits ResetParameterBlock BEFORE target call"), Label), bHasResetBefore);
		TestTrue(FString::Printf(TEXT("%s emits ResetParameterBlock AFTER target call"), Label), bHasResetAfter);
		return bHasResetBefore && bHasResetAfter;
	};

	// 1. UK2Node_ActivateComposableCamera
	{
		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ResetActivate")));
		UEdGraph* Graph = BP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(BP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_ActivateComposableCamera* Node = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->GetExecPin());

		if (!VerifyResetBracketsTarget(BP.Get(), TEXT("ActivateComposableCamera"),
			GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ActivateComposableCameraFromTypeAsset)))
		{
			return false;
		}
	}

	// 2. UK2Node_ActivateComposableCameraFromDataTable
	{
		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ResetDataTable")));
		UEdGraph* Graph = BP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(BP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_ActivateComposableCameraFromDataTable* Node = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->GetExecPin());

		if (!VerifyResetBracketsTarget(BP.Get(), TEXT("ActivateFromDataTable"),
			GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ActivateComposableCameraFromDataTable)))
		{
			return false;
		}
	}

	// 3. UK2Node_AddCameraPatch
	{
		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ResetPatch")));
		UEdGraph* Graph = BP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(BP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_AddCameraPatch* Node = NewObject<UK2Node_AddCameraPatch>(Graph);
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->GetExecPin());

		if (!VerifyResetBracketsTarget(BP.Get(), TEXT("AddCameraPatch"),
			GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddCameraPatch)))
		{
			return false;
		}
	}

	// 4. UK2Node_AddCameraAction
	{
		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ResetAction")));
		UEdGraph* Graph = BP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(BP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_AddCameraAction* Node = NewObject<UK2Node_AddCameraAction>(Graph);
		Graph->AddNode(Node, false, false);
		Node->PostPlacedNewNode();
		Node->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Node->GetExecPin());

		if (!VerifyResetBracketsTarget(BP.Get(), TEXT("AddCameraAction"),
			GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddActionFromAsset)))
		{
			return false;
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4DataTableInvalidRowNoDoubleReconstructOrPassiveDirtyTest,
	"ComposableCameraSystem.Batch4.Uncooked.DataTableInvalidRowNoDoubleReconstructOrPassiveDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4DataTableInvalidRowNoDoubleReconstructOrPassiveDirtyTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter ReqParam;
		ReqParam.ParameterName = TEXT("Distance");
		ReqParam.PinType = EComposableCameraPinType::Float;
		ReqParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(ReqParam);
	}

	TStrongObjectPtr<UDataTable> TableA(NewObject<UDataTable>(GetTransientPackage()));
	TableA->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
	{
		FComposableCameraParameterTableRow Row;
		Row.CameraType = TypeAsset.Get();
		TableA->AddRow(TEXT("ShotA"), Row);
	}

	TStrongObjectPtr<UDataTable> TableB(NewObject<UDataTable>(GetTransientPackage()));
	TableB->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
	{
		FComposableCameraParameterTableRow Row;
		Row.CameraType = TypeAsset.Get();
		TableB->AddRow(TEXT("ShotB"), Row);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4DTInvalidRow")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	UK2Node_ActivateComposableCameraFromDataTable* DTNode = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
	Graph->AddNode(DTNode, false, false);
	DTNode->PostPlacedNewNode();
	DTNode->AllocateDefaultPins();

	UEdGraphPin* DTPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName);
	DTPin->DefaultObject = TableA.Get();
	DTNode->PinDefaultValueChanged(DTPin);

	UEdGraphPin* RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
	RowPin->DefaultValue = TEXT("ShotA");
	DTNode->PinDefaultValueChanged(RowPin);
	TestEqual(TEXT("Required Distance pin materialized for ShotA"), DTNode->GetDynamicParameterPinNames().Num(), 1);

	// Compile BP so status is BS_UpToDate.
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	TestEqual(TEXT("Blueprint compiled to BS_UpToDate"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));

	// Passive watch: remove ShotA from TableA (EmptyTable avoids UE5.6 UDataTable::RemoveRow
	// engine assertion in HandleDataTableChanged(RowName) -> RowMap[RowName]) and broadcast.
	// Must clear RowName to None and drop dynamic pins WITHOUT dirtying the Blueprint!
	TableA->EmptyTable();
	TableA->OnDataTableChanged().Broadcast();

	RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
	{
		const FString PassiveCleared = RowPin->GetDefaultAsString();
		TestTrue(TEXT("Passive DataTable change cleared invalid RowName to None/empty"),
			PassiveCleared.IsEmpty() || PassiveCleared == FName(NAME_None).ToString());
	}
	TestEqual(TEXT("Passive DataTable change cleared dynamic pins"),
		DTNode->GetDynamicParameterPinNames().Num(), 0);
	TestEqual(TEXT("Passive DataTable change did NOT dirty Blueprint"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));

	// Active edit: assign TableB with ShotB, then swap to TableA (which lacks ShotB).
	DTPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName);
	DTPin->DefaultObject = TableB.Get();
	DTNode->PinDefaultValueChanged(DTPin);
	RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
	RowPin->DefaultValue = TEXT("ShotB");
	DTNode->PinDefaultValueChanged(RowPin);
	TestEqual(TEXT("ShotB materialized dynamic pin"), DTNode->GetDynamicParameterPinNames().Num(), 1);

	// Count graph notifications during active DataTable swap to verify no re-entrant double-reconstruct.
	int32 GraphChangeCount = 0;
	FDelegateHandle GraphChangedHandle = Graph->AddOnGraphChangedHandler(
		FOnGraphChanged::FDelegate::CreateLambda([&GraphChangeCount](const FEdGraphEditAction&)
		{
			++GraphChangeCount;
		}));

	DTPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName);
	DTPin->DefaultObject = TableA.Get();
	DTNode->PinDefaultValueChanged(DTPin);
	Graph->RemoveOnGraphChangedHandler(GraphChangedHandle);

	RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
	{
		const FString SwapCleared = RowPin->GetDefaultAsString();
		TestTrue(TEXT("Swapping DataTable cleared invalid RowName to None/empty"),
			SwapCleared.IsEmpty() || SwapCleared == FName(NAME_None).ToString());
	}
	TestEqual(TEXT("Swapping DataTable cleared dynamic pins"),
		DTNode->GetDynamicParameterPinNames().Num(), 0);
	TestTrue(TEXT("Swapping DataTable reconstructed at most once (no re-entrant double reconstruct)"),
		GraphChangeCount <= 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4HasNativeMakeSplitStructPinCompilesAndPreservesSubPinsTest,
	"ComposableCameraSystem.Batch4.Uncooked.HasNativeMakeSplitStructPinCompilesAndPreservesSubPins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4HasNativeMakeSplitStructPinCompilesAndPreservesSubPinsTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4HasNativeMakeSplit")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	// Expose three HasNativeMake structs on TypeAsset:
	// 1) FDateTime (wired Year sub-pin + edited Month literal)
	// 2) FSoftObjectPath (edited literal PathString sub-pin with sentinel value)
	// 3) FBox2D (recursively split nested FVector2D Min sub-pin: wired Min_X + edited Min_Y)
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter DateParam;
		DateParam.ParameterName = TEXT("TargetDate");
		DateParam.PinType = EComposableCameraPinType::Struct;
		DateParam.StructType = TBaseStructure<FDateTime>::Get();
		DateParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(DateParam);

		FComposableCameraExposedParameter SoftPathParam;
		SoftPathParam.ParameterName = TEXT("TargetPath");
		SoftPathParam.PinType = EComposableCameraPinType::Struct;
		SoftPathParam.StructType = TBaseStructure<FSoftObjectPath>::Get();
		SoftPathParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(SoftPathParam);

		FComposableCameraExposedParameter BoundsParam;
		BoundsParam.ParameterName = TEXT("TargetBounds");
		BoundsParam.PinType = EComposableCameraPinType::Struct;
		BoundsParam.StructType = TBaseStructure<FBox2D>::Get();
		BoundsParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(BoundsParam);
	}

	int32 EventY = 0;
	UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
		Blueprint.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());

	UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(AssetPin);

	const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();

	// 1. Split FDateTime -> wire Year to MakeLiteralInt(2026) and edit Month to "12".
	UEdGraphPin* DatePin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetDate")), EGPD_Input);
	if (!TestNotNull(TEXT("TargetDate pin materialized"), DatePin)) return false;
	Schema->SplitPin(DatePin, /*bNotify=*/false);
	if (!TestTrue(TEXT("FDateTime split into >= 3 sub-pins"), DatePin->SubPins.Num() >= 3)) return false;

	UK2Node_CallFunction* YearLiteralNode = NewObject<UK2Node_CallFunction>(Graph);
	Graph->AddNode(YearLiteralNode, false, false);
	YearLiteralNode->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, MakeLiteralInt)));
	YearLiteralNode->AllocateDefaultPins();
	YearLiteralNode->FindPinChecked(TEXT("Value"))->DefaultValue = TEXT("2026");

	UEdGraphPin* YearSubPin = nullptr;
	UEdGraphPin* MonthSubPin = nullptr;
	for (UEdGraphPin* Sub : DatePin->SubPins)
	{
		if (Sub && Sub->PinName.ToString().EndsWith(TEXT("_Year")))
		{
			YearSubPin = Sub;
		}
		else if (Sub && Sub->PinName.ToString().EndsWith(TEXT("_Month")))
		{
			MonthSubPin = Sub;
		}
	}
	if (!TestNotNull(TEXT("FDateTime Year sub-pin found"), YearSubPin)) return false;
	if (!TestNotNull(TEXT("FDateTime Month sub-pin found"), MonthSubPin)) return false;
	YearLiteralNode->GetReturnValuePin()->MakeLinkTo(YearSubPin);
	MonthSubPin->DefaultValue = TEXT("12");

	// 2. Split FSoftObjectPath -> edit PathString literal (unwired) to a sentinel string.
	const FString SentinelPath(TEXT("/Game/CCS/Batch4SentinelAsset.Batch4SentinelAsset"));
	UEdGraphPin* SoftPathPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetPath")), EGPD_Input);
	if (!TestNotNull(TEXT("TargetPath pin materialized"), SoftPathPin)) return false;
	Schema->SplitPin(SoftPathPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("FSoftObjectPath split into 1 PathString sub-pin"), SoftPathPin->SubPins.Num(), 1)) return false;
	SoftPathPin->SubPins[0]->DefaultValue = SentinelPath;

	// 3. Split FBox2D -> recursively split Min (FVector2D) -> wire Min_X to MakeLiteralDouble(12.5) and edit Min_Y to "42.0".
	UEdGraphPin* BoundsPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("TargetBounds")), EGPD_Input);
	if (!TestNotNull(TEXT("TargetBounds pin materialized"), BoundsPin)) return false;
	Schema->SplitPin(BoundsPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("FBox2D split into 2 sub-pins (Min, Max)"), BoundsPin->SubPins.Num(), 2)) return false;
	UEdGraphPin* BoundsMinPin = BoundsPin->SubPins[0];
	Schema->SplitPin(BoundsMinPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("FBox2D.Min recursively split into 2 sub-pins (X, Y)"), BoundsMinPin->SubPins.Num(), 2)) return false;

	UK2Node_CallFunction* MinXLiteralNode = NewObject<UK2Node_CallFunction>(Graph);
	Graph->AddNode(MinXLiteralNode, false, false);
	MinXLiteralNode->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, MakeLiteralDouble)));
	MinXLiteralNode->AllocateDefaultPins();
	MinXLiteralNode->FindPinChecked(TEXT("Value"))->DefaultValue = TEXT("12.5");
	MinXLiteralNode->GetReturnValuePin()->MakeLinkTo(BoundsMinPin->SubPins[0]);
	BoundsMinPin->SubPins[1]->DefaultValue = TEXT("42.0");

	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	if (!TestEqual(TEXT("Blueprint with HasNativeMake split struct pins compiled cleanly"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate)))
	{
		return false;
	}

	UBlueprintGeneratedClass* GenClass = Cast<UBlueprintGeneratedClass>(Blueprint->GeneratedClass);
	if (!TestNotNull(TEXT("GeneratedClass exists"), GenClass)) return false;
	UFunction* UberFunc = GenClass->UberGraphFunction;
	if (!TestNotNull(TEXT("UberGraphFunction exists"), UberFunc)) return false;

	UFunction* MakeDateTimeFn = UKismetMathLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, MakeDateTime));
	UFunction* MakeLiteralIntFn = UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, MakeLiteralInt));
	UFunction* MakeSoftObjectPathFn = UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, MakeSoftObjectPath));
	UFunction* MakeBox2DFn = UKismetMathLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, MakeBox2D));
	UFunction* MakeVector2DFn = UKismetMathLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetMathLibrary, MakeVector2D));
	UFunction* MakeLiteralDoubleFn = UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, MakeLiteralDouble));
	UFunction* WildcardSetterFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, SetParameterBlockValue));

	TArray<int32> Offsets;
	FindFunctionCallBytecodeOffsets(UberFunc, MakeDateTimeFn, Offsets);
	TestEqual(TEXT("Compiled bytecode invokes UKismetMathLibrary::MakeDateTime"), Offsets.Num(), 1);

	FindFunctionCallBytecodeOffsets(UberFunc, MakeLiteralIntFn, Offsets);
	TestEqual(TEXT("Wired FDateTime Year sub-pin survived into MakeDateTime (MakeLiteralInt not pruned)"), Offsets.Num(), 1);

	FindFunctionCallBytecodeOffsets(UberFunc, MakeSoftObjectPathFn, Offsets);
	TestEqual(TEXT("Compiled bytecode invokes UKismetSystemLibrary::MakeSoftObjectPath"), Offsets.Num(), 1);

	// Verify the edited PathString literal sentinel survived into EX_StringConst bytecode.
	const FTCHARToUTF8 SentinelAnsi(*SentinelPath);
	const int32 SentinelLen = SentinelAnsi.Length();
	bool bFoundSentinelString = false;
	const TArray<uint8>& Script = UberFunc->Script;
	for (int32 Idx = 0; Idx + SentinelLen <= Script.Num(); ++Idx)
	{
		if (FMemory::Memcmp(&Script[Idx], SentinelAnsi.Get(), SentinelLen) == 0)
		{
			bFoundSentinelString = true;
			break;
		}
	}
	TestTrue(TEXT("Edited FSoftObjectPath PathString sub-pin literal survived into compiled bytecode"), bFoundSentinelString);

	FindFunctionCallBytecodeOffsets(UberFunc, MakeBox2DFn, Offsets);
	TestEqual(TEXT("Compiled bytecode invokes UKismetMathLibrary::MakeBox2D"), Offsets.Num(), 1);

	FindFunctionCallBytecodeOffsets(UberFunc, MakeVector2DFn, Offsets);
	TestEqual(TEXT("Recursively split FBox2D.Min invokes UKismetMathLibrary::MakeVector2D"), Offsets.Num(), 1);

	FindFunctionCallBytecodeOffsets(UberFunc, MakeLiteralDoubleFn, Offsets);
	TestEqual(TEXT("Wired nested FBox2D.Min.X sub-pin survived into MakeVector2D (MakeLiteralDouble not pruned)"), Offsets.Num(), 1);

	FindFunctionCallBytecodeOffsets(UberFunc, WildcardSetterFn, Offsets);
	TestEqual(TEXT("All 3 HasNativeMake split struct pins emitted SetParameterBlockValue calls"), Offsets.Num(), 3);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4PlayCutsceneSequenceIsLatentForMacrosTest,
	"ComposableCameraSystem.Batch4.Uncooked.PlayCutsceneSequenceIsLatentForMacros",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4PlayCutsceneSequenceIsLatentForMacrosTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4PlayCutsceneLatent")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;

	UEdGraph* MacroGraph = FBlueprintEditorUtils::CreateNewGraph(
		Blueprint.Get(),
		TEXT("TestCutsceneMacro"),
		UEdGraph::StaticClass(),
		UEdGraphSchema_K2::StaticClass());
	FBlueprintEditorUtils::AddMacroGraph(Blueprint.Get(), MacroGraph, /*bIsUserCreated=*/true, /*SignatureFromClass=*/nullptr);

	UK2Node_PlayCutsceneSequence* CutsceneNode = NewObject<UK2Node_PlayCutsceneSequence>(MacroGraph);
	MacroGraph->AddNode(CutsceneNode, false, false);
	CutsceneNode->PostPlacedNewNode();
	CutsceneNode->AllocateDefaultPins();

	TestTrue(TEXT("UK2Node_PlayCutsceneSequence::IsLatentForMacros() returns true"), CutsceneNode->IsLatentForMacros());
	TestTrue(TEXT("Macro graph containing UK2Node_PlayCutsceneSequence is detected as having latent functions"),
		FBlueprintEditorUtils::CheckIfGraphHasLatentFunctions(MacroGraph));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4RemoveOverridePinRemovesLinkedAndSplitOptionalPinTest,
	"ComposableCameraSystem.Batch4.Uncooked.RemoveOverridePinRemovesLinkedAndSplitOptionalPin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4RemoveOverridePinRemovesLinkedAndSplitOptionalPinTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4RemoveLinkedOverride")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter OptFloat;
		OptFloat.ParameterName = TEXT("OptFloat");
		OptFloat.PinType = EComposableCameraPinType::Float;
		OptFloat.bRequired = false;
		TypeAsset->ExposedParameters.Add(OptFloat);

		FComposableCameraExposedParameter OptVec;
		OptVec.ParameterName = TEXT("OptVec");
		OptVec.PinType = EComposableCameraPinType::Vector3D;
		OptVec.StructType = TBaseStructure<FVector>::Get();
		OptVec.bRequired = false;
		TypeAsset->ExposedParameters.Add(OptVec);
	}

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph, NAME_None, RF_Transactional);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();

	UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(AssetPin);

	CamNode->AddOverridePin(TEXT("OptFloat"));
	CamNode->AddOverridePin(TEXT("OptVec"));

	UEdGraphPin* FloatPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloat")), EGPD_Input);
	UEdGraphPin* VecPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptVec")), EGPD_Input);
	if (!TestNotNull(TEXT("Optional OptFloat pin materialized"), FloatPin)) return false;
	if (!TestNotNull(TEXT("Optional OptVec pin materialized"), VecPin)) return false;

	// Wire OptFloat directly to a peer node.
	UEdGraphNode* FloatSource = NewObject<UEdGraphNode>(Graph, NAME_None, RF_Transactional);
	Graph->AddNode(FloatSource, false, false);
	UEdGraphPin* FloatOutPin = FloatSource->CreatePin(EGPD_Output, FloatPin->PinType, TEXT("OutFloat"));
	FloatOutPin->MakeLinkTo(FloatPin);
	if (!TestTrue(TEXT("Precondition: OptFloat is linked"), FloatPin->LinkedTo.Contains(FloatOutPin))) return false;

	// Split OptVec and wire SubPins[0] (X) to a second peer node.
	GetDefault<UEdGraphSchema_K2>()->SplitPin(VecPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("OptVec split into 3 sub-pins"), VecPin->SubPins.Num(), 3)) return false;

	UEdGraphNode* VecSource = NewObject<UEdGraphNode>(Graph, NAME_None, RF_Transactional);
	Graph->AddNode(VecSource, false, false);
	UEdGraphPin* VecXOutPin = VecSource->CreatePin(EGPD_Output, VecPin->SubPins[0]->PinType, TEXT("OutVecX"));
	VecXOutPin->MakeLinkTo(VecPin->SubPins[0]);
	if (!TestTrue(TEXT("Precondition: OptVec.X sub-pin is linked"), VecPin->SubPins[0]->LinkedTo.Contains(VecXOutPin))) return false;

	// 1. Remove directly linked optional override pin OptFloat.
	CamNode->RemoveOverridePin(TEXT("OptFloat"));

	TestFalse(TEXT("OptFloat removed from UserOverrideNames"),
		CamNode->GetUserOverrideNames().Contains(TEXT("OptFloat")));
	TestNull(TEXT("OptFloat pin removed from node"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloat")), EGPD_Input));
	TestTrue(TEXT("Peer OutFloat link broken after RemoveOverridePin"),
		FloatOutPin->LinkedTo.IsEmpty());
	TestTrue(TEXT("Sibling OptVec override preserved"),
		CamNode->GetUserOverrideNames().Contains(TEXT("OptVec")));

	// Verify Undo restores directly linked OptFloat override pin and peer link.
	if (GEditor && GEditor->Trans)
	{
		TestTrue(TEXT("Undo RemoveOverridePin(OptFloat) succeeds"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restored OptFloat in UserOverrideNames"),
			CamNode->GetUserOverrideNames().Contains(TEXT("OptFloat")));
		UEdGraphPin* RestoredFloatPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloat")), EGPD_Input);
		UEdGraphPin* RestoredFloatOutPin = FloatSource->FindPin(TEXT("OutFloat"), EGPD_Output);
		if (TestNotNull(TEXT("Undo restored OptFloat pin"), RestoredFloatPin)
			&& TestNotNull(TEXT("Undo kept peer OutFloat pin"), RestoredFloatOutPin))
		{
			TestTrue(TEXT("Undo restored OptFloat link to peer"),
				RestoredFloatPin->LinkedTo.Contains(RestoredFloatOutPin));
			TestTrue(TEXT("Undo restored peer link to OptFloat"),
				RestoredFloatOutPin->LinkedTo.Contains(RestoredFloatPin));
		}

		TestTrue(TEXT("Redo RemoveOverridePin(OptFloat) succeeds"), GEditor->RedoTransaction());
		TestFalse(TEXT("Redo removed OptFloat from UserOverrideNames"),
			CamNode->GetUserOverrideNames().Contains(TEXT("OptFloat")));
		TestNull(TEXT("Redo removed OptFloat pin"),
			CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloat")), EGPD_Input));
		UEdGraphPin* RedoFloatOutPin = FloatSource->FindPin(TEXT("OutFloat"), EGPD_Output);
		if (TestNotNull(TEXT("Redo kept peer OutFloat pin"), RedoFloatOutPin))
		{
			TestTrue(TEXT("Redo broke peer OutFloat link"), RedoFloatOutPin->LinkedTo.IsEmpty());
		}
	}

	// 2. Remove split struct optional override pin OptVec (whose SubPins[0] is linked).
	CamNode->RemoveOverridePin(TEXT("OptVec"));

	TestFalse(TEXT("OptVec removed from UserOverrideNames"),
		CamNode->GetUserOverrideNames().Contains(TEXT("OptVec")));
	TestNull(TEXT("OptVec root pin removed from node"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptVec")), EGPD_Input));
	const FString OptVecPrefix = ComposableCameraK2ParameterPins::PinName(TEXT("OptVec")).ToString();
	bool bAnyOptVecSubPinRemains = false;
	for (const UEdGraphPin* Pin : CamNode->Pins)
	{
		if (Pin && Pin->PinName.ToString().StartsWith(OptVecPrefix))
		{
			bAnyOptVecSubPinRemains = true;
			break;
		}
	}
	TestFalse(TEXT("No OptVec split sub-pins remain on node"), bAnyOptVecSubPinRemains);
	UEdGraphPin* CurrentVecXOutPin = VecSource->FindPin(TEXT("OutVecX"), EGPD_Output);
	if (TestNotNull(TEXT("Peer OutVecX pin exists"), CurrentVecXOutPin))
	{
		TestTrue(TEXT("Peer OutVecX link broken after RemoveOverridePin on split struct"),
			CurrentVecXOutPin->LinkedTo.IsEmpty());
	}

	// Verify Undo restores split OptVec pin, its sub-pins, and its sub-pin link.
	if (GEditor && GEditor->Trans)
	{
		TestTrue(TEXT("Undo RemoveOverridePin(OptVec) succeeds"), GEditor->UndoTransaction());
		TestTrue(TEXT("Undo restored OptVec in UserOverrideNames"),
			CamNode->GetUserOverrideNames().Contains(TEXT("OptVec")));
		UEdGraphPin* RestoredVecPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptVec")), EGPD_Input);
		UEdGraphPin* RestoredVecXOutPin = VecSource->FindPin(TEXT("OutVecX"), EGPD_Output);
		if (TestNotNull(TEXT("Undo restored OptVec pin"), RestoredVecPin)
			&& TestEqual(TEXT("Undo restored 3 OptVec sub-pins"), RestoredVecPin->SubPins.Num(), 3)
			&& TestNotNull(TEXT("Undo kept peer OutVecX pin"), RestoredVecXOutPin))
		{
			TestTrue(TEXT("Undo restored OptVec.X sub-pin link to peer"),
				RestoredVecPin->SubPins[0]->LinkedTo.Contains(RestoredVecXOutPin));
			TestTrue(TEXT("Undo restored peer OutVecX link to OptVec.X"),
				RestoredVecXOutPin->LinkedTo.Contains(RestoredVecPin->SubPins[0]));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4AddCameraActionTypedObjectPinCompilesCleanlyTest,
	"ComposableCameraSystem.Batch4.Uncooked.AddCameraActionTypedObjectPinCompilesCleanly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4AddCameraActionTypedObjectPinCompilesCleanlyTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4TypedActionObjPin")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(
		NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
	ActionAsset->ActionTemplate = NewObject<UComposableCameraResetPitchAction>(ActionAsset.Get());

	UK2Node_AddCameraAction* ActionNode = NewObject<UK2Node_AddCameraAction>(Graph);
	Graph->AddNode(ActionNode, false, false);
	ActionNode->PostPlacedNewNode();
	ActionNode->AllocateDefaultPins();

	UEdGraphPin* AssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"));
	AssetPin->DefaultObject = ActionAsset.Get();
	ActionNode->PinDefaultValueChanged(AssetPin);

	UEdGraphPin* RotateActionPin = ActionNode->FindPin(
		ComposableCameraK2ParameterPins::PinName(TEXT("RotateAction")), EGPD_Input);
	UEdGraphPin* InterpolatorPin = ActionNode->FindPin(
		ComposableCameraK2ParameterPins::PinName(TEXT("Interpolator")), EGPD_Input);
	if (!TestNotNull(TEXT("RotateAction dynamic pin materialized"), RotateActionPin)) return false;
	TestNull(TEXT("Instanced Interpolator subobject property is intentionally not exposed as a dynamic pin"), InterpolatorPin);

	const UClass* RotateActionClass = Cast<UClass>(RotateActionPin->PinType.PinSubCategoryObject.Get());
	TestTrue(TEXT("RotateAction pin is a strict UObject subclass (UInputAction)"),
		RotateActionClass != nullptr && RotateActionClass != UObject::StaticClass() && RotateActionClass->IsChildOf(UObject::StaticClass()));

	// Drive typed UObject* subclass wire from a CustomEvent directly into ActionNode.
	UK2Node_CustomEvent* EntryEvent = NewObject<UK2Node_CustomEvent>(Graph);
	Graph->AddNode(EntryEvent, false, false);
	EntryEvent->CustomFunctionName = TEXT("TestAddTypedObjectAction");
	EntryEvent->AllocateDefaultPins();
	UEdGraphPin* OutRotateActionPin = EntryEvent->CreateUserDefinedPin(
		TEXT("InRotateAction"), RotateActionPin->PinType, EGPD_Output);
	if (!TestNotNull(TEXT("CustomEvent RotateAction output pin created"), OutRotateActionPin)) return false;

	EntryEvent->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(ActionNode->GetExecPin());
	OutRotateActionPin->MakeLinkTo(RotateActionPin);

	FCompilerResultsLog CompileResults;
	FKismetEditorUtilities::CompileBlueprint(
		Blueprint.Get(), EBlueprintCompileOptions::SaveIntermediateProducts, &CompileResults);

	TestEqual(TEXT("Blueprint with typed UObject subclass action pins compiled with 0 errors"), CompileResults.NumErrors, 0);
	TestEqual(TEXT("Blueprint status is BS_UpToDate"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));

	// Verify intermediate SetParameterBlockObject node kept Value pin typed as base UObject* (not overwritten to subtype).
	const UFunction* SetObjectFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, SetParameterBlockObject));
	int32 FoundSetObjectNodes = 0;
	for (const TObjectPtr<UEdGraph>& IntermGraph : Blueprint->IntermediateGeneratedGraphs)
	{
		if (!IntermGraph)
		{
			continue;
		}
		for (UEdGraphNode* Node : IntermGraph->Nodes)
		{
			UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node);
			if (CallNode && CallNode->GetTargetFunction() == SetObjectFn)
			{
				++FoundSetObjectNodes;
				UEdGraphPin* ValuePin = CallNode->FindPinChecked(TEXT("Value"));
				TestTrue(TEXT("SetParameterBlockObject Value pin kept base UObject* type"),
					ValuePin->PinType.PinSubCategoryObject.Get() == UObject::StaticClass());
			}
		}
	}
	TestEqual(TEXT("Found 1 expanded SetParameterBlockObject node for RotateAction"),
		FoundSetObjectNodes, 1);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4RemoveAndSwapDynamicPinsLeaveZeroOrphanPinsTest,
	"ComposableCameraSystem.Batch4.Uncooked.RemoveAndSwapDynamicPinsLeaveZeroOrphanPins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4RemoveAndSwapDynamicPinsLeaveZeroOrphanPinsTest::RunTest(const FString&)
{
	auto CountOrphanPins = [](const UEdGraphNode* Node) -> int32
	{
		int32 Count = 0;
		for (const UEdGraphPin* Pin : Node->Pins)
		{
			if (Pin && Pin->bOrphanedPin)
			{
				++Count;
			}
		}
		return Count;
	};

	auto MakeAssetWithDefaults = [](const TCHAR* ReqParamName, const TCHAR* ReqDefault,
		const TCHAR* OptVarName, float OptDefault) -> TStrongObjectPtr<UComposableCameraTypeAsset>
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset.Get());
		Asset->NodeTemplates.Add(FovNode);
		Asset->NodeTemplateGuids.Add(FGuid::NewGuid());
		Asset->NodePinOverrides.SetNum(1);
		{
			FComposableCameraPinOverride Override;
			Override.PinName = TEXT("FieldOfView");
			Override.bHasDefaultOverride = true;
			Override.DefaultValueOverride = ReqDefault;
			Asset->NodePinOverrides[0].Overrides.Add(Override);
		}
		Asset->ExecutionOrder = { 0 };

		FComposableCameraExposedParameter ReqParam;
		ReqParam.ParameterName = ReqParamName;
		ReqParam.PinType = EComposableCameraPinType::Float;
		ReqParam.TargetNodeIndex = 0;
		ReqParam.TargetPinName = TEXT("FieldOfView");
		ReqParam.bRequired = true;
		Asset->ExposedParameters.Add(ReqParam);

		if (OptVarName != nullptr)
		{
			FComposableCameraInternalVariable OptVar;
			OptVar.VariableName = OptVarName;
			OptVar.VariableType = EComposableCameraPinType::Float;
			OptVar.InitialValueString = FString::SanitizeFloat(OptDefault);
			Asset->ExposedVariables.Add(OptVar);
		}
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> AssetA =
		MakeAssetWithDefaults(TEXT("FovA"), TEXT("75.0"), TEXT("OptFloatA"), 42.5f);
	TStrongObjectPtr<UComposableCameraTypeAsset> AssetB =
		MakeAssetWithDefaults(TEXT("FovB"), TEXT("60.0"), TEXT("OptFloatB"), 18.0f);

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ZeroOrphans")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph, NAME_None, RF_Transactional);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();

	UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = AssetA.Get();
	CamNode->PinDefaultValueChanged(AssetPin);

	// Verify required pin seeded both DefaultValue and AutogeneratedDefaultValue.
	UEdGraphPin* FovAPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("FovA")), EGPD_Input);
	if (!TestNotNull(TEXT("FovA required pin materialized"), FovAPin)) return false;
	TestEqual(TEXT("FovA seeded DefaultValue"), FovAPin->DefaultValue, FString(TEXT("75.0")));
	TestEqual(TEXT("FovA seeded AutogeneratedDefaultValue"), FovAPin->AutogeneratedDefaultValue, FString(TEXT("75.0")));

	// 1. Add optional override pin with non-zero default, edit it to another non-zero value, then remove it.
	CamNode->AddOverridePin(TEXT("OptFloatA"));
	UEdGraphPin* OptAPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloatA")), EGPD_Input);
	if (!TestNotNull(TEXT("OptFloatA override pin materialized"), OptAPin)) return false;
	OptAPin->DefaultValue = TEXT("123.5");
	CamNode->RemoveOverridePin(TEXT("OptFloatA"));

	TestNull(TEXT("OptFloatA pin removed after RemoveOverridePin"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloatA")), EGPD_Input));
	TestEqual(TEXT("Removing edited non-zero override pin leaves 0 bOrphanedPins"), CountOrphanPins(CamNode), 0);

	// 2. Swap AssetA -> AssetB while FovA has untouched non-zero default (75.0) -> 0 bOrphanedPins.
	AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = AssetB.Get();
	CamNode->PinDefaultValueChanged(AssetPin);

	TestNull(TEXT("FovA pin dropped on AssetA -> AssetB swap"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("FovA")), EGPD_Input));
	TestNotNull(TEXT("FovB pin materialized after swap"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("FovB")), EGPD_Input));
	TestEqual(TEXT("Swapping AssetA -> AssetB leaves 0 bOrphanedPins"), CountOrphanPins(CamNode), 0);

	// 3. Create an orphaned override pin (edited non-zero value, then removed from AssetB) and clean it up.
	CamNode->AddOverridePin(TEXT("OptFloatB"));
	UEdGraphPin* OptBPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OptFloatB")), EGPD_Input);
	if (!TestNotNull(TEXT("OptFloatB override pin materialized"), OptBPin)) return false;
	OptBPin->DefaultValue = TEXT("99.25");
	AssetB->ExposedVariables.Reset();
	CamNode->ReconstructNode();
	TestTrue(TEXT("Precondition: edited deleted override produced an orphan pin before cleanup"), CountOrphanPins(CamNode) > 0);

	CamNode->CleanUpOrphanOverrides();
	TestEqual(TEXT("CleanUpOrphanOverrides leaves 0 bOrphanedPins"), CountOrphanPins(CamNode), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4EnumPinNormalizesEmptyNumericAndErrorsOnInvalidTest,
	"ComposableCameraSystem.Batch4.Uncooked.EnumPinNormalizesEmptyNumericAndErrorsOnInvalid",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4EnumPinNormalizesEmptyNumericAndErrorsOnInvalidTest::RunTest(const FString&)
{
	UEnum* PinTypeEnum = StaticEnum<EComposableCameraPinType>();
	if (!TestNotNull(TEXT("EComposableCameraPinType UEnum exists"), PinTypeEnum)) return false;

	const FString ExpectedIndex0Name = PinTypeEnum->GetNameStringByIndex(0);
	const FString ExpectedFloatName = PinTypeEnum->GetNameStringByValue(static_cast<int64>(EComposableCameraPinType::Float));
	const FString ExpectedDoubleName = PinTypeEnum->GetNameStringByValue(static_cast<int64>(EComposableCameraPinType::Double));

	// 1. FormatCameraDefaultForK2Pin & AssignK2PinDefaultFromCameraString normalization.
	{
		FString Formatted;
		TestTrue(TEXT("Empty enum default formats to index 0"),
			ComposableCameraK2ParameterPins::FormatCameraDefaultForK2Pin(
				EComposableCameraPinType::Enum, nullptr, PinTypeEnum, TEXT(""), Formatted));
		TestEqual(TEXT("Empty enum formatted name equals GetNameStringByIndex(0)"), Formatted, ExpectedIndex0Name);

		const FString FloatNumericStr = FString::FromInt(static_cast<int32>(EComposableCameraPinType::Float));
		TestTrue(TEXT("Numeric enum string formats to enumerator name"),
			ComposableCameraK2ParameterPins::FormatCameraDefaultForK2Pin(
				EComposableCameraPinType::Enum, nullptr, PinTypeEnum, FloatNumericStr, Formatted));
		TestEqual(TEXT("Numeric enum string resolved to Float name"), Formatted, ExpectedFloatName);

		TestTrue(TEXT("Scoped enum name formats to short enumerator name"),
			ComposableCameraK2ParameterPins::FormatCameraDefaultForK2Pin(
				EComposableCameraPinType::Enum, nullptr, PinTypeEnum, TEXT("EComposableCameraPinType::Double"), Formatted));
		TestEqual(TEXT("Scoped enum name resolved to Double"), Formatted, ExpectedDoubleName);

		TStrongObjectPtr<UEdGraph> TempGraph(NewObject<UEdGraph>(GetTransientPackage()));
		TempGraph->Schema = UEdGraphSchema_K2::StaticClass();
		UEdGraphNode* TempNode = NewObject<UEdGraphNode>(TempGraph.Get());
		TempGraph->AddNode(TempNode, false, false);
		const FEdGraphPinType EnumPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Enum, nullptr, PinTypeEnum);

		UEdGraphPin* EmptySeedPin = TempNode->CreatePin(EGPD_Input, EnumPinType, TEXT("EmptyEnumPin"));
		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*EmptySeedPin, TempNode, EComposableCameraPinType::Enum, nullptr, PinTypeEnum,
			TEXT(""), /*bSeedAutogeneratedDefault=*/true);
		TestEqual(TEXT("AssignK2PinDefaultFromCameraString seeds empty enum DefaultValue to index 0"),
			EmptySeedPin->DefaultValue, ExpectedIndex0Name);
		TestEqual(TEXT("AssignK2PinDefaultFromCameraString seeds empty enum AutogeneratedDefaultValue to index 0"),
			EmptySeedPin->AutogeneratedDefaultValue, ExpectedIndex0Name);

		UEdGraphPin* NumericSeedPin = TempNode->CreatePin(EGPD_Input, EnumPinType, TEXT("NumericEnumPin"));
		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*NumericSeedPin, TempNode, EComposableCameraPinType::Enum, nullptr, PinTypeEnum,
			FloatNumericStr, /*bSeedAutogeneratedDefault=*/true);
		TestEqual(TEXT("AssignK2PinDefaultFromCameraString normalizes numeric enum default"),
			NumericSeedPin->DefaultValue, ExpectedFloatName);
	}

	// 2. Blueprint compilation: empty/numeric defaults produce valid MakeLiteralByte enumerators (never 255);
	//    invalid enumerator string and null UEnum both emit compile errors.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		FComposableCameraExposedParameter EnumParam;
		EnumParam.ParameterName = TEXT("Mode");
		EnumParam.PinType = EComposableCameraPinType::Enum;
		EnumParam.EnumType = PinTypeEnum;
		EnumParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(EnumParam);

		TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4EnumCompile")));
		if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
		UEdGraph* Graph = Blueprint->UbergraphPages[0];

		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
			Blueprint.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());

		UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
		AssetPin->DefaultObject = TypeAsset.Get();
		CamNode->PinDefaultValueChanged(AssetPin);

		UEdGraphPin* ModePin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Mode")), EGPD_Input);
		if (!TestNotNull(TEXT("Mode enum pin created"), ModePin)) return false;
		TestEqual(TEXT("Unauthored enum pin defaulted to index 0 name"), ModePin->DefaultValue, ExpectedIndex0Name);

		const UFunction* MakeLiteralByteFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
			GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, MakeLiteralByte));

		auto FindMakeLiteralByteDefault = [MakeLiteralByteFn](UBlueprint* BP, FString& OutDefault) -> bool
		{
			for (const TObjectPtr<UEdGraph>& IntermGraph : BP->IntermediateGeneratedGraphs)
			{
				if (!IntermGraph)
				{
					continue;
				}
				for (UEdGraphNode* Node : IntermGraph->Nodes)
				{
					UK2Node_CallFunction* CallNode = Cast<UK2Node_CallFunction>(Node);
					if (CallNode && CallNode->GetTargetFunction() == MakeLiteralByteFn)
					{
						OutDefault = CallNode->FindPinChecked(TEXT("Value"))->DefaultValue;
						return true;
					}
				}
			}
			return false;
		};

		// Case A: Manually empty pin default still resolves cleanly to index 0 (never silent 255).
		ModePin->DefaultValue.Empty();
		{
			FCompilerResultsLog Results;
			FKismetEditorUtilities::CompileBlueprint(
				Blueprint.Get(), EBlueprintCompileOptions::SaveIntermediateProducts, &Results);
			TestEqual(TEXT("Empty enum pin compiles with 0 errors"), Results.NumErrors, 0);
			TestEqual(TEXT("Empty enum pin status BS_UpToDate"),
				static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));
			FString LiteralDefault;
			if (TestTrue(TEXT("Found MakeLiteralByte node for empty enum"), FindMakeLiteralByteDefault(Blueprint.Get(), LiteralDefault)))
			{
				TestEqual(TEXT("MakeLiteralByte resolved empty default to index 0"), LiteralDefault, ExpectedIndex0Name);
				TestTrue(TEXT("Resolved index 0 is valid in UEnum (not INDEX_NONE / 255)"),
					PinTypeEnum->GetValueByName(FName(*LiteralDefault)) != INDEX_NONE);
			}
		}

		// Case B: Numeric string on pin resolves cleanly to Float enumerator.
		ModePin->DefaultValue = FString::FromInt(static_cast<int32>(EComposableCameraPinType::Float));
		{
			FCompilerResultsLog Results;
			FKismetEditorUtilities::CompileBlueprint(
				Blueprint.Get(), EBlueprintCompileOptions::SaveIntermediateProducts, &Results);
			TestEqual(TEXT("Numeric enum pin compiles with 0 errors"), Results.NumErrors, 0);
			FString LiteralDefault;
			if (TestTrue(TEXT("Found MakeLiteralByte node for numeric enum"), FindMakeLiteralByteDefault(Blueprint.Get(), LiteralDefault)))
			{
				TestEqual(TEXT("MakeLiteralByte normalized numeric string to Float"), LiteralDefault, ExpectedFloatName);
			}
		}

		// Case C: Invalid enumerator string emits a compile error instead of silently compiling 255.
		ModePin->DefaultValue = TEXT("InvalidEnumerator_XYZ");
		{
			FCompilerResultsLog Results;
			Results.bSilentMode = true;
			FKismetEditorUtilities::CompileBlueprint(Blueprint.Get(), EBlueprintCompileOptions::None, &Results);
			TestTrue(TEXT("Invalid enumerator emits compiler error"), Results.NumErrors > 0);
			TestEqual(TEXT("Invalid enumerator sets Blueprint status to BS_Error"),
				static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_Error));
		}

		// Case D: Deleted/missing UEnum on unwired wildcard enum pin emits compile error instead of runtime abort.
		ModePin->DefaultValue = ExpectedIndex0Name;
		ModePin->PinType.PinSubCategoryObject = nullptr;
		{
			FCompilerResultsLog Results;
			Results.bSilentMode = true;
			FKismetEditorUtilities::CompileBlueprint(Blueprint.Get(), EBlueprintCompileOptions::None, &Results);
			TestTrue(TEXT("Missing UEnum on unwired wildcard pin emits compiler error"), Results.NumErrors > 0);
			TestEqual(TEXT("Missing UEnum sets Blueprint status to BS_Error"),
				static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_Error));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4K2NodesExposeWorldContextPinInFunctionLibraryTest,
	"ComposableCameraSystem.Batch4.Uncooked.K2NodesExposeWorldContextPinInFunctionLibrary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4K2NodesExposeWorldContextPinInFunctionLibraryTest::RunTest(const FString&)
{
	const FName WorldContextPinName = ComposableCameraK2ParameterPins::PN_WorldContextObject;

	// 1. UBlueprintFunctionLibrary static function graph: all 7 non-latent K2Nodes allocate
	//    WorldContextObject pin and compile cleanly to BS_UpToDate.
	{
		TStrongObjectPtr<UBlueprint> FuncLibBP(FKismetEditorUtilities::CreateBlueprint(
			UBlueprintFunctionLibrary::StaticClass(),
			GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_CCSBatch4FuncLibWCO")),
			BPTYPE_FunctionLibrary,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()));
		if (!TestNotNull(TEXT("FunctionLibrary Blueprint created"), FuncLibBP.Get())) return false;

		UEdGraph* FuncGraph = FBlueprintEditorUtils::CreateNewGraph(
			FuncLibBP.Get(),
			TEXT("TestCCSFunction"),
			UEdGraph::StaticClass(),
			UEdGraphSchema_K2::StaticClass());
		FBlueprintEditorUtils::AddFunctionGraph<UClass>(
			FuncLibBP.Get(), FuncGraph, /*bIsUserCreated=*/true, /*SignatureFromObject=*/nullptr);

		UK2Node_FunctionEntry* EntryNode = nullptr;
		for (UEdGraphNode* Node : FuncGraph->Nodes)
		{
			EntryNode = Cast<UK2Node_FunctionEntry>(Node);
			if (EntryNode)
			{
				break;
			}
		}
		if (!TestNotNull(TEXT("FunctionLibrary graph has UK2Node_FunctionEntry"), EntryNode)) return false;

		FEdGraphPinType WorldContextType;
		WorldContextType.PinCategory = UEdGraphSchema_K2::PC_Object;
		WorldContextType.PinSubCategoryObject = UObject::StaticClass();
		UEdGraphPin* EntryWorldContextPin = EntryNode->CreateUserDefinedPin(
			TEXT("InWorldContext"), WorldContextType, EGPD_Output);
		if (!TestNotNull(TEXT("FunctionEntry InWorldContext output pin created"), EntryWorldContextPin)) return false;

		TestTrue(TEXT("NeedsWorldContextPin is true for FunctionLibrary static graph"),
			ComposableCameraK2ParameterPins::NeedsWorldContextPin(FuncGraph));

		UEdGraphPin* PrevThen = EntryNode->FindPinChecked(UEdGraphSchema_K2::PN_Then);
		auto AddAndWireFuncLibNode = [&](UClass* NodeClass, const TCHAR* Label) -> UK2Node*
		{
			UK2Node* Node = NewObject<UK2Node>(FuncGraph, NodeClass);
			FuncGraph->AddNode(Node, false, false);
			Node->PostPlacedNewNode();
			Node->AllocateDefaultPins();
			UEdGraphPin* WCOPin = Node->FindPin(WorldContextPinName, EGPD_Input);
			TestNotNull(FString::Printf(TEXT("%s allocates WorldContextObject pin in FunctionLibrary"), Label), WCOPin);
			if (WCOPin)
			{
				EntryWorldContextPin->MakeLinkTo(WCOPin);
			}
			PrevThen->MakeLinkTo(Node->GetExecPin());
			PrevThen = Node->FindPinChecked(UEdGraphSchema_K2::PN_Then);
			return Node;
		};

		AddAndWireFuncLibNode(UK2Node_ActivateComposableCamera::StaticClass(), TEXT("ActivateComposableCamera"));
		AddAndWireFuncLibNode(UK2Node_ActivateComposableCameraFromDataTable::StaticClass(), TEXT("ActivateFromDataTable"));
		AddAndWireFuncLibNode(UK2Node_AddCameraPatch::StaticClass(), TEXT("AddCameraPatch"));
		AddAndWireFuncLibNode(UK2Node_AddWorldCameraPatch::StaticClass(), TEXT("AddWorldCameraPatch"));
		AddAndWireFuncLibNode(UK2Node_RequestCameraPatchThisFrame::StaticClass(), TEXT("RequestCameraPatchThisFrame"));
		AddAndWireFuncLibNode(UK2Node_AddCameraAction::StaticClass(), TEXT("AddCameraAction"));
		AddAndWireFuncLibNode(UK2Node_AddCameraModifier::StaticClass(), TEXT("AddCameraModifier"));

		FCompilerResultsLog Results;
		FKismetEditorUtilities::CompileBlueprint(FuncLibBP.Get(), EBlueprintCompileOptions::None, &Results);
		TestEqual(TEXT("FunctionLibrary Blueprint with all 7 K2Nodes compiles with 0 errors"), Results.NumErrors, 0);
		TestEqual(TEXT("FunctionLibrary Blueprint status BS_UpToDate"),
			static_cast<int32>(FuncLibBP->Status), static_cast<int32>(BS_UpToDate));
	}

	// 2. Plain UObject Blueprint EventGraph (does not implement GetWorld): PlayCutsceneSequence
	//    (latent / Ubergraph-only) allocates WorldContextObject and compiles cleanly.
	{
		TStrongObjectPtr<UBlueprint> ObjectBP(FKismetEditorUtilities::CreateBlueprint(
			UObject::StaticClass(),
			GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_CCSBatch4UObjectWCO")),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()));
		if (!TestNotNull(TEXT("UObject Blueprint created"), ObjectBP.Get())) return false;
		if (!TestTrue(TEXT("UObject Blueprint has UbergraphPage"), ObjectBP->UbergraphPages.Num() > 0)) return false;
		UEdGraph* ObjGraph = ObjectBP->UbergraphPages[0];

		TestTrue(TEXT("NeedsWorldContextPin is true for UObject Blueprint graph"),
			ComposableCameraK2ParameterPins::NeedsWorldContextPin(ObjGraph));

		UK2Node_CustomEvent* EventNode = NewObject<UK2Node_CustomEvent>(ObjGraph);
		ObjGraph->AddNode(EventNode, false, false);
		EventNode->CustomFunctionName = TEXT("PlayCutsceneFromObjectBP");
		EventNode->AllocateDefaultPins();
		FEdGraphPinType WorldContextType;
		WorldContextType.PinCategory = UEdGraphSchema_K2::PC_Object;
		WorldContextType.PinSubCategoryObject = UObject::StaticClass();
		UEdGraphPin* EventWCOPin = EventNode->CreateUserDefinedPin(TEXT("InWorldContext"), WorldContextType, EGPD_Output);

		UK2Node_PlayCutsceneSequence* CutsceneNode = NewObject<UK2Node_PlayCutsceneSequence>(ObjGraph);
		ObjGraph->AddNode(CutsceneNode, false, false);
		CutsceneNode->PostPlacedNewNode();
		CutsceneNode->AllocateDefaultPins();

		UEdGraphPin* CutsceneWCOPin = CutsceneNode->FindPin(WorldContextPinName, EGPD_Input);
		if (TestNotNull(TEXT("PlayCutsceneSequence allocates WorldContextObject pin in UObject Blueprint"), CutsceneWCOPin)
			&& TestNotNull(TEXT("CustomEvent WorldContext output pin created"), EventWCOPin))
		{
			EventWCOPin->MakeLinkTo(CutsceneWCOPin);
		}
		EventNode->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CutsceneNode->GetExecPin());

		FCompilerResultsLog Results;
		FKismetEditorUtilities::CompileBlueprint(ObjectBP.Get(), EBlueprintCompileOptions::None, &Results);
		TestEqual(TEXT("UObject Blueprint with PlayCutsceneSequence compiles with 0 errors"), Results.NumErrors, 0);
		TestEqual(TEXT("UObject Blueprint status BS_UpToDate"),
			static_cast<int32>(ObjectBP->Status), static_cast<int32>(BS_UpToDate));
	}

	// 3. Actor Blueprint EventGraph (ImplementsGetWorld == true): ALL 8 K2Nodes hide WorldContextObject.
	{
		TStrongObjectPtr<UBlueprint> ActorBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4ActorNoWCO")));
		if (!TestNotNull(TEXT("Actor Blueprint created"), ActorBP.Get())) return false;
		UEdGraph* ActorGraph = ActorBP->UbergraphPages[0];

		TestFalse(TEXT("NeedsWorldContextPin is false for Actor EventGraph"),
			ComposableCameraK2ParameterPins::NeedsWorldContextPin(ActorGraph));

		auto VerifyNoWCOInActor = [&](UClass* NodeClass, const TCHAR* Label)
		{
			UK2Node* Node = NewObject<UK2Node>(ActorGraph, NodeClass);
			ActorGraph->AddNode(Node, false, false);
			Node->PostPlacedNewNode();
			Node->AllocateDefaultPins();
			TestNull(FString::Printf(TEXT("%s hides WorldContextObject pin in Actor EventGraph"), Label),
				Node->FindPin(WorldContextPinName, EGPD_Input));
		};

		VerifyNoWCOInActor(UK2Node_ActivateComposableCamera::StaticClass(), TEXT("ActivateComposableCamera"));
		VerifyNoWCOInActor(UK2Node_ActivateComposableCameraFromDataTable::StaticClass(), TEXT("ActivateFromDataTable"));
		VerifyNoWCOInActor(UK2Node_AddCameraPatch::StaticClass(), TEXT("AddCameraPatch"));
		VerifyNoWCOInActor(UK2Node_AddWorldCameraPatch::StaticClass(), TEXT("AddWorldCameraPatch"));
		VerifyNoWCOInActor(UK2Node_RequestCameraPatchThisFrame::StaticClass(), TEXT("RequestCameraPatchThisFrame"));
		VerifyNoWCOInActor(UK2Node_AddCameraAction::StaticClass(), TEXT("AddCameraAction"));
		VerifyNoWCOInActor(UK2Node_AddCameraModifier::StaticClass(), TEXT("AddCameraModifier"));
		VerifyNoWCOInActor(UK2Node_PlayCutsceneSequence::StaticClass(), TEXT("PlayCutsceneSequence"));

		// Verify cross-Blueprint PostPasteNode removes WorldContextObject cleanly with 0 orphan pins.
		UK2Node_AddCameraModifier* PastedNode = NewObject<UK2Node_AddCameraModifier>(ActorGraph);
		ActorGraph->AddNode(PastedNode, false, false);
		PastedNode->AllocateDefaultPins();
		FEdGraphPinType WorldContextType;
		WorldContextType.PinCategory = UEdGraphSchema_K2::PC_Object;
		WorldContextType.PinSubCategoryObject = UObject::StaticClass();
		PastedNode->CreatePin(EGPD_Input, WorldContextType, WorldContextPinName);
		TestNotNull(TEXT("Precondition: simulated pasted node has WorldContextObject pin"),
			PastedNode->FindPin(WorldContextPinName, EGPD_Input));
		PastedNode->PostPasteNode();
		TestNull(TEXT("PostPasteNode in Actor graph removes WorldContextObject pin"),
			PastedNode->FindPin(WorldContextPinName, EGPD_Input));
		bool bHasOrphanAfterPaste = false;
		for (const UEdGraphPin* Pin : PastedNode->Pins)
		{
			if (Pin && Pin->bOrphanedPin)
			{
				bHasOrphanAfterPaste = true;
				break;
			}
		}
		TestFalse(TEXT("PostPasteNode in Actor graph leaves 0 bOrphanedPins"), bHasOrphanAfterPaste);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4ObjectDefaultResolvesDuringGCompilingBlueprintTest,
	"ComposableCameraSystem.Batch4.Uncooked.ObjectDefaultResolvesDuringGCompilingBlueprint",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4ObjectDefaultResolvesDuringGCompilingBlueprintTest::RunTest(const FString&)
{
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4ObjDefault_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4ObjDefault_%s"), *UniqueId));
	const FString AssetPkgName = MountRoot + TEXT("ColdLoadObjAsset");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadTempPackage = [&AssetPkgName]()
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *AssetPkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackage();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedObjectPath;
	{
		UPackage* Pkg = CreatePackage(*AssetPkgName);
		UComposableCameraTypeAsset* SavedAsset = NewObject<UComposableCameraTypeAsset>(
			Pkg, TEXT("ColdLoadObjAsset"), RF_Public | RF_Standalone);
		const FString Filename = FPackageName::LongPackageNameToFilename(
			AssetPkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved temp /Game/__CCS package to disk"),
				UPackage::SavePackage(Pkg, SavedAsset, *Filename, SaveArgs)))
		{
			return false;
		}
		SavedObjectPath = SavedAsset->GetPathName();
	}

	// Unload package completely so FindObject / FSoftObjectPath::ResolveObject() return nullptr.
	UnloadTempPackage();
	if (!TestNull(TEXT("Precondition: temp object is unloaded from memory"),
			FindObject<UObject>(nullptr, *SavedObjectPath)))
	{
		return false;
	}

	const FString ExportTextPath = FString::Printf(TEXT("ComposableCameraTypeAsset'%s'"), *SavedObjectPath);

	// 0. CanSynchronouslyLoadAsset guard reflects GCompilingBlueprint on GameThread.
	TestTrue(TEXT("CanSynchronouslyLoadAsset is true outside Blueprint compilation"),
		ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset());
	{
		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
		TestFalse(TEXT("CanSynchronouslyLoadAsset is false while GCompilingBlueprint == true"),
			ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset());
	}

	// 1. Cold (NOT preloaded) asset while GCompilingBlueprint == true:
	//    TryLoadObjectFromCameraString, AssignK2PinDefaultFromCameraString, and ReconstructNode
	//    must NOT synchronously load the package, MUST keep DefaultValue empty on PC_Object pins
	//    (K2 schema hard-errors on any non-empty DefaultValue on PC_Object), and (Cycle 11) keep
	//    AutogeneratedDefaultValue EMPTY while unresolved so (null, "", path) never reaches
	//    ResetPinToAutogeneratedDefaultValue / false None-override detection during compile-on-load.
	const UEdGraphSchema_K2* K2Schema = GetDefault<UEdGraphSchema_K2>();
	{
		TStrongObjectPtr<UEdGraph> TempGraph(NewObject<UEdGraph>(GetTransientPackage()));
		TempGraph->Schema = UEdGraphSchema_K2::StaticClass();
		UEdGraphNode* TempNode = NewObject<UEdGraphNode>(TempGraph.Get());
		TempGraph->AddNode(TempNode, false, false);

		const FEdGraphPinType ObjPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Object, nullptr, nullptr);
		UEdGraphPin* ObjPin = TempNode->CreatePin(EGPD_Input, ObjPinType, TEXT("ColdObjPin"));
		UEdGraphPin* ExportPin = TempNode->CreatePin(EGPD_Input, ObjPinType, TEXT("ColdObjExportPin"));

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);

			TestNull(TEXT("TryLoadObjectFromCameraString(raw) does not load cold package under GCompilingBlueprint"),
				ComposableCameraK2ParameterPins::TryLoadObjectFromCameraString(SavedObjectPath));
			TestNull(TEXT("TryLoadObjectFromCameraString(export) does not load cold package under GCompilingBlueprint"),
				ComposableCameraK2ParameterPins::TryLoadObjectFromCameraString(ExportTextPath));

			ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
				*ObjPin,
				TempNode,
				EComposableCameraPinType::Object,
				nullptr,
				nullptr,
				SavedObjectPath,
				/*bSeedAutogeneratedDefault=*/true,
				/*bAllowDefaultObject=*/true);

			ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
				*ExportPin,
				TempNode,
				EComposableCameraPinType::Object,
				nullptr,
				nullptr,
				ExportTextPath,
				/*bSeedAutogeneratedDefault=*/true,
				/*bAllowDefaultObject=*/true);
		}

		TestNull(TEXT("Cold package was NOT synchronously loaded during GCompilingBlueprint"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
		TestNull(TEXT("AssignK2PinDefaultFromCameraString(raw) left DefaultObject null while cold under GCompilingBlueprint"),
			ObjPin->DefaultObject.Get());
		TestTrue(TEXT("AssignK2PinDefaultFromCameraString(raw) kept DefaultValue empty on PC_Object pin"),
			ObjPin->DefaultValue.IsEmpty());
		TestTrue(TEXT("AssignK2PinDefaultFromCameraString(raw) keeps AutogeneratedDefaultValue empty while unresolved"),
			ObjPin->AutogeneratedDefaultValue.IsEmpty());
		TestTrue(TEXT("Cold raw PC_Object pin passes K2 IsCurrentPinDefaultValid"),
			K2Schema->IsCurrentPinDefaultValid(ObjPin).IsEmpty());

		TestNull(TEXT("AssignK2PinDefaultFromCameraString(export) left DefaultObject null while cold under GCompilingBlueprint"),
			ExportPin->DefaultObject.Get());
		TestTrue(TEXT("AssignK2PinDefaultFromCameraString(export) kept DefaultValue empty on PC_Object pin"),
			ExportPin->DefaultValue.IsEmpty());
		TestTrue(TEXT("AssignK2PinDefaultFromCameraString(export) keeps AutogeneratedDefaultValue empty while unresolved"),
			ExportPin->AutogeneratedDefaultValue.IsEmpty());
		TestTrue(TEXT("Cold export-text PC_Object pin passes K2 IsCurrentPinDefaultValid"),
			K2Schema->IsCurrentPinDefaultValid(ExportPin).IsEmpty());
	}

	// 2. ReconstructNode on UK2Node_ActivateComposableCamera with a cold Object pin default:
	//    (a) WITHOUT PreloadRequiredAssets under GCompilingBlueprint == true: must NOT sync-load & must clear DefaultValue so pin stays K2-valid.
	//    (b) WITH PreloadRequiredAssets (GCompilingBlueprint == false) followed by ReconstructNode under GCompilingBlueprint == true:
	//        resolves DefaultObject via in-memory ResolveObject() cleanly and compiles to BS_UpToDate.
	//    (c) Missing/nonexistent path clears DefaultValue so pin passes IsCurrentPinDefaultValid and Blueprint compiles cleanly.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> HolderAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		FComposableCameraExposedParameter ObjParam;
		ObjParam.ParameterName = TEXT("TargetObj");
		ObjParam.PinType = EComposableCameraPinType::Object;
		ObjParam.bRequired = true;
		HolderAsset->ExposedParameters.Add(ObjParam);

		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4PreloadAndReconstructObjDefault")));
		if (!TestNotNull(TEXT("Blueprint created"), BP.Get())) return false;
		UEdGraph* Graph = BP->UbergraphPages[0];

		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
			BP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());
		CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = HolderAsset.Get();
		CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

		UEdGraphPin* TargetObjPin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("TargetObj")), EGPD_Input);
		if (!TestNotNull(TEXT("TargetObj pin created"), TargetObjPin)) return false;
		TargetObjPin->DefaultObject = nullptr;
		TargetObjPin->DefaultValue = SavedObjectPath;

		// 2a. Cold ReconstructNode under GCompilingBlueprint == true (no PreloadRequiredAssets).
		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}

		TestNull(TEXT("ReconstructNode without PreloadRequiredAssets did NOT sync-load cold package"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
		UEdGraphPin* ColdReconstructedPin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("TargetObj")), EGPD_Input);
		if (TestNotNull(TEXT("TargetObj pin survived cold reconstruction"), ColdReconstructedPin))
		{
			TestNull(TEXT("Cold Object pin DefaultObject remained null under GCompilingBlueprint"),
				ColdReconstructedPin->DefaultObject.Get());
			TestTrue(TEXT("Cold Object pin cleared string DefaultValue to satisfy K2 schema validation"),
				ColdReconstructedPin->DefaultValue.IsEmpty());
			TestTrue(TEXT("Cold reconstructed PC_Object pin passes K2 IsCurrentPinDefaultValid"),
				K2Schema->IsCurrentPinDefaultValid(ColdReconstructedPin).IsEmpty());

			// Re-seed legacy string path before testing the true Epic lifecycle (Preload -> Reconstruct).
			ColdReconstructedPin->DefaultValue = SavedObjectPath;
		}

		// 2b. True Epic lifecycle: PreloadRequiredAssets (GCompilingBlueprint == false) -> ReconstructNode (GCompilingBlueprint == true).
		CamNode->PreloadRequiredAssets();
		TestNotNull(TEXT("PreloadRequiredAssets preloaded cold Object pin asset before compilation"),
			FindObject<UObject>(nullptr, *SavedObjectPath));

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}

		UEdGraphPin* PreloadedReconstructedPin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("TargetObj")), EGPD_Input);
		if (TestNotNull(TEXT("TargetObj pin survived preloaded reconstruction"), PreloadedReconstructedPin))
		{
			TestNotNull(TEXT("Preloaded Object pin resolved DefaultObject via ResolveObject() under GCompilingBlueprint"),
				PreloadedReconstructedPin->DefaultObject.Get());
			if (PreloadedReconstructedPin->DefaultObject)
			{
				TestEqual(TEXT("Resolved DefaultObject path matches saved package path"),
					PreloadedReconstructedPin->DefaultObject->GetPathName(), SavedObjectPath);
			}
			TestTrue(TEXT("Resolved Object pin cleared string DefaultValue"),
				PreloadedReconstructedPin->DefaultValue.IsEmpty());
			TestTrue(TEXT("Resolved PC_Object pin passes K2 IsCurrentPinDefaultValid"),
				K2Schema->IsCurrentPinDefaultValid(PreloadedReconstructedPin).IsEmpty());
		}

		// Also verify AssignK2PinDefaultFromCameraString resolves preloaded asset in-memory during GCompilingBlueprint == true.
		{
			TStrongObjectPtr<UEdGraph> TempGraph(NewObject<UEdGraph>(GetTransientPackage()));
			TempGraph->Schema = UEdGraphSchema_K2::StaticClass();
			UEdGraphNode* TempNode = NewObject<UEdGraphNode>(TempGraph.Get());
			TempGraph->AddNode(TempNode, false, false);
			const FEdGraphPinType ObjPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
				EComposableCameraPinType::Object, nullptr, nullptr);
			UEdGraphPin* RawPin = TempNode->CreatePin(EGPD_Input, ObjPinType, TEXT("WarmRawPin"));
			UEdGraphPin* ExpPin = TempNode->CreatePin(EGPD_Input, ObjPinType, TEXT("WarmExportPin"));

			{
				TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
				ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
					*RawPin, TempNode, EComposableCameraPinType::Object, nullptr, nullptr,
					SavedObjectPath, /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);
				ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
					*ExpPin, TempNode, EComposableCameraPinType::Object, nullptr, nullptr,
					ExportTextPath, /*bSeedAutogeneratedDefault=*/true, /*bAllowDefaultObject=*/true);
			}

			TestNotNull(TEXT("Preloaded raw path resolved in-memory during GCompilingBlueprint"), RawPin->DefaultObject.Get());
			TestTrue(TEXT("Preloaded raw path cleared DefaultValue"), RawPin->DefaultValue.IsEmpty());
			TestEqual(TEXT("Preloaded raw path populated AutogeneratedDefaultValue"), RawPin->AutogeneratedDefaultValue, SavedObjectPath);
			TestTrue(TEXT("Preloaded raw PC_Object pin passes K2 IsCurrentPinDefaultValid"),
				K2Schema->IsCurrentPinDefaultValid(RawPin).IsEmpty());
			TestNotNull(TEXT("Preloaded export-text path resolved in-memory during GCompilingBlueprint"), ExpPin->DefaultObject.Get());
			TestTrue(TEXT("Preloaded export-text path cleared DefaultValue"), ExpPin->DefaultValue.IsEmpty());
			TestEqual(TEXT("Preloaded export-text path populated AutogeneratedDefaultValue"), ExpPin->AutogeneratedDefaultValue, SavedObjectPath);
			TestTrue(TEXT("Preloaded export-text PC_Object pin passes K2 IsCurrentPinDefaultValid"),
				K2Schema->IsCurrentPinDefaultValid(ExpPin).IsEmpty());
			RawPin->DefaultObject = nullptr;
			ExpPin->DefaultObject = nullptr;
		}

		// 2c. Unresolvable nonexistent path MUST clear DefaultValue on PC_Object pin so Blueprint compiles cleanly.
		if (PreloadedReconstructedPin)
		{
			const FString UnresolvablePath(TEXT("/Game/__CCSNonExistentPkg/MissingAsset.MissingAsset"));
			PreloadedReconstructedPin->DefaultObject = nullptr;
			PreloadedReconstructedPin->DefaultValue = UnresolvablePath;

			{
				TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
				CamNode->ReconstructNode();
			}

			UEdGraphPin* MissingPin = CamNode->FindPin(
				ComposableCameraK2ParameterPins::PinName(TEXT("TargetObj")), EGPD_Input);
			if (TestNotNull(TEXT("TargetObj pin survived missing-asset reconstruction"), MissingPin))
			{
				TestNull(TEXT("Missing asset pin DefaultObject is null"), MissingPin->DefaultObject.Get());
				TestTrue(TEXT("Missing asset pin cleared DefaultValue on PC_Object pin"),
					MissingPin->DefaultValue.IsEmpty());
				TestTrue(TEXT("Missing asset PC_Object pin passes K2 IsCurrentPinDefaultValid"),
					K2Schema->IsCurrentPinDefaultValid(MissingPin).IsEmpty());
			}

			FCompilerResultsLog CompileResults;
			FKismetEditorUtilities::CompileBlueprint(BP.Get(), EBlueprintCompileOptions::None, &CompileResults);
			TestEqual(TEXT("Blueprint with reconstructed missing-asset PC_Object pin compiles with 0 errors"),
				CompileResults.NumErrors, 0);
			TestEqual(TEXT("Blueprint status is BS_UpToDate"),
				static_cast<int32>(BP->Status), static_cast<int32>(BS_UpToDate));
		}
	}

	// 3. PreloadRequiredAssets preloads cold SourceAsset ExposedParameters & ExposedVariables Object defaults.
	{
		UnloadTempPackage();
		if (!TestNull(TEXT("Precondition 3a: temp object unloaded for ExposedParameters preload test"),
				FindObject<UObject>(nullptr, *SavedObjectPath)))
		{
			return false;
		}

		TStrongObjectPtr<UComposableCameraTypeAsset> HolderAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* DummyNode = NewObject<UComposableCameraFieldOfViewNode>(HolderAsset.Get());
		HolderAsset->NodeTemplates.Add(DummyNode);
		FComposableCameraNodeTemplatePinOverrides& NodeOverrides = HolderAsset->NodePinOverrides.AddDefaulted_GetRef();
		FComposableCameraPinOverride PinOverride;
		PinOverride.PinName = TEXT("ColdParamPin");
		PinOverride.bHasDefaultOverride = true;
		PinOverride.DefaultValueOverride = SavedObjectPath;
		NodeOverrides.Overrides.Add(PinOverride);

		FComposableCameraExposedParameter OptionalObjParam;
		OptionalObjParam.ParameterName = TEXT("ColdParamPin");
		OptionalObjParam.TargetNodeIndex = 0;
		OptionalObjParam.TargetPinName = TEXT("ColdParamPin");
		OptionalObjParam.PinType = EComposableCameraPinType::Object;
		OptionalObjParam.bRequired = false;
		HolderAsset->ExposedParameters.Add(OptionalObjParam);

		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4PreloadAssetDefaults")));
		if (!TestNotNull(TEXT("Blueprint created"), BP.Get())) return false;
		UEdGraph* Graph = BP->UbergraphPages[0];
		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();
		CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = HolderAsset.Get();
		CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

		TestNull(TEXT("Precondition: optional ExposedParameter did not load cold asset before PreloadRequiredAssets"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
		CamNode->PreloadRequiredAssets();
		TestNotNull(TEXT("PreloadRequiredAssets preloaded cold SourceAsset ExposedParameters Object default"),
			FindObject<UObject>(nullptr, *SavedObjectPath));

		// Repeat for SourceAsset->ExposedVariables.
		HolderAsset->ExposedParameters.Reset();
		FComposableCameraInternalVariable ColdObjVar;
		ColdObjVar.VariableName = TEXT("ColdObjVar");
		ColdObjVar.VariableType = EComposableCameraPinType::Object;
		ColdObjVar.InitialValueString = ExportTextPath;
		HolderAsset->ExposedVariables.Add(ColdObjVar);

		UnloadTempPackage();
		if (!TestNull(TEXT("Precondition 3b: temp object unloaded for ExposedVariables preload test"),
				FindObject<UObject>(nullptr, *SavedObjectPath)))
		{
			return false;
		}
		CamNode->PreloadRequiredAssets();
		TestNotNull(TEXT("PreloadRequiredAssets preloaded cold SourceAsset ExposedVariables Object default"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
	}

	// 4. UK2Node_ActivateComposableCameraFromDataTable: cold literal row CameraType must NOT LoadSynchronous
	//    under GCompilingBlueprint == true, and IS preloaded by PreloadRequiredAssets() when GCompilingBlueprint == false.
	{
		UnloadTempPackage();
		if (!TestNull(TEXT("Precondition 4: temp object unloaded for DataTable preload test"),
				FindObject<UObject>(nullptr, *SavedObjectPath)))
		{
			return false;
		}

		TStrongObjectPtr<UDataTable> Table(NewObject<UDataTable>(GetTransientPackage()));
		Table->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
		FComposableCameraParameterTableRow ColdRow;
		ColdRow.CameraType = TSoftObjectPtr<UComposableCameraTypeAsset>(FSoftObjectPath(SavedObjectPath));
		Table->AddRow(TEXT("ColdRow"), ColdRow);

		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4DataTablePreload")));
		if (!TestNotNull(TEXT("Blueprint created"), BP.Get())) return false;
		UEdGraph* Graph = BP->UbergraphPages[0];
		UK2Node_ActivateComposableCameraFromDataTable* DTNode = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
		Graph->AddNode(DTNode, false, false);
		DTNode->PostPlacedNewNode();
		DTNode->AllocateDefaultPins();
		DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName)->DefaultObject = Table.Get();
		DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName)->DefaultValue = TEXT("ColdRow");

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			DTNode->ReconstructNode();
		}
		TestNull(TEXT("DataTable ReconstructNode under GCompilingBlueprint did NOT sync-load cold row CameraType"),
			FindObject<UObject>(nullptr, *SavedObjectPath));

		DTNode->PreloadRequiredAssets();
		TestNotNull(TEXT("DataTable PreloadRequiredAssets preloaded cold literal row CameraType"),
			FindObject<UObject>(nullptr, *SavedObjectPath));

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			DTNode->ReconstructNode();
		}
		TestNotNull(TEXT("Preloaded DataTable row CameraType remains loaded after GCompilingBlueprint ReconstructNode"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
		TestTrue(TEXT("DataTable node bound preloaded CameraType after GCompilingBlueprint ReconstructNode"),
			DTNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString().Contains(TEXT("ColdLoadObjAsset")));
	}

	// 5. UK2Node_AddCameraAction: RecoverActionAssetFromPins must NOT TryLoad under GCompilingBlueprint == true,
	//    and PreloadRequiredAssets() preloads cold PC_Object pin defaults when GCompilingBlueprint == false.
	{
		UnloadTempPackage();
		if (!TestNull(TEXT("Precondition 5a: temp object unloaded for AddCameraAction test"),
				FindObject<UObject>(nullptr, *SavedObjectPath)))
		{
			return false;
		}

		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4AddActionPreload")));
		if (!TestNotNull(TEXT("Blueprint created"), BP.Get())) return false;
		UEdGraph* Graph = BP->UbergraphPages[0];
		UK2Node_AddCameraAction* ActionNode = NewObject<UK2Node_AddCameraAction>(Graph);
		Graph->AddNode(ActionNode, false, false);
		ActionNode->PostPlacedNewNode();
		ActionNode->AllocateDefaultPins();

		UEdGraphPin* ActionAssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"), EGPD_Input);
		ActionAssetPin->DefaultObject = nullptr;
		ActionAssetPin->DefaultValue = SavedObjectPath;

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			ActionNode->ReconstructNode();
		}
		TestNull(TEXT("AddCameraAction ReconstructNode under GCompilingBlueprint did NOT sync-load cold ActionAsset path"),
			FindObject<UObject>(nullptr, *SavedObjectPath));

		ActionNode->FindPinChecked(TEXT("ActionAsset"), EGPD_Input)->DefaultValue.Empty();
		const FEdGraphPinType ObjPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
			EComposableCameraPinType::Object, nullptr, nullptr);
		UEdGraphPin* ColdObjPin = ActionNode->CreatePin(EGPD_Input, ObjPinType, TEXT("ColdActionObjPin"));
		ColdObjPin->DefaultObject = nullptr;
		ColdObjPin->DefaultValue = SavedObjectPath;

		ActionNode->PreloadRequiredAssets();
		TestNotNull(TEXT("AddCameraAction PreloadRequiredAssets preloaded cold Object pin default"),
			FindObject<UObject>(nullptr, *SavedObjectPath));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4UnresolvedObjectDefaultPinCompilesCleanlyTest,
	"ComposableCameraSystem.Batch4.Uncooked.UnresolvedObjectDefaultPinCompilesCleanly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4UnresolvedObjectDefaultPinCompilesCleanlyTest::RunTest(const FString&)
{
	const FString MissingRawPath(TEXT("/Game/__CCSNonExistentPkg/MissingObjAsset.MissingObjAsset"));
	const FString MissingExportPath(TEXT("ComposableCameraTypeAsset'/Game/__CCSNonExistentPkg/MissingExportAsset.MissingExportAsset'"));
	const FString MissingExportNormalized(TEXT("/Game/__CCSNonExistentPkg/MissingExportAsset.MissingExportAsset"));

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* DummyNode = NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	TypeAsset->NodeTemplates.Add(DummyNode);
	TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	TypeAsset->ExecutionOrder = { 0 };

	FComposableCameraNodeTemplatePinOverrides& NodeOverrides = TypeAsset->NodePinOverrides.AddDefaulted_GetRef();
	{
		FComposableCameraPinOverride RawOverride;
		RawOverride.PinName = TEXT("MissingRawObj");
		RawOverride.bHasDefaultOverride = true;
		RawOverride.DefaultValueOverride = MissingRawPath;
		NodeOverrides.Overrides.Add(RawOverride);

		FComposableCameraPinOverride ExportOverride;
		ExportOverride.PinName = TEXT("MissingExportObj");
		ExportOverride.bHasDefaultOverride = true;
		ExportOverride.DefaultValueOverride = MissingExportPath;
		NodeOverrides.Overrides.Add(ExportOverride);
	}

	{
		FComposableCameraExposedParameter Param1;
		Param1.ParameterName = TEXT("MissingRawObj");
		Param1.TargetNodeIndex = 0;
		Param1.TargetPinName = TEXT("MissingRawObj");
		Param1.PinType = EComposableCameraPinType::Object;
		Param1.bRequired = true;
		TypeAsset->ExposedParameters.Add(Param1);

		FComposableCameraExposedParameter Param2;
		Param2.ParameterName = TEXT("MissingExportObj");
		Param2.TargetNodeIndex = 0;
		Param2.TargetPinName = TEXT("MissingExportObj");
		Param2.PinType = EComposableCameraPinType::Object;
		Param2.bRequired = true;
		TypeAsset->ExposedParameters.Add(Param2);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4UnresolvedObjPin")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	int32 EventY = 0;
	UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
		Blueprint.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());

	UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(AssetPin);
	CamNode->ReconstructNode();

	const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
	UEdGraphPin* RawPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("MissingRawObj")), EGPD_Input);
	UEdGraphPin* ExportPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("MissingExportObj")), EGPD_Input);
	if (!TestNotNull(TEXT("MissingRawObj pin materialized"), RawPin)) return false;
	if (!TestNotNull(TEXT("MissingExportObj pin materialized"), ExportPin)) return false;

	TestTrue(TEXT("MissingRawObj pin DefaultValue is empty"), RawPin->DefaultValue.IsEmpty());
	TestNull(TEXT("MissingRawObj pin DefaultObject is null"), RawPin->DefaultObject.Get());
	TestEqual(TEXT("MissingRawObj pin AutogeneratedDefaultValue stored normalized path"),
		RawPin->AutogeneratedDefaultValue, MissingRawPath);
	TestTrue(TEXT("MissingRawObj pin passes Schema->IsCurrentPinDefaultValid"),
		Schema->IsCurrentPinDefaultValid(RawPin).IsEmpty());

	TestTrue(TEXT("MissingExportObj pin DefaultValue is empty"), ExportPin->DefaultValue.IsEmpty());
	TestNull(TEXT("MissingExportObj pin DefaultObject is null"), ExportPin->DefaultObject.Get());
	TestEqual(TEXT("MissingExportObj pin AutogeneratedDefaultValue stored normalized path"),
		ExportPin->AutogeneratedDefaultValue, MissingExportNormalized);
	TestTrue(TEXT("MissingExportObj pin passes Schema->IsCurrentPinDefaultValid"),
		Schema->IsCurrentPinDefaultValid(ExportPin).IsEmpty());

	FCompilerResultsLog Results;
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get(), EBlueprintCompileOptions::None, &Results);
	TestEqual(TEXT("Blueprint with unresolved Object default pins compiles with 0 errors"), Results.NumErrors, 0);
	TestEqual(TEXT("Blueprint status is BS_UpToDate"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4CanSynchronouslyLoadAssetFalseDuringRoutingPostLoadAndPreloadSkipsProcessEventTest,
	"ComposableCameraSystem.Batch4.Uncooked.CanSynchronouslyLoadAssetFalseDuringRoutingPostLoadAndPreloadSkipsProcessEvent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4CanSynchronouslyLoadAssetFalseDuringRoutingPostLoadAndPreloadSkipsProcessEventTest::RunTest(const FString&)
{
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4PostLoadGuard_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4PostLoadGuard_%s"), *UniqueId));
	const FString AssetPkgName = MountRoot + TEXT("ColdPostLoadTarget");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadTempPackage = [&AssetPkgName]()
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *AssetPkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackage();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedObjectPath;
	{
		UPackage* Pkg = CreatePackage(*AssetPkgName);
		UComposableCameraTypeAsset* SavedAsset = NewObject<UComposableCameraTypeAsset>(
			Pkg, TEXT("ColdPostLoadTarget"), RF_Public | RF_Standalone);
		const FString Filename = FPackageName::LongPackageNameToFilename(
			AssetPkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold temp asset to disk"),
				UPackage::SavePackage(Pkg, SavedAsset, *Filename, SaveArgs)))
		{
			return false;
		}
		SavedObjectPath = SavedAsset->GetPathName();
	}

	UnloadTempPackage();
	if (!TestNull(TEXT("Precondition: cold asset unloaded"), FindObject<UObject>(nullptr, *SavedObjectPath)))
	{
		return false;
	}

	// 1. CanSynchronouslyLoadAsset() returns false while FUObjectThreadContext::Get().IsRoutingPostLoad == true.
	TestTrue(TEXT("CanSynchronouslyLoadAsset is true when IsRoutingPostLoad == false"),
		ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset());
	{
		TGuardValue<bool> PostLoadGuard(FUObjectThreadContext::Get().IsRoutingPostLoad, true);
		TestFalse(TEXT("CanSynchronouslyLoadAsset is false when IsRoutingPostLoad == true"),
			ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset());
		TestNull(TEXT("TryLoadObjectFromCameraString does not sync-load during IsRoutingPostLoad"),
			ComposableCameraK2ParameterPins::TryLoadObjectFromCameraString(SavedObjectPath));
	}
	TestNull(TEXT("Cold package was NOT loaded during IsRoutingPostLoad"),
		FindObject<UObject>(nullptr, *SavedObjectPath));

	// 2. Build a UComposableCameraTypeAsset containing a Blueprint subclass of
	//    UComposableCameraBlueprintCameraNode plus a native UComposableCameraFieldOfViewNode,
	//    both with exposed Object parameters. Calling PreloadRequiredAssets() while
	//    IsRoutingPostLoad == true must NOT invoke BlueprintNativeEvent ProcessEvent (which
	//    would trigger checkf(!IsRoutingPostLoad) in ScriptCore.cpp) and must NOT sync-load.
	UPackage* NodeBPPkg = CreatePackage(*(TEXT("/Temp/Batch4PostLoadNodeBP_") + UniqueId));
	NodeBPPkg->SetFlags(RF_Transient);
	TStrongObjectPtr<UBlueprint> NodeBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraBlueprintCameraNode::StaticClass(),
		NodeBPPkg,
		FName(*(TEXT("BP_Batch4PostLoadCamNode_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	if (!TestNotNull(TEXT("Blueprint camera node created"), NodeBP.Get())) return false;

	FEdGraphPinType ObjVarType;
	ObjVarType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ObjVarType.PinSubCategoryObject = UObject::StaticClass();
	TestTrue(TEXT("Added UObject* variable to BP camera node"),
		FBlueprintEditorUtils::AddMemberVariable(NodeBP.Get(), TEXT("PayloadObject"), ObjVarType));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(NodeBP.Get(), TEXT("PayloadObject"), /*bNewBlueprintOnly=*/false);
	FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
	if (!TestNotNull(TEXT("BP camera node compiled GeneratedClass"), NodeBP->GeneratedClass.Get())) return false;

	TStrongObjectPtr<UComposableCameraTypeAsset> HolderAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraCameraNodeBase* BpNodeTemplate =
		NewObject<UComposableCameraCameraNodeBase>(HolderAsset.Get(), NodeBP->GeneratedClass);
	if (!TestNotNull(TEXT("BP camera node template created"), BpNodeTemplate)) return false;
	TestFalse(TEXT("BP camera node template is non-native"), BpNodeTemplate->GetClass()->HasAnyClassFlags(CLASS_Native));

	TStrongObjectPtr<UComposableCameraTypeAsset> InMemoryPayload(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	if (FObjectPropertyBase* PayloadProp = FindFProperty<FObjectPropertyBase>(BpNodeTemplate->GetClass(), TEXT("PayloadObject")))
	{
		PayloadProp->SetObjectPropertyValue_InContainer(BpNodeTemplate, InMemoryPayload.Get());
	}

	UComposableCameraFieldOfViewNode* NativeNodeTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(HolderAsset.Get());

	HolderAsset->NodeTemplates.Add(BpNodeTemplate);
	HolderAsset->NodeTemplates.Add(NativeNodeTemplate);
	HolderAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	HolderAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	HolderAsset->ExecutionOrder = { 0, 1 };
	HolderAsset->NodePinOverrides.SetNum(2);
	{
		FComposableCameraPinOverride ColdOverride;
		ColdOverride.PinName = TEXT("OverriddenColdObj");
		ColdOverride.bHasDefaultOverride = true;
		ColdOverride.DefaultValueOverride = SavedObjectPath;
		HolderAsset->NodePinOverrides[0].Overrides.Add(ColdOverride);
	}
	{
		FComposableCameraExposedParameter PropParam;
		PropParam.ParameterName = TEXT("PayloadObject");
		PropParam.TargetNodeIndex = 0;
		PropParam.TargetPinName = TEXT("PayloadObject");
		PropParam.PinType = EComposableCameraPinType::Object;
		PropParam.bRequired = true;
		HolderAsset->ExposedParameters.Add(PropParam);

		FComposableCameraExposedParameter OverrideParam;
		OverrideParam.ParameterName = TEXT("OverriddenColdObj");
		OverrideParam.TargetNodeIndex = 0;
		OverrideParam.TargetPinName = TEXT("OverriddenColdObj");
		OverrideParam.PinType = EComposableCameraPinType::Object;
		OverrideParam.bRequired = false;
		HolderAsset->ExposedParameters.Add(OverrideParam);

		FComposableCameraExposedParameter NativeObjParam;
		NativeObjParam.ParameterName = TEXT("NativeFallbackObj");
		NativeObjParam.TargetNodeIndex = 1;
		NativeObjParam.TargetPinName = TEXT("NativeFallbackObj");
		NativeObjParam.PinType = EComposableCameraPinType::Object;
		NativeObjParam.bRequired = false;
		HolderAsset->ExposedParameters.Add(NativeObjParam);
	}

	TStrongObjectPtr<UBlueprint> CallerBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4PostLoadCaller")));
	if (!TestNotNull(TEXT("Caller Blueprint created"), CallerBP.Get())) return false;
	UEdGraph* Graph = CallerBP->UbergraphPages[0];
	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = HolderAsset.Get();
	CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	if (!TestNull(TEXT("Precondition: cold asset still unloaded before PreloadRequiredAssets"),
			FindObject<UObject>(nullptr, *SavedObjectPath)))
	{
		return false;
	}

	// Execute PreloadRequiredAssets while IsRoutingPostLoad == true:
	// must NOT hit checkf(!IsRoutingPostLoad) in ProcessEvent and must NOT sync-load cold package.
	{
		TGuardValue<bool> PostLoadGuard(FUObjectThreadContext::Get().IsRoutingPostLoad, true);
		CamNode->PreloadRequiredAssets();
	}
	TestNull(TEXT("PreloadRequiredAssets during IsRoutingPostLoad did NOT sync-load cold package"),
		FindObject<UObject>(nullptr, *SavedObjectPath));

	// Outside IsRoutingPostLoad, PreloadRequiredAssets preloads the cold NodePinOverrides Object default
	// cleanly without invoking ProcessEvent on the Blueprint camera node.
	CamNode->PreloadRequiredAssets();
	TestNotNull(TEXT("PreloadRequiredAssets outside IsRoutingPostLoad preloaded cold NodePinOverrides Object default"),
		FindObject<UObject>(nullptr, *SavedObjectPath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4SplitStructWithHardObjectPropertySkipsImportTextDuringCompileTest,
	"ComposableCameraSystem.Batch4.Uncooked.SplitStructWithHardObjectPropertySkipsImportTextDuringCompile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4SplitStructWithHardObjectPropertySkipsImportTextDuringCompileTest::RunTest(const FString&)
{
	if (!TestTrue(TEXT("Precondition: FDataTableRowHandle supports UK2Node_MakeStruct"),
			UK2Node_MakeStruct::CanBeMade(FDataTableRowHandle::StaticStruct())))
	{
		return false;
	}

	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4SplitHardObj_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4SplitHardObj_%s"), *UniqueId));
	const FString TablePkgName = MountRoot + TEXT("ColdSplitRowHandleTable");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadTempPackage = [&TablePkgName]()
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *TablePkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackage();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedTablePath;
	{
		UPackage* Pkg = CreatePackage(*TablePkgName);
		UDataTable* SavedTable = NewObject<UDataTable>(
			Pkg, TEXT("ColdSplitRowHandleTable"), RF_Public | RF_Standalone);
		SavedTable->RowStruct = FTableRowBase::StaticStruct();
		const FString Filename = FPackageName::LongPackageNameToFilename(
			TablePkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold temp UDataTable to disk"),
				UPackage::SavePackage(Pkg, SavedTable, *Filename, SaveArgs)))
		{
			return false;
		}
		SavedTablePath = SavedTable->GetPathName();
	}

	UnloadTempPackage();
	if (!TestNull(TEXT("Precondition: cold DataTable is unloaded"), FindObject<UObject>(nullptr, *SavedTablePath)))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter StructParam;
		StructParam.ParameterName = TEXT("RowHandle");
		StructParam.PinType = EComposableCameraPinType::Struct;
		StructParam.StructType = FDataTableRowHandle::StaticStruct();
		StructParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(StructParam);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4SplitHardObjStruct")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	int32 EventY = 0;
	UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
		Blueprint.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());

	UEdGraphPin* AssetPin = CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset);
	AssetPin->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(AssetPin);

	UEdGraphPin* HandlePin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
	if (!TestNotNull(TEXT("RowHandle struct pin materialized"), HandlePin)) return false;

	GetDefault<UEdGraphSchema_K2>()->SplitPin(HandlePin, /*bNotify=*/false);
	if (!TestEqual(TEXT("FDataTableRowHandle split into 2 sub-pins"), HandlePin->SubPins.Num(), 2)) return false;

	UEdGraphPin* RowNameSubPin = nullptr;
	for (UEdGraphPin* SubPin : HandlePin->SubPins)
	{
		if (SubPin && SubPin->PinName.ToString().EndsWith(TEXT("_RowName")))
		{
			RowNameSubPin = SubPin;
			break;
		}
	}
	if (!TestNotNull(TEXT("Found RowName sub-pin on split FDataTableRowHandle"), RowNameSubPin)) return false;

	// Seed parent split pin with an unloaded hard UDataTable* path string.
	const FString ColdStructDefault = FString::Printf(
		TEXT("(DataTable=\"%s\",RowName=\"ShotA\")"), *SavedTablePath);
	HandlePin->DefaultValue = ColdStructDefault;
	HandlePin->AutogeneratedDefaultValue = ColdStructDefault;

	// 1. Under GCompilingBlueprint == true, HasAnyModifiedPinDefault / DeriveExpectedSubPinDefaults
	//    must skip StructType->ImportText (zero sync-load) while still detecting modified sub-pins.
	{
		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);

		TestFalse(TEXT("Untouched split FDataTableRowHandle sub-pins report unmodified under GCompilingBlueprint"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(HandlePin));
		TestNull(TEXT("DeriveExpectedSubPinDefaults skipped ImportText and did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));

		RowNameSubPin->DefaultValue = TEXT("EditedRowName");
		TestTrue(TEXT("Edited RowName sub-pin IS detected as modified under GCompilingBlueprint"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(HandlePin));
		TestNull(TEXT("Modified sub-pin check still did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));
	}

	// 2. Compiling the Blueprint runs ExpandNode -> TransferSplitPinToSetterValue -> CreateSplitPinNode
	//    while HandlePin->DefaultValue still holds ColdStructDefault; suppressing parent DefaultValue
	//    must avoid ImportText sync-load and compile cleanly to BS_UpToDate.
	FCompilerResultsLog Results;
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get(), EBlueprintCompileOptions::None, &Results);
	TestEqual(TEXT("Blueprint with split FDataTableRowHandle compiled with 0 errors"), Results.NumErrors, 0);
	TestEqual(TEXT("Blueprint status is BS_UpToDate"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));
	TestNull(TEXT("TransferSplitPinToSetterValue did NOT sync-load cold DataTable via CreateSplitPinNode ImportText"),
		FindObject<UObject>(nullptr, *SavedTablePath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4DataTableFilterRejectsUnrelatedNativeStructWithoutSyncLoadTest,
	"ComposableCameraSystem.Batch4.Uncooked.DataTableFilterRejectsUnrelatedNativeStructWithoutSyncLoad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4DataTableFilterRejectsUnrelatedNativeStructWithoutSyncLoadTest::RunTest(const FString&)
{
	const UScriptStruct* RequiredStruct = UK2Node_ActivateComposableCameraFromDataTable::GetRequiredRowStruct();
	if (!TestNotNull(TEXT("Required DataTable row struct is valid"), RequiredStruct)) return false;

	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString PackagePath = FString::Printf(TEXT("/Game/__CCSBatch4DTFilter_%s"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4DTFilter_%s"), *UniqueId));
	const FString TablePkgName = PackagePath + TEXT("/ColdUnrelatedTable");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadTempPackage = [&TablePkgName]()
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *TablePkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackage();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedTablePath;
	{
		UPackage* Pkg = CreatePackage(*TablePkgName);
		UDataTable* SavedTable = NewObject<UDataTable>(
			Pkg, TEXT("ColdUnrelatedTable"), RF_Public | RF_Standalone);
		SavedTable->RowStruct = FTableRowBase::StaticStruct();
		const FString Filename = FPackageName::LongPackageNameToFilename(
			TablePkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold unrelated UDataTable to disk"),
				UPackage::SavePackage(Pkg, SavedTable, *Filename, SaveArgs)))
		{
			return false;
		}
		SavedTablePath = SavedTable->GetPathName();
	}

	UnloadTempPackage();
	if (!TestNull(TEXT("Precondition: cold unrelated DataTable is unloaded"),
			FindObject<UObject>(nullptr, *SavedTablePath)))
	{
		return false;
	}

	auto MakeColdTableAssetData = [&](FName TagName, const FString& TagVal) -> FAssetData
	{
		FAssetDataTagMap Tags;
		if (!TagName.IsNone())
		{
			Tags.Add(TagName, TagVal);
		}
		return FAssetData(
			FName(*TablePkgName),
			FName(*PackagePath),
			FName(TEXT("ColdUnrelatedTable")),
			UDataTable::StaticClass()->GetClassPathName(),
			MoveTemp(Tags));
	};

	// 1. Unrelated native struct tags (FTableRowBase, FComposableCameraPose, legacy short name)
	//    are filtered out cleanly via in-memory UScriptStruct lookup with ZERO disk loads
	//    even outside Blueprint compilation (GCompilingBlueprint == false).
	{
		const FAssetData BaseRowData = MakeColdTableAssetData(
			TEXT("RowStructure"), FTableRowBase::StaticStruct()->GetStructPathName().ToString());
		TestTrue(TEXT("Unrelated FTableRowBase DataTable is filtered out"),
			ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(BaseRowData, RequiredStruct));
		TestNull(TEXT("Filtering FTableRowBase did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));

		const FAssetData PoseRowData = MakeColdTableAssetData(
			TEXT("RowStructurePath"), FComposableCameraPose::StaticStruct()->GetStructPathName().ToString());
		TestTrue(TEXT("Unrelated FComposableCameraPose DataTable is filtered out"),
			ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(PoseRowData, RequiredStruct));
		TestNull(TEXT("Filtering FComposableCameraPose did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));

		const FAssetData ShortNameData = MakeColdTableAssetData(TEXT("RowStructure"), TEXT("TableRowBase"));
		TestTrue(TEXT("Unrelated legacy short-name TableRowBase DataTable is filtered out"),
			ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(ShortNameData, RequiredStruct));
		TestNull(TEXT("Filtering legacy short-name TableRowBase did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));
	}

	// 2. Matching RowStructure tag is accepted (returns false = keep) with zero disk load.
	{
		const FAssetData MatchingData = MakeColdTableAssetData(
			TEXT("RowStructure"), RequiredStruct->GetStructPathName().ToString());
		TestFalse(TEXT("Matching FComposableCameraParameterTableRow DataTable is kept"),
			ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(MatchingData, RequiredStruct));
		TestNull(TEXT("Accepting matching DataTable by tag did NOT sync-load package"),
			FindObject<UObject>(nullptr, *SavedTablePath));
	}

	// 3. Missing tag while GCompilingBlueprint == true or IsRoutingPostLoad == true
	//    filters out without calling AssetData.GetAsset().
	{
		const FAssetData UntagData = MakeColdTableAssetData(NAME_None, FString());
		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			TestTrue(TEXT("Untagged cold DataTable is filtered out during GCompilingBlueprint"),
				ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(UntagData, RequiredStruct));
			TestNull(TEXT("Untagged cold DataTable was NOT sync-loaded during GCompilingBlueprint"),
				FindObject<UObject>(nullptr, *SavedTablePath));
		}
		{
			TGuardValue<bool> PostLoadGuard(FUObjectThreadContext::Get().IsRoutingPostLoad, true);
			TestTrue(TEXT("Untagged cold DataTable is filtered out during IsRoutingPostLoad"),
				ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(UntagData, RequiredStruct));
			TestNull(TEXT("Untagged cold DataTable was NOT sync-loaded during IsRoutingPostLoad"),
				FindObject<UObject>(nullptr, *SavedTablePath));
		}
	}

	// 4. Already-loaded valid DataTable without tags is inspected via FastGetAsset(false) and kept
	//    even during GCompilingBlueprint == true.
	{
		TStrongObjectPtr<UDataTable> LoadedValidTable(NewObject<UDataTable>(
			GetTransientPackage(),
			MakeUniqueObjectName(GetTransientPackage(), UDataTable::StaticClass(), TEXT("LoadedValidCameraDT"))));
		LoadedValidTable->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
		const FAssetData LoadedUntaggedData(
			LoadedValidTable.Get(), FAssetData::ECreationFlags::SkipAssetRegistryTagsGathering);

		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
		TestFalse(TEXT("Already-loaded valid DataTable without tags is kept via FastGetAsset(false) during GCompilingBlueprint"),
			ComposableCameraK2ParameterPins::ShouldFilterDataTableAsset(LoadedUntaggedData, RequiredStruct));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4CreateDynamicParameterPinsSafeDuringRoutingPostLoadTest,
	"ComposableCameraSystem.Batch4.Uncooked.CreateDynamicParameterPinsSafeDuringRoutingPostLoad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4CreateDynamicParameterPinsSafeDuringRoutingPostLoadTest::RunTest(const FString&)
{
	// 1. Native node parameter with NO NodePinOverrides entry must resolve its default during
	//    IsRoutingPostLoad == true without calling BlueprintNativeEvent ProcessEvent.
	TStrongObjectPtr<UComposableCameraTypeAsset> NativeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* DefaultFovNode =
		NewObject<UComposableCameraFieldOfViewNode>(NativeAsset.Get());
	UComposableCameraFieldOfViewNode* CustomFovNode =
		NewObject<UComposableCameraFieldOfViewNode>(NativeAsset.Get());
	CustomFovNode->FieldOfView = 62.5f;

	NativeAsset->NodeTemplates.Add(DefaultFovNode);
	NativeAsset->NodeTemplates.Add(CustomFovNode);
	NativeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	NativeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	NativeAsset->ExecutionOrder = { 0, 1 };
	// Deliberately leave NativeAsset->NodePinOverrides empty!
	{
		FComposableCameraExposedParameter DefaultFovParam;
		DefaultFovParam.ParameterName = TEXT("DefaultFOV");
		DefaultFovParam.TargetNodeIndex = 0;
		DefaultFovParam.TargetPinName = TEXT("FieldOfView");
		DefaultFovParam.PinType = EComposableCameraPinType::Float;
		DefaultFovParam.bRequired = true;
		NativeAsset->ExposedParameters.Add(DefaultFovParam);

		FComposableCameraExposedParameter CustomFovParam;
		CustomFovParam.ParameterName = TEXT("CustomFOV");
		CustomFovParam.TargetNodeIndex = 1;
		CustomFovParam.TargetPinName = TEXT("FieldOfView");
		CustomFovParam.PinType = EComposableCameraPinType::Float;
		CustomFovParam.bRequired = true;
		NativeAsset->ExposedParameters.Add(CustomFovParam);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4PostLoadDynPins")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = NativeAsset.Get();

	// ReconstructNode -> ReallocatePinsDuringReconstruction -> AllocateDefaultPins -> CreateDynamicParameterPins
	// while IsRoutingPostLoad == true must NOT hit checkf(!IsRoutingPostLoad) in UObject::ProcessEvent.
	{
		TGuardValue<bool> PostLoadGuard(FUObjectThreadContext::Get().IsRoutingPostLoad, true);
		CamNode->ReconstructNode();
	}

	UEdGraphPin* DefaultFovPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("DefaultFOV")), EGPD_Input);
	UEdGraphPin* CustomFovPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CustomFOV")), EGPD_Input);
	if (!TestNotNull(TEXT("DefaultFOV dynamic pin created during IsRoutingPostLoad"), DefaultFovPin)) return false;
	if (!TestNotNull(TEXT("CustomFOV dynamic pin created during IsRoutingPostLoad"), CustomFovPin)) return false;

	float ParsedDefaultFov = 0.f;
	float ParsedCustomFov = 0.f;
	TestTrue(TEXT("DefaultFOV DefaultValue parsed as float"),
		FDefaultValueHelper::ParseFloat(DefaultFovPin->DefaultValue, ParsedDefaultFov));
	TestTrue(TEXT("DefaultFOV default equals native CDO FieldOfView (79.0)"),
		FMath::IsNearlyEqual(ParsedDefaultFov, 79.f, 1e-3f));
	TestTrue(TEXT("CustomFOV DefaultValue parsed as float"),
		FDefaultValueHelper::ParseFloat(CustomFovPin->DefaultValue, ParsedCustomFov));
	TestTrue(TEXT("CustomFOV default equals modified native node FieldOfView (62.5)"),
		FMath::IsNearlyEqual(ParsedCustomFov, 62.5f, 1e-3f));

	// 2. Nested SubGraphAsset containing a native FOV node AND a non-native Blueprint camera node:
	//    - CreateDynamicParameterPins during IsRoutingPostLoad resolves SubGraph default with zero ProcessEvent.
	//    - EnsureSourceAssetPreloaded recurses into SubGraphAsset, detects bHasNonNativeNode, and skips
	//      ParentAsset->ConditionalPostLoad() even outside IsRoutingPostLoad.
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* BpNodePkg = CreatePackage(*(TEXT("/Temp/Batch4SubGraphPostLoadNodeBP_") + UniqueId));
	BpNodePkg->SetFlags(RF_Transient);
	TStrongObjectPtr<UBlueprint> NodeBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraBlueprintCameraNode::StaticClass(),
		BpNodePkg,
		FName(*(TEXT("BP_Batch4SubGraphCamNode_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	if (!TestNotNull(TEXT("Blueprint camera node created"), NodeBP.Get())) return false;
	FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
	if (!TestNotNull(TEXT("Blueprint camera node GeneratedClass valid"), NodeBP->GeneratedClass.Get())) return false;

	TStrongObjectPtr<UComposableCameraTypeAsset> ChildSubGraphAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* ChildFovNode =
		NewObject<UComposableCameraFieldOfViewNode>(ChildSubGraphAsset.Get());
	ChildFovNode->FieldOfView = 55.f;
	UComposableCameraCameraNodeBase* ChildBpNode =
		NewObject<UComposableCameraCameraNodeBase>(ChildSubGraphAsset.Get(), NodeBP->GeneratedClass);
	ChildSubGraphAsset->NodeTemplates.Add(ChildFovNode);
	ChildSubGraphAsset->NodeTemplates.Add(ChildBpNode);
	ChildSubGraphAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	ChildSubGraphAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	ChildSubGraphAsset->ExecutionOrder = { 0, 1 };
	{
		FComposableCameraExposedParameter ChildParam;
		ChildParam.ParameterName = TEXT("NestedFOV");
		ChildParam.TargetNodeIndex = 0;
		ChildParam.TargetPinName = TEXT("FieldOfView");
		ChildParam.PinType = EComposableCameraPinType::Float;
		ChildParam.bRequired = true;
		ChildSubGraphAsset->ExposedParameters.Add(ChildParam);
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* SubGraphNode =
		NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubGraphNode->SubGraphAsset = ChildSubGraphAsset.Get();
	ParentAsset->NodeTemplates.Add(SubGraphNode);
	ParentAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	ParentAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExposedParameter ParentParam;
		ParentParam.ParameterName = TEXT("OuterFOV");
		ParentParam.TargetNodeIndex = 0;
		ParentParam.TargetPinName = TEXT("NestedFOV");
		ParentParam.PinType = EComposableCameraPinType::Float;
		ParentParam.bRequired = true;
		ParentAsset->ExposedParameters.Add(ParentParam);
	}

	UK2Node_ActivateComposableCamera* SubCamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(SubCamNode, false, false);
	SubCamNode->PostPlacedNewNode();
	SubCamNode->AllocateDefaultPins();
	SubCamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = ParentAsset.Get();

	{
		TGuardValue<bool> PostLoadGuard(FUObjectThreadContext::Get().IsRoutingPostLoad, true);
		SubCamNode->ReconstructNode();
		SubCamNode->PreloadRequiredAssets();
	}

	UEdGraphPin* OuterFovPin = SubCamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OuterFOV")), EGPD_Input);
	if (!TestNotNull(TEXT("OuterFOV dynamic pin created through SubGraph during IsRoutingPostLoad"), OuterFovPin)) return false;
	float ParsedOuterFov = 0.f;
	TestTrue(TEXT("OuterFOV DefaultValue parsed as float"),
		FDefaultValueHelper::ParseFloat(OuterFovPin->DefaultValue, ParsedOuterFov));
	TestTrue(TEXT("OuterFOV default resolved recursively through SubGraphAsset (55.0)"),
		FMath::IsNearlyEqual(ParsedOuterFov, 55.f, 1e-3f));

	// Verify EnsureSourceAssetPreloaded detected the nested non-native BP node inside SubGraphAsset
	// and skipped ParentAsset->ConditionalPostLoad() (leaving RF_NeedPostLoad untouched).
	ParentAsset->SetFlags(RF_NeedPostLoad);
	ON_SCOPE_EXIT
	{
		ParentAsset->ClearFlags(RF_NeedPostLoad);
	};
	SubCamNode->PreloadRequiredAssets();
	TestTrue(TEXT("EnsureSourceAssetPreloaded skipped ParentAsset ConditionalPostLoad because nested SubGraphAsset contains non-native BP node"),
		ParentAsset->HasAnyFlags(RF_NeedPostLoad));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4RemoveAndCleanUpSplitOverridePinWithModifiedSubPinNoCrashTest,
	"ComposableCameraSystem.Batch4.Uncooked.RemoveAndCleanUpSplitOverridePinWithModifiedSubPinNoCrash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4RemoveAndCleanUpSplitOverridePinWithModifiedSubPinNoCrashTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4RemoveSplitOverride")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter OptVec;
		OptVec.ParameterName = TEXT("CameraOffset");
		OptVec.PinType = EComposableCameraPinType::Vector3D;
		OptVec.StructType = TBaseStructure<FVector>::Get();
		OptVec.bRequired = false;
		TypeAsset->ExposedParameters.Add(OptVec);
	}

	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	auto HasAnyOrphanPin = [CamNode]() -> bool
	{
		for (const UEdGraphPin* Pin : CamNode->Pins)
		{
			if (Pin && Pin->bOrphanedPin)
			{
				return true;
			}
		}
		return false;
	};

	// 1. Add optional FVector override pin, split it, edit X=100.0 (unlinked), call RemoveOverridePin.
	//    Before recursive SetSavePinIfOrphaned(false), RewireOldPinsToNewPins hit MatchedPins.FindChecked(ParentPin).
	CamNode->AddOverridePin(TEXT("CameraOffset"));
	UEdGraphPin* OffsetPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input);
	if (!TestNotNull(TEXT("Optional CameraOffset pin added"), OffsetPin)) return false;

	GetDefault<UEdGraphSchema_K2>()->SplitPin(OffsetPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("CameraOffset split into 3 sub-pins"), OffsetPin->SubPins.Num(), 3)) return false;
	OffsetPin->SubPins[0]->DefaultValue = TEXT("100.0");
	TestTrue(TEXT("Edited split sub-pin X is unlinked"), OffsetPin->SubPins[0]->LinkedTo.IsEmpty());

	CamNode->RemoveOverridePin(TEXT("CameraOffset"));
	TestFalse(TEXT("CameraOffset removed from UserOverrideNames"),
		CamNode->GetUserOverrideNames().Contains(TEXT("CameraOffset")));
	TestNull(TEXT("CameraOffset pin cleanly removed without crash"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input));
	TestFalse(TEXT("No orphaned sub-pins left behind after RemoveOverridePin"), HasAnyOrphanPin());

	// 2. Repeat for CleanUpOrphanOverrides after removing the parameter from ExposedParameters.
	CamNode->AddOverridePin(TEXT("CameraOffset"));
	OffsetPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input);
	if (!TestNotNull(TEXT("Optional CameraOffset pin re-added"), OffsetPin)) return false;

	GetDefault<UEdGraphSchema_K2>()->SplitPin(OffsetPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("CameraOffset split into 3 sub-pins again"), OffsetPin->SubPins.Num(), 3)) return false;
	OffsetPin->SubPins[0]->DefaultValue = TEXT("250.0");

	TypeAsset->ExposedParameters.Reset();
	CamNode->CleanUpOrphanOverrides();
	TestFalse(TEXT("CameraOffset removed from UserOverrideNames by CleanUpOrphanOverrides"),
		CamNode->GetUserOverrideNames().Contains(TEXT("CameraOffset")));
	TestNull(TEXT("CameraOffset pin cleanly removed by CleanUpOrphanOverrides without crash"),
		CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("CameraOffset")), EGPD_Input));
	TestFalse(TEXT("No orphaned sub-pins left behind after CleanUpOrphanOverrides"), HasAnyOrphanPin());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4SplitWithImportTextItemStructAndRestoreSplitPinsSkipImportTextDuringCompileTest,
	"ComposableCameraSystem.Batch4.Uncooked.SplitWithImportTextItemStructAndRestoreSplitPinsSkipImportTextDuringCompile",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4SplitWithImportTextItemStructAndRestoreSplitPinsSkipImportTextDuringCompileTest::RunTest(const FString&)
{
	// 1. StructContainsHardObjectProperty flags WithImportTextItem structs (FInstancedStruct,
	//    FInstancedPropertyBag, structs containing them) while excluding pure-value core structs.
	TestTrue(TEXT("FInstancedStruct is flagged by StructContainsHardObjectProperty"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(FInstancedStruct::StaticStruct()));
	TestTrue(TEXT("FInstancedPropertyBag is flagged by StructContainsHardObjectProperty"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(FInstancedPropertyBag::StaticStruct()));
	TestTrue(TEXT("FDataTableRowHandle is flagged by StructContainsHardObjectProperty"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(FDataTableRowHandle::StaticStruct()));
	TestFalse(TEXT("FVector is excluded as pure-value core struct"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(TBaseStructure<FVector>::Get()));
	TestFalse(TEXT("FRotator is excluded as pure-value core struct"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(TBaseStructure<FRotator>::Get()));
	TestFalse(TEXT("FTransform is excluded as pure-value core struct"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(TBaseStructure<FTransform>::Get()));
	TestFalse(TEXT("FDateTime is excluded as pure-value core struct"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(TBaseStructure<FDateTime>::Get()));
	TestFalse(TEXT("FGuid is excluded as pure-value core struct"),
		ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(TBaseStructure<FGuid>::Get()));

	// 2. Verify ReallocatePinsDuringReconstruction suppresses PC_Struct DefaultValue around
	//    RestoreSplitPins under GCompilingBlueprint == true, and MirrorPinSplitsAndTransfer
	//    suppresses DestPin->DefaultValue around SplitPin during Blueprint compilation.
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4RestoreSplit_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4RestoreSplit_%s"), *UniqueId));
	const FString TablePkgName = MountRoot + TEXT("ColdRestoreSplitTable");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadTempPackage = [&TablePkgName]()
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *TablePkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackage();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedTablePath;
	{
		UPackage* Pkg = CreatePackage(*TablePkgName);
		UDataTable* SavedTable = NewObject<UDataTable>(
			Pkg, TEXT("ColdRestoreSplitTable"), RF_Public | RF_Standalone);
		SavedTable->RowStruct = FTableRowBase::StaticStruct();
		const FString Filename = FPackageName::LongPackageNameToFilename(
			TablePkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold UDataTable to disk"),
				UPackage::SavePackage(Pkg, SavedTable, *Filename, SaveArgs)))
		{
			return false;
		}
		SavedTablePath = SavedTable->GetPathName();
	}

	UnloadTempPackage();
	if (!TestNull(TEXT("Precondition: cold DataTable is unloaded"), FindObject<UObject>(nullptr, *SavedTablePath)))
	{
		return false;
	}

	const FString ColdStructDefault = FString::Printf(
		TEXT("(DataTable=\"%s\",RowName=\"ShotA\")"), *SavedTablePath);

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* HostNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	TypeAsset->NodeTemplates.Add(HostNode);
	TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);
	{
		FComposableCameraExposedParameter HandleParam;
		HandleParam.ParameterName = TEXT("RowHandle");
		HandleParam.TargetNodeIndex = 0;
		HandleParam.TargetPinName = TEXT("RowHandle");
		HandleParam.PinType = EComposableCameraPinType::Struct;
		HandleParam.StructType = FDataTableRowHandle::StaticStruct();
		HandleParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(HandleParam);
	}

	// Also build a nested UDS containing FDataTableRowHandle to exercise MirrorPinSplitsAndTransfer
	// splitting an inner DestPin with a non-empty DefaultValue during CompileBlueprint.
	TStrongObjectPtr<UUserDefinedStruct> OuterUDS(
		FStructureEditorUtils::CreateUserDefinedStruct(GetTransientPackage(), NAME_None, RF_Transient));
	if (!TestNotNull(TEXT("OuterUDS created"), OuterUDS.Get())) return false;
	{
		const FEdGraphPinType HandleMemberType(
			UEdGraphSchema_K2::PC_Struct, NAME_None, FDataTableRowHandle::StaticStruct(),
			EPinContainerType::None, false, FEdGraphTerminalType());
		TestTrue(TEXT("Added FDataTableRowHandle member to OuterUDS"),
			FStructureEditorUtils::AddVariable(OuterUDS.Get(), HandleMemberType));
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
		TestTrue(TEXT("OuterUDS containing FDataTableRowHandle is flagged by StructContainsHardObjectProperty"),
			ComposableCameraK2ParameterPins::StructContainsHardObjectProperty(OuterUDS.Get()));

		FComposableCameraExposedParameter OuterParam;
		OuterParam.ParameterName = TEXT("NestedHandle");
		OuterParam.PinType = EComposableCameraPinType::Struct;
		OuterParam.StructType = OuterUDS.Get();
		OuterParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(OuterParam);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4RestoreSplitCompile")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	int32 EventY = 0;
	UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
		Blueprint.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());

	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	UEdGraphPin* HandlePin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
	UEdGraphPin* OuterPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("NestedHandle")), EGPD_Input);
	if (!TestNotNull(TEXT("RowHandle pin materialized"), HandlePin)) return false;
	if (!TestNotNull(TEXT("NestedHandle pin materialized"), OuterPin)) return false;

	GetDefault<UEdGraphSchema_K2>()->SplitPin(HandlePin, /*bNotify=*/false);
	if (!TestEqual(TEXT("RowHandle split into 2 sub-pins"), HandlePin->SubPins.Num(), 2)) return false;

	// Split OuterPin AND its inner FDataTableRowHandle sub-pin so MirrorPinSplitsAndTransfer runs SplitPin on DestPin.
	GetDefault<UEdGraphSchema_K2>()->SplitPin(OuterPin, /*bNotify=*/false);
	UEdGraphPin* InnerHandleSubPin = nullptr;
	for (UEdGraphPin* Sub : OuterPin->SubPins)
	{
		if (Sub && Sub->PinType.PinSubCategoryObject == FDataTableRowHandle::StaticStruct())
		{
			InnerHandleSubPin = Sub;
			break;
		}
	}
	if (!TestNotNull(TEXT("Found inner FDataTableRowHandle sub-pin on OuterUDS"), InnerHandleSubPin)) return false;
	GetDefault<UEdGraphSchema_K2>()->SplitPin(InnerHandleSubPin, /*bNotify=*/false);
	if (!TestEqual(TEXT("Inner FDataTableRowHandle sub-pin split into 2 leaf pins"), InnerHandleSubPin->SubPins.Num(), 2)) return false;

	// Author ColdStructDefault on NodePinOverrides[0] so AllocateDefaultPins seeds NewPin->DefaultValue = ColdStructDefault
	// right before RestoreSplitPins runs inside ReallocatePinsDuringReconstruction.
	{
		FComposableCameraPinOverride ColdOverride;
		ColdOverride.PinName = TEXT("RowHandle");
		ColdOverride.bHasDefaultOverride = true;
		ColdOverride.DefaultValueOverride = ColdStructDefault;
		TypeAsset->NodePinOverrides[0].Overrides.Add(ColdOverride);
	}

	// Reconstruct under GCompilingBlueprint == true: must suppress parent DefaultValue across RestoreSplitPins
	// (zero sync-load), keep split sub-pins, and restore parent DefaultValue afterward.
	{
		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
		CamNode->ReconstructNode();
	}
	TestNull(TEXT("ReallocatePinsDuringReconstruction suppressed DefaultValue across RestoreSplitPins with zero sync-load"),
		FindObject<UObject>(nullptr, *SavedTablePath));

	UEdGraphPin* ReconstructedHandle = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
	if (!TestNotNull(TEXT("RowHandle pin exists after reconstruct"), ReconstructedHandle)) return false;
	TestEqual(TEXT("RowHandle stayed split into 2 sub-pins"), ReconstructedHandle->SubPins.Num(), 2);
	TestEqual(TEXT("RowHandle parent DefaultValue restored after RestoreSplitPins"),
		ReconstructedHandle->DefaultValue, ColdStructDefault);

	// Full Blueprint compile exercises both TransferSplitPinToSetterValue and MirrorPinSplitsAndTransfer.
	FCompilerResultsLog Results;
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get(), EBlueprintCompileOptions::None, &Results);
	TestEqual(TEXT("Blueprint compiled with 0 errors"), Results.NumErrors, 0);
	TestEqual(TEXT("Blueprint status is BS_UpToDate"),
		static_cast<int32>(Blueprint->Status), static_cast<int32>(BS_UpToDate));
	TestNull(TEXT("CompileBlueprint with nested split structs did NOT sync-load cold DataTable"),
		FindObject<UObject>(nullptr, *SavedTablePath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4HasAnyModifiedPinDefaultHandlesTextClassAndSoftObjectPinsTest,
	"ComposableCameraSystem.Batch4.Uncooked.HasAnyModifiedPinDefaultHandlesTextClassAndSoftObjectPins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4HasAnyModifiedPinDefaultHandlesTextClassAndSoftObjectPinsTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4TextClassSoftModified")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	UEdGraphNode* TestNode = NewObject<UEdGraphNode>(Graph);
	Graph->AddNode(TestNode, false, false);

	// 1. Split struct pin containing FText (FComposableCameraExposedParameter has BlueprintReadWrite FText DisplayName).
	{
		FEdGraphPinType StructPinType;
		StructPinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		StructPinType.PinSubCategoryObject = FComposableCameraExposedParameter::StaticStruct();
		UEdGraphPin* ParamStructPin = TestNode->CreatePin(EGPD_Input, StructPinType, TEXT("ParamStruct"));

		GetDefault<UEdGraphSchema_K2>()->SplitPin(ParamStructPin, /*bNotify=*/false);
		UEdGraphPin* DisplayNameSubPin = nullptr;
		for (UEdGraphPin* Sub : ParamStructPin->SubPins)
		{
			if (Sub && Sub->PinType.PinCategory == UEdGraphSchema_K2::PC_Text
				&& Sub->PinName.ToString().EndsWith(TEXT("_DisplayName")))
			{
				DisplayNameSubPin = Sub;
				break;
			}
		}
		if (!TestNotNull(TEXT("Found PC_Text DisplayName sub-pin on split FComposableCameraExposedParameter"), DisplayNameSubPin)) return false;

		TestFalse(TEXT("Untouched empty FText sub-pin reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(DisplayNameSubPin));
		TestFalse(TEXT("Untouched split struct with FText reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ParamStructPin));

		DisplayNameSubPin->DefaultTextValue = FText::FromString(TEXT("Hello"));
		TestTrue(TEXT("Edited FText sub-pin ('Hello') reports modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(DisplayNameSubPin));
		TestTrue(TEXT("Parent split struct reports modified when FText sub-pin is edited"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ParamStructPin));

		DisplayNameSubPin->DefaultTextValue = FText::GetEmpty();
		TestFalse(TEXT("Resetting FText sub-pin back to empty reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(DisplayNameSubPin));
	}

	// 2. PC_Class pin: DefaultObject matching Expected path reports unmodified; changing or clearing reports modified.
	{
		FEdGraphPinType ClassPinType;
		ClassPinType.PinCategory = UEdGraphSchema_K2::PC_Class;
		ClassPinType.PinSubCategoryObject = AActor::StaticClass();
		UEdGraphPin* ClassPin = TestNode->CreatePin(EGPD_Input, ClassPinType, TEXT("ActorClassPin"));
		ClassPin->DefaultObject = AActor::StaticClass();
		ClassPin->DefaultValue.Empty();
		ClassPin->AutogeneratedDefaultValue = AActor::StaticClass()->GetPathName();

		TestFalse(TEXT("Untouched PC_Class pin matching Expected path reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ClassPin));

		ClassPin->DefaultObject = APawn::StaticClass();
		TestTrue(TEXT("Changed PC_Class pin (APawn vs AActor) reports modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ClassPin));

		ClassPin->DefaultObject = nullptr;
		TestTrue(TEXT("Cleared PC_Class pin (None vs AActor) reports modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ClassPin));
	}

	// 3. PC_SoftObject and PC_SoftClass pins: empty DefaultValue matching "None" reports unmodified.
	{
		FEdGraphPinType SoftObjPinType;
		SoftObjPinType.PinCategory = UEdGraphSchema_K2::PC_SoftObject;
		SoftObjPinType.PinSubCategoryObject = AActor::StaticClass();
		UEdGraphPin* SoftObjPin = TestNode->CreatePin(EGPD_Input, SoftObjPinType, TEXT("SoftActorPin"));
		SoftObjPin->DefaultObject = nullptr;
		SoftObjPin->DefaultValue.Empty();
		SoftObjPin->AutogeneratedDefaultValue = TEXT("None");

		TestFalse(TEXT("Untouched PC_SoftObject pin ('' vs 'None') reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(SoftObjPin));

		SoftObjPin->DefaultValue = TEXT("/Script/Engine.Actor");
		TestTrue(TEXT("Edited PC_SoftObject pin reports modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(SoftObjPin));

		FEdGraphPinType SoftClassPinType;
		SoftClassPinType.PinCategory = UEdGraphSchema_K2::PC_SoftClass;
		SoftClassPinType.PinSubCategoryObject = AActor::StaticClass();
		UEdGraphPin* SoftClassPin = TestNode->CreatePin(EGPD_Input, SoftClassPinType, TEXT("SoftClassPin"));
		SoftClassPin->DefaultObject = nullptr;
		SoftClassPin->DefaultValue.Empty();
		SoftClassPin->AutogeneratedDefaultValue = TEXT("None");

		TestFalse(TEXT("Untouched PC_SoftClass pin ('' vs 'None') reports unmodified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(SoftClassPin));

		SoftClassPin->DefaultValue = TEXT("/Script/Engine.Pawn");
		TestTrue(TEXT("Edited PC_SoftClass pin reports modified"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(SoftClassPin));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4PreloadRequiredAssetsHandlesSplitClassSubPinAndPreservesUnresolvedLegacyObjectPathTest,
	"ComposableCameraSystem.Batch4.Uncooked.PreloadRequiredAssetsHandlesSplitClassSubPinAndPreservesUnresolvedLegacyObjectPath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4PreloadRequiredAssetsHandlesSplitClassSubPinAndPreservesUnresolvedLegacyObjectPathTest::RunTest(const FString&)
{
	// 1. IsHardObjectPinCategory & ResolveHardObjectForPin validate PC_Class (IsChildOf) and PC_Interface (ImplementsInterface).
	{
		TestTrue(TEXT("PC_Object is hard object category"),
			ComposableCameraK2ParameterPins::IsHardObjectPinCategory(UEdGraphSchema_K2::PC_Object));
		TestTrue(TEXT("PC_Class is hard object category"),
			ComposableCameraK2ParameterPins::IsHardObjectPinCategory(UEdGraphSchema_K2::PC_Class));
		TestTrue(TEXT("PC_Interface is hard object category"),
			ComposableCameraK2ParameterPins::IsHardObjectPinCategory(UEdGraphSchema_K2::PC_Interface));
		TestFalse(TEXT("PC_SoftObject is NOT hard object category"),
			ComposableCameraK2ParameterPins::IsHardObjectPinCategory(UEdGraphSchema_K2::PC_SoftObject));

		FEdGraphPinType ClassPinType;
		ClassPinType.PinCategory = UEdGraphSchema_K2::PC_Class;
		ClassPinType.PinSubCategoryObject = AActor::StaticClass();
		TestTrue(TEXT("ResolveHardObjectForPin accepts APawn for TSubclassOf<AActor>"),
			ComposableCameraK2ParameterPins::ResolveHardObjectForPin(ClassPinType, APawn::StaticClass()->GetPathName()) == APawn::StaticClass());
		TestNull(TEXT("ResolveHardObjectForPin rejects unrelated UComposableCameraTypeAsset class for TSubclassOf<AActor>"),
			ComposableCameraK2ParameterPins::ResolveHardObjectForPin(ClassPinType, UComposableCameraTypeAsset::StaticClass()->GetPathName()));

		FEdGraphPinType InterfacePinType;
		InterfacePinType.PinCategory = UEdGraphSchema_K2::PC_Interface;
		InterfacePinType.PinSubCategoryObject = UNavAgentInterface::StaticClass();
		UObject* PawnCDO = APawn::StaticClass()->GetDefaultObject();
		UObject* ActorCDO = AActor::StaticClass()->GetDefaultObject();
		TestTrue(TEXT("ResolveHardObjectForPin accepts APawn CDO implementing UNavAgentInterface"),
			ComposableCameraK2ParameterPins::ResolveHardObjectForPin(InterfacePinType, PawnCDO->GetPathName()) == PawnCDO);
		TestNull(TEXT("ResolveHardObjectForPin rejects AActor CDO not implementing UNavAgentInterface"),
			ComposableCameraK2ParameterPins::ResolveHardObjectForPin(InterfacePinType, ActorCDO->GetPathName()));
	}

	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4ClassAndLegacy_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4ClassAndLegacy_%s"), *UniqueId));
	const FString BpPkgName = MountRoot + TEXT("ColdActorClassBP");
	const FString ObjPkgName = MountRoot + TEXT("ColdLegacyObjAsset");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	auto UnloadPackageByName = [](const FString& PkgName)
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *PkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
	};
	auto UnloadTempPackages = [&]()
	{
		UnloadPackageByName(BpPkgName);
		UnloadPackageByName(ObjPkgName);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	ON_SCOPE_EXIT
	{
		UnloadTempPackages();
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	FString SavedBPClassPath;
	{
		UPackage* Pkg = CreatePackage(*BpPkgName);
		UBlueprint* ColdBP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			Pkg,
			TEXT("ColdActorClassBP"),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		if (!TestNotNull(TEXT("Created cold Actor Blueprint"), ColdBP)) return false;
		ColdBP->SetFlags(RF_Public | RF_Standalone);
		FKismetEditorUtilities::CompileBlueprint(ColdBP);
		if (!TestNotNull(TEXT("Compiled cold Actor Blueprint GeneratedClass"), ColdBP->GeneratedClass.Get())) return false;
		SavedBPClassPath = ColdBP->GeneratedClass->GetPathName();

		const FString Filename = FPackageName::LongPackageNameToFilename(
			BpPkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold Actor Blueprint package"),
				UPackage::SavePackage(Pkg, ColdBP, *Filename, SaveArgs)))
		{
			return false;
		}
	}

	FString SavedObjPath;
	{
		UPackage* Pkg = CreatePackage(*ObjPkgName);
		UComposableCameraTypeAsset* ColdObj = NewObject<UComposableCameraTypeAsset>(
			Pkg, TEXT("ColdLegacyObjAsset"), RF_Public | RF_Standalone);
		SavedObjPath = ColdObj->GetPathName();

		const FString Filename = FPackageName::LongPackageNameToFilename(
			ObjPkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		if (!TestTrue(TEXT("Saved cold legacy Object asset package"),
				UPackage::SavePackage(Pkg, ColdObj, *Filename, SaveArgs)))
		{
			return false;
		}
	}

	UnloadTempPackages();
	if (!TestNull(TEXT("Precondition: cold Actor BP class unloaded"), FindObject<UObject>(nullptr, *SavedBPClassPath))) return false;
	if (!TestNull(TEXT("Precondition: cold legacy Object asset unloaded"), FindObject<UObject>(nullptr, *SavedObjPath))) return false;

	// 2. PreloadRequiredAssets preloads cold TSubclassOf<AActor> from a split PC_Class sub-pin.
	TStrongObjectPtr<UUserDefinedStruct> ClassHolderUDS(
		FStructureEditorUtils::CreateUserDefinedStruct(GetTransientPackage(), NAME_None, RF_Transient));
	if (!TestNotNull(TEXT("ClassHolderUDS created"), ClassHolderUDS.Get())) return false;
	{
		const FEdGraphPinType ActorClassVarType(
			UEdGraphSchema_K2::PC_Class, NAME_None, AActor::StaticClass(),
			EPinContainerType::None, false, FEdGraphTerminalType());
		TestTrue(TEXT("Added TSubclassOf<AActor> variable to ClassHolderUDS"),
			FStructureEditorUtils::AddVariable(ClassHolderUDS.Get(), ActorClassVarType));
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter ClassStructParam;
		ClassStructParam.ParameterName = TEXT("ClassStruct");
		ClassStructParam.PinType = EComposableCameraPinType::Struct;
		ClassStructParam.StructType = ClassHolderUDS.Get();
		ClassStructParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(ClassStructParam);

		FComposableCameraExposedParameter LegacyObjParam;
		LegacyObjParam.ParameterName = TEXT("LegacyObj");
		LegacyObjParam.PinType = EComposableCameraPinType::Object;
		LegacyObjParam.bRequired = true;
		TypeAsset->ExposedParameters.Add(LegacyObjParam);
	}

	TStrongObjectPtr<UBlueprint> Blueprint(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4SplitClassAndLegacyObj")));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	UEdGraph* Graph = Blueprint->UbergraphPages[0];
	UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(CamNode, false, false);
	CamNode->PostPlacedNewNode();
	CamNode->AllocateDefaultPins();
	CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
	CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	UEdGraphPin* ClassStructPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("ClassStruct")), EGPD_Input);
	if (!TestNotNull(TEXT("ClassStruct pin materialized"), ClassStructPin)) return false;
	GetDefault<UEdGraphSchema_K2>()->SplitPin(ClassStructPin, /*bNotify=*/false);

	UEdGraphPin* ClassSubPin = nullptr;
	for (UEdGraphPin* Sub : ClassStructPin->SubPins)
	{
		if (Sub && Sub->PinType.PinCategory == UEdGraphSchema_K2::PC_Class)
		{
			ClassSubPin = Sub;
			break;
		}
	}
	if (!TestNotNull(TEXT("Found split PC_Class sub-pin"), ClassSubPin)) return false;
	ClassSubPin->DefaultObject = nullptr;
	ClassSubPin->DefaultValue.Empty();
	ClassSubPin->AutogeneratedDefaultValue = SavedBPClassPath;

	{
		TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
		CamNode->PreloadRequiredAssets();
	}
	TestNull(TEXT("PreloadRequiredAssets did NOT sync-load cold BP class during GCompilingBlueprint"),
		FindObject<UObject>(nullptr, *SavedBPClassPath));

	CamNode->PreloadRequiredAssets();
	TestNotNull(TEXT("PreloadRequiredAssets preloaded cold TSubclassOf<AActor> from split PC_Class sub-pin"),
		FindObject<UClass>(nullptr, *SavedBPClassPath));

	// 3. ReallocatePinsDuringReconstruction under GCompilingBlueprint == true defers unresolved
	//    legacy PC_Object paths in PendingLegacyObjectDefaults without clobbering AutogeneratedDefaultValue,
	//    and recovers DefaultObject on Pass 2 (after PreloadRequiredAssets) BOTH when asset default is empty
	//    AND when the asset has a different non-empty default.
	// 3A. Asset has empty default: Pass 1 (cold) -> PreloadRequiredAssets -> Pass 2 (under GCompilingBlueprint).
	{
		UEdGraphPin* LegacyObjPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObj")), EGPD_Input);
		if (!TestNotNull(TEXT("LegacyObj pin materialized"), LegacyObjPin)) return false;
		LegacyObjPin->DefaultObject = nullptr;
		LegacyObjPin->DefaultValue = SavedObjPath;
		LegacyObjPin->AutogeneratedDefaultValue.Empty();

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}
		TestNull(TEXT("Pass 1 (empty asset default): ReconstructNode did NOT sync-load cold legacy object"),
			FindObject<UObject>(nullptr, *SavedObjPath));

		UEdGraphPin* Pass1Pin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObj")), EGPD_Input);
		if (!TestNotNull(TEXT("Pass 1 (empty asset default): LegacyObj pin exists"), Pass1Pin)) return false;
		TestNull(TEXT("Pass 1 (empty asset default): DefaultObject remains null while cold"),
			Pass1Pin->DefaultObject.Get());
		TestTrue(TEXT("Pass 1 (empty asset default): DefaultValue cleared for K2 schema validity"),
			Pass1Pin->DefaultValue.IsEmpty());
		TestTrue(TEXT("Pass 1 (empty asset default): AutogeneratedDefaultValue was NOT clobbered"),
			Pass1Pin->AutogeneratedDefaultValue.IsEmpty());

		CamNode->PreloadRequiredAssets();
		TestNotNull(TEXT("PreloadRequiredAssets preloaded deferred legacy object from PendingLegacyObjectDefaults"),
			FindObject<UObject>(nullptr, *SavedObjPath));

		// Pass 2: ReconstructNode under GCompilingBlueprint == true (without re-seeding DefaultValue) recovers DefaultObject.
		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}
		UEdGraphPin* Pass2Pin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObj")), EGPD_Input);
		if (!TestNotNull(TEXT("Pass 2 (empty asset default): LegacyObj pin exists"), Pass2Pin)) return false;
		TestNotNull(TEXT("Pass 2 (empty asset default): DefaultObject recovered from PendingLegacyObjectDefaults"),
			Pass2Pin->DefaultObject.Get());
		if (Pass2Pin->DefaultObject)
		{
			TestEqual(TEXT("Pass 2 (empty asset default): recovered DefaultObject path matches SavedObjPath"),
				Pass2Pin->DefaultObject->GetPathName(), SavedObjPath);
		}
		TestTrue(TEXT("Pass 2 (empty asset default): DefaultValue remains empty"),
			Pass2Pin->DefaultValue.IsEmpty());
		TestTrue(TEXT("Pass 2 (empty asset default): AutogeneratedDefaultValue was NOT clobbered"),
			Pass2Pin->AutogeneratedDefaultValue.IsEmpty());

		// Clear pointer reference so UnloadPackageByName can cleanly unload SavedObjPath for Case 3B.
		Pass2Pin->DefaultObject = nullptr;
	}

	// 3B. Asset has a DIFFERENT non-empty default: Pass 1 (cold) -> PreloadRequiredAssets -> Pass 2 recovers user path
	//     and preserves the asset's AutogeneratedDefaultValue throughout.
	{
		UnloadPackageByName(ObjPkgName);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		if (!TestNull(TEXT("Precondition 3B: cold legacy Object asset unloaded"),
				FindObject<UObject>(nullptr, *SavedObjPath)))
		{
			return false;
		}

		TStrongObjectPtr<UComposableCameraTypeAsset> AssetDefaultObj(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CCSAssetDefaultObj_3B")));
		const FString AssetDefaultPath = AssetDefaultObj->GetPathName();

		UComposableCameraFieldOfViewNode* HostNode =
			NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
		TypeAsset->NodeTemplates.Add(HostNode);
		TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		TypeAsset->ExecutionOrder = { 0 };
		TypeAsset->NodePinOverrides.SetNum(1);
		{
			FComposableCameraPinOverride AssetDefaultOverride;
			AssetDefaultOverride.PinName = TEXT("LegacyObjWithAssetDefault");
			AssetDefaultOverride.bHasDefaultOverride = true;
			AssetDefaultOverride.DefaultValueOverride = AssetDefaultPath;
			TypeAsset->NodePinOverrides[0].Overrides.Add(AssetDefaultOverride);

			FComposableCameraExposedParameter NonEmptyDefaultParam;
			NonEmptyDefaultParam.ParameterName = TEXT("LegacyObjWithAssetDefault");
			NonEmptyDefaultParam.TargetNodeIndex = 0;
			NonEmptyDefaultParam.TargetPinName = TEXT("LegacyObjWithAssetDefault");
			NonEmptyDefaultParam.PinType = EComposableCameraPinType::Object;
			NonEmptyDefaultParam.bRequired = true;
			TypeAsset->ExposedParameters.Add(NonEmptyDefaultParam);
		}

		CamNode->ReconstructNode();
		UEdGraphPin* NonEmptyDefaultPin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObjWithAssetDefault")), EGPD_Input);
		if (!TestNotNull(TEXT("LegacyObjWithAssetDefault pin materialized"), NonEmptyDefaultPin)) return false;
		TestTrue(TEXT("Precondition 3B: pin seeded with AssetDefaultObj"),
			NonEmptyDefaultPin->DefaultObject.Get() == AssetDefaultObj.Get());
		TestEqual(TEXT("Precondition 3B: pin seeded AutogeneratedDefaultValue with AssetDefaultPath"),
			NonEmptyDefaultPin->AutogeneratedDefaultValue, AssetDefaultPath);

		// Simulate a legacy node pin with an unresolved user override path (clearing AutogeneratedDefaultValue
		// as older saved nodes had) while TypeAsset defines AssetDefaultObj.
		NonEmptyDefaultPin->DefaultObject = nullptr;
		NonEmptyDefaultPin->DefaultValue = SavedObjPath;
		NonEmptyDefaultPin->AutogeneratedDefaultValue.Empty();

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}
		TestNull(TEXT("Pass 1 (non-empty asset default): ReconstructNode did NOT sync-load cold legacy object"),
			FindObject<UObject>(nullptr, *SavedObjPath));

		UEdGraphPin* Pass1Pin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObjWithAssetDefault")), EGPD_Input);
		if (!TestNotNull(TEXT("Pass 1 (non-empty asset default): pin exists"), Pass1Pin)) return false;
		TestNull(TEXT("Pass 1 (non-empty asset default): DefaultObject stayed null pending Pass 2 (not overwritten by AssetDefaultObj)"),
			Pass1Pin->DefaultObject.Get());
		TestTrue(TEXT("Pass 1 (non-empty asset default): DefaultValue cleared for K2 schema validity"),
			Pass1Pin->DefaultValue.IsEmpty());
		TestEqual(TEXT("Pass 1 (non-empty asset default): AutogeneratedDefaultValue preserved AssetDefaultPath"),
			Pass1Pin->AutogeneratedDefaultValue, AssetDefaultPath);

		CamNode->PreloadRequiredAssets();
		TestNotNull(TEXT("PreloadRequiredAssets (non-empty asset default) preloaded deferred legacy object"),
			FindObject<UObject>(nullptr, *SavedObjPath));

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}
		UEdGraphPin* Pass2Pin = CamNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("LegacyObjWithAssetDefault")), EGPD_Input);
		if (!TestNotNull(TEXT("Pass 2 (non-empty asset default): pin exists"), Pass2Pin)) return false;
		TestNotNull(TEXT("Pass 2 (non-empty asset default): DefaultObject recovered SavedObjPath"),
			Pass2Pin->DefaultObject.Get());
		if (Pass2Pin->DefaultObject)
		{
			TestEqual(TEXT("Pass 2 (non-empty asset default): recovered DefaultObject matches SavedObjPath (not AssetDefaultObj)"),
				Pass2Pin->DefaultObject->GetPathName(), SavedObjPath);
		}
		TestTrue(TEXT("Pass 2 (non-empty asset default): DefaultValue remains empty"),
			Pass2Pin->DefaultValue.IsEmpty());
		TestEqual(TEXT("Pass 2 (non-empty asset default): AutogeneratedDefaultValue preserved AssetDefaultPath"),
			Pass2Pin->AutogeneratedDefaultValue, AssetDefaultPath);
		TestTrue(TEXT("Pass 2 (non-empty asset default): pin recognized as modified vs AssetDefaultPath"),
			ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(Pass2Pin));

		Pass2Pin->DefaultObject = nullptr;
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4SplitStructSuppressionPreservesAuthoredSubPinDefaultsAndZeroEditsTest,
	"ComposableCameraSystem.Batch4.Uncooked.SplitStructSuppressionPreservesAuthoredSubPinDefaultsAndZeroEdits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4SplitStructSuppressionPreservesAuthoredSubPinDefaultsAndZeroEditsTest::RunTest(const FString&)
{
	const UEdGraphSchema_K2* Schema = GetDefault<UEdGraphSchema_K2>();
	const UFunction* WildcardSetterFn = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, SetParameterBlockValue));

	auto FindSubPinBySuffix = [](UEdGraphPin* ParentPin, const TCHAR* Suffix) -> UEdGraphPin*
	{
		if (!ParentPin)
		{
			return nullptr;
		}
		for (UEdGraphPin* SubPin : ParentPin->SubPins)
		{
			if (SubPin && SubPin->PinName.ToString().EndsWith(Suffix))
			{
				return SubPin;
			}
		}
		return nullptr;
	};

	// --- Direction A: Untouched authored sub-pin default ("ShotA") survives compile when sibling sub-pin is wired ---
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* HostNode =
			NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
		TypeAsset->NodeTemplates.Add(HostNode);
		TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		TypeAsset->ExecutionOrder = { 0 };
		TypeAsset->NodePinOverrides.SetNum(1);
		{
			FComposableCameraPinOverride HandleOverride;
			HandleOverride.PinName = TEXT("RowHandle");
			HandleOverride.bHasDefaultOverride = true;
			HandleOverride.DefaultValueOverride = TEXT("(DataTable=None,RowName=\"ShotA\")");
			TypeAsset->NodePinOverrides[0].Overrides.Add(HandleOverride);

			FComposableCameraExposedParameter HandleParam;
			HandleParam.ParameterName = TEXT("RowHandle");
			HandleParam.TargetNodeIndex = 0;
			HandleParam.TargetPinName = TEXT("RowHandle");
			HandleParam.PinType = EComposableCameraPinType::Struct;
			HandleParam.StructType = FDataTableRowHandle::StaticStruct();
			HandleParam.bRequired = true;
			TypeAsset->ExposedParameters.Add(HandleParam);
		}

		TStrongObjectPtr<UBlueprint> BP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4SplitDirA")));
		if (!TestNotNull(TEXT("Direction A Blueprint created"), BP.Get())) return false;
		UEdGraph* Graph = BP->UbergraphPages[0];

		UK2Node_CustomEvent* EntryEvent = NewObject<UK2Node_CustomEvent>(Graph);
		Graph->AddNode(EntryEvent, false, false);
		EntryEvent->CustomFunctionName = TEXT("TestDirectionA");
		EntryEvent->AllocateDefaultPins();
		FEdGraphPinType DataTablePinType;
		DataTablePinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		DataTablePinType.PinSubCategoryObject = UDataTable::StaticClass();
		UEdGraphPin* OutDataTablePin = EntryEvent->CreateUserDefinedPin(TEXT("InTable"), DataTablePinType, EGPD_Output);
		if (!TestNotNull(TEXT("Direction A InTable output pin created"), OutDataTablePin)) return false;

		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();
		EntryEvent->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());
		CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
		CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

		UEdGraphPin* HandlePin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
		if (!TestNotNull(TEXT("Direction A RowHandle pin materialized"), HandlePin)) return false;
		Schema->SplitPin(HandlePin, /*bNotify=*/false);
		UEdGraphPin* DataTableSubPin = FindSubPinBySuffix(HandlePin, TEXT("_DataTable"));
		UEdGraphPin* RowNameSubPin = FindSubPinBySuffix(HandlePin, TEXT("_RowName"));
		if (!TestNotNull(TEXT("Direction A DataTable sub-pin found"), DataTableSubPin)) return false;
		if (!TestNotNull(TEXT("Direction A RowName sub-pin found"), RowNameSubPin)) return false;

		TestEqual(TEXT("Direction A precondition: RowName starts at ShotA"), RowNameSubPin->DefaultValue, FString(TEXT("ShotA")));
		TestEqual(TEXT("Direction A precondition: RowName AutogeneratedDefaultValue starts at ShotA"),
			RowNameSubPin->AutogeneratedDefaultValue, FString(TEXT("ShotA")));

		// Wire DataTable sub-pin, leave RowName untouched at "ShotA".
		OutDataTablePin->MakeLinkTo(DataTableSubPin);

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}

		UEdGraphPin* ReconstructedHandle = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
		UEdGraphPin* ReconstructedRowName = FindSubPinBySuffix(ReconstructedHandle, TEXT("_RowName"));
		if (!TestNotNull(TEXT("Direction A RowName sub-pin survived GCompilingBlueprint ReconstructNode"), ReconstructedRowName)) return false;
		TestEqual(TEXT("Direction A: untouched RowName stayed 'ShotA' (not clobbered to 'None')"),
			ReconstructedRowName->DefaultValue, FString(TEXT("ShotA")));
		TestEqual(TEXT("Direction A: RowName AutogeneratedDefaultValue stayed 'ShotA'"),
			ReconstructedRowName->AutogeneratedDefaultValue, FString(TEXT("ShotA")));

		FCompilerResultsLog Results;
		FKismetEditorUtilities::CompileBlueprint(BP.Get(), EBlueprintCompileOptions::SaveIntermediateProducts, &Results);
		TestEqual(TEXT("Direction A Blueprint compiled with 0 errors"), Results.NumErrors, 0);
		TestEqual(TEXT("Direction A Blueprint status is BS_UpToDate"),
			static_cast<int32>(BP->Status), static_cast<int32>(BS_UpToDate));

		// Verify expanded UK2Node_MakeStruct carried RowName = "ShotA" into intermediate graph.
		FString ExpandedRowNameDefault;
		for (const TObjectPtr<UEdGraph>& IntermGraph : BP->IntermediateGeneratedGraphs)
		{
			if (!IntermGraph) continue;
			for (UEdGraphNode* Node : IntermGraph->Nodes)
			{
				if (UK2Node_MakeStruct* MakeNode = Cast<UK2Node_MakeStruct>(Node);
					MakeNode && MakeNode->StructType == FDataTableRowHandle::StaticStruct())
				{
					if (UEdGraphPin* MakeRowPin = MakeNode->FindPin(TEXT("RowName"), EGPD_Input))
					{
						ExpandedRowNameDefault = MakeRowPin->DefaultValue;
					}
				}
			}
		}
		TestEqual(TEXT("Direction A: expanded MakeStruct preserved untouched RowName='ShotA'"),
			ExpandedRowNameDefault, FString(TEXT("ShotA")));
	}

	// --- Direction B: Editing non-zero authored sub-pin to C++ zero ("None" / "0.0") with NO wires emits setter ---
	{
		TStrongObjectPtr<UUserDefinedStruct> FloatObjUDS(
			FStructureEditorUtils::CreateUserDefinedStruct(GetTransientPackage(), NAME_None, RF_Transient));
		if (!TestNotNull(TEXT("Direction B FloatObjUDS created"), FloatObjUDS.Get())) return false;
		{
			const FEdGraphPinType DoubleMemberType(
				UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Double, nullptr,
				EPinContainerType::None, false, FEdGraphTerminalType());
			const FEdGraphPinType ObjMemberType(
				UEdGraphSchema_K2::PC_Object, NAME_None, UObject::StaticClass(),
				EPinContainerType::None, false, FEdGraphTerminalType());
			TestTrue(TEXT("Added double member to FloatObjUDS"),
				FStructureEditorUtils::AddVariable(FloatObjUDS.Get(), DoubleMemberType));
			TestTrue(TEXT("Added UObject* member to FloatObjUDS"),
				FStructureEditorUtils::AddVariable(FloatObjUDS.Get(), ObjMemberType));
			if (GEditor)
			{
				GEditor->ResetTransaction(FText::GetEmpty());
			}
		}

		FString NumPropName;
		FString ObjPropName;
		for (TFieldIterator<FProperty> PropIt(FloatObjUDS.Get()); PropIt; ++PropIt)
		{
			if (CastField<FDoubleProperty>(*PropIt) || CastField<FFloatProperty>(*PropIt))
			{
				NumPropName = PropIt->GetName();
			}
			else if (CastField<FObjectPropertyBase>(*PropIt))
			{
				ObjPropName = PropIt->GetName();
			}
		}
		if (!TestFalse(TEXT("FloatObjUDS numeric property name found"), NumPropName.IsEmpty())) return false;
		if (!TestFalse(TEXT("FloatObjUDS object property name found"), ObjPropName.IsEmpty())) return false;

		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* HostNode =
			NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
		TypeAsset->NodeTemplates.Add(HostNode);
		TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		TypeAsset->ExecutionOrder = { 0 };
		TypeAsset->NodePinOverrides.SetNum(1);
		{
			FComposableCameraPinOverride HandleOverride;
			HandleOverride.PinName = TEXT("RowHandle");
			HandleOverride.bHasDefaultOverride = true;
			HandleOverride.DefaultValueOverride = TEXT("(DataTable=None,RowName=\"ShotA\")");
			TypeAsset->NodePinOverrides[0].Overrides.Add(HandleOverride);

			FComposableCameraPinOverride UdsOverride;
			UdsOverride.PinName = TEXT("FloatObjParam");
			UdsOverride.bHasDefaultOverride = true;
			UdsOverride.DefaultValueOverride = FString::Printf(TEXT("(%s=500.0,%s=None)"), *NumPropName, *ObjPropName);
			TypeAsset->NodePinOverrides[0].Overrides.Add(UdsOverride);

			FComposableCameraExposedParameter HandleParam;
			HandleParam.ParameterName = TEXT("RowHandle");
			HandleParam.TargetNodeIndex = 0;
			HandleParam.TargetPinName = TEXT("RowHandle");
			HandleParam.PinType = EComposableCameraPinType::Struct;
			HandleParam.StructType = FDataTableRowHandle::StaticStruct();
			HandleParam.bRequired = true;
			TypeAsset->ExposedParameters.Add(HandleParam);

			FComposableCameraExposedParameter UdsParam;
			UdsParam.ParameterName = TEXT("FloatObjParam");
			UdsParam.TargetNodeIndex = 0;
			UdsParam.TargetPinName = TEXT("FloatObjParam");
			UdsParam.PinType = EComposableCameraPinType::Struct;
			UdsParam.StructType = FloatObjUDS.Get();
			UdsParam.bRequired = true;
			TypeAsset->ExposedParameters.Add(UdsParam);
		}

		// Use UK2Node_ActivateComposableCameraFromDataTable (ShouldSkipUnmodifiedRequiredPinsInExpansion() == true)
		// so ExpandNode gates setter emission strictly on HasAnyModifiedPinDefault!
		TStrongObjectPtr<UDataTable> ParamTable(NewObject<UDataTable>(GetTransientPackage()));
		ParamTable->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
		{
			FComposableCameraParameterTableRow Row;
			Row.CameraType = TypeAsset.Get();
			ParamTable->AddRow(TEXT("ZeroEditRow"), Row);
		}

		TStrongObjectPtr<UBlueprint> DTBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4SplitDirB")));
		if (!TestNotNull(TEXT("Direction B Blueprint created"), DTBP.Get())) return false;
		UEdGraph* Graph = DTBP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
			DTBP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);

		UK2Node_ActivateComposableCameraFromDataTable* DTNode =
			NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
		Graph->AddNode(DTNode, false, false);
		DTNode->PostPlacedNewNode();
		DTNode->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(DTNode->GetExecPin());

		UEdGraphPin* DTPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName);
		DTPin->DefaultObject = ParamTable.Get();
		DTNode->PinDefaultValueChanged(DTPin);
		UEdGraphPin* RowPin = DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName);
		RowPin->DefaultValue = TEXT("ZeroEditRow");
		DTNode->PinDefaultValueChanged(RowPin);

		UEdGraphPin* HandlePin = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
		UEdGraphPin* UdsPin = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("FloatObjParam")), EGPD_Input);
		if (!TestNotNull(TEXT("Direction B RowHandle pin materialized"), HandlePin)) return false;
		if (!TestNotNull(TEXT("Direction B FloatObjParam pin materialized"), UdsPin)) return false;

		Schema->SplitPin(HandlePin, /*bNotify=*/false);
		Schema->SplitPin(UdsPin, /*bNotify=*/false);

		UEdGraphPin* RowNameSubPin = FindSubPinBySuffix(HandlePin, TEXT("_RowName"));
		UEdGraphPin* NumSubPin = nullptr;
		for (UEdGraphPin* Sub : UdsPin->SubPins)
		{
			if (Sub && Sub->PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
			{
				NumSubPin = Sub;
				break;
			}
		}
		if (!TestNotNull(TEXT("Direction B RowName sub-pin found"), RowNameSubPin)) return false;
		if (!TestNotNull(TEXT("Direction B numeric sub-pin found"), NumSubPin)) return false;

		// Edit authored non-zero defaults explicitly to C++ zero ("None" and "0.0") with NO wires.
		RowNameSubPin->DefaultValue = TEXT("None");
		NumSubPin->DefaultValue = TEXT("0.0");

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			DTNode->ReconstructNode();

			UEdGraphPin* ReconstructedHandle = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("RowHandle")), EGPD_Input);
			UEdGraphPin* ReconstructedUds = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("FloatObjParam")), EGPD_Input);
			UEdGraphPin* ReconstructedRowName = FindSubPinBySuffix(ReconstructedHandle, TEXT("_RowName"));
			UEdGraphPin* ReconstructedNum = nullptr;
			if (ReconstructedUds)
			{
				for (UEdGraphPin* Sub : ReconstructedUds->SubPins)
				{
					if (Sub && Sub->PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
					{
						ReconstructedNum = Sub;
						break;
					}
				}
			}

			if (!TestNotNull(TEXT("Direction B RowName survived reconstruct"), ReconstructedRowName)) return false;
			if (!TestNotNull(TEXT("Direction B Num survived reconstruct"), ReconstructedNum)) return false;

			TestEqual(TEXT("Direction B: RowName kept explicit zero edit 'None'"),
				ReconstructedRowName->DefaultValue, FString(TEXT("None")));
			TestEqual(TEXT("Direction B: RowName preserved AutogeneratedDefaultValue 'ShotA'"),
				ReconstructedRowName->AutogeneratedDefaultValue, FString(TEXT("ShotA")));
			TestTrue(TEXT("Direction B: HasAnyModifiedPinDefault(RowHandle) is TRUE under GCompilingBlueprint"),
				ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ReconstructedHandle));

			double ParsedNumCur = -1.0;
			double ParsedNumAuto = -1.0;
			TestTrue(TEXT("Direction B: Num DefaultValue parsed"), FDefaultValueHelper::ParseDouble(ReconstructedNum->DefaultValue, ParsedNumCur));
			TestTrue(TEXT("Direction B: Num AutogeneratedDefaultValue parsed"), FDefaultValueHelper::ParseDouble(ReconstructedNum->AutogeneratedDefaultValue, ParsedNumAuto));
			TestTrue(TEXT("Direction B: Num kept explicit zero edit 0.0"), FMath::IsNearlyEqual(ParsedNumCur, 0.0, 1e-6));
			TestTrue(TEXT("Direction B: Num preserved AutogeneratedDefaultValue 500.0"), FMath::IsNearlyEqual(ParsedNumAuto, 500.0, 1e-6));
			TestTrue(TEXT("Direction B: HasAnyModifiedPinDefault(FloatObjParam) is TRUE under GCompilingBlueprint"),
				ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(ReconstructedUds));
		}

		FCompilerResultsLog DTResults;
		FKismetEditorUtilities::CompileBlueprint(DTBP.Get(), EBlueprintCompileOptions::None, &DTResults);
		TestEqual(TEXT("Direction B Blueprint compiled with 0 errors"), DTResults.NumErrors, 0);
		TestEqual(TEXT("Direction B Blueprint status is BS_UpToDate"),
			static_cast<int32>(DTBP->Status), static_cast<int32>(BS_UpToDate));

		UBlueprintGeneratedClass* GenClass = Cast<UBlueprintGeneratedClass>(DTBP->GeneratedClass);
		if (!TestNotNull(TEXT("Direction B GeneratedClass valid"), GenClass)) return false;
		UFunction* UberFunc = GenClass->UberGraphFunction;
		if (!TestNotNull(TEXT("Direction B UberGraphFunction valid"), UberFunc)) return false;
		TArray<int32> SetterOffsets;
		FindFunctionCallBytecodeOffsets(UberFunc, WildcardSetterFn, SetterOffsets);
		TestEqual(TEXT("Direction B: both zero-edited split struct pins emitted SetParameterBlockValue setters (not dropped)"),
			SetterOffsets.Num(), 2);
	}

	// --- Direction A & B on UK2Node_AddCameraAction ---
	{
		const FString ActionUniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		UPackage* ActionBPPkg = CreatePackage(*(TEXT("/Temp/Batch4SplitActionBP_") + ActionUniqueId));
		ActionBPPkg->SetFlags(RF_Transient);
		TStrongObjectPtr<UBlueprint> ActionBP(FKismetEditorUtilities::CreateBlueprint(
			UComposableCameraActionBase::StaticClass(),
			ActionBPPkg,
			FName(*(TEXT("BP_Batch4SplitRowAction_") + ActionUniqueId)),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()));
		if (!TestNotNull(TEXT("ActionBP created"), ActionBP.Get())) return false;

		FEdGraphPinType HandleVarType;
		HandleVarType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		HandleVarType.PinSubCategoryObject = FDataTableRowHandle::StaticStruct();
		TestTrue(TEXT("Added ActionRowHandle variable to ActionBP"),
			FBlueprintEditorUtils::AddMemberVariable(ActionBP.Get(), TEXT("ActionRowHandle"), HandleVarType));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(ActionBP.Get(), TEXT("ActionRowHandle"), /*bNewBlueprintOnly=*/false);
		FKismetEditorUtilities::CompileBlueprint(ActionBP.Get());
		if (!TestNotNull(TEXT("ActionBP GeneratedClass valid"), ActionBP->GeneratedClass.Get())) return false;

		TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(
			NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
		UComposableCameraActionBase* ActionTemplate =
			NewObject<UComposableCameraActionBase>(ActionAsset.Get(), ActionBP->GeneratedClass);
		ActionAsset->ActionTemplate = ActionTemplate;
		if (FStructProperty* HandleProp = FindFProperty<FStructProperty>(ActionTemplate->GetClass(), TEXT("ActionRowHandle")))
		{
			FDataTableRowHandle* HandleMem = HandleProp->ContainerPtrToValuePtr<FDataTableRowHandle>(ActionTemplate);
			HandleMem->DataTable = nullptr;
			HandleMem->RowName = TEXT("ShotA");
		}

		TStrongObjectPtr<UBlueprint> CallerBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4AddActionSplitZero")));
		if (!TestNotNull(TEXT("Action caller Blueprint created"), CallerBP.Get())) return false;
		UEdGraph* Graph = CallerBP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
			CallerBP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_AddCameraAction* ActionNode = NewObject<UK2Node_AddCameraAction>(Graph);
		Graph->AddNode(ActionNode, false, false);
		ActionNode->PostPlacedNewNode();
		ActionNode->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(ActionNode->GetExecPin());

		UEdGraphPin* ActionAssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"));
		ActionAssetPin->DefaultObject = ActionAsset.Get();
		ActionNode->PinDefaultValueChanged(ActionAssetPin);

		UEdGraphPin* ActionHandlePin = ActionNode->FindPin(
			ComposableCameraK2ParameterPins::PinName(TEXT("ActionRowHandle")), EGPD_Input);
		if (!TestNotNull(TEXT("AddCameraAction ActionRowHandle pin materialized"), ActionHandlePin)) return false;
		Schema->SplitPin(ActionHandlePin, /*bNotify=*/false);

		UEdGraphPin* ActionRowNamePin = FindSubPinBySuffix(ActionHandlePin, TEXT("_RowName"));
		if (!TestNotNull(TEXT("AddCameraAction RowName sub-pin found"), ActionRowNamePin)) return false;
		TestEqual(TEXT("AddCameraAction RowName starts at ShotA"), ActionRowNamePin->DefaultValue, FString(TEXT("ShotA")));

		// Direction A: reconstruct untouched under GCompilingBlueprint -> stays "ShotA".
		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			ActionNode->ReconstructNode();
		}
		ActionHandlePin = ActionNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("ActionRowHandle")), EGPD_Input);
		ActionRowNamePin = FindSubPinBySuffix(ActionHandlePin, TEXT("_RowName"));
		if (!TestNotNull(TEXT("AddCameraAction RowName survived Direction A reconstruct"), ActionRowNamePin)) return false;
		TestEqual(TEXT("AddCameraAction Direction A: untouched RowName stayed 'ShotA'"),
			ActionRowNamePin->DefaultValue, FString(TEXT("ShotA")));

		// Direction B: edit RowName -> "None" with NO wires, compile -> SetParameterBlockValue IS emitted!
		ActionRowNamePin->DefaultValue = TEXT("None");
		FCompilerResultsLog ActionResults;
		FKismetEditorUtilities::CompileBlueprint(CallerBP.Get(), EBlueprintCompileOptions::None, &ActionResults);
		TestEqual(TEXT("AddCameraAction Direction B Blueprint compiled with 0 errors"), ActionResults.NumErrors, 0);
		TestEqual(TEXT("AddCameraAction Direction B Blueprint status is BS_UpToDate"),
			static_cast<int32>(CallerBP->Status), static_cast<int32>(BS_UpToDate));
		UBlueprintGeneratedClass* ActionCallerClass = Cast<UBlueprintGeneratedClass>(CallerBP->GeneratedClass);
		if (!TestNotNull(TEXT("AddCameraAction Direction B GeneratedClass valid"), ActionCallerClass)) return false;
		TArray<int32> ActionSetterOffsets;
		FindFunctionCallBytecodeOffsets(ActionCallerClass->UberGraphFunction, WildcardSetterFn, ActionSetterOffsets);
		TestEqual(TEXT("AddCameraAction Direction B: zero-edited RowName emitted SetParameterBlockValue"),
			ActionSetterOffsets.Num(), 1);
	}

	// --- Nested split struct under GCompilingBlueprint == true does NOT sync-load at depth 2 ---
	{
		const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		const FString MountRoot = FString::Printf(TEXT("/Game/__CCSBatch4NestedSplitNoSync_%s/"), *UniqueId);
		const FString TempDir = FPaths::Combine(
			FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSBatch4NestedSplitNoSync_%s"), *UniqueId));
		const FString TablePkgName = MountRoot + TEXT("ColdNestedSplitTable");

		IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

		auto UnloadTempPackage = [&TablePkgName]()
		{
			if (UPackage* LoadedPkg = FindPackage(nullptr, *TablePkgName))
			{
				ResetLoaders(LoadedPkg);
				TArray<UObject*> ObjectsInPkg;
				GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
				for (UObject* Obj : ObjectsInPkg)
				{
					if (Obj)
					{
						Obj->ClearFlags(RF_Public | RF_Standalone);
						Obj->MarkAsGarbage();
					}
				}
				LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
				LoadedPkg->MarkAsGarbage();
			}
			CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		};

		ON_SCOPE_EXIT
		{
			UnloadTempPackage();
			IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
		};

		FString SavedTablePath;
		{
			UPackage* Pkg = CreatePackage(*TablePkgName);
			UDataTable* SavedTable = NewObject<UDataTable>(
				Pkg, TEXT("ColdNestedSplitTable"), RF_Public | RF_Standalone);
			SavedTable->RowStruct = FTableRowBase::StaticStruct();
			const FString Filename = FPackageName::LongPackageNameToFilename(
				TablePkgName, FPackageName::GetAssetPackageExtension());
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			SaveArgs.bSlowTask = false;
			if (!TestTrue(TEXT("Saved cold nested split UDataTable to disk"),
					UPackage::SavePackage(Pkg, SavedTable, *Filename, SaveArgs)))
			{
				return false;
			}
			SavedTablePath = SavedTable->GetPathName();
		}

		UnloadTempPackage();
		if (!TestNull(TEXT("Precondition: cold nested DataTable unloaded"),
				FindObject<UObject>(nullptr, *SavedTablePath)))
		{
			return false;
		}

		TStrongObjectPtr<UUserDefinedStruct> OuterUDS(
			FStructureEditorUtils::CreateUserDefinedStruct(GetTransientPackage(), NAME_None, RF_Transient));
		if (!TestNotNull(TEXT("OuterUDS created for nested split test"), OuterUDS.Get())) return false;
		{
			const FEdGraphPinType HandleMemberType(
				UEdGraphSchema_K2::PC_Struct, NAME_None, FDataTableRowHandle::StaticStruct(),
				EPinContainerType::None, false, FEdGraphTerminalType());
			TestTrue(TEXT("Added FDataTableRowHandle member to OuterUDS"),
				FStructureEditorUtils::AddVariable(OuterUDS.Get(), HandleMemberType));
			if (GEditor)
			{
				GEditor->ResetTransaction(FText::GetEmpty());
			}
		}

		FString InnerPropName;
		for (TFieldIterator<FProperty> PropIt(OuterUDS.Get()); PropIt; ++PropIt)
		{
			if (const FStructProperty* StructProp = CastField<FStructProperty>(*PropIt);
				StructProp && StructProp->Struct == FDataTableRowHandle::StaticStruct())
			{
				InnerPropName = StructProp->GetName();
				break;
			}
		}
		if (!TestFalse(TEXT("OuterUDS inner FDataTableRowHandle property name found"), InnerPropName.IsEmpty())) return false;

		const FString ColdInnerDefault = FString::Printf(
			TEXT("(DataTable=\"%s\",RowName=\"ShotA\")"), *SavedTablePath);
		const FString ColdOuterDefault = FString::Printf(
			TEXT("(%s=%s)"), *InnerPropName, *ColdInnerDefault);

		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* HostNode =
			NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
		TypeAsset->NodeTemplates.Add(HostNode);
		TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
		TypeAsset->ExecutionOrder = { 0 };
		TypeAsset->NodePinOverrides.SetNum(1);
		{
			FComposableCameraExposedParameter OuterParam;
			OuterParam.ParameterName = TEXT("OuterNested");
			OuterParam.TargetNodeIndex = 0;
			OuterParam.TargetPinName = TEXT("OuterNested");
			OuterParam.PinType = EComposableCameraPinType::Struct;
			OuterParam.StructType = OuterUDS.Get();
			OuterParam.bRequired = true;
			TypeAsset->ExposedParameters.Add(OuterParam);
		}

		TStrongObjectPtr<UBlueprint> NestedBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4NestedSplitNoSync")));
		if (!TestNotNull(TEXT("Nested split Blueprint created"), NestedBP.Get())) return false;
		UEdGraph* Graph = NestedBP->UbergraphPages[0];
		int32 EventY = 0;
		UK2Node_Event* BeginPlay = FKismetEditorUtilities::AddDefaultEventNode(
			NestedBP.Get(), Graph, FName(TEXT("ReceiveBeginPlay")), AActor::StaticClass(), EventY);
		UK2Node_ActivateComposableCamera* CamNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
		Graph->AddNode(CamNode, false, false);
		CamNode->PostPlacedNewNode();
		CamNode->AllocateDefaultPins();
		BeginPlay->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(CamNode->GetExecPin());
		CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
		CamNode->PinDefaultValueChanged(CamNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

		UEdGraphPin* OuterPin = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OuterNested")), EGPD_Input);
		if (!TestNotNull(TEXT("OuterNested pin materialized"), OuterPin)) return false;
		Schema->SplitPin(OuterPin, /*bNotify=*/false);

		UEdGraphPin* InnerHandlePin = nullptr;
		for (UEdGraphPin* Sub : OuterPin->SubPins)
		{
			if (Sub && Sub->PinType.PinSubCategoryObject == FDataTableRowHandle::StaticStruct())
			{
				InnerHandlePin = Sub;
				break;
			}
		}
		if (!TestNotNull(TEXT("InnerHandle sub-pin found on OuterNested"), InnerHandlePin)) return false;
		Schema->SplitPin(InnerHandlePin, /*bNotify=*/false);

		// Simulate saved authored nested split defaults carrying ColdInnerDefault on Outer_Inner
		// (so splitting Outer_Inner during RestoreSplitPinsWithoutSyncLoad encounters a non-empty cold DefaultValue!).
		InnerHandlePin->DefaultValue = ColdInnerDefault;
		InnerHandlePin->AutogeneratedDefaultValue = ColdInnerDefault;
		UEdGraphPin* LeafRowNamePin = FindSubPinBySuffix(InnerHandlePin, TEXT("_RowName"));
		if (!TestNotNull(TEXT("Leaf RowName sub-pin found"), LeafRowNamePin)) return false;
		LeafRowNamePin->DefaultValue = TEXT("ShotA");
		LeafRowNamePin->AutogeneratedDefaultValue = TEXT("ShotA");

		// Author ColdOuterDefault on TypeAsset so AllocateDefaultPins seeds OuterPin->DefaultValue = ColdOuterDefault.
		{
			FComposableCameraPinOverride OuterOverride;
			OuterOverride.PinName = TEXT("OuterNested");
			OuterOverride.bHasDefaultOverride = true;
			OuterOverride.DefaultValueOverride = ColdOuterDefault;
			TypeAsset->NodePinOverrides[0].Overrides.Add(OuterOverride);
		}

		{
			TGuardValue<bool> CompilingGuard(GCompilingBlueprint, true);
			CamNode->ReconstructNode();
		}
		TestNull(TEXT("Nested split ReconstructNode under GCompilingBlueprint did NOT sync-load cold DataTable at depth 2"),
			FindObject<UObject>(nullptr, *SavedTablePath));

		UEdGraphPin* ReconstructedOuter = CamNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("OuterNested")), EGPD_Input);
		UEdGraphPin* ReconstructedInner = nullptr;
		if (ReconstructedOuter)
		{
			for (UEdGraphPin* Sub : ReconstructedOuter->SubPins)
			{
				if (Sub && Sub->PinType.PinSubCategoryObject == FDataTableRowHandle::StaticStruct())
				{
					ReconstructedInner = Sub;
					break;
				}
			}
		}
		UEdGraphPin* ReconstructedLeafRowName = FindSubPinBySuffix(ReconstructedInner, TEXT("_RowName"));
		if (!TestNotNull(TEXT("Nested leaf RowName survived GCompilingBlueprint ReconstructNode"), ReconstructedLeafRowName)) return false;
		TestEqual(TEXT("Nested leaf RowName preserved 'ShotA'"), ReconstructedLeafRowName->DefaultValue, FString(TEXT("ShotA")));
		TestEqual(TEXT("Nested leaf RowName preserved AutogeneratedDefaultValue 'ShotA'"),
			ReconstructedLeafRowName->AutogeneratedDefaultValue, FString(TEXT("ShotA")));

		FCompilerResultsLog NestedResults;
		FKismetEditorUtilities::CompileBlueprint(NestedBP.Get(), EBlueprintCompileOptions::None, &NestedResults);
		TestEqual(TEXT("Nested split Blueprint compiled with 0 errors"), NestedResults.NumErrors, 0);
		TestEqual(TEXT("Nested split Blueprint status is BS_UpToDate"),
			static_cast<int32>(NestedBP->Status), static_cast<int32>(BS_UpToDate));
		TestNull(TEXT("Nested split CompileBlueprint did NOT sync-load cold DataTable"),
			FindObject<UObject>(nullptr, *SavedTablePath));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSBatch4AddCameraActionPreloadDelegatesTypeAssetWithoutPostLoadOnBPNodeTest,
	"ComposableCameraSystem.Batch4.Uncooked.AddCameraActionPreloadDelegatesTypeAssetWithoutPostLoadOnBPNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSBatch4AddCameraActionPreloadDelegatesTypeAssetWithoutPostLoadOnBPNodeTest::RunTest(const FString&)
{
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);

	// 1. Create a UComposableCameraTypeAsset containing a non-native Blueprint camera node.
	UPackage* NodeBPPkg = CreatePackage(*(TEXT("/Temp/Batch4ActionPreloadNodeBP_") + UniqueId));
	NodeBPPkg->SetFlags(RF_Transient);
	TStrongObjectPtr<UBlueprint> NodeBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraBlueprintCameraNode::StaticClass(),
		NodeBPPkg,
		FName(*(TEXT("BP_Batch4ActionPreloadCamNode_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	if (!TestNotNull(TEXT("Blueprint camera node created"), NodeBP.Get())) return false;
	FKismetEditorUtilities::CompileBlueprint(NodeBP.Get());
	if (!TestNotNull(TEXT("Blueprint camera node GeneratedClass valid"), NodeBP->GeneratedClass.Get())) return false;

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraCameraNodeBase* BpNodeTemplate =
		NewObject<UComposableCameraCameraNodeBase>(TypeAsset.Get(), NodeBP->GeneratedClass);
	if (!TestNotNull(TEXT("BP camera node template created"), BpNodeTemplate)) return false;
	TestFalse(TEXT("BP camera node template is non-native"),
		BpNodeTemplate->GetClass()->HasAnyClassFlags(CLASS_Native));
	TypeAsset->NodeTemplates.Add(BpNodeTemplate);
	TypeAsset->NodeTemplateGuids.Add(FGuid::NewGuid());
	TypeAsset->ExecutionOrder = { 0 };

	// 2. Create a BP subclass of UComposableCameraActionBase exposing a UComposableCameraTypeAsset* property.
	UPackage* ActionBPPkg = CreatePackage(*(TEXT("/Temp/Batch4ActionPreloadActionBP_") + UniqueId));
	ActionBPPkg->SetFlags(RF_Transient);
	TStrongObjectPtr<UBlueprint> ActionBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraActionBase::StaticClass(),
		ActionBPPkg,
		FName(*(TEXT("BP_Batch4ActionWithTypeAsset_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	if (!TestNotNull(TEXT("Blueprint camera action created"), ActionBP.Get())) return false;

	FEdGraphPinType TypeAssetVarType;
	TypeAssetVarType.PinCategory = UEdGraphSchema_K2::PC_Object;
	TypeAssetVarType.PinSubCategoryObject = UComposableCameraTypeAsset::StaticClass();
	TestTrue(TEXT("Added TargetCameraType variable to ActionBP"),
		FBlueprintEditorUtils::AddMemberVariable(ActionBP.Get(), TEXT("TargetCameraType"), TypeAssetVarType));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(ActionBP.Get(), TEXT("TargetCameraType"), /*bNewBlueprintOnly=*/false);
	FKismetEditorUtilities::CompileBlueprint(ActionBP.Get());
	if (!TestNotNull(TEXT("ActionBP GeneratedClass valid"), ActionBP->GeneratedClass.Get())) return false;

	TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(
		NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage()));
	ActionAsset->ActionTemplate = NewObject<UComposableCameraActionBase>(ActionAsset.Get(), ActionBP->GeneratedClass);

	TStrongObjectPtr<UBlueprint> CallerBP(CreateBatch4TestBlueprint(TEXT("BP_CCSBatch4AddActionPreloadTypeAsset")));
	if (!TestNotNull(TEXT("Caller Blueprint created"), CallerBP.Get())) return false;
	UEdGraph* Graph = CallerBP->UbergraphPages[0];
	UK2Node_AddCameraAction* ActionNode = NewObject<UK2Node_AddCameraAction>(Graph);
	Graph->AddNode(ActionNode, false, false);
	ActionNode->PostPlacedNewNode();
	ActionNode->AllocateDefaultPins();

	UEdGraphPin* ActionAssetPin = ActionNode->FindPinChecked(TEXT("ActionAsset"));
	ActionAssetPin->DefaultObject = ActionAsset.Get();
	ActionNode->PinDefaultValueChanged(ActionAssetPin);

	UEdGraphPin* TypeAssetInputPin = ActionNode->FindPin(
		ComposableCameraK2ParameterPins::PinName(TEXT("TargetCameraType")), EGPD_Input);
	if (!TestNotNull(TEXT("TargetCameraType dynamic input pin materialized on AddCameraAction"), TypeAssetInputPin)) return false;

	TypeAsset->SetFlags(RF_NeedPostLoad);
	ON_SCOPE_EXIT
	{
		TypeAsset->ClearFlags(RF_NeedPostLoad);
	};

	// 3a. Direct DefaultObject branch in UK2Node_AddCameraAction::PreloadRequiredAssets.
	TypeAssetInputPin->DefaultObject = TypeAsset.Get();
	ActionNode->PreloadRequiredAssets();
	TestTrue(TEXT("AddCameraAction::PreloadRequiredAssets (DefaultObject) delegated TypeAsset without calling ConditionalPostLoad on BP node"),
		TypeAsset->HasAnyFlags(RF_NeedPostLoad));

	// 3b. Path-resolution branch (DefaultObject == nullptr, AutogeneratedDefaultValue == TypeAsset path).
	TypeAssetInputPin->DefaultObject = nullptr;
	TypeAssetInputPin->DefaultValue.Empty();
	TypeAssetInputPin->AutogeneratedDefaultValue = TypeAsset->GetPathName();
	ActionNode->PreloadRequiredAssets();
	TestTrue(TEXT("AddCameraAction::PreloadRequiredAssets (resolved path) delegated TypeAsset without calling ConditionalPostLoad on BP node"),
		TypeAsset->HasAnyFlags(RF_NeedPostLoad));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
