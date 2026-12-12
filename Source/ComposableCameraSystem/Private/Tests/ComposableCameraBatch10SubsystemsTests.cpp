// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "CanvasTypes.h"
#include "CineCameraComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraShotZoneOverlay.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Math/ComposableCameraNoise.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "MovieScene/MovieSceneComposableCameraPatchTrackInstance.h"
#include "Nodes/ComposableCameraCompositionFramingNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "SceneView.h"
#include "ShowFlags.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/StructView.h"
#include "UObject/GCObject.h"
#include "UObject/StrongObjectPtr.h"
#include "Utils/ComposableCameraProjectSettings.h"
#include <limits>

namespace ComposableCameraBatch10SubsystemsTestsPrivate
{
	struct FBatch10WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch10WorldScope(bool bSpawnPlayerAndPCM = false)
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = TArray<FName>{ TEXT("Gameplay") };

			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();

				if (bSpawnPlayerAndPCM)
				{
					PC = World->SpawnActor<APlayerController>();
					PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
					if (PC && PCM)
					{
						PCM->bUseClientSideCameraUpdates = false;
						PC->PlayerCameraManager = PCM;
						PCM->InitializeFor(PC);
					}
				}
			}
		}

		virtual ~FBatch10WorldScope() override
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
			return TEXT("FBatch10WorldScope");
		}
	};

	class FBatch10ReferenceCollector final : public FReferenceCollector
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

	static void AddRuntimeQuad(
		FComposableCameraMeshSurfaceRuntimeData& Data,
		int32 LayerIndex,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z)
	{
		const int32 Base = Data.Vertices.Num();
		Data.Vertices.Append({
			FVector3f(MinX, MinY, Z),
			FVector3f(MaxX, MinY, Z),
			FVector3f(MaxX, MaxY, Z),
			FVector3f(MinX, MaxY, Z)
		});
		Data.Indices.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
		Data.TriangleLayerIndices.Append({ LayerIndex, LayerIndex });
	}

#if WITH_EDITORONLY_DATA
	static void AddAuthoringQuad(
		FComposableCameraMeshSurfaceAuthoringData& Source,
		const FGuid& LayerId,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z)
	{
		const int32 Base = Source.Vertices.Num();
		Source.Vertices.Append({
			FVector3f(MinX, MinY, Z),
			FVector3f(MaxX, MinY, Z),
			FVector3f(MaxX, MaxY, Z),
			FVector3f(MinX, MaxY, Z)
		});
		Source.Indices.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
		Source.TriangleLayerIds.Append({ LayerId, LayerId });
	}
#endif
}

// ============================================================================
// 1. [P1] TWeakObjectPtr KeyFuncs / FOverlayInputKey prevent wrong-entry
//    eviction when multiple sections/components are marked garbage
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10WeakObjectPtrKeyFuncsTest,
	"ComposableCameraSystem.Batch10.Subsystems.WeakObjectPtrKeyFuncsPreventWrongEvictionOnGarbageSections",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10WeakObjectPtrKeyFuncsTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10SubsystemsTestsPrivate;

	FBatch10WorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World.Get());

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	UTEST_NOT_NULL("LSActor spawned", LSActor);

	UComposableCameraLevelSequenceComponent* LSComp =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LevelSequenceComponent exists", LSComp);

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(PatchAsset.Get());
	PatchAsset->NodeTemplates = { FovNode };
	PatchAsset->NodePinOverrides.SetNum(1);
	PatchAsset->ExecutionOrder = { 0 };
	PatchAsset->FullExecChain = {
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 }
	};
#if WITH_EDITOR
	PatchAsset->Build(false);
#endif

	// Register 2 overlays (Num == 2 < 4 -> single hash bucket in TMap) so a broken
	// operator== (Get() == Get()) would collide and evict S2 instead of S1.
	UMovieSceneComposableCameraPatchSection* S1 =
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage());
	UMovieSceneComposableCameraPatchSection* S2 =
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage());
	S1->PatchAsset = PatchAsset.Get();
	S2->PatchAsset = PatchAsset.Get();

	const TWeakObjectPtr<UMovieSceneComposableCameraPatchSection> Key1(S1);
	const TWeakObjectPtr<UMovieSceneComposableCameraPatchSection> Key2(S2);

	LSComp->SetSequencerPatchOverlay(S1, FComposableCameraParameterBlock{}, 1.f);
	LSComp->SetSequencerPatchOverlay(S2, FComposableCameraParameterBlock{}, 1.f);
	UTEST_EQUAL("Two patch overlays registered", LSComp->SequencerPatchOverlays.Num(), 2);

	S1->MarkAsGarbage();
	S2->MarkAsGarbage();
	UTEST_TRUE("Both weak keys resolve to nullptr after MarkAsGarbage", Key1.Get() == nullptr && Key2.Get() == nullptr);
	UTEST_FALSE("Distinct garbage sections differ by index/serial number", Key1.HasSameIndexAndSerialNumber(Key2));

	// Remove S1: must evict ONLY S1 and keep S2 intact.
	LSComp->RemoveSequencerPatchOverlay(S1);
	UTEST_EQUAL("One overlay remains after removing S1", LSComp->SequencerPatchOverlays.Num(), 1);
	UTEST_NULL("S1 entry removed", LSComp->SequencerPatchOverlays.Find(Key1));
	UTEST_NOT_NULL("S2 entry NOT wrongly evicted", LSComp->SequencerPatchOverlays.Find(Key2));

	// Removing S2 cleans up the remaining entry cleanly.
	LSComp->RemoveSequencerPatchOverlay(Key2);
	UTEST_EQUAL("All overlays removed after removing S2", LSComp->SequencerPatchOverlays.Num(), 0);

	// Verify UMovieSceneComposableCameraPatchTrackInstance::FOverlayInputKey identity contract.
	{
		const UE::MovieScene::FInstanceHandle SharedHandle(1, 1);
		const UMovieSceneComposableCameraPatchTrackInstance::FOverlayInputKey InputKey1{ Key1, SharedHandle };
		const UMovieSceneComposableCameraPatchTrackInstance::FOverlayInputKey InputKey2{ Key2, SharedHandle };
		UTEST_TRUE("FOverlayInputKey matches itself even when garbage", InputKey1 == InputKey1);
		UTEST_FALSE("FOverlayInputKey distinguishes two distinct garbage sections", InputKey1 == InputKey2);

		TMap<UMovieSceneComposableCameraPatchTrackInstance::FOverlayInputKey, int32> TargetMap;
		TargetMap.Add(InputKey1, 101);
		TargetMap.Add(InputKey2, 202);
		UTEST_EQUAL("Two overlay input keys stored", TargetMap.Num(), 2);
		TargetMap.Remove(InputKey1);
		UTEST_EQUAL("Removing InputKey1 leaves one entry", TargetMap.Num(), 1);
		UTEST_NULL("InputKey1 removed from TargetMap", TargetMap.Find(InputKey1));
		const int32* RemainingVal = TargetMap.Find(InputKey2);
		UTEST_TRUE("InputKey2 preserved in TargetMap", RemainingVal != nullptr && *RemainingVal == 202);
	}

	// Verify FRegisteredComponentSet (TWeakObjectPtrSetKeyFuncs) does not evict the wrong garbage component.
	{
		UComposableCameraLevelSequenceComponent* Comp1 =
			NewObject<UComposableCameraLevelSequenceComponent>(GetTransientPackage());
		UComposableCameraLevelSequenceComponent* Comp2 =
			NewObject<UComposableCameraLevelSequenceComponent>(GetTransientPackage());
		const TWeakObjectPtr<UComposableCameraLevelSequenceComponent> WeakComp1(Comp1);
		const TWeakObjectPtr<UComposableCameraLevelSequenceComponent> WeakComp2(Comp2);

		UComposableCameraLevelSequenceComponent::FRegisteredComponentSet CompSet;
		CompSet.Add(WeakComp1);
		CompSet.Add(WeakComp2);
		Comp1->MarkAsGarbage();
		Comp2->MarkAsGarbage();

		CompSet.Remove(Comp1);
		UTEST_EQUAL("One component remains after removing Comp1", CompSet.Num(), 1);
		UTEST_FALSE("Comp1 removed from FRegisteredComponentSet", CompSet.Contains(WeakComp1));
		UTEST_TRUE("Comp2 preserved in FRegisteredComponentSet", CompSet.Contains(WeakComp2));
	}

	return true;
}

