// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "UObject/Object.h"
#include "ComposableCameraEvaluationTree.generated.h"

class UComposableCameraTransitionBase;
class UComposableCameraInstance;
class UComposableCameraDirector;
class UComposableCameraPatchManager;
class FComposableCameraDebugDrawSink;
class FComposableCameraTransitionEvaluator;

// Forward declaration: inner nodes hold TSharedPtr to tree nodes.
struct FComposableCameraEvaluationTreeNode;
struct FComposableCameraTransitionEventToken;

/** One shared retirement token per camera instance, held by all of its evaluation leaves. */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraEvaluationCameraLifetime
{
	explicit FComposableCameraEvaluationCameraLifetime(UComposableCameraInstance* InCamera);
	~FComposableCameraEvaluationCameraLifetime();

private:
	TWeakObjectPtr<UComposableCameraInstance> Camera;
};

/** Shared retirement token for an active transition across DAG snapshots. */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraEvaluationTransitionLifetime
{
	explicit FComposableCameraEvaluationTransitionLifetime(UComposableCameraTransitionBase* InTransition);
	~FComposableCameraEvaluationTransitionLifetime();

private:
	TWeakObjectPtr<UComposableCameraTransitionBase> Transition;
};

/**
 * Leaf node wrapper: wraps a single running camera.
 *
 * No per-wrapper memoization is kept here. Multiple TSharedPtrs may point
 * at the SAME Leaf-wrapped node (that's exactly what makes the evaluation
 * graph a DAG under the snapshot-RefLeaf scheme) but they all call into
 * the same `UComposableCameraInstance::TickCamera`, which itself
 * short-circuits on `LastTickedFrameCounter == GFrameCounter` and returns
 * the cached pose without re-walking the node chain. Caching at that
 * layer is authoritative for any caller.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraEvaluationTreeLeafNodeWrapper
{
	FComposableCameraEvaluationTreeLeafNodeWrapper() = default;
	explicit FComposableCameraEvaluationTreeLeafNodeWrapper(UComposableCameraInstance* InCamera, bool bInFrozen = false);

	TObjectPtr<UComposableCameraInstance> RunningCamera { nullptr };
	TSharedPtr<FComposableCameraEvaluationCameraLifetime> CameraLifetime;

	/** When true, Evaluate returns the camera's cached pose without ticking it. */
	bool bFrozen { false };

	FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);
};

/** Lifetime of a source tree's patch consumers across root replacements. */
struct FComposableCameraSnapshotLifetime {};

/**
 * Reference leaf node wrapper: a lightweight leaf that re-evaluates a
 * captured SUBTREE SNAPSHOT, not a live Director.
 *
 * Semantics (snapshot, not live):
 *   The RefLeaf holds a `TSharedPtr` to the node that was the source
 *   director's tree root AT THE TIME THE REFLEAF WAS CREATED. Even if the
 *   source director's tree root is later swapped out (e.g. wrapped by a
 *   pop Inner), the RefLeaf keeps pointing at the original snapshot.
 *
 * Why snapshot instead of live:
 *   A live reference produces self-recursion during a pop-while-push
 *   scenario: A.tree.root is now Inner(pop, RefLeaf A, OldA), B.tree.root
 *   is still Inner(push, RefLeaf B, CamB); evaluating A->B -> A loops.
 *   A snapshot captures exactly the subtree that should contribute to the
 *   blend (the original OldA leaf, not the new wrapped root), so the
 *   topology becomes a DAG with no cycles.
 *
 * Ownership:
 *   Captured subtrees retain the same leaf lifetime tokens as the original
 *   tree. Releasing a director root never destroys cameras still reachable
 *   from a snapshot or another resumed leaf. The last token owner retires
 *   the actor. UObject references are separately tracked by the tree's ARO.
 *
 * Debug-only Director pointer:
 *   `DebugSourceDirector` is kept purely for label display
 *   (e.g. "[RefLeaf] -> Director_Gameplay" in the debug panel). The
 *   runtime path never calls through it. Use only the SnapshotRoot.
 */
struct FComposableCameraEvaluationTreeReferenceLeafNodeWrapper
{
	/** Captured subtree to re-evaluate. Non-owning in the UObject sense - `TSharedPtr` keeps the tree struct alive; UObject references inside
	 *  the subtree are tracked via `AddTreeReferencedObjects`. */
	TSharedPtr<FComposableCameraEvaluationTreeNode> SnapshotRoot;

