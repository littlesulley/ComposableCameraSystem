// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"

#include "ComposableCameraSystemEditorModule.h"
#include "Editor.h"
#include "Editor/TransBuffer.h"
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

namespace
{
	FORCENOINLINE void BuildBrushStampOutline(double Radius, int32 Segments, TArray<FVector2D>& OutOutline)
	{
		OutOutline.Reset();
		OutOutline.Reserve(Segments);
		for (int32 Segment = 0; Segment < Segments; ++Segment)
		{
			const double Angle = 2.0 * UE_DOUBLE_PI * Segment / Segments;
			OutOutline.Add(FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Radius);
		}
	}

	FORCENOINLINE bool ProjectBrushStampPoint(
		const UWorld& World,
		const FVector& StampCenter,
		const FVector& TangentX,
		const FVector& TangentY,
		const FVector& Up,
		double ProjectionDistance,
		double MinimumFloorNormalZ,
		ECollisionChannel Channel,
		const FCollisionQueryParams& QueryParams,
		const FVector2D& Point,
		FVector& OutPosition,
		FVector& OutNormal)
	{
		const FVector Desired = StampCenter + TangentX * Point.X + TangentY * Point.Y;
		FHitResult Hit;
		if (Channel >= ECC_OverlapAll_Deprecated
			|| !World.LineTraceSingleByChannel(
				Hit,
				Desired + Up * ProjectionDistance,
				Desired - Up * ProjectionDistance,
				Channel,
				QueryParams)
			|| FVector::DotProduct(Hit.ImpactNormal, Up) < MinimumFloorNormalZ)
		{
			return false;
		}
		OutPosition = Hit.ImpactPoint - StampCenter;
		OutNormal = Hit.ImpactNormal;
		return true;
	}

	FORCENOINLINE int32 AppendProjectedBrushGeometry(
		FComposableCameraMeshSurfaceAuthoringData& Data,
		const FTransform& AnchorTransform,
		const FVector& WorldCenter,
		const FComposableCameraMeshSurfaceAuthoringData& Geometry,
		UE::ComposableCamera::MeshEditor::FMeshLayerAuthoringIndex* AuthoringIndex,
		FBox2D* OutDirtyBounds)
	{
		const int32 Base = Data.Vertices.Num();
		const int32 AppendedFirstTriangle = Data.TriangleLayerIds.Num();
		Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num());
		for (const FVector3f& Vertex : Geometry.Vertices)
		{
			const FVector Local = AnchorTransform.InverseTransformPosition(WorldCenter + FVector(Vertex));
			const FVector3f Stored(Local);
			Data.Vertices.Add(Stored);
			if (OutDirtyBounds)
			{
				*OutDirtyBounds += FVector2D(Stored.X, Stored.Y);
			}
		}
		for (int32 Index : Geometry.Indices)
		{
			Data.Indices.Add(Base + Index);
		}
		Data.TriangleLayerIds.Append(Geometry.TriangleLayerIds);
		Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num());
		if (AuthoringIndex)
		{
			AuthoringIndex->Append(Data, AppendedFirstTriangle);
		}
		return AppendedFirstTriangle;
	}
}