// ============================================================================
// 2. [P1] Sequencer patch overlays preserve persistent (!bResetEveryFrame)
//    exposed variables across frames while propagating changes & reset vars
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10SequencerPatchPersistentVariableTest,
	"ComposableCameraSystem.Batch10.Subsystems.SequencerPatchOverlayPreservesPersistentExposedVariableAcrossFrames",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10SequencerPatchPersistentVariableTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10SubsystemsTestsPrivate;

	FBatch10WorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World.Get());

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	UTEST_NOT_NULL("LSActor spawned", LSActor);

	UComposableCameraLevelSequenceComponent* LSComp =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LevelSequenceComponent exists", LSComp);

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	UComposableCameraScalarMathNode* AddNode =
		NewObject<UComposableCameraScalarMathNode>(PatchAsset.Get());
	AddNode->Operation = EComposableCameraScalarOperation::Add;
	AddNode->A = 0.f;
	AddNode->B = 1.f;
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(PatchAsset.Get());
	FovNode->FieldOfView = 90.f;

	PatchAsset->NodeTemplates = { AddNode, FovNode };
	PatchAsset->NodePinOverrides.SetNum(2);
	PatchAsset->ExecutionOrder = { 0, 1 };

	FComposableCameraInternalVariable& CounterVar = PatchAsset->ExposedVariables.AddDefaulted_GetRef();
	CounterVar.VariableGuid = FGuid::NewGuid();
	CounterVar.VariableName = TEXT("Counter");
	CounterVar.VariableType = EComposableCameraPinType::Float;
	CounterVar.InitialValueString = TEXT("0");
	CounterVar.bResetEveryFrame = false;

	FComposableCameraInternalVariable& StepVar = PatchAsset->ExposedVariables.AddDefaulted_GetRef();
	StepVar.VariableGuid = FGuid::NewGuid();
	StepVar.VariableName = TEXT("FrameStep");
	StepVar.VariableType = EComposableCameraPinType::Float;
	StepVar.InitialValueString = TEXT("1");
	StepVar.bResetEveryFrame = true;

	FComposableCameraInternalVariable& PersistentObjVar = PatchAsset->ExposedVariables.AddDefaulted_GetRef();
	PersistentObjVar.VariableGuid = FGuid::NewGuid();
	PersistentObjVar.VariableName = TEXT("PersistentObj");
	PersistentObjVar.VariableType = EComposableCameraPinType::Object;
	PersistentObjVar.bResetEveryFrame = false;

	FComposableCameraInternalVariable& TransientObjVar = PatchAsset->ExposedVariables.AddDefaulted_GetRef();
	TransientObjVar.VariableGuid = FGuid::NewGuid();
	TransientObjVar.VariableName = TEXT("TransientObj");
	TransientObjVar.VariableType = EComposableCameraPinType::Object;
	TransientObjVar.bResetEveryFrame = true;

	// Wire AddNode.Result -> FovNode.FieldOfView.
	{
		FComposableCameraPinConnection& Wire = PatchAsset->PinConnections.AddDefaulted_GetRef();
		Wire.SourceNodeIndex = 0;
		Wire.SourcePinName = TEXT("Result");
		Wire.TargetNodeIndex = 1;
		Wire.TargetPinName = TEXT("FieldOfView");
	}

	// Wire Get(Counter) -> AddNode.A and Get(FrameStep) -> AddNode.B.
#if WITH_EDITORONLY_DATA
	{
		FComposableCameraVariableNodeRecord& GetCounter = PatchAsset->VariableNodes.AddDefaulted_GetRef();
		GetCounter.NodeGuid = FGuid::NewGuid();
		GetCounter.VariableGuid = CounterVar.VariableGuid;
		GetCounter.VariableName = CounterVar.VariableName;
		GetCounter.bIsSetter = false;
		FComposableCameraVariablePinConnection& ConnA = GetCounter.Connections.AddDefaulted_GetRef();
		ConnA.CameraNodeIndex = 0;
		ConnA.CameraPinName = TEXT("A");
		ConnA.bIsComputeChain = false;

		FComposableCameraVariableNodeRecord& GetStep = PatchAsset->VariableNodes.AddDefaulted_GetRef();
		GetStep.NodeGuid = FGuid::NewGuid();
		GetStep.VariableGuid = StepVar.VariableGuid;
		GetStep.VariableName = StepVar.VariableName;
		GetStep.bIsSetter = false;
		FComposableCameraVariablePinConnection& ConnB = GetStep.Connections.AddDefaulted_GetRef();
		ConnB.CameraNodeIndex = 0;
		ConnB.CameraPinName = TEXT("B");
		ConnB.bIsComputeChain = false;
	}
#endif
#if !WITH_EDITOR
	{
		FComposableCameraCompiledVariableRead& ReadA = PatchAsset->CompiledVariableReads.AddDefaulted_GetRef();
		ReadA.VariableName = CounterVar.VariableName;
		ReadA.RuntimeNodeIndex = 0;
		ReadA.TargetPinName = TEXT("A");

		FComposableCameraCompiledVariableRead& ReadB = PatchAsset->CompiledVariableReads.AddDefaulted_GetRef();
		ReadB.VariableName = StepVar.VariableName;
		ReadB.RuntimeNodeIndex = 0;
		ReadB.TargetPinName = TEXT("B");
	}
