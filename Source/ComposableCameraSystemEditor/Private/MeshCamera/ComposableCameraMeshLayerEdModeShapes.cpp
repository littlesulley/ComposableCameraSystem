// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"

#include "ComposableCameraSystemEditorModule.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "HitProxies.h"
#include "LevelUtils.h"
#include "MeshCamera/ComposableCameraMeshLayerModeToolkit.h"
#include "Misc/MessageDialog.h"
#include "PrimitiveDrawingUtils.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Toolkits/ToolkitManager.h"
#include "UObject/UnrealType.h"
#include "Utilities/ComposableCameraMeshLayerTool.h"

#define LOCTEXT_NAMESPACE "ComposableCameraMeshLayerEdMode"

#if WITH_DEV_AUTOMATION_TESTS
namespace UE::ComposableCamera::MeshEditor
{
	bool IsShapeTaskSnapshotForTesting(const FComposableCameraMeshShapeCreationTask* Task, const FGuid& Revision)
	{
		return Task && Task->Future.IsValid() && Task->Future.IsReady() && Task->BaseRevision == Revision;
	}
}
#endif

void FComposableCameraMeshLayerEdMode::BeginShape()
{
	if (!CanMutateWorkingDocument() || !Settings || !bHasHoverHit || !Settings->GetActiveLayerId().IsValid()) { return; }
	ShapeStartHit = HoverHit;
	ShapeLayerId = Settings->GetActiveLayerId();
	const FVector LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
	ShapeStart = UE::ComposableCamera::MeshEditor::SnapShapePoint(FVector2D(LocalHit.X, LocalHit.Y), Settings->ShapeGridSize);
	ShapeEnd = ShapeStart;
	ShapeMinLocalZ = LocalHit.Z;
	ShapeMaxLocalZ = LocalHit.Z;
	ShapeFeedback = FText::GetEmpty();
	ShapePoints.Reset();
	if (Settings->Tool == EComposableCameraMeshDrawTool::Polygon) { ShapePoints.Add(ShapeStart); }
	bDrawingShape = true;
	bShapeHasValidFloorEndpoint = false;
	UpdateShapePreview();
}

void FComposableCameraMeshLayerEdMode::UpdateShapePreview()
{
	if (!Settings || !bDrawingShape) { return; }
	double HoverLocalZ = ShapeMaxLocalZ;
	if (bHasHoverHit)
	{
		const FVector LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
		HoverLocalZ = LocalHit.Z;
		ShapeEnd = UE::ComposableCamera::MeshEditor::SnapShapePoint(FVector2D(LocalHit.X, LocalHit.Y), Settings->ShapeGridSize);
		bShapeHasValidFloorEndpoint = !ShapeEnd.Equals(ShapeStart, UE_DOUBLE_KINDA_SMALL_NUMBER);
	}
	switch (Settings->Tool)
	{
	case EComposableCameraMeshDrawTool::Rectangle:
		UE::ComposableCamera::MeshEditor::BuildRectangleOutline(ShapeStart, ShapeEnd, ShapePreview);
		ShapeMeasurement = FText::Format(LOCTEXT("RectangleSize", "Width: {0} cm  Height: {1} cm"),
			FText::AsNumber(FMath::Abs(ShapeEnd.X - ShapeStart.X)), FText::AsNumber(FMath::Abs(ShapeEnd.Y - ShapeStart.Y)));
		break;
	case EComposableCameraMeshDrawTool::Circle:
	{
		double Radius = (ShapeEnd - ShapeStart).Size();
		if (Settings->ShapeGridSize > 0.0) { Radius = FMath::GridSnap(Radius, Settings->ShapeGridSize); }
		UE::ComposableCamera::MeshEditor::BuildCircleOutline(ShapeStart, Radius, Settings->CircleSegments, ShapePreview);
		ShapeMeasurement = FText::Format(LOCTEXT("CircleSize", "Radius: {0} cm"), FText::AsNumber(Radius));
		break;
	}
	case EComposableCameraMeshDrawTool::Polygon:
		ShapePreview = ShapePoints;
		if (bHasHoverHit && !ShapeEnd.Equals(ShapePoints.Last(), 0.001)) { ShapePreview.Add(ShapeEnd); }
		ShapeMeasurement = FText::Format(LOCTEXT("PolygonSize", "Vertices: {0}"), FText::AsNumber(ShapePoints.Num()));
		break;
	case EComposableCameraMeshDrawTool::Brush:
	case EComposableCameraMeshDrawTool::Select:
	case EComposableCameraMeshDrawTool::Erase:
	case EComposableCameraMeshDrawTool::Probe:
		break;
	}
	const double EffectiveMinZ = bHasHoverHit ? FMath::Min(ShapeMinLocalZ, HoverLocalZ) : ShapeMinLocalZ;
	const double EffectiveMaxZ = bHasHoverHit ? FMath::Max(ShapeMaxLocalZ, HoverLocalZ) : ShapeMaxLocalZ;
	const double HalfZSpan = 0.5 * FMath::Max(0.0, EffectiveMaxZ - EffectiveMinZ);
	FComposableCameraMeshAuthoredShape Draft;
	Draft.LayerId = ShapeLayerId;
	Draft.PlaneOrigin = AnchorTransform.InverseTransformPosition(ShapeStartHit.ImpactPoint);
	Draft.PlaneOrigin.Z = 0.5 * (EffectiveMinZ + EffectiveMaxZ);
	// Keep reference plane horizontal in document space so clicking on a minor bevel/bump
	// never extrapolates a tilted plane into mid-air across large rooms or stairs.
	Draft.PlaneNormal = FVector::UpVector;
	Draft.SampleSpacing = Settings->ShapeSampleSpacing;
	Draft.ProjectionDistance = Settings->ProjectionDistance + HalfZSpan;
	Draft.MinimumFloorNormalZ = Settings->MinimumFloorNormalZ; Draft.CircleSegments = Settings->CircleSegments;
	if (Settings->Tool == EComposableCameraMeshDrawTool::Rectangle) { Draft.Type = EComposableCameraMeshShapeType::Rectangle; Draft.ControlPoints = {ShapeStart, ShapeEnd}; }
	else if (Settings->Tool == EComposableCameraMeshDrawTool::Circle) { Draft.Type = EComposableCameraMeshShapeType::Circle; Draft.ControlPoints = {ShapeStart, ShapeEnd}; }
	else { Draft.Type = EComposableCameraMeshShapeType::Polygon; Draft.ControlPoints = ShapePreview; }
	RequestLiveShapePreview(MoveTemp(Draft));
}

FVector FComposableCameraMeshLayerEdMode::GetShapePlanePosition(const FVector2D& Point) const
{
	const double LocalHeight = AnchorTransform.InverseTransformPosition(ShapeStartHit.ImpactPoint).Z;
	return AnchorTransform.TransformPosition(FVector(Point.X, Point.Y, LocalHeight));
}

