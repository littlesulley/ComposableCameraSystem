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

bool FComposableCameraMeshLayerEdMode::InitializeWorkingDocument()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return false;
	}

	TargetLevel = World->GetCurrentLevel();
	if (!TargetLevel.IsValid())
	{
		return false;
	}

	StorageActor = FindStorageActor();
	if (AComposableCameraMeshSurfaceStorageActor* ExistingActor = StorageActor.Get())
	{
		AnchorTransform = ExistingActor->GetActorTransform();
		Settings->Layers = ExistingActor->GetLayers();
		Settings->WorkingData = ExistingActor->GetAuthoringData();
	}
	else
	{
		AnchorTransform = FTransform::Identity;
		if (ULevelStreaming* StreamingLevel = FLevelUtils::FindStreamingLevel(TargetLevel.Get()))
		{
			AnchorTransform = StreamingLevel->LevelTransform;
		}
		Settings->WorkingData.Reset();
	}

	if (Settings->Layers.IsEmpty())
	{
		Settings->Layers.AddDefaulted();
	}
	Settings->NormalizeLayers();
	Settings->DocumentRevision = FGuid::NewGuid();
	CaptureSavedDocument();
	bDirty = false;
	bVisualizationDirty = true;
	bEditPreviewDirty = true;
	CancelDocumentBuild();
	AuthoringIndex->Reset();
	const auto* Actor = StorageActor.Get();
	DocumentBuild->StartResident(Settings->WorkingData, Settings->Layers, Settings->DocumentRevision,
		Actor ? &Actor->GetEditorPreview() : nullptr);
	return true;
}

AComposableCameraMeshSurfaceStorageActor*
FComposableCameraMeshLayerEdMode::FindStorageActor() const
{
	const ULevel* Level = TargetLevel.Get();
	if (!Level)
	{
		return nullptr;
	}

	for (AActor* Actor : Level->Actors)
	{
		if (AComposableCameraMeshSurfaceStorageActor* Storage =
			Cast<AComposableCameraMeshSurfaceStorageActor>(Actor))
		{
			return Storage;
		}
	}
	return nullptr;
}

AComposableCameraMeshSurfaceStorageActor*
FComposableCameraMeshLayerEdMode::FindOrCreateStorageActor()
{
	if (AComposableCameraMeshSurfaceStorageActor* ExistingActor = StorageActor.Get())
	{
		return ExistingActor;
	}

	ULevel* Level = TargetLevel.Get();
	UWorld* World = GetWorld();
	if (!Level || !World || FLevelUtils::IsLevelLocked(Level))
	{
		return nullptr;
	}

	FActorSpawnParameters SpawnParameters;
	SpawnParameters.OverrideLevel = Level;
	SpawnParameters.ObjectFlags = RF_Transactional;
	SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	SpawnParameters.Name = MakeUniqueObjectName(
		Level,
		AComposableCameraMeshSurfaceStorageActor::StaticClass(),
		TEXT("CCS_MeshSurfaceData"));

	AComposableCameraMeshSurfaceStorageActor* NewActor =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>(
			AComposableCameraMeshSurfaceStorageActor::StaticClass(),
			AnchorTransform,
			SpawnParameters);
	if (!NewActor)
	{
		return nullptr;
	}

	if (Level->IsUsingExternalActors() && !NewActor->IsPackageExternal())
	{
		NewActor->SetPackageExternal(true);
	}
	StorageActor = NewActor;
	return NewActor;
}

