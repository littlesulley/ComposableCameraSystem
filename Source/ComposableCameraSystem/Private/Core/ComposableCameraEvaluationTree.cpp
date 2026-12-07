// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraEvaluationTree.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Transitions/ComposableCameraTransitionBase.h"

namespace ComposableCameraEvaluationTreePrivate
{
	// Evaluation and tree mutation run on the game thread. A fresh operation
	// also invalidates any outer cleanup interrupted by a synchronous callback.
	// Frame numbers cannot identify passes: activation and multiple cleanups
	// can happen in the same frame, including across shared context roots.
	uint64 OperationSerial = 0;

	uint64 BeginOperation()
	{
		return ++OperationSerial;
	}
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeLeafNodeWrapper
// -------------------------------------------------------

FComposableCameraEvaluationCameraLifetime::~FComposableCameraEvaluationCameraLifetime()
{
	if (!IsGarbageCollecting())
	{
		if (UComposableCameraInstance* LiveCamera = Camera.Get())
		{
			LiveCamera->Retire();
		}
	}
}

FComposableCameraEvaluationTransitionLifetime::~FComposableCameraEvaluationTransitionLifetime()
{
	if (!IsGarbageCollecting())
	{
		if (UComposableCameraTransitionBase* LiveTransition = Transition.Get())
		{
			LiveTransition->OnTransitionRetired();
		}
	}
}

FComposableCameraEvaluationTreeLeafNodeWrapper::FComposableCameraEvaluationTreeLeafNodeWrapper(
	UComposableCameraInstance* InCamera, bool bInFrozen)
	: RunningCamera(InCamera)
	, CameraLifetime(IsValid(InCamera) ? InCamera->AcquireEvaluationLifetime() : nullptr)
	, bFrozen(bInFrozen)
{
}

FComposableCameraPose FComposableCameraEvaluationTreeLeafNodeWrapper::Evaluate(float DeltaTime)
{
	if (!IsValid(RunningCamera) || RunningCamera->IsRetired())
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT("RunningCamera is null or retired when evaluating leaf node."));
		return FComposableCameraPose{};
	}

	if (bFrozen)
	{
		return RunningCamera->GetCameraPose();
	}

	return RunningCamera->TickCamera(DeltaTime);
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeReferenceLeafNodeWrapper
// -------------------------------------------------------

FComposableCameraPose FComposableCameraEvaluationTreeReferenceLeafNodeWrapper::Evaluate(float DeltaTime)
{
	if (!SnapshotRoot.IsValid())
	{
		// Legitimate when the source director had no running camera at the
		// moment the RefLeaf was created (e.g. unit tests that wire a
		// RefLeaf to an empty director on purpose). Warn, don't error;
		// the old director-forwarding path logged at the same severity
		// via UComposableCameraEvaluationTree::Evaluate's empty-root branch.
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("SnapshotRoot is null when evaluating reference leaf node."));
		return FComposableCameraPose{};
	}

	if (bFrozen)
	{
		// Snapshot subtree is frozen: return the cached pose without walking
		// it again. CachedPose is set by the first unfrozen evaluation (if
		// any) or left default. Callers that freeze on creation should
		// prime it via the owning director's LastEvaluatedPose if they need
		// a meaningful starting value.
		return CachedPose;
	}

	// Per-frame memoization: two RefLeaves can share the same SnapshotRoot
	// TSharedPtr (same captured subtree referenced from both sides of a
	// bidirectional cross-reference). Cache the result so the subtree is
	// walked at most once per frame per RefLeaf.
	//
	// Note: nodes inside the snapshot subtree have their own per-frame
	// caches too, so even if the snapshot is walked via a different RefLeaf
	// first, the inner Leaf/Inner caches short-circuit the re-walk.
	const uint64 CurrentFrame = GFrameCounter;
	if (LastEvaluatedFrameCounter == CurrentFrame)
	{
		return CachedPose;
	}

	// A completion callback can replace this edge or the entire owning tree.
	// Keep every recursively evaluated node alive, not only the outer root.
	const TSharedPtr<FComposableCameraEvaluationTreeNode> SnapshotToEvaluate = SnapshotRoot;
	const FComposableCameraPose ResultPose = SnapshotToEvaluate->Evaluate(DeltaTime);
	// Memoization belongs to this wrapper's frame. A changed snapshot edge is
	// consumed next frame; publishing this result never reinstalls the old edge.
	CachedPose = ResultPose;
	LastEvaluatedFrameCounter = CurrentFrame;
	return ResultPose;
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeInnerNodeWrapper
// -------------------------------------------------------

DECLARE_CYCLE_STAT(TEXT("EvalTree Evaluate"),           STAT_CCS_EvaluationTree_Evaluate,     STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("EvalTree InnerNode Evaluate"), STAT_CCS_EvalTree_InnerNode_Evaluate, STATGROUP_CCS);

