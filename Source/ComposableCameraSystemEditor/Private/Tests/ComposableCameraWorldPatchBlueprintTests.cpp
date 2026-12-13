// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "K2Node_AddWorldCameraPatch.h"
#include "K2Node_CallFunction.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_FunctionResult.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraWorldPatchBlueprintTest,
	"ComposableCameraSystem.Editor.K2.WorldPatchExpiration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraWorldPatchBlueprintTest::RunTest(const FString&)
{
	using FAdd = UK2Node_AddWorldCameraPatch;
	TStrongObjectPtr<UBlueprint> BP(FKismetEditorUtilities::CreateBlueprint(
		AActor::StaticClass(), GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("BP_CCSWorldPatch")),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
	UTEST_NOT_NULL("Transient actor blueprint", BP.Get());
	const FName StoredHandles(TEXT("SavedHandles"));
	FEdGraphPinType HandleArray;
	HandleArray.PinCategory = UEdGraphSchema_K2::PC_Object;
	HandleArray.PinSubCategoryObject = UComposableCameraPatchHandle::StaticClass();
	HandleArray.ContainerType = EPinContainerType::Array;
	UTEST_TRUE("Blueprint can store the handles", FBlueprintEditorUtils::AddMemberVariable(BP.Get(), StoredHandles, HandleArray));
	const FName StopName(TEXT("StopWorldPatch"));
	UEdGraph* StopGraph = FBlueprintEditorUtils::CreateNewGraph(BP.Get(), StopName,
		UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
	FBlueprintEditorUtils::AddFunctionGraph<UClass>(BP.Get(), StopGraph, true, nullptr);
	const FName FunctionName(TEXT("EmitWorldPatch"));
	UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(BP.Get(), FunctionName,
		UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
	FBlueprintEditorUtils::AddFunctionGraph<UClass>(BP.Get(), Graph, true, nullptr);
	TArray<UK2Node_FunctionEntry*> Entries;
	Graph->GetNodesOfClass(Entries);
	UTEST_EQUAL("One function entry", Entries.Num(), 1);
	auto* Entry = Entries[0];
	FGraphNodeCreator<FAdd> AddCreator(*Graph);
	auto* Add = AddCreator.CreateNode();
	AddCreator.Finalize();
	Entry->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Add->GetExecPin());
	auto* AssetPin = Add->FindPinChecked(FAdd::PN_PatchAsset);
	auto* Input = Entry->CreateUserDefinedPin(TEXT("InAsset"), AssetPin->PinType, EGPD_Output);
	UTEST_NOT_NULL("Patch asset function input", Input);
	Input->MakeLinkTo(AssetPin);
	auto* Result = FBlueprintEditorUtils::FindOrCreateFunctionResultNode(Entry);
	UTEST_NOT_NULL("Function result", Result);
	auto* Count = Add->FindPinChecked(FAdd::PN_ReturnValue, EGPD_Output);
	auto* Output = Result->CreateUserDefinedPin(TEXT("Count"), Count->PinType, EGPD_Input);
	UTEST_NOT_NULL("Affected player count output", Output);
	Count->MakeLinkTo(Output);

	// Simulate loading a graph saved before the handles pin existed.
	const FGuid SavedId = Count->PinId;
	auto* Handles = Add->FindPin(FAdd::PN_PatchHandles, EGPD_Output);
	UTEST_NOT_NULL("New nodes offer handles", Handles);
	Add->RemovePin(Handles);
	Add->PreloadRequiredAssets();
	Add->PreloadRequiredAssets();
	Count = Add->FindPinChecked(FAdd::PN_ReturnValue, EGPD_Output);
	TestTrue(TEXT("Upgrade preserves the integer and its wire"),
		Count->PinId == SavedId && Count->PinType.PinCategory == UEdGraphSchema_K2::PC_Int && Count->LinkedTo.Contains(Output));
	Handles = Add->FindPin(FAdd::PN_PatchHandles, EGPD_Output);
	UTEST_NOT_NULL("Legacy nodes gain the output without refreshing the graph", Handles);
	TestTrue(TEXT("Typed patch handle array"), Handles->PinType.IsArray()
		&& Handles->PinType.PinSubCategoryObject == UComposableCameraPatchHandle::StaticClass());
	FGraphNodeCreator<UK2Node_VariableSet> SaveCreator(*Graph);
	auto* Save = SaveCreator.CreateNode();
	Save->VariableReference.SetSelfMember(StoredHandles);
	SaveCreator.Finalize();
	auto* SaveInput = Save->FindPinChecked(StoredHandles, EGPD_Input);
	UTEST_TRUE("Connect the handles array to the variable", Graph->GetSchema()->TryCreateConnection(Handles, SaveInput));
	Add->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Save->GetExecPin());
	Save->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Result->GetExecPin());
	Add->ReconstructNode();
	TestTrue(TEXT("Reconstruction preserves both output wires"),
		Add->FindPinChecked(FAdd::PN_ReturnValue, EGPD_Output)->LinkedTo.Contains(Output)
		&& Add->FindPinChecked(FAdd::PN_PatchHandles, EGPD_Output)->LinkedTo.Contains(SaveInput));

	Entries.Reset();
	StopGraph->GetNodesOfClass(Entries);
	UTEST_EQUAL("Separate stop function", Entries.Num(), 1);
	FGraphNodeCreator<UK2Node_VariableGet> LoadCreator(*StopGraph);
	auto* Load = LoadCreator.CreateNode();
	Load->VariableReference.SetSelfMember(StoredHandles);
	LoadCreator.Finalize();
	FGraphNodeCreator<UK2Node_CallFunction> ExpireCreator(*StopGraph);
	auto* Expire = ExpireCreator.CreateNode();
	Expire->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ExpireWorldCameraPatch)));
	ExpireCreator.Finalize();
	auto* ExpireInput = Expire->FindPinChecked(FAdd::PN_PatchHandles, EGPD_Input);
	UTEST_TRUE("Read the saved array into Expire World Camera Patch",
		StopGraph->GetSchema()->TryCreateConnection(Load->FindPinChecked(StoredHandles, EGPD_Output), ExpireInput));
	Expire->FindPinChecked(TEXT("ExitDurationOverride"))->DefaultValue = TEXT("0.0");
	Entries[0]->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(Expire->GetExecPin());
	FCompilerResultsLog Log;
	FKismetEditorUtilities::CompileBlueprint(BP.Get(), EBlueprintCompileOptions::SkipSave, &Log);
	UTEST_EQUAL("Compiled world patch graph", Log.NumErrors, 0);
	TestEqual(TEXT("No orphan or incompatible pins"), Log.NumWarnings, 0);

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Transient game world", World);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	auto* PC = World->SpawnActor<APlayerController>();
	auto* PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_NOT_NULL("Controller", PC);
	UTEST_NOT_NULL("Camera manager", PCM);
	PC->PlayerCameraManager = PCM;
	PCM->InitializeFor(PC);
	auto* Manager = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("Global manager", Manager);
	auto* Actor = World->SpawnActor<AActor>(BP->GeneratedClass);
	UTEST_NOT_NULL("Blueprint actor", Actor);
	UFunction* Function = Actor->FindFunction(FunctionName);
	UTEST_NOT_NULL("Callable blueprint function", Function);
	auto* AssetProperty = FindFProperty<FObjectProperty>(Function, TEXT("InAsset"));
	auto* CountProperty = FindFProperty<FIntProperty>(Function, TEXT("Count"));
	UTEST_NOT_NULL("Reflected patch asset input", AssetProperty);
	UTEST_NOT_NULL("Reflected count output", CountProperty);
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(NewObject<UComposableCameraPatchTypeAsset>());
	Asset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	Asset->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Asset.Get()));
	Asset->ExecutionOrder.Add(0);
	FComposableCameraExecEntry& Step = Asset->FullExecChain.AddDefaulted_GetRef();
	Step.EntryType = EComposableCameraExecEntryType::CameraNode;
	Step.CameraNodeIndex = 0;
	Asset->Build(false);

	{
		FStructOnScope Args(Function);
		AssetProperty->SetObjectPropertyValue_InContainer(Args.GetStructMemory(), Asset.Get());
		Actor->ProcessEvent(Function, Args.GetStructMemory());
		TestEqual(TEXT("Count still passes through the upgraded node"),
			CountProperty->GetPropertyValue_InContainer(Args.GetStructMemory()), 1);
	}
	(void)Manager->Apply(0.5f, {});
	UTEST_EQUAL("Manual patch is active after the emit function returned", Manager->GetActivePatchCount(), 1);
	CollectGarbage(RF_NoFlags);
	UFunction* Stop = Actor->FindFunction(StopName);
	UTEST_NOT_NULL("Callable stop function", Stop);
	Actor->ProcessEvent(Stop, nullptr);
	(void)Manager->Apply(0.f, {});
	TestEqual(TEXT("Saved Blueprint handles survive GC and expire immediately"), Manager->GetActivePatchCount(), 0);
	PC->PlayerCameraManager = nullptr;
	return true;
}

#endif