void FComposableCameraMeshLayerEdMode::QueuePaintAtHover(FEditorViewportClient* ViewportClient)
{
	if (!CanMutateWorkingDocument() || !bPainting || (bStrokeReleased && DeferredStrokes.IsEmpty()) || !bHasHoverHit || !Settings || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)) { return; }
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
	const bool bTargetReady = bUpdatePreview ? HasActiveTargetLevel() : CanFlushTargetLevel();
	if (!bTargetReady || !TargetLevel->GetWorld() || TargetLevel->GetWorld()->IsBeingCleanedUp())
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
				BuildBrushStampOutline(Stamp.Radius, Stamp.Segments, Outline);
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
			UWorld* World = GetSafeWorld();
			if (!World || World->IsBeingCleanedUp() || !(bUpdatePreview ? HasActiveTargetLevel() : CanFlushTargetLevel()) || TargetLevel->GetWorld() != World)
			{
				FinishStroke(true); return;
			}
			const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
			FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerProjection), Stamp.bTraceComplex);
			QueryParams.bTraceComplex = Stamp.bTraceComplex;
			if (auto* Actor = StorageActor.Get()) { QueryParams.AddIgnoredActor(Actor); }
			if (!Task.Projection.AdvanceWithNormals([&](const FVector2D& Point, FVector& Position, FVector& Normal)
			{
				return ProjectBrushStampPoint(
					*World,
					Stamp.Center,
					Task.TangentX,
					Task.TangentY,
					Up,
					Stamp.ProjectionDistance,
					Stamp.MinimumFloorNormalZ,
					Stamp.Channel,
					QueryParams,
					Point,
					Position,
					Normal);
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
			// Keep live interactive Brush strokes 100% append-only so every stamp snapshots only
			// its ~20 new triangles, coalesces in Pending, and never copies WorkingData or
			// re-rasterizes underlying Layer coverage mid-drag.
			const int32 AppendedFirstTriangle = AppendProjectedBrushGeometry(
				Settings->WorkingData,
				AnchorTransform,
				Stamp.Center,
				Geometry,
				AuthoringIndex.Get(),
				&Task.DirtyBounds);
			Task.FirstAddedTriangle = AppendedFirstTriangle;
		}
		else if (Task.Phase == FComposableCameraMeshStrokeTask::EPhase::Erase)
		{
			if (!Task.Erase.Advance(Settings->WorkingData, AuthoringIndex.Get(), MaxOperations, Remaining())) { break; }
			if (!Task.Erase.HasChanged()) { StrokeTask.Reset(); continue; }
			Task.DirtyBounds = Task.Erase.GetChangedBounds();
		}
		Settings->TouchDocument(); bDirty = Settings->DocumentRevision != SavedRevision;
		if (AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->SetRevision(Settings->DocumentRevision); }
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
		else
		{
			CancelDocumentBuild();
			StrokeCoverage->Cancel();
			bVisualizationDirty = true;
			bEditPreviewDirty = true;
			PreviewRevision.Invalidate();
			RetireEditingCheckpoint();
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
	bEditPreviewDirty = bEditPreviewDirty || !EditPreview->IsReadyFor(TargetLevel.Get());
	if (!bVisualizationDirty && !bPainting && !bEditPreviewDirty && !DocumentBuild->HasPending())
	{
		bHistoricalPreview = false;
		PreviewRevision = Settings->DocumentRevision;
		RememberPreview();
	}
}

void FComposableCameraMeshLayerEdMode::AdvanceStrokeCoverage(bool bFlush)
{
	if (!Settings || !HasActiveTargetLevel()) { return; }
	if (DocumentBuild->IsResident()) { return; } // Pending FIFO deltas will consume its exact base, never reclip the whole source.
	FBox2D DirtyBounds(ForceInit); bool bFull = false;
	for (;;)
	{
		UE::ComposableCamera::MeshEditor::FPreparedEditPreview Prepared;
		bool bPreparedFull = false;
		while (StrokeCoverage->TakePrepared(Prepared, bPreparedFull))
		{
			const bool bQueued = EditPreview->QueuePreparedRegion(*TargetLevel.Get(), MoveTemp(Prepared), bPreparedFull);
			if (bPreparedFull)
			{
				bEditPreviewDirty = !bQueued;
			}
			else if (!bQueued)
			{
				bEditPreviewDirty = true;
			}
		}
		// Every queued input owns a snapshot of a completed mutation. It can resolve
		// while the next Erase is partial; never inspect or snapshot that live source here.
		if (!StrokeCoverage->Advance(Visualization, DirtyBounds, bFull, bFlush))
		{
			if (bFlush && StrokeCoverage->HasPending()) { continue; }
			break;
		}
		RetireEditingCheckpoint();
		SyncCachedCoverageLayers();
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
	if (!CanMutateWorkingDocument() || !bHasHoverHit || !Settings || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex))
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
	const int32 FirstAddedTriangle = Settings->WorkingData.TriangleLayerIds.Num();
	FBox2D DirtyBounds(ForceInit);
	bool bSubtractedOverlap = false;
	const bool bChanged = bErase
		? EraseBrushStamp(HoverHit, LayerId, &DirtyBounds)
		: AddProjectedBrushStamp(HoverHit, LayerId, &DirtyBounds, &bSubtractedOverlap);
	// Space attempts too: a no-op eraser must not rescan the document at every pixel.
	LastPaintWorldPosition = HoverHit.ImpactPoint;
	bHasLastPaintPosition = true;
	if (bChanged)
	{
		Settings->TouchDocument();
		bDirty = Settings->DocumentRevision != SavedRevision;
		if (AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->SetRevision(Settings->DocumentRevision); }
		if (bVisualizationDirty)
		{
			RetireEditingCheckpoint();
			UE::ComposableCamera::MeshEditor::BuildAuthoringVisualization(Settings->WorkingData, Settings->Layers, Visualization);
			SyncCachedCoverageLayers();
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
			if (bErase || bSubtractedOverlap)
			{
				UE::ComposableCamera::MeshEditor::UpdateAuthoringVisualization(Settings->WorkingData, Settings->Layers, DirtyBounds,
					Visualization, nullptr, AuthoringIndex.Get());
			}
			else
			{
				UE::ComposableCamera::MeshEditor::AppendAuthoringVisualization(Settings->WorkingData, Settings->Layers, FirstAddedTriangle,
					DirtyBounds, Visualization, nullptr, AuthoringIndex.Get());
			}
			SyncCachedCoverageLayers();
			UpdateCachedPreview(bEditPreviewDirty ? nullptr : &DirtyBounds);
		}
		// Brush/erase does not move controls; retain their cached outlines.
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	return bChanged;
}

bool FComposableCameraMeshLayerEdMode::SubtractFreehandBrushOverlap(
	const FVector& WorldCenter,
	const FVector& TangentX,
	const FVector& TangentY,
	const FVector& WorldNormal,
	double Radius,
	int32 Segments,
	double Depth,
	const FGuid& LayerId,
	FBox2D* OutDirtyBounds)
{
	if (!Settings || !LayerId.IsValid() || Settings->WorkingData.TriangleLayerIds.IsEmpty())
	{
		return false;
	}
	const int32 ClampedSegments = FMath::Clamp(Segments, 6, 32);
	const double Apothem = Radius * FMath::Cos(UE_DOUBLE_PI / ClampedSegments);
	if (Apothem <= 1.0 || Depth <= 0.0)
	{
		return false;
	}

	auto LocalAxis = [this](const FVector& Axis)
	{
		return FVector(
			FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::ForwardVector)),
			FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::RightVector)),
			FVector::DotProduct(Axis, AnchorTransform.TransformVector(FVector::UpVector)));
	};

	const FVector LocalCenter = AnchorTransform.InverseTransformPosition(WorldCenter);
	const FVector AxisX = LocalAxis(TangentX);
	const FVector AxisY = LocalAxis(TangentY);
	const FVector AxisZ = LocalAxis(WorldNormal);

	TArray<FVector2D, TInlineAllocator<32>> EdgeNormals;
	EdgeNormals.SetNumUninitialized(ClampedSegments);
	for (int32 Side = 0; Side < ClampedSegments; ++Side)
	{
		const double MidAngle = (static_cast<double>(Side) + 0.5) * 2.0 * UE_DOUBLE_PI / ClampedSegments;
		EdgeNormals[Side] = FVector2D(FMath::Cos(MidAngle), FMath::Sin(MidAngle));
	}

	constexpr double CoverageEpsilon = 1.e-2;
	const double EffectiveApothem = Apothem + CoverageEpsilon;
	const double EffectiveDepth = Depth + CoverageEpsilon;
	auto IsVertexCoveredByConvexStamp = [&](const FVector3f& V) -> bool
	{
		const FVector Rel = FVector(V) - LocalCenter;
		if (FMath::Abs(FVector::DotProduct(Rel, AxisZ)) > EffectiveDepth)
		{
			return false;
		}
		const double PX = FVector::DotProduct(Rel, AxisX);
		const double PY = FVector::DotProduct(Rel, AxisY);
		for (int32 Side = 0; Side < ClampedSegments; ++Side)
		{
			if (PX * EdgeNormals[Side].X + PY * EdgeNormals[Side].Y > EffectiveApothem)
			{
				return false;
			}
		}
		return true;
	};

	auto& Data = Settings->WorkingData;
	if (!AuthoringIndex->IsCurrent(Data))
	{
		AuthoringIndex->Build(Data);
	}

	FComposableCameraMeshEraseStamp CandidateStamp;
	CandidateStamp.Center = LocalCenter;
	CandidateStamp.AxisX = AxisX;
	CandidateStamp.AxisY = AxisY;
	CandidateStamp.AxisZ = AxisZ;
	CandidateStamp.Radius = Radius + 1.0;
	CandidateStamp.Depth = Depth + 1.0;

	TArray<int32> Candidates;
	AuthoringIndex->FindEraseCandidates(CandidateStamp, LayerId, Candidates);
	if (Candidates.IsEmpty())
	{
		return false;
	}
	Candidates.Sort(TGreater<int32>());

	const bool bHasShapeIds = !Data.TriangleShapeIds.IsEmpty();
	bool bRemovedAny = false;
	int32 LastTriangle = INDEX_NONE;
	for (int32 Triangle : Candidates)
	{
		if (Triangle == LastTriangle)
		{
			continue;
		}
		LastTriangle = Triangle;
		if (!Data.TriangleLayerIds.IsValidIndex(Triangle) || Data.TriangleLayerIds[Triangle] != LayerId)
		{
			continue;
		}
		if (bHasShapeIds && Data.TriangleShapeIds.IsValidIndex(Triangle) && Data.TriangleShapeIds[Triangle].IsValid())
		{
			continue;
		}
		const int32 Offset = Triangle * 3;
		if (!Data.Indices.IsValidIndex(Offset + 2))
		{
			continue;
		}
		const int32 I0 = Data.Indices[Offset];
		const int32 I1 = Data.Indices[Offset + 1];
		const int32 I2 = Data.Indices[Offset + 2];
		if (!Data.Vertices.IsValidIndex(I0) || !Data.Vertices.IsValidIndex(I1) || !Data.Vertices.IsValidIndex(I2))
		{
			continue;
		}
		const FVector3f V0 = Data.Vertices[I0];
		const FVector3f V1 = Data.Vertices[I1];
		const FVector3f V2 = Data.Vertices[I2];
		if (!IsVertexCoveredByConvexStamp(V0) || !IsVertexCoveredByConvexStamp(V1) || !IsVertexCoveredByConvexStamp(V2))
		{
			continue;
		}

		if (bPainting && !bStrokeSourceSnapshot && Triangle < StrokeStartIndices / 3)
		{
			CaptureStrokeSourceBeforeErase();
		}
		if (OutDirtyBounds)
		{
			*OutDirtyBounds += FVector2D(V0.X, V0.Y);
			*OutDirtyBounds += FVector2D(V1.X, V1.Y);
			*OutDirtyBounds += FVector2D(V2.X, V2.Y);
		}
		AuthoringIndex->MarkChanged(Triangle, Triangle + 1);
		AuthoringIndex->MarkChanged(Data.TriangleLayerIds.Num() - 1, Data.TriangleLayerIds.Num());
		Data.Indices.RemoveAtSwap(Offset, 3, EAllowShrinking::No);
		Data.TriangleLayerIds.RemoveAtSwap(Triangle, 1, EAllowShrinking::No);
		if (bHasShapeIds)
		{
			Data.TriangleShapeIds.RemoveAtSwap(Triangle, 1, EAllowShrinking::No);
		}
		bRemovedAny = true;
	}

	if (bRemovedAny)
	{
		if (Data.Indices.IsEmpty())
		{
			Data.Vertices.Reset();
		}
		AuthoringIndex->RefreshChanged(Data);
	}
	return bRemovedAny;
}

