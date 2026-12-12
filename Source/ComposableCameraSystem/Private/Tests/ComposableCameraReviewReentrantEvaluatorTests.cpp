// Copyright 2026 Sulley. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Misc/AutomationTest.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Tests/ComposableCameraBatch6CoreTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "UObject/StrongObjectPtr.h"

namespace ComposableCameraReviewReentrantEvaluator
{
	struct FTestWorld
	{
		UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
		FTestWorld()
		{
			GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
		}
		~FTestWorld()
		{
			UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
			UComposableCameraBatch6ReentrantInitNode::GOnFirstTickCallback = nullptr;
			UComposableCameraBatch6ReentrantInitNode::GOnTickCallback = nullptr;
			UComposableCameraCycle5ReentrantTeardownNode::GOnTeardownCallback = nullptr;
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}
	};

	template<typename AssetType, typename NodeType>
	AssetType* MakeAsset()
	{
		auto* Asset = NewObject<AssetType>();
		Asset->NodeTemplates.Add(NewObject<NodeType>(Asset));
		Asset->NodePinOverrides.AddDefaulted();
		Asset->ExecutionOrder = {0};
		auto& Step = Asset->FullExecChain.AddDefaulted_GetRef();
		Step.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step.CameraNodeIndex = 0;
		Asset->Build(false);
		return Asset;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewSequenceEvaluatorCallbacks,
	"ComposableCameraSystem.Review.EvaluatorCallbacks.SequenceReentry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewSequenceEvaluatorCallbacks::RunTest(const FString&)
{
	using namespace ComposableCameraReviewReentrantEvaluator;
	FTestWorld Scope;
	auto* Owner = Scope.World->SpawnActor<AActor>();
	auto* Component = NewObject<UComposableCameraLevelSequenceComponent>(Owner);
	Owner->AddInstanceComponent(Component);
	Component->TypeAssetReference.TypeAsset = MakeAsset<UComposableCameraTypeAsset, UComposableCameraBatch6ReentrantInitNode>();
	// The second node must never execute after the first one tears down the component.
	auto* CameraAsset = Component->TypeAssetReference.TypeAsset.Get();
	CameraAsset->NodeTemplates.Add(NewObject<UComposableCameraBatch6ReentrantInitNode>(CameraAsset));
	CameraAsset->NodePinOverrides.AddDefaulted();
	CameraAsset->ExecutionOrder.Add(1);
	auto& Second = CameraAsset->FullExecChain.AddDefaulted_GetRef();
	Second.EntryType = EComposableCameraExecEntryType::CameraNode;
	Second.CameraNodeIndex = 1;
	CameraAsset->Build(false);
	Component->RegisterComponent();
	int32 Initializes = 0;
	TStrongObjectPtr<UComposableCameraCameraNodeBase> PendingSibling;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		if (++Initializes == 1)
		{
			PendingSibling.Reset(Component->GetInternalEvaluator()->GetMutableCameraNodeUObject(1));
			Component->SetEvaluationEnabled(false);
		}
	};
	Component->TickComponent(0.016f, LEVELTICK_All, nullptr);
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
	TestEqual(TEXT("Cancellation stops the remaining node initializers"), Initializes, 1);
	TestNull(TEXT("A cancelled build cannot republish its evaluator"), Component->GetInternalEvaluator());
	UTEST_NOT_NULL("The sibling was allocated before initialization", PendingSibling.Get());
	TestNull(TEXT("Cancelled sibling released its prebound pins"), PendingSibling->GetRuntimeDataBlock());

	Component->SetEvaluationEnabled(true);
	auto* Section = NewObject<UMovieSceneComposableCameraPatchSection>();
	Section->PatchAsset = MakeAsset<UComposableCameraPatchTypeAsset, UComposableCameraCycle5ReentrantTeardownNode>();
	Component->SetSequencerPatchOverlay(Section, {}, 1.f);
	int32 Calls = 0;
	UComposableCameraCycle5ReentrantTeardownNode::GOnTeardownCallback = [&](int32)
	{
		if (++Calls == 1)
		{
			Component->SetSequencerPatchOverlay(Section, {}, 0.25f);
		}
	};
	Component->RemoveSequencerPatchOverlay(Section);
	UComposableCameraCycle5ReentrantTeardownNode::GOnTeardownCallback = nullptr;
	TArray<FComposableCameraPatchSnapshot> Snapshots;
	Component->BuildSequencerPatchSnapshot(Snapshots);
	TestEqual(TEXT("Only original overlay torn down"), Calls, 1);
	TestTrue(TEXT("Replacement created by teardown survives"),
		Snapshots.Num() == 1 && Snapshots[0].Alpha == 0.25f);
	Component->RemoveSequencerPatchOverlay(Section);

	int32 Ticks = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnTickCallback = [&]
	{
		if (++Ticks == 1) Component->UnregisterComponent();
	};
	Component->TickComponent(0.016f, LEVELTICK_All, nullptr);
	TestEqual(TEXT("No second Tick after component teardown"), Ticks, 1);
	TestNull(TEXT("Unregistered host released its evaluator"), Component->GetInternalEvaluator());

	Component->TypeAssetReference.TypeAsset = MakeAsset<UComposableCameraTypeAsset, UComposableCameraFieldOfViewNode>();
	Component->RegisterComponent();
	Section->PatchAsset = MakeAsset<UComposableCameraPatchTypeAsset, UComposableCameraBatch6ReentrantInitNode>();
	Component->SetSequencerPatchOverlay(Section, {}, 1.f);
	bool bRemovedInTick = false;
	UComposableCameraBatch6ReentrantInitNode::GOnTickCallback = [&]
	{
		bRemovedInTick = true;
		Component->RemoveSequencerPatchOverlay(Section);
	};
	Component->TickComponent(0.016f, LEVELTICK_All, nullptr);
	TestTrue(TEXT("Overlay removed itself during tick"), bRemovedInTick);
	Snapshots.Reset();
	Component->BuildSequencerPatchSnapshot(Snapshots);
	TestTrue(TEXT("Removed overlay remains absent"), Snapshots.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewRetainedLegacyNode,
	"ComposableCameraSystem.Review.EvaluatorCallbacks.RetainedLegacyNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewRetainedLegacyNode::RunTest(const FString&)
{
	using namespace ComposableCameraReviewReentrantEvaluator;
	FTestWorld Scope;
	auto* Owner = Scope.World->SpawnActor<AActor>();
	auto* Component = NewObject<UComposableCameraLevelSequenceComponent>(Owner);
	Owner->AddInstanceComponent(Component);
	Component->TypeAssetReference.TypeAsset = MakeAsset<UComposableCameraTypeAsset, UComposableCameraBatch6ReentrantInitNode>();
	Component->RegisterComponent();

	// Model a Blueprint storing Self in an external variable before unregistering its host.
	TStrongObjectPtr<UComposableCameraCameraNodeBase> RetainedNode;
	int32 Ticks = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnFirstTickCallback = [&](UComposableCameraCameraNodeBase* Node)
	{
		RetainedNode.Reset(Node);
		TestNotNull(TEXT("First tick has an evaluator"), Node->GetOwningEvaluator());
		TestNotNull(TEXT("First tick has a data block"), Node->GetRuntimeDataBlock());
		Component->UnregisterComponent();
	};
	UComposableCameraBatch6ReentrantInitNode::GOnTickCallback = [&] { ++Ticks; };
	Component->TickComponent(0.016f, LEVELTICK_All, nullptr);
	UTEST_NOT_NULL("First tick retained the runtime node", RetainedNode.Get());
	TestNull(TEXT("Unregistration released the evaluator"), Component->GetInternalEvaluator());
	TestEqual(TEXT("First tick cancellation skips the same node's main tick"), Ticks, 0);
	// Only compare addresses. Calling GetOwningCameraTags on a stale evaluator would be unsafe.
	TestNull(TEXT("Retained node released its evaluator"), RetainedNode->GetOwningEvaluator());
	TestNull(TEXT("Retained node released its data block"), RetainedNode->GetRuntimeDataBlock());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewPatchEvaluatorCallbacks,
	"ComposableCameraSystem.Review.EvaluatorCallbacks.PatchReentry",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewPatchEvaluatorCallbacks::RunTest(const FString&)
{
	using namespace ComposableCameraReviewReentrantEvaluator;
	FTestWorld Scope;
	auto* Manager = NewObject<UComposableCameraPatchManager>(Scope.World);
	auto* Patch = MakeAsset<UComposableCameraPatchTypeAsset, UComposableCameraBatch6ReentrantInitNode>();
	Patch->DefaultSingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::RestartExisting;
	Patch->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	auto* First = Manager->AddPatch(Patch, {}, {});
	UTEST_NOT_NULL("First activation", First);
	int32 Calls = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		++Calls;
		Manager->ExpireAll(0.f);
	};
	auto* Restarted = Manager->AddPatch(Patch, {}, {});
	TestEqual(TEXT("Restart calls Initialize"), Calls, 1);
	TestFalse(TEXT("Original instance expired during restart"), First->IsActive());
	TestNull(TEXT("No new handle after cancellation during restart"), Restarted);
	Manager->DestroyAll();

	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
	auto* Live = Manager->AddPatch(Patch, {}, {});
	UTEST_NOT_NULL("Activated before a destructive restart", Live);
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		Manager->DestroyAll();
	};
	auto* Removed = Manager->AddPatch(Patch, {}, {});
	TestNull(TEXT("Release during ResetState cancels BeginPlay"), Removed);
	TestFalse(TEXT("Restarted patch released"), Live->IsActive());
	auto* Cancelled = Manager->AddPatch(Patch, {}, {});
	TestNull(TEXT("Teardown during build cancels activation"), Cancelled);
	TestEqual(TEXT("No orphan after teardown"), Manager->GetActivePatchCount(), 0);

	UComposableCameraPatchHandle* Replacement = nullptr;
	Calls = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		if (++Calls == 1)
		{
			Manager->DestroyAll();
			Replacement = Manager->AddPatch(Patch, {}, {});
		}
	};
	auto* Superseded = Manager->AddPatch(Patch, {}, {});
	TestNull(TEXT("Nested activation cannot revive a superseded build"), Superseded);
	TestTrue(TEXT("Replacement published"), Replacement && Replacement->IsActive());
	TestEqual(TEXT("Single-instance policy still holds"), Manager->GetActivePatchCount(), 1);
	Manager->DestroyAll();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewSingleInstancePatchActivation,
	"ComposableCameraSystem.Review.EvaluatorCallbacks.SingleInstanceActivation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewSingleInstancePatchActivation::RunTest(const FString&)
{
	using namespace ComposableCameraReviewReentrantEvaluator;
	FTestWorld Scope;
	auto* Manager = NewObject<UComposableCameraPatchManager>(Scope.World);
	auto* Patch = MakeAsset<UComposableCameraPatchTypeAsset, UComposableCameraBatch6ReentrantInitNode>();
	Patch->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	using EPolicy = EComposableCameraPatchSingleInstancePolicy;
	for (EPolicy Policy : { EPolicy::IgnoreIfActive, EPolicy::RefreshAndMaxScale, EPolicy::RestartExisting, EPolicy::AllowMultiple })
	{
		Patch->DefaultSingleInstancePolicy = Policy;
		int32 Calls = 0;
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
		{
			// Bound recursion in the broken implementation to one nested request.
			if (++Calls == 1) Manager->AddPatch(Patch, {}, {});
		};
		auto* Handle = Manager->AddPatch(Patch, {}, {});
		TestTrue(TEXT("Initial activation completes"), Handle && Handle->IsActive());
		const int32 Expected = Policy == EPolicy::AllowMultiple ? 2 : 1;
		TestEqual(TEXT("Initialize honors the active concurrency policy"), Calls, Expected);
		TestEqual(TEXT("One instance per single-instance asset"), Manager->GetActivePatchCount(), Expected);
		if (Policy == EPolicy::RestartExisting)
		{
			Calls = 0;
			auto* Restarted = Manager->AddPatch(Patch, {}, {});
			TestTrue(TEXT("An ordinary restart remains available"), Restarted && Restarted->IsActive());
			TestEqual(TEXT("A restart cannot recursively reset itself"), Calls, 1);
		}
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
		Manager->DestroyAll();
	}
	return true;
}
#endif
