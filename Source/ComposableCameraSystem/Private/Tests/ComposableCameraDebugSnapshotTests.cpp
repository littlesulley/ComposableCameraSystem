// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraPivotOffsetNode.h"

#if !UE_BUILD_SHIPPING
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Debug/ComposableCameraDebugPanelInternal.h"
#include "GameFramework/PlayerController.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraWaveShakeNode.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"
#include "Utils/ComposableCameraProjectSettings.h"
#endif

namespace ComposableCameraDebugSnapshotTests
{
	struct FDebugSnapshotTestWorld
	{
		UWorld* World = nullptr;

		FDebugSnapshotTestWorld()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();
		}

		~FDebugSnapshotTestWorld()
		{
			GEngine->DestroyWorldContext(World);
			World->DestroyWorld(false);
		}

		UComposableCameraInstance* SpawnCamera() const
		{
			return NewObject<UComposableCameraInstance>(World);
		}
	};

	const FComposableCameraNodeParameterDebugValue* FindParameter(
		const FComposableCameraNodeDebugEntry& Entry,
		FName ParameterName)
	{
		return Entry.ParameterValues.FindByPredicate(
			[ParameterName](const FComposableCameraNodeParameterDebugValue& Value)
			{
				return Value.ParameterName == ParameterName;
			});
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraDebugSnapshotNodeParametersTest,
	"ComposableCameraSystem.Debug.Snapshot.NodeParameters",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraDebugSnapshotNodeParametersTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraDebugSnapshotTests;

	FDebugSnapshotTestWorld TestWorld;
	UComposableCameraTypeAsset* TypeAsset =
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraFieldOfViewNode* Template =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset);
	Template->FieldOfView = 91.5f;
	Template->bDynamicFov = true;
	Template->MinFoV = 35.f;
	TypeAsset->NodeTemplates.Add(Template);

	UComposableCameraInstance* Camera = TestWorld.SpawnCamera();
	UE::ComposableCameras::ConstructCameraFromTypeAsset(
		Camera, TypeAsset, FComposableCameraParameterBlock());

	// Test worlds can start with GFrameCounter matching the camera's zero
	// sentinel. Force the first call down the real evaluation path.
	Camera->InvalidateTickCache();
	(void)Camera->TickCamera(1.f / 60.f);

	const FComposableCameraDebugSnapshot Snapshot = Camera->SnapshotDebugState();
	if (!TestTrue(TEXT("Snapshot is valid"), Snapshot.bIsValid)
		|| !TestEqual(TEXT("Snapshot has one node"), Snapshot.NodeEntries.Num(), 1))
	{
		return false;
	}

	const FComposableCameraNodeDebugEntry& Entry = Snapshot.NodeEntries[0];
	TestTrue(TEXT("Runtime node ticked"), Entry.bWasTicked);

	const FComposableCameraNodeParameterDebugValue* FieldOfView =
		FindParameter(Entry, GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	TestNotNull(TEXT("Declared FieldOfView parameter captured"), FieldOfView);
	if (FieldOfView)
	{
		TestTrue(TEXT("FieldOfView uses current runtime value"), FieldOfView->Value.Contains(TEXT("91.5")));
	}

	const FComposableCameraNodeParameterDebugValue* DynamicFov =
		FindParameter(Entry, GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, bDynamicFov));
	TestNotNull(TEXT("Details-only declared parameter captured"), DynamicFov);
	if (DynamicFov)
	{
		TestTrue(TEXT("Boolean runtime value exported"), DynamicFov->Value.Equals(TEXT("True"), ESearchCase::IgnoreCase));
	}

	TestNotNull(TEXT("Non-pin editable array captured"),
		FindParameter(Entry, GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, ActorsForDynamicFoV)));
	TestNull(TEXT("Node metadata excluded"), FindParameter(Entry, TEXT("PaletteCategory")));

	return true;
}

