// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTargetInfo.h"

#include "Components/SkeletalMeshComponent.h"
#include "Components/SceneComponent.h"
#include "ComposableCameraSystemModule.h"
#include "Engine/Engine.h"
#include "Engine/EngineTypes.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"

namespace
{
	/**
	 * In-editor PIE remap fallback: when the soft-ref resolves to an editor-
	 * world actor but a PIE session is running, walk world contexts to find a
	 * matching PIE-instance actor by FName + class. UE does NOT auto-fixup
	 * soft-pointer paths stored in UAssets when those paths target Level
	 * actors (only asset references are auto-fixed up by the cooker / PIE
	 * package-name patcher), so the path-rewrite branch in
	 * `ResolvePIEAwareActor` covers PersistentLevel paths and this fallback
	 * scoops up cases the path rewrite can't reach (sublevels, World
	 * Partition runtime cells whose runtime outer differs from the saved
	 * path, Spawnable instances whose names don't match across worlds).
	 *
	 * Returns InActor unchanged when:
	 *   - Not running in editor (cooked / packaged builds. Only one world
	 *     exists, so InActor is already the right one).
	 *   - InActor's world is already PIE / Game / EditorPreview (not the
	 *     persistent editor world that PIE was started from).
	 *   - No active PIE world context exists for the current PIEInstanceID.
	 *
	 * Returns nullptr when InActor belongs to an Editor world and an active
	 * PIE world for PIEInstanceID was searched without finding a live PIE
	 * counterpart (e.g., the PIE actor was destroyed), so an Editor-world
	 * actor is never leaked into PIE.
	 *
	 * Two-pass per PIE world: a fast `StaticFindObjectFast` (excluding
	 * `EInternalObjectFlags::Garbage`) against the `PersistentLevel` outer
	 * first (matches the common case where the editor actor is package-scoped
	 * to the persistent level), then a `TActorIterator` walk if the fast
	 * lookup misses (covers sublevel / streamed actors whose Outer is the
	 * streamed level, not the persistent level). The iterator pass is bounded
	 * by total actor count per PIE world but only fires on the slow path;
	 * cooked / non-editor paths hit none of this and
	 * `RemapToPIECounterpartIfNeeded` is a no-op there.
	 */
	AActor* RemapToPIECounterpartIfNeeded(AActor* InActor)
	{
#if WITH_EDITOR
		const int32 PIEInstanceID = UE::GetPlayInEditorID();
		if (!GIsEditor || PIEInstanceID == INDEX_NONE || !InActor || !GEngine)
		{
			return InActor;
		}
		const UWorld* InWorld = InActor->GetWorld();
		if (!InWorld || InWorld->WorldType != EWorldType::Editor)
		{
			return InActor;
		}

		const FName InActorName = InActor->GetFName();
		UClass* InActorClass = InActor->GetClass();
		bool bSearchedPIEWorld = false;
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if (Ctx.WorldType != EWorldType::PIE || Ctx.PIEInstance != PIEInstanceID)
			{
				continue;
			}
			UWorld* PIEWorld = Ctx.World();
			if (!PIEWorld)
			{
				continue;
			}
			bSearchedPIEWorld = true;

			// Fast path. Same-named live actor of the exact same class outered to the
			// matching PIE world's PersistentLevel, only when the Editor actor itself lives
			// in the Editor PersistentLevel (actor FNames are unique per ULevel only, so a
			// sublevel actor must never be shadowed by an unrelated PersistentLevel actor).
			if (PIEWorld->PersistentLevel && InActor->GetLevel() == InWorld->PersistentLevel)
			{
				if (AActor* PIEActor = Cast<AActor>(StaticFindObjectFastSafe(
					InActorClass,
					PIEWorld->PersistentLevel,
					InActorName,
					/*bExactClass=*/true,
					RF_NoFlags,
					EInternalObjectFlags::Garbage)))
				{
					if (IsValid(PIEActor) && !PIEActor->IsActorBeingDestroyed())
					{
						return PIEActor;
					}
				}
			}

			// Slow path. Sublevel / streamed-level / World Partition runtime
			// cell actors aren't outered to the persistent level; iterate the
			// PIE world to find them. Match on FName + class to keep the same
			// identity contract the fast path uses.
			for (TActorIterator<AActor> It(PIEWorld, InActorClass); It; ++It)
			{
				if (AActor* Candidate = *It)
				{
					if (Candidate->GetFName() == InActorName
						&& Candidate->GetClass() == InActorClass
						&& IsValid(Candidate)
						&& !Candidate->IsActorBeingDestroyed())
					{
						return Candidate;
					}
				}
			}
		}

