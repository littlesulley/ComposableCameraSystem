// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Math/ComposableCameraNoise.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraDirectionalKickNode.h"
#include "Nodes/ComposableCameraPerlinNoiseNode.h"
#include "Nodes/ComposableCameraWaveShakeNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Patches/ComposableCameraShakeSourceComponent.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

namespace
{
	struct FNoiseShakeTestWorldScope
	{
		UWorld* World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		FNoiseShakeTestWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		AComposableCameraPlayerCameraManager* SpawnInitializedPCM(const FVector& CameraLoc = FVector::ZeroVector, const FRotator& CameraRot = FRotator::ZeroRotator)
		{
			if (!World)
			{
				return nullptr;
			}
			if (!PCM)
			{
				PC = World->SpawnActor<APlayerController>();
				FActorSpawnParameters SpawnParams;
				PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>(CameraLoc, CameraRot, SpawnParams);
				if (PC && PCM)
				{
					PC->PlayerCameraManager = PCM;
					PCM->InitializeFor(PC);
					FMinimalViewInfo ViewInfo = PCM->GetCameraCacheView();
					ViewInfo.Location = CameraLoc;
					ViewInfo.Rotation = CameraRot;
					PCM->FillCameraCache(ViewInfo);
				}
			}
			return PCM;
		}

