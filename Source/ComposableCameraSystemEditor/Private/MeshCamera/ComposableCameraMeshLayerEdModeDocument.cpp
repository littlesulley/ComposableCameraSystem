// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"

#include "ComposableCameraSystemEditorModule.h"
#include "CoreGlobals.h"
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
#include "WorldPartition/ActorDescContainerInstance.h"
#include "WorldPartition/WorldPartition.h"
#include "WorldPartition/WorldPartitionActorDescInstance.h"
#include "WorldPartition/WorldPartitionHandle.h"
#include "WorldPartition/WorldPartitionHelpers.h"

#define LOCTEXT_NAMESPACE "ComposableCameraMeshLayerEdMode"

namespace
{
	bool FindWorldPartitionStorageActorDesc(
		const ULevel* Level,
		UActorDescContainerInstance*& OutContainer,
		FGuid& OutActorGuid,
		FName& OutActorPackage)
	{
		OutContainer = nullptr;
		OutActorGuid.Invalidate();
		OutActorPackage = NAME_None;

		UWorldPartition* WorldPartition = Level ? Level->GetWorldPartition() : nullptr;
		if (!WorldPartition || !WorldPartition->IsInitialized() || !WorldPartition->GetActorDescContainerInstance())
		{
			return false;
		}

		FWorldPartitionHelpers::ForEachActorDescInstance<AComposableCameraMeshSurfaceStorageActor>(
			WorldPartition,
			[&OutContainer, &OutActorGuid, &OutActorPackage](const FWorldPartitionActorDescInstance* ActorDescInstance)
			{
				if (ActorDescInstance && ActorDescInstance->IsValid() && ActorDescInstance->GetContainerInstance())
				{
					OutContainer = ActorDescInstance->GetContainerInstance();
					OutActorGuid = ActorDescInstance->GetGuid();
					OutActorPackage = ActorDescInstance->GetActorPackage();
					return false;
				}
				return true;
			});

		return OutContainer != nullptr && OutActorGuid.IsValid();
	}
}

bool FComposableCameraMeshLayerEdMode::InitializeWorkingDocument()
{
	UWorld* World = GetSafeWorld();
	if (!World || !Settings)
	{
		return false;
	}

	ULevel* NewTargetLevel = World->GetCurrentLevel();
	if (!NewTargetLevel || !NewTargetLevel->bIsVisible || NewTargetLevel->bIsBeingRemoved)
	{
		DetachWorkingDocument();
		return false;
	}

	CancelInteraction();
	CancelDocumentBuild();
	StrokeCoverage->Cancel();
	EditPreview->Reset();
	RetireEditingCheckpoint();
	if (!Visualization.Cells.IsEmpty() || Visualization.LocalBounds.bIsValid)
	{
		UE::ComposableCamera::MeshEditor::AsyncMeshLayerEdit([Retired = MoveTemp(Visualization)]() mutable { Retired.Reset(); });
		Visualization.Reset();
	}
	AuthoringIndex->Reset();
	bHistoricalPreview = false;
	PreviewRevision.Invalidate();
	SelectedShapeId.Invalidate();
	EditControlIndex = INDEX_NONE;
	ShapeFeedback = FText::GetEmpty();
	ShapeMeasurement = FText::GetEmpty();
	bHasHoverHit = false;
	HoverHit = FHitResult();
	bHoverRayCacheValid = false;
	LastHoverWorld.Reset();
	LastHoverLayerId.Invalidate();
	LastProbeResult.Reset();
	ProbeRuntimeCache.Reset();
	ProbeCacheRevision.Invalidate();

	bDocumentDetached = false;
	LoadedStorageActorRef.Reset();
	TargetLevel = NewTargetLevel;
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
		Settings->Layers.Reset();
		Settings->WorkingData.Reset();
	}
	Settings->ActiveLayerIndex = 0;

	if (Settings->Layers.IsEmpty())
	{
		Settings->Layers.AddDefaulted();
	}
	Settings->NormalizeLayers();
	CurrentDocumentSessionId = FGuid::NewGuid();
	Settings->DocumentSessionId = CurrentDocumentSessionId;
	Settings->DocumentRevision = FGuid::NewGuid();
	LastAppliedRevision.Invalidate();
	LastAppliedActor.Reset();
	LastAppliedActorRevision = 0;
	CaptureSavedDocument();
	bDirty = false;
	FLockedLevelDraft Draft;
	if (LockedDrafts.RemoveAndCopyValue(TargetLevel, Draft)
		&& Draft.Actor.HasSameIndexAndSerialNumber(LastAppliedActor)
		&& Draft.ActorRevision == LastAppliedActorRevision)
	{
		// Keep the actor checkpoint for Discard. A replaced, changed or undone actor wins over a stale draft.
		Settings->Layers = MoveTemp(Draft.Document->Layers);
		Settings->WorkingData = MoveTemp(Draft.Document->WorkingData);
		Settings->ActiveLayerIndex = Draft.Document->ActiveLayerIndex;
		Settings->DocumentRevision = Draft.Document->DocumentRevision;
		bDirty = true;
		MarkTargetPackageDirtyForPendingEdits();
	}
	bVisualizationDirty = true;
	bEditPreviewDirty = true;
	EditPreview->SetOpacityScale(static_cast<float>(Settings->PreviewOpacityScale), Settings->Layers);
	RebuildShapeOverlays();
	SyncCachedCoverageLayers();
	const auto* Actor = bDirty ? nullptr : StorageActor.Get();
	DocumentBuild->StartResident(Settings->WorkingData, Settings->Layers, Settings->DocumentRevision,
		Actor ? &Actor->GetEditorPreview() : nullptr, nullptr, true, GetViewportFocusLocal2D(), /*bStreamTiles=*/true);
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
		AComposableCameraMeshSurfaceStorageActor* Storage =
			Cast<AComposableCameraMeshSurfaceStorageActor>(Actor);
		if (IsValid(Storage) && !Storage->IsActorBeingDestroyed())
		{
			return Storage;
		}
	}

	// Legacy spatially-loaded World Partition maps may have an existing unloaded StorageActor
	// descriptor on disk. Load and pin it instead of returning nullptr and risking a duplicate.
	UActorDescContainerInstance* Container = nullptr;
	FGuid ActorGuid;
	FName ActorPackage = NAME_None;
	if (FindWorldPartitionStorageActorDesc(Level, Container, ActorGuid, ActorPackage))
	{
		FWorldPartitionReference LoadedRef(Container, ActorGuid);
		if (AComposableCameraMeshSurfaceStorageActor* LoadedStorage =
			Cast<AComposableCameraMeshSurfaceStorageActor>(LoadedRef.GetActor());
			IsValid(LoadedStorage) && !LoadedStorage->IsActorBeingDestroyed() && LoadedStorage->GetLevel() == Level)
		{
			LoadedStorageActorRef = MoveTemp(LoadedRef);
			if (UWorldPartition* WorldPartition = Level->GetWorldPartition())
			{
				WorldPartition->PinActors(TArray<FGuid>{ ActorGuid });
			}
			return LoadedStorage;
		}
		UE_LOG(LogComposableCameraSystemEditor, Warning,
			TEXT("Mesh layer lookup found unloaded World Partition storage actor '%s' (%s) for Level '%s', but could not load it."),
			*ActorGuid.ToString(),
			*ActorPackage.ToString(),
			*Level->GetOutermost()->GetName());
	}
	return nullptr;
}

