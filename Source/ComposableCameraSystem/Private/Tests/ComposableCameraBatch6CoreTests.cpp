// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Camera/CameraActor.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraAutoDirectorComponent.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "LevelSequence.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene.h"
#include "MovieSceneObjectBindingID.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Tests/ComposableCameraBatch6CoreTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace ComposableCameraBatch6CoreTestsPrivate
{
	class FBatch6RecordingReferenceCollector final : public FReferenceCollector
	{
	public:
		TArray<UObject*> Collected;
		UObject* ReplaceFrom = nullptr;
		UObject* ReplaceTo = nullptr;

		virtual void HandleObjectReference(
			UObject*& InObject,
			const UObject* InReferencingObject,
			const FProperty* InReferencingProperty) override
		{
			if (InObject)
			{
				Collected.Add(InObject);
				if (ReplaceFrom && InObject == ReplaceFrom)
				{
					InObject = ReplaceTo;
				}
			}
		}

		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
	};

	struct FBatch6WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch6WorldScope(const TArray<FName>& ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("Cutscene")) })
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = ContextNames;

			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();

			PC = World->SpawnActor<APlayerController>();
			PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
			if (PC && PCM)
			{
				PC->PlayerCameraManager = PCM;
				PCM->InitializeFor(PC);
			}
		}

		virtual ~FBatch6WorldScope() override
		{
			if (PC)
			{
				PC->PlayerCameraManager = nullptr;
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
			Collector.AddReferencedObject(PC);
			Collector.AddReferencedObject(PCM);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FBatch6WorldScope");
		}
	};
}

// ============================================================================
// 1. [P1 #4 + P0 #1] ReleaseOverrideSlot clears GC refs immediately and reuses
//    slots without unbounded Storage/StructSlots growth across 50 cycles.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6OverrideSlotReleaseAndReuseTest,
	"ComposableCameraSystem.Batch6.Core.RuntimeDataBlockOverrideSlotReleaseAndReuse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6OverrideSlotReleaseAndReuseTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch6CoreTestsPrivate;

	FBatch6WorldScope Scope;
	UTEST_NOT_NULL("World exists", Scope.World.Get());

	AActor* TestActor = Scope.World->SpawnActor<AActor>();
	UTEST_NOT_NULL("TestActor spawned", TestActor);
	TStrongObjectPtr<UObject> TestObj(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TStrongObjectPtr<UObject> EmbeddedObj(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));

	FComposableCameraRuntimeDataBlock DB;
	const FComposableCameraPinKey ActorKey{ 0, TEXT("TargetActor") };
	const FComposableCameraPinKey ObjectKey{ 0, TEXT("TargetObj") };
	const FComposableCameraPinKey StructKey{ 0, TEXT("NonPodPayload") };
	UScriptStruct* NonPodStruct = FComposableCameraBatch6NonPodStruct::StaticStruct();

	int32 BaselineStorageBytes = 0;
	int32 BaselineStructSlots = 0;

	for (int32 Cycle = 0; Cycle < 50; ++Cycle)
	{
		const int32 ActorOffset = DB.GetOrAllocateOverrideSlot(
			DB.ModifierOverrideOffsets, ActorKey, EComposableCameraPinType::Actor, nullptr);
		const int32 ObjectOffset = DB.GetOrAllocateOverrideSlot(
			DB.ModifierOverrideOffsets, ObjectKey, EComposableCameraPinType::Object, nullptr);
		const int32 StructOffset = DB.GetOrAllocateOverrideSlot(
			DB.ModifierOverrideOffsets, StructKey, EComposableCameraPinType::Struct, NonPodStruct);

		UTEST_TRUE("Actor override slot valid", ActorOffset >= 0);
		UTEST_TRUE("Object override slot valid", ObjectOffset >= 0);
		UTEST_TRUE("Non-POD struct override slot valid", DB.IsStructSlotOffset(StructOffset));

		DB.WriteValue<AActor*>(ActorOffset, TestActor);
		DB.WriteValue<UObject*>(ObjectOffset, TestObj.Get());
		FComposableCameraBatch6NonPodStruct Payload;
		Payload.Label = FString::Printf(TEXT("Cycle_%d"), Cycle);
		Payload.EmbeddedRef = EmbeddedObj.Get();
		DB.WriteValue<FComposableCameraBatch6NonPodStruct>(StructOffset, Payload);

		if (Cycle == 0)
		{
			BaselineStorageBytes = DB.Storage.Num();
			BaselineStructSlots = DB.StructSlots.Num();

			FBatch6RecordingReferenceCollector ActiveCollector;
			DB.AddReferencedObjects(ActiveCollector);
			UTEST_TRUE("Active Actor override ref is GC-reported", ActiveCollector.Collected.Contains(TestActor));
			UTEST_TRUE("Active Object override ref is GC-reported", ActiveCollector.Collected.Contains(TestObj.Get()));
			UTEST_TRUE("Active Non-POD Struct embedded ref is GC-reported", ActiveCollector.Collected.Contains(EmbeddedObj.Get()));
			UTEST_TRUE("Active Non-POD Struct UScriptStruct is GC-reported", ActiveCollector.Collected.Contains(NonPodStruct));
		}

		// Verify live reads before release.
		UTEST_EQUAL("Live Actor reads back", DB.ReadValue<AActor*>(ActorOffset), TestActor);
		UTEST_EQUAL("Live Object reads back", DB.ReadValue<UObject*>(ObjectOffset), TestObj.Get());
		const FComposableCameraBatch6NonPodStruct ReadBack = DB.ReadValue<FComposableCameraBatch6NonPodStruct>(StructOffset);
		UTEST_EQUAL("Live Non-POD Struct embedded ref reads back", ReadBack.EmbeddedRef.Get(), EmbeddedObj.Get());

		// Release all three override slots.
		DB.ReleaseOverrideSlot(DB.ModifierOverrideOffsets, ActorKey);
		DB.ReleaseOverrideSlot(DB.ModifierOverrideOffsets, ObjectKey);
		DB.ReleaseOverrideSlot(DB.ModifierOverrideOffsets, StructKey);

		UTEST_TRUE("ModifierOverrideOffsets empty after release", DB.ModifierOverrideOffsets.IsEmpty());

		if (Cycle == 0 || Cycle == 49)
		{
			FBatch6RecordingReferenceCollector ReleasedCollector;
			DB.AddReferencedObjects(ReleasedCollector);
			UTEST_FALSE("Released Actor ref is NOT pinned in GC", ReleasedCollector.Collected.Contains(TestActor));
			UTEST_FALSE("Released Object ref is NOT pinned in GC", ReleasedCollector.Collected.Contains(TestObj.Get()));
			UTEST_FALSE("Released Non-POD Struct embedded ref is NOT pinned in GC", ReleasedCollector.Collected.Contains(EmbeddedObj.Get()));
		}
	}

	UTEST_EQUAL("Storage byte size stayed constant across 50 enter/exit cycles", DB.Storage.Num(), BaselineStorageBytes);
	UTEST_EQUAL("StructSlots count stayed constant across 50 enter/exit cycles", DB.StructSlots.Num(), BaselineStructSlots);

