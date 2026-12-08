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

void FComposableCameraMeshLayerEdMode::QueuePaintAtHover(FEditorViewportClient* ViewportClient)
{
	if (!bPainting || (bStrokeReleased && DeferredStrokes.IsEmpty()) || !bHasHoverHit || !Settings || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)) { return; }
	FDeferredStroke* Deferred = DeferredStrokes.IsEmpty() ? nullptr : &DeferredStrokes.Last();
	if (Deferred && Deferred->bReleased) { return; }
	const double Spacing = Settings->BrushRadius * 0.35;
	const bool bHasLast = Deferred ? Deferred->bHasLastPosition : bHasLastPaintPosition;
	const FVector Last = Deferred ? Deferred->LastPosition : LastPaintWorldPosition;
	if (bHasLast && FVector::Distance(Last, HoverHit.ImpactPoint) < Spacing) { return; }
	// Landscape queues drag samples for Tick. Retain every old spacing-qualified
	// attempt, including Shift mode and options at that point; never overwrite the path.
	auto& Stamp = Deferred ? Deferred->Stamps.AddDefaulted_GetRef() : QueuedStamps.AddDefaulted_GetRef();
	const auto& Layer = Settings->Layers[Settings->ActiveLayerIndex];
	Stamp.LayerId = Layer.LayerId; Stamp.Channel = Layer.TraceChannel.GetValue(); Stamp.bTraceComplex = Layer.bTraceComplex;
	Stamp.Center = HoverHit.ImpactPoint; Stamp.Normal = HoverHit.ImpactNormal.GetSafeNormal();
	Stamp.Radius = Settings->BrushRadius; Stamp.ProjectionDistance = Settings->ProjectionDistance;
	Stamp.MinimumFloorNormalZ = Settings->MinimumFloorNormalZ; Stamp.Segments = FMath::Clamp(Settings->BrushSegments, 6, 32);
	Stamp.bErase = Settings->Tool == EComposableCameraMeshDrawTool::Erase || (ViewportClient && ViewportClient->IsShiftPressed());
	if (Deferred) { Deferred->LastPosition = Stamp.Center; Deferred->bHasLastPosition = true; }
	else { LastPaintWorldPosition = Stamp.Center; bHasLastPaintPosition = true; }
}