		if (bSearchedPIEWorld)
		{
			return nullptr;
		}
#endif
		return InActor;
	}

	/**
	 * Resolves a `TSoftObjectPtr<AActor>` to a live `AActor*`, with PIE-aware
	 * remapping. Used by both `ResolveWorldPoint` and `ResolveBasisQuat` so
	 * the two paths share identical resolution semantics.
	 *
	 * Resolution order:
	 *   1. **Path-rewrite (PIE only)**. When a PIE session is running, copy
	 *      the soft path and run UE's `FSoftObjectPath::FixupForPIE`. That
	 *      function rewrites the package portion of the path with the PIE
	 *      instance prefix (`/Game/Map.Map:PersistentLevel.Actor`
	 *      ->`/Game/UEDPIE_0_Map.UEDPIE_0_Map:PersistentLevel.Actor`)
	 *      whenever the path looks like a level subobject reference, then
	 *      `ResolveObject` lands directly on the PIE-duplicated actor. This
	 *      is the standard UE idiom for level-actor soft-refs stored in
	 *      UAssets and handles the PersistentLevel case without walking world
	 *      contexts.
	 *   2. **Direct soft-pointer Get**. Covers cooked / non-PIE paths and
	 *      any path the rewrite couldn't fix (including raw `AActor*`
	 *      assignments that already point at a PIE actor, e.g. the
	 *      `BuildEffectiveShot` override path).
	 *   3. **Walk-PIE-worlds fallback**. `RemapToPIECounterpartIfNeeded` on
	 *      the resolved actor. Catches editor-world actor that the path
	 *      rewrite couldn't redirect (sublevels, WP cells, Spawnables whose
	 *      names match across worlds even though the path doesn't).
	 *
	 * Returns null only when every path produces no live actor. Caller
	 * treats that as "anchor unresolvable" (see `ShotSolver` warning).
	 */
	AActor* ResolvePIEAwareActor(const TSoftObjectPtr<AActor>& Soft)
	{
#if WITH_EDITOR
		const int32 PIEInstanceID = UE::GetPlayInEditorID();
		if (GIsEditor && PIEInstanceID != INDEX_NONE && !Soft.IsNull())
		{
			// In PIE, FSoftObjectPtr::Get() delegates to FSoftObjectPath::ResolveObject(),
			// which already runs FixupForPIE(PIEInstanceID) and rejects Garbage objects via
			// TWeakObjectPtr::Get().
			if (AActor* Resolved = Soft.Get(); IsValid(Resolved) && !Resolved->IsActorBeingDestroyed())
			{
				const UWorld* ActorWorld = Resolved->GetWorld();
				if (ActorWorld && ActorWorld->WorldType == EWorldType::Editor)
				{
					return RemapToPIECounterpartIfNeeded(Resolved);
				}
				const UPackage* Pkg = Resolved->GetOutermost();
				if (!ActorWorld || ActorWorld->WorldType != EWorldType::PIE
					|| !Pkg || Pkg->GetPIEInstanceID() == PIEInstanceID || Pkg->GetPIEInstanceID() == INDEX_NONE)
				{
					return Resolved;
				}
			}

			// Fallback when Soft.Get() returned nullptr during PIE (for example, a sublevel /
			// World Partition / cross-map Editor soft-ref whose FixupForPIE path did not match
			// the active PIE level): resolve the unfixed Editor-world actor in memory and remap
			// it to a live counterpart in the active PIE world. If the PIE actor was destroyed,
			// RemapToPIECounterpartIfNeeded finds no live PIE match and returns nullptr without
			// leaking the Editor-world actor.
			const FSoftObjectPath RawPath = Soft.ToSoftObjectPath();
			if (RawPath.IsValid())
			{
				if (AActor* UnfixedActor = Cast<AActor>(StaticFindObjectSafe(
					AActor::StaticClass(),
					nullptr,
					*RawPath.ToString(),
					/*bExactClass=*/false));
					IsValid(UnfixedActor) && !UnfixedActor->IsActorBeingDestroyed())
				{
					const UWorld* UnfixedWorld = UnfixedActor->GetWorld();
					if (UnfixedWorld && UnfixedWorld->WorldType == EWorldType::Editor)
					{
						return RemapToPIECounterpartIfNeeded(UnfixedActor);
					}
				}
			}
			return nullptr;
		}
#endif
		AActor* Direct = Soft.Get();
		if (!IsValid(Direct) || Direct->IsActorBeingDestroyed())
		{
			return nullptr;
		}
		return RemapToPIECounterpartIfNeeded(Direct);
	}
}

AActor* FComposableCameraTargetInfo::ResolveActor() const
{
	return ResolvePIEAwareActor(Actor);
}

bool FComposableCameraTargetInfo::ResolveWorldPoint(FVector& OutPoint, bool* OutUsedBone) const
{
	FTransform Pivot;
	if (!ResolvePivotTransform(Pivot, OutUsedBone)) return false;
	OutPoint = Pivot.GetLocation() + (bOffsetInLocalSpace ? Pivot.GetRotation().RotateVector(Offset) : Offset);
	return true;
}

