# ComposableCameraSystem Editor Design

Updated: 2026-12-13

Editor architecture of the UE 5.6 `ComposableCameraSystemEditor` and `ComposableCameraSystemUncookedOnly` modules.
Runtime architecture lives in `DesignDoc.md`; implementation idioms and gotchas live in `TechDoc.md`.

---

## 1. Module Scope & Boundaries

- **`ComposableCameraSystemEditor` (`Editor`)**:
  - Keep graph, styling, toolkit and Details headers independently includable. The runtime asset forward declares `UEdGraph` for the editor-only persisted graph. Editor includes provide the concrete types for pin access and widget construction.
  - `UComposableCameraTypeAsset` & `UComposableCameraPatchTypeAsset` visual graph editors (`UEdGraph` + `FAssetEditorToolkit`), custom `SGraphNode` / pin widgets, Live Edit, Runtime Debug/Previewer tabs.
  - Sequencer track editors (`InstanceTrack`, `InstanceParameterTrack`, `PatchTrack`) and Shot Editor nomad tab (`SShotEditorRoot`, `SShotEditorAuthoringPanel`, `SShotEditorViewport`).
  - Mesh Camera Layer authoring mode (`FComposableCameraMeshLayerEdMode`), preview mode (`FComposableCameraMeshLayerPreviewEdMode`), and toolkit.
  - Property customizations (`ParameterTableRow`, `InternalVariable`, `MeshProfile`, `TargetInfo`, `TypeAssetReference`, `NodeGraphNodeDetails`), factories (`TypeAsset`, `PatchTypeAsset`, `ShotAsset`, `MeshProfile`, `TransitionTable`, `AutoDirector`), asset definitions, and Rewind Debugger trace extension.
- **`ComposableCameraSystemUncookedOnly` (`UncookedOnly`)**:
  - Blueprint `UK2Node` dynamic-parameter nodes (`UK2Node_ComposableCameraParameterizedBase` + concrete subclasses) and pin-type / graph-panel pin helpers needed in PIE/Blueprint compilation but stripped from Shipping builds.
- Not a Blueprint graph: `UComposableCameraNodeGraph` is a bespoke `UEdGraph` with its own schema, nodes, and sync pipeline.

---

## 2. Type Asset & Transition Table Editors

`FComposableCameraTypeAssetEditorToolkit` (split across `ComposableCameraTypeAssetEditorToolkit.cpp`, `ComposableCameraTypeAssetEditorToolkitCommands.cpp`, and `ComposableCameraTypeAssetEditorToolkitDebug.cpp`, layout `ComposableCameraTypeAssetEditor_Layout_v4`) hosts six dockable tabs:
1. **Graph Editor** (`SGraphEditor` over `UComposableCameraNodeGraph`).
2. **Details** (selected node/asset properties; defers selection swap safely via ticker).
3. **Build Messages** (clickable diagnostics jumping to offending graph nodes).
4. **Find Results** (`SComposableCameraFindInGraph`, summoned via `Ctrl+F` / `FGenericCommands::Find`; searches across nodes, `"muted"` / `"error"` states, pins & overrides, exposed parameters, internal/exposed variables, and comments/reroutes with click/Enter `JumpToNode`).
5. **Runtime Debug** (`SComposableCameraRuntimeDebugPanel` inspecting live PIE instance values).
6. **Runtime Previewer** (`SComposableCameraRuntimePreviewer` 3D viewport mirroring live/previewed camera).

Toolbar provides Build, PIE Debug Instance Picker, Live Editing (`FComposableCameraLiveEditSession`), and Open Shot Editor (when a `UComposableCameraCompositionFramingNode` is selected).

`FComposableCameraTransitionTableEditorToolkit` (via `UComposableCameraTransitionTableEditor` & `UAssetDefinition_ComposableCameraTransitionTable`) provides a dedicated two-pane editor for `UComposableCameraTransitionTableDataAsset`:
1. **Routing Matrix** (`SComposableCameraTransitionMatrix`): 2D `Source x Target` visual grid (table-referenced camera types + optional AssetRegistry project-wide camera types + `* Any` wildcard row/column) running `EvaluatePairDetailed` (shared 4-tier endpoint scoring `2..8` + `Source.Exit` / `Target.Enter` / `Hard Cut` fallbacks), surfacing equal-score shadowing conflicts and empty-transition rules with amber `⚠` diagnostics, and offering click-to-select or click-to-create `A -> B` / `A <-> B` rules inside `FScopedTransaction`.
2. **Rules & Details**: Full `IDetailsView` synced to matrix selection with a focused-rule banner.