#if WITH_EDITOR
	// Also verify nested struct change invalidation resets nested FInstancedStruct slots while layout is intact.
	const FComposableCameraPinKey NestedKey{ 0, TEXT("NestedPayload") };
	UScriptStruct* NestedStruct = FComposableCameraBatch6NestedNonPodStruct::StaticStruct();
	const int32 NestedOffset = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, NestedKey, EComposableCameraPinType::Struct, NestedStruct);
	UTEST_TRUE("Nested struct slot allocated", DB.IsStructSlotOffset(NestedOffset));
	FComposableCameraBatch6NestedNonPodStruct NestedVal;
	{
		FComposableCameraBatch6NonPodStruct InnerItem;
		InnerItem.Label = TEXT("Inner");
		InnerItem.EmbeddedRef = EmbeddedObj.Get();
		NestedVal.Items.Add(MoveTemp(InnerItem));
	}
	DB.WriteValue<FComposableCameraBatch6NestedNonPodStruct>(NestedOffset, NestedVal);
	UTEST_NOT_NULL("Nested struct slot valid before pre-change", DB.TryGetStructSlot(NestedOffset, NestedStruct));

	DB.ResetStructSlotsForStructChange(NonPodStruct);
	UTEST_NULL("Nested struct slot reset on inner struct change", DB.TryGetStructSlot(NestedOffset, NestedStruct));

	FComposableCameraParameterBlock ParamBlock;
	ParamBlock.SetStruct(TEXT("NestedParam"), NestedStruct, &NestedVal);
	UTEST_TRUE("ParameterBlock holds nested struct before pre-change", ParamBlock.StructValues.Contains(TEXT("NestedParam")));
	ParamBlock.ResetStructValuesForStructChange(NonPodStruct);
	UTEST_FALSE("ParameterBlock removed nested struct on inner struct change", ParamBlock.StructValues.Contains(TEXT("NestedParam")));
#endif

	return true;
}

