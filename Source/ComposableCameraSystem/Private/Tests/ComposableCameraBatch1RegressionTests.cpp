// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Actions/ComposableCameraActionBase.h"
#include "Actions/ComposableCameraMoveToAction.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "CineCameraComponent.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Math/ComposableCameraMath.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraCollisionPushNode.h"
#include "Nodes/ComposableCameraControlRotateNode.h"
#include "Nodes/ComposableCameraFilmbackNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraOcclusionFadeNode.h"
#include "Nodes/ComposableCameraOrthographicNode.h"
#include "Nodes/ComposableCameraScreenSpaceConstraintsNode.h"
#include "Nodes/ComposableCameraScreenSpacePivotNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "Transitions/ComposableCameraInertializedTransition.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	struct FBatch1TestWorldScope
	{
		TObjectPtr<UWorld> World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		explicit FBatch1TestWorldScope(bool bSpawnPlayerAndPCM = true)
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

		~FBatch1TestWorldScope()
		{
			if (PC)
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

	void AddBatch1MeshQuad(
		FComposableCameraMeshSurfaceAuthoringData& Source,
		const FGuid& LayerId,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z = 0.f)
	{
		const int32 Base = Source.Vertices.Num();
		Source.Vertices.Append({
			FVector3f(MinX, MinY, Z),
			FVector3f(MaxX, MinY, Z),
			FVector3f(MaxX, MaxY, Z),
			FVector3f(MinX, MaxY, Z)
		});
		Source.Indices.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
		Source.TriangleLayerIds.Append({ LayerId, LayerId });
	}

	FHitResult MakeBatch1GroundHit(UPrimitiveComponent& Component, const FVector& Point)
	{
		FHitResult Hit(Component.GetOwner(), &Component, Point, FVector::UpVector);
		Hit.bBlockingHit = true;
		return Hit;
	}
}

// ============================================================================
// 1. CORE-01 & CORE-03: Null PC safety + Base Context protection
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1NullControllerAndBaseContextTest,
	"ComposableCameraSystem.Batch1.Core.NullControllerAndBaseContextProtection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1NullControllerAndBaseContextTest::RunTest(const FString& /*Parameters*/)
{
	// CORE-01: World with zero APlayerController instances must return nullptr, never crash.
	{
		FBatch1TestWorldScope EmptyWorld(/*bSpawnPlayerAndPCM=*/false);
		AComposableCameraPlayerCameraManager* ManagerFromEmptyWorld =
			UComposableCameraBlueprintLibrary::GetComposableCameraPlayerCameraManager(EmptyWorld.World, 0);
		TestNull(TEXT("World without PlayerController safely returns nullptr"), ManagerFromEmptyWorld);
		TestNull(TEXT("Null WorldContextObject safely returns nullptr"),
			UComposableCameraBlueprintLibrary::GetComposableCameraPlayerCameraManager(nullptr, 0));
	}

	// CORE-03: Base context (first pushed context) is never poppable even when stack depth > 1,
	// while EnsureContext still promotes it to stack top.
	{
		TGuardValue<TArray<FName>> ContextsGuard(
			GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
			TArray<FName>{ TEXT("BaseGameplay"), TEXT("CutsceneOverlay") });

		FBatch1TestWorldScope TestWorld;
		UComposableCameraContextStack* Stack = TestWorld.PCM ? NewObject<UComposableCameraContextStack>(TestWorld.PCM) : nullptr;
		if (!TestNotNull(TEXT("ContextStack exists"), Stack))
		{
			return false;
		}

		UComposableCameraDirector* BaseDirector = Stack->EnsureContext(TestWorld.PCM, TEXT("BaseGameplay"));
		if (!TestNotNull(TEXT("Base context pushed"), BaseDirector))
		{
			return false;
		}
		Stack->PopContext(TEXT("BaseGameplay"), TestWorld.PCM);
		TestEqual(TEXT("Popping sole base context is rejected"), Stack->GetStackDepth(), 1);
		Stack->PopActiveContext(TestWorld.PCM);
		TestEqual(TEXT("PopActiveContext on sole base context is rejected"), Stack->GetStackDepth(), 1);

		UComposableCameraDirector* OverlayDirector = Stack->EnsureContext(TestWorld.PCM, TEXT("CutsceneOverlay"));
		if (!TestNotNull(TEXT("Overlay context pushed"), OverlayDirector))
		{
			return false;
		}
		TestEqual(TEXT("Stack depth is 2"), Stack->GetStackDepth(), 2);

		Stack->PopContext(TEXT("BaseGameplay"), TestWorld.PCM);
		TestEqual(TEXT("Popping base context by name while depth > 1 is STILL rejected"), Stack->GetStackDepth(), 2);
		TestEqual(TEXT("Overlay stays active"), Stack->GetActiveContextName(), FName(TEXT("CutsceneOverlay")));

		UComposableCameraDirector* PromotedBase = Stack->EnsureContext(TestWorld.PCM, TEXT("BaseGameplay"));
		TestTrue(TEXT("EnsureContext still promotes base context to stack top"),
			PromotedBase == BaseDirector && Stack->GetActiveContextName() == FName(TEXT("BaseGameplay")));

		Stack->PopActiveContext(TestWorld.PCM);
		TestEqual(TEXT("PopActiveContext when promoted base is on top is rejected"), Stack->GetStackDepth(), 2);

		Stack->PopContext(TEXT("CutsceneOverlay"), TestWorld.PCM);
		TestEqual(TEXT("Non-base overlay context remains poppable by name"), Stack->GetStackDepth(), 1);
		TestEqual(TEXT("Base context remains sole survivor"), Stack->GetActiveContextName(), FName(TEXT("BaseGameplay")));
	}

	return true;
}

// ============================================================================
// 2. CORE-02 & CORE-04: Optional ExposedParameter default seeding + 16B SIMD struct import
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1ExposedParamDefaultAndAlignedStructTest,
	"ComposableCameraSystem.Batch1.Core.OptionalExposedParameterDefaultAndAlignedStruct",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1ExposedParamDefaultAndAlignedStructTest::RunTest(const FString& /*Parameters*/)
{
	// CORE-02: Unsupplied optional ExposedParameter preserves authored template default (75.f) instead of 0.f.
	{
		UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraBatch1SubobjectTestNode* NodeTemplate =
			NewObject<UComposableCameraBatch1SubobjectTestNode>(TypeAsset);
		NodeTemplate->OptionalOffsetZ = 75.f;
		TypeAsset->NodeTemplates.Add(NodeTemplate);
		TypeAsset->ExecutionOrder.Add(0);

		FComposableCameraExposedParameter OptionalParam;
		OptionalParam.ParameterName = TEXT("CustomOffsetZ");
		OptionalParam.PinType = EComposableCameraPinType::Float;
		OptionalParam.TargetNodeIndex = 0;
		OptionalParam.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch1SubobjectTestNode, OptionalOffsetZ);
		OptionalParam.bRequired = false;
		TypeAsset->ExposedParameters.Add(OptionalParam);

		FComposableCameraEvaluator DefaultEval;
		DefaultEval.BuildFromTypeAsset(TypeAsset, FComposableCameraParameterBlock{});
		DefaultEval.Initialize(nullptr, GetTransientPackage());
		DefaultEval.BeginPlayEvaluator();
		++GFrameCounter;
		const FComposableCameraPose DefaultPose = DefaultEval.TickEvaluator(0.016f);
		TestTrue(TEXT("Unsupplied optional ExposedParameter preserves authored 75.0 default"),
			FMath::IsNearlyEqual(DefaultPose.Position.Z, 75.0, 1e-3));

		FComposableCameraParameterBlock OverrideBlock;
		OverrideBlock.SetFloat(TEXT("CustomOffsetZ"), 140.f);
		FComposableCameraEvaluator OverrideEval;
		OverrideEval.BuildFromTypeAsset(TypeAsset, OverrideBlock);
		OverrideEval.Initialize(nullptr, GetTransientPackage());
		OverrideEval.BeginPlayEvaluator();
		++GFrameCounter;
		const FComposableCameraPose OverridePose = OverrideEval.TickEvaluator(0.016f);
		TestTrue(TEXT("Supplied optional ExposedParameter overrides to 140.0"),
			FMath::IsNearlyEqual(OverridePose.Position.Z, 140.0, 1e-3));
	}

	// CORE-04: 16-byte SIMD-aligned custom USTRUCT parses via aligned scratch buffer without movaps crash.
	{
		UScriptStruct* SimdStruct = FComposableCameraSimdAlignedTestStruct::StaticStruct();
		TestTrue(TEXT("Test struct enforces >= 16-byte alignment"), SimdStruct->GetMinAlignment() >= 16);

		FComposableCameraSimdAlignedTestStruct Expected;
		Expected.Rotation = FQuat(FRotator(15.0, 45.0, -10.0));
		Expected.Scale = 3.25f;

		FString ExportedText;
		SimdStruct->ExportText(ExportedText, &Expected, nullptr, nullptr, PPF_None, nullptr);

		FComposableCameraParameterBlock Block;
		FString ParseError;
		const bool bParsed = FComposableCameraParameterBlock::ApplyStringValue(
			Block,
			TEXT("AlignedPayload"),
			EComposableCameraPinType::Struct,
			SimdStruct,
			nullptr,
			ExportedText,
			&ParseError);
		TestTrue(TEXT("ApplyStringValue parses 16B-aligned struct"), bParsed);

		FComposableCameraSimdAlignedTestStruct Restored;
		const int32 CopiedBytes = Block.CopyRawTo(
			TEXT("AlignedPayload"),
			reinterpret_cast<uint8*>(&Restored),
			sizeof(Restored),
			EComposableCameraPinType::Struct,
			SimdStruct);
		TestEqual(TEXT("Copied byte size matches struct"), CopiedBytes, static_cast<int32>(sizeof(Restored)));
		TestTrue(TEXT("Aligned FQuat round-trips accurately"), Restored.Rotation.Equals(Expected.Rotation, 1e-4));
		TestTrue(TEXT("Aligned Scale round-trips accurately"), FMath::IsNearlyEqual(Restored.Scale, 3.25f, 1e-4f));

		// Empty string via SetParameterBlockStructFromString seeds default-constructed struct cleanly.
		UComposableCameraBlueprintLibrary::SetParameterBlockStructFromString(
			Block,
			TEXT("DefaultAlignedPayload"),
			SimdStruct,
			FString());
		FComposableCameraSimdAlignedTestStruct DefaultRestored;
		DefaultRestored.Scale = -99.f;
		TestEqual(TEXT("Empty-string helper initializes default struct entry"),
			Block.CopyRawTo(
				TEXT("DefaultAlignedPayload"),
				reinterpret_cast<uint8*>(&DefaultRestored),
				sizeof(DefaultRestored),
				EComposableCameraPinType::Struct,
				SimdStruct),
			static_cast<int32>(sizeof(DefaultRestored)));
		TestTrue(TEXT("Default-constructed Scale restored to 0.0"), FMath::IsNearlyEqual(DefaultRestored.Scale, 0.f, 1e-4f));
	}

	return true;
}