	/** Shared by all references to this source, including COW copies. */
	TSharedPtr<FComposableCameraSnapshotLifetime> SnapshotLifetime;

	/** Source context's PatchManager captured alongside SnapshotRoot so active
	 *  context-scoped patches blend out smoothly during inter-context transitions. */
	TObjectPtr<UComposableCameraPatchManager> SourcePatchManager { nullptr };

	/** Debug-only: the director that provided the snapshot. Used for
	 *  human-readable labels; never dereferenced on the evaluation path. */
	TWeakObjectPtr<UComposableCameraDirector> DebugSourceDirector;

	/** When true, Evaluate returns the last cached pose from the snapshot
	 *  without re-evaluating it. Structural pruning may still remove transitions
	 *  completed through another live path; CachedPose remains unchanged. */
	bool bFrozen { false };

	/** Cached pose from the last live evaluation. Used both for the
	 *  `bFrozen == true` path and as the cheap answer when the caller
	 *  already retrieved it earlier this frame. */
	FComposableCameraPose CachedPose;

	/** GFrameCounter at the last time the snapshot was evaluated. */
	uint64 LastEvaluatedFrameCounter { MAX_uint64 };

	FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);
};

/**
 * Inner node wrapper: wraps a transition that blends between a source (left) and target (right) subtree.
 * Owns its child nodes via shared pointers.
 *
 * Per-frame memoization (same rationale as LeafNodeWrapper): a snapshot
 * DAG can traverse the same Inner node twice in one frame, and
 * `Transition->Evaluate` decrements `RemainingTime`. So a naive re-entry
 * would make the transition run at 2x speed. Cache the blended pose on
 * first access and return it verbatim on every subsequent access in the
 * same frame.
 */
struct FComposableCameraEvaluationTreeInnerNodeWrapper
{
	/** Primary zero-UObject runtime transition evaluator. */
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator;

	/** One start and one terminal notification across live, frozen and COW branches. */
	TSharedPtr<FComposableCameraTransitionEventToken> EventToken;

	/** Optional legacy fallback slot retained only for low-level tests that populate Inner.Transition directly. */
	TObjectPtr<UComposableCameraTransitionBase> Transition { nullptr };
	TSharedPtr<FComposableCameraEvaluationTransitionLifetime> TransitionLifetime;
	TSharedPtr<FComposableCameraEvaluationTreeNode> LeftNode;
	TSharedPtr<FComposableCameraEvaluationTreeNode> RightNode;

	/** GFrameCounter at the last time this node's Evaluate advanced the transition. */
	uint64 LastEvaluatedFrameCounter { MAX_uint64 };

	/** When true, Evaluate returns CachedBlendedPose without advancing Transition or collapsing. */
	bool bFrozen { false };

	/** Blended pose from the last Evaluate at `LastEvaluatedFrameCounter`. */
	FComposableCameraPose CachedBlendedPose;

	FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);
};

/** A node in the evaluation tree. Can be a leaf (camera), a reference leaf (another context's Director), or an inner (transition) node. */
USTRUCT()
struct FComposableCameraEvaluationTreeNode
{
	GENERATED_BODY()

public:
	// This node can wrap a running camera (leaf), a reference to another context (reference leaf), or a transition with children (inner).
	TVariant<FComposableCameraEvaluationTreeLeafNodeWrapper, FComposableCameraEvaluationTreeReferenceLeafNodeWrapper, FComposableCameraEvaluationTreeInnerNodeWrapper> Wrapper;

public:
	FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);

	/** Returns true if this is a leaf node (wraps a camera). */
	bool IsLeaf() const;

	/** Returns true if this is a reference leaf node (wraps another context's Director). */
	bool IsReferenceLeaf() const;

	/** Returns true if this is an inner node (wraps a transition). */
	bool IsInner() const;

	/** Access the leaf wrapper. Only valid when IsLeaf() is true. */
	FComposableCameraEvaluationTreeLeafNodeWrapper& AsLeaf();
	const FComposableCameraEvaluationTreeLeafNodeWrapper& AsLeaf() const;

	/** Access the reference leaf wrapper. Only valid when IsReferenceLeaf() is true. */
	FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& AsReferenceLeaf();
	const FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& AsReferenceLeaf() const;

	/** Access the inner wrapper. Only valid when IsInner() is true. */
	FComposableCameraEvaluationTreeInnerNodeWrapper& AsInner();
	const FComposableCameraEvaluationTreeInnerNodeWrapper& AsInner() const;

	/** Copyable per-node mutex: SnapshotRoot subtrees are shared across EvaluationTree UObjects,
	 *  so parallel GC may walk the same node from two AROs concurrently. Copies get a fresh mutex. */
	struct FGCMutex
	{
		mutable UE::FMutex Mutex;
		FGCMutex() = default;
		FGCMutex(const FGCMutex&) {}
		FGCMutex& operator=(const FGCMutex&) { return *this; }
	};
	FGCMutex GCReferenceMutex;

