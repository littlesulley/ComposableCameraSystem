// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"

#include "Components/PrimitiveComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/World.h"
#include "Engine/AssetManager.h"
#include "Engine/StreamableManager.h"
#include "GameFramework/PlayerController.h"
#include "MeshCamera/ComposableCameraMeshProfileState.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Actions/ComposableCameraActionBase.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#if !UE_BUILD_SHIPPING
#include "ComposableCameraSystemModule.h"
#include "EngineUtils.h"
#include "HAL/IConsoleManager.h"
#endif

namespace
{
#if !UE_BUILD_SHIPPING
	TWeakObjectPtr<UWorld> MeshLayerQueryDebugWorld;

	bool ConsumeMeshLayerQueryDebug(UWorld* World)
	{
		if (!MeshLayerQueryDebugWorld.IsValid() || MeshLayerQueryDebugWorld.Get() != World) return false;
		MeshLayerQueryDebugWorld.Reset();
		return true;
	}

	void ArmMeshLayerQueryDebug(UWorld* World)
	{
		MeshLayerQueryDebugWorld.Reset();
		if (!IsValid(World) || (World->WorldType != EWorldType::Game && World->WorldType != EWorldType::PIE))
		{
			UE_LOG(LogComposableCameraSystem, Display,
				TEXT("Mesh Layer Query: run CCS.MeshLayers.DebugNextQuery in the PIE game console."));
			return;
		}
		MeshLayerQueryDebugWorld = World;
		UE_LOG(LogComposableCameraSystem, Display,
			TEXT("Mesh Layer Query: Armed World=%s. Waiting for the next business Query or Update; no query is run by this command."),
			*World->GetPathName());
	}

	FAutoConsoleCommandWithWorld MeshLayerQueryDebugCommand(
		TEXT("CCS.MeshLayers.DebugNextQuery"),
		TEXT("Log the next actual Mesh Layer Query/Update in this Game/PIE world once: supplied ground hit, tolerance, registered documents and saved heights. Does not query or apply effects itself."),
		FConsoleCommandWithWorldDelegate::CreateStatic(&ArmMeshLayerQueryDebug));

	void DumpMeshLayerQuery(UWorld* World, const FHitResult& GroundHit,
		const FComposableCameraMeshGroundQueryParams& Params,
		TConstArrayView<TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>> Registered,
		TConstArrayView<FComposableCameraMeshLayerQueryResult> Results, const TCHAR* Reason)
	{
		int32 LiveRegistered = 0;
		for (const auto& Storage : Registered) { if (Storage.IsValid()) ++LiveRegistered; }
		const UPrimitiveComponent* Component = GroundHit.GetComponent();
		UE_LOG(LogComposableCameraSystem, Display,
			TEXT("Mesh Layer Query: Reason=%s World=%s Ground=%s Blocking=%d Penetrating=%d Component=%s Tolerance=%.3f ExitTolerance=%.3f XYMargin=%.3f Registered=%d Matches=%d"),
			Reason, *GetPathNameSafe(World), *GroundHit.ImpactPoint.ToString(), GroundHit.bBlockingHit,
			GroundHit.bStartPenetrating, *GetPathNameSafe(Component), Params.SurfaceTolerance, Params.ExitSurfaceTolerance, Params.XYHysteresisMargin, LiveRegistered, Results.Num());
		if (!World || World->bIsTearingDown || GroundHit.ImpactPoint.ContainsNaN()) return;
		// Debug-only discovery never registers or rebuilds a document. The wide
		// sample explains rejected heights; it must not change actual membership.
		const double ProbeRange = FMath::IsFinite(Params.SurfaceTolerance)
			? FMath::Clamp(Params.SurfaceTolerance, 300.0, 10000.0) : 300.0;
		for (TActorIterator<AComposableCameraMeshSurfaceStorageActor> It(World); It; ++It)
		{
			auto& Storage = **It;
			int32 Enabled = 0;
			for (const auto& Layer : Storage.GetLayers()) { if (Layer.bEnabled) ++Enabled; }
			FComposableCameraMeshLayerQueryResults Native;
			const bool bNativeHit = Storage.QueryLayers(GroundHit.ImpactPoint + FVector::UpVector * ProbeRange,
				2.0 * ProbeRange, 0.0, Native);
			const double NativeZ = bNativeHit ? Native[0].SurfacePosition.Z : 0.0;
			UE_LOG(LogComposableCameraSystem, Display,
				TEXT("Mesh Layer Query: Document=%s Registered=%d BegunPlay=%d Layers=%d Enabled=%d Triangles=%d NativeHit=%d NearestEnabledSourceZ=%.3f DeltaValid=%d SourceMinusGroundCm=%.3f ProbeRange=%.3f"),
				*Storage.GetPathName(), Registered.Contains(TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>(&Storage)),
				Storage.HasActorBegunPlay(), Storage.GetLayers().Num(), Enabled, Storage.GetRuntimeData().Indices.Num() / 3,
				bNativeHit, NativeZ, bNativeHit && GroundHit.IsValidBlockingHit(),
				bNativeHit ? NativeZ - GroundHit.ImpactPoint.Z : 0.0, ProbeRange);
		}
		for (const auto& Result : Results)
		{
			UE_LOG(LogComposableCameraSystem, Display,
				TEXT("Mesh Layer Query: Match Document=%s Layer=%s Order=%d SurfaceZ=%.3f SourceMinusGroundCm=%.3f Profile=%s"),
				*GetPathNameSafe(Result.StorageActor.Get()), *Result.LayerName.ToString(), Result.LayerOrder,
				Result.SurfacePosition.Z, Result.SurfacePosition.Z - GroundHit.ImpactPoint.Z, *GetPathNameSafe(Result.Profile.Get()));
		}
	}
#endif

	void GetMeshProfileAssetPaths(const UComposableCameraMeshProfile* Profile,
		TArray<const FSoftObjectPath*, TInlineAllocator<3>>& OutPaths)
	{
		if (!Profile || Profile->NeedsTypeSelection()) return;
		auto AddPath = [&OutPaths](const FSoftObjectPath& Path)
		{
			if (!Path.IsNull() && !OutPaths.ContainsByPredicate(
				[&Path](const FSoftObjectPath* Existing) { return *Existing == Path; })) OutPaths.Add(&Path);
		};
		switch (Profile->Type)
		{
		case EComposableCameraMeshProfileType::CameraType:
			AddPath(Profile->Camera.CameraType.ToSoftObjectPath());
			AddPath(Profile->Camera.TransitionOverride.ToSoftObjectPath());
			AddPath(Profile->Camera.ExitTransitionOverride.ToSoftObjectPath());
			break;
		case EComposableCameraMeshProfileType::Action:
			AddPath(Profile->Action.ActionAsset.ToSoftObjectPath());
			break;
		case EComposableCameraMeshProfileType::Patch:
			AddPath(Profile->Patch.PatchAsset.ToSoftObjectPath());
			break;
		case EComposableCameraMeshProfileType::Modifier:
			// Modifier templates are already hard references on the Profile.
			break;
		default:
			break;
		}
	}
}

void UComposableCameraMeshWorldSubsystem::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraMeshWorldSubsystem* Subsystem = CastChecked<UComposableCameraMeshWorldSubsystem>(InThis);
	for (FProfilePreloadState& Preload : Subsystem->ProfilePreloads)
	{
		for (TObjectPtr<UObject>& Asset : Preload.LoadedAssets) Collector.AddReferencedObject(Asset);
	}
	for (FPlayerLayerState& State : Subsystem->PlayerStates)
	{
		for (FActiveLayerState& Layer : State.ActiveLayers)
		{
			Collector.AddReferencedObject(Layer.PatchHandle);
		}
	}
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraMeshWorldSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	StorageActors.Reserve(16);
	PlayerStates.Reserve(4);
	ProfilePreloads.Reserve(16);
}

