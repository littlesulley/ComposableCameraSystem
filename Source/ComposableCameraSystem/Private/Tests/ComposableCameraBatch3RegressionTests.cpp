// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/BoxComponent.h"
#include "Components/CapsuleComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "MeshCamera/ComposableCameraMeshLayerComponent.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraCollisionPushNode.h"
#include "Nodes/ComposableCameraComputeDistanceToActorNode.h"
#include "Nodes/ComposableCameraControlRotateNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraPivotDampingNode.h"
#include "Nodes/ComposableCameraPivotLookAheadNode.h"
#include "Nodes/ComposableCameraPostProcessNode.h"
#include "Nodes/ComposableCameraSetRotationNode.h"
#include "Nodes/ComposableCameraSpiralNode.h"
#include "Patches/ComposableCameraPatchEnvelope.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraSmoothTransition.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	struct FBatch3TestWorldScope
	{
		TObjectPtr<UWorld> World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		explicit FBatch3TestWorldScope(bool bSpawnPlayerAndPCM = true)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();

			if (bSpawnPlayerAndPCM)
			{
				PC = World->SpawnActor<APlayerController>();
				PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
				if (PC && PCM)
				{
					PCM->bUseClientSideCameraUpdates = false;
					PC->PlayerCameraManager = PCM;
					PCM->InitializeFor(PC);
				}
			}
		}

		~FBatch3TestWorldScope()
		{
			if (PC && PCM && PC->PlayerCameraManager == PCM)
			{
				PC->PlayerCameraManager = nullptr;
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};
}