private:
	friend class UComposableCameraEvaluationTree;

	/** Per-operation DAG cleanup cache. Weak even for self-results: never owns a tree path. */
	uint64 LastPrunedOperation { 0 };
	TWeakPtr<FComposableCameraEvaluationTreeNode> PrunedReplacement;
};

/**
 * Evaluation tree for composable cameras. Manages the blending tree of active cameras and transitions.
 *
 * The tree is structured as follows:
 *   - Leaf nodes wrap a single active camera.
 *   - Inner nodes wrap a transition that blends between a source (left child) and target (right child) subtree.
 *
 * When a new camera is activated:
 *   - With a transition: the current tree becomes the left (source) subtree, the new camera becomes
 *     a new right (target) leaf, and an inner node wrapping the transition becomes the new root.
 *   - Without a transition (camera cut): the tree is replaced with a single leaf node for the new camera.
 *
 * When a transition finishes, the tree is collapsed: the inner node is replaced by its right (target) subtree.
 *
 * You should be very careful about *transient* cameras, because they may break the camera chain you'd expect.
 */
UCLASS(Classgroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraEvaluationTree
	: public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraEvaluationTree(const FObjectInitializer& ObjectInitializer);

	/** Evaluate the full tree for this frame and return the final blended camera pose. */
	[[nodiscard]] FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);

	/** Called when a new camera is activated, optionally with a transition from the current state.
	 *
	 * When the root is an inter-context transition (left child is a reference leaf),
	 * the activation nests under the right (target) subtree instead of wrapping the
	 * entire tree. This preserves the inter-context blend at the root while allowing
	 * intra-context camera switches to happen underneath:
	 *
	 *   Before:                                After (nested):
	 *   [InterCtx Transition]                  [InterCtx Transition]
	 *    /               \                      /               \
	 *  [RefLeaf]      [CamB1]                [RefLeaf]     [IntraCtx Transition]
	 *                                                        /              \
	 *                                                    [CamB1]         [CamB2]
	 *
	 * When the inter-context transition finishes (the reference leaf side collapses),
	 * only the right subtree survives. Which is the intra-context blend, exactly as expected.
	 */
	void OnActivateNewCamera(UComposableCameraInstance* NewCamera, UComposableCameraTransitionBase* Transition, bool bFreezeSourceCamera = false);
	void OnActivateNewCamera(UComposableCameraInstance* NewCamera, TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator, bool bFreezeSourceCamera = false);

	/**
	 * Activate a new camera with a snapshot of another context's tree as the
	 * transition source. Used for inter-context PUSH transitions.
	 *
	 * The reference leaf built here captures
	 * `SourceDirector->GetEvaluationTree()->GetRootNode()` by `TSharedPtr` at
	 * call time. Subsequent mutations to the source director's root (e.g. the
	 * source later being popped and wrapped by its own pop Inner) do NOT
	 * follow into this RefLeaf. It keeps evaluating the captured subtree
	 * verbatim. That is what prevents cycles during pop-while-push-still-
	 * active (see DesignDoc Section "Inter-Context Transitions").
	 *
	 * @param NewCamera The new camera to activate in this context.
	 * @param Transition The transition to blend from the captured subtree's output to NewCamera.
	 * @param SourceDirector The source director whose tree is being snapshotted RIGHT NOW.
	 * @param bFreezeSourceCamera When true, the snapshot holds its last pose
	 *                            instead of re-evaluating each frame. Purely
	 *                            a semantic option for authors who want
	 *                            freeze-on-push behaviour; NOT required for
	 *                            correctness.
	 */
	void OnActivateNewCameraWithReferenceSource(
		UComposableCameraInstance* NewCamera,
		UComposableCameraTransitionBase* Transition,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);
	void OnActivateNewCameraWithReferenceSource(
		UComposableCameraInstance* NewCamera,
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);

	/**
	 * Wrap the current tree's `RootNode` (the resuming camera, intact with
	 * all its accumulated per-node state) as the TARGET of a new pop
	 * transition, with a reference leaf capturing `SourceDirector`'s tree
	 * root as a snapshot on the SOURCE side. Used by context-stack pops so
	 * the resumed camera is the ORIGINAL instance that was running before
	 * the push. Not a fresh instance spawned at pop time with zeroed
	 * damping / interpolator / spline-progress / etc. state.
	 *
	 * The snapshot-based RefLeaf (see comments on the RefLeaf wrapper and
	 * `OnActivateNewCameraWithReferenceSource`) is the reason this is safe
	 * even when the source director's tree still holds a push-side RefLeaf
	 * pointing back to us: snapshots don't follow root mutations, so the
	 * resulting reachable graph is a DAG, not a cycle.
	 *
	 * Preserves the invariant "every camera is an instance; same-type
	 * cameras don't share lifecycle": the pre-push camera keeps ticking
	 * through the push period (via the pushed context's reference leaf
	 * snapshot) and at pop it is re-wrapped. Never destroyed, never
	 * replaced by a sibling instance.
	 *
	 * Precondition: `RootNode` is non-null (there IS a camera to resume).
	 * Callers that don't have a pre-existing camera should use
	 * `OnActivateNewCameraWithReferenceSource` instead.
	 */
	void OnResumeCurrentTreeWithReferenceSource(
		UComposableCameraTransitionBase* Transition,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);
	void OnResumeCurrentTreeWithReferenceSource(
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);

	/** Returns true if the tree has at least one active camera. */
	bool HasActiveCamera() const;

	/** Get the current running camera (set when a camera is activated, updated on tree rebuild). */
	UComposableCameraInstance* GetRunningCamera() const { return RunningCamera; }

	/** Read-only access to the current root node. Used by director-to-director
	 *  inter-context APIs to capture a `TSharedPtr` snapshot of this tree's
	 *  current shape when creating a reference leaf in another tree. The
	 *  returned pointer is shared (not copied), so the snapshot keeps the
	 *  captured subtree alive even if THIS tree later swaps its root.
	 *  Returns null if no camera has been activated yet. */
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& GetRootNode() const { return RootNode; }

	/** An active snapshot can still use patches after its original root collapses. */
	bool HasCapturedSnapshots() const { return SnapshotLifetime.IsValid(); }

	/** Release this tree. Cameras retire when their final leaf owner is released. */
	void DestroyAll();

	/** Release completed source paths, including captured snapshots, without evaluating cameras or advancing time. */
	void PruneFinishedTransitions();

	/** Build a flat DFS pre-order snapshot of the tree for every debug consumer
	 *  (2D panel, `showdebug camera`, dump commands. All render from the
	 *  snapshot through `ComposableCameraDebug::AppendTreeNodeLine`). Appends to
	 *  OutNodes (caller is responsible for Reset if starting fresh). Computes
	 *  bIsDominantLeaf as part of the walk (root->Right* ->leaf). */
	void BuildDebugSnapshot(TArray<FComposableCameraTreeNodeSnapshot>& OutNodes) const;

