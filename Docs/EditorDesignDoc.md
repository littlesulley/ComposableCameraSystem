# ComposableCameraSystem Editor Design

Updated: 2026-12-09

Editor architecture of the UE 5.6 `ComposableCameraSystemEditor` and `ComposableCameraSystemUncookedOnly` modules.
Runtime architecture lives in `DesignDoc.md`; implementation idioms and gotchas live in `TechDoc.md`.

---

## 1. Module Scope & Boundaries

- **`ComposableCameraSystemEditor` (`Editor`)**:
  - `UComposableCameraTypeAsset` & `UComposableCameraPatchTypeAsset` visual graph editors (`UEdGraph` + `FAssetEditorToolkit`), custom `SGraphNode` / pin widgets, Live Edit, Runtime Debug/Previewer tabs.
  - Sequencer track editors (`InstanceTrack`, `InstanceParameterTrack`, `PatchTrack`) and Shot Editor nomad tab (`SShotEditorRoot`, `SShotEditorAuthoringPanel`, `SShotEditorViewport`).
  - Mesh Camera Layer authoring mode (`FComposableCameraMeshLayerEdMode`), preview mode (`FComposableCameraMeshLayerPreviewEdMode`), and toolkit.
  - Property customizations (`ParameterTableRow`, `InternalVariable`, `MeshProfile`, `TargetInfo`, `TypeAssetReference`, `NodeGraphNodeDetails`), factories (`TypeAsset`, `PatchTypeAsset`, `ShotAsset`, `MeshProfile`), asset definitions, and Rewind Debugger trace extension.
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
  - On `PostLoad()` / `EnsureEditorGraph()` / `UComposableCameraNodeGraph::PostEditUndo()`, `HydrateFromTypeAsset()` rebinds every `UComposableCameraNodeGraphNode` to its matching `UComposableCameraTypeAsset::NodeTemplates` / `ComputeNodeTemplates` entry via `NodeTemplateGuids` / `ComputeNodeTemplateGuids` (`EnsureTemplateGuids()` backfills missing GUIDs on `PostLoad` and `PreSave`), and `PostEditUndo()` reconstructs node pins and reroute pin types so Undo/Redo of node creation or paste never leaves empty `"Unknown Node"` shells.
  - Legacy assets with null `EditorGraph` fall back cleanly to `RebuildFromTypeAsset()` without passively dirtying the package.
- **Stable Ordering**: `SyncToTypeAsset()` preserves existing template order by `TemplateGuid` (new nodes append deterministically), replacing fragile `(NodePosY, NodePosX)` spatial sorting.
- **Copy/Paste**: `CopySelectedNodes()` temporarily attaches `CopyPasteNodeTemplate` cargo for `FEdGraphUtilities::ExportNodesToText`, clears cargo immediately afterward, and `PostPasteNode()` assigns a fresh `TemplateGuid`.

### Comments & Reroute Knots
- **Comments**: Native `UEdGraphNode_Comment` persisted inside `EditorGraph`; created via `C` shortcut (`FGraphEditorCommands::CreateComment`) or right-click `"Add Comment..."`, with title edits wired through `OnNodeTitleCommitted`.
- **Reroutes**: `UComposableCameraRerouteGraphNode` (inherits `UEdGraphNode`, overrides `ShouldDrawNodeAsControlPointOnly(0, 1)` and `GetPassThroughPin`, supports `NodeComment` editable labels) is explicitly mapped to UE's native `SGraphNodeKnot` control-point dot in `FComposableCameraGraphNodeFactory` (required because UE's default `FNodeFactory` only instantiates `SGraphNodeKnot` for `UK2Node_Knot`).
  - Created centered at `(-21, -12)` via double-clicking a wire (`OnPinConnectionDoubleCicked(..., const FVector2f&)`) or right-click `"Add Reroute Node..."`, and deleted cleanly on Alt+LeftClick via `UComposableCameraNodeGraphSchema::SafeDeleteNodeFromGraph`.
  - `FComposableCameraConnectionDrawingPolicy` colors wires by `Schema->GetPinTypeColor`, flips reversed knot tangents (`ShouldChangeTangentForKnot`), and highlights active exec wires only during live PIE debug sessions (`HasActiveDebugSession`) so offline `Start -> Output` graphs do not pulse green.
  - Auto-propagates pin type across chained reroutes (both Data and Exec wires), rejects cycles/mismatches in `UComposableCameraNodeGraphSchema::CanCreateConnection`.
  - `SyncToTypeAsset()` transparently traverses reroute chains (`ResolveSourcePinThroughReroutes`, `CollectTargetPinsThroughReroutes`, `ResolveNextExecNodeThroughReroutes`) so reroutes produce zero runtime cost.

---

