// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/ComposableCameraMeshLayerTestHarness.h"
#include "Tests/ComposableCameraTestSequencerSpawnRegister.h"

#include "Bindings/MovieSceneSpawnableActorBinding.h"
#include "Channels/MovieSceneChannelProxy.h"
#include "Channels/MovieSceneDoubleChannel.h"
#include "CineCameraComponent.h"
#include "Components/DynamicMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Ticker.h"
#include "CoreGlobals.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/PlatformTLS.h"
#include "ISequencer.h"
#include "ISequencerModule.h"
#include "Layout/Children.h"
#include "LevelSequence.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "LevelUtils.h"
#include "MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h"
#include "MeshCamera/ComposableCameraMeshLayerDocumentBuild.h"
#include "MeshCamera/ComposableCameraMeshLayerEditPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerEditWork.h"
#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"
#include "MeshCamera/ComposableCameraMeshLayerModeToolkit.h"
#include "MeshCamera/ComposableCameraMeshLayerPIEPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerPreviewEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerRendering.h"
#include "MeshCamera/ComposableCameraMeshLayerSavedPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerShapes.h"
#include "MeshCamera/ComposableCameraMeshLayerStrokeCoverage.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieSceneBindingReferences.h"
#include "MovieSceneObjectBindingID.h"
#include "MovieScenePossessable.h"
#include "MovieSceneSequence.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "ScopedTransaction.h"
#include "Sections/MovieScene3DTransformSection.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sections/MovieSceneSpawnSection.h"
#include "Tracks/MovieScene3DTransformTrack.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSpawnTrack.h"
#include "Toolkits/IToolkitHost.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "Utilities/ComposableCameraLevelSequenceSpawnTrackTool.h"
#include "Utilities/ComposableCameraMeshLayerTool.h"
#include "Utilities/ComposableCameraViewportTransformClipboard.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	using namespace UE::ComposableCamera::MeshEditor;

	class FBatch4MeshTestModeTools final : public FEditorModeTools
	{
	public:
		explicit FBatch4MeshTestModeTools(UWorld& InWorld) : TestWorld(&InWorld) {}
		void SetWorld(UWorld& InWorld) { TestWorld = &InWorld; }
		virtual UWorld* GetWorld() const override { return TestWorld.Get(); }
	private:
		TWeakObjectPtr<UWorld> TestWorld;
	};

	class FBatch4EdMode final : public FTestableMeshLayerEdMode
	{
	public:
		using FEdMode::Toolkit;
		using FComposableCameraMeshLayerEdMode::LastProbeResult;
		using FComposableCameraMeshLayerEdMode::LastAppliedRevision;
		using FComposableCameraMeshLayerEdMode::LastAppliedActor;
		using FComposableCameraMeshLayerEdMode::LastAppliedActorRevision;
		using FComposableCameraMeshLayerEdMode::HandlePreBeginPIE;
		using FComposableCameraMeshLayerEdMode::CurrentDocumentSessionId;
		using FComposableCameraMeshLayerEdMode::ProbeRuntimeCache;
		using FComposableCameraMeshLayerEdMode::ProbeCacheRevision;
	};

	void AddBatch4FlatTriangle(
		FComposableCameraMeshSurfaceAuthoringData& Data,
		const FGuid& LayerId,
		double OffsetX,
		double OffsetY = 0.0,
		double Size = 100.0,
		double Z = 0.0,
		const FGuid& ShapeId = FGuid())
	{
		const int32 Base = Data.Vertices.Num();
		Data.Vertices.Append({
			FVector3f(static_cast<float>(OffsetX), static_cast<float>(OffsetY), static_cast<float>(Z)),
			FVector3f(static_cast<float>(OffsetX + Size), static_cast<float>(OffsetY), static_cast<float>(Z)),
			FVector3f(static_cast<float>(OffsetX), static_cast<float>(OffsetY + Size), static_cast<float>(Z))
		});
		Data.Indices.Append({ Base, Base + 1, Base + 2 });
		Data.TriangleLayerIds.Add(LayerId);
		if (ShapeId.IsValid() || !Data.TriangleShapeIds.IsEmpty())
		{
			Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num() - 1);
			Data.TriangleShapeIds.Add(ShapeId);
		}
	}

	TArray<UComposableCameraMeshLayerEditPreviewComponent*> GetBatch4PreviewComponents(FMeshLayerEditPreview& Preview)
	{
		TArray<UComposableCameraMeshLayerEditPreviewComponent*> Result;
		if (AActor* Actor = Preview.GetActor())
		{
			Actor->GetComponents(Result);
		}
		return Result;
	}

	AActor* SpawnBatch4Floor(UWorld& World, const FVector& Scale = FVector(40.0, 40.0, 0.1))
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!Cube)
		{
			return nullptr;
		}
		FActorSpawnParameters Params;
		Params.ObjectFlags = RF_Transient;
		AActor* Floor = World.SpawnActor<AActor>(AActor::StaticClass(), FVector::ZeroVector, FRotator::ZeroRotator, Params);
		if (!Floor)
		{
			return nullptr;
		}
		UStaticMeshComponent* MeshComp = NewObject<UStaticMeshComponent>(Floor, NAME_None, RF_Transient);
		Floor->AddInstanceComponent(MeshComp);
		Floor->SetRootComponent(MeshComp);
		MeshComp->SetMobility(EComponentMobility::Movable);
		MeshComp->SetStaticMesh(Cube);
		MeshComp->SetRelativeScale3D(Scale);
		Floor->SetActorLocation(FVector(0.0, 0.0, -Cube->GetBoundingBox().Max.Z * Scale.Z));
		MeshComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		MeshComp->SetCollisionResponseToAllChannels(ECR_Block);
		MeshComp->RegisterComponent();
		return Floor;
	}
}

// ============================================================================
// 1. [P0-DC-02] ClearActiveLayerGeometry invalidates coverage, checkpoint & preview
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4ClearLayerInvalidatesCoverageTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.ClearActiveLayerGeometryInvalidatesCoverage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4ClearLayerInvalidatesCoverageTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FTestableMeshLayerEdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.Settings->OnLayerDataChanged.BindRaw(&Mode, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);

	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument())) { return false; }
	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 0.0, 0.0, 120.0);
	Mode.Settings->TouchDocument();
	Mode.RefreshDocumentState();
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);

	if (!TestTrue(TEXT("Initial visualization has non-empty patches and ready preview"),
		HasVisualizationPatches(Mode.GetVisualization()) && Mode.EditPreview->IsReadyFor(World->PersistentLevel)))
	{
		return false;
	}
	Mode.RememberPreview();
	TestTrue(TEXT("EditingCheckpoint populated before clear"), Mode.EditingCheckpoint.IsValid());

	// Adding an empty layer MUST still hit the fast retention path without invalidating coverage.
	Mode.Settings->AddLayer();
	TestTrue(TEXT("AddLayer retains coverage without triggering full rebuild"),
		!Mode.bVisualizationDirty && HasVisualizationPatches(Mode.GetVisualization()));
	Mode.Settings->SelectLayer(Layer0Id);

	// Clearing Layer 0 geometry keeps Layers.Num() unchanged but shrinks WorkingData:
	// TryRetainCoverageForAppendedEmptyLayers MUST return false and invalidate coverage/checkpoint/preview.
	TestTrue(TEXT("ClearActiveLayerGeometry succeeds"), Mode.Settings->ClearActiveLayerGeometry());
	TestTrue(TEXT("ClearActiveLayerGeometry marks visualization dirty"), Mode.bVisualizationDirty);
	TestTrue(TEXT("ClearActiveLayerGeometry marks edit preview dirty"), Mode.bEditPreviewDirty);
	TestFalse(TEXT("ClearActiveLayerGeometry invalidates EditingCheckpoint"), Mode.EditingCheckpoint.IsValid());

	// Applying immediately after clear must NOT serialize phantom coverage into StorageActor->EditorPreview.
	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds after clear"), Mode.ApplyWorkingDataToLevel());
	AComposableCameraMeshSurfaceStorageActor* Storage = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("StorageActor exists after apply"), Storage)) { return false; }
	TestTrue(TEXT("Cleared document serializes empty EditorPreview cells"), Storage->GetEditorPreview().Cells.IsEmpty());

	// Advancing document preview clears GPU edit preview components.
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	TestTrue(TEXT("EditPreview components cleared after advancing"), GetBatch4PreviewComponents(*Mode.EditPreview).IsEmpty());

	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

// ============================================================================
// 2. [P0-DC-03] ApplyWorkingDataToLevel flush with bUpdatePreview=false dirties visualization
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4ApplyFlushDirtiesVisualizationTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.ApplyWorkingDataFlushDirtiesVisualization",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4ApplyFlushDirtiesVisualizationTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AActor* Floor = SpawnBatch4Floor(*World);
	if (!TestNotNull(TEXT("Floor spawned"), Floor)) { return false; }

	FBatch4MeshTestModeTools ModeTools(*World);
	FTestableMeshLayerEdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument())) { return false; }
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.RememberPreview();
	const FGuid InitialRevision = Mode.Settings->DocumentRevision;

	// Part A: Direct AdvancePainting(..., bUpdatePreview=false) + FinishStroke(false, true) must dirty flags
	// and MUST NOT call RememberPreview() with stale EditPreview under the new revision.
	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Brush;
	Mode.Settings->BrushRadius = 80.0;
	Mode.BeginStroke();
	Mode.bHasHoverHit = true;
	Mode.HoverHit = FHitResult();
	Mode.HoverHit.ImpactPoint = FVector(0.0, 0.0, 0.0);
	Mode.HoverHit.ImpactNormal = FVector::UpVector;
	Mode.QueuePaintAtHover(nullptr);

	Mode.AdvancePainting(MAX_int32, 0.0, /*bUpdatePreview=*/false);
	Mode.FinishStroke(/*bRevert=*/false, /*bKeepPreview=*/true);

	TestFalse(TEXT("Brush stamp mutated WorkingData"), Mode.Settings->WorkingData.Indices.IsEmpty());
	TestTrue(TEXT("Flush without preview update dirties bVisualizationDirty"), Mode.bVisualizationDirty);
	TestTrue(TEXT("Flush without preview update dirties bEditPreviewDirty"), Mode.bEditPreviewDirty);
	TestFalse(TEXT("Flush without preview update retires EditingCheckpoint"), Mode.EditingCheckpoint.IsValid());
	TestFalse(TEXT("FinishStroke did not tag stale preview with new revision"),
		Mode.PreviewRevision == Mode.Settings->DocumentRevision);
	TestFalse(TEXT("Stale preview was not remembered for new revision"),
		Mode.EditPreview->QueueRestoreRevision(*World->PersistentLevel, Mode.Settings->DocumentRevision));

	// Part B: ApplyWorkingDataToLevel while a stroke is queued must rebuild non-empty EditorPreview on StorageActor.
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	Mode.RememberPreview();
	const int32 CellsBeforeSecondStroke = Mode.GetVisualization().Cells.Num();
	TestTrue(TEXT("First stroke visualization has cells"), CellsBeforeSecondStroke > 0);

	Mode.BeginStroke();
	Mode.HoverHit.ImpactPoint = FVector(500.0, 500.0, 0.0);
	Mode.HoverHit.ImpactNormal = FVector::UpVector;
	Mode.QueuePaintAtHover(nullptr);

	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds with active stroke"), Mode.ApplyWorkingDataToLevel());
	AComposableCameraMeshSurfaceStorageActor* Storage = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("StorageActor created"), Storage)) { return false; }
	TestTrue(TEXT("StorageActor EditorPreview reflects newly flushed second stroke"),
		Storage->GetEditorPreview().Cells.Num() > CellsBeforeSecondStroke);
	TestTrue(TEXT("DocumentRevision advanced from initial"), Mode.Settings->DocumentRevision != InitialRevision);

	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

// ============================================================================
// 3. [P0-DC-04] InitializeWorkingDocument clears prior-level layers & preview on empty level switch
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4LevelSwitchClearsStateTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.LevelSwitchClearsLayersAndPreview",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4LevelSwitchClearsStateTest::RunTest(const FString&)
{
	UWorld* WorldA = UWorld::CreateWorld(EWorldType::Editor, false);
	UWorld* WorldB = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("WorldA created"), WorldA) || !TestNotNull(TEXT("WorldB created"), WorldB))
	{
		if (WorldA) { WorldA->DestroyWorld(false); }
		if (WorldB) { WorldB->DestroyWorld(false); }
		return false;
	}
	ON_SCOPE_EXIT
	{
		WorldA->DestroyWorld(false);
		WorldB->DestroyWorld(false);
	};

	// Populate Level A (WorldA->PersistentLevel) with 2 custom layers + geometry.
	AComposableCameraMeshSurfaceStorageActor* LevelAStorage =
		WorldA->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("Level A StorageActor spawned"), LevelAStorage)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> LevelALayers;
	LevelALayers.SetNum(2);
	LevelALayers[0].LayerId = FGuid::NewGuid();
	LevelALayers[0].Name = TEXT("LevelA_Primary");
	LevelALayers[1].LayerId = FGuid::NewGuid();
	LevelALayers[1].Name = TEXT("LevelA_Secondary");
	FComposableCameraMeshSurfaceAuthoringData LevelAData;
	AddBatch4FlatTriangle(LevelAData, LevelALayers[0].LayerId, 0.0, 0.0, 120.0);
	LevelAStorage->SetAuthoringData(LevelALayers, LevelAData);

	FBatch4MeshTestModeTools ModeTools(*WorldA);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);

	if (!TestTrue(TEXT("InitializeWorkingDocument on Level A succeeds"), Mode.InitializeWorkingDocument())) { return false; }
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.RememberPreview();
	TestEqual(TEXT("Level A loaded 2 layers"), Mode.Settings->Layers.Num(), 2);

	TWeakObjectPtr<AActor> LevelAPreviewActor = Mode.EditPreview->GetActor();
	TestTrue(TEXT("Level A preview actor exists"), LevelAPreviewActor.IsValid());

	// Dirty interaction/selection/hover/probe state before switching to empty Level B.
	Mode.SelectedShapeId = FGuid::NewGuid();
	Mode.bHistoricalPreview = true;
	Mode.bHasHoverHit = true;
	Mode.bHoverRayCacheValid = true;
	Mode.LastProbeResult.bHasGroundHit = true;

	ModeTools.SetWorld(*WorldB);
	Mode.HandleTargetLevelChanged();

	TestEqual(TEXT("Empty Level B resets to 1 default layer instead of leaking Level A's 2 layers"),
		Mode.Settings->Layers.Num(), 1);
	TestTrue(TEXT("Level B default layer does not reuse Level A GUIDs"),
		Mode.Settings->Layers[0].LayerId != LevelALayers[0].LayerId
		&& Mode.Settings->Layers[0].LayerId != LevelALayers[1].LayerId);
	TestTrue(TEXT("Level B WorkingData is empty"), Mode.Settings->WorkingData.Indices.IsEmpty());
	TestFalse(TEXT("Level A preview actor destroyed on switch"), LevelAPreviewActor.IsValid());
	TestFalse(TEXT("EditPreview no longer ready for Level A"), Mode.EditPreview->IsReadyFor(WorldA->PersistentLevel));
	TestFalse(TEXT("EditingCheckpoint cleared on switch"), Mode.EditingCheckpoint.IsValid());
	TestFalse(TEXT("bHistoricalPreview reset on switch"), Mode.bHistoricalPreview);
	TestFalse(TEXT("PreviewRevision invalidated on switch"), Mode.PreviewRevision.IsValid());
	TestFalse(TEXT("SelectedShapeId cleared on switch"), Mode.SelectedShapeId.IsValid());
	TestFalse(TEXT("Hover and probe caches cleared on switch"),
		Mode.bHasHoverHit || Mode.bHoverRayCacheValid || Mode.GetLastProbeResult().bHasGroundHit);

	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

// ============================================================================
// 4. [P0-DC-05] SubtractFreehandBrushOverlap captures snapshot before erasing pre-stroke triangles
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4SubtractOverlapSnapshotTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.SubtractFreehandOverlapCapturesSnapshot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4SubtractOverlapSnapshotTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FTestableMeshLayerEdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.TargetLevel = World->PersistentLevel;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.Settings->Layers.AddDefaulted();
	Mode.Settings->NormalizeLayers();
	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;

	// Pre-stroke freehand triangle 0 (index < StrokeStartIndices / 3).
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 30.0);
	const TArray<FVector3f> OriginalVertices = Mode.Settings->WorkingData.Vertices;
	const TArray<int32> OriginalIndices = Mode.Settings->WorkingData.Indices;
	Mode.Settings->TouchDocument();
	Mode.CaptureSavedDocument();

	Mode.BeginStroke();
	TestEqual(TEXT("StrokeStartIndices captures pre-stroke count"), Mode.StrokeStartIndices, 3);
	TestFalse(TEXT("Snapshot not taken at stroke start"), Mode.bStrokeSourceSnapshot);

	// Append in-stroke freehand triangle 1 (index >= StrokeStartIndices / 3).
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 5.0, 5.0, 20.0);
	Mode.AuthoringIndex->Build(Mode.Settings->WorkingData);

	// Overlap covers BOTH triangle 1 (removed first due to descending sort) and triangle 0 (pre-stroke).
	const bool bSubtracted = Mode.SubtractFreehandBrushOverlap(
		FVector(15.0, 15.0, 0.0),
		FVector::ForwardVector,
		FVector::RightVector,
		FVector::UpVector,
		120.0,
		12,
		50.0,
		LayerId);
	TestTrue(TEXT("SubtractFreehandBrushOverlap removed overlapping triangles"), bSubtracted);
	TestTrue(TEXT("Pre-stroke triangle removal captured StrokeStartData snapshot even after removing in-stroke triangle first"),
		Mode.bStrokeSourceSnapshot);

	// Reverting the stroke must restore pre-stroke triangle 0 intact.
	Mode.FinishStroke(/*bRevert=*/true);
	TestEqual(TEXT("Reverted stroke restores pre-stroke vertex count"), Mode.Settings->WorkingData.Vertices.Num(), OriginalVertices.Num());
	TestEqual(TEXT("Reverted stroke restores pre-stroke index count"), Mode.Settings->WorkingData.Indices.Num(), OriginalIndices.Num());
	TestTrue(TEXT("Reverted stroke preserves exact pre-stroke vertices"), Mode.Settings->WorkingData.Vertices == OriginalVertices);

	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

// ============================================================================
// 5. [P0-DC-06] StrokeCoverage cell-size drop and partial append slice never wipe coverage
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4StrokeCoverageCellSizeDropTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.StrokeCoverageCellSizeDropPreservesCoverage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4StrokeCoverageCellSizeDropTest::RunTest(const FString&)
{
	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.AddDefaulted();
	Layers[0].LayerId = FGuid::NewGuid();
	Layers[0].bEnabled = true;

	// Part A: Large spread gives coarse CellSize (> 10), then shrinks to small bounds (CellSize = 10).
	// Draining StrokeCoverage must reset bInitialized/PlannedCellSize so a subsequent append-only stamp
	// at CellSize=10 does not trigger a full rebuild with a stale coarse PlannedCellSize.
	FComposableCameraMeshSurfaceAuthoringData WideData;
	AddBatch4FlatTriangle(WideData, Layers[0].LayerId, 0.0, 0.0, 100.0);
	AddBatch4FlatTriangle(WideData, Layers[0].LayerId, 10000.0, 10000.0, 100.0);
	FMeshLayerAuthoringIndex WideIndex;
	WideIndex.Build(WideData);

	FResolvedSurfaceVisualization Visualization;
	FMeshLayerStrokeCoverage Coverage;
	Coverage.Queue(WideData, Layers, WideIndex, FBox2D(FVector2D(0.0, 0.0), FVector2D(10100.0, 10100.0)),
		INDEX_NONE, 10.0, /*bCacheInvalid=*/true);
	FBox2D OutDirty(ForceInit);
	bool bOutFull = false;
	TestTrue(TEXT("Wide coverage batch drains"), Coverage.Advance(Visualization, OutDirty, bOutFull, /*bFlush=*/true));
	const double CoarseCellSize = Visualization.CellSize;
	TestTrue(TEXT("Wide document produces coarse cell size > 12.5"), CoarseCellSize > 12.5);

	// Now replace Visualization with a small-bounds document at CellSize = 10.0.
	FComposableCameraMeshSurfaceAuthoringData SmallData;
	AddBatch4FlatTriangle(SmallData, Layers[0].LayerId, 0.0, 0.0, 100.0);
	BuildAuthoringVisualization(SmallData, Layers, Visualization);
	const int32 SmallCellsBeforeAppend = Visualization.Cells.Num();
	TestTrue(TEXT("Small document has fine CellSize == 10.0 and non-empty cells"),
		FMath::IsNearlyEqual(Visualization.CellSize, 10.0, 1.e-6) && SmallCellsBeforeAppend > 0);

	// Append a second small triangle nearby; Coverage must NOT retain CoarseCellSize and wipe the first triangle!
	const int32 FirstAdded = SmallData.TriangleLayerIds.Num();
	AddBatch4FlatTriangle(SmallData, Layers[0].LayerId, 150.0, 0.0, 100.0);
	FMeshLayerAuthoringIndex SmallIndex;
	SmallIndex.Build(SmallData);
	Coverage.UseCheckpoint(nullptr);
	Coverage.Queue(SmallData, Layers, SmallIndex, FBox2D(FVector2D(150.0, 0.0), FVector2D(250.0, 100.0)),
		FirstAdded, Visualization.CellSize, /*bCacheInvalid=*/false);
	TestTrue(TEXT("Small append batch drains"), Coverage.Advance(Visualization, OutDirty, bOutFull, /*bFlush=*/true));
	TestFalse(TEXT("Small append did not falsely trigger full rebuild"), bOutFull);
	TestTrue(TEXT("Existing coverage preserved and extended rather than wiped"),
		Visualization.Cells.Num() > SmallCellsBeforeAppend
		&& FMath::IsNearlyEqual(Visualization.CellSize, 10.0, 1.e-6));

	// Part B: Direct defense-in-depth on FAuthoringVisualizationUpdate::Begin for partial append slice.
	FComposableCameraMeshSurfaceAuthoringData PartialSlice;
	AddBatch4FlatTriangle(PartialSlice, Layers[0].LayerId, 300.0, 0.0, 80.0);
	const int32 CellsBeforePartial = Visualization.Cells.Num();
	const FBox2D PartialDirty(FVector2D(300.0, 0.0), FVector2D(380.0, 80.0));
	const FBox2D WideProjected(FVector2D(0.0, 0.0), FVector2D(10000.0, 10000.0));
	FAuthoringVisualizationUpdate Update;
	Update.Begin(PartialSlice, Layers, Visualization, &PartialDirty, nullptr, /*AppendFrom=*/0, &WideProjected, /*SnapshotCellSize=*/50.0);
	while (!Update.Advance(PartialSlice, Layers, Visualization, 256)) {}
	TestFalse(TEXT("Partial append slice never triggers bFullRebuild over valid Visualization"), Update.GetStats().bFullRebuild);
	TestTrue(TEXT("Partial append slice preserves prior coverage cells and CellSize"),
		Visualization.Cells.Num() > CellsBeforePartial
		&& FMath::IsNearlyEqual(Visualization.CellSize, 10.0, 1.e-6));

	return true;
}

