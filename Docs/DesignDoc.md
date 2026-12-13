# ComposableCameraSystem Design

Updated: 2026-12-13

Runtime architecture of the UE 5.6 `ComposableCameraSystem` plugin.
Implementation idioms and gotchas live in `TechDoc.md`; editor architecture lives in `EditorDesignDoc.md`; worked end-to-end traces live in `ExecutionFlowExamples.md`; post-refactor bug records live in `BugLog.md`.

---

## 1. Design Principles

- **Composability over inheritance**: A camera is a lightweight evaluator executing an ordered chain of single-responsibility node evaluators (`FComposableCameraNodeEvaluator` built from `const UComposableCameraCameraNodeBase` definitions) plus optional activation-time compute node evaluators (`UComposableCameraComputeNodeBase`).
- **Two-tier evaluation separation**:
  - **Tier 1 (`UComposableCameraContextStack`)**: Macro camera modes (Gameplay, Cutscene, Mesh Layers, UI). Pushing a higher context suspends lower contexts without destroying them.
  - **Tier 2 (`UComposableCameraEvaluationTree`)**: Per-context camera blending DAG with pose-only transitions and snapshot reference leaves for inter-context blending.
- **Pose-only transitions**: `UComposableCameraTransitionBase` blends `(DeltaTime, SourcePose, TargetPose) -> OutPose` without referencing cameras or directors, making transitions reusable across any camera pair or context boundary.
- **Zero-Actor, Zero-Node-`UObject` & Zero-Transition-`UObject` runtime evaluation**: All runtime camera evaluation (Gameplay main camera, Patches, Sequencer `InstanceTrack`, `MixingCameraNode` children) runs inside non-Actor `FComposableCameraEvaluator` instances whose built-in C++ nodes and interpolators (`TCameraInterpolatorState`) execute inside a single 32B-aligned contiguous `FComposableCameraNodeEvaluatorStorage` Arena, and all 11 built-in C++ camera transitions execute via non-`UObject` `FComposableCameraTransitionEvaluator` instances — zero `World->SpawnActor<AComposableCameraCameraBase>`, zero per-activation or per-camera-switch `DuplicateObject`/`NewObject` node, interpolator, or transition `UObject` allocations, and zero dynamic component spawns (`FLegacyUObjectCameraNodeEvaluator` and `FLegacyUObjectTransitionEvaluator` wrap only Blueprint or custom external `UObject` subclasses without native evaluators).
- **Data-driven authoring**: Behavior is authored in `UComposableCameraTypeAsset`, `UComposableCameraPatchTypeAsset`, `UComposableCameraAutoDirectorDataAsset`, `UComposableCameraTransitionDataAsset`, `UComposableCameraModifierDataAsset`, `UComposableCameraShotAsset`, `UComposableCameraMeshProfile`, and `FInstancedPropertyBag`-backed parameter rows.

---

## 2. Runtime Architecture

```text
AComposableCameraPlayerCameraManager (replaces APlayerCameraManager)
 ├─ UComposableCameraModifierManager          (TagQuery + property-local overrides)
 ├─ GlobalPatchManager (TObjectPtr<UComposableCameraPatchManager>)
 ├─ CameraActions (TSet<TObjectPtr<UComposableCameraActionBase>>)
 └─ UComposableCameraContextStack             (Tier 1: named macro mode stack)
      └─ UComposableCameraDirector            (one per context)
           ├─ UComposableCameraEvaluationTree (Tier 2: Leaf / InnerTransition / ReferenceLeaf DAG)
           │    └─ UComposableCameraInstance  (lightweight UObject owning FComposableCameraEvaluator)
           │         └─ FComposableCameraEvaluator (32B-aligned NodeEvaluatorStorage Arena, RuntimeDataBlock)
           └─ UComposableCameraPatchManager   (context-local pose patches)
```

- `AComposableCameraPlayerCameraManager` also owns a global `UComposableCameraPatchManager` applied after the active context's patches.
- `AComposableCameraCameraBase` is retained strictly as a legacy C++/BP compatibility wrapper; the core runtime never spawns it.

---

## 3. Per-Frame Runtime Flow

Inside `AComposableCameraPlayerCameraManager::DoUpdateCamera(float DeltaTime)`:

1. Reconcile active evaluators and update active `CameraActions` (`PreCameraTick` / `PostCameraTick` hooks; `PreNodeTick` / `PostNodeTick` run per node).
2. `ContextStack->EvaluateInto(DeltaTime, OutPose)` evaluates only the top-of-stack context's `Director` into a persistent `FComposableCameraPose&` buffer (zero intermediate pose copies; walks its `EvaluationTree`, including any Copy-On-Write `ReferenceLeaf` snapshot from a lower/previous context). When no CCS camera runs, including after the last temporary camera pops, `DoUpdateCamera` leaves the engine's ViewTarget cache in place and clears `bHasLastDesiredView`.
3. `Director` applies context-local `PatchManager` overlays after tree evaluation.
4. `PCM` applies global `PatchManager` overlays and optionally syncs `ControlRotation` (`bSyncControlRotationOnlyInBaseContext`, `bStripRollWhenSyncingControlRotation = true`).
5. `PCM` writes the resulting `FComposableCameraPose` into `FMinimalViewInfo` (`PopulateCameraViewFromCameraPose` -> `FillCameraCache`, gating `FPostProcessSettings` copies on `bLastDesiredViewHadPostProcess`), after `Super::DoUpdateCamera` performs engine bookkeeping. While CCS is active, actions and evaluation read the prior CCS view until the new one is published.
6. In non-Shipping builds, captures pose history and optional trace / debug snapshots.
7. The outermost camera update dispatches queued transition events after publishing the view, including on early return. Blends installed by listeners wait for the next outer update.

