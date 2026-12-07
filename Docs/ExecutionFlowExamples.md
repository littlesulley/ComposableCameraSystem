# Execution Flow Examples

Updated: 2026-12-07

This file gives compact end-to-end flows. Keep examples current with source.

## Additional Edge-Case Flows

```text
Mesh Update -> ExitLayer -> Pop temporary Context -> camera OnDestroyed
  -> external ClearMeshLayers(owner) -> append weak-owner request
  -> return to ExitLayer; finish current state mutation
  -> drain Clear request; release remaining effects and remove owner state
```

All subsystem mutation entrypoints participate in this ordering. Read-only
queries remain immediate; a reentrant Update reports membership and commits its
effects after the current operation. Owner EndPlay queues cleanup; a dead owner
cannot be reactivated by a queued Update. State stays available to ARO throughout.

```text
Construct camera -> InstantiateCompiledDataBlock -> Counter=authored initial value
Legacy Sequencer frame -> ApplyParameterInputs -> supplied exposed values only
  -> Start chain updates Counter -> next frame continues from this state
Rebuild camera -> new runtime block -> initialization runs again
```

The active-Patch parameter-update API follows the same input-only rule. Missing
exposed values retain their previous value; explicit supplied null remains valid.

```text
GC enters tree -> collector-local visited set
  -> first path to shared native node: submit every reference slot, descend
  -> later paths to same native node: skip
  -> another tree collector invocation starts with its own visited set
```

Deduplication follows native node identity, not UObject identity, so distinct
writable slots referencing one UObject are still all visible to the collector.

```text
Cutscene A captures Director A -> external Pop -> B creates same-name Director B
  -> A cleanup releases its ownership token, stops/destroys its player
  -> compare current Director B with captured A -> skip Pop
```

Normal cleanup stops/tears down playback before Pop, then rechecks identity
because those operations can invoke callbacks. This flow only guarantees
Context identity: UE's own preanimated camera restore can still affect the view
target after external replacement, including before natural OnFinished fires.

## Callback-Safe Patch Expiration

```text
Apply snapshots [P, R] in layer order
  -> P and R advance/evaluate; callbacks may add Q, but Q waits until next pass
  -> sweep finds expired R by identity in the current active collection
  -> remove R; mark Expired; clear evaluator ownership
  -> Destroy evaluator -> external OnDestroyed
       -> Pop owning Context: DestroyAll removes and expires remaining P
       -> or add a lower-layer Q: Q remains managed
  -> next snapshot candidate P is looked up again by identity
       -> already removed: skip
       -> still present and expired: detach, then destroy
  -> release the reusable snapshot
```

DestroyAll callbacks cannot add to that manager until teardown returns. A nested
DestroyAll is a no-op; a nested Apply returns its input. No old array index is
used after an external callback, and each evaluator is destroyed at most once
by manager cleanup. Snapshot instances remain GC-tracked during the pass.

## 1. Gameplay Type Asset Activation

Intent: Blueprint activates a camera type asset in context `Gameplay`.

```text
BP K2 node / Blueprint library
  -> AComposableCameraPlayerCameraManager
  -> ContextStack.EnsureContext(Gameplay)
       -> create context or move existing context to top
  -> ResolveTransition
       -> override
       -> transition table
       -> source exit
       -> target enter
       -> hard cut
  -> Director.ActivateNewCamera
       -> NewObject<UComposableCameraInstance>(Director) (zero SpawnActor)
       -> Initialize(PCM) (binds evaluator + persistent actions)
       -> ConstructCameraFromTypeAsset -> Evaluator.BuildFromTypeAsset
            -> copy camera tag container & refresh trace label
            -> duplicate active nodes (skipping unreferenced orphans)
            -> InstantiateCompiledDataBlock (Memcpy pre-baked SeedStorage)
            -> apply parameter block & bind delegates
            -> match modifier tag queries
            -> apply checked node overrides before node initialization
            -> initialize nodes and resolve compiled input pin slices
       -> ApplyModifiers
            -> run Custom callbacks once against initialized pin values
            -> protect changed non-wired pin-backed fields
       -> BeginPlayCamera -> Evaluator.BeginPlayEvaluator
  -> EvaluationTree.OnActivateNewCamera
       -> leaf if no old camera or no transition
       -> inner transition if blending
```

Next frame:

```text
PCM.UpdateCamera
  -> ContextStack.Evaluate
  -> active Director.Evaluate
  -> tree leaf ticks camera
  -> camera nodes run
       -> refresh unowned input pins; keep Custom-modified fields
  -> patches apply
  -> PCM modifiers apply
  -> pose projects to view
```

## 2. Push Cinematic Context, Then Pop

Intent: gameplay camera continues underneath cinematic blend.

Push:

```text
Activate cinematic type in context Cutscene
  -> EnsureContext(Cutscene)
       -> Cutscene becomes top
  -> source director = previous top Gameplay
  -> Director.ActivateNewCameraWithReferenceSource
       -> new Cutscene camera leaf
       -> reference leaf captures Gameplay tree root snapshot
       -> inner transition blends RefLeaf -> Cutscene leaf
```

During blend:

```text
ContextStack evaluates Cutscene only
  -> Cutscene tree evaluates RefLeaf
       -> captured Gameplay subtree ticks directly
  -> Cutscene target camera ticks
  -> transition blends source/target poses
```

Pop:

```text
PopActiveContext(Cutscene)
  -> remove Cutscene from live entries
  -> Gameplay is top again
  -> ResumeCurrentCameraWithReferenceSource
       -> keep existing Gameplay running camera and tree
       -> RefLeaf captures popped Cutscene tree snapshot
       -> pop transition blends Cutscene snapshot -> Gameplay tree
  -> popped Director releases its root and Patch ownership
  -> PendingDestroyEntries observes the retired root weakly
  -> captured leaves continue holding shared camera lifetime tokens
  -> final snapshot path release retires Cutscene cameras
  -> next stack evaluation prunes expired pending observations
```

Key invariant: resumed Gameplay camera is not respawned. Removing a buried
Context or completing one of several overlapping blends only releases that
path's ownership. Another snapshot or Resume leaf keeps the same actor alive.
Reusing the Cutscene name creates a uniquely named Director instance and cannot
redirect old cleanup to the new context.

After the complete tree and Patch pass, PCM reconciles its weak camera registry.
Cameras that stopped ticking release node-owned world effects. This also covers
a suspended gameplay camera whose actor remains alive below the active context.

Interrupted pop example (ReviewA / Gameplay):

```text
t=0:  Activate Test_1 in ReviewA above Gameplay's CCCC
t=5:  Pop ReviewA using a 2-second transition
        Gameplay root = Pop(Ref(old ReviewA leaf), CCCC)
t=6:  Activate a new Test_1 in ReviewA using a 10-second transition
        new ReviewA root = Push(Ref(Gameplay's captured Pop root), new Test_1)
t=7:  The captured Pop finishes while Gameplay's Director is suspended
        active-tree cleanup enters the Ref snapshot and promotes CCCC
        stack cleanup also replaces Gameplay's finished Pop root with CCCC
        old Test_1 loses its final leaf owner; old pending ReviewA expires
t=16: Push finishes; new ReviewA root = new Test_1, Gameplay root = CCCC
```

If the new Push freezes its source, the unfinished Pop remains paused at its
captured time. Likewise, a cut or a Push that finishes before Pop does leaves
the unfinished Gameplay transition suspended. Cleanup never advances that
transition just to remove a pending entry; normal evaluation resumes it later.

External destruction callback during cleanup:

```text
Stack [Gameplay, ReviewA], ReviewA blends A -> B
  -> source A retires -> external A.OnDestroyed handler pops ReviewA
  -> tree operation serial changes; interrupted cleanup stops writing
  -> Director evaluation returns the already computed pose
  -> stack re-finds the original Director, finds it absent
  -> auto-pop does not act on the replacement top
```

For repeated overlapping Push/Pop, each cleanup operation caches weak node
replacements. Fifteen unfinished pairs contain 76 unique nodes; the control-flow
model now processes those once per pass (91 calls including 15 cache hits),
rather than 196603 recursive calls per pass. These are model counts, not UE
profiling measurements. Nested cleanup or callback activation cancels the old
operation, including when an inter-context root keeps its address but changes
its target child.

External transition-completion callback during evaluation:

```text
Tree evaluates a locally retained root; each recursive call retains its selected edge
  -> inner transition A -> B completes
  -> external OnTransitionFinishes handler cuts the Context to C
  -> RootNode now owns C; the executing old wrapper is still locally owned
  -> old wrapper completes and memoizes its captured frame pose
  -> cleanup operates on the current RootNode, never reinstalls the old root
  -> local owners release after the corresponding evaluation returns
```

The same ownership rule covers in-place replacement of an inter-context target
and replacement of a reference snapshot edge. Another DAG path reaching the same
wrapper in that frame uses its cached pose; the transition clock cannot advance
twice just because a callback changed an edge. A completion callback changing an
unrelated tree does not abort an otherwise valid outer blend.

Transient demotion also operates on identities. Starting from [Gameplay, A, B,
C], retiring transient B can synchronously invoke an external handler that pops
C and A. The next candidate is re-found in the current stack rather than read
from the old index. A removed candidate, same-name new Director, or candidate now
at the top is skipped. Callback-created entries are outside the initial batch.

When demotion returns, PCM reads the camera from the current stack; it does not
reinstall the removed C returned before retirement. The same publication rule
also covers synchronous cut teardown:

```text
Outer request cuts A -> B
  -> Tree publishes B before releasing A's last leaf
  -> external A.OnDestroyed requests C
  -> nested activation publishes C
  -> outer Tree returns without writing B again
  -> Director mirrors actual Tree C, but returns null for superseded request B
  -> PCM mirrors current Stack C and preserves C's construction callback
```

SetViewTarget likewise receives null for a superseded proxy request and cannot
clear the replacement C's nodes. Later local-owner destruction that activates E
also remains authoritative; outer completion re-reads current state.

## 3. Runtime Camera Patch

Intent: Blueprint adds a temporary FOV/offset/pose overlay.

```text
BP AddCameraPatch
  -> active context director
  -> PatchManager.AddPatch
       -> resolve override params + asset defaults
       -> construct non-Actor FComposableCameraEvaluator (zero SpawnActor)
       -> Initialize(nullptr, Instance)
       -> BuildFromTypeAsset(patch asset)
       -> register weak evaluator with owning PCM for evaluation-stop coordination
       -> sorted insert by LayerIndex
       -> return handle
```

Each frame:

```text
Director.Evaluate
  -> EvaluationTree pose
  -> PatchManager.Apply
       -> for each patch in layer order:
            -> advance enter/active/exit envelope
            -> check Duration / Condition / camera-change expiration
            -> evaluator.TickWithInputPose(upstream pose)
            -> upstream.BlendBy(evaluated pose, alpha)
       -> sweep expired patches
```

If the owning Context is suspended, its Patch pass stops. PCM still observes the
registered evaluator and calls StopEvaluation, releasing effects such as
OcclusionFade materials. Resume uses the same evaluator and node state. Its
CameraManager remains null and it does not bind PCM Actions; independent owners
without a PCM continue to manage their own evaluator lifecycle.

Manual expiry:

```text
BP ExpireCameraPatch(handle)
  -> patch flips to Exiting
  -> normal Apply pass fades out
  -> expired patch destroys evaluator
```

## 4. Sequencer Shot Section

Intent: Level Sequence drives a composition shot.

```text
Sequencer evaluates shot section
  -> ShotTrackInstance receives active sections
  -> each section builds effective shot
       -> InlineShot
       -> or ShotOverrides from asset reference
       -> apply target actor binding overrides
  -> entries sorted by row
  -> overlap alpha calculated
  -> LSComponent.SetSequencerShotOverride
```

Component tick:

```text
LSComponent.TickComponent
  -> EnsureInternalCamera (constructs FComposableCameraEvaluator if needed, zero SpawnActor)
  -> rebuild/apply type asset parameter and variable bags
  -> ApplyActiveSequencerShotOverride
       -> find first CompositionFramingNode
       -> push primary shot
       -> push secondary shot + incoming transition if overlap
  -> InternalEvaluator.TickEvaluator
       -> CompositionFramingNode runs shot solver
  -> Sequencer patch overlays
  -> ProjectPoseToCineCamera
```

First section frame can arrive after component tick. The component invalidates
the internal camera tick cache and re-evaluates at zero delta when a new shot
entry first appears.

## 5. Sequencer Patch Section

Intent: timeline applies a patch overlay to an LS actor.

```text
Patch section in range
  -> PatchTrackInstance samples parameter channels/bags
  -> computes section envelope alpha
  -> LSComponent.SetSequencerPatchOverlay
       -> construct FComposableCameraEvaluator if needed (zero SpawnActor)
       -> Initialize(nullptr, this)
       -> BuildFromTypeAsset(patch asset)
       -> store latest parameter block + alpha
```

Then:

```text
LSComponent.ApplySequencerPatchOverlays
  -> sort live overlays by effective layer
  -> apply latest params to evaluator runtime data block
  -> evaluator.TickWithInputPose(current pose)
  -> current pose BlendBy evaluator output
  -> write patched FOV to CineCamera when needed
```

Sequencer patch overlays are component-local. They do not use the gameplay
director's patch manager.

## 6. Type Asset Editor Save/Load

Save/build:

```text
Graph edit
  -> SyncToTypeAsset
       -> node templates
       -> pin overrides
       -> connections
       -> execution order
       -> full exec chains
       -> variable nodes
       -> editor positions
  -> asset saved
```

Open/rebuild:

```text
Asset load/open
  -> RebuildFromTypeAsset
       -> transient editor graph
       -> stable node GUIDs
       -> pins
       -> wires
       -> positions
```

Rule: add new persisted editor state only with both directions implemented.

## 7. Mesh Layer Authoring and Runtime Application

Authoring:

```text
Tools -> Edit Mesh Camera Layers
  -> current Level selected as document scope
  -> load hidden storage actor into transient working document
  -> StartResident captures original source + GUID/enabled flags on editor thread
       -> native worker builds authoring index -> early index/grid-size delivery
       -> saved version-1 preview: validate/load exact polygons; skip spatial clipping
       -> legacy/invalid cache: resolve complete exact coverage with original triangle order
       -> prepare whole shared native document, including bounds
       -> native canceled jobs are freed off the editor thread
       -> stationary Ticks install early index, then one whole-scene document update
       -> no spatial view ordering or per-frame Tile publication for initial Edit load
       -> preserve opening-edited regions; remove untouched obsolete regions in one pass
       -> consume complete base cache; keep incrementally edited early index
       -> panel focus and Brush/Erase retain loading
       -> Undo/Discard/structural replacement/exit cancel base and local feedback together
       -> Save consumes resident coverage before compaction; remaining legacy snapshots cancel
       -> Render never resolves or uploads the full document; drafts/controls remain interactive
  -> click Layer row
       -> stable Layer GUID becomes current paint target
       -> selected Layer struct appears in Details
  -> below Layer properties: one horizontal Draw / Select / Erase button row
  -> Draw: Drawing Type menu = Brush / Rectangle / Circle / Polygon
       -> restore the last drawing type when returning from Select/Erase
       -> show only its brush/shape/surface options below the buttons
       -> Brush: paint / temporary Shift erase
       -> Rectangle/Circle: drag -> immediate planar fill + budgeted temporary projection -> release
       -> Polygon: click vertices -> preview -> Enter/close/double-click
       -> optional document XY grid snap + live dimensions
       -> Esc / Backspace / tool or Layer change / focus loss manages draft
  -> shape confirmation
       -> pick/project through owning Layer Channel (default Visibility)
       -> Layer edits cancel pending fills; Channel changes affect later authoring
       -> validate simple outline -> triangulate -> bounded subdivision
       -> reject excessive density before tracing
       -> show small captured-plane filled preview immediately
       -> project vertices/midpoints/centroids in resumable per-frame batches
       -> compare interior hits with corner interpolation; refine curvature/support
       -> terminal stair discontinuity: verify two hit-normal support planes
       -> budgeted shared boundary search -> close both tread faces at separate heights
       -> vertex/edge-only contact: validate its bounded contact band, retain the supported nonzero side
       -> missing/ambiguous support remains partial; never connect treads with a ramp
       -> emit curved leaves using shared edge samples and projected centroids
       -> compute resolved coverage from source/cache snapshots on a worker
       -> build completed source index; stable-grid replacement resolves old then new footprint
       -> check cancellation between coverage batches; prepare deduplicated endpoint tiles
       -> missing cache / grid growth / empty source uses complete replacement
       -> if source revision changed, rebase coverage without repeating projection
       -> retain Shape GUID + controls + local projection settings
       -> install successful source + ready coverage in one creation transaction
       -> install worker index; accepted publication advances preview revision
       -> remember checkpoint after transaction and all uploads finish, even for immediate upload
       -> report omitted floor samples; failed commits preserve existing data
       -> tool/focus changes preserve released regions; explicit cancel/Undo/Layer
          structural changes/exit discard pending fills without waiting on workers
  -> Select: ray-pick active Layer Shape -> drag interior / control or edit Details
       -> show edit snapping and Shape Details/delete; hide Draw menu/Erase options
       -> unchanged press/release or Details value: no worker/revision/Undo; preserve earlier queued edit
       -> Interactive temporary fill; source/history unchanged -> final budgeted replacement -> replay erasures
       -> replace matching Shape geometry, preserving identity
  -> Erase: circular-prism subtraction on active Layer triangles
       -> show radius/depth options; hide Draw menu and selected Shape panel
       -> reject distant triangles in brush coordinates before clipping
       -> retain fragment heights and ownership -> remember cuts on affected Shapes
       -> completed stroke rebuilds outlines from remaining owned triangles
       -> fully erased Shape keeps metadata/masks for Undo, but shows no unpickable outline
  -> drag a numeric option in Draw / Select / Erase
       -> PropertyEditor opens slider transaction
       -> interactive values update without rebuilding Details
       -> any queued Details refresh waits while transaction is active
       -> release/final commit closes transaction -> refresh once
       -> source Undo/Redo remains available after subsequent authoring operations
  -> Delete: cancel queued replacements for selected Shape identity
       -> remove its source and owned triangles
       -> fused regional coverage/publication removes fill; retain remote geometry
       -> other pending Shape snapshots stay stale and rebase against the deletion
       -> Shape advancement yields until deletion coverage finishes and retires the old checkpoint
       -> newer upload tiles supersede old same-tile work; no synchronous coverage flush
       -> later metadata edits retag only current snapshots; deleted source cannot return
  -> Layer CRUD / projected brush paint
       -> hover and interior projection use the same owning Layer Channel
       -> retain tangent-plane outline; trace document-Up across component seams
       -> refine curved brush interior; cap stamp work and retain relative-world precision
       -> mouse callbacks queue each spacing-qualified attempt with captured options/Shift state
       -> process all accepted attempts FIFO, including no-ops; do not replace with the latest cursor
       -> once per editor frame: share soft 4 ms across projection/cut/ready publication
       -> prewarm disposable 128-triangle block bounds after source invalidation
       -> Brush appends only new stamp triangles into retained resolved coverage
       -> Erase rejects remote blocks; empty indexed candidates skip the extra native rollback copy
       -> Erase visits candidates in original descending order; safely contained triangles skip plane splitting
       -> near-boundary triangles retain the exact 32-gon/depth subtraction and height interpolation
       -> Erase replaces cut triangles in place; dirty cells follow the removed footprint
       -> refresh removal/swap-tail/fragment block bounds
       -> capture new Brush tail or whole-cell Erase candidates; never snapshot a partial mutation
       -> filter coarse regional candidates by enabled GUID and triangle XY bounds before snapshot allocation
       -> while opening: wait for early native index, including empty source; keep base job alive
       -> queue primary exact FIFO deltas to await base, never full-rebuild merely because loading is dirty
       -> independent fixed-grid feedback resolves current complete touched regions, including old neighbors/Erase holes
       -> publish feedback immediately; mark touched regions so late base cannot overwrite them
       -> base complete: stop feedback job, retain visible buffers, resume exact primary FIFO from base
       -> transfer the retained coverage cache to one native worker; no whole-cache clone
       -> process immutable mixed/Erase inputs in original order; merge adjacent append-only work
       -> prepared jobs own at most eight waiting inputs; keep the remaining queue intact
       -> start/publish completed coverage inputs while the next Erase source task is partial
       -> coverage never snapshots or reads that partial live source; checkpoint capture still waits
       -> resolve whole dirty cells on the worker, retaining remote cells and per-mutation grid policy
       -> keep original sampling, height bands, Layer priority and clipping precision
       -> yield between scene queries/original cut triangles; background coverage checks cancellation between work batches
       -> Render retains the last complete fill while source/coverage is in progress
       -> release continues queued work, then retains cache/controls, ends transaction and redraws
       -> second press while source pending queues separate deferred stroke with its own Undo
       -> coverage/publication progresses independently during the held stroke and after release
       -> coverage worker prepares touched tiles directly; no second worker gap
       -> assemble each region at its last input in the owned batch; publish completed prefixes through long backlogs
       -> full/regrid batch publishes its latest complete document; exact region keys avoid distant gaps
       -> workers prepare shared vertex/index buffers and bounds; identical content retains existing GPU geometry
       -> Save/tool/focus/close boundaries flush accepted stamps before continuing
       -> pre-edit callbacks flush before Layer arrays/options change or Layer transactions begin
       -> reordering/deleting/toggling never moves indices under pending coverage
       -> stroke and subsequent Layer change retain separate Undo entries
       -> Esc/right mouse/Discard drop tasks and restore the whole stroke checkpoint
       -> Ctrl+Z drops latest deferred stroke/pending Shape or cancels live draft/unfinished stroke
       -> completed edits use engine Undo
       -> Ctrl+Y preserves source-only boundary completion
       -> close stroke transaction -> engine Undo/Redo -> cancel old native generation
       -> Undo/Redo/Discard/cancel first try exact editable history for restored DocumentRevision
       -> complete checkpoints share immutable tile buffers/colors and own exact coverage/index
       -> record by moving polygons and copying the small native block index, no whole coverage copy on the editor thread
       -> compare tile presence/buffer/color -> queue changed tiles immediately under the existing publication budget
       -> empty remembered source clears old tiles in that pass; unchanged remote buffers stay intact
       -> restore editable coverage/index immediately; a complete checkpoint needs no document rebuild
       -> next Brush/Erase retains pending restore tiles and uses the restored base
       -> one native worker copy of resolved coverage -> existing append/regional edits; history stays immutable
       -> changed brush tiles supersede their old restore tiles and publish ahead of remaining restoration
       -> untouched distant restore tiles/removals remain queued; no partial-tile replacement or duplicate full upload
       -> display-only checkpoint fallback rebuilds index/coverage without republishing meshes
       -> history miss/eviction falls back to the opening-Edit progressive rebuild flow
       -> keep saved checkpoint/current revision; cap other history to 32 revisions and soft 128 MiB retained buffers/coverage/index
       -> cancel obsolete streams/jobs; retired native buffers/history free off-thread
       -> structural Layer changes invalidate; Name/Profile/Channel reuse geometry; Color updates material
       -> new Shape creation installs its already computed coverage cache
       -> clip source footprints to grid cells; retain actual boundary polygons
       -> index all elevations in each XY cell
       -> clip pairwise overlap by actual plane-height band, independent of cell center
       -> first enabled Layer owns each covered point; lower rows fill uncovered parts
       -> collapse fully covered coplanar single-Layer cells to quads
       -> persistent Edit fill grouped by Layer and 32 x 32 coverage-cell tiles
       -> mutation uploads vertices/indices; ordinary viewport frames reuse buffers
       -> coverage worker directly prepares complete touched tiles, including empty removal
       -> coalesce display versions without dropping FIFO source samples
       -> ready regions supersede older assembly; retain remote restoration/buffers
       -> same-capacity topology/position updates reuse GPU buffers; growth recreates
       -> color updates material parameters without geometry replacement
       -> document-wide changes / grid resize invalidate all tiles
       -> ready worker-installed Shape coverage also invalidates its GPU fill
       -> preserve float color/alpha, fan geometry, offset and disabled backface culling
       -> PDI draws only drafts, outlines and controls (fill fallback on unavailable publication)
  -> Ctrl+Z / Ctrl+Y
       -> restore transactional document (one whole stroke / committed edit)
       -> final Undo client refreshes Layer/Shape Details and viewport caches
       -> reset source block index, including restoration with unchanged counts
       -> compare document revision with last successful Save checkpoint
  -> Save
       -> finish accepted interaction; complete resident opening / exact FIFO coverage
       -> create hidden storage actor if missing
       -> compact unused/orphaned source through shared vertex-ID remapping
       -> keep no-op source/index; invalidate index only if geometry changes
       -> copy authoring triangles, Shape controls/ownership and retained erasures
       -> unchanged geometry/GUID rows: reuse runtime triangles/BVH
       -> otherwise remap shared vertices, resolve runtime Layer rows and select BVH medians
       -> unchanged geometry/rows/enabled policy: compare exact cache without allocation, retain matching stored preview
       -> otherwise serialize current exact coverage; cache miss resolves once and retains it
       -> editor coverage remains stripped from cooked packages
       -> save Level / external actor package
       -> on success, replace independent saved-document checkpoint
       -> log finalize/runtime/preview/packages/checkpoint milliseconds
  -> Discard (right of Save)
       -> revert unfinished stroke and cancel draft / queued creation jobs
       -> restore latest successful Save (opening document if never saved)
       -> restore failed-save actor data / remove failed-attempt-created actor
       -> clear Shape selection and refresh Details / viewport caches
       -> one Undo restores committed discarded edits; Redo discards again
       -> no package Save and no editor-wide history reset

close Edit mode tab
  -> request edit-mode deletion
  -> discard uncommitted shape draft
  -> destroy transient Level-owned fill actor/components; engine releases render buffers
  -> optional dirty-data save prompt
  -> invalidate Level viewports
  -> notify preview coordinator that actual Edit Exit has finished
  -> Show requested: next preview ticker restores read-only mode from saved data
  -> Show off: no Layer overlay remains

Show already on -> open Edit (menu or mode selector)
  -> retain checked Show intent
  -> suspend read-only editor/PIE fill and release its caches
  -> Edit alone displays its transient working document
  -> close Edit: wait for actual deferred Exit and save/discard handling
  -> next preview ticker restores read-only mode, using saved coverage or legacy progressive fallback
  -> explicitly turning Show off during Edit cancels this restoration and keeps Edit open

Tools -> Show Mesh Camera Layers
  -> deactivate Edit mode if active
  -> record Show-on intent; activate read-only Preview mode after actual Edit Exit
  -> snapshot triangle arrays/Layer metadata per loaded storage actor
  -> worker loads saved coverage in one batch without spatial resolution
  -> legacy/invalid cache: worker clips/resolves/exports; no World or UObject access
       -> compute global bounds/cell size; bin triangles into 32x32-cell tiles
       -> resolve tiles near captured view first; no distance exclusion
       -> try an 8x8-cell final startup region; exclude it from the remaining regular tile
       -> resolve all competing Layers per tile, then enqueue final geometry immediately
       -> game thread adopts batches while remaining tiles are still resolving
       -> terminal marker follows all queued batches, with total triangle accounting
       -> exact snapshots reuse bounded local-geometry cache across Show/editor/PIE
       -> cached tiles copy/publish individually in the new view's order
       -> same-count source/Layer changes miss cache; fitted World vertices never enter it
  -> Level Editor: worker prepares bounded native meshes
       -> one-sided editor material: disconnected reverse faces at identical heights/XY
       -> <=1024 total triangles per chunk including both windings; no duplicate for two-sided material
       -> core ticker / Preview EdMode Tick share one AdvancePreview per engine frame
       -> stationary/throttled views do not gate ready results; never wait
       -> soft 2 ms checked between registrations, <=16 chunks/frame safety cap
       -> source-Level temporary Actor uses non-selectable persistent GeomMaterial meshes
       -> visible in normal editor and Game View (G)
       -> RF_DuplicateTransient + bIgnoreInPIE prevent editor copies entering PIE
       -> invalidate static views on publication and two following frames, then stop
       -> while PlayWorld exists: cancel unfinished editor builds, retain displayed components
       -> on return: restart interrupted documents; completed caches survive
       -> PIE-ending cannot block editor resumption after PlayWorld clears
  -> PIE: worker exports each tile mesh and reserves that batch's projection-cache capacity
  -> queue disposable PIE floor fitting per storage document
       -> reuse source-XYZ samples within each batch; retain XY boundaries and source data
       -> fit/publish current batch before adopting its successor, without waiting for the document future
       -> all-object hits -> nearest eligible upward-facing floor
         -> Visibility-blocking collision or rendered opaque/masked StaticMesh
         -> include WorldDynamic/PhysicsBody; reject non-rendered volumes and Pawns
         -> clear highest rendered StaticMesh within 10 world cm above that fixed floor
         -> preserve distinct storeys; no chained lifts or authored-data changes
       -> all PIE worlds share soft 4 ms fitting / 2048-query safety cap per tick
       -> discovery/upload cannot spend that fitting budget
       -> discover/prune all documents, then resume round-robin fitting
         -> <=64 queries per document visit; next tick starts at unserved job
       -> publish fitted chunks before whole-document completion
         -> first document chunk <=64 triangles, later chunks <=1024 across tile batches
         -> soft 2 ms / 16-chunk safety cap globally, one per round-robin visit
         -> separate saved publication position prevents document starvation
         -> source PIE Level owns construction Actor and persistent components
         -> depth-tested, two-sided fill; opaque characters occlude it
       -> fitting completes; continue bounded publication until all tails appear
         -> keep existing chunks; no whole-document consolidation upload
         -> initialize persistent mesh buffers once; ordinary drawing reuses them
         -> streaming ticker maintains weak per-storage cache
         -> transform changes move Actor without rebuilding geometry
  -> after any editor/PIE preview chunk is published, weak-register its Actor for view routing
       -> ordinary view families in that world use LandscapeLODOverride=0 by default
       -> near/far terrain stays at the same LOD; cached mesh height/depth policy stays unchanged
       -> captures/unrelated worlds opt out; no global CVar or Landscape asset mutation
       -> Show off / last Actor removal / PIE ending leaves later view-family LOD untouched
       -> CCS.Editor.MeshLayers.StabilizeLandscapeLOD=0 opts out while keeping Show on
  -> CCS.MeshLayers.DebugNextQuery in the PIE game console on request
       -> arm one weak world-scoped request; do not query or read a Pawn
       -> next actual business Query/Update reports caller policy/origin and failure reason
       -> NativeRay reports original-segment saved intersection and signed blocker separation
       -> compare actual blocking surface with nearby enabled native source heights
       -> report loaded-but-unregistered documents without repairing their registration
       -> consume once; later calls resume silent operation; Show is not required
  -> CCS.Editor.MeshLayers.DumpPIEPreview on request
       -> log pending state, triangle counts and floor-fitting statistics
       -> log geometry reuse and elapsed worker preparation/adoption wait
       -> if a player Pawn exists, compare source/submitted/floor heights at its feet
         -> complex/simple hits, Actor/component identities and StaticMesh candidates
         -> submitted triangle intersections distinguish absent from buried coverage
  -> PrePIEEnded / Show off / Edit mode / module unload
       -> cancel background geometry/fitting and destroy preview Actors; toggles never wait
       -> module unload drains cancelled jobs and joins its owned pool before unloading code
       -> module unload also drains in-flight render families before releasing the view extension
       -> unregister owned primitives before PIE Scene release
       -> teardown routing stays disabled until next PostPIEStarted
```

