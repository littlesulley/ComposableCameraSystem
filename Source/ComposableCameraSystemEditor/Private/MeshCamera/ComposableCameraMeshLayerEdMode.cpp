// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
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

const FEditorModeID FComposableCameraMeshLayerEdMode::ModeId =
	TEXT("EM_ComposableCameraMeshLayers");

struct HComposableCameraMeshShapeControl : public HHitProxy
{
	DECLARE_HIT_PROXY();
	FGuid ShapeId;
	int32 ControlIndex;
	HComposableCameraMeshShapeControl(const FGuid& InId, int32 InIndex)
		: HHitProxy(HPP_UI), ShapeId(InId), ControlIndex(InIndex) {}
};
IMPLEMENT_HIT_PROXY(HComposableCameraMeshShapeControl, HHitProxy);

FComposableCameraMeshLayerEdMode::FComposableCameraMeshLayerEdMode()
	: EditPreview(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerEditPreview>()),
	  AuthoringIndex(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerAuthoringIndex>()),
	  StrokeCoverage(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage>()),
	  DocumentBuild(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerDocumentBuild>()),
	  OpeningRegionCoverage(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage>())
{ StrokeCoverage->EnablePreparedPreview(); OpeningRegionCoverage->EnableRegionOnlyPreview(); }
FComposableCameraMeshLayerEdMode::~FComposableCameraMeshLayerEdMode() { RetireEditingCheckpoint(); }

void FComposableCameraMeshLayerEdMode::Tick(FEditorViewportClient* ViewportClient, float DeltaTime)
{
	FEdMode::Tick(ViewportClient, DeltaTime);
	bool bAdvanced = false;
	if (LastDocumentTickFrame != GFrameCounter && (bVisualizationDirty || bEditPreviewDirty || DocumentBuild->HasPending()))
	{
		LastDocumentTickFrame = GFrameCounter;
		const FVector LocalView = AnchorTransform.InverseTransformPosition(ViewportClient ? ViewportClient->GetViewLocation() : FVector::ZeroVector);
		AdvanceDocumentPreview(FVector2D(LocalView.X, LocalView.Y));
		bAdvanced = true;
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	if ((bPainting || StrokeCoverage->HasPending() || EditPreview->HasQueuedUpdates()) && LastStrokeTickFrame != GFrameCounter)
	{
		LastStrokeTickFrame = GFrameCounter;
		AdvancePainting();
		bAdvanced = true;
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	// Multiple viewports tick the same mode. Spend the projection budget once.
	if (!PendingShapes.IsEmpty() && LastShapeTickFrame != GFrameCounter)
	{
		LastShapeTickFrame = GFrameCounter;
		AdvanceShapeCreation();
		bAdvanced = true;
	}
	RememberPreview();
	if ((bLiveShapeRequested || LiveShapeTask) && LastLiveShapeTickFrame != GFrameCounter)
	{
		LastLiveShapeTickFrame = GFrameCounter; AdvanceLiveShapePreview(); bAdvanced = true;
	}
	if (bAdvanced) { PendingRedrawFrames = 2; }
	if (PendingRedrawFrames > 0 && LastRedrawFrame != GFrameCounter)
	{
		LastRedrawFrame = GFrameCounter;
		if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
		if (!bAdvanced) { --PendingRedrawFrames; }
	}
}

void FComposableCameraMeshLayerEdMode::Enter()
{
	FEdMode::Enter();
	FComposableCameraMeshLayerTool::NotifyEditModeChanged(true);
	bExiting = false;

	Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional);
	Settings->OnBeforeEdit.BindRaw(this, &FComposableCameraMeshLayerEdMode::ResetInteraction);
	Settings->OnLayerDataChanged.BindRaw(this, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);
	Settings->OnToolSettingsChanged.BindRaw(this, &FComposableCameraMeshLayerEdMode::HandleToolSettingsChanged);
	SelectionEditor->OnBeforeEdit.BindRaw(this, &FComposableCameraMeshLayerEdMode::BeforeSelectionEdit);
	SelectionEditor->OnLayerEdited.BindRaw(this, &FComposableCameraMeshLayerEdMode::ApplySelectedLayer);
	SelectionEditor->OnShapeEdited.BindRaw(this, &FComposableCameraMeshLayerEdMode::ApplySelectedShape);
	if (!InitializeWorkingDocument())
	{
		RequestDeletion();
		return;
	}
	if (GEditor) { GEditor->RegisterForUndo(this); }
	RefreshSelectionEditor();

	if (!Toolkit.IsValid())
	{
		Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(this);
		Toolkit->Init(Owner->GetToolkitHost());
	}
}

void FComposableCameraMeshLayerEdMode::Exit()
{
	bExiting = true;
	CancelInteraction();
	CancelDocumentBuild(); StrokeCoverage->Cancel();
	RetireEditingCheckpoint();
	EditPreview->Reset();
	AuthoringIndex->Reset();
	if (GEditor) { GEditor->UnregisterForUndo(this); }
	if (IsDirty())
	{
		const EAppReturnType::Type Response = FMessageDialog::Open(
			EAppMsgType::YesNo,
			LOCTEXT("SaveBeforeExit", "Mesh Camera Layer data changed. Save before closing the tool?"));
		if (Response == EAppReturnType::Yes)
		{
			SaveWorkingData();
		}
	}

	if (Toolkit.IsValid())
	{
		FToolkitManager::Get().CloseToolkit(Toolkit.ToSharedRef());
		Toolkit.Reset();
	}

	if (Settings)
	{
		Settings->OnBeforeEdit.Unbind();
		Settings->OnLayerDataChanged.Unbind();
		Settings->OnToolSettingsChanged.Unbind();
		Settings = nullptr;
	}
	if (SelectionEditor)
	{
		SelectionEditor->OnBeforeEdit.Unbind();
		SelectionEditor->OnLayerEdited.Unbind();
		SelectionEditor->OnShapeEdited.Unbind();
		SelectionEditor = nullptr;
	}

	bPainting = false;
	bHasHoverHit = false;
	SavedDocument = nullptr;
	PendingSaveActor.Reset();
	bPendingSaveCreatedActor = false;
	bPendingSaveNeedsDiscard = false;
	Visualization.Reset();
	FEdMode::Exit();
	FComposableCameraMeshLayerTool::NotifyEditModeChanged(false);
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports();
	}
}