void FComposableCameraMeshLayerEdMode::AdvancePainting(int32 MaxOperations, double TimeBudgetSeconds, bool bUpdatePreview)
{
	using namespace UE::ComposableCamera::MeshEditor;
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_StrokeTick);
	if (!Settings || MaxOperations <= 0 || GIsTransacting) { return; }
	if (!TargetLevel.IsValid() || !TargetLevel->GetWorld() || TargetLevel->GetWorld()->IsBeingCleanedUp())
	{
		FinishStroke(true); return;
	}
	const double Started = FPlatformTime::Seconds();
	if (DocumentBuild->IsResident() && (TimeBudgetSeconds <= 0.0 || !bOpeningIndexInstalled))
	{ AdvanceDocumentPreview(FVector2D::ZeroVector, TimeBudgetSeconds <= 0.0); }
	AdvanceOpeningRegions();
	if (bUpdatePreview) { AdvanceStrokeCoverage(TimeBudgetSeconds <= 0.0); }
	// Publication cannot sit behind a long source/coverage queue. Give an existing
	// ready tile first access to a quarter of the shared budget. Workers own only
	// plain coverage snapshots, so later source stamps do not wait for their meshes.
	if (bUpdatePreview && EditPreview->HasQueuedUpdates())
	{
		EditPreview->AdvanceQueuedUpdates(*TargetLevel.Get(), AnchorTransform, Settings->Layers,
			TimeBudgetSeconds > 0.0 ? TimeBudgetSeconds * 0.25 : 0.0);
	}
	auto Expired = [&]() { return TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds; };
	// Zero means "unlimited" to the resumable builders. An exhausted finite budget
	// must still be passed as a positive value if setup consumed its last fraction.
	auto Remaining = [&]() { return TimeBudgetSeconds > 0.0 ? FMath::Max(1.e-9, TimeBudgetSeconds - (FPlatformTime::Seconds() - Started)) : 0.0; };
	while (StrokeTask || QueuedStampIndex < QueuedStamps.Num())
	{
		if (Expired()) { break; }
		// An empty/stale equal-count index can look current before the opening index arrives.
		// Do not mutate source until that snapshot is installed, or it could overwrite an appended index.
		if (DocumentBuild->IsResident() && !bOpeningIndexInstalled) { break; }
		if (!AuthoringIndex->IsCurrent(Settings->WorkingData) && !StrokeTask)
		{
			if (DocumentBuild->IsResident()) { break; } // Early native index will arrive without an input-thread scan.
			AuthoringIndex->Build(Settings->WorkingData);
		}
		if (!StrokeTask)
		{
			StrokeTask = MakeUnique<FComposableCameraMeshStrokeTask>();
			auto& Task = *StrokeTask; Task.Stamp = QueuedStamps[QueuedStampIndex++];
			const auto& Stamp = Task.Stamp;
			Task.TangentX = FVector::CrossProduct(FVector::UpVector, Stamp.Normal).GetSafeNormal();
			if (Task.TangentX.IsNearlyZero()) { Task.TangentX = FVector::ForwardVector; }
			Task.TangentY = FVector::CrossProduct(Stamp.Normal, Task.TangentX).GetSafeNormal();
			if (Stamp.bErase)
			{
				FComposableCameraMeshEraseStamp Cut;
				Cut.Center = AnchorTransform.InverseTransformPosition(Stamp.Center);
				auto LocalAxis = [this](const FVector& Axis)
				{
					return FVector(FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::ForwardVector)),
						FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::RightVector)),
						FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::UpVector)));
				};
				Cut.AxisX = LocalAxis(Task.TangentX); Cut.AxisY = LocalAxis(Task.TangentY); Cut.AxisZ = LocalAxis(Stamp.Normal);
				Cut.Radius = Stamp.Radius; Cut.Depth = Stamp.ProjectionDistance;
				if (!Task.Erase.Begin(Settings->WorkingData, Stamp.LayerId, Cut, true, AuthoringIndex.Get())) { StrokeTask.Reset(); continue; }
				// Begin only reads source. Empty indexed regions need no whole-document rollback copy.
				CaptureStrokeSourceBeforeErase();
				Task.Phase = FComposableCameraMeshStrokeTask::EPhase::Erase;
			}
			else
			{
				TArray<FVector2D> Outline;
				for (int32 Segment = 0; Segment < Stamp.Segments; ++Segment)
				{
					const double Angle = 2.0 * UE_DOUBLE_PI * Segment / Stamp.Segments;
					Outline.Add(FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Stamp.Radius);
				}
				const auto ProjectionStarted = Task.Projection.Begin(Outline, FMath::Clamp(Stamp.Radius * 0.5, 10.0, 100.0), Stamp.LayerId, 4096);
				if (ProjectionStarted != EShapeBuildResult::Success)
				{
					if (ProjectionStarted == EShapeBuildResult::TooComplex) { ShapeFeedback = LOCTEXT("BrushTooDense", "Surface is too complex for this stamp. Reduce Brush Radius."); }
					StrokeTask.Reset(); continue;
				}
			}
		}
		if (Expired()) { break; }
		auto& Task = *StrokeTask;
		const auto& Stamp = Task.Stamp;
		if (Task.Phase == FComposableCameraMeshStrokeTask::EPhase::Project)
		{
			TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_BrushProjection);
			UWorld* World = GetWorld();
			if (!World || World->IsBeingCleanedUp() || !TargetLevel.IsValid() || TargetLevel->GetWorld() != World)
			{
				FinishStroke(true); return;
			}
			const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
			FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerProjection), Stamp.bTraceComplex);
			QueryParams.bTraceComplex = Stamp.bTraceComplex;
			if (auto* Actor = StorageActor.Get()) { QueryParams.AddIgnoredActor(Actor); }
			if (!Task.Projection.AdvanceWithNormals([&](const FVector2D& Point, FVector& Position, FVector& Normal)
			{
				const FVector Desired = Stamp.Center + Task.TangentX * Point.X + Task.TangentY * Point.Y;
				FHitResult Hit;
				if (Stamp.Channel >= ECC_OverlapAll_Deprecated || !World->LineTraceSingleByChannel(Hit,
					Desired + Up * Stamp.ProjectionDistance, Desired - Up * Stamp.ProjectionDistance, Stamp.Channel, QueryParams)
					|| FVector::DotProduct(Hit.ImpactNormal, Up) < Stamp.MinimumFloorNormalZ) { return false; }
				Position = Hit.ImpactPoint - Stamp.Center; Normal = Hit.ImpactNormal; return true;
			}, MaxOperations, Remaining(), Up)) { break; }
			const auto Result = Task.Projection.GetResult();
			if (Result != EShapeBuildResult::Success && Result != EShapeBuildResult::PartialSurface)
			{
				if (Result == EShapeBuildResult::TooComplex) { ShapeFeedback = LOCTEXT("BrushTooDense", "Surface is too complex for this stamp. Reduce Brush Radius."); }
				StrokeTask.Reset(); continue;
			}
			ShapeFeedback = Result == EShapeBuildResult::PartialSurface
				? LOCTEXT("BrushPartialFloor", "Some brush coverage could not follow the surface. Check gaps and projection settings.") : FText::GetEmpty();
			auto Geometry = Task.Projection.TakeData();
			auto& Data = Settings->WorkingData;
			const int32 Base = Data.Vertices.Num(); Task.FirstAddedTriangle = Data.TriangleLayerIds.Num();
			Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num());
			for (const auto& Vertex : Geometry.Vertices)
			{
				const FVector Local = AnchorTransform.InverseTransformPosition(Stamp.Center + FVector(Vertex));
				const FVector3f Stored(Local); Data.Vertices.Add(Stored); Task.DirtyBounds += FVector2D(Stored.X, Stored.Y);
			}
			for (int32 Index : Geometry.Indices) { Data.Indices.Add(Base + Index); }
			Data.TriangleLayerIds.Append(Geometry.TriangleLayerIds); Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num());
			AuthoringIndex->Append(Data, Task.FirstAddedTriangle);
		}
		else if (Task.Phase == FComposableCameraMeshStrokeTask::EPhase::Erase)
		{
			if (!Task.Erase.Advance(Settings->WorkingData, AuthoringIndex.Get(), MaxOperations, Remaining())) { break; }
			if (!Task.Erase.HasChanged()) { StrokeTask.Reset(); continue; }
			Task.DirtyBounds = Task.Erase.GetChangedBounds();
		}
		Settings->TouchDocument(); bDirty = Settings->DocumentRevision != SavedRevision;
		const bool bOpening = DocumentBuild->IsResident();
		if (!bOpening) { CancelDocumentBuild(); }
		if (bUpdatePreview)
		{
			const auto& Current = GetVisualization();
			StrokeCoverage->Queue(Settings->WorkingData, Settings->Layers, *AuthoringIndex, Task.DirtyBounds,
				Task.FirstAddedTriangle, bOpening ? OpeningCellSize : Current.CellSize,
				!bOpening && (bVisualizationDirty || !Current.LocalBounds.bIsValid));
			if (bOpening) { QueueOpeningRegion(Task.DirtyBounds); }
		}
		StrokeTask.Reset();
	}
	// Launch coalesced coverage once after processing this slice's stamps so the first stamp
	// does not start a solo worker while subsequent same-frame stamps are already queued,
	// and always grant ready GPU tiles a dedicated publication slice.
	if (bUpdatePreview)
	{
		AdvanceStrokeCoverage(TimeBudgetSeconds <= 0.0);
		AdvanceOpeningRegions();
		if (EditPreview->HasQueuedUpdates())
		{
			EditPreview->AdvanceQueuedUpdates(*TargetLevel.Get(), AnchorTransform, Settings->Layers,
				TimeBudgetSeconds > 0.0 ? FMath::Max(Remaining(), 0.004) : 0.0);
		}
	}
	else
	{
		AdvanceOpeningRegions();
	}
	if (StrokeTask || QueuedStampIndex < QueuedStamps.Num()) { return; }
	QueuedStamps.Reset(); QueuedStampIndex = 0;
	// A committed stroke need not hold its transaction or delay the next press
	// just because derived display is still publishing. Tick services it independently.
	if (bStrokeReleased) { FinishStroke(false, true); }
	if (!bUpdatePreview) { return; }
	if (StrokeCoverage->HasPending() || EditPreview->HasQueuedUpdates()) { return; }
	bEditPreviewDirty = !EditPreview->IsReadyFor(TargetLevel.Get());
	if (!bVisualizationDirty && !bPainting && !bEditPreviewDirty && !DocumentBuild->HasPending())
	{
		bHistoricalPreview = false;
		PreviewRevision = Settings->DocumentRevision;
		RememberPreview();
	}
}