bool FComposableCameraMeshLayerEdMode::CommitShape(TConstArrayView<FVector2D> Outline)
{
	if (!CanMutateWorkingDocument() || !Settings || ShapeLayerId != Settings->GetActiveLayerId()) { return false; }
	double EffectiveMinZ = ShapeMinLocalZ;
	double EffectiveMaxZ = ShapeMaxLocalZ;
	if (bHasHoverHit && Settings->Tool != EComposableCameraMeshDrawTool::Polygon)
	{
		const double EndLocalZ = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint).Z;
		EffectiveMinZ = FMath::Min(EffectiveMinZ, EndLocalZ);
		EffectiveMaxZ = FMath::Max(EffectiveMaxZ, EndLocalZ);
	}
	const double HalfZSpan = 0.5 * FMath::Max(0.0, EffectiveMaxZ - EffectiveMinZ);

	FComposableCameraMeshAuthoredShape Shape;
	Shape.ShapeId = FGuid::NewGuid();
	Shape.LayerId = ShapeLayerId;
	Shape.PlaneOrigin = AnchorTransform.InverseTransformPosition(ShapeStartHit.ImpactPoint);
	Shape.PlaneOrigin.Z = 0.5 * (EffectiveMinZ + EffectiveMaxZ);
	Shape.PlaneNormal = FVector::UpVector;
	Shape.SampleSpacing = Settings->ShapeSampleSpacing;
	Shape.ProjectionDistance = Settings->ProjectionDistance + HalfZSpan;
	Shape.MinimumFloorNormalZ = Settings->MinimumFloorNormalZ;
	Shape.CircleSegments = Settings->CircleSegments;
	switch (Settings->Tool)
	{
	case EComposableCameraMeshDrawTool::Rectangle:
		Shape.Type = EComposableCameraMeshShapeType::Rectangle;
		Shape.ControlPoints = {ShapeStart, ShapeEnd};
		break;
	case EComposableCameraMeshDrawTool::Circle:
	{
		Shape.Type = EComposableCameraMeshShapeType::Circle;
		const double Radius = Settings->ShapeGridSize > 0.0 ? FMath::GridSnap((ShapeEnd - ShapeStart).Size(), Settings->ShapeGridSize) : (ShapeEnd - ShapeStart).Size();
		Shape.ControlPoints = {ShapeStart, ShapeStart + (ShapeEnd - ShapeStart).GetSafeNormal() * Radius};
		break;
	}
	case EComposableCameraMeshDrawTool::Polygon:
		Shape.Type = EComposableCameraMeshShapeType::Polygon;
		Shape.ControlPoints.Append(Outline.GetData(), Outline.Num());
		break;
	default:
		return false;
	}
	if (!QueueShapeCreation(MoveTemp(Shape), GetSafeWorld())) { return false; }
	ResetInteraction();
	return true;
}

bool FComposableCameraMeshLayerEdMode::QueueShapeCreation(FComposableCameraMeshAuthoredShape Shape, UWorld* World)
{
	using namespace UE::ComposableCamera::MeshEditor;
	if (!CanMutateWorkingDocument() || !Settings) { return false; }
	const int32 OwningLayerIndex = Settings->Layers.IndexOfByPredicate(
		[&](const auto& Item) { return Item.LayerId == Shape.LayerId; });
	if (OwningLayerIndex == INDEX_NONE) { return false; }
	if (Shape.ShapeId.IsValid())
	{
		const auto* Existing = Settings->WorkingData.Shapes.FindByPredicate([&](const auto& Item) { return Item.ShapeId == Shape.ShapeId; });
		// Selecting without changing a Shape must not project, rewrite source or
		// create Undo work. An older accepted replacement remains queued unchanged.
		if (Existing && FComposableCameraMeshAuthoredShape::StaticStruct()->CompareScriptStruct(Existing, &Shape, 0)) { return true; }
	}
	auto Task = MakeUnique<FComposableCameraMeshShapeCreationTask>();
	TArray<FVector2D> Outline;
	BuildShapeOutline(Shape, Outline);
	const double LocalErrorTolerance = 1.0 / FMath::Max(AnchorTransform.GetScale3D().GetAbsMax(), UE_DOUBLE_SMALL_NUMBER);
	const EShapeBuildResult Started = Task->Build.Begin(Outline, Shape.SampleSpacing, Shape.LayerId, 16384, LocalErrorTolerance);
	if (Started != EShapeBuildResult::Success)
	{
		ShapeFeedback = Started == EShapeBuildResult::TooComplex
			? LOCTEXT("ShapeTooDense", "Surface is too complex. Draw a smaller region or increase Shape Sample Spacing.")
			: LOCTEXT("InvalidShape", "Shape needs a nonzero area and a simple outline without crossing edges.");
		return false;
	}
	if (Shape.ShapeId.IsValid())
	{
		for (int32 Index = PendingShapes.Num() - 1; Index >= 0; --Index)
		{ if (PendingShapes[Index]->Shape.ShapeId == Shape.ShapeId) { RetirePendingShape(Index); } }
	}
	Task->Shape = MoveTemp(Shape); Task->World = World;
	Task->Preview.LayerIndex = OwningLayerIndex;
	FLinearColor Color = Settings->Layers[OwningLayerIndex].DebugColor; Color.A = 0.2f;
	Task->Preview.Color = Color.ToFColor(true);
	for (const FVector2D& Point : Task->Build.GetOutline()) { Task->Preview.LocalVertices.Add(ShapePlanePosition(Task->Shape, Point)); }
	const auto Indices = Task->Build.GetOutlineIndices();
	Task->Preview.Indices.Append(Indices.GetData(), Indices.Num());
	PendingShapes.Add(MoveTemp(Task));
	MarkTargetPackageDirtyForPendingEdits();
	ShapeFeedback = FText::GetEmpty();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
	return true;
}

const UE::ComposableCamera::MeshEditor::FResolvedSurfaceLayerMesh& FComposableCameraMeshLayerEdMode::GetPendingShapePreview(int32 Index) const
{
	return PendingShapes[Index]->Preview;
}

void FComposableCameraMeshLayerEdMode::RetirePendingShape(int32 Index, bool bCleanupUnusedStorageActor)
{
	auto Retired = MoveTemp(PendingShapes[Index]); PendingShapes.RemoveAt(Index, 1, EAllowShrinking::No);
	Retired->Alive->store(false, std::memory_order_relaxed);
	UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(Retired)]() mutable { Retired.Reset(); });
	if (bCleanupUnusedStorageActor && PendingShapes.IsEmpty())
	{
		CleanupUnusedCreatedStorageActorIfClean();
	}
}

void FComposableCameraMeshLayerEdMode::CancelPendingShapes()
{
	if (PendingShapes.IsEmpty()) { return; }
	for (const auto& Task : PendingShapes) { Task->Alive->store(false, std::memory_order_relaxed); }
	UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(PendingShapes)]() mutable { Retired.Reset(); });
	if (bEditPreviewDirty && !bVisualizationDirty && Settings && TargetLevel.IsValid())
	{
		if (EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision))
		{
			bEditPreviewDirty = false;
		}
	}
	CleanupUnusedCreatedStorageActorIfClean();
}

bool FComposableCameraMeshLayerEdMode::FlushPendingShapes()
{
	if (PendingShapes.IsEmpty())
	{
		return true;
	}
	if (!Settings || !CanFlushTargetLevel())
	{
		return false;
	}
	UWorld* ModeWorld = GetSafeWorld();
	for (const auto& Task : PendingShapes)
	{
		if (!Task || !Task->World.IsValid() || (ModeWorld && Task->World.Get() != ModeWorld))
		{
			return false;
		}
	}
	ResetInteraction();
	AdvanceStrokeCoverage(true);
	int32 SafetyIterations = PendingShapes.Num() * 4 + 8;
	while (!PendingShapes.IsEmpty() && SafetyIterations-- > 0)
	{
		AdvanceShapeCreation(/*bFlush=*/true);
		if (!PendingShapes.IsEmpty() && PendingShapes[0]->Future.IsValid())
		{
			PendingShapes[0]->Future.Wait();
			AdvanceShapeCreation(/*bFlush=*/true);
		}
	}
	return PendingShapes.IsEmpty();
}