void UComposableCameraMeshWorldSubsystem::Deinitialize()
{
	if (bDeinitialized)
	{
		return;
	}
	PendingMutations.Reset();
	DeinitializeInternal();
}

bool UComposableCameraMeshWorldSubsystem::SubmitMutation(const FMutationRequest& Request)
{
	if (bDeinitialized) return false;
	if (bProcessingMutation)
	{
		PendingMutations.Add(Request);
		// Update's return value describes geometric membership. Effect changes
		// requested from a callback are committed after the current operation.
		FComposableCameraMeshLayerQueryResults Results;
		return Request.Kind == EMutation::Update && Request.Player.IsValid()
			&& QueryMeshLayersInline(Request.GroundHit, Request.QueryParams, Results);
	}
	TGuardValue<bool> ProcessingGuard(bProcessingMutation, true);
	const bool Result = ExecuteMutation(Request);
	for (int32 Index = 0; Index < PendingMutations.Num(); ++Index)
	{
		if (bDeinitialized)
		{
			break;
		}
		// Copy before dispatch: callbacks may append and reallocate this queue.
		const FMutationRequest Pending = PendingMutations[Index];
		ExecuteMutation(Pending);
	}
	PendingMutations.Reset();
	return Result;
}

bool UComposableCameraMeshWorldSubsystem::ExecuteMutation(const FMutationRequest& Request)
{
	if (bDeinitialized) return false;
	switch (Request.Kind)
	{
	case EMutation::Update:
		return UpdateMeshLayersInternal(Request.Player.Get(), Request.GroundHit, Request.QueryParams);
	case EMutation::Clear: ClearMeshLayersInternal(Request.Player); break;
	case EMutation::RegisterStorage:
		RegisterStorageActorInternal(Cast<AComposableCameraMeshSurfaceStorageActor>(Request.Actor.Get()));
		break;
	case EMutation::UnregisterStorage: UnregisterStorageActorInternal(Request.Actor); break;
	case EMutation::OwnerEndPlay: OnPlayerOwnerEndPlayInternal(Request.Actor); break;
	case EMutation::Deinitialize: DeinitializeInternal(); break;
	}
	return false;
}

void UComposableCameraMeshWorldSubsystem::DeinitializeInternal()
{
	bDeinitialized = true;
	// World teardown owns both PCMs and their duplicated modifier instances.
	// Do not reactivate cameras from OnModifierChanged while actors are ending play.
	for (auto& State : PlayerStates) UnbindPlayerOwners(State);
	PlayerStates.Reset();
	StorageActors.Reset();
	for (FProfilePreloadState& Preload : ProfilePreloads)
	{
		if (Preload.Handle) Preload.Handle->CancelHandle();
	}
	ProfilePreloads.Reset();

	Super::Deinitialize();
}

bool UComposableCameraMeshWorldSubsystem::DoesSupportWorldType(const EWorldType::Type WorldType) const
{
	return WorldType == EWorldType::Game || WorldType == EWorldType::PIE;
}

void UComposableCameraMeshWorldSubsystem::RegisterStorageActor(
	AComposableCameraMeshSurfaceStorageActor* StorageActor)
{
	FMutationRequest Request;
	Request.Kind = EMutation::RegisterStorage;
	Request.Actor = StorageActor;
	SubmitMutation(Request);
}

void UComposableCameraMeshWorldSubsystem::RegisterStorageActorInternal(
	AComposableCameraMeshSurfaceStorageActor* StorageActor)
{
	if (IsValid(StorageActor) && StorageActor->GetWorld() == GetWorld())
	{
		StorageActors.AddUnique(StorageActor);
		RefreshProfilePreloads();
	}
}

void UComposableCameraMeshWorldSubsystem::UnregisterStorageActor(
	AComposableCameraMeshSurfaceStorageActor* StorageActor)
{
	if (!StorageActor) return;
	FMutationRequest Request;
	Request.Kind = EMutation::UnregisterStorage;
	Request.Actor = StorageActor;
	SubmitMutation(Request);
}

void UComposableCameraMeshWorldSubsystem::UnregisterStorageActorInternal(TWeakObjectPtr<AActor> RemovedStorage)
{
	const UWorld* World = GetWorld();
	for (int32 StateIdx = 0; StateIdx < PlayerStates.Num(); ++StateIdx)
	{
		for (FActiveLayerState& Active : PlayerStates[StateIdx].ActiveLayers)
		{
			if (!Active.bPatchFinishedNaturally
				&& Active.PatchHandle
				&& !Active.PatchHandle->IsActive()
				&& Active.PatchManager.IsValid()
				&& !Active.PatchManager->WasDestroyedByTeardown())
			{
				Active.bPatchFinishedNaturally = true;
			}
		}
		for (int32 Index = PlayerStates[StateIdx].ActiveLayers.Num() - 1; Index >= 0; --Index)
		{
			// HasSameIndexAndSerialNumber: FWeakObjectPtr::operator== treats any two invalid
			// weak pointers as equal, which would tear down unrelated stale storage layers.
			if (RemovedStorage.IsExplicitlyNull()
				|| !TWeakObjectPtr<AActor>(PlayerStates[StateIdx].ActiveLayers[Index].StorageActor).HasSameIndexAndSerialNumber(RemovedStorage)) continue;
			// Teardown must not reactivate an already-ending camera. Normal Level
			// unload still releases this document's effects without another Update.
			if (World && !World->bIsTearingDown)
			{
				ExitLayer(PlayerStates[StateIdx].ActiveLayers[Index], PlayerStates[StateIdx].CameraManager.Get());
				if (bDeinitialized)
				{
					return;
				}
			}
			PlayerStates[StateIdx].ActiveLayers.RemoveAt(Index, EAllowShrinking::No);
		}
	}
	StorageActors.RemoveAllSwap(
		[RemovedStorage](const TWeakObjectPtr<AComposableCameraMeshSurfaceStorageActor>& Candidate)
		{
			return !RemovedStorage.IsExplicitlyNull()
				&& TWeakObjectPtr<AActor>(Candidate).HasSameIndexAndSerialNumber(RemovedStorage);
		},
		EAllowShrinking::No);
	RefreshProfilePreloads();
}

UComposableCameraMeshWorldSubsystem::FProfilePreloadState&
UComposableCameraMeshWorldSubsystem::EnsureProfilePreload(UComposableCameraMeshProfile* Profile)
{
	FProfilePreloadState* Preload = ProfilePreloads.FindByPredicate(
		[Profile](const FProfilePreloadState& Candidate) { return Candidate.Profile.Get() == Profile; });
	if (!Preload)
	{
		Preload = &ProfilePreloads.AddDefaulted_GetRef();
		Preload->Profile = Profile;
	}
	// Borrow path references while polling, so even a subobject path's FString
	// is copied only on configuration edges, never on each pending frame.
	TArray<const FSoftObjectPath*, TInlineAllocator<3>> Paths;
	GetMeshProfileAssetPaths(Profile, Paths);
	bool bPathsChanged = Preload->AssetPaths.Num() != Paths.Num();
	for (int32 Index = 0; !bPathsChanged && Index < Paths.Num(); ++Index)
	{
		bPathsChanged = Preload->AssetPaths[Index] != *Paths[Index];
	}
	if (bPathsChanged)
	{
		if (Preload->Handle) Preload->Handle->CancelHandle();
		Preload->Handle.Reset();
		Preload->LoadedAssets.Reset();
		Preload->AssetPaths.Reset();
		for (const FSoftObjectPath* Path : Paths) Preload->AssetPaths.Add(*Path);
		Preload->bResolved = false;
		bool bAllLoaded = true;
		for (const FSoftObjectPath& Path : Preload->AssetPaths)
		{
			if (UObject* Asset = Path.ResolveObject()) Preload->LoadedAssets.AddUnique(Asset);
			else bAllLoaded = false;
		}
		if (!bAllLoaded)
		{
			// No callback captures actors or player state. Membership is checked
			// again on the next explicit Update before entry; the handle retains assets.
			Preload->Handle = UAssetManager::GetStreamableManager().RequestAsyncLoad(
				Preload->AssetPaths, FStreamableDelegate(), FStreamableManager::DefaultAsyncLoadPriority,
				false, false, TEXT("CCS Mesh Profile"));
		}
	}
	if (!Preload->bResolved && (!Preload->Handle || Preload->Handle->HasLoadCompleted()
		|| Preload->Handle->WasCanceled()))
	{
		for (const FSoftObjectPath& Path : Preload->AssetPaths)
		{
			if (UObject* Asset = Path.ResolveObject()) Preload->LoadedAssets.AddUnique(Asset);
		}
		// A failed load completes too: EnterLayer reports the missing asset once
		// and keeps its normal one-entry semantics rather than retrying every call.
		Preload->bResolved = true;
	}
	return *Preload;
}