bool FComposableCameraMeshLayerEdMode::ApplyWorkingDataToLevel()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_Apply);
	if (IsCreatingShapes()) { return false; }
	if (!Settings || !TargetLevel.IsValid())
	{
		return false;
	}
	CancelInteraction();

	TArray<FGuid> PreviousIds;
	for (const auto& Layer : Settings->Layers) { PreviousIds.Add(Layer.LayerId); }
	Settings->NormalizeLayers();
	for (int32 Index = 0; Index < PreviousIds.Num(); ++Index)
	{
		if (PreviousIds[Index] != Settings->Layers[Index].LayerId)
		{
			CancelDocumentBuild(); StrokeCoverage->Cancel(); bVisualizationDirty = bEditPreviewDirty = true;
			break;
		}
	}
	// Complete existing exact work before compaction invalidates its source-count snapshot.
	// Reuse CPU coverage after the explicit interaction boundary; this step need not drain GPU publication.
	if (DocumentBuild->IsResident()) { AdvanceDocumentPreview(FVector2D::ZeroVector, true); }
	AdvanceStrokeCoverage(true);
	RemoveOrphanedTriangles();
	const bool bHadStorageActor = StorageActor.IsValid();
	AComposableCameraMeshSurfaceStorageActor* Actor = FindOrCreateStorageActor();
	if (!Actor)
	{
		UE_LOG(LogComposableCameraSystemEditor, Error,
			TEXT("Mesh layer apply failed: current Level is unavailable or locked."));
		return false;
	}

	if (PendingSaveActor.Get() != Actor) { bPendingSaveCreatedActor = !bHadStorageActor; }
	PendingSaveActor = Actor;
	bPendingSaveNeedsDiscard = true;
	Actor->Modify();
	Actor->SetAuthoringData(Settings->Layers, Settings->WorkingData);
	const bool bKeptStoredPreview = !bVisualizationDirty && !StrokeCoverage->HasPending() && !DocumentBuild->HasPending()
		&& UE::ComposableCamera::MeshEditor::MatchesEditorPreview(Actor->GetEditorPreview(), GetVisualization(), Settings->Layers);
	bool bReusedCoverage = bKeptStoredPreview;
	if (!bKeptStoredPreview) { Actor->SetEditorPreview(PrepareSavePreview(bReusedCoverage)); }
	Actor->MarkPackageDirty();
	TargetLevel->MarkPackageDirty();
	ULevel::LevelDirtiedEvent.Broadcast();
	return true;
}

bool FComposableCameraMeshLayerEdMode::SaveWorkingData()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_Save);
	const double SaveStarted = FPlatformTime::Seconds();
	if (!ApplyWorkingDataToLevel())
	{
		return false;
	}
	AComposableCameraMeshSurfaceStorageActor* Actor = StorageActor.Get();
	if (!Actor || !TargetLevel.IsValid())
	{
		return false;
	}
	const double PreviewFinished = FPlatformTime::Seconds();

	TArray<UPackage*> PackagesToSave;
	if (!Actor->IsPackageExternal())
	{
		PackagesToSave.AddUnique(TargetLevel->GetPackage());
	}
	PackagesToSave.AddUnique(Actor->GetPackage());
	const FEditorFileUtils::EPromptReturnCode Result =
		FEditorFileUtils::PromptForCheckoutAndSave(
			PackagesToSave,
			false,
			false);
	const double PackagesFinished = FPlatformTime::Seconds();
	if (Result != FEditorFileUtils::PR_Success)
	{
		UE_LOG(LogComposableCameraSystemEditor, Warning,
			TEXT("Mesh layer data was applied but its package was not saved."));
		return false;
	}

	bDirty = false;
	CaptureSavedDocument();
	const double SaveFinished = FPlatformTime::Seconds();
	UE_LOG(LogComposableCameraSystemEditor, Log,
		TEXT("Saved %d mesh layers and %d authored triangles to Level '%s'. Save ms: apply=%.2f packages=%.2f checkpoint=%.2f total=%.2f; vertices=%d/%d."),
		Settings->Layers.Num(),
		Settings->WorkingData.Indices.Num() / 3,
		*TargetLevel->GetOutermost()->GetName(),
		(PreviewFinished - SaveStarted) * 1000,
		(PackagesFinished - PreviewFinished) * 1000,
		(SaveFinished - PackagesFinished) * 1000,
		(SaveFinished - SaveStarted) * 1000,
		Settings->WorkingData.Vertices.Num(),
		Actor->GetRuntimeData().Vertices.Num());
	return true;
}

FComposableCameraMeshSurfaceEditorPreview FComposableCameraMeshLayerEdMode::PrepareSavePreview(bool& bOutReusedCoverage)
{
	using namespace UE::ComposableCamera::MeshEditor;
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_SavePreview);
	bOutReusedCoverage = Settings->WorkingData.IsConsistent() && !bVisualizationDirty
		&& !StrokeCoverage->HasPending() && !DocumentBuild->HasPending();
	if (bOutReusedCoverage) { return SaveEditorPreview(GetVisualization(), Settings->Layers); }
	// History misses/structural invalidation have no reusable exact cache. Resolve once
	// and retain it for subsequent editing rather than rebuilding again after Save.
	RetireEditingCheckpoint();
	AsyncMeshLayerEdit([Retired = MoveTemp(Visualization)]() mutable { Retired.Reset(); });
	BuildAuthoringVisualization(Settings->WorkingData, Settings->Layers, Visualization);
	bVisualizationDirty = false; bEditPreviewDirty = true; PreviewRevision.Invalidate();
	return SaveEditorPreview(Visualization, Settings->Layers);
}

