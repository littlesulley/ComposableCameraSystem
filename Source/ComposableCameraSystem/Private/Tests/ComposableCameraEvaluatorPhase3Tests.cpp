// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "CameraRig_Rail.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "CineCameraComponent.h"
#include "Components/SplineComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraImpulseResolutionNode.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraPivotDampingNode.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Utils/ComposableCameraProjectSettings.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Tests/ComposableCameraReviewLifecycleTestObjects.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraPathGuidedTransition.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	struct FPhase3TestWorldScope
	{
		UWorld* World = nullptr;

		FPhase3TestWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		~FPhase3TestWorldScope()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};

	int32 CountWorldActors(UWorld* World)
	{
		int32 Count = 0;
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (IsValid(*It))
			{
				++Count;
			}
		}
		return Count;
	}

	int32 CountCameraActors(UWorld* World)
	{
		int32 Count = 0;
		for (TActorIterator<AComposableCameraCameraBase> It(World); It; ++It)
		{
			if (IsValid(*It))
			{
				++Count;
			}
		}
		return Count;
	}

	UComposableCameraTypeAsset* MakeDampedFollowTypeAsset()
	{
		auto* Type = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		auto* Receive = NewObject<UComposableCameraReceivePivotActorNode>(Type);
		Receive->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;

		auto* Damp = NewObject<UComposableCameraPivotDampingNode>(Type);
		Damp->bMaintainCameraSpacePivotPosition = false;
		auto* FwdInterp = NewObject<UComposableCameraIIRInterpolator>(Damp);
		FwdInterp->Speed = 1.f;
		FwdInterp->bUseFixedStep = false;
		auto* BackInterp = NewObject<UComposableCameraIIRInterpolator>(Damp);
		BackInterp->Speed = 1.f;
		BackInterp->bUseFixedStep = false;
		Damp->ForwardInterpolator = FwdInterp;
		Damp->BackwardInterpolator = BackInterp;

		auto* Offset = NewObject<UComposableCameraCameraOffsetNode>(Type);
		Offset->CameraOffset = FVector::ZeroVector;

		Type->NodeTemplates = { Receive, Damp, Offset };
		Type->NodePinOverrides.SetNum(3);
		for (int32 Index = 0; Index < 3; ++Index)
		{
			auto& Entry = Type->FullExecChain.AddDefaulted_GetRef();
			Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
			Entry.CameraNodeIndex = Index;
			Type->ExecutionOrder.Add(Index);
		}
		for (int32 Index = 0; Index < 2; ++Index)
		{
			auto& Wire = Type->PinConnections.AddDefaulted_GetRef();
			Wire.SourceNodeIndex = Index;
			Wire.TargetNodeIndex = Index + 1;
			Wire.SourcePinName = Wire.TargetPinName = TEXT("PivotPosition");
		}
		auto& ActorParam = Type->ExposedParameters.AddDefaulted_GetRef();
		ActorParam.ParameterName = TEXT("Subject");
		ActorParam.PinType = EComposableCameraPinType::Actor;
		ActorParam.TargetNodeIndex = 0;
		ActorParam.TargetPinName = TEXT("PivotActor");
		ActorParam.bRequired = true;

		Type->Build(false);
		return Type;
	}

	FComposableCameraInstanceField FindInstanceField(UComposableCameraInstanceData& Values, FName Path)
	{
		TArray<FComposableCameraInstanceField> Fields;
		Values.GatherFields(Fields);
		const FComposableCameraInstanceField* Found = Fields.FindByPredicate(
			[Path](const FComposableCameraInstanceField& Item) { return Item.Path == Path; });
		return Found ? *Found : FComposableCameraInstanceField{};
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase3PatchZeroActorSpawnTest,
	"ComposableCameraSystem.Phase3.PatchManagerZeroActorSpawns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase3PatchZeroActorSpawnTest::RunTest(const FString&)
{
	FPhase3TestWorldScope Scope;
	if (!TestNotNull(TEXT("Game world exists"), Scope.World))
	{
		return false;
	}

	AActor* HostActor = Scope.World->SpawnActor<AActor>();
	if (!TestNotNull(TEXT("Host actor exists"), HostActor))
	{
		return false;
	}

	const int32 ActorsBefore = CountWorldActors(Scope.World);
	TestEqual(TEXT("No camera actors before patches"), CountCameraActors(Scope.World), 0);

	TStrongObjectPtr<UComposableCameraPatchManager> Manager(NewObject<UComposableCameraPatchManager>(HostActor));
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(NewObject<UComposableCameraPatchTypeAsset>());

	auto* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(PatchAsset.Get());
	OffsetNode->CameraOffset = FVector(0.f, 0.f, 50.f);
	auto* FovNode = NewObject<UComposableCameraFieldOfViewNode>(PatchAsset.Get());
	FovNode->FieldOfView = 60.f;
	PatchAsset->NodeTemplates = { OffsetNode, FovNode };
	PatchAsset->NodePinOverrides.SetNum(2);
	for (int32 i = 0; i < 2; ++i)
	{
		auto& Entry = PatchAsset->FullExecChain.AddDefaulted_GetRef();
		Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
		Entry.CameraNodeIndex = i;
		PatchAsset->ExecutionOrder.Add(i);
	}
	auto& ExposedFov = PatchAsset->ExposedParameters.AddDefaulted_GetRef();
	ExposedFov.ParameterName = TEXT("TargetFOV");
	ExposedFov.PinType = EComposableCameraPinType::Float;
	ExposedFov.TargetNodeIndex = 1;
	ExposedFov.TargetPinName = TEXT("FieldOfView");
	PatchAsset->Build(false);

	FComposableCameraPatchActivateParams Params;
	Params.bOverrideExpirationType = true;
	Params.ExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	Params.bOverrideEnterDuration = true;
	Params.EnterDuration = 0.f;
	Params.bOverrideExitDuration = true;
	Params.ExitDuration = 0.f;

	FComposableCameraParameterBlock InitialParams;
	InitialParams.SetFloat(TEXT("TargetFOV"), 60.f);
	TStrongObjectPtr<UComposableCameraPatchHandle> Handle(
		Manager->AddPatch(PatchAsset.Get(), Params, InitialParams));
	if (!TestTrue(TEXT("Patch handle created"), Handle.IsValid()))
	{
		return false;
	}

	TestEqual(TEXT("AddPatch spawns zero world actors"), CountWorldActors(Scope.World), ActorsBefore);
	TestEqual(TEXT("AddPatch spawns zero camera actors"), CountCameraActors(Scope.World), 0);

	// Verify GC retention of FComposableCameraEvaluator through UComposableCameraPatchInstance::AddReferencedObjects.
	CollectGarbage(RF_NoFlags);

	++GFrameCounter;
	const FComposableCameraPose BasePose;
	const FComposableCameraPose PatchedPose = Manager->Apply(0.016f, BasePose);
	TestTrue(TEXT("Non-Actor patch evaluator produces expected Z offset"),
		FMath::IsNearlyEqual(PatchedPose.Position.Z, 50.0, 1e-3));
	TestTrue(TEXT("Non-Actor patch evaluator produces expected FOV"),
		FMath::IsNearlyEqual(PatchedPose.GetEffectiveFieldOfView(), 60.0, 1e-3));

	FComposableCameraParameterBlock UpdatedParams;
	UpdatedParams.SetFloat(TEXT("TargetFOV"), 72.f);
	Manager->ApplyParameterBlockToActivePatch(Handle.Get(), UpdatedParams);

	++GFrameCounter;
	const FComposableCameraPose UpdatedPose = Manager->Apply(0.016f, BasePose);
	TestTrue(TEXT("Live parameter block update propagates to non-Actor patch evaluator"),
		FMath::IsNearlyEqual(UpdatedPose.GetEffectiveFieldOfView(), 72.0, 1e-3));
	TestEqual(TEXT("Patch evaluation spawns zero world actors"), CountWorldActors(Scope.World), ActorsBefore);

	Manager->ExpireAll(0.f);
	++GFrameCounter;
	(void)Manager->Apply(0.016f, BasePose);
	TestEqual(TEXT("Expired patch swept cleanly"), Manager->GetActivePatchCount(), 0);
	TestEqual(TEXT("Patch teardown leaves world actor count unchanged"), CountWorldActors(Scope.World), ActorsBefore);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase3SequencerZeroSpawnAndResetTest,
	"ComposableCameraSystem.Phase3.LevelSequenceZeroSpawnsAndInPlaceReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase3SequencerZeroSpawnAndResetTest::RunTest(const FString&)
{
	FPhase3TestWorldScope Scope;
	if (!TestNotNull(TEXT("Game world exists"), Scope.World))
	{
		return false;
	}

	auto* Subject = Scope.World->SpawnActor<AStaticMeshActor>();
	auto* LSActor = Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	if (!TestTrue(TEXT("Subject and LS actor exist"), Subject && LSActor))
	{
		return false;
	}
	Subject->GetRootComponent()->SetMobility(EComponentMobility::Movable);

	auto* Output = LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	if (!TestNotNull(TEXT("LS component exists"), Output))
	{
		return false;
	}
	Output->bCameraInstanceDriven = true;

	const int32 ActorsBefore = CountWorldActors(Scope.World);
	TestEqual(TEXT("Zero AComposableCameraCameraBase actors before evaluation"), CountCameraActors(Scope.World), 0);

	TStrongObjectPtr<UComposableCameraTypeAsset> Type(MakeDampedFollowTypeAsset());
	TStrongObjectPtr<UComposableCameraInstanceData> Values(NewObject<UComposableCameraInstanceData>());
	Values->InitializeFromType(Type.Get());
	FindInstanceField(*Values.Get(), TEXT("Parameters.Subject")).WriteObject(Subject);

	TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> PatchSection(
		NewObject<UMovieSceneComposableCameraPatchSection>());
	PatchSection->PatchAsset = NewObject<UComposableCameraPatchTypeAsset>(PatchSection.Get());
	auto* PatchFov = NewObject<UComposableCameraFieldOfViewNode>(PatchSection->PatchAsset);
	PatchFov->FieldOfView = 55.f;
	PatchSection->PatchAsset->NodeTemplates = { PatchFov };
	PatchSection->PatchAsset->Build(false);
	Output->SetSequencerPatchOverlay(PatchSection.Get(), FComposableCameraParameterBlock{}, 1.f);

	// Initial cold start at X = 0.
	Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/true);
	TestEqual(TEXT("Sequencer instance + patch overlay spawn zero actors"), CountWorldActors(Scope.World), ActorsBefore);
	TestEqual(TEXT("Zero camera actors in world"), CountCameraActors(Scope.World), 0);

	FComposableCameraEvaluator* InternalEval = Output->GetInternalEvaluator();
	if (!TestNotNull(TEXT("InternalEvaluator exists"), InternalEval))
	{
		return false;
	}

	// Continuous advance: damping must smooth motion between 0 and 200.
	Subject->SetActorLocation(FVector(200.f, 0.f, 0.f));
	Output->EvaluateCameraInstance(*Values.Get(), 0.05f, /*bReset=*/false);
	const double DampedX = Output->OutputCineCameraComponent->GetComponentLocation().X;
	TestTrue(TEXT("Continuous evaluation applies damping"), DampedX > 0.0 && DampedX < 200.0);

	// Snapshot Arena node evaluator pointers before repeated scrub seeks.
	TArray<FComposableCameraNodeEvaluator*> OriginalEvaluators;
	for (int32 i = 0; i < InternalEval->GetNumCameraNodeSlots(); ++i)
	{
		OriginalEvaluators.Add(InternalEval->GetCameraNodeEvaluator(i));
		TestNull(TEXT("Built-in C++ node slot creates zero DuplicateObject UObject clones"),
			InternalEval->CameraNodes[i].Get());
	}
	const uint64 GenBeforeScrub = InternalEval->GetResetGeneration();

	// 8 discontinuous scrub seeks: zero SpawnActor, zero DuplicateObject, exact cold-start snap each seek.
	for (int32 SeekIdx = 1; SeekIdx <= 8; ++SeekIdx)
	{
		const double TargetX = static_cast<double>(SeekIdx * 125);
		Subject->SetActorLocation(FVector(TargetX, 0.f, 0.f));
		Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/true);

		TestEqual(TEXT("Scrub seek spawns zero world actors"), CountWorldActors(Scope.World), ActorsBefore);
		TestTrue(TEXT("Scrub seek reuses same FComposableCameraEvaluator"), Output->GetInternalEvaluator() == InternalEval);
		TestEqual(TEXT("Scrub seek retains node slot count"), InternalEval->GetNumCameraNodeSlots(), OriginalEvaluators.Num());
		for (int32 NodeIdx = 0; NodeIdx < OriginalEvaluators.Num(); ++NodeIdx)
		{
			TestTrue(TEXT("Scrub seek reuses Arena FComposableCameraNodeEvaluator in place without reallocation"),
				InternalEval->GetCameraNodeEvaluator(NodeIdx) == OriginalEvaluators[NodeIdx]);
		}
		TestTrue(TEXT("Scrub seek cold-resets damping to exact Subject X"),
			FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, TargetX, 1e-2));
	}

	TestEqual(TEXT("ResetGeneration advanced once per scrub seek"),
		InternalEval->GetResetGeneration(), GenBeforeScrub + 8);

	Output->ReleaseCameraInstance();
	TestNull(TEXT("ReleaseCameraInstance clears InternalEvaluator"), Output->GetInternalEvaluator());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase3PathGuidedZeroSpawnTest,
	"ComposableCameraSystem.Phase3.PathGuidedTransitionZeroActorSpawns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase3PathGuidedZeroSpawnTest::RunTest(const FString&)
{
	FPhase3TestWorldScope Scope;
	if (!TestNotNull(TEXT("Game world exists"), Scope.World))
	{
		return false;
	}

	ACameraRig_Rail* Rail = Scope.World->SpawnActor<ACameraRig_Rail>();
	if (!TestTrue(TEXT("Rail actor and spline exist"), Rail && Rail->GetRailSplineComponent()))
	{
		return false;
	}

	USplineComponent* Spline = Rail->GetRailSplineComponent();
	Spline->ClearSplinePoints(false);
	Spline->AddSplinePoint(FVector(0.f, 0.f, 0.f), ESplineCoordinateSpace::World, false);
	Spline->AddSplinePoint(FVector(150.f, 200.f, 40.f), ESplineCoordinateSpace::World, false);
	Spline->AddSplinePoint(FVector(300.f, 0.f, 0.f), ESplineCoordinateSpace::World, false);
	Spline->UpdateSpline();

	const int32 ActorsBefore = CountWorldActors(Scope.World);

	FComposableCameraPose SourcePose;
	SourcePose.Position = FVector(-50.f, 0.f, 0.f);
	FComposableCameraPose TargetPose;
	TargetPose.Position = FVector(350.f, 0.f, 0.f);

	TStrongObjectPtr<UCurveFloat> LinearMoveCurve(NewObject<UCurveFloat>());
	LinearMoveCurve->FloatCurve.AddKey(0.f, 0.f);
	LinearMoveCurve->FloatCurve.AddKey(1.f, 1.f);

	for (const EComposableCameraPathGuidedTransitionType Mode : {
		EComposableCameraPathGuidedTransitionType::Inertialized,
		EComposableCameraPathGuidedTransitionType::Auto })
	{
		TStrongObjectPtr<UComposableCameraPathGuidedTransition> Guided(
			NewObject<UComposableCameraPathGuidedTransition>(Scope.World));
		Guided->Type = Mode;
		Guided->RailActor = Rail;
		Guided->SplineMoveCurve = LinearMoveCurve.Get();
		Guided->GuideRange = FVector2D(0.25, 0.75);
		Guided->DrivingTransition = NewObject<UComposableCameraLinearTransition>(Guided.Get());
		Guided->SetTransitionTime(1.0f);

		FComposableCameraTransitionInitParams InitParams;
		InitParams.CurrentSourcePose = SourcePose;
		InitParams.PreviousSourcePose = SourcePose;
		InitParams.DeltaTime = 0.1f;
		Guided->TransitionEnabled(InitParams);
		Guided->ResetTransitionState();

		bool bSawCurvedGuideY = false;
		for (int32 Step = 0; Step < 10; ++Step)
		{
			++GFrameCounter;
			const FComposableCameraPose Out = Guided->Evaluate(0.1f, SourcePose, TargetPose);
			TestFalse(TEXT("Guided pose has no NaNs"), Out.Position.ContainsNaN());
			TestEqual(TEXT("PathGuidedTransition spawns zero actors"), CountWorldActors(Scope.World), ActorsBefore);
			if (Out.Position.Y > 20.0)
			{
				bSawCurvedGuideY = true;
			}
		}

		TestTrue(TEXT("PathGuidedTransition bends camera trajectory along rail spline"), bSawCurvedGuideY);
		Guided->OnTransitionRetired();
		TestEqual(TEXT("Actor count unchanged after retirement"), CountWorldActors(Scope.World), ActorsBefore);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase3MixingZeroSpawnTest,
	"ComposableCameraSystem.Phase3.MixingCameraNodeZeroActorSpawns",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase3MixingZeroSpawnTest::RunTest(const FString&)
{
	FPhase3TestWorldScope Scope;
	if (!TestNotNull(TEXT("Game world exists"), Scope.World))
	{
		return false;
	}

	auto* PC = Scope.World->SpawnActor<AComposableCameraReviewLifecycleController>();
	auto* PCM = Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	if (!TestTrue(TEXT("Controller and PCM exist"), PC && PCM))
	{
		return false;
	}
	PC->PlayerCameraManager = PCM;
	PCM->bUseClientSideCameraUpdates = false;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT { if (PC) PC->PlayerCameraManager = nullptr; };

	const int32 ActorsBefore = CountWorldActors(Scope.World);

	auto MakeFixedCameraAsset = [](const FVector& Pos, float Fov) -> UComposableCameraTypeAsset*
	{
		auto* Asset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		auto* Offset = NewObject<UComposableCameraCameraOffsetNode>(Asset);
		Offset->CameraOffset = Pos;
		auto* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset);
		FovNode->FieldOfView = Fov;
		Asset->NodeTemplates = { Offset, FovNode };
		Asset->NodePinOverrides.SetNum(2);
		for (int32 i = 0; i < 2; ++i)
		{
			auto& Entry = Asset->FullExecChain.AddDefaulted_GetRef();
			Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
			Entry.CameraNodeIndex = i;
			Asset->ExecutionOrder.Add(i);
		}
		Asset->Build(false);
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> CamAssetA(MakeFixedCameraAsset(FVector(100.f, 0.f, 0.f), 60.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> CamAssetB(MakeFixedCameraAsset(FVector(300.f, 0.f, 0.f), 80.f));

	TStrongObjectPtr<UComposableCameraMixingCameraNode> MixNode(NewObject<UComposableCameraMixingCameraNode>(PCM));
	FComposableCameraMixingCameraNodeCameraDefinition DefA;
	DefA.CameraTypeAsset = CamAssetA.Get();
	DefA.ActivationParams.bPreserveCameraPose = false;
	FComposableCameraMixingCameraNodeCameraDefinition DefB;
	DefB.CameraTypeAsset = CamAssetB.Get();
	DefB.ActivationParams.bPreserveCameraPose = false;
	MixNode->Cameras = { DefA, DefB };

	FOnReceiveMixingCameraWeights WeightsDelegate;
	WeightsDelegate.BindDynamic(PC, &AComposableCameraReviewLifecycleController::ProvideWeights);
	MixNode->SetUpdateWeights(WeightsDelegate);

	FComposableCameraEvaluator HostEvaluator;
	HostEvaluator.CameraNodes.Add(MixNode.Get());
	HostEvaluator.Initialize(PCM, PCM);

	TestEqual(TEXT("MixingCameraNode initialization spawns zero world actors"),
		CountWorldActors(Scope.World), ActorsBefore);

	CollectGarbage(RF_NoFlags);

	++GFrameCounter;
	const FComposableCameraPose OutPose = HostEvaluator.TickEvaluator(0.016f);
	TestTrue(TEXT("MixingCameraNode blends X position from non-Actor child evaluators"),
		FMath::IsNearlyEqual(OutPose.Position.X, 200.0, 1e-2));
	TestTrue(TEXT("MixingCameraNode blends FOV from non-Actor child evaluators"),
		FMath::IsNearlyEqual(OutPose.GetEffectiveFieldOfView(), 70.0, 1e-2));
	TestEqual(TEXT("MixingCameraNode tick spawns zero world actors"),
		CountWorldActors(Scope.World), ActorsBefore);

	HostEvaluator.StopEvaluation();
	HostEvaluator.TeardownNodes();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPhase3GameplayUnifiedZeroSpawnTest,
	"ComposableCameraSystem.Phase3.GameplayMainCameraZeroActorSpawnsAndRetirement",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPhase3GameplayUnifiedZeroSpawnTest::RunTest(const FString&)
{
	TGuardValue<TArray<FName>> ContextGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Gameplay"), TEXT("Cutscene") });

	FPhase3TestWorldScope Scope;
	if (!TestNotNull(TEXT("Game world exists"), Scope.World))
	{
		return false;
	}

	auto* PC = Scope.World->SpawnActor<AComposableCameraReviewLifecycleController>();
	auto* PCM = Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	if (!TestTrue(TEXT("Controller and PCM exist"), PC && PCM))
	{
		return false;
	}
	if (!PC->HasActorBegunPlay()) PC->DispatchBeginPlay();
	if (!PCM->HasActorBegunPlay()) PCM->DispatchBeginPlay();
	PC->PlayerCameraManager = PCM;
	PCM->bUseClientSideCameraUpdates = false;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT { if (PC) PC->PlayerCameraManager = nullptr; };

	const int32 ActorsBefore = CountWorldActors(Scope.World);
	TestEqual(TEXT("Zero AComposableCameraCameraBase actors initially"), CountCameraActors(Scope.World), 0);

	auto MakeCameraType = [](const FVector& OffsetPos, float Fov, bool bWithImpulse) -> UComposableCameraTypeAsset*
	{
		auto* Asset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		auto* Offset = NewObject<UComposableCameraCameraOffsetNode>(Asset);
		Offset->CameraOffset = OffsetPos;
		auto* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset);
		FovNode->FieldOfView = Fov;
		Asset->NodeTemplates = { Offset, FovNode };
		if (bWithImpulse)
		{
			Asset->NodeTemplates.Add(NewObject<UComposableCameraImpulseResolutionNode>(Asset));
		}
		Asset->NodePinOverrides.SetNum(Asset->NodeTemplates.Num());
		for (int32 i = 0; i < Asset->NodeTemplates.Num(); ++i)
		{
			auto& Entry = Asset->FullExecChain.AddDefaulted_GetRef();
			Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
			Entry.CameraNodeIndex = i;
			Asset->ExecutionOrder.Add(i);
		}
		Asset->Build(false);
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> CamTypeA(MakeCameraType(FVector(100.f, 0.f, 50.f), 75.f, true));
	TStrongObjectPtr<UComposableCameraTypeAsset> CamTypeB(MakeCameraType(FVector(300.f, 0.f, 90.f), 60.f, false));
	TStrongObjectPtr<UComposableCameraTransitionDataAsset> TransAsset(NewObject<UComposableCameraTransitionDataAsset>());
	auto* LinearTrans = NewObject<UComposableCameraLinearTransition>(TransAsset.Get());
	LinearTrans->SetTransitionTime(0.1f);
	TransAsset->Transition = LinearTrans;

	UComposableCameraInstance* CamA = PCM->ActivateNewCameraFromTypeAsset(
		CamTypeA.Get(), nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("Gameplay"));
	if (!TestNotNull(TEXT("Gameplay CamA activated as UComposableCameraInstance"), CamA))
	{
		return false;
	}
	TestEqual(TEXT("Activating Gameplay CamA (with ImpulseResolutionNode) spawns zero world actors"),
		CountWorldActors(Scope.World), ActorsBefore);
	TestEqual(TEXT("Zero AComposableCameraCameraBase actors in UWorld"), CountCameraActors(Scope.World), 0);

	FComposableCameraNodeEvaluator* ImpulseEval = CamA->GetEvaluator().FindCameraNodeEvaluatorOfClass<FComposableCameraNodeEvaluator>(
		UComposableCameraImpulseResolutionNode::StaticClass());
	TestNotNull(TEXT("ImpulseResolutionNode initialized as native Arena evaluator on PCM without camera actor"), ImpulseEval);
	TestNull(TEXT("ImpulseResolutionNode spawns zero dynamic USphereComponent on PCM"),
		PCM->GetComponentByClass<UComposableCameraImpulseSphereComponent>());

	int32 CamARetiredCount = 0;
	PC->RetiredCallback = [&](UComposableCameraInstance* Retired)
	{
		if (Retired == CamA) ++CamARetiredCount;
	};
	CamA->OnCameraRetired.AddDynamic(PC, &AComposableCameraReviewLifecycleController::ObserveCameraRetired);

	// Blend to CamB on Gameplay context.
	UComposableCameraInstance* CamB = PCM->ActivateNewCameraFromTypeAsset(
		CamTypeB.Get(), TransAsset.Get(), FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("Gameplay"));
	if (!TestNotNull(TEXT("Gameplay CamB activated"), CamB))
	{
		return false;
	}
	TestEqual(TEXT("Blending Gameplay CamA -> CamB spawns zero world actors"), CountWorldActors(Scope.World), ActorsBefore);

	// Verify GC retention across live EvaluationTree + ContextStack + PCM.
	CollectGarbage(RF_NoFlags);
	TestTrue(TEXT("CamA and CamB survive GC while active in EvaluationTree"), IsValid(CamA) && IsValid(CamB));

	// Push Cutscene context on top, then pop it before collapsing Gameplay transition.
	UComposableCameraInstance* CutsceneCam = PCM->ActivateNewCameraFromTypeAsset(
		CamTypeB.Get(), nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TEXT("Cutscene"));
	TestNotNull(TEXT("Cutscene camera activated"), CutsceneCam);
	TestEqual(TEXT("Pushing Cutscene context spawns zero world actors"), CountWorldActors(Scope.World), ActorsBefore);
	PCM->PopCameraContext(TEXT("Cutscene"));
	TestFalse(TEXT("Popped Cutscene camera retires deterministically"), IsValid(CutsceneCam));

	// Step PCM evaluation past 0.1s transition so CamA collapses and retires.
	for (int32 Step = 0; Step < 4; ++Step)
	{
		++GFrameCounter;
		PCM->UpdateCamera(0.05f);
	}

	TestEqual(TEXT("CamA OnCameraRetired fired exactly once on transition collapse"), CamARetiredCount, 1);
	TestFalse(TEXT("Retired CamA is marked garbage (IsValid == false)"), IsValid(CamA));
	TestNull(TEXT("PCM remains free of ImpulseSphereComponent after CamA teardown"),
		PCM->GetComponentByClass<UComposableCameraImpulseSphereComponent>());
	TestTrue(TEXT("CamB remains active running camera"), PCM->GetRunningCamera() == CamB && IsValid(CamB));
	TestTrue(TEXT("PCM camera pose matches CamB evaluated offset"),
		FMath::IsNearlyEqual(PCM->GetCurrentCameraPose().Position.X, 300.0, 1e-2));
	TestEqual(TEXT("Entire Gameplay lifecycle spawned zero extra actors"), CountWorldActors(Scope.World), ActorsBefore);
	TestEqual(TEXT("Entire Gameplay lifecycle spawned zero AComposableCameraCameraBase actors"), CountCameraActors(Scope.World), 0);

	PC->RetiredCallback = nullptr;
	return true;
}

#endif