AComposableCameraMeshSurfaceStorageActor*
FComposableCameraMeshLayerEdMode::FindOrCreateStorageActor()
{
	if (!CanFlushTargetLevel())
	{
		return nullptr;
	}
	ULevel* Level = TargetLevel.Get();
	if (!Level || FLevelUtils::IsLevelLocked(Level))
	{
		return nullptr;
	}

	if (AComposableCameraMeshSurfaceStorageActor* ExistingActor = StorageActor.Get())
	{
		return ExistingActor;
	}
	if (AComposableCameraMeshSurfaceStorageActor* FoundActor = FindStorageActor())
	{
		StorageActor = FoundActor;
		return FoundActor;
	}

	// Never spawn a duplicate storage actor if World Partition already tracks an unloaded one.
	UActorDescContainerInstance* ExistingWPContainer = nullptr;
	FGuid ExistingWPGuid;
	FName ExistingWPPackage = NAME_None;
	if (FindWorldPartitionStorageActorDesc(Level, ExistingWPContainer, ExistingWPGuid, ExistingWPPackage))
	{
		UE_LOG(LogComposableCameraSystemEditor, Warning,
			TEXT("Refusing to spawn a duplicate AComposableCameraMeshSurfaceStorageActor in Level '%s': unloaded World Partition actor '%s' (%s) already exists."),
			*Level->GetOutermost()->GetName(),
			*ExistingWPGuid.ToString(),
			*ExistingWPPackage.ToString());
		return nullptr;
	}

	UWorld* World = GetSafeWorld();
	if (!World)
	{
		return nullptr;
	}

	const bool bExternalActors = Level->ShouldCreateNewExternalActors() || Level->IsUsingExternalActors();
	FActorSpawnParameters SpawnParameters;
	SpawnParameters.OverrideLevel = Level;
	SpawnParameters.ObjectFlags = RF_Transactional;
	SpawnParameters.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
	if (bExternalActors)
	{
		// Let UWorld::SpawnActor generate a globally unique UAID name so OFPA external actor
		// packages never collide with or overwrite an unloaded actor package on disk.
		SpawnParameters.Name = NAME_None;
		SpawnParameters.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Requested;
	}
	else
	{
		SpawnParameters.Name = MakeUniqueObjectName(
			Level,
			AComposableCameraMeshSurfaceStorageActor::StaticClass(),
			TEXT("CCS_MeshSurfaceData"));
	}

	AComposableCameraMeshSurfaceStorageActor* NewActor =
		World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>(
			AComposableCameraMeshSurfaceStorageActor::StaticClass(),
			AnchorTransform,
			SpawnParameters);
	if (!NewActor)
	{
		return nullptr;
	}

	if (bExternalActors)
	{
		NewActor->SetActorLabel(TEXT("CCS_MeshSurfaceData"));
	}
	if (Level->IsUsingExternalActors() && !NewActor->IsPackageExternal())
	{
		NewActor->SetPackageExternal(true);
	}
	if (!Level->bIsVisible)
	{
		NewActor->bHiddenEdLevel = true;
	}
	StorageActor = NewActor;
	return NewActor;
}