		~FNoiseShakeTestWorldScope()
		{
			if (PCM && PCM->GetGlobalPatchManager())
			{
				PCM->GetGlobalPatchManager()->DestroyAll();
			}
			if (PC)
			{
				PC->PlayerCameraManager = nullptr;
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};

	UComposableCameraPatchTypeAsset* BuildSingleKickPatchAsset(
		const FVector& KickTranslation,
		EComposableCameraKickExcitationMode Mode,
		EComposableCameraNoisePlaySpace PlaySpace = EComposableCameraNoisePlaySpace::CameraLocal)
	{
		UComposableCameraPatchTypeAsset* Asset = NewObject<UComposableCameraPatchTypeAsset>();
		Asset->DefaultEnterDuration = 0.0f;
		Asset->DefaultExitDuration = 0.2f;
		Asset->DefaultDuration = 1.0f;
		Asset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Duration);

		UComposableCameraDirectionalKickNode* Kick = NewObject<UComposableCameraDirectionalKickNode>(Asset);
		Kick->KickTranslation = KickTranslation;
		Kick->KickRotation = FRotator::ZeroRotator;
		Kick->KickFOV = 0.0f;
		Kick->ExcitationMode = Mode;
		Kick->SpringFrequency = 5.0f;
		Kick->SpringDampingRatio = 1.0f;
		Kick->PlaySpace = PlaySpace;

		Asset->NodeTemplates.Add(Kick);
		Asset->ExecutionOrder.Add(0);
		FComposableCameraExecEntry Step;
		Step.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step.CameraNodeIndex = 0;
		Asset->FullExecChain.Add(Step);
		Asset->Build(/*bLogBuildResult=*/false);
		return Asset;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraNoiseMathContinuityTest,
	"ComposableCameraSystem.NoiseAndShake.PerlinAndWaveMathContinuity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraNoiseMathContinuityTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraSystem::Noise;

	// 1. Deterministic Perlin reproducibility across identical seeds.
	FPerlinNoise1D DetA;
	FPerlinNoise1D DetB;
	FPerlinNoise1D DetOther;
	DetA.Initialize(4.0f, 3, 2.0f, 0.5f, 42u, /*bInDeterministic=*/true);
	DetB.Initialize(4.0f, 3, 2.0f, 0.5f, 42u, /*bInDeterministic=*/true);
	DetOther.Initialize(4.0f, 3, 2.0f, 0.5f, 999u, /*bInDeterministic=*/true);

	bool bAnyDifferenceWithOtherSeed = false;
	for (int32 Step = 0; Step < 30; ++Step)
	{
		const float SampleA = DetA.GenerateNormalized(0.016f);
		const float SampleB = DetB.GenerateNormalized(0.016f);
		const float SampleOther = DetOther.GenerateNormalized(0.016f);
		TestEqual(TEXT("Identical deterministic seeds match exactly"), SampleA, SampleB);
		TestTrue(TEXT("Perlin sample stays bounded within [-1, 1]"), SampleA >= -1.001f && SampleA <= 1.001f);
		if (!FMath::IsNearlyEqual(SampleA, SampleOther, 1e-3f))
		{
			bAnyDifferenceWithOtherSeed = true;
		}
	}
	TestTrue(TEXT("Different deterministic seeds produce distinct trajectories"), bAnyDifferenceWithOtherSeed);

	// 2. Phase continuity under sudden dynamic frequency jump (dt = 0 after UpdateParameters must not jump).
	const float BeforeFreqJump = DetA.GenerateNormalized(0.008f);
	DetA.UpdateParameters(25.0f, 3, 2.0f, 0.5f);
	const float ImmediatelyAtFreqJump = DetA.GenerateNormalized(0.0f);
	TestTrue(TEXT("Dynamic frequency change preserves exact interval phase without pop"),
		FMath::IsNearlyEqual(BeforeFreqJump, ImmediatelyAtFreqJump, 1e-5f));

	// 3. Wave oscillator waveforms and phase continuity.
	FWaveOscillator1D Wave;
	Wave.Initialize(EComposableCameraWaveInitialPhase::Zero, 0.0f, 7u, true);
	const float QuarterSine = Wave.AdvanceNormalized(0.25f, 1.0f, EComposableCameraNoiseWaveform::Sine);
	TestTrue(TEXT("Quarter-period sine hits +1"), FMath::IsNearlyEqual(QuarterSine, 1.0f, 1e-4f));
	const float SamePhaseAtNewFreq = Wave.AdvanceNormalized(0.0f, 9.0f, EComposableCameraNoiseWaveform::Sine);
	TestTrue(TEXT("Wave frequency change preserves phase"), FMath::IsNearlyEqual(SamePhaseAtNewFreq, 1.0f, 1e-4f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraArenaShakeNodesTest,
	"ComposableCameraSystem.NoiseAndShake.ArenaNodesZeroUObjectDuplication",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraArenaShakeNodesTest::RunTest(const FString& /*Parameters*/)
{
	FNoiseShakeTestWorldScope Scope;

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(NewObject<UComposableCameraPatchTypeAsset>());
	UComposableCameraPerlinNoiseNode* Perlin = NewObject<UComposableCameraPerlinNoiseNode>(Asset.Get());
	Perlin->bDeterministicSeed = true;
	Perlin->LocationZ.bEnabled = true;
	Perlin->LocationZ.Amplitude = 5.0f;
	Perlin->LocationZ.Frequency = 4.0f;

	UComposableCameraWaveShakeNode* Wave = NewObject<UComposableCameraWaveShakeNode>(Asset.Get());
	Wave->bDeterministicSeed = true;

	UComposableCameraDirectionalKickNode* Kick = NewObject<UComposableCameraDirectionalKickNode>(Asset.Get());
	Kick->KickTranslation = FVector(-20.0, 0.0, 0.0);
	Kick->KickRotation = FRotator::ZeroRotator;
	Kick->ExcitationMode = EComposableCameraKickExcitationMode::ImpulseWhip;
	Kick->SpringFrequency = 4.0f;
	Kick->SpringDampingRatio = 1.0f;

	Asset->NodeTemplates = { Perlin, Wave, Kick };
	for (int32 i = 0; i < 3; ++i)
	{
		Asset->ExecutionOrder.Add(i);
		FComposableCameraExecEntry Entry;
		Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
		Entry.CameraNodeIndex = i;
		Asset->FullExecChain.Add(Entry);
	}
	Asset->Build(false);

	FComposableCameraEvaluator Evaluator;
	Evaluator.BindContext(nullptr, Scope.World);
	Evaluator.BuildFromTypeAsset(Asset.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();

	TestEqual(TEXT("3 native Arena node slots built"), Evaluator.GetNumCameraNodeSlots(), 3);
	for (int32 i = 0; i < 3; ++i)
	{
		TestNull(TEXT("Native Arena shake node allocates zero runtime UObject clones"), Evaluator.CameraNodes[i].Get());
		TestNotNull(TEXT("Native Arena shake evaluator exists"), Evaluator.GetCameraNodeEvaluator(i));
	}

	// Verify ImpulseWhip peak calibration on standalone DirectionalKick evaluator.
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> KickOnlyAsset(
		BuildSingleKickPatchAsset(FVector(30.0, 0.0, 0.0), EComposableCameraKickExcitationMode::ImpulseWhip));
	FComposableCameraEvaluator KickEval;
	KickEval.BindContext(nullptr, Scope.World);
	KickEval.BuildFromTypeAsset(KickOnlyAsset.Get(), FComposableCameraParameterBlock{});
	KickEval.BeginPlayEvaluator();

	const FComposableCameraPose Frame0 = KickEval.TickWithInputPose(0.0f, FComposableCameraPose{});
	TestTrue(TEXT("ImpulseWhip starts with zero Frame-0 displacement pop"),
		Frame0.Position.IsNearlyZero(1e-3));

	double MaxReachedX = 0.0;
	for (int32 Step = 0; Step < 60; ++Step)
	{
		KickEval.InvalidateTickCache();
		const FComposableCameraPose P = KickEval.TickWithInputPose(0.004f, FComposableCameraPose{});
		MaxReachedX = FMath::Max(MaxReachedX, P.Position.X);
	}
	TestTrue(TEXT("ImpulseWhip reaches calibrated peak displacement (~30 cm)"),
		FMath::IsNearlyEqual(MaxReachedX, 30.0, 0.5));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPatchScaleContinuityTest,
	"ComposableCameraSystem.NoiseAndShake.PatchScaleBelowAndAboveUnity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPatchScaleContinuityTest::RunTest(const FString& /*Parameters*/)
{
	FNoiseShakeTestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}
	UComposableCameraPatchManager* Manager = PCM->GetGlobalPatchManager();
	if (!TestNotNull(TEXT("GlobalPatchManager exists"), Manager))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(10.0, 0.0, 0.0), EComposableCameraKickExcitationMode::InstantDisplacement));

	// Scale = 0.5f -> exact 5.0 cm offset (no 0.25x double scaling!).
	FComposableCameraPatchActivateParams HalfParams;
	HalfParams.Scale = 0.5f;
	(void)Manager->AddPatch(Asset.Get(), HalfParams, FComposableCameraParameterBlock{});
	const FComposableCameraPose HalfPose = Manager->Apply(0.0f, FComposableCameraPose{});
	TestTrue(TEXT("Scale = 0.5 attenuates linearly to 5.0 cm without double scaling"),
		FMath::IsNearlyEqual(HalfPose.Position.X, 5.0, 1e-3));
	Manager->DestroyAll();

	// Scale = 2.0f -> exact 20.0 cm offset via ExternalAmplitudeScale while envelope alpha stays <= 1.0!
	FComposableCameraPatchActivateParams DoubleParams;
	DoubleParams.Scale = 2.0f;
	UComposableCameraPatchHandle* DoubleHandle = Manager->AddPatch(Asset.Get(), DoubleParams, FComposableCameraParameterBlock{});
	const FComposableCameraPose DoublePose = Manager->Apply(0.0f, FComposableCameraPose{});
	TestTrue(TEXT("Scale = 2.0 boosts procedural shake amplitude to 20.0 cm"),
		FMath::IsNearlyEqual(DoublePose.Position.X, 20.0, 1e-3));
	TestEqual(TEXT("Envelope alpha remains normalized at 1.0"), DoubleHandle->GetAlpha(), 1.0f);
	Manager->DestroyAll();

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPatchSingleInstancePoliciesTest,
	"ComposableCameraSystem.NoiseAndShake.SingleInstancePolicies",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPatchSingleInstancePoliciesTest::RunTest(const FString& /*Parameters*/)
{
	FNoiseShakeTestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UComposableCameraPatchManager* Manager = PCM->GetGlobalPatchManager();

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(10.0, 0.0, 0.0), EComposableCameraKickExcitationMode::InstantDisplacement));
	Asset->DefaultDuration = 1.0f;

	// 1. IgnoreIfActive
	FComposableCameraPatchActivateParams Params;
	Params.bOverrideSingleInstancePolicy = true;
	Params.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::IgnoreIfActive;
	UComposableCameraPatchHandle* First = Manager->AddPatch(Asset.Get(), Params, FComposableCameraParameterBlock{});
	(void)Manager->Apply(0.0f, FComposableCameraPose{}); // EnterDuration == 0 transitions Entering -> Active
	(void)Manager->Apply(0.3f, FComposableCameraPose{}); // Accumulates 0.3s in Active phase
	Params.Scale = 3.0f;
	UComposableCameraPatchHandle* Ignored = Manager->AddPatch(Asset.Get(), Params, FComposableCameraParameterBlock{});
	TestEqual(TEXT("IgnoreIfActive keeps single active patch"), Manager->GetActivePatchCount(), 1);
	TestEqual(TEXT("IgnoreIfActive returns handle to existing instance"), Ignored->GetInstance(), First->GetInstance());
	TestEqual(TEXT("IgnoreIfActive preserves existing elapsed time"), First->GetElapsedTime(), 0.3f);

	// 2. RefreshAndMaxScale
	Params.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::RefreshAndMaxScale;
	Params.Scale = 2.5f;
	(void)Manager->AddPatch(Asset.Get(), Params, FComposableCameraParameterBlock{});
	TestEqual(TEXT("RefreshAndMaxScale keeps single active patch"), Manager->GetActivePatchCount(), 1);
	TestEqual(TEXT("RefreshAndMaxScale resets active timer"), First->GetElapsedTime(), 0.0f);
	TestEqual(TEXT("RefreshAndMaxScale upgrades Scale to 2.5"), First->GetInstance()->Scale, 2.5f);

	// 3. RestartExisting
	(void)Manager->Apply(0.4f, FComposableCameraPose{});
	TWeakPtr<FComposableCameraEvaluator> OriginalEval = First->GetInstance()->Evaluator;
	Params.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::RestartExisting;
	Params.Scale = 1.0f;
	(void)Manager->AddPatch(Asset.Get(), Params, FComposableCameraParameterBlock{});
	TestEqual(TEXT("RestartExisting keeps single active patch"), Manager->GetActivePatchCount(), 1);
	TestEqual(TEXT("RestartExisting reuses existing Evaluator without reallocating"), First->GetInstance()->Evaluator, OriginalEval.Pin());
	const FComposableCameraPose RestartedPose = Manager->Apply(0.0f, FComposableCameraPose{});
	TestTrue(TEXT("RestartExisting resets spring displacement back to initial 10 cm"),
		FMath::IsNearlyEqual(RestartedPose.Position.X, 10.0, 1e-3));

	Manager->DestroyAll();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraRequestPatchThisFrameTest,
	"ComposableCameraSystem.NoiseAndShake.RequestPatchThisFrame",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraRequestPatchThisFrameTest::RunTest(const FString& /*Parameters*/)
{
	FNoiseShakeTestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UComposableCameraPatchManager* Manager = PCM->GetGlobalPatchManager();

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(10.0, 0.0, 0.0), EComposableCameraKickExcitationMode::InstantDisplacement));
	Asset->DefaultEnterDuration = 0.1f;
	Asset->DefaultExitDuration = 0.2f;

	FComposableCameraPatchActivateParams Params;
	Params.Scale = 1.0f;

	// Frame 1 & 2: polled -> enters and reaches Active.
	Manager->RequestPatchThisFrame(Asset.Get(), Params, FComposableCameraParameterBlock{});
	TestEqual(TEXT("Single frame-polled patch spawned"), Manager->GetActivePatchCount(), 1);
	(void)Manager->Apply(0.05f, FComposableCameraPose{});

	Manager->RequestPatchThisFrame(Asset.Get(), Params, FComposableCameraParameterBlock{});
	TestEqual(TEXT("Second frame poll reuses same instance"), Manager->GetActivePatchCount(), 1);
	(void)Manager->Apply(0.06f, FComposableCameraPose{});

	// Frame 3: stop polling -> Apply transitions automatically to Exiting!
	const FComposableCameraPose MidExitPose = Manager->Apply(0.1f, FComposableCameraPose{});
	TestEqual(TEXT("Unpolled patch remains alive during ExitDuration fade-out"), Manager->GetActivePatchCount(), 1);
	TestTrue(TEXT("Unpolled patch fades mid-exit"), MidExitPose.Position.X > 0.0 && MidExitPose.Position.X < 10.0);

	// Frame 4: finish exit -> swept cleanly to 0 active patches!
	(void)Manager->Apply(0.15f, FComposableCameraPose{});
	TestEqual(TEXT("Unpolled patch expires and sweeps automatically after ExitDuration"), Manager->GetActivePatchCount(), 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMovingWorldPatchTest,
	"ComposableCameraSystem.NoiseAndShake.MovingWorldPatchListener",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMovingWorldPatchTest::RunTest(const FString&)
{
	FNoiseShakeTestWorldScope Scope;
	auto* PCM = Scope.SpawnInitializedPCM(FVector(300, 0, 0));
	UTEST_NOT_NULL("Camera manager", PCM);
	auto* Manager = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("Global patch manager", Manager);
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(20, 0, 0), EComposableCameraKickExcitationMode::InstantDisplacement));
	const int32 Started = UComposableCameraBlueprintLibrary::AddWorldCameraPatch(
		Scope.World, Asset.Get(), FVector::ZeroVector, 100.f, 500.f, 1.f, true, {}, {});
	UTEST_EQUAL("Trigger once at half strength", Started, 1);

	// Freeze the spring at its initial displacement. Only the input camera pose moves.
	const auto MeasureKick = [Manager](const FVector& Location)
	{
		FComposableCameraPose Pose;
		Pose.Position = Location;
		return Manager->Apply(0.f, Pose).Position - Location;
	};
	TestTrue(TEXT("Activation attenuation is applied once"), MeasureKick({300, 0, 0}).Equals({10, 0, 0}, 0.01));
	TestTrue(TEXT("At the outer radius the contribution is zero"), MeasureKick({500, 0, 0}).IsNearlyZero());
	TestTrue(TEXT("Running outside the radius silences the same patch"), MeasureKick({2000, 0, 0}).IsNearlyZero());
	TestTrue(TEXT("Returning before expiration restores full strength and the current radial direction"),
		MeasureKick({0, 50, 0}).Equals({0, 20, 0}, 0.01));
	TestTrue(TEXT("Repeated moves do not compound attenuation"), MeasureKick({300, 0, 0}).Equals({10, 0, 0}, 0.01));
	TestEqual(TEXT("An oversized inner radius cannot extend the outer cutoff"),
		UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation({}, {150, 0, 0}, 200.f, 100.f, 1.f), 0.f);

	FComposableCameraPose FarPose;
	FarPose.Position = FVector(2000, 0, 0);
	(void)Manager->Apply(1.1f, FarPose);
	(void)Manager->Apply(0.25f, FarPose);
	TestEqual(TEXT("Duration and exit still advance outside the radius"), Manager->GetActivePatchCount(), 0);
	TestTrue(TEXT("Returning after expiration cannot replay the shake"), MeasureKick({0, 50, 0}).IsNearlyZero());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraWorldPatchExpirationTest,
	"ComposableCameraSystem.NoiseAndShake.WorldPatchExpiration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraWorldPatchExpirationTest::RunTest(const FString&)
{
	using FLibrary = UComposableCameraBlueprintLibrary;
	using EPhase = EComposableCameraPatchPhase;
	FNoiseShakeTestWorldScope Scope;
	auto* First = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("First listener", First);
	auto* SecondPC = Scope.World->SpawnActor<APlayerController>();
	auto* Second = Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_NOT_NULL("Second controller", SecondPC);
	UTEST_NOT_NULL("Second listener", Second);
	SecondPC->PlayerCameraManager = Second;
	Second->InitializeFor(SecondPC);
	FMinimalViewInfo SecondView = Second->GetCameraCacheView();
	SecondView.Location = FVector(300, 0, 0);
	Second->FillCameraCache(SecondView);
	auto* FirstManager = First->GetGlobalPatchManager();
	auto* SecondManager = Second->GetGlobalPatchManager();
	UTEST_NOT_NULL("First global manager", FirstManager);
	UTEST_NOT_NULL("Second global manager", SecondManager);

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(20, 0, 0), EComposableCameraKickExcitationMode::InstantDisplacement));
	Asset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	FComposableCameraPatchActivateParams Params;
	const auto Emit = [&](TArray<UComposableCameraPatchHandle*>& Out, float OuterRadius)
	{
		return FLibrary::AddWorldCameraPatchAndGetHandles(Scope.World, Asset.Get(), FVector::ZeroVector,
			100.f, OuterRadius, 1.f, false, Params, {}, Out);
	};
	TArray<UComposableCameraPatchHandle*> Both;
	UTEST_EQUAL("Both nearby cameras receive the world patch", Emit(Both, 500.f), 2);
	UTEST_EQUAL("One handle per listener", Both.Num(), 2);
	UTEST_NOT_NULL("First returned handle", Both[0]);
	UTEST_NOT_NULL("Second returned handle", Both[1]);
	TestTrue(TEXT("Handles target distinct instances"), Both[0]->GetInstance() != Both[1]->GetInstance());

