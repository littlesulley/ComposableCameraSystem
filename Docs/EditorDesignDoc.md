# ComposableCameraSystem Editor Design

Updated: 2026-12-08

Editor architecture of the UE 5.6 `ComposableCameraSystemEditor` and `ComposableCameraSystemUncookedOnly` modules.
Runtime architecture lives in `DesignDoc.md`; implementation idioms and gotchas live in `TechDoc.md`.

---

## 1. Module Scope & Boundaries

- **`ComposableCameraSystemEditor` (`Editor`)**:
  - `UComposableCameraTypeAsset` & `UComposableCameraPatchTypeAsset` visual graph editors (`UEdGraph` + `FAssetEditorToolkit`), custom `SGraphNode` / pin widgets, Live Edit, Runtime Debug/Previewer tabs.
  - Sequencer track editors (`InstanceTrack`, `InstanceParameterTrack`, `PatchTrack`) and Shot Editor nomad tab (`SShotEditorRoot`, `SShotEditorAuthoringPanel`, `SShotEditorViewport`).
  - Mesh Camera Layer authoring mode (`FComposableCameraMeshLayerEdMode`), preview mode (`FComposableCameraMeshLayerPreviewEdMode`), and toolkit.
  - Property customizations (`ParameterTableRow`, `InternalVariable`, `MeshProfile`, `TargetInfo`, `TypeAssetReference`, `NodeGraphNodeDetails`), factories, asset actions, and Rewind Debugger trace extension.
- **`ComposableCameraSystemUncookedOnly` (`UncookedOnly`)**:
  - Blueprint `UK2Node` dynamic-parameter nodes (`UK2Node_ComposableCameraParameterizedBase` + concrete subclasses) and pin-type / graph-panel pin helpers needed in PIE/Blueprint compilation but stripped from Shipping builds.
- Not a Blueprint graph: `UComposableCameraNodeGraph` is a bespoke `UEdGraph` with its own schema, nodes, and sync pipeline.

---

## 2. Type Asset Editor & Toolkit

`FComposableCameraTypeAssetEditorToolkit` (split across `ComposableCameraTypeAssetEditorToolkit.cpp`, `ComposableCameraTypeAssetEditorToolkitCommands.cpp`, and `ComposableCameraTypeAssetEditorToolkitDebug.cpp`) hosts five dockable tabs:
1. **Graph Editor** (`SGraphEditor` over `UComposableCameraNodeGraph`).
2. **Details** (selected node/asset properties; defers selection swap safely via ticker).
3. **Build Messages** (clickable diagnostics jumping to offending graph nodes).
4. **Runtime Debug** (`SComposableCameraRuntimeDebugPanel` inspecting live PIE instance values).
5. **Runtime Previewer** (`SComposableCameraRuntimePreviewer` 3D viewport mirroring live/previewed camera).

Toolbar provides Build, PIE Debug Instance Picker, Live Editing (`FComposableCameraLiveEditSession`), and Open Shot Editor (when a `UComposableCameraCompositionFramingNode` is selected).

---

## 3. Persisted `EditorGraph`, Identity, Comments & Reroutes

### Persistence & Round-Trip
- `UComposableCameraTypeAsset::EditorGraph` is `#if WITH_EDITORONLY_DATA UPROPERTY() TObjectPtr<UEdGraph>` (persisted in editor packages, stripped on cook).
- **Safe Hydration (`HydrateFromTypeAsset`)**:
  - `UComposableCameraNodeGraphNode::TemplateGuid` (`FGuid`) and `bIsComputeNode` are persisted; `NodeTemplate` and `RuntimePinOverrides` remain `Transient` to avoid `DefaultToInstanced` cross-outer export collisions during serialization and copy/paste.
  - On `PostLoad()` / `EnsureEditorGraph()` / `PostEditUndo()`, `HydrateFromTypeAsset()` rebinds every `UComposableCameraNodeGraphNode` to its matching `UComposableCameraTypeAsset::NodeTemplates` / `ComputeNodeTemplates` entry via `NodeTemplateGuids` / `ComputeNodeTemplateGuids` (`EnsureTemplateGuids()` backfills missing GUIDs on `PostLoad` and `PreSave`).
  - Legacy assets with null `EditorGraph` fall back cleanly to `RebuildFromTypeAsset()` without passively dirtying the package.
- **Stable Ordering**: `SyncToTypeAsset()` preserves existing template order by `TemplateGuid` (new nodes append deterministically), replacing fragile `(NodePosY, NodePosX)` spatial sorting.
- **Copy/Paste**: `CopySelectedNodes()` temporarily attaches `CopyPasteNodeTemplate` cargo for `FEdGraphUtilities::ExportNodesToText`, clears cargo immediately afterward, and `PostPasteNode()` assigns a fresh `TemplateGuid`.