void FComposableCameraMeshLayerEdMode::RequestCloseFromToolkit()
{
	if (!bExiting)
	{
		RequestDeletion();
	}
}

void FComposableCameraMeshLayerEdMode::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(Settings);
	Collector.AddReferencedObject(SavedDocument);
	Collector.AddReferencedObject(SelectionEditor);
	FEdMode::AddReferencedObjects(Collector);
}


bool FComposableCameraMeshLayerEdMode::InputKey(
	FEditorViewportClient* ViewportClient,
	FViewport* Viewport,
	FKey Key,
	EInputEvent Event)
{
	if (Event == IE_Pressed && ViewportClient && ViewportClient->IsCtrlPressed()
		&& (Key == EKeys::Z || Key == EKeys::Y))
	{
		if (Key == EKeys::Z && !ViewportClient->IsShiftPressed())
		{
			if (!DeferredStrokes.IsEmpty()) { DeferredStrokes.Pop(); return true; }
			if (!PendingShapes.IsEmpty())
			{
				RetirePendingShape(PendingShapes.Num() - 1);
				if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
				return true;
			}
			if (bDrawingShape || bEditingShape || bLiveShapeRequested || LiveShapeTask || bLiveShapeVisible)
			{ ResetInteraction(); return true; }
			// Undo the current uncommitted stroke without first projecting/meshing its backlog.
			if (bPainting && (StrokeTask || QueuedStampIndex < QueuedStamps.Num())) { FinishStroke(true); return true; }
		}
		PrepareUndo();
		if (GEditor)
		{
			if (Key == EKeys::Y || ViewportClient->IsShiftPressed()) { GEditor->RedoTransaction(); }
			else { GEditor->UndoTransaction(); }
		}
		return true;
	}
	if (Event == IE_Pressed && Key == EKeys::Delete && HasSelectedShape())
	{
		DeleteSelectedShape();
		return true;
	}
	if (Event == IE_Pressed && (bDrawingShape || bPainting || bEditingShape || IsCreatingShapes())
		&& (Key == EKeys::Escape || Key == EKeys::RightMouseButton))
	{
		FinishStroke(true);
		CancelInteraction();
		return true;
	}
	if (Settings && bDrawingShape && Settings->Tool == EComposableCameraMeshDrawTool::Polygon)
	{
		if (Key == EKeys::Enter && Event == IE_Pressed)
		{
			CommitShape(ShapePoints);
			return true;
		}
		if (Key == EKeys::BackSpace && Event == IE_Pressed)
		{
			ShapeFeedback = FText::GetEmpty();
			ShapePoints.Pop(EAllowShrinking::No);
			if (ShapePoints.IsEmpty()) { CancelInteraction(); }
			else { UpdateShapePreview(); }
			return true;
		}
		if (Key == EKeys::LeftMouseButton && Event == IE_DoubleClick && ViewportClient && !ViewportClient->IsAltPressed())
		{
			CommitShape(ShapePoints);
			return true;
		}
	}
	// Always finish captured input, even when Alt becomes pressed during the drag.
	if (Key == EKeys::LeftMouseButton && Event == IE_Released)
	{
		if (!DeferredStrokes.IsEmpty() && !DeferredStrokes.Last().bReleased)
		{ DeferredStrokes.Last().bReleased = true; return true; }
		if (bEditingShape)
		{
			UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
			UpdateEditPreview();
			if (bHasHoverHit) { QueueShapeCreation(EditShape, GetWorld()); }
			ResetInteraction();
			return true;
		}
		if (bPainting)
		{
			bStrokeReleased = true;
			if (!StrokeTask && QueuedStampIndex >= QueuedStamps.Num()) { FinishStroke(false, true); }
			return true;
		}
		if (bDrawingShape && Settings)
		{
			if (Settings->Tool != EComposableCameraMeshDrawTool::Polygon)
			{
				UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
				UpdateShapePreview();
				if (bHasHoverHit) { CommitShape(ShapePreview); }
				else { ShapeFeedback = LOCTEXT("ShapeMissingEndpoint", "Release over a valid floor to create the shape."); }
				ResetInteraction();
			}
			return true;
		}
	}
	if (Key == EKeys::LeftMouseButton && ViewportClient && !ViewportClient->IsAltPressed())
	{
		if (Event == IE_Pressed && Settings)
		{
			UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
			if (Settings->Tool == EComposableCameraMeshDrawTool::Select)
			{
				FGuid Picked;
				int32 Control = INDEX_NONE;
				if (Viewport)
				{
					HHitProxy* Hit = Viewport->GetHitProxy(Viewport->GetMouseX(), Viewport->GetMouseY());
					if (Hit && Hit->IsA(HComposableCameraMeshShapeControl::StaticGetType()))
					{
						const auto* ShapeHit = static_cast<HComposableCameraMeshShapeControl*>(Hit);
						Picked = ShapeHit->ShapeId;
						Control = ShapeHit->ControlIndex;
					}
				}
				if (!Picked.IsValid())
				{
					const FViewportCursorLocation Cursor = ViewportClient->GetCursorWorldLocationFromMousePos();
					Picked = UE::ComposableCamera::MeshEditor::FindShapeOnRay(Settings->WorkingData, Settings->GetActiveLayerId(),
						AnchorTransform.InverseTransformPosition(Cursor.GetOrigin()), AnchorTransform.InverseTransformVector(Cursor.GetDirection()).GetSafeNormal());
				}
				SelectedShapeId = Picked;
				RefreshSelectionEditor();
				if (const FComposableCameraMeshAuthoredShape* Shape = Settings->WorkingData.Shapes.FindByPredicate(
					[Picked](const auto& Item) { return Item.ShapeId == Picked; }))
				{
					if (bHasHoverHit)
					{
						EditShape = *Shape;
						EditControlIndex = Control;
						const FVector LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
						EditDragStart = FVector2D(LocalHit.X, LocalHit.Y);
						bEditingShape = true;
						UE::ComposableCamera::MeshEditor::BuildShapeOutline(EditShape, ShapePreview);
					}
				}
				return true;
			}
			if (Settings->Tool == EComposableCameraMeshDrawTool::Brush || Settings->Tool == EComposableCameraMeshDrawTool::Erase)
			{
				BeginStroke();
				if (bPainting) { QueuePaintAtHover(ViewportClient); }
			}
			else if (bHasHoverHit && Settings->GetActiveLayerId().IsValid())
			{
				if (!bDrawingShape) { BeginShape(); }
				else if (Settings->Tool == EComposableCameraMeshDrawTool::Polygon)
				{
					UpdateShapePreview();
					if (ShapePoints.Num() >= 3 && ShapeEnd.Equals(ShapePoints[0], 0.001)) { CommitShape(ShapePoints); }
					else if (!ShapeEnd.Equals(ShapePoints.Last(), 0.001) && ShapePoints.Num() < 256) { ShapeFeedback = FText::GetEmpty(); ShapePoints.Add(ShapeEnd); UpdateShapePreview(); }
					else if (ShapePoints.Num() >= 256) { ShapeFeedback = LOCTEXT("PolygonPointLimit", "Polygon supports up to 256 vertices. Finish this shape before starting another."); }
				}
			}
			return true;
		}
	}

	return FEdMode::InputKey(ViewportClient, Viewport, Key, Event);
}

