// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraEvaluationTree.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Events/ComposableCameraTransitionEventToken.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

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

	// Evaluation and pruning must agree about a missing source. A snapshot can
	// outlive its camera. An already captured frozen pose remains usable.
	bool HasBlendSource(const FComposableCameraEvaluationTreeNode* Source)
	{
		// An inner node needs its destination. Its own missing source is recoverable
		// by cutting to that destination. Check only this required path in the DAG.
		while (Source)
		{
			if (Source->IsLeaf())
			{
				const UComposableCameraInstance* Camera = Source->AsLeaf().RunningCamera.Get();
				return IsValid(Camera) && !Camera->IsRetired();
			}
			if (Source->IsReferenceLeaf())
			{
				const auto& Reference = Source->AsReferenceLeaf();
				if (Reference.bFrozen && Reference.LastEvaluatedFrameCounter != MAX_uint64)
				{
					return Reference.SnapshotRoot.IsValid();
				}
				Source = Reference.SnapshotRoot.Get();
				continue;
			}
			if (!Source->IsInner()) return false;
			const auto& Inner = Source->AsInner();
			if (Inner.bFrozen && Inner.LastEvaluatedFrameCounter != MAX_uint64)
			{
				return Inner.RightNode.IsValid();
			}
			Source = Inner.RightNode.Get();
		}
		return false;
	}

	TSharedPtr<FComposableCameraTransitionEvaluator> WrapDirectTransitionForTree(
		UComposableCameraTransitionBase* InTransition,
		UObject* ContextOwner)
	{
		if (!InTransition)
		{
			return nullptr;
		}
		TSharedPtr<FComposableCameraTransitionEvaluator> Eval =
			InTransition->BuildTransitionEvaluator(ContextOwner, /*OwningPCM=*/nullptr, /*bCloneLegacyUObject=*/false);
		if (Eval && InTransition->HasNativeTransitionEvaluator())
		{
			Eval->CopyBaseStateFromTransitionObject(*InTransition);
			if (InTransition->OnTransitionFinishesDelegate.IsBound())
			{
				Eval->OnTransitionFinishesDelegate = InTransition->OnTransitionFinishesDelegate;
			}
		}
		return Eval;
	}

	TSharedPtr<FComposableCameraEvaluationTreeNode> CloneTreeNodeForMutation(
		const FComposableCameraEvaluationTreeNode& SourceNode)
	{
		TSharedPtr<FComposableCameraEvaluationTreeNode> Cloned =
			MakeShared<FComposableCameraEvaluationTreeNode>(SourceNode);
		if (Cloned->IsInner())
		{
			FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Cloned->AsInner();
			if (Inner.TransitionEvaluator)
			{
				Inner.TransitionEvaluator = Inner.TransitionEvaluator->CloneEvaluator();
			}
			else if (Inner.Transition)
			{
				UComposableCameraTransitionBase* ClonedTransition = Inner.Transition->CloneTransitionInstance();
				Inner.Transition = ClonedTransition;
				Inner.TransitionLifetime = ClonedTransition
					? TSharedPtr<FComposableCameraEvaluationTransitionLifetime>(
						MakeShared<FComposableCameraEvaluationTransitionLifetime>(ClonedTransition))
					: nullptr;
			}
		}
		return Cloned;
	}
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeLeafNodeWrapper
// -------------------------------------------------------

FComposableCameraEvaluationCameraLifetime::FComposableCameraEvaluationCameraLifetime(UComposableCameraInstance* InCamera)
	: Camera(InCamera)
{
}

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

FComposableCameraEvaluationTransitionLifetime::FComposableCameraEvaluationTransitionLifetime(UComposableCameraTransitionBase* InTransition)
	: Transition(InTransition)
{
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
	FComposableCameraPose OutPose;
	EvaluateInto(DeltaTime, OutPose);
	return OutPose;
}

void FComposableCameraEvaluationTreeLeafNodeWrapper::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	if (!IsValid(RunningCamera) || RunningCamera->IsRetired())
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT("RunningCamera is null or retired when evaluating leaf node."));
		OutPose = FComposableCameraPose{};
		return;
	}

	if (bFrozen)
	{
		OutPose = RunningCamera->GetCameraPose();
		return;
	}

	OutPose = RunningCamera->TickCamera(DeltaTime);
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeReferenceLeafNodeWrapper
// -------------------------------------------------------