FComposableCameraPose FComposableCameraEvaluationTreeInnerNodeWrapper::Evaluate(float DeltaTime)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_EvalTree_InnerNode_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_EvalTree_InnerNode_Evaluate);

	if (!RightNode)
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT("RightNode is null in inner evaluation node."));
		return FComposableCameraPose{};
	}

	// Per-frame memoization: prevents double-advancing the transition's
	// RemainingTime when the DAG routes through this Inner twice in a
	// frame. Must happen BEFORE the subtree walks (so child nodes also
	// only get hit once via this path. Though their own per-node caches
	// would catch duplicates anyway, we save unnecessary traversal).
	const uint64 CurrentFrame = GFrameCounter;
	if (LastEvaluatedFrameCounter == CurrentFrame)
	{
		return CachedBlendedPose;
	}

	// User callbacks can replace child edges in place while keeping this root.
	// Finish this frame from the selected children, retaining both for the call.
	// A change elsewhere must not turn an unaffected blend into a target cut.
	const TSharedPtr<FComposableCameraEvaluationTreeNode> TargetNode = RightNode;
	const TSharedPtr<FComposableCameraEvaluationTreeNode> SourceNode = LeftNode;
	UComposableCameraTransitionBase* EvaluatedTransition = Transition.Get();
	const FComposableCameraPose TargetPose = TargetNode->Evaluate(DeltaTime);

	// A shared snapshot can outlive the transition that produced it. Once
	// finished (or if the source leaf camera was already externally retired),
	// only the target contributes: do not tick the dead source or blend a
	// fallback origin pose while waiting for structural cleanup.
	const bool bSourceLeafDead = SourceNode
		&& SourceNode->IsLeaf()
		&& (!IsValid(SourceNode->AsLeaf().RunningCamera) || SourceNode->AsLeaf().RunningCamera->IsRetired());
	if (!SourceNode || bSourceLeafDead || !EvaluatedTransition || EvaluatedTransition->IsFinished())
	{
		CachedBlendedPose = TargetPose;
		LastEvaluatedFrameCounter = CurrentFrame;
		return TargetPose;
	}
	const FComposableCameraPose SourcePose = SourceNode->Evaluate(DeltaTime);

#if !UE_BUILD_SHIPPING
	// Snapshot source / target for DrawTransitionDebug. We capture only the
	// scalar fields the debug helper reads, not the full FComposableCameraPose
	//. Because pose.PostProcessSettings embeds TObjectPtr members that
	// wouldn't be GC-tracked through our (non-UPROPERTY) cache. See the
	// FTransitionDebugSnapshot comment in ComposableCameraTransitionBase.h.
	EvaluatedTransition->LastDebugSource = {
		SourcePose.Position,
		SourcePose.Rotation,
		static_cast<float>(SourcePose.GetEffectiveFieldOfView())
	};
	EvaluatedTransition->LastDebugTarget = {
		TargetPose.Position,
		TargetPose.Rotation,
		static_cast<float>(TargetPose.GetEffectiveFieldOfView())
	};
#endif

	// Blend source and target using the transition.
	const FComposableCameraPose BlendedPose = EvaluatedTransition->Evaluate(DeltaTime, SourcePose, TargetPose);

#if !UE_BUILD_SHIPPING
	EvaluatedTransition->LastDebugBlended = {
		BlendedPose.Position,
		BlendedPose.Rotation,
		static_cast<float>(BlendedPose.GetEffectiveFieldOfView())
	};
#endif

	// Always memoize the captured frame, even if a callback changed an edge.
	// Otherwise a second DAG path would advance this transition twice. New
	// topology is consumed next frame; no root or child edge is written here.
	CachedBlendedPose = BlendedPose;
	LastEvaluatedFrameCounter = CurrentFrame;
	return BlendedPose;
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeNode
// -------------------------------------------------------

FComposableCameraPose FComposableCameraEvaluationTreeNode::Evaluate(float DeltaTime)
{
	return Visit([DeltaTime](auto& Node) -> FComposableCameraPose
	{
		return Node.Evaluate(DeltaTime);
	}, Wrapper);
}

bool FComposableCameraEvaluationTreeNode::IsLeaf() const
{
	return Wrapper.IsType<FComposableCameraEvaluationTreeLeafNodeWrapper>();
}

bool FComposableCameraEvaluationTreeNode::IsReferenceLeaf() const
{
	return Wrapper.IsType<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>();
}

bool FComposableCameraEvaluationTreeNode::IsInner() const
{
	return Wrapper.IsType<FComposableCameraEvaluationTreeInnerNodeWrapper>();
}

FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& FComposableCameraEvaluationTreeNode::AsReferenceLeaf()
{
	return Wrapper.Get<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>();
}

const FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& FComposableCameraEvaluationTreeNode::AsReferenceLeaf() const
{
	return Wrapper.Get<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>();
}

FComposableCameraEvaluationTreeLeafNodeWrapper& FComposableCameraEvaluationTreeNode::AsLeaf()
{
	return Wrapper.Get<FComposableCameraEvaluationTreeLeafNodeWrapper>();
}

const FComposableCameraEvaluationTreeLeafNodeWrapper& FComposableCameraEvaluationTreeNode::AsLeaf() const
{
	return Wrapper.Get<FComposableCameraEvaluationTreeLeafNodeWrapper>();
}

FComposableCameraEvaluationTreeInnerNodeWrapper& FComposableCameraEvaluationTreeNode::AsInner()
{
	return Wrapper.Get<FComposableCameraEvaluationTreeInnerNodeWrapper>();
}

