// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/HitResult.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Subsystems/WorldSubsystem.h"
#include "UObject/SoftObjectPath.h"
#include "ComposableCameraMeshWorldSubsystem.generated.h"

class AComposableCameraMeshSurfaceStorageActor;
class AComposableCameraPlayerCameraManager;
class APlayerController;
class UComposableCameraMeshProfile;
class UComposableCameraNodeModifierDataAsset;
class UComposableCameraActionBase;
class UComposableCameraPatchHandle;
class UComposableCameraPatchManager;
struct FStreamableHandle;

/** Explicit surface queries and caller-driven Profile reconciliation. Never polls players or Pawns. */
UCLASS(BlueprintType)
class COMPOSABLECAMERASYSTEM_API UComposableCameraMeshWorldSubsystem : public UWorldSubsystem
{
	GENERATED_BODY()

public:
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	void RegisterStorageActor(AComposableCameraMeshSurfaceStorageActor* StorageActor);
	void UnregisterStorageActor(AComposableCameraMeshSurfaceStorageActor* StorageActor);

	/** Read-only query. Returns the top Layer matching the caller's valid blocking GroundHit. Never discovers ground or reads a Pawn. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	bool QueryMeshLayer(
		const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams,
		FComposableCameraMeshLayerQueryResult& OutResult) const;

	/** Read-only query at GroundHit.ImpactPoint XY. Returns enabled Layers within SurfaceTolerance of ground, top row first. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	bool QueryMeshLayers(
		const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams,
		TArray<FComposableCameraMeshLayerQueryResult>& OutResults) const;

	/** C++ query with inline result storage for repeated business-side calls. */
	bool QueryMeshLayersInline(
		const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams,
		FComposableCameraMeshLayerQueryResults& OutResults) const;

	/** Query the supplied ground and reconcile one local player. Invalid/missed ground also exits previous Layers. Retry on later calls while assets load.
	 *  Calls made during effect callbacks retain their request order and apply after the current mutation; the return value still reports geometric membership. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	bool UpdateMeshLayers(
		APlayerController* PlayerController,
		const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams);

	/** Stop using Mesh Layers for this player. Removes only effects owned by this subsystem.
	 *  Reentrant effect-callback calls are applied after the current mutation. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	void ClearMeshLayers(APlayerController* PlayerController);

protected:
	virtual bool DoesSupportWorldType(const EWorldType::Type WorldType) const override;

private:
	friend class FCCSReviewMeshReentryTest;
	friend class FComposableCameraMeshProfileDispatchTest;
	friend class FComposableCameraMeshProfilePreloadTest;
	friend class FComposableCameraMeshManualUpdateTest;
	struct FProfilePreloadState
	{
		TWeakObjectPtr<UComposableCameraMeshProfile> Profile;
		TArray<FSoftObjectPath, TInlineAllocator<3>> AssetPaths;
		/** Manual GC mirror also covers already-loaded transient test/PIE assets. */
		TArray<TObjectPtr<UObject>, TInlineAllocator<3>> LoadedAssets;
		TSharedPtr<FStreamableHandle> Handle;
		bool bResolved = false;
	};
	struct FActiveLayerState
	{
		TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor> StorageActor;
		FGuid LayerId;
		FName LayerName = NAME_None;
		TWeakObjectPtr<UComposableCameraMeshProfile> Profile;
		TArray<TWeakObjectPtr<UComposableCameraNodeModifierDataAsset>, TInlineAllocator<4>> ModifierInstances;
		/** One temporary Context per active Camera-bearing Layer. */
		FName OwnedCameraContextName = NAME_None;
		TWeakObjectPtr<UComposableCameraActionBase> ActionInstance;
		TWeakObjectPtr<UComposableCameraPatchManager> PatchManager;
		/** Manually GC-tracked by AddReferencedObjects; the Patch instance owns only a weak handle. */
		TObjectPtr<UComposableCameraPatchHandle> PatchHandle = nullptr;
		/** Latched true only when a finite Patch finishes naturally (not via Director teardown DestroyAll). */
		bool bPatchFinishedNaturally = false;
	};

	struct FPlayerLayerState
	{
		TWeakObjectPtr<APlayerController> PlayerController;
		TWeakObjectPtr<AComposableCameraPlayerCameraManager> CameraManager;
		/** Ordered lowest-priority (0) to highest-priority (Last()). Highest Camera-bearing entry owns the top temporary Context. */
		TArray<FActiveLayerState, TInlineAllocator<16>> ActiveLayers;
	};

	UFUNCTION()
	void OnPlayerOwnerEndPlay(AActor* Actor, EEndPlayReason::Type EndPlayReason);
	void UnbindPlayerOwners(FPlayerLayerState& State);

	void UpdatePlayerLayers(
		FPlayerLayerState& State,
		APlayerController* PlayerController,
		AComposableCameraPlayerCameraManager* CameraManager,
		TConstArrayView<FComposableCameraMeshLayerQueryResult> CurrentLayers);

	void EnterLayer(
		FPlayerLayerState& State,
		AComposableCameraPlayerCameraManager* CameraManager,
		const FComposableCameraMeshLayerQueryResult& Layer,
		int32 InsertActiveIndex = INDEX_NONE,
		FName InsertBelowCameraContextName = NAME_None);

	void ExitLayer(
		FActiveLayerState& LayerState,
		AComposableCameraPlayerCameraManager* CameraManager);

	void RemoveStateEffects(FPlayerLayerState& State);
	UComposableCameraPatchManager* ResolveContextScopedPatchManager(
		const FPlayerLayerState& State,
		const AComposableCameraPlayerCameraManager* CameraManager) const;
	bool QueryMeshLayersWithHysteresis(
		const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams,
		const FPlayerLayerState* ExistingState,
		FComposableCameraMeshLayerQueryResults& OutResults) const;
	FProfilePreloadState& EnsureProfilePreload(UComposableCameraMeshProfile* Profile);
	bool AreProfileAssetsReady(UComposableCameraMeshProfile* Profile);
	void RefreshProfilePreloads();

	TArray<TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>> StorageActors;
	TArray<FPlayerLayerState> PlayerStates;
	TArray<FProfilePreloadState> ProfilePreloads;

	/** External destruction callbacks may request more mutations. Complete the
	 *  current operation before applying these in FIFO order; queries stay immediate.
	 *  Requests observe owners weakly and never extend an Actor's lifetime. */
	enum class EMutation : uint8 { Update, Clear, RegisterStorage, UnregisterStorage, OwnerEndPlay, Deinitialize };
	struct FMutationRequest
	{
		EMutation Kind = EMutation::Clear;
		TWeakObjectPtr<APlayerController> Player;
		TWeakObjectPtr<AActor> Actor;
		FHitResult GroundHit;
		FComposableCameraMeshGroundQueryParams QueryParams;
	};
	bool SubmitMutation(const FMutationRequest& Request);
	bool ExecuteMutation(const FMutationRequest& Request);
	bool UpdateMeshLayersInternal(APlayerController* PlayerController, const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& QueryParams);
	void ClearMeshLayersInternal(TWeakObjectPtr<APlayerController> Owner);
	void RegisterStorageActorInternal(AComposableCameraMeshSurfaceStorageActor* StorageActor);
	void UnregisterStorageActorInternal(TWeakObjectPtr<AActor> RemovedStorage);
	void OnPlayerOwnerEndPlayInternal(TWeakObjectPtr<AActor> Owner);
	void DeinitializeInternal();
	TArray<FMutationRequest> PendingMutations;
	bool bProcessingMutation = false;
	bool bDeinitialized = false;
};