void FComposableCameraMeshLayerEdMode::AdvanceStrokeCoverage(bool bFlush)
{
	if (DocumentBuild->IsResident()) { return; } // Pending FIFO deltas will consume its exact base, never reclip the whole source.
	FBox2D DirtyBounds(ForceInit); bool bFull = false;
	for (;;)
	{
		UE::ComposableCamera::MeshEditor::FPreparedEditPreview Prepared;
		bool bPreparedFull = false;
		while (StrokeCoverage->TakePrepared(Prepared, bPreparedFull))
		{
			bEditPreviewDirty = !EditPreview->QueuePreparedRegion(*TargetLevel.Get(), MoveTemp(Prepared), bPreparedFull);
		}
		// Every queued input owns a snapshot of a completed mutation. It can resolve
		// while the next Erase is partial; never inspect or snapshot that live source here.
		if (!StrokeCoverage->Advance(Visualization, DirtyBounds, bFull, bFlush))
		{
			if (bFlush && StrokeCoverage->HasPending()) { continue; }
			break;
		}
		RetireEditingCheckpoint();
		bVisualizationDirty = false;
		if (bEditPreviewDirty)
		{
			bEditPreviewDirty = !EditPreview->QueuePreparedRegion(*TargetLevel.Get(),
				UE::ComposableCamera::MeshEditor::PrepareEditPreview(Visualization, Settings->Layers), true);
		}
	}
}