bool UComposableCameraMeshWorldSubsystem::AreProfileAssetsReady(UComposableCameraMeshProfile* Profile)
{
	return !Profile || EnsureProfilePreload(Profile).bResolved;
}

void UComposableCameraMeshWorldSubsystem::RefreshProfilePreloads()
{
	// This subsystem applies effects only to local players. Dedicated servers
	// may still query geometry, but should not stream presentation assets.
	if (const UWorld* World = GetWorld(); World && World->GetNetMode() == NM_DedicatedServer) return;
	for (const auto& StoragePtr : StorageActors)
	{
		if (const auto* Storage = StoragePtr.Get())
		{
			for (const auto& Layer : Storage->GetLayers())
			{
				if (Layer.bEnabled && Layer.Profile) EnsureProfilePreload(Layer.Profile.Get());
			}
		}
	}
	for (int32 Index = ProfilePreloads.Num() - 1; Index >= 0; --Index)
	{
		const auto& Preload = ProfilePreloads[Index];
		const bool bStillUsed = Preload.Profile.IsValid() && StorageActors.ContainsByPredicate(
			[&Preload](const auto& StoragePtr)
			{
				const auto* Storage = StoragePtr.Get();
				return Storage && Storage->GetLayers().ContainsByPredicate(
					[&Preload](const auto& Layer) { return Layer.bEnabled && Layer.Profile.Get() == Preload.Profile.Get(); });
			});
		if (!bStillUsed)
		{
			if (Preload.Handle) Preload.Handle->CancelHandle();
			ProfilePreloads.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}
}

bool UComposableCameraMeshWorldSubsystem::QueryMeshLayer(
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams,
	FComposableCameraMeshLayerQueryResult& OutResult) const
{
	OutResult = FComposableCameraMeshLayerQueryResult();
	FComposableCameraMeshLayerQueryResults Results;
	if (!QueryMeshLayersInline(GroundHit, QueryParams, Results)) return false;
	OutResult = Results[0];
	return true;
}

bool UComposableCameraMeshWorldSubsystem::QueryMeshLayers(
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams,
	TArray<FComposableCameraMeshLayerQueryResult>& OutResults) const
{
	OutResults.Reset();
	FComposableCameraMeshLayerQueryResults Results;
	if (!QueryMeshLayersInline(GroundHit, QueryParams, Results)) return false;
	OutResults.Append(Results.GetData(), Results.Num());
	return true;
}

bool UComposableCameraMeshWorldSubsystem::QueryMeshLayersInline(
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams,
	FComposableCameraMeshLayerQueryResults& OutResults) const
{
	return QueryMeshLayersWithHysteresis(GroundHit, QueryParams, nullptr, OutResults);
}

bool UComposableCameraMeshWorldSubsystem::QueryMeshLayersWithHysteresis(
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams,
	const FPlayerLayerState* ExistingState,
	FComposableCameraMeshLayerQueryResults& OutResults) const
{
	OutResults.Reset();
	UWorld* World = GetWorld();
#if !UE_BUILD_SHIPPING
	const bool bDebugQuery = ConsumeMeshLayerQueryDebug(World);
#endif
	auto Finish = [&](const TCHAR* Reason)
	{
#if !UE_BUILD_SHIPPING
		if (bDebugQuery) DumpMeshLayerQuery(World, GroundHit, QueryParams,
			StorageActors, MakeArrayView(OutResults), Reason);
#endif
		return !OutResults.IsEmpty();
	};
	if (!World || World->bIsTearingDown) return Finish(TEXT("WorldUnavailable"));
	if (GroundHit.bStartPenetrating) return Finish(TEXT("StartPenetrating"));
	if (!GroundHit.IsValidBlockingHit()) return Finish(TEXT("InvalidGroundHit"));
	const UPrimitiveComponent* Component = GroundHit.GetComponent();
	if (!IsValid(Component) || (Component->GetOwner() && Component->GetOwner()->IsActorBeingDestroyed()))
		return Finish(TEXT("GroundComponentUnavailable"));
	if (Component->GetWorld() != World) return Finish(TEXT("GroundWorldMismatch"));
	if (GroundHit.ImpactPoint.ContainsNaN()
		|| !FMath::IsFinite(QueryParams.SurfaceTolerance) || QueryParams.SurfaceTolerance < 0.0
		|| !FMath::IsFinite(QueryParams.ExitSurfaceTolerance) || QueryParams.ExitSurfaceTolerance < 0.0
		|| !FMath::IsFinite(QueryParams.XYHysteresisMargin) || QueryParams.XYHysteresisMargin < 0.0)
		return Finish(TEXT("InvalidNumericInput"));

	const double EffectiveExitTolerance = (ExistingState && !ExistingState->ActiveLayers.IsEmpty())
		? FMath::Max(QueryParams.SurfaceTolerance, QueryParams.ExitSurfaceTolerance)
		: QueryParams.SurfaceTolerance;

	// The business-provided ground fixes XY and the only admissible height band.
	// No scene trace, Pawn lookup or search below this band can choose another floor.
	const double RayLength = 2.0 * EffectiveExitTolerance;
	const FVector RayOrigin = GroundHit.ImpactPoint + FVector::UpVector * EffectiveExitTolerance;
	const FVector RayEnd = GroundHit.ImpactPoint - FVector::UpVector * EffectiveExitTolerance;
	if (!FMath::IsFinite(RayLength) || RayOrigin.ContainsNaN() || RayEnd.ContainsNaN())
		return Finish(TEXT("InvalidNumericInput"));
	bool bHasStorage = false;
	for (const auto& StoragePtr : StorageActors)
	{
		const auto* Storage = StoragePtr.Get();
		if (!IsValid(Storage) || Storage->IsActorBeingDestroyed()) continue;
		bHasStorage = true;
		FComposableCameraMeshLayerQueryResults Candidates;
		// Group the entire bounded segment, not a band below its highest Layer.
		// Prefer each Layer's triangle closest to GroundHit.ImpactPoint so multi-elevation
		// layers are never shadowed by upper triangles within ExitSurfaceTolerance.
		if (!Storage->QueryLayers(RayOrigin, RayLength, RayLength, Candidates, EffectiveExitTolerance)) continue;
		for (auto& Candidate : Candidates)
		{
			const double HeightDelta = Candidate.SurfacePosition.Z - GroundHit.ImpactPoint.Z;
			const bool bAlreadyActiveLayer = ExistingState && ExistingState->ActiveLayers.ContainsByPredicate(
				[&Candidate](const FActiveLayerState& Active)
				{
					return Active.StorageActor.Get() == Candidate.StorageActor.Get()
						&& Active.LayerId == Candidate.LayerId;
				});
			const double AllowedTolerance = bAlreadyActiveLayer ? EffectiveExitTolerance : QueryParams.SurfaceTolerance;
			if (!FMath::IsFinite(HeightDelta) || FMath::Abs(HeightDelta) > AllowedTolerance) continue;
			Candidate.VerticalDistance = FMath::Abs(HeightDelta);
			if (!OutResults.ContainsByPredicate([&Candidate](const auto& Existing)
			{
				return Existing.StorageActor == Candidate.StorageActor && Existing.LayerId == Candidate.LayerId;
			})) OutResults.Add(Candidate);
		}
	}

	if (ExistingState && !ExistingState->ActiveLayers.IsEmpty() && QueryParams.XYHysteresisMargin > 0.0)
	{
		static constexpr double InvSqrt2 = 0.7071067811865475244;
		static constexpr double UnitRingDirections[8][2] =
		{
			{  1.0,      0.0     },
			{ -1.0,      0.0     },
			{  0.0,      1.0     },
			{  0.0,     -1.0     },
			{  InvSqrt2,  InvSqrt2 },
			{  InvSqrt2, -InvSqrt2 },
			{ -InvSqrt2,  InvSqrt2 },
			{ -InvSqrt2, -InvSqrt2 },
		};
		const double Radii[2] = { QueryParams.XYHysteresisMargin * 0.5, QueryParams.XYHysteresisMargin };

		for (const FActiveLayerState& Active : ExistingState->ActiveLayers)
		{
			const AComposableCameraMeshSurfaceStorageActor* ActiveStorage = Active.StorageActor.Get();
			if (!IsValid(ActiveStorage) || ActiveStorage->IsActorBeingDestroyed()) continue;
			if (OutResults.ContainsByPredicate([ActiveStorage, &Active](const auto& Existing)
			{
				return Existing.StorageActor.Get() == ActiveStorage && Existing.LayerId == Active.LayerId;
			})) continue;

			bool bRetained = false;
			for (const double Radius : Radii)
			{
				if (Radius <= 0.0 || bRetained) continue;
				for (const auto& Dir : UnitRingDirections)
				{
					const FVector OffsetOrigin = RayOrigin + FVector(Dir[0] * Radius, Dir[1] * Radius, 0.0);
					if (OffsetOrigin.ContainsNaN()) continue;
					FComposableCameraMeshLayerQueryResults MarginCandidates;
					if (!ActiveStorage->QueryLayers(OffsetOrigin, RayLength, RayLength, MarginCandidates, EffectiveExitTolerance)) continue;
					for (auto& Candidate : MarginCandidates)
					{
						if (Candidate.StorageActor.Get() != ActiveStorage || Candidate.LayerId != Active.LayerId) continue;
						const double HeightDelta = Candidate.SurfacePosition.Z - GroundHit.ImpactPoint.Z;
						if (!FMath::IsFinite(HeightDelta) || FMath::Abs(HeightDelta) > EffectiveExitTolerance) continue;
						Candidate.VerticalDistance = FMath::Abs(HeightDelta);
						OutResults.Add(Candidate);
						bRetained = true;
						break;
					}
					if (bRetained) break;
				}
			}
		}
	}

	OutResults.Sort([](const auto& A, const auto& B)
	{
		if (A.Priority != B.Priority) return A.Priority > B.Priority;
		if (A.LayerOrder != B.LayerOrder) return A.LayerOrder < B.LayerOrder;
		const AComposableCameraMeshSurfaceStorageActor* StorageA = A.StorageActor.Get();
		const AComposableCameraMeshSurfaceStorageActor* StorageB = B.StorageActor.Get();
		if (StorageA != StorageB)
		{
			const FName PkgA = StorageA ? StorageA->GetOutermost()->GetFName() : NAME_None;
			const FName PkgB = StorageB ? StorageB->GetOutermost()->GetFName() : NAME_None;
			if (PkgA != PkgB) return PkgA.LexicalLess(PkgB);
			const FName NameA = StorageA ? StorageA->GetFName() : NAME_None;
			const FName NameB = StorageB ? StorageB->GetFName() : NAME_None;
			if (NameA != NameB) return NameA.LexicalLess(NameB);
		}
		return A.LayerId < B.LayerId;
	});
	return Finish(!OutResults.IsEmpty() ? TEXT("MatchedGround")
		: bHasStorage ? TEXT("NoLayerOnGround") : TEXT("NoRegisteredDocuments"));
}

bool UComposableCameraMeshWorldSubsystem::UpdateMeshLayers(
	APlayerController* PlayerController,
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams)
{
	FMutationRequest Request;
	Request.Kind = EMutation::Update;
	Request.Player = PlayerController;
	Request.GroundHit = GroundHit;
	Request.QueryParams = QueryParams;
	return SubmitMutation(Request);
}

bool UComposableCameraMeshWorldSubsystem::UpdateMeshLayersInternal(
	APlayerController* PlayerController,
	const FHitResult& GroundHit,
	const FComposableCameraMeshGroundQueryParams& QueryParams)
{
	UWorld* World = GetWorld();
	AComposableCameraPlayerCameraManager* CameraManager = IsValid(PlayerController)
		? Cast<AComposableCameraPlayerCameraManager>(PlayerController->PlayerCameraManager) : nullptr;
	if (!World || World->bIsTearingDown || !IsValid(PlayerController)
		|| PlayerController->IsActorBeingDestroyed() || PlayerController->GetWorld() != World || !PlayerController->IsLocalController()
		|| !IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed() || CameraManager->GetWorld() != World)
	{
#if !UE_BUILD_SHIPPING
		if (ConsumeMeshLayerQueryDebug(World))
		{
			DumpMeshLayerQuery(World, GroundHit, QueryParams,
				StorageActors, {}, TEXT("InvalidUpdateOwner"));
			UE_LOG(LogComposableCameraSystem, Display, TEXT("Mesh Layer Query: Update PlayerController=%s CameraManager=%s Local=%d"),
				*GetPathNameSafe(PlayerController), *GetPathNameSafe(CameraManager),
				IsValid(PlayerController) && PlayerController->IsLocalController());
		}
#endif
		ClearMeshLayersInternal(PlayerController);
		return false;
	}
	FPlayerLayerState* State = PlayerStates.FindByPredicate(
		[PlayerController](const FPlayerLayerState& Candidate) { return Candidate.PlayerController.Get() == PlayerController; });
	FComposableCameraMeshLayerQueryResults CurrentLayers;
	const bool bFound = QueryMeshLayersWithHysteresis(GroundHit, QueryParams, State, CurrentLayers);
	if (!State)
	{
		if (!bFound) return false;
		// State allocation is a player-ownership edge, never stable polling work.
		State = &PlayerStates.AddDefaulted_GetRef();
		State->PlayerController = PlayerController;
	}
	const TWeakObjectPtr<APlayerController> PlayerIdentity(PlayerController);
	const TWeakObjectPtr<AComposableCameraPlayerCameraManager> ManagerIdentity(CameraManager);
	UpdatePlayerLayers(*State, PlayerController, CameraManager, CurrentLayers);
	if (bDeinitialized)
	{
		return bFound;
	}
	PlayerController = PlayerIdentity.Get();
	CameraManager = ManagerIdentity.Get();
	if (!IsValid(PlayerController) || PlayerController->IsActorBeingDestroyed()
		|| !IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed())
	{
		ClearMeshLayersInternal(PlayerIdentity);
	}
	return bFound;
}

void UComposableCameraMeshWorldSubsystem::ClearMeshLayers(APlayerController* PlayerController)
{
	FMutationRequest Request;
	Request.Kind = EMutation::Clear;
	Request.Player = PlayerController;
	SubmitMutation(Request);
}

void UComposableCameraMeshWorldSubsystem::ClearMeshLayersInternal(TWeakObjectPtr<APlayerController> Owner)
{
	for (int32 Index = PlayerStates.Num() - 1; Index >= 0; --Index)
	{
		if (Owner.IsExplicitlyNull() || !PlayerStates[Index].PlayerController.HasSameIndexAndSerialNumber(Owner)) continue;
		const UWorld* World = GetWorld();
		if (World && !World->bIsTearingDown)
		{
			RemoveStateEffects(PlayerStates[Index]);
			if (bDeinitialized)
			{
				return;
			}
		}
		else
		{
			UnbindPlayerOwners(PlayerStates[Index]);
		}
		PlayerStates.RemoveAtSwap(Index, EAllowShrinking::No);
	}
}

void UComposableCameraMeshWorldSubsystem::UnbindPlayerOwners(FPlayerLayerState& State)
{
	if (auto* Player = State.PlayerController.Get())
		Player->OnEndPlay.RemoveDynamic(this, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay);
	if (auto* Manager = State.CameraManager.Get())
		Manager->OnEndPlay.RemoveDynamic(this, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay);
}

void UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay(AActor* Actor, EEndPlayReason::Type /*EndPlayReason*/)
{
	FMutationRequest Request;
	Request.Kind = EMutation::OwnerEndPlay;
	Request.Actor = Actor;
	SubmitMutation(Request);
}

void UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlayInternal(TWeakObjectPtr<AActor> Owner)
{
	for (int32 Index = PlayerStates.Num() - 1; Index >= 0; --Index)
	{
		if (Owner.IsExplicitlyNull()) break;
		// Identity, not FWeakObjectPtr::operator== (two invalid weak pointers compare equal and would
		// wipe an unrelated player whose CameraManager is null when another PCM ends).
		const bool bManagerEnding = TWeakObjectPtr<AActor>(PlayerStates[Index].CameraManager).HasSameIndexAndSerialNumber(Owner);
		if (!TWeakObjectPtr<AActor>(PlayerStates[Index].PlayerController).HasSameIndexAndSerialNumber(Owner) && !bManagerEnding) continue;
		const UWorld* World = GetWorld();
		if (World && !World->bIsTearingDown)
		{
			if (bManagerEnding)
			{
				// The ended manager owns its own Action/Camera/Modifier lifetime.
				// Do not pop/reactivate it, even on non-destruction EndPlay.
				UnbindPlayerOwners(PlayerStates[Index]);
				PlayerStates[Index].CameraManager.Reset();
			}
			RemoveStateEffects(PlayerStates[Index]);
			if (bDeinitialized)
			{
				return;
			}
		}
		else
		{
			UnbindPlayerOwners(PlayerStates[Index]);
		}
		PlayerStates.RemoveAtSwap(Index, EAllowShrinking::No);
	}
}

UComposableCameraPatchManager* UComposableCameraMeshWorldSubsystem::ResolveContextScopedPatchManager(
	const FPlayerLayerState& State,
	const AComposableCameraPlayerCameraManager* CameraManager) const
{
	if (!IsValid(CameraManager))
	{
		return nullptr;
	}
	const UComposableCameraContextStack* Stack = CameraManager->GetContextStack();
	if (!Stack)
	{
		return nullptr;
	}

	TArray<FName, TInlineAllocator<8>> OwnedMeshContexts;
	for (const FActiveLayerState& ActiveLayer : State.ActiveLayers)
	{
		if (!ActiveLayer.OwnedCameraContextName.IsNone())
		{
			OwnedMeshContexts.Add(ActiveLayer.OwnedCameraContextName);
		}
	}

	// If no external modal context (e.g. Cutscene) sits above our Mesh/Base stack, target the active Director.
	if (Stack->FindLowestExternalContextAbove(OwnedMeshContexts).IsNone())
	{
		UComposableCameraDirector* ActiveDirector = Stack->GetActiveDirector();
		return ActiveDirector ? ActiveDirector->GetPatchManager() : nullptr;
	}

	// External modal context sits on top: never hijack it with a gameplay Mesh Patch.
	// Resolve the highest active Mesh-owned camera context still on the stack, or fall back to Base.
	for (int32 ActiveIdx = State.ActiveLayers.Num() - 1; ActiveIdx >= 0; --ActiveIdx)
	{
		const FName OwnedContext = State.ActiveLayers[ActiveIdx].OwnedCameraContextName;
		if (!OwnedContext.IsNone())
		{
			if (UComposableCameraDirector* MeshDirector = Stack->GetDirectorForContext(OwnedContext))
			{
				return MeshDirector->GetPatchManager();
			}
		}
	}

	const FName BaseContextName = Stack->GetBaseContextName();
	UComposableCameraDirector* BaseDirector = !BaseContextName.IsNone()
		? Stack->GetDirectorForContext(BaseContextName)
		: nullptr;
	return BaseDirector ? BaseDirector->GetPatchManager() : nullptr;
}

void UComposableCameraMeshWorldSubsystem::UpdatePlayerLayers(
	FPlayerLayerState& State,
	APlayerController* PlayerController,
	AComposableCameraPlayerCameraManager* CameraManager,
	TConstArrayView<FComposableCameraMeshLayerQueryResult> CurrentLayers)
{
	if (bDeinitialized)
	{
		return;
	}
	const TWeakObjectPtr<APlayerController> PlayerIdentity(PlayerController);
	const TWeakObjectPtr<AComposableCameraPlayerCameraManager> ManagerIdentity(CameraManager);
	// Compare weak ownership identities as well as live actors: an already-dead
	// previous manager must not carry its recorded membership into the new one.
	if (State.CameraManager != TWeakObjectPtr<AComposableCameraPlayerCameraManager>(CameraManager))
	{
		RemoveStateEffects(State);
		if (bDeinitialized)
		{
			return;
		}
	}
	PlayerController = PlayerIdentity.Get();
	CameraManager = ManagerIdentity.Get();

	if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed()
		|| !IsValid(PlayerController) || PlayerController->IsActorBeingDestroyed())
	{
		State.ActiveLayers.Reset();
		State.PlayerController = PlayerController;
		State.CameraManager.Reset();
		return;
	}

	State.PlayerController = PlayerController;
	State.CameraManager = CameraManager;
	// Previous ownership has been cleared. Bind the new owners before any
	// effect callback, including the first entry and replacement PCM cases.
	PlayerController->OnEndPlay.AddUniqueDynamic(this, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay);
	CameraManager->OnEndPlay.AddUniqueDynamic(this, &UComposableCameraMeshWorldSubsystem::OnPlayerOwnerEndPlay);

	// Latch natural finite-patch completion BEFORE Pass 1 can pop sibling CameraType contexts
	// whose synchronous RetireContext -> DestroyAll teardown must NOT be misclassified as natural expiry.
	for (FActiveLayerState& Active : State.ActiveLayers)
	{
		if (!Active.bPatchFinishedNaturally
			&& Active.PatchHandle
			&& !Active.PatchHandle->IsActive()
			&& Active.PatchManager.IsValid()
			&& !Active.PatchManager->WasDestroyedByTeardown())
		{
			Active.bPatchFinishedNaturally = true;
		}
	}

	// Pass 1: Exit layers whose membership ended or whose Profile changed, in reverse
	// entry order so nested temporary Camera Contexts pop top-down before Patch reconciliation.
	for (int32 ActiveIndex = State.ActiveLayers.Num() - 1; ActiveIndex >= 0; --ActiveIndex)
	{
		const FActiveLayerState& ActiveLayer = State.ActiveLayers[ActiveIndex];
		const FComposableCameraMeshLayerQueryResult* MatchingCurrent = CurrentLayers.FindByPredicate(
			[&ActiveLayer](const FComposableCameraMeshLayerQueryResult& CurrentLayer)
			{
				return CurrentLayer.StorageActor.Get() == ActiveLayer.StorageActor.Get()
					&& CurrentLayer.LayerId == ActiveLayer.LayerId;
			});
		const bool bShouldExit = !MatchingCurrent || (MatchingCurrent->Profile.Get() != ActiveLayer.Profile.Get());
		if (bShouldExit)
		{
			ExitLayer(State.ActiveLayers[ActiveIndex], ManagerIdentity.Get());
			if (bDeinitialized)
			{
				return;
			}
			State.ActiveLayers.RemoveAt(ActiveIndex, EAllowShrinking::No);
		}
	}

	// Pass 2: Reconcile remaining bContextScoped Patch layers against the FRESH target
	// gameplay/Mesh PatchManager (after sibling CameraType exits popped their contexts).
	// Natural expiry of a finite Patch (!PatchHandle->IsActive()) is NOT a reason to exit
	// and re-enter while the player remains inside the zone, nor is a missing/unloaded PatchAsset.
	for (int32 ActiveIndex = State.ActiveLayers.Num() - 1; ActiveIndex >= 0; --ActiveIndex)
	{
		const FActiveLayerState& ActiveLayer = State.ActiveLayers[ActiveIndex];
		const UComposableCameraMeshProfile* ActiveProfile = ActiveLayer.Profile.Get();
		if (ActiveProfile
			&& ActiveProfile->Type == EComposableCameraMeshProfileType::Patch
			&& ActiveProfile->Patch.bContextScoped)
		{
			UComposableCameraPatchManager* TargetMgr =
				ResolveContextScopedPatchManager(State, ManagerIdentity.Get());
			const bool bHasFinishedFinitePatch = ActiveLayer.bPatchFinishedNaturally;
			const bool bCanAttachNow = TargetMgr != nullptr && ActiveProfile && ActiveProfile->Patch.PatchAsset.Get() != nullptr;
			const bool bNeedsMigration = !bHasFinishedFinitePatch
				&& (ActiveLayer.PatchHandle
					? (ActiveLayer.PatchManager.Get() != TargetMgr)
					: bCanAttachNow);
			if (bNeedsMigration)
			{
				ExitLayer(State.ActiveLayers[ActiveIndex], ManagerIdentity.Get());
				if (bDeinitialized)
				{
					return;
				}
				State.ActiveLayers.RemoveAt(ActiveIndex, EAllowShrinking::No);
			}
		}
	}

	// Pass 3: Enter new layers in bottom-to-top priority order so the highest-priority
	// active Camera-bearing Layer always stays at stack top (under any external Cutscene).
	bool bAnyCameraLayerEntered = false;
	for (int32 CurrentIndex = CurrentLayers.Num() - 1; CurrentIndex >= 0; --CurrentIndex)
	{
		PlayerController = PlayerIdentity.Get();
		CameraManager = ManagerIdentity.Get();
		if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed()
			|| !IsValid(PlayerController) || PlayerController->IsActorBeingDestroyed()) break;
		const FComposableCameraMeshLayerQueryResult& CurrentLayer = CurrentLayers[CurrentIndex];
		const bool bAlreadyActive = State.ActiveLayers.ContainsByPredicate(
			[&CurrentLayer](const FActiveLayerState& ActiveLayer)
			{
				return ActiveLayer.StorageActor.Get() == CurrentLayer.StorageActor.Get()
					&& ActiveLayer.LayerId == CurrentLayer.LayerId;
			});
		if (!bAlreadyActive)
		{
			// Preserve bottom-to-top entry order when overlapping Profiles load
			// at different speeds. Pending Layers have no owned effects yet.
			if (!AreProfileAssetsReady(CurrentLayer.Profile.Get())) break;

			int32 InsertActiveIndex = State.ActiveLayers.Num();
			for (int32 ActiveIdx = 0; ActiveIdx < State.ActiveLayers.Num(); ++ActiveIdx)
			{
				const FActiveLayerState& Existing = State.ActiveLayers[ActiveIdx];
				bool bExistingHasHigherPriority = false;
				for (int32 HigherIdx = 0; HigherIdx < CurrentIndex; ++HigherIdx)
				{
					if (CurrentLayers[HigherIdx].StorageActor.Get() == Existing.StorageActor.Get()
						&& CurrentLayers[HigherIdx].LayerId == Existing.LayerId)
					{
						bExistingHasHigherPriority = true;
						break;
					}
				}
				if (bExistingHasHigherPriority)
				{
					InsertActiveIndex = ActiveIdx;
					break;
				}
			}

			FName InsertBelowContextName = NAME_None;
			if (const UComposableCameraContextStack* Stack = CameraManager->GetContextStack())
			{
				for (int32 ActiveIdx = InsertActiveIndex; ActiveIdx < State.ActiveLayers.Num(); ++ActiveIdx)
				{
					const FName CandidateContext = State.ActiveLayers[ActiveIdx].OwnedCameraContextName;
					if (!CandidateContext.IsNone() && Stack->GetDirectorForContext(CandidateContext) != nullptr)
					{
						InsertBelowContextName = CandidateContext;
						break;
					}
				}
				// If no higher-priority Mesh Layer sits above this one, still respect any active external
				// non-base context (such as a Cutscene or pushed override) so entering a Mesh Layer mid-cutscene
				// inserts underneath the Cutscene instead of hijacking the camera, then seamlessly takes over on pop.
				if (InsertBelowContextName.IsNone())
				{
					TArray<FName, TInlineAllocator<8>> OwnedMeshContexts;
					for (const FActiveLayerState& ActiveLayer : State.ActiveLayers)
					{
						if (!ActiveLayer.OwnedCameraContextName.IsNone())
						{
							OwnedMeshContexts.Add(ActiveLayer.OwnedCameraContextName);
						}
					}
					InsertBelowContextName = Stack->FindLowestExternalContextAbove(OwnedMeshContexts);
				}
			}

			if (IsValid(CurrentLayer.Profile)
				&& CurrentLayer.Profile->Type == EComposableCameraMeshProfileType::CameraType)
			{
				bAnyCameraLayerEntered = true;
			}
			EnterLayer(State, CameraManager, CurrentLayer, InsertActiveIndex, InsertBelowContextName);
			if (bDeinitialized)
			{
				return;
			}
		}
	}

	// Pass 4: If a higher-priority CameraType layer entered during Pass 3, migrate any still-active
	// bContextScoped Patch layers onto the newly-active gameplay/Mesh Director on the same update.
	if (bAnyCameraLayerEntered)
	{
		for (int32 ActiveIndex = State.ActiveLayers.Num() - 1; ActiveIndex >= 0; --ActiveIndex)
		{
			PlayerController = PlayerIdentity.Get();
			CameraManager = ManagerIdentity.Get();
			if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed()
				|| !IsValid(PlayerController) || PlayerController->IsActorBeingDestroyed())
			{
				break;
			}
			if (!State.ActiveLayers.IsValidIndex(ActiveIndex))
			{
				continue;
			}

			const FActiveLayerState& ActiveLayer = State.ActiveLayers[ActiveIndex];
			const UComposableCameraMeshProfile* ActiveProfile = ActiveLayer.Profile.Get();
			if (!ActiveProfile
				|| ActiveProfile->Type != EComposableCameraMeshProfileType::Patch
				|| !ActiveProfile->Patch.bContextScoped)
			{
				continue;
			}

			UComposableCameraPatchManager* TargetMgr =
				ResolveContextScopedPatchManager(State, CameraManager);
			const bool bHasFinishedFinitePatch = ActiveLayer.bPatchFinishedNaturally
				|| (ActiveLayer.PatchHandle
					&& !ActiveLayer.PatchHandle->IsActive()
					&& ActiveLayer.PatchManager.IsValid()
					&& !ActiveLayer.PatchManager->WasDestroyedByTeardown());
			const bool bCanAttachNow = TargetMgr != nullptr && ActiveProfile && ActiveProfile->Patch.PatchAsset.Get() != nullptr;
			const bool bNeedsMigration = !bHasFinishedFinitePatch
				&& (ActiveLayer.PatchHandle
					? (ActiveLayer.PatchManager.Get() != TargetMgr)
					: bCanAttachNow);
			if (bNeedsMigration)
			{
				const FComposableCameraMeshLayerQueryResult* MatchingCurrent = CurrentLayers.FindByPredicate(
					[&ActiveLayer](const FComposableCameraMeshLayerQueryResult& Candidate)
					{
						return Candidate.StorageActor.Get() == ActiveLayer.StorageActor.Get()
							&& Candidate.LayerId == ActiveLayer.LayerId;
					});
				if (MatchingCurrent)
				{
					ExitLayer(State.ActiveLayers[ActiveIndex], CameraManager);
					if (bDeinitialized)
					{
						return;
					}
					State.ActiveLayers.RemoveAt(ActiveIndex, EAllowShrinking::No);

					PlayerController = PlayerIdentity.Get();
					CameraManager = ManagerIdentity.Get();
					if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed()
						|| !IsValid(PlayerController) || PlayerController->IsActorBeingDestroyed())
					{
						break;
					}

					EnterLayer(State, CameraManager, *MatchingCurrent, ActiveIndex, NAME_None);
					if (bDeinitialized)
					{
						return;
					}
				}
			}
		}
	}
}

