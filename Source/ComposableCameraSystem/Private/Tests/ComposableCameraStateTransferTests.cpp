// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Components/SceneComponent.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Interpolator/ComposableCameraSpringDamperInterpolator.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraPivotDampingNode.h"
#include "Nodes/ComposableCameraPivotLookAheadNode.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::ComposableCameras::StateTransferTests
{
	static UComposableCameraTypeAsset* MakePivotCamera(FName DampKey, FName PredictionKey)
	{
		UComposableCameraTypeAsset* Asset = NewObject<UComposableCameraTypeAsset>();
		auto* Receive = NewObject<UComposableCameraReceivePivotActorNode>(Asset);
		auto* Damping = NewObject<UComposableCameraPivotDampingNode>(Asset);
		auto* Prediction = NewObject<UComposableCameraPivotLookAheadNode>(Asset);
		Damping->StateKey = DampKey;
		Damping->ForwardInterpolator = NewObject<UComposableCameraSpringDamperInterpolator>(Damping);
		Prediction->StateKey = PredictionKey;
		Prediction->VelocityDampingTime = 0.1f;
		Prediction->LookAheadTime = 0.2f;
		Asset->NodeTemplates = { Receive, Damping, Prediction };
		Asset->NodePinOverrides.SetNum(3);
		Asset->ExecutionOrder = { 0, 1, 2 };
		for (int32 Index = 0; Index < 2; ++Index)
		{
			auto& Wire = Asset->PinConnections.AddDefaulted_GetRef();
			Wire.SourceNodeIndex = Index;
			Wire.TargetNodeIndex = Index + 1;
			Wire.SourcePinName = Wire.TargetPinName = TEXT("PivotPosition");
		}
		auto& Subject = Asset->ExposedParameters.AddDefaulted_GetRef();
		Subject.ParameterName = TEXT("FollowSubject");
		Subject.TargetNodeIndex = 0;
		Subject.TargetPinName = TEXT("PivotActor");
		Subject.PinType = EComposableCameraPinType::Actor;
		Asset->Build(false);
		return Asset;
	}

	static AActor* SpawnPivot(UWorld* World)
	{
		AActor* Actor = World->SpawnActor<AActor>();
		if (Actor)
		{
			USceneComponent* Root = NewObject<USceneComponent>(Actor);
			Actor->SetRootComponent(Root);
			Root->RegisterComponent();
		}
		return Actor;
	}

	static FVector TickAndRead(UComposableCameraInstance& Camera, int32 NodeIndex)
	{
		Camera.GetEvaluator().InvalidateTickCache();
		(void)Camera.TickCamera(0.1f);
		return Camera.GetEvaluator().OwnedRuntimeDataBlock->ReadOutputPin<FVector>(NodeIndex, TEXT("PivotPosition"));
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraStateTransferTest,
	"ComposableCameraSystem.NodeEvaluator.PivotStateTransfer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraStateTransferTest::RunTest(const FString& Parameters)
{
	using namespace UE::ComposableCameras::StateTransferTests;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Game world", World);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	AActor* Actor = SpawnPivot(World);
	AActor* Other = SpawnPivot(World);
	UTEST_NOT_NULL("Subject", Actor);
	UTEST_NOT_NULL("Other subject", Other);
	Other->SetActorLocation(FVector(400, 0, 0));

	TStrongObjectPtr<UComposableCameraTypeAsset> SourceType(MakePivotCamera(TEXT("Follow"), TEXT("Predict")));
	TStrongObjectPtr<UComposableCameraTypeAsset> NewType(MakePivotCamera(TEXT("Follow"), TEXT("Predict")));
	TStrongObjectPtr<UComposableCameraDirector> Director(NewObject<UComposableCameraDirector>(World));
	FComposableCameraParameterBlock Inputs;
	Inputs.SetActor(TEXT("FollowSubject"), Actor);
	auto Activate = [&](UComposableCameraTypeAsset* Asset, bool bPreserve = true)
	{
		FComposableCameraActivateParams Options;
		Options.bPreserveCameraPose = bPreserve;
		return Director->ActivateNewCameraFromTypeAsset(nullptr, Asset, Inputs, nullptr, Options);
	};

	UComposableCameraInstance* First = Activate(SourceType.Get());
	UTEST_NOT_NULL("Source camera", First);
	// An uninterrupted instance provides the expected spring velocity and prediction history.
	FComposableCameraEvaluator Control;
	Control.BuildFromTypeAsset(SourceType.Get(), Inputs);
	for (double X : { 0.0, 100.0 })
	{
		Actor->SetActorLocation(FVector(X, 0, 0));
		(void)TickAndRead(*First, 2);
		Control.InvalidateTickCache();
		(void)Control.TickEvaluator(0.1f);
	}
	UComposableCameraInstance* Next = Activate(NewType.Get());
	UTEST_NOT_NULL("Destination camera", Next);
	Actor->SetActorLocation(FVector(130, 0, 0));
	Control.InvalidateTickCache();
	(void)Control.TickEvaluator(0.1f);
	const FVector ExpectedDamped = Control.OwnedRuntimeDataBlock->ReadOutputPin<FVector>(1, TEXT("PivotPosition"));
	const FVector ExpectedPrediction = Control.OwnedRuntimeDataBlock->ReadOutputPin<FVector>(2, TEXT("PivotPosition"));
	UTEST_TRUE("Control has lag and prediction", ExpectedDamped.X > 0 && ExpectedDamped.X < 130 && ExpectedPrediction.X > ExpectedDamped.X);
	const FVector Prediction = TickAndRead(*Next, 2);
	const FVector Damped = Next->GetEvaluator().OwnedRuntimeDataBlock->ReadOutputPin<FVector>(1, TEXT("PivotPosition"));
	TestTrue(TEXT("Cut preserves spring history"), Damped.Equals(ExpectedDamped));
	TestTrue(TEXT("First tick preserves prediction along a two-wire path"), Prediction.Equals(ExpectedPrediction));

	// A new camera in another director can take history without mutating its live source.
	TStrongObjectPtr<UComposableCameraDirector> OtherDirector(NewObject<UComposableCameraDirector>(World));
	UComposableCameraInstance* Cross = OtherDirector->ActivateNewCameraFromTypeAssetWithReferenceSource(
		nullptr, SourceType.Get(), Inputs, nullptr, FComposableCameraActivateParams{}, Director.Get());
	UTEST_NOT_NULL("Cross-context camera", Cross);
	Actor->SetActorLocation(FVector(170, 0, 0));
	const FVector CrossPrediction = TickAndRead(*Cross, 2);
	TestTrue(TEXT("Cross-context handoff copies independent histories"), CrossPrediction.Equals(TickAndRead(*Next, 2)));

	Inputs.SetActor(TEXT("FollowSubject"), Other);
	UComposableCameraInstance* Changed = Activate(SourceType.Get());
	UTEST_NOT_NULL("Retargeted camera", Changed);
	TestTrue(TEXT("Different subject discards spring and prediction"), TickAndRead(*Changed, 2).Equals(Other->GetActorLocation()));

	TStrongObjectPtr<UComposableCameraTypeAsset> Duplicate(MakePivotCamera(TEXT("Follow"), TEXT("Follow")));
	TStrongObjectPtr<UComposableCameraTypeAsset> Swapped(MakePivotCamera(TEXT("Predict"), TEXT("Follow")));
	TStrongObjectPtr<UComposableCameraTypeAsset> Disabled(MakePivotCamera(NAME_None, NAME_None));
	auto ExpectFresh = [&](UComposableCameraTypeAsset* Asset, bool bPreserve = true)
	{
		UComposableCameraInstance* Camera = Activate(Asset, bPreserve);
		Other->AddActorWorldOffset(FVector(100, 0, 0));
		return Camera && TickAndRead(*Camera, 2).Equals(Other->GetActorLocation());
	};
	TestTrue(TEXT("Duplicate destination keys fail closed"), ExpectFresh(Duplicate.Get()));
	TestTrue(TEXT("Duplicate source keys fail closed"), ExpectFresh(NewType.Get()));
	TestTrue(TEXT("Keys cannot cross evaluator types"), ExpectFresh(Swapped.Get()));
	TestTrue(TEXT("Default unnamed nodes stay cold"), ExpectFresh(Disabled.Get()));
	TestTrue(TEXT("Both ends must opt in"), ExpectFresh(SourceType.Get()));
	TestTrue(TEXT("Explicit discontinuity bypasses handoff"), ExpectFresh(NewType.Get(), false));
	SourceType->bDefaultPreserveCameraPose = false;
	TestTrue(TEXT("Asset discontinuity bypasses handoff"), ExpectFresh(SourceType.Get()));

	// Actor pins can change after activation but before the destination's first evaluation.
	// Both histories are already staged for Other. The actual first sample is from Actor.
	UComposableCameraInstance* LateRetarget = Activate(NewType.Get());
	UTEST_NOT_NULL("Camera with pending history", LateRetarget);
	Inputs.SetActor(TEXT("FollowSubject"), Actor);
	auto& DestinationData = *LateRetarget->GetEvaluator().OwnedRuntimeDataBlock;
	NewType->ApplyParameterInputs(DestinationData, Inputs, false, true);
	Actor->SetActorLocation(FVector(-800, 300, 100));
	const FVector Rebound = TickAndRead(*LateRetarget, 2);
	TestTrue(TEXT("Late retarget clears damping"), DestinationData.ReadOutputPin<FVector>(
		1, TEXT("PivotPosition")).Equals(Actor->GetActorLocation()));
	TestTrue(TEXT("Late retarget clears prediction"), Rebound.Equals(Actor->GetActorLocation()));
	return true;
}

#endif