void FComposableCameraMeshLayerEdMode::AdvanceShapeCreation(bool bFlush)
{
	using namespace UE::ComposableCamera::MeshEditor;
	if (!Settings || PendingShapes.IsEmpty() || bExiting || GIsTransacting || (!bFlush && GEditor && GEditor->IsTransactionActive())) { return; }
	const bool bCanAdvance = bFlush ? (CanMutateWorkingDocument() || CanFlushTargetLevel()) : CanMutateWorkingDocument();
	if (!bCanAdvance)
	{
		CancelPendingShapes();
		return;
	}
	auto& Task = *PendingShapes[0];
	UWorld* World = Task.World.Get();
	UWorld* ModeWorld = GetSafeWorld();
	const bool bOwningLayerExists = Settings->Layers.ContainsByPredicate(
		[&](const auto& Item) { return Item.LayerId == Task.Shape.LayerId; });
	if (!World || (ModeWorld && World != ModeWorld) || !bOwningLayerExists) { CancelInteraction(); return; }
	// Source edits must finish resolving their cache before a Shape captures or
	// replaces it. Tick advances coverage independently; only explicit flush drains here.
	if (StrokeCoverage->HasPending())
	{
		if (!bFlush) { return; }
		if (HasActiveTargetLevel()) { AdvanceStrokeCoverage(true); }
	}
	if (Task.Future.IsValid())
	{
		if (bFlush && !Task.Future.IsReady()) { Task.Future.Wait(); }
		if (!Task.Future.IsReady()) { return; }
		if (!bFlush && (bDrawingShape || bEditingShape || bPainting)) { return; }
		if (Task.BaseRevision == Settings->DocumentRevision)
		{
			auto Completed = Task.Future.Consume();
			const FGuid ShapeId = Task.Shape.ShapeId;
			const bool bPartial = Task.bPartial;
			RetirePendingShape(0, /*bCleanupUnusedStorageActor=*/false);
			ApplyCreatedShape(MoveTemp(Completed.Data), MoveTemp(Completed.Visualization), ShapeId, bPartial, &Completed.Prepared, Completed.bFull, !bFlush);
			*AuthoringIndex = MoveTemp(Completed.Index);
			AuthoringIndex->SetRevision(Settings->DocumentRevision);
			return;
		}
		// An existing Shape may have been edited while coverage was computed.
		// Rebase plain geometry on the latest document instead of restoring stale
		// source, dropping the new region, or repeating collision projection.
		AsyncMeshLayerEdit([Retired = MoveTemp(Task.Future)]() mutable { Retired = TFuture<FComposableCameraMeshShapeCreationResult>(); });
	}
	const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerShape), true);
	if (AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get()) { QueryParams.AddIgnoredActor(Actor); }
	const bool bFinished = Task.Build.AdvanceWithNormals([this, World, Up, &QueryParams, &Task](const FVector2D& Point, FVector& LocalPosition, FVector& LocalNormal)
	{
		const FVector Desired = AnchorTransform.TransformPosition(ShapePlanePosition(Task.Shape, Point));
		FHitResult Hit;
		if (!TraceLayerSurface(*World, Task.Shape.LayerId, Desired + Up * Task.Shape.ProjectionDistance,
			Desired - Up * Task.Shape.ProjectionDistance, QueryParams, Hit)
			|| FVector::DotProduct(Hit.ImpactNormal, Up) < Task.Shape.MinimumFloorNormalZ) { return false; }
		LocalPosition = AnchorTransform.InverseTransformPosition(Hit.ImpactPoint);
		LocalNormal = (AnchorTransform.InverseTransformVectorNoScale(Hit.ImpactNormal) * AnchorTransform.GetScale3D()).GetSafeNormal();
		return true;
	}, bFlush ? MAX_int32 : 4096, bFlush ? 0.0 : 0.008);
	if (!bFinished) { return; }
	const EShapeBuildResult Result = Task.Build.GetResult();
	if (Result != EShapeBuildResult::Success && Result != EShapeBuildResult::PartialSurface)
	{
		RetirePendingShape(0);
		if (PendingShapes.IsEmpty() && bEditPreviewDirty && !bVisualizationDirty && Settings && TargetLevel.IsValid())
		{
			if (EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision))
			{
				bEditPreviewDirty = false;
			}
		}
		ShapeFeedback = Result == EShapeBuildResult::NoSurface
			? LOCTEXT("ShapeNoFloor", "No compatible floor found inside this shape.")
			: Result == EShapeBuildResult::TooComplex
				? LOCTEXT("ShapeTooDense", "Surface is too complex. Draw a smaller region or increase Shape Sample Spacing.")
				: LOCTEXT("InvalidShape", "Shape needs a nonzero area and a simple outline without crossing edges.");
		if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
		return;
	}
	Task.bPartial = Result == EShapeBuildResult::PartialSurface;
	if (Task.Geometry.Indices.IsEmpty()) { Task.Geometry = Task.Build.TakeData(); }
	Task.BaseRevision = Settings->DocumentRevision;
	const FGuid BaseRevision = Task.BaseRevision;
	FComposableCameraMeshSurfaceAuthoringData Source = Settings->WorkingData;
	const bool bRebuild = bVisualizationDirty || StrokeCoverage->HasPending();
	const auto Checkpoint = (!bRebuild && EditingCheckpoint && EditingCheckpoint->Revision == BaseRevision)
		? EditingCheckpoint
		: TSharedPtr<const FEditPreviewCheckpoint, ESPMode::ThreadSafe>();
	FResolvedSurfaceVisualization Cached;
	if (!bRebuild && !Checkpoint) { Cached = GetVisualization(); }
	// Only GUID/enabled/priority fields are needed for coverage. No UObject references go
	// to the worker, and all collision queries above stay on the editor thread.
	TArray<FComposableCameraMeshLayerDefinition> Layers;
	for (const auto& Layer : Settings->Layers)
	{
		auto& Snapshot = Layers.AddDefaulted_GetRef();
		Snapshot.LayerId = Layer.LayerId;
		Snapshot.bEnabled = Layer.bEnabled;
		Snapshot.Priority = Layer.Priority;
	}
	Task.Future = UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit(
		[Source = MoveTemp(Source), Cached = MoveTemp(Cached), Layers = MoveTemp(Layers),
			Shape = Task.Shape, Geometry = Task.Geometry, Alive = Task.Alive, bRebuild, Checkpoint, BaseRevision]() mutable
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_ShapeCommitWorker);
		FComposableCameraMeshShapeCreationResult Completed;
		if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
		if (!bRebuild && Checkpoint && Checkpoint->Revision == BaseRevision) { Cached = Checkpoint->Visualization; }
		FBox2D NewBounds(ForceInit), OldBounds(ForceInit);
		for (const FVector3f& Point : Geometry.Vertices) { NewBounds += FVector2D(Point.X, Point.Y); }
		// Replacement uses the same resumable projection/worker path as creation.
		bool bHadExistingTriangles = false;
		if (Shape.ShapeId.IsValid() && !Source.TriangleShapeIds.IsEmpty())
		{
			for (int32 Triangle = 0; Triangle < Source.TriangleShapeIds.Num(); ++Triangle)
			{
				if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
				if (Source.TriangleShapeIds[Triangle] == Shape.ShapeId)
				{
					bHadExistingTriangles = true;
					for (int32 Corner = 0; Corner < 3; ++Corner)
					{
						const auto& Point = Source.Vertices[Source.Indices[Triangle * 3 + Corner]];
						OldBounds += FVector2D(Point.X, Point.Y);
					}
				}
			}
		}
		if (bHadExistingTriangles)
		{
			RemoveShapeGeometry(Source, Shape.ShapeId);
		}
		Source.Shapes.RemoveAll([&](const auto& Item) { return Item.ShapeId == Shape.ShapeId; });
		if (!ReplayAndPruneShapeErasures(Shape, Geometry, &Alive.Get())) { return Completed; }
		const bool bCanAppendIndex = !bRebuild && !bHadExistingTriangles
			&& Checkpoint && Checkpoint->Revision == BaseRevision
			&& Checkpoint->Index.IsCurrent(Source, BaseRevision);
		const int32 FirstAddedTriangle = Source.TriangleLayerIds.Num();
		AppendShapeGeometry(Source, Geometry, Shape.ShapeId); Source.Shapes.Add(MoveTemp(Shape));
		if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
		if (bCanAppendIndex)
		{
			Completed.Index = Checkpoint->Index;
			Completed.Index.Append(Source, FirstAddedTriangle);
		}
		else
		{
			Completed.Index.Build(Source);
		}
		const FBox2D ProjectedBounds = Completed.Index.GetProjectedBounds(Layers);
		TArray<FBox2D, TInlineAllocator<2>> Regions;
		if (OldBounds.bIsValid) { Regions.Add(OldBounds); }
		if (NewBounds.bIsValid) { Regions.Add(NewBounds); }
		Completed.bFull = bRebuild || !Cached.LocalBounds.bIsValid || !ProjectedBounds.bIsValid || Regions.IsEmpty()
			|| GetAuthoringVisualizationCellSize(ProjectedBounds) > Cached.CellSize * 1.25;
		// Full regrids retain the original global policy. Stable-grid moves rebuild
		// only their old/new footprints, never the potentially enormous empty gap.
		const int32 Updates = Completed.bFull ? 1 : Regions.Num();
		const int32 AppendFrom = (!bHadExistingTriangles && !Completed.bFull) ? FirstAddedTriangle : INDEX_NONE;
		for (int32 RegionIndex = 0; RegionIndex < Updates; ++RegionIndex)
		{
			if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
			FAuthoringVisualizationUpdate Update;
			Update.Begin(Source, Layers, Cached, Completed.bFull ? nullptr : &Regions[RegionIndex], &Completed.Index,
				AppendFrom, &ProjectedBounds);
			while (!Update.Advance(Source, Layers, Cached, 256))
			{
				if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
			}
		}
		if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
		if (Completed.bFull) { Completed.Prepared = PrepareEditPreview(Cached, Layers, &Alive.Get(), nullptr, true); }
		else
		{
			TSet<FIntPoint> SeenTiles; TArray<FIntPoint> Tiles;
			const double TileSize = Cached.CellSize * EditPreviewTileCells;
			for (const FBox2D& Region : Regions)
			{
				const FIntPoint Min(FMath::FloorToInt(Region.Min.X / TileSize), FMath::FloorToInt(Region.Min.Y / TileSize));
				const FIntPoint Max(FMath::FloorToInt(Region.Max.X / TileSize), FMath::FloorToInt(Region.Max.Y / TileSize));
				for (int32 Y = Min.Y; Y <= Max.Y; ++Y) { for (int32 X = Min.X; X <= Max.X; ++X)
				{
					if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
					const FIntPoint Tile(X, Y);
					if (!SeenTiles.Contains(Tile)) { SeenTiles.Add(Tile); Tiles.Add(Tile); }
				} }
			}
			Completed.Prepared = PrepareEditPreviewTiles(Cached, Layers, Tiles, Regions.Last().GetCenter(), &Alive.Get());
		}
		if (!Alive->load(std::memory_order_relaxed)) { return Completed; }
		Completed.Data = MoveTemp(Source); Completed.Visualization = MoveTemp(Cached);
		return Completed;
	});
}

