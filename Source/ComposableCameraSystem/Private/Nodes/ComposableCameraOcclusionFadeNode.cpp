// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraOcclusionFadeNode.h"

#include "CollisionQueryParams.h"
#include "ComposableCameraSystemModule.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DataAssets/ComposableCameraTargetInfo.h"
#include "Engine/HitResult.h"
#include "Engine/Level.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "UObject/GCObject.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

namespace
{
	static uint64 AllocateOcclusionFadeOwnerToken()
	{
		static std::atomic<uint64> GNextOwnerToken{ 1 };
		return GNextOwnerToken.fetch_add(1, std::memory_order_relaxed);
	}

	struct FComposableCameraFadeSlotOwner
	{
		uint64 OwnerToken = 0;
		TWeakObjectPtr<const UObject> GCAnchor;
		TObjectPtr<UMaterialInterface> Material;
	};

	struct FComposableCameraFadeSlotOwnership
	{
		TObjectPtr<UMaterialInterface> OriginalMaterial;
		TObjectPtr<UMaterialInterface> InstalledMaterial;
		TArray<FComposableCameraFadeSlotOwner> Owners;
		bool bOwnsInstalledMaterial = false;
	};

	/** One original per component slot, regardless of acquisition/release order.
	 *  Supports both Arena-allocated FOcclusionFadeNodeEvaluator (via monotonic
	 *  OwnerToken + explicit RegisterOwner/UnregisterOwner) and standalone
	 *  UComposableCameraOcclusionFadeNode (with PostGarbageCollect fallback via GCAnchor). */
	class FComposableCameraFadeMaterialOwnership final : public FGCObject
	{
	public:
		inline static FComposableCameraFadeMaterialOwnership* GInstance = nullptr;
#if WITH_DEV_AUTOMATION_TESTS
		inline static std::atomic<uint64> GGetCallCount{ 0 };
#endif

		FComposableCameraFadeMaterialOwnership()
		{
			GInstance = this;
			PostGCHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddRaw(
				this, &FComposableCameraFadeMaterialOwnership::PruneInvalidOwners);
			GCCompleteHandle = FCoreUObjectDelegates::GarbageCollectComplete.AddRaw(
				this, &FComposableCameraFadeMaterialOwnership::PruneInvalidOwners);
			// MIDs are outered to their component (-> Actor -> Level -> World). Drop every entry for an
			// unloading world/level before GC verifies world cleanup, or this global FGCObject would
			// keep the old PIE / streamed world reachable (fatal stale-world reference check).
			WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddRaw(
				this, &FComposableCameraFadeMaterialOwnership::HandleWorldCleanup);
			PreLevelRemovedHandle = FWorldDelegates::PreLevelRemovedFromWorld.AddRaw(
				this, &FComposableCameraFadeMaterialOwnership::HandlePreLevelRemoved);
		}

		virtual ~FComposableCameraFadeMaterialOwnership() override
		{
			if (GInstance == this)
			{
				GInstance = nullptr;
			}
			if (PostGCHandle.IsValid())
			{
				if (!GExitPurge)
				{
					FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGCHandle);
				}
				PostGCHandle.Reset();
			}
			if (GCCompleteHandle.IsValid())
			{
				if (!GExitPurge)
				{
					FCoreUObjectDelegates::GarbageCollectComplete.Remove(GCCompleteHandle);
				}
				GCCompleteHandle.Reset();
			}
			if (WorldCleanupHandle.IsValid())
			{
				if (!GExitPurge)
				{
					FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
				}
				WorldCleanupHandle.Reset();
			}
			if (PreLevelRemovedHandle.IsValid())
			{
				if (!GExitPurge)
				{
					FWorldDelegates::PreLevelRemovedFromWorld.Remove(PreLevelRemovedHandle);
				}
				PreLevelRemovedHandle.Reset();
			}
		}