// ============================================================================
// 3. ML-R1 & ML-R2: Overlapping Mesh Layer priority invariance + Global Patch scope
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1MeshLayerPriorityAndGlobalPatchTest,
	"ComposableCameraSystem.Batch1.MeshCamera.OverlappingPriorityAndGlobalPatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1MeshLayerPriorityAndGlobalPatchTest::RunTest(const FString& /*Parameters*/)
{
	TGuardValue<TArray<FName>> ContextsGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("MeshBaseContext") });

	FBatch1TestWorldScope TestWorld;
	UComposableCameraMeshWorldSubsystem* Subsystem = TestWorld.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (!TestTrue(TEXT("Mesh world test setup valid"), TestWorld.PC && TestWorld.PCM && Subsystem && CubeMesh))
	{
		return false;
	}

	AActor* FloorActor = TestWorld.World->SpawnActor<AActor>();
	UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(FloorActor);
	FloorActor->AddInstanceComponent(FloorComp);
	FloorActor->SetRootComponent(FloorComp);
	FloorComp->SetStaticMesh(CubeMesh);
	FloorComp->SetMobility(EComponentMobility::Movable);
	FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	FloorComp->RegisterComponentWithWorld(TestWorld.World);
	FloorActor->SetActorLocation(FVector::ZeroVector);

	UComposableCameraInstance* BaseCamera = TestWorld.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{},
		TEXT("MeshBaseContext"));
	if (!TestNotNull(TEXT("Base camera active"), BaseCamera))
	{
		return false;
	}

	auto MakeCameraProfile = [](float OffsetZ) -> UComposableCameraMeshProfile*
	{
		UComposableCameraMeshProfile* Profile = NewObject<UComposableCameraMeshProfile>(GetTransientPackage());
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(Profile);
		UComposableCameraBatch1SubobjectTestNode* Node = NewObject<UComposableCameraBatch1SubobjectTestNode>(TypeAsset);
		Node->OptionalOffsetZ = OffsetZ;
		TypeAsset->NodeTemplates.Add(Node);
		TypeAsset->ExecutionOrder.Add(0);
		Profile->Camera.CameraType = TypeAsset;
		return Profile;
	};

	TStrongObjectPtr<UComposableCameraMeshProfile> HighProfile(MakeCameraProfile(500.f));
	TStrongObjectPtr<UComposableCameraMeshProfile> LowProfile(MakeCameraProfile(100.f));

	// ML-R2 Global Patch profile (covers Y in [200, 400]).
	TStrongObjectPtr<UComposableCameraMeshProfile> PatchProfile(NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	PatchProfile->Type = EComposableCameraMeshProfileType::Patch;
	UComposableCameraPatchTypeAsset* PatchAsset = NewObject<UComposableCameraPatchTypeAsset>(PatchProfile.Get());
	UComposableCameraBatch1SubobjectTestNode* PatchNode = NewObject<UComposableCameraBatch1SubobjectTestNode>(PatchAsset);
	PatchNode->OptionalOffsetZ = 33.f;
	PatchAsset->NodeTemplates.Add(PatchNode);
	PatchAsset->ExecutionOrder.Add(0);
	PatchProfile->Patch.PatchAsset = PatchAsset;
	PatchProfile->Patch.bContextScoped = false; // Default global PCM scope
	PatchProfile->Patch.ActivationParams.bOverrideExpirationType = true;
	PatchProfile->Patch.ActivationParams.ExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	PatchProfile->Patch.ActivationParams.bOverrideEnterDuration = true;
	PatchProfile->Patch.ActivationParams.EnterDuration = 0.f;
	PatchProfile->Patch.ActivationParams.bOverrideExitDuration = true;
	PatchProfile->Patch.ActivationParams.ExitDuration = 0.f;

	// Put Low at row 0 (Priority = 0) and High at row 1 (Priority = 10) so High wins strictly via explicit Priority!
	// High covers X in [-100, 50], Y in [-50, 50]; Low covers X in [-50, 100], Y in [-50, 50] (overlap at X = 0).
	// Patch covers X in [-100, 100], Y in [200, 400]; High2 covers X in [-25, 25], Y in [250, 350].
	const FGuid LowId = FGuid::NewGuid();
	const FGuid HighId = FGuid::NewGuid();
	const FGuid PatchId = FGuid::NewGuid();
	const FGuid HighInPatchId = FGuid::NewGuid();

	TArray<FComposableCameraMeshLayerDefinition> Definitions;
	Definitions.SetNum(4);
	Definitions[0].LayerId = LowId;
	Definitions[0].Name = TEXT("LowPriorityZone");
	Definitions[0].Priority = 0;
	Definitions[0].Profile = LowProfile.Get();

	Definitions[1].LayerId = HighId;
	Definitions[1].Name = TEXT("HighPriorityZone");
	Definitions[1].Priority = 10;
	Definitions[1].Profile = HighProfile.Get();

	Definitions[2].LayerId = PatchId;
	Definitions[2].Name = TEXT("GlobalPatchZone");
	Definitions[2].Priority = 5;
	Definitions[2].Profile = PatchProfile.Get();

	Definitions[3].LayerId = HighInPatchId;
	Definitions[3].Name = TEXT("NestedCameraInPatchZone");
	Definitions[3].Priority = 10;
	Definitions[3].Profile = HighProfile.Get();

	FComposableCameraMeshSurfaceAuthoringData Authoring;
	AddBatch1MeshQuad(Authoring, LowId, -50.f, 100.f, -50.f, 50.f);
	AddBatch1MeshQuad(Authoring, HighId, -100.f, 50.f, -50.f, 50.f);
	AddBatch1MeshQuad(Authoring, PatchId, -100.f, 100.f, 200.f, 400.f);
	AddBatch1MeshQuad(Authoring, HighInPatchId, -25.f, 25.f, 250.f, 350.f);

	AComposableCameraMeshSurfaceStorageActor* Storage =
		TestWorld.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	Storage->SetAuthoringData(Definitions, Authoring);
	Storage->DispatchBeginPlay();

	FComposableCameraMeshGroundQueryParams QueryParams;
	QueryParams.SurfaceTolerance = 25.f;

	// Step 1: Enter High alone at (-80, 0, 0).
	TestTrue(TEXT("Hit High alone"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(-80.0, 0.0, 0.0)), QueryParams));
	UComposableCameraInstance* HighInstance = TestWorld.PCM->GetRunningCamera();
	if (!TestTrue(TEXT("Entering High activates High camera"), HighInstance && HighInstance != BaseCamera))
	{
		return false;
	}

	// Step 2: Walk into overlap (0, 0, 0) where BOTH High (Priority=10) and Low (Priority=0) match.
	// QueryMeshLayers must sort High first despite Low being row 0, and High MUST stay at stack top!
	TArray<FComposableCameraMeshLayerQueryResult> OverlapQuery;
	TestTrue(TEXT("Overlap query hits both layers"),
		Subsystem->QueryMeshLayers(MakeBatch1GroundHit(*FloorComp, FVector(0.0, 0.0, 0.0)), QueryParams, OverlapQuery));
	if (!TestEqual(TEXT("Two layers matched in overlap"), OverlapQuery.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("Explicit Priority=10 sorts High above row-0 Priority=0 Low"),
		OverlapQuery[0].LayerId == HighId && OverlapQuery[1].LayerId == LowId);

	TestTrue(TEXT("Update in overlap"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(0.0, 0.0, 0.0)), QueryParams));
	TestTrue(TEXT("High camera stays active at stack top without hijack by newly entered Low"),
		TestWorld.PCM->GetRunningCamera() == HighInstance);

	// Step 3: Walk out of High into Low-only (80, 0, 0) -> High pops and already-entered Low takes over seamlessly!
	TestTrue(TEXT("Update in Low-only"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(80.0, 0.0, 0.0)), QueryParams));
	UComposableCameraInstance* LowInstance = TestWorld.PCM->GetRunningCamera();
	TestTrue(TEXT("Exiting High promotes already-entered Low camera"),
		LowInstance && LowInstance != HighInstance && LowInstance != BaseCamera);

	// Step 4: Walk outside all layers (500, 0, 0) -> Base gameplay camera resumes.
	TestFalse(TEXT("Outside all layers"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(500.0, 0.0, 0.0)), QueryParams));
	TestTrue(TEXT("Exiting Low restores Base gameplay camera"), TestWorld.PCM->GetRunningCamera() == BaseCamera);

	// ML-R2: Enter Patch zone (-80, 300, 0), then walk through nested CameraType zone (0, 300, 0) and back out to (-80, 300, 0).
	TestTrue(TEXT("Enter GlobalPatchZone"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(-80.0, 300.0, 0.0)), QueryParams));
	TestEqual(TEXT("Global Patch registered on PCM GlobalPatchManager"),
		TestWorld.PCM->GetGlobalPatchManager()->GetActivePatchCount(), 1);

	TestTrue(TEXT("Enter nested CameraType zone inside GlobalPatchZone"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(0.0, 300.0, 0.0)), QueryParams));
	TestEqual(TEXT("Global Patch survives temporary CameraType context push"),
		TestWorld.PCM->GetGlobalPatchManager()->GetActivePatchCount(), 1);

	TestTrue(TEXT("Exit nested CameraType zone while remaining inside GlobalPatchZone"),
		Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(-80.0, 300.0, 0.0)), QueryParams));
	TestEqual(TEXT("Global Patch survives temporary CameraType context pop"),
		TestWorld.PCM->GetGlobalPatchManager()->GetActivePatchCount(), 1);

	Subsystem->UpdateMeshLayers(TestWorld.PC, MakeBatch1GroundHit(*FloorComp, FVector(500.0, 500.0, 0.0)), QueryParams);
	(void)TestWorld.PCM->GetGlobalPatchManager()->Apply(0.016f, FComposableCameraPose{});
	TestEqual(TEXT("Exiting GlobalPatchZone expires global Patch cleanly"),
		TestWorld.PCM->GetGlobalPatchManager()->GetActivePatchCount(), 0);

	return true;
}