// ============================================================================
// 2. [P1 #5] AutoDirector re-entrant EvaluationEpoch bump inside
//    ActivateNewCameraFromTypeAssetInTemporaryContext pops NewTempContext
//    instead of leaving it orphaned on ContextStack.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6AutoDirectorReentrantTempContextNoOrphanTest,
	"ComposableCameraSystem.Batch6.Core.AutoDirectorReentrantTempContextNoOrphan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6AutoDirectorReentrantTempContextNoOrphanTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch6CoreTestsPrivate;

	FBatch6WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());
	const UComposableCameraContextStack* Stack = Scope.PCM->GetContextStack();
	UTEST_NOT_NULL("ContextStack exists", Stack);

	// Seed foundational base camera.
	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams(),
		FOnCameraFinishConstructed(),
		TEXT("Gameplay"));
	UTEST_EQUAL("Base context depth is 1", Stack->GetStackDepth(), 1);

	AComposableCameraTaggedTestPawn* Pawn = Scope.World->SpawnActor<AComposableCameraTaggedTestPawn>();
	UTEST_NOT_NULL("Pawn spawned", Pawn);
	UComposableCameraAutoDirectorComponent* AutoDirector =
		NewObject<UComposableCameraAutoDirectorComponent>(Pawn, TEXT("Batch6AutoDir"));
	AutoDirector->RegisterComponent();
	AutoDirector->SetAutoEvaluateEnabled(false);
	AutoDirector->SetExplicitCameraManager(Scope.PCM);
	ON_SCOPE_EXIT
	{
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
		if (AutoDirector && AutoDirector->IsRegistered())
		{
			AutoDirector->UnregisterComponent();
		}
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> ReentrantTypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch6ReentrantCam")));
	UComposableCameraBatch6ReentrantInitNode* ReentrantNode =
		NewObject<UComposableCameraBatch6ReentrantInitNode>(ReentrantTypeAsset.Get());
	ReentrantTypeAsset->NodeTemplates = { ReentrantNode };
	ReentrantTypeAsset->NodePinOverrides.AddDefaulted();
	ReentrantTypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	ReentrantTypeAsset->FullExecChain = { Exec0 };
#if WITH_EDITOR
	ReentrantTypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> DirectorAssetA(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_Batch6AutoDirA")));
	DirectorAssetA->ContextPolicy = EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext;
	DirectorAssetA->TemporaryContextDebugName = TEXT("Batch6TempA");
	{
		FComposableCameraAutoDirectorRule Rule;
		Rule.RuleName = TEXT("ReentrantRule");
		Rule.Priority = 10;
		Rule.bEnabled = true;
		Rule.CameraType = ReentrantTypeAsset.Get();
		DirectorAssetA->Rules.Add(Rule);
	}

	// Sub-case A: Re-entrant callback clears AutoDirectorAsset (bumping EvaluationEpoch) mid-activation.
	bool bCallbackFiredA = false;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [AutoDirector, &bCallbackFiredA]()
	{
		bCallbackFiredA = true;
		AutoDirector->SetAutoDirectorAsset(nullptr, /*bEvaluateImmediately=*/false);
	};

	AutoDirector->SetAutoDirectorAsset(DirectorAssetA.Get(), /*bEvaluateImmediately=*/false);
	AutoDirector->EvaluateDirector(0.016f);

	UTEST_TRUE("Sub-case A: Re-entrant node init callback fired inside temporary context activation", bCallbackFiredA);
	UTEST_EQUAL("Sub-case A: ManagedTemporaryContextName remains NAME_None", AutoDirector->GetManagedTemporaryContextName(), FName(NAME_None));
	UTEST_EQUAL("Sub-case A: Orphaned NewTempContext was popped (stack depth == 1)", Stack->GetStackDepth(), 1);
	UTEST_EQUAL("Sub-case A: Active context returned to base Gameplay context", Stack->GetActiveContextName(), FName(TEXT("Gameplay")));

	// Sub-case B: Re-entrant callback swaps to DirectorAssetB and activates B's own ManagedTemporaryContext immediately.
	TStrongObjectPtr<UComposableCameraTypeAsset> CleanTypeAssetB(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch6CleanCamB")));
	UComposableCameraFieldOfViewNode* FovNodeB =
		NewObject<UComposableCameraFieldOfViewNode>(CleanTypeAssetB.Get());
	FovNodeB->FieldOfView = 65.f;
	CleanTypeAssetB->NodeTemplates = { FovNodeB };
	CleanTypeAssetB->NodePinOverrides.AddDefaulted();
	CleanTypeAssetB->ExecutionOrder = { 0 };
	CleanTypeAssetB->FullExecChain = { Exec0 };
#if WITH_EDITOR
	CleanTypeAssetB->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> DirectorAssetB(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage(), TEXT("DA_Batch6AutoDirB")));
	DirectorAssetB->ContextPolicy = EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext;
	DirectorAssetB->TemporaryContextDebugName = TEXT("Batch6TempB");
	{
		FComposableCameraAutoDirectorRule RuleB;
		RuleB.RuleName = TEXT("CleanRuleB");
		RuleB.Priority = 10;
		RuleB.bEnabled = true;
		RuleB.CameraType = CleanTypeAssetB.Get();
		DirectorAssetB->Rules.Add(RuleB);
	}

	bool bCallbackFiredB = false;
	UComposableCameraAutoDirectorDataAsset* RawAssetB = DirectorAssetB.Get();
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [AutoDirector, RawAssetB, &bCallbackFiredB]()
	{
		bCallbackFiredB = true;
		AutoDirector->SetAutoDirectorAsset(RawAssetB, /*bEvaluateImmediately=*/true);
	};

	AutoDirector->SetAutoDirectorAsset(DirectorAssetA.Get(), /*bEvaluateImmediately=*/false);
	AutoDirector->EvaluateDirector(0.016f);

	UTEST_TRUE("Sub-case B: Re-entrant swap callback fired", bCallbackFiredB);
	UTEST_TRUE("Sub-case B: AssetB owns an active managed temporary context", !AutoDirector->GetManagedTemporaryContextName().IsNone());
	UTEST_EQUAL("Sub-case B: Orphaned AssetA temp context was popped; only Base + AssetB remain (depth == 2)", Stack->GetStackDepth(), 2);
	UTEST_EQUAL("Sub-case B: Active context is AssetB's managed context", Stack->GetActiveContextName(), AutoDirector->GetManagedTemporaryContextName());

	return true;
}

// ============================================================================
// 3. [P1 #6] UAsyncPlayCutsceneSequence::CleanUp suppresses implicit ViewTarget
//    activation around Stop/Destroy so restoring an ACameraActor pre-cutscene
//    ViewTarget never pushes a rogue __CCS_Temporary_ImplicitViewTarget_* on top.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6CutsceneCleanUpSuppressesImplicitViewTargetHijackTest,
	"ComposableCameraSystem.Batch6.Core.CutsceneCleanUpSuppressesImplicitViewTargetHijack",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6CutsceneCleanUpSuppressesImplicitViewTargetHijackTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch6CoreTestsPrivate;

	FBatch6WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());
	UTEST_NOT_NULL("PC spawned", Scope.PC.Get());
	const UComposableCameraContextStack* Stack = Scope.PCM->GetContextStack();
	UTEST_NOT_NULL("ContextStack exists", Stack);

	// Establish foundational gameplay camera context.
	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams(),
		FOnCameraFinishConstructed(),
		TEXT("Gameplay"));
	UTEST_EQUAL("Initial stack depth is 1", Stack->GetStackDepth(), 1);

	// Set a pre-cutscene ACameraActor as the underlying engine ViewTarget (without pushing an implicit context).
	ACameraActor* PreCutsceneCam = Scope.World->SpawnActor<ACameraActor>();
	ACameraActor* CutsceneCam = Scope.World->SpawnActor<ACameraActor>();
	UTEST_NOT_NULL("PreCutsceneCam spawned", PreCutsceneCam);
	UTEST_NOT_NULL("CutsceneCam spawned", CutsceneCam);
	Scope.PCM->APlayerCameraManager::SetViewTarget(PreCutsceneCam);
	UTEST_EQUAL("Pre-cutscene ViewTarget is PreCutsceneCam", Scope.PC->GetViewTarget(), static_cast<AActor*>(PreCutsceneCam));

	// Build a transient LevelSequence with a CameraCutTrack switching to CutsceneCam.
	TStrongObjectPtr<ULevelSequence> Sequence(NewObject<ULevelSequence>(GetTransientPackage(), TEXT("LS_Batch6Cutscene")));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);
	Scene->SetDisplayRate(FFrameRate(30, 1));
	Scene->SetTickResolutionDirectly(FFrameRate(30, 1));
	Scene->SetPlaybackRange(0, 120);

	const FGuid CutsceneCamGuid = Scene->AddPossessable(TEXT("CutsceneCam"), ACameraActor::StaticClass());
	Sequence->BindPossessableObject(CutsceneCamGuid, *CutsceneCam, Scope.World);

	UMovieSceneCameraCutTrack* CutTrack =
		Cast<UMovieSceneCameraCutTrack>(Scene->AddCameraCutTrack(UMovieSceneCameraCutTrack::StaticClass()));
	UTEST_NOT_NULL("CameraCutTrack added", CutTrack);
	UMovieSceneCameraCutSection* CutSection =
		CutTrack->AddNewCameraCut(UE::MovieScene::FRelativeObjectBindingID(CutsceneCamGuid), FFrameNumber(0));
	UTEST_NOT_NULL("CameraCutSection added", CutSection);
	CutSection->SetRange(TRange<FFrameNumber>(0, 120));

	// Start cutscene action and locate the spawned LevelSequencePlayer so we can deterministically
	// simulate MovieScene's pre-animated ViewTarget restore (SetViewTarget(PreCutsceneCam)) inside Stop()
	// even in a headless automation UWorld without a GameInstance/LocalPlayer.
	TStrongObjectPtr<UAsyncPlayCutsceneSequence> Action(UAsyncPlayCutsceneSequence::Create(
		Scope.World,
		Sequence.Get(),
		TEXT("Cutscene"),
		nullptr,
		FMovieSceneSequencePlaybackSettings()));
	UTEST_NOT_NULL("AsyncPlayCutsceneSequence created", Action.Get());

	Action->Activate();

	ULevelSequencePlayer* SpawnedPlayer = nullptr;
	for (TActorIterator<ALevelSequenceActor> It(Scope.World); It; ++It)
	{
		if (ALevelSequenceActor* SeqActor = *It)
		{
			SpawnedPlayer = SeqActor->GetSequencePlayer();
			if (SpawnedPlayer)
			{
				break;
			}
		}
	}
	UTEST_NOT_NULL("Spawned LevelSequencePlayer found", SpawnedPlayer);

	// Route a CameraCut SetViewTarget(CutsceneCam) while Cutscene context owns ExplicitViewTargetDirector.
	Scope.PCM->SetViewTarget(CutsceneCam);
	UTEST_EQUAL("During cutscene, ViewTarget switched to CutsceneCam", Scope.PC->GetViewTarget(), static_cast<AActor*>(CutsceneCam));
	UTEST_EQUAL("During cutscene, stack has Gameplay + Cutscene (depth == 2)", Stack->GetStackDepth(), 2);
	UTEST_EQUAL("During cutscene, active context is Cutscene", Stack->GetActiveContextName(), FName(TEXT("Cutscene")));

	// Bind pre-animated restore simulator onto SequencePlayer->OnStop (invoked synchronously inside Stop()).
	TStrongObjectPtr<UComposableCameraBatch6CutsceneStopRestoreProxy> RestoreProxy(
		NewObject<UComposableCameraBatch6CutsceneStopRestoreProxy>(GetTransientPackage()));
	RestoreProxy->PCM = Scope.PCM;
	RestoreProxy->RestoreViewTarget = PreCutsceneCam;
	SpawnedPlayer->OnStop.AddDynamic(RestoreProxy.Get(), &UComposableCameraBatch6CutsceneStopRestoreProxy::HandleSequenceStop);

	// Stop cutscene -> CleanUp runs SequencePlayer->Stop() which triggers SetViewTarget(PreCutsceneCam).
	Action->StopCutsceneSequence();

	UTEST_TRUE("Pre-animated SetViewTarget(PreCutsceneCam) restore fired during SequencePlayer->Stop()", RestoreProxy->bRestoreCalled);
	UTEST_EQUAL("Engine ViewTarget stayed synced to PreCutsceneCam during suppressed restore",
		Scope.PC->GetViewTarget(), static_cast<AActor*>(PreCutsceneCam));
	UTEST_EQUAL("After CleanUp, stack depth is back to 1 (no rogue implicit ViewTarget context)", Stack->GetStackDepth(), 1);
	UTEST_EQUAL("After CleanUp, Gameplay context is active", Stack->GetActiveContextName(), FName(TEXT("Gameplay")));
	UTEST_FALSE("Active context is not a rogue ImplicitViewTarget temporary context",
		Stack->GetActiveContextName().ToString().StartsWith(TEXT("__CCS_Temporary_ImplicitViewTarget")));

	// Verify suppression counter balanced cleanly back to 0: standalone SetViewTarget(ACameraActor) still works afterwards.
	Scope.PCM->SetViewTarget(PreCutsceneCam);
	UTEST_EQUAL("Post-cutscene explicit SetViewTarget(ACameraActor) still pushes implicit context", Stack->GetStackDepth(), 2);
	AActor* NonCameraPawn = Scope.World->SpawnActor<AActor>();
	Scope.PCM->SetViewTarget(NonCameraPawn);
	UTEST_EQUAL("Switching back to non-camera actor pops implicit context cleanly", Stack->GetStackDepth(), 1);

	return true;
}