		/** Drop (and, when safe, restore) every faded slot whose component matches Predicate. */
		template <typename PredicateType>
		void DropComponentsMatching(PredicateType&& Predicate, bool bRestoreMaterials)
		{
			for (auto CompIt = Components.CreateIterator(); CompIt; ++CompIt)
			{
				UPrimitiveComponent* Primitive = CompIt.Key().Get();
				if (Primitive && !Predicate(Primitive))
				{
					continue;
				}
				if (bRestoreMaterials && IsValid(Primitive) && !GExitPurge && !IsGarbageCollecting()
					&& !Primitive->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
				{
					TArray<FComposableCameraFadeSlotOwnership>& Slots = CompIt.Value();
					for (int32 SlotIndex = 0; SlotIndex < Slots.Num(); ++SlotIndex)
					{
						const FComposableCameraFadeSlotOwnership& Slot = Slots[SlotIndex];
						if (Slot.bOwnsInstalledMaterial && !Slot.Owners.IsEmpty()
							&& SlotIndex < Primitive->GetNumMaterials()
							&& Primitive->GetMaterial(SlotIndex) == Slot.InstalledMaterial)
						{
							Primitive->SetMaterial(SlotIndex, Slot.OriginalMaterial);
						}
					}
				}
				CompIt.RemoveCurrent();
			}
		}

		void HandleWorldCleanup(UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
		{
			if (!World || Components.IsEmpty())
			{
				return;
			}
			DropComponentsMatching(
				[World](const UPrimitiveComponent* Primitive) { return Primitive->GetWorld() == World || Primitive->IsIn(World); },
				/*bRestoreMaterials=*/false);
		}

		void HandlePreLevelRemoved(ULevel* Level, UWorld* World)
		{
			if (Components.IsEmpty())
			{
				return;
			}
			if (!Level)
			{
				// Null level == every level of World is being removed.
				HandleWorldCleanup(World, false, false);
				return;
			}
			DropComponentsMatching(
				[Level](const UPrimitiveComponent* Primitive) { return Primitive->GetComponentLevel() == Level || Primitive->IsIn(Level); },
				/*bRestoreMaterials=*/true);
		}

		static FComposableCameraFadeMaterialOwnership* TryGet()
		{
			return GInstance;
		}

		static FComposableCameraFadeMaterialOwnership& Get()
		{
#if WITH_DEV_AUTOMATION_TESTS
			GGetCallCount.fetch_add(1, std::memory_order_relaxed);
#endif
			static FComposableCameraFadeMaterialOwnership Instance;
			return Instance;
		}

		void RegisterOwner(uint64 OwnerToken)
		{
			if (OwnerToken != 0)
			{
				LiveOwnerTokens.Add(OwnerToken);
			}
		}

		void RegisterStandaloneOwner(const void* StandaloneAnchorKey, uint64 OwnerToken)
		{
			RegisterOwner(OwnerToken);
			if (StandaloneAnchorKey && OwnerToken != 0)
			{
				StandaloneAnchorTokens.AddUnique(StandaloneAnchorKey, OwnerToken);
			}
		}

		void UnregisterOwner(uint64 OwnerToken, bool bAllowRenderStateMutation = true, const void* StandaloneAnchorKey = nullptr)
		{
			if (OwnerToken == 0)
			{
				return;
			}
			LiveOwnerTokens.Remove(OwnerToken);
			if (StandaloneAnchorKey)
			{
				StandaloneAnchorTokens.RemoveSingle(StandaloneAnchorKey, OwnerToken);
			}
			if (bAllowRenderStateMutation && !GExitPurge && !IsGarbageCollecting())
			{
				PruneInvalidOwners();
			}
		}

		void UnregisterStandaloneAnchor(const void* StandaloneAnchorKey, bool bAllowRenderStateMutation = false)
		{
			if (!StandaloneAnchorKey)
			{
				return;
			}
			TArray<uint64, TInlineAllocator<4>> Tokens;
			StandaloneAnchorTokens.MultiFind(StandaloneAnchorKey, Tokens);
			StandaloneAnchorTokens.Remove(StandaloneAnchorKey);
			for (uint64 Token : Tokens)
			{
				LiveOwnerTokens.Remove(Token);
			}
			if (bAllowRenderStateMutation && !Tokens.IsEmpty() && !GExitPurge && !IsGarbageCollecting())
			{
				PruneInvalidOwners();
			}
		}

		bool IsOwnerAlive(const FComposableCameraFadeSlotOwner& Owner) const
		{
			if (Owner.OwnerToken == 0 || !LiveOwnerTokens.Contains(Owner.OwnerToken))
			{
				return false;
			}
			if (Owner.GCAnchor.IsExplicitlyNull())
			{
				return true;
			}
			return Owner.GCAnchor.IsValid();
		}

		void PruneInvalidOwners()
		{
			if (GExitPurge || IsGarbageCollecting() || Components.IsEmpty())
			{
				return;
			}

			for (auto CompIt = Components.CreateIterator(); CompIt; ++CompIt)
			{
				UPrimitiveComponent* Primitive = CompIt.Key().Get();
				const bool bValidPrimitive = IsValid(Primitive)
					&& !Primitive->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed);
				if (!bValidPrimitive)
				{
					CompIt.RemoveCurrent();
					continue;
				}

				TArray<FComposableCameraFadeSlotOwnership>& Slots = CompIt.Value();
				bool bAnyOwnedSlotRemaining = false;
				for (int32 SlotIndex = 0; SlotIndex < Slots.Num(); ++SlotIndex)
				{
					FComposableCameraFadeSlotOwnership& Slot = Slots[SlotIndex];
					if (Slot.Owners.IsEmpty())
					{
						continue;
					}

					const bool bValidSlot = SlotIndex < Primitive->GetNumMaterials();
					if (!bValidSlot || Primitive->GetMaterial(SlotIndex) != Slot.InstalledMaterial)
					{
						Slot.bOwnsInstalledMaterial = false;
					}

					const bool bTopOwnerDied = !IsOwnerAlive(Slot.Owners.Last());
					Slot.Owners.RemoveAll(
						[this](const FComposableCameraFadeSlotOwner& Owner)
						{
							return !IsOwnerAlive(Owner);
						});

					if (bTopOwnerDied && Slot.bOwnsInstalledMaterial && bValidSlot)
					{
						UMaterialInterface* Replacement = Slot.Owners.IsEmpty()
							? Slot.OriginalMaterial.Get()
							: Slot.Owners.Last().Material.Get();
						Primitive->SetMaterial(SlotIndex, Replacement);
						Slot.InstalledMaterial = Replacement;
					}

					if (Slot.Owners.IsEmpty())
					{
						Slot.OriginalMaterial = nullptr;
						Slot.InstalledMaterial = nullptr;
						Slot.bOwnsInstalledMaterial = false;
					}
					else
					{
						bAnyOwnedSlotRemaining = true;
					}
				}

				if (!bAnyOwnedSlotRemaining)
				{
					CompIt.RemoveCurrent();
				}
			}
		}

		UMaterialInterface* Acquire(
			uint64 OwnerToken,
			const UObject* GCAnchor,
			UPrimitiveComponent* Component,
			int32 SlotIndex,
			UMaterialInterface* SourceMaterial)
		{
			RegisterOwner(OwnerToken);
			if (!IsGarbageCollecting())
			{
				PruneInvalidOwners();
			}
			TArray<FComposableCameraFadeSlotOwnership>& Slots = Components.FindOrAdd(Component);
			if (Slots.Num() <= SlotIndex)
			{
				Slots.SetNum(Component->GetNumMaterials());
			}
			FComposableCameraFadeSlotOwnership& Slot = Slots[SlotIndex];
			UMaterialInterface* CurrentMaterial = Component->GetMaterial(SlotIndex);
			if (Slot.Owners.IsEmpty() || !Slot.bOwnsInstalledMaterial
				|| CurrentMaterial != Slot.InstalledMaterial)
			{
				Slot.Owners.Reset();
				Slot.OriginalMaterial = CurrentMaterial;
				Slot.InstalledMaterial = nullptr;
				Slot.bOwnsInstalledMaterial = false;
			}

			UMaterialInstanceDynamic* Override = Component->CreateDynamicMaterialInstance(SlotIndex, SourceMaterial);
			if (!Override)
			{
				if (Component->GetMaterial(SlotIndex) == SourceMaterial)
				{
					Component->SetMaterial(SlotIndex, CurrentMaterial);
				}
				if (Slot.Owners.IsEmpty())
				{
					Slot.OriginalMaterial = nullptr;
				}
				if (!Slots.ContainsByPredicate([](const FComposableCameraFadeSlotOwnership& Entry)
					{ return !Entry.Owners.IsEmpty(); }))
				{
					Components.Remove(Component);
				}
				return nullptr;
			}

			FComposableCameraFadeSlotOwner& Owner = Slot.Owners.AddDefaulted_GetRef();
			Owner.OwnerToken = OwnerToken;
			Owner.GCAnchor = GCAnchor;
			Owner.Material = Override;
			Slot.InstalledMaterial = Override;
			Slot.bOwnsInstalledMaterial = true;
			return Override;
		}

		void Release(
			uint64 OwnerToken,
			const TWeakObjectPtr<UPrimitiveComponent>& Component,
			int32 SlotIndex)
		{
			if (!IsGarbageCollecting())
			{
				PruneInvalidOwners();
			}
			TArray<FComposableCameraFadeSlotOwnership>* Slots = Components.Find(Component);
			if (!Slots || !Slots->IsValidIndex(SlotIndex))
			{
				return;
			}
			FComposableCameraFadeSlotOwnership& Slot = (*Slots)[SlotIndex];
			const int32 OwnerIndex = Slot.Owners.IndexOfByPredicate(
				[OwnerToken](const FComposableCameraFadeSlotOwner& Owner) { return Owner.OwnerToken == OwnerToken; });
			if (OwnerIndex == INDEX_NONE)
			{
				return;
			}

			UPrimitiveComponent* Primitive = Component.Get();
			const bool bValidSlot = Primitive && SlotIndex < Primitive->GetNumMaterials();
			if (!bValidSlot || Primitive->GetMaterial(SlotIndex) != Slot.InstalledMaterial)
			{
				Slot.bOwnsInstalledMaterial = false;
			}

			const bool bWasInstalledOwner = OwnerIndex == Slot.Owners.Num() - 1;
			Slot.Owners.RemoveAt(OwnerIndex, EAllowShrinking::No);
			if (bWasInstalledOwner && Slot.bOwnsInstalledMaterial && !GExitPurge && !IsGarbageCollecting()
				&& IsValid(Primitive) && !Primitive->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
			{
				UMaterialInterface* Replacement = Slot.Owners.IsEmpty()
					? Slot.OriginalMaterial.Get() : Slot.Owners.Last().Material.Get();
				Primitive->SetMaterial(SlotIndex, Replacement);
				Slot.InstalledMaterial = Replacement;
			}

			if (Slot.Owners.IsEmpty())
			{
				Slot.OriginalMaterial = nullptr;
				Slot.InstalledMaterial = nullptr;
				Slot.bOwnsInstalledMaterial = false;
			}
			if (!Slots->ContainsByPredicate([](const FComposableCameraFadeSlotOwnership& Entry)
				{ return !Entry.Owners.IsEmpty(); }))
			{
				Components.Remove(Component);
			}
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			for (auto& ComponentEntry : Components)
			{
				// Never keep materials (whose outer chain roots the component's world) alive
				// for dead / destroyed components; PruneInvalidOwners drops those entries.
				const UPrimitiveComponent* Primitive = ComponentEntry.Key.Get();
				if (!IsValid(Primitive) || Primitive->HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed))
				{
					continue;
				}
				for (FComposableCameraFadeSlotOwnership& Slot : ComponentEntry.Value)
				{
					bool bAnyLiveOwner = false;
					for (FComposableCameraFadeSlotOwner& Owner : Slot.Owners)
					{
						if (IsOwnerAlive(Owner))
						{
							bAnyLiveOwner = true;
							Collector.AddReferencedObject(Owner.Material);
						}
					}
					// The final owner may already be garbage. Until post-GC restoration
					// this slot can be the only reference to the displaced material.
					if (bAnyLiveOwner || Slot.bOwnsInstalledMaterial)
					{
						Collector.AddReferencedObject(Slot.OriginalMaterial);
						Collector.AddReferencedObject(Slot.InstalledMaterial);
					}
				}
			}
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("ComposableCameraOcclusionMaterialOwnership");
		}

	private:
		// TWeakObjectPtrMapKeyFuncs: FWeakObjectPtr::operator== treats any two invalid weak
		// pointers as equal, which would conflate distinct GC'd components in one bucket.
		using FComponentSlotMap = TMap<
			TWeakObjectPtr<UPrimitiveComponent>,
			TArray<FComposableCameraFadeSlotOwnership>,
			FDefaultSetAllocator,
			TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<UPrimitiveComponent>, TArray<FComposableCameraFadeSlotOwnership>>>;
		FComponentSlotMap Components;
		TSet<uint64> LiveOwnerTokens;
		TMultiMap<const void*, uint64> StandaloneAnchorTokens;
		FDelegateHandle PostGCHandle;
		FDelegateHandle GCCompleteHandle;
		FDelegateHandle WorldCleanupHandle;
		FDelegateHandle PreLevelRemovedHandle;
	};

