// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"

#include "ComposableCameraSystemEditorModule.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "Editor.h"
#include "EditorSupportDelegates.h"
#include "EditorModeManager.h"
#include "EditorModes.h"
#include "EditorViewportClient.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/LevelStreaming.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/PlatformTime.h"
#include "HitProxies.h"
#include "LevelEditorViewport.h"
#include "LevelUtils.h"
#include "MeshCamera/ComposableCameraMeshLayerModeToolkit.h"
#include "Misc/MessageDialog.h"
#include "PrimitiveDrawingUtils.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Toolkits/ToolkitManager.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/Package.h"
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

FComposableCameraMeshLayerEdMode::FProbeMatchedLayer FComposableCameraMeshLayerEdMode::FProbeMatchedLayer::FromQueryResult(
	const FComposableCameraMeshLayerQueryResult& QueryResult)
{
	FProbeMatchedLayer Result;
	Result.LayerId = QueryResult.LayerId;
	Result.LayerName = QueryResult.LayerName;
	Result.LayerOrder = QueryResult.LayerOrder;
	Result.Priority = QueryResult.Priority;
	Result.Profile = QueryResult.Profile.Get();
	Result.SurfacePosition = QueryResult.SurfacePosition;
	Result.VerticalDistance = QueryResult.VerticalDistance;
	Result.StorageActor = QueryResult.StorageActor.Get();
	return Result;
}

FComposableCameraMeshLayerEdMode::FComposableCameraMeshLayerEdMode()
	: EditPreview(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerEditPreview>()),
	  AuthoringIndex(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerAuthoringIndex>()),
	  StrokeCoverage(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage>()),
	  DocumentBuild(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerDocumentBuild>()),
	  OpeningRegionCoverage(MakeUnique<UE::ComposableCamera::MeshEditor::FMeshLayerStrokeCoverage>()),
	  OtherLevelPreviews(MakeUnique<FComposableCameraMeshOtherLevelPreviews>())
{
	StrokeCoverage->EnablePreparedPreview();
	OpeningRegionCoverage->EnableRegionOnlyPreview();
	// Layer overrides can reference level actors. Release them on unload even when the mode is inactive.
	// LevelRemovedFromWorld also fires when hiding a loaded level. Only purge on actual cleanup.
	DraftLevelCleanupHandle = FEditorSupportDelegates::PrepareToCleanseEditorObject.AddLambda(
		[this](UObject* Object) { if (ULevel* Level = Cast<ULevel>(Object)) { LockedDrafts.Remove(Level); } });
	DraftWorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddLambda(
		[this](UWorld* World, bool, bool)
		{
			for (auto It = LockedDrafts.CreateIterator(); It; ++It)
			{
				ULevel* Level = It.Key().Get();
				if (!Level || Level->GetWorld() == World || Level->GetOuter() == World) { It.RemoveCurrent(); }
			}
		});
}
FComposableCameraMeshLayerEdMode::~FComposableCameraMeshLayerEdMode()
{
	FWorldDelegates::OnWorldCleanup.Remove(DraftWorldCleanupHandle);
	FEditorSupportDelegates::PrepareToCleanseEditorObject.Remove(DraftLevelCleanupHandle);
	ResetOtherLevelPreviews();
	UnbindLifecycleDelegates();
	UnbindInternalDelegates();
	LoadedStorageActorRef.Reset();
	RetireEditingCheckpoint();
}

void FComposableCameraMeshLayerEdMode::ResetOtherLevelPreviews()
{
	if (!OtherLevelPreviews)
	{
		return;
	}
	for (auto& Pair : OtherLevelPreviews->Entries)
	{
		Pair.Value.Build.Reset();
		UE::ComposableCamera::MeshEditor::DestroyPIEPreviewActor(Pair.Value.PreviewActor.Get());
	}
	OtherLevelPreviews->Entries.Empty();
	OtherLevelPreviews->WorkOrder.Empty();
	OtherLevelPreviews->NextPublicationJob = 0;
	OtherLevelPreviews->LastTickFrame = MAX_uint64;
}

void FComposableCameraMeshLayerEdMode::AdvanceOtherLevelPreviews(FEditorViewportClient* ViewportClient)
{
	if (!OtherLevelPreviews || bExiting)
	{
		return;
	}
	if (OtherLevelPreviews->LastTickFrame == GFrameCounter)
	{
		return;
	}
	OtherLevelPreviews->LastTickFrame = GFrameCounter;

	using namespace UE::ComposableCamera::MeshEditor;
	PumpPreviewGeometryBuilds();
	UWorld* World = GetSafeWorld();
	if (!Settings || !Settings->bShowOtherLevels || !World || World->WorldType != EWorldType::Editor
		|| World->IsBeingCleanedUp() || (GEditor && GEditor->PlayWorld))
	{
		if (!OtherLevelPreviews->Entries.IsEmpty())
		{
			ResetOtherLevelPreviews();
		}
		return;
	}

	const FVector ViewLocation = ViewportClient ? ViewportClient->GetViewLocation() : FVector::ZeroVector;
	for (TActorIterator<AComposableCameraMeshSurfaceStorageActor> It(World); It; ++It)
	{
		AComposableCameraMeshSurfaceStorageActor* OtherStorage = *It;
		const ULevel* OtherLevel = IsValid(OtherStorage) ? OtherStorage->GetLevel() : nullptr;
		if (!OtherLevel || !OtherLevel->bIsVisible || OtherLevel->bIsBeingRemoved
			|| OtherLevel->bIsDisassociatingLevel
			|| OtherStorage->IsActorBeingDestroyed()
			|| OtherStorage == StorageActor.Get() || OtherLevel == TargetLevel.Get())
		{
			continue;
		}
		const TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> Key(OtherStorage);
		FComposableCameraMeshOtherLevelPreviewEntry* Cache = OtherLevelPreviews->Entries.Find(Key);
		if (Cache && Cache->PreviewActor.IsStale())
		{
			OtherLevelPreviews->Entries.Remove(Key);
			Cache = nullptr;
		}
		if (!Cache || Cache->DataRevision != OtherStorage->GetEditorDataRevision())
		{
			if (!Cache)
			{
				Cache = &OtherLevelPreviews->Entries.Add(Key);
			}
			else
			{
				Cache->Build.Reset();
				Cache->ReadyMeshes.Empty();
				Cache->NextMesh = 0;
				DestroyPIEPreviewActor(Cache->PreviewActor.Get());
				Cache->PreviewActor.Reset();
			}
			const FVector Focus = OtherStorage->GetActorTransform().InverseTransformPosition(ViewLocation);
			Cache->DataRevision = OtherStorage->GetEditorDataRevision();
			Cache->Build.Begin(OtherStorage->GetRuntimeData(), OtherStorage->GetLayers(), true, true, Focus, &OtherStorage->GetEditorPreview());
		}
		Cache->LastSeenFrame = GFrameCounter;
		FPreviewGeometryBuildResult Result;
		for (int32 Batch = 0; Batch < PreviewPublicationChunkLimit
			&& Cache->ReadyMeshes.Num() - Cache->NextMesh < PreviewPublicationChunkLimit
			&& Cache->Build.TakeResult(Result); ++Batch)
		{
			Cache->ReadyMeshes.Append(MoveTemp(Result.NativeMeshes));
		}
		if (AActor* PreviewActor = Cache->PreviewActor.Get())
		{
			UpdatePIEPreviewTransform(*PreviewActor, OtherStorage->GetActorTransform());
		}
	}

	for (auto It = OtherLevelPreviews->Entries.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid() || It.Value().LastSeenFrame != GFrameCounter)
		{
			It.Value().Build.Reset();
			DestroyPIEPreviewActor(It.Value().PreviewActor.Get());
			It.RemoveCurrent();
		}
	}

	OtherLevelPreviews->WorkOrder.Reset();
	for (const auto& Pair : OtherLevelPreviews->Entries)
	{
		OtherLevelPreviews->WorkOrder.Add(Pair.Key);
	}
	bool bPublished = false;
	FPreviewPublicationBudget Budget(FPlatformTime::Seconds());
	RunPIEPreviewWorkRoundRobin(OtherLevelPreviews->WorkOrder.Num(), OtherLevelPreviews->NextPublicationJob, [&](int32 JobIndex)
	{
		if (!Budget.CanAdvance(FPlatformTime::Seconds()))
		{
			return EPIEPreviewWorkResult::BudgetExhausted;
		}
		const auto Key = OtherLevelPreviews->WorkOrder[JobIndex];
		FComposableCameraMeshOtherLevelPreviewEntry* Cache = OtherLevelPreviews->Entries.Find(Key);
		AComposableCameraMeshSurfaceStorageActor* OtherStorage = Key.Get();
		if (!Cache || !OtherStorage || Cache->NextMesh >= Cache->ReadyMeshes.Num())
		{
			return EPIEPreviewWorkResult::Skipped;
		}
		AActor* Preview = AppendNativePreviewMeshes(*OtherStorage, Cache->PreviewActor.Get(),
			MakeArrayView(Cache->ReadyMeshes.GetData() + Cache->NextMesh, 1), true);
		Budget.Consume();
		if (Preview)
		{
			bPublished = true;
			Cache->PreviewActor = Preview;
			++Cache->NextMesh;
			if (Cache->NextMesh == Cache->ReadyMeshes.Num())
			{
				Cache->ReadyMeshes.Empty();
				Cache->NextMesh = 0;
			}
		}
		return EPIEPreviewWorkResult::Advanced;
	});
	if (bPublished)
	{
		PendingRedrawFrames = FMath::Max(PendingRedrawFrames, 2);
	}
}

void FComposableCameraMeshLayerEdMode::UnbindInternalDelegates()
{
	if (Settings)
	{
		Settings->OnBeforeEdit.Unbind();
		Settings->OnLayerDataChanged.Unbind();
		Settings->OnToolSettingsChanged.Unbind();
	}
	if (SelectionEditor)
	{
		SelectionEditor->OnBeforeEdit.Unbind();
		SelectionEditor->OnLayerEdited.Unbind();
		SelectionEditor->OnShapeEdited.Unbind();
	}
}

void FComposableCameraMeshLayerEdMode::UnbindLifecycleDelegates()
{
	if (PreSaveWorldHandle.IsValid())
	{
		FEditorDelegates::PreSaveWorldWithContext.Remove(PreSaveWorldHandle);
		PreSaveWorldHandle.Reset();
	}
	if (PreSaveExternalActorsHandle.IsValid())
	{
		FEditorDelegates::PreSaveExternalActors.Remove(PreSaveExternalActorsHandle);
		PreSaveExternalActorsHandle.Reset();
	}
	if (PrepareWorldsForExplicitSaveHandle.IsValid())
	{
		FEditorFileUtils::OnPrepareWorldsForExplicitSave.Remove(PrepareWorldsForExplicitSaveHandle);
		PrepareWorldsForExplicitSaveHandle.Reset();
	}
	if (PackageSavedHandle.IsValid())
	{
		UPackage::PackageSavedWithContextEvent.Remove(PackageSavedHandle);
		PackageSavedHandle.Reset();
	}
	if (PreBeginPIEHandle.IsValid())
	{
		FEditorDelegates::PreBeginPIE.Remove(PreBeginPIEHandle);
		PreBeginPIEHandle.Reset();
	}
	if (NewCurrentLevelHandle.IsValid())
	{
		FEditorDelegates::NewCurrentLevel.Remove(NewCurrentLevelHandle);
		NewCurrentLevelHandle.Reset();
	}
	if (PreLevelRemovedHandle.IsValid())
	{
		FWorldDelegates::PreLevelRemovedFromWorld.Remove(PreLevelRemovedHandle);
		PreLevelRemovedHandle.Reset();
	}
	if (LevelRemovedHandle.IsValid())
	{
		FWorldDelegates::LevelRemovedFromWorld.Remove(LevelRemovedHandle);
		LevelRemovedHandle.Reset();
	}
	if (LevelAddedHandle.IsValid())
	{
		FWorldDelegates::LevelAddedToWorld.Remove(LevelAddedHandle);
		LevelAddedHandle.Reset();
	}
	if (LevelActorListChangedHandle.IsValid())
	{
		if (GEngine)
		{
			GEngine->OnLevelActorListChanged().Remove(LevelActorListChangedHandle);
		}
		LevelActorListChangedHandle.Reset();
	}
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
}