## 4. Graph Schema, Pin Editing, & Build Validation

- `UComposableCameraNodeGraph::UComposableCameraNodeGraph()` always initializes `Schema = UComposableCameraNodeGraphSchema::StaticClass()`.
- **Schema Rules (`UComposableCameraNodeGraphSchema`)**:
  - Single outgoing exec chain from `Start -> Nodes -> Output` (and optional `ComputeStart -> ComputeNodes` activation chain).
  - Strict data-pin compatibility: `Float` and `Double` never share a wire (disallow diagnostic directs authors to `Math: Float To Double` / `Math: Double To Float`); dragging off a typed data pin onto empty canvas filters palette candidates (`BuildCameraNodePaletteActions`, `BuildComputeNodePaletteActions`, `BuildVariablePaletteActions`) to direction-, chain-, and type-compatible nodes/variables and auto-wires the first compatible pin on spawn (`FComposableCameraNodeGraphSchemaAction_NewNode::PerformAction`); right-clicking a data pin offers `"Promote to Internal Variable"`, `"Promote to Exposed Variable"`, and `"Rename Exposed Parameter..."` (`PromotePinToVariable`, `RenameExposedPinParameter`); `FComposableCameraTypeAssetEditorToolkitCommands` binds standard UE `FGraphEditorCommands` layout shortcuts (`Q` `StraightenConnections`, `Shift+W/A/S/D` `AlignNodes*`, `DistributeNodes*`); `PC_Byte` enum pins require exact `UEnum*` match; `PC_Object` wires enforce covariant `SourceClass->IsChildOf(TargetClass)` (disallowing unsafe downcasts); struct pins require exact `UScriptStruct*` identity; `CanCreateConnection` traces across reroutes to reject self-loops, `VarGet -> VarSet` wires, and directed multi-node cycles while keeping `GetVariable -> Reroute -> ComputeNode` chain-agnostic.
  - All context-menu and Details graph mutations wrap `FScopedTransaction` **outer** to `FComposableCameraDetailsRebuildScope` so coalesced `SyncToTypeAsset()` calls execute inside the open transaction.
  - `FComposableCameraTypeAssetEditorToolkit` implements `FEditorUndoClient` (`PostUndo` / `PostRedo`) to reconcile `NodeGraph <-> TypeAsset`, `Build Messages`, and Details after `FTransaction::Apply()` resolves all `UEdGraphPin` references.
- **Sync & Build (`SyncToTypeAsset` -> `UComposableCameraTypeAsset::Build`)**:
  - `SyncToTypeAsset()` compiles graph topology into cooked `NodeTemplates`, `PinConnections`, `FullExecChain`, `NodePinOverrides`, `VariableNodes`, and `ExposedParameters`.
  - `Build()` bumps `EvaluationRevision`, rebuilds `CompiledVariableReads`, runs const `CollectBuildMessages` (shared with `IsDataValid` so validation never mutates revision or resets previews), and invalidates `CachedCompiledLayout`.

---

## 5. Parameters, Internal Variables, & Customizations

