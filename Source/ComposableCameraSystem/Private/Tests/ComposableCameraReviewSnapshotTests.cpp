// Copyright 2026 Sulley. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Utils/ComposableCameraProjectSettings.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewSnapshotPatchLifetime,
	"ComposableCameraSystem.Review.Snapshot.PatchSurvivesInnerCollapse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewSnapshotPatchLifetime::RunTest(const FString&)
{
	TGuardValue<TArray<FName>> Contexts(GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{TEXT("SnapshotBase"), TEXT("SnapshotOverlay")});
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Test world", World);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	auto* PC = World->SpawnActor<APlayerController>();
	auto* PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_TRUE("Camera fixtures", PC && PCM);
	if (!PC->HasActorBegunPlay()) PC->DispatchBeginPlay();
	if (!PCM->HasActorBegunPlay()) PCM->DispatchBeginPlay();
	PC->PlayerCameraManager = PCM;
	ON_SCOPE_EXIT { PC->PlayerCameraManager = nullptr; };
	PCM->InitializeFor(PC);
	auto* CameraClass = AComposableCameraCameraBase::StaticClass();
	UTEST_NOT_NULL("Base camera", PCM->ActivateNewCamera(CameraClass,
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr), {}, {}, TEXT("SnapshotBase")));
	auto* Push = NewObject<UComposableCameraLinearTransition>();
	Push->SetTransitionTime(0.1f);
	UTEST_NOT_NULL("Pushed camera", PCM->ActivateNewCamera(CameraClass, Push, {}, {}, TEXT("SnapshotOverlay")));
	auto* Stack = const_cast<UComposableCameraContextStack*>(PCM->GetContextStack());
	auto* Manager = Stack->GetActiveDirector()->GetPatchManager();
	auto* Patch = NewObject<UComposableCameraPatchTypeAsset>();
	Patch->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	Patch->DefaultEnterDuration = 0.f;
	Patch->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Patch));
	Patch->NodePinOverrides.AddDefaulted();
	Patch->ExecutionOrder = {0};
	auto& Step = Patch->FullExecChain.AddDefaulted_GetRef();
	Step.EntryType = EComposableCameraExecEntryType::CameraNode;
	Step.CameraNodeIndex = 0;
	Patch->Build(false);
	auto* Handle = Manager->AddPatch(Patch, {}, {});
	UTEST_NOT_NULL("Manual patch", Handle);

	auto* Pop = NewObject<UComposableCameraTransitionDataAsset>();
	auto* ReturnBlend = NewObject<UComposableCameraLinearTransition>(Pop);
	ReturnBlend->SetTransitionTime(1.f);
	Pop->Transition = ReturnBlend;
	PCM->PopCameraContext(TEXT("SnapshotOverlay"), Pop);
	++GFrameCounter;
	(void)Stack->Evaluate(0.2f);
	const auto& Root = Stack->GetActiveDirector()->GetEvaluationTree()->GetRootNode();
	UTEST_TRUE("Push collapsed while pop remains active",
		Root && Root->IsInner() && Root->AsInner().LeftNode->AsReferenceLeaf().SnapshotRoot->IsLeaf());
	TestTrue(TEXT("Patch survives the inner collapse"), Handle->IsActive());
	const uint64 Applications = Manager->GetApplyCounter();
	++GFrameCounter;
	(void)Stack->Evaluate(0.2f);
	TestEqual(TEXT("Patch still contributes on the next frame"), Manager->GetApplyCounter(), Applications + 1);
	++GFrameCounter;
	(void)Stack->Evaluate(1.f);
	TestTrue(TEXT("Pop completed"), Root && Root->IsLeaf());
	TestFalse(TEXT("Final snapshot release tears down the patch"), Handle->IsActive());
	TestEqual(TEXT("Manager emptied"), Manager->GetActivePatchCount(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewSnapshotDAGDebug,
	"ComposableCameraSystem.Review.Snapshot.DebugExpandsSharedBranchesOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewSnapshotDAGDebug::RunTest(const FString&)
{
	auto* Base = NewObject<UComposableCameraDirector>();
	auto* Tree = Base->GetEvaluationTree();
	Tree->OnActivateNewCamera(NewObject<UComposableCameraInstance>(Base),
		static_cast<UComposableCameraTransitionBase*>(nullptr));
	// Each unfinished push/pop shares the old root between the captured
	// source path and the resumed target path. Only five new nodes exist.
	constexpr int32 Cycles = 10;
	for (int32 Index = 0; Index < Cycles; ++Index)
	{
		auto* Overlay = NewObject<UComposableCameraDirector>();
		Overlay->GetEvaluationTree()->OnActivateNewCameraWithReferenceSource(
			NewObject<UComposableCameraInstance>(Overlay), NewObject<UComposableCameraLinearTransition>(), Base);
		Tree->OnResumeCurrentTreeWithReferenceSource(NewObject<UComposableCameraLinearTransition>(), Overlay);
		Overlay->GetEvaluationTree()->DestroyAll();
	}
	TArray<FComposableCameraTreeNodeSnapshot> Nodes;
	Tree->BuildDebugSnapshot(Nodes);
	TestEqual(TEXT("All distinct nodes emitted once"), Nodes.Num(), 1 + 5 * Cycles);
	TestTrue(TEXT("Main path still ends in the resumed camera"),
		!Nodes.IsEmpty() && Nodes.Last().bIsDominantLeaf && !Nodes.Last().bInReferencedSubtree);
	Tree->DestroyAll();
	return true;
}
#endif
