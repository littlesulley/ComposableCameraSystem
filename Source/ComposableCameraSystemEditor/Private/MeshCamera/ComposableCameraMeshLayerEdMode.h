// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "EdMode.h"
#include "EditorUndoClient.h"
#include "ScopedTransaction.h"
#include "MeshCamera/ComposableCameraMeshLayerRendering.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "UObject/ObjectSaveContext.h"
#include "WorldPartition/WorldPartitionHandle.h"

class AComposableCameraMeshSurfaceStorageActor;
class FComposableCameraMeshLayerModeToolkit;
class UComposableCameraMeshLayerToolSettings;
class UComposableCameraMeshLayerSelection;
class UComposableCameraMeshProfile;
class ULevel;
class UWorld;
namespace UE::ComposableCamera::MeshEditor { class FMeshLayerEditPreview; class FMeshLayerAuthoringIndex; class FMeshLayerStrokeCoverage; class FMeshLayerDocumentBuild; }
namespace UE::ComposableCamera::MeshEditor { struct FEditPreviewCheckpoint; }
namespace UE::ComposableCamera::MeshEditor { struct FPreparedEditPreview; }
struct FComposableCameraMeshShapeCreationTask;
struct FComposableCameraMeshStrokeTask;
struct FComposableCameraMeshLiveShapeTask;
struct FComposableCameraMeshLiveShapeBase;
struct FComposableCameraMeshOtherLevelPreviews;
struct FCollisionQueryParams;
enum class EComposableCameraMeshDrawTool : uint8;

class FComposableCameraMeshLayerEdMode : public FEdMode, public FEditorUndoClient
{
public:
	struct FShapeOverlay
	{
		FGuid ShapeId;
		FGuid LayerId;
		FLinearColor LayerColor = FLinearColor(0.4f, 0.8f, 1.0f, 1.0f);
		TArray<FVector> Outline;
		TArray<FVector> Controls;
		int32 PrimaryControlCount = 0;
		bool bActiveLayer = true;
	};

	struct FStrokeStamp
	{
		FGuid LayerId;
		FVector Center = FVector::ZeroVector, Normal = FVector::UpVector;
		double Radius = 0.0, ProjectionDistance = 0.0, MinimumFloorNormalZ = 0.0;
		int32 Segments = 12;
		ECollisionChannel Channel = ECC_Visibility;
		bool bTraceComplex = true;
		bool bErase = false;
	};

	struct FDeferredStroke
	{
		TArray<FStrokeStamp> Stamps;
		FVector LastPosition = FVector::ZeroVector;
		bool bHasLastPosition = false, bReleased = false;
	};

	/** Weak-referenced probe hit snapshot so cached diagnostics never block GC or dangle on deleted assets/unloaded levels. */
	struct FProbeMatchedLayer
	{
		FGuid LayerId;
		FName LayerName = NAME_None;
		int32 LayerOrder = INDEX_NONE;
		int32 Priority = 0;
		TWeakObjectPtr<UComposableCameraMeshProfile> Profile;
		FVector SurfacePosition = FVector::ZeroVector;
		double VerticalDistance = 0.0;
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> StorageActor;

		static FProbeMatchedLayer FromQueryResult(const FComposableCameraMeshLayerQueryResult& QueryResult);
	};

	struct FProbeDiagnosticResult
	{
		bool bHasGroundHit = false;
		FVector GroundPoint = FVector::ZeroVector;
		FVector GroundNormal = FVector::UpVector;
		TArray<FProbeMatchedLayer> MatchedLayers;
		FGuid NearestRejectedLayerId;
		FName NearestRejectedLayerName = NAME_None;
		double NearestRejectedDistance = 0.0;
		FVector NearestRejectedSurfacePosition = FVector::ZeroVector;
		bool bHitDisabledLayerOnly = false;
		FName DisabledLayerName = NAME_None;
		FText SummaryText;

		void Reset()
		{
			bHasGroundHit = false;
			GroundPoint = FVector::ZeroVector;
			GroundNormal = FVector::UpVector;
			MatchedLayers.Reset();
			NearestRejectedLayerId.Invalidate();
			NearestRejectedLayerName = NAME_None;
			NearestRejectedDistance = 0.0;
			NearestRejectedSurfacePosition = FVector::ZeroVector;
			bHitDisabledLayerOnly = false;
			DisabledLayerName = NAME_None;
			SummaryText = FText::GetEmpty();
		}
	};

