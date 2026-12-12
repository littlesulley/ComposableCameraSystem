// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace ComposableCameraBatch9MeshRuntimeTestsPrivate
{
	struct FBatch9MeshWorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch9MeshWorldScope(bool bSpawnPlayerAndPCM = true)
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = TArray<FName>{ TEXT("Gameplay") };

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

		virtual ~FBatch9MeshWorldScope() override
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
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			Settings->ContextNames = OriginalContextNames;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(World);
			Collector.AddReferencedObject(PC);
			Collector.AddReferencedObject(PCM);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FBatch9MeshWorldScope");
		}
	};

	static void AddAuthoringQuad(
		FComposableCameraMeshSurfaceAuthoringData& Source,
		const FGuid& LayerId,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z)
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

	static void AddRuntimeQuad(
		FComposableCameraMeshSurfaceRuntimeData& Data,
		int32 LayerIndex,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z)
	{
		const int32 Base = Data.Vertices.Num();
		Data.Vertices.Append({
			FVector3f(MinX, MinY, Z),
			FVector3f(MaxX, MinY, Z),
			FVector3f(MaxX, MaxY, Z),
			FVector3f(MinX, MaxY, Z)
		});
		Data.Indices.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
		Data.TriangleLayerIndices.Append({ LayerIndex, LayerIndex });
	}

	static UComposableCameraMeshProfile* MakeCameraMeshProfile(const FVector& CameraOffset)
	{
		UComposableCameraMeshProfile* Profile = NewObject<UComposableCameraMeshProfile>(GetTransientPackage());
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(Profile);
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(TypeAsset);
		OffsetNode->CameraOffset = CameraOffset;
		TypeAsset->NodeTemplates.Add(OffsetNode);
		TypeAsset->ExecutionOrder.Add(0);
		TypeAsset->Build(false);
		Profile->Camera.CameraType = TypeAsset;
		return Profile;
	}
}

