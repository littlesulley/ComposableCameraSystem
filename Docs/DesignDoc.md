# ComposableCameraSystem Design

Updated: 2026-12-07

This document describes the current runtime architecture of the UE 5.6
ComposableCameraSystem plugin. It is intentionally compact. Implementation
details live in `TechDoc.md`. Editor details live in `EditorDesignDoc.md`.
Shot authoring details live in `ShotBasedKeyframing.md`.

## 1. Design Goals

- Compose camera behavior from small nodes, not subclasses.
- Keep mode switching separate from per-camera blending.
- Keep Evaluation Tree transitions pose-only. A camera transition blends two
  poses. Modifier value transitions are a separate scalar-timing system owned
  by one camera instance; they never enter the Evaluation Tree.
- Keep camera type data in assets. Graph assets compile into runtime data
  layouts and execution chains.
- Keep gameplay and Sequencer evaluation on compatible camera code paths.
- Keep hot paths allocation-free where practical.

## 2. Runtime Shape

```text
AComposableCameraPlayerCameraManager
  - UComposableCameraContextStack
      - UComposableCameraDirector per context
          - UComposableCameraEvaluationTree
          - UComposableCameraPatchManager
  - UComposableCameraModifierManager
  - camera actions
  - current / previous pose history
```

Three runtime modules exist:

- `ComposableCameraSystem`: runtime.
- `ComposableCameraSystemEditor`: editor and authoring tools.
- `ComposableCameraSystemUncookedOnly`: K2 nodes and editor-only Blueprint helpers
  that must exist in PIE but not shipping builds.

## 3. Per-Frame Runtime Flow

```text
PCM::UpdateCamera
  -> ContextStack::Evaluate
       -> active Director::Evaluate
            -> EvaluationTree::Evaluate
                 -> CameraBase::TickCamera on leaves
                     -> optional camera-owned Modifier value overlays
                 -> transition nodes blend source and target poses
                 -> finished transitions collapse
            -> PatchManager::Apply on tree output
       -> auto-pop active transient context if its camera finished
       -> prune finished transitions in all live Context roots without evaluating them
       -> prune retired Context observations
  -> release world effects on cameras no longer evaluated
  -> PCM modifiers
  -> FMinimalViewInfo projection
```

Only the top context is evaluated by the stack. Lower contexts can still tick
when the active tree contains a captured reference leaf that points at their
tree snapshot.

## 4. Context Stack

`UComposableCameraContextStack` is Tier 1: macro mode switching.

- Normal gameplay context names come from
  `UComposableCameraProjectSettings::ContextNames`.
- `EnsureContext` creates the context if missing.
- If the context already exists below the top, `EnsureContext` moves it to the
  top. Position matters.
- The top entry is active. Base context cannot be popped.
- Popping an inactive context removes its logical entry and releases its tree ownership.
- Popping the active context resumes the previous context in place.
- Transient contexts auto-pop when their running camera finishes.
- Evaluation may synchronously retire a source and invoke external OnDestroyed
  handlers. Pose write-back re-finds the original Director identity; auto-pop
  applies only if that Director is still top. A same-name replacement is a new
  entry. The already computed frame pose is returned without recursively
  evaluating a replacement context.
- Each Director has a unique UObject identity, even when a popped Context name is reused.
- Popped directors release their roots immediately. Captured subtrees retain camera
  ownership; pending entries only observe retired roots weakly until all paths release them.
- Non-top transient contexts can be implicitly demoted to pending destruction
  when an inter-context activation replaces them.
- Demotion snapshots the initial Director identities, then re-finds each entry
  before retirement. Candidates removed or moved to top by destruction callbacks
  are skipped; newly created Directors, including same-name replacements, belong
  to their own activation operation.
- `PushTemporaryContext` is the internal exception to configured names. It
  creates a collision-free caller-owned Context only above an existing base
  Context. Scoped systems must retain its returned name and pop it; they must
  never claim or pop a gameplay-owned Context with the same logical label.

Pop does not respawn the resumed camera. Its existing tree stays alive, so node
state such as damping, interpolation, and spline progress continues.

## 5. Director

`UComposableCameraDirector` owns one context.

It owns:

- `UComposableCameraEvaluationTree`.
- `UComposableCameraPatchManager`.
- `RunningCamera`.
- `LastEvaluatedPose`.
- `PreviousEvaluatedPose`.

Director evaluation order:

1. Save previous pose.
2. Evaluate the tree.
3. Apply camera patches on top of the tree pose.
4. Sync `RunningCamera` from the tree.

Patch overlays are therefore context-local and happen after all camera
transition blending inside that context.

Activation can retire an old camera synchronously. Tree activation publishes
its new target before releasing old ownership, allowing a nested callback's
activation to remain the latest state. Director mirrors the actual tree after
callbacks, and PCM mirrors the current Context Stack. A Director activation or
reactivation returns its newly created instance only if it remains that tree's
target; creation failure or supersession returns null. PCM activation continues
to return the actual active camera. A superseded request cannot publish its
initialization delegate or apply proxy setup to the callback's replacement camera.

## 6. Evaluation Tree

`UComposableCameraEvaluationTree` is Tier 2: per-context camera blending.

Tree node variants:

- Leaf: wraps one `UComposableCameraInstance` (lightweight `UObject` handle owning a `TSharedRef<FComposableCameraEvaluator>`).
- Reference leaf: wraps a captured `TSharedPtr` snapshot of another tree root.
- Inner transition: owns a transition plus left source and right target child.

Important rules:

- Right child is the target / dominant camera.
- Left child is source while a transition runs.
- Finished transitions collapse by releasing the left/source path and promoting
  the right/target subtree. Removing a path does not destroy a shared camera.
- Collapse traverses captured reference subtrees too. A completed transition
  reached through a snapshot must release its source even when its original
  Director is suspended or retired. Finished wrappers evaluate only their target.
- After active evaluation, the stack also normalizes suspended roots. This is
  structural cleanup only: unfinished transitions remain paused, and frozen
  reference poses are unchanged. No lower Director or Patch is evaluated.
- Each cleanup invocation memoizes shared-node replacements using weak pointers.
  Activation, root release or nested cleanup invalidates an interrupted pass,
  preventing its remaining writes from overwriting callback-created topology.
  Later passes finish partial cleanup, including nodes whose source was already
  released. No memoized result adds an owning path or extends camera lifetime.
- Reference leaves capture tree topology at creation time. They do not follow
  later root mutations.
- Reference leaves evaluate the captured subtree directly. They do not call back
  into `Director::Evaluate`.
- A captured DAG can reference the same camera UObject through more than one
  path. Leaf and wrapper memoization prevents duplicate per-frame node ticks.
- Evaluation retains the root and each selected child/snapshot edge locally
  across synchronous callbacks. Replacing an edge cannot free a node while it
  executes. The captured inputs finish the current frame and remain memoized
  even if a callback replaces an edge; that replacement is consumed next frame.
  Evaluation never writes old root/child ownership back into the current tree.

Inter-context blends use reference leaves so the source context can keep
animating through the blend without creating cycles.

GC collection visits each native DAG node once per tree collector invocation.
Its visited set is local to collection, independent of evaluation/prune serials;
shared paths retain every distinct UObject slot without exponential traversal.

Each camera instance (`UComposableCameraInstance`) has one shared evaluation lifetime token
(`FComposableCameraEvaluationCameraLifetime`). Every leaf, including a new leaf for Resume of
the same instance, acquires that token before the old path is released. The final leaf owner
synchronously retires the camera instance (`UComposableCameraInstance::Retire()` ->
`StopEvaluation` -> `TeardownNodes` -> `ClearActionBindings` -> `OnCameraRetired` ->
`MarkAsGarbage()`). The instance holds only a weak token; tree ARO walks retain the actual
`UObject` references. Canceled or overlapping blends therefore need no name-based or
single-transition cleanup callbacks.

All camera evaluation across the entire plugin — Tier 1/2 Gameplay main cameras
(`UComposableCameraInstance`), `UComposableCameraPatchManager`,
`UComposableCameraLevelSequenceComponent` main instance + Sequencer patch overlays,
`UComposableCameraMixingCameraNode` child cameras, and
`UComposableCameraPathGuidedTransition` spline evaluation — converges on a single non-Actor
kernel: `FComposableCameraEvaluator` (`Public/Core/ComposableCameraEvaluator.h`). Runtime never
calls `World->SpawnActor<AComposableCameraCameraBase>`; `AComposableCameraCameraBase` survives
solely as a non-spawned legacy CDO schema lowered via `BuildFromCameraClass`.
`FComposableCameraEvaluator` owns the compiled `RuntimeDataBlock`, node instances,
`FComposableCameraLensViewConfig`, `ModifierRuntimeState`, Action hooks, pose history, and fast
in-place `ResetState()` (reseeding `SeedStorage` via `Memcpy` and restoring node template
properties without `SpawnActor` or `DuplicateObject`). Every `UObject` owner of
`FComposableCameraEvaluator` walks `Evaluator->AddReferencedObjects(Collector)` in its
`UObject::AddReferencedObjects` override, and gameplay owners register weak evaluator handles
with `PCM::RegisterEvaluatorForEvaluation` so suspended contexts deterministically release
reversible world side effects (`StopEvaluation`).

## 7. Camera Type Assets

`UComposableCameraTypeAsset` is the source of runtime camera composition data.

Main persisted data:

