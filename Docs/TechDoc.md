# ComposableCameraSystem Tech Doc

Updated: 2026-12-08

Implementation patterns, module/file map, built-in catalogs, hot-path/Shipping rules, and recurring gotchas across `ComposableCameraSystem`, `ComposableCameraSystemEditor`, and `ComposableCameraSystemUncookedOnly`.

---

## 1. Module & File Map

| Module | Type | Key Subfolders & Modular Splits |
|---|---|---|
| `ComposableCameraSystem` | Runtime | `Core/` (`PlayerCameraManager` split across `PCM.cpp`, `PCMModifiersAndActions.cpp`, `PCMDebug.cpp`; `ContextStack`, `Director`, `EvaluationTree`, `Evaluator`, `Instance`, `CompiledLayout`, `RuntimeDataBlock`, `ParameterBlock`, `ModifierManager`), `DataAssets/` (`TypeAsset` split across `TypeAsset.cpp`, `Compiler.cpp`, `Build.cpp`, `DataBinding.cpp`, `Internal.h`; `ParameterTableRow`, `MeshProfile`, `Shot*`, `Modifier*`, `Transition*`), `Nodes/` (`CameraNodeBase` split across `NodeBase.cpp`, `NodePins.cpp`, `NodeLiveEdit.cpp`; concrete nodes), `Transitions/`, `Modifiers/`, `Actions/`, `Patches/`, `Interpolator/`, `LevelSequence/` (`ExposedBagUtils`, `LevelSequenceComponent`), `MovieScene/` (`InstanceTrack`, `InstanceParameterTrack`, `PatchTrack`), `MeshCamera/`, `Math/` (`ShotSolver`), `Debug/` (`DebugPanel` split across `DebugPanel.cpp`, `StackAndPose.cpp`, `Inspectors.cpp`, `Internal.h` — all `#if !UE_BUILD_SHIPPING`) |
| `ComposableCameraSystemEditor` | Editor | `Editors/` (`NodeGraph`, `NodeGraphNode`, `NodeGraphSchema`, `RerouteGraphNode`, `VariableGraphNode`, `ShotEditor*`, `ShotEditorViewportClient` split across `ViewportClient.cpp`, `ViewportProxies.cpp`, `ViewportOverlay.cpp`, `ViewportGizmos.cpp`), `Toolkits/` (`TypeAssetEditorToolkit` split across `Toolkit.cpp`, `Commands.cpp`, `Debug.cpp`), `Widgets/` (`SShotEditorRoot` split across `Root.cpp`, `RootMenus.cpp`; `SShotEditorAuthoringPanel`, `SShotEditorParameterPanel`, `SShotEditorSubjectPicker`), `MeshCamera/` (`MeshLayerEdMode` split across `EdMode.cpp`, `Document.cpp`, `Strokes.cpp`, `Shapes.cpp`, `Internal.h`; `PreviewEdMode`, `EditPreview`), `Customizations/`, `Sequencer/`, `Factories/`, `AssetTools/`, `RewindDebugger/`, `Tests/` (`ComposableCameraMeshLayerTestHarness.h`) |
| `ComposableCameraSystemUncookedOnly` | UncookedOnly | `K2Node_ComposableCameraParameterizedBase` + concrete `K2Node_*` nodes, `ComposableCameraK2ParameterPins`, `ComposableCameraEdGraphPinTypeUtils`, `SGraphPin*` |

- `ComposableCameraSystem.Build.cs`: `Slate`, `SlateCore`, and `ApplicationCore` live **only** in non-Shipping `PrivateDependencyModuleNames`. Never add them to `PublicDependencyModuleNames`.
- `ComposableCameraSystemEditor.Build.cs`: Privately depends on `UniversalObjectLocator` (required by inline `FMovieSceneBindingReferences::AddBinding` exports) and `GameplayTags` (UE module dependencies are not linker-transitive).

---

## 2. Core Data Structures & Patterns

### 2.1 `FComposableCameraPose` (COW Post-Process)
- Compact core pose struct; **always pass by `const&` / `&`**, never by value.
- Post-process overrides live in `TSharedPtr<FPostProcessSettings>` (`EnsureMutablePostProcessSettings`, `SetPostProcessSettings`, `GetPostProcessSettings`) so cameras without post-process nodes pay zero allocation/copy/blend overhead.
- `TickNode(DeltaTime, CurrentCameraPose, OutCameraPose)` snapshots `CurrentCameraPose` when `&CurrentCameraPose == &OutCameraPose` so in-place callers (`TickNode(dt, Pose, Pose)`) never observe aliasing.