Runtime:

```text
storage actor BeginPlay
  -> prepare local-space BVH if load did not already build it
  -> register with MeshWorldSubsystem
  -> preload each enabled Layer's selected Profile family asynchronously

business obtains its current supporting ground
  -> ordinary Character Walking: CurrentFloor.HitResult, after IsWalkableFloor
       -> validate contact at stair edges; line fallback may retain an earlier sweep ImpactPoint
  -> custom movement/NavWalking: business-selected valid ground FHitResult
  -> GroundQueryParams: SurfaceTolerance only (default 5 cm)
business -> MeshWorldSubsystem.QueryMeshLayer / QueryMeshLayers
  -> validate blocking nonpenetrating ground and live same-world Component
  -> use ImpactPoint XY, not capsule center Location
  -> exact saved-triangle/BVH query within ground Z +/- tolerance
  -> validate each Layer's own intersection; never search outside the ground band
  -> report saved triangle SurfacePosition and absolute ground height separation
  -> return data only; no effects or scene traces

business -> MeshWorldSubsystem.UpdateMeshLayers(explicit local PC, GroundHit, GroundQueryParams)
  -> same ground matching; invalid/missed ground exits old membership
  -> diff current membership against per-player ActiveLayers
  -> ready new Layers enter bottom-to-top; pending lower Layers delay higher entries
  -> recheck membership on each business call; leaving cancels pending entry
  -> each ready entered Layer dispatches its Profile.Type exactly once
       -> CameraType: capture currently active Director
            -> push unique temporary Context from Mesh + Layer name + GUID
            -> activate CameraType + Transition + supported Activation fields
            -> reference source = captured current Director
            -> construct Camera, resolve active Modifier candidates by tags
            -> apply exposed parameter/variable overrides
       -> Modifier: duplicate templates under PCM
            -> PCM.ReplaceModifiers(..., true) once
       -> Action: reflect K2-exposable template properties
            -> parse overrides and resolve per-player Actor/Delegate sources
            -> PCM.AddCameraActionFromAsset; record exact instance
       -> Patch: parse exposed parameter/variable overrides
            -> active Director.PatchManager.AddPatch; record manager + handle
  -> unchanged membership: no reactivation, loads, or retrigger
  -> pending legacy mixed Profile: warn, skip until Type confirmed
```

Layer exit:

```text
CameraType -> pop only owned temporary Context; resume lower Camera
Modifier -> remove only owned duplicates; refresh active selection
Action -> remove only recorded instance, if still registered
Patch -> original manager.ExpirePatch(recorded handle); retain exit envelope
Natural Action/Patch expiry -> no retrigger while Layer remains active
business stops integration -> ClearMeshLayers(explicit PC); no polling resumes it
PC/PCM EndPlay / document unregister -> release owned scopes without new entries
Last storage using a Profile unregisters -> cancel/release its preload resources
```

Nested Camera Layers:

```text
enter outer red Layer
  -> push red temporary Context and activate red CameraType
enter inner yellow Layer
  -> keep red Layer active
  -> yellow CameraType Profile pushes yellow temporary Context
exit yellow
  -> pop only yellow Context
  -> resume original red camera instance
  -> refresh ModifierManager selection without rebuilding red
exit red
  -> pop red Context
  -> resume original gameplay camera instance

Camera construction failure
  -> immediately pop empty temporary Context
  -> leave gameplay camera unchanged

Independent Action/Patch Layers overlapping red
  -> trigger on entry against current PCM/Director
  -> do not push Camera Contexts
  -> exit removes exact owned effects; other same-class/asset effects survive
```

Starting inside works on the first explicit Update. The subsystem has no Tick.
Streamed storage registers/unregisters with its Level lifecycle. An upper GroundHit
cannot match a lower painted floor outside SurfaceTolerance, even if the upper
floor has no Layer. Each Layer must intersect the short segment at ground XY.
No SurfaceId is added and saved geometry does not change.

Example business-side C++ integration, after movement, where the Character's
CurrentFloor contact has been validated against the painted surface:

```cpp
// GroundQueryParams is configured once and reused.
MeshGroundQueryParams.SurfaceTolerance = 5.0;

if (Movement->MovementMode == MOVE_Walking && Movement->CurrentFloor.IsWalkableFloor())
{
    MeshSubsystem->UpdateMeshLayers(LocalPlayerController,
        Movement->CurrentFloor.HitResult, MeshGroundQueryParams);
}
else
{
    // This business policy exits on jumping/losing ground.
    MeshSubsystem->ClearMeshLayers(LocalPlayerController);
}

// Also Clear on disable/unpossess when this integration stops making calls.
```

QueryMeshLayers uses the same GroundHit/params and only returns Layer data.
GroundHit.ImpactPoint is the sample location. The caller supplies current contact,
walkability and any custom movement/airborne behavior. A business scene Trace/Sweep
can use its own Channel/Profile, distance, complex collision and ignored Actors;
those are not fields of the Layer query. The plugin adds no implicit scene trace.

Blueprint: after movement, inspect CurrentFloor/WalkableFloor, pass its HitResult
to Update Mesh Layers with local PlayerController and Make Mesh Ground Query Params.
At stair edges this example needs an explicit contact-validation policy:
UE5.6's SetFromLineTrace keeps the old capsule sweep ImpactPoint while replacing
the normal/component with the line hit. IsWalkableFloor alone does not prove that
the point lies on the line's tread. A caller needing exact tread contact supplies
its validated scene hit; merely increasing SurfaceTolerance does not fix an XY
coverage hole and can merge neighboring storeys.
Clear on loss of ground or integration shutdown according to the business policy.
Old WorldPosition and collision-policy pins/Make struct nodes need refreshing or
recreation after a full IDE build and editor restart. SurfaceTolerance bounds height
matching; large values can merge nearby floors. Existing documents and Layer
authoring Channel remain compatible and receive no per-triangle fields.

## 8. In-Place Modifier Value Transition