const FComposableCameraEvaluationTreeInnerNodeWrapper& FComposableCameraEvaluationTreeNode::AsInner() const
{
	return Wrapper.Get<FComposableCameraEvaluationTreeInnerNodeWrapper>();
}

// -------------------------------------------------------
// UComposableCameraEvaluationTree
// -------------------------------------------------------

UComposableCameraEvaluationTree::UComposableCameraEvaluationTree(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

FComposableCameraPose UComposableCameraEvaluationTree::Evaluate(float DeltaTime)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_EvaluationTree_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_EvaluationTree_Evaluate);

	if (!RootNode)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("EvaluationTree has no root node. Has a camera been activated?"));
		return FComposableCameraPose{};
	}

	// An external transition-finished callback may cut to another camera.
	// Root replacement must not delete the wrapper whose Evaluate is on-stack.
	const TSharedPtr<FComposableCameraEvaluationTreeNode> RootToEvaluate = RootNode;
	FComposableCameraPose ResultPose = RootToEvaluate->Evaluate(DeltaTime);

	// Post-evaluation: collapse any finished transitions.
	// This replaces inner nodes whose transition has finished with their right (target) subtree.
	PruneFinishedTransitions();

	return ResultPose;
}

void UComposableCameraEvaluationTree::OnActivateNewCamera(
	UComposableCameraInstance* NewCamera,
	UComposableCameraTransitionBase* InTransition,
	bool bFreezeSourceCamera)
{
	if (!ensureMsgf(IsValid(NewCamera), TEXT(
		"EvaluationTree::OnActivateNewCamera: NewCamera is null or invalid. "
		"Aborting to avoid installing a null camera leaf and clobbering RunningCamera.")))
	{
		return;
	}

	// Create a leaf node for the new camera.
	ComposableCameraEvaluationTreePrivate::BeginOperation();
	TSharedPtr<FComposableCameraEvaluationTreeNode> NewLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
	NewLeaf->Wrapper.Set<FComposableCameraEvaluationTreeLeafNodeWrapper>(
		FComposableCameraEvaluationTreeLeafNodeWrapper{ NewCamera });
	// Replacing an edge can release its last camera lifetime and synchronously
	// activate another camera from OnDestroyed. Publish before that callback;
	// an outer activation must never overwrite the callback's newer choice.
	RunningCamera = NewCamera;

	if (!RootNode)
	{
		// First camera ever: just set it as root.
		RootNode = NewLeaf;
	}
	else if (!InTransition)
	{
		// Camera cut (no transition). If the root is an inter-context transition
		// (left child is a reference leaf), replace only the RIGHT subtree to
		// preserve the inter-context blend. Otherwise replace the whole tree.
		if (RootNode->IsInner())
		{
			FComposableCameraEvaluationTreeInnerNodeWrapper& RootInner = RootNode->AsInner();
			if (RootInner.LeftNode && RootInner.LeftNode->IsReferenceLeaf())
			{
				// Hard cut within an inter-context blend: release the right
				// subtree and replace it with the new leaf.
				RootInner.RightNode = NewLeaf;
				return;
			}
		}

		// No inter-context root: full tree replacement (standard hard cut).
		RootNode = NewLeaf;
	}
	else
	{
		// Check if the root is an inter-context transition (left child is a reference leaf).
		// If so, nest the new intra-context activation under the RIGHT subtree instead of
		// wrapping the entire tree. This preserves the inter-context blend at the root.
		//
		// Example: Gameplay --(inter-ctx)-->CamB1, then LS fires CamB2:
		//   Before:  [InterCtx] ->RefLeaf | CamB1
		//   After:   [InterCtx] ->RefLeaf | [IntraCtx] -> CamB1 | CamB2
		//
		// When the inter-context transition finishes, the right subtree (intra-blend) survives.
		// When the intra-context transition finishes, it collapses to CamB2.
		if (RootNode->IsInner())
		{
			FComposableCameraEvaluationTreeInnerNodeWrapper& RootInner = RootNode->AsInner();
			if (RootInner.LeftNode && RootInner.LeftNode->IsReferenceLeaf())
			{
				// Nested activation: wrap the current right subtree with the new camera.
				TSharedPtr<FComposableCameraEvaluationTreeNode> CurrentRight = RootInner.RightNode;

				if (bFreezeSourceCamera && CurrentRight)
				{
					FreezeSubtree(CurrentRight, true);
				}

				FComposableCameraEvaluationTreeInnerNodeWrapper IntraWrapper;
				IntraWrapper.Transition = InTransition;
				IntraWrapper.TransitionLifetime = MakeShared<FComposableCameraEvaluationTransitionLifetime>(InTransition);
				IntraWrapper.LeftNode = CurrentRight;
				IntraWrapper.RightNode = NewLeaf;

				TSharedPtr<FComposableCameraEvaluationTreeNode> NewIntraNode = MakeShared<FComposableCameraEvaluationTreeNode>();
				NewIntraNode->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(IntraWrapper));

				// Replace the right subtree with the new intra-context blend.
				RootInner.RightNode = NewIntraNode;

				return;
			}
		}

		// Default path: no inter-context root, or root isn't an inner node.
		// Freeze the source subtree if requested. All leaves hold their last pose
		// and stop ticking for the duration of the transition.
		if (bFreezeSourceCamera)
		{
			FreezeSubtree(RootNode, true);
		}

		// Transition: create an inner node that blends from the current tree (source) to the new camera (target).
		FComposableCameraEvaluationTreeInnerNodeWrapper InnerWrapper;
		InnerWrapper.Transition = InTransition;
		InnerWrapper.TransitionLifetime = MakeShared<FComposableCameraEvaluationTransitionLifetime>(InTransition);
		InnerWrapper.LeftNode = RootNode;
		InnerWrapper.RightNode = NewLeaf;

		TSharedPtr<FComposableCameraEvaluationTreeNode> NewRoot = MakeShared<FComposableCameraEvaluationTreeNode>();
		NewRoot->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(InnerWrapper));
		RootNode = NewRoot;
	}

}