	TArray<UComposableCameraPatchHandle*> Nearby;
	UTEST_EQUAL("A second emission reaches only the closer player", Emit(Nearby, 200.f), 1);
	UTEST_EQUAL("Only accepted listeners get handles", Nearby.Num(), 1);
	UTEST_NOT_NULL("Nearby handle", Nearby[0]);
	Params.bOverrideSingleInstancePolicy = true;
	Params.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::IgnoreIfActive;
	TArray<UComposableCameraPatchHandle*> Ignored = Both;
	TestEqual(TEXT("Ignored listeners do not count"), Emit(Ignored, 500.f), 0);
	TestTrue(TEXT("Reusing an output array clears stale handles on rejection"), Ignored.IsEmpty());
	FLibrary::ExpireWorldCameraPatch(Ignored, 0.f);

	FComposableCameraPose Far;
	Far.Position = FVector(2000, 0, 0);
	(void)FirstManager->Apply(0.f, {});
	(void)SecondManager->Apply(0.f, Far);
	FLibrary::ExpireWorldCameraPatch(Both);
	for (auto* Handle : Both)
	{
		TestEqual(TEXT("Both listeners fade, even outside the radius"), Handle->GetPhase(), EPhase::Exiting);
	}
	TestEqual(TEXT("Separate emission of the same asset stays active"), Nearby[0]->GetPhase(), EPhase::Active);
	(void)FirstManager->Apply(0.1f, {});
	(void)SecondManager->Apply(0.1f, Far);
	FLibrary::ExpireWorldCameraPatch(Both);
	(void)FirstManager->Apply(0.11f, {});
	(void)SecondManager->Apply(0.11f, {});
	TestEqual(TEXT("Repeated expiry does not prolong the fade"), FirstManager->GetActivePatchCount(), 1);
	TestEqual(TEXT("Returning cannot revive the stopped world patch"), SecondManager->GetActivePatchCount(), 0);
	FLibrary::ExpireCameraPatch(Nearby[0], 0.f);
	TestEqual(TEXT("One handle also works with Expire Camera Patch"), Nearby[0]->GetPhase(), EPhase::Expired);
	(void)FirstManager->Apply(0.f, {});
	TestEqual(TEXT("The closer player's last patch is swept"), FirstManager->GetActivePatchCount(), 0);