```text
PCM.AddModifier / RemoveModifier
  -> ModifierManager scans candidates bucketed by exact Node Class
  -> Node Type branch elects one winner per checked Property
       -> overlapping Property: Priority, then registration order
       -> disjoint Properties: different Modifier assets may coexist
  -> Custom branch keeps one legacy whole-node winner
  -> diff old/new winners by (exact Node Class, Property)
  -> if any changed asset uses ReactivateCamera
       -> existing ReactivateCurrentCamera path
       -> Evaluation Tree receives the normal pose transition
  -> otherwise
       -> RunningCamera.ReconcileInPlaceEffectiveModifiersFromAssets
       -> scan every matching runtime node once
       -> resolve previous vs. desired winner for every Property
            -> new owner: desired asset Enter Value Transition
            -> changed owner: desired asset Replace Value Transition
                 -> null Replace preserves legacy priority selection
                      -> desired priority >= previous: desired Enter
                      -> desired priority < previous: previous Exit
            -> removed owner: previous asset Exit Value Transition
            -> no owner: preserve an already-running Exit unchanged
       -> cache property/pin bindings and live-node baselines

next Camera.TickCamera
  -> existing per-frame memoization guard
  -> advance cached Modifier value clocks once
  -> before each affected node tick
       -> read current lower wire/K2/default value when needed
       -> blend or step the checked property
       -> ResolveAllInputPins skips the owned field
       -> node evaluates normally into a new live pose

exit completes
  -> restore opted-in non-pin baseline, or read current lower pin value
  -> unregister in-place property ownership
  -> normal pin resolver owns the field again
```

No camera is spawned, destroyed, activated, or added to the Evaluation Tree on
the all-in-place branch. New camera construction still applies final effective
values before node initialization and starts with no value-transition history.

## 9. Action Condition During a Camera Blend

```text
PCM.UpdateActions
  -> advance Instant / Duration / Manual once using DeltaTime
  -> do not test pose-dependent Condition against prior blended output
ContextStack.Evaluate
  -> target Camera.TickCamera
       -> node chain produces a camera-local pose
       -> PostCamera MoveTo checks Condition against that local pose
       -> if still short of target, MoveTo changes it
  -> source camera may also tick through a transition reference leaf
       -> its hook cannot expire a persistent Action for the running target camera
       -> a current-camera-only Action bound to this source checks its own hook
  -> transition blends source and target poses
  -> PCM stores the final blended pose for rendering/debug
```

If source is at X=-50 and target remains at X=+50, a 0.5 blend renders X=0.
MoveTo targeting X=0 remains active because its target camera has not arrived.

## 10. Add a Parameterized Action

```text
Action Type Asset
  -> Action template stores Blueprint logic and authored defaults
K2 Add Camera Action
  -> connected TargetActor pin writes Actor into ParameterBlock
  -> AddActionFromAsset duplicates template, applies TargetActor, registers Action
Camera Tick
  -> CanExecute / OnExecute read instance TargetActor and local pose
```

Another call site can pass a different Actor to the same asset. Each Action
instance keeps its own value and execution state; the asset remains unchanged.

## 11. PIE Camera Trial To Asset Default

```text
Debug picker -> Live Edit toolbar (or global Live Editing page)
  -> select PIE world/camera -> snapshot connected Start execution order
  -> display read-only horizontal Node Chain: Start -> nodes -> Output
  -> select node -> lower Runtime Parameters section shows its native Details
  -> switching nodes retains prior trials and pending defaults
Native Details edit (scalar / array / struct / owned subobject)
  -> route event to root authoring parameter
  -> update separate per-node trial storage -> refresh that node's caches
Next normal node evaluation
  -> normal Modifier/wire/input resolution continues
  -> exchange trial values in -> FirstTick/Tick -> exchange lower values back
  -> preserve camera/transition instances and same-frame DAG cache
Apply to Asset
  -> create isolated candidates -> remap edited roots only
  -> preflight source changes, authoring references, wired/exposed pin survival
       -> any failure retains source and trial unchanged
  -> copy edited fields/owned objects into original graph templates
  -> update direct/compound defaults -> prune obsolete undriven compound overrides
  -> reconstruct pins under sync guard -> SyncToTypeAsset once
  -> normal Save; live trial remains active
Reset Trial
  -> remove trial bindings -> rebuild node caches from current drivers
  -> panel shows current driver values -> rebase source conflict snapshots
Undo/Redo
  -> restore source asset + graph state -> rebuild visible pin defaults/links
  -> graph notifications cannot sync while GIsTransacting
```

BeginPlay and disconnected/data-only nodes are excluded. Editing a cached node
may restart that node's temporal state; it does not recreate the camera.
Apply stores authoring defaults, preserving wires, caller overrides and Modifier
configuration. Pending-save state and active-trial state are independent.
PrePIEEnded detaches runtime targets; typed pending defaults remain until Apply,
Reset or window close. PIE-only actor references cannot be saved as defaults.

## 12. Shot Authoring: Templates And Legacy Sequence Sources

The legacy Sequence actions below apply to existing detached ShotAssets and legacy
Shot sources. Named library templates create independent Camera Instance drafts;
their insertion path is described in the Camera Instance draft flow below.

```text
Open an existing ShotAsset or legacy Shot source in Shot Editor
  -> Edit / Subjects -> configure slots and assign actors
  -> Edit tab -> Follow / Aim / Lens & Focus / Motion / Subjects
  -> Subjects A/B roles -> Compose drag / numeric fields write that same Shot
       -> one pre-gesture transaction snapshot
       -> Changed requests preview without host Interactive broadcasts
       -> release posts one host ValueSet and commits one Undo entry
Sequence tab -> choose Level Sequence -> Add Shot to Sequence
  -> focus/open matching Sequencer -> preflight range/cut/track conflicts
  -> one transaction: Shot camera binding -> Shot Track -> labelled Inline Section
  -> subject actor bindings -> clear literal actor references on the Section
  -> own camera Spawn coverage -> new Camera Cut (or reuse covering same-camera cut)
  -> extend unlocked playback range -> select/jump/camera-cut preview
  -> bind Shot Editor to created Section
Paused in-range edit
  -> resolve full binding IDs relative to owning sequence
  -> replace existing LS component override Shot, keep row/transition/alpha
  -> invalidate isolated camera frame cache -> EvaluateOnce(0)
  -> Shot solve / overlap -> patches -> native CineCamera
  -> Shot Editor renders real world with final camera view
```

Dialogue Set requires two subjects and creates consecutive two-shot / shoulder
A / reverse B sections on one camera. Duplicate appends a complete section copy
and extends its camera spawn coverage. Creation refuses conflicting existing
cuts/Shot sections; it never resizes/rebinds those cuts. If creation fails after
mutation, the helper ends and undoes its own transaction.

Presets -> Save as Preset captures mesh/actor/relative mesh transforms, removes level actor
identities and creates a ShotAsset through the native dialog. Restore copies
composition into the current host while retaining its subject identities,
components, bones, offsets and Section bindings. Editing a referenced preset
Section never changes the shared asset.

IDE/editor acceptance after a full UE5.6 build and restart:

1. Open a one-Subject ShotAsset and bind a character in Edit. Drag distance,
   angles, frame position, FOV, aperture and focus: preview changes before
   release; one Undo restores the entire gesture. Restore a preset twice: pivot
   does not accumulate an offset. Save a preset and verify mesh pose/pivot after
   reopening it with the level closed.
2. Open a two-Subject shoulder ShotAsset, bind two animated characters, add to an empty
   Sequence. Inspect camera/Shot Track/subject bindings/Spawn Track/Camera Cuts;
   scrub and play. Paused numeric and handle edits must not respawn subjects or
   flash reference pose. Rotate the subjects independently; pair placement
   stays relative to the two pivots. Swap A/B, reorder, choose a component/bone,
   and Undo/Redo each action.
3. Create Dialogue Set, duplicate a clip, then Save/reload Sequence. Confirm
   binding identities, labels and camera spawn lifetime. Refuse creation inside
   an unrelated cut and leave its range/identity intact. Verify one Undo removes
   the created set including its binding/tracks/cut; Redo restores it.
4. Open a three-Subject ShotAsset, bind three actors; move each actor and adjust frame fill.
   All subjects participate. Applying a preset with a different subject count
   is refused without modifying the source.
5. Scrub an authored overlap and enable a Patch Track. Editing the incoming
   Shot at a fixed playhead must keep blend progress/row ordering and show the
   patched native camera. Check constrained/unconstrained filmback and resize
   the tab: handles stay inside the rendered image. Pin an inactive Shot;
   editing it must not drive another active camera. Cross a local camera cut,
   then enter Inspect: the editor retains its explicitly selected source.
   Repeat at 100%, 125%, 150% and 200% desktop/editor DPI: the Aim disc's center
   must respond to hover/click/drag at its visible location. Test Placement in
   AnchorAtScreen and dead/soft zone edges. Resize a letterboxed view and check
   one Undo restores the drag. AnchorOrbit/FixedWorldPosition hide the Follow screen marker; NoOp hides Aim.
6. Check Possessable and Spawnable subjects, focused subsequences (including
   parent-sequence subjects), and reject a subject spawned by another player
   without creating any binding. Check missing
   bindings, locked Sections/read-only sequences, closing Sequencer, deleting
   the active host and reopening the tab. Compile/run the
   `ComposableCameraSystem.ShotAuthoring.*` automation group in the editor.
7. Resize/dock the tab, drag the vertical divider, and switch all task/Edit tabs.
   Preview remains visible; flat parameter groups stack; each page scrolls and Advanced
   uses only its native Details scrolling. Verify the selected tab survives
   source refresh, reorder and Undo/Redo. Begin a numeric gesture and confirm
   navigation cannot remove it before commit; page switching alone creates no
   Undo entry. In Edit/Subjects, change an actor and confirm refresh
   occurs once rather than continuously. Check 100/150/200% editor DPI, long
   asset names, empty draft and locked Section layouts.
