// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraOcclusionFadeNode.h"

#include "CollisionQueryParams.h"
#include "ComposableCameraSystemModule.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SkeletalMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "DataAssets/ComposableCameraTargetInfo.h"
#include "Engine/HitResult.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "UObject/GCObject.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	struct FComposableCameraFadeSlotOwner
	{
		TWeakObjectPtr<UComposableCameraOcclusionFadeNode> Node;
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
	 *  Nodes/components stay weak; material references are explicitly GC-traced.
	 *  Registry/owner growth is limited to first acquisition of a component/owner,
	 *  matching the existing first-hit MID allocation. Stable membership does not
	 *  enter this registry. No frame callbacks or per-frame registry buffers. */
	class FComposableCameraFadeMaterialOwnership final : public FGCObject
	{
	public:
		FComposableCameraFadeMaterialOwnership()
		{
			PostGCHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddRaw(
				this, &FComposableCameraFadeMaterialOwnership::PruneInvalidOwners);
		}

		virtual ~FComposableCameraFadeMaterialOwnership() override
		{
			if (PostGCHandle.IsValid())
			{
				FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGCHandle);
				PostGCHandle.Reset();
			}
		}

		static FComposableCameraFadeMaterialOwnership& Get()
		{
			static FComposableCameraFadeMaterialOwnership Instance;
			return Instance;
		}

		void PruneInvalidOwners()
		{
			if (IsGarbageCollecting() || Components.IsEmpty())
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

					const bool bTopOwnerDied = !Slot.Owners.Last().Node.IsValid();
					Slot.Owners.RemoveAll(
						[](const FComposableCameraFadeSlotOwner& Owner)
						{
							return !Owner.Node.IsValid();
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

		UMaterialInterface* Acquire(UComposableCameraOcclusionFadeNode* Node,
			UPrimitiveComponent* Component, int32 SlotIndex, UMaterialInterface* SourceMaterial)
		{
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
				// An external material write starts a new baseline. A new explicit
				// acquisition may fade it. Earlier owners lost their claim and must
				// never be resurrected when the new owner releases; their remaining
				// node-local records will release harmlessly as no-ops.
				Slot.Owners.Reset();
				Slot.OriginalMaterial = CurrentMaterial;
				Slot.InstalledMaterial = nullptr;
				Slot.bOwnsInstalledMaterial = false;
			}

			UMaterialInstanceDynamic* Override = Component->CreateDynamicMaterialInstance(SlotIndex, SourceMaterial);
			if (!Override)
			{
				// A failed MID creation must not leave the source material written
				// by CreateDynamicMaterialInstance or retain an ownerless GC root.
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
			Owner.Node = Node;
			Owner.Material = Override;
			Slot.InstalledMaterial = Override;
			Slot.bOwnsInstalledMaterial = true;
			return Override;
		}

		void Release(UComposableCameraOcclusionFadeNode* Node,
			const TWeakObjectPtr<UPrimitiveComponent>& Component, int32 SlotIndex)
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
			const TWeakObjectPtr<UComposableCameraOcclusionFadeNode> OwnerKey(Node);
			const int32 OwnerIndex = Slot.Owners.IndexOfByPredicate(
				[&OwnerKey](const FComposableCameraFadeSlotOwner& Owner) { return Owner.Node == OwnerKey; });
			if (OwnerIndex == INDEX_NONE)
			{
				return;
			}

			UPrimitiveComponent* Primitive = Component.Get();
			const bool bValidSlot = Primitive && SlotIndex < Primitive->GetNumMaterials();
			if (!bValidSlot || Primitive->GetMaterial(SlotIndex) != Slot.InstalledMaterial)
			{
				// Once another system replaces our material, no surviving owner
				// may write during release. A later acquisition can reclaim it.
				Slot.bOwnsInstalledMaterial = false;
			}

			const bool bWasInstalledOwner = OwnerIndex == Slot.Owners.Num() - 1;
			Slot.Owners.RemoveAt(OwnerIndex, EAllowShrinking::No);
			if (bWasInstalledOwner && Slot.bOwnsInstalledMaterial && !IsGarbageCollecting()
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
				for (FComposableCameraFadeSlotOwnership& Slot : ComponentEntry.Value)
				{
					Collector.AddReferencedObject(Slot.OriginalMaterial);
					Collector.AddReferencedObject(Slot.InstalledMaterial);
					for (FComposableCameraFadeSlotOwner& Owner : Slot.Owners)
					{
						Collector.AddReferencedObject(Owner.Material);
					}
				}
			}
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("ComposableCameraOcclusionMaterialOwnership");
		}

	private:
		TMap<TWeakObjectPtr<UPrimitiveComponent>, TArray<FComposableCameraFadeSlotOwnership>> Components;
		FDelegateHandle PostGCHandle;
	};
}

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	// Per-node opt-in toggle. Gated by master `CCS.Debug.Viewport`.
	static TAutoConsoleVariable<int32> CVarShowOcclusionFadeGizmo(
		TEXT("CCS.Debug.Viewport.OcclusionFade"),
		0,
		TEXT("Show OcclusionFadeNode gizmo: red endpoint sphere at target (always), red sweep line camera-to-target (F8 / SIE only), cyan proximity sphere at camera (always).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}
#endif

void UComposableCameraOcclusionFadeNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	// Clear anything left over from a previous activation. A re-used node
	// UObject could still hold records to destroyed components, and we want
	// every activation to start from a clean slate.
	OnEvaluationStopped();
	// Register the GC referencer during initialization, outside node evaluation.
	(void)FComposableCameraFadeMaterialOwnership::Get();

	// One-shot misconfiguration warning: a node without an OcclusionMaterial
	// silently does nothing at runtime; make the root cause visible to the
	// asset author instead of leaving them chasing "why isn't anything fading".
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

void UComposableCameraOcclusionFadeNode::OnTickNode_Implementation(
	float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// World resolves through UComposableCameraCameraNodeBase::GetWorld(), which
	// checks OwningEvaluator, OwningCamera, and OwningPlayerCameraManager (working
	// both with and without an Actor wrapper or PCM).
	UWorld* World = GetWorld();
	if (!World || !IsValid(OcclusionMaterial))
	{
		OnEvaluationStopped();
		return;
	}
	if (AppliedOcclusionMaterial != OcclusionMaterial)
	{
		OnEvaluationStopped();
		AppliedOcclusionMaterial = OcclusionMaterial;
	}

	// -- This is a position-agnostic node; OutCameraPose is passed through
	// untouched. Read camera position from the upstream pose. --
	const FVector CameraPos = OutCameraPose.Position;
	LastCameraPosition = CameraPos;

	FVector TargetPos = CameraPos;  // fallback if target resolve fails
	const bool bHasTarget = ResolveTargetPoint(TargetPos);
	LastResolvedTargetPoint = TargetPos;

	// -- Gather this frame's desired-to-fade set from both detection paths.
	// DesiredFadedScratch is a member-scoped TSet. Reset on entry clears
	// any leftover from a (defensive: shouldn't happen) prior abnormal
	// exit, then Reserve to the empirical >=6 steady-state size so the
	// internal bucket array sits at full capacity from frame two onward.
	// Reset (NOT Empty) keeps the existing allocation. --
	DesiredFadedScratch.Reset();
	DesiredFadedScratch.Reserve(16);

	// Scenario A: consume last frame's sweep and submit a fresh one.
	if (bFadeOccluders && bHasTarget)
	{
		ConsumePendingSweep(World, DesiredFadedScratch);
		SubmitOcclusionSweep(World, CameraPos, TargetPos);
	}
	else
	{
		// Detection disabled or target missing. Drop any in-flight sweep
		// handle so we don't consume a stale result on the next enabled frame.
		PendingSweepHandle = FTraceHandle{};
	}

	// Scenario B: synchronous overlap at the camera position.
	if (bFadeNearbyActors)
	{
		RunProximityQuery(World, CameraPos, DesiredFadedScratch);
	}

	// -- Delta against AppliedMaterialOverrides: restore (or fade out) components that left
	// the set, then apply (and fade in) components in the set. Iterate backwards
	// because RestoreAndRemoveOverrideAt does a RemoveAtSwap. --
	const bool bUseSmoothScalarFade = !FadeParameterName.IsNone();
	const float SafeDeltaTime = FMath::Max(0.f, DeltaTime);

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
			const float NewAlpha = FMath::Max(0.f, Record.CurrentFadeAlpha - SafeDeltaTime * FMath::Max(0.01f, FadeOutSpeed));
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
				const float NewAlpha = FMath::Min(1.f, Record.CurrentFadeAlpha + SafeDeltaTime * FMath::Max(0.01f, FadeInSpeed));
				if (!FMath::IsNearlyEqual(NewAlpha, Record.CurrentFadeAlpha, 1e-4f))
				{
					Record.CurrentFadeAlpha = NewAlpha;
					WriteFadeScalar(Record, NewAlpha);
				}
			}
		}
	}

	// -- End-of-tick clear. See lifetime contract on DesiredFadedScratch.
	// Raw UPrimitiveComponent* entries must NOT live across a GC sweep;
	// Reset() drops them while keeping the bucket-array allocation hot
	// for the next tick.
	DesiredFadedScratch.Reset();
}