void FComposableCameraMeshLayerEdMode::SetViewportRealtimeOverride(bool bEnable)
{
	if (!GEditor)
	{
		return;
	}
	const FText SystemName = LOCTEXT("MeshLayerRealtimeOverride", "Mesh Camera Layers");
	for (FLevelEditorViewportClient* Client : GEditor->GetLevelViewportClients())
	{
		if (!Client)
		{
			continue;
		}
		if (bEnable)
		{
			if (!Client->HasRealtimeOverride(SystemName))
			{
				Client->AddRealtimeOverride(true, SystemName);
			}
		}
		else
		{
			Client->RemoveRealtimeOverride(SystemName, /*bCheckMissingOverride=*/false);
		}
	}
}

UWorld* FComposableCameraMeshLayerEdMode::GetSafeWorld() const
{
	if (Owner)
	{
		return GetWorld();
	}
	return TargetLevel.IsValid() ? TargetLevel->GetWorld() : nullptr;
}

FVector2D FComposableCameraMeshLayerEdMode::GetViewportFocusLocal2D(const FEditorViewportClient* PreferredClient) const
{
	const FEditorViewportClient* Client = PreferredClient;
	const UWorld* World = GetSafeWorld();
	if (!Client && GCurrentLevelEditingViewportClient
		&& (!World || GCurrentLevelEditingViewportClient->GetWorld() == World))
	{
		Client = GCurrentLevelEditingViewportClient;
	}
	if (!Client && GEditor)
	{
		for (const FLevelEditorViewportClient* Candidate : GEditor->GetLevelViewportClients())
		{
			if (Candidate && (!World || Candidate->GetWorld() == World))
			{
				Client = Candidate;
				if (Candidate->IsPerspective())
				{
					break;
				}
			}
		}
	}
	if (!Client)
	{
		return FVector2D::ZeroVector;
	}
	FVector FocusWorld = Client->GetViewLocation();
	if (Client->IsPerspective())
	{
		const FVector ViewDir = Client->GetViewRotation().Vector();
		const double PlaneZ = AnchorTransform.GetLocation().Z;
		if (ViewDir.Z < -0.05)
		{
			const double RayT = (PlaneZ - FocusWorld.Z) / ViewDir.Z;
			if (RayT > 0.0 && RayT < 15000.0)
			{
				FocusWorld += ViewDir * RayT;
			}
		}
	}
	const FVector LocalFocus3D = AnchorTransform.InverseTransformPosition(FocusWorld);
	return FVector2D(LocalFocus3D.X, LocalFocus3D.Y);
}