void UComposableCameraMeshWorldSubsystem::EnterLayer(
	FPlayerLayerState& State,
	AComposableCameraPlayerCameraManager* CameraManager,
	const FComposableCameraMeshLayerQueryResult& Layer,
	int32 InsertActiveIndex,
	FName InsertBelowCameraContextName)
{
	if (bDeinitialized)
	{
		return;
	}
	int32 InsertedIndex = INDEX_NONE;
	if (InsertActiveIndex >= 0 && InsertActiveIndex <= State.ActiveLayers.Num())
	{
		State.ActiveLayers.InsertDefaulted(InsertActiveIndex);
		InsertedIndex = InsertActiveIndex;
	}
	else
	{
		InsertedIndex = State.ActiveLayers.AddDefaulted();
	}
	{
		FActiveLayerState& LayerState = State.ActiveLayers[InsertedIndex];
		LayerState.StorageActor = Layer.StorageActor.Get();
		LayerState.LayerId = Layer.LayerId;
		LayerState.LayerName = Layer.LayerName;
		LayerState.Profile = Layer.Profile.Get();
		LayerState.bPatchFinishedNaturally = false;
	}

	UComposableCameraMeshProfile* Profile = Layer.Profile.Get();
	if (!CameraManager || !Profile)
	{
		return;
	}
	if (Profile->NeedsTypeSelection())
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Mesh Layer '%s' skipped: legacy mixed Profile '%s' needs Type confirmation."),
			*Layer.LayerName.ToString(), *Profile->GetPathName());
		return;
	}

	const FComposableCameraExposedParameterValues* LayerOverrides = nullptr;
	if (const AComposableCameraMeshSurfaceStorageActor* Storage = Layer.StorageActor.Get())
	{
		if (const FComposableCameraMeshLayerDefinition* FoundLayer = Storage->GetLayers().FindByPredicate(
			[&Layer](const FComposableCameraMeshLayerDefinition& Def) { return Def.LayerId == Layer.LayerId; }))
		{
			if (!FoundLayer->ParameterOverrides.IsEmpty())
			{
				LayerOverrides = &FoundLayer->ParameterOverrides;
			}
		}
	}

	switch (Profile->Type)
	{
	case EComposableCameraMeshProfileType::CameraType:
		break;
	case EComposableCameraMeshProfileType::Modifier:
	{
		TArray<UComposableCameraNodeModifierDataAsset*, TInlineAllocator<4>> NewModifiers;
		NewModifiers.Reserve(Profile->ModifierAssets.Num());
		for (UComposableCameraNodeModifierDataAsset* SourceAsset : Profile->ModifierAssets)
		{
			if (IsValid(SourceAsset))
			{
				UComposableCameraNodeModifierDataAsset* Instance = DuplicateObject<UComposableCameraNodeModifierDataAsset>(SourceAsset, CameraManager);
				if (Instance)
				{
					NewModifiers.Add(Instance);
					State.ActiveLayers[InsertedIndex].ModifierInstances.Add(Instance);
				}
			}
		}
		if (!NewModifiers.IsEmpty())
		{
			CameraManager->ReplaceModifiers(TConstArrayView<UComposableCameraNodeModifierDataAsset*>(), NewModifiers, true);
			if (bDeinitialized)
			{
				return;
			}
		}
		return;
	}
	case EComposableCameraMeshProfileType::Action:
	{
		if (UComposableCameraActionTypeAsset* Asset = Profile->Action.ActionAsset.Get())
		{
			FComposableCameraParameterBlock Parameters;
			Profile->Action.BuildParameterBlock(*Asset, State.PlayerController.Get(), CameraManager, Layer.StorageActor.Get(), Parameters);
			if (LayerOverrides)
			{
				LayerOverrides->ApplyOverridesToActionParameterBlock(*Asset, Parameters);
			}
			UComposableCameraActionBase* NewAction = CameraManager->AddCameraActionFromAsset(Asset, Parameters, Profile->Action.bOnlyForCurrentCamera);
			if (bDeinitialized)
			{
				return;
			}
			State.ActiveLayers[InsertedIndex].ActionInstance = NewAction;
		}
		else if (!Profile->Action.ActionAsset.IsNull())
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT("Mesh Layer '%s' could not load ActionAsset '%s'."),
				*Layer.LayerName.ToString(), *Profile->Action.ActionAsset.ToSoftObjectPath().ToString());
		}
		return;
	}
	case EComposableCameraMeshProfileType::Patch:
	{
		UComposableCameraPatchManager* Manager = Profile->Patch.bContextScoped
			? ResolveContextScopedPatchManager(State, CameraManager)
			: CameraManager->GetGlobalPatchManager();
		if (UComposableCameraPatchTypeAsset* Asset = Profile->Patch.PatchAsset.Get(); Asset && Manager)
		{
			FComposableCameraParameterBlock Parameters;
			Profile->Patch.BuildParameterBlock(*Asset, Parameters);
			if (LayerOverrides)
			{
				LayerOverrides->ApplyOverridesToTypeParameterBlock(
					*Asset,
					Parameters,
					FString::Printf(TEXT("Mesh Layer '%s'"), *Layer.LayerName.ToString()));
			}
			UComposableCameraPatchHandle* NewHandle = Manager->AddPatch(Asset, Profile->Patch.ActivationParams, Parameters);
			if (bDeinitialized)
			{
				return;
			}
			State.ActiveLayers[InsertedIndex].PatchHandle = NewHandle;
			State.ActiveLayers[InsertedIndex].PatchManager = Manager;
			State.ActiveLayers[InsertedIndex].bPatchFinishedNaturally = false;
		}
		else if (!Profile->Patch.PatchAsset.IsNull())
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT("Mesh Layer '%s' could not activate PatchAsset '%s': asset or active PatchManager unavailable."),
				*Layer.LayerName.ToString(), *Profile->Patch.PatchAsset.ToSoftObjectPath().ToString());
		}
		return;
	}
	default:
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Mesh Profile '%s' has an invalid Type."), *Profile->GetPathName());
		return;
	}

	UComposableCameraTypeAsset* CameraType = Profile->Camera.CameraType.IsNull()
		? nullptr
		: Profile->Camera.CameraType.Get();
	if (!CameraType || CameraType->IsA<UComposableCameraPatchTypeAsset>())
	{
		if (!Profile->Camera.CameraType.IsNull())
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT(
				"Mesh Layer '%s' requires a valid CameraType asset (Patch assets use the Patch Profile Type): '%s'."),
				*Layer.LayerName.ToString(),
				*Profile->Camera.CameraType.ToSoftObjectPath().ToString());
		}
		return;
	}

	FComposableCameraParameterBlock CameraParameters;
	const FString LayerSourceDesc = FString::Printf(TEXT("Mesh Layer '%s'"), *Layer.LayerName.ToString());
	Profile->Camera.BuildParameterBlock(
		*CameraType,
		CameraParameters,
		LayerSourceDesc);
	if (LayerOverrides)
	{
		LayerOverrides->ApplyOverridesToTypeParameterBlock(*CameraType, CameraParameters, LayerSourceDesc);
	}
	FComposableCameraActivateParams ActivationParams = Profile->Camera.ActivationParams;
	ActivationParams.bIsTransient = false;
	ActivationParams.LifeTime = -1.0f;
	UComposableCameraTransitionDataAsset* TransitionOverride =
		Profile->Camera.TransitionOverride.IsNull()
			? nullptr
			: Profile->Camera.TransitionOverride.Get();

	const FName ContextHint(*FString::Printf(
		TEXT("Mesh_%s_%s"),
		*Layer.LayerName.ToString(),
		*Layer.LayerId.ToString(EGuidFormats::Short)));
	UComposableCameraInstance* PreviousCamera = CameraManager->GetRunningCamera();
	if (!UE::ComposableCameras::Mesh::ShouldCreateTemporaryCameraContext(
		true,
		!State.ActiveLayers[InsertedIndex].OwnedCameraContextName.IsNone()))
	{
		return;
	}
	const TWeakObjectPtr<AComposableCameraPlayerCameraManager> ManagerIdentity(CameraManager);
	FName ActivatedContextName = NAME_None;
	UComposableCameraInstance* ActivatedCamera =
		CameraManager->ActivateNewCameraFromTypeAssetInTemporaryContext(
			CameraType,
			TransitionOverride,
			ActivationParams,
			CameraParameters,
			ContextHint,
			ActivatedContextName,
			InsertBelowCameraContextName);
	if (bDeinitialized)
	{
		return;
	}
	CameraManager = ManagerIdentity.Get();
	const bool bInsertedBelowActive = !InsertBelowCameraContextName.IsNone()
		&& !ActivatedContextName.IsNone()
		&& IsValid(CameraManager)
		&& CameraManager->GetActiveContextName() != ActivatedContextName;
	if (!ActivatedCamera
		|| (!bInsertedBelowActive && ActivatedCamera == PreviousCamera)
		|| ActivatedContextName.IsNone())
	{
		ActivatedContextName = NAME_None;
	}
	State.ActiveLayers[InsertedIndex].OwnedCameraContextName = ActivatedContextName;
}