- `NodeTemplates`.
- `NodePinOverrides`.
- `ComputeNodeTemplates`.
- `ComputeNodePinOverrides`.
- main-chain and compute-chain pin connections.
- main-chain and compute-chain execution order.
- full execution chains with set-variable entries.
- exposed parameters.
- internal variables.
- exposed variables.
- cooked `CompiledVariableReads` (lowered from editor-only `VariableNodes` at Build/Save time).
- camera gameplay-tag container.
- optional enter / exit transitions.
- default preserve-pose flag.
- editor-only `VariableNodes` and node positions (`WITH_EDITORONLY_DATA`).

Build / PostLoad compiles the asset into an immutable `FComposableCameraCompiledLayout`
(`Public/Core/ComposableCameraCompiledLayout.h`):

- `SeedStorageWithVariables` & `SeedStructSlotsWithVariables`: pre-parsed default
  overrides and variable initial values so camera activation is a single `Memcpy`
  plus caller-supplied parameter writes (zero activation-time string parsing).
- `PinCopyOps` & `OutputPinSlots`: pre-folded priority-resolved (`Wired/GetVar >
  Exposed > DefaultOverride`) byte-offset copy instructions per node, eliminating
  per-frame `GPinBindingCacheCS` locks and `TMap` lookups in `ResolveAllInputPins`
  and `SetOutputPinValue` (unwired/unexposed pins emit zero ops).
- `CameraExecSteps` & `ComputeExecSteps`: pre-resolved `SetVariable` slot-copy
  offsets and inline register-level `MathPayloads` for stateless Math nodes
  (falling back to UObject `TickNode` only when Modifiers, Node Actions, or PIE
  LiveEdit overrides touch that node).

`EditorGraph` is persisted editor-only (`#if WITH_EDITORONLY_DATA`, stripped on
cook) to retain `UEdGraphNode_Comment` boxes, `UComposableCameraRerouteGraphNode`
knots, and exact visual layout across save/load; runtime evaluation never reads
`EditorGraph`. Graph nodes keep `NodeTemplate` and `RuntimePinOverrides`
`Transient` and re-hydrate via stable persistent `TemplateGuid`s
(`NodeTemplateGuids` / `ComputeNodeTemplateGuids`), while legacy assets whose
serialized `EditorGraph` is null hydrate cleanly via `RebuildFromTypeAsset`.

`FComposableCameraExposedParameterValues` (used by `ParameterTableRow` and
`MeshProfile`) and `FComposableCameraInternalVariable` store typed values in UE
`FInstancedPropertyBag` (`PropertyBag` / `InitialValueBag`) so activation reads
typed memory directly without string parsing; legacy string fields (`Values` /
`InitialValueString`) remain as lossless read/PostLoad migration fallbacks.

Native asset validation (2026-11-20) uses the same const
`CollectBuildMessages` collector as the type editor's Build command. Build
publishes status/messages and advances `EvaluationRevision`; `IsDataValid`
only returns local diagnostics. Content Browser validation must not dirty the
asset, replace its stored Build result, or invalidate an active preview.

The validation surface covers CameraType/Patch, Shot, ShotTemplateLibrary,
MeshProfile, Action, Modifier, Transition and TransitionTable assets. It checks
authored structure and references, not whether a reusable Shot's Actor inputs
are currently bound in a level. Soft references use loaded objects or Asset
Registry metadata without synchronous asset loads. Pending discovery produces
a warning; a missing reference after discovery is an error. Referenced assets
are validated separately, avoiding recursive traversal through asset cycles.

Empty CameraTypes and Node Type Modifier entries with neither a node template
nor a legacy target class are authoring warnings. These configurations have no
camera-node effect and do not fail validation by themselves. Stale selected
override properties remain errors.

Shot mode validation follows the solver: AnchorAtScreen supports both
LookAtAnchor and NoOp aim. NoOp does not consume the aim anchor, but
FollowAimAnchor focus still does. Unknown modes and invalid consumed target
indices remain errors.

Type diagnostics include missing pin endpoints, exact storage-shape matching,
stale exposed parameters and directly reflected Object/Actor wire constraints.
Unrelated classes are errors; a general source feeding a narrower target is a
warning because the runtime class guard still decides whether each object fits.

## 8. Cameras and Nodes

Struct byte storage requires both valid POD lifetime semantics and absence of
reflected reference/container fields or custom reference collection. Other
structs use typed `FInstancedStruct` slots. Native generic byte setters reject
unsafe structs; callers must use `SetStruct` to preserve lifetime and GC tracing.

Editor pin bindings follow the current class and superclass field layouts.
Blueprint recompilation invalidates cached `FProperty` pointers even when the
`UClass` identity is unchanged. Rebuilt tables replace the cache entry; holding
a table owner does not make old reflected fields safe after compilation.

Mixing nodes own reusable pose/rotation buffers sized when child cameras are
built. Nested evaluation cannot reuse those buffers concurrently. The legacy
weight delegate returns an array by value and can still allocate in user code.

`FComposableCameraEvaluator` (wrapped by `UComposableCameraInstance` for Tier 1/2 Gameplay cameras, or held directly by Patch / Sequencer / Mixing / PathGuided owners) is the unified runtime evaluator.

It owns:

- camera nodes.
- compute nodes.
- full execution chains.
- runtime data block.
- source type asset.
- source parameter block.
- current and last frame pose.
- optional transient in-place Modifier runtime state.

Runtime node execution:

```text
input pose (136-byte FComposableCameraPose + optional pooled COW PostProcessPayload)
  -> pre-node actions (skipped when PreNodeTickActions is empty)
  -> optional cached Modifier property operation
  -> node tick (direct C++ vtable call to OnTickNode_Implementation; ProcessEvent only for Blueprint subclasses)
  -> post-node actions (skipped when PostNodeTickActions is empty)
  -> optional set-variable entries
  -> next node
  -> output pose
```

`FComposableCameraPose` carries transform, dual-mode FOV, physical lens/exposure
parameters, projection flags, and an optional pooled Copy-on-Write
`TSharedPtr<FPostProcessSettings>` (`PostProcessPayload`). Cameras without
`PostProcessNode` or `ViewTargetProxyNode` keep `PostProcessPayload == nullptr`,
shrinking `sizeof(FComposableCameraPose)` to ~136 bytes and making pose copies,
`BlendBy` post-process blending, and `PCM::PopulateCameraViewFromCameraPose`
post-process layering zero-cost. `TStructOpsTypeTraits<FComposableCameraPose>`
enables `WithAddStructReferencedObjects` so `UObject` references inside live
post-process payloads remain GC-visible; idle pool slots are scrubbed before GC.
Regular `TickCamera` clears stale pose post-process overrides at frame start,
whereas `TickWithInputPose` preserves upstream `PostProcessPayload` for Patch
evaluators via Copy-on-Write.

Per-evaluator `PreTickNodes` / `PostTickNodes` lists collect only nodes whose
`WantsPreTick()` / `WantsPostTick()` capability flags return true (currently
`CollisionPushNode` for `WantsPreTick`) and dispatch them directly via vtable.
Native C++ nodes and transitions cache
their class flags in `PostInitProperties` and invoke `*_Implementation` directly
through the C++ vtable, reserving `ProcessEvent` exclusively for Blueprint
overrides.

Compute nodes run in the camera BeginPlay path. They seed data before normal
per-frame camera nodes run.

Mixing keeps missing child slots aligned with their weights. Angle interpolation
skips zero contributions before dividing by accumulated weight; no contributing
rotations resolve to ZeroRotator. Valid positive-weight interpolation is unchanged.

The Math palette supplies per-frame Scalar arithmetic, Clamp, Remap Range,
Lerp, Sample Curve, Select, Float To Double and Double To Float nodes. They
derive from camera nodes, run on Start, publish `Result`, and preserve the
incoming pose. Wire their execution before consumers; a data wire alone does
not schedule an unconnected node. Select chooses data, not an execution branch.

Scalar operators use Float storage so results can drive FOV directly. Double
inputs/outputs require explicit conversion nodes: runtime wires alias storage
and cannot perform implicit numeric conversion. These nodes do not change the
BeginPlay compute chain or introduce a separate pure-node evaluation scheduler.

Built-in compute nodes cover activation-time helpers such as actor distance /
direction, actor-between world positions with height offsets, and initial
camera rotation setup.

Set Rotation nodes can resolve a base rotation from an actor forward vector,
an explicit vector, a literal rotator, or the direction from one resolved actor
to another, then apply a final rotation offset. That offset keeps yaw in world
space around Z, while pitch and roll apply in the resolved camera local space.

Node pin categories currently include:

- Bool, Int32, Float, Double.
- Vector2D, Vector3D, Vector4, Rotator, Transform.
- Actor, Object.
- Struct.
- Name.
- Enum.
- Delegate.

Struct pins use `FInstancedStruct` storage for non-POD structs. Enum pins use
canonical integer storage. Delegate pins live in the parameter block and bind by
reflection during activation.

Actor/Object values are owned by GC-visible canonical slots. Raw byte fields
are write-time snapshots only; reads, copies and parameter application use the
canonical references. Parameter values retain a serialized migration marker so
an explicit null cannot be replaced with an older compatibility-map reference.