void FComposableCameraMeshLayerEdMode::ApplyCreatedShape(FComposableCameraMeshSurfaceAuthoringData Data,
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization Resolved, const FGuid& ShapeId, bool bPartial,
	UE::ComposableCamera::MeshEditor::FPreparedEditPreview* Prepared, bool bFull, bool bTransact)
{
	const bool bCanApply = bTransact ? CanMutateWorkingDocument() : (CanMutateWorkingDocument() || CanFlushTargetLevel());
	if (!bCanApply || !Settings) { return; }
	RememberPreview();
	const FScopedTransaction Transaction(LOCTEXT("EditShapeTransaction", "Edit Mesh Camera Shape"), bTransact);
	if (bTransact) { Settings->Modify(); }
	Settings->WorkingData = MoveTemp(Data);
	CancelDocumentBuild();
	StrokeCoverage->Cancel();
	bHistoricalPreview = false;
	AuthoringIndex->Reset();
	Settings->TouchDocument(); SelectedShapeId = ShapeId;
	RetireEditingCheckpoint(); Visualization = MoveTemp(Resolved); SyncCachedCoverageLayers(); bVisualizationDirty = false;
	const bool bWasEditPreviewDirty = bEditPreviewDirty;
	if (Prepared && HasActiveTargetLevel())
	{
		const bool bQueued = EditPreview->QueuePreparedRegion(*TargetLevel.Get(), MoveTemp(*Prepared), bFull);
		bEditPreviewDirty = bFull ? !bQueued : (bWasEditPreviewDirty || !bQueued);
		EditPreview->AdvanceQueuedUpdates(*TargetLevel.Get(), AnchorTransform, Settings->Layers, 0.008);
		// A small publication can finish here, leaving no later preview Tick to
		// advance its identity. RememberPreview still waits for queued work and this transaction.
		if (!bEditPreviewDirty) { PreviewRevision = Settings->DocumentRevision; }
		else { PreviewRevision.Invalidate(); }
	}
	else
	{
		bEditPreviewDirty = true;
		PreviewRevision.Invalidate();
	}
	bDirty = Settings->DocumentRevision != SavedRevision;
	if (bDirty)
	{
		MarkTargetPackageDirtyForPendingEdits();
	}
	ShapeFeedback = bPartial ? LOCTEXT("ShapePartialFloor", "Shape updated. Samples without compatible floor were omitted.") : FText::GetEmpty();
	RebuildShapeOverlays(); RefreshSelectionEditor();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(Settings && Settings->Tool == EComposableCameraMeshDrawTool::Select); }
}

bool FComposableCameraMeshLayerEdMode::CommitEditedShape(FComposableCameraMeshAuthoredShape Shape, bool bTransact)
{
	UWorld* World = GetSafeWorld();
	if (!World || !Settings || Shape.LayerId != Settings->GetActiveLayerId()) { return false; }
	const FComposableCameraMeshAuthoredShape* Previous = Settings->WorkingData.Shapes.FindByPredicate(
		[&Shape](const auto& Item) { return Item.ShapeId == Shape.ShapeId; });
	if (Previous && Previous->ControlPoints == Shape.ControlPoints) { return true; }
	const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerShape), true);
	if (AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get()) { QueryParams.AddIgnoredActor(Actor); }
	FComposableCameraMeshSurfaceAuthoringData ShapeData;
	using namespace UE::ComposableCamera::MeshEditor;
	TArray<FVector2D> Outline;
	BuildShapeOutline(Shape, Outline);
	const EShapeBuildResult Result = BuildProjectedShapeWithNormals(Outline, Shape.SampleSpacing, Shape.LayerId,
		[this, World, Up, &QueryParams, &Shape](const FVector2D& Point, FVector& LocalPosition, FVector& LocalNormal)
		{
			const FVector Desired = AnchorTransform.TransformPosition(ShapePlanePosition(Shape, Point));
			FHitResult Hit;
			if (!TraceLayerSurface(*World, Shape.LayerId, Desired + Up * Shape.ProjectionDistance,
				Desired - Up * Shape.ProjectionDistance, QueryParams, Hit)
				|| FVector::DotProduct(Hit.ImpactNormal, Up) < Shape.MinimumFloorNormalZ) { return false; }
			LocalPosition = AnchorTransform.InverseTransformPosition(Hit.ImpactPoint);
			LocalNormal = (AnchorTransform.InverseTransformVectorNoScale(Hit.ImpactNormal) * AnchorTransform.GetScale3D()).GetSafeNormal();
			return true;
		}, ShapeData, 16384, 1.0 / FMath::Max(AnchorTransform.GetScale3D().GetAbsMax(), UE_DOUBLE_SMALL_NUMBER));
	switch (Result)
	{
	case EShapeBuildResult::InvalidOutline:
		ShapeFeedback = LOCTEXT("InvalidShape", "Shape needs a nonzero area and a simple outline without crossing edges.");
		return false;
	case EShapeBuildResult::TooComplex:
		ShapeFeedback = LOCTEXT("ShapeTooDense", "Surface is too complex. Draw a smaller region or increase Shape Sample Spacing.");
		return false;
	case EShapeBuildResult::NoSurface:
		ShapeFeedback = LOCTEXT("ShapeNoFloor", "No compatible floor found inside this shape.");
		return false;
	case EShapeBuildResult::PartialSurface:
		ShapeFeedback = LOCTEXT("ShapePartialFloor", "Shape updated. Samples without compatible floor were omitted.");
		break;
	case EShapeBuildResult::Success:
		ShapeFeedback = FText::GetEmpty();
		break;
	}
	ApplyShapeGeometry(MoveTemp(Shape), MoveTemp(ShapeData), bTransact);
	return true;
}