// ============================================================================
// 4. [P1 #7] Whole-node custom modifier pre-resolution & context parity:
//    setting FieldOfView = TemplateDefault over an exposed param override AND
//    doing relative FieldOfView += 10.f both produce exact FOV + valid PCM.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6WholeNodeModifierRelativeAndDefaultMatchTest,
	"ComposableCameraSystem.Batch6.Core.WholeNodeModifierRelativeAndDefaultMatchOverrides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6WholeNodeModifierRelativeAndDefaultMatchTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch6CoreTestsPrivate;

	FBatch6WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch6FovType")));
	UComposableCameraFieldOfViewNode* FovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	const float TemplateDefaultFov = 79.f;
	FovTemplate->FieldOfView = TemplateDefaultFov;
	UTEST_TRUE("FieldOfViewNode uses native FComposableCameraNodeEvaluator", FovTemplate->HasNativeNodeEvaluator());

	TypeAsset->NodeTemplates = { FovTemplate };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	TypeAsset->FullExecChain = { Exec0 };

	FComposableCameraExposedParameter FovParam;
	FovParam.ParameterName = TEXT("TargetFOV");
	FovParam.DisplayName = FText::FromString(TEXT("Target FOV"));
	FovParam.PinType = EComposableCameraPinType::Float;
	FovParam.TargetNodeIndex = 0;
	FovParam.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView);
	FovParam.bRequired = false;
	TypeAsset->ExposedParameters.Add(FovParam);
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	FComposableCameraParameterBlock ExposedParams;
	ExposedParams.SetFloat(TEXT("TargetFOV"), 100.f);

	auto RunWholeNodeScenario = [&](
		TFunction<void(UComposableCameraFieldOfViewNode*)> MutateFovNode,
		float ExpectedFov,
		AComposableCameraPlayerCameraManager*& OutObservedPCM,
		float& OutObservedInitialFov) -> bool
	{
		OutObservedPCM = nullptr;
		OutObservedInitialFov = -1.f;

		TStrongObjectPtr<UComposableCameraInstance> CamInst(
			NewObject<UComposableCameraInstance>(Scope.World));
		CamInst->GetEvaluator().BindContext(Scope.PCM, CamInst.Get());
		CamInst->GetEvaluator().BuildFromTypeAsset(TypeAsset.Get(), ExposedParams);

		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;

		UComposableCameraBatch6CustomWholeNodeModifier* CustomMod =
			NewObject<UComposableCameraBatch6CustomWholeNodeModifier>(ModAsset.Get());
		CustomMod->NodeClass = UComposableCameraFieldOfViewNode::StaticClass();
		CustomMod->bUseCustomModifierClass = false;
		CustomMod->NodeTemplate = nullptr;
		CustomMod->OnApplyCallback = [&](UComposableCameraCameraNodeBase* ScratchNode)
		{
			if (UComposableCameraFieldOfViewNode* ScratchFov = Cast<UComposableCameraFieldOfViewNode>(ScratchNode))
			{
				OutObservedPCM = ScratchFov->GetOwningPlayerCameraManager();
				OutObservedInitialFov = ScratchFov->FieldOfView;
				MutateFovNode(ScratchFov);
			}
		};
		ModAsset->Modifiers.Add(CustomMod);

		ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
		ComposableCameraModifier::FModifierEntry Entry;
		Entry.Asset = ModAsset.Get();
		Entry.Modifier = CustomMod;
		EffectiveMods.FindOrAdd(UComposableCameraFieldOfViewNode::StaticClass()).Add(NAME_None, Entry);

		CamInst->ApplyEffectiveModifiers(
			EffectiveMods,
			/*bApplyNodeTemplateModifiers=*/false,
			/*bApplyLegacyBlueprintModifiers=*/true);

		CamInst->ForcePoses(FTransform::Identity);
		++GFrameCounter;
		const FComposableCameraPose OutPose = CamInst->TickCamera(0.016f);
		return FMath::IsNearlyEqual(OutPose.FieldOfView, ExpectedFov, 1e-2f);
	};

	// Sub-case A: Custom whole-node modifier sets FieldOfView = TemplateDefault (79.f) over ExposedParam (100.f).
	AComposableCameraPlayerCameraManager* ObservedPCM_A = nullptr;
	float ObservedInitFov_A = -1.f;
	const bool bDefaultMatchOk = RunWholeNodeScenario(
		[TemplateDefaultFov](UComposableCameraFieldOfViewNode* Node) { Node->FieldOfView = TemplateDefaultFov; },
		TemplateDefaultFov,
		ObservedPCM_A,
		ObservedInitFov_A);
	UTEST_EQUAL("Default-match modifier observed valid OwningPlayerCameraManager", ObservedPCM_A, Scope.PCM.Get());
	UTEST_TRUE("Default-match modifier saw pre-resolved exposed FOV (100.f)", FMath::IsNearlyEqual(ObservedInitFov_A, 100.f, 1e-2f));
	UTEST_TRUE("Default-match modifier override produced exact TemplateDefault FOV (79.f)", bDefaultMatchOk);

	// Sub-case B: Custom whole-node modifier performs relative edit FieldOfView += 10.f (100.f -> 110.f).
	AComposableCameraPlayerCameraManager* ObservedPCM_B = nullptr;
	float ObservedInitFov_B = -1.f;
	const bool bRelativeOk = RunWholeNodeScenario(
		[](UComposableCameraFieldOfViewNode* Node) { Node->FieldOfView += 10.f; },
		110.f,
		ObservedPCM_B,
		ObservedInitFov_B);
	UTEST_EQUAL("Relative-edit modifier observed valid OwningPlayerCameraManager", ObservedPCM_B, Scope.PCM.Get());
	UTEST_TRUE("Relative-edit modifier saw pre-resolved exposed FOV (100.f)", FMath::IsNearlyEqual(ObservedInitFov_B, 100.f, 1e-2f));
	UTEST_TRUE("Relative-edit modifier produced exact 110.f FOV (100 + 10)", bRelativeOk);

	return true;
}