### 2.2 `FComposableCameraCompiledLayout` & `FComposableCameraRuntimeDataBlock`
- `UComposableCameraTypeAsset::GetCompiledLayout()` caches an immutable `FComposableCameraCompiledLayout` keyed by `EvaluationRevision` / authoring fingerprint:
  - Pre-baked `SeedStorageWithVariables`, `SeedStructSlotsWithVariables`, `SeedObjectRefsWithVariables` -> `InstantiateCompiledDataBlock()` copies initial memory with zero string parsing.
  - Per-node `PinCopyOps` (`SrcOffset -> BackingProperty`) resolve wired > exposed > override inputs in one flat loop (no runtime `TMap` lookup or mutex lock on the fast path; `UComposableCameraCameraNodeBase::bHasCompiledPinSlices` gates fast-path use so standalone test nodes without compiled slices fall back cleanly).
  - Pure math nodes (`ScalarMath`, `VectorMath`, `FloatToDouble`, `DoubleToFloat`) lower to inline byte-slot ops in `CameraExecSteps` / `ComputeExecSteps`.
- Every byte-slot write validates both `SlotShapes` (exact `EComposableCameraPinType` + `UScriptStruct*` identity; equal byte size is NOT compatibility) and byte bounds. Actor/Object slots use canonical reference tables, never raw byte copies.

### 2.3 `FComposableCameraParameterBlock` & `FInstancedPropertyBag`
- `FComposableCameraParameterValue` uses `TInlineAllocator<64>` to eliminate small-parameter heap allocations.
- `UE::ComposableCameras::ExposedBag` (`ComposableCameraExposedBagUtils.h/.cpp`) converts between `FInstancedPropertyBag`, `FComposableCameraParameterBlock`, and legacy serialized strings (`MatchesPinType`, `CopyBagValueIntoBlock`, `SetBagValueFromString`, `CopyBagValueToString`).
- Note: `FInstancedPropertyBag` is NOT `BlueprintType` — mark `PropertyBag` / `InitialValueBag` `UPROPERTY(EditAnywhere, Category = "...")` (never `BlueprintReadWrite`).

### 2.4 `TVariant` Evaluation Tree & Lifetime Tokens
- `FComposableCameraEvaluationTreeNode::Data` is a `TVariant` of `Leaf`, `InnerTransition`, and `ReferenceLeaf`.
- **Exhaustiveness rule**: Any addition to a `TVariant` must update every `IsType<>` / `GetIndex()` / `Visit()` site across the codebase.
- `FComposableCameraEvaluationCameraLifetime` and `FComposableCameraEvaluationTransitionLifetime` manage deterministic `OnTeardown()` / `OnTransitionRetired()` outside GC.

### 2.5 Native C++ Dispatch Fast-Path & Opt-In Pre/Post Tick
- `UComposableCameraCameraNodeBase` and `UComposableCameraTransitionBase` cache `HasBlueprintImplementedFunction` flags in `PostInitProperties()` so native C++ subclasses invoke `*_Implementation` via direct vtable calls instead of `ProcessEvent`.
- Nodes overriding `OnPreTick` or `OnPostTick` **must** override `WantsPreTick()` / `WantsPostTick()` to return `true`; otherwise `FComposableCameraEvaluator::InitializeNodes()` skips registering them in `PreTickNodes` / `PostTickNodes`.

---

## 3. Built-In Catalog

### 3.1 Camera Nodes (`Public/Nodes/`)
- **Pivot & Placement**: `ReceivePivotActor`, `PivotOffset`, `PivotDamping`, `PivotLookAhead`, `PivotRotate`, `CameraOffset`, `RelativeFixedPose`, `DirectionalMove`, `TwoPointMove`, `Spline`, `Spiral`, `ScreenSpacePivot`, `ScreenSpaceConstraints`, `VolumeConstraint`, `CollisionPush`, `ImpulseResolution`, `ViewTargetProxy`
- **Aim & Rotation**: `ControlRotate`, `AutoRotate`, `LookAt`, `LockOnAimPoint`, `SetRotation` (`RotationConstraints` helper)
- **Lens, Framing & Post-Process**: `FieldOfView`, `Lens`, `Filmback`, `FocusPull`, `HitchcockZoom`, `Exposure`, `Orthographic`, `PostProcess`, `OcclusionFade`, `CompositionFraming`
- **Composition, Math & Compute**: `MixingCamera`, `BlueprintCamera`, `MathNodes` (`ScalarMath`, `VectorMath`, `FloatToDouble`, `DoubleToFloat`), `ComputeNodeBase`, `ComputeDistanceToActor`, `ComputePositionBetweenActors`