// ============================================================================
// 4. NODE-01, NODE-02, NODE-03: Math & Screen-Space NaN / Whip / Back-Hemisphere safety
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1MathAndScreenSpaceSafetyTest,
	"ComposableCameraSystem.Batch1.MathAndScreenSpace.DegenerateSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1MathAndScreenSpaceSafetyTest::RunTest(const FString& /*Parameters*/)
{
	// NODE-01: Power-iteration eigenvector with pure-Yaw (.X == 0) rotations must never divide 0/0.
	{
		TArray<FRotator> PureYawRotations = {
			FRotator(0.0, 90.0, 0.0),
			FRotator(0.0, -90.0, 0.0)
		};
		TArray<float> Weights = { 0.5f, 0.5f };

		const auto [AvgRot, EigenVec] = ComposableCameraSystem::MatrixInterpRotation(
			PureYawRotations,
			Weights,
			FVector4(0.0, 0.0, 1.0, 0.0)); // Seed with .X == 0!
		TestFalse(TEXT("Pure-Yaw MatrixInterpRotation contains no NaN"),
			AvgRot.ContainsNaN() || EigenVec.ContainsNaN());
	}

	// NODE-02: ScreenX == 0 vertical pitch saturation & degenerate zero AspectRatio / TanHalfHOR safety.
	{
		// Direction in SW quadrant (Yaw = -135 deg) with extreme vertical C forcing T == 1 saturation at ScreenX == 0:
		const FVector SteepDirection(-100.0, -100.0, 5000.0);
		const auto [SolvedPitch, SolvedYaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
			/*TanHalfHOR=*/1.0f,
			/*AspectRatio=*/1.7777778f,
			SteepDirection,
			/*ScreenX=*/0.f,
			/*ScreenY=*/0.4f,
			/*FallbackYaw=*/-135.f);
		TestTrue(TEXT("Solved screen-target Pitch/Yaw are finite"),
			FMath::IsFinite(SolvedPitch) && FMath::IsFinite(SolvedYaw));
		TestTrue(TEXT("ScreenX == 0 pitch saturation preserves target bearing (-135 deg) instead of whipping to 0 deg"),
			FMath::IsNearlyEqual(SolvedYaw, -135.f, 0.5f));

		const auto [DegPitch, DegYaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
			/*TanHalfHOR=*/0.f,
			/*AspectRatio=*/0.f,
			FVector(100.0, 50.0, 0.0),
			/*ScreenX=*/0.1f,
			/*ScreenY=*/-0.1f,
			/*FallbackYaw=*/60.f);
		TestTrue(TEXT("Zero AspectRatio / TanHalfHOR returns finite FallbackYaw"),
			FMath::IsFinite(DegPitch) && FMath::IsNearlyEqual(DegYaw, 60.f, 1e-3f));
	}

	// NODE-03: ScreenSpaceConstraintsNode & ScreenSpacePivotNode with target behind camera (X <= 0) & inverted bounds.
	{
		FBatch1TestWorldScope TestWorld(/*bSpawnPlayerAndPCM=*/false);
		AActor* BehindPivot = TestWorld.World->SpawnActor<AActor>();
		USceneComponent* Root = NewObject<USceneComponent>(BehindPivot);
		BehindPivot->SetRootComponent(Root);
		Root->RegisterComponent();
		BehindPivot->SetActorLocation(FVector(-350.0, 80.0, 40.0));

		FComposableCameraPose InPose;
		InPose.Position = FVector::ZeroVector;
		InPose.Rotation = FRotator::ZeroRotator;
		InPose.FieldOfView = 90.0;

		UComposableCameraScreenSpaceConstraintsNode* ConstraintsNode =
			NewObject<UComposableCameraScreenSpaceConstraintsNode>(TestWorld.World);
		ConstraintsNode->PivotActor = BehindPivot;
		ConstraintsNode->SafeZoneWidth = FVector2D(0.2, -0.2); // Inverted bounds
		ConstraintsNode->SafeZoneHeight = FVector2D(0.15, -0.15);

		ConstraintsNode->Method = EComposableCameraScreenSpaceMethod::Translate;
		FComposableCameraPose TransOut = InPose;
		ConstraintsNode->OnTickNode_Implementation(0.016f, InPose, TransOut);
		TestFalse(TEXT("ScreenSpaceConstraints Translation behind-camera pose is finite"),
			TransOut.Position.ContainsNaN() || TransOut.Rotation.ContainsNaN());

		ConstraintsNode->Method = EComposableCameraScreenSpaceMethod::Rotate;
		FComposableCameraPose RotOut = InPose;
		ConstraintsNode->OnTickNode_Implementation(0.016f, InPose, RotOut);
		TestFalse(TEXT("ScreenSpaceConstraints Rotation behind-camera pose is finite"),
			RotOut.Position.ContainsNaN() || RotOut.Rotation.ContainsNaN());

		UComposableCameraScreenSpacePivotNode* PivotNode =
			NewObject<UComposableCameraScreenSpacePivotNode>(TestWorld.World);
		PivotNode->PivotActor = BehindPivot;
		PivotNode->Method = EComposableCameraScreenSpaceMethod::Translate;
		FComposableCameraPose PivotTransOut = InPose;
		PivotNode->OnTickNode_Implementation(0.016f, InPose, PivotTransOut);
		TestFalse(TEXT("ScreenSpacePivot Translation behind-camera pose is finite"),
			PivotTransOut.Position.ContainsNaN() || PivotTransOut.Rotation.ContainsNaN());
	}

	return true;
}