bool FComposableCameraMeshLayerEdMode::ApplyWorkingDataToLevel(bool bLeavingLevel)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_Apply);
	if (!Settings || !CanFlushTargetLevel()) { return false; }
	const bool bLocked = IsTargetLevelLocked();
	if (bLocked && !bLeavingLevel)
	{
		return false;
	}
	while (bPainting || StrokeTransaction)
	{
		AdvancePainting(MAX_int32, 0.0, false);
		FinishStroke(false, true);
	}
	// Suspend any active outer editor transaction (e.g. UEditorLevelUtils::SetLevelVisibility's
	// "ToggleLevelVisibility") after closing StrokeTransaction so flushing pending shapes and
	// spawning/updating StorageActor never record into the outer undo entry while still dirtying packages.
	TGuardValue<ITransaction*> SuspendUndo(GUndo, nullptr);
	if (!FlushPendingShapes())
	{
		return false;
	}
	CancelInteraction();
	if (bLocked)
	{
		// Only a level switch or mode exit reaches here. No locked actor or package is modified.
		if (Settings->DocumentRevision != LastAppliedRevision)
		{
			FLockedLevelDraft& Draft = LockedDrafts.FindOrAdd(TargetLevel);
			Draft.Document = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transient);
			Draft.Document->Layers = MoveTemp(Settings->Layers);
			Draft.Document->WorkingData = MoveTemp(Settings->WorkingData);
			Draft.Document->ActiveLayerIndex = Settings->ActiveLayerIndex;
			Draft.Document->DocumentRevision = Settings->DocumentRevision;
			Draft.Actor = bPendingSaveCreatedActor ? PendingSaveActor : LastAppliedActor;
			Draft.ActorRevision = bPendingSaveCreatedActor && Draft.Actor.IsValid()
				? Draft.Actor->GetEditorDataRevision() : LastAppliedActorRevision;
		}
		return false;
	}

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
	const bool bHadStorageActor = StorageActor.IsValid() || (FindStorageActor() != nullptr);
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
	const auto& CurrentVisualization = GetVisualization();
	const bool bMissingNonEmptyCoverage = !UE::ComposableCamera::MeshEditor::HasVisualizationPatches(CurrentVisualization)
		&& UE::ComposableCamera::MeshEditor::HasRenderableAuthoringCoverage(Settings->WorkingData, Settings->Layers);
	const bool bKeptStoredPreview = !bVisualizationDirty && !StrokeCoverage->HasPending() && !DocumentBuild->HasPending()
		&& !bMissingNonEmptyCoverage
		&& UE::ComposableCamera::MeshEditor::MatchesEditorPreview(Actor->GetEditorPreview(), CurrentVisualization, Settings->Layers);
	bool bReusedCoverage = bKeptStoredPreview;
	if (!bKeptStoredPreview) { Actor->SetEditorPreview(PrepareSavePreview(bReusedCoverage)); }
	Actor->MarkPackageDirty();
	if (!Actor->IsPackageExternal())
	{
		TargetLevel->MarkPackageDirty();
	}
	LastAppliedRevision = Settings->DocumentRevision;
	LastAppliedActor = Actor;
	LastAppliedActorRevision = Actor->GetEditorDataRevision();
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
	const auto& CurrentVisualization = GetVisualization();
	const bool bMissingNonEmptyCoverage = !HasVisualizationPatches(CurrentVisualization)
		&& HasRenderableAuthoringCoverage(Settings->WorkingData, Settings->Layers);
	bOutReusedCoverage = Settings->WorkingData.IsConsistent() && !bVisualizationDirty
		&& !StrokeCoverage->HasPending() && !DocumentBuild->HasPending() && !bMissingNonEmptyCoverage;
	if (bOutReusedCoverage) { return SaveEditorPreview(CurrentVisualization, Settings->Layers); }
	// History misses/structural invalidation have no reusable exact cache. Resolve once
	// and retain it for subsequent editing rather than rebuilding again after Save.
	StrokeCoverage->Cancel();
	RetireEditingCheckpoint();
	AsyncMeshLayerEdit([Retired = MoveTemp(Visualization)]() mutable { Retired.Reset(); });
	BuildAuthoringVisualization(Settings->WorkingData, Settings->Layers, Visualization);
	SyncCachedCoverageLayers();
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
	SavedDocument->DocumentSessionId = Settings->DocumentSessionId;
	SavedRevision = Settings->DocumentRevision;
	LastAppliedRevision = Settings->DocumentRevision;
	AComposableCameraMeshSurfaceStorageActor* CurrentStorage = StorageActor.Get();
	LastAppliedActor = CurrentStorage;
	LastAppliedActorRevision = CurrentStorage ? CurrentStorage->GetEditorDataRevision() : 0;
	PendingSaveActor.Reset();
	bPendingSaveCreatedActor = false;
	bPendingSaveNeedsDiscard = false;
	RememberPreview();
}

void FComposableCameraMeshLayerEdMode::RefreshPendingSaveState()
{
	AComposableCameraMeshSurfaceStorageActor* Actor = PendingSaveActor.Get();
	if (!Actor)
	{
		Actor = StorageActor.Get();
	}
	const bool bHasCandidate = Actor && SavedDocument;
	if (!bHasCandidate)
	{
		bPendingSaveNeedsDiscard = false;
		return;
	}
	if (bPendingSaveCreatedActor && Actor == PendingSaveActor.Get())
	{
		bPendingSaveNeedsDiscard = true;
		return;
	}
	bool bActorDiffers = false;
	const auto& ActorLayers = Actor->GetLayers();
	if (ActorLayers.Num() != SavedDocument->Layers.Num())
	{
		bActorDiffers = true;
	}
	else
	{
		for (int32 Index = 0; Index < ActorLayers.Num(); ++Index)
		{
			if (!FComposableCameraMeshLayerDefinition::StaticStruct()->CompareScriptStruct(
				&ActorLayers[Index], &SavedDocument->Layers[Index], 0))
			{
				bActorDiffers = true;
				break;
			}
		}
		if (!bActorDiffers)
		{
			bActorDiffers = !FComposableCameraMeshSurfaceAuthoringData::StaticStruct()->CompareScriptStruct(
				&Actor->GetAuthoringData(), &SavedDocument->WorkingData, 0);
		}
	}
	bPendingSaveNeedsDiscard = bActorDiffers;
	if (bActorDiffers)
	{
		PendingSaveActor = Actor;
	}
}

void FComposableCameraMeshLayerEdMode::CleanupUnusedCreatedStorageActorIfClean()
{
	if (!bPendingSaveCreatedActor || bDirty || !Settings
		|| Settings->DocumentRevision != SavedRevision
		|| !PendingShapes.IsEmpty() || bPainting)
	{
		return;
	}
	if (AComposableCameraMeshSurfaceStorageActor* UnsavedActor = PendingSaveActor.Get())
	{
		ULevel* ActorLevel = UnsavedActor->GetLevel();
		if (!ActorLevel || !FLevelUtils::IsLevelLocked(ActorLevel))
		{
			bool bDestroyed = false;
			{
				TGuardValue<ITransaction*> SuspendUndo(GUndo, nullptr);
				if (UWorld* World = UnsavedActor->GetWorld())
				{
					bDestroyed = World->EditorDestroyActor(UnsavedActor, false);
				}
			}
			if (bDestroyed)
			{
				StorageActor.Reset();
				PendingSaveActor.Reset();
				bPendingSaveCreatedActor = false;
				bPendingSaveNeedsDiscard = false;
				LastAppliedActor.Reset();
				LastAppliedActorRevision = 0;
				LastAppliedRevision = SavedRevision;
			}
		}
	}
	else
	{
		PendingSaveActor.Reset();
		bPendingSaveCreatedActor = false;
		bPendingSaveNeedsDiscard = false;
		if (!StorageActor.IsValid())
		{
			LastAppliedActor.Reset();
			LastAppliedActorRevision = 0;
			LastAppliedRevision = SavedRevision;
		}
	}
}