- **`FComposableCameraParameterTableRowCustomization`** (DataTable rows & `UComposableCameraMeshProfile`):
  - Reads/writes `FComposableCameraExposedParameterValues::PropertyBag` (`FInstancedPropertyBag`) natively — zero `ExportText`/`ImportText` string round-trips for structs, lossless fallback to legacy `Values` string map on read, clearing migrated legacy keys on write, zero passive package dirtying on open.
  - `FComposableCameraMeshProfileCustomization` also exposes `Patch.bContextScoped` (default `false` -> `PCM::GetGlobalPatchManager()`, `true` -> active `Director::GetPatchManager()`).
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
- `ExpandNode` emits `SetParameterBlock*` calls only for wired, split-modified, or explicitly overridden pins (preserving DataTable row defaults for unwired `bRequired` pins), supports recursive `Split Struct Pin` sub-pin links and defaults (`TransferSplitPinToSetterValue`), lowers unwired unsplit custom `PC_Struct` dynamic pins via `SetParameterBlockStructFromString` (avoiding UE 5.6's `CustomStructureParam` wildcard Blueprint compiler failure), handles `PC_Byte` enum literals, and namespaces dynamic pins via `ComposableCameraK2ParameterPins::PinName`.
- All dynamic-pin K2 nodes override `UK2Node::PreloadRequiredAssets()` to `FLinkerLoad::Preload` + `ConditionalPostLoad()` their bound `TypeAsset` / `PatchTypeAsset` / `DataTable` / `ActionTypeAsset` and instanced template subobjects so `CookCommandlet` Blueprint compilation never observes empty `RF_NeedLoad` stubs, and normalize dynamic pin defaults to `UEdGraphSchema_K2` literal formats (`"%f, %f, %f"` for `FVector`/`FRotator`, `ToString()` for `FTransform`, `ExportText` for `FVector2D`/`FVector4`, `DefaultObject` for `PC_Object`).
- All K2 nodes guard `!HasAnyFlags(RF_ClassDefaultObject)` before subscribing to `FCoreUObjectDelegates::OnObjectPropertyChanged`, implement double-click `JumpToDefinition()` to open the bound `TypeAsset` / `PatchTypeAsset` / `DataTable`, and `UK2Node_ActivateComposableCameraFromDataTable` additionally subscribes to `UDataTable::OnDataTableChanged()` so row edits live-refresh dynamic pins. `ExposePinAsParameter` / `UnexposePinParameter` / `RenameExposedPinParameter` broadcast `OnObjectPropertyChanged` immediately. `UK2Node_PlayCutsceneSequence` exposes distinct `OnFinished` and `OnCancelled` exec output pins and auto-allocates a temporary `"Cutscene"` context when `CutsceneContextName` is left `None`.

---

## 7. Sequencer Editor Integration

- Registers track editors for `UMovieSceneComposableCameraInstanceTrack`, `UMovieSceneComposableCameraInstanceParameterTrack` (grouping `+ Track -> Camera Parameters` into per-node submenus when `> 10` parameters span multiple nodes), and `UMovieSceneComposableCameraPatchTrack` (legacy `ShotTrack` / `ShotTrackEditor` / `ShotSectionDetails` are removed).
- `InstanceTrackEditor` owns `UComposableCameraTypeAsset` and `UComposableCameraShotAsset` drag-drop onto Sequencer, managing `AComposableCameraLevelSequenceActor` spawnables/possessables and optional managed Camera Cuts.
- Sequencer evaluation paths never call `LoadSynchronous()`.

---

## 8. Shot Editor

Nomad tab hosting multi-host Shot & Camera Instance authoring (`UComposableCameraShotAsset`, `UComposableCameraCompositionFramingNode`, Sequencer `UMovieSceneComposableCameraInstanceTrack` / sequence drafts):
- **`SShotEditorRoot`** (`SShotEditorRoot.cpp` + `SShotEditorRootMenus.cpp`): Top bar, `LSShotsCombo` (lists all `InstanceTrack`s in the active `LevelSequence`), Recents history menu, Compose/Inspect (`1`/`2`) mode switch, status bar (actionable diagnostics + Free-mode exit Save/Discard/Stay), `FNotifyHook` bridging `IStructureDetailsView` edits cleanly to the host `UObject`.
- **`SShotEditorAuthoringPanel`**: Task-oriented pages (`Create`, `Edit` [Follow/LookAt/Lens/Motion/Subjects], `Sequence`, `Presets`, `Advanced`) with retained native parameter panels (`SShotEditorParameterPanel`, distinct `Follow screen response` vs `Aim screen response` headings), template library picker, `Quick Frame...` adaptive 8-template generator & `MoveSubjectUp`/`MoveSubjectDown` role reordering on `Subjects`, and subject binding picker (`SShotEditorSubjectPicker`, filtering out managed `bCameraInstanceDriven` output cameras and surfacing `MissingBinding` / `Inactive` warnings on Composition Shots as well as Generic Shots).
- **`SShotEditorViewport` & `FComposableCameraShotEditorViewportClient`** (split across 4 TUs: `ViewportClient.cpp` lifecycle/tick/reverse-solve, `ViewportProxies.cpp` proxy actors & solver driving, `ViewportOverlay.cpp` 2D Canvas HUD & screen/zone/orbit handles with resting 1px Dead/Soft Zone hairline borders, `ViewportGizmos.cpp` 3D subject guides & drag gestures):
  - Compose (`Drag`) mode drives the viewport from `SolveShot` and allows LMB handle/zone/orbit/subject dragging, mouse-wheel distance adjustment, and Alt+RMB Roll dragging.
  - Inspect (`Free`) mode allows native camera navigation while keeping Roll/FOV/DoF live, plus one-click reverse-solve back to Shot parameters.
  - Drag gestures use `SaveToTransactionBuffer(Host, false)` without `Modify()` mid-drag to avoid Sequencer respawn flashes, committing one `PostEditChangeProperty(ValueSet)` on release.
  - Zero `friend` test backdoors across `SShotEditorRoot`, `SShotEditorAuthoringPanel`, and `FComposableCameraShotEditorViewportClient` (uses narrow public / `#if WITH_DEV_AUTOMATION_TESTS` accessors).

---

## 9. Mesh Camera Layer Tool

- **`FComposableCameraMeshLayerEdMode`** (split across 4 TUs: `EdMode.cpp` lifecycle/input/render/selection, `Document.cpp` storage/undo/save/preview, `Strokes.cpp` budgeted brush/erase projection, `Shapes.cpp` polygon/circle/rect creation & live drag editing + `EdModeInternal.h`):
  - Zero `friend` declarations (down from 20): controller methods are public, internal state is `protected:`, and automation tests derive `FTestableMeshLayerEdMode` in `Private/Tests/ComposableCameraMeshLayerTestHarness.h`.
  - Uses async budgeted stroke/shape/document workers (`FMeshLayerEditPreview`, `FMeshLayerStrokeCoverage` with regional first-publish before background checkpoint splicing, `FMeshLayerDocumentBuild`, and preemptive `AdvanceLiveShapePreview` retaining live projected tiles seamlessly across shape-commit release), `TriangulatePreparedOutline` (inclusive ear check safe for concave collinear vertices), co-translates `Shape.Erasures` on whole-shape drags + prunes disjoint/superseded `Shape.Erasures` on shape rebuild (`ReplayAndPruneShapeErasures`) + exposes `"Clear Shape Erasures"`, skips disabled layers during saved preview load (`LoadEditorPreview`), serializes `FComposableCameraMeshSurfaceEditorPreview` via a compact binary custom serializer (`CompactBinaryPreview`, GUID palette deduplication, exact 64-bit `FVector` preservation), provides an interactive `Probe` tool mode (`EvaluateProbeAtWorldHit` + 3D tolerance gizmo + live matched/rejected layer diagnostic readout without entering PIE), tracks `IndexedRevision` + `Target Level` indicator across streaming level switches, and supports per-layer `ParameterOverrides`.
- **`FComposableCameraMeshLayerPreviewEdMode`**: Standalone read-only "Show Mesh Layers" visualization mode suspended while Edit mode is active and restored cleanly on Edit exit.

---

## 10. Runtime Debug & Live Edit From Editor

- **`FComposableCameraLiveEditSession` & `SComposableCameraLiveEditPanel`**: Attaches to a running PIE `UComposableCameraInstance`, renders an exec-only node-selector chain (`NodeChainGraph->bEditable = false`; graph topology is intentionally read-only in Live Edit and authored in the Type Asset Editor), provides an `"Open Asset"` button (`UAssetEditorSubsystem::OpenEditorForAsset`, remaining usable after PIE ends via `LastBoundSourceAsset`), lets designers tweak node properties live via `UComposableCameraCameraNodeBase::SetLiveEditProperty` (isolated in `ComposableCameraCameraNodeLiveEdit.cpp`), and either discard (`Reset Trial`) or commit (`ApplyToAsset`) back to `NodePinOverrides` on the `UComposableCameraTypeAsset`. Auto-binds a single active PIE camera on open/`PostPIEStarted` and auto-rebinds same-`TypeAsset` replacement instances when a camera reactivates mid-PIE without uncommitted trial changes.
- **`SComposableCameraRuntimeDebugPanel`** / **`SComposableCameraRuntimePreviewer`**: Live read-only inspection of node input/output pins, internal variables, and pose snapshots.
- **Rewind Debugger** (`ComposableCameraRewindDebuggerExtension` / `Track` + `TraceProvider` / `Analyzer`): Renders color-coded Context / CameraType segment bars, `[S<Depth>]` ContextStack depth badges, and overlaid Transition blend-weight `[0..1]` curves on the Rewind Debugger timeline (`GetTimelineViewInternal`), a scrubbed frame state inspector (`GetDetailsViewInternal`), and 3D world gizmo replay.

---

## 11. Editor Invariants

1. `SyncToTypeAsset` / `HydrateFromTypeAsset` / `RebuildFromTypeAsset` preserve `TemplateGuid` identity and graph structure across save/load and Undo/Redo.
2. Cooked runtime arrays on `UComposableCameraTypeAsset` are authoritative; `EditorGraph` is `#if WITH_EDITORONLY_DATA` with `Transient` `NodeTemplate` pointers.
3. `UComposableCameraNodeGraph` initializes `Schema` in its C++ constructor.
4. Build validation (`IsDataValid`) is strictly read-only (`CollectBuildMessages`) and never mutates `EvaluationRevision` or loads soft assets synchronously.
5. K2 dynamic pins match runtime exposed surfaces and never clobber unwired DataTable row values.
6. Slate/Details delegates and lambdas never capture raw `[this]`, are unbound on teardown, and guard `GLevelEditorModeTools()` with `!IsEngineExitRequested()` during module shutdown.
7. Automation tests use narrow `#if WITH_DEV_AUTOMATION_TESTS` accessors or subclass test harnesses (`FTestable*`) instead of proliferating `friend class F*Test;` backdoors.