	static const FEditorModeID ModeId;
	FComposableCameraMeshLayerEdMode();
	virtual ~FComposableCameraMeshLayerEdMode() override;

	// ---- FEdMode / FEditorUndoClient ----
	virtual void Enter() override;
	virtual void Exit() override;
	virtual void Tick(FEditorViewportClient* ViewportClient, float DeltaTime) override;
	virtual bool UsesToolkits() const override { return true; }
	virtual bool UsesTransformWidget() const override { return false; }
	virtual bool InputKey(FEditorViewportClient* ViewportClient, FViewport* Viewport, FKey Key, EInputEvent Event) override;
	virtual bool MouseMove(FEditorViewportClient* ViewportClient, FViewport* Viewport, int32 X, int32 Y) override;
	virtual bool CapturedMouseMove(FEditorViewportClient* ViewportClient, FViewport* Viewport, int32 X, int32 Y) override;
	virtual bool LostFocus(FEditorViewportClient* ViewportClient, FViewport* Viewport) override;
	virtual void Render(const FSceneView* View, FViewport* Viewport, FPrimitiveDrawInterface* PDI) override;
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FComposableCameraMeshLayerEdMode"); }
	virtual void PostUndo(bool bSuccess) override;
	virtual void PostRedo(bool bSuccess) override { PostUndo(bSuccess); }

	// ---- Toolkit & selection ----
	UComposableCameraMeshLayerToolSettings* GetSettings() const { return Settings; }
	UComposableCameraMeshLayerSelection* GetSelectionEditor() const { return SelectionEditor; }
	bool HasSelectedShape() const;
	bool HasSelectedShapeErasures() const;
	void ClearSelectedShapeErasures();
	void DeleteSelectedShape();
	FText GetTargetLevelDisplayText() const;
	void HandleTargetLevelChanged();
	void HandlePreLevelRemovedFromWorld(ULevel* RemovedLevel, UWorld* InWorld);
	void HandleLevelRemovedFromWorld(ULevel* RemovedLevel, UWorld* InWorld);
	void HandleLevelAddedToWorld(ULevel* AddedLevel, UWorld* InWorld);
	void ReconcileTargetLevelVisibility();
	void HandlePackageSaved(const FString& PackageFileName, UPackage* SavedPackage, FObjectPostSaveContext SaveContext);
	void HandlePreBeginPIE(bool bIsSimulating);
	bool ApplyWorkingDataToLevel(bool bLeavingLevel = false);
	bool SaveWorkingData();
	bool CanDiscardWorkingData() const;
	bool DiscardWorkingData();
	bool IsDirty() const { return bDirty || bPendingSaveNeedsDiscard; }
	bool IsCreatingShapes() const { return !PendingShapes.IsEmpty(); }
	bool HasActiveTargetLevel() const;
	bool CanFlushTargetLevel() const;
	bool IsDocumentDetached() const { return bDocumentDetached; }
	bool IsTargetLevelLocked() const;
	FText GetStatusText() const;
	FText GetCompactSummaryText() const;
	FText GetDocumentInfoText() const;
	FText GetProbeDiagnosticText() const;
	const FProbeDiagnosticResult& GetLastProbeResult() const { return LastProbeResult; }
	void EvaluateProbeAtWorldHit(const FHitResult& GroundHit, double SurfaceTolerance, FProbeDiagnosticResult& OutResult) const;
	static FText GetToolInstructions(EComposableCameraMeshDrawTool Tool);
	void RequestCloseFromToolkit();
	void CancelInteraction();
	void ResetInteraction();
	void UnbindInternalDelegates();
	void UnbindLifecycleDelegates();
	void SetViewportRealtimeOverride(bool bEnable);
	UWorld* GetSafeWorld() const;
	void RefreshSelectionEditor();
	void BeforeSelectionEdit();
	void ApplySelectedLayer();
	void ApplySelectedShape(const FPropertyChangedEvent& Event);
	void HandleToolSettingsChanged();