// ============================================================================
// 1. Multi-Elevation Layer Not Shadowed By Upper Triangle During Hysteresis
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9MultiElevationLayerHysteresisTest,
	"ComposableCameraSystem.Batch9.MeshCamera.MultiElevationLayerNotShadowedByUpperTriangleDuringHysteresis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9MultiElevationLayerHysteresisTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch9MeshRuntimeTestsPrivate;

	// Part A: Low-level QueryLocalRayLayers BVH & Linear parity with PreferredRayDistance.
	{
		TArray<FComposableCameraMeshLayerDefinition> Layers;
		Layers.SetNum(3);
		for (int32 Idx = 0; Idx < 3; ++Idx)
		{
			Layers[Idx].LayerId = FGuid::NewGuid();
			Layers[Idx].bEnabled = true;
		}

		FComposableCameraMeshSurfaceRuntimeData Linear;
		// Place Layer 1's upper triangle (Z = +25) BEFORE its exact ground triangle (Z = 0)
		// so visit order cannot mask shadowing bugs.
		AddRuntimeQuad(Linear, 1, -100.f, 100.f, -100.f, 100.f, 25.f);
		AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, 0.f);
		AddRuntimeQuad(Linear, 1, -100.f, 100.f, -100.f, 100.f, 0.f);
		AddRuntimeQuad(Linear, 2, -100.f, 100.f, -100.f, 100.f, 25.f);
		for (int32 Filler = 0; Filler < 24; ++Filler)
		{
			const float BaseX = 500.f + Filler * 200.f;
			AddRuntimeQuad(Linear, 0, BaseX, BaseX + 50.f, -50.f, 50.f, 0.f);
		}

		FComposableCameraMeshSurfaceRuntimeData Indexed = Linear;
		Indexed.RebuildSpatialIndex();
		UTEST_TRUE("BVH built for preferred-distance parity test", Indexed.HasSpatialIndex());

		TArray<int32, TInlineAllocator<16>> LinearLayers, IndexedLayers;
		TArray<double, TInlineAllocator<16>> LinearDists, IndexedDists;
		FVector LinearPos = FVector::ZeroVector, IndexedPos = FVector::ZeroVector;
		double LinearDist = 0.0, IndexedDist = 0.0;

		// Full band query with PreferredRayDistance = 35 (Z = 0 from origin Z = +35).
		UTEST_TRUE("Linear preferred query hits", Linear.QueryLocalRayLayers(
			FVector(0.0, 0.0, 35.0), FVector::DownVector, 70.0, 70.0, Layers,
			LinearLayers, LinearPos, LinearDist, nullptr, &LinearDists, 35.0));
		UTEST_TRUE("Indexed preferred query hits", Indexed.QueryLocalRayLayers(
			FVector(0.0, 0.0, 35.0), FVector::DownVector, 70.0, 70.0, Layers,
			IndexedLayers, IndexedPos, IndexedDist, nullptr, &IndexedDists, 35.0));
		UTEST_TRUE("Linear and BVH agree on layer set and per-layer preferred distances",
			LinearLayers == IndexedLayers && LinearDists == IndexedDists);
		UTEST_EQUAL("All 3 layers returned across full ray band", IndexedLayers.Num(), 3);
		if (IndexedLayers.Num() == 3)
		{
			UTEST_TRUE("Layer 0 resolves at Z=0 (ray dist 35)", FMath::IsNearlyEqual(IndexedDists[0], 35.0, 1.e-4));
			UTEST_TRUE("Layer 1 resolves at Z=0 (ray dist 35), not upper Z=+25 (dist 10)",
				FMath::IsNearlyEqual(IndexedDists[1], 35.0, 1.e-4));
			UTEST_TRUE("Layer 2 retains its only hit at Z=+25 (ray dist 10)",
				FMath::IsNearlyEqual(IndexedDists[2], 10.0, 1.e-4));
		}
		UTEST_TRUE("BestDistance selects Z=0 surface closest to PreferredRayDistance",
			FMath::IsNearlyEqual(IndexedDist, 35.0, 1.e-4) && FMath::IsNearlyEqual(IndexedPos.Z, 0.0, 1.e-4));

		// Tight SameSurfaceTolerance around PreferredRayDistance filters out Layer 2 at Z=+25.
		UTEST_TRUE("Linear tight preferred query hits", Linear.QueryLocalRayLayers(
			FVector(0.0, 0.0, 35.0), FVector::DownVector, 70.0, 5.0, Layers,
			LinearLayers, LinearPos, LinearDist, nullptr, &LinearDists, 35.0));
		UTEST_TRUE("Indexed tight preferred query hits", Indexed.QueryLocalRayLayers(
			FVector(0.0, 0.0, 35.0), FVector::DownVector, 70.0, 5.0, Layers,
			IndexedLayers, IndexedPos, IndexedDist, nullptr, &IndexedDists, 35.0));
		UTEST_TRUE("Tight tolerance linear/BVH agree",
			LinearLayers == IndexedLayers && LinearDists == IndexedDists);
		UTEST_EQUAL("Only layers near preferred surface remain", IndexedLayers.Num(), 2);
		if (IndexedLayers.Num() == 2)
		{
			UTEST_EQUAL("Layer 0 kept", IndexedLayers[0], 0);
			UTEST_EQUAL("Layer 1 kept at Z=0", IndexedLayers[1], 1);
		}

		// Default PreferredRayDistance = -1.0 retains nearest-to-origin behavior.
		UTEST_TRUE("Default nearest-to-origin query hits upper surface", Indexed.QueryLocalRayLayers(
			FVector(0.0, 0.0, 35.0), FVector::DownVector, 70.0, 5.0, Layers,
			IndexedLayers, IndexedPos, IndexedDist, nullptr, &IndexedDists));
		UTEST_EQUAL("Default nearest query returns upper layers 1 and 2", IndexedLayers.Num(), 2);
		if (IndexedLayers.Num() == 2)
		{
			UTEST_EQUAL("Upper Layer 1 first", IndexedLayers[0], 1);
			UTEST_EQUAL("Upper Layer 2 second", IndexedLayers[1], 2);
			UTEST_TRUE("Upper hit distance is 10", FMath::IsNearlyEqual(IndexedDists[0], 10.0, 1.e-4));
		}
	}

	// Part B & C: End-to-end UComposableCameraMeshWorldSubsystem with Identity & Non-Uniform Scaled StorageActor.
	FBatch9MeshWorldScope Scope(/*bSpawnPlayerAndPCM=*/true);
	UComposableCameraMeshWorldSubsystem* MeshSub = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_TRUE("Mesh runtime test setup valid", Scope.PC && Scope.PCM && MeshSub && CubeMesh);

	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{},
		TEXT("Gameplay"));
	const int32 BaseDepth = Scope.PCM->GetContextStackDepth();

	AActor* FloorActor = Scope.World->SpawnActor<AActor>();
	UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(FloorActor);
	FloorActor->AddInstanceComponent(FloorComp);
	FloorActor->SetRootComponent(FloorComp);
	FloorComp->SetStaticMesh(CubeMesh);
	FloorComp->SetMobility(EComponentMobility::Movable);
	FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	FloorComp->RegisterComponentWithWorld(Scope.World);

	TStrongObjectPtr<UComposableCameraMeshProfile> ProfileA(MakeCameraMeshProfile(FVector(0.0, 0.0, 150.0)));
	TStrongObjectPtr<UComposableCameraMeshProfile> ProfileB(MakeCameraMeshProfile(FVector(0.0, 0.0, 300.0)));

	auto MakeGroundHit = [&](const FVector& Point) -> FHitResult
	{
		FHitResult Hit(FloorActor, FloorComp, Point, FVector::UpVector);
		Hit.bBlockingHit = true;
		return Hit;
	};

	FComposableCameraMeshGroundQueryParams Params;
	Params.SurfaceTolerance = 15.0;
	Params.ExitSurfaceTolerance = 35.0;

	// Part B: Identity-scaled StorageActor.
	{
		AComposableCameraMeshSurfaceStorageActor* Storage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		UTEST_NOT_NULL("Identity StorageActor spawned", Storage);

		FComposableCameraMeshLayerDefinition LayerA;
		LayerA.LayerId = FGuid::NewGuid();
		LayerA.Name = TEXT("LayerA");
		LayerA.Priority = 10;
		LayerA.Profile = ProfileA.Get();

		FComposableCameraMeshLayerDefinition LayerB;
		LayerB.LayerId = FGuid::NewGuid();
		LayerB.Name = TEXT("LayerB");
		LayerB.Priority = 20;
		LayerB.Profile = ProfileB.Get();

		FComposableCameraMeshSurfaceAuthoringData Source;
		// Layer A covers [-200, 200] at Z = 0.
		AddAuthoringQuad(Source, LayerA.LayerId, -200.f, 200.f, -200.f, 200.f, 0.f);
		// Layer B covers [-50, 200] with two stacked quads: B2 at Z = +25 (inside (15, 35]) and B1 at Z = 0 (exact match).
		AddAuthoringQuad(Source, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, 25.f);
		AddAuthoringQuad(Source, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, 0.f);

		Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ LayerA, LayerB }, Source);
		Storage->DispatchBeginPlay();

		// Activate Layer A first at (-100, 0, 0) where only Layer A exists.
		UTEST_TRUE("Layer A activates on its own region",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeGroundHit(FVector(-100.0, 0.0, 0.0)), Params));
		UTEST_EQUAL("Only Layer A active initially", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		// Move onto (0, 0, 0) while Layer A is active (widening query ray to ExitSurfaceTolerance = 35).
		const FHitResult OverlapHit = MakeGroundHit(FVector(0.0, 0.0, 0.0));
		TArray<FComposableCameraMeshLayerQueryResult> QueryResults;
		UTEST_TRUE("QueryMeshLayers succeeds at overlap", MeshSub->QueryMeshLayers(OverlapHit, Params, QueryResults));
		UTEST_EQUAL("QueryMeshLayers returns both Layer B and Layer A", QueryResults.Num(), 2);
		const FComposableCameraMeshLayerQueryResult* QueryLayerB = QueryResults.FindByPredicate(
			[&LayerB](const FComposableCameraMeshLayerQueryResult& Candidate)
			{
				return Candidate.LayerId == LayerB.LayerId;
			});
		UTEST_NOT_NULL("QueryMeshLayers includes Layer B", QueryLayerB);
		if (QueryLayerB)
		{
			UTEST_TRUE("QueryMeshLayers resolves Layer B at Z=0 (VerticalDistance ~ 0)",
				FMath::IsNearlyEqual(QueryLayerB->SurfacePosition.Z, 0.0, 0.01)
				&& FMath::IsNearlyZero(QueryLayerB->VerticalDistance, 0.01));
		}

		// UpdateMeshLayers with Layer A active must resolve Layer B at Z=0 and activate it (not shadowed by B2 at Z=+25).
		UTEST_TRUE("UpdateMeshLayers succeeds at overlap",
			MeshSub->UpdateMeshLayers(Scope.PC, OverlapHit, Params));
		UTEST_EQUAL("Layer B activated alongside Layer A (not shadowed by upper Z=+25 triangle)",
			Scope.PCM->GetContextStackDepth(), BaseDepth + 2);

		// Negative control: if Layer B only has the upper triangle B2 at Z=+25, inactive Layer B must NOT activate.
		MeshSub->ClearMeshLayers(Scope.PC);
		UTEST_EQUAL("ClearMeshLayers restores base depth", Scope.PCM->GetContextStackDepth(), BaseDepth);

		FComposableCameraMeshSurfaceAuthoringData UpperOnlySource;
		AddAuthoringQuad(UpperOnlySource, LayerA.LayerId, -200.f, 200.f, -200.f, 200.f, 0.f);
		AddAuthoringQuad(UpperOnlySource, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, 25.f);
		Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ LayerA, LayerB }, UpperOnlySource);

		UTEST_TRUE("Layer A activates before negative control check",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeGroundHit(FVector(-100.0, 0.0, 0.0)), Params));
		UTEST_TRUE("Layer A stays active at (0,0,0)",
			MeshSub->UpdateMeshLayers(Scope.PC, OverlapHit, Params));
		UTEST_EQUAL("Inactive upper-only Layer B at Z=+25 remains rejected (> SurfaceTolerance=15)",
			Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		MeshSub->ClearMeshLayers(Scope.PC);
		MeshSub->UnregisterStorageActor(Storage);
		Storage->Destroy();
	}

	// Part C: Non-uniformly scaled and rotated StorageActor (verifies WorldUnitsPerLocalUnit conversion).
	{
		const FTransform ScaledTransform(
			FRotator(0.0, 30.0, 0.0),
			FVector(0.0, 0.0, 100.0),
			FVector(2.0, 0.5, 2.5));
		AComposableCameraMeshSurfaceStorageActor* ScaledStorage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>(
				AComposableCameraMeshSurfaceStorageActor::StaticClass(),
				ScaledTransform);
		UTEST_NOT_NULL("Non-uniform scaled StorageActor spawned", ScaledStorage);

		FComposableCameraMeshLayerDefinition LayerA;
		LayerA.LayerId = FGuid::NewGuid();
		LayerA.Name = TEXT("ScaledLayerA");
		LayerA.Priority = 10;
		LayerA.Profile = ProfileA.Get();

		FComposableCameraMeshLayerDefinition LayerB;
		LayerB.LayerId = FGuid::NewGuid();
		LayerB.Name = TEXT("ScaledLayerB");
		LayerB.Priority = 20;
		LayerB.Profile = ProfileB.Get();

		// Scale.Z = 2.5, Location.Z = 100.0:
		//   LocalZ = +10.0 -> World Z = 125.0 (+25 cm above ground, inside ExitSurfaceTolerance=35)
		//   LocalZ = -10.0 -> World Z = 75.0  (-25 cm below ground, catches unscaled PreferredWorldDistance)
		//   LocalZ =   0.0 -> World Z = 100.0 (exact match to ground)
		FComposableCameraMeshSurfaceAuthoringData Source;
		AddAuthoringQuad(Source, LayerA.LayerId, -200.f, 200.f, -200.f, 200.f, 0.f);
		AddAuthoringQuad(Source, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, 10.f);
		AddAuthoringQuad(Source, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, -10.f);
		AddAuthoringQuad(Source, LayerB.LayerId, -50.f, 200.f, -200.f, 200.f, 0.f);

		ScaledStorage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ LayerA, LayerB }, Source);
		ScaledStorage->DispatchBeginPlay();

		const FVector LayerAOnlyWorldPos = ScaledTransform.TransformPosition(FVector(-150.0, 0.0, 0.0));
		const FVector OverlapWorldPos = ScaledTransform.TransformPosition(FVector(0.0, 0.0, 0.0));
		UTEST_TRUE("Scaled overlap point is at world Z=100", FMath::IsNearlyEqual(OverlapWorldPos.Z, 100.0, 0.01));

		// Activate Layer A first so ExistingState is active during the overlap update.
		UTEST_TRUE("Scaled Layer A activates initially",
			MeshSub->UpdateMeshLayers(Scope.PC, MakeGroundHit(LayerAOnlyWorldPos), Params));
		UTEST_EQUAL("Only scaled Layer A active initially", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		// Verify QueryMeshLayers resolves scaled Layer B at exact world Z=100.
		const FHitResult ScaledOverlapHit = MakeGroundHit(OverlapWorldPos);
		TArray<FComposableCameraMeshLayerQueryResult> ScaledQueryResults;
		UTEST_TRUE("QueryMeshLayers succeeds on non-uniform scaled actor",
			MeshSub->QueryMeshLayers(ScaledOverlapHit, Params, ScaledQueryResults));
		const FComposableCameraMeshLayerQueryResult* ScaledQueryB = ScaledQueryResults.FindByPredicate(
			[&LayerB](const FComposableCameraMeshLayerQueryResult& Candidate)
			{
				return Candidate.LayerId == LayerB.LayerId;
			});
		UTEST_NOT_NULL("QueryMeshLayers includes scaled Layer B", ScaledQueryB);
		if (ScaledQueryB)
		{
			UTEST_TRUE("Scaled Layer B resolves at world Z=100 (VerticalDistance ~ 0)",
				FMath::IsNearlyEqual(ScaledQueryB->SurfacePosition.Z, 100.0, 0.01)
				&& FMath::IsNearlyZero(ScaledQueryB->VerticalDistance, 0.01));
		}

		// Verify UpdateMeshLayers activates scaled Layer B alongside Layer A.
		UTEST_TRUE("UpdateMeshLayers succeeds on non-uniform scaled actor",
			MeshSub->UpdateMeshLayers(Scope.PC, ScaledOverlapHit, Params));
		UTEST_EQUAL("Scaled Layer B activated (WorldUnitsPerLocalUnit preferred-distance conversion verified)",
			Scope.PCM->GetContextStackDepth(), BaseDepth + 2);

		MeshSub->ClearMeshLayers(Scope.PC);
		MeshSub->UnregisterStorageActor(ScaledStorage);
		ScaledStorage->Destroy();
	}

	return true;
}