### 3.2 Transitions (`Public/Transitions/`)
`Linear`, `Ease`, `Smooth`, `Cubic`, `Inertialized`, `Cylindrical`, `Spline`, `PathGuided`, `CompositionPreserving`, `DynamicDeocclusion`, `ViewTarget`

### 3.3 Actions, Interpolators, Modifiers & Data Assets
- **Actions (`Public/Actions/`)**: `MoveTo`, `RotateTo`, `ResetPitch`
- **Interpolators (`Public/Interpolator/`)**: `IIR`, `SimpleSpring`, `SpringDamper`
- **Modifiers (`Public/Modifiers/`)**: `ModifierBase`, `ModifierRuntimeState`, `ModifierTransition`
- **Data Assets (`Public/DataAssets/`)**: `TypeAsset`, `PatchTypeAsset`, `ActionTypeAsset`, `ModifierDataAsset`, `TransitionDataAsset`, `TransitionTableDataAsset`, `ParameterTableRow`, `ShotAsset`, `ShotTemplateLibrary`, `MeshProfile`

---

## 4. Editor Idioms

- **Persisted `EditorGraph` Hydration**: `UComposableCameraNodeGraphNode::NodeTemplate` & `RuntimePinOverrides` stay `Transient`; `TemplateGuid` persists and rebinds in `HydrateFromTypeAsset()`. Clear `CopyPasteNodeTemplate` immediately after clipboard export.
- **Native Knot Reroutes Without `UK2Node`**: Override `UEdGraphNode::ShouldDrawNodeAsControlPointOnly(0, 1)` + `GetPassThroughPin`, and `UEdGraphSchema::OnPinConnectionDoubleCicked(..., const FVector2f&)`.
- **Flash-Free Drag Transactions**: Interactive viewport/slider drags open `FScopedTransaction` + `SaveToTransactionBuffer(Host, false)` (skipping `Host->Modify()` mid-drag so Sequencer does not respawn actors), then emit one `PostEditChangeProperty(ValueSet)` on release.
- **No `friend` Proliferation**: Use narrow `#if WITH_DEV_AUTOMATION_TESTS` accessors on widgets/viewport clients, or `protected:` state + a test-only subclass harness (`FTestableMeshLayerEdMode` in `Private/Tests/ComposableCameraMeshLayerTestHarness.h`).

---

## 5. Hot-Path & Shipping Isolation Rules

Assume hot: PCM `DoUpdateCamera`, `ContextStack::Evaluate`, `Director::Evaluate`, `EvaluationTree::Evaluate`, node `TickNode`, `PatchManager::Apply`, Sequencer track evaluation, `ShotSolver`, and `MeshWorldSubsystem` queries.
- Zero per-frame heap allocations (`new`, growing `TArray`/`TMap`, `FString::Printf`, `MakeShared`).
- Zero `LoadSynchronous()` in runtime eval, editor `Tick()`, or `MouseMove()`.
- Snapshot mutable callback lists using weak pointers before invoking Blueprint callbacks.
- Wrap all runtime debug HUD/overlay TUs and `UDebugDrawService` hooks in `#if !UE_BUILD_SHIPPING`.
- Guard `Property->HasMetaData(...)` in runtime code with `#if WITH_METADATA`.
- Guard test `.cpp` files with `#if WITH_DEV_AUTOMATION_TESTS`.

---

## 6. Recurring Gotchas

### Runtime & GC
- **Never destroy actors or mutate materials in `BeginDestroy()`**: UE asserts `!IsGarbageCollecting()`. Use `OnTeardown()` / `OnTransitionRetired()` or `!IsGarbageCollecting()` guards.
- **`GetOwningCamera()` can be null**: Inside Patches, Sequencer, `MixingCameraNode` children, and `PathGuidedTransition`, nodes run under `FComposableCameraEvaluator` without a `UComposableCameraInstance`. Use `UComposableCameraCameraNodeBase` helper accessors.
- **`EnsureContext` vs "exists"**: `EnsureContext` must move an existing lower entry to stack top, not just return it.
- **`UComposableCameraContextStack` outer**: Pass a valid non-null `DirectorOuter` (`PCM` or `GetTransientPackage()`) to `NewObject<UComposableCameraDirector>` so headless tests never hit `Object is not packaged`.
- **Same camera reached twice per frame**: Snapshot `ReferenceLeaf` DAGs can visit the same instance twice; advance modifier clocks *after* the per-frame `GFrameCounter` memoization guard.
- **In-place modifier exits are active work**: Never discard pending exit bindings on reconcile; restore lower layer and unregister node pin ownership before normal pin resolution runs.
- **Type-asset tag caches**: Always refresh via `FComposableCameraEvaluator::RefreshCameraTags()` after copying `CameraTags`.
- **Interpolator `Run()` returns an absolute value**, not a delta.
- **Float vs Double wires**: Never share a slot; require explicit conversion nodes.
- **Mesh Layer identity**: Keyed by `(StorageActor, LayerGuid)` so Level Instance copies with identical Layer GUIDs do not collide.