Camera lifetime and contribution are separate. PCM registers cameras weakly at
initialization and, after the complete tree plus Patch pass, calls StopEvaluation
on cameras that no longer tick. Nodes release reversible world effects through
OnEvaluationStopped without losing their normal runtime state. EndPlay and
Destroyed also release effects and invoke `OnTeardown()` (outside garbage collection)
to destroy permanent node-owned helper actors; transitions likewise release helper
actors deterministically via `FComposableCameraEvaluationTransitionLifetime` ->
`OnTransitionRetired()`, never inside `UObject::BeginDestroy()`. Frozen sources release effects when no live path ticks them.
Runtime Patch evaluators explicitly join their owning PCM's weak evaluation
registry after construction, while retaining Initialize(nullptr) and remaining
outside PCM Action binding. Their world effects therefore stop when the Context
is suspended, without destroying the evaluator or resetting Patch state.

OcclusionFade maintains a shared owner list per primitive material slot. The
most recently acquired surviving owner supplies the override; final release
restores the original material. An external material write invalidates the old
owners before a later acquisition records a new baseline.

ViewTarget proxies refresh component-owned aspect ratio, post-process blend
weight and optional axis constraint each frame. Removing the axis override
restores the LocalPlayer policy. Dynamic FOV changes the lens angle to fit the
projected union of valid target bounds using this frame's pose; aim remains
the responsibility of upstream nodes.

## 9. Transitions

Transitions derive from `UComposableCameraTransitionBase`.

Transition selection order:

1. Caller override.
2. transition table exact source / target pair.
3. source type asset exit transition.
4. target type asset enter transition.
5. hard cut.

PCM loads the configured transition table before Super::InitializeFor can
activate or update a camera and retains it through a transient TObjectPtr.
ResolveTransition never loads from disk. A missing asset logs once during
initialization and falls back through the normal chain. Changing project
configuration applies to subsequently initialized PCMs; packaged asset
availability remains subject to the project's cook configuration.

A transition receives source pose, target pose, and delta time. It emits one
pose. It must not own camera lifecycle. On activation the base transition caches
its typed outer `AComposableCameraPlayerCameraManager` only as owner context for
actor-input resolution; camera ownership and lifetime still stay outside the
transition.

Built-in transition families include linear, smooth, ease, cubic, inertialized,
cylindrical, spline, path-guided, dynamic deocclusion, composition-preserving,
and view-target.

`UComposableCameraModifierTransitionBase` is intentionally outside this
hierarchy. It produces only a normalized scalar weight for property
interpolation inside one camera. It does not receive poses, own a camera, or
create an Evaluation Tree node. Linear, smooth-step, smoother-step, ease, and
curve timing are available without forwarding pose-dependent transition
algorithms into the property domain.

Composition-preserving transitions preserve subject composition in the driving
rotation space. At transition start they capture the subject's source-camera
local offset. Each tick a nested driving transition computes rotation `R'` and
blend weight alpha, while the target-camera local offset is recomputed from the
live target pose and live subject. The output blends normal non-transform pose
fields from current source to current target, then overrides rotation with `R'`
and location with
`SubjectNow - R'.RotateVector(Lerp(CapturedSourceOffset, LiveTargetOffset, alpha))`.
The target pose is not modified, and alpha = 1 converges to the live target
pose to avoid a collapse-frame snap.

## 10. Modifiers and Actions

Modifier selection lives at the PCM level. Legacy reactivation is initiated
there; opt-in in-place values are consumed inside the selected camera's node
evaluation.

Blueprint authors add Modifier assets through `Add Camera Modifier`, a custom
K2 node forwarding the existing PCM and asset inputs to `AddModifier`.
The raw library function is hidden from new-node menus but retained for saved
Blueprint calls and C++; Modifier registration and application semantics stay
unchanged.

`UComposableCameraNodeModifierDataAsset` stores fixed base-wrapper entries.
Each wrapper's first choice selects one of two mutually exclusive branches:
Node Type mode owns a concrete built-in or Blueprint node template plus a sparse
set of explicitly enabled property names; Custom Modifier Class mode owns an
instanced user-authored `UComposableCameraModifierBase` subclass.
Each camera and camera type asset owns an `FGameplayTagContainer`. The modifier
asset's `FGameplayTagQuery` scopes the whole asset: an empty query means every
camera; a non-empty query supports nested ALL / ANY / NONE expressions against
the camera's complete tag container. Registered candidates remain bucketed by
exact target node class, but Node Type candidates compete independently for
each checked property. Priority resolves overlapping ownership; equal priority
preserves the existing later-registration-wins rule. Therefore two assets may
simultaneously modify disjoint properties on the same node class. A candidate
may be effective for all, some, or none of its checked properties.

Custom Modifier callbacks keep a whole-node lane: when the same candidate that
would have won the legacy node-class election is Custom, it remains the single
winner for that node-class bucket and is not composed with Node Type entries.
The callback runs once after the activation parameters have reached the node.
Non-wired pin-backed properties it actually changes become owned by that
Modifier for this camera instance; untouched and wired pins continue following
their normal sources. Wired outputs may first be produced during BeginPlay,
after the Custom callback, so their pre-BeginPlay values are not frozen.
This gives a one-shot Custom addition the same effective priority whether its
base value came from the type asset or from a K2 activation parameter. Later
changes to that owned pin do not recompute the addition.
At camera construction, the manager matches exact node class and copies each
effective property from its winning template onto every matching runtime node.
Node-class metadata and transient fields are never modifier inputs. Unchecked
node values continue to come from the camera type asset.

Checked properties are a higher-priority authored layer than the target node's
graph wires and exposed parameters. The node's pin resolver skips those exact
fields for this camera instance, so an override stays effective after the first
tick. Type-asset construction applies data-driven modifiers before node
initialization, so interpolator and solver caches are built from override values.

Custom wrappers read the nested modifier's `NodeClass`, always retain the legacy
post-initialize phase, and invoke its `ApplyModifier` event. The runtime compares
non-wired pin-backed fields before and after that event, then protects changed fields
from later pin resolution. Existing assets that stored
Blueprint modifier subclasses directly in the array migrate those objects into
Custom Modifier Class wrappers during load, preserving `NodeClass`, custom
fields, and their `ApplyModifier` event path.
Legacy camera `CameraTag` fields migrate into the new container. Legacy modifier
`CameraTags` lists migrate into an ANY query, preserving their OR intent.

Each Modifier asset selects one runtime application mode:

- `ReactivateCamera` is value zero and preserves the existing behavior for all
  previously saved assets. A change reconstructs the current camera and uses
  the existing pose transition path.
- `ModifyExistingInstance` is explicit opt-in. The manager changes only the
  running camera's transient Modifier state; no camera is spawned, destroyed,
  or inserted into the Evaluation Tree.

In-place Node Type entries build property bindings only when effective Modifier
selection changes. Every matching node instance receives an independent
binding, identified by runtime node plus property/pin rather than parameter
name alone. Pin-backed properties form a logical overlay above wire, exposed
parameter, per-instance default, and class default values. The lower
RuntimeDataBlock layer remains untouched and live, so removing the Modifier
reveals the current K2/wire value rather than a type-asset template snapshot.
Explicit `GetInputPinValue` readers consult the same node-local ownership cache
as automatic pin resolution.

Each effective `(exact node class, property)` edge is diffed independently
rather than assigned one update-wide transition. A newly owned property uses
its winning asset's Enter Value Transition; a property whose winner changed
uses the new winner's Replace Value Transition; a removed winner uses the old
winner's Exit Value Transition. Null Replace preserves legacy priority
selection: desired Enter when desired priority is at least previous priority,
otherwise previous Exit. A zero-duration Replace is explicitly immediate. A
property with no current winner keeps any exit already in progress, so an
unrelated property election cannot restart its clock.

Continuous built-in value types interpolate per node immediately before that
node resolves pins and ticks, using compact per-property inline snapshots
(`FComposableCameraModifierPropertyValue` with 96-byte inline POD storage and
direct `FieldOffset` writes — never whole-node `DuplicateObject` clones). Once a
continuous or discrete binding settles into steady-state `Active` (`Weight == 1.0`),
`bTargetApplied` skips redundant per-tick writes and `OnModifierPropertyChanged`
notifications until a new Enter/Replace/Exit transition starts. Discrete values
switch once at the transition's configured weight. Non-pin properties are
rejected unless the node explicitly opts them into runtime mutation; this
prevents changing initialization-only configuration without rebuilding its
cache. Nodes that opt in a cached property can rebuild derived state through
`OnModifierPropertyChanged`.

Camera construction still applies effective values before node initialization.
The in-place transition exists only for changes to an already-running camera.
Custom Blueprint Modifier callbacks remain `ReactivateCamera`-only because
arbitrary side effects cannot be automatically interpolated or reverted.
Mixed effective changes reactivate when any changed entry uses the legacy mode.

Actions are runtime objects registered on the PCM. They can target:

- whole camera tick.
- pre-node tick.
- post-node tick.
- action-specific expiration.