// ============================================================================
// 2. OFPA / World Partition: StorageActor Not Spatially Loaded By Default & PostLoad
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9StorageActorNotSpatiallyLoadedTest,
	"ComposableCameraSystem.Batch9.MeshCamera.StorageActorNotSpatiallyLoadedByDefaultAndPostLoad",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9StorageActorNotSpatiallyLoadedTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch9MeshRuntimeTestsPrivate;

	FBatch9MeshWorldScope Scope(/*bSpawnPlayerAndPCM=*/false);
	AComposableCameraMeshSurfaceStorageActor* Storage =
		Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	UTEST_NOT_NULL("StorageActor spawned", Storage);

	// Author a simple surface so we also confirm PostLoad keeps runtime index consistent.
	FComposableCameraMeshLayerDefinition Layer;
	Layer.LayerId = FGuid::NewGuid();
	Layer.Name = TEXT("AlwaysLoadedLayer");
	FComposableCameraMeshSurfaceAuthoringData Source;
	AddAuthoringQuad(Source, Layer.LayerId, -100.f, 100.f, -100.f, 100.f, 0.f);
	Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ Layer }, Source);

#if WITH_EDITORONLY_DATA
	FBoolProperty* SpatiallyLoadedProp =
		FindFProperty<FBoolProperty>(AActor::StaticClass(), TEXT("bIsSpatiallyLoaded"));
	UTEST_NOT_NULL("AActor::bIsSpatiallyLoaded property exists", SpatiallyLoadedProp);
	if (SpatiallyLoadedProp)
	{
		const AComposableCameraMeshSurfaceStorageActor* CDO =
			GetDefault<AComposableCameraMeshSurfaceStorageActor>();
		UTEST_FALSE("StorageActor CDO has bIsSpatiallyLoaded == false",
			SpatiallyLoadedProp->GetPropertyValue_InContainer(CDO));
		UTEST_FALSE("Spawned StorageActor has bIsSpatiallyLoaded == false",
			SpatiallyLoadedProp->GetPropertyValue_InContainer(Storage));
	}