void FComposableCameraMeshLayerEdMode::ApplyShapeGeometry(FComposableCameraMeshAuthoredShape Shape,
	FComposableCameraMeshSurfaceAuthoringData ShapeData, bool bTransact)
{
	using namespace UE::ComposableCamera::MeshEditor;
	RememberPreview();
	ReplayAndPruneShapeErasures(Shape, ShapeData);
	const FScopedTransaction Transaction(LOCTEXT("EditShapeTransaction", "Edit Mesh Camera Shape"), bTransact);
	Settings->Modify();
	if (Settings->WorkingData.Shapes.ContainsByPredicate([&Shape](const auto& Item) { return Item.ShapeId == Shape.ShapeId; }))
	{
		RemoveShapeGeometry(Settings->WorkingData, Shape.ShapeId);
	}
	Settings->WorkingData.Shapes.RemoveAll([&Shape](const auto& Item) { return Item.ShapeId == Shape.ShapeId; });
	AppendShapeGeometry(Settings->WorkingData, ShapeData, Shape.ShapeId);
	SelectedShapeId = Shape.ShapeId;
	Settings->WorkingData.Shapes.Add(MoveTemp(Shape));
	Settings->TouchDocument();
	RefreshDocumentState();
	RefreshSelectionEditor();
}


bool FComposableCameraMeshLayerEdMode::HasSelectedShape() const
{
	return Settings && SelectedShapeId.IsValid() && Settings->WorkingData.Shapes.ContainsByPredicate(
		[this](const auto& Shape)
		{
			return Shape.ShapeId == SelectedShapeId && Shape.LayerId == Settings->GetActiveLayerId()
				&& (Shape.Type == EComposableCameraMeshShapeType::Polygon ? Shape.ControlPoints.Num() >= 3 : Shape.ControlPoints.Num() == 2);
		});
}

bool FComposableCameraMeshLayerEdMode::HasSelectedShapeErasures() const
{
	if (!HasSelectedShape()) { return false; }
	const auto* Found = Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Shape) { return Shape.ShapeId == SelectedShapeId; });
	return Found && !Found->Erasures.IsEmpty();
}

void FComposableCameraMeshLayerEdMode::ClearSelectedShapeErasures()
{
	if (!CanMutateWorkingDocument() || !HasSelectedShapeErasures()) { return; }
	FComposableCameraMeshAuthoredShape Shape = *Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
	Shape.Erasures.Reset();
	CancelLiveShapePreview();
	QueueShapeCreation(MoveTemp(Shape), GetSafeWorld());
}

void FComposableCameraMeshLayerEdMode::DeleteSelectedShape()
{
	if (!CanMutateWorkingDocument() || !HasSelectedShape()) { return; }
	ResetInteraction();
	for (int32 Index = PendingShapes.Num() - 1; Index >= 0; --Index)
	{ if (PendingShapes[Index]->Shape.ShapeId == SelectedShapeId) { RetirePendingShape(Index); } }
	FBox2D DirtyBounds(ForceInit);
	for (int32 Triangle = 0; Triangle < FMath::Min(Settings->WorkingData.TriangleShapeIds.Num(), Settings->WorkingData.Indices.Num() / 3); ++Triangle)
	{
		if (Settings->WorkingData.TriangleShapeIds[Triangle] != SelectedShapeId) { continue; }
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 Vertex = Settings->WorkingData.Indices[Triangle * 3 + Corner];
			if (Settings->WorkingData.Vertices.IsValidIndex(Vertex))
			{ const auto& Point = Settings->WorkingData.Vertices[Vertex]; DirtyBounds += FVector2D(Point.X, Point.Y); }
		}
	}
	const FScopedTransaction Transaction(LOCTEXT("DeleteShapeTransaction", "Delete Mesh Camera Shape"));
	Settings->Modify();
	UE::ComposableCamera::MeshEditor::RemoveShapeGeometry(Settings->WorkingData, SelectedShapeId);
	Settings->WorkingData.Shapes.RemoveAll([this](const auto& Shape) { return Shape.ShapeId == SelectedShapeId; });
	SelectedShapeId.Invalidate();
	Settings->TouchDocument();
	if (TargetLevel.IsValid() && DirtyBounds.bIsValid && Settings->WorkingData.IsConsistent())
	{
		CancelDocumentBuild(); bHistoricalPreview = false; PreviewRevision.Invalidate();
		AuthoringIndex->Build(Settings->WorkingData);
		if (!StrokeCoverage->HasPending()) { StrokeCoverage->UseCheckpoint(EditingCheckpoint); }
		StrokeCoverage->Queue(Settings->WorkingData, Settings->Layers, *AuthoringIndex, DirtyBounds, INDEX_NONE,
			GetVisualization().CellSize, bVisualizationDirty);
		bDirty = Settings->DocumentRevision != SavedRevision;
		if (bDirty)
		{
			MarkTargetPackageDirtyForPendingEdits();
		}
		RebuildShapeOverlays();
	}
	else { RefreshDocumentState(); }
	RefreshSelectionEditor();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
}


void FComposableCameraMeshLayerEdMode::RequestLiveShapePreview(FComposableCameraMeshAuthoredShape Shape)
{
	using namespace UE::ComposableCamera::MeshEditor;
	if (!CanMutateWorkingDocument() || !Settings || Shape.LayerId != Settings->GetActiveLayerId()) { return; }
	if (FComposableCameraMeshAuthoredShape::StaticStruct()->CompareScriptStruct(&LiveShape, &Shape, 0)) { return; }
	LiveShape = MoveTemp(Shape); bLiveShapeRequested = true;
	// Immediate bounded fill follows the latest input, independently of exact projection progress.
	TArray<FVector2D> Outline; BuildShapeOutline(LiveShape, Outline);
	FProjectedShapeBuild Planar;
	LiveDraftFill.LocalVertices.Reset(); LiveDraftFill.Indices.Reset();
	if (Planar.Begin(Outline, HALF_WORLD_MAX, LiveShape.LayerId, 512) == EShapeBuildResult::Success)
	{
		for (const auto& Point : Planar.GetOutline()) { LiveDraftFill.LocalVertices.Add(ShapePlanePosition(LiveShape, Point)); }
		const auto Indices = Planar.GetOutlineIndices(); LiveDraftFill.Indices.Append(Indices.GetData(), Indices.Num());
		LiveDraftFill.LayerIndex = Settings->ActiveLayerIndex;
		FLinearColor Color = Settings->Layers[Settings->ActiveLayerIndex].DebugColor; Color.A = 0.2f;
		LiveDraftFill.Color = Color.ToFColor(true);
	}
	if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
}

void FComposableCameraMeshLayerEdMode::CancelLiveShapePreview()
{
	bLiveShapeRequested = false; LiveDraftFill.LocalVertices.Reset(); LiveDraftFill.Indices.Reset();
	LiveShape = FComposableCameraMeshAuthoredShape();
	if (LiveShapeTask) { LiveShapeTask->Alive->store(false, std::memory_order_relaxed); }
	if (LiveShapeTask || LiveShapeBase)
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Task = MoveTemp(LiveShapeTask), Base = MoveTemp(LiveShapeBase)]() mutable
		{ Task.Reset(); Base.Reset(); });
	}
	if (bLiveShapeVisible && Settings && TargetLevel.IsValid())
	{
		if (IsCreatingShapes())
		{
			// Keep the live projected mesh visible at the release location while PendingShapes
			// commits the final shape, eliminating snap-back flicker on mouse release.
			bEditPreviewDirty = true;
			PreviewRevision.Invalidate();
		}
		else if (!EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision))
		{
			CancelDocumentBuild(); bVisualizationDirty = bEditPreviewDirty = true;
		}
		else
		{
			bEditPreviewDirty = false;
		}
	}
	bLiveShapeVisible = false;
	LivePublishedBounds = FBox2D(ForceInit);
}