// ============================================================================
// 5. [P0 #3] FComposableCameraEvaluator::AddReferencedObjects reports
//    TemplateNode (including native evaluators) and updates it on replace;
//    reinstanced FLegacyUObjectCameraNodeEvaluator RuntimeInstance auto-rebinds.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6NodeEvaluatorTemplateNodeTrackedInAROTest,
	"ComposableCameraSystem.Batch6.Core.NodeEvaluatorTemplateNodeTrackedInARO",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6NodeEvaluatorTemplateNodeTrackedInAROTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch6CoreTestsPrivate;

	FBatch6WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch6AroType")));
	UComposableCameraFieldOfViewNode* NativeFovTemplate =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	NativeFovTemplate->FieldOfView = 72.f;

	UComposableCameraModifierTestNode* LegacyTemplate =
		NewObject<UComposableCameraModifierTestNode>(TypeAsset.Get());
	LegacyTemplate->FloatValue = 12.f;

	UComposableCameraBatch1TestComputeNode* ComputeTemplate =
		NewObject<UComposableCameraBatch1TestComputeNode>(TypeAsset.Get());

	TypeAsset->NodeTemplates = { NativeFovTemplate, LegacyTemplate };
	TypeAsset->NodePinOverrides.SetNum(2);
	TypeAsset->ComputeNodeTemplates = { ComputeTemplate };
	TypeAsset->ComputeNodePinOverrides.SetNum(1);
	TypeAsset->ExecutionOrder = { 0, 1 };
	FComposableCameraExecEntry E0;
	E0.EntryType = EComposableCameraExecEntryType::CameraNode;
	E0.CameraNodeIndex = 0;
	FComposableCameraExecEntry E1;
	E1.EntryType = EComposableCameraExecEntryType::CameraNode;
	E1.CameraNodeIndex = 1;
	TypeAsset->FullExecChain = { E0, E1 };
	TypeAsset->ComputeExecutionOrder = { 0 };
	FComposableCameraExecEntry CE0;
	CE0.EntryType = EComposableCameraExecEntryType::CameraNode;
	CE0.CameraNodeIndex = 0;
	TypeAsset->ComputeFullExecChain = { CE0 };
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();
	Eval.BindContext(Scope.PCM, CamInst.Get());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});

	FComposableCameraNodeEvaluator* NativeEval = Eval.GetCameraNodeEvaluator(0);
	FComposableCameraNodeEvaluator* LegacyEval = Eval.GetCameraNodeEvaluator(1);
	FComposableCameraNodeEvaluator* ComputeEval = Eval.GetComputeNodeEvaluator(0);
	UTEST_NOT_NULL("Native camera node evaluator exists", NativeEval);
	UTEST_NOT_NULL("Legacy camera node evaluator exists", LegacyEval);
	UTEST_NOT_NULL("Compute node evaluator exists", ComputeEval);
	UTEST_FALSE("Slot 0 is a native (non-legacy) evaluator",
		NativeEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::IsLegacyUObjectWrapper));
	UTEST_TRUE("Slot 1 is a legacy UObject evaluator",
		LegacyEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::IsLegacyUObjectWrapper));

	// Verify AddReferencedObjects reports TemplateNode for native camera, legacy camera, and compute evaluators.
	FBatch6RecordingReferenceCollector RecordCollector;
	Eval.AddReferencedObjects(RecordCollector);
	UTEST_TRUE("Native evaluator TemplateNode reported in ARO", RecordCollector.Collected.Contains(NativeFovTemplate));
	UTEST_TRUE("Legacy evaluator TemplateNode reported in ARO", RecordCollector.Collected.Contains(LegacyTemplate));
	UTEST_TRUE("Compute evaluator TemplateNode reported in ARO", RecordCollector.Collected.Contains(ComputeTemplate));

	// Verify FArchiveReplaceObjectRef-style pointer rewriting updates TemplateNode on native evaluator.
	TStrongObjectPtr<UComposableCameraFieldOfViewNode> ReplacementFovTemplate(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	ReplacementFovTemplate->FieldOfView = 64.f;
	{
		FBatch6RecordingReferenceCollector ReplaceCollector;
		ReplaceCollector.ReplaceFrom = NativeFovTemplate;
		ReplaceCollector.ReplaceTo = ReplacementFovTemplate.Get();
		Eval.AddReferencedObjects(ReplaceCollector);
	}
	UTEST_EQUAL("Native evaluator TemplateNode updated on object replacement",
		NativeEval->GetTemplateNode(), static_cast<const UComposableCameraCameraNodeBase*>(ReplacementFovTemplate.Get()));

#if WITH_EDITOR
	// Verify reinstanced FLegacyUObjectCameraNodeEvaluator RuntimeInstance auto-rebinds on Tick.
	UComposableCameraCameraNodeBase* OldRuntimeInst = LegacyEval->GetMutableUObjectNode();
	UTEST_NOT_NULL("Old legacy RuntimeInstance exists", OldRuntimeInst);

	TStrongObjectPtr<UComposableCameraModifierTestNode> FreshReinstancedNode(
		NewObject<UComposableCameraModifierTestNode>(CamInst.Get()));
	UTEST_NULL("Fresh reinstanced node initially has null RuntimeDataBlock", FreshReinstancedNode->GetRuntimeDataBlock());
	UTEST_NULL("Fresh reinstanced node initially has null OwningEvaluator", FreshReinstancedNode->GetOwningEvaluator());
	UTEST_NULL("Fresh reinstanced node initially has null OwningPlayerCameraManager", FreshReinstancedNode->GetOwningPlayerCameraManager());

	{
		FBatch6RecordingReferenceCollector ReinstanceCollector;
		ReinstanceCollector.ReplaceFrom = OldRuntimeInst;
		ReinstanceCollector.ReplaceTo = FreshReinstancedNode.Get();
		Eval.AddReferencedObjects(ReinstanceCollector);
	}
	UTEST_EQUAL("Legacy evaluator RuntimeInstance replaced with fresh reinstanced node",
		LegacyEval->GetMutableUObjectNode(), static_cast<UComposableCameraCameraNodeBase*>(FreshReinstancedNode.Get()));

	CamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	(void)CamInst->TickCamera(0.016f);

	UTEST_EQUAL("Reinstanced node rebound RuntimeDataBlock on Tick",
		FreshReinstancedNode->GetRuntimeDataBlock(), Eval.OwnedRuntimeDataBlock.Get());
	UTEST_EQUAL("Reinstanced node rebound RuntimeNodeIndex on Tick",
		FreshReinstancedNode->GetRuntimeNodeIndex(), 1);
	UTEST_EQUAL("Reinstanced node rebound OwningEvaluator on Tick",
		FreshReinstancedNode->GetOwningEvaluator(), &Eval);
	UTEST_EQUAL("Reinstanced node rebound OwningPlayerCameraManager on Tick",
		FreshReinstancedNode->GetOwningPlayerCameraManager(), Scope.PCM.Get());
#endif

	return true;
}