### Comments & Reroute Knots
- **Comments**: Native `UEdGraphNode_Comment` persisted inside `EditorGraph`; created via `C` shortcut (`FGraphEditorCommands::CreateComment`) or right-click `"Add Comment..."`, with title edits wired through `OnNodeTitleCommitted`.
- **Reroutes**: `UComposableCameraRerouteGraphNode` (inherits `UEdGraphNode`, overrides `ShouldDrawNodeAsControlPointOnly(0, 1)` and `GetPassThroughPin`) renders with UE's native `SGraphNodeKnot` widget without inheriting `UK2Node`.
  - Created via double-clicking a wire (`OnPinConnectionDoubleCicked(..., const FVector2f&)`) or right-click `"Add Reroute Node..."`.
  - Auto-propagates pin type across chained reroutes (both Data and Exec wires), rejects cycles/mismatches in `UComposableCameraNodeGraphSchema::CanCreateConnection`.
  - `SyncToTypeAsset()` transparently traverses reroute chains (`ResolveSourcePinThroughReroutes`, `CollectTargetPinsThroughReroutes`, `ResolveNextExecNodeThroughReroutes`) so reroutes produce zero runtime cost.

---

## 4. Graph Schema, Pin Editing, & Build Validation

- `UComposableCameraNodeGraph::UComposableCameraNodeGraph()` always initializes `Schema = UComposableCameraNodeGraphSchema::StaticClass()`.
- **Schema Rules (`UComposableCameraNodeGraphSchema`)**:
  - Single outgoing exec chain from `Start -> Nodes -> Output` (and optional `ComputeStart -> ComputeNodes` activation chain).
  - Strict data-pin compatibility: `Float` and `Double` never share a wire (use explicit Math conversion nodes); Object/Actor wires validate reflected class compatibility; struct pins require exact `UScriptStruct*` identity.
  - All context-menu graph mutations (`DeleteNode`, expose/unexpose, comment/reroute creation) wrap edits in `FScopedTransaction`.
- **Sync & Build (`SyncToTypeAsset` -> `UComposableCameraTypeAsset::Build`)**:
  - `SyncToTypeAsset()` compiles graph topology into cooked `NodeTemplates`, `PinConnections`, `FullExecChain`, `NodePinOverrides`, `VariableNodes`, and `ExposedParameters`.
  - `Build()` bumps `EvaluationRevision`, rebuilds `CompiledVariableReads`, runs const `CollectBuildMessages` (shared with `IsDataValid` so validation never mutates revision or resets previews), and invalidates `CachedCompiledLayout`.

---

## 5. Parameters, Internal Variables, & Customizations

- **`FComposableCameraParameterTableRowCustomization`** (DataTable rows & `UComposableCameraMeshProfile`):
  - Reads/writes `FComposableCameraExposedParameterValues::PropertyBag` (`FInstancedPropertyBag`) natively — zero `ExportText`/`ImportText` string round-trips for structs, lossless fallback to legacy `Values` string map on read, clearing migrated legacy keys on write, zero passive package dirtying on open.
- **`FComposableCameraInternalVariableCustomization`**:
  - Edits `FComposableCameraInternalVariable::InitialValueBag` natively; `UComposableCameraTypeAsset::PostLoad()` migrates legacy `InitialValueString` automatically.
- **Details Lifetime Rule**: No Details customization or menu lambda may capture raw `[this]`; always capture `TWeakPtr` / `TWeakObjectPtr` or use `static` callbacks. Never mutate serialized `UObject`s inside `CustomizeChildren` / `CustomizeDetails`.

---

## 6. UncookedOnly K2 Nodes

- `UK2Node_ComposableCameraParameterizedBase` unifies dynamic pin generation, signature reconciliation, and `ExpandNode` bytecode lowering for:
  - `UK2Node_ActivateComposableCamera`
  - `UK2Node_ActivateComposableCameraFromDataTable`
  - `UK2Node_AddCameraPatch`
  - `UK2Node_AddCameraAction`
- `ExpandNode` emits `SetParameterBlock*` calls only for wired or explicitly overridden pins (preserving DataTable row defaults for unwired `bRequired` pins), handles `PC_Byte` enum literals, and namespaces dynamic pins via `ComposableCameraK2ParameterPins::PinName`.
- All K2 nodes guard `!HasAnyFlags(RF_ClassDefaultObject)` before subscribing to `FCoreUObjectDelegates::OnObjectPropertyChanged`.

---

## 7. Sequencer Editor Integration

- Registers track editors for `UMovieSceneComposableCameraInstanceTrack`, `UMovieSceneComposableCameraInstanceParameterTrack`, and `UMovieSceneComposableCameraPatchTrack` (legacy `ShotTrack` / `ShotTrackEditor` / `ShotSectionDetails` are removed).
- `InstanceTrackEditor` owns `UComposableCameraTypeAsset` and `UComposableCameraShotAsset` drag-drop onto Sequencer, managing `AComposableCameraLevelSequenceActor` spawnables/possessables and optional managed Camera Cuts.
- Sequencer evaluation paths never call `LoadSynchronous()`.

---

## 8. Shot Editor