bool FComposableCameraMeshLayerEdMode::CanDiscardWorkingData() const
{
	if (!CanMutateWorkingDocument() || !Settings || !SavedDocument)
	{
		return false;
	}
	if (bPendingSaveNeedsDiscard)
	{
		if (AComposableCameraMeshSurfaceStorageActor* Actor = PendingSaveActor.Get())
		{
			if (ULevel* ActorLevel = Actor->GetLevel(); ActorLevel && FLevelUtils::IsLevelLocked(ActorLevel))
			{
				return false;
			}
		}
	}
	return Settings->DocumentRevision != SavedRevision
		|| bPendingSaveNeedsDiscard || IsCreatingShapes() || bDrawingShape || bEditingShape || bPainting;
}

bool FComposableCameraMeshLayerEdMode::DiscardWorkingData()
{
	if (bPendingSaveNeedsDiscard)
	{
		if (AComposableCameraMeshSurfaceStorageActor* Actor = PendingSaveActor.Get())
		{
			if (ULevel* ActorLevel = Actor->GetLevel(); ActorLevel && FLevelUtils::IsLevelLocked(ActorLevel))
			{
				UE_LOG(LogComposableCameraSystemEditor, Warning,
					TEXT("Mesh layer discard blocked: pending-save storage actor belongs to locked Level '%s'."),
					*ActorLevel->GetOutermost()->GetName());
				return false;
			}
		}
	}
	if (!CanDiscardWorkingData()) { return false; }
	RememberPreview(); // Undo of Discard can reuse the committed edited display too.
	// Revert the unfinished stroke before recording Discard, so its Undo restores
	// only committed edits. Released Shapes have no source mutation to undo yet.
	FinishStroke(true);
	CancelInteraction();
	const bool bRestoreDocument = Settings->DocumentRevision != SavedRevision;
	const bool bHasPendingActor = bPendingSaveNeedsDiscard && PendingSaveActor.IsValid();
	const bool bTransactActorDiscard = bHasPendingActor && !bPendingSaveCreatedActor;
	FScopedTransaction Transaction(LOCTEXT("DiscardTransaction", "Discard Mesh Camera Layer Changes"),
		bRestoreDocument || bTransactActorDiscard);
	if (AComposableCameraMeshSurfaceStorageActor* Actor = bHasPendingActor ? PendingSaveActor.Get() : nullptr)
	{
		if (bPendingSaveCreatedActor)
		{
			bool bDestroyed = false;
			{
				TGuardValue<ITransaction*> SuspendUndo(GUndo, nullptr);
				UWorld* World = Actor->GetWorld();
				bDestroyed = World && World->EditorDestroyActor(Actor, false);
			}
			if (!bDestroyed)
			{
				Transaction.Cancel();
				UE_LOG(LogComposableCameraSystemEditor, Error, TEXT("Mesh layer discard failed: cannot remove the unsaved storage actor."));
				return false;
			}
			StorageActor.Reset();
			PendingSaveActor.Reset();
			bPendingSaveCreatedActor = false;
			bPendingSaveNeedsDiscard = false;
			LastAppliedActor.Reset();
			LastAppliedActorRevision = 0;
		}
		else
		{
			Actor->Modify();
			Actor->SetAuthoringData(SavedDocument->Layers, SavedDocument->WorkingData);
			Actor->MarkPackageDirty();
			if (!Actor->IsPackageExternal())
			{
				if (ULevel* Level = Actor->GetLevel()) { Level->MarkPackageDirty(); }
			}
			LastAppliedActor = Actor;
			LastAppliedActorRevision = Actor->GetEditorDataRevision();
			ULevel::LevelDirtiedEvent.Broadcast();
		}
		// Retain this weak identity until a successful Save (for existing saved actors).
		// Undo of Discard can restore the failed-save actor data, which another Discard must revert too.
	}
	else if (bPendingSaveCreatedActor && !PendingSaveActor.IsValid())
	{
		PendingSaveActor.Reset();
		bPendingSaveCreatedActor = false;
	}
	bPendingSaveNeedsDiscard = false;
	LastAppliedRevision = SavedRevision;
	if (bRestoreDocument)
	{
		Settings->Modify();
		Settings->Layers = SavedDocument->Layers;
		Settings->WorkingData = SavedDocument->WorkingData;
		Settings->ActiveLayerIndex = SavedDocument->ActiveLayerIndex;
		Settings->DocumentRevision = SavedRevision;
		Settings->DocumentSessionId = CurrentDocumentSessionId.IsValid()
			? CurrentDocumentSessionId
			: SavedDocument->DocumentSessionId;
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
	OpeningEditedRegions.Reset(); OpeningPublishedRegions.Reset(); bOpeningIndexInstalled = false;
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
	if (!DocumentBuild->IsResident() || !bOpeningIndexInstalled || !Settings || !HasActiveTargetLevel() || GIsTransacting) { return; }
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

void FComposableCameraMeshLayerEdMode::AdvanceDocumentPreview(const FVector2D& LocalFocus, bool bWait)
{
	using namespace UE::ComposableCamera::MeshEditor;
	if (!Settings || bExiting || GIsTransacting || !HasActiveTargetLevel() || !TargetLevel->GetWorld()
		|| TargetLevel->GetWorld()->IsBeingCleanedUp()) { return; }
	if (!DocumentBuild->IsResident() && (bPainting || StrokeTask || StrokeCoverage->HasPending())) { return; }
	if (bVisualizationDirty)
	{
		if (!DocumentBuild->HasPending())
		{
			if (!bHistoricalPreview) { EditPreview->CancelUpdate(); }
			CancelDocumentBuild();
			const FVector2D EffectiveFocus = LocalFocus.IsZero() ? GetViewportFocusLocal2D() : LocalFocus;
			DocumentBuild->StartResident(Settings->WorkingData, Settings->Layers, Settings->DocumentRevision,
				nullptr, &Visualization, !bHistoricalPreview, EffectiveFocus, /*bStreamTiles=*/!bHistoricalPreview);
			return; // Scheduling never performs a simultaneous whole-scene installation on an input boundary.
		}
		if (DocumentBuild->IsResident())
		{
			if (bWait) { DocumentBuild->Wait(); }
			const FGuid BaseRevision = DocumentBuild->GetRevision();
			const bool bStreaming = DocumentBuild->IsStreaming();
			FDocumentPreviewIndex Index;
			if (DocumentBuild->TakeIndex(BaseRevision, Index))
			{
				*AuthoringIndex = MoveTemp(Index.Index); OpeningCellSize = Index.CellSize; bOpeningIndexInstalled = true;
				OpeningRegionVisualization.CellSize = OpeningCellSize;
				OpeningRegionVisualization.LocalBounds = AuthoringIndex->GetProjectedBounds(Settings->Layers);
			}
			AdvanceOpeningRegions();
			if (bStreaming)
			{
				const double PublishStarted = FPlatformTime::Seconds();
				int32 PublishedBatches = 0;
				FPreparedEditPreview TileBatch;
				while ((bWait || PublishedBatches == 0 || FPlatformTime::Seconds() - PublishStarted < 0.0025)
					&& DocumentBuild->TakeTile(BaseRevision, TileBatch))
				{
					for (const auto& Tile : TileBatch.Tiles) { OpeningPublishedRegions.Add(Tile.Tile); }
					EditPreview->PublishPreparedRegions(*TargetLevel.Get(), AnchorTransform,
						Settings->Layers, MoveTemp(TileBatch), &OpeningEditedRegions);
					++PublishedBatches;
				}
			}
			else
			{
				FPreparedEditPreview Document;
				while (DocumentBuild->TakeTile(BaseRevision, Document))
				{
					bEditPreviewDirty = !EditPreview->PublishPreparedDocument(*TargetLevel.Get(), AnchorTransform,
						Settings->Layers, MoveTemp(Document), &OpeningEditedRegions);
				}
			}
			FDocumentPreviewResult Result;
			if (!DocumentBuild->Take(BaseRevision, Result)) { return; }
			if (bStreaming && !bHistoricalPreview)
			{
				bEditPreviewDirty = !EditPreview->FinalizeStreamedDocument(
					*TargetLevel.Get(), Result.Visualization.CellSize, OpeningPublishedRegions, OpeningEditedRegions);
			}
			const bool bIndexInstalled = bOpeningIndexInstalled;
			CancelDocumentBuild(); // Stops regional feedback before later primary deltas can supersede it.
			RetireEditingCheckpoint(); Visualization = MoveTemp(Result.Visualization);
			SyncCachedCoverageLayers();
			if (!bIndexInstalled) { *AuthoringIndex = MoveTemp(Result.Index); }
			else { AsyncMeshLayerEdit([Retired = MoveTemp(Result.Index)]() mutable { Retired.Reset(); }); }
			if (AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->SetRevision(Settings->DocumentRevision); }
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
			if (!AuthoringIndex->IsCurrent(Settings->WorkingData, PreviewRevision)) { AuthoringIndex->Build(Settings->WorkingData, PreviewRevision); }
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


void FComposableCameraMeshLayerEdMode::SyncCachedCoverageLayers()
{
	CachedCoverageLayers.Reset();
	CachedCoverageIndicesNum = 0;
	CachedCoverageVerticesNum = 0;
	CachedCoverageShapesNum = 0;
	if (!Settings) { return; }
	CachedCoverageIndicesNum = Settings->WorkingData.Indices.Num();
	CachedCoverageVerticesNum = Settings->WorkingData.Vertices.Num();
	CachedCoverageShapesNum = Settings->WorkingData.Shapes.Num();
	CachedCoverageLayers.Reserve(Settings->Layers.Num());
	for (const FComposableCameraMeshLayerDefinition& Layer : Settings->Layers)
	{
		FCachedCoverageLayer& Entry = CachedCoverageLayers.AddDefaulted_GetRef();
		Entry.LayerId = Layer.LayerId;
		Entry.Priority = Layer.Priority;
		Entry.bEnabled = Layer.bEnabled;
	}
}

bool FComposableCameraMeshLayerEdMode::TryRetainCoverageForAppendedEmptyLayers()
{
	if (!Settings || CachedCoverageLayers.IsEmpty()
		|| Settings->Layers.Num() <= CachedCoverageLayers.Num()
		|| Settings->WorkingData.Indices.Num() != CachedCoverageIndicesNum
		|| Settings->WorkingData.Vertices.Num() != CachedCoverageVerticesNum
		|| Settings->WorkingData.Shapes.Num() != CachedCoverageShapesNum)
	{
		return false;
	}
	for (int32 Index = 0; Index < CachedCoverageLayers.Num(); ++Index)
	{
		const auto& Current = Settings->Layers[Index];
		const auto& Previous = CachedCoverageLayers[Index];
		if (Current.LayerId != Previous.LayerId
			|| Current.Priority != Previous.Priority
			|| Current.bEnabled != Previous.bEnabled)
		{
			return false;
		}
	}
	for (int32 Index = CachedCoverageLayers.Num(); Index < Settings->Layers.Num(); ++Index)
	{
		const FGuid& AddedId = Settings->Layers[Index].LayerId;
		if (!AddedId.IsValid()
			|| Settings->WorkingData.TriangleLayerIds.Contains(AddedId)
			|| Settings->WorkingData.Shapes.ContainsByPredicate([&AddedId](const auto& Shape) { return Shape.LayerId == AddedId; }))
		{
			return false;
		}
	}

	bDirty = Settings->DocumentRevision != SavedRevision;
	if (bDirty)
	{
		MarkTargetPackageDirtyForPendingEdits();
	}
	SyncCachedCoverageLayers();
	if (AuthoringIndex->IsCurrent(Settings->WorkingData)) { AuthoringIndex->SetRevision(Settings->DocumentRevision); }
	EditPreview->UpdateLayerAppearance(Settings->Layers);
	DocumentBuild->RetagRevision(Settings->DocumentRevision);
	if (!bVisualizationDirty && !bEditPreviewDirty && !StrokeCoverage->HasPending() && !EditPreview->HasQueuedUpdates())
	{
		PreviewRevision = Settings->DocumentRevision;
		RememberPreview();
	}
	RebuildShapeOverlays();
	if (GEditor)
	{
		GEditor->RedrawLevelEditingViewports(false);
	}
	return true;
}

void FComposableCameraMeshLayerEdMode::MarkLayerDataDirty()
{
	CancelInteraction();
	if (TryRetainCoverageForAppendedEmptyLayers())
	{
		return;
	}
	RemoveOrphanedTriangles(/*bCompactUnusedVertices=*/false);
	RefreshDocumentState();
}

void FComposableCameraMeshLayerEdMode::MarkTargetPackageDirtyForPendingEdits()
{
	if (bExiting || !HasActiveTargetLevel() || IsTargetLevelLocked() || !TargetLevel.IsValid())
	{
		return;
	}

	ULevel* Level = TargetLevel.Get();
	if (!Level->IsUsingExternalActors())
	{
		if (UPackage* LevelPackage = Level->GetPackage(); LevelPackage && !LevelPackage->IsDirty())
		{
			Level->MarkPackageDirty();
		}
		return;
	}

	// OFPA saves (SaveCurrentLevel / SaveDirtyPackages / Open Level / New Level / Editor Close)
	// collect dirty external actor packages upfront before PreSaveExternalActors fires. Ensure
	// StorageActor exists outside active transactions and mark its external package dirty.
	TGuardValue<ITransaction*> SuspendUndo(GUndo, nullptr);
	const bool bHadStorageActor = StorageActor.IsValid() || (FindStorageActor() != nullptr);
	AComposableCameraMeshSurfaceStorageActor* Actor = FindOrCreateStorageActor();
	if (!Actor)
	{
		return;
	}
	if (!bHadStorageActor)
	{
		if (PendingSaveActor.Get() != Actor)
		{
			bPendingSaveCreatedActor = true;
		}
		PendingSaveActor = Actor;
		bPendingSaveNeedsDiscard = true;
	}
	if (UPackage* ActorPackage = Actor->GetPackage(); ActorPackage && !ActorPackage->IsDirty())
	{
		Actor->MarkPackageDirty();
	}
}

bool FComposableCameraMeshLayerEdMode::NeedsFlushToStorageActor() const
{
	if (!Settings || bDocumentDetached)
	{
		return false;
	}
	if (bPainting || IsCreatingShapes())
	{
		return true;
	}
	if (Settings->DocumentRevision != LastAppliedRevision)
	{
		return true;
	}
	const AComposableCameraMeshSurfaceStorageActor* CurrentStorage = StorageActor.Get();
	if (CurrentStorage
		&& (CurrentStorage != LastAppliedActor.Get()
			|| CurrentStorage->GetEditorDataRevision() != LastAppliedActorRevision))
	{
		return true;
	}
	if (bPendingSaveNeedsDiscard
		&& (!CurrentStorage
			|| CurrentStorage != LastAppliedActor.Get()
			|| CurrentStorage->GetEditorDataRevision() != LastAppliedActorRevision))
	{
		return true;
	}
	return bDirty && (!CurrentStorage || !LastAppliedRevision.IsValid());
}

void FComposableCameraMeshLayerEdMode::RefreshDocumentState()
{
	CancelDocumentBuild(); EditPreview->CancelUpdate();
	StrokeCoverage->Cancel();
	AuthoringIndex->Reset();
	bDirty = Settings && Settings->DocumentRevision != SavedRevision;
	if (bDirty)
	{
		MarkTargetPackageDirtyForPendingEdits();
	}
	bVisualizationDirty = true;
	bEditPreviewDirty = true;
	bHistoricalPreview = Settings && HasActiveTargetLevel() && EditPreview->QueueRestoreRevision(*TargetLevel.Get(), Settings->DocumentRevision);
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
	SyncCachedCoverageLayers();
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
	if (CurrentDocumentSessionId.IsValid() && Settings->DocumentSessionId != CurrentDocumentSessionId)
	{
		UE_LOG(LogComposableCameraSystemEditor, Warning,
			TEXT("Mesh layer undo/redo crossed a target level boundary (restored session %s != active session %s); restoring active level document instead."),
			*Settings->DocumentSessionId.ToString(),
			*CurrentDocumentSessionId.ToString());
		if (SavedDocument)
		{
			Settings->Layers = SavedDocument->Layers;
			Settings->WorkingData = SavedDocument->WorkingData;
			Settings->ActiveLayerIndex = SavedDocument->ActiveLayerIndex;
			Settings->DocumentRevision = SavedDocument->DocumentRevision;
			Settings->DocumentSessionId = CurrentDocumentSessionId;
			SavedDocument->DocumentSessionId = CurrentDocumentSessionId;
			SavedRevision = SavedDocument->DocumentRevision;
		}
		else if (AComposableCameraMeshSurfaceStorageActor* ExistingActor = StorageActor.Get())
		{
			Settings->Layers = ExistingActor->GetLayers();
			Settings->WorkingData = ExistingActor->GetAuthoringData();
			Settings->ActiveLayerIndex = 0;
			if (Settings->Layers.IsEmpty())
			{
				Settings->Layers.AddDefaulted();
			}
			Settings->NormalizeLayers();
			Settings->DocumentRevision = FGuid::NewGuid();
			Settings->DocumentSessionId = CurrentDocumentSessionId;
			CaptureSavedDocument();
		}
		else
		{
			Settings->Layers.Reset();
			Settings->Layers.AddDefaulted();
			Settings->WorkingData.Reset();
			Settings->ActiveLayerIndex = 0;
			Settings->NormalizeLayers();
			Settings->DocumentRevision = FGuid::NewGuid();
			Settings->DocumentSessionId = CurrentDocumentSessionId;
			CaptureSavedDocument();
		}
		SelectedShapeId.Invalidate();
		EditControlIndex = INDEX_NONE;
		bDirty = false;
	}
	Settings->NormalizeLayers();
	bDirty = Settings->DocumentRevision != SavedRevision;
	// If the user undid all edits back to the clean initial state before ever saving,
	// destroy the unsaved created storage actor non-transactionally so Ctrl+S never writes
	// an empty orphan OFPA package to disk.
	CleanupUnusedCreatedStorageActorIfClean();
	// Defense-in-depth: never leave duplicate live StorageActors in TargetLevel after Undo/Redo.
	if (ULevel* Level = TargetLevel.Get())
	{
		TArray<AComposableCameraMeshSurfaceStorageActor*> LiveStorageActors;
		for (AActor* LevelActor : Level->Actors)
		{
			AComposableCameraMeshSurfaceStorageActor* Storage =
				Cast<AComposableCameraMeshSurfaceStorageActor>(LevelActor);
			if (IsValid(Storage) && !Storage->IsActorBeingDestroyed())
			{
				LiveStorageActors.Add(Storage);
			}
		}
		if (LiveStorageActors.Num() > 1)
		{
			AComposableCameraMeshSurfaceStorageActor* Preferred = StorageActor.Get();
			if (!Preferred || !LiveStorageActors.Contains(Preferred))
			{
				Preferred = LiveStorageActors[0];
			}
			const bool bPendingWasDuplicate = PendingSaveActor.IsValid() && PendingSaveActor.Get() != Preferred;
			StorageActor = Preferred;
			if (!FLevelUtils::IsLevelLocked(Level))
			{
				TGuardValue<ITransaction*> SuspendUndo(GUndo, nullptr);
				for (AComposableCameraMeshSurfaceStorageActor* Candidate : LiveStorageActors)
				{
					if (Candidate != Preferred)
					{
						if (UWorld* World = Candidate->GetWorld())
						{
							World->EditorDestroyActor(Candidate, false);
						}
					}
				}
			}
			if (bPendingWasDuplicate)
			{
				PendingSaveActor = Preferred;
			}
			LastAppliedRevision.Invalidate();
			LastAppliedActor.Reset();
			LastAppliedActorRevision = 0;
		}
		else if (LiveStorageActors.Num() == 1 && !StorageActor.IsValid())
		{
			StorageActor = LiveStorageActors[0];
		}
		else if (LiveStorageActors.IsEmpty() && StorageActor.IsValid() && StorageActor->GetLevel() == Level)
		{
			StorageActor.Reset();
		}
	}
	RefreshPendingSaveState();
	if (StorageActor.Get() != LastAppliedActor.Get()
		|| (StorageActor.IsValid() && StorageActor->GetEditorDataRevision() != LastAppliedActorRevision))
	{
		LastAppliedRevision.Invalidate();
	}
	ShapeFeedback = FText::GetEmpty();
	RefreshDocumentState();
	RefreshSelectionEditor();
	if (Toolkit.IsValid()) { StaticCastSharedPtr<FComposableCameraMeshLayerModeToolkit>(Toolkit)->RefreshDocument(); }
}


void FComposableCameraMeshLayerEdMode::UpdateEditPreview()
{
	if (!Settings || !bEditingShape) { return; }
	const FComposableCameraMeshAuthoredShape* Original = Settings->WorkingData.Shapes.FindByPredicate(
		[this](const auto& Item) { return Item.ShapeId == SelectedShapeId; });
	if (!Original) { CancelInteraction(); return; }

	FVector LocalHit = FVector::ZeroVector;
	bool bUsingFloorHit = bHasHoverHit;
	if (bHasHoverHit)
	{
		LocalHit = AnchorTransform.InverseTransformPosition(HoverHit.ImpactPoint);
	}
	else if (bHoverRayCacheValid)
	{
		// Fallback to horizontal plane intersection when dragging a handle over a ledge, gap, or pillar.
		const FVector LocalOrigin = AnchorTransform.InverseTransformPosition(LastHoverRayOrigin);
		const FVector LocalDir = AnchorTransform.InverseTransformVector(LastHoverRayDirection).GetSafeNormal();
		if (FMath::Abs(LocalDir.Z) > 1.e-4)
		{
			const double RayT = (Original->PlaneOrigin.Z - LocalOrigin.Z) / LocalDir.Z;
			if (RayT > 0.0 && RayT < 100000.0)
			{
				LocalHit = LocalOrigin + LocalDir * RayT;
			}
			else
			{
				return;
			}
		}
		else
		{
			return;
		}
	}
	else
	{
		return;
	}

	EditShape = *Original;
	const FVector2D RawLocal2D(LocalHit.X, LocalHit.Y);
	const FVector2D Position = UE::ComposableCamera::MeshEditor::SnapShapePoint(RawLocal2D, Settings->ShapeGridSize);

	auto ShiftErasures = [&](const FVector2D& XYDelta, double ExtraElevationDeltaZ)
	{
		const double PlaneSlopeDeltaZ = FMath::Abs(EditShape.PlaneNormal.Z) > 1e-4
			? -(EditShape.PlaneNormal.X * XYDelta.X + EditShape.PlaneNormal.Y * XYDelta.Y) / EditShape.PlaneNormal.Z
			: 0.0;
		for (auto& Erasure : EditShape.Erasures)
		{
			Erasure.Center.X += XYDelta.X;
			Erasure.Center.Y += XYDelta.Y;
			Erasure.Center.Z += PlaneSlopeDeltaZ + ExtraElevationDeltaZ;
		}
	};

	if (EditShape.Type == EComposableCameraMeshShapeType::Rectangle
		&& EditShape.ControlPoints.Num() == 2
		&& EditControlIndex >= 0 && EditControlIndex < 8)
	{
		switch (EditControlIndex)
		{
		case 0: EditShape.ControlPoints[0] = Position; break;
		case 1: EditShape.ControlPoints[1] = Position; break;
		case 2: EditShape.ControlPoints[1].X = Position.X; EditShape.ControlPoints[0].Y = Position.Y; break;
		case 3: EditShape.ControlPoints[0].X = Position.X; EditShape.ControlPoints[1].Y = Position.Y; break;
		case 4: EditShape.ControlPoints[0].Y = Position.Y; break;
		case 5: EditShape.ControlPoints[1].X = Position.X; break;
		case 6: EditShape.ControlPoints[1].Y = Position.Y; break;
		case 7: EditShape.ControlPoints[0].X = Position.X; break;
		default: break;
		}
		if (bUsingFloorHit)
		{
			EditShape.ProjectionDistance = FMath::Max(
				Original->ProjectionDistance,
				FMath::Abs(LocalHit.Z - EditShape.PlaneOrigin.Z) + Settings->ProjectionDistance);
		}
	}
	else if (EditShape.Type == EComposableCameraMeshShapeType::Circle
		&& EditShape.ControlPoints.Num() == 2
		&& EditControlIndex >= 0 && EditControlIndex < 5)
	{
		if (EditControlIndex == 0)
		{
			const FVector2D Delta = Position - EditShape.ControlPoints[0];
			EditShape.ControlPoints[0] = Position;
			EditShape.ControlPoints[1] += Delta;
			double ElevationDeltaZ = 0.0;
			if (bUsingFloorHit)
			{
				ElevationDeltaZ = LocalHit.Z - Original->PlaneOrigin.Z;
				EditShape.PlaneOrigin.Z = LocalHit.Z;
			}
			ShiftErasures(Delta, ElevationDeltaZ);
		}
		else
		{
			const FVector2D Radial = Position - EditShape.ControlPoints[0];
			double NewRadius = Radial.Size();
			if (Settings->ShapeGridSize > 0.0)
			{
				NewRadius = FMath::Max(Settings->ShapeGridSize, FMath::GridSnap(NewRadius, Settings->ShapeGridSize));
			}
			const FVector2D Dir = NewRadius > UE_DOUBLE_SMALL_NUMBER
				? Radial.GetSafeNormal()
				: FVector2D(1.0, 0.0);
			EditShape.ControlPoints[1] = EditShape.ControlPoints[0] + Dir * NewRadius;
			if (bUsingFloorHit)
			{
				EditShape.ProjectionDistance = FMath::Max(
					Original->ProjectionDistance,
					FMath::Abs(LocalHit.Z - EditShape.PlaneOrigin.Z) + Settings->ProjectionDistance);
			}
		}
	}
	else if (EditShape.Type == EComposableCameraMeshShapeType::Polygon
		&& EditControlIndex >= Original->ControlPoints.Num()
		&& EditControlIndex < Original->ControlPoints.Num() * 2
		&& Original->ControlPoints.Num() < 256)
	{
		const int32 EdgeIdx = EditControlIndex - Original->ControlPoints.Num();
		EditShape.ControlPoints.Insert(Position, EdgeIdx + 1);
		if (bUsingFloorHit)
		{
			EditShape.ProjectionDistance = FMath::Max(
				Original->ProjectionDistance,
				FMath::Abs(LocalHit.Z - EditShape.PlaneOrigin.Z) + Settings->ProjectionDistance);
		}
	}
	else if (EditShape.ControlPoints.IsValidIndex(EditControlIndex))
	{
		EditShape.ControlPoints[EditControlIndex] = Position;
		if (bUsingFloorHit)
		{
			EditShape.ProjectionDistance = FMath::Max(
				Original->ProjectionDistance,
				FMath::Abs(LocalHit.Z - EditShape.PlaneOrigin.Z) + Settings->ProjectionDistance);
		}
	}
	else
	{
		const FVector2D RawDelta = RawLocal2D - EditDragStart;
		const FVector2D Delta = (!Original->ControlPoints.IsEmpty() && Settings->ShapeGridSize > 0.0)
			? (UE::ComposableCamera::MeshEditor::SnapShapePoint(Original->ControlPoints[0] + RawDelta, Settings->ShapeGridSize) - Original->ControlPoints[0])
			: UE::ComposableCamera::MeshEditor::SnapShapePoint(RawDelta, Settings->ShapeGridSize);
		for (auto& Point : EditShape.ControlPoints) { Point += Delta; }
		double ElevationDeltaZ = 0.0;
		if (bUsingFloorHit)
		{
			ElevationDeltaZ = LocalHit.Z - Original->PlaneOrigin.Z;
			EditShape.PlaneOrigin.Z = LocalHit.Z;
		}
		ShiftErasures(Delta, ElevationDeltaZ);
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
	const bool bUpdated = Settings && HasActiveTargetLevel()
		&& EditPreview->Update(*TargetLevel.Get(), AnchorTransform, GetVisualization(), Settings->Layers, DirtyBounds);
	bEditPreviewDirty = !bUpdated;
	if (bUpdated && !bVisualizationDirty) { bHistoricalPreview = false; PreviewRevision = Settings->DocumentRevision; RememberPreview(); }
	return bUpdated;
}


#undef LOCTEXT_NAMESPACE