// ============================================================================
// 1. Mesh Layer Batch 3: Single-Pass BVH Parity, Duplicate Triangle Dedup,
//    Per-Layer ParameterOverrides, ExitTransitionOverride & MeshLayerComponent
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3MeshLayerTest,
	"ComposableCameraSystem.Batch3.MeshLayer.SinglePassBVHAndUXUpgrades",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3MeshLayerTest::RunTest(const FString& Parameters)
{
	FBatch3TestWorldScope Scope(true);
	UTEST_NOT_NULL("Test world created", Scope.World.Get());
	UTEST_NOT_NULL("Test PCM created", Scope.PCM);

	UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
	const TArray<FName> SavedContexts = Settings->ContextNames;
	ON_SCOPE_EXIT { Settings->ContextNames = SavedContexts; };
	Settings->ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("MeshZone")) };

	AComposableCameraMeshSurfaceStorageActor* Storage = Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	UTEST_NOT_NULL("Storage actor spawned", Storage);

	TStrongObjectPtr<UComposableCameraTypeAsset> ZoneCamera(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(ZoneCamera.Get());
	FOVNode->FieldOfView = 90.0;
	ZoneCamera->NodeTemplates.Add(FOVNode);
	ZoneCamera->ExecutionOrder.Add(0);
	FComposableCameraExposedParameter& FOVParam = ZoneCamera->ExposedParameters.AddDefaulted_GetRef();
	FOVParam.ParameterName = TEXT("ZoneFOV");
	FOVParam.PinType = EComposableCameraPinType::Float;
	FOVParam.TargetNodeIndex = 0;
	FOVParam.TargetPinName = TEXT("FieldOfView");
	ZoneCamera->Build(false);

	TStrongObjectPtr<UComposableCameraTransitionDataAsset> ExitTransPreset(NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage()));
	UComposableCameraLinearTransition* ExitLinear = NewObject<UComposableCameraLinearTransition>(ExitTransPreset.Get());
	ExitLinear->SetTransitionTime(0.25f);
	ExitTransPreset->Transition = ExitLinear;

	TStrongObjectPtr<UComposableCameraMeshProfile> ProfileA(NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	ProfileA->Type = EComposableCameraMeshProfileType::CameraType;
	ProfileA->Camera.CameraType = ZoneCamera.Get();
	ProfileA->Camera.ContextName = FName(TEXT("MeshZone"));
	ProfileA->Camera.Parameters.Values.Add(TEXT("ZoneFOV"), TEXT("75.0"));
	ProfileA->Camera.ExitTransitionOverride = ExitTransPreset.Get();

	FComposableCameraMeshLayerDefinition Layer0;
	Layer0.LayerId = FGuid::NewGuid();
	Layer0.Name = TEXT("UpperFloor");
	Layer0.bEnabled = true;
	Layer0.Profile = ProfileA.Get();
	// Per-layer override supersedes ProfileA's 75.0 with 62.5!
	Layer0.ParameterOverrides.Values.Add(TEXT("ZoneFOV"), TEXT("62.5"));

	FComposableCameraMeshLayerDefinition Layer1;
	Layer1.LayerId = FGuid::NewGuid();
	Layer1.Name = TEXT("LowerFloor");
	Layer1.bEnabled = true;

	FComposableCameraMeshSurfaceAuthoringData Auth;
	Auth.Vertices = {
		FVector3f(-200.f, -200.f, 100.f), FVector3f(200.f, -200.f, 100.f), FVector3f(-200.f, 200.f, 100.f),
		FVector3f(0.f, 0.f, 100.f), FVector3f(0.f, 0.f, 100.f), FVector3f(50.f, 0.f, 100.f), // zero-area
		FVector3f(-200.f, -200.f, 0.f), FVector3f(200.f, -200.f, 0.f), FVector3f(-200.f, 200.f, 0.f)
	};
	Auth.Indices = {
		0, 1, 2,
		0, 1, 2, // duplicate same-layer triangle
		3, 4, 5, // degenerate zero-area triangle
		6, 7, 8  // lower floor
	};
	Auth.TriangleLayerIds = { Layer0.LayerId, Layer0.LayerId, Layer0.LayerId, Layer1.LayerId };

	Storage->SetAuthoringData({ Layer0, Layer1 }, Auth);
	if (UComposableCameraMeshWorldSubsystem* MeshSubsystem = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>())
	{
		MeshSubsystem->RegisterStorageActor(Storage);
	}

	// ML-R6: 4 authored triangles -> 2 runtime triangles (6 indices; duplicate & zero-area pruned).
	UTEST_EQUAL("Duplicate and zero-area triangles pruned in RebuildRuntimeData",
		Storage->GetRuntimeData().Indices.Num(), 6);

	// ML-R5: Single-pass stackless BVH raycast hits UpperFloor (Z=100) and prunes LowerFloor (Z=0).
	FComposableCameraMeshLayerQueryResults QueryOut;
	UTEST_TRUE("QueryLayers hits upper surface",
		Storage->QueryLayers(FVector(-50.0, -50.0, 200.0), 500.0, 10.0, QueryOut));
	UTEST_EQUAL("Only upper floor within SameSurfaceTolerance returned", QueryOut.Num(), 1);
	UTEST_TRUE("Surface Z is 100", FMath::IsNearlyEqual(QueryOut[0].SurfacePosition.Z, 100.0, 0.1));

	// Establish base Gameplay camera first so temporary Mesh Layer context pushes cleanly onto ContextStack.
	TStrongObjectPtr<UComposableCameraTypeAsset> BaseCam(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* BaseFOV = NewObject<UComposableCameraFieldOfViewNode>(BaseCam.Get());
	BaseFOV->FieldOfView = 90.0f;
	BaseCam->NodeTemplates.Add(BaseFOV);
	BaseCam->ExecutionOrder.Add(0);
	BaseCam->Build(false);
	Scope.PCM->ActivateNewCameraFromTypeAsset(BaseCam.Get(), nullptr, FComposableCameraActivateParams(), FComposableCameraParameterBlock(), FName(TEXT("Gameplay")));

	// Spawn ACharacter carrying UComposableCameraMeshLayerComponent and seed CurrentFloor at (-50, -50, 100)!
	ACharacter* SubjectChar = Scope.World->SpawnActor<ACharacter>();
	UTEST_NOT_NULL("Subject character spawned", SubjectChar);
	UTEST_NOT_NULL("CharacterMovement exists", SubjectChar->GetCharacterMovement());
	SubjectChar->SetActorLocation(FVector(-50.0, -50.0, 150.0));
	Scope.PC->Possess(SubjectChar);

	FHitResult FloorHit;
	FloorHit.bBlockingHit = true;
	FloorHit.Time = 0.5f;
	FloorHit.Location = FVector(-50.0, -50.0, 150.0);
	FloorHit.ImpactPoint = FVector(-50.0, -50.0, 100.0);
	FloorHit.ImpactNormal = FVector::UpVector;
	FloorHit.Normal = FVector::UpVector;
	FloorHit.Component = SubjectChar->GetCapsuleComponent();
	SubjectChar->GetCharacterMovement()->CurrentFloor.SetFromSweep(FloorHit, 0.0f, /*bIsWalkableFloor=*/true);

	UComposableCameraMeshLayerComponent* DriverComp = NewObject<UComposableCameraMeshLayerComponent>(SubjectChar, TEXT("MeshDriver"));
	DriverComp->QueryParams.SurfaceTolerance = 10.0;
	DriverComp->RegisterComponent();
	UTEST_TRUE("MeshLayerComponent EvaluateMeshLayersNow hits floor and updates subsystem",
		DriverComp->EvaluateMeshLayersNow());

	UComposableCameraContextStack* MutableStack = const_cast<UComposableCameraContextStack*>(Scope.PCM->GetContextStack());
	UTEST_NOT_NULL("ContextStack exists", MutableStack);
	UTEST_NOT_EQUAL("MeshLayerComponent pushed temporary Mesh Layer context above Gameplay",
		MutableStack->GetActiveContextName(), FName(TEXT("Gameplay")));

	FComposableCameraPose ZonePose;
	MutableStack->EvaluateInto(0.016f, ZonePose);
	UTEST_TRUE("Per-layer ParameterOverrides (62.5 deg) overrode Profile default (75.0 deg)",
		FMath::IsNearlyEqual(ZonePose.FieldOfView, 62.5, 0.05));

	// Clear floor hit -> ExitTransitionOverride (0.25s) drives context pop blend back to Gameplay!
	SubjectChar->GetCharacterMovement()->CurrentFloor.Clear();
	SubjectChar->SetActorLocation(FVector(5000.0, 5000.0, 150.0));
	DriverComp->EvaluateMeshLayersNow();
	UTEST_EQUAL("Active context popped back to Gameplay via ExitTransitionOverride",
		MutableStack->GetActiveContextName(), FName(TEXT("Gameplay")));

	FComposableCameraPose MidExitPose;
	MutableStack->EvaluateInto(0.10f, MidExitPose);
	UTEST_TRUE("ExitTransitionOverride blends smoothly between 62.5 and 90.0 instead of hard-cutting",
		MidExitPose.FieldOfView > 63.0 && MidExitPose.FieldOfView < 89.0);

	return true;
}

// ============================================================================
// 2. Core Batch 3: Anamorphic SqueezeFactor FOV, COW Snapshot Immutability,
//    bResetEveryFrame, bDefaultPreserveCameraPose, Evaluator ResetState & EvaluateInto
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3CoreUpgradesTest,
	"ComposableCameraSystem.Batch3.Core.AnamorphicFOVCOWAndZeroCopy",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3CoreUpgradesTest::RunTest(const FString& Parameters)
{
	// (a) CORE-11: Anamorphic SqueezeFactor widens horizontal FOV matching UCineCameraComponent.
	{
		FComposableCameraPose Spherical;
		Spherical.FieldOfView = -1.0; // FocalLength mode
		Spherical.FocalLength = 35.f;
		Spherical.SensorWidth = 24.f;
		Spherical.SqueezeFactor = 1.f;

		FComposableCameraPose Anamorphic2x = Spherical;
		Anamorphic2x.SqueezeFactor = 2.f;

		const double ExpectedSpherical = FMath::RadiansToDegrees(2.0 * FMath::Atan(24.0 / (2.0 * 35.0)));
		const double ExpectedAnamorphic = FMath::RadiansToDegrees(2.0 * FMath::Atan((24.0 * 2.0) / (2.0 * 35.0)));
		UTEST_TRUE("Spherical 1x FOV matches 2*atan(W / 2F)",
			FMath::IsNearlyEqual(Spherical.GetEffectiveFieldOfView(), ExpectedSpherical, 1e-3));
		UTEST_TRUE("Anamorphic 2x SqueezeFactor widens horizontal FOV to 2*atan((W*Squeeze) / 2F)",
			FMath::IsNearlyEqual(Anamorphic2x.GetEffectiveFieldOfView(), ExpectedAnamorphic, 1e-3));
		UTEST_TRUE("Anamorphic 2x FOV is strictly wider than 1x",
			Anamorphic2x.GetEffectiveFieldOfView() > Spherical.GetEffectiveFieldOfView() + 10.0);
	}

	// (b) CORE-13: Copy-On-Write SnapshotRoot immutability when source director activates new cameras.
	{
		FBatch3TestWorldScope Scope(true);

		UComposableCameraDirector* SourceDir = NewObject<UComposableCameraDirector>(Scope.World.Get());
		UComposableCameraEvaluationTree* SourceTree = SourceDir->GetEvaluationTree();
		UTEST_NOT_NULL("SourceTree exists", SourceTree);

		UComposableCameraInstance* Cam1 = NewObject<UComposableCameraInstance>(Scope.World.Get());
		Cam1->GetEvaluator().CameraPose.Position = FVector(100.0, 0.0, 0.0);
		Cam1->Initialize(Scope.PCM);
		SourceTree->OnActivateNewCamera(Cam1, nullptr, false);

		UComposableCameraInstance* Cam2 = NewObject<UComposableCameraInstance>(Scope.World.Get());
		Cam2->GetEvaluator().CameraPose.Position = FVector(200.0, 0.0, 0.0);
		Cam2->Initialize(Scope.PCM);
		UComposableCameraLinearTransition* Trans12 = NewObject<UComposableCameraLinearTransition>(Scope.World.Get());
		Trans12->SetTransitionTime(1.0f);
		SourceTree->OnActivateNewCamera(Cam2, Trans12, false);

		// Capture frozen reference snapshot of SourceDir into TargetTree!
		UComposableCameraEvaluationTree* TargetTree = NewObject<UComposableCameraEvaluationTree>(Scope.World.Get());
		UComposableCameraInstance* TargetCam = NewObject<UComposableCameraInstance>(Scope.World.Get());
		TargetCam->GetEvaluator().CameraPose.Position = FVector(1000.0, 0.0, 0.0);
		TargetCam->Initialize(Scope.PCM);
		UComposableCameraLinearTransition* CrossTrans = NewObject<UComposableCameraLinearTransition>(Scope.World.Get());
		CrossTrans->SetTransitionTime(1.0f);
		TargetTree->OnActivateNewCameraWithReferenceSource(TargetCam, CrossTrans, SourceDir, /*bFreezeSourceCamera=*/true);

		// Mutate SourceTree with a 3rd camera at X=-9999 + bFreezeSourceCamera=true!
		UComposableCameraInstance* Cam3 = NewObject<UComposableCameraInstance>(Scope.World.Get());
		Cam3->GetEvaluator().CameraPose.Position = FVector(-9999.0, 0.0, 0.0);
		Cam3->Initialize(Scope.PCM);
		UComposableCameraLinearTransition* Trans23 = NewObject<UComposableCameraLinearTransition>(Scope.World.Get());
		Trans23->SetTransitionTime(1.0f);
		SourceTree->OnActivateNewCamera(Cam3, Trans23, /*bFreezeSource=*/true);

		FComposableCameraPose TargetMidPose;
		TargetTree->EvaluateInto(0.5f, TargetMidPose);
		UTEST_TRUE("TargetTree frozen snapshot stays isolated from subsequent SourceTree activations (X > 0)",
			TargetMidPose.Position.X > 0.0);
	}

	// (c) CORE-14 & CORE-15: Per-frame variable bResetEveryFrame, bDefaultPreserveCameraPose & Evaluator ResetState.
	{
		FBatch3TestWorldScope Scope(true);

		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		Asset->bDefaultPreserveCameraPose = false;

		FComposableCameraInternalVariable& TransientVar = Asset->InternalVariables.AddDefaulted_GetRef();
		TransientVar.VariableGuid = FGuid::NewGuid();
		TransientVar.VariableName = TEXT("FrameImpulse");
		TransientVar.VariableType = EComposableCameraPinType::Float;
		TransientVar.InitialValueString = TEXT("12.5");
		TransientVar.MigrateLegacyInitialValueString();
		TransientVar.bResetEveryFrame = true;

		UComposableCameraFieldOfViewNode* FOVTemplate = NewObject<UComposableCameraFieldOfViewNode>(Asset.Get());
		FOVTemplate->FieldOfView = 80.0;
		Asset->NodeTemplates.Add(FOVTemplate);
		Asset->ExecutionOrder.Add(0);

		// Add TWO compute nodes in reverse execution order [1, 0] to test ComputeNodeTemplateIndices!
		UComposableCameraComputeDistanceToActorNode* Comp0 = NewObject<UComposableCameraComputeDistanceToActorNode>(Asset.Get());
		UComposableCameraBeginPlaySetRotationNode* Comp1 = NewObject<UComposableCameraBeginPlaySetRotationNode>(Asset.Get());
		Comp1->Rotation = FRotator(0.0, 77.0, 0.0);
		Asset->ComputeNodeTemplates.Add(Comp0);
		Asset->ComputeNodeTemplates.Add(Comp1);
		Asset->ComputeExecutionOrder = { 1, 0 };
		Asset->Build(false);

		UComposableCameraInstance* OwnerInstance = NewObject<UComposableCameraInstance>(Scope.World.Get());
		FComposableCameraEvaluator& Eval = OwnerInstance->GetEvaluator();
		Eval.BindContext(Scope.PCM, OwnerInstance);

		// Apply a node-template property-override modifier onto FieldOfViewNode before InitializeNodes & ResetState!
		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		UComposableCameraModifierBase* Mod = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
		UComposableCameraFieldOfViewNode* ModFOVTemplate = NewObject<UComposableCameraFieldOfViewNode>(Mod);
		ModFOVTemplate->FieldOfView = 55.0;
		Mod->NodeTemplate = ModFOVTemplate;
		Mod->OverrideProperties.Add(TEXT("FieldOfView"));
		ModAsset->Modifiers.Add(Mod);

		ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
		ComposableCameraModifier::FModifierEntry Entry;
		Entry.Asset = ModAsset.Get();
		Entry.Modifier = Mod;
		EffectiveMods.FindOrAdd(UComposableCameraFieldOfViewNode::StaticClass()).Add(TEXT("FieldOfView"), Entry);

		Eval.BuildFromTypeAsset(Asset.Get(), FComposableCameraParameterBlock(),
			[&EffectiveMods](FComposableCameraEvaluator& BuiltEval)
			{
				BuiltEval.ApplyEffectiveModifiers(EffectiveMods, /*bApplyNodeTemplateModifiers=*/true, /*bApplyLegacyBlueprintModifiers=*/false);
			});
		UTEST_FALSE("Evaluator inherits TypeAsset bDefaultPreserveCameraPose=false", Eval.bDefaultPreserveCameraPose);

		// Overwrite FrameImpulse in runtime data block, then tick -> bResetEveryFrame restores 12.5f at start of tick!
		UTEST_NOT_NULL("RuntimeDataBlock exists", Eval.OwnedRuntimeDataBlock.Get());
		const int32* ImpulseOffset = Eval.OwnedRuntimeDataBlock->InternalVariableOffsets.Find(TEXT("FrameImpulse"));
		UTEST_NOT_NULL("FrameImpulse offset exists", ImpulseOffset);
		Eval.OwnedRuntimeDataBlock->WriteValue<float>(*ImpulseOffset, 999.f);
		UTEST_TRUE("Write FrameImpulse=999 before tick",
			FMath::IsNearlyEqual(Eval.OwnedRuntimeDataBlock->ReadValue<float>(*ImpulseOffset), 999.f, 1e-3f));
		Eval.InvalidateTickCache();
		const FComposableCameraPose TickPose = Eval.TickEvaluator(0.016f);
		const float PostTickImpulse = Eval.OwnedRuntimeDataBlock->ReadValue<float>(*ImpulseOffset);
		UTEST_TRUE("bResetEveryFrame reset FrameImpulse back to authored 12.5f",
			FMath::IsNearlyEqual(PostTickImpulse, 12.5f, 1e-3f));
		UTEST_TRUE("Modifier applied 55 deg FOV", FMath::IsNearlyEqual(TickPose.FieldOfView, 55.0, 1e-2));

		// Verify reordered ComputeNodeEvaluators[0] maps to ComputeNodeTemplates[1] (Comp1: BeginPlaySetRotationNode, Yaw=77) with zero UObject clone!
		FComposableCameraNodeEvaluator* RuntimeSetRotEval = Eval.GetComputeNodeEvaluator(0);
		UTEST_NOT_NULL("Reordered ComputeNodeEvaluators[0] exists in Arena", RuntimeSetRotEval);
		UTEST_NULL("Reordered ComputeNodes[0] allocates zero DuplicateObject UObject clone", Eval.ComputeNodes[0].Get());
		UTEST_EQUAL("Reordered ComputeNodeEvaluators[0] binds ComputeNodeTemplates[1] (Comp1)",
			RuntimeSetRotEval->GetTemplateNode(), static_cast<const UComposableCameraCameraNodeBase*>(Comp1));

		Eval.BeginPlayEvaluator();
		UTEST_TRUE("BeginPlayEvaluator applied Comp1 initial rotation (Yaw=77)",
			FMath::IsNearlyEqual(Eval.CameraPose.Rotation.Yaw, 77.0, 1e-2));
		Eval.CameraPose.Rotation = FRotator(0.0, -10.0, 0.0);

		Eval.ResetState(FTransform::Identity);
		Eval.BeginPlayEvaluator();
		UTEST_TRUE("ResetState + BeginPlayEvaluator restored reordered ComputeNodeEvaluators[0] from ComputeNodeTemplates[1] (Yaw=77)",
			FMath::IsNearlyEqual(Eval.CameraPose.Rotation.Yaw, 77.0, 1e-2));

		Eval.InvalidateTickCache();
		const FComposableCameraPose PostResetPose = Eval.TickEvaluator(0.016f);
		UTEST_TRUE("ResetState preserved active PCM property-override modifier (55 deg FOV)",
			FMath::IsNearlyEqual(PostResetPose.FieldOfView, 55.0, 1e-2));
	}

	return true;
}

// ============================================================================
// 3. Nodes Batch 3: Foundation Math Nodes, CollisionCompressionAlpha & PullOutDelay,
//    PostProcessNode BlendWeight
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3NodesUpgradesTest,
	"ComposableCameraSystem.Batch3.Nodes.FoundationMathCollisionAndPostProcess",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3NodesUpgradesTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose InPose;
	FComposableCameraPose OutPose;

	// 1. CompareNode
	{
		UComposableCameraCompareNode* Cmp = NewObject<UComposableCameraCompareNode>();
		Cmp->Operation = EComposableCameraCompareOperation::GreaterOrEqual;
		Cmp->A = 10.f;
		Cmp->B = 10.f;
		Cmp->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_TRUE("CompareNode 10 >= 10 is true", Cmp->bResult);

		Cmp->Operation = EComposableCameraCompareOperation::NearlyEqual;
		Cmp->A = 1.00005f;
		Cmp->B = 1.0f;
		Cmp->Tolerance = 1e-3f;
		Cmp->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_TRUE("CompareNode NearlyEqual within tolerance", Cmp->bResult);
	}

	// 2. BooleanLogicNode
	{
		UComposableCameraBooleanLogicNode* Logic = NewObject<UComposableCameraBooleanLogicNode>();
		Logic->bA = true;
		Logic->bB = false;
		Logic->Operation = EComposableCameraBooleanOperation::XOR;
		Logic->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_TRUE("BooleanLogicNode true XOR false == true", Logic->bResult);

		Logic->Operation = EComposableCameraBooleanOperation::NOT;
		Logic->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_FALSE("BooleanLogicNode NOT true == false", Logic->bResult);
	}

	// 3. IsValidActorNode
	{
		FBatch3TestWorldScope Scope(false);
		AActor* TempActor = Scope.World->SpawnActor<AActor>();
		UComposableCameraIsValidActorNode* ValidCheck = NewObject<UComposableCameraIsValidActorNode>();
		ValidCheck->Actor = TempActor;
		ValidCheck->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_TRUE("IsValidActorNode true for live actor", ValidCheck->bResult);

		TempActor->Destroy();
		ValidCheck->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_FALSE("IsValidActorNode false after actor Destroy()", ValidCheck->bResult);
	}

	// 4. VectorMathNode
	{
		UComposableCameraVectorMathNode* VecNode = NewObject<UComposableCameraVectorMathNode>();
		VecNode->Operation = EComposableCameraVectorOperation::Lerp;
		VecNode->A = FVector(0.0, 0.0, 0.0);
		VecNode->B = FVector(100.0, 200.0, 300.0);
		VecNode->Scalar = 0.25f;
		VecNode->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_TRUE("VectorMathNode Lerp(0, (100,200,300), 0.25) == (25,50,75)",
			VecNode->Result.Equals(FVector(25.0, 50.0, 75.0), 1e-3));
	}

	// 5. ScalarDamperNode
	{
		UComposableCameraScalarDamperNode* Damper = NewObject<UComposableCameraScalarDamperNode>();
		Damper->Speed = 8.f;
		Damper->Value = 10.f;
		Damper->OnInitialize_Implementation();
		Damper->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_EQUAL("ScalarDamperNode seeds initial value on frame 0 without lag", Damper->Result, 10.f);

		Damper->Value = 100.f;
		Damper->OnTickNode_Implementation(0.1f, InPose, OutPose);
		UTEST_TRUE("ScalarDamperNode smoothly damps toward 100", Damper->Result > 15.f && Damper->Result < 95.f);

		Damper->OnInitialize_Implementation();
		Damper->Value = -5.f;
		Damper->OnTickNode_Implementation(0.016f, InPose, OutPose);
		UTEST_EQUAL("ScalarDamperNode OnInitialize reseeds cleanly", Damper->Result, -5.f);
	}

	// 6. PostProcessNode BlendWeight
	{
		UComposableCameraPostProcessNode* PPNode = NewObject<UComposableCameraPostProcessNode>();
		PPNode->PostProcessSettings.bOverride_VignetteIntensity = true;
		PPNode->PostProcessSettings.VignetteIntensity = 1.0f;

		FComposableCameraPose ZeroPose;
		PPNode->BlendWeight = 0.0f;
		PPNode->OnTickNode_Implementation(0.016f, ZeroPose, ZeroPose);
		UTEST_FALSE("PostProcessNode BlendWeight=0 skips PostProcessSettings allocation",
			ZeroPose.HasPostProcessSettings());

		FComposableCameraPose HalfPose;
		PPNode->BlendWeight = 0.5f;
		PPNode->OnTickNode_Implementation(0.016f, HalfPose, HalfPose);
		UTEST_TRUE("PostProcessNode BlendWeight=0.5 allocates and blends PostProcessSettings",
			HalfPose.HasPostProcessSettings());
	}

	// 7. CollisionPushNode CollisionCompressionAlpha pin declaration
	{
		UComposableCameraCollisionPushNode* CollisionNode = NewObject<UComposableCameraCollisionPushNode>();
		TArray<FComposableCameraNodePinDeclaration> Pins;
		CollisionNode->GatherAllPinDeclarations(Pins);
		const bool bHasCompressionPin = Pins.ContainsByPredicate([](const FComposableCameraNodePinDeclaration& Decl)
		{
			return Decl.PinName == TEXT("CollisionCompressionAlpha")
				&& Decl.Direction == EComposableCameraPinDirection::Output
				&& Decl.PinType == EComposableCameraPinType::Float;
		});
		UTEST_TRUE("CollisionPushNode exposes CollisionCompressionAlpha Float output pin", bHasCompressionPin);
	}

	return true;
}