// ============================================================================
// 6. [P1-DC-08] Regional publications preserve pre-existing bEditPreviewDirty = true
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4RegionalPublishPreservesDirtyTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.RegionalPublishPreservesEditPreviewDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4RegionalPublishPreservesDirtyTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FTestableMeshLayerEdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument())) { return false; }
	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;

	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 1000.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.RefreshDocumentState();
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);

	// Part A: ApplyCreatedShape with bFull=false must NOT clear pre-existing bEditPreviewDirty=true.
	FComposableCameraMeshSurfaceAuthoringData ShapeCommitData = Mode.Settings->WorkingData;
	AddBatch4FlatTriangle(ShapeCommitData, LayerId, 200.0, 0.0, 80.0);
	FResolvedSurfaceVisualization ShapeResolved;
	BuildAuthoringVisualization(ShapeCommitData, Mode.Settings->Layers, ShapeResolved);
	const FBox2D RegionalBounds(FVector2D(200.0, 0.0), FVector2D(280.0, 80.0));
	FPreparedEditPreview RegionalPrepared = PrepareEditPreview(ShapeResolved, Mode.Settings->Layers, nullptr, &RegionalBounds, true);

	Mode.bEditPreviewDirty = true;
	Mode.PreviewRevision.Invalidate();
	Mode.ApplyCreatedShape(ShapeCommitData, ShapeResolved, FGuid::NewGuid(), false, &RegionalPrepared, /*bFull=*/false);
	TestTrue(TEXT("Regional ApplyCreatedShape preserves pre-existing bEditPreviewDirty=true"), Mode.bEditPreviewDirty);
	TestFalse(TEXT("Regional ApplyCreatedShape does not advance PreviewRevision while preview remains dirty"),
		Mode.PreviewRevision.IsValid());

	// Full ApplyCreatedShape clears bEditPreviewDirty and advances PreviewRevision.
	FPreparedEditPreview FullPrepared = PrepareEditPreview(ShapeResolved, Mode.Settings->Layers, nullptr, nullptr, true);
	Mode.ApplyCreatedShape(ShapeCommitData, ShapeResolved, FGuid::NewGuid(), false, &FullPrepared, /*bFull=*/true);
	TestFalse(TEXT("Full ApplyCreatedShape clears bEditPreviewDirty"), Mode.bEditPreviewDirty);
	TestEqual(TEXT("Full ApplyCreatedShape advances PreviewRevision"), Mode.PreviewRevision, Mode.Settings->DocumentRevision);

	// Part B: AdvanceStrokeCoverage with pre-existing bEditPreviewDirty=true must keep it dirty across regional TakePrepared
	// and trigger full refresh on completion.
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	const int32 FirstAdded = Mode.Settings->WorkingData.TriangleLayerIds.Num();
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 350.0, 0.0, 60.0);
	Mode.AuthoringIndex->Build(Mode.Settings->WorkingData);
	Mode.bEditPreviewDirty = true;
	Mode.StrokeCoverage->Queue(Mode.Settings->WorkingData, Mode.Settings->Layers, *Mode.AuthoringIndex,
		FBox2D(FVector2D(350.0, 0.0), FVector2D(410.0, 60.0)), FirstAdded, Mode.GetVisualization().CellSize, false);
	Mode.AdvanceStrokeCoverage(/*bFlush=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	TestFalse(TEXT("AdvanceStrokeCoverage completed full reconciliation fallback"), Mode.bEditPreviewDirty);
	TestTrue(TEXT("All regions including distant X=1000 tile remain present in EditPreview"),
		GetBatch4PreviewComponents(*Mode.EditPreview).Num() >= 2);

	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

// ============================================================================
// 7. [P1-DC-09 + P2-#22] Streaming bInitialized only on Finalize + OpacityScale across Undo
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4EditPreviewStreamingAndOpacityTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.EditPreviewStreamingInitAndOpacityRestore",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4EditPreviewStreamingAndOpacityTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.AddDefaulted();
	Layers[0].LayerId = FGuid::NewGuid();
	Layers[0].bEnabled = true;
	Layers[0].DebugColor = FLinearColor(0.2f, 0.6f, 0.8f, 0.30f);

	FComposableCameraMeshSurfaceAuthoringData TwoTileData;
	AddBatch4FlatTriangle(TwoTileData, Layers[0].LayerId, 0.0, 0.0, 100.0);
	AddBatch4FlatTriangle(TwoTileData, Layers[0].LayerId, 1000.0, 0.0, 100.0);
	FResolvedSurfaceVisualization TwoTileVis;
	BuildAuthoringVisualization(TwoTileData, Layers, TwoTileVis);

	// Part A: PublishPreparedRegions must NOT prematurely set bInitialized=true before FinalizeStreamedDocument.
	FMeshLayerEditPreview StreamPreview;
	const FBox2D TileABounds(FVector2D(0.0, 0.0), FVector2D(100.0, 100.0));
	FPreparedEditPreview TileAPrepared = PrepareEditPreview(TwoTileVis, Layers, nullptr, &TileABounds, true);
	TestTrue(TEXT("PublishPreparedRegions publishes partial tile"),
		StreamPreview.PublishPreparedRegions(*World->PersistentLevel, FTransform::Identity, Layers, MoveTemp(TileAPrepared)));
	TestEqual(TEXT("Partial tile component is visible"), GetBatch4PreviewComponents(StreamPreview).Num(), 1);
	TestFalse(TEXT("PublishPreparedRegions does NOT mark EditPreview ready before FinalizeStreamedDocument"),
		StreamPreview.IsReadyFor(World->PersistentLevel));

	TSet<FIntPoint> PublishedRegions;
	PublishedRegions.Add(FIntPoint(0, 0));
	TSet<FIntPoint> EmptyPreserved;
	TestTrue(TEXT("FinalizeStreamedDocument succeeds"),
		StreamPreview.FinalizeStreamedDocument(*World->PersistentLevel, TwoTileVis.CellSize, PublishedRegions, EmptyPreserved));
	TestTrue(TEXT("EditPreview becomes ready only after FinalizeStreamedDocument"),
		StreamPreview.IsReadyFor(World->PersistentLevel));
	StreamPreview.Reset();

	// Part B: RememberRevision must NOT bake OpacityScale into history tiles (P2 #22).
	FMeshLayerEditPreview OpacityPreview;
	TestTrue(TEXT("Initial two-tile preview updates"),
		OpacityPreview.Update(*World->PersistentLevel, FTransform::Identity, TwoTileVis, Layers));
	const FGuid Rev1 = FGuid::NewGuid();
	TestTrue(TEXT("Rev1 remembered at OpacityScale=1.0"), OpacityPreview.RememberRevision(Rev1, Rev1));

	// Edit near tile only -> Rev2.
	FComposableCameraMeshSurfaceAuthoringData EditedData;
	AddBatch4FlatTriangle(EditedData, Layers[0].LayerId, 20.0, 20.0, 120.0);
	AddBatch4FlatTriangle(EditedData, Layers[0].LayerId, 1000.0, 0.0, 100.0);
	FResolvedSurfaceVisualization EditedVis;
	BuildAuthoringVisualization(EditedData, Layers, EditedVis);
	TestTrue(TEXT("Edited two-tile preview updates"),
		OpacityPreview.Update(*World->PersistentLevel, FTransform::Identity, EditedVis, Layers));

	// Change PreviewOpacityScale to 1.8x before Undo!
	OpacityPreview.SetOpacityScale(1.8f, Layers);
	const float ExpectedScaledAlpha = FMath::Clamp(0.30f * 1.8f, 0.05f, 0.92f);

	// QueueRestoreRevision to Rev1 should only queue the changed near tile and preserve 1.8x opacity on BOTH tiles.
	TestTrue(TEXT("QueueRestoreRevision to Rev1 succeeds"), OpacityPreview.QueueRestoreRevision(*World->PersistentLevel, Rev1));
	TestEqual(TEXT("Untouched far tile matches scaled color so only 1 tile is queued"), OpacityPreview.GetQueuedTileCount(), 1);
	OpacityPreview.AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Layers, 0.0);

	const auto RestoredComponents = GetBatch4PreviewComponents(OpacityPreview);
	if (!TestEqual(TEXT("Both tiles present after restore"), RestoredComponents.Num(), 2)) { return false; }
	for (const auto* Component : RestoredComponents)
	{
		TestTrue(TEXT("Every restored and untouched tile keeps uniform 1.8x OpacityScale"),
			FMath::IsNearlyEqual(Component->GetFillColor().A, ExpectedScaledAlpha, 1.e-4f));
	}
	OpacityPreview.Reset();

	return true;
}

// ============================================================================
// 8. [P2-#20, P2-#21, P2-#23, P1-MS-17] PostSaveWorld created actor, invalid TargetLevel guard,
//    AuthoringIndex strict revision, and EditWork shutdown tombstone
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4LifecycleAndGuardsTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PostSaveCreatedActorAndGuards",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4LifecycleAndGuardsTest::RunTest(const FString&)
{
	// Part A: PostSaveWorldWithContext clears bPendingSaveCreatedActor and captures checkpoint on clean save (P2 #20).
	{
		UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
		if (!TestNotNull(TEXT("World created"), World)) { return false; }
		ON_SCOPE_EXIT { World->DestroyWorld(false); };

		FBatch4MeshTestModeTools ModeTools(*World);
		FBatch4EdMode Mode;
		Mode.Owner = &ModeTools;
		// Pre-assign un-initted Toolkit so Enter() binds all lifecycle delegates without needing a live LevelEditor Slate host.
		Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
		Mode.Enter();
		ON_SCOPE_EXIT
		{
			Mode.SetViewportRealtimeOverride(false);
			Mode.Toolkit.Reset();
			Mode.UnbindLifecycleDelegates();
			Mode.UnbindInternalDelegates();
			Mode.EditPreview->Reset();
			Mode.Owner = nullptr;
			FComposableCameraMeshLayerTool::NotifyEditModeChangedForTesting(false);
		};

		const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
		AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
		Mode.Settings->TouchDocument();
		Mode.bDirty = true;

		TestTrue(TEXT("ApplyWorkingDataToLevel spawns new StorageActor"), Mode.ApplyWorkingDataToLevel());
		AComposableCameraMeshSurfaceStorageActor* Actor = Mode.StorageActor.Get();
		if (!TestNotNull(TEXT("New StorageActor valid"), Actor)) { return false; }
		TestTrue(TEXT("bPendingSaveCreatedActor is true for newly created actor"), Mode.bPendingSaveCreatedActor);
		TestTrue(TEXT("bPendingSaveNeedsDiscard is true before disk save"), Mode.bPendingSaveNeedsDiscard);

		// While package is still dirty, PackageSavedWithContextEvent must NOT clear pending-save state.
		Actor->GetPackage()->SetDirtyFlag(true);
		{
			FObjectSaveContextData SaveData;
			SaveData.bSaveSucceeded = true;
			FObjectPostSaveContext PostSaveContext(SaveData);
			UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Actor->GetPackage(), PostSaveContext);
		}
		TestTrue(TEXT("Dirty actor package keeps bPendingSaveCreatedActor true"), Mode.bPendingSaveCreatedActor);

		// Once packages are clean (saved to disk), PackageSavedWithContextEvent must clear bPendingSaveCreatedActor and capture checkpoint.
		Actor->GetPackage()->SetDirtyFlag(false);
		Mode.TargetLevel->GetPackage()->SetDirtyFlag(false);
		{
			FObjectSaveContextData SaveData;
			SaveData.bSaveSucceeded = true;
			FObjectPostSaveContext PostSaveContext(SaveData);
			UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Actor->GetPackage(), PostSaveContext);
		}
		TestFalse(TEXT("Clean PackageSaved clears bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
		TestFalse(TEXT("Clean PackageSaved clears bPendingSaveNeedsDiscard"), Mode.bPendingSaveNeedsDiscard);
		TestFalse(TEXT("Clean PackageSaved clears IsDirty"), Mode.IsDirty());
		TestEqual(TEXT("Clean PackageSaved advances SavedRevision"), Mode.SavedRevision, Mode.Settings->DocumentRevision);

		// Part B: AdvanceShapeCreation(true) and AdvanceStrokeCoverage(true) guard invalid TargetLevel (P2 #21).
		Mode.TargetLevel.Reset();
		Mode.AdvanceStrokeCoverage(/*bFlush=*/true);
		Mode.AdvanceShapeCreation(/*bFlush=*/true);
		TestTrue(TEXT("Invalid TargetLevel guards did not crash"), true);
	}

	// Part C: FMeshLayerAuthoringIndex::IsCurrent enforces revision match when InRevision is valid (P2 #23).
	{
		FComposableCameraMeshSurfaceAuthoringData Data;
		const FGuid LayerId = FGuid::NewGuid();
		AddBatch4FlatTriangle(Data, LayerId, 0.0, 0.0, 100.0);

		const FGuid RevA = FGuid::NewGuid();
		const FGuid RevB = FGuid::NewGuid();
		FMeshLayerAuthoringIndex Index;
		Index.Build(Data);
		TestTrue(TEXT("Untagged index is current when caller passes no revision"), Index.IsCurrent(Data));
		TestFalse(TEXT("Untagged index is NOT current when caller requires a specific revision"), Index.IsCurrent(Data, RevA));

		Index.Build(Data, RevA);
		TestTrue(TEXT("Tagged index matches RevA"), Index.IsCurrent(Data, RevA));
		TestFalse(TEXT("Tagged index rejects RevB even with identical triangle/vertex counts"), Index.IsCurrent(Data, RevB));
	}

	// Part D: EditWork pool does not respawn after ShutdownMeshLayerEditWork and falls back inline (P1-MS-17).
	{
		ON_SCOPE_EXIT { StartupMeshLayerEditWork(); };
		ShutdownMeshLayerEditWork();
		TestNull(TEXT("TryGetMeshLayerEditPool returns nullptr after shutdown"), TryGetMeshLayerEditPool());

		const uint32 CallerThreadId = FPlatformTLS::GetCurrentThreadId();
		uint32 ExecutedThreadId = 0;
		TFuture<int32> InlineFuture = AsyncMeshLayerEdit([&ExecutedThreadId]()
		{
			ExecutedThreadId = FPlatformTLS::GetCurrentThreadId();
			return 42;
		});
		TestTrue(TEXT("AsyncMeshLayerEdit executes inline synchronously after shutdown"),
			InlineFuture.IsReady() && InlineFuture.Get() == 42 && ExecutedThreadId == CallerThreadId);
		TestNull(TEXT("Pool did not respawn after post-shutdown AsyncMeshLayerEdit"), TryGetMeshLayerEditPool());
	}

	return true;
}

