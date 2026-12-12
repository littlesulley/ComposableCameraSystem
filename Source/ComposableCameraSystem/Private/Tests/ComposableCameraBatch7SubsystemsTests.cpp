// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "CineCameraComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "LevelSequence.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "Math/ComposableCameraNoise.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrackInstance.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Nodes/ComposableCameraWaveShakeNode.h"
#include "StructUtils/StructView.h"
#include "Tests/ComposableCameraBatch6CoreTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"
#include "UObject/UnrealType.h"

namespace
{
	struct FBatch7SubsystemsWorldScope
	{
		UWorld* World = nullptr;

		FBatch7SubsystemsWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		~FBatch7SubsystemsWorldScope()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};

	class FBatch7ReferenceCollector final : public FReferenceCollector
	{
	public:
		TSet<const UObject*> Collected;

		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
		virtual void HandleObjectReference(
			UObject*& InObject,
			const UObject* /*InReferencingObject*/,
			const FProperty* /*InReferencingProperty*/) override
		{
			if (InObject)
			{
				Collected.Add(InObject);
			}
		}
	};
}

#if WITH_EDITOR
// ============================================================================
// 1. [P0-4] InstanceTrackInstance UDS PreChange clears cached Fields and guards
//    OnSubjectPropertyChanged + suppressed EvaluateFinalized against stale UAF
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7InstanceTrackUDSPreChangeTest,
	"ComposableCameraSystem.Batch7.Subsystems.InstanceTrackInstanceUDSPreChangeClearsCachedFields",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7InstanceTrackUDSPreChangeTest::RunTest(const FString& /*Parameters*/)
{
	FBatch7SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	AActor* SubjectActor = Scope.World->SpawnActor<AActor>();
	UTEST_TRUE("LSActor and SubjectActor spawned", LSActor && SubjectActor);

	UComposableCameraLevelSequenceComponent* Output =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LevelSequenceComponent exists", Output);

	TStrongObjectPtr<UCurveFloat> TestCurve(NewObject<UCurveFloat>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraWaveShakeNode* WaveNode =
		NewObject<UComposableCameraWaveShakeNode>(TypeAsset.Get());
	UComposableCameraCycle5ObjectParamNode* SubjectNode =
		NewObject<UComposableCameraCycle5ObjectParamNode>(TypeAsset.Get());
	TypeAsset->NodeTemplates = { WaveNode, SubjectNode };
	TypeAsset->NodePinOverrides.SetNum(2);
	TypeAsset->ExecutionOrder = { 0, 1 };
	TypeAsset->FullExecChain = {
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 },
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 1 }
	};
	{
		FComposableCameraExposedParameter ShakeZParam;
		ShakeZParam.ParameterName = TEXT("ShakeZ");
		ShakeZParam.PinType = EComposableCameraPinType::Struct;
		ShakeZParam.StructType = FComposableCameraWaveAxisConfig::StaticStruct();
		ShakeZParam.TargetNodeIndex = 0;
		ShakeZParam.TargetPinName = TEXT("LocationZ");
		TypeAsset->ExposedParameters.Add(ShakeZParam);

		FComposableCameraExposedParameter CurveParam;
		CurveParam.ParameterName = TEXT("CurveAsset");
		CurveParam.PinType = EComposableCameraPinType::Object;
		CurveParam.TargetNodeIndex = 1;
		CurveParam.TargetPinName = TEXT("CurveAsset");
		TypeAsset->ExposedParameters.Add(CurveParam);

		FComposableCameraExposedParameter SubjectParam;
		SubjectParam.ParameterName = TEXT("SubjectActor");
		SubjectParam.PinType = EComposableCameraPinType::Actor;
		SubjectParam.TargetNodeIndex = 1;
		SubjectParam.TargetPinName = TEXT("SubjectActor");
		TypeAsset->ExposedParameters.Add(SubjectParam);
	}
	TypeAsset->Build(false);

	TStrongObjectPtr<ULevelSequence> Sequence(NewObject<ULevelSequence>(GetTransientPackage()));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);
	Scene->SetDisplayRate(FFrameRate(30, 1));
	Scene->SetTickResolutionDirectly(FFrameRate(30, 1));
	Scene->SetPlaybackRange(0, 120);

	const FGuid OutputBindingGuid = Scene->AddPossessable(TEXT("LSOutput"), AComposableCameraLevelSequenceActor::StaticClass());
	Sequence->BindPossessableObject(OutputBindingGuid, *LSActor, Scope.World);
	const FGuid SubjectBindingGuid = Scene->AddPossessable(TEXT("Subject"), AActor::StaticClass());
	Sequence->BindPossessableObject(SubjectBindingGuid, *SubjectActor, Scope.World);

	UMovieSceneComposableCameraInstanceTrack* Track =
		Scene->AddTrack<UMovieSceneComposableCameraInstanceTrack>(OutputBindingGuid);
	UTEST_TRUE("InstanceTrack and InstanceData created", Track && Track->Instance);
	Track->OutputBinding = UE::MovieScene::FRelativeObjectBindingID(OutputBindingGuid);
	Output->bCameraInstanceDriven = true;
	Output->CameraInstanceOwner = Track;

	Track->Instance->InitializeFromType(TypeAsset.Get());
	UTEST_EQUAL("CurveAsset stored in Parameters bag",
		Track->Instance->Camera.Parameters.SetValueObject(TEXT("CurveAsset"), TestCurve.Get()),
		EPropertyBagResult::Success);

	for (FComposableCameraInstanceBinding& Slot : Track->Instance->Subjects)
	{
		if (Slot.Input == TEXT("Parameters.SubjectActor"))
		{
			Slot.Binding = UE::MovieScene::FRelativeObjectBindingID(SubjectBindingGuid);
		}
	}

	// SectionA [0, 120) is transiently suppressed by overlapping SectionB [30, 60).
	UMovieSceneSection* SectionA = Track->CreateNewSection();
	SectionA->SetRange(TRange<FFrameNumber>(0, 120));
	Track->AddSection(*SectionA);

	UMovieSceneSection* SectionB = Track->CreateNewSection();
	SectionB->SetRange(TRange<FFrameNumber>(30, 60));
	SectionB->SetRowIndex(1);
	Track->AddSection(*SectionB);

	ALevelSequenceActor* OutSeqActor = nullptr;
	ULevelSequencePlayer* Player = ULevelSequencePlayer::CreateLevelSequencePlayer(
		Scope.World, Sequence.Get(), FMovieSceneSequencePlaybackSettings(), OutSeqActor);
	UTEST_NOT_NULL("LevelSequencePlayer created", Player);

	ON_SCOPE_EXIT
	{
		if (Player)
		{
			Player->Stop();
		}
	};

	auto FindTrackInstanceForSection = [&](const UMovieSceneSection* TargetSection) -> UMovieSceneComposableCameraInstanceTrackInstance*
	{
		for (TObjectIterator<UMovieSceneComposableCameraInstanceTrackInstance> It; It; ++It)
		{
			if (!IsValid(*It) || It->IsTemplate())
			{
				continue;
			}
			for (const FComposableCameraInstanceEvaluation& Eval : It->Evaluations)
			{
				if (Eval.Input.Section == TargetSection)
				{
					return *It;
				}
			}
		}
		return nullptr;
	};

	auto FindEvaluationForSection = [](UMovieSceneComposableCameraInstanceTrackInstance* Inst, const UMovieSceneSection* TargetSection)
		-> FComposableCameraInstanceEvaluation*
	{
		if (!Inst)
		{
			return nullptr;
		}
		for (FComposableCameraInstanceEvaluation& Eval : Inst->Evaluations)
		{
			if (Eval.Input.Section == TargetSection)
			{
				return &Eval;
			}
		}
		return nullptr;
	};

	// Frame 10: SectionA evaluates and populates Evaluations[].Fields / Defaults / ActorTransforms.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(10)), EUpdatePositionMethod::Jump));
	UTEST_TRUE("Frame 10 evaluates SubjectActor (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	UMovieSceneComposableCameraInstanceTrackInstance* TrackInstance = FindTrackInstanceForSection(SectionA);
	UTEST_NOT_NULL("Live TrackInstance found for SectionA", TrackInstance);
	FComposableCameraInstanceEvaluation* EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry found for SectionA", EvalA);
	UTEST_TRUE("SectionA Fields populated before PreChange", EvalA->Fields.Num() > 0);
	UTEST_TRUE("SectionA Defaults populated before PreChange", EvalA->Defaults.Num() > 0);
	UTEST_TRUE("SectionA ActorTransforms populated before PreChange", EvalA->ActorTransforms.Num() > 0);
	UTEST_TRUE("SectionA SourceSignature valid before PreChange", EvalA->SourceSignature.IsValid());
	UTEST_FALSE("SectionA bReset cleared after evaluation", EvalA->bReset);

	// Positive control: when interface is current, SubjectActor property change sets bReset = true.
	FPropertyChangedEvent DummyPropEvent(nullptr, EPropertyChangeType::ValueSet);
	FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(SubjectActor, DummyPropEvent);
	UTEST_TRUE("Current Evaluation reacts to SubjectActor property edit", EvalA->bReset);

	// Re-evaluate Frame 12 so bReset returns to false before PreChange.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(12)), EUpdatePositionMethod::Jump));
	EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry valid after Frame 12", EvalA);
	UTEST_FALSE("SectionA bReset cleared at Frame 12", EvalA->bReset);

	// Part A: NotifyCameraInstanceTrackInstancesUserDefinedStructPreChange clears cached fields & bags.
	UE::ComposableCameras::NotifyCameraInstanceTrackInstancesUserDefinedStructPreChange(
		FComposableCameraWaveAxisConfig::StaticStruct());

	EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry still present after PreChange", EvalA);
	UTEST_EQUAL("PreChange clears Evaluation.Fields", EvalA->Fields.Num(), 0);
	UTEST_EQUAL("PreChange clears Evaluation.Defaults", EvalA->Defaults.Num(), 0);
	UTEST_EQUAL("PreChange clears Evaluation.ActorTransforms", EvalA->ActorTransforms.Num(), 0);
	UTEST_FALSE("PreChange invalidates Evaluation.SourceSignature", EvalA->SourceSignature.IsValid());
	UTEST_TRUE("PreChange marks Evaluation.bReset = true", EvalA->bReset);

	// Safe OnSubjectPropertyChanged immediately after PreChange (no crash / UAF).
	FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(SubjectActor, DummyPropEvent);

	// Frame 15: TrackInstance cleanly rebuilds cached Fields from Track->Instance.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(15)), EUpdatePositionMethod::Jump));
	EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry valid at Frame 15", EvalA);
	UTEST_TRUE("Frame 15 rebuilds Evaluation.Fields after PreChange", EvalA->Fields.Num() > 0);
	UTEST_FALSE("Frame 15 clears bReset", EvalA->bReset);
	UTEST_TRUE("Frame 15 restores CurveAsset (X == 777)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, 777.0, 1e-2));
	UTEST_TRUE("Frame 15 restores SubjectActor (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	// Part B: Bump TypeAsset revision without clearing Fields first -> IsTypeInterfaceCurrent() becomes false.
	// Both OnSubjectPropertyChanged and suppressed EvaluateFinalized() must refuse to dereference stale Fields!
	TypeAsset->InvalidateCompiledLayoutForStructChange();
	UTEST_FALSE("SectionA Values reports !IsTypeInterfaceCurrent() after revision bump",
		EvalA->Values->IsTypeInterfaceCurrent());

	FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(SubjectActor, DummyPropEvent);
	UTEST_FALSE("OnSubjectPropertyChanged skips stale Evaluation without touching Fields (bReset stays false)",
		EvalA->bReset);

	// Frame 40: SectionB suppresses SectionA while SectionA's Values is stale.
	// EvaluateFinalized() must take the safe reset branch instead of calling ClearEvaluationObjectRefs on stale Fields.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(40)), EUpdatePositionMethod::Jump));
	EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry valid at Frame 40", EvalA);
	UTEST_EQUAL("Suppressed stale Evaluation clears Fields instead of dereferencing", EvalA->Fields.Num(), 0);
	UTEST_EQUAL("Suppressed stale Evaluation clears Defaults", EvalA->Defaults.Num(), 0);
	UTEST_EQUAL("Suppressed stale Evaluation clears ActorTransforms", EvalA->ActorTransforms.Num(), 0);
	UTEST_FALSE("Suppressed stale Evaluation invalidates SourceSignature", EvalA->SourceSignature.IsValid());
	UTEST_FALSE("Suppressed stale Evaluation resets Parameters bag", EvalA->Values->Camera.Parameters.IsValid());
	UTEST_FALSE("Suppressed stale Evaluation resets Variables bag", EvalA->Values->Camera.Variables.IsValid());
	UTEST_TRUE("Suppressed stale Evaluation sets bReset = true", EvalA->bReset);
	UTEST_TRUE("Active SectionB at Frame 40 evaluates cleanly (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	// Frame 80: SectionB exits, SectionA resumes cleanly by rebuilding from Track->Instance.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(80)), EUpdatePositionMethod::Jump));
	EvalA = FindEvaluationForSection(TrackInstance, SectionA);
	UTEST_NOT_NULL("Evaluation entry valid at Frame 80", EvalA);
	UTEST_TRUE("Frame 80 rebuilds SectionA Fields cleanly", EvalA->Fields.Num() > 0);
	UTEST_TRUE("Frame 80 restores TypeInterface current state", EvalA->Values->IsTypeInterfaceCurrent());
	UTEST_TRUE("Frame 80 preserves CurveAsset (X == 777)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, 777.0, 1e-2));
	UTEST_TRUE("Frame 80 resolves SubjectActor (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	return true;
}

// ============================================================================
// 2. [P0-5] LevelSequenceComponent::HandleUserDefinedStructPreChange reaches
//    child SubGraph evaluators with unexposed Struct slots (NodePinOverrides)
//    while leaving unrelated evaluators intact.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7LevelSequenceSubGraphUDSPreChangeTest,
	"ComposableCameraSystem.Batch7.Subsystems.LevelSequenceComponentUDSPreChangeReachesChildSubGraphUnexposedPin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7LevelSequenceSubGraphUDSPreChangeTest::RunTest(const FString& /*Parameters*/)
{
	UTEST_FALSE("FComposableCameraWaveAxisConfig uses typed StructSlots (non-POD)",
		IsBytewiseSafeStruct(FComposableCameraWaveAxisConfig::StaticStruct()));

	FBatch7SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	UTEST_NOT_NULL("LSActor spawned", LSActor);

	UComposableCameraLevelSequenceComponent* Output =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LevelSequenceComponent exists", Output);
	Output->bCameraInstanceDriven = true;

	// Build ChildSubGraph with NO ExposedParameters, NO ExposedVariables, and NO InternalVariables.
	// Its WaveShakeNode holds an unexposed NodePinOverrides default of FComposableCameraWaveAxisConfig
	// on LocationZ, creating a StructSlot EXCLUSIVELY inside ChildEvaluator's OwnedRuntimeDataBlock.
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildSubGraph(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraWaveShakeNode* ChildWaveNode =
		NewObject<UComposableCameraWaveShakeNode>(ChildSubGraph.Get());
	ChildWaveNode->PlaySpace = EComposableCameraNoisePlaySpace::World;
	ChildWaveNode->Waveform = EComposableCameraNoiseWaveform::Sine;
	ChildWaveNode->LocationX.bEnabled = false;
	ChildWaveNode->LocationY.bEnabled = false;
	ChildWaveNode->LocationZ.bEnabled = false; // Enabled only via unexposed NodePinOverrides!
	ChildWaveNode->RotationPitch.bEnabled = false;
	ChildWaveNode->RotationYaw.bEnabled = false;
	ChildWaveNode->RotationRoll.bEnabled = false;
	ChildWaveNode->FOV.bEnabled = false;

	ChildSubGraph->NodeTemplates = { ChildWaveNode };
	ChildSubGraph->NodePinOverrides.SetNum(1);
	{
		FComposableCameraWaveAxisConfig OverrideCfg;
		OverrideCfg.bEnabled = true;
		OverrideCfg.Amplitude = 50.f;
		OverrideCfg.Frequency = 1.f;
		OverrideCfg.InitialPhase = EComposableCameraWaveInitialPhase::CustomDegrees;
		OverrideCfg.PhaseOffsetDegrees = 90.f;

		FString OverrideText;
		const FComposableCameraWaveAxisConfig DefaultCfg;
		FComposableCameraWaveAxisConfig::StaticStruct()->ExportText(
			OverrideText, &OverrideCfg, &DefaultCfg, nullptr, PPF_None, nullptr);

		FComposableCameraPinOverride PinOverride;
		PinOverride.PinName = TEXT("LocationZ");
		PinOverride.bHasDefaultOverride = true;
		PinOverride.DefaultValueOverride = OverrideText;
		ChildSubGraph->NodePinOverrides[0].Overrides.Add(PinOverride);
	}
	ChildSubGraph->ExecutionOrder = { 0 };
	ChildSubGraph->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	ChildSubGraph->Build(false);
	UTEST_TRUE("ChildSubGraph has zero ExposedParameters/ExposedVariables/InternalVariables",
		ChildSubGraph->ExposedParameters.IsEmpty()
		&& ChildSubGraph->ExposedVariables.IsEmpty()
		&& ChildSubGraph->InternalVariables.IsEmpty());

	// Parent TypeAsset wraps ChildSubGraph via SubGraphNode and also has zero exposed/internal vars.
	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* SubNode =
		NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubNode->SubGraphAsset = ChildSubGraph.Get();
	ParentAsset->NodeTemplates = { SubNode };
	ParentAsset->NodePinOverrides.SetNum(1);
	ParentAsset->ExecutionOrder = { 0 };
	ParentAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	ParentAsset->Build(false);

	TStrongObjectPtr<UComposableCameraInstanceData> Values(
		NewObject<UComposableCameraInstanceData>(GetTransientPackage()));
	Values->InitializeFromType(ParentAsset.Get());

	Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/false);
	FComposableCameraEvaluator* InitialEval = Output->GetInternalEvaluator();
	UTEST_NOT_NULL("InternalEvaluator constructed for ParentAsset", InitialEval);
	UTEST_TRUE("Parent evaluator's own DataBlock has no StructSlots (struct lives only in ChildSubGraph)",
		InitialEval->OwnedRuntimeDataBlock && InitialEval->OwnedRuntimeDataBlock->StructSlots.IsEmpty());
	UTEST_TRUE("ChildSubGraph unexposed LocationZ NodePinOverride evaluated (Z == 50)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Z, 50.0, 1e-2));

	// Also attach a SequencerPatchOverlay wrapping the same ChildSubGraph with unexposed struct slot.
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* PatchSubNode =
		NewObject<UComposableCameraSubGraphNode>(PatchAsset.Get());
	PatchSubNode->SubGraphAsset = ChildSubGraph.Get();
	PatchAsset->NodeTemplates = { PatchSubNode };
	PatchAsset->NodePinOverrides.SetNum(1);
	PatchAsset->ExecutionOrder = { 0 };
	PatchAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	PatchAsset->Build(false);

	TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> PatchSection(
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage()));
	PatchSection->PatchAsset = PatchAsset.Get();
	Output->SetSequencerPatchOverlay(PatchSection.Get(), FComposableCameraParameterBlock{}, 1.f);

	FComposableCameraSequencerPatchOverlay* Overlay = Output->SequencerPatchOverlays.Find(PatchSection.Get());
	UTEST_TRUE("Patch overlay evaluator created", Overlay && Overlay->Evaluator.IsValid());
	FComposableCameraEvaluator* InitialOverlayEval = Overlay->Evaluator.Get();
	UTEST_TRUE("Patch parent evaluator's own DataBlock has no StructSlots",
		InitialOverlayEval->OwnedRuntimeDataBlock && InitialOverlayEval->OwnedRuntimeDataBlock->StructSlots.IsEmpty());

	// 1. Unrelated struct change MUST leave both InternalEvaluator and Patch overlay evaluator alive.
	Output->HandleUserDefinedStructPreChange(FComposableCameraPerlinAxisConfig::StaticStruct());
	UTEST_EQUAL("Unrelated struct leaves InternalEvaluator alive",
		Output->GetInternalEvaluator(), InitialEval);
	Overlay = Output->SequencerPatchOverlays.Find(PatchSection.Get());
	UTEST_TRUE("Unrelated struct leaves Patch overlay evaluator alive",
		Overlay && Overlay->Evaluator.Get() == InitialOverlayEval);

	// 2. Matching struct living ONLY inside child SubGraph unexposed pin MUST reset & release both!
	Output->HandleUserDefinedStructPreChange(FComposableCameraWaveAxisConfig::StaticStruct());
	UTEST_NULL("Matching child-SubGraph unexposed struct releases InternalEvaluator",
		Output->GetInternalEvaluator());
	Overlay = Output->SequencerPatchOverlays.Find(PatchSection.Get());
	UTEST_TRUE("Matching child-SubGraph unexposed struct releases Patch overlay evaluator",
		Overlay && !Overlay->Evaluator.IsValid() && !Overlay->BuiltPatchAsset.IsValid() && Overlay->BuiltRevision == 0);

	Output->ReleaseCameraInstance();
	return true;
}
#endif // WITH_EDITOR

// ============================================================================
// 3. [P1-4] UComposableCameraInstanceData::ApplyInputs() does not pin Frame-0
//    bResetEveryFrame Object / Actor / Struct refs inside LastAppliedInstanceVariables
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7InstanceInputsNoResetEveryFramePinTest,
	"ComposableCameraSystem.Batch7.Subsystems.InstanceDataApplyInputsDoesNotPinResetEveryFrameObjectInSnapshot",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7InstanceInputsNoResetEveryFramePinTest::RunTest(const FString& /*Parameters*/)
{
	FBatch7SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AActor* Actor0 = Scope.World->SpawnActor<AActor>();
	AActor* Actor1 = Scope.World->SpawnActor<AActor>();
	UTEST_TRUE("Actors spawned", Actor0 && Actor1);

	TStrongObjectPtr<UObject> Obj0(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TStrongObjectPtr<UObject> Obj1(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TStrongObjectPtr<UObject> Embedded0(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TStrongObjectPtr<UObject> Embedded1(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));

	// TypeAsset with 1 persistent Float + 3 bResetEveryFrame vars (Object, Actor, non-POD Struct with UObject ref).
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	TypeAsset->NodeTemplates = { FovNode };
	TypeAsset->NodePinOverrides.SetNum(1);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	{
		FComposableCameraInternalVariable& PersistentFloat = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		PersistentFloat.VariableName = TEXT("PersistentGain");
		PersistentFloat.VariableType = EComposableCameraPinType::Float;
		PersistentFloat.InitialValueString = TEXT("1");
		PersistentFloat.bResetEveryFrame = false;

		FComposableCameraInternalVariable& ResetObj = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		ResetObj.VariableName = TEXT("TransientObj");
		ResetObj.VariableType = EComposableCameraPinType::Object;
		ResetObj.bResetEveryFrame = true;

		FComposableCameraInternalVariable& ResetActor = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		ResetActor.VariableName = TEXT("TransientActor");
		ResetActor.VariableType = EComposableCameraPinType::Actor;
		ResetActor.bResetEveryFrame = true;

		FComposableCameraInternalVariable& ResetStruct = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		ResetStruct.VariableName = TEXT("TransientStruct");
		ResetStruct.VariableType = EComposableCameraPinType::Struct;
		ResetStruct.StructType = FComposableCameraBatch6NonPodStruct::StaticStruct();
		ResetStruct.bResetEveryFrame = true;
	}
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstanceData> InstanceData(
		NewObject<UComposableCameraInstanceData>(GetTransientPackage()));
	InstanceData->InitializeFromType(TypeAsset.Get());

	// --- Part A: Direct ApplyInputs + FInstancedPropertyBag snapshot verification ---
	{
		FComposableCameraRuntimeDataBlock Block;
		TypeAsset->InstantiateCompiledDataBlock(Block, FComposableCameraParameterBlock{});

		FInstancedPropertyBag LastApplied;

		// Frame 0: apply PersistentGain=10 + Obj0/Actor0/Embedded0.
		FComposableCameraBatch6NonPodStruct Payload0;
		Payload0.Label = TEXT("Frame0");
		Payload0.EmbeddedRef = Embedded0.Get();

		UTEST_EQUAL("Set Frame-0 PersistentGain",
			InstanceData->Camera.Variables.SetValueFloat(TEXT("PersistentGain"), 10.f),
			EPropertyBagResult::Success);
		UTEST_EQUAL("Set Frame-0 TransientObj",
			InstanceData->Camera.Variables.SetValueObject(TEXT("TransientObj"), Obj0.Get()),
			EPropertyBagResult::Success);
		UTEST_EQUAL("Set Frame-0 TransientActor",
			InstanceData->Camera.Variables.SetValueObject(TEXT("TransientActor"), Actor0),
			EPropertyBagResult::Success);
		UTEST_EQUAL("Set Frame-0 TransientStruct",
			InstanceData->Camera.Variables.SetValueStruct(TEXT("TransientStruct"), FConstStructView::Make(Payload0)),
			EPropertyBagResult::Success);

		InstanceData->ApplyInputs(Block, /*bApplyPersistentVariables=*/true, &LastApplied);

		UTEST_TRUE("Frame 0 applied PersistentGain == 10",
			FMath::IsNearlyEqual(Block.ReadInternalVariable<float>(TEXT("PersistentGain")), 10.f, 1e-3f));
		UTEST_EQUAL("Frame 0 applied TransientObj == Obj0",
			Block.ReadInternalVariable<UObject*>(TEXT("TransientObj")), Obj0.Get());
		UTEST_EQUAL("Frame 0 applied TransientActor == Actor0",
			Block.ReadInternalVariable<AActor*>(TEXT("TransientActor")), Actor0);
		UTEST_EQUAL("Frame 0 applied TransientStruct.EmbeddedRef == Embedded0",
			Block.ReadInternalVariable<FComposableCameraBatch6NonPodStruct>(TEXT("TransientStruct")).EmbeddedRef.Get(),
			Embedded0.Get());

		{
			FBatch7ReferenceCollector Frame0SnapCollector;
			LastApplied.AddStructReferencedObjects(Frame0SnapCollector);
			UTEST_FALSE("Frame-0 snapshot does NOT pin bResetEveryFrame Obj0",
				Frame0SnapCollector.Collected.Contains(Obj0.Get()));
			UTEST_FALSE("Frame-0 snapshot does NOT pin bResetEveryFrame Actor0",
				Frame0SnapCollector.Collected.Contains(Actor0));
			UTEST_FALSE("Frame-0 snapshot does NOT pin bResetEveryFrame struct Embedded0",
				Frame0SnapCollector.Collected.Contains(Embedded0.Get()));
		}

		// Frame 1: runtime graph mutates PersistentGain=77; bag keeps PersistentGain=10 and swaps to Obj1/Actor1/Embedded1.
		Block.WriteInternalVariable<float>(TEXT("PersistentGain"), 77.f);
		FComposableCameraBatch6NonPodStruct Payload1;
		Payload1.Label = TEXT("Frame1");
		Payload1.EmbeddedRef = Embedded1.Get();

		UTEST_EQUAL("Set Frame-1 TransientObj",
			InstanceData->Camera.Variables.SetValueObject(TEXT("TransientObj"), Obj1.Get()),
			EPropertyBagResult::Success);
		UTEST_EQUAL("Set Frame-1 TransientActor",
			InstanceData->Camera.Variables.SetValueObject(TEXT("TransientActor"), Actor1),
			EPropertyBagResult::Success);
		UTEST_EQUAL("Set Frame-1 TransientStruct",
			InstanceData->Camera.Variables.SetValueStruct(TEXT("TransientStruct"), FConstStructView::Make(Payload1)),
			EPropertyBagResult::Success);

		InstanceData->ApplyInputs(Block, /*bApplyPersistentVariables=*/false, &LastApplied);

		UTEST_TRUE("Frame 1 preserves runtime mutation on unchanged persistent variable (77)",
			FMath::IsNearlyEqual(Block.ReadInternalVariable<float>(TEXT("PersistentGain")), 77.f, 1e-3f));
		UTEST_EQUAL("Frame 1 updates TransientObj == Obj1",
			Block.ReadInternalVariable<UObject*>(TEXT("TransientObj")), Obj1.Get());
		UTEST_EQUAL("Frame 1 updates TransientActor == Actor1",
			Block.ReadInternalVariable<AActor*>(TEXT("TransientActor")), Actor1);
		UTEST_EQUAL("Frame 1 updates TransientStruct.EmbeddedRef == Embedded1",
			Block.ReadInternalVariable<FComposableCameraBatch6NonPodStruct>(TEXT("TransientStruct")).EmbeddedRef.Get(),
			Embedded1.Get());

		FBatch7ReferenceCollector Frame1SnapCollector;
		LastApplied.AddStructReferencedObjects(Frame1SnapCollector);
		UTEST_FALSE("Frame-1 snapshot does NOT reference Obj0", Frame1SnapCollector.Collected.Contains(Obj0.Get()));
		UTEST_FALSE("Frame-1 snapshot does NOT reference Actor0", Frame1SnapCollector.Collected.Contains(Actor0));
		UTEST_FALSE("Frame-1 snapshot does NOT reference Embedded0", Frame1SnapCollector.Collected.Contains(Embedded0.Get()));
		UTEST_FALSE("Frame-1 snapshot does NOT reference Obj1", Frame1SnapCollector.Collected.Contains(Obj1.Get()));
		UTEST_FALSE("Frame-1 snapshot does NOT reference Actor1", Frame1SnapCollector.Collected.Contains(Actor1));
		UTEST_FALSE("Frame-1 snapshot does NOT reference Embedded1", Frame1SnapCollector.Collected.Contains(Embedded1.Get()));

		FBatch7ReferenceCollector BlockCollector;
		Block.AddReferencedObjects(BlockCollector);
		UTEST_TRUE("DataBlock ARO references current Obj1", BlockCollector.Collected.Contains(Obj1.Get()));
		UTEST_TRUE("DataBlock ARO references current Actor1", BlockCollector.Collected.Contains(Actor1));
		UTEST_TRUE("DataBlock ARO references current Embedded1", BlockCollector.Collected.Contains(Embedded1.Get()));
		UTEST_FALSE("DataBlock ARO does NOT retain Frame-0 Obj0", BlockCollector.Collected.Contains(Obj0.Get()));
		UTEST_FALSE("DataBlock ARO does NOT retain Frame-0 Actor0", BlockCollector.Collected.Contains(Actor0));
		UTEST_FALSE("DataBlock ARO does NOT retain Frame-0 Embedded0", BlockCollector.Collected.Contains(Embedded0.Get()));
	}

	// --- Part B: End-to-end LevelSequenceComponent + real Garbage Collection verification ---
	{
		AComposableCameraLevelSequenceActor* LSActor =
			Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
		UTEST_NOT_NULL("LSActor spawned for GC test", LSActor);

		UComposableCameraLevelSequenceComponent* Output =
			LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
		UTEST_NOT_NULL("LevelSequenceComponent exists for GC test", Output);
		Output->bCameraInstanceDriven = true;

		UObject* EphemeralFrame0Obj = NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage());
		UObject* EphemeralFrame0Embedded = NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage());
		TWeakObjectPtr<UObject> WeakFrame0Obj(EphemeralFrame0Obj);
		TWeakObjectPtr<UObject> WeakFrame0Embedded(EphemeralFrame0Embedded);

		FComposableCameraBatch6NonPodStruct EphemeralPayload0;
		EphemeralPayload0.Label = TEXT("Ephemeral0");
		EphemeralPayload0.EmbeddedRef = EphemeralFrame0Embedded;

		InstanceData->Camera.Variables.SetValueFloat(TEXT("PersistentGain"), 10.f);
		InstanceData->Camera.Variables.SetValueObject(TEXT("TransientObj"), EphemeralFrame0Obj);
		InstanceData->Camera.Variables.SetValueObject(TEXT("TransientActor"), Actor0);
		InstanceData->Camera.Variables.SetValueStruct(TEXT("TransientStruct"), FConstStructView::Make(EphemeralPayload0));

		// Frame 0: populates Output->LastAppliedInstanceVariables.
		Output->EvaluateCameraInstance(*InstanceData.Get(), 0.016f, /*bReset=*/false);
		UTEST_NOT_NULL("InternalEvaluator created for GC test", Output->GetInternalEvaluator());

		// Frame 1: swaps all bResetEveryFrame refs to Obj1/Actor1/Embedded1.
		FComposableCameraBatch6NonPodStruct Payload1;
		Payload1.Label = TEXT("Frame1GC");
		Payload1.EmbeddedRef = Embedded1.Get();

		InstanceData->Camera.Variables.SetValueObject(TEXT("TransientObj"), Obj1.Get());
		InstanceData->Camera.Variables.SetValueObject(TEXT("TransientActor"), Actor1);
		InstanceData->Camera.Variables.SetValueStruct(TEXT("TransientStruct"), FConstStructView::Make(Payload1));

		Output->EvaluateCameraInstance(*InstanceData.Get(), 0.016f, /*bReset=*/false);

		FBatch7ReferenceCollector SnapshotCollector;
		Output->LastAppliedInstanceVariables.AddStructReferencedObjects(SnapshotCollector);
		UTEST_FALSE("LastAppliedInstanceVariables ARO does NOT pin Frame-0 EphemeralFrame0Obj",
			SnapshotCollector.Collected.Contains(EphemeralFrame0Obj));
		UTEST_FALSE("LastAppliedInstanceVariables ARO does NOT pin Frame-0 Actor0",
			SnapshotCollector.Collected.Contains(Actor0));
		UTEST_FALSE("LastAppliedInstanceVariables ARO does NOT pin Frame-0 EphemeralFrame0Embedded",
			SnapshotCollector.Collected.Contains(EphemeralFrame0Embedded));

		FBatch7ReferenceCollector ComponentCollector;
		UComposableCameraLevelSequenceComponent::AddReferencedObjects(Output, ComponentCollector);
		UTEST_TRUE("Component ARO references current Obj1", ComponentCollector.Collected.Contains(Obj1.Get()));
		UTEST_FALSE("Component ARO does NOT reference Frame-0 EphemeralFrame0Obj",
			ComponentCollector.Collected.Contains(EphemeralFrame0Obj));
		UTEST_FALSE("Component ARO does NOT reference Frame-0 EphemeralFrame0Embedded",
			ComponentCollector.Collected.Contains(EphemeralFrame0Embedded));

		EphemeralPayload0.EmbeddedRef = nullptr;
		EphemeralFrame0Obj = nullptr;
		EphemeralFrame0Embedded = nullptr;
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		UTEST_FALSE("Frame-0 bResetEveryFrame Object collected by GC (not pinned in LastAppliedInstanceVariables)",
			WeakFrame0Obj.IsValid());
		UTEST_FALSE("Frame-0 bResetEveryFrame Struct embedded Object collected by GC",
			WeakFrame0Embedded.IsValid());

		Output->ReleaseCameraInstance();
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