bool FComposableCameraMeshLayerEdMode::PaintAtHover(FEditorViewportClient* ViewportClient)
{
	if (!bHasHoverHit || !Settings || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex))
	{
		return false;
	}

	const double MinimumSpacing = Settings->BrushRadius * 0.35;
	if (bHasLastPaintPosition
		&& FVector::Distance(LastPaintWorldPosition, HoverHit.ImpactPoint) < MinimumSpacing)
	{
		return false;
	}

	const FGuid LayerId = Settings->Layers[Settings->ActiveLayerIndex].LayerId;
	CancelDocumentBuild();
	if (!AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->Build(Settings->WorkingData); }
	const bool bTemporaryErase = ViewportClient && ViewportClient->IsShiftPressed();
	const bool bErase = Settings->Tool == EComposableCameraMeshDrawTool::Erase || bTemporaryErase;
	if (bErase && bPainting) { CaptureStrokeSourceBeforeErase(); }
	const int32 FirstAddedVertex = Settings->WorkingData.Vertices.Num();
	const int32 FirstAddedTriangle = Settings->WorkingData.TriangleLayerIds.Num();
	FBox2D DirtyBounds(ForceInit);
	const bool bChanged = bErase
		? EraseBrushStamp(HoverHit, LayerId, &DirtyBounds)
		: AddProjectedBrushStamp(HoverHit, LayerId);
	// Space attempts too: a no-op eraser must not rescan the document at every pixel.
	LastPaintWorldPosition = HoverHit.ImpactPoint;
	bHasLastPaintPosition = true;
	if (bChanged)
	{
		if (!bErase)
		{
			for (int32 Index = FirstAddedVertex; Index < Settings->WorkingData.Vertices.Num(); ++Index)
			{
				const FVector3f& Point = Settings->WorkingData.Vertices[Index];
				DirtyBounds += FVector2D(Point.X, Point.Y);
			}
		}
		Settings->TouchDocument();
		bDirty = Settings->DocumentRevision != SavedRevision;
		if (bVisualizationDirty)
		{
			RetireEditingCheckpoint();
			UE::ComposableCamera::MeshEditor::BuildAuthoringVisualization(Settings->WorkingData, Settings->Layers, Visualization);
			bVisualizationDirty = false;
			bEditPreviewDirty = true;
			UpdateCachedPreview();
		}
		else
		{
			// Legacy synchronous/test path. Interactive input uses queued worker COW.
			if (EditingCheckpoint && Visualization.Cells.IsEmpty() && !Visualization.LocalBounds.bIsValid)
			{ Visualization = EditingCheckpoint->Visualization; }
			RetireEditingCheckpoint();
			if (bErase)
			{
				UE::ComposableCamera::MeshEditor::UpdateAuthoringVisualization(Settings->WorkingData, Settings->Layers, DirtyBounds,
					Visualization, nullptr, AuthoringIndex.Get());
			}
			else
			{
				UE::ComposableCamera::MeshEditor::AppendAuthoringVisualization(Settings->WorkingData, Settings->Layers, FirstAddedTriangle,
					DirtyBounds, Visualization, nullptr, AuthoringIndex.Get());
			}
			UpdateCachedPreview(bEditPreviewDirty ? nullptr : &DirtyBounds);
		}
		// Brush/erase does not move controls; retain their cached outlines.
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	return bChanged;
}