	// ---- Document & preview pipeline ----
	FVector2D GetViewportFocusLocal2D(const FEditorViewportClient* PreferredClient = nullptr) const;
	void SyncCachedCoverageLayers();
	bool TryRetainCoverageForAppendedEmptyLayers();
	FComposableCameraMeshSurfaceEditorPreview PrepareSavePreview(bool& bOutReusedCoverage);
	void AdvanceDocumentPreview(const FVector2D& LocalFocus = FVector2D::ZeroVector, bool bWait = false);
	void AdvanceOtherLevelPreviews(FEditorViewportClient* ViewportClient);
	void ResetOtherLevelPreviews();
	void CancelDocumentBuild();
	void AdvanceOpeningRegions();
	void QueueOpeningRegion(const FBox2D& DirtyBounds);
	void PrepareUndo();
	void RememberPreview();
	const UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization& GetVisualization() const;
	void RetireEditingCheckpoint();
	bool UpdateCachedPreview(const FBox2D* DirtyBounds = nullptr);
	void UpdateEditPreview();
	void RefreshDocumentState();
	bool InitializeWorkingDocument();
	void DetachWorkingDocument();
	void CaptureSavedDocument();
	void RefreshPendingSaveState();
	void CleanupUnusedCreatedStorageActorIfClean();
	void MarkLayerDataDirty();
	void MarkTargetPackageDirtyForPendingEdits();
	bool NeedsFlushToStorageActor() const;
	AComposableCameraMeshSurfaceStorageActor* FindStorageActor() const;
	AComposableCameraMeshSurfaceStorageActor* FindOrCreateStorageActor();

	// ---- Brush & stroke pipeline ----
	void QueuePaintAtHover(FEditorViewportClient* ViewportClient);
	void AdvancePainting(int32 MaxOperations = MAX_int32, double TimeBudgetSeconds = 0.004, bool bUpdatePreview = true);
	void AdvanceStrokeCoverage(bool bFlush);
	void FinishStroke(bool bRevert = false, bool bKeepPreview = false);
	void BeginStroke();
	void StartDeferredStroke();
	void CaptureStrokeSourceBeforeErase();
	/** Resolve by owning Layer GUID, never by whichever row happens to be selected. */
	bool TraceLayerSurface(const UWorld& World, const FGuid& LayerId, const FVector& Start, const FVector& End,
		const FCollisionQueryParams& QueryParams, FHitResult& OutHit) const;
	bool UpdateHoverHit(FEditorViewportClient* ViewportClient, bool bForceTrace = false);
	void InvalidateHoverRayCache() { bHoverRayCacheValid = false; }
	bool PaintAtHover(FEditorViewportClient* ViewportClient);
	bool SubtractFreehandBrushOverlap(
		const FVector& WorldCenter,
		const FVector& TangentX,
		const FVector& TangentY,
		const FVector& WorldNormal,
		double Radius,
		int32 Segments,
		double Depth,
		const FGuid& LayerId,
		FBox2D* OutDirtyBounds = nullptr);
	bool AddProjectedBrushStamp(
		const FHitResult& CenterHit,
		const FGuid& LayerId,
		FBox2D* OutDirtyBounds = nullptr,
		bool* bOutSubtractedOverlap = nullptr,
		bool bDedupFreehandOverlap = true);
	bool EraseBrushStamp(const FHitResult& CenterHit, const FGuid& LayerId, FBox2D* OutDirtyBounds = nullptr);
	void RemoveOrphanedTriangles(bool bCompactUnusedVertices = true);