	Params.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::RestartExisting;
	UTEST_EQUAL("One world patch for direct reuse", Emit(Nearby, 200.f), 1);
	UTEST_EQUAL("One handle for direct reuse", Nearby.Num(), 1);
	auto* Direct = FirstManager->AddPatch(Asset.Get(), Params, {});
	UTEST_NOT_NULL("Ordinary restart", Direct);
	TestTrue(TEXT("Ordinary restart reused the instance"), Direct->GetInstance() == Nearby[0]->GetInstance());
	Nearby.Add(nullptr);
	Nearby.Append(Both);
	FLibrary::ExpireWorldCameraPatch(Nearby, 0.f);
	TestTrue(TEXT("Old spatial handles cannot end a replacement ordinary patch"), Direct->IsActive());
	SecondPC->PlayerCameraManager = nullptr;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraWorldPatchReuseTest,
	"ComposableCameraSystem.NoiseAndShake.WorldPatchReuse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraWorldPatchReuseTest::RunTest(const FString&)
{
	using EPolicy = EComposableCameraPatchSingleInstancePolicy;
	FNoiseShakeTestWorldScope Scope;
	auto* PCM = Scope.SpawnInitializedPCM(FVector(300, 0, 0));
	UTEST_NOT_NULL("Camera manager", PCM);
	auto* Manager = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("Global patch manager", Manager);
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(
		BuildSingleKickPatchAsset(FVector(20, 0, 0), EComposableCameraKickExcitationMode::InstantDisplacement));
	FComposableCameraPatchActivateParams Params;
	Params.bOverrideSingleInstancePolicy = true;
	Params.Scale = 3.f;
	const auto Emit = [&](const FVector& Center)
	{
		return UComposableCameraBlueprintLibrary::AddWorldCameraPatch(
			Scope.World, Asset.Get(), Center, 100.f, 500.f, 1.f, true, Params, {});
	};
	FComposableCameraPose Pose;
	Pose.Position = FVector(300, 0, 0);
	for (EPolicy Policy : { EPolicy::RestartExisting, EPolicy::RefreshAndMaxScale })
	{
		Params.SingleInstancePolicy = Policy;
		TestEqual(TEXT("Initially out-of-range listeners are skipped"), Emit({3000, 0, 0}), 0);
		TestEqual(TEXT("No dormant instance for an out-of-range listener"), Manager->GetActivePatchCount(), 0);
		TestEqual(TEXT("Start the first world patch"), Emit(FVector::ZeroVector), 1);
		Params.SingleInstancePolicy = EPolicy::IgnoreIfActive;
		TestEqual(TEXT("Ignored spatial trigger leaves the existing center alone"), Emit({300, -50, 0}), 0);
		TestTrue(TEXT("Half attenuation of scale three preserves a 1.5x kick"),
			Manager->Apply(0.f, Pose).Position.Equals({330, 0, 0}, 0.01));
		Params.SingleInstancePolicy = Policy;
		TestEqual(TEXT("Accepted trigger replaces the spatial origin"), Emit({300, -50, 0}), 1);
		TestTrue(TEXT("New center controls both falloff and direction"),
			Manager->Apply(0.f, Pose).Position.Equals({300, 60, 0}, 0.01));
		const auto* Direct = Manager->AddPatch(Asset.Get(), Params, {});
		UTEST_NOT_NULL("Reuse as an ordinary global patch", Direct);
		Pose.Position = FVector(2000, 0, 0);
		TestTrue(TEXT("Ordinary patch inherits neither spatial cutoff nor orientation"),
			Manager->Apply(0.f, Pose).Position.Equals({2060, 0, 0}, 0.01));
		TestEqual(TEXT("Single-instance policy still uses one instance"), Manager->GetActivePatchCount(), 1);
		Manager->DestroyAll();
		Pose.Position = FVector(300, 0, 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraSpatialWorldPatchTest,
	"ComposableCameraSystem.NoiseAndShake.SpatialWorldPatchAndSourceComponent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraSpatialWorldPatchTest::RunTest(const FString& /*Parameters*/)
{
	// 1. Attenuation curve math
	TestEqual(TEXT("Inside InnerRadius = 1.0"),
		UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(FVector::ZeroVector, FVector(50, 0, 0), 100.f, 500.f, 2.f),
		1.0f);
	TestEqual(TEXT("Midpoint quadratic Falloff = 0.25"),
		UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(FVector::ZeroVector, FVector(300, 0, 0), 100.f, 500.f, 2.f),
		0.25f);
	TestEqual(TEXT("Outside OuterRadius = 0.0"),
		UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(FVector::ZeroVector, FVector(600, 0, 0), 100.f, 500.f, 2.f),
		0.0f);

	// 2. Spatial ShakeSourceComponent with bOrientTowardsEpicenter
	// Place camera at (0, 300, 0) looking along +X (Yaw = 0), and explosion epicenter at (0, 0, 0).
	// Epicenter -> Camera direction is +Y! A forward (+X) kick in UserPlaySpace should push camera along +Y!
	FNoiseShakeTestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM(FVector(0.0, 300.0, 0.0), FRotator::ZeroRotator);
	UComposableCameraPatchManager* GlobalMgr = PCM->GetGlobalPatchManager();

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> BlastAsset(
		BuildSingleKickPatchAsset(FVector(20.0, 0.0, 0.0), EComposableCameraKickExcitationMode::InstantDisplacement));

	AActor* SourceActor = Scope.World->SpawnActor<AActor>();
	UComposableCameraShakeSourceComponent* ShakeComp = NewObject<UComposableCameraShakeSourceComponent>(SourceActor);
	ShakeComp->RegisterComponentWithWorld(Scope.World);
	ShakeComp->SetWorldLocation(FVector(0.0, 0.0, 0.0));
	ShakeComp->ShakeConfig.PatchAsset = BlastAsset.Get();
	ShakeComp->InnerRadius = 100.0f;
	ShakeComp->OuterRadius = 500.0f;
	ShakeComp->Falloff = 1.0f; // At Dist=300 between [100, 500], linear attenuation = 0.5 -> expected offset = 20 * 0.5 = +10 cm along +Y!
	ShakeComp->bOrientTowardsEpicenter = true;

	const int32 HitPlayers = ShakeComp->StartCameraShake(1.0f);
	TestEqual(TEXT("In-range local player receives spatial shake"), HitPlayers, 1);
	TestEqual(TEXT("GlobalPatchManager holds spatial shake"), GlobalMgr->GetActivePatchCount(), 1);

	FComposableCameraPose BasePose;
	BasePose.Position = FVector(0.0, 300.0, 0.0);
	BasePose.Rotation = FRotator::ZeroRotator; // Looking along +X, perpendicular to blast wave (+Y)!
	const FComposableCameraPose ShakenPose = GlobalMgr->Apply(0.0f, BasePose);
	TestTrue(TEXT("bOrientTowardsEpicenter pushes camera away from epicenter (+Y = 310) regardless of +X look direction"),
		FMath::IsNearlyEqual(ShakenPose.Position.Y, 310.0, 1e-2) && FMath::IsNearlyEqual(ShakenPose.Position.X, 0.0, 1e-2));

	// Out-of-range emission skips completely
	ShakeComp->SetWorldLocation(FVector(0.0, -5000.0, 0.0));
	TestEqual(TEXT("Out-of-range spatial shake affects 0 players"), ShakeComp->StartCameraShake(1.0f), 0);

	// Immediate stop sweeps active shake
	ShakeComp->StopAllCameraShakes(/*bImmediate=*/true);
	(void)GlobalMgr->Apply(0.0f, BasePose);
	TestEqual(TEXT("StopAllCameraShakes(true) immediately retires active spatial shake"), GlobalMgr->GetActivePatchCount(), 0);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