FComposableCameraPose FComposableCameraEvaluationTreeReferenceLeafNodeWrapper::Evaluate(float DeltaTime)
{
	FComposableCameraPose OutPose;
	EvaluateInto(DeltaTime, OutPose);
	return OutPose;
}

void FComposableCameraEvaluationTreeReferenceLeafNodeWrapper::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	if (!SnapshotRoot.IsValid())
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("SnapshotRoot is null when evaluating reference leaf node."));
		OutPose = FComposableCameraPose{};
		return;
	}

	if (bFrozen && LastEvaluatedFrameCounter != MAX_uint64)
	{
		OutPose = CachedPose;
		return;
	}

	const uint64 CurrentFrame = GFrameCounter;
	if (LastEvaluatedFrameCounter == CurrentFrame)
	{
		OutPose = CachedPose;
		return;
	}

	const float EffectiveDeltaTime = bFrozen ? 0.f : DeltaTime;
	const TSharedPtr<FComposableCameraEvaluationTreeNode> SnapshotToEvaluate = SnapshotRoot;
	const TObjectPtr<UComposableCameraPatchManager> CapturedPatchManager = SourcePatchManager;
	SnapshotToEvaluate->EvaluateInto(EffectiveDeltaTime, OutPose);
	if (IsValid(CapturedPatchManager))
	{
		OutPose = CapturedPatchManager->Apply(EffectiveDeltaTime, OutPose, /*bDeduplicateWithinFrame=*/true);
	}
	CachedPose = OutPose;
	LastEvaluatedFrameCounter = CurrentFrame;
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeInnerNodeWrapper
// -------------------------------------------------------

DECLARE_CYCLE_STAT(TEXT("EvalTree Evaluate"),           STAT_CCS_EvaluationTree_Evaluate,     STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("EvalTree InnerNode Evaluate"), STAT_CCS_EvalTree_InnerNode_Evaluate, STATGROUP_CCS);

FComposableCameraPose FComposableCameraEvaluationTreeInnerNodeWrapper::Evaluate(float DeltaTime)
{
	FComposableCameraPose OutPose;
	EvaluateInto(DeltaTime, OutPose);
	return OutPose;
}