// ============================================================================
// 5. NODE-04, NODE-05, NODE-08, NODE-09: ControlRotate, Filmback, Ortho & Subobject Pins
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1NodesAndSubobjectPinsTest,
	"ComposableCameraSystem.Batch1.Nodes.ControlRotateFilmbackOrthoAndSubobjectPins",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1NodesAndSubobjectPinsTest::RunTest(const FString& /*Parameters*/)
{
	// NODE-04: Frame-rate-independent 60Hz baseline scaling + [-89.9, 89.9] pole clamping without 180-deg flip.
	{
		UComposableCameraControlRotateNode* Node60 = NewObject<UComposableCameraControlRotateNode>();
		Node60->HorizontalSpeed = 1.f;
		Node60->VerticalSpeed = 1.f;
		Node60->HorizontalDamping = FVector2D::ZeroVector;
		Node60->VerticalDamping = FVector2D::ZeroVector;
		Node60->bInvertPitch = false;
		Node60->bScaleByDeltaTime = true;
		Node60->OnInitialize_Implementation();

		UComposableCameraControlRotateNode* Node120 = NewObject<UComposableCameraControlRotateNode>();
		Node120->HorizontalSpeed = 1.f;
		Node120->VerticalSpeed = 1.f;
		Node120->HorizontalDamping = FVector2D::ZeroVector;
		Node120->VerticalDamping = FVector2D::ZeroVector;
		Node120->bInvertPitch = false;
		Node120->bScaleByDeltaTime = true;
		Node120->OnInitialize_Implementation();

		FComposableCameraPose Pose60;
		for (int32 i = 0; i < 60; ++i)
		{
			Node60->ApplyRotationInput(1.f / 60.f, FVector2D(1.0, 0.0), Pose60, Pose60);
		}
		FComposableCameraPose Pose120;
		for (int32 i = 0; i < 120; ++i)
		{
			Node120->ApplyRotationInput(1.f / 120.f, FVector2D(1.0, 0.0), Pose120, Pose120);
		}
		TestTrue(TEXT("60 FPS and 120 FPS accumulate identical 60-deg Yaw over 1 second"),
			FMath::IsNearlyEqual(Pose60.Rotation.Yaw, 60.0, 1e-2)
			&& FMath::IsNearlyEqual(Pose60.Rotation.Yaw, Pose120.Rotation.Yaw, 1e-2));

		// Drive Pitch far past +90 zenith -> must clamp to 89.9 without Yaw/Roll 180-degree flip.
		FComposableCameraPose PolePose;
		PolePose.Rotation = FRotator(80.0, 25.0, 0.0);
		Node60->ApplyRotationInput(1.f, FVector2D(0.0, 5.0), PolePose, PolePose);
		TestTrue(TEXT("Pitch clamps cleanly to 89.9 deg at zenith"),
			FMath::IsNearlyEqual(PolePose.Rotation.Pitch, 89.9, 1e-3));
		TestTrue(TEXT("Yaw does not flip by 180 deg across zenith"),
			FMath::IsNearlyEqual(PolePose.Rotation.Yaw, 25.0, 1e-3));
		TestTrue(TEXT("Roll stays 0 across zenith"),
			FMath::IsNearlyEqual(PolePose.Rotation.Roll, 0.0, 1e-3));
	}

	// NODE-05 & NODE-08: Filmback Overscan percentage -> [0..1] fraction, and Enum value 0 pin resolution.
	{
		UComposableCameraTypeAsset* OpticsType = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());

		UComposableCameraFilmbackNode* Filmback = NewObject<UComposableCameraFilmbackNode>(OpticsType);
		Filmback->Overscan = 25.f;
		Filmback->bOverrideAspectRatioAxisConstraint = true;
		Filmback->AspectRatioAxisConstraint = EAspectRatioAxisConstraint::AspectRatio_MaintainXFOV; // non-zero template

		UComposableCameraOrthographicNode* Ortho = NewObject<UComposableCameraOrthographicNode>(OpticsType);
		Ortho->ProjectionMode = ECameraProjectionMode::Orthographic; // non-zero template (1)

		OpticsType->NodeTemplates.Add(Filmback);
		OpticsType->NodeTemplates.Add(Ortho);
		OpticsType->ExecutionOrder = { 0, 1 };

		// Expose both enum pins and pass Enum value 0 (MaintainYFOV == 0, Perspective == 0).
		FComposableCameraExposedParameter AxisParam;
		AxisParam.ParameterName = TEXT("AxisConstraint");
		AxisParam.PinType = EComposableCameraPinType::Enum;
		AxisParam.EnumType = StaticEnum<EAspectRatioAxisConstraint>();
		AxisParam.TargetNodeIndex = 0;
		AxisParam.TargetPinName = TEXT("AspectRatioAxisConstraint");
		OpticsType->ExposedParameters.Add(AxisParam);

		FComposableCameraExposedParameter ProjParam;
		ProjParam.ParameterName = TEXT("ProjMode");
		ProjParam.PinType = EComposableCameraPinType::Enum;
		ProjParam.EnumType = StaticEnum<ECameraProjectionMode::Type>();
		ProjParam.TargetNodeIndex = 1;
		ProjParam.TargetPinName = TEXT("ProjectionMode");
		OpticsType->ExposedParameters.Add(ProjParam);

		FComposableCameraParameterBlock Params;
		Params.SetEnum(TEXT("AxisConstraint"),
			static_cast<int64>(EAspectRatioAxisConstraint::AspectRatio_MaintainYFOV)); // 0!
		Params.SetEnum(TEXT("ProjMode"),
			static_cast<int64>(ECameraProjectionMode::Perspective)); // 0!

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(OpticsType, Params);
		Eval.Initialize(nullptr, GetTransientPackage());
		Eval.BeginPlayEvaluator();
		++GFrameCounter;
		const FComposableCameraPose OutPose = Eval.TickEvaluator(0.016f);

		TestTrue(TEXT("Filmback Overscan 25% converts to 0.25 pose fraction"),
			FMath::IsNearlyEqual(OutPose.Overscan, 0.25f, 1e-4f));
		TestTrue(TEXT("Filmback Enum value 0 (MaintainYFOV) resolves over non-zero template"),
			OutPose.AspectRatioAxisConstraint == EAspectRatioAxisConstraint::AspectRatio_MaintainYFOV);
		TestTrue(TEXT("OrthographicNode Enum value 0 (Perspective) resolves over Orthographic template"),
			OutPose.ProjectionMode == ECameraProjectionMode::Perspective);
	}

	// NODE-09: Dynamic per-tick subobject pin resolution + struct-nested subobjects + bitfield bool safety.
	{
		UComposableCameraTypeAsset* SubType = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraScalarMathNode* MathNode = NewObject<UComposableCameraScalarMathNode>(SubType);
		MathNode->Operation = EComposableCameraScalarOperation::Add;
		MathNode->A = 3.f;
		MathNode->B = 1.f; // Publishes Result = 4.f on Frame 1

		UComposableCameraBatch1SubobjectTestNode* TargetNode =
			NewObject<UComposableCameraBatch1SubobjectTestNode>(SubType);
		TargetNode->OptionalOffsetZ = 10.f;
		TargetNode->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(TargetNode);
		TargetNode->SubConfig->bFlagA = false;
		TargetNode->SubConfig->bFlagB = true;
		TargetNode->SubConfig->Gain = 1.f;
		TargetNode->NestedWrapper.InnerSubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(TargetNode);
		TargetNode->NestedWrapper.InnerSubConfig->Gain = 1.f;

		SubType->NodeTemplates.Add(MathNode);
		SubType->NodeTemplates.Add(TargetNode);
		SubType->ExecutionOrder = { 0, 1 };

		// Wire MathNode.Result -> TargetNode's SubConfig.Gain AND NestedWrapper.InnerSubConfig.Gain.
		FComposableCameraPinConnection ConnDirect;
		ConnDirect.SourceNodeIndex = 0;
		ConnDirect.SourcePinName = TEXT("Result");
		ConnDirect.TargetNodeIndex = 1;
		ConnDirect.TargetPinName = TEXT("SubConfig.Gain");
		SubType->PinConnections.Add(ConnDirect);

		FComposableCameraPinConnection ConnNested;
		ConnNested.SourceNodeIndex = 0;
		ConnNested.SourcePinName = TEXT("Result");
		ConnNested.TargetNodeIndex = 1;
		ConnNested.TargetPinName = TEXT("NestedWrapper.InnerSubConfig.Gain");
		SubType->PinConnections.Add(ConnNested);

		// Expose SubConfig.bFlagA as a Bool parameter to verify adjacent bitfield bFlagB is NOT clobbered.
		FComposableCameraExposedParameter BitFlagParam;
		BitFlagParam.ParameterName = TEXT("EnableFlagA");
		BitFlagParam.PinType = EComposableCameraPinType::Bool;
		BitFlagParam.TargetNodeIndex = 1;
		BitFlagParam.TargetPinName = TEXT("SubConfig.bFlagA");
		SubType->ExposedParameters.Add(BitFlagParam);

		FComposableCameraParameterBlock SubParams;
		SubParams.SetBool(TEXT("EnableFlagA"), true);

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(SubType, SubParams);
		Eval.Initialize(nullptr, GetTransientPackage());
		Eval.BeginPlayEvaluator();

		++GFrameCounter;
		const FComposableCameraPose Frame1Pose = Eval.TickEvaluator(0.016f);
		UComposableCameraBatch1SubobjectTestNode* LiveTarget =
			Cast<UComposableCameraBatch1SubobjectTestNode>(Eval.CameraNodes[1]);
		if (!TestTrue(TEXT("Live nodes instantiated"), LiveTarget && LiveTarget->SubConfig
			&& LiveTarget->NestedWrapper.InnerSubConfig))
		{
			return false;
		}

		TestTrue(TEXT("Frame 1 dynamic wire resolves SubConfig.Gain = 4.0 -> Z = 40.0"),
			FMath::IsNearlyEqual(Frame1Pose.Position.Z, 40.0, 1e-3));
		TestTrue(TEXT("Frame 1 struct-nested subobject pin resolves InnerSubConfig.Gain = 4.0"),
			FMath::IsNearlyEqual(LiveTarget->NestedWrapper.InnerSubConfig->Gain, 4.f, 1e-3f));
		TestTrue(TEXT("Bitfield bFlagA updated to true"), LiveTarget->SubConfig->bFlagA != 0);
		TestTrue(TEXT("Adjacent bitfield bFlagB preserved as true (not clobbered by raw byte write)"),
			LiveTarget->SubConfig->bFlagB != 0);
	}

	// Verify multi-frame dynamic subobject pin update via live ApplyParameterInputs across ticks!
	{
		UComposableCameraTypeAsset* DynSubType = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraScalarMathNode* MathNode = NewObject<UComposableCameraScalarMathNode>(DynSubType);
		MathNode->Operation = EComposableCameraScalarOperation::Add;
		MathNode->A = 2.f;
		MathNode->B = 0.f;

		UComposableCameraBatch1SubobjectTestNode* TargetNode =
			NewObject<UComposableCameraBatch1SubobjectTestNode>(DynSubType);
		TargetNode->OptionalOffsetZ = 10.f;
		TargetNode->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(TargetNode);

		DynSubType->NodeTemplates.Add(MathNode);
		DynSubType->NodeTemplates.Add(TargetNode);
		DynSubType->ExecutionOrder = { 0, 1 };

		FComposableCameraExposedParameter InputAParam;
		InputAParam.ParameterName = TEXT("LiveGain");
		InputAParam.PinType = EComposableCameraPinType::Float;
		InputAParam.TargetNodeIndex = 0;
		InputAParam.TargetPinName = TEXT("A");
		DynSubType->ExposedParameters.Add(InputAParam);

		FComposableCameraPinConnection PinConn;
		PinConn.SourceNodeIndex = 0;
		PinConn.SourcePinName = TEXT("Result");
		PinConn.TargetNodeIndex = 1;
		PinConn.TargetPinName = TEXT("SubConfig.Gain");
		DynSubType->PinConnections.Add(PinConn);

		FComposableCameraParameterBlock Frame1Params;
		Frame1Params.SetFloat(TEXT("LiveGain"), 2.f);

		FComposableCameraEvaluator Eval;
		Eval.BuildFromTypeAsset(DynSubType, Frame1Params);
		Eval.Initialize(nullptr, GetTransientPackage());
		Eval.BeginPlayEvaluator();

		++GFrameCounter;
		const FComposableCameraPose PoseF1 = Eval.TickEvaluator(0.016f);
		TestTrue(TEXT("Frame 1 LiveGain=2.0 drives SubConfig.Gain=2.0 -> Z=20.0"),
			FMath::IsNearlyEqual(PoseF1.Position.Z, 20.0, 1e-3));

		if (TestTrue(TEXT("RuntimeDataBlock exists"), Eval.OwnedRuntimeDataBlock.IsValid()))
		{
			FComposableCameraParameterBlock Frame2Params;
			Frame2Params.SetFloat(TEXT("LiveGain"), 5.5f);
			DynSubType->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, Frame2Params);

			++GFrameCounter;
			Eval.ForcePoses(FTransform::Identity);
			const FComposableCameraPose PoseF2 = Eval.TickEvaluator(0.016f);
			TestTrue(TEXT("Frame 2 LiveGain=5.5 updates SubConfig.Gain per-tick -> Z=55.0"),
				FMath::IsNearlyEqual(PoseF2.Position.Z, 55.0, 1e-3));
		}
	}

	return true;
}