// ============================================================================
// 4. DataAssets & Sequencer Batch 3: TransitionTable Wildcards/Bidirectional/Preset
//    & PatchEnvelope Subframe FFrameTime Precision
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3TransitionTableAndSubframePatchTest,
	"ComposableCameraSystem.Batch3.DataAssets.TransitionTableWildcardsAndPatchSubframe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3TransitionTableAndSubframePatchTest::RunTest(const FString& Parameters)
{
	// (a) TransitionTable tiered precedence: Exact > Single-side Wildcard > Full Wildcard, plus bBidirectional & TransitionPreset.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamA(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		TStrongObjectPtr<UComposableCameraTypeAsset> CamB(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		TStrongObjectPtr<UComposableCameraTypeAsset> CamC(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

		TStrongObjectPtr<UComposableCameraTransitionDataAsset> PresetBidi(NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage()));
		UComposableCameraLinearTransition* BidiLinear = NewObject<UComposableCameraLinearTransition>(PresetBidi.Get());
		BidiLinear->SetTransitionTime(0.35f);
		PresetBidi->Transition = BidiLinear;

		TStrongObjectPtr<UComposableCameraTransitionTableDataAsset> Table(NewObject<UComposableCameraTransitionTableDataAsset>(GetTransientPackage()));

		// Entry 0: Full wildcard fallback (1.5s)
		FComposableCameraTransitionTableEntry& WildEntry = Table->Entries.AddDefaulted_GetRef();
		WildEntry.bMatchAnySource = true;
		WildEntry.bMatchAnyTarget = true;
		UComposableCameraLinearTransition* WildTrans = NewObject<UComposableCameraLinearTransition>(Table.Get());
		WildTrans->SetTransitionTime(1.5f);
		WildEntry.Transition = WildTrans;

		// Entry 1: Single-side wildcard (* -> CamB, 0.8s)
		FComposableCameraTransitionTableEntry& ToBEntry = Table->Entries.AddDefaulted_GetRef();
		ToBEntry.bMatchAnySource = true;
		ToBEntry.TargetTypeAsset = CamB.Get();
		UComposableCameraLinearTransition* ToBTrans = NewObject<UComposableCameraLinearTransition>(Table.Get());
		ToBTrans->SetTransitionTime(0.8f);
		ToBEntry.Transition = ToBTrans;

		// Entry 2: Exact bidirectional (CamA <-> CamB via TransitionPreset, 0.35s)
		FComposableCameraTransitionTableEntry& ExactBidi = Table->Entries.AddDefaulted_GetRef();
		ExactBidi.SourceTypeAsset = CamA.Get();
		ExactBidi.TargetTypeAsset = CamB.Get();
		ExactBidi.bBidirectional = true;
		ExactBidi.TransitionPreset = PresetBidi.Get();

		// Forward exact match: CamA -> CamB == 0.35s (beats * -> CamB and * -> *)
		UComposableCameraTransitionBase* AB = Table->FindTransition(CamA.Get(), CamB.Get());
		UTEST_NOT_NULL("CamA -> CamB found", AB);
		UTEST_TRUE("Exact match wins (0.35s)", FMath::IsNearlyEqual(AB->GetTransitionTime(), 0.35f, 1e-3f));

		// Reverse bidirectional exact match: CamB -> CamA == 0.35s (beats * -> *)
		UComposableCameraTransitionBase* BA = Table->FindTransition(CamB.Get(), CamA.Get());
		UTEST_NOT_NULL("CamB -> CamA bidirectional match found", BA);
		UTEST_TRUE("Bidirectional exact match wins (0.35s)", FMath::IsNearlyEqual(BA->GetTransitionTime(), 0.35f, 1e-3f));

		// Single-side wildcard match: CamC -> CamB == 0.8s (beats * -> *)
		UComposableCameraTransitionBase* CB = Table->FindTransition(CamC.Get(), CamB.Get());
		UTEST_NOT_NULL("CamC -> CamB single-wildcard match found", CB);
		UTEST_TRUE("Single wildcard beats full wildcard (0.8s)", FMath::IsNearlyEqual(CB->GetTransitionTime(), 0.8f, 1e-3f));

		// Full wildcard fallback: CamB -> CamC == 1.5s
		UComposableCameraTransitionBase* BC = Table->FindTransition(CamB.Get(), CamC.Get());
		UTEST_NOT_NULL("CamB -> CamC full-wildcard fallback found", BC);
		UTEST_TRUE("Full wildcard fallback used (1.5s)", FMath::IsNearlyEqual(BC->GetTransitionTime(), 1.5f, 1e-3f));

		// GameplayTagQuery wildcard matching: [Tag: Camera.ThirdPerson] -> [Tag: Camera.ADS] (0.22s, Score=4) beats * -> * (1.5s, Score=2)
		// while Exact CamA <-> CamB (0.35s, Score=6) still beats TagQuery!
		const FGameplayTag AdsTag = FGameplayTag::RequestGameplayTag(TEXT("Camera.ADS"), /*ErrorIfNotFound=*/false);
		const FGameplayTag ThirdPersonTag = FGameplayTag::RequestGameplayTag(TEXT("Camera.ThirdPerson"), /*ErrorIfNotFound=*/false);
		if (AdsTag.IsValid() && ThirdPersonTag.IsValid())
		{
			TStrongObjectPtr<UComposableCameraTypeAsset> CamTP(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
			CamTP->CameraTags.AddTag(ThirdPersonTag);
			TStrongObjectPtr<UComposableCameraTypeAsset> CamADS(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
			CamADS->CameraTags.AddTag(AdsTag);

			FComposableCameraTransitionTableEntry& TagToTag = Table->Entries.AddDefaulted_GetRef();
			TagToTag.SourceTagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(ThirdPersonTag));
			TagToTag.TargetTagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(AdsTag));
			UComposableCameraLinearTransition* TagTrans = NewObject<UComposableCameraLinearTransition>(Table.Get());
			TagTrans->SetTransitionTime(0.22f);
			TagToTag.Transition = TagTrans;
			TagToTag.UpdateDisplayTitle();

			UComposableCameraTransitionBase* TPtoADS = Table->FindTransition(CamTP.Get(), CamADS.Get());
			UTEST_NOT_NULL("TagQuery ThirdPerson -> ADS matched", TPtoADS);
			UTEST_TRUE("TagQuery match (0.22s) beat full * -> * wildcard (1.5s)",
				FMath::IsNearlyEqual(TPtoADS->GetTransitionTime(), 0.22f, 1e-3f));
		}
	}

	// (b) SEQ-06: PatchEnvelope::ComputeStatelessAlpha subframe precision (FFrameTime with 0.5 subframe != floored frame).
	{
		const FFrameRate CoarseRate(10, 1); // 10 ticks/sec so 0.5 subframe is 5% of a 1s enter ramp
		const float AlphaAtFloor = UE::ComposableCameras::PatchEnvelope::ComputeStatelessAlpha(
			FFrameTime(FFrameNumber(2), 0.0f),
			FFrameNumber(0),
			FFrameNumber(20),
			/*EnterDurationSeconds=*/1.0f,
			/*ExitDurationSeconds=*/0.0f,
			EComposableCameraPatchEase::Linear,
			CoarseRate);
		const float AlphaAtHalfSubframe = UE::ComposableCameras::PatchEnvelope::ComputeStatelessAlpha(
			FFrameTime(FFrameNumber(2), 0.5f),
			FFrameNumber(0),
			FFrameNumber(20),
			/*EnterDurationSeconds=*/1.0f,
			/*ExitDurationSeconds=*/0.0f,
			EComposableCameraPatchEase::Linear,
			CoarseRate);

		UTEST_TRUE("Frame 2.0 at 10Hz over 1s ramp == 0.20", FMath::IsNearlyEqual(AlphaAtFloor, 0.20f, 1e-3f));
		UTEST_TRUE("Subframe 2.5 at 10Hz over 1s ramp == 0.25 (no step quantization)",
			FMath::IsNearlyEqual(AlphaAtHalfSubframe, 0.25f, 1e-3f));
	}

	return true;
}