8. In Follow, switch AnchorOrbit / AnchorAtScreen / FixedWorldPosition.
   Check basis subjects/direction, screen coordinates/zones and world XYZ in
   the corresponding modes; values survive switching away and back. Configure
   single/weighted/world anchors and per-subject weights. Screen placement
   requires LookAtAnchor and different Follow/Aim anchors. In Aim switch
   LookAtAnchor / NoOp; ignored screen/zone rows hide. Check Roll and RollSpeed.
   Native numeric dragging refreshes preview before release and one Undo restores
   the gesture. Scrub during that gesture: the source stays fixed and structural
   refresh waits until commit. Expanded sections remain
   open after a parameter commit. Checkbox and Enum edits update visibility/enabled
   state without recreating native controls. Run ShotEditor.FollowLookAtParameters
   and ShotEditor.RetainedBooleanEnumRows in editor.
9. In Lens & Focus, switch both FOV modes and all four focus modes. Author FOV
   min/max, aperture 0.7 and 64, and single/weighted/world custom focus anchors.
   Hidden values survive switching away. In Subjects, edit offset, local-space
   flag, bone enable, mesh-forward basis, all bounds shapes/cache policies,
   periodic interval and fractional contribution weight. Expand Preview model
   and edit mesh plus both transforms in isolated preview. Verify all edits
   update the correct subject, live preview and one-step Undo. In Motion, check
   depth/FOV/roll and Follow/Aim X/Y response without the old artificial 30
   ceiling. Reorder/remove subjects, switch assets/Sections, Undo/Redo and check
   expansion and refreshed handles. Actor assignment still creates/preserves
   full relative bindings. Run ShotEditor.LensFocusSubjectParameters in editor.
10. In an empty editor/zero-subject Shot, choose Add Subject in Create or Edit /
    Subjects and assign an actor or preview model. Add Selected Actors appends
    one/multiple selected actors, preserving old composition and subject roles.
    Verify one-step Undo/Redo, locked/read-only rejection, structural refresh and
    per-subject expansion. In a referenced preset Section, append only changes
    its local snapshot. Focus its owning Sequencer when adding actors; verify
    Possessable creation, existing/nested Spawnable binding reuse and full batch
    rollback on invalid/foreign-player subjects. Existing weighted-anchor lists
    are not automatically expanded. Run ShotAuthoring.SubjectAppend and
    ShotAuthoring.SectionSubjectAppend in editor.

11. Repeatedly commit Distance, direction/offset XYZ, FOV, aperture and subject
    weight. Page widgets/scroll offset stay stable; preview responds without a
    panel-wide flash. Switch basis and nested anchor modes: only that parameter
    section changes its visible fields without reconstructing controls. Toggle
    screen zones and Subject bone/local-space flags; change bounds/cache, FOV and
    focus modes with no panel-wide flash. Repeat after Undo/Redo, subject append,
    reorder and source swap, which must still refresh native handles. Run
    ShotEditor.PersistentParameterPages and ShotEditor.RetainedBooleanEnumRows.
12. With Guides enabled, switch Follow through Orbit / AnchorAtScreen / fixed
    position and Aim through LookAtAnchor / NoOp. Select Edit / Aim for its
    marker; switch to Follow, Lens, Subjects and Create to hide it immediately.
    Select Edit / Follow with AnchorAtScreen for its point, zones and projection;
    Aim, Lens, Motion, Subjects and other task pages must hide them. Test cached
    clicks and captured drags immediately after navigation, before repaint; return
    to Follow to restore controls. Run ShotEditor.FollowGuideSelection.
    Only effective screen handles appear; test clicks immediately after mode changes as well as after repaint.
    Select a Character and actors with Box/Capsule components in the main level
    viewport. Shot preview must hide engine helpers while its own active guides
    remain usable. Main level viewport helper settings stay unchanged. Toggle
    Level preview off/on; grid appears only in isolated preview. Run
    ShotEditor.PreviewDisplayPolicy. Inspect saved presets in isolated preview
    after bounds/mesh/transform edits and history refresh; visuals stay current.
13. In Compose, scroll repeatedly and drag/release Aim and zone edges. Numeric
    controls update while page/control identity and scroll positions remain
    stable. Each wheel click and full drag remain one Undo step. Repeat in an
    Inline Section and section-local preset override, with Sequencer paused.
    Run ShotEditor.ViewportValueCommits alongside PersistentParameterPages.
14. Set the output camera Filmback, lens squeeze and Crop to portrait, square and
    2.39:1. Resize the window and sidebar divider; image and floating tools stay inside
    that aspect frame. Repeat isolated preview, Inspect, inactive pinned sections
    and a spawnable outside its spawn interval. Check anchor clicks/drags under
    black margins and mixed DPI; source camera flags stay unchanged. A standalone
    preset uses the native CineCamera default. Run ShotEditor.CameraAspect.
15. Check the compact task row: Level Preview stays right,
    captions center, task buttons remain 28 units high. Add Selected Actors and
    Save as Preset remain fixed width even in a wide pane. Header strips keep
    a lighter muted-gray shade, without green. Primary tasks keep the full accent, while selected Follow/Aim
    subtabs use a softer teal/gray mix. Parameter-page buttons use native Unreal
    gray, including hover/pressed/disabled feedback. Run
    ShotEditor.CompactActions and ShotEditor.CompactNavigation.
16. In Create, Edit / Follow, Aim, Lens, Motion, Sequence and Presets, all
    configuration and actions appear in the left parameter column. Check template,
    sequence destination/duration and preset apply/restore remain accessible.
    Behavior, anchors/zones and lens/focus stay together in their section.
    Resize wide/portrait previews: the screen bezel follows the actual image,
    its outer edge meets the right pane, and the inner image retains camera aspect.
    Check all four bezel edges remain outside the picture; the margin is not
    outlined as a whole pane. Change scalar values and drag guides: parameter pages retain
    identity/scroll. Run ShotEditor.ParameterPageContents,
    PersistentParameterPages, RetainedBooleanEnumRows and CameraAspect.
17. Add two or more Subjects. Collapse/reopen each whole Subject. Expand
    Component / pivot and Preview model; all four sections use matching headers
    and occupy a complete row at every window/divider width. The two up/down
    square buttons are absent. Assign actors, Undo and swap sources without stale
    indices, missing fields or lost fold state. Check Motion retains response
    parameters but omits its extra Aim title and two help lines. Presets uses an
    open-folder icon. Run ShotEditor.SubjectLayout and LensFocusSubjectParameters.
    Check the same Shot Editor art on tab, Tools, type-asset toolbar, Sequencer
    Edit Shot and Content Browser ShotAsset icon/thumbnail.
    Add subjects in Edit / Subjects: existing cards, actions, folds and scroll
    containers stay in place. Use the trash icon in a folded header; check its
    full icon/tooltip across widths/DPI and delete first/middle/
    last subjects and re-add to the empty list. Remaining Anchor, weighted lists,
    pair basis and Section overrides keep their actor identities; deleted direct
    references become unresolved. Check one-step Undo/Redo and edit a remaining
    subject's native weight/offset field after indices shift. Repeat Inline and
    asset-reference sections; locked sources and captured transactions refuse
    deletion, and shared presets remain unchanged. Run ShotEditor.SubjectCollection
    and ShotAuthoring.SubjectRemoval alongside SubjectDeleteIcon, SubjectLayout
    and SubjectAppend.
18. Hold window height constant, widen then narrow: Preview grows/shrinks within
    the right column at camera aspect. Once height-limited it stays fitted.
    Make the window shorter: image shrinks and left parameters remain scrollable.
    Drag the vertical divider horizontally and change Filmback/Crop between wide,
    square and portrait. Both columns keep the full available height; no parameter
    page appears beneath Preview. Repeat across DPI settings; current source,
    native controls and Undo stay intact. Run ShotEditor.AdaptivePreviewResize
    alongside CameraAspect and PersistentParameterPages.
19. Select Edit / Follow, Mode = AnchorOrbit, enable Guides and Compose. Drag
    the lower-left latitude/longitude globe horizontally and vertically; camera
    orbits at constant distance in World/Subject/TwoTargetAxis bases. Check Ctrl
    fine movement, Shift fast movement, yaw wrap, pitch limits and single Undo.
    No parameter page flashes on release. Wheel during a drag does nothing;
    release then wheel changes distance normally. A click without motion creates
    no commit. Switch to Aim/Create, AnchorAtScreen/FixedWorldPosition, Guides off,
    Inspect and locked/read-only sections; hidden/disabled controls cannot
    write through stale hits. Resize and repeat at mixed DPI.
    No separate Anchor point covers the subject in the 3D scene. Change
    SingleTarget/component/bone/offset, weighted centroid and fixed-world anchors;
    no orbit-center point appears in Compose or Inspect. The lower-left globe
    remains visible and retains its existing drag/distance behavior.
    Run ShotEditor.OrbitControl, SubjectGizmos and PreviewOverlayLayout alongside ViewportValueCommits.