// ============================================================================
// 6. NODE-06 & NODE-07: CollisionPush self-ignore & OcclusionFade non-Pawn proximity
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1CollisionAndOcclusionTest,
	"ComposableCameraSystem.Batch1.CollisionAndOcclusion.SelfIgnoreAndNonPawnProximity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1CollisionAndOcclusionTest::RunTest(const FString& /*Parameters*/)
{
	FBatch1TestWorldScope TestWorld(/*bSpawnPlayerAndPCM=*/false);

	// NODE-06: Pivot actor with blocking collision sphere must NOT self-hit and pull camera to pivot origin.
	{
		AActor* PivotWithCollision = TestWorld.World->SpawnActor<AActor>();
		USphereComponent* BlockingSphere = NewObject<USphereComponent>(PivotWithCollision);
		BlockingSphere->InitSphereRadius(60.f);
		BlockingSphere->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		BlockingSphere->SetCollisionResponseToAllChannels(ECR_Block);
		PivotWithCollision->SetRootComponent(BlockingSphere);
		BlockingSphere->RegisterComponent();
		PivotWithCollision->SetActorLocation(FVector::ZeroVector);

		UComposableCameraCollisionPushNode* CollisionNode =
			NewObject<UComposableCameraCollisionPushNode>(TestWorld.World);
		CollisionNode->PivotActor = PivotWithCollision;
		CollisionNode->TraceCollisionChannel = UEngineTypes::ConvertToTraceType(ECC_Camera);
		CollisionNode->SelfCollisionChannel = UEngineTypes::ConvertToTraceType(ECC_Camera);
		CollisionNode->OnInitialize_Implementation();

		FComposableCameraPose DesiredPose;
		DesiredPose.Position = FVector(-300.0, 0.0, 0.0);
		DesiredPose.Rotation = FRotator::ZeroRotator;

		FComposableCameraPose OutPose = DesiredPose;
		CollisionNode->OnTickNode_Implementation(0.016f, DesiredPose, OutPose);
		TestTrue(TEXT("CollisionPushNode ignores PivotActor's own blocking collision and preserves -300 arm"),
			OutPose.Position.Equals(DesiredPose.Position, 1.0));
	}

	// NODE-07: OcclusionFadeNode with non-APawn ProximityActorClass (AStaticMeshActor) detects & restores material.
	{
		UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		UMaterialInterface* BaseMat = UMaterial::GetDefaultMaterial(MD_Surface);
		UMaterialInterface* FadeMat = LoadObject<UMaterialInterface>(
			nullptr, TEXT("/Engine/EngineMaterials/WorldGridMaterial.WorldGridMaterial"));
		if (CubeMesh && BaseMat && FadeMat && FadeMat != BaseMat)
		{
			AStaticMeshActor* PropActor = TestWorld.World->SpawnActor<AStaticMeshActor>();
			UStaticMeshComponent* MeshComp = PropActor->GetStaticMeshComponent();
			MeshComp->SetMobility(EComponentMobility::Movable);
			MeshComp->SetStaticMesh(CubeMesh);
			MeshComp->SetMaterial(0, BaseMat);
			MeshComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			MeshComp->SetCollisionObjectType(ECC_WorldDynamic);
			MeshComp->SetCollisionResponseToAllChannels(ECR_Block);
			MeshComp->UpdateBounds();
			PropActor->SetActorLocation(FVector(20.0, 0.0, 0.0));

			UComposableCameraOcclusionFadeNode* FadeNode =
				NewObject<UComposableCameraOcclusionFadeNode>(TestWorld.World);
			FadeNode->OcclusionMaterial = FadeMat;
			FadeNode->bFadeOccluders = false;
			FadeNode->bFadeNearbyActors = true;
			FadeNode->ProximityRadius = 150.f;
			FadeNode->ProximityActorClass = AStaticMeshActor::StaticClass(); // Not an APawn!
			FadeNode->OnInitialize_Implementation();

			FComposableCameraPose CamPose;
			CamPose.Position = FVector::ZeroVector;
			FComposableCameraPose OutPose = CamPose;
			FadeNode->OnTickNode_Implementation(0.016f, CamPose, OutPose);

			UMaterialInterface* InstalledMat = MeshComp->GetMaterial(0);
			UMaterialInstanceDynamic* InstalledMID = Cast<UMaterialInstanceDynamic>(InstalledMat);
			TestTrue(TEXT("Non-APawn AStaticMeshActor within ProximityRadius receives fade override"),
				InstalledMat == FadeMat || (InstalledMID && InstalledMID->Parent == FadeMat));

			FadeNode->OnEvaluationStopped();
			TestTrue(TEXT("OnEvaluationStopped restores original BaseMat cleanly"),
				MeshComp->GetMaterial(0) == BaseMat);
		}
	}

	return true;
}