	/** Queries an already-installed MID on `Component` so a camera transition inherits active fade alpha instead of snapping opaque. */
	static float SampleExistingFadeAlphaBeforeAcquire(UPrimitiveComponent* Component, FName FadeParam)
	{
		if (!Component || FadeParam.IsNone())
		{
			return 0.f;
		}
		float SeedAlpha = 0.f;
		const int32 NumSlots = Component->GetNumMaterials();
		const FMaterialParameterInfo ParamInfo(FadeParam);
		for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
		{
			if (const UMaterialInstanceDynamic* PreExistingMID = Cast<UMaterialInstanceDynamic>(Component->GetMaterial(SlotIdx)))
			{
				float ExistingVal = 0.f;
				if (PreExistingMID->GetScalarParameterValue(ParamInfo, ExistingVal) && FMath::IsFinite(ExistingVal))
				{
					SeedAlpha = FMath::Max(SeedAlpha, FMath::Clamp(ExistingVal, 0.f, 1.f));
				}
			}
		}
		return SeedAlpha;
	}
}

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowOcclusionFadeGizmo(
		TEXT("CCS.Debug.Viewport.OcclusionFade"),
		0,
		TEXT("Show OcclusionFadeNode gizmo: red endpoint sphere at target (always), red sweep line camera-to-target (F8 / SIE only), cyan proximity sphere at camera (always).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}
#endif

UComposableCameraOcclusionFadeNode::UComposableCameraOcclusionFadeNode()
{
	PaletteCategory = TEXT("Collision & Occlusion");
}

#if WITH_DEV_AUTOMATION_TESTS
bool UComposableCameraOcclusionFadeNode::IsFadeMaterialOwnershipConstructedForTest()
{
	return FComposableCameraFadeMaterialOwnership::TryGet() != nullptr;
}

uint64 UComposableCameraOcclusionFadeNode::GetFadeMaterialOwnershipGetCountForTest()
{
	return FComposableCameraFadeMaterialOwnership::GGetCallCount.load(std::memory_order_relaxed);
}
#endif

void UComposableCameraOcclusionFadeNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	OnEvaluationStopped();
	if (StandaloneFadeOwnerToken == 0)
	{
		StandaloneFadeOwnerToken = AllocateOcclusionFadeOwnerToken();
	}
	FComposableCameraFadeMaterialOwnership::Get().RegisterOwner(StandaloneFadeOwnerToken);

	if (!OcclusionMaterial)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("OcclusionFadeNode: OcclusionMaterial is null on '%s'; node will no-op until one is assigned."),
			*GetNameSafe(this));
	}
}

void UComposableCameraOcclusionFadeNode::OnEvaluationStopped()
{
	RestoreAllOverrides();
	AppliedOcclusionMaterial = nullptr;
	PendingSweepHandle = FTraceHandle{};
	DesiredFadedScratch.Reset();
	ProximityOverlapsScratch.Reset();
#if !UE_BUILD_SHIPPING
	bDebugSweepSubmittedThisTick = false;
#endif
	Super::OnEvaluationStopped();
}

void UComposableCameraOcclusionFadeNode::OnTeardown()
{
	OnEvaluationStopped();
	if (StandaloneFadeOwnerToken != 0)
	{
		if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
		{
			Ownership->UnregisterOwner(StandaloneFadeOwnerToken);
		}
		StandaloneFadeOwnerToken = 0;
	}
	Super::OnTeardown();
}

void UComposableCameraOcclusionFadeNode::BeginDestroy()
{
	if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
	{
		if (StandaloneFadeOwnerToken != 0)
		{
			Ownership->UnregisterOwner(
				StandaloneFadeOwnerToken, /*bAllowRenderStateMutation=*/false);
		}
		Ownership->UnregisterStandaloneAnchor(this, /*bAllowRenderStateMutation=*/false);
	}
	StandaloneFadeOwnerToken = 0;
	Super::BeginDestroy();
}

void UComposableCameraOcclusionFadeNode::OnTickNode_Implementation(
	float DeltaTime, const FComposableCameraPose& /*CurrentCameraPose*/, FComposableCameraPose& OutCameraPose)
{
	UWorld* World = GetWorld();
	if (!World || !IsValid(OcclusionMaterial))
	{
		OnEvaluationStopped();
		return;
	}
	if (AppliedOcclusionMaterial != OcclusionMaterial)
	{
		OnEvaluationStopped();
		if (StandaloneFadeOwnerToken == 0)
		{
			StandaloneFadeOwnerToken = AllocateOcclusionFadeOwnerToken();
		}
		FComposableCameraFadeMaterialOwnership::Get().RegisterOwner(StandaloneFadeOwnerToken);
		AppliedOcclusionMaterial = OcclusionMaterial;
	}

	const FVector CameraPos = OutCameraPose.Position;
	LastCameraPosition = CameraPos;

	FVector TargetPos = CameraPos;
	const bool bHasTarget = ResolveTargetPoint(TargetPos);
	LastResolvedTargetPoint = TargetPos;

	DesiredFadedScratch.Reset();
	DesiredFadedScratch.Reserve(16);

	if (bFadeOccluders && bHasTarget)
	{
		ConsumePendingSweep(World, DesiredFadedScratch);
		SubmitOcclusionSweep(World, CameraPos, TargetPos);
	}
	else
	{
		PendingSweepHandle = FTraceHandle{};
	}

	if (bFadeNearbyActors)
	{
		RunProximityQuery(World, CameraPos, DesiredFadedScratch);
	}

	const bool bUseSmoothScalarFade = !FadeParameterName.IsNone();
	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;

	for (UPrimitiveComponent* Comp : DesiredFadedScratch)
	{
		ApplyOcclusionMaterial(Comp);
	}

	auto WriteFadeScalar = [this](FComposableCameraOcclusionMaterialOverride& Record, float Alpha)
	{
		if (FadeParameterName.IsNone())
		{
			return;
		}
		for (UMaterialInterface* Mat : Record.OverrideMaterials)
		{
			if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Mat))
			{
				MID->SetScalarParameterValue(FadeParameterName, Alpha);
			}
		}
	};

	for (int32 i = AppliedMaterialOverrides.Num() - 1; i >= 0; --i)
	{
		FComposableCameraOcclusionMaterialOverride& Record = AppliedMaterialOverrides[i];
		UPrimitiveComponent* Comp = Record.Component.Get();
		if (!IsValid(Comp))
		{
			RestoreAndRemoveOverrideAt(i);
			continue;
		}

		const bool bStillDesired = DesiredFadedScratch.Contains(Comp);
		if (!bStillDesired)
		{
			if (!bUseSmoothScalarFade)
			{
				RestoreAndRemoveOverrideAt(i);
				continue;
			}
			Record.bFadingOut = true;
			const float NewAlpha = FMath::Max(0.f, Record.CurrentFadeAlpha - SafeDeltaTime * (FMath::IsFinite(FadeOutSpeed) ? FMath::Max(0.01f, FadeOutSpeed) : 0.01f));
			if (!FMath::IsNearlyEqual(NewAlpha, Record.CurrentFadeAlpha, 1e-4f))
			{
				Record.CurrentFadeAlpha = NewAlpha;
				WriteFadeScalar(Record, NewAlpha);
			}
			if (Record.CurrentFadeAlpha <= UE_KINDA_SMALL_NUMBER)
			{
				RestoreAndRemoveOverrideAt(i);
			}
		}
		else
		{
			Record.bFadingOut = false;
			if (bUseSmoothScalarFade && Record.CurrentFadeAlpha < 1.f)
			{
				const float NewAlpha = FMath::Min(1.f, Record.CurrentFadeAlpha + SafeDeltaTime * (FMath::IsFinite(FadeInSpeed) ? FMath::Max(0.01f, FadeInSpeed) : 0.01f));
				if (!FMath::IsNearlyEqual(NewAlpha, Record.CurrentFadeAlpha, 1e-4f))
				{
					Record.CurrentFadeAlpha = NewAlpha;
					WriteFadeScalar(Record, NewAlpha);
				}
			}
		}
	}

	DesiredFadedScratch.Reset();
}

