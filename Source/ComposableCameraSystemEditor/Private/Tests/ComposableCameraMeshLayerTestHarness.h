// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#if WITH_DEV_AUTOMATION_TESTS

#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"

/**
 * Test-only subclass exposing FComposableCameraMeshLayerEdMode's protected state
 * so automation tests do not require friend backdoors in production headers.
 */
class FTestableMeshLayerEdMode : public FComposableCameraMeshLayerEdMode
{
public:
	using FEdMode::Owner;
	using FComposableCameraMeshLayerEdMode::Settings;
	using FComposableCameraMeshLayerEdMode::SavedDocument;
	using FComposableCameraMeshLayerEdMode::SelectionEditor;
	using FComposableCameraMeshLayerEdMode::TargetLevel;
	using FComposableCameraMeshLayerEdMode::StorageActor;
	using FComposableCameraMeshLayerEdMode::PendingSaveActor;
	using FComposableCameraMeshLayerEdMode::bPendingSaveCreatedActor;
	using FComposableCameraMeshLayerEdMode::bPendingSaveNeedsDiscard;
	using FComposableCameraMeshLayerEdMode::AnchorTransform;
	using FComposableCameraMeshLayerEdMode::SavedRevision;
	using FComposableCameraMeshLayerEdMode::SelectedShapeId;
	using FComposableCameraMeshLayerEdMode::EditShape;
	using FComposableCameraMeshLayerEdMode::EditDragStart;
	using FComposableCameraMeshLayerEdMode::EditControlIndex;
	using FComposableCameraMeshLayerEdMode::bEditingShape;
	using FComposableCameraMeshLayerEdMode::LiveShape;
	using FComposableCameraMeshLayerEdMode::LiveDraftFill;
	using FComposableCameraMeshLayerEdMode::LiveShapeTask;
	using FComposableCameraMeshLayerEdMode::LiveShapeBase;
	using FComposableCameraMeshLayerEdMode::bLiveShapeRequested;
	using FComposableCameraMeshLayerEdMode::bLiveShapeVisible;
	using FComposableCameraMeshLayerEdMode::LivePublishedBounds;
	using FComposableCameraMeshLayerEdMode::LastLiveShapeTickFrame;
	using FComposableCameraMeshLayerEdMode::ShapeOverlays;
	using FComposableCameraMeshLayerEdMode::PendingShapes;
	using FComposableCameraMeshLayerEdMode::LastShapeTickFrame;
	using FComposableCameraMeshLayerEdMode::StrokeTransaction;
	using FComposableCameraMeshLayerEdMode::StrokeStartData;
	using FComposableCameraMeshLayerEdMode::StrokeStartVertices;
	using FComposableCameraMeshLayerEdMode::StrokeStartIndices;
	using FComposableCameraMeshLayerEdMode::StrokeStartShapeIds;
	using FComposableCameraMeshLayerEdMode::bStrokeSourceSnapshot;
	using FComposableCameraMeshLayerEdMode::StrokeStartRevision;
	using FComposableCameraMeshLayerEdMode::QueuedStamps;
	using FComposableCameraMeshLayerEdMode::DeferredStrokes;
	using FComposableCameraMeshLayerEdMode::QueuedStampIndex;
	using FComposableCameraMeshLayerEdMode::StrokeTask;
	using FComposableCameraMeshLayerEdMode::LastStrokeTickFrame;
	using FComposableCameraMeshLayerEdMode::bStrokeReleased;
	using FComposableCameraMeshLayerEdMode::Visualization;
	using FComposableCameraMeshLayerEdMode::EditingCheckpoint;
	using FComposableCameraMeshLayerEdMode::EditPreview;
	using FComposableCameraMeshLayerEdMode::AuthoringIndex;
	using FComposableCameraMeshLayerEdMode::StrokeCoverage;
	using FComposableCameraMeshLayerEdMode::DocumentBuild;
	using FComposableCameraMeshLayerEdMode::OpeningRegionCoverage;
	using FComposableCameraMeshLayerEdMode::OpeningRegionVisualization;
	using FComposableCameraMeshLayerEdMode::OpeningEditedRegions;
	using FComposableCameraMeshLayerEdMode::OpeningCellSize;
	using FComposableCameraMeshLayerEdMode::bOpeningIndexInstalled;
	using FComposableCameraMeshLayerEdMode::LastDocumentTickFrame;
	using FComposableCameraMeshLayerEdMode::LastRedrawFrame;
	using FComposableCameraMeshLayerEdMode::PendingRedrawFrames;
	using FComposableCameraMeshLayerEdMode::PreviewRevision;
	using FComposableCameraMeshLayerEdMode::bHistoricalPreview;
	using FComposableCameraMeshLayerEdMode::HoverHit;
	using FComposableCameraMeshLayerEdMode::LastHoverWorld;
	using FComposableCameraMeshLayerEdMode::LastHoverRayOrigin;
	using FComposableCameraMeshLayerEdMode::LastHoverRayDirection;
	using FComposableCameraMeshLayerEdMode::LastHoverLayerId;
	using FComposableCameraMeshLayerEdMode::LastHoverTraceChannel;
	using FComposableCameraMeshLayerEdMode::LastHoverMinNormalZ;
	using FComposableCameraMeshLayerEdMode::bHoverRayCacheValid;
	using FComposableCameraMeshLayerEdMode::ShapeStartHit;
	using FComposableCameraMeshLayerEdMode::ShapeLayerId;
	using FComposableCameraMeshLayerEdMode::ShapePoints;
	using FComposableCameraMeshLayerEdMode::ShapePreview;
	using FComposableCameraMeshLayerEdMode::ShapeStart;
	using FComposableCameraMeshLayerEdMode::ShapeEnd;
	using FComposableCameraMeshLayerEdMode::ShapeFeedback;
	using FComposableCameraMeshLayerEdMode::ShapeMeasurement;
	using FComposableCameraMeshLayerEdMode::bDrawingShape;
	using FComposableCameraMeshLayerEdMode::LastPaintWorldPosition;
	using FComposableCameraMeshLayerEdMode::bHasHoverHit;
	using FComposableCameraMeshLayerEdMode::bHasLastPaintPosition;
	using FComposableCameraMeshLayerEdMode::bPainting;
	using FComposableCameraMeshLayerEdMode::bDirty;
	using FComposableCameraMeshLayerEdMode::bVisualizationDirty;
	using FComposableCameraMeshLayerEdMode::bEditPreviewDirty;
	using FComposableCameraMeshLayerEdMode::bExiting;
};

#endif // WITH_DEV_AUTOMATION_TESTS