#if !UE_BUILD_SHIPPING
	/**
	 * Walk every Inner (transition) node reachable from the tree's root
	 * and invoke `UComposableCameraTransitionBase::DrawTransitionDebug` on
	 * each. Each transition self-gates on its own
	 * `CCS.Debug.Viewport.Transitions.<Name>` CVar. If none are enabled,
	 * this call is effectively free.
	 *
	 * When the walk hits a reference leaf, it recurses into the captured
	 * `SnapshotRoot` so any intra-context transition still in flight inside
	 * the snapshot is also drawn. Since snapshot RefLeaves form a DAG
	 * (multiple RefLeaves can share a SnapshotRoot; one Inner inside a
	 * snapshot can be reached via two paths), visited-node deduplication
	 * inside the recursive helper ensures each transition draws once per
	 * frame.
	 *
	 * @param World                  World to draw into (routed through the
	 *                               LineBatcher -> visible in every viewport).
	 * @param bViewerIsOutsideCamera Same convention as node debug: true
	 *                               while the player is NOT looking through
	 *                               the blended camera. Passed through to
	 *                               each transition's override so it can
	 *                               gate frustum pieces.
	 *
	 * Compiled out in shipping builds.
	 */
	void DrawTransitionsDebug(class UWorld* World, bool bViewerIsOutsideCamera) const;
	void DrawTransitionsDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const;