Built-in actions include move-to, reset-pitch, and rotate-to.
`UComposableCameraActionTypeAsset` owns an instanced Action template. One
Blueprint Action class can therefore supply logic to many assets with distinct
defaults. `AddActionFromAsset` duplicates the template for every activation,
applies caller parameter values to compatible editable Blueprint-visible subclass fields,
then registers the new Action on the PCM. A connected K2 input can carry a live
Actor or other context-dependent value. Unconnected inputs leave the asset
default intact. Existing class-based `AddAction` and `CanExecute` / `OnExecute`
logic remain available. The returned Action instance is a handle; Blueprint
`RemoveActionInstance` removes that exact instance when several share one class.
Instant and Duration expiration count PCM update frames, even when no camera or
matching node executes the action. Actions with Duration enabled and a
non-positive Duration are rejected when added; a later invalid duration also
prevents execution.
Manual expiration is also checked by the PCM before evaluation. Pose-dependent
Condition is checked at the Action's actual camera or node hook against that
camera's local pose at that stage, not the previous PCM blended output. A
global Action may run on multiple cameras during a blend; the running camera's
first matching hook determines its per-update Condition and global expiration.
Source-camera hooks do not expire a global Action for reaching their own target.
An Action bound only to its original camera uses that camera's hook, even if it
becomes a transition source after the running camera changes.

## 11. Camera Patches

Camera patches are real runtime overlays, not stubs.

`UComposableCameraPatchTypeAsset` subclasses `UComposableCameraTypeAsset`.
Patch activation spawns a transient evaluator camera and builds it from the
patch asset.

Patch behavior:

- Owned by a director through `UComposableCameraPatchManager`.
- Added through Blueprint library / K2 node or Sequencer patch track.
- Evaluated after the director tree.
- Sorted by layer index, then push sequence.
- Each patch sees the pose produced by the tree plus lower-layer patches.
- Each patch evaluates with `TickWithInputPose`.
- Output blends into the running pose by envelope alpha.

Patch lifetime:

- Entering.
- Active.
- Exiting.
- Expired.

Expiration channels:

- Duration.
- Manual.
- Condition through `CanRemain`.
- optional expire-on-camera-change flag.

Bulk expiration operates on manager-owned Patch instances. Retaining the
caller-facing handle is never required for context-wide cleanup. Individual and
bulk expiration share duration-override and idempotent exit-envelope behavior.

An Apply pass uses a GC-tracked snapshot of its initial instances in layer order.
Callback-added Patches start on the next pass; callback-destroyed instances stop
contributing immediately. Expired instances leave the active collection and
publish terminal state before evaluator destruction invokes external handlers.
The sweep re-finds each instance by identity after earlier callbacks. Recursive
Apply returns its input pose. DestroyAll rejects additions until it returns and
ignores recursive teardown, so destruction callbacks cannot refill a retiring
manager or invalidate a retained iteration index.

Sequencer patch overlays use a component-local path with stateless section
envelopes. They still tick patch evaluators and blend in layer order.

## 12. Level Sequence Path

Camera construction uses `InstantiateCompiledDataBlock` (`SeedStorageWithVariables`
memcpy + supplied caller overrides) to initialize defaults and internal state.
Repeated Sequencer and active-Patch updates use
`ApplyParameterInputs`: only supplied exposed inputs change; missing exposed
variables and internal variables retain accumulated state. Rebuilding a camera
still initializes a new state lifetime.

The async Cutscene action requires an unused configured context name. It captures
the newly acquired Director during camera construction, before retirement
callbacks can replace it. Cleanup releases its ownership token, stops/destroys
the sequence player, then rechecks Director identity before Pop. An old action
cannot pop a same-name replacement. This does not isolate Sequencer's own
preanimated camera restoration after external ownership loss; see CR-D08 in
BugLog. `bDisableCameraCuts` does not block that engine restoration path.

Sequencer evaluation does not require a PCM.

`UComposableCameraLevelSequenceComponent` lives on the Level Sequence camera
actor path. It:

- owns an internal non-Actor `FComposableCameraEvaluator` (`InternalEvaluator`, zero `SpawnActor`).
- builds it from a type asset reference (and resets in place via `ResetState` on scrub seeks).
- rebuilds parameter / variable bags from the type asset.
- reapplies bags to the runtime data block each tick.
- applies active shot overrides before camera tick.
- applies Sequencer patch overlays after camera tick.
- projects the final pose to a `UCineCameraComponent`.

Paused Shot authoring refresh uses the same component pipeline. The editor-only
`RefreshShotEditorPreview` replaces the Shot value of an already registered
section, preserves row/transition/alpha, invalidates only this isolated camera's
frame cache, and evaluates at zero delta. It never registers an out-of-range
section. Editing an inactive pinned Shot uses the standalone solver preview;
it does not drive a different active camera.

This path shares type assets, nodes, runtime data blocks, parameter blocks,
shots, and patches with gameplay. It skips PCM-specific behavior such as
actions that require an owning player camera manager.

## 13. Shot-Based Composition

### Camera Instance binding and animation (2026-10-12; IDE verification pending)

One top-level Sequencer **object binding = one camera instance**. This is the
same visible hierarchy as CineCameraActor, with the Shot/type name on the root
row and no generated folder. The managed generic LevelSequenceActor is that
binding's output object. Under it, one `UMovieSceneComposableCameraInstanceTrack`
(Activation) owns the inline `UComposableCameraInstanceData`, Subject binding
IDs and activation Sections. Sibling `UMovieSceneComposableCameraInstanceParameterTrack`
objects each own one input's Sections/native channels. A parameter Section never
creates another camera instance or evaluator. A new asset drop always creates
another top-level instance, including drops targeting an existing instance.

The instance name is the native binding name and follows ordinary Sequencer Rename.
No separate instance display-name override competes with it. The open Shot Editor
reads that same name and updates after Rename/Undo/Redo; naming does not alter
instance identity, Subjects, animation or output ownership.

The MovieScene-owned output Actor template and its components must be persistent;
only the temporary source/live evaluator actors are transient. Repairing a missing
legacy Spawnable template under an existing native instance binding restores that
template in place. It preserves the GUID, Cut references and sibling parameter
lanes, including locked Cuts. This repair is available through Repair Managed
Output; opening an old asset alone does not rewrite it.

A new parameter Track starts with one unbounded Section, matching ordinary
numeric property authoring. Activation keeps its finite default interval and
controls camera evaluation independently. Explicit additional parameter intervals
may be bounded. Existing ranges/keys and prototype migration ranges are preserved;
authors can explicitly convert a parameter Section to infinite range with Undo.

ShotAsset supplies a copied Shot preset and an owned built-in composition type;
ordinary CameraTypeAsset supplies shared node logic and default exposed inputs.
ShotAsset and CameraTypeAsset keep their existing types. Subject paths
use stable SubjectId; reordering preserves identity and remaps solver anchors.
Input/variable rename migration is still pending.

Shot Editor Create uses a separate `UComposableCameraShotTemplateLibrary` DataAsset:
ordered entries of Name plus a `TObjectPtr<UComposableCameraShotAsset>` reference.
Each entry exposes only those two fields. Libraries select existing assets;
drafts copy their current configurations, including exact Subject slot counts. Libraries do not own LS
instances or their animation. Creating a draft clears world Actor/cache references,
generates independent SubjectIds and leaves the library, referenced ShotAsset and current instance intact.
Later edits to the referenced asset affect future drafts, not existing copies.
Create Empty Shot is the zero-Subject default alternative. Binding happens afterwards
in Edit / Subjects. Existing ShotAsset presets and CameraTypeAsset logic are unchanged.

Before insertion, Shot Editor can hold the same InstanceData model as a transient
Sequence draft. It owns configuration and stable Subject IDs; the session retains
the originating Sequence, and Subjects already store Sequence binding IDs. Each
preview resolves the current live actors into an evaluation copy and solves in
the Shot Editor viewport, without creating a camera actor or Track. A drag takes
a GC-owned configuration snapshot and uses the same creation service as asset
drops, with the selected duration. It creates a new instance binding even when
dropped on another Track, then switches the editor to that instance. Cross-sequence
drops are rejected because the snapshot's bindings belong to its source Sequence.

Bound instances use Duplicate At Playhead instead of draft drag insertion. The
editor copies authored instance data, all activation intervals and sibling parameter
lanes, preserving Subjects and curve interpolation. A common time offset aligns the
active (or first) activation start to the playhead. The copy owns an independent
output; unbounded parameter intervals remain unbounded and existing Cuts survive.
The entire duplication is one undoable edit. Go to Clip only changes selection
and the visible time range; it does not seek or change serialized data.

The runtime caches an independent configuration/field layout for each Sequence
instance. Each sample restores cached numeric defaults, evaluates active native
parameter channels at full FFrameTime, resolves binding IDs against the current
Sequence instance, applies inputs and evaluates the managed camera. Gaps/muted
parameter lanes cannot leave last-frame values behind. Overlap arbitration is
latest start, then later Section order, per parameter lane and activation lane;
it is not inter-instance blending. The Scene signature invalidates caches when
sibling parameter Sections change. Steady-state runtime evaluation does not
allocate new authoring buffers.

The Shot Editor uses one transient sampled editing view for both composition
quick pages and generic exposed-parameter Details. It does not save another
configuration. Unanimated edits change instance defaults; Auto Key writes only
changed inputs to native channels, preserving defaults. With Auto Key off,
animated edits remain pending preview values until native key insertion. Seek,
Undo/source refresh or closing discards unkeyed values. Serialized Subjects
remain binding IDs; preview resolves live actors separately.

The sampled editing session follows the authoring view's current Sequencer
connection. Closing/reopening LS does not require reopening Shot Editor; a new
connection invalidates the sample and discards pending preview values, even at
the same playhead time. Sequence/activation lock and range checks still apply.