void FComposableCameraMeshLayerEdMode::CaptureSavedDocument()
{
	if (!Settings) { return; }
	if (!SavedDocument)
	{
		SavedDocument = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transient);
	}
	SavedDocument->Layers = Settings->Layers;
	SavedDocument->WorkingData = Settings->WorkingData;
	SavedDocument->ActiveLayerIndex = Settings->ActiveLayerIndex;
	SavedDocument->DocumentRevision = Settings->DocumentRevision;
	SavedRevision = Settings->DocumentRevision;
	PendingSaveActor.Reset();
	bPendingSaveCreatedActor = false;
	bPendingSaveNeedsDiscard = false;
	RememberPreview();
}

void FComposableCameraMeshLayerEdMode::RefreshPendingSaveState()
{
	AComposableCameraMeshSurfaceStorageActor* Actor = PendingSaveActor.Get();
	bPendingSaveNeedsDiscard = Actor && SavedDocument;
	if (!bPendingSaveNeedsDiscard || bPendingSaveCreatedActor) { return; }
	const auto& ActorLayers = Actor->GetLayers();
	if (ActorLayers.Num() != SavedDocument->Layers.Num()) { return; }
	for (int32 Index = 0; Index < ActorLayers.Num(); ++Index)
	{
		if (!FComposableCameraMeshLayerDefinition::StaticStruct()->CompareScriptStruct(
			&ActorLayers[Index], &SavedDocument->Layers[Index], 0)) { return; }
	}
	bPendingSaveNeedsDiscard = !FComposableCameraMeshSurfaceAuthoringData::StaticStruct()->CompareScriptStruct(
		&Actor->GetAuthoringData(), &SavedDocument->WorkingData, 0);
}

bool FComposableCameraMeshLayerEdMode::CanDiscardWorkingData() const
{
	return Settings && SavedDocument && (Settings->DocumentRevision != SavedRevision
		|| bPendingSaveNeedsDiscard || IsCreatingShapes() || bDrawingShape || bEditingShape || bPainting);
}

bool FComposableCameraMeshLayerEdMode::DiscardWorkingData()
{
	if (!CanDiscardWorkingData()) { return false; }
	RememberPreview(); // Undo of Discard can reuse the committed edited display too.
	// Revert the unfinished stroke before recording Discard, so its Undo restores
	// only committed edits. Released Shapes have no source mutation to undo yet.
	FinishStroke(true);
	CancelInteraction();
	const bool bRestoreDocument = Settings->DocumentRevision != SavedRevision;
	FScopedTransaction Transaction(LOCTEXT("DiscardTransaction", "Discard Mesh Camera Layer Changes"),
		bRestoreDocument || bPendingSaveNeedsDiscard);
	if (AComposableCameraMeshSurfaceStorageActor* Actor = bPendingSaveNeedsDiscard ? PendingSaveActor.Get() : nullptr)
	{
		Actor->Modify();
		if (bPendingSaveCreatedActor)
		{
			UWorld* World = Actor->GetWorld();
			if (!World || !World->EditorDestroyActor(Actor, true))
			{
				Transaction.Cancel();
				UE_LOG(LogComposableCameraSystemEditor, Error, TEXT("Mesh layer discard failed: cannot remove the unsaved storage actor."));
				return false;
			}
		}
		else
		{
			Actor->SetAuthoringData(SavedDocument->Layers, SavedDocument->WorkingData);
			Actor->MarkPackageDirty();
			if (ULevel* Level = Actor->GetLevel()) { Level->MarkPackageDirty(); }
			ULevel::LevelDirtiedEvent.Broadcast();
		}
		// Retain this weak identity until a successful Save. Undo of Discard can
		// restore the failed-save actor data, which another Discard must revert too.
	}
	bPendingSaveNeedsDiscard = false;
	if (bRestoreDocument)
	{
		Settings->Modify();
		Settings->Layers = SavedDocument->Layers;
		Settings->WorkingData = SavedDocument->WorkingData;
		Settings->ActiveLayerIndex = SavedDocument->ActiveLayerIndex;
		Settings->DocumentRevision = SavedRevision;
		Settings->NormalizeLayers();
	}
	SelectedShapeId.Invalidate();
	EditControlIndex = INDEX_NONE;
	ShapeFeedback = FText::GetEmpty();
	bHasHoverHit = false;
	RefreshDocumentState();
	RefreshSelectionEditor();
	if (Toolkit.IsValid()) { StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument(); }
	return true;
}