void FComposableCameraEvaluationTreeInnerNodeWrapper::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_EvalTree_InnerNode_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_EvalTree_InnerNode_Evaluate);

	if (!RightNode)
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT("RightNode is null in inner evaluation node."));
		OutPose = FComposableCameraPose{};
		return;
	}

	if (bFrozen && LastEvaluatedFrameCounter != MAX_uint64)
	{
		OutPose = CachedBlendedPose;
		return;
	}

	const uint64 CurrentFrame = GFrameCounter;
	if (LastEvaluatedFrameCounter == CurrentFrame)
	{
		OutPose = CachedBlendedPose;
		return;
	}

	const float EffectiveDeltaTime = bFrozen ? 0.f : DeltaTime;
	const TSharedPtr<FComposableCameraEvaluationTreeNode> TargetNode = RightNode;
	const TSharedPtr<FComposableCameraEvaluationTreeNode> SourceNode = LeftNode;
	const TSharedPtr<FComposableCameraTransitionEvaluator> EvaluatedTransitionEval = TransitionEvaluator;
	UComposableCameraTransitionBase* LegacyEvaluatedTransition = Transition.Get();
	FComposableCameraPose TargetPose;
	TargetNode->EvaluateInto(EffectiveDeltaTime, TargetPose);

	const bool bHasActiveTransition = EvaluatedTransitionEval
		? !EvaluatedTransitionEval->IsFinished()
		: (LegacyEvaluatedTransition && !LegacyEvaluatedTransition->IsFinished());
	if (!bHasActiveTransition || !ComposableCameraEvaluationTreePrivate::HasBlendSource(SourceNode.Get()))
	{
		if (EventToken && !bFrozen)
		{
			EventToken->Finish(!bHasActiveTransition);
		}
		CachedBlendedPose = TargetPose;
		LastEvaluatedFrameCounter = CurrentFrame;
		OutPose = MoveTemp(TargetPose);
		return;
	}
	FComposableCameraPose SourcePose;
	SourceNode->EvaluateInto(EffectiveDeltaTime, SourcePose);

	if (EvaluatedTransitionEval)
	{
#if !UE_BUILD_SHIPPING
		EvaluatedTransitionEval->LastDebugSource = {
			SourcePose.Position,
			SourcePose.Rotation,
			static_cast<float>(SourcePose.GetEffectiveFieldOfView())
		};
		EvaluatedTransitionEval->LastDebugTarget = {
			TargetPose.Position,
			TargetPose.Rotation,
			static_cast<float>(TargetPose.GetEffectiveFieldOfView())
		};
#endif

		EvaluatedTransitionEval->EvaluateInto(EffectiveDeltaTime, SourcePose, TargetPose, OutPose);

#if !UE_BUILD_SHIPPING
		EvaluatedTransitionEval->LastDebugBlended = {
			OutPose.Position,
			OutPose.Rotation,
			static_cast<float>(OutPose.GetEffectiveFieldOfView())
		};
#endif
	}
	else if (LegacyEvaluatedTransition)
	{
#if !UE_BUILD_SHIPPING
		LegacyEvaluatedTransition->LastDebugSource = {
			SourcePose.Position,
			SourcePose.Rotation,
			static_cast<float>(SourcePose.GetEffectiveFieldOfView())
		};
		LegacyEvaluatedTransition->LastDebugTarget = {
			TargetPose.Position,
			TargetPose.Rotation,
			static_cast<float>(TargetPose.GetEffectiveFieldOfView())
		};
#endif

		OutPose = LegacyEvaluatedTransition->Evaluate(EffectiveDeltaTime, SourcePose, TargetPose);

#if !UE_BUILD_SHIPPING
		LegacyEvaluatedTransition->LastDebugBlended = {
			OutPose.Position,
			OutPose.Rotation,
			static_cast<float>(OutPose.GetEffectiveFieldOfView())
		};
#endif
	}

	if (EventToken && !bFrozen && EvaluatedTransitionEval && EvaluatedTransitionEval->IsFinished())
	{
		EventToken->Finish(true);
	}
	CachedBlendedPose = OutPose;
	LastEvaluatedFrameCounter = CurrentFrame;
}

// -------------------------------------------------------
// FComposableCameraEvaluationTreeNode
// -------------------------------------------------------

FComposableCameraPose FComposableCameraEvaluationTreeNode::Evaluate(float DeltaTime)
{
	FComposableCameraPose OutPose;
	EvaluateInto(DeltaTime, OutPose);
	return OutPose;
}

void FComposableCameraEvaluationTreeNode::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	Visit([DeltaTime, &OutPose](auto& Node)
	{
		Node.EvaluateInto(DeltaTime, OutPose);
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
	FComposableCameraPose ResultPose;
	EvaluateInto(DeltaTime, ResultPose);
	return ResultPose;
}

void UComposableCameraEvaluationTree::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_EvaluationTree_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_EvaluationTree_Evaluate);

	if (!RootNode)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("EvaluationTree has no root node. Has a camera been activated?"));
		OutPose = FComposableCameraPose{};
		return;
	}

	{
		const TSharedPtr<FComposableCameraEvaluationTreeNode> RootToEvaluate = RootNode;
		RootToEvaluate->EvaluateInto(DeltaTime, OutPose);
	}

	PruneFinishedTransitions();
}

void UComposableCameraEvaluationTree::OnActivateNewCamera(
	UComposableCameraInstance* NewCamera,
	UComposableCameraTransitionBase* InTransition,
	bool bFreezeSourceCamera)
{
	OnActivateNewCamera(
		NewCamera,
		ComposableCameraEvaluationTreePrivate::WrapDirectTransitionForTree(InTransition, this),
		bFreezeSourceCamera);
}