Moving the playhead updates numeric samples in the existing editing buffer.
It does not replace Subject arrays/property bags or rebuild parameter pages.
Compiled field addresses and authored numeric defaults are refreshed on source
changes and commits; source/history changes still invalidate native handles.

The managed output is a generic LevelSequenceActor Spawnable, not a dedicated
LevelSequenceShotActor. Native Camera Cuts reference the top binding. Existing
Instance creation/duplication replaces active Cuts inside the new interval, retaining
their outside portions. Locked active overlaps reject creation. Modified old Cuts
become authored Cuts, released from automatic Activation-range management.
Direct Cut moves/trims likewise become authored edits when their range diverges
from Activation. An untouched managed Cut follows changes to its single Activation
only when unlocked and conflict-free; unrelated edits cannot force it back into sync.
Batch Activation edits check the proposed Cut ranges together before applying them.
Blocked moves keep their old ranges as obstacles. Direct Cut edits release management
even when the instance has multiple Activations; only automatic following requires one.
Cut editing does not move Activation or parameter keys. Evaluation still requires
Activation coverage; Set Camera Cut explicitly restores a matching managed interval.
The owner component skips autonomous evaluation and releases transient evaluators
on destruction. Binding duplication adopts its own duplicated output template;
deleting the binding/owner removes its generated Cut in the same transaction.
Authored Cut references retain output-cleanup protection; locked Cuts remain protected.

Prototype root Instance Tracks are reparented under their existing output binding
in an undoable editor upgrade; native animation is preserved. Adding a parameter
lane for a prototype channel transfers its ranges/keys by value. Legacy
`UMovieSceneComposableCameraShotTrack` / `ShotSection` / `LevelSequenceShotActor`
classes have been retired; Sequencer cameras run exclusively on
`UMovieSceneComposableCameraInstanceTrack` + `AComposableCameraLevelSequenceActor`,
while `UComposableCameraShotAsset`, `FComposableCameraShot`, and the Shot Editor
remain active authoring surfaces.

Implemented but not IDE/runtime verified: native binding hierarchy, parameter
Track/Section + controls, native value/key/curve editing, sampled Shot Editor,
Auto Key, binding-aware preview and Sequence draft dragging. Cross-sequence picker UX
and Camera Cuts/MRQ first-frame ordering validation remain separate integration work.

### Ordinary CameraType drafts and evaluation continuity

Ordinary types use the same Create/Edit/Sequence shell and inline InstanceData.
Create requires an editable focused Level Sequence. A transient draft copies real
exposed defaults; Actor fields store only Subjects binding IDs. A session-owned,
transient generic LSActor previews the type before any camera binding, Track or Cut
exists. It uses the existing instance component evaluator/CineCamera projection,
with autonomous ticking disabled. Insertion snapshots the same configuration through
the existing creation service, destroys the preview and switches to sampled editing.
One instance still owns one native top-level output binding and sibling parameter lanes.

Sequence time drives ordinary draft and bound evaluation. Repeated unchanged samples do not
advance state; forward playback retains node instances. Backward time, explicit jump/
scrub/step, or fixed-time Subject component changes cold-start ordinary nodes in place via
`FComposableCameraEvaluator::ResetState` (restoring node template properties, rebuilding
interpolators, reseeding `SeedStorage`, and advancing `ResetGeneration` with zero `SpawnActor`
and zero `DuplicateObject`). Source TypeAsset swap or `EvaluationRevision` change rebuilds
the `FComposableCameraEvaluator` while preserving component Patch registrations and the output
actor's initial seed transform. A paused status alone is
not a runtime discontinuity (MRQ may use non-playing subframe samples). Editor draft
seeks while paused cold-start. No history replay is performed, so a seek is deterministic
from current inputs but need not match the result of continuous damping playback.
Required exposed Actor parameters with no resolved Actor withhold output; reactivation
resolves binding identities again. Optional missing Actors are passed as null.
Same-time Actor transform changes invalidate the ordinary sample. In editor builds,
property changes on a resolved Subject Actor or its subobjects also invalidate the
bound instance, even without Shot Editor open. The next Sequencer evaluation
cold-samples once at dt=0; the callback does not force evaluation or change scheduling.
Composition instances retain the existing framing solver's resampling/reset contract.

Type Build/graph sync/property edits/Undo invalidate evaluators through a transient
revision, not asset identity or a serialized version change. InstanceData validates a
candidate interface before replacing either bag, including during PostLoad. Compatible
additions retain overrides and seed only new fields from true source defaults. Removal,
rename or type/container change pauses the whole instance and retains old bags, binding
slots and tracks/channels. Restore the source or create a new draft; automatic rename
mapping and changing an existing instance's Type are outside this scope. Undo of inline
data invalidates its validation cache. Legacy Shot/component workflows retain their
existing storage and evaluation routes. PCM-dependent behavior and BeginPlay compute
logic remain unavailable in the isolated LS path; the editor reports this limitation.

Shot data lives in:

- `FComposableCameraTargetInfo`.
- `FComposableCameraShotTarget`.
- `FComposableCameraShot`.
- optional `UComposableCameraShotAsset`.
- `UComposableCameraCompositionFramingNode`.

The solver writes a camera pose from shot intent:

```text
targets -> anchor -> placement -> aim -> lens -> focus -> roll
```

Shot sections can store inline data or reference a shot asset with a
section-local override copy. Target actor overrides bind shot target indices to
Sequencer bindings. Overlapping shot sections blend by the incoming section's
enter transition and the overlap duration.

Targets optionally name a scene component. None preserves actor/auto-mesh
resolution; a missing explicit component fails resolution instead of selecting
another component. Bone/socket lookup is limited to the selected skeletal mesh.
Automatic bounds use that selected primitive, or the legacy preferred mesh when
None. Bounds cache identity includes actor and component selection, including
the transition back to None.

`FComposableCameraTargetInfo::ResolvePivotTransform` exposes this same unoffset
actor/component/bone frame with unit scale. `ResolveWorldPoint` adds Offset to
that frame, rotating it only for local-space offsets. Runtime consumers and
editor offset gizmos therefore share PIE resolution, selected-component failure
and bone/socket fallback. Failure preserves the caller's output frame/point;
the optional used-bone result still resets to false. Placement heading remains
the separate `ResolveBasisQuat` contract.

`Placement.TwoTargetAxis` derives horizontal forward from two resolved target
pivots and retains world up. It ignores actor headings, so shoulder/reverse
templates follow the relationship between subjects. Missing or coincident
pivots fall back to world identity. Existing World/InheritFromActor enum values
remain unchanged. V1 authoring still writes `FComposableCameraShot`; support for
native camera actors and independent free-pose shots remains future work.

## 14. Debugging

Runtime debug data is snapshot-based.

Available debug surfaces include:

- runtime context/tree/patch debug panel.
- pose history panel.
- console dumps under `CCS.Dump.*`.
- editor dumps under `CCS.Editor.Dump.*`.
- viewport node / transition / shot gizmos.
- editor graph debug overlay for selected camera instances.

Snapshots resolve pointers to display data early so UI consumers do not deref
runtime-owned objects later.

The Modifier panel also reads a display-only snapshot from each active
in-place property binding: current node value, target template (or live lower
layer on exit), and transition phase/progress. The PCM retains the last
modifier-selection decision only for the camera it affected, including the
first legacy enter/exit edge that required reactivation. Neither diagnostic
path changes modifier ownership or camera evaluation.

Per-node editor snapshots include the pose after evaluation, output-pin values,
and owned strings for every current node parameter. Declared inputs are emitted
before remaining editable properties, so both pin-backed values and
Details-only node settings are inspectable. The editor uses this data for a
runtime-parameter hover section and an active-node Runtime Debug panel without
retaining or dereferencing live runtime node pointers from Slate.

PIE live tuning is an editor-owned session for the connected Start chain.
FullExecChain camera entries (or legacy ExecutionOrder) determine scope and
order. BeginPlay compute nodes, disconnected nodes, and SetVariable data
dependencies are not editing targets. All editable authoring properties are
included automatically; no per-field metadata whitelist exists.

A transient per-node trial layer supersedes graph wires, activation parameters
and Modifiers while that node executes. Normal pin / Modifier resolution still
updates the underlying layer. Reflected value storage is exchanged before
FirstTick / Tick and restored afterward, so Reset removes the override and
resumes the current driver rather than restoring a stale baseline. Typed pin
getters consult the trial first, including compound subobject pins. The Editor
path exchanges preallocated storage without per-frame allocation. Shipping
builds contain no trial state or evaluation branch.

Editing refreshes only the affected node's derived configuration at event time.
Its Initialize / FirstTick state may restart; the camera, context, transition and
DAG memoization remain intact. Resource-owning nodes specialize refresh:
MixingCamera replaces child cameras only when its Cameras configuration changes;
ImpulseResolution retains its collision component and rebuilds its interpolator.

Apply to Asset preflights all edits on isolated authoring candidates, copies authoring properties and owned
subobjects into the original templates using fresh destination-owned duplicates
without inheriting proxy transient flags, updates direct/compound pin defaults,
and SyncToTypeAsset commits one Undo transaction. Wires, caller overrides and
Modifiers remain unchanged. A configuration change that removes or retypes an
existing wired/exposed pin rejects the entire Apply before authoring mutation.
Only changed fields undergo reference remapping; unrelated caller-populated
runtime references cannot block a scalar save. Undo/Redo restores asset and graph
together without graph callbacks synchronizing intermediate reconstruction.
Trial and pending-save state are independent:
Apply keeps the live trial; Reset remains available afterward. Editor/PIE actor
counterparts are remapped; a runtime-only actor reference cannot become a saved
default. A complete Reset rebases conflict snapshots against current source data,
including source values restored by Undo. Proxies release unmappable PIE
references at PrePIEEnded.