// ============================================================================
// 7. TRAN-01, PTCH-01..03, ACT-01..02, SEQ-01
// ============================================================================

namespace
{
	UComposableCameraTypeAsset* MakeBatch1FixedZTypeAsset(float FixedZ)
	{
		UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraBatch1SubobjectTestNode* Node = NewObject<UComposableCameraBatch1SubobjectTestNode>(TypeAsset);
		Node->OptionalOffsetZ = FixedZ;
		Node->bOverwritePosition = true;
		TypeAsset->NodeTemplates.Add(Node);
		TypeAsset->ExecutionOrder.Add(0);
		return TypeAsset;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch1TransitionsPatchesActionsSequencerTest,
	"ComposableCameraSystem.Batch1.TransitionsPatchesActionsAndSequencer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch1TransitionsPatchesActionsSequencerTest::RunTest(const FString& /*Parameters*/)
{
	// TRAN-01: InertializedTransition with zero TransitionTime / zero DeltaTime / zero CurveShape produces zero NaNs.
	{
		UComposableCameraInertializedTransition* Trans = NewObject<UComposableCameraInertializedTransition>();
		Trans->SetTransitionTime(0.f);
		Trans->AdditiveCurve = NewObject<UCurveFloat>();
		Trans->AdditiveCurveShape = 0.f;

		FComposableCameraPose SrcPose;
		SrcPose.Position = FVector(1000.0, 2000.0, 300.0);
		SrcPose.Rotation = FRotator(10.0, 170.0, 0.0);

		FComposableCameraPose TgtPose;
		TgtPose.Position = FVector(1200.0, 1800.0, 350.0);
		TgtPose.Rotation = FRotator(-5.0, -170.0, 0.0);

		Trans->ResetTransitionState();
		const FComposableCameraPose OutZero = Trans->Evaluate(0.f, SrcPose, TgtPose);
		TestFalse(TEXT("InertializedTransition zero-time / zero-dt evaluation is NaN-free"),
			OutZero.Position.ContainsNaN() || OutZero.Rotation.ContainsNaN());
	}

	// PTCH-01, PTCH-02, PTCH-03: PatchManager BeginPlayEvaluator + OwningPCM + RemainCondition + ReferenceLeaf live Patch.
	{
		TGuardValue<TArray<FName>> ContextsGuard(
			GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
			TArray<FName>{ TEXT("PatchCtxA"), TEXT("PatchCtxB") });

		FBatch1TestWorldScope TestWorld;
		if (!TestTrue(TEXT("World & PCM valid"), TestWorld.PC && TestWorld.PCM))
		{
			return false;
		}

		UComposableCameraTypeAsset* CamTypeA = MakeBatch1FixedZTypeAsset(100.f);
		TestWorld.PCM->ActivateNewCameraFromTypeAsset(
			CamTypeA, nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("PatchCtxA"));

		// Patch asset with BeginPlay compute node seeding SeededVar = 48.0, additive camera node OptionalOffsetZ = 12.0 (+60.0 Z),
		// and instanced UComposableCameraTestPatchCondition.
		UComposableCameraPatchTypeAsset* PatchAsset = NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage());
		PatchAsset->DefaultEnterDuration = 0.f;
		PatchAsset->DefaultExitDuration = 0.5f;
		PatchAsset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Condition);

		FComposableCameraInternalVariable SeededVar;
		SeededVar.VariableGuid = FGuid::NewGuid();
		SeededVar.VariableName = TEXT("SeededVar");
		SeededVar.VariableType = EComposableCameraPinType::Float;
		SeededVar.InitialValueString = TEXT("0.0");
		PatchAsset->InternalVariables.Add(SeededVar);

		UComposableCameraBatch1TestComputeNode* ComputeTemplate =
			NewObject<UComposableCameraBatch1TestComputeNode>(PatchAsset);
		ComputeTemplate->PublishedOffset = 48.f;
		PatchAsset->ComputeNodeTemplates.Add(ComputeTemplate);
		PatchAsset->ComputeExecutionOrder.Add(0);

		UComposableCameraBatch1SubobjectTestNode* PatchNodeTemplate =
			NewObject<UComposableCameraBatch1SubobjectTestNode>(PatchAsset);
		PatchNodeTemplate->OptionalOffsetZ = 12.f;
		PatchNodeTemplate->bOverwritePosition = false;
		PatchAsset->NodeTemplates.Add(PatchNodeTemplate);
		PatchAsset->ExecutionOrder.Add(0);

		UComposableCameraTestPatchCondition* CondTemplate =
			NewObject<UComposableCameraTestPatchCondition>(PatchAsset);
		CondTemplate->bAllowRemain = true;
		PatchAsset->RemainCondition = CondTemplate;

		UComposableCameraDirector* DirA = TestWorld.PCM->GetContextStack()->GetDirectorForContext(TEXT("PatchCtxA"));
		UComposableCameraPatchManager* PatchMgrA = DirA ? DirA->GetPatchManager() : nullptr;
		if (!TestNotNull(TEXT("Context A PatchManager exists"), PatchMgrA))
		{
			return false;
		}

		TStrongObjectPtr<UComposableCameraPatchHandle> Handle(
			PatchMgrA->AddPatch(PatchAsset, FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
		if (!TestTrue(TEXT("Patch added to Context A"), Handle.IsValid() && Handle->GetInstance() != nullptr))
		{
			return false;
		}

		UComposableCameraPatchInstance* PatchInst = Handle->GetInstance();
		TestTrue(TEXT("PTCH-02: OwningPCM propagated into Patch evaluator nodes"),
			PatchInst->Evaluator.IsValid()
			&& PatchInst->Evaluator->CameraNodes.Num() == 1
			&& PatchInst->Evaluator->CameraNodes[0]->GetOwningPlayerCameraManager() == TestWorld.PCM);

		++GFrameCounter;
		TestWorld.PCM->UpdateCamera(0.016f);
		TestTrue(TEXT("PTCH-02: BeginPlay compute chain + Patch node raise Z from 100 to 160 (100 + 12 + 48)"),
			FMath::IsNearlyEqual(TestWorld.PCM->GetCameraCacheView().Location.Z, 160.0, 1e-2));

		UComposableCameraTestPatchCondition* LiveCond =
			Cast<UComposableCameraTestPatchCondition>(PatchInst->ConditionInstance);
		if (!TestNotNull(TEXT("PTCH-03: RemainCondition duplicated per PatchInstance"), LiveCond))
		{
			return false;
		}
		TestTrue(TEXT("PTCH-03: Duplicated condition is distinct from asset template and has valid World"),
			LiveCond != CondTemplate && LiveCond->EvalCount > 0 && LiveCond->bSawValidWorld);

		// PTCH-01: Push Context B at Z = 200 with controllable transition (BlendFactor = 0.0 -> 100% ReferenceLeaf source!).
		UComposableCameraTypeAsset* CamTypeB = MakeBatch1FixedZTypeAsset(200.f);
		UComposableCameraTransitionDataAsset* HoldSourceTransAsset =
			NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage());
		UComposableCameraTestTransition* HoldSourceTrans =
			NewObject<UComposableCameraTestTransition>(HoldSourceTransAsset);
		HoldSourceTrans->BlendFactor = 0.f; // 100% source pose
		HoldSourceTransAsset->Transition = HoldSourceTrans;

		TestWorld.PCM->ActivateNewCameraFromTypeAsset(
			CamTypeB, HoldSourceTransAsset, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("PatchCtxB"));
		++GFrameCounter;
		TestWorld.PCM->UpdateCamera(0.016f);
		TestTrue(TEXT("PTCH-01: Unfrozen ReferenceLeaf keeps Context A's Patch alive during inter-context blend (Z == 160, not 100)"),
			FMath::IsNearlyEqual(TestWorld.PCM->GetCameraCacheView().Location.Z, 160.0, 1e-2));

		// Flip LiveCond->bAllowRemain = false -> Patch transitions to Exiting cleanly!
		LiveCond->bAllowRemain = false;
		++GFrameCounter;
		TestWorld.PCM->UpdateCamera(0.016f);
		TestTrue(TEXT("PTCH-03: Returning false from RemainCondition transitions Patch to Exiting"),
			Handle->GetPhase() == EComposableCameraPatchPhase::Exiting);
	}

	// ACT-01 & ACT-02: MoveToAction stateful convergence, ExpireAction on Condition-only, bOnlyForCurrentCamera retirement cleanup.
	{
		TGuardValue<TArray<FName>> ContextsGuard(
			GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
			TArray<FName>{ TEXT("ActionCtx") });

		FBatch1TestWorldScope TestWorld;
		if (!TestTrue(TEXT("Action test PCM valid"), TestWorld.PC && TestWorld.PCM))
		{
			return false;
		}

		// Upstream node forces Position = (0, 0, 0) every tick! PostCameraTick MoveToAction must still converge to (100, 0, 0).
		UComposableCameraTypeAsset* FixedPosType = MakeBatch1FixedZTypeAsset(0.f);
		TestWorld.PCM->ActivateNewCameraFromTypeAsset(
			FixedPosType, nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("ActionCtx"));
		++GFrameCounter;
		TestWorld.PCM->UpdateCamera(0.016f);

		UComposableCameraMoveToAction* MoveAction = Cast<UComposableCameraMoveToAction>(
			TestWorld.PCM->AddCameraAction(UComposableCameraMoveToAction::StaticClass(), /*bOnlyForCurrentCamera=*/true));
		if (!TestNotNull(TEXT("MoveToAction created"), MoveAction))
		{
			return false;
		}
		MoveAction->ExecutionType = EComposableCameraActionExecutionType::PostCameraTick;
		MoveAction->ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
		MoveAction->TargetPosition = FVector(100.0, 0.0, 0.0);
		MoveAction->MoveSpeed = 10.f;

		double LastX = 0.0;
		for (int32 Step = 0; Step < 40 && TestWorld.PCM->GetCameraActions().Contains(MoveAction); ++Step)
		{
			++GFrameCounter;
			TestWorld.PCM->UpdateCamera(0.05f);
			if (TestWorld.PCM->GetCameraActions().Contains(MoveAction))
			{
				const double CurX = TestWorld.PCM->GetCameraCacheView().Location.X;
				TestTrue(TEXT("MoveToAction advances monotonically despite upstream SetPosition(0,0,0)"), CurX >= LastX - 1e-4);
				LastX = CurX;
			}
		}
		TestTrue(TEXT("MoveToAction converges onto TargetPosition X=100"), LastX > 99.0);
		TestFalse(TEXT("MoveToAction auto-expires on arrival at TargetPosition"),
			TestWorld.PCM->GetCameraActions().Contains(MoveAction));

		// Condition-only action manual ExpireAction() + bOnlyForCurrentCamera auto-cleanup on camera switch.
		UComposableCameraTestConditionOnlyZeroDurationAction* CondAction =
			Cast<UComposableCameraTestConditionOnlyZeroDurationAction>(
				TestWorld.PCM->AddCameraAction(
					UComposableCameraTestConditionOnlyZeroDurationAction::StaticClass(),
					/*bOnlyForCurrentCamera=*/false));
		if (TestNotNull(TEXT("Condition-only action added"), CondAction))
		{
			TestTrue(TEXT("Condition-only action initially executable"), CondAction->OnCanExecute(0.016f));
			CondAction->ExpireAction();
			TestFalse(TEXT("ACT-02: ExpireAction immediately stops Condition-only action"), CondAction->OnCanExecute(0.016f));
		}

		UComposableCameraTestConditionOnlyZeroDurationAction* ScopedAction =
			Cast<UComposableCameraTestConditionOnlyZeroDurationAction>(
				TestWorld.PCM->AddCameraAction(
					UComposableCameraTestConditionOnlyZeroDurationAction::StaticClass(),
					/*bOnlyForCurrentCamera=*/true));
		if (TestNotNull(TEXT("Camera-scoped action added"), ScopedAction))
		{
			// Hard-cut to a second camera in ActionCtx -> retires first camera -> ScopedAction must auto-expire on next tick!
			TestWorld.PCM->ActivateNewCameraFromTypeAsset(
				FixedPosType, nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("ActionCtx"));
			++GFrameCounter;
			TestWorld.PCM->UpdateCamera(0.016f);
			TestFalse(TEXT("ACT-02: bOnlyForCurrentCamera action auto-removed when its camera retires"),
				TestWorld.PCM->GetCameraActions().Contains(ScopedAction));
		}
	}

	// SEQ-01: SequencerPatchOverlay rebuilds Evaluator when Section->PatchAsset swaps or recompiles.
	{
		FBatch1TestWorldScope TestWorld(/*bSpawnPlayerAndPCM=*/false);
		AActor* HostActor = TestWorld.World->SpawnActor<AActor>();
		UCineCameraComponent* CineCam = NewObject<UCineCameraComponent>(HostActor);
		HostActor->SetRootComponent(CineCam);
		CineCam->RegisterComponent();

		UComposableCameraLevelSequenceComponent* LSComp =
			NewObject<UComposableCameraLevelSequenceComponent>(HostActor);
		LSComp->OutputCineCameraComponent = CineCam;

		UComposableCameraTypeAsset* BaseLSType = MakeBatch1FixedZTypeAsset(100.f);
		LSComp->TypeAssetReference.TypeAsset = BaseLSType;
		LSComp->RegisterComponent();
		LSComp->SetEvaluationEnabled(true);

		UComposableCameraPatchTypeAsset* Patch1 = NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage());
		UComposableCameraBatch1SubobjectTestNode* Node1 = NewObject<UComposableCameraBatch1SubobjectTestNode>(Patch1);
		Node1->OptionalOffsetZ = 25.f;
		Patch1->NodeTemplates.Add(Node1);
		Patch1->ExecutionOrder.Add(0);

		UComposableCameraPatchTypeAsset* Patch2 = NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage());
		UComposableCameraBatch1SubobjectTestNode* Node2 = NewObject<UComposableCameraBatch1SubobjectTestNode>(Patch2);
		Node2->OptionalOffsetZ = 90.f;
		Patch2->NodeTemplates.Add(Node2);
		Patch2->ExecutionOrder.Add(0);

