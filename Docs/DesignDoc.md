# ComposableCameraSystem Design

Updated: 2026-12-08

Runtime architecture of the UE 5.6 `ComposableCameraSystem` plugin.
Implementation idioms and gotchas live in `TechDoc.md`; editor architecture lives in `EditorDesignDoc.md`; worked end-to-end traces live in `ExecutionFlowExamples.md`; post-refactor bug records live in `BugLog.md`.

---

## 1. Design Principles

- **Composability over inheritance**: A camera is a lightweight evaluator executing an ordered chain of single-responsibility nodes (`UComposableCameraCameraNodeBase`) plus optional activation-time compute nodes (`UComposableCameraComputeNodeBase`).
- **Two-tier evaluation separation**:
  - **Tier 1 (`UComposableCameraContextStack`)**: Macro camera modes (Gameplay, Cutscene, Mesh Layers, UI). Pushing a higher context suspends lower contexts without destroying them.
  - **Tier 2 (`UComposableCameraEvaluationTree`)**: Per-context camera blending DAG with pose-only transitions and snapshot reference leaves for inter-context blending.
- **Pose-only transitions**: `UComposableCameraTransitionBase` blends `(DeltaTime, SourcePose, TargetPose) -> OutPose` without referencing cameras or directors, making transitions reusable across any camera pair or context boundary.
- **Zero-Actor-spawn runtime evaluation**: All runtime camera evaluation (Gameplay main camera, Patches, Sequencer `InstanceTrack`, `MixingCameraNode` children, `PathGuidedTransition`) runs inside non-Actor `FComposableCameraEvaluator` instances — zero `World->SpawnActor<AComposableCameraCameraBase>`.
- **Data-driven authoring**: Behavior is authored in `UComposableCameraTypeAsset`, `UComposableCameraPatchTypeAsset`, `UComposableCameraTransitionDataAsset`, `UComposableCameraModifierDataAsset`, `UComposableCameraShotAsset`, `UComposableCameraMeshProfile`, and `FInstancedPropertyBag`-backed parameter rows.

---

## 2. Runtime Architecture

```text
AComposableCameraPlayerCameraManager (replaces APlayerCameraManager)
 ├─ UComposableCameraModifierManager          (TagQuery + property-local overrides)
 ├─ CameraActions (TSet<UComposableCameraActionBase*>)
 └─ UComposableCameraContextStack             (Tier 1: named macro mode stack)
      └─ UComposableCameraDirector            (one per context)
           ├─ UComposableCameraEvaluationTree (Tier 2: Leaf / InnerTransition / ReferenceLeaf DAG)
           │    └─ UComposableCameraInstance  (lightweight UObject owning FComposableCameraEvaluator)
           │         └─ FComposableCameraEvaluator (Nodes[], ComputeNodes[], RuntimeDataBlock)
           └─ UComposableCameraPatchManager   (context-local pose patches)
```

- `AComposableCameraPlayerCameraManager` also owns a global `UComposableCameraPatchManager` applied after the active context's patches.
- `AComposableCameraCameraBase` is retained strictly as a legacy C++/BP compatibility wrapper; the core runtime never spawns it.

---

## 3. Per-Frame Runtime Flow

Inside `AComposableCameraPlayerCameraManager::DoUpdateCamera(float DeltaTime)`:

1. Reconcile active evaluators and update active `CameraActions` (`PreCameraTick` / `PostCameraTick` hooks; `PreNodeTick` / `PostNodeTick` run per node).
2. `ContextStack->Evaluate(DeltaTime, OutPose)` evaluates only the top-of-stack context's `Director` (which walks its `EvaluationTree`, including any live `ReferenceLeaf` snapshot from a lower/previous context).
3. `Director` applies context-local `PatchManager` overlays after tree evaluation.
4. `PCM` applies global `PatchManager` overlays.
5. `PCM` writes the resulting `FComposableCameraPose` into `FMinimalViewInfo` (`PopulateCameraViewFromCameraPose` -> `FillCameraCache`), skipping redundant `Super::DoUpdateCamera` work while CCS is active.
6. In non-Shipping builds, captures pose history and optional trace / debug snapshots.