bool FComposableCameraMeshLayerEdMode::MouseMove(
	FEditorViewportClient* ViewportClient,
	FViewport* Viewport,
	int32 X,
	int32 Y)
{
	const bool bNeedsHoverPreview = bEditingShape
		|| bDrawingShape
		|| (bPainting && (!bStrokeReleased || !DeferredStrokes.IsEmpty()))
		|| (Settings && (Settings->Tool == EComposableCameraMeshDrawTool::Brush || Settings->Tool == EComposableCameraMeshDrawTool::Erase));
	if (bNeedsHoverPreview)
	{
		UpdateHoverHit(ViewportClient, /*bForceTrace=*/false);
	}
	if (bEditingShape)
	{
		UpdateEditPreview();
		return true;
	}
	if (bDrawingShape)
	{
		UpdateShapePreview();
		return true;
	}
	if (bPainting && (!bStrokeReleased || !DeferredStrokes.IsEmpty()))
	{
		QueuePaintAtHover(ViewportClient);
		return true;
	}
	return false;
}

bool FComposableCameraMeshLayerEdMode::CapturedMouseMove(
	FEditorViewportClient* ViewportClient,
	FViewport* Viewport,
	int32 X,
	int32 Y)
{
	return MouseMove(ViewportClient, Viewport, X, Y);
}

