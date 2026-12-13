// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "UObject/Object.h"
#include "ComposableCameraContextStack.generated.h"

class UComposableCameraDirector;
class UComposableCameraInstance;
class UComposableCameraTransitionBase;
class UComposableCameraTransitionDataAsset;
class FComposableCameraTransitionEvaluator;
class AComposableCameraPlayerCameraManager;
struct FComposableCameraEvaluationTreeNode;

/**
 * A single entry in the camera context stack.
 * Each context owns its own Director (and thus its own EvaluationTree),
 * representing an independent camera "mode" (e.g., gameplay, level sequence, UI).
 */
USTRUCT()
struct FComposableCameraContextEntry
{
	GENERATED_BODY()

	/** The Director that manages cameras and transitions within this context. */
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraDirector> Director { nullptr };

	/** Configured context name, or a collision-free internal temporary name. */
	FName ContextName;

	/** True for the foundational context created first on the stack. Never poppable. */
	bool bIsBase { false };

	/** Non-owning retirement observation; active snapshots own the actual tree. */
	TWeakPtr<FComposableCameraEvaluationTreeNode> RetiredRoot;
};

/**
 * Camera context stack. The macro-level orchestrator.
 *
 * Manages a LIFO stack of camera evaluation contexts, each owning its own Director and EvaluationTree.
 * This is the first tier in the two-tier camera architecture:
 *   - Tier 1 (this): Context stack for switching between camera "modes" (gameplay, UI, cinematic).
 *   - Tier 2: Evaluation tree within each context for transitions between cameras of the same mode.
 *
 * Normal Contexts are identified by configured FNames. Scoped systems may
 * push collision-free internal temporary Contexts and must pop what they own.
 * The stack is strict LIFO: new contexts push on top, popping removes from top (or by name).
 *
 * Auto-pop: when the active context's running camera is transient and finishes,
 * the context is automatically popped. The camera itself drives lifecycle, not the context.
 *
 * Inter-context transitions use a reference leaf node in the evaluation tree:
 * the new context's tree gets a reference leaf that evaluates the previous context's Director live,
 * enabling smooth blending between contexts.
 *
 * Popped directors release their tree ownership. Captured subtrees retain camera lifetimes;
 * pending entries only observe those roots until the final snapshot is released.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraContextStack : public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraContextStack(const FObjectInitializer& ObjectInitializer);

	/**
	 * Ensure a context with the given name exists on the stack.
	 * If already present, returns its Director.
	 * If not, pushes a new context on top (LIFO) and returns its Director.
	 *
	 * @param PlayerCameraManager The owning player camera manager.
	 * @param ContextName The name identifying which context to ensure (must be in project settings).
	 * @return The Director for the context. Returns nullptr if the name is not registered.
	 */
	UComposableCameraDirector* EnsureContext(AComposableCameraPlayerCameraManager* PlayerCameraManager, FName ContextName);

	/**
	 * Push a caller-owned temporary context above the current stack.
	 *
	 * Unlike EnsureContext, the generated name is internal and does not need to
	 * appear in project settings. The caller must later pop the returned name.
	 * This is intended for reversible, scoped overrides that must not replace a
	 * camera inside a gameplay-owned context.
	 *
	 * A base context must already exist so popping can restore it. NAME_None is
	 * returned when no restorable context exists. DebugNameHint is sanitized and
	 * preserved in the generated name before a collision-free serial suffix.
	 */
	FName PushTemporaryContext(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		FName DebugNameHint = NAME_None,
		FName InsertBelowContextName = NAME_None);

	/**
	 * Pop a specific context by name.
	 * If the context is the active (top) context and a transition is available, the pop is animated:
	 * the previous context resumes with a transition from the popped context's Director.
	 * If the context is not the active one, it is removed immediately.
	 * Cannot pop the base (bottom) context if it is the last one remaining.
	 *
	 * @param ContextName The name of the context to pop.
	 * @param PlayerCameraManager The owning player camera manager (needed for camera creation during transition).
	 * @param TransitionOverride Optional transition data asset. If nullptr, falls back to the resume camera's EnterTransition.
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	void PopContext(
		FName ContextName,
		AComposableCameraPlayerCameraManager* PlayerCameraManager = nullptr,
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	void PopContextWithTransitionInstance(
		FName ContextName,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	void PopContextWithTransitionEvaluator(
		FName ContextName,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	/**
	 * Pop the active (top) context. Used by TerminateCurrentCamera.
	 * Cannot pop the base context if it is the last one remaining.
	 *
	 * @param PlayerCameraManager The owning player camera manager.
	 * @param TransitionOverride Optional transition data asset override.
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	void PopActiveContext(
		AComposableCameraPlayerCameraManager* PlayerCameraManager = nullptr,
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	/** Get the number of contexts on the stack. */
	int32 GetStackDepth() const { return Entries.Num(); }

	/** Get the active (top) context's Director. Returns nullptr if the stack is empty. */
	UComposableCameraDirector* GetActiveDirector() const;

	/** Get the Director for a specific context by name. Returns nullptr if not on the stack. */
	UComposableCameraDirector* GetDirectorForContext(FName ContextName) const;

	/** Resolve a specific director even when its context is below a modal. */
	FName GetContextNameForDirector(const UComposableCameraDirector* Director) const;

	/** Get the active context's running camera. Returns nullptr if the stack is empty. */
	UComposableCameraInstance* GetRunningCamera() const;

	/** Get the active context's name. Returns NAME_None if the stack is empty. */
	FName GetActiveContextName() const;

	/** True when the base context is currently at the top of the stack. */
	bool IsBaseContextActive() const { return Entries.Num() == 1 || (Entries.Num() > 0 && Entries.Last().bIsBase); }

	/** Return the base context's name, or NAME_None if the stack is empty. */
	FName GetBaseContextName() const
	{
		for (const FComposableCameraContextEntry& Entry : Entries)
		{
			if (Entry.bIsBase)
			{
				return Entry.ContextName;
			}
		}
		return Entries.Num() > 0 ? Entries[0].ContextName : NAME_None;
	}

	/**
	 * Find the lowest non-base context currently above all contexts in OwnedContexts
	 * whose ContextName is NOT in OwnedContexts (e.g. an active Cutscene or external gameplay override).
	 * Returns NAME_None when no external non-base context sits above OwnedContexts.
	 */
	FName FindLowestExternalContextAbove(TConstArrayView<FName> OwnedContexts) const;

	/**
	 * Evaluate the active context for this frame.
	 * Only the top context is ticked (unless a lower context is referenced by a reference leaf
	 * in the active context's tree, in which case it ticks through the reference).
	 * If the active context's running camera is transient and finished, auto-pops the context.
	 *
	 * @return The final camera pose for this frame.
	 */
	[[nodiscard]] FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);

	/**
	 * Remove non-top transient contexts after inter-context activation.
	 * Their directors release owned trees immediately; any captured subtree
	 * keeps its cameras alive until the final reference path is released.
	 */
	void DemoteNonTopTransientContextsToPending();

	/** Build a structured snapshot of the stack + each director's tree. The
	 *  snapshot is the single source of truth for every debug consumer: the
	 *  in-viewport 2D panel, the `showdebug camera` HUD, and any future dump
	 *  command all format their text by walking this snapshot through
	 *  `ComposableCameraDebug::AppendTreeNodeLine`. Contexts are emitted
	 *  top->base (index 0 of OutSnapshot.Contexts = active/top) followed by
	 *  all PendingDestroyEntries flagged bIsPendingDestroy = true. */
	void BuildDebugSnapshot(FComposableCameraContextStackSnapshot& OutSnapshot) const;

	// UObject interface.
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