#if !UE_BUILD_SHIPPING
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraDebugPanelBlurKernelSafetyTest,
	"ComposableCameraSystem.Debug.Panel.SlateBlurKernelParityAndBounds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraDebugPanelBlurKernelSafetyTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraDebugPanelPrivate;

	const FSlateBlurParams DefaultIslandBlur = ComputeSlateBlurParams(12.0f);
	TestEqual(TEXT("12.0 strength downsamples by 2"), DefaultIslandBlur.DownsampleAmount, 2);
	TestEqual(TEXT("12.0 strength computes odd kernel size 19 (never 36)"), DefaultIslandBlur.KernelSize, 19);
	TestTrue(TEXT("12.0 strength divides sigma by downsample amount"), FMath::IsNearlyEqual(DefaultIslandBlur.ComputedStrength, 6.0f));

	// Exhaustively verify UE 5.6 AddSlatePostProcessBlurPass (SlatePostProcessor.cpp:342-352)
	// WeightsAndOffsets indexing and MAX_BLUR_SAMPLES (63) capacity across all strengths.
	for (int32 Step = 0; Step <= 400; ++Step)
	{
		const float Strength = static_cast<float>(Step) * 0.5f;
		const FSlateBlurParams Params = ComputeSlateBlurParams(Strength);
		if (!TestTrue(TEXT("KernelSize is strictly odd and within [3, 251]"),
			(Params.KernelSize % 2) == 1 && Params.KernelSize >= 3 && Params.KernelSize <= 251))
		{
			return false;
		}

		const int32 SampleCount = FMath::DivideAndRoundUp(static_cast<uint32>(Params.KernelSize), 2u);
		const int32 AllocCount = (SampleCount % 2 == 0) ? (SampleCount / 2) : (SampleCount / 2 + 1);
		int32 MaxWrittenIndex = 0;
		for (uint32 X = 3, SampleIndex = 1; X < static_cast<uint32>(Params.KernelSize); X += 4, ++SampleIndex)
		{
			MaxWrittenIndex = static_cast<int32>(SampleIndex);
		}

		if (!TestTrue(TEXT("AddSlatePostProcessBlurPass SampleIndex stays in-bounds and <= MAX_BLUR_SAMPLES (63)"),
			MaxWrittenIndex < AllocCount && AllocCount <= 63))
		{
			return false;
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraDebugPatchScopesTest,
	"ComposableCameraSystem.Debug.Panel.ActivePatchScopes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraDebugPatchScopesTest::RunTest(const FString&)
{
	using namespace ComposableCameraDebugPanelPrivate;
	using namespace ComposableCameraDebugSnapshotTests;
	TGuardValue<TArray<FName>> ContextsGuard(GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("PatchDebug") });
	FDebugSnapshotTestWorld TestWorld;
	auto* PC = TestWorld.World->SpawnActor<APlayerController>();
	auto* PCM = TestWorld.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_NOT_NULL("Player controller", PC);
	UTEST_NOT_NULL("Camera manager", PCM);
	PC->PlayerCameraManager = PCM;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT { PC->PlayerCameraManager = nullptr; };
	auto* Director = PCM->GetContextStack()->GetActiveDirector();
	UTEST_NOT_NULL("Active director", Director);
	auto* Local = Director->GetPatchManager();
	auto* Global = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("Context patch manager", Local);
	UTEST_NOT_NULL("Global patch manager", Global);
	auto* Patch = NewObject<UComposableCameraPatchTypeAsset>();
	Patch->NodeTemplates.Add(NewObject<UComposableCameraWaveShakeNode>(Patch));
	Patch->DefaultLayerIndex = 3;
	Patch->DefaultEnterDuration = 0.f;
	const auto* LocalHandle = Local->AddPatch(Patch, {}, {});
	UTEST_NOT_NULL("Start context patch", LocalHandle);
	(void)Local->Apply(0.f, FComposableCameraPose{});

	FOverlaysIslandSnapshot Panel;
	BuildOverlaysIsland(PCM, true, false, Panel);
	UTEST_EQUAL("Empty global manager preserves context patch", Panel.Patches.Num(), 1);
	TestTrue(TEXT("Context name, layer and alpha reach the panel"),
		Panel.Patches[0].Identity.Contains(Patch->GetName()) && Panel.Patches[0].Identity.Contains(TEXT("CTX L3"))
		&& Panel.Patches[0].Progress == 1.f);

	const FVector Epicenter = PCM->GetCameraLocation();
	const int32 AffectedPlayers = UComposableCameraBlueprintLibrary::AddWorldCameraPatch(
		TestWorld.World, Patch, Epicenter, 100.f, 500.f, 1.f, false, {}, {});
	UTEST_EQUAL("Play the same asset globally", AffectedPlayers, 1);
	FComposableCameraPose Outside;
	Outside.Position = Epicenter + FVector(600, 0, 0);
	(void)Global->Apply(0.f, Outside);
	auto* Host = TestWorld.World->SpawnActor<AActor>();
	UTEST_NOT_NULL("Sequence host", Host);
	auto* Component = NewObject<UComposableCameraLevelSequenceComponent>(Host);
	Host->AddInstanceComponent(Component);
	Component->RegisterComponent();
	auto* Section = NewObject<UMovieSceneComposableCameraPatchSection>();
	Section->PatchAsset = Patch;
	Component->SetSequencerPatchOverlay(Section, {}, 0.25f);
	TArray<FComposableCameraPatchSnapshot> Rows;
	PCM->BuildActivePatchDebugSnapshot(Rows);
	PCM->BuildActivePatchDebugSnapshot(Rows);
	UTEST_EQUAL("Repeated capture keeps one row per instance", Rows.Num(), 3);
	TestTrue(TEXT("Dump snapshot preserves the three sources in order"),
		Rows[0].Source == EComposableCameraPatchSource::BlueprintLibrary
		&& Rows[1].Source == EComposableCameraPatchSource::Global
		&& Rows[2].Source == EComposableCameraPatchSource::Sequencer);
	BuildOverlaysIsland(PCM, true, false, Panel);
	UTEST_EQUAL("Panel shows all three sources", Panel.Patches.Num(), 3);
	TestTrue(TEXT("Global and Sequencer visible with their own labels and values"),
		Panel.Patches[1].Identity.Contains(TEXT("GLOBAL L3")) && Panel.Patches[2].Identity.Contains(TEXT("SEQ L3"))
		&& Panel.Patches[2].Progress == 0.25f);
	TestTrue(TEXT("Panel distinguishes zero distance weight from an active envelope"),
		Panel.Patches[1].Progress == 1.f && Panel.Patches[1].DetailRight.Contains(TEXT("Attn 0.00")));
	BuildOverlaysIsland(PCM, false, false, Panel);
	TestTrue(TEXT("Patch display toggle still works"), Panel.Patches.IsEmpty());
	Local->BuildDebugSnapshot(Rows);
	TestEqual(TEXT("Single manager snapshot still replaces output"), Rows.Num(), 1);
	Global->BuildDebugSnapshot(Rows);
	TestTrue(TEXT("Standalone global snapshot retains the correct source and distance factor"),
		Rows.Num() == 1 && Rows[0].Source == EComposableCameraPatchSource::Global
		&& Rows[0].WorldAttenuation.IsSet() && Rows[0].WorldAttenuation.GetValue() == 0.f);
	Component->RemoveSequencerPatchOverlay(Section);
	Local->DestroyAll();
	Global->DestroyAll();
	PCM->BuildActivePatchDebugSnapshot(Rows);
	TestTrue(TEXT("Clearing all sources leaves no stale patches"), Rows.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraDebugPanelModifiersArenaNodesTest,
	"ComposableCameraSystem.Debug.Panel.ModifiersIslandArenaNodeResolution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraDebugPanelModifiersArenaNodesTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraDebugPanelPrivate;
	using namespace ComposableCameraDebugSnapshotTests;

	TGuardValue<TArray<FName>> ContextsGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("DebugPanelModBase") });

	FDebugSnapshotTestWorld TestWorld;
	APlayerController* PC = TestWorld.World->SpawnActor<APlayerController>();
	AComposableCameraPlayerCameraManager* PCM = TestWorld.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	if (!TestTrue(TEXT("PC & PCM spawned"), PC != nullptr && PCM != nullptr))
	{
		return false;
	}
	if (!PC->HasActorBegunPlay()) { PC->DispatchBeginPlay(); }
	if (!PCM->HasActorBegunPlay()) { PCM->DispatchBeginPlay(); }
	PC->PlayerCameraManager = PCM;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT
	{
		if (PC)
		{
			PC->PlayerCameraManager = nullptr;
		}
	};

	// Build a TypeAsset with two native Arena nodes (FieldOfView + CameraOffset, zero UObject clones in CameraNodes)
	UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
	UComposableCameraFieldOfViewNode* FovTemplate = NewObject<UComposableCameraFieldOfViewNode>(TypeAsset);
	FovTemplate->FieldOfView = 90.0f;
	UComposableCameraCameraOffsetNode* OffsetTemplate = NewObject<UComposableCameraCameraOffsetNode>(TypeAsset);
	OffsetTemplate->CameraOffset = FVector(-200.0, 0.0, 50.0);
	TypeAsset->NodeTemplates.Add(FovTemplate);
	TypeAsset->NodeTemplates.Add(OffsetTemplate);

	UComposableCameraInstance* RunningCam = PCM->ActivateNewCameraFromTypeAsset(
		TypeAsset, nullptr, FComposableCameraActivateParams(), FComposableCameraParameterBlock());
	if (!TestNotNull(TEXT("Running camera activated"), RunningCam))
	{
		return false;
	}
	TestNull(TEXT("Native Arena node slot has null UObject in GetCameraNodes()"), RunningCam->GetCameraNodes()[0].Get());

	// 1. High-priority InPlace FOV modifier (P2)
	UComposableCameraNodeModifierDataAsset* ModFovHigh =
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage(), TEXT("CM_Level_2"));
	ModFovHigh->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	ModFovHigh->Priority = 2;
	{
		UComposableCameraModifierBase* Entry = NewObject<UComposableCameraModifierBase>(ModFovHigh);
		UComposableCameraFieldOfViewNode* Tpl = NewObject<UComposableCameraFieldOfViewNode>(Entry);
		Tpl->FieldOfView = 40.0f;
		Entry->NodeTemplate = Tpl;
		Entry->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
		ModFovHigh->Modifiers.Add(Entry);
	}

	// 2. Lower-priority Reactivate multi-node modifier (P1: shadowed on FieldOfView, winning on CameraOffset)
	UComposableCameraNodeModifierDataAsset* ModMultiMid =
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage(), TEXT("CM_Level_3"));
	ModMultiMid->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;
	ModMultiMid->Priority = 1;
	{
		UComposableCameraModifierBase* FovEntry = NewObject<UComposableCameraModifierBase>(ModMultiMid);
		UComposableCameraFieldOfViewNode* FovTpl = NewObject<UComposableCameraFieldOfViewNode>(FovEntry);
		FovTpl->FieldOfView = 65.0f;
		FovEntry->NodeTemplate = FovTpl;
		FovEntry->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
		ModMultiMid->Modifiers.Add(FovEntry);

		UComposableCameraModifierBase* OffEntry = NewObject<UComposableCameraModifierBase>(ModMultiMid);
		UComposableCameraCameraOffsetNode* OffTpl = NewObject<UComposableCameraCameraOffsetNode>(OffEntry);
		OffTpl->CameraOffset = FVector(-120.0, 35.0, 60.0);
		OffEntry->NodeTemplate = OffTpl;
		OffEntry->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraCameraOffsetNode, CameraOffset));
		ModMultiMid->Modifiers.Add(OffEntry);
	}

	// 3. Modifier targeting PivotOffsetNode (which genuinely does NOT exist on this camera -> NO NODE)
	UComposableCameraNodeModifierDataAsset* ModMissingNode =
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage(), TEXT("CM_MissingPivot"));
	ModMissingNode->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	ModMissingNode->Priority = 3;
	{
		UComposableCameraModifierBase* PivotEntry = NewObject<UComposableCameraModifierBase>(ModMissingNode);
		UComposableCameraPivotOffsetNode* PivotTpl = NewObject<UComposableCameraPivotOffsetNode>(PivotEntry);
		PivotEntry->NodeTemplate = PivotTpl;
		PivotEntry->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraPivotOffsetNode, PivotOffset));
		ModMissingNode->Modifiers.Add(PivotEntry);
	}

	PCM->AddModifier(ModFovHigh);
	PCM->AddModifier(ModMultiMid);
	PCM->AddModifier(ModMissingNode);

	FModifiersIslandSnapshot Snap;
	BuildModifiersIsland(PCM, Snap);

	if (!TestEqual(TEXT("Three target-node groups built"), Snap.Groups.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("Two active effective node-modifier entries"), Snap.ActiveCount, 2);

	const FModifierNodeGroupSnapshot* OffsetGroup = Snap.Groups.FindByPredicate(
		[](const FModifierNodeGroupSnapshot& G) { return G.TargetNodeName == TEXT("Camera Offset"); });
	const FModifierNodeGroupSnapshot* FovGroup = Snap.Groups.FindByPredicate(
		[](const FModifierNodeGroupSnapshot& G) { return G.TargetNodeName == TEXT("Field Of View"); });
	const FModifierNodeGroupSnapshot* PivotGroup = Snap.Groups.FindByPredicate(
		[](const FModifierNodeGroupSnapshot& G) { return G.TargetNodeName == TEXT("Pivot Offset"); });

	if (!TestNotNull(TEXT("Camera Offset group exists"), OffsetGroup)
		|| !TestNotNull(TEXT("Field Of View group exists"), FovGroup)
		|| !TestNotNull(TEXT("Pivot Offset group exists"), PivotGroup))
	{
		return false;
	}

	TestTrue(TEXT("Native Arena CameraOffsetNode detected as present"), OffsetGroup->bTargetNodePresent);
	TestEqual(TEXT("CM_Level_3 is ACTIVE on CameraOffsetNode (not NO NODE)"),
		OffsetGroup->Candidates.Num() > 0 ? OffsetGroup->Candidates[0].StatusTag : FString(), FString(TEXT("ACTIVE")));
	TestTrue(TEXT("CameraOffset property shows CM_Level_3 ownership"),
		OffsetGroup->Properties.Num() == 1 && OffsetGroup->Properties[0].LeftLabel.Contains(TEXT("CameraOffset ← CM_Level_3")));

	TestTrue(TEXT("Native Arena FieldOfViewNode detected as present"), FovGroup->bTargetNodePresent);
	if (TestEqual(TEXT("FieldOfView has 2 candidates"), FovGroup->Candidates.Num(), 2))
	{
		TestEqual(TEXT("CM_Level_2 is ACTIVE on FieldOfViewNode"), FovGroup->Candidates[0].StatusTag, FString(TEXT("ACTIVE")));
		TestEqual(TEXT("CM_Level_3 is SHADOW on FieldOfViewNode"), FovGroup->Candidates[1].StatusTag, FString(TEXT("SHADOW")));
	}
	TestTrue(TEXT("FieldOfView property shows CM_Level_2 ownership"),
		FovGroup->Properties.Num() == 1 && FovGroup->Properties[0].LeftLabel.Contains(TEXT("FieldOfView ← CM_Level_2")));

	TestFalse(TEXT("Absent PivotOffsetNode accurately reports missing"), PivotGroup->bTargetNodePresent);
	TestEqual(TEXT("CM_MissingPivot reports NO NODE"),
		PivotGroup->Candidates.Num() > 0 ? PivotGroup->Candidates[0].StatusTag : FString(), FString(TEXT("NO NODE")));

	return true;
}
#endif // !UE_BUILD_SHIPPING

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
