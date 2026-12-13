// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Tests/ComposableCameraEventTestReceiver.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace UE::ComposableCameras::EventTests
{
	template <typename SourceType>
	void BindEvents(SourceType* Source, UComposableCameraEventTestReceiver* Receiver)
	{
		Source->OnTransitionStarted.AddDynamic(Receiver, &UComposableCameraEventTestReceiver::HandleStarted);
		Source->OnTransitionCompleted.AddDynamic(Receiver, &UComposableCameraEventTestReceiver::HandleCompleted);
		Source->OnTransitionInterrupted.AddDynamic(Receiver, &UComposableCameraEventTestReceiver::HandleInterrupted);
	}

	struct FEventWorld
	{
		TObjectPtr<UWorld> World = UWorld::CreateWorld(EWorldType::Game, false);
		TObjectPtr<APlayerController> PC;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM;
		TStrongObjectPtr<UComposableCameraEventTestReceiver> Receiver{ NewObject<UComposableCameraEventTestReceiver>() };

		FEventWorld()
		{
			GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
			PC = World->SpawnActor<APlayerController>();
			PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
			if (!PC || !PCM) return;

			// Isolate hard cuts from the project's wildcard transition rules.
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			TGuardValue<TArray<FName>> Names(Settings->ContextNames, TArray<FName>{ TEXT("Gameplay") });
			TGuardValue<TSoftObjectPtr<UComposableCameraTransitionTableDataAsset>> Table(
				Settings->TransitionTable, TSoftObjectPtr<UComposableCameraTransitionTableDataAsset>());
			PC->PlayerCameraManager = PCM;
			PCM->bUseClientSideCameraUpdates = false;
			PCM->InitializeFor(PC);
			BindEvents(PCM.Get(), Receiver.Get());
		}

		~FEventWorld()
		{
			Receiver->StartedCallback = nullptr;
			if (PC) PC->PlayerCameraManager = nullptr;
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSCameraInstanceTransitionEventTest, "ComposableCameraSystem.Events.InstanceEndpoints",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSCameraInstanceTransitionEventTest::RunTest(const FString&)
{
	using namespace UE::ComposableCameras::EventTests;
	FEventWorld Scope;
	UTEST_TRUE("Spawned player and camera manager", Scope.PC && Scope.PCM);
	auto* PCM = Scope.PCM.Get();
	TStrongObjectPtr<UComposableCameraTypeAsset> Camera(NewObject<UComposableCameraTypeAsset>());
	Camera->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Camera.Get()));
	Camera->Build(false);
	TStrongObjectPtr<UComposableCameraTransitionDataAsset> Blend(NewObject<UComposableCameraTransitionDataAsset>());
	Blend->Transition = NewObject<UComposableCameraLinearTransition>(Blend.Get());
	Blend->Transition->SetTransitionTime(0.1f);

	TStrongObjectPtr<UComposableCameraEventTestReceiver> A(NewObject<UComposableCameraEventTestReceiver>());
	TStrongObjectPtr<UComposableCameraEventTestReceiver> B(NewObject<UComposableCameraEventTestReceiver>());
	TStrongObjectPtr<UComposableCameraEventTestReceiver> C(NewObject<UComposableCameraEventTestReceiver>());
	auto* First = PCM->ActivateNewCameraFromTypeAsset(Camera.Get(), nullptr, {}, {});
	UTEST_NOT_NULL("First camera", First);
	BindEvents(First, A.Get());
	PCM->UpdateCamera(0.2f);
	TestTrue(TEXT("Initial activation has no transition"), A->Started.IsEmpty());

	auto* Second = PCM->ActivateNewCameraFromTypeAsset(Camera.Get(), Blend.Get(), {}, {});
	UTEST_NOT_NULL("Second camera", Second);
	// Blueprint binds from the Activate node's return value after the blend was installed.
	BindEvents(Second, B.Get());
	TestTrue(TEXT("Both endpoints wait for dispatch"), A->Started.IsEmpty() && B->Started.IsEmpty());
	PCM->UpdateCamera(0.2f);
	TestFalse(TEXT("Queued notifications do not keep the source alive"), IsValid(First));
	UTEST_EQUAL("One global event", Scope.Receiver->Started.Num(), 1);
	TestTrue(TEXT("Both endpoints receive the same start and completion even after source retirement"),
		A->Started == Scope.Receiver->Started && B->Started == A->Started && A->Completed == A->Started && B->Completed == A->Started);
	TestTrue(TEXT("Each listener sees its own role"),
		A->StartRole == EComposableCameraTransitionRole::Source && A->EndRole == EComposableCameraTransitionRole::Source
		&& B->StartRole == EComposableCameraTransitionRole::Target && B->EndRole == EComposableCameraTransitionRole::Target
		&& Scope.Receiver->StartRole == EComposableCameraTransitionRole::Manager && Scope.Receiver->EndRole == EComposableCameraTransitionRole::Manager);

	auto* Third = PCM->ActivateNewCameraFromTypeAsset(Camera.Get(), Blend.Get(), {}, {});
	UTEST_NOT_NULL("Third camera", Third);
	BindEvents(Third, C.Get());
	C->StartedCallback = [&]()
	{
		// Retire the broadcasting instance and collect it before the listener returns.
		PCM->ActivateNewCameraFromTypeAsset(Camera.Get(), nullptr, {}, {});
		PCM->UpdateCamera(0.01f);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
	};
	PCM->UpdateCamera(0.01f);
	C->StartedCallback = nullptr;
	UTEST_EQUAL("A live target can cut away during Started", C->Started.Num(), 1);
	TestTrue(TEXT("Nested update cannot dispatch the interruption"), B->Interrupted.IsEmpty() && C->Interrupted.IsEmpty());
	PCM->UpdateCamera(0.01f);
	TestTrue(TEXT("Both retired endpoints still receive the matching interruption"),
		B->Interrupted == C->Started && C->Interrupted == C->Started && Scope.Receiver->Interrupted == C->Started);
	TestTrue(TEXT("The former target is now the source"),
		B->EndRole == EComposableCameraTransitionRole::Source && C->EndRole == EComposableCameraTransitionRole::Target);
	TestTrue(TEXT("Unrelated camera receives nothing"), A->Started.Num() == 1 && A->Interrupted.IsEmpty());

	auto* Live = PCM->GetRunningCamera();
	UTEST_NOT_NULL("Camera created by the reentrant cut", Live);
	TStrongObjectPtr<UComposableCameraEventTestReceiver> Both(NewObject<UComposableCameraEventTestReceiver>());
	BindEvents(Live, Both.Get());
	auto* Tree = PCM->GetContextStack()->GetActiveDirector()->GetEvaluationTree();
	Tree->OnActivateNewCamera(Live, Blend->Transition.Get());
	PCM->UpdateCamera(0.2f);
	TestTrue(TEXT("One instance at both endpoints receives one event pair"),
		Both->Started.Num() == 1 && Both->Completed == Both->Started
		&& Both->StartRole == EComposableCameraTransitionRole::SourceAndTarget
		&& Both->EndRole == EComposableCameraTransitionRole::SourceAndTarget);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSTransitionEventTest, "ComposableCameraSystem.Events.TransitionLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSTransitionEventTest::RunTest(const FString&)
{
	UE::ComposableCameras::EventTests::FEventWorld Scope;
	UTEST_TRUE("Spawned player and camera manager", Scope.PC && Scope.PCM);
	AComposableCameraPlayerCameraManager* PCM = Scope.PCM.Get();
	const UComposableCameraEventTestReceiver* Events = Scope.Receiver.Get();
	UComposableCameraTypeAsset* Camera = NewObject<UComposableCameraTypeAsset>();
	Camera->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(Camera));
	Camera->NodePinOverrides.SetNum(1);
	Camera->ExecutionOrder = { 0 };
	Camera->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 });
	Camera->Build(false);
	UComposableCameraTransitionDataAsset* Blend = NewObject<UComposableCameraTransitionDataAsset>();
	Blend->Transition = NewObject<UComposableCameraLinearTransition>(Blend);
	Blend->Transition->SetTransitionTime(0.1f);
	const FComposableCameraActivateParams Params{};
	const FComposableCameraParameterBlock Inputs{};

	UTEST_NOT_NULL("Initial camera", PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs));
	PCM->UpdateCamera(0.2f);
	TestTrue(TEXT("First activation has no source to blend"), Events->Started.IsEmpty());
	PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs);
	TestTrue(TEXT("Start is deferred"), Events->Started.IsEmpty());
	PCM->UpdateCamera(0.2f);
	UTEST_EQUAL("One start", Events->Started.Num(), 1);
	UTEST_EQUAL("One completion", Events->Completed.Num(), 1);
	TestEqual(TEXT("Matching completion"), Events->Completed[0], Events->Started[0]);
	TestEqual(TEXT("Base context"), Events->LastContext, FName(TEXT("Gameplay")));

	PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs);
	PCM->ActivateNewCameraFromTypeAsset(Camera, nullptr, Params, Inputs);
	PCM->UpdateCamera(0.2f);
	UTEST_EQUAL("Cut does not start a blend", Events->Started.Num(), 2);
	UTEST_EQUAL("Cut interrupts pending blend", Events->Interrupted.Num(), 1);
	TestEqual(TEXT("Matching interruption"), Events->Interrupted[0], Events->Started[1]);
	TestTrue(TEXT("Reusing a transition asset gets a new id"), Events->Started[0] != Events->Started[1]);
	TestEqual(TEXT("Interrupted blend never completes"), Events->Completed.Num(), 1);

	// Pin the inter-context root. Replacing its target must clone it while preserving one event identity.
	FName Temporary;
	auto* OriginalTarget = PCM->ActivateNewCameraFromTypeAssetInTemporaryContext(Camera, Blend, Params, Inputs, TEXT("Modal"), Temporary);
	UTEST_NOT_NULL("Original push target", OriginalTarget);
	TStrongObjectPtr<UComposableCameraEventTestReceiver> PushTarget(NewObject<UComposableCameraEventTestReceiver>());
	UE::ComposableCameras::EventTests::BindEvents(OriginalTarget, PushTarget.Get());
	UTEST_FALSE("Temporary context created", Temporary.IsNone());
	UComposableCameraEvaluationTree* Tree = PCM->GetContextStack()->GetActiveDirector()->GetEvaluationTree();
	TSharedPtr<FComposableCameraEvaluationTreeNode> Original = Tree->GetRootNode();
	UTEST_TRUE("Push created a transition", Original && Original->IsInner());
	auto* Replacement = PCM->ActivateNewCameraFromTypeAsset(Camera, nullptr, Params, Inputs);
	UTEST_NOT_NULL("Replacement target", Replacement);
	TStrongObjectPtr<UComposableCameraEventTestReceiver> PopSource(NewObject<UComposableCameraEventTestReceiver>());
	UE::ComposableCameras::EventTests::BindEvents(Replacement, PopSource.Get());
	UTEST_TRUE("Editing the target split the root", Tree->GetRootNode() != Original);
	PCM->UpdateCamera(0.2f);
	UTEST_EQUAL("Push started once", Events->Started.Num(), 3);
	UTEST_EQUAL("Clone reported completion", Events->Completed.Num(), 2);
	TestEqual(TEXT("Push context"), Events->LastContext, Temporary);
	TestEqual(TEXT("Clone retained the transition id"), Events->Completed[1], Events->Started[2]);
	TestTrue(TEXT("The original target keeps the push events after retargeting"),
		PushTarget->Started.Num() == 1 && PushTarget->Started == PushTarget->Completed
		&& PushTarget->Started[0] == Events->Started[2] && PushTarget->EndRole == EComposableCameraTransitionRole::Target);
	TestTrue(TEXT("The replacement does not inherit events from a different instance"), PopSource->Started.IsEmpty());
	FComposableCameraPose Pose;
	Original->EvaluateInto(0.2f, Pose);
	Original.Reset();
	PCM->PopCameraContext(Temporary, Blend);
	PCM->UpdateCamera(0.2f);
	UTEST_EQUAL("Pop started once", Events->Started.Num(), 4);
	UTEST_EQUAL("Pop completed once despite both copies finishing", Events->Completed.Num(), 3);
	TestEqual(TEXT("Pop context"), Events->LastContext, FName(TEXT("Gameplay")));
	TestEqual(TEXT("Pop completion matches start"), Events->Completed[2], Events->Started[3]);
	TestTrue(TEXT("Pop notifies the replacement camera as source"),
		PopSource->Started.Num() == 1 && PopSource->Started == PopSource->Completed
		&& PopSource->Started[0] == Events->Started[3] && PopSource->EndRole == EComposableCameraTransitionRole::Source);
	TestEqual(TEXT("Releasing the second copy never notifies the original camera twice"), PushTarget->Completed.Num(), 1);
	TestEqual(TEXT("No spurious COW interruptions"), Events->Interrupted.Num(), 1);

	UComposableCameraInstance* Middle = PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs);
	UTEST_NOT_NULL("Middle camera", Middle);
	UTEST_NOT_NULL("New destination", PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs));
	Middle->Retire();
	PCM->UpdateCamera(0.01f);
	UTEST_EQUAL("Two nested blends started", Events->Started.Num(), 6);
	UTEST_EQUAL("Both lost active paths interrupted immediately", Events->Interrupted.Num(), 3);
	TestTrue(TEXT("Inner transition interrupted"), Events->Interrupted.Contains(Events->Started[4]));
	TestTrue(TEXT("Outer transition interrupted"), Events->Interrupted.Contains(Events->Started[5]));
	TestEqual(TEXT("No completion on source loss"), Events->Completed.Num(), 3);

	// Listener activations can relocate the queue while the initial batch is still being delivered.
	PCM->ActivateNewCameraFromTypeAsset(Camera, nullptr, Params, Inputs);
	PCM->UpdateCamera(0.2f);
	const int32 StartsBefore = Events->Started.Num();
	const int32 InterruptsBefore = Events->Interrupted.Num();
	constexpr int32 NumCuts = 80;
	Scope.Receiver->StartedCallback = [&]()
	{
		for (int32 Index = 0; Index < NumCuts; ++Index)
		{
			PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs);
			PCM->ActivateNewCameraFromTypeAsset(Camera, nullptr, Params, Inputs);
		}
		PCM->UpdateCamera(0.01f);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
	};
	PCM->ActivateNewCameraFromTypeAsset(Camera, Blend, Params, Inputs);
	PCM->UpdateCamera(0.2f);
	Scope.Receiver->StartedCallback = nullptr;
	UTEST_EQUAL("Reentrant starts deferred", Events->Started.Num(), StartsBefore + 1);
	TestEqual(TEXT("Original batch fully dispatched"), Events->Started.Last(), Events->Completed.Last());
	TestEqual(TEXT("Reentrant interruptions deferred"), Events->Interrupted.Num(), InterruptsBefore);
	PCM->UpdateCamera(0.01f);
	UTEST_EQUAL("All reentrant starts delivered once", Events->Started.Num(), StartsBefore + 1 + NumCuts);
	UTEST_EQUAL("All reentrant interruptions delivered once", Events->Interrupted.Num(), InterruptsBefore + NumCuts);
	for (int32 Index = 0; Index < NumCuts; ++Index)
	{
		TestEqual(TEXT("Start and interrupt IDs stay paired in FIFO order"),
			Events->Started[StartsBefore + 1 + Index], Events->Interrupted[InterruptsBefore + Index]);
	}
	return true;
}

#endif
