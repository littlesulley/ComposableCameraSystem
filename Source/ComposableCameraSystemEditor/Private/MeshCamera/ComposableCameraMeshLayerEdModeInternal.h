// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h"
#include "MeshCamera/ComposableCameraMeshLayerDocumentBuild.h"
#include "MeshCamera/ComposableCameraMeshLayerEditPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerEditWork.h"
#include "MeshCamera/ComposableCameraMeshLayerPIEPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerPreviewBuild.h"
#include "MeshCamera/ComposableCameraMeshLayerRendering.h"
#include "MeshCamera/ComposableCameraMeshLayerSavedPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerShapes.h"
#include "MeshCamera/ComposableCameraMeshLayerStrokeCoverage.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include <atomic>

struct FComposableCameraMeshOtherLevelPreviewEntry
{
	UE::ComposableCamera::MeshEditor::FPreviewGeometryBuild Build;
	TArray<UE::ComposableCamera::MeshEditor::FNativePreviewLayerMesh> ReadyMeshes;
	TWeakObjectPtr<AActor> PreviewActor;
	int32 NextMesh = 0;
	uint64 LastSeenFrame = MAX_uint64;
	uint64 DataRevision = 0;
};

struct FComposableCameraMeshOtherLevelPreviews
{
	TMap<TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>, FComposableCameraMeshOtherLevelPreviewEntry> Entries;
	TArray<TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>> WorkOrder;
	int32 NextPublicationJob = 0;
	uint64 LastTickFrame = MAX_uint64;
};

struct FComposableCameraMeshShapeCreationResult
{
	FComposableCameraMeshSurfaceAuthoringData Data;
	UE::ComposableCamera::MeshEditor::FMeshLayerAuthoringIndex Index;
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization Visualization;
	UE::ComposableCamera::MeshEditor::FPreparedEditPreview Prepared;
	bool bFull = false;
};

struct FComposableCameraMeshShapeCreationTask
{
	FComposableCameraMeshAuthoredShape Shape;
	TWeakObjectPtr<UWorld> World;
	UE::ComposableCamera::MeshEditor::FProjectedShapeBuild Build;
	FComposableCameraMeshSurfaceAuthoringData Geometry;
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceLayerMesh Preview;
	TFuture<FComposableCameraMeshShapeCreationResult> Future;
	FGuid BaseRevision;
	bool bPartial = false;
	TSharedRef<std::atomic<bool>, ESPMode::ThreadSafe> Alive = MakeShared<std::atomic<bool>, ESPMode::ThreadSafe>(true);
	~FComposableCameraMeshShapeCreationTask() { Alive->store(false, std::memory_order_relaxed); }
};

struct FComposableCameraMeshStrokeTask
{
	enum class EPhase : uint8 { Project, Erase };
	FComposableCameraMeshLayerEdMode::FStrokeStamp Stamp;
	UE::ComposableCamera::MeshEditor::FProjectedShapeBuild Projection;
	UE::ComposableCamera::MeshEditor::FEraseGeometryBuild Erase;
	FBox2D DirtyBounds = FBox2D(ForceInit);
	FVector TangentX, TangentY;
	EPhase Phase = EPhase::Project;
	int32 FirstAddedTriangle = INDEX_NONE;
};

struct FComposableCameraMeshLiveShapeBase
{
	FComposableCameraMeshSurfaceAuthoringData Source;
	TSharedPtr<const UE::ComposableCamera::MeshEditor::FEditPreviewCheckpoint, ESPMode::ThreadSafe> Checkpoint;
	FGuid Revision;
	bool bAppendOnlyNewShape = false;
};

struct FComposableCameraMeshLiveShapeTask
{
	FComposableCameraMeshAuthoredShape Shape;
	UE::ComposableCamera::MeshEditor::FProjectedShapeBuild Projection;
	TFuture<UE::ComposableCamera::MeshEditor::FPreparedEditPreview> Future;
	TSharedRef<std::atomic_bool, ESPMode::ThreadSafe> Alive = MakeShared<std::atomic_bool, ESPMode::ThreadSafe>(true);
	~FComposableCameraMeshLiveShapeTask() { Alive->store(false, std::memory_order_relaxed); }
};
