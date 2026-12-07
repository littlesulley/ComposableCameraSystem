// Copyright 2026 Sulley. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Tests/ComposableCameraReviewLifecycleTestObjects.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/SphereComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Utils/ComposableCameraProjectSettings.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
struct FReviewLifecycleWorld
{
	TObjectPtr<UWorld> World = UWorld::CreateWorld(EWorldType::Game, false);
	FReviewLifecycleWorld()
	{
		GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
		World->InitializeActorsForPlay(FURL());
		World->BeginPlay();
	}
	~FReviewLifecycleWorld()
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewMeshReentryTest,
	"ComposableCameraSystem.Review.Mesh.ExitDestroyedCallbackClearsOwner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewMeshReentryTest::RunTest(const FString&)
{
	TGuardValue<TArray<FName>> Contexts(GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{TEXT("ReviewMeshBase")});
	FReviewLifecycleWorld TestWorld;
	auto* PC = TestWorld.World->SpawnActor<AComposableCameraReviewLifecycleController>();
	auto* PCM = TestWorld.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	auto* Storage = TestWorld.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	auto* Subsystem = TestWorld.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	if (!TestTrue(TEXT("World fixtures"), PC && PCM && Storage && Subsystem)) return false;
	if (!PC->HasActorBegunPlay()) PC->DispatchBeginPlay();
	if (!PCM->HasActorBegunPlay()) PCM->DispatchBeginPlay();
	PC->PlayerCameraManager = PCM;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT { if (PC) PC->PlayerCameraManager = nullptr; };
	auto* Gameplay = PCM->ActivateNewCamera(AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr), {}, {}, TEXT("ReviewMeshBase"));
	if (!TestNotNull(TEXT("Base camera"), Gameplay)) return false;
	TStrongObjectPtr<UComposableCameraMeshProfile> Profile(NewObject<UComposableCameraMeshProfile>());
	Profile->Type = EComposableCameraMeshProfileType::CameraType;
	auto* Type = NewObject<UComposableCameraTypeAsset>(Profile.Get());
	Type->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Type));
	Profile->Camera.CameraType = Type;
	FComposableCameraMeshLayerDefinition Layer;
	Layer.LayerId = FGuid::NewGuid();
	Layer.Profile = Profile.Get();
	FComposableCameraMeshSurfaceAuthoringData Surface;
	Surface.Vertices = {FVector3f(-100, -100, 0), FVector3f(100, -100, 0), FVector3f(0, 100, 0)};
	Surface.Indices = {0, 1, 2};
	Surface.TriangleLayerIds = {Layer.LayerId};
	TArray<FComposableCameraMeshLayerDefinition> Layers{Layer};
	Storage->SetAuthoringData(Layers, Surface);
	auto* Floor = TestWorld.World->SpawnActor<AActor>();
	auto* FloorComponent = NewObject<USphereComponent>(Floor);
	Floor->AddInstanceComponent(FloorComponent);
	FloorComponent->RegisterComponent();
	FHitResult Ground(Floor, FloorComponent, FVector::ZeroVector, FVector::UpVector);
	Ground.bBlockingHit = true;
	// All mutation entry points use actual membership and external OnCameraRetired.
	for (int32 Scenario = 0; Scenario < 4; ++Scenario)
	{
		Subsystem->RegisterStorageActor(Storage);
		TestTrue(TEXT("Ground enters the real Profile"), Subsystem->UpdateMeshLayers(PC, Ground, {}));
		TestTrue(TEXT("Player EndPlay remains bound after initial ownership setup"),
			PC->OnEndPlay.IsAlreadyBound(Subsystem, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay));
		auto* LayerCamera = PCM->GetRunningCamera();
		if (!TestTrue(TEXT("Layer activated independently"), LayerCamera && LayerCamera != Gameplay)) return false;
		int32 Callbacks = 0;
		PC->RetiredCallback = [&](UComposableCameraInstance*)
		{
			++Callbacks;
			Subsystem->ClearMeshLayers(PC);
			if (Scenario == 2) Subsystem->RegisterStorageActor(Storage);
			if (Scenario != 0) Subsystem->UpdateMeshLayers(PC, Ground, {});
			if (Scenario == 3) Subsystem->ClearMeshLayers(PC);
		};
		LayerCamera->OnCameraRetired.AddDynamic(PC, &AComposableCameraReviewLifecycleController::ObserveCameraRetired);
		if (Scenario == 1) Subsystem->UpdateMeshLayers(PC, FHitResult{}, {});
		else if (Scenario == 2) Subsystem->UnregisterStorageActor(Storage);
		else Subsystem->ClearMeshLayers(PC);
		TestEqual(TEXT("External destruction callback runs once"), Callbacks, 1);
		const bool bReentered = Scenario == 1 || Scenario == 2;
		TestEqual(TEXT("Callback requests preserve FIFO order"), Subsystem->PlayerStates.Num(), bReentered ? 1 : 0);
		if (bReentered)
			TestTrue(TEXT("Replacement camera survives old cleanup"), IsValid(PCM->GetRunningCamera())
				&& PCM->GetRunningCamera() != Gameplay && PCM->GetRunningCamera() != LayerCamera);
		PC->RetiredCallback = nullptr;
		Subsystem->ClearMeshLayers(PC);
		TestTrue(TEXT("Gameplay survives cleanup"), PCM->GetRunningCamera() == Gameplay);
	}
	// Replacing the PCM also clears old bindings; the new player subscription
	// must survive that cleanup and release membership when the player ends.
	Subsystem->UpdateMeshLayers(PC, Ground, {});
	auto* ReplacementPCM = TestWorld.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	if (!TestNotNull(TEXT("Replacement manager"), ReplacementPCM)) return false;
	if (!ReplacementPCM->HasActorBegunPlay()) ReplacementPCM->DispatchBeginPlay();
	ReplacementPCM->ActivateNewCamera(AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr), {}, {}, TEXT("ReviewMeshBase"));
	PC->PlayerCameraManager = ReplacementPCM;
	ReplacementPCM->InitializeFor(PC);
	Subsystem->UpdateMeshLayers(PC, Ground, {});
	TestTrue(TEXT("Player EndPlay remains bound after manager replacement"),
		PC->OnEndPlay.IsAlreadyBound(Subsystem, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay));
	PC->PlayerCameraManager = nullptr;
	PC->Destroy();
	TestEqual(TEXT("Player destruction releases ownership"), Subsystem->PlayerStates.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewLegacyVariableTest,
	"ComposableCameraSystem.Review.LegacySequencer.PreservesInternalVariableState",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewLegacyVariableTest::RunTest(const FString&)
{
	FReviewLifecycleWorld TestWorld;
	auto* Host = TestWorld.World->SpawnActor<AActor>();
	auto* Component = NewObject<UComposableCameraLevelSequenceComponent>(Host);
	Host->AddInstanceComponent(Component);
	auto* Type = NewObject<UComposableCameraTypeAsset>(Component);
	Type->NodeTemplates.Add(NewObject<UComposableCameraReviewCounterNode>(Type));
	auto& Counter = Type->InternalVariables.AddDefaulted_GetRef();
	Counter.VariableName = TEXT("Counter");
	Counter.VariableType = EComposableCameraPinType::Float;
	Counter.InitialValueString = TEXT("0");
	auto& External = Type->ExposedVariables.AddDefaulted_GetRef();
	External.VariableName = TEXT("External");
	External.VariableType = EComposableCameraPinType::Float;
	External.InitialValueString = TEXT("4");
	Component->TypeAssetReference.TypeAsset = Type;
	Component->RegisterComponent();
	for (int32 Frame = 1; Frame <= 3; ++Frame)
	{
		if (auto* Evaluator = Component->GetInternalEvaluator()) Evaluator->InvalidateTickCache();
		Component->TypeAssetReference.Variables.SetValueFloat(TEXT("External"), float(Frame * 10));
		Component->EvaluateOnce(1.f / 60.f);
		auto* Evaluator = Component->GetInternalEvaluator();
		if (!TestTrue(TEXT("Legacy evaluator exists"), Evaluator && Evaluator->OwnedRuntimeDataBlock)) return false;
		TestEqual(TEXT("Internal state accumulates"), Evaluator->OwnedRuntimeDataBlock->ReadInternalVariable<float>(TEXT("Counter")), float(Frame));
		TestEqual(TEXT("Animated exposed input still refreshes"), Evaluator->OwnedRuntimeDataBlock->ReadInternalVariable<float>(TEXT("External")), float(Frame * 10));
	}
	auto& Block = *Component->GetInternalEvaluator()->OwnedRuntimeDataBlock;
	Type->ApplyParameterInputs(Block, FComposableCameraParameterBlock{});
	TestEqual(TEXT("Absent exposed input keeps its current value"), Block.ReadInternalVariable<float>(TEXT("External")), 30.f);
	Component->SetEvaluationEnabled(false);
	Component->SetEvaluationEnabled(true);
	Component->EvaluateOnce(0.f);
	TestEqual(TEXT("New evaluator initializes internal defaults"), Component->GetInternalEvaluator()->OwnedRuntimeDataBlock->ReadInternalVariable<float>(TEXT("Counter")), 1.f);
	Host->Destroy();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewMixingScratchTest,
	"ComposableCameraSystem.Review.Mixing.ReusesEvaluationBuffers",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewMixingScratchTest::RunTest(const FString&)
{
	FReviewLifecycleWorld TestWorld;
	auto* Node = NewObject<UComposableCameraMixingCameraNode>();
	auto* WeightOwner = TestWorld.World->SpawnActor<AComposableCameraReviewLifecycleController>();
	Node->ChildEvaluators.Add(MakeShared<FComposableCameraEvaluator>());
	Node->ChildEvaluators.Add(nullptr);
	Node->PrepareEvaluationBuffers();
	FOnReceiveMixingCameraWeights Weights;
	Weights.BindDynamic(WeightOwner, &AComposableCameraReviewLifecycleController::ProvideWeights);
	Node->SetUpdateWeights(Weights);
	const void* PoseData = Node->PosesScratch.GetData();
	const void* RotationData = Node->RotationsScratch.GetData();
	FComposableCameraPose Input, Output;
	Node->MixRotationMethod = EComposableCameraMixingCameraRotationMethod::AngleInterpolation;
	for (int32 Index = 0; Index < 8; ++Index)
	{
		Output = Input;
		Node->OnTickNode_Implementation(0.f, Input, Output);
		TestTrue(TEXT("Fixed count reuses pose buffer"), PoseData == Node->PosesScratch.GetData());
		TestTrue(TEXT("Fixed count reuses rotation buffer"), RotationData == Node->RotationsScratch.GetData());
		TestFalse(TEXT("Missing child does not poison rotation"), Output.Rotation.ContainsNaN());
	}
	Node->OnTeardown();
	return true;
}
#endif