// ============================================================================
// 9. [P1] Cross-level Undo does not overwrite the newly active Level's document or StorageActor
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4CrossLevelUndoTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.CrossLevelUndoDoesNotOverwriteNewLevel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4CrossLevelUndoTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	UWorld* WorldA = UWorld::CreateWorld(EWorldType::Editor, false);
	UWorld* WorldB = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("WorldA created"), WorldA) || !TestNotNull(TEXT("WorldB created"), WorldB))
	{
		if (WorldA) { WorldA->DestroyWorld(false); }
		if (WorldB) { WorldB->DestroyWorld(false); }
		return false;
	}
	ON_SCOPE_EXIT
	{
		WorldA->DestroyWorld(false);
		WorldB->DestroyWorld(false);
	};

	AComposableCameraMeshSurfaceStorageActor* LevelAStorage =
		WorldA->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	AComposableCameraMeshSurfaceStorageActor* LevelBStorage =
		WorldB->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("Level A StorageActor spawned"), LevelAStorage)
		|| !TestNotNull(TEXT("Level B StorageActor spawned"), LevelBStorage))
	{
		return false;
	}

	TArray<FComposableCameraMeshLayerDefinition> LevelALayers;
	LevelALayers.AddDefaulted();
	const FGuid LayerA0Id = FGuid::NewGuid();
	LevelALayers[0].LayerId = LayerA0Id;
	LevelALayers[0].Name = TEXT("LevelA_Primary");
	FComposableCameraMeshSurfaceAuthoringData LevelAData;
	AddBatch4FlatTriangle(LevelAData, LayerA0Id, 0.0, 0.0, 100.0);
	LevelAStorage->SetAuthoringData(LevelALayers, LevelAData);

	TArray<FComposableCameraMeshLayerDefinition> LevelBLayers;
	LevelBLayers.AddDefaulted();
	const FGuid LayerB0Id = FGuid::NewGuid();
	LevelBLayers[0].LayerId = LayerB0Id;
	LevelBLayers[0].Name = TEXT("LevelB_Primary");
	FComposableCameraMeshSurfaceAuthoringData LevelBData;
	AddBatch4FlatTriangle(LevelBData, LayerB0Id, 500.0, 0.0, 100.0);
	LevelBStorage->SetAuthoringData(LevelBLayers, LevelBData);

	FBatch4MeshTestModeTools ModeTools(*WorldA);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.Settings->OnLayerDataChanged.BindRaw(&Mode, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);
	GEditor->RegisterForUndo(&Mode);
	ON_SCOPE_EXIT
	{
		GEditor->UnregisterForUndo(&Mode);
		Mode.UnbindInternalDelegates();
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("InitializeWorkingDocument on Level A succeeds"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	const FGuid SessionA = Mode.CurrentDocumentSessionId;
	TestTrue(TEXT("Level A generated valid DocumentSessionId"), SessionA.IsValid());
	TestEqual(TEXT("Settings DocumentSessionId matches SessionA"), Mode.Settings->DocumentSessionId, SessionA);
	TestEqual(TEXT("SavedDocument DocumentSessionId matches SessionA"), Mode.SavedDocument->DocumentSessionId, SessionA);

	// Transaction 1 on Level A (records Settings with SessionA).
	Mode.Settings->AddLayer();
	TestEqual(TEXT("Level A now has 2 layers"), Mode.Settings->Layers.Num(), 2);
	TestEqual(TEXT("Level A edit preserves SessionA"), Mode.Settings->DocumentSessionId, SessionA);

	// Switch to Level B (flushes Level A to LevelAStorage and starts fresh SessionB).
	ModeTools.SetWorld(*WorldB);
	Mode.HandleTargetLevelChanged();
	const FGuid SessionB = Mode.CurrentDocumentSessionId;
	TestTrue(TEXT("Level B generated distinct DocumentSessionId"), SessionB.IsValid() && SessionB != SessionA);
	TestEqual(TEXT("Level B Settings DocumentSessionId matches SessionB"), Mode.Settings->DocumentSessionId, SessionB);
	TestEqual(TEXT("Level B SavedDocument DocumentSessionId matches SessionB"), Mode.SavedDocument->DocumentSessionId, SessionB);
	TestEqual(TEXT("Level B loaded its own single layer"), Mode.Settings->Layers.Num(), 1);
	TestEqual(TEXT("Level B loaded LayerB0Id"), Mode.Settings->Layers[0].LayerId, LayerB0Id);

	// Same-level Undo/Redo on Level B must continue working normally.
	Mode.Settings->AddLayer();
	TestEqual(TEXT("Level B now has 2 layers"), Mode.Settings->Layers.Num(), 2);
	TestTrue(TEXT("Same-level Undo on Level B succeeds"), GEditor->UndoTransaction());
	TestEqual(TEXT("Same-level Undo restores Level B to 1 layer"), Mode.Settings->Layers.Num(), 1);
	TestEqual(TEXT("Same-level Undo preserves LayerB0Id"), Mode.Settings->Layers[0].LayerId, LayerB0Id);
	TestEqual(TEXT("Same-level Undo preserves SessionB"), Mode.Settings->DocumentSessionId, SessionB);
	TestFalse(TEXT("Same-level Undo returns Level B to clean state"), Mode.IsDirty());

	TestTrue(TEXT("Same-level Redo on Level B succeeds"), GEditor->RedoTransaction());
	TestEqual(TEXT("Same-level Redo restores Level B to 2 layers"), Mode.Settings->Layers.Num(), 2);
	TestTrue(TEXT("Same-level Redo marks Level B dirty"), Mode.IsDirty());

	// Discard on Level B keeps SessionB intact.
	TestTrue(TEXT("DiscardWorkingData on Level B succeeds"), Mode.DiscardWorkingData());
	TestEqual(TEXT("DiscardWorkingData restores Level B to 1 layer"), Mode.Settings->Layers.Num(), 1);
	TestEqual(TEXT("DiscardWorkingData preserves SessionB"), Mode.Settings->DocumentSessionId, SessionB);
	TestTrue(TEXT("Undo of Discard succeeds within Level B"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo of Discard restores 2 layers on Level B"), Mode.Settings->Layers.Num(), 2);
	TestTrue(TEXT("Undo back to Level B baseline succeeds"), GEditor->UndoTransaction());
	TestEqual(TEXT("Back at Level B baseline (1 layer)"), Mode.Settings->Layers.Num(), 1);

	// Next Undo crosses the Level A -> Level B boundary and restores Level A's transaction snapshot into Settings.
	// PostUndo MUST detect the session mismatch, log a warning, and restore Level B from SavedDocument.
	AddExpectedMessagePlain(TEXT("crossed a target level boundary"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestTrue(TEXT("Cross-level Undo transaction executed"), GEditor->UndoTransaction());
	TestEqual(TEXT("Cross-level Undo retains Level B layer count"), Mode.Settings->Layers.Num(), 1);
	TestEqual(TEXT("Cross-level Undo retains Level B LayerId instead of Level A"), Mode.Settings->Layers[0].LayerId, LayerB0Id);
	if (TestEqual(TEXT("Cross-level Undo retains Level B triangle count"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1))
	{
		TestEqual(TEXT("Cross-level Undo retains Level B triangle owner"), Mode.Settings->WorkingData.TriangleLayerIds[0], LayerB0Id);
	}
	TestEqual(TEXT("Cross-level Undo restores active DocumentSessionId"), Mode.Settings->DocumentSessionId, SessionB);
	TestFalse(TEXT("Cross-level Undo leaves Level B clean"), Mode.IsDirty());
	TestEqual(TEXT("SelectionEditor remains synced to Level B layer"), Mode.SelectionEditor->Layer.LayerId, LayerB0Id);

	// Applying Level B must never overwrite LevelBStorage with Level A's data.
	TestTrue(TEXT("ApplyWorkingDataToLevel on Level B succeeds"), Mode.ApplyWorkingDataToLevel());
	if (TestEqual(TEXT("LevelBStorage retains 1 layer"), LevelBStorage->GetLayers().Num(), 1))
	{
		TestEqual(TEXT("LevelBStorage retains LayerB0Id"), LevelBStorage->GetLayers()[0].LayerId, LayerB0Id);
	}
	if (TestEqual(TEXT("LevelBStorage retains 1 triangle"), LevelBStorage->GetAuthoringData().TriangleLayerIds.Num(), 1))
	{
		TestEqual(TEXT("LevelBStorage retains Level B triangle owner"), LevelBStorage->GetAuthoringData().TriangleLayerIds[0], LayerB0Id);
	}

	return true;
}

// ============================================================================
// 10. [P1] AdvancePainting preserves pre-existing bEditPreviewDirty = true
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4AdvancePaintingPreservesDirtyTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.AdvancePaintingPreservesEditPreviewDirty",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4AdvancePaintingPreservesDirtyTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	ON_SCOPE_EXIT
	{
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;

	// Build and publish initial 1-tile document so EditPreview->IsReadyFor(TargetLevel) == true.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.RefreshDocumentState();
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	Mode.RememberPreview();

	TestTrue(TEXT("Initial EditPreview is ready"), Mode.EditPreview->IsReadyFor(World->PersistentLevel));
	TestEqual(TEXT("Initial EditPreview has 1 tile component"), GetBatch4PreviewComponents(*Mode.EditPreview).Num(), 1);

	// Mutate WorkingData + CPU Visualization (like PrepareSavePreview / CancelLiveShapePreview) while leaving
	// GPU EditPreview ready-but-stale with bEditPreviewDirty = true.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 1000.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	const FGuid NewRevision = Mode.Settings->DocumentRevision;
	Mode.RetireEditingCheckpoint();
	BuildAuthoringVisualization(Mode.Settings->WorkingData, Mode.Settings->Layers, Mode.Visualization);
	Mode.SyncCachedCoverageLayers();
	Mode.bVisualizationDirty = false;
	Mode.bEditPreviewDirty = true;
	Mode.PreviewRevision.Invalidate();

	// AdvancePainting must NOT clobber bEditPreviewDirty = true to false via !EditPreview->IsReadyFor(...),
	// and must NOT stamp the stale 1-tile GPU preview into EditPreview->History under NewRevision.
	Mode.AdvancePainting(MAX_int32, 0.0, /*bUpdatePreview=*/true);
	TestTrue(TEXT("AdvancePainting preserves pre-existing bEditPreviewDirty=true"), Mode.bEditPreviewDirty);
	TestFalse(TEXT("AdvancePainting does not advance PreviewRevision over stale GPU tiles"),
		Mode.PreviewRevision == NewRevision);
	TestFalse(TEXT("Stale GPU preview was not remembered under NewRevision"),
		Mode.EditPreview->QueueRestoreRevision(*World->PersistentLevel, NewRevision));

	// Subsequent AdvanceDocumentPreview rebuilds EditPreview with both tiles cleanly.
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	TestFalse(TEXT("AdvanceDocumentPreview clears bEditPreviewDirty"), Mode.bEditPreviewDirty);
	TestEqual(TEXT("Rebuilt EditPreview now renders both tiles"), GetBatch4PreviewComponents(*Mode.EditPreview).Num(), 2);

	return true;
}

// ============================================================================
// 11. [P1] Color change during in-flight QueueRestoreRevision updates queued tiles without split-color History
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4ColorChangeDuringRestoreTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.ColorChangeDuringRestoreUpdatesQueuedTiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4ColorChangeDuringRestoreTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional);
	ON_SCOPE_EXIT
	{
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
	const FLinearColor RedColor(0.9f, 0.1f, 0.1f, 0.35f);
	const FLinearColor BlueColor(0.1f, 0.2f, 0.9f, 0.40f);
	const FLinearColor GreenColor(0.1f, 0.85f, 0.2f, 0.30f);
	Mode.Settings->Layers[0].DebugColor = RedColor;

	// Rev1: two tiles (Tile (0,0) and Tile (3,0)) in Red.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 1000.0, 0.0, 100.0);
	const FComposableCameraMeshSurfaceAuthoringData Rev1Data = Mode.Settings->WorkingData;
	Mode.Settings->TouchDocument();
	const FGuid Rev1 = Mode.Settings->DocumentRevision;
	Mode.RefreshDocumentState();
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	Mode.RememberPreview();

	TestEqual(TEXT("Rev1 renders 2 tile components"), GetBatch4PreviewComponents(*Mode.EditPreview).Num(), 2);
	TestTrue(TEXT("Rev1 checkpoint remembered"), Mode.EditPreview->FindCheckpoint(Rev1).IsValid());

	// Rev2: mutate only Tile (3,0) via regional update so Tile (0,0) keeps its Rev1 SharedGeometry pointer.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 1020.0, 20.0, 80.0);
	Mode.Settings->TouchDocument();
	BuildAuthoringVisualization(Mode.Settings->WorkingData, Mode.Settings->Layers, Mode.Visualization);
	Mode.SyncCachedCoverageLayers();
	Mode.bVisualizationDirty = false;
	const FBox2D Tile3DirtyBounds(FVector2D(1010.0, 10.0), FVector2D(1105.0, 105.0));
	Mode.EditPreview->Update(*World->PersistentLevel, FTransform::Identity, Mode.Visualization, Mode.Settings->Layers, &Tile3DirtyBounds);
	Mode.bEditPreviewDirty = false;
	Mode.RememberPreview();
	TestEqual(TEXT("Rev2 renders 2 tile components"), GetBatch4PreviewComponents(*Mode.EditPreview).Num(), 2);

	// Queue historical restore back to Rev1: Tile (0,0) stays live in Components while Tile (3,0) is queued in Ready.
	Mode.Settings->WorkingData = Rev1Data;
	Mode.Settings->DocumentRevision = Rev1;
	Mode.RefreshDocumentState();
	TestTrue(TEXT("Rev1 restore is in-flight with queued tile"), Mode.EditPreview->HasQueuedUpdates());
	TestEqual(TEXT("Only changed Tile (3,0) is queued while Tile (0,0) remains live"),
		Mode.EditPreview->GetQueuedTileCount(), 1);

	// Change Layer 0 DebugColor to Blue while Tile (3,0) is still queued in QueuedUpdate->Ready.
	Mode.SelectionEditor->Layer = Mode.Settings->Layers[0];
	Mode.SelectionEditor->Layer.DebugColor = BlueColor;
	Mode.ApplySelectedLayer();
	const FGuid BlueRevision = Mode.Settings->DocumentRevision;

	TestTrue(TEXT("Queued restore update still pending immediately after ApplySelectedLayer"),
		Mode.EditPreview->HasQueuedUpdates());
	TestFalse(TEXT("ApplySelectedLayer does not advance PreviewRevision while restore updates are queued"),
		Mode.PreviewRevision == BlueRevision);
	TestFalse(TEXT("ApplySelectedLayer does not remember partial split-color revision while queued"),
		Mode.EditPreview->FindCheckpoint(BlueRevision).IsValid());

	// Drain queued restore via AdvancePainting: both live Tile (0,0) and newly published Tile (3,0) must be Blue.
	Mode.AdvancePainting(MAX_int32, 0.0, /*bUpdatePreview=*/true);
	TestFalse(TEXT("Queued restore updates drained"), Mode.EditPreview->HasQueuedUpdates());
	TestEqual(TEXT("PreviewRevision recorded once restore finishes"), Mode.PreviewRevision, BlueRevision);

	const auto BlueComponents = GetBatch4PreviewComponents(*Mode.EditPreview);
	if (!TestEqual(TEXT("Both tiles present after drained restore"), BlueComponents.Num(), 2))
	{
		return false;
	}
	for (const auto* Component : BlueComponents)
	{
		TestTrue(TEXT("Every live and formerly-queued tile has uniform Blue fill color"),
			Component->GetFillColor().Equals(BlueColor, 1.e-4f));
	}

	// Switch to Green then restore BlueRevision from History to prove History recorded uniform Blue (no split Red/Blue).
	Mode.SelectionEditor->Layer = Mode.Settings->Layers[0];
	Mode.SelectionEditor->Layer.DebugColor = GreenColor;
	Mode.ApplySelectedLayer();

	TestTrue(TEXT("QueueRestoreRevision for BlueRevision succeeds"),
		Mode.EditPreview->QueueRestoreRevision(*World->PersistentLevel, BlueRevision));
	Mode.EditPreview->AdvanceQueuedUpdates(*World->PersistentLevel, FTransform::Identity, Mode.Settings->Layers, 0.0);
	const auto RestoredBlueComponents = GetBatch4PreviewComponents(*Mode.EditPreview);
	if (!TestEqual(TEXT("Both tiles present after restoring BlueRevision"), RestoredBlueComponents.Num(), 2))
	{
		return false;
	}
	for (const auto* Component : RestoredBlueComponents)
	{
		TestTrue(TEXT("History snapshot for BlueRevision restores uniform Blue on all tiles"),
			Component->GetFillColor().Equals(BlueColor, 1.e-4f));
	}

	return true;
}

// ============================================================================
// 12. [P0] LastProbeResult.MatchedLayers uses weak refs safe after Profile/Storage GC,
//     non-target streaming sublevel removal, and Mode Exit()
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4ProbeWeakRefsAndExitTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.ProbeResultWeakRefsSafeAfterProfileGCAndExit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4ProbeWeakRefsAndExitTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	TStrongObjectPtr<UWorld> WorldGuard(World);
	ON_SCOPE_EXIT
	{
		WorldGuard.Reset();
		World->DestroyWorld(false);
	};

	AComposableCameraMeshSurfaceStorageActor* StorageActor =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("StorageActor spawned"), StorageActor)) { return false; }

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	// Pre-assign un-initted Toolkit so Enter() binds lifecycle delegates without a live LevelEditor host.
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		if (!bExited)
		{
			Mode.Toolkit.Reset();
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	TStrongObjectPtr<UComposableCameraMeshProfile> TransientProfile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transient));
	if (!TestNotNull(TEXT("Transient Profile created"), TransientProfile.Get())) { return false; }

	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
	Mode.Settings->Layers[0].Name = TEXT("ProbeGCZone");
	Mode.Settings->Layers[0].bEnabled = true;
	Mode.Settings->Layers[0].Profile = TransientProfile.Get();
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 120.0, 0.0);
	Mode.Settings->TouchDocument();
	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Probe;

	FHitResult GroundHit;
	GroundHit.bBlockingHit = true;
	GroundHit.ImpactPoint = FVector(30.0, 30.0, 0.0);
	GroundHit.ImpactNormal = FVector::UpVector;
	Mode.bHasHoverHit = true;
	Mode.HoverHit = GroundHit;

	// 1. Populate LastProbeResult via EvaluateProbeAtWorldHit and verify live weak references.
	Mode.EvaluateProbeAtWorldHit(GroundHit, /*SurfaceTolerance=*/15.0, Mode.LastProbeResult);
	if (!TestEqual(TEXT("Probe matched 1 layer"), Mode.LastProbeResult.MatchedLayers.Num(), 1))
	{
		return false;
	}
	TestTrue(TEXT("Matched layer weak Profile is valid before GC"),
		Mode.LastProbeResult.MatchedLayers[0].Profile.IsValid());
	TestEqual(TEXT("Matched layer weak Profile resolves to TransientProfile"),
		Mode.LastProbeResult.MatchedLayers[0].Profile.Get(), TransientProfile.Get());
	TestTrue(TEXT("Matched layer weak StorageActor is valid before destroy/GC"),
		Mode.LastProbeResult.MatchedLayers[0].StorageActor.IsValid());
	TestEqual(TEXT("Matched layer weak StorageActor resolves to StorageActor"),
		Mode.LastProbeResult.MatchedLayers[0].StorageActor.Get(), StorageActor);

	// 2. Clear strong references on the Profile and destroy StorageActor, mark garbage, and run GC.
	Mode.Settings->Layers[0].Profile = nullptr;
	if (Mode.SavedDocument && Mode.SavedDocument->Layers.IsValidIndex(0))
	{
		Mode.SavedDocument->Layers[0].Profile = nullptr;
	}
	UComposableCameraMeshProfile* RawProfile = TransientProfile.Get();
	TransientProfile.Reset();
	RawProfile->MarkAsGarbage();
	World->DestroyActor(StorageActor);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	// 3. Weak refs in LastProbeResult must be safely invalidated with no dangling pointer dereference.
	if (!TestEqual(TEXT("MatchedLayers entry retained until next probe/reset"), Mode.LastProbeResult.MatchedLayers.Num(), 1))
	{
		return false;
	}
	TestFalse(TEXT("Matched layer weak Profile is invalid after GC"),
		Mode.LastProbeResult.MatchedLayers[0].Profile.IsValid());
	TestNull(TEXT("Matched layer weak Profile.Get() returns nullptr after GC"),
		Mode.LastProbeResult.MatchedLayers[0].Profile.Get());
	TestFalse(TEXT("Matched layer weak StorageActor is invalid after destroy + GC"),
		Mode.LastProbeResult.MatchedLayers[0].StorageActor.IsValid());
	TestNull(TEXT("Matched layer weak StorageActor.Get() returns nullptr after destroy + GC"),
		Mode.LastProbeResult.MatchedLayers[0].StorageActor.Get());
	TestFalse(TEXT("GetProbeDiagnosticText remains safe after Profile GC"),
		Mode.GetProbeDiagnosticText().IsEmpty());

	// 3b. Removing any streaming sublevel from the active World resets LastProbeResult even when != TargetLevel.
	{
		UWorld* OtherWorld = UWorld::CreateWorld(EWorldType::Editor, false);
		if (!TestNotNull(TEXT("OtherWorld created for non-target level check"), OtherWorld)) { return false; }
		ON_SCOPE_EXIT { OtherWorld->DestroyWorld(false); };

		Mode.HandleLevelRemovedFromWorld(OtherWorld->PersistentLevel, World);
		TestTrue(TEXT("Non-target sublevel removal resets LastProbeResult.MatchedLayers"),
			Mode.LastProbeResult.MatchedLayers.IsEmpty());
		TestFalse(TEXT("Non-target sublevel removal clears LastProbeResult.bHasGroundHit"),
			Mode.LastProbeResult.bHasGroundHit);
	}

	// 4. Re-populate LastProbeResult and verify Exit() resets it completely.
	Mode.EvaluateProbeAtWorldHit(GroundHit, /*SurfaceTolerance=*/15.0, Mode.LastProbeResult);
	if (!TestEqual(TEXT("Probe re-matched 1 layer before Exit"), Mode.LastProbeResult.MatchedLayers.Num(), 1))
	{
		return false;
	}
	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;

	TestTrue(TEXT("Exit() resets LastProbeResult.MatchedLayers"),
		Mode.LastProbeResult.MatchedLayers.IsEmpty());
	TestFalse(TEXT("Exit() clears LastProbeResult.bHasGroundHit"),
		Mode.LastProbeResult.bHasGroundHit);

	return true;
}

// ============================================================================
// 13. [P1] Locked TargetLevel blocks FindOrCreateStorageActor & ApplyWorkingDataToLevel
//     even when a StorageActor already exists in the Level
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshLockedDraftTest,
	"ComposableCameraSystem.Editor.MeshCamera.LockedDraftSurvivesLevelSwitch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshLockedDraftTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(World);
	ON_SCOPE_EXIT { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); };
	ULevel* Original = World->PersistentLevel;
	ULevel* Other = NewObject<ULevel>(World, NAME_None, RF_Transient);
	Other->OwningWorld = World;
	Other->bIsVisible = true;
	World->AddLevel(Other);
	ON_SCOPE_EXIT
	{
		Original->bLocked = false;
		World->SetCurrentLevel(Original);
		World->RemoveLevel(Other);
		Other->OwningWorld = nullptr;
	};

	auto* Actor = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.AddDefaulted_GetRef().LayerId = FGuid::NewGuid();
	Actor->SetAuthoringData(Layers, FComposableCameraMeshSurfaceAuthoringData());

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.Settings->OnLayerDataChanged.BindRaw(&Mode, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);
	ON_SCOPE_EXIT
	{
		Mode.CancelDocumentBuild();
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};
	UTEST_TRUE("Open the original level", Mode.InitializeWorkingDocument());
	Mode.Settings->AddLayer();
	const FGuid Added = Mode.Settings->GetActiveLayerId();
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Added, 0.0);
	Mode.Settings->NotifyLayerDataChanged();
	UTEST_TRUE("Editing did not yet apply to the actor", Mode.IsDirty() && Actor->GetLayers().Num() == 1);

	Original->bLocked = true;
	World->SetCurrentLevel(Other);
	Mode.HandleTargetLevelChanged();
	UTEST_TRUE("The document followed the current level", Mode.TargetLevel.Get() == Other);
	UTEST_TRUE("The new level does not inherit the draft", Mode.Settings->WorkingData.Indices.IsEmpty() && !Mode.IsDirty());
	UTEST_EQUAL("Switch did not modify the locked level", Actor->GetLayers().Num(), 1);

	World->SetCurrentLevel(Original);
	Mode.HandleTargetLevelChanged();
	UTEST_TRUE("Unapplied draft is restored on returning to its level", Mode.IsDirty() && Mode.Settings->GetActiveLayerId() == Added);
	UTEST_TRUE("The draft retains geometry and ownership", Mode.Settings->WorkingData.TriangleLayerIds.Contains(Added));
	UTEST_FALSE("Applying is still blocked while locked", Mode.ApplyWorkingDataToLevel());
	Original->bLocked = false;
	UTEST_TRUE("Applying is allowed after unlock", Mode.ApplyWorkingDataToLevel());
	UTEST_TRUE("Restored layer reaches the original actor", Actor->GetAuthoringData().TriangleLayerIds.Contains(Added));

	// Hiding a persistent level only toggles visibility and reconciles the editor.
	Mode.Settings->AddLayer();
	const FGuid Pending = Mode.Settings->GetActiveLayerId();
	Original->bLocked = true;
	Original->bIsVisible = false;
	Mode.ReconcileTargetLevelVisibility();
	UTEST_TRUE("Hidden persistent level detaches", Mode.IsDocumentDetached());
	Original->bIsVisible = true;
	Mode.ReconcileTargetLevelVisibility();
	UTEST_TRUE("Showing the persistent level restores its locked draft", Mode.IsDirty() && Mode.Settings->GetActiveLayerId() == Pending);
	UTEST_EQUAL("Hiding did not write the locked actor", Actor->GetLayers().Num(), 2);

	// Hiding a loaded sublevel issues removal callbacks without unloading its package.
	World->SetCurrentLevel(Other);
	Mode.HandleTargetLevelChanged();
	Other->bLocked = true;
	Mode.Settings->AddLayer();
	const FGuid OtherAdded = Mode.Settings->GetActiveLayerId();
	Mode.HandlePreLevelRemovedFromWorld(Other, World);
	Other->bIsVisible = false;
	Other->bIsBeingRemoved = true;
	FWorldDelegates::LevelRemovedFromWorld.Broadcast(Other, World);
	Mode.HandleLevelRemovedFromWorld(Other, World);
	Other->bIsBeingRemoved = false;
	Other->bIsVisible = true;
	Mode.HandleLevelAddedToWorld(Other, World);
	UTEST_TRUE("Showing the loaded sublevel restores its own draft", Mode.IsDirty() && Mode.Settings->GetActiveLayerId() == OtherAdded);
	UTEST_TRUE("Locked sublevel remained free of storage actors", Other->Actors.IsEmpty());
	Other->bLocked = false;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshLockedDraftReopenTest,
	"ComposableCameraSystem.Editor.MeshCamera.LockedDraftReopenAndActorChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshLockedDraftReopenTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	GEngine->CreateNewWorldContext(EWorldType::Editor).SetCurrentWorld(World);
	ON_SCOPE_EXIT { World->DestroyWorld(false); GEngine->DestroyWorldContext(World); };
	auto* Actor = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.AddDefaulted_GetRef().LayerId = FGuid::NewGuid();
	Actor->SetAuthoringData(Layers, FComposableCameraMeshSurfaceAuthoringData());
	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	const auto Reopen = [&Mode]()
	{
		Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
		Mode.Enter();
		Mode.Toolkit.Reset();
	};

	Reopen();
	Mode.Settings->AddLayer();
	const FGuid Added = Mode.Settings->GetActiveLayerId();
	World->PersistentLevel->bLocked = true;
	Mode.Exit();
	TestEqual(TEXT("Exit did not change the locked actor"), Actor->GetLayers().Num(), 1);
	Reopen();
	TestTrue(TEXT("Recycled mode restores the pending layer"), Mode.IsDirty() && Mode.Settings->GetActiveLayerId() == Added);
	Mode.Exit();

	World->PersistentLevel->bLocked = false;
	Layers[0].Name = TEXT("New authoring data");
	Actor->SetAuthoringData(Layers, FComposableCameraMeshSurfaceAuthoringData());
	Reopen();
	TestTrue(TEXT("A newer actor revision takes precedence over the stale draft"),
		!Mode.IsDirty() && Mode.Settings->Layers.Num() == 1 && Mode.Settings->Layers[0].Name == Layers[0].Name);
	Mode.Exit();
	TestEqual(TEXT("No stale edit was written on exit"), Actor->GetLayers().Num(), 1);
	Mode.Owner = nullptr;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4LockedLevelBlocksApplyTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.LockedLevelBlocksApplyOnExistingStorageActor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4LockedLevelBlocksApplyTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AComposableCameraMeshSurfaceStorageActor* StorageActor =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("Existing StorageActor spawned"), StorageActor)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> InitialLayers;
	InitialLayers.AddDefaulted();
	const FGuid LayerId = FGuid::NewGuid();
	InitialLayers[0].LayerId = LayerId;
	InitialLayers[0].Name = TEXT("LockedLevelLayer");
	FComposableCameraMeshSurfaceAuthoringData InitialData;
	AddBatch4FlatTriangle(InitialData, LayerId, 0.0, 0.0, 100.0);
	StorageActor->SetAuthoringData(InitialLayers, InitialData);
	const TArray<FVector3f> OriginalVertices = StorageActor->GetAuthoringData().Vertices;
	const TArray<int32> OriginalIndices = StorageActor->GetAuthoringData().Indices;

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	ON_SCOPE_EXIT
	{
		Mode.CancelDocumentBuild();
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	TestEqual(TEXT("Existing StorageActor bound"), Mode.StorageActor.Get(), StorageActor);
	const FGuid InitialAppliedRevision = Mode.LastAppliedRevision;
	TestTrue(TEXT("LastAppliedRevision initialized on load"), InitialAppliedRevision.IsValid());

	// Lock TargetLevel and make an unsaved geometry edit on Settings.
	World->PersistentLevel->bLocked = true;
	ON_SCOPE_EXIT { World->PersistentLevel->bLocked = false; };
	if (!TestTrue(TEXT("TargetLevel reports locked via FLevelUtils::IsLevelLocked"),
		FLevelUtils::IsLevelLocked(World->PersistentLevel) && Mode.IsTargetLevelLocked()))
	{
		return false;
	}

	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 300.0, 0.0, 120.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;

	TestNull(TEXT("FindOrCreateStorageActor returns nullptr on locked level even with existing StorageActor"),
		Mode.FindOrCreateStorageActor());
	TestFalse(TEXT("ApplyWorkingDataToLevel returns false on locked level"),
		Mode.ApplyWorkingDataToLevel());

	TestEqual(TEXT("StorageActor retains original triangle count"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("StorageActor retains exact original vertices"),
		StorageActor->GetAuthoringData().Vertices == OriginalVertices);
	TestTrue(TEXT("StorageActor retains exact original indices"),
		StorageActor->GetAuthoringData().Indices == OriginalIndices);
	TestEqual(TEXT("LastAppliedRevision did not advance when apply was blocked"),
		Mode.LastAppliedRevision, InitialAppliedRevision);
	TestTrue(TEXT("Mode stays dirty after blocked apply"), Mode.IsDirty());

	// Unlocking TargetLevel allows ApplyWorkingDataToLevel to succeed and update StorageActor.
	World->PersistentLevel->bLocked = false;
	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds once level is unlocked"),
		Mode.ApplyWorkingDataToLevel());
	TestEqual(TEXT("StorageActor updated to 2 triangles after unlock + apply"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 2);
	TestEqual(TEXT("LastAppliedRevision matches applied DocumentRevision"),
		Mode.LastAppliedRevision, Mode.Settings->DocumentRevision);

	return true;
}

// ============================================================================
// 14. [P1] PostSaveWorldWithContext does not clear IsDirty or overwrite SavedDocument
//     when working edits were not applied to StorageActor
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4PostSaveSkippedApplyTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PostSaveWorldDoesNotClearDirtyWhenApplySkipped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4PostSaveSkippedApplyTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AComposableCameraMeshSurfaceStorageActor* StorageActor =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("Existing StorageActor spawned"), StorageActor)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> InitialLayers;
	InitialLayers.AddDefaulted();
	const FGuid LayerId = FGuid::NewGuid();
	InitialLayers[0].LayerId = LayerId;
	InitialLayers[0].Name = TEXT("SavedLayer");
	FComposableCameraMeshSurfaceAuthoringData InitialData;
	AddBatch4FlatTriangle(InitialData, LayerId, 0.0, 0.0, 100.0);
	StorageActor->SetAuthoringData(InitialLayers, InitialData);
	const TArray<FVector3f> OriginalVertices = StorageActor->GetAuthoringData().Vertices;

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	// Pre-assign un-initted Toolkit so Enter() binds lifecycle delegates without a live LevelEditor host.
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		if (!bExited)
		{
			Mode.Toolkit.Reset();
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	const FGuid InitialRevision = Mode.Settings->DocumentRevision;
	TestEqual(TEXT("Existing StorageActor bound on Enter"), Mode.StorageActor.Get(), StorageActor);
	TestFalse(TEXT("Mode starts clean"), Mode.IsDirty());
	TestEqual(TEXT("SavedRevision matches initial revision"), Mode.SavedRevision, InitialRevision);
	TestEqual(TEXT("LastAppliedRevision matches initial revision"), Mode.LastAppliedRevision, InitialRevision);

	// Ensure packages look cleanly saved on disk, then lock the level so Apply is skipped.
	StorageActor->GetPackage()->SetDirtyFlag(false);
	Mode.TargetLevel->GetPackage()->SetDirtyFlag(false);
	World->PersistentLevel->bLocked = true;
	ON_SCOPE_EXIT { World->PersistentLevel->bLocked = false; };

	// Dirty working Settings without applying to StorageActor.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 400.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	const FGuid UnappliedRevision = Mode.Settings->DocumentRevision;
	TestTrue(TEXT("Unapplied edit advances DocumentRevision beyond LastAppliedRevision"),
		UnappliedRevision != Mode.LastAppliedRevision);
	TestFalse(TEXT("ApplyWorkingDataToLevel is skipped while TargetLevel is locked"),
		Mode.ApplyWorkingDataToLevel());

	// Simulate an unrelated package save completing with clean actor/level packages.
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), StorageActor->GetPackage(), PostSaveContext);
	}

	TestTrue(TEXT("PackageSaved keeps IsDirty true when edits were not applied"), Mode.IsDirty());
	TestEqual(TEXT("PackageSaved preserves original SavedRevision"), Mode.SavedRevision, InitialRevision);
	TestEqual(TEXT("PackageSaved preserves original LastAppliedRevision"), Mode.LastAppliedRevision, InitialRevision);
	if (TestNotNull(TEXT("SavedDocument remains valid"), Mode.SavedDocument.Get()))
	{
		TestEqual(TEXT("SavedDocument retains original 1 triangle rather than unapplied edit"),
			Mode.SavedDocument->WorkingData.TriangleLayerIds.Num(), 1);
		TestTrue(TEXT("SavedDocument retains exact original vertices"),
			Mode.SavedDocument->WorkingData.Vertices == OriginalVertices);
	}

	// Unlock, apply, mark packages clean, and fire PackageSaved -> now clean save advances checkpoint.
	World->PersistentLevel->bLocked = false;
	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds after unlock"), Mode.ApplyWorkingDataToLevel());
	TestEqual(TEXT("LastAppliedRevision advances to UnappliedRevision after apply"),
		Mode.LastAppliedRevision, UnappliedRevision);
	StorageActor->GetPackage()->SetDirtyFlag(false);
	Mode.TargetLevel->GetPackage()->SetDirtyFlag(false);
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), StorageActor->GetPackage(), PostSaveContext);
	}

	TestFalse(TEXT("Clean PackageSaved clears IsDirty after matching Apply"), Mode.IsDirty());
	TestEqual(TEXT("Clean PackageSaved advances SavedRevision to applied revision"), Mode.SavedRevision, UnappliedRevision);
	TestEqual(TEXT("SavedDocument updated to 2 triangles after real apply + save"),
		Mode.SavedDocument->WorkingData.TriangleLayerIds.Num(), 2);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	TestFalse(TEXT("Exit() invalidates LastAppliedRevision"), Mode.LastAppliedRevision.IsValid());

	return true;
}