---

## 3. Persisted `EditorGraph`, Identity, Comments & Reroutes

### Persistence & Round-Trip
- `UComposableCameraTypeAsset::EditorGraph` is `#if WITH_EDITORONLY_DATA UPROPERTY() TObjectPtr<UEdGraph>` (persisted in editor packages, stripped on cook).
- **Safe Hydration (`HydrateFromTypeAsset`)**:
  - `UComposableCameraNodeGraphNode::TemplateGuid` (`FGuid`) and `bIsComputeNode` are persisted; `NodeTemplate` and `RuntimePinOverrides` remain `Transient` to avoid `DefaultToInstanced` cross-outer export collisions during serialization and copy/paste.
  - On `PostLoad()` / `EnsureEditorGraph()` / `UComposableCameraNodeGraph::PostEditUndo()`, `HydrateFromTypeAsset()` rebinds every `UComposableCameraNodeGraphNode` to its matching `UComposableCameraTypeAsset::NodeTemplates` / `ComputeNodeTemplates` entry via `NodeTemplateGuids` / `ComputeNodeTemplateGuids` (`EnsureTemplateGuids()` backfills missing GUIDs on `PostLoad` and `PreSave`, and `NodeIndex` fallback applies strictly when `!TemplateGuid.IsValid()` so deleted GUIDs never hijack unrelated templates). Individual node pin reconstruction on Undo/Redo runs inside `UComposableCameraNodeGraphNode::PostEditUndo()` (after `Super::PostEditUndo()` resolves `UEdGraphPin` references) and post-transaction graph <-> asset reconciliation runs in `FComposableCameraTypeAssetEditorToolkit::PostUndo` / `PostRedo`.
  - Legacy assets with null `EditorGraph` fall back cleanly to `RebuildFromTypeAsset()` without passively dirtying the package.
- **Stable Ordering**: `SyncToTypeAsset()` preserves existing template order by `TemplateGuid` (new nodes append deterministically), replacing fragile `(NodePosY, NodePosX)` spatial sorting.
- A pasted variable conflict normally appends another numeric suffix. If the existing numeric suffix already takes the displayed name beyond the permitted base length, increment that suffix instead of embedding it in the next base.
- **Copy/Paste**: `CopySelectedNodes()` temporarily attaches `CopyPasteNodeTemplate` cargo for `FEdGraphUtilities::ExportNodesToText`, clears cargo immediately afterward, and UE import calls `PostPasteNode()` once to assign a fresh `TemplateGuid`. The toolkit gives each pasted graph node a fresh `NodeGuid` while setters keep their target `VariableGuid`.

### Comments & Reroute Knots
- **Comments**: Native `UEdGraphNode_Comment` persisted inside `EditorGraph`; created via `C` shortcut (`FGraphEditorCommands::CreateComment`) or right-click `"Add Comment..."`, with title edits wired through `OnNodeTitleCommitted`.
- **Reroutes**: `UComposableCameraRerouteGraphNode` (inherits `UEdGraphNode`, overrides `ShouldDrawNodeAsControlPointOnly(0, 1)` and `GetPassThroughPin`, supports `NodeComment` editable labels) is explicitly mapped to UE's native `SGraphNodeKnot` control-point dot in `FComposableCameraGraphNodeFactory` (required because UE's default `FNodeFactory` only instantiates `SGraphNodeKnot` for `UK2Node_Knot`).
  - Created centered at `(-21, -12)` via double-clicking a wire (`OnPinConnectionDoubleCicked(..., const FVector2f&)`) or right-click `"Add Reroute Node..."`, and deleted cleanly on Alt+LeftClick via `UComposableCameraNodeGraphSchema::SafeDeleteNodeFromGraph`.
  - `FComposableCameraConnectionDrawingPolicy` colors wires by `Schema->GetPinTypeColor`, flips reversed knot tangents (`ShouldChangeTangentForKnot`), dims exec wires touching muted (`bIsMuted`) camera/compute nodes, and highlights active exec wires only during live PIE debug sessions (`HasActiveDebugSession`) so offline `Start -> Output` graphs do not pulse green.
  - Auto-propagates pin type across chained reroutes (both Data and Exec wires), rejects cycles/mismatches in `UComposableCameraNodeGraphSchema::CanCreateConnection`.
  - `SyncToTypeAsset()` transparently traverses reroute chains (`ResolveSourcePinThroughReroutes`, `CollectTargetPinsThroughReroutes`, `ResolveNextExecNodeThroughReroutes`) so reroutes produce zero runtime cost.