bool UComposableCameraOcclusionFadeNode::ResolveTargetPoint(FVector& OutTargetPoint) const
{
	// Shared target-info resolution keeps bone / offset fallback semantics
	// consistent with other camera nodes. Three cases:
	//   1. Bone mode + valid bone   -> socket location only, no Z offset.
	//   2. Bone mode + invalid bone ->fall back to ActorLocation + Z offset.
	//   3. Actor mode->ActorLocation + Z offset.
	// The struct's Offset is set to ZeroVector and the legacy Z offset is
	// added by THIS call site only when ResolveWorldPoint reports it did
	// NOT use the bone path (OutUsedBone == false). This preserves the
	// original "Z offset applies only on the actor branch" semantic exactly.
	FComposableCameraTargetInfo Info;
	// Explicit `.Get()` makes the TObjectPtr -> AActor* -> TSoftObjectPtr
	// conversion chain unambiguous.
	Info.Actor               = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	Info.bUseBoneAsPivot     = bUseBoneForDetection;
	Info.BoneName            = BoneName;
	Info.Offset              = FVector::ZeroVector;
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
		// Result not ready yet. Single-frame stall. We'll pick it up next
		// tick. Don't invalidate the handle.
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

	// Auto-ignore the PivotActor. The sweep terminates at its location, and
	// if we didn't ignore it, the target itself would light up as the first
	// "occluder" every frame.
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
	// Default to APawn when the class is unset. Matches the common
	// "characters and NPCs" intent without requiring configuration.
	const UClass* EffectiveClass = ProximityActorClass ? *ProximityActorClass : APawn::StaticClass();

	// Member-scoped scratch. Reset (not Empty) keeps the array allocation
	// hot across ticks. OverlapMultiByObjectType appends to OutOverlaps so
	// we must clear before the call. FOverlapResult uses TWeakObjectPtr
	// internally->GC-safe even if entries linger transiently.
	ProximityOverlapsScratch.Reset();
	const FCollisionShape Shape = FCollisionShape::MakeSphere(FMath::Max(ProximityRadius, 0.f));

	// Use an object-type query on ECC_Pawn. That's what Pawn-derived actors
	// register on in stock project settings, and it's the cheapest way to
	// avoid paging in every static prop near the camera. Non-pawn proximity
	// targets are rare; if ever needed, widen the query to an additional
	// channel and filter by class below.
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

	// Mesh-type gates (per-switch).
	const bool bIsSkeletal = Component->IsA<USkeletalMeshComponent>();
	const bool bIsStatic   = Component->IsA<UStaticMeshComponent>();
	if (bIsSkeletal && !bAffectSkeletalMeshes) { return false; }
	if (bIsStatic   && !bAffectStaticMeshes)   { return false; }
	if (!bIsSkeletal && !bIsStatic)
	{
		// Other primitive kinds (instanced, geometry collection) pass through
		// both toggles. There's no separate switch today. If a project wants
		// to gate those, split the switches when the need actually appears.
	}

	// Component-tag filter. Sweep-only, proximity skips it.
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

	// TInlineAllocator<8> stores the first 8 elements inline on the stack.
	// Most pawns carry a handful of mesh components, so the heap is never
	// touched in the common case. AActor::GetComponents<T> accepts an
	// allocator-templated TArray since UE 4.18.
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

	// Skip if this component is already recorded.
	for (const FComposableCameraOcclusionMaterialOverride& Existing : AppliedMaterialOverrides)
	{
		if (Existing.Component.Get() == Component)
		{
			return;
		}
	}

	FComposableCameraOcclusionMaterialOverride Record;
	Record.Component = Component;
	Record.CurrentFadeAlpha = FadeParameterName.IsNone() ? 1.f : 0.f;
	Record.bFadingOut = false;

	const int32 NumSlots = Component->GetNumMaterials();
	Record.OverrideMaterials.Reserve(NumSlots);

	for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
	{
		// Explicit owner identity also covers an OcclusionMaterial that is
		// already a MID: UE returns that shared MID rather than creating one.
		UMaterialInterface* Acquired = FComposableCameraFadeMaterialOwnership::Get().Acquire(
			this, Component, SlotIdx, OcclusionMaterial);
		if (!FadeParameterName.IsNone())
		{
			if (UMaterialInstanceDynamic* MID = Cast<UMaterialInstanceDynamic>(Acquired))
			{
				MID->SetScalarParameterValue(FadeParameterName, 0.f);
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
	for (int32 SlotIdx = 0; SlotIdx < Record.OverrideMaterials.Num(); ++SlotIdx)
	{
		// Release by weak identity even after component destruction. This also
		// drops the registry's strong material references for dead primitives.
		FComposableCameraFadeMaterialOwnership::Get().Release(this, Record.Component, SlotIdx);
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
		Pin.PinName = "PivotActorSource";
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

	// Input: pivot actor (the line-of-sight target and proximity centre).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotActor";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActor", "Pivot Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_PivotActor_Tip",
			"Actor whose location (+ PivotZOffset or BoneName) is the line-of-sight target and the auto-ignored pawn.");
		OutPins.Add(Pin);
	}

	// Input: occlusion material (often driven by a game-logic source).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "OcclusionMaterial";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "OccFade_Material", "Occlusion Material");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Object;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "OccFade_Material_Tip",
			"Material swapped onto each faded primitive's slots. Fade look and timing live in this material's shader.");
		OutPins.Add(Pin);
	}

	// Input: sphere radius for the sweep (often tuned live by gameplay).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "OcclusionSphereRadius";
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

	// Input: proximity radius (commonly gameplay-driven, e.g. zoom level).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "ProximityRadius";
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
}

#if !UE_BUILD_SHIPPING
void UComposableCameraOcclusionFadeNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowOcclusionFadeGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }

	// Sweep visualisation, split into two pieces that gate independently.
	// Same pattern as CollisionPushNode's pivot-sphere + trace-line split:
	//
	//  * Endpoint sphere at the target (on the character's head, if
	//    bUseBoneForDetection). Always drawn. This is the "target sphere"
	//    that answers "where exactly is the protected point?" and reads
	//    fine in both possessed play and F8 since it sits out in the world.
	//  * Line from camera to target: F8 / SIE only. The line axis matches
	//    the view axis in possessed play, projecting to near-zero screen
	//    length; see TechDoc Section 3.20.2 "view-aligned lines".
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

	// Proximity sphere: cyan translucent wireframe centred on the camera.
	// Stays visible in both possessed play and F8. The sphere is a volume
	// around the camera, not a line, so it reads from either viewpoint.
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