bool FComposableCameraMeshLayerEdMode::AddProjectedBrushStamp(
	const FHitResult& CenterHit,
	const FGuid& LayerId)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_BrushProjection);
	UWorld* World = GetWorld();
	if (!World || !LayerId.IsValid())
	{
		return false;
	}

	const FVector Normal = CenterHit.ImpactNormal.GetSafeNormal();
	FVector TangentX = FVector::CrossProduct(FVector::UpVector, Normal).GetSafeNormal();
	if (TangentX.IsNearlyZero())
	{
		TangentX = FVector::ForwardVector;
	}
	const FVector TangentY = FVector::CrossProduct(Normal, TangentX).GetSafeNormal();
	const int32 SegmentCount = FMath::Clamp(Settings->BrushSegments, 6, 32);
	const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	TArray<FVector2D> Outline;
	Outline.Reserve(SegmentCount);
	for (int32 Segment = 0; Segment < SegmentCount; ++Segment)
	{
		const double Angle = 2.0 * UE_DOUBLE_PI * Segment / SegmentCount;
		Outline.Add(FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Settings->BrushRadius);
	}

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerProjection), true);
	QueryParams.bTraceComplex = true;
	if (AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get())
	{
		QueryParams.AddIgnoredActor(Actor);
	}

	// Reuse the bounded interior/curvature sampling used by Draw. Radius and
	// segment count still define the same tangent-plane footprint; document-up
	// traces keep neighboring samples' XY positions fixed on uneven ground.
	FComposableCameraMeshSurfaceAuthoringData Stamp;
	using namespace UE::ComposableCamera::MeshEditor;
	const EShapeBuildResult Result = BuildProjectedShapeWithNormals(Outline,
		FMath::Clamp(Settings->BrushRadius * 0.5, 10.0, 100.0), LayerId,
		[this, World, LayerId, &CenterHit, TangentX, TangentY, Up, &QueryParams](const FVector2D& Point, FVector& Position, FVector& SurfaceNormal)
	{
		const FVector Desired = CenterHit.ImpactPoint
			+ TangentX * Point.X + TangentY * Point.Y;
		FHitResult ProjectionHit;
		if (!TraceLayerSurface(*World, LayerId, Desired + Up * Settings->ProjectionDistance,
			Desired - Up * Settings->ProjectionDistance, QueryParams, ProjectionHit)
			|| FVector::DotProduct(ProjectionHit.ImpactNormal, Up) < Settings->MinimumFloorNormalZ) { return false; }
		Position = ProjectionHit.ImpactPoint - CenterHit.ImpactPoint; // Relative world cm; retain precision far from the origin.
		SurfaceNormal = ProjectionHit.ImpactNormal;
		return true;
	}, Stamp, 4096, 1.0, Up);
	if (Result != EShapeBuildResult::Success && Result != EShapeBuildResult::PartialSurface)
	{
		if (Result == EShapeBuildResult::TooComplex)
		{
			ShapeFeedback = LOCTEXT("BrushTooDense", "Surface is too complex for this stamp. Reduce Brush Radius.");
		}
		return false;
	}
	ShapeFeedback = Result == EShapeBuildResult::PartialSurface
		? LOCTEXT("BrushPartialFloor", "Some brush coverage could not follow the surface. Check gaps and projection settings.") : FText::GetEmpty();
	const int32 Base = Settings->WorkingData.Vertices.Num();
	const int32 FirstTriangle = Settings->WorkingData.TriangleLayerIds.Num();
	Settings->WorkingData.TriangleShapeIds.SetNum(Settings->WorkingData.TriangleLayerIds.Num());
	for (const FVector3f& Vertex : Stamp.Vertices)
	{
		Settings->WorkingData.Vertices.Add(FVector3f(AnchorTransform.InverseTransformPosition(CenterHit.ImpactPoint + FVector(Vertex))));
	}
	for (int32 Index : Stamp.Indices) { Settings->WorkingData.Indices.Add(Base + Index); }
	Settings->WorkingData.TriangleLayerIds.Append(Stamp.TriangleLayerIds);
	Settings->WorkingData.TriangleShapeIds.SetNum(Settings->WorkingData.TriangleLayerIds.Num());
	AuthoringIndex->Append(Settings->WorkingData, FirstTriangle);
	return true;
}