---

## 4. Graph Schema, Pin Editing, & Build Validation

- `UComposableCameraNodeGraph::UComposableCameraNodeGraph()` always initializes `Schema = UComposableCameraNodeGraphSchema::StaticClass()`.
- **Schema Rules (`UComposableCameraNodeGraphSchema`)**:
  - Single outgoing exec chain from `Start -> Nodes -> Output` (and optional `ComputeStart -> ComputeNodes` activation chain).
  - **Conditional Sub-Graph** in Composition keeps one exec input and output. Connect a Bool to Condition or set its default. The Details rows True Sub-Graph and False Sub-Graph select independent assets. An empty slot passes the pose through. Each child projects inputs with a `True_` or `False_` prefix. Branch-local variables have no outgoing pins. The title shows both choices. Double-click opens the first assigned child in true/false order. The context menu opens either child directly.
  - Strict data-pin compatibility: `Float` and `Double` never share a wire (disallow diagnostic directs authors to `Math: Float To Double` / `Math: Double To Float`); dragging off a typed data pin onto empty canvas filters palette candidates (`BuildCameraNodePaletteActions`, `BuildComputeNodePaletteActions`, `BuildVariablePaletteActions`) to direction-, chain-, and type-compatible nodes/variables and auto-wires the first compatible pin on spawn (`FComposableCameraNodeGraphSchemaAction_NewNode::PerformAction`); right-clicking a data pin offers `"Promote to Internal Variable"`, `"Promote to Exposed Variable"`, and `"Rename Exposed Parameter..."` (`PromotePinToVariable`, `RenameExposedPinParameter`); `FComposableCameraTypeAssetEditorToolkitCommands` binds standard UE `FGraphEditorCommands` layout shortcuts (`Q` `StraightenConnections`, `Shift+W/A/S/D` `AlignNodes*`, `DistributeNodes*`); `PC_Byte` enum pins require exact `UEnum*` match; `PC_Object` wires enforce covariant `SourceClass->IsChildOf(TargetClass)` (disallowing unsafe downcasts); struct pins require exact `UScriptStruct*` identity; `CanCreateConnection` traces across reroutes to reject self-loops, `VarGet -> VarSet` wires, and directed multi-node cycles while keeping `GetVariable -> Reroute -> ComputeNode` chain-agnostic.
  - **Node Mute / Bypass (`bIsMuted` & `D` Shortcut)**: Pressing `D` (`FComposableCameraTypeAssetEditorCommands::ToggleMuteNodes`) or selecting `"Mute / Bypass Node (D)"` / `"Unmute Node (D)"` from the node context menu toggles `UComposableCameraCameraNodeBase::bIsMuted` inside an `FScopedTransaction` without altering `NodeIndex`, `TemplateGuid`, `PinConnections`, or `ExposedParameters`. `SComposableCameraGraphNode` renders muted nodes dimmed with a top-right `MUTED` pill badge.
  - All context-menu and Details graph mutations wrap `FScopedTransaction` **outer** to `FComposableCameraDetailsRebuildScope` so coalesced `SyncToTypeAsset()` calls execute inside the open transaction.
  - `FComposableCameraTypeAssetEditorToolkit` implements `FEditorUndoClient` (`PostUndo` / `PostRedo`) to reconcile `NodeGraph <-> TypeAsset`, `Build Messages`, and Details after `FTransaction::Apply()` resolves all `UEdGraphPin` references.