Viewport gizmo colors are centralized in the runtime debug palette. The bottom
Legend panel reads the same metadata as the 3D draw sites, so swatches match the
spheres and transition markers. Legend rows are also filtered against current
draw state: node rows appear only for gizmo types present on the current
running camera, and transition rows appear only for active transition nodes in
the active context tree. Source / target pose swatches appear only when a
relevant transition row can draw. Sink-routed sphere gizmos carry optional short
frame-local labels so live viewport drawing and rewind trace playback can show
the same marker names. Live labels use HUD debug text with a frame-local
lifetime; Rewind playback projects those labels directly onto the debug Canvas
because the visualized playback world is not guaranteed to own a usable HUD.

Debug primitive emission goes through a draw sink abstraction when it needs to
target either live viewport drawing or rewind trace capture. The live sink
adapts to `DrawDebug*` / `FComposableCameraViewportDebug`; the capture sink
appends immutable `FComposableCameraDebugPrimitive` snapshots for trace writers.
The capture sink explicitly forces all 3D node / transition gizmo gates open,
so `CCS.Debug.Trace 1` records Rewind primitives without depending on live
viewport CVars or cached `Nodes.All` / `Transitions.All` state. Live viewport
draws still obey the per-gizmo and All CVars.
The primitive stream supports line, point, sphere / solid-sphere, box, plane,
and camera-frustum records. Sphere records preserve optional segment count in
`Size`, line thickness in `Thickness`, and an optional `Label`; box records
preserve line thickness in `Thickness`. For `CameraFrustum` records only,
`Radius` stores FOV, `Size` stores ortho width, and `Thickness` stores debug
frustum draw scale. Raw default constructed primitives are not valid frustums;
the `MakeCameraFrustum` factory defaults scale to 1.0.

When CCS trace is enabled in an editor target, the gameplay PCM emits paired
rewind trace frames: one evaluation frame for the CCS pose and captured gizmos,
and one active-camera frame for the final `FMinimalViewInfo` just written to the
PCM cache. Both records share the same frame cycle so tooling can compare
evaluated CCS output with the rendered camera view. Non-editor and packaged
targets compile the Rewind trace channel / writer path out completely. The
Level Sequence component emits an evaluation frame with
`SourceKind = CCS_LevelSequence`, its projection status, object ids for the
world / component / owning actor, the type asset name, the evaluated CCS pose,
and sink-captured camera gizmos from its internal camera. The LS path
does not emit transition primitives because it has no context stack / director
transition tree.

## 15. Mesh Camera Layers

Mesh effect mutation is serialized. Update, Clear, storage registration/removal,
owner EndPlay and subsystem teardown requested inside an effect callback enter
a FIFO queue and run after the current mutation. Queries remain immediate;
a reentrant Update returns geometric membership before its effects commit.
Queued requests observe actors weakly and revalidate ownership on dispatch.
Active states remain in the GC-visible registry until cleanup completes.
Teardown rejects subsequent requests; callbacks cannot resurrect ended owners.

Mesh camera behavior uses a Level-local painted surface document. It does not
use collision volumes, source-floor identity, or a persistent query StaticMesh.

```text
tool-authored local triangles
  -> hidden AComposableCameraMeshSurfaceStorageActor in current Level
  -> disposable runtime triangle data
  -> business supplies a ground FHitResult and explicitly calls Query or Update
  -> short world-Z segment at GroundHit.ImpactPoint XY, bounded by +/- SurfaceTolerance
  -> saved triangles/BVH provide each enabled Layer's own exact intersection
  -> reject intersections outside the ground-height band; never search another floor
  -> explicit Update owns one active scope per Layer for the supplied local player
  -> UComposableCameraMeshProfile per scope
       -> selected Type: CameraType / Modifier / Action / Patch
       -> exactly one effect family per Profile
```

The storage actor is NotPlaceable, excluded from Scene Outliner, and created only
by the tool. Its actor transform anchors the document to its owning Level/Level
Instance instead of baking world coordinates.

Each Layer stores a TraceChannel displayed as Channel, default Visibility. Editor
picking, projected Brush rings and Shape creation/reprojection use the owning
Layer's channel. Query collision and floor-normal requirements still apply.
Changing Channel affects later authoring, not saved heights. Old records without
the field retain Visibility. Runtime ground comes from business code, independently
of this authoring Channel and PIE's separate visualization fitting policy.

UComposableCameraMeshWorldSubsystem is non-ticking. It never enumerates players,
reads Pawn positions, discovers ground, or reconciles membership automatically.
QueryMeshLayer / QueryMeshLayers only return data. Business supplies GroundHit and
FComposableCameraMeshGroundQueryParams and decides when to UpdateMeshLayers for
one local PlayerController or ClearMeshLayers when integration stops. Invalid/
missed queries exit previous effects on Update. Stopping calls alone does not exit:
call Clear. Owner EndPlay and document unload release ownership without polling.
World teardown never reactivates ending cameras.

QueryParams contains only SurfaceTolerance, default 5 world cm. GroundHit must be
a non-penetrating blocking hit with a live component in the subsystem's world.
Invalid/nonfinite ImpactPoint, negative/nonfinite tolerance, or an overflowing
interval returns no Layers. Missing ground has no geometry-only fallback.
Business owns walkability and hit freshness: ordinary Character Walking may use
CurrentFloor.HitResult after checking IsWalkableFloor. Custom movement/NavWalking
must provide their own ground. Capsule sweep Location is its center; ImpactPoint
is the contact used here. Jump/disable policies remain business-owned.
CurrentFloor is not always an exact underfoot surface sample: UE5.6's
FFindFloorResult::SetFromLineTrace retains the previous sweep ImpactPoint while
replacing the normal/component with the line hit. At stair edges, walkability
alone therefore does not establish a matching painted surface point. Integrations
requiring exact tread contact must validate their supplied hit separately; Query
does not silently resample it or widen its allowed height interval.

At ImpactPoint XY, a world-Z segment runs from ground Z plus tolerance to ground Z
minus tolerance. Each document queries this entire segment. Each enabled Layer
retains its own nearest exact triangle intersection from the upper endpoint and is
independently checked against absolute ground-height tolerance. BVH/bounds prune
candidates; actual triangle coverage is required. Zero tolerance requires an exact
intersection at ground. Results retain Layer order and storage-actor-plus-Layer
identity across instanced documents. SurfacePosition is the saved triangle point.
VerticalDistance is absolute world-Z separation from GroundHit.ImpactPoint, not
character distance or short-ray-origin distance. Low-level storage queries retain
their ray-origin distance semantics.

An unpainted upper floor supplies an upper GroundHit and cannot activate a lower
painted floor outside the tolerance band. No SurfaceId/provenance fields are added;
existing documents need no geometry migration and triangle memory is unchanged.
This checks coverage and height, not source-object ownership. Large tolerances can
merge close storeys; an incorrect/stale business hit or mismatched simple/render
geometry can still produce incorrect membership.

In non-shipping builds, CCS.MeshLayers.DebugNextQuery in the Game/PIE console arms
one diagnostic for that world. Only the next business Query/Update consumes it;
the command does not sample a Pawn or invoke the API. Reports distinguish invalid
ground, penetration, expired/wrong-world components, invalid tolerance, missing
documents, NoLayerOnGround and MatchedGround. Match lines retain actual saved
intersections and signed SourceMinusGroundCm. Wide native document probes explain
nearby heights only; another storey's debug sample cannot enter query results or
repair registration. Invalid Update ownership is diagnosed before querying.
Show Mesh Layers is independent and need not be enabled.

The old world-position input, collision policy enum/fields and QueryParams struct
are replaced by GroundHit and FComposableCameraMeshGroundQueryParams. Blueprint
Query/Update and Make QueryParams nodes need refreshing/recreation and rewiring
after a full IDE build and editor restart. Saved Layers, Profile assets, authoring
Channel, geometry and manual Update/Clear ownership remain compatible.

Profiles select one `EComposableCameraMeshProfileType`. Details displays only
that family's asset and settings; other configurations stay serialized for
later reuse but never execute. Camera embeds `FComposableCameraParameterTableRow`
and Patch uses the same exposed parameter/variable schema and typed parser.
Action exposes precisely the subclass properties accepted by its K2 node's
`IsExposableProperty` rule, keeping unoverridden template defaults. Modifier
uses its existing asset-template array without a second parameter schema.

Action Actor and Delegate inputs resolve per local player at Layer entry from
Pawn, PlayerController, CameraManager, StorageActor, RunningCamera, or None.
Delegate bindings additionally name a signature-compatible function on that
source. These are typed bindings, not persistent references to world actors.

Layer changes are edge-triggered. Spatial membership is a set: entering an
overlapping Layer does not exit Layers that still cover the player. Every
active Modifier Layer contributes duplicated Modifier candidates. Removing one Layer
removes only its candidates; Modifier asset priority continues to resolve
same-property conflicts inside the modifier manager; disjoint properties on
the same node class compose.