void FComposableCameraMeshLayerEdMode::CancelDocumentBuild()
{
	DocumentBuild->Cancel(); OpeningRegionCoverage->Cancel();
	if (!OpeningRegionVisualization.Cells.IsEmpty() || OpeningRegionVisualization.LocalBounds.bIsValid)
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(OpeningRegionVisualization)]() mutable { Retired.Reset(); });
		OpeningRegionVisualization.Reset();
	}
	OpeningEditedRegions.Reset(); bOpeningIndexInstalled = false;
}

void FComposableCameraMeshLayerEdMode::QueueOpeningRegion(const FBox2D& DirtyBounds)
{
	if (!DirtyBounds.bIsValid || !bOpeningIndexInstalled) { return; }
	const double RegionSize = OpeningCellSize * 32.0;
	const FIntPoint Min(FMath::FloorToInt(DirtyBounds.Min.X / RegionSize), FMath::FloorToInt(DirtyBounds.Min.Y / RegionSize));
	const FIntPoint Max(FMath::FloorToInt(DirtyBounds.Max.X / RegionSize), FMath::FloorToInt(DirtyBounds.Max.Y / RegionSize));
	for (int32 Y = Min.Y; Y <= Max.Y; ++Y) { for (int32 X = Min.X; X <= Max.X; ++X) { OpeningEditedRegions.Add(FIntPoint(X, Y)); } }
	// Resolve whole render regions, not just new Brush triangles: priority, neighbors and Erase holes stay exact.
	const FBox2D Bounds(FVector2D(Min.X, Min.Y) * RegionSize,
		FVector2D(Max.X + 1, Max.Y + 1) * RegionSize - FVector2D(OpeningCellSize * 1.e-6));
	OpeningRegionCoverage->Queue(Settings->WorkingData, Settings->Layers, *AuthoringIndex,
		Bounds, INDEX_NONE, OpeningCellSize, false);
}

void FComposableCameraMeshLayerEdMode::AdvanceOpeningRegions()
{
	if (!DocumentBuild->IsResident() || !bOpeningIndexInstalled || !Settings || !TargetLevel.IsValid() || GIsTransacting) { return; }
	using namespace UE::ComposableCamera::MeshEditor;
	FPreparedEditPreview Prepared; bool bFull = false;
	while (OpeningRegionCoverage->TakePrepared(Prepared, bFull))
	{
		if (bFull) { EditPreview->PublishPreparedDocument(*TargetLevel.Get(), AnchorTransform, Settings->Layers, MoveTemp(Prepared)); }
		else { EditPreview->PublishPreparedRegions(*TargetLevel.Get(), AnchorTransform, Settings->Layers, MoveTemp(Prepared)); }
	}
	FBox2D Changed(ForceInit);
	OpeningRegionCoverage->Advance(OpeningRegionVisualization, Changed, bFull);
}