### C++ / IWYU / Unity & Packaging Builds
- **Include what you use (IWYU)**: A `.cpp` may pass local Unity builds while failing non-Unity or Fab/Shipping packaging builds when another TU happened to supply a header or `DECLARE_CYCLE_STAT`. Every `.cpp` must include its matching header first, every header using a type by value must include its defining header, and every `SCOPE_CYCLE_COUNTER(STAT_*)` TU must declare/extern its own stat.
- **`TGuardValue`**: Lives in `Templates/UnrealTemplate.h` (there is no `Misc/GuardValue.h`).
- **LWC math structs**: `FVector` / `FVector2D` / `FRotator` / `FTransform` have no `::StaticStruct()`; use `TBaseStructure<T>::Get()`.
- **Class-key matching (MSVC C4099)**: Forward-declare `FSpawnTabArgs` and `FTransactionObjectEvent` as `class`.
- **Lambda `INDEX_NONE` return (MSVC C3487)**: Give explicit `-> int32` return type when one branch returns `INDEX_NONE`.
- **Explicit headers**: Include `Selection.h` (UnrealEd) for `USelection`, `AnimatedRange.h` (SequencerWidgets) for `ISequencer::GetViewRange()`, `PropertyHandle.h` for `IPropertyHandle`.
- **`TObjectPtr` ternary**: Call `.Get()` instead of mixing `TObjectPtr<T>` and raw `T*` in `?:`.
- **UE5.7 target-only differences** (never added to UE5.6): `UMovieScene::GetBindings()` non-const overload is deprecated (use `const UMovieScene*` / `std::as_const`), `FMovieSceneBinding::GetName()` is removed (use `Scene->GetObjectDisplayName(Guid)`), `UMeshComponent::GetMaterialRelevance` takes `EShaderPlatform` (`GetScene().GetShaderPlatform()`).

### Editor & Automation Tests
- **`UEdGraph` constructor**: Always set `Schema` in C++ constructor (`FNodeTextCache::SetCachedText` crashes if `Schema == nullptr`).
- **Module shutdown**: Guard `GLevelEditorModeTools()` with `!IsEngineExitRequested()`.
- **`SLATE_BEGIN_ARGS` order**: Initializer list order must match declaration order (MSVC C5038).
- **Non-owning `FStructOnScope` into `TArray`**: Clear the Details view before mutating the array, then rebind afterward.
- **Headless Sequencer tests**: Must supply both `Params.SpawnRegister = MakeComposableCameraTestSpawnRegister()` AND a bound delegate `Params.PlaybackContext = MakeComposableCameraTestPlaybackContext(World)` (plain `UObject*` is wiped on `ForceEvaluate()`).
- **Save/load package tests**: Write temporary packages under a mounted path (e.g. `/Game/__CCSTemp*`), not unmounted `UserTempDir()`, and clean up on scope exit.
- **PC/PCM test fixtures**: Any test assigning `PC->PlayerCameraManager = PCM` must call `PCM->InitializeFor(PC)` and clear it on teardown (`Nanite::FSkinningSceneExtension` asserts `check(OwningController)`).
- **Slate prepass in headless tests**: Wrap rootless widgets in `SBox`, call `Invalidate(EInvalidateWidgetReason::Prepass)` + `SlatePrepass()`, and avoid asserting `IsEnabled()` inside `EVisibility::Collapsed` subtrees.
- **Anonymous-namespace test helpers**: Use file-unique names to avoid Unity-build redefinition collisions.
- **Top-level `InputParameters` properties**: Must be declared in `GetPinDeclarations_Implementation` (use `bDefaultAsPin = false` for Details-only fields) to participate in `NodePinOverrides` and LiveEdit `ApplyToAsset`.
- **`TWeakObjectPtr` post-destroy checks**: Use `Get(/*bEvenIfPendingKill=*/true)` when inspecting pending-kill actors/components before GC.

---

## 7. Verification Baseline

- Full `ComposableCameraSystem` automation suite (`-RenderOffScreen`): **398 tests** across Runtime (`Private/Tests/`) and Editor (`ComposableCameraSystemEditor/Private/Tests/`).
- Targets verified: `UE5_6Editor Win64 DebugGame`, `UE5_6 Win64 Shipping`, and `UE5_7Editor Win64 DebugGame` (non-unity adaptive build).