// ============================================================================
// 15. [P1-1] PreSaveWorldWithContext ignores AutoSave / procedural / sublevel mismatch,
//     while PackageSavedWithContextEvent clears dirty state only on matching real saves
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4PreSaveAutoSaveAndSublevelTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PreSaveIgnoresAutoSaveAndSublevelMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4PreSaveAutoSaveAndSublevelTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	UWorld* OtherWorld = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World) || !TestNotNull(TEXT("OtherWorld created"), OtherWorld))
	{
		if (World) { World->DestroyWorld(false); }
		if (OtherWorld) { OtherWorld->DestroyWorld(false); }
		return false;
	}
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
		OtherWorld->DestroyWorld(false);
	};

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		if (!bExited)
		{
			Mode.Toolkit.Reset();
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	const FGuid EditedRevision = Mode.Settings->DocumentRevision;

	// 1. AutoSave flag (SAVE_FromAutosave) must NOT auto-apply dirty edits to the Level.
	{
		FObjectSaveContextData SaveData;
		SaveData.SaveFlags = SAVE_FromAutosave;
		FObjectPreSaveContext PreSaveContext(SaveData);
		FEditorDelegates::PreSaveWorldWithContext.Broadcast(World, PreSaveContext);
	}
	TestNull(TEXT("PreSaveWorld ignores SAVE_FromAutosave"), Mode.StorageActor.Get());
	TestNotEqual(TEXT("AutoSave did not advance LastAppliedRevision"), Mode.LastAppliedRevision, EditedRevision);

	// 2. Procedural save must NOT auto-apply dirty edits to the Level.
	{
		FObjectSaveContextData SaveData;
		SaveData.bProceduralSave = true;
		FObjectPreSaveContext PreSaveContext(SaveData);
		FEditorDelegates::PreSaveWorldWithContext.Broadcast(World, PreSaveContext);
	}
	TestNull(TEXT("PreSaveWorld ignores procedural save"), Mode.StorageActor.Get());

	// 3. Different UWorld whose PersistentLevel != TargetLevel must NOT trigger apply.
	{
		FObjectSaveContextData SaveData;
		SaveData.SaveFlags = SAVE_None;
		FObjectPreSaveContext PreSaveContext(SaveData);
		FEditorDelegates::PreSaveWorldWithContext.Broadcast(OtherWorld, PreSaveContext);
	}
	TestNull(TEXT("PreSaveWorld ignores world whose PersistentLevel != TargetLevel"), Mode.StorageActor.Get());

	// 4. Real user save of the UWorld whose PersistentLevel == TargetLevel applies working data.
	{
		FObjectSaveContextData SaveData;
		SaveData.SaveFlags = SAVE_None;
		FObjectPreSaveContext PreSaveContext(SaveData);
		FEditorDelegates::PreSaveWorldWithContext.Broadcast(World, PreSaveContext);
	}
	AComposableCameraMeshSurfaceStorageActor* Actor = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("Matching real PreSaveWorld spawned and populated StorageActor"), Actor))
	{
		return false;
	}
	TestEqual(TEXT("Matching real PreSaveWorld advanced LastAppliedRevision"), Mode.LastAppliedRevision, EditedRevision);
	TestTrue(TEXT("Pending save discard flag armed until real package save finishes"), Mode.bPendingSaveNeedsDiscard);

	// Mark packages clean to test PackageSavedWithContextEvent filters.
	Actor->GetPackage()->SetDirtyFlag(false);
	Mode.TargetLevel->GetPackage()->SetDirtyFlag(false);

	// 5. AutoSave / KeepDirty / unrelated package events must NOT clear dirty state.
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		SaveData.SaveFlags = SAVE_FromAutosave;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Actor->GetPackage(), PostSaveContext);
	}
	TestTrue(TEXT("PackageSaved ignores SAVE_FromAutosave"), Mode.IsDirty());

	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		SaveData.SaveFlags = SAVE_KeepDirty;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Actor->GetPackage(), PostSaveContext);
	}
	TestTrue(TEXT("PackageSaved ignores SAVE_KeepDirty"), Mode.IsDirty());

	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), OtherWorld->PersistentLevel->GetPackage(), PostSaveContext);
	}
	TestTrue(TEXT("PackageSaved ignores unrelated level package"), Mode.IsDirty());

	// 6. Clean user PackageSaved for Actor/Level package clears dirty state & advances SavedRevision.
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		SaveData.SaveFlags = SAVE_None;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Actor->GetPackage(), PostSaveContext);
	}
	TestFalse(TEXT("Clean PackageSaved clears IsDirty when LastAppliedRevision matches"), Mode.IsDirty());
	TestFalse(TEXT("Clean PackageSaved clears bPendingSaveNeedsDiscard"), Mode.bPendingSaveNeedsDiscard);
	TestFalse(TEXT("Clean PackageSaved clears bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
	TestEqual(TEXT("Clean PackageSaved advances SavedRevision"), Mode.SavedRevision, EditedRevision);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	return true;
}

// ============================================================================
// 16. [P1-3] CanDiscardWorkingData and DiscardWorkingData respect locked Level
//     when bPendingSaveNeedsDiscard is true
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4DiscardBlockedInLockedLevelTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.DiscardBlockedWhenPendingSaveActorInLockedLevel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4DiscardBlockedInLockedLevelTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	ON_SCOPE_EXIT
	{
		World->PersistentLevel->bLocked = false;
		Mode.CancelDocumentBuild();
		Mode.EditPreview->Reset();
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;

	// Part A: Newly created StorageActor (bPendingSaveCreatedActor == true) locked after Apply.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	TestTrue(TEXT("ApplyWorkingDataToLevel spawns StorageActor on unlocked level"), Mode.ApplyWorkingDataToLevel());
	AComposableCameraMeshSurfaceStorageActor* StorageActor = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("StorageActor spawned"), StorageActor)) { return false; }
	TestTrue(TEXT("bPendingSaveNeedsDiscard is true"), Mode.bPendingSaveNeedsDiscard);
	TestTrue(TEXT("bPendingSaveCreatedActor is true"), Mode.bPendingSaveCreatedActor);
	TestTrue(TEXT("CanDiscardWorkingData is true while level is unlocked"), Mode.CanDiscardWorkingData());

	World->PersistentLevel->bLocked = true;
	TestFalse(TEXT("CanDiscardWorkingData returns false when PendingSaveActor's Level is locked"),
		Mode.CanDiscardWorkingData());
	AddExpectedMessagePlain(TEXT("Mesh layer discard blocked"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("DiscardWorkingData returns false when PendingSaveActor's Level is locked"),
		Mode.DiscardWorkingData());
	TestTrue(TEXT("Newly created StorageActor remains valid and intact"),
		IsValid(StorageActor) && !StorageActor->IsActorBeingDestroyed());
	TestEqual(TEXT("StorageActor retains applied triangle"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("bPendingSaveNeedsDiscard stays armed after blocked discard"), Mode.bPendingSaveNeedsDiscard);
	TestEqual(TEXT("WorkingData stays intact when discard is blocked"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);

	// Part B: Pre-existing StorageActor (bPendingSaveCreatedActor == false) mutated by Apply, then locked.
	World->PersistentLevel->bLocked = false;
	Mode.CaptureSavedDocument();
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 300.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	TestTrue(TEXT("Second Apply updates existing StorageActor"), Mode.ApplyWorkingDataToLevel());
	TestTrue(TEXT("bPendingSaveNeedsDiscard is true for existing actor"), Mode.bPendingSaveNeedsDiscard);
	TestFalse(TEXT("bPendingSaveCreatedActor is false for existing actor"), Mode.bPendingSaveCreatedActor);
	TestEqual(TEXT("StorageActor now holds 2 triangles"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 2);

	World->PersistentLevel->bLocked = true;
	TestFalse(TEXT("CanDiscardWorkingData returns false for locked existing actor"), Mode.CanDiscardWorkingData());
	AddExpectedMessagePlain(TEXT("Mesh layer discard blocked"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	TestFalse(TEXT("DiscardWorkingData returns false for locked existing actor"), Mode.DiscardWorkingData());
	TestEqual(TEXT("Locked existing StorageActor retains its 2 triangles untouched"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 2);

	// Unlocking re-enables Discard and cleanly reverts StorageActor back to 1 triangle.
	World->PersistentLevel->bLocked = false;
	TestTrue(TEXT("CanDiscardWorkingData returns true once level is unlocked"), Mode.CanDiscardWorkingData());
	TestTrue(TEXT("DiscardWorkingData succeeds once level is unlocked"), Mode.DiscardWorkingData());
	TestEqual(TEXT("Unlocked Discard reverts StorageActor to saved 1 triangle"),
		StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 1);

	return true;
}

// ============================================================================
// 17. [P1-2] PreLevelRemoved flushes, LevelRemoved clears stale state with valid session id,
//     and LevelAddedToWorld re-attaches cleanly
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4LevelRemovedAndAddedTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.LevelRemovedClearsStateAndLevelAddedReattaches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4LevelRemovedAndAddedTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		World->PersistentLevel->bIsBeingRemoved = false;
		World->PersistentLevel->bIsVisible = true;
		if (!bExited)
		{
			Mode.Toolkit.Reset();
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	const FGuid InitialSessionId = Mode.CurrentDocumentSessionId;
	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	Mode.Settings->Layers[0].Name = TEXT("RemovedLevelLayer");
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 0.0, 0.0, 120.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;

	// Seed ProbeRuntimeCache and ShapeOverlays so we verify removal clears both.
	FHitResult GroundHit;
	GroundHit.bBlockingHit = true;
	GroundHit.ImpactPoint = FVector(20.0, 20.0, 0.0);
	GroundHit.ImpactNormal = FVector::UpVector;
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, Mode.LastProbeResult);
	Mode.ShapeOverlays.AddDefaulted();
	TestTrue(TEXT("ProbeCacheRevision populated before removal"), Mode.ProbeCacheRevision.IsValid());
	TestFalse(TEXT("ProbeRuntimeCache populated before removal"), Mode.ProbeRuntimeCache.Indices.IsEmpty());
	TestNull(TEXT("No StorageActor exists before PreLevelRemoved"), Mode.StorageActor.Get());

	// 1. PreLevelRemovedFromWorld flushes dirty working data BEFORE level teardown.
	FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	AComposableCameraMeshSurfaceStorageActor* FlushedActor = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("PreLevelRemoved flushed working data to StorageActor"), FlushedActor))
	{
		return false;
	}
	TestEqual(TEXT("Flushed StorageActor holds 1 authored triangle"),
		FlushedActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("Flush armed bPendingSaveNeedsDiscard"), Mode.bPendingSaveNeedsDiscard);

	// 2. LevelRemovedFromWorld with current level still pointing at RemovedLevel detaches and clears stale state.
	World->PersistentLevel->bIsBeingRemoved = true;
	World->PersistentLevel->bIsVisible = false;
	FWorldDelegates::LevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	World->PersistentLevel->bIsBeingRemoved = false;

	TestFalse(TEXT("TargetLevel cleared on removal"), Mode.TargetLevel.IsValid());
	TestFalse(TEXT("StorageActor cleared on removal"), Mode.StorageActor.IsValid());
	TestFalse(TEXT("PendingSaveActor cleared on removal"), Mode.PendingSaveActor.IsValid());
	TestFalse(TEXT("bPendingSaveNeedsDiscard cleared on removal"), Mode.bPendingSaveNeedsDiscard);
	TestFalse(TEXT("bPendingSaveCreatedActor cleared on removal"), Mode.bPendingSaveCreatedActor);
	TestFalse(TEXT("IsDirty cleared on removal"), Mode.IsDirty());
	TestTrue(TEXT("Settings WorkingData cleared on removal"), Mode.Settings->WorkingData.Indices.IsEmpty());
	TestTrue(TEXT("Settings Layers cleared on removal"), Mode.Settings->Layers.IsEmpty());
	TestTrue(TEXT("SavedDocument WorkingData cleared on removal"),
		Mode.SavedDocument && Mode.SavedDocument->WorkingData.Indices.IsEmpty());
	TestTrue(TEXT("SavedDocument Layers cleared on removal"),
		Mode.SavedDocument && Mode.SavedDocument->Layers.IsEmpty());
	TestTrue(TEXT("ShapeOverlays cleared on removal"), Mode.ShapeOverlays.IsEmpty());
	TestFalse(TEXT("ProbeCacheRevision invalidated on removal"), Mode.ProbeCacheRevision.IsValid());
	TestTrue(TEXT("ProbeRuntimeCache cleared on removal"), Mode.ProbeRuntimeCache.Indices.IsEmpty());
	TestFalse(TEXT("SelectionEditor cleared stale LayerId"), Mode.SelectionEditor->Layer.LayerId.IsValid());
	TestTrue(TEXT("CurrentDocumentSessionId stays valid and fresh to keep cross-level Undo guard armed"),
		Mode.CurrentDocumentSessionId.IsValid() && Mode.CurrentDocumentSessionId != InitialSessionId);
	TestEqual(TEXT("Settings DocumentSessionId updated to detached session"),
		Mode.Settings->DocumentSessionId, Mode.CurrentDocumentSessionId);
	TestFalse(TEXT("CanDiscardWorkingData is false while detached"), Mode.CanDiscardWorkingData());

	// 3. LevelAddedToWorld re-attaches TargetLevel and reloads the flushed StorageActor.
	World->PersistentLevel->bIsVisible = true;
	FWorldDelegates::LevelAddedToWorld.Broadcast(World->PersistentLevel, World);

	TestEqual(TEXT("LevelAddedToWorld re-attached TargetLevel"), Mode.TargetLevel.Get(), World->PersistentLevel.Get());
	TestEqual(TEXT("LevelAddedToWorld re-bound flushed StorageActor"), Mode.StorageActor.Get(), FlushedActor);
	if (TestEqual(TEXT("Re-attached document restored 1 layer"), Mode.Settings->Layers.Num(), 1))
	{
		TestEqual(TEXT("Re-attached layer preserved name"), Mode.Settings->Layers[0].Name, FName(TEXT("RemovedLevelLayer")));
		TestEqual(TEXT("Re-attached layer preserved LayerId"), Mode.Settings->Layers[0].LayerId, Layer0Id);
	}
	TestEqual(TEXT("Re-attached document restored flushed triangle"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
	TestEqual(TEXT("SelectionEditor re-synced to re-attached layer"), Mode.SelectionEditor->Layer.LayerId, Layer0Id);
	TestFalse(TEXT("Re-attached document starts clean"), Mode.IsDirty());

	// 4. Exit() must NOT auto-apply to a hidden (!bIsVisible) non-persistent sublevel.
	ULevel* HiddenSublevel = NewObject<ULevel>(GetTransientPackage(), NAME_None, RF_Transient);
	HiddenSublevel->OwningWorld = World;
	HiddenSublevel->bIsVisible = false;
	World->AddLevel(HiddenSublevel);
	ON_SCOPE_EXIT
	{
		World->RemoveLevel(HiddenSublevel);
		HiddenSublevel->OwningWorld = nullptr;
	};
	Mode.TargetLevel = HiddenSublevel;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 120.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	TestEqual(TEXT("Exit skipped auto-apply while non-persistent TargetLevel sublevel was hidden"),
		FlushedActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("Hidden non-persistent sublevel received no newly spawned StorageActor"),
		HiddenSublevel->Actors.IsEmpty());

	return true;
}

// ============================================================================
// 18. [P1-4] KeySpawnTracksFromCameraCuts excludes UE 5.6 custom spawnable
//     instance-driven CCS cameras (by instance track or bCameraInstanceDriven)
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraSpawnTrackToolCustomSpawnableExclusionTest,
	"ComposableCameraSystem.Editor.Utilities.SpawnTrackToolExcludesCustomSpawnableInstanceCamera",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraSpawnTrackToolCustomSpawnableExclusionTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("GEditor available"), GEditor)
		|| !TestNotNull(TEXT("GEngine available"), GEngine)
		|| !TestTrue(TEXT("Slate initialized"), FSlateApplication::IsInitialized()))
	{
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	if (!TestNotNull(TEXT("Test world created"), World)) { return false; }
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();

	TStrongObjectPtr<ULevelSequence> Sequence(NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transactional));
	Sequence->Initialize();
	UMovieScene* MovieScene = Sequence->GetMovieScene();
	if (!TestNotNull(TEXT("MovieScene initialized"), MovieScene)) { return false; }
	MovieScene->SetTickResolutionDirectly(FFrameRate(30, 1));
	MovieScene->SetDisplayRate(FFrameRate(30, 1));
	MovieScene->SetPlaybackRange(0, 400);

	// ULevelSequence's const override hides the mutable base overload.
	UMovieSceneSequence* BindingSequence = Sequence.Get();
	FMovieSceneBindingReferences* References = BindingSequence->GetBindingReferences();
	if (!TestNotNull(TEXT("LevelSequence exposes BindingReferences"), References)) { return false; }

	auto AddCustomSpawnableCamera = [&](const FString& Name, bool bInstanceDriven, bool bAddInstanceTrack) -> FGuid
	{
		const FGuid BindingGuid = MovieScene->AddPossessable(Name, AComposableCameraLevelSequenceActor::StaticClass());
		AComposableCameraLevelSequenceActor* TemplateActor = NewObject<AComposableCameraLevelSequenceActor>(
			MovieScene, NAME_None, RF_ArchetypeObject | RF_Transient);
		UComposableCameraLevelSequenceComponent* Comp =
			TemplateActor ? TemplateActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>() : nullptr;
		TestNotNull(TEXT("Template actor has UComposableCameraLevelSequenceComponent"), Comp);
		if (Comp)
		{
			Comp->bCameraInstanceDriven = bInstanceDriven;
		}
		UMovieSceneSpawnableActorBinding* CustomBinding = NewObject<UMovieSceneSpawnableActorBinding>(MovieScene);
		CustomBinding->SetObjectTemplate(TemplateActor);
		References->AddBinding(BindingGuid, CustomBinding);
		if (bAddInstanceTrack)
		{
			MovieScene->AddTrack<UMovieSceneComposableCameraInstanceTrack>(BindingGuid);
		}
		return BindingGuid;
	};

	const FGuid DrivenFlagGuid = AddCustomSpawnableCamera(TEXT("CustomSpawnableDrivenFlag"), /*bInstanceDriven=*/true, /*bAddInstanceTrack=*/false);
	const FGuid InstanceTrackGuid = AddCustomSpawnableCamera(TEXT("CustomSpawnableInstanceTrack"), /*bInstanceDriven=*/false, /*bAddInstanceTrack=*/true);
	const FGuid RegularCustomSpawnableGuid = AddCustomSpawnableCamera(TEXT("CustomSpawnableRegular"), /*bInstanceDriven=*/false, /*bAddInstanceTrack=*/false);

	// Child component possessable under the instance-driven custom spawnable must also be excluded via parent walk.
	const FGuid DrivenChildCompGuid = MovieScene->AddPossessable(TEXT("DrivenChildCineCamera"), UCineCameraComponent::StaticClass());
	if (FMovieScenePossessable* ChildPossessable = MovieScene->FindPossessable(DrivenChildCompGuid))
	{
		ChildPossessable->SetParent(DrivenFlagGuid, MovieScene);
	}

	UMovieSceneCameraCutTrack* CutTrack = Cast<UMovieSceneCameraCutTrack>(
		MovieScene->AddCameraCutTrack(UMovieSceneCameraCutTrack::StaticClass()));
	if (!TestNotNull(TEXT("CameraCutTrack created"), CutTrack)) { return false; }

	auto AddCutSection = [&](const FGuid& CameraGuid, int32 StartFrame, int32 EndFrame)
	{
		UMovieSceneCameraCutSection* Section = CastChecked<UMovieSceneCameraCutSection>(CutTrack->CreateNewSection());
		Section->SetRange(TRange<FFrameNumber>(FFrameNumber(StartFrame), FFrameNumber(EndFrame)));
		Section->SetCameraBindingID(UE::MovieScene::FRelativeObjectBindingID(CameraGuid));
		CutTrack->AddSection(*Section);
	};

	AddCutSection(DrivenFlagGuid, 0, 100);
	AddCutSection(InstanceTrackGuid, 100, 200);
	AddCutSection(DrivenChildCompGuid, 200, 300);
	AddCutSection(RegularCustomSpawnableGuid, 300, 350);
	const FGuid LockedGuid = AddCustomSpawnableCamera(TEXT("CustomSpawnableLocked"), false, false);
	AddCutSection(LockedGuid, 350, 400);
	auto* SpawnTrack = MovieScene->AddTrack<UMovieSceneSpawnTrack>(LockedGuid);
	SpawnTrack->SetObjectId(LockedGuid);
	auto* LockedSpawn = CastChecked<UMovieSceneSpawnSection>(SpawnTrack->CreateNewSection());
	LockedSpawn->SetRange(TRange<FFrameNumber>::All());
	LockedSpawn->GetChannel().GetData().UpdateOrAddKey(FFrameNumber(375), false);
	SpawnTrack->AddSection(*LockedSpawn);
	LockedSpawn->SetIsLocked(true);

	auto* LockedTrack = MovieScene->AddTrack<UMovieScene3DTransformTrack>(LockedGuid);
	auto* LockedTransform = CastChecked<UMovieScene3DTransformSection>(LockedTrack->CreateNewSection());
	LockedTransform->SetRange(TRange<FFrameNumber>::All());
	LockedTrack->AddSection(*LockedTransform);
	LockedTransform->SetIsLocked(true);
	auto* WritableTrack = MovieScene->AddTrack<UMovieScene3DTransformTrack>(RegularCustomSpawnableGuid);

	FSequencerInitParams SeqParams;
	SeqParams.RootSequence = Sequence.Get();
	SeqParams.PlaybackContext = MakeComposableCameraTestPlaybackContext(World);
	SeqParams.SpawnRegister = MakeComposableCameraTestSpawnRegister();
	SeqParams.ViewParams.UniqueName = TEXT("SpawnTrackToolCustomSpawnableExclusionRegression");
	const TSharedRef<ISequencer> Sequencer =
		FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer").CreateSequencer(SeqParams);
	const EAutoChangeMode PreviousAuto = Sequencer->GetAutoChangeMode();
	const EAllowEditsMode PreviousAllow = Sequencer->GetAllowEditsMode();
	Sequencer->SetAutoChangeMode(EAutoChangeMode::None);
	Sequencer->SetAllowEditsMode(EAllowEditsMode::AllEdits);
	ON_SCOPE_EXIT
	{
		Sequencer->SetAutoChangeMode(PreviousAuto);
		Sequencer->SetAllowEditsMode(PreviousAllow);
		Sequencer->Close();
	};

	Sequencer->SetLocalTimeDirectly(FFrameTime(50));
	Sequencer->ForceEvaluate();

	TestTrue(TEXT("KeySpawnTracksFromCameraCuts succeeds for sequence containing regular custom spawnable"),
		FComposableCameraLevelSequenceSpawnTrackTool::KeySpawnTracksFromCameraCuts());

	TestNull(TEXT("Custom spawnable with bCameraInstanceDriven == true has no SpawnTrack"),
		MovieScene->FindTrack<UMovieSceneSpawnTrack>(DrivenFlagGuid));
	TestNull(TEXT("Custom spawnable with UMovieSceneComposableCameraInstanceTrack has no SpawnTrack"),
		MovieScene->FindTrack<UMovieSceneSpawnTrack>(InstanceTrackGuid));
	TestNull(TEXT("Child component possessable under instance-driven custom spawnable has no SpawnTrack"),
		MovieScene->FindTrack<UMovieSceneSpawnTrack>(DrivenChildCompGuid));
	TestNotNull(TEXT("Regular non-instance-driven custom spawnable CCS camera gets a SpawnTrack"),
		MovieScene->FindTrack<UMovieSceneSpawnTrack>(RegularCustomSpawnableGuid));
	TestTrue(TEXT("Locked Spawn section is not replaced"), SpawnTrack->HasSection(*LockedSpawn));
	TestEqual(TEXT("Locked Spawn key remains authored"), LockedSpawn->GetChannel().GetNumKeys(), 1);

	Sequencer->SelectTrack(LockedTrack);
	Sequencer->SelectTrack(WritableTrack);
	const auto ModeTools = MakeShared<FBatch4MeshTestModeTools>(*World);
	FEditorViewportClient ViewportClient(&ModeTools.Get());
	TestTrue(TEXT("Viewport keys the writable Transform track"),
		FComposableCameraViewportTransformClipboard::KeyViewportCameraTransformToSequencer(
			ViewportClient, FText::FromString(TEXT("Test camera"))));
	TestEqual(TEXT("Empty unlocked track receives a section"), WritableTrack->GetAllSections().Num(), 1);
	TestEqual(TEXT("Locked transform track does not receive a replacement section"), LockedTrack->GetAllSections().Num(), 1);
	const auto Channels = LockedTransform->GetChannelProxy().GetChannels<FMovieSceneDoubleChannel>();
	if (!TestFalse(TEXT("Locked transform has channels"), Channels.IsEmpty())) { return false; }
	TestEqual(TEXT("Locked transform receives no viewport keys"), Channels[0]->GetNumKeys(), 0);

	return true;
}

// ============================================================================
// 19. [P1-7] PreLevelRemovedFromWorld skips flush when sublevel is being removed
//     (bIsBeingRemoved == true) or already hidden (!bIsVisible), while sublevel
//     hide (!bIsBeingRemoved && bIsVisible) still flushes cleanly
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4PreLevelRemovedTeardownGuardTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PreLevelRemovedSkipsFlushWhenSublevelIsBeingRemoved",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4PreLevelRemovedTeardownGuardTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		World->PersistentLevel->bIsBeingRemoved = false;
		World->PersistentLevel->bIsVisible = true;
		if (!bExited)
		{
			Mode.Toolkit.Reset();
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, LayerId, 0.0, 0.0, 120.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;

	TestNull(TEXT("No StorageActor exists initially"), Mode.StorageActor.Get());
	TestNull(TEXT("FindStorageActor returns nullptr initially"), Mode.FindStorageActor());

	// 1. Sublevel unload/remove path (UEditorLevelUtils::RemoveLevelFromWorld sets bIsBeingRemoved = true
	//    before broadcasting PreLevelRemovedFromWorld): must NOT spawn StorageActor or preview actor.
	World->PersistentLevel->bIsBeingRemoved = true;
	FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	TestNull(TEXT("PreLevelRemoved with bIsBeingRemoved=true does NOT spawn StorageActor"), Mode.StorageActor.Get());
	TestNull(TEXT("Unloading sublevel contains no newly spawned StorageActor"), Mode.FindStorageActor());
	TestFalse(TEXT("Unloading sublevel does not arm pending-save discard"), Mode.bPendingSaveNeedsDiscard);
	TestFalse(TEXT("Unloading sublevel does not mark bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
	TestNull(TEXT("Unloading sublevel does not spawn preview actor"), Mode.EditPreview->GetActor());
	TestTrue(TEXT("Mode retains dirty flag when teardown flush is skipped"), Mode.IsDirty());
	World->PersistentLevel->bIsBeingRemoved = false;

	// 2. Already-hidden sublevel (!bIsVisible) must also skip flush.
	World->PersistentLevel->bIsVisible = false;
	FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	TestNull(TEXT("PreLevelRemoved with bIsVisible=false does NOT spawn StorageActor"), Mode.StorageActor.Get());
	TestNull(TEXT("Hidden sublevel contains no newly spawned StorageActor"), Mode.FindStorageActor());
	World->PersistentLevel->bIsVisible = true;

	// 3. Contrast with sublevel hide (UWorld::RemoveFromWorld broadcasts PreLevelRemovedFromWorld
	//    while !bIsBeingRemoved && bIsVisible): MUST flush working edits cleanly.
	FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	AComposableCameraMeshSurfaceStorageActor* FlushedActor = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("Sublevel hide (!bIsBeingRemoved && bIsVisible) flushes StorageActor cleanly"), FlushedActor))
	{
		return false;
	}
	TestEqual(TEXT("Flushed StorageActor holds 1 authored triangle"),
		FlushedActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("Sublevel hide flush arms pending-save discard"), Mode.bPendingSaveNeedsDiscard);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	return true;
}

// ============================================================================
// 20. [P1-8] Hidden / detached Current Level enters detached state, blocks
//     BeginStroke / BeginShape / AddLayer / ApplyWorkingDataToLevel & Toolkit UI,
//     and re-attaches cleanly once unhidden or switched to a visible Level
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4HiddenDetachedSublevelBlocksEditsTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.HiddenAndDetachedSublevelBlocksEditsUntilVisible",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4HiddenDetachedSublevelBlocksEditsTest::RunTest(const FString&)
{
	class FBatch4TestToolkitHost final : public IToolkitHost
	{
	public:
		explicit FBatch4TestToolkitHost(FEditorModeTools& InModeTools) : ModeTools(InModeTools) {}
		virtual TSharedRef<SWidget> GetParentWidget() override { return SNullWidget::NullWidget; }
		virtual void BringToFront() override {}
		virtual TSharedPtr<FTabManager> GetTabManager() const override { return nullptr; }
		virtual void OnToolkitHostingStarted(const TSharedRef<IToolkit>&) override {}
		virtual void OnToolkitHostingFinished(const TSharedRef<IToolkit>&) override {}
		virtual UWorld* GetWorld() const override { return ModeTools.GetWorld(); }
		virtual FEditorModeTools& GetEditorModeManager() const override { return ModeTools; }
		virtual UTypedElementCommonActions* GetCommonActions() const override { return nullptr; }
		virtual FName GetStatusBarName() const override { return NAME_None; }
		virtual FOnActiveViewportChanged& OnActiveViewportChanged() override { return ActiveViewportChanged; }
	private:
		FEditorModeTools& ModeTools;
		FOnActiveViewportChanged ActiveViewportChanged;
	};

	UWorld* WorldA = UWorld::CreateWorld(EWorldType::Editor, false);
	UWorld* WorldB = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("WorldA created"), WorldA) || !TestNotNull(TEXT("WorldB created"), WorldB))
	{
		if (WorldA) { WorldA->DestroyWorld(false); }
		if (WorldB) { WorldB->DestroyWorld(false); }
		return false;
	}
	ON_SCOPE_EXIT
	{
		WorldA->PersistentLevel->bIsVisible = true;
		WorldA->PersistentLevel->bIsBeingRemoved = false;
		WorldB->PersistentLevel->bIsVisible = true;
		WorldB->PersistentLevel->bIsBeingRemoved = false;
		WorldA->DestroyWorld(false);
		WorldB->DestroyWorld(false);
	};

	// Pre-populate WorldA with a saved StorageActor so re-attach proves clean reload.
	AComposableCameraMeshSurfaceStorageActor* StorageA =
		WorldA->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("WorldA StorageActor spawned"), StorageA)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> InitialLayers;
	InitialLayers.AddDefaulted();
	const FGuid SavedLayerId = FGuid::NewGuid();
	InitialLayers[0].LayerId = SavedLayerId;
	InitialLayers[0].Name = TEXT("SavedSublevelLayer");
	FComposableCameraMeshSurfaceAuthoringData InitialData;
	AddBatch4FlatTriangle(InitialData, SavedLayerId, 0.0, 0.0, 100.0);
	StorageA->SetAuthoringData(InitialLayers, InitialData);

	// Hide WorldA's Current Level BEFORE entering the mode.
	WorldA->PersistentLevel->bIsVisible = false;

	TSharedRef<FBatch4MeshTestModeTools> ModeTools = MakeShared<FBatch4MeshTestModeTools>(*WorldA);
	TSharedRef<FBatch4TestToolkitHost> ToolkitHost = MakeShared<FBatch4TestToolkitHost>(ModeTools.Get());
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools.Get();
	TSharedPtr<FComposableCameraMeshLayerModeToolkit> TestToolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Toolkit = TestToolkit;
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		if (TestToolkit.IsValid())
		{
			TestToolkit->ClearMode();
		}
		Mode.Toolkit.Reset();
		TestToolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	// 1. Entering with a hidden Current Level enters detached state rather than binding TargetLevel.
	if (!TestNotNull(TEXT("Mode Settings initialized in detached state"), Mode.Settings.Get()))
	{
		return false;
	}
	TestFalse(TEXT("Hidden Current Level does NOT bind TargetLevel"), Mode.TargetLevel.IsValid());
	TestFalse(TEXT("HasActiveTargetLevel is false while Current Level is hidden"), Mode.HasActiveTargetLevel());
	TestTrue(TEXT("Detached Settings Layers are empty"), Mode.Settings->Layers.IsEmpty());
	TestTrue(TEXT("Detached Settings WorkingData is empty"), Mode.Settings->WorkingData.Indices.IsEmpty());
	TestTrue(TEXT("Detached state preserves a fresh DocumentSessionId"), Mode.CurrentDocumentSessionId.IsValid());

	// 2. All direct mutations (BeginStroke, BeginShape, QueueShapeCreation, ApplyCreatedShape, InputKey,
	//    ApplyWorkingDataToLevel) are cleanly blocked while detached.
	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Brush;
	Mode.bHasHoverHit = true;
	Mode.HoverHit = FHitResult();
	Mode.HoverHit.bBlockingHit = true;
	Mode.HoverHit.ImpactPoint = FVector(10.0, 10.0, 0.0);
	Mode.HoverHit.ImpactNormal = FVector::UpVector;
	Mode.BeginStroke();
	TestFalse(TEXT("BeginStroke blocked while detached"), Mode.bPainting || Mode.StrokeTransaction.IsValid());

	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Rectangle;
	Mode.BeginShape();
	TestFalse(TEXT("BeginShape blocked while detached"), Mode.bDrawingShape);

	FComposableCameraMeshAuthoredShape DetachedShape;
	DetachedShape.ShapeId = FGuid::NewGuid();
	DetachedShape.LayerId = SavedLayerId;
	DetachedShape.Type = EComposableCameraMeshShapeType::Rectangle;
	DetachedShape.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(100.0, 100.0) };
	TestFalse(TEXT("QueueShapeCreation blocked while detached"), Mode.QueueShapeCreation(DetachedShape, WorldA));
	TestFalse(TEXT("PendingShapes remains empty while detached"), Mode.IsCreatingShapes());

	FComposableCameraMeshSurfaceAuthoringData DummyData;
	DummyData.Shapes.Add(DetachedShape);
	FResolvedSurfaceVisualization DummyResolved;
	Mode.ApplyCreatedShape(MoveTemp(DummyData), MoveTemp(DummyResolved), DetachedShape.ShapeId, false);
	TestTrue(TEXT("ApplyCreatedShape blocked while detached"), Mode.Settings->WorkingData.Shapes.IsEmpty() && !Mode.IsDirty());

	{
		FEditorViewportClient ViewportClient(&ModeTools.Get());
		Mode.Settings->Tool = EComposableCameraMeshDrawTool::Brush;
		Mode.InputKey(&ViewportClient, nullptr, EKeys::LeftMouseButton, IE_Pressed);
		TestFalse(TEXT("InputKey LMB press blocked while detached"), Mode.bPainting || Mode.bDrawingShape);
	}

	TestFalse(TEXT("ApplyWorkingDataToLevel blocked while detached"), Mode.ApplyWorkingDataToLevel());
	TestEqual(TEXT("Hidden level StorageActor remains unmodified"),
		StorageA->GetAuthoringData().TriangleLayerIds.Num(), 1);

	// 3. Initialize full Toolkit UI and verify Add/Dup/Apply/Save disabled, detached banner visible,
	//    and even direct Add click handler blocked while detached.
	TSharedPtr<SButton> AddButton;
	TSharedPtr<SButton> DupButton;
	TSharedPtr<SButton> ApplyButton;
	TSharedPtr<SButton> SaveButton;
	TSharedPtr<SBorder> DetachedBanner;
	TSharedPtr<SWidget> InlineContent;

	auto RefreshSlateState = [](const TSharedPtr<SWidget>& Root, const TArray<TSharedPtr<SWidget>>& Targets)
	{
		if (Root.IsValid())
		{
			Root->Invalidate(EInvalidateWidgetReason::Prepass);
			Root->SlatePrepass(1.0f);
		}
		for (const TSharedPtr<SWidget>& Target : Targets)
		{
			if (Target.IsValid())
			{
				Target->Invalidate(EInvalidateWidgetReason::Prepass);
				Target->SlatePrepass(1.0f);
			}
		}
	};

	if (FSlateApplication::IsInitialized())
	{
		TestToolkit->Init(ToolkitHost);
		InlineContent = TestToolkit->GetInlineContent();
		if (!TestTrue(TEXT("Toolkit InlineContent built"), InlineContent.IsValid())) { return false; }

		auto FindButtonText = [](const TSharedPtr<SWidget>& Root) -> FString
		{
			FString Found;
			TFunction<void(const TSharedPtr<SWidget>&)> Walk;
			Walk = [&](const TSharedPtr<SWidget>& Node)
			{
				if (!Node.IsValid() || !Found.IsEmpty()) { return; }
				if (Node->GetType() == FName(TEXT("STextBlock")))
				{
					Found = StaticCastSharedPtr<STextBlock>(Node)->GetText().ToString();
					return;
				}
				FChildren* Children = Node->GetChildren();
				for (int32 Idx = 0; Children && Idx < Children->Num(); ++Idx)
				{
					Walk(Children->GetChildAt(Idx));
				}
			};
			Walk(Root);
			return Found;
		};

		TFunction<void(const TSharedPtr<SWidget>&)> CollectWidgets;
		CollectWidgets = [&](const TSharedPtr<SWidget>& Node)
		{
			if (!Node.IsValid()) { return; }
			const FName Type = Node->GetType();
			if (Type == FName(TEXT("SButton")))
			{
				const FString Label = FindButtonText(Node);
				if (Label == TEXT("Add")) { AddButton = StaticCastSharedPtr<SButton>(Node); }
				else if (Label == TEXT("Dup")) { DupButton = StaticCastSharedPtr<SButton>(Node); }
				else if (Label == TEXT("Apply")) { ApplyButton = StaticCastSharedPtr<SButton>(Node); }
				else if (Label == TEXT("Save")) { SaveButton = StaticCastSharedPtr<SButton>(Node); }
			}
			else if (Type == FName(TEXT("SBorder")))
			{
				FChildren* Children = Node->GetChildren();
				if (Children && Children->Num() == 1
					&& Children->GetChildAt(0)->GetType() == FName(TEXT("STextBlock")))
				{
					const FString Text = StaticCastSharedRef<STextBlock>(Children->GetChildAt(0))->GetText().ToString();
					if (Text.Contains(TEXT("hidden or detached")))
					{
						DetachedBanner = StaticCastSharedPtr<SBorder>(Node);
					}
				}
			}
			FChildren* Children = Node->GetChildren();
			for (int32 Idx = 0; Children && Idx < Children->Num(); ++Idx)
			{
				CollectWidgets(Children->GetChildAt(Idx));
			}
		};
		CollectWidgets(InlineContent);

		RefreshSlateState(InlineContent, { AddButton, DupButton, ApplyButton, SaveButton, DetachedBanner });
		if (TestTrue(TEXT("Toolkit exposes Add, Dup, Apply, Save buttons and detached banner"),
			AddButton.IsValid() && DupButton.IsValid() && ApplyButton.IsValid() && SaveButton.IsValid() && DetachedBanner.IsValid()))
		{
			TestTrue(TEXT("Detached banner is visible while detached"),
				DetachedBanner->GetVisibility() == EVisibility::Visible);
			TestFalse(TEXT("Add button disabled while detached"), AddButton->IsEnabled());
			TestFalse(TEXT("Dup button disabled while detached"), DupButton->IsEnabled());
			TestFalse(TEXT("Apply button disabled while detached"), ApplyButton->IsEnabled());
			TestFalse(TEXT("Save button disabled while detached"), SaveButton->IsEnabled());

			AddButton->SimulateClick();
			DupButton->SimulateClick();
			TestTrue(TEXT("Toolkit Add/Dup handlers block layer creation while detached"),
				Mode.Settings->Layers.IsEmpty());
		}
	}

	// 4. Unhiding WorldA's Current Level via LevelAddedToWorld re-attaches cleanly and re-enables edits.
	WorldA->PersistentLevel->bIsVisible = true;
	FWorldDelegates::LevelAddedToWorld.Broadcast(WorldA->PersistentLevel, WorldA);

	TestTrue(TEXT("HasActiveTargetLevel becomes true after unhide"), Mode.HasActiveTargetLevel());
	TestEqual(TEXT("TargetLevel re-attached to WorldA->PersistentLevel"),
		Mode.TargetLevel.Get(), WorldA->PersistentLevel.Get());
	if (TestEqual(TEXT("Re-attached document reloaded 1 saved layer"), Mode.Settings->Layers.Num(), 1))
	{
		TestEqual(TEXT("Reloaded layer preserved SavedLayerId"), Mode.Settings->Layers[0].LayerId, SavedLayerId);
	}
	TestEqual(TEXT("Reloaded document preserved 1 saved triangle"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);

	if (InlineContent.IsValid() && AddButton.IsValid() && DupButton.IsValid() && ApplyButton.IsValid() && SaveButton.IsValid() && DetachedBanner.IsValid())
	{
		RefreshSlateState(InlineContent, { AddButton, DupButton, ApplyButton, SaveButton, DetachedBanner });
		TestTrue(TEXT("Detached banner collapses once re-attached"),
			DetachedBanner->GetVisibility() == EVisibility::Collapsed);
		TestTrue(TEXT("Add button enabled once re-attached"), AddButton->IsEnabled());
		TestTrue(TEXT("Dup button enabled once re-attached"), DupButton->IsEnabled());

		AddButton->SimulateClick();
		TestEqual(TEXT("Toolkit Add button adds a layer once re-attached"), Mode.Settings->Layers.Num(), 2);

		RefreshSlateState(InlineContent, { ApplyButton, SaveButton });
		TestTrue(TEXT("Apply button enabled after edit on active level"), ApplyButton->IsEnabled());
		TestTrue(TEXT("Save button enabled after edit on active level"), SaveButton->IsEnabled());
	}
	else
	{
		Mode.Settings->AddLayer();
	}

	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Brush;
	Mode.bHasHoverHit = true;
	Mode.BeginStroke();
	TestTrue(TEXT("BeginStroke succeeds once re-attached"), Mode.bPainting);
	Mode.FinishStroke(/*bRevert=*/true);

	Mode.Settings->Tool = EComposableCameraMeshDrawTool::Rectangle;
	Mode.bHasHoverHit = true;
	Mode.BeginShape();
	TestTrue(TEXT("BeginShape succeeds once re-attached"), Mode.bDrawingShape);
	Mode.CancelInteraction();

	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds once re-attached"), Mode.ApplyWorkingDataToLevel());
	TestEqual(TEXT("WorldA StorageActor persisted newly added layer"), StorageA->GetLayers().Num(), 2);

	// 5. Switching Current Level to hidden WorldB detaches again, and switching/unhiding re-attaches cleanly.
	WorldB->PersistentLevel->bIsVisible = false;
	ModeTools->SetWorld(*WorldB);
	Mode.HandleTargetLevelChanged();
	TestFalse(TEXT("Switching to hidden WorldB detaches TargetLevel"), Mode.TargetLevel.IsValid());
	TestFalse(TEXT("HasActiveTargetLevel is false after switching to hidden WorldB"), Mode.HasActiveTargetLevel());
	TestTrue(TEXT("Detached Layers cleared after switching to hidden WorldB"), Mode.Settings->Layers.IsEmpty());
	TestFalse(TEXT("Direct InitializeWorkingDocument returns false while WorldB is hidden"),
		Mode.InitializeWorkingDocument());

	WorldB->PersistentLevel->bIsVisible = true;
	Mode.HandleTargetLevelChanged();
	TestTrue(TEXT("HasActiveTargetLevel becomes true when WorldB becomes visible and current"),
		Mode.HasActiveTargetLevel());
	TestEqual(TEXT("TargetLevel attached to WorldB->PersistentLevel"),
		Mode.TargetLevel.Get(), WorldB->PersistentLevel.Get());
	TestEqual(TEXT("Visible WorldB initialized default layer"), Mode.Settings->Layers.Num(), 1);

	if (TestToolkit.IsValid())
	{
		TestToolkit->ClearMode();
	}
	Mode.Toolkit.Reset();
	TestToolkit.Reset();
	Mode.Exit();
	bExited = true;
	return true;
}

