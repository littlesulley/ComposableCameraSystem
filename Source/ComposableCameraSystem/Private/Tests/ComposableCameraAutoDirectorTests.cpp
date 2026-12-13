// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraAutoDirectorComponent.h"
#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"

#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/DataValidation.h"
#include "NativeGameplayTags.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "UObject/GCObject.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/ComposableCameraProjectSettings.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

namespace ComposableCameraAutoDirectorTestsPrivate
{
	UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_Camera_AutoDir_Test_Sprint, "Camera.AutoDirector.Test.Sprint");
	UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_Camera_AutoDir_Test_Aim, "Camera.AutoDirector.Test.Aim");
	UE_DEFINE_GAMEPLAY_TAG_STATIC(TAG_Camera_AutoDir_Test_LockOn, "Camera.AutoDirector.Test.LockOn");

	struct FAutoDirectorTestScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;
		TObjectPtr<AComposableCameraTaggedTestPawn> Pawn = nullptr;
		TObjectPtr<UComposableCameraAutoDirectorComponent> AutoDirector = nullptr;

		FAutoDirectorTestScope()
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("UI")) };

			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();

			PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
			if (PCM && PCM->GetContextStack())
			{
				const_cast<UComposableCameraContextStack*>(PCM->GetContextStack())->EnsureContext(PCM, FName(TEXT("Gameplay")));
			}

			Pawn = World->SpawnActor<AComposableCameraTaggedTestPawn>();
			if (Pawn)
			{
				AutoDirector = NewObject<UComposableCameraAutoDirectorComponent>(Pawn, TEXT("TestAutoDirectorComp"));
				AutoDirector->RegisterComponent();
				AutoDirector->SetAutoEvaluateEnabled(false);
				AutoDirector->SetExplicitCameraManager(PCM);
			}
		}

		virtual ~FAutoDirectorTestScope() override
		{
			if (AutoDirector && AutoDirector->IsRegistered())
			{
				AutoDirector->UnregisterComponent();
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}

			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			Settings->ContextNames = OriginalContextNames;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(World);
			Collector.AddReferencedObject(PCM);
			Collector.AddReferencedObject(Pawn);
			Collector.AddReferencedObject(AutoDirector);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FAutoDirectorTestScope");
		}
	};

	static UComposableCameraTypeAsset* MakePivotAndFovCameraType(
		const TCHAR* Name,
		float FovDegrees,
		const FVector& LocalOffset,
		bool bExposePivotActor = true)
	{
		UComposableCameraTypeAsset* Asset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), Name);

		UComposableCameraReceivePivotActorNode* PivotNode = NewObject<UComposableCameraReceivePivotActorNode>(Asset);
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Asset);
		OffsetNode->CameraOffset = LocalOffset;
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset);
		FovNode->FieldOfView = FovDegrees;

		Asset->NodeTemplates = { PivotNode, OffsetNode, FovNode };
		Asset->NodePinOverrides.SetNum(3);
		{
			FComposableCameraPinOverride FovOverride;
			FovOverride.PinName = TEXT("FieldOfView");
			FovOverride.bHasDefaultOverride = true;
			FovOverride.DefaultValueOverride = FString::SanitizeFloat(FovDegrees);
			Asset->NodePinOverrides[2].Overrides.Add(FovOverride);
		}

		FComposableCameraPinConnection PivotToOffset;
		PivotToOffset.SourceNodeIndex = 0;
		PivotToOffset.SourcePinName = TEXT("PivotPosition");
		PivotToOffset.TargetNodeIndex = 1;
		PivotToOffset.TargetPinName = TEXT("PivotPosition");
		Asset->PinConnections.Add(PivotToOffset);

		Asset->ExecutionOrder = { 0, 1, 2 };
		for (int32 i = 0; i < 3; ++i)
		{
			Asset->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, i });
		}

		if (bExposePivotActor)
		{
			FComposableCameraExposedParameter ExposedPivot;
			ExposedPivot.ParameterName = TEXT("PivotActor");
			ExposedPivot.PinType = EComposableCameraPinType::Actor;
			ExposedPivot.TargetNodeIndex = 0;
			ExposedPivot.TargetPinName = TEXT("PivotActor");
			Asset->ExposedParameters.Add(ExposedPivot);
		}

		Asset->Build(false);
		return Asset;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraAutoDirectorPriorityAndPivotBindTest,
	"ComposableCameraSystem.AutoDirector.PriorityTagsSpeedAndSubjectAutoBind",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraAutoDirectorPriorityAndPivotBindTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraAutoDirectorTestsPrivate;
	FAutoDirectorTestScope Scope;
	if (!TestNotNull(TEXT("PCM spawned"), Scope.PCM.Get())
		|| !TestNotNull(TEXT("Pawn spawned"), Scope.Pawn.Get())
		|| !TestNotNull(TEXT("AutoDirector created"), Scope.AutoDirector.Get()))
	{
		return false;
	}

	Scope.Pawn->SetActorLocation(FVector(320.0, -140.0, 90.0));

	TStrongObjectPtr<UComposableCameraTypeAsset> ExploreCam(
		MakePivotAndFovCameraType(TEXT("DA_AutoDir_Explore"), 80.0f, FVector(-250.0, 0.0, 50.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> SprintCam(
		MakePivotAndFovCameraType(TEXT("DA_AutoDir_Sprint"), 95.0f, FVector(-300.0, 0.0, 40.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> AimCam(
		MakePivotAndFovCameraType(TEXT("DA_AutoDir_Aim"), 55.0f, FVector(-110.0, 45.0, 30.0)));

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> DirectorAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_HeroAutoDirector")));

	// Rule 0: Fallback Explore (Priority -100, empty TagQuery)
	{
		FComposableCameraAutoDirectorRule& R = DirectorAsset->Rules.AddDefaulted_GetRef();
		R.RuleName = TEXT("Explore");
		R.Priority = -100;
		R.CameraType = ExploreCam.Get();
	}
	// Rule 1: Sprint (Priority 10, SprintTag + horizontal speed >= 500 cm/s)
	{
		FComposableCameraAutoDirectorRule& R = DirectorAsset->Rules.AddDefaulted_GetRef();
		R.RuleName = TEXT("Sprint");
		R.Priority = 10;
		R.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_Sprint));
		UComposableCameraAutoDirectorSpeedCondition* SpeedCond = NewObject<UComposableCameraAutoDirectorSpeedCondition>(DirectorAsset.Get());
		SpeedCond->bHorizontalOnly = true;
		SpeedCond->MinSpeed = 500.0f;
		R.Condition = SpeedCond;
		R.CameraType = SprintCam.Get();
	}
	// Rule 2: Aim (Priority 20, AimTag)
	{
		FComposableCameraAutoDirectorRule& R = DirectorAsset->Rules.AddDefaulted_GetRef();
		R.RuleName = TEXT("Aim");
		R.Priority = 20;
		R.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_Aim));
		R.CameraType = AimCam.Get();
	}

	Scope.AutoDirector->SetAutoDirectorAsset(DirectorAsset.Get(), /*bEvaluateImmediately=*/true);
	TestEqual(TEXT("Initial fallback rule is Explore"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));
	TestNotNull(TEXT("Running camera is ExploreCam"), Scope.PCM->GetRunningCamera());
	if (Scope.PCM->GetRunningCamera())
	{
		TestEqual(TEXT("Running camera TypeAsset matches ExploreCam"),
			Scope.PCM->GetRunningCamera()->GetSourceTypeAsset(), ExploreCam.Get());

		// Verify SubjectActor (Pawn at 320, -140, 90) was auto-bound into PivotActor!
		++GFrameCounter;
		const FComposableCameraPose EvaluatedPose = Scope.PCM->GetRunningCamera()->TickCamera(0.016f);
		TestTrue(TEXT("Auto-bound PivotActor places camera at Pawn + ExploreOffset (70, -140, 140)"),
			EvaluatedPose.Position.Equals(FVector(70.0, -140.0, 140.0), 1e-2));
		TestTrue(TEXT("Explore FOV is 80 deg"),
			FMath::IsNearlyEqual(EvaluatedPose.GetEffectiveFieldOfView(), 80.0, 1e-2));
	}

	// Add SprintTag via IGameplayTagAssetInterface on Pawn, but velocity is still 200 (< 500) -> stays Explore!
	Scope.Pawn->OwnedTags.AddTag(TAG_Camera_AutoDir_Test_Sprint);
	Scope.Pawn->TestVelocity = FVector(200.0, 0.0, 0.0);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestEqual(TEXT("Sprint blocked while horizontal speed < 500"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));

	// Increase horizontal speed to 620 -> Sprint activates!
	Scope.Pawn->TestVelocity = FVector(620.0, 0.0, 0.0);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestEqual(TEXT("Sprint activates once tag + speed both match"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Sprint")));
	TestEqual(TEXT("Running camera switched to SprintCam"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr, SprintCam.Get());

	// Add AimTag via component LooseTags while Pawn still owns SprintTag -> verify IGameplayTagAssetInterface
	// overwrite does NOT wipe LooseTags and higher-priority Aim (P20 > P10) preempts Sprint!
	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_Aim);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestEqual(TEXT("Aim (P20) preempts Sprint (P10) while combining Pawn + LooseTags"),
		Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Aim")));
	TestTrue(TEXT("Aggregated tags contain both Pawn SprintTag and Loose AimTag"),
		Scope.AutoDirector->GetLastAggregatedTags().HasTagExact(TAG_Camera_AutoDir_Test_Sprint)
		&& Scope.AutoDirector->GetLastAggregatedTags().HasTagExact(TAG_Camera_AutoDir_Test_Aim));

	// Remove AimTag and drop speed -> falls back to Explore
	Scope.AutoDirector->RemoveCameraStateTag(TAG_Camera_AutoDir_Test_Aim);
	Scope.Pawn->TestVelocity = FVector::ZeroVector;
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestEqual(TEXT("Falls back to Explore when Sprint speed drops and Aim clears"),
		Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraAutoDirectorHysteresisTest,
	"ComposableCameraSystem.AutoDirector.ActivationDelayAndMinActiveDurationHysteresis",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraAutoDirectorHysteresisTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraAutoDirectorTestsPrivate;
	FAutoDirectorTestScope Scope;

	TStrongObjectPtr<UComposableCameraTypeAsset> ExploreCam(
		MakePivotAndFovCameraType(TEXT("DA_Hyst_Explore"), 80.0f, FVector(-200.0, 0.0, 0.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> SprintCam(
		MakePivotAndFovCameraType(TEXT("DA_Hyst_Sprint"), 95.0f, FVector(-260.0, 0.0, 0.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> LockOnCam(
		MakePivotAndFovCameraType(TEXT("DA_Hyst_LockOn"), 65.0f, FVector(-180.0, 0.0, 25.0)));

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> DirectorAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_HystDirector")));

	{
		FComposableCameraAutoDirectorRule& Explore = DirectorAsset->Rules.AddDefaulted_GetRef();
		Explore.RuleName = TEXT("Explore");
		Explore.Priority = -100;
		Explore.CameraType = ExploreCam.Get();
	}
	{
		FComposableCameraAutoDirectorRule& Sprint = DirectorAsset->Rules.AddDefaulted_GetRef();
		Sprint.RuleName = TEXT("Sprint");
		Sprint.Priority = 10;
		Sprint.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_Sprint));
		Sprint.CameraType = SprintCam.Get();
		Sprint.ActivationDelay = 0.15f;
		Sprint.MinActiveDuration = 0.40f;
	}
	{
		FComposableCameraAutoDirectorRule& LockOn = DirectorAsset->Rules.AddDefaulted_GetRef();
		LockOn.RuleName = TEXT("LockOn");
		LockOn.Priority = 50;
		LockOn.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_LockOn));
		LockOn.CameraType = LockOnCam.Get();
		LockOn.bIgnoreMinDurationPreemption = true;
	}

	Scope.AutoDirector->SetAutoDirectorAsset(DirectorAsset.Get(), true);
	TestEqual(TEXT("Starts in Explore"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));

	// 1-frame 0.08s SprintTag glitch (< 0.15s ActivationDelay) followed by removal must NOT trigger Sprint!
	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_Sprint);
	Scope.AutoDirector->EvaluateDirector(0.08f);
	TestEqual(TEXT("0.08s < 0.15s ActivationDelay holds Explore"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));

	Scope.AutoDirector->RemoveCameraStateTag(TAG_Camera_AutoDir_Test_Sprint);
	Scope.AutoDirector->EvaluateDirector(0.05f);
	TestEqual(TEXT("Glitch cleared without ever activating Sprint"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));

	// Re-apply SprintTag continuously: 0.08s (still pending) + 0.08s (= 0.16s >= 0.15s -> activates!)
	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_Sprint);
	Scope.AutoDirector->EvaluateDirector(0.08f);
	TestEqual(TEXT("Reset debounce requires full 0.15s again"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Explore")));
	Scope.AutoDirector->EvaluateDirector(0.08f);
	TestEqual(TEXT("Continuous 0.16s >= 0.15s latches Sprint"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Sprint")));

	// Drop SprintTag after only 0.10s active (< 0.40s MinActiveDuration) -> Sprint remains latched!
	Scope.AutoDirector->RemoveCameraStateTag(TAG_Camera_AutoDir_Test_Sprint);
	Scope.AutoDirector->EvaluateDirector(0.10f);
	TestEqual(TEXT("MinActiveDuration (0.10s < 0.40s) holds Sprint"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Sprint")));

	// Advance another 0.10s (total 0.20s < 0.40s), then trigger emergency LockOn (bIgnoreMinDurationPreemption = true)
	Scope.AutoDirector->EvaluateDirector(0.10f);
	TestEqual(TEXT("MinActiveDuration (0.20s < 0.40s) still holds Sprint"), Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Sprint")));

	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_LockOn);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestEqual(TEXT("bIgnoreMinDurationPreemption bypasses MinActiveDuration immediately"),
		Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("LockOn")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraAutoDirectorCutsceneProtectionTest,
	"ComposableCameraSystem.AutoDirector.RespectsModalCutsceneContext",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraAutoDirectorCutsceneProtectionTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraAutoDirectorTestsPrivate;
	FAutoDirectorTestScope Scope;

	TStrongObjectPtr<UComposableCameraTypeAsset> ExploreCam(
		MakePivotAndFovCameraType(TEXT("DA_Modal_Explore"), 80.0f, FVector(-200.0, 0.0, 0.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> AimCam(
		MakePivotAndFovCameraType(TEXT("DA_Modal_Aim"), 55.0f, FVector(-100.0, 0.0, 0.0)));
	TStrongObjectPtr<UComposableCameraTypeAsset> CutsceneCam(
		MakePivotAndFovCameraType(TEXT("DA_Modal_Cutscene"), 35.0f, FVector(-400.0, 0.0, 120.0), /*bExposePivotActor=*/false));

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> DirectorAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_ModalDirector")));
	DirectorAsset->ContextPolicy = EComposableCameraAutoDirectorContextPolicy::BaseContext;

	{
		FComposableCameraAutoDirectorRule& Explore = DirectorAsset->Rules.AddDefaulted_GetRef();
		Explore.RuleName = TEXT("Explore");
		Explore.Priority = -100;
		Explore.CameraType = ExploreCam.Get();
	}
	{
		FComposableCameraAutoDirectorRule& Aim = DirectorAsset->Rules.AddDefaulted_GetRef();
		Aim.RuleName = TEXT("Aim");
		Aim.Priority = 20;
		Aim.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_Aim));
		Aim.CameraType = AimCam.Get();
	}

	Scope.AutoDirector->SetAutoDirectorAsset(DirectorAsset.Get(), true);
	TestEqual(TEXT("Base context active before cutscene"), Scope.PCM->GetActiveContextName(), FName(TEXT("Gameplay")));

	// Push an external modal Cutscene temporary context on top of Gameplay!
	FName CutsceneContextName = NAME_None;
	Scope.PCM->ActivateNewCameraFromTypeAssetInTemporaryContext(
		CutsceneCam.Get(),
		/*TransitionOverride=*/nullptr,
		FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{},
		FName(TEXT("Cutscene")),
		CutsceneContextName);

	if (!TestFalse(TEXT("Cutscene temporary context pushed"), CutsceneContextName.IsNone()))
	{
		return false;
	}
	TestEqual(TEXT("Cutscene is active top context"), Scope.PCM->GetActiveContextName(), CutsceneContextName);

	// Switch Auto-Director rule from Explore -> Aim WHILE Cutscene is playing on top!
	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_Aim);
	Scope.AutoDirector->EvaluateDirector(0.016f);

	TestEqual(TEXT("Auto-Director recorded new winning rule Aim"),
		Scope.AutoDirector->GetActiveRuleName(), FName(TEXT("Aim")));
	TestEqual(TEXT("Cutscene remains active top context (NEVER hijacked by EnsureContext)"),
		Scope.PCM->GetActiveContextName(), CutsceneContextName);
	TestEqual(TEXT("PCM RunningCamera remains CutsceneCam"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr,
		CutsceneCam.Get());

	// Now pop the Cutscene context and verify Gameplay resumes directly into the updated AimCam!
	Scope.PCM->PopCameraContext(CutsceneContextName);
	TestEqual(TEXT("Gameplay base context restored after Cutscene pop"),
		Scope.PCM->GetActiveContextName(), FName(TEXT("Gameplay")));
	TestEqual(TEXT("Resumed Gameplay context already runs updated AimCam"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr,
		AimCam.Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraAutoDirectorManagedContextAndValidationTest,
	"ComposableCameraSystem.AutoDirector.ManagedTemporaryContextAndValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraAutoDirectorManagedContextAndValidationTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraAutoDirectorTestsPrivate;
	FAutoDirectorTestScope Scope;

	TStrongObjectPtr<UComposableCameraTypeAsset> BaseManualCam(
		MakePivotAndFovCameraType(TEXT("DA_Managed_BaseManual"), 82.0f, FVector(-220.0, 0.0, 0.0), false));
	TStrongObjectPtr<UComposableCameraTypeAsset> AimOverrideCam(
		MakePivotAndFovCameraType(TEXT("DA_Managed_AimOverride"), 52.0f, FVector(-95.0, 0.0, 0.0)));

	// Activate a manual base gameplay camera first
	Scope.PCM->ActivateNewCameraFromTypeAsset(
		BaseManualCam.Get(),
		nullptr,
		FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{},
		FName(TEXT("Gameplay")));
	TestEqual(TEXT("Base manual camera active"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr,
		BaseManualCam.Get());

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> ManagedAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_ManagedAutoDirector")));
	ManagedAsset->ContextPolicy = EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext;
	{
		FComposableCameraAutoDirectorRule& Aim = ManagedAsset->Rules.AddDefaulted_GetRef();
		Aim.RuleName = TEXT("AimOverride");
		Aim.Priority = 10;
		Aim.TagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TAG_Camera_AutoDir_Test_Aim));
		Aim.CameraType = AimOverrideCam.Get();
	}

	Scope.AutoDirector->SetAutoDirectorAsset(ManagedAsset.Get(), true);
	TestEqual(TEXT("No rule matched initially; base Gameplay context untouched"),
		Scope.PCM->GetActiveContextName(), FName(TEXT("Gameplay")));

	// Enable Aim tag -> pushes ManagedTemporaryContext!
	Scope.AutoDirector->AddCameraStateTag(TAG_Camera_AutoDir_Test_Aim);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestFalse(TEXT("Managed temporary context pushed"), Scope.AutoDirector->GetManagedTemporaryContextName().IsNone());
	TestEqual(TEXT("Managed temporary context is top of stack"),
		Scope.PCM->GetActiveContextName(), Scope.AutoDirector->GetManagedTemporaryContextName());
	TestEqual(TEXT("Running camera is AimOverrideCam"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr,
		AimOverrideCam.Get());

	// Remove Aim tag -> pops ManagedTemporaryContext cleanly back to BaseManualCam!
	Scope.AutoDirector->RemoveCameraStateTag(TAG_Camera_AutoDir_Test_Aim);
	Scope.AutoDirector->EvaluateDirector(0.016f);
	TestTrue(TEXT("Managed temporary context popped and cleared"), Scope.AutoDirector->GetManagedTemporaryContextName().IsNone());
	TestEqual(TEXT("ActiveRuleIndex reset to INDEX_NONE"), Scope.AutoDirector->GetActiveRuleIndex(), INDEX_NONE);
	TestEqual(TEXT("Stack returned to Gameplay base context"), Scope.PCM->GetActiveContextName(), FName(TEXT("Gameplay")));
	TestEqual(TEXT("Underlying BaseManualCam resumed intact"),
		Scope.PCM->GetRunningCamera() ? Scope.PCM->GetRunningCamera()->GetSourceTypeAsset() : nullptr,
		BaseManualCam.Get());

	// Verify DataValidation catches unassigned CameraType on enabled rule, and passes when disabled
	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> InvalidAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_InvalidAutoDirector")));
	FComposableCameraAutoDirectorRule& BrokenRule = InvalidAsset->Rules.AddDefaulted_GetRef();
	BrokenRule.RuleName = TEXT("MissingCam");
	BrokenRule.bEnabled = true;

	{
		FDataValidationContext ValidationCtx;
		TestEqual(TEXT("Enabled rule without CameraType fails IsDataValid"),
			InvalidAsset->IsDataValid(ValidationCtx), EDataValidationResult::Invalid);
	}
	BrokenRule.bEnabled = false;
	{
		FDataValidationContext ValidationCtx;
		TestEqual(TEXT("Disabled incomplete rule passes IsDataValid"),
			InvalidAsset->IsDataValid(ValidationCtx), EDataValidationResult::Valid);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSAutoDirectorContextOwnerTest,
	"ComposableCameraSystem.AutoDirector.ManagedContextOwner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSAutoDirectorContextOwnerTest::RunTest(const FString&)
{
	using namespace ComposableCameraAutoDirectorTestsPrivate;
	FAutoDirectorTestScope Scope;
	UTEST_NOT_NULL("Auto director", Scope.AutoDirector.Get());
	UTEST_NOT_NULL("First manager", Scope.PCM.Get());
	AComposableCameraPlayerCameraManager* Other = Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_NOT_NULL("Second manager", Other);
	UTEST_NOT_NULL("Second stack", Other->GetContextStack());
	const_cast<UComposableCameraContextStack*>(Other->GetContextStack())->EnsureContext(Other, TEXT("Gameplay"));

	TStrongObjectPtr<UComposableCameraTypeAsset> Camera(
		MakePivotAndFovCameraType(TEXT("DA_ContextOwnerCam"), 66.f, FVector::ZeroVector));
	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> Asset(NewObject<UComposableCameraAutoDirectorDataAsset>());
	Asset->ContextPolicy = EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext;
	Asset->Rules.AddDefaulted_GetRef().CameraType = Camera.Get();
	Scope.AutoDirector->SetAutoDirectorAsset(Asset.Get());
	const FName Original = Scope.AutoDirector->GetManagedTemporaryContextName();
	UTEST_FALSE("Original context created", Original.IsNone());

	// Serial numbers are local to each stack. The second player's modal context has the exact same name.
	const FName External = Other->PushTemporaryCameraContext(Asset->TemporaryContextDebugName);
	UTEST_EQUAL("Reproduced cross-stack collision", Original, External);
	Scope.AutoDirector->SetExplicitCameraManager(Other);
	Scope.AutoDirector->EvaluateDirector(0.f);
	TestEqual(TEXT("Previous manager released"), Scope.PCM->GetContextStackDepth(), 1);
	TestEqual(TEXT("New context inserted under foreign modal"), Other->GetContextStackDepth(), 3);
	TestEqual(TEXT("Modal remains active"), Other->GetActiveContextName(), External);
	TestTrue(TEXT("New managed name is independent"), Scope.AutoDirector->GetManagedTemporaryContextName() != External);
	Scope.AutoDirector->SetAutoDirectorAsset(nullptr);
	TestEqual(TEXT("Only managed context removed"), Other->GetContextStackDepth(), 2);
	TestEqual(TEXT("Foreign context still present"), Other->GetActiveContextName(), External);

	Scope.AutoDirector->SetExplicitCameraManager(Scope.PCM);
	Scope.AutoDirector->SetAutoDirectorAsset(Asset.Get());
	Scope.AutoDirector->SetExplicitCameraManager(nullptr);
	Scope.AutoDirector->SetAutoDirectorAsset(nullptr);
	TestEqual(TEXT("Losing manager before asset clear cannot leak ownership"), Scope.PCM->GetContextStackDepth(), 1);
	TestTrue(TEXT("No stale context name"), Scope.AutoDirector->GetManagedTemporaryContextName().IsNone());

	// A tag-provider callback can request a fresh evaluation of this same asset.
	auto* Subject = Scope.World->SpawnActor<AComposableCameraCycle5ReentrantTagPawn>();
	UTEST_NOT_NULL("Reentrant tag provider", Subject);
	Scope.AutoDirector->SetExplicitCameraManager(Scope.PCM);
	Scope.AutoDirector->SetExplicitSubjectActor(Subject);
	int32 GatherCount = 0;
	Subject->OnQueryTagsCallback = [&]()
	{
		if (++GatherCount == 1)
		{
			Scope.AutoDirector->ForceReevaluateNow();
		}
	};
	Scope.AutoDirector->SetAutoDirectorAsset(Asset.Get());
	Subject->OnQueryTagsCallback = nullptr;
	TestEqual(TEXT("One tag query despite same-asset reentry"), GatherCount, 1);
	TestEqual(TEXT("One context acquired"), Scope.PCM->GetContextStackDepth(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSAutoDirectorConditionSafetyTest,
	"ComposableCameraSystem.AutoDirector.ConditionSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSAutoDirectorConditionSafetyTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraAutoDirectorCompoundCondition> Root(
		NewObject<UComposableCameraAutoDirectorCompoundCondition>());
	auto* Leaf = NewObject<UComposableCameraCycle5ReentrantAutoDirectorCondition>(Root.Get());
	Root->Conditions = { Leaf, Leaf };
	bool bReentered = false;
	bool bNestedResult = true;
	Leaf->OnEvaluateCallback = [&]()
	{
		if (!bReentered)
		{
			bReentered = true;
			bNestedResult = Root->Evaluate(nullptr, nullptr);
		}
	};
	TestTrue(TEXT("Shared sibling remains legal"), Root->Evaluate(nullptr, nullptr));
	TestFalse(TEXT("Recursive condition edge cannot match"), bNestedResult);
	TestEqual(TEXT("Each sibling evaluated exactly once"), Leaf->EvalCount, 2);
	Leaf->OnEvaluateCallback = [&]() { Root->Conditions[0] = nullptr; };
	TestFalse(TEXT("Replacing the active slot invalidates the predicate"), Root->Evaluate(nullptr, nullptr));
	Root->Conditions = { Leaf, Leaf };
	Leaf->OnEvaluateCallback = [&]() { Root->Conditions.Empty(); };
	TestFalse(TEXT("Removing all children during a callback stops traversal"), Root->Evaluate(nullptr, nullptr));
	Leaf->OnEvaluateCallback = nullptr;

	Root->Conditions = { Root.Get() };
	TestFalse(TEXT("Direct cycle cannot recurse"), Root->Evaluate(nullptr, nullptr));
	auto* Nested = NewObject<UComposableCameraAutoDirectorCompoundCondition>(Root.Get());
	Root->Conditions = { Nested };
	Nested->Conditions = { Root.Get() };
	TestFalse(TEXT("Indirect cycle cannot recurse"), Root->Evaluate(nullptr, nullptr));
	Nested->Conditions = { Leaf };
	Root->Conditions = { Nested, Nested };
	TestTrue(TEXT("Diamond graph remains valid"), Root->Evaluate(nullptr, nullptr));

	// A long acyclic chain must not be mistaken for a cycle.
	UComposableCameraAutoDirectorCompoundCondition* Tail = Root.Get();
	for (int32 Index = 0; Index < 70; ++Index)
	{
		auto* Next = NewObject<UComposableCameraAutoDirectorCompoundCondition>(Root.Get());
		Tail->Conditions = { Next };
		Tail = Next;
	}
	Tail->Conditions = { Leaf };
	TestTrue(TEXT("Acyclic path does not depend on an arbitrary depth limit"), Root->Evaluate(nullptr, nullptr));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