#endif

#if WITH_EDITOR
	UTEST_FALSE("StorageActor GetIsSpatiallyLoaded() is false by default",
		Storage->GetIsSpatiallyLoaded());
	UTEST_FALSE("StorageActor disallows changing bIsSpatiallyLoaded flag",
		Storage->CanChangeIsSpatiallyLoadedFlag());
#endif

#if WITH_EDITORONLY_DATA
	if (SpatiallyLoadedProp)
	{
		// Simulate a legacy saved actor deserialized with bIsSpatiallyLoaded = true.
		SpatiallyLoadedProp->SetPropertyValue_InContainer(Storage, true);
		UTEST_TRUE("Legacy fixture has bIsSpatiallyLoaded == true prior to PostLoad",
			SpatiallyLoadedProp->GetPropertyValue_InContainer(Storage));

		Storage->PostLoad();

		UTEST_FALSE("PostLoad forces legacy StorageActor bIsSpatiallyLoaded back to false",
			SpatiallyLoadedProp->GetPropertyValue_InContainer(Storage));
	}
#endif

#if WITH_EDITOR
	UTEST_FALSE("PostLoad keeps GetIsSpatiallyLoaded() == false",
		Storage->GetIsSpatiallyLoaded());
#endif

	UTEST_TRUE("PostLoad preserves valid runtime spatial index",
		Storage->GetRuntimeData().HasSpatialIndex());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