// ============================================================================
// 6. [P0 #2] CameraNodeBase layout-hash invalidation: ComputeClassChainLayoutHash,
//    RevalidateInPlaceModifierOverrides, RevalidateLiveEditPropertyCaches, and
//    ResolveCachedSubobjectPins survive simulated FieldPathSerialNumber bumps.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6CameraNodeBaseLayoutHashInvalidationSafeTest,
	"ComposableCameraSystem.Batch6.Core.CameraNodeBaseLayoutHashInvalidationSafe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6CameraNodeBaseLayoutHashInvalidationSafeTest::RunTest(const FString& Parameters)
{
#if WITH_EDITORONLY_DATA
	UClass* ModNodeClass = UComposableCameraModifierTestNode::StaticClass();
	UClass* SubNodeClass = UComposableCameraBatch1SubobjectTestNode::StaticClass();
	UClass* SubObjClass = UComposableCameraTestBitfieldSubobject::StaticClass();

	const int32 OrigModSerial = ModNodeClass->FieldPathSerialNumber;
	const int32 OrigSubNodeSerial = SubNodeClass->FieldPathSerialNumber;
	const int32 OrigSubObjSerial = SubObjClass->FieldPathSerialNumber;
	ON_SCOPE_EXIT
	{
		ModNodeClass->FieldPathSerialNumber = OrigModSerial;
		SubNodeClass->FieldPathSerialNumber = OrigSubNodeSerial;
		SubObjClass->FieldPathSerialNumber = OrigSubObjSerial;
	};

	// 1. ComputeClassChainLayoutHash reacts to FieldPathSerialNumber bump.
	const uint64 HashBefore = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(ModNodeClass);
	++ModNodeClass->FieldPathSerialNumber;
	const uint64 HashAfter = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(ModNodeClass);
	UTEST_TRUE("ComputeClassChainLayoutHash produces non-zero hash", HashBefore != 0 && HashAfter != 0);
	UTEST_NOT_EQUAL("ComputeClassChainLayoutHash changes on FieldPathSerialNumber bump", HashBefore, HashAfter);

	// 2. InPlaceModifierPinOverrides + RevalidateInPlaceModifierOverrides survive serial bump.
	TStrongObjectPtr<UComposableCameraModifierTestNode> ModNode(
		NewObject<UComposableCameraModifierTestNode>(GetTransientPackage()));
	ModNode->FloatValue = 42.5f;
	const FProperty* FloatProp = ModNodeClass->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue));
	UTEST_NOT_NULL("FloatValue property found", FloatProp);
	ModNode->RegisterInPlaceModifierOverride(FloatProp, TEXT("FloatValue"));

	++ModNodeClass->FieldPathSerialNumber;
	// Lazy revalidation via GetInputPinValue + explicit call both succeed safely.
	const float ReadModVal = ModNode->GetInputPinValue<float>(TEXT("FloatValue"));
	UTEST_TRUE("GetInputPinValue revalidates InPlaceModifierPinOverrides and reads 42.5f",
		FMath::IsNearlyEqual(ReadModVal, 42.5f, 1e-4f));
	++ModNodeClass->FieldPathSerialNumber;
	ModNode->RevalidateInPlaceModifierOverrides();
	UTEST_TRUE("Explicit RevalidateInPlaceModifierOverrides preserves override read (42.5f)",
		FMath::IsNearlyEqual(ModNode->GetInputPinValue<float>(TEXT("FloatValue")), 42.5f, 1e-4f));

	// 3. LiveEditProperties / LiveEditPinProperties / LiveEditSubobjectPinPaths + SwapLiveEditValues
	//    survive both owning-node AND instanced-subobject FieldPathSerialNumber bumps.