20. Enable HUD in wide, narrow and portrait previews. Camera / Composition headers
    and label/value rows replace the old plain-text block and bottom strip. Check
    pose/optics, authored -> effective damping, resolved/behind/unresolved/NoOp Aim
    states and screen drift. Camera sits above Composition, sharing the left edge
    at the upper-left image inset; both are about 21% larger at regular sizes.
    Resize by half: panels, text and spacing shrink by half, with all eight
    Camera and nine Composition rows retained. In very short frames the full
    stack shrinks to keep an eight-unit gap above Orbit. Switch Follow/Aim or toggle Guides:
    HUD position stays fixed. Check the image border, floating tools and orbit
    globe remain usable. Run ShotEditor.PreviewOverlayLayout. HUD and Guides remain
    independent view toggles and leave Shot data/Undo unchanged.


21. In Edit / Subjects with Guides and Compose enabled, inspect Pivot /
    Bone base points, effective Offset pivots and heading triads. Only Subject
    names and XYZ labels appear; Pivot / offset-space / weight summaries remain
    hidden. Subject names match the parameter page and follow visible
    effective pivots with Guides on.
    Drag RGB axis endpoints in world/local space; repeat with a rotated named
    component and a bone/socket pivot. Set ManualExtent and drag both faces of
    X/Y/Z: only that nonnegative half-extent changes, symmetrically about the pivot.
    Auto bounds show read-only. None removes the box. Manual FOV and zero weight
    keep configured boxes gray; fit contributors remain green/yellow. Check Ctrl/
    Shift, one-step Undo/Redo, no-op clicks and no parameter flash on release.
    Test level/binding/proxy sources, portrait/letterbox and 100/150/200% DPI.
    Resize Preview, switch page/source/component/offset frame/shape or change subject count:
    stale hits cannot write. Guides off hides all; Inspect/locked sources
    disable editing. Near camera-facing axes cannot be grabbed. Main-level
    Capsule/Box helpers stay hidden. Run ShotEditor.SubjectGizmos,
    ShotAuthoring.PivotTransform and ComponentPivotAndBounds alongside
    ViewportValueCommits and RetainedBooleanEnumRows.

22. Check original-preview compatibility in isolated and Level preview, with an
    active Inline Section and a section-local preset override. The mode row shows
    only Compose/Inspect; use 1/2 to switch. Press 3 in each mode: it does not
    change mode or show a Free-exit request. Compose wheel and Alt+RMB Roll each produce one Undo;
    drag Follow/Aim anchors and soft/dead zone edges (Shift mirrors the opposite
    edge). Inspect retains native orbit/pan/dolly while lens/focus/Roll stay live.
    Reset restores the solved pose. Leaving Inspect offers Save/Discard/Stay;
    Save reproduces the inspected pose through the solver. Check HUD/Guides,
    fit bounds, source animation and preview meshes. Focus each mode and check
    Ctrl+Alt+C copy, Ctrl+B browse, save and Undo/Redo. Lock the section or make
    its sequence read-only: no Shot writer, including Inspect Roll, may change
    values; Inspect navigation and keyboard shortcuts remain usable. Lock during
    a captured drag, then move/release before the next Tick: no subsequent writes
    and no stuck transaction. Run ShotEditor.CameraModes and PreviewCompatibility
    with ModeSwitchPrompt, ViewportValueCommits, OrbitControl and SubjectGizmos. Native navigation,
    keyboard/clipboard and rendered active-CineCamera checks require an attached
    UE window; the isolated fixture does not cover those engine integration paths.

23. In isolated Compose preview, make the used Follow/Aim subject slot invalid.
    The pose stays where it was, optics remain live and the status names the
    affected subject/anchor plus the retained pose. Show parameters opens the
    related native group and scrolls/highlights it without an Undo entry or
    control rebuild. Restore the source and check that status clears. Also check
    coincident AnchorAtScreen seeds, invalid basis subjects, missing framing bounds
    and bounds-fit FOV limits. Native active-Section preview must not label a
    final blended/patched FOV as the source clamp. Free-exit and stale-host
    messages retain priority. Repeat navigation on locked sources and during a
    numeric/viewport drag: read-only navigation is allowed, active gestures are
    not interrupted. Warnings appear/disappear after the gesture, preserving
    the preview image geometry during it. Run ShotEditor.ActionableDiagnostics.

24. Resize the divider, choose a task/Edit subtab, fold a Subject and its native
    preview/parameter groups, and set HUD/Guides. Close and reopen Shot Editor,
    then restart the editor and reopen it: those user/project preferences restore.
    Edit / Subjects folds persist by role/index. Level preview, source
    binding and Compose/Inspect remain session state. No asset dirty state or
    Undo entry results from preference changes. Check a narrow window with a
    saved wide split, plus malformed/missing settings. Run
    ShotEditor.WorkspacePersistence with AdaptivePreviewResize,
    PersistentParameterPages and SubjectCollection.

25. In LevelSequence, add two Subjects and assign their sequence actors. Open
    Follow anchor and both Orbit basis pickers: selected labels and menu entries
    include Subject A/B plus their binding names. Repeat Aim, custom Focus and
    weighted-centroid entries. Rename a binding and scrub outside a Spawnable's
    active range; its authored name must remain visible. Switch Sections and
    confirm labels follow that Section. Standalone preview-only/empty subjects
    show model names or distinct role labels. Run ShotEditor.SubjectIndexLabels.

26. Open a LevelSequence Shot Section and its Edit / Subjects page. The
    Subject actor dropdown lists sequence Actor bindings, including Spawnables
    outside their Spawn/Binding Lifetime range and UE5.6 custom Spawnable actors.
    Pick one while inactive: its binding name remains visible; actor references
    in Section Shot data stay empty. Scrub into its active range and confirm the
    original bound actor drives the preview, with no duplicate Possessable.
    Verify the Level actors submenu, Clear, binding rename/deletion, one-step
    Undo/Redo, nested sequence ownership, locked/read-only Sections and an active
    edit gesture. Switch sources while a menu is open: its old selection must
    not write into the new source. Save/reload the sequence and check local
    binding identity and unchanged shared ShotAsset. Run
    ShotEditor.SubjectBindingPicker alongside SubjectIndexLabels.

These are required manual integration checks; source inspection does not claim
they have passed. Builds and automation are launched in the user's IDE/editor.

### Editor exit with a rolled Shot and automatic Sequence restoration

1. Open a CCS Level Sequence with Camera Cuts enabled. The pre-initialization
   callback clears stale Roll only on eligible unlocked editing views. Native
   Sequencer captures this clean pose, then presents the authored Shot Roll.
2. Exit UE while the sequence is still open. After package-save decisions,
   `OnShutdownPostPackagesSaved` disables CCS cuts, restores native pre-animated
   state and clears residual unlocked editing Roll. UE's subsequent editor-close
   broadcast saves the restored view and records the open asset tabs normally.
3. Relaunch and let UE reopen the sequence. While locked to its Shot, the cinematic
   view still rolls. Close the Sequence: native restoration returns an upright
   editing view. Opening an older session with polluted view config is repaired
   by step 1 before that pose can be captured again.

Run `ComposableCameraSystem.Editor.SequencerViewport.*` in the editor, then
repeat the actual quit/relaunch workflow manually. The tests exercise native
capture/restore in isolated worlds; they do not restart the live editor.

## 13. Runtime Math And Unified Validation

Create a CameraType graph with `Start -> Math: Remap Range -> Field Of View
-> Output`. Wire Remap.Result to FieldOfView.FieldOfView. Set InputMin/Max to
0/600 and OutputMin/Max to 60/120. Expose Remap.Value as a Float parameter named
Speed for an activation-time input. Speed=300 produces FOV=90 each evaluation.

For a changing input, feed Value from an upstream per-frame producer or a graph
variable written before Remap. An exposed parameter alone does not read actor
velocity or create an external per-frame update API. The execution and data
paths are separate:

```text
Start -> producer / SetVariable -> Remap -> FieldOfView -> Output
                  data value ----> Value
                                    Result -> FieldOfView
```

1. Sync persists the math node templates, main execution entries and data wire.
   Rebuild reconstructs them using the existing type-asset representation.
2. Activation duplicates templates and builds independent runtime data blocks.
3. Each frame, the existing input resolver reads Remap's current Value before
   its tick. Remap publishes Result; the later FOV node reads that slot.
4. A Double consumer instead needs `Remap -> Float To Double -> consumer` in
   execution order, plus matching data wires. A Double source feeding scalar
   math uses Double To Float. Neither converter changes camera pose.
5. Build reports missing pins, stale exposed parameters and incompatible wire
   storage/classes. Native Validate Assets uses the same diagnostics without
   replacing stored Build messages or incrementing the preview revision.

For a folder validation, include the relevant CameraType/Patch, Shot/library,
Profile and effect assets. Profiles check the selected family; a reusable Shot
may leave Actors unbound. Validate again after Asset Registry scanning finishes
if a soft reference reports incomplete discovery. Each referenced asset's
contents are validated separately. Validation does not repair data or recurse
through reference cycles.

Added automation covers numeric boundaries, next-frame inputs, independent
instances, graph round-trip, exact Float/Double compatibility and native asset
validation. IDE compilation and editor execution remain pending.

## 14. When To Add Examples

### Camera Instance native authoring flow (2026-10-12; IDE verification pending)

Draft-first entry:

1. Open LS, scrub until its Subjects are spawned. Sequencer + Track > New Camera
   Shot opens an empty draft. In Content Browser right-click > Composable Camera
   System, create a Shot Template Library. Its entries expose only Name and Shot;
   assign existing ShotAssets with different Targets counts/configuration,
   then choose that library in Shot Editor > Create. Choosing the library alone
   must not alter the current Shot. Select a named Shot from the dropdown below
   the library picker to create its independent draft. The closed dropdown shows
   the chosen name; the lighter Create Empty Shot button underneath starts empty
   and resets the template selection.
   Edit / Subjects appears after either action; no Subjects are shown in Create.
   Leave one reference empty: its row must show Missing Shot and remain disabled.
   Edit/Undo a referenced ShotAsset: the choice's Subject count follows the asset,
   new drafts copy the latest values and already-created drafts/Clips stay unchanged.