bool FComposableCameraMeshLayerEdMode::EraseBrushStamp(const FHitResult& CenterHit, const FGuid& LayerId, FBox2D* OutDirtyBounds)
{
	if (!Settings || !LayerId.IsValid()) { return false; }
	if (bPainting) { CaptureStrokeSourceBeforeErase(); }
	const FVector Normal = CenterHit.ImpactNormal.GetSafeNormal();
	FVector TangentX = FVector::CrossProduct(FVector::UpVector, Normal).GetSafeNormal();
	if (TangentX.IsNearlyZero()) { TangentX = FVector::ForwardVector; }
	const FVector TangentY = FVector::CrossProduct(Normal, TangentX).GetSafeNormal();
	FComposableCameraMeshEraseStamp Stamp;
	Stamp.Center = AnchorTransform.InverseTransformPosition(CenterHit.ImpactPoint);
	auto LocalAxis = [this](const FVector& WorldAxis)
	{
		return FVector(FVector::DotProduct(WorldAxis, AnchorTransform.TransformVector(FVector::ForwardVector)),
			FVector::DotProduct(WorldAxis, AnchorTransform.TransformVector(FVector::RightVector)),
			FVector::DotProduct(WorldAxis, AnchorTransform.TransformVector(FVector::UpVector)));
	};
	Stamp.AxisX = LocalAxis(TangentX);
	Stamp.AxisY = LocalAxis(TangentY);
	Stamp.AxisZ = LocalAxis(Normal);
	Stamp.Radius = Settings->BrushRadius;
	Stamp.Depth = Settings->ProjectionDistance;
	return UE::ComposableCamera::MeshEditor::EraseShapeGeometry(Settings->WorkingData, LayerId, Stamp, true, nullptr, OutDirtyBounds, AuthoringIndex.Get());
}
void FComposableCameraMeshLayerEdMode::RemoveOrphanedTriangles()
{
	if (!Settings || !Settings->WorkingData.IsConsistent())
	{
		return;
	}
	if (DocumentBuild->HasPending())
	{
		// Save compaction rewrites index counts without changing DocumentRevision.
		// Its old snapshot must not install an index or finish a partial tile stream.
		CancelDocumentBuild();
		if (!bHistoricalPreview) { EditPreview->CancelUpdate(); }
		bVisualizationDirty = true; bEditPreviewDirty = !bHistoricalPreview;
	}

	TSet<FGuid> ValidLayerIds;
	for (const FComposableCameraMeshLayerDefinition& Layer : Settings->Layers)
	{
		ValidLayerIds.Add(Layer.LayerId);
	}

	FComposableCameraMeshSurfaceAuthoringData CleanData;
	CleanData.Shapes = Settings->WorkingData.Shapes;
	CleanData.Shapes.RemoveAll([&ValidLayerIds](const auto& Shape) { return !ValidLayerIds.Contains(Shape.LayerId); });
	CleanData.Vertices.Reserve(Settings->WorkingData.Vertices.Num());
	CleanData.Indices.Reserve(Settings->WorkingData.Indices.Num());
	CleanData.TriangleLayerIds.Reserve(Settings->WorkingData.TriangleLayerIds.Num());
	CleanData.TriangleShapeIds.Reserve(Settings->WorkingData.TriangleLayerIds.Num());
	TArray<int32> VertexRemap; VertexRemap.Init(INDEX_NONE, Settings->WorkingData.Vertices.Num());
	const int32 TriangleCount = Settings->WorkingData.Indices.Num() / 3;
	for (int32 TriangleIndex = 0; TriangleIndex < TriangleCount; ++TriangleIndex)
	{
		if (!ValidLayerIds.Contains(Settings->WorkingData.TriangleLayerIds[TriangleIndex]))
		{
			continue;
		}

		const int32 Offset = TriangleIndex * 3;
		const int32 SourceIndex0 = Settings->WorkingData.Indices[Offset];
		const int32 SourceIndex1 = Settings->WorkingData.Indices[Offset + 1];
		const int32 SourceIndex2 = Settings->WorkingData.Indices[Offset + 2];
		if (!Settings->WorkingData.Vertices.IsValidIndex(SourceIndex0)
			|| !Settings->WorkingData.Vertices.IsValidIndex(SourceIndex1)
			|| !Settings->WorkingData.Vertices.IsValidIndex(SourceIndex2))
		{
			continue;
		}

		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 SourceVertex = Settings->WorkingData.Indices[Offset + Corner];
			int32& TargetVertex = VertexRemap[SourceVertex];
			if (TargetVertex == INDEX_NONE) { TargetVertex = CleanData.Vertices.Add(Settings->WorkingData.Vertices[SourceVertex]); }
			CleanData.Indices.Add(TargetVertex);
		}
		CleanData.TriangleLayerIds.Add(Settings->WorkingData.TriangleLayerIds[TriangleIndex]);
		CleanData.TriangleShapeIds.Add(Settings->WorkingData.TriangleShapeIds.IsValidIndex(TriangleIndex)
			? Settings->WorkingData.TriangleShapeIds[TriangleIndex] : FGuid());
	}
	const auto& Current = Settings->WorkingData;
	const bool bGeometryChanged = Current.Vertices != CleanData.Vertices || Current.Indices != CleanData.Indices
		|| Current.TriangleLayerIds != CleanData.TriangleLayerIds;
	if (bGeometryChanged || Current.TriangleShapeIds != CleanData.TriangleShapeIds || Current.Shapes.Num() != CleanData.Shapes.Num())
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(Settings->WorkingData)]() mutable { Retired.Reset(); });
		Settings->WorkingData = MoveTemp(CleanData);
	}
	else { UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(CleanData)]() mutable { Retired.Reset(); }); }
	if (bGeometryChanged)
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(*AuthoringIndex)]() mutable { Retired.Reset(); });
		AuthoringIndex->Reset();
	}
}


