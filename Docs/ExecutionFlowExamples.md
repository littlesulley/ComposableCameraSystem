# ComposableCameraSystem Execution Flow Examples

Updated: 2026-12-13

Concise end-to-end traces of the primary runtime and editor control flows.

---

## 1. Gameplay TypeAsset Activation (Zero Actor Spawns)

```text
Blueprint K2Node_ActivateComposableCamera (or C++ PCM::ActivateNewCameraFromTypeAsset)
 -> Builds FComposableCameraParameterBlock (wired/overridden pins only; TInlineAllocator<64>)
 -> PCM::ActivateNewCameraFromTypeAsset(TypeAsset, Transition, ContextName, Params)
 -> ContextStack::EnsureContext(ContextName)        // ensures exists AND at stack top
 -> Director::ActivateNewCameraFromTypeAsset(...)
    1. Creates lightweight UComposableCameraInstance owning FComposableCameraEvaluator
    2. TypeAsset::InstantiateCompiledDataBlock(DataBlock, Params, &CompiledLayout)
       - Copies pre-baked SeedStorageWithVariables (zero string parsing)
       - Writes caller Params into exact-shape validated byte/struct/object slots
    3. Evaluator::BuildFromTypeAsset(...)
       - Builds native evaluators in the arena from shared templates. Legacy nodes use instance-owned UObjects.
       - Applies Delegate bindings & node-template Modifiers (once, pre-init)
       - Runs ComputeFullExecChain once (if authored)
       - Runs InitializeNodes() once; collects WantsPreTick()/WantsPostTick() slices
    4. If preserving pose, transfer matching top-level pivot histories from the active source before replacing a leaf.
    5. EvaluationTree::OnActivateNewCamera(Instance, Transition)
       - Wraps previous root + new Leaf in InnerTransition (or replaces root if instant)
 -> Next DoUpdateCamera(DeltaTime):
    - ContextStack::EvaluateInto(DeltaTime, OutPose) -> Director::EvaluateInto -> EvaluationTree::EvaluateInto (zero intermediate pose copies; preserves the engine ViewTarget on startup and after returning to an empty base)
    - Evaluator::Tick(DeltaTime): PerFrameVariableResetOps -> PreTickNodes -> CameraExecSteps (PinCopyOps -> TickNode -> SetVariable) -> PostTickNodes
    - Director PatchManager::Apply -> PCM Global PatchManager::Apply
    - PopulateCameraViewFromCameraPose -> FillCameraCache (copies FPostProcessSettings only when bLastDesiredViewHadPostProcess)
    - Dispatch queued events at the end of the outermost PCM update
```

For example, wire Receive Pivot Actor → Pivot Damping → Pivot Look Ahead in both Walk and Run. Give both damping nodes the key `Follow` and both prediction nodes the key `Predict`. Switching from Walk to Run copies history before Walk can retire. Run checks the target on its first tick. A different pawn starts fresh.

For a local choice inside Run, wire a Bool to Conditional Sub-Graph. Assign an airborne asset on True and leave False empty. The first true tick runs the prebuilt child. Switching to false stops it and passes the input pose through. The next true tick resumes that same child.

---

## 2. Push Cinematic Context & Pop Back (Snapshot `ReferenceLeaf` DAG)

```text
1. Gameplay is active on stack [Base("Gameplay")].
2. Push Cutscene (explicit ContextName or PushTemporaryCameraContext("Cutscene")):
   - ContextStack::EnsureContext / PushTemporaryContext captures Base Director's TreeRoot as SnapshotRoot (COW via CloneFrozenSubtree) + Base Director's SourcePatchManager.
   - Cutscene Director installs InnerTransition(ReferenceLeaf(SnapshotRoot, SourcePatchManager), NewCutsceneLeaf). An empty root or a retired destination inside the live snapshot cuts to TargetPose. For SnapshotRoot = (A -> B), retiring A still permits blending from B. A cached frozen pose remains usable. Event installation, evaluation and pruning share this check.
   - Both Gameplay's live cameras (+ live SourcePatchManager while unfrozen) and Cutscene evaluate during the blend (memoized by GFrameCounter).
   - Once blend finishes, CollapseFinishedTransitions prunes ReferenceLeaf without destroying Gameplay cameras.
   - Gameplay stays suspended underneath on the stack.
3. Pop Cutscene (explicit PopCameraContext or Auto-Pop):
   - ContextStack captures Cutscene's TreeRoot + SourcePatchManager as SnapshotRoot (deferring Cutscene DestroyAllPatches until both RetiredRoot and the source snapshot token expire, including when an inner blend replaces the captured root), pops Cutscene off top, restores Gameplay to top.
   - Gameplay Director blends from ReferenceLeaf(CutsceneSnapshot) back to its preserved Gameplay camera.
   - When Cutscene blend completes, the last FComposableCameraEvaluationCameraLifetime ref drops -> Cutscene nodes run OnTeardown() deterministically outside GC.
```