void UComposableCameraEvaluationTree::OnActivateNewCameraWithReferenceSource(
	UComposableCameraInstance* NewCamera,
	UComposableCameraTransitionBase* InTransition,
	UComposableCameraDirector* SourceDirector,
	bool bFreezeSourceCamera)
{
	if (!ensureMsgf(NewCamera && SourceDirector, TEXT(
		"EvaluationTree::OnActivateNewCameraWithReferenceSource: NewCamera=%s, SourceDirector=%s. "
		"Both must be valid. Aborting to avoid null leaf / null GetEvaluationTree() crash."),
		NewCamera ? TEXT("valid") : TEXT("null"),
		SourceDirector ? TEXT("valid") : TEXT("null")))
	{
		return;
	}

	// Create a leaf node for the new camera.
	ComposableCameraEvaluationTreePrivate::BeginOperation();
	TSharedPtr<FComposableCameraEvaluationTreeNode> NewLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
	NewLeaf->Wrapper.Set<FComposableCameraEvaluationTreeLeafNodeWrapper>(
		FComposableCameraEvaluationTreeLeafNodeWrapper{ NewCamera });
	// The previous target can retire during root replacement. Any activation
	// from its destruction callback must retain the final RunningCamera value.
	RunningCamera = NewCamera;

	if (!InTransition)
	{
		// Camera cut. No blending needed. Just replace with the new leaf.
		RootNode = NewLeaf;
	}
	else
	{
		// Capture a snapshot of the source director's current tree shape.
		// The RefLeaf evaluates THIS captured subtree (not the director's
		// live tree), so future mutations to the source director's root
		//. E.g. the source context later being popped and getting its own
		// RefLeafs installed at its root. Don't feed back into our
		// evaluation. Shared-pointer capture keeps the subtree alive as
		// long as this RefLeaf holds it.
		FComposableCameraEvaluationTreeReferenceLeafNodeWrapper RefWrapper;
		RefWrapper.SnapshotRoot        = SourceDirector->GetEvaluationTree()
			? SourceDirector->GetEvaluationTree()->GetRootNode()
			: nullptr;
		RefWrapper.DebugSourceDirector = SourceDirector;
		RefWrapper.bFrozen             = bFreezeSourceCamera;
		if (bFreezeSourceCamera)
		{
			RefWrapper.CachedPose = SourceDirector->GetLastEvaluatedPose();
		}

		TSharedPtr<FComposableCameraEvaluationTreeNode> RefLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
		RefLeaf->Wrapper.Set<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>(MoveTemp(RefWrapper));

		// Build the inner node: reference leaf (source) ->transition ->new camera (target).
		FComposableCameraEvaluationTreeInnerNodeWrapper InnerWrapper;
		InnerWrapper.Transition = InTransition;
		InnerWrapper.TransitionLifetime = MakeShared<FComposableCameraEvaluationTransitionLifetime>(InTransition);
		InnerWrapper.LeftNode = RefLeaf;
		InnerWrapper.RightNode = NewLeaf;

		TSharedPtr<FComposableCameraEvaluationTreeNode> NewRoot = MakeShared<FComposableCameraEvaluationTreeNode>();
		NewRoot->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(InnerWrapper));

		// Captured subtrees retain their camera lifetimes independently of this root.
		RootNode = NewRoot;
	}

}