- **Sync & Build (`SyncToTypeAsset` -> `UComposableCameraTypeAsset::Build`)**:
  - Changing either conditional asset reconciles its dynamic pins. The serialized node template carries both asset references and the condition default. The compiled layout fingerprint includes both revisions. Validate both branches even when a constant condition selects only one. Reject ambiguous or overlong projected names.
  - `SyncToTypeAsset()` compiles graph topology into cooked `NodeTemplates`, `PinConnections`, `FullExecChain`, `NodePinOverrides`, `VariableNodes`, and `ExposedParameters`.
  - `Build()` bumps `EvaluationRevision`, rebuilds `CompiledVariableReads`, runs const `CollectBuildMessages` and invalidates `CachedCompiledLayout`. The read-only collector also serves `IsDataValid`.
  - Both Camera Type and Camera Patch editors retain disconnected camera and BeginPlay nodes and unwired pin warnings in Build Messages and on the corresponding nodes. During UE save validation, omit these warnings to avoid opening a second Message Log window. Required inputs without fallback values, invalid patch settings, and unrelated diagnostics still reach the validator. Explicit validation keeps all warnings.

---

## 5. Parameters, Internal Variables, & Customizations

Pivot Damping and Pivot Look Ahead expose **State Key** as an optional authored name in Details. Use a distinct key per participating node and repeat that key on its counterpart in the other camera. The key survives cooking. Leaving it at None preserves the default fresh start.

- **`FComposableCameraParameterTableRowCustomization`** (DataTable rows, `UComposableCameraMeshProfile`, per-layer `Layer.ParameterOverrides`, `FComposableCameraAutoDirectorRule::ParameterOverrides`, & `FComposableCameraShakeSourceConfig`):
  - Reads/writes `FComposableCameraExposedParameterValues::PropertyBag` (`FInstancedPropertyBag`) natively — zero `ExportText`/`ImportText` string round-trips for structs, lossless fallback to legacy `Values` string map on read, clearing migrated legacy keys on write, zero passive package dirtying on open, resolving both `TSoftObjectPtr` and hard `TObjectPtr` sibling asset handles safely, and exact `FObjectPropertyBase::PropertyClass` filtering on `SObjectPropertyEntryBox`.
  - When customizing per-layer `FComposableCameraMeshLayerDefinition::ParameterOverrides` (sibling `Profile` `UComposableCameraMeshProfile` handle present), `bRequired` parameter checkboxes remain optional (`!MeshProfileHandle.IsValid()`) so layers only override what differs from their shared `MeshProfile`, inheriting default display/seed values from `MeshProfile` before falling back to `TypeAsset` defaults and live-refreshing when `UComposableCameraMeshProfile` properties edit.
  - `FComposableCameraMeshProfileCustomization` also exposes `Patch.bContextScoped` (default `false` -> `PCM::GetGlobalPatchManager()`, `true` -> active `Director::GetPatchManager()`).
- **`FComposableCameraInternalVariableCustomization`**:
  - Edits `FComposableCameraInternalVariable::InitialValueBag` natively; `UComposableCameraTypeAsset::PostLoad()` migrates legacy `InitialValueString` automatically.