The push and pop blends have independent transition IDs. Bind the three transition delegates on the cutscene instance returned by activation. It receives the push as `Target` and the pop as `Source`. The PCM receives each event once with role `Manager`. A new blend installed by a listener waits for the next outer update even if the listener invokes another camera update immediately.

---

## 3. Runtime Camera Patch & Callback-Safe Expiration

```text
1. AddCameraPatch(PatchTypeAsset, ActivateParams, Layer)
   - Creates UComposableCameraPatchInstance owning FComposableCameraEvaluator (0 SpawnActor).
   - For single-instance policies, reserve the asset during synchronous initialization or restart. Drop a recursive activation of that asset on this manager. Release the reservation on return or teardown.
   - Hold the evaluator through Initialize and BeginPlay. If DestroyAll runs here, discard this activation.
   - On RestartExisting, verify the same evaluator is still active after ResetState before BeginPlay.
   - Seeds DataBlock from compiled layout + params; starts FComposableCameraPatchEnvelope (BlendIn).
   - For Add World Camera Patch, two accepted local players produce Affected Players = 2. Save Patch Handles to keep both handles for later. Ignored and out-of-range players have no entry.
2. Each frame (after EvaluationTree::Evaluate):
   - Director::PatchManager::Apply(DeltaTime, InOutPose) -> PCM::GlobalPatchManager::Apply(DeltaTime, InOutPose).
   - Active patches advance the envelope and check expiration. World patches sample distance from the incoming global camera pose before composing any global layer.
   - With inner 100 cm, outer 500 cm and linear falloff, a listener at 300 cm receives half scale. At 500 cm the contribution stops. Returning to 100 cm before expiration restores full scale without a second trigger.
   - The evaluator receives the running pose and blends by effective alpha when scale is positive. The panel separates envelope alpha from the distance factor.
3. Expiration:
   - Pass the saved array to Expire World Camera Patch, even after moving out of range. A negative Exit Duration Override uses each authored fade. Zero stops contribution immediately. To stop one listener, pass its handle to Expire Camera Patch.
   - Apply sweeps the expired instances. Another AllowMultiple emission of the same asset stays active.
   - Expired instances are collected into a snapshotted list of weak refs BEFORE firing Blueprint callbacks.
   - Removing/adding patches inside a callback cannot corrupt iteration or touch a different instance via stale indices.
```

---

## 4. Sequencer `InstanceTrack` & `PatchTrack` Evaluation

```text
1. Sequencer evaluates UMovieSceneComposableCameraInstanceTrack at playhead T:
   - Scheduling phase: UMovieSceneComposableCameraInstanceTrackInstance binds/updates UComposableCameraLevelSequenceComponent
     (hosting FComposableCameraEvaluator), samples keyframed FInstancedPropertyBag overrides from
     UMovieSceneComposableCameraInstanceParameterTrack into FComposableCameraParameterBlock, and UMovieSceneComposableCameraPatchTrack
     stages post-tree Sequencer patch overlays (zero LoadSynchronous, zero Actor respawn).
   - Finalization phase (ESystemPhase::Finalization — UMovieSceneComposableCameraInstanceFinalizationSystem):
     Runs AFTER component transforms, deferred movement flushes, skeletal animation, and track instances finish,
     eliminating Frame-0 origin reads and 1-frame scrub lag on bound subjects/bones.
   - For composition shots, UComposableCameraCompositionFramingNode runs FComposableCameraShotSolver
     with resolved Sequencer subject bindings (FMovieSceneObjectBindingID).
   - Keep a local shared reference through node callbacks. Re-fetch each overlay by section and compare its evaluator before applying the result.
   - After OnTeardown, retained legacy nodes lose evaluator and DataBlock pointers. A cancelled FirstTick does not dispatch the main Tick.
   - If a callback unregisters the component, skip subsequent torn-down nodes and discard this pose.
   - Scrubbing/seeking calls Evaluator.ResetState() + re-seeds SeedStorage cleanly.
```

---

## 5. TypeAsset Editor Open / Edit / Reroute / Comment / Save Round-Trip