void FComposableCameraMeshLayerEdMode::BeginStroke()
{
	if (bPainting && bStrokeReleased) { DeferredStrokes.AddDefaulted(); return; }
	if (!Settings || bPainting || IsCreatingShapes()) { return; }
	RememberPreview();
	if (bVisualizationDirty && !DocumentBuild->HasPending()) { AdvanceDocumentPreview(); }
	if (!DocumentBuild->IsResident())
	{
		if (DocumentBuild->HasPending() || (EditPreview->IsRestoringRevision() && bVisualizationDirty))
		{ EditPreview->CancelUpdate(); bEditPreviewDirty = true; }
		CancelDocumentBuild();
	}
	if (!bVisualizationDirty && EditingCheckpoint && Visualization.Cells.IsEmpty() && !Visualization.LocalBounds.bIsValid
		&& !StrokeCoverage->HasPending()) { StrokeCoverage->UseCheckpoint(EditingCheckpoint); }
	bHistoricalPreview = false;
	QueuedStamps.Reset(); QueuedStampIndex = 0; StrokeTask.Reset(); bStrokeReleased = false;
	StrokeStartData.Reset(); bStrokeSourceSnapshot = false;
	StrokeStartVertices = Settings->WorkingData.Vertices.Num(); StrokeStartIndices = Settings->WorkingData.Indices.Num();
	StrokeStartShapeIds = Settings->WorkingData.TriangleShapeIds.Num();
	StrokeStartRevision = Settings->DocumentRevision;
	StrokeTransaction = MakeUnique<FScopedTransaction>(LOCTEXT("BrushStrokeTransaction", "Paint / Erase Mesh Camera Layer"));
	Settings->Modify();
	bPainting = true;
	bHasLastPaintPosition = false;
}

void FComposableCameraMeshLayerEdMode::StartDeferredStroke()
{
	if (bPainting || DeferredStrokes.IsEmpty()) { return; }
	auto Next = MoveTemp(DeferredStrokes[0]); DeferredStrokes.RemoveAt(0, 1, EAllowShrinking::No);
	BeginStroke();
	QueuedStamps = MoveTemp(Next.Stamps); bStrokeReleased = Next.bReleased;
	LastPaintWorldPosition = Next.LastPosition; bHasLastPaintPosition = Next.bHasLastPosition;
}