void FComposableCameraMeshLayerEdMode::AdvanceLiveShapePreview()
{
	using namespace UE::ComposableCamera::MeshEditor;
	UWorld* World = GetSafeWorld();
	if (!Settings || !HasActiveTargetLevel() || !World || World->IsBeingCleanedUp() || GIsTransacting) { return; }
	if (LiveShapeBase && LiveShapeBase->Revision != Settings->DocumentRevision) { CancelLiveShapePreview(); return; }

	// If a newer cursor position arrived while an older task was still in its raycast phase,
	// immediately drop the obsolete raycast and project the latest cursor position instead.
	if (bLiveShapeRequested && LiveShapeTask && !LiveShapeTask->Future.IsValid())
	{
		LiveShapeTask.Reset();
	}

	if (LiveShapeTask && LiveShapeTask->Future.IsValid())
	{
		if (!LiveShapeTask->Future.IsReady()) { return; }
		auto& CompletedTask = *LiveShapeTask;
		auto Prepared = CompletedTask.Future.Consume();
		const bool bFull = !LiveShapeBase->Checkpoint;
		const bool bPublished = EditPreview->QueuePreparedRegion(*TargetLevel.Get(), MoveTemp(Prepared), bFull);
		bLiveShapeVisible |= bPublished;
		if (bPublished)
		{
			EditPreview->AdvanceQueuedUpdates(*TargetLevel.Get(), AnchorTransform, Settings->Layers, 0.006);
			LivePublishedBounds = FBox2D(ForceInit);
			TArray<FVector2D> PublishedOutline; BuildShapeOutline(CompletedTask.Shape, PublishedOutline);
			for (const auto& Point : PublishedOutline) { LivePublishedBounds += Point; }
		}
		LiveShapeTask.Reset();
		if (!bLiveShapeRequested)
		{
			LiveDraftFill.LocalVertices.Reset(); LiveDraftFill.Indices.Reset();
			return;
		}
		// Fall right through when bLiveShapeRequested is true to immediately project the latest drag position on this frame!
	}

	if (!LiveShapeTask)
	{
		if (!bLiveShapeRequested) { return; }
		// Only wait for document/stroke source coverage, never for queued GPU tile uploads.
		if (!LiveShapeBase && (bVisualizationDirty || DocumentBuild->HasPending() || StrokeCoverage->HasPending())) { return; }
		RememberPreview();
		if (!EditingCheckpoint && !bVisualizationDirty && (!Visualization.Cells.IsEmpty() || Visualization.LocalBounds.bIsValid))
		{
			if (!AuthoringIndex->IsCurrent(Settings->WorkingData, Settings->DocumentRevision)) { AuthoringIndex->Build(Settings->WorkingData, Settings->DocumentRevision); }
			auto SnapshotCheckpoint = MakeShared<FEditPreviewCheckpoint, ESPMode::ThreadSafe>();
			SnapshotCheckpoint->Revision = Settings->DocumentRevision;
			SnapshotCheckpoint->Visualization = MoveTemp(Visualization);
			Visualization.Reset();
			SnapshotCheckpoint->Index = *AuthoringIndex;
			SnapshotCheckpoint->AllocatedBytes = sizeof(FEditPreviewCheckpoint) + SnapshotCheckpoint->Index.GetAllocatedSize()
				+ SnapshotCheckpoint->Visualization.Cells.GetAllocatedSize() + SnapshotCheckpoint->Visualization.CellsByGrid.GetAllocatedSize();
			EditingCheckpoint = MoveTemp(SnapshotCheckpoint);
		}
		TArray<FVector2D> Outline; BuildShapeOutline(LiveShape, Outline);
		FBox2D OutlineBounds(ForceInit);
		for (const FVector2D& Pt : Outline) { OutlineBounds += Pt; }
		// Projection limits triangles, not the number of cells under them. Once a
		// growing footprint outgrows the checkpoint grid, use the full adaptive
		// preview for the rest of this drag. A distant small move stays regional.
		const bool bRegrid = EditingCheckpoint
			&& GetAuthoringVisualizationCellSize(OutlineBounds) > EditingCheckpoint->Visualization.CellSize * 1.25;
		if (!LiveShapeBase || (bRegrid && LiveShapeBase->Checkpoint))
		{
			auto Base = MakeShared<FComposableCameraMeshLiveShapeBase, ESPMode::ThreadSafe>();
			Base->Revision = Settings->DocumentRevision;
			if (!bRegrid) { Base->Checkpoint = EditingCheckpoint; }
			const bool bExistingShape = LiveShape.ShapeId.IsValid()
				&& Settings->WorkingData.Shapes.ContainsByPredicate([&](const auto& Item) { return Item.ShapeId == LiveShape.ShapeId; });
			Base->bAppendOnlyNewShape = !bExistingShape
				&& Base->Checkpoint.IsValid()
				&& Base->Checkpoint->Visualization.LocalBounds.bIsValid;
			if (!Base->bAppendOnlyNewShape)
			{
				// Only copy whole document source when editing an existing Shape or lacking a valid checkpoint.
				Base->Source.Vertices = Settings->WorkingData.Vertices; Base->Source.Indices = Settings->WorkingData.Indices;
				Base->Source.TriangleLayerIds = Settings->WorkingData.TriangleLayerIds;
				Base->Source.TriangleShapeIds = Settings->WorkingData.TriangleShapeIds; Base->Source.Shapes = Settings->WorkingData.Shapes;
			}
			LiveShapeBase = MoveTemp(Base);
		}
		LiveShapeTask = MakeUnique<FComposableCameraMeshLiveShapeTask>(); LiveShapeTask->Shape = LiveShape;
		const double MaxDim = OutlineBounds.bIsValid ? OutlineBounds.GetSize().GetMax() : 0.0;
		const double BaseErrorTol = 1.0 / FMath::Max(AnchorTransform.GetScale3D().GetAbsMax(), UE_DOUBLE_SMALL_NUMBER);
		const double LiveSampleSpacing = MaxDim > 1200.0
			? FMath::Max(LiveShapeTask->Shape.SampleSpacing, MaxDim / 16.0)
			: LiveShapeTask->Shape.SampleSpacing;
		const double LiveErrorTol = MaxDim > 1200.0 ? FMath::Max(BaseErrorTol, 2.5 * BaseErrorTol) : BaseErrorTol;
		if (LiveShapeTask->Projection.Begin(Outline, LiveSampleSpacing, LiveShapeTask->Shape.LayerId,
			4096, LiveErrorTol) != EShapeBuildResult::Success)
		{ LiveShapeTask.Reset(); bLiveShapeRequested = false; return; }
		bLiveShapeRequested = false;
	}
	auto& Task = *LiveShapeTask;
	const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	FCollisionQueryParams Params(SCENE_QUERY_STAT(CCSMeshLayerLiveShape), true);
	if (const auto* Storage = StorageActor.Get()) { Params.AddIgnoredActor(Storage); }
	if (!Task.Projection.AdvanceWithNormals([&](const FVector2D& Point, FVector& Local, FVector& LocalNormal)
	{
		const FVector Desired = AnchorTransform.TransformPosition(ShapePlanePosition(Task.Shape, Point)); FHitResult Hit;
		if (!TraceLayerSurface(*World, Task.Shape.LayerId, Desired + Up * Task.Shape.ProjectionDistance,
			Desired - Up * Task.Shape.ProjectionDistance, Params, Hit)
			|| FVector::DotProduct(Hit.ImpactNormal, Up) < Task.Shape.MinimumFloorNormalZ) { return false; }
		Local = AnchorTransform.InverseTransformPosition(Hit.ImpactPoint);
		LocalNormal = (AnchorTransform.InverseTransformVectorNoScale(Hit.ImpactNormal) * AnchorTransform.GetScale3D()).GetSafeNormal(); return true;
	}, 4096, 0.007)) { return; }
	if (Task.Projection.GetResult() != EShapeBuildResult::Success && Task.Projection.GetResult() != EShapeBuildResult::PartialSurface)
	{ LiveShapeTask.Reset(); return; }
	TArray<FComposableCameraMeshLayerDefinition> Layers; Layers.SetNum(Settings->Layers.Num());
	for (int32 Index = 0; Index < Layers.Num(); ++Index)
	{
		Layers[Index].LayerId = Settings->Layers[Index].LayerId;
		Layers[Index].bEnabled = Settings->Layers[Index].bEnabled;
		Layers[Index].Priority = Settings->Layers[Index].Priority;
	}
	Task.Future = AsyncMeshLayerEdit([Base = LiveShapeBase, Shape = Task.Shape, Geometry = Task.Projection.TakeData(),
		Layers = MoveTemp(Layers), Alive = Task.Alive, PreviousBounds = LivePublishedBounds]() mutable
	{
		TArray<FBox2D, TInlineAllocator<3>> Regions;
		FBox2D CurrentShapeBounds(ForceInit);
		FBox2D Bounds(ForceInit); TArray<FVector2D> Outline; BuildShapeOutline(Shape, Outline);
		for (const auto& Point : Outline) { CurrentShapeBounds += Point; }
		Bounds = CurrentShapeBounds;
		if (CurrentShapeBounds.bIsValid) { Regions.Add(CurrentShapeBounds); }
		if (PreviousBounds.bIsValid) { Regions.Add(PreviousBounds); Bounds += PreviousBounds; }
		if (!Base->bAppendOnlyNewShape)
		{
			if (const auto* Previous = Base->Source.Shapes.FindByPredicate([&](const auto& Item) { return Item.ShapeId == Shape.ShapeId; }))
			{
				FBox2D OldBounds(ForceInit); BuildShapeOutline(*Previous, Outline);
				for (const auto& Point : Outline) { OldBounds += Point; }
				if (OldBounds.bIsValid) { Regions.Add(OldBounds); Bounds += OldBounds; }
			}
		}
		ReplayAndPruneShapeErasures(Shape, Geometry, &Alive.Get());
		if (!Alive->load(std::memory_order_relaxed)) { return FPreparedEditPreview(); }
		FResolvedSurfaceVisualization Cache;
		FComposableCameraMeshSurfaceAuthoringData Candidates;
		if (Base->Checkpoint)
		{
			const auto& Original = Base->Checkpoint->Visualization;
			Cache.CellSize = Original.CellSize; Cache.LocalBounds = Original.LocalBounds;
			const double TileSize = Cache.CellSize * 32.0;
			TSet<FIntPoint> Tiles;
			for (const auto& Region : Regions)
			{
				const FIntPoint Min(FMath::FloorToInt(Region.Min.X / TileSize), FMath::FloorToInt(Region.Min.Y / TileSize));
				const FIntPoint Max(FMath::FloorToInt(Region.Max.X / TileSize), FMath::FloorToInt(Region.Max.Y / TileSize));
				for (int32 Y = Min.Y; Y <= Max.Y; ++Y) { for (int32 X = Min.X; X <= Max.X; ++X) { Tiles.Add(FIntPoint(X, Y)); } }
			}
			for (const auto& Tile : Tiles) { for (int32 Cell = 0; Cell < 32 * 32; ++Cell)
			{
				if (!Alive->load(std::memory_order_relaxed)) { return FPreparedEditPreview(); }
				const FIntPoint Grid(Tile.X * 32 + Cell % 32, Tile.Y * 32 + Cell / 32);
				if (const auto* Indices = Original.CellsByGrid.Find(Grid))
				{ for (int32 Index : *Indices) { const int32 Added = Cache.Cells.Add(Original.Cells[Index]); Cache.CellsByGrid.FindOrAdd(Grid).Add(Added); } }
			} }
			if (Base->bAppendOnlyNewShape)
			{
				FBox2D Global = Cache.LocalBounds; Global += Bounds;
				Cache.LocalBounds = Global;
				if (CurrentShapeBounds.bIsValid && !Geometry.TriangleLayerIds.IsEmpty())
				{
					FAuthoringVisualizationUpdate Update;
					Update.Begin(Geometry, Layers, Cache, &CurrentShapeBounds, nullptr, /*AppendFrom=*/0, &Global, Cache.CellSize);
					while (Alive->load(std::memory_order_relaxed) && !Update.Advance(Geometry, Layers, Cache, 256)) {}
				}
				FPreparedEditPreview Result; Result.CellSize = Cache.CellSize; TSet<FIntPoint> PreparedTiles;
				for (const auto& Region : Regions)
				{
					auto Prepared = PrepareEditPreview(Cache, Layers, &Alive.Get(), &Region);
					for (auto& Tile : Prepared.Tiles) { if (!PreparedTiles.Contains(Tile.Tile)) { PreparedTiles.Add(Tile.Tile); Result.Tiles.Add(MoveTemp(Tile)); } }
				}
				return Result;
			}
			FMeshLayerAuthoringIndex RebuiltIndex;
			const FMeshLayerAuthoringIndex* Index = &Base->Checkpoint->Index;
			if (!Index->IsCurrent(Base->Source, Base->Revision)) { RebuiltIndex.Build(Base->Source, Base->Revision); Index = &RebuiltIndex; }
			TSet<int32> UniqueTriangles; TArray<int32> Triangles;
			for (const auto& Region : Regions)
			{
				// Resolver replaces whole dirty cells, so every competing neighbor in those cells is required.
				const FBox2D WholeCells(
					FVector2D(FMath::FloorToDouble(Region.Min.X / Cache.CellSize), FMath::FloorToDouble(Region.Min.Y / Cache.CellSize)) * Cache.CellSize,
					FVector2D(FMath::FloorToDouble(Region.Max.X / Cache.CellSize) + 1, FMath::FloorToDouble(Region.Max.Y / Cache.CellSize) + 1) * Cache.CellSize);
				Index->FindVisualizationCandidates(WholeCells, Layers, Triangles);
				for (int32 Triangle : Triangles) { UniqueTriangles.Add(Triangle); }
			}
			Triangles = UniqueTriangles.Array(); Triangles.Sort();
			for (int32 Triangle : Triangles)
			{
				if (!Alive->load(std::memory_order_relaxed)) { return FPreparedEditPreview(); }
				if (Shape.ShapeId.IsValid() && Base->Source.TriangleShapeIds.IsValidIndex(Triangle)
					&& Base->Source.TriangleShapeIds[Triangle] == Shape.ShapeId) { continue; }
				const int32 First = Candidates.Vertices.Num();
				for (int32 Corner = 0; Corner < 3; ++Corner)
				{ Candidates.Vertices.Add(Base->Source.Vertices[Base->Source.Indices[Triangle * 3 + Corner]]); Candidates.Indices.Add(First + Corner); }
				Candidates.TriangleLayerIds.Add(Base->Source.TriangleLayerIds[Triangle]);
			}
		}
		else { Candidates = Base->Source; if (Shape.ShapeId.IsValid()) { RemoveShapeGeometry(Candidates, Shape.ShapeId); } }
		AppendShapeGeometry(Candidates, Geometry, Shape.ShapeId);
		if (Base->Checkpoint)
		{
			FBox2D Global = Cache.LocalBounds; Global += Bounds;
			// This is a sparse regional scratch cache, including an empty saved document.
			// Never reserve every cell of the gap between disjoint preview footprints.
			Cache.LocalBounds = Global;
			for (const auto& Region : Regions)
			{
				FAuthoringVisualizationUpdate Update; Update.Begin(Candidates, Layers, Cache, &Region, nullptr, INDEX_NONE, &Global, Cache.CellSize);
				while (Alive->load(std::memory_order_relaxed) && !Update.Advance(Candidates, Layers, Cache, 256)) {}
			}
			FPreparedEditPreview Result; Result.CellSize = Cache.CellSize; TSet<FIntPoint> PreparedTiles;
			for (const auto& Region : Regions)
			{
				auto Prepared = PrepareEditPreview(Cache, Layers, &Alive.Get(), &Region);
				for (auto& Tile : Prepared.Tiles) { if (!PreparedTiles.Contains(Tile.Tile)) { PreparedTiles.Add(Tile.Tile); Result.Tiles.Add(MoveTemp(Tile)); } }
			}
			return Result;
		}
		BuildAuthoringVisualization(Candidates, Layers, Cache);
		return PrepareEditPreview(Cache, Layers, &Alive.Get());
	});
}