Nomad tab hosting multi-host Shot & Camera Instance authoring (`UComposableCameraShotAsset`, `UComposableCameraCompositionFramingNode`, Sequencer `UMovieSceneComposableCameraInstanceTrack` / sequence drafts):
- **`SShotEditorRoot`** (`SShotEditorRoot.cpp` + `SShotEditorRootMenus.cpp`): Top bar, `LSShotsCombo` (lists all `InstanceTrack`s in the active `LevelSequence`), Recents history menu, Compose/Inspect (`1`/`2`) mode switch, status bar (actionable diagnostics + Free-mode exit Save/Discard/Stay), `FNotifyHook` bridging `IStructureDetailsView` edits cleanly to the host `UObject`.
- **`SShotEditorAuthoringPanel`**: Task-oriented pages (`Create`, `Edit` [Follow/LookAt/Lens/Motion/Subjects], `Sequence`, `Presets`, `Advanced`) with retained native parameter panels (`SShotEditorParameterPanel`), template library picker, and subject binding picker (`SShotEditorSubjectPicker`).
- **`SShotEditorViewport` & `FComposableCameraShotEditorViewportClient`** (split across 4 TUs: `ViewportClient.cpp` lifecycle/tick/reverse-solve, `ViewportProxies.cpp` proxy actors & solver driving, `ViewportOverlay.cpp` 2D Canvas HUD & screen/zone/orbit handles, `ViewportGizmos.cpp` 3D subject guides & drag gestures):
  - Compose (`Drag`) mode drives the viewport from `SolveShot` and allows LMB handle/zone/orbit/subject dragging, mouse-wheel distance adjustment, and Alt+RMB Roll dragging.
  - Inspect (`Free`) mode allows native camera navigation while keeping Roll/FOV/DoF live, plus one-click reverse-solve back to Shot parameters.
  - Drag gestures use `SaveToTransactionBuffer(Host, false)` without `Modify()` mid-drag to avoid Sequencer respawn flashes, committing one `PostEditChangeProperty(ValueSet)` on release.
  - Zero `friend` test backdoors across `SShotEditorRoot`, `SShotEditorAuthoringPanel`, and `FComposableCameraShotEditorViewportClient` (uses narrow public / `#if WITH_DEV_AUTOMATION_TESTS` accessors).

---

## 9. Mesh Camera Layer Tool

- **`FComposableCameraMeshLayerEdMode`** (split across 4 TUs: `EdMode.cpp` lifecycle/input/render/selection, `Document.cpp` storage/undo/save/preview, `Strokes.cpp` budgeted brush/erase projection, `Shapes.cpp` polygon/circle/rect creation & live drag editing + `EdModeInternal.h`):
  - Zero `friend` declarations (down from 20): controller methods are public, internal state is `protected:`, and automation tests derive `FTestableMeshLayerEdMode` in `Private/Tests/ComposableCameraMeshLayerTestHarness.h`.
  - Uses async budgeted stroke/shape/document workers (`FMeshLayerEditPreview`, `FMeshLayerStrokeCoverage`, `FMeshLayerDocumentBuild`) and `TriangulatePreparedOutline` (inclusive ear check safe for concave collinear vertices).
- **`FComposableCameraMeshLayerPreviewEdMode`**: Standalone read-only "Show Mesh Layers" visualization mode suspended while Edit mode is active and restored cleanly on Edit exit.

---

## 10. Runtime Debug & Live Edit From Editor

- **`FComposableCameraLiveEditSession`**: Attaches to a running PIE `UComposableCameraInstance`, lets designers tweak node properties live via `UComposableCameraCameraNodeBase::SetLiveEditProperty` (isolated in `ComposableCameraCameraNodeLiveEdit.cpp`), and either discard or commit (`ApplyToAsset`) back to `NodePinOverrides` on the `UComposableCameraTypeAsset`.
- **`SComposableCameraRuntimeDebugPanel`** / **`SComposableCameraRuntimePreviewer`**: Live read-only inspection of node input/output pins, internal variables, and pose snapshots.
- **Rewind Debugger** (`ComposableCameraRewindDebuggerExtension` / `Track` + `TraceProvider` / `Analyzer`): Visualizes traced CCS evaluation frames on the Rewind Debugger timeline.

---

## 11. Editor Invariants

1. `SyncToTypeAsset` / `HydrateFromTypeAsset` / `RebuildFromTypeAsset` preserve `TemplateGuid` identity and graph structure across save/load and Undo/Redo.
2. Cooked runtime arrays on `UComposableCameraTypeAsset` are authoritative; `EditorGraph` is `#if WITH_EDITORONLY_DATA` with `Transient` `NodeTemplate` pointers.
3. `UComposableCameraNodeGraph` initializes `Schema` in its C++ constructor.
4. Build validation (`IsDataValid`) is strictly read-only (`CollectBuildMessages`) and never mutates `EvaluationRevision` or loads soft assets synchronously.
5. K2 dynamic pins match runtime exposed surfaces and never clobber unwired DataTable row values.
6. Slate/Details delegates and lambdas never capture raw `[this]`, are unbound on teardown, and guard `GLevelEditorModeTools()` with `!IsEngineExitRequested()` during module shutdown.
7. Automation tests use narrow `#if WITH_DEV_AUTOMATION_TESTS` accessors or subclass test harnesses (`FTestable*`) instead of proliferating `friend class F*Test;` backdoors.