bool UComposableCameraOcclusionFadeNode::ResolveTargetPoint(FVector& OutTargetPoint) const
{
	FComposableCameraTargetInfo Info;
	Info.Actor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	Info.bUseBoneAsPivot = bUseBoneForDetection;
	Info.BoneName = BoneName;
	Info.Offset = FVector::ZeroVector;
	Info.bOffsetInLocalSpace = false;

	bool bUsedBone = false;
	if (!Info.ResolveWorldPoint(OutTargetPoint, &bUsedBone))
	{
		return false;
	}

	if (!bUsedBone)
	{
		OutTargetPoint += FVector(0.f, 0.f, PivotZOffset);
	}
	return true;
}

void UComposableCameraOcclusionFadeNode::ConsumePendingSweep(
	UWorld* World, TSet<UPrimitiveComponent*>& OutFadableComponents)
{
	if (!PendingSweepHandle.IsValid())
	{
		return;
	}

	FTraceDatum Datum;
	if (!World->QueryTraceData(PendingSweepHandle, Datum))
	{
		return;
	}

	for (const FHitResult& Hit : Datum.OutHits)
	{
		UPrimitiveComponent* Comp = Hit.GetComponent();
		if (PassesFadeFilters(Comp, /*bApplyOccluderTagFilter=*/true))
		{
			OutFadableComponents.Add(Comp);
		}
	}

	PendingSweepHandle = FTraceHandle{};
}

void UComposableCameraOcclusionFadeNode::SubmitOcclusionSweep(
	UWorld* World, const FVector& CameraPos, const FVector& TargetPos)
{
	static const FName OcclusionTraceTag(TEXT("ComposableCameraOcclusion"));
	static const FName OcclusionTraceOwnerTag(TEXT("OcclusionFadeNode"));

	FCollisionQueryParams Params(SCENE_QUERY_STAT(ComposableCameraOcclusionFadeSweep), false);
	Params.TraceTag = OcclusionTraceTag;
	Params.OwnerTag = OcclusionTraceOwnerTag;

	AActor* EffectivePivotActor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	if (EffectivePivotActor)
	{
		Params.AddIgnoredActor(EffectivePivotActor);
	}
	for (const TObjectPtr<AActor>& Extra : ExtraIgnoredActors)
	{
		if (Extra)
		{
			Params.AddIgnoredActor(Extra.Get());
		}
	}

	const FCollisionShape SweepShape = FCollisionShape::MakeSphere(FMath::Max(OcclusionSphereRadius, 0.f));

	PendingSweepHandle = World->AsyncSweepByChannel(
		EAsyncTraceType::Multi,
		CameraPos, TargetPos, FQuat::Identity,
		OcclusionChannel.GetValue(),
		SweepShape,
		Params,
		FCollisionResponseParams::DefaultResponseParam);

#if !UE_BUILD_SHIPPING
	DebugSweepStart = CameraPos;
	DebugSweepEnd = TargetPos;
	bDebugSweepSubmittedThisTick = true;
#endif
}

void UComposableCameraOcclusionFadeNode::RunProximityQuery(
	UWorld* World, const FVector& CameraPos, TSet<UPrimitiveComponent*>& OutFadableComponents)
{
	const UClass* EffectiveClass = ProximityActorClass ? *ProximityActorClass : APawn::StaticClass();

	ProximityOverlapsScratch.Reset();
	const FCollisionShape Shape = FCollisionShape::MakeSphere(FMath::Max(ProximityRadius, 0.f));

	FCollisionObjectQueryParams ObjParams = EffectiveClass->IsChildOf(APawn::StaticClass())
		? FCollisionObjectQueryParams(ECC_Pawn)
		: FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllObjects);

	FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(ComposableCameraOcclusionFadeProximity), false);
	AActor* EffectivePivotActor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	if (EffectivePivotActor && bIgnorePivotActorInProximity)
	{
		QueryParams.AddIgnoredActor(EffectivePivotActor);
	}
	for (const TObjectPtr<AActor>& Extra : ExtraIgnoredActors)
	{
		if (Extra)
		{
			QueryParams.AddIgnoredActor(Extra.Get());
		}
	}

	World->OverlapMultiByObjectType(ProximityOverlapsScratch, CameraPos, FQuat::Identity, ObjParams, Shape, QueryParams);

	for (const FOverlapResult& Overlap : ProximityOverlapsScratch)
	{
		AActor* HitActor = Overlap.GetActor();
		if (!HitActor || !HitActor->IsA(EffectiveClass))
		{
			continue;
		}
		CollectFadableComponentsOnActor(HitActor, OutFadableComponents);
	}
}

bool UComposableCameraOcclusionFadeNode::PassesFadeFilters(
	UPrimitiveComponent* Component, bool bApplyOccluderTagFilter) const
{
	if (!Component)
	{
		return false;
	}

	const bool bIsSkeletal = Component->IsA<USkeletalMeshComponent>();
	const bool bIsStatic = Component->IsA<UStaticMeshComponent>();
	if (bIsSkeletal && !bAffectSkeletalMeshes) { return false; }
	if (bIsStatic && !bAffectStaticMeshes) { return false; }

	if (bApplyOccluderTagFilter && !OccluderComponentTag.IsNone())
	{
		if (!Component->ComponentHasTag(OccluderComponentTag))
		{
			return false;
		}
	}

	return true;
}

void UComposableCameraOcclusionFadeNode::CollectFadableComponentsOnActor(
	AActor* Actor, TSet<UPrimitiveComponent*>& Out) const
{
	if (!Actor) { return; }

	TArray<UPrimitiveComponent*, TInlineAllocator<8>> PrimComps;
	Actor->GetComponents<UPrimitiveComponent>(PrimComps);
	for (UPrimitiveComponent* Comp : PrimComps)
	{
		if (PassesFadeFilters(Comp, /*bApplyOccluderTagFilter=*/false))
		{
			Out.Add(Comp);
		}
	}
}