### `FComposableCameraPose`
- Compact POD-like core transform/projection/DoF/filmback payload passed strictly by `const&` / `&` (never by value).
- Post-process overrides live in a Copy-on-Write `TSharedPtr<FPostProcessSettings>` (`EnsureMutablePostProcessSettings` / `SetPostProcessSettings` / `GetPostProcessSettings`), so cameras without post-process nodes pay zero post-process copy/blend cost.
- `FOV` may be authored as `FieldOfView` or `FocalLength`; consumers always read effective FOV through pose helpers. Focus distance uses sentinel semantics so invalid focus distance is never blended as a valid distance.

---

## 4. Tier 1: Context Stack (`UComposableCameraContextStack`)

- Holds ordered `FComposableCameraContextEntry` items (`ContextName`, `Director`, temporary/auto-pop metadata).
- The base context (index 0) is **never popped**.
- **`EnsureContext(Name)`** guarantees the context both **exists and is at the top of the stack** (reordering an existing lower entry to top if needed).
- **Push / Switch**: Captures the previous top director's evaluation tree root as a `SnapshotRoot` and wraps it in a `ReferenceLeaf` inside the new top director's tree so inter-context transitions blend live without director-to-director recursion.
- **Pop / Auto-Pop**: Restores the lower context to top (optionally blending from the popped context's captured tree snapshot) and syncs `RunningCamera`. Temporary contexts (e.g., Mesh Layers, Cutscenes) auto-pop cleanly when finished.

---

## 5. Tier 2: Evaluation Tree (`UComposableCameraEvaluationTree`)

Binary DAG with three `TVariant` node types:
- **`Leaf`**: Owns a `UComposableCameraInstance` (`FComposableCameraEvaluator`) and a shared `TSharedPtr<FComposableCameraEvaluationCameraLifetime>` token.
- **`InnerTransition`**: Owns a `UComposableCameraTransitionBase` + `FComposableCameraEvaluationTransitionLifetime` token, blending `SourceNode` and `TargetNode`. Memoized per `GFrameCounter` so shared DAG nodes evaluate at most once per frame. Short-circuits cleanly to `TargetPose` if `SourceNode` retires externally mid-blend.
- **`ReferenceLeaf`**: Holds a captured `SnapshotRoot` sub-tree from a previous context's evaluation tree.

### Lifetime & Collapse
- `CollapseFinishedTransitions` prunes completed `InnerTransition` subtrees; `ReferenceLeaf` left children are dropped without destroying cameras still owned elsewhere.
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
  - Pre-bakes `SeedStorageWithVariables`, `SeedStructSlotsWithVariables`, and `SeedObjectRefsWithVariables` so runtime activation instantiates a `FComposableCameraRuntimeDataBlock` via buffer copy instead of per-activation string parsing.
  - Compiles per-node `PinCopyOps` (`SrcOffset -> BackingProperty`, exact `FComposableCameraSlotShape` validated), unified `CameraExecSteps` / `ComputeExecSteps`, and fast-path inline math steps (`ScalarMath`, `VectorMath`, `FloatToDouble`, `DoubleToFloat`) that execute directly on `DataBlock` bytes without `UObject` tick overhead.

---

## 7. Evaluators, Cameras, and Nodes

- **`FComposableCameraEvaluator`**: Non-Actor runtime evaluation kernel holding `CameraNodes[]`, `ComputeNodes[]`, `PreTickNodes[]`, `PostTickNodes[]`, `RuntimeDataBlock`, `CompiledLayout`, `CameraTags`, and pose state.
- **`UComposableCameraInstance`**: Lightweight `UObject` wrapper owning a `FComposableCameraEvaluator` for Gameplay / ContextStack leaves; binds `Evaluator->BindContext(nullptr, this)` in its non-CDO constructor so runtime node subobjects are outered cleanly to the instance.
- **Execution model**:
  - Activation runs `ComputeFullExecChain` once (if authored), applies node-template modifiers once pre-`InitializeNodes()`, then runs `InitializeNodes()` once.
  - Each frame ticks `PreTickNodes` (opt-in via `WantsPreTick() == true`), runs `CameraExecSteps` (resolving wired/exposed/default input pins via compiled `PinCopyOps` -> `TickNode` -> `SetVariable` slot copies), then ticks `PostTickNodes` (`WantsPostTick() == true`).
  - Native C++ nodes dispatch `OnFirstTickNode_Implementation` / `OnTickNode_Implementation` via direct vtable calls (cached `PostInitProperties` flags); only Blueprint subclasses (`UComposableCameraBlueprintCameraNode` or BP children) use `ProcessEvent`.
  - Nodes must never assume `GetOwningCamera()` is non-null (it is null inside Patches, Sequencer, `MixingCameraNode` children, and `PathGuidedTransition`); use `UComposableCameraCameraNodeBase` helpers (`GetWorld()`, `GetEvaluatedCameraPose()`, `GetLensViewConfig()`, `GetOwningCameraTags()`, `SetLastTickFramingFailed()`).

---

## 8. Pose-Only Transitions (`UComposableCameraTransitionBase`)

- Pure pose operators: `(DeltaTime, SourcePose, TargetPose) -> OutPose`, with native C++ vtable fast-path (`OnBeginPlay_Implementation` / `OnEvaluate_Implementation`).
- `UComposableCameraPathGuidedTransition` evaluates its guide camera via an internal `FComposableCameraEvaluator` (zero Actor spawns).
- `UComposableCameraTransitionTableDataAsset` maps `(SourceTag, TargetTag)` pairs to transition assets via `PCM::ResolveTransition`.

---

## 9. Modifiers and Actions

### Modifiers (`UComposableCameraModifierManager`)
- Matches active cameras via `FGameplayTagQuery` on `CameraTags`, with priority + registration order resolution.
- Two explicit application modes (`EComposableCameraModifierApplyMode`):
  - `ReactivateCamera` (default): Re-activates the running camera with template-level modifier overrides applied before `InitializeNodes()`.
  - `ModifyInPlace` (opt-in): Property-local incremental state machine (`FComposableCameraModifierRuntimeState`) keyed by `(ExactNodeClass, PropertyName)`. Backs up only modified property bytes (no `DuplicateObject` node cloning), interpolates Enter / Replace / Exit transitions independently per property, and holds exit bindings until lower-layer values are restored and node pin ownership is unregistered.
- Custom Blueprint modifier callbacks use the reserved `NAME_None` whole-node lane; only changed non-wired pin-backed fields acquire one-shot pin ownership.

### Actions (`UComposableCameraActionBase`)
- Registered on `PCM` (from class or `UComposableCameraActionTypeAsset` with typed parameters), bound to `PreCameraTick`, `PreNodeTick`, `PostNodeTick`, or `PostCameraTick` phases, with duration / manual / condition expiration.

---

## 10. Camera Patches (`UComposableCameraPatchManager`)

- Layered post-tree pose overlays (`UComposableCameraPatchTypeAsset`), owned per `Director` (context-scoped) and globally on `PCM`.
- Each `UComposableCameraPatchInstance` owns an internal `FComposableCameraEvaluator` (zero Actor spawns) plus blend-in / sustain / blend-out envelope (`FComposableCameraPatchEnvelope`) and expiration rules.
- Bulk cleanup and expiration are callback-safe: Blueprint expiration callbacks are dispatched against snapshotted weak references so synchronous re-entrancy cannot invalidate iteration or indices.

---

## 11. Level Sequence Integration

- Single unified Sequencer pipeline (legacy `ShotTrack` / `ShotSection` / `ShotActor` are retired):
  - **`UMovieSceneComposableCameraInstanceTrack` / `Section` / `TrackInstance`**: Drives a `UComposableCameraInstanceData` (generic `TypeAsset` or Shot-composition mode) on an `AComposableCameraLevelSequenceActor` (`UComposableCameraLevelSequenceComponent` hosting `FComposableCameraEvaluator`).
  - **`UMovieSceneComposableCameraInstanceParameterTrack`**: Keyframes exposed `FInstancedPropertyBag` parameters over time.
  - **`UMovieSceneComposableCameraPatchTrack` / `Section` / `TrackInstance`**: Drives Sequencer-scoped `UComposableCameraPatchTypeAsset` overlays.
- Scrubbing resets evaluator state (`Evaluator.ResetState()`) and re-seeds `SeedStorage` with zero Actor destruction/respawn.

---

## 12. Shot-Based Composition

- `FComposableCameraShot` describes subject targets (`FComposableCameraShotTarget`), placement (`AnchorOrbit` / `AnchorAtScreen` / `FixedWorldPosition`), aim (`AnchorAtScreen` / `NoOp`), lens/FOV (`Manual` / `AutoFit`), focus, roll, and Cinemachine-style dead/soft framing zones.
- `FComposableCameraShotSolver` (`Private/Math/ComposableCameraShotSolver.cpp`) solves target bounds, framing-zone damping from prior pose, camera placement/orientation, and lens/DoF outputs.
- Consumed uniformly by `UComposableCameraCompositionFramingNode`, standalone `UComposableCameraShotAsset`, Sequencer `UMovieSceneComposableCameraInstanceTrack` (composition mode), and the Shot Editor viewport.

---

## 13. Mesh Camera Layers (`UComposableCameraMeshWorldSubsystem`)

- Spatial camera trigger volumes authored as local-space surface meshes on `AComposableCameraMeshSurfaceStorageActor` (authoring data is durable source; simplified BVH/query acceleration is disposable and never built inside a query).
- **Caller-driven membership**: `Query` is pure read-only (never activates effects); explicit `Update` handles entry/exit and async `UComposableCameraMeshProfile` load revalidation.
- Valid business-supplied `GroundHit` anchors coverage at `ImpactPoint` XY within `GroundZ +/- SurfaceTolerance`; missing ground returns empty (never traces or searches lower painted floors).
- Active Layer identity is `(StorageActor, LayerGuid)` (safe across Level Instance copies). One `UComposableCameraMeshProfile` dispatches exactly one effect family (Camera Context, Patch, Modifier, or Action). Each active Mesh Layer owns its own temporary Context so exiting one layer leaves lower Mesh and Gameplay contexts intact.

---

## 14. Debugging (Non-Shipping Only)

All runtime debug HUD/overlay TUs (`ComposableCameraDebugPanel.cpp`, `ComposableCameraDebugPanelStackAndPose.cpp`, `ComposableCameraDebugPanelInspectors.cpp`, `ComposableCameraShotZoneOverlay.cpp`, `ComposableCameraDebugDumpCommands.cpp`) and `UDebugDrawService` registrations are strictly wrapped in `#if !UE_BUILD_SHIPPING`.
- `CCS.Debug.Panel 1` / `CCS.Debug.Panel.PoseHistory 1`: Structured in-viewport ContextStack/EvaluationTree/Pose/RunningCamera/Actions/Modifiers/Patches/Warnings/Legend HUD + pose sparklines.
- `CCS.Debug.Viewport.*`: 3D gizmos and transition path overlays.
- `CCS.Dump.*`: Structured text dumps of PCM/stack/tree/camera/modifiers/patches.
- `UE_COMPOSABLE_CAMERA_TRACE`: Unreal Insights / Rewind Debugger trace channel.

---

## 15. Hard Invariants

1. `EnsureContext` guarantees the context exists **and is at stack top**; base context is never popped.
2. Inter-context blends use captured tree snapshots (`ReferenceLeaf`), never live director recursion.
3. Transitions are strictly pose-only and never reference cameras or directors.
4. Camera retirement follows the final `FComposableCameraEvaluationCameraLifetime` owner, never context names.
5. Every `UObject` owning `FComposableCameraEvaluator` (`UComposableCameraInstance`, `UComposableCameraPatchInstance`, `UComposableCameraLevelSequenceComponent`, `UComposableCameraMixingCameraNode`, `UComposableCameraPathGuidedTransition`) must forward `Evaluator->AddReferencedObjects(Collector)`.
6. Runtime camera, patch, Sequencer, mixing, and path-guided transition evaluation never calls `World->SpawnActor<AComposableCameraCameraBase>`.
7. `BeginDestroy()` never calls `AActor::Destroy()` or mutates render/material state; deterministic teardown uses `OnTeardown()` / `OnTransitionRetired()`.
8. Hot paths (PCM, ContextStack, Director, EvaluationTree, Node tick, Patch apply, Sequencer eval, ShotSolver, Mesh query) must not allocate, call `LoadSynchronous`, or pass `FComposableCameraPose` by value.
9. In-place Modifier ownership is property-local `(ExactNodeClass, PropertyName)`; exit bindings stay alive until lower layers are restored and node pin ownership is unregistered.
10. Runtime data-block writes validate both `SlotShapes` (exact `PinType` + `UScriptStruct*` identity) and byte bounds; Actor/Object references never reconstruct from raw bytes.
11. Cooked runtime asset arrays are authoritative; `EditorGraph` is `#if WITH_EDITORONLY_DATA` persisted visual state hydrated via `TemplateGuid`.
12. All `UObject` member/UPROPERTY fields use `TObjectPtr<T>`; all runtime logs use `LogComposableCameraSystem`.
13. Mesh authoring geometry is durable storage-actor-local source; Mesh queries are read-only and never build acceleration structures on query; Mesh Layer cleanup removes exact owned instances by `(StorageActor, LayerGuid)`.