void FComposableCameraMeshLayerEdMode::RebuildShapeOverlays()
{
	ShapeOverlays.Reset();
	if (!Settings || Settings->WorkingData.Shapes.IsEmpty()) { return; }
	const auto& Data = Settings->WorkingData;
	const FGuid ActiveLayer = Settings->GetActiveLayerId();

	TMap<FGuid, int32> VisibleLayerIndices;
	VisibleLayerIndices.Reserve(Settings->Layers.Num());
	for (int32 LayerIdx = 0; LayerIdx < Settings->Layers.Num(); ++LayerIdx)
	{
		const auto& Layer = Settings->Layers[LayerIdx];
		if (Layer.LayerId.IsValid() && (Layer.bEnabled || Layer.LayerId == ActiveLayer))
		{
			VisibleLayerIndices.Add(Layer.LayerId, LayerIdx);
		}
	}
	if (VisibleLayerIndices.IsEmpty()) { return; }

	int32 CandidateShapeCount = 0;
	for (const auto& Shape : Data.Shapes)
	{
		if (Shape.ShapeId.IsValid() && VisibleLayerIndices.Contains(Shape.LayerId))
		{
			++CandidateShapeCount;
		}
	}
	if (CandidateShapeCount == 0) { return; }

	TMap<FGuid, TArray<int32>> TrianglesByShape;
	TrianglesByShape.Reserve(CandidateShapeCount);
	const int32 TriangleCount = FMath::Min(Data.TriangleShapeIds.Num(), Data.Indices.Num() / 3);
	for (int32 Triangle = 0; Triangle < TriangleCount; ++Triangle)
	{
		if (!Data.TriangleLayerIds.IsValidIndex(Triangle) || !VisibleLayerIndices.Contains(Data.TriangleLayerIds[Triangle]))
		{
			continue;
		}
		const FGuid& OwnerShapeId = Data.TriangleShapeIds[Triangle];
		if (!OwnerShapeId.IsValid())
		{
			continue;
		}
		const int32 Offset = Triangle * 3;
		if (Data.Vertices.IsValidIndex(Data.Indices[Offset])
			&& Data.Vertices.IsValidIndex(Data.Indices[Offset + 1])
			&& Data.Vertices.IsValidIndex(Data.Indices[Offset + 2]))
		{
			TrianglesByShape.FindOrAdd(OwnerShapeId).Add(Triangle);
		}
	}
	if (TrianglesByShape.IsEmpty()) { return; }

	const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	for (const auto& Shape : Settings->WorkingData.Shapes)
	{
		const TArray<int32>* ShapeTris = TrianglesByShape.Find(Shape.ShapeId);
		const int32* LayerIdxPtr = VisibleLayerIndices.Find(Shape.LayerId);
		if (!ShapeTris || ShapeTris->IsEmpty() || !LayerIdxPtr)
		{
			continue;
		}

		FShapeOverlay& Overlay = ShapeOverlays.AddDefaulted_GetRef();
		Overlay.ShapeId = Shape.ShapeId;
		Overlay.LayerId = Shape.LayerId;
		Overlay.bActiveLayer = (Shape.LayerId == ActiveLayer);
		Overlay.LayerColor = Settings->Layers[*LayerIdxPtr].DebugColor;
		Overlay.LayerColor.A = 1.0f;

		auto ToSurfaceWorld = [&](const FVector2D& Point2D) -> FVector
		{
			const FVector LocalPos = UE::ComposableCamera::MeshEditor::SampleShapeSurfacePosition(
				Data, Shape, *ShapeTris, Point2D);
			return AnchorTransform.TransformPosition(LocalPos) + Up * 2.0;
		};

		TArray<FVector2D> Outline;
		UE::ComposableCamera::MeshEditor::BuildShapeOutline(Shape, Outline);
		Overlay.Outline.Reserve(Outline.Num());
		for (const FVector2D& Point : Outline)
		{
			Overlay.Outline.Add(ToSurfaceWorld(Point));
		}

		TArray<FVector2D, TInlineAllocator<16>> ControlPoints2D;
		for (const FVector2D& Point : Shape.ControlPoints)
		{
			ControlPoints2D.Add(Point);
		}
		Overlay.PrimaryControlCount = ControlPoints2D.Num();

		if (Shape.Type == EComposableCameraMeshShapeType::Rectangle && Shape.ControlPoints.Num() == 2)
		{
			const FVector2D& P0 = Shape.ControlPoints[0];
			const FVector2D& P1 = Shape.ControlPoints[1];
			// Indices 2..3: remaining two corners; Indices 4..7: four edge midpoints.
			ControlPoints2D.Add(FVector2D(P1.X, P0.Y));
			ControlPoints2D.Add(FVector2D(P0.X, P1.Y));
			Overlay.PrimaryControlCount = 4;
			ControlPoints2D.Add(FVector2D(0.5 * (P0.X + P1.X), P0.Y));
			ControlPoints2D.Add(FVector2D(P1.X, 0.5 * (P0.Y + P1.Y)));
			ControlPoints2D.Add(FVector2D(0.5 * (P0.X + P1.X), P1.Y));
			ControlPoints2D.Add(FVector2D(P0.X, 0.5 * (P0.Y + P1.Y)));
		}
		else if (Shape.Type == EComposableCameraMeshShapeType::Circle && Shape.ControlPoints.Num() == 2)
		{
			const FVector2D& Center = Shape.ControlPoints[0];
			const FVector2D Radial = Shape.ControlPoints[1] - Center;
			const double Radius = Radial.Size();
			const FVector2D Dir = Radius > UE_DOUBLE_SMALL_NUMBER ? (Radial / Radius) : FVector2D(1.0, 0.0);
			const FVector2D Perp(-Dir.Y, Dir.X);
			// Indices 2..4: opposite + perpendicular cardinal rim handles.
			ControlPoints2D.Add(Center - Dir * Radius);
			ControlPoints2D.Add(Center + Perp * Radius);
			ControlPoints2D.Add(Center - Perp * Radius);
			Overlay.PrimaryControlCount = ControlPoints2D.Num();
		}
		else if (Shape.Type == EComposableCameraMeshShapeType::Polygon
			&& Shape.ControlPoints.Num() >= 3
			&& Shape.ControlPoints.Num() < 256)
		{
			// Indices N..2N-1: edge midpoints (drag to insert and position a new vertex).
			const int32 N = Shape.ControlPoints.Num();
			for (int32 EdgeIdx = 0; EdgeIdx < N; ++EdgeIdx)
			{
				const FVector2D Mid = 0.5 * (Shape.ControlPoints[EdgeIdx] + Shape.ControlPoints[(EdgeIdx + 1) % N]);
				ControlPoints2D.Add(Mid);
			}
		}

		Overlay.Controls.Reserve(ControlPoints2D.Num());
		for (const FVector2D& Point : ControlPoints2D)
		{
			Overlay.Controls.Add(ToSurfaceWorld(Point));
		}
	}
}


#undef LOCTEXT_NAMESPACE