void UComposableCameraEvaluationTree::OnActivateNewCamera(
	UComposableCameraInstance* NewCamera,
	TSharedPtr<FComposableCameraTransitionEvaluator> InTransitionEvaluator,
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
	UComposableCameraInstance* PreviousCamera = RunningCamera;
	RunningCamera = NewCamera;

	if (!RootNode)
	{
		// First camera ever: just set it as root.
		RootNode = NewLeaf;
	}
	else if (!InTransitionEvaluator)
	{
		// Camera cut (no transition). If the root is an inter-context transition
		// (left child is a reference leaf), replace only the RIGHT subtree to
		// preserve the inter-context blend. Otherwise replace the whole tree.
		if (RootNode->IsInner())
		{
			const FComposableCameraEvaluationTreeInnerNodeWrapper& ConstRootInner = RootNode->AsInner();
			if (ConstRootInner.LeftNode && ConstRootInner.LeftNode->IsReferenceLeaf())
			{
				// COW clone RootNode when externally captured by a ReferenceLeaf SnapshotRoot.
				if (!RootNode.IsUnique())
				{
					RootNode = ComposableCameraEvaluationTreePrivate::CloneTreeNodeForMutation(*RootNode);
				}
				RootNode->AsInner().RightNode = NewLeaf;
				return;
			}
		}

		// No inter-context root: full tree replacement (standard hard cut).
		RootNode = NewLeaf;
	}
	else
	{
		if (RootNode->IsInner())
		{
			const FComposableCameraEvaluationTreeInnerNodeWrapper& ConstRootInner = RootNode->AsInner();
			if (ConstRootInner.LeftNode && ConstRootInner.LeftNode->IsReferenceLeaf())
			{
				if (!RootNode.IsUnique())
				{
					RootNode = ComposableCameraEvaluationTreePrivate::CloneTreeNodeForMutation(*RootNode);
				}
				FComposableCameraEvaluationTreeInnerNodeWrapper& RootInner = RootNode->AsInner();
				TSharedPtr<FComposableCameraEvaluationTreeNode> CurrentRight = RootInner.RightNode;

				if (bFreezeSourceCamera && CurrentRight)
				{
					CurrentRight = CloneFrozenSubtree(CurrentRight, true);
				}

				FComposableCameraEvaluationTreeInnerNodeWrapper IntraWrapper;
				IntraWrapper.TransitionEvaluator = MoveTemp(InTransitionEvaluator);
				IntraWrapper.LeftNode = CurrentRight;
				IntraWrapper.RightNode = NewLeaf;
				if (ComposableCameraEvaluationTreePrivate::HasBlendSource(CurrentRight.Get()))
				{
					FComposableCameraTransitionEventToken::Start(*this, IntraWrapper, PreviousCamera, NewCamera);
				}

				TSharedPtr<FComposableCameraEvaluationTreeNode> NewIntraNode = MakeShared<FComposableCameraEvaluationTreeNode>();
				NewIntraNode->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(IntraWrapper));

				RootInner.RightNode = NewIntraNode;

				return;
			}
		}

		TSharedPtr<FComposableCameraEvaluationTreeNode> SourceRoot = bFreezeSourceCamera
			? CloneFrozenSubtree(RootNode, true)
			: RootNode;

		FComposableCameraEvaluationTreeInnerNodeWrapper InnerWrapper;
		InnerWrapper.TransitionEvaluator = MoveTemp(InTransitionEvaluator);
		InnerWrapper.LeftNode = SourceRoot;
		InnerWrapper.RightNode = NewLeaf;
		if (ComposableCameraEvaluationTreePrivate::HasBlendSource(SourceRoot.Get()))
		{
			FComposableCameraTransitionEventToken::Start(*this, InnerWrapper, PreviousCamera, NewCamera);
		}

		TSharedPtr<FComposableCameraEvaluationTreeNode> NewRoot = MakeShared<FComposableCameraEvaluationTreeNode>();
		NewRoot->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(InnerWrapper));
		RootNode = NewRoot;
	}

}

