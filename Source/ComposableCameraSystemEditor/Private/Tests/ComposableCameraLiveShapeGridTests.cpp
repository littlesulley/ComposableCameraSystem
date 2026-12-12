// Copyright 2026 Sulley. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS

#include "Components/StaticMeshComponent.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/PlatformTime.h"
#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Tests/ComposableCameraMeshLayerTestHarness.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraLiveShapeGridTest,
	"ComposableCameraSystem.Editor.MeshCamera.LiveShapeGridGrowth",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraLiveShapeGridTest::RunTest(const FString&)
{
	using namespace UE::ComposableCamera::MeshEditor;
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Editor world"), World)) return false;
	GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(World);
	ON_SCOPE_EXIT { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); };

	FTestableMeshLayerEdMode Mode;
	Mode.TargetLevel = World->PersistentLevel;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
	Mode.Settings->Layers.AddDefaulted();
	Mode.Settings->NormalizeLayers();
	Mode.Settings->Layers[0].TraceChannel = ECC_Camera;
	const FGuid Layer = Mode.Settings->GetActiveLayerId();
	auto& Data = Mode.Settings->WorkingData;
	Data.Vertices = { FVector3f(0, 0, 0), FVector3f(40, 0, 0), FVector3f(0, 40, 0) };
	Data.Indices = { 0, 1, 2 };
	Data.TriangleLayerIds.Add(Layer);
	Mode.Settings->TouchDocument();
	BuildAuthoringVisualization(Data, Mode.Settings->Layers, Mode.Visualization);
	Mode.bVisualizationDirty = false;
	TestEqual(TEXT("Small starting document uses 10 cm cells"), Mode.Visualization.CellSize, 10.0);

	// A 10 m square floor bounds the actual coverage even if the old implementation
	// rasterizes at 10 cm. The rectangle grows around it during one continuous drag.
	AActor* Floor = World->SpawnActor<AActor>();
	auto* Mesh = NewObject<UStaticMeshComponent>(Floor);
	Floor->SetRootComponent(Mesh);
	Floor->AddInstanceComponent(Mesh);
	Mesh->SetMobility(EComponentMobility::Movable);
	Mesh->SetStaticMesh(LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube")));
	Mesh->SetRelativeScale3D(FVector(10, 10, 0.1));
	Floor->SetActorLocation(FVector(6000, 6000, -5));
	Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
	Mesh->SetCollisionResponseToChannel(ECC_Camera, ECR_Block);
	Mesh->RegisterComponent();

	const auto Project = [&Mode, Layer](double Radius)
	{
		FComposableCameraMeshAuthoredShape Shape;
		Shape.LayerId = Layer;
		Shape.Type = EComposableCameraMeshShapeType::Rectangle;
		Shape.ControlPoints = { FVector2D(6000 - Radius, 6000 - Radius), FVector2D(6000 + Radius, 6000 + Radius) };
		Shape.SampleSpacing = 100;
		Shape.ProjectionDistance = 100;
		Mode.RequestLiveShapePreview(Shape);
		const double Deadline = FPlatformTime::Seconds() + 5;
		do
		{
			Mode.AdvanceLiveShapePreview();
			if (!Mode.LiveShapeTask) return 0.0;
			if (Mode.LiveShapeTask->Future.IsValid())
			{
				const auto& Prepared = Mode.LiveShapeTask->Future.Get();
				return Prepared.Tiles.IsEmpty() ? 0.0 : Prepared.CellSize;
			}
		} while (FPlatformTime::Seconds() < Deadline);
		return 0.0;
	};
	if (!TestEqual(TEXT("A small distant edit keeps the fine grid"), Project(40), 10.0)) return false;
	Mode.AdvanceLiveShapePreview();
	const double LargeCellSize = Project(2400);
	TestTrue(TEXT("The large live projection produced geometry"), LargeCellSize > 0.0);
	TestTrue(TEXT("A growing drag regrids instead of rasterizing the full footprint at 10 cm"), LargeCellSize > 12.5);
	Mode.CancelLiveShapePreview();
	TestEqual(TEXT("Preview never writes the source geometry"), Data.Indices.Num(), 3);
	return true;
}
#endif