void FComposableCameraMeshLayerEdMode::AdvanceDocumentPreview(const FVector2D& /*LocalFocus*/, bool bWait)
{
	using namespace UE::ComposableCamera::MeshEditor;
	if (!Settings || bExiting || GIsTransacting || !TargetLevel.IsValid() || !TargetLevel->GetWorld()
		|| TargetLevel->GetWorld()->IsBeingCleanedUp()) { return; }
	if (!DocumentBuild->IsResident() && (bPainting || StrokeTask || StrokeCoverage->HasPending())) { return; }
	if (bVisualizationDirty)
	{
		if (!DocumentBuild->HasPending())
		{
			if (!bHistoricalPreview) { EditPreview->CancelUpdate(); }
			CancelDocumentBuild();
			DocumentBuild->StartResident(Settings->WorkingData, Settings->Layers, Settings->DocumentRevision, nullptr, &Visualization, !bHistoricalPreview);
			return; // Scheduling never performs a simultaneous whole-scene installation on an input boundary.
		}
		if (DocumentBuild->IsResident())
		{
			if (bWait) { DocumentBuild->Wait(); }
			const FGuid BaseRevision = DocumentBuild->GetRevision();
			FDocumentPreviewIndex Index;
			if (DocumentBuild->TakeIndex(BaseRevision, Index))
			{
				*AuthoringIndex = MoveTemp(Index.Index); OpeningCellSize = Index.CellSize; bOpeningIndexInstalled = true;
				OpeningRegionVisualization.CellSize = OpeningCellSize;
				OpeningRegionVisualization.LocalBounds = AuthoringIndex->GetProjectedBounds(Settings->Layers);
			}
			AdvanceOpeningRegions();
			FPreparedEditPreview Document;
			while (DocumentBuild->TakeTile(BaseRevision, Document))
			{
				bEditPreviewDirty = !EditPreview->PublishPreparedDocument(*TargetLevel.Get(), AnchorTransform,
					Settings->Layers, MoveTemp(Document), &OpeningEditedRegions);
			}
			FDocumentPreviewResult Result;
			if (!DocumentBuild->Take(BaseRevision, Result)) { return; }
			const bool bIndexInstalled = bOpeningIndexInstalled;
			CancelDocumentBuild(); // Stops regional feedback before later primary deltas can supersede it.
			RetireEditingCheckpoint(); Visualization = MoveTemp(Result.Visualization);
			if (!bIndexInstalled) { *AuthoringIndex = MoveTemp(Result.Index); }
			else { AsyncMeshLayerEdit([Retired = MoveTemp(Result.Index)]() mutable { Retired.Reset(); }); }
			bVisualizationDirty = false;
			if (bHistoricalPreview) { bHistoricalPreview = false; bEditPreviewDirty = false; }
			if (!bPainting && !StrokeCoverage->HasPending() && !bEditPreviewDirty && !EditPreview->HasQueuedUpdates())
			{ PreviewRevision = Settings->DocumentRevision; RememberPreview(); }
			else { PreviewRevision.Invalidate(); }
			return;
		}
		// Retained only for callers explicitly using the old progressive build API.
		const double Started = FPlatformTime::Seconds();
		FPreparedEditPreview Tile;
		for (; FPlatformTime::Seconds() - Started < 0.004; )
		{
			if (!DocumentBuild->TakeTile(Settings->DocumentRevision, Tile)) { break; }
			bEditPreviewDirty = !EditPreview->QueuePreparedUpdate(*TargetLevel.Get(), MoveTemp(Tile), false);
		}
		FDocumentPreviewResult Result;
		if (!DocumentBuild->Take(Settings->DocumentRevision, Result)) { return; }
		RetireEditingCheckpoint(); Visualization = MoveTemp(Result.Visualization); *AuthoringIndex = MoveTemp(Result.Index);
		bVisualizationDirty = false;
		if (bHistoricalPreview)
		{
			// Exact historical buffers are already being restored. A tiny startup
			// region must not overwrite a complete tile, nor trigger a second full upload.
			bHistoricalPreview = false; bEditPreviewDirty = false;
			if (!EditPreview->HasQueuedUpdates()) { PreviewRevision = Settings->DocumentRevision; RememberPreview(); }
			return;
		}
		FPreparedEditPreview Complete; Complete.CellSize = Visualization.CellSize;
		bEditPreviewDirty = !EditPreview->QueuePreparedUpdate(*TargetLevel.Get(), MoveTemp(Complete));
	}
	else if (bEditPreviewDirty || (!EditPreview->IsReadyFor(TargetLevel.Get()) && !EditPreview->HasQueuedUpdates()))
	{
		// Shape completion already supplied exact coverage. Reuse it and assemble
		// tiles asynchronously; no full synchronous upload from Render remains.
		bEditPreviewDirty = !EditPreview->QueueUpdate(*TargetLevel.Get(), GetVisualization());
		EditPreview->LaunchQueuedTileWork(Settings->Layers);
	}
}

void FComposableCameraMeshLayerEdMode::PrepareUndo()
{
	RememberPreview();
	// Retain every accepted source stamp and close its transaction. Undo will
	// replace this document; coverage, assembly and uploads have no value here.
	CancelPendingShapes(); CancelDocumentBuild(); StrokeCoverage->Cancel(); EditPreview->CancelUpdate();
	bVisualizationDirty = bEditPreviewDirty = true;
	PreviewRevision.Invalidate();
	AdvancePainting(MAX_int32, 0.0, false);
	FinishStroke(false, true);
	CancelInteraction();
	RefreshDocumentState();
}