#if WITH_EDITOR
	TStrongObjectPtr<UComposableCameraBatch1SubobjectTestNode> LiveNode(
		NewObject<UComposableCameraBatch1SubobjectTestNode>(GetTransientPackage()));
	LiveNode->OptionalOffsetZ = 10.f;
	LiveNode->bOverwritePosition = true;
	LiveNode->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(LiveNode.Get());
	LiveNode->SubConfig->Gain = 2.f;

	TStrongObjectPtr<UComposableCameraBatch1SubobjectTestNode> TrialValues(
		NewObject<UComposableCameraBatch1SubobjectTestNode>(GetTransientPackage()));
	TrialValues->OptionalOffsetZ = 55.f;
	TrialValues->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(TrialValues.Get());
	TrialValues->SubConfig->Gain = 9.f;

	FProperty* OffsetProp = SubNodeClass->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UComposableCameraBatch1SubobjectTestNode, OptionalOffsetZ));
	FProperty* SubConfigProp = SubNodeClass->FindPropertyByName(
		GET_MEMBER_NAME_CHECKED(UComposableCameraBatch1SubobjectTestNode, SubConfig));
	UTEST_NOT_NULL("OptionalOffsetZ property found", OffsetProp);
	UTEST_NOT_NULL("SubConfig property found", SubConfigProp);

	LiveNode->SetLiveEditProperty(OffsetProp, TrialValues.Get());
	LiveNode->SetLiveEditProperty(SubConfigProp, TrialValues.Get());

	// Bump BOTH node class and subobject class FieldPathSerialNumber to invalidate cached FProperty*s.
	++SubNodeClass->FieldPathSerialNumber;
	++SubObjClass->FieldPathSerialNumber;

	const float LiveOffsetRead = LiveNode->GetInputPinValue<float>(TEXT("OptionalOffsetZ"));
	const float LiveSubGainRead = LiveNode->GetInputPinValue<float>(TEXT("SubConfig.Gain"));
	UTEST_TRUE("GetInputPinValue revalidates LiveEdit top-level property (55.f)",
		FMath::IsNearlyEqual(LiveOffsetRead, 55.f, 1e-4f));
	UTEST_TRUE("GetInputPinValue revalidates LiveEdit subobject property path (9.f)",
		FMath::IsNearlyEqual(LiveSubGainRead, 9.f, 1e-4f));

	// Bump again before TickNode so SwapLiveEditValues() also hits the hash-mismatch revalidation path.
	++SubNodeClass->FieldPathSerialNumber;
	++SubObjClass->FieldPathSerialNumber;
	LiveNode->RevalidateLiveEditPropertyCaches();

	++SubNodeClass->FieldPathSerialNumber;
	FComposableCameraPose InPose;
	FComposableCameraPose OutPose;
	LiveNode->TickNode(0.016f, InPose, OutPose);
	UTEST_TRUE("TickNode with LiveEdit after serial bump evaluates trial values (55 * 9 = 495)",
		FMath::IsNearlyEqual(OutPose.Position.Z, 495.0, 1e-2));
	UTEST_TRUE("TickNode restored runtime OptionalOffsetZ (10.f) after swap-back",
		FMath::IsNearlyEqual(LiveNode->OptionalOffsetZ, 10.f, 1e-4f));