void UComposableCameraEvaluationTree::OnResumeCurrentTreeWithReferenceSource(
	UComposableCameraTransitionBase* InTransition,
	UComposableCameraDirector* SourceDirector,
	bool bFreezeSourceCamera)
{
	if (!ensureMsgf(SourceDirector, TEXT(
		"EvaluationTree::OnResumeCurrentTreeWithReferenceSource: SourceDirector is null. "
		"Aborting to avoid null GetEvaluationTree() crash.")))
	{
		return;
	}

	// Pre-existing tree is required. Without RootNode there's nothing
	// to "resume". Caller should take the ActivateNew path instead.
	if (!RootNode)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("OnResumeCurrentTreeWithReferenceSource called with empty RootNode. Nothing to resume. Did you mean OnActivateNewCameraWithReferenceSource?"));
		return;
	}
	ComposableCameraEvaluationTreePrivate::BeginOperation();

	if (!InTransition)
	{
		// Cut path: no transition needed. Our current RootNode stays as
		// the root. The resumed context keeps rendering its existing
		// camera as-is. SourceDirector is not referenced (no blend to
		// feed back from) and the popped context's cleanup is the
		// caller's responsibility.
		return;
	}

	// Capture the popped director's current tree as a snapshot. This is
	// the key to breaking the cycle that used to form during pop-while-
	// push: the popped director's tree may contain a RefLeaf back at us
	// (created during the original push), but THAT RefLeaf is also a
	// snapshot. It captured OUR tree's root from before this pop-wrap
	// (i.e. the raw leaf `RunningCamera` node). So the resulting DAG is:
	//
	//     A.new_root (this Inner)
	//        Left: RefLeaf --?B.tree (captured at pop moment)
	//       `|/L`                       push_Inner
	//       `|/L`                           Left: RefLeaf --?A.OLD leaf
	//       `|/L`                           Right: B leaf
	//        Right: A.OLD leaf (same TSharedPtr as the innermost A ref)
	//
	// No self-reference back into A.new_root. Two paths reach the A leaf
	// and Leaf-wrapper memoization ensures it's only ticked once.
	FComposableCameraEvaluationTreeReferenceLeafNodeWrapper RefWrapper;
	RefWrapper.SnapshotRoot        = SourceDirector->GetEvaluationTree()
		? SourceDirector->GetEvaluationTree()->GetRootNode()
		: nullptr;
	RefWrapper.DebugSourceDirector = SourceDirector;
	RefWrapper.bFrozen             = bFreezeSourceCamera;
	if (bFreezeSourceCamera)
	{
		RefWrapper.CachedPose = SourceDirector->GetLastEvaluatedPose();
	}

	TSharedPtr<FComposableCameraEvaluationTreeNode> RefLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
	RefLeaf->Wrapper.Set<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>(MoveTemp(RefWrapper));

	// KEY DIFFERENCE from OnActivateNewCameraWithReferenceSource: we do
	// NOT destroy the current tree's cameras. The current RootNode
	// (holding the resuming camera as a Leaf, or an already-transitioning
	// Inner) is preserved verbatim as the new transition's target. This
	// keeps the resuming camera ticking with its accumulated per-node
	// state. No "fresh instance snap" artifact on first post-pop tick.
	FComposableCameraEvaluationTreeInnerNodeWrapper InnerWrapper;
	InnerWrapper.Transition = InTransition;
	InnerWrapper.TransitionLifetime = MakeShared<FComposableCameraEvaluationTransitionLifetime>(InTransition);
	InnerWrapper.LeftNode   = RefLeaf;
	InnerWrapper.RightNode  = RootNode;   // preserved, NOT destroyed

	TSharedPtr<FComposableCameraEvaluationTreeNode> NewRoot = MakeShared<FComposableCameraEvaluationTreeNode>();
	NewRoot->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(InnerWrapper));
	RootNode = NewRoot;

	// `RunningCamera` stays the same. The resuming camera was already
	// running and still is, just nested under a new transition.
}

bool UComposableCameraEvaluationTree::HasActiveCamera() const
{
	return RootNode.IsValid();
}

void UComposableCameraEvaluationTree::DestroyAll()
{
	ComposableCameraEvaluationTreePrivate::BeginOperation();
	// Snapshots and resumed leaves may still own these cameras.
	RunningCamera = nullptr;
	RootNode.Reset();
}

void UComposableCameraEvaluationTree::PruneFinishedTransitions()
{
	const uint64 PruneOperation = ComposableCameraEvaluationTreePrivate::BeginOperation();
	// Releasing a source may invoke Actor::OnDestroyed. Keep the traversed
	// root alive. A callback can also change a child without replacing the root,
	// so both operation and root identity must still match before installation.
	const TSharedPtr<FComposableCameraEvaluationTreeNode> RootToPrune = RootNode;
	TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedRoot = CollapseFinishedTransitions(RootToPrune, PruneOperation);
	if (ComposableCameraEvaluationTreePrivate::OperationSerial == PruneOperation && RootNode == RootToPrune)
	{
		RootNode = MoveTemp(PrunedRoot);
	}
}