#endif

	// Exec chain: AddNode (Counter + FrameStep) -> SetVariable(Counter = AddNode.Result) -> FovNode.
	{
		FComposableCameraExecEntry ExecAdd;
		ExecAdd.EntryType = EComposableCameraExecEntryType::CameraNode;
		ExecAdd.CameraNodeIndex = 0;

		FComposableCameraExecEntry ExecSetCounter;
		ExecSetCounter.EntryType = EComposableCameraExecEntryType::SetVariable;
		ExecSetCounter.CameraNodeIndex = 0;
		ExecSetCounter.VariableGuid = CounterVar.VariableGuid;
		ExecSetCounter.VariableName = CounterVar.VariableName;
		ExecSetCounter.SourcePinName = TEXT("Result");
		ExecSetCounter.VariableSlotSize = sizeof(float);

		FComposableCameraExecEntry ExecFov;
		ExecFov.EntryType = EComposableCameraExecEntryType::CameraNode;
		ExecFov.CameraNodeIndex = 1;

		PatchAsset->FullExecChain = { ExecAdd, ExecSetCounter, ExecFov };
	}

#if WITH_EDITOR
	PatchAsset->Build(false);
#endif

	TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> Section(
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage()));
	Section->PatchAsset = PatchAsset.Get();

	TStrongObjectPtr<UObject> PersistentObj0(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TStrongObjectPtr<UObject> TransientObj0(NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));

	FComposableCameraParameterBlock StaticParams;
	StaticParams.SetFloat(TEXT("Counter"), 10.f);
	StaticParams.SetFloat(TEXT("FrameStep"), 5.f);
	StaticParams.SetObject(TEXT("PersistentObj"), PersistentObj0.Get());
	StaticParams.SetObject(TEXT("TransientObj"), TransientObj0.Get());

	// Frame 0: initial seed Counter=10 + FrameStep=5 -> Counter becomes 15, FOV=15.
	LSComp->SetSequencerPatchOverlay(Section.Get(), StaticParams, 1.f);
	FComposableCameraPose Pose0;
	UTEST_TRUE("Frame 0 overlay applied", LSComp->ApplySequencerPatchOverlays(Pose0, 0.016f));
	UTEST_TRUE("Frame 0 FOV == 15", FMath::IsNearlyEqual(Pose0.GetEffectiveFieldOfView(), 15.0, 1e-3));

	// Verify ARO walks LastAppliedVariablesSnapshot for persistent refs without pinning bResetEveryFrame refs.
	{
		FComposableCameraSequencerPatchOverlay* Overlay = LSComp->SequencerPatchOverlays.Find(Section.Get());
		UTEST_NOT_NULL("Overlay exists after Frame 0", Overlay);
		FBatch10ReferenceCollector SnapshotCollector;
		Overlay->LastAppliedVariablesSnapshot.AddReferencedObjects(SnapshotCollector);
		UTEST_TRUE("LastAppliedVariablesSnapshot tracks persistent Object ref",
			SnapshotCollector.Collected.Contains(PersistentObj0.Get()));
		UTEST_FALSE("LastAppliedVariablesSnapshot does NOT pin bResetEveryFrame Object ref",
			SnapshotCollector.Collected.Contains(TransientObj0.Get()));

		// Also verify UComposableCameraLevelSequenceComponent::AddReferencedObjects reaches LastAppliedVariablesSnapshot.
		Overlay->LatestParameters.RemoveValue(TEXT("PersistentObj"));
		FBatch10ReferenceCollector CompCollector;
		UComposableCameraLevelSequenceComponent::AddReferencedObjects(LSComp, CompCollector);
		UTEST_TRUE("Component ARO walks LastAppliedVariablesSnapshot even when LatestParameters omits the key",
			CompCollector.Collected.Contains(PersistentObj0.Get()));
		Overlay->LatestParameters.SetObject(TEXT("PersistentObj"), PersistentObj0.Get());
	}

	// Frame 1: re-push identical static parameters (Counter=10, FrameStep=5).
	// Persistent Counter must NOT be clobbered back to 10 -> 15 + 5 = 20.
	LSComp->SetSequencerPatchOverlay(Section.Get(), StaticParams, 1.f);
	FComposableCameraPose Pose1;
	UTEST_TRUE("Frame 1 overlay applied", LSComp->ApplySequencerPatchOverlays(Pose1, 0.016f));
	UTEST_TRUE("Frame 1 preserves persistent Counter (FOV == 20, not clobbered to 15)",
		FMath::IsNearlyEqual(Pose1.GetEffectiveFieldOfView(), 20.0, 1e-3));

	// Frame 2: keep Counter=10 unchanged, bump bResetEveryFrame FrameStep=7 -> 20 + 7 = 27.
	FComposableCameraParameterBlock Frame2Params = StaticParams;
	Frame2Params.SetFloat(TEXT("FrameStep"), 7.f);
	LSComp->SetSequencerPatchOverlay(Section.Get(), Frame2Params, 1.f);
	FComposableCameraPose Pose2;
	UTEST_TRUE("Frame 2 overlay applied", LSComp->ApplySequencerPatchOverlays(Pose2, 0.016f));
	UTEST_TRUE("Frame 2 preserves persistent Counter and updates bResetEveryFrame FrameStep (FOV == 27)",
		FMath::IsNearlyEqual(Pose2.GetEffectiveFieldOfView(), 27.0, 1e-3));

	// Frame 3: Sequencer changes Counter to 60 -> MUST push new value: 60 + 5 = 65.
	FComposableCameraParameterBlock Frame3Params = StaticParams;
	Frame3Params.SetFloat(TEXT("Counter"), 60.f);
	LSComp->SetSequencerPatchOverlay(Section.Get(), Frame3Params, 1.f);
	FComposableCameraPose Pose3;
	UTEST_TRUE("Frame 3 overlay applied", LSComp->ApplySequencerPatchOverlays(Pose3, 0.016f));
	UTEST_TRUE("Frame 3 pushes changed persistent Counter=60 (FOV == 65)",
		FMath::IsNearlyEqual(Pose3.GetEffectiveFieldOfView(), 65.0, 1e-3));

	// Frame 4: re-push unchanged Counter=60 -> stays persistent: 65 + 5 = 70.
	LSComp->SetSequencerPatchOverlay(Section.Get(), Frame3Params, 1.f);
	FComposableCameraPose Pose4;
	UTEST_TRUE("Frame 4 overlay applied", LSComp->ApplySequencerPatchOverlays(Pose4, 0.016f));
	UTEST_TRUE("Frame 4 keeps accumulated state from new baseline (FOV == 70)",
		FMath::IsNearlyEqual(Pose4.GetEffectiveFieldOfView(), 70.0, 1e-3));

	LSComp->RemoveSequencerPatchOverlay(Section.Get());
	return true;
}