Storage registration preloads each enabled Layer's selected Profile family
asynchronously. Requests and loaded assets are shared across documents using
the same Profile and retained until the last registered document releases it.
Layer entry uses resident assets only. If a newly entered Profile is still
loading, entry waits and rechecks current membership on subsequent explicit Updates; no
completion callback can activate an effect after the player has left. New
overlapping Layers enter bottom-to-top even when their requests finish out of
order. A completed failed load follows the existing one-time entry failure
path. Pending entry owns no Context, Action, Patch, or Modifier candidates.

Every Camera-bearing Layer pushes its own collision-free temporary Context.
Its readable hint contains `Mesh`, Layer name, and Layer GUID. Entering a
nested Camera Layer therefore suspends, rather than replaces, the outer
Layer's Director and camera instance. Exiting the nested Layer pops only its
Context and resumes the exact outer camera. Modifier, Action, and Patch Profiles
push no Context. Exiting the final Camera-bearing Layer restores the gameplay Context.
After an active pop, ModifierManager selection is recomputed without rebuilding
the resumed camera, releasing removed candidates while preserving node state.
The embedded row's authored `ContextName` is ignored and hidden for Mesh
Profiles because ownership comes from Layer identity. Normal traversal follows
Layer enter order. If several Layers first appear on one Update, the subsystem
enters bottom list rows first so the top row becomes the top Context.

Each Camera Layer entry is transactional: the PCM captures the current source
Director before its temporary push and activates through the inter-context
reference-source path. The configured transition therefore blends from the
camera currently visible at that nesting depth.

Mesh Layer presence owns camera lifetime. The subsystem therefore forces its
scoped Camera activation to non-transient with unlimited lifetime regardless
of the embedded row's fields; those fields are hidden in Profile Details.
Failed construction immediately pops the empty temporary Context; it cannot
strand an empty stack entry or overwrite the gameplay camera.

Action entry registers one Action through the PCM and records the exact
instance. Exit removes only that instance, preserving external same-class
Actions. Patch entry records the active Director's PatchManager and a strongly
GC-tracked handle. Exit expires that exact Patch on its original manager,
even after the active Context changes, respecting the Patch exit envelope.
Asset-driven natural expiration remains valid; neither effect restarts while
the player stays inside the Layer.

Profile schema uses a custom version. Legacy Camera-only and Modifier-only
assets migrate automatically. A legacy asset containing both retains all
settings and requires an explicit Type selection/confirmation before runtime
entry. New saves preserve the selection and pending migration flag.

The editor authors regions with Brush, dragged Rectangle/Circle, or clicked
simple Polygon outlines. Shape points use the Level document's XY coordinates;
optional grid snapping supports precise boundaries. On confirmation the editor
shows a provisional captured-plane fill immediately. Compatible-floor projection
continues in bounded batches on the editor thread; a worker resolves coverage on
plain snapshots. New source and ready coverage install together in one creation
transaction after revision validation. Existing edits cannot be overwritten by
stale results. Pending fills are disposable, excluded from saved source, and
Save waits for them to complete. Existing control/Details edits show disposable
live fill and use the same budgeted final replacement task. Sampling and final
runtime coverage are unchanged.
Editor-only source retains Shape GUID, Layer GUID, controls, projection plane and
sampling settings, plus per-triangle Shape ownership. Select moves regions or
their controls; numeric Details edits replace only that Shape's projected mesh.
Saved documents retain these controls for later editing. Legacy triangle-only
documents remain valid; their old regions have no recoverable Shape controls.

The transient working UObject stores Layer definitions, full authoring source and
a revision GUID in Unreal editor transactions. One paint/erase stroke or confirmed
Shape edit is one Undo step. Undo/Redo restores source before refreshing Details
and visualization; dirty state compares against the last successful Save revision.
Numeric property widgets remain alive throughout interactive dragging. Details
rebuilding waits until the editor transaction finishes, preserving the release
callback that closes it and keeping source Undo/Redo available.
Save copies the document into the hidden actor. It finishes accepted input and
pending exact coverage before compacting unused source, preserving shared vertex
indices and retained Shape ownership. No-op compaction keeps the authoring index.
Cooked query data rebuilds only when source geometry or stable Layer row order
changes, or when acceleration is missing. Name/Color/Profile/Channel and Shape
control-only changes reuse it; enabled policy is read from current Layer data.
Save reuses the current exact resolved coverage to bake version-1 preview polygons
with stable Layer GUIDs; a cache miss resolves once and retains that result.
Unchanged actor geometry/row/enabled policy retains its already stored preview
after a no-allocation comparison with current exact coverage; invalid/stale caches
cannot be kept merely because their version is 1.
This disposable WITH_EDITORONLY_DATA cache is stripped from cooked packages.
Show/Edit skip source clipping when it is valid; legacy/invalid data uses source
resolution. Geometry/row/enabled policy changes clear it. Actor Undo restores transactional source/cache
together. A transient content revision invalidates Show/PIE visual generations
without whole-array comparisons per frame. Business Query/Update stays unchanged.
The editor retains an independent, GC-tracked checkpoint of the normalized opening
document and replaces it only after successful package Save. Discard restores that
checkpoint in one Undo step, including Layers, geometry, retained Shape controls
and erasures. It cancels unfinished strokes/drafts and queued creation work first;
tool preferences and unrelated editor history remain intact. Failed package Save
does not advance the checkpoint. If it already applied data to a storage actor,
Discard restores that actor as well, or removes the actor created by the failed
attempt. Discard itself performs no package Save.

Brush/Erase update only affected cells in the editor's resolved visualization
cache during a stroke. Release retains that current cache and the unchanged
controls, closes the transaction and redraws other viewports. Grid resolution
can coarsen on substantial growth but is not recomputed merely for release.
No-op stamps obey brush spacing. Erase dirties only removed coverage, preserving
the cached union elsewhere despite changed source tessellation.
This scheduling changes only disposable editor preview work, not authored
coverage, transaction grouping or runtime queries.

The preview grid indexes affected regions; it does not define their outline.
Boundary cells retain clipped source polygons, with repeat coverage merged and
Layer priority resolved per covered point. Fully covered coplanar cells use a
quad fast path. Editor and PIE meshes share these disposable patches, preserving
the silhouette even when the spatial index coarsens. Runtime triangle serialization
is unchanged; Save adds the disposable editor cache.

Read-only Show and PIE visualization keep persistent local mesh buffers through engine
DynamicMesh components on transient, source-Level-owned preview Actors.
Completed documents retain bounded mesh chunks and a color material per chunk;
moving the document updates only Actor transforms. Global preview caches retain weak
references and destroy Actors before PIE scene teardown. These editor-only
visuals have no collision or camera-evaluation role.
Read-only editor overlays also appear in Game View (G). They are visible
transient Actors excluded from PIE duplication, rather than editor-only or
Hidden In Game Actors; those visibility flags suppress editor Game View too.
Their one-sided GeomMaterial retains the old authoring renderer's disabled-depth
policy. To preserve that renderer's disabled backface culling, the worker adds
disconnected reverse faces only when the editor material is one-sided. Both
windings keep identical positions; the 1024-triangle upload bound includes both.
When Show has published geometry in an Editor or PIE world, its ordinary viewport
families render Landscape at LOD 0 by default. Distance-dependent terrain morphing
can otherwise hide fixed preview patches. This view-only policy leaves global
LOD CVars, serialized Landscape settings, mesh heights and unrelated worlds intact;
captures and asset previews are excluded. Turning Show off or destroying the last
preview leaves later families' original LOD policy untouched. The user selected
complete coverage over far-terrain draw cost; an editor CVar permits opting out.
PIE uses a depth-tested, two-sided material so characters and other opaque
geometry occlude the floor overlay. Before upload, a disposable, budgeted job
fits cached vertices to nearby floor collision, including Visibility-blocking
WorldDynamic/PhysicsBody floors and visible opaque/masked StaticMeshes that can
ignore Visibility. After selecting the nearest eligible floor, it clears the
highest rendered StaticMesh within 10 world cm above that floor. This prevents
a nearly coincident slab from hiding Layers painted on underlying Landscape
without unbounded lifts to upper storeys. The earlier 5 cm limit left the reported
7.070 cm Landscape/slab separation buried despite full triangle submission.
It excludes Pawns, changes only local Z
and preserves Layer boundaries and authored/runtime data. Shared vertices within each batch reuse
samples; unsupported vertices retain their source positions. Fitted triangle
chunks become visible before the whole document finishes and remain persistent;
there is no whole-document consolidation upload. Legacy runtime triangle/Layer snapshots
are clipped on a background worker; no World, Profile or actor reference enters
that worker. A bounded native cache reuses resolved local geometry across editor,
PIE and repeated Show requests only when exact source/Layer snapshots match.
Legacy uncached previews use the same global grid and resolve disjoint 32-by-32-cell tiles,
starting near the captured view. Every tile resolves all competing Layers before
immediate background publication; neither world waits for whole-document clipping.
The first occupied tile emits a small 8-by-8-cell region before its remainder,
with no duplicated cells or provisional colors.
Distance affects ordering, never coverage. Legacy warmed tiles copy/publish individually.
The saved editor cache instead exports one ready document without spatial clipping;
component/floor-fitting publication retains its soft budgets.
Unfinished editor builds cancel during PIE to avoid delaying the active World's
queue, then restart on return; completed editor caches remain.
PIE floor fitting remains world-specific. Editor previews also prepare native
mesh chunks there and register within a soft 2 ms / 16-chunk safety budget.
Core ticker advancement is independent of viewport motion, with explicit redraw
on publication and following frames to cover deferred render-state changes.
PIE prepares the projection hash capacity there,
then fits and publishes bounded chunks on the game thread. Show activation and
viewport Render never synchronously resolve the document. Discovery cannot spend
the floor-fitting budget.
Loaded documents share that budget through resumable round-robin scheduling,
so fitting/publication of a large first document cannot monopolize other ready documents.
Fitting and chunk publication keep independent scheduling positions.
Completed meshes need no further floor queries. Teardown cancels pending jobs
and unpublished chunks as well as Actors. Normal toggles never wait for workers;
module unload drains Show's registry/pool and the owned two-thread Edit computation/
retirement pool, then drains render commands before unloading code.