bool FComposableCameraMeshLayerEdMode::LostFocus(FEditorViewportClient* ViewportClient, FViewport* Viewport)
{
	// A released region keeps completing when focus moves to another panel.
	ResetInteraction();
	return FEdMode::LostFocus(ViewportClient, Viewport);
}

bool FComposableCameraMeshLayerEdMode::TraceLayerSurface(const UWorld& World, const FGuid& LayerId,
	const FVector& Start, const FVector& End, const FCollisionQueryParams& QueryParams, FHitResult& OutHit) const
{
	if (!Settings || !LayerId.IsValid()) { return false; }
	const auto* Layer = Settings->Layers.FindByPredicate([&LayerId](const auto& Item) { return Item.LayerId == LayerId; });
	return Layer && Layer->TraceChannel.GetValue() < ECC_OverlapAll_Deprecated
		&& World.LineTraceSingleByChannel(OutHit, Start, End, Layer->TraceChannel.GetValue(), QueryParams);
}

bool FComposableCameraMeshLayerEdMode::UpdateHoverHit(FEditorViewportClient* ViewportClient, bool bForceTrace)
{
	const UWorld* World = GetWorld();
	if (!ViewportClient || !World || !Settings)
	{
		bHasHoverHit = false;
		bHoverRayCacheValid = false;
		return false;
	}

	const FGuid ActiveLayerId = Settings->GetActiveLayerId();
	const auto* ActiveLayer = ActiveLayerId.IsValid()
		? Settings->Layers.FindByPredicate([&ActiveLayerId](const auto& Item) { return Item.LayerId == ActiveLayerId; })
		: nullptr;
	const ECollisionChannel TraceChannel = ActiveLayer ? ActiveLayer->TraceChannel.GetValue() : ECC_MAX;
	const FViewportCursorLocation Cursor = ViewportClient->GetCursorWorldLocationFromMousePos();

	if (!bForceTrace
		&& bHoverRayCacheValid
		&& LastHoverWorld.Get() == World
		&& LastHoverLayerId == ActiveLayerId
		&& LastHoverTraceChannel == TraceChannel
		&& FMath::IsNearlyEqual(LastHoverMinNormalZ, Settings->MinimumFloorNormalZ)
		&& Cursor.GetOrigin().Equals(LastHoverRayOrigin, 0.01)
		&& Cursor.GetDirection().Equals(LastHoverRayDirection, 1e-6))
	{
		return bHasHoverHit;
	}

	bHasHoverHit = false;
	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerBrush), true);
	QueryParams.bTraceComplex = true;
	if (AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get())
	{
		QueryParams.AddIgnoredActor(Actor);
	}

	bHasHoverHit = TraceLayerSurface(*World, ActiveLayerId,
		Cursor.GetOrigin(),
		Cursor.GetOrigin() + Cursor.GetDirection() * HALF_WORLD_MAX,
		QueryParams, HoverHit);
	const FVector DocumentUp = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	if (bHasHoverHit
		&& FVector::DotProduct(HoverHit.ImpactNormal, DocumentUp) < Settings->MinimumFloorNormalZ)
	{
		bHasHoverHit = false;
	}

	LastHoverWorld = World;
	LastHoverRayOrigin = Cursor.GetOrigin();
	LastHoverRayDirection = Cursor.GetDirection();
	LastHoverLayerId = ActiveLayerId;
	LastHoverTraceChannel = TraceChannel;
	LastHoverMinNormalZ = Settings->MinimumFloorNormalZ;
	bHoverRayCacheValid = true;

	ViewportClient->Invalidate(false, false);
	return bHasHoverHit;
}

