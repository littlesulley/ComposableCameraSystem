// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "ComposableCameraModifierManager.h"
#include "Camera/PlayerCameraManager.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Events/ComposableCameraEvents.h"
// Always included -`GetPoseHistory` is part of the public surface even
// in shipping builds (returns an empty array there). Keeps the Panel
// cpp linkable without per-configuration #ifs around every call site.
#include "Debug/ComposableCameraPoseHistoryData.h"
#include "Debug/ComposableCameraTrace.h"
#include "ComposableCameraPlayerCameraManager.generated.h"

class UComposableCameraActionBase;
class UComposableCameraTransitionDataAsset;
class UComposableCameraTransitionTableDataAsset;
class UComposableCameraTypeAsset;
class UComposableCameraNodeModifierDataAsset;
class UComposableCameraModifierManager;
class UComposableCameraDirector;
class UComposableCameraContextStack;
class UComposableCameraPatchManager;
class UComposableCameraActionTypeAsset;
class UComposableCameraInstance;
struct FComposableCameraEvaluator;
struct FDisplayDebugManager;
	
UCLASS(ClassGroup = ComposableCameraSystem, NotPlaceable)
class COMPOSABLECAMERASYSTEM_API AComposableCameraPlayerCameraManager
	: public APlayerCameraManager
{
	GENERATED_BODY()

public:
	AComposableCameraPlayerCameraManager(const FObjectInitializer& ObjectInitializer);

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void InitializeFor(APlayerController* PlayerController) override;

	/** Fired after the camera update that installs a blend. Cuts do not start a blend. */
	UPROPERTY(BlueprintAssignable, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionStarted;

	UPROPERTY(BlueprintAssignable, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionCompleted;

	/** An unfinished blend lost its last path, or its source became unavailable. */
	UPROPERTY(BlueprintAssignable, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionInterrupted;

	void RegisterEvaluatorForEvaluation(const TWeakPtr<FComposableCameraEvaluator>& Evaluator);
	virtual void SetViewTarget(AActor* NewViewTarget, FViewTargetTransitionParams TransitionParams = FViewTargetTransitionParams()) override;
	void SetExplicitViewTargetDirector(UComposableCameraDirector* InDirector);
	void ClearExplicitViewTargetDirector(UComposableCameraDirector* InDirector);
	void PushSuppressImplicitViewTargetActivation();
	void PopSuppressImplicitViewTargetActivation();
	virtual void ProcessViewRotation(float DeltaTime, FRotator& OutViewRotation, FRotator& OutDeltaRot) override;
	virtual void DisplayDebug(class UCanvas* Canvas, const class FDebugDisplayInfo& DebugDisplay, float& YL, float& YPos) override;

	UComposableCameraInstance* ActivateNewCamera(
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		UComposableCameraTransitionDataAsset* Transition,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent,
		FName ContextName = NAME_None);

	UComposableCameraInstance* ActivateNewCamera(
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent,
		FName ContextName = NAME_None);

	UComposableCameraInstance* ActivateNewCameraFromTypeAsset(
		UComposableCameraTypeAsset* CameraTypeAsset,
		UComposableCameraTransitionDataAsset* TransitionOverride,
		const FComposableCameraActivateParams& ActivationParams,
		const FComposableCameraParameterBlock& Parameters,
		FName ContextName = NAME_None);

	UComposableCameraInstance* ActivateNewCameraFromTypeAssetInTemporaryContext(
		UComposableCameraTypeAsset* CameraTypeAsset,
		UComposableCameraTransitionDataAsset* TransitionOverride,
		const FComposableCameraActivateParams& ActivationParams,
		const FComposableCameraParameterBlock& Parameters,
		FName DebugNameHint,
		FName& OutTemporaryContextName,
		FName InsertBelowContextName = NAME_None);

	UComposableCameraInstance* ReactivateCurrentCamera(UComposableCameraTransitionBase* Transition);

	// ~~~~ Modifiers.
	const TSet<TObjectPtr<UComposableCameraActionBase>>& GetCameraActions();
	void AddModifier(UComposableCameraNodeModifierDataAsset* ModifierAsset);
	void RemoveModifier(UComposableCameraNodeModifierDataAsset* ModifierAsset);
	/**
	 * Applies a source-owned modifier-set replacement.
	 *
	 * Set bReactivateCurrentCamera false when a new Camera Type activation will
	 * immediately follow. The new camera construction path resolves and applies
	 * the updated Modifier set, avoiding an unnecessary intermediate activation.
	 */
	void ReplaceModifiers(
		TConstArrayView<UComposableCameraNodeModifierDataAsset*> ModifierAssetsToRemove,
		TConstArrayView<UComposableCameraNodeModifierDataAsset*> ModifierAssetsToAdd,
		bool bReactivateCurrentCamera = true);
	/** Recompute ModifierManager selection without rebuilding or mutating the running camera. */
	void RefreshEffectiveModifierSelection();
	void ApplyModifiers(
		UComposableCameraInstance* Camera,
		bool bRefreshModifierData = false,
		bool bApplyNodeTemplateModifiers = true,
		bool bApplyLegacyBlueprintModifiers = true);
	/** Last modifier-selection decision for this exact running camera; debug only. */
	FString GetRunningCameraModifierDecision() const;

	// Called when modifier is added or removed. When this happens, the modifier data will be refreshed and the current running camera may be re-activated.
	void OnModifierChanged();
	// ~~~~ 
	
	// ~~~~ Actions.
	UComposableCameraActionBase* AddCameraAction(TSubclassOf<UComposableCameraActionBase> ActionClass, bool bOnlyForCurrentCamera);
	UComposableCameraActionBase* AddCameraActionFromAsset(
		UComposableCameraActionTypeAsset* ActionAsset,
		const FComposableCameraParameterBlock& Parameters,
		bool bOnlyForCurrentCamera);
	UComposableCameraActionBase* FindCameraAction(TSubclassOf<UComposableCameraActionBase> ActionClass);
	/** Public API: fully remove an action. Unbind from RunningCamera AND drop
	 *  it from the `CameraActions` TSet so neither `FindCameraAction` returns
	 *  it nor `BindCameraActionsForNewCamera` re-binds it onto the next camera.
	 *  Previously this only unbound from RunningCamera, leaving the action
	 *  strongly referenced by the PCM's TSet. External callers that expected
	 *  "remove" semantics ended up with the action zombie-bound to every
	 *  subsequent camera switch. */
	void RemoveCameraAction(UComposableCameraActionBase* Action);
	void ExpireCameraAction(TSubclassOf<UComposableCameraActionBase> ActionClass);
	void BindCameraActionsForNewCamera(UComposableCameraInstance* Camera);
	// ~~~~

	// ~~~~ Context Stack.
	/**
	 * Pop a specific camera context by name.
	 * If this is the active context, the previous context resumes with an optional transition.
	 * Cannot pop the base context if it is the last one remaining.
	 *
	 * @param ContextName The name identifying which context to pop.
	 * @param TransitionOverride Optional transition. If nullptr, falls back to the resume camera's DefaultTransition.
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Context")
	void PopCameraContext(
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	/**
	 * Terminate the current camera context. Pops the active (top) context off the stack.
	 * The previous context resumes with an optional transition. Cannot pop the base context.
	 * This is the explicit way to end a context. Transient cameras trigger this automatically.
	 *
	 * @param TransitionOverride Optional transition. If nullptr, falls back to the resume camera's DefaultTransition.
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Context")
	void TerminateCurrentCamera(
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		const FComposableCameraActivateParams& ActivationParams = FComposableCameraActivateParams());

	/** Get the number of contexts on the stack. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Context")
	int32 GetContextStackDepth() const;

	/** Get the name of the currently active (top) context. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Context")
	FName GetActiveContextName() const;
	// ~~~~
	
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	UComposableCameraInstance* GetRunningCamera() const
	{
		return RunningCamera;
	}

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	FComposableCameraPose GetCurrentCameraPose() const
	{
		return CurrentCameraPose;
	}

	/** Read-only access to the Tier-1 context stack. Intended for debug
	 *  tooling (FComposableCameraDebugPanel, editor inspectors, tests).
	 *  Gameplay code should go through the PCM's ActivateCamera / Pop*
	 *  methods. Do not mutate the stack through this pointer. */
	const UComposableCameraContextStack* GetContextStack() const { return ContextStack; }

	/** Push a unique transient camera context above the current active context and return its generated FName (NAME_None on failure). */
	FName PushTemporaryCameraContext(FName DebugNameHint = TEXT("Temporary"));

	/** Read-only access to the modifier manager. Intended for debug tooling
	 *  (FComposableCameraDebugPanel's Modifier region). Gameplay code
	 *  should go through `AddModifier` / `RemoveModifier` on the PCM,
	 *  which also triggers reactivation on change. */
	const UComposableCameraModifierManager* GetModifierManager() const { return ModifierManager; }

	/** Global PCM-level PatchManager applied after ContextStack evaluation across all contexts. */
	UComposableCameraPatchManager* GetGlobalPatchManager() const { return GlobalPatchManager; }

#if !UE_BUILD_SHIPPING
	/** Replace the output with active context, global and same-world Sequencer patches, in that order. */
	void BuildActivePatchDebugSnapshot(TArray<struct FComposableCameraPatchSnapshot>& OutPatches) const;
#endif

	/**
	 * Copy the per-frame pose history ring into `OutHistory`, oldest entry
	 * first. The PCM captures one entry per `DoUpdateCamera` tick after
	 * the current-frame pose is finalized; capacity caps at
	 * `PoseHistoryCapacity` frames (~2 s at 60 fps).
	 *
	 * Debug-only consumer: the Pose History panel reads this every frame
	 * to render sparklines and hover tooltips. Not exposed to Blueprint - gameplay code should not depend on it.
	 *
	 * In shipping builds this is a no-op returning an empty array (the
	 * ring itself is `#if !UE_BUILD_SHIPPING`). The signature is kept in
	 * all configurations so panel code can call it unconditionally
	 * without per-config `#if` guards at every call site.
	 */
	void GetPoseHistory(TArray<FComposableCameraPoseHistoryEntry>& OutHistory) const;

	/** Fixed ring-buffer capacity. 120 frames <=2 seconds at 60 fps, which
	 *  is enough to catch the "what happened half a second ago?" class of
	 *  debug questions without blowing memory. Per-entry footprint is
	 *  ~48 bytes so total is ~6 KB per PCM. */
	static constexpr int32 PoseHistoryCapacity = 120;

protected:
	void PopulateCameraViewFromCameraPose(const FComposableCameraPose& OutPose, FMinimalViewInfo& OutDesiredView) const;
	virtual void DoUpdateCamera(float DeltaTime) override;

private:
	friend struct FComposableCameraTransitionEventToken;
	void DispatchCameraEvents();

	// Reserve a terminal record at installation, even for transitions that outlive this update.
	int32 OpenTransitionCount = 0;
	int64 NextTransitionId = 0;
	bool bInsideCameraUpdate = false;
	bool bCameraEventsClosed = false;

	TArray<FComposableCameraQueuedEvent> QueuedCameraEvents;

	/** Safe accessor for the current active director.
	 *  Returns nullptr if `ContextStack` itself is null (subobject creation
	 *  failed, post-teardown reentry, etc.) so callers can branch on the
	 *  result without paying for a manual `ContextStack ? ... : nullptr`
	 *  expression at every site. Public-edge call sites that need a guaranteed
	 *  non-null director should use `ResolveActiveDirectorOrFallback` instead. */
	UComposableCameraDirector* GetActiveDirectorSafe() const;

	/** Resolve a non-null director by:
	 *    1. Trying the current active director (via `GetActiveDirectorSafe`)
	 *    2. Falling back to ensuring the project-settings base context
	 *  Returns nullptr only if both paths fail (no stack, no configured
	 *  context names). The single shared implementation prevents the
	 *  "n public APIs, nin of them remembered to fall back" drift pattern
	 *  that recurs whenever a new public entry-point is added. `Caller` is
	 *  used purely to attribute the failure log. Pass a literal string. */
	UComposableCameraDirector* ResolveActiveDirectorOrFallback(const TCHAR* Caller);

	/** Unbind an action's delegates / node hooks from the running camera, but
	 *  do NOT touch the `CameraActions` TSet. Used by `UpdateActions`'s
	 *  iterate-then-remove pattern (mutating the TSet during iteration is
	 *  unsafe; the scratch + post-loop `Remove` handles the membership side).
	 *  External callers wanting "remove and forget" should call the public
	 *  `RemoveCameraAction`, which composes this helper with the TSet drop. */
	void UnbindCameraActionFromCamera(UComposableCameraActionBase* Action);

	/** Mirror of `UnbindCameraActionFromCamera`. The bind side of the
	 *  per-Action delegate / node-hook setup. Pulled out of the public
	 *  `AddCameraAction` body so the post-loop sweep in `UpdateActions`
	 *  can finish the deferred-add path without duplicating the dispatch
	 *  switch. No-op if Action or RunningCamera is null. */
	void BindCameraActionToRunningCamera(UComposableCameraActionBase* Action);
	UComposableCameraActionBase* RegisterCameraActionInstance(
		UComposableCameraActionBase* Action, bool bOnlyForCurrentCamera);

	// Update camera actions.
	void UpdateActions(float DeltaTime);

	// Build debug string for modifiers.
	void BuildModifierDebugString(FDisplayDebugManager& DisplayDebugManager);

#if UE_COMPOSABLE_CAMERA_TRACE
	void TraceCCSEvaluationFrame(
		const FComposableCameraPose& Pose,
		EComposableCameraTraceProjectionStatus ProjectionStatus,
		uint64 FrameCycle);

	void TraceActiveCameraFrame(
		const FMinimalViewInfo& RenderedView,
		EComposableCameraTraceSourceKind SourceKind,
		uint64 FrameCycle);
#endif

public:
	/**
	 * Resolve which transition to use when switching from one type-asset camera
	 * to another. Implements the five-tier resolution chain:
	 *
	 *   1. CallerOverride             (returned directly if non-null)
	 *   2. Transition table lookup    (exact A->A pair from project settings)
	 *   3. Source's ExitTransition    (SourceTypeAsset field -"always leave this way")
	 *   4. Target's EnterTransition   (TargetTypeAsset field -"always enter this way")
	 *   5. nullptr                    (hard cut)
	 *
	 * The table (tier 2) performs exact-match only. No wildcards. Per-camera
	 * ExitTransition and EnterTransition (tiers 3/4) serve as the per-camera
	 * fallbacks when no explicit pair is defined in the table.
	 *
	 * @param SourceTypeAsset  The type asset of the currently-running camera (may be nullptr).
	 * @param TargetTypeAsset  The type asset being activated (may be nullptr).
	 * @param CallerOverride   Explicit caller transition. If non-null, wins unconditionally.
	 * @return The resolved transition instance (owned by the type asset or table entry),
	 *         or nullptr for a hard cut. Caller must DuplicateObject before mutating.
	 */
	UComposableCameraTransitionBase* ResolveTransition(
		const UComposableCameraTypeAsset* SourceTypeAsset,
		const UComposableCameraTypeAsset* TargetTypeAsset,
		UComposableCameraTransitionDataAsset* CallerOverride) const;

private:
	/** Preloaded before PCM initialization callbacks; strong for this PCM's lifetime. */
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraTransitionTableDataAsset> LoadedTransitionTable;

	TArray<TWeakPtr<FComposableCameraEvaluator>> RegisteredEvaluators;
	void ReconcileCameraEvaluation();

public:
	// ~~~~ Implicit Camera Activation (SetViewTarget bridge).
	//
	// When external code calls SetViewTarget (engine CameraCut handler, Possess,
	// SetViewTargetWithBlend, etc.) on an actor with a UCameraComponent, the PCM
	// automatically creates a transient proxy camera wrapping that actor and
	// activates it in the current context's director with a CCS transition
	// converted from FViewTargetTransitionParams. This is "implicit activation"
	// as opposed to the explicit ActivateCamera / ActivateNewCameraFromTypeAsset path.
	// ~~~~

	// Whether to sync current camera rotation to ControlRotation.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Manager")
	bool bSyncToControlRotation { true };

	/** When true, ControlRotation sync only runs while the base Gameplay context is active (skipping cutscenes / UI overlays). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Manager", meta = (EditCondition = "bSyncToControlRotation"))
	bool bSyncControlRotationOnlyInBaseContext { false };

	/** When true, Roll is zeroed when syncing camera rotation back to PlayerController::ControlRotation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Manager", meta = (EditCondition = "bSyncToControlRotation"))
	bool bStripRollWhenSyncingControlRotation { true };

	// The currently active context name (debug, read-only).
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Camera Manager")
	FName CurrentContext;

	// Current running camera instance.
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Camera Manager")
	TObjectPtr<UComposableCameraInstance> RunningCamera;

	// Current camera pose. 
	UPROPERTY(Transient, VisibleAnywhere, BlueprintReadOnly, Category = "Camera Manager")
	FComposableCameraPose CurrentCameraPose;

	// Current camera actions.
	UPROPERTY(Transient, VisibleAnywhere, BlueprintReadOnly, Category = "Camera Manager")
	TSet<TObjectPtr<UComposableCameraActionBase>> CameraActions;

	/** Per-frame scratch buffer for `UpdateActions`: collects pointers of
	 *  expired/null actions during the iteration so the actual `Remove`s
	 *  happen in a second pass. TSet mutation during iteration is
	 *  not). Member-scoped so the TArray's heap allocation amortizes
	 *  across frames; `Reset()` keeps capacity. Earlier code constructed
	 *  a fresh `TSet<UObject*>` every tick. TSet allocates a node per
	 *  insert and may rehash, so even an empty set paid one heap alloc
	 *  per frame and a populated set paid more. Move to a `TArray` of
	 *  raw pointers since (a) we never look up by key, (b) actions can't
	 *  appear twice in the source set so dedup-via-set buys nothing.
	 *
	 *  **Lifetime contract**: this scratch is intentionally NOT UPROPERTY
	 *  and NOT TWeakObjectPtr. It must therefore be EMPTY whenever
	 *  control is outside `UpdateActions` -`Reset()` runs both at the
	 *  start AND at the end of the function so a GC sweep between frames
	 *  cannot encounter stale raw `UObject*` entries here. Do not add
	 *  any code path that leaves entries live across the function
	 *  boundary; if a future use case requires that, switch the storage
	 *  to `TArray<TWeakObjectPtr<UComposableCameraActionBase>>`. */
	TArray<UComposableCameraActionBase*> CameraActionsRemovalScratch;

	/** Re-entrancy companion to `CameraActionsRemovalScratch`. When
	 *  `bIsUpdatingActions` is set, `AddCameraAction` queues newly-
	 *  constructed actions here instead of mutating `CameraActions`
	 *  immediately; the post-loop sweep (after the removals sweep) drains
	 *  this list, adding to `CameraActions` AND binding to RunningCamera in
	 *  one shot. This also protects future re-entrant additions during
	 *  `UpdateActions` from invalidating its `CameraActions` iterator.
	 *  The newly-added Action takes
	 *  effect on the NEXT frame's UpdateActions tick (it does not
	 *  retroactively join the iteration that spawned it).
	 *
	 *  This list IS `UPROPERTY(Transient)` because. Unlike
	 *  `CameraActionsRemovalScratch` whose entries are still members of
	 *  the GC-visible `CameraActions` TSet for the duration of the
	 *  function. Pending-add entries are freshly `NewObject`ed and have
	 *  NOT been registered into any reflected container yet. A GC pass
	 *  triggered during a future re-entrant action update would reclaim
	 *  the half-constructed Action and the
	 *  post-loop drain would then read a dangling pointer. The
	 *  TObjectPtr inside a UPROPERTY array makes the Action root-
	 *  reachable for the whole gap, closing that window without
	 *  introducing any per-frame allocation cost (the array's storage
	 *  amortises across activations the same way the raw form did). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UComposableCameraActionBase>> CameraActionsPendingAddScratch;

	/** Pre-BeginPlay construct delegate per camera instance, replayed only when THAT instance is
	 *  reactivated (ReactivateCurrentCamera). A PCM-global "last delegate" was replayed onto
	 *  whatever camera happened to be running after a context pop (camera hijack). Dynamic
	 *  delegates hold weak object refs, so no GC reporting is required. Dead keys pruned on write. */
	TMap<TWeakObjectPtr<UComposableCameraInstance>, FOnCameraFinishConstructed, FDefaultSetAllocator,
		TWeakObjectPtrMapKeyFuncs<TWeakObjectPtr<UComposableCameraInstance>, FOnCameraFinishConstructed>> PreBeginplayEventsByCamera;

	void SetCameraPreBeginplayEvent(UComposableCameraInstance* Camera, const FOnCameraFinishConstructed& Event);

private:
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraContextStack> ContextStack;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraModifierManager> ModifierManager;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraPatchManager> GlobalPatchManager;

	FString LastModifierDecision;
	TWeakObjectPtr<UComposableCameraInstance> LastModifierDecisionCamera;

	UPROPERTY(Transient)
	FMinimalViewInfo LastDesiredView;

	bool bHasLastDesiredView { false };
	mutable bool bLastDesiredViewHadPostProcess { true };

	// --- Implicit Camera Activation State --------------------------------
	/** Guard against re-entrant SetViewTarget calls during implicit activation.
	 *  When the PCM calls ActivateNewCamera internally, the Director may call
	 *  Super::SetViewTarget as part of its bookkeeping. The guard prevents
	 *  that from recursing back into implicit activation. */
	bool bIsImplicitlyActivating { false };
	int32 ImplicitViewTargetSuppressionCount { 0 };

	UFUNCTION()
	void ConstructImplicitViewTargetCamera(UComposableCameraInstance* Camera);

	/** Temporary context owned by standalone SetViewTarget(CameraActor) so switching back to a Pawn cleanly pops and resumes gameplay. */
	FName ImplicitViewTargetContextName;
	TWeakObjectPtr<AActor> PendingImplicitViewTarget;
	TWeakObjectPtr<UComposableCameraDirector> ExplicitViewTargetDirector;

	/** True only inside `UpdateActions`'s range-for over `CameraActions`. The
	 *  public `RemoveCameraAction` checks this. When set, it performs the
	 *  unbind half + queues the action into `CameraActionsRemovalScratch`
	 *  instead of mutating the TSet directly. UpdateActions then does a
	 *  single post-loop sweep that drains the scratch with `Remove`. Without
	 *  this gate, a re-entrant `PCM->RemoveCameraAction` call would mutate
	 *  the very TSet the caller
	 *  is iterating, invalidating the range-for's hash buckets and crashing
	 *  on the next advance. Outside UpdateActions, RemoveCameraAction is
	 *  the regular "unbind + drop from TSet" public API. */
	bool bIsUpdatingActions { false };

#if !UE_BUILD_SHIPPING
	// --- Pose History Ring Buffer (debug only) ---------------------------
	//
	// Flat fixed-size array + head index. Writer advances HeadIndex each
	// frame; reader copies out into a chronological TArray by walking
	// from HeadIndex forward (oldest) to HeadIndex - 1 (newest).
	//
	// Ring grows up to PoseHistoryCapacity entries during the warm-up,
	// then stays at full capacity with overwrite-oldest semantics. No
	// allocation on the hot path past the initial reserve.
	TArray<FComposableCameraPoseHistoryEntry> PoseHistoryRing;
	int32                                     PoseHistoryHead      = 0;     // next write index
	int32                                     PoseHistoryCountUsed = 0;     // # entries actually populated (up to capacity)

	/** Capture one frame into the ring. Called from `DoUpdateCamera` after
	 *  `CurrentCameraPose` is finalized. */
	void CaptureCurrentFrameToPoseHistory();
#endif

public:
	/** Whether the pose-history ring buffer is currently frozen (driven by
	 *  `CCS.Debug.Panel.PoseHistory.Freeze`). Read-only accessor for the
	 *  debug panel so it can render a `[FROZEN]` indicator in the title bar
	 *  without having to duplicate the CVar declaration. Shipping builds
	 *  return false because the debug CVar is compiled out. */
	static bool IsPoseHistoryFrozen();
};