void FComposableCameraMeshLayerEdMode::Tick(FEditorViewportClient* ViewportClient, float DeltaTime)
{
	FEdMode::Tick(ViewportClient, DeltaTime);
	if (ViewportClient && !bExiting)
	{
		const FText SystemName = LOCTEXT("MeshLayerRealtimeOverride", "Mesh Camera Layers");
		if (!ViewportClient->HasRealtimeOverride(SystemName))
		{
			ViewportClient->AddRealtimeOverride(true, SystemName);
		}
	}
	ReconcileTargetLevelVisibility();
	bool bAdvanced = false;
	if (HasActiveTargetLevel() && LastDocumentTickFrame != GFrameCounter
		&& (bVisualizationDirty || bEditPreviewDirty || DocumentBuild->HasPending()))
	{
		LastDocumentTickFrame = GFrameCounter;
		AdvanceDocumentPreview(GetViewportFocusLocal2D(ViewportClient));
		bAdvanced = true;
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	if (HasActiveTargetLevel() && (bPainting || StrokeCoverage->HasPending() || EditPreview->HasQueuedUpdates())
		&& LastStrokeTickFrame != GFrameCounter)
	{
		LastStrokeTickFrame = GFrameCounter;
		AdvancePainting();
		if (bDirty)
		{
			MarkTargetPackageDirtyForPendingEdits();
		}
		bAdvanced = true;
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
	}
	// Multiple viewports tick the same mode. Spend the projection budget once.
	if (HasActiveTargetLevel() && !PendingShapes.IsEmpty() && LastShapeTickFrame != GFrameCounter)
	{
		LastShapeTickFrame = GFrameCounter;
		AdvanceShapeCreation();
		bAdvanced = true;
	}
	RememberPreview();
	if (HasActiveTargetLevel() && (bLiveShapeRequested || LiveShapeTask) && LastLiveShapeTickFrame != GFrameCounter)
	{
		LastLiveShapeTickFrame = GFrameCounter; AdvanceLiveShapePreview(); bAdvanced = true;
	}
	AdvanceOtherLevelPreviews(ViewportClient);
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
	UnbindLifecycleDelegates();
	UnbindInternalDelegates();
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
	if (!GetSafeWorld())
	{
		UnbindInternalDelegates();
		Settings = nullptr;
		SelectionEditor = nullptr;
		FComposableCameraMeshLayerTool::NotifyEditModeChanged(false);
		RequestDeletion();
		return;
	}
	// Stay open in detached state if the current Level is hidden or unloading so lifecycle
	// delegates remain bound and automatically re-attach once a visible Level becomes active.
	InitializeWorkingDocument();
	SetViewportRealtimeOverride(true);
	if (GEditor) { GEditor->RegisterForUndo(this); }
	PreSaveWorldHandle = FEditorDelegates::PreSaveWorldWithContext.AddLambda(
		[this](UWorld* InWorld, FObjectPreSaveContext SaveContext)
		{
			if (!bExiting
				&& (SaveContext.GetSaveFlags() & SAVE_FromAutosave) == 0
				&& !SaveContext.IsProceduralSave()
				&& !SaveContext.IsCooking()
				&& NeedsFlushToStorageActor()
				&& CanFlushTargetLevel()
				&& InWorld && InWorld->PersistentLevel == TargetLevel.Get()
				&& !IsTargetLevelLocked())
			{
				ApplyWorkingDataToLevel();
			}
		});
	PreSaveExternalActorsHandle = FEditorDelegates::PreSaveExternalActors.AddLambda(
		[this](UWorld* InWorld)
		{
			if (!bExiting
				&& (!GEditor || !GEditor->IsAutosaving())
				&& InWorld
				&& NeedsFlushToStorageActor()
				&& CanFlushTargetLevel()
				&& !IsTargetLevelLocked()
				&& TargetLevel->GetWorld() == InWorld)
			{
				ApplyWorkingDataToLevel();
			}
		});
	PrepareWorldsForExplicitSaveHandle = FEditorFileUtils::OnPrepareWorldsForExplicitSave.AddLambda(
		[this](TArray<UWorld*> Worlds)
		{
			if (!bExiting
				&& NeedsFlushToStorageActor()
				&& CanFlushTargetLevel()
				&& !IsTargetLevelLocked())
			{
				ULevel* Level = TargetLevel.Get();
				UWorld* OwningWorld = Level ? Level->GetWorld() : nullptr;
				UWorld* OuterWorld = Level ? Level->GetTypedOuter<UWorld>() : nullptr;
				if ((OwningWorld && Worlds.Contains(OwningWorld))
					|| (OuterWorld && Worlds.Contains(OuterWorld)))
				{
					ApplyWorkingDataToLevel();
				}
			}
		});
	PackageSavedHandle = UPackage::PackageSavedWithContextEvent.AddRaw(
		this, &FComposableCameraMeshLayerEdMode::HandlePackageSaved);
	PreBeginPIEHandle = FEditorDelegates::PreBeginPIE.AddRaw(
		this, &FComposableCameraMeshLayerEdMode::HandlePreBeginPIE);
	NewCurrentLevelHandle = FEditorDelegates::NewCurrentLevel.AddLambda(
		[this]()
		{
			if (!bExiting)
			{
				HandleTargetLevelChanged();
			}
		});
	PreLevelRemovedHandle = FWorldDelegates::PreLevelRemovedFromWorld.AddRaw(
		this, &FComposableCameraMeshLayerEdMode::HandlePreLevelRemovedFromWorld);
	LevelRemovedHandle = FWorldDelegates::LevelRemovedFromWorld.AddRaw(
		this, &FComposableCameraMeshLayerEdMode::HandleLevelRemovedFromWorld);
	LevelAddedHandle = FWorldDelegates::LevelAddedToWorld.AddRaw(
		this, &FComposableCameraMeshLayerEdMode::HandleLevelAddedToWorld);
	if (GEngine)
	{
		LevelActorListChangedHandle = GEngine->OnLevelActorListChanged().AddRaw(
			this, &FComposableCameraMeshLayerEdMode::ReconcileTargetLevelVisibility);
	}
	RefreshSelectionEditor();

	if (!Toolkit.IsValid())
	{
		Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(this);
		Toolkit->Init(Owner->GetToolkitHost());
	}
	PendingRedrawFrames = 2;
	if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
}

void FComposableCameraMeshLayerEdMode::Exit()
{
	// Match UE Landscape/Foliage lifecycle: flush finished/pending work onto the Level's
	// StorageActor automatically on mode exit without a destructive modal disk-save prompt.
	UWorld* CurrentWorld = GetSafeWorld();
	if (CanFlushTargetLevel() && CurrentWorld && CurrentWorld->ContainsLevel(TargetLevel.Get())
		&& (IsDirty() || NeedsFlushToStorageActor()))
	{
		ApplyWorkingDataToLevel(/*bLeavingLevel=*/true);
	}

	bExiting = true;
	bDocumentDetached = false;
	SetViewportRealtimeOverride(false);
	ResetOtherLevelPreviews();
	if (bPainting)
	{
		FinishStroke(/*bRevert=*/true);
	}
	CancelInteraction();
	CancelDocumentBuild(); StrokeCoverage->Cancel();
	RetireEditingCheckpoint();
	EditPreview->Reset();
	AuthoringIndex->Reset();
	UnbindLifecycleDelegates();

	if (Toolkit.IsValid())
	{
		StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->ClearMode();
		FToolkitManager::Get().CloseToolkit(Toolkit.ToSharedRef());
		Toolkit.Reset();
	}

	UnbindInternalDelegates();
	Settings = nullptr;
	SelectionEditor = nullptr;

	bPainting = false;
	bHasHoverHit = false;
	bHoverRayCacheValid = false;
	LastProbeResult.Reset();
	SavedDocument = nullptr;
	LastAppliedRevision.Invalidate();
	LastAppliedActor.Reset();
	LastAppliedActorRevision = 0;
	CurrentDocumentSessionId.Invalidate();
	LoadedStorageActorRef.Reset();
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
	for (auto& Pair : LockedDrafts) { Collector.AddReferencedObject(Pair.Value.Document); }
	Collector.AddReferencedObject(SelectionEditor);
	FEdMode::AddReferencedObjects(Collector);
}


bool FComposableCameraMeshLayerEdMode::InputKey(
	FEditorViewportClient* ViewportClient,
	FViewport* Viewport,
	FKey Key,
	EInputEvent Event)
{
	if (Owner && (Owner->IsModeActive(FBuiltinEditorModes::EM_ActorPicker)
		|| Owner->IsModeActive(FBuiltinEditorModes::EM_SceneDepthPicker)))
	{
		return FEdMode::InputKey(ViewportClient, Viewport, Key, Event);
	}
	if ((Key == EKeys::LeftShift || Key == EKeys::RightShift)
		&& (Event == IE_Pressed || Event == IE_Released)
		&& ViewportClient && Settings
		&& (Settings->Tool == EComposableCameraMeshDrawTool::Brush || Settings->Tool == EComposableCameraMeshDrawTool::Erase))
	{
		ViewportClient->Invalidate(false, false);
	}
	const auto IsCtrlPressedSafe = [ViewportClient]() -> bool
	{
		return ViewportClient && ViewportClient->Viewport && ViewportClient->IsCtrlPressed();
	};
	const auto IsAltPressedSafe = [ViewportClient]() -> bool
	{
		return ViewportClient && ViewportClient->Viewport && ViewportClient->IsAltPressed();
	};
	if (Event == IE_Pressed && (Key == EKeys::Z || Key == EKeys::Y) && IsCtrlPressedSafe())
	{
		if (!CanMutateWorkingDocument())
		{
			return FEdMode::InputKey(ViewportClient, Viewport, Key, Event);
		}
		if (Key == EKeys::Z && !ViewportClient->IsShiftPressed())
		{
			if (!DeferredStrokes.IsEmpty()) { DeferredStrokes.Pop(); return true; }
			if (!PendingShapes.IsEmpty())
			{
				RetirePendingShape(PendingShapes.Num() - 1);
				if (PendingShapes.IsEmpty() && bEditPreviewDirty && !bVisualizationDirty && Settings && HasActiveTargetLevel())
				{
					if (EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision))
					{
						bEditPreviewDirty = false;
					}
				}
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
	if (Event == IE_Pressed && Key == EKeys::Delete && CanMutateWorkingDocument() && HasSelectedShape())
	{
		DeleteSelectedShape();
		return true;
	}
	if (Event == IE_Pressed && (bDrawingShape || bPainting || bEditingShape || IsCreatingShapes())
		&& Key == EKeys::Escape)
	{
		FinishStroke(true);
		CancelInteraction();
		return true;
	}
	const bool bNoModifiersOrCameraFly = (!IsCtrlPressedSafe() && !IsAltPressedSafe())
		&& (!Viewport || !Viewport->KeyState(EKeys::RightMouseButton));
	if (Settings && bNoModifiersOrCameraFly && (Event == IE_Pressed || Event == IE_Repeat)
		&& (Key == EKeys::LeftBracket || Key == EKeys::RightBracket))
	{
		const double Factor = (Key == EKeys::RightBracket) ? 1.15 : (1.0 / 1.15);
		Settings->BrushRadius = FMath::Clamp(Settings->BrushRadius * Factor, 10.0, 5000.0);
		if (ViewportClient) { ViewportClient->Invalidate(false, false); }
		if (Toolkit.IsValid()) { StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails(); }
		return true;
	}
	if (Settings && bNoModifiersOrCameraFly && Event == IE_Pressed && !bPainting && !bEditingShape)
	{
		auto ApplyQuickToolSwitch = [this, ViewportClient](auto SwitchFn)
		{
			SwitchFn();
			if (Toolkit.IsValid())
			{
				StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails();
			}
			if (ViewportClient) { ViewportClient->Invalidate(false, false); }
			return true;
		};
		if (Key == EKeys::One) { return ApplyQuickToolSwitch([this]() { Settings->SetToolMode(EComposableCameraMeshToolMode::Draw); }); }
		if (Key == EKeys::Two) { return ApplyQuickToolSwitch([this]() { Settings->SetToolMode(EComposableCameraMeshToolMode::Select); }); }
		if (Key == EKeys::Three) { return ApplyQuickToolSwitch([this]() { Settings->SetToolMode(EComposableCameraMeshToolMode::Erase); }); }
		if (Key == EKeys::Four) { return ApplyQuickToolSwitch([this]() { Settings->SetToolMode(EComposableCameraMeshToolMode::Probe); }); }
		if (Key == EKeys::B) { return ApplyQuickToolSwitch([this]() { Settings->SetDrawTool(EComposableCameraMeshDrawTool::Brush); }); }
		if (Key == EKeys::R) { return ApplyQuickToolSwitch([this]() { Settings->SetDrawTool(EComposableCameraMeshDrawTool::Rectangle); }); }
		if (Key == EKeys::O) { return ApplyQuickToolSwitch([this]() { Settings->SetDrawTool(EComposableCameraMeshDrawTool::Circle); }); }
		if (Key == EKeys::G) { return ApplyQuickToolSwitch([this]() { Settings->SetDrawTool(EComposableCameraMeshDrawTool::Polygon); }); }
	}
	if (Settings && bDrawingShape && Settings->Tool == EComposableCameraMeshDrawTool::Polygon)
	{
		if (Key == EKeys::Enter && Event == IE_Pressed)
		{
			if (!CanMutateWorkingDocument()) { CancelInteraction(); return true; }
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
		if (Key == EKeys::LeftMouseButton && Event == IE_DoubleClick && ViewportClient && !IsAltPressedSafe())
		{
			if (!CanMutateWorkingDocument()) { CancelInteraction(); return true; }
			CommitShape(ShapePoints);
			return true;
		}
	}
	// Always finish captured input, even when Alt becomes pressed during the drag.
	if (Key == EKeys::LeftMouseButton && Event == IE_Released)
	{
		if (!DeferredStrokes.IsEmpty() && !DeferredStrokes.Last().bReleased)
		{
			if (!CanMutateWorkingDocument()) { DeferredStrokes.Reset(); FinishStroke(true); return true; }
			DeferredStrokes.Last().bReleased = true; return true;
		}
		if (bEditingShape)
		{
			if (CanMutateWorkingDocument() && (bEditMovedPastDeadzone || bEditHasValidFloorMove))
			{
				UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
				UpdateEditPreview();
				if (bHasHoverHit || bEditHasValidFloorMove) { QueueShapeCreation(EditShape, GetSafeWorld()); }
			}
			ResetInteraction();
			return true;
		}
		if (bPainting)
		{
			if (!CanMutateWorkingDocument())
			{
				FinishStroke(/*bRevert=*/true);
				return true;
			}
			bStrokeReleased = true;
			if (!StrokeTask && QueuedStampIndex >= QueuedStamps.Num())
			{
				FinishStroke(false, true);
				if (bDirty)
				{
					MarkTargetPackageDirtyForPendingEdits();
				}
			}
			return true;
		}
		if (bDrawingShape && Settings)
		{
			if (Settings->Tool != EComposableCameraMeshDrawTool::Polygon)
			{
				if (CanMutateWorkingDocument())
				{
					UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
					UpdateShapePreview();
					if (bHasHoverHit || bShapeHasValidFloorEndpoint) { CommitShape(ShapePreview); }
					else { ShapeFeedback = LOCTEXT("ShapeMissingEndpoint", "Release over a valid floor to create the shape."); }
				}
				ResetInteraction();
			}
			return true;
		}
	}
	if (Key == EKeys::LeftMouseButton && ViewportClient && !IsAltPressedSafe())
	{
		if (Event == IE_Pressed && Settings)
		{
			if (Settings->Tool != EComposableCameraMeshDrawTool::Probe && !CanMutateWorkingDocument())
			{
				return FEdMode::InputKey(ViewportClient, Viewport, Key, Event);
			}
			UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
			if (Settings->Tool == EComposableCameraMeshDrawTool::Probe)
			{
				return true;
			}
			if (Settings->Tool == EComposableCameraMeshDrawTool::Select)
			{
				FGuid Picked;
				FGuid PickedLayerId;
				int32 Control = INDEX_NONE;
				if (Viewport)
				{
					HHitProxy* Hit = Viewport->GetHitProxy(Viewport->GetMouseX(), Viewport->GetMouseY());
					if (Hit && Hit->IsA(HComposableCameraMeshShapeControl::StaticGetType()))
					{
						const auto* ShapeHit = static_cast<HComposableCameraMeshShapeControl*>(Hit);
						Picked = ShapeHit->ShapeId;
						Control = ShapeHit->ControlIndex;
						if (const auto* HitShape = Settings->WorkingData.Shapes.FindByPredicate(
							[Picked](const auto& Item) { return Item.ShapeId == Picked; }))
						{
							PickedLayerId = HitShape->LayerId;
						}
					}
				}
				const FViewportCursorLocation Cursor = ViewportClient->GetCursorWorldLocationFromMousePos();
				const FVector LocalCursorOrigin = AnchorTransform.InverseTransformPosition(Cursor.GetOrigin());
				const FVector LocalCursorDir = AnchorTransform.InverseTransformVector(Cursor.GetDirection()).GetSafeNormal();
				if (!Picked.IsValid())
				{
					Picked = UE::ComposableCamera::MeshEditor::FindShapeOnRayAcrossLayers(
						Settings->WorkingData,
						Settings->Layers,
						LocalCursorOrigin,
						LocalCursorDir,
						&PickedLayerId);
				}

				if (Picked.IsValid())
				{
					ShapeFeedback = FText::GetEmpty();
					if (PickedLayerId.IsValid() && PickedLayerId != Settings->GetActiveLayerId())
					{
						Settings->SelectLayer(PickedLayerId);
						UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
						if (Toolkit.IsValid())
						{
							StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
						}
					}
				}
				else
				{
					bool bHitFreehand = false;
					const FGuid HitTriLayerId = UE::ComposableCamera::MeshEditor::FindLayerTriangleOnRay(
						Settings->WorkingData,
						Settings->Layers,
						LocalCursorOrigin,
						LocalCursorDir,
						&bHitFreehand);
					if (HitTriLayerId.IsValid() && bHitFreehand)
					{
						if (HitTriLayerId != Settings->GetActiveLayerId())
						{
							Settings->SelectLayer(HitTriLayerId);
							UpdateHoverHit(ViewportClient, /*bForceTrace=*/true);
							if (Toolkit.IsValid())
							{
								StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
							}
						}
						ShapeFeedback = LOCTEXT("SelectFreehandNotice", "Clicked freehand Brush mesh (not a parametric Shape). Use Brush / Erase to modify it, or draw Rectangle / Circle / Polygon shapes.");
					}
					else
					{
						ShapeFeedback = FText::GetEmpty();
					}
				}

				SelectedShapeId = Picked;
				RefreshSelectionEditor();
				if (const FComposableCameraMeshAuthoredShape* Shape = Settings->WorkingData.Shapes.FindByPredicate(
					[Picked](const auto& Item) { return Item.ShapeId == Picked; }))
				{
					// Ctrl + LMB on a Polygon vertex handle removes that vertex when > 3 vertices remain.
					if (ViewportClient->IsCtrlPressed()
						&& Shape->Type == EComposableCameraMeshShapeType::Polygon
						&& Control >= 0 && Control < Shape->ControlPoints.Num()
						&& Shape->ControlPoints.Num() > 3)
					{
						FComposableCameraMeshAuthoredShape Modified = *Shape;
						Modified.ControlPoints.RemoveAt(Control);
						QueueShapeCreation(MoveTemp(Modified), GetSafeWorld());
						return true;
					}

					FVector2D DragOrigin2D = FVector2D::ZeroVector;
					bool bCanBeginDrag = false;
					if (bHasHoverHit)
					{
						const FVector LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
						DragOrigin2D = FVector2D(LocalHit.X, LocalHit.Y);
						bCanBeginDrag = true;
					}
					else if (FMath::Abs(LocalCursorDir.Z) > 1.e-4)
					{
						const double RayT = (Shape->PlaneOrigin.Z - LocalCursorOrigin.Z) / LocalCursorDir.Z;
						if (RayT > 0.0 && RayT < 100000.0)
						{
							const FVector PlaneHit = LocalCursorOrigin + LocalCursorDir * RayT;
							DragOrigin2D = FVector2D(PlaneHit.X, PlaneHit.Y);
							bCanBeginDrag = true;
						}
					}

					if (bCanBeginDrag)
					{
						EditShape = *Shape;
						EditControlIndex = Control;
						EditDragStart = DragOrigin2D;
						bEditingShape = true;
						bEditHasValidFloorMove = false;
						bEditMovedPastDeadzone = false;
						if (Viewport)
						{
							EditPressMousePos = FIntPoint(Viewport->GetMouseX(), Viewport->GetMouseY());
							bHasEditPressMousePos = true;
						}
						else
						{
							bHasEditPressMousePos = false;
						}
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
					const double ClickLocalZ = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint).Z;
					ShapeMinLocalZ = FMath::Min(ShapeMinLocalZ, ClickLocalZ);
					ShapeMaxLocalZ = FMath::Max(ShapeMaxLocalZ, ClickLocalZ);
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
	if (Owner && (Owner->IsModeActive(FBuiltinEditorModes::EM_ActorPicker)
		|| Owner->IsModeActive(FBuiltinEditorModes::EM_SceneDepthPicker)))
	{
		return false;
	}
	const bool bCanAuthor = CanMutateWorkingDocument();
	const bool bNeedsHoverPreview = (Settings && Settings->Tool == EComposableCameraMeshDrawTool::Probe)
		|| (bCanAuthor && (bEditingShape
			|| bDrawingShape
			|| (bPainting && (!bStrokeReleased || !DeferredStrokes.IsEmpty()))
			|| (Settings && (Settings->Tool == EComposableCameraMeshDrawTool::Brush
				|| Settings->Tool == EComposableCameraMeshDrawTool::Erase))));
	if (bNeedsHoverPreview)
	{
		UpdateHoverHit(ViewportClient, /*bForceTrace=*/false);
	}
	if (!bCanAuthor)
	{
		return false;
	}
	if (bEditingShape)
	{
		if (!bEditMovedPastDeadzone)
		{
			if (!bHasEditPressMousePos
				|| (FMath::Abs(X - EditPressMousePos.X) + FMath::Abs(Y - EditPressMousePos.Y)) >= 4)
			{
				bEditMovedPastDeadzone = true;
			}
			else
			{
				return true;
			}
		}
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
	// Multi-click Polygon drafts also survive focus moves (e.g. scrolling Details or rotating another pane);
	// only active mouse-drag interactions (Brush/Erase stroke, Rectangle/Circle drag, Shape handle drag) stop.
	if (bDrawingShape && Settings && Settings->Tool == EComposableCameraMeshDrawTool::Polygon)
	{
		CancelLiveShapePreview();
		bHasHoverHit = false;
		ShapePreview = ShapePoints;
		if (GEditor) { GEditor->RedrawLevelEditingViewports(false); }
		return FEdMode::LostFocus(ViewportClient, Viewport);
	}
	ResetInteraction();
	return FEdMode::LostFocus(ViewportClient, Viewport);
}

bool FComposableCameraMeshLayerEdMode::TraceLayerSurface(const UWorld& World, const FGuid& LayerId,
	const FVector& Start, const FVector& End, const FCollisionQueryParams& QueryParams, FHitResult& OutHit) const
{
	if (!Settings || !LayerId.IsValid()) { return false; }
	const auto* Layer = Settings->Layers.FindByPredicate([&LayerId](const auto& Item) { return Item.LayerId == LayerId; });
	if (!Layer || Layer->TraceChannel.GetValue() >= ECC_OverlapAll_Deprecated) { return false; }
	FCollisionQueryParams EffectiveParams = QueryParams;
	EffectiveParams.bTraceComplex = Layer->bTraceComplex;
	return World.LineTraceSingleByChannel(OutHit, Start, End, Layer->TraceChannel.GetValue(), EffectiveParams);
}

bool FComposableCameraMeshLayerEdMode::UpdateHoverHit(FEditorViewportClient* ViewportClient, bool bForceTrace)
{
	const UWorld* World = GetSafeWorld();
	if (!ViewportClient || !World || !Settings)
	{
		bHasHoverHit = false;
		bHoverRayCacheValid = false;
		return false;
	}

	const bool bIsProbeTool = (Settings->Tool == EComposableCameraMeshDrawTool::Probe);
	const FGuid ActiveLayerId = bIsProbeTool ? FGuid() : Settings->GetActiveLayerId();
	const auto* ActiveLayer = (!bIsProbeTool && ActiveLayerId.IsValid())
		? Settings->Layers.FindByPredicate([&ActiveLayerId](const auto& Item) { return Item.LayerId == ActiveLayerId; })
		: nullptr;
	const ECollisionChannel TraceChannel = bIsProbeTool
		? Settings->ProbeGroundChannel.GetValue()
		: (ActiveLayer ? ActiveLayer->TraceChannel.GetValue() : ECC_MAX);
	const bool bTraceComplex = bIsProbeTool
		? Settings->bProbeTraceComplex
		: (ActiveLayer ? ActiveLayer->bTraceComplex : true);
	const FViewportCursorLocation Cursor = ViewportClient->GetCursorWorldLocationFromMousePos();

	if (!bForceTrace
		&& bHoverRayCacheValid
		&& LastHoverWorld.Get() == World
		&& LastHoverLayerId == ActiveLayerId
		&& LastHoverTraceChannel == TraceChannel
		&& bLastHoverTraceComplex == bTraceComplex
		&& FMath::IsNearlyEqual(LastHoverMinNormalZ, Settings->MinimumFloorNormalZ)
		&& Cursor.GetOrigin().Equals(LastHoverRayOrigin, 0.01)
		&& Cursor.GetDirection().Equals(LastHoverRayDirection, 1e-6))
	{
		if (bIsProbeTool)
		{
			if (bHasHoverHit)
			{
				EvaluateProbeAtWorldHit(HoverHit, Settings->ProbeSurfaceTolerance, LastProbeResult);
			}
			else
			{
				LastProbeResult.Reset();
			}
		}
		return bHasHoverHit;
	}

	bHasHoverHit = false;
	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(CCSMeshLayerBrush), bTraceComplex);
	QueryParams.bTraceComplex = bTraceComplex;
	if (AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get())
	{
		QueryParams.AddIgnoredActor(Actor);
	}

	if (bIsProbeTool)
	{
		if (TraceChannel < ECC_OverlapAll_Deprecated)
		{
			bHasHoverHit = World->LineTraceSingleByChannel(
				HoverHit,
				Cursor.GetOrigin(),
				Cursor.GetOrigin() + Cursor.GetDirection() * HALF_WORLD_MAX,
				TraceChannel,
				QueryParams);
		}
	}
	else
	{
		bHasHoverHit = TraceLayerSurface(*World, ActiveLayerId,
			Cursor.GetOrigin(),
			Cursor.GetOrigin() + Cursor.GetDirection() * HALF_WORLD_MAX,
			QueryParams, HoverHit);
	}
	const FVector DocumentUp = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
	const double EffectiveMinNormalZ = bIsProbeTool ? UE_DOUBLE_KINDA_SMALL_NUMBER : Settings->MinimumFloorNormalZ;
	if (bHasHoverHit
		&& FVector::DotProduct(HoverHit.ImpactNormal, DocumentUp) < EffectiveMinNormalZ)
	{
		bHasHoverHit = false;
	}

	if (bIsProbeTool)
	{
		if (bHasHoverHit)
		{
			EvaluateProbeAtWorldHit(HoverHit, Settings->ProbeSurfaceTolerance, LastProbeResult);
		}
		else
		{
			LastProbeResult.Reset();
		}
	}

	LastHoverWorld = World;
	LastHoverRayOrigin = Cursor.GetOrigin();
	LastHoverRayDirection = Cursor.GetDirection();
	LastHoverLayerId = ActiveLayerId;
	LastHoverTraceChannel = TraceChannel;
	bLastHoverTraceComplex = bTraceComplex;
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
	if (bDirty)
	{
		MarkTargetPackageDirtyForPendingEdits();
	}
	RememberPreview();
	bEditingShape = false;
	bDrawingShape = false;
	bEditHasValidFloorMove = false;
	bHasEditPressMousePos = false;
	bEditMovedPastDeadzone = false;
	bShapeHasValidFloorEndpoint = false;
	bPainting = false;
	bHasLastPaintPosition = false;
	ShapeMinLocalZ = 0.0;
	ShapeMaxLocalZ = 0.0;
	ShapeLayerId.Invalidate();
	ShapePoints.Reset();
	ShapePreview.Reset();
	ShapeMeasurement = FText::GetEmpty();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(Settings && Settings->Tool == EComposableCameraMeshDrawTool::Select); }
}


void FComposableCameraMeshLayerEdMode::HandleToolSettingsChanged()
{
	// Released regions captured their own options. Changing tools cancels only
	// the active drag, so a queued Rectangle survives switching to Circle/Select.
	ResetInteraction();
	if (Settings)
	{
		EditPreview->SetOpacityScale(static_cast<float>(Settings->PreviewOpacityScale), Settings->Layers);
	}
	RebuildShapeOverlays();
	RefreshSelectionEditor();
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
}

void FComposableCameraMeshLayerEdMode::BeforeSelectionEdit()
{
	// Repeated Details notifications belong to the same drag. Retain its immutable base.
	if (!LiveShapeBase && !bLiveShapeRequested) { ResetInteraction(); }
	if (Settings) { Settings->Modify(); }
}

void FComposableCameraMeshLayerEdMode::ApplySelectedLayer()
{
	if (!CanMutateWorkingDocument() || !Settings || !SelectionEditor || !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)) { return; }
	const auto Previous = Settings->Layers[Settings->ActiveLayerIndex];
	const FGuid LayerId = Settings->GetActiveLayerId();
	Settings->Layers[Settings->ActiveLayerIndex] = SelectionEditor->Layer;
	Settings->Layers[Settings->ActiveLayerIndex].LayerId = LayerId;
	const auto& Current = Settings->Layers[Settings->ActiveLayerIndex];
	if (!FComposableCameraMeshLayerDefinition::StaticStruct()->CompareScriptStruct(&Previous, &Current, 0))
	{
		if (Previous.bEnabled != Current.bEnabled || Previous.Priority != Current.Priority) { Settings->NotifyLayerDataChanged(); }
		else
		{
			// Name/Profile/Channel are prospective metadata. Color changes only the render parameter.
			const FGuid PreviousRevision = Settings->DocumentRevision;
			Settings->TouchDocument();
			bDirty = Settings->DocumentRevision != SavedRevision;
			if (bDirty)
			{
				MarkTargetPackageDirtyForPendingEdits();
			}
			if (AuthoringIndex->IsCurrent(Settings->WorkingData, PreviousRevision))
			{
				AuthoringIndex->SetRevision(Settings->DocumentRevision);
			}
			EditPreview->UpdateLayerAppearance(Settings->Layers);
			DocumentBuild->RetagRevision(Settings->DocumentRevision);
			// Metadata can alias a current snapshot, but cannot make source captured
			// before another edit/deletion current again. Stale tasks must still rebase.
			for (auto& Task : PendingShapes)
			{ if (Task->BaseRevision == PreviousRevision) { Task->BaseRevision = Settings->DocumentRevision; } }
			if (Previous.TraceChannel != Current.TraceChannel || Previous.bTraceComplex != Current.bTraceComplex)
			{
				CancelPendingShapes();
				InvalidateHoverRayCache();
			}
			if (!bVisualizationDirty && !bEditPreviewDirty && !StrokeCoverage->HasPending() && !EditPreview->HasQueuedUpdates())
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
	if (!CanMutateWorkingDocument() || !HasSelectedShape() || !SelectionEditor) { return; }
	const FComposableCameraMeshAuthoredShape* FoundShape = Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
	if (!FoundShape || FoundShape->ControlPoints.IsEmpty()) { return; }
	FComposableCameraMeshAuthoredShape Shape = *FoundShape;
	const FName Name = Event.MemberProperty ? Event.MemberProperty->GetFName() : Event.GetPropertyName();
	if (Name == GET_MEMBER_NAME_CHECKED(UComposableCameraMeshLayerSelection, Position))
	{
		FVector2D PreviousPosition = (Shape.Type == EComposableCameraMeshShapeType::Circle)
			? Shape.ControlPoints[0]
			: FVector2D::ZeroVector;
		if (Shape.Type != EComposableCameraMeshShapeType::Circle)
		{
			for (const auto& Point : Shape.ControlPoints) { PreviousPosition += Point; }
			PreviousPosition /= static_cast<double>(Shape.ControlPoints.Num());
		}
		const FVector2D Delta = SelectionEditor->Position - PreviousPosition;
		for (auto& Point : Shape.ControlPoints) { Point += Delta; }
		const double DeltaZ = FMath::Abs(Shape.PlaneNormal.Z) > 1e-4
			? -(Shape.PlaneNormal.X * Delta.X + Shape.PlaneNormal.Y * Delta.Y) / Shape.PlaneNormal.Z
			: 0.0;
		for (auto& Erasure : Shape.Erasures)
		{
			Erasure.Center.X += Delta.X;
			Erasure.Center.Y += Delta.Y;
			Erasure.Center.Z += DeltaZ;
		}
	}
	else if (Shape.Type == EComposableCameraMeshShapeType::Rectangle)
	{
		const FVector2D SafeHalfSize(
			FMath::Max(SelectionEditor->Size.X, 0.0) * 0.5,
			FMath::Max(SelectionEditor->Size.Y, 0.0) * 0.5);
		Shape.ControlPoints = { SelectionEditor->Position - SafeHalfSize, SelectionEditor->Position + SafeHalfSize };
	}
	else if (Shape.Type == EComposableCameraMeshShapeType::Circle)
	{
		if (Shape.ControlPoints.Num() < 2) { return; }
		const FVector2D Radial = Shape.ControlPoints[1] - Shape.ControlPoints[0];
		const FVector2D RadialDir = (Radial.SizeSquared() > UE_DOUBLE_SMALL_NUMBER)
			? Radial.GetSafeNormal()
			: FVector2D(1.0, 0.0);
		Shape.ControlPoints[1] = Shape.ControlPoints[0] + RadialDir * FMath::Max(0.0, SelectionEditor->Radius);
	}
	else
	{
		if (SelectionEditor->Vertices.Num() < 3) { return; }
		Shape.ControlPoints = SelectionEditor->Vertices;
	}
	// Interactive changes stay native; completion commits source in the shape task's transaction.
	if (SelectionEditor->bInteractiveChange) { RequestLiveShapePreview(MoveTemp(Shape)); }
	else { CancelLiveShapePreview(); QueueShapeCreation(MoveTemp(Shape), GetSafeWorld()); }
}


void FComposableCameraMeshLayerEdMode::Render(
	const FSceneView* View,
	FViewport* Viewport,
	FPrimitiveDrawInterface* PDI)
{
	FEdMode::Render(View, Viewport, PDI);
	// Rendering only submits existing fill/controls. Full document resolution and
	// publication progress in Tick, including when the camera remains stationary.
	if (Settings && HasActiveTargetLevel() && !bVisualizationDirty && !DocumentBuild->HasPending()
		&& !StrokeTask && !StrokeCoverage->HasPending() && !EditPreview->HasQueuedUpdates())
	{
		// Retain the original path if publication is unavailable for an active Level.
		if (!EditPreview->IsReadyFor(TargetLevel.Get()))
		{
			UE::ComposableCamera::MeshEditor::DrawVisualization(PDI, AnchorTransform, GetVisualization(), Settings->Layers);
		}
	}
	if (Settings && CanMutateWorkingDocument())
	{
		if (!LiveDraftFill.Indices.IsEmpty()) { UE::ComposableCamera::MeshEditor::DrawShapePreview(PDI, AnchorTransform, LiveDraftFill); }
		for (int32 Index = 0; Index < PendingShapes.Num(); ++Index)
		{
			UE::ComposableCamera::MeshEditor::DrawShapePreview(PDI, AnchorTransform, GetPendingShapePreview(Index));
		}
	}

	if (Settings && HasActiveTargetLevel() && Settings->Tool != EComposableCameraMeshDrawTool::Select && Settings->bShowOccludedWireframe)
	{
		FLinearColor ActiveWireColor(0.35f, 0.85f, 1.0f, 0.45f);
		if (Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex))
		{
			ActiveWireColor = Settings->Layers[Settings->ActiveLayerIndex].DebugColor;
			ActiveWireColor.A = 0.55f;
		}
		for (const FShapeOverlay& Overlay : ShapeOverlays)
		{
			for (int32 Index = 0; Overlay.Outline.Num() >= 2 && Index < Overlay.Outline.Num(); ++Index)
			{
				PDI->DrawLine(Overlay.Outline[Index], Overlay.Outline[(Index + 1) % Overlay.Outline.Num()], ActiveWireColor, SDPG_Foreground, 0.85f);
			}
		}
	}

	if (Settings && HasActiveTargetLevel() && Settings->Tool == EComposableCameraMeshDrawTool::Select)
	{
		for (const FShapeOverlay& Overlay : ShapeOverlays)
		{
			if (bEditingShape && Overlay.ShapeId == SelectedShapeId) { continue; }
			const bool bSelected = Overlay.ShapeId == SelectedShapeId;
			FLinearColor Color = bSelected
				? FLinearColor::Yellow
				: (Overlay.bActiveLayer ? FLinearColor(0.4f, 0.85f, 1.0f, 1.0f) : (Overlay.LayerColor * 0.65f));
			Color.A = bSelected ? 1.0f : (Overlay.bActiveLayer ? 0.9f : 0.45f);
			const float LineThickness = bSelected ? 2.5f : (Overlay.bActiveLayer ? 1.25f : 0.75f);
			for (int32 Index = 0; Overlay.Outline.Num() >= 2 && Index < Overlay.Outline.Num(); ++Index)
			{
				PDI->DrawLine(Overlay.Outline[Index], Overlay.Outline[(Index + 1) % Overlay.Outline.Num()], Color, SDPG_Foreground, LineThickness);
			}
			if (bSelected || Overlay.bActiveLayer)
			{
				for (int32 Index = 0; Index < Overlay.Controls.Num(); ++Index)
				{
					const bool bPrimary = Index < Overlay.PrimaryControlCount;
					if (!bSelected && !bPrimary)
					{
						continue;
					}
					// Hit-proxy allocation only during editor picking, never camera evaluation.
					if (PDI->IsHitTesting()) { PDI->SetHitProxy(new HComposableCameraMeshShapeControl(Overlay.ShapeId, Index)); }
					const FLinearColor HandleColor = bSelected
						? (bPrimary ? FLinearColor::Yellow : FLinearColor(0.3f, 0.95f, 1.0f, 0.9f))
						: FLinearColor(0.4f, 0.85f, 1.0f, 0.7f);
					const float HandleSize = bSelected ? (bPrimary ? 14.0f : 9.5f) : 7.0f;
					PDI->DrawPoint(Overlay.Controls[Index], HandleColor, HandleSize, SDPG_Foreground);
					PDI->SetHitProxy(nullptr);
				}
			}
		}
	}
	if (bEditingShape && Settings)
	{
		const FVector Up = AnchorTransform.TransformVectorNoScale(FVector::UpVector).GetSafeNormal();
		const FLinearColor PreviewColor = (bHasHoverHit || bEditHasValidFloorMove) ? FLinearColor::Yellow : FLinearColor::Red;
		for (int32 Index = 0; ShapePreview.Num() >= 2 && Index < ShapePreview.Num(); ++Index)
		{
			PDI->DrawLine(AnchorTransform.TransformPosition(UE::ComposableCamera::MeshEditor::ShapePlanePosition(EditShape, ShapePreview[Index])) + Up * 2.0,
				AnchorTransform.TransformPosition(UE::ComposableCamera::MeshEditor::ShapePlanePosition(EditShape, ShapePreview[(Index + 1) % ShapePreview.Num()])) + Up * 2.0,
				PreviewColor, SDPG_Foreground, 2.5f);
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
	else if (bHasHoverHit && CanMutateWorkingDocument() && Settings && (Settings->Tool == EComposableCameraMeshDrawTool::Brush || Settings->Tool == EComposableCameraMeshDrawTool::Erase))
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
	else if (bHasHoverHit && Settings && Settings->Tool == EComposableCameraMeshDrawTool::Probe)
	{
		const FVector Normal = HoverHit.ImpactNormal.GetSafeNormal();
		FVector TangentX = FVector::CrossProduct(FVector::UpVector, Normal).GetSafeNormal();
		if (TangentX.IsNearlyZero()) { TangentX = FVector::ForwardVector; }
		const FVector TangentY = FVector::CrossProduct(Normal, TangentX).GetSafeNormal();

		const bool bMatched = !LastProbeResult.MatchedLayers.IsEmpty();
		const bool bMatchedMissingProfile = bMatched && !LastProbeResult.MatchedLayers[0].Profile.IsValid();
		const FLinearColor ProbeColor = !bMatched
			? (LastProbeResult.NearestRejectedLayerId.IsValid() ? FLinearColor(1.0f, 0.45f, 0.1f) : FLinearColor(0.95f, 0.2f, 0.2f))
			: (bMatchedMissingProfile ? FLinearColor(1.0f, 0.8f, 0.15f) : FLinearColor(0.15f, 0.95f, 0.35f));

		const FVector GroundPos = HoverHit.ImpactPoint;
		DrawCircle(PDI, GroundPos + Normal * 1.5, TangentX, TangentY, ProbeColor, 32.0f, 24, SDPG_Foreground, 2.0f);
		DrawCircle(PDI, GroundPos + Normal * 1.5, TangentX, TangentY, ProbeColor, 8.0f, 16, SDPG_Foreground, 1.5f);

		const double Tol = FMath::Max(0.0, Settings->ProbeSurfaceTolerance);
		if (Tol > 0.0)
		{
			const FVector TopTol = GroundPos + FVector(0.0, 0.0, Tol);
			const FVector BotTol = GroundPos - FVector(0.0, 0.0, Tol);
			PDI->DrawLine(BotTol, TopTol, ProbeColor, SDPG_Foreground, 1.5f);
			DrawCircle(PDI, TopTol, FVector::ForwardVector, FVector::RightVector, ProbeColor * 0.75f, 12.0f, 16, SDPG_Foreground, 1.0f);
			DrawCircle(PDI, BotTol, FVector::ForwardVector, FVector::RightVector, ProbeColor * 0.75f, 12.0f, 16, SDPG_Foreground, 1.0f);
		}

		for (int32 Idx = 0; Idx < LastProbeResult.MatchedLayers.Num(); ++Idx)
		{
			const FVector& SurfPos = LastProbeResult.MatchedLayers[Idx].SurfacePosition;
			PDI->DrawPoint(SurfPos, Idx == 0 ? FLinearColor::Green : FLinearColor::Yellow, Idx == 0 ? 12.0f : 8.0f, SDPG_Foreground);
		}
		if (!bMatched && LastProbeResult.NearestRejectedLayerId.IsValid())
		{
			PDI->DrawLine(GroundPos, LastProbeResult.NearestRejectedSurfacePosition, FLinearColor(1.0f, 0.35f, 0.1f), SDPG_Foreground, 2.5f);
			PDI->DrawPoint(LastProbeResult.NearestRejectedSurfacePosition, FLinearColor::Red, 10.0f, SDPG_Foreground);
		}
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

FText FComposableCameraMeshLayerEdMode::GetTargetLevelDisplayText() const
{
	if (!TargetLevel.IsValid())
	{
		if (UWorld* World = GetSafeWorld())
		{
			if (ULevel* CurrentLevel = World->GetCurrentLevel())
			{
				return FText::Format(
					LOCTEXT("DetachedTargetLevelFmt", "Target Level: {0} (Hidden / Detached)"),
					FText::FromString(FPackageName::GetShortName(CurrentLevel->GetOutermost()->GetName())));
			}
		}
		return LOCTEXT("NoTargetLevel", "Target Level: <None>");
	}
	if (!HasActiveTargetLevel())
	{
		return FText::Format(
			LOCTEXT("InactiveTargetLevelFmt", "Target Level: {0} (Hidden / Unloading)"),
			FText::FromString(FPackageName::GetShortName(TargetLevel->GetOutermost()->GetName())));
	}
	return FText::Format(
		LOCTEXT("TargetLevelFmt", "Target Level: {0}"),
		FText::FromString(FPackageName::GetShortName(TargetLevel->GetOutermost()->GetName())));
}

void FComposableCameraMeshLayerEdMode::HandleTargetLevelChanged()
{
	UWorld* World = GetSafeWorld();
	ULevel* CurrentLevel = World ? World->GetCurrentLevel() : nullptr;
	if (!World || (CurrentLevel == TargetLevel.Get() && (HasActiveTargetLevel() || (!CurrentLevel && bDocumentDetached))))
	{
		return;
	}
	if ((IsDirty() || NeedsFlushToStorageActor()) && CanFlushTargetLevel()
		&& World->ContainsLevel(TargetLevel.Get()))
	{
		ApplyWorkingDataToLevel(/*bLeavingLevel=*/true);
	}
	ResetOtherLevelPreviews();
	CancelInteraction();
	InitializeWorkingDocument();
	RefreshSelectionEditor();
	if (Toolkit.IsValid())
	{
		StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
		StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails();
	}
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
}

void FComposableCameraMeshLayerEdMode::HandlePackageSaved(
	const FString& /*PackageFileName*/,
	UPackage* SavedPackage,
	FObjectPostSaveContext SaveContext)
{
	if (bExiting
		|| !SavedPackage
		|| !SaveContext.SaveSucceeded()
		|| (SaveContext.GetSaveFlags() & SAVE_FromAutosave) != 0
		|| SaveContext.IsProceduralSave()
		|| SaveContext.IsCooking()
		|| (SaveContext.GetSaveFlags() & SAVE_KeepDirty) != 0
		|| !TargetLevel.IsValid()
		|| !Settings
		|| !LastAppliedRevision.IsValid()
		|| Settings->DocumentRevision != LastAppliedRevision
		|| IsCreatingShapes()
		|| bPainting
		|| NeedsFlushToStorageActor())
	{
		return;
	}

	AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get();
	if (!Actor
		|| Actor != LastAppliedActor.Get()
		|| Actor->GetEditorDataRevision() != LastAppliedActorRevision)
	{
		return;
	}

	UPackage* ActorPackage = Actor->GetPackage();
	UPackage* LevelPackage = TargetLevel->GetPackage();
	if (!ActorPackage || !LevelPackage)
	{
		return;
	}

	if (SavedPackage != ActorPackage && SavedPackage != LevelPackage)
	{
		return;
	}

	if (!ActorPackage->IsDirty() && (Actor->IsPackageExternal() || !LevelPackage->IsDirty()))
	{
		bPendingSaveCreatedActor = false;
		bPendingSaveNeedsDiscard = false;
		bDirty = false;
		CaptureSavedDocument();
	}
}

void FComposableCameraMeshLayerEdMode::HandlePreBeginPIE(const bool /*bIsSimulating*/)
{
	if (!bExiting && NeedsFlushToStorageActor()
		&& CanFlushTargetLevel() && !IsTargetLevelLocked())
	{
		ApplyWorkingDataToLevel();
	}
}

void FComposableCameraMeshLayerEdMode::HandlePreLevelRemovedFromWorld(ULevel* RemovedLevel, UWorld* InWorld)
{
	if (!bExiting
		&& RemovedLevel
		&& InWorld && InWorld == GetSafeWorld()
		&& RemovedLevel == TargetLevel.Get()
		&& !RemovedLevel->bIsBeingRemoved
		&& RemovedLevel->bIsVisible
		&& (IsDirty() || NeedsFlushToStorageActor()))
	{
		TGuardValue<bool> LevelRemovalGuard(bInLevelRemovalCallback, true);
		ApplyWorkingDataToLevel(/*bLeavingLevel=*/true);
	}
}

void FComposableCameraMeshLayerEdMode::DetachWorkingDocument()
{
	if (bPainting)
	{
		FinishStroke(/*bRevert=*/true);
	}
	ResetOtherLevelPreviews();
	CancelInteraction();
	CancelDocumentBuild();
	StrokeCoverage->Cancel();
	EditPreview->Reset();
	RetireEditingCheckpoint();
	Visualization.Reset();
	AuthoringIndex->Reset();
	bHistoricalPreview = false;
	bVisualizationDirty = false;
	bEditPreviewDirty = false;
	PreviewRevision.Invalidate();
	SelectedShapeId.Invalidate();
	EditControlIndex = INDEX_NONE;
	ShapeFeedback = FText::GetEmpty();
	ShapeMeasurement = FText::GetEmpty();
	ShapeOverlays.Reset();
	bHasHoverHit = false;
	HoverHit = FHitResult();
	bHoverRayCacheValid = false;
	LastHoverWorld.Reset();
	LastHoverLayerId.Invalidate();
	LastProbeResult.Reset();
	ProbeRuntimeCache.Reset();
	ProbeCacheRevision.Invalidate();
	TargetLevel.Reset();
	StorageActor.Reset();
	LoadedStorageActorRef.Reset();
	PendingSaveActor.Reset();
	bPendingSaveNeedsDiscard = false;
	bPendingSaveCreatedActor = false;
	bDirty = false;
	bDocumentDetached = true;
	LastAppliedRevision.Invalidate();
	LastAppliedActor.Reset();
	LastAppliedActorRevision = 0;
	// Keep a fresh valid session id so cross-level Undo/Redo stays armed while detached.
	CurrentDocumentSessionId = FGuid::NewGuid();
	const FGuid DetachedRevision = FGuid::NewGuid();
	if (Settings)
	{
		Settings->WorkingData.Reset();
		Settings->Layers.Reset();
		Settings->ActiveLayerIndex = 0;
		Settings->DocumentSessionId = CurrentDocumentSessionId;
		Settings->DocumentRevision = DetachedRevision;
	}
	if (!SavedDocument)
	{
		SavedDocument = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transient);
	}
	if (SavedDocument)
	{
		SavedDocument->WorkingData.Reset();
		SavedDocument->Layers.Reset();
		SavedDocument->ActiveLayerIndex = 0;
		SavedDocument->DocumentSessionId = CurrentDocumentSessionId;
		SavedDocument->DocumentRevision = DetachedRevision;
	}
	SavedRevision = DetachedRevision;
	SyncCachedCoverageLayers();
	if (SelectionEditor)
	{
		SelectionEditor->Layer = FComposableCameraMeshLayerDefinition();
		SelectionEditor->bHasShape = false;
		SelectionEditor->Vertices.Reset();
	}
	RefreshSelectionEditor();
	if (Toolkit.IsValid())
	{
		StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
		StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails();
	}
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
}

void FComposableCameraMeshLayerEdMode::HandleLevelRemovedFromWorld(ULevel* RemovedLevel, UWorld* InWorld)
{
	if (!bExiting && RemovedLevel && InWorld && InWorld == GetSafeWorld())
	{
		// EvaluateProbeAtWorldHit queries all loaded streaming sublevels, so any removed
		// sublevel in this world invalidates cached probe diagnostics and weak references.
		LastProbeResult.Reset();
		if (TargetLevel.Get() == RemovedLevel)
		{
			TGuardValue<bool> LevelRemovalGuard(bInLevelRemovalCallback, true);
			if (InWorld->GetCurrentLevel() != RemovedLevel)
			{
				HandleTargetLevelChanged();
			}
			else
			{
				DetachWorkingDocument();
			}
		}
	}
}

void FComposableCameraMeshLayerEdMode::HandleLevelAddedToWorld(ULevel* AddedLevel, UWorld* InWorld)
{
	if (!bExiting
		&& !HasActiveTargetLevel()
		&& AddedLevel
		&& AddedLevel->bIsVisible
		&& !AddedLevel->bIsBeingRemoved
		&& InWorld && InWorld == GetSafeWorld()
		&& AddedLevel == InWorld->GetCurrentLevel())
	{
		InitializeWorkingDocument();
		RefreshSelectionEditor();
		if (Toolkit.IsValid())
		{
			StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
			StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails();
		}
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports(false);
		}
	}
}

void FComposableCameraMeshLayerEdMode::ReconcileTargetLevelVisibility()
{
	if (bExiting || bReconcilingTargetLevelVisibility || bInLevelRemovalCallback)
	{
		return;
	}
	TGuardValue<bool> ReconcileGuard(bReconcilingTargetLevelVisibility, true);
	if (TargetLevel.IsValid()
		&& TargetLevel->IsPersistentLevel()
		&& !TargetLevel->bIsVisible
		&& !TargetLevel->bIsBeingRemoved)
	{
		TGuardValue<bool> LevelRemovalGuard(bInLevelRemovalCallback, true);
		if (IsDirty() || NeedsFlushToStorageActor())
		{
			ApplyWorkingDataToLevel(/*bLeavingLevel=*/true);
		}
		DetachWorkingDocument();
	}
	else if (!HasActiveTargetLevel())
	{
		UWorld* World = GetSafeWorld();
		ULevel* CurrentLevel = World ? World->GetCurrentLevel() : nullptr;
		if (CurrentLevel && CurrentLevel->bIsVisible && !CurrentLevel->bIsBeingRemoved)
		{
			InitializeWorkingDocument();
			RefreshSelectionEditor();
			if (Toolkit.IsValid())
			{
				StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument();
				StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshSelectionDetails();
			}
			if (GEditor)
			{
				GEditor->RedrawLevelEditingViewports(false);
			}
		}
	}
}

bool FComposableCameraMeshLayerEdMode::HasActiveTargetLevel() const
{
	return TargetLevel.IsValid() && TargetLevel->bIsVisible && !TargetLevel->bIsBeingRemoved;
}

bool FComposableCameraMeshLayerEdMode::CanFlushTargetLevel() const
{
	ULevel* Level = TargetLevel.Get();
	UWorld* World = Level ? Level->GetWorld() : nullptr;
	return Level && World && !World->IsBeingCleanedUp()
		&& !Level->bIsBeingRemoved
		&& (Level->bIsVisible || Level->IsPersistentLevel());
}

bool FComposableCameraMeshLayerEdMode::CanMutateWorkingDocument() const
{
	if (HasActiveTargetLevel())
	{
		return true;
	}
	// All editor sessions (Owner != nullptr), explicitly detached documents, and bound inactive
	// levels require an active visible target level before mutating Settings or spawning tasks.
	// Pure headless geometry unit tests without an Owner/World/TargetLevel still execute.
	return !Owner && !bDocumentDetached && !TargetLevel.IsValid() && !CurrentDocumentSessionId.IsValid();
}

bool FComposableCameraMeshLayerEdMode::IsTargetLevelLocked() const
{
	return TargetLevel.IsValid() && FLevelUtils::IsLevelLocked(TargetLevel.Get());
}

FText FComposableCameraMeshLayerEdMode::GetCompactSummaryText() const
{
	const int32 LayerCount = Settings ? Settings->Layers.Num() : 0;
	const int32 TriangleCount = Settings ? (Settings->WorkingData.Indices.Num() / 3) : 0;
	const int32 ShapeCount = Settings ? Settings->WorkingData.Shapes.Num() : 0;
	const FText StateText = !HasActiveTargetLevel()
		? LOCTEXT("SummaryDetached", "Detached (Level Hidden)")
		: (IsTargetLevelLocked()
			? LOCTEXT("SummaryLocked", "Level Locked")
			: (bStrokeReleased
				? LOCTEXT("SummaryStroke", "Stroking...")
				: (IsCreatingShapes()
					? LOCTEXT("SummaryProjecting", "Projecting...")
					: (IsDirty() ? LOCTEXT("SummaryUnsaved", "Unsaved") : LOCTEXT("SummarySaved", "Saved")))));
	return FText::Format(
		LOCTEXT("CompactSummaryFmt", "Layers: {0}  |  Shapes: {1}  |  Tris: {2}  |  {3}"),
		FText::AsNumber(LayerCount),
		FText::AsNumber(ShapeCount),
		FText::AsNumber(TriangleCount),
		StateText);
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
		!HasActiveTargetLevel() ? LOCTEXT("DetachedState", "Detached (Level Hidden)")
			: bStrokeReleased ? LOCTEXT("StrokeCompleting", "Completing brush stroke")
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
		return LOCTEXT("BrushInstructions", "Drag LMB to paint coverage in the selected Layer. [ / ] resizes Brush.\nHold Shift to temporarily erase. Overlapping strokes auto-merge. Ctrl+Z / Ctrl+Y undo / redo.");
	case EComposableCameraMeshDrawTool::Select:
		return LOCTEXT("SelectInstructions", "Click any Shape across enabled Layers to select it and its Layer. Drag interior to move across floors, or handles to resize.\nPolygon: drag cyan edge midpoints to insert a vertex; Ctrl+click a vertex to remove it. Delete removes the Shape.");
	case EComposableCameraMeshDrawTool::Erase:
		return LOCTEXT("EraseInstructions", "Drag LMB to erase coverage in the selected Layer. [ / ] resizes Brush.\nCtrl+Z restores the whole stroke; Ctrl+Y reapplies it.");
	case EComposableCameraMeshDrawTool::Probe:
		return LOCTEXT("ProbeInstructions", "Hover any floor in the viewport to simulate a runtime ground query against live working Layers.\nShows matched Layer priority order, vertical height delta, Profile action, or exact miss reason without entering PIE.");
	}
	return FText::GetEmpty();
}

void FComposableCameraMeshLayerEdMode::EvaluateProbeAtWorldHit(
	const FHitResult& GroundHit,
	double SurfaceTolerance,
	FProbeDiagnosticResult& OutResult) const
{
	OutResult.Reset();
	if (!Settings)
	{
		return;
	}

	OutResult.bHasGroundHit = true;
	OutResult.GroundPoint = GroundHit.ImpactPoint;
	OutResult.GroundNormal = GroundHit.ImpactNormal;

	const double EffectiveTolerance = FMath::Max(0.0, SurfaceTolerance);
	const double DiagnosticWindow = FMath::Max(EffectiveTolerance * 2.0, 200.0);

	const bool bCanQueryWorkingDocument = CanMutateWorkingDocument();
	// Lazily rebuild disposable BVH for live working document when DocumentRevision changes.
	if (bCanQueryWorkingDocument && ProbeCacheRevision != Settings->DocumentRevision)
	{
		ProbeCacheRevision = Settings->DocumentRevision;
		ProbeRuntimeCache.Reset();
		if (Settings->WorkingData.IsConsistent())
		{
			TMap<FGuid, int32> LayerMap;
			for (int32 LayerIdx = 0; LayerIdx < Settings->Layers.Num(); ++LayerIdx)
			{
				if (Settings->Layers[LayerIdx].LayerId.IsValid())
				{
					LayerMap.Add(Settings->Layers[LayerIdx].LayerId, LayerIdx);
				}
			}

			const int32 TriCount = Settings->WorkingData.Indices.Num() / 3;
			ProbeRuntimeCache.Vertices = Settings->WorkingData.Vertices;
			ProbeRuntimeCache.Indices.Reserve(Settings->WorkingData.Indices.Num());
			ProbeRuntimeCache.TriangleLayerIndices.Reserve(TriCount);
			for (int32 TriIdx = 0; TriIdx < TriCount; ++TriIdx)
			{
				const int32* MappedIdx = LayerMap.Find(Settings->WorkingData.TriangleLayerIds[TriIdx]);
				if (!MappedIdx)
				{
					continue;
				}
				const int32 Base = TriIdx * 3;
				const int32 I0 = Settings->WorkingData.Indices[Base];
				const int32 I1 = Settings->WorkingData.Indices[Base + 1];
				const int32 I2 = Settings->WorkingData.Indices[Base + 2];
				if (!ProbeRuntimeCache.Vertices.IsValidIndex(I0)
					|| !ProbeRuntimeCache.Vertices.IsValidIndex(I1)
					|| !ProbeRuntimeCache.Vertices.IsValidIndex(I2))
				{
					continue;
				}
				ProbeRuntimeCache.Indices.Add(I0);
				ProbeRuntimeCache.Indices.Add(I1);
				ProbeRuntimeCache.Indices.Add(I2);
				ProbeRuntimeCache.TriangleLayerIndices.Add(*MappedIdx);
			}
			ProbeRuntimeCache.RebuildSpatialIndex();
		}
	}

	// Stage 1: exact runtime height-band query [Ground + Tol, Ground - Tol] so an upper floor / balcony
	// of the same Layer never shadows a valid lower floor beneath the cursor.
	const double MatchBand = FMath::Max(EffectiveTolerance, 1.e-3);
	const FVector MatchOriginWorld = GroundHit.ImpactPoint + FVector(0.0, 0.0, MatchBand);
	const double MatchRayWorldDist = MatchBand * 2.0;

	auto CollectMatchesFromSurface = [&](
		const FComposableCameraMeshSurfaceRuntimeData& Surface,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FTransform& SurfaceTransform,
		AComposableCameraMeshSurfaceStorageActor* OwningActor)
	{
		const FVector LocalOrigin = SurfaceTransform.InverseTransformPosition(MatchOriginWorld);
		const FVector LocalDir = SurfaceTransform.InverseTransformVector(FVector::DownVector).GetSafeNormal();
		const double WorldPerLocal = SurfaceTransform.TransformVector(LocalDir).Length();
		if (WorldPerLocal <= UE_DOUBLE_SMALL_NUMBER)
		{
			return;
		}

		TArray<int32, TInlineAllocator<16>> HitLayerIndices;
		TArray<double, TInlineAllocator<16>> HitRayDists;
		FVector UnusedLocalPos = FVector::ZeroVector;
		double UnusedRayDist = 0.0;
		if (!Surface.QueryLocalRayLayers(
			LocalOrigin,
			LocalDir,
			MatchRayWorldDist / WorldPerLocal,
			MatchRayWorldDist / WorldPerLocal,
			Layers,
			HitLayerIndices,
			UnusedLocalPos,
			UnusedRayDist,
			nullptr,
			&HitRayDists))
		{
			return;
		}

		for (int32 ResIdx = 0; ResIdx < HitLayerIndices.Num(); ++ResIdx)
		{
			const int32 LayerIdx = HitLayerIndices[ResIdx];
			const FVector WorldSurfacePos = SurfaceTransform.TransformPosition(LocalOrigin + LocalDir * HitRayDists[ResIdx]);
			const double VerticalDelta = FMath::Abs(WorldSurfacePos.Z - GroundHit.ImpactPoint.Z);
			if (VerticalDelta > EffectiveTolerance)
			{
				continue;
			}
			const FComposableCameraMeshLayerDefinition& Layer = Layers[LayerIdx];
			if (OutResult.MatchedLayers.ContainsByPredicate([&](const FProbeMatchedLayer& Existing)
			{
				return Existing.StorageActor.Get() == OwningActor && Existing.LayerId == Layer.LayerId;
			}))
			{
				continue;
			}
			FProbeMatchedLayer& Match = OutResult.MatchedLayers.AddDefaulted_GetRef();
			Match.LayerId = Layer.LayerId;
			Match.LayerName = Layer.Name;
			Match.LayerOrder = LayerIdx;
			Match.Priority = Layer.Priority;
			Match.Profile = Layer.Profile.Get();
			Match.SurfacePosition = WorldSurfacePos;
			Match.VerticalDistance = VerticalDelta;
			Match.StorageActor = OwningActor;
		}
	};

	// Stage 2: wider diagnostic query (only when no enabled Layer matched within EffectiveTolerance)
	// with all Layers temporarily enabled so both height misses and disabled-layer coverage are diagnosed.
	const FVector DiagOriginWorld = GroundHit.ImpactPoint + FVector(0.0, 0.0, DiagnosticWindow);
	const double DiagRayWorldDist = DiagnosticWindow * 2.0;

	auto CollectMissDiagnosticsFromSurface = [&](
		const FComposableCameraMeshSurfaceRuntimeData& Surface,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FTransform& SurfaceTransform)
	{
		if (Layers.IsEmpty())
		{
			return;
		}
		const FVector LocalOrigin = SurfaceTransform.InverseTransformPosition(DiagOriginWorld);
		const FVector LocalDir = SurfaceTransform.InverseTransformVector(FVector::DownVector).GetSafeNormal();
		const double WorldPerLocal = SurfaceTransform.TransformVector(LocalDir).Length();
		if (WorldPerLocal <= UE_DOUBLE_SMALL_NUMBER)
		{
			return;
		}

		TArray<FComposableCameraMeshLayerDefinition, TInlineAllocator<16>> AllEnabledLayers;
		AllEnabledLayers.Reserve(Layers.Num());
		for (const FComposableCameraMeshLayerDefinition& L : Layers)
		{
			FComposableCameraMeshLayerDefinition Copy = L;
			Copy.bEnabled = true;
			AllEnabledLayers.Add(MoveTemp(Copy));
		}

		// First check exact match band for disabled layers covering this exact floor height.
		{
			const FVector LocalBandOrigin = SurfaceTransform.InverseTransformPosition(MatchOriginWorld);
			TArray<int32, TInlineAllocator<16>> BandLayerIndices;
			TArray<double, TInlineAllocator<16>> BandRayDists;
			FVector UnusedPos = FVector::ZeroVector;
			double UnusedDist = 0.0;
			if (Surface.QueryLocalRayLayers(
				LocalBandOrigin,
				LocalDir,
				MatchRayWorldDist / WorldPerLocal,
				MatchRayWorldDist / WorldPerLocal,
				AllEnabledLayers,
				BandLayerIndices,
				UnusedPos,
				UnusedDist,
				nullptr,
				&BandRayDists))
			{
				for (int32 ResIdx = 0; ResIdx < BandLayerIndices.Num(); ++ResIdx)
				{
					const int32 LayerIdx = BandLayerIndices[ResIdx];
					if (Layers[LayerIdx].bEnabled)
					{
						continue;
					}
					const FVector WorldSurfacePos = SurfaceTransform.TransformPosition(LocalBandOrigin + LocalDir * BandRayDists[ResIdx]);
					if (FMath::Abs(WorldSurfacePos.Z - GroundHit.ImpactPoint.Z) <= EffectiveTolerance)
					{
						OutResult.bHitDisabledLayerOnly = true;
						OutResult.DisabledLayerName = Layers[LayerIdx].Name;
						break;
					}
				}
			}
		}

		// Also inspect the wide diagnostic window for height-rejected enabled layers.
		TArray<int32, TInlineAllocator<16>> HitLayerIndices;
		TArray<double, TInlineAllocator<16>> HitRayDists;
		FVector UnusedLocalPos = FVector::ZeroVector;
		double UnusedRayDist = 0.0;
		if (Surface.QueryLocalRayLayers(
			LocalOrigin,
			LocalDir,
			DiagRayWorldDist / WorldPerLocal,
			DiagRayWorldDist / WorldPerLocal,
			Layers,
			HitLayerIndices,
			UnusedLocalPos,
			UnusedRayDist,
			nullptr,
			&HitRayDists))
		{
			for (int32 ResIdx = 0; ResIdx < HitLayerIndices.Num(); ++ResIdx)
			{
				const int32 LayerIdx = HitLayerIndices[ResIdx];
				const FVector WorldSurfacePos = SurfaceTransform.TransformPosition(LocalOrigin + LocalDir * HitRayDists[ResIdx]);
				const double VerticalDelta = FMath::Abs(WorldSurfacePos.Z - GroundHit.ImpactPoint.Z);
				const FComposableCameraMeshLayerDefinition& Layer = Layers[LayerIdx];
				if (VerticalDelta > EffectiveTolerance
					&& (!OutResult.NearestRejectedLayerId.IsValid() || VerticalDelta < OutResult.NearestRejectedDistance))
				{
					OutResult.NearestRejectedLayerId = Layer.LayerId;
					OutResult.NearestRejectedLayerName = Layer.Name;
					OutResult.NearestRejectedDistance = VerticalDelta;
					OutResult.NearestRejectedSurfacePosition = WorldSurfacePos;
				}
			}
		}
	};

	if (bCanQueryWorkingDocument)
	{
		CollectMatchesFromSurface(ProbeRuntimeCache, Settings->Layers, AnchorTransform, StorageActor.Get());
	}

	if (UWorld* World = GetSafeWorld())
	{
		for (TActorIterator<AComposableCameraMeshSurfaceStorageActor> It(World); It; ++It)
		{
			AComposableCameraMeshSurfaceStorageActor* OtherActor = *It;
			const ULevel* OtherLevel = IsValid(OtherActor) ? OtherActor->GetLevel() : nullptr;
			if (!OtherLevel || !OtherLevel->bIsVisible || OtherLevel->bIsBeingRemoved
				|| OtherLevel->bIsDisassociatingLevel
				|| OtherActor->IsActorBeingDestroyed()
				|| OtherActor == StorageActor.Get() || OtherLevel == TargetLevel.Get())
			{
				continue;
			}
			CollectMatchesFromSurface(OtherActor->GetRuntimeData(), OtherActor->GetLayers(), OtherActor->GetActorTransform(), OtherActor);
		}
	}

	if (OutResult.MatchedLayers.IsEmpty())
	{
		if (bCanQueryWorkingDocument)
		{
			CollectMissDiagnosticsFromSurface(ProbeRuntimeCache, Settings->Layers, AnchorTransform);
		}
		if (UWorld* World = GetSafeWorld())
		{
			for (TActorIterator<AComposableCameraMeshSurfaceStorageActor> It(World); It; ++It)
			{
				AComposableCameraMeshSurfaceStorageActor* OtherActor = *It;
				const ULevel* OtherLevel = IsValid(OtherActor) ? OtherActor->GetLevel() : nullptr;
				if (!OtherLevel || !OtherLevel->bIsVisible || OtherLevel->bIsBeingRemoved
					|| OtherLevel->bIsDisassociatingLevel
					|| OtherActor->IsActorBeingDestroyed()
					|| OtherActor == StorageActor.Get() || OtherLevel == TargetLevel.Get())
				{
					continue;
				}
				CollectMissDiagnosticsFromSurface(OtherActor->GetRuntimeData(), OtherActor->GetLayers(), OtherActor->GetActorTransform());
			}
		}
	}

	OutResult.MatchedLayers.Sort([](const FProbeMatchedLayer& A, const FProbeMatchedLayer& B)
	{
		if (A.Priority != B.Priority)
		{
			return A.Priority > B.Priority;
		}
		if (A.LayerOrder != B.LayerOrder)
		{
			return A.LayerOrder < B.LayerOrder;
		}
		const AComposableCameraMeshSurfaceStorageActor* StorageA = A.StorageActor.Get();
		const AComposableCameraMeshSurfaceStorageActor* StorageB = B.StorageActor.Get();
		if (StorageA != StorageB)
		{
			const FName PkgA = StorageA ? StorageA->GetOutermost()->GetFName() : NAME_None;
			const FName PkgB = StorageB ? StorageB->GetOutermost()->GetFName() : NAME_None;
			if (PkgA != PkgB)
			{
				return PkgA.LexicalLess(PkgB);
			}
			const FName NameA = StorageA ? StorageA->GetFName() : NAME_None;
			const FName NameB = StorageB ? StorageB->GetFName() : NAME_None;
			if (NameA != NameB)
			{
				return NameA.LexicalLess(NameB);
			}
		}
		return A.LayerId < B.LayerId;
	});

	auto DescribeProfile = [](const UComposableCameraMeshProfile* Profile) -> FString
	{
		if (!IsValid(Profile))
		{
			return TEXT("WARN: Profile == None");
		}
		switch (Profile->Type)
		{
		case EComposableCameraMeshProfileType::CameraType:
			return FString::Printf(TEXT("CameraType (%s)"),
				Profile->Camera.CameraType.IsNull() ? TEXT("None") : *Profile->Camera.CameraType.GetAssetName());
		case EComposableCameraMeshProfileType::Modifier:
			return FString::Printf(TEXT("Modifier (%d assets)"), Profile->ModifierAssets.Num());
		case EComposableCameraMeshProfileType::Action:
			return FString::Printf(TEXT("Action (%s)"),
				Profile->Action.ActionAsset.IsNull() ? TEXT("None") : *Profile->Action.ActionAsset.GetAssetName());
		case EComposableCameraMeshProfileType::Patch:
			return FString::Printf(TEXT("Patch (%s%s)"),
				Profile->Patch.PatchAsset.IsNull() ? TEXT("None") : *Profile->Patch.PatchAsset.GetAssetName(),
				Profile->Patch.bContextScoped ? TEXT(", Context") : TEXT(", Global"));
		}
		return Profile->GetName();
	};

	FString Report = FString::Printf(TEXT("Ground Hit: (%.1f, %.1f, %.1f)  Tol: %.1f cm\n"),
		GroundHit.ImpactPoint.X, GroundHit.ImpactPoint.Y, GroundHit.ImpactPoint.Z, EffectiveTolerance);

	if (!OutResult.MatchedLayers.IsEmpty())
	{
		Report += FString::Printf(TEXT("MATCH (%d Layer%s):\n"),
			OutResult.MatchedLayers.Num(),
			OutResult.MatchedLayers.Num() == 1 ? TEXT("") : TEXT("s"));
		for (int32 Idx = 0; Idx < OutResult.MatchedLayers.Num(); ++Idx)
		{
			const FProbeMatchedLayer& Hit = OutResult.MatchedLayers[Idx];
			Report += FString::Printf(TEXT("  #%d %s '%s' (Prio %d, Row %d, dZ %.2f cm) -> %s"),
				Idx + 1,
				Idx == 0 ? TEXT("[TOP]") : TEXT("     "),
				*Hit.LayerName.ToString(),
				Hit.Priority,
				Hit.LayerOrder,
				Hit.VerticalDistance,
				*DescribeProfile(Hit.Profile.Get()));
			if (Idx + 1 < OutResult.MatchedLayers.Num())
			{
				Report += TEXT("\n");
			}
		}
	}
	else if (OutResult.NearestRejectedLayerId.IsValid())
	{
		Report += FString::Printf(
			TEXT("MISS (Height Tolerance): Layer '%s' dZ = %.2f cm > SurfaceTolerance %.2f cm.\nTip: Disable Layer 'bTraceComplex' on stairs/grates or raise SurfaceTolerance."),
			*OutResult.NearestRejectedLayerName.ToString(),
			OutResult.NearestRejectedDistance,
			EffectiveTolerance);
	}
	else if (OutResult.bHitDisabledLayerOnly)
	{
		Report += FString::Printf(
			TEXT("MISS (Layer Disabled): Layer '%s' covers this point, but bEnabled is false."),
			*OutResult.DisabledLayerName.ToString());
	}
	else
	{
		Report += TEXT("MISS: No enabled Mesh Layer covers this floor position.");
	}

	OutResult.SummaryText = FText::FromString(Report);
}

FText FComposableCameraMeshLayerEdMode::GetProbeDiagnosticText() const
{
	if (!Settings || Settings->Tool != EComposableCameraMeshDrawTool::Probe)
	{
		return FText::GetEmpty();
	}
	if (!bHasHoverHit || !LastProbeResult.bHasGroundHit)
	{
		return LOCTEXT("ProbeHoverPrompt", "Hover the viewport floor to inspect simulated Mesh Layer hits, priority order, height delta, and Profile activation.");
	}
	return LastProbeResult.SummaryText;
}

#undef LOCTEXT_NAMESPACE