void FComposableCameraMeshLayerEdMode::CancelInteraction()
{
	// Workers own plain snapshots, never the mode, Settings or World. Discarding
	// their future does not wait, and no cancelled result can write the document.
	CancelPendingShapes();
	ResetInteraction();
}

void FComposableCameraMeshLayerEdMode::ResetInteraction()
{
	CancelLiveShapePreview();
	FinishStroke();
	RememberPreview();
	bEditingShape = false;
	bDrawingShape = false;
	bPainting = false;
	bHasLastPaintPosition = false;
	ShapeLayerId.Invalidate();
	ShapePoints.Reset();
	ShapePreview.Reset();
	ShapeMeasurement = FText::GetEmpty();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}


void FComposableCameraMeshLayerEdMode::HandleToolSettingsChanged()
{
	// Released regions captured their own options. Changing tools cancels only
	// the active drag, so a queued Rectangle survives switching to Circle/Select.
	ResetInteraction();
	RebuildShapeOverlays();
	RefreshSelectionEditor();
}

void FComposableCameraMeshLayerEdMode::BeforeSelectionEdit()
{
	// Repeated Details notifications belong to the same drag. Retain its immutable base.
	if (!LiveShapeBase && !bLiveShapeRequested) { ResetInteraction(); }
	if (Settings) { Settings->Modify(); }
}

void FComposableCameraMeshLayerEdMode::ApplySelectedLayer()
{
	if (!Settings || !SelectionEditor || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)) { return; }
	const auto Previous = Settings->Layers[Settings->ActiveLayerIndex];
	const FGuid LayerId = Settings->GetActiveLayerId();
	Settings->Layers[Settings->ActiveLayerIndex] = SelectionEditor->Layer;
	Settings->Layers[Settings->ActiveLayerIndex].LayerId = LayerId;
	const auto& Current = Settings->Layers[Settings->ActiveLayerIndex];
	if (!FComposableCameraMeshLayerDefinition::StaticStruct()->CompareScriptStruct(&Previous, &Current, 0))
	{
		if (Previous.bEnabled != Current.bEnabled) { Settings->NotifyLayerDataChanged(); }
		else
		{
			// Name/Profile/Channel are prospective metadata. Color changes only the render parameter.
			const FGuid PreviousRevision = Settings->DocumentRevision;
			Settings->TouchDocument(); bDirty = Settings->DocumentRevision != SavedRevision;
			EditPreview->UpdateLayerAppearance(Settings->Layers);
			DocumentBuild->RetagRevision(Settings->DocumentRevision);
			// Metadata can alias a current snapshot, but cannot make source captured
			// before another edit/deletion current again. Stale tasks must still rebase.
			for (auto& Task : PendingShapes)
			{ if (Task->BaseRevision == PreviousRevision) { Task->BaseRevision = Settings->DocumentRevision; } }
			if (Previous.TraceChannel != Current.TraceChannel) { CancelPendingShapes(); }
			if (!bVisualizationDirty && !bEditPreviewDirty && !StrokeCoverage->HasPending())
			{ PreviewRevision = Settings->DocumentRevision; RememberPreview(); }
			if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
		}
	}
	// Keep the active color picker/slider and its single property transaction alive.
	if (Toolkit.IsValid() && !SelectionEditor->bInteractiveChange)
	{ StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument(); }
}