#endif

	// UObject interface.
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

private:
	/** Root of the evaluation tree. Null if no camera has been activated yet. */
	TSharedPtr<FComposableCameraEvaluationTreeNode> RootNode;

	TWeakPtr<FComposableCameraSnapshotLifetime> SnapshotLifetime;
	void CaptureSnapshot(FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& OutReference);

	/** Currently running (target) camera. */
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraInstance> RunningCamera;

	/**
	 * Collapse finished transitions in the tree.
	 *
	 * When an inner node's transition is finished (or its source is destroyed),
	 * the node is replaced by its right (target) subtree and the left (source)
	 * subtree ownership is released. Captured reference subtrees are traversed
	 * without evaluating them or following their source Director's current root.
	 *
	 * Transient cameras are not managed here. They live in separate contexts
	 * and their lifecycle is handled by the context stack's auto-pop mechanism.
	 *
	 * @return The node that should replace the input node in the tree.
	 */
	TSharedPtr<FComposableCameraEvaluationTreeNode> CollapseFinishedTransitions(
		const TSharedPtr<FComposableCameraEvaluationTreeNode>& InNode,
		uint64 PruneOperation,
		bool bCallerPinsOneExtraRef = false);

	/**
	 * Recursively set bFrozen on all leaf and reference-leaf nodes in a subtree,
	 * Copy-On-Write cloning any node shared with external SnapshotRoot references.
	 */
	static TSharedPtr<FComposableCameraEvaluationTreeNode> CloneFrozenSubtree(
		const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node, bool bFrozen);

	/** Recursively flatten a subtree into the snapshot node array.
	 *  Reserve the right-hand target chain before flattening to keep its
	 *  dominant leaf visible even if a source snapshot shares that path.
	 *  bIsLastSibling is false for Left children of Inner nodes, true for Right
	 *  children and for the tree root. AncestorLastFlagsBitmask carries the
	 *  ancestor chain's last-child flags so the renderer can draw proper
	 *  ``|/L`/  connectors and ` continuations.
	 *
	 *  When the walk hits a ReferenceLeaf with a valid SnapshotRoot, it emits
	 *  the RefLeaf node first and then recursively flattens the referenced
	 *  subtree inline (depth bumped by 1). All nodes flattened from the
	 *  referenced subtree get `bInReferencedSubtree = true`, and the subtree's
	 *  root additionally gets `bIsReferencedRoot = true` so the renderer can
	 *  suppress the `[from]/[to]` role prefix at the RefLeaf seam (the
	 *  invariant "Depth > 0 means transition parent" does not hold across that
	 *  boundary). `bInReferencedSubtree` is propagated through recursive calls
	 *  via the extra argument; callers from a regular tree pass the default
	 *  false. Dominant-leaf tagging is skipped inside referenced subtrees - the frozen source snapshot does not participate in the active tree's
	 *  target chain. */
	static void BuildNodeDebugSnapshot(
		const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
		int32 Depth,
		bool bIsLastSibling,
		uint32 AncestorLastFlagsBitmask,
		TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes,
		bool bOnTargetPath,
		TArray<FComposableCameraTreeNodeSnapshot>& OutNodes,
		bool bInReferencedSubtree = false);

	/** Recursively register UObject references in the tree for garbage collection. */
	static void AddTreeReferencedObjects(
		const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
		FReferenceCollector& Collector,
		TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes);

#if !UE_BUILD_SHIPPING
	/** Recursive companion to `DrawTransitionsDebug`. Inner nodes invoke the
	 *  transition's override and recurse into both children. ReferenceLeaf
	 *  nodes recurse into the captured SnapshotRoot so intra-blend transitions
	 *  inside the snapshot still draw. Leaf nodes terminate.
	 *
	 *  `VisitedNodes` is a DAG-deduplication set: two RefLeaves can share
	 *  the same SnapshotRoot (or an Inner inside a snapshot can be reached
	 *  via two paths). Skipping already-visited nodes prevents a transition
	 *  from drawing its gizmos twice per frame. */
	static void DrawTransitionsNodeDebug(
		const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
		FComposableCameraDebugDrawSink& Draw,
		bool bViewerIsOutsideCamera,
		TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes);
#endif
};