bool FComposableCameraMeshLayerEdMode::AddProjectedBrushStamp(
	const FHitResult& CenterHit,
	const FGuid& LayerId,
	FBox2D* OutDirtyBounds,
	bool* bOutSubtractedOverlap,
	bool bDedupFreehandOverlap)
{
	if (bOutSubtractedOverlap)
	{
		*bOutSubtractedOverlap = false;
	}
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_BrushProjection);
	UWorld* World = GetSafeWorld();
	if (!World || !LayerId.IsValid())
	{
		return false;
	}

	const auto* LayerDef = Settings
		? Settings->Layers.FindByPredicate([&LayerId](const auto& Item) { return Item.LayerId == LayerId; })
		: nullptr;
	if (!LayerDef || LayerDef->TraceChannel.GetValue() >= ECC_OverlapAll_Deprecated)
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
	BuildBrushStampOutline(Settings->BrushRadius, SegmentCount, Outline);

	const ECollisionChannel Channel = LayerDef->TraceChannel.GetValue();
	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerProjection), LayerDef->bTraceComplex);
	QueryParams.bTraceComplex = LayerDef->bTraceComplex;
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
		[World, &CenterHit, TangentX, TangentY, Up, ProjDist = Settings->ProjectionDistance, MinNormZ = Settings->MinimumFloorNormalZ, Channel, &QueryParams](
			const FVector2D& Point, FVector& Position, FVector& SurfaceNormal)
	{
		return ProjectBrushStampPoint(
			*World,
			CenterHit.ImpactPoint,
			TangentX,
			TangentY,
			Up,
			ProjDist,
			MinNormZ,
			Channel,
			QueryParams,
			Point,
			Position,
			SurfaceNormal);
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
	if (!AuthoringIndex->IsCurrent(Settings->WorkingData))
	{
		AuthoringIndex->Build(Settings->WorkingData);
	}
	bool bSubtracted = false;
	if (bDedupFreehandOverlap && Result == EShapeBuildResult::Success)
	{
		bSubtracted = SubtractFreehandBrushOverlap(
			CenterHit.ImpactPoint,
			TangentX,
			TangentY,
			Normal,
			Settings->BrushRadius,
			SegmentCount,
			Settings->ProjectionDistance,
			LayerId,
			OutDirtyBounds);
	}
	if (bOutSubtractedOverlap)
	{
		*bOutSubtractedOverlap = bSubtracted;
	}
	AppendProjectedBrushGeometry(
		Settings->WorkingData,
		AnchorTransform,
		CenterHit.ImpactPoint,
		Stamp,
		AuthoringIndex.Get(),
		OutDirtyBounds);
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
void FComposableCameraMeshLayerEdMode::RemoveOrphanedTriangles(bool bCompactUnusedVertices)
{
	if (!Settings || !Settings->WorkingData.IsConsistent())
	{
		return;
	}

	TSet<FGuid> ValidLayerIds;
	for (const FComposableCameraMeshLayerDefinition& Layer : Settings->Layers)
	{
		ValidLayerIds.Add(Layer.LayerId);
	}

	if (!bCompactUnusedVertices)
	{
		bool bHasOrphaned = false;
		for (const auto& Shape : Settings->WorkingData.Shapes)
		{
			if (!ValidLayerIds.Contains(Shape.LayerId)) { bHasOrphaned = true; break; }
		}
		if (!bHasOrphaned)
		{
			const int32 TriangleCount = Settings->WorkingData.Indices.Num() / 3;
			for (int32 TriangleIndex = 0; TriangleIndex < TriangleCount; ++TriangleIndex)
			{
				const int32 Offset = TriangleIndex * 3;
				if (!ValidLayerIds.Contains(Settings->WorkingData.TriangleLayerIds[TriangleIndex])
					|| !Settings->WorkingData.Vertices.IsValidIndex(Settings->WorkingData.Indices[Offset])
					|| !Settings->WorkingData.Vertices.IsValidIndex(Settings->WorkingData.Indices[Offset + 1])
					|| !Settings->WorkingData.Vertices.IsValidIndex(Settings->WorkingData.Indices[Offset + 2]))
				{
					bHasOrphaned = true;
					break;
				}
			}
		}
		if (!bHasOrphaned)
		{
			return;
		}
	}

	if (DocumentBuild->HasPending())
	{
		// Save compaction rewrites index counts without changing DocumentRevision.
		// Its old snapshot must not install an index or finish a partial tile stream.
		CancelDocumentBuild();
		if (!bHistoricalPreview) { EditPreview->CancelUpdate(); }
		bVisualizationDirty = true; bEditPreviewDirty = !bHistoricalPreview;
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
	if (!CanMutateWorkingDocument()) { return; }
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
	if (!CanMutateWorkingDocument()) { DeferredStrokes.Reset(); return; }
	auto Next = MoveTemp(DeferredStrokes[0]); DeferredStrokes.RemoveAt(0, 1, EAllowShrinking::No);
	BeginStroke();
	if (!bPainting) { return; }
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
		const UTransBuffer* TransBuffer = GEditor ? Cast<UTransBuffer>(GEditor->Trans) : nullptr;
		const bool bHasOuterTransaction = TransBuffer && TransBuffer->ActiveCount > 1;
		if ((!Settings || bRevert || Settings->DocumentRevision == StrokeStartRevision)
			&& !bInLevelRemovalCallback && !bHasOuterTransaction)
		{
			StrokeTransaction->Cancel();
		}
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