		UMovieSceneComposableCameraPatchSection* Section =
			NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage());
		Section->PatchAsset = Patch1;

		LSComp->SetSequencerPatchOverlay(Section, FComposableCameraParameterBlock{}, 1.f);
		++GFrameCounter;
		LSComp->TickComponent(0.016f, LEVELTICK_All, nullptr);
		TestTrue(TEXT("SEQ-01: Patch1 overlay evaluates Z = 125 (100 + 25)"),
			FMath::IsNearlyEqual(CineCam->GetComponentLocation().Z, 125.0, 1e-2));

		// Swap Section->PatchAsset in place to Patch2 -> must rebuild Overlay.Evaluator!
		Section->PatchAsset = Patch2;
		LSComp->SetSequencerPatchOverlay(Section, FComposableCameraParameterBlock{}, 1.f);
		++GFrameCounter;
		LSComp->TickComponent(0.016f, LEVELTICK_All, nullptr);
		TestTrue(TEXT("SEQ-01: Swapping Section->PatchAsset rebuilds overlay evaluator -> Z = 190 (100 + 90)"),
			FMath::IsNearlyEqual(CineCam->GetComponentLocation().Z, 190.0, 1e-2));

		// Mutate Patch2 node template and rebuild (bumps EvaluationRevision) -> must rebuild Overlay.Evaluator!
		Node2->OptionalOffsetZ = 150.f;
		Patch2->Build(/*bLogResult=*/false);
		LSComp->SetSequencerPatchOverlay(Section, FComposableCameraParameterBlock{}, 1.f);
		++GFrameCounter;
		LSComp->TickComponent(0.016f, LEVELTICK_All, nullptr);
		TestTrue(TEXT("SEQ-01: Bumping PatchAsset EvaluationRevision rebuilds overlay evaluator -> Z = 250 (100 + 150)"),
			FMath::IsNearlyEqual(CineCam->GetComponentLocation().Z, 250.0, 1e-2));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