void FComposableCameraMeshLayerEdMode::CaptureStrokeSourceBeforeErase()
{
	if (!Settings || bStrokeSourceSnapshot) { return; }
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_EraseSourceSnapshot);
	StrokeStartData = Settings->WorkingData;
	StrokeStartData.Vertices.SetNum(StrokeStartVertices, EAllowShrinking::No);
	StrokeStartData.Indices.SetNum(StrokeStartIndices, EAllowShrinking::No);
	StrokeStartData.TriangleLayerIds.SetNum(StrokeStartIndices / 3, EAllowShrinking::No);
	StrokeStartData.TriangleShapeIds.SetNum(StrokeStartShapeIds, EAllowShrinking::No);
	bStrokeSourceSnapshot = true;
}

void FComposableCameraMeshLayerEdMode::FinishStroke(bool bRevert, bool bKeepPreview)
{
	// Explicit document/tool boundaries retain Landscape's EndTool flush semantics.
	// Normal mouse release instead lets Tick finish every accepted stamp, without a long release hitch.
	bStrokeReleased = false;
	const bool bDocumentPending = DocumentBuild->HasPending() || bHistoricalPreview || EditPreview->IsRestoringRevision();
	if (!bRevert && (StrokeTask || QueuedStampIndex < QueuedStamps.Num()
		|| (!bKeepPreview && (StrokeCoverage->HasPending() || (!bDocumentPending && EditPreview->HasQueuedUpdates()))))) { AdvancePainting(MAX_int32, 0.0); }
	StrokeTask.Reset(); QueuedStamps.Reset(); QueuedStampIndex = 0;
	if (bRevert)
	{
		DeferredStrokes.Reset();
		CancelDocumentBuild(); StrokeCoverage->Cancel(); bVisualizationDirty = true; bEditPreviewDirty = true;
	}
	if (bRevert || (!bKeepPreview && !bDocumentPending)) { EditPreview->CancelUpdate(); }
	const bool bChanged = StrokeTransaction && Settings && Settings->DocumentRevision != StrokeStartRevision;
	if (StrokeTransaction)
	{
		if (bRevert && Settings)
		{
			if (bStrokeSourceSnapshot) { Settings->WorkingData = MoveTemp(StrokeStartData); }
			else
			{
				Settings->WorkingData.Vertices.SetNum(StrokeStartVertices, EAllowShrinking::No);
				Settings->WorkingData.Indices.SetNum(StrokeStartIndices, EAllowShrinking::No);
				Settings->WorkingData.TriangleLayerIds.SetNum(StrokeStartIndices / 3, EAllowShrinking::No);
				Settings->WorkingData.TriangleShapeIds.SetNum(StrokeStartShapeIds, EAllowShrinking::No);
			}
			Settings->DocumentRevision = StrokeStartRevision;
			RefreshDocumentState();
		}
		if (!Settings || bRevert || Settings->DocumentRevision == StrokeStartRevision) { StrokeTransaction->Cancel(); }
		StrokeTransaction.Reset();
		if (!StrokeStartData.Vertices.IsEmpty() || !StrokeStartData.Shapes.IsEmpty())
		{
			UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(StrokeStartData)]() mutable { Retired.Reset(); });
		}
		else
		{
			StrokeStartData.Reset();
		}
	}
	bPainting = false;
	bHasLastPaintPosition = false;
	if (bChanged && !bRevert && Settings && !bVisualizationDirty && !bEditPreviewDirty && !DocumentBuild->HasPending()
		&& !StrokeCoverage->HasPending() && !EditPreview->HasQueuedUpdates() && EditPreview->IsReadyFor(TargetLevel.Get()))
	{
		// Explicit focus/save boundaries can finish publication while bPainting was
		// still true. Label the completed display only after closing that stroke.
		PreviewRevision = Settings->DocumentRevision; RememberPreview();
	}
	if (bChanged && !bRevert)
	{
		// Source is complete. Derived coverage/fill can keep progressing without
		// retaining this transaction or stalling the next press.
		RebuildShapeOverlays();
		bDirty = Settings->DocumentRevision != SavedRevision;
		if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
	}
	if (!bRevert && bKeepPreview) { StartDeferredStroke(); }
	else if (!bRevert)
	{
		while (!DeferredStrokes.IsEmpty()) { StartDeferredStroke(); FinishStroke(false, false); }
	}
}


#undef LOCTEXT_NAMESPACE