TSharedPtr<FComposableCameraEvaluationTreeNode> UComposableCameraEvaluationTree::CollapseFinishedTransitions(
	TSharedPtr<FComposableCameraEvaluationTreeNode> Node, uint64 PruneOperation)
{
	if (!Node || ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
	{
		return Node;
	}

	if (Node->LastPrunedOperation == PruneOperation)
	{
		return Node->PrunedReplacement.Pin();
	}

	TSharedPtr<FComposableCameraEvaluationTreeNode> Replacement = Node;
	// Reference leaves evaluate their captured roots directly, bypassing the
	// source tree's Evaluate/cleanup pair. Traverse that captured topology,
	// never the source Director's current root. Frozen cached poses stay intact;
	// this pass neither evaluates nodes nor finishes paused transitions.
	if (Node->IsReferenceLeaf())
	{
		FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& Reference = Node->AsReferenceLeaf();
		TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedSnapshot =
			CollapseFinishedTransitions(Reference.SnapshotRoot, PruneOperation);
		if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
		{
			return Node;
		}
		Reference.SnapshotRoot = MoveTemp(PrunedSnapshot);
	}
	else if (Node->IsInner())
	{
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
		// A canceled cleanup may already have released the source. Match the
		// target-only Evaluate path and finish collapsing it on the next pass.
		const bool bNeedsCollapse = !Inner.LeftNode || !Inner.Transition || Inner.Transition->IsFinished();
		bool bSourceDestroyed = false;
		if (!bNeedsCollapse)
		{
			if (Inner.LeftNode->IsLeaf())
			{
				bSourceDestroyed = !IsValid(Inner.LeftNode->AsLeaf().RunningCamera.Get());
			}
			else if (Inner.LeftNode->IsReferenceLeaf())
			{
				// Source Director lifetime is irrelevant; the captured root owns its leaves.
				bSourceDestroyed = !Inner.LeftNode->AsReferenceLeaf().SnapshotRoot.IsValid();
			}
		}

		if (bNeedsCollapse || bSourceDestroyed)
		{
			// Release only this source path. Other leaves retain shared camera lifetimes.
			Inner.LeftNode.Reset();
			if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
			{
				return Node;
			}
			Replacement = CollapseFinishedTransitions(Inner.RightNode, PruneOperation);
		}
		else
		{
			TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedLeft =
				CollapseFinishedTransitions(Inner.LeftNode, PruneOperation);
			if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
			{
				return Node;
			}
			Inner.LeftNode = MoveTemp(PrunedLeft);
			if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
			{
				return Node;
			}

			TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedRight =
				CollapseFinishedTransitions(Inner.RightNode, PruneOperation);
			if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
			{
				return Node;
			}
			Inner.RightNode = MoveTemp(PrunedRight);
		}
	}

	// Assignments above can release a final leaf and invoke user callbacks too.
	if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
	{
		return Node;
	}
	Node->PrunedReplacement = Replacement;
	Node->LastPrunedOperation = PruneOperation;
	return Replacement;
}

void UComposableCameraEvaluationTree::FreezeSubtree(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node, bool bFrozen)
{
	if (!Node)
	{
		return;
	}

	if (Node->IsLeaf())
	{
		Node->AsLeaf().bFrozen = bFrozen;
	}
	else if (Node->IsReferenceLeaf())
	{
		Node->AsReferenceLeaf().bFrozen = bFrozen;
	}
	else if (Node->IsInner())
	{
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
		FreezeSubtree(Inner.LeftNode, bFrozen);
		FreezeSubtree(Inner.RightNode, bFrozen);
	}
}

void UComposableCameraEvaluationTree::BuildDebugSnapshot(TArray<FComposableCameraTreeNodeSnapshot>& OutNodes) const
{
	if (!RootNode)
	{
		return;
	}

	// Determine the dominant leaf: walk root ->always follow the Right child
	// through InnerTransition nodes until we hit a (non-inner) terminal. This
	// is the node that would remain if every in-flight transition collapsed.
	const FComposableCameraEvaluationTreeNode* Dominant = RootNode.Get();
	while (Dominant && Dominant->IsInner())
	{
		const auto& Inner = Dominant->AsInner();
		if (!Inner.RightNode) { break; }
		Dominant = Inner.RightNode.Get();
	}

	// Root has no siblings ->bIsLastSibling = true trivially; no ancestors ->mask 0.
	BuildNodeDebugSnapshot(RootNode, /*Depth=*/0, /*bIsLastSibling=*/true, /*AncestorMask=*/0u, Dominant, OutNodes);
}

void UComposableCameraEvaluationTree::BuildNodeDebugSnapshot(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
	int32 Depth,
	bool bIsLastSibling,
	uint32 AncestorLastFlagsBitmask,
	const FComposableCameraEvaluationTreeNode* DominantNodePtr,
	TArray<FComposableCameraTreeNodeSnapshot>& OutNodes,
	bool bInReferencedSubtree)
{
	if (!Node)
	{
		return;
	}

	FComposableCameraTreeNodeSnapshot Entry;
	Entry.Depth = Depth;
	Entry.bIsLastSibling = bIsLastSibling;
	Entry.AncestorLastFlagsBitmask = AncestorLastFlagsBitmask;
	Entry.bInReferencedSubtree = bInReferencedSubtree;

	if (Node->IsLeaf())
	{
		Entry.Kind = EComposableCameraTreeNodeKind::Leaf;

		const auto& Leaf = Node->AsLeaf();
		const UComposableCameraInstance* Camera = Leaf.RunningCamera.Get();
		if (IsValid(Camera) && !Camera->IsRetired())
		{
			if (const UComposableCameraTypeAsset* TA = Camera->GetSourceTypeAsset())
			{
				Entry.DisplayLabel = TA->GetName();
			}
			else if (!Camera->GetCameraTags().IsEmpty())
			{
				Entry.DisplayLabel = Camera->GetCameraTags().ToStringSimple();
			}
			else
			{
				Entry.DisplayLabel = Camera->GetName();
			}
			if (Camera->IsTransient())
			{
				Entry.bIsTransient = true;
				Entry.LifeTotal   = Camera->GetLifeTime();
				Entry.LifeElapsed = Entry.LifeTotal - Camera->GetRemainingLifeTime();
			}
		}
		else
		{
			Entry.bDestroyed = true;
			Entry.DisplayLabel = TEXT("(destroyed)");
		}
		Entry.bIsDominantLeaf = (Node.Get() == DominantNodePtr);
		OutNodes.Add(MoveTemp(Entry));
	}
	else if (Node->IsReferenceLeaf())
	{
		Entry.Kind = EComposableCameraTreeNodeKind::ReferenceLeaf;
		const auto& RefLeaf = Node->AsReferenceLeaf();
		const bool bHasSnapshot = RefLeaf.SnapshotRoot.IsValid();
		if (bHasSnapshot)
		{
			Entry.DisplayLabel = RefLeaf.DebugSourceDirector.IsValid()
				? RefLeaf.DebugSourceDirector->GetName()
				: TEXT("(director gone)");
		}
		else
		{
			Entry.bDestroyed = true;
			Entry.DisplayLabel = TEXT("(empty snapshot)");
		}
		// A reference leaf can also be the dominant terminal when the root is
		// itself a reference leaf (no transitions yet). Record that. But
		// dominance applies ONLY to the outer (active) tree; nested referenced
		// subtrees do not participate in the outer collapse chain, so
		// downstream recursions pass DominantPtr = nullptr.
		Entry.bIsDominantLeaf = !bInReferencedSubtree && (Node.Get() == DominantNodePtr);
		OutNodes.Add(MoveTemp(Entry));

		// Inline-expand the referenced subtree under this RefLeaf. Child depth
		// is +1; the child has no siblings (RefLeaf is a 1-child visual parent),
		// so bIsLastSibling = true. The ancestor mask picks up the RefLeaf's own
		// last-sibling bit so the renderer draws the continuation stem correctly.
		// Flattening nested RefLeaves recursively is fine: `bInReferencedSubtree`
		// stays true all the way down, so every descendant carries the tint flag.
		if (bHasSnapshot)
		{
			uint32 ChildMask = AncestorLastFlagsBitmask;
			if (bIsLastSibling && Depth < 32)
			{
				ChildMask |= (1u << Depth);
			}
			const int32 SubtreeRootIdx = OutNodes.Num();
			BuildNodeDebugSnapshot(
				RefLeaf.SnapshotRoot,
				Depth + 1,
				/*bIsLastSibling=*/true,
				ChildMask,
				/*DominantNodePtr=*/nullptr,
				OutNodes,
				/*bInReferencedSubtree=*/true);
			if (OutNodes.IsValidIndex(SubtreeRootIdx))
			{
				OutNodes[SubtreeRootIdx].bIsReferencedRoot = true;
			}
		}
	}
	else if (Node->IsInner())
	{
		Entry.Kind = EComposableCameraTreeNodeKind::InnerTransition;
		const auto& Inner = Node->AsInner();
		if (Inner.Transition)
		{
			Entry.DisplayLabel       = Inner.Transition->GetClass()->GetName();
			Entry.TransitionProgress = Inner.Transition->GetPercentage();
			Entry.TransitionTotal    = Inner.Transition->GetTransitionTime();
			Entry.TransitionElapsed  = Entry.TransitionTotal - Inner.Transition->GetRemainingTime();

			// Sample the timing curve so the panel can render a sparkline.
			// 24 segments ->25 sample values. Enough for Ease-In-Out
			// shoulders and Smoother curves to read distinctly while
			// keeping the per-frame allocation trivial. Pure math call on
			// the transition's authored UPROPERTYs only, no state reads.
			constexpr int32 CurveSamples = 24;
			Entry.BlendCurveSamples.Reserve(CurveSamples + 1);
			for (int32 i = 0; i <= CurveSamples; ++i)
			{
				const float NormalizedT = static_cast<float>(i) / static_cast<float>(CurveSamples);
				Entry.BlendCurveSamples.Add(Inner.Transition->GetBlendWeightAt(NormalizedT));
			}
		}
		else
		{
			Entry.bDestroyed = true;
			Entry.DisplayLabel = TEXT("(null transition)");
		}
		OutNodes.Add(MoveTemp(Entry));

		// Compute the ancestor mask to pass to children. Children's ancestors
		// include self at depth Depth, so set bit Depth if self is last sibling.
		// Guard against overflow for pathological deep trees (>32 levels).
		uint32 NewMask = AncestorLastFlagsBitmask;
		if (bIsLastSibling && Depth < 32)
		{
			NewMask |= (1u << Depth);
		}

		// Recurse: Left (source) first, then Right (target). Matches the
		// "Source:" / "Target:" ordering in the string builder and keeps
		// DFS pre-order stable for the renderer. Left is never last sibling;
		// Right always is (Inner has exactly two children). `bInReferencedSubtree`
		// is threaded through so the tint flag is preserved when we recurse
		// inside a referenced source tree that has its own inner transitions.
		BuildNodeDebugSnapshot(Inner.LeftNode,  Depth + 1, /*bIsLastSibling=*/false, NewMask, DominantNodePtr, OutNodes, bInReferencedSubtree);
		BuildNodeDebugSnapshot(Inner.RightNode, Depth + 1, /*bIsLastSibling=*/true,  NewMask, DominantNodePtr, OutNodes, bInReferencedSubtree);
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraEvaluationTree::DrawTransitionsDebug(UWorld* World, bool bViewerIsOutsideCamera) const
{
	FComposableCameraLiveDebugDrawSink Draw(World);
	DrawTransitionsDebug(Draw, bViewerIsOutsideCamera);
}

void UComposableCameraEvaluationTree::DrawTransitionsDebug(
	FComposableCameraDebugDrawSink& Draw,
	bool bViewerIsOutsideCamera) const
{
	// Track snapshot subtree nodes already walked on this call. With the
	// new RefLeaf snapshot semantics the whole reachable graph is a DAG
	// (no Director cross-references), but two RefLeaves can still share
	// the same SnapshotRoot. And any Inner inside a snapshot could be
	// reachable via two paths through the DAG. Deduplicate on node
	// identity so we don't redraw the same transition twice per frame.
	TSet<const FComposableCameraEvaluationTreeNode*> VisitedNodes;
	DrawTransitionsNodeDebug(RootNode, Draw, bViewerIsOutsideCamera, VisitedNodes);
}

void UComposableCameraEvaluationTree::DrawTransitionsNodeDebug(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
	FComposableCameraDebugDrawSink& Draw,
	bool bViewerIsOutsideCamera,
	TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes)
{
	if (!Node)
	{
		return;
	}

	// DAG deduplication: a node reachable via two paths should draw only
	// once. Evaluation-time memoization handles this transparently; the
	// draw path has to be explicit because it has observable side effects.
	bool bAlreadyInSet = false;
	VisitedNodes.Add(Node.Get(), &bAlreadyInSet);
	if (bAlreadyInSet)
	{
		return;
	}

	if (Node->IsInner())
	{
		const FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
		if (Inner.Transition)
		{
			// Transition self-gates on its own CVar. We always invoke the
			// virtual; the override returns immediately if its CVar is off.
			Inner.Transition->DrawTransitionDebug(Draw, bViewerIsOutsideCamera);
		}
		DrawTransitionsNodeDebug(Inner.LeftNode,  Draw, bViewerIsOutsideCamera, VisitedNodes);
		DrawTransitionsNodeDebug(Inner.RightNode, Draw, bViewerIsOutsideCamera, VisitedNodes);
	}
	else if (Node->IsReferenceLeaf())
	{
		// Descend into the snapshot so any intra-blend transitions captured
		// inside the RefLeaf's subtree still participate in debug draw.
		// Snapshot is a TSharedPtr. No cross-director traversal needed.
		const FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& RefLeaf = Node->AsReferenceLeaf();
		DrawTransitionsNodeDebug(RefLeaf.SnapshotRoot, Draw, bViewerIsOutsideCamera, VisitedNodes);
	}
	// Leaf: nothing to do. Leaves don't hold transitions.
}
#endif // !UE_BUILD_SHIPPING

void UComposableCameraEvaluationTree::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraEvaluationTree* This = CastChecked<UComposableCameraEvaluationTree>(InThis);
	// Collector-local scratch: no shared node marks or game-thread prune serials.
	// Allocation is confined to GC, never the camera evaluation hot path.
	TSet<const FComposableCameraEvaluationTreeNode*> VisitedNodes;
	AddTreeReferencedObjects(This->RootNode, Collector, VisitedNodes);
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraEvaluationTree::AddTreeReferencedObjects(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
	FReferenceCollector& Collector,
	TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes)
{
	if (!Node || VisitedNodes.Contains(Node.Get()))
	{
		return;
	}
	VisitedNodes.Add(Node.Get());

	// Walk the UObject references inside a cached `FComposableCameraPose`.
	// `FPostProcessSettings` (a UPROPERTY field on the pose) carries TObjectPtr
	// references to materials / textures / WeightedBlendables; when a pose
	// lives in a non-UPROPERTY field on this struct (the wrapper structs are
	// held via TSharedPtr from a UObject member, not directly UPROPERTY-
	// reflected), UE's GC reflection walk does not surface those refs.
	// `AddPropertyReferencesWithStructARO` walks the pose's reflected
	// property graph and surfaces every UObject reference inside the
	// embedded FPostProcessSettings (and any future UObject pose fields).
	auto WalkPose = [&Collector](const FComposableCameraPose& Pose)
	{
		Pose.AddStructReferencedObjects(Collector);
	};

	if (Node->IsLeaf())
	{
		FComposableCameraEvaluationTreeLeafNodeWrapper& Leaf = Node->AsLeaf();
		Collector.AddReferencedObject(Leaf.RunningCamera);
		// Leaf wrapper has no cached pose of its own. The live camera owns
		// `CameraPose` as a UPROPERTY, so its UObject contents are GC-walked
		// through the camera UObject's normal reflection.
	}
	else if (Node->IsReferenceLeaf())
	{
		FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& RefLeaf = Node->AsReferenceLeaf();
		// RefLeaf owns cameras / transitions indirectly through its
		// captured SnapshotRoot subtree. We must recurse so everything
		// reachable from the snapshot stays GC-pinned, even if the
		// originating director has already been popped off the stack.
		// DebugSourceDirector is a weak ref and isn't collected here.
		AddTreeReferencedObjects(RefLeaf.SnapshotRoot, Collector, VisitedNodes);
		WalkPose(RefLeaf.CachedPose);
	}
	else if (Node->IsInner())
	{
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
		Collector.AddReferencedObject(Inner.Transition);
		AddTreeReferencedObjects(Inner.LeftNode, Collector, VisitedNodes);
		AddTreeReferencedObjects(Inner.RightNode, Collector, VisitedNodes);
		WalkPose(Inner.CachedBlendedPose);
	}
}