- **`FComposableCameraNodeGraphNodeDetails`**:
  - Pairs Details rows with graph pins across direct properties, dynamic projected pins on `UComposableCameraSubGraphNode` (reconciled live on `SubGraphAsset` change and on parent `EnsureEditorGraph()` asset open, with double-click / context-menu `"Open Sub-Graph Asset"` navigation), `Instance Editable` Blueprint member variables on `UComposableCameraBlueprintCameraNode` / Blueprint node subclasses (auto-declared via `AutoDeclareBlueprintPropertyPins`, reconciled on `EnsureEditorGraph()` asset open, and live-refreshed in open `FComposableCameraTypeAssetEditorToolkit` editors on `GEditor->OnBlueprintCompiled()`), 2-part `<Subobject>.<Leaf>` paths, and 3-part `<Struct>.<Subobject>.<Leaf>` nested instanced-subobject paths (such as `ScreenSpacePivotNode`'s `HorizontalAxisConfig.Interpolator.Speed`).
- **Details Lifetime Rule**: No Details customization or menu lambda may capture raw `[this]`; always capture `TWeakPtr` / `TWeakObjectPtr` or use `static` callbacks. Never mutate serialized `UObject`s inside `CustomizeChildren` / `CustomizeDetails`.

---

## 6. UncookedOnly K2 Nodes

- Before splitting a struct, check that the actual field or NativeMake input names fit after the root and underscore. Apply the same rule during reconstruction with and without synchronous loads. Keep an unsplittable root usable. A legacy split that cannot be represented may require shortening the name and reconnecting orphaned children.
- The `__CCS_Parameter_` prefix leaves 1,007 TCHARs for authored names. Graph rename and exposed variable edits enforce the limit. K2 preserves existing asset data, accepts representable numbered names and reports a compile error when a required or requested parameter cannot be represented.

- `UK2Node_ComposableCameraParameterizedBase` unifies dynamic pin generation, signature reconciliation, and `ExpandNode` bytecode lowering for:
  - `UK2Node_ActivateComposableCamera` returns a `UComposableCameraInstance`. Bind its Started, Completed or Interrupted transition delegate directly from that pin. The manager exposes the same three delegates for player-wide monitoring.
  - `UK2Node_ActivateComposableCameraFromDataTable`
  - `UK2Node_AddCameraPatch`
  - `UK2Node_AddWorldCameraPatch` keeps the integer `ReturnValue` pin as **Affected Players**. It adds **Patch Handles** as an array of `UComposableCameraPatchHandle` objects, one per accepted listener. Load and preload add the missing output to older nodes in place. Connect the array to `Expire World Camera Patch` or use one element with `Expire Camera Patch`. The compiler uses the original count-only call when the array is unwired.
  - `UK2Node_RequestCameraPatchThisFrame`
  - `UK2Node_AddCameraAction`
- `ExpandNode` lowers dynamic parameter pins and collapses consumed dynamic split pins (`ComposableCameraK2ParameterPins::CollapseConsumedSplitPin`) **before** `Super::ExpandNode()` (preventing `UK2Node::ExpandSplitPins()` from pre-consuming dynamic `SubPins`), emits `SetParameterBlock*` calls only for wired, split-modified, or explicitly overridden pins (preserving DataTable row defaults for unwired `bRequired` pins), supports recursive `Split Struct Pin` sub-pin links and defaults (`TransferSplitPinToSetterValue`), lowers unwired unsplit custom `PC_Struct` dynamic pins via `SetParameterBlockStructFromString` (avoiding UE 5.6's `CustomStructureParam` wildcard Blueprint compiler failure), exports instanced `ActionTemplate` defaults on `UK2Node_AddCameraAction`, handles `PC_Byte` enum literals, and namespaces dynamic pins via `ComposableCameraK2ParameterPins::PinName`.
- All dynamic-pin K2 nodes override `UK2Node::PreloadRequiredAssets()` (and `PostLoad()` / `OnPrePostLoadParameterSetup()`) to `FLinkerLoad::Preload` + `ConditionalPostLoad()` their bound `TypeAsset` / `PatchTypeAsset` / `DataTable` / `ActionTypeAsset` and instanced template subobjects so `CookCommandlet` Blueprint compilation never observes empty `RF_NeedLoad` stubs, pass `bSkipIfLinked = true` when recovering asset defaults (restoring on unlink), emit `UComposableCameraBlueprintLibrary::ResetParameterBlock` before setters and after the target runtime call (preventing `UberGraphFrame` GC leaks and stale struct reuse), and normalize dynamic pin defaults to `UEdGraphSchema_K2` literal formats (`"%f, %f, %f"` for `FVector`/`FRotator`, `ToString()` for `FTransform`, `ExportText` for `FVector2D`/`FVector4`, `DefaultObject` + `AutogeneratedDefaultValue` path for `PC_Object`).
- All K2 nodes guard `!HasAnyFlags(RF_ClassDefaultObject)` before subscribing to `FCoreUObjectDelegates::OnObjectPropertyChanged`, guard global change handlers with `IsValid(Graph) && Graph->Nodes.Contains(this)` and null-safe `FBlueprintEditorUtils::FindBlueprintForNode(this)`, implement double-click `JumpToDefinition()` to open the bound `TypeAsset` / `PatchTypeAsset` / `DataTable`, and `UK2Node_ActivateComposableCameraFromDataTable` additionally subscribes to `UDataTable::OnDataTableChanged()` so row edits live-refresh dynamic pins without re-entrant `ReconstructNode()`. `ExposePinAsParameter` / `UnexposePinParameter` / `RenameExposedPinParameter` broadcast `OnObjectPropertyChanged` immediately. `UK2Node_PlayCutsceneSequence` restricts placement to latent-capable EventGraphs (`IsCompatibleWithGraph`), keys its generated custom-event name on `CompilerContext.GetGuid(this)`, guards proxy activation with an `IsValid(Proxy)` branch, exposes distinct `OnFinished` and `OnCancelled` exec output pins, and auto-allocates a temporary `"Cutscene"` context when `CutsceneContextName` is left `None`.

---

## 7. Sequencer Editor Integration

- Registers track editors for `UMovieSceneComposableCameraInstanceTrack`, `UMovieSceneComposableCameraInstanceParameterTrack` (grouping `+ Track -> Camera Parameters` into per-node submenus when `> 10` parameters span multiple nodes), and `UMovieSceneComposableCameraPatchTrack` (legacy `ShotTrack` / `ShotTrackEditor` / `ShotSectionDetails` are removed).
- `InstanceTrackEditor` owns `UComposableCameraTypeAsset` and `UComposableCameraShotAsset` drag-drop onto Sequencer, managing `AComposableCameraLevelSequenceActor` spawnables/possessables and optional managed Camera Cuts.
- Key Spawn Tracks From Camera Cuts skips any binding whose Spawn track contains a locked section. Key Viewport Camera Transform skips a locked destination section at the requested frame. Both commands still process writable selections.
- Sequencer evaluation paths never call `LoadSynchronous()`.

---

## 8. Shot Editor

- Modified standalone and sequence drafts use the existing confirmation before replacement or close. Successfully creating a preset clears the standalone prompt. Cancelling preserves it. Undo after saving marks the standalone composition as modified again. Sequence drafts still require insertion.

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

- Leaving a locked level with unapplied Mesh edits keeps an in-memory draft on the recycled mode. Level switching, visibility changes and mode re-entry restore the draft for the same loaded level and unchanged storage actor. Apply and Save still require unlocking. New actor revisions take precedence. Level unload and world cleanup release the draft. This is temporary editing state with no on-disk recovery.
- A shape outgrowing the checkpoint's visualization grid switches to the full adaptive preview for the rest of the drag. Compare the shape footprint with the checkpoint cell size. A distant small shape can still use a regional update.
- Duplicate creates a unique layer ID. Keep the source label when appending ` Copy` would exceed the FName limit.

- **`FComposableCameraMeshLayerEdMode` & `FComposableCameraMeshLayerModeToolkit`** (EdMode split across 4 TUs: `EdMode.cpp` lifecycle/input/render/selection, `Document.cpp` storage/undo/save/preview, `Strokes.cpp` budgeted brush/erase projection, `Shapes.cpp` polygon/circle/rect creation & live drag editing + `EdModeInternal.h`):
  - Zero `friend` declarations across both `FComposableCameraMeshLayerEdMode` and `FComposableCameraMeshLayerModeToolkit`: controller methods are public, internal EdMode state is `protected:` (`FTestableMeshLayerEdMode` in `Private/Tests/ComposableCameraMeshLayerTestHarness.h`), and toolkit test queries use narrow `#if WITH_DEV_AUTOMATION_TESTS` `*ForTesting()` accessors.
  - **Landscape-style non-destructive lifecycle & viewport ergonomics**: Exiting Edit Mode, pressing `Ctrl+S` (`PreSaveWorld`), starting PIE (`PreBeginPIE`), or switching `CurrentLevel` finishes active strokes, synchronously flushes valid queued `PendingShapes` (`FlushPendingShapes()`), and auto-applies `WorkingData` to `TargetLevel`'s `AComposableCameraMeshSurfaceStorageActor` without blocking `Yes/No` disk-save popups (`Discard` button remains explicit in the Toolkit). While active, Edit Mode enables a temporary viewport Realtime override, yields cleanly to `EM_ActorPicker` / `EM_SceneDepthPicker`, preserves multi-click `Polygon` drafts across RMB camera rotation and `LostFocus` Details clicks, resolves `PendingShapes` by `Shape.LayerId` across layer switches, and binds `[`/`]` brush radius + `1..4` / `B`/`R`/`O`/`G` quick tool hotkeys (suppressed while RMB/Ctrl/Alt is held).
  - **Coverage, progressive focus streaming & cross-layer authoring**: Async budgeted stroke/shape/document workers (`EditPool` scaled to `4..8` threads, `FMeshLayerEditPreview` with `PreviewOpacityScale` initialized on `InitializeWorkingDocument`, `FMeshLayerStrokeCoverage` regional first-publish + bulk `Base->Visualization` tile swap, `FMeshLayerDocumentBuild`, and preemptive append-only `AdvanceLiveShapePreview`) resolve overlapping Layer coverage by `(Priority desc, LayerOrder asc)` matching runtime precedence (with live `Priority` invalidation, $O(1)$ zero-rebuild retention when appending empty Layers via `TryRetainCoverageForAppendedEmptyLayers`, and sparse-grid `InitialReserve` capping). On mode open (`Enter` -> `InitializeWorkingDocument`), `ShapeOverlays` rebuild immediately, `PendingRedrawFrames` primes viewport redraws, and `FMeshLayerDocumentBuild::StartResident(..., LocalFocus, bStreamTiles = true)` streams `32x32` spatial tiles outward from the viewport camera's floor focus point (`GetViewportFocusLocal2D`, starting with an `8x8` micro-focus patch and budgeted at `2.5 ms`/frame via `PublishPreparedRegions` + `FinalizeStreamedDocument`); empty `SavedPreview` records (`Version == 1` with zero patches) are rejected whenever renderable enabled source triangles exist (`HasRenderableAuthoringCoverage` / `HasRenderableRuntimeCoverage`) and self-healed on `ApplyWorkingDataToLevel`. Live interactive `Brush` strokes and new-Shape previews/commits resolve strictly append-only (`FirstAddedTriangle` / `bAppendOnlyNewShape`) so underlying Layers are never re-clipped mid-interaction. While editing `TargetLevel`, non-`TargetLevel` loaded sublevels render read-only previews (`bShowOtherLevels`) and `Select` contour outlines render in `SDPG_Foreground` (with optional `bShowOccludedWireframe = false` outer shape contours outside `Select`, and no internal triangle wireframe clutter in `Brush`).
  - **Shapes, `Select`, `Brush` dedup & `Probe`**: Shapes project along horizontal document-up `PlaneNormal` with `[ShapeMinLocalZ, ShapeMaxLocalZ]` elevation-span expansion across stairs and `TriangulatePreparedOutline` concave ear clipping; whole-shape drags track cross-elevation `PlaneOrigin.Z` + `Shape.Erasures` Z/XY deltas (with ray-plane fallback over voids and jump-free Grid Snap deltas). `Select` picks across all enabled Layers by `(Priority desc, LayerOrder asc)` (auto-selecting the owning Layer), renders active + subdued inactive Layer outlines, reports freehand `Brush` clicks, and provides 8 `Rectangle` handles (4 corners + 4 edges), 5 `Circle` handles (center + 4 cardinal rim), and `Polygon` edge-midpoint drag-to-insert vertex + `Ctrl+LMB` vertex delete. Single-stamp `AddProjectedBrushStamp` subtracts overlapping same-layer freehand triangles (`bFreehandOnly = true`, inscribed polygon radius, preserving authored `Shapes`), alongside `DuplicateActiveLayer` (`Dup`) and `ClearActiveLayerGeometry` (`Clear`, valid even on a sole remaining Layer). `FComposableCameraMeshSurfaceEditorPreview` uses compact binary serialization (`CompactBinaryPreview`). `Probe` (`15cm` default tolerance, steep-slope trace bypassing `MinimumFloorNormalZ`) runs a two-stage runtime-parity query (`[GroundZ - Tol, GroundZ + Tol]` Stage-1 match + Stage-2 height/disabled diagnostics) so upper balconies never shadow valid ground-floor matches.
  - **Toolkit UI**: Primary toolbar (`Save`/`Apply`, `Discard`, `1..4` `SSegmentedControl` mode switcher + always-visible compact summary footer + Locked Level warning banner), `Drawing Type` (`Brush`, `Rectangle`, `Circle`, `Polygon`) dropdown parameter row inside `Draw Options` (`FMeshToolDetailsCustomization`), live-bound Layer rows (color swatch, enable checkbox, name, `[P%d] Profile` badge) with `Add`/`Dup`/`Clear`/`Delete`/`Up`/`Down`, and per-layer `ParameterOverrides`.
- **`FComposableCameraMeshLayerPreviewEdMode`**: Standalone read-only "Show Mesh Layers" visualization mode suspended while Edit mode is active and restored cleanly on Edit exit.

---

## 10. Runtime Debug & Live Edit From Editor

- **`FComposableCameraLiveEditSession` & `SComposableCameraLiveEditPanel`**: Attaches to a running PIE `UComposableCameraInstance`, binds directly to Arena `FComposableCameraNodeEvaluator` slots by `NodeIndex` (zero runtime `UObject` node clones required during normal PIE; lazily writes `RuntimeDataBlock::LiveEditOverrideOffsets` and an on-demand `LiveEditOverrideTemplate` cleared on `Reset Trial` or `Teardown`), renders an exec-only node-selector chain (`NodeChainGraph->bEditable = false`; graph topology is intentionally read-only in Live Edit and authored in the Type Asset Editor), supports live node mute/unmute hot-toggling (`Mute Node (D)` button & `D` hotkey via `FComposableCameraEvaluator::SetCameraNodeMuted`, reverting world side-effects on mute and resetting stateful interpolators on unmute), provides an `"Open Asset"` button (`UAssetEditorSubsystem::OpenEditorForAsset`, remaining usable after PIE ends via `LastBoundSourceAsset`), lets designers tweak 1-, 2-, and 3-part node/subobject properties live (`FComposableCameraEvaluator::SetNodeLiveEditProperty`), and either discard (`Reset Trial`) or commit (`ApplyToAsset`) both edited defaults and `bIsMuted` toggles back to the `UComposableCameraTypeAsset`. Auto-binds a single active PIE camera on open/`PostPIEStarted` and auto-rebinds same-`TypeAsset` replacement instances when a camera reactivates mid-PIE without uncommitted trial changes.
- **`SComposableCameraRuntimeDebugPanel`** / **`SComposableCameraRuntimePreviewer`**: Live read-only inspection of node input/output pins, internal variables, and pose snapshots.
- **Rewind Debugger** (`ComposableCameraRewindDebuggerExtension` / `Track` + `TraceProvider` / `Analyzer`): Renders color-coded Context / CameraType segment bars, `[S<Depth>]` ContextStack depth badges, and overlaid Transition blend-weight `[0..1]` curves on the Rewind Debugger timeline (`GetTimelineViewInternal`), a scrubbed frame state inspector (`GetDetailsViewInternal`), and 3D world gizmo replay.

---

## 11. Editor Invariants

1. `SyncToTypeAsset` / `HydrateFromTypeAsset` / `RebuildFromTypeAsset` preserve `TemplateGuid` identity and graph structure across save/load and Undo/Redo.
2. Cooked runtime arrays on `UComposableCameraTypeAsset` are authoritative; `EditorGraph` is `#if WITH_EDITORONLY_DATA` with `Transient` `NodeTemplate` pointers.
3. `UComposableCameraNodeGraph` initializes `Schema` in its C++ constructor.
4. Build validation (`IsDataValid`) is strictly read-only (`CollectBuildMessagesInternal`) and never mutates `EvaluationRevision` or loads soft assets synchronously.
5. K2 dynamic pins match runtime exposed surfaces and never clobber unwired DataTable row values.
6. Slate/Details/SGraphPin delegates and lambdas never capture raw `[this]` or raw `UEnum*`/`UScriptStruct*`/`UClass*`, are unbound on teardown, Sequencer drag ops store `FMovieSceneChannelHandle` (never raw `FMovieSceneChannel*`), non-owning `FStructOnScope` views clear synchronously on `PreGarbageCollect`/`OnObjectsReplaced`/teardown, and `EditWork` guards post-shutdown tasks via an atomic shutdown tombstone.
7. Automation tests use narrow `#if WITH_DEV_AUTOMATION_TESTS` accessors or subclass test harnesses (`FTestable*`) instead of proliferating `friend class F*Test;` backdoors.