2. Assign the template's slots from the binding-aware menu; for an empty draft,
   use Add Subject or Add Selected Actors first. Inspect the
   picker while the Spawnable is absent: the binding remains listed. Scrub out/in
   and confirm resolution follows the regenerated actor. Adjust Follow/Aim/Lens
   and offsets; Shot Editor previews the real level before any camera Track exists.
3. In Sequence inspect the read-only duration; drag the handle icon into blank timeline space.
   A snapshot retains values/IDs; the native empty-space asset handler creates a
   fresh instance through the same service as ShotAsset. Existing Track rows use
   OnDrop with the pointer frame. Shift-drop/click uses the playhead. Neither route
   appends to another instance. Cancel and foreign/read-only destinations make no
   camera/Track. Active Camera Cuts inside the new interval are replaced; outside
   fragments remain. Locked active overlaps reject the insertion.
4. The source editor binds the new instance at its start time. Check values,
   Subjects, managed output, Undo/Redo and reopening; then continue with parameter
   Tracks/native keying below. The drag icon and its explanation now appear disabled.
   Run ShotTemplateLibrary.RoundTrip, ShotEditor.TemplateLibrary,
   CameraInstance.SequenceDraft and ShotEditor.SequenceActionWidth; manually test visible preview and drag placement
   in empty/nested sequences, cancellation and several UI scales.

Asset-first entry and shared animation:

1. Drop ShotAsset or CameraTypeAsset. Only InstanceTrackEditor accepts the drop.
   It creates one Shot-named top-level object binding, its managed output and an
   Activation Track with a five-second Section. Another drop creates another
   instance. There is no Camera Instance Outputs folder in the new hierarchy.
   Rename that top row with native Rename/F2. Its name must remain after scrubbing
   and save/reopen; an already-open Shot Editor header and its Recent menu must
   show the same name. Undo/Redo changes both together. Older instance display-name
   overrides normalize on the first idle tick after opening/focusing the LS.
2. Root + > Camera Parameters > Lens / Manual FOV adds a native parameter Track
   and an unbounded Section. Track + adds another explicit interval; the standard
   key button inserts a key. Edit values and curves with ordinary Sequencer controls.
   Existing bounded parameter Sections can use Make Section Infinite in their
   Section context menu; keys stay in place and the change supports Undo/Redo.
3. Double-click a Section or use Open in Shot Editor. Composition instances show
   their quick pages; generic types show exposed inputs. Bind Subjects by metadata,
   including currently inactive Spawnables. Actor identity persists as binding IDs.
   Leave Shot Editor open, close LS, then reopen the same LS and seek inside the
   Activation. The existing parameter view must become editable and display current
   keys without selecting the instance again. Subjects and output preview resolve
   through the reopened Sequencer. Reopening at the same frame discards unkeyed
   preview values; subsequent scrubbing must not rebuild controls. Check
   CameraInstance.SequencerReconnect, plus the visual preview manually.
4. Set Lens to Manual when testing Manual FOV. Enable Auto Key; change FOV at two
   frames. Scrub and reopen: the editor must display each sampled value. Disable
   Auto Key, change an already animated value: keys stay unchanged until the
   native key button captures the pending value. Scrubbing first discards it.
   Time-only updates restore cached defaults and sample into retained editor
   storage, keeping native property controls alive. Source/collection/history
   changes still rebuild the field cache and refresh handles.
   Native manual numeric keying reads the pending value, then the old Section
   curve with unit weight; it must not enter property-blender interrogation.
5. Runtime restores cached defaults, samples active parameter Sections, resolves
   Subjects against the current Sequence instance, evaluates the type and writes
   the managed CineCamera. A gap/muted parameter restores the default. Despawn
   clears the live Subject; respawn resolves the same saved binding again.
6. In Shot Editor > Sequence, Go to Clip selects the bound Activation and frames
   it without moving the playhead. Move the playhead outside that clip and click
   Duplicate At Playhead: a new instance opens in the editor, with the anchor
   start aligned to the playhead. Subjects and curves survive, all key times move
   by the same offset, infinite parameter Sections stay infinite, and output is
   independent. Its anchor Cut replaces overlapping active Cut ranges, preserving
   their outside fragments and rejecting locked active overlaps. Undo/Redo
   removes/restores the whole duplicate. In draft mode, both bound-clip actions
   are disabled; after insertion, the drag icon and description are disabled.
   Clip groups Create above Navigate / Duplicate; all text buttons share full
   column width and centered wrapping labels. Check narrow/wide panels and DPI.
   CameraInstance.ClipActions covers these actions; test visible selection and
   preview manually. Native duplication of the top binding remains supported.
   Move parameter Sections: their keys move with
   them. Move the single activation interval: its generated Cut follows when free
   of conflicts. Delete the instance binding and Undo/Redo; output/Cut ownership
   must remain consistent and no repair transaction may be created during Undo.
7. Reopen a prototype root-Track Sequence: the owner attaches beneath its existing
   output binding in an undoable upgrade; existing curves remain. Add a parameter
   lane for an old channel to transfer its stored ranges/keys. Legacy ShotSection
   assets retain their existing editor/evaluator path.

Required editor checks: close UE, compile in Rider/VS; run CameraInstance.* and
ShotEditor.*. Test two independent instances, native keys/curves/Auto Key,
Subject respawn, generic inputs and preview, Undo/Redo, save/reopen, nested
Sequences, Camera Cuts first frame and MRQ. Confirm a drop targeting an existing
LSActor/ShotActor still creates exactly one instance without appending a legacy
Section or triggering !bWasConsumed. PatchTypeAsset keeps its Patch workflow.

### Ordinary CameraType draft to the existing instance workflow (2026-11-17)

1. Focus an editable LS. Create > Camera Type > Create Draft allocates transient
   InstanceData with real exposed defaults. No camera binding, Track or Cut is added.
2. Edit > Subjects binds Parameters.Subject (or an exposed Actor variable) to an LS
   binding. An inactive Spawnable remains selectable; required unresolved inputs
   withhold output. A level actor can receive a possessable through the same edit.
3. The session's hidden transient LSActor resolves binding IDs into an evaluation
   copy and evaluates the type at Sequence time. Parameter edits preview immediately
   without keys, including with Auto Key on. Actor respawn resolves the same ID to
   the new Actor. Camera/Inspect never reverse-solves or writes a composition Shot.
4. Sequence/Clip drag snapshots InstanceData and calls existing creation. One new
   output binding owns Activation and sibling parameter lanes; its Cut replaces active
   overlaps inside the interval. The temporary preview is released and sampled editing takes over. Auto
   Key, native manual keys, pending preview values and Clip actions keep existing rules.
5. Add a source input: retain overrides, seed the new default, refresh Details once.
   Remove/rename/change an old input: pause the instance, retain bags/slots/curves.
   Restore the source to recover it, or create a fresh draft. Do not reinterpret old
   paths automatically. Source Undo and loaded instances use the same validation.
6. A backwards seek or jump cold-starts ordinary node state at current inputs; a
   continuous forward subframe advances the retained evaluator. Same-time repeats
   do not advance twice. Seek results need not equal continuous damping history.
   Confirm required-input diagnostics, close/replacement cleanup, save/reopen and
   MRQ first-frame/subframe behavior in the editor after a full Rider/VS compile.

### Existing instance recovery and Actor input navigation (2026-11-19)

1. Delete an instance's Camera Cut but retain its Activation and owned output.
   Open Sequence in Shot Editor; the summary identifies the active interval, or
   the first interval when the playhead lies outside all Activations.
2. Set Camera Cut validates that source, output ownership and overlapping locks.
   Reuse interval replacement to trim/split/remove old active Cuts within that
   range. Keep outside fragments and parameter lanes. One Undo restores the old
   Cuts and management; a repeated already-correct request creates no new edit.
   Missing output instead points to the existing explicit output repair action.
   Drag/trim the new Cut in Camera Cuts: a differing range becomes authored and
   is no longer forced back to Activation. Activation/parameter timing is unchanged.
   Undo restores management; another Set Camera Cut restores Activation coverage.
   This also releases manual edits for multi-Activation instances. When moving
   several untouched Activations together, their managed Cuts follow as a batch;
   fixed/locked Cut conflicts still prevent unsafe moves.
3. Open Subjects. An unbound required field, missing binding, unavailable
   Possessable, unspawned Spawnable and mismatched class have distinct messages.
   Moving into/out of spawn coverage changes diagnosis without rewriting the ID.
4. Locate in Sequence reveals the saved local binding even while unspawned.
   Locate Actor requires a live resolved Actor and frames it in the level viewport.
   Neither operation seeks, assigns another Actor, or modifies the type asset.
   A relative external binding is never mistaken for a same-GUID local row.

IDE/editor verification pending: CameraInstance.SetCameraCut, ManualCutEditing,
ManagedCutFollowing, ClipActions,
GenericDraft and ShotEditor.SubjectBindingPicker, plus manual Actor framing and
outliner scrolling with collapsed folders and filters.

Add a new flow when a feature crosses at least two major systems, for example:

- context stack + evaluation tree.
- editor graph + runtime data block.
- Sequencer + gameplay runtime.
- shot solver + patch overlay.
- K2 node + parameter block.