// ============================================================================
// 3. [P1] QueryLocalRayLayers: strict weak-order Linear-vs-BVH parity on
//    micro-delta hits + 2-pass same-surface preservation when
//    PreferredRayDistance >= 0 and SameSurfaceTolerance < MaxDistance
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10MeshQueryTransitiveParityAndTwoPassTest,
	"ComposableCameraSystem.Batch10.MeshCamera.QueryLocalRayLayersTransitiveParityAndTwoPassSameSurface",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10MeshQueryTransitiveParityAndTwoPassTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10SubsystemsTestsPrivate;

	// Part A: Strict weak-order transitivity & Linear-vs-BVH exact parity on micro-delta hits.
	// With old IsNearlyEqual(..., 1e-6) tie-breaker, distances around Preferred=10.0 with deltas
	// {0, 5e-7, 1e-6, 1.5e-6} formed a non-transitive cycle where visit order changed the winner.
	{
		TArray<FComposableCameraMeshLayerDefinition> Layers;
		Layers.SetNum(1);
		Layers[0].LayerId = FGuid::NewGuid();
		Layers[0].bEnabled = true;

		// LocalOrigin.Z = 10.0, Direction = Down -> Distance = 10.0 - Z.
		// Z = { 0.0f, -5e-7f, +1e-6f, +1.5e-6f } -> Distances = { 10.0, 10.0+5e-7, 10.0-1e-6, 10.0-1.5e-6 }
		// Deltas from Preferred=10.0: { 0.0, 5e-7, 1e-6, 1.5e-6 }. Exact winner MUST be d=10.0 (Z=0.0f).
		const TArray<TArray<float>> Permutations = {
			{ 0.0f, -5.e-7f, 1.e-6f, 1.5e-6f },
			{ 1.5e-6f, 1.e-6f, -5.e-7f, 0.0f },
			{ -5.e-7f, 1.5e-6f, 0.0f, 1.e-6f },
			{ 1.e-6f, 0.0f, 1.5e-6f, -5.e-7f }
		};

		for (const TArray<float>& ZOrder : Permutations)
		{
			FComposableCameraMeshSurfaceRuntimeData Linear;
			for (float Z : ZOrder)
			{
				AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, Z);
			}
			for (int32 Filler = 0; Filler < 24; ++Filler)
			{
				const float BaseX = 400.f + Filler * 150.f;
				AddRuntimeQuad(Linear, 0, BaseX, BaseX + 50.f, -50.f, 50.f, 0.f);
			}

			FComposableCameraMeshSurfaceRuntimeData Indexed = Linear;
			Indexed.RebuildSpatialIndex();
			UTEST_TRUE("BVH built for micro-delta parity test", Indexed.HasSpatialIndex());

			for (double Tol : { 20.0, 5.0 })
			{
				TArray<int32, TInlineAllocator<16>> LinLayers, BvhLayers;
				TArray<double, TInlineAllocator<16>> LinDists, BvhDists;
				FVector LinPos = FVector::ZeroVector, BvhPos = FVector::ZeroVector;
				double LinDist = 0.0, BvhDist = 0.0;

				UTEST_TRUE("Linear micro-delta query hits", Linear.QueryLocalRayLayers(
					FVector(0.0, 0.0, 10.0), FVector::DownVector, 20.0, Tol, Layers,
					LinLayers, LinPos, LinDist, nullptr, &LinDists, 10.0));
				UTEST_TRUE("BVH micro-delta query hits", Indexed.QueryLocalRayLayers(
					FVector(0.0, 0.0, 10.0), FVector::DownVector, 20.0, Tol, Layers,
					BvhLayers, BvhPos, BvhDist, nullptr, &BvhDists, 10.0));

				UTEST_TRUE("Linear and BVH produce identical layer lists and exact distances",
					LinLayers == BvhLayers && LinDists == BvhDists && LinDist == BvhDist);
				UTEST_TRUE("Exact zero-delta hit (d=10.0) wins regardless of triangle ordering",
					FMath::IsNearlyEqual(BvhDist, 10.0, 1.e-12));
			}
		}

		// Sub-case without zero-delta hit: deltas {5e-7, 1e-6, 1.5e-6} -> d = 10.0 + 5e-7 MUST win
		// even though d = 10.0 - 1.5e-6 is strictly smaller in raw distance.
		{
			FComposableCameraMeshSurfaceRuntimeData Linear;
			AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, -5.e-7f);
			AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, 1.e-6f);
			AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, 1.5e-6f);
			for (int32 Filler = 0; Filler < 24; ++Filler)
			{
				const float BaseX = 400.f + Filler * 150.f;
				AddRuntimeQuad(Linear, 0, BaseX, BaseX + 50.f, -50.f, 50.f, 0.f);
			}
			FComposableCameraMeshSurfaceRuntimeData Indexed = Linear;
			Indexed.RebuildSpatialIndex();

			TArray<int32, TInlineAllocator<16>> LinLayers, BvhLayers;
			TArray<double, TInlineAllocator<16>> LinDists, BvhDists;
			FVector LinPos = FVector::ZeroVector, BvhPos = FVector::ZeroVector;
			double LinDist = 0.0, BvhDist = 0.0;

			UTEST_TRUE("Linear non-zero micro-delta query hits", Linear.QueryLocalRayLayers(
				FVector(0.0, 0.0, 10.0), FVector::DownVector, 20.0, 5.0, Layers,
				LinLayers, LinPos, LinDist, nullptr, &LinDists, 10.0));
			UTEST_TRUE("BVH non-zero micro-delta query hits", Indexed.QueryLocalRayLayers(
				FVector(0.0, 0.0, 10.0), FVector::DownVector, 20.0, 5.0, Layers,
				BvhLayers, BvhPos, BvhDist, nullptr, &BvhDists, 10.0));
			UTEST_TRUE("Linear and BVH agree on non-zero micro-delta winner",
				LinLayers == BvhLayers && LinDists == BvhDists && LinDist == BvhDist);
			UTEST_TRUE("Smallest delta (5e-7 at d=10+5e-7) beats larger delta (1.5e-6 at smaller d)",
				FMath::IsNearlyEqual(BvhDist, 10.0 + 5.e-7, 1.e-10));
		}
	}

	// Part B: 2-pass same-surface preservation when PreferredRayDistance >= 0 && SameSurfaceTolerance < MaxDistance.
	// PreferredRayDistance = 35, SameSurfaceTolerance = 5, MaxDistance = 70.
	// LocalOrigin.Z = 50, Direction = Down:
	// - Layer 0 at d = 31.0 (Z = 19.0) -> |31 - 35| = 4.0 => global BestDistance = 31.0.
	// - Layer 1 has two hits:
	//     d = 39.5 (Z = 10.5) -> |39.5 - 35| = 4.5 (closer to Preferred=35, but |39.5 - 31| = 8.5 > 5!)
	//     d = 30.4 (Z = 19.6) -> |30.4 - 35| = 4.6 (further from Preferred=35, but |30.4 - 31| = 0.6 <= 5!)
	// - Layer 2 at d = 5.0 (Z = 45.0) -> far outside [26, 36], must be excluded.
	// Layer 1 MUST be preserved at d = 30.4 in both Linear and BVH!
	{
		TArray<FComposableCameraMeshLayerDefinition> Layers;
		Layers.SetNum(3);
		for (int32 Idx = 0; Idx < 3; ++Idx)
		{
			Layers[Idx].LayerId = FGuid::NewGuid();
			Layers[Idx].bEnabled = true;
		}

		FComposableCameraMeshSurfaceRuntimeData Linear;
		AddRuntimeQuad(Linear, 1, -100.f, 100.f, -100.f, 100.f, 10.5f); // Layer 1: d = 39.5
		AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, 19.0f); // Layer 0: d = 31.0 (BestDistance)
		AddRuntimeQuad(Linear, 1, -100.f, 100.f, -100.f, 100.f, 19.6f); // Layer 1: d = 30.4 (same surface as Layer 0!)
		AddRuntimeQuad(Linear, 2, -100.f, 100.f, -100.f, 100.f, 45.0f); // Layer 2: d = 5.0 (out of band)
		for (int32 Filler = 0; Filler < 24; ++Filler)
		{
			const float BaseX = 400.f + Filler * 150.f;
			AddRuntimeQuad(Linear, 0, BaseX, BaseX + 50.f, -50.f, 50.f, 19.0f);
		}

		FComposableCameraMeshSurfaceRuntimeData Indexed = Linear;
		Indexed.RebuildSpatialIndex();
		UTEST_TRUE("BVH built for 2-pass same-surface test", Indexed.HasSpatialIndex());

		TArray<int32, TInlineAllocator<16>> LinLayers, BvhLayers;
		TArray<double, TInlineAllocator<16>> LinDists, BvhDists;
		FVector LinPos = FVector::ZeroVector, BvhPos = FVector::ZeroVector;
		double LinDist = 0.0, BvhDist = 0.0;

		UTEST_TRUE("Linear 2-pass query hits", Linear.QueryLocalRayLayers(
			FVector(0.0, 0.0, 50.0), FVector::DownVector, 70.0, 5.0, Layers,
			LinLayers, LinPos, LinDist, nullptr, &LinDists, 35.0));
		UTEST_TRUE("BVH 2-pass query hits", Indexed.QueryLocalRayLayers(
			FVector(0.0, 0.0, 50.0), FVector::DownVector, 70.0, 5.0, Layers,
			BvhLayers, BvhPos, BvhDist, nullptr, &BvhDists, 35.0));

		UTEST_TRUE("Linear and BVH produce identical 2-pass results",
			LinLayers == BvhLayers && LinDists == BvhDists && LinDist == BvhDist);
		UTEST_TRUE("BestDistance == 31.0", FMath::IsNearlyEqual(BvhDist, 31.0, 1.e-4));
		UTEST_EQUAL("Layer 0 and Layer 1 both preserved (Layer 2 excluded)", BvhLayers.Num(), 2);
		if (BvhLayers.Num() == 2)
		{
			UTEST_EQUAL("First result is Layer 0", BvhLayers[0], 0);
			UTEST_EQUAL("Second result is Layer 1 (not dropped)", BvhLayers[1], 1);
			UTEST_TRUE("Layer 0 distance == 31.0", FMath::IsNearlyEqual(BvhDists[0], 31.0, 1.e-4));
			UTEST_TRUE("Layer 1 resolved on BestDistance's surface (d == 30.4)", FMath::IsNearlyEqual(BvhDists[1], 30.4, 1.e-3));
		}
	}

	return true;
}