void UComposableCameraMeshWorldSubsystem::ExitLayer(
	FActiveLayerState& LayerState,
	AComposableCameraPlayerCameraManager* CameraManager)
{
	// Snapshot and clear LayerState BEFORE invoking any external callback so re-entrant
	// Deinitialize() resetting PlayerStates can never cause a UAF on LayerState.
	const TWeakObjectPtr<AComposableCameraPlayerCameraManager> ManagerIdentity(CameraManager);
	const TWeakObjectPtr<UComposableCameraActionBase> ActionToRemove = LayerState.ActionInstance;
	const TWeakObjectPtr<UComposableCameraPatchManager> PatchManagerToExpire = LayerState.PatchManager;
	TStrongObjectPtr<UComposableCameraPatchHandle> PatchHandleToExpire(LayerState.PatchHandle.Get());
	TArray<TWeakObjectPtr<UComposableCameraNodeModifierDataAsset>, TInlineAllocator<4>> ModifierWeakList = MoveTemp(LayerState.ModifierInstances);
	const FName ContextName = LayerState.OwnedCameraContextName;
	TWeakObjectPtr<UComposableCameraTransitionDataAsset> ExitTransitionWeak;
	if (const UComposableCameraMeshProfile* ActiveProfile = LayerState.Profile.Get())
	{
		ExitTransitionWeak = ActiveProfile->Camera.ExitTransitionOverride.IsNull()
			? nullptr
			: ActiveProfile->Camera.ExitTransitionOverride.Get();
	}

	LayerState.ActionInstance.Reset();
	LayerState.PatchHandle = nullptr;
	LayerState.PatchManager.Reset();
	LayerState.bPatchFinishedNaturally = false;
	LayerState.ModifierInstances.Reset();
	LayerState.OwnedCameraContextName = NAME_None;
	LayerState.Profile.Reset();
	LayerState.StorageActor.Reset();

	if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed()) CameraManager = nullptr;
	if (CameraManager)
	{
		if (UComposableCameraActionBase* Action = ActionToRemove.Get())
		{
			CameraManager->RemoveCameraAction(Action);
			if (bDeinitialized)
			{
				return;
			}
		}
	}
	if (UComposableCameraPatchManager* Manager = PatchManagerToExpire.Get();
		Manager && PatchHandleToExpire.IsValid() && !PatchHandleToExpire->WasRequestIgnored())
	{
		Manager->ExpirePatch(PatchHandleToExpire.Get());
		if (bDeinitialized)
		{
			return;
		}
	}
	PatchHandleToExpire.Reset();

	CameraManager = ManagerIdentity.Get();
	if (!IsValid(CameraManager) || CameraManager->IsActorBeingDestroyed())
	{
		return;
	}

	TArray<UComposableCameraNodeModifierDataAsset*, TInlineAllocator<4>> RemovedModifiers;
	RemovedModifiers.Reserve(ModifierWeakList.Num());
	for (const TWeakObjectPtr<UComposableCameraNodeModifierDataAsset>& ModifierPtr : ModifierWeakList)
	{
		if (UComposableCameraNodeModifierDataAsset* Modifier = ModifierPtr.Get())
		{
			RemovedModifiers.Add(Modifier);
		}
	}
	if (!RemovedModifiers.IsEmpty())
	{
		CameraManager->ReplaceModifiers(
			RemovedModifiers,
			TConstArrayView<UComposableCameraNodeModifierDataAsset*>(),
			false);
		if (bDeinitialized)
		{
			return;
		}
	}

	bool bPoppedActiveCameraContext = false;
	CameraManager = ManagerIdentity.Get();
	if (IsValid(CameraManager) && !CameraManager->IsActorBeingDestroyed() && !ContextName.IsNone())
	{
		const UComposableCameraContextStack* ContextStack = CameraManager->GetContextStack();
		if (ContextStack && ContextStack->GetDirectorForContext(ContextName))
		{
			bPoppedActiveCameraContext =
				CameraManager->GetActiveContextName() == ContextName;
			CameraManager->PopCameraContext(ContextName, ExitTransitionWeak.Get());
			if (bDeinitialized)
			{
				return;
			}
		}
	}

	// An active pop resumes the exact lower camera state that existed before
	// this Layer entered. Other exits change the current camera's modifier set.
	CameraManager = ManagerIdentity.Get();
	// Destruction callbacks can retire the PCM too. Never reactivate it here.
	const bool bCanRefreshManager = IsValid(CameraManager) && !CameraManager->IsActorBeingDestroyed();
	if (bCanRefreshManager && UE::ComposableCameras::Mesh::ShouldSyncModifierSelectionAfterLayerExit(
		!RemovedModifiers.IsEmpty(),
		bPoppedActiveCameraContext))
	{
		// The lower camera already has the correct pre-entry properties. Only
		// drop stale EffectiveModifiers references; rebuilding would reset it.
		CameraManager->RefreshEffectiveModifierSelection();
	}
	else if (bCanRefreshManager && UE::ComposableCameras::Mesh::ShouldRefreshModifiersAfterLayerExit(
		!RemovedModifiers.IsEmpty(),
		bPoppedActiveCameraContext))
	{
		CameraManager->OnModifierChanged();
	}
}

void UComposableCameraMeshWorldSubsystem::RemoveStateEffects(FPlayerLayerState& State)
{
	const TWeakObjectPtr<AComposableCameraPlayerCameraManager> CameraManager = State.CameraManager;
	UnbindPlayerOwners(State);
	for (int32 LayerIndex = State.ActiveLayers.Num() - 1; LayerIndex >= 0; --LayerIndex)
	{
		ExitLayer(State.ActiveLayers[LayerIndex], CameraManager.Get());
		if (bDeinitialized)
		{
			return;
		}
	}
	State.ActiveLayers.Reset();
	State.PlayerController.Reset();
	State.CameraManager.Reset();
}