bool FComposableCameraTargetInfo::ResolvePivotTransform(FTransform& OutTransform, bool* OutUsedBone) const
{
	if (OutUsedBone)
	{
		*OutUsedBone = false;
	}

	// PIE-aware resolve: tries (1) UE's path-rewrite `FixupForPIE` for
	// PersistentLevel actor refs stored in UAssets, (2) direct soft-ptr Get
	// for cooked / already-correct paths, (3) walk-PIE-worlds fallback for
	// sublevel / WP / Spawnable cases the path rewrite can't reach. Returns
	// null only when no live actor can be resolved on any path. Caller
	// treats that as "anchor unresolvable" so callers can preserve their fallback frame.
	AActor* ResolvedActor = ResolvePIEAwareActor(Actor);
	if (!ResolvedActor)
	{
		return false;
	}

	FVector PivotBase;
	FQuat   PivotFrameRot;
	USceneComponent* SelectedComponent = nullptr;
	if (!ComponentName.IsNone())
	{
		for (UActorComponent* Component : ResolvedActor->GetComponents())
			if (Component && Component->GetFName() == ComponentName)
				{ SelectedComponent = Cast<USceneComponent>(Component); break; }
		if (!SelectedComponent) return false;
	}

	if (bUseBoneAsPivot && !BoneName.IsNone())
	{
		if (SelectedComponent)
		{
			if (USkeletalMeshComponent* Skel = Cast<USkeletalMeshComponent>(SelectedComponent);
				Skel && Skel->DoesSocketExist(BoneName))
			{
				const FTransform SocketXform = Skel->GetSocketTransform(BoneName, RTS_World);
				OutTransform = FTransform(SocketXform.GetRotation(), SocketXform.GetLocation());
				if (OutUsedBone)
				{
					*OutUsedBone = true;
				}
				return true;
			}
		}
		else
		{
			for (UActorComponent* Component : ResolvedActor->GetComponents())
			{
				USkeletalMeshComponent* Skel = Cast<USkeletalMeshComponent>(Component);
				if (Skel && Skel->DoesSocketExist(BoneName))
				{
					const FTransform SocketXform = Skel->GetSocketTransform(BoneName, RTS_World);
					OutTransform = FTransform(SocketXform.GetRotation(), SocketXform.GetLocation());
					if (OutUsedBone)
					{
						*OutUsedBone = true;
					}
					return true;
				}
			}
		}
		// Bone not resolvable. Fall through to the actor/component path. OutUsedBone
		// stays false so callers can apply legacy fallback offsets.
	}

	PivotBase = SelectedComponent ? SelectedComponent->GetComponentLocation() : ResolvedActor->GetActorLocation();
	PivotFrameRot = SelectedComponent ? SelectedComponent->GetComponentQuat() : ResolvedActor->GetActorQuat();

	OutTransform = FTransform(PivotFrameRot, PivotBase);
	return true;
}

bool FComposableCameraTargetInfo::ResolveBasisQuat(FQuat& OutQuat) const
{
	// Same PIE-aware resolve as ResolveWorldPoint. Without this, basis would
	// come from the editor-world actor's authored quat instead of the live
	// PIE instance, identical bug to the pre-remap pivot resolution path.
	AActor* ResolvedActor = ResolvePIEAwareActor(Actor);
	if (!ResolvedActor)
	{
		return false;
	}
	if (!ComponentName.IsNone())
	{
		for (UActorComponent* Component : ResolvedActor->GetComponents())
		{
			if (Component && Component->GetFName() == ComponentName)
			{
				if (USceneComponent* SceneComponent = Cast<USceneComponent>(Component))
					{ OutQuat = SceneComponent->GetComponentQuat(); return true; }
				break;
			}
		}
		return false;
	}

	if (bUseSkeletalMeshForwardAsBasis)
	{
		// First SkelMeshComponent wins. Same component-selection convention
		// as the bone path in ResolveWorldPoint. For ACharacter this is
		// always the `Mesh` property (the conventional main mesh) because
		// it's added first; multi-mesh actors with a non-default ordering
		// can use bUseBoneAsPivot + BoneName for finer control on the pivot
		// side, but for basis we just take the first mesh.
		if (USkeletalMeshComponent* SkelMesh =
				ResolvedActor->FindComponentByClass<USkeletalMeshComponent>())
		{
			OutQuat = SkelMesh->GetComponentQuat();
			return true;
		}
		// Silent fallback to actor quat -`bUseSkeletalMeshForwardAsBasis`
		// asks for the visual-mesh quat; when no SkelMesh exists, actor
		// quat is the natural degraded answer (mathematically equivalent
		// to authoring the flag off). This is intentional graceful
		// degradation, not a designer error: any non-Character actor
		// without a SkelMesh trivially hits this path. Warning here would
		// be noise. Designer-facing warning lives instead in
		// `ResolvePlacementBasis` for the Actor-null case (the path that
		// actually defeats the InheritFromActor intent. World identity
		// instead of any actor-derived quat).
	}

	OutQuat = ResolvedActor->GetActorQuat();
	return true;
}