void FComposableCameraMeshLayerEdMode::RememberPreview()
{
	// Temporary fill and intermediate slider values must never acquire history identities.
	// Property transactions retain their source bookends; capture once after completion.
	if (bLiveShapeVisible || GIsTransacting || (GEditor && GEditor->IsTransactionActive())) { return; }
	// Transaction restoration can change Settings before PostUndo is called.
	// Never label an older or partially published display with the new revision.
	if (Settings && PreviewRevision == Settings->DocumentRevision && !bVisualizationDirty && !bEditPreviewDirty
		&& !bPainting && !StrokeTask && !DocumentBuild->HasPending() && !StrokeCoverage->HasPending())
	{
		// Keep the editable base and the displayed revision together. Move polygons
		// into an immutable checkpoint; no full cache copy on the editor thread.
		if ((!EditingCheckpoint || !Visualization.Cells.IsEmpty() || Visualization.LocalBounds.bIsValid)
			&& !EditPreview->HasQueuedUpdates() && EditPreview->IsReadyFor(TargetLevel.Get()))
		{
			using namespace UE::ComposableCamera::MeshEditor;
			if (!AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->Build(Settings->WorkingData); }
			auto Checkpoint = MakeShared<FEditPreviewCheckpoint, ESPMode::ThreadSafe>();
			Checkpoint->Revision = PreviewRevision; Checkpoint->Visualization = MoveTemp(Visualization); Visualization.Reset();
			Checkpoint->Index = *AuthoringIndex;
			Checkpoint->AllocatedBytes = sizeof(FEditPreviewCheckpoint) + Checkpoint->Index.GetAllocatedSize()
				+ Checkpoint->Visualization.Cells.GetAllocatedSize() + Checkpoint->Visualization.CellsByGrid.GetAllocatedSize();
			RetireEditingCheckpoint(); EditingCheckpoint = MoveTemp(Checkpoint);
		}
		EditPreview->RememberRevision(PreviewRevision, SavedRevision, EditingCheckpoint);
	}
}

const UE::ComposableCamera::MeshEditor::FResolvedSurfaceVisualization& FComposableCameraMeshLayerEdMode::GetVisualization() const
{
	// A freshly completed mutable cache wins until RememberPreview moves it.
	return EditingCheckpoint && Visualization.Cells.IsEmpty() && !Visualization.LocalBounds.bIsValid
		? EditingCheckpoint->Visualization : Visualization;
}

void FComposableCameraMeshLayerEdMode::RetireEditingCheckpoint()
{
	if (EditingCheckpoint)
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit( [Retired = MoveTemp(EditingCheckpoint)]() mutable { Retired.Reset(); });
	}
}


void FComposableCameraMeshLayerEdMode::MarkLayerDataDirty()
{
	CancelInteraction();
	RemoveOrphanedTriangles();
	RefreshDocumentState();
}

void FComposableCameraMeshLayerEdMode::RefreshDocumentState()
{
	CancelDocumentBuild(); EditPreview->CancelUpdate();
	StrokeCoverage->Cancel();
	AuthoringIndex->Reset();
	bDirty = Settings && Settings->DocumentRevision != SavedRevision;
	bVisualizationDirty = true;
	bEditPreviewDirty = true;
	bHistoricalPreview = Settings && TargetLevel.IsValid() && EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision);
	RetireEditingCheckpoint();
	if (bHistoricalPreview)
	{
		bEditPreviewDirty = false;
		EditingCheckpoint = EditPreview->FindCheckpoint(Settings->DocumentRevision);
		if (EditingCheckpoint)
		{
			// Discard/Undo may leave another revision's mutable polygons in the mode.
			// Retire them instead of choosing them over the restored immutable base.
			if (!Visualization.Cells.IsEmpty() || Visualization.LocalBounds.bIsValid)
			{
				UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit( [Retired = MoveTemp(Visualization)]() mutable { Retired.Reset(); });
				Visualization.Reset();
			}
			*AuthoringIndex = EditingCheckpoint->Index; bVisualizationDirty = false;
		}
	}
	RebuildShapeOverlays();
	if (GEditor) { GEditor->RedrawLevelEditingViewports(); }
}