void UComposableCameraOcclusionFadeNode::ApplyOcclusionMaterial(UPrimitiveComponent* Component)
{
	if (!Component || !OcclusionMaterial)
	{
		return;
	}

	for (const FComposableCameraOcclusionMaterialOverride& Existing : AppliedMaterialOverrides)
	{
		if (Existing.Component.Get() == Component)
		{
			return;
		}
	}

	const float SeededFadeAlpha = FadeParameterName.IsNone()
		? 1.f
		: SampleExistingFadeAlphaBeforeAcquire(Component, FadeParameterName);

	FComposableCameraOcclusionMaterialOverride Record;
	Record.Component = Component;
	Record.CurrentFadeAlpha = SeededFadeAlpha;
	Record.bFadingOut = false;

	if (StandaloneFadeOwnerToken == 0)
	{
		StandaloneFadeOwnerToken = AllocateOcclusionFadeOwnerToken();
	}

	const int32 NumSlots = Component->GetNumMaterials();
	Record.OverrideMaterials.Reserve(NumSlots);

	for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
	{
		UMaterialInterface* Acquired = FComposableCameraFadeMaterialOwnership::Get().Acquire(
			StandaloneFadeOwnerToken, this, Component, SlotIdx, OcclusionMaterial);
		if (!FadeParameterName.IsNone())
		{
			if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Acquired))
			{
				MID->SetScalarParameterValue(FadeParameterName, SeededFadeAlpha);
			}
		}
		Record.OverrideMaterials.Add(Acquired);
	}

	AppliedMaterialOverrides.Add(MoveTemp(Record));
}

void UComposableCameraOcclusionFadeNode::RestoreAndRemoveOverrideAt(int32 Index)
{
	if (!AppliedMaterialOverrides.IsValidIndex(Index))
	{
		return;
	}

	FComposableCameraOcclusionMaterialOverride& Record = AppliedMaterialOverrides[Index];
	if (StandaloneFadeOwnerToken != 0)
	{
		if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
		{
			for (int32 SlotIdx = 0; SlotIdx < Record.OverrideMaterials.Num(); ++SlotIdx)
			{
				Ownership->Release(StandaloneFadeOwnerToken, Record.Component, SlotIdx);
			}
		}
	}

	AppliedMaterialOverrides.RemoveAtSwap(Index, EAllowShrinking::No);
}

void UComposableCameraOcclusionFadeNode::RestoreAllOverrides()
{
	for (int32 i = AppliedMaterialOverrides.Num() - 1; i >= 0; --i)
	{
		RestoreAndRemoveOverrideAt(i);
	}
}

void UComposableCameraOcclusionFadeNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: pivot actor source.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PivotActorSource");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActorSource", "Pivot Actor Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(PivotActorSource)) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActorSource_Tip",
			"Selects whether the fade target comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	// Input: pivot actor.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PivotActor");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActor", "Pivot Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActor_Tip",
			"Actor whose location (+ PivotZOffset or BoneName) is the line-of-sight target and the auto-ignored pawn.");
		OutPins.Add(Pin);
	}

	// Input: PivotZOffset.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PivotZOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotZOffset", "Pivot Z Offset");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(PivotZOffset);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotZOffset_Tip",
			"World-Z offset added on top of the actor location when bUseBoneForDetection is false.");
		OutPins.Add(Pin);
	}

	// Input: bUseBoneForDetection.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bUseBoneForDetection");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_UseBone", "Use Bone For Detection");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bUseBoneForDetection ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_UseBone_Tip",
			"When true, the target point is sampled at BoneName on PivotActor's skeletal mesh.");
		OutPins.Add(Pin);
	}

	// Input: BoneName.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("BoneName");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_BoneName", "Bone Name");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Name;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = BoneName.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_BoneName_Tip",
			"Bone / socket name sampled on PivotActor's skeletal mesh when bUseBoneForDetection is true.");
		OutPins.Add(Pin);
	}

	// Input: occlusion material.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("OcclusionMaterial");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_Material", "Occlusion Material");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Object;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_Material_Tip",
			"Material swapped onto each faded primitive's slots. Fade look and timing live in this material's shader.");
		OutPins.Add(Pin);
	}

	// Input: FadeParameterName.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FadeParameterName");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeParam", "Fade Parameter Name");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Name;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FadeParameterName.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeParam_Tip",
			"Optional scalar parameter name on OcclusionMaterial MIDs driven smoothly 0 -> 1 on fade-in and 1 -> 0 on fade-out.");
		OutPins.Add(Pin);
	}

	// Input: FadeInSpeed.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FadeInSpeed");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeInSpeed", "Fade In Speed");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(FadeInSpeed);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeInSpeed_Tip",
			"Scalar fade-in rate (alpha units per second) when FadeParameterName is set.");
		OutPins.Add(Pin);
	}

	// Input: FadeOutSpeed.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FadeOutSpeed");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeOutSpeed", "Fade Out Speed");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(FadeOutSpeed);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeOutSpeed_Tip",
			"Scalar fade-out rate (alpha units per second) before restoring original material when FadeParameterName is set.");
		OutPins.Add(Pin);
	}

	// Input: bAffectStaticMeshes.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bAffectStaticMeshes");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_AffectStatic", "Affect Static Meshes");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bAffectStaticMeshes ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_AffectStatic_Tip",
			"Whether static mesh components are eligible for fade.");
		OutPins.Add(Pin);
	}

	// Input: bAffectSkeletalMeshes.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bAffectSkeletalMeshes");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_AffectSkel", "Affect Skeletal Meshes");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bAffectSkeletalMeshes ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_AffectSkel_Tip",
			"Whether skeletal mesh components are eligible for fade.");
		OutPins.Add(Pin);
	}

	// Input: bFadeOccluders.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bFadeOccluders");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeOccluders", "Fade Occluders");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bFadeOccluders ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeOccluders_Tip",
			"Master switch for line-of-sight occlusion detection.");
		OutPins.Add(Pin);
	}

	// Input: OcclusionChannel.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("OcclusionChannel");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_Channel", "Occlusion Channel");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<ECollisionChannel>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(OcclusionChannel.GetValue())) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_Channel_Tip",
			"Collision channel used by the async sphere sweep from camera to target.");
		OutPins.Add(Pin);
	}

	// Input: OcclusionSphereRadius.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("OcclusionSphereRadius");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_Radius", "Occlusion Sphere Radius");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(OcclusionSphereRadius);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_Radius_Tip",
			"Radius of the async sphere sweep used to detect line-of-sight occluders.");
		OutPins.Add(Pin);
	}

	// Input: OccluderComponentTag.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("OccluderComponentTag");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_OccluderTag", "Occluder Component Tag");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Name;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = OccluderComponentTag.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_OccluderTag_Tip",
			"Optional component-tag filter applied to line-of-sight occluders.");
		OutPins.Add(Pin);
	}

	// Input: bFadeNearbyActors.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bFadeNearbyActors");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeNearby", "Fade Nearby Actors");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bFadeNearbyActors ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_FadeNearby_Tip",
			"Master switch for proximity-based fade.");
		OutPins.Add(Pin);
	}

	// Input: ProximityRadius.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("ProximityRadius");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_ProxRadius", "Proximity Radius");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(ProximityRadius);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_ProxRadius_Tip",
			"Radius of the sphere-overlap around the camera for proximity fade.");
		OutPins.Add(Pin);
	}

	// Input: bIgnorePivotActorInProximity.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("bIgnorePivotActorInProximity");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_IgnorePivotProx", "Ignore Pivot Actor In Proximity");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bIgnorePivotActorInProximity ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_IgnorePivotProx_Tip",
			"When true, PivotActor is excluded from proximity fade even if it lies within ProximityRadius.");
		OutPins.Add(Pin);
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraOcclusionFadeNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowOcclusionFadeGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }

	if (bFadeOccluders && bDebugSweepSubmittedThisTick)
	{
		const FColor SweepColor = FComposableCameraViewportDebugColors::OcclusionFadeSweep();

		Draw.DrawSphere(
			DebugSweepEnd, /*Radius=*/FMath::Max(OcclusionSphereRadius, 4.f),
			SweepColor, /*Alpha=*/80, /*DepthPriority=*/0, /*bSolid=*/true,
			/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Occlusion Target"));

		if (bViewerIsOutsideCamera)
		{
			Draw.DrawLine(DebugSweepStart, DebugSweepEnd, SweepColor, /*Thickness=*/1.0f, /*DepthPriority=*/0);
		}
	}

	if (bFadeNearbyActors)
	{
		const FColor ProximityColor = FComposableCameraViewportDebugColors::OcclusionFadeProximity();
		Draw.DrawSphere(
			LastCameraPosition, FMath::Max(ProximityRadius, 4.f),
			ProximityColor, /*Alpha=*/50, /*DepthPriority=*/0, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Occlusion Proximity"));
	}
}
#endif

namespace
{
	class FOcclusionFadeNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraOcclusionFadeNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> PivotActorSourceIn;
		TComposableCameraNodeActorInput<AActor> PivotActorIn;
		TComposableCameraNodeInput<float> PivotZOffsetIn;
		TComposableCameraNodeInput<bool> bUseBoneForDetectionIn;
		TComposableCameraNodeInput<FName> BoneNameIn;
		TComposableCameraNodeObjectInput<UMaterialInterface> OcclusionMaterialIn;
		TComposableCameraNodeInput<FName> FadeParameterNameIn;
		TComposableCameraNodeInput<float> FadeInSpeedIn;
		TComposableCameraNodeInput<float> FadeOutSpeedIn;
		TComposableCameraNodeInput<bool> bAffectStaticMeshesIn;
		TComposableCameraNodeInput<bool> bAffectSkeletalMeshesIn;
		TComposableCameraNodeInput<bool> bFadeOccludersIn;
		TComposableCameraNodeEnumInput<ECollisionChannel> OcclusionChannelIn;
		TComposableCameraNodeInput<float> OcclusionSphereRadiusIn;
		TComposableCameraNodeInput<FName> OccluderComponentTagIn;
		TComposableCameraNodeInput<bool> bFadeNearbyActorsIn;
		TComposableCameraNodeInput<float> ProximityRadiusIn;
		TComposableCameraNodeInput<bool> bIgnorePivotActorInProximityIn;

		uint64 OwnerToken = 0;
		const void* StandaloneAnchorKey = nullptr;
		TArray<FComposableCameraOcclusionMaterialOverride> AppliedMaterialOverrides;
		TObjectPtr<UMaterialInterface> AppliedOcclusionMaterial = nullptr;
		FTraceHandle PendingSweepHandle;
		FVector LastResolvedTargetPoint = FVector::ZeroVector;
		FVector LastCameraPosition = FVector::ZeroVector;
		TSet<UPrimitiveComponent*> DesiredFadedScratch;
		TArray<FOverlapResult> ProximityOverlapsScratch;

#if !UE_BUILD_SHIPPING
		FVector DebugSweepStart = FVector::ZeroVector;
		FVector DebugSweepEnd = FVector::ZeroVector;
		float LastOcclusionSphereRadius = 10.f;
		float LastProximityRadius = 100.f;
		bool bLastFadeOccluders = false;
		bool bLastFadeNearbyActors = false;
		bool bDebugSweepSubmittedThisTick = false;
#endif

	public:
		FOcclusionFadeNodeEvaluator()
		{
			SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects);
		}

		virtual ~FOcclusionFadeNodeEvaluator() override
		{
			if (OwnerToken != 0)
			{
				if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
				{
					Ownership->UnregisterOwner(
						OwnerToken, /*bAllowRenderStateMutation=*/false, StandaloneAnchorKey);
				}
				OwnerToken = 0;
				StandaloneAnchorKey = nullptr;
			}
		}

	private:
		void RegisterCurrentOwnerToken()
		{
			if (OwnerToken == 0)
			{
				OwnerToken = AllocateOcclusionFadeOwnerToken();
			}
			FComposableCameraFadeMaterialOwnership& Ownership = FComposableCameraFadeMaterialOwnership::Get();
			if (!GetOwningEvaluator())
			{
				StandaloneAnchorKey = GetNodeTemplate();
				Ownership.RegisterStandaloneOwner(StandaloneAnchorKey, OwnerToken);
			}
			else
			{
				StandaloneAnchorKey = nullptr;
				Ownership.RegisterOwner(OwnerToken);
			}
		}
		bool PassesFilters(
			UPrimitiveComponent* Component,
			bool bAffectStatic,
			bool bAffectSkeletal,
			bool bApplyTagFilter,
			FName OccluderTag) const
		{
			if (!Component)
			{
				return false;
			}
			const bool bIsSkeletal = Component->IsA<USkeletalMeshComponent>();
			const bool bIsStatic = Component->IsA<UStaticMeshComponent>();
			if (bIsSkeletal && !bAffectSkeletal) { return false; }
			if (bIsStatic && !bAffectStatic) { return false; }
			if (bApplyTagFilter && !OccluderTag.IsNone() && !Component->ComponentHasTag(OccluderTag))
			{
				return false;
			}
			return true;
		}

		bool ResolveTarget(const FComposableCameraRuntimeDataBlock* DB, AActor* EffectivePivot, FVector& OutTargetPoint) const
		{
			FComposableCameraTargetInfo Info;
			Info.Actor = EffectivePivot;
			Info.bUseBoneAsPivot = bUseBoneForDetectionIn.Get(DB);
			Info.BoneName = BoneNameIn.Get(DB);
			Info.Offset = FVector::ZeroVector;
			Info.bOffsetInLocalSpace = false;

			bool bUsedBone = false;
			if (!Info.ResolveWorldPoint(OutTargetPoint, &bUsedBone))
			{
				return false;
			}
			if (!bUsedBone)
			{
				OutTargetPoint += FVector(0.f, 0.f, PivotZOffsetIn.Get(DB));
			}
			return true;
		}

		void RestoreAndRemoveAt(int32 Index)
		{
			if (!AppliedMaterialOverrides.IsValidIndex(Index))
			{
				return;
			}
			FComposableCameraOcclusionMaterialOverride& Record = AppliedMaterialOverrides[Index];
			if (OwnerToken != 0)
			{
				if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
				{
					for (int32 SlotIdx = 0; SlotIdx < Record.OverrideMaterials.Num(); ++SlotIdx)
					{
						Ownership->Release(OwnerToken, Record.Component, SlotIdx);
					}
				}
			}
			AppliedMaterialOverrides.RemoveAtSwap(Index, EAllowShrinking::No);
		}

		void RestoreAll()
		{
			for (int32 i = AppliedMaterialOverrides.Num() - 1; i >= 0; --i)
			{
				RestoreAndRemoveAt(i);
			}
		}

		void ApplyMaterialToComponent(
			UPrimitiveComponent* Component,
			UMaterialInterface* SourceMaterial,
			FName FadeParam)
		{
			if (!Component || !SourceMaterial)
			{
				return;
			}
			for (const FComposableCameraOcclusionMaterialOverride& Existing : AppliedMaterialOverrides)
			{
				if (Existing.Component.Get() == Component)
				{
					return;
				}
			}

			const float SeededFadeAlpha = FadeParam.IsNone()
				? 1.f
				: SampleExistingFadeAlphaBeforeAcquire(Component, FadeParam);

			FComposableCameraOcclusionMaterialOverride Record;
			Record.Component = Component;
			Record.CurrentFadeAlpha = SeededFadeAlpha;
			Record.bFadingOut = false;

			const UObject* Anchor = GetOwningEvaluator()
				? GetEvaluationContextOwner()
				: GetNodeTemplate();
			if (!Anchor)
			{
				Anchor = GetNodeTemplate();
			}

			if (OwnerToken == 0 || (!GetOwningEvaluator() && StandaloneAnchorKey != GetNodeTemplate()))
			{
				RegisterCurrentOwnerToken();
			}

			const int32 NumSlots = Component->GetNumMaterials();
			Record.OverrideMaterials.Reserve(NumSlots);
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				UMaterialInterface* Acquired = FComposableCameraFadeMaterialOwnership::Get().Acquire(
					OwnerToken, Anchor, Component, SlotIdx, SourceMaterial);
				if (!FadeParam.IsNone())
				{
					if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Acquired))
					{
						MID->SetScalarParameterValue(FadeParam, SeededFadeAlpha);
					}
				}
				Record.OverrideMaterials.Add(Acquired);
			}

			AppliedMaterialOverrides.Add(MoveTemp(Record));
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("PivotActorSource"), PivotActorSourceIn, T->PivotActorSource);
			Binder.BindActorInput(TEXT("PivotActor"), PivotActorIn, T->PivotActor.Get());
			Binder.BindInput(TEXT("PivotZOffset"), PivotZOffsetIn, T->PivotZOffset);
			Binder.BindInput(TEXT("bUseBoneForDetection"), bUseBoneForDetectionIn, T->bUseBoneForDetection);
			Binder.BindInput(TEXT("BoneName"), BoneNameIn, T->BoneName);
			Binder.BindObjectInput(TEXT("OcclusionMaterial"), OcclusionMaterialIn, T->OcclusionMaterial.Get());
			Binder.BindInput(TEXT("FadeParameterName"), FadeParameterNameIn, T->FadeParameterName);
			Binder.BindInput(TEXT("FadeInSpeed"), FadeInSpeedIn, T->FadeInSpeed);
			Binder.BindInput(TEXT("FadeOutSpeed"), FadeOutSpeedIn, T->FadeOutSpeed);
			Binder.BindInput(TEXT("bAffectStaticMeshes"), bAffectStaticMeshesIn, T->bAffectStaticMeshes);
			Binder.BindInput(TEXT("bAffectSkeletalMeshes"), bAffectSkeletalMeshesIn, T->bAffectSkeletalMeshes);
			Binder.BindInput(TEXT("bFadeOccluders"), bFadeOccludersIn, T->bFadeOccluders);
			Binder.BindEnumInput(TEXT("OcclusionChannel"), OcclusionChannelIn, static_cast<ECollisionChannel>(T->OcclusionChannel.GetValue()));
			Binder.BindInput(TEXT("OcclusionSphereRadius"), OcclusionSphereRadiusIn, T->OcclusionSphereRadius);
			Binder.BindInput(TEXT("OccluderComponentTag"), OccluderComponentTagIn, T->OccluderComponentTag);
			Binder.BindInput(TEXT("bFadeNearbyActors"), bFadeNearbyActorsIn, T->bFadeNearbyActors);
			Binder.BindInput(TEXT("ProximityRadius"), ProximityRadiusIn, T->ProximityRadius);
			Binder.BindInput(TEXT("bIgnorePivotActorInProximity"), bIgnorePivotActorInProximityIn, T->bIgnorePivotActorInProximity);
		}

		virtual void OnInitialize() override
		{
			OnEvaluationStopped();
			RegisterCurrentOwnerToken();

			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			if (!OcclusionMaterialIn.Get(DB))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("OcclusionFadeNode: OcclusionMaterial is null on '%s'; node will no-op until one is assigned."),
					*GetNameSafe(GetNodeTemplate()));
			}
		}

		virtual void OnEvaluationStopped() override
		{
			RestoreAll();
			AppliedOcclusionMaterial = nullptr;
			PendingSweepHandle = FTraceHandle{};
			DesiredFadedScratch.Reset();
			ProximityOverlapsScratch.Reset();
#if !UE_BUILD_SHIPPING
			bDebugSweepSubmittedThisTick = false;
#endif
		}

		virtual void OnTeardown() override
		{
			OnEvaluationStopped();
			if (OwnerToken != 0)
			{
				if (FComposableCameraFadeMaterialOwnership* Ownership = FComposableCameraFadeMaterialOwnership::TryGet())
				{
					Ownership->UnregisterOwner(
						OwnerToken, /*bAllowRenderStateMutation=*/true, StandaloneAnchorKey);
				}
				OwnerToken = 0;
				StandaloneAnchorKey = nullptr;
			}
		}

		virtual void OnAddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(AppliedOcclusionMaterial);
			for (FComposableCameraOcclusionMaterialOverride& Record : AppliedMaterialOverrides)
			{
				Collector.AddReferencedObjects(Record.OverrideMaterials);
			}
		}

		virtual void OnTick(
			float DeltaTime,
			const FComposableCameraPose& /*CurrentCameraPose*/,
			FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const auto* T = GetNodeTemplate();
			UWorld* World = GetWorld();
			if (!World && T)
			{
				World = T->GetWorld();
			}
			UMaterialInterface* SourceMaterial = OcclusionMaterialIn.Get(DB);
			if (!World || !IsValid(SourceMaterial))
			{
				OnEvaluationStopped();
				return;
			}
			if (AppliedOcclusionMaterial != SourceMaterial)
			{
				OnEvaluationStopped();
				RegisterCurrentOwnerToken();
				AppliedOcclusionMaterial = SourceMaterial;
			}

			const FVector CameraPos = OutCameraPose.Position;
			LastCameraPosition = CameraPos;

			AActor* EffectivePivot = ComposableCameraSystem::ResolveActorInput(
				PivotActorSourceIn.Get(DB),
				PivotActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());

			FVector TargetPos = CameraPos;
			const bool bHasTarget = ResolveTarget(DB, EffectivePivot, TargetPos);
			LastResolvedTargetPoint = TargetPos;

			const bool bAffectStatic = bAffectStaticMeshesIn.Get(DB);
			const bool bAffectSkeletal = bAffectSkeletalMeshesIn.Get(DB);
			const bool bDoFadeOccluders = bFadeOccludersIn.Get(DB);
			const bool bDoFadeNearby = bFadeNearbyActorsIn.Get(DB);
			const float SphereRadius = OcclusionSphereRadiusIn.Get(DB);
			const float ProxRadius = ProximityRadiusIn.Get(DB);
			const FName OccluderTag = OccluderComponentTagIn.Get(DB);
			const FName FadeParam = FadeParameterNameIn.Get(DB);

#if !UE_BUILD_SHIPPING
			LastOcclusionSphereRadius = SphereRadius;
			LastProximityRadius = ProxRadius;
			bLastFadeOccluders = bDoFadeOccluders;
			bLastFadeNearbyActors = bDoFadeNearby;
			bDebugSweepSubmittedThisTick = false;
#endif

			DesiredFadedScratch.Reset();
			DesiredFadedScratch.Reserve(16);

			if (bDoFadeOccluders && bHasTarget)
			{
				if (PendingSweepHandle.IsValid())
				{
					FTraceDatum Datum;
					if (World->QueryTraceData(PendingSweepHandle, Datum))
					{
						for (const FHitResult& Hit : Datum.OutHits)
						{
							UPrimitiveComponent* Comp = Hit.GetComponent();
							if (PassesFilters(Comp, bAffectStatic, bAffectSkeletal, /*bApplyTagFilter=*/true, OccluderTag))
							{
								DesiredFadedScratch.Add(Comp);
							}
						}
						PendingSweepHandle = FTraceHandle{};
					}
				}

				static const FName OcclusionTraceTag(TEXT("ComposableCameraOcclusion"));
				static const FName OcclusionTraceOwnerTag(TEXT("OcclusionFadeNode"));

				FCollisionQueryParams Params(SCENE_QUERY_STAT(ComposableCameraOcclusionFadeSweep), false);
				Params.TraceTag = OcclusionTraceTag;
				Params.OwnerTag = OcclusionTraceOwnerTag;
				if (EffectivePivot)
				{
					Params.AddIgnoredActor(EffectivePivot);
				}
				for (const TObjectPtr<AActor>& Extra : T->ExtraIgnoredActors)
				{
					if (Extra)
					{
						Params.AddIgnoredActor(Extra.Get());
					}
				}

				const FCollisionShape SweepShape = FCollisionShape::MakeSphere(FMath::Max(SphereRadius, 0.f));
				PendingSweepHandle = World->AsyncSweepByChannel(
					EAsyncTraceType::Multi,
					CameraPos,
					TargetPos,
					FQuat::Identity,
					OcclusionChannelIn.Get(DB),
					SweepShape,
					Params,
					FCollisionResponseParams::DefaultResponseParam);

#if !UE_BUILD_SHIPPING
				DebugSweepStart = CameraPos;
				DebugSweepEnd = TargetPos;
				bDebugSweepSubmittedThisTick = true;
#endif
			}
			else
			{
				PendingSweepHandle = FTraceHandle{};
			}

			if (bDoFadeNearby)
			{
				const UClass* EffectiveClass = T->ProximityActorClass ? *T->ProximityActorClass : APawn::StaticClass();
				ProximityOverlapsScratch.Reset();
				const FCollisionShape Shape = FCollisionShape::MakeSphere(FMath::Max(ProxRadius, 0.f));
				FCollisionObjectQueryParams ObjParams = EffectiveClass->IsChildOf(APawn::StaticClass())
					? FCollisionObjectQueryParams(ECC_Pawn)
					: FCollisionObjectQueryParams(FCollisionObjectQueryParams::AllObjects);

				FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(ComposableCameraOcclusionFadeProximity), false);
				if (EffectivePivot && bIgnorePivotActorInProximityIn.Get(DB))
				{
					QueryParams.AddIgnoredActor(EffectivePivot);
				}
				for (const TObjectPtr<AActor>& Extra : T->ExtraIgnoredActors)
				{
					if (Extra)
					{
						QueryParams.AddIgnoredActor(Extra.Get());
					}
				}

				World->OverlapMultiByObjectType(ProximityOverlapsScratch, CameraPos, FQuat::Identity, ObjParams, Shape, QueryParams);

				for (const FOverlapResult& Overlap : ProximityOverlapsScratch)
				{
					AActor* HitActor = Overlap.GetActor();
					if (!HitActor || !HitActor->IsA(EffectiveClass))
					{
						continue;
					}
					TArray<UPrimitiveComponent*, TInlineAllocator<8>> PrimComps;
					HitActor->GetComponents<UPrimitiveComponent>(PrimComps);
					for (UPrimitiveComponent* Comp : PrimComps)
					{
						if (PassesFilters(Comp, bAffectStatic, bAffectSkeletal, /*bApplyTagFilter=*/false, NAME_None))
						{
							DesiredFadedScratch.Add(Comp);
						}
					}
				}
			}

			const bool bUseSmoothScalarFade = !FadeParam.IsNone();
			const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
			const float RawInSpeed = FadeInSpeedIn.Get(DB);
		const float InSpeed = FMath::IsFinite(RawInSpeed) ? FMath::Max(0.01f, RawInSpeed) : 0.01f;
			const float RawOutSpeed = FadeOutSpeedIn.Get(DB);
		const float OutSpeed = FMath::IsFinite(RawOutSpeed) ? FMath::Max(0.01f, RawOutSpeed) : 0.01f;

			for (UPrimitiveComponent* Comp : DesiredFadedScratch)
			{
				ApplyMaterialToComponent(Comp, SourceMaterial, FadeParam);
			}

			auto WriteFadeScalar = [&FadeParam](FComposableCameraOcclusionMaterialOverride& Record, float Alpha)
			{
				if (FadeParam.IsNone())
				{
					return;
				}
				for (UMaterialInterface* Mat : Record.OverrideMaterials)
				{
					if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Mat))
					{
						MID->SetScalarParameterValue(FadeParam, Alpha);
					}
				}
			};

			for (int32 i = AppliedMaterialOverrides.Num() - 1; i >= 0; --i)
			{
				FComposableCameraOcclusionMaterialOverride& Record = AppliedMaterialOverrides[i];
				UPrimitiveComponent* Comp = Record.Component.Get();
				if (!IsValid(Comp))
				{
					RestoreAndRemoveAt(i);
					continue;
				}

				const bool bStillDesired = DesiredFadedScratch.Contains(Comp);
				if (!bStillDesired)
				{
					if (!bUseSmoothScalarFade)
					{
						RestoreAndRemoveAt(i);
						continue;
					}
					Record.bFadingOut = true;
					const float NewAlpha = FMath::Max(0.f, Record.CurrentFadeAlpha - SafeDeltaTime * OutSpeed);
					if (!FMath::IsNearlyEqual(NewAlpha, Record.CurrentFadeAlpha, 1e-4f))
					{
						Record.CurrentFadeAlpha = NewAlpha;
						WriteFadeScalar(Record, NewAlpha);
					}
					if (Record.CurrentFadeAlpha <= UE_KINDA_SMALL_NUMBER)
					{
						RestoreAndRemoveAt(i);
					}
				}
				else
				{
					Record.bFadingOut = false;
					if (bUseSmoothScalarFade && Record.CurrentFadeAlpha < 1.f)
					{
						const float NewAlpha = FMath::Min(1.f, Record.CurrentFadeAlpha + SafeDeltaTime * InSpeed);
						if (!FMath::IsNearlyEqual(NewAlpha, Record.CurrentFadeAlpha, 1e-4f))
						{
							Record.CurrentFadeAlpha = NewAlpha;
							WriteFadeScalar(Record, NewAlpha);
						}
					}
				}
			}

			DesiredFadedScratch.Reset();
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowOcclusionFadeGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}

			if (bLastFadeOccluders && bDebugSweepSubmittedThisTick)
			{
				const FColor SweepColor = FComposableCameraViewportDebugColors::OcclusionFadeSweep();
				Draw.DrawSphere(
					DebugSweepEnd,
					FMath::Max(LastOcclusionSphereRadius, 4.f),
					SweepColor,
					/*Alpha=*/80,
					/*DepthPriority=*/0,
					/*bSolid=*/true,
					/*Segments=*/12,
					/*Thickness=*/0.0f,
					TEXT("Occlusion Target"));

				if (bViewerIsOutsideCamera)
				{
					Draw.DrawLine(DebugSweepStart, DebugSweepEnd, SweepColor, /*Thickness=*/1.0f, /*DepthPriority=*/0);
				}
			}

			if (bLastFadeNearbyActors)
			{
				const FColor ProximityColor = FComposableCameraViewportDebugColors::OcclusionFadeProximity();
				Draw.DrawSphere(
					LastCameraPosition,
					FMath::Max(LastProximityRadius, 4.f),
					ProximityColor,
					/*Alpha=*/50,
					/*DepthPriority=*/0,
					/*bSolid=*/true,
					/*Segments=*/16,
					/*Thickness=*/0.0f,
					TEXT("Occlusion Proximity"));
			}
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraOcclusionFadeNode, FOcclusionFadeNodeEvaluator)
