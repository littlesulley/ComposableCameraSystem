# Bug Log

## 2026-09-28 - Custom Modifier FOV addition lost to first pin refresh

- Symptom: `CM_Level_1` appeared ACTIVE but `CM_FieldOfViewAddition` had no
  visible effect on the FOV of camera type `CCCC`.
- Trigger / repro: expose the `FieldOfView` pin on `CCCC`, supply 120 through
  the activation K2 node, register `CM_Level_1` with its Custom Modifier Class
  adding 20, then evaluate the camera in PIE. Expected 140; observed 120.
- Why it happens: node initialization resolves the K2 parameter to 120, then
  the Custom callback changes the node property once. The first `TickNode`
  resolves the same parameter again before the FOV node writes its pose.
- Root cause: Custom callbacks did not register ownership of the pin-backed
  properties they changed; generic Node Type modifiers already did.
- Touched files: `Source/ComposableCameraSystem/Public/Nodes/ComposableCameraCameraNodeBase.h`,
  `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraCameraNodeBase.cpp`,
  `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierBase.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraModifierPropertyOverrideTests.cpp`,
  `Docs/DesignDoc.md`, `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`,
  `Docs/BugLog.md`.
- Fix: after the one-shot callback, compare pin-backed properties with their
  pre-callback values and register only changed non-wired pins as Modifier-owned.
  Untouched and wired pins continue to refresh normally. Wired sources are
  excluded because BeginPlay compute output may not exist at callback time.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Modifiers.Custom.PreservesChangedFov`.
  Compile and run it in Rider or Visual Studio / the editor; shell execution is
  prohibited by project instructions.
- How to avoid: test custom callback writes against both activation parameter
  slots and node defaults, including the first node tick, untouched pins, and
  wired inputs whose sources run after the callback.
- Possible conflicts: a Custom callback that intentionally changes a pin-backed
  property once and then expects later graph/K2 updates to overwrite it now
  retains its one-shot result until camera reactivation. Wired pins and non-pin
  effects remain unchanged.

## 2026-09-27 - Action duration regression test changed CDO after class initialization

- Symptom: `NonPositiveDurationRejected` failed its zero-duration,
  negative-duration, and empty-PCM assertions while other Action tests passed.
- Trigger / repro: run `System.Engine.ComposableCameraSystem.Actions` in the
  editor after compiling the Action asset changes. The test temporarily writes
  `Duration` on `UComposableCameraActionBase`'s CDO before calling
  `AddCameraAction` for that same class.
- Why it happens: the temporary CDO mutation did not yield the intended
  Duration on newly constructed Action instances; registration correctly
  checked each instance's actual value, which remained positive.
- Root cause: the regression fixture modeled authored class defaults by
  mutating an already initialized CDO instead of declaring test classes with
  those defaults.
- Touched files: `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTestObjects.h`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraActionTests.cpp`,
  `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: use dedicated test Action classes with zero, negative, and
  Condition-only zero Duration defaults. Keep the runtime registration guard.
- Regression-test name: `System.Engine.ComposableCameraSystem.Actions.NonPositiveDurationRejected`.
  Compile in Rider or Visual Studio, restart the editor, then rerun it.
- Avoid next time: test class-based creation with real fixture class defaults;
  do not mutate a CDO at runtime to simulate authored defaults.
- Possible conflicts: test-only reflected classes add UHT types but do not
  change Action runtime API or other plugin modules.

## 2026-09-27 - Action instances could not receive caller context

- Symptom: one Action Blueprint needed many subclasses for different defaults;
  a call site could not pass a live Actor or other context value into its logic.
- Trigger / repro: create a Blueprint Action that calculates direction toward a
  target Actor; add it from Blueprint. The class-only AddAction node offers no
  input for the target, so the Action cannot receive the call site's Actor.
- Why it happens: PCM created an Action directly from its class defaults and
  registered it before any caller values could be applied.
- Root cause: Action authoring had no reusable asset template or typed parameter
  transport at activation.
- Touched files: `Source/ComposableCameraSystem/Public/DataAssets/ComposableCameraActionTypeAsset.h`,
  `Source/ComposableCameraSystem/Private/DataAssets/ComposableCameraActionTypeAsset.cpp`,
  `Source/ComposableCameraSystem/Public/Core/ComposableCameraPlayerCameraManager.h`,
  `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`,
  `Source/ComposableCameraSystem/Public/Utils/ComposableCameraBlueprintLibrary.h`,
  `Source/ComposableCameraSystem/Private/Utils/ComposableCameraBlueprintLibrary.cpp`,
  `Source/ComposableCameraSystemUncookedOnly/Public/K2Node_AddCameraAction.h`,
  `Source/ComposableCameraSystemUncookedOnly/Private/K2Node_AddCameraAction.cpp`,
  `Source/ComposableCameraSystemEditor/{Public,Private}/Factories/ComposableCameraActionTypeAssetFactory.*`,
  `Source/ComposableCameraSystemEditor/{Public,Private}/AssetTools/AssetDefinition_ComposableCameraActionTypeAsset.*`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraActionTests.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTestObjects.h`,
  `Docs/DesignDoc.md`, `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`,
  `Docs/ExecutionFlowExamples.md`, `Docs/BugLog.md`.
- Fix: add an Action Type Asset with an instanced Action template; duplicate it
  per activation and apply only connected typed K2 inputs before PCM registration.
  Return the instance as a handle for exact-instance Blueprint removal.
- Regression-test name: `System.Engine.ComposableCameraSystem.Actions.AssetParameters`.
  IDE manual check: create an Action Type Asset with a Blueprint Action template,
  connect an Actor pin on Add Camera Action, compile the calling Blueprint, and
  verify `OnExecute` reads that Actor. Run after a full editor restart.
- Avoid next time: separate reusable behavior from per-call inputs at the
  activation boundary; keep template state immutable during execution.
- Possible conflicts: existing class-based AddAction remains; asset-backed
  Actions are separate instances and may share one Blueprint class. The K2
  node exposes only editable Blueprint-visible subclass fields; unconnected
  inputs retain template defaults.

## 2026-09-27 - Action Condition used previous blended PCM pose

- Symptom: MoveTo, RotateTo, or ResetPitch could expire while the executing
  camera had not reached its target. During a blend, the rendered pose could
  reach the target through cancellation between source and target cameras;
  the view then moved away again after the Action was removed.
- Trigger / repro: blend a source camera at X=-50 with a target camera whose
  MoveTo Action leaves it at X=+50. At blend weight 0.5, the PCM output is X=0.
  Set MoveTo target X=0; on the next update it expired although its camera was
  still at X=+50.
- Why it happens: PCM called `OnCanExecute` before evaluation using the prior
  frame's final blended `CurrentCameraPose`, while `OnExecute` mutated the
  camera-local pose inside its own tick.
- Root cause: Condition and execution observed different pose domains.
- Touched files: `Source/ComposableCameraSystem/Public/Actions/ComposableCameraActionBase.h`,
  `Source/ComposableCameraSystem/Private/Actions/ComposableCameraActionBase.cpp`,
  `Source/ComposableCameraSystem/Public/Cameras/ComposableCameraCameraBase.h`,
  `Source/ComposableCameraSystem/Private/Cameras/ComposableCameraCameraBase.cpp`,
  `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraActionTests.cpp`,
  `Docs/DesignDoc.md`, `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`,
  `Docs/BugLog.md`.
- Fix: keep time/manual expiration in the PCM; run pose-dependent Condition at
  the Action's camera-local execution hook. The running camera owns the global
  completion decision when source and target cameras both execute a persistent
  Action; a current-camera-only Action uses its bound camera.
- Regression-test name: `System.Engine.ComposableCameraSystem.Actions.ConditionUsesLocalPose`.
- Avoid next time: evaluate completion in the same pose domain and pipeline
  stage as the behavior being completed.
- Possible conflicts: Blueprint Condition callbacks now run at a matching
  camera hook rather than before evaluation; Actions without a matching hook
  no longer expire through Condition alone. Current-camera-only Actions use
  their original camera during a blend. Time and manual channels retain their
  PCM update timing.

## 2026-09-27 - Non-positive Action duration still executed once

- Symptom: an Action configured with Duration expiration and Duration <= 0 was
  accepted and could execute on its first PCM update, despite the authored
  property contract saying it would not be added.
- Trigger / repro: set a Blueprint Action class default Duration to zero or a
  negative value with the Duration bit enabled; call AddAction; update the PCM.
- Why it happens: AddCameraAction did not validate Duration, and OnCanExecute
  returned the previous `bCanExecuteDuration` value before marking it false.
- Root cause: registration and execution lacked a non-positive duration guard.
- Touched files: `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`,
  `Source/ComposableCameraSystem/Private/Actions/ComposableCameraActionBase.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraActionTests.cpp`,
  `Docs/DesignDoc.md`, `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: reject invalid Duration-enabled actions at registration and reject a
  later invalid runtime duration before execution.
- Regression-test name: `System.Engine.ComposableCameraSystem.Actions.NonPositiveDurationRejected`.
- Avoid next time: validate authored lifetime constraints both at registration
  and at the point of execution when C++ can change them later.
- Possible conflicts: only Duration-enabled actions with non-positive values
  change behavior; Instant, Manual, and Condition-only actions keep their
  existing frame-based lifetime semantics.

## 2026-09-27 - Viewport Debug Panel content crossed screen height

- Symptom: the panel border stopped at viewport bottom, but a tall region
  could keep drawing its own border or rows below it. Later regions disappeared.
- Trigger / repro: enable `CCS.Debug.Panel 1` in a short PIE viewport with
  enough Running Camera nodes, Modifier candidates, or warnings to exceed
  available height. Check pages at `CCS.Debug.Panel.Width 0.32` and `0.60`.
- Why it happens: the old layout clamped only outer `PanelH`. Region drawing
  still used unbounded estimated heights, and Legend rows ignored body height.
- Root cause: no viewport-height budget was applied to region placement.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraDebugPanel.cpp`
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraDebugPanel.h`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: compact shared row spacing, pack whole regions into height-limited
  pages, cap an oversized region to remaining height, and bound Legend rows.
  `CCS.Debug.Panel.Page` selects a zero-based page; footer reports clipping.
- Regression-test name: `ComposableCameraSystem.DebugPanel.ViewportHeightPaging.PIEVisual`.
- Test blocker: current automation has no stable PIE viewport Canvas capture or
  pixel-boundary assertion for this overlay. Project rules also prohibit shell
  editor runs. Compile in Rider or Visual Studio; in PIE, resize viewport to
  720p and shorter, fill Running Camera and Modifier regions, switch pages,
  and confirm no region border or text crosses the panel/screen bottom.
- Avoid next time: estimate region heights and enforce the same viewport
  budget in the draw pass; every structured renderer must honor body height.
- Possible conflicts: debug overlay only. Page selection changes what is
  visible on short viewports; camera evaluation and editor graph are unchanged.

## 2026-07-30 - Immediate in-place Modifier exit skipped lower-layer restoration

- Symptom: `ImmediateTransitions` failed both null-transition and
  zero-duration exit assertions. The node retained the active Modifier value
  instead of restoring its baseline/lower pin value on the next evaluation.
- Trigger / repro: activate a `ModifyExistingInstance` Float override, evaluate
  it once, reconcile to an empty effective Modifier set with either no
  transition or a transition whose Duration is zero, then tick the camera.
- Why it happens: `StartExitTransition` marked the property binding
  `bPendingRemoval`, expecting `ApplyForNode` to call `ReleaseProperty`.
  `ReconcileNode` then removed every pending binding immediately, before the
  node evaluation phase could restore the lower layer and unregister override
  ownership.
- Root cause: reconciliation cleanup treated a zero-time normal runtime exit
  like the synchronous camera-construction `bImmediate` path. Pending removal
  was interpreted as dead state instead of required release work.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierRuntimeState.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraModifierPropertyOverrideTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: prune pending bindings inside `ReconcileNode` only for the
  camera-construction `bImmediate` path, after it synchronously calls
  `ApplyProperty`. Normal null/zero-duration exits retain the binding until
  `ApplyForNode` calls `ReleaseProperty`, restores the live lower layer,
  unregisters ownership, and then removes the completed binding.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Modifiers.InPlace.TransitionMatrix.ImmediateTransitions`.
- Test blocker: project rules prohibit Codex from launching Unreal automation
  from the shell. Recompile in Rider or Visual Studio, then rerun the test in
  Unreal Editor.
- Avoid next time: distinguish pending cleanup from completed cleanup. Any
  state whose removal owns restoration/unregistration work must survive until
  that work has run.
- Possible conflicts: initial camera construction still applies and removes
  immediate bindings synchronously. Timed exits, interrupted transitions,
  live K2/wire lower values, Evaluation Tree structure, and camera lifecycle
  are unchanged.

## 2026-07-28 - Structured Modifier panel overlaps proportional-font columns

- Symptom: the runtime Debug Panel's Modifier section overlapped `Camera Tags`
  with its value, crowded Scope against Blend, clipped long transition class
  names, repeated a redundant Fields row, and mixed title-case labels with
  lowercase count/status text.
- Trigger / repro: enable `CCS.Debug.Panel 1` in PIE with several registered
  Modifiers, including Reactivate and In-Place candidates, then inspect the
  Modifier section at normal panel widths.
- Why it happens: `Camera Tags` used a fixed 74-pixel label width, while Scope
  and Blend were forced into a single row split at 61 percent. Unreal's
  proportional debug font exceeded those assumptions. Reactivate blend text
  also printed the full `Composable Camera ... Transition` class name.
- Root cause: the first structured layout treated variable-width Canvas text
  like fixed-width columns and spent horizontal space on information already
  represented by the target-Node group.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraDebugPanel.cpp`
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraDebugPanel.h`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: measure label widths in pixels and add an explicit gap; fold compact
  Scope into the Modifier identity row and give Blend a full-width row; remove
  Fields storage/rendering; shorten common transition class names to their
  meaningful type; apply one shared right-side safety inset to counts,
  Priority/Mode, and Blend; normalize visible headings, counts, placeholders,
  and status text to title case.
- Regression-test name:
  `ComposableCameraSystem.DebugPanel.ModifierStructuredLayout.PIEVisual`.
- Test blocker: proportional-font clipping and overlap depend on live
  `UCanvas`, font metrics, viewport DPI, and panel width. No existing
  automation harness renders the DebugDrawService panel to a deterministic
  image. Verify in PIE after IDE compilation at
  `CCS.Debug.Panel.Width 0.32`, `0.40`, and `0.60`.
- Avoid next time: Canvas key/value layouts must measure actual font width and
  reserve a visible gap. Do not split two unbounded user-authored values across
  one row unless both columns have compact bounded representations.
- Possible conflicts: none. This changes only panel snapshot strings and
  drawing layout while the panel is enabled; Modifier selection, transitions,
  camera evaluation, and lifecycle are untouched.

## 2026-07-27 - In-place struct interpolation used invalid LWC reflection access

- Symptom: Editor compilation failed with C2039/C2672 because
  `StaticStruct` was not a member of `FVector2D`, `FVector`, `FVector4`,
  `FRotator`, `FTransform`, or `FLinearColor`.
- Trigger / repro: compile the in-place Modifier struct interpolation helpers
  for the UE5.6 Editor target.
- Why it happens: the generic read/write helpers called `T::StaticStruct()`.
  UE5.6 LWC math names are aliases of `UE::Math` templates and do not expose
  reflected type access as a member function.
- Root cause: reflected built-in structs and user-defined USTRUCTs were treated
  as though they shared one member-access convention.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Nodes/ComposableCameraCameraNodeBase.h`
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierRuntimeState.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: both generic struct read and write helpers now compare against
  `TBaseStructure<T>::Get()`, matching the existing continuous-type classifier
  and UE5.6's built-in-struct reflection API. Node-local explicit pin readers
  use the same accessor for LWC types, while LinearColor lower-layer reads
  reuse the generic Struct-slot copy path.
- Regression-test name:
  `ComposableCameraSystem UE5.6 non-unity compile: in-place LWC struct reflection`
  plus
  `System.Engine.ComposableCameraSystem.Modifiers.InPlace.TransitionsLivePinValues`.
- Test blocker: the failure occurs before automation modules load. Project
  rules prohibit command-line UBT, so verification requires another full
  Editor-target build in Rider or Visual Studio.
- Avoid next time: use `TBaseStructure<T>::Get()` in generic code instantiated
  with UE built-in math/color structs. Reserve `T::StaticStruct()` assumptions
  for constrained user-defined USTRUCT types.
- Possible conflicts: none. Runtime type checks and copied values are unchanged;
  only the valid UE5.6 reflection accessor changed.

## 2026-07-27 - Modifier blendability classifier dereferenced null properties

- Symptom: a caller passing an unresolved/null reflected property to
  `IsNodePropertyContinuouslyBlendable` could crash.
- Trigger / repro: call
  `UComposableCameraModifierBase::IsNodePropertyContinuouslyBlendable(nullptr)`.
- Why it happens: the classifier called `Property->IsA` before validating its
  input.
- Root cause: the new public helper omitted the null contract already used by
  the neighboring `IsNodePropertyOverridable` helper.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierBase.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraModifierPropertyOverrideTests.cpp`
  - `Docs/BugLog.md`
- Fix: return false for null before inspecting numeric or struct types.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Modifiers.InPlace.ApplyModeCompatibility`
  (`Null properties are not continuously blendable` assertion).
- Test blocker: automation was updated, but project rules prohibit launching
  Unreal Editor tests from shell. Run it after the IDE build succeeds.
- Avoid next time: reflection classifier helpers must treat null as unsupported,
  matching Unreal's `CastField` behavior and neighboring eligibility APIs.
- Possible conflicts: none. Valid property classification is unchanged.

## 2026-07-27 - In-place Modifier reflection helpers failed UE5.6 compilation

- Symptom: Editor compilation failed with C2039 for
  `FNumericProperty::IsUnsigned` and C2672/C2737 for every struct call to
  `ResolveStructEndpoint`.
- Trigger / repro: compile the new in-place Modifier implementation for the
  UE5.6 Editor target.
- Why it happens: the integer reader used a numeric-property query that is not
  part of UE5.6's `FNumericProperty` API. The struct endpoint helper also
  accepted only `UComposableCameraCameraNodeBase*`, while its valid snapshot
  and template inputs were stored as the wider `UObject*` type.
- Root cause: both reflection helpers were written against narrower, assumed
  APIs instead of the types already used by this plugin's UE5.6 reflection
  paths.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Nodes/ComposableCameraCameraNodeBase.h`
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierRuntimeState.cpp`
  - `Docs/BugLog.md`
- Fix: read integer-backed enum values through
  `GetSignedIntPropertyValue`, matching the existing parameter extraction
  implementation. Widen the read-only struct endpoint container to
  `const UObject*`; no cast or runtime behavior change is required.
- Regression-test name:
  `ComposableCameraSystem UE5.6 non-unity compile: in-place Modifier reflection helpers`.
- Test blocker: both failures occur before automation modules load. Project
  rules prohibit command-line UBT, so verification requires another full
  Editor-target build in Rider or Visual Studio.
- Avoid next time: reuse reflection APIs already compiled in the target engine
  version. Helper container parameters should match the widest valid owner type
  consumed by `FProperty::ContainerPtrToValuePtr`.
- Possible conflicts: none expected. Integer conversion keeps the existing
  canonical signed `int64` pin representation. Struct reads still operate on
  the same node snapshot/template UObjects.

## 2026-07-22 - Nested Mesh Layer replaced instead of suspending outer Layer

- Symptom: entering an inner painted Layer removed the outer Layer's Camera
  Type and every Modifier even while the player was still inside the outer
  shape. Exiting the inner Layer could not resume the original outer camera.
- Trigger / repro: paint overlapping red and yellow Layers, give both Profiles
  camera effects, walk red -> overlap -> red -> outside.
- Why it happens: the ray query returned one winning Layer and the subsystem
  stored one Profile, one Modifier array, and one Mesh Context per player.
  A same-surface Priority winner therefore replaced the complete previous
  scope.
- Root cause: Layer was modeled as an exclusive selector instead of an
  irregular Trigger scope with independent enter/exit lifetime.
- Touched files:
  - `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceTypes.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceTypes.cpp`
  - `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceStorageActor.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceStorageActor.cpp`
  - `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshWorldSubsystem.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshProfileState.h`
  - `Source/ComposableCameraSystem/Public/Core/ComposableCameraPlayerCameraManager.h`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`
  - `Source/ComposableCameraSystem/Public/Core/ComposableCameraContextStack.h`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraContextStack.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerModeToolkit.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraMeshProfileCustomization.cpp`
  - Mesh runtime/editor automation tests and design documents.
- Fix: remove numeric Layer Priority. Query every enabled Layer on the nearest
  surface and reconcile an active set keyed by storage actor plus Layer GUID.
  Every active Layer owns its Modifier instances. Every Camera-bearing Layer
  pushes a unique temporary Context whose readable hint contains Layer name and
  GUID. Inner exit pops only its Context, restoring the original outer camera;
  final outer exit restores gameplay. A Camera-less Layer leaves the lower
  camera active. Active pop also refreshes ModifierManager selection without
  rebuilding the resumed camera, preventing removed duplicated assets from
  remaining strongly referenced. Editor overlap color now follows
  top-to-bottom list order.
- Regression-test names:
  - `System.Engine.ComposableCameraSystem.MeshCamera.SurfaceLayerSet`
  - `ComposableCameraSystem.MeshCamera.LayerCameraContextOwnershipPolicy`
  - `ComposableCameraSystem.MeshCamera.LayerExitModifierRefreshPolicy`
  - `System.Engine.ComposableCameraSystem.ContextStack.NestedTemporaryContextsRestoreInOrder`
  - `ComposableCameraSystem.Editor.MeshCamera.ResolvedVisualization`
  - `ComposableCameraSystem.Editor.MeshCamera.ProfileDetailsLayout`
- Test coverage: pure tests cover same-surface active-set collection, nearest
  floor isolation, per-Layer Context ownership, Modifier refresh policy, list
  order rendering, and hidden manual Context Name. Full red -> yellow -> red ->
  gameplay camera-instance restoration requires an IDE-built PIE smoke test.
- Avoid next time: keep spatial membership separate from effect conflict
  resolution. Never collapse overlapping Trigger-like scopes before their
  independent exit events have been derived.
- Possible conflicts: saved Priority values are intentionally discarded after
  the reflected field removal. Mesh Profile Context Name remains in the
  shared row schema but is hidden and ignored. This entry supersedes the old
  Priority-winner behavior recorded by the 2026-07-20 overlay bug.

## 2026-07-22 - PIE exit released Scene with Mesh preview component still registered

- Symptom: after enabling `Show Mesh Camera Layers` during PIE, stopping PIE
  triggered an ensure/crash in `FScene::Release` from
  `UWorld::FinishDestroy` during garbage collection.
- Trigger / repro: start PIE, enable Show Mesh Camera Layers, then stop PIE
  while the read-only Layer overlay is visible.
- Why it happens: PIE preview meshes live in ownerless transient
  `ULineBatchComponent`s held by `TStrongObjectPtr`. Cleanup depended on the
  next core-ticker scan noticing that the PIE storage actor/world disappeared.
  `EndPlayMap` can proceed directly to world/scene teardown and GC without that
  later scan.
- Root cause: the preview component lifetime was coupled to polling after world
  disappearance instead of UE's pre-PIE-teardown lifecycle boundary. The
  strong reference kept a registered primitive alive while its `FScene` was
  being released.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/ExecutionFlowExamples.md`
  - `Docs/BugLog.md`
- Fix: stop creating editor-owned components. Preview now submits each storage
  mesh under a unique non-zero BatchID to the PIE world's own
  `WorldPersistent` LineBatcher, and cleanup calls `ClearBatch`. Also bind
  `PrePIEEnded` to clear all CCS batches and reject new work before
  `EndPlayMap`; `PostPIEStarted` re-enables routing for the next session.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewWorldRouting`.
- Test coverage: automation verifies requested PIE rendering is rejected while
  teardown is active. Full `PrePIEEnded -> EndPlayMap -> FScene::Release`
  ordering requires an IDE-built PIE smoke test; project rules prohibit
  launching Unreal Editor automation from shell.
- Avoid next time: prefer world-owned rendering services for PIE overlays. Any
  editor-owned `UPrimitiveComponent` registered with a PIE world must still be
  destroyed on `PrePIEEnded`, never after weak world keys expire or during GC.
- Possible conflicts: Show remains logically enabled across PIE sessions. Its
  Level Editor preview stays active; only PIE batches are removed at
  pre-end and rebuilt after the next `PostPIEStarted`.

## 2026-07-21 - Mesh Profile exit could not restore gameplay camera

- Symptom: after the player left every Mesh Layer, the Mesh Profile camera
  remained active instead of returning to the normal gameplay camera.
- Trigger / repro: start with a gameplay camera, enter a Layer whose Profile
  has a Camera Type and uses `ContextName=None` or a Context already on the
  stack, then leave all Layers.
- Why it happens: those activations replaced the camera inside an externally
  owned Context. Mesh recorded no `OwnedCameraContextName`, so exit removed
  Modifiers and called `OnModifierChanged()` on the still-running Mesh camera.
  The previous same-Context camera/tree may already have been destroyed.
- Root cause: reversible Layer lifetime was implemented with destructive
  same-Context activation; Context ownership depended on whether the authored
  name happened to be absent before entry.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Core/ComposableCameraContextStack.h`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraContextStack.cpp`
  - `Source/ComposableCameraSystem/Public/Core/ComposableCameraPlayerCameraManager.h`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`
  - `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshWorldSubsystem.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshProfileState.h`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraContextStackTests.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshProfileTests.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraMeshProfileCustomization.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/ExecutionFlowExamples.md`
  - `Docs/BugLog.md`
- Fix: the first Camera-bearing Profile now pushes a unique caller-owned
  temporary Context above the current gameplay Context. Nested Camera Profiles
  reuse it. Final Camera-Layer exit pops it and resumes the untouched lower
  camera tree. The PCM transaction captures the gameplay Director before the
  push, preserving the entry reference-source transition. Mesh forces the
  scoped camera non-transient, and failed camera construction rolls back the
  empty Context immediately.
- Regression-test names:
  `System.Engine.ComposableCameraSystem.ContextStack.TemporaryContextRestoresPrevious`
  and
  `ComposableCameraSystem.MeshCamera.ProfileCameraContextOwnershipPolicy`.
- Test coverage: automation verifies unique temporary push/pop preserves the
  original Director and verifies first-entry/reuse/exit ownership policy. Full
  camera-actor pointer restoration still needs an IDE-built PIE smoke test:
  Gameplay A -> Mesh B -> no Layer must return to A with original node state.
- Avoid next time: any scoped feature that must restore prior camera state must
  own a separate Context. Never treat a cached old camera pointer or an
  external Context as a reversible override.
- Possible conflicts: while Mesh Camera is active,
  `GetActiveContextName()` reports its generated internal temporary name.
  Mesh treats the authored Context Name as a logical/debug hint and ignores
  transient lifetime fields because Layer presence is authoritative. Normal
  DataTable activation keeps existing Context/ActivationParams semantics.

## 2026-07-21 - Show Mesh Camera Layers did not render in PIE

- Symptom: `Show Mesh Camera Layers` displayed filled Layer colors in the
  Level Editor viewport but not in the PIE game viewport.
- Trigger / repro: enable Show before or during PIE and inspect the same painted
  floor through the PIE viewport.
- Why it happens: the preview existed only in
  `FComposableCameraMeshLayerPreviewEdMode::Render()`. Editor-mode rendering
  receives the editor world and is not called by the PIE GameViewport.
- Root cause: preview visibility was modeled as one editor-mode render callback
  instead of one logical Show state with per-world rendering backends.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/ExecutionFlowExamples.md`
  - `Docs/BugLog.md`
- Fix: Show now owns an independent preview-request flag. For each PIE storage
  actor, the editor module converts the same resolved non-stacking cells into a
  unique batch on that PIE world's persistent LineBatcher. Meshes submit once;
  a ticker handles already-running PIE, multiple PIE worlds, transform changes,
  streaming removal, and deterministic pre-PIE-end cleanup.
- Regression-test names:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewWorldRouting` and
  `ComposableCameraSystem.Editor.MeshCamera.ResolvedVisualization`.
- Test coverage: automation verifies routing accepts only requested PIE worlds
  and verifies PIE mesh generation emits one quad per already-resolved winning
  cell. Actual GameViewport rendering cannot be asserted by headless
  automation. After IDE compilation: toggle Show before/during PIE, test SIE,
  stop/restart PIE, and confirm overlays appear/disappear without stale color.
- Avoid next time: viewport tools spanning Editor and PIE need explicit world
  routing. Reuse resolved visualization data, but give each viewport family a
  renderer that actually participates in its scene.
- Possible conflicts: PIE geometry uses the world LineBatcher because attaching
  a render component to the hidden storage actor would suppress it. BatchIDs
  isolate CCS cleanup from unrelated debug drawing. The implementation lives in
  the Editor module and is absent from Shipping builds.

## 2026-07-21 - Editor exit accessed destroyed Level Editor mode tools

- Symptom: closing Unreal Editor emitted an ensure from
  `GLevelEditorModeTools()` at `UnrealEdGlobals.cpp:119`.
- Trigger / repro: load the CCS editor module, then exit Unreal Editor. Module
  shutdown called `FComposableCameraMeshLayerTool::Unregister()` after UE had
  destroyed its global Level Editor mode manager.
- Why it happens: `Unregister()` queried the active mesh edit/preview modes
  unconditionally. `GLevelEditorModeTools()` treats a missing singleton as an
  early-startup access, emits an ensure, and creates a replacement manager even
  when the real cause is late shutdown.
- Root cause: mesh mode cleanup assumed module shutdown always happened while
  the global Level Editor mode manager was alive.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: active-state callbacks return false after engine exit is requested, and
  edit/preview toggle commands become no-ops. `Unregister()` therefore skips
  mode-manager access during engine teardown while retaining normal hot-unload
  cleanup before exit.
- Regression-test name:
  `ComposableCameraSystem Editor Mesh Layer shutdown lifecycle smoke test`.
- Test blocker: automation cannot safely request full engine exit, wait until
  UE destroys the global mode-manager singleton, then continue inside the same
  test process. After IDE compilation, open the editor and exit; verify no
  `UnrealEdGlobals.cpp:119` ensure appears.
- Avoid next time: any editor shutdown path that touches
  `GLevelEditorModeTools()` must first reject `IsEngineExitRequested()`.
- Possible conflicts: none expected. Normal edit/preview toggling and module
  hot-unload before engine exit keep existing behavior.

## 2026-07-21 - Stray identifier broke PCM compilation

- Symptom: Editor compilation failed with C2065 for undeclared identifier
  `ibin`, followed by C2146 before `DesiredView`.
- Trigger / repro: compile `ComposableCameraPlayerCameraManager.cpp` with the
  stray token appended after the aspect-ratio constraint block.
- Why it happens: C++ parsed `ibin` as an identifier between the closing brace
  and the following statement, corrupting the function grammar.
- Root cause: an accidental text fragment remained after an earlier edit.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`
  - `Docs/BugLog.md`
- Fix: remove the stray `ibin` token. Camera pose, aspect-ratio, and
  post-process behavior remain unchanged.
- Regression-test name:
  `ComposableCameraSystem non-unity compile: PCM stray-token hygiene`.
- Test blocker: the failure occurs during C++ compilation before automation can
  load, and project rules prohibit command-line UBT. Verify through the next
  Rider or Visual Studio Editor-target build.
- Avoid next time: inspect the complete edited statement boundary and run the
  IDE compiler before treating a multi-file change as verified.
- Possible conflicts: none. This is syntax-only cleanup.

## 2026-07-20 - Mesh Profile Context was free text and Camera row was duplicated

- Symptom: Mesh Profile `Context Name` rendered as a free-text FName field,
  and the Camera category ended with an extra `Camera` struct field after all
  intended Camera properties.
- Trigger / repro: open any `ComposableCameraMeshProfile` asset in Details.
- Why it happens: the shared parameter row's ContextName property had no
  `GetOptions` metadata. The Profile class customization re-added the parent
  Camera property even though `ShowOnlyInnerProperties` already flattened it.
- Root cause: the embedded row depended on default property rendering while the
  class customization also attempted to own its placement.
- Touched files:
  - `Source/ComposableCameraSystem/Public/DataAssets/ComposableCameraParameterTableRow.h`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraMeshProfileCustomization.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshProfileCustomizationTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: bind ContextName to the configured project Context list through native
  `GetOptions`; hide the parent Camera row and explicitly add its five children
  in the desired order.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ProfileDetailsLayout`.
- Test coverage: property-row generation verifies no visible Camera parent,
  all five Camera children, and dropdown values sourced from project Settings.
  Final spacing and labels still require an IDE-built Details-panel smoke test.
- Avoid next time: when a class customization flattens a struct, it must own the
  child rows explicitly and suppress the parent instead of mixing implicit and
  explicit placement.
- Possible conflicts: ContextName becomes constrained to configured Contexts in
  both DataTable rows and Mesh Profiles. Stored FName data and runtime
  activation behavior remain unchanged.

## 2026-07-20 - Expired Camera-only Mesh Profile could preserve owned Context

- Symptom: an Mesh Profile containing a Camera but no Modifier could leave
  its Profile-created Context on the stack after the Profile asset expired.
- Trigger / repro: enter a Layer whose Profile creates an explicit Context and
  has zero Modifier assets, unload the Profile source, allow GC, then tick the
  mesh subsystem outside that Layer.
- Why it happens: the unchanged-null fast path treated an empty Modifier
  instance array as proof that no Profile effects remained.
- Root cause: Profile residual state expanded from Modifier instances to
  Modifier instances plus owned Camera Context, but the weak-Profile cleanup
  predicate still modeled only the original Modifier-only layout.
- Touched files:
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshProfileState.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshProfileTests.cpp`
  - `Docs/BugLog.md`
- Fix: the fast path now requires both an empty Modifier instance array and no
  owned Camera Context when the resolved Profile is null.
- Regression-test name:
  `ComposableCameraSystem.MeshCamera.ExpiredCameraOnlyProfileCleanupGuard`.
- Test coverage: pure automation covers live Profile, empty null state,
  expired Camera-only state, and expired Modifier state. A PIE smoke test must
  still verify the actual Context pop after streamed-Level unload and GC.
- Avoid next time: every weak-source equality fast path must audit all applied
  runtime effects, not only the effect type that existed when the state struct
  was first introduced.
- Possible conflicts: none. Stable live Profiles keep the same zero-work fast
  path; only null state with a residual owned Context now performs cleanup.

## 2026-07-20 - Mesh edit mode showed a blank active-mode icon

- Symptom: after activating `Mesh Camera Layers Mode`, the Level Editor
  displayed its name but left the leading mode-icon slot blank.
- Trigger / repro: open `Tools > Edit Mesh Camera Layers`, then inspect the
  active-mode selector in the Level Editor toolbar.
- Why it happens: both mesh editor modes and their ToolMenus entries were
  registered with the default-constructed, unset `FSlateIcon`.
- Root cause: mode registration added labels and priorities but never connected
  the feature to a registered editor-style brush.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/ComposableCameraEditorStyle.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerToolSettingsTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: register normal and small mesh-mode brushes using the existing CCS
  camera SVG, then supply the shared icon to edit/preview mode registration and
  both Tools menu actions.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ModeIcon`.
- Test coverage: automation verifies the visible edit mode has a configured
  icon and that both normal and small brushes resolve from Slate style data.
  Final placement/scale still needs a Level Editor visual smoke test after the
  IDE build.
- Avoid next time: every visible `RegisterMode` call must receive a non-empty
  icon with both normal and small style resources.
- Possible conflicts: the mesh commands now use the existing CCS camera
  glyph. No mode activation, painting, preview, or runtime query behavior
  changes.

## 2026-07-20 - Visualization Layer resolver mixed int32 and enum returns

- Symptom: Editor compilation failed with C3487 in the authoring-visualization
  Layer resolver lambda.
- Trigger / repro: compile `ComposableCameraMeshLayerRendering.cpp` after
  adding GUID-to-Layer-index resolution.
- Why it happens: a lambda without an explicit return type must deduce one exact
  type from every return expression. Dereferencing the map returned `int32`,
  while `INDEX_NONE` retained its anonymous-enum type.
- Root cause: the resolver relied on implicit lambda return-type deduction for
  a sentinel whose declared type differs from the successful value type.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp`
  - `Docs/BugLog.md`
  - `Docs/TechDoc.md`
- Fix: declare the resolver lambda return type as `int32` explicitly.
- Regression-test name:
  `ComposableCameraSystemEditor non-unity compile: visualization resolver return-type hygiene`.
- Test blocker: C3487 occurs during C++ compilation before automation modules
  load, and project rules prohibit command-line UBT. Verify through the next
  full Editor-target rebuild in Rider or Visual Studio.
- Avoid next time: explicitly declare lambda return types when branches mix a
  typed value with legacy enum sentinels such as `INDEX_NONE`.
- Possible conflicts: none. Resolver values and runtime behavior are unchanged.

## 2026-07-20 - Mesh brush left gaps at collision-component seams

- Symptom: visible floor regions inside the brush sometimes could not be
  painted, leaving long gaps aligned with floor or Landscape component seams.
- Trigger / repro: paint while the brush overlaps two collision components
  that form one continuous floor surface.
- Why it happens: every projected ring hit was required to belong to the exact
  component hit at the brush center. Valid samples on an adjacent component
  were discarded, and the fan skipped triangles beside invalid samples.
- Root cause: collision-component identity was incorrectly treated as floor
  surface identity.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/ExecutionFlowExamples.md`
  - `Docs/BugLog.md`
- Fix: remove the component-identity gate. Projection distance, collision hit,
  and minimum floor normal remain required, allowing continuous floors made
  from multiple components.
- Regression-test name:
  `ComposableCameraSystem Editor Mesh Layer cross-component projection smoke test`.
- Test blocker: reproducing the bug requires a live Level viewport plus two
  separately colliding floor components. After IDE compilation, paint across a
  Landscape/component seam and confirm no seam-shaped gap remains.
- Avoid next time: use geometric continuity tests for surface painting; never
  infer one logical paint surface from one `UPrimitiveComponent` pointer.
- Possible conflicts: a projection can now continue onto an adjacent valid
  floor component inside the configured projection distance. Holes still fail
  when no compatible floor hit exists.

## 2026-07-20 - Mesh overlay accumulated color and ignored Layer Priority

- Symptom: repeated strokes made one Layer progressively darker, overlapping
  Layer colors mixed, and a lower-Priority Layer could remain visible over a
  higher-Priority Layer.
- Trigger / repro: repeatedly paint one location, then paint a second enabled
  Layer with a different Priority over the same surface.
- Why it happens: viewport rendering submitted every stored stamp triangle to
  a translucent material. Overdraw accumulated alpha, and draw order followed
  Layer-array order instead of resolving Priority.
- Root cause: durable query triangles were rendered directly even though their
  additive stamp representation is not a valid compositing representation.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewEdMode.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewEdMode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/ExecutionFlowExamples.md`
  - `Docs/BugLog.md`
- Fix: derive an anchor-local resolved visualization grid. Same-surface repeat
  coverage emits one cell, disabled Layers emit none, and the enabled Layer
  with greatest Priority owns each overlapping cell. Edit and Preview modes
  cache resolved data instead of rebuilding it every viewport frame.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ResolvedVisualization`.
- Test blocker: automation covers repeat de-duplication, Priority order
  independence, and Enable fallback. Perceived edge quality and transparency
  still require a Level viewport smoke test after IDE compilation.
- Avoid next time: never render additive authoring primitives directly when UX
  requires set-like paint coverage or winner-takes-all Layer semantics.
- Possible conflicts: visualization uses a 10-unit minimum cell size and may
  coarsen for very large document bounds. Durable authoring/runtime triangles
  and runtime query results remain unchanged.

## 2026-07-20 - Mesh toolkit mismatched FSpawnTabArgs declaration kind

- Symptom: Editor compilation failed with C4099 because `FSpawnTabArgs` was
  first declared as a class and later declared as a struct.
- Trigger / repro: compile the Editor target after adding the mesh toolkit's
  custom primary-tab spawn callback.
- Why it happens: MSVC tracks the class-key used by forward declarations, and
  this project treats the resulting warning as an error.
- Root cause: the mesh toolkit header used `struct FSpawnTabArgs`, while the
  existing Shot Editor and UE editor headers use `class FSpawnTabArgs`.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerModeToolkit.h`
  - `Docs/BugLog.md`
  - `Docs/TechDoc.md`
- Fix: use the canonical `class FSpawnTabArgs` forward declaration.
- Regression-test name:
  `ComposableCameraSystemEditor non-unity compile: tab-spawn declaration-kind hygiene`.
- Test blocker: C4099 occurs during C++ compilation before automation modules
  load, and project rules prohibit command-line UBT. Verify through the next
  full Editor-target rebuild in Rider or Visual Studio.
- Avoid next time: match UE's existing class-key exactly when forward-declaring
  engine types; search all project declarations before adding one.
- Possible conflicts: none. The type remains incomplete in the header and the
  callback signature is unchanged.

## 2026-07-19 - Closing the mesh edit tab left its mode rendering active

- Symptom: closing the `Edit Mesh Camera Layers` panel removed the UI, but
  painted Layer visualization remained in Level viewports.
- Trigger / repro: activate the mesh edit mode, paint or load Layer data,
  then close its primary mode tab with the tab close button.
- Why it happens: UE's world-centric mode-tab close removes the tab but does
  not automatically deactivate its legacy `FEdMode`. No viewport redraw was
  requested during the tool's exit path either.
- Root cause: toolkit-tab lifetime and edit-mode lifetime were treated as the
  same state without an explicit close bridge.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerModeToolkit.h`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerModeToolkit.cpp`
  - `Docs/BugLog.md`
- Fix: bind the primary tab's close callback to edit-mode deletion, guard exit
  against callback re-entry, and redraw Level viewports after exit.
- Regression-test name:
  `ComposableCameraSystem Editor Mesh Layer close-tab lifecycle smoke test`.
- Test blocker: reproducing a world-centric mode tab close requires a live
  Level Editor tab manager and registered `FEditorModeTools`; the headless
  automation harness cannot create that host reliably. After IDE compilation,
  open Edit, close its mode tab, and verify the overlay disappears immediately.
- Avoid next time: world-centric toolkit tab closure must explicitly define
  whether its owning legacy mode survives or exits.
- Possible conflicts: none expected. Programmatic mode exit uses the same
  callback but is suppressed by the exit re-entry guard.

## 2026-07-19 - Mesh preview command silently ignored active edit mode

- Symptom: `Show Mesh Camera Layers` sometimes appeared to do nothing and
  required repeated clicks.
- Trigger / repro: invoke Show while mesh edit mode is active, including the
  stale-active state left after closing its tab.
- Why it happens: preview toggle activated preview only when edit mode was
  already inactive. The active-edit branch performed no action.
- Root cause: mutual exclusion was encoded as a silent guard instead of a
  deterministic edit-to-preview transition.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp`
  - `Docs/BugLog.md`
- Fix: a preview-on request first deactivates edit mode, then activates preview
  and redraws Level viewports. A preview-off request deactivates and redraws.
- Regression-test name:
  `ComposableCameraSystem Editor Mesh Layer one-click preview transition smoke test`.
- Test blocker: command behavior depends on the global Level Editor mode stack
  and its registered mode factories. Verify after IDE compilation: activate
  Edit, click Show once, and confirm Edit closes while Preview becomes checked.
- Avoid next time: mutually exclusive mode commands must transition from every
  valid source state; never encode one source state as a no-op.
- Possible conflicts: switching Edit to Preview now triggers the existing dirty
  save prompt before Preview activates. This is intentional and prevents silent
  loss of transient edits.

## 2026-07-19 - Mesh editor mode had incomplete and shadowed toolkit types

- Symptom: Editor compilation failed with C2027 when `Enter()` called
  `Owner->GetToolkitHost()`, then C4458 because a local `DetailsView` hid
  `FModeToolkit::DetailsView`.
- Trigger / repro: compile the new mesh Layer editor mode as independent
  translation units with warnings treated as errors.
- Why it happens: `EdMode.h` only forward-declares `FEditorModeTools`, so
  dereferencing `Owner` requires `EditorModeManager.h`. The toolkit also chose
  the same name as a protected base-class member for its custom Details view.
- Root cause: implementation relied on transitive/unity include visibility and
  did not audit inherited member names.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerModeToolkit.cpp`
  - `Docs/BugLog.md`
- Fix: include `EditorModeManager.h` at the `FEditorModeTools` dereference site;
  rename the custom local widget to `LayerDetailsView`. Keep it separate from
  the base member because `FModeToolkit::Init` creates and replaces its own
  `DetailsView`.
- Regression-test name:
  `ComposableCameraSystemEditor non-unity compile: mesh mode include and shadowing hygiene`.
- Test blocker: both failures occur before automation modules load, and project
  rules prohibit command-line UBT. Verify through a full Editor-target rebuild
  in Rider or Visual Studio.
- Avoid next time: include defining headers where forward-declared types are
  dereferenced; check protected base members before naming toolkit locals.
- Possible conflicts: none. Changes affect compile-time visibility and a local
  identifier only; Tool layout, settings ownership, and save behavior remain
  unchanged.

## 2026-07-19 - Mesh storage field shadowed AActor Layers

- Symptom: Unreal Header Tool rejected
  `AComposableCameraMeshSurfaceStorageActor::Layers` because `AActor`
  already defines a member with that name.
- Trigger / repro: compile the Editor target after adding the mesh surface
  storage actor.
- Why it happens: UHT forbids a reflected member in a derived class from
  shadowing an inherited member, even when the base member is not used by the
  feature.
- Root cause: the new private `UPROPERTY` was named without auditing inherited
  `AActor` fields.
- Touched files:
  - `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceStorageActor.h`
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceStorageActor.cpp`
  - `Docs/BugLog.md`
- Fix: rename the serialized private field from `Layers` to
  `LayerDefinitions`; keep the public `GetLayers()` API unchanged.
- Regression-test name:
  `ComposableCameraSystemEditor non-unity compile: mesh storage inherited-name collision`.
- Test blocker: UHT fails before an automation module can load, and project
  rules prohibit command-line UBT. Verify with a full Editor-target rebuild in
  Rider or Visual Studio.
- Avoid next time: audit inherited reflected names before adding fields to
  `AActor` descendants; use domain-specific storage names.
- Possible conflicts: serialized property name changes, but this actor has not
  yet completed its first successful compile/save. No asset migration is
  required. Runtime query behavior and public tool API remain unchanged.

## 2026-07-19 - Expired mesh Profile weak pointer could preserve old modifiers

- Symptom: after a mesh storage Level unloads and its Profile becomes
  unreachable, a local player can keep the duplicated mesh Modifier set even
  though the next surface query returns no Profile.
- Trigger / repro: enter a painted mesh Layer, unload its owning streamed
  Level or Level Instance, allow GC to release the Profile source, then tick the
  mesh world subsystem.
- Why it happens: player state intentionally keeps Profile as a weak pointer.
  Once it expires, `State.Profile.Get()` and the new null Profile compare equal.
  The old early-return treated that as an unchanged null state without checking
  whether duplicated Modifier instances were still registered.
- Root cause: profile identity and applied modifier-instance lifetime were
  collapsed into one weak-pointer equality check.
- Touched files:
  - `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp`
  - `Docs/BugLog.md`
- Fix: null-profile equality may early-return only when the state's duplicated
  Modifier instance array is also empty. An expired source with live instances
  now enters replacement, removes the old set, and clears state.
- Regression-test name:
  `ComposableCameraSystem Mesh Profile streamed-Level unload smoke test`.
- Test blocker: reproducing weak source expiry requires a PIE world, a streamed
  Level lifecycle, forced GC, and a live CCS player camera manager. The focused
  pure surface-query automation test does not model those engine lifetimes, and
  project rules prohibit launching Unreal Editor automation from shell. Verify
  in PIE after IDE compilation by entering the Layer, unloading its Level,
  running GC, and checking that the PCM effective Modifier set is empty.
- Avoid next time: weak source identity cannot alone describe applied runtime
  state. Any null-equality fast path must also verify that owned runtime
  instances are empty.
- Possible conflicts: none expected. Stable non-null Profiles still use the
  same no-work fast path; only expired/null state with residual instances now
  performs cleanup.

## 2026-07-19 - Runtime Debug editor files relied on incomplete node types

- Symptom: editor compilation failed with C2061/C2665/C2511 around
  `ShowRuntimeDebugForNode`, then C2027/C2232 when Runtime Debug widgets called
  `NodeTemplate->GetClass()`.
- Trigger / repro: compile the Runtime Debug port as separate editor translation
  units, as done by the UE5.7 build that reported the failure.
- Why it happens: the toolkit header used
  `UComposableCameraNodeGraphNode*` without declaring that type. Two widget
  implementation files dereferenced `UComposableCameraCameraNodeBase` while
  seeing only its forward declaration through other headers.
- Root cause: new Runtime Debug code depended on incidental transitive/unity
  includes instead of declaring pointer-only types and including definitions at
  dereference sites.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Toolkits/ComposableCameraTypeAssetEditorToolkit.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/SComposableCameraGraphNode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Docs/BugLog.md`
- Fix: forward-declare `UComposableCameraNodeGraphNode` in the toolkit header;
  explicitly include `Nodes/ComposableCameraCameraNodeBase.h` in both widget
  implementation files before dereferencing `NodeTemplate`.
- Regression-test name: `ComposableCameraSystemEditor non-unity compile: Runtime Debug include completeness`.
- Test blocker: this failure occurs before an automation module can load.
  Project rules also prohibit command-line UBT. Verify by fully rebuilding the
  Editor target in Rider or Visual Studio with the affected files compiled as
  separate translation units.
- Avoid next time: forward-declare every pointer parameter named by a public
  header; include the defining header in each `.cpp` that dereferences an
  otherwise incomplete UObject type. Never rely on unity grouping.
- Possible conflicts: none. Only compile-time type visibility changes; runtime
  debug behavior and serialized data remain unchanged.

## 2026-07-18 - Collapsing Runtime Debug rows hides lower nodes

- Symptom: with all Runtime Debug items expanded, collapsing the first few rows
  from top to bottom makes lower node items disappear and leaves a large empty
  area in the panel.
- Trigger / repro: run PIE with many active nodes, expand every Runtime Debug
  item, then collapse them sequentially from the top. The second or third
  collapse exposes the stale blank region.
- Why it happens: `SExpandableArea` updates its own DesiredSize, but the owning
  virtualized `SListView` is not told that a generated variable-height row
  changed shape. It keeps expanded row heights and the old scroll range, so it
  does not generate lower rows for newly available space.
- Root cause: expansion state was persisted in `ExpandedNodes` without routing
  the row-shape change through the panel's list remeasurement policy.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SComposableCameraRuntimeDebugPanel.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimeDebugPanelTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: centralize variable-height list refresh, invoke it whenever a visible
  item expands or collapses, and reuse the existing one-shot post-rebuild pass.
  Both scroll range and lower-row virtualization are then recalculated.
- Regression-test name:
  `ComposableCameraSystem.Editor.Debug.RuntimeDebugPanel`.
- Test blocker: automation verifies that collapse schedules and consumes one
  remeasurement pass. Exact lower-row generation after sequential clicks needs
  a PIE visual smoke test after IDE compilation; project rules prohibit
  launching Unreal Editor automation from shell.
- Avoid next time: persisting child expansion state is insufficient inside a
  virtualized variable-height list; notify the owner whenever row shape changes.
- Possible conflicts: each actual visible expansion change adds one two-pass
  list refresh. Live value-only updates still do not rebuild rows every frame.

## 2026-07-18 - Pinning a runtime debug card moves it on high-DPI desktops

- Symptom: clicking Pin reuses the visible node debug card, but the resulting
  persistent window jumps to another screen position instead of staying put.
- Trigger / repro: use Windows display scaling above 100%, hover a runtime
  camera node, then click the card's Pin button.
- Why it happens: the tooltip host position is already a DPI-adjusted physical
  desktop coordinate. A normal `SWindow` defaults
  `AdjustInitialSizeAndPositionForDPIScale` to true and multiplies that captured
  position by the monitor DPI scale again.
- Root cause: the hover-to-window promotion mixed tooltip physical-screen
  coordinates with normal-window DPI-adjusted initialization semantics.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Editors/SComposableCameraGraphNode.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/SComposableCameraGraphNode.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraNodeRuntimeTooltipTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: construct the pinned native child with
  `AdjustInitialSizeAndPositionForDPIScale(false)`, matching UE5.6 tooltip-window
  coordinate semantics. Card identity and captured outer-window position stay
  unchanged.
- Regression-test name:
  `ComposableCameraSystem.Editor.Debug.NodeRuntimeTooltip`.
- Test blocker: automation verifies the pinned `SWindow` keeps the captured
  initial screen position. Exact OS placement across mixed-DPI monitors needs a
  PIE visual smoke test after IDE compilation; project rules prohibit launching
  Unreal Editor automation from shell.
- Avoid next time: when promoting popup content into another Slate window,
  audit whether the source coordinate is logical Slate space or physical desktop
  space before accepting `SWindow`'s default DPI adjustment.
- Possible conflicts: native-child ownership, title bar, card reuse, and manual
  movement remain unchanged. Only initial position conversion changes.

## 2026-07-18 - Runtime Debug navigation focus transition is too subtle

- Symptom: double-clicking an active graph node successfully scrolls to and
  expands its Runtime Debug item, but the visual transition is easy to miss.
- Trigger / repro: run PIE, double-click an active camera graph node, then watch
  the corresponding item in the left Runtime Debug panel.
- Why it happens: the focus effect only multiplied item content 30% toward the
  node color. Its 0.8-second `CubicOut` curve removed most contrast near the
  beginning, especially on dark editor themes and similarly colored cards.
- Root cause: navigation feedback relied on a short, low-contrast content tint
  without a dedicated background/foreground highlight layer.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SComposableCameraRuntimeDebugPanel.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimeDebugPanelTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: use a 1.25-second linear fade combining stronger content tint with a
  32%-opaque, hit-test-invisible whole-item node-color overlay. Explicitly jump
  the sequence to its start so repeated double-clicks replay full feedback.
- Regression-test name:
  `ComposableCameraSystem.Editor.Debug.RuntimeDebugPanel`.
- Test blocker: automation verifies that focus begins with overlay opacity at
  least 25%. Exact perceived contrast and timing require a PIE visual smoke test
  after IDE compilation; project rules prohibit launching Unreal Editor
  automation from shell.
- Avoid next time: navigation feedback needs a measurable contrast floor and a
  replay policy; animation-active state alone does not prove visibility.
- Possible conflicts: overlay sits above the card but is hit-test-invisible, so
  disclosure controls remain interactive. Selection remains disabled; no blue
  row state returns.

## 2026-07-18 - Runtime Debug initial expanded rows render incompletely

- Symptom: when Runtime Debug first becomes populated, some left-panel node
  items are clipped or missing content; one mouse-wheel step makes every item
  render completely.
- Trigger / repro: start PIE with Runtime Debug open and enough active nodes or
  parameters to produce multiple expanded variable-height rows. Observe the
  first populated frame before scrolling.
- Why it happens: `RequestListRefresh` performs the first row-generation pass
  before expanded rows containing wrapped text have stable width-dependent
  DesiredSize values. With unchanged membership, CCS requests no second layout.
  Mouse-wheel input incidentally calls the list's layout-refresh path.
- Root cause: the aggregate panel treated one list regeneration as sufficient
  for dynamically sized expanded rows.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SComposableCameraRuntimeDebugPanel.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimeDebugPanelTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: arm a post-rebuild flag for each non-empty membership/shape refresh.
  `OnItemsRebuilt` clears the flag first, then requests exactly one second
  layout pass so existing rows are measured again after their sizes stabilize.
- Regression-test name:
  `ComposableCameraSystem.Editor.Debug.RuntimeDebugPanel`.
- Test blocker: automation verifies that initial active rows arm the second pass
  and that the rebuild callback consumes it exactly once. Actual clipping and
  first-paint completeness require a PIE visual smoke test after IDE compile;
  project rules prohibit launching Unreal Editor automation from shell.
- Avoid next time: variable-height Slate rows with expanded or wrapped children
  need an explicit post-generation layout policy; do not rely on scrolling to
  invalidate stale DesiredSize caches.
- Possible conflicts: each non-empty list-shape change adds one layout-only
  refresh. Live value updates still do not rebuild rows every frame.

## 2026-07-17 - Runtime Debug hover, Pin, and focus interaction regressions

- Symptom: an unpinned node hover card remains visible after the cursor leaves;
  Pin opens equivalent content at a new cursor-offset location; graph-node
  navigation leaves a blue selected-row background in Runtime Debug; item
  headers also show an unwanted parameter-count number.
- Trigger / repro: during PIE, hover a camera graph node and move away; hover
  again and click Pin; then double-click an active graph node and inspect the
  target Runtime Debug item header/background.
- Why it happens: UE interactive tooltips deliberately stay alive when no new
  tooltip replaces them. Pin rebuilt a second card and positioned its window
  from the current cursor. `FocusNode` called `SListView::SetSelection`, which
  activates the default table-row selection brush. The header explicitly
  rendered `ParameterDisplayValues.Num()`.
- Root cause: the first Runtime Debug implementation relied on default Slate
  interaction semantics that did not match the intended transient-card and
  navigation UX.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Editors/SComposableCameraGraphNode.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/SComposableCameraGraphNode.cpp`
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SComposableCameraRuntimeDebugPanel.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraNodeRuntimeTooltipTests.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimeDebugPanelTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: actively close the interactive card after both source and card lose
  hover, with a crossing grace interval. Pin detaches and reuses the current
  card at its tooltip-host position. Runtime Debug disables selection and uses
  a whole-item `FCurveSequence` tint fade for navigation. Remove header count.
- Regression-test names:
  `ComposableCameraSystem.Editor.Debug.NodeRuntimeTooltip` and
  `ComposableCameraSystem.Editor.Debug.RuntimeDebugPanel`.
- Test blocker: automation covers leave-policy decisions, hover-card reuse,
  focus animation state, and absence of list selection. Final position,
  disappearance timing, tint appearance, and removed header number need a PIE
  visual smoke test after IDE compilation. Project rules prohibit launching
  Unreal Editor automation from shell.
- Avoid next time: inspect Slate's default lifecycle and paint semantics before
  relying on `IsInteractive`, `SetSelection`, or cursor-derived popup positions;
  separate navigation feedback from persistent selection.
- Possible conflicts: the 0.12-second leave grace intentionally keeps the card
  alive while crossing from node to card. Pinned observers remain independent
  native child windows and still close with their graph-node widget.

## 2026-07-17 - Runtime Debug panel repeats wrong SOverlay include

- Symptom: ComposableCameraSystemEditor compile fails with
  `C1083: Cannot open include file: 'Widgets/Layout/SOverlay.h'` in
  `SComposableCameraRuntimeDebugPanel.cpp`.
- Trigger / repro: compile the editor module after adding the aggregate Runtime
  Debug panel.
- Why it happens: the new panel guessed `SOverlay` belonged under Slate's
  `Widgets/Layout/` include directory.
- Root cause: `SOverlay` is declared by UE5.6 SlateCore at
  `Widgets/SOverlay.h`; this repeated the previously recorded Shot Editor
  include-path bug.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimeDebugPanel.cpp`
  - `Docs/BugLog.md`
- Fix: replace `#include "Widgets/Layout/SOverlay.h"` with
  `#include "Widgets/SOverlay.h"`.
- Regression-test name: `ComposableCameraSystemEditor IDE compile`.
- Test blocker: automation cannot validate a missing C++ include before the
  module compiles, and project rules prohibit Codex from invoking UBT or an IDE
  build from shell. User must compile in Rider or Visual Studio.
- Avoid next time: before adding a Slate include, search UE5.6 headers and this
  module's existing includes; also check BugLog for the widget name.
- Possible conflicts: none expected; only the include path changed.

## 2026-07-16 - Modifier array entries after Index 0 lost the mode checkbox

- Symptom: Index 0 showed `Use Custom Modifier Class`, but later array entries
  displayed UE's default polymorphic Modifier picker and exposed only the old
  custom Modifier fields.
- Trigger / repro: open a Modifier data asset, configure Index 0 as Node Type,
  add Index 1, then choose a custom Modifier subclass in the default object row.
- Why it happens: the customization tried to replace null or derived inline
  objects through `IPropertyHandle::SetValue`. UE5.6
  `FPropertyHandleObject::SetValue` deliberately returns `Fail` when its property
  node has `EditInlineNew`, so `EnsureWrapperForElement` returned null and left
  the default row visible.
- Root cause: the normalization path assumed normal object-property write
  semantics for an inline-instanced object handle.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Customizations/ComposableCameraModifierDetails.h`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraModifierDetails.cpp`
  - `Docs/TechDoc.md`
- Fix: for a single customized asset, normalize the authoritative
  `Modifiers[ArrayIndex]` slot directly before creating the property row. Null
  entries become exact-base wrappers; derived legacy entries are duplicated into
  the wrapper's Custom branch.
- Regression-test name: Modifier multi-element wrapper Details smoke test.
- Test blocker: array-row composition and add-button refresh require a live
  Unreal Editor Details view. After compiling, create at least three entries and
  verify every index starts with `Use Custom Modifier Class` and supports both
  modes.
- How to avoid: do not call object-handle `SetValue` for `EditInlineNew` nodes;
  update the authoritative owner slot with transaction/dirty tracking before
  composing custom rows.
- Possible conflicts: multi-object Details intentionally avoids normalizing
  differing array slots. Edit one Modifier data asset at a time for this custom
  authoring UI.

## 2026-07-15 - Modifier Details duplicated a local weak utilities variable

- Symptom: `ComposableCameraSystemEditor` failed with C2374 in
  `ComposableCameraModifierDetails.cpp`: `LocalWeakUtilities` was redefined.
- Trigger / repro: compile the Editor module after adding the per-item mode
  checkbox to `GenerateModifierElement`.
- Why it happens: the function already declared the weak utilities pointer for
  the element value-change callback; the mode-row block declared the same local
  name again in the same scope.
- Root cause: the new UI block copied an existing local declaration instead of
  reusing it.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraModifierDetails.cpp`
- Fix: remove the second declaration. Both callbacks capture the original weak
  pointer declared at function entry.
- Regression-test name: `ComposableCameraSystemEditor Modifier Details compile`.
- Test blocker: this is a translation-unit compile regression. Verification
  requires rebuilding the Editor target in Rider or Visual Studio; runtime
  automation cannot run while the module fails to compile.
- How to avoid: before introducing a callback-local alias, search the complete
  function scope for an existing alias with the same lifetime and purpose.
- Possible conflicts: none. Runtime and Details behavior remain unchanged.

## 2026-07-15 - Custom Modifier wrapper could enter generic pre-initialize path

- Symptom: a Custom Modifier Class entry could be classified as a generic node
  override and skip its Blueprint `ApplyModifier` callback if its nested object
  contained inherited `NodeTemplate` state.
- Trigger / repro: enable Custom mode, assign a custom modifier whose inherited
  `NodeTemplate` is non-null, then construct a type-asset camera.
- Why it happens: the first wrapper implementation delegated
  `UsesNodeTemplateOverride` and `ApplyModifierToNode` wholesale to the nested
  object, even though Node Type and Custom Modifier Class are mutually exclusive
  authoring modes.
- Root cause: branch selection existed in the UI but was not enforced at the
  runtime execution-phase boundary.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierBase.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraModifierPropertyOverrideTests.cpp`
- Fix: Custom mode now reads only the nested modifier's legacy `NodeClass`,
  always reports post-initialize timing, and invokes its `ApplyModifier` event
  directly. It never consults generic template state.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Modifiers.Wrapper.SelectsActiveBranch`.
- How to avoid: when a bool selects mutually exclusive serialized branches,
  enforce the branch at every runtime dispatch point, not only in Details UI.
- Possible conflicts: custom subclasses that intentionally populated inherited
  generic `NodeTemplate` state must use Node Type mode instead; Custom mode is
  reserved for the original `NodeClass + ApplyModifier` contract.

## 2026-07-15 - Editor module failed to link Gameplay Tags string formatting

- Symptom: `ComposableCameraSystemEditor` failed with LNK2019 for
  `FGameplayTagContainer::ToStringSimple(bool) const` from
  `ComposableCameraEditorDumpCommands.cpp`.
- Trigger / repro: compile the Editor module after the camera identity field
  changed to `FGameplayTagContainer` and the editor dump began formatting the
  full container.
- Why it happens: C++ headers were visible through the runtime module, so the
  editor translation unit compiled, but exported Gameplay Tags symbols still
  require a direct module link dependency.
- Root cause: `ComposableCameraSystemEditor.Build.cs` omitted `GameplayTags`.
- Touched files:
  - `Source/ComposableCameraSystemEditor/ComposableCameraSystemEditor.Build.cs`
- Fix: add `GameplayTags` to `PrivateDependencyModuleNames` for the Editor
  module.
- Regression-test name: `ComposableCameraSystemEditor GameplayTags link`.
- Test blocker: this is a module-link regression, not runtime behavior.
  Verification requires a full Rider or Visual Studio Editor build; Unreal
  automation cannot detect a DLL that failed to link.
- How to avoid: every module that directly calls a non-inline exported method
  must declare the exporting module itself. Do not rely on another module's
  public dependency for linker ownership.
- Possible conflicts: none expected. `GameplayTags` is already a Runtime module
  dependency; this only links the Editor module directly.

## 2026-07-15 - Type-asset camera tag trace label stayed empty after tag-container migration

- Symptom: a type-asset camera carried the correct runtime `CameraTags`, but
  its cached Insights trace label still showed `(none)`.
- Trigger / repro: spawn a deferred type-asset camera. Director calls
  `Initialize()` before `ConstructCameraFromTypeAsset()` copies identity fields.
  Read `CameraTagsTraceName` after construction.
- Why it happens: tag-string caching ran only from `Initialize()`, while the
  type asset populated tags later through the pre-BeginPlay construction
  callback.
- Root cause: the tag-container refactor copied the old cache site without
  auditing activation ordering.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Cameras/ComposableCameraCameraBase.h`
  - `Source/ComposableCameraSystem/Private/Cameras/ComposableCameraCameraBase.cpp`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraTypeAssetInstantiator.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraModifierPropertyOverrideTests.cpp`
- Fix: centralize legacy-tag migration, compatibility-field synchronization,
  and trace-label caching in `RefreshCameraTags()`. Call it from both camera
  initialization and type-asset construction after tags are copied.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Modifiers.CameraTagQuery.FiltersCameraTags`
  (`Type-asset construction refreshes the cached trace label`).
- How to avoid: when a value is copied after `Initialize()`, audit every cache
  derived from that value and refresh it at the final write site.
- Possible conflicts: direct runtime mutation of `CameraTags` after construction
  still requires an explicit `RefreshCameraTags()` call; normal type-asset and
  native-camera initialization paths already call it.

## 2026-07-15 - Modifier node override UI never appeared inside the array

- Symptom: a Modifier data asset showed the default `Node Class` and
  `Node Template` fields instead of a `Node Override` category. Selecting a
  node class left `Node Template` as `None`, so no override checkboxes or node
  parameter rows appeared.
- Trigger / repro: open a `UComposableCameraNodeModifierDataAsset`, add a base
  `UComposableCameraModifierBase` entry to `Modifiers`, expand index 0, and
  select any camera node class.
- Why it happens: `RegisterCustomClassLayout` for
  `UComposableCameraModifierBase` applies when that UObject is a root Details
  object. The modifier is an `EditInlineNew` UObject nested inside a `TArray`,
  so the asset Details view generated its default child layout instead.
- Root cause: the customization was registered at the wrong Details hierarchy
  level. Its `OnNodeClassSelected` callback never existed in the rendered tree,
  leaving `NodeTemplate` uncreated.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Customizations/ComposableCameraModifierDetails.h`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraModifierDetails.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: register the customization on the Modifier data asset and rebuild
  `Modifiers` with UE5.6 `FDetailArrayBuilder`. Generic base entries now render
  the Node Type picker and checked property rows directly under their array
  element. Legacy Modifier Blueprint entries keep the default inline layout.
  Existing broken base entries with `NodeClass` but no template are repaired on
  open by creating `NodeTemplate` from that class.
- Regression-test name: Modifier asset Node Override Details smoke test.
- Test blocker: Details-row composition and interactive class-picker refresh
  require a live Unreal Editor Details view. Project rules prohibit Codex from
  launching the Editor or automation from shell. After compiling, reopen the
  asset and verify `Node Override -> Modifiers -> Node Type`; choosing
  `CameraOffset` must show its editable parameters and no `PaletteCategory`.
- Avoid next time: register class layouts at the actual root object owned by the
  Details view. For polymorphic inline UObject arrays, use an asset-level array
  builder instead of assuming nested class customizations will run.
- Possible conflicts: custom Modifier Blueprint subclasses intentionally keep
  their legacy default fields. Generic base entries use the new data-driven
  rows only.

## 2026-07-15 - Generic Modifier `TObjectPtr` expressions failed to compile

- Symptom: compiling `ComposableCameraSystem` failed with C2445 in
  `ComposableCameraModifierManager.cpp` and
  `ComposableCameraModifierBase.cpp`; the Editor module also failed with C1083
  because `IPropertyHandle.h` does not exist in UE 5.6.
- Trigger / repro: compile after generic Modifier entries changed transition
  and node-template references to `TObjectPtr`.
- Why it happens: C++ conditional expressions had one `TObjectPtr<T>` operand
  and one raw `T*` operand, so MSVC could not choose a common result type.
  The node-class helper mixed `UClass*` with `TSubclassOf<T>` the same way.
  UE 5.6 exposes `IPropertyHandle` through `PropertyHandle.h`.
- Root cause: implicit smart-pointer conversion was assumed in mixed `?:`
  expressions, and the editor include name was guessed instead of following
  existing UE5.6 module usage.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraModifierManager.cpp`
  - `Source/ComposableCameraSystem/Private/Modifiers/ComposableCameraModifierBase.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Customizations/ComposableCameraModifierDetails.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: use `.Get()` on modifier-asset transition references before the ternary,
  return the template class through an explicit `TSubclassOf` branch, and
  include `PropertyHandle.h`.
- Regression-test name: `ComposableCameraSystem IDE generic Modifier compile`.
- Test blocker: this is a C++ type/include compile failure. No runtime
  automation test can execute before modules compile, and project rules forbid
  Codex from invoking UBT or IDE builds from shell. Rebuild in Rider / Visual
  Studio; then run `System.Engine.ComposableCameraSystem.Modifiers.PropertyOverride.*`.
- Avoid next time: never mix `TObjectPtr<T>` and raw `T*` in `?:`; normalize
  to raw pointers with `.Get()`. Do not infer UE header names; grep existing
  module includes first.
- Possible conflicts: none expected. Pointer ownership and serialized asset
  data remain unchanged.

## 2026-06-23 - Test actor helper names collided in unity build

- Symptom: compiling tests failed with C2084 "`SpawnActorWithRoot` already has
  a body" when `ComposableCameraLockOnAimPointNodeTests.cpp` and
  `ComposableCameraComputePositionBetweenActorsNodeTests.cpp` were compiled in
  the same unity translation unit. Follow-up C2065 / C2440 errors appeared at
  LockOnAimPoint call sites because the duplicate definition confused name
  lookup after the first error.
- Trigger / repro: compile the `ComposableCameraSystem` tests in Rider /
  Visual Studio with unity builds enabled so both test files are grouped
  together.
- Why it happens: both files placed an `AActor* SpawnActorWithRoot(UWorld*,
  const FVector&)` helper inside an anonymous namespace. Anonymous namespaces
  give internal linkage per translation unit, but unity builds concatenate
  several `.cpp` files into one translation unit, so the names still collide.
- Root cause: test-local helper names were generic instead of file-specific.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraLockOnAimPointNodeTests.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: rename the LockOnAimPoint test helper to
  `SpawnLockOnAimPointActorWithRoot` and update its call sites.
- Regression-test name: `ComposableCameraSystem IDE unity test compile`.
- Test blocker: this is a C++ translation-unit compile failure; no runtime
  automation test can run until compilation succeeds. Project rules prohibit
  Codex from invoking UBT or IDE compilation from shell, so user must recompile
  in Rider / Visual Studio.
- Avoid next time: give test-local helpers file-specific names even inside
  anonymous namespaces, especially in `Private/Tests` where unity grouping is
  common.
- Possible conflicts: none expected; this changes only a private test helper
  name and two call sites.

## 2026-06-23 - Viewport Legend listed the whole debug palette under All CVars

- Symptom: the debug panel's bottom Legend could show every node and transition
  color entry when `CCS.Debug.Viewport.Nodes.All` or
  `CCS.Debug.Viewport.Transitions.All` was enabled, even if the current camera
  did not contain those node types and no transition of that type was running.
- Trigger / repro: enable `CCS.Debug.Panel`, `CCS.Debug.Viewport`, and the node
  / transition All viewport CVar while playing a camera with only a small subset
  of debug-capable nodes, then look at the bottom Legend.
- Why it happens: `BuildLegendRows` filtered only by viewport CVars. The shared
  palette correctly listed every known gizmo type, but the panel did not compare
  those entries against the current `RunningCamera` or the active evaluation
  tree.
- Root cause: the Legend conflated "debug type exists and is enabled globally"
  with "this type can draw this frame".
- Touched files:
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraDebugPanel.cpp`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraViewportDebugLegendUtils.h`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraBugFixTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: add a shared private legend matcher and make the panel require both CVar
  enablement and relevance. Node rows now match node classes on the current
  running camera; transition rows now match active `InnerTransition` class names
  in the active context tree snapshot. Source / target swatches appear only when
  at least one relevant transition row can draw.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Debug.ViewportLegend.MatchesRuntimeClasses`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal automation or UBT from shell. User must compile and run the
  test from Rider / Visual Studio / Unreal Editor.
- Avoid next time: palette metadata is not draw state. Any panel row that claims
  "currently drawing" must also check the live camera / active tree source that
  invokes the corresponding draw override.
- Possible conflicts: Blueprint subclasses whose class names do not include the
  base gizmo token may not match transition rows because tree snapshots store
  display class names, not `UClass*`. Node rows walk the superclass chain and
  should handle inherited node gizmo overrides.

## 2026-06-17 - Rewind trace writers compiled into non-editor runtime builds

- Symptom: CCS Rewind support was intended to be editor-only, but the runtime
  module always depended on `TraceLog` and compiled the trace writer code in
  non-editor Development / DebugGame targets. Shipping already stripped the
  writer functions through `!UE_BUILD_SHIPPING`, but packaged non-shipping
  targets still carried the trace channel / CVar path.
- Trigger / repro: inspect `ComposableCameraSystem.Build.cs` and
  `Debug/ComposableCameraTrace.h` after the Rewind Debugger integration.
- Why it happens: `UE_COMPOSABLE_CAMERA_TRACE` checked `UE_TRACE_ENABLED`,
  `!IS_PROGRAM`, `!UE_BUILD_SHIPPING`, and `!UE_BUILD_TEST`, but did not also
  require `WITH_EDITOR`. The public runtime Build.cs therefore had to list
  `TraceLog` unconditionally so the public trace header could include
  `Trace/Config.h`.
- Root cause: editor-only Rewind instrumentation lived in the runtime module
  without an editor build gate. The editor module owned Rewind playback /
  TraceServices ingestion correctly, but the runtime emission side was too
  broadly compiled.
- Touched files:
  - `Source/ComposableCameraSystem/ComposableCameraSystem.Build.cs`
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraTrace.h`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraTrace.cpp`
  - `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp`
  - `Source/ComposableCameraSystem/Private/LevelSequence/ComposableCameraLevelSequenceComponent.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: add `WITH_EDITOR` to `UE_COMPOSABLE_CAMERA_TRACE`, include TraceLog /
  ObjectTrace headers only when that macro is enabled, and move the runtime
  module's `TraceLog` dependency into the editor-target branch.
- Regression-test name: non-editor package dependency audit for CCS Rewind
  trace. The static check is that `TraceLog` appears in the runtime Build.cs
  only under `Target.bBuildEditor`, and non-editor builds see
  `UE_COMPOSABLE_CAMERA_TRACE == 0`.
- Test blocker: project rules prohibit Codex from running UBT, packaging, or
  automation from shell. User must compile a packaged/non-editor target in
  Rider / Visual Studio to validate link output.
- Avoid next time: editor tooling that needs runtime instrumentation must use a
  runtime shim gated by `WITH_EDITOR`; do not rely on `!UE_BUILD_SHIPPING` when
  the feature is editor-only.
- Possible conflicts: Rewind recording in PIE/editor remains enabled because
  editor targets define `WITH_EDITOR`. Packaged Development builds no longer
  expose `CCS.Debug.Trace` or emit CCS Rewind trace events.

## 2026-06-17 - Rewind sphere labels were invisible and 3D primitives jittered while scrubbing

- Symptom: Rewind playback showed correctly sized CCS camera / node gizmos, but
  sphere text labels were absent. Dragging the Rewind timeline made 3D gizmos
  such as spheres and lines twitch between positions.
- Trigger / repro: record CCS playback, select the pawn in Rewind Debugger,
  scrub / drag the timeline over frames with node or transition 3D gizmos.
- Why it happens: Rewind label replay called `DrawDebugString`, which writes
  through `AHUD::AddDebugText`; the Rewind visualized playback world is not
  guaranteed to have a player-controller / HUD path for that text. The same
  extension submitted 3D `DrawDebug*` primitives from a `UDebugDrawService`
  callback. UE 5.6 game viewport rendering flushes temporary line batchers
  before the debug-draw-service pass, so those 3D primitives render on the next
  scene frame and can appear one scrub step behind the visualized actors.
- Root cause: Rewind playback used HUD debug text and post-scene debug-draw
  service timing for data that needed immediate Canvas text and current-frame
  3D line-batcher submission.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraRewindDebuggerExtension.h`
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraRewindDebuggerExtension.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: split Rewind visualization into two paths. A core ticker submits 3D
  active-frustum and primitive line-batcher draws before scene rendering. The
  `UDebugDrawService` callback now draws only projected sphere labels with
  `FCanvasTextItem`, so labels do not depend on HUD debug strings.
- Regression-test name: Rewind Debugger selected-pawn playback smoke test.
- Test blocker: this is an editor viewport rendering / scrub timing issue.
  Project rules prohibit Codex from launching Unreal Editor or automation from
  shell. User must verify by recording, selecting a pawn, scrubbing, and
  checking that labels appear and 3D gizmos no longer twitch.
- Avoid next time: do not submit Rewind 3D line-batcher primitives from
  `UDebugDrawService`; use a pre-render ticker or a scene proxy. Do not use
  `DrawDebugString` for Rewind labels; draw Canvas text directly.
- Possible conflicts: live viewport debug still uses the existing ticker /
  HUD-string helper path. This change only affects Rewind playback.

## 2026-06-17 - Rewind trace tests used unsupported FName UTEST_EQUAL overload

- Symptom: compiling `ComposableCameraTraceTests.cpp` failed with
  `C2665: 'FAutomationTestBase::TestEqual': no overloaded function could
  convert all the argument types` at the `FName` label assertions.
- Trigger / repro: compile the Rewind label fix in Rider / Visual Studio.
- Why it happens: UE 5.6 automation `UTEST_EQUAL` has overloads for strings,
  colors, numbers, and several engine types, but not for `FName`.
- Root cause: the Rewind label tests asserted `FName` equality through
  `UTEST_EQUAL`, so the macro expanded into `TestEqual` and overload resolution
  could not choose a valid function.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTraceTests.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: assert label identity with `UTEST_TRUE` and explicit `FName` comparison
  / `IsNone()` checks.
- Regression-test name:
  `ComposableCameraSystem.RewindTrace.PrimitiveRoundTrip`,
  `ComposableCameraSystem.RewindTrace.PrimitiveV1Compatibility`, and
  `ComposableCameraSystem.RewindTrace.CaptureSinkRecordsPrimitives`.
- Test blocker: project rules prohibit Codex from running Unreal builds or
  automation from shell. User must recompile in Rider / Visual Studio.
- Avoid next time: use `UTEST_TRUE(NameA == NameB)` or convert both sides to
  strings when testing `FName`; do not pass `FName` to `UTEST_EQUAL`.
- Possible conflicts: none; this changes test assertions only.

## 2026-06-17 - Rewind playback drew oversized active frustum and dropped sphere labels

- Symptom: Rewind Debugger playback drew a huge blue active-camera frustum that
  dominated the viewport, and several recorded sphere gizmos had no text label.
- Trigger / repro: record CCS camera playback, select the pawn in Rewind
  Debugger, then scrub a frame that contains node / transition sphere gizmos.
- Why it happens: the editor Rewind extension synthesized the active-camera
  frustum with scale `100.0f`, unlike live CCS camera debug which uses scale
  `1.0f`. Sphere label text also stopped at the live-only
  `DrawSolidDebugSphere` helper because `FComposableCameraDebugDrawSink` and
  `FComposableCameraDebugPrimitive` had no label payload.
- Root cause: Rewind playback used a Blueprint-style camera debug scale for
  active camera display, and primitive stream version 1 had no marker-name
  field for sink-routed sphere gizmos.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraDebugDrawSink.h`
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraTraceTypes.h`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraDebugDrawSink.cpp`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraTraceTypes.cpp`
  - `Source/ComposableCameraSystem/Private/Nodes/*`
  - `Source/ComposableCameraSystem/Private/Transitions/*`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTraceTests.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraRewindDebuggerExtension.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: draw the synthesized active-camera frustum at scale `1.0f`, add an
  optional `Label` through `DrawSphere`, serialize it in primitive stream
  version 2, replay it for solid and wire spheres, and label the built-in node /
  transition sphere call sites with short role names.
- Regression-test name:
  `ComposableCameraSystem.RewindTrace.PrimitiveRoundTrip` and
  `ComposableCameraSystem.RewindTrace.CaptureSinkRecordsPrimitives` cover label
  serialization / capture. `ComposableCameraSystem.RewindTrace.PrimitiveV1Compatibility`
  covers old label-free primitive streams. The active-frustum scale requires a
  Rewind Debugger selected-pawn playback smoke test.
- Test blocker: automation tests were updated, but project rules prohibit
  Codex from running Unreal automation or launching the editor from shell. User
  must compile and verify Rewind playback in Rider / Visual Studio / Unreal
  Editor.
- Avoid next time: editor replay of a runtime debug primitive should preserve
  the same scale and label contract as live CCS debug. Do not synthesize
  Blueprint camera helper scales for CCS camera poses.
- Possible conflicts: primitive stream version 2 adds label data but still
  accepts version 1 streams; old recordings simply replay without labels.

## 2026-06-17 - Rewind playback target lookup read GameplayProvider without session read scope

- Symptom: Rewind Debugger playback can break into the debugger with exception
  `0x80000003` at `TraceServices::FAnalysisSessionLock::ReadAccessCheck()`.
  The stack shows `FGameplayProvider::EnumerateObjects`,
  `FRewindDebugger::GetTargetActorId`, and
  `FComposableCameraRewindDebuggerExtension::Update`.
- Trigger / repro: compile the CCS Rewind support, open Rewind Debugger with a
  selected actor, then let the CCS rewind extension tick during playback /
  scrub.
- Why it happens: UE 5.6 `FRewindDebugger::GetTargetActorId()` enumerates the
  `GameplayProvider` but does not create its own
  `FAnalysisSessionReadScope`. Callers must already hold the analysis session
  read lock.
- Root cause: `FComposableCameraRewindDebuggerExtension::Update` called
  `RewindDebugger->GetTargetActorId()` before entering any analysis session
  read scope, only to build its playback cache key.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraRewindDebuggerExtension.h`
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraRewindDebuggerExtension.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: add `GetTargetActorIdForPlayback`, wrap the target lookup in
  `FAnalysisSessionReadScope`, and pass the resulting actor id into
  `FindPlaybackFrames` so frame lookup no longer performs an extra target query.
- Regression-test name: Rewind Debugger selected-pawn playback smoke test.
- Test blocker: this is an editor Rewind Debugger tick path and project rules
  prohibit Codex from launching Unreal Editor or automation from shell. User
  must verify by recording, selecting a pawn, and scrubbing in Rewind Debugger.
- Avoid next time: every call into Rewind Debugger APIs that may read
  `IGameplayProvider` must be audited for caller-owned
  `FAnalysisSessionReadScope`; do not assume helper APIs create their own lock.
- Possible conflicts: none expected. The cache key still includes target actor
  id; only the lock ownership changed.

## 2026-06-17 - Trace provider returned TSharedRef values as timeline pointers

- Symptom: `ComposableCameraSystemEditor` compile fails in
  `ComposableCameraTraceProvider.cpp` with `C2440: 'return': cannot convert
  from TraceServices::TPointTimeline<...> to const ITimeline<...>*`.
- Trigger / repro: compile after adding the CCS Rewind trace provider that
  stores active-camera and CCS-evaluation timelines as `TSharedRef<TPointTimeline>`.
- Why it happens: `TSharedRef::Get()` returns an object reference, unlike
  `TSharedPtr::Get()` which returns a pointer.
- Root cause: provider getters returned `ActiveTimeline.Get()` and
  `EvaluationTimeline.Get()` directly from functions whose return types are
  `const ITimeline<...>*`.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Trace/ComposableCameraTraceProvider.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: return the address of the shared reference's object,
  `&ActiveTimeline.Get()` and `&EvaluationTimeline.Get()`. `TPointTimeline`
  derives from `ITimeline`, so the address converts to the getter's interface
  pointer type.
- Regression-test name: `ComposableCameraSystemEditor IDE compile`.
- Test blocker: no focused automation test can catch this C++ type error
  without compiling the editor module, and project rules prohibit Codex from
  invoking UBT / IDE compilation from shell. User must compile in Rider or
  Visual Studio.
- Avoid next time: when exposing a `TSharedRef<T>` as a raw pointer, remember
  `Get()` returns `T&`; take its address, or store `TSharedPtr<T>` if pointer
  semantics are needed.
- Possible conflicts: none expected; provider ownership and timeline storage
  remain unchanged.

## 2026-06-17 - Rewind trace skipped node gizmos unless live viewport CVars were on

- Symptom: enabling `CCS.Debug.Trace 1` could record only the CCS camera
  frustum and omit node / transition gizmos in Rewind Debugger.
- Trigger / repro: start Rewind recording with CCS trace enabled, leave
  `CCS.Debug.Viewport.Nodes.All`, `CCS.Debug.Viewport.Transitions.All`, and
  per-node / per-transition viewport CVars off, then play a CCS gameplay or
  Level Sequence camera that owns 3D node gizmos.
- Why it happens: PCM and Level Sequence trace writers captured primitives by
  calling `DrawCameraDebug` with a capture sink, but each node / transition
  override still self-gated on live viewport CVars or cached `All` state before
  emitting anything into the sink.
- Root cause: the draw-sink abstraction carried draw primitive operations but
  did not carry the intent that trace capture needs all 3D gizmos independent
  of live viewport UI state.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraDebugDrawSink.h`
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraViewportDebug.h`
  - `Source/ComposableCameraSystem/Private/Cameras/ComposableCameraCameraBase.cpp`
  - `Source/ComposableCameraSystem/Private/Nodes/*`
  - `Source/ComposableCameraSystem/Private/Transitions/*`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTraceTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: add force-all gizmo queries to `FComposableCameraDebugDrawSink`, make
  `FComposableCameraPrimitiveCaptureSink` return true for node and transition
  gizmos, and include that sink intent in every 3D node / transition CVar gate.
  Live draw sinks keep the default false value, so viewport CVar behavior is
  unchanged.
- Regression-test name:
  `ComposableCameraSystem.RewindTrace.CaptureSinkForcesGizmos`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation or UBT from shell. User must compile and
  run it from Rider / Visual Studio / Unreal Editor.
- Avoid next time: when a debug API is reused for capture, pass capture intent
  through the API itself instead of depending on viewport-global cached state.
- Possible conflicts: any future 3D node or transition gizmo must include the
  draw sink force check in its CVar early-out. 2D HUD-only gizmos still use
  live viewport CVars only and are not part of Rewind primitive capture.

## 2026-06-16 - Viewport sphere labels stayed at stale positions

- Symptom: viewport debug labels appeared after the sphere label pass, but the
  text stayed at its first generated world position instead of following the
  moving sphere.
- Trigger / repro: enable `CCS.Debug.Viewport` plus any moving node gizmo such
  as LookAt, ScreenSpacePivot, CollisionPush, or a transition marker. Move the
  target / camera; the sphere updates, while the label remains behind.
- Why it happens: `DrawDebugString` stores text through `AHUD::AddDebugText`.
  The sphere line primitive is redrawn every frame, but the label was submitted
  with persistent duration.
- Root cause: `DrawSolidDebugSphere` used `DrawDebugString(...,
  Duration=-1.f)` for labels, so HUD debug text kept the original absolute
  location instead of expiring and being replaced at the next frame's location.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraViewportDebug.h`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraViewportDebug.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraBugFixTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: expose `GetSphereLabelDurationSeconds()`, use its frame-local `0.f`
  lifetime for sphere labels, and document that labels must not be persistent.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Debug.ViewportSphereLabels.UseFrameLifetime`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation or UBT from shell. User must compile and
  run it from Rider / Visual Studio / Unreal Editor.
- Avoid next time: when a viewport gizmo draws every tick, any attached text
  must expire every tick too. Do not use persistent HUD debug text for moving
  world markers.
- Possible conflicts: `FComposableCameraViewportDebug` gained another public
  helper in the runtime header. Header/API change means full editor restart is
  safer than Live Coding.

## 2026-06-16 - Viewport Legend colors drifted from 3D sphere colors

- Symptom: the debug panel's bottom Legend could show a color that did not
  match the matching 3D sphere, and dense sphere overlays were hard to map back
  to nodes.
- Trigger / repro: enable `CCS.Debug.Viewport`, enable node gizmos such as
  `CCS.Debug.Viewport.LookAt`, `CCS.Debug.Viewport.CollisionPush`, or
  `CCS.Debug.Viewport.Spline`, then compare the panel Legend swatch with the
  drawn sphere. Enable several node gizmos together to see unlabeled spheres
  pile up.
- Why it happens: the Legend owned a duplicated static color table while node
  and transition draw sites owned separate hard-coded `FColor` values.
- Root cause: no shared debug palette / legend metadata existed, so values such
  as LookAt cyan vs. blue and Spline violet values could drift silently.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Debug/ComposableCameraViewportDebug.h`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraViewportDebug.cpp`
  - `Source/ComposableCameraSystem/Private/Debug/ComposableCameraDebugPanel.cpp`
  - `Source/ComposableCameraSystem/Private/Nodes/*`
  - `Source/ComposableCameraSystem/Private/Transitions/*`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraBugFixTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: add `FComposableCameraViewportDebugColors` and
  `FComposableCameraViewportDebug::GetLegendEntries()`, wire the Legend and 3D
  debug draw sites to the shared palette, and add optional text labels to
  `DrawSolidDebugSphere` call sites.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Debug.ViewportLegend.UsesSharedGizmoColors`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation or UBT from shell. User must compile and
  run it from Rider / Visual Studio / Unreal Editor.
- Avoid next time: never add a viewport gizmo color only inside a draw site or
  only inside the Legend. Add it to `FComposableCameraViewportDebugColors` and
  expose it through `GetLegendEntries()` when it needs a panel row.
- Possible conflicts: `DrawSolidDebugSphere` gained an optional `Label`
  parameter in a public runtime header. Header/API change means full editor
  restart is safer than Live Coding.

## 2026-06-16 - NodeGraphSync test local Candidate variables shadow each other

- Symptom: `ComposableCameraSystemEditor` compile fails with
  `C4456: declaration of 'Candidate' hides previous local declaration` in
  `ComposableCameraNodeGraphSyncTests.cpp`.
- Trigger / repro: compile after adding
  `ComposableCameraSystem.Editor.NodeGraphSync.BeginPlaySetVariableExecRoundTripWithGetNode`.
- Why it happens: MSVC treats reused local names inside the same `if / else if`
  chain as shadowing, and the project treats that warning as an error.
- Root cause: the new test used the generic local name `Candidate` for three
  different cast variables in one control-flow chain.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraNodeGraphSyncTests.cpp`
  - `Docs/BugLog.md`
- Fix: rename the locals to `BeginPlayCandidate`, `VariableCandidate`, and
  `GraphNodeCandidate`.
- Regression-test name: `ComposableCameraSystemEditor IDE compile`.
- Test blocker: no focused automation test can catch a C++ warning-as-error
  without compiling the module, and project rules prohibit Codex from invoking
  UBT / IDE compilation from shell. User must compile in Rider or Visual Studio.
- Avoid next time: avoid broad reused local names in chained `if / else if`
  declarations; use role-specific names, especially in test scans over mixed
  graph-node types.
- Possible conflicts: none expected; only test local variable names changed.

## 2026-06-16 - BeginPlay Set-variable exec wires break after editor reopen

- Symptom: BeginPlay compute-chain exec wires that pass through a variable
  `Set` node can disappear after closing and reopening the engine.
- Trigger / repro: create a BeginPlay chain such as `BeginPlay -> Begin Play:
  Position Between Actors -> Set PivotPosition -> Begin Play: Set Rotation`,
  and also keep a same-variable `Get PivotPosition` node elsewhere in the
  graph. Save, close, and reopen the editor.
- Why it happens: `ComputeFullExecChain` serialized a `SetVariable` step by
  variable GUID only. During `RebuildFromTypeAsset`, variable graph nodes were
  also looked up by variable GUID only.
- Root cause: one runtime variable can have multiple graph nodes. A same-variable
  `Get` node could overwrite the GUID lookup used to restore the `Set` node's
  exec pins, so the rebuild tried to find exec pins on the wrong graph node and
  skipped the links.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Nodes/ComposableCameraNodePinTypes.h`
  - `Source/ComposableCameraSystemEditor/Public/Editors/ComposableCameraNodeGraph.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraNodeGraph.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraNodeGraphSyncTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: `FComposableCameraExecEntry` now stores the exact variable graph-node
  GUID for `SetVariable` entries. Graph rebuild resolves Set exec wires by node
  GUID first, then falls back to a Set-only variable GUID lookup for old assets.
- Regression-test name:
  `ComposableCameraSystem.Editor.NodeGraphSync.BeginPlaySetVariableExecRoundTripWithGetNode`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must compile and run the
  test from Rider / Visual Studio / Unreal Editor.
- Avoid next time: whenever serialized graph state can contain several nodes
  for one runtime object, persist graph-node identity separately from runtime
  object identity.
- Possible conflicts: this adds one reflected field to
  `FComposableCameraExecEntry`, so the editor needs a full restart. Runtime
  dispatch still uses variable name / slot data; the new GUID is editor rebuild
  metadata.

## 2026-06-16 - SetRotation RotationOffset applied pitch in world space

- Symptom: `SetRotation` / `Compute: Set Rotation` `RotationOffset` produced
  the wrong result when the base rotation already had non-zero pitch / roll and
  the offset included pitch. Yaw needed world-space behavior, while pitch needed
  local-space behavior.
- Trigger / repro: configure a SetRotation node with `RotationSource =
  FromRotator`, a non-trivial base rotation such as `(Pitch=25, Yaw=70,
  Roll=15)`, and `RotationOffset = (Pitch=20, Yaw=45, Roll=0)`.
- Why it happens: the resolver used
  `UKismetMathLibrary::ComposeRotators(Base, Offset)`, which applies the whole
  offset in one composition space instead of splitting yaw and pitch semantics.
- Root cause: `RotationOffset` was implemented as a generic rotator
  composition, but the intended camera-control convention is mixed-space:
  yaw around world Z, then pitch / roll in the resolved camera local frame.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Nodes/ComposableCameraSetRotationNode.h`
  - `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraSetRotationNode.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraSetRotationNodeTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: replace generic `ComposeRotators` with explicit quaternion composition
  `WorldYaw * Base * LocalPitchRoll`, matching `ControlRotate`'s world-yaw /
  local-pitch rule.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Nodes.SetRotation.OffsetYawWorldPitchLocal`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from Rider /
  Visual Studio / Unreal Editor.
- Avoid next time: when a rotator offset mixes camera-control axes, document
  each axis's space and test with a non-trivial base rotation. Do not assume
  `FRotator` composition gives the desired per-axis frame.
- Possible conflicts: `SetRotation` and `Compute: Set Rotation` now differ from
  `PivotRotate`, whose `RotationOffset` remains fully local-space by design.

## 2026-06-13 - Shot Editor status bar could prioritize Free-exit actions over stale host state

- Symptom: the unified Shot Editor status bar could keep showing Free-exit
  Save / Discard / Stay actions even when the active host UObject had gone
  stale.
- Trigger / repro: enter Free mode, request Drag / Lock to queue a Free-exit
  status, then let the active Shot host be destroyed before the root widget's
  tick clears the context.
- Why it happens: the first status-bar priority draft checked pending Free-exit
  state before validating the active Shot / host pair.
- Root cause: Free-exit action visibility was treated as higher priority than
  host liveness, even though Save needs a live host to safely write Shot data.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/ComposableCameraShotEditorStatusBarUtils.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SShotEditorRoot.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraShotEditorTests.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: status resolution now checks stale-host and no-Shot states before
  pending Free-exit state. `CanSaveFreeExitStatus` also requires an active Shot
  and valid host.
- Regression-test name:
  `ComposableCameraSystem.ShotEditor.StatusBarState`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: any editor action row that writes data must gate on object
  liveness before checking action-specific pending state.
- Possible conflicts: only Shot Editor status-bar action visibility changes.
  Normal Free-exit Save / Discard / Stay behavior with a live host is unchanged.

## 2026-06-12 - CompositionPreserving snaps on final collapse frame

- Symptom: a CompositionPreserving transition keeps the subject framed during
  most of the blend, then jumps on the final frame / tree collapse.
- Trigger / repro: start an A to B CompositionPreserving transition, move the
  controlled pawn during the blend, and let the transition finish.
- Why it happens: the previous formula captured B-side subject offset only at
  transition start. After the pawn moved, alpha near 1 still produced a
  composition-preserving pose based on stale B offset. The base transition and
  evaluation tree then returned/collapsed to the live raw B pose.
- Root cause: the preserved pose did not converge to `CurrentTargetPose` when
  alpha reached 1 unless B's start-time subject offset still matched the live
  target pose.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Transitions/ComposableCameraCompositionPreservingTransition.h`
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraCompositionPreservingTransition.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraCompositionPreservingTransitionTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: keep the A/source offset captured, but recompute B/target offset every
  frame from live subject location and `CurrentTargetPose`. The blend now uses
  `Lerp(CapturedSourceOffset, LiveTargetOffset, Alpha)`, so alpha = 1 matches
  live B and collapse has no stale-offset snap.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Transitions.CompositionPreserving.ConvergesToLiveTargetPose`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: any custom transition output that later collapses to the
  right/target child must converge to the live target pose at alpha = 1, unless
  the transition also owns an explicit post-collapse handoff.
- Possible conflicts: this changes only CompositionPreserving's target-side
  offset math. B remains unmodified; the transition just uses live B as the
  convergence endpoint.

## 2026-06-12 - Transition owner PCM lookup was duplicated and inconsistent

- Symptom: transition code that needed the owning player camera manager could
  either pay repeated outer lookups or resolve the wrong local player.
- Trigger / repro: use `ControllerControlledPawn` on a CompositionPreserving
  transition in a multi-controller world, or use PathGuided's intermediate
  camera from a non-zero / non-first local player.
- Why it happens: transitions had no shared owner-PCM cache. Composition
  initially did its own typed-outer lookup, while PathGuided asked the
  Blueprint library for player index 0.
- Root cause: `UComposableCameraTransitionBase` did not expose the same owning
  PCM context that camera nodes already receive.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Transitions/ComposableCameraTransitionBase.h`
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraTransitionBase.cpp`
  - `Source/ComposableCameraSystem/Public/Transitions/ComposableCameraCompositionPreservingTransition.h`
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraCompositionPreservingTransition.cpp`
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraPathGuidedTransition.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraTestObjects.h`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraCompositionPreservingTransitionTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: cache the typed outer `AComposableCameraPlayerCameraManager` once in
  `TransitionEnabled`. CompositionPreserving resolves controlled pawn through
  that cache. PathGuided initializes its intermediate camera with that cache
  instead of player index 0.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Transitions.Base.CachesOuterPCM` and
  `System.Engine.ComposableCameraSystem.Transitions.CompositionPreserving.ResolvesControlledPawnFromOuterPCM`.
- Test blocker: automation tests added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run them from IDE /
  Unreal Editor. PathGuided's private intermediate-camera path still needs an
  IDE compile plus a non-first-player manual smoke test.
- Avoid next time: shared runtime context should live on the base class when
  more than one transition needs it. Do not hard-code player index 0 from a
  transition instance.
- Possible conflicts: Level Sequence and other no-PCM paths still pass through
  `nullptr`; `AComposableCameraCameraBase::Initialize(nullptr)` already supports
  that mode.

## 2026-06-12 - CompositionPreserving mixed driving rotation with raw target location

- Symptom: the controlled pawn could still drift out of the expected framing
  even after the transition resolved the right pawn and did not hard-cut.
- Trigger / repro: transition from camera A to camera B where B has a different
  rotation and world position from A, then move the subject during the blend.
- Why it happens: the previous implementation rebuilt only the source side
  around `R'`, then blended that source location toward raw target world
  location while forcing output rotation back to `R'`.
- Root cause: location and rotation were no longer in the same composition
  space. `R'` represented the driving rotation, but target location still
  represented B's evaluated pose under `R_B`.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Transitions/ComposableCameraCompositionPreservingTransition.h`
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraCompositionPreservingTransition.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraCompositionPreservingTransitionTests.cpp`
  - `Docs/DesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: capture both source and target subject offsets at transition start. This
  was later refined by the 2026-06-12 final-collapse entry: source offset stays
  captured, but target offset is recomputed live so the output converges to B.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Transitions.CompositionPreserving.RebuildsSourceFromMovingSubject`.
- Test blocker: automation test updated, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: whenever a transition overrides rotation, recompute location
  in the same rotation / composition space. Do not blend toward an endpoint
  world location after changing the rotation frame.
- Possible conflicts: CompositionPreserving no longer treats raw B location as
  the direct positional target during the blend. B's start composition relative
  to the subject is still represented by the captured target offset.

## 2026-06-12 - CompositionPreserving transition hard-cuts when wrapper time is unset

- Symptom: `UComposableCameraCompositionPreservingTransition` appears not to
  preserve the controlled pawn during a transition.
- Trigger / repro: add a CompositionPreserving transition, assign a valid
  `DrivingTransition` with a non-zero duration, but leave the outer wrapper's
  `TransitionTime` unset or zero.
- Why it happens: the base transition `Evaluate` decrements the outer wrapper's
  `RemainingTime` before `OnEvaluate`. With `RemainingTime == 0`, the wrapper
  finishes on the first frame and returns the target pose, so the subject
  capture and rebuilt source pose never affect output. In the default
  `ControllerControlledPawn` mode, the transition also resolved actors without
  passing its outer `AComposableCameraPlayerCameraManager`, so multi-controller
  worlds could select the world's first controller pawn instead of the PCM
  owner's pawn.
- Root cause: `OnBeginPlay` always pushed the wrapper's `TransitionTime` into
  the driving transition, but did not adopt the driving transition's authored
  duration when the wrapper duration was unset. `ResolveSubjectActor` also
  passed `nullptr` for the PCM even though runtime transition instances are
  outered under a director / PCM chain.
- Touched files:
  - `Source/ComposableCameraSystem/Private/Transitions/ComposableCameraCompositionPreservingTransition.cpp`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraCompositionPreservingTransitionTests.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: when wrapper `TransitionTime <= 0` and `DrivingTransition` has a valid
  duration, set the wrapper transition time and remaining time from the driving
  transition before the base first-frame finish check can collapse the blend.
  Resolve `ControllerControlledPawn` through the owning PCM so the owning
  player controller wins over world-first-controller fallback. A later
  2026-06-12 entry moved that PCM lookup into the transition base class.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.Transitions.CompositionPreserving.UsesDrivingTransitionTimeWhenWrapperTimeUnset`
  and
  `System.Engine.ComposableCameraSystem.Transitions.CompositionPreserving.ResolvesControlledPawnFromOuterPCM`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: wrapper transitions that delegate timing must either require
  an explicit outer duration or adopt the inner transition duration before the
  base class can apply the first-frame remaining-time finish check. Runtime
  transitions that expose `ControllerControlledPawn` must pass their owning PCM
  into `ResolveActorInput`, not rely on world fallback.
- Possible conflicts: the duration-adoption behavior is local to
  CompositionPreserving. Other wrapper transitions still require their wrapper
  duration to be authored explicitly.

## 2026-06-03 - Runtime Previewer Slate include path compile failure

- Symptom: `SComposableCameraRuntimePreviewer.cpp` failed to compile with
  `C1083: Cannot open include file: 'Widgets/Layout/SHorizontalBox.h'`.
- Trigger / repro: compile the UE5.6 plugin after adding Runtime Previewer.
- Why it happens: `SHorizontalBox` is declared through `Widgets/SBoxPanel.h` in
  UE5.6. `Widgets/Layout/SHorizontalBox.h` is not an engine header.
- Root cause: new Runtime Previewer toolbar code used an invented Slate include
  path instead of the existing local include pattern.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimePreviewer.cpp`
- Fix: replaced `Widgets/Layout/SHorizontalBox.h` with `Widgets/SBoxPanel.h`.
- Regression-test name: IDE compile of `ComposableCameraSystemEditor`.
- Test blocker: project rules prohibit Codex from invoking UBT, Build.bat,
  Unreal Editor, or automation tests from shell. User must rerun IDE compile.
- Avoid next time: grep existing Slate widget files for include patterns before
  introducing a new Slate header path.
- Possible conflicts: none expected; existing editor files already include
  `Widgets/SBoxPanel.h` for `SHorizontalBox`.

## 2026-06-03 - Runtime Previewer character proxy intersects preview floor

- Symptom: character preview appears half underground in Runtime Previewer.
- Trigger / repro: open Runtime Previewer during PIE with a Character pawn whose
  skeletal mesh component has a negative Z offset relative to the pawn root.
- Why it happens: Runtime Previewer uses the pawn transform as the preview
  reference frame, while `FAdvancedPreviewScene` places its floor at Z=0. UE
  Characters often put the skeletal mesh below the capsule/root origin, so the
  floor cuts through the mesh.
- Root cause: preview floor height was fixed instead of derived from the
  pawn-local proxy bounds.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimePreviewerTests.cpp`
- Fix: compute floor offset from proxy bounds minimum Z and call
  `FAdvancedPreviewScene::SetFloorOffset` after proxy sync. This moves only the
  preview floor, not the pawn-relative camera or proxy transforms.
- Regression-test name:
  `ComposableCameraSystem.RuntimePreviewer.ComputeFloorOffsetForBounds`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: for pawn-relative previews, treat `FAdvancedPreviewScene`
  floor as a visual aid that must adapt to preview bounds; do not assume pawn
  origin equals floor contact.
- Possible conflicts: none expected. Shot Editor keeps world-space preview
  transforms and does not use this pawn-origin-relative floor rule.

## 2026-06-03 - Runtime Previewer does not follow PIE after first frame

- Symptom: Runtime Previewer opens with correct height, but then appears frozen
  while the player keeps moving in PIE.
- Trigger / repro: open Runtime Previewer during PIE, bind a runtime camera, then
  move the controlled pawn or camera.
- Why it happens: the toolkit pushes new runtime data every debug tick, but the
  preview scene synchronization was performed only from the viewport client's
  tick path. A docked editor viewport can sleep unless Slate is explicitly
  invalidated, so fresh data may not repaint or resync the proxy.
- Root cause: `SetPreviewData` stored the new snapshot without forcing an
  immediate proxy/floor refresh or `SEditorViewport::Invalidate()`.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraRuntimePreviewer.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: added `RefreshPreviewNow()` on the viewport client, call it from
  `SetPreviewData`, and invalidate both the viewport client and
  `SEditorViewport` whenever live data or clear state is pushed.
- Regression-test name: manual PIE Runtime Previewer live-sync check.
- Test blocker: this bug depends on Slate active-timer / dock-tab repaint
  behavior. Project rules prohibit Codex from launching Unreal Editor or
  automation tests from shell, so the user must verify in IDE / Editor PIE.
- Avoid next time: editor preview widgets that receive external per-frame data
  must invalidate themselves at the data handoff point, not only inside the
  viewport tick.
- Possible conflicts: only Runtime Previewer uses this immediate refresh path.
  Graph debug overlays still use normal Slate repaint after snapshot values are
  copied.

## 2026-06-03 - Runtime Previewer swaps camera orbit into character rotation

- Symptom: when rotating the camera in PIE while the character is visually
  still, Runtime Previewer appears to rotate the character while the camera
  marker stays mostly fixed.
- Trigger / repro: open Runtime Previewer during PIE, bind a runtime camera,
  rotate the game camera without moving the character.
- Why it happens: Runtime Previewer used the controlled pawn actor transform as
  the reference frame. Some pawn setups rotate the actor/root/control frame as
  camera input changes while the visible mesh remains still. Converting camera
  and proxy transforms through that root frame cancels the camera orbit and
  pushes the rotation onto the character proxy.
- Root cause: preview reference frame represented pawn root, not the visible
  subject being drawn.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SComposableCameraRuntimePreviewer.h`
  - `Source/ComposableCameraSystemEditor/Private/Toolkits/ComposableCameraTypeAssetEditorToolkit.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimePreviewerTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: store a `SubjectWorldTransform` in preview data and make all proxy,
  camera, and movement-arrow math subject-relative. Subject selection prefers a
  valid skeletal mesh component, then static mesh component, then pawn actor
  transform. Reference scale is stripped.
- Regression-test name:
  `ComposableCameraSystem.RuntimePreviewer.VisualSubjectReferenceKeepsCameraOrbit`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: for visual preview tools, choose the reference frame from
  the visual subject being drawn, not from a controlling root that may rotate
  for gameplay/camera bookkeeping.
- Possible conflicts: camera relation values now report against the visible
  subject frame instead of pawn root. This is intended for Runtime Previewer and
  does not affect runtime camera evaluation.

## 2026-06-03 - Runtime Previewer still rotates skeletal character after subject-relative fix

- Symptom: after switching from pawn-root-relative preview math to
  subject-relative math, rotating the camera in PIE can still make the Runtime
  Previewer skeletal character appear to rotate.
- Trigger / repro: open Runtime Previewer during PIE, bind a runtime camera, and
  rotate the camera while the visible character should remain stationary.
- Why it happens: `SubjectWorldTransform` was based on the skeletal mesh
  component transform, but the proxy copies the live component-space bone
  transforms directly. If the source animation/controller path writes yaw into
  the skeleton root bone, that root-bone yaw is still present in the copied pose.
- Root cause: the skeletal proxy anchor did not include the root bone world
  transform, so root-bone global yaw was treated as local pose rotation.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Toolkits/ComposableCameraTypeAssetEditorToolkit.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimePreviewerTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: added `MakeSkeletalSubjectWorldTransform`, which anchors skeletal
  previews to `ComponentSpaceTransforms[0] * ComponentWorldTransform`. The
  proxy component is then placed relative to that root-bone anchor, cancelling
  copied root-bone yaw while preserving child-bone pose.
- Regression-test name: superseded by
  `ComposableCameraSystem.RuntimePreviewer.SkeletalRootTransformIsPreservedInProxy`,
  which keeps the visual root transform synchronized while camera marker math
  stays decoupled from subject rotation.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: when copying skeletal component-space transforms into a
  proxy, decide whether the root bone is subject transform or pose detail. Do
  not anchor at the component when the copied root bone can carry global yaw.
- Possible conflicts: skeletal preview uses the root-bone world transform as
  the origin anchor, but no longer strips real visual-root rotation from the
  drawn proxy. Local child-bone pose still copies from the live pawn.

## 2026-06-03 - Runtime Previewer fakes camera rotation during character strafe

- Symptom: when pressing A in PIE so the character moves left in camera space,
  Runtime Previewer shows the camera rotating even though the PIE camera itself
  has not rotated.
- Trigger / repro: open Runtime Previewer during PIE, bind a runtime camera,
  hold A to move the controlled character left while keeping the camera
  rotation unchanged.
- Why it happens: camera marker math used the same
  `SourceWorldTransform.GetRelativeTransform(SubjectWorldTransform)` path as
  pawn proxy math. If the visual subject/root/pose rotates while strafing, that
  inverse subject rotation is applied to the runtime camera marker too.
- Root cause: Runtime Previewer coupled camera marker rotation to subject
  rotation instead of using the camera's final runtime rotation as the sole
  source of camera orientation.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimePreviewerTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: added `MakeCameraPreviewTransform`, which subtracts subject translation
  but preserves the runtime camera rotation. Pawn proxy pose math still uses
  the visible-subject-relative transform path.
- Regression-test name:
  `ComposableCameraSystem.RuntimePreviewer.CameraPreviewIgnoresSubjectRotation`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: do not share one relative-transform helper between visual
  subject normalization and camera marker orientation. Camera rotation in the
  preview must come only from the runtime camera pose.
- Possible conflicts: camera relative location is subject-origin-relative with
  world/camera rotation preserved. Pawn proxy transforms were later changed to
  the same translation-only rule so real character rotation remains visible.

## 2026-06-03 - Runtime Previewer drops protagonist transform sync

- Symptom: after decoupling camera marker rotation from subject rotation,
  Runtime Previewer no longer synchronizes the protagonist's live transform
  rotation.
- Trigger / repro: open Runtime Previewer during PIE, bind a runtime camera, and
  rotate or strafe the controlled character so the protagonist transform changes
  while the camera does not rotate.
- Why it happens: pawn proxy transforms still used
  `SourceWorldTransform.GetRelativeTransform(SubjectWorldTransform)`. That path
  removes subject rotation. It is useful for fully local math, but wrong for
  drawing a live character proxy whose transform rotation should remain visible.
- Root cause: Runtime Previewer used one "subject-relative" transform rule for
  two different jobs: removing world translation and normalizing orientation.
  Camera/character decoupling needs translation removal only.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.h`
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraRuntimePreviewerViewportClient.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraRuntimePreviewerTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: added `MakeTranslationRelativeTransform` and use it for pawn proxy
  spawn/sync. The helper subtracts subject translation but preserves the source
  world rotation and scale. Camera marker math now uses the same
  translation-only rule through `MakeCameraPreviewTransform`.
- Regression-test names:
  `ComposableCameraSystem.RuntimePreviewer.TranslationRelativeTransformPreservesRotation`
  and
  `ComposableCameraSystem.RuntimePreviewer.SkeletalRootTransformIsPreservedInProxy`.
- Test blocker: automation tests added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run them from IDE /
  Unreal Editor.
- Avoid next time: name helper functions by the transform components they
  remove. "Relative" was too broad and hid that rotation was also being
  stripped.
- Possible conflicts: character transform rotation is now visible in the
  preview. Camera marker rotation remains driven only by the runtime camera
  pose, so the earlier fake camera rotation should remain fixed.

## 2026-06-12 - Spline node stalls with SimpleSpring move interpolator

- Symptom: a `UComposableCameraSplineNode` using `MoveInterpolator =
  UComposableCameraSimpleSpringInterpolator` does not visibly advance along the
  spline.
- Trigger / repro: configure a BuiltInSpline node with `MoveMethod` Automatic or
  ClosestPoint, assign SimpleSpring as `MoveInterpolator`, then tick while the
  desired normalized spline position changes.
- Why it happens: Spline stores `Rail->CurrentPositionOnRail` from the
  interpolator return value each frame. That path expects `Run()` to return the
  absolute smoothed position.
- Root cause: `TSimpleSpringInterpolatorTraits<double>::Damp` returned only the
  damped delta (`Target - Current` progress), while the vector, rotator, and
  quat SimpleSpring paths returned absolute values. Any double interpolator
  reset from a non-zero smoothed value could collapse back toward a small delta.
- Touched files:
  - `Source/ComposableCameraSystem/Public/Interpolator/ComposableCameraSimpleSpringInterpolator.h`
  - `Source/ComposableCameraSystem/Private/Tests/ComposableCameraBugFixTests.cpp`
  - `Docs/TechDoc.md`
  - `Docs/BugLog.md`
- Fix: make the double SimpleSpring trait return `CurrentValue + DampedDelta`,
  matching the `TCameraInterpolator` contract. Vector SimpleSpring traits now
  treat the scalar helper result as an absolute component value so they do not
  double-add `CurrentValue`.
- Regression-test names:
  `System.Engine.ComposableCameraSystem.Interpolator.SimpleSpring.DoublePerFrameResetProgressesTowardTarget`
  and
  `System.Engine.ComposableCameraSystem.Interpolator.SimpleSpring.VectorPerFrameResetDoesNotDoubleAddCurrent`.
- Test blocker: automation test added, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: when adding interpolator value-type specializations, test the
  per-frame `Reset(LastOutput, Target) -> Run(DeltaTime)` pattern and assert
  that `Run()` returns an absolute value.
- Possible conflicts: double SimpleSpring users that reset from `0` to a delta
  keep the same result. Users that reset from a non-zero smoothed state, such as
  Spline, FocusPull, and VolumeConstraint, now continue toward the target
  instead of treating the damped delta as the final value. Vector SimpleSpring
  behavior is intended to remain unchanged.

## 2026-06-13 - Shot Editor viewport toolbar uses wrong SOverlay include

- Symptom: ComposableCameraSystemEditor compile fails with
  `C1083: Cannot open include file: 'Widgets/Layout/SOverlay.h'`.
- Trigger / repro: compile the editor module after adding the Shot Editor
  viewport floating toolbar.
- Why it happens: the new `SShotEditorRoot.cpp` include used the wrong Slate
  header path for `SOverlay`.
- Root cause: `SOverlay` lives at `Widgets/SOverlay.h`; `Widgets/Layout/`
  contains layout widgets like boxes and splitters, not this overlay header.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SShotEditorRoot.cpp`
  - `Docs/BugLog.md`
- Fix: replace `#include "Widgets/Layout/SOverlay.h"` with
  `#include "Widgets/SOverlay.h"`.
- Regression-test name: `ComposableCameraSystemEditor IDE compile`.
- Test blocker: no focused automation test can catch a missing C++ include
  without compiling the module, and project rules prohibit Codex from invoking
  UBT / IDE compilation from shell. User must compile in Rider or Visual Studio.
- Avoid next time: for Slate widgets whose path is uncertain, grep a known UE
  source/include reference or prefer the canonical engine header path before
  committing.
- Possible conflicts: none expected; only include path changed.

## 2026-06-13 - Shot Editor Reset toolbar action enabled outside Free mode

- Symptom: Shot Editor viewport `Reset` button stays clickable in Drag and
  Lock even though those modes already reassert the solved Shot camera every
  tick.
- Trigger / repro: open Shot Editor, bind any Shot, stay in Drag or Lock mode,
  observe the floating viewport toolbar.
- Why it happens: the toolbar action-state helper treated `ResetView` like a
  generic active-Shot command instead of a Free-camera recovery command.
- Root cause: `ResetView` was grouped with HUD / Guides toggles in
  `IsToolbarActionEnabled`, while `FrameTargets` alone carried the Free-mode
  gate.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/ComposableCameraShotViewportToolbarUtils.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SShotEditorRoot.cpp`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraShotEditorTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/BugLog.md`
- Fix: remove the visible `Copy` toolbar action and gate both `FrameTargets`
  and `ResetView` on active Shot plus `EShotEditorMode::Free`.
- Regression-test name:
  `ComposableCameraSystem.ShotEditor.ViewportToolbarActionState`.
- Test blocker: automation test updated, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: model toolbar actions by user intent first. View-recovery
  actions belong to Free mode; always-on debug toggles should be separate.
- Possible conflicts: Ctrl+Alt+C still copies the viewport camera transform as
  a hidden/debug shortcut, but the floating toolbar no longer exposes Copy.

## 2026-06-13 - Shot Editor reverse-solve local shadows viewport AspectRatio member

- Symptom: ComposableCameraSystemEditor compile fails with
  `C4458: declaration of 'AspectRatio' hides class member` in
  `ComposableCameraShotEditorViewportClient.cpp`.
- Trigger / repro: compile the editor module after restoring the Shot Editor
  Free-mode reverse-solve path.
- Why it happens: `FComposableCameraShotEditorViewportClient` inherits from
  `FEditorViewportClient`, which already has an `AspectRatio` member. The new
  reverse-solve code declared a local variable with the same name inside a
  member function.
- Root cause: the local variable used a generic viewport-math name instead of a
  specific one, and MSVC warning C4458 is treated as an error in this build.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraShotEditorViewportClient.cpp`
  - `Docs/BugLog.md`
- Fix: rename the local to `ViewportAspectRatio` and update all uses in the
  reverse-solve projection math.
- Regression-test name: `ComposableCameraSystemEditor IDE compile`.
- Test blocker: no focused automation test can catch this C++ warning-as-error
  without compiling the module, and project rules prohibit Codex from invoking
  UBT / IDE compilation from shell. User must compile in Rider or Visual Studio.
- Avoid next time: inside `FEditorViewportClient` subclasses, use
  domain-specific local names such as `ViewportAspectRatio` instead of broad
  names that may collide with inherited engine members.
- Possible conflicts: none expected; the rename does not change projection
  math.

## 2026-06-13 - Shot Editor floating toolbar covers diagnostic HUD

- Symptom: Shot Editor viewport floating toolbar appears in the top-left corner
  and covers the diagnostic HUD text.
- Trigger / repro: open Shot Editor with diagnostic HUD enabled and observe the
  floating Reset / HUD / Guides toolbar in the same corner as the HUD readout.
- Why it happens: both overlays were anchored to `HAlign_Left` /
  `VAlign_Top`.
- Root cause: the toolbar was introduced as a viewport-local overlay without
  considering the existing top-left diagnostic overlay owned by the viewport
  client.
- Touched files:
  - `Source/ComposableCameraSystemEditor/Private/Widgets/SShotEditorRoot.cpp`
  - `Source/ComposableCameraSystemEditor/Public/Widgets/SShotEditorRoot.h`
  - `Source/ComposableCameraSystemEditor/Private/Widgets/ComposableCameraShotViewportToolbarUtils.h`
  - `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraShotEditorTests.cpp`
  - `Docs/EditorDesignDoc.md`
  - `Docs/BugLog.md`
- Fix: move the floating toolbar to the top-right corner and add a collapsible
  `Tools +/-` control that hides Reset / HUD / Guides when collapsed.
- Regression-test name:
  `ComposableCameraSystem.ShotEditor.ViewportToolbarActionState`.
- Test blocker: automation test updated, but project rules prohibit Codex from
  invoking Unreal Editor automation from shell. User must run it from IDE /
  Unreal Editor.
- Avoid next time: place new viewport overlays against existing paint-time
  overlays first; top-left belongs to diagnostic text unless the design doc
  explicitly changes that.
- Possible conflicts: on very narrow viewport widths, the top-right toolbar may
  overlap scene content, but it no longer competes with the diagnostic HUD and
  can be collapsed to the small Tools button.

## 2026-09-29 - Bulk Patch expiration depends on caller retaining its handle

- Status: fixed in source on 2026-10-05; see the follow-up entry below.
  Regression and runtime fix await IDE compilation and editor execution.
- Symptom: `ExpireAllPatchesOnContext` can leave a live Patch and its evaluator
  running after the caller has discarded the handle returned by `AddCameraPatch`.
- Trigger / repro: add a Manual-only Patch, let its enter envelope finish,
  release all strong references to its handle, run garbage collection, then
  call `ExpireAllPatchesOnContext`. Evaluate past the exit duration. The Patch
  should disappear, but remains registered. A second Patch whose handle is
  retained does expire, demonstrating the lifetime-dependent difference.
- Why it happens: the instance remains strongly owned by `ActivePatches`, while
  its handle back-link is deliberately weak. `ExpireAll` calls
  `ExpirePatch(Instance->Handle.Get(), ...)`; a collected handle resolves to null
  and the individual expiration function returns before changing instance state.
- Root cause: manager-owned bulk cleanup is routed through an optional
  caller-owned access object rather than the manager's live instance.
- Touched files: `Docs/BugLog.md`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraPatchTests.cpp`.
- Initial proposed fix (applied on 2026-10-05): share instance-level expiration logic between
  `ExpirePatch` and `ExpireAll`; preserve exit-duration overrides and idempotency.
  Do not make handle retention a requirement for context-wide cleanup.
- Regression-test name:
  `ComposableCameraSystem.Patches.ExpireAllWithoutRetainedHandle`.
  It uses actual garbage collection, compares retained and released handles,
  and checks both the exit phase and eventual evaluator destruction.
- Verification blocker: project rules require Rider / Visual Studio compilation
  and IDE / editor-side automation. Codex has not run either. Compile the new
  test in the IDE and run it to confirm the reported failure; repeat after a fix.
- Avoid next time: cleanup APIs should traverse the state they own directly.
  Test bulk cleanup after optional public handles are collected.
- Possible conflicts: Blueprint context cleanup and Manual-only patches are
  affected. Duration / Condition may still retire a Patch independently.
  Director `DestroyAll` already traverses instances directly; Sequencer uses a
  separate overlay map. Keep those paths and individual-handle behavior intact.

## 2026-10-02 - PIE trial must preserve gameplay camera frame memoization

- Symptom: pre-compilation review found that a trial property write could make
  a shared camera evaluate twice in one frame, advancing state twice.
- Trigger / repro: evaluate a gameplay camera once; apply a live trial before
  another evaluation path reaches the same camera in that frame; evaluate it
  again. Both same-frame calls must return the first evaluated pose.
- Why it happens / root cause: the initial editor prototype reused
  `InvalidateTickCache`, whose documented scope is non-DAG external evaluators
  such as Sequencer. Gameplay live edits do not own the snapshot DAG's cache.
- Touched files: `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraLiveEditSession.cpp`,
  `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraLiveEditTests.cpp`,
  `Docs/DesignDoc.md`, `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: trial writes change input values only. Normal evaluation consumes them
  next frame; no camera rebuild, activation, or cache invalidation occurs.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.PreservesFrameMemoization`.
  Added, not executed: compile and run in Rider / Visual Studio and the editor.
- Avoid next time: verify the documented owner/scope of a cache bypass before
  borrowing it for a tool. Exercise edits between repeated same-frame reads.
- Possible conflicts: damping, spline progress, Action hooks, transient camera
  lifetime, and property-transition clocks rely on one camera tick per frame.
  Existing Sequencer-owned cache invalidation remains unchanged.

## 2026-10-02 - PIE trial reset must retain a newly Modifier-owned literal

- Superseded later on 2026-10-02: requested trial-over-driver behavior now uses
  an independent evaluation layer. Reset removes that layer immediately even
  for slotless Modifier-owned fields. The named regression was updated to
  verify restoration of the current driver rather than blocked restoration.

- Symptom: pre-compilation review found that Reset could drop a pending trial
  record without restoring its original literal value.
- Trigger / repro: trial an unwired FOV with no default/exposed data slot;
  let a Modifier acquire that property; press Reset while the Modifier owns it.
- Why it happens / root cause: restoring a property directly would overwrite
  the active Modifier, but no lower slot exists to restore underneath it. The
  initial reset loop cleared pending state even when the runtime write failed.
- Touched files: `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraLiveEditSession.h`,
  `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraLiveEditSession.cpp`,
  `Source/ComposableCameraSystemEditor/Private/Widgets/SComposableCameraLiveEditPanel.cpp`,
  `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraLiveEditTests.cpp`,
  `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: existing lower slots can reset without touching the Modifier-owned
  member. Slotless resets return failure and retain trial values until ownership
  releases or PIE ends; UI reports the pending reset rather than success.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.ParameterAndModifierOwnership`.
  Added, not executed: compile and run in Rider / Visual Studio and the editor.
- Avoid next time: treat restore success and record disposal as separate steps;
  test ownership changes between trial creation and Reset.
- Possible conflicts: generic and Custom Modifier field ownership must remain
  higher priority. This tool does not unregister their bindings or change
  modifier transition/lifecycle behavior.

## 2026-10-02 - PIE live-edit binding assumed a smart runtime node pointer

- Symptom: UE5.6 Editor-module compilation fails with C2228 in
  `ComposableCameraLiveEditSession.cpp:133`, followed by C3536, C2737 and C2446.
- Trigger / repro: compile `UE5_6Editor` in Rider / Visual Studio with the
  PIE live-edit implementation. The local build log records the failing target
  as this UE5_6 project using UE5.6.1.
- Why it happens / root cause: the binding loop used `.Get()` on an element of
  the existing `TArray<UComposableCameraCameraNodeBase*> CameraNodes`, assuming
  it had the same `TObjectPtr` representation as asset `NodeTemplates`.
  The three subsequent errors are cascades from the invalid initializer.
- Touched files:
  `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraLiveEditSession.cpp`,
  `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraLiveEditTests.cpp`,
  `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: read the runtime array element directly into a typed local pointer.
  Preserve the weak session references and the existing runtime container API.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.DefaultsAndSlotShapes`.
  Strengthened binding checks for the selected camera and selectable runtime
  node, with early failure before dereferencing an unbound editing proxy.
- Verification blocker: this syntax error requires an IDE compilation pass
  before automation can execute. Project rules forbid shell builds/tests.
  Recompile `UE5_6Editor` in Rider / Visual Studio, then run the named test.
- Avoid next time: inspect the exact container declaration before extracting
  an element. Related history: 2026-07-15 generic Modifier pointer-expression
  compilation failures; raw pointers and `TObjectPtr` cannot be interchanged
  by assuming identical member functions.
- Possible conflicts: no runtime layout, node ownership, pin resolution,
  Modifier behavior, or source-asset serialization changes. Other `CameraNodes`
  consumers continue to use the existing raw-pointer API.

## 2026-10-02 - Generic PIE cache refresh must retain owned runtime resources

- Symptom: source review of the expanded all-parameter refresh path found that
  rerunning ordinary initialization could add collision components or duplicate
  MixingCamera child actors every time a parameter changed.
- Trigger / repro: edit ImpulseResolution VelocityDamping / Interpolator several
  times and Reset; count its sphere components. Edit MixingCamera Cameras, then
  switch mixing enum parameters repeatedly; count owned child cameras.
- Why it happens / root cause: OnInitialize builds derived caches but also
  creates lifetime resources. It is not an idempotent generic refresh contract.
  Existing MixingCamera initialization appends to CameraInstances and ordinary
  ImpulseResolution initialization always allocates another sphere.
- Touched files: node base, MixingCamera and ImpulseResolution headers/cpps;
  `Private/Tests/ComposableCameraLiveEditTests.cpp` in the Editor module;
  `Docs/DesignDoc.md`, `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`,
  `Docs/ExecutionFlowExamples.md`, `Docs/BugLog.md`.
- Fix: editor-only OnLiveEditRefresh defaults to initialization, while resource
  owners specialize it. ImpulseResolution only rebuilds its typed interpolator;
  MixingCamera destroys/clears children and rebuilds them only for Cameras edits.
  Trial values are restored to the underlying layer after event-time refresh.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.RefreshReusesImpulseComponent`.
  Added, not run. Project rules require IDE compilation and editor automation.
  MixingCamera manual verification requires a PCM-backed PIE context: edit its
  Cameras array repeatedly, Reset, and confirm no obsolete children remain;
  changing MixMode must preserve child count and identities.
- Avoid next time: distinguish configuration caches from lifetime resources;
  audit every initialization override before adding a generic refresh caller.
- Possible conflicts: overlaps, input bindings, occlusion-material restoration,
  nested camera lifetime and interpolator state. UE5.6 BindActionValue already
  deduplicates action bindings; OcclusionFade initialization restores its previous
  overrides. Camera DAG memoization and Modifier clocks are unchanged.

## 2026-10-02 - Compound pin refresh overwrote nested PIE trial values

- Symptom: an inline interpolator Speed edit could revert to the lower pin
  default while refreshing the edited node's typed interpolator.
- Trigger / repro: Start -> PivotDamping; set UpwardInterpolator to IIR Speed=2,
  start PIE, then change Speed to 7 in Live Editing. Refresh and tick the node.
- Why it happens / root cause: the trial suppression guard was placed in pin
  declaration rather than AutoApplySubobjectPinValues. Refresh applied lower
  compound defaults into the trial-owned object before rebuilding its cache.
- Related history / blast radius: reviewed the resource-refresh entry above and
  compound pin consumers. Declaration must continue reporting the full schema;
  only applying lower values to an actively overridden root must be suppressed.
- Touched files: CameraNodeBase.cpp, ComposableCameraLiveEditTests.cpp,
  TechDoc.md and BugLog.md.
- Fix: move the guard into AutoApplySubobjectPinValues. Cache refresh retains
  all children of the trial root; normal initialization and Reset still resolve
  the lower configuration.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.NestedObjectsArraysAndCurveRoundTrip`.
  Checks Speed=7 before and after tick and saved compound default reconstruction.
  Added, not run; compile and run through IDE/editor per project rules.
- Avoid next time: test nested values across both refresh and execution; place
  precedence checks in mutation paths, never schema discovery.
- Possible conflicts: interpolator cache construction and compound pin defaults.
  No changes to wire storage, shipping execution or graph declaration behavior.

## 2026-10-02 - PIE trial actor references escaped the selected world

- Symptom: a reference picked from another PIE world could enter a selected
  camera's trial; an editor actor without a PIE counterpart could remain live.
- Trigger / repro: run two PIE worlds, select a camera in one and assign an
  actor from the other to ActorsForDynamicFoV; repeat with an unmapped editor actor.
- Why it happens / root cause: world remapping treated any PIE reference as
  already mapped and ignored missing mappings when writing runtime trials.
- Related history / blast radius: reviewed pending-trial lifetime and resource
  entries above; audited candidate writes, Apply preflight and PIE detachment.
- Touched files: ComposableCameraLiveEditSession.cpp,
  ComposableCameraLiveEditTests.cpp, EditorDesignDoc.md, TechDoc.md and BugLog.md.
- Fix: require the selected PIE world. Resolve counterparts by actor GUID when
  needed; reject missing actor/component mappings before creating an override,
  and restore the accepted proxy value. Selected-world spawned actors still
  support trials but cannot be saved as defaults without an editor counterpart.
- Regression-test name: `ComposableCameraSystem.Editor.LiveEdit.WorldReferenceScope`.
  Covers cross-world rejection, accepted-value rollback, selected-world trials,
  blocked asset write and clearing unmappable references on PIE end. Added, not
  run; IDE/editor compilation and automation required.
- Avoid next time: world type alone does not prove instance identity; validate
  every mapping result before copying references into a runtime owner.
- Possible conflicts: Actor/component pickers and multi-PIE sessions. Remapping
  walks owned proxy objects only; it never edits external actors or assets.

## 2026-10-02 - Repeated nested trial copies reused stale subobjects

- Symptom: the second nested edit could keep the first trial value; Apply could
  retain an older source interpolator value, and rollback could restore a stale
  accepted snapshot.
- Trigger / repro: Start -> PivotDamping, IIR Speed=2. Trial Speed=7, then 9;
  force a rejected edit to 11 by ending PIE. Verify runtime/rollback=9, Apply,
  then verify source and rebuilt compound default=9.
- Why it happens / root cause: CopyCompleteValue followed by InstanceSubobjects
  finds an existing same-name destination subobject and reuses it without
  copying the new source contents. It is an initialization operation, not a
  repeated deep-copy contract. Plain duplication can also propagate RF_Transient
  from an editor proxy into a saved asset's child object.
- Related history / blast radius: checked the nested-refresh and resource
  entries above; audited all CopyValue / SetLiveEditProperty consumers. The same
  copy routine serves runtime trials, editor baselines/accepted snapshots,
  rollback, Reset and authoring commits.
- Touched files: CameraNodeBase.h/.cpp, ComposableCameraLiveEditSession.cpp,
  ComposableCameraLiveEditTests.cpp, DesignDoc.md, EditorDesignDoc.md, TechDoc.md
  and BugLog.md.
- Fix: editor-only CopyLiveEditProperty duplicates owned references in the
  selected property with unique names, seeds owner/shared-object mappings and
  applies destination propagation flags. Two reference-replacement passes bind
  the new roots and remap their sibling references. All consumers share it.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.NestedObjectsArraysAndCurveRoundTrip`.
  Now covers two edits, rejected-edit rollback, latest saved contents, destination
  ownership and absence of transient flags on the saved child. Added, not run;
  project rules require IDE compilation and editor automation.
- Avoid next time: inspect instancing semantics before treating them as copying;
  always test a second write and a transient-to-authoring ownership round trip.
- Possible conflicts: inline subobjects, structs/containers holding instanced
  values, Undo references and GC. Copies occur only at editor event time, never
  in frame evaluation. External assets and actors are not duplicated.

## 2026-10-02 - Unedited runtime references blocked unrelated trial saves

- Symptom: editing FOV could fail because an unchanged runtime-only actor lived
  in ActorsForDynamicFoV; failed Apply could also remap the live editing proxy.
- Trigger / repro: populate the runtime actor array from a caller, including an
  actor in another PIE world; bind, edit only FOV and Apply. Then edit a selected
  PIE-only actor plus FOV and verify rejection leaves both source and proxy intact.
- Why / root cause: runtime writes and Apply remapped/validated the entire proxy;
  Apply performed that mutation before its source-conflict checks.
- History / blast radius: reviewed actor world-scope, owned-copy and atomic-source
  conflict entries above; audited Bind, WriteRuntimeProperty, Apply, Reset and
  DetachRuntime and all RemapWorldReferences consumers.
- Touched files: ComposableCameraLiveEditSession.cpp, ComposableCameraLiveEditTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: serialize/remap only selected root properties and their owned subobjects.
  Runtime writes use isolated typed candidates; Apply uses GC-rooted authoring
  candidates, validates every changed root before any source write and never
  mutates editing proxies on failure. Rehash maps/sets after reference changes.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.ChangedReferenceScopeAndAtomicSave`.
  Added, not compiled/run; full IDE compile and editor automation required.
- Avoid next time: validation scope must match commit scope; preflight must not
  mutate working copies. Include unrelated caller-driven references in tests.
- Possible conflicts: actor/component, weak/lazy/soft references and nested
  containers; counterpart-world rejection remains intact. External objects are
  neither traversed nor edited.

## 2026-10-02 - Reset retained obsolete source-conflict snapshots after Undo

- Symptom: after Apply -> Undo -> Reset, subsequent trials could never Apply even
  though the user had explicitly discarded the previous trial.
- Trigger / repro: FOV 79 -> trial 101 -> Apply -> Undo -> Reset -> trial 112 -> Apply.
- Why / root cause: Reset cleared runtime overrides and proxy baselines but left
  SourceValues / SourceDefaults pointing at the undone authoring state.
- History / blast radius: reviewed atomic conflict and trial/Modifier ownership
  history; checked all Reset, Bind and Apply consumers and camera-switch gating.
- Touched files: ComposableCameraLiveEditSession.cpp, ComposableCameraLiveEditTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: only after a complete Reset succeeds, capture current source signatures
  for every bound node. Failed resets keep their original conflict state.
- Regression-test name: `ComposableCameraSystem.Editor.LiveEdit.AssetUndo` now
  covers Undo/Redo visible defaults and a new trial after Undo/Reset. Added, not
  compiled/run; requires IDE compile and editor execution.
- Avoid next time: treat Reset as a new source baseline, not just clearing dirty
  flags; test continued editing after Undo, not merely one Undo/Redo pair.
- Possible conflicts: concurrent source edits and runtime identity loss. Apply's
  conflict checks still reject unreset pending edits.

## 2026-10-02 - Native pin defaults diverged from authored defaults

- Symptom: an object picker could show an old or empty object after Apply;
  reconstructed Undo/Redo pins could retain defaults from another transaction.
- Trigger / repro: expose HitchcockZoom.FOVDeltaCurve as a pin, author curve A,
  trial curve B, Apply, Undo, Redo, and rebuild the graph. Compare template,
  RuntimePinOverrides and the native picker after each operation.
- Why / root cause: default allocation/setters updated only DefaultValue, while
  native object/text widgets use DefaultObject / DefaultTextValue. Reconstruction
  moved all old persistent defaults over freshly allocated restored defaults.
- History / blast radius: audited all SetPinDefaultOverride and camera-node
  ReconstructPins consumers, native K2 default decoding, copy/paste and Undo.
- Touched files: ComposableCameraNodeGraphNode.h/.cpp,
  ComposableCameraLiveEditTests.cpp, EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: decode all visible default fields from the same authored string. Normal
  reconstruction preserves its existing defaults; PostEditUndo reconstructs
  restored authoring defaults while preserving matching links.
- Regression-test names:
  `ComposableCameraSystem.Editor.LiveEdit.ObjectPinDefaultsUndoRoundTrip`,
  `ComposableCameraSystem.Editor.LiveEdit.AssetUndo`. Added, not compiled/run;
  IDE/editor verification must include existing graph sync/copy-paste tests.
- Avoid next time: compare visible widget values with durable values, including
  object pointers and Undo/reopen; a string alone is not every pin's UI value.
- Possible conflicts: normal Details, exposed pins and copy/paste. Their default
  reconstruction semantics remain unchanged; only Undo opts out of old defaults.

## 2026-10-02 - Applying schema changes could silently remove existing drivers

- Symptom: replacing/removing an interpolator could remove a wired or exposed
  compound pin; undriven removed pins could retain obsolete override records.
- Trigger / repro: wire or expose PivotDamping.UpwardInterpolator.Speed, trial
  UpwardInterpolator=None, Apply. Repeat with the graph closed. With no driver,
  author Speed=4, remove the root, Apply, then Undo.
- Why / root cause: Apply validated values but not prospective declarations;
  ReconstructPins legitimately breaks unmatched pins, and old override records
  were not pruned when their root no longer declared those compound pins.
- History / blast radius: reviewed source conflict/identity and compound-refresh
  history; audited graph pin reconstruction, exposure and durable camera/variable
  connections in both open-graph and closed-asset paths.
- Touched files: ComposableCameraLiveEditSession.cpp,
  ComposableCameraNodeGraphNode.h/.cpp, ComposableCameraLiveEditTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: reject the entire Apply before mutation when candidate name, direction,
  complete pin type or visibility would lose an existing wire/exposure. Permit
  undriven changes and transactionally prune only obsolete compound overrides
  beneath the edited root through a graph-node accessor.
- Regression-test names:
  `ComposableCameraSystem.Editor.LiveEdit.RejectsDrivenPinSchemaLoss`,
  `ComposableCameraSystem.Editor.LiveEdit.PreservesAuthoringGraphAndDrivers`.
  Added, not compiled/run; compile in IDE and execute in editor.
- Avoid next time: preflight schema consequences before invoking a reconstruct
  that intentionally drops unmatched pins. Test closed assets and subsequent Undo.
- Possible conflicts: variable Get/Set wires, exposed parameters, instanced
  configuration and Pin-as-Pin overrides. Default edits with unchanged pin shapes
  remain allowed; runtime trial schema changes remain allowed.

## 2026-10-02 - Undo graph notifications could resynchronize intermediate pins

- Symptom: an open toolkit's node PostEditUndo notifications could synchronize
  a partly reconstructed graph back into the asset while a transaction restored it.
- Trigger / repro: open an asset with camera wires, a variable getter, an exposed
  input and a BeginPlay chain; Apply two node defaults, Undo and Redo. Attach the
  toolkit-equivalent graph-change -> SyncToTypeAsset handler in automation.
- Why / root cause: SyncToTypeAsset guarded rebuild/sync reentry but not
  GIsTransacting; graph-node Undo callbacks notify separately as pins reconstruct.
- History / blast radius: reviewed graph rebuild reentry and Details coalescing
  history; inspected UE5.6 transaction restoration and all graph-sync entry points.
- Touched files: ComposableCameraNodeGraph.cpp, ComposableCameraLiveEditSession.cpp,
  ComposableCameraLiveEditTests.cpp, DesignDoc.md, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md, BugLog.md.
- Fix: SyncToTypeAsset refuses Undo/Redo-time callbacks; the transaction restores
  both asset and graph. Apply's final notification holds its sync guard to avoid
  a second toolkit sync. Ordinary editing transactions still synchronize normally.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.PreservesAuthoringGraphAndDrivers`.
  Compares unchanged durable fields, camera/variable wires, template identity,
  GUID/layout, caller slots and BeginPlay state across Apply/Undo/Redo/rebuild.
  Added, not compiled/run; existing graph-sync suite also needs editor execution.
- Avoid next time: test transactions with production notification callbacks;
  testing a graph without its owning toolkit misses synchronous reentry.
- Possible conflicts: graph Undo/Redo and Details rebuild scopes. Only transaction
  restoration is gated; ordinary editing and subsequent explicit sync remain valid.

## 2026-10-02 - Live-edit curve test used an obsolete field type

- Symptom: the new curve round-trip test assigned/compared UCurveFloat* directly
  to CameraOffset.ForwardOffsetDeltaByPitchCurve, which is FRuntimeFloatCurve.
- Compiler evidence: the local UnrealBuildTool Log.txt completed at 13:54:44
  for UE5_6.uproject / UE_5.6. Its complete error list contains C2679 at old
  test line 517 (assignment), C2678 at old line 520 (comparison), and cascading
  C2661 at line 520 (TestTrue). Current test source was modified afterward and
  contains the corrected ExternalCurve / EditorCurveData operations; a fresh
  IDE compile is still required to verify the fix and newer review changes.
- Trigger / repro: full IDE compile with WITH_DEV_AUTOMATION_TESTS enabled.
- Why / root cause: test assumed the old pointer field instead of reading the
  current node declaration; FRuntimeFloatCurve has separate ExternalCurve and
  EditorCurveData members.
- History / blast radius: checked current CameraOffset declaration and all new
  curve test consumers; runtime curve evaluation needs no change.
- Touched files: ComposableCameraLiveEditTests.cpp and BugLog.md.
- Fix: edit/assert ExternalCurve and an inline key through EditorCurveData.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.NestedObjectsArraysAndCurveRoundTrip`.
  Corrected, not compiled/run; full IDE compile and editor execution required.
- Avoid next time: verify tests against current declarations before handoff;
  exercise both inline and external data for native curve structs.
- Possible conflicts: none to runtime curve behavior; change is test-only.

## 2026-10-02 - Live Editing action labels were not centered

- Symptom: Apply to Asset and Reset Trial text sits left of each button's center;
  the shorter Reset label makes the offset more obvious.
- Trigger / repro: open the global Edit Window's Live Editing page and compare
  the labels with their equal-size button bounds, including disabled Reset Trial.
- Why / root cause: equal-size SBox containers and parent-slot VAlign centered
  the button widgets only. SButton defaults to HAlign_Fill / VAlign_Fill; its
  generated STextBlock retains left text justification across the wider content
  area. Explicit content alignment was omitted in the preceding UI layout change.
- History / blast radius: reviewed prior Shot Editor toolbar placement history;
  checked both action callsites and UE5.6 SButton/SBorder construction. The defect
  is local to Live Editing content layout, independent of trial/asset commands.
- Touched files: SComposableCameraLiveEditPanel.cpp, ComposableCameraLiveEditTests.cpp,
  EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: explicitly set both buttons' content HAlign and VAlign to Center while
  retaining their shared dimensions/padding and existing action delegates.
- Regression-test name:
  `ComposableCameraSystem.Editor.LiveEdit.ActionButtonTextAlignment`.
  Arranges the actual tagged buttons and checks text-content centers in enabled
  and disabled states at layout scales 1.0 and 1.5. Added, not compiled/run.
  Compile in Rider/Visual Studio and run automation in Unreal Editor; reopen the
  window to inspect the new construction settings and font appearance.
- Avoid next time: verify content geometry as well as outer button dimensions;
  shorter labels expose Fill/left alignment that longer labels can conceal.
- Possible conflicts: none to camera evaluation, trial state, Apply/Reset, or Undo.

## 2026-10-03 - Mesh Profile Context regression test called a nonexistent PCM API

- Symptom: C2039 for PushCameraContext at MeshProfileEffectsTests.cpp lines 134
  and 201 blocks UE5_6Editor compilation.
- Trigger / repro: compile the Mesh Profile changes in Rider/Visual Studio with
  WITH_DEV_AUTOMATION_TESTS enabled.
- Why / root cause: test setup assumed a PCM push API without checking the
  current declaration. Named activation owns the public path into EnsureContext.
- History / blast radius: reviewed context position/lifecycle and obsolete test
  API entries in this log; searched all PushCameraContext callers and inspected
  ActivateNewCamera overloads, named activation, and PopCameraContext.
- Touched files: ComposableCameraMeshProfileEffectsTests.cpp, TechDoc.md, BugLog.md.
- Fix: create/switch test Contexts through ActivateNewCamera(..., ContextName)
  and assert active names and restoration after pop. No PCM API added.
- Regression-test name:
  `ComposableCameraSystem.MeshCamera.ExclusiveProfileDispatchAndCleanup`.
  Updated; not compiled/run. Compile UE5_6Editor in the IDE and run the test in
  the editor, including original-manager Patch cleanup after a real Context switch.
- Avoid next time: verify test setup methods against current declarations and
  exercise the production activation path instead of inventing a push helper.
- Possible conflicts: test setup only; Context registration is scoped/restored
  with TGuardValue. Runtime Context behavior and Blueprint APIs are unchanged.

## 2026-10-03 - Mesh Action object picker mixed TObjectPtr and raw class operands

- Symptom: C2445 at ParameterTableRowCustomization.cpp line 589 prevents the
  editor module from compiling.
- Trigger / repro: compile the Action Object parameter asset-picker branch with
  UE5.6's FObjectPropertyBase::PropertyClass declaration.
- Why / root cause: PropertyClass is TObjectPtr<UClass>; the conditional's other
  operand is UClass*. Bidirectional conversions make the common type ambiguous.
- History / blast radius: reviewed prior TObjectPtr test/type mismatches; audited
  every PropertyClass conditional and the shared customization's callers. The
  failing branch is specific to Mesh Action Object inputs.
- Touched files: ComposableCameraParameterTableRowCustomization.cpp,
  ComposableCameraTestObjects.h, ComposableCameraMeshProfileCustomizationTests.cpp,
  TechDoc.md, BugLog.md.
- Fix: use PropertyClass.Get() so both conditional operands are UClass*.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ActionObjectParameterPicker`.
  Added a reflected Object input to the existing Action fixture and check that
  actual generated Details contains SObjectPropertyEntryBox without creating
  an override. Not compiled/run; close the editor, compile in Rider/Visual Studio,
  then run editor automation and inspect an Action Profile with an Object input.
- Avoid next time: normalize pointer wrappers at native/Slate argument boundaries;
  include Actor, Object and Delegate inputs in the generated-parameter UI tests.
- Possible conflicts: fixture gains an exposable Object property; existing tests
  target fields by name and do not depend on the fixture's exposed-property count.
  Runtime camera evaluation and parameter serialization are unchanged.

## 2026-10-04 - Mesh Profile Type edits left the previous family in Details

- Symptom: selecting Modifier still displays Camera assets/parameters; the
  legacy mixed-Profile confirmation row also remains after Type acknowledges it.
- Trigger / repro: open a Camera Mesh Profile, change Type to Modifier, Action,
  or Patch in the same Details panel without reopening the asset. For a legacy
  mixed Profile, change Type or click its confirmation button.
- Why / root cause: both callbacks used PropertyUtilities.RequestRefresh.
  UE5.6's real Details view can redraw the tree without rebuilding the class
  customization, which selects its family when the layout is constructed.
  The test row generator rebuilds for either refresh request, masking the issue.
- History / blast radius: reviewed prior Mesh Profile duplication and Context
  ownership entries, Type migration, the shared parameter wrapper, and both
  PropertyEditor implementations. Runtime dispatch already reads the new Type;
  this defect affects the authoring panel and migration feedback.
- Touched files: ComposableCameraMeshProfileCustomization.cpp,
  ComposableCameraMeshProfileCustomizationTests.cpp, EditorDesignDoc.md,
  TechDoc.md, BugLog.md.
- Fix: request a deferred full rebuild with RequestForceRefresh for Type edits
  and legacy confirmation. Inactive serialized configuration remains intact.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ProfileTypeRefresh`.
  Edits one real Details view through Modifier -> Action -> Patch -> Camera Type,
  waits for editor ticks, and checks exclusive asset fields and hidden Context.
  Added, not compiled/run. Compile UE5_6Editor in Rider/Visual Studio, run editor
  automation, then repeat switching and legacy confirmation in an asset panel.
- Avoid next time: test changes on the actual long-lived view; use deferred full
  rebuilds whenever a selector changes the set of authored widgets.
- Possible conflicts: layout rebuild releases obsolete widgets/delegates on the
  next tick. No changes to runtime ownership, parameter schemas, or serialization.

## 2026-10-04 - Flattened Camera fields leaked a second Activation section

- Symptom: Camera Type displays both Activation Params and Activation. Context
  Name, Is Transient and Life Time also leak into other Profile families.
- Trigger / repro: open any Camera Mesh Profile. Expand advanced settings and
  compare both Activation sections; select another Type and inspect Camera rows.
- Why / root cause: Camera has ShowOnlyInnerProperties, so PropertyEditor places
  its children into default category rows before class customization. Hiding the
  parent alone does not hide those independent rows. Explicitly adding selected
  fields suppresses only those fields, leaving omitted ones in the default layout.
- History / blast radius: reviewed the July 20 Camera-parent duplication fix and
  current Context/lifetime ownership policy; inspected default struct flattening,
  HideProperty and custom AddProperty behavior. DataTable uses the same row schema
  but does not use this Profile class customization.
- Touched files: ComposableCameraMeshProfileCustomization.cpp,
  ComposableCameraMeshProfileCustomizationTests.cpp, EditorDesignDoc.md,
  TechDoc.md, BugLog.md.
- Fix: hide config parents plus immediate struct children, then add only the
  selected family. Camera renders one custom Activation group with its four
  supported fields. Do not recursively hide Modifier elements or transform fields.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ProfileDetailsLayout`.
  Extended to reject the default Camera ActivationParams row and raw Action
  bindings, require one Camera Activation group, and retain existing family,
  Context/lifetime, parameter and InitialTransform checks. Not compiled/run;
  compile in the IDE, run editor automation, and inspect all four Type panels.
- Avoid next time: when suppressing a flattened struct, hide its independent
  child rows as well; assert omitted fields and group counts in layout tests.
- Possible conflicts: DataTable row layout, shared schemas, Modifier array
  expansion, activation semantics and serialized data remain unchanged.

## 2026-10-04 - Mesh Brush release could leave a captured stroke active

- Symptom: a Brush drag may remain active after release when Alt is held, or
  after viewport focus is lost; subsequent hover movement can continue painting.
- Trigger / repro: begin a left-mouse Brush stroke, press Alt before releasing
  left mouse, then move without buttons. Also test focus loss during a drag.
- Why / root cause: release cleanup was inside the same !IsAltPressed condition
  used to begin painting. The mode had no focus-loss cleanup for captured state.
- History / blast radius: inspected brush spacing/erase and prior mode close
  lifecycle entries. New Shape drag input shares the same capture lifecycle;
  modifier state should gate beginning an operation, not finishing it.
- Touched files: ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md, BugLog.md.
- Fix: release active Brush input before checking modifier keys; LostFocus and
  explicit draft cancellation clear captured state. Already committed brush
  triangles remain in the working document.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ShapeInteraction`.
  Checks release independently of viewport/modifier access and focus-loss draft
  cleanup. Added, not compiled/run. IDE compile + editor automation required;
  manually repeat the Alt-release and focus-loss strokes in a Level viewport.
- Avoid next time: process captured-input teardown before begin-operation guards;
  cover release, focus loss and tool teardown for every new drag tool.
- Possible conflicts: Alt navigation keeps its ordinary begin behavior; draft
  cancellation does not discard already authored triangles or affect runtime.

## 2026-10-04 - Active Shape draft could hide validation feedback

- Symptom: a failed Polygon confirmation can show only live vertex count,
  hiding the reason that the draft could not be committed.
- Trigger / repro: while a Polygon draft remains active, confirm a crossing or
  zero-area outline, or exceed the shape density/vertex limit.
- Why / root cause: the initial Shape status implementation selected either
  live measurements or feedback. Invalid Polygon drafts intentionally remain
  active for correction, so that choice hid their validation feedback.
- History / blast radius: checked all new Shape result branches and status
  consumers. Rectangle/Circle clear their draft after release; Polygon retains
  its points. Both paths need the same visible result messages.
- Touched files: ComposableCameraMeshLayerEdMode.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: render measurements and feedback as separate status fields, and report
  the Polygon vertex cap explicitly.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.ShapeInteraction`.
  Checks the actual formatted status while a draft and feedback coexist.
  Added, not compiled/run. Compile in the IDE and inspect a rejected Polygon
  in the editor while correcting points with Backspace.
- Avoid next time: retained draft state and failure feedback must coexist;
  validation should never depend on whether a preview is still active.
- Possible conflicts: display-only feedback; no change to existing triangles,
  Layer GUIDs, runtime selection, bake or serialization.

## 2026-10-04 - Mesh authoring could not Undo or Redo

- Symptom: Ctrl+Z/Y cannot restore painted regions, completed Shapes or Layer edits.
- Trigger / repro: open Edit Mesh Camera Layers, draw a rectangle or drag a
  multi-stamp brush stroke, then press Ctrl+Z followed by Ctrl+Y. Edit Layer
  properties, delete/reorder a Layer, and repeat.
- Why / root cause: source was a native FEdMode member outside UObject transaction
  serialization; settings lacked RF_Transactional and mutations lacked scoped
  transactions. Layer Details pointed at array memory with a non-owning struct
  scope, so it could not record an owning document and could become stale on undo.
- History / blast radius: reviewed graph Undo intermediate-callback resync,
  stale reset baselines, mesh mode lifetime/capture and all source/bake consumers.
  Inspected UE5.6 PropertyEditor transaction ordering and FEditorUndoClient.
- Touched files: ComposableCameraMeshLayerToolSettings.h/.cpp,
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerModeToolkit.h/.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, DesignDoc.md, EditorDesignDoc.md,
  TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: reflected transactional source/revision on the settings UObject; scoped
  Layer/Shape edits and one transaction per whole stroke. Stable UObject Details
  proxy records its source owner before changes. Final undo callbacks rebuild
  caches/proxy; property callbacks reject GIsTransacting so PostEditUndo cannot
  reauthor intermediate state. Revision checkpoints restore saved/unsaved state. Cancelled
  and no-op strokes discard their transactions; shortcuts route to Unreal Undo.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.DocumentUndoRedo`.
  Covers drawing, actual multi-stamp erase, save checkpoint, Layer create/delete,
  restored geometry/masks/GUIDs and a real Details property handle. Added, not run.
  Compile in Rider/VS, run editor automation, and manually repeat shortcuts in
  viewport and toolkit (including after Save and after focus loss).
- Avoid next time: put authoritative mutable source in reflected transactional
  storage; test subsequent editing and Save checkpoints, not only one Undo pair.
- Possible conflicts: global editor transaction ordering, Details notifications,
  array relocation and mode teardown. No actor save transaction or graph sync is
  introduced; runtime sees only the last explicitly saved document.

## 2026-10-04 - Completed Shapes lost their editable source

- Symptom: drawing a Shape succeeds but clicking it cannot select or adjust it.
- Trigger / repro: commit Rectangle/Circle/Polygon, try to move/resize a corner
  or vertex, save, reopen the tool, and try again.
- Why / root cause: confirmation appended projected triangles and discarded the
  controls. Neither durable Shape identity nor triangle-to-Shape ownership existed.
- History / blast radius: audited authoring Reset/IsConsistent, storage copy/bake,
  brush append, orphan pruning, erase, visualization and legacy fixture consumers.
- Touched files: ComposableCameraMeshSurfaceTypes.h,
  ComposableCameraMeshLayerShapes.h/.cpp, ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerToolSettings.h/.cpp, ComposableCameraMeshLayerModeToolkit.h/.cpp,
  ComposableCameraMeshLayerShapeTests.cpp and four design/tech/flow docs, BugLog.md.
- Fix: persist editor-only GUID/control/projection records and triangle ownership;
  Select ray-picks actual geometry, hit proxies identify controls, drag previews
  remain transient, validated replacement preserves identity, and numeric Details
  edits position/size/radius/vertices. Delete removes selected source and mesh.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase`
  and `DocumentUndoRedo`. Covers picking, reflected save/reload, replacement,
  rectangle/circle/polygon controls, cancel and deletion. Added, not compiled/run.
  IDE compilation and viewport control picking/reopen verification remain required.
- Avoid next time: retain the source representation whenever later editing is
  expected; generated triangles cannot reconstruct original authored controls.
- Possible conflicts: editor source layout and legacy documents. Empty ownership
  arrays remain valid; legacy triangle-only regions support erase but cannot
  recover lost Shape controls. Cooked query layout remains unchanged.

## 2026-10-04 - Erase was hidden and removed whole triangles by centroid

- Symptom: Shape tools expose no Erase action; a small brush can miss coverage
  inside a large triangle or remove far more coverage than its footprint.
- Trigger / repro: draw a large rectangle with coarse sampling, erase a small
  circle inside it away from triangle centroids, then adjust that Shape.
- Why / root cause: bErase was visible only for Brush and deletion tested only
  each triangle centroid. There was no geometric subtraction or retained cut source.
- History / blast radius: reviewed existing component-seam projection, brush
  release cleanup, runtime nearest-surface queries and both mesh ownership arrays.
- Touched files: ComposableCameraMeshLayerShapes.h/.cpp,
  ComposableCameraMeshLayerToolSettings.h/.cpp, ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, DesignDoc.md, EditorDesignDoc.md,
  TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: independent Erase tool under Drawing, preserving temporary Shift erase.
  Subtract a bounded 32-sided circular prism and interpolate surviving fragments.
  Preserve ownership/other Layers; retain document-local cuts on affected Shapes
  and replay them on rebuild. Identical retained cuts are idempotent.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase`
  and `DocumentUndoRedo`. Covers a hole in two large triangles, unaffected
  neighboring coverage/other Layer, repeated cut, reopened mask replay and whole
  stroke Undo/Redo. Added, not compiled/run; IDE/editor execution required.
- Avoid next time: test erasure against triangle interiors/edges independent of
  tessellation density, and preserve subtraction when regenerating authored mesh.
- Possible conflicts: dense source fragment growth, document transforms,
  overlapping Layer coverage and later Shape edits. Cut records remain in document
  coordinates, projection depth isolates other surface heights, and cook only
  receives final clipped triangles.

## 2026-10-04 - Mesh toolkit used the wrong Details API and property header

- Symptom: UE5.6 compilation reports C2039 for
  `LayerDetailsView->RequestForceRefresh()` and C1083 for `IPropertyHandle.h`.
- Trigger / repro: compile ComposableCameraSystemEditor in Rider/Visual Studio
  after adding Shape selection Details and the DocumentUndoRedo regression.
- Why / root cause: the deferred method from IPropertyUtilities was called on
  IDetailsView; the interface type name was also assumed to be its header name.
  UE5.6 IDetailsView exports ForceRefresh, and IPropertyHandle is declared by
  PropertyHandle.h. These exact API/header contracts were not verified.
- History / blast radius: reviewed the 2026-07-15 Generic Modifier compile entry
  for the same nonexistent header, Profile deferred-refresh history, and all
  RequestForceRefresh consumers. Existing Profile customizations correctly call
  IPropertyUtilities and need no change. Selection edits can request refresh from
  property notifications, so simply making refresh synchronous would risk reentry.
- Touched files: ComposableCameraMeshLayerModeToolkit.h/.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: include PropertyHandle.h. Queue/coalesce toolkit requests on a one-shot
  FTSTicker callback and invoke the actual IDetailsView::ForceRefresh API there.
  Capture the toolkit weakly and remove the ticker on destruction.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.SelectionDetailsRefresh` checks actual
  deferred layout rebuilding, repeated-request coalescing and pending-close
  lifetime. `DocumentUndoRedo` compiles against the correct property header and
  exercises actual property handles. Added/updated, not compiled or run by Codex.
- Test blocker / manual verification: command-line builds and editor test runs
  are prohibited by project instructions. Recompile in Rider/VS, then run both
  editor tests and select/edit Shapes through Undo/Redo in the viewport.
- Avoid next time: check the exact receiver's exported API and actual header
  path in the target engine; search BugLog before reusing remembered names.
- Possible conflicts: property callback reentry, deferred toolkit teardown,
  Profile customizations and Undo notifications. Deferral is preserved; other
  PropertyUtilities consumers, authored geometry and runtime bake remain unchanged.

## 2026-10-04 - Selection Details regression used a nonexistent layout header

- Symptom: C1083 at ComposableCameraMeshLayerShapeTests.cpp(9), unable to open
  IDetailLayoutBuilder.h.
- Trigger / repro: rebuild the Editor module after correcting PropertyHandle.h
  and the toolkit Details refresh API; compilation reaches the next invalid include.
- Why / root cause: the new regression copied the interface name into an include
  filename. UE5.6 declares IDetailLayoutBuilder in DetailLayoutBuilder.h. The
  preceding correction audited the reported include rather than the complete list.
- History / blast radius: reviewed the 2026-07-15 and preceding 2026-10-04 header
  failures; searched every layout-builder include in the plugin and checked the
  engine's actual PropertyEditor/Public files. Existing customizations and Profile
  tests already use DetailLayoutBuilder.h correctly.
- Touched files: ComposableCameraMeshLayerShapeTests.cpp, TechDoc.md, BugLog.md.
- Fix: use DetailLayoutBuilder.h and check every quoted include in this test
  against the target plugin/UE5.6 source files.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.SelectionDetailsRefresh`
  compilation gate, followed by its existing actual Details-view regression.
- Test blocker / manual verification: a missing-header failure precedes automation
  execution; project instructions prohibit command-line compilation/tests. Header
  existence and diff checks run here; Rider/VS recompilation and editor automation
  must confirm the full translation unit.
- Avoid next time: verify all newly introduced header paths in one pass against
  the target engine; never infer filenames from interface names.
- Possible conflicts: include-only correction in editor automation; no runtime,
  reflection, authoring data or UI behavior changes.

## 2026-10-04 - Mesh drawing and editing tools shared one mixed options panel

- Symptom: Draw variants, Select and Erase were peers in one Drawing Tool enum;
  selected Shape controls appeared even when a different tool was active.
- Trigger / repro: open Mesh Camera Layers, inspect the Drawing Tool dropdown,
  select a completed Shape, then switch to Brush or Erase. Tool modes have no
  separate top-level controls and the Shape/delete panel remains visible.
- Why / root cause: toolkit rendered the complete viewport dispatch enum through
  default Details and combined Layer/Shape properties in one unfiltered proxy view.
- History / blast radius: reviewed the prior Drawing consolidation, retained
  Shape/Erase source, document Undo and deferred Details refresh entries. Audited
  every Tool dispatch consumer; its enum values and existing input behavior stay
  intact. Mode changes still cancel drafts and finish strokes, without dirtying source.
- Touched files: ComposableCameraMeshLayerToolSettings.h/.cpp,
  ComposableCameraMeshLayerModeToolkit.h/.cpp, ComposableCameraMeshLayerEdMode.h,
  ComposableCameraMeshLayerShapeTests.cpp, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md, BugLog.md.
- Fix: parallel Draw/Select/Erase buttons below Layer properties. Draw contains
  only Brush/Rectangle/Circle/Polygon and remembers its previous variant. Filter
  tool options by mode; split Layer/Shape proxy views and show Shape editing only
  in Select. Deferred refresh updates all three views together.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ToolPanels`
  covers actual Details filtering/widget visibility, draft cancellation and
  preservation of Shape identity/revision plus remembered Draw type.
  `SelectionDetailsRefresh` retains the deferred/coalesced refresh regression.
- Test blocker / manual verification: project instructions prohibit shell builds
  and editor test runs. Restart/rebuild in Rider/VS, run both tests in the editor,
  then switch all three buttons, draw/edit/erase and exercise Undo/Redo manually.
- Avoid next time: distinguish top-level interactions from creation variants;
  inspect visible fields against the active mode rather than the backing enum alone.
- Possible conflicts: draft/stroke lifetime on switching, nested property visibility,
  Undo callbacks and shared proxy ownership. UI modes are native/nontransactional;
  source storage, authored Shape GUIDs and runtime bake are unchanged.

## 2026-10-04 - Mesh numeric dragging rebuilt captured widgets and could block Undo

- Symptom: Draw/Select/Erase option sliders are difficult to drag; later Erase
  Undo/Redo appears unavailable even though the brush stroke has a scoped transaction.
- Trigger / repro: drag a tool numeric value across multiple editor ticks, then
  erase a region and try Ctrl+Z/Y. Also queue a Details refresh just before dragging.
- Why / root cause: ToolSettings dispatched OnToolSettingsChanged for every
  Interactive property notification. The mode cancelled input and refreshed all
  Details, replacing the captured numeric widget. UE5.6 SPropertyEditorNumeric
  owns transaction completion on release/final SetValue; losing that callback
  can leave the editor transaction active. UTransBuffer::CanUndo/CanRedo refuse
  active transactions, affecting later authoring actions across all tool modes.
- History / blast radius: reviewed deferred Details refresh, document transactions,
  retained Erase masks and mixed-tool layout entries; audited every property
  callback, input release, CancelInteraction, Begin/FinishStroke and geometry commit.
  Erase already begins a stroke and updates revision through PaintAtHover. The old
  regression called EraseBrushStamp directly and manually supplied revision changes,
  so it did not check the actual mutation/dirty-state path.
- Touched files: ComposableCameraMeshLayerToolSettings.cpp,
  ComposableCameraMeshLayerModeToolkit.h/.cpp, ComposableCameraMeshLayerShapeTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: skip Interactive settings callbacks, preserve the final commit notification,
  and keep the refresh ticker pending while an editor transaction is active. This
  protects both new and already queued requests without ending unrelated transactions.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ToolSliderTransactions`
  reproduces native numeric property-handle Begin/Interactive/final-commit behavior
  across editor ticks in all three modes; checks stable layout, one final rebuild
  and completed transactions. `DocumentUndoRedo` now uses PaintAtHover for multi-stamp
  Erase and checks Shape adjustment/deletion and Rectangle/Circle/Polygon source
  creation. Existing SelectionDetailsRefresh retains deferral/coalescing/close checks.
- Test blocker / manual verification: project instructions prohibit shell builds
  and test execution. Rebuild/restart through Rider/VS, run the three editor tests,
  then physically drag sliders, draw with Brush/all Shapes, move/resize Shapes,
  delete and erase through Undo/Redo. Collision-floor input requires an actual Level.
- Avoid next time: defer refresh until an interaction finishes, not merely until
  the next tick; test an already queued refresh and use the same mutation path as UI.
- Possible conflicts: global editor transaction state, Undo restoration and toolkit
  teardown. Pending work remains weakly owned and cancellable on close; source data,
  save checkpoints and the existing stroke transaction grouping remain intact.

## 2026-10-04 - Selected Shape exposed internal toggles and a stretched delete action

- Symptom: Shape Type/Position have checkboxes and Delete Selected Shape occupies
  the full panel width below the Shape fields.
- Trigger / repro: choose Select and click a retained Shape; inspect and toggle
  the checkboxes, then inspect the delete button's placement and width.
- Why / root cause: a simple EditCondition on hidden bHasShape automatically
  creates PropertyNode's legacy edit-condition toggle. The delete SButton lived
  in a default fill-aligned vertical slot after the Shape Details view.
- History / blast radius: reviewed stable proxy ownership and mode-specific
  filtering; audited all bHasShape consumers and selected Shape property metadata.
  Shape presence is derived from the selected GUID and must not be authored by users.
- Touched files: ComposableCameraMeshLayerToolSettings.h,
  ComposableCameraMeshLayerModeToolkit.cpp, ComposableCameraMeshLayerShapeTests.cpp,
  EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: HideEditConditionToggle on every selected Shape field. Move deletion into
  the first Select Options custom row with left-aligned content-sized width;
  enable it only with a valid selected Shape and capture the toolkit weakly.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ToolPanels`
  checks engine-recognized toggle metadata and existing real property visibility;
  `DocumentUndoRedo` covers deletion with cut-source Undo/Redo.
- Test blocker / manual verification: rendered button alignment and physical
  checkbox absence require the editor UI; no shell editor/test runs are allowed.
  After a full rebuild, select/deselect Rectangle/Circle/Polygon, confirm no
  internal-state toggles, and check deletion above snapping in Select Options.
- Avoid next time: hide toggles for derived selection-state conditions; choose
  destructive-action placement and content width explicitly.
- Possible conflicts: Shape field visibility, disabled/read-only type display,
  selection clearing and deferred toolkit teardown. Conditions still control
  visibility; source selection and document transaction ownership are unchanged.

## 2026-10-04 - Brush and Erase rebuilt the whole preview on every stamp

- Symptom: dragging Brush or Erase becomes very slow on a populated mesh Layer
  document; erasing empty space can still stall mouse movement.
- Trigger / repro: author a large/dense region with multiple Layers, then drag
  Brush and Erase across a small area. Repeat Erase over already empty coverage.
- Why / root cause: PaintAtHover called RefreshDocumentState for each changed
  stamp, invalidating whole-document rasterization and rebuilding Shape controls
  plus redrawing every viewport. Erase allocated polygon buffers for all source
  triangles/clip planes and copied all retained mask histories. Failed stamps did
  not update spacing state, so empty-region movement retried at every mouse event.
- History / blast radius: reviewed resolved visualization/color de-duplication,
  cross-component floor projection, retained cuts, brush release, document Undo
  and numeric transaction refresh entries. Audited authoring/runtime visualization,
  preview/PIE mesh callers, all erase consumers and save/undo/cancel paths.
- Touched files: ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerRendering.h/.cpp, ComposableCameraMeshLayerShapes.h/.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, DesignDoc.md, EditorDesignDoc.md,
  TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: retained sparse grid lookup and regional rasterization during strokes,
  with dense-cell index repair, stacked-surface/Layer resolution and sub-cell
  fallback preserved. Track complete changed-triangle bounds for erasure.
  Reject far triangles in brush coordinates; use bounded inline clipping scratch,
  reserved output and transfer retained Shape source only on real changes.
  Space all attempts, update dirty state immediately, invalidate only the active
  viewport per stamp, and refresh full preview/controls once on release. Grid
  growth is bounded by an early-rebuild threshold. Whole-stroke transactions remain.
- Regression-test names: `ComposableCameraSystem.Editor.MeshCamera.IncrementalVisualization`,
  `ComposableCameraSystem.Editor.MeshCamera.EraseBroadPhase`,
  `ComposableCameraSystem.Editor.MeshCamera.StrokeVisualizationRefresh`.
  They compare full/regional results (remote cells, stacked floors, Layer fallback,
  tiny fragments, grid growth and empty source), count expensive clipping work,
  and exercise actual Erase/release/no-op spacing. Existing DocumentUndoRedo and
  ResolvedVisualization remain required.
- Test blocker / manual verification: project rules prohibit shell compilation,
  editor launch and automation runs. Tests added, not compiled/run. Compile in
  Rider/VS with UE closed, reopen, run these editor tests, and compare Brush/Erase
  dragging on the same dense Level. Real collision traces and perceived viewport
  frame time require that IDE/editor smoke test; no measured speedup claimed.
- Avoid next time: cache dirtiness must distinguish local input from full document
  changes; exclude distant geometry before allocating clip work; test no-op input
  and preview equivalence rather than relying on wall-clock thresholds.
- Possible conflicts: sparse-cell swap indices, stacked surfaces, partial-grid
  fallbacks, cancellation/release redraw, preview memory and document growth.
  Cache is native/disposable; serialized layout, saved coverage and runtime query
  data are unchanged. No unrelated editor transaction is closed.

## 2026-10-04 - Mesh preview expanded outlines into square grid steps

- Symptom: painted Layer silhouettes have obvious square stair steps; small
  regions/erase holes can be displayed as whole cells or disappear from preview.
- Trigger / repro: paint a curved/diagonal boundary or erase a narrow hole, then
  inspect its filled overlay. Add distant coverage to coarsen the document-wide
  preview grid and compare the same nearby outline. Check Edit, Show and PIE.
- Why / root cause: the visualization sampled each triangle at cell centers and
  drew complete square quads for winning samples, including a centroid fallback
  for sub-cell triangles. Its spatial-index resolution became the silhouette
  resolution. Whole-cell Layer ownership also discarded lower coverage in the
  uncovered portion of an upper Layer's boundary cell.
- History / blast radius: reviewed prior alpha de-duplication, top-row priority,
  PIE ownership/teardown, retained Erase and regional preview performance entries.
  Audited native cache readers, Edit/Show rendering and PIE mesh export. Keeping
  the old squares at lower resolution would worsen the reported boundary defect.
- Touched files: ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp, ComposableCameraMeshLayerShapes.cpp
  (changed-bounds comment), ComposableCameraMeshLayerModeToolkit.cpp (requested UI),
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: normalize triangle winding and clip coverage to actual cell polygons.
  Resolve geometric coverage/Layer priority by convex subtraction inside each
  height bucket. Cache boundary patches and fan-triangulate them for editor/PIE;
  retain full-cell coplanar quad/early-out paths and regional cache updates.
  Offset meshes along document Z to preserve coincident shared XY edges. Remove
  centroid expansion. Button layout also now uses centered fixed 125 x 24 Slate
  units, Delete aligned with Shape Grid Size, and a green Save footer action.
- Regression-test names: `ComposableCameraSystem.Editor.MeshCamera.VisualizationBoundary`
  covers sloped oblique edges, reversed winding, runtime preview, coarser grids
  and a small Erase hole. `ComposableCameraSystem.Editor.MeshCamera.VisualizationPartialOverlap`
  checks exact areas and same-cell point ownership, duplicate stamps, insertion
  order and disabling an upper row. IncrementalVisualization now compares actual
  patch coverage; ResolvedVisualization checks source area/uncovered corners.
- Test blocker / manual verification: project rules prohibit shell builds/editor
  test runs. Tests added/updated but not compiled/run here. Close UE, compile in
  Rider/VS, reopen and run these mesh visualization regressions plus existing
  stroke/Undo tests. Compare Brush/Erase dragging on the same dense Level and
  inspect diagonal/curved edges, tiny holes, stacked floors, Layer overlap, Show
  and PIE. Verify button alignment/centering/green style at the user's editor DPI.
- Avoid next time: use spatial cells only as a cache/index; test emitted mesh
  area and uncovered points, not just cell counts. A preview simplification must
  preserve outlines and within-cell ownership rather than grow coverage.
- Possible conflicts: boundary-patch memory/fragmentation, same-height tolerance,
  alpha partition, sparse-cell swap repair, and PIE mesh export. Cache remains
  editor-only/disposable; serialized source, bake, runtime queries and document
  transactions are unchanged. Polygon complexity still reflects authored circle
  segments and floor sampling; this fix removes grid-shaped preview expansion.

## 2026-10-04 - Preview rebuild reported uninitialized dirty-grid coordinates

- Symptom: MSVC C4701 for DirtyMin/DirtyMax in BuildResolvedVisualization,
  repeated for authoring, incremental authoring and runtime-preview instantiations.
- Trigger / repro: compile ComposableCameraMeshLayerRendering.cpp in the UE5.6
  Editor target after introducing regional preview updates; inspect the warnings
  at StartX/EndX and the equivalent Y-coordinate clamp expressions.
- Why / root cause: FIntPoint's default constructor deliberately does not
  initialize X/Y. The variables were assigned only in the regional branch; full
  rebuilds select triangle bounds instead. The later conditional expressions
  depend on the same flag, but MSVC did not establish that branch correlation.
  No actual uninitialized read was demonstrated on the full-rebuild path.
- History / blast radius: reviewed regional rebuild, exact boundary preview and
  sparse-grid index-repair entries; audited every dirty-bound read and all three
  BuildResolvedVisualization callers. No additional use escapes the regional guard.
- Touched files: ComposableCameraMeshLayerRendering.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp, TechDoc.md, BugLog.md.
- Fix: explicitly initialize both FIntPoint values to (0,0). Regional work still
  overwrites them before removal/clamping, while full rebuilds ignore them.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.IncrementalVisualization`
  adds invalid dirty-bound fallback on an existing cache with distant coverage
  and compares full patch/index results. Existing initial-build, growth-rebuild,
  regional paint/erase and empty-source cases retain branch coverage.
- Test blocker / manual verification: command-line builds/tests are prohibited.
  Recompile through Rider/VS and confirm C4701 disappears for all three template
  instantiations; run IncrementalVisualization in the editor. Test updated, not run.
- Avoid next time: explicitly initialize UE math locals whose default constructor
  leaves storage unspecified, even when correlated guards prevent inactive reads.
- Possible conflicts: initialized zeros must never truncate a full rebuild;
  the regression checks remote coverage. Preview partition, grid resolution,
  serialized data and Undo/Redo behavior remain unchanged.

## 2026-10-04 - Brush release repeated full preview work and Erase rebuilt remote geometry

- Symptom: Brush stalls after releasing the mouse; Erase is substantially slower
  on populated Layers, especially a small cut inside a large authored triangle.
- Trigger / repro: paint a long stroke on an existing dense document, then release.
  Erase a small region of a large Shape or overlapping brush source and release;
  compare input responsiveness with an empty document and repeat over empty space.
- Why / root cause: FinishStroke called RefreshDocumentState after successful
  stamps had already updated the preview, invalidating the full cache for the
  next Render and rebuilding unchanged Shape controls. Erase copied/re-emitted
  every unaffected source triangle into a new document and dirtied the complete
  bounds of cut source triangles. Exact preview subtraction also split disjoint
  polygons along unrelated supporting edge lines, growing patch fragmentation.
- History / blast radius: reviewed the earlier regional brush optimization,
  exact-outline preview, dirty-bound warning, retained masks, source Undo and
  PIE/alpha ownership entries. Full release regridding was originally intentional
  for sampled quads; clipped boundaries now retain their outline at any cache
  size. Audited FinishStroke/revert/focus/tool-switch/Undo/Save, every erase caller,
  Layer/Shape GUID ownership, optional legacy Shape IDs and preview mesh consumers.
- Touched files: ComposableCameraMeshLayerEdMode.cpp,
  ComposableCameraMeshLayerShapes.cpp, ComposableCameraMeshLayerRendering.cpp,
  ComposableCameraMeshLayerModeToolkit.cpp, ComposableCameraMeshLayerShapeTests.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp, DesignDoc.md, EditorDesignDoc.md,
  TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: successful release retains current coverage/control caches and closes
  its transaction before redrawing viewports. Revert/Undo and structural edits
  still invalidate source-dependent caches. Erase scans backward, swap-removes
  only cut triangles in parallel index/ownership arrays, appends surviving pieces
  and preserves other vertices/Shape buffers. Dirty bounds follow removed
  polygons; remote union coverage is retained despite source retessellation.
  Convex separation checks avoid clipping/fragmenting disjoint or touching pairs.
  Save now uses a static rounded green button style at the requested fixed size.
- Regression-test names: `ComposableCameraSystem.Editor.MeshCamera.StrokeVisualizationRefresh`
  drives actual mouse release, retains the cache, closes the transaction and
  checks a subsequent cancelled stroke. EraseBroadPhase checks reserved-buffer
  reuse, original vertices, cut-sized bounds, ownership and no-op source stability.
  `ComposableCameraSystem.Editor.MeshCamera.EraseLocalVisualization` checks bounded
  cell work for a small cut in a large triangle, remote cache retention, lower-Layer
  reveal and optional legacy ownership. DisjointPreviewPatches checks exactly two
  unfragmented disjoint footprints despite repeats. IncrementalVisualization now
  compares Layer area and bidirectional interior coverage rather than tessellation
  identity, with 1.e-3 cm^2 area and 1.e-3 cm height tolerances for float source
  roundoff. Existing
  DocumentUndoRedo, ShapeEditingAndErase and visualization boundary/overlap tests
  remain required. Added/updated here, not compiled or run.
- Test blocker / manual verification: project instructions require Rider/VS builds
  and editor test runs; no command-line build/editor/test execution here. Compile,
  reopen the tool and run these mesh tests. On the same dense Level, compare Brush
  release, continued Erase, repeated empty erasing, cancellation and Undo/Redo.
  Verify small holes, Layer reveal, saved/reloaded source and Show/PIE preview.
  Check rounded Save styling at editor DPI. No measured speedup is claimed.
- Avoid next time: cache validity must follow actual coverage changes, not input
  release or source tessellation identity. Preserve untouched buffers; reject
  nonintersecting convex footprints before creating split fragments.
- Possible conflicts: unordered triangle swap-removal must move ownership with
  its index triplet; newly appended fragments must not be recut within the stamp.
  Shared vertices cannot be overwritten. Unreferenced source vertices remain in
  transient working data until Save's existing orphan cleanup compacts them
  (erase-to-empty clears them immediately), so long editing sessions can retain
  extra source capacity. Whole-stroke transactions, mask replay, saved data format,
  runtime query semantics, Layer order and PIE rendering are preserved.

## 2026-10-04 - Erase retessellation could change overlapping Shape selection

- Symptom: review of the in-place erase optimization found that Select could
  choose an older overlapping Shape after a nearby cut. Caught before handoff.
- Trigger / repro: create two overlapping Shapes in one Layer on the same slope,
  erase a small part of both, then click their untouched overlap. Add a newer
  Shape on a lower floor to check nearest-surface precedence separately.
- Why / root cause: picking broke equal-distance ties by reverse triangle order.
  Swap-removal and fragment append reorder triangles independently of retained
  Shape records. Comparing squared distances with a fixed epsilon also makes
  the same-surface tolerance depend on the ray origin, exposing float cut roundoff.
- History / blast radius: reviewed Shape editing/erase, retained masks and the
  preceding release/erase performance fix. Audited FindShapeOnRay consumers,
  Shape create/edit/delete record order, triangle ownership, legacy missing
  ownership and Undo restoration. Runtime spatial queries do not call this helper.
- Touched files: ComposableCameraMeshLayerShapes.cpp,
  ComposableCameraMeshLayerShapeTests.cpp, EditorDesignDoc.md, TechDoc.md, BugLog.md.
- Fix: nearest actual ray-hit distance wins. Same-surface hits within 0.001
  document units prefer the later retained Shape record, independent of triangle
  positions. Missing records retain the existing reverse-traversal fallback.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ErasePickingOrder`
  checks later-Shape selection before/after a cut, an unpickable erased hole,
  preserved masks/ownership and a newer lower floor losing to the nearer surface.
  Added here, not compiled or run.
- Test blocker / manual verification: project requires Rider/VS compilation and
  editor automation runs. Compile and run the test, then pick overlapping Shapes
  before/after Erase and Undo/Redo on a sloped surface.
- Avoid next time: selection priority must follow retained identity/order, never
  mutable tessellation order. Distance tolerances need explicit linear units.
- Possible conflicts: separate surfaces farther than the tolerance still select
  the nearest hit. Shape edit/recreate and Undo preserve their existing record
  ordering; Layer filtering, erase masks and source serialization stay unchanged.

## 2026-10-04 - Shape confirmation blocked before any filled region appeared

- Symptom: Rectangle/Circle release and Polygon confirmation took several seconds
  before filled coverage appeared. The footer also repeated Saved/Unsaved state.
- Trigger / repro: draw a large densely sampled region on a populated document;
  release Rectangle/Circle or close a Polygon. Observe delayed fill and a stalled
  viewport; confirm that smaller spacing increases work.
- Why / root cause: CommitShape synchronously called CommitEditedShape, performing
  all vertex/midpoint/centroid collision queries in the input callback. Successful
  source mutation invalidated the entire resolved cache, so the next Render did
  more blocking work. GetStatusText always prepended document state.
- History / blast radius: checked projection limits/gaps, draft validation,
  retained Shape controls, exact preview coverage and the previous Brush/Erase
  release fixes. Audited every projection consumer, creation/edit transactions,
  tool/focus/Layer callbacks, Undo/Redo, Save/close, World lifetime and render paths.
  Existing control/Details edits keep their transaction semantics; runtime and
  serialized fields remain unchanged.
- Touched files: ComposableCameraMeshLayerShapes.h/.cpp,
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerModeToolkit.cpp, ComposableCameraMeshLayerShapeTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: validate/prepare the bounded outline and queue a small captured-plane fill
  immediately. Resume new-region projection with cached leaf/sample state, at most
  256 new queries / a soft 4 ms per editor frame. Exact coverage runs on worker-owned
  plain snapshots; no World queries or UObject/mode access occur off-thread.
  The editor consumes only ready results and commits source plus ready coverage
  together in one creation transaction. Existing source edits cause coverage
  rebasing with retained projected geometry; stale results never overwrite edits.
  Queued regions preserve order and survive tool/focus changes. Explicit cancel,
  Undo, Layer structural changes, lost World and exit discard pending work without
  joining workers. Save/Brush/Erase wait for completion. Document state moves to
  tooltips; empty footer text collapses without leading newlines.
- Regression-test names: `ComposableCameraSystem.Editor.MeshCamera.ShapeProjectionBudget`
  checks per-resume query caps, partially paused leaves, sample-cache reuse,
  projected heights, floor gaps and density rejection. `ComposableCameraSystem.Editor.MeshCamera.ShapeCreationPreview`
  checks immediate filled outlines for Rectangle/Circle/concave Polygon, consecutive
  queueing, focus/options/cancellation, lost World, Save/mutation gating, footer
  text and atomic completion Undo/Redo. Existing ShapeProjectionAndLimits,
  ShapeInteraction, ShapeEditingAndErase, DocumentUndoRedo and visualization tests
  remain required. Added/updated here, not compiled or run.
- Test blocker / manual verification: project requires Rider/VS compilation and
  editor test runs. Header changes require a full editor restart/build. On an actual
  Level, confirm immediate provisional fill and responsive input for all three
  shapes, then exact terrain/gap/Layer coverage, consecutive type switches, Save
  after completion and creation Undo/Redo. While a worker runs, edit an existing
  Shape and verify rebasing preserves that edit; cancel/change Layer/exit and
  confirm late results never reappear. Actual mode/World collision/worker timing
  cannot be verified by the pure fixtures alone; no latency measurement is claimed.
- Avoid next time: collision and coverage work must not accumulate in release or
  Render. Retain immutable job settings, budget game-thread queries, resolve plain
  snapshots off-thread, and validate document identity before publishing results.
- Possible conflicts: initial fill follows the captured plane and can temporarily
  cover gaps/overlaps until exact results replace it; it never enters saved source.
  One collision query, snapshot copy and final transaction serialization can exceed
  the soft query budget. Cancelled workers may finish on their private snapshots;
  they have no callback or reference to the mode. Pending authoring events allocate
  buffers; steady camera evaluation and the authored sampling contract are unchanged.

## 2026-10-05 - Failed package Save could replace a Discard baseline

- Symptom: restoring mesh Layer edits from the storage actor after a cancelled or
  failed Save would restore unsaved edits instead of the previous saved document.
  Undo could return working source to its clean revision while actor data from
  the failed attempt remained applied.
- Trigger / repro: open Mesh Camera Layers, edit a Layer or paint/erase coverage,
  click Save, then cancel/fail package checkout or saving. Click Discard, including
  after undoing working edits back to the clean revision. Repeat before the first
  successful Save when the attempt creates a hidden storage actor.
- Why / root cause: Save calls SetAuthoringData before PromptForCheckoutAndSave.
  The old mode retained only a SavedRevision GUID, with no independent saved
  document payload and no failed-save actor tracking. Reading the actor therefore
  cannot identify the last successful save. Source revision alone cannot detect
  actor data already applied by failed IO.
- History / blast radius: reviewed DocumentUndoRedo, stroke cancellation/cache
  retention, queued Shape cancellation/lifetime, saved revision checkpoints and
  Shot Editor discard history. Audited initialization, Save/exit, final Undo
  callbacks, GC references, Layer/Shape proxy refresh, storage source/runtime bake
  and native UE5.6 transaction/EditorDestroyActor APIs. No global Undo reset or
  package dirty clearing is introduced.
- Touched files: ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerModeToolkit.h/.cpp, ComposableCameraMeshLayerShapeTests.cpp,
  DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md.
- Fix: add the requested same-sized rounded Discard action to Save's right. Keep
  an independent nontransactional transient checkpoint, GC-tracked through the
  mode and reflected Layer references. Initialize it from the normalized opening
  document and advance only on successful Save. Discard cancels active/pending
  work, restores full document/revision in one scoped transaction and refreshes
  caches/Details. A retained weak failed-save actor restores checkpoint source or
  is removed if that attempt created it; final Undo callbacks compare reflected
  actor source/Layer data to recompute rollback state. Button enablement stays
  constant-time, clean Discard disables, and tool preferences remain unchanged.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.DiscardWorkingDocument`.
  Covers initial/latest checkpoints, Layer identity/properties/asset references,
  projected triangles/ownership, Shape controls/retained cuts, Discard Undo/Redo,
  preferences, selection/feedback/cache refresh, pending/draft cancellation,
  unfinished actual Erase transaction cancellation, simulated existing-actor
  failed-Save rollback, clean-source Undo with dirty actor, and repeated Discard
  after Undo, including actor-only geometry rollback Undo/Redo with unchanged
  Layer properties. Added, not compiled or run.
- Test blocker / manual verification: compile only in Rider/VS; header changes
  require a full editor restart/build. Run the editor automation test. Actual
  checkout/package-save dialogs and new-actor external-package lifetime cannot be
  validated by the pure fixture. In a real Level, cancel/fail Save before and
  after the first successful Save, Discard, Undo/Redo and save again. Confirm the
  failed-attempt-created actor disappears, Undo restores it, and late cancelled
  Shape jobs never return. Confirm both buttons' dimensions at editor DPI.
- Avoid next time: successful persistence owns the checkpoint; applied actor
  memory is not proof of disk Save. Check both working source and failed-save
  actor state, retain asset references through GC, and test Undo across checkpoints.
- Possible conflicts: failed saves leave packages dirty; Discard intentionally
  preserves editor-wide package state and does not write disk. Partial package
  IO is not a disk rollback. Undo of Discard restores committed source and any
  affected actor data, not unfinished drafts/jobs. Runtime bake uses existing
  SetAuthoringData; graph synchronization and camera evaluation are unchanged.

## 2026-10-05 - Bulk Patch expiration skips instances after public handle GC

- Status: fixed; user-reported editor automation passed on 2026-10-05.
- Symptom: context-wide expiration leaves Manual-only Patches/evaluators alive
  when the caller no longer retains their handles.
- Trigger / repro: add two Manual Patches, retain only one handle, finish their
  enter phase, collect garbage, call `ExpireAll`, and evaluate beyond the exit.
  Previously only the retained-handle Patch exited; both must exit.
- Why it happens / root cause: manager-owned cleanup delegated through the
  instance's weak, caller-owned handle. A collected handle caused an early
  return even though the instance remained strongly registered.
- Touched files: `Source/ComposableCameraSystem/Private/Patches/ComposableCameraPatchManager.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraPatchTests.cpp`, `Docs/DesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: shared `ExpirePatchInstance` handles the envelope state and duration
  override. `ExpireAll` calls it directly for manager-owned instances;
  `ExpirePatch` resolves its handle then uses the same helper. Exiting/Expired
  instances remain idempotent; `Apply` retains removal/evaluator teardown.
- Regression-test name: `ComposableCameraSystem.Patches.ExpireAllWithoutRetainedHandle`.
  Expanded coverage includes actual handle GC, duration override, repeated
  expiration without clock reset, partial-enter alpha, and zero-duration exit.
- Verification: source/consumer review and `git diff --check`; the user's
  2026-10-05 editor result shows the named regression succeeded. No shell build
  or automation has been run by Codex.
- Avoid next time: cleanup APIs traverse owned state directly; optional public
  access handles must not control lifetime. Test GC plus envelope idempotency.
- Possible conflicts: Blueprint context cleanup, individual handles and Mesh
  Patch exit share this helper; duration/condition expiration and Sequencer's
  separate overlay map remain unchanged. The original 2026-09-29 issue is the
  same root cause, now fixed rather than bypassed through stronger handles.

## 2026-10-05 - Storage Undo requires rebuilding the new native BVH cache

- Status: caught during source review of the new acceleration, guarded before
  handoff. User-reported editor regression passed on 2026-10-05.
- Symptom: restored regions could miss a ray if triangles changed position
  without changing their counts while native bounds still describe the edit.
- Trigger / repro: save a storage actor transaction, move every triangle
  outside the original ray while preserving vertex/index counts, then Undo.
  Query the original region; Redo must make that ray miss again.
- Why it happens / root cause: Unreal transactions restore reflected geometry,
  while the disposable native BVH does not participate in serialization.
  Cardinality checks cannot detect same-count spatial changes. Actor annotated
  Undo uses a separate virtual overload from plain `PostEditUndo`.
- Touched files: `Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceStorageActor.h`,
  `Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceStorageActor.cpp`,
  `Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshSurfaceTests.cpp`,
  `Docs/DesignDoc.md`, `Docs/TechDoc.md`, `Docs/EditorDesignDoc.md`, `Docs/BugLog.md`.
- Fix: both actor Undo overloads retain `Super` restoration and rebuild query
  resources. A live storage also refreshes selected-family preload resources.
- Regression-test name:
  `System.Engine.ComposableCameraSystem.MeshCamera.SpatialIndexTransformedDocument`.
  Uses actual Undo/Redo with its own `UTransBuffer`, a rotated/scaled document,
  and same-count translation; preserves the user's original transaction buffer.
- Verification: source/UE5.6 API inspection and whitespace checks; the user's
  2026-10-05 editor result shows the transformed-document and BVH-pruning
  regressions succeeded. Existing Mesh authoring Undo/Discard tests remain a
  separate check. No shell build/automation was run by Codex.
- Avoid next time: every disposable derived cache needs explicit load, rebuild
  and transaction-restoration seams; count checks alone are insufficient.
- Possible conflicts: Mesh Save/Discard actor restoration and the 2026-10-04
  authoring Undo work. Layer/Shape GUIDs and authored fields remain unchanged;
  acceleration and preload caches never become transaction source data.

## 2026-10-05 - Preload regression assumed Storage BeginPlay in a GameMode-less world

- Status: corrected in source; IDE compilation and editor rerun pending.
- Symptom: `ProfilePreloadMembershipAndLifetime` reported zero shared preload
  entries instead of two at registration and after the first document unload;
  Camera entry also logged an unavailable CameraType asset after GC.
- Trigger / repro: run the named regression in editor automation. Its helper
  creates a Game world without a GameMode, calls World BeginPlay, spawns two
  storage actors, sets authoring data, and expects automatic registration.
- Why it happens / root cause: UE5.6 World BeginPlay routes Actor BeginPlay
  through GameMode StartPlay. With no GameMode, the actors never begin play,
  so storage registration and live-rebuild preload refresh do not run. Direct
  EnsureProfilePreload calls later mask the missing lifecycle for only the
  Action asset; the soft-referenced Camera can be collected. The Camera
  fixture also had no nodes, and membership-only assertions could pass even
  when no temporary Camera Context was created.
- History / blast radius: reviewed the prior Mesh test API, temporary Context
  ownership, soft-reference GC, Patch-handle GC, and native-cache Undo entries.
  Checked every FMeshProfileTestWorld consumer, storage BeginPlay/rebuild/end,
  registration/reconciliation, and the UE5.6 World/Actor dispatch implementations.
- Touched files: `Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshProfileEffectsTests.cpp`,
  `Docs/TechDoc.md`, `Docs/BugLog.md`.
- Fix: dispatch BeginPlay explicitly on the two storage actors; assert begun
  play, two registrations, and shared preloads before calling direct cache
  helpers. Check live rebuild deduplication. Add a valid Camera node, verify
  Camera and Action cache retention through GC, and assert a real temporary
  Context and camera switch on ready entry. Keep the shared test-world helper
  and production lifecycle unchanged.
- Regression-test name: `ComposableCameraSystem.MeshCamera.ProfilePreloadMembershipAndLifetime`.
  Expanded existing regression; the user's preceding run reproduced the defect.
  Corrected source has not yet been compiled or executed.
- Verification / blocker: project rules require IDE compilation and editor
  automation. Compile UE5_6Editor in Rider/Visual Studio, then rerun the named
  regression and ExclusiveProfileDispatchAndCleanup in the Automation panel.
- Avoid next time: assert fixture lifecycle and registered ownership before
  invoking private helpers. Validate actual effect construction, not only
  membership or restoration to an unchanged camera. Soft references alone do
  not retain transient test assets through GC.
- Possible conflicts: test-only correction; existing shared world consumers,
  production async requests, query acceleration, and Patch expiration are not
  changed. Null-transition cut warnings are separate expected test behavior.

## 2026-10-05 - Mesh Layer PIE visualization rebuilds debug mesh buffers every frame

- Status: fixed in source; IDE compilation, editor regression and frame-time
  comparison pending.
- Symptom: enabling Show Mesh Camera Layers causes sustained heavy frame-rate
  loss throughout PIE, rather than only a startup/toggle stall.
- Trigger / repro: load a Level with substantial painted Layer coverage, enable
  Show Mesh Camera Layers, enter PIE, and compare `stat unit` at a fixed camera
  position with Show off/on. The user confirmed that the drop persists for the
  entire PIE session.
- Why it happens / root cause: the preview submitted resolved cell meshes once
  to the persistent LineBatcher, but persistence covered only its CPU mesh
  arrays. UE5.6 FLineBatcherSceneProxy::GetDynamicMeshElements fills a new
  FDynamicMeshBuilder per mesh/view/frame, creating/uploading all vertices and
  indices repeatedly. Large resolved grids magnify render-thread work. Moving
  storage also rebuilt the resolved visualization instead of changing a mesh
  transform.
- History / blast radius: reviewed the missing-PIE-preview, hidden-storage
  rendering, scene-release crash, boundary fidelity, Layer partition and regional
  cache entries. Audited rendering/export callers, Show/Edit/module teardown,
  streaming/transform ticker, and UE5.6 LineBatchComponent/GeometryFramework
  rendering/lifetime implementations. Keep the pre-teardown cleanup guarantee
  from 2026-07-22; only its renderer backend is superseded.
- Touched files: `Source/ComposableCameraSystemEditor/ComposableCameraSystemEditor.Build.cs`,
  `Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.h/.cpp`,
  `Private/MeshCamera/ComposableCameraMeshLayerRendering.h`,
  `Private/Utilities/ComposableCameraMeshLayerTool.cpp`,
  `Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp` within that
  editor module; `Docs/EditorDesignDoc.md`, `Docs/DesignDoc.md`, `Docs/TechDoc.md`,
  `Docs/ExecutionFlowExamples.md`, and `Docs/BugLog.md`.
- Fix: replace debug mesh batches with engine DynamicMesh components using
  persistent render buffers. A transient Actor in the source PIE Level owns
  components and color materials; global caches retain weak references only.
  Movement updates Actor transforms without mesh changes. Disable collision,
  cooking updates, navigation, ticking, shadows and ray tracing. Cache empty
  documents. Destroy preview Actors on PrePIEEnded/Show off/Edit/module unload
  or disappeared storage; Level ownership also handles streamed-Level removal.
  Preserve resolved geometry, color/alpha and independent external debug draws.
- Regression-test names:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewPersistentMeshes` and
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewWorldRouting`.
  New regression creates actual PIE Actor/components, compares exported mesh
  counts/local positions/material colors, performs GC, applies 120 transform
  changes with zero mesh-change events, and checks independent unregistration
  plus preservation of unrelated debug geometry. Not compiled/executed yet.
- Verification / blocker: project rules prohibit shell builds/editor runs.
  Close UE, compile UE5_6Editor in Rider/Visual Studio after the new private
  GeometryFramework module dependency, restart, and run the named regressions
  plus VisualizationBoundary/VisualizationPartialOverlap. Automated ownership
  checks cannot measure rendered frame time or the full PrePIEEnded/FScene
  release sequence: compare fixed-position Show off/on `stat unit`, then
  stop/restart PIE, toggle during PIE, test SIE/multiple PIE worlds and streamed
  Level removal. Insights creation/build scopes should occur on discovery,
  not on each steady frame or document transform update.
- Avoid next time: inspect the render-thread implementation before treating a
  persistent debug draw as a cached render mesh. Separate geometry lifetime
  from Actor transforms and couple resource ownership to the Level/PIE lifecycle.
- Possible conflicts: do not recreate the 2026-07-22 ownerless strong-component
  scene-release bug; do not inherit the storage actor's hidden-in-game state.
  Persistent geometry still consumes GPU work and translucent fill rate; actual
  gains require measurement on the affected Level. Camera evaluation, query
  BVH, selected-family preloading, Patch lifecycle and serialized data are not
  changed by this renderer fix.

## 2026-10-05 - PIE Mesh Layer overlay lost patches behind the rendered floor

- Status: the disabled-depth workaround below is superseded by the following
  entry, "PIE Mesh Layer overlay draws over the character". The user demonstrated
  its foreground-occlusion regression; current PIE restores depth testing and
  fits disposable preview vertices instead.
- Symptom: some colored Layer patches disappear in PIE while editing displays
  them correctly; camera effects still work. User confirmed the defect is PIE-only.
- Trigger / repro: paint or load Layers on non-flat terrain, enable Show Mesh
  Layers, compare the same area in the editor and PIE. Collision-sampled triangles
  can sit slightly below the rendered terrain between their projected vertices.
- Why it happens / root cause: editor PDI uses GeomMaterial, whose serialized
  bDisableDepthTest is true. PIE used DebugMeshMaterial, which depth-tests. A
  1.5 cm document-Z offset cannot guarantee that approximate triangles clear the
  rendered floor. Native components also lack PDI's disabled backface culling;
  GeomMaterial is one-sided, so changing only its parent would lose the reverse view.
- History / blast radius: reviewed boundary/within-cell ownership, alpha
  de-duplication, PIE world routing, hidden storage, pre-teardown cleanup and
  persistent-mesh frame-time entries. Audited Edit/Show/PIE draw and mesh-export
  consumers. Read UE5.6 DynamicMesh rendering/duplicate-triangle behavior and
  inspected the installed engine materials' serialized bool properties.
- Touched files: ComposableCameraMeshLayerPIEPreview.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp, DesignDoc.md,
  EditorDesignDoc.md, TechDoc.md and BugLog.md.
- Fix: PIE reuses editor GeomMaterial and its Color parameter. One-sided
  materials get a disconnected reverse-winding mesh copy; two-sided materials
  get only the original mesh. Construction remains once per preview, with
  transform-only updates and existing Level ownership/PrePIEEnded cleanup.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewPersistentMeshes` now
  asserts the actual material parent and depth policy, preserved front positions,
  reverse-winding positions/counts, color/alpha, no geometry writes on movement,
  GC ownership and independent cleanup. The old material fails the policy checks.
- Test blocker / manual verification: project instructions require Rider/VS
  compilation and Unreal Editor automation. Tests updated, not compiled or run
  here. Compile in the IDE, run the named regression plus PIEPreviewWorldRouting,
  then compare the reported terrain area in Edit/Show/PIE from above and below.
  Check Show off/on frame times and stop/restart PIE for resource cleanup.
- Avoid next time: renderer replacements must preserve material depth and
  backface policy as well as CPU geometry, color and resource lifetime.
- Possible conflicts: this is a debug overlay, so opaque scene geometry no
  longer occludes PIE Layers, matching editor behavior. One-sided-material
  backfaces increase cached vertices/indices once; they must not be rebuilt per
  frame or submitted twice with a two-sided material. Layer priority, floor
  sampling, authored/runtime data, queries and camera behavior are unchanged.

## 2026-10-05 - PIE Mesh Layer overlay draws over the character

- Status: fixed in source; IDE compilation, editor automation and visual
  verification pending.
- Follow-up: its whole-document publication gate is replaced by progressive
  chunk publication in the next entry. The depth-tested material and static
  floor-fitting policy remain in use.
- Symptom: colored Mesh Layer visualization appears to float over the player
  during PIE and tints foreground character geometry.
- Trigger / repro: enable Show Mesh Layers on a painted floor, enter PIE, and
  view the character in front of that floor. This followed the workaround for
  PIE-only missing patches recorded immediately above.
- Why it happens / root cause: GeomMaterial disables depth testing. Reusing its
  editor overlay policy bypassed the approximate floor geometry problem, but
  also drew through opaque foreground actors. The screenshot reflects missing
  occlusion, not an Actor transform moving above the character.
- History / blast radius: reviewed the previous missing-patch workaround,
  sustained LineBatch frame loss, source-Level ownership/PrePIEEnded cleanup,
  hidden storage, Layer boundaries, alpha partition and document-Z offset.
  Audited rendering exports, PIE factory/ticker/cleanup and automation consumers.
  Checked UE5.6 object-multi-query filtering and DynamicMesh/material APIs.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: restore depth-tested, two-sided DebugMeshMaterial and remove reverse-side
  mesh duplication. Before creating persistent meshes, fit disposable cached
  vertices to the nearest upward-facing static collision within +/-100 world cm
  along document Up, excluding Pawns. Preserve local XY, topology, color and
  source data; apply the existing 1.5 cm local-Z offset once. Misses retain their
  source positions. Shared source-XYZ samples preserve common boundaries and
  stacked floors. All PIE worlds/documents share 256 queries and a soft 4 ms
  per-ticker construction budget. Completed meshes reuse buffers without further
  floor queries. Show off/Edit/PIE teardown/unload cancel pending construction
  through the existing cache release path; Actor ownership remains Level-bound.
- Regression-test names:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewSurfaceProjection`,
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewPersistentMeshes` and
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewWorldRouting`.
  Projection tests cover budget deferral, shared vertices, retained XY/topology/
  colors, cancellation, Pawn rejection, nearest stacked floors, misses and scaled
  anchors. Persistent meshes assert depth testing and two-sided material without
  geometry duplication, GC ownership, transform-only reuse and cleanup.
- Test blocker / manual verification: project rules prohibit shell builds and
  editor automation. Tests added/updated, not compiled or executed here. Close
  UE, compile UE5_6Editor in Rider/Visual Studio and restart; run the named tests.
  Walk through the reported area: the character must occlude floor colors and
  previous missing patches must remain visible. Check stacked/sloped floors,
  Show off and stopping PIE during fitting, repeated PIE, and Show off/on
  `stat unit` at a fixed camera position after initial construction completes.
- Avoid next time: verify opaque foreground occlusion as well as buried-floor
  visibility when changing debug renderers. Fix display geometry instead of
  bypassing depth testing; bound initialization work and test cancellation.
- Possible conflicts / limits: fitting requires nearby static collision and
  cannot guarantee contact with render-only displacement or curvature between
  vertices. Unsupported vertices retain authored preview height; moving floors
  are not resampled after completion. Large documents appear after multiple
  fitting frames; the soft time budget cannot bound one physics query, initial
  clipping or final upload. Runtime queries, camera evaluation, serialized data,
  Layer ownership and editor PDI rendering remain unchanged.

## 2026-10-05 - Show Mesh Layers appears blank while PIE floor fitting is pending

- Status: fixed in source; IDE compilation and affected-Level timing/appearance
  verification pending. User had not waited 10-20 seconds, so indefinite
  non-progress was not established.
- Symptom: enable Show Mesh Layers before PIE; no Mesh visualization appears
  during the initial play period after adding budgeted floor fitting.
- Trigger / repro: load a large painted document, enable Show, enter PIE and
  inspect the initial frames while fitting still has unprocessed vertices.
  The old path creates no preview Actor until the complete document is fitted.
- Why it happens / root cause: a 256-query per-tick construction budget was
  combined with an all-or-nothing publication gate. Large caches therefore draw
  nothing throughout their entire fitting job. Additionally, the 4 ms deadline
  began before world discovery and cache building, allowing unrelated scanning
  work to spend the budget before fitting advances. Existing tests checked final
  mesh correctness and query deferral, but not visibility during construction.
- History / blast radius: reviewed PIE-only missing patches, disabled-depth
  character overdraw, persistent-buffer frame loss, ownership/PrePIEEnded cleanup,
  Layer partition and shared-boundary projection. Audited fitting, factory,
  ticker, transform updates, cancellation and all native-mesh consumers. Keep
  the depth-tested material; restoring disabled depth would regress occlusion.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: publish fitted triangle prefixes in an initial chunk of at most 64
  triangles, then chunks of at most 1024, with a global limit of two chunk
  publications per tick. Remap only ready vertex IDs, retain exact fitted
  positions/color/topology, and consume each
  triangle once. A Level-owned construction Actor keeps previous chunks visible
  while later ones fit. At completion, create the final one-component-per-Layer
  Actor and unregister/destroy construction components. Stable frames retain
  the prior persistent-buffer behavior. Measure only Advance time against the
  shared 4 ms fitting budget; discovery/clipping/uploads cannot starve it.
  Cancellation clears unpublished chunk cursors and destroys published chunks
  through existing cache release. Failed append preserves the old weak Actor
  reference so subsequent release can still unregister it.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewProgressiveMeshes`.
  The fixture spans several chunks, advances with bounded queries, creates real
  registered PIE components from its first batch, before the whole document
  completes, and checks publication limits, exact triangle coverage/no duplicates,
  fitted positions,
  short tails, existing Actor/component reuse, one-component final consolidation
  and cancellation before completion. The previous implementation cannot publish
  those early components. Run PIEPreviewSurfaceProjection,
  PIEPreviewPersistentMeshes and PIEPreviewWorldRouting alongside it.
- Test blocker / manual verification: project rules prohibit shell compilation
  and editor automation. Static review only; the tests have not run here. Close
  UE, compile UE5_6Editor in Rider/Visual Studio and restart. Enable Show before
  PIE, then during PIE; inspect initial partial coverage and final coverage.
  Repeat with Show off or stop PIE during construction, then start another PIE.
  Confirm characters occlude the overlay and the previously missing floor areas
  remain visible. Compare steady-state `stat unit` after consolidation.
- Avoid next time: bounded initialization needs observable partial output as
  well as eventual completion. Test incomplete-job publication, and charge work
  budgets only to the work they govern. Temporary partitioning must consolidate
  so startup scheduling cannot multiply permanent render components/draw calls.
- Possible conflicts / limits: complete coverage still depends on cache size
  and collision-query cost; no fixed first-visible or completion time is claimed.
  Initial cache building, chunk upload and final consolidation are outside the
  soft projection-time budget. Chunks reuse final mesh/material policy, so
  character occlusion, Layer color partition, source data, camera effects and
  Scene cleanup remain unchanged. Static collision/render-geometry differences
  remain subject to the previous floor-fitting limitations.

## 2026-10-05 - PIE preview chunk remap fails to compile with C2373

- Symptom: UE5_6Editor compilation fails at
  ComposableCameraMeshLayerPIEPreview.cpp:114 with MSVC C2373, referencing the
  condition declaration at line 111.
- Trigger / repro: compile the progressive PIE preview change in Rider/Visual
  Studio; the editor-module unity translation unit includes TakeReadyMeshes.
- Why it happens / root cause: the if condition declares `const int32* Vertex`.
  Its scope includes the else body, where `const int32 Vertex` was declared
  again. Different branches do not give that condition variable separate scope.
- History / blast radius: reviewed the progressive-publication and prior
  floor-fitting entries; searched all TakeReadyMeshes callers and the remap
  declarations. The fix changes local names only, without API, geometry,
  publication, allocation or lifecycle changes.
- Touched files: ComposableCameraMeshLayerPIEPreview.cpp,
  ComposableCameraMeshLayerVisualizationTests.cpp, TechDoc.md and BugLog.md.
- Fix: use ExistingVertexIndex for the lookup pointer and NewVertexIndex for
  the newly inserted ID. Both branches retain their prior map/array operations.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewSurfaceProjection`.
  Its first fixture now uses a two-triangle quad with shared IDs, plus a repeated
  unused position and a separate stacked height. It checks that insertion and
  reuse produce four output vertices and preserve the fan indices, while five
  distinct positions are sampled across the source fixtures.
- Verification / blocker: the compiler error itself is guarded by compiling
  the editor translation unit. Project rules prohibit shell compilation/tests;
  source and whitespace checks only here. Recompile UE5_6Editor in the IDE, then
  run PIEPreviewSurfaceProjection and PIEPreviewProgressiveMeshes in the editor.
- Avoid next time: name condition lookup pointers separately from insertion
  results, and remember that an if condition's scope covers its else branch.
- Possible conflicts: none expected; no header, reflection, module, data layout,
  material or serialized changes. This is a local compiler correction.

## 2026-10-05 - PIE floor fitting excludes non-static Blueprint floor collision

- Status: collision eligibility fixed in source; IDE compilation and affected
  Level verification pending. The reported missing patch's actual object type
  has not been inspected, so this mismatch is not yet proven to explain every
  remaining hole.
- Symptom: progressive Mesh Layer loading works, but a flat region still lacks
  color in PIE, even when approached. Editor visualization and camera effects
  work. User identifies the ground as a Static Mesh or Blueprint floor.
- Trigger / repro: author a Layer on a Visibility-blocking WorldDynamic or
  PhysicsBody floor, with cached preview height slightly below that floor;
  enable Show Mesh Layers and enter PIE. The old fitting query never samples
  that floor. Also place a nearer WorldStatic query volume that ignores or
  overlaps Visibility: the old object-only filter can select it as ground.
- Why it happens / root cause: authoring uses complex Visibility traces, while
  PIE queried AllStaticObjects (WorldStatic only). Collision object type and
  channel response are separate constraints. Missing eligible floors leave
  source vertices unchanged and can bury depth-tested overlays. Existing
  projection tests used only WorldStatic ground, missing this parity defect.
- History / blast radius: reviewed prior PIE-only holes, character overdraw,
  progressive publication, persistent rendering, chunk-remap compilation and
  pre-teardown ownership entries. The user's existing editor log reports all
  four PIEPreview tests passed at 2026-10-05 16:01 Hong Kong time before this
  fix. Audited authoring traces, projection consumers, component construction,
  cache reset/cancellation and Debugging console discovery. Keep depth testing
  and progressive persistent buffers to avoid reintroducing those regressions.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: query all object types, then choose the nearest upward-facing hit that
  blocks Visibility. Reject Ignore/Overlap, initial penetration and Pawns,
  including custom WorldStatic Pawns. Preserve the existing query budget,
  shared samples, local XY, one surface offset and source-height fallback.
  Add construction counters and the explicit editor command
  `CCS.Editor.MeshLayers.DumpPIEPreview`: log pending state, actual/expected
  triangles, queries, misses, accepted non-static floors and signed world-space
  height corrections. Count/log rejected native triangle insertions rather
  than silently losing their diagnostic evidence. No steady-state traces/logs.
- Regression-test name:
  `ComposableCameraSystem.Editor.MeshCamera.PIEPreviewSurfaceProjection`.
  Expanded physics fixture verifies WorldDynamic/PhysicsBody floors, closer
  Visibility Ignore/Overlap surfaces, Pawn rejection and diagnostic query/miss/
  non-static-hit counts. Existing stacked-floor, scale and topology assertions
  remain. The former query misses both non-static floors and selects the
  Visibility-ignoring surface; the new assertions expose both failures.
- Verification / blocker: project rules prohibit shell compilation/editor
  automation. Source review and whitespace checks only here. Close UE, build
  UE5_6Editor in Rider/Visual Studio, restart, and run the four PIEPreview tests.
  Enable Show, enter PIE and revisit the flat missing patch after loading.
  If it persists, execute `CCS.Editor.MeshLayers.DumpPIEPreview` in Output Log
  and return its `PIE Mesh Layers:` lines, including any triangle warning.
  `Pending=0` distinguishes completion; equal triangle counts distinguish
  submitted coverage from mesh insertion failure. Miss counts describe the
  whole document, not a particular location.
- Avoid next time: match authoring channel eligibility explicitly; object type
  alone cannot describe floor visibility. Test different object types and
  channel responses, and expose construction/submission counts before making
  another material or offset change.
- Possible conflicts / limits: all-object queries may collect more hits during
  initial fitting; shared query/time budgets still apply. Collision is sampled
  once, so render-only displacement, missing complex collision and moving floors
  remain limitations. This does not change runtime camera queries, serialized
  Layer data, authoring tools, material depth policy or Level-owned cleanup.

## 2026-10-05 - PIE preview diagnostic log fails to compile with C2064

- Symptom: ComposableCameraMeshLayerTool.cpp:83 UE_LOG fails with C2064,
  followed by C2131, C2971 and C2672 in FormatStringSan template validation.
- Trigger / repro: compile UE5_6Editor in Rider/Visual Studio after adding
  CCS.Editor.MeshLayers.DumpPIEPreview. The document-specific log is compiled
  even when no PIE preview cache exists at runtime.
- Why it happens / root cause: DumpPIEPreviewCaches uses a TMap range-for loop.
  Its Pair is a TPair, whose Key is a TWeakObjectPtr field. Pair.Key().Get()
  incorrectly calls the field as a zero-argument function. UE_LOG format
  validation also cannot form a constant result from the invalid argument;
  those template diagnostics are secondary to C2064.
- History / blast radius: reviewed the prior chunk-remap C2373 and floor
  eligibility/diagnostic entries. Searched all Pair.Key() occurrences in plugin
  source and audited the diagnostic callback, command registration and editor
  dispatch adapter. This was the only incorrect field call found.
- Touched files: ComposableCameraMeshLayerTool.cpp,
  ComposableCameraConsoleControlsTests.cpp, TechDoc.md and BugLog.md.
- Fix: access Pair.Key.Get(). Existing format, weak ownership, cache iteration,
  floor fitting and mesh submission remain unchanged.
- Regression-test name:
  ComposableCameraSystem.Editor.Debug.ConsoleControls.MeshLayerPreviewDump.
  Verifies real diagnostic registration, editor-action classification and
  dispatch without a selected game world. The reported compile error itself
  is guarded by compiling the callback's translation unit; a runtime test
  cannot execute an uncompilable implementation.
- Verification / blocker: project rules prohibit shell compilation and Unreal
  automation. Static checks only here. Recompile UE5_6Editor in the IDE and run
  the named test. In PIE with Show enabled, execute
  CCS.Editor.MeshLayers.DumpPIEPreview and verify per-document lines include
  object paths plus triangle/projection statistics. Return those lines if the
  original flat-floor hole persists.
- Avoid next time: distinguish range-for TPair fields from explicit TMap
  iterator accessors. For macro errors, inspect the first failing argument
  expression before altering includes, casts or format strings.
- Possible conflicts: none expected. No header, reflection, public API,
  serialized data, material or lifecycle changes; compiler correction only.

## 2026-10-05 - Large first PIE preview document starves a Level Instance

- Status: scheduling fixed in source; IDE compilation and affected-Level
  verification pending. The live diagnostic output demonstrates starvation of
  the House document. The user subsequently clarified that the reported missing
  patch is on LevelBlock, an ordinary Actor with a StaticMesh child in the main
  Level. Starvation is an independent finding, not the established cause of that
  missing patch; the earlier diagnosis over-attributed aggregate statistics.
- Symptom: a later document stays at zero fitting queries and components while
  the first document progresses. Camera effects remain independent of this
  visualization job.
- Trigger / repro: load a large main-Level storage document and a later Level
  Instance document, enable Show, enter PIE before the first job completes,
  and inspect the latter Level. The user's 16:35:39 Hong Kong log shows the
  main-Level CCS_IndoorSurfaceData_0 pending with 57 components,
  57,408/182,237 triangles and 77,312 queries (zero misses), while the House
  Level Instance's CCS_MeshSurfaceData_0 is pending with zero components,
  0/18,315 triangles and zero queries.
- Why it happens / root cause: the ticker discovers and processes each storage
  Actor sequentially. The first large pending document consumes the shared
  256-query/time budget every tick, so the next Actor never starts fitting.
  Sharing a limit does not make scheduling fair. Chunk publication likewise
  allows an earlier document to consume both publication slots. Existing
  progressive tests covered only one document.
- History / blast radius: reviewed progressive output, fitting-budget accounting,
  hidden storage/Level-owned teardown, collision eligibility, foreground
  occlusion and diagnostic compilation entries. All four prior PIEPreview
  tests passed in the user's 16:35 editor run. Audited ticker discovery, cache
  creation/pruning, fitting, chunk extraction, consolidation, weak ownership,
  source-Level unloading and all projection/factory consumers.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: discover/prune all documents first, then run separate resumable
  round-robin fitting and publication phases. Each fitting visit uses at most
  64 actual queries; each publication visit takes one ready chunk. Preserve
  the unserved job index when the global budget expires. Skip inactive jobs
  and stop after one entirely skipped cycle; a single active document may
  receive repeated visits. Reuse reserved weak-key scratch storage, normalize
  saved indices when streaming changes the queue and reset both positions on
  Show off/Edit/PIE teardown/module unload. Preserve the existing 256-query,
  soft 4 ms and two-publication global limits, depth-tested material, fitting
  semantics and final one-component-per-Layer consolidation.
- Regression-test name:
  ComposableCameraSystem.Editor.MeshCamera.PIEPreviewScheduling.
  Advances real fitting jobs with a 5,000-triangle first document and a
  512-triangle second document under a shared budget. Both receive queries
  and publish fitted first chunks while both remain incomplete. A one-chunk
  publication budget resumes at the second job next tick. A single active job
  retains the full global query budget through repeated visits. Further cases check
  budget suspension, skipped-cycle termination, changed/empty queues.
- Verification / blocker: project rules prohibit shell compilation and Unreal
  automation. Static review/whitespace checks only here. Header change requires
  closing UE, compiling UE5_6Editor in Rider/Visual Studio and restarting.
  Run all five PIEPreview tests. Enable Show, enter the affected House Level
  Instance in PIE and execute CCS.Editor.MeshLayers.DumpPIEPreview after a few
  frames: its query count should increase and fitted chunks should submit
  before the main-Level job finishes. Check stopping/toggling Show during
  fitting and repeat PIE for clean queue reset.
- Avoid next time: every bounded shared-work system needs an explicit fairness
  policy and multi-job tests. Test a small later job behind a large earlier one,
  and save independent positions when different budgets govern different phases.
- Possible conflicts / limits: no runtime camera, serialized data, Layer
  ownership or material-policy changes. Stable frames allocate no scheduling
  buffers or issue floor queries. Existing limitations for collision/render
  geometry differences and unbounded individual query/upload cost remain;
  this fix does not promise an exact first-visible or completion time.

## 2026-10-05 - Missing PIE overlay on an unchanged LevelBlock StaticMesh child

- Status: affected-point diagnostic output now establishes submitted geometry
  beneath the LevelBlock slab. See the following confirmed-cause entry for the
  source fix and exact regression. The diagnostic-only change compiled and ran
  in the user's PIE session; the new fitting fix still awaits IDE verification.
- Symptom: part of the Mesh Layer overlay remains invisible in PIE on flat
  LevelBlock ground, even when approached. Editor visualization and camera
  behavior work. LevelBlock is an ordinary Actor containing a StaticMesh; the
  user confirms no PIE position, scale or mesh changes. House is unrelated.
- Trigger / repro: paint/save Layers on the LevelBlock surface, enable Show Mesh
  Layers, enter PIE and stand inside the missing colored patch. Compare the
  same ground in the editor. No Construction Script/BeginPlay change is needed
  according to the user.
- Initial diagnosis: root cause was not established. Existing diagnostics count
  queries/triangles for entire documents and cannot identify whether triangles
  covering this specific position are absent, still pending or submitted below
  the actual floor. The House starvation finding does not answer this question.
  StaticMesh/Blueprint asset references alone do not prove live collision or
  material behavior. Do not assume non-static collision, actor motion, shader
  displacement or a House dependency without affected-point evidence.
- History / blast radius: reviewed all preceding PIE missing-patch, floor fitting,
  foreground occlusion, progressive output, scheduling, teardown and diagnostic
  compiler entries. Audited projection, preview creation/mesh ownership, native
  Layer query, command dispatch, and their test consumers. Point inspection is
  read-only and command-only; it does not change fitting or rendering policy.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Diagnostic change: extend CCS.Editor.MeshLayers.DumpPIEPreview to probe the
  player Pawn's collision foot point. Log complex/simple floor results, raw
  complex hit identity/height/normal/response, nearby StaticMesh bounds candidates,
  mesh/material assets, native Layer height and submitted DynamicMesh height.
  Guard the preview-minus-floor delta with DepthComparable. Geometry inspection
  reads triangles and transforms without rewriting mesh data, changing materials
  or raising the overlay. No authored LevelBlock asset changes.
- Regression-test names:
  ComposableCameraSystem.Editor.MeshCamera.PIEPreviewSurfaceProjection now checks
  an ordinary Actor with SceneComponent root and scaled child StaticMesh using
  real complex queries. PIEPreviewPersistentMeshes checks submitted coverage at
  a point under a scaled/rotated stacked document, no coverage outside geometry,
  and submitted but buried geometry. These guard the diagnostic and floor cases;
  they do not yet reproduce the exact project-specific rendering failure.
- Initial verification / blocker: project rules prohibit shell Unreal compilation,
  editor launch and automation. No live Unreal inspection tool is available in
  this session; affected-point measurements have not been supplied. Close UE,
  compile UE5_6Editor in Rider/Visual Studio, restart, and run the expanded tests.
  In PIE stand on the missing LevelBlock area, then execute
  CCS.Editor.MeshLayers.DumpPIEPreview and inspect its PIE Mesh Layers lines.
  Pending=1 must be considered before classifying missing submitted coverage as
  final loss. Compare floor and submitted heights only with DepthComparable=1.
  Capturing the actual floor/component and geometry at this point is required
  before selecting the rendering fix and adding its exact failure regression.
- Avoid next time: local rendering defects require measurements at the affected
  point. Separate independent scheduler defects from the user's patch; retain
  uncertainty when aggregate data cannot establish causality. Test Actor-owned
  child StaticMeshes rather than relying only on box-component fixtures.
- Possible conflicts / limits: no runtime camera, source Layer data, collision
  settings, material policy or recurring ticker changes. Diagnostic scans may
  cause a one-time pause on a large mesh. Bounds candidates and collision results
  are not a rendered-depth measurement; a positive height delta alone cannot
  rule out material displacement, rendering visibility or another occluder.

## 2026-10-05 - PIE fitting buries Layers beneath a Visibility-ignoring LevelBlock slab

- Status: user confirms the LevelBlock overlay now displays. Focused automated
  regression results have not been supplied; its source remains pending IDE-side
  automation verification.
- Symptom: the flat LevelBlock region stays uncolored in PIE after loading
  completes, while camera effects and editor visualization work.
- Trigger / repro: author Layers on Landscape, cover that ground with a rendered
  StaticMesh slab slightly higher than Landscape and set the slab's Visibility
  response to Ignore. Enable Show Mesh Layers, enter PIE, stand on the slab and
  dump the preview after Pending reaches 0. The provided log at
  X=1116.067/Y=2188.391 shows 182237/182237 triangles, Pending=0, native Layer2
  Z=-1.992, one submitted intersection at Z=-0.493, LevelBlock_C_1.StaticMesh
  hit Z=0 with Visibility=0, and Landscape collision Z=-1.992 with Visibility=2.
  Both complex and simple fitting choose Landscape. No actor movement, changed
  mesh, missing triangle submission or House dependency is required.
- Why it happens / root cause: fitting reused authoring's Visibility response
  as an eligibility rule. The visible LevelBlock slab ignores Visibility, so
  it is excluded and the preview is fitted to Landscape beneath it. The 1.5 cm
  offset is smaller than the 1.992 cm slab separation, leaving the submitted
  depth-tested mesh about 0.493 cm below the opaque slab. Accepting the slab
  alone is insufficient because Landscape remains nearest to the native source.
- History / blast radius: reviewed previous disabled-depth character overdraw,
  non-static floor eligibility, progressive coverage, fair scheduling, point
  diagnostics and ownership/teardown entries. Audited all ProjectPIEPreviewVertex
  consumers, mesh export/publication and native Layer queries. Preserve existing
  primitive-volume/Pawn exclusions, query budgets, depth-tested material and
  immutable source/runtime triangles.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: accept upward-facing Visibility-blocking collision or rendered StaticMesh
  collision with an opaque/masked material. Check component/owner visibility;
  hidden or fully translucent Visibility-ignoring meshes remain excluded. Choose
  the nearest eligible floor, then promote to the highest rendered StaticMesh
  within 5 world cm above that fixed height. No chained lifts across hit order;
  a distinct upper storey remains separate. Reapply the original local offset
  once and retain XY/topology/Layer identity. No actor-name special case, floor
  collision edit, material depth override or native camera-data rewrite. Point
  diagnostics now log material blend mode and ShouldRender for StaticMesh hits.
- Regression-test name:
  ComposableCameraSystem.Editor.MeshCamera.PIEPreviewOccludingFloor.
  Uses an ordinary Actor's child StaticMesh at Z=0 ignoring Visibility over
  ground at Z=-1.992, plus a separate storey at Z=60. Fits and publishes real
  preview geometry, samples an interior point at the reported foot height and checks overlay Z=1.5
  with native Layer height unchanged. Also tests hidden component/owner rejection,
  translucent rejection, the fixed promotion band and standalone visible
  Visibility-ignoring floor eligibility. Existing PIEPreviewSurfaceProjection
  keeps box-volume Ignore/Overlap, Pawn, transformed-anchor and non-static cases.
- Verification / blocker: source consumer/API/format/whitespace review only.
  Project rules prohibit shell Unreal builds and automation. Close UE, compile
  UE5_6Editor in Rider/Visual Studio, restart, and run PIEPreviewOccludingFloor
  plus the five existing PIEPreview tests. Enable Show and repeat the same
  LevelBlock point after loading: native height stays near -1.992; submitted
  PreviewZ should be near 1.5 with full coverage. Check characters occlude the
  overlay and stable PIE frames retain the existing persistent-buffer behavior.
- Avoid next time: debug visualization follows scene occlusion, not necessarily
  authoring's pick channel. Test a visible Visibility-ignoring slab above the
  exact native collision surface; merely testing one isolated floor or document
  counts misses this failure. Keep nearest-floor selection separate from bounded
  occluder clearance so multi-storey scenes do not snap to the highest trace hit.
- Possible conflicts / limits: editor preview policy only; no runtime query,
  Profile, source data or serialization change. The fixed 5 cm band deliberately
  handles nearly coincident surfaces, not arbitrary floors above the source.
  Collision-free meshes, shader displacement and mixed-material face identity
  still require visual inspection. A StaticMesh with any opaque/masked material
  qualifies; the query does not identify which material section owns the hit.
  Material inspection and the extra hit pass are construction-only and add no
  recurring traces; existing global fitting budgets remain in force.

## 2026-10-05 - Show Mesh Layers stalls at initial geometry preparation

- Status: user confirms PIE loads progressively without the startup hitch.
  Editor Game View visibility regressed and is tracked in the following entry.
  Automated regression results and measured frame times have not been supplied.
- Symptom: user reports a 1-2 second freeze when enabling Show Mesh Layers in
  either the editor or PIE, despite accepting slow progressive mesh display.
- Trigger / repro: load the existing large Layer documents, leave Edit mode,
  enable Show while moving the editor camera or a PIE Pawn. The viewport/input
  pauses before geometry starts appearing. Repeat after toggling Show off.
- Why it happens / root cause: read-only EdMode Render synchronously resolves
  every first-seen document into up to roughly 100000 coverage cells and exports
  a complete Layer mesh. PIE discovery does the same clipping/export before
  reaching its existing floor-fitting budget. The large projection hash reserve
  also runs on the game thread. Limiting physics queries cannot bound these
  earlier stages. Editor PDI subsequently rebuilds full Layer buffers every
  render. PIE's final synchronous whole-document consolidation can cause a
  second hitch at completion.
- History / blast radius: reviewed progressive startup, global fitting budgets,
  fair publication, teardown/Scene ownership, depth testing and LevelBlock slab
  clearance bugs. Audited all runtime visualization, export, projection and
  preview actor factory consumers. Do not alter source data, floor eligibility,
  query budgets, native camera effects or Show menu routing.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewBuild.cpp/.h (new)
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewEdMode.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerPreviewBuildTests.cpp (new)
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: snapshot triangle arrays and enabled/color/identity metadata, excluding
  the BVH, Profiles, World and actors. A dedicated low-priority single-worker
  pool is created during module registration, avoiding shared-pool contention
  and Show-time thread creation. ThreadPool jobs resolve/export coverage;
  editor jobs also prepare native chunks and PIE jobs reserve projection-cache
  capacity. Consume ready futures only. Normal Show off/Exit cancels without
  waiting; module shutdown cancels/drains the registry and joins its owned pool
  before code unload. Waiting only for future readiness is insufficient because
  AsyncPool still destroys the callable afterward; the pool join closes that race.
  Editor Tick registers persistent, non-selectable chunks at most twice per
  frame across viewports, checking a soft 2 ms upload budget. Temporary editor
  previews are hidden in game to prevent duplicated overlays over characters.
  PIE retains 256 queries / soft 4 ms fitting, then publishes at most two chunks
  under soft 2 ms. Fitting/publication completion are distinct; keep draining
  ready tails after fitting finishes. Completed chunks persist without a full
  Layer consolidation upload. Stable frames reuse native render buffers.
- Regression-test names:
  - ComposableCameraSystem.Editor.MeshCamera.AsyncPreviewBuild: proves worker
    execution, immutable snapshots despite source edits/GC, complete overlapping
    Layer coverage/colors against synchronous reference, bounded native chunks,
    projection-cache preparation, replacement/cancellation and complete PIE tails.
  - ComposableCameraSystem.Editor.MeshCamera.EditorPreviewPublication: checks
    world routing, transient source-Level ownership, no package dirtiness,
    hidden-in-game editor previews, non-selectable collision-free components,
    editor material/color, requested batch counts, short tails and unregistration.
  - ComposableCameraSystem.Editor.MeshCamera.PIEPreviewProgressiveMeshes: updated
    to check publication completion and retained full-coverage persistent chunks
    without replacing the first native mesh at load completion.
- Verification / blocker: static consumer/signature/lifetime/format review and
  whitespace checks only. Project instructions prohibit shell Unreal builds and
  automation; IDE compile and real frame timings cannot be verified here. Close
  UE, build UE5_6Editor in Rider/Visual Studio and restart. Run both new tests and
  the six PIEPreview tests. Enable Show in editor and while PIE is already running:
  keep moving during preparation, confirm no initial input freeze and progressive
  complete coverage. Also enter PIE with Show enabled, verify the LevelBlock region
  and character occlusion, and toggle off/on before loading finishes. Repeat PIE
  exit/re-entry and streaming cleanup; pending diagnostics reach 0 with matching
  submitted/expected counts after all tails upload.
- Avoid next time: budget discovery/preparation/upload as well as collision work.
  Moving heavy clipping to a worker is insufficient if result adoption allocates
  the full hash or completion performs a giant mesh upload. Never wait on a
  future from activation, Render or ordinary Tick. Worker inputs must be plain
  snapshots, and cancellation must prevent publication by stale generations.
- Possible conflicts / limits: only Editor-module visualization changes; runtime
  data, serialized authoring, Profiles and camera evaluation remain intact. More
  persistent chunks mean more components/draw calls than one mesh per Layer,
  balanced by small uploads and per-chunk culling. The 2/4 ms budgets are soft:
  one registration or physics query cannot be preempted. Initial source-array
  copies still occur on the game thread; very large source documents and first
  material/shader use require measured IDE-side profiling. Module unload may
  briefly wait for cancelled workers, while ordinary Show toggles never wait.

## 2026-10-05 - Persistent editor Mesh Layers disappear in Game View

- Status: user confirms Game View (G) is enabled. Root cause identified in UE5.6
  scene-proxy visibility code; source fix and regression updated. IDE compile,
  automation and visual confirmation remain pending.
- Symptom: after the asynchronous preview change, PIE is smooth and progressively
  displays Layers, but enabling Show in the editor displays no colored mesh.
- Trigger / repro: enable Game View with G in a Level Editor viewport, then
  enable Show Mesh Layers after leaving Edit mode. Meshes remain absent after
  geometry preparation/publication. Ordinary editor view uses different hide
  rules and does not reproduce the same gate.
- Why it happens / root cause: the preceding fix used both Hidden In Game and
  bIsEditorOnlyActor to keep persistent editor previews from drawing in PIE.
  Editor Game View uses the Game show flags too. FPrimitiveSceneProxy::IsShown
  rejects editor-only owners when Game is enabled and rejects DrawInGame=false
  from the owner's hidden flag. Both flags independently suppress the otherwise
  registered, populated component. The previous regression checked ownership,
  registration and triangle counts and even asserted those hiding flags; it
  never checked scene-proxy draw relevance for a Game View family.
- History / blast radius: reviewed asynchronous startup, persistent chunk
  publication, duplicated-overlay character overdraw, LevelBlock clearance and
  teardown bugs. Audited AppendNativePreviewMeshes, editor EdMode Tick, PIE
  factory callers and all visibility/duplication flag consumers. Read-only UE5.6
  references: Engine/Private/PrimitiveSceneProxy.cpp (IsShown and owner flags),
  CoreUObject/Private/Serialization/DuplicateDataWriter.cpp (RF_DuplicateTransient
  serializes a null reference), Engine/Private/Level.cpp and
  WorldPartition/WorldPartitionStreamingGeneration.cpp (bIgnoreInPIE).
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerPreviewBuildTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: keep preview actors visible and not editor-only. Editor previews instead
  receive RF_DuplicateTransient and bIgnoreInPIE, separating G-view visibility
  from exclusion during PIE duplication/streaming. Their transient, temporary,
  source-Level-owned lifetime and non-selectable components remain intact.
  PIE preview actors retain ordinary visible flags and the depth-tested material.
  Background geometry, publication/fitting budgets and source/runtime data are
  unchanged; no new production per-frame work or rendering waits.
- Regression-test name:
  ComposableCameraSystem.Editor.MeshCamera.EditorPreviewPublication.
  Extended to test the actual published component's render-thread GetViewRelevance
  with ordinary editor and Game View families. Both must have draw relevance.
  Independently restore Hidden In Game and editor-only flags as negative controls
  to reproduce invisible Game View with normal-view visibility, then restore
  the production policy and verify visibility returns. Also checks explicit
  PIE duplication exclusion, transient ownership, no Level dirtiness, material,
  bounded chunks and component unregistration. FlushRenderingCommands is confined
  to automation fixtures to safely query the real render proxy.
- Verification / blocker: consumer/lifetime/API/whitespace review only. Project
  rules require Rider/Visual Studio compilation and prohibit shell Unreal builds
  and automation. Compile UE5_6Editor in the IDE, run EditorPreviewPublication,
  and manually enable Show in normal view and G view. Both should progressively
  display the same geometry without the old startup freeze. Enter PIE with Show
  already enabled; confirm one depth-tested overlay, character occlusion and
  LevelBlock coverage. Exit PIE and toggle G/Show to check persistent cleanup.
- Avoid next time: editor Game View and PIE are distinct contexts sharing Game
  show flags. Use duplication/streaming policy for excluding preview objects,
  and renderer relevance for verifying visibility. Registered primitives and
  matching triangle counts do not prove a view will draw them.
- Possible conflicts / limits: this remains editor-module, transient debug
  visualization. Source data, camera effects, async work and floor fitting do
  not change. Editor Show intentionally remains visible in G view; PIE continues
  using its independent world/material route. RF_DuplicateTransient also prevents
  ordinary object duplication of these disposable previews. No shipping output
  contains their RF_Transient actors. Pixel appearance/frame times still require
  an IDE-built visual check.

## 2026-10-06 - Editor Show Mesh Layers is visible only from below after persistent-mesh migration

- Status: user supplied an underground-view screenshot after the Game View
  visibility fix. Source culling regression identified and fixed; IDE compilation,
  automation and visual confirmation remain pending. The screenshot alone does
  not prove that submitted vertex heights moved below the ground.
- Symptom: Show Mesh Layers appears absent from above in the editor but colored
  surfaces become visible when viewing from beneath the floor. PIE still loads
  progressively and displays the overlays.
- Trigger / repro: with the engine's one-sided GeomMaterial, load a saved Layer
  document, leave Edit mode, enable Show and wait for publication. Compare
  above-ground and below-ground views, including G / Game View. Edit mode's
  previous PDI path and PIE's two-sided material do not share this culling policy.
- Why it happens / root cause: the async optimization replaced PDI mesh draws
  with persistent DynamicMesh components. PDI passed bDisableBackfaceCulling=true;
  GeometryFramework's BaseDynamicMeshSceneProxy::DrawBatch does not set that
  override and follows the material's culling. Keeping the one-sided GeomMaterial preserved
  disabled depth testing but lost two-face visibility. Matching positions, draw
  relevance and source triangle counts could all pass while one viewing direction
  still culled the surface. Raising the mesh would not fix this renderer mismatch.
- History / blast radius: reviewed the recorded one-sided GeomMaterial caveat in
  the prior PIE missing-patches entry, its disabled-depth/character-overdraw
  follow-up, asynchronous startup budgets and independent Game View hide flags.
  Audited every BuildNativePreviewMeshes caller, worker snapshot, publication
  consumer and count assertion. Keep PIE's fitted, depth-tested, two-sided route
  and editor duplication/visibility flags intact; no runtime/authoring mutation.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewBuild.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerPreviewBuildTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: capture the editor material's two-sided policy on the game thread as a
  bool. For a one-sided editor material only, prepare disconnected reverse-winding
  faces on the worker at identical positions. Count both faces toward the native
  1024-triangle upload limit by reducing the source allowance. Native triangle
  accounting includes both faces. Two-sided editor materials and PIE receive
  only original faces. Publication remains two chunks / soft 2 ms per frame;
  toggling Show still never waits. No shader/material asset changes, World access
  on the worker, new floor traces or per-frame topology work.
- Regression-test names:
  - ComposableCameraSystem.Editor.MeshCamera.EditorPreviewBackfaces: verifies
    paired positions, opposite windings, disconnected indices, shared source
    vertices, slopes, mirrored/rotated transforms, unchanged height/XY/source
    data, total triangle bounds, short tails and the single-face route.
  - ComposableCameraSystem.Editor.MeshCamera.AsyncPreviewBuild: actual worker
    output must follow the editor material's face count within existing bounds.
  - ComposableCameraSystem.Editor.MeshCamera.EditorPreviewPublication: persistent
    chunk publication retains all requested faces alongside existing G-view checks.
- Verification / blocker: source/API/consumer/lifetime and whitespace review only.
  Project rules prohibit shell Unreal builds/automation and require Rider/Visual
  Studio. Compile UE5_6Editor in the IDE, restart to remove already published
  single-sided chunks, and run these three tests plus PIEPreviewPersistentMeshes.
  Enable Show and inspect the reported region from above/below, toggle G, and
  confirm progressive loading remains responsive. Enter PIE with Show enabled;
  confirm LevelBlock coverage and character occlusion remain correct.
- Avoid next time: renderer migrations must compare rasterization and material
  depth/culling policies, not only geometry bounds or render-proxy draw relevance.
  Review earlier BugLog caveats when moving a previously PDI-only material to
  native components. A below-only image can be backface culling rather than bad Z.
- Possible conflicts / limits: editor-only transient visualization; no serialized
  data, camera evaluation or Profile changes. Extra editor faces increase total
  cached topology and component count under the unchanged per-frame upload bound.
  No duplicate geometry is emitted with a two-sided material. Real pixel output
  and frame timings still need the IDE-built viewport check.

## 2026-10-06 - Mesh Layers lose uneven-surface patches at a distance

- Status: user confirms r.ForceLOD 0 restores complete coverage, and explicitly
  chooses automatic LOD stabilization while Show is enabled. View-scoped source
  fix and regression added; IDE compile, pixel output and frame times pending.
- Symptom: distant uneven regions have missing colors; moving closer restores
  complete coverage. The screenshot contains lower-Layer-colored gaps inside
  another Layer's region. It does not establish missing submitted triangles.
- Trigger / repro: enable Show, observe uneven ground from far away, approach
  until the coverage appears complete, then return to the identical distant view.
  Repeat in editor and PIE after progressive publication has finished.
- Why it happens / root cause: confirmed LOD dependence rather than a
  distance-controlled loader. The loader does not read the view
  location or delay documents by distance. Completed chunks are persistent and
  have no mesh LOD. Primitive defaults have zero min/max draw distance; the
  preview's Movable components are excluded by CullDistanceVolume eligibility.
  UE5.6 LandscapeVertexFactory.ush interpolates between LOD heights as distance
  changes, while PIE fitting samples static collision once with a 1.5 cm offset.
  This can bury PIE overlays. Installed
  GeomMaterial serializes bDisableDepthTest=true and DynamicMeshSceneProxy disables
  occlusion tests for such material relevance, so the editor report is not
  attributed solely to per-pixel floor depth. The same-view diagnostic establishes
  that stabilizing LOD restores the user's coverage; real output in both modes
  still needs verification with the scoped Landscape family policy.
- History / blast radius: reviewed material depth/character-overdraw, LevelBlock
  slab clearance, progressive startup, Game View flags and editor backfaces.
  Audited preview discovery/publication, materials, primitive draw-distance
  defaults, CullDistanceVolume filters, DynamicMesh proxy bounds/visibility and
  Landscape vertex LOD morphing. Preserve responsive loading, character occlusion,
  floor/storey separation and unchanged authored/runtime geometry.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPreviewViewExtension.cpp/.h (new)
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp
  - Source/ComposableCameraSystemEditor/Private/Utilities/ComposableCameraMeshLayerTool.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerPreviewViewTests.cpp (new)
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: use an Editor-module scene view extension to set LandscapeLODOverride=0
  on ordinary viewport families with a live, published editor/PIE preview Actor.
  BeginRenderViewFamily runs before scene renderer creation and Landscape LOD
  calculation. Show requested state, actual scene world, published Actor lifetime
  and PIE-ending state gate the policy. Asset previews, packaged Game worlds,
  unrelated worlds and scene/reflection/planar capture views are excluded.
  Every family is disposable; Show off and last-preview cleanup leave future
  families' original LOD policy intact. No global r.ForceLOD, serialized Landscape
  ForcedLOD property, vertex-height lift or material/depth policy mutation.
  Publication/cleanup updates weak registrations; callbacks allocate nothing.
  Normal toggles never flush; module unload drains in-flight families before
  releasing extension code. Default-1 CCS.Editor.MeshLayers.StabilizeLandscapeLOD
  permits opting out. User accepted the extra terrain draw cost for complete coverage.
- Regression-test name:
  ComposableCameraSystem.Editor.MeshCamera.PreviewLandscapeLODStability.
  Publishes real editor/PIE meshes, invokes the actual extension callback with
  normal/G-view near/far families, checks unrelated/asset/Game/capture exclusions,
  CVar opt-out, Show off/on, PIE teardown/re-entry, last-Actor removal/destruction,
  unchanged published mesh height, untouched r.ForceLOD and clean Level packages.
- Verification / blocker: source/API/lifetime/consumer review and whitespace
  checks only. Project rules require Rider/Visual Studio compilation and prohibit
  shell Unreal builds/automation. Close UE, compile UE5_6Editor in the IDE, restart,
  and run PreviewLandscapeLODStability, EditorPreviewPublication and
  PIEPreviewPersistentMeshes. Restore r.ForceLOD -1 before enabling Show, compare
  the same distant uneven region in editor/G/PIE, approach and retreat, check
  character occlusion and initial loading responsiveness. Toggle Show off and
  confirm normal terrain LOD resumes. Measure terrain frame cost with Show on.
- Avoid next time: do not equate colors recovering on approach with loading.
  Hold the view fixed and independently vary LOD/publication completion. Confirm
  material depth policy in each mode before attributing both to terrain occlusion.
- Possible conflicts / limits: all Landscape in an eligible view uses LOD 0,
  increasing distant terrain rendering cost; this is not limited to Layer bounds.
  StaticMesh LOD and source assets remain untouched. Collision/render mismatch,
  Nanite terrain, heightmap streaming and material displacement still need visual
  inspection. The scope is editor-only visualization. Disabling PIE depth testing
  would reintroduce character overdraw; lifting all vertices would regress near
  ground and stacked floors. No terrain property save/restore window or asset
  dirtiness is introduced. No new World, UObject or camera API enters the worker.

## 2026-10-06 - PIE Layer remains buried when a visible slab exceeds the 5 cm clearance

- Status: exact height mismatch confirmed in the live UE5_6 log; source fix and
  regression are pending Rider/Visual Studio compilation and editor verification.
- Symptom: the Pawn appears outside colored Mesh Layers while a Layer's Camera
  Profile still activates. The user clarifies that the apparent non-Mesh patch
  is missing only in PIE visualization, rather than an incorrect runtime entry.
- Trigger / repro: enable Show Mesh Layers, enter PIE, wait for nearby colors,
  stand on the flat LevelBlock patch and run CCS.Editor.MeshLayers.DumpPIEPreview.
  The initial Show=0/Documents=0 output cannot diagnose active preview geometry.
  The subsequent live log at 2026-10-06 10:09:41 HKT reports Show=1/Documents=2,
  main-document Pending=0 and 182237/182237 triangles. At foot
  X=2578.856/Y=2839.943/Z=2.275, native Layer2 is Z=-7.070, submitted coverage has
  one hit at Z=-5.570, and the visible opaque Visibility-ignoring LevelBlock
  StaticMesh top is Z=0. The unrelated House document has zero native/submitted
  coverage at this point.
- Why it happens / root cause: the previous LevelBlock fix promotes to a visible
  slab only within 5 world cm above the nearest eligible floor. At this deeper
  Landscape point the gap is 7.070 cm, so the slab is eligible but not selected.
  All triangles publish at native height plus the 1.5 cm offset, below the opaque
  slab. Native camera coverage is correct; runtime Layer data must not be edited
  to compensate for visualization depth. Sampling from the Pawn's foot instead
  finds the slab directly and reports FittedZ=1.5, hiding this source-height-specific
  distinction unless native/submitted heights are also compared.
- History / blast radius: reviewed the 2026-10-05 Visibility-ignoring LevelBlock
  fix, full point diagnostics, progressive publication, async construction,
  character occlusion and the separate distant Landscape LOD issue. Audited
  ProjectPIEPreviewVertex's construction/diagnostic/test callers, publication
  factories and storage QueryLayers. Preserve shared-vertex reuse, fixed-nearest
  anchoring, depth testing, exclusion filters and the global query/upload budgets.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerPIEPreview.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: expand preview-only occluding-slab clearance from 5 to 10 world cm. The
  highest rendered slab is still measured from the original nearest floor,
  never from successively promoted hits. Keep the 100 cm trace reach, nearest
  floor selection, local XY/topology/colors, 1.5 cm offset, immutable native data
  and depth-tested material. No added physics queries, per-frame work or worker
  waits. The existing distinct storey at Z=60 remains excluded from promotion.
- Regression-test name:
  ComposableCameraSystem.Editor.MeshCamera.PIEPreviewOccludingFloor.
  Retains the earlier 1.992 cm fixture and adds the actual 7.070 cm gap, real
  budgeted fitting, publication and interior point sampling. Checks submitted
  Z=1.5, zero misses, full 7.070 cm correction, unchanged native query Z=-7.070
  and rejection of the 60 cm storey. Move the beyond-band slab fixture to Z=11
  so it exceeds the new clearance above native Z=-1.992. Hidden/Pawn/translucent
  eligibility and standalone-floor behavior retain their prior checks.
- Verification / blocker: source, consumer and whitespace review only. Project
  rules prohibit shell compilation/editor/automation execution. Compile in
  Rider/Visual Studio, run PIEPreviewOccludingFloor, then enable Show in a fresh
  PIE session at the recorded point. Expect Pending=0, matching triangle counts,
  NativeZ near -7.070 and submitted PreviewZ near 1.5. Check character occlusion,
  progressive loading and separate upper-storey visualization remain correct.
- Avoid next time: exercise the clearance threshold using source heights, not
  just foot-based queries or total triangle counts. Include a gap above the old
  limit and below the intended limit, along with beyond-limit and storey cases.
- Possible conflicts / limits: this intentionally promotes visible slabs 5-10 cm
  above the nearest floor that the earlier policy left untouched. No runtime
  membership, Profile lifecycle, actor collision, source serialization or Landscape
  LOD change. Gaps greater than 10 cm, collision-free floors, shader displacement
  and curvature between fitted vertices remain outside this bounded correction.

## 2026-10-06 - Mesh authoring hardcodes Visibility instead of a Layer surface channel

- Status: requested Layer Channel feature and focused regression sources added;
  Rider/Visual Studio compile and editor automation remain pending.
- Symptom: a visible StaticMesh surface that ignores Visibility cannot be selected
  as the Layer's drawing surface, even when it blocks a dedicated project channel.
  Hover/Brush/Shape projection can pass through it and hit underlying Landscape.
- Trigger / repro: place a query-collision StaticMesh slab above a Visibility-blocking
  floor. Make the slab ignore Visibility and block Camera or a custom trace channel.
  Previously the Layer offered no Channel choice, and every authoring trace used
  ECC_Visibility. The LevelBlock log demonstrates this response configuration;
  the user explicitly requests a per-Layer Channel field.
- Why it happens / root cause: Layer definitions held identity/Profile/color/enabled
  state but no authoring trace-channel policy. Four independent editor trace sites
  hardcoded Visibility: hover, Brush ring, queued Shape creation and Shape editing.
  StaticMesh type is supported; the fixed query channel prevents targeting it.
- History / blast radius: reviewed Visibility-ignoring LevelBlock occlusion fixes,
  bounded clearance, Shape async cancellation, document Undo/Discard and storage
  round-trip. Audited all Layer definitions/copies, Selection Details, four channel
  trace sites, worker snapshots, storage rebuild and runtime query consumers.
  Consulted read-only UE5.6 GameplayCameras collision-node channel fields and engine
  CollisionProfile enum naming; no reference code or engine file was modified.
- Touched files:
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceTypes.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerTraceChannelTests.cpp (new)
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerShapeTests.cpp
  - Docs/DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: add serialized TraceChannel with displayed name Channel and default Visibility.
  Standard ECollisionChannel Details includes configured project channel names.
  Shared TraceLayerSurface resolves by owning Layer GUID, validates the channel and
  handles every editor surface trace. Missing Layers never use an implicit fallback.
  Existing normal/depth/query filters remain. Layer edits already cancel pending
  jobs; whole-struct Save/proxy/Undo/checkpoint copies retain Channel. Tagged old
  records default to Visibility. Existing triangles are not automatically moved;
  redraw or edit Shape controls to project them onto the newly selected channel.
- Regression-test names:
  - ComposableCameraSystem.Editor.MeshCamera.LayerTraceChannel: real upper StaticMesh
    ignores Visibility and blocks Camera/custom; lower mesh blocks Visibility.
    Checks independent Layer-GUID routing, unblocked/missing Layer rejection, actual
    Brush ring and Rectangle/Circle/Polygon projection, document storage, unchanged
    native coverage, tagged round-trip and legacy records without the new field.
  - ComposableCameraSystem.Editor.MeshCamera.DocumentUndoRedo: actual Channel Details
    handle, document/proxy Undo/Redo and stable Layer GUID.
  - ComposableCameraSystem.Editor.MeshCamera.DocumentDiscard: restore a changed
    Channel from the nontransactional opening checkpoint.
- Verification / blocker: source/API/consumer/whitespace review only. Project rules
  prohibit shell Unreal builds and automation. Close UE, compile UE5_6Editor in
  Rider/Visual Studio, restart and run these three tests. This USTRUCT/UPROPERTY
  change requires a full restart; Live Coding is insufficient. In the tool choose
  a Layer, select Channel, set the intended StaticMesh to block that channel and
  leave Visibility ignored, then paint/save/reopen and inspect editor/PIE coverage.
  Test the default Layer still paints through to the Visibility floor.
- Avoid next time: surface type and trace response are independent. Centralize
  query-channel selection and audit hover, repeated Brush samples, queued creation
  and retained Shape edits together; testing only the cursor hit misses divergence.
- Possible conflicts / limits: Channel selects editor authoring collision, not
  runtime activation filtering. Runtime queries still use baked triangles; PIE
  occluder fitting remains independent and preserves earlier character-depth fixes.
  Floors must have query collision and block the chosen channel. Changing Channel
  does not reproject old brush geometry; project channel definitions are project
  settings, not created/modified by this feature. No extra worker UObject reference,
  query budget change, reflection field on Shape or camera hot-path allocation.

## 2026-10-06 - Automatic Mesh membership crosses an unpainted blocking floor

- Status: explicit Query/Update/Clear API and collision-surface regression sources
  added. Rider/Visual Studio full build, UHT and Unreal automation remain pending.
- Symptom: business cannot choose when Mesh Profiles are queried/applied. A player
  standing on an unpainted upper StaticMesh may activate a Layer painted below it.
- Trigger / repro: paint a Layer at Z=0, place an unpainted query-collision floor at
  Z=100, and query from Z=150 with the former 300 cm downward world query. The old
  subsystem Tick reads Pawn.GetActorLocation and selects the lower saved triangles,
  regardless of the nearer scene collision. Start PIE without any explicit Mesh
  call: automatic polling can enter Profile effects. The user requires business
  ownership of invocation and explicit blocking Channels or a collision Profile.
- Why it happens / root cause: UTickableWorldSubsystem combined discovery, implicit
  Pawn-origin selection and effect reconciliation. Its geometric ray only saw painted
  triangles, so the nearest *painted* surface was treated as the physical floor.
  The authoring Layer Channel does not solve runtime occlusion or caller ownership.
- History / blast radius: reviewed temporary Camera Context ownership/restoration,
  exact Action/Patch cleanup, async Profile preload membership/lifetime, instanced
  storage identity, transformed BVH and Visibility-ignoring authoring/preview fixes.
  Audited all world/storage query callers, effect dispatch, storage registration/
  EndPlay, preload polling, removed Tick fields and companion documentation. Referenced
  read-only UE5.6 CollisionProfile/WorldCollision and GameplayCameras' explicit
  PlayerController activation APIs; no engine/reference code was modified.
- Touched files:
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceTypes.h
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshWorldSubsystem.h
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp
  - Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshQueryTests.cpp (new)
  - Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshProfileEffectsTests.cpp
  - Docs/DesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, EditorDesignDoc.md and BugLog.md
- Fix: replace automatic ticking with a non-ticking UWorldSubsystem. Query APIs are
  read-only and take an explicit world origin plus QueryParams. Channels mode traces
  each distinct supplied channel, taking the nearest blocking hit over their union.
  Profile mode borrows a configured UE collision template and supplies its channel/
  responses, including supported named redirects. Empty/invalid configuration and
  a miss return empty; unknown Profile never falls back. Only saved Layer geometry
  within the first physical hit's +/- SurfaceTolerance is queried, including all
  enabled overlapping Layers and distinct storage instances. An unpainted blocker
  stops the search. Outputs report the collision point and distance, not buried
  preview geometry. Geometry-only storage queries remain internal/debug primitives.
  Explicit UpdateMeshLayers performs this same query then reconciles effects for
  the supplied local PC; invalid/missed queries exit prior scopes. ClearMeshLayers
  releases only that player's effects. Async completion cannot activate anything:
  readiness is retried only on later business Updates. Stop integration via Clear.
  PC/PCM EndPlay and document unregister release ownership without player polling;
  world teardown avoids reactivating ending cameras. Existing family dispatch,
  nested Context order and exact instance cleanup stay intact.
- Regression-test names:
  - ComposableCameraSystem.MeshCamera.BlockingSurfaceQuery: actual two-storey Actor
    StaticMesh collision, upper painted/unpainted cases, channel union/order/custom
    selection, ignored Actor, Block-vs-Overlap, Profile/invalid-name behavior, empty/
    malformed policy, distance and tolerance limits, above/below matching, disabled
    Layers, transformed repeated-GUID documents and public/inline query agreement.
  - ComposableCameraSystem.MeshCamera.ManualUpdateAndClear: no ticking, no query
    side effects, no-Pawn caller position, stable Action identity, exits/Clear
    preserving external Actions, stalled preload/readiness/cleared membership,
    invalid-policy exit, document unload, player EndPlay and CameraManager replacement/
    EndPlay binding cleanup. Its actors
    explicitly begin play because an isolated world without GameMode does not
    dispatch that lifecycle automatically.
  - Existing ExclusiveProfileDispatchAndCleanup and ProfilePreloadMembershipAndLifetime
    continue exercising Camera/Modifier/Action/Patch ownership; remove obsolete
    LastSeenFrame fixture state because automatic expiry no longer exists.
- Verification / blocker: API/consumer/lifecycle/enum/GC/whitespace source review only.
  Project rules forbid shell Unreal builds/editor/automation. Close UE, full build
  UE5_6Editor in Rider/Visual Studio, restart and run the two new tests plus existing
  MeshCamera tests. UCLASS superclass/USTRUCT/UFUNCTION changes require a full restart,
  not Live Coding. Refresh old Blueprint Query nodes and supply QueryParams. Manually
  wire Update after movement using a caller-selected origin and ignored Pawn; wire
  Clear on disable/unpossess. Verify no calls means no entry, two floors do not leak,
  overlapping Profiles exit in order, misses restore gameplay and disabling with
  Clear removes effects. Verify Show still works independently and loading remains
  nonblocking. Profile mode must be a collision preset name, not a Mesh camera Profile.
- Avoid next time: separate passive spatial query, business invocation and scoped
  effect ownership. Always test an unpainted collision blocker above painted geometry;
  testing only nearest painted triangles cannot prove actual surface selection.
- Possible conflicts / limits: automatic entry is intentionally removed; existing
  projects must provide explicit Update/Clear integration and refreshed query inputs.
  A policy that ignores the upper floor permits tracing through it by design. Floor
  query collision is required; no simple/complex fallback is added. SurfaceTolerance
  is an absolute cm band around collision; large values can merge nearby surfaces.
  Existing incorrectly projected geometry outside that band needs redraw or a
  business-selected tolerance. First/growth Blueprint outputs, unusually deep
  overlap (>16) or large UE ignored-Actor lists may allocate; normal BVH traversal,
  profile lookup and steady ownership introduce no extra heap work. Editor Channel,
  progressive visualization, LOD stabilization and authored geometry are unchanged.

## 2026-10-06 - Empty business Mesh Layer queries lack failure evidence

- Status: the user ran the diagnostic. The captured Update rejects a null supplied
  PlayerController before querying collision. Blueprint input correction and a new
  actual Query/Update dump remain pending; automation is not reported as run.
- Symptom / repro: manually call QueryMeshLayers while standing in visibly colored
  coverage; returned array is empty. The user confirms Draw works after selecting
  the intended Layer Channel, but the query still needs investigation. Existing
  preview dumps do not record the business call's actual origin/policy or reject stage.
- Why / root cause: the public boolean/array collapses invalid policy, physical miss,
  penetration, absent registered documents and surface-band mismatch into one result.
  The root cause of this particular live query is not yet established. Earlier logs
  prove incorrectly authored Z=-7.070 geometry beneath a Z=0 LevelBlock, but cannot
  establish whether the newly tested call uses that geometry or a different policy.
- Subsequent runtime evidence: Reason=InvalidUpdateOwner, PlayerController=None,
  CameraManager=None, Local=0, Registered=2. Both saved documents are registered
  and have begun play. No blocking-channel or ignored-Actor rows are present in
  the supplied output, while TraceMode=0 selects Channels; if the output is complete,
  those two arrays are empty. Empty channels would also reject a standalone Query.
  Correct the business wiring: provide the intended local PlayerController to Update,
  supply the configured QueryParams to both APIs, and explicitly ignore the querying
  Pawn as appropriate. Authoring Layer Channel does not populate the runtime policy.
  NativeHit=0 is also reported at (530.359, -6688.660, 88.525), but the actual collision
  query never ran; recheck saved coverage at the intended test point after fixing
  inputs. Do not change first-blocker, tolerance or automatic player ownership rules
  based on this rejected Update. Existing NextQueryDiagnostics already covers null
  Update ownership and empty-channel validation; no runtime source change is needed.
- History / blast radius: read Layer Channel and Visibility-ignoring LevelBlock
  history, explicit Query/Update/Clear ownership, first-blocker protection and storage
  BeginPlay/registration. Audited all world query consumers and the native/BVH query
  path. Read UE5.6 console command and expected-message APIs; reference engine files
  remain unchanged. No Blueprint signature, drawing or collision behavior is changed.
- Touched files:
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp
  - Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshQueryTests.cpp
  - Docs/DesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md
- Diagnostic fix: non-shipping CCS.MeshLayers.DebugNextQuery arms one weak Game/PIE
  world request. The next actual business Query or Update consumes it, including
  invalid input/ownership. Output gives a reject reason, actual caller configuration,
  blocking Actor/component, registered-document count, enabled/native triangle counts,
  and nearest enabled native source height at that XY inside a printed probe range.
  Other worlds cannot consume the request. Loaded document discovery never registers
  actors, enables Layers, rebuilds source or adds probe hits to results. No player
  lookup, implicit query/update, scene retrace, asset load or effect activation.
  Dormant diagnostics do not format strings or scan actors; shipping strips the command.
- Regression test: ComposableCameraSystem.MeshCamera.NextQueryDiagnostics.
  Uses the real console command and two query worlds. Checks one-shot consumption
  on empty policy, world isolation, exact -7.070 native/physical mismatch logging,
  read-only unregistered document discovery, unchanged successful Layer identity,
  physical miss and invalid Update owner. Existing BlockingSurfaceQuery and
  ManualUpdateAndClear retain membership/first-blocker/lifecycle coverage.
- Verification / blocker: source/consumer/format/whitespace review only. Project rules
  forbid shell Unreal builds/tests. Compile UE5_6Editor in Rider/Visual Studio and
  restart UE. Run NextQueryDiagnostics, BlockingSurfaceQuery and ManualUpdateAndClear.
  In a fresh PIE, stand on the failing region, enter CCS.MeshLayers.DebugNextQuery
  in the game console, then execute the existing business Query/Update. Paste all
  Mesh Layer Query lines; if only Armed appears, that world has not called the API
  again. Show Mesh Layers need not be enabled. Only .cpp/test/docs change this turn.
- Avoid next time: diagnose the actual caller's policy and collision hit before
  changing tolerance, guessing an Actor restriction or comparing fitted preview height.
  An empty query is valid behavior for several distinct rejection conditions.
- Possible conflicts / limits: this diagnostic does not fix or migrate buried geometry,
  supply missing channels, ignore a Pawn implicitly or activate camera effects. Native
  probe height is the nearest enabled saved surface inside ProbeRange and may belong
  to another storey; it is evidence, not membership. The first next call in the armed
  world wins when several business callers exist. Run the command in the PIE game
  console; Editor-world invocation reports that instruction without falling back.
  Explicit one-shot formatting/probing is diagnostic work, not normal per-frame work.

## 2026-10-06 - Scene-centered Layer matching changes the original ray and shares hit heights

- Status: source and regression tests updated; IDE compilation and automation
  execution remain pending. The user chose to reject only blockers above a Layer
  beyond tolerance; missing scene hits and empty Channels preserve native hits.
- Symptom: a saved Layer may be selected outside the business-supplied ray, or a
  farther scene surface may select a different painted floor. Grouped Layers can
  report another Layer's height and pass an occlusion check using that borrowed point.
- Exact trigger / repro:
  - With scene floor Z=0, saved Layer Z=4, origin Z=1 and tolerance 5, the old
    scene-centered ray returns geometry behind the original downward origin.
  - With scene floor Z=0, saved Layer Z=-2, origin Z=20, maximum distance 21 and
    tolerance 5, the old matching band returns geometry beyond the original endpoint -1.
  - With saved floors Z=100 and Z=0, origin Z=150, and a policy blocking only the
    lower floor, collision-centered matching selects Z=0 instead of native Z=100.
  - With global saved nearest Z=12, another document containing Layers Z=10 and
    Z=7, scene blocker Z=14 and tolerance 5, the Z=7 Layer can borrow Z=10 and
    incorrectly pass the blocker comparison. One Layer with triangles at Z=8
    and Z=10 must report Z=10 regardless of visitation order.
- Why / root cause: the world query used the scene hit to replace the geometry
  ray origin and length with a +/- tolerance band. This is height sampling around
  collision, not intersection with the original caller segment. Native storage
  also assigned one shared nearest point to every Layer returned in that band.
  Filtering documents by their shared point can include triangles outside the
  global nearest-surface band, especially across Level Instances/documents.
- History / blast radius: reviewed Visibility-ignoring LevelBlock projection,
  authoring Channel isolation, manual Query/Update/Clear ownership, first-blocker
  protection, one-shot query diagnostics, BVH pruning and transformed-document
  Undo/Redo. Audited native/world query consumers and Profile entry/exit consumers.
  Player ownership, preload readiness, source geometry and editor preview fitting
  remain separate from this query change.
- Touched files:
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceTypes.h
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshWorldSubsystem.h
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceTypes.cpp
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshSurfaceStorageActor.cpp
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp
  - Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshQueryTests.cpp
  - Docs/DesignDoc.md, TechDoc.md, EditorDesignDoc.md, ExecutionFlowExamples.md and BugLog.md
- Fix: validate policy, independently intersect the original downward segment with
  saved geometry/BVH, find the global nearest hit, and collect overlaps using a
  length capped by global nearest plus tolerance and the original maximum. Native
  optional distance output retains each Layer's nearest triangle hit and aligned
  Layer ordering; storage transforms each hit independently. Scene collision uses
  the identical original segment. A blocker above each native Layer by more than
  tolerance rejects it; same-height, nearby or lower blockers do not. Empty Channels
  skips physics and a valid trace miss retains geometry. Never relocate outputs to
  collision or retry a farther saved floor after blocking the nearest hit. NativeRay
  diagnostics expose the original hit distance and signed blocker separation.
- Regression tests:
  - ComposableCameraSystem.MeshCamera.IndependentRayIntersections: real StaticMesh
    blockers, independent nearest geometry, blocker separation, Profile/ignored
    Actor, geometry-only/no-blocker policies, original origin/endpoint boundaries,
    global document clipping, per-Layer rejection and nearest hit precision.
    Compares indexed/linear distance outputs and checks pruning and miss reset.
  - Updated BlockingSurfaceQuery and NextQueryDiagnostics for the chosen occlusion
    rule; ManualUpdateAndClear now uses an actually invalid channel for its invalid
    input cleanup case. Existing SpatialIndexEquivalenceAndPruning and
    SpatialIndexTransformedDocument retain index/transform/Undo regression coverage.
- Verification / blocker: source/consumer/format/whitespace review only. Project
  instructions prohibit command-line Unreal compilation or automation. Close UE,
  compile UE5_6Editor in Rider/Visual Studio and restart; header/native signature
  edits require a full IDE build, not Live Coding. Run IndependentRayIntersections,
  BlockingSurfaceQuery, NextQueryDiagnostics, ManualUpdateAndClear and the existing
  spatial-index tests. In PIE, query a painted lower floor with an unpainted blocking
  floor above it, then remove/ignore the blocker or use empty Channels. Inspect both
  boolean/array results and native SurfacePosition. Arm DebugNextQuery before the
  next real business call to inspect NativeRay and BlockedBeforeLayer evidence.
- Avoid next time: derive both intersections from the same unchanged caller ray,
  test its endpoints, and preserve each returned Layer's actual intersection.
  BVH visitation order and a document's nearest height do not prove another Layer's
  nearest hit. Clip global collection before querying per-document overlap sets.
- Possible conflicts / limits: empty Channels and scene misses now permit saved
  membership intentionally; businesses requiring occlusion must supply channels
  that Block relevant surfaces. Layer authoring Channel still does not populate
  runtime policy. Unknown Profile/invalid channels fail; no automatic player polling
  or implicit ignored Pawn is added. SurfaceTolerance groups nearby native hits
  and permits that much blocker separation, so large values can merge floors.
  Incorrectly baked heights need redraw or a deliberate tolerance. Normal queries
  use inline capacity 16 and BVH traversal; deeper overlap/large UE ignored lists
  retain their documented allocation limits. Two native queries per document add
  BVH traversals; no per-frame index construction, visualization or collision edits.

## 2026-10-06 - Geometry-only membership crosses an unpainted supporting floor

- Status: source, regression tests and living documents updated. IDE compilation
  and UE automation execution remain pending; no build/test run is claimed.
- Symptom: a character standing on an unpainted upper storey can activate a Layer
  painted only on a lower floor. Collision channels that ignore the upper floor,
  or empty Channels, make membership independent of the actual supporting floor.
- Exact trigger / repro: paint a Layer at Z=0, place a walkable upper floor at
  Z=100 without a Layer, stand above that floor, and query downward 300 cm using
  empty BlockingChannels. The former query selects the lower saved triangles.
- Why / root cause: nearest painted geometry is not current physical ground.
  The previous chosen occlusion policy accepted empty Channels/no scene blocker;
  absence of a configured blocker did not identify the surface supporting the
  character. Adding a GUID to painted triangles alone would not discover the
  unpainted upper floor. This turn replaces that former policy explicitly.
- History / blast radius: reviewed the earlier automatic-membership bug, empty
  query diagnostics, independent/per-Layer ray intersections, cross-component
  authoring seams, native BVH/Undo transforms and manual ownership tests. Audited
  all query consumers, Profile readiness/entry/exit, PC/PCM replacement/EndPlay,
  storage unload and editor visualization. Referenced read-only UE5.6
  CharacterMovement CurrentFloor/ImpactPoint, Recast/Detour bounded projection and
  GameplayCameras explicit player activation. Existing external edits preserved.
- Touched files:
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshSurfaceTypes.h
  - Source/ComposableCameraSystem/Public/MeshCamera/ComposableCameraMeshWorldSubsystem.h
  - Source/ComposableCameraSystem/Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp
  - Source/ComposableCameraSystem/Private/Tests/ComposableCameraMeshQueryTests.cpp
  - Docs/DesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, EditorDesignDoc.md, BugLog.md
- Fix: Query/Update now require business GroundHit and
  FComposableCameraMeshGroundQueryParams (SurfaceTolerance only). Remove old trace
  mode, BlockingChannels, CollisionProfile, MaxQueryDistance, bTraceComplex and
  IgnoredActors. Require valid blocking nonpenetrating ground and a live same-world
  component. Intersect exact saved triangles at ImpactPoint XY in the bounded
  ground Z +/- tolerance interval using existing native BVH. Group the entire
  interval, check every Layer's own intersection, and preserve scoped document
  identity/order. SurfacePosition stays the saved point; VerticalDistance reports
  absolute ground-height separation. Missing/invalid/unmatched ground returns empty
  and Update exits old effects. Clear and all Profile lifecycle handling remain
  caller-driven. No physics retrace, Pawn polling, SurfaceId/provenance fields or
  cooked triangle format/memory changes are introduced.
- Regression-test names:
  - ComposableCameraSystem.MeshCamera.GroundHitQuery: real business Pawn traces on
    two Actor StaticMesh floors, upper unpainted/painted isolation, capsule Sweep
    ImpactPoint versus Location, no scene retrace, public API/result reset,
    invalid/penetrating/expired/wrong-world ground and invalid/overflowed numerics.
  - ComposableCameraSystem.MeshCamera.GroundHitGeometry: symmetric inclusive height
    bounds, per-Layer points/distances, disabled coverage, exact zero tolerance,
    triangle-vs-AABB coverage, slope height and repeated/transformed documents.
  - ComposableCameraSystem.MeshCamera.NativeRayPrecision: retain indexed/linear
    nearest per-Layer distance agreement, BVH pruning and aligned miss-output reset.
    This replaces the obsolete world-occlusion IndependentRayIntersections test.
  - NextQueryDiagnostics: updated one-shot actual-ground outcomes and read-only
    height discovery. ManualUpdateAndClear: retained ownership tests plus missing
    GroundHit and invalid tolerance exit. GroundHitQuery replaces BlockingSurfaceQuery.
- Verification / concrete blocker: source/consumer/lifetime/whitespace review only.
  Project instructions prohibit shell Unreal builds/editor/automation. Close UE,
  build UE5_6Editor in Rider or Visual Studio, restart, and run the five tests above
  plus SpatialIndexEquivalenceAndPruning, SpatialIndexTransformedDocument,
  ExclusiveProfileDispatchAndCleanup and ProfilePreloadMembershipAndLifetime.
  USTRUCT/UFUNCTION changes require a full build/restart, not Live Coding.
  Refresh/recreate old Blueprint Query/Update and Make QueryParams nodes. Connect
  CurrentFloor.HitResult after WalkableFloor in ordinary Character Walking, or
  business ground from custom movement. Call Update after movement for the local
  PC; Clear on loss of ground/disable/unpossess according to business policy.
  In PIE verify upper unpainted floor stays inactive, painted floors trigger only
  their own Layers, jumping/invalid ground clears owned effects, and Show loading
  remains independent. Existing painted documents need no redraw or resave.
- Avoid next time: select supporting ground independently of tagged coverage.
  Test an unpainted floor above painted data, not just two painted surfaces. Keep
  each Layer's actual triangle intersection and test both sides of the ground
  interval; capsule center is not its ground contact point.
- Possible conflicts / limits: old Blueprint/C++ query signatures require explicit
  migration. GroundHit freshness, walkability and custom movement/airborne policy
  belong to business; a wrong hit can still produce a wrong Layer. Matching uses
  world-Z height and coverage, not Component ownership. Large tolerance can merge
  close storeys; collision/render discrepancies may need corrected authoring or
  deliberate tolerance. Steady <=16-Layer inline queries add no heap allocations;
  larger overlap/Blueprint output growth retain documented allocation limits.
  Layer authoring Channel, preview fitting/LOD, existing geometry and Profile
  dispatch/cleanup semantics remain unchanged.

## 2026-10-07 - Uneven Mesh Layer paint accumulates alpha and leaves small uncovered/buried patches

- Status: source fix and three focused regressions added. The user's Level has
  not been executed here; IDE compilation, automation and viewport verification
  remain pending. Numeric geometry checks are not an Unreal test pass.
- Symptom: one Layer shows irregular darker fragments on uneven Landscape;
  painting also leaves many small areas apparently uncovered. The screenshot
  alone cannot distinguish missing saved triangles from buried preview geometry.
- Trigger / repro: repeatedly Brush or Draw the same convex/concave ground,
  including overlapping Layers; compare Edit, Show and PIE after loading. Use a
  tiny sloped footprint whose actual overlap differs by less than 5 units but
  whose extrapolated grid-center planes differ by more than 5; also test a curved
  surface with 100-unit initial sample spacing against its actual floor height.
- Why / root cause: the display cache assigned whole patches to height buckets
  using one extrapolated center height, then subtracted entire XY footprints.
  It could either retain duplicate translucent coverage or remove separated
  coverage when the height band crossed a cell. Authoring tested seven locations
  for Draw support but emitted only corners, with no curvature-error check;
  Brush emitted a center/rim fan and traced along its center normal. Interiors
  could remain far from the floor, projection directions could shift neighboring
  XY samples, and one failed sample discarded a large otherwise supported leaf.
- History / blast radius: reviewed cross-component brush seams, accumulated
  alpha/Layer priority, exact preview silhouettes, regional erase/stroke caches,
  PIE character occlusion, progressive publication and Landscape LOD stability.
  Audited every FProjectedShapeBuild/BuildProjectedShape consumer, native cache
  reader, incremental/full resolver, saved/runtime preview export and Layer
  Channel tests. Preserve real holes, separate storeys, erase masks, transactions,
  cancellation, Profile ownership and the business GroundHit query contract.
- Touched files:
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerRendering.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerShapes.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/MeshCamera/ComposableCameraMeshLayerEdMode.cpp/.h
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerVisualizationTests.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerShapeTests.cpp
  - Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerTraceChannelTests.cpp
  - Docs/EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md, BugLog.md
- Fix: index all elevations in one XY cell and clip pairwise subtraction to the
  actual plane-height band abs(delta) <= 5 local units. The full-cell shortcut
  verifies all incoming heights. Refine seven-point corner-interpolation error
  above 1 world cm, converting Draw thresholds through the anchor's maximum
  absolute scale, with bounded depth/edge size/output; mixed support refines before
  omission while entirely missing floor stays absent. Emit curved leaves from
  projected centroids and recursively shared cached edge samples; planar leaves
  retain one triangle. Brush reuses this builder with document-Up traces and
  relative-world centimeter coordinates before conversion to document local,
  preserving small details far from the origin. Draw projection/emission keeps
  the existing per-frame budget; Brush has a 4096-triangle stamp cap and explicit
  density feedback. Failed density preserves the preceding source.
- Regression-test names:
  - ComposableCameraSystem.Editor.MeshCamera.VisualizationUnevenSurface
    checks repeated/sorted ownership, center-extrapolation false separation,
    exact partial height-band subtraction, coarse grids, stacked floors and
    runtime-data preview parity.
  - ComposableCameraSystem.Editor.MeshCamera.ShapeCurvatureAndSeams
    checks complete footprint area, native saved triangle intersections near the
    actual curved ground, unequal-refinement edge continuity, scaled centimeter
    bounds, query budgets, sample reuse, coverage beside a small true gap and
    failure preservation.
  - ComposableCameraSystem.Editor.MeshCamera.UnevenBrushProjection
    uses actual complex collision on a curved StaticMesh, the real Brush method,
    saved storage queries and a scaled far-origin anchor to check interior precision.
- Verification / blocker: source/consumer/lifetime review and git diff --check.
  An independent arithmetic check of the curved fixture conserved 10000 units^2,
  hit all 100 interior probes, reached 0.234375-unit maximum height error and
  found no different-height T junctions. This does not compile or run UE code.
  Project instructions prohibit shell Unreal builds/editor automation. Close UE,
  compile UE5_6Editor in Rider/VS, restart, run the three regressions plus
  ShapeProjectionAndLimits, ShapeProjectionBudget, LayerTraceChannel,
  IncrementalVisualization, VisualizationBoundary, VisualizationPartialOverlap,
  AsyncPreviewBuild and DocumentUndoRedo. Repaint the same rough patch using
  Brush and all Draw types, overlap another Layer, erase a tiny real hole, inspect
  near/far Show and PIE, and confirm characters still occlude PIE overlays.
- Avoid next time: compare surfaces at actual overlapping footprints, not a
  representative extrapolated center. Check saved-query height and shared-edge
  continuity in addition to total area. A support sample alone does not constrain
  interpolation error or prove the whole triangle follows the floor.
- Possible conflicts / limits: curved authoring produces more triangles/traces
  and can increase saved/baked geometry memory; no per-triangle fields, SurfaceId,
  runtime API or source format changes. Brush remains bounded synchronous event
  work, so frame cost requires the viewport smoke test. Sampled approximation
  cannot promise arbitrary sub-resolution detail; missing collision, short
  Projection Distance, steep normal rejection, unresolved discontinuities and
  collision/render mismatch can still leave legitimate omissions. Existing
  triangle-only Brush strokes need repainting for denser source, and previously
  missing triangles cannot be recovered by merely toggling Show. Existing Shape
  controls can regenerate source through an edit. Display refresh alone applies
  the height-band resolver. Stable Landscape LOD and 1.5-unit preview offset,
  depth testing, progressive startup and manual GroundHit Update/Clear stay intact.

## 2026-10-07 - Mesh Layer Edit keeps rebuilding unchanged viewport fill buffers

- Status: source optimization and three regressions added; IDE compilation,
  automation, real viewport pixels and frame timings remain unverified.
- Symptom: opening Mesh Layers Edit (Brush / Draw / Layers) substantially reduces
  frame rate, including idle editing. User requires current functionality and
  presentation to remain intact.
- Trigger / repro: hold the viewport/camera fixed over a large painted document;
  compare closed Edit, fully loaded Show and Edit with the mouse outside the
  viewport and no pending Shape. Repeat with dense curved authoring geometry.
- Why / root cause: coverage polygons were cached, but every Edit Render called
  DrawResolvedLayer for every enabled Layer. Each Layer scanned the entire cache
  twice, reconstructed FDynamicMeshBuilder vertices/tangents/indices and dynamic
  material resources, then uploaded disposable buffers. Target grid density is
  approximately 100000 cells rather than an output-triangle cap; exact boundary
  fragments and denser curved source amplify this repeated work. This code path
  establishes avoidable work, not a measured percentage of the user's frame.
- History / blast radius: reviewed prior brush regional-cache, release refresh,
  exact boundary/alpha ownership, persistent PIE/Show buffers, Game View hiding,
  reverse-face opacity and Landscape LOD entries. Audited every visualization
  mutation, worker-installed Shape cache, Undo/Discard/cancel, Layer ordering,
  control-point hit proxy and mode Exit. Consulted installed UE5.6 renderer APIs
  read-only. Preserve saved/runtime data, sampling/query/Profile logic and Show/PIE.
- Touched files: MeshCamera/ComposableCameraMeshLayerEditPreview.h/.cpp (new),
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerRendering.h/.cpp,
  Tests/ComposableCameraMeshLayerEditPreviewTests.cpp (new), EditorDesignDoc.md,
  TechDoc.md, ExecutionFlowExamples.md and BugLog.md, all editor code/docs.
- Fix: Level-owned transient fill components retain vertex/index/factory resources.
  Partition by Layer and 32-cell XY tiles; refresh only dirty tiles after
  Brush/Erase, including their unchanged neighbors and removed cells. Full
  changes/regrids refresh all tiles. Stable Render does not traverse patches or
  create/upload a fill mesh. Keep separate CPU/GPU dirty flags, including ready
  Shape installation. Reuse GeomMaterial and exact float RGB/alpha with the same
  clamp, fan topology, normals/tangents, UVs, offset, depth testing and disabled
  backface culling. Keep drafts/controls/hover and picking on PDI. Exclude capture
  views, collision, selection, shadows/nav/ray tracing, PIE duplication and
  temporal primitive occlusion; Game View remains visible. Exit destroys the actor;
  scene ownership releases buffers safely. Failed publication retains PDI fallback.
- Regression tests: ComposableCameraSystem.Editor.MeshCamera.EditPreviewPersistentBuffers
  (actual buffers/proxy reuse, negative tiles, scaled anchor, float colors/alpha,
  sloped heights, Layer enable/reorder, G view/capture policy, clean package and
  teardown); EditPreviewRegionalUpdates (erase/restoration and remote buffer
  identity, empty cache); EditPreviewInvalidation (actual mode idle Render creates
  no PDI fill resources, full dirty flags and color refresh).
- Verification / blocker: static consumer/resource-lifetime/API review and
  git diff --check only. Project rules prohibit shell builds/editor/tests. Close
  UE, compile UE5_6Editor in Rider/VS and restart: new reflected component requires
  full compilation. Run the three regressions plus DocumentUndoRedo,
  StrokeVisualizationRefresh, DiscardWorkingDocument, VisualizationUnevenSurface,
  EditorPreviewPublication and PreviewLandscapeLODStability. Manually compare
  fixed-view FPS and near/far pixels; Brush, all Draw types, Select/control drag,
  Erase/Shift, undo/redo, Discard/save, Layer reorder/color/enable, G and Edit/Show/PIE
  switching must retain current behavior. Look for ghosts or duplicate opacity.
- Avoid next time: caching CPU geometry does not imply persistent GPU buffers.
  Test actual proxy/buffer identity and idle draw resource counts, not cache flags
  alone; treat already-resolved asynchronous results as separate publication work.
- Possible conflicts / limits: cached CPU/GPU geometry consumes retained memory
  and spatial tiles add draw batches. First-open coverage and mutation-time tile
  uploads remain synchronous; Brush sampling and regional resolver scans remain
  as before. No mesh density/LOD/material asset/runtime API reduction is used.
  Pixels and timing must be confirmed in the user's Level before claiming parity
  or a specific speedup.

## 2026-10-07 - Mesh Layer Edit preview lacks builder definition and shadows Bounds

- Symptom: IDE compilation fails in ComposableCameraMeshLayerEditPreview.cpp
  with C2079 for FPrimitiveUniformShaderParametersBuilder, cascading C2664/C2665
  at BuildUniformShaderParameters/Uniform.Set, and C4458 for a local Bounds.
- Trigger / repro: compile UE5_6Editor in Rider or Visual Studio after adding
  the persistent Edit scene proxy, with inherited-member shadowing treated as
  an error and no incidental unity include supplying the builder definition.
- Why / root cause: PrimitiveSceneProxy.h and SceneManagement.h only
  forward-declare the builder. Its defining header was not included at the
  construction site. The component's local geometry box reused the inherited
  USceneComponent::Bounds name.
- History / blast radius: checked the 2026-07-19 mesh editor mode incomplete
  type/shadowing bug and all Edit preview callers. SetGeometry callers, scene
  proxy resource lifetime, render parameters and runtime queries are unchanged.
- Touched files: Source/ComposableCameraSystemEditor/Private/MeshCamera/
  ComposableCameraMeshLayerEditPreview.cpp; Docs/TechDoc.md; Docs/BugLog.md.
- Fix: include UE5.6's PrimitiveUniformShaderParametersBuilder.h directly and
  rename the local box to VertexBounds. No rendering or bounds math changes.
- Regression-test name: ComposableCameraSystemEditor compile: Edit preview
  builder include completeness and inherited-member shadowing.
- Test blocker / verification: these are compile-time failures before automation
  can load. Project rules prohibit shell builds. Rebuild UE5_6Editor in Rider/VS;
  where available also compile this translation unit without unity includes.
  Then run EditPreviewPersistentBuffers, EditPreviewRegionalUpdates and
  EditPreviewInvalidation in the editor. No IDE compile pass is claimed yet.
- Avoid next time: inspect the defining header, not only forward declarations or
  function signatures; audit base-class member names when adding component locals.
- Possible conflicts: none expected; only type visibility and local naming
  changed. Coverage, colors, transforms, tools and persistent-buffer behavior
  remain the same.

## 2026-10-07 - Show Mesh Layers does not resume after closing Edit

- Symptom: Show is checked but no Layer overlay returns after Edit closes;
  entering Edit from the tool menu can instead clear the previously enabled Show.
- Trigger / repro: enable Show Mesh Layers, enter Edit Mesh Layers from the menu
  or mode selector, then close its panel or deactivate Edit. Observe checked
  state and actual filled meshes after normal progressive loading.
- Why / root cause: Show intent and the actual read-only mode are separate.
  Mutual exclusion deactivates the Preview mode and releases its geometry, but
  there was no restoration path. The Edit menu also explicitly cleared intent.
  UE5.6 DeactivateMode removes the active flag before deferred Exit, so restoring
  solely when IsModeActive(Edit) becomes false can race document save/discard
  and actor cleanup.
- History / blast radius: checked the 2026-07-19 one-click Edit-to-Show bug,
  2026-07-21 independent PIE request state, Game View publication and persistent
  Edit buffer lifecycle entries. Audited tool menus, Window Debugging's shared
  toggle/check callbacks, mode selector/primary-tab close, registration/unload,
  PIE fitting teardown and scoped Landscape view routing.
- Touched files: Utilities/ComposableCameraMeshLayerTool.h/.cpp,
  MeshCamera/ComposableCameraMeshLayerEdMode.cpp,
  Tests/ComposableCameraMeshLayerPreviewModeTests.cpp in the editor module;
  Docs/EditorDesignDoc.md, Docs/TechDoc.md, Docs/ExecutionFlowExamples.md and this log.
- Fix: retain Show intent on Edit entry; notify the coordinator on actual Edit
  Enter/Exit. Suspend preview view routing and release PIE caches during Edit.
  The existing preview ticker restores the missing read-only mode only after
  full Edit cleanup, outside the mode-manager Exit stack. Explicit Show-off
  during Edit cancels resumption. Preview-on still closes Edit with one command.
- Regression test: ComposableCameraSystem.Editor.MeshCamera.PreviewModeResumeAfterEdit.
  Uses real registered modes and menu/selector/toolkit-close paths; covers
  checked intent, no duplicate read-only fill during Edit, the pending-Exit
  interval, repeated restoration, explicit off and one-click Show-on.
- Verification / blocker: static lifecycle/caller review and git diff --check;
  no compile or automation pass claimed. Project rules prohibit shell builds.
  Close UE, compile UE5_6Editor in Rider/VS, restart, and run the regression in
  an idle Level Editor outside PIE with Show off. Compare actual filled meshes
  through Show -> Edit -> close and repeat; verify Save vs discard, G view,
  Window Debugging toggle synchronization, Show off during Edit, and subsequent
  PIE sessions. Run existing EditPreview and PreviewLandscapeLODStability tests.
- Avoid next time: represent a visualization request independently of the
  temporary editor mode; inspect pending-deactivation lifecycle, not only active
  flags. Test real mode transitions as well as isolated geometry caches.
- Possible conflicts / limits: Show remains checked while its read-only backend
  is paused for Edit. Resumption uses saved data and the existing asynchronous
  build/publication budgets, so fill returns progressively. Runtime Layer query,
  Profile effects, materials, coverage and Edit tools remain unchanged.

## 2026-10-07 - Mesh Layer Brush/Erase repeats whole-source work while painting

- Symptom: Edit idle frame rate is acceptable after persistent fill buffering,
  but Brush/Erase frequently stalls while applying stamps to the ground.
- Trigger / repro: open Mesh Layers Edit in a dense Level, then hold and drag
  Brush or Erase across uneven Landscape/StaticMesh surfaces with many existing
  triangles, including remote stamps and overlapping Layers.
- Why / root cause: regional visualization retained remote cells, but each stamp
  still scanned all source triangles for bounds and again for regional candidates.
  Brush additionally discarded and re-resolved nearby old coverage despite only
  appending geometry. Erase still visited every source triangle before its exact
  broad phase. Curvature refinement increases this repeated work. These are
  code-path findings; no timing trace or measured speedup is claimed.
- History / blast radius: checked previous regional-cell caching, local erase
  footprint, disjoint-patch rejection, release-cache preservation and persistent
  Edit GPU-buffer entries. Audited all geometry/resolver callers, source mutation
  and undo/save paths, tile refresh and runtime preview builders. Retain exact
  projection, surface-height bands, Layer priority, source order and Shape masks.
- Touched files: MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h/.cpp (new),
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerShapes.h/.cpp; Tests/ComposableCameraMeshLayerShapeTests.cpp
  and ComposableCameraMeshLayerVisualizationTests.cpp in the editor module;
  Docs/EditorDesignDoc.md, Docs/TechDoc.md, Docs/ExecutionFlowExamples.md and this log.
- Fix: retain native per-Layer bounds in 128-triangle source blocks. Brush merges
  only appended triangles into existing cells and refreshes tail blocks. Erase
  tests candidate blocks conservatively in brush space, runs unchanged exact
  clipping in descending source order, then refreshes removal/swap-tail/fragment
  blocks. Regional resolution visits only candidate blocks covering whole dirty
  cells; block bounds replace per-stamp full vertex-bound scans. Full invalidation
  and grid growth retain complete rebuild fallback. Source replacement, undo,
  cancel, Shape changes and compaction reset the index even with identical counts.
- Regression-test names: ComposableCameraSystem.Editor.MeshCamera.BrushAppendCoverage,
  IndexedEraseCoverage and IndexedEraseEquivalence. Cover repeated append/full
  equivalence, slopes, stacked/disabled Layers, stable remote cells, grid growth,
  small local erase/lower-Layer reveal, same-count restoration, exact source-array
  equality under rotated/scaled/sheared erasers, repeated no-op cuts, retained
  Shape masks and complete source removal.
- Verification / blocker: static caller/invalidation/order review and
  git diff --check; no IDE compile or automation run yet. Project rules prohibit
  shell builds/editor tests. Close UE, compile UE5_6Editor in Rider/VS and restart
  because the native mode header changed. Run the new regressions plus
  IncrementalVisualization, EraseLocalVisualization, StrokeVisualizationRefresh,
  UnevenBrushProjection, DocumentUndoRedo, DiscardWorkingDocument and existing
  EditPreview tests. In the same dense Level, compare Brush/Erase dragging,
  Shift-erase, Layer overlap, stacked floors, boundaries, undo/redo, cancel,
  Save/Discard and Show -> Edit -> close behavior. Record Insights scopes if
  stalls remain; distinguish projection, coverage, index refresh and upload work.
- Avoid next time: local output invalidation alone does not bound input traversal.
  Test how many source triangles are visited and compare full/unindexed results.
  Preserve source order in a broad phase and invalidate native indexes for
  same-count rewrites; bounds caches are never authoritative authoring data.
- Possible conflicts / limits: the index adds editor-only retained memory and
  candidate scratch allocation. Broad block boxes can include remote triangles,
  so worst-case scattered source still approaches a full scan. Initial cache
  construction, collision sampling, exact local clipping/resolution, stroke
  snapshots and GPU tile uploads remain synchronous. No sampling/quality,
  serialized Layer data, runtime ground query or Profile behavior changes.

## 2026-10-07 - Show Mesh Layers loads slowly and static viewports delay publication

- Symptom: Show waits a long time before complete display; apparent recovery
  after moving/approaching with the camera. User first reported PIE missing,
  then clarified it eventually displays but loads too slowly and may need movement.
- Trigger / repro: enable Show in a static/non-realtime Level viewport, particularly
  while Slate throttles expensive tasks. Enter PIE with the same large documents,
  or toggle Show off/on; keep the editor/PIE camera fixed throughout preparation.
- Why / root cause: editor adoption/publication ran only through viewport EdMode
  Tick. UE5.6 UEditorEngine::Tick skips visible viewport ticks under Slate
  throttling unless bNeedsRedraw is already set. Worker completion itself did not
  invalidate a viewport, so loading could wait for camera input. Publication
  redraw also had no follow-up for deferred render updates. Independently, fixed
  caps of two uploads/256 floor queries stopped cheap work despite unused 2/4 ms
  budgets. Every editor/PIE/toggle request repeated identical coverage clipping
  and export on the serial worker. No camera-distance check exists in this loader.
  These are source findings; no measured first-show timing or pixel capture is claimed.
- History / blast radius: checked initial-hitch, progressive first-chunk, fair
  scheduling, fitted-tail completion, Game View, reverse-face, Landscape LOD,
  LevelBlock slab and Edit-to-Show resumption entries. Audited module registration/
  unload, core/viewport tick callers, both publication loops, snapshot ownership,
  cancellation, independent editor vs PIE-ending state and all async result consumers.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerPreviewEdMode.h/.cpp,
  ComposableCameraMeshLayerPreviewBuild.h/.cpp, ComposableCameraMeshLayerPIEPreview.h,
  Utilities/ComposableCameraMeshLayerTool.cpp,
  Tests/ComposableCameraMeshLayerPreviewModeTests.cpp and
  Tests/ComposableCameraMeshLayerPreviewBuildTests.cpp; Docs/DesignDoc.md,
  EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log.
- Fix: core Show ticker also advances editor results through the frame-guarded
  AdvancePreview; viewport Tick shares that guard. Publication requests redraw
  and two subsequent static draws, then stops after completion. PIE-ending gates
  only PIE work. Keep soft 2 ms publication/4 ms fitting and 64-query per-document
  slices; raise safety caps to 16 chunks and 2048 queries so spare time is useful.
  The owned worker caches exact resolved local meshes with four-entry LRU/64 MiB
  retained-buffer limits. Matching compares complete geometry and required Layer
  metadata, not counts or pointer identity. Each caller gets a copy; PIE still
  fits to its World, and world-specific fitted data never enter the cache. Native
  cache access stays on that single worker; clear only after joining on unload.
  Explicit DumpPIEPreview also reports geometry reuse and elapsed preparation/
  adoption wait, including worker queue time, to separate remaining startup stages.
- Regression-test names: ComposableCameraSystem.Editor.MeshCamera.StationaryPreviewPublication,
  PreviewPublicationBudget and PreviewGeometryCacheInvalidation; AsyncPreviewBuild
  now checks editor-to-PIE reuse. Tests cover native components/viewport invalidation
  without viewport Tick or camera movement, shared-frame guarding, all tails and
  redraw quiescence; cheap throughput vs expensive time expiry; same-count vertex,
  index, triangle ownership, color and enabled-state changes vs full reference meshes.
- Verification / blocker: static UE5.6 API/caller/lifetime review and git diff
  --check only; no IDE compile/automation pass or timed speedup claimed. Project
  rules prohibit shell builds/editor tests. Close UE, compile UE5_6Editor in
  Rider/VS and restart (native mode/build headers changed). Run the three new
  regressions plus AsyncPreviewBuild, PreviewModeResumeAfterEdit,
  EditorPreviewPublication, PIEPreviewScheduling, PIEPreviewProgressiveMeshes and
  PreviewLandscapeLODStability. Hold the view fixed with realtime off/on and G
  off/on; compare first cold Show, repeated toggles, editor -> PIE, Show enabled
  during PIE, stationary LevelBlock and distant uneven Landscape. Check complete
  coverage/depth, Show -> Edit -> close, PIE exit/reentry and off before readiness.
- Avoid next time: worker completion must have a consumer independent of a
  render/input event. Budget elapsed work separately from safety caps; verify
  cheap work can actually use its time. Share immutable geometry only after exact
  content validation, while keeping projection/collision tied to the actual World.
- Possible conflicts / limits: bounded native cache retains editor memory after
  Show off, without retaining actors/Profiles/Worlds. Cold, changed, evicted or
  oversized data still resolve on the worker, and native conversion/floor fitting
  still take time. No density, coverage, clipping, floor eligibility, material,
  Landscape LOD, serialized data, runtime Layer query or camera effects change.
  A single physics query/component registration can exceed the soft budget.

## 2026-10-07 - Show waits for complete background geometry before its first mesh

- Symptom / trigger: cold Show Mesh Layers in Editor or PIE waits many seconds
  before any fill appears, even with progressive component creation and no camera
  movement. Entering PIE while editor preparation is unfinished can also queue
  active-world work behind redundant editor work.
- Source root: C:/Users/Sulley/Documents/Unreal Projects/UE5_6/Plugins/ComposableCameraSystem.
  Verified UE5_6.uproject EngineAssociation 5.6 and installed UE_5.6 Build.version
  5.6.1. Generated/engine files are reference only.
- Root cause: TakeResult could consume only a ready whole-document future.
  Background clipping, priority resolution, export, native conversion and cached
  output copying all preceded first adoption. Moving full work off the game thread
  removed a hitch but retained long blank startup. The single worker also serialized
  unfinished editor requests before PIE requests.
- History / blast radius: reviewed initial Show hitch, static viewport redraw,
  progressive PIE chunks/tails, fair fitting/publication, editor backfaces/Game View,
  Edit-to-Show restoration, Landscape LOD, LevelBlock fitting and unload ownership.
  Audited all Build.Begin/TakeResult/Projection.Begin consumers and cancellation.
- Fix: resolve disjoint 32x32-cell tiles using the original global cell-size rule,
  source order, clipping and coverage resolver. Bounds/candidate binning precede
  the first tile; complete-document clipping does not. First try an occupied
  8x8-cell final region near the view, excluding its cells from the tile remainder.
  Capture the view origin
  for nearest-first order only, never distance culling. Before PIE's first camera
  update, use the possessed Pawn's position instead of its empty camera cache.
  This changes preview ordering only, never business Query/Update. Enqueue each final tile mesh
  on a per-job SPSC queue; editor appends unsubmitted native meshes, PIE fits/publishes
  one batch at a time with a worker-preallocated hash. A distinct terminal result
  closes the job after every queued batch and retains full triangle accounting.
  Dispose abandoned output queues on the owned worker after cancellation, keeping
  large native mesh destruction out of preview Tick; shutdown joins disposal work.
  Recheck dequeue after future readiness to avoid a completion race. Cache entries
  distinguish tiled/reference layouts, retain mesh centers and stream copies in the
  new view's order. Preserve the document's already-published flag across PIE batches
  so small startup chunks do not multiply. While PlayWorld exists, cancel pending
  editor jobs, retain displayed components and restart interrupted documents on return.
  Existing complete caches and runtime Layer queries are unchanged. FirstGeometrySec
  measures first PIE batch adoption; -1 means no geometry batch has arrived.
- Files: MeshCamera/ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerPreviewBuild.h/.cpp, ComposableCameraMeshLayerPreviewEdMode.h/.cpp,
  ComposableCameraMeshLayerPIEPreview.h/.cpp, Utilities/ComposableCameraMeshLayerTool.cpp,
  Tests/ComposableCameraMeshLayerPreviewBuildTests.cpp,
  Tests/ComposableCameraMeshLayerVisualizationTests.cpp and the four design/flow docs.
- Regression: StreamingPreviewGeometry compares the triangle multiset with complete
  resolution on slopes crossing the same-surface tolerance, overlapping paint,
  distinct storeys, negative tile seams and disabled bounds. It covers view order,
  cancellation after first tile, snapshots, partial-before-terminal results and
  editor-to-PIE cached streaming. PIEPreviewProgressiveMeshes checks a later batch
  retains the regular chunk size. Existing async/cache/native/static-preview tests
  remain on their original default complete-reference path.
- Verification: git diff --check and static UE5.6 API/consumer/ownership review.
  No compile, automation pass, pixel result or first-show timing claimed. Repository
  AGENTS.md requires Rider/Visual Studio compilation and forbids shell builds/tests.
  Close UE, compile UE5_6Editor completely in the IDE, restart, run StreamingPreviewGeometry,
  PIEPreviewProgressiveMeshes, AsyncPreviewBuild, PreviewGeometryCacheInvalidation,
  StationaryPreviewPublication and PreviewModeResumeAfterEdit. Keep cameras fixed:
  test cold/repeated Show with G and realtime off/on; enter PIE immediately during
  cold editor loading; exit/re-enter; toggle off before completion; inspect uneven
  Landscape, LevelBlock, overlapping Layers and level-streaming cleanup. Compare
  first visibility and complete coverage; DumpPIEPreview should end with Pending=0
  and matching submitted/expected counts.
- Avoid next time: asynchronous completion is not progressive delivery. A ready
  output queue must carry independently final regions before the terminal future;
  do not create provisional colors requiring later whole-document replacement.
- Limits / conflicts: bounds/binning, queued earlier documents and first-tile cost
  remain; no guaranteed millisecond timing without measuring the user's map.
  Spatial tile tails can add components; per-batch hashes repeat boundary queries
  instead of growing a document-sized hash on the game thread. The existing 2/4 ms
  budgets remain soft. No density, source topology, floor eligibility, material,
  Landscape LOD, serialized schema or business Query/Update/Clear contract change.

## 2026-10-07 - Continuous Brush/Erase still stalls on synchronous stamp work

- Symptom / trigger: Show/PIE loading is now satisfactory, but holding and moving
  Brush or Erase over dense/uneven floor coverage produces repeated editor hitches.
- Root cause: spatial bounds and persistent idle buffers removed earlier repeated
  full-source/per-render work; mouse events still synchronously finished every
  adaptive projection, exact prism cut, cell coverage update and whole affected
  tile assembly. Multiple input events could repeat that work before one frame.
  These are source-path findings, not captured timing percentages.
- History / blast radius: checked prior Brush/Erase indexing, uneven-surface seams,
  height-band coverage, local erasure, release-cache preservation, transactions,
  persistent Edit fill and Show startup fixes. Audited geometry/resolver callers,
  Enter/Exit/Tick/input, Save/Discard, tool/Layer/Shape changes and PostUndo. Runtime
  ground query, SurfaceId data, Profiles and Show/PIE construction are untouched.
- Official reference: installed read-only UE 5.6.1 LandscapeEditor/Private/
  LandscapeEdModeTools.h queues interactor positions in MouseMove, applies in Tick
  and flushes in EndTool. MeshModelingTools/Private/Sculpting/MeshSculptToolBase.cpp
  and MeshVertexSculptTool.cpp separate pending drag state, Tick stamps and regional
  render notification. Their scheduling/ROI patterns inform this implementation;
  no reference source is copied and no engine files are edited. Keep every existing
  spacing-qualified sample here rather than the sculpt tool's latest-ray overwrite.
- Fix: capture every accepted stamp's point/normal, Layer/channel, radius/segments,
  projection/floor-normal settings and temporary erase state. Advance FIFO once per
  GFrameCounter with a shared soft 4 ms budget. Reuse the exact projection builder,
  resume erasure between descending original candidates and coverage between clear/
  triangle/cell operations. Preserve exact source order, rounding, masks, normal
  filtering, 4096 cap, 1 cm curvature requirement, 35%-radius spacing and height/Layer
  competition. Render does not rebuild partially owned native data. Assemble current
  32-cell tiles incrementally; retain old fill until a complete tile replaces it.
  Full/regional cell ordering stays as before. Exact visible attribute/color equality
  skips redundant proxy/buffer replacement. Normal release finishes its queue over
  ticks before closing the one transaction; explicit Save/tool/focus/close boundaries
  flush, while Esc/Discard cancel and restore the whole checkpoint. PostUndo discards
  pending work without restoring a stale checkpoint over the undone UObject.
  Settings' native pre-edit delegate flushes before Layer/options mutation and
  before add/delete/reorder/toggle transactions. Post-change-only notification
  would otherwise move Layer indices under pending coverage or merge the new edit
  into the unfinished stroke transaction. Undo restoration bypasses this boundary.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerShapes.h/.cpp, ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp, ComposableCameraMeshLayerToolSettings.h/.cpp,
  ComposableCameraMeshLayerModeToolkit.cpp; Tests/ComposableCameraMeshLayerBudgetedStrokeTests.cpp
  (new), ComposableCameraMeshLayerVisualizationTests.cpp, ComposableCameraMeshLayerEditPreviewTests.cpp;
  Docs/EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log.
- Regression tests: BudgetedStroke (mixed custom-channel StaticMesh Brush/Erase,
  preserved options/spacing/source arrays, released completion, cancellation after
  a partial cut, explicit flush, Undo/Redo, pre-reorder completion and separate
  stroke/Layer Undo); BudgetedCoverage (independent complete resolver,
  tiny slices, slopes/overlap/stacked floors, exact erase source/Shape masks, lower-Layer reveal,
  growth regrid and disabled Layers); BudgetedEditPreview (negative coordinates,
  old fill until completion, no-op buffer reuse, linear color, empty/cancelled updates).
- Verification / blocker: source/reference review and git diff --check. No IDE
  compile, automation pass or actual Level timing trace yet: project AGENTS requires
  Rider/Visual Studio compilation and forbids shell builds/editor tests. Close UE,
  compile UE5_6Editor and restart because native headers changed. Run the three new
  tests plus StrokeVisualizationRefresh, DocumentUndoRedo, DiscardWorkingDocument,
  UnevenBrushProjection, IndexedEraseEquivalence, IndexedEraseCoverage and EditPreview
  tests. Smoke-test long fast Brush/Erase drags on Landscape/StaticMesh, Shift changes,
  release/cancel/focus/tool switch, Undo/Redo, Save/Discard and Show/Edit/PIE toggling.
- Avoid next time: do not turn an exhausted finite budget into zero (builders treat
  zero as unlimited). Preserve complete FIFO input and transaction boundaries when
  moving mouse work to Tick. A source/index/coverage operation must finish or cancel
  before another document mutation; ordinary Render cannot invalidate partial work.
- Limits / conflicts: checkpoints, index/candidate setup and explicit boundary
  flushing remain synchronous. A single query/polygon operation or completed tile
  upload can exceed the soft budget. Pending release work can trail the cursor on
  very complex geometry; it remains visible in the document status and is not dropped.
  Added native tasks/scratch are editor authoring allocations, not camera evaluation.
  Actual frame time and unchanged pixels still require target-Level IDE/editor checks.

## 2026-10-07 - Budgeted Brush/Erase develops excessive display latency

- Symptom / trigger: after the initial hitch fix, sustained Brush/Erase input has
  conspicuous delayed fill and continues playing old work after the cursor moves.
- Root cause: each exact source stamp was serialized through projection, clipping,
  coverage and complete affected-tile assembly/publication under the same 4 ms
  budget. The next stamp could not begin until every preview tile of the previous
  stamp finished. Repeated updates of the same tiles produced a display FIFO,
  reducing authoring throughput instead of only distributing frame cost. No actual
  target-Level timing trace was captured; this dependency is confirmed in source.
- History / blast radius: reviewed the immediately preceding budgeted-stroke fix,
  persistent Edit buffers, local coverage/erase indexing, uneven-surface fidelity,
  progressive Show/PIE startup and pre-Layer-edit transaction fixes. Audited the
  preview APIs, mode Tick/input/Render, release/flush/cancel, Undo/Discard and worker
  teardown. Official read-only UE5.6.1 MeshVertexSculptTool.cpp demonstrates separate
  asynchronous native computation and regional render notifications; its pending
  cursor overwrite is still unsuitable for preserving our accepted source edits.
- Fix: remove the serial Preview phase. After coverage completes, capture complete
  affected-tile cells/polygons in native owned snapshots and permit the next source
  stamp immediately. A waiting tile keeps only its latest complete display snapshot;
  every source stamp remains FIFO with unchanged options/geometry. Dispatch one
  tile worker immediately after capture; it holds only cells and enabled flags,
  assembles exact fan vertices/indices and has no World/UObject/mode access or callback.
  Prioritize waiting tiles near the latest completed edit. Tick services ready
  publication before more source work (a quarter of the same soft frame budget),
  and with remaining time afterward. Finite calls never wait for a future. Preserve
  the existing complete-tile publisher, colors/normals/offset, no-op buffers and
  full/regional cell order. An active version may finish before its latest successor
  to prevent continuous input from endlessly restarting a tile. Normal release
  closes its transaction once source finishes; independent Tick publication keeps
  progressing without holding the next press behind a display flush. Explicit boundaries flush the
  one active future and remaining native snapshots before changing/saving data.
  Cancel/regrid/ordinary full updates detach obsolete work without joining or
  allowing any later result to resurrect cancelled geometry. Render cannot replace
  the queued publication with a synchronous cache rebuild.
  A shared native atomic lifetime flag also stops detached workers between
  cells/patches; cancellation never waits for the job or leaves a UObject reference.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerEdMode.cpp,
  ComposableCameraMeshLayerEdMode.h, ComposableCameraMeshLayerEditPreview.h/.cpp,
  Tests/ComposableCameraMeshLayerEditPreviewTests.cpp and ComposableCameraMeshLayerBudgetedStrokeTests.cpp;
  Docs/EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log.
- Regression: QueuedEditPreviewSnapshots checks waiting-version coalescing, one
  active plus one latest successor, snapshot ownership while live coverage resets,
  real worker dispatch/nonblocking finite calls, exact vertex/normal/index/color
  output, cancellation and empty-tile removal. Existing BudgetedStroke retains
  mixed Brush/Erase source-array equivalence, spacing/options, cancellation,
  Undo/Redo and separate Layer transactions, and now checks source-complete release
  and a new press do not drain display work. BudgetedCoverage retains resolver
  equivalence; legacy BudgetedEditPreview still covers resumable publication.
- Verification / blocker: source/consumer/lifetime review and git diff --check.
  Compilation and editor automation require Rider/Visual Studio under project
  AGENTS.md; not run here. Close UE, compile UE5_6Editor, restart (native header
  changed), run the four tests above and smoke-test continuous/fast Brush, Erase,
  Shift transitions, release, Esc/Undo/Redo/Save/Discard and Layer reordering. Check
  Show/Edit/PIE remains intact. Inspect CCS_MeshLayers_EditTileSnapshot,
  EditTileWorker and EditTilePublication in Insights alongside StrokeTick and
  BrushProjection/EraseGeometry/CoverageUpdate to measure remaining queue latency.
- Avoid next time: asynchronous/budgeted work must improve throughput, not create
  a mandatory render barrier after every input sample. Coalesce only derived
  complete display states, never authoritative source edits. A background job
  must own its polygons and cannot refer to a mutating visualization/index table.
- Limits / conflicts: source projection/erase/coverage remain exact budgeted
  editor-thread work; an extremely complex stamp can still trail input. Snapshot
  capture and engine buffer publication remain indivisible. Waiting snapshots
  duplicate touched resolved polygons temporarily, bounded to one latest version
  per tile plus an active job. Full regrid can still duplicate the full cache.
  Actual no-hitch/low-latency behavior requires profiling the user's Level; no
  guaranteed timings or pixel comparison are claimed. No runtime query/API,
  SurfaceId schema, source sampling/spacing/priority or Show/PIE loading change.

## 2026-10-07 - Brush/Erase still trails input after asynchronous tile assembly

- Symptom / repro: sustained Brush and Erase both display substantial latency at
  approximately 150 cm radius after the preceding asynchronous-preview fix. Open
  Mesh Layers Edit on populated uneven ground, hold/drag either tool, and watch
  colored coverage lag behind input. The user reports similar delay for both.
- Why / root cause: only tile vertex/index assembly had moved off-thread. Each
  source stamp still waited for its Coverage phase, which cleared/rasterized cells
  under the same 4 ms editor budget before the next stamp could start. Dense
  overlaps therefore turned low frame work into a long FIFO source delay. A second
  scheduling cost came from dispatching one display tile per worker/frame cycle,
  including the neighboring tiles touched by an ordinary-sized stamp. These are
  confirmed control-flow bottlenecks; their time shares have not been measured.
- History / blast radius: reviewed the earlier uneven-surface/alpha fixes, source
  indexing and append/local Erase caches, BudgetedStroke/Coverage, prior tile
  snapshots, cancellation/Undo, transactions and explicit Save/Layer boundaries.
  Audited all resolver Begin callers and both stroke phases. Show/Edit/PIE lifecycle,
  persisted geometry, SurfaceId, business ground-hit queries and camera hot paths
  retain their previous implementation.
- Fix: remove Coverage from the authoritative stroke task. After a complete source
  mutation, capture only appended triangles or indexed whole-dirty-cell candidates
  plus document bounds and original planned grid size. FMeshLayerStrokeCoverage
  transfers cache ownership to a native worker and runs the unchanged resolver
  outside the editor frame budget. Adjacent append-only inputs merge in original
  order; mixed Brush/Erase retains each snapshot/operation separately, because
  resolving their union from the latest source could change same-Layer heights.
  Full rebuilds supersede obsolete waiting operations. Every source mutation still
  records grid growth, including growth followed by Erase before publication.
  An empty local snapshot removes only local fill; empty document clears all fill.
  Completed coverage batches publish progressively and do not retain a source
  transaction or block the next press. Background work owns no UObject/World/mode/
  source/index references and cancellation drops results without callbacks or waits.
  Display assembly dispatches up to four nearest tiles together; ready tile uploads
  retain the existing budget, exact attributes and per-tile atomic replacement.
- Touched files: MeshCamera/ComposableCameraMeshLayerStrokeCoverage.h/.cpp (new),
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerRendering.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp; Tests/ComposableCameraMeshLayerVisualizationTests.cpp,
  ComposableCameraMeshLayerBudgetedStrokeTests.cpp, ComposableCameraMeshLayerEditPreviewTests.cpp;
  Docs/EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log.
- Regression tests: AsyncStrokeCoverage compares ordered mixed and merged append
  operations with the original synchronous resolver, including slopes, same-Layer
  height differences, stacked/disabled Layers, local snapshot counts, source/index
  replacement, empty regional/whole source, cancellation and transient growth.
  QueuedEditPreviewBatch checks four tiles start together and retain exact geometry,
  color, normals and indices. BudgetedStroke now checks finite source work ends its
  transaction while background coverage remains, the next press retains that work,
  and explicit boundaries drain both coverage and fill; existing source/Undo checks
  remain. QueuedEditPreviewSnapshots retains successor/coalescing/cancel coverage.
- Verification / blocker: consumer/lifetime/operation-order review and static diff
  checks only. Project AGENTS.md requires Rider/Visual Studio compilation and
  editor-side automation; compilation, tests and measured latency were not run.
  Close UE, compile UE5_6Editor and fully restart (native headers/new source files).
  Run tests above plus BudgetedCoverage, UnevenBrushProjection, IndexedEraseCoverage,
  IndexedEraseEquivalence, StrokeVisualizationRefresh, DocumentUndoRedo and
  DiscardWorkingDocument. Smoke-test continuous 150 cm Brush/Erase, Shift changes,
  rapid alternation, release/new press, Esc/Undo/Redo/Save/Discard/Layer reorder,
  and Show/Edit/PIE. Insights scopes StrokeCoverageSnapshot/StrokeCoverageWorker,
  StrokeTick, BrushProjection, EraseGeometry, EditTileWorker and EditTilePublication
  (all CCS_MeshLayers_ prefix) distinguish source capture/work/publication.
- Avoid next time: moving mesh assembly off-thread does not remove upstream
  coverage serialization. Keep exact source operations independent of derived
  display jobs, preserve ordered mixed edits, and batch neighboring render jobs
  without increasing main-thread work budgets or lowering fidelity.
- Limits / conflicts: physics projection and exact source Erase remain editor-thread
  work. Source/tile capture, checkpoints, individual queries/clips and GPU uploads
  remain indivisible; explicit boundaries may flush a backlog. Native snapshots
  add temporary memory proportional to outstanding ordered regional operations,
  with adjacent Brush merging and full rebuild supersession. The transferred
  coverage cache is not cloned per stamp. This removes the identified wait barriers,
  but no zero-hitch/zero-latency or pixel/timing result is claimed before IDE testing.

## 2026-10-07 - Opening Mesh Layers Edit, Discard and Undo stall on full derived rebuilds

- Symptom / repro: after continuous Brush/Erase became responsive, opening Edit,
  pressing Discard and Ctrl+Z still freeze for too long on a populated Mesh Layers
  document. Open Edit, modify a saved document, Discard or Undo/Redo; first Render
  rebuilt the entire index/coverage and synchronously assembled/uploaded every tile.
- History / blast radius: reviewed preceding Edit persistent-buffer, Show/Edit
  restoration, budgeted-stroke, asynchronous coverage and tile-publication fixes.
  Audited Enter/Exit/Tick/Render, invalidation, Shape completion/editing, source
  stroke, pre-edit boundaries, Save/Discard/PostUndo and every preview API consumer.
  Show/PIE and runtime business ground queries/data serialization are untouched.
- Root cause: only interactive source updates used asynchronous derived work.
  RefreshDocumentState and initial load still led to full synchronous Render work.
  Ctrl+Z called CancelInteraction, which flushed display work before Undo immediately
  discarded it. Ready canceled futures/cache arrays also risked large frees on
  the editor thread. This shares the same expensive derived stages across three triggers.
- Fix: new FMeshLayerDocumentBuild snapshots original triangle arrays and native
  GUID/enabled metadata. Worker builds the broad phase, exact complete coverage and
  prepared 32-cell tile meshes. Tick checks revision and consumes only ready results;
  QueuePreparedUpdate moves geometry directly into soft-budget publication, including
  empty tiles for stale/empty source. Render does no full index/cache build/upload.
  Source edits/restoration/exit cancel old generations; no callbacks or live UObject
  references enter workers. Retire old cache and canceled full/coverage/tile native
  state off-thread. PrepareUndo flushes accepted source only, closes its transaction
  and skips obsolete coverage/mesh computation. Preserve all source, sampling,
  priority, color, height, topology, Save and transaction semantics. Small Shape
  draft fills remain visible while the full document rebuild runs.
- Files: MeshCamera/ComposableCameraMeshLayerDocumentBuild.h/.cpp (new),
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerEditPreview.h/.cpp,
  ComposableCameraMeshLayerStrokeCoverage.cpp; Tests/ComposableCameraMeshLayerVisualizationTests.cpp,
  ComposableCameraMeshLayerEditPreviewTests.cpp, ComposableCameraMeshLayerBudgetedStrokeTests.cpp;
  EditorDesignDoc.md, TechDoc.md and ExecutionFlowExamples.md.
- Regression tests: AsyncDocumentPreviewBuild compares exact original full coverage
  for slopes, same-Layer height competition, Layer priority, stacked and disabled
  surfaces; snapshots survive live source replacement, stale revisions/cancel and
  empty documents. RestoredDocumentPreview checks no initial/waiting Render build,
  stationary progress, exact vertex/tangent/color/UV/fan component output, Discard
  while a job is pending, Undo/Redo generation replacement, empty stale-tile removal
  and new stroke cancellation. BudgetedStroke checks source-only Undo preparation
  retains all accepted samples and exact Undo/Redo source arrays.
- Verification: static whitespace and consumer/lifetime/order review only.
  Project AGENTS.md requires Rider/Visual Studio compilation and editor-side tests;
  no compilation, automation or measured timing was run here. Close UE, build
  UE5_6Editor in the IDE and restart (native headers/new source files). Run the three
  tests plus AsyncStrokeCoverage, QueuedEditPreviewSnapshots/Batch,
  EditPreviewPersistentBuffers/Invalidation, DocumentUndoRedo and DiscardWorkingDocument.
  In a dense Level test opening Edit, stationary load, repeated Undo/Redo, Discard,
  empty restoration, cancellation during build, Shape drafts and immediate Brush,
  plus Show -> Edit -> close and PIE. Inspect CCS_MeshLayers_EditDocumentSnapshot,
  EditDocumentWorker, EditDocumentTileWorker and EditTilePublication scopes.
- Avoid next time: audit initial/full restoration paths as well as incremental
  edits. Do not flush derived results immediately before replacing their source.
  Native cancellation must also avoid bulk destruction on the interactive thread.
- Limits / conflicts: snapshots/checkpoint copies and Unreal transaction serialization
  remain synchronous, as does each engine component upload. Ctrl+Z during a source
  backlog must still finish accepted scene queries/cuts for identical Undo semantics.
  Full rebuilds hold temporary native source/coverage/mesh memory; canceled work
  retires asynchronously and cannot publish. Source interaction before its index
  arrives retains the existing synchronous index fallback. No zero-stall or measured
  responsiveness claim is made before IDE verification. Runtime/Show/PIE paths unchanged.

## 2026-10-07 - Edit opening still waits for whole-document mesh computation

- Symptom / repro: after moving full rebuilds off the editor thread, the user
  reports a long wait before Mesh Layers appear when opening Edit. Open a populated
  multi-Layer document and keep the camera still. The screenshot shows incomplete
  colors during loading; progressive display is expected without initial stalls.
- History / blast radius: reviewed the preceding opening/Discard/Undo async fix,
  earlier Show streaming-first-region delivery and Brush coverage/tile-worker fixes.
  Audited document worker completion, shared streaming resolver, Edit component
  publication, Tick/Render, Shape completion, source/Undo/Discard/focus/tool/save
  boundaries and all consumers of the changed native APIs. Saved/runtime data,
  business queries, Show/PIE implementation and projection quality remain unchanged.
- Root cause: the previous document worker ran the entire coverage resolver and
  assembled every tile before its future exposed any output. Tick's publication
  budget only applied after that full wait. Background computation avoided editor
  freezes but did not deliver the first visible result promptly.
- Fix: convert only native GUID-to-Layer-index metadata on the worker and reuse
  BuildRuntimeVisualizationTiles. Captured local view origin prioritizes nearby
  regions. Enqueue exact meshes as each region resolves, starting with the existing
  small final 8-by-8 region. Keep one tile's scratch to combine first region and
  disjoint remainder before replacing its complete GPU tile. Tick consumes up to
  four ready regions under a soft 1 ms limit without waiting for the final future;
  normal publication retains its existing soft budget. An open prepared stream
  survives idle frames; only terminal completion removes unseen old tiles.
  The complete authoring cache aggregates each disjoint cell once and remaps grid
  indices; its index/cache arrive after all ready geometry is consumed. No second
  all-document assembly blocks first display. Build the authoring index and
  dispose of the old cache after region delivery, moving the original arrays back
  into the source snapshot for index construction. Cancel/revision rejection still
  detach native state for worker-side cleanup. Unchanged focus/tool boundaries
  preserve the stream; source interaction and cancellation detach both parts.
  Save compaction also detaches snapshots because counts can change without a
  new revision. No scene traces, UObject accesses or live mode pointers enter workers.
- Files: MeshCamera/ComposableCameraMeshLayerDocumentBuild.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp and ComposableCameraMeshLayerEdMode.h/.cpp;
  Tests/ComposableCameraMeshLayerVisualizationTests.cpp and ComposableCameraMeshLayerEditPreviewTests.cpp;
  EditorDesignDoc.md, TechDoc.md and ExecutionFlowExamples.md.
- Regression tests: ProgressiveEditPreview checks a small nearby final region
  becomes visible before terminal consumption, idle open streams retain it,
  remainder expansion keeps that region, exact oriented fan triangles/render
  attributes match the original full publisher, and completed empty source removes
  every old tile. AsyncDocumentPreviewBuild now drains ready regions before its
  terminal result and still compares slopes, priorities, heights, disabled bounds,
  ownership, stale revisions, cancellation and empty source. RestoredDocumentPreview
  uses real progressive publication, checks exact triangle/attribute multisets
  (cell order can follow region scheduling), focus retention, immediate stroke
  cancellation, Save compaction, Discard/Undo/Redo and empty restoration.
- Verification / blocker: consumer/lifetime/order review and static whitespace
  checks only. Project AGENTS.md requires IDE compilation and editor-side automation;
  no build, tests, first-pixel time or total loading time was measured here. Close
  UE, build UE5_6Editor in Rider/VS and restart (native signatures changed). Run
  tests above plus BudgetedStroke, AsyncStrokeCoverage, QueuedEditPreviewSnapshots/Batch,
  EditPreviewPersistentBuffers/Invalidation, DocumentUndoRedo and DiscardWorkingDocument.
  Smoke-test dense Edit opening with a stationary view, early first fill, final
  colors/holes, focus/tool changes mid-load, immediate Brush/Erase, cancel,
  repeated Undo/Redo, Discard, Save during load and Show/Edit/PIE transitions.
  Existing EditDocumentSnapshot/Worker, StreamingCoverage, EditDocumentTileWorker
  and EditTilePublication scopes separate preparation, first output and publication.
- Avoid next time: an asynchronous final future is not progressive delivery.
  Publish complete local results before global completion, preserve stream state
  across empty polling frames, and combine disjoint portions before replacing a
  common GPU tile. Do not validate snapshots solely by revision when arrays can
  be rewritten without changing it.
- Limits / conflicts: native bounds/binning precede first output, and one
  heavily overlapping final region can still take time. Checkpoint/source copies,
  transaction serialization and individual component uploads remain indivisible.
  Region scheduling may reorder cells/vertices, while exact geometry and rendering
  attributes remain unchanged. Native source, full coverage and queued geometry
  require temporary memory. Actual first-display/total timing and pixels still
  require IDE testing; no zero-delay claim is made.

## 2026-10-07 - Undo and Discard restore source quickly but leave stale Edit fill for seconds

- Symptom / repro: after the main-thread stall fixes, edit populated Mesh Layers,
  use Ctrl+Z or Discard and keep the view still. Source is restored promptly, but
  visible fill remains unchanged for roughly ten-plus seconds before catching up.
- History / blast radius: reviewed the opening/Discard/Undo native-worker fix,
  progressive first-region follow-up, continuous Brush/Erase source/coverage/tile
  pipeline, native cancellation, persistent buffers and Show/Edit lifecycle bugs.
  Audited source transaction completion, Settings revision restoration, PostUndo,
  Save compaction, focus/tool changes, empty documents, component/queue lifetime
  and every consumer of document/prepared/native buffer APIs. Runtime queries,
  floor ownership, projection, saved data and Show/PIE paths are unchanged.
- Root cause: moving full resolution off-thread preserves input responsiveness,
  but does not avoid recomputing an already displayed historical document. Mesh
  replacement still depends on expensive coverage work, and obsolete empty tiles
  are only removed at full completion. Nearby startup priority may also select
  unchanged tiles, giving no visible feedback for the actual undo operation.
- Fix: components retain immutable shared native vertices/indices/bounds.
  Remember complete displays by DocumentRevision with tile/row keys, exact linear
  color and cell size; snapshots share unchanged buffers without full array copies.
  Undo/Redo/Discard/cancel queue only changed tiles from a matching remembered
  revision, clearing missing rows/empty regions during budgeted publication and
  retaining remote buffers/proxies. Full index/coverage reconstruction still runs
  on a native worker, with preview assembly/publication disabled on a history hit;
  it cannot overwrite complete restored tiles with startup fragments or repeat a
  whole upload at completion. No-op focus boundaries retain pending restoration;
  source edits cancel it. Save compaction invalidates the index job but preserves
  unchanged historical display publication. Unknown/evicted versions use the normal
  progressive fallback. Source-only Undo preparation and PostUndo mark provenance
  invalid before clearing interactions, preventing the old fill from being mislabeled
  with already restored Settings. Explicit source-complete stroke boundaries record
  only after closing the transaction; partial/stale display is never remembered.
- Memory / lifetime: at most 32 snapshots, soft 128 MiB unique historical buffers
  excluding currently live buffers. Saved checkpoint/current revision are protected,
  even if their irreducible memory alone exceeds the limit. Evicted history and
  replaced native buffers retire off-thread; they contain no UObject or render
  resource references. Level/Actor reset clears historical identities. Ordinary
  unchanged frames do not capture snapshots or allocate; metadata capture happens
  at completed document mutations/publication. Component/proxy uploads remain on
  the editor thread and under the existing soft publication budget.
- Reference: read-only UE5.6 MeshModelingTools/Private/MeshVertexSculptTool.cpp,
  EndChange, OnDynamicMeshComponentChanged and OnTick use retained mesh changes
  plus regional rendering updates. Kept the plugin's existing UObject source Undo
  format and nonwaiting worker rules, using only the regional-display principle.
- Files: MeshCamera/ComposableCameraMeshLayerEditPreview.h/.cpp,
  ComposableCameraMeshLayerEdMode.h/.cpp, ComposableCameraMeshLayerDocumentBuild.h/.cpp;
  Tests/ComposableCameraMeshLayerEditPreviewTests.cpp and
  ComposableCameraMeshLayerVisualizationTests.cpp; EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md.
- Regression: RevisionEditPreviewHistory checks direct original buffer identity,
  exact fan geometry/normals/UVs/colors, changed-tile-only restoration, untouched
  remote revisions, new/deleted Layer rows, empty display, eviction/pinned Save,
  unknown revisions, cancellation and reset. ImmediateRestorationDisplay uses real
  engine Undo/Redo and Discard, checks visible changes before scheduling any cache
  rebuild, repeated restoration during native work, unchanged remote buffers,
  background completion without republishing, and no stale provenance capture.
  AsyncDocumentPreviewBuild checks cache-only reconstruction emits no preview
  tiles while retaining the exact complete cache/index. EditPreviewInvalidation
  explicitly verifies the unremembered-source fallback.
- Verification / blocker: static whitespace, signature/consumer, lifetime and
  transaction/order review only. Project AGENTS.md permits compilation/tests only
  through Rider/Visual Studio/editor. No compilation, automation, timing or pixel
  measurement was run. Close UE, build UE5_6Editor in the IDE and restart (native
  headers and component storage changed). Run the named tests plus RestoredDocumentPreview,
  ProgressiveEditPreview, BudgetedStroke, AsyncStrokeCoverage, QueuedEditPreviewBatch,
  EditPreviewPersistentBuffers/RegionalUpdates and DocumentUndoRedo/DiscardWorkingDocument.
  Smoke-test radius-150 Brush/Erase -> immediate Undo/Redo/Discard, removal into
  empty source, repeated Undo while background work is pending, focus changes,
  Save during restoration, palette/order changes and Show/Edit/PIE transitions.
  EditRememberRevision, EditRestoreRevision, EditTilePublication and
  EditDocumentWorker trace scopes distinguish display restoration from cache work.
- Avoid next time: source restoration and display restoration have separate
  latency requirements. Reuse complete historical render data and update changed
  regions before rebuilding derived coverage. Never trust the live Settings
  revision as provenance for a mesh that has not finished displaying that source.
- Limits / conflicts: never-rendered/evicted revisions still require progressive
  rebuilding. Background coverage remains potentially expensive but no longer gates
  remembered visible changes. Native history adds bounded shared-buffer metadata/
  retained buffers; source copies, Unreal transaction serialization and individual
  uploads remain indivisible. GPU upload time/FPS and actual restoration latency
  need IDE/editor validation; no zero-delay guarantee is made.

## 2026-10-07 - Discard followed immediately by Brush loses responsive Edit fill

- Symptom / repro: open populated Mesh Layers Edit, Brush/Erase, Discard, then
  immediately hold Brush again. New source is accepted, but the fill waits for
  seconds before changing. Also possible after Undo/Redo or stroke cancellation,
  including while restored display tiles have not all been published.
- History / blast radius: reviewed the preceding display-history fix, progressive
  document opening, continuous Brush/Erase pipeline, native cancellation, source
  provenance, source-only Undo, Save compaction, persistent regional buffers and
  Show/Edit/PIE routing. Audited every RememberRevision/QueueRestoreRevision,
  cached visualization/index reader and queued tile consumer. No runtime query,
  placement algorithm, Layer structure/channel, source serialization or Show/PIE
  behavior changed.
- Root cause: the previous optimization restored historical render buffers only.
  RefreshDocumentState left bVisualizationDirty set and rebuilt editable coverage
  on a whole-document worker. That worker moved away the mode's old cache.
  BeginStroke canceled it and the queued historical display; the next stamp saw
  an invalid/empty editing cache and captured every source triangle for full
  clipping. The added tests covered restore -> display and worker completion, but
  missed restore -> immediate real source edit. A visible historical mesh is not
  a valid editable base by itself.
- Fix / ownership: completed matching revisions retain a native immutable
  FEditPreviewCheckpoint containing the exact coverage grid/polygons and broad
  phase together with shared display buffers. Move coverage into the checkpoint
  without a main-thread polygon copy; copy its small 128-triangle block index.
  Reset moved-from bounds explicitly. A complete restore installs that editable
  base/index immediately and does not schedule document reconstruction. The first
  queued stroke makes a linear owned coverage copy on its native worker, then
  uses existing append/regional clipping. Later queued operations reuse the
  returned mutable result. History never references mutable source or UObjects.
  Legacy explicit synchronous/test calls retain synchronous boundary semantics.
- Fix / publication: BeginStroke keeps pending restored tiles when the restored
  editable base exists. A regional update supersedes only its touched unpublished
  restore tiles; distant restores and removed rows remain queued. Stroke tile
  workers may start before the remaining restoration publishes, and their ready
  output publishes ahead of historical tiles. Full/regridded results still replace
  the complete generation. Undo/Discard/teardown detach obsolete workers/queues.
- Reference: read-only installed UE5.6 MeshModelingTools/Private/
  MeshVertexSculptTool.cpp, OnBeginStroke, WaitForPendingUndoRedo, EndChange and
  OnDynamicMeshComponentChanged require editable state consistency and update the
  affected triangle region. LandscapeEditor/Private/LandscapeEdModeTools.h,
  TLandscapeEditCache::SetCachedData updates region cache and real data together.
  Applied those consistency/region principles while keeping this plugin's
  existing transactions, exact resolver and nonwaiting finite interaction.
- Memory / cost: retain at most 32 history versions, soft 128 MiB of noncurrent
  coverage/index plus unique historical buffers excluding live buffers; saved and
  current versions remain protected. Account for nested native polygon/index
  allocations. Large releases happen off-thread. The first edit of an immutable
  version still performs an O(cells + patches + vertices) native copy, with no
  full-document projection/clipping; subsequent pending stamps reuse that cache.
  Stable frames do not copy or create checkpoints. Never-rendered/evicted versions
  retain the existing progressive rebuild fallback; indivisible source/index
  snapshots and engine component uploads still need editor timing validation.
- Files: MeshCamera/ComposableCameraMeshLayerEdMode.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp,
  ComposableCameraMeshLayerStrokeCoverage.h/.cpp,
  ComposableCameraMeshLayerAuthoringIndex.h/.cpp;
  Tests/ComposableCameraMeshLayerEditPreviewTests.cpp and
  ComposableCameraMeshLayerShapeTests.cpp; EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md.
- Regression: RestoredPreviewImmediateStroke uses a real custom-channel
  StaticMesh floor, native snapshots, Discard -> Brush/Erase, Undo -> Erase and
  Redo -> Brush without waiting for restoration or scheduling a document worker.
  Checks that the first Brush captures only appended triangles, source completion
  stays independent, finite Tick progression completes, saved native state remains
  immutable and final near/distant tile geometry/colors/normals/priority match the
  complete resolver. Also compacts an unused saved source vertex, then edits
  immediately using restored coverage and refreshed broad-phase counts.
  RevisionEditPreviewHistory now exercises a new local update
  while both local and distant restore tiles are still queued, including worker
  dispatch before historical publication and exact final remote Layer rows.
  ImmediateRestorationDisplay now expects an immediately usable index/cache;
  StrokeVisualizationRefresh checks cell identity through immutable checkpoint
  ownership too.
- Verification / blocker: static source/consumer/lifetime/transaction review and
  whitespace checks only. Per project AGENTS.md, no shell compilation or editor
  test launch. Close UE, compile UE5_6Editor in Rider/VS, restart and run
  RestoredPreviewImmediateStroke, RevisionEditPreviewHistory,
  ImmediateRestorationDisplay, RestoredDocumentPreview, BudgetedStroke,
  AsyncStrokeCoverage, StrokeVisualizationRefresh, DocumentUndoRedo and
  DiscardWorkingDocument. Manually repeat radius-150 Brush -> Discard -> immediate
  Brush/Erase, Undo/Redo -> immediate stroke, quick repeated presses, Save
  compaction and Show/Edit/PIE transitions with the camera stationary.
- Avoid next time: every fast display restoration must restore a valid editable
  base or explicitly manage its handoff. Test restoration followed by a mutation,
  not just restoration in isolation. Never cancel unrelated restored tiles when
  accepting a local edit. Source revision, editable cache and display provenance
  have distinct ownership and must become consistent at the interaction boundary.
- Conflicts / limits: checkpoint index counts can become stale after Save's
  geometry-preserving compaction; existing IsCurrent rebuilding precedes the next
  source edit. Unknown or evicted history keeps the original fallback. No public
  Blueprint/runtime API or saved-data migration; native headers require a restart.

## 2026-10-07 - Audit: Edit publication redraws only the first viewport in a frame

- Status: production fix applied on 2026-10-07; IDE compile/test pending.
- Symptom: completed Edit Mesh fills can remain stale in other stationary,
  non-realtime Level viewports until unrelated input triggers their redraw.
- Trigger / repro: open two visible Level viewports on the same editor World,
  disable Realtime, enter Edit and let initial loading or a released Brush/Erase
  finish without moving either camera. Observe the view served second by mode Tick.
- Why / root cause: EdMode::Tick guards both document and stroke work with
  GFrameCounter, but the calls to ViewportClient->Invalidate(false, false) are
  inside those guards. Only the first caller is invalidated. Subsequent callers
  skip work and redraw together. Component publication does not invalidate other
  viewport clients. The Show mode's separate all-viewports redraw is suspended in
  Edit, so its fix does not cover this path. UE5.6 FSceneViewport::InvalidateDisplay
  routes only to that viewport client's RedrawRequested/bNeedsRedraw.
- History / blast radius: checked StationaryPreviewPublication, progressive Edit
  loading, persistent buffers and revision-history fixes. Audited Edit Tick,
  AdvanceDocumentPreview, AdvancePainting, component publication and Render,
  Show's core ticker and installed UE5.6 viewport tick/redraw scheduling.
- Touched files: Tests/ComposableCameraMeshLayerEditPreviewTests.cpp and BugLog.md.
  Defect locations: MeshCamera/ComposableCameraMeshLayerEdMode.cpp::Tick and
  ComposableCameraMeshLayerEditPreview.cpp::AdvanceQueuedUpdates.
- How fixed: Edit Tick keeps one computation budget and requests all-Level-viewport
  redraw during progress plus two tail frames. Stable frames stop redrawing.
  Implementation: MeshCamera/ComposableCameraMeshLayerEdMode.h/.cpp.
- Regression-test name: ComposableCameraSystem.Editor.MeshCamera.EditPreviewInvalidation
  now queues real Edit geometry, invokes two real viewport clients in one frame,
  and expects both bNeedsRedraw flags. Open two visible Level viewports for this
  assertion; otherwise it emits a warning. Restores flags and package dirty state.
- Verification / blocker: project AGENTS.md permits compilation/tests only in
  Rider/Visual Studio and the editor. Compile the test additions in the IDE and
  run with split viewports; no pixel-level verification or timing claimed here.
- Avoid next time: frame guards govern computation, not the set of observers
  requiring notification. Test multiple static views, not only one direct publisher.
- Possible conflicts: redraw must stay scoped to affected editor Worlds and stop
  on stable frames. Repeating source processing per viewport would regress budgets.

## 2026-10-07 - Audit: Show retains stale geometry after a live storage document changes

- Status: production fix applied on 2026-10-07; IDE compile/test pending.
- Symptom: Show can keep an empty or obsolete Mesh, colors and enabled-Layer state
  after source replacement or storage-actor Undo. Toggling Show off/on refreshes it.
- Trigger / repro: enable Show for a loaded document, wait for completion, then
  replace its source through SetAuthoringData while retaining the same actor,
  or Undo an existing storage-actor change while Show stays active. The renderer
  keeps its old components although RuntimeData and query acceleration change.
- Why / root cause: PreviewEdMode::AdvancePreview starts Build only for a new
  cache or bRestartAfterPIE. Its cache stores no data revision or snapshot identity.
  The PIE coordinator similarly rebuilds only for initialization, World changes
  or stale preview actors. Storage SetAuthoringData/PostEditUndo update query
  resources without notifying either visual cache. Exact snapshot equality inside
  FPreviewGeometryBuild cannot help because Begin is never called again.
- History / blast radius: reviewed warm-cache snapshot matching, Show resume after
  Edit and stationary publication. Audited storage mutation/Undo, both Show cache
  owners, worker snapshots and streamed actor removal. Normal Edit->Show resets
  the preview mode and is not the failing route described here.
- Touched files: Tests/ComposableCameraMeshLayerPreviewModeTests.cpp and BugLog.md.
  Defect locations: MeshCamera/ComposableCameraMeshLayerPreviewEdMode.cpp,
  Utilities/ComposableCameraMeshLayerTool.cpp and runtime MeshCamera/
  ComposableCameraMeshSurfaceStorageActor.cpp.
- How fixed: storage source rebuild and both Undo overloads advance a transient
  EditorDataRevision. Editor Show and PIE compare this identity, cancel stale jobs
  and replace old fill. Files: StorageActor.h/.cpp, PreviewEdMode.h/.cpp and Tool.cpp.
  SavedPreview additionally checks same-count cache invalidation.
- Regression-test name: ComposableCameraSystem.Editor.MeshCamera.StationaryPreviewPublication
  now replaces source on its existing transient storage actor without toggling
  Show or moving the camera. Samples actual submitted geometry at the new and
  old locations, expecting new coverage and removal of obsolete fill.
- Verification / blocker: IDE/editor execution required by AGENTS.md. The new
  behavioral assertion covers editor Show; PIE source-change/Undo integration
  still needs an editor-side fixture and manual validation. No run claimed.
- Avoid next time: actor lifetime, document content and worker generations are
  separate identities. Warm-cache tests must change source while the owner lives.
- Possible conflicts: avoid whole-array comparisons every Tick. Save/Undo,
  streamed Level lifetimes, progressive publication and cache reuse must remain
  consistent; changing visualization must not mutate runtime query geometry.

## 2026-10-07 - Audit: rapid second Brush press bypasses the stroke Tick budget

- Status: production fix applied on 2026-10-07; real-Level latency and IDE tests pending.
- Symptom: fast release/press sequences can freeze before the next Brush starts,
  despite the ordinary asynchronous 4 ms stroke progression.
- Trigger / repro: on dense or curved floor, release a Brush while accepted
  stamps still await Tick, then press again immediately. More queued stamps or
  expensive collision/coverage increases the synchronous work in that second press.
- Why / root cause: BeginStroke calls FinishStroke() when bPainting and
  bStrokeReleased are both true. FinishStroke calls AdvancePainting(MAX_int32,
  0.0) for pending source work. Zero disables the time budget and requests full
  coverage/publication drains; Future::Consume can wait. This projects accepted
  stamps and can resolve coverage/upload tiles inside the next input callback.
- History / blast radius: reviewed BudgetedStroke, source/coverage separation,
  queued tile work and immediate restored strokes. Existing repeat-press coverage
  starts the next stroke only after previous source completion, missing this state.
  Audited release, BeginStroke, FinishStroke, explicit Save/focus/tool boundaries,
  transaction ownership, AdvanceStrokeCoverage and tile publication.
- Touched files: Tests/ComposableCameraMeshLayerBudgetedStrokeTests.cpp and BugLog.md.
  Defect locations: MeshCamera/ComposableCameraMeshLayerEdMode.cpp::BeginStroke/
  FinishStroke, ComposableCameraMeshLayerStrokeCoverage.cpp::Advance and
  ComposableCameraMeshLayerEditPreview.cpp::AdvanceQueuedUpdates.
- How fixed: a rapid next press creates a deferred stroke with captured spacing/
  options/release state. Tick closes the previous source transaction, then starts
  the next FIFO stroke. Explicit boundaries flush; cancel removes deferred input.
  EdMode.h/.cpp implement ownership. BudgetedStroke now checks exact FIFO source
  and separate Undo steps as well as the nonprojecting second callback.
- Regression-test name: ComposableCameraSystem.Editor.MeshCamera.BudgetedStroke
  now queues two real custom-channel Brush samples, releases without an intervening
  Tick, presses again and checks that input has not synchronously projected them.
  Cleanup cancels the active stroke/transaction. This proves the input-boundary
  contract, not a hardware-dependent frame-time threshold.
- Verification / blocker: compile/run in IDE/editor per AGENTS.md. Measure the
  second press on the user's dense Level with Unreal Insights to quantify latency.
- Avoid next time: exercise input while source is pending, not only while derived
  display is pending. Unlimited flushes must not be reachable from normal presses.
- Possible conflicts: silently dropping old stamps or merging two Undo steps
  would break authoring semantics. A queued/deferred new stroke needs explicit
  ownership; Save/focus/tool transitions must still preserve completed input.

## 2026-10-07 - Audit: pending Edit workers are not drained before editor-module unload

- Status: production fix applied on 2026-10-07; external unload verification pending.
- Symptom: module unload/reload with pending Edit work can leave background tasks
  executing lambda/function/destructor code from an unloaded editor DLL.
- Trigger / repro: open a large Edit document or queue expensive Brush/Shape work,
  then unload/reload ComposableCameraSystemEditor while worker or native retirement
  tasks are pending. Normal mode close alone keeps the DLL loaded and is not this case.
- Why / root cause: DocumentBuild, StrokeCoverage, Shape creation and tile work use
  the shared EAsyncExecution::ThreadPool, including fire-and-forget retirement
  lambdas. Cancellation sets atomic flags and detaches futures; it does not join
  those tasks. MeshLayerTool::Unregister drains only PreviewBuild's separate owned
  pool. Cancellation protects document publication, not executable-code lifetime.
- History / blast radius: reviewed prior Show shutdown and render-extension
  lifetime fixes. Audited all Edit Async callsites, mode Exit/destruction,
  MeshLayerTool::Unregister, editor ShutdownModule and Show's owned pool joining.
- Touched files: BugLog.md only. Defect locations: MeshCamera/
  ComposableCameraMeshLayerDocumentBuild.cpp, ComposableCameraMeshLayerStrokeCoverage.cpp,
  ComposableCameraMeshLayerEditPreview.cpp, ComposableCameraMeshLayerEdMode.cpp,
  Utilities/ComposableCameraMeshLayerTool.cpp and ComposableCameraSystemEditorModule.cpp.
- How fixed: EditWork.h/.cpp own a two-thread pool used by document, coverage,
  Shape, tile and native retirement tasks. Tool Unregister stops mode producers,
  joins this pool and flushes render commands before DLL unload. Normal cancellation
  still detaches without waiting. Future readiness alone is not the unload gate.
- Regression-test name: proposed MeshLayerEditorUnloadWithPendingEditJobs.
- Concrete test blocker: a test implemented inside this same DLL cannot safely
  remain executing to assert its own unload. It requires a host-owned harness
  outside the module. IDE-side verification: unload/reload under the debugger
  with queued Edit work; confirm every plugin task has returned before unload.
  No shell editor launch, build, unload or destructive test was attempted.
- Avoid next time: asynchronous work needs both publication cancellation and
  module lifetime ownership, including delayed native-array destruction.
- Possible conflicts: waiting on every mode exit would regress responsiveness;
  joining belongs at DLL teardown. Detached cleanup tasks must join too, not just
  futures that report a computed result before callable destruction.

## 2026-10-07 - Audit notes: remaining Mesh loading and live-edit performance limits

- Historical audit baseline. The latency update below implements cached opening,
  fused publication, live Shape fill and differentiated metadata. Linear source/
  transaction copies, indivisible queries/uploads and Edit-vs-Show LOD policy remain
  costs requiring actual Level profiling. Earlier bullets describe pre-fix paths.
- Opening copies source into Settings and SavedDocument, then copies native
  geometry again for DocumentBuild. First fill still waits for GUID mapping,
  full-document bounds and candidate binning before tile clipping begins.
- Starting Brush before the opening document completes cancels its progressive
  loader, rebuilds the authoring index synchronously and requests full stroke
  coverage. StrokeCoverage publishes only after its entire worker batch returns.
  Initial-load responsiveness and restored-complete-checkpoint responsiveness
  therefore have different guarantees.
- Shape control drags update only outlines. Details Interactive events deliberately
  skip mutation. Release/final Details commit still calls synchronous
  BuildProjectedShape -> Advance(MAX_int32), unlike budgeted new-Shape creation.
  This is documented existing behavior; filled-surface drag preview is absent.
- A Layer Name/DebugColor/Profile edit calls NotifyLayerDataChanged, whole-source
  RemoveOrphanedTriangles and full cache invalidation, even when geometry/priority
  did not change. Opening/stroke source copies, transaction serialization, queued
  tile snapshots, checkpoint memory accounting and individual component uploads
  can all exceed the soft budget before its next check.
- Edit explicitly disables Show's Landscape LOD view extension and never registers
  its persistent fill actor there. Show's accepted distant uneven-ground policy
  therefore does not carry into Edit. This proves a policy difference, not missing
  pixels: editor GeomMaterial's depth policy means target-Level visual inspection
  must establish any actual LOD-dependent loss.
- Tests/verification: existing ShapeEditingAndErase and RestoredDocumentPreview
  validate committed geometry and cancellation, not live filled pixels or latency.
  Manual IDE/editor matrix: cold open -> immediate Brush; continuous drag -> quick
  release/press; Shape control and numeric-slider edits; color-only Layer edit;
  static split viewports; Undo/Discard while Show stays active; identical near/far
  uneven-ground views after publication finishes. Record source, coverage, mesh
  assembly and publication timings separately. No timing/pixel result claimed.
- History reviewed: 2026-10-04 asynchronous Shape creation; 2026-10-06 LOD policy;
  2026-10-07 progressive loading, budgeted strokes and restored editable checkpoints.
  Preserve exact projection, Layer priority, height competition, source FIFO and
  Undo identity when addressing these limits.

## 2026-10-07 - Mesh editing repeatedly rebuilds derived geometry before feedback

- Status: implementation and focused regressions added; IDE compile, automation,
  timing and visual validation pending. No measured zero-latency claim.
- Symptom / exact repro: save a populated document, close/reopen Show or Edit;
  drag Brush/Erase continuously, immediately start another stroke; drag Rectangle/
  Circle/Polygon or existing controls and Shape Details; edit Layer Color/Name/
  Profile. Before this change, cold opens reclip all source before progressive
  tile delivery, normal coverage waits for another snapshot/mesh worker, control
  edits show outlines and synchronously project on release, metadata invalidates
  all geometry, and changed tiles recreate GPU resources.
- Why / root cause: runtime triangles were the only reusable persisted preview
  input. Coverage and renderer preparation were separate jobs. UI notifications
  treated all Layer properties as geometric changes. Component proxies allocated
  exact-size buffers on every mutation. Flat block scans and eager Brush rollback
  copies added input/setup costs. Engine Undo and native preview provenance need
  separate identities when metadata can share geometric checkpoints.
- History / blast radius: reviewed progressive opening, regional Erase, exact
  overlap/height competition, restored editable checkpoints, failed-Save rollback,
  stationary redraw, live storage invalidation, rapid input and module unload
  entries above. Audited all new API consumers, editor/PIE cache owners, working/
  saved actor documents, native job cancellation and render-resource lifecycle.
- Fix: Save persists version-1 exact resolved editor coverage under editor-only
  actor storage; cached Show/Edit load one document without spatial clipping.
  Unsupported/corrupt/legacy cache falls back. Source rebuild clears cache;
  storage Undo and content revisions invalidate Show/PIE. Brush/Erase resolve and
  prepare touched native fill in one worker. Regional publication clears empty
  tiles and supersedes obsolete assembly without losing FIFO source or remote
  restore work. Native source-order bounds hierarchy prunes local candidate queries.
  Append-only Brush rollback stores counts; first Erase captures original source.
  Color updates a material parameter; Name/Profile/Channel reuse geometry, with
  metadata history aliases and prospective channel semantics. Intermediate property
  transactions skip per-frame history snapshots and record only the completed bookend.
  Shape draft/control/
  Details previews combine immediate planar fill and budgeted temporary projected
  fill; final creation/replacement stays atomic and retains erasures/identity.
  Initial/restored document publication completes before temporary surface tiles
  replace it. Separate old/new/prior footprints avoid resolving their empty gap;
  candidate bounds cover complete edge cells so neighboring coverage survives.
  Temporary pixels never enter source/history. Ctrl+Z cancels latest pending input
  before engine Undo. Same-capacity vertex/index changes update existing RHI
  buffers; growth recreates. Cancelled Shape results and checkpoint coverage copies
  retire/run on the owned Edit pool, which joins only on unload.
- Touched files: runtime MeshCamera/ComposableCameraMeshSurfaceTypes.h and
  ComposableCameraMeshSurfaceStorageActor.h/.cpp; editor MeshCamera/
  ComposableCameraMeshLayerSavedPreview.h/.cpp (new), EditWork.h/.cpp (new),
  AuthoringIndex.h/.cpp, DocumentBuild.h/.cpp, StrokeCoverage.h/.cpp,
  EditPreview.h/.cpp, EdMode.h/.cpp, PreviewBuild.h/.cpp, PreviewEdMode.h/.cpp,
  ToolSettings.h/.cpp; Utilities/ComposableCameraMeshLayerTool.cpp;
  Tests/ComposableCameraMeshLayerRealtimeTests.cpp (new), EditPreviewTests.cpp,
  BudgetedStrokeTests.cpp, ShapeTests.cpp; DesignDoc, EditorDesignDoc, TechDoc,
  ExecutionFlowExamples and BugLog. Abbreviated editor names use the
  ComposableCameraMeshLayer prefix.
- Regression-test names: SavedPreview (reflected cache round-trip, exact polygons/
  normals/heights, invalid cache atomic rejection, one-batch Edit/Show loading,
  same-count actor invalidation); FusedStrokePreview (same-worker exact fill and
  empty Erase); RealtimeEditing (geometry/proxy retention for Color/Name/topology,
  metadata Undo/Redo, live filled Shape source isolation/cancel, complete edge-cell
  neighbors, distant footprint movement and regional deletion); AuthoringHierarchy
  (pruning, ordering, append bounds and removed leaves). Updated BudgetedStroke
  checks rapid FIFO and separate Undo; existing EditPreviewInvalidation and
  StationaryPreviewPublication cover split views/content mutation. Existing
  Shape/Erase/coverage regressions retain final source precision and Save gating.
- Verification / concrete blocker: project AGENTS.md requires Rider/VS compilation
  and editor automation. Reflection changes require full editor restart. Same-DLL
  unload testing requires the external host harness noted above. Static source/
  consumer/whitespace checks do not establish compilation or GPU pixels. Manual
  IDE/editor matrix: Save legacy document -> cold reopen; immediate Brush during
  load; sustained mixed input -> second press; Shape drag/Details sliders -> cancel/
  release/Undo; Color/Profile/Name; split static views; Undo/Discard then immediate
  input; pending jobs during shutdown; failed Save and streamed Levels/PIE.
- Avoid next time: persist disposable display data at expensive boundaries;
  distinguish metadata/source/display identities; update complete affected regions
  once, retain resource capacity, isolate provisional pixels from transactions,
  and own both computation and delayed destruction until module unload.
- Possible conflicts / limits: cooked query source and camera evaluation remain
  unchanged. Larger editor packages/cache copies, hierarchy/checkpoint accounting,
  UObject transaction serialization, first cold legacy resolution and indivisible
  queries/uploads still cost time. Saved source compaction invalidates index counts.
  Temporary Shape projection has a lower 4096-triangle cap than final 16384 and
  is provisional. PIE still fits collision. Show/Edit switches and Show's LOD
  policy stay unchanged; Edit retains its prior LOD policy. Record separate source,
  coverage, snapshot, buffer-update and publication timings with Unreal Insights.

## 2026-10-07 - Deleting a Shape allows a queued replacement to recreate it

- Status: fix and regressions added; IDE compilation and editor execution pending.
- Symptom / exact repro: select a committed Shape, release a control/Details edit
  so its replacement is queued, then Delete before projection/coverage completes.
  Previously Delete removed the source, but the pending replacement could rebase
  against that revision and append the deleted Shape again. Deletion also requested
  full-document preview reconstruction for a local source removal.
- Why / root cause: queued replacements retained Shape identity independently of
  selected source. Delete did not revoke jobs for that identity. Revision rebasing
  correctly retained ordinary input, but incorrectly retained explicitly deleted input.
- History / blast radius: reviewed asynchronous Shape creation/rebasing, source
  ownership, retained Erase cuts, pending cancellation and restored checkpoint bugs.
  Audited control/Details replacement, Delete, Undo, Discard and Layer changes.
- Fix / touched files: MeshCamera/ComposableCameraMeshLayerEdMode.cpp cancels only
  pending replacements with the deleted GUID before source removal. It captures the
  removed footprint, rebuilds the disposable source index and queues fused regional
  coverage/native fill. Other Shape identities and remote geometry survive.
  Tests/ComposableCameraMeshLayerShapeTests.cpp and
  ComposableCameraMeshLayerRealtimeTests.cpp add focused checks; EditorDesignDoc,
  TechDoc, ExecutionFlowExamples and this log record the flow.
- Regression names: ShapeEditingAndErase queues a replacement immediately before Delete
  and asserts it is cancelled. RealtimeEditing commits then deletes a distant Shape,
  asserts no document rebuild starts, and checks exact remaining source/fill area.
- Verification blocker / manual check: AGENTS.md restricts compilation and test
  execution to Rider/VS/editor. Run these tests there. Manually drag/release a large
  Shape, Delete while its fill is pending, then wait, Undo and Redo; the deleted GUID
  must stay absent until Undo restores it.
- Avoid next time: deletion must revoke pending producers for the same identity,
  not merely remove current source. Native results may never resurrect revoked input.
- Possible conflicts / limits: the source transaction remains one engine Undo;
  source removal and index rebuilding still have linear event cost. Invalid/missing
  regional bases keep the existing full-rebuild fallback. Runtime queries are unchanged.

## 2026-10-07 - Color-only Edit preview fails to compile against UE5.6

- Status: source fix and regression update added; user IDE recompilation pending.
- Symptom / exact trigger: compile the UE5.6 editor target after the realtime
  preview changes. ComposableCameraMeshLayerEditPreview.cpp reports C2660 at
  MaterialProxy->InvalidateUniformExpressionCache().
- Why / root cause: FMaterialRenderProxy::InvalidateUniformExpressionCache requires
  bool bRecreateUniformBuffer in UE5.6, with no default argument. The call used a
  nonexistent overload. It was also redundant: the following unique-pointer
  replacement destroys the old proxy, whose destructor/ReleaseRHI releases its cache.
- History / blast radius: reviewed the realtime GPU/metadata update above; audited
  SetFillColor, render-command dispatch, material ownership and RealtimeEditing.
  Checked the installed UE5.6 MaterialRenderProxy.h/.cpp directly.
- Fix / touched files: removed the redundant invalidation from
  MeshCamera/ComposableCameraMeshLayerEditPreview.cpp; retained the owned colored
  proxy replacement. Updated Tests/ComposableCameraMeshLayerRealtimeTests.cpp,
  TechDoc, EditorDesignDoc and BugLog. No signature or geometry behavior changes.
- Regression: ComposableCameraSystem.Editor.MeshCamera.RealtimeEditing now repeats
  color replacement through end-of-frame/render-command publication, checks exact
  component color plus unchanged geometry/revision/scene proxy, then restores the
  document color before the existing Undo/Redo checks.
- Verification / blocker: declaration, destructor/release path and consumer checks
  passed; git whitespace check passed. AGENTS.md restricts compilation/automation
  to Rider/VS/editor. Recompile there and run RealtimeEditing. Manually drag the
  color picker continuously; verify visible color changes without mesh recreation.
  CPU/proxy assertions alone do not validate rendered pixels.
- Avoid next time: verify exact installed-engine signatures and resource destruction
  before introducing explicit invalidation calls.
- Possible conflicts: no runtime query, Show toggle, document identity or Save changes.
  The engine still owns material-resource synchronization and release.

## 2026-10-07 - Brush during Edit opening stops loading and produces no new fill

- Status: source changes and regressions added; IDE compilation/editor execution pending.
- Symptom / exact repro: open EditMeshLayers on a populated document, then Brush
  the floor before visible Tile loading finishes. Newly painted source has no fill;
  existing loading pauses and later resumes. The earlier cached-load revision
  removed spatial clipping but still published components over successive frames.
- Why / root cause: BeginStroke cancelled the opening document job. Loading marked
  coverage dirty, so the next Brush captured a whole-source rebuild rather than an
  append delta. The document polling guard also stopped during painting/coverage.
  Per-region component cleanup scanned all regions repeatedly, giving quadratic
  initial publication cost; proxy construction copied all vertices on the editor thread.
  An already-current empty index could additionally permit source edits before an
  older opening index arrived and replaced their incremental broad phase.
- History / blast radius: reviewed progressive startup, fused realtime coverage,
  exact historical restoration, deferred FIFO/Undo boundaries, pool retirement,
  metadata aliases and the UE5.6 material API compile fix. Audited initial open,
  Tick/Render, Brush/Erase source, Shape replacement, Layer changes, Save compaction,
  Undo/Discard, focus, exit, GPU initialization and all affected test consumers.
- Fix: production Edit uses StartResident. Native work releases index/grid early,
  prepares one complete shared geometry document and installs it in one scene update.
  Internal regions remain only for local editing. Brush retains opening and waits
  for its index even on empty source. Separate fixed-grid regional coverage provides
  complete current Brush/Erase feedback while exact FIFO deltas await the original
  base cache. Base installation skips all edited regions, including erased/empty
  ones, and cannot overwrite the already edited index. Base completion cancels
  provisional work before primary deltas resume. Central cancellation revokes both
  opening pipelines on Undo/Discard/structural replacement/exit. Current colors are
  selected at publication; historical colors keep their exact snapshots. Bounds
  preparation runs on native workers, initial vertex copying/resource setup runs
  on the render thread, and component removal uses region/Layer keys. Unused terminal
  index copies and skipped stale-region buffers also retire off the editor thread.
- Touched files: MeshCamera/ComposableCameraMeshLayerDocumentBuild.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp, ComposableCameraMeshLayerStrokeCoverage.h/.cpp,
  ComposableCameraMeshLayerEdMode.h/.cpp; Tests/ComposableCameraMeshLayerRealtimeTests.cpp
  and ComposableCameraMeshLayerEditPreviewTests.cpp; DesignDoc, EditorDesignDoc,
  TechDoc, ExecutionFlowExamples and this log.
- Regression: ComposableCameraSystem.Editor.MeshCamera.ResidentLoadingAndBrush
  withholds the base deterministically across Brush and Erase; checks local fill,
  pending exact deltas, single whole installation, distant source, stale-base
  exclusion, latest metadata colors, exact FIFO convergence, scene proxies,
  uncached single-result fallback and cancellation. A bounded worker gate checks
  empty/current source waits for early index delivery, then resumes exactly.
  RestoredDocumentPreview now asserts Brush retains resident loading; existing
  progressive standalone APIs retain their independent regression coverage.
- Verification blocker / manual steps: AGENTS.md permits compilation and automation
  only through Rider/Visual Studio/editor. Restart editor and build fully there;
  run ResidentLoadingAndBrush, RestoredDocumentPreview, BudgetedStroke,
  RealtimeEditing and RestoredPreviewImmediateStroke. Cold-open dense saved and
  legacy documents, immediately drag Brush/Shift-Erase, change color, release,
  Undo/Redo/Discard, and close/reopen while jobs are active. Inspect pixels and
  Insights source/index/coverage/publication/render timings; CPU assertions alone
  do not establish visual latency or GPU correctness.
- Avoid next time: distinguish a stale base load from ordered edit deltas. Never
  cancel baseline work merely for an append; protect changed regions/index from
  older results. Separate initial residency from incremental render decomposition,
  and inspect publication complexity plus proxy construction thread placement.
- Possible conflicts / limits: ShowMeshLayer/Edit window lifecycle and runtime
  queries are unchanged. Show/PIE retain existing budgets/floor fitting. Source/cache
  snapshots, index preparation, legacy exact clipping, component creation, GPU
  uploads and cold shaders still cost time; no measured zero-latency claim. If local
  feedback is still pending at base arrival, that region waits for its primary delta.
  Large document growth can still trigger the existing exact grid-resize fallback.

## 2026-10-07 - Mesh Layers Save repeats coverage resolution and expands indexed source

- Status: source optimization and focused regressions added; IDE compilation,
  automation execution and measured Save timings pending.
- Symptom / exact trigger: open EditMeshLayers on a populated document, finish
  Brush/Shape/Erase editing, then click Save. Saving remains slow even with exact
  preview coverage already ready, or after changing only Name/Color/Profile.
- Why / root cause: Save always rebuilt full authoring coverage on the editor
  thread. RemoveOrphanedTriangles expanded every triangle into three independent
  vertices; runtime baking expanded it again. SetAuthoringData always discarded
  cooked triangles/BVH and stored preview, even for metadata-only changes. Each
  BVH subtree was fully sorted despite requiring only its median partition.
  No phase timings separated this preparation from UE package serialization/I/O.
- History / blast radius: reviewed exact saved-preview loading, resident opening
  with Brush/Erase deltas, same-count content/index invalidation, historical
  editable checkpoints, failed-save/Discard rollback, source compaction, storage
  PostEditUndo and per-Layer nearest-hit/BVH regressions. Audited all
  SetAuthoringData/RebuildQueryResources callers, authoring/runtime vertex-index
  consumers, Layer enable/reorder rules, Shape ownership and transaction boundaries.
  Installed UE5.6 GeometryCore DynamicMesh3_Edits.cpp::CompactInPlace provides the
  vertex-remap/sharing reference; engine source remains read-only.
- Fix: finish accepted input and consume resident exact coverage/FIFO deltas
  before compaction invalidates source counts. Convert the current immutable or
  mutable exact coverage directly into saved polygons; only a miss resolves once,
  retaining that result for editing. Keep an unchanged actor's stored preview
  only after an allocation-free comparison with current exact coverage, rejecting
  stale/corrupt version-one cache headers, normals, ownership and polygons.
  Compact/bake through vertex-ID remapping, preserving existing shared vertices,
  exact triangle order/positions, Layer/Shape GUIDs, controls and erasures. A no-op
  retains source allocation/index. Metadata with unchanged geometry/GUID rows
  reuses runtime triangles/BVH; enabled filtering reads current rows, while coverage
  is invalidated when its policy changes. Missing nonempty runtime data rebuilds;
  inconsistent source/Shape ownership cannot take the reuse shortcut.
  std::nth_element replaces full recursive subtree sorting, using cached bounds
  and the original triangle-ID tie-break. Log finalize/runtime/preview/packages/
  checkpoint milliseconds and cache reuse flags after successful Save.
- Touched files: runtime MeshCamera/ComposableCameraMeshSurfaceStorageActor.h/.cpp,
  ComposableCameraMeshSurfaceTypes.cpp; editor MeshCamera/ComposableCameraMeshLayerEdMode.h/.cpp
  and ComposableCameraMeshLayerSavedPreview.h/.cpp;
  Tests/ComposableCameraMeshLayerRealtimeTests.cpp and runtime
  Tests/ComposableCameraMeshSurfaceTests.cpp; DesignDoc, EditorDesignDoc, TechDoc,
  ExecutionFlowExamples and this log.
- Regression-test names: ComposableCameraSystem.Editor.MeshCamera.SavePreparation
  checks exact checkpoint reuse, compaction sharing/order/Shape ownership/erasures,
  no-op index retention, same-count coverage misses, empty coverage, unchanged
  successful-save baseline/dirty state, runtime sharing, live metadata queries,
  stale/corrupt stored-cache rejection, enabled/reordered Layer policy,
  missing-runtime repair, invalid-ownership fallback
  and invalid/orphan filtering.
  System.Engine.ComposableCameraSystem.MeshCamera.MedianPartitionEquivalence
  compares indexed versus linear nearest surfaces and each Layer's own hit across
  repeated centroids/triangles, odd splits, disabled rows, invalid indices, misses
  and repeated construction, with unchanged serialized topology. Existing
  SpatialIndexEquivalenceAndPruning, SpatialIndexTransformedDocument, SavedPreview,
  ResidentLoadingAndBrush, RestoredPreviewImmediateStroke and DocumentDiscard
  retain pruning, transforms, Undo and failed-save coverage.
- Verification: consumer/signature/indexed-storage audit and static delimiter,
  preprocessor/whitespace checks passed across 52 Mesh source/test files;
  git diff --check passed. These are not compilation or executed regression tests.
- Verification blocker / manual IDE steps: AGENTS.md permits compilation and
  automation only inside Rider/Visual Studio/editor. Close UE and fully build the
  editor target there because native headers changed; run the above tests. Save
  after dense Brush/Shape/Erase, after metadata-only edits, immediately during
  resident opening and repeatedly without edits. Inspect Save ms logs and pixels;
  compare cached and legacy Levels. Reload the saved Level, inspect retained Shape
  controls/erasures and test transformed runtime queries/PIE. Cancel/fail package
  saving, Discard, Undo/Redo and Save again; the independent baseline must advance
  only after success. No timing threshold or measured speedup is claimed.
- Avoid next time: persistence should consume current derived results, preserve
  indexed vertex identity and invalidate caches according to actual dependencies.
  Median selection needs a partition, not complete subtree sorting. Keep phase
  timings so package I/O is distinguishable from repeated derived-data computation.
- Possible conflicts / limits: ShowMeshLayer/Edit window lifecycle, source precision,
  reflected serialized field layout, Layer priority, projection, query outputs,
  package scope and failed-save/Discard/Undo semantics remain unchanged. Existing
  triangle-soup source is not position-welded; only existing sharing is retained.
  Explicit interaction completion can still drain pending display work. Source
  comparison/compaction, transaction serialization, native snapshots, new-runtime
  baking, saved polygon conversion, UE package writes and successful checkpoint
  copies remain event costs. Package timing includes any checkout/modal wait.

## 2026-10-08 - Held Erase delays completed coverage behind the next partial cut

- Status: source optimization and regression tests added; IDE compilation,
  automation execution and measured held-stroke latency pending.
- Symptom / exact trigger: open a populated EditMeshLayers document, select Erase
  (or hold Shift with Brush), hold left mouse and continuously move over dense
  geometry. The source queue can keep another cut partially active, delaying the
  preceding completed cut's preview. Starting over an empty indexed region also
  incurred an unnecessary full native rollback copy; dense fully covered triangles
  still ran every clipping plane.
- Why / root cause: AdvanceStrokeCoverage passed !StrokeTask as bAllowStart even
  though its queued inputs already owned complete immutable source mutations.
  The next resumable Erase therefore blocked starting a pending coverage batch.
  Source rollback capture occurred before discovering an empty candidate set.
  Every non-rejected triangle used all 34 prism planes, including safe interior.
- History / blast radius: reviewed regional Erase/remote coverage, nearest-floor
  picking, immutable async source ownership, exact mixed-operation FIFO, native
  rollback/transaction boundaries, resident opening, Undo/Discard and Save reuse
  entries. Audited all FEraseGeometryBuild::Begin/Advance, EraseShapeGeometry,
  FEraseGeometryStats and coverage-start consumers; checked queued input capture,
  cancellation, prepared publication and RememberPreview's completed-history guards.
  UE5.6's read-only MeshModelingTools/Private/MeshVertexSculptTool.cpp per-stamp
  TriangleROI/precompute notification provided the held-stroke display reference;
  no engine code was copied or modified.
- Fix: let completed queued coverage start and publish while the next source cut
  remains partial. It uses only previously captured native input, never live
  partial source/index or UObject state. Retain source/mixed-operation FIFO,
  per-mutation grid policy, cancellation and complete-revision checkpoint rules.
  Begin rejects empty indexed candidates before the queued path's rollback copy;
  successful Begin remains read-only and capture precedes any mutation. Reuse the
  existing brush-coordinate corner tests to identify triangles inside the 32-gon's
  apothem disk and depth slab with a margin. Skip splitting only for safe interior,
  preserving the original area threshold, removed bounds, descending swap-removal,
  Layer/Shape ownership, index refresh and mask finalization. Boundary triangles
  retain exact clipping, including circle-to-polygon slivers and affine axes.
  Add InteriorTriangles and EraseBegin/EraseSourceSnapshot profiling scopes.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerEdMode.h/.cpp and
  ComposableCameraMeshLayerShapes.h/.cpp;
  Tests/ComposableCameraMeshLayerBudgetedStrokeTests.cpp and
  ComposableCameraMeshLayerShapeTests.cpp; DesignDoc, EditorDesignDoc, TechDoc,
  ExecutionFlowExamples and this log. No runtime or reflected serialized fields
  change in this fix.
- Regression-test names: ComposableCameraSystem.Editor.MeshCamera.ContinuousErasePreview
  checks empty-candidate rollback avoidance, starts prior completed coverage while
  the mouse is held and another source cut is partial, compares an independent
  complete preview, checks exposed lower-floor and untouched next-cut display
  heights, preserves live partial arrays/revision and cancels the whole stroke.
  ComposableCameraSystem.Editor.MeshCamera.EraseInteriorFastPath checks safe
  interior removal, sloped heights, retained 32-gon boundary slivers, partial
  boundary subtraction, Layer/Shape ownership, repeated-mask idempotence,
  scaled/sheared axes, index refresh and empty Begin/Advance no-op semantics.
  Existing BudgetedStroke, BudgetedCoverage, AsyncStrokeCoverage,
  IndexedEraseEquivalence, IndexedEraseCoverage, ResidentLoadingAndBrush,
  DocumentUndoRedo and SavePreparation cover surrounding ordering/history/storage.
- Verification: consumer/ownership/ordering review, including the final code/test
  pass, found no additional API, GC, Blueprint or runtime evaluation changes.
  Static delimiter/preprocessor/whitespace checks passed across 52 Mesh source/test
  files and git diff --check passed. These checks are not compilation or executed
  automation and do not measure visual latency.
- Verification blocker / manual IDE steps: AGENTS.md permits compilation and
  automation only through Rider/Visual Studio/editor. Close UE and fully build the
  editor target because native headers changed; run the above focused tests and
  surrounding regressions. Hold/drag dense Erase and Shift-Erase, start in blank
  space, test tilted/scaled anchors and stacked floors, then release/repress,
  Esc/cancel, Undo/Redo, Discard and Save with coverage pending. Also erase during
  resident opening and confirm no old base restores the hole. Inspect actual pixels
  and Insights EraseBegin/EraseSourceSnapshot/EraseGeometry/StrokeCoverageSnapshot/
  StrokeCoverageWorker/publication timings. No measured speedup is claimed.
- Avoid next time: a complete immutable derived input does not depend on the next
  live mutation finishing. Gate capture on source completeness, not worker start
  on source idleness. Discover indexed no-ops before extra document copies and
  classify safe convex containment before expensive boundary clipping. Preserve
  every ordered Erase/mixed source input; do not replace it with the latest source.
- Possible conflicts / limits: ShowMeshLayer/Edit window lifecycle, whole-document
  initial Edit publication, radius/depth/sampling, Layer priority, source precision,
  runtime queries and Save/Undo/Discard semantics retain their existing paths.
  Settings::Modify still serializes a transaction; the first candidate-bearing cut
  still copies native source once, even when broad-phase candidates prove uncut.
  Boundary clipping, index refresh, regional snapshots/coverage, component work and
  GPU upload remain costs; a large individual stamp can still span frames. The
  shared frame budget remains soft and requires Level-side measurement.

## 2026-10-08 - Erase assembles obsolete display meshes before coalescing

- Status: native pipeline changes and focused regressions added; IDE compilation,
  executed automation and measured dense-Level latency remain pending.
- Symptom / exact trigger: after removing the held-source start barrier, hold
  Erase or Shift-Erase and move continuously over dense existing coverage. The
  same render region can accumulate many completed source inputs and still trail
  the cursor. Region publication discards older versions only after native workers
  have already assembled each complete mesh. Mixed coarse source leaves also
  copy remote and disabled triangles into every local snapshot.
- Why / root cause: ResolveStrokeCoverage called PrepareEditPreview after every
  immutable input, before downstream QueuePreparedRegion coalescing. Normal
  prepared outputs used raw arrays, leaving bounds construction on the editor
  thread. FindVisualizationCandidates pruned 128-triangle blocks, but snapshot
  allocation/copy treated every member as relevant. Removing a scheduling gate
  alone did not reduce these repeated computations.
- History / blast radius: reviewed held-Erase snapshot safety/interior clipping,
  display FIFO latency, exact async mixed-operation ordering, persistent buffer
  reuse, resident opening/stale-region protection, history restoration, empty
  removal and Save coverage reuse. Audited all PrepareEditPreview, TakePrepared,
  Advance/HasPending/Cancel and SetGeometry/SetSharedGeometry consumers, including
  retained checkpoints, opening feedback, full/regrid and module-owned retirement.
  Read-only UE5.6 MeshVertexSculptTool.cpp's render decomposition and per-stamp
  precompute/ROI notifications remain the reference for native regional work.
- Fix: prepared jobs move at most eight waiting native inputs using a cursor;
  remaining inputs keep FIFO. Resolve every exact input. Record each region's
  final input within that job and assemble it once at that point. Disjoint regions
  can publish early; bounded jobs continue completed-prefix feedback through long
  backlogs. Full/regrid jobs emit their latest complete document. Exact region-key
  preparation deduplicates keys, preserves empty removals and never assembles the
  rectangle between distant edits. Filter regional candidates by enabled GUID and
  inclusive triangle XY bounds against whole dirty cells before Reserve/copy,
  preserving original order, neighbors and lower-floor replay. Both normal and
  opening workers produce immutable shared geometry with precomputed bounds.
  Exact bounds/index/vertex-attribute comparison retains unchanged component
  geometry identities/revisions; real changes still upload. Redundant shared
  buffers retire on the owned native pool. Add completed coverage/prepared-tile
  counters and StrokePreviewPlan profiling; no source sample is discarded.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerStrokeCoverage.h/.cpp,
  ComposableCameraMeshLayerEditPreview.h/.cpp;
  Tests/ComposableCameraMeshLayerVisualizationTests.cpp and
  ComposableCameraMeshLayerEditPreviewTests.cpp; DesignDoc, EditorDesignDoc,
  TechDoc, ExecutionFlowExamples and this log. No runtime/reflected fields change.
- Regression-test names: ComposableCameraSystem.Editor.MeshCamera.ErasePreviewBatch
  queues eight real near Erases, a mixed Brush and a remote Erase; checks all ten
  coverage inputs, bounded prefix progress, three prepared regions across two jobs,
  exact final positions/tangents/normals/indices, worker bounds/current-color policy,
  immutable source ownership, gap exclusion, duplicate/empty keys, local removal,
  cancellation and latest full-plus-local output.
  ComposableCameraSystem.Editor.MeshCamera.RegionalSnapshotFiltering checks two
  enabled local floors within a leaf containing remote/disabled triangles, source
  replacement and exact retained coverage. BudgetedEditPreview now checks equal
  shared buffers retain identity/revision while equal-count changed vertices update.
  Existing ContinuousErasePreview, AsyncStrokeCoverage, FusedStrokePreview,
  BudgetedStroke, IndexedEraseCoverage, ResidentLoadingAndBrush,
  RestoredPreviewImmediateStroke, DocumentUndoRedo and SavePreparation cover
  neighboring lifecycle, precision, history and storage behavior.
- Verification: native ownership, queue-cursor/full-reset, Layer/order, shared-buffer
  lifetime and consumer/API review passed. Static delimiter/preprocessor/whitespace
  checks passed across 52 Mesh source/test files; git diff --check passed. No
  compilation or automation was executed and no timing improvement was measured.
- Verification blocker / manual IDE steps: AGENTS.md requires compilation and
  automation in Rider/Visual Studio/editor only. Close UE, fully build the editor
  target because native headers changed, and run the above regressions. Hold Erase
  and Shift-Erase over dense coverage, rapidly revisit one region and move between
  distant regions; test stacked/sloped floors and transformed anchors. Release and
  re-press with backlog, Undo/Redo, Esc/Discard, Save with pending coverage, and
  erase during resident opening. Inspect rendered holes and Insights source
  clipping, snapshot, preview planning/worker, publication and render upload costs.
  Counters/CPU checks do not establish visual latency; no measured speedup claim.
- Avoid next time: coalesce disposable display work before expensive assembly,
  while retaining authoritative source and ordered derived operations. Bound
  catch-up batches so coalescing cannot wait for the entire drag backlog. Coarse
  index hits are candidates, not mandatory snapshot contents. Move reusable native
  buffer/bounds preparation off the editor thread and retain exact no-op detection.
- Possible conflicts / limits: initial Edit remains one whole-document publication;
  Show/Edit toggles, source clipping/sampling, Layer/height priority, transaction
  and Save/Undo/Discard boundaries retain their existing paths. This is batching
  incremental coverage inputs, not reinstating initial Tile loading. Individual
  source/coverage operations, first native/transaction copies, interleaved index
  traversal, unchanged-buffer comparison, component work and GPU upload can still
  cost time; actual latency must be measured in the target Level.

## 2026-10-08 - Shot authoring sliders commit without live preview

- Symptom: dragging the previous Quick strip's Distance/FOV/Roll fields showed
  a changed number but kept the Shot and camera unchanged until release.
- Trigger/repro: open a valid Shot, expand Quick and drag Distance while
  inspecting the preview. The field changes before the camera does.
- Why/root cause: OnValueChanged wrote a widget-local drag cache; only
  OnValueCommitted/OnEndSliderMovement wrote the actual Shot. The paused
  Sequencer component also retained its last registered Shot value.
- History/blast radius: audited the 2026-06-13 stale-host/status priority,
  Reset-only-in-Free and SOverlay include entries, existing SaveToTransactionBuffer
  gesture paths, Section-local source snapshots and LS overlap/patch projection.
- Touched files: SShotEditorRoot.h/.cpp, SShotEditorAuthoringPanel.h/.cpp,
  ComposableCameraShotAuthoringSession.h/.cpp, ShotEditorViewportClient.h/.cpp,
  SShotEditorViewport.h/.cpp, LevelSequenceComponent.h/.cpp, both new ShotAuthoring
  test files, ShotEditorTests.cpp and the five Shot/runtime/editor design docs.
- Fix: replace Quick with semantic authoring controls; write actual Shot each
  drag, snapshot once and notify host only on release. Refresh an already active
  paused LS override without changing row/transition/alpha, then read native view.
  Late callbacks guard host/storage identity; read-only sources cannot write.
- Regression names: ComposableCameraSystem.ShotAuthoring.InteractiveSourceAndUndo,
  ComposableCameraSystem.ShotAuthoring.ActivePreviewPreservesBlend,
  ComposableCameraSystem.ShotAuthoring.SectionLocalPreset and
  ComposableCameraSystem.ShotEditor.ReverseSolveStatusToText.
- Verification blocker: tests added, not run. Project instructions require IDE
  compilation and editor automation. Full restart required for reflected fields.
  Manual acceptance: paused animated subjects must not respawn/flash; native
  preview must retain overlap/Patch/filmback and one Undo per drag.
- Avoid next time: distinguish view-only caches from authoring storage, and
  distinguish value refresh from structural Sequencer invalidation.
- Possible conflicts: gameplay DAG frame cache/live trial are untouched;
  standalone preview remains solver-based. V1 still accepts Shot data only.

## 2026-10-08 - Named bounds cache survives clearing component selection

- Symptom: initial V1 implementation kept a manually selected mesh's bounds
  when ComponentName was cleared back to None on the same actor.
- Trigger/repro: actor with Body and Prop mesh; select Prop, refresh bounds,
  clear ComponentName and refresh again. Cached owner still matches actor.
- Why/root cause: invalidation checked owner and non-None name mismatch, omitting
  the explicit-name -> None transition.
- History/blast radius: reviewed mesh-only bounds selection and all TargetInfo/
  ShotTarget/viewport/customization consumers; legacy None resolution must stay
  intact for FocusPull/Occlusion and existing Shot assets.
- Touched files: ComposableCameraShotTarget.h/.cpp,
  ComposableCameraTargetInfo.h/.cpp, TargetInfoCustomization.h/.cpp,
  ShotEditorViewportClient.h/.cpp, ShotAuthoringRuntimeTests.cpp and docs.
- Fix: cache ComponentName as part of source identity, including None. Named
  component selection restricts pivot, bone, basis and bounds consistently.
  Proxy rebuild keys include names; bone picker uses full sequence-relative
  binding IDs and the selected mesh.
- Regression: ComposableCameraSystem.ShotAuthoring.ComponentPivotAndBounds.
- Verification blocker: IDE/editor run required; test not executed. Verify
  multiple meshes, selected sockets, clear-to-None, missing names and Undo/Redo.
- Avoid next time: cache keys must include all selection states and transitions.
- Possible conflicts: new fields default to None; existing actor/bone behavior
  remains. Missing explicit components intentionally fail rather than substituting.

## 2026-10-08 - Appended Shot can outlive its camera's Spawn range

- Symptom: appending/duplicating a clip after an existing finite camera Spawn
  section produced a Shot section whose camera was absent.
- Trigger/repro: camera spawned only during frames 0..100; append a clip at 100
  or create a clip across its authored false key.
- Why/root cause: adding Shot/Cut ranges does not extend Spawn Track coverage.
  MakeNewSpawnable with setup-defaults disabled also needs explicit spawn data.
- History/blast radius: audited KeySpawnTracksFromCameraCuts and verified UE5.6
  MovieSceneSpawnTrack multiple-section support/track high-pass-per-row rules.
  Existing cuts, spawn keys and Transform tracks must not be rewritten.
- Touched files: ComposableCameraShotAuthoring.h/.cpp,
  ComposableCameraShotAuthoringTests.cpp, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md and ShotBasedKeyframing.md.
- Fix: add higher-priority true coverage only in the new camera interval; set
  Spawn Track ObjectId explicitly. Reuse already covering true singleton data.
  Preflight cut/Shot conflicts; own one creation transaction and undo on failure.
- Regression: ComposableCameraSystem.ShotAuthoring.SpawnableAppend and
  ComposableCameraSystem.ShotAuthoring.PreserveCameraCuts.
- Verification blocker: tests not executed. IDE/editor must verify actual
  Spawnable lifetime, creation/duplicate Undo/Redo, reload and MRQ playback.
- Avoid next time: camera binding, shot intent, spawn lifetime and cuts are
  separate Sequencer responsibilities; convenience authoring must configure all.
- Possible conflicts: additional coverage temporarily wins old false spawn
  values only inside the new Shot interval. Authored keys and cuts remain intact.

## 2026-10-08 - Shot authoring transaction event forward declaration fails C4099

- Symptom: UE5.6 Editor module compilation fails at
  ComposableCameraShotAuthoringSession.h:14 in multiple unity translation units.
- Trigger/repro: compile Shot Authoring V1 in Rider/Visual Studio with UE's
  EditorUndoClient.h declaring FTransactionObjectEvent before the session header.
- Why/root cause: the session forward-declared the event as struct; both
  EditorUndoClient.h and CoreUObject/Misc/TransactionObjectEvent.h use class.
  MSVC C4099 becomes an error under this project's warning policy.
- History/blast radius: reviewed the earlier FSpawnTabArgs C4099 entry and the
  TechDoc class-key rule. Audited the session callback/delegate consumers and
  new authoring headers; no callback signature or transaction semantics change.
- Touched files: ComposableCameraShotAuthoringSession.h,
  ComposableCameraShotAuthoringTests.cpp, TechDoc.md and BugLog.md.
- Fix: use class FTransactionObjectEvent, matching UE's defining header.
- Regression: compile-time coverage in ComposableCameraShotAuthoringTests.cpp
  explicitly includes the canonical TransactionObjectEvent definition before
  the authoring session header, independent of unity-file concatenation order.
- Verification blocker: compiler diagnostics occur before automation can run.
  The user must rebuild the UE5.6 Editor target in Rider/Visual Studio; no
  command-line build or successful compile is claimed here.
- Avoid next time: inspect defining headers for class-key, including F-prefixed
  engine types; naming conventions do not determine class versus struct.
- Possible conflicts: none expected in runtime, serialization, Sequencer binding
  or Undo behavior; this corrects only a C++ forward declaration.

## 2026-10-08 - Shot Editor anchor drawing and hit areas diverge at high DPI

- Symptom: user reports visible Anchor handles cannot be clicked or dragged.
  Source inspection confirms a DPI-related draw/hit mismatch; current user
  mode and display scaling still need editor-side confirmation.
- Trigger/repro: open a writable Shot in Compose at 150% display/editor DPI;
  hover/click the visible Aim disc, away from the screen origin. Repeat for
  Placement in AnchorAtScreen and for dead/soft zone edges.
- Why/root cause: FCanvas applies its DPI-scaled base transform, while the
  old DrawHandles passed projected physical viewport pixels as Canvas positions.
  CachedHandles and FSceneViewport mouse input stayed in physical pixels, so
  drawing moved to a different position from its hit area. Zone spacing and
  projection markers had the same double-scaling issue.
- History/blast radius: reviewed the earlier high-DPI debug-card Pin issue,
  Shot handle mode gating, letterbox projection, cached hit-order and gesture
  SaveToTransactionBuffer paths. Verified UE5.6 ViewportClient's Canvas DPI
  default, UnrealClient.cpp canvas construction and Canvas.cpp base transform.
- Touched files: ShotEditorViewportClient.cpp, ShotViewportCanvasUtils.h,
  ShotEditorTests.cpp, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md
  and BugLog.md.
- Fix: draw positions/zone dimensions in logical Canvas units, map anchor and
  edge hit boxes back to physical viewport pixels. Drag normalization retains
  physical coordinates and letterbox origin. Read-only handles now grey out.
  AnchorOrbit/FixedWorldPosition Placement remains intentionally disabled;
  Aim NoOp and Inspect/Preview are also non-interactive.
- Regression: ComposableCameraSystem.ShotEditor.CanvasHitCoordinates checks
  100/125/150/200% scaling, visible center/radius hits, outside rejection, zone
  edges, invalid-scale fallback and the former double-scaled miss.
- Verification blocker: test added, not compiled/run. IDE/editor verification
  must confirm actual hover/capture/drag, one-step Undo, level/template preview,
  filmback letterbox resize and mixed-monitor DPI. No shell build is allowed.
- Avoid next time: distinguish projected physical pixels, logical Canvas units
  and Slate geometry; use the draw Canvas's actual DPI, not a guessed OS value.
- Possible conflicts: 100% coordinates are unchanged; high-DPI guide centers
  now match their world projection. Runtime solver/Shot values and transactions
  are unchanged. Disabled Placement is a mode constraint, not this DPI defect.

## 2026-10-09 - Shot authoring Position page exposes only a partial Orbit configuration

- Symptom: user cannot choose a placement method in the semantic page; screen
  placement, fixed world position, basis subjects, zones and weighted/world
  anchor settings require Advanced. The new layout still feels fragmented.
- Trigger/repro: open Shot Editor, Edit / Position, attempt to select
  AnchorAtScreen or FixedWorldPosition and author their parameters.
- Why/root cause: the first semantic UI manually mirrored a small Orbit subset.
  It never exposed Placement.Mode and had no complete mapping of other fields.
- History/blast radius: checked Shot Details visibility, target-index parent
  lookup, the native transaction/ref-pose entries and Anchor DPI fix. Reviewed
  Placement/Aim customizations, all authoring panel consumers, Root NotifyHook,
  source refresh/playhead following and PropertyEditor public row-generator APIs.
- Touched files: SShotEditorAuthoringPanel.h/.cpp, SShotEditorParameterPanel.h/.cpp,
  SShotEditorRoot.cpp, ShotPlacementCustomization.cpp,
  ShotAnchorIndexCustomization.cpp, ShotParameterPanelTests.cpp and editor/tech/
  shot/workflow documentation.
- Fix: rename sections Follow / Lookat; render their complete reflected
  Placement/Aim rows from a full Shot tree with native mode visibility,
  target-index, vector, array and zone editors. Bind custom index rows to their
  property handles. Replace blue small cards with neutral, balanced sections;
  move Edit navigation above preview. Preserve expansion state while handles
  regenerate. Native transactions defer navigation/rebind/playhead following.
- Regression: ComposableCameraSystem.ShotEditor.FollowLookatParameters checks
  every reflected Placement field across three modes and three basis frames,
  every Aim field across both modes, hidden values, source clear and rebind.
  Review also resets the empty-source mode sentinel; the same test checks
  subsequent Ticks do not rebuild the empty UI repeatedly.
- Verification blocker: test added, not compiled/run. IDE full build/restart is
  required; editor must check mode dropdowns, anchors/weights/zones, native
  numeric live preview/one-gesture Undo, source swaps, readonly sections,
  different DPI/window widths and final appearance.
- Avoid next time: convenient authoring sections must cover every supported
  mode; use the authoritative property tree rather than a partial mirror.
  Native PropertyEditor transactions are independent of session transactions.
- Possible conflicts: custom row property identity also affects normal Details
  reset/copy handling; verify index menus there. Runtime serialization/solver
  semantics and Canvas hit coordinates are unchanged. Screen placement still
  needs LookAtAnchor with distinct Follow and Lookat anchors.

## 2026-10-09 - Shot semantic Lens/Focus/Subjects omit supported settings

- Symptom: Lens & Focus cannot author FOV clamps, FollowPlacementAnchor,
  FollowCustomAnchor or its anchor; Subjects lacks pivot/basis, bounds/cache
  settings and preview mesh/transforms. Its participation checkbox destroys
  fractional weight when toggled. Numeric ranges differ from Advanced.
- Trigger/repro: open Edit / Lens & Focus or Subjects; attempt to configure
  those fields, preserve a 0.35 framing weight, enter aperture 64 or response 45.
- Why/root cause: hand-mirrored controls cover only common fields, reduce a
  four-value focus enum to a checkbox and impose local numeric limits. Subject
  weight is represented as a boolean even though its data type is continuous.
- History/blast radius: reviewed the partial Position entry, component-cache
  identity, native transaction/ref-pose and binding-preservation rules. Audited
  every editable field in Shot, Lens, Focus, TargetInfo, ShotTarget and Zones,
  authoring consumers, native customizations, Root NotifyHook and preview bounds
  refresh. Read UE5.6 row-generator array lookup and native property APIs.
- Touched files: SShotEditorParameterPanel.h/.cpp, SShotEditorAuthoringPanel.h/.cpp,
  ComposableCameraShotParameterPanelTests.cpp, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md, ShotBasedKeyframing.md and BugLog.md.
- Fix: render full reflected Lens/Focus and editable subject settings in grouped
  sections. Keep actor/component/bone identity on binding-aware session controls;
  render continuous bounds weight and exclude transient caches. Retain expansion
  per subject role and refresh handles on structural changes. Motion uses native
  scalar and active screen-response rows, removing duplicated numeric limits.
- Regression: ComposableCameraSystem.ShotEditor.LensFocusSubjectParameters
  inspects paths actually emitted during widget construction. Covers both FOV
  modes, all four focus modes, three custom-anchor modes, every editable target
  field, all bounds shapes/policies, Motion mode coverage, hidden-value/weight
  preservation, native handle writes to subject index 1 while index 0 remains
  intact, removed indices, source clear and idle closed-source Tick.
- Verification blocker: test added, not compiled/run. Full IDE compile/restart
  and editor verification are required for native controls, live preview, Undo,
  correct subject/binding, collapsed preview transforms and final layout.
- Avoid next time: audit reflected authoring fields and supported enum values;
  share native metadata/widgets instead of maintaining independent UI ranges.
  Test rendered controls, not only the generator's available property tree.
- Possible conflicts: subject native rows must never expose Actor/ComponentName/
  BoneName duplicate editors that bypass identity actions. Mode-hidden values,
  runtime serialization, solver behavior and native transaction ownership remain.

## 2026-10-09 - Shot Subjects page cannot append a target

- Symptom: Subjects can edit/reorder existing targets but cannot increase their
  number. An empty draft/zero-target Shot offers no incremental creation action.
- Trigger/repro: open Edit / Subjects and try to add a third subject, or open an
  empty Shot and try to create the first target without replacing it via Create.
- Why/root cause: role cards expose existing array items but omit its Add action.
  The empty-state branch returns before any collection controls. Create's Use
  Selected Actors replaces the array and applies a template; it is not append.
- History/blast radius: reviewed the partial parameter, component identity,
  binding preservation and transaction/ref-pose entries. Audited target-index
  consumers, reorder/centroid/basis handling, session scratch retention, Section
  local overrides, Root structural refresh and ResolveSubjectBinding preflight.
- Touched files: ComposableCameraShotAuthoringSession.h/.cpp,
  SShotEditorAuthoringPanel.cpp, ComposableCameraShotAuthoringTests.cpp,
  EditorDesignDoc.md, TechDoc.md, ShotBasedKeyframing.md,
  ExecutionFlowExamples.md and BugLog.md.
- Fix: add Add Subject and Add Selected Actors above both empty and populated
  subject lists in Create/Edit. Append uses the same host Shot and one transaction,
  preserves existing values/anchor membership/indices and valid bindings, supports
  blank slots and new drafts, preflights actor batches and rolls back binding
  creation failure. Remove stale overrides in newly occupied indices so empty
  subjects do not inherit them. Locked sources and active gestures reject append.
- Regression: ComposableCameraSystem.ShotAuthoring.SubjectAppend and
  SectionSubjectAppend cover batch order, existing composition/subjects/weights/
  anchors/basis, one commit/Undo/Redo, new draft/empty slot, gesture rejection,
  local preset isolation, binding/stale-override preservation, read-only/locked
  rejection and unfocused-Sequencer preflight without partial target edits.
- Verification blocker: tests added, not compiled/run. Full IDE compile/restart
  and editor validation are required for both visible buttons, selection append,
  native-card refresh, live preview and actual Possessable/nested Spawnable binding
  creation/reuse/rollback.
- Avoid next time: audit collection operations as well as scalar fields. Empty
  state must retain collection controls; append must not reuse replace/template
  behavior or bypass sequence binding/transaction invariants.
- Possible conflicts: appending does not change existing weighted-anchor lists;
  their membership remains explicit. Shared presets and runtime Shot serialization
  are unchanged. Stale future-index bindings intentionally do not attach to new slots.

## 2026-10-09 - Add Selected Actors predicate fails with incomplete USelection

- Symptom: SShotEditorAuthoringPanel.cpp:225 fails C2027 for USelection and
  C2664 converting the enabled lambda to TFunction<bool()>.
- Trigger/repro: compile the UE5.6 Editor target after adding Subjects append
  buttons; compile the authoring panel without a unity-provided selection header.
- Why/root cause: EditorEngine.h declares GetSelectedActors with a forward
  declaration. Calling USelection::Num requires its full definition. The lambda
  body fails first, so Slate's callable conversion produces a secondary error.
- History/blast radius: reviewed the mesh-mode incomplete-type compilation entry
  and Subjects append entry. Audited every editor GetSelectedActors call; the
  session already includes the Engine compatibility adapter. Verified UE5.6
  UnrealEd/Public/Selection.h defines USelection and Num, and Engine/Selection.h
  forwards to it. UnrealEd is already an editor-module dependency.
- Touched files: SShotEditorAuthoringPanel.cpp, TechDoc.md and BugLog.md.
- Fix: include Selection.h directly in the translation unit calling Num.
  Keep the bool predicate and append/transaction behavior unchanged.
- Regression-test name: ComposableCameraSystemEditor non-unity compile:
  ShotEditorAuthoringPanel selection type completeness.
- Test blocker: this translation-unit completeness error occurs before automation
  modules load; a separate runtime unit test cannot exercise a missing include in
  this .cpp. Project rules prohibit shell compilation. Rebuild the Editor target
  in Rider/Visual Studio and verify this file compiles independently of unity
  include order. No compile success or automation run is claimed here.
- Avoid next time: include defining headers at member-access sites; diagnose the
  first compiler error before treating cascading Slate errors as signature bugs.
- Possible conflicts: none expected. Header visibility only; module dependencies,
  reflected fields, source storage, binding semantics and UI behavior are unchanged.


## 2026-10-09 - Shot parameter commits rebuild the entire panel and reset preview binding

- Symptom: committing any authoring parameter visibly flashes the whole panel;
  reconstructed scroll/expansion containers also disturb the editing workflow.
- Trigger/repro: open ShotEditor, scroll an Edit page, then change Distance,
  direction/offset, FOV, aperture or subject weight and commit the field.
- Why/root cause: Root classified every non-Interactive event as structural.
  The forwarded outer host event and every transaction Finalized/Snapshot event
  independently requested another structural refresh. Root routed those requests
  through OnActiveShotChanged, rebinding the viewport; AuthoringPanel cleared
  and rebuilt all pages and scroll containers. The former mode key omitted basis
  and nested anchor/policy selectors, making full refresh accidentally necessary.
- History/blast radius: reviewed native numeric transaction/ref-pose flashing,
  V1 live-preview, full Follow/Lookat fields, subject field/append, Undo/source
  isolation and duplicate actor-monitor bugs. Audited Root NotifyHook, session
  host/transaction delegates, native row-generator visibility, page/subject
  consumers, preview proxy identity keys and paused Section refresh. Preserved
  SaveToTransactionBuffer (no per-frame Modify/PostEditChange), local preset
  storage, native transaction ownership and explicit bindings.
- Touched files: ShotAuthoringSession.h/.cpp, SShotEditorRoot.h/.cpp,
  SShotEditorAuthoringPanel.h/.cpp, SShotEditorParameterPanel.h/.cpp,
  ShotEditorStyle.h, ShotParameterPanelTests.cpp and editor/tech/shot/flow docs.
- Fix: native scalar commits request preview and post the outer host event under
  a self-notification guard. Finalized/Snapshot events no longer rebuild views;
  history, external source and array changes still refresh handles after gestures.
  Only actual source changes rebind the viewport. Build page/scroll widgets once;
  replace structural subject contents separately. Parameter sections track every
  layout discriminator and update locally. Also replace flat chrome with unified
  rounded dark cards, cyan selected/header accents and aligned rows.
- Regression: ComposableCameraSystem.ShotEditor.PersistentParameterPages writes
  through a native property handle and actual NotifyHook adapter, checks no
  structural notification/control rebuild after commit/finalization, tests
  Undo/Redo and subject append, retained page identity, external refresh and
  local basis/nested-anchor visibility changes. Existing FollowLookatParameters,
  LensFocusSubjectParameters and InteractiveSourceAndUndo remain relevant.
- Verification blocker: IDE build/editor automation only; tests added, not run.
  Manual acceptance: repeated scalar commits retain page scroll/expansion and
  stable preview; mode changes update fields, history/append/source swaps retain
  valid handles, and paused animated subjects do not respawn or flash.
- Avoid next time: classify data invalidation by source/collection/layout/value
  semantics, never by "commit versus Interactive" alone. A forwarded own host
  notification and a finalized transaction are not source replacement events.
- Possible conflicts: conservative external/array refresh remains; native editors
  may refresh their own section when their property tree changes. Runtime data,
  serialized fields, gameplay evaluation and Sequencer bindings are unchanged.

## 2026-10-09 - Shot preview displays ignored Follow handles and engine scene helpers

- Symptom: Follow screen anchor remains visible in AnchorOrbit; character
  Capsules, map Boxes and selection/editor helpers appear in camera preview.
- Trigger/repro: enable Guides, use AnchorOrbit (or fixed world position), select
  a Character/Box actor in the level and enable Level preview. NoOp similarly
  leaves an ignored Lookat screen handle.
- Why/root cause: DrawHandles intentionally rendered ignored controls grey,
  although their screen positions do not participate in the solve. The viewport
  inherited editor show flags, which expose hidden-in-game editor primitives,
  selected component shapes and collision/bounds overlays.
- History/blast radius: reviewed Anchor DPI hit coordinates, mode visibility,
  native Level/isolated preview and viewport toolbar action gates. Audited draw,
  cached hit-test, drag-write, game-view flag and proxy/level toggle paths against
  UE5.6 EditorViewportClient and ShowFlagsValues. Main level viewport must retain
  its settings; Shot Canvas/PDI guides must remain independent.
- Touched files: ShotEditorViewportClient.h/.cpp, ShotViewportDisplayUtils.h,
  ShotEditorTests.cpp, Shot.h (comment only) and editor/tech/shot/flow docs.
- Fix: shared mode predicates show Follow only in AnchorAtScreen, Lookat only in
  LookAtAnchor; apply them to drawing, stale cached hits and drag writes. Enter
  game view and configure only this preview client's show flags: hide editor
  primitives, engine widgets, selection, bounds and collision overlays. Keep the
  reference grid only in isolated preview. Diagnostic HUD starts off for a clear camera image.
  Orbit/focus anchor parameters remain.
- Regression: ComposableCameraSystem.ShotEditor.PreviewDisplayPolicy covers all
  Placement/Aim modes, game/editor flags, collision/selection/bounds suppression,
  level/isolated grid policy and an independent main-level flag set. Existing
  CanvasHitCoordinates continues to cover active handle DPI placement.
- Verification blocker: tests added, not run; source policy checks do not prove
  rendering/input. IDE compile, restart editor, then test real selected Character
  Capsule/Box actors, immediate post-mode-change clicks, Guides toggles, both
  preview worlds and unchanged main-level helper visibility.
- Avoid next time: omit controls ignored by the solver and treat camera preview
  as camera output. Share visibility predicates across paint/input; keep engine
  helpers separate from composition guides.
- Possible conflicts: runtime collision/rendering and scene component flags are
  untouched. Intentionally game-visible Box/Capsule visuals remain visible;
  only editor/collision helpers are suppressed. Valid Shot bounds guides still
  appear when Guides is enabled and bounds-fit FOV consumes them.


## 2026-10-09 - Shot parameter automation hook triggers MSVC C4265

- Symptom: ComposableCameraShotParameterPanelTests.cpp reports C4265 for the
  local FNativeShotNotifyHook in PersistentParameterPages.
- Trigger/repro: compile the UE5.6 Editor target with automation tests enabled;
  MSVC sees overridden virtual callbacks and a non-trivial destructor.
- Why/root cause: UE5.6 CoreUObject/Public/Misc/NotifyHook.h declares virtual
  notification callbacks but no virtual destructor. The derived test hook owns
  a TSharedPtr session, so its implicit non-virtual destructor triggers C4265.
- History/blast radius: reviewed the PersistentParameterPages refresh entry and
  prior incomplete-type compilation issues. Grepped all FNativeShotNotifyHook
  consumers: one stack instance, passed to the authoring panel as a borrowed
  pointer. Its lifetime encloses the panel and native row generators.
- Touched files: ComposableCameraShotParameterPanelTests.cpp, TechDoc.md,
  BugLog.md.
- Fix: declare virtual ~FNativeShotNotifyHook() = default. Do not use override:
  FNotifyHook has no virtual destructor to override. Engine sources remain
  read-only; notification and transaction behavior remain unchanged.
- Regression: ComposableCameraSystem.ShotEditor.PersistentParameterPages now
  contains a compile-time std::has_virtual_destructor_v assertion for its hook.
- Verification blocker: project rules require IDE compilation. Recompile in
  Rider/Visual Studio; confirm C4265 disappears, then run PersistentParameterPages
  in editor. No compile/test pass is claimed from source inspection.
- Avoid next time: inspect the base class destructor when implementing a
  polymorphic adapter with non-trivial members; add an explicit destructor
  contract rather than disabling the warning.
- Possible conflicts: none expected; test-only local type, no runtime/editor UI,
  reflected data, serialization, engine ABI or ownership changes.


## 2026-10-09 - Viewport wheel and drag release still refresh Shot authoring panels

- Symptom / repro: open Edit, change distance with preview wheel, or drag and
  release LookAt/zone/roll; parameter controls flash or regenerate on commit.
- History / blast radius: the prior PersistentParameterPages fix covered native
  PropertyEditor commits and transaction Finalized events, but viewport gesture
  commit sites still called Host.PostEditChangeProperty directly. Checked all
  four commit paths, Root refresh consumers, Session property/transaction events,
  section-local override storage and existing Undo/source/subject behavior.
- Root cause: own viewport ValueSet looked like an external source edit, causing
  OnChanged(true). Wheel and reverse solve also called Modify, broadcasting
  OnObjectModified to Sequencer before the scalar commit.
- Fix: route wheel, EndDrag, EndRollDrag and reverse solve through
  NotifyCommittedEdit -> NotifyViewportValueCommit -> guarded native scalar
  notification. Use SaveToTransactionBuffer for atomic gesture snapshots. Keep
  one final host event/package dirty mark and the original undo lifetime.
- Files: ComposableCameraShotEditorViewportClient.h/.cpp,
  ComposableCameraShotAuthoringSession.h/.cpp, SShotEditorViewport.h,
  ComposableCameraShotParameterPanelTests.cpp; companion editor/tech/flow docs.
- Regression: ComposableCameraSystem.ShotEditor.ViewportValueCommits invokes the
  actual wheel and drag-release callbacks, checks no structural notifications,
  persistent page/native control counts, and one-step Undo. PersistentParameterPages
  still covers native controls, external host writes and structural changes.
- Prevention: test every edit entry point, not only the shared notifier; never
  use an unguarded host broadcast for a view-owned scalar commit.
- Possible conflicts: Sequencer and asset listeners still receive one outer
  commit. Read-only sources, history and target/source edits keep existing rules.
- Verification: source checks only. User must compile in Rider/Visual Studio and
  run the named editor automation plus paused Sequencer wheel/drag/Undo checks.

## 2026-10-09 - Preview aspect follows pane size and LookAt guide ignores selected tab

- Symptom / repro: resize preview or use isolated scene/Inspect: camera framing
  stretches to the pane ratio. Keep LookAtAnchor active, choose Follow/Create:
  the LookAt marker and its cached mouse hit remain visible/usable.
- History / blast radius: previous preview display policy fixed mode gating and
  local engine helpers, but had no task/subtab condition. Letterbox handling was
  limited to level-world native view. Audited root layout, renderer, forward and
  reverse solves, bounds projection, pixel conversion and cached handle writes.
- Root cause: detached/free preview disabled aspect constraint and solved using
  pane size; guide policy checked Aim.Mode only. Cached rectangles depended on
  the previous Draw and only applied in level preview.
- Fix: native SBox fits preview and tools to live/template camera filmback,
  squeeze and Crop (CineCamera default for detached sources). Renderer, solver
  and projection share camera aspect; engine current constrained view extents
  drive both scene-mode pixel conversions. Template settings are aspect-only;
  active output never falls back to templates. LookAt draws/hits/drags only when
  Edit / LookAt is selected and Aim is LookAtAnchor; labels use LookAt casing.
- Files: ShotViewportDisplayUtils, ShotEditorStyle, AuthoringSession,
  SShotEditorAuthoringPanel, SShotEditorParameterPanel, SShotEditorRoot,
  ShotEditorViewportClient, ShotEditorTests and ShotParameterPanelTests; editor,
  tech, keyframing and flow docs. Style changes also apply the requested native
  dark/blue palette, icon task buttons and flat compact parameter groups.
- Regression: ShotEditor.CameraAspect covers filmback/squeeze/crop/default and
  native SBox aspect layout for portrait/square/wide frames in several pane sizes.
  ViewportValueCommits checks selected-subtab/task and NoOp gating on the actual
  client; PreviewDisplayPolicy keeps local engine show-flag coverage.
- Prevention: camera configuration is the aspect authority; view tool selection
  participates in both painting and input policy, including stale caches.
- Possible conflicts: no serialized Shot layout or runtime aspect change;
  shared assets, source camera bConstrainAspectRatio and main viewport flags are
  untouched. Possessables require a resolved actor; missing configuration uses
  the documented CineCamera default rather than activating another camera.
- Verification: source checks only. IDE compile/full editor restart required;
  visually check filmback/Crop resize, inactive Spawnables, hidden-guide hits,
  native parameter layout and mixed-monitor DPI in Unreal.

## 2026-10-09 - Shot Editor toggle alignment and stretched action controls

- Symptom / repro: open Shot Editor, widen its panel. Level Preview caption is
  poorly centered and its large toggle follows the task tabs instead of staying
  at the right. Use Selected Actors / Save as Preset expand across their slots.
- History / blast radius: checked prior native parameter flashing, viewport
  scalar commit, incomplete fields, subject append, aspect and guide-policy
  entries. Audited every authoring button, retained page/row-generator owner,
  source-refresh consumer, aspect renderer/input path and editor launch icon.
- Root cause: navigation relied on native toggle content alignment/padding and
  wrap order without a reserved right slot. Action controls filled parent slots;
  WidthOverride alone cannot constrain a button allotted more space by Fill.
  A directly right-aligned SBox can also start from zero viewport desired size;
  this was caught in the current layout review before IDE verification.
- Fix: use centered compact toggles in AutoWidth slots after a flexible task
  region. Place actions inside aligned outer/fixed inner boxes. Fit preview with
  Fill first, then arrange its image at the right edge. Primary native controls
  move to retained sidebar containers; remaining controls stay below. Subjects
  become responsive horizontal rows. Shared static brushes supply three camera
  accent shades. A new SVG unifies all existing Shot Editor icons/thumbnails.
- Files: ShotEditorStyle.h, SShotEditorAuthoringPanel.h/.cpp,
  SShotEditorParameterPanel.h/.cpp, SShotEditorPreviewFrame.h, SShotEditorRoot.cpp,
  ShotParameterPanelTests.cpp, ComposableCameraEditorStyle.cpp, ShotEditor.cpp,
  EditorToolsMenu.cpp, TypeAssetEditorToolkit.cpp, ShotTrackEditor.cpp, new SVG;
  EditorDesignDoc, TechDoc, ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ShotEditor.CompactNavigation arranges actual tagged Level Preview
  controls and checks right placement / caption centering. CompactActions checks
  actual fixed action layout under wide Fill slots. CameraAspect checks positive
  image size, right edge and vertical center with a zero-desired-size child.
  PreviewSidebarParameters compares every generated field across layouts/modes;
  PersistentParameterPages checks sidebar identity across native commits/rebinds.
- Prevention: verify actual arranged widget geometry, not only desired sizes or
  style constants. Keep native editor widgets single-parent and source ownership
  unchanged when moving controls between visual regions.
- Possible conflicts: no runtime, reflection, serialization or source/binding
  semantics changed. Portrait frames leave margins; narrower panels wrap Subject
  groups. Existing wheel/drag commit guards and structural refresh remain.
- Verification: source/SDK/whitespace review and SVG render at 16/20/64 pixels.
  IDE compilation/editor automation remain pending under project AGENTS.md.
  Full editor restart required after private header changes; manually inspect
  DPI scaling, resized dock panes, sidebar scroll, subject rows and icon entries.

## 2026-10-10 - Widening Shot Editor does not enlarge height-limited Preview

- Symptom / repro: hold Shot Editor window height constant, widen the window.
  Preview gains surrounding empty space but the camera image can stay the same
  size; it only scales when the fixed upper-region height increases.
- History / blast radius: reviewed CameraAspect, viewport guide/pixel conversion,
  scalar commit flashing and compact toggle/preview layout entries. Audited root
  splitter/frame, retained sidebar/lower pages, native SSplitter arrangement and
  viewport resize/input consumers. Read BlackEye Follow GetVisualizerWidth as a
  read-only width-responsive reference; no reference code was copied.
- Root cause: the vertical splitter always allotted 60% of available height to
  the preview row. Aspect-preserving fit then remained height-limited even after
  width increased. CameraAspect tests checked an isolated aspect box, not the
  outer row allocation.
- Fix: SShotEditorPreviewLayout derives automatic row height from the actual
  horizontal splitter preview width / live camera aspect, with remaining-height
  cap and authoring-space reserve. Retain the user-adjustable horizontal divider,
  right-aligned frame, source and every page widget. Reserve/reuse a two-slot
  geometry probe; use current allotted geometry instead of last-frame cache.
- Files: SShotEditorPreviewLayout.h, SShotEditorRoot.cpp, SShotEditorViewport.h
  (composition comment), ShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.AdaptivePreviewResize arranges the
  production hierarchy with a zero-desired-size image. Checks width-only growth,
  shrink on the same widgets, short-height cap, authoring reachability, sidebar
  coefficient changes, live square/wide/portrait aspect, DPI and zero-size layout.
  Existing CameraAspect, PersistentParameterPages and ViewportValueCommits remain.
- Prevention: test the containing layout and width-only resize, not just inner
  aspect fit. Read real splitter allocation rather than duplicating min-width math.
- Possible conflicts: vertical manual 60/40 allocation is replaced by automatic
  height. Horizontal divider and native property scrolling remain. No runtime,
  asset/reflection, camera pose, Sequencer binding or transaction semantics change.
- Verification: static source/SDK/whitespace review only; automation added, not
  executed. Project AGENTS.md requires IDE compilation and editor-side tests.
  Restart editor after header change. Check real resize, sidebar drag, camera
  aspect, Guides hits, level/isolated preview and mixed-monitor DPI in Unreal.

## 2026-10-10 - Adaptive preview regression test uses an incorrect Slate enum name

- Symptom / trigger: compiling ComposableCameraShotParameterPanelTests.cpp in the
  UE5.6 IDE build reports C2653 and C2664 at the AdaptivePreviewResize test's
  Layout->Invalidate call.
- History / blast radius: reviewed the adaptive preview resize entry above and
  searched all Source consumers. The incorrect spelling occurs only in this
  test; the production preview layout and its callers do not use that spelling.
- Root cause: the test used EWidgetInvalidationReason, but the installed UE5.6
  SWidget::Invalidate signature accepts EInvalidateWidgetReason. C2664 is a
  cascading diagnostic from the unresolved enum qualifier.
- Fix: use EInvalidateWidgetReason::Layout. Keep invalidation and SlatePrepass so
  resize and live aspect attributes are still processed before geometry checks.
- Files: Source/ComposableCameraSystemEditor/Private/Tests/
  ComposableCameraShotParameterPanelTests.cpp; Docs/BugLog.md.
- Regression: existing ComposableCameraSystem.ShotEditor.AdaptivePreviewResize
  directly compiles against SWidget::Invalidate and checks actual production
  layout geometry. No separate runtime test is useful for an enum spelling.
- Prevention: verify Slate API names against the matching engine headers before
  using them; fix the first compiler diagnostic rather than its cascading errors.
- Possible conflicts: none expected; test-only symbol correction, with no runtime,
  layout, reflection, Sequencer or transaction behavior changes.
- Verification: confirmed the installed UE5.6 SWidget.h declaration and searched
  for remaining incorrect enum usages. IDE compilation and editor-side automation
  remain pending; project AGENTS.md prohibits shell builds/test execution.

## 2026-10-10 - Shot parameter pages are split across separate preview and lower regions

- Symptom / repro: open Shot Editor, choose Follow/Aim or Lens & Focus; behavior
  or lens settings appear beside Preview while anchors/zones or focus appear
  below it. Short windows divide usable height between separate scroll regions.
  User requests one left parameter column and one right Preview column.
- History / blast radius: checked compact sidebar, adaptive preview resize and
  enum compilation entries. Audited root layout, every preview-sidebar consumer,
  native parameter generation, Create/Sequence/Presets pages, resize tests and
  viewport aspect/input consumers. Read UE5.6 SSplitter and SWidgetSwitcher APIs;
  GameplayCameras SCameraRigAssetEditor remains read-only retained-widget reference.
- Root cause: authoring pages deliberately detached their primary controls into
  PreviewBody and three action/configuration containers; the root then combined
  this sidebar with a separate lower authoring region.
- Fix: native horizontal 40/60 splitter, full-height left Authoring and right
  Preview slots; divider remains hit-testable. Merge generated fields into one
  retained Body and attach template, destination/duration and preset controls to
  their matching page. Remove the detached sidebar API/containers. Keep camera
  aspect fitting, right alignment, page scroll/identity and scalar commit routing.
- Files: SShotEditorPreviewLayout.h, SShotEditorRoot.cpp/.h,
  SShotEditorAuthoringPanel.cpp/.h, SShotEditorParameterPanel.cpp/.h,
  SShotEditorViewport.h (composition comment),
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: updated ComposableCameraSystem.ShotEditor.AdaptivePreviewResize
  checks actual full-height horizontal production geometry, camera aspect,
  shrink/growth, divider resizing/hit visibility, DPI and degenerate sizes.
  ParameterPageContents replaces obsolete PreviewSidebarParameters and verifies
  generated native rows are attached exactly once and primary action/configuration
  pickers are reachable. PersistentParameterPages verifies scalar commit,
  Undo/Redo and source refresh preserve the unified parameter body.
- Prevention: when merging UI regions, audit both native rows and detached
  task-specific configuration containers. Test actual widget attachment and
  production hierarchy; preserve native splitter self-hit visibility for dragging.
- Possible conflicts: the upper-row/lower-authoring arrangement is intentionally
  replaced. Native narrow-width behavior may wrap Subject fields and groups;
  runtime Shot data, solving, Sequencer bindings and transactions are unchanged.
- Verification: source/SDK/consumer and whitespace review only; compilation and
  automation remain pending. Project AGENTS.md requires Rider/Visual Studio
  compilation and editor-side tests. Restart editor after these header changes;
  check divider dragging, left-page scrolling, Preview resize/aspect, subjects,
  native edits and mouse wheel/Aim drag without page flashing in Unreal.


## 2026-10-10 - Distance wheel can commit inside a captured Shot gesture

- Symptom / repro: in Shot Editor Compose, start dragging an anchor/zone/orbit
  control (or Alt+RMB roll), keep the mouse button held and scroll. The wheel
  starts a nested transaction and sends a ValueSet before drag release, merging
  distance into another Undo gesture and breaking the release-only commit rule.
- History / blast radius: reviewed the 2026-10-09 viewport wheel/drag refresh
  entry, InputKey, TryAdjustDistanceFromMouseWheel, both gesture states,
  StartHandleDrag/EndDrag and session scalar notifications. Existing wheel
  outside gestures and native parameter transactions remain independent.
- Root cause: wheel preflight checked editable source and placement mode but
  did not check the viewport's active handle/roll gesture state.
- Fix: reject distance-wheel edits while IsEditingGesture() is true. Orbit
  setup shares the existing snapshot-without-Modify path; only release emits
  one guarded commit. No nested snapshot/host event occurs during capture.
- Files: ComposableCameraShotEditorViewportClient.cpp/.h,
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.OrbitControl invokes the real
  start/move callbacks and wheel during capture, checks rejection, unchanged
  distance, no premature commit and one-step Undo. ViewportValueCommits retains
  coverage for normal wheel editing and native control identity.
- Prevention: preflight every secondary viewport edit entry point against
  active gesture state before starting transactions or posting host events.
- Possible conflicts: wheel during held-button camera editing is now ignored;
  wheel after release, solver/runtime data, bindings and parameter pages retain
  their behavior. This prevents Sequencer listeners seeing premature commits.
- Verification: source/UE5.6 SDK and consumer checks only. Project AGENTS.md
  requires Rider/Visual Studio compilation and editor-side automation/smoke
  tests. Compile fully and restart UE after header changes; test wheel/drag,
  Undo, scalar panel stability, mode switches and read-only sections manually.


## 2026-10-10 - Subject groups only occupy part of the parameter row

- Symptom / repro: open Edit / Subjects or Create, assign two subjects and widen
  the window/left pane. Component / pivot has a plain header and two square
  up/down buttons; the generated Pivot / Bounds sections occupy half-width
  columns. The entire Subject cannot collapse.
- History / blast radius: reviewed the compact Subject/sidebar, native parameter
  coverage and unified horizontal-layout entries. Audited Subjects(true/false),
  native BuildSubject, binding-aware component/bone pickers, refresh paths and
  all MoveTarget consumers. The session reorder API remains for other consumers.
- Root cause: a fixed 200-unit actor column and remaining-width box wrap around
  the generated panel, whose SubjectColumn deliberately halves wide rows.
  Component / pivot uses an unstyled standalone title; only its local area folds.
- Fix: whole-role native expandable area, full-width actor picker, then four
  stacked fill slots with identical side padding. Component / pivot uses the
  same neutral header/border as the generated groups, including the arrow.
  Remove both up/down square actions. Retain whole-role/component fold state
  per page and role/index across structural refresh, without changing Shot data.
- Files: SShotEditorAuthoringPanel.cpp/.h, SShotEditorParameterPanel.cpp,
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.SubjectLayout arranges the real
  production Subject page at 300/640/1200/380-unit widths, asserts all four groups
  fill one row with the same left edge, collapses/reopens the whole area and
  verifies whole-role/component fold state after refresh. Existing native-field
  coverage and PersistentParameterPages checks remain relevant.
- Prevention: test actual allotted geometry, not desired-size helper arithmetic;
  full-row sections must not be enclosed by width overrides or wrap columns.
- Possible conflicts: the previously requested horizontal Subject columns are
  intentionally replaced by this full-row layout. Actor assignment, bone/component
  identity, swap, source bindings, native transactions and runtime solving retain
  their behavior. Reorder functionality remains in the session, without these buttons.
- Verification: source and UE5.6 Slate API review only. Compilation and automation
  require Rider/Visual Studio and editor-side runs per project AGENTS.md. Header
  changes require a full compile/editor restart. Inspect Create/Edit, native field
  editing, collapsed refresh, actor replacement and all four header widths in UE.

## 2026-10-10 - Preview HUD moves with Orbit visibility and dominates small images

- Symptom / repro: enable HUD, choose Follow / AnchorOrbit with Guides, then
  switch to Aim or resize Preview smaller. Cards shift between left/center,
  wrap into a tall column and keep large fixed-size text/panels or drop rows.
- History / blast radius: reviewed structured-HUD/Orbit and adaptive camera-frame
  entries. Audited HudLayout, FShotHudCard, DrawOverlayText, render-rectangle/DPI
  conversion, orbit hit geometry and PreviewOverlayLayout consumers. Orbit drawing,
  input, transaction routing and solver state do not need to change.
- Root cause: HudLayout chooses left/bottom limits from the optional Orbit panel
  and changes horizontal/vertical layouts at width thresholds. Card headers,
  row heights, font scale and inset dimensions are fixed independently of image size.
- Fix: one fixed upper-left group of Camera and Composition cards. Layout takes
  only the actual camera image. Uniform scale (0.7 at 1280 x 720) applies to panels,
  text, headers, rows, padding and card gap; tiny frames additionally clamp to
  available inset space. All eight/nine rows remain, with boundary roundoff handled.
- Files: ComposableCameraShotViewportOverlayUtils.h,
  ComposableCameraShotEditorViewportClient.cpp,
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.PreviewOverlayLayout now checks
  actual image-space upper-left origins at mixed DPI/aspect sizes, uniform half-size
  scaling, complete row counts, compact width, card/orbit non-overlap and tiny-frame
  hiding. Its shared scale also drives production Canvas font/row placement.
- Prevention: one transform must govern overlay geometry and typography; input
  guide visibility must not influence HUD placement. Test shrinking as well as growth.
- Possible conflicts: responsive wrapping/row truncation is intentionally replaced.
  HUD remains opt-in, with the same diagnostics and zero Shot mutations. Extremely
  small previews produce smaller text by design. Native floating tools keep their
  independent collapse control; no orbit gesture or runtime behavior changes.
- Verification: static source/SDK review only. Compile in Rider/Visual Studio,
  restart UE after header changes, run PreviewOverlayLayout and check wide/narrow/
  portrait images, floating tools, Guides switching, multi-monitor DPI and numeric
  readability in the editor. No shell build or automation execution attempted.


## 2026-10-10 - Taller HUD stack must preserve the Orbit input area

- Symptom / repro: with HUD and Guides on, request Camera above Composition and
  shrink Preview to a short image (e.g. 1200 x 260 or 500 x 196 logical units).
  Applying only the larger proportional scale would place the lower card over
  the bottom-left Orbit panel. Found during source review before compilation.
- History / blast radius: reviewed the fixed-upper-left HUD and original Orbit
  entries. Audited HudLayout, OrbitLayout, Canvas scale consumers and the existing
  PreviewOverlayLayout test. Orbit input/gesture code remains unchanged.
- Root cause: the stacked base group is 348 x 362 instead of 704 x 186; its
  increased height competes with a fixed bottom-left Orbit footprint in short frames.
- Fix: stack Camera above Composition and raise regular scale from 0.7 to 0.85.
  Uniformly cap the full stack to available width/height above the possible Orbit
  panel with an eight-unit clearance. Reserve this area even with Guides off so
  toggling guides or changing task does not resize or move the HUD.
- Files: ComposableCameraShotViewportOverlayUtils.h,
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.PreviewOverlayLayout verifies
  common left edges, Camera-before-Composition order, scaled gap, larger regular
  scale, half-size proportional resize, complete row counts, image containment
  and Orbit non-overlap at mixed DPI, portrait and minimum Orbit height.
- Prevention: recheck overlay footprints whenever changing orientation or scale;
  preserve one scale for text and geometry and keep layout independent of guide state.
- Possible conflicts: very short images may shrink HUD further to retain Orbit
  access. Regular images use the requested larger vertical layout. No Shot data,
  field widgets, transactions, runtime solving or orbit input behavior changes.
- Verification: source/consumer and whitespace checks only. Per project AGENTS.md,
  compile fully in Rider/Visual Studio and restart UE after the header change;
  run PreviewOverlayLayout in editor and inspect HUD text, card order, short-frame
  Orbit access and guide toggles. No shell compilation/test execution attempted.


## 2026-10-10 - Shot Boolean/Enum edits recreate parameter controls

- Symptom / repro: click Follow/Aim screen-zone enabled checkboxes, change Follow
  mode/basis or nested anchor mode, change Lens/Focus mode, or toggle Subject bone
  pivot/change bounds-cache policy. Parameter pages flash once after the commit,
  even though the host scalar-notification guard prevents an outer source refresh.
- History / blast radius: reviewed the persistent native parameter-page and
  viewport wheel/drag commit entries. Audited all parameter sections, shared mode
  predicates, global struct customizations, target-index selectors, native source
  refresh, PropertyRowGenerator ticks and Undo/Redo. Earlier guards fixed host
  notifications; they did not remove mode-key/native-tree visibility refreshes.
- Root cause: GetLayoutKey included Boolean/Enum discriminators; changing them
  called SetStructure and cleared the parameter body. Native struct customizations
  also bound tree-level visibility, whose changes rebuild generator rows. Ignoring
  OnRowsRefreshed would leave stale native nodes/handles rather than fix this path.
- Fix: generator-instance customizations create every Placement/Aim/Lens/Focus/
  AnchorSpec field once, preserving native value widgets and binding-aware index
  pickers. Shared mode predicates drive retained Slate wrapper visibility, including
  ancestors; native metadata still controls enabled state/ranges. Remove the layout
  key and its polling. Motion retains all response rows. Real source/array/external/
  history changes continue regenerating native handles.
- Edge case: array elements can report the enclosing array property's owning
  struct; verify their parent is the matching struct before treating them as direct
  mode-dependent fields. Weighted-centroid entries otherwise incorrectly collapse.
- Files: ComposableCameraShotRetainedRowCustomization.h/.cpp,
  SShotEditorParameterPanel.h/.cpp, ComposableCameraShotParameterPanelTests.cpp;
  EditorDesignDoc, TechDoc, ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.RetainedBooleanEnumRows uses real
  native SetValue callbacks and deferred editor-generator ticks across Follow,
  Aim, Lens/Focus and a second Subject. Checks row/native-control identity,
  visibility, weighted-array children, zero scalar source rebuilds and Undo/Redo.
  Existing FollowLookAtParameters/LensFocusSubjectParameters check field coverage;
  PersistentParameterPages checks append, external edit, source swap and history.
- Prevention: keep scalar-dependent presentation in retained Slate attributes,
  not generated-tree topology. Cache condition handles during widget construction.
  Test the native generator tick and actual control identities, not only page wrappers.
- Possible conflicts: scoped to Shot Editor parameter generators. Global Details/
  Advanced customizations, reflection/runtime data, solver evaluation, semantic
  subject/binding actions, transactions and preview gestures keep their behavior.
  Mode changes still alter visible rows by design; source/array/history refreshes
  legitimately rebuild handles. Adding EditConditionHides metadata in future must
  be audited because it can reintroduce native tree topology changes.
- Verification: source/installed UE5.6 SDK and whitespace review only. Per project
  AGENTS.md, compilation and automation must run in Rider/Visual Studio and UE.
  Full compile/editor restart required after header/new-source changes. Run the
  regression plus existing field/persistence/viewport tests, then inspect checkbox
  clicks and enum selection with expanded sections and scrolled parameter pages.
  No shell compilation or automation execution attempted.


## 2026-10-10 - Shot Subjects lack pivot/offset/bounds guides and drag controls

- Symptom / repro: open Create or Edit / Subjects with Guides enabled. Change
  Component, bone pivot, Offset, or BoundsShape. No base/effective-pivot marker,
  offset connection, heading/offset axes or editable bounds faces appear. With
  Manual FOV or zero bounds weight, even the configured bounds box is absent.
  User also requested direct Offset / Manual Bounds editing in Preview.
- History / blast radius: reviewed named-component fallback/cache invalidation,
  hidden engine collision helpers, persistent scalar parameter controls, viewport
  wheel/anchor transaction commits and DPI/aspect hit mapping entries. Audited
  ResolveWorldPoint/ResolveBasisQuat consumers, bounds fit/cache policy, effective
  Section/binding/proxy targets, all handle branches, navigation and Undo/Redo.
- Root cause: the viewport had only a fit-diagnostic bounds pass, gated by
  SolvedFromBoundsFit and positive weight. Subject pivot fields had no drawing
  or input mapping. Duplicating actor/component/bone resolution in editor input
  would risk axes disagreeing with the runtime point and fallback behavior.
- Fix: expose unit-scale ResolvePivotTransform and let ResolveWorldPoint apply
  its existing world/local Offset to that shared frame. Create and Edit / Subjects
  share a view-only guide flag. Foreground PDI draws unoffset actor/component/bone
  pivot, effective pivot, Offset connection, placement heading and configured
  world-aligned bounds. Canvas adds role/space labels, RGB Offset endpoints and
  six yellow ManualExtent face points. Manual FOV/zero-weight bounds are gray;
  positive fit contributors retain green/yellow depth diagnostics. Auto bounds
  refresh only editor effective values and remain read-only; None draws no box.
- Input / lifecycle: projected physical axis motion updates the corresponding
  authored Offset component or nonnegative half-extent. Both faces resize the
  same center-based box symmetrically. Ctrl slows / Shift speeds the gesture.
  Freeze pixels-per-world-unit at start so solver camera motion cannot feed back
  into drag scale. Reuse the viewport's single gesture transaction and guarded
  scalar commit: live preview, one Undo/Redo step, no scalar source rebuild,
  no OnObjectModified broadcast, and cancel clicks with no value change. Weak
  source identities, authored values, resolved actor, count, image rect, page,
  mode and bounds shape reject stale hits/writes. Nearly camera-facing axes are
  drawn disabled. Array capacity grows at bind/structural count changes, not
  paint. Borrow resolved targets without extra Shot/soft-path copies. Labels
  stay inside the constrained camera image. Native render batching is unchanged.
- Files: ComposableCameraTargetInfo.h/.cpp,
  ComposableCameraShotAuthoringRuntimeTests.cpp,
  ComposableCameraShotSubjectGizmoUtils.h,
  ComposableCameraShotAuthoringSession.h, SShotEditorAuthoringPanel.cpp,
  ComposableCameraShotEditorViewportClient.h/.cpp,
  ComposableCameraShotSubjectGizmoTests.cpp; DesignDoc, EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotAuthoring.PivotTransform checks shared
  actor/component/socket frames, unit scale, world/local Offset, missing-bone
  fallback and unchanged outputs on unresolved sources. ComposableCameraSystem.
  ShotEditor.SubjectGizmos checks production PDI output at Manual FOV/zero weight,
  Create/Edit/Guides gates, auto-cache isolation, actual hit/start/write/commit
  paths, local/world axes, all six extent-face signs, zero floor, Undo/Redo,
  no-op/scalar-row persistence, stale page/frame/shape/count/resize, read-only
  preview, and DPI/degenerate-axis math. Existing ComponentPivotAndBounds,
  PersistentParameterPages, RetainedBooleanEnumRows and viewport tests remain
  relevant. Tests reacquire array elements after Undo rather than retaining
  references into serialized/reallocated target storage.
- Prevention: share the runtime pivot frame; keep heading and Offset frames
  distinct. New handle kinds must be audited at every drawing, hit, start, write,
  cursor and teardown branch. Validate the rendered source/space before writes.
  Keep preview-only caches/gizmos separate from authored state and global engine
  collision helper flags. Test full native transactions and retained controls.
- Possible conflicts: Manual FOV/zero-weight boxes now appear only on subject
  pages; fit diagnostics on other pages retain their prior policy. Manual bounds
  use the existing world-aligned center + half-extent format; independent face
  min/max editing would require a separate data-model change. Auto bounds are
  intentionally display-only. Existing solver, runtime bounds-cache scheduling,
  placement-heading rules, reflection layout, binding resolution, engine-helper
  suppression and non-subject anchor/orbit gestures keep their behavior. The new
  public C++ frame helper is not a new reflected field or serialized format.
- Verification: source/consumer and installed UE5.6 SDK review only. Per project
  AGENTS.md, full compile in Rider/Visual Studio and restart UE for headers/new
  sources. Run the two regressions plus related tests inside UE. Manually check
  loaded animated bones, selected components, Section binding/proxy previews,
  mouse capture/drag direction/modifiers, aspect/DPI/resize, Guides, Undo/Redo,
  six visible face handles and parameter values/no flash. Canvas paint/real input
  remain IDE/editor acceptance checks; no shell build or test execution attempted.

## 2026-10-10 - Shot preview read-only input breaks original interaction boundaries

- Symptom / repro: bind an Inline Shot Section, lock it (or make its MovieScene
  read-only), focus Compose/Preview and press editor keyboard shortcuts. The
  viewport consumes all keys. Switch to Inspect and Alt+right-drag: Shot.Roll
  can still change. Lock during an active mouse capture, then release before the
  next Tick: the permission guard can swallow release and leave the transaction open.
- History / blast radius: reviewed read-only Section authoring, persistent scalar
  parameter controls, viewport wheel/anchor commit, captured-wheel transaction,
  guide visibility, camera aspect and Subject gizmo entries. Compared original
  Shot Editor HEAD input/mode/toolbar behavior with the current native viewport;
  audited every Roll start/write/release, mode/source teardown, native keyboard
  routing, reverse solve, session permissions and transaction notifications.
- Root cause: a broad early InputKey return blocked keyboard as well as mouse in
  read-only Compose/Preview. Its Free/Inspect exemption restored navigation but
  also bypassed Roll permissions. Roll start/write and host invalidation lacked
  their own permission/lifetime guards; release ran after the blocking return.
- Fix: restrict that guard to mouse input; retain native keyboard routing and
  Inspect navigation. Validate Roll source lifetime, mode and CanEdit at both
  gesture start and write. Handle captured releases first. Tick closes writers
  after permission changes; invalid hosts cancel Roll before Shot access is cleared.
  Preserve values authored before locking as one scalar commit/Undo step. Correct
  mode tooltips to describe existing controls and remove the unimplemented bone
  context-menu claim. Document the original/new mode and control mapping.
- Files: ComposableCameraShotEditorViewportClient.h/.cpp, SShotEditorRoot.cpp,
  SShotEditorViewport.h, ComposableCameraShotPreviewCompatibilityTests.cpp;
  EditorDesignDoc, TechDoc, ShotBasedKeyframing and ExecutionFlowExamples.
- Regression: ComposableCameraSystem.ShotEditor.PreviewCompatibility exercises
  production Roll start/write/native release and wheel InputKey paths, one-step
  Undo/Redo, no mid-gesture host broadcast, retained native parameter controls,
  Inspect position/optics separation, Reset, reverse solve, HUD/Guides, locked
  Section/read-only MovieScene in all three modes, Preview-mode rejection,
  permission change during capture, immediate release after lock and lost host.
  Existing ViewportValueCommits, OrbitControl and SubjectGizmos remain relevant.
  Native keyboard/camera navigation cannot be covered by the unattached fixture:
  Internal_InputKey constructs a scene view using actual viewport geometry and
  editor mode tools. Check shortcuts, clipboard, native mouse capture and actual
  active-CineCamera rendering manually in an attached UE window (ExecutionFlowExamples
  step 22), including lock-before-Tick release and both preview worlds.
- Prevention: authoring capability must gate every writer, not all viewport input.
  Native inspection never implies permission to change Shot fields. Teardown and
  release must remain reachable after permission/lifetime changes. Test source
  locks across modes and during transactions; permit genuine history refresh.
- Possible conflicts: page-specific Follow/Aim/Subjects guide visibility remains
  intentional. Read-only Inspect Alt+RMB falls through to native navigation rather
  than authoring Roll. Keyboard routes as in the original editor; no new shortcut,
  serialized field, camera class requirement or runtime solve rule is introduced.
- Verification: static source/consumer and installed UE5.6 SDK review only. Per
  project AGENTS.md, full compile in Rider/Visual Studio and restart UE for changed
  headers/new source, then run the regression and attached-window acceptance.
  No shell build, editor launch or automation execution attempted.

## 2026-10-10 - Subject append rebuilds its whole page and has no delete action

- Symptom / repro: open Create or Edit / Subjects and add an empty Subject or
  selected actors. The whole Subjects page flashes once. Existing Subject headers
  have no way to delete a slot, including the last empty or unwanted subject.
- History / blast radius: reviewed SubjectAppend/SectionSubjectAppend, persistent
  scalar pages, Boolean/Enum controls, full-width Subject folding, viewport commit
  and stale Subject gizmo entries. Audited all RefreshSource and Subjects callers,
  Root structural/history refresh, native PropertyRowGenerator SetStructure,
  target-index combos, every Shot target-index field, MoveTarget, binding overrides,
  shared-preset local copies and session/native transaction gates.
- Root cause: Authoring Rebuild replaced both Subjects Box contents wholesale on
  each structural change. Retained parameter-panel objects did not retain their
  parent cards, action row or pickers. Native handle regeneration deferred its
  visual rebuild to a later tick. Subject authoring provided append/reorder/swap,
  but neither a safe removal API nor a visible Delete control.
- Fix: construct each Subjects root/action/list once. SyncSubjects keeps role
  cards and actor/component controls, appends missing cards and removes excess
  tail slots. Rebind native handles and rebuild their fields in the same idle
  Slate tick; do not retain handles into potentially reallocated Targets storage.
  Keep deferred generator refresh elsewhere. Put a fixed native Delete button in
  each primary Subject header, usable while folded. Session RemoveTarget performs
  one transaction, remaps all three anchors and weighted lists plus both basis
  indices; removed direct references become INDEX_NONE, later valid indices shift.
  Drop removed/stale Section overrides and shift surviving bindings. Deleting the
  last slot leaves the existing empty state/Add actions. Read-only or active
  transaction sources refuse deletion. Shared presets and scene object bindings
  are not mutated by removing a Section's local slot.
- Files: ComposableCameraShotTemplates.h/.cpp,
  ComposableCameraShotAuthoringSession.h/.cpp, SShotEditorAuthoringPanel.h/.cpp,
  SShotEditorParameterPanel.h/.cpp, ComposableCameraShotAuthoringTests.cpp,
  ComposableCameraShotParameterPanelTests.cpp; EditorDesignDoc, TechDoc,
  ShotBasedKeyframing and ExecutionFlowExamples.
- Regressions: ComposableCameraSystem.ShotEditor.SubjectCollection activates the
  production Add/Delete buttons using native keyboard acceptance, checks both
  Create/Edit root/card/action identity and fold state, same-tick handle rebuild,
  native writes after storage/index changes, Undo/Redo, last deletion and re-add.
  ComposableCameraSystem.ShotAuthoring.SubjectRemoval checks first/middle/last
  slots, surviving identities/weights, Placement/Aim/Focus anchors, primary and
  secondary bases, Inline and AssetReference binding remaps, shared-preset
  isolation, complete one-step history and locked/invalid/active-transaction gates.
  SubjectLayout, SubjectAppend, SectionSubjectAppend, PersistentParameterPages,
  RetainedBooleanEnumRows and SubjectGizmos remain relevant.
- Prevention: stable page objects are insufficient if structural refresh replaces
  their whole content. Retain independent action/card/scroll containers, but
  regenerate handles before reading relocated storage. Test real buttons and
  shifted native field writes, not only arrays or page-build counters. Every
  collection deletion must audit all identity-index consumers and history.
- Possible conflicts: card expansion belongs to role/index as before; removing
  a middle identity shifts later data into retained role cards. References to
  a deleted subject intentionally become unresolved, allowing explicit reassignment.
  Weighted membership drops only the deleted identity. Scene bindings may be
  shared by other tracks and keep their own lifecycle. This changes only editor
  authoring APIs/UX; runtime data layout, camera solve and serialized enums stay
  unchanged. Native handles still refresh on real source/collection/history edits.
- Verification: static source/consumer and installed UE5.6 Slate/PropertyEditor
  SDK checks only. Project AGENTS.md requires full Rider/Visual Studio compile,
  UE restart for changed headers, editor automation and manual append/delete
  checks across scroll/fold/DPI, Inline/local overrides and Undo/Redo. No shell
  build, editor launch or automation execution attempted.

## 2026-10-10 - Subject subsection arrows and captions have different vertical alignment

- Symptom / repro: open Create or Edit / Subjects. Compare the triangle and title
  on Component / pivot, Pivot / orientation, Framing bounds / weight and Preview
  model. Captions sit above the centered native arrows, including folded groups.
- History / blast radius: reviewed the earlier full-width Subject layout/folding,
  retained collection cards and action alignment entries. Audited both consumers
  of SubsectionHeader, native/generated Subject headers and the installed UE5.6
  SExpandableArea::ConstructHeaderWidget layout. Primary role headers and nested
  property rows have separate construction paths.
- Root cause: SubsectionHeader added a 24-unit minimum-height SBox with symmetric
  padding but retained its default Fill vertical alignment. SExpandableArea
  centers the arrow and that box, while the stretched inner STextBlock lays out
  its glyphs near the top. Centered outer geometries do not center the line itself.
- Fix: set the shared title SBox to VAlign_Center. Its text keeps the desired line
  height and centers against the arrow. Both authoring pages and all four groups
  receive the same fix without offsets, custom arrows or rebuilding their controls.
- Files: Widgets/ComposableCameraShotEditorStyle.h,
  Tests/ComposableCameraShotParameterPanelTests.cpp, EditorDesignDoc.md,
  TechDoc.md and this BugLog.md (all under the verified UE5.6 plugin root).
- Regression: ComposableCameraSystem.ShotEditor.SubjectHeaderAlignment arranges
  the real four subsections in Create and Edit, expanded/collapsed, at 300/1200
  logical widths and 100/150/200 percent scales. It compares the native arrow/title
  centers and requires intrinsic text height so a stretched box cannot pass.
  SubjectLayout and SubjectCollection retain width/folding/refresh coverage.
- Prevention: center the line inside minimum-height containers, not just the
  outer header. Geometry regressions must check intrinsic line height as well
  as center coordinates; defer raster/text optics confirmation to attached UE.
- Possible conflicts: affects only the shared Subject subsection label helper.
  Primary gray role headers, native property editors, fold state, transactions,
  runtime/serialization, camera solving and viewport guides retain their behavior.
- Verification: static source/consumer and installed Slate SDK review only.
  Per project AGENTS.md, compile in Rider/Visual Studio and restart UE for this
  inline header change. Run SubjectHeaderAlignment, then inspect all four headers
  in both pages, open/closed and at the editor's DPI. No shell build or test run.

## 2026-10-11 - Subject Delete caption clips inside its fixed header button

- Symptom / repro: open Create or Edit / Subjects with two slots. Subject B's
  header shows a cropped Delete caption. Repeat with narrow/wide parameter panes,
  folded/open cards and different editor DPI settings.
- History / blast radius: reviewed retained Subject collection/deletion, full-width
  folding, action geometry and subsection alignment entries. Audited SubjectCard,
  RemoveSubject tags, native SButton content/style padding, both page consumers,
  SubjectCollection automation and Subject guide/Orbit drawing consumers.
- Root cause: the header used a 60 x 22 button with default native text styling.
  Desired caption size plus content and native style padding exceeded its fixed
  space, so text was cropped. Matching the button's outer size alone does not
  guarantee the content fits.
- Fix: replace the caption with the native trash icon, centered in a 28 x 24
  button with four-unit content padding and no extra normal/pressed style padding.
  Keep the tooltip, action tag, permission gates and removal transaction. Per the
  accompanying UX request, remove the separate Follow/AnchorOrbit 3D center-point
  renderer; keep the lower-left Canvas globe and Subject-page pivot guides.
- Files: Widgets/SShotEditorAuthoringPanel.cpp,
  Editors/ComposableCameraShotEditorViewportClient.cpp/.h,
  Tests/ComposableCameraShotParameterPanelTests.cpp,
  Tests/ComposableCameraShotSubjectGizmoTests.cpp; EditorDesignDoc.md, TechDoc.md,
  ShotBasedKeyframing.md, ExecutionFlowExamples.md and this BugLog.md.
- Regressions: ComposableCameraSystem.ShotEditor.SubjectDeleteIcon arranges both
  real Subject A/B headers in Create/Edit at 280/1200 logical widths, folded/open,
  and 100/150/200 percent scale. It checks a nonempty intrinsic-size icon, full
  containment/centering and sufficient button allocation, without caption text.
  SubjectCollection still activates the same real removal buttons and checks
  deletion, Undo/Redo and retained cards. SubjectGizmos now exercises production
  3D Draw against native viewport primitives for SingleTarget/component/local
  offset, weighted and fixed anchors in Compose/Inspect, requiring no added Orbit
  center point while the Canvas globe remains available.
- Prevention: inspect actual arranged content and combined native/content padding
  in fixed buttons. Compact icon actions need descriptive tooltips and tests
  across folding, pane width and DPI, plus existing action/history coverage.
- Possible conflicts: visual changes affect both authoring pages only. Deletion
  index/binding remapping, transactions, fold state, runtime layout/serialization
  and camera solve stay intact. Subject-page pivots, Follow screen handles,
  Canvas Orbit controls and bounds-fit diagnostics retain their independent gates.
- Verification: static consumer/source and installed UE5.6 Slate SDK checks only.
  Per project AGENTS.md, full Rider/Visual Studio compile and editor restart are
  required for the changed viewport header. Run SubjectDeleteIcon,
  SubjectCollection, SubjectGizmos and OrbitControl in editor; inspect the tooltip,
  deletion and absent 3D center point. No shell build/editor/test launch attempted.

## 2026-10-11 - Failed Shot preview can look like a successfully solved view

- Symptom / repro: open an isolated Shot in Compose with a valid pose, then set
  its used Follow/Aim anchor to an invalid subject slot or unresolved actor/
  explicit component. The solver returns invalid and keeps the previous view;
  HUD may be off and the unified status bar has no forward-solve reason. A
  designer can mistake the retained image for the current composition.
- History / blast radius: reviewed live-optics-on-pose-failure, mode/read-only
  compatibility, persistent scalar rows, Subject collection identity, and
  HUD/Orbit layout entries. Audited native/standalone preview, effective Section
  bindings, source teardown, Free-exit priority, parameter rows, navigation,
  splitter callbacks and config ownership. Runtime solve rules remain intact.
- Root cause: solve validity only controls camera writes. The status bar handles
  source liveness and reverse solve, but does not receive forward-preview status.
- Fix: add allocation-free editor diagnostics from the resolved preview Shot and
  actual standalone solve result. Report the affected subject/anchor and retained
  pose; identify basis/focus fallback, missing framing bounds and lens limits.
  Native final output does not claim held standalone pose or interpret its
  blended/patched FOV as a source clamp. Parameter navigation expands, highlights
  and scrolls retained rows with gesture guards and no Shot write. Source swaps
  clear diagnostics; source refresh clears row highlighting.
- Review finding / fix: publishing warning visibility during a numeric/gizmo
  gesture would resize the camera image and invalidate captured guide geometry.
  Cache UI diagnostics only between gestures; disable navigation when cached
  text and current preview status differ. ActionableDiagnostics exercises warning
  appearance and recovery through the real root during a session transaction.
- Companion requested improvement: restore user/project splitter, task/subtab,
  Subject/native folds and HUD/Guides from GEditorPerProjectIni. Config changes
  remain outside Shot transactions; cache writes occur on actions, disk flush
  occurs on root teardown. Defaults/ranges validate persisted values.
- Files: editor Diagnostics.h/.cpp; ShotEditorViewportClient.h/.cpp;
  SShotEditorViewport.h/.cpp; SShotEditorRoot.h/.cpp;
  SShotEditorAuthoringPanel.h/.cpp; SShotEditorParameterPanel.h/.cpp;
  ShotEditorLayoutState.h, ShotEditorStatusBarUtils.h, SShotEditorPreviewLayout.h;
  ShotWorkspaceTests.cpp and ShotParameterPanelTests.cpp; EditorDesignDoc,
  TechDoc, ShotBasedKeyframing and ExecutionFlowExamples.
- Regression tests: ComposableCameraSystem.ShotEditor.ActionableDiagnostics
  covers production failed/native previews, held pose/live lens, unused and
  partially resolved weighted subjects, lens limits, status priority and
  gesture-safe retained controls. WorkspacePersistence covers isolated config,
  invalid settings, native splitter callbacks and actual widget recreation for
  page/Subject/native folds. Fixtures do not modify user preference files.
- Prevention: retained-view fallback needs visible provenance and reason. Test
  native final output separately from source solve intent; ignored fields and
  partially resolving weighted anchors must not become false failures. Keep
  view preferences out of shared assets, source transactions and evaluation Tick.
- Possible conflicts: no runtime/reflection layout, solver, Section-local preset
  ownership, binding indices or Undo semantics change. Status reports one highest
  priority preview issue; correcting it reveals the next. Native output's lens
  limit diagnostics require standalone preview because final optics may be patched.
- Verification: source/consumer and installed UE5.6 Slate/config API review only.
  Full Rider/Visual Studio compile and editor restart required for changed headers.
  Run ActionableDiagnostics and WorkspacePersistence in editor, then attached-window
  checks in ExecutionFlowExamples steps 23/24. No shell build/editor/test launch.

## 2026-10-11 - Shot Editor Slate arguments emit C5038

- Symptom / repro: compile the UE5.6 editor module in Rider/Visual Studio after
  adding workspace persistence. Both authoring and parameter panel FArguments
  emit C5038, repeated across unity translation units.
- History / blast radius: reviewed the workspace-persistence entry above and
  audited Shot Editor Slate argument declarations and widget/test constructors.
  Only these two explicit initializer lists disagree with declaration order.
- Root cause: PersistViewState was declared before existing arguments, but its
  initializer was appended after NotifyHook / SubjectIndex. C++ initializes
  members in declaration order regardless of initializer-list order.
- Fix / files: move _PersistViewState(false) first in
  SShotEditorAuthoringPanel.h and SShotEditorParameterPanel.h. Default values,
  widget behavior, serialized state and runtime code are unchanged. Record the
  ordering rule in TechDoc.md.
- Regression verification / blocker: C5038 is a compiler diagnostic; a runtime
  automation test cannot observe the ordering of these independent defaults.
  Existing ComposableCameraSystem.ShotEditor.WorkspacePersistence fixtures
  instantiate the affected widgets. Full IDE compilation must confirm both
  headers produce no C5038; shell compilation is prohibited by project rules.
- Prevention: whenever a Slate argument is inserted, update its initializer
  position to match the macro declaration order and inspect compiler warnings.
- Possible conflicts: none with parameter values, persistence, Shot transactions
  or runtime evaluation; this changes initialization-list spelling only.
- Verification: source-order audit and git diff whitespace check. IDE compile
  pending; restart the editor for changed headers per project AGENTS.md.

## 2026-10-11 - Subject index pickers omit LevelSequence and preview-only names

- Symptom / repro: in a LevelSequence Shot Section, add two Subjects and assign
  sequence actors, then open Follow / Follow anchor or Orbit Basis Actor Index.
  Preview resolves both actors, but selected labels and menu entries display
  numeric indices with (unset). Preview-model-only Subjects have the same issue.
- History / blast radius: reviewed the native Follow/Aim authoring, persistent
  parameter rows, Subject collection/remapping and Section-local preset entries.
  Audited all shared target-index helper callers, retained/global customizations,
  session binding creation, normal Section Details and preview resolution.
- Root cause: the shared label formatter reads only Target.Actor. Section
  assignment intentionally clears this field and stores actor identity in
  TargetActorOverrides; preview-only identity lives in EditorPreviewMesh. Raw
  struct parameter generators also lack the Section outer-object context.
- Fix: pass the correct weak source host from each retained customization
  factory to index controls, including weighted-centroid entries. Format index,
  Subject A/B/N role and identity. Section binding names take precedence and do
  not require a live Spawnable. Cross-sequence names use resolved sequence IDs.
  Standalone labels retain actor/path naming and add preview-mesh fallback.
  Empty roles remain distinct; invalid indices/deleted bindings stay explicit.
- Files: ShotTargetIndexCombo.h/.cpp, ShotRetainedRowCustomization.h/.cpp,
  SShotEditorParameterPanel.cpp, ShotSubjectLabelTests.cpp; EditorDesignDoc,
  TechDoc and ExecutionFlowExamples.
- Regression test: ComposableCameraSystem.ShotEditor.SubjectIndexLabels checks
  production Follow/Basis/Aim/Focus and weighted controls, actual menu labels,
  inactive Spawnable metadata, binding rename, source rebind, normal Details
  outer-object discovery, unloaded actor/preview names, empty roles, newly
  appended Subjects and invalid/deleted references. Shot actor fields and
  binding identity stay unchanged by label reads.
- Prevention: display adapters must use effective source identity, not only
  serialized placeholder fields. Supply source context explicitly for struct
  generators; do not borrow a different open editor's global host. Keep authored
  binding metadata independent of the live actor's spawn lifetime.
- Possible conflicts: names only; indices, selection writes, serialization,
  Section-local overrides, solver behavior and Undo semantics stay unchanged.
  Cross-sequence binding metadata needs its owning open Sequencer hierarchy;
  absent hierarchy shows unresolved binding rather than a wrong local name.
- Verification: source/consumer and installed UE5.6 PropertyEditor/Sequencer API
  audit plus whitespace checks. IDE compilation and editor automation pending.
  Restart the editor, build in Rider/Visual Studio, run SubjectIndexLabels and
  manual ExecutionFlowExamples step 25. No shell build/editor/test launch.

## 2026-10-11 - Subject label regression uses object access on a shared session

- Symptom / repro: compile the UE5.6 editor module in Rider/Visual Studio with
  ShotSubjectLabelTests.cpp enabled. The Subject append assertion emits C2039
  for AddTarget and a cascading C2661 for TestTrue.
- History / blast radius: reviewed the Subject index naming entry above and
  audited the session declaration and AddTarget consumers in widgets and tests.
  Other tests use stack sessions with dot access; this fixture uses MakeShared.
- Root cause: Session is a TSharedRef<FComposableCameraShotAuthoringSession>,
  but the append assertion called Session.AddTarget instead of Session->AddTarget.
  The invalid second argument also causes the TestTrue overload diagnostic.
- Fix / files: correct the member access operator in
  Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraShotSubjectLabelTests.cpp;
  record this entry in Docs/BugLog.md. No production API or behavior changes.
- Regression test: ComposableCameraSystem.ShotEditor.SubjectIndexLabels retains
  the production-session append assertion and the newly appended Subject label
  check. IDE compilation verifies the operator; run the test in the editor to
  verify append and label behavior. A runtime test cannot observe a compile error.
- Prevention: check each fixture's session declaration before reusing calls from
  stack-session tests; compile the complete editor test module in the IDE.
- Possible conflicts: none with runtime evaluation, binding identity, Subject
  indices or serialization; this correction only enables the existing test.
- Verification: source-access audit and whitespace checks only. IDE compile and
  editor automation pending; shell build/editor/test launch prohibited.

## 2026-10-11 - Section Subject actor dropdown omits Sequencer Spawnables

- Symptom / repro: open LevelSequence, edit one of its Shot Sections, add a
  Subject and open its Actor dropdown. Sequence Spawnables are absent; outside
  their active range no live actor exists, so a world-only list cannot pick them.
- History / blast radius: reviewed Subject append, Section-local preset,
  Spawnable lifetime and Subject index naming entries. Audited SubjectCard on
  both Create/Edit pages, session assignment/resolution/transactions, existing
  Section Bind Target Actors, runtime override evaluation and native UE5.6
  PropertyEditor and MovieScene binding-class APIs.
- Root cause: SubjectCard uses SObjectPropertyEntryBox's native Actor menu.
  It calls MakeActorPickerWithMenu without ShowTransient, whose default is false.
  Spawnable instances are transient; inactive bindings have no instance at all.
  Subject assignment only accepted live actors even though runtime already
  resolves Section TargetActorOverrides by MovieScene object binding ID.
- Fix: use a Section binding-aware Subject picker. List only Actor bindings in
  the host sequence using GetBoundObjectClass, including custom Spawnables. Store
  local relative IDs without spawning, copying template actors into Shot data or
  creating Possessables. Preserve authored pivot/bounds/preview settings; names
  come from binding metadata. Retain native Level actor selection as a submenu
  and standalone Actor entry boxes. Guard source switches, locks, invalid classes
  and active transactions; assignment/Clear uses one Section-local Undo step.
- Files: ShotAuthoringSession.h/.cpp, SShotEditorAuthoringPanel.cpp,
  new SShotEditorSubjectPicker.h/.cpp and ShotSubjectBindingPickerTests.cpp;
  EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and BugLog.md.
- Regression test: ComposableCameraSystem.ShotEditor.SubjectBindingPicker checks
  actual Create/Edit card menus, inactive legacy/custom Spawnables, Possessables,
  component exclusion, retained/renamed/deleted labels, local binding identity,
  no new bindings or actor references, preserved settings, local preset isolation,
  Undo/Redo, Clear, locks, invalid GUIDs, active gestures and stale-source menus.
- Prevention: sequence Actor identity comes from binding metadata, not from
  currently spawned world actors. Revalidate bindings when a menu action executes;
  menus must retain their owning Section context and weak widget/session lifetimes.
- Possible conflicts: runtime/serialization unchanged; existing preset ownership,
  binding indices and live actor preflight are preserved. The binding menu lists
  the Section's own sequence; nested Sections use local IDs. Existing cross-sequence
  selections still display via their owning hierarchy. Picking a different binding
  preserves authored component/bone names, which may need adjustment for that actor.
- Verification: installed UE5.6 API/source audit and whitespace checks only.
  Full Rider/Visual Studio compile, editor restart and SubjectBindingPicker run
  required. Manual integration checks in ExecutionFlowExamples step 26 cover
  active/inactive Spawnable lifetimes, nested focus, live preview and save/reload.
  No shell build/editor/test launch; no compile/test success claimed.

## 2026-10-11 - Subject binding test fails to link UniversalObjectLocator

- Symptom: Editor DLL link fails with LNK2019 for
  FUniversalObjectLocator's constructor and FUniversalObjectLocatorFragment's
  destructor, followed by LNK1120.
- Trigger / repro: compile the UE5.6 Editor target in Rider or Visual Studio
  with ComposableCameraShotSubjectBindingPickerTests.cpp enabled; its custom
  Spawnable fixture calls FMovieSceneBindingReferences::AddBinding(Guid, Binding).
- History / blast radius: reviewed the prior GameplayTags linker dependency
  bug and Subject binding picker entry. Audited all binding-reference consumers
  and the Editor Build.cs against installed UE5.6 headers and module exports.
- Why it happens / root cause: this MovieScene overload is inline and constructs
  an empty FUniversalObjectLocator in the calling module. Its constructor and
  fragment destructor belong to UniversalObjectLocator, which the Editor module
  did not declare as a direct dependency. Header visibility did not supply the
  required import library.
- Fix / touched files: add UniversalObjectLocator to private dependencies in
  ComposableCameraSystemEditor.Build.cs; update TechDoc.md and BugLog.md.
- Regression-test name: ComposableCameraSystem.ShotEditor.SubjectBindingPicker
  already exercises the exact inline helper through its custom Spawnable fixture.
- Test blocker / required verification: a failed DLL link prevents automation
  from loading, so a runtime test cannot independently assert this link failure.
  Close Unreal Editor, compile the Editor target fully in Rider or Visual Studio,
  reopen and run SubjectBindingPicker. No shell build or successful link claimed.
- Prevention: inspect inline wrappers as well as explicit API calls for exported
  constructors/destructors; declare their owning modules in the caller's Build.cs.
- Possible conflicts: dependency is Editor-private; runtime evaluation, asset
  serialization and Subject binding behavior remain unchanged. No dependency cycle
  introduced; UniversalObjectLocator is already a MovieScene dependency.

### 2026-10-12 — Camera Instance prototype: duplicated dynamic channels

- Symptom / trigger: source review found that duplicating a newly keyed Camera
  Instance Track could copy channel storage without rebuilding its channel proxy.
  Timeline key/curve display and MoveSection would then see the constructor's
  empty proxy. This was caught during implementation, not reported from a build.
- Root cause: a dynamically sized channel array used a constructor-created static
  proxy. UObject duplication copies reflected data after construction; channel
  addresses must be rebuilt from the destination's copied array.
- Fix / touched files: MovieSceneComposableCameraInstanceSection.h/.cpp now use
  Dynamic proxy lifetime and override CacheChannelProxy. AddKey rebuilds after
  array changes; load and Undo rebuild too. ComposableCameraInstanceTests.cpp
  covers track duplication and moving native channels. TechDoc records the rule.
- Regression tests: ComposableCameraSystem.CameraInstance.DuplicateOwnsData and
  ComposableCameraSystem.CameraInstance.NativeChannels.
- Verification: tests added, not executed. Required: close Editor, compile in
  Rider/Visual Studio, run CameraInstance.*, then duplicate a keyed Track, move
  its Section, and check that the original's keys remain unchanged.
- Prevention: use a dynamic proxy for array-backed channels; test duplication as
  well as save/load and Undo. Do not cache channel pointers across reallocation.
- Possible conflicts: new instance Section only. Legacy ShotSection, PatchSection
  and actor-component property tracks keep their existing proxy behavior.

## 2026-10-12 - ShotAsset drop is consumed by two Sequencer editors

- Symptom: dragging a ShotAsset stops the debugger at Sequencer.cpp:6020 in
  FSequencer::OnHandleAssetDropped, check(!bWasConsumed), with bWasConsumed true.
  The user supplied a screenshot showing a successful build before the drop.
- Trigger / repro: open an editable LevelSequence, select/target an existing
  ComposableCameraLevelSequenceActor or ShotActor binding, and drop a ShotAsset.
  InstanceTrackEditor creates a root instance and returns true; the old
  ShotTrackEditor can then append an AssetReference Section and return true too.
- History / blast radius: reviewed the preceding instance-channel duplication,
  Subject binding and legacy Section authoring entries. Audited all CCS
  HandleAssetAdded overrides, registration, Patch subclass filtering, and the
  installed UE5.6 dispatcher. Legacy menu/+Section consumers still use their
  existing creation helper; runtime evaluation and assets require no migration.
- Root cause: the initial integration assumed registering the Instance editor
  first made it the exclusive handler. UE does not stop after the first true
  result; it asserts on a second consumer. Both handlers accepted the same Shot
  class when a valid LSActor binding was supplied.
- Fix: remove the legacy ShotTrackEditor HandleAssetAdded override, inheriting
  the base false result. Retain legacy editing, menus, Section creation, and
  binding callbacks. Document InstanceTrackEditor as the sole Shot/CameraType
  drop consumer, with Patch subclasses delegated exclusively to PatchTrackEditor.
- Touched files: ComposableCameraShotTrackEditor.h/.cpp,
  ComposableCameraInstanceTrackEditor.cpp (contract comment),
  ComposableCameraInstanceTests.cpp, EditorDesignDoc.md, TechDoc.md,
  ExecutionFlowExamples.md and BugLog.md.
- Regression test: ComposableCameraSystem.CameraInstance.AssetDropOwnership.
  Creates an isolated Sequencer, obtains the registered track editors and calls
  their real handlers. Checks legacy rejection for empty, LSActor, ShotActor and
  inactive Spawnable targets, preservation of existing Sections/configuration,
  no unwanted legacy tracks/bindings, and Instance editor Patch rejection.
- Verification: installed-engine source audit and static diff checks only.
  Regression test added, not run. Stop the debugger, close UE, rebuild in
  Rider/Visual Studio, run AssetDropOwnership, then repeat actual successful
  drops with an LSActor selected/targeted. Check one new instance per drop and
  no extra legacy Section. Do not disable the engine assertion to pass the test.
- Prevention: audit all registered consumers when introducing a replacement
  asset workflow. Test targeted drops as well as the no-selection/blank case;
  registration order is not a consumption policy.
- Possible conflicts: legacy drag-to-append intentionally routes to a new root
  instance under the agreed one-instance-per-Track workflow. Existing legacy
  assets, track evaluation, explicit +Section authoring and Patch drops remain.


## 2026-10-12 - Camera Instance lacks native hierarchy and Shot Editor authoring

- Symptom / repro: drop a ShotAsset, then compare its Sequencer hierarchy with
  CineCameraActor. The prototype exposes a root Instance Track plus an output
  folder; double-click opens base Details instead of Shot Editor preview. Native
  parameter Track/Section insertion and sampled authoring are unavailable.
- History / blast radius: reviewed the dynamic channel duplication and duplicate
  asset-drop-handler entries, Subject binding picker/identity work, and existing
  authoring-session gesture rules. Audited root-Track presence checks, all instance
  output ownership users, Section channel proxies, Shot Editor host dispatch,
  parameter/Subject widgets and native UE5.6 Edit/Add/KeyFrame/Nav columns.
- Root cause: the first integration ended at a root-track scaffold and a base
  Details window. The authoring session only adapted legacy Shot Sections/assets;
  it had no instance sample, binding or output-camera adapter. Separately, channel
  sampling needed to restore defaults when independent parameter lanes have gaps.
- Fix: use the managed output binding as the Shot-named native root, with one
  Activation/configuration Track and sibling per-input parameter Tracks. Preserve
  native channels/value editors/key controls/curves. Upgrade prototype hierarchy
  transactionally and transfer prototype parameter curves by value on insertion.
  Open composition and ordinary CameraType instances in the common Shot Editor;
  sample current time, persist binding IDs, preview the managed camera, and write
  changed fields through one shared adapter. Auto Key preserves base defaults;
  manual animated edits stay pending until native key insertion. Key capture must
  tolerate the engine calling Section.Modify before reading external values.
  Output adoption/deletion follows native binding duplication/deletion; old Shot
  menus do not add a competing legacy evaluator to a managed binding.
- Touched files: runtime MovieSceneComposableCameraInstanceParameterTrack.h/.cpp
  (new), InstanceTrack.h/.cpp, InstanceSection.h/.cpp and InstanceTrackInstance.h/.cpp;
  editor ComposableCameraInstanceEditorSession.h/.cpp (new), InstanceTrackEditor.h/.cpp,
  InstanceOutput.cpp, ShotAuthoringSession.h/.cpp, ShotEditor.h/.cpp, ShotEditorRoot.h/.cpp,
  ShotEditorViewportClient.cpp, SShotEditorSubjectPicker.cpp, ShotTrackEditor.cpp,
  ComposableCameraSystemEditorModule.cpp; ComposableCameraInstanceAuthoringTests.cpp
  (new); DesignDoc.md, EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md,
  ShotBasedKeyframing.md and this log.
- Regression tests: ComposableCameraSystem.CameraInstance.NativeHierarchy,
  SampledEditing and GenericEditor. Cover binding/parameter ownership, subframes,
  gaps/muting, prototype curve transfer and destination-lane Section paste,
  preset/default preservation, sampled reopen, Auto Key/manual pending policy,
  inactive Subject binding restoration,
  generic capabilities and generic parameter keying. Existing CameraInstance.*
  and ShotEditor.* remain required, especially AssetDropOwnership.
- Verification / blocker: source/API review and diff whitespace checks only.
  Project rules require IDE compilation and prohibit launching automation here.
  Close UE, rebuild in Rider/VS (new reflected Track type/header changes), then
  run the tests in-editor. Manually test successful drops, native + controls and
  key capture, two independent instances, Subject despawn/respawn, duplicate/delete
  binding with Undo/Redo, save/reopen, nested Sequence playback and MRQ.
- Prevention: distinguish the user-visible object binding from the storage Track;
  test opening the real authoring-session adapter and native parameter controls,
  not only serialization/evaluation helpers. Audit both root and bound Track
  membership. Never use registration order as asset-drop ownership.
- Possible conflicts: new instances intentionally exclude the old Shot Track menu
  on their binding, while existing legacy Shot Sections/assets/Patch workflow stay
  supported. Whole-instance duplication means duplicating the top binding, so its
  parameter lanes and output travel together. Locked/user Cuts are preserved.
  Draft dragging, cross-sequence picker and generic seek-history reset remain
  separate pending work; this change does not claim MRQ/order verification.

## 2026-10-12 - Camera Instance breadcrumb fails UE5.6 compilation

- Symptom / trigger: compile the UE5_6 Editor DebugGame target in Rider/Visual
  Studio after the native Camera Instance hierarchy change. SShotEditorRoot.cpp
  reports C2662 at GetObjectDisplayName; ComposableCameraInstanceData.cpp also
  reports C4996 for direct FProperty::ElementSize access.
- Why / root cause: BuildHostContextChain unnecessarily inferred const UMovieScene*
  from GetTypedOuter, but UE5.6 GetObjectDisplayName is non-const. Reflection field
  gathering used a deprecated data member instead of its supported accessor.
- History / blast radius: reviewed native hierarchy and prior UE5.6 compile/API
  bug entries. Audited every plugin GetObjectDisplayName call and ElementSize
  access, plus GatherFields consumers. Other binding label call sites already
  use mutable Scene pointers; the integer-width filtering rule is unchanged.
- Fix / touched files: SShotEditorRoot.cpp retains UMovieScene* for the label
  query; ComposableCameraInstanceData.cpp uses GetElementSize(). TechDoc.md
  records both API requirements; this log records the compile regression.
- Regression check: UE56.CameraInstance.EditorCompile (manual IDE compile).
  No new runtime automation test: these diagnostics occur before a test binary
  can run, so runtime assertions cannot observe this failure. Compile the same
  Editor DebugGame target in Rider/VS; confirm C2662 and this C4996 are absent.
  Then open an LS instance in Shot Editor and verify its breadcrumb shows the
  Sequence and binding names. Existing CameraInstance.GenericDefaultsAndInputs
  and NativeChannels cover the unchanged reflected-field behavior.
- Verification / blocker: checked installed UE5.6.1 header signatures and plugin
  call sites. IDE compilation and runtime checks remain pending; project rules
  prohibit shell builds and editor/test launches.
- Prevention: verify const qualification against the installed engine API and
  use reflection accessors; do not use const_cast or suppress deprecation warnings.
- Possible conflicts: none expected; no public API, reflected layout, animation,
  binding identity, legacy Shot or output-camera lifecycle changes.

## 2026-10-12 - Scrubbing Camera Instance rebuilds Shot Editor every sample

- Symptom / trigger: drop a ShotAsset into LS, open its instance in Shot Editor,
  then drag the Sequencer playhead with Shot Editor visible. Parameter UI refreshes
  repeatedly and scrubbing becomes very slow.
- Why / root cause: InstanceEditorSession::Refresh returned true for both time and
  source changes. ShotAuthoringSession::Tick forwarded every true result as
  OnChanged(true), causing Root to reset Details and refresh all parameter pages.
  Refresh also copied configuration/bags/Subject arrays and gathered reflected
  fields on every time change, invalidating the storage that native handles use.
- History / blast radius: reviewed PersistentParameterPages (2026-10-09), retained
  Boolean/Enum rows (2026-10-10), Subject collection refresh, and Camera Instance
  native hierarchy/manual-key tests. Audited Refresh callers, Root refresh routing,
  parameter-generator ticks, Commit/baseline/pending-key consumers, generic bag
  storage, Subject resolution and the managed-camera viewport preview path.
- Fix: distinguish None/Values/Source refresh results. Time-only samples restore
  cached authored defaults, evaluate channels and update baseline numbers in place;
  they do not copy configuration, gather reflected fields or request structural UI
  refresh. Source changes rebuild caches and handles. Commits rebuild caches after
  possible collection/bag changes while preserving pending manual values and base
  defaults. The viewport continues reading the evaluated managed output.
- Touched files: ComposableCameraInstanceEditorSession.h/.cpp,
  ComposableCameraShotAuthoringSession.cpp, ComposableCameraInstanceAuthoringTests.cpp,
  SShotEditorRoot.h and SShotEditorParameterPanel.h (test access only), DesignDoc.md,
  EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log.
- Regression tests: ComposableCameraSystem.CameraInstance.ScrubRetainsControls
  exercises real Root refresh routing and deferred native generators; verifies
  forward/reverse sampled values, native row/handle retention, Subject storage and
  binding retention, gap defaults, pending manual-key discard, structural append,
  Undo/Redo. GenericEditor additionally checks stable property-bag memory and zero
  structural notifications while seeking. Existing SampledEditing covers Auto Key
  and default preservation after commits.
- Verification / blocker: source/API review only; IDE compilation and tests remain
  pending under the project's no-shell-build rule. Close UE, compile in Rider/VS,
  restart, run the above tests, then scrub the same LS with Shot Editor open.
  Compare open/closed Shot Editor responsiveness; verify values/preview still
  follow time and scroll/fold state stays stable. No measured timing claim yet.
- Prevention: a time change is value sampling, not property-tree invalidation.
  Test real native controls across deferred ticks, not only sampled data. Cached
  addresses must be refreshed after commits/source changes, before another seek.
- Possible conflicts: real source/Undo/collection changes remain conservative
  structural refreshes; Subject actor replacement retains existing picker refresh.
  No serialization, runtime evaluator, Camera Cuts or legacy Shot behavior changes.

## 2026-10-12 - Manual Camera Instance keys assert while Auto Key works

- Symptom / trigger: with Auto Key off, edit Manual FOV in an LS instance's Shot
  Editor, then press the native Manual FOV key button. Rider breaks and the pending
  value is not keyed; Auto Key succeeds. UE5_6.log records ensure(System) in
  BuiltInChannelEditors.cpp:164; the reported nearby line 185 checks the channel
  index/property definition in that same property-interrogation branch.
- Why / root cause: numeric external-value metadata supplied OnGetExternalValue
  but omitted OnGetCurrentValueAndWeight. Native AddOrUpdateKey therefore imported
  the custom Track into the property blender. Parameter Sections intentionally
  have no property entities, so its instantiator/property definition is absent.
  Continuing after the ensure leaves the old curve value as the value to key.
  Auto Key calls the channel insertion helper directly and never enters this path.
- History / blast radius: reviewed pending-value signature gating, dynamic channel
  duplication, native hierarchy and scrub-retention entries. Audited native IKeyArea
  dispatch, BuiltInChannelEditors numeric recomposition, channel metadata consumers,
  editor delegate lifetime, pending values, duplicated proxies and Auto Key. Read
  UE5.6 Control Rig's paired external/current-value callbacks as an API reference.
- Fix / touched files: MovieSceneComposableCameraInstanceSection.cpp supplies the
  existing Section curve sample and unit weight for numeric native keying. It uses
  weak Section/input identity so channel array moves cannot leave captured pointers.
  ComposableCameraInstanceAuthoringTests.cpp adds real native-path coverage; editor,
  tech and execution-flow docs plus this log record the contract.
- Regression test: ComposableCameraSystem.CameraInstance.NativeManualKey binds a
  live managed output in an isolated World, asserts it resolves, then calls the
  native MovieSceneTools AddOrUpdateKey with channel metadata after Section.Modify.
  Checks first key, existing-curve edits, same-time replacement, Undo/Redo, exact
  pending values, preserved defaults and subsequent Auto Key. Prior pending-value
  tests alone did not exercise native numeric recomposition and missed this bug.
- Verification / blocker: source/API and static review only; test not executed.
  Close UE, compile in Rider/VS, reopen and run NativeManualKey/SampledEditing.
  Manually modify FOV with Auto Key off and click its native key button at two
  times; verify no debugger break and scrub restores both values.
- Prevention: test native channel-editor entry points with a real resolved object,
  not only channel insertion or external-value lookup. Custom numeric evaluators
  must implement the complete external-value/recomposition contract.
- Possible conflicts: callback applies only to Camera Instance numeric channels,
  including prototype channels. No engine changes/assert suppression; integer/bool,
  legacy Shot/Patch evaluation and Auto Key insertion remain unchanged.

## 2026-10-12 - Parameter lanes incorrectly inherit five-second Shot intervals

- Symptom / trigger: add Manual FOV or another Camera Instance property Track.
  Its Section appears as a finite Camera Instance block instead of the usual
  unbounded property lane, requiring unnecessary range management.
- Why / root cause: AddInterval applied the activation five-second range to every
  Track; AddParameterTrack then copied Activation's range. The shared Section also
  disabled infinite-range UI support and used the activation title for properties.
- History / blast radius: reviewed native hierarchy, prototype curve migration,
  latest-start overlap arbitration, finite-gap/default restoration and native key
  tests. Audited AddInterval consumers (menus/Auto Key), factory creation, loaded
  sections, locked/read-only behavior and managed Camera Cut range maintenance.
- Fix / touched files: InstanceParameterTrack.cpp creates unbounded Sections;
  InstanceEditorSession.h/.cpp retain that range for a parameter's first Section,
  preserve explicit additional/activation intervals and add transactional
  MakeParameterSectionInfinite. InstanceSection.cpp enables infinite-range controls
  on new/loaded parameters without extending existing bounds. InstanceTrackEditor.cpp
  removes the redundant property title and exposes Make Section Infinite. Updated
  InstanceAuthoringTests.cpp, DesignDoc, EditorDesignDoc, TechDoc,
  ExecutionFlowExamples, ShotBasedKeyframing and this log.
- Regression tests: CameraInstance.NativeHierarchy checks the first Section and
  independent Activation range. CameraInstance.InfiniteParameterSection covers
  mid-activation insertion, no initial keys, locked conversion rejection, preserved
  keyed values, Undo/Redo, Activation rejection and finite additional intervals.
  Existing NativeHierarchy migration assertions retain legacy authored ranges.
- Verification / blocker: tests added, not run; IDE compilation/editor checks
  required. Add a new property Track and inspect its unbounded range. On an old
  keyed finite Section, use Make Section Infinite, then Undo/Redo and inspect keys.
- Prevention: distinguish property curve storage from camera activation timing.
  Infinite support is a serialized capability flag, not automatic range migration.
- Possible conflicts: new default curves remain available outside Activation,
  while camera evaluation still follows Activation. Existing finite/overlapping
  sections are not silently extended; explicit conversion changes their overlap
  arbitration as expected. No asset-type migration or runtime blend change.

## 2026-10-12 - Follow guides remain visible outside the Follow editor section

- Symptom / trigger: open a Shot in Shot Editor, enable Guides, select Edit /
  Follow with AnchorAtScreen, then switch to Aim, Lens, Motion, Subjects or a
  different task page. The Follow point, screen zones and projection remain.
- Why / root cause: ShowFollowHandle checked only Placement.Mode. Aim and Orbit
  consulted session selection state, but Follow screen controls never did. Their
  cached hits and drag guards shared the same incomplete mode-only predicate.
- History / blast radius: reviewed the 2026-10-09 preview display policy and
  LookAt selected-tab fixes, Orbit controls, Subject guides and retained native
  parameter pages. Audited drawing, cached hit tests, drag start/write/finish,
  all guide-state consumers, task navigation and existing viewport tests.
- Fix / touched files: ShotViewportDisplayUtils.h requires Follow selection;
  ShotAuthoringSession.h and SShotEditorAuthoringPanel.cpp share bShowFollowGuide
  between the screen handle and Orbit. ShotEditorViewportClient.h/.cpp routes
  point/zone/projection drawing and interaction through that predicate and closes
  a hidden Follow drag on the next tick. ShotParameterPanelTests.cpp plus the
  panel header add production-client coverage; ShotEditorTests.cpp extends mode
  coverage. Updated EditorDesignDoc, TechDoc, ShotBasedKeyframing,
  ExecutionFlowExamples and this log.
- Regression tests: ComposableCameraSystem.ShotEditor.FollowGuideSelection
  exercises every task/Edit selection, retained point/zone hit caches, rejected
  drag starts and writes after switching, gesture closure, return to Follow,
  Orbit selection reuse, Guides/Inspect gates and retained page identity.
  PreviewDisplayPolicy checks selected/unselected Follow for all placement modes.
- Verification / blocker: static checks and consumer review only; tests not run.
  Close UE, compile in Rider/VS, reopen, run FollowGuideSelection and
  PreviewDisplayPolicy. Manually verify visible point/zone/projection removal
  and restoration while switching pages, with both level and isolated preview.
- Prevention: guide policy must combine consuming solver mode and current editor
  selection, shared by rendering and input; test stale caches before the next paint.
- Possible conflicts: view state remains transient. No asset serialization,
  runtime solve, Subjects binding or Sequencer channel changes. Orbit reuses the
  same Follow selection; Aim and Subject guide policies remain independent.

## 2026-10-12 - Draft-first LS authoring is not connected to Camera Instances

- Symptom / repro: open LS with live Spawnable Subjects, open Shot Editor and
  create composition before a camera Track exists. The draft has no Sequence
  binding context, and Sequence provides only the old click-to-create Shot route;
  there is no drag action producing the same instance as dropping ShotAsset.
- Why / root cause: the transient scratch was a detached ShotAsset. GetSequence
  required an owning Track/Section, and only those hosts could store Subject IDs.
  The new instance creation service had a snapshot branch but no producer or
  native drag transport. Template/append also only populated legacy binding arrays.
- History / blast radius: reviewed exclusive asset-drop consumption, native
  hierarchy, sampled editing, scrub retention, inactive Subject menus/labels,
  respawn/preview and undo maintenance. Audited all GetInstanceValues/Track/Sequence
  consumers, editor host switching, Subject append/template/reorder/preset paths,
  drag dispatch and managed output/Cut creation. Read installed UE5.6 source;
  no engine files changed and no new asset class was introduced.
- Fix / files: ShotAuthoringSession.h/.cpp owns a GC-tracked Sequence draft using
  InstanceData, resolves live actors and stores stable Subject binding slots for
  edits/append/templates. InstanceDragDropOp.h/.cpp transports a GC-owned snapshot,
  validates source Sequence, uses native blank/Track paths and transfers editing.
  InstanceTrackEditor.h/.cpp adds the LS draft menu, custom drop endpoints and
  duration/label arguments to shared creation. SShotEditorSequenceDragButton.h/.cpp
  supplies drag/click input. ShotEditor and SShotEditorRoot headers/cpps expose the
  draft entry, source label and Compose handoff. AuthoringPanel.h/.cpp exposes the
  draft UI. ViewportClient.h/.cpp retains explicit binding behavior for unresolved
  drafts and test access. Build.cs adds SequencerWidgets for timeline geometry.
  SequenceDraftTests.cpp and design/editor/tech/flow/keyframing docs complete scope.
- Regression: ComposableCameraSystem.CameraInstance.SequenceDraft uses a real
  World/Sequencer Spawnable, actual Subject picker and production drag button.
  Covers pre-insertion preview/FOV, despawn/respawn, metadata while absent, no Actor
  path persistence, snapshot GC/cancel, wrong/read-only destination, native blank
  dispatch after Slate clears active drag state, Track-area dispatch, duration,
  one-instance-per-drop, managed generic output, Undo/Redo and reopening.
- Verification / blocker: source and static checks only; compilation/automation
  must run in Rider/VS/editor. Close UE before compiling because headers and module
  dependencies changed. Manually verify screen-space drop frame, real-level image,
  nested focus, selected Actors, new parameter Tracks/keys/Auto Key and save/reopen.
- Prevention: complete both authoring entry paths against the same data/creation
  service; test native drag dispatch, not only a direct creation helper. Slate
  resets its active operation before OnDrop, so payload lookup cannot depend on
  GetDragDroppingContent during native HandleAssetAdded.
- Possible conflicts: legacy assets/Section routes remain supported. New drafts
  never create special ShotActor or legacy ShotTrack. Conflicting authored Cuts
  are preserved. Cross-sequence remapping remains unsupported and is rejected;
  copied current configuration does not duplicate animation curves.

## 2026-10-12 - Sequence action captions clip inside fixed-width buttons

- Symptom / repro: open Shot Editor > Sequence; Add Shot to Sequence, Dialogue
  or Duplicate after current captions can clip, depending on caption/font/DPI.
- Why / root cause: the compact Action helper forced WidthOverride(156), which
  could be smaller than native text desired width plus button padding.
- History / blast radius: reviewed compact-action centering and Subject Delete
  clipping entries; audited all Sequence action calls and existing layout tests.
- Fix / files: ShotEditorStyle.h adds content-sized AutoSizedAction with minimum
  size; SShotEditorAuthoringPanel.cpp uses it for Sequence actions. The new drag
  button also has no width override. Other compact page actions retain their
  earlier behavior. Updated editor/tech docs and SequenceDraftTests.cpp.
- Regression: ComposableCameraSystem.ShotEditor.SequenceActionWidth arranges
  actual native captions/buttons through the production wrapper at 1x/1.5x/2x,
  checking caption allocation and both paddings. Existing CompactActions remains
  unchanged for pages still using fixed compact actions.
- Verification / blocker: static review only; run test after IDE compile, then
  inspect Sequence page at normal/narrow pane widths and configured UI scale.
- Prevention: use desired content size for text actions; reserve fixed dimensions
  for controls whose content fits by design. Check arranged content, not outer size.
- Possible conflicts: Sequence buttons may grow wider for longer/localized labels;
  surrounding wrap layout remains. No data, animation or viewport state changes.

## 2026-10-12 - Camera Instance drag compile fails on incomplete FAnimatedRange

- Symptom / repro: compile the UE5.6 editor target in Rider/Visual Studio after
  draft drag support. ComposableCameraInstanceDragDropOp.cpp, DropFrame's
  GetViewRange call, emits C2027; Lerp then emits C2672 and Seconds emits C2737.
- Why / root cause: GetViewRange returns FAnimatedRange by value, but ISequencer.h
  only forward-declares it. ITimeSlider.h includes its definition only under
  UE_ENABLE_INCLUDE_ORDER_DEPRECATED_IN_5_3. The translation unit relied on that
  transitive compatibility include instead of AnimatedRange.h.
- History / blast radius: reviewed draft transport and prior compile-diagnostic
  entries; audited GetViewRange/FAnimatedRange/DropFrame consumers. This is the
  plugin's only GetViewRange call. SequencerWidgets is already an editor dependency.
- Fix / files: add AnimatedRange.h directly in ComposableCameraInstanceDragDropOp.cpp;
  document the include requirement in TechDoc.md and this entry. Range arithmetic,
  pointer/playhead drop placement and module dependencies are unchanged.
- Regression verification / blocker: this is a compile-time type-completeness
  failure; a runtime assertion cannot detect an omitted defining header before
  the translation unit builds. Recompile the same UE5.6 editor target in Rider/VS
  and confirm this file has no C2027/C2672/C2737. Existing automation case
  ComposableCameraSystem.CameraInstance.SequenceDraft exercises the native blank
  drop route through DropFrame after compilation. No shell build/test is permitted.
- Prevention: include the defining header when consuming a returned value type;
  do not depend on deprecated include order or neighboring unity source files.
- Possible conflicts: none expected; editor-only include, no data layout,
  serialization, runtime evaluation, binding identity or drag behavior changes.
- Verification: installed UE5.6 declarations/definition and source references
  inspected; whitespace check passed. IDE compilation and automation pending.

## 2026-10-12 - Camera Instance drag hover asserts on an open range bound

- Symptom: dragging into Sequencer pauses Rider at RangeBound.h GetValue's
  check(Type != ERangeBoundTypes::Open). User supplied the assertion screenshot;
  no call stack. The failing path below was established by source inspection.
- Trigger / repro: drag Shot Editor's Drag into Sequence over an existing Track
  row so native track-area hover invokes the Camera Instance OnAllowDrop, then
  paints its preview. This can fail before releasing the mouse.
- Why / root cause: OnAllowDrop returned true without writing FrameRange. UE5.6
  SSequencerTrackAreaView supplies a default unbounded TRange, copies it after
  an accepted callback, and SequencerCore STrackAreaView::OnPaint immediately
  reads lower/upper values. The open bounds trigger the exact shown assertion.
- History / blast radius: reviewed draft transport, exclusive drop consumption,
  FAnimatedRange include failure and infinite parameter Section entries. Audited
  UpdateFeedback callers, native hover/paint/drop dispatch and creation range math.
  The FAnimatedRange compile fix is unrelated; infinite property Sections remain
  valid and must not be bounded to hide this drag-preview bug.
- Fix / files: InstanceTrackEditor.h/.cpp shares MakeCreationRange between hover
  and creation. InstanceDragDropOp.h/.cpp fills both preview bounds and uses a
  bounded empty interval for rejected read-only/foreign/overflowing own drags.
  OnAllowDrop passes its frame/range through this path before returning true.
  SequenceDraftTests.cpp checks native hover output and creation consistency;
  EditorDesignDoc.md, TechDoc.md and this log document the contract.
- Regression: ComposableCameraSystem.CameraInstance.SequenceDraft now calls the
  actual track editor OnAllowDrop with native unbounded incoming parameters,
  reads both painter endpoints, verifies the three-second interval at positive
  and negative frames, checks read-only and overflowing bounded rejections,
  verifies hover adds no binding, and compares created Activation with preview.
- Verification / blocker: static checks only; IDE compile and automation pending
  under project rules. Close UE and compile in Rider/VS for changed headers.
  Manually hover over existing Activation/property rows before releasing; check
  preview length, Shift/playhead placement, blank-area drop, readonly rejection,
  one new Instance per drop and Undo. No shell build/editor/test launch permitted.
- Prevention: honor the engine's output-parameter contract before returning a
  handled/allowed result; test hover and painter consumption, not only OnDrop.
- Possible conflicts: none intended with Subject bindings, Camera Cuts, parameter
  infinity or legacy asset handlers. Creation retains existing five-second/default
  or snapshot duration, transaction behavior and frame limits; invalid tick rates
  now fail before mutation. No engine files or runtime data layouts changed.

## 2026-10-13 - Camera Instance Rename is hidden by the initial display override

- Symptom: renaming the top Shot/Camera Instance row immediately appears to revert.
  Shot Editor's visible header also keeps its old caption after the source changes.
- Trigger / repro: drop ShotAsset into LS, open that instance in Shot Editor, use
  native Rename/F2 on its top binding, commit a different name, then scrub or reopen.
- Why / root cause: CameraInstanceOutput::AttachToBinding used SetObjectDisplayName.
  UE5.6 FObjectBindingModel::Rename updates Spawnable/Possessable::SetName instead;
  UMovieScene::GetObjectDisplayName prioritizes the stored override, masking the
  successfully changed native name. Root set its header text only on host switches;
  source/signature changes refreshed parameters but not that retained label.
- History / blast radius: reviewed native hierarchy/output ownership, duplicate
  channel proxies, scrub-retained controls, Subject binding labels, and the earlier
  action-caption alignment/width entries. Audited name writes, AttachToBinding,
  Ensure, duplicate/repair, MovieScene rename/getter paths, header and Recent menu.
- Fix: initialize the native binding name and remove obsolete overrides at output
  attachment. On the first idle tick after opening/focusing an editable Scene,
  normalize only Camera Instance bindings before later Rename transactions; retain
  the native name, including earlier masked renames. No repair Undo entry or package
  dirty is introduced by load-time normalization. Mark the Scene signature once so
  existing views see it. Root refreshes its existing label on Scene/signature changes;
  loaded Recent entries read current names when the menu opens. Stable seeks add no
  name formatting or widget rebuild. Legacy/unrelated bindings are not normalized.
- Touched files: CameraInstanceOutput.h/.cpp, CameraInstanceTrackEditor.h/.cpp,
  SShotEditorRoot.h/.cpp, ComposableCameraInstanceAuthoringTests.cpp; DesignDoc.md,
  EditorDesignDoc.md, TechDoc.md, ExecutionFlowExamples.md and this log. Companion
  layout work touches SShotEditorAuthoringPanel.cpp, ComposableCameraShotEditorStyle.h
  and ComposableCameraSequenceDraftTests.cpp: Clip uses Create / Navigate-Duplicate
  groups, full-width wrapping text buttons and aligned drag-icon/description row.
- Regression tests: ComposableCameraSystem.CameraInstance.Rename exercises the
  actual engine Rename command, LS/header/Recent naming, Undo/Redo, unchanged header
  text identity on seek, old-override normalization, a subsequent rename and single
  Undo restoration. ShotEditor.ClipActionAlignment checks the production rows at
  three widths and three DPI scales. Existing ClipActions/SequenceDraft cover gating.
- Verification / blocker: source review only; project rules require IDE compilation
  and UE-side automation. Close UE, compile in Rider/VS, run the named tests, then
  rename a real saved instance, Undo/Redo, save/reopen, inspect copied instances,
  preview and Clip alignment. No shell build/editor/test execution was attempted.
- Prevention: inspect both native rename writer and label reader; never initialize
  an overriding name cache that native Rename does not update. Keep display refresh
  separate from source/parameter rebuild and test real editor commands.
- Possible conflicts: native binding names remain authoritative; explicit overrides
  on managed Camera Instance bindings are discarded for compatibility. No change to
  presets, binding GUIDs, Subjects, channels, Camera Cuts or runtime camera lifecycle.
## 2026-10-13 - Retained Shot Editor loses parameter editing after LS reopens

- Symptom / repro: open a native Camera Instance in Shot Editor, leave that tab
  open, close its Level Sequence editor, then reopen the LS and seek inside the
  instance's Activation. Preview/Subjects can resolve again, but quick pages are
  gray and sampled values stop following the playhead. An instance bound before
  any Sequencer exists has the same failure. The reported screenshot shows
  differing Roll values in Sequencer and Shot Editor; the project log records
  repeated creation of a Sequencer for LS_Test.
- Why / root cause: ShotAuthoringSession resolves and caches the current live
  Sequencer for preview and binding lookup, but InstanceEditorSession copied a
  weak Sequencer only during Bind. After that object expires, CanEdit and Refresh
  reject the disconnected parameter adapter indefinitely. Timeline containment
  alone cannot make this stale connection valid.
- History / blast radius: reviewed native hierarchy, SampledEditing, the scrub
  UI-rebuild fix, pending native manual keys, and recent Rename changes. Audited
  both adapters' Bind/CanEdit/Refresh/Commit and preview/Subject lookup consumers.
  UE5.6 ISequencer's lifetime is independent of the saved Sequence/Track identity.
- Fix / touched files: ComposableCameraInstanceEditorSession.h/.cpp adds an
  identity-checked UpdateSequencer; ShotAuthoringSession.cpp calls it before idle
  sampling. Replacing the connection invalidates the signature and pending inputs,
  so even same-time reopen resamples. Retain the sampled UObject; do not repeatedly
  Bind or rebuild controls. Added ComposableCameraInstanceAuthoringTests.cpp
  coverage and updated DesignDoc, EditorDesignDoc, TechDoc and ExecutionFlowExamples.
- Regression test: ComposableCameraSystem.CameraInstance.SequencerReconnect.
  Exercises actual Sequencer close/release/recreation with the same authoring
  session; also covers initially missing Sequencer, same-frame pending discard,
  retained sampled object, Subject binding retention, one structural refresh,
  value-only scrubbing, exclusive activation end, locks/read-only, and Auto Key
  after reconnection without duplicate lanes or changed defaults.
- Verification / blocker: static source/API review only. Project policy requires
  IDE compilation and in-editor automation; neither was run here. Close UE,
  compile in Rider/VS, reopen and run SequencerReconnect, ScrubRetainsControls,
  GenericEditor and NativeManualKey. Manually repeat close/reopen with Shot Editor
  visible; verify FOV/Roll, Subjects, live preview and manual key insertion.
- Prevention: persistent editor views must reconnect ephemeral tool sessions;
  test closing/recreating the tool, not only rebinding a view to an existing one.
  Connection changes require sample invalidation independently of asset/time changes.
- Possible conflicts: respect the existing gesture/transaction gate and all
  activation/readonly protections. No serialized data, bindings, camera output,
  legacy Shot assets or animation ownership changes. No runtime hot-path work.

## 2026-10-13 - Subject labels switch from letters to numbers after B

- Symptom / repro: create or open a Shot with at least three Subjects, including
  a template-library draft. Edit / Subjects shows Subject A, Subject B, Subject 3;
  anchor menus and viewport labels repeat the mismatch.
- Why / root cause: separate UI formatters special-cased indices zero and one,
  then formatted Index + 1 numerically. Diagnostics had another numeric fallback,
  and native instance parameter labels used numbers for every Subject. Existing
  SubjectIndexLabels tests explicitly expected the inconsistent third/fourth labels.
- History / blast radius: reviewed the 2026-10-11 binding-label/source-host fixes,
  Subject header alignment and stable SubjectId animation ownership. Audited
  card headers, anchor/basis/centroid menus, diagnostics, overlay drawing and
  CameraInstanceAuthoring::ParameterLabel consumers. Binding name resolution and
  index/SubjectId storage are unaffected.
- Fix / touched files: add Editors/ComposableCameraShotSubjectLabel.h as the
  shared A..Z, AA.. formatter; use it in SShotEditorAuthoringPanel.cpp,
  ComposableCameraShotTargetIndexCombo.cpp, ComposableCameraShotEditorDiagnostics.cpp,
  ComposableCameraShotEditorViewportClient.cpp and ComposableCameraInstanceEditorSession.cpp.
  Update ShotTargetIndexCombo.h's contract, ShotSubjectLabelTests.cpp expectations,
  EditorDesignDoc.md and TechDoc.md. The viewport keeps stack-only formatting.
- Regression tests: ComposableCameraSystem.ShotEditor.AlphabeticSubjectLabels
  checks actual A/B/C/D cards, overlay/UI formatting, Z/AA, AZ/BA, ZZ/AAA and
  int32 boundaries, diagnostic/parameter naming and unchanged Subject identity.
  SubjectIndexLabels retains binding-name/source-context tests and now checks C/D.
- Verification: static consumer and whitespace checks only. Per project rules,
  compile in Rider/VS and run both tests inside UE. Manually open a template with
  three or more Subjects; compare headers, anchor menus, viewport and newly added
  Subject parameter Tracks. No shell build/editor/test launch was attempted.
- Prevention: centralize display-role formatting; test beyond the original
  two-Subject dialogue case and keep display names separate from saved identities.
- Possible conflicts: visible labels change, including newly generated Sequencer
  parameter captions. No Subject reorder, binding, key path, asset migration,
  solver or camera lifecycle changes. Numeric array indices in menus remain
  zero-based and separate from alphabetic role names.

## 2026-10-13 - Template library test converts an existing TSharedRef again

- Symptom / repro: compile the UE5.6 editor module in Rider/VS with
  ComposableCameraShotTemplateLibraryTests.cpp. Line 150 emits C2039 for
  ToSharedRef, followed by Drag/Created initialization and TestEqual diagnostics.
- Why / root cause: the fixture declares Session with MakeShared, whose return
  type is already TSharedRef. ToSharedRef converts a TSharedPtr; it is not a
  TSharedRef member. The rejected argument invalidates all dependent expressions.
- History / blast radius: reviewed the 2026-10-11 shared-session test compile
  error and template library creation tests. Audited the drag factory signature
  and its callers. The production button pins a TWeakPtr to a TSharedPtr and
  correctly uses ToSharedRef after checking validity; that path stays unchanged.
- Fix / touched files: pass Session directly in
  Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraShotTemplateLibraryTests.cpp;
  record this entry in Docs/BugLog.md. No runtime or authoring API changes.
- Regression test: ComposableCameraSystem.ShotEditor.TemplateLibrary retains its
  real drag-factory call and checks the created instance's template name, Subject
  slots and source isolation. Compiling this existing test verifies argument
  compatibility; an additional runtime test cannot detect a compile failure.
- Verification: declaration/caller audit and diff whitespace checks only.
  Per project rules, repeat the IDE compile, then run TemplateLibrary in UE.
  No shell build or test launch was attempted.
- Prevention: check the deduced type before copying shared-pointer conversions
  from another caller; distinguish MakeShared's TSharedRef from Pin's TSharedPtr.
- Possible conflicts: none expected; test fixture correction only. Production
  drag ownership, bindings, template assets and parameter animation are unchanged.

## 2026-10-13 — Shot Editor Recent retains deleted Shots

- Symptom / repro: open a ShotAsset or LS Camera Instance in Shot Editor, delete
  the asset or its binding/Track, then open Recent. The deleted Shot remains listed;
  older persisted entries can also survive editor restarts without a valid host.
- Why / root cause: history accepted any live weak pointer or syntactically valid
  soft path. Neither proves existence: removed MovieScene/graph subobjects remain
  alive for Undo, and a deleted package still has a valid-looking path. Save also
  persisted transient paths, which cannot identify the same draft across restarts.
- History / blast radius: reviewed the native binding rename/Recent-label fix and
  retained authoring sessions; audited all history consumers, OpenForCameraInstance,
  legacy section opening, node ownership, MovieScene RemoveTrack and UObject IsAsset
  in UE5.6. Preserve current native names and valid unloaded assets.
- Fix: validate the owning asset and live container membership. Menu opening resolves
  persisted hosts, prunes invalid entries, updates renamed paths and saves cleanup.
  Click actions revalidate; CanExecute uses only loaded ownership. Scratch ShotAssets
  and unowned draft InstanceData are excluded. Transient hosts are not saved; old
  transient paths cannot resolve into unrelated objects with reused names. Persisted
  indices stay contiguous when filtering entries. No history work is added to seeks.
- Touched files: ComposableCameraShotEditorHistory.h/.cpp, SShotEditorRoot.cpp,
  ComposableCameraShotEditorHistoryTests.cpp; EditorDesignDoc.md, TechDoc.md and this
  log. Companion caption change renames New Shot Draft to Create Empty Shot in
  SShotEditorAuthoringPanel.cpp and the no-source hint, updates SequenceDraftTests/
  ShotTemplateLibraryTests, DesignDoc.md, ShotBasedKeyframing.md and ExecutionFlowExamples.md.
- Regression test: ComposableCameraSystem.ShotEditor.RecentHistoryValidity covers
  deleted-but-live instance Tracks/bindings, replaced InstanceData, missing asset
  paths, weak-ref restoration, renamed paths, deleted asset flags, draft exclusion,
  legacy section removal/restoration and graph-node removal. Uses isolated history;
  never changes real user recents. Existing CameraInstance.Rename covers live menu
  labels; TemplateLibrary/ClipActionAlignment cover the revised caption/layout.
- Verification: source/API review and diff checks only. Compilation and UE automation
  require Rider/Visual Studio per project rules. No command-line build/test launch.
  IDE-side: close UE, compile/reopen, run RecentHistoryValidity and CameraInstance.Rename;
  open/delete an actual ShotAsset and LS instance, reopen Recent, restart UE and verify
  cleanup persists while an existing unloaded Shot remains reopenable.
- Prevention: validate logical membership separately from UObject lifetime; do not
  treat FSoftObjectPath::IsValid as existence or persist transient object identities.
- Possible conflicts / limits: opening Recent may synchronously load up to 20 saved
  host packages to validate contained objects. Playback/scrubbing does not load them.
  Pruned entries are not restored automatically by Undo; reopening the restored Shot
  adds it again. Runtime output, channels, Subjects and asset serialization are unchanged.

## 2026-11-17 — Ordinary Camera Instance retained node history across seeks

- Symptom / repro: use an ordinary type containing pivot damping, advance a moving
  Actor, then jump backwards or reactivate its Activation. The old implementation
  passed bReset to composition framing only; ordinary duplicated nodes retained
  previous state. Treating every non-Playing status as a reset also conflated MRQ
  subframe evaluation with editor seeks.
- Root cause: clearing TickCamera's sample cache is not resetting arbitrary node
  state. DestroyInternalCamera was not suitable for a same-instance reset because
  it also removed all registered Sequencer Patch overlays.
- History / blast radius: reviewed CameraInstance sampled-edit/manual-key and scrub
  regressions, component preview cleanup and Patch overlay ownership; audited every
  EvaluateCameraInstance/ReleaseCameraInstance caller, output lifetime and source
  revision consumers. Legacy Shot evaluation remains on its existing path.
- Fix / files: ComposableCameraInstanceTime.h, MovieSceneComposableCameraInstanceTrackInstance.h/.cpp,
  ComposableCameraLevelSequenceComponent.h/.cpp, and new editor DraftPreview helper.
  Derive dt from Sequence time, skip repeated unchanged samples, cold-reconstruct
  ordinary evaluator on discontinuity/invalidation. Keep Patch registrations and
  original output seed transform across activation gaps; teardown clears validity.
  Required Actor fields pause evaluation until resolution succeeds again.
- Regression: CameraInstance.ColdReset checks subframes/repeated time and real pivot
  damping, plus retained Patch registration. GenericDraft checks inactive/respawn
  binding preview. Tests written, not executed; full Rider/VS compile required.
- IDE verification: scrub forward/backward, play continuously, leave/re-enter
  Activation, reopen at same time; test a Patch overlay plus MRQ subframes and first
  Camera Cut frame. No history replay is implemented; seek and continuous damping
  are intentionally different initialization histories.
- Prevention / conflicts: distinguish evaluator state, sample cache and output
  ownership. Reconstruction allocates on discontinuities only; continuous playback
  retains buffers/nodes. This changes generic seek semantics, not legacy component
  tracks or composition solver reset behavior. Camera Cut/MRQ ordering is not certified.

## 2026-11-17 — Type interface refresh could erase instance overrides

- Symptom / repro: save an ordinary instance with overrides/Actor bindings, remove,
  rename or change an exposed input in its shared Type, then reopen the instance.
  InstanceData.PostLoad blindly rebuilt bags, dropping incompatible fields. A
  same-pointer Type edit also escaped the existing Sequence-signature cache.
  Adding a field can also lose unchanged overrides: UE5.6 bag migration copies by
  descriptor GUID, while freshly assembled layouts can generate different GUIDs.
- Root cause: destructive bag migration ran before compatibility validation, with
  no source revision. Sampled/TrackInstance caches observed Scene signatures only.
  Newly exposed fields also had to reach authored defaults before first Auto Key.
- History / blast radius: reviewed generic-default, stable scrub storage, native
  manual-key and Undo/Redo history. Audited InitializeFromType, CopyForAuthoring,
  PostLoad, sampled Commit, parameter/Subjects menus, drag snapshots and graph
  SyncToTypeAsset/Build. Existing bags/channels/slot path format is retained.
- Fix / files: ComposableCameraTypeAsset.h/.cpp, ComposableCameraInstanceData.h/.cpp,
  InstanceTrackInstance, InstanceEditorSession, ShotAuthoringSession, InstanceTrackEditor
  and InstanceDragDropOp. Compare both candidate bags first; incompatible changes
  retain data and pause the instance. Copy validated existing fields explicitly by
  name with CopyCompleteValue before swapping candidate bags; additions seed source
  defaults. Cache type+process-local revision; inline-data Undo invalidates validation.
  Migrate authored defaults inside edits before first key; reject stale drag payloads.
- Regression: CameraInstance.InterfaceRetention covers addition, deletion, type
  change, PostLoad retention and source Undo. GenericDraft checks first Auto Key of
  a new source variable. Existing GenericEditor/ScrubRetainsControls verify stable
  sampled backing memory. Tests added, not executed.
- IDE verification: full compile/restart, run these tests; save/reopen a real LS
  after source deletion/rename/type change, restore the source, verify old values,
  curves and binding IDs return. Test Undo after compatible additions as well.
- Prevention / conflicts: validate before replacing serialized storage; source
  identity alone cannot prove layout validity. No automatic rename migration,
  existing-instance Type swap, channel deletion or legacy component-track migration.
  Source changes may pause the whole affected ordinary instance by design.

## 2026-11-18 - Camera Instance insertion silently lacks a Cut on a one-frame overlap

- Symptom / repro: Shot Editor draft dropped beside an existing Cut creates an
  Activation/output but no Camera Cut. UI inspection confirmed old Cut `[0,150)`
  and new Activation `[149,299)` at 30 fps: visually adjacent, actually overlapping
  one frame. User explicitly changed the policy to let the new Cut replace overlap.
- Root cause: Create/DuplicateAtTime gated Cut creation on `!HasCutConflict` while
  still creating the instance. This implemented the earlier preserve-old-Cuts
  policy, but did not satisfy the newly requested overwrite workflow.
- History / blast radius: reviewed exclusive asset-drop ownership, draft transport,
  bounded drag-hover feedback, ClipActions and output/Cut cleanup. Audited Create,
  DuplicateAtTime, OnDataChanged, RemoveOrphans and all ManagedCut consumers.
  Legacy Shot authoring and its PreserveCameraCuts test retain their prior rules.
- Fix / files: ComposableCameraInstanceTrackEditor.h/.cpp shares locked-overlap
  preflight and interval replacement across Create and Duplicate. Preserve outside
  old ranges/bindings, duplicate enclosing Cuts for the right remainder, remove
  wholly covered Cuts, retain inactive Cuts. Clear easing only on newly cut edges.
  Temporarily suppress native gap filling, restore its setting, and keep sorted
  section membership. Release affected old ManagedCut ownership so later edits
  cannot regrow overwritten ranges. InstanceDragDropOp.cpp uses the same preflight
  for hover and describes replacement. No serialized/runtime API changes.
- Regression: ComposableCameraSystem.CameraInstance.CutOverwrite and
  CutOverwriteRanges in ComposableCameraInstanceCutTests.cpp. Real draft drop,
  shared creation and Duplicate; one-frame overlap, trim/split/remove/open bounds,
  adjacent/inactive/multiple Cuts, lock rejection without new bindings, easing,
  auto-arrange preference, old management release, Undo/Redo and later edits.
- Verification / blocker: tests written before the implementation; red/green runs
  and compilation remain unexecuted because AGENTS.md requires IDE-side compilation
  and editor automation. Close UE, compile in Rider/Visual Studio, reopen and run
  those tests plus GenericDraft, SequenceDraft, ClipActions and legacy
  ShotAuthoring.PreserveCameraCuts. Repeat `[0,150)` + `[149,299)` in the actual UI;
  expect old `[0,149)` plus new `[149,299)`. Check save/reopen and Undo/Redo.
- Documentation: DesignDoc, EditorDesignDoc, TechDoc, ExecutionFlowExamples,
  ShotBasedKeyframing and CameraTypeAssetShotEditorHandoff updated with the new policy.
- Prevention / conflicts: distinguish interval overlap from visual adjacency;
  share preflight/commit rules and test through the draft transport. Do not use
  native Cut deletion with gap filling enabled for range subtraction. Old retained
  fragments become authored Cuts and receive existing output-reference cleanup
  protection; their ranges no longer follow old Activation. Existing Activation,
  parameter keys, runtime evaluation, ordinary move conflict checks and legacy
  Shot creation are unchanged. Reopening old assets alone does not rewrite Cuts.

## 2026-11-18 - Subject binding diagnostic label fails UE5.6 compilation

- Symptom / repro: compile the UE5_6 Editor target in Rider/Visual Studio after
  adding Actor input diagnostics. ComposableCameraShotSubjectBinding.cpp reports
  C2662 at GetObjectDisplayName because the call discards const qualifiers.
- Root cause: Inspect unnecessarily declared its local Scene as const UMovieScene*.
  GetMovieScene returns UMovieScene*, and UE5.6 GetObjectDisplayName is non-const.
  This repeats the 2026-10-12 breadcrumb compile regression already recorded above.
- History / blast radius: checked that entry and TechDoc's existing API note;
  inspected the installed UE5.6.1 declarations and nearby label consumers in the
  Subject picker, root breadcrumb and instance track editor. Those callers retain
  mutable Scene pointers. Inspection's remaining calls need no signature change.
- Fix / touched files: ComposableCameraShotSubjectBinding.cpp retains explicit
  UMovieScene* and documents the engine API requirement; this BugLog entry records
  the regression. No const_cast, engine edits or binding mutations are introduced.
- Regression check: UE56.SubjectBindingDiagnostics.EditorCompile (manual IDE
  compile). Runtime tests cannot execute until this translation unit compiles;
  no extra runtime assertion is added for a compiler qualifier error. After
  compiling, run existing ShotEditor.SubjectBindingPicker and CameraInstance.GenericDraft
  to check authored labels and the diagnostic paths.
- Verification / blocker: header signatures and diff checked. AGENTS.md requires
  compilation in the user's IDE; recompile the same target and confirm C2662 is
  absent. No compile pass claimed here.
- Prevention / conflicts: preserve the engine accessor's actual pointer type for
  display-name queries, including read-only inspection helpers. Runtime evaluation,
  serialization, Cut replacement, navigation and saved binding IDs are unchanged.

## 2026-11-19 - Camera Cut loses its managed output after editor restart

- Symptom / repro: create an ordinary Camera Type draft, insert it into LS,
  save the Sequence, restart UE and reopen it. The Cut retains its GUID but
  shows Object Binding / Bound Object is missing. UE5_6.log reports that
  CT_LS_SimpleFraming Draft has no valid object template (2026-11-19 01:07 UTC).
  Earlier local logs contain the same warning for other ordinary instances.
- Root cause: CameraInstanceOutput::Ensure stages an RF_Transient Actor and calls
  ISequencer::MakeNewSpawnable. In installed UE5.6.1,
  LevelSequenceEditor/Private/Misc/LevelSequenceEditorActorSpawner.cpp copies
  actor sources using StaticDuplicateObject(..., RF_AllFlags). The resulting
  MovieScene template inherits RF_Transient and is omitted from package exports;
  the binding and Camera Cut still serialize. Prior repair allocated a new
  binding and cleared ManagedCut, stranding references to the original GUID.
- History / blast radius: reviewed native hierarchy/output ownership, Spawnable
  append, Subject custom-binding compatibility, Cut overwrite/locked-cut protection
  and interface-retention entries. Audited all MakeNewSpawnable, Ensure,
  OutputBinding and ManagedCut consumers. Legacy Shot authoring stages transient
  actors through the same UE5.6 path and needs the same creation safeguard.
- Fix / touched files: new private Sequencer/ComposableCameraSpawnableTemplate.h
  normalizes only the stored template actor and its components, clearing
  RF_Transient and marking the package dirty. ComposableCameraInstanceOutput.cpp
  applies it on creation/adoption; when a native binding matches the instance's
  local output identity and its legacy Spawnable template is null, it restores
  a transactional template under the same MovieScene without changing GUID,
  Cut, parameter lanes or locks. Its private header documents the contract.
  ComposableCameraShotAuthoring.cpp uses the same helper for newly created
  legacy Shot templates. Updated ComposableCameraInstanceCutTests.cpp,
  DesignDoc, EditorDesignDoc, TechDoc and the handoff document.
- Regression tests: ComposableCameraSystem.CameraInstance.OutputPersistence
  saves an isolated package to an OS temporary file and loads a distinct package
  through FLinkerInstancingContext. It verifies template export flags, original
  binding/Cut identity, component owner, parameter key and actual camera resolution.
  ComposableCameraSystem.CameraInstance.RepairMissingOutputTemplate covers
  still-live transient templates, the null-template state, read-only rejection,
  locked Cut/parameter preservation, single Undo and Redo.
- Verification / blocker: source/API and whitespace checks only. Per AGENTS.md,
  compile in Rider/Visual Studio, restart UE and run both tests plus SetCameraCut,
  CutOverwrite, CutOverwriteRanges and existing output/duplication tests. Repair
  an affected instance through Activation > Repair Managed Output, save LS,
  restart and verify the same Cut resolves. Also save/reopen a newly created
  ordinary instance, Shot-based instance and legacy Shot camera. No IDE compile
  or automation execution has been claimed.
- Prevention: a live working camera is not evidence of persistence. Validate
  flags on the asset-owned template (including components), then exercise a real
  save/load into distinct objects. In-memory copying/PostLoad cannot detect missing
  exports. Keep temporary world actors transient.
- Possible conflicts / limits: no runtime schema, asset type, Cut range or
  binding identity changes. Explicit null-template repair applies only to an
  existing native instance binding with matching local OutputBinding and a legacy
  Spawnable record. It does not claim recovery of arbitrary deleted bindings,
  foreign outputs or missing UE5.6 custom-binding objects. Old assets are not
  automatically rewritten simply by opening them; explicit repair/save is needed.

## 2026-11-19 - Managed Camera Cut snaps back when moved or trimmed

- Symptom / repro: open an existing Camera Instance in Shot Editor, use Sequence
  > Set Camera Cut, then drag or trim the resulting Section in Camera Cuts. The
  Section returns to its Activation range. Newly created managed Cuts have the
  same defect; this is independent of the missing-template persistence bug above.
- Root cause: FComposableCameraInstanceTrackEditor::OnDataChanged treated every
  range mismatch during any transaction as an Activation edit. Native Sequencer
  drag notifications therefore overwrote the user's Cut range immediately.
  Comparing only current ranges cannot identify which side was actually edited.
- History / blast radius: reviewed native hierarchy/output ownership, infinite
  parameter sections, Cut overwrite and output persistence entries. Audited all
  ManagedCut consumers, SetCameraCut/Create/Duplicate and RemoveOrphans. Checked
  installed UE5.6 EditToolDragOperations.cpp notification timing and Sequencer.cpp
  PostUndo/PostRedo/focus callbacks. Retained Cut conflict and lock protection.
- Fix / touched files: ComposableCameraInstanceTrackEditor.h/.cpp cache weak
  Activation/Cut identities and their last observed ranges on data/focus/history
  notifications. Direct Cut range changes release ManagedCut in the current
  transaction when they diverge from Activation, preserving the authored range
  and camera binding. Activation-only range edits retain conflict-safe following;
  equal group moves retain management, and unrelated edits do not resize Cuts.
  Non-transactional/history notifications refresh snapshots without mutations.
  Updated ComposableCameraInstanceCutTests.cpp, DesignDoc, EditorDesignDoc,
  TechDoc, ExecutionFlowExamples and CameraTypeAssetShotEditorHandoff.
- Regression tests: ComposableCameraSystem.CameraInstance.ManualCutEditing
  exercises the actual SetCameraCut entry point, repeated interactive move
  notifications, post-transaction notification, trim, Undo/Redo, immediate
  Activation-follow after Undo, preservation after later Activation edits and
  explicit SetCameraCut reset. CameraInstance.ManagedCutFollowing covers equal
  group movement, Activation-only trim, active overlap protection, no resync on
  an unrelated edit and different simultaneous ranges. Existing CutOverwrite,
  CutOverwriteRanges, SetCameraCut and output tests remain regression coverage.
- Verification / blocker: source/API, consumer and diff checks only. AGENTS.md
  requires Rider/Visual Studio compilation and in-editor automation; neither was
  run here. Close UE, compile the Editor target, restart and run both new tests.
  Manually drag/trim a SetCameraCut Section, undo/redo, then save/reopen and verify
  the authored range remains. Check adjacent native Cut auto-arrange, locked
  Cuts, grouped moves and an untouched Cut following its Activation.
- Prevention: range following must be directional and based on actual edits,
  not enforced after every timeline change. Prime snapshots after history/focus
  changes and after-commit actions without adding an independent Undo transaction.
- Possible conflicts / limits: native auto-arrange edits of adjacent Cuts also
  become authored when their range differs from Activation. Released Cuts retain
  existing authored-reference orphan protection. Activation/parameter timing and
  runtime evaluation are unchanged; Cut coverage outside Activation does not
  activate the camera. Existing single-Activation automatic-follow restriction
  remains. No new asset type, serialized field, binding or automatic asset
  migration; manual edits persist through the existing ManagedCut property.

## 2026-11-20 - CR: multiple Activation moves can leave managed Cuts behind

- Status: P2 found by CR; implementation and regression test written, IDE verification pending.
- Symptom / repro: create two managed instances A [0,150) and B [150,300).
  Select only their Activation Sections and move both +10 in one gesture. When
  MovieScene binding traversal processes A first, its Cut stays at [0,150) while
  B's Cut moves to [160,310). Reverse traversal can reproduce by moving left.
- Root cause: OnDataChanged checks A's proposed range against B's old Cut before
  updating B. CacheManagedCuts then stores A's new Activation range despite the
  rejected follow. Later notifications see no Activation change and never retry.
  The new snapshots turn the pre-existing single-pass ordering issue into a
  persistent mismatch; native EndTransaction notifies after ending the transaction.
- History / blast radius: follows the 2026-11-19 manual Cut editing fix. Checked
  HasCutConflict, native GUID-sorted binding order, native batch drag notifications,
  reentrancy guards, locks and the existing ManagedCutFollowing test. Its GroupMove
  case moves one Activation plus its Cut, not Activations from multiple owners.
- Fix: ComposableCameraInstanceTrackEditor.cpp collects eligible destinations in
  a local map. Conflicts use proposed peer ranges, or current ranges for fixed
  peers. Repeatedly reject blocked moves until stable, then apply the remainder
  together. No helper framework or public API added; authored/locked Cuts remain
  obstacles and a blocked tail prevents overlapping predecessor moves.
- Regression: CameraInstance.ManagedCutBatchMove in ComposableCameraInstanceCutTests.cpp
  covers three adjacent owners moving in both directions with the same binding
  order, final transaction notification, Undo/Redo and an authored external Cut
  both unlocked and locked. It also checks rejection along the whole dependency chain.
- Verification / blocker: source/API review and diff checks only. Per AGENTS.md,
  compile in Rider/Visual Studio, restart and run the regression plus
  ManagedCutFollowing, ManualCutEditing and CutOverwrite tests. Manually batch-drag
  two adjacent Activations without selecting their Cuts and verify both follow.
- Prevention / possible conflicts: validate coordinated edits against final
  candidate ranges, not partially updated peers. Preserve explicit Cut overwrite,
  conflict refusal, native Auto Arrange preference and authored Cut ownership.
- Touched files: ComposableCameraInstanceTrackEditor.cpp, ComposableCameraInstanceCutTests.cpp,
  DesignDoc, EditorDesignDoc, TechDoc, ExecutionFlowExamples, handoff and BugLog.

## 2026-11-20 - CR: multi-Activation Cut trims retain automatic management

- Status: P2 found by CR; implementation and regression test written, IDE verification pending.
- Symptom / repro: one instance has Activations [0,150) and [200,260). Set Camera
  Cut for the first, trim its Cut to [10,120), delete the second Activation, then
  move the remaining Activation +10. The authored Cut is overwritten to [10,160).
- Root cause: CacheManagedCuts and OnDataChanged skip owners with more than one
  Activation before detecting direct Cut edits. The trim never clears ManagedCut.
  Once one Activation remains, snapshots resume and automatic following overwrites
  the authored trim. The single-Activation follow restriction is older; this is
  an incomplete boundary of the new manual-edit ownership transfer.
- History / blast radius: checked the 2026-11-19 manual Cut fix, SetCameraCut's
  displayed-Activation selection, AddInterval, overwrite ownership release and
  output orphan protection. Multiple Activation intervals remain supported.
- Fix: CacheManagedCuts retains Cut identity/range regardless of Activation count.
  OnDataChanged detects manual Cut edits before the single-Activation follow gate.
  Existing ManagedCut clearing/Undo semantics are reused, with no serialized additions.
- Regression: CameraInstance.MultiActivationCutOwnership in ComposableCameraInstanceCutTests.cpp
  covers SetCameraCut with two Activations, initial trim/release, Undo/Redo, removing
  another Activation, moving the survivor and explicit SetCameraCut restoration.
- Verification / blocker: source/API review and diff checks only. Compile in the
  IDE and run the test after restarting UE. Manually repeat the reproduction and
  save/reopen to verify the authored Cut remains released; automation is not claimed
  to cover this scenario's file save/load.
- Prevention / possible conflicts: separate explicit edit detection from the
  eligibility rule for automatic following. Retain authored-reference cleanup
  protection, locked Cut behavior and existing single-Activation follow semantics.
- Touched files: ComposableCameraInstanceTrackEditor.cpp, ComposableCameraInstanceCutTests.cpp,
  DesignDoc, EditorDesignDoc, TechDoc, ExecutionFlowExamples, handoff and BugLog.

## 2026-11-20 - CR: fixed-time Subject component edits leave generic output stale

- Status: P2 found by CR; implementation and regression test written, IDE verification pending.
- Symptom / repro: an ordinary Camera Type uses ReceivePivotActor with
  bUseBoneForPivot enabled, bound to a character Actor possessable. Its skeletal
  mesh component has no separate binding/Transform track. With Auto Change Mode
  None and Allow All Edits, pause LS, edit the mesh RelativeLocation in Details,
  then ForceEvaluate at the same time. The socket moves but the camera stays at
  the previous position until time or the Actor root transform changes.
- Root cause: the new generic clock skips EvaluateCameraInstance for unchanged
  time unless a tracked dependency invalidates it. Only Actor identity/root
  transform, Scene/Section signatures and Type revision are checked. Socket state
  depends on the skeletal component. With Auto Key disabled and no component
  binding, native transform-property handling creates no track/key and does not
  change the MovieScene signature. ForceEvaluate itself does not change it either.
- History / blast radius: checked ColdReset, GenericDraft and interface-retention
  changes plus native SequencerObjectChangeListener/TransformTrackEditor,
  KeyframeTrackEditor and ForceEvaluate paths. DraftPreview already receives
  Subject/subobject property invalidation; bound runtime instances do not. The
  baseline evaluated generic cameras on every OnAnimate notification.
- Fix: MovieSceneComposableCameraInstanceTrackInstance.cpp/.h adds an editor-only
  property notification subscription during OnInitialize, removed in OnDestroyed.
  Changes to a currently resolved Subject Actor or its subobjects set the existing
  bReset flag. The next evaluation cold-samples at zero delta; no per-frame scan,
  serialized field, new public API or Shot Editor dependency is added. The callback
  does not force evaluation or change native editor scheduling. Runtime setters
  without an editor property event remain outside this hook.
- Regression: CameraInstance.SubjectComponentRefresh in ComposableCameraGenericDraftTests.cpp
  uses real Sequencer creation, a skeletal component's socket fallback, Auto Key
  disabled, an unchanged Actor root/Scene signature, same-time property edits,
  damping preservation on unchanged repeated samples, Undo/Redo and old-Subject
  rejection after rebinding.
- Verification / blocker: no IDE compilation or editor automation run. Close UE,
  compile in Rider/Visual Studio and restart; run SubjectComponentRefresh plus
  ColdReset and GenericDraft. Repeat the Details edit at a fixed playhead and
  request same-time Sequencer evaluation; verify the camera samples the new position.
- Prevention / possible conflicts: Actor pointer/root-transform equality is not
  equality of all node inputs. Preserve stateful-node no-double-step guarantees,
  avoid steady-state allocations and keep editor/runtime invalidation aligned.
- Touched files: MovieSceneComposableCameraInstanceTrackInstance.cpp/.h,
  ComposableCameraGenericDraftTests.cpp, DesignDoc, EditorDesignDoc, TechDoc,
  CameraTypeAssetShotEditorHandoff and BugLog.


## 2026-11-20 - Float/Double graph wires silently lose runtime binding

- **Symptom:** An authored numeric wire appears connected, but the consumer uses
  its default instead of the producer's value.
- **Trigger / reproduction:** Connect a Float output to a Double input (or the
  reverse) in a CameraType graph, save, then activate it. The previous schema
  accepted both as PC_Real; BuildRuntimeDataLayout rejects their unequal storage
  shapes and does not install the wire alias.
- **Root cause:** Editor compatibility allowed implicit numeric conversion,
  while runtime wires only alias identically shaped data-block slots. No
  conversion step existed between the two precisions.
- **History / blast radius:** Reviewed prior native-pin-default and schema-driver
  loss entries (2026-10-02), plus data-layout consumers and graph compatibility.
  The rule also applies to variable Get/Set numeric wires. Existing same-type
  wires and BeginPlay scheduling retain their behavior.
- **Touched files:** Editor `ComposableCameraNodeGraphSchema.cpp`; runtime
  `ComposableCameraAssetValidation.*`, `ComposableCameraTypeAsset.*`,
  `ComposableCameraMathNodes.*`; new asset-validation/math/graph tests; runtime,
  editor, technical and execution-flow docs.
- **Fix:** Require identical Real subcategories when authoring. Shared Build and
  native-validation diagnostics reject stored mixed-precision direct wires.
  Explicit per-frame Float To Double / Double To Float nodes perform conversion
  in execution order; finite narrowing saturates to the Float range.
- **Regression tests:** `ComposableCameraSystem.Editor.MathGraph.NumericCompatibility`,
  `ComposableCameraSystem.Validation.PinStorageAndObjectClasses`,
  `ComposableCameraSystem.Math.CurveAndConversion`,
  `ComposableCameraSystem.Editor.MathGraph.RoundTrip`.
- **Verification:** Tests added, not executed. Project policy requires Rider/VS
  compilation and editor-side automation. Restart editor after full compilation
  because reflected node classes and module dependencies changed. Manually
  reconnect an old mixed-precision wire through a converter and inspect output.
- **Prevention:** Treat editor pin compatibility as a storage contract. Any
  implicit conversion needs an actual evaluated conversion step and regression
  coverage for both drag directions and runtime output.
- **Possible conflicts:** Existing mixed-precision links require explicit repair;
  no automatic graph migration is performed. These Math converters belong on
  Start, not the activation-time BeginPlay compute chain. A data link alone does
  not schedule them. Native validation does not mutate stored graph state.

## 2026-11-20 - Valid TransitionTables remain NotValidated

- **Symptom:** Native asset validation cannot report a valid TransitionTable as
  Valid even when all its own checks pass (including an empty table).
- **Trigger / reproduction:** Validate an empty TransitionTable, or a table with
  valid source/target references and an optional missing Transition override.
  UObject::IsDataValid returns NotValidated; the previous implementation only
  changed that result on errors.
- **Root cause:** Parent NotValidated was treated as the final success state
  after the subclass had actually performed validation.
- **History / blast radius:** Reviewed BugLog and all TransitionTable validation
  and runtime lookup consumers. Runtime matching and transition selection are
  unaffected; the corrected result serves the editor Data Validation framework.
- **Touched files:** `ComposableCameraTransitionTableDataAsset.cpp`, shared
  `ComposableCameraAssetValidation.*`, `ComposableCameraAssetValidationTests.cpp`,
  and validation documentation.
- **Fix:** Normalize successful subclass validation to Valid, preserve parent
  Invalid and newly collected errors, and keep warnings non-fatal. Check soft
  source/target references through loaded objects or Asset Registry metadata
  without synchronously loading their assets.
- **Regression test:** `ComposableCameraSystem.Validation.TransitionTableResult`
  covers valid empty data, missing required references and warning-only entries.
- **Verification:** Test added, not executed. Compile in Rider/VS, then run the
  named editor automation and Validate Assets on representative TransitionTables.
- **Prevention:** Every native validator must distinguish NotValidated (no
  validator ran) from Valid (this validator ran and found no errors).
- **Possible conflicts:** Batch validation now includes these assets in its valid
  count. Missing reference metadata after registry discovery is an error; pending
  discovery emits a warning and should be retried. No recursive dependency
  validation or runtime lookup behavior changes are introduced.


## 2026-11-21 - Empty Node Type Modifier entries fail asset validation

- **Symptom:** Validate Assets reports errors for unfinished generic Modifier
  entries in CM_Level_2 and CM_Level_3. The user expects warnings for these
  no-effect authoring placeholders, consistent with an empty CameraType.
- **Trigger / reproduction:** Create a Modifier asset, add a Node Type entry,
  leave its node type unset, then run native Validate Assets. Both NodeTemplate
  and legacy NodeClass are empty; each entry previously added an error.
- **Root cause:** The new validator used the hard Require helper for a missing
  generic target, although ModifierManager already skips entries with no target
  class. Diagnostic severity did not match the requested authoring policy.
- **History / blast radius:** Reviewed the 2026-07-15 custom-wrapper branch fix
  and 2026-11-20 native-validation result fix. Audited GetTargetNodeClass,
  ModifierManager registration, the validator and its tests. Custom Modifier
  dispatch, runtime registration and asset contents are not modified.
- **Touched files:** `ComposableCameraAssetValidation.cpp`,
  `ComposableCameraAssetValidationTests.cpp`, `Docs/DesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/EditorDesignDoc.md`, and this log.
- **Fix:** Emit an indexed warning for generic entries with neither a valid
  NodeTemplate nor a legacy NodeClass. Warning-only assets return Valid through
  the existing Finish helper. Empty CameraTypes retain their existing warning.
  Stale override-property errors continue to make mixed results Invalid.
- **Regression test:** `ComposableCameraSystem.Validation.EmptyAuthoringWarnings`
  covers empty CameraTypes, multiple empty generic entries, legacy target
  compatibility and mixed warning/error results.
- **Verification:** Source review and whitespace checks only; automation not run.
  Compile in Rider/VS, then run the named test and revalidate the screenshot's
  assets in the editor. Clear old Message Log entries before comparing severity.
- **Prevention:** Distinguish unfinished no-effect authoring placeholders from
  invalid configured operations; assert both diagnostic severity and aggregate
  validation result.
- **Possible conflicts:** Batch validators now accept these generic placeholders
  with warnings. Null Modifier objects, malformed Custom Modifier configurations,
  missing Transition templates and stale selected properties retain their current
  error rules. No serialization, reflected header or module-dependency change.


## 2026-11-21 - CR: Shot validation rejects supported AnchorAtScreen + NoOp aim

- **Status:** Fix applied after user confirmation; IDE compilation and automation
  execution pending.
- **Symptom:** A Shot that solves successfully is reported Invalid by native
  validation. The same inline Shot makes a CameraType graph Build fail.
- **Trigger / reproduction:** Set Placement.Mode=AnchorAtScreen, use a fixed-world
  placement anchor at (500,0,0), Distance=250, ScreenPosition=(0.2,-0.1), Aim.Mode=NoOp,
  Manual Focus and Manual FOV=90. SolveShot returns a valid fixed-rotation pose.
  Validate the ShotAsset or build a CameraType containing this Framing node:
  the new rule reports "AnchorAtScreen requires LookAtAnchor aim."
- **Root cause:** ValidateShot introduces an unsupported mode restriction instead
  of matching the existing SolveShot branches. SolveShot explicitly handles NoOp
  when choosing assumed rotation and when producing final rotation. This behavior
  is already covered by ShotSolver.AnchorAtScreenWithNoOpAim.
- **History / blast radius:** Reviewed Shot solver tests, framing node, native
  validation, shared Build collector and CameraInstance.RefreshTypeInterface.
  The latter refuses Type assets whose BuildStatus is Failed, so this is not
  merely an extra warning: a valid inline Shot can prevent instance evaluation
  after the graph is built. No math-node or transition behavior causes it.
- **Affected implementation:**
  `Private/DataAssets/ComposableCameraAssetValidation.cpp`, ValidateShot's
  ScreenAim restriction. Shared CollectTypeMessages forwards it into Build.
- **Touched files:** `Private/DataAssets/ComposableCameraAssetValidation.cpp`,
  `Private/Tests/ComposableCameraAssetValidationTests.cpp`, `Docs/DesignDoc.md`,
  `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`, and this log.
- **Fix:** Removed the extra LookAtAnchor-only restriction for AnchorAtScreen.
  NoOp now follows the solver's supported fixed-rotation behavior. Retained
  unknown-Aim-mode rejection and validation of anchors consumed by placement,
  LookAtAnchor aim or independent Focus modes.
- **Regression test:** `ComposableCameraSystem.Validation.AnchorAtScreenNoOp`
  verifies a valid solver result, ShotAsset native validation, inline CameraType
  native validation and graph Build. Negative cases also cover unknown Aim modes,
  invalid placement targets and invalid aim targets consumed by Focus. Tests
  updated but not executed.
- **Manual IDE verification:** Compile in Rider/VS, run the named regression and
  existing `System.Engine.ComposableCameraSystem.ShotSolver.AnchorAtScreenWithNoOpAim`,
  then Validate Assets on the reproduction Shot and build its inline CameraType.
  Project policy prohibits shell compilation or automation execution.
- **Prevention:** Before adding cross-mode restrictions, audit all solver switch
  branches and existing tests. Add validation-versus-runtime parity coverage.
- **Possible conflicts:** No global relaxation of target-index or unknown-enum
  checks. Focus may still consume an anchor while Aim is NoOp; the positive case
  uses Manual Focus and a negative case checks FollowAimAnchor independently.

## 2026-11-22 - Startup Level viewport restores a persisted camera roll

- **Status:** Initial investigation recovered the live view through native `MODE`.
  Subsequent user reproduction identified the exit/auto-reopen lifecycle; see the
  following entry for its fix and regression coverage.
- **Symptom:** The DefaultLevel editor viewport starts tilted before Play;
  it appears to have inherited a Shot camera.
- **Trigger / reproduction:** User launches UE5.6 and opens DefaultLevel without
  entering PIE. Read-only inspection of
  `Saved/Config/WindowsEditor/EditorPerProjectUserSettings.ini`,
  `LevelEditorViewportSettings.EditorViews`, finds the perspective entry at
  (-341.978789, 685.898024, 136.422477), with rotation
  (Pitch=0.279092, Yaw=-14.615797, Roll=-18.941204). The native editor `BugIt`
  command reports exactly the same live location and rotation.
- **Cause / mechanism:** UE5.6 `SLevelViewport.cpp` SaveViewportInfo stores the
  current full view rotation; LoadViewportInfo restores it, including Roll.
  This explains the tilt surviving launch. Evidence does not establish who
  originally introduced the Roll or prove a plugin startup takeover.
- **History / blast radius:** Reviewed earlier Shot preview aspect/display
  isolation fixes, all plugin SetViewRotation and active Level viewport consumers,
  ShotEditorViewportClient::RunSolverAndDriveCamera, native Sequencer camera-cut
  restoration, and UE Level viewport save/load. Shot preview camera setters target
  their own client. Native Camera Cuts can drive Level viewports independently.
- **Recovery:** Executed `MODE` without arguments in the live UE editor console.
  UE5.6 UUnrealEdEngine::Exec_Mode calls RemoveCameraRoll on perspective Level
  viewports and redraws them. Location, pitch, yaw and authored camera assets are
  untouched. Observed the main view become upright while the Shot Editor preview
  retained its distinct tilted composition. No Saved file was manually edited.
- **Touched files:** `Docs/TechDoc.md` and this log only; engine source read-only.
- **Regression / verification:** Manual case `StartupLevelViewportRollRecovery`:
  capture `BugIt`, clear an unlocked view with `MODE`, confirm upright Level view
  and unchanged Shot preview, exit normally and reopen the project, then confirm
  the Level view remains upright before PIE. Live recovery passed visually;
  shutdown/relaunch portion remains for the user.
- **Automation blocker:** The original producer is not reproducible from current
  evidence; the confirmed persistence boundary belongs to engine shutdown/startup
  and the user's live viewport configuration. No plugin function was changed.
  A synthetic plugin unit test would not reproduce that lifecycle; do not overwrite
  user config or close/relaunch their editor as an automation fixture.
- **Prevention:** Check cached editor rotation before modifying camera solvers.
  Release Pilot/Sequencer camera control and verify the editing view before exit.
  If a specific action recreates tilt or immediately overrides recovery, capture
  that ownership transition and add a focused regression for its actual writer.
- **Possible conflicts:** `MODE` clears Roll in all perspective Level viewports;
  it is a manual recovery, not a per-frame clamp. Active camera locks may reapply
  a legitimate cinematic Roll. Avoid globally removing Roll from Shot outputs.

## 2026-11-22 - Sequence auto-reopen recaptures a rolled shutdown viewport

- **Status:** Plugin-side lifecycle fix and automated regressions added. Static
  source review only; Rider/VS compilation, automation and restart acceptance pending.
- **Symptom:** Closing an automatically reopened Level Sequence leaves the Level
  viewport tilted permanently. The Shot itself must retain its authored Roll.
- **Trigger / reproduction:** Open a Level Sequence containing a tilted Shot with
  Camera Cuts controlling the Level viewport. Quit UE directly with the sequence
  open. Relaunch and allow asset restoration, then close the reopened Sequence.
  User reproduced the persistent tilt through this exact workflow.
- **Root cause:** UE5.6's editor-close broadcast includes both Level viewport
  persistence and asset-editor closure. A Level view saved before Sequencer closes
  contains the current cinematic Roll. On restart it is loaded as an editing view;
  native pre-animated capture can then cache that already-rolled pose. Native
  close restoration faithfully restores the polluted pose instead of leveling it.
  Engine references checked: MainFrameHandler::ShutDownEditor,
  SLevelViewport::OnEditorClose/LoadViewportInfo, FSequencer::Close and
  FPreAnimatedCameraCutEditorTraits::CachePreAnimatedValue/RestorePreAnimatedValue.
- **History / blast radius:** Builds on the earlier read-only saved-view diagnosis
  and successful `MODE` recovery. Audited native camera-cut restoration, all plugin
  viewport writers, Shot preview isolation, module live-Sequencer consumers,
  nested sequences, restore-position preferences and delegate teardown. Existing
  weak-pointer pruning used swap removal, which could reorder surviving sessions;
  it now preserves creation order for reverse restoration. Explicit close events
  remove instances retained by Shot Editor shared references before shutdown.
- **Fix:** Register OnPreSequencerInit to clear stale editing Roll before native
  capture for CCS sequences. Register OnShutdownPostPackagesSaved (before editor
  close/persistence) to disable cuts and invoke native pre-animated restoration
  for open CCS sessions, newest first, then clear residual unlocked Roll. Do not
  close asset tabs early; UE retains automatic reopening. No engine, asset or
  Saved-file edits, startup config deletion, runtime solver change or Tick clamp.
- **Scope:** Editor playback worlds only; legacy CCS actor/component bindings,
  Shot/Camera Instance sections and recursive subsequences. Roll normalization
  skips other worlds, orthographic views, disabled cinematic control and any
  actor/cinematic lock (including stale weak locks). Runtime/PIE and independent
  Shot preview clients remain outside the policy. Native position restoration
  honors the user's Restore Original Viewport on Camera Cut Unlock setting.
- **Touched files:** Editor module `.h/.cpp`,
  `Private/Sequencer/ComposableCameraSequencerViewport.h/.cpp`,
  `Private/Tests/ComposableCameraSequencerViewportTests.cpp`,
  `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`,
  and this log.
- **Regression tests:** `ComposableCameraSystem.Editor.SequencerViewport.`
  `StartupRollRecovery`, `ShutdownRestore`, and `Scope`. Tests exercise native
  Camera Cut capture/evaluation/close with nonzero Roll in isolated editor worlds,
  pre-init repair, close-cache removal while a shared reference survives, both
  restore-position preferences, a late evaluation before close, nested/instance
  scope and preservation of locked, opted-out, orthographic, PIE/preview and
  unrelated-world views. No real editor-shutdown broadcast or user-map writes.
- **Manual IDE verification:** Close UE, compile UE5_6Editor in Rider/VS, restart
  (editor-module header layout changed; do not rely on Live Coding). Run the three
  regressions, then repeat the user's actual exit/auto-reopen/close sequence.
  The locked Shot must still tilt; closing it must restore upright editing.
  Also verify ordinary camera cuts, legacy Shot and Camera Instance sequences,
  nested sequences and normal tab restoration. No shell build/test attempted.
- **Prevention:** Treat editor-view persistence and pre-animated camera capture as
  distinct lifecycle boundaries. Restore before persistence, normalize inherited
  editing state before capture, and test actual native camera ownership rather
  than a standalone rotator helper.
- **Possible conflicts:** Shutdown restoration affects the eligible sequence's
  other pre-animated state as native close would; it runs after package-save
  decisions and does not close tabs. Forced process termination/crashes skip the
  orderly shutdown hook; opening a CCS sequence still repairs an unlocked stale
  editing Roll. Intentionally rolled free editing views are leveled when opening
  CCS sequences; active Pilot/cinematic views retain their camera's Roll.

## 2026-11-22 - Viewport Scope test uses the wrong WorldType guard type

- **Symptom / reproduction:** Compile UE5_6Editor after adding
  `ComposableCameraSequencerViewportTests.cpp`. MSVC reports C2665 at the PIE
  and EditorPreview `TGuardValue<EWorldType::Type>` declarations (reported lines
  202 and 206), preventing the editor module and regressions from building.
- **Root cause:** `UWorld::WorldType` is a `TEnumAsByte<EWorldType::Type>` field.
  The guard used the bare enum as RefType and required an enum lvalue
  reference, which cannot bind to the wrapper through a value conversion.
- **History / blast radius:** Reviewed the lifecycle fix immediately above and
  earlier TGuardValue usage in this log. Searched all plugin source for WorldType
  guards; only these two declarations use the mismatched type. Verified the field
  in UE5.6 World.h, the guard constructor in UnrealTemplate.h and the wrapper's
  enum constructor in EnumAsByte.h. Production viewport behavior is unaffected.
- **Fix / touched files:** Use `TGuardValue<TEnumAsByte<EWorldType::Type>>` in
  both scopes in `Private/Tests/ComposableCameraSequencerViewportTests.cpp`.
  Add post-scope restoration assertions; update `Docs/TechDoc.md` and this log.
- **Regression test:** Existing
  `ComposableCameraSystem.Editor.SequencerViewport.Scope` now explicitly checks
  restoration to Editor after both temporary world-kind changes, in addition
  to preserving Roll while each excluded kind is active.
- **Verification:** Static checks only. Recompile in Rider/VS and run Scope;
  no shell build or automation attempted. The overall lifecycle fix still
  requires its three regressions and manual quit/relaunch acceptance.
- **Prevention:** Inspect actual UE field storage before selecting a mutable
  reference template argument; do not infer it from the enum used for assignment.
- **Possible conflicts:** Test-only type correction; no API, reflection, runtime
  behavior or serialized data changes. Each guard restores the wrapped field
  before later tests use the same world.

## 2026-11-22 - Shot Editor Recent mixes source identity into wide stale captions

- **Symptom / reproduction:** Open a standalone Shot asset, a Sequence instance and
  a legacy Shot Section, then open Recent. Asset/node/instance/Section entries look
  alike; long Sequence/track/time breadcrumbs stretch the menu. Rename an asset or
  edit a Section label after opening it: non-instance entries still show the saved
  caption. The toolbar tooltip incorrectly says history lasts only one session.
- **Why / root cause:** The menu used one unbounded text label for every source
  kind, refreshed only instance binding names, and retained an obsolete tooltip
  from before history gained per-project persistence.
- **History / blast radius:** Reviewed the 2026-10-13 deleted-Shot history fix,
  native binding rename tests, history persistence, all supported host types and
  reopen actions. Keep pruning, ownership checks, weak captures, click revalidation,
  deduplication, recent ordering and saved path/label format intact.
- **Fix / touched files:** Add private Widgets/ComposableCameraShotRecentMenu.h/.cpp
  to describe live sources and build constrained multi-line rows. Wire it into
  SShotEditorRoot.cpp: type icon/badge, current-host marker, context, Section timing
  and source mode, full tooltips, scroll limit and corrected persistence text.
  Update comments in SShotEditorRoot.h and ComposableCameraShotEditorHistory.h;
  tests in ComposableCameraShotEditorHistoryTests.cpp; EditorDesignDoc.md, TechDoc.md
  and this log. No runtime, history serialization or reflected layout changes.
- **Regression test:** ComposableCameraSystem.ShotEditor.RecentPresentation covers
  same-name asset folders, asset/binding renames, complete long labels/tooltips,
  Section source/label/time/row differences, open bounds, node owner and null fallback.
  Fixtures are unsaved and never touch the history singleton or user settings.
  Existing RecentHistoryValidity and CameraInstance.Rename retain ownership and
  end-to-end menu rename coverage.
- **Verification:** Static source/API and diff checks only. Compile in Rider/VS;
  run RecentPresentation, RecentHistoryValidity and CameraInstance.Rename. Inspect
  Recent with mixed sources and long names, hover for full paths, scroll a full
  history, use keyboard selection, reopen an item and verify Current moves. Restart
  and confirm persistent entries still reopen. No shell build/test launch.
- **Prevention:** Separate display fields from persisted fallback labels; constrain
  layout without truncating data, and format live metadata for every supported kind.
- **Possible conflicts:** Native custom-content menu entries must keep existing
  FUIAction lifetime checks; the formatter must stay menu-open-only. Referenced
  Shot assets are named through soft paths without loading. Zero-based Section row
  numbers match the existing header/Sequencer convention; no timing edits occur.

## 2026-11-22 - Recent presentation adds const to UE5.6 binding-label receivers

- **Symptom / reproduction:** Compile UE5_6Editor after the Recent menu formatting
  change. ComposableCameraShotRecentMenu.cpp reports C2662 at both
  GetObjectDisplayName calls (reported lines 72 and 90).
- **Why / root cause:** Both instance and Section branches declared their Scene
  as const auto*. GetTypedOuter<UMovieScene>() returns UMovieScene* even on a const
  host, but the extra qualifier prevents calling UE5.6's non-const display-name
  getter. The existing TechDoc gotcha was missed during the preceding change.
- **History / blast radius:** Reviewed prior GetObjectDisplayName const failures
  in the breadcrumb/Inspect paths and the Recent ownership/presentation entries.
  Audited plugin call sites; checked MovieScene.h/.cpp and UObjectBaseUtility.h
  in UE5.6. The getter reads display overrides and native binding names; no menu
  ordering, source ownership or label precedence change is required.
- **Fix / touched files:** Keep explicit UMovieScene* receivers in both branches
  of Widgets/ComposableCameraShotRecentMenu.cpp. Extend
  Tests/ComposableCameraShotEditorHistoryTests.cpp and the existing TechDoc gotcha;
  record this entry. No casts, public API, headers or reflected layout changes.
- **Regression test:** ComposableCameraSystem.ShotEditor.RecentPresentation already
  exercises both binding-label paths and native renames. Add checks that both
  descriptions preserve the owning Scene's signature despite the non-const API.
- **Verification:** Source/API and diff checks only. Recompile the same UE5_6Editor
  target in Rider/VS, then run RecentPresentation and CameraInstance.Rename.
  No command-line build or automation run attempted.
- **Prevention:** Check the actual UE getter qualifier before choosing a local
  pointee type. Use explicit UMovieScene* for binding-label access; review existing
  API gotchas when adding another consumer.
- **Possible conflicts:** None expected; local pointer qualifier correction only.
  Recent formatting, persistence, liveness checks and runtime evaluation stay intact.


## 2026-11-22 - Whole-codebase static review: open findings

Review baseline: plugin commit `1080050`, UE5.6.1. Full evidence and class/layer assessment: [CodeReview-2026-11-22.md](CodeReview-2026-11-22.md). All entries below remain **Open / unfixed**. Production implementation was not edited. Static reasoning is not an IDE reproduction or compile pass. Six regression tests were added; expected to expose current behavior, not asserted to have run.

History/blast-radius pass: reviewed ContextStack/EvaluationTree tests, typed-storage and GC patterns, Patch handle lifetime fixes (2026-09-29 / 2026-10-05), LiveEdit resource-node refresh (2026-10-02), and recent graph/Float-Double/TransitionTable validation work. Existing empty-exec-chain fallback and EnsureContext move-to-top semantics were excluded from definite defects. Source paths and affected consumers are listed per entry.

### CR-01 节点内同步退出归为误用，Patch 遍历另行核对

- 2026-11-22 初评把节点内 Pop 与 Patch 回调插入数组一并列为 P1。2026-11-27 按项目负责人明确的节点职责修订。
- 节点只负责求值，外部控制器管理退出。Manual.CR01.ReentrantContextPop 在节点 Tick 直接终止当前 Context，超出使用约定。ContextStack.cpp:460 调用求值、:461 写回旧索引，代码前提仍在。内置节点实现未找到直接退出调用。如有受支持的外部同步调用链，再以该入口重评。
- PatchManager.cpp:413 遍历 ActivePatches，CanRemain 回调中若调用同一 Manager 的 AddPatch，会在 :338 修改集合。Manual.CR01.ReentrantPatchInsert 独立待核，尚无运行验证。
- 此次修订仅调整审查文档与 BugLog。机制、范围及原测试说明见 CodeReview-2026-11-22.md 的 CR-01。
- 2026-12-02 整体复查发现外部蓝图 `OnDestroyed -> PopCameraContext` 也可同步触发相同旧索引写回；此入口不依赖节点内部退出，详见末尾 CR-R1。原有节点职责约定保持。

### CR-02 [P1] Context 名称被当作实例身份，重入期间替换仍存活 Director

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 同 Outer+Name 的 NewObject 可能原址替换旧对象，旧 snapshot / callback 引用被重新解释；旧完成事件还可能清理新一代实例。出现状态重置、提前销毁、黑屏/无相机。
- **Exact trigger / repro:** Gameplay → UI；以 2 秒 Transition pop UI；2 秒内再激活 UI。继续重复 pop/re-enter，使多个同名退出过程重叠。
- **Why / root cause:** EnsureContext 只查 Entries，以固定 Director_<ContextName> + PCM Outer 调用 NewObject。PendingDestroyEntries 中仍可能有同名 Director。Pop 完成回调 :282–293 和 demotion 回调 :353–363 也只按 ContextName 查 pending 实例。临时 Context 分支已用 MakeUniqueObjectName，命名 Context 分支没有。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraContextStack.cpp:52`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: None: manual regression specification only; concrete blocker below.
- **Fix:** Not implemented. Proposed direction: ContextName 仅作逻辑键；Director 使用唯一 UObject 名，ContextEntry 持有独立 generation/handle。退出回调捕获确切 entry 身份，不能只匹配 FName。
- **Regression test/spec name:** `Manual.CR02.ReenterPendingContext`.
- **Test blocker / IDE verification:** 重构同名存活 UObject 及其子对象可能直接触发引擎断言，不能安全放进本轮普通 suite。IDE 同时监视两代 Director 指针、对象名与 pending 条目，运行上述步骤。引擎行为已对照本机 UE5.6 UObjectGlobals.cpp 的同名替换分支；未运行复现。
- **Prevention:** 逻辑名称、UObject 名称、运行时实例身份分离；测试至少两代同名对象重叠。
- **Possible conflicts / blast radius:** ContextStack 延迟销毁、Mesh temporary contexts、Async cutscene、Transition delegates。

### CR-03 [P1] 删除非顶层 Context，仍在混合的快照源相机被销毁

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 过渡源突然变默认 Pose，镜头位置/FOV跳变并报错。共享 snapshot 的结构寿命与资源寿命不一致。
- **Exact trigger / repro:** [Base, A, B]，B 正在从 A 做长时间 live blend。过渡完成前 PopContext(A)。B 的 ReferenceLeaf 仍指向 A 的 snapshot，但 A 的 Actor 已被标记销毁。
- **Why / root cause:** PopContext 非顶层分支立即 DestroyAllCameras。ReferenceLeaf 只共享 SnapshotRoot，明确不拥有 Actor 生命周期；EvaluationTree.cpp:17 检测相机失效后返回默认 Pose。TSharedPtr<Node> 存活不等于 Actor 未被 Destroy。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraContextStack.cpp:158`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: Source/ComposableCameraSystem/Private/Tests/ComposableCameraReview20261122Tests.cpp.
- **Fix:** Not implemented. Proposed direction: 给共享求值源明确的资源拥有权/lease；最后读者释放后再销毁相机。只延迟到某一个 Transition 完成，也不足以覆盖多个 snapshot 读者。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.ReferencedSourceSurvivesNonTopPop`.
- **Test blocker / IDE verification:** 已添加非崩溃自动化：只检查源 Actor 生存，不继续访问失效叶子。未编译/运行。
- **Prevention:** 跨 Context 测试必须覆盖删除中间层、反向切换、多个快照持有同一叶子。
- **Possible conflicts / blast radius:** EvaluationTree.DestroyAll / DestroySubtreeCameras / PendingDestroyOldRoots、所有 Context 销毁入口。

### CR-04 [P2] Resume 当前相机，会销毁自己并重新安装失效叶子

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 合法重复请求导致当前镜头失效；接口没有表达“只能移交全新且未被树拥有实例”的前置条件。
- **Exact trigger / repro:** D.ResumeCamera(Camera, nullptr, Identity) 连续调用两次；第二次调用前 Camera 仍有效，之后已被 Destroy。也可对 D.GetRunningCamera() 调 Resume。
- **Why / root cause:** ResumeCamera 只校验输入 IsValid，随后无条件 OnActivateNewCamera。EvaluationTree.cpp:295 的 cut 路径销毁旧子树，再安装指向同一 Actor 的 NewLeaf；有 Transition 时，完成后销毁左分支也能销毁右分支共用 Actor。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraDirector.cpp:166`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: Source/ComposableCameraSystem/Private/Tests/ComposableCameraReview20261122Tests.cpp.
- **Fix:** Not implemented. Proposed direction: 定义 Resume 的幂等/所有权语义。相同实例短路或更新现有叶子；销毁时排除仍被目标分支拥有的 Actor。跨 Director 移交也需显式协议。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.ResumeSameCamera`.
- **Test blocker / IDE verification:** 已添加自动化；未编译/运行。
- **Prevention:** 所有接受现有 Actor 的 API 都测试 same instance、already-owned、invalid 三种输入。
- **Possible conflicts / blast radius:** PCM.ResumeCamera、Director、EvaluationTree 的 cut 与 collapse 路径。

### CR-05 [P1] GC 清除引用镜像后，字节存储仍返回旧 UObject 指针

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 已销毁引用重新出现；RuntimeDataBlock 的 IsA 或后续节点访问可产生 use-after-free。强引用保活解决普通回收，不解决强制销毁/引用消除。
- **Exact trigger / repro:** 写入 Actor/Object 参数或 slot；被引用 Actor 被 Destroy，GC/引用收集器清除引用。再次 ReadValue/Get，仍取得原字节中的指针。新增测试用合法 FReferenceCollector rewrite 模拟清除，避免实际解引用已释放内存。
- **Why / root cause:** RuntimeDataBlock::AddReferencedObjects 只遍历 ActorReferenceSlots/ObjectReferenceSlots。ReadValue 在头文件 :391 从 Storage memcpy 后调用 Result->IsA，没有读取被 GC 更新的镜像。ParameterBlock.cpp:56 / ParameterBlock.h:429 同样只更新引用 map、Get 仍读 Values 字节。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraRuntimeDataBlock.cpp:85`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: Source/ComposableCameraSystem/Private/Tests/ComposableCameraReview20261122Tests.cpp.
- **Fix:** Not implemented. Proposed direction: 引用只保留一个可写权威存储；读 Actor/Object 时使用 GC 可见 slot，或严格同步收集器写回。审计所有 memcpy、复制参数块、ApplyParameterBlock、RefreshAllReferenceSlots 路径。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.RuntimeReferenceElimination；ComposableCameraSystem.Review20261122.ParameterReferenceElimination`.
- **Test blocker / IDE verification:** 两个安全自动化已添加；未编译/运行。它们验证收集器写回契约，不等价于已完成真实 GC / Actor destruction 集成测试。
- **Prevention:** GC 测试同时覆盖“引用保持活跃”和“引用被清除”；镜像存储必须说明双向同步规则。
- **Possible conflicts / blast radius:** RuntimeDataBlock、ParameterBlock、TypeAsset 参数应用、Modifier/Patch 参数、Blueprint 动态 pin。

### CR-06 [设计待定] 跨 Context 的 live 与 freeze 使用不同的源输出

- **Date / status:** 2026-11-22; Open, static finding, not yet fixed or IDE-verified.
- **Symptom / impact:** 过渡起始即跳变，Patch 的位置/旋转修改也会丢失。源 Patch 在退出混合期间不再推进。
- **Exact trigger / repro:** A 原始 FOV=90，Context Patch 改到30；A→B 长时间过渡，bFreezeSourceCamera=false。过渡源取90而不是前一帧可见的30；切换 freeze=true 时现象不同。
- **Why / root cause:** Director.cpp:697 在树求值后才 Apply Patch。ReferenceLeaf 直接 SnapshotRoot->Evaluate，只取树输出。freeze=true 分支却从 SourceDirector.LastEvaluatedPose 缓存已加 Patch 的结果；两条路径的源 Pose 不一致。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraEvaluationTree.cpp:80`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: Source/ComposableCameraSystem/Private/Tests/ComposableCameraReview20261122Tests.cpp.
- **Fix:** Not implemented. Proposed direction: 定义被引用的是整个 Context 输出快照，而不仅是基础树；保留 overlay 层状态且仍保持 DAG，不能简单恢复为调用 live Director::Evaluate。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.LiveAndFrozenSourcePatch`.
- **Test blocker / IDE verification:** 2026-11-27 改用真实创建跨 Context 树的函数，以 25% 权重分别断言当前 live 82.5°、freeze 37.5°。待 IDE 运行。输出差异可静态确定，是否要求连续切出、进入过渡后是否推进源 Patch 需设计确认。
- **Prevention:** 每增加一层后处理，都测试它是否参与 push/pop 过渡与 frozen/live 两种 source。
- **Possible conflicts / blast radius:** PatchManager、Context transition、snapshot DAG、每帧 memoization。

### CR-07 [P2] 项目 TransitionTable 只 Get，不加载；冷启动忽略配置

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 表规则无声跳过，退回 exit/enter transition 或 cut；PIE 与冷启动结果不同。Cook 是否包含该资产还需要独立验证。
- **Exact trigger / repro:** 仅在项目设置配置 TransitionTable，不通过关卡/其他对象强引用；关闭编辑器后冷启动 Standalone/打包程序，触发只存在于表中的规则。
- **Why / root cause:** ProjectSettings 持有 TSoftObjectPtr TransitionTable。ResolveTransition 只调用 Get()；Runtime 对该配置项没有预加载/持有路径。编辑器曾打开资产时可能碰巧成功，Get 不会请求加载。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Core/ComposableCameraPlayerCameraManager.cpp:1081`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: None: manual regression specification only; concrete blocker below.
- **Fix:** Not implemented. Proposed direction: PCM/Subsystem 初始化时预加载并强持有表；显式定义未就绪行为与 cook 依赖。避免首次镜头切换才同步读盘。
- **Regression test/spec name:** `Manual.CR07.TransitionTableColdStart`.
- **Test blocker / IDE verification:** 需要真实保存且只由 ini 引用的资产、冷启动/cook fixture；临时 NewObject 无法覆盖。项目禁止 shell 启动编辑器/打包/测试。本轮只核对代码；IDE 冷启动时对 ResolveTransition 断点检查 IsPending/Get。
- **Prevention:** SoftObjectPtr 配置项审计四件事：加载时机、强引用、错误回退、cook 可达性。
- **Possible conflicts / blast radius:** ProjectSettings、ResolveTransition、AssetManager/cooking；与已有表内容验证问题不同。

### CR-08 [P1] 图重建跳过空模板后压缩索引，恢复连线指向错误节点

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 缺失类、损坏/迁移资产中的一个空槽，会影响其他完整节点；打开再保存可能扩大资产损坏。
- **Exact trigger / repro:** NodeTemplates=[null,A,B]，FullExecChain 或数据线保存为1→2。RebuildFromTypeAsset 后创建数组只有[A,B]，原 index2 越界、index1 指向B；继续 Sync/save 可持久化丢线/错线。
- **Why / root cause:** RebuildPhase_CreateCameraGraphNodes :1240 遇 null continue，:1281 用 Add 写紧凑数组；NodeIndex 保留原始 i。随后 :1369 的 pin 恢复及 :1544 的 exec 恢复却用原始序列化索引直接访问紧凑数组。Compute 分支有相同结构。
- **Affected source (not edited):** `Source/ComposableCameraSystemEditor/Private/Editors/ComposableCameraNodeGraph.cpp:1240`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraReview20261122GraphTests.cpp.
- **Fix:** Not implemented. Proposed direction: 恢复阶段保持原索引槽位（SetNum + 按 i 赋值）或显式 old-index→node map；null endpoint 单独报诊断。camera/compute/data/exec/variable wires 一起覆盖。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.GraphPreservesIndicesAcrossNullTemplates`.
- **Test blocker / IDE verification:** 已添加 exec edge 用例；未编译/运行。修复时需扩展 compute/data/variable wires 和 save/reload identity 用例。
- **Prevention:** 序列化索引不能在恢复中隐式压缩；缺失条目不能破坏其他条目。
- **Possible conflicts / blast radius:** NodeGraph round-trip、TypeAsset、变量连接、compute chain、资产迁移。

### CR-09 [P1] MixingCamera 空子相机条目在 BeginDestroy 空指针崩溃

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 正常编辑配置错误可以导致编辑器 teardown 崩溃；错误延迟到 GC 才出现，很难定位原始配置。
- **Exact trigger / repro:** MixingCameraNode.Cameras 添加条目，CameraClass 留空；通过 PCM 激活后退出 PIE/触发节点 GC。或运行中外部销毁子 Actor 后回收节点。
- **Why / root cause:** OnInitialize 将 CreateNewCamera 返回值无条件 Add 到 CameraInstances；空 CameraClass 或 spawn 失败可返回 null。BeginDestroy 对每个条目直接 CameraInstance->Destroy。TickCameras 与 OnLiveEditRefresh 反而有空/有效性检查。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraMixingCameraNode.cpp:188`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: None: manual regression specification only; concrete blocker below.
- **Fix:** Not implemented. Proposed direction: 初始化报告无效条目；销毁只访问 IsValid 子 Actor，且统一进入显式节点 teardown 生命周期。不要随意删数组元素，需保持与权重槽位一一对应。
- **Regression test/spec name:** `Manual.CR09.MixingNullChildTeardown`.
- **Test blocker / IDE verification:** 当前 BeginDestroy 无保护，直接调用会杀死默认同进程运行器；本轮未增加进程隔离。IDE 保存工作后按上述步骤复现，断点放 :190 检查 null。修复后补自动化销毁用例。
- **Prevention:** 构造失败路径与销毁路径成对测试；BeginDestroy 不能假设所有子资源都创建成功。
- **Possible conflicts / blast radius:** Mixing 的权重索引、PCM.CreateNewCamera、LiveEdit refresh、World teardown。

### CR-10 [P2] OcclusionFade 世界材质修改没有与相机停用同步释放

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 切镜头后残留透明效果；多个节点相互覆盖恢复结果。运行时直接把 OcclusionMaterial 改为空后继续 Tick，也会留下已有 override。2026-11-28 更正：编辑器 Live Edit 走 RefreshLiveEditState → OnInitialize，会先恢复材质；该操作不能当作此 Bug 的复现。
- **Exact trigger / repro:** A 开启 OcclusionFade，遮挡物已透明；切到不再求值 A 的 B（或销毁 A，但暂不 GC）。材质仍透明。另一路：A/B 同时 override 同一组件，A 先恢复，B 后恢复自己记录的 A 的 MID。
- **Why / root cause:** RestoreAllOverrides 只在重新初始化/BeginDestroy 等路径调用；CameraBase::EndPlay :294 只清 Action delegates，未通知节点释放世界资源。被悬停 Context 的节点甚至未销毁。:408 直接写回原材质，也不检查当前 slot 是否仍由本节点拥有。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraOcclusionFadeNode.cpp:60`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: None: manual regression specification only; concrete blocker below.
- **Fix:** Not implemented. Proposed direction: 提供明确 OnDeactivate/Shutdown 资源释放，挂到相机销毁与 Context suspend/resume 生命周期；共享材质 override 采用 owner/token 协调，避免盲写旧材质。
- **Regression test/spec name:** `Manual.CR10.OcclusionOverrideReleaseAndOverlap`.
- **Test blocker / IDE verification:** 需要带可见 material slot 的真实 mesh/occlusion 材质与重叠相机 fixture，现有测试无此集成场景；本轮未创建二进制资产。IDE 分别检查不 GC 的切镜头、两相机重叠、清空材质三条路径。
- **Prevention:** GC 负责回收内存，不能代替 gameplay 资源释放；所有修改外部组件的节点都要定义撤销权。
- **Possible conflicts / blast radius:** CameraBase lifecycle、Context suspend、Mixing/Impulse 同类资源节点、其他材质修改系统。

### CR-11 [P2] ViewTarget 代理丢失 AspectRatio 与 PostProcessBlendWeight

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 切换到标准代理后源画幅 2.39 变为约 1.7778，已生效的手动后处理权重从 0.25 变为 1.0。
- **Exact trigger / repro:** SetViewTarget 指向普通 CameraActor，constrain=true，比例 2.39，启用一项明显的 PP override 并设权重 0.25。在没有其他修改时比较源组件与 PCM 最终 POV。
- **Why / root cause:** 代理读取完整 FMinimalViewInfo，只复制部分字段；未传 AspectRatio、AspectRatioAxisConstraint、PostProcessBlendWeight。PCM.cpp:1528–1535 从代理相机自己的 CameraComponent 取这些值，并非源相机。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraViewTargetProxyNode.cpp:34`.
- **Touched files:** this BugLog, `Docs/CodeReview-2026-11-22.md`, shared review-test note in `Docs/TechDoc.md`. Regression source: None: manual regression specification only; concrete blocker below.
- **Fix:** Not implemented. Proposed direction: 定义 Pose 与最终 View metadata 的完整传递契约。Proxy 路径同步源 component 的非 Pose 元数据，或使用独立 view-state 载体；检查切换结束后的恢复。
- **Regression test/spec name:** `Manual.CR11.ProxyViewMetadata`.
- **Test blocker / IDE verification:** 需真实 PlayerController/PCM camera update 与视口输出 fixture；仅测 Node 无法覆盖 PCM 从 RunningCamera component 取值的下游路径。本轮未引入该集成 fixture。IDE 对比普通 PCM 与 CCS 的 final POV 字段。
- **Prevention:** FMinimalViewInfo adapter 做字段对照表；每个未复制字段必须说明所有权与默认行为。
- **Possible conflicts / blast radius:** SetViewTarget、LevelSequence camera cuts、projection、PostProcess 层合成。

### CR-12 [P2] Dynamic FOV 对外可配置，运行实现完全未消费

- **Date / status:** 2026-11-22 opened; production fix implemented 2026-12-01, IDE compile/runtime verification pending. Original proposal and test limitations below are historical; see the 2026-12-01 repair entry.
- **Symptom / impact:** 节点 Details、pin tooltip 明确承诺的功能不生效；现有 LiveEdit/参数测试只证明值可编辑，不证明功能存在。
- **Exact trigger / repro:** 设置 bDynamicFov=true，指定不同距离/尺寸的目标并改变 DesiredTargetViewportSize 或 Min/MaxFoV；镜头始终输出静态 FieldOfView。
- **Why / root cause:** OnTickNode 仅 SetFieldOfViewDegrees(FieldOfView)。bDynamicFov、ActorsForDynamicFoV、Min/MaxFoV、FoVDamping、DesiredTargetViewportSize 仅用于声明/展示/测试参数，不参与任何运行时动态 FOV 计算。
- **Affected source (not edited):** `Source/ComposableCameraSystem/Private/Nodes/ComposableCameraFieldOfViewNode.cpp:7`.
- **Touched files:** this BugLog, the two dated review reports, `Docs/TechDoc.md`, and `Source/ComposableCameraSystem/Private/Tests/ComposableCameraReview20261122Tests.cpp`.
- **Fix:** Not implemented. Proposed direction: 确认此功能应实现还是废弃。实现则定义目标 bounds、多目标 framing、视口比例、阻尼与无效目标策略；废弃则显式隐藏/迁移参数并更新提示。
- **Regression test/spec name:** `ComposableCameraSystem.Review20261122.DynamicFovHonorsConfiguredRange`.
- **Test blocker / IDE verification:** 2026-11-27 增加有体积目标、缩放 1 与 2 的节点行为测试。输入 Pose 为 35°，动态范围 30°～40°，静态值 79°。断言公开上下限，无需指定多目标构图公式。待 IDE 编译与运行。
- **Prevention:** 为每个对外功能至少增加行为级断言；反射、pin 与序列化测试不能代替行为测试。
- **Possible conflicts / blast radius:** FieldOfViewNode、LiveEdit、CompositionFraming、HitchcockZoom 的职责划分。

**2026-11-27 复核。** 逐项条件和流程见 [CodeReview-2026-11-27.md](CodeReview-2026-11-27.md)。CR-02 的身份冲突与退出回调能否继续推进分别判断。CR-03 自动化改为有效 PCM Outer、三层真实激活并从外部按名 Pop。CR-04 限定原生 Resume 入口。CR-07 的实际资产对为 C_BasicThirdPerson → C_Fixed，表命中时 5 秒，未驻留时按当前资产回退为 0.5 秒。CR-08 只有后续同步并保存才会持久化错线。CR-09 可检查实例数组，无须运行到空槽销毁。CR-10 补充了 A、B 两种释放次序。CR-01 的 Patch 风险目前只确认同管理器插入时的遍历前提，无内置违规调用实证。

### 2026-11-28 · CR02～CR12 自动化覆盖更新

上述条目原先记录的手工 fixture 阻碍已补自动化契约覆盖。两轮自审后共 32 个叶测试，统一命令为 `Automation RunTests ComposableCameraSystem.Review20261122`。当前生产源码推演为 26 项缺陷测试失败、6 项行为对照通过；这是预测，尚无 IDE 编译或 UE 执行结果。生产缺陷状态继续 Open。真实 GC、完整 PIE 调度、项目冷启动/cook 和最终渲染仍在覆盖边界之外。

| ID | 前缀下的测试后缀 |
|---|---|
| CR02 | `CR02.PendingContextReentry.LiveCameraSurvivesOldFinish`、`CR02.PendingContextReentry.OverlappingPopsCleanTheirOwnCameras`、`CR02.PendingContextReentry.OverlappingTransientDemotions` |
| CR03 | `CR03.ReferencedSourceSurvivesNonTopPop`、`CR03.FrozenSourceKeepsCapturedPoseAfterNonTopPop`、`CR03.SharedSourceOutlivesFirstBlend` |
| CR04 | `CR04.ResumeSameCamera`、`CR04.ResumeSameCameraWithBlend`、`CR04.ResumeDifferentCameraStillCutsAndBlends`、`CR04.ResumeCurrentDuringContextBlend.Cut`、`CR04.ResumeCurrentDuringContextBlend.Blend`、`CR04.ResumeOutgoingCamera.Cut`、`CR04.ResumeOutgoingCamera.Blend` |
| CR05 | `CR05.RuntimeReferenceElimination`、`CR05.ParameterReferenceElimination`、`CR05.ActorReferenceElimination` |
| CR06 | `CR06.LiveAndFrozenSourcePatch` |
| CR07 | `CR07.FirstResolutionUsesConfiguredTable` |
| CR08 | `CR08.GraphPreservesIndicesAcrossNullTemplates`、`CR08.SurvivingExecAndDataEdgesKeepTheirEndpoints`、`CR08.PackageRoundTrip.DenseControl`、`CR08.PackageRoundTrip.MiddleHole`、`CR08.PackageRoundTrip.MiddleHoleLegacyOrder` |
| CR09 | `CR09.MixingSkipsEmptyChildDuringTeardown` |
| CR10 | `CR10.SuspendingContextRestoresMaterial`、`CR10.OverlappingFadeOwnersReleaseInAcquisitionOrder`、`CR10.OverlappingFadeOwnersReleaseInReverseOrder`、`CR10.DestroyingCameraRestoresMaterialBeforeNodeGC`、`CR10.ClearingRuntimeMaterialRestoresPreviousOverride`、`CR10.ProximityAcquiresAndReleasesFromRealCameraTicks` |
| CR11 | `CR11.ViewTargetProxyMatchesSourceInFinalCache` |
| CR12 | `CR12.DynamicFovHonorsConfiguredRange` |

测试位于 Runtime Private/Tests 的 `ComposableCameraReview20261122Tests.cpp`、`ComposableCameraReviewContextTests.cpp`、`ComposableCameraReviewTransitionTableTests.cpp`、`ComposableCameraReviewNodeTests.cpp`，共用 `ComposableCameraReviewTestFixture.h`。Editor Private/Tests 的 `ComposableCameraReview20261122GraphTests.cpp` 覆盖图重建及磁盘 round-trip。Mixing/Occlusion 两个 header 增加开发测试 friend；Mixing 的实际 BeginDestroy 在最终 Destroy 调用处增加仅开发测试编译的 per-instance 观察入口，测试只拦截无效对象，正常子 Actor 仍实际 Destroy。未修复生产缺陷或改变运行时公共 API。

测试约束包括临时设置及帧号按作用域恢复、独立世界显式派发 Actor BeginPlay/EndPlay、合成磁盘包使用唯一挂载点且结束自动删除。GC 测试使用仍存活的目标；空子相机测试保留原坏槽进入真实 BeginDestroy，以观察入口阻止空指针解引用。CR07 从隔离 ini 导入路径并检查真实激活的过渡；CR10 注入确定命中，检查实际材质槽；CR11 通过代理独有位移证明最终 POV 来自 CCS。

### 2026-11-28 · 测试自审发现与修正

- **状态与范围：** 以下为测试实现缺陷及覆盖缺口，已修改源码，待 IDE 验证。生产 CR02～CR12 未修复。回归前缀统一为 `ComposableCameraSystem.Review20261122`。
- **生命周期前提错误：** 原世界没有 GameMode，只调用 World::BeginPlay；Actor 未进入 Play，EndPlay 相关断言缺少真实前提。共享 `ComposableCameraReviewTestFixture.h` 改为 NotifyBeginPlay，并由真实 PlayerController 创建 PCM；CR02/03/04/09/10/11/12 断言 HasActorBegunPlay。避免方式：先验证生命周期状态，再判断退役行为。影响范围：所有共享此世界的测试；不覆盖 GameMode、网络、定时器或完整 PIE 调度。
- **CR02/04 断言过度约束：** 以 Director 身份变化/必须存在自混合树为修复要求，可能拒绝有效的复用/幂等实现。ContextTests 和基础 Tests 改为观察相机存活、下一帧输出、完成后的选中状态；补 transient 退出、跨 Context 树内 Cut/Blend、不同相机对照。回归为表中 CR02/04 全组。危险终帧回调在遍历外派发，先证明真实 PCM 会推进它们。避免方式：验证公开行为；将防崩观察方式的局限写明。影响范围：同名 pending、树收敛及引用寿命。
- **CR03/05/06/12 输出覆盖不足：** 仅看共享树/单次读取/单帧数值，可能漏掉静止快照、raw copy 复活已清除引用、未执行节点或固定 FOV 假实现。基础 Tests 增加最终 PCM 多帧位置、冻结对照、GC 无关槽保留、CopyRawTo/TryCopySlot/真实输入解析、live/frozen 第二帧、FOV 大小/距离/视口占比响应。回归为表中对应组。避免方式：前置正控＋真实消费者＋下一次操作。影响范围：上述测试；GC collector 仍为 Mock，FOV 未指定完整公式或阻尼曲线。
- **CR07/08 缺少持久化入口：** 原过渡表测试直接赋配置，原图测试只有 Camera 链瞬态对象，无法证明 ini 导入及 Compute/变量线保存重载。TransitionTableTests 增加隔离 ini 和真实 A→B 激活；GraphTests 增加输入/输出包各一次保存加载、双链 exec/data/Get/Set、legacy、dense 对照。回归为 CR07 与 CR08.PackageRoundTrip 三项。避免方式：检查独立加载对象与端点身份，允许 Sync 合法重排索引。影响范围：临时挂载/配置缓存；按作用域清理，未改项目资产或 ini。
- **CR09 Mock 观察点错误：** 原测试用另一回调检查提取循环，然后移除坏槽才 BeginDestroy；在生产回调里增加有效性检查的正确修复仍可能报错。NodeTests 与 Mixing 节点头/源改为原数组进入真实 ConditionalBeginDestroy，最终 Destroy 前观察并只拦截无效对象。回归 CR09.MixingSkipsEmptyChildDuringTeardown，正常子 Actor 必须真实销毁。避免方式：Mock 只替代危险的最终副作用，观察点必须位于有效性判断之后。影响范围：开发测试编译下的私有成员和分支，无测试绑定时继续原销毁路径。
- **CR10 触发路径与断言不足：** 原用例只有一种重叠释放顺序、一个材质槽，遗漏 Actor EndPlay 与运行时清空；“Live Edit 清空也残留”的报告还忽略了刷新会重新初始化。NodeTests 增加两种顺序/三槽、销毁前后、运行时 null Tick 与真实 RefreshLiveEditState 对照；回归为表中 CR10 五项。报告已更正 Live Edit 结论。避免方式：外观相同的字段编辑必须沿实际刷新路径核对；多拥有者同时存在不规定材质优先级，仅剩一位时验证该位的效果。影响范围：生命周期、材质所有权、Live Edit；命中检测和 GPU 渲染未覆盖。
- **CR11 可绕过待测代理：** 引擎 Super::DoUpdateCamera 也直接采样目标 CameraActor；仅比较源/最终 metadata，可能在 CCS 被绕过时假通过。NodeTests 增加代理 OnPostTick 特有位移、两帧 Tick 次数和源字段变化，检查最终 cache 确实带有 CCS 标记。回归 CR11.ViewTargetProxyMatchesSourceInFinalCache。避免方式：建立待测路径独有的可观察输出。影响范围：观察委托按作用域解绑，检查到最终 POV，不声称验证渲染像素。

### 2026-11-28 · 第二轮测试 CR

- **状态：** 测试源码已加固，待 IDE 编译及 UE 运行。生产缺陷未修复。涉及基础 Review20261122Tests.cpp、NodeTests.cpp、GraphTests.cpp、Mixing 节点头/源，以及 TechDoc、EditorDesignDoc、审查报告和本日志。
- **CR09 误报：** 旧观察点位于裸 Destroy 前；若在两者间加有效性检查，正常修复仍报 InvalidDispatches。根因为观察点记录“进入循环”，未封装最终操作。本轮将两者合为私有 DispatchChildDestroy，选择/判空在其调用点；同名回归仍进真实 BeginDestroy，合法子 Actor 真正 Destroy。预防：观察点和被替代副作用保持单一终端操作。影响：开发测试私有 seam 与销毁内部结构，无公共 API 变化。
- **CR03/04 漏测与失败安全：** 共享源多路径只结束第一段，以及 A→B 中恢复旧源 A，原用例未覆盖；仅保护 RunningCamera 的部分修复会漏掉后者。新增 `CR03.SharedSourceOutlivesFirstBlend`、`CR04.ResumeOutgoingCamera.Cut`、`.Blend`，公开 PCM 构造，验证多帧输出、单帧只 Tick 一次与最终退役。另三条危险混合路径在真实树收敛后先查存活再进 PCM，防止旧版销毁目标后继续写 Actor。预防：区分相机身份、树内所有路径和最终释放时刻。影响：测试调度分段；并不宣称完整 PCM 结束帧集成已验证。
- **CR08 漏测：** 只有幸存端点，无法检出保留 null 槽后遗漏判空；无实际编辑的 round-trip 又可能放过 Sync 空实现。PackageRoundTrip 两个中间洞用例加入六条指向空源/空目标/Getter 空槽的旧线，三种包用例均真实断开一条 Camera 数据线后 Sync/save/reload。断言坏线丢弃、编辑持久化、其他拓扑和 GUID 保持。当前压缩数组实现不会因这些输入解引用空槽；部分保留槽位修复可能暴露真实空指针缺陷。预防：同时测试无效端点与可观察编辑，不能只比较预置输入。影响：仅隔离资产与测试代码，未改 Graph 实现。
- **CR10/11 漏测：** 注入命中可能绕过断开的真实发现路径；Proxy 首帧 metadata 正确不能证明可动态变化。新增 `CR10.ProximityAcquiresAndReleasesFromRealCameraTicks`，真实 Pawn 查询及 PCM 远/近/远；CR11 同名测试增加第三帧 aspect 改变、PP weight 清零、axis override 清空。预防：给隔离测试配一条真实进入路径，Optional 既测赋值也测撤销。影响：同步物理查询和最终 POV；异步 sweep、渲染像素仍未覆盖。
- **CR07 适用边界：** 当前用例在模块启动后导入 ini 再创建 PCM。只在模块启动预载表的有效策略不会被此夹具公平覆盖；选该策略时需要替换/新增真实进程启动测试。此为覆盖边界，未虚构模块启动，也未改变生产加载策略。
- **验证：** 本机 UE5.6.1 头文件、引擎调用时序、唯一测试名和静态 diff 检查；无编译/运行通过声明。每条新增用例均在既有 Review20261122 前缀下。

### 2026-11-28 · 持续 CR：修正现有测试的四类问题

- **状态 / 范围：** 测试源码修正，32 个叶名不变。无生产 Bug 修复，无 IDE 编译或 UE 运行结果。涉及基础 Review20261122Tests.cpp、NodeTests.cpp、Editor GraphTests.cpp 及 TechDoc、EditorDesignDoc、审查报告、本日志。
- **CR05 症状 / 触发 / 根因：** 回收后引用 mirror 缺项时，测试 FindChecked 直接触发 check；既无法安全报告，也过度要求保留 null 项。**修正：** 改用 Find，容许 null 或已移除；collector 统计每个块确实上报并消除了目标，防止漏报 GC 引用也假绿。回归为 CR05 三项。**预防：** 在被测数据上使用能记录失败的检查，先证实刺激被消费，再断言业务结果。**影响：** 仅测试 collector 与断言，真实 GC 仍未执行。
- **CR08 症状 / 触发 / 根因：** 空槽错映 Receiver 时，stale target/getter 与合法连线重合，UE MakeLinkTo 去重掩盖误连；compute 空 source 若别名 Receiver，其 Distance 输出不存在，FindPin 静默跳过，测试也假绿。**修正：** stale target/getter 使用不同输入，增加已有 BeginPlaySetRotation 的 RotationVector 空接收端，让错误 Position 输出可以真实连线并触发断言。回归为 CR08.PackageRoundTrip 中间洞两项，Dense 正控仍同夹具。**预防：** 反例必须产生与正确状态不同且类型可成立的拓扑。**影响：** 仅隔离图输入；六种单点错误的内存推演可被断言捕获，未声称执行 UE。
- **CR11 症状 / 触发 / 根因：** 源关闭 constrain 后，缓存若仍保留 true，axis 字段即使正确也不参与投影；原二、三帧没有检查此 flag。**修正：** 同名 ViewTargetProxyMatchesSourceInFinalCache 测试补两帧标志同步撤销断言。**预防：** 元数据依赖的控制标志必须与值一起检查。**影响：** 仍只测最终 POV，未测像素。
- **CR12 症状 / 触发 / 根因：** 原夹具独立 Camera Tick、无有效 LocalPlayer/Viewport，标准 ProjectWorldToScreen 会失败，正常的投影算法可能被误判。**修正：** 同名 DynamicFovHonorsConfiguredRange 用真实 PCM 激活相机，独立固定尺寸 FDummyViewport/LocalPlayer，先证明 viewport尺寸、projection rect和目标屏幕投影成立。避免 Init 触发音频；测试所有 field绑定/预览设置按作用域恢复，构造全局回调及时解除。**预防：** 屏幕空间契约必须有有效投影前提，不能默认要求算法支持无视口运行。**影响：** 仅 Editor 开发测试的头文件/普通 C++ 夹具，无新增模块、反射类或窗口；真实渲染和完整算法仍为明确边界。

- **CR12 后续交叉检查：** 仅改变 GFrameCounter 不会推进 World.TimeSeconds；UE5.6.1 PlayerController.cpp:972 只在 PCM CacheTime>0 时使用相机缓存，原相机/控制器同在原点使错误旁路仍能通过投影正控。同一 DynamicFov 用例改为推进独立世界 TimeSeconds、使用不同位置，并断言正缓存时间及 Projection.ViewOrigin 精确匹配最终 PCM 位置。未启动 World Tick 或改共享世界夹具。预防：路径正控要使用能区分两条路径的输入，并核对引擎缓存有效条件。

**2026-11-28 终轮状态：** 修正后交叉复核全部 32 项、共享夹具和私有观察入口，未发现新增确定的测试代码错误。CR05/12、CR08、CR09～11 的新改动均经过独立复核；CR02～04、CR06/07 重新检查亦无新问题。静态注册/路径/空白检查通过，尚无 IDE 编译或 UE Automation 结果。生产缺陷继续 Open。

### 2026-11-28 · 首跑日志复核及测试夹具修正

- **Date / status:** 2026-11-28，用户在 UE5.6.1 Editor 完成首跑，更新上面的“尚未执行”状态。32 个叶全部完成，4 Success、28 Fail。26 个叶命中预期生产缺陷断言，另外两个控制因夹具失败。生产 Bug 仍 Open；本节夹具修正待 IDE 重新编译/执行。
- **Evidence:** 首轮日志已轮转至宿主 `Saved/Logs/UE5_6-backup-2026.11.28-08.11.31.log`，2026-11-28 15:57（UTC+8）。命令第9969行；结果13548～14699；队列结束第14701行。不能把失败叶数当独立 Bug 数，或把早退之后的断言算作已执行。完整表见 `CodeReview-2026-11-27.md` 的“首次实际运行复核”。

| 原发现 | 首跑观察 / 原日志行 |
|---|---|
| CR02 | 三项均复现身份/清理错误，13552、13592～93、13633～34 |
| CR03 | live、共享源在 Pop 后已失效，13705、13744；frozen 控制通过，后续共享源数值断言未到达 |
| CR04 | 六项恢复已有相机的目标存活断言失败；不同相机控制通过，13776～13962 |
| CR05 | 三项原始存储/镜像写回分歧均复现，13990～93、14032～33、14044～46；同时发现抽象对象夹具 Ensure |
| CR06 | 现有 live/frozen 输出策略通过；设计契约尚未变更 |
| CR07 | 未加载时真实过渡与直接 resolver 均0.50s而非5s，14122、14124；显式加载正控通过，未证明新进程/cook |
| CR08 | 四个空槽用例实际错线/丢线；Dense 所有图断言通过，但整项因延后资产验证失败，14197～14455 |
| CR09 | 无效 Destroy 派发1次，14471；测试拦截了危险解引用，未实际崩溃 |
| CR10 | 运行时置空、EndPlay、挂起、FIFO共享释放均复现；LIFO通过。Proximity 只到材质前提，未进入查询与相机帧，14496～14623 |
| CR11 | aspect实际1.777778、PP weight实际1、axis设置/撤销错误，14653～58；代理标记/姿态/FOV正控通过 |
| CR12 | 真实投影前提通过，尺度1和2均79°，范围/三项动态响应失败，14689～93；原生 Tick 只有静态赋值，与日志一致 |

#### 测试 Bug A：CR05 用抽象 UObject 作普通实例

- **Symptom / exact trigger:** ParameterReferenceElimination / RuntimeReferenceElimination 用 NewObject<UObject>() 创建 Value/Survivor；首跑14008～14018出现抽象类 Warning 和 Ensure，混入与引用契约无关的失败及停顿。
- **Why / root cause:** UE5.6 的 UObject 带 CLASS_Abstract；C++ 模板可编译不代表 UE 允许运行时构造。静态复核漏查类标志。
- **Touched files / fix:** `Private/Tests/ComposableCameraReview20261122Tests.cpp`，四处改用已有具体类 UComposableCameraTestTransition；变量仍为 UObject*，collector/存储路径不变，增加有效且不同身份前提。相关文档：TechDoc、审查报告、本日志。
- **Regression:** `ComposableCameraSystem.Review20261122.CR05.ParameterReferenceElimination` / `.RuntimeReferenceElimination`。原业务断言应保留红色，重跑应无抽象对象 Ensure；未用期望错误抑制日志。
- **Prevention / blast radius:** 检查测试对象反射类标志与构造副作用。本类无注册副作用；仅两叶夹具，Actor用例及真实GC策略不变。交叉复核完成，未复跑。

#### 测试 Bug B：CR07/08 保存临时包触发延后一帧的资产验证

- **Symptom / exact trigger:** Editor开启ValidateOnSave；测试SavePackage后同帧清理临时文件/挂载。下一帧仍验证内存资产。Dense无业务失败，却因Seed/Input的ActorA/ActorB未连报四条Error；CR07另有Localization validator的NotValidated Ensure。
- **Why / root cause:** SavePackage保存委托同步入队，EditorValidatorSubsystem下帧读资产。清理磁盘不撤销队列；用于拓扑测试的不完整资产不满足所有游戏资产校验。
- **Touched files / fix:** Runtime `Private/Tests/ComposableCameraReviewTransitionTableTests.cpp`、Editor `Private/Tests/ComposableCameraReview20261122GraphTests.cpp`，每次SavePackage用窄作用域FScopedDisableValidateOnSave防止入队，返回即恢复；SAVE_Async及WaitForAsyncFileWrites保留。两模块Build.cs添加Editor测试DataValidation依赖，uplugin声明Editor-only插件依赖。更新TechDoc、EditorDesignDoc、审查报告、本日志。
- **Regression:** `ComposableCameraSystem.Review20261122.CR07.FirstResolutionUsesConfiguredTable` 与 `CR08.PackageRoundTrip.DenseControl` / `.MiddleHole` / `.MiddleHoleLegacyOrder`。Dense应转绿，其他业务失败应保留；不忽略Error，不改变包的普通序列化语义。
- **Prevention / blast radius:** 隔离测试考虑下一帧委托。Guard在入队前生效，只围绕保存调用，不跨其他资产操作，不写持久化Editor设置。依赖不进入游戏target，完整IDE构建/重启后复跑。此组仍不覆盖资产有效性验证。

#### 测试 Bug C：CR10 proximity 未建立确定的材质身份对照

- **Symptom / exact trigger:** `ProximityAcquiresAndReleasesFromRealCameraTicks` 在14589行的Original/Fade存在且不同前提失败，直接返回，查询和三帧流程未执行。日志没输出具体指针，不能单由该行区分三个子条件。
- **Why / root cause:** 从Cube读取默认材质，却假定它与引擎默认表面fade不同；未显式建立身份对照。
- **Touched files / fix:** `Private/Tests/ComposableCameraReviewNodeTests.cpp` 显式加载BasicShapeMaterial并赋到原槽，分别检查加载、fade存在、身份不同、赋值生效；保留远→近→远真实PCM/物理查询及MID/原身份检查。更新TechDoc、审查报告、本日志。
- **Regression:** `ComposableCameraSystem.Review20261122.CR10.ProximityAcquiresAndReleasesFromRealCameraTicks`。首跑未到实质流程，修正后尚不能提前宣布绿。
- **Prevention / blast radius:** 控制用例使用确定、不同的输入身份；复合前提拆开便于诊断。仅修改本叶新建网格，未改引擎资产、共享MakeMesh或其他淡出用例。

**复核与交接：** 这些夹具错误是运行前多轮静态CR漏掉的问题。本轮完成日志分组、引擎保存/验证时序核对和交叉复核。新增依赖要求关闭Editor，在Rider/Visual Studio完整编译，再执行 `Automation RunTests ComposableCameraSystem.Review20261122`。未从shell编译或运行UE。修正后26红/6绿仍是待验证目标，不能用旧日志宣布修正通过。

### 2026-11-28 · 第二次实跑：夹具修正已验证

- **Date / evidence:** 2026-11-28 16:14（UTC+8），用户再次运行。最新 `Saved/Logs/UE5_6.log` 第7011行命令，第14133行队列结束；32项全部完成，**6 Success、26 Fail**。
- **测试Bug A验证：** CR05 Parameter/Runtime仍分别命中2/3条原业务失败（13507～08、13530～32），抽象对象Warning/Ensure消失。具体测试类型修正已验证。
- **测试Bug B验证：** DenseControl在13639行Success，图/磁盘往返断言通过；CR07仍保留两条0.50s对5s的业务失败（13603、13605）。从命令至本次读取末尾29357行，无原AssetCheck、临时挂载点错误或Localization Ensure，队列结束后无迟发夹具消息。保存隔离修正已验证。
- **测试Bug C验证：** Proximity在14019行Success；执行了真实Pawn命中前提，以及PCM远2000→近0→远2000三帧、原材质→淡出MID→同一原材质恢复。未成功早退，身份对照修正已验证。
- **业务结果一致性：** 剩余26叶共有112条业务Error，与首轮备份逐叶比较文字和次数完全一致，没有非断言Error。六项绿为CR03 frozen、CR04 different-camera、CR06 source-patch、CR08 dense、CR10 reverse-order、CR10 proximity。CR02～05、CR07～12的生产缺陷仍Open，CR06契约仍待设计决策。
- **范围 / 限制：** 本轮只改文档，无新增代码改动。存活前提早退后的断言、真实GC、新进程/cook、GPU渲染等仍未覆盖；26红不等于26个独立Bug。保留的项目缺失CVar、主动cut/空类警告未导致新增失败。无需再次重复同一版本测试；后续生产修复再验证相应回归与控制。

### 2026-12-01 · CR02 用户手测复现补证

- **Status:** Open。用户按同名Context退出后重入步骤手测，提交Runtime Debug截图。此条补充真实PIE证据，不是新Bug或新增自动化结果。
- **Symptom:** 截图中ReviewA仍为活动栈顶，但其树为空、Running Camera为none，Current Pose位置为(0,0,0)，持续提示EvaluationTree没有根节点（截图计数627）。Gameplay旧树中仍显示引用Director_ReviewA的2秒CompositionPreserving过渡，读数2.01/2.00秒。该残留树显示本身不单独认定为另一项收敛Bug。
- **Exact trigger / evidence:** 宿主Saved/Logs/UE5_6.log，2026-12-01，UTC+8：10:09:49.069弹出ReviewA并进入pending（944539～944540行）；10:09:50.070重新Push同名ReviewA（945921行）；10:09:51.062旧Pop过渡完成并打印pending销毁（947333行）；紧接下一帧10:09:51.072开始无根节点警告（947349行）。未观察到本次Fatal或Ensure；表现为空活动相机与连续Warning。
- **Root cause correlation:** 当前EnsureContext只查活动Entries，以相同PCM Outer和Director_ReviewA名字NewObject；旧条目仍在PendingDestroyEntries。完成回调按ContextName选条目并DestroyAllCameras；该函数清树并置RunningCamera=nullptr，后续Evaluate空树返回默认Pose。截图与日志时序吻合此前源码/自动化定位。普通日志没有打印新旧Director地址，不能将本次记录表述为已现场读取地址别名或捕获A2的OnDestroyed。
- **Touched files / fix:** 仅更新本BugLog，未修复生产实现。既有回归ComposableCameraSystem.Review20261122.CR02.PendingContextReentry.LiveCameraSurvivesOldFinish仍适用；两种重叠退出回归继续保留。
- **Prevention / blast radius:** Context逻辑名称不能充当跨代生命周期身份；未来修复需同时检查同名重入、重叠Pop、transient降级及捕获引用树。修复方案尚未实施。

### 2026-12-01 · CR03 用户手测确认

- **Status / evidence:** Open，用户明确反馈“CR03问题也确认了”。按此前提供的主复现步骤记录为用户手测确认；本次未提供额外截图、时间点或断点数据，不新增日志取证声明。
- **Trigger / symptom:** Base→ReviewA的A→ReviewB的B；B以非冻结过渡引用A，过渡未完成时从外部Pop非栈顶ReviewA。A在混合仍需使用它时提前销毁。
- **Root cause:** 既有源码与回归已定位：非栈顶Pop立即销毁该Director的相机，捕获的共享树只保留树结构，不能阻止Actor被显式Destroy。
- **Scope:** 本次确认对应主场景ReferencedSourceSurvivesNonTopPop；不据此推定用户也已手测FrozenSourceKeepsCapturedPoseAfterNonTopPop或SharedSourceOutlivesFirstBlend。两者保留此前各自的自动化结果和覆盖边界。
- **Touched files / fix / regression:** 仅更新本BugLog，生产修复未实施。回归ComposableCameraSystem.Review20261122.CR03.ReferencedSourceSurvivesNonTopPop继续适用。
- **Prevention / blast radius:** Context离栈与相机退役需区分；修复时应检查live/frozen引用、共享源多条贡献路径及最终销毁时机，避免提前销毁或永久保活。

### 2026-12-01 · CR04 增加蓝图手测入口

- **Status / request:** CR04仍Open。用户要求实现调用代码，再由用户在蓝图里手测；前次“暂不测”已由该请求更新。尚无本入口的IDE编译或手测结果。
- **Trigger / root cause retained:** 原生Resume当前/正在退出的相机时，旧树销毁流程可能同时销毁目标。新增入口直接调用原接口，不修改该行为，也不把自动化结论替代用户手测。
- **Touched files / implementation:** 新增Runtime `Private/Tests/ComposableCameraManualReviewLibrary.h/.cpp`。`CR04 Resume Camera (Manual Test)`传入指定Actor，零秒真cut、正秒新建线性过渡，保留目标Pose；bool仅表示请求转发。`CR04 Create Unactivated Camera (Manual Test)`通过PCM创建未加入求值树的相机，用于不同实例正控。两者限已开始的PIE，验证PCM/目标同世界同归属，拒绝无效参数；无Timer、自动Tick、目标保活/修复。更新DesignDoc、TechDoc、本日志。
- **Review finding / correction:** 初拟UncookedOnly位置会被UE5.6 BlueprintActionFilter从普通关卡蓝图菜单隐藏；实现阶段改放Runtime测试目录，反射声明不受WITH_EDITOR包裹，操作函数体受WITH_EDITOR和PIE条件限制，非Editor仅false/null stub。DevelopmentOnly元数据标识测试调用。避免为修复菜单问题给玩家开启AllowUnsafeBlueprintCalls或增加自定义K2复杂度。
- **Regression / manual cases:** 对应既有`ComposableCameraSystem.Review20261122.CR04`七叶：当前目标cut/blend、退出目标cut/blend、跨Context当前目标cut/blend、不同目标正控。蓝图按键/延迟一帧后调用；保存激活返回值并绑定OnDestroyed、检查IsValid和RunningCamera身份。详细步骤见TechDoc的CR04 Blueprint manual probes。本桥的菜单、UHT编译和PIE执行需IDE验证，未新增镜像实现的自动断言。
- **Prevention / blast radius:** 区分逻辑名称/实例身份、请求被接收/行为正确；测试桥不得拦截自恢复，否则掩盖待测Bug。不要同步在LevelBP BeginPlay调用（World.HasBegunPlay尚未设置）；不要从相机Tick调用。桥不跨Context寻找目标，恢复作用于当前Context。开发调用不应进入正式游戏蓝图；反射类新增要求完整IDE编译及Editor重启。现有CR04混合完成时可能继续触发失效Actor写回，应先保存测试地图，必要时在Destroy前断点观察。

### 2026-12-01 · CR05 自动真实 GC 取证探针

- **Status / request:** CR05仍Open，生产修复未实施。用户要求自动写代码、打印日志，不再手动断点。先前截图中的两个ActorReferenceSlots均非空，不能据此确认GC清空后字节滞留。新增真实引擎GC探针；本条初始状态为等待IDE编译/执行证据。
- **IDE build / real-GC evidence:** 本轮已通过Rider界面构建UE5_6Editor Win64 DebugGame（22:33:27 UTC+8，Result: Succeeded，5项构建动作，15.79秒，无编译错误/警告），并由Rider启动Editor。原DefaultLevel在PIE前因已有Spawn Transform未接线报蓝图编译错，故取消该次运行，使用未保存的Empty Level进行隔离验证；未修改或保存原关卡。12月1日22:45:01.273→.375，Saved/Logs/UE5_6.log第80306～80333行：真实GC开启GarbageElimination=1，目标原地址0x26401054600；四项Runtime/Parameter × Actor/Object均在AFTER_REAL_GC变为Tracked=0、Raw仍为该地址，八项live/null对照CONTROL_OK。结论RESULT=CONFIRMED StaleCases=4/4 CoherentCases=0/4 Controls=PASS CollectorCalls=1。22:46:24.582→.625再次PIE，独立目标0x263bf0f6e00，同样4/4复现（第92044～92071行）。两次之间正常WorldCleanup、各会话仅一个BEGIN/RESULT；本次日志无Fatal/Assertion/Ensure。已确认真实引擎消除引用会触发CR05，而非仅Mock契约失配；没有执行失效指针解引用，也不据此推断一定崩溃。
- **Symptom / root cause:** RuntimeDataBlock和ParameterBlock分别将对象地址保存在原始字节与GC可见映射中。当前AddReferencedObjects只提交映射；Collector清空映射时未同步字节。既有Mock测试覆盖该写回契约，本次验证真实Destroy+GC是否触发。
- **Exact trigger:** Editor开发构建加载模块，开始PIE；首个已BeginPlay世界的PostActorTick自动创建两个隔离Actor，将待销毁/存活/null三类值分别写入两种块的Actor/Object槽。验证初值后Destroy目标、请求一次引擎全GC；PostGarbageCollect自动打印十二组前后数据与结论，无蓝图接线、控制台命令或断点操作。
- **Touched files / implementation:** 新增Runtime Private/Tests/ComposableCameraCR05Probe.h/.cpp，模块Startup/Shutdown注册/注销；更新DesignDoc、TechDoc、本日志。仅WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS生效，CVar CCS.Review.CR05.AutoProbe默认1。无新反射类型、无生产GC写回修复。FGCObject转发真实块的引用遍历；不模拟清空、不更改引擎GC策略、不读取失效UObject。
- **Regression / result contract:** 保留ComposableCameraSystem.Review20261122.CR05的RuntimeReferenceElimination、ParameterReferenceElimination、ActorReferenceElimination；新增CR05 Auto真实GC运行探针。CONFIRMED必须观察到真实GC、对照通过、至少一项Tracked=null且Raw=原地址。NOT_REPRODUCED要求四项都一致归零；缺失前提、GC未观察到、超时或提早退出为INCONCLUSIVE。不能将日志ARMED或编译通过记为复现通过。
- **Prevention / conflicts:** 原始地址只Memcpy到整数打印，禁止调用失效地址的ReadValue/Get/IsA。销毁的仅为测试Actor，真实相机不消费探针存储；全局GC仍会影响同场景其它对象。一次性诊断允许分配和格式化，常规求值热路径不变；下个WorldTick释放FGCObject/存活对照，世界清理与模块卸载注销。后续修复还需覆盖引用复制、Patch、参数应用，不能仅修日志可见映射。诊断完成后可将CVar设0或移除临时自动探针。

### 2026-12-01 · CR07 用户手测确认

- **Status / evidence:** Open，用户明确反馈“CR07 BUG确认存在”。记录为用户手测确认；本次未提供额外日志、截图或具体执行步骤，不新增现场数值、新进程冷启动或cook验证声明。
- **Trigger / symptom:** 既有复现条件为项目设置已配置TransitionTable，但表资产尚未驻留；首次解析跳过表规则，落到相机类型默认过渡。此前自动化记录中实际为0.5秒而非表规则5秒；显式加载表后的正控通过，此数值属于既有自动化证据。
- **Root cause:** Settings使用TSoftObjectPtr，ResolveTransition只调用TransitionTable.Get()，该调用不加载资产；当前运行时缺少该配置表的预加载和强持有路径。
- **Touched files / fix:** 本次仅更新Docs/BugLog.md，生产修复未实施。CR07原条目的状态同步为自动化复现加用户手测确认。
- **Regression:** 保留既有ComposableCameraSystem.Review20261122.CR07.FirstResolutionUsesConfiguredTable；对应测试源为Runtime Private/Tests/ComposableCameraReviewTransitionTableTests.cpp。本次没有新增测试运行。若修复采用模块启动预加载，需要另行覆盖真实启动时序，不能仅依赖模块启动后导入ini的现有夹具。
- **Prevention / blast radius:** 修复需同时考虑加载时机、GC强持有、失败回退及cook可达性；检查ProjectSettings、PCM过渡优先级、AssetManager/cooking。用户本次确认不等于打包资产遗漏已经证实。

## 2026-12-01 · CR 取证代码移除与生产修复

- **授权 / 状态：** 用户要求“把所有测试用的代码都删除。依次修复这些BUG”。按本轮审查范围删除十个临时测试/探针/蓝图桥接文件，移除CR05模块注册、Mixing/Occlusion测试friend与拦截器、仅为临时包测试加入的DataValidation模块/插件依赖。既有其他业务测试保留。
- **回归约束：** 用户本轮明确要求删除取证测试，因此不新增替代测试代码。下列历史自动化名称仅标识已移除的复现契约，不再是可执行命令；逐项验证步骤保留于本条。旧日志证明修复前缺陷，不证明新实现通过。
- **验证状态：** 已完成源码消费者审计、UE5.6本地API核对、交叉审查与静态diff检查；尚无本批修复的IDE编译/运行结果。涉及反射、头文件及依赖移除，必须关闭Editor，在Rider/Visual Studio完整编译后重新打开。CR01继续按误用排除，CR06契约不变。
- **共同文档：** DesignDoc、TechDoc、EditorDesignDoc、ExecutionFlowExamples已同步。当前文档移除已删除探针的运行说明；历史复现记录保留。

### CR02 · 同名 Context 重入身份冲突

- **症状 / 触发：** A退出且源快照仍被混合使用时，再Push同名A；旧清理可能替换或销毁新Director/相机。
- **根因：** UObject固定名称复用；延后清理按ContextName定位，未区分实例代次。
- **修复 / 文件：** ContextStack.cpp/.h使用MakeUniqueObjectName，RetireContext直接释放传入的确切Director；取消按名称查找的完成回调。Pending条目仅弱观察旧根，不决定相机销毁。
- **回归 / 验证：** 历史CR02.PendingContextReentry三项已移除。IDE验证同名退出→重入、连续两次退出、transient降级；旧路径消失后新相机仍有效并继续输出。
- **预防 / 影响面：** 逻辑名称与实例身份分离；覆盖显式Pop、隐式demote、Mesh临时Context。没有改变EnsureContext的移至栈顶语义。

### CR03 · 非顶层 Pop 提前销毁共享源

- **症状 / 触发：** B仍通过live RefLeaf混合A时Pop非顶层A，A提前Destroy；多个路径时第一条释放也可能过早清理。
- **根因：** TSharedPtr只保留树结构，DestroySubtreeCameras仍直接销毁树内Actor。
- **修复 / 文件：** EvaluationTree.cpp/.h、CameraBase.cpp/.h与ContextStack.cpp/.h引入每相机共享生命周期token。所有叶子持有同一个token，Camera仅弱持有；最后一个叶子释放时Destroy。移除递归强制销毁和PendingDestroyOldRoots完成回调。树ARO继续递归跟踪Actor；token不替代GC引用。
- **回归 / 验证：** 历史CR03 live/frozen/shared-source三项已移除。IDE核对非顶层Pop后live源继续变化、frozen保持捕获Pose、首段结束后其他路径继续有效、最后路径释放后Actor退役。
- **预防 / 影响面：** 退役取决于所有权而非单个过渡事件；检查Pop中断Push、重新激活、取消混合、GC与独立拥有的Sequencer/Patch/Mixing相机。分配仅在激活时创建token，稳态Tick无新增分配。

### CR04 · Resume 当前或退出中相机销毁目标

- **症状 / 触发：** 同一实例作为旧源和新目标出现，cut或blend清源时销毁应继续使用的目标。
- **根因：** 清理以路径而非相机的共享所有权判断生命周期。
- **修复 / 文件：** 与CR03共用EvaluationTree/CameraBase修复；新叶先取得同一token，再替换旧路径。当前实例和退出中实例均保留真实Actor及节点状态，无需仅针对RunningCamera早退。
- **回归 / 验证：** 历史CR04七项与蓝图测试桥已移除。IDE原生调用验证同一/退出中实例cut、blend、跨Context混合中Resume，并保留不同实例对照；终帧后目标有效、后续输出持续、最终退役一次。
- **预防 / 影响面：** 同一Actor可存在多个叶子；memoization仍按相机每帧去重。显式外部Destroy仍能销毁Actor，不由token阻止。

### CR05 · GC 后对象引用读取与复制失同步

- **症状 / 触发：** Destroy目标→真实GC清除跟踪引用→Raw仍有旧地址；读值/复制可能重新使用旧指针。
- **根因：** 字节与GC map双份存储，却把不可被Collector更新的字节当真值；ARO返回也不保证所有延后引用改写已结束。
- **修复 / 文件：** RuntimeDataBlock.cpp/.h以GC map作为Actor/Object读写与TryCopySlot真值；Refresh只向字节导出。ParameterBlock.cpp/.h增加ObjectReference及格式marker，Get/CopyRawTo/StoreValue使用该字段；PostSerialize只迁移旧格式引用，显式null不回灌。TypeAsset.cpp统一类型化导入；BlueprintLibrary.cpp合并、ActionTypeAsset.cpp应用不再回读旧镜像；CameraNodeBase.cpp三条POD-Struct路径补shape/type/size门禁。CameraBase的对应debug出口已有同类检查。
- **回归 / 验证：** 历史CR05三项及真实GC探针已移除。IDE验证Actor/Object的Destroy→GC→Get/ReadValue/CopyRawTo/TryCopySlot/参数应用均返回null，存活/null对照保持正确；旧序列化参数迁移和新格式显式null均应保留语义。
- **预防 / 影响面：** Raw Storage/Data保留写入时快照，禁止将其作为对象读取API；不通过reinterpret_cast将字节注册给Collector。影响Pin、变量、Action、Patch、Sequencer参数及序列化；兼容map字段保留，新增字段需要完整UHT编译。

### CR07 · TransitionTable 未驻留时忽略规则

- **症状 / 触发：** 项目配置软引用表但尚未加载，第一次A→B绕过5秒表规则，使用0.5秒默认过渡。
- **根因：** ResolveTransition仅Get，缺少加载/保活路径。
- **修复 / 文件：** PlayerCameraManager.cpp/.h在Super::InitializeFor之前LoadSynchronous，并由Transient TObjectPtr保活；Resolve只读缓存。加载失败在初始化警告一次，保持正常回退优先级。
- **回归 / 验证：** 历史CR07.FirstResolutionUsesConfiguredTable已移除。IDE新进程不预先打开表，首次切换应命中表；GC后再次切换仍命中；空配置/无效路径正常回退。项目配置变化作用于后续初始化的PCM。
- **预防 / 影响面：** 初始化先于Super内部SetViewTarget/UpdateCamera；求值不加载磁盘。Cook资产可达性仍属项目打包配置，本轮未声称验证打包结果。

### CR08 · 空模板压缩索引导致恢复错线

- **症状 / 触发：** 模板数组含前部/中间null，恢复图后连线指向其他存活节点，保存进一步持久化错误。
- **根因：** 创建图节点时压缩查找数组，恢复端点时却沿用原模板索引。
- **修复 / 文件：** Editor ComposableCameraNodeGraph.cpp按模板数预置nullptr并按原索引赋值；camera/compute数据线、变量端点、FullExecChain及legacy链所有查找同时检查索引和节点存在性。
- **回归 / 验证：** 历史CR08五项已移除。IDE稀疏模板图恢复→修改合法连线→保存重载：合法端点/GUID保持，缺失端点丢弃，无重定向；dense对照不变。不自动跨缺失exec步骤接线。
- **预防 / 影响面：** 恢复查找表与序列化数组保持并行；Sync可压缩但必须重建所有索引。覆盖变量Getter/Setter与双执行链，不改变资产格式。

### CR09 · Mixing 空子相机销毁崩溃

- **症状 / 触发：** 子相机列表含None或创建失败，BeginDestroy对空槽调用Destroy。
- **根因：** teardown未验证创建结果和Actor有效性。
- **修复 / 文件：** MixingCameraNode.cpp销毁循环加入IsValid；删除.cpp/.h测试专用派发与拦截器。
- **回归 / 验证：** 历史CR09.MixingSkipsEmptyChildDuringTeardown已移除。IDE用None+有效子相机初始化后销毁父相机/GC：不解引用空槽，有效child仍销毁。
- **预防 / 影响面：** 创建失败必须由所有生命周期出口处理；保留数组位置和权重对应关系。

### CR10 · 遮挡淡出释放时机与共享所有权

- **症状 / 触发：** Context挂起、相机销毁但未GC、运行时材质清空留下MID；A/B按FIFO释放最终恢复错误材质。
- **根因：** 清理只依赖下次Tick/节点GC；每节点独立记原材质，无法表达共享slot拥有者。
- **修复 / 文件：** CameraNodeBase.h新增幂等OnEvaluationStopped；CameraBase.cpp/.h在StopEvaluation、EndPlay、Destroyed释放，覆盖未BeginPlay编辑器相机。PCM.cpp/.h弱注册并在完整tree+Patch求值后清理不再Tick的相机。OcclusionFadeNode.cpp/.h增加按primitive/slot的共享FGCObject所有权表；最后加入且存活的owner优先，最后释放还原原材质；外部写入作废旧owner，null/更换source立即释放。
- **回归 / 验证：** 历史CR10六项已移除。IDE核对挂起/恢复、freeze、Destroy且不GC、runtime null、更换source、FIFO/LIFO、共享MID、多材质槽、外部改写→新增owner→释放、Sequencer编辑器停用。
- **预防 / 影响面：** 生命周期与实际求值贡献分离，live快照不能因Context不在栈顶而停用。共享表GC跟踪材质、弱引用节点/组件。保留首次获取MID/记录允许分配的既有例外；稳定集合无新增材质分配。停用协调发生于PCM求值；Actor显式销毁立即释放。

### CR11 · ViewTarget代理丢失投影与PP元数据

- **症状 / 触发：** 源CameraActor设置2.39画幅、0.25 PP权重/轴覆盖，代理最终POV沿用默认值；之后清除覆盖也不生效。
- **根因：** 代理未更新component拥有的元数据，PCM复用旧optional且未检查component的override标志。
- **修复 / 文件：** ViewTargetProxyNode.cpp逐帧同步component aspect、PP weight与axis标志，清除源已撤销的Pose/PP override；PCM GetCameraViewFromCameraPose先Reset optional再按Pose/component明确覆盖解析。
- **回归 / 验证：** 历史CR11.ViewTargetProxyMatchesSourceInFinalCache已移除。IDE三帧比较源/最终POV：2.39/0.25/Y → 改比例权重/X → constrain=false、weight=0、无axis覆盖；姿态与FOV仍通过代理输出。
- **预防 / 影响面：** optional既测设置也测撤销。保留组件拥有画幅/PP权重及混合时采用目标组件的既有语义，无新增Pose字段或Sequencer格式。

### CR12 · Dynamic FOV 配置未参与求值

- **症状 / 触发：** 开启dynamic并设置范围/目标，改变尺寸距离或占屏比例，输出仍固定FieldOfView。
- **根因：** Tick仅写静态FOV，动态参数完全未消费。
- **修复 / 文件：** FieldOfViewNode.cpp/.h使用当前输入Pose和原生90度投影缩放计算目标AABB合集占屏，解算FOV，排序/限制范围至[1,179]，按FoVDamping秒数平滑；无目标/非法参数/正交回退到受范围限制的静态值，眼平面相交使用上限，完全背后目标忽略。
- **回归 / 验证：** 历史CR12.DynamicFovHonorsConfiguredRange已移除。IDE核对目标变大→角度增大、距离增大→角度减小、期望占比减小→角度增大；范围/阻尼/视口比例/无效目标行为；static模式保持原输出。
- **预防 / 影响面：** 用本帧Pose避免上一帧缓存反馈；节点只改变镜头角度，不改变aim。无每帧目标/组件数组分配；记录独立平滑状态，初始化及模式/回退切换重置。

## 2026-12-02 — CR02/CR03 补充：快照内完成的过渡未清理

- **状态：** 用户蓝图导出与截图提供运行时复现；生产修复已写入，IDE 编译与修复后 PIE 验证待完成。上一轮生命周期修复遗漏此路径。
- **症状：** 新 ReviewA 已只剩 Test_1；挂起的 Gameplay 仍显示 `CompositionPreservingTransition 100% (11.01/2.00s)`，来源仍指向旧 Director_ReviewA_0，旧 ReviewA 长期 pending。旧来源相机额外 Tick，Transition::OnFinished 可反复触发。
- **精确触发：** Gameplay 已有 CCCC。按 NumPadOne 激活 Test_1 到 ReviewA；Delay 5 秒；PopCameraContext(ReviewA, CameraTransaition_Preservation_TwoSeconds, bFreezeSourceCamera=false)；Delay 1 秒；再次激活 Test_1 到 ReviewA，使用 TestTransition_10Seconds；等待该过渡结束。两次返回的相机均绑定 OnDestroyed，便于区分实例。
- **根因 / 调用顺序：** Pop 在 Gameplay 根上创建 2 秒 Inner。1 秒后 Push 捕获此根，Gameplay Director 挂起。ReferenceLeaf 直接调用 SnapshotRoot->Evaluate，绕过来源 UObject tree 的 Evaluate/cleanup；活动树的 CollapseFinishedTransitions 又把 ReferenceLeaf 当终点。2 秒 Inner 因此继续经快照推进，持续累计到约 11 秒。10 秒 Push 释放快照后，Gameplay 自己仍拥有旧 Inner 及其来源，旧相机和 pending 观察均无法释放。仅处理共享 Actor 生命周期不足以清理已结束的树边。
- **修复：** CollapseFinishedTransitions 递归进入捕获的 SnapshotRoot；新增不求值的 PruneFinishedTransitions，ContextStack 在活动求值/auto-pop 后清理所有存活 Context 根，再裁剪 pending。Inner 已完成/缺失 Transition 时只求值 target，禁止后续 source Tick 和重复 Transition::Evaluate。清理保留被遍历节点的 shared ownership，安装根之前核对身份，避免 OnDestroyed 安装的新根被覆盖。此保护不宣称解决任意蓝图回调重入（CR01 仍不在本次范围）。
- **修改文件：** `Source/ComposableCameraSystem/Public/Core/ComposableCameraEvaluationTree.h`、`Private/Core/ComposableCameraEvaluationTree.cpp`、`Private/Core/ComposableCameraContextStack.cpp`；文档 `DesignDoc.md`、`TechDoc.md`、`ExecutionFlowExamples.md`、本 BugLog。
- **历史 / 影响面：** 已核对 CR02 同名 Director 身份、CR03 共享源生命周期、CR04 同一实例 Resume、CR06 live/frozen Patch 语义。保留 snapshot DAG，不回调来源 Director、不改变 Patch 顺序、不按 ContextName 销毁、不强制销毁仍由其他叶子拥有的相机。GC 遍历和 frozen CachedPose 保持；缺失来源强制 collapse 的既有规则保持。
- **回归规范名：** `Manual.ContextSnapshotCompletedTransitionCleanup`。依用户此前“删除所有测试用代码”的明确要求，本轮未新增仓库测试、蓝图测试桥或运行时探针。执行过一次不落盘 Python 控制流模型：原时序复现 11 秒 / 2 秒；修复后 2 秒完成一次、旧来源停止、两根最终为叶子；另检查无来源 Director 的快照、冻结、cut、短外层过渡、共享叶子、同帧 memoization、完成后只求值 target。该模型没有编译或执行 UE C++，不是引擎自动化通过的证据。
- **IDE 验证：** 关闭 Editor，在 Rider/VS 完整编译并重开，沿用上述现有蓝图一次触发。约第 7 秒旧 Test_1 应触发一次 OnDestroyed，旧 pending ReviewA 消失；Gameplay 只剩 CCCC；新 ReviewA 的 10 秒 Push 继续到约第 16 秒，其后只剩新 Test_1，新实例不应被销毁。额外对照：冻结来源或外层在内层完成前结束时，未完成的 Gameplay 过渡应保持原剩余时间，直到恢复求值；不可为了清 pending 而后台 Tick。
- **预防：** 分开审计求值入口、结构清理入口、共享所有权；任何可独立推进的快照都需要清理完成的内部过渡，同时处理仍持有原根的挂起 Context。模型/手测必须包含内层先结束、外层先结束、来源 Director 已退役三种顺序。

## 2026-12-02 — 批量修复整体 CR：四项初评及后续修复

初评范围：当时 UE5.6 插件全部 24 个修改源文件及直接消费者，包含快照清理补丁。以下复现与根因记录来自源码及不落盘模型；初评阶段只修改 BugLog。用户随后授权四项全部修改，实施与验证记录见下方修复小节。未构建、启动 Editor 或运行 UE 自动化；依用户要求，未新增临时测试或探针。

### CR-R1 [P1] 外部 OnDestroyed 回调 Pop 后仍写入旧栈索引

- **日期 / 状态：** 2026-12-02；确认代码路径，未做引擎运行复现。CR01 的既有索引前提，通过新的受支持外部入口重新评估，不把节点内退出认作合法用法。
- **症状 / 触发：** 栈为 `[Gameplay, ReviewA]`，在 ReviewA 内令 A→B 进行过渡。外部 Controller/关卡蓝图绑定旧相机 A 的 OnDestroyed，回调调用 PopCameraContext(ReviewA)。A 在过渡完成的结构清理中销毁，回调移除栈顶；ContextStack 返回后写 Entries[1]，此时仅有 Entries[0]，触发越界检查，Shipping 存在越界写风险。
- **根因 / 先后关系：** ContextStack.cpp:372 保存 ActiveIndex；:385 Director::Evaluate→EvaluationTree::PruneFinishedTransitions→共享 lifetime 析构→Actor::Destroy。UE5.6.1 LevelActor.cpp:925 同步调用 Destroyed，Actor.cpp:3266 同步 Broadcast OnDestroyed。回调修改 Entries 后，ContextStack.cpp:386 无身份/存活重查即写回；后续 auto-pop 也沿用原活动对象。Prune 的 RootToPrune 身份保护只保护树根，不能保护外层数组。
- **历史 / 影响面：** 复查 CR01 2026-11-27 约定、CR02/03/04 生命周期、2026-12-02 根身份保护。Blueprint 控制器管理退出符合节点职责分离。相同问题可影响结束回调触发的 Context 重排，不能仅做索引范围检查而忽略 Director 身份。
- **相关文件 / 本次修改：** `Private/Core/ComposableCameraContextStack.cpp`、`Private/Core/ComposableCameraEvaluationTree.cpp`；本轮仅记录 BugLog。
- **修复状态 / 方向：** 已实施，IDE 编译/运行验证待完成。求值返回后按原 Director 身份重新定位写回对象；auto-pop 必须确认它仍为活动 Context。具体行为见下方修复小节。
- **回归规范 / 验证：** `Manual.ExternalOnDestroyedPopsActiveContext`。IDE 执行上述外部绑定；Debug 在 ContextStack.cpp:386 查看 Entries.Num() 与 ActiveIndex。已执行不落盘数组时序模型，证明 2→1 项后索引 1 失效；未执行危险 UE 路径。用户当前不保留测试代码，未新增自动化。
- **预防：** 审计求值和资源释放过程中的外部同步委托，不能用“节点禁止调用 Manager”替代所有回调入口的集合有效性检查。

### CR-R2 [P2] 快照清理对共享 DAG 指数级重复遍历

- **日期 / 状态：** 2026-12-02；由本轮快照清理补丁引入，控制流模型已确认，未测 UE 实际耗时。
- **症状 / 触发：** Gameplay 先有相机；使用足够长（例如 60 秒）的 Push/Pop 过渡，在完成前连续激活 ReviewA 并 Pop，重复 N 轮。每轮恢复根 `G_n = Pop(Ref(Push(Ref(G_(n-1)), B_n)), G_(n-1))`，同一旧根通过 source/target 两路共享。复杂切换时出现每帧大量重复清理，可能严重卡顿。
- **根因：** EvaluationTree.cpp:559 新增 RefLeaf 递归，:609–610 又遍历两侧；没有按节点身份去重或缓存折叠结果。Evaluate 的 LastEvaluatedFrameCounter 不作用于清理。活动 Tree::Evaluate 清理一次，ContextStack.cpp:427 再对同一根清理一次。
- **证据：** 未结束过渡模型：15 轮只有 76 个独立节点；原跳过 Ref 的单次遍历 31 次，新增完整递归 196603 次，两轮合计 393206 次。递推单次访问数为 `6 * 2^N - 5`；20 轮为 6291451 次。实际 UObject/Actor 创建和帧耗时未运行，模型只计递归访问。
- **历史 / 影响面：** 修复已完成快照泄漏是必要的，不能退回跳过 RefLeaf。影响 Pop 中断 Push、快速 Context 切换、多根共享以及稳态热路径；GC/debug 遍历的历史开销不作为本次新增缺陷的证据。
- **相关文件 / 本次修改：** `Private/Core/ComposableCameraEvaluationTree.cpp`、`Private/Core/ComposableCameraContextStack.cpp`；本轮仅记录 BugLog。
- **修复状态 / 方向：** 已实施，IDE 编译/运行验证待完成。每次根清理按独立操作号去重并弱缓存替换结果；回调改树或嵌套清理取消旧操作。保持无稳态分配、同帧新激活可清理、冻结 Pose 不变及共享生命周期。
- **回归规范 / 验证：** `Manual.SharedSnapshotPruneVisitsEachNodeOnce`。IDE 用长过渡执行上述 Push/Pop 序列，观测 EvalTree/ContextStack Insights 和采样调用栈；修复后工作量应随独立节点数增长。用户当前不保留测试代码，未新增计数探针；已执行不落盘访问计数模型。
- **预防：** 新增引用边遍历时同时审查 DAG 共享与复杂度，不能只验证无环或无分配。

### CR-R3 [P2] CR10 停用协调遗漏 PCM 独立的 Patch evaluator

- **日期 / 状态：** 2026-12-02；原有行为仍未修复，属于 CR10 覆盖缺口，不是新引入的材质回退。
- **症状 / 触发：** Gameplay 上添加手动生命周期 Patch，内含 OcclusionFade，使用 ExplicitActor pivot 及淡出材质；墙体已淡出后推入 UI/Cutscene Context。Gameplay Patch 停止求值但相机仍存活，墙体会持续透明，直到该 Patch 恢复求值或销毁。
- **根因：** CameraBase.cpp:362–365 仅在 Manager 非空时注册停用协调。PatchManager.cpp:286 明确 Initialize(nullptr)，因此该 evaluator 不在 PCM::RegisteredEvaluationCameras 中；Patch 仅由活动 Director 的 Apply 求值，Context 挂起后既无 Tick、无 StopEvaluation，也无 Destroy。TickWithInputPose 虽设置活动状态和帧号，ReconcileCameraEvaluation 无法访问它。
- **支持性 / 历史：** OcclusionFade 继承默认 Compatible，ExplicitActor 分支不要求 PCM，World 可经所属相机取得。已对照 CR10 的共享材质所有权和停用约定。Mixing 子相机注册了 PCM，Sequencer SetEvaluationEnabled(false) 会销毁内部相机，不能把此缺口泛化为它们也失败。
- **相关文件 / 本次修改：** `Private/Cameras/ComposableCameraCameraBase.cpp`、`Private/Core/ComposableCameraPlayerCameraManager.cpp`、`Private/Patches/ComposableCameraPatchManager.cpp`；本轮仅记录 BugLog。
- **修复状态 / 方向：** 已实施，IDE 编译/运行验证待完成。runtime Patch evaluator 显式加入所属 PCM 的停用协调；保留 Initialize(nullptr) 的 PCM Action 隔离语义。
- **回归规范 / 验证：** `Manual.SuspendedPatchReleasesOcclusionFade`。IDE 按上述步骤观察墙体，挂起后应恢复原材质，恢复 Gameplay 后可重新淡出；另测普通相机与 Patch 共用同一材质槽时的释放顺序。无新增仓库测试，未执行 UE 运行验证。
- **预防 / 冲突面：** 生命周期协调必须覆盖全部 evaluator 创建路径，不能把 PCM Action 注册与世界副作用拥有者等同。调整需兼容 Patch 保持节点状态、手动到期、Sequencer 编辑器停用。

### CR-R4 [P2] CR05 更改读值契约后，三个既有测试仍直接填充原始 Actor 字节

- **日期 / 状态：** 2026-12-02；本轮 API 契约变更导致测试夹具不兼容，静态确定，尚未运行自动化。生产引用读写链未发现同样漏迁移。
- **症状 / 触发：** 运行保留的 `ComposableCameraBugFixTests.cpp` 三项旋转测试。:794–800、:1016–1024、:1118–1130 只填写 SlotShapes/Storage 和 Actor 地址，不注册或写入 ActorReferenceSlots。新的 RuntimeDataBlock.h:397 仅读取权威 map，故节点 Actor 输入变 null，旋转断言失败。
- **根因：** 生产 TypeAsset 构建已迁移到注册槽与 typed WriteValue，手写测试夹具仍遵守原来的原始字节读取契约。HEAD 读取 Storage，因而这些夹具此前可工作。
- **相关文件 / 本次修改：** `Public/Core/ComposableCameraRuntimeDataBlock.h`、`Private/Tests/ComposableCameraBugFixTests.cpp`；本轮仅记录 BugLog。它们是此前保留的业务测试，不是已删除的 CR 临时探针。
- **修复状态 / 方向：** 已实施，IDE 编译/自动化验证待完成。既有夹具注册 Actor slot，再用 WriteValue<AActor*> 初始化；未恢复从原始字节读取对象指针。
- **回归测试名 / IDE 验证：** `System.Engine.ComposableCameraSystem.Nodes.SetRotation.FromActor`、`System.Engine.ComposableCameraSystem.Nodes.SetRotation.BeginPlayFeedsFirstRuntimeTick`、`System.Engine.ComposableCameraSystem.Nodes.RotationConstraints.ActorSpaceUsesExplicitActorPinDefaults`。可在 IDE 编译后由 Editor 自动化窗口运行这三项；本轮未新增测试代码。
- **预防 / 影响面：** 存储真值迁移必须审计生产消费者与保留测试的手工数据构造。避免把不合法夹具导致的失败误判成旋转节点算法回归。

### 2026-12-02 — CR-R1～R4 修复实施与复核

- **CR-R1 文件 / 修复：** `Private/Core/ComposableCameraContextStack.cpp` 在 Director::Evaluate 返回后，用 Director 指针重新查找存活 entry，仅给该 entry 写 LastPose；仅当同一 Director 仍在栈顶时 auto-pop，并检查 RunningCamera 有效性。不按名称认领同名新实例。本帧返回已计算的 Pose，保持既有 auto-pop 的帧输出策略，不递归求值新的栈顶。
- **CR-R2 文件 / 修复：** `Public/Core/ComposableCameraEvaluationTree.h`、`Private/Core/ComposableCameraEvaluationTree.cpp` 新增每节点操作号及弱 replacement 缓存。每次 Prune 分配独立 game-thread serial；激活、Resume 包根、DestroyAll、嵌套 Prune 推进 serial，使旧遍历停止后续子边写回、缓存发布和根安装。根安装还检查原根身份；非自 owning weak 缓存不会延长相机生命或形成自引用。每根为 O(V+E)，全部 Context 为 O(各根可达图之和)，未声称全栈只访问每节点一次。
- **复核追加边界：** 强制清源（如空 RefLeaf）后，右子树销毁回调可能取消操作。若外层 Transition 尚未完成，原逻辑会留下 Left=null 且永远不再推进的 Inner。已将来源缺失也作为折叠条件，下一次清理收敛；对应不落盘控制用例 `InterruptedForcedCollapseConverges` 已通过。无需后台 Tick 挂起过渡。
- **CR-R3 文件 / 修复：** `Private/Patches/ComposableCameraPatchManager.cpp` 显式包含 PCM 声明，在 ConstructCameraFromTypeAsset 后按 Outer 链取得 PCM 并注册 evaluator。无 PCM 的独立所有者跳过。挂起由既有 reconciliation 调用 StopEvaluation；恢复复用原 evaluator。没有给 Patch 绑定 PCM Actions 或更换节点 Manager。
- **CR-R4 文件 / 修复：** `Private/Tests/ComposableCameraBugFixTests.cpp` 将三项测试内四处 Actor 字节写入改为 RegisterReferenceSlot→WriteValue。前两项增加初始化解析断言；BeginPlay 测试移除直接给 RotationActor 赋值的后备路径，避免掩盖 slot 接线错误。保留既有 constraint 断言；该文件测试注册数量仍为 28。未新增测试用例、测试桥或探针。
- **历史与冲突面复查：** 再查 CR01 的节点职责限制、CR02 同名身份、CR03/04 共享所有权、CR05 权威引用槽、CR10 世界材质释放和 2026-12-02 快照清理。弱缓存不注册 UObject 引用，实际树 ARO 不变；不引入热路径容器/节点分配，不改变 live/frozen Pose、Patch 输出顺序或蓝图接口。
- **验证结果：** 两次独立代码复核与 `git diff --check` 通过。不落盘模型覆盖 Director 保持/Pop/重排/同名替换/移除下层/清空、共享 target 提升、frozen Pose、同帧多次清理、空 replacement、弱 self 释放、原地替换右子树、换根、DestroyAll、嵌套清理和中断后收敛。15 轮 Push/Pop：每轮处理 76 独立节点，含缓存命中共 91 次调用；两轮从 393206 降至 182 次模型调用。此计数不是 UE 性能测量，也不证明 C++/GC/材质运行通过。
- **回归与 IDE 交接：** 沿用 CR-R1～R3 上述手工规范和 CR-R4 三项既有自动化。因用户明确清除临时测试代码，本轮只迁移已有测试，运行时场景用不落盘模型核对。关闭 Editor，在 Rider/VS 完整编译后重开；不能仅用 Live Coding（EvaluationTree USTRUCT 的原生布局/头文件已变）。重点验证外部 OnDestroyed Pop、原 5/2/1/10 秒蓝图、快速交叠 Push/Pop、Patch 挂起/恢复材质和三项旋转自动化。当前尚无本轮 IDE 编译或 UE 执行结果。

## 2026-12-02 — Editor 启动访问冲突：引擎映像代码页与文件内容不一致

- **状态：** IDE 已显示 DebugGame Editor 构建成功；启动异常已在 Rider Debug 与不附加调试器的 Run 中复现。已确认直接出错机制及独立映像映射异常；底层成因与恢复结果待确认。本条不代表 CR-R1～R4 的 PIE/自动化验证通过。
- **症状 / 精确触发：** UE5_6.uproject 的 EngineAssociation 为 5.6。Rider 使用 `C:/Program Files/Epic Games/UE_5.6/Engine/Binaries/Win64/UnrealEditor-Win64-DebugGame.exe` 打开该项目，在 Editor 初始化首个 World 时发生 `EXCEPTION_ACCESS_VIOLATION writing address 0x38`。调用链为 UEngine::Init → UWorld::CreateWorld / InitWorld → FParticleSystemWorldManager::OnWorldInit → FParticleSystemWorldManager 构造函数 → PSCTickData 的 TArray 分配器默认构造；尚未进入相机正常 Tick。
- **直接根因 / 调试现场：** 本次调试进程中 `this / RBX = 0x278cac61380`，InWorld 为有效 Untitled World，`RDI = 0`、`RSI = 0`。异常地址 `0x7ffc782608ee` 的机器指令为 `mov qword ptr [rdi + 0x38], rsi`，Rider Memory View 确认原始字节 `48 89 77 38`。磁盘文件对应指令为 `48 89 73 38`，即 `[rbx + 0x38]`；并非构造函数收到了空 this。前面的 vtable 地址指令也存在字节差异，不能通过临时改寄存器继续执行来宣称修复。
- **独立证据 / 排除范围：** 只读检查 Rider Modules 中确认的 `C:/Program Files/Epic Games/UE_5.6/Engine/Binaries/Win64/UnrealEditor-Engine.dll`。普通文件读取与单独 Python 进程的 `CreateFileMappingW(PAGE_READONLY | SEC_IMAGE_NO_EXECUTE)` / `MapViewOfFile(FILE_MAP_READ)` 比对；此进程未加载执行 UE 或插件代码。独立映像映射仍读取到相同异常字节，因此不是仅凭 Rider 的反汇编显示作判断。Run 不附加调试器同样在构造函数写 0x38 崩溃，日志时间为本地 2026-12-02 00:54:22。此证据表明异常存在于系统提供的引擎映像内容中，无需执行相机插件修复路径即可观察；尚不能据此断言是物理内存、存储、驱动或其他具体因素造成。
- **比对范围 / 结果：** `.text` 比对 52,371,932 字节，共 4 处差异，均在 RVA `0x1cf0000` 所在 4 KB 页，异或值均为 `0x04`；`.uedbg` 比对 328,150 字节无差异。文件 SHA-256：`b14a7ad560938d4d73ff2e2c978e4cc1c9e4862bfbbd4245f2405e57813e23b7`。

  | RVA | 文件偏移 | 普通文件读取 | 独立映像映射 |
  |---|---|---|---|
  | `0x1cf0054` | `0x1cef454` | `00` | `04` |
  | `0x1cf0058` | `0x1cef458` | `3f` | `3b` |
  | `0x1cf08c8` | `0x1cefcc8` | `11` | `15` |
  | `0x1cf08f0` | `0x1cefcf0` | `73` | `77` |

- **处理 / 修改文件：** 本次只追加本 BugLog；未修改插件 C++、引擎安装文件或磁盘 DLL，未改调试进程内指令/寄存器。下一步保存工作后重启 Windows，重新比对上述映像字节并由 Rider 启动验证；重开 Editor 的对照已复现，不能当作恢复成功。当前未执行系统重启，未宣称异常已修复。
- **历史与影响面：** 复核 CR05 引用存储、CR10 FGCObject 材质所有权及 CR-R1～R4；当前证据不支持为此启动崩溃回滚这些修复。插件 Source 未发现 VirtualProtect / WriteProcessMemory 等改写代码页调用。启动日志另有宿主 CombatStateTreeUtility.h 的三个未初始化字段错误，未发现其与本次机器指令差异的因果证据，不合并为同一个问题。
- **回归规范 / 具体阻碍：** `Environment.EngineImageMatchesFileAndEditorStarts`：重启 Windows 后重新运行不落盘的只读文件/非执行映像比较，以上四处应一致；在 Rider 打开相同 UE5.6 项目，确认越过首个 World 初始化并进入 Editor，再进行原 CR 场景的 PIE 验证。未新增仓库测试代码：此故障阻止 Editor 初始化，插件单元测试不能证明或恢复系统映像页一致性；需要系统重启后的环境复核。独立只读映像比较已实际执行，并非纯时序模型。
- **预防 / 后续：** 对引擎构造期的近空地址异常，同时检查真实 this、出错指令、进程字节与磁盘文件，避免仅凭 C++ 行号猜测对象生命周期。若系统重启后再次出现映像/文件位差异，应继续保存证据并检查底层环境，不能靠增加空指针判断或修改引擎源码掩盖。

## 2026-12-02 — 数据与内存安全整体复查（CR-M1～M6）

范围：当前 26 个修改源文件及数据/引用/生命周期的直接消费者；另审 Patch、Modifier、异步动作和 MovieScene/LevelSequence 数据链。三路分工审查，主审复读候选；CR-M1/M2 额外独立交叉确认。以下均为开放项，本轮只写 BugLog，未修改生产代码。源码调用链及不落盘模型不是 UE 实测，未编译或运行 Editor/自动化；本轮也未重新验证上条启动环境问题。CR-M6 有明确第三方/遗留原生类型前提，与前五项分开评估。

### CR-M1 [P1] 完成回调替换根，释放正在执行的求值节点

- **日期 / 状态：** 2026-12-02，既有安全缺口，静态确认；CR-R1/R2 的清理保护没有覆盖求值过程。
- **症状 / 触发：** 同一 Context 内 A→B 使用非零时间过渡，无其他快照持有该根。外部 Controller 绑定实际 Transition 的公开 OnTransitionFinishesDelegate，完成时调用 PCM 的 raw-transition ActivateNewCamera 重载，以 nullptr transition 在同 Context cut 到 C。获取 Transition 时只取得其对象指针，不额外保存根 TSharedPtr。
- **根因 / 顺序：** EvaluationTree.cpp:270 直接 RootNode->Evaluate，无局部 shared owner；Inner:177 → TransitionBase.cpp:43/66 同步完成广播 → 外部激活 C → EvaluationTree.cpp:321 替换唯一根并析构旧 Inner → 返回 Inner:180/187/188，继续读取 Transition、写 CachedBlendedPose 和帧号。Shipping 仍有缓存写入，属于 native 堆对象释放后访问，不只是 UObject 等待 GC。UE5.6 SharedPointer.h:918–922 的赋值通过 swap 后释放旧 owner；函数调用不自动增加 shared 引用。
- **涉及文件 / 修复方向：** Private/Core/ComposableCameraEvaluationTree.cpp、Public/Core/ComposableCameraEvaluationTree.h，消费者 TransitionBase.cpp 与 Director.cpp。未修复；求值帧须保留正在访问节点的所有权，并处理回调后的结构变更。只在 Prune 加 guard 或只保住根而忽略可替换子边，不能宣称全面解决。
- **回归规范 / 验证：** `Manual.TransitionFinishedCutKeepsEvaluatingNodeAlive`。不落盘引用计数模型确认最后 owner 在回调内释放，局部保活对照不释放；两路源码复核通过。IDE 可按上述外部完成委托触发 cut，在 Inner 缓存写入前观察旧节点生命周期；修复还须覆盖 inter-context 右子树替换。遵守用户清除临时测试代码要求，未新增仓库测试。
- **历史 / 预防 / 冲突面：** 不使用被排除的 Node 内部退出案例。与 CR03/04 共享 Actor 生命周期和 CR-R2 清理操作号相关，但 Actor token 不保住 native node 本体。所有同步用户回调边界都需审执行对象所有权；需兼容冻结快照、同帧 memoization、完成一次性语义。

### CR-M2 [P1] Patch 到期销毁回调后沿用旧数组索引

- **日期 / 状态：** 2026-12-02，既有缺陷，静态确认；不同于历史 CR01 中待核的 CanRemain 插入路径。
- **症状 / 触发：** 活动非底层 Context 只有一个 Patch P。外部 Controller 通过公开 manager/instance 取得 evaluator 并绑定 OnDestroyed，回调 Pop 该 Context。P 到期，或先 ExpirePatch(handle, 0) 后执行下一次 Apply。
- **根因 / 顺序：** PatchManager.cpp:469 Destroy evaluator → Actor::Destroyed 同步广播外部 OnDestroyed → PCM::PopCameraContext → ContextStack::RetireContext:283 → Director::DestroyAllCameras:720 → PatchManager::DestroyAll:548 Reset ActivePatches → 返回原 sweep :472 RemoveAt(i)。此时 i=0、Num=0。Debug 越界检查失败，关闭检查后的 RemoveAt 参数非法。引擎会短路重复 Actor Destroy，但不会跳过 PatchManager 的 Reset。
- **另一个数据后果：** 若 OnDestroyed 改为向同一 manager 加入更低 Layer 的 Q，数组从 [P] 变为 [Q,P]，原 RemoveAt(0) 误删 Q。P 留在列表，Q 的 evaluator 仍存活却脱离 manager 管理。仅加 IsValidIndex 无法解决此变体。
- **涉及文件 / 修复方向：** Private/Patches/ComposableCameraPatchManager.cpp；关联 ContextStack、Director 和 PatchInstance。未修复；先按实例身份脱离活动集合再触发销毁，或使用明确的延迟变更协议，并审 DestroyAll/CanRemain 的同类回调边界。
- **回归规范 / 验证：** `Manual.PatchEvaluatorDestroyedPopsContext`、`Manual.PatchEvaluatorDestroyedAddsLowerLayerPatch`。两项不落盘顺序模型实际复现旧索引失效与误删 Q，另一路独立源码复核确认。IDE 按上述外部绑定逐项检查数组、实例身份及 evaluator 数量。未新增仓库测试或运行 UE。
- **历史 / 预防 / 冲突面：** 复查既有 Patch handle GC/bulk expiry、CR-R3 停用注册与 CR-R1 外层栈写回。外层防护不能修复 manager 内部 RemoveAt；反向迭代只处理本循环自己的删除，不能跨任意同步销毁回调保留索引。

### CR-M3 [P1] transient Context 降级循环被外部销毁回调缩栈

- **日期 / 状态：** 2026-12-02，既有缺陷；CR-R1 的有效性复查尚未覆盖此入口。
- **症状 / 精确触发：** 依次建立 [Gameplay, PersistentA, TransientB]，B 生命周期足够长。Controller 绑定 B.OnDestroyed，回调依次 cut Pop NewC、PersistentA。再 cut 激活持久 NewC。确保这些切换无来源快照持有 B（使用 nullptr raw transition 重载及无默认返回过渡）。
- **根因 / 顺序：** PCM.cpp:781/916 → ContextStack::DemoteNonTopTransientContextsToPending:307；Index=2 移除 B 得到 [Gameplay,A,C] → :315 RetireContext → 最后叶拥有者销毁 B → 外部回调两次 Pop 后只剩 [Gameplay] → 外层 --Index 得到 1 → :309 Entries[1] 越界。虽在 Retire 前 RemoveAt，后续迭代仍保留旧索引；与 Evaluate 中已有 IsValidIndex 防护不同。
- **涉及文件 / 修复方向：** Private/Core/ComposableCameraContextStack.cpp，消费者 PCM 的两个激活重载。未修复；回调后重新确认候选身份/集合状态，或使用可中止的退役批次，不跨回调沿用位置假设。
- **回归规范 / 验证：** `Manual.TransientDemotionDestroyedCallbackShrinksStack`。不落盘数组模型确认 next_index=1、len=1；已追实际 PCM→Retire→Destroy 路径。IDE 按四 Context 步骤验证，另覆盖回调重排/新建同名 Context。未新增仓库测试，未执行 UE。
- **历史 / 预防 / 冲突面：** 节点内退出约定保持。与 CR02 同名身份、CR03 共享销毁和 CR-R1 外部销毁回调相关，需同时维持底层 Context 规则与 transient 自动退役；新建同名项不能被旧任务认领。

### CR-M4 [P2] generic POD Struct 参数缺失类型身份校验

- **日期 / 状态：** 2026-12-02，既有数据校验缺口，静态确认；CR05 新 typed helper 保留了此路径。
- **症状 / 精确触发：** 用公开 ApplyStringValue 将 Payload 解析成 FLinearColor(R=1,G=2,B=3,A=4)，把所得 Block 应用到同名 Payload 为 FGuid 的合法 TypeAsset exposed variable。二者都是 16 字节 POD，错误输入被接受而非保留目标默认值；无需直接改 public 容器。
- **根因 / 顺序：** ParameterBlock.cpp:381–403 的 POD 分支只保存 Struct 枚举和 bytes，丢弃源 UScriptStruct；ParameterBlock.h:506–528 CopyRawTo 只比较 PinType 与大小。TypeAsset.cpp:42/1220–1251 虽知道目标 StructType，却没有源类型可比较。图布局只校验目标图，无法证明外部参数块类型匹配。错误字节写入后目标 SlotShape 仍为 FGuid，后续 typed read 也无法识别来源错误。
- **涉及文件 / 修复方向：** Public/Core/ComposableCameraParameterBlock.h、Private/Core/ComposableCameraParameterBlock.cpp、Private/DataAssets/ComposableCameraTypeAsset.cpp、Public/Utils/ComposableCameraBlueprintLibrary.h 的 generic POD thunk。未修复；保留并验证源 StructType，或让 generic Struct 统一走类型化存储，同时审全部入口和 GC 类型引用。
- **回归规范 / 验证：** `ParameterBlock.RejectsSameSizeDifferentPodStruct`。不落盘字节模型：颜色 1/2/3/4 被解释为整数 1065353216/1073741824/1077936128/1082130432；这只证明串型，不声称越界。UE Guid.h/Color.h 的 POD traits 和应用链已核。IDE 用上述公开 parser→ApplyParameterBlock 验证不应覆盖 FGuid 初值，并保留同类型正控。未新增仓库测试。
- **历史 / 预防 / 冲突面：** CR05 顶层 Actor/Object 的 canonical 引用修复仍有效。非 POD Struct 已做实际 UScriptStruct 比较，应保持；“同枚举、同大小”只证明拷贝长度，不能证明语义类型一致。

### CR-M5 [P2] Mixing 的空首槽在 AngleInterpolation 产生 NaN

- **日期 / 状态：** 2026-12-02，既有数值安全缺陷，静态与 IEEE 数值模型确认；不是本轮 CR09 判空修改引入。
- **症状 / 精确触发：** Mixing 的 Cameras=[None,有效相机类]，MixRotationMethod=AngleInterpolation，权重委托返回 [1,1]（符合文档输入权重大于零约定）。NormalizeWeights 自己把空首槽权重归零；TickCameras 为该槽保留默认 Pose。
- **根因 / 顺序：** MixingCameraNode.cpp:229–255 → Public/Math/ComposableCameraMath.h:475–485；首轮 TotalWeight=0，Alpha=0/0，旋转成为 NaN。后面的有效项仍计算含 NaN 的加权表达式，无法恢复；结果由 node→CameraBase 缓存→PCM 最终 Rotation 传播。UE 开启 ENABLE_NAN_DIAGNOSTIC 时会诊断/清零；关闭诊断时 NaN 可传播，不能把 Debug 清零当作算法正确。
- **涉及文件 / 修复方向：** Public/Math/ComposableCameraMath.h、Private/Nodes/ComposableCameraMixingCameraNode.cpp。未修复；跳过零贡献，明确全部有效权重为零的回退行为，保持权重与相机索引对应。
- **回归规范 / 验证：** `Mixing.AngleInterpolationSkipsMissingLeadingChild`。不落盘 IEEE 模型两轮得到 alpha=NaN/yaw=NaN、随后 alpha=1/yaw 仍 NaN。IDE 用 [None,valid]、[None,None,valid]、全部无效，以及全部有效正权重对照。未新增仓库测试/运行 UE。
- **历史 / 预防 / 冲突面：** CR09 只修销毁阶段空槽；本项属于 Tick 数据链。不能靠要求调用者传正权重解决内部无效槽生成的零权重。避免改动 Matrix/Circular/Quaternion 插值及其他合法权重归一化语义。

### CR-M6 [P1，有条件的扩展边界] POD 原生 Struct 的内嵌对象引用绕过 GC

- **日期 / 状态：** 2026-12-02，代码机制确认，未做 UE GC 实测。触发前提是第三方/遗留原生 USTRUCT 为 POD 且内部有原始 UObject 指针；未声称当前内置节点已提供这种 payload，也未泛化到全部 Blueprint Struct 或 TObjectPtr Struct。项目新增字段必须使用 TObjectPtr 的约定保持。
- **症状 / 精确触发：** 原生 USTRUCT 没有用户构造函数，仅含 `UPROPERTY() AActor* Target;`，可自动满足 C++ POD。扩展节点以该 Struct 为输出/变量，把 Target 写入数据块；销毁 Target 并 GC。节点自身反射字段可被 GC 清空，但数据块内原始副本仍持有旧地址，随后通过相同 Struct pin 读回，重新传播悬空引用。
- **根因 / 证据：** NodePinTypes.h:560 仅看 STRUCT_IsPlainOldData。UE5.6 IsPODType.h 使用 __is_pod；Class.h:1356/1372、Class.cpp:3183 自动设置 POD 标志，不能认为这是作者对“无 GC 引用”的显式 opt-in。TypeAsset.cpp:176–224 因而把 Struct 放入 raw Storage；RuntimeDataBlock.cpp:22–28 只注册顶层 Actor/Object，:76–146 的 ARO 不扫描 raw Struct 中的对象字段。类型元数据被引用跟踪不等于值内对象被跟踪。
- **涉及文件 / 修复方向：** Public/Nodes/ComposableCameraNodePinTypes.h、Private/DataAssets/ComposableCameraTypeAsset.cpp、Private/Core/ComposableCameraRuntimeDataBlock.cpp，以及 ParameterBlock generic Struct 入口。未修复；raw 字节存储的准入条件还必须排除 GC 引用/自定义 ARO 需求，有此需求的类型应使用受跟踪的类型化槽。
- **回归规范 / 验证阻碍：** `RuntimeDataBlock.PodStructWithObjectReferenceUsesTrackedStorage`。需要原生反射 fixture、UHT/IDE 编译和真实 GC 才能做完整回归；当前遵守不新增临时测试代码要求，仅追源码与引擎 trait。IDE 应验证 Actor 销毁/GC 后 payload 引用清空、普通 UObject 仅由 payload 持有时仍存活，以及纯数值 POD 正控。
- **历史 / 预防 / 冲突面：** CR05 处理顶层指针，未覆盖内嵌结构体。对扩展 API，POD 只意味着 C++ 复制/析构特性，不能推出 UE GC 安全；不要把历史 raw 指针类型误当成新项目编码规范允许的写法。

本轮未提升为缺陷的候选：ParameterValue.Data 不参与反射存档但无产品持久化消费者/契约；本机 Collector 的局部 TObjectPtr ARO 走同步处理，不是延后写回栈地址；Actor pin 赋值已有目标 PropertyClass 检查；稀疏 Graph Rebuild 的索引消费者、OcclusionFade 共享引用跟踪及弱 replacement 未发现确定新增安全问题。未将本轮发现归因于前条引擎映像位差异。

## 2026-12-02 — CR-M1～M5 修复实施（IDE 验证待完成）

用户授权“1～5改一下”。修改目标为 UE5_6 项目内的 ComposableCameraSystem；保留此前未提交修复。CR-M6 未纳入本次修改，仍开放。以下补充各项修复结果；上节保存发现时的触发链与根因。未调用命令行构建、Editor 或 UE 自动化，不能把源码复核或不落盘模型当成 UE 执行结果。遵守先前清除临时测试代码要求，未恢复 Review 探针、临时 UCLASS 或自动测试入口；各项回归规范保留，IDE 完整编译和真实回调/GC 验证仍待执行。

### CR-M1 — 求值调用持有当前节点及选定子边

- **症状 / 触发 / 根因：** 同 Context A→B 完成时，外部 OnTransitionFinishes 回调 cut 到 C；替换唯一 root 释放正在执行的 native wrapper，返回后访问已释放内存。仅保活 root 仍遗漏 inter-context 右子边或 snapshot 替换。
- **修复 / 文件：** `Private/Core/ComposableCameraEvaluationTree.cpp`。Tree 持有 RootToEvaluate，Inner 持有 TargetNode / SourceNode 并捕获当前 Transition，Reference 持有 SnapshotToEvaluate。全部递归调用先复制 shared owner；本帧用已捕获输入完成，不写回旧 root/child 边。
- **语义 / 预防：** wrapper 始终记录本帧结果；回调替换边也不会让同帧第二条 DAG 路径重复推进 transition。新边从下一帧生效。求值阶段不使用全局 cleanup serial 作取消依据，避免无关树变更把未完成混合变成一帧 target cut；已有 prune serial 保护保持。
- **回归规范 / 验证：** `Manual.TransitionFinishedCutKeepsEvaluatingNodeAlive`，并覆盖 inter-context target 替换、reference snapshot 替换、嵌套 source 完成回调修改独立 tree、同帧 DAG 再访。源码逐一确认四处递归调用都使用局部 owner；引用计数/求值顺序模型验证生命周期与新拓扑保留。IDE 仍需按上述外部回调触发并确认无释放后写入、无重复计时；尚无 UHT/UE 执行结果。
- **历史 / 冲突面：** 复查 CR03/04 Actor token 与 CR-R2 prune memoization。局部 shared 引用不分配新节点，不改变 source live/frozen 选择或 Patch 顺序；不以 Node 内部退出作为测试前提。

### CR-M2 — Patch 固定求值批次，按身份先移除后销毁

- **症状 / 触发 / 根因：** 到期 evaluator.OnDestroyed 回调 Pop 所属 Context，DestroyAll 清空列表后旧 sweep 索引越界；回调插入更低层 Q 则旧索引误删 Q。CanRemain 对同一列表 Add 也不能保留 range iterator。
- **修复 / 文件：** `Private/Patches/ComposableCameraPatchManager.cpp`、`Public/Patches/ComposableCameraPatchManager.h`。新增 UPROPERTY ApplyingPatches 复用快照，构造/AddPatch 冷路径预留容量；Apply 固定初始数量、逐次拷贝实例指针，新增项下一次 Apply 参与。sweep 重新按实例身份定位，RemoveAt(NoShrink) 后设置 Expired/alpha=0、清空 Evaluator，再 Destroy。
- **回调协议 / 预防：** DestroyAll 使用先 Pop 后 Destroy，期间拒绝 AddPatch、递归 DestroyAll 为空操作；递归 Apply 返回输入 pose。快照保持到外层 Apply 完成；回调清理的实例不会继续 Tick/Blend。CanRemain 返回后仅仍 Active 的实例可进入 Exiting，避免重启已请求的退出。清理不再跨回调持有活动数组索引。
- **回归规范 / 验证：** `Manual.PatchEvaluatorDestroyedPopsContext`、`Manual.PatchEvaluatorDestroyedAddsLowerLayerPatch`，并补 CanRemain 插入/清空、嵌套清理、批量到期与超过预留容量。8 个不落盘模型实际通过，包括回调插入 12 项触发快照 backing storage 迁移的模拟；独立源码 CR 核对 UE5.6 TArray API、UPROPERTY 保活与固定索引循环。IDE 需确认原 Pop 崩溃消失、Q 未误删且下一帧才推进、清理后 handle 为 Expired。未运行 UE。
- **历史 / 冲突面：** 保留 CR-R3 Patch evaluator 停用注册、Initialize(nullptr) 的 Action 隔离、弱 public handle 与 bulk expiration 语义。自定义 Node::OnInitialize 在 AddPatch 尚未发布实例时主动 teardown 属原有构造期边界，本项没有宣称覆盖任意节点内 Manager 操作。普通稳态 Apply 不增加堆分配。

### CR-M3 — transient 降级使用初始身份工作表

- **症状 / 触发 / 根因：** [Gameplay,A,B,C] 中 B 被退役，其外部 OnDestroyed 连续 Pop C/A；原循环随后访问缩栈前的 Entries[1]。
- **修复 / 文件：** `Private/Core/ComposableCameraContextStack.cpp`。降级开始时反序保存弱 Director 身份；每个候选在 Retire 前重新按对象身份查找，并复查非顶层与当前 transient 状态。回调删除、重排、重建同名项均不沿用旧位置；新 Director 不归原批次。
- **回归规范 / 验证：** `Manual.TransientDemotionDestroyedCallbackShrinksStack`；顺序模型覆盖缩至单项、候选移至顶、同名替换、回调新增、空栈和单项。IDE 沿上节四 Context 步骤验证无越界，且新的同名 Context 不被原任务退役。未运行 UE。
- **预防 / 冲突面：** 复查 CR02 唯一 Director 身份及 CR-R1 pose 写回。TInlineAllocator<8> 避免常见小栈临时分配，超过 8 项仅激活路径可能分配，非每帧求值路径；保留原反向退役顺序和共享 snapshot 生命周期。

### CR-M4 — POD Struct 参数保留并校验真实类型

- **症状 / 触发 / 根因：** 字符串入口构造 Payload=FLinearColor，再应用到同名 FGuid 槽；旧存储只留 Struct 枚举及 16 bytes，无法区分语义类型。
- **修复 / 文件：** `Public/Core/ComposableCameraParameterBlock.h`、`Private/Core/ComposableCameraParameterBlock.cpp`、`Private/DataAssets/ComposableCameraTypeAsset.cpp`、`Private/DataAssets/ComposableCameraActionTypeAsset.cpp`、`Public/Utils/ComposableCameraBlueprintLibrary.h`、`Private/LevelSequence/ComposableCameraExposedBagUtils.cpp`。ParameterValue 新增 UPROPERTY StructType，并由 Block ARO 上报；typed Set、parser、wildcard thunk、Sequencer Bag 均填源类型。CopyRawTo 对 Struct 强制 expected type 精确相同，TypeAsset 再核实际 SlotShape，Action 传反射目标类型。
- **回归规范 / 验证：** `ParameterBlock.RejectsSameSizeDifferentPodStruct`。10 条源码断言和 11 个不落盘拷贝模型通过：同尺寸错型、同型正控、任一身份缺失、陈旧目标 SlotShape、字节尺寸/PinType 不符、缺参数、primitive 与 Action 对照。独立 CR 逐入口核对；UE Class.h 的 TBaseStructure 支持 FGuid/FLinearColor/FFloatInterval，未知 C++ 类型安全得到空身份。IDE 需真实 parser→Apply 验证 FGuid 未被颜色字节覆盖，并验证蓝图/Sequencer 同类型正控；未 UHT 编译/真实 GC。
- **兼容 / 预防 / 冲突面：** 手工 generic byte entry 必须携带 StructType，旧无身份输入安全拒绝。既有 fallback 保持：ExposedVariable 回 InitialValueString，ExposedParameter 保留槽值，Action 保留模板值。拷贝/MoveTemp/Override 传递类型身份；非 POD 存储分类、Enum、顶层 Actor/Object 权威引用语义均不变。本项只追踪类型对象，不解决 M6 的 payload 内嵌对象引用。

### CR-M5 — AngleInterpolation 跳过零贡献

- **症状 / 触发 / 根因：** Mixing Cameras=[None,有效相机]，委托合法权重 [1,1]；NormalizeWeights 将首槽归零，AngleInterp 首次 0/0 导致 NaN。
- **修复 / 文件：** `Public/Math/ComposableCameraMath.h`。AngleInterpRotation 在累加与除法前跳过精确零权重，空数组/全零返回既有初始 ZeroRotator；不压缩槽索引、不改变其它 rotation mixing 方法。
- **回归规范 / 验证：** `Mixing.AngleInterpolationSkipsMissingLeadingChild`。不落盘 IEEE/float32 模型覆盖 L1/L2/SoftMax 下首空、连续首空、全空，以及空数组和中间零共 11 项；5,000 组全正权重与原算法逐值一致，旧代码前导零 NaN 对照可复现。IDE 仍需实际节点→Pose→PCM Rotation 验证有限值及全有效正控；未运行 UE。
- **预防 / 冲突面：** 复查 CR09 空子项销毁保护；输入正权重不能保证内部归一化后非零。修复不改变合法正权重的角度绕行、L1/L2/SoftMax 归一化或 Matrix/Circular/Quaternion 方法。

### CR-M1/M3 连带复查 — 外层激活不得覆盖销毁回调的新状态

- **日期 / 症状 / 触发：** 2026-12-02。M3 缩栈场景即使修掉循环越界，PCM 激活结尾仍会 RunningCamera=已销毁的 C。另一个直接外部回调案例：普通 cut A→B，A.OnDestroyed 再激活 C；Tree root 已为 C，旧 Tree/Director 尾部却把缓存相机写回 B。
- **根因：** 同步销毁发生在 root/右边赋值释放旧 shared owner 时，调用链各层在回调返回后继续发布旧请求的状态。仅保护容器索引不能解决这一串旧值写回。把 Director 返回值无条件换成“实际 C”也不安全：SetViewTarget 把返回值当本次新建 proxy，会清空 C 的节点；PCM 会把外层 B 的构造委托绑定给 C。
- **修复 / 文件：** `Private/Core/ComposableCameraEvaluationTree.cpp` 在替换边前发布新 RunningCamera、清空 root 前发布空值；`Private/Core/ComposableCameraDirector.cpp` 完成后从 Tree 同步，包括 Resume/DestroyAll；四个 Activate 重载及 Reactivate 只返回本次仍有效且仍为 target 的新实例，否则 nullptr，契约写入 `Public/Core/ComposableCameraDirector.h`。`Private/Core/ComposableCameraPlayerCameraManager.cpp` 的两个 Activate、Reactivate、Resume、SetViewTarget 完成后从当前 Stack 同步；仅仍活动的本次实例可发布 CurrentOnPreBeginplayEvent。
- **回归规范 / 验证：** `Manual.DestroyedCallbackActivationWins`、`Manual.TransientDemotionKeepsActualActiveCamera`。不落盘状态模型覆盖普通 cut、reference-source cut、inter-context 右边 cut、B 局部 leaf 释放再激活 E、DestroyAll 回调激活 C，以及正常 B 正控。独立 CR 跟踪全部 RunningCamera 写点及直接 Director 消费者；既有 ReactivateNoRunningCamera 测试仍预期 nullptr，无需修改。IDE 需确认树/Director/PCM 相机一致，嵌套 C/E 保留正确节点与构造委托；未运行 UE。
- **预防 / 冲突面：** 销毁可同步再入，状态发布顺序必须覆盖 Tree→Director→PCM 整条链；创建请求返回值与当前状态查询须分清。PCM 对外激活返回当前活动相机的既有行为保留，Director C++ 的失败/被替代返回值明确收紧为 nullptr；复查 SetViewTarget、临时 Context、Modifier Reactivate 和原 Resume 调用。任意 Node 初始化内主动改 Manager、强制 GC 和任意递归自定义 Evaluate 不属于本次已验证范围。

**交接：** 已同步 DesignDoc、TechDoc、ExecutionFlowExamples。ParameterValue 新增反射字段，PatchManager 新增反射快照及原生 guard 字段；必须关闭 Editor，在 Rider/Visual Studio 完整编译，再重开验证，不能仅用 Live Coding。当前状态为源码修复和模型复核完成、IDE 编译/UE 回归待完成。


## 2026-12-02 - PatchManager included a nonexistent TGuardValue header

- Symptom / trigger: compile the camera lifetime/data-safety changes in either
  UE5.6 or UE5.7. PatchManager includes Misc/GuardValue.h, which neither SDK ships.
- Root cause: the CR-M2 reentrancy guard used the correct TGuardValue type but an
  unverified include path. This is a source defect, not a UE5.7 API difference.
- History / blast radius: reviewed CR-M2 Apply/DestroyAll guards and all new
  includes. No guard logic, callback order, data layout or public API changes.
- Fix / files: replace the include with Templates/UnrealTemplate.h in
  Source/ComposableCameraSystem/Private/Patches/ComposableCameraPatchManager.cpp;
  update this log and TechDoc. Apply the same source correction to the UE5.7 port.
- Regression specification: Build.PatchManagerGuardValueHeader. Read-only SDK
  checks confirm the old path is absent and the actual header declares TGuardValue
  in both installed engine versions; diff checks pass. A runtime test cannot
  prove preprocessing succeeds. No temporary test fixture is added.
- Verification blocker: project rules require IDE compilation. Close the editor,
  compile the relevant Editor target in Rider/Visual Studio, and confirm this
  translation unit has no missing-header error. Compilation has not been run.
- Prevention / conflicts: verify added include paths against the actual SDK;
  do not infer header names from utility types or hide source errors in port-only
  branches. Patch envelope and cleanup behavior are unchanged.

## 2026-12-05 — 全项目静态审查：CR-D01～D10

基线 `ac213d4b036a33bb81692fd72f43be0b10d7a698`，UE5.6。完整调用链、精确复现步骤、涉及文件、回归规范及模块评价见 [CodeReview-2026-12-05.md](CodeReview-2026-12-05.md)。编号 D01～D10 对应该报告 R01～R10。

以下逐项描述保留最初审查时的基线状态；后续修复状态见本节末尾“修复追记”。未编译/运行 UE；Manual.* 为待执行规范，不代表测试通过。所有源码位置以本次基线为准。检查了旧 CR01/CR06 的设计边界、12/01 生产修复、12/02 CR-R/CR-M 修复；没有把这些已修项重复计算为新缺陷。

### CR-D01 [P1] Blueprint pin binding 缓存跨重编译失效

- 日期：2026-12-05。症状：再次激活自定义 Blueprint node 时错误字段写入或反射指针释放后访问。
- 复现：Object/Struct pin 先运行建立缓存，退出 PIE，改 Blueprint 字段并 Compile，同 Editor 再次运行。
- 原因：NodeBase.cpp:456 命中原 UClass*，返回旧 FProperty*/offset；UE 编译器原地重建 GeneratedClass 属性，shared table 不保活属性。
- 涉及文件：`Private/Nodes/ComposableCameraCameraNodeBase.cpp`。未修复；方向为明确 compile/reinstance 缓存失效协议。
- 回归：`Manual.PinBindings.BlueprintRecompileInvalidatesLayout`。缺口：没有覆写 GetPinDeclarations 的可变 Blueprint fixture；需 Editor 实际编译/重实例化验证，详见报告 R01。
- 预防/冲突面：缓存绑定结构版本，不能只看类型地址；影响 Node auto resolve、Modifier 属性读取、Blueprint 扩展及 LiveEdit。

### CR-D02 [P1] Mesh 退出的外部销毁回调结束外层状态寿命

- 日期：2026-12-05。症状：退出 Mesh Layer 后使用已析构 State/LayerState。
- 复现：CameraType Layer 使用 cut 退出；外部相机 OnDestroyed 调 ClearMeshLayers(同玩家)；无其他快照保留该相机。
- 原因：MeshWorldSubsystem.cpp:749 同步 Pop；Context 已移除后销毁相机，回调清空 ActiveLayers/删除 PlayerStates；770–773 及 529 仍使用原引用。inline capacity 保留不保留元素寿命。
- 涉及文件：`Private/MeshCamera/ComposableCameraMeshWorldSubsystem.cpp`。未修复；方向为先摘除、回调后重查身份或延迟重入写操作。
- 回归：`Manual.Mesh.ExitDestroyedCallbackClearsOwner`。缺口：现有 query/几何 fixture 不覆盖外部 OnDestroyed 集成链；IDE 需验证单层、嵌套、回调新建 Layer 与有过渡正控。
- 预防/冲突面：数组元素引用不得跨外部回调；影响 Mesh profile 清理、Context、Modifier 与玩家 teardown。触发不依赖节点内部执行控制操作。

### CR-D03 [P1] 旧插件 latent 回调捕获局部指针变量引用

- 日期：2026-12-05。症状：正常完成就可读取已结束寿命的栈变量，UB。
- 复现：旧插件 SetPropertyByName(Duration>0)，thunk 返回后等待完成/中断广播。
- 原因：`../Private_ComponentCameraSystem_v5.6/Source/ComponentCameraSystem/Public/Utils/ECameraLibrary.h:621` 捕获 `&Action`；ESetPropertyLatentAction.h:301 延后执行 lambda。
- 涉及文件：上述两文件。未修复；方向为捕获指针值并统一注销协议。
- 回归：`Manual.LegacyLatent.CompletionAfterCallerReturns`。缺口：CCS 测试不依赖旧插件；需旧模块 Blueprint latent fixture，直接 new Action 绕过 thunk 不覆盖问题。
- 预防/冲突面：异步回调禁止捕获调用帧局部变量引用；影响旧插件 property animation、完成/中断及 registry 清理。

### CR-D04 [P1] 旧插件 latent registry 未随任务销毁注销

- 日期：2026-12-05。症状：下一次 property animation 解引用已释放任务。
- 复现：未完成时销毁 CallbackTarget 或 World；引擎删除 latent action；另一 Actor 再调用 SetPropertyByName。
- 原因：静态 ActionList 仅在正常完成/显式中断广播时删除；析构与 NotifyObjectDestroyed/NotifyActionAborted 没有注销。ECameraLibrary.h:613 仍调用旧指针的 IsSameProperty。
- 涉及文件：同 D03，另 `ESetPropertyLatentAction.h:114`。未修复；方向为所有销毁路径 exactly-once 注销。独立于 D03 捕获错误。
- 回归：`Manual.LegacyLatent.OwnerDestroyedUnregistersAction`。缺口：需真实 LatentActionManager owner/world teardown fixture；IDE 验证销毁调用者、重复 PIE、跨 World 再启动。
- 预防/冲突面：全局原生 registry 不得超出 UE owner 生命周期；影响旧插件跨 World/PIE 任务隔离。

### CR-D05 [P2] GC ARO 重复展开共享 DAG

- 日期：2026-12-05。症状：少量唯一节点产生大量 GC 扫描，非泄漏。
- 复现：长过渡未完成时重复 Push/Pop；旧根同时出现在 resumed target 与 source snapshot。
- 原因：`Private/Core/ComposableCameraEvaluationTree.cpp:989,995–998` ARO 递归无去重。Prune 的 CR-R2 修复不保护此处。
- 涉及文件：EvaluationTree.cpp。未修复；需 GC 适用的去重策略，注意并行 collector。
- 回归：`Manual.EvaluationDAG.GCVisitsScaleWithUniqueNodes`。纯内存模型 20 轮=101 唯一节点/6,291,451 次访问；非 UE 耗时。缺口：现有树测试无计数 collector；需 IDE 验证完整引用集合、真实 GC 与线性增长。
- 预防/冲突面：所有 tree→DAG 消费者都审复杂度；不可复用游戏线程 prune serial 破坏 GC 线程安全。

### CR-D06 [P2] Legacy Sequencer 输入更新重置内部变量

- 日期：2026-12-05。症状：Start 链 Counter 每帧保持初值+1，不能累计。
- 复现：内部 Counter=0，每帧 Counter=Counter+1，连续运行 legacy LevelSequenceComponent。
- 原因：LevelSequenceComponent.cpp:342 每帧调用 ApplyParameterBlock；TypeAsset.cpp:1328–1342 重播 InternalVariables 初值。legacy compute chain 本来被跳过，不计入此问题。
- 涉及文件：`Private/LevelSequence/ComposableCameraLevelSequenceComponent.cpp`、`Private/DataAssets/ComposableCameraTypeAsset.cpp`。未修复；分开初始化与输入更新。
- 回归：`Manual.LegacySequencer.PreservesInternalVariableState`。缺口：需 component+Start Set-variable 集成 fixture；IDE 验证 1/2/3、新 CameraInstance 正控、动画输入更新、重建时重置。
- 预防/冲突面：运行状态与作者默认值分层；影响 Sequencer、Patch 参数更新，不能随意改变所有 ApplyParameterBlock 消费者。

### CR-D07 [P2] K2 固定 pin 与动态参数同名

- 日期：2026-12-05。症状：编译搬错连线/读取固定控制值，重建可丢固定 pin。
- 复现：exposed variable 命名 PlayerIndex，Activate 添加 override，两个同名 pin 连不同值；再移除 override 或切换资产并重建。
- 原因：Activate K2 :1034 仅动态互斥，:1061/1185 用原名 CreatePin，:1288 与 :994 FindPin 返回固定首项。UE 不强制 pin 名唯一。
- 涉及文件：UncookedOnly/Private 的 `K2Node_ActivateComposableCamera.cpp`、`K2Node_AddCameraPatch.cpp`、`K2Node_ActivateComposableCameraFromDataTable.cpp`。未修复；动态内部身份与参数显示名分离，统一共用逻辑。
- 回归：`Manual.K2.DynamicPins.StaticNameCollision`。缺口：无相关 K2 编译 fixture；IDE 覆盖 PlayerIndex/ContextName/ReturnValue/execute 的生成、编译、重建、删除、换资产。
- 预防/冲突面：名称并非身份；修复须迁移旧 Blueprint pin links，避免只改创建端导致 ExpandNode/重建不兼容。

### CR-D08 [P2] 旧 Cutscene Action Pop 同名新 Context

- 日期：2026-12-05。症状：新 cutscene 被旧任务清理。
- 复现：A 播放 Cutscene；外部 Pop；B 新建同名 Context；A 完成或 Stop。
- 原因：AsyncPlayCutsceneSequence.cpp:215–218 只按 CutsceneContextName 清理，未保存 Director 身份/独占权。
- 涉及文件：`Private/AsyncActions/AsyncPlayCutsceneSequence.cpp`。未修复；按实例匹配或独占 temporary Context，并明确重叠语义。
- 回归：`Manual.Cutscene.OldActionCannotPopReplacementContext`。缺口：缺少真实 SequencePlayer completion 与 Context 联动 fixture；IDE 验证新 Director 保留、旧 player 收尾、单次正常播放。
- 预防/冲突面：名称重用不等于旧 owner 延续；影响 async sequence、外部打断、SetViewTarget 与 Context 恢复。

### CR-D09 [P2] Mixing 热路径数组持续分配

- 日期：2026-12-05。症状：非空 Mixing 每帧分配/释放临时数组，违反热路径规则；未测帧时间。
- 复现：常量 weights、固定子相机，连续 tick；Rotation/Both 还分配 Rotations。
- 原因：MixingCameraNode.cpp:55/251 局部 Poses Add，:276–277 局部 Rotations SetNum；weights 按值返回无复用约定。
- 涉及文件：`Private/Nodes/ComposableCameraMixingCameraNode.cpp`。未修复；初始化预分配并复用，明确缓冲和重入协议。
- 回归：`Manual.Mixing.SteadyStateAllocationBudget`。阻碍：无 UE 分配采样；IDE 用 Insights/allocator 计数验证预热后稳态，值测试不能证明不分配。
- 预防/冲突面：热路径不使用默认堆 allocator 的临时增长容器；改缓冲时保持权重/缺槽对齐和旋转算法结果。

### CR-D10 [P1，条件性，复核旧 CR-M6] POD Struct 内嵌引用

- 日期：2026-12-05。原 CR-M6 仍开放，未重复计算为新发现。
- 症状/复现/原因：遗留 native POD USTRUCT 内嵌 raw UPROPERTY UObject*，被 NodePinTypes.h:560 归为 raw Storage；payload 内引用不参与 ARO，普通对象可丢保活，销毁 Actor 后可重播悬垂引用。未声称内置节点已触发。
- 涉及文件：NodePinTypes.h、TypeAsset.cpp、RuntimeDataBlock.cpp、ParameterBlock generic Struct 入口；本轮未修改。方向：分类额外排除 GC 引用和自定义 ARO 需求。
- 回归沿用 `RuntimeDataBlock.PodStructWithObjectReferenceUsesTrackedStorage`。阻碍：需 native UHT fixture 和真实 GC；IDE 验证对象保活/销毁后清空与纯数值正控。
- 预防/冲突面：POD 不推出 GC 安全；影响第三方扩展 Struct transport，项目新增字段 TObjectPtr 约束保持。

### 2026-12-05 修复追记 — 已落源码，IDE 验证待完成

用户要求修改后，以上 D01～D10 均已提交到当前工作树（未创建 git commit）。
每项根因、触发和冲突面沿用上文；实际修复与新增回归如下。修复前重新检查
旧 CR-M4/M6、Context retirement、Mesh owner teardown、变量初始化及 pin 迁移消费者。

| Bug | 实际修改 / 文件（相对 Source） | 新增自动化回归 |
|---|---|---|
| D01 | Runtime `Nodes/ComposableCameraCameraNodeBase.h/.cpp`：弱 UClass key，检查完整父类链 FieldPathSerialNumber；冷路径重建并清死 key；调用者持有 shared table。 | `ComposableCameraSystem.Editor.PinBindings.BlueprintRecompileInvalidatesLayout` |
| D02 | Runtime `MeshCamera/ComposableCameraMeshWorldSubsystem.h/.cpp`：所有写入口 FIFO 延迟重入；state 保留 GC registry；弱请求执行时重验 owner。旧 owner 清理后再绑定新 EndPlay，避免首次绑定/PCM 更换立即被解绑。 | `ComposableCameraSystem.Review.Mesh.ExitDestroyedCallbackClearsOwner`；包含 Clear、Update 离开、Unregister、再入、FIFO、PCM 更换与 PC 销毁 |
| D03 | 旧插件 `ComponentCameraSystem/Public/Utils/ECameraLibrary.h`：按值捕获 Action，完成时取得 registry。 | `ComponentCameraSystem.Latent.CompletionAfterThunkReturns`；真实 FFrame VM 调原 CustomThunk |
| D04 | 旧插件 `Public/Utils/ESetPropertyLatentAction.h`：完成、abort、owner 销毁、析构统一一次性通知并注销；销毁路径不写已过期 OutPin。 | `ComponentCameraSystem.Latent.AbortUnregistersOnce`、`OwnerDestroyedUnregistersOnce`、`WorldDestroyedUnregistersOnce`（同前缀） |
| D05 | Runtime `Core/ComposableCameraEvaluationTree.h/.cpp`：collector-local visited 集合，所有 DAG 边共享本次 visited；每个不同引用槽仍提交。 | `System.Engine.ComposableCameraSystem.ReviewSafety.DAGReferenceVisits` |
| D06 | Runtime `DataAssets/ComposableCameraTypeAsset.h/.cpp` 新增 ApplyParameterInputs；`LevelSequence/ComposableCameraLevelSequenceComponent.h/.cpp`、`Patches/ComposableCameraPatchManager.cpp` 的持续更新改入口。初始化保留 ApplyParameterBlock。 | `ComposableCameraSystem.Review.LegacySequencer.PreservesInternalVariableState` |
| D07 | UncookedOnly 三组 Activate/FromDataTable/AddPatch K2 `.h/.cpp` 与新 `ComposableCameraK2ParameterPins.h/.cpp`：内部名称加命名空间；旧 pin 根/拆分子项先迁移，再重建。显示名、参数键不变。 | `ComposableCameraSystem.Editor.K2.DynamicPins.StaticNameCollision`、`LegacySplitPinMigration`（同前缀） |
| D08 | Runtime `AsyncActions/AsyncPlayCutsceneSequence.h/.cpp`：要求配置内未占用 Context；构造回调捕获 Director 身份；先 Stop/Destroy player，再按当前身份 Pop；清理阻止同 action 重入。 | `System.Engine.ComposableCameraSystem.ReviewSafety.CutsceneContextOwnership` |
| D09 | Runtime `Nodes/ComposableCameraMixingCameraNode.h/.cpp`：初始化/重建预配 pose/rotation scratch，逐槽覆盖；pose scratch GC 可见；防嵌套求值覆盖。 | `ComposableCameraSystem.Review.Mixing.ReusesEvaluationBuffers` |
| D10 | Runtime `Nodes/ComposableCameraNodePinTypes.h` 排除含引用、容器、未知字段或自定义 ARO 的 POD；`Core/ComposableCameraParameterBlock.h` 拒绝 unsafe generic Set/CopyRawTo，要求 SetStruct。M4 精确类型身份校验保留。 | `System.Engine.ComposableCameraSystem.ReviewSafety.PodReferenceStorage` |

测试文件：Runtime `Private/Tests/ComposableCameraReviewSafetyTests.cpp`、
`ComposableCameraReviewLifecycleTests.cpp` / `ComposableCameraReviewLifecycleTestObjects.h`；
Editor `Private/Tests/ComposableCameraReviewPinTests.cpp` / `ComposableCameraReviewPinTestTypes.h`；
旧插件 `Private/Tests/ESetPropertyLatentActionTests.cpp`。共 13 项新 automation，均未执行。

验证边界与后续防护：

- 编译和自动化受项目规定限制，只能交 IDE；关闭 Editor，Rider/Visual Studio 完整编译后重启。
  涉及反射测试类、成员和 K2 序列化字段，不适用 Live Coding 验收。
- D01 实际临时 Blueprint 编译 fixture 已写入；shared table 仅保活原生表，
  不允许把旧 FProperty 跨任意 Blueprint compile 继续使用。
- D08 的 identity 测试没有真实 CameraCut track/local-player 播放 fixture。
  **剩余风险：外部 Pop/替换后，旧 Sequencer 的 preanimated restore 仍可能直接
  调 PCM.SetViewTarget 并改变当前相机；自然结束时 restore 早于 OnFinished。**
  Stop 前设置 bDisableCameraCuts 不拦此引擎路径。未采用 ForceKeepState，因为那会
  改变所有非相机动画的恢复策略；本修复只保证旧 action 不误 Pop 新 Director。
  IDE 手测普通结束、主动 Stop、PauseAtEnd、外部同名替换；完整 stale-player
  restore 隔离需要后续明确中断/动画状态恢复契约，并补真实 Sequencer 集成 fixture。
- D08 另有既有失败边界：EnsureContext 成功后，dummy SpawnCamera 在构造回调前
  失败（例如 World 正在销毁），尚未取得 Director token，清理可能遗留空 Context。
  不能在返回失败后直接认领当前同名 Director，否则又会误删回调创建的替代者。
  涉及 PCM activation / ContextStack / Async action；本轮未更改该跨层 API。
  待补 `Manual.Cutscene.DummySpawnFailureDoesNotLeakContext`：IDE 注入 spawn 失败，
  检查 stack depth 与同名替代者保留。当前 fixture 无该失败注入点，未自动化覆盖。
- D09 仅断言顶层 pose/rotation 缓冲复用；旧权重委托按值返回、Pose 内嵌动态数据
  仍可分配。需 Insights 测量实际稳态，不宣称 Mixing 全路径零分配。
- D10 使用临时反射 POD 与计数/重写 collector，验证布局分流和嵌入引用提交；
  不等价于 native UHT POD fixture 的真实 GC/销毁压力测试。unsafe 原生字节入口
  回归、FGuid 正控已写入；旧不安全字节 snapshot 不自动迁移，调用者改用 SetStruct。
- 新问题预防：跨回调的数组引用须统一保护所有变更入口；初始化与持续输入分开；
  身份与名称分开；POD 生命周期安全与 GC 引用安全分别审查。

### 2026-12-05 — CR-D-Build01：新增 ReviewSafety 测试的两处编译错误

- 症状 / 复现：用户在 UE5.6 IDE 编译包含新增测试的 Editor target；
  `ComposableCameraReviewSafetyTests.cpp:101` 的 StructFlags `|=` 失败，输出大量
  无关枚举候选重载；`:175` 的 ActivateNewCamera 报 C2668 重载歧义。
- 根因：测试错误假定所有 UE flag 枚举均提供复合位运算；EStructFlags 实际是
  普通枚举。另一个调用向 TransitionDataAsset* / TransitionBase* 两个同形重载
  传裸 nullptr，无法唯一选择。两处均由本次新增测试引入，不是引擎头文件错误。
- 修复 / 文件：`Source/ComposableCameraSystem/Private/Tests/ComposableCameraReviewSafetyTests.cpp`
  用 `static_cast<EStructFlags>(原 flags | STRUCT_IsPlainOldData)` 保留原位并赋值；
  Cutscene fixture 明确传 `UComposableCameraTransitionDataAsset*` 空指针。
  同步 `Docs/TechDoc.md` 的原生测试类型约束。
- 历史 / 影响面：回查 CR-D05/D08/D10、既有激活/GC 修复与全部新增测试调用；
  Lifecycle 测试已使用具名指针类型，无同类修改需要。未修改生产 API、GC 分类、
  Context 身份逻辑、引擎文件或其他 UE 副本。
- 回归：沿用 `System.Engine.ComposableCameraSystem.ReviewSafety.PodReferenceStorage`
  和 `System.Engine.ComposableCameraSystem.ReviewSafety.CutsceneContextOwnership`。
  它们的编译本身覆盖这两项错误；不新增重复测试。IDE 编译成功后运行这两项，
  再运行整组 ReviewSafety。
- 验证 / 阻碍：已核对本机 UE5.6 Class.h 的类型、Class.cpp 的枚举赋值模式与 PCM
  两个重载声明。按项目规则未运行命令行编译或 UE 自动化；等待用户 IDE 复编。
- 预防：按实际枚举声明选择位运算；空指针传入多指针重载时明确目标类型，
  不通过增补无关 include、强制 reinterpret_cast 或修改引擎规避编译错误。

## 2026-12-06 - Mesh Layer mixed erase batch indexes an absent preview plan

- Status: source fix and regression added; IDE compilation and editor execution pending.
- Symptom / evidence: the user's Rider screenshot stops on the CCSMeshEdit worker
  in `ResolveStrokeCoverage`, at `InputTiles[InputIndex]`, with access violation
  reading address `0x0`. `Inputs.Num == 2`, `InputTiles` and `LastTileUpdate` are
  empty, and `bPlannedFull == true`.
- Exact trigger / repro: begin with resolved coverage for two painted regions.
  Queue a regional erase leaving one region, then erase the remaining region
  before the coverage worker starts its next batch. Both immutable inputs enter
  one prepared-preview job; the first has valid document bounds, the second empty
  document bounds. Ordinary editing can reach this when erase work accumulates.
- Why / root cause: planning examines the whole batch and skips regional Tile
  arrays if any input requires full publication. Publication instead consulted
  `Result.bFull`, initially false and accumulated only from already replayed inputs.
  The first regional input therefore indexed a plan never allocated. Queue's
  per-input full flag can remain false on the final erase because it reflects the
  previous valid bounds; invalid current bounds still require a full publication.
- History / blast radius: reviewed the 2026-10-07 fused/realtime preview changes,
  later bounded ErasePreviewBatch coverage and source snapshot rules. Audited
  Queue, Advance, TakePrepared, normal/opening coverage consumers and
  QueuePreparedRegion. Existing FusedStrokePreview drained painting before its
  empty erase, so it did not cover the mixed batch. Runtime effects/queries,
  authoritative source, Undo transactions and persistence are not modified.
- Fix: initialize `Result.bFull` from `bPlannedFull` before replay. Every source
  operation still resolves in FIFO order. Full batches wait until their final
  input and publish one complete cache, including an empty replacement that
  clears old preview tiles. Fully regional batches retain their existing plan.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerStrokeCoverage.cpp`,
  `Tests/ComposableCameraMeshLayerVisualizationTests.cpp`, `Docs/EditorDesignDoc.md`,
  `Docs/TechDoc.md`, and this log.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.EmptyEraseBatch`.
  Exercises multiple queued operations before worker dispatch; checks complete
  coverage and empty replacement through the actual preview consumer. Existing
  ErasePreviewBatch retains the normal regional/full batch controls. The crash
  path is established by the screenshot and source inspection;
  the new automation has not been run in this session.
- Verification / blocker: AGENTS.md requires compilation in Rider/Visual Studio
  and no shell-launched editor/automation. Compile the UE5.6 editor target there,
  then run EmptyEraseBatch, FusedStrokePreview and ErasePreviewBatch. Manually erase
  all painted coverage while work is queued, redraw, and check Undo/Redo plus
  Save/reopen. No reflected/header/module changes are part of this fix.
- Avoid next time: a whole-batch plan and its consumer must share the same
  publication decision from the first input. Test valid-to-empty transitions
  within a batch, not only operations separated by a completed worker.
- Possible conflicts: opening-region feedback shares this resolver and must also
  clear obsolete display when the document becomes empty. A full result may defer
  intermediate display until this bounded batch finishes; source replay and
  cancellation remain unchanged. Do not replace the fix with an index guard that
  silently drops required display updates.

## 2026-12-06 - Select Shape drag initially appears to return on release

- Status at initial investigation: user-reported, root cause unconfirmed; added
  input-path regression. Follow-up below records the user's correction to severe
  latency, confirmed performance defects and source fixes awaiting IDE validation.
- Symptom / exact reported trigger: in Select mode, drag an existing rectangle.
  Its yellow outline follows the drag, then returns to its original position on
  release; the filled region does not move. Other Shape types may share the path.
- Why / root cause: pending reproduction. Release re-traces the floor, recomputes
  the preview and queues replacement only with a valid hit. The worker also
  requires a matching world, compatible projected floor and an idle editor
  transaction. Static inspection has not established which gate rejects or
  blocks the user's edit. Do not attribute the symptom to cursor restoration:
  UE5.6 SceneViewport updates its cached release position before InputKey.
- History / blast radius: reviewed the 2026-10-04 retained Shape identity fix,
  2026-10-07 realtime/live preview and pending replacement cancellation entries.
  Audited InputKey, CapturedMouseMove, UpdateEditPreview, ResetInteraction,
  QueueShapeCreation, AdvanceShapeCreation, ApplyCreatedShape and preview
  restoration. ResetInteraction does not cancel an already queued replacement;
  source/control data are copied into workers. Invalid projection intentionally
  preserves existing source. Existing tests bypassed release or tested only
  cancellation, so they did not verify a complete Select move.
- Touched files: `Source/ComposableCameraSystemEditor/Private/Tests/ComposableCameraMeshLayerShapeTests.cpp`
  `Docs/TechDoc.md` and this log. The earlier empty-erase batch crash fix remains separate.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase`.
  Extended with an isolated collision floor and native editor viewport cursor
  deprojection: Select press -> captured move -> release -> asynchronous commit.
  Checks stable GUID, one Shape record, moved controls, new/old source coverage,
  actual preview component coverage and dirty state. This is a diagnostic
  regression for the intended behavior, not evidence the user's failure is fixed.
  It calls the mode's input handlers directly with native deprojection/collision;
  it does not simulate Slate capture or tick live projection during the drag.
- Test review correction: constructing FEditorViewportClient with a stack-only
  FEditorModeTools would assert in UE5.6's constructor at AsShared. The new fixture
  now retains its owner with MakeShared and checks transaction/Slate prerequisites;
  the same regression exercises construction. Keep editor-client ownership
  contracts in test fixtures as well as production integrations.
- Verification / concrete blocker at initial investigation: no running Unreal Editor was available for
  observing the reported release state; project instructions prohibit shell
  compilation/editor tests. Compile/run the regression in Rider/Visual Studio.
  On the original Level, capture the tool's State and any Shape feedback after
  release; distinguish no queued replacement, failed projection and a pending
  task. If needed, inspect bHasHoverHit, PendingShapes and IsTransactionActive
  at release/AdvanceShapeCreation. Compilation and execution remain pending.
- Initial fix decision: pending the above evidence; preserve the existing invalid-floor contract
  instead of silently committing the last hovered position or widening traces.
- Avoid next time: test the public viewport event sequence and final visible
  geometry together; direct preview/commit helper calls cannot validate release.
- Possible conflicts: selection, collision channels, projection distance, live
  display restoration and transaction ownership share this interaction. Tests
  use a transient world and clear the viewport client's Viewport before client
  destruction; production settings, assets and user Level data are unchanged.

## 2026-12-06 - Mesh Select replacement latency and missing preview checkpoint

- Status: source fixes and focused regression assertions added; IDE compile,
  automation execution and before/after timing remain pending.
- Symptom / exact triggers: the user clarified that Select-dragging an existing
  rectangle eventually moves it, with severe delay. Three source defects amplify
  work: (1) move a small Shape far across an otherwise sparse document; (2) finish
  a small Shape publication in its commit call, then start another edit; (3) simply
  press/release Select on an existing Shape without changing any value.
- Why / root causes: (1) final coverage and preview preparation used one union
  rectangle spanning old/new positions, visiting unrelated empty cells/tiles;
  coverage ran without cancellation checks once started. (2) ApplyCreatedShape
  left PreviewRevision stale when upload finished immediately, so no later upload
  Tick corrected it; RememberPreview rejected the current revision and subsequent
  live editing fell back to full source preparation. (3) QueueShapeCreation treated
  unchanged Shape records as replacements, needlessly projecting and rewriting
  source/revision/Undo.
- History / blast radius: reviewed retained Shape identity, realtime sparse live
  preview, pending replacement cancellation and revision-history entries. Audited
  QueueShapeCreation, AdvanceShapeCreation, ApplyCreatedShape, visualization Begin,
  prepared regional publication, RememberPreview and all queue callers. Existing
  live-preview footprint separation did not cover final Shape commit. No runtime
  query, serialized layout, reflection, floor projection or grid-growth policy changes.
- Fix: build the completed source index once on the worker; resolve old then new
  footprint on a stable grid, using complete final source for overlap/Layer priority.
  Prepare only deduplicated endpoint tiles. Missing cache, empty source and grid
  growth retain full replacement. Coverage advances in 256-operation batches with
  cancellation checks. Install the returned index with source/cache. Advance
  PreviewRevision on accepted prepared publication; checkpoint capture remains
  guarded by pending publication and active transactions. Compare the entire
  retained Shape struct before queue mutation; unchanged input preserves an
  earlier accepted replacement and creates no new work.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerEdMode.cpp`,
  `Tests/ComposableCameraMeshLayerRealtimeTests.cpp`,
  `Tests/ComposableCameraMeshLayerShapeTests.cpp`, `Docs/EditorDesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`, and this log.
- Regression-test names: `ComposableCameraSystem.Editor.MeshCamera.RealtimeEditing`
  checks distant old/new coverage, unchanged middle component/buffers/revision,
  full-reference coverage equivalence, returned index and a current checkpoint
  without manually patching PreviewRevision. `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase`
  checks no-op native Select press/release, changed native drag commit, and exact
  identity/count of pending work preserved by an unchanged request. Tests added,
  not executed; no artificial wall-clock threshold or measured speedup claim.
- Verification / blocker: existing DebugGame editor was opened by the user. A
  short drag on the selected rectangle committed during the observed interaction;
  one Undo restored it. This baseline does not reproduce every severe-delay case
  and does not validate new source. AGENTS.md requires user IDE compilation and
  editor-side automation. After compilation, run the named tests; compare long
  Select moves, rapid repeated edits, Undo/Redo and Save/reopen on the original Level.
- Avoid next time: use sparse footprints for final commits as well as temporary
  display; assign publication identity on every accepted path, including immediate
  completion; test unchanged input through actual mode handlers. Cancellation checks
  belong inside long work as well as before dispatch.
- Possible conflicts / limits: process old bounds first because Begin installs
  final LocalBounds; reversed order can omit old cells beyond the final extent.
  Full source/cache copies, index construction, removal/erasure and individual
  projection/upload operations still cost time. This patch does not guarantee a
  frame-time bound or prove all reported latency eliminated.

## 2026-12-06 - Fully erased retained Shape leaves an unpickable outline

- Status: independently confirmed source defect; fix and regression added,
  IDE compile/execution pending. The user's reported blue frame was produced by
  Select -> Delete, so this Erase defect is not asserted as that report's root cause.
- Symptom / exact repro: create a rectangle, use Erase to remove all owned surface
  triangles, finish the stroke (or rebuild/reload the overlay cache). A blue outline
  remains, but Select cannot hit it. Partial Erase should retain an editable outline.
- Why / root cause: Erase intentionally retains Shape controls/identity/masks.
  RebuildShapeOverlays drew every retained Shape record, whereas FindShapeOnRay
  requires remaining owned triangles. FinishStroke also did not refresh that cache.
- History / blast radius: reviewed exact Shape erasure, retained masks, nearest
  triangle picking, source identity and transaction restoration. Audited overlay
  rebuild callers, FinishStroke, DeleteSelectedShape and PostUndo. Explicit Delete
  removes both metadata and geometry and already rebuilds overlays; it is separate.
- Fix: gather active-Layer Shape GUIDs with valid indexed owned triangles once
  during overlay rebuild; omit empty records from display. Rebuild after a changed
  stroke completes. Retain source metadata/masks for exact Undo; no per-stamp scan
  or ordinary Render allocation is introduced.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerEdMode.cpp`,
  `Tests/ComposableCameraMeshLayerShapeTests.cpp`, `Docs/EditorDesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`, and this log.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase`.
  Partial cut retains outline; full cut removes outline at FinishStroke and after
  rebuild while preserving Shape identity and both masks; actual Undo restores
  partial geometry, outline and picking while the erased hole stays unpickable.
- Verification / blocker: static review and diff checks only. Compile in Rider/VS,
  run the test in editor, and exercise Erase-all -> Undo/Redo -> Save/reopen.
- Avoid next time: derive selectable-object overlays from the same surviving
  geometry contract as picking, and refresh caches at completed mutation boundaries.
- Possible conflicts: partially erased Shapes remain editable; legacy triangle-only
  source gains no invented Shapes; controls/masks stay serialized unchanged. Hidden
  empty Shape records are preserved, not destructively removed as cache cleanup.

## 2026-12-06 - Select Delete reportedly leaves a blue frame (open reproduction)

- Status: user explicitly confirmed Select -> Delete key/button. Exact residual
  frame cause remains unconfirmed; do not close this report based on the Erase fix.
- Symptom / repro: select an existing rectangle and press Delete or its Delete
  button; user reports a blue outline left behind which cannot be selected.
- Evidence / root cause: inspected DeleteSelectedShape; it cancels pending work
  for that GUID, removes owned geometry and its retained record, updates revision,
  clears selection and rebuilds overlays. In the existing running editor, deleting
  the selected small right-hand rectangle removed its fill and outline. One Undo
  restored the rectangle and, after asynchronous publication, its fill. Other
  pre-existing outlines stayed visible. No Save was performed. This attempt did
  not reproduce the reported residual frame; it does not establish their identity.
- History / blast radius: reviewed Erase retained-record discrepancy above and
  asynchronous replacement/rebase behavior. A separate pending-task metadata
  revision defect is documented below; it can restore deleted source but is not
  evidence that the user's unpickable frame followed that multi-action sequence.
- Touched files / fix: no speculative Delete-only change. Existing ShapeEditingAndErase
  deletion, queued replacement cancellation and Undo tests remain; related source
  fixes are recorded in their own entries.
- Regression-test name / concrete blocker: existing
  `ComposableCameraSystem.Editor.MeshCamera.ShapeEditingAndErase` covers normal
  deletion. A failing regression for this exact residual frame needs the affected
  Shape identity/source/overlay state or a repeatable gesture sequence. After IDE
  compilation, repeat Select Delete on the originally affected rectangle; if a
  frame survives, inspect ShapeOverlays, WorkingData.Shapes, TriangleShapeIds,
  PendingShapes and the active Layer without saving away the state.
- Avoid next time / possible conflicts: distinguish retained empty records,
  overlapping Shapes, stale drawing caches and asynchronous source resurrection
  before altering Delete semantics. Do not clear all outlines or unrelated Shapes
  to hide a residual-frame symptom.

## 2026-12-06 - Layer metadata retag can revive another deleted Shape

- Status: confirmed control-flow defect; minimal source fix and deterministic
  regression added. IDE compilation and automation execution pending. This requires
  intervening metadata editing and is not asserted as the user's blue-frame repro.
- Symptom / exact repro: start replacing Shape A and let its worker capture source
  revision r1 containing A and B. Before A installs, Select-delete B (r2). Then
  change Layer name/profile/color (r3), and let A's pending result complete. The
  old complete source snapshot may restore B along with A's replacement.
- Why / root cause: ApplySelectedLayer unconditionally assigned r3 to every pending
  task's BaseRevision, including tasks already stale at r2. AdvanceShapeCreation
  then saw equality with DocumentRevision and skipped its required source rebase.
  Canceling only B's own queued replacements cannot prevent A's old snapshot
  containing B from reinstalling it.
- History / blast radius: reviewed 2026-10-07 metadata-only updates, pending Shape
  deletion cancellation and checkpoint provenance. Audited metadata dispatch,
  DeleteSelectedShape, all task BaseRevision writes and AdvanceShapeCreation's
  accept/rebase path. Delete already cancels DocumentBuild; no additional change
  to that separate pipeline is required. Channel still cancels pending Shapes;
  enabled-state and Layer structural changes retain their existing invalidation.
- Fix: capture the immediately previous document revision before metadata mutation.
  Retag only tasks matching that revision. Older tasks remain stale and rebuild
  coverage from current source with their retained projected geometry. Metadata-only
  changes on a genuinely current snapshot still avoid unnecessary reprojection/rebase.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerEdMode.cpp`,
  `Tests/ComposableCameraMeshLayerRealtimeTests.cpp`, `Docs/EditorDesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`, and this log.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.RealtimeEditing`.
  A WITH_DEV_AUTOMATION_TESTS read-only helper observes a ready worker future and
  its captured revision; merely queueing a projection would miss this race. The
  test holds installation, deletes B, changes Layer color, then completes A and
  checks source identity, picking and actual preview area. A no-deletion control
  checks legitimate metadata retag and retention of B. No task snapshot is forged.
- Verification / blocker: independent static review and diff checks; project rules
  require user compilation in Rider/VS and automation inside the editor. Run the
  named test, then manually repeat pending A -> Delete B -> Layer color -> finish
  A -> Undo/Redo. The newly added regression has not been executed in this session.
- Avoid next time: revision aliasing must preserve whether work was already stale;
  metadata may alias the current source version, never repair old source provenance.
- Possible conflicts: adds no serialized fields or public/header API; source and
  coverage still install atomically in the existing Shape transaction. Rebase may
  cost an extra worker pass when source actually changed; accepting stale source
  to avoid that work would discard user edits.

## 2026-12-06 - Shape rebase overtakes pending deletion coverage

- Status: confirmed adjacent control-flow defect during review; source ordering
  fix and focused regression added, IDE compilation/execution pending. No claim
  that this was observed in the user's particular residual-frame interaction.
- Symptom / exact repro: let replacement A's worker finish against source/cache r1.
  Delete another Shape B, advancing source to r2 and queuing regional coverage.
  Before that coverage is consumed, advance A again. Its revision rebase can use
  source r2 with the retained r1 EditingCheckpoint. Later deletion coverage may
  overwrite A's newly installed Visualization (or full fill when publication is full).
- Why / root cause: Tick advances coverage with a frame budget, then advances
  Shapes even if coverage remains pending. Source revision checks do not encode
  derived-cache readiness. The old checkpoint is retired only on coverage completion,
  and ApplyCreatedShape did not supersede that separate pending coverage pipeline.
  Therefore source could be correct while coverage/display were based on older edits.
- History / blast radius: reviewed fused stroke coverage/source separation,
  asynchronous source completion, checkpoint provenance and the metadata-retag
  defect above. Audited Tick, AdvancePainting, AdvanceStrokeCoverage,
  AdvanceShapeCreation, ApplyCreatedShape and QueuePreparedRegion. The retag-only
  regression drained deletion coverage first and did not previously test this order.
- Fix: after validating the Shape task's World/Layer, return from its advance while
  StrokeCoverage has pending work. Normal Tick continues advancing coverage first.
  Once all results/publications are consumed, its checkpoint has been retired and
  Shape rebase sees current coverage. No blocking flush/cancel or lost source input.
  GPU publication may remain queued because newer prepared tiles replace waiting
  same-tile work and mark older in-flight results for those tiles superseded.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerEdMode.cpp`,
  `Tests/ComposableCameraMeshLayerRealtimeTests.cpp`, `Docs/EditorDesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`, and this log.
- Regression-test name: `ComposableCameraSystem.Editor.MeshCamera.RealtimeEditing`.
  Observe a genuinely ready pre-deletion worker while holding installation; delete
  B without draining coverage; call Shape advance and assert its same ready snapshot
  remains at the old revision. Then complete coverage and the Shape task, checking
  final source/picking/actual fill. Readiness is essential: a still-running future
  would also make the old implementation return and conceal the defect.
- Verification / blocker: static review only; compile in Rider/VS, run the named
  automation in editor, and test rapid Shape replacement -> Delete another Shape
  with coverage pending. Include Undo/Redo and repeated selection changes. No new
  behavior has been executed against the user's open editor binary.
- Avoid next time: serialize dependent cache writers at consumption boundaries;
  validate both source revision and availability of its derived base. Concurrency
  tests must choose the ready-but-unconsumed ordering rather than rely on timing.
- Possible conflicts: pending Shape projection/rebase waits for prior committed
  coverage, which can add latency when that dependency is expensive. Tick continues
  servicing it before Shapes, so the wait is nonblocking and creates no circular
  dependency. Existing cancel/World validation remains before the new gate.

## 2026-12-06 - Painted stair edges lose coverage and repeatedly exit/re-enter a Profile

- Status: confirmed authoring defect; source fix and focused regressions added.
  IDE compilation, automation and original-Level verification pending. The actual
  caller was inspected, but runtime frames at the user's failure point were not
  captured; the separate CurrentFloor caveat below remains relevant.
- Symptom / reported trigger: Brush over stairs, then walk across them. The user
  confirms the same Profile repeatedly enters/exits. UI inspection of
  `Content/Blueprints/CBP_SandboxCharacter.uasset` shows CurrentFloor -> Break Find
  Floor Result.HitResult -> Update Mesh Layers, with SurfaceTolerance 5.0. Blueprint
  connections and Level data were not changed. Computer Use was stopped on the
  user's physical Escape; no further UI testing was performed.
- Exact geometry repro: triangular outline (0,0), (100,0), (0,100), spacing 1000,
  every projection successful, height 0 for X < 45.3 and 20 otherwise. The old
  longest-edge/seven-sample algorithm retains 105 leaves and skips 71: projected
  area 4913.330078125 instead of 5000. At Y=25, X=44.5/45.2 lie in missing coverage.
  Those numbers come from an independent arithmetic mirror, not an executed UE test.
- Why / root cause: a height jump never meets the 1 cm interpolation-error target.
  Once the longest edge reaches 2.5 cm (or the depth limit), the all-supported leaf
  was discarded in full. The resulting tread-edge gaps survive Save/Bake because
  storage preserves source triangles. A strict ImpactPoint XY query misses them;
  Update exits on a miss and re-enters when the next query hits. Continuous
  StorageActor + LayerId membership already preserves its Profile instance.
- Additional confirmed feedback defect: both Brush paths accepted PartialSurface
  but cleared ShapeFeedback, hiding partial projection. This was not evidence that
  the stamp's complete footprint had been painted.
- History / blast radius: reviewed the 2026-10-07 uneven-surface/shared-edge fix,
  same-height Layer clipping, ground-hit API, true-gap exclusion, bounded strokes,
  projection budgets and storage-local transforms. Audited all FProjectedShapeBuild,
  BuildProjectedShape, main/legacy Brush, final/live Shape projection and storage
  bake consumers. Runtime Profile dispatch/query semantics remain unchanged.
- Fix: preserve existing position-only projection entry points and add a normal-aware
  path used by Brush and Shape projections. At a fully supported terminal leaf,
  require two verified support planes and one consistent boundary. Cache and resume
  edge bisection plus side probes, then triangulate each side against its own plane.
  The shared footprint edge has distinct upper/lower heights; no ramp bridges them.
  Missing/third/ambiguous support remains partial. Recheck shared cached boundaries
  before final emission so later opposite-face samples cannot contaminate old leaves.
  Keep query/time/work/output caps and atomic failure. Retain partial Brush feedback.
- Review corrections: thin polygons need perpendicular near-seam probe insets;
  a fixed travel distance toward the center can leave the probe on the wrong side.
  Resumed/requeued leaves reset the shared-boundary recheck cursor so an intervening
  time yield cannot skip older accepted leaves. The independent arithmetic mirror
  now reports area 5000, no skipped leaves and all 24 probes covered for horizontal,
  inclined/oblique and 0.25-tolerance fixtures. An observed 0.02-wide real gap remains
  unpainted. These are model results, not UE automation results.
- Touched files: editor `MeshCamera/ComposableCameraMeshLayerShapes.cpp/.h`,
  `MeshCamera/ComposableCameraMeshLayerEdMode.cpp`,
  `Tests/ComposableCameraMeshLayerShapeTests.cpp`,
  `Tests/ComposableCameraMeshLayerTraceChannelTests.cpp`, `Docs/DesignDoc.md`,
  `Docs/EditorDesignDoc.md`, `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md`,
  and this log. Earlier uncommitted Mesh fixes are retained separately.
- Regression-test names:
  `ComposableCameraSystem.Editor.MeshCamera.ShapeStepDiscontinuity` checks planar
  and inclined treads, oblique boundaries, complete area, no sloping bridge,
  strict saved-data/BVH probes at both sides, one-query versus unlimited output,
  sample reuse, early/late triangle-cap atomic failure and wide/narrow true gaps.
  `ComposableCameraSystem.Editor.MeshCamera.UnevenBrushProjection` adds physical
  stair collision to the main queued Brush path, one-query advancement, saved
  source and strict runtime Query/Update. Up/down edge probes must retain the same
  Action instance; invalid ground still exits. A radius-30 stamp at X=140 crosses
  the physical tread's X=150 outer edge and checks retained geometry plus partial
  feedback in both queued and synchronous Brush paths. The test does not synthesize a
  CharacterMovement walk or claim CurrentFloor fallback is corrected.
- Verification / blocker: source/consumer review and diff checks. No shell build,
  UE test launch or IDE compile was performed. Compile UE5_6Editor in Rider/VS,
  restart because the native builder header/layout changed, then run the named
  tests plus ShapeCurvatureAndSeams, ShapeProjectionBudget and LayerTraceChannel.
  Repaint the affected stair coverage and Save before PIE: old triangle-only
  strokes contain no missing geometry to reconstruct automatically. Compare
  continuous up/down walking and leaving/jumping off the painted region.
- Avoid next time: distinguish a supported discontinuity from missing collision.
  Curved-surface tests alone do not cover steps. Test saved-query membership and
  effect identity across boundaries, not only visible fill or total triangle count.
- Possible conflicts / limits: additional editor samples/triangles cost work but
  remain budgeted; no serialized/runtime fields, Layer identity, tolerance or
  Profile timing changes. General curved/multi-face discontinuities and features
  below sampling resolution can still be partial. Do not widen the runtime band
  or retain stale membership to conceal absent source coverage.

## 2026-12-06 - CurrentFloor integration example overstates stair-contact accuracy

- Status: documentation corrected from local UE5.6 source and actual Blueprint
  inspection. Possible contributor to the reported stair symptom, not proven for
  the user's failing frame; no speculative query-side trace or timing change.
- Symptom / exact trigger: CharacterMovement accepts its line fallback at a stair
  edge and the caller passes CurrentFloor.HitResult directly to strict painted-ground
  matching. IsWalkableFloor can be true while ImpactPoint remains the preceding
  capsule sweep's edge/riser contact rather than the accepted line's tread point.
- Root cause / evidence: UE5.6 `Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp`,
  FFindFloorResult::SetFromLineTrace, explicitly restores OldHit.ImpactPoint and
  Location after assigning the line result, while keeping the line normal/component.
  The prior docs suggested IsWalkableFloor alone was enough to reuse the result.
  Brush uses complex collision; movement's collision policy may also differ.
- History / blast radius: reviewed GroundHitQuery/GroundHitGeometry and the
  caller-driven membership contract. Query must still inspect the supplied point
  without hidden Pawn sampling, another-storey search or a grace-period fallback.
- Fix / files: clarify contact-validation limits in `Docs/DesignDoc.md`,
  `Docs/TechDoc.md`, `Docs/ExecutionFlowExamples.md` and this log. No engine file,
  runtime API or user Blueprint connection is modified.
- Regression / concrete blocker: existing GroundHitQuery covers ordinary capsule
  sweep contact versus center; it does not drive CharacterMovement's physical
  stair fallback. The new UnevenBrushProjection regression supplies actual direct
  scene hits to isolate painted-source correctness. Original-scene verification
  must inspect CurrentFloor.bLineTrace, ImpactPoint, query outcome and saved-height
  delta at an actual enter/exit edge after the authoring fix is rebuilt/repainted.
  Without that failing-frame evidence, replacing caller hit policy would be speculative.
- Prevention / possible conflicts: distinguish a walkable movement result from
  an exact surface sample. Keep the scene/collision policy explicit in the caller;
  raising height tolerance does not fix XY holes and may merge close storeys.

## 2026-12-06 - Stair repair drops supported leaves when a boundary meets subdivision vertices

- Status: confirmed omission in the preceding stair repair. The user reports the
  same Profile still entering/exiting. Rider showed a successful 12:24:19 build;
  the editor DLL is newer than that repair and the 12:25 editor session saved the
  Level at 12:34 before logging repeated Downstair context pop/push pairs, sometimes
  one frame apart. No failing-frame GroundHit was captured, so this geometry defect
  is not yet established as the only cause in the user's Level.
- Exact repro: keep the ShapeStepDiscontinuity triangle (0,0), (100,0), (0,100),
  spacing 1000 and heights 0/20, but move the boundary from X=45.3 to X=50. With
  every projection successful, the preceding repair returns PartialSurface and
  retains area 4920.654296875 / 5000; 65 terminal leaves are discarded. At Y=25,
  X=49.2 and X=49.9 are real supported lower-tread points with no saved coverage.
  A 12-sided radius-30 Brush outline, spacing 15 and height 20*floor(X/30), also
  loses coverage within the normal 4096-triangle cap. These are independent
  arithmetic-mirror results, not executed Unreal automation results.
- Why / root cause: when a discontinuity only touches a leaf corner or edge, one
  inferred support polygon has zero or near-zero area. The short-cut / thin-side
  safety checks reject the entire leaf, including its well-supported large side.
  The earlier tests placed the seam away from dyadic subdivision vertices and
  therefore did not exercise this degeneracy.
- History / blast radius: reviewed the previous stair fix, narrow missing-surface
  exclusion, shared-sample rechecks, projection budgets and density caps. Brush,
  final/live Shape and synchronous projection use this same builder. Saved runtime
  data copies source triangles, so fixing preview or Profile dispatch cannot restore
  omitted source. Continuous Brush append and Save do not trim successful stamps.
- Fix: snap a converged boundary bracket to its original corner only within the
  boundary error band, deduplicate polygon points and represent zero-area sides as
  point/edge contacts. Validate the nonzero side before emission; all samples of
  the degenerate support, including later shared-cache samples, must lie within
  its contact band. Nonzero thin sides use an inset bounded by their interior
  width and still require real support probes. Missing/third support remains
  rejected; triangle caps, runtime membership and height tolerance are unchanged.
- Touched files: editor MeshCamera/ComposableCameraMeshLayerShapes.cpp/.h,
  Tests/ComposableCameraMeshLayerShapeTests.cpp, Docs/EditorDesignDoc.md,
  Docs/TechDoc.md, Docs/ExecutionFlowExamples.md and this log.
- Regression names: ComposableCameraSystem.Editor.MeshCamera.ShapeStepDiscontinuity
  (X=50 at tolerances 1 and 0.25, near-aligned X=49.999/50.001, X+Y=50,
  and an aligned true gap, alongside existing oblique/gap/cap fixtures) and
  ComposableCameraSystem.Editor.MeshCamera.ShapeAlignedBrushSteps (actual 12-sided
  Brush footprint, strict saved-height probes, per-triangle tread support,
  one-query resumption/sample reuse/output equivalence, unchanged 4096 cap).
- Verification / blocker: independent source review and diff checks passed. The
  updated arithmetic mirror reports area 5000 and all 24 probes covered for X=50
  at both tolerances, near-aligned seams and X+Y=50; the radius-30 Brush reports
  area 2700 / 466 triangles and all 24 probes covered. The radius-90 original
  positive control remains complete; aligned/offset true gaps remain unpainted.
  These are model checks, not UE automation passes. No UE build/test launch from
  the shell. The new changes
  require a further IDE compile and editor restart, followed by the named tests and
  UnevenBrushProjection. Repaint and Save the affected coverage before walking it;
  prior triangle-only source cannot reconstruct omitted leaves on load.
- Avoid next time: geometry regressions must include seams through vertices and
  shared edges, as well as offset seams; test realistic Brush outlines within
  production limits. A tiny inferred side must not invalidate all supported area.
- Possible conflicts / limits: finite sampling, true missing floors and existing
  stamp-density limits still apply. A separate radius-150 / 30-wide-tread mirror
  exceeds the 4096-triangle work/output limits in both old and new algorithms;
  that is not proof of a new regression or of the user's stamp settings. CurrentFloor
  mixed sweep/line contact remains an independent candidate requiring a failing
  frame. DebugNextQuery's wide native probe chooses the highest hit along its ray,
  despite the NearestEnabledSourceZ label; a different storey's delta must not be
  mistaken for proof that the supplied GroundHit is wrong.