// ============================================================================
// 21. [P1-8D-1] Sublevel Hide inside active ToggleLevelVisibility transaction
//     flushes pending shapes & dirty edits with GUndo suspended and never cancels
//     the outer transaction when closing/reverting StrokeTransaction
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4SublevelHideInsideTransactionTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.SublevelHideInsideTransactionFlushesPendingShapesAndPreservesTransaction",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4SublevelHideInsideTransactionTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}
	const UTransBuffer* TransBuffer = Cast<UTransBuffer>(GEditor->Trans);
	if (!TestNotNull(TEXT("UTransBuffer available"), TransBuffer))
	{
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("World created"), World)) { return false; }
	ON_SCOPE_EXIT
	{
		World->PersistentLevel->bIsBeingRemoved = false;
		World->PersistentLevel->bIsVisible = true;
		World->PersistentLevel->bLocked = false;
		World->DestroyWorld(false);
	};

	AActor* Floor = SpawnBatch4Floor(*World);
	if (!TestNotNull(TEXT("Floor spawned"), Floor)) { return false; }

	TSharedRef<FBatch4MeshTestModeTools> ModeTools = MakeShared<FBatch4MeshTestModeTools>(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools.Get();
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		World->PersistentLevel->bIsBeingRemoved = false;
		World->PersistentLevel->bIsVisible = true;
		World->PersistentLevel->bLocked = false;
		Mode.Toolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("Mode attached to visible level"), Mode.HasActiveTargetLevel())
		|| !TestNotNull(TEXT("Mode Settings initialized"), Mode.Settings.Get()))
	{
		return false;
	}

	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	Mode.Settings->Layers[0].Name = TEXT("HideTxLayer");

	// Part A: Dirty edit + queued PendingShape flushed during PreLevelRemovedFromWorld inside an outer
	// ToggleLevelVisibility transaction. GUndo suspension keeps StorageActor & Level out of OuterTx,
	// so undoing OuterTx preserves both the newly spawned StorageActor and its newly flushed shape/edits.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;

	FComposableCameraMeshAuthoredShape PendingRect;
	PendingRect.ShapeId = FGuid::NewGuid();
	PendingRect.LayerId = Layer0Id;
	PendingRect.Type = EComposableCameraMeshShapeType::Rectangle;
	PendingRect.PlaneOrigin = FVector::ZeroVector;
	PendingRect.PlaneNormal = FVector::UpVector;
	PendingRect.SampleSpacing = 100.0;
	PendingRect.ProjectionDistance = 500.0;
	PendingRect.MinimumFloorNormalZ = 0.5;
	PendingRect.ControlPoints = { FVector2D(-100.0, -100.0), FVector2D(100.0, 100.0) };
	if (!TestTrue(TEXT("Pending Rectangle shape queued"), Mode.QueueShapeCreation(PendingRect, World)))
	{
		return false;
	}
	TestTrue(TEXT("Mode reports IsCreatingShapes before hide"), Mode.IsCreatingShapes());
	TestNull(TEXT("No StorageActor exists before PreLevelRemovedFromWorld"), Mode.StorageActor.Get());

	TStrongObjectPtr<UComposableCameraMeshLayerToolSettings> OuterDummy(
		NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional));
	OuterDummy->ActiveLayerIndex = 100;

	AComposableCameraMeshSurfaceStorageActor* FlushedActor = nullptr;
	int32 FlushedTriangleCount = 0;
	{
		FScopedTransaction OuterTx(NSLOCTEXT("Test", "ToggleVis", "ToggleLevelVisibility"));
		OuterDummy->Modify();
		OuterDummy->ActiveLayerIndex = 777;
		TestTrue(TEXT("OuterTx is active before PreLevelRemoved"), GEditor->IsTransactionActive() && GUndo != nullptr);

		FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);

		FlushedActor = Mode.StorageActor.Get();
		if (!TestNotNull(TEXT("PreLevelRemoved flushed and created StorageActor inside active outer transaction"), FlushedActor))
		{
			return false;
		}
		TestFalse(TEXT("Pending shape queue drained instead of early-returning on IsTransactionActive"), Mode.IsCreatingShapes());
		if (TestEqual(TEXT("Flushed StorageActor contains the pending Rectangle shape"),
			FlushedActor->GetAuthoringData().Shapes.Num(), 1))
		{
			TestEqual(TEXT("Flushed shape preserves PendingRect ShapeId"),
				FlushedActor->GetAuthoringData().Shapes[0].ShapeId, PendingRect.ShapeId);
		}
		FlushedTriangleCount = FlushedActor->GetAuthoringData().TriangleLayerIds.Num();
		TestTrue(TEXT("Flushed StorageActor contains both dirty triangle and projected shape triangles"),
			FlushedTriangleCount > 1);
		TestTrue(TEXT("OuterTx remained active after PreLevelRemoved flush"),
			GEditor->IsTransactionActive() && GUndo != nullptr);
		TestEqual(TEXT("OuterTx nesting count remained 1 after PreLevelRemoved flush"), TransBuffer->ActiveCount, 1);

		World->PersistentLevel->bIsVisible = false;
		FWorldDelegates::LevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
		TestTrue(TEXT("Document detached after LevelRemovedFromWorld"),
			!Mode.HasActiveTargetLevel() && Mode.IsDocumentDetached());
		TestTrue(TEXT("OuterTx remained active after LevelRemovedFromWorld detach"),
			GEditor->IsTransactionActive() && GUndo != nullptr);
		TestEqual(TEXT("OuterTx nesting count remained 1 after LevelRemovedFromWorld detach"), TransBuffer->ActiveCount, 1);
	}

	TestFalse(TEXT("OuterTx closed cleanly on scope exit"), GEditor->IsTransactionActive());
	TestFalse(TEXT("Spawned StorageActor was NOT recorded in outer transaction buffer"),
		GEditor->Trans->IsObjectInTransactionBuffer(FlushedActor));
	TestFalse(TEXT("Target level was NOT recorded in outer transaction buffer by SpawnActor"),
		GEditor->Trans->IsObjectInTransactionBuffer(World->PersistentLevel));

	// Undoing OuterTx (Ctrl+Z Undo Hide) must preserve both the spawned StorageActor and its flushed edits.
	TestTrue(TEXT("UndoTransaction for OuterTx succeeded"), GEditor->UndoTransaction());
	TestEqual(TEXT("OuterTx dummy property was undone"), OuterDummy->ActiveLayerIndex, 100);
	TestTrue(TEXT("Flushed StorageActor stays valid after Undo of OuterTx"),
		IsValid(FlushedActor) && !FlushedActor->IsActorBeingDestroyed());
	TestTrue(TEXT("Flushed StorageActor remains in Level->Actors after Undo of OuterTx"),
		World->PersistentLevel->Actors.Contains(FlushedActor));
	TestEqual(TEXT("Flushed StorageActor preserves pending shape after Undo of OuterTx"),
		FlushedActor->GetAuthoringData().Shapes.Num(), 1);
	TestEqual(TEXT("Flushed StorageActor preserves all flushed triangles after Undo of OuterTx"),
		FlushedActor->GetAuthoringData().TriangleLayerIds.Num(), FlushedTriangleCount);

	// Part B: Existing StorageActor updated during PreLevelRemoved inside outer transaction also stays out of OuterTx.
	World->PersistentLevel->bIsVisible = true;
	FWorldDelegates::LevelAddedToWorld.Broadcast(World->PersistentLevel, World);
	if (!TestTrue(TEXT("Re-attached after LevelAddedToWorld"), Mode.HasActiveTargetLevel())
		|| !TestEqual(TEXT("Re-bound existing StorageActor"), Mode.StorageActor.Get(), FlushedActor))
	{
		return false;
	}
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 600.0, 0.0, 100.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	{
		FScopedTransaction OuterUpdateTx(NSLOCTEXT("Test", "ToggleVisExisting", "ToggleLevelVisibility"));
		OuterDummy->Modify();
		OuterDummy->ActiveLayerIndex = 888;
		FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
		TestTrue(TEXT("OuterUpdateTx remained active after updating existing StorageActor"),
			GEditor->IsTransactionActive() && TransBuffer->ActiveCount == 1);
		World->PersistentLevel->bIsVisible = false;
		FWorldDelegates::LevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
	}
	TestFalse(TEXT("Updated existing StorageActor was NOT recorded in outer transaction buffer"),
		GEditor->Trans->IsObjectInTransactionBuffer(FlushedActor));
	TestTrue(TEXT("UndoTransaction for OuterUpdateTx succeeded"), GEditor->UndoTransaction());
	TestEqual(TEXT("Existing StorageActor retains newly flushed edit after Undo of OuterUpdateTx"),
		FlushedActor->GetAuthoringData().TriangleLayerIds.Num(), FlushedTriangleCount + 1);

	// Part C: StrokeTransaction safety inside an outer transaction:
	// C1) 0-change active stroke flushed by PreLevelRemovedFromWorld must NOT cancel the outer transaction.
	World->PersistentLevel->bIsVisible = true;
	FWorldDelegates::LevelAddedToWorld.Broadcast(World->PersistentLevel, World);
	if (!TestTrue(TEXT("Re-attached for stroke safety check"), Mode.HasActiveTargetLevel()))
	{
		return false;
	}
	{
		FScopedTransaction OuterZeroChangeStrokeTx(NSLOCTEXT("Test", "ToggleVisZeroStroke", "ToggleLevelVisibility"));
		OuterDummy->Modify();
		OuterDummy->ActiveLayerIndex = 901;
		Mode.BeginStroke();
		TestTrue(TEXT("Stroke opened inside OuterZeroChangeStrokeTx"),
			Mode.bPainting && Mode.StrokeTransaction.IsValid() && TransBuffer->ActiveCount == 2);

		FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
		TestFalse(TEXT("Zero-change stroke finished during PreLevelRemoved"), Mode.bPainting || Mode.StrokeTransaction.IsValid());
		TestTrue(TEXT("OuterZeroChangeStrokeTx was NOT cancelled by 0-change FinishStroke"),
			GEditor->IsTransactionActive() && GUndo != nullptr);
		TestEqual(TEXT("OuterZeroChangeStrokeTx ActiveCount cleanly returned to 1"), TransBuffer->ActiveCount, 1);
	}
	TestFalse(TEXT("OuterZeroChangeStrokeTx closed cleanly"), GEditor->IsTransactionActive());

	// C2) Active stroke reverted by DetachWorkingDocument during LevelRemovedFromWorld (e.g. locked level)
	//     must revert WorkingData cleanly and end StrokeTransaction without cancelling the outer transaction.
	World->PersistentLevel->bLocked = true;
	{
		FScopedTransaction OuterRevertStrokeTx(NSLOCTEXT("Test", "ToggleVisRevertStroke", "ToggleLevelVisibility"));
		OuterDummy->Modify();
		OuterDummy->ActiveLayerIndex = 902;
		Mode.BeginStroke();
		AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 900.0, 0.0, 100.0);
		Mode.Settings->TouchDocument();
		TestTrue(TEXT("Stroke opened inside OuterRevertStrokeTx"),
			Mode.bPainting && Mode.StrokeTransaction.IsValid() && TransBuffer->ActiveCount == 2);

		World->PersistentLevel->bIsVisible = false;
		FWorldDelegates::LevelRemovedFromWorld.Broadcast(World->PersistentLevel, World);
		TestFalse(TEXT("Reverted stroke finished during LevelRemovedFromWorld"), Mode.bPainting || Mode.StrokeTransaction.IsValid());
		TestTrue(TEXT("Document detached cleanly after LevelRemovedFromWorld"), Mode.IsDocumentDetached());
		TestTrue(TEXT("OuterRevertStrokeTx was NOT cancelled by FinishStroke(bRevert=true)"),
			GEditor->IsTransactionActive() && GUndo != nullptr);
		TestEqual(TEXT("OuterRevertStrokeTx ActiveCount cleanly returned to 1"), TransBuffer->ActiveCount, 1);
	}
	TestFalse(TEXT("OuterRevertStrokeTx closed cleanly"), GEditor->IsTransactionActive());
	World->PersistentLevel->bLocked = false;

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	return true;
}