```text
1. Open UComposableCameraTypeAsset:
   - PostLoad() migrates any legacy InternalVariable::InitialValueString -> InitialValueBag and runs EnsureTemplateGuids().
   - Toolkit::EnsureEditorGraph():
     - If persisted EditorGraph exists -> HydrateFromTypeAsset() rebinds every UComposableCameraNodeGraphNode's
       Transient NodeTemplate via TemplateGuid (preserving comments, reroutes, and node positions without dirtying).
     - If legacy asset has null EditorGraph -> falls back to RebuildFromTypeAsset().
2. Authoring edits:
   - Press C / RMB -> adds persisted UEdGraphNode_Comment inside FScopedTransaction.
   - Double-click wire / RMB -> splits wire with UComposableCameraRerouteGraphNode (native SGraphNodeKnot).
   - Copy/Paste -> exports CopyPasteNodeTemplate cargo, clears cargo immediately, import runs PostPasteNode() once for TemplateGuid. FinalizePastedNodes assigns fresh NodeGuid values and retains VariableGuid links.
3. Sync & Save:
   - SyncToTypeAsset() preserves template order by TemplateGuid, transparently traverses reroute chains into cooked
     PinConnections / FullExecChain / VariableNodes, then calls TypeAsset::Build().
   - Build Messages and node badges include wiring warnings. UE save validation omits those warnings and still reports invalid inputs without defaults and other errors.
   - PreSave() ensures GUIDs & CompiledVariableReads; Cook strips EditorGraph and VariableNodes (#if WITH_EDITORONLY_DATA).
```

---

## 6. In-Place Modifier Value Transition (Property-Local State Machine)

```text
1. PCM::AddModifier(ModifierAsset with ApplyMode = ModifyInPlace):
   - ModifierManager evaluates TagQuery against running camera's CameraTags and resolves winners per (ExactNodeClass, PropertyName).
   - Reconcile creates/updates FComposableCameraModifierRuntimeState entry:
     - Backs up ONLY the target property's raw bytes (no DuplicateObject).
     - Registers in-place pin override ownership on the target node if pin-backed.
2. Each frame (after camera GFrameCounter memoization guard):
   - Advances per-property transition clock (Enter / Replace / Exit independently).
   - Interpolates backed-up source bytes -> target modifier value and writes via cached FProperty binding.
3. PCM::RemoveModifier(ModifierAsset):
   - Transitions entry to Exit phase (never discarded prematurely).
   - Once Exit finishes (including zero-duration exits on next tick), restores lower-layer value and unregisters node pin ownership so normal pin wiring resumes.
```

---

## 7. Mesh Camera Layer Authoring & Runtime BVH Trigger

```text
1. Authoring (FComposableCameraMeshLayerEdMode):
   - Designer paints brushes, draws shapes, or uses Probe mode (live non-PIE tolerance gizmo + layer match diagnostics)
     onto level geometry; strokes/shapes project asynchronously into storage-actor-local authoring triangles (durable source)
     on AComposableCameraMeshSurfaceStorageActor, while shape rebuilds prune disjoint or superseded Shape.Erasures.
   - When leaving a locked level with pending edits, move the working layers and geometry into transient mode storage. Restore them on return only for the same actor and revision. Keep the actor baseline for Discard. Unlock before applying.
   - Save prunes degenerate/duplicate runtime triangles + serializes compact binary EditorPreview (GUID palette deduplication);
     Discard restores SavedDocument.
2. Runtime (UComposableCameraMeshWorldSubsystem — caller-driven or zero-code UComposableCameraMeshLayerComponent):
   - Query(GroundHit, Params): read-only exact saved-triangle check at GroundHit.ImpactPoint XY within GroundZ +/- SurfaceTolerance
     (never triggers effects or builds acceleration on query).
   - Update(PlayerController, GroundHit, Params) (or UComposableCameraMeshLayerComponent ticking PostPhysics):
     - Computes active (StorageActor, LayerGuid) membership with Z hysteresis (ExitSurfaceTolerance) and XY edge hysteresis (XYHysteresisMargin),
       sorted deterministically by (Priority desc, LayerOrder asc, Package, Actor, LayerId).
     - Loads UComposableCameraMeshProfile asynchronously; revalidates membership before entering.
     - Dispatches the profile's selected effect family: CameraType temporary Contexts insert in strict priority order (InsertBelowContextName);
       Patch profiles attach to PCM GlobalPatchManager by default (bContextScoped opt-in); Modifier and Action track exact owned instances.
     - On exit, pops ONLY that Layer's temporary Context (honoring ExitTransitionOverride) / removes exact owned Patch/Modifier/Action instances.
```

---

## 8. PIE Live-Edit Trial To Asset Default

```text
1. Designer enters PIE and opens TypeAsset Editor -> picks live UComposableCameraInstance in toolbar -> clicks Live Edit.
2. Editing a node property calls UComposableCameraCameraNodeBase::SetLiveEditProperty(...) (ComposableCameraCameraNodeLiveEdit.cpp),
   swapping live preview values on the PIE instance without mutating the asset.
3. Click Apply to Asset:
   - Writes modified values into NodePinOverrides on UComposableCameraTypeAsset (for declared InputParameters pins),
     syncs graph, and bumps EvaluationRevision.
4. End PIE / Discard restores original PIE state and detaches FComposableCameraLiveEditSession cleanly.
```