#endif

	// 4. CachedActiveSubobjectPinBindings survives subobject FieldPathSerialNumber bump in ResolveCachedSubobjectPins.
	TStrongObjectPtr<UComposableCameraBatch1SubobjectTestNode> CachedSubNode(
		NewObject<UComposableCameraBatch1SubobjectTestNode>(GetTransientPackage()));
	CachedSubNode->OptionalOffsetZ = 10.f;
	CachedSubNode->bOverwritePosition = true;
	CachedSubNode->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(CachedSubNode.Get());
	CachedSubNode->SubConfig->Gain = 2.f;

	FComposableCameraRuntimeDataBlock SubDB;
	const int32 GainOffset = 0;
	SubDB.Storage.SetNumZeroed(sizeof(float));
	SubDB.TotalSize = sizeof(float);
	SubDB.SlotShapes.Add(GainOffset, FComposableCameraRuntimeDataBlock::FSlotShape{ EComposableCameraPinType::Float, static_cast<int32>(sizeof(float)), nullptr });
	SubDB.DefaultValueOffsets.Add(FComposableCameraPinKey{ 0, TEXT("SubConfig.Gain") }, GainOffset);
	SubDB.WriteValue<float>(GainOffset, 7.f);

	CachedSubNode->SetRuntimeDataBlock(&SubDB, 0);
	CachedSubNode->Initialize(nullptr, nullptr);
	UTEST_TRUE("Initial AutoApplySubobjectPinValues applied Gain == 7.f",
		FMath::IsNearlyEqual(CachedSubNode->SubConfig->Gain, 7.f, 1e-4f));

	// Simulate subobject class recompile + update pin value; TickNode calls ResolveCachedSubobjectPins().
	++SubObjClass->FieldPathSerialNumber;
	SubDB.WriteValue<float>(GainOffset, 13.f);

	FComposableCameraPose SubInPose;
	FComposableCameraPose SubOutPose;
	CachedSubNode->TickNode(0.016f, SubInPose, SubOutPose);
	UTEST_TRUE("ResolveCachedSubobjectPins rebuilt after Subobject serial bump and applied Gain == 13.f",
		FMath::IsNearlyEqual(CachedSubNode->SubConfig->Gain, 13.f, 1e-4f));
	UTEST_TRUE("Node tick output reflects rebuilt subobject pin (10 * 13 = 130)",
		FMath::IsNearlyEqual(SubOutPose.Position.Z, 130.0, 1e-2));
#endif

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