### `FComposableCameraPose`
- Compact POD-like core transform/projection/DoF/filmback payload passed strictly by `const&` / `&` (never by value).
- Post-process overrides live in a Copy-on-Write `TSharedPtr<FPostProcessSettings>` (`EnsureMutablePostProcessSettings` / `SetPostProcessSettings` / `GetPostProcessSettings`), so cameras without post-process nodes pay zero post-process copy/blend cost.
- `FOV` may be authored as `FieldOfView` or `FocalLength` (computing horizontal FOV via desqueezed sensor width `SensorWidth * SqueezeFactor` matching `UCineCameraComponent`); consumers always read effective FOV through pose helpers. Focus distance uses sentinel semantics so invalid focus distance is never blended as a valid distance.

---

## 4. Tier 1: Context Stack (`UComposableCameraContextStack`)

- Holds ordered `FComposableCameraContextEntry` items (`ContextName`, `Director`, `bIsBase`, temporary/auto-pop metadata).
- The initial base context (`bIsBase == true`) is **never popped or demoted**, even when stack depth > 1 or after `EnsureContext` reorders it to stack top.
- **`EnsureContext(Name)`** guarantees the context both **exists and is at the top of the stack** (reordering an existing lower entry to top if needed).
- **`PushTemporaryContext(..., InsertBelowContextName)` & `FindLowestExternalContextAbove(OwnedContexts)`**: Pushes a temporary context to stack top by default, or inserts it directly underneath an active higher-priority temporary context or external modal context when `InsertBelowContextName` is supplied (`FindLowestExternalContextAbove` locates the lowest non-Base context not in `OwnedContexts` sitting above the caller's owned contexts, ensuring zone-driven Mesh Camera Layers never hijack an active Cutscene).
- **Push / Switch**: Captures the previous top director's evaluation tree root as a `SnapshotRoot` (along with its `PatchManager`) and wraps it in a `ReferenceLeaf` inside the new top director's tree so inter-context transitions blend live without director-to-director recursion (`PCM::PushTemporaryCameraContext` exposes temporary context allocation to C++/Async tasks such as `UAsyncPlayCutsceneSequence`, which auto-allocates a `"Cutscene"` temporary context when `ContextName == NAME_None` and fires `OnCancelled` vs `OnFinished` deterministically). An empty snapshot or a retired live source leaf cuts directly to the target on push and resume. A valid frozen snapshot retains its captured pose after source retirement.
- **Pop / Auto-Pop**: Restores the lower context to top (optionally blending from the popped context's captured tree snapshot via `PopContext` or `PopContextWithTransitionInstance`, honoring `ActivationParams.bFreezeSourceCamera`, `bPreserveCameraPose`, and `bUseInitialTransformRotation`, while deferring `DestroyAllPatches()` until both `RetiredRoot` and the last captured reference from that source expire), syncs `RunningCamera`, and reconciles per-evaluator `AppliedEffectiveModifiers`. Temporary contexts (Mesh Layers, Cutscenes, and scoped `ImplicitViewTargetContextName` pushed by external `PCM::SetViewTarget(CameraActor)`) auto-pop cleanly when finished or when `SetViewTarget` returns to a non-camera actor.
- **Data-Driven Auto-Director (`UComposableCameraAutoDirectorDataAsset` & `UComposableCameraAutoDirectorComponent`)**: Optional gameplay camera state orchestrator attachable to `APawn` or `APlayerController` (zero GAS or `StateTree` plugin dependency). Aggregates GameplayTags into pre-allocated scratch containers from Subject/Controller `IGameplayTagAssetInterface` + component `LooseTags`, evaluates priority-ordered rules (`FGameplayTagQuery` + zero-alloc native C++ conditions `SpeedCondition` / `AirborneCondition` / `CompoundCondition` or Blueprint `UComposableCameraAutoDirectorConditionBase`) with `ActivationDelay` debounce and `MinActiveDuration` (`bIgnoreMinDurationPreemption`) anti-thrash hysteresis, auto-injects the Subject Actor into `PivotActor`, and respects external modal contexts (`Cutscene` / `ImplicitViewTarget`): in `BaseContext` mode, updates the underlying context director directly without calling `EnsureContext` whenever a higher context sits on top; in `ManagedTemporaryContext` mode, inserts below active external contexts via `FindLowestExternalContextAbove` and pops when no rule matches. Managed context identity includes the allocating PCM. Changing or losing the target releases only that manager's context. A condition may be shared by siblings. Recursive calls on the same active path fail closed, including forced evaluation of the same component and asset.

---

## 5. Tier 2: Evaluation Tree (`UComposableCameraEvaluationTree`)

Binary DAG with three `TVariant` node types:
- **`Leaf`**: Owns a `UComposableCameraInstance` (`FComposableCameraEvaluator`) and a shared `TSharedPtr<FComposableCameraEvaluationCameraLifetime>` token.
- **`InnerTransition`**: Owns a non-`UObject` `TSharedPtr<FComposableCameraTransitionEvaluator>` (`FComposableCameraTransitionEvaluator::FDeleter` invokes deterministic `Retire()` -> `OnTransitionRetired()` outside GC), blending `SourceNode` and `TargetNode` via zero-copy `EvaluateInto(DeltaTime, SourcePose, TargetPose, OutPose)`. Memoized per `GFrameCounter` so shared DAG nodes evaluate at most once per frame, honors `bFrozen` (returning `CachedBlendedPose` without advancing transition elapsed time or collapsing), and deep-clones transition runtime state in pure C++ via `CloneEvaluator()` on Copy-On-Write subtree splits (`CloneTreeNodeForMutation`, zero `DuplicateObject` for all built-in transitions). Short-circuits cleanly to `TargetPose` if `SourceNode` retires externally mid-blend.
- **`ReferenceLeaf`**: Holds a Copy-On-Write captured `SnapshotRoot` sub-tree (`CloneFrozenSubtree` / COW `CollapseFinishedTransitions` / root COW on subsequent source mutations so external captures remain immutable) and `SourcePatchManager` from a previous context's director; while unfrozen, evaluates both the snapshot sub-tree and its live `SourcePatchManager` so active context patches blend out smoothly across context switches instead of snapping off on Frame 0.

### Lifetime & Collapse
- `CollapseFinishedTransitions` prunes completed `InnerTransition` subtrees; `ReferenceLeaf` left children are dropped without destroying cameras still owned elsewhere.
- A live blend source must have a usable destination through every nested transition and captured root. In (A → B) → C, losing B cuts to C. Losing only A retains the B → C blend. A previously frozen pose can supply the source independently of its retired cameras.
- Camera retirement is driven strictly by the final `FComposableCameraEvaluationCameraLifetime` owner (never by context name).
- `OnTeardown()` / `OnTransitionRetired()` run deterministically outside GC; `BeginDestroy()` never calls `AActor::Destroy()` or mutates render/material state.

---

## 6. Camera Type Assets & Compiled Layout (`UComposableCameraTypeAsset`)

- Authored in the visual node graph (`EditorGraph`, `#if WITH_EDITORONLY_DATA`); runtime fields (`NodeTemplates`, `ComputeNodeTemplates`, `PinConnections`, `ExposedParameters`, `NodePinOverrides`, `InternalVariables`, `ExposedVariables`, `FullExecChain`, `ComputeFullExecChain`, `CompiledVariableReads`) are cooked truth.
- **Typed Storage (`FInstancedPropertyBag`)**:
  - `FComposableCameraInternalVariable` stores its default in `InitialValueBag` (`PostLoad()` losslessly migrates legacy `InitialValueString`).
  - `FComposableCameraExposedParameterValues` (used by `FComposableCameraParameterTableRow` and `FComposableCameraMeshProfile`) stores overrides in `PropertyBag` with lossless fallback to legacy `Values` string maps.
- **Pre-Compiled Layout (`FComposableCameraCompiledLayout`)**:
  - Built once (cached on the asset, invalidated via `EvaluationRevision` / authoring fingerprint).
  - Pre-bakes `SeedStorageWithVariables`, `SeedStructSlotsWithVariables`, and `SeedObjectRefsWithVariables` (including authored node/override defaults for all `ExposedParameterOffsets` slots via `GetExposedParameterDefaultValue`), plus separate `ResetSeedStorage`, `ResetSeedStructSlots`, and `ResetSeedObjectRefs` buffers for `bResetEveryFrame` variables (mirrored by activation/Sequencer `ExposedVariables` overrides), so runtime activation instantiates a `FComposableCameraRuntimeDataBlock` via buffer copy instead of per-activation string parsing and persistent variables are never wiped on `PerFrameVariableResetOps`.
  - Compiles per-node `PinCopyOps` (`SrcOffset -> BackingProperty`, exact `FComposableCameraSlotShape` validated), per-frame `PerFrameVariableResetOps` (`FComposableCameraInternalVariable::bResetEveryFrame`), unified `CameraExecSteps` / `ComputeExecSteps`, and fast-path inline math steps (`ScalarMath`, `FloatToDouble`, `DoubleToFloat`) that execute directly on `DataBlock` bytes (`VectorMath` executes via its zero-`UObject` Arena `FComposableCameraNodeEvaluator`). `bDefaultPreserveCameraPose` on `UComposableCameraTypeAsset` / `AComposableCameraCameraBase` provides per-asset pose-handoff defaults.

---

## 7. Evaluators, Cameras, and Nodes

- **`FComposableCameraEvaluator` & `FComposableCameraNodeEvaluatorStorage`**: Non-Actor runtime evaluation kernel allocating per-node `FComposableCameraNodeEvaluator` instances inside a single 32B-aligned contiguous Arena slab (`CameraNodeEvaluators[]`, `ComputeNodeEvaluators[]`, `PreTickEvaluators[]`, `PostTickEvaluators[]`, `GCEvaluators[]`), paired with `RuntimeDataBlock`, `CompiledLayout`, `CameraTags`, and pose state. `UComposableCameraTypeAsset::NodeTemplates` and `ComputeNodeTemplates` act strictly as immutable shared `const` definitions; built-in C++ nodes bind typed `TComposableCameraNodeInput<T>` / `TComposableCameraNodeOutput<T>` pin handles directly to `RuntimeDataBlock` byte/ref offsets and hold inline `TCameraInterpolatorState` value structs.
- **`UComposableCameraInstance`**: Lightweight `UObject` wrapper owning a `FComposableCameraEvaluator` for Gameplay / ContextStack leaves; binds `Evaluator->BindContext(nullptr, this)` in its non-CDO constructor so any legacy `FLegacyUObjectCameraNodeEvaluator` node subobjects (`UComposableCameraBlueprintCameraNode` or custom unmigrated `UObject` subclasses) are outered cleanly to the instance.
- Occlusion fade keeps the displaced material reachable through GC while its slot owns the installed replacement. The last node can die before the post-GC material restoration runs.
- Both mixing evaluators register a child with their GC walk before calling Build and BeginPlay. If a callback tears down the mixer, skip the rest of the child list.
- Legacy nodes kept alive by Blueprint references detach from the evaluator and runtime storage after OnTeardown. A first-tick callback that detaches its node also cancels the main Tick.
- Matrix rotation mixing uses the weighted quaternion covariance. A historical rotation may be a minor eigenvector. For seeds carrying at most half the trace, square the trace-normalized covariance to distinguish the principal direction even with three or four independent inputs. Retain the previous winner on a tie between opposite views.
- **Execution model**:
  - A node callback can synchronously tear down the chain. Abort further initialization at that boundary. Torn-down node evaluators skip BeginPlay and frame callbacks. `StopEvaluation` alone remains resumable.
  - Legacy camera construction callbacks belong to each `UComposableCameraInstance`, cached by weak instance identity on the PCM. Reactivation replays only that instance's callback and associates it with the replacement instance; returning from another context never borrows that context's callback.
  - Activation builds Arena node evaluators from `NodeTemplates` / `ComputeNodeTemplates`, runs `ComputeFullExecChain` once (if authored), applies `RuntimeDataBlock` modifier override slots (`ModifierOverrideOffsets`) pre-`Initialize()`, then runs `Initialize()` once.
  - Each frame ticks `PreTickEvaluators` (`EComposableCameraNodeEvaluatorFlags::NeedsPreTick`), runs `CameraExecSteps` (reading wired/exposed/modifier/LiveEdit/default inputs directly from `RuntimeDataBlock` -> `NodeEval->Tick` -> `SetVariable` slot copies; legacy `UObject` nodes additionally run compiled `PinCopyOps`), then ticks `PostTickEvaluators` (`NeedsPostTick`).
  - Built-in C++ node evaluators dispatch `OnFirstTick` / `OnTick` via direct C++ vtable calls inside the contiguous Arena; legacy `UObject` nodes use `FLegacyUObjectCameraNodeEvaluator` (retaining native C++ `*_Implementation` fast-path vs Blueprint `ProcessEvent`).
  - Nodes and node evaluators must never assume `GetOwningCamera()` is non-null (it is null inside Patches, Sequencer, `SubGraphNode` children, and `MixingCameraNode` children); use `FComposableCameraNodeEvaluator` / `UComposableCameraCameraNodeBase` context helpers (`GetWorld()`, `GetEvaluationContextOwner()`, `GetEvaluatedCameraPose()`, `GetLensViewConfig()`, `GetOwningCameraTags()`, `SetLastTickFramingFailed()`).
  - **Node Mute / Bypass (`UComposableCameraCameraNodeBase::bIsMuted`)**: Muted camera and compute nodes are omitted from compiled steps and Arena allocation in `UE_BUILD_SHIPPING` (zero Shipping footprint), and tracked via inline `MutedCameraNodes` / `MutedComputeNodes` bitmasks on `FComposableCameraEvaluator` in non-Shipping builds so PIE `LiveEdit` can hot-toggle bypass live (`SetCameraNodeMuted`, calling `StopEvaluation()` on mute and `Reset()` on unmute to prevent stale interpolator jumps).
  - **`UComposableCameraSubGraphNode` (`TSubGraphNodeEvaluator<1>`)**: Reusable Camera Prefab node executing an embedded `UComposableCameraTypeAsset` inline (`InputPose -> ChildEvaluator -> OutPose`) with zero Actor or `UObject` node clones, projecting the child asset's `ExposedParameters` and `ExposedVariables` as typed input pins (plus output pins for `ExposedVariables` written by `SetVariable` in the child chain) via shape-validated `FComposableCameraRuntimeDataBlock::CopySlotFrom` transfer ops, and enforcing DFS cycle/depth limits (`MaxNestingDepth = 8`) while allowing diamond DAG reuse.
- **`UComposableCameraConditionalSubGraphNode`** keeps the same single execution chain. It builds and initializes both assigned children, including compute and BeginPlay callbacks. Only the selected child ticks. Changing `bCondition` stops the outgoing evaluator so reversible side effects end. Selecting it again resumes its retained state. Empty branches pass the incoming pose through. Both branches participate in dependency, cycle, depth, GC, Patch and Sequencer checks. The parent receives the selected pose, with child variable writes kept local.

### State transfer on TypeAsset activation

Give matching top-level `PivotDamping` or `PivotLookAhead` nodes the same nonempty `StateKey`, unique within each camera. The destination asset and activation must both preserve the pose. The Director stages history from the active source before installing the destination, including when switching contexts. Resuming a preserved context already uses the original instance. The source keeps its own state during any overlap.

The first destination tick checks the actual target after upstream outputs resolve. Damping requires a common wired Receive Pivot Actor and matching camera-space and airborne options. Look-ahead also checks its velocity actor, which can identify a standalone target. Missing or changed targets, ambiguous keys, muted nodes and incompatible classes fall back to normal startup. Matching interpolators carry velocity and target history while retaining destination settings. For a discontinuous move of the same actor, disable pose preservation for that activation.

---

## 8. Pose-Only Transitions (`UComposableCameraTransitionBase` & `FComposableCameraTransitionEvaluator`)

### Transition events

Bind `OnTransitionStarted`, `OnTransitionCompleted` and `OnTransitionInterrupted` on the `UComposableCameraInstance` returned by activation. The owning PCM exposes the same delegates for player-wide observers. Each event goes to the manager, the original source and the original target in order. `Role` identifies the binding as `Manager`, `Source` or `Target`. If one instance occupies both endpoints, it receives one notification with `SourceAndTarget`.

The tree records a real blend with a usable source, including context push and resume. The first activation and cuts produce no new event pair. Another blend can keep an older blend running as its source. An unfinished blend is interrupted when it loses its final path or its source becomes unavailable. A frozen branch can wait without completing.

`FComposableCameraTransitionEvent` gives the manager-local `TransitionId`, destination context, transition class and duration, and the original endpoint names and weak instances. Use the names and ID even if a camera has retired before delivery. Retargeting the right child of an existing cross-context blend keeps that blend's ID and original endpoints.

Activation queues the start so callers can bind directly from the return pin. Retirement still stops evaluation and invalidates the instance immediately. Pending notifications retain the weak delegate bindings present at retirement. EndPlay discards pending events.

### Transition evaluation

- **Immutable definition + non-`UObject` runtime evaluator**: `UComposableCameraTransitionBase` subobjects authored on `UComposableCameraTypeAsset` (`EnterTransition` / `ExitTransition`), `UComposableCameraTransitionDataAsset`, `UComposableCameraTransitionTableDataAsset`, `UComposableCameraModifierDataAsset`, and composite `DrivingTransition` slots remain immutable shared `const` templates. At camera switch, context push/pop, or `PCM::SetViewTarget(Target, FViewTargetTransitionParams)`, `BuildTransitionEvaluator` / `BuildEvaluatorFromViewTargetParams` constructs a pure C++ `FComposableCameraTransitionEvaluator` evaluating `(DeltaTime, SourcePose, TargetPose, OutPose)` by reference with zero `DuplicateObject` or `NewObject` allocations (custom external/Blueprint subclasses route through `FLegacyUObjectTransitionEvaluator`).
- `UComposableCameraPathGuidedTransition` (`FPathGuidedTransitionEvaluator`) embeds both `EnterEvaluator` and `ExitEvaluator` (`FComposableCameraInertializedTransitionEvaluator`) inline by value and evaluates its guide spline rail directly — zero Actor, `FComposableCameraEvaluator`, or `UObject` allocations.
- `UComposableCameraTransitionTableDataAsset` maps `(SourceCameraType, TargetCameraType)` pairs (with `SourceTagQuery` / `TargetTagQuery` `FGameplayTagQuery` tag filters, `bMatchAnySource` / `bMatchAnyTarget` wildcards, `bBidirectional` matching, preloaded `TransitionPreset` asset reuse via `PCM::InitializeFor` -> `PreloadPresets()`, and 4-tier per-endpoint specificity scoring `Exact+Tag (4) > Exact (3) > Tag (2) > Wildcard (1)` via `ScoreEntryForPair` / `EvaluatePairDetailed` shared with the Editor's 2D Routing Matrix) to transition instances via `PCM::ResolveTransition`. Transitions default to `0.5s` blend duration.

---

## 9. Modifiers and Actions

### Modifiers (`UComposableCameraModifierManager`)
- Matches active cameras via `FGameplayTagQuery` on `CameraTags`, with priority + registration order resolution.
- Two explicit application modes (`EComposableCameraModifierApplyMode`):
  - `ReactivateCamera` (default): Re-activates the running camera with modifier overrides seeded into `RuntimeDataBlock` (`ModifierOverrideOffsets` + `FComposableCameraNodeEvaluator::SetInstancedSubobjectOverride`) before `Initialize()`.
  - `ModifyInPlace` (`ModifyExistingInstance`, opt-in): Property-local incremental state machine (`FComposableCameraModifierRuntimeState`) keyed by `(ExactNodeClass, PropertyName)`. Writes overlay slots in `RuntimeDataBlock::ModifierOverrideOffsets` (or swaps instanced subobject templates on `FComposableCameraNodeEvaluator`) with zero `DuplicateObject` node cloning, survives `Evaluator::ResetState()` without disabling inline math fast-paths, interpolates Enter / Replace / Exit transitions independently per property, and holds exit bindings until lower-layer values are restored and modifier override slots are released.
- Custom Blueprint modifier callbacks use the reserved `NAME_None` whole-node lane; only changed non-wired pin-backed fields acquire one-shot pin ownership.

### Actions (`UComposableCameraActionBase`)
- Registered on `PCM` (from class or `UComposableCameraActionTypeAsset` with typed parameters), bound to `PreCameraTick`, `PreNodeTick`, `PostNodeTick`, or `PostCameraTick` phases, with duration / manual / condition expiration.

---

## 10. Camera Patches & Procedural Shakes (`UComposableCameraPatchManager`)

- Layered post-tree pose overlays (`UComposableCameraPatchTypeAsset`), owned per `Director` (context-scoped) and globally on `PCM` (`GetGlobalPatchManager()`), serving uniformly as both additive camera overlays and the procedural Camera Shake runtime (paired with zero-Actor Arena nodes `UComposableCameraPerlinNoiseNode`, `UComposableCameraWaveShakeNode`, and `UComposableCameraDirectionalKickNode` usable both inline in `TypeAsset`s and layered in `PatchTypeAsset`s).
- Each `UComposableCameraPatchInstance` owns an internal `FComposableCameraEvaluator` (zero Actor spawns, bound to `OwningPCM` with `BeginPlayEvaluator()` executed on activation), optional duplicated `UComposableCameraPatchConditionBase` (`RemainCondition` instanced subobject with valid `GetWorld()`), `Scale` (`[0..1]` scales `BlendBy` weight linearly across all node types; `> 1.0` keeps `BlendBy` in `[0..1]` while amplifying procedural Noise/Kick amplitudes via `Evaluator::ExternalAmplitudeScale`), optional `ExternalPlaySpaceRotation` override, single-instance concurrency policy (`EComposableCameraPatchSingleInstancePolicy`: `AllowMultiple`, `RestartExisting`, `IgnoreIfActive`, `RefreshAndMaxScale`), plus blend-in / sustain / blend-out envelope (`FComposableCameraPatchEnvelope`) and expiration rules.
- Single-instance activation reserves its asset on the manager until callbacks return. Recursive single-instance requests on that manager for that asset return null. AllowMultiple and frame-polled requests remain independent. DestroyAll clears outstanding reservations before the next activation.
- Keep patch and evaluator identities stable through callbacks. A manager reset supersedes any in-flight creation. Restart cannot publish a handle to an expired or removed instance.
- An `IgnoreIfActive` hit returns a handle to the existing instance for explicit callers. Mesh layer exit and world shake cleanup leave that instance with its original owner. World requests count only affected players. Restart and refresh keep one strong handle per underlying instance on each shake source.
- **Manual world patch expiration.** `Add World Camera Patch` exposes the affected player count and one handle per accepted local player. Store `Patch Handles` in a Blueprint variable and pass it to `Expire World Camera Patch` to fade or stop the group. Each element also works with `Expire Camera Patch`. Expiration follows instance identity across changes of camera, context and listener position. `AllowMultiple` emissions stop independently. Restart and refresh share the existing instance. A later non-spatial restart clears the world state and excludes that instance from group expiration.
- **Frame-polled continuous shakes (`RequestPatchThisFrame`)**: Keeps a single frame-polled Patch instance alive while polled each tick and automatically transitions it to `Exiting` on the first unpolled `Apply` pass (zero manual `UComposableCameraPatchHandle` management).
- **Spatial world shakes**. `AddWorldCameraPatch` and `UComposableCameraShakeSourceComponent` emit from a fixed epicenter. Only local cameras in range at emission receive a global patch. On every Apply, the unmodified input position to the global manager determines distance and optional radial orientation for all world patches. Full strength applies inside the inner radius. The factor between radii is `((OuterRadius - distance) / (OuterRadius - InnerRadius)) ^ Falloff`. At or beyond the outer radius the factor is zero, including when the inner radius is larger. Time and expiration continue outside. Returning before expiration restores the current distance factor. Replacing a spatial request uses the new origin and radii. Reuse by an ordinary patch clears spatial state.
- Bulk cleanup and expiration are callback-safe: Blueprint expiration callbacks are dispatched against snapshotted weak references so synchronous re-entrancy cannot invalidate iteration or indices.

---

## 11. Level Sequence Integration

- The component holds its evaluating instance across synchronous callbacks and publishes only the current instance's result. Remove overlay entries before dispatching teardown. An overlay re-created for the same section must survive cleanup of the previous entry.
- Single unified Sequencer pipeline (legacy `ShotTrack` / `ShotSection` / `ShotActor` are retired):
  - **`UMovieSceneComposableCameraInstanceTrack` / `Section` / `TrackInstance` + `UMovieSceneComposableCameraInstanceFinalizationSystem`**: Drives a `UComposableCameraInstanceData` (generic `TypeAsset` or Shot-composition mode) on an `AComposableCameraLevelSequenceActor` (`UComposableCameraLevelSequenceComponent` hosting `FComposableCameraEvaluator`). Camera evaluation runs in `UE::MovieScene::ESystemPhase::Finalization` with explicit prerequisites on `UMovieSceneComponentTransformSystem`, `UMovieSceneDeferredComponentMovementSystem`, `UMovieSceneSkeletalAnimationSystem`, and `UMovieSceneTrackInstanceSystem` (ensuring `PatchTrackInstance` overlays always update prior to camera projection), eliminating Frame-0 origin reads and 1-frame scrub lag. Explicit `Camera.TypeAsset` asset swaps in Details migrate matching overrides and seed new defaults via `ExposedBag::SetBagValueFromString` without triggering false `TypeInterfaceError`s, while in-place interface removals on the same `TypeAsset` remain protected. In `#if WITH_EDITOR` (`IsInGameThread() && !Scene.IsReadOnly()`), `UMovieSceneComposableCameraInstanceTrack::PostLoad()` preloads sections via `FLinkerLoad::Preload` and repairs legacy consolidated multi-shot migrated `CameraCutSection`s into per-track `ManagedCut`s with deterministic `FGuid::Combine` `Signature`s during `CookCommandlet`.
  - **`UMovieSceneComposableCameraInstanceParameterTrack`**: Keyframes exposed `FInstancedPropertyBag` parameters over time.
  - **`UMovieSceneComposableCameraPatchTrack` / `Section` / `TrackInstance`**: Drives Sequencer-scoped `UComposableCameraPatchTypeAsset` overlays in `Scheduling` prior to camera finalization. `FComposableCameraSequencerPatchOverlay` tracks `(BuiltPatchAsset, BuiltRevision)` to rebuild its evaluator whenever `PatchAsset` swaps or recompiles, and `PatchTrackInstance` tracks `(Section, InstanceHandle) -> LastComponent` so binding retargeting removes stale overlays cleanly.
- Scrubbing resets evaluator state (`Evaluator.ResetState()`) and re-seeds `SeedStorage` with zero Actor destruction/respawn.

---

## 12. Shot-Based Composition

- `FComposableCameraShot` describes subject targets (`FComposableCameraShotTarget`), placement (`AnchorOrbit` / `AnchorAtScreen` / `FixedWorldPosition`), aim (`AnchorAtScreen` / `NoOp`), lens/FOV (`Manual` / `AutoFit`), focus, roll, and Cinemachine-style dead/soft framing zones.
- `FComposableCameraShotSolver` (`Private/Math/ComposableCameraShotSolver.cpp`) solves target bounds, framing-zone damping from prior pose, camera placement/orientation, and lens/DoF outputs.
- Consumed uniformly by `UComposableCameraCompositionFramingNode`, standalone `UComposableCameraShotAsset`, Sequencer `UMovieSceneComposableCameraInstanceTrack` (composition mode), and the Shot Editor viewport.

---

## 13. Mesh Camera Layers (`UComposableCameraMeshWorldSubsystem`)

- Spatial camera trigger volumes authored as local-space surface meshes on `AComposableCameraMeshSurfaceStorageActor` (authoring data is durable source; `RebuildRuntimeData()` prunes degenerate zero-area and duplicate same-layer triangles; single-pass stackless BVH raycast prunes subtrees dynamically via `Min(MaxDistance, BestDistance + SameSurfaceTolerance)`).
- **Caller-driven or zero-code component membership**: `Query` is pure read-only (never activates effects); explicit `Update` (or attaching `UComposableCameraMeshLayerComponent` to a Pawn/Character for automatic `CharacterMovement->CurrentFloor` / ground-trace driving) handles entry/exit and async `UComposableCameraMeshProfile` load revalidation. Per-layer `ParameterOverrides` (`FComposableCameraExposedParameterValues`) override shared DataTable row defaults, and `FComposableCameraParameterTableRow::ExitTransitionOverride` customizes zone-exit blends.
- Valid business-supplied `GroundHit` anchors coverage at `ImpactPoint` XY within `GroundZ +/- SurfaceTolerance` (with optional `ExitSurfaceTolerance` Z hysteresis and `XYHysteresisMargin` XY polygon-border retention via `QueryMeshLayersWithHysteresis` to prevent step/edge flicker on already-active layers, plus per-layer `bTraceComplex` parity between authoring and runtime); missing ground returns empty (never traces or searches lower painted floors).
- Active Layer identity is `(StorageActor, LayerGuid)` (safe across Level Instance copies). Overlapping Layers sort deterministically by `(Priority desc, LayerOrder asc, Outermost Package FName, Actor FName, LayerId)` — never by raw pointer address.
- One `UComposableCameraMeshProfile` dispatches exactly one effect family (Camera Context, Patch, Modifier, or Action). Overlapping `CameraType` Layers maintain their owned temporary Contexts in strict priority order (`InsertBelowContextName`) — and insert underneath any active external non-Base context sitting above Mesh Layers (`ContextStack->FindLowestExternalContextAbove`, such as an active `Cutscene` or `ImplicitViewTarget`) — so Cutscenes are never hijacked mid-playback and the highest-priority active Mesh Layer seamlessly takes over once external modal contexts pop. Mesh `Patch` profiles attach to `PCM->GetGlobalPatchManager()` by default (`bContextScoped = false` opt-in) so temporary `CameraType` Layer transitions do not prematurely expire overlapping Mesh patches.

---

## 14. Debugging (Non-Shipping Only)

The debug snapshot reserves the active target path before expanding sources. Each shared node contributes one row, so repeated push/pop operations preserve the dominant leaf without multiplying curve samples.

All runtime debug HUD/overlay TUs (`ComposableCameraDebugPanel.cpp`, `ComposableCameraDebugPanelStackAndPose.cpp`, `ComposableCameraDebugPanelInspectors.cpp`, `ComposableCameraShotZoneOverlay.cpp`, `ComposableCameraDebugDumpCommands.cpp`), `BuildDebugSnapshot` implementations, and viewport/debug-draw registrations are strictly wrapped in `#if !UE_BUILD_SHIPPING`.
- `CCS.Debug.Panel 1` / `CCS.Debug.Panel.Blur 1` / `CCS.Debug.Panel.PoseHistory 1`: Frosted-glass Slate `SLeafWidget` viewport HUD (`MakePostProcessBlur` + `FSlateRoundedBoxBrush`, zero mounted widgets when disabled) rendering floating islands for Pose, ContextStack & BlendTree (with inline transition S-curves), RunningCamera (unified execution-order node list + pin outputs + tags/parameters/variables), Modifiers (grouped by Target Node with candidate statuses, scopes, priorities, modes, and per-property `↳ Property ← WinningModifier` ownership & blend values; auto-hidden when empty), Actions · Patches · Logs (auto-hidden when empty), Gizmo Legend, and right-side 6-axis pose history sparklines with automatic 2-column overflow on short PIE viewports.
- `CCS.Debug.Viewport.*`: 3D gizmos, transition path overlays, and 120-frame 3D camera trajectory trail (`CCS.Debug.Viewport.Trail 1`).
- `CCS.Debug.Panel.Patches 1` shows active context (`CTX`), player-global (`GLOBAL`) and same-world Sequencer (`SEQ`) instances in the overlay card. `CCS.Dump.Patches` and the combined patch list in `CCS.Dump.All` use the same capture. World patches display distance attenuation (`Attn`) separately from envelope alpha.
- `CCS.Dump.*`: Structured log + clipboard text dumps (`CCS.Dump.Stack`, `CCS.Dump.Tree`, `CCS.Dump.Camera` [including wired/exposed/override `[in]` pins, `[out]` pins, and per-node `dPose`], `CCS.Dump.Patches`, and one-shot full-system `CCS.Dump.All`).
- `UE_COMPOSABLE_CAMERA_TRACE`: Unreal Insights / Rewind Debugger trace channel with color-coded Context/CameraType timeline bars, ContextStack depth badges, overlaid Transition blend-weight curves, and scrubbed frame state details.

---

## 15. Hard Invariants

1. `EnsureContext` guarantees the context exists **and is at stack top**; base context is never popped.
2. Inter-context blends use captured tree snapshots (`ReferenceLeaf`), never live director recursion.
3. Transitions are strictly pose-only and never reference cameras or directors.
4. Camera retirement follows the final `FComposableCameraEvaluationCameraLifetime` owner, never context names.
5. Every `UObject` owning `FComposableCameraEvaluator` (`UComposableCameraInstance`, `UComposableCameraPatchInstance`, `UComposableCameraLevelSequenceComponent`, `UComposableCameraMixingCameraNode`), `UComposableCameraCameraNodeBase::StandaloneNodeEvaluator`, every `FComposableCameraNodeEvaluator` declaring `NeedsAddReferencedObjects`, every `FComposableCameraTransitionEvaluator` held in `UComposableCameraEvaluationTree` (or `UComposableCameraTransitionBase::StandaloneEvaluator` / `UComposableCameraPathGuidedTransition` rail poses), `TMap<TSubclassOf<...>, ...>` keys in `ModifierManager`/`Evaluator`, and `GenericProperty` modifier snapshots containing object references must forward `AddReferencedObjects(Collector)` or store GC-tracked transient shells.
6. Runtime camera, patch, Sequencer, mixing, `SetViewTargetWithBlend`, and camera-switch transition evaluation never calls `World->SpawnActor<AComposableCameraCameraBase>`, never clones built-in C++ node, interpolator, or transition `UObject`s (`DuplicateObject`/`NewObject`), and never spawns dynamic collision components (`USphereComponent`).
7. `BeginDestroy()` never calls `AActor::Destroy()` or mutates render/material state; deterministic teardown uses `OnTeardown()` / `OnTransitionRetired()`.
8. Hot paths (PCM, ContextStack, Director, EvaluationTree, Node tick, Patch apply, Sequencer eval, ShotSolver, Mesh query) must not allocate, call `LoadSynchronous`, or pass `FComposableCameraPose` by value.
9. In-place Modifier ownership is property-local `(ExactNodeClass, PropertyName)`; exit bindings stay alive until lower layers are restored and node pin ownership is unregistered.
10. Runtime data-block writes validate both `SlotShapes` (exact `PinType` + `UScriptStruct*` identity) and byte bounds; Actor/Object references never reconstruct from raw bytes; shrinking `Storage`/`StructSlots` (`ReseedDataBlockFromCompiledLayout`) prunes all dynamic override reference/shape/LiveEdit entries; serialized `UComposableCameraLevelSequenceComponent::TypeAssetReference` never stores transient runtime `AActor*` bags from `InstanceTrack`.
11. Cooked runtime asset arrays are authoritative; `EditorGraph` is `#if WITH_EDITORONLY_DATA` persisted visual state hydrated via `TemplateGuid`.
12. All `UObject` member/UPROPERTY fields use `TObjectPtr<T>`; all runtime logs use `LogComposableCameraSystem`.
13. Mesh authoring geometry is durable storage-actor-local source; Mesh queries are read-only and never build acceleration structures on query; Mesh Layer cleanup removes exact owned instances by `(StorageActor, LayerGuid)`.
14. A logical transition has one PCM-local ID across shared and copy-on-write paths. Its single terminal record reaches each subscribed endpoint and manager at most once. Event listeners run outside tree traversal.