void FComposableCameraMeshLayerEdMode::RefreshSelectionEditor()
{
	if (!Settings || !SelectionEditor) { return; }
	if (Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)) { SelectionEditor->Layer = Settings->Layers[Settings->ActiveLayerIndex]; }
	SelectionEditor->bHasShape = HasSelectedShape();
	if (SelectionEditor->bHasShape)
	{
		const FComposableCameraMeshAuthoredShape& Shape = *Settings->WorkingData.Shapes.FindByPredicate(
			[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
		SelectionEditor->ShapeType = Shape.Type;
		SelectionEditor->Position = FVector2D::ZeroVector;
		for (const FVector2D& Point : Shape.ControlPoints) { SelectionEditor->Position += Point; }
		if (!Shape.ControlPoints.IsEmpty()) { SelectionEditor->Position /= Shape.ControlPoints.Num(); }
		if (Shape.Type == EComposableCameraMeshShapeType::Rectangle && Shape.ControlPoints.Num() == 2)
		{
			const FVector2D Delta = Shape.ControlPoints[1] - Shape.ControlPoints[0];
			SelectionEditor->Size = FVector2D(FMath::Abs(Delta.X), FMath::Abs(Delta.Y));
		}
		else if (Shape.Type == EComposableCameraMeshShapeType::Circle && Shape.ControlPoints.Num() == 2)
		{
			SelectionEditor->Position = Shape.ControlPoints[0];
			SelectionEditor->Radius = (Shape.ControlPoints[1] - Shape.ControlPoints[0]).Size();
		}
		SelectionEditor->Vertices = Shape.ControlPoints;
	}
	if (Toolkit.IsValid()) { StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails(); }
}

void FComposableCameraMeshLayerEdMode::ApplySelectedShape(const FPropertyChangedEvent& Event)
{
	if (!HasSelectedShape() || !SelectionEditor) { return; }
	FComposableCameraMeshAuthoredShape Shape = *Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
	const FName Name = Event.MemberProperty ? Event.MemberProperty->GetFName() : Event.GetPropertyName();
	if (Name == GET_MEMBER_NAME_CHECKED(UComposableCameraMeshLayerSelection, Position))
	{
		FVector2D PreviousPosition = Shape.Type == EComposableCameraMeshShapeType::Circle ? Shape.ControlPoints[0] : FVector2D::ZeroVector;
		if (Shape.Type != EComposableCameraMeshShapeType::Circle)
		{
			for (const auto& Point : Shape.ControlPoints) { PreviousPosition += Point; }
			PreviousPosition /= Shape.ControlPoints.Num();
		}
		for (auto& Point : Shape.ControlPoints) { Point += SelectionEditor->Position - PreviousPosition; }
	}
	else if (Shape.Type == EComposableCameraMeshShapeType::Rectangle)
	{
		Shape.ControlPoints = {SelectionEditor->Position - SelectionEditor->Size * 0.5, SelectionEditor->Position + SelectionEditor->Size * 0.5};
	}
	else if (Shape.Type == EComposableCameraMeshShapeType::Circle)
	{
		Shape.ControlPoints[1] = Shape.ControlPoints[0] + (Shape.ControlPoints[1] - Shape.ControlPoints[0]).GetSafeNormal() * SelectionEditor->Radius;
	}
	else { Shape.ControlPoints = SelectionEditor->Vertices; }
	// Interactive changes stay native; completion commits source in the shape task's transaction.
	if (SelectionEditor->bInteractiveChange) { RequestLiveShapePreview(MoveTemp(Shape)); }
	else { CancelLiveShapePreview(); QueueShapeCreation(MoveTemp(Shape), GetWorld()); }
}


void FComposableCameraMeshLayerEdMode::Render(
	const FSceneView* View,
	FViewport* Viewport,
	FPrimitiveDrawInterface* PDI)
{
	FEdMode::Render(View, Viewport, PDI);
	// Rendering only submits existing fill/controls. Full document resolution and
	// publication progress in Tick, including when the camera remains stationary.
	if (Settings && !bVisualizationDirty && !DocumentBuild->HasPending()
		&& !StrokeTask && !StrokeCoverage->HasPending() && !EditPreview->HasQueuedUpdates())
	{
		// Retain the original path if publication is unavailable (e.g. a tearing-down Level).
		if (!EditPreview->IsReadyFor(TargetLevel.Get()))
		{
			UE::ComposableCamera::MeshEditor::DrawVisualization(PDI, AnchorTransform, GetVisualization(), Settings->Layers);
		}
	}
	if (Settings)
	{
		if (!LiveDraftFill.Indices.IsEmpty()) { UE::ComposableCamera::MeshEditor::DrawShapePreview(PDI, AnchorTransform, LiveDraftFill); }
		for (int32 Index = 0; Index < PendingShapes.Num(); ++Index)
		{
			UE::ComposableCamera::MeshEditor::DrawShapePreview(PDI, AnchorTransform, GetPendingShapePreview(Index));
		}
	}

	if (Settings && Settings->Tool == EComposableCameraMeshDrawTool::Select)
	{
		for (const FShapeOverlay& Overlay : ShapeOverlays)
		{
			if (bEditingShape && Overlay.ShapeId == SelectedShapeId) { continue; }
			const bool bSelected = Overlay.ShapeId == SelectedShapeId;
			const FLinearColor Color = bSelected ? FLinearColor::Yellow : FLinearColor(0.4f, 0.8f, 1.0f);
			for (int32 Index = 0; Overlay.Outline.Num() >= 2 && Index < Overlay.Outline.Num(); ++Index)
			{
				PDI->DrawLine(Overlay.Outline[Index], Overlay.Outline[(Index + 1) % Overlay.Outline.Num()], Color, SDPG_Foreground, bSelected ? 2.5f : 1.0f);
			}
			if (bSelected)
			{
				for (int32 Index = 0; Index < Overlay.Controls.Num(); ++Index)
				{
					// Hit-proxy allocation only during editor picking, never camera evaluation.
					if (PDI->IsHitTesting()) { PDI->SetHitProxy(new HComposableCameraMeshShapeControl(Overlay.ShapeId, Index)); }
					PDI->DrawPoint(Overlay.Controls[Index], Color, 14.0f, SDPG_Foreground);
					PDI->SetHitProxy(nullptr);
				}
			}
		}
	}
	if (bEditingShape && Settings)
	{
		const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
		for (int32 Index = 0; ShapePreview.Num() >= 2 && Index < ShapePreview.Num(); ++Index)
		{
			PDI->DrawLine(AnchorTransform.TransformPosition(UE::ComposableCamera::MeshEditor::ShapePlanePosition(EditShape, ShapePreview[Index])) + Up * 2.0,
				AnchorTransform.TransformPosition(UE::ComposableCamera::MeshEditor::ShapePlanePosition(EditShape, ShapePreview[(Index + 1) % ShapePreview.Num()])) + Up * 2.0,
				bHasHoverHit ? FLinearColor::Yellow : FLinearColor::Red, SDPG_Foreground, 2.5f);
		}
	}
	else if (bDrawingShape && Settings)
	{
		const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
		const FLinearColor Color = bHasHoverHit ? FLinearColor::Yellow : FLinearColor::Red;
		for (int32 Index = 0; ShapePreview.Num() >= 2 && Index < ShapePreview.Num(); ++Index)
		{
			PDI->DrawLine(GetShapePlanePosition(ShapePreview[Index]) + Up * 2.0,
				GetShapePlanePosition(ShapePreview[(Index + 1) % ShapePreview.Num()]) + Up * 2.0,
				Color, SDPG_Foreground, 2.0f);
		}
		if (Settings->Tool == EComposableCameraMeshDrawTool::Polygon)
		{
			for (const FVector2D& Point : ShapePoints) { PDI->DrawPoint(GetShapePlanePosition(Point) + Up * 2.0, Color, 8.0f, SDPG_Foreground); }
		}
		else
		{
			PDI->DrawPoint(GetShapePlanePosition(ShapeStart) + Up * 2.0, Color, 8.0f, SDPG_Foreground);
		}
	}
	else if (bHasHoverHit && Settings && (Settings->Tool == EComposableCameraMeshDrawTool::Brush || Settings->Tool == EComposableCameraMeshDrawTool::Erase))
	{
		const FVector Normal = HoverHit.ImpactNormal.GetSafeNormal();
		FVector TangentX = FVector::CrossProduct(FVector::UpVector, Normal).GetSafeNormal();
		if (TangentX.IsNearlyZero())
		{
			TangentX = FVector::ForwardVector;
		}
		const FVector TangentY = FVector::CrossProduct(Normal, TangentX).GetSafeNormal();
		const bool bTemporaryErase = Viewport && (Viewport->KeyState(EKeys::LeftShift) || Viewport->KeyState(EKeys::RightShift));
		const FLinearColor Color = Settings->Tool == EComposableCameraMeshDrawTool::Erase || bTemporaryErase ? FLinearColor::Red : FLinearColor::White;
		DrawCircle(PDI,
			HoverHit.ImpactPoint + Normal * 2.0,
			TangentX,
			TangentY,
			Color,
			Settings->BrushRadius,
			32,
			SDPG_Foreground,
			1.5f);
	}
}

FText FComposableCameraMeshLayerEdMode::GetStatusText() const
{
	FText Status;
	for (const FText& Detail : { ShapeMeasurement, ShapeFeedback })
	{
		if (!Detail.IsEmpty())
		{
			Status = Status.IsEmpty() ? Detail : FText::Format(LOCTEXT("StatusWithDetail", "{0}\n{1}"), Status, Detail);
		}
	}
	return Status;
}

FText FComposableCameraMeshLayerEdMode::GetDocumentInfoText() const
{
	const FString LevelName = TargetLevel.IsValid()
		? TargetLevel->GetOutermost()->GetName()
		: TEXT("<no level>");
	return FText::Format(
		LOCTEXT("DocumentInfo", "Level: {0}\nLayers: {1}  Triangles: {2}\nState: {3}"),
		FText::FromString(LevelName),
		FText::AsNumber(Settings ? Settings->Layers.Num() : 0),
		FText::AsNumber(Settings ? Settings->WorkingData.Indices.Num() / 3 : 0),
		bStrokeReleased ? LOCTEXT("StrokeCompleting", "Completing brush stroke")
			: IsCreatingShapes() ? LOCTEXT("ShapePreparing", "Completing floor projection")
			: IsDirty() ? LOCTEXT("Dirty", "Unsaved") : LOCTEXT("Saved", "Saved"));
}

FText FComposableCameraMeshLayerEdMode::GetToolInstructions(EComposableCameraMeshDrawTool Tool)
{
	switch (Tool)
	{
	case EComposableCameraMeshDrawTool::Rectangle:
		return LOCTEXT("RectangleInstructions", "Drag between opposite corners on the floor; release to add a rectangle. Esc cancels.\nShape Grid Size snaps corners to the Level document's XY grid.");
	case EComposableCameraMeshDrawTool::Circle:
		return LOCTEXT("CircleInstructions", "Drag from center to edge on the floor; release to add a circle. Esc cancels.\nShape Grid Size snaps the center and radius.");
	case EComposableCameraMeshDrawTool::Polygon:
		return LOCTEXT("PolygonInstructions", "Click floor points to draw a polygon. Enter, double-click, or click the first point to finish.\nBackspace removes the last point. Esc cancels. Shape Grid Size snaps vertices.");
	case EComposableCameraMeshDrawTool::Brush:
		return LOCTEXT("BrushInstructions", "Drag with left mouse to paint coverage in the selected Layer.\nShift + left mouse temporarily erases. Ctrl+Z / Ctrl+Y undo / redo.");
	case EComposableCameraMeshDrawTool::Select:
		return LOCTEXT("SelectInstructions", "Click a Shape in the selected Layer. Drag its interior to move, or a yellow control to resize / edit vertices.\nDetails provides exact dimensions. Delete removes the Shape. Ctrl+Z / Ctrl+Y undo / redo.");
	case EComposableCameraMeshDrawTool::Erase:
		return LOCTEXT("EraseInstructions", "Drag to erase coverage in the selected Layer. Brush Radius controls the eraser.\nCtrl+Z restores the whole stroke; Ctrl+Y reapplies it.");
	}
	return FText::GetEmpty();
}

#undef LOCTEXT_NAMESPACE