private:
	/** Stack entries in LIFO order (index 0 = base, Last() = active/top). */
	UPROPERTY(Transient)
	TArray<FComposableCameraContextEntry> Entries;

	/** Popped contexts retain patch ownership until their last snapshot is released,
	 * including snapshots whose original root has been replaced by pruning. */
	UPROPERTY(Transient)
	TArray<FComposableCameraContextEntry> PendingDestroyEntries;

	/** Release one exact Director instance; names never identify deferred cleanup. */
	void RetireContext(FComposableCameraContextEntry Entry);
	void PruneRetiredContexts();

	/** Find the index of a context by name. Returns INDEX_NONE if not found. */
	int32 FindContextIndex(FName ContextName) const;

	/** Includes active and pending-destroy entries. */
	bool IsContextNameInUse(FName ContextName) const;

	/** Monotonic suffix for collision-free internal temporary context names. */
	uint64 NextTemporaryContextSerial = 0;

	/**
	 * Internal: execute a pop of the active context with optional transition.
	 * Handles the transition setup, pending destruction, and cleanup.
	 */
	void PopActiveContextInternal(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTransitionDataAsset* TransitionOverride,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams(),
		UComposableCameraTransitionBase* DirectTransitionInstance = nullptr,
		TSharedPtr<FComposableCameraTransitionEvaluator> DirectTransitionEvaluator = nullptr);
};