// ============================================================================
// 4. [P1] QueryLayers / QueryLocalRayLayers reject zero-X/Y/Z scale transforms
//    and NaN / Inf / negative distance & tolerance inputs
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10MeshQueryValidationGuardsTest,
	"ComposableCameraSystem.Batch10.MeshCamera.QueryLayersRejectsZeroXYScaleAndNaNInfNegativeInputs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10MeshQueryValidationGuardsTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10SubsystemsTestsPrivate;

	const double NaN = std::numeric_limits<double>::quiet_NaN();
	const double PosInf = std::numeric_limits<double>::infinity();
	const double NegInf = -std::numeric_limits<double>::infinity();

#if WITH_EDITORONLY_DATA
	// Part A: StorageActor::QueryLayers scale & non-finite/negative input guards.
	{
		FBatch10WorldScope Scope;
		UTEST_NOT_NULL("Game world created", Scope.World.Get());

		AComposableCameraMeshSurfaceStorageActor* Storage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		UTEST_NOT_NULL("StorageActor spawned", Storage);

		FComposableCameraMeshLayerDefinition Layer;
		Layer.LayerId = FGuid::NewGuid();
		Layer.Name = TEXT("Floor");
		Layer.bEnabled = true;

		FComposableCameraMeshSurfaceAuthoringData Source;
		AddAuthoringQuad(Source, Layer.LayerId, -100.f, 100.f, -100.f, 100.f, 0.f);
		Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ Layer }, Source);

		FComposableCameraMeshLayerQueryResults Results;
		// Baseline sanity check with identity scale.
		UTEST_TRUE("Identity scale hits directly above quad",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results));
		UTEST_EQUAL("Identity hit returns 1 layer", Results.Num(), 1);
		UTEST_FALSE("Identity scale misses at X=100000",
			Storage->QueryLayers(FVector(100000.0, 0.0, 50.0), 100.0, 5.0, Results));

		// Zero X scale must NOT project arbitrary X=100000 to LocalX=0 and produce false positives.
		Storage->SetActorScale3D(FVector(0.0, 1.0, 1.0));
		UTEST_FALSE("Zero-X scale rejects query from X=100000",
			Storage->QueryLayers(FVector(100000.0, 0.0, 50.0), 100.0, 5.0, Results));
		UTEST_TRUE("Zero-X rejected query leaves results empty", Results.IsEmpty());
		UTEST_FALSE("Zero-X scale rejects query at origin",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results));

		// Zero Y and Zero Z scales must also be rejected.
		Storage->SetActorScale3D(FVector(1.0, 0.0, 1.0));
		UTEST_FALSE("Zero-Y scale rejects query from Y=100000",
			Storage->QueryLayers(FVector(0.0, 100000.0, 50.0), 100.0, 5.0, Results));
		Storage->SetActorScale3D(FVector(1.0, 1.0, 0.0));
		UTEST_FALSE("Zero-Z scale rejects query",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results));

		// Negative non-zero mirrored scale remains valid.
		Storage->SetActorScale3D(FVector(-1.0, 1.0, 1.0));
		UTEST_TRUE("Mirrored non-zero scale (-1, 1, 1) still hits valid point",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results));

		// Restore identity scale and validate NaN / Inf / negative input guards.
		Storage->SetActorScale3D(FVector::OneVector);
		UTEST_FALSE("QueryLayers rejects NaN WorldPosition",
			Storage->QueryLayers(FVector(NaN, 0.0, 50.0), 100.0, 5.0, Results));
		UTEST_FALSE("QueryLayers rejects Inf WorldPosition",
			Storage->QueryLayers(FVector(0.0, PosInf, 50.0), 100.0, 5.0, Results));
		UTEST_FALSE("QueryLayers rejects NaN MaxWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), NaN, 5.0, Results));
		UTEST_FALSE("QueryLayers rejects Inf MaxWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), PosInf, 5.0, Results));
		UTEST_FALSE("QueryLayers rejects negative MaxWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), -1.0, 5.0, Results));
		UTEST_FALSE("QueryLayers rejects NaN SameSurfaceTolerance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, NaN, Results));
		UTEST_FALSE("QueryLayers rejects Inf SameSurfaceTolerance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, PosInf, Results));
		UTEST_FALSE("QueryLayers rejects negative SameSurfaceTolerance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, -0.5, Results));
		UTEST_FALSE("QueryLayers rejects NaN PreferredWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results, NaN));
		UTEST_FALSE("QueryLayers rejects +Inf PreferredWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results, PosInf));
		UTEST_FALSE("QueryLayers rejects -Inf PreferredWorldDistance",
			Storage->QueryLayers(FVector(0.0, 0.0, 50.0), 100.0, 5.0, Results, NegInf));
	}
#endif // WITH_EDITORONLY_DATA

	// Part B: Direct QueryLocalRayLayers NaN / Inf / negative input guards (Linear and BVH).
	{
		TArray<FComposableCameraMeshLayerDefinition> Layers;
		Layers.SetNum(1);
		Layers[0].LayerId = FGuid::NewGuid();
		Layers[0].bEnabled = true;

		FComposableCameraMeshSurfaceRuntimeData Linear;
		AddRuntimeQuad(Linear, 0, -100.f, 100.f, -100.f, 100.f, 0.f);
		FComposableCameraMeshSurfaceRuntimeData Indexed = Linear;
		Indexed.RebuildSpatialIndex();

		for (const FComposableCameraMeshSurfaceRuntimeData* Data : { &Linear, &Indexed })
		{
			TArray<int32, TInlineAllocator<16>> OutLayers;
			FVector OutPos = FVector::ZeroVector;
			double OutDist = 0.0;

			UTEST_TRUE("Baseline valid QueryLocalRayLayers hits", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects NaN LocalOrigin", Data->QueryLocalRayLayers(
				FVector(NaN, 0.0, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects Inf LocalOrigin", Data->QueryLocalRayLayers(
				FVector(0.0, PosInf, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects NaN LocalDirection", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector(0.0, 0.0, NaN), 100.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects Inf LocalDirection", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector(0.0, 0.0, NegInf), 100.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects NaN MaxDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, NaN, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects Inf MaxDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, PosInf, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects negative MaxDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, -1.0, 5.0, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects NaN SameSurfaceTolerance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, NaN, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects Inf SameSurfaceTolerance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, PosInf, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects negative SameSurfaceTolerance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, -0.1, Layers, OutLayers, OutPos, OutDist));
			UTEST_FALSE("Rejects NaN PreferredRayDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist, nullptr, nullptr, NaN));
			UTEST_FALSE("Rejects +Inf PreferredRayDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist, nullptr, nullptr, PosInf));
			UTEST_FALSE("Rejects -Inf PreferredRayDistance", Data->QueryLocalRayLayers(
				FVector(0.0, 0.0, 50.0), FVector::DownVector, 100.0, 5.0, Layers, OutLayers, OutPos, OutDist, nullptr, nullptr, NegInf));
		}
	}

	return true;
}

#if !UE_BUILD_SHIPPING
// ============================================================================
// 5. [P1] FComposableCameraShotZoneOverlay accepts gameplay PCM-owned framing
//    evaluators (ViewTarget == Pawn != PCM) while filtering unrelated LS actors
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10ShotZoneOverlayAcceptsPCMEvaluatorsTest,
	"ComposableCameraSystem.Batch10.Subsystems.ShotZoneOverlayAcceptsPlayerCameraManagerOwnedEvaluators",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10ShotZoneOverlayAcceptsPCMEvaluatorsTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10SubsystemsTestsPrivate;

	FBatch10WorldScope Scope(/*bSpawnPlayerAndPCM=*/true);
	UTEST_TRUE("Game world, PC, and PCM initialized", Scope.World && Scope.PC && Scope.PCM);
	UTEST_NOT_NULL("Game world has valid Scene for FSceneView", Scope.World->Scene);

	APawn* ViewPawn = Scope.World->SpawnActor<APawn>();
	UTEST_NOT_NULL("ViewPawn spawned", ViewPawn);
	Scope.PC->SetViewTarget(ViewPawn);
	UTEST_EQUAL("World first player controller resolves Scope.PC",
		Scope.World->GetFirstPlayerController(), Scope.PC.Get());
	UTEST_EQUAL("PC ViewTarget is ViewPawn (not PCM)", Scope.PC->GetViewTarget(), static_cast<AActor*>(ViewPawn));
	UTEST_NOT_EQUAL("ViewTarget differs from PlayerCameraManager",
		static_cast<AActor*>(Scope.PC->GetViewTarget()),
		static_cast<AActor*>(Scope.PCM.Get()));

	// Ensure overlay delegates are registered and enable ShotZones CVar (restoring all touched CVars on exit).
	FComposableCameraShotZoneOverlay::Initialize();
	IConsoleVariable* CVarShotZones = IConsoleManager::Get().FindConsoleVariable(TEXT("CCS.Debug.Viewport.ShotZones"));
	IConsoleVariable* CVarShotZonesDiag = IConsoleManager::Get().FindConsoleVariable(TEXT("CCS.Debug.Viewport.ShotZones.Diagnostics"));
	IConsoleVariable* CVarViewportDebug = IConsoleManager::Get().FindConsoleVariable(TEXT("CCS.Debug.Viewport"));
	UTEST_NOT_NULL("CCS.Debug.Viewport.ShotZones CVar found", CVarShotZones);

	const int32 OrigShotZones = CVarShotZones->GetInt();
	const int32 OrigShotZonesDiag = CVarShotZonesDiag ? CVarShotZonesDiag->GetInt() : 0;
	const int32 OrigViewportDebug = CVarViewportDebug ? CVarViewportDebug->GetInt() : 0;
	ON_SCOPE_EXIT
	{
		CVarShotZones->Set(OrigShotZones);
		if (CVarShotZonesDiag) { CVarShotZonesDiag->Set(OrigShotZonesDiag); }
		if (CVarViewportDebug) { CVarViewportDebug->Set(OrigViewportDebug); }
	};
	CVarShotZones->Set(1);
	if (CVarShotZonesDiag) { CVarShotZonesDiag->Set(0); }
	if (CVarViewportDebug) { CVarViewportDebug->Set(0); }

	// Author a framing TypeAsset with Placement + Aim zones enabled and resolvable fixed-world anchors.
	TStrongObjectPtr<UComposableCameraTypeAsset> FramingAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraCompositionFramingNode* FramingNode =
		NewObject<UComposableCameraCompositionFramingNode>(FramingAsset.Get());
	FramingNode->Shot.Placement.Mode = EShotPlacementMode::AnchorAtScreen;
	FramingNode->Shot.Placement.PlacementAnchor.Mode = EShotAnchorMode::FixedWorldPosition;
	FramingNode->Shot.Placement.PlacementAnchor.WorldPosition = FVector(500.0, 0.0, 0.0);
	FramingNode->Shot.Placement.ScreenPosition = FVector2D(0.0, 0.0);
	FramingNode->Shot.Placement.Distance = 400.f;
	FramingNode->Shot.Placement.PlacementZones.bEnabled = true;
	FramingNode->Shot.Aim.Mode = EShotAimMode::LookAtAnchor;
	FramingNode->Shot.Aim.AimAnchor.Mode = EShotAnchorMode::FixedWorldPosition;
	FramingNode->Shot.Aim.AimAnchor.WorldPosition = FVector(500.0, 0.0, 0.0);
	FramingNode->Shot.Aim.ScreenPosition = FVector2D(0.0, 0.0);
	FramingNode->Shot.Aim.AimZones.bEnabled = true;

	FramingAsset->NodeTemplates = { FramingNode };
	FramingAsset->NodePinOverrides.SetNum(1);
	FramingAsset->ExecutionOrder = { 0 };
	FramingAsset->FullExecChain = {
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 }
	};
#if WITH_EDITOR
	FramingAsset->Build(false);
#endif

	// Prepare a minimal UCanvas + FSceneView bound to Scope.World->Scene so UDebugDrawService::Draw
	// resolves TargetWorld == Scope.World and PC == Scope.PC through the production callback.
	FEngineShowFlags GameOnlyFlags(ESFIM_All0);
	GameOnlyFlags.SetGame(true);

	FSceneViewFamilyContext Family(
		FSceneViewFamily::ConstructionValues(nullptr, Scope.World->Scene, GameOnlyFlags).SetTime(FGameTime()));
	FSceneViewInitOptions ViewOptions;
	ViewOptions.ViewFamily = &Family;
	ViewOptions.SetViewRectangle(FIntRect(0, 0, 1280, 720));
	ViewOptions.ViewOrigin = FVector::ZeroVector;
	ViewOptions.ViewRotationMatrix = FMatrix::Identity;
	ViewOptions.ProjectionMatrix = FReversedZPerspectiveMatrix(FMath::DegreesToRadians(45.f), 16.f, 9.f, 10.f);
	FSceneView* View = new FSceneView(ViewOptions);
	Family.Views.Add(View);

	TStrongObjectPtr<UCanvas> CanvasObj(NewObject<UCanvas>(GetTransientPackage()));

	auto RunShotZoneDraw = [&](FCanvas& TargetCanvas) -> int32
	{
		CanvasObj->Init(1280, 720, View, &TargetCanvas);
		CanvasObj->Update();
		UDebugDrawService::Draw(GameOnlyFlags, CanvasObj.Get());
		int32 BatchCount = 0;
		for (const FCanvas::FCanvasSortElement& Elem : TargetCanvas.SortedElements)
		{
			BatchCount += Elem.RenderBatchArray.Num();
		}
		return BatchCount;
	};

	// Step 1: Activate ONLY an unrelated Sequencer actor's framing evaluator in the same world.
	// Its outer AActor (UnrelatedLSActor) is neither ViewPawn nor PCM -> MUST be filtered out.
	AComposableCameraLevelSequenceActor* UnrelatedLSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	UTEST_NOT_NULL("Unrelated LSActor spawned", UnrelatedLSActor);
	UComposableCameraLevelSequenceComponent* UnrelatedLSComp =
		UnrelatedLSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("Unrelated LSComponent exists", UnrelatedLSComp);
	UnrelatedLSComp->TypeAssetReference.TypeAsset = FramingAsset.Get();
	UnrelatedLSComp->TypeAssetReference.RebuildBagsFromTypeAsset();
	UnrelatedLSComp->SetEvaluationEnabled(true);
	UnrelatedLSComp->TickComponent(0.016f, LEVELTICK_All, nullptr);
	UTEST_NOT_NULL("Unrelated LS framing evaluator initialized", UnrelatedLSComp->GetInternalEvaluator());
	UTEST_TRUE("Unrelated LS framing evaluator registered in ActiveEvaluators",
		FComposableCameraCompositionFramingNodeEvaluator::GetActiveEvaluators().Num() >= 1);

	ON_SCOPE_EXIT
	{
		if (IsValid(UnrelatedLSComp))
		{
			UnrelatedLSComp->SetEvaluationEnabled(false);
		}
	};

	// Use distinct FCanvas stack objects so per-(frame, FCanvas*) dedup treats each draw independently.
	FCanvas CanvasUnrelated(nullptr, nullptr, Scope.World.Get(), Scope.World->GetFeatureLevel());
	const int32 UnrelatedBatches = RunShotZoneDraw(CanvasUnrelated);
	UTEST_EQUAL("Unrelated Sequencer actor framing evaluator is filtered out when ViewTarget is ViewPawn",
		UnrelatedBatches, 0);

	// Step 2: Activate a gameplay UComposableCameraInstance owned by PCM while ViewTarget remains ViewPawn.
	// Its EvaluationContextOwner outer AActor is PCM (== ActivePCM) -> MUST NOT be filtered out!
	UComposableCameraInstance* GameplayInst = Scope.PCM->ActivateNewCameraFromTypeAsset(
		FramingAsset.Get(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{},
		TEXT("Gameplay"));
	UTEST_NOT_NULL("Gameplay framing camera instance activated on PCM", GameplayInst);
	UTEST_EQUAL("Gameplay instance outer AActor is PCM",
		GameplayInst->GetTypedOuter<AActor>(), static_cast<AActor*>(Scope.PCM.Get()));

	Scope.PCM->UpdateCamera(0.016f);
	UTEST_EQUAL("PC ViewTarget is STILL ViewPawn (not PCM)",
		Scope.PC->GetViewTarget(), static_cast<AActor*>(ViewPawn));

	FCanvas CanvasGameplay(nullptr, nullptr, Scope.World.Get(), Scope.World->GetFeatureLevel());
	const int32 GameplayBatches = RunShotZoneDraw(CanvasGameplay);
	UTEST_TRUE("Gameplay PCM-owned framing evaluator is accepted and emits overlay batches",
		GameplayBatches > 0);

	return true;
}
#endif // !UE_BUILD_SHIPPING

// ============================================================================
// 6. [P1] SetBagValueFromString cleanly rebuilds stale ContainerTypes (Array/Set)
//    and mismatched descriptors into valid scalar descriptors
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10ExposedBagContainerRebuildTest,
	"ComposableCameraSystem.Batch10.Subsystems.ExposedBagSetBagValueFromStringRebuildsContainerDescriptor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10ExposedBagContainerRebuildTest::RunTest(const FString& /*Parameters*/)
{
	using namespace UE::ComposableCameras::ExposedBag;

	// 1. Array<float> -> scalar Float.
	{
		FInstancedPropertyBag Bag;
		UTEST_EQUAL("Seed Array<float> container property",
			Bag.AddContainerProperty(TEXT("Gain"), EPropertyBagContainerType::Array, EPropertyBagPropertyType::Float),
			EPropertyBagAlterationResult::Success);
		const FPropertyBagPropertyDesc* Before = Bag.FindPropertyDescByName(TEXT("Gain"));
		UTEST_TRUE("Seeded property is an Array container", Before != nullptr && Before->ContainerTypes.Num() == 1);

		FString Error;
		UTEST_TRUE("SetBagValueFromString replaces Array<float> with scalar Float",
			SetBagValueFromString(Bag, TEXT("Gain"), EComposableCameraPinType::Float, nullptr, nullptr, TEXT("42.5"), &Error));

		const FPropertyBagPropertyDesc* After = Bag.FindPropertyDescByName(TEXT("Gain"));
		UTEST_TRUE("Replaced Float descriptor is scalar with valid CachedProperty",
			After != nullptr && After->ContainerTypes.Num() == 0 && After->CachedProperty != nullptr
			&& After->ValueType == EPropertyBagPropertyType::Float);
		const auto Val = Bag.GetValueFloat(TEXT("Gain"));
		UTEST_TRUE("Scalar Float value equals 42.5", Val.HasValue() && FMath::IsNearlyEqual(Val.GetValue(), 42.5f, 1.e-4f));
	}

	// 2. Array<float> -> scalar non-POD Struct (FComposableCameraWaveAxisConfig).
	{
		FInstancedPropertyBag Bag;
		UTEST_EQUAL("Seed Array<float> container property for Struct overwrite",
			Bag.AddContainerProperty(TEXT("WaveCfg"), EPropertyBagContainerType::Array, EPropertyBagPropertyType::Float),
			EPropertyBagAlterationResult::Success);

		FString Error;
		UTEST_TRUE("SetBagValueFromString replaces Array container with scalar Struct",
			SetBagValueFromString(
				Bag,
				TEXT("WaveCfg"),
				EComposableCameraPinType::Struct,
				FComposableCameraWaveAxisConfig::StaticStruct(),
				nullptr,
				TEXT("(bEnabled=True,Amplitude=12.5,Frequency=2.0)"),
				&Error));

		const FPropertyBagPropertyDesc* After = Bag.FindPropertyDescByName(TEXT("WaveCfg"));
		UTEST_TRUE("Replaced Struct descriptor is scalar with exact ScriptStruct and CachedProperty",
			After != nullptr && After->ContainerTypes.Num() == 0 && After->CachedProperty != nullptr
			&& After->ValueType == EPropertyBagPropertyType::Struct
			&& After->ValueTypeObject == FComposableCameraWaveAxisConfig::StaticStruct());
		const auto StructRes = Bag.GetValueStruct<FComposableCameraWaveAxisConfig>(TEXT("WaveCfg"));
		UTEST_TRUE("Scalar Struct value decoded accurately",
			StructRes.HasValue()
			&& StructRes.GetValue()->bEnabled
			&& FMath::IsNearlyEqual(StructRes.GetValue()->Amplitude, 12.5f, 1.e-4f)
			&& FMath::IsNearlyEqual(StructRes.GetValue()->Frequency, 2.0f, 1.e-4f));
	}

	// 3. Array<UObject*> -> scalar Object.
	{
		FInstancedPropertyBag Bag;
		UTEST_EQUAL("Seed Array<UObject*> container property",
			Bag.AddContainerProperty(TEXT("AssetObj"), EPropertyBagContainerType::Array, EPropertyBagPropertyType::Object, UObject::StaticClass()),
			EPropertyBagAlterationResult::Success);

		const FString TargetObjPath = UComposableCameraFieldOfViewNode::StaticClass()->GetPathName();
		FString Error;
		UTEST_TRUE("SetBagValueFromString replaces Array<UObject*> with scalar Object",
			SetBagValueFromString(Bag, TEXT("AssetObj"), EComposableCameraPinType::Object, nullptr, nullptr, TargetObjPath, &Error));

		const FPropertyBagPropertyDesc* After = Bag.FindPropertyDescByName(TEXT("AssetObj"));
		UTEST_TRUE("Replaced Object descriptor is scalar with valid CachedProperty",
			After != nullptr && After->ContainerTypes.Num() == 0 && After->CachedProperty != nullptr
			&& After->ValueType == EPropertyBagPropertyType::Object);
		const auto ObjRes = Bag.GetValueObject(TEXT("AssetObj"));
		UTEST_TRUE("Scalar Object value matches resolved UObject",
			ObjRes.HasValue() && ObjRes.GetValue() == UComposableCameraFieldOfViewNode::StaticClass());
	}

	// 4. Set<int32> with empty ValueString still rebuilds cleanly to scalar Int32.
	{
		FInstancedPropertyBag Bag;
		UTEST_EQUAL("Seed Set<int32> container property",
			Bag.AddContainerProperty(TEXT("EmptyScalar"), EPropertyBagContainerType::Set, EPropertyBagPropertyType::Int32),
			EPropertyBagAlterationResult::Success);

		FString Error;
		UTEST_TRUE("SetBagValueFromString with empty string replaces Set container with scalar Int32",
			SetBagValueFromString(Bag, TEXT("EmptyScalar"), EComposableCameraPinType::Int32, nullptr, nullptr, TEXT(""), &Error));

		const FPropertyBagPropertyDesc* After = Bag.FindPropertyDescByName(TEXT("EmptyScalar"));
		UTEST_TRUE("Empty-string scalar descriptor has ContainerTypes.Num() == 0 and valid CachedProperty",
			After != nullptr && After->ContainerTypes.Num() == 0 && After->CachedProperty != nullptr
			&& After->ValueType == EPropertyBagPropertyType::Int32);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