// ============================================================================
// 22. [P1-8D-2] PersistentLevel hide/unhide, MakeLevelCurrent ordering, Tick
//     reconciliation, and entering while PersistentLevel is hidden
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4PersistentLevelHideUnhideTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PersistentLevelHideUnhideAndMakeCurrentFlushesAndReattaches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4PersistentLevelHideUnhideTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("GEngine available"), GEngine))
	{
		return false;
	}

	UWorld* WorldA = UWorld::CreateWorld(EWorldType::Editor, false);
	UWorld* WorldB = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("WorldA created"), WorldA) || !TestNotNull(TEXT("WorldB created"), WorldB))
	{
		if (WorldA) { WorldA->DestroyWorld(false); }
		if (WorldB) { WorldB->DestroyWorld(false); }
		return false;
	}
	ON_SCOPE_EXIT
	{
		WorldA->PersistentLevel->bIsVisible = true;
		WorldA->PersistentLevel->bIsBeingRemoved = false;
		WorldB->PersistentLevel->bIsVisible = true;
		WorldB->PersistentLevel->bIsBeingRemoved = false;
		WorldA->DestroyWorld(false);
		WorldB->DestroyWorld(false);
	};

	AActor* FloorA = SpawnBatch4Floor(*WorldA);
	if (!TestNotNull(TEXT("WorldA Floor spawned"), FloorA)) { return false; }

	auto FindStorageInLevel = [](ULevel* Level) -> AComposableCameraMeshSurfaceStorageActor*
	{
		if (!Level) { return nullptr; }
		for (AActor* Actor : Level->Actors)
		{
			if (AComposableCameraMeshSurfaceStorageActor* Storage = Cast<AComposableCameraMeshSurfaceStorageActor>(Actor))
			{
				if (IsValid(Storage) && !Storage->IsActorBeingDestroyed())
				{
					return Storage;
				}
			}
		}
		return nullptr;
	};

	TSharedRef<FBatch4MeshTestModeTools> ModeTools = MakeShared<FBatch4MeshTestModeTools>(*WorldA);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools.Get();
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		Mode.Toolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	if (!TestTrue(TEXT("Mode attached to visible PersistentLevel"), Mode.HasActiveTargetLevel())
		|| !TestFalse(TEXT("Mode is not detached initially"), Mode.IsDocumentDetached()))
	{
		return false;
	}

	// 1. Dirty working data + queue pending shape (without manually applying), then hide PersistentLevel.
	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	Mode.Settings->Layers[0].Name = TEXT("PersistentZone");
	Mode.Settings->Layers[0].bEnabled = true;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 0.0, 0.0, 120.0, 0.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;

	FComposableCameraMeshAuthoredShape PendingRect;
	PendingRect.ShapeId = FGuid::NewGuid();
	PendingRect.LayerId = Layer0Id;
	PendingRect.Type = EComposableCameraMeshShapeType::Rectangle;
	PendingRect.PlaneOrigin = FVector::ZeroVector;
	PendingRect.PlaneNormal = FVector::UpVector;
	PendingRect.SampleSpacing = 100.0;
	PendingRect.ProjectionDistance = 500.0;
	PendingRect.MinimumFloorNormalZ = 0.5;
	PendingRect.ControlPoints = { FVector2D(300.0, 0.0), FVector2D(500.0, 200.0) };
	TestTrue(TEXT("Pending shape queued on PersistentLevel"), Mode.QueueShapeCreation(PendingRect, WorldA));

	FHitResult GroundHit;
	GroundHit.bBlockingHit = true;
	GroundHit.ImpactPoint = FVector(30.0, 30.0, 0.0);
	GroundHit.ImpactNormal = FVector::UpVector;
	FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult PreHideProbe;
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, PreHideProbe);
	TestEqual(TEXT("Probe hits active PersistentLevel before hide"), PreHideProbe.MatchedLayers.Num(), 1);

	// Hide PersistentLevel: UE toggles bIsVisible and broadcasts LevelActorListChanged (no LevelRemovedFromWorld).
	WorldA->PersistentLevel->bIsVisible = false;
	GEngine->BroadcastLevelActorListChanged();

	AComposableCameraMeshSurfaceStorageActor* FlushedStorage = FindStorageInLevel(WorldA->PersistentLevel);
	if (!TestNotNull(TEXT("Hiding PersistentLevel flushed unsaved edits to StorageActor"), FlushedStorage))
	{
		return false;
	}
	const int32 FlushedTriCount = FlushedStorage->GetAuthoringData().TriangleLayerIds.Num();
	TestTrue(TEXT("Flushed StorageActor holds both dirty triangle and pending shape triangles"), FlushedTriCount > 1);
	if (TestEqual(TEXT("Flushed StorageActor persisted pending shape"),
		FlushedStorage->GetAuthoringData().Shapes.Num(), 1))
	{
		TestEqual(TEXT("Flushed StorageActor preserved PendingRect ShapeId"),
			FlushedStorage->GetAuthoringData().Shapes[0].ShapeId, PendingRect.ShapeId);
	}
	TestFalse(TEXT("HasActiveTargetLevel is false after hiding PersistentLevel"), Mode.HasActiveTargetLevel());
	TestTrue(TEXT("IsDocumentDetached is true after hiding PersistentLevel"), Mode.IsDocumentDetached());
	TestFalse(TEXT("TargetLevel cleared after hiding PersistentLevel"), Mode.TargetLevel.IsValid());

	FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult DetachedProbe;
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, DetachedProbe);
	TestTrue(TEXT("Probe query returns no matched layers while PersistentLevel is hidden/detached"),
		DetachedProbe.MatchedLayers.IsEmpty());
	TestFalse(TEXT("Probe query reports no rejected layer from hidden PersistentLevel"),
		DetachedProbe.NearestRejectedLayerId.IsValid());

	// 2. Unhide PersistentLevel -> BroadcastLevelActorListChanged automatically re-attaches with flushed edits intact.
	WorldA->PersistentLevel->bIsVisible = true;
	GEngine->BroadcastLevelActorListChanged();

	TestTrue(TEXT("HasActiveTargetLevel is true after unhiding PersistentLevel"), Mode.HasActiveTargetLevel());
	TestFalse(TEXT("IsDocumentDetached is false after unhiding PersistentLevel"), Mode.IsDocumentDetached());
	TestEqual(TEXT("TargetLevel re-attached to WorldA->PersistentLevel"),
		Mode.TargetLevel.Get(), WorldA->PersistentLevel.Get());
	TestEqual(TEXT("StorageActor re-bound to flushed StorageActor"),
		Mode.StorageActor.Get(), FlushedStorage);
	TestEqual(TEXT("Re-attached PersistentLevel restored all flushed triangles"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), FlushedTriCount);
	TestEqual(TEXT("Re-attached PersistentLevel restored flushed shape"),
		Mode.Settings->WorkingData.Shapes.Num(), 1);
	FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult ReattachedProbe;
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, ReattachedProbe);
	TestEqual(TEXT("Probe matches restored PersistentLevel layer after unhide"), ReattachedProbe.MatchedLayers.Num(), 1);

	// 3. MakeLevelCurrent(PersistentLevel) sequence: NewCurrentLevel fires BEFORE bIsVisible = true,
	//    then SetLevelVisibility sets bIsVisible = true and broadcasts LevelActorListChanged.
	ModeTools->SetWorld(*WorldB);
	FEditorDelegates::NewCurrentLevel.Broadcast();
	TestEqual(TEXT("Switched to visible WorldB"), Mode.TargetLevel.Get(), WorldB->PersistentLevel.Get());

	WorldA->PersistentLevel->bIsVisible = false;
	ModeTools->SetWorld(*WorldA);
	FEditorDelegates::NewCurrentLevel.Broadcast();
	TestFalse(TEXT("MakeLevelCurrent step 1 (NewCurrentLevel while hidden) detaches temporarily"), Mode.HasActiveTargetLevel());
	TestTrue(TEXT("MakeLevelCurrent step 1 marks IsDocumentDetached"), Mode.IsDocumentDetached());

	WorldA->PersistentLevel->bIsVisible = true;
	GEngine->BroadcastLevelActorListChanged();
	TestTrue(TEXT("MakeLevelCurrent step 2 (SetLevelVisibility + LevelActorListChanged) automatically re-attaches"),
		Mode.HasActiveTargetLevel() && !Mode.IsDocumentDetached());
	TestEqual(TEXT("MakeLevelCurrent re-attached to WorldA->PersistentLevel"),
		Mode.TargetLevel.Get(), WorldA->PersistentLevel.Get());
	TestEqual(TEXT("MakeLevelCurrent preserved flushed triangles"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), FlushedTriCount);

	// 4. Tick() reconciliation fallback when bIsVisible toggles without BroadcastLevelActorListChanged.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 700.0, 0.0, 100.0, 0.0);
	Mode.Settings->TouchDocument();
	Mode.bDirty = true;
	WorldA->PersistentLevel->bIsVisible = false;
	Mode.Tick(nullptr, 0.016f);
	TestFalse(TEXT("Tick detached hidden PersistentLevel"), Mode.HasActiveTargetLevel());
	TestTrue(TEXT("Tick set IsDocumentDetached"), Mode.IsDocumentDetached());
	TestEqual(TEXT("Tick flushed unsaved PersistentLevel edit before detaching"),
		FlushedStorage->GetAuthoringData().TriangleLayerIds.Num(), FlushedTriCount + 1);

	WorldA->PersistentLevel->bIsVisible = true;
	Mode.Tick(nullptr, 0.016f);
	TestTrue(TEXT("Tick automatically re-attached unhidden PersistentLevel"),
		Mode.HasActiveTargetLevel() && !Mode.IsDocumentDetached());
	TestEqual(TEXT("Tick re-attached with latest flushed triangles intact"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), FlushedTriCount + 1);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;

	// 5. Entering EdMode while PersistentLevel->bIsVisible == false starts detached,
	//    and unhiding via BroadcastLevelActorListChanged automatically re-attaches.
	WorldA->PersistentLevel->bIsVisible = false;
	FBatch4EdMode DetachedEnterMode;
	DetachedEnterMode.Owner = &ModeTools.Get();
	DetachedEnterMode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&DetachedEnterMode);
	DetachedEnterMode.Enter();
	bool bMode2Exited = false;
	ON_SCOPE_EXIT
	{
		DetachedEnterMode.Toolkit.Reset();
		if (!bMode2Exited)
		{
			DetachedEnterMode.Exit();
		}
		DetachedEnterMode.Owner = nullptr;
	};

	TestFalse(TEXT("Entering with hidden PersistentLevel has !HasActiveTargetLevel"),
		DetachedEnterMode.HasActiveTargetLevel());
	TestTrue(TEXT("Entering with hidden PersistentLevel starts detached"),
		DetachedEnterMode.IsDocumentDetached());

	WorldA->PersistentLevel->bIsVisible = true;
	GEngine->BroadcastLevelActorListChanged();
	TestTrue(TEXT("Unhiding PersistentLevel via BroadcastLevelActorListChanged re-attaches after detached Enter"),
		DetachedEnterMode.HasActiveTargetLevel() && !DetachedEnterMode.IsDocumentDetached());
	TestEqual(TEXT("DetachedEnterMode attached to WorldA->PersistentLevel"),
		DetachedEnterMode.TargetLevel.Get(), WorldA->PersistentLevel.Get());
	TestEqual(TEXT("DetachedEnterMode loaded flushed StorageActor"),
		DetachedEnterMode.StorageActor.Get(), FlushedStorage);
	TestEqual(TEXT("DetachedEnterMode loaded all flushed triangles"),
		DetachedEnterMode.Settings->WorkingData.TriangleLayerIds.Num(), FlushedTriCount + 1);

	DetachedEnterMode.Toolkit.Reset();
	DetachedEnterMode.Exit();
	bMode2Exited = true;
	return true;
}