	// ---- Authored shape pipeline ----
	bool QueueShapeCreation(FComposableCameraMeshAuthoredShape Shape, UWorld* World);
	void AdvanceShapeCreation(bool bFlush = false);
	bool FlushPendingShapes();
	void CancelPendingShapes();
	void RetirePendingShape(int32 Index, bool bCleanupUnusedStorageActor = true);
	void RequestLiveShapePreview(FComposableCameraMeshAuthoredShape Shape);
	void AdvanceLiveShapePreview();
	void CancelLiveShapePreview();
	const UE::ComposableCamera::MeshEditor::FResolvedSurfaceLayerMesh& GetPendingShapePreview(int32 Index) const;
	void ApplyCreatedShape(FComposableCameraMeshSurfaceAuthoringData Data,
		UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization Resolved, const FGuid& ShapeId, bool bPartial,
		UE::ComposableCamera::MeshEditor::FPreparedEditPreview* Prepared = nullptr, bool bFull = true, bool bTransact = true);
	void BeginShape();
	void UpdateShapePreview();
	bool CommitShape(TConstArrayView<FVector2D> Outline);
	FVector GetShapePlanePosition(const FVector2D& Point) const;
	bool CommitEditedShape(FComposableCameraMeshAuthoredShape Shape, bool bTransact = true);
	void ApplyShapeGeometry(FComposableCameraMeshAuthoredShape Shape, FComposableCameraMeshSurfaceAuthoringData ShapeData, bool bTransact);
	void RebuildShapeOverlays();

protected:
	bool CanMutateWorkingDocument() const;