void UComposableCameraEvaluationTree::CaptureSnapshot(FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& OutReference)
{
	OutReference.SnapshotRoot = RootNode;
	OutReference.SnapshotLifetime = SnapshotLifetime.Pin();
	if (!OutReference.SnapshotLifetime)
	{
		OutReference.SnapshotLifetime = MakeShared<FComposableCameraSnapshotLifetime>();
		SnapshotLifetime = OutReference.SnapshotLifetime;
	}
}

void UComposableCameraEvaluationTree::OnActivateNewCameraWithReferenceSource(
	UComposableCameraInstance* NewCamera,
	UComposableCameraTransitionBase* InTransition,
	UComposableCameraDirector* SourceDirector,
	bool bFreezeSourceCamera)
{
	OnActivateNewCameraWithReferenceSource(
		NewCamera,
		ComposableCameraEvaluationTreePrivate::WrapDirectTransitionForTree(InTransition, this),
		SourceDirector,
		bFreezeSourceCamera);
}

void UComposableCameraEvaluationTree::OnActivateNewCameraWithReferenceSource(
	UComposableCameraInstance* NewCamera,
	TSharedPtr<FComposableCameraTransitionEvaluator> InTransitionEvaluator,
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

	if (!InTransitionEvaluator)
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
		if (UComposableCameraEvaluationTree* SourceTree = SourceDirector->GetEvaluationTree())
		{
			SourceTree->CaptureSnapshot(RefWrapper);
		}
		RefWrapper.SourcePatchManager  = SourceDirector->GetPatchManager();
		RefWrapper.DebugSourceDirector = SourceDirector;
		RefWrapper.bFrozen             = bFreezeSourceCamera;
		if (bFreezeSourceCamera)
		{
			FComposableCameraPose UnusedPrevPose;
			SourceDirector->ResolveTransitionSourcePoses(RefWrapper.CachedPose, UnusedPrevPose);
			RefWrapper.LastEvaluatedFrameCounter = GFrameCounter;
		}

		TSharedPtr<FComposableCameraEvaluationTreeNode> RefLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
		RefLeaf->Wrapper.Set<FComposableCameraEvaluationTreeReferenceLeafNodeWrapper>(MoveTemp(RefWrapper));

		// Build the inner node: reference leaf (source) ->transition ->new camera (target).
		FComposableCameraEvaluationTreeInnerNodeWrapper InnerWrapper;
		InnerWrapper.TransitionEvaluator = MoveTemp(InTransitionEvaluator);
		InnerWrapper.LeftNode = RefLeaf;
		InnerWrapper.RightNode = NewLeaf;
		if (ComposableCameraEvaluationTreePrivate::HasBlendSource(RefLeaf.Get()))
		{
			FComposableCameraTransitionEventToken::Start(*this, InnerWrapper, SourceDirector->GetRunningCamera(), NewCamera);
		}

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
	OnResumeCurrentTreeWithReferenceSource(
		ComposableCameraEvaluationTreePrivate::WrapDirectTransitionForTree(InTransition, this),
		SourceDirector,
		bFreezeSourceCamera);
}