// ============================================================================
// 23. [P1-9D-1/3] OFPA StorageActor uses globally unique requested name + readable
//     label, dirties its external package upfront on edit, and flushes WorkingData
//     + PendingShapes on PreSaveExternalActors / OnPrepareWorldsForExplicitSave
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4OFPAStorageActorAndDirtySaveTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.OFPAStorageActorUsesUniqueRequestedNameAndMarksDirtyForSave",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4OFPAStorageActorAndDirtySaveTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("OFPA test world created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AActor* Floor = SpawnBatch4Floor(*World);
	if (!TestNotNull(TEXT("Floor spawned"), Floor)) { return false; }

	World->PersistentLevel->SetUseExternalActors(true);
	if (!TestTrue(TEXT("Test level has OFPA external actors enabled"),
		World->PersistentLevel->IsUsingExternalActors() && World->PersistentLevel->ShouldCreateNewExternalActors()))
	{
		return false;
	}
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		Mode.Toolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	TestNull(TEXT("No StorageActor exists on clean OFPA level entry"), Mode.StorageActor.Get());
	TestFalse(TEXT("OFPA level starts clean"), World->PersistentLevel->GetPackage()->IsDirty());

	// Part A: Editing on an OFPA level immediately ensures a globally unique external StorageActor
	// and marks its external package dirty so Ctrl+S / SaveDirtyPackages / Editor Close discover it.
	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	Mode.Settings->Layers[0].Name = TEXT("OFPALayer");
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 100.0);
	Mode.Settings->NotifyLayerDataChanged();

	AComposableCameraMeshSurfaceStorageActor* Storage = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("OFPA edit created StorageActor for external package dirty tracking"), Storage))
	{
		return false;
	}
	TestTrue(TEXT("OFPA StorageActor is packaged externally"), Storage->IsPackageExternal());
	TestTrue(TEXT("OFPA StorageActor received a globally unique UAID object name"),
		FActorSpawnUtils::IsGloballyUniqueName(Storage->GetFName()));
	TestFalse(TEXT("OFPA StorageActor does not use deterministic CCS_MeshSurfaceData object name"),
		Storage->GetName().StartsWith(TEXT("CCS_MeshSurfaceData")));
	TestEqual(TEXT("OFPA StorageActor keeps readable label"),
		Storage->GetActorLabel(), FString(TEXT("CCS_MeshSurfaceData")));
	TestTrue(TEXT("OFPA StorageActor external package is marked dirty upfront"),
		Storage->GetPackage()->IsDirty());
	TestFalse(TEXT("OFPA edit keeps PersistentLevel .umap package clean"),
		World->PersistentLevel->GetPackage()->IsDirty());
	TestTrue(TEXT("OFPA pre-created actor arms bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
	TestTrue(TEXT("OFPA pre-created actor arms bPendingSaveNeedsDiscard"), Mode.bPendingSaveNeedsDiscard);

	// Part B: Queue a PendingShape and simulate OFPA external actor save via PreSaveExternalActors.
	FComposableCameraMeshAuthoredShape PendingRect;
	PendingRect.ShapeId = FGuid::NewGuid();
	PendingRect.LayerId = Layer0Id;
	PendingRect.Type = EComposableCameraMeshShapeType::Rectangle;
	PendingRect.PlaneOrigin = FVector::ZeroVector;
	PendingRect.PlaneNormal = FVector::UpVector;
	PendingRect.SampleSpacing = 100.0;
	PendingRect.ProjectionDistance = 500.0;
	PendingRect.MinimumFloorNormalZ = 0.5;
	PendingRect.ControlPoints = { FVector2D(-100.0, -100.0), FVector2D(100.0, 100.0) };
	if (!TestTrue(TEXT("Pending shape queued on OFPA level"), Mode.QueueShapeCreation(PendingRect, World)))
	{
		return false;
	}
	TestTrue(TEXT("Pending shape is queued before PreSaveExternalActors"), Mode.IsCreatingShapes());
	TestTrue(TEXT("StorageActor authoring data not yet flushed prior to save callback"),
		Storage->GetAuthoringData().TriangleLayerIds.IsEmpty());

	FEditorDelegates::PreSaveExternalActors.Broadcast(World);

	TestFalse(TEXT("PreSaveExternalActors flushed pending shapes"), Mode.IsCreatingShapes());
	if (TestEqual(TEXT("StorageActor received flushed pending shape"),
		Storage->GetAuthoringData().Shapes.Num(), 1))
	{
		TestEqual(TEXT("Flushed shape preserved PendingRect ShapeId"),
			Storage->GetAuthoringData().Shapes[0].ShapeId, PendingRect.ShapeId);
	}
	const int32 FlushedTriCount = Storage->GetAuthoringData().TriangleLayerIds.Num();
	TestTrue(TEXT("StorageActor received both direct edit triangle and projected shape triangles"),
		FlushedTriCount > 1);
	TestEqual(TEXT("PreSaveExternalActors updated LastAppliedRevision"),
		Mode.LastAppliedRevision, Mode.Settings->DocumentRevision);
	TestFalse(TEXT("OFPA ApplyWorkingDataToLevel did not dirty clean .umap package"),
		World->PersistentLevel->GetPackage()->IsDirty());

	// Simulate external actor package save completion.
	Storage->GetPackage()->SetDirtyFlag(false);
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Storage->GetPackage(), PostSaveContext);
	}
	TestFalse(TEXT("Clean OFPA external package save clears IsDirty"), Mode.IsDirty());
	TestFalse(TEXT("Clean OFPA external package save clears bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
	TestFalse(TEXT("Clean OFPA external package save clears bPendingSaveNeedsDiscard"), Mode.bPendingSaveNeedsDiscard);
	TestEqual(TEXT("Clean OFPA external package save advances SavedRevision"),
		Mode.SavedRevision, Mode.Settings->DocumentRevision);

	// Part C: Subsequent edit on existing OFPA StorageActor dirties external package and flushes
	// via FEditorFileUtils::OnPrepareWorldsForExplicitSave.
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 600.0, 0.0, 100.0);
	Mode.Settings->NotifyLayerDataChanged();
	TestTrue(TEXT("Subsequent OFPA edit dirties existing external actor package"), Storage->GetPackage()->IsDirty());
	TestEqual(TEXT("StorageActor holds previous triangle count before explicit save prepare"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), FlushedTriCount);

	FEditorFileUtils::OnPrepareWorldsForExplicitSave.Broadcast(TArray<UWorld*>{ World });
	TestEqual(TEXT("OnPrepareWorldsForExplicitSave flushed subsequent OFPA edit"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), FlushedTriCount + 1);
	TestEqual(TEXT("OnPrepareWorldsForExplicitSave updated LastAppliedRevision"),
		Mode.LastAppliedRevision, Mode.Settings->DocumentRevision);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;

	// Part D: Discarding an edit that pre-created an OFPA StorageActor destroys that actor cleanly.
	UWorld* DiscardWorld = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("OFPA discard test world created"), DiscardWorld)) { return false; }
	ON_SCOPE_EXIT { DiscardWorld->DestroyWorld(false); };
	DiscardWorld->PersistentLevel->SetUseExternalActors(true);

	FBatch4MeshTestModeTools DiscardModeTools(*DiscardWorld);
	FBatch4EdMode DiscardMode;
	DiscardMode.Owner = &DiscardModeTools;
	DiscardMode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&DiscardMode);
	DiscardMode.Enter();
	bool bDiscardModeExited = false;
	ON_SCOPE_EXIT
	{
		DiscardMode.Toolkit.Reset();
		if (!bDiscardModeExited)
		{
			DiscardMode.Exit();
		}
		DiscardMode.Owner = nullptr;
	};

	DiscardMode.Settings->AddLayer();
	TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> CreatedForDirty = DiscardMode.StorageActor;
	if (!TestTrue(TEXT("OFPA AddLayer pre-created external StorageActor"), CreatedForDirty.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("DiscardWorkingData removes pre-created OFPA StorageActor"), DiscardMode.DiscardWorkingData());
	TestFalse(TEXT("Pre-created OFPA StorageActor was destroyed on discard"),
		CreatedForDirty.IsValid() && !CreatedForDirty->IsActorBeingDestroyed());
	TestFalse(TEXT("OFPA mode is clean after discard"), DiscardMode.IsDirty());

	DiscardMode.Toolkit.Reset();
	DiscardMode.Exit();
	bDiscardModeExited = true;
	return true;
}

// ============================================================================
// 24. [P1-9D-2] PIE streaming sublevel hide destroys transient PreviewActor
//     via PreLevelRemovedFromWorld, rejects hidden/removing/disassociating levels,
//     and DestroyPIEPreviewActor detaches cleanly even if OwningWorld is already null
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4PIELevelHidePreviewCleanupTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.PIELevelHideCleansUpPreviewActorWithoutLeakingInLevelActors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4PIELevelHidePreviewCleanupTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("GEngine available"), GEngine)) { return false; }

	UWorld* PIEWorld = UWorld::CreateWorld(EWorldType::PIE, false);
	if (!TestNotNull(TEXT("PIE test world created"), PIEWorld)) { return false; }
	GEngine->CreateNewWorldContext(EWorldType::PIE).SetCurrentWorld(PIEWorld);
	ON_SCOPE_EXIT
	{
		PIEWorld->PersistentLevel->bIsVisible = true;
		PIEWorld->PersistentLevel->bIsBeingRemoved = false;
		PIEWorld->PersistentLevel->bIsDisassociatingLevel = false;
		PIEWorld->PersistentLevel->OwningWorld = PIEWorld;
		GEngine->DestroyWorldContext(PIEWorld);
		PIEWorld->DestroyWorld(false);
	};

	AComposableCameraMeshSurfaceStorageActor* Storage =
		PIEWorld->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("PIE StorageActor spawned"), Storage)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.AddDefaulted();
	Layers[0].LayerId = FGuid::NewGuid();
	Layers[0].Name = TEXT("PIEHideLayer");
	Layers[0].bEnabled = true;
	FComposableCameraMeshSurfaceAuthoringData Data;
	AddBatch4FlatTriangle(Data, Layers[0].LayerId, 0.0, 0.0, 120.0);
	Storage->SetAuthoringData(Layers, Data);

	auto MakeNativePreviewMeshes = []() -> TArray<FNativePreviewLayerMesh>
	{
		TArray<FResolvedSurfaceLayerMesh> Resolved;
		Resolved.AddDefaulted();
		Resolved[0].LayerIndex = 0;
		Resolved[0].Color = FColor::Cyan;
		Resolved[0].LocalVertices = { FVector(0.0, 0.0, 2.0), FVector(100.0, 0.0, 2.0), FVector(0.0, 100.0, 2.0) };
		Resolved[0].Indices = { 0, 1, 2 };
		TArray<FNativePreviewLayerMesh> Native;
		BuildNativePreviewMeshes(Resolved, Native);
		return Native;
	};

	auto FindTransientPreviewActorInLevel = [](ULevel* Level) -> AActor*
	{
		if (!Level) { return nullptr; }
		for (AActor* Actor : Level->Actors)
		{
			if (IsValid(Actor) && !Actor->IsActorBeingDestroyed()
				&& Actor->HasAnyFlags(RF_Transient)
				&& Actor->FindComponentByClass<UDynamicMeshComponent>() != nullptr)
			{
				return Actor;
			}
		}
		return nullptr;
	};

	// Part A: AppendNativePreviewMeshes rejects hidden, being-removed, and disassociating levels.
	{
		TArray<FNativePreviewLayerMesh> Meshes = MakeNativePreviewMeshes();
		PIEWorld->PersistentLevel->bIsVisible = false;
		TestNull(TEXT("AppendNativePreviewMeshes rejects !bIsVisible level"),
			AppendNativePreviewMeshes(*Storage, nullptr, Meshes, /*bEditorPreview=*/false));
		PIEWorld->PersistentLevel->bIsVisible = true;

		Meshes = MakeNativePreviewMeshes();
		PIEWorld->PersistentLevel->bIsBeingRemoved = true;
		TestNull(TEXT("AppendNativePreviewMeshes rejects bIsBeingRemoved level"),
			AppendNativePreviewMeshes(*Storage, nullptr, Meshes, /*bEditorPreview=*/false));
		PIEWorld->PersistentLevel->bIsBeingRemoved = false;

		Meshes = MakeNativePreviewMeshes();
		PIEWorld->PersistentLevel->bIsDisassociatingLevel = true;
		TestNull(TEXT("AppendNativePreviewMeshes rejects bIsDisassociatingLevel level"),
			AppendNativePreviewMeshes(*Storage, nullptr, Meshes, /*bEditorPreview=*/false));
		PIEWorld->PersistentLevel->bIsDisassociatingLevel = false;

		TestNull(TEXT("Rejected preview attempts leaked zero preview actors into Level->Actors"),
			FindTransientPreviewActorInLevel(PIEWorld->PersistentLevel));
	}

	// Part B: DestroyPIEPreviewActor fallback removes PreviewActor from Level->Actors and
	// Level->ActorsForGC even when Level->OwningWorld has already been cleared.
	{
		TArray<FNativePreviewLayerMesh> Meshes = MakeNativePreviewMeshes();
		AActor* FallbackPreview = AppendNativePreviewMeshes(*Storage, nullptr, Meshes, /*bEditorPreview=*/false);
		if (!TestNotNull(TEXT("AppendNativePreviewMeshes created PIE preview actor on visible level"), FallbackPreview))
		{
			return false;
		}
		TestTrue(TEXT("Created PIE preview actor resides in Level->Actors"),
			PIEWorld->PersistentLevel->Actors.Contains(FallbackPreview));

		PIEWorld->PersistentLevel->OwningWorld = nullptr;
		TestNull(TEXT("Disassociated level reports PreviewActor->GetWorld() == nullptr"), FallbackPreview->GetWorld());

		DestroyPIEPreviewActor(FallbackPreview);

		TestFalse(TEXT("Fallback DestroyPIEPreviewActor removed actor from Level->Actors"),
			PIEWorld->PersistentLevel->Actors.Contains(FallbackPreview));
		TestFalse(TEXT("Fallback DestroyPIEPreviewActor removed actor from Level->ActorsForGC"),
			PIEWorld->PersistentLevel->ActorsForGC.Contains(FallbackPreview));
		TestFalse(TEXT("Fallback DestroyPIEPreviewActor marked actor as garbage"),
			IsValid(FallbackPreview));

		PIEWorld->PersistentLevel->OwningWorld = PIEWorld;
	}

	// Part C: Live TickMeshLayerPreview + PreLevelRemovedFromWorld destroys preview actor
	// while OwningWorld is still valid and skips hidden sublevels on subsequent ticks.
PRAGMA_DISABLE_DEPRECATION_WARNINGS
	const bool bCanDriveToolPreview = GEditor && GLevelEditorModeToolsIsValid()
		&& !GLevelEditorModeTools().IsModeActive(FComposableCameraMeshLayerEdMode::ModeId);
PRAGMA_ENABLE_DEPRECATION_WARNINGS
	if (bCanDriveToolPreview)
	{
		const bool bWasPreviewActive = FComposableCameraMeshLayerTool::IsPreviewModeActive();
		if (!bWasPreviewActive)
		{
			FComposableCameraMeshLayerTool::TogglePreviewMode();
		}
		ON_SCOPE_EXIT
		{
			if (!bWasPreviewActive && FComposableCameraMeshLayerTool::IsPreviewModeActive())
			{
				FComposableCameraMeshLayerTool::TogglePreviewMode();
PRAGMA_DISABLE_DEPRECATION_WARNINGS
				if (GEditor && GLevelEditorModeToolsIsValid())
				{
					GLevelEditorModeTools().DestroyMode(FComposableCameraMeshLayerPreviewEdMode::ModeId);
				}
PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
		};

		AActor* LivePIEPreview = nullptr;
		const double Deadline = FPlatformTime::Seconds() + 3.0;
		while (!LivePIEPreview && FPlatformTime::Seconds() < Deadline)
		{
			FTSTicker::GetCoreTicker().Tick(0.016f);
			LivePIEPreview = FindTransientPreviewActorInLevel(PIEWorld->PersistentLevel);
			if (!LivePIEPreview)
			{
				FPlatformProcess::Sleep(0.001f);
			}
		}
		if (!TestNotNull(TEXT("TickMeshLayerPreview spawned transient PIE preview actor in Level->Actors"), LivePIEPreview))
		{
			return false;
		}
		TestTrue(TEXT("Live PIE preview actor is tracked in Level->Actors"),
			PIEWorld->PersistentLevel->Actors.Contains(LivePIEPreview));

		// Simulate PIE sublevel hide: PreLevelRemovedFromWorld fires before OwningWorld is cleared.
		FWorldDelegates::PreLevelRemovedFromWorld.Broadcast(PIEWorld->PersistentLevel, PIEWorld);
		TestFalse(TEXT("PreLevelRemovedFromWorld removed PIE preview actor from Level->Actors"),
			PIEWorld->PersistentLevel->Actors.Contains(LivePIEPreview));
		TestTrue(TEXT("PreLevelRemovedFromWorld destroyed PIE preview actor"),
			!IsValid(LivePIEPreview) || LivePIEPreview->IsActorBeingDestroyed());
		TestNull(TEXT("Zero transient preview actors remain in Level->Actors after PreLevelRemovedFromWorld"),
			FindTransientPreviewActorInLevel(PIEWorld->PersistentLevel));

		// Subsequent ticks while level is hidden must NOT respawn a preview actor.
		PIEWorld->PersistentLevel->bIsVisible = false;
		for (int32 TickIdx = 0; TickIdx < 4; ++TickIdx)
		{
			FTSTicker::GetCoreTicker().Tick(0.016f);
		}
		TestNull(TEXT("Hidden PIE level does not respawn preview actor on subsequent ticks"),
			FindTransientPreviewActorInLevel(PIEWorld->PersistentLevel));
		PIEWorld->PersistentLevel->bIsVisible = true;
	}

	return true;
}

// ============================================================================
// 25. [P1-9D-3] Non-OFPA edit dirties Level package immediately (without eagerly
//     spawning StorageActor), OnPrepareWorldsForExplicitSave flushes WorkingData
//     + PendingShapes, and DiscardWorkingData cleanly restores saved state
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4NonOFPADirtyAndExplicitSaveTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.NonOFPAEditDirtiesLevelPackageAndExplicitSaveFlushesWorkingData",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4NonOFPADirtyAndExplicitSaveTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Non-OFPA test world created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AActor* Floor = SpawnBatch4Floor(*World);
	if (!TestNotNull(TEXT("Floor spawned"), Floor)) { return false; }

	TestFalse(TEXT("Test level is non-OFPA"), World->PersistentLevel->IsUsingExternalActors());
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		Mode.Toolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	TestFalse(TEXT("Mode starts clean"), Mode.IsDirty());
	TestFalse(TEXT("Level package starts clean"), World->PersistentLevel->GetPackage()->IsDirty());
	TestNull(TEXT("No StorageActor exists initially"), Mode.StorageActor.Get());

	// Part A: Editing on a non-OFPA level immediately marks Level package dirty without spawning StorageActor.
	const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 100.0);
	Mode.Settings->NotifyLayerDataChanged();

	TestTrue(TEXT("Edit marks Mode dirty"), Mode.IsDirty());
	TestTrue(TEXT("Non-OFPA edit immediately marks TargetLevel package dirty for Save/Close/Open/New"),
		Mode.TargetLevel->GetPackage()->IsDirty());
	TestNull(TEXT("Non-OFPA dirty marking does not eagerly spawn StorageActor"), Mode.StorageActor.Get());

	// Part B: DiscardWorkingData restores clean state cleanly without having spawned a StorageActor.
	TestTrue(TEXT("DiscardWorkingData succeeds before any flush"), Mode.DiscardWorkingData());
	TestFalse(TEXT("Mode is clean after DiscardWorkingData"), Mode.IsDirty());
	TestTrue(TEXT("WorkingData restored to empty after DiscardWorkingData"),
		Mode.Settings->WorkingData.Indices.IsEmpty());
	TestNull(TEXT("Still no StorageActor after discarding unflushed non-OFPA edit"), Mode.FindStorageActor());

	// Part C: Re-edit + queue PendingShape -> level package dirtied -> OnPrepareWorldsForExplicitSave
	// flushes both WorkingData and PendingShapes into a non-OFPA StorageActor.
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);
	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 100.0);
	Mode.Settings->NotifyLayerDataChanged();
	TestTrue(TEXT("Re-edit dirties clean non-OFPA level package"), Mode.TargetLevel->GetPackage()->IsDirty());

	FComposableCameraMeshAuthoredShape PendingRect;
	PendingRect.ShapeId = FGuid::NewGuid();
	PendingRect.LayerId = Layer0Id;
	PendingRect.Type = EComposableCameraMeshShapeType::Rectangle;
	PendingRect.PlaneOrigin = FVector::ZeroVector;
	PendingRect.PlaneNormal = FVector::UpVector;
	PendingRect.SampleSpacing = 100.0;
	PendingRect.ProjectionDistance = 500.0;
	PendingRect.MinimumFloorNormalZ = 0.5;
	PendingRect.ControlPoints = { FVector2D(-100.0, -100.0), FVector2D(100.0, 100.0) };
	if (!TestTrue(TEXT("Pending shape queued on non-OFPA level"), Mode.QueueShapeCreation(PendingRect, World)))
	{
		return false;
	}
	TestTrue(TEXT("Pending shape is queued before explicit save"), Mode.IsCreatingShapes());
	TestNull(TEXT("StorageActor still not spawned prior to explicit save prepare"), Mode.StorageActor.Get());

	FEditorFileUtils::OnPrepareWorldsForExplicitSave.Broadcast(TArray<UWorld*>{ World });

	AComposableCameraMeshSurfaceStorageActor* Storage = Mode.StorageActor.Get();
	if (!TestNotNull(TEXT("OnPrepareWorldsForExplicitSave spawned and flushed StorageActor"), Storage))
	{
		return false;
	}
	TestFalse(TEXT("Non-OFPA StorageActor is stored inside level package"), Storage->IsPackageExternal());
	TestTrue(TEXT("Non-OFPA StorageActor keeps MakeUniqueObjectName prefix"),
		Storage->GetName().StartsWith(TEXT("CCS_MeshSurfaceData")));
	TestFalse(TEXT("OnPrepareWorldsForExplicitSave drained pending shapes"), Mode.IsCreatingShapes());
	if (TestEqual(TEXT("Flushed StorageActor persisted pending shape"),
		Storage->GetAuthoringData().Shapes.Num(), 1))
	{
		TestEqual(TEXT("Flushed shape preserved PendingRect ShapeId"),
			Storage->GetAuthoringData().Shapes[0].ShapeId, PendingRect.ShapeId);
	}
	const int32 SavedTriCount = Storage->GetAuthoringData().TriangleLayerIds.Num();
	TestTrue(TEXT("Flushed StorageActor holds both direct triangle and projected shape triangles"),
		SavedTriCount > 1);
	TestEqual(TEXT("OnPrepareWorldsForExplicitSave updated LastAppliedRevision"),
		Mode.LastAppliedRevision, Mode.Settings->DocumentRevision);

	// Complete save checkpoint and verify post-save Discard restores cleanly.
	Storage->GetPackage()->SetDirtyFlag(false);
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), World->PersistentLevel->GetPackage(), PostSaveContext);
	}
	TestFalse(TEXT("Clean PackageSaved clears IsDirty"), Mode.IsDirty());
	TestEqual(TEXT("Clean PackageSaved advances SavedRevision"), Mode.SavedRevision, Mode.Settings->DocumentRevision);

	AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 700.0, 0.0, 100.0);
	Mode.Settings->NotifyLayerDataChanged();
	TestTrue(TEXT("Post-save edit dirties non-OFPA level package again"), Mode.TargetLevel->GetPackage()->IsDirty());
	TestTrue(TEXT("Post-save DiscardWorkingData succeeds"), Mode.DiscardWorkingData());
	TestFalse(TEXT("Post-save DiscardWorkingData clears Mode dirty state"), Mode.IsDirty());
	TestEqual(TEXT("Post-save DiscardWorkingData restores saved triangle count"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), SavedTriCount);
	TestEqual(TEXT("Post-save DiscardWorkingData restores SavedRevision"),
		Mode.Settings->DocumentRevision, Mode.SavedRevision);

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	return true;
}