void FComposableCameraMeshLayerEdMode::PostUndo(bool bSuccess)
{
	if (!bSuccess || !Settings || bExiting) { return; }
	// Settings has already changed. Invalidate display provenance before any
	// interaction boundary can try to remember/relabel the still-older mesh.
	bVisualizationDirty = bEditPreviewDirty = true; PreviewRevision.Invalidate();
	// Undo has already restored the authoritative UObject. Never apply queued work
	// or restore a pre-stroke checkpoint over that restored document.
	StrokeTask.Reset(); QueuedStamps.Reset(); DeferredStrokes.Reset(); QueuedStampIndex = 0; StrokeCoverage->Cancel(); EditPreview->CancelUpdate();
	if (StrokeTransaction) { StrokeTransaction->Cancel(); StrokeTransaction.Reset(); }
	StrokeStartData.Reset(); bStrokeReleased = false;
	CancelInteraction();
	Settings->NormalizeLayers();
	RefreshPendingSaveState();
	ShapeFeedback = FText::GetEmpty();
	RefreshDocumentState();
	RefreshSelectionEditor();
	if (Toolkit.IsValid()) { StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument(); }
}


void FComposableCameraMeshLayerEdMode::UpdateEditPreview()
{
	if (!Settings || !bEditingShape || !bHasHoverHit) { return; }
	const FComposableCameraMeshAuthoredShape* Original = Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
	if (!Original) { CancelInteraction(); return; }
	EditShape = *Original;
	const FVector LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
	const FVector2D Position = UE::ComposableCamera::MeshEditor::SnapShapePoint(FVector2D(LocalHit.X, LocalHit.Y), Settings->ShapeGridSize);
	if (EditShape.ControlPoints.IsValidIndex(EditControlIndex))
	{
		const FVector2D Delta = Position - EditShape.ControlPoints[EditControlIndex];
		EditShape.ControlPoints[EditControlIndex] = Position;
		if (EditShape.Type == EComposableCameraMeshShapeType::Circle && EditControlIndex == 0)
		{
			EditShape.ControlPoints[1] += Delta;
			const double DeltaZ = FMath::Abs(EditShape.PlaneNormal.Z) > 1e-4
				? -(EditShape.PlaneNormal.X * Delta.X + EditShape.PlaneNormal.Y * Delta.Y) / EditShape.PlaneNormal.Z
				: 0.0;
			for (auto& Erasure : EditShape.Erasures)
			{
				Erasure.Center.X += Delta.X;
				Erasure.Center.Y += Delta.Y;
				Erasure.Center.Z += DeltaZ;
			}
		}
	}
	else
	{
		const FVector2D Delta = UE::ComposableCamera::MeshEditor::SnapShapePoint(Position - EditDragStart, Settings->ShapeGridSize);
		for (auto& Point : EditShape.ControlPoints) { Point += Delta; }
		const double DeltaZ = FMath::Abs(EditShape.PlaneNormal.Z) > 1e-4
			? -(EditShape.PlaneNormal.X * Delta.X + EditShape.PlaneNormal.Y * Delta.Y) / EditShape.PlaneNormal.Z
			: 0.0;
		for (auto& Erasure : EditShape.Erasures)
		{
			Erasure.Center.X += Delta.X;
			Erasure.Center.Y += Delta.Y;
			Erasure.Center.Z += DeltaZ;
		}
	}
	UE::ComposableCamera::MeshEditor::BuildShapeOutline(EditShape, ShapePreview);
	bEditHasValidFloorMove = true;
	RequestLiveShapePreview(EditShape);
}


bool FComposableCameraMeshLayerEdMode::UpdateCachedPreview(const FBox2D* DirtyBounds)
{
	// Synchronous callers have already installed this revision's mutable cache,
	// including an empty result. Never fall back to an older checkpoint for it.
	if (Settings && EditingCheckpoint && EditingCheckpoint->Revision != Settings->DocumentRevision) { RetireEditingCheckpoint(); }
	const bool bUpdated = Settings && TargetLevel.IsValid()
		&& EditPreview->Update(*TargetLevel.Get(), AnchorTransform, GetVisualization(), Settings->Layers, DirtyBounds);
	bEditPreviewDirty = !bUpdated;
	if (bUpdated && !bVisualizationDirty) { bHistoricalPreview = false; PreviewRevision = Settings->DocumentRevision; RememberPreview(); }
	return bUpdated;
}


#undef LOCTEXT_NAMESPACE