Interactive Edit opens a resident display: an owned native job builds the authoring
index first, validates saved exact polygons or resolves legacy source, then prepares
one complete document with shared geometry and bounds. All document components
install in one editor/scene update; no per-frame Tile cursor publishes the initial
Edit load. The internal 32-cell regions partition later edits, like Modeling's
render decomposition; they are not the initial-load schedule. Show/PIE retain their
existing publication/floor-fitting budgets and the Show/Edit lifecycle is unchanged.

Brush/Erase during opening retain that job. Input waits for its early native index,
including empty source, then mutates source in FIFO order. A separate fixed-grid
worker resolves complete touched regions from current source for prompt feedback,
including old neighboring patches and Erase holes. The original base installation
preserves every touched region instead of overwriting it with old geometry. Exact
FIFO deltas wait for the original complete coverage cache, then continue from it;
they never start a second full-source rebuild just because opening is unfinished.
The final base index cannot replace the already incrementally edited early index.
Undo/Discard/structural replacement and teardown cancel both opening jobs; canceled
native storage retires off-thread. ResidentLoadingAndBrush covers this interleaving.

Interactive Edit prepares complete affected render regions in the coverage worker.
Prepared-preview jobs take at most eight waiting coverage inputs. Every exact
coverage operation executes in order, but a region is assembled only after its
last update in that owned batch; separate regions can publish earlier. Full
rebuild batches publish their latest complete document. This removes obsolete
display assembly while retaining progress through long held-stroke backlogs.
Regional snapshots filter eligible triangles against complete dirty cells before
allocating/copying source; coarse block membership alone does not require a copy.
Native workers also prepare immutable vertex/index buffers and their bounds;
publication retains existing geometry for exactly identical buffers/bounds.
GPU capacity survives topology changes; growth recreates resources. Color changes
update material parameters. Name/Profile/Channel reuse exact geometry; enabled/
ordering changes invalidate coverage. Metadata revisions share immutable geometric
checkpoints with separate exact colors, recorded after property transactions finish.
Shape drags combine immediate planar feedback with budgeted temporary surface
projection after the authoritative document display is ready. Separate footprints
avoid processing the empty gap; complete edge-cell candidates retain neighbors.
Neither temporary preview enters source, Undo
or Save data; final release uses the budgeted exact Shape task. Consecutive pending
strokes retain FIFO and separate Undo steps without flushing the next press.
All stationary editor viewports redraw during progress. Initial shared bounds are
computed by native workers; proxy vertex copying and resource initialization run on
the render thread. Region-row cleanup uses direct keys instead of scanning all
components per region. UObject snapshots, initial component creation, GPU upload,
individual queries and legacy coverage/history misses still require profiling.

Erase subtracts a bounded circular prism from the active Layer's triangles,
interpolating fragment heights and preserving Shape ownership. Only cut triangles
are replaced; shared/untouched vertices and Shape controls stay in place. A safe
brush-space disk inside the prism's 32-gon apothem, together with its depth bound,
allows fully contained triangles to be removed without per-plane splitting;
boundary triangles retain exact clipping. Empty indexed regions skip the extra
native stroke rollback snapshot. Completed immutable coverage inputs may start
and publish while the next source cut is unfinished; that partial source is never
captured or inspected by the coverage worker. Source and mixed-operation FIFO,
stroke Undo identity and historical checkpoint guards remain intact. Save
compacts unreferenced vertices left by interactive cuts. A Shape retains
affected erase stamps in document-local coordinates; rebuilding its controls
reapplies these cuts at their authored locations. Delete cancels queued replacements
for the selected Shape identity, removes its source and publishes affected regions.
Neither operation affects triangles owned by other Layers. Shape metadata
is editor-only; runtime still queries the baked triangles with Layer indices.

Authoring triangles and runtime triangles are separate serialized fields.
Runtime geometry derives from authoring data, retaining source vertex sharing
through index remapping rather than expanding three vertices per triangle.
The existing serialized field layout and exact triangle positions/order persist.
Metadata updates with unchanged geometry/GUID rows reuse cooked geometry and BVH.
A disposable local-space
BVH is prepared at load, before BeginPlay registration, after source rebuilds,
and after storage actor Undo/Redo. Query traverses bounding boxes before exact
triangle tests, first finding the nearest surface and then collecting its
tolerance-band Layers.
BVH traversal uses preorder escape indices and allocates no traversal stack.
Construction selects each median without fully sorting every subtree; cached
triangle bounds and the triangle-ID tie-break preserve balanced partitions.
Standalone data
without an index retains linear query; geometry edits must explicitly rebuild
the index. Constrained simplification remains a replaceable bake optimization.

## 16. Hard Invariants

- Context stack position matters. `EnsureContext` may reorder entries.
- Base context is never popped.
- Inter-context blends use captured tree snapshots, not live director recursion.
- Evaluation tree transition nodes are pose-only.
- Context names never identify deferred destruction; camera retirement follows
  the final evaluation-leaf owner, including captured and resumed paths.
- Actor/Object reads never reconstruct references from raw byte snapshots.
- Modifier value transitions never create Evaluation Tree nodes or own camera
  lifecycle.
- In-place Modifier binding state cannot be discarded until exit restores the
  current lower layer and unregisters node ownership. Null and zero-duration
  exits still release during the next normal node evaluation.
- In-place Modifier transition ownership is property-local. Simultaneous
  Enter, Replace, and Exit bindings may use different assets and clocks.
- Node Type Modifier selection is property-local. Disjoint properties on one
  exact node class may have different effective assets; overlapping properties
  still resolve by asset priority and registration order.
- Custom Modifier callbacks remain whole-node winners because arbitrary
  Blueprint side effects cannot be safely composed with other Modifier entries.
  Only their changed non-wired pin-backed fields acquire one-shot pin ownership.
- Existing Modifier assets default to `ReactivateCamera`; in-place mutation is
  explicit opt-in.
- Patch overlays run after tree evaluation.
- Bulk Patch cleanup does not depend on public handle lifetime.
- Synchronous callbacks cannot invalidate an evaluation pass's owned objects or
  make its cleanup operate on a different instance through a stale index.
- Runtime asset data is cooked truth; `EditorGraph` is editor-only persisted
  visual state re-hydrated from `NodeTemplates` via persistent `TemplateGuid`.
- Runtime data-block slot shape and byte bounds must both be valid.
- Generic POD Struct parameters retain their source UScriptStruct and require an
  exact match with the destination type. Equal byte sizes are not compatibility.
- Hot paths must not allocate without a clear reason.
- UObject member fields / UPROPERTY references use `TObjectPtr`.
- New runtime logs use `LogComposableCameraSystem`.
- Mesh authoring data is durable source. Simplified/runtime surface data must
  never become the source for the next edit.
- Mesh surface vertices are storage-actor local. Do not bake world-space
  Level Instance transforms into the document.
- One Mesh Profile dispatches exactly one effect family. Unselected serialized
  configuration cannot contribute effects.
- Mesh Action/Patch cleanup uses exact owned instances, never class or asset
  identity; natural expiry never causes repeated entry.
- Pending Mesh Profile loads must revalidate current membership before entry.
- Mesh membership is caller-driven. Query never applies effects; only explicit
  Update enters Layers. Valid business GroundHit anchors coverage and a bounded
  height interval. Missing ground never searches lower painted floors. Every
  returned Layer reports its own saved intersection; no SurfaceId is added.
- Mesh query acceleration is disposable and never built inside a query.
- Every Mesh Camera Layer owns a separate temporary Context. A Layer exit
  pops only that Context; lower Mesh and external gameplay Contexts remain
  intact.
- Every `UObject` owner of `FComposableCameraEvaluator` (`UComposableCameraInstance`,
  `PatchInstance`, `LevelSequenceComponent`, `MixingCameraNode`, `PathGuidedTransition`)
  must forward `Evaluator->AddReferencedObjects(Collector)` in its `AddReferencedObjects`
  hook; runtime camera, patch, Sequencer, mixing, and spline evaluation must never call
  `World->SpawnActor<AComposableCameraCameraBase>`.
- Command-line UBT / editor / automation test runs are not part of Codex
  verification for this project. Compile and automation run inside Rider or
  Visual Studio.

## 17. Document Map

- Runtime design: this file.
- Implementation techniques: `TechDoc.md`.
- Editor graph and tools: `EditorDesignDoc.md`.
- Shot authoring and solver: `ShotBasedKeyframing.md`.
- Worked flows: `ExecutionFlowExamples.md`.
- Packaging incident notes: `FabUnityBuildTroubleshooting.md`.