// ============================================================================
// 26. [P0-10D-1] Discard -> Edit -> Undo x2 never creates duplicate StorageActors,
//     and undoing an unsaved OFPA edit destroys the empty pre-created StorageActor
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4DiscardEditUndoTwiceTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.DiscardEditUndoTwiceNeverCreatesDuplicateStorageActorsOrOrphanOFPA",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4DiscardEditUndoTwiceTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	auto CountLiveStorageActors = [](const ULevel* Level) -> int32
	{
		if (!Level) { return 0; }
		int32 Count = 0;
		for (AActor* Actor : Level->Actors)
		{
			if (const AComposableCameraMeshSurfaceStorageActor* Storage =
				Cast<AComposableCameraMeshSurfaceStorageActor>(Actor))
			{
				if (IsValid(Storage) && !Storage->IsActorBeingDestroyed())
				{
					++Count;
				}
			}
		}
		return Count;
	};

	// Part A (OFPA clean level): Edit 1 (T1, spawns Actor1) -> Discard (T2) ->
	// Edit 2 (T3, spawns Actor2) -> Undo T3 -> Undo T2 must keep ONLY 1 valid StorageActor.
	{
		UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
		if (!TestNotNull(TEXT("Part A OFPA test world created"), World)) { return false; }
		ON_SCOPE_EXIT { World->DestroyWorld(false); };

		World->PersistentLevel->SetUseExternalActors(true);
		if (!TestTrue(TEXT("Part A level has OFPA external actors enabled"),
			World->PersistentLevel->IsUsingExternalActors() && World->PersistentLevel->ShouldCreateNewExternalActors()))
		{
			return false;
		}

		FBatch4MeshTestModeTools ModeTools(*World);
		FBatch4EdMode Mode;
		Mode.Owner = &ModeTools;
		Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
		Mode.Enter();
		bool bExited = false;
		ON_SCOPE_EXIT
		{
			Mode.Toolkit.Reset();
			if (!bExited)
			{
				Mode.Exit();
			}
			Mode.Owner = nullptr;
		};

		TestEqual(TEXT("Part A starts with 0 live StorageActors"), CountLiveStorageActors(World->PersistentLevel), 0);
		const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;

		// T1: Edit 1 spawns unsaved external Actor1.
		{
			const FScopedTransaction Edit1Tx(NSLOCTEXT("Batch4Test", "Edit1OFPA", "Edit 1 OFPA"));
			Mode.Settings->Modify();
			AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 0.0, 0.0, 100.0);
			Mode.Settings->NotifyLayerDataChanged();
		}
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> Actor1 = Mode.StorageActor;
		if (!TestTrue(TEXT("Edit 1 spawned Actor1"), Actor1.IsValid())) { return false; }
		TestTrue(TEXT("Actor1 armed bPendingSaveCreatedActor"), Mode.bPendingSaveCreatedActor);
		TestEqual(TEXT("1 live StorageActor exists after Edit 1"), CountLiveStorageActors(World->PersistentLevel), 1);

		// T2: Discard destroys never-saved Actor1 non-transactionally.
		TestTrue(TEXT("DiscardWorkingData removes unsaved Actor1"), Mode.DiscardWorkingData());
		TestFalse(TEXT("Actor1 destroyed by Discard"),
			Actor1.IsValid() && !Actor1->IsActorBeingDestroyed());
		TestEqual(TEXT("0 live StorageActors remain after Discard"), CountLiveStorageActors(World->PersistentLevel), 0);
		TestFalse(TEXT("StorageActor cleared after Discard"), Mode.StorageActor.IsValid());
		TestFalse(TEXT("PendingSaveActor cleared after Discard"), Mode.PendingSaveActor.IsValid());
		TestFalse(TEXT("bPendingSaveCreatedActor cleared after Discard"), Mode.bPendingSaveCreatedActor);
		TestFalse(TEXT("bPendingSaveNeedsDiscard cleared after Discard"), Mode.bPendingSaveNeedsDiscard);
		TestFalse(TEXT("Mode is clean after Discard"), Mode.IsDirty());

		// T3: Edit 2 spawns unsaved external Actor2.
		{
			const FScopedTransaction Edit2Tx(NSLOCTEXT("Batch4Test", "Edit2OFPA", "Edit 2 OFPA"));
			Mode.Settings->Modify();
			AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 300.0, 0.0, 100.0);
			Mode.Settings->NotifyLayerDataChanged();
		}
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> Actor2 = Mode.StorageActor;
		if (!TestTrue(TEXT("Edit 2 spawned Actor2"), Actor2.IsValid())) { return false; }
		TestEqual(TEXT("1 live StorageActor exists after Edit 2"), CountLiveStorageActors(World->PersistentLevel), 1);

		// Undo T3: returns to clean SavedRevision and destroys unsaved Actor2 non-transactionally.
		TestTrue(TEXT("Undo T3 succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo T3 restores clean SavedRevision"), Mode.Settings->DocumentRevision, Mode.SavedRevision);
		TestFalse(TEXT("Undo T3 destroyed unsaved Actor2"),
			Actor2.IsValid() && !Actor2->IsActorBeingDestroyed());
		TestEqual(TEXT("0 live StorageActors remain after Undo T3"), CountLiveStorageActors(World->PersistentLevel), 0);

		// Undo T2 (Undo Discard): restores Edit 1 in Settings and spawns at most 1 live StorageActor (never 2!).
		TestTrue(TEXT("Undo T2 (Undo Discard) succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Undo T2 restored Edit 1 triangle"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
		TestFalse(TEXT("Destroyed Actor1 was NOT resurrected by Undo T2"),
			Actor1.IsValid() && !Actor1->IsActorBeingDestroyed());
		TestEqual(TEXT("ONLY 1 live StorageActor exists in Level->Actors after Undo T3 + Undo T2"),
			CountLiveStorageActors(World->PersistentLevel), 1);
		TestTrue(TEXT("Mode tracks the single surviving StorageActor"), Mode.StorageActor.IsValid());
		TestTrue(TEXT("Restored Edit 1 requires flush to surviving StorageActor"), Mode.NeedsFlushToStorageActor());

		// Explicit save flushes Edit 1 cleanly into the single StorageActor without spawning duplicates.
		FEditorFileUtils::OnPrepareWorldsForExplicitSave.Broadcast(TArray<UWorld*>{ World });
		TestEqual(TEXT("Still ONLY 1 live StorageActor after explicit save flush"),
			CountLiveStorageActors(World->PersistentLevel), 1);
		if (TestNotNull(TEXT("Surviving StorageActor valid after flush"), Mode.StorageActor.Get()))
		{
			TestEqual(TEXT("Surviving StorageActor received Edit 1 triangle"),
				Mode.StorageActor->GetAuthoringData().TriangleLayerIds.Num(), 1);
		}

		// Defense-in-depth duplicate reconciliation in PostUndo: if a stray duplicate actor exists,
		// Undo removes the duplicate and invalidates LastAppliedRevision so surviving actor re-syncs.
		AComposableCameraMeshSurfaceStorageActor* StrayDuplicate =
			World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		if (!TestNotNull(TEXT("Stray duplicate actor spawned for defense-in-depth check"), StrayDuplicate)) { return false; }
		TestEqual(TEXT("2 live StorageActors exist before defense-in-depth PostUndo"),
			CountLiveStorageActors(World->PersistentLevel), 2);
		{
			const FScopedTransaction Edit3Tx(NSLOCTEXT("Batch4Test", "Edit3Dedup", "Edit 3 Dedup Check"));
			Mode.Settings->Modify();
			AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 600.0, 0.0, 100.0);
			Mode.Settings->NotifyLayerDataChanged();
		}
		TestTrue(TEXT("Undo triggers defense-in-depth duplicate reconciliation"), GEditor->UndoTransaction());
		TestEqual(TEXT("Defense-in-depth PostUndo reduced Level->Actors back to 1 live StorageActor"),
			CountLiveStorageActors(World->PersistentLevel), 1);
		TestFalse(TEXT("Defense-in-depth PostUndo invalidated LastAppliedRevision"), Mode.LastAppliedRevision.IsValid());
		TestTrue(TEXT("Surviving StorageActor marked needing flush after dedup"), Mode.NeedsFlushToStorageActor());

		Mode.Toolkit.Reset();
		Mode.Exit();
		bExited = true;
	}

	// Part B (OFPA clean level): Edit 1 (T1, spawns empty Actor1) -> Undo T1 returns to clean SavedRevision
	// and destroys unsaved empty Actor1 so Ctrl+S never writes an empty orphan OFPA package.
	{
		UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
		if (!TestNotNull(TEXT("Part B OFPA test world created"), World)) { return false; }
		ON_SCOPE_EXIT { World->DestroyWorld(false); };

		World->PersistentLevel->SetUseExternalActors(true);
		if (!TestTrue(TEXT("Part B level has OFPA external actors enabled"),
			World->PersistentLevel->IsUsingExternalActors() && World->PersistentLevel->ShouldCreateNewExternalActors()))
		{
			return false;
		}

		FBatch4MeshTestModeTools ModeTools(*World);
		FBatch4EdMode Mode;
		Mode.Owner = &ModeTools;
		Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
		Mode.Enter();
		bool bExited = false;
		ON_SCOPE_EXIT
		{
			Mode.Toolkit.Reset();
			if (!bExited)
			{
				Mode.Exit();
			}
			Mode.Owner = nullptr;
		};

		const FGuid Layer0Id = Mode.Settings->Layers[0].LayerId;
		{
			const FScopedTransaction Edit1Tx(NSLOCTEXT("Batch4Test", "Edit1OFPAOrphan", "Edit 1 OFPA Orphan"));
			Mode.Settings->Modify();
			AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 0.0, 0.0, 100.0);
			Mode.Settings->NotifyLayerDataChanged();
		}
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> Actor1 = Mode.StorageActor;
		if (!TestTrue(TEXT("OFPA Edit 1 spawned empty Actor1"), Actor1.IsValid())) { return false; }
		TestTrue(TEXT("Actor1 is externally packaged"), Actor1->IsPackageExternal());
		TestTrue(TEXT("Actor1 starts empty prior to flush"), Actor1->GetAuthoringData().TriangleLayerIds.IsEmpty());
		TestEqual(TEXT("1 live StorageActor exists after Edit 1"), CountLiveStorageActors(World->PersistentLevel), 1);

		TestTrue(TEXT("Undo T1 succeeds"), GEditor->UndoTransaction());
		TestEqual(TEXT("Settings returned to clean SavedRevision"), Mode.Settings->DocumentRevision, Mode.SavedRevision);
		TestTrue(TEXT("Settings WorkingData is empty after Undo T1"), Mode.Settings->WorkingData.TriangleLayerIds.IsEmpty());
		TestFalse(TEXT("Unsaved empty Actor1 was destroyed on Undo T1"),
			Actor1.IsValid() && !Actor1->IsActorBeingDestroyed());
		TestEqual(TEXT("Zero live StorageActors remain in Level->Actors after Undo T1"),
			CountLiveStorageActors(World->PersistentLevel), 0);
		TestFalse(TEXT("StorageActor reset after Undo T1"), Mode.StorageActor.IsValid());
		TestFalse(TEXT("PendingSaveActor reset after Undo T1"), Mode.PendingSaveActor.IsValid());
		TestFalse(TEXT("bPendingSaveCreatedActor cleared after Undo T1"), Mode.bPendingSaveCreatedActor);
		TestFalse(TEXT("bPendingSaveNeedsDiscard cleared after Undo T1"), Mode.bPendingSaveNeedsDiscard);
		TestFalse(TEXT("LastAppliedActor reset after Undo T1"), Mode.LastAppliedActor.IsValid());
		TestEqual(TEXT("LastAppliedActorRevision reset after Undo T1"), Mode.LastAppliedActorRevision, uint64(0));
		TestFalse(TEXT("Mode is clean after Undo T1"), Mode.IsDirty());
		TestFalse(TEXT("NeedsFlushToStorageActor is false after Undo T1"), Mode.NeedsFlushToStorageActor());

		// Explicit save & external actor save must NOT respawn an empty orphan OFPA StorageActor.
		FEditorFileUtils::OnPrepareWorldsForExplicitSave.Broadcast(TArray<UWorld*>{ World });
		FEditorDelegates::PreSaveExternalActors.Broadcast(World);
		TestEqual(TEXT("Zero orphan StorageActors spawned on Ctrl+S after Undo T1"),
			CountLiveStorageActors(World->PersistentLevel), 0);

		Mode.Toolkit.Reset();
		Mode.Exit();
		bExited = true;
	}

	return true;
}

// ============================================================================
// 27. [P0-10D-2] Undo Discard -> Undo Edit invalidates stale LastAppliedRevision
//     and flushes reverted V0 back into StorageActor on Explicit Save and PIE
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBatch4UndoDiscardUndoEditFlushTest,
	"ComposableCameraSystem.Editor.MeshCamera.Batch4.UndoDiscardThenUndoEditFlushesRevertedDataOnExplicitSaveAndPIE",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBatch4UndoDiscardUndoEditFlushTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor transactor available"), GEditor ? GEditor->Trans.Get() : nullptr))
	{
		return false;
	}

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Test world created"), World)) { return false; }
	ON_SCOPE_EXIT { World->DestroyWorld(false); };

	AComposableCameraMeshSurfaceStorageActor* Storage =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("Existing saved StorageActor spawned"), Storage)) { return false; }

	TArray<FComposableCameraMeshLayerDefinition> V0Layers;
	V0Layers.AddDefaulted();
	const FGuid Layer0Id = FGuid::NewGuid();
	V0Layers[0].LayerId = Layer0Id;
	V0Layers[0].Name = TEXT("SavedV0Layer");
	FComposableCameraMeshSurfaceAuthoringData V0Data;
	AddBatch4FlatTriangle(V0Data, Layer0Id, 0.0, 0.0, 100.0);
	Storage->SetAuthoringData(V0Layers, V0Data);
	Storage->GetPackage()->SetDirtyFlag(false);
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);

	FBatch4MeshTestModeTools ModeTools(*World);
	FBatch4EdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Mode.Enter();
	bool bExited = false;
	ON_SCOPE_EXIT
	{
		Mode.Toolkit.Reset();
		if (!bExited)
		{
			Mode.Exit();
		}
		Mode.Owner = nullptr;
	};

	const FGuid Rev0 = Mode.SavedRevision;
	TestEqual(TEXT("Existing StorageActor bound"), Mode.StorageActor.Get(), Storage);
	TestEqual(TEXT("LastAppliedActor initialized to existing StorageActor"), Mode.LastAppliedActor.Get(), Storage);
	TestEqual(TEXT("LastAppliedActorRevision matches StorageActor revision"),
		Mode.LastAppliedActorRevision, Storage->GetEditorDataRevision());
	TestEqual(TEXT("Settings starts at V0 (1 triangle)"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
	TestFalse(TEXT("Mode starts clean"), Mode.IsDirty());
	TestFalse(TEXT("NeedsFlushToStorageActor starts false"), Mode.NeedsFlushToStorageActor());

	// Part A: Explicit Save (OnPrepareWorldsForExplicitSave) after Edit 1 -> Apply -> Discard -> Undo Discard -> Undo Edit 1.
	{
		const FScopedTransaction Edit1Tx(NSLOCTEXT("Batch4Test", "UndoDiscardEdit1", "Edit 1 Add Triangle V1"));
		Mode.Settings->Modify();
		AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 400.0, 0.0, 100.0);
		Mode.Settings->NotifyLayerDataChanged();
	}
	TestEqual(TEXT("Edit 1 produced V1 (2 triangles)"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 2);

	TestTrue(TEXT("ApplyWorkingDataToLevel writes V1 into StorageActor"), Mode.ApplyWorkingDataToLevel());
	TestEqual(TEXT("StorageActor now holds V1 (2 triangles)"), Storage->GetAuthoringData().TriangleLayerIds.Num(), 2);
	TestTrue(TEXT("bPendingSaveNeedsDiscard armed after Apply"), Mode.bPendingSaveNeedsDiscard);
	TestEqual(TEXT("LastAppliedActorRevision tracks V1 apply"),
		Mode.LastAppliedActorRevision, Storage->GetEditorDataRevision());

	// T2: Discard reverts both StorageActor and Settings to V0.
	TestTrue(TEXT("DiscardWorkingData reverts StorageActor and Settings to V0"), Mode.DiscardWorkingData());
	TestEqual(TEXT("StorageActor reverted to V0 (1 triangle)"), Storage->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestEqual(TEXT("Settings reverted to V0 (1 triangle)"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
	TestEqual(TEXT("LastAppliedRevision restored to Rev0 after Discard"), Mode.LastAppliedRevision, Rev0);
	TestEqual(TEXT("LastAppliedActorRevision tracks Discard revision"),
		Mode.LastAppliedActorRevision, Storage->GetEditorDataRevision());
	TestFalse(TEXT("Mode is clean after Discard"), Mode.IsDirty());

	// Undo T2 (Undo Discard): StorageActor restored to V1, Settings restored to V1.
	TestTrue(TEXT("Undo T2 (Undo Discard) succeeds"), GEditor->UndoTransaction());
	TestEqual(TEXT("Undo T2 restored V1 on StorageActor"), Storage->GetAuthoringData().TriangleLayerIds.Num(), 2);
	TestEqual(TEXT("Undo T2 restored V1 on Settings"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 2);
	TestFalse(TEXT("Undo T2 invalidated LastAppliedRevision after StorageActor revision changed"),
		Mode.LastAppliedRevision.IsValid());

	// Undo T1 (Undo Edit 1): Settings reverted to V0 (bDirty == false), while StorageActor STILL holds V1!
	TestTrue(TEXT("Undo T1 (Undo Edit 1) succeeds"), GEditor->UndoTransaction());
	TestEqual(TEXT("Settings reverted to Rev0"), Mode.Settings->DocumentRevision, Rev0);
	TestEqual(TEXT("Settings reverted to V0 (1 triangle)"), Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
	TestFalse(TEXT("Working document bDirty is false at Rev0"), Mode.bDirty);
	TestEqual(TEXT("StorageActor still holds stale undone V1 before flush"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), 2);
	TestTrue(TEXT("NeedsFlushToStorageActor returns true when StorageActor holds stale V1"),
		Mode.NeedsFlushToStorageActor());

	// HandlePackageSaved MUST refuse to mark Saved while StorageActor still holds stale V1.
	Storage->GetPackage()->SetDirtyFlag(false);
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Storage->GetPackage(), PostSaveContext);
	}
	TestTrue(TEXT("HandlePackageSaved refuses to clear dirty state before stale V1 is flushed"),
		Mode.IsDirty() && Mode.NeedsFlushToStorageActor());

	// Explicit Save (Ctrl+S / Save All) MUST flush reverted V0 back into StorageActor!
	FEditorFileUtils::OnPrepareWorldsForExplicitSave.Broadcast(TArray<UWorld*>{ World });
	TestEqual(TEXT("OnPrepareWorldsForExplicitSave flushed reverted V0 (1 triangle, NOT undone V1) to StorageActor"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("StorageActor vertices match reverted V0 exactly"),
		Storage->GetAuthoringData().Vertices == V0Data.Vertices);
	TestEqual(TEXT("LastAppliedRevision synced to Rev0 after flush"), Mode.LastAppliedRevision, Rev0);
	TestEqual(TEXT("LastAppliedActorRevision synced to StorageActor after flush"),
		Mode.LastAppliedActorRevision, Storage->GetEditorDataRevision());
	TestFalse(TEXT("NeedsFlushToStorageActor cleared after flushing V0"), Mode.NeedsFlushToStorageActor());

	// Now that V0 was flushed and packages are saved cleanly, HandlePackageSaved marks UI Saved cleanly.
	Storage->GetPackage()->SetDirtyFlag(false);
	World->PersistentLevel->GetPackage()->SetDirtyFlag(false);
	{
		FObjectSaveContextData SaveData;
		SaveData.bSaveSucceeded = true;
		FObjectPostSaveContext PostSaveContext(SaveData);
		UPackage::PackageSavedWithContextEvent.Broadcast(FString(), Storage->GetPackage(), PostSaveContext);
	}
	TestFalse(TEXT("Clean PackageSaved clears IsDirty once V0 has been flushed"), Mode.IsDirty());
	TestEqual(TEXT("SavedDocument holds V0 (1 triangle)"), Mode.SavedDocument->WorkingData.TriangleLayerIds.Num(), 1);

	// Part B: PreBeginPIE after Edit -> Apply -> Discard -> Undo Discard -> Undo Edit flushes V0 to StorageActor.
	{
		const FScopedTransaction EditPIETx(NSLOCTEXT("Batch4Test", "UndoDiscardEditPIE", "Edit V1 Before PIE"));
		Mode.Settings->Modify();
		AddBatch4FlatTriangle(Mode.Settings->WorkingData, Layer0Id, 600.0, 0.0, 100.0);
		Mode.Settings->NotifyLayerDataChanged();
	}
	TestTrue(TEXT("Apply writes V1 before PIE Discard test"), Mode.ApplyWorkingDataToLevel());
	TestTrue(TEXT("Discard reverts StorageActor to V0 before PIE Undo test"), Mode.DiscardWorkingData());
	// Also test the strictest case: clean Save after Discard clears PendingSaveActor (so IsDirty() becomes false),
	// then Undo Discard + Undo Edit leaves StorageActor holding V1 with !IsDirty() while NeedsFlushToStorageActor() == true!
	Mode.CaptureSavedDocument();
	TestTrue(TEXT("Undo Discard for PIE test succeeds"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undo Edit for PIE test succeeds"), GEditor->UndoTransaction());
	// Cycle 11: StorageActor holding stale V1 != SavedDocument V0 now counts as pending save, so the mode
	// reports dirty (Apply/Save enabled) instead of silently hiding the unsaved divergence.
	TestTrue(TEXT("IsDirty is true after Save-then-Undo-Discard-then-Undo-Edit (stale StorageActor diverges from saved doc)"), Mode.IsDirty());
	TestEqual(TEXT("Settings holds reverted V0 (1 triangle) before PIE"),
		Mode.Settings->WorkingData.TriangleLayerIds.Num(), 1);
	TestEqual(TEXT("StorageActor still holds stale V1 (2 triangles) before PreBeginPIE"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), 2);
	TestTrue(TEXT("NeedsFlushToStorageActor is true before PreBeginPIE"),
		Mode.NeedsFlushToStorageActor());

	Mode.HandlePreBeginPIE(/*bIsSimulating=*/false);

	TestEqual(TEXT("PreBeginPIE flushed reverted V0 (1 triangle, NOT stale V1) into StorageActor"),
		Storage->GetAuthoringData().TriangleLayerIds.Num(), 1);
	TestTrue(TEXT("StorageActor vertices match reverted V0 for PIE"),
		Storage->GetAuthoringData().Vertices == V0Data.Vertices);
	TestFalse(TEXT("NeedsFlushToStorageActor cleared after PreBeginPIE flush"), Mode.NeedsFlushToStorageActor());

	Mode.Toolkit.Reset();
	Mode.Exit();
	bExited = true;
	TestFalse(TEXT("Exit resets LastAppliedActor"), Mode.LastAppliedActor.IsValid());
	TestEqual(TEXT("Exit resets LastAppliedActorRevision"), Mode.LastAppliedActorRevision, uint64(0));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