// ============================================================================
// 5. Camera Feel, Remaining Vector Math Nodes & Cutscene Async Polish
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch3CameraFeelAndCutsceneTest,
	"ComposableCameraSystem.Batch3.NodesAndCutscene.CameraFeelVectorMathAndAsyncCutscene",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch3CameraFeelAndCutsceneTest::RunTest(const FString& Parameters)
{
	// (a) ControlRotateNode: InputDeadZone, ResponseExponent, TurnAroundDampingMultiplier & AimAssistSlowdown.
	{
		UComposableCameraControlRotateNode* RotNode = NewObject<UComposableCameraControlRotateNode>(GetTransientPackage());
		RotNode->HorizontalSpeed = 1.0f;
		RotNode->VerticalSpeed = 1.0f;
		RotNode->HorizontalDamping = FVector2D::ZeroVector;
		RotNode->VerticalDamping = FVector2D::ZeroVector;
		RotNode->bScaleByDeltaTime = true;
		RotNode->InputDeadZone = 0.2f;
		RotNode->ResponseExponent = 2.0f;
		RotNode->AimAssistSlowdown = 0.5f;
		RotNode->OnInitialize_Implementation();

		FComposableCameraPose BasePose;
		FComposableCameraPose OutSubDeadZone;
		RotNode->ApplyRotationInput(1.0f / 60.0f, FVector2D(0.15, 0.0), BasePose, OutSubDeadZone);
		UTEST_TRUE("Sub-deadzone stick input (0.15 < 0.20) produces zero yaw rotation",
			FMath::IsNearlyZero(OutSubDeadZone.Rotation.Yaw, 1e-5));

		// At RawInput.X = 0.6 with DeadZone=0.2: rescaled = (0.6-0.2)/0.8 = 0.5 -> ^2 = 0.25 -> * AimAssistSlowdown(0.5) = 0.125 deg at dt=1/60!
		RotNode->OnInitialize_Implementation();
		FComposableCameraPose OutCurved;
		RotNode->ApplyRotationInput(1.0f / 60.0f, FVector2D(0.6, 0.0), BasePose, OutCurved);
		UTEST_TRUE("DeadZone + quadratic ResponseExponent + AimAssistSlowdown yields exact 0.125 deg yaw",
			FMath::IsNearlyEqual(OutCurved.Rotation.Yaw, 0.125, 1e-4));

		// TurnAroundDampingMultiplier = 0.15 responds strictly faster on stick reversal than 1.0!
		auto MeasureReversalVelocity = [](float TurnMultiplier) -> double
		{
			UComposableCameraControlRotateNode* Node = NewObject<UComposableCameraControlRotateNode>(GetTransientPackage());
			Node->HorizontalSpeed = 1.0f;
			Node->HorizontalDamping = FVector2D(0.4, 0.4);
			Node->TurnAroundDampingMultiplier = TurnMultiplier;
			Node->OnInitialize_Implementation();
			FComposableCameraPose P0, P1, P2;
			Node->ApplyRotationInput(0.05f, FVector2D(1.0, 0.0), P0, P1);
			Node->ApplyRotationInput(0.05f, FVector2D(-1.0, 0.0), P1, P2);
			return P2.Rotation.Yaw - P1.Rotation.Yaw;
		};
		const double NormalReversalDelta = MeasureReversalVelocity(1.0f);
		const double SnappyReversalDelta = MeasureReversalVelocity(0.15f);
		UTEST_TRUE("TurnAroundDampingMultiplier < 1 reverses yaw faster on stick direction flip",
			SnappyReversalDelta < NormalReversalDelta - 0.15);
	}

	// (b) PivotLookAheadNode: VerticalVelocityScale = 0 filters jump Z spike & MaxLookAheadDistance clamps dash excursion.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraPivotLookAheadNode* LookAhead = NewObject<UComposableCameraPivotLookAheadNode>(Asset.Get());
		LookAhead->LookAheadTime = 1.0f;
		LookAhead->VelocityDampingTime = 0.0f;
		LookAhead->MaxLookAheadDistance = 50.0f;
		LookAhead->VerticalVelocityScale = 0.0f; // default jump Z filter
		Asset->NodeTemplates.Add(LookAhead);
		Asset->ExecutionOrder.Add(0);

		FComposableCameraExposedParameter PivotParam;
		PivotParam.ParameterName = TEXT("PivotIn");
		PivotParam.PinType = EComposableCameraPinType::Vector3D;
		PivotParam.TargetNodeIndex = 0;
		PivotParam.TargetPinName = TEXT("PivotPosition");
		Asset->ExposedParameters.Add(PivotParam);
		Asset->Build(false);

		FComposableCameraParameterBlock Params;
		Params.SetVector(TEXT("PivotIn"), FVector::ZeroVector);

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(Asset.Get(), Params);
		UTEST_NOT_NULL("Native PivotLookAheadNode evaluator built in Arena", Eval.GetCameraNodeEvaluator(0));
		UTEST_NULL("Zero DuplicateObject UObject clone for PivotLookAheadNode", Eval.CameraNodes[0].Get());

		(void)Eval.TickEvaluator(0.1f);

		// Move pivot by (+200, 0, +500) over dt=0.1s -> raw velocity = (2000, 0, 5000) cm/s!
		// VerticalVelocityScale=0 strips Z=5000, MaxLookAheadDistance=50 clamps +2000*1s to +50 along X!
		Params.SetVector(TEXT("PivotIn"), FVector(200.0, 0.0, 500.0));
		Asset->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, Params);
		Eval.InvalidateTickCache();
		(void)Eval.TickEvaluator(0.1f);

		const int32* OutPivotOffset = Eval.OwnedRuntimeDataBlock->OutputPinOffsets.Find({ 0, TEXT("PivotPosition") });
		UTEST_NOT_NULL("PivotPosition output slot exists", OutPivotOffset);
		const FVector OutPivot = Eval.OwnedRuntimeDataBlock->ReadValue<FVector>(*OutPivotOffset);
		UTEST_TRUE("MaxLookAheadDistance clamped X offset from +2000 to +50 (200 + 50 = 250)",
			FMath::IsNearlyEqual(OutPivot.X, 250.0, 1e-2));
		UTEST_TRUE("VerticalVelocityScale=0 filtered jump Z velocity spike (Z stays at 500)",
			FMath::IsNearlyEqual(OutPivot.Z, 500.0, 1e-2));
	}

	// (c) PivotDampingNode: bUseAirborneZDamping damps airborne Z slowly and speeds up on landing catch-up.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraPivotDampingNode* Damp = NewObject<UComposableCameraPivotDampingNode>(Asset.Get());
		Damp->bMaintainCameraSpacePivotPosition = false;
		Damp->bUseAirborneZDamping = true;
		Damp->AirborneZDampingTime = 1.0f;
		Damp->LandingCatchupDampingTime = 0.05f;
		Damp->LandingCatchupDuration = 0.25f;
		Asset->NodeTemplates.Add(Damp);
		Asset->ExecutionOrder.Add(0);

		FComposableCameraExposedParameter PivotParam;
		PivotParam.ParameterName = TEXT("PivotIn");
		PivotParam.PinType = EComposableCameraPinType::Vector3D;
		PivotParam.TargetNodeIndex = 0;
		PivotParam.TargetPinName = TEXT("PivotPosition");
		Asset->ExposedParameters.Add(PivotParam);

		FComposableCameraExposedParameter GroundedParam;
		GroundedParam.ParameterName = TEXT("GroundedIn");
		GroundedParam.PinType = EComposableCameraPinType::Bool;
		GroundedParam.TargetNodeIndex = 0;
		GroundedParam.TargetPinName = TEXT("bGrounded");
		Asset->ExposedParameters.Add(GroundedParam);
		Asset->Build(false);

		FComposableCameraParameterBlock Params;
		Params.SetVector(TEXT("PivotIn"), FVector::ZeroVector);
		Params.SetBool(TEXT("GroundedIn"), true);

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(Asset.Get(), Params);
		UTEST_NOT_NULL("Native PivotDampingNode evaluator built in Arena", Eval.GetCameraNodeEvaluator(0));
		UTEST_NULL("Zero DuplicateObject UObject clone for PivotDampingNode", Eval.CameraNodes[0].Get());

		(void)Eval.TickEvaluator(0.05f);

		// Jump to Z=100 while airborne (!bGrounded): 1.0s 99%-settle SimpleExpDamp moves Z by 1 - exp(ln(0.01)*0.05/1.0) ~= 20.57 cm (vs 100 cm unclamped).
		Params.SetVector(TEXT("PivotIn"), FVector(0.0, 0.0, 100.0));
		Params.SetBool(TEXT("GroundedIn"), false);
		Asset->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, Params);
		Eval.InvalidateTickCache();
		(void)Eval.TickEvaluator(0.05f);
		const int32* OutOffset = Eval.OwnedRuntimeDataBlock->OutputPinOffsets.Find({ 0, TEXT("PivotPosition") });
		UTEST_NOT_NULL("PivotPosition slot exists", OutOffset);
		const double AirborneZ = Eval.OwnedRuntimeDataBlock->ReadValue<FVector>(*OutOffset).Z;
		UTEST_TRUE("Airborne Z damping strongly suppresses jump bobbing (~20.57 cm vs 100 cm)",
			FMath::IsNearlyEqual(AirborneZ, 20.567, 0.25));

		// Land on elevated platform at Z=100 (bGrounded false -> true): 0.05s 99%-settle catch-up converges to ~99.2 cm!
		Params.SetBool(TEXT("GroundedIn"), true);
		Asset->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, Params);
		Eval.InvalidateTickCache();
		(void)Eval.TickEvaluator(0.05f);
		const double LandedZ = Eval.OwnedRuntimeDataBlock->ReadValue<FVector>(*OutOffset).Z;
		UTEST_TRUE("Landing catch-up rapidly converges toward new floor height (Z > 98.0)",
			LandedZ > 98.0);
	}

	// (d) CollisionPushNode: Predictive Whisker Rays pull in camera near lateral wall even when center ray is unobstructed.
	{
		FBatch3TestWorldScope Scope(true);
		AActor* Pivot = Scope.World->SpawnActor<AActor>();
		USceneComponent* PivotRoot = NewObject<USceneComponent>(Pivot, TEXT("Root"));
		Pivot->SetRootComponent(PivotRoot);
		PivotRoot->RegisterComponent();
		Pivot->SetActorLocation(FVector::ZeroVector);

		// Lateral wall blocking side whisker ray along -X/+Y while leaving straight -X center ray (Y=0) completely clear!
		AActor* SideWall = Scope.World->SpawnActor<AActor>();
		UBoxComponent* WallBox = NewObject<UBoxComponent>(SideWall, TEXT("WallBox"));
		SideWall->SetRootComponent(WallBox);
		WallBox->SetBoxExtent(FVector(80.0, 60.0, 200.0));
		WallBox->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		WallBox->SetCollisionObjectType(ECC_WorldStatic);
		WallBox->SetCollisionResponseToAllChannels(ECR_Block);
		WallBox->RegisterComponent();
		SideWall->SetActorLocation(FVector(-120.0, 105.0, 0.0));

		UComposableCameraCollisionPushNode* ColNode = NewObject<UComposableCameraCollisionPushNode>(Scope.World.Get());
		ColNode->PivotActor = Pivot;
		ColNode->TraceCollisionChannel = UEngineTypes::ConvertToTraceType(ECC_Visibility);
		ColNode->SelfCollisionChannel = UEngineTypes::ConvertToTraceType(ECC_Visibility);
		ColNode->bTraceUseSphere = false;
		ColNode->SelfSphereRadius = 1.0;
		ColNode->ExtraPushDistance = 0.0;
		ColNode->bEnableWhiskerRays = true;
		ColNode->WhiskerAngleDegrees = 35.0;
		ColNode->WhiskerDistanceRatio = 0.85;
		ColNode->WhiskerPullInWeight = 0.8;
		ColNode->OnInitialize_Implementation();

		FComposableCameraPose StartPose;
		StartPose.Position = FVector(-300.0, 0.0, 0.0);
		StartPose.Rotation = FRotator::ZeroRotator;
		FComposableCameraPose OutPose = StartPose;
		ColNode->OnPreTick(0.016f, StartPose, OutPose);
		ColNode->OnTickNode_Implementation(0.016f, StartPose, OutPose);
		UTEST_TRUE("Whisker ray pre-compresses camera arm inward from X=-300 toward pivot (X > -290)",
			OutPose.Position.X > -290.0);
	}

	// (e) MakeVectorNode -> VectorDamperNode -> BreakVectorNode round-trip in compiled TypeAsset graph.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraMakeVectorNode* MakeVec = NewObject<UComposableCameraMakeVectorNode>(Asset.Get());
		MakeVec->X = 10.0f;
		MakeVec->Y = 20.0f;
		MakeVec->Z = 30.0f;
		UComposableCameraVectorDamperNode* VecDamp = NewObject<UComposableCameraVectorDamperNode>(Asset.Get());
		VecDamp->Speed = 10.0f; // snaps to initial Value on tick 1
		UComposableCameraBreakVectorNode* BreakVec = NewObject<UComposableCameraBreakVectorNode>(Asset.Get());
		Asset->NodeTemplates = { MakeVec, VecDamp, BreakVec };
		Asset->ExecutionOrder = { 0, 1, 2 };
		Asset->PinConnections.Add({ 0, TEXT("Result"), 1, TEXT("Value") });
		Asset->PinConnections.Add({ 1, TEXT("Result"), 2, TEXT("Value") });
		Asset->Build(false);

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(Asset.Get(), FComposableCameraParameterBlock());
		(void)Eval.TickEvaluator(0.05f);

		const int32* BreakX = Eval.OwnedRuntimeDataBlock->OutputPinOffsets.Find({ 2, TEXT("X") });
		const int32* BreakY = Eval.OwnedRuntimeDataBlock->OutputPinOffsets.Find({ 2, TEXT("Y") });
		const int32* BreakZ = Eval.OwnedRuntimeDataBlock->OutputPinOffsets.Find({ 2, TEXT("Z") });
		UTEST_NOT_NULL("BreakVector.X exists", BreakX);
		UTEST_NOT_NULL("BreakVector.Y exists", BreakY);
		UTEST_NOT_NULL("BreakVector.Z exists", BreakZ);
		UTEST_TRUE("MakeVector -> VectorDamper -> BreakVector outputs (10, 20, 30)",
			FMath::IsNearlyEqual(Eval.OwnedRuntimeDataBlock->ReadValue<float>(*BreakX), 10.0f, 1e-4f)
			&& FMath::IsNearlyEqual(Eval.OwnedRuntimeDataBlock->ReadValue<float>(*BreakY), 20.0f, 1e-4f)
			&& FMath::IsNearlyEqual(Eval.OwnedRuntimeDataBlock->ReadValue<float>(*BreakZ), 30.0f, 1e-4f));
	}

	// (f) PCM PushTemporaryCameraContext & UAsyncPlayCutsceneSequence OnCancelled + auto temporary context.
	{
		FBatch3TestWorldScope Scope(true);
		TStrongObjectPtr<UComposableCameraTypeAsset> BaseCam(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* BaseFOV = NewObject<UComposableCameraFieldOfViewNode>(BaseCam.Get());
		BaseCam->NodeTemplates.Add(BaseFOV);
		BaseCam->ExecutionOrder.Add(0);
		BaseCam->Build(false);
		Scope.PCM->ActivateNewCameraFromTypeAsset(BaseCam.Get(), nullptr, FComposableCameraActivateParams(), FComposableCameraParameterBlock(), NAME_None);
		const FName BaseContext = Scope.PCM->GetActiveContextName();

		const FName TempCtx = Scope.PCM->PushTemporaryCameraContext(TEXT("Cutscene"));
		UTEST_FALSE("PushTemporaryCameraContext generated non-empty FName", TempCtx.IsNone());
		UTEST_EQUAL("Temporary context is now active top of ContextStack", Scope.PCM->GetActiveContextName(), TempCtx);
		Scope.PCM->PopCameraContext(TempCtx);
		UTEST_EQUAL("PopCameraContext restored base context", Scope.PCM->GetActiveContextName(), BaseContext);

		// Calling PlayCutsceneSequence Create + Activate with nullptr Sequence fires OnCancelled and leaves ContextStack clean!
		UAsyncPlayCutsceneSequence* CutsceneTask = UAsyncPlayCutsceneSequence::Create(
			Scope.World.Get(),
			/*InLevelSequence=*/nullptr,
			/*ContextName=*/NAME_None,
			/*InEnterTransition=*/nullptr,
			FMovieSceneSequencePlaybackSettings());
		UTEST_NOT_NULL("AsyncPlayCutsceneSequence instance created", CutsceneTask);
		UTEST_FALSE("OnFinished unbound initially", CutsceneTask->OnFinished.IsBound());
		UTEST_FALSE("OnCancelled unbound initially", CutsceneTask->OnCancelled.IsBound());
		CutsceneTask->Activate();
		UTEST_EQUAL("Failed Activate with null sequence left ContextStack clean at BaseContext",
			Scope.PCM->GetActiveContextName(), BaseContext);
	}

	// (g) NODE-17: SetRotationNode & SpiralNode per-episode log throttling (warn once while unresolved, re-arm on recovery).
	{
		struct FBatch3WarningCounterOutputDevice final : public FOutputDevice
		{
			TAtomic<int32> SetRotationWarnings { 0 };
			TAtomic<int32> SpiralWarnings { 0 };

			virtual bool CanBeUsedOnAnyThread() const override { return true; }
			virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

			virtual void Serialize(const TCHAR* V, ELogVerbosity::Type Verbosity, const FName& Category) override
			{
				if (Category == TEXT("LogComposableCameraSystem") && Verbosity == ELogVerbosity::Warning && V)
				{
					if (FCString::Strstr(V, TEXT("SetRotation:")))
					{
						++SetRotationWarnings;
					}
					if (FCString::Strstr(V, TEXT("SpiralNode:")))
					{
						++SpiralWarnings;
					}
				}
			}
		};

		FBatch3WarningCounterOutputDevice Counter;
		GLog->Flush();
		GLog->AddOutputDevice(&Counter);
		ON_SCOPE_EXIT
		{
			GLog->Flush();
			GLog->RemoveOutputDevice(&Counter);
		};

		UComposableCameraSetRotationNode* SetRot = NewObject<UComposableCameraSetRotationNode>(GetTransientPackage());
		SetRot->RotationSource = EComposableCameraSetRotationSource::FromVector;
		SetRot->RotationVector = FVector::ZeroVector;
		SetRot->OnInitialize_Implementation();
		FComposableCameraPose InPose, OutPose;
		for (int32 TickIdx = 0; TickIdx < 5; ++TickIdx)
		{
			SetRot->OnTickNode_Implementation(0.016f, InPose, OutPose);
		}
		GLog->Flush();
		UTEST_EQUAL("SetRotationNode throttled repeated zero-vector warnings across 5 ticks to 1", Counter.SetRotationWarnings.Load(), 1);
		SetRot->RotationVector = FVector::ForwardVector;
		SetRot->OnTickNode_Implementation(0.016f, InPose, OutPose);
		SetRot->RotationVector = FVector::ZeroVector;
		for (int32 TickIdx = 0; TickIdx < 3; ++TickIdx)
		{
			SetRot->OnTickNode_Implementation(0.016f, InPose, OutPose);
		}
		GLog->Flush();
		UTEST_EQUAL("SetRotationNode re-armed after recovery and logged once on new episode", Counter.SetRotationWarnings.Load(), 2);

		UComposableCameraSpiralNode* Spiral = NewObject<UComposableCameraSpiralNode>(GetTransientPackage());
		Spiral->PivotSourceType = EComposableCameraSpiralPivotSourceType::FromVector;
		Spiral->RotationAxis = EComposableCameraSpiralRotationAxis::PivotActorUp;
		Spiral->ReferenceDirection = EComposableCameraSpiralReferenceDirection::WorldX;
		Spiral->OnInitialize_Implementation();
		for (int32 TickIdx = 0; TickIdx < 5; ++TickIdx)
		{
			Spiral->OnTickNode_Implementation(0.016f, InPose, OutPose);
		}
		GLog->Flush();
		UTEST_EQUAL("SpiralNode throttled repeated missing-actor basis warnings across 5 ticks to 1", Counter.SpiralWarnings.Load(), 1);
		Spiral->RotationAxis = EComposableCameraSpiralRotationAxis::WorldUp;
		Spiral->OnTickNode_Implementation(0.016f, InPose, OutPose);
		Spiral->RotationAxis = EComposableCameraSpiralRotationAxis::PivotActorUp;
		for (int32 TickIdx = 0; TickIdx < 3; ++TickIdx)
		{
			Spiral->OnTickNode_Implementation(0.016f, InPose, OutPose);
		}
		GLog->Flush();
		UTEST_EQUAL("SpiralNode re-armed after recovery and logged once on new episode", Counter.SpiralWarnings.Load(), 2);
	}

	// (h) ML-R4: Mesh Layer XYHysteresisMargin retains active layer across XY polygon border jitter without triggering inactive entry.
	{
		TGuardValue<TArray<FName>> ContextsGuard(
			GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
			TArray<FName>{ TEXT("Gameplay") });

		FBatch3TestWorldScope Scope(true);
		UComposableCameraMeshWorldSubsystem* MeshSub = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
		UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		UTEST_TRUE("Mesh XY hysteresis test setup valid", Scope.PC && Scope.PCM && MeshSub && CubeMesh);

		TStrongObjectPtr<UComposableCameraTypeAsset> BaseCam(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* BaseFOV = NewObject<UComposableCameraFieldOfViewNode>(BaseCam.Get());
		BaseCam->NodeTemplates.Add(BaseFOV);
		BaseCam->ExecutionOrder.Add(0);
		BaseCam->Build(false);
		Scope.PCM->ActivateNewCameraFromTypeAsset(BaseCam.Get(), nullptr, FComposableCameraActivateParams(), FComposableCameraParameterBlock(), TEXT("Gameplay"));
		const int32 BaseDepth = Scope.PCM->GetContextStackDepth();

		AActor* FloorActor = Scope.World->SpawnActor<AActor>();
		UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(FloorActor);
		FloorActor->AddInstanceComponent(FloorComp);
		FloorActor->SetRootComponent(FloorComp);
		FloorComp->SetStaticMesh(CubeMesh);
		FloorComp->SetMobility(EComponentMobility::Movable);
		FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		FloorComp->RegisterComponentWithWorld(Scope.World);

		AComposableCameraMeshSurfaceStorageActor* Storage = Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		UTEST_NOT_NULL("StorageActor valid", Storage);

		TStrongObjectPtr<UComposableCameraMeshProfile> LayerProfile(NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
		LayerProfile->Type = EComposableCameraMeshProfileType::CameraType;
		UComposableCameraTypeAsset* LayerType = NewObject<UComposableCameraTypeAsset>(LayerProfile.Get());
		UComposableCameraCameraOffsetNode* LayerOffset = NewObject<UComposableCameraCameraOffsetNode>(LayerType);
		LayerOffset->CameraOffset = FVector(0.0, 0.0, 300.0);
		LayerType->NodeTemplates.Add(LayerOffset);
		LayerType->ExecutionOrder.Add(0);
		LayerType->Build(false);
		LayerProfile->Camera.CameraType = LayerType;

		FComposableCameraMeshSurfaceAuthoringData Source;
		FComposableCameraMeshLayerDefinition Layer;
		Layer.LayerId = FGuid::NewGuid();
		Layer.Name = TEXT("XYHysteresisLayer");
		Layer.Profile = LayerProfile.Get();
		Source.Vertices = {
			FVector3f(-200.f, -200.f, 0.f),
			FVector3f( 200.f, -200.f, 0.f),
			FVector3f( 200.f,  200.f, 0.f),
			FVector3f(-200.f,  200.f, 0.f),
		};
		Source.Indices = { 0, 1, 2, 0, 2, 3 };
		Source.TriangleLayerIds = { Layer.LayerId, Layer.LayerId };
		Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ Layer }, Source);
		Storage->DispatchBeginPlay();

		FComposableCameraMeshGroundQueryParams Params;
		Params.SurfaceTolerance = 20.0;
		Params.XYHysteresisMargin = 10.0;

		auto MakeHitAtX = [&](double X) -> FHitResult
		{
			FHitResult Hit(FloorActor, FloorComp, FVector(X, 0.0, 0.0), FVector::UpVector);
			Hit.bBlockingHit = true;
			return Hit;
		};

		// Inactive at X = 206 (6 cm past X=200 edge, inside 10 cm margin): must NOT enter while inactive!
		UTEST_FALSE("Inactive layer does not enter from XYHysteresisMargin band",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtX(206.0), Params));
		UTEST_EQUAL("Context depth unchanged while inactive", Scope.PCM->GetContextStackDepth(), BaseDepth);

		// Enter inside polygon at X = 195.
		UTEST_TRUE("Layer enters inside XY polygon",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtX(195.0), Params));
		UTEST_EQUAL("Temporary mesh context pushed on entry", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		// Step 6 cm past X=200 border (<= XYHysteresisMargin 10 cm): already-active layer stays retained!
		UTEST_TRUE("Active layer retained within XYHysteresisMargin at X=206",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtX(206.0), Params));
		UTEST_EQUAL("Temporary mesh context retained within XYHysteresisMargin", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		// Step 15 cm past X=200 border (> XYHysteresisMargin 10 cm): active layer exits cleanly!
		UTEST_FALSE("Active layer exits beyond XYHysteresisMargin at X=215",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtX(215.0), Params));
		UTEST_EQUAL("Temporary mesh context popped beyond XYHysteresisMargin", Scope.PCM->GetContextStackDepth(), BaseDepth);
	}

	// 4. Cook/BuildRuntimeDataLayout struct string formats: ToString() ("X=... Y=... Z=...", "P=... Y=... R=...")
	//    and K2 pin literal ("x, y, z") parsing in ApplyStringValue + CameraOffsetNode exposed-parameter seeding.
	{
		FComposableCameraParameterBlock Block;
		FString Err;

		UTEST_TRUE("ApplyStringValue parses FVector::ToString()",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("VecToStr"), EComposableCameraPinType::Vector3D, nullptr, nullptr, FVector(12.5, -34.0, 56.25).ToString(), &Err));
		FVector ParsedVec = FVector::ZeroVector;
		UTEST_TRUE("Read VecToStr", Block.Get<FVector>(TEXT("VecToStr"), ParsedVec) && ParsedVec.Equals(FVector(12.5, -34.0, 56.25), 1e-2));

		UTEST_TRUE("ApplyStringValue parses K2 comma vector literal",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("VecK2"), EComposableCameraPinType::Vector3D, nullptr, nullptr, TEXT("-384.8, 40.0, 0.0"), &Err));
		UTEST_TRUE("Read VecK2", Block.Get<FVector>(TEXT("VecK2"), ParsedVec) && ParsedVec.Equals(FVector(-384.8, 40.0, 0.0), 1e-2));

		UTEST_TRUE("ApplyStringValue parses FVector2D::ToString()",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("Vec2ToStr"), EComposableCameraPinType::Vector2D, nullptr, nullptr, FVector2D(3.5, -7.25).ToString(), &Err));
		FVector2D ParsedVec2 = FVector2D::ZeroVector;
		UTEST_TRUE("Read Vec2ToStr", Block.Get<FVector2D>(TEXT("Vec2ToStr"), ParsedVec2) && ParsedVec2.Equals(FVector2D(3.5, -7.25), 1e-2));

		UTEST_TRUE("ApplyStringValue parses FRotator::ToString()",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("RotToStr"), EComposableCameraPinType::Rotator, nullptr, nullptr, FRotator(10.0, 25.5, -5.0).ToString(), &Err));
		FRotator ParsedRot = FRotator::ZeroRotator;
		UTEST_TRUE("Read RotToStr", Block.Get<FRotator>(TEXT("RotToStr"), ParsedRot) && ParsedRot.Equals(FRotator(10.0, 25.5, -5.0), 1e-2));

		UTEST_TRUE("ApplyStringValue parses K2 comma rotator literal",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("RotK2"), EComposableCameraPinType::Rotator, nullptr, nullptr, TEXT("10.0, 25.5, -5.0"), &Err));
		UTEST_TRUE("Read RotK2", Block.Get<FRotator>(TEXT("RotK2"), ParsedRot) && ParsedRot.Equals(FRotator(10.0, 25.5, -5.0), 1e-2));

		UTEST_FALSE("ApplyStringValue still rejects non-vector garbage",
			FComposableCameraParameterBlock::ApplyStringValue(Block, TEXT("BadVec"), EComposableCameraPinType::Vector3D, nullptr, nullptr, TEXT("NotAVector"), &Err));

		// CameraOffsetNode uses CameraOffset.ToString() ("X=0.000 Y=0.000 Z=0.000") as PinDecl.DefaultValueString;
		// exposing CameraOffset on a TypeAsset must compile and seed cleanly with zero BuildRuntimeDataLayout warnings.
		TStrongObjectPtr<UComposableCameraTypeAsset> OffsetAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraCameraOffsetNode* OffsetTemplate = NewObject<UComposableCameraCameraOffsetNode>(OffsetAsset.Get());
		OffsetAsset->NodeTemplates.Add(OffsetTemplate);
		OffsetAsset->ExecutionOrder.Add(0);
		FComposableCameraExposedParameter& ExposedOffset = OffsetAsset->ExposedParameters.AddDefaulted_GetRef();
		ExposedOffset.ParameterName = TEXT("CameraOffset");
		ExposedOffset.PinType = EComposableCameraPinType::Vector3D;
		ExposedOffset.StructType = TBaseStructure<FVector>::Get();
		ExposedOffset.TargetNodeIndex = 0;
		ExposedOffset.TargetPinName = TEXT("CameraOffset");
		ExposedOffset.bRequired = false;
		OffsetAsset->Build(false);

		const TSharedPtr<const FComposableCameraCompiledLayout> Compiled = OffsetAsset->GetCompiledLayout();
		UTEST_TRUE("CompiledLayout valid for exposed CameraOffset default", Compiled.IsValid());
		FComposableCameraRuntimeDataBlock RuntimeBlock;
		OffsetAsset->InstantiateCompiledDataBlock(RuntimeBlock, FComposableCameraParameterBlock());
		const int32* ParamOffset = RuntimeBlock.ExposedParameterOffsets.Find(TEXT("CameraOffset"));
		UTEST_NOT_NULL("Exposed CameraOffset slot allocated", ParamOffset);
		UTEST_TRUE("Exposed CameraOffset seeded to OffsetTemplate->CameraOffset",
			RuntimeBlock.ReadValue<FVector>(*ParamOffset).Equals(OffsetTemplate->CameraOffset, 1e-2));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