	TObjectPtr<UComposableCameraMeshLayerToolSettings> Settings;
	/** Nontransactional checkpoint; reflected Layer asset references remain GC-visible. */
	TObjectPtr<UComposableCameraMeshLayerToolSettings> SavedDocument;
	// Recycled editor modes can retain a locked level's unapplied edits while it stays loaded.
	struct FLockedLevelDraft
	{
		TObjectPtr<UComposableCameraMeshLayerToolSettings> Document;
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> Actor;
		uint64 ActorRevision = 0;
	};
	TMap<TWeakObjectPtr<ULevel>, FLockedLevelDraft> LockedDrafts;
	FDelegateHandle DraftWorldCleanupHandle;
	FDelegateHandle DraftLevelCleanupHandle;
	TObjectPtr<UComposableCameraMeshLayerSelection> SelectionEditor;
	TWeakObjectPtr<ULevel> TargetLevel;
	TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> StorageActor;
	/** Keeps a legacy spatially-loaded World Partition storage actor loaded while editing its Level. */
	mutable FWorldPartitionReference LoadedStorageActorRef;
	/** A failed package save can already have applied unsaved data to this actor. */
	TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> PendingSaveActor;
	bool bPendingSaveCreatedActor = false;
	bool bPendingSaveNeedsDiscard = false;
	FTransform AnchorTransform = FTransform::Identity;
	FGuid SavedRevision;
	FGuid LastAppliedRevision;
	TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> LastAppliedActor;
	uint64 LastAppliedActorRevision = 0;
	FGuid CurrentDocumentSessionId;
	FGuid SelectedShapeId;
	FComposableCameraMeshAuthoredShape EditShape;
	FVector2D EditDragStart = FVector2D::ZeroVector;
	FIntPoint EditPressMousePos = FIntPoint::ZeroValue;
	int32 EditControlIndex = INDEX_NONE;
	bool bEditingShape = false;
	bool bHasEditPressMousePos = false;
	bool bEditMovedPastDeadzone = false;
	FComposableCameraMeshAuthoredShape LiveShape;
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceLayerMesh LiveDraftFill;
	TUniquePtr<FComposableCameraMeshLiveShapeTask> LiveShapeTask;
	TSharedPtr<const FComposableCameraMeshLiveShapeBase, ESPMode::ThreadSafe> LiveShapeBase;
	bool bLiveShapeRequested = false, bLiveShapeVisible = false;
	FBox2D LivePublishedBounds = FBox2D(ForceInit);
	uint64 LastLiveShapeTickFrame = MAX_uint64;
	TArray<FShapeOverlay> ShapeOverlays;
	TArray<TUniquePtr<FComposableCameraMeshShapeCreationTask>> PendingShapes;
	uint64 LastShapeTickFrame = MAX_uint64;
	TUniquePtr<FScopedTransaction> StrokeTransaction;
	FComposableCameraMeshSurfaceAuthoringData StrokeStartData;
	int32 StrokeStartVertices = 0, StrokeStartIndices = 0, StrokeStartShapeIds = 0;
	bool bStrokeSourceSnapshot = false;
	FGuid StrokeStartRevision;
	TArray<FStrokeStamp> QueuedStamps;
	TArray<FDeferredStroke> DeferredStrokes;
	int32 QueuedStampIndex = 0;
	TUniquePtr<FComposableCameraMeshStrokeTask> StrokeTask;
	uint64 LastStrokeTickFrame = MAX_uint64;
	bool bStrokeReleased = false;
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization Visualization;
	TSharedPtr<const UE::ComposableCamera::MeshEditor::FEditPreviewCheckpoint, ESPMode::ThreadSafe> EditingCheckpoint;
	TUniquePtr<UE::ComposableCamera::MeshEditor::FMeshLayerEditPreview> EditPreview;
	TUniquePtr<UE::ComposableCamera::MeshEditor::FMeshLayerAuthoringIndex> AuthoringIndex;
	TUniquePtr<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage> StrokeCoverage;
	TUniquePtr<UE::ComposableCamera::MeshEditor::FMeshLayerDocumentBuild> DocumentBuild;
	TUniquePtr<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage> OpeningRegionCoverage;
	UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization OpeningRegionVisualization;
	TSet<FIntPoint> OpeningEditedRegions;
	TSet<FIntPoint> OpeningPublishedRegions;
	struct FCachedCoverageLayer
	{
		FGuid LayerId;
		int32 Priority = 0;
		bool bEnabled = true;
	};
	TArray<FCachedCoverageLayer> CachedCoverageLayers;
	int32 CachedCoverageIndicesNum = 0;
	int32 CachedCoverageVerticesNum = 0;
	int32 CachedCoverageShapesNum = 0;
	double OpeningCellSize = 10.0;
	bool bOpeningIndexInstalled = false;
	uint64 LastDocumentTickFrame = MAX_uint64;
	uint64 LastRedrawFrame = MAX_uint64;
	int32 PendingRedrawFrames = 0;
	FGuid PreviewRevision;
	bool bHistoricalPreview = false;
	FHitResult HoverHit;
	TWeakObjectPtr<const UWorld> LastHoverWorld;
	FVector LastHoverRayOrigin = FVector::ZeroVector;
	FVector LastHoverRayDirection = FVector::ZeroVector;
	FGuid LastHoverLayerId;
	ECollisionChannel LastHoverTraceChannel = ECC_MAX;
	bool bLastHoverTraceComplex = true;
	double LastHoverMinNormalZ = -2.0;
	bool bHoverRayCacheValid = false;
	FHitResult ShapeStartHit;
	FGuid ShapeLayerId;
	TArray<FVector2D> ShapePoints;
	TArray<FVector2D> ShapePreview;
	FVector2D ShapeStart = FVector2D::ZeroVector;
	FVector2D ShapeEnd = FVector2D::ZeroVector;
	double ShapeMinLocalZ = 0.0;
	double ShapeMaxLocalZ = 0.0;
	FText ShapeFeedback;
	FText ShapeMeasurement;
	bool bDrawingShape = false;
	bool bEditHasValidFloorMove = false;
	bool bShapeHasValidFloorEndpoint = false;
	FVector LastPaintWorldPosition = FVector::ZeroVector;
	bool bHasHoverHit = false;
	bool bHasLastPaintPosition = false;
	bool bPainting = false;
	bool bDirty = false;
	bool bVisualizationDirty = true;
	bool bEditPreviewDirty = true;
	bool bDocumentDetached = false;
	bool bInLevelRemovalCallback = false;
	bool bReconcilingTargetLevelVisibility = false;
	bool bExiting = false;
	FDelegateHandle PreSaveWorldHandle;
	FDelegateHandle PreSaveExternalActorsHandle;
	FDelegateHandle PrepareWorldsForExplicitSaveHandle;
	FDelegateHandle PackageSavedHandle;
	FDelegateHandle PreBeginPIEHandle;
	FDelegateHandle NewCurrentLevelHandle;
	FDelegateHandle PreLevelRemovedHandle;
	FDelegateHandle LevelRemovedHandle;
	FDelegateHandle LevelAddedHandle;
	FDelegateHandle LevelActorListChangedHandle;
	mutable FComposableCameraMeshSurfaceRuntimeData ProbeRuntimeCache;
	mutable FGuid ProbeCacheRevision;
	FProbeDiagnosticResult LastProbeResult;
	TUniquePtr<FComposableCameraMeshOtherLevelPreviews> OtherLevelPreviews;
};