void UComposableCameraEvaluationTree::OnResumeCurrentTreeWithReferenceSource(
	TSharedPtr<FComposableCameraTransitionEvaluator> InTransitionEvaluator,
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

	if (!InTransitionEvaluator)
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
	if (UComposableCameraEvaluationTree* SourceTree = SourceDirector->GetEvaluationTree())
	{
		SourceTree->CaptureSnapshot(RefWrapper);
	}
	RefWrapper.SourcePatchManager  = SourceDirector->GetPatchManager();
	RefWrapper.DebugSourceDirector = SourceDirector;
	RefWrapper.bFrozen             = bFreezeSourceCamera;
	if (bFreezeSourceCamera)
	{
		FComposableCameraPose UnusedPrevPose;
		SourceDirector->ResolveTransitionSourcePoses(RefWrapper.CachedPose, UnusedPrevPose);
		RefWrapper.LastEvaluatedFrameCounter = GFrameCounter;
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
	InnerWrapper.TransitionEvaluator = MoveTemp(InTransitionEvaluator);
	InnerWrapper.LeftNode   = RefLeaf;
	InnerWrapper.RightNode  = RootNode;   // preserved, NOT destroyed
	if (ComposableCameraEvaluationTreePrivate::HasBlendSource(RefLeaf.Get()))
	{
		FComposableCameraTransitionEventToken::Start(*this, InnerWrapper, SourceDirector->GetRunningCamera(), RunningCamera);
	}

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
	TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedRoot =
		CollapseFinishedTransitions(RootToPrune, PruneOperation, /*bCallerPinsOneExtraRef=*/true);
	if (ComposableCameraEvaluationTreePrivate::OperationSerial == PruneOperation && RootNode == RootToPrune)
	{
		RootNode = MoveTemp(PrunedRoot);
	}
}

TSharedPtr<FComposableCameraEvaluationTreeNode> UComposableCameraEvaluationTree::CollapseFinishedTransitions(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& InNode,
	uint64 PruneOperation,
	bool bCallerPinsOneExtraRef)
{
	if (!InNode || ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
	{
		return InNode;
	}

	if (InNode->LastPrunedOperation == PruneOperation)
	{
		return InNode->PrunedReplacement.Pin();
	}

	const int32 MaxExclusiveRefs = bCallerPinsOneExtraRef ? 2 : 1;
	const bool bExclusivelyOwned = InNode.GetSharedReferenceCount() <= MaxExclusiveRefs;
	TSharedPtr<FComposableCameraEvaluationTreeNode> Node = InNode;
	TSharedPtr<FComposableCameraEvaluationTreeNode> Replacement;
	// Reference leaves evaluate their captured roots directly, bypassing the
	// source tree's Evaluate/cleanup pair. Traverse that captured topology,
	// never the source Director's current root. Frozen cached poses stay intact;
	// this pass neither evaluates nodes nor finishes paused transitions.
	if (Node->IsReferenceLeaf())
	{
		FComposableCameraEvaluationTreeReferenceLeafNodeWrapper& Reference = Node->AsReferenceLeaf();
		const FComposableCameraEvaluationTreeNode* OriginalSnapshotPtr = Reference.SnapshotRoot.Get();
		TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedSnapshot =
			CollapseFinishedTransitions(Reference.SnapshotRoot, PruneOperation);
		if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
		{
			return Node;
		}
		if (PrunedSnapshot.Get() != OriginalSnapshotPtr)
		{
			if (bExclusivelyOwned)
			{
				Reference.SnapshotRoot = MoveTemp(PrunedSnapshot);
			}
			else
			{
				Replacement = ComposableCameraEvaluationTreePrivate::CloneTreeNodeForMutation(*Node);
				Replacement->AsReferenceLeaf().SnapshotRoot = MoveTemp(PrunedSnapshot);
			}
		}
	}
	else if (Node->IsInner())
	{
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
		const bool bFrozenWithPose = Inner.bFrozen && Inner.LastEvaluatedFrameCounter != MAX_uint64;
		if (!bFrozenWithPose)
		{
			// A canceled cleanup may already have released the source. Match the
			// target-only Evaluate path and finish collapsing it on the next pass.
			const bool bTransitionDone = Inner.TransitionEvaluator
				? (!Inner.bFrozen && Inner.TransitionEvaluator->IsFinished())
				: (!Inner.Transition || (!Inner.bFrozen && Inner.Transition->IsFinished()));
			if (bTransitionDone || !ComposableCameraEvaluationTreePrivate::HasBlendSource(Inner.LeftNode.Get()))
			{
				if (Inner.EventToken)
				{
					Inner.EventToken->Finish(bTransitionDone);
				}
				// Release only this source path when exclusively owned; shared DAG snapshots retain their edges.
				if (bExclusivelyOwned)
				{
					Inner.LeftNode.Reset();
				}
				if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
				{
					return Node;
				}
				TSharedPtr<FComposableCameraEvaluationTreeNode> CollapsedRight =
					CollapseFinishedTransitions(Inner.RightNode, PruneOperation);
				if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
				{
					return Node;
				}
				Node->PrunedReplacement = CollapsedRight;
				Node->LastPrunedOperation = PruneOperation;
				return CollapsedRight;
			}
			else
			{
				const FComposableCameraEvaluationTreeNode* OriginalLeftPtr = Inner.LeftNode.Get();
				const FComposableCameraEvaluationTreeNode* OriginalRightPtr = Inner.RightNode.Get();
				TSharedPtr<FComposableCameraEvaluationTreeNode> PrunedLeft =
					CollapseFinishedTransitions(Inner.LeftNode, PruneOperation);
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

				if (PrunedLeft.Get() != OriginalLeftPtr || PrunedRight.Get() != OriginalRightPtr)
				{
					if (bExclusivelyOwned)
					{
						Inner.LeftNode = MoveTemp(PrunedLeft);
						Inner.RightNode = MoveTemp(PrunedRight);
					}
					else
					{
						Replacement = ComposableCameraEvaluationTreePrivate::CloneTreeNodeForMutation(*Node);
						Replacement->AsInner().LeftNode = MoveTemp(PrunedLeft);
						Replacement->AsInner().RightNode = MoveTemp(PrunedRight);
					}
				}
			}
		}
	}

	// Assignments above can release a final leaf and invoke user callbacks too.
	if (ComposableCameraEvaluationTreePrivate::OperationSerial != PruneOperation)
	{
		return Node;
	}
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& FinalNode = Replacement ? Replacement : Node;
	Node->PrunedReplacement = FinalNode;
	Node->LastPrunedOperation = PruneOperation;
	return FinalNode;
}

TSharedPtr<FComposableCameraEvaluationTreeNode> UComposableCameraEvaluationTree::CloneFrozenSubtree(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node, bool bFrozen)
{
	if (!Node)
	{
		return nullptr;
	}

	TSharedPtr<FComposableCameraEvaluationTreeNode> Target = Node.IsUnique()
		? Node
		: ComposableCameraEvaluationTreePrivate::CloneTreeNodeForMutation(*Node);

	if (Target->IsLeaf())
	{
		Target->AsLeaf().bFrozen = bFrozen;
	}
	else if (Target->IsReferenceLeaf())
	{
		Target->AsReferenceLeaf().bFrozen = bFrozen;
	}
	else if (Target->IsInner())
	{
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Target->AsInner();
		Inner.bFrozen = bFrozen;
		Inner.LeftNode = CloneFrozenSubtree(Inner.LeftNode, bFrozen);
		Inner.RightNode = CloneFrozenSubtree(Inner.RightNode, bFrozen);
	}

	return Target;
}

void UComposableCameraEvaluationTree::BuildDebugSnapshot(TArray<FComposableCameraTreeNodeSnapshot>& OutNodes) const
{
#if !UE_BUILD_SHIPPING
	if (!RootNode)
	{
		return;
	}

	// Source-first DFS would otherwise consume the active target via a shared
	// snapshot. Reserve its path first, then emit each DAG node exactly once.
	TSet<const FComposableCameraEvaluationTreeNode*> VisitedNodes;
	const FComposableCameraEvaluationTreeNode* Target = RootNode.Get();
	while (Target)
	{
		VisitedNodes.Add(Target);
		Target = Target->IsInner() ? Target->AsInner().RightNode.Get() : nullptr;
	}

	// Root has no siblings ->bIsLastSibling = true trivially; no ancestors ->mask 0.
	BuildNodeDebugSnapshot(RootNode, 0, true, 0u, VisitedNodes, /*bOnTargetPath=*/true, OutNodes);
#else
	(void)OutNodes;
#endif
}

void UComposableCameraEvaluationTree::BuildNodeDebugSnapshot(
	const TSharedPtr<FComposableCameraEvaluationTreeNode>& Node,
	int32 Depth,
	bool bIsLastSibling,
	uint32 AncestorLastFlagsBitmask,
	TSet<const FComposableCameraEvaluationTreeNode*>& VisitedNodes,
	bool bOnTargetPath,
	TArray<FComposableCameraTreeNodeSnapshot>& OutNodes,
	bool bInReferencedSubtree)
{
#if !UE_BUILD_SHIPPING
	if (!Node)
	{
		return;
	}

	if (!bOnTargetPath)
	{
		bool bAlreadyVisited = false;
		VisitedNodes.Add(Node.Get(), &bAlreadyVisited);
		if (bAlreadyVisited)
		{
			return;
		}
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
		Entry.bIsDominantLeaf = bOnTargetPath;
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
		// itself a reference leaf. Captured subtrees never own dominance.
		Entry.bIsDominantLeaf = bOnTargetPath;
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
				VisitedNodes,
				/*bOnTargetPath=*/false,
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
		if (Inner.TransitionEvaluator)
		{
			Entry.DisplayLabel       = Inner.TransitionEvaluator->GetTransitionClassName();
			Entry.TransitionProgress = Inner.TransitionEvaluator->GetPercentage();
			Entry.TransitionTotal    = Inner.TransitionEvaluator->GetTransitionTime();
			Entry.TransitionElapsed  = Entry.TransitionTotal - Inner.TransitionEvaluator->GetRemainingTime();

			constexpr int32 CurveSamples = 24;
			Entry.BlendCurveSamples.Reserve(CurveSamples + 1);
			for (int32 i = 0; i <= CurveSamples; ++i)
			{
				const float NormalizedT = static_cast<float>(i) / static_cast<float>(CurveSamples);
				Entry.BlendCurveSamples.Add(Inner.TransitionEvaluator->GetBlendWeightAt(NormalizedT));
			}
		}
		else if (Inner.Transition)
		{
			Entry.DisplayLabel       = Inner.Transition->GetClass()->GetName();
			Entry.TransitionProgress = Inner.Transition->GetPercentage();
			Entry.TransitionTotal    = Inner.Transition->GetTransitionTime();
			Entry.TransitionElapsed  = Entry.TransitionTotal - Inner.Transition->GetRemainingTime();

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
		BuildNodeDebugSnapshot(Inner.LeftNode,  Depth + 1, false, NewMask, VisitedNodes, false, OutNodes, bInReferencedSubtree);
		BuildNodeDebugSnapshot(Inner.RightNode, Depth + 1, true,  NewMask, VisitedNodes, bOnTargetPath, OutNodes, bInReferencedSubtree);
	}
#else
	(void)Node;
	(void)Depth;
	(void)bIsLastSibling;
	(void)AncestorLastFlagsBitmask;
	(void)VisitedNodes;
	(void)bOnTargetPath;
	(void)OutNodes;
	(void)bInReferencedSubtree;
#endif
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
		if (Inner.TransitionEvaluator)
		{
			Inner.TransitionEvaluator->DrawTransitionDebug(Draw, bViewerIsOutsideCamera);
		}
		else if (Inner.Transition)
		{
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

	// Lock only this node's own fields; copy child pointers under the lock and recurse
	// after releasing it so shared DAG subtrees can never deadlock across GC workers.
	TSharedPtr<FComposableCameraEvaluationTreeNode> ChildA;
	TSharedPtr<FComposableCameraEvaluationTreeNode> ChildB;
	{
		UE::TUniqueLock<UE::FMutex> Lock(Node->GCReferenceMutex.Mutex);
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
			// RefLeaf owns cameras / transitions indirectly through its captured
			// SnapshotRoot subtree; recurse so everything reachable stays GC-pinned
			// even if the originating director has already been popped.
			Collector.AddReferencedObject(RefLeaf.SourcePatchManager);
			WalkPose(RefLeaf.CachedPose);
			ChildA = RefLeaf.SnapshotRoot;
		}
		else if (Node->IsInner())
		{
			FComposableCameraEvaluationTreeInnerNodeWrapper& Inner = Node->AsInner();
			if (Inner.TransitionEvaluator)
			{
				Inner.TransitionEvaluator->AddReferencedObjects(Collector);
			}
			if (Inner.Transition)
			{
				Collector.AddReferencedObject(Inner.Transition);
			}
			WalkPose(Inner.CachedBlendedPose);
			ChildA = Inner.LeftNode;
			ChildB = Inner.RightNode;
		}
	}
	AddTreeReferencedObjects(ChildA, Collector, VisitedNodes);
	AddTreeReferencedObjects(ChildB, Collector, VisitedNodes);
}
