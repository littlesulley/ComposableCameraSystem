// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/SphereComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "GameplayTagContainer.h"
#include "GameplayTagsManager.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Math/ComposableCameraMath.h"
#include "Misc/AutomationTest.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraFocusPullNode.h"
#include "Nodes/ComposableCameraHitchcockZoomNode.h"
#include "Nodes/ComposableCameraImpulseResolutionNode.h"
#include "Nodes/ComposableCameraLookAtNode.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraPivotDampingNode.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Nodes/ComposableCameraScreenSpacePivotNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "PropertyBag.h"
#include "Tests/ComposableCameraReviewLifecycleTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "Camera/CameraActor.h"
#include "CameraRig_Rail.h"
#include "Components/SplineComponent.h"
#include "Transitions/ComposableCameraCompositionPreservingTransition.h"
#include "Transitions/ComposableCameraCubicTransition.h"
#include "Transitions/ComposableCameraCylindricalTransition.h"
#include "Transitions/ComposableCameraDynamicDeocclusionTransition.h"
#include "Transitions/ComposableCameraEaseTransition.h"
#include "Transitions/ComposableCameraInertializedTransition.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraPathGuidedTransition.h"
#include "Transitions/ComposableCameraSmoothTransition.h"
#include "Transitions/ComposableCameraSplineTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraImpulseSphere.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	struct FNodeEvalTestWorldScope
	{
		UWorld* World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		FNodeEvalTestWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		AComposableCameraPlayerCameraManager* SpawnInitializedPCM()
		{
			if (!World)
			{
				return nullptr;
			}
			if (!PCM)
			{
				PC = World->SpawnActor<APlayerController>();
				PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
				if (PC && PCM)
				{
					PC->PlayerCameraManager = PCM;
					PCM->InitializeFor(PC);
				}
			}
			return PCM;
		}

		~FNodeEvalTestWorldScope()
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
		}
	};

	int32 CountLiveObjectsOfClass(UClass* TargetClass)
	{
		TArray<UObject*> Found;
		GetObjectsOfClass(
			TargetClass,
			Found,
			/*bIncludeDerivedClasses=*/true,
			RF_ClassDefaultObject | RF_ArchetypeObject,
			EInternalObjectFlags::Garbage);
		return Found.Num();
	}

	UComposableCameraTypeAsset* BuildFixedOffsetTypeAsset(const FVector& OffsetValue, float FOVValue = 90.f)
	{
		UComposableCameraTypeAsset* Type = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		auto* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Type);
		OffsetNode->CameraOffset = OffsetValue;
		auto* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(Type);
		FOVNode->FieldOfView = FOVValue;

		Type->NodeTemplates = { OffsetNode, FOVNode };
		Type->NodePinOverrides.SetNum(2);
		for (int32 Index = 0; Index < 2; ++Index)
		{
			auto& Exec = Type->FullExecChain.AddDefaulted_GetRef();
			Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
			Exec.CameraNodeIndex = Index;
			Type->ExecutionOrder.Add(Index);
		}
		Type->Build(/*bLogResult=*/false);
		return Type;
	}
}

// ============================================================================
// 1. Zero UObject allocation for built-in Node-Level Evaluators, Patches & Mixing
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNodeEvaluatorZeroUObjectAllocationTest,
	"ComposableCameraSystem.NodeEvaluator.ZeroNodeAndInterpolatorUObjectAllocation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEvaluatorZeroUObjectAllocationTest::RunTest(const FString& Parameters)
{
	FNodeEvalTestWorldScope WorldScope;
	if (!TestNotNull(TEXT("Test world created"), WorldScope.World))
	{
		return false;
	}

	AStaticMeshActor* Subject = WorldScope.World->SpawnActor<AStaticMeshActor>(FVector(100.f, 200.f, 50.f), FRotator::ZeroRotator);
	AComposableCameraPlayerCameraManager* PCM = WorldScope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	if (!TestNotNull(TEXT("Subject spawned"), Subject) || !TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	// Author TypeAssets up front (cold authoring phase).
	TStrongObjectPtr<UComposableCameraTypeAsset> MainType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		auto* Receive = NewObject<UComposableCameraReceivePivotActorNode>(MainType.Get());
		Receive->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
		Receive->PivotActor = Subject;

		auto* Damp = NewObject<UComposableCameraPivotDampingNode>(MainType.Get());
		auto* FwdIIR = NewObject<UComposableCameraIIRInterpolator>(Damp);
		FwdIIR->Speed = 8.f;
		auto* BackIIR = NewObject<UComposableCameraIIRInterpolator>(Damp);
		BackIIR->Speed = 8.f;
		Damp->ForwardInterpolator = FwdIIR;
		Damp->BackwardInterpolator = BackIIR;

		auto* Offset = NewObject<UComposableCameraCameraOffsetNode>(MainType.Get());
		Offset->CameraOffset = FVector(-250.f, 0.f, 80.f);

		auto* Impulse = NewObject<UComposableCameraImpulseResolutionNode>(MainType.Get());
		auto* FOV = NewObject<UComposableCameraFieldOfViewNode>(MainType.Get());
		FOV->FieldOfView = 75.f;

		MainType->NodeTemplates = { Receive, Damp, Offset, Impulse, FOV };
		MainType->NodePinOverrides.SetNum(5);
		for (int32 i = 0; i < 5; ++i)
		{
			auto& Exec = MainType->FullExecChain.AddDefaulted_GetRef();
			Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
			Exec.CameraNodeIndex = i;
			MainType->ExecutionOrder.Add(i);
		}
		for (int32 i = 0; i < 2; ++i)
		{
			auto& Wire = MainType->PinConnections.AddDefaulted_GetRef();
			Wire.SourceNodeIndex = i;
			Wire.TargetNodeIndex = i + 1;
			Wire.SourcePinName = Wire.TargetPinName = TEXT("PivotPosition");
		}
		MainType->Build(false);
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> MixChildA(BuildFixedOffsetTypeAsset(FVector(0.f, 100.f, 0.f), 70.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> MixChildB(BuildFixedOffsetTypeAsset(FVector(0.f, 300.f, 0.f), 90.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> MixParent(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		auto* MixNode = NewObject<UComposableCameraMixingCameraNode>(MixParent.Get());
		FComposableCameraMixingCameraNodeCameraDefinition SlotA;
		SlotA.CameraTypeAsset = MixChildA.Get();
		FComposableCameraMixingCameraNodeCameraDefinition SlotB;
		SlotB.CameraTypeAsset = MixChildB.Get();
		MixNode->Cameras = { SlotA, SlotB };

		MixParent->NodeTemplates = { MixNode };
		MixParent->NodePinOverrides.SetNum(1);
		auto& Exec = MixParent->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = 0;
		MixParent->ExecutionOrder.Add(0);
		MixParent->Build(false);
	}

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	{
		auto* PatchFOV = NewObject<UComposableCameraFieldOfViewNode>(PatchAsset.Get());
		PatchFOV->FieldOfView = 60.f;
		PatchAsset->NodeTemplates = { PatchFOV };
		PatchAsset->NodePinOverrides.SetNum(1);
		auto& Exec = PatchAsset->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = 0;
		PatchAsset->ExecutionOrder.Add(0);
		PatchAsset->Build(false);
	}

	// Snapshot UObject counts BEFORE runtime activation.
	const int32 BaselineNodes = CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass());
	const int32 BaselineInterps = CountLiveObjectsOfClass(UComposableCameraInterpolatorBase::StaticClass());
	const int32 BaselineSpheres = CountLiveObjectsOfClass(USphereComponent::StaticClass());

	FComposableCameraEvaluator Evaluator;
	Evaluator.BindContext(PCM, PCM);
	Evaluator.BuildFromTypeAsset(MainType.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();

	TestEqual(TEXT("5 camera node slots reserved"), Evaluator.CameraNodes.Num(), 5);
	for (int32 SlotIdx = 0; SlotIdx < Evaluator.CameraNodes.Num(); ++SlotIdx)
	{
		TestNull(TEXT("Zero cloned UObject camera node on native rig"), Evaluator.CameraNodes[SlotIdx].Get());
	}
	TestEqual(TEXT("5 native Arena node evaluator slots populated"), Evaluator.CameraNodeEvaluators.Num(), 5);
	for (int32 SlotIdx = 0; SlotIdx < Evaluator.CameraNodeEvaluators.Num(); ++SlotIdx)
	{
		const FComposableCameraNodeEvaluator* NodeEval = Evaluator.CameraNodeEvaluators[SlotIdx];
		if (!TestNotNull(TEXT("Node evaluator non-null"), NodeEval))
		{
			return false;
		}
		TestEqual(TEXT("Arena evaluator is 32B aligned"), static_cast<uint64>(reinterpret_cast<UPTRINT>(NodeEval) % 32u), 0ull);
	}

	for (int32 Frame = 0; Frame < 4; ++Frame)
	{
		Evaluator.InvalidateTickCache();
		const FComposableCameraPose Pose = Evaluator.TickEvaluator(1.f / 60.f);
		TestTrue(TEXT("Evaluated FOV matches node"), FMath::IsNearlyEqual(static_cast<float>(Pose.GetEffectiveFieldOfView()), 75.f, 1e-3f));
	}

	Evaluator.ResetState(FTransform::Identity);
	Evaluator.InvalidateTickCache();
	(void)Evaluator.TickEvaluator(1.f / 60.f);

	// Activate Mixing rig + PatchManager rig.
	AddExpectedError(TEXT("The number of weights"), EAutomationExpectedErrorFlags::Contains, 1);
	FComposableCameraEvaluator MixingEval;
	MixingEval.BindContext(PCM, PCM);
	MixingEval.BuildFromTypeAsset(MixParent.Get(), FComposableCameraParameterBlock{});
	MixingEval.BeginPlayEvaluator();
	MixingEval.InvalidateTickCache();
	(void)MixingEval.TickEvaluator(1.f / 60.f);

	UComposableCameraPatchManager* PatchMgr = PCM->GetGlobalPatchManager();
	if (!TestNotNull(TEXT("GlobalPatchManager exists"), PatchMgr))
	{
		return false;
	}
	FComposableCameraPatchActivateParams PatchParams;
	UComposableCameraPatchHandle* PatchHandle = PatchMgr->AddPatch(PatchAsset.Get(), PatchParams, FComposableCameraParameterBlock{});
	TestNotNull(TEXT("PatchHandle created"), PatchHandle);
	(void)PatchMgr->Apply(1.f / 60.f, FComposableCameraPose{}, /*bDeduplicateWithinFrame=*/false);

	// Verify ZERO runtime node / interpolator / sphere UObjects were allocated!
	TestEqual(TEXT("Zero UComposableCameraCameraNodeBase UObjects allocated at runtime"),
		CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass()), BaselineNodes);
	TestEqual(TEXT("Zero UComposableCameraInterpolatorBase UObjects allocated at runtime"),
		CountLiveObjectsOfClass(UComposableCameraInterpolatorBase::StaticClass()), BaselineInterps);
	TestEqual(TEXT("Zero USphereComponent UObjects spawned by ImpulseResolutionNode"),
		CountLiveObjectsOfClass(USphereComponent::StaticClass()), BaselineSpheres);

	PatchMgr->DestroyAll();
	MixingEval.StopEvaluation();
	MixingEval.TeardownNodes();
	Evaluator.StopEvaluation();
	Evaluator.TeardownNodes();
	return true;
}

// ============================================================================
// 2. Legacy custom UObject node fallback + [P1-2] per-frame vs persistent variables
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNodeEvaluatorLegacyFallbackAndVariableResetTest,
	"ComposableCameraSystem.NodeEvaluator.LegacyFallbackAndPerFrameVariableReset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEvaluatorLegacyFallbackAndVariableResetTest::RunTest(const FString& Parameters)
{
	FNodeEvalTestWorldScope WorldScope;
	AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	auto* CounterNode = NewObject<UComposableCameraReviewCounterNode>(Type.Get());
	auto* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(Type.Get());
	FOVNode->FieldOfView = 80.f;

	Type->NodeTemplates = { CounterNode, FOVNode };
	Type->NodePinOverrides.SetNum(2);
	for (int32 i = 0; i < 2; ++i)
	{
		auto& Exec = Type->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = i;
		Type->ExecutionOrder.Add(i);
	}

	// Persistent exposed variable ("Counter", bResetEveryFrame = false) + per-frame reset exposed variable ("FrameSeed", bResetEveryFrame = true).
	{
		FComposableCameraInternalVariable& PersistentVar = Type->ExposedVariables.AddDefaulted_GetRef();
		PersistentVar.VariableGuid = FGuid::NewGuid();
		PersistentVar.VariableName = TEXT("Counter");
		PersistentVar.VariableType = EComposableCameraPinType::Float;
		PersistentVar.InitialValueString = TEXT("10.0");
		PersistentVar.bResetEveryFrame = false;

		FComposableCameraInternalVariable& TransientVar = Type->ExposedVariables.AddDefaulted_GetRef();
		TransientVar.VariableGuid = FGuid::NewGuid();
		TransientVar.VariableName = TEXT("FrameSeed");
		TransientVar.VariableType = EComposableCameraPinType::Float;
		TransientVar.InitialValueString = TEXT("5.0");
		TransientVar.bResetEveryFrame = true;
	}
	Type->Build(false);

	FComposableCameraParameterBlock CallerParams;
	CallerParams.Values.FindOrAdd(TEXT("Counter")).Set(EComposableCameraPinType::Float, 100.f);
	CallerParams.Values.FindOrAdd(TEXT("FrameSeed")).Set(EComposableCameraPinType::Float, 42.f);

	const int32 BaselineNodes = CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass());

	FComposableCameraEvaluator Evaluator;
	Evaluator.BindContext(PCM, PCM);
	Evaluator.BuildFromTypeAsset(Type.Get(), CallerParams);
	Evaluator.BeginPlayEvaluator();

	// Only the 1 legacy node (CounterNode) should duplicate a UObject; FOVNode runs natively in Arena!
	TestEqual(TEXT("Only 1 UObject allocated for legacy custom node"),
		CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass()) - BaselineNodes, 1);

	const int32* FrameSeedOffset = Evaluator.OwnedRuntimeDataBlock->InternalVariableOffsets.Find(TEXT("FrameSeed"));
	if (!TestNotNull(TEXT("FrameSeed variable offset exists"), FrameSeedOffset))
	{
		return false;
	}

	for (int32 Step = 1; Step <= 3; ++Step)
	{
		// Mutate FrameSeed before tick to prove PerFrameVariableResetOps restores caller's 42.f without wiping Counter!
		Evaluator.OwnedRuntimeDataBlock->WriteValue<float>(*FrameSeedOffset, 999.f);
		Evaluator.InvalidateTickCache();
		const FComposableCameraPose Pose = Evaluator.TickEvaluator(1.f / 60.f);
		TestTrue(TEXT("Persistent Counter accumulates across frames without being wiped by FrameSeed reset"),
			FMath::IsNearlyEqual(static_cast<float>(Pose.Position.X), 100.f + static_cast<float>(Step), 1e-3f));
		TestTrue(TEXT("bResetEveryFrame variable restores caller seed 42.f"),
			FMath::IsNearlyEqual(Evaluator.OwnedRuntimeDataBlock->ReadValue<float>(*FrameSeedOffset), 42.f, 1e-3f));
	}

	Evaluator.ResetState(FTransform::Identity);
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose ResetPose = Evaluator.TickEvaluator(1.f / 60.f);
	TestTrue(TEXT("ResetState restores caller seed 100.f + 1 on first tick"),
		FMath::IsNearlyEqual(static_cast<float>(ResetPose.Position.X), 101.f, 1e-3f));

	Evaluator.StopEvaluation();
	Evaluator.TeardownNodes();
	return true;
}

// ============================================================================
// 3. [P0-1] SIMD-aligned struct copy from FInstancedPropertyBag & [P0-4] FloatInterval clamp
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNodeEvaluatorP0AlignmentAndIntervalGuardsTest,
	"ComposableCameraSystem.NodeEvaluator.AlignedPropertyBagAndFloatIntervalGuards",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEvaluatorP0AlignmentAndIntervalGuardsTest::RunTest(const FString& Parameters)
{
	// [P0-1]: FQuat is 16B-aligned SIMD struct; copying via CopyBagValueIntoBlock must never movaps-fault on +8 inline buffer.
	{
		FInstancedPropertyBag Bag;
		Bag.AddProperty(TEXT("SimdQuat"), EPropertyBagPropertyType::Struct, TBaseStructure<FQuat>::Get());
		const FQuat Expected(FRotator(15.f, 45.f, -20.f));
		Bag.SetValueStruct(TEXT("SimdQuat"), Expected);

		FComposableCameraParameterBlock Block;
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
			Bag,
			TEXT("SimdQuat"),
			EComposableCameraPinType::Struct,
			TBaseStructure<FQuat>::Get(),
			nullptr,
			Block);

		FQuat RoundTripped = FQuat::Identity;
		const FComposableCameraParameterValue* Entry = Block.Values.Find(TEXT("SimdQuat"));
		TestNotNull(TEXT("SIMD FQuat copied into ParameterBlock cleanly"), Entry);
		if (Entry)
		{
			if (Entry->Data.Num() == sizeof(FQuat))
			{
				FMemory::Memcpy(&RoundTripped, Entry->Data.GetData(), sizeof(FQuat));
			}
		}
		TestTrue(TEXT("SIMD FQuat round-tripped accurately"), RoundTripped.Equals(Expected, 1e-4));
	}

	// [P0-4]: Reversed FFloatInterval(500, 100) and zero FFloatInterval(0, 0) on HitchcockZoomNode & FocusPullNode.
	{
		FNodeEvalTestWorldScope WorldScope;
		AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
		AStaticMeshActor* Target = WorldScope.World->SpawnActor<AStaticMeshActor>(FVector(300.f, 0.f, 0.f), FRotator::ZeroRotator);

		TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		auto* Zoom = NewObject<UComposableCameraHitchcockZoomNode>(Type.Get());
		Zoom->bClampCameraDistance = true;
		Zoom->CameraDistanceClamp = FFloatInterval(0.f, 0.f); // Previously caused 0 distance -> divide-by-zero NaN!
		Zoom->PivotActor = Target;
		Zoom->InitialFOVOverride = 60.f;

		auto* Focus = NewObject<UComposableCameraFocusPullNode>(Type.Get());
		Focus->bClampFocusDistance = true;
		Focus->FocusDistanceClamp = FFloatInterval(500.f, 100.f); // Reversed Min > Max previously hit checkSlow!
		Focus->PivotActor = Target;

		Type->NodeTemplates = { Zoom, Focus };
		Type->NodePinOverrides.SetNum(2);
		for (int32 i = 0; i < 2; ++i)
		{
			auto& Exec = Type->FullExecChain.AddDefaulted_GetRef();
			Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
			Exec.CameraNodeIndex = i;
			Type->ExecutionOrder.Add(i);
		}
		Type->Build(false);

		FComposableCameraEvaluator Evaluator;
		Evaluator.BindContext(PCM, PCM);
		Evaluator.BuildFromTypeAsset(Type.Get(), FComposableCameraParameterBlock{});
		Evaluator.BeginPlayEvaluator();
		Evaluator.InvalidateTickCache();
		const FComposableCameraPose Pose = Evaluator.TickEvaluator(1.f / 60.f);

		TestTrue(TEXT("HitchcockZoom FOV is finite under (0,0) clamp"), FMath::IsFinite(Pose.GetEffectiveFieldOfView()));
		TestTrue(TEXT("FocusPull FocusDistance is finite and within [100, 500] under reversed interval"),
			FMath::IsFinite(Pose.FocusDistance) && Pose.FocusDistance >= 100.f - 1e-2f && Pose.FocusDistance <= 500.f + 1e-2f);

		Evaluator.StopEvaluation();
		Evaluator.TeardownNodes();
	}

	return true;
}

// ============================================================================
// 4. [P1-1] EvaluationTree frozen Inner transition & COW shared transition isolation
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FEvaluationTreeFrozenInnerAndCOWIsolationTest,
	"ComposableCameraSystem.NodeEvaluator.EvaluationTreeFrozenInnerAndCOWIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FEvaluationTreeFrozenInnerAndCOWIsolationTest::RunTest(const FString& Parameters)
{
	FNodeEvalTestWorldScope WorldScope;
	AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeA(BuildFixedOffsetTypeAsset(FVector(0.f, 0.f, 0.f)));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeB(BuildFixedOffsetTypeAsset(FVector(100.f, 0.f, 0.f)));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeC(BuildFixedOffsetTypeAsset(FVector(300.f, 0.f, 0.f)));

	UComposableCameraDirector* Dir = PCM->GetContextStack()->GetActiveDirector();
	if (!TestNotNull(TEXT("Active director exists"), Dir))
	{
		return false;
	}

	// Activate A (X=0), then B (X=100) over 1.0s LinearTransition.
	(void)Dir->ActivateNewCameraFromTypeAsset(PCM, TypeA.Get(), FComposableCameraParameterBlock{}, nullptr, FComposableCameraActivateParams{});
	++GFrameCounter;
	(void)Dir->Evaluate(0.016f);

	auto* TransAB = NewObject<UComposableCameraLinearTransition>(PCM);
	TransAB->SetTransitionTime(1.0f);
	TransAB->ResetTransitionState();
	(void)Dir->ActivateNewCameraFromTypeAsset(PCM, TypeB.Get(), FComposableCameraParameterBlock{}, TransAB, FComposableCameraActivateParams{});

	++GFrameCounter;
	const FComposableCameraPose MidAB = Dir->Evaluate(0.5f);
	TestTrue(TEXT("Mid-transition A->B at 0.5s sits at X=50"), FMath::IsNearlyEqual(MidAB.Position.X, 50.0, 1e-2));

	// Now activate C (X=300) with bFreezeSourceCamera = true over 1.0s LinearTransition!
	auto* TransToC = NewObject<UComposableCameraLinearTransition>(PCM);
	TransToC->SetTransitionTime(1.0f);
	TransToC->ResetTransitionState();
	FComposableCameraActivateParams FreezeParams;
	FreezeParams.bFreezeSourceCamera = true;
	(void)Dir->ActivateNewCameraFromTypeAsset(PCM, TypeC.Get(), FComposableCameraParameterBlock{}, TransToC, FreezeParams);

	// Advance 0.6s (if inner A->B had NOT frozen, A->B's remaining 0.5s would finish & collapse to X=100, giving Lerp(100, 300, 0.6)=220 instead of Lerp(50, 300, 0.6)=200!).
	++GFrameCounter;
	const FComposableCameraPose FrozenBlend = Dir->Evaluate(0.6f);
	TestTrue(TEXT("Frozen inner transition holds X=50 without advancing or collapsing (Lerp(50,300,0.6)=200)"),
		FMath::IsNearlyEqual(FrozenBlend.Position.X, 200.0, 1e-2));

	// Part B: COW shared inter-context Inner node isolation when an external SnapshotRoot holds the previous root.
	const FName TempCtx = PCM->PushTemporaryCameraContext(TEXT("COWTest"));
	UComposableCameraDirector* TempDir = PCM->GetContextStack()->GetDirectorForContext(TempCtx);
	if (!TestNotNull(TEXT("TempDir created"), TempDir))
	{
		return false;
	}
	auto* InterTrans = NewObject<UComposableCameraLinearTransition>(PCM);
	InterTrans->SetTransitionTime(1.0f);
	InterTrans->ResetTransitionState();
	(void)TempDir->ActivateNewCameraFromTypeAssetWithReferenceSource(
		PCM, TypeB.Get(), FComposableCameraParameterBlock{}, InterTrans, FComposableCameraActivateParams{}, Dir);

	// External snapshot holds TempDir's inter-context Inner root (RefCount > 1).
	TSharedPtr<FComposableCameraEvaluationTreeNode> ExternalSnapshot = TempDir->GetEvaluationTree()->GetRootNode();
	TestTrue(TEXT("Root is shared with ExternalSnapshot"), ExternalSnapshot.IsValid() && !ExternalSnapshot.IsUnique());

	// Mutate TempDir via camera-cut OnActivateNewCamera (replaces RightNode under inter-context root via COW).
	(void)TempDir->ActivateNewCameraFromTypeAsset(PCM, TypeC.Get(), FComposableCameraParameterBlock{}, nullptr, FComposableCameraActivateParams{});
	TSharedPtr<FComposableCameraEvaluationTreeNode> MutatedRoot = TempDir->GetEvaluationTree()->GetRootNode();
	TestTrue(TEXT("COW produced distinct root node"), MutatedRoot.IsValid() && MutatedRoot != ExternalSnapshot);
	TestTrue(TEXT("COW cloned independent zero-UObject TransitionEvaluator"),
		MutatedRoot->IsInner() && ExternalSnapshot->IsInner()
		&& MutatedRoot->AsInner().Transition == nullptr
		&& ExternalSnapshot->AsInner().Transition == nullptr
		&& MutatedRoot->AsInner().TransitionEvaluator.IsValid()
		&& ExternalSnapshot->AsInner().TransitionEvaluator.IsValid()
		&& MutatedRoot->AsInner().TransitionEvaluator != ExternalSnapshot->AsInner().TransitionEvaluator);

	// Evaluate BOTH roots on the same GFrameCounter with dt = 0.25s: neither transition may advance 0.5s!
	++GFrameCounter;
	FComposableCameraPose SnapPose, LivePose;
	ExternalSnapshot->EvaluateInto(0.25f, SnapPose);
	MutatedRoot->EvaluateInto(0.25f, LivePose);
	TestTrue(TEXT("External snapshot transition advanced once (remaining 0.75s)"),
		FMath::IsNearlyEqual(ExternalSnapshot->AsInner().TransitionEvaluator->GetRemainingTime(), 0.75f, 1e-3f));
	TestTrue(TEXT("Live root transition advanced once (remaining 0.75s)"),
		FMath::IsNearlyEqual(MutatedRoot->AsInner().TransitionEvaluator->GetRemainingTime(), 0.75f, 1e-3f));

	return true;
}

// ============================================================================
// 5. [P1-3] In-place modifier survives Evaluator::ResetState & [P1-5] PatchManager dedupe
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNodeEvaluatorInPlaceModifierResetAndPatchDedupeTest,
	"ComposableCameraSystem.NodeEvaluator.InPlaceModifierResetAndPatchDedupe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEvaluatorInPlaceModifierResetAndPatchDedupeTest::RunTest(const FString& Parameters)
{
	FNodeEvalTestWorldScope WorldScope;
	AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	// [P1-3]: In-place ModifyExistingInstance modifier overriding FieldOfView from 90 -> 55 must survive ResetState().
	TStrongObjectPtr<UComposableCameraTypeAsset> CamType(BuildFixedOffsetTypeAsset(FVector::ZeroVector, 90.f));

	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	auto* ModWrapper = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
	auto* ModTemplate = NewObject<UComposableCameraFieldOfViewNode>(ModWrapper);
	ModTemplate->FieldOfView = 55.f;
	ModWrapper->NodeTemplate = ModTemplate;
	ModWrapper->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	ModAsset->Modifiers.Add(ModWrapper);

	PCM->AddModifier(ModAsset.Get());
	UComposableCameraInstance* CamInst = PCM->ActivateNewCameraFromTypeAsset(
		CamType.Get(),
		nullptr,
		FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{});
	if (!TestNotNull(TEXT("Camera activated"), CamInst))
	{
		return false;
	}

	++GFrameCounter;
	FComposableCameraPose PoseBeforeReset = CamInst->TickCamera(1.f / 60.f);
	TestTrue(TEXT("In-place modifier sets FOV to 55 before ResetState"),
		FMath::IsNearlyEqual(static_cast<float>(PoseBeforeReset.GetEffectiveFieldOfView()), 55.f, 1e-3f));

	CamInst->GetEvaluator().ResetState(FTransform::Identity);
	++GFrameCounter;
	FComposableCameraPose PoseAfterReset = CamInst->TickCamera(1.f / 60.f);
	TestTrue(TEXT("In-place modifier still enforces FOV 55 after ResetState"),
		FMath::IsNearlyEqual(static_cast<float>(PoseAfterReset.GetEffectiveFieldOfView()), 55.f, 1e-3f));

	// [P1-5]: PatchManager::Apply same-frame deduplication vs non-deduplicated multi-step.
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> CounterPatch(NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	{
		auto* PatchNode = NewObject<UComposableCameraCameraOffsetNode>(CounterPatch.Get());
		PatchNode->CameraOffset = FVector(50.f, 0.f, 0.f);
		CounterPatch->NodeTemplates = { PatchNode };
		CounterPatch->NodePinOverrides.SetNum(1);
		auto& Exec = CounterPatch->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = 0;
		CounterPatch->ExecutionOrder.Add(0);
		CounterPatch->DefaultEnterDuration = 1.0f;
		CounterPatch->DefaultEaseType = EComposableCameraPatchEase::Linear;
		CounterPatch->Build(false);
	}

	UComposableCameraPatchManager* PatchMgr = PCM->GetGlobalPatchManager();
	FComposableCameraPatchActivateParams PatchParams;
	UComposableCameraPatchHandle* Handle = PatchMgr->AddPatch(CounterPatch.Get(), PatchParams, FComposableCameraParameterBlock{});
	if (!TestNotNull(TEXT("Patch added"), Handle))
	{
		return false;
	}

	++GFrameCounter;
	FComposableCameraPose BaseA;
	BaseA.Position = FVector(0.f, 0.f, 0.f);
	FComposableCameraPose BaseB;
	BaseB.Position = FVector(1000.f, 0.f, 0.f);

	const FComposableCameraPose OutA = PatchMgr->Apply(0.5f, BaseA, /*bDeduplicateWithinFrame=*/true);
	const FComposableCameraPose OutB = PatchMgr->Apply(0.5f, BaseB, /*bDeduplicateWithinFrame=*/true);
	// PatchPose sits at X=50. At t=0.5 / 1.0 Linear enter, alpha = 0.5 -> Lerp(0, 50, 0.5) = 25 on BaseA,
	// and Lerp(1000, 50, 0.5) = 525 on BaseB (not alpha=1.0 -> 50.0!).
	TestTrue(TEXT("First Apply in frame advances alpha to 0.5 (+25 X)"), FMath::IsNearlyEqual(OutA.Position.X, 25.0, 1e-2));
	TestTrue(TEXT("Second deduplicated Apply in same frame re-applies alpha 0.5 (Lerp(1000,50,0.5)=525) without double-advancing"),
		FMath::IsNearlyEqual(OutB.Position.X, 525.0, 1e-2));

	// Non-deduplicated Apply on the SAME GFrameCounter must advance alpha to 1.0 (+50 X) without stale tick-cache skip!
	const FComposableCameraPose OutC = PatchMgr->Apply(0.5f, BaseA, /*bDeduplicateWithinFrame=*/false);
	TestTrue(TEXT("Non-deduplicated Apply in same frame invalidates tick cache and reaches alpha 1.0 (+50 X)"),
		FMath::IsNearlyEqual(OutC.Position.X, 50.0, 1e-2));

	PatchMgr->DestroyAll();
	return true;
}

// ============================================================================
// 6. [P1-6] ContextStack promoted Base insertion & [P1-8] TransitionTable 4-tier priority
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FContextStackAndTransitionTablePriorityTest,
	"ComposableCameraSystem.NodeEvaluator.ContextStackPromotedBaseAndTransitionTablePriority",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FContextStackAndTransitionTablePriorityTest::RunTest(const FString& Parameters)
{
	// [P1-6]: ContextStack after EnsureContext promotes Base above a temporary/external context.
	{
		FNodeEvalTestWorldScope WorldScope;
		AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
		UComposableCameraContextStack* Stack = PCM ? const_cast<UComposableCameraContextStack*>(PCM->GetContextStack()) : nullptr;
		const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
		if (!TestNotNull(TEXT("Stack valid"), Stack) || Settings->ContextNames.IsEmpty())
		{
			return false;
		}
		const FName BaseName = Settings->ContextNames[0];
		const FName DormantTop = Stack->PushTemporaryContext(PCM, TEXT("Dormant"));
		TestTrue(TEXT("Temporary context pushed"), !DormantTop.IsNone());

		// Promote Base back to top: stack is now [Dormant(0), Base(1)].
		(void)Stack->EnsureContext(PCM, BaseName);
		TestEqual(TEXT("Base is active top"), Stack->GetActiveContextName(), BaseName);

		// FindLowestExternalContextAbove([]) must return NAME_None (never Dormant(0) below Base!).
		TestEqual(TEXT("No external context exists above promoted Base"),
			Stack->FindLowestExternalContextAbove(TConstArrayView<FName>{}), FName(NAME_None));

		// Pushing with InsertBelowContextName = Dormant(0) must insert at index 0 (keeping Base at top!).
		const FName InsertedBelowZero = Stack->PushTemporaryContext(PCM, TEXT("BelowZero"), DormantTop);
		TestTrue(TEXT("Inserted below index 0"), !InsertedBelowZero.IsNone());
		TestEqual(TEXT("Base remains active top after inserting below index-0 context"),
			Stack->GetActiveContextName(), BaseName);
	}

	// [P1-8]: TransitionTable 4-tier priority: Exact+Tag (4) > Exact (3) > Tag (2) > Wildcard (1).
	{
		FGameplayTag TestTag;
		for (const FName CandidateTagName : { FName(TEXT("InputTag")), FName(TEXT("Camera")) })
		{
			TestTag = FGameplayTag::RequestGameplayTag(CandidateTagName, /*ErrorIfNotFound=*/false);
			if (TestTag.IsValid())
			{
				break;
			}
		}
		FGameplayTagContainer AllTags;
		UGameplayTagsManager::Get().RequestAllGameplayTags(AllTags, /*bOnlyIncludeDictionaryTags=*/false);
		if (!TestTag.IsValid() && AllTags.Num() > 0)
		{
			TestTag = AllTags.First();
		}

		if (TestTag.IsValid())
		{
			TStrongObjectPtr<UComposableCameraTypeAsset> CamA(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
			CamA->CameraTags.AddTag(TestTag);
			TStrongObjectPtr<UComposableCameraTypeAsset> CamB(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

			TStrongObjectPtr<UComposableCameraTransitionTableDataAsset> Table(
				NewObject<UComposableCameraTransitionTableDataAsset>(GetTransientPackage()));

			auto* GenericLinear = NewObject<UComposableCameraLinearTransition>(Table.Get());
			GenericLinear->SetTransitionTime(1.5f);
			auto* TaggedLinear = NewObject<UComposableCameraLinearTransition>(Table.Get());
			TaggedLinear->SetTransitionTime(0.25f);

			// Entry 0: Exact -> Exact (score 3 + 3 = 6), declared FIRST.
			FComposableCameraTransitionTableEntry& EntryExact = Table->Entries.AddDefaulted_GetRef();
			EntryExact.SourceTypeAsset = CamA.Get();
			EntryExact.TargetTypeAsset = CamB.Get();
			EntryExact.Transition = GenericLinear;

			// Entry 1: Exact+Tag -> Exact (score 4 + 3 = 7), declared SECOND.
			FComposableCameraTransitionTableEntry& EntryExactPlusTag = Table->Entries.AddDefaulted_GetRef();
			EntryExactPlusTag.SourceTypeAsset = CamA.Get();
			EntryExactPlusTag.SourceTagQuery = FGameplayTagQuery::MakeQuery_MatchAnyTags(FGameplayTagContainer(TestTag));
			EntryExactPlusTag.TargetTypeAsset = CamB.Get();
			EntryExactPlusTag.Transition = TaggedLinear;

			Table->PreloadPresets();
			UComposableCameraTransitionBase* Matched = Table->FindTransition(CamA.Get(), CamB.Get());
			TestEqual(TEXT("Exact+Tag (score 7) beats earlier Exact (score 6)"),
				Matched, static_cast<UComposableCameraTransitionBase*>(TaggedLinear));
		}
	}

	return true;
}

// ============================================================================
// 7. Q3 LookAtNode Soft without SoftLookAtWeight, Q2 ImpulseResolutionNode,
//    [P1-11] AngleInterpRotation & [P1-17] 3-part ScreenSpacePivot LiveEdit
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FNodeEvaluatorLookAtImpulseMathAndThreePartLiveEditTest,
	"ComposableCameraSystem.NodeEvaluator.LookAtImpulseMathAndThreePartLiveEdit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FNodeEvaluatorLookAtImpulseMathAndThreePartLiveEditTest::RunTest(const FString& Parameters)
{
	// [P1-11]: AngleInterpRotation shortest-arc across [0, 360) 350 deg & 10 deg -> 0 deg (never 180 deg).
	{
		const TArray<FRotator> Rotations = { FRotator(0.f, 350.f, 0.f), FRotator(0.f, 10.f, 0.f) };
		const TArray<float> Weights = { 0.5f, 0.5f };
		const FRotator Blended = ComposableCameraSystem::AngleInterpRotation(Rotations, Weights);
		TestTrue(TEXT("AngleInterpRotation(350, 10) blends along shortest arc to 0 deg"),
			FMath::Abs(FRotator::NormalizeAxis(Blended.Yaw)) < 1e-2);
	}

	FNodeEvalTestWorldScope WorldScope;
	AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	// Q3: LookAtNode Soft mode without SoftLookAtWeight (null interpolator = pure dead-zone cone; IIR interpolator = smooth pull).
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> LookType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		auto* LookNode = NewObject<UComposableCameraLookAtNode>(LookType.Get());
		LookNode->LookAtType = EComposableCameraLookAtType::ByPosition;
		LookNode->LookAtPosition = FVector(1000.f, 0.f, 0.f); // Target along +X (Yaw = 0)
		LookNode->LookAtConstraintType = EComposableCameraLookAtConstraintType::Soft;
		LookNode->SoftLookAtRange = 15.f;
		LookNode->SoftLookAtInterpolator = nullptr;

		LookType->NodeTemplates = { LookNode };
		LookType->NodePinOverrides.SetNum(1);
		auto& Exec = LookType->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = 0;
		LookType->ExecutionOrder.Add(0);
		LookType->Build(false);

		FComposableCameraEvaluator Eval;
		Eval.BindContext(PCM, PCM);
		Eval.BuildFromTypeAsset(LookType.Get(), FComposableCameraParameterBlock{});
		Eval.BeginPlayEvaluator();

		// Inside 15 deg cone (Yaw = 10): pure dead-zone leaves Yaw untouched at 10!
		FComposableCameraPose InputInside;
		InputInside.Rotation = FRotator(0.f, 10.f, 0.f);
		Eval.InvalidateTickCache();
		const FComposableCameraPose OutInside = Eval.TickWithInputPose(1.f / 60.f, InputInside);
		TestTrue(TEXT("Soft LookAt without interpolator preserves rotation inside dead-zone cone"),
			FMath::IsNearlyEqual(FRotator::NormalizeAxis(OutInside.Rotation.Yaw), 10.0, 1e-2));

		// Outside 15 deg cone (Yaw = 40): clamps to cone rim (15 deg)!
		FComposableCameraPose InputOutside;
		InputOutside.Rotation = FRotator(0.f, 40.f, 0.f);
		Eval.InvalidateTickCache();
		const FComposableCameraPose OutOutside = Eval.TickWithInputPose(1.f / 60.f, InputOutside);
		TestTrue(TEXT("Soft LookAt without interpolator clamps outside rotation to 15 deg rim"),
			FMath::IsNearlyEqual(FRotator::NormalizeAxis(OutOutside.Rotation.Yaw), 15.0, 0.2));

		Eval.StopEvaluation();
		Eval.TeardownNodes();
	}

	// Q2: ImpulseResolutionNode downstream of CameraOffsetNode accumulates displacement and returns smoothly to rest.
	{
		AComposableCameraImpulseSphere* Sphere = WorldScope.World->SpawnActor<AComposableCameraImpulseSphere>(
			FVector(-100.f, 0.f, 0.f), FRotator::ZeroRotator);
		Sphere->Radius = 500.f;
		if (USphereComponent* SphereComp = Sphere->FindComponentByClass<USphereComponent>())
		{
			SphereComp->SetSphereRadius(500.f);
		}
		Sphere->ForceCurve.GetRichCurve()->AddKey(0.f, 1000.f);
		Sphere->ForceCurve.GetRichCurve()->AddKey(500.f, 0.f);

		TStrongObjectPtr<UComposableCameraTypeAsset> ImpulseType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		auto* Offset = NewObject<UComposableCameraCameraOffsetNode>(ImpulseType.Get());
		Offset->CameraOffset = FVector::ZeroVector; // Rewrites Position to (0,0,0) every frame!
		auto* Impulse = NewObject<UComposableCameraImpulseResolutionNode>(ImpulseType.Get());
		Impulse->VelocityDamping = 3.0f;

		ImpulseType->NodeTemplates = { Offset, Impulse };
		ImpulseType->NodePinOverrides.SetNum(2);
		for (int32 i = 0; i < 2; ++i)
		{
			auto& Exec = ImpulseType->FullExecChain.AddDefaulted_GetRef();
			Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
			Exec.CameraNodeIndex = i;
			ImpulseType->ExecutionOrder.Add(i);
		}
		ImpulseType->Build(false);

		FComposableCameraEvaluator Eval;
		Eval.BindContext(PCM, PCM);
		Eval.BuildFromTypeAsset(ImpulseType.Get(), FComposableCameraParameterBlock{});
		Eval.BeginPlayEvaluator();

		FComposableCameraPose LastPose;
		for (int32 Step = 0; Step < 15; ++Step)
		{
			Eval.InvalidateTickCache();
			LastPose = Eval.TickEvaluator(1.f / 60.f);
		}
		const double DisplacedX = LastPose.Position.X;
		TestTrue(TEXT("ImpulseResolutionNode displaces camera along +X even downstream of CameraOffsetNode"),
			DisplacedX > 1.0);

		// Pause (dt = 0) must hold displaced offset rather than snapping back to 0!
		Eval.InvalidateTickCache();
		const FComposableCameraPose PausedPose = Eval.TickEvaluator(0.f);
		TestTrue(TEXT("ImpulseOffset holds steady when DeltaTime == 0"),
			FMath::IsNearlyEqual(PausedPose.Position.X, DisplacedX, 1e-3));

		// Move sphere far away; offset decays smoothly back toward 0.
		Sphere->SetActorLocation(FVector(-50000.f, 0.f, 0.f));
		for (int32 Step = 0; Step < 120; ++Step)
		{
			Eval.InvalidateTickCache();
			LastPose = Eval.TickEvaluator(1.f / 30.f);
		}
		TestTrue(TEXT("ImpulseOffset decays back toward rest after leaving force field"),
			FMath::Abs(LastPose.Position.X) < DisplacedX * 0.1);

		Eval.StopEvaluation();
		Eval.TeardownNodes();
	}

	// [P1-17]: 3-part nested struct->subobject->leaf pin declaration & LiveEdit override on ScreenSpacePivotNode.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> SSType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		auto* SSNode = NewObject<UComposableCameraScreenSpacePivotNode>(SSType.Get());
		auto* XIIR = NewObject<UComposableCameraIIRInterpolator>(SSNode);
		XIIR->Speed = 2.f;
		SSNode->TranslationParams.XInterpolator = XIIR;

		TArray<FComposableCameraNodePinDeclaration> Pins;
		SSNode->GatherAllPinDeclarations(Pins);
		const bool bHasThreePartPin = Pins.ContainsByPredicate([](const FComposableCameraNodePinDeclaration& P)
		{
			return P.PinName == TEXT("TranslationParams.XInterpolator.Speed");
		});
		const bool bHasCameraDistancePin = Pins.ContainsByPredicate([](const FComposableCameraNodePinDeclaration& P)
		{
			return P.PinName == TEXT("TranslationParams.CameraDistance");
		});
		TestTrue(TEXT("ScreenSpacePivotNode declares 3-part TranslationParams.XInterpolator.Speed pin"), bHasThreePartPin);
		TestTrue(TEXT("ScreenSpacePivotNode declares TranslationParams.CameraDistance pin"), bHasCameraDistancePin);

		SSType->NodeTemplates = { SSNode };
		SSType->NodePinOverrides.SetNum(1);
		auto& Exec = SSType->FullExecChain.AddDefaulted_GetRef();
		Exec.EntryType = EComposableCameraExecEntryType::CameraNode;
		Exec.CameraNodeIndex = 0;
		SSType->ExecutionOrder.Add(0);
		SSType->Build(false);

		FComposableCameraEvaluator Eval;
		Eval.BindContext(PCM, PCM);
		Eval.BuildFromTypeAsset(SSType.Get(), FComposableCameraParameterBlock{});
		Eval.BeginPlayEvaluator();

		TStrongObjectPtr<UComposableCameraScreenSpacePivotNode> TrialValues(
			DuplicateObject<UComposableCameraScreenSpacePivotNode>(SSNode, GetTransientPackage()));
		CastChecked<UComposableCameraIIRInterpolator>(TrialValues->TranslationParams.XInterpolator)->Speed = 25.f;
		FProperty* TranslationParamsProp = FindFProperty<FProperty>(
			UComposableCameraScreenSpacePivotNode::StaticClass(),
			GET_MEMBER_NAME_CHECKED(UComposableCameraScreenSpacePivotNode, TranslationParams));
		TestTrue(TEXT("SetNodeLiveEditProperty succeeds on TranslationParams"),
			Eval.SetNodeLiveEditProperty(0, TranslationParamsProp, TrialValues.Get()));
		TestTrue(TEXT("NodeHasLiveEditOverrides reports true"), Eval.NodeHasLiveEditOverrides(0));

		const FComposableCameraDebugSnapshot Snap = Eval.SnapshotDebugState();
		bool bFoundUpdatedThreePartInSnapshot = false;
		if (Snap.NodeEntries.Num() == 1)
		{
			for (const auto& ParamEntry : Snap.NodeEntries[0].ParameterValues)
			{
				if (ParamEntry.ParameterName == TEXT("TranslationParams.XInterpolator.Speed")
					&& ParamEntry.Value.Contains(TEXT("25")))
				{
					bFoundUpdatedThreePartInSnapshot = true;
					break;
				}
			}
		}
		TestTrue(TEXT("SnapshotDebugState exports LiveEdit 3-part Speed=25"), bFoundUpdatedThreePartInSnapshot);

		Eval.StopEvaluation();
		Eval.TeardownNodes();
	}

	return true;
}

// ============================================================================
// 8. Transition-Level Evaluators: Zero-UObject Camera Switches, COW & Fallback
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FTransitionEvaluatorZeroUObjectAndFallbackTest,
	"ComposableCameraSystem.NodeEvaluator.ZeroUObjectTransitionEvaluators",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FTransitionEvaluatorZeroUObjectAndFallbackTest::RunTest(const FString& Parameters)
{
	FNodeEvalTestWorldScope WorldScope;
	AComposableCameraPlayerCameraManager* PCM = WorldScope.SpawnInitializedPCM();
	if (!TestNotNull(TEXT("PCM spawned"), PCM))
	{
		return false;
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeA(BuildFixedOffsetTypeAsset(FVector(0.0, 0.0, 0.0), 80.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeB(BuildFixedOffsetTypeAsset(FVector(200.0, 0.0, 0.0), 100.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeC(BuildFixedOffsetTypeAsset(FVector(400.0, 100.0, 0.0), 90.f));
	TypeA->bDefaultPreserveCameraPose = false;
	TypeB->bDefaultPreserveCameraPose = false;
	TypeC->bDefaultPreserveCameraPose = false;

	// Author EnterTransition + ExitTransition directly on TypeAssets to verify Evaluator::BuildFromTypeAsset
	// and ContextStack::PopActiveContext never DuplicateObject them!
	auto* AuthoredEnterEase = NewObject<UComposableCameraEaseTransition>(TypeB.Get());
	AuthoredEnterEase->SetTransitionTime(0.5f);
	AuthoredEnterEase->Exp = 2.0f;
	TypeB->EnterTransition = AuthoredEnterEase;

	auto* AuthoredExitSmooth = NewObject<UComposableCameraSmoothTransition>(TypeC.Get());
	AuthoredExitSmooth->SetTransitionTime(0.4f);
	AuthoredExitSmooth->bSmootherStep = true;
	TypeC->ExitTransition = AuthoredExitSmooth;

	// Pre-author preset assets for every built-in transition family (including composite DrivingTransition & PathGuided Rail).
	ACameraRig_Rail* Rail = WorldScope.World->SpawnActor<ACameraRig_Rail>(FVector(0.f, 50.f, 0.f), FRotator::ZeroRotator);
	if (Rail && Rail->GetRailSplineComponent())
	{
		USplineComponent* Spline = Rail->GetRailSplineComponent();
		Spline->ClearSplinePoints(false);
		Spline->AddSplinePoint(FVector(50.f, 50.f, 0.f), ESplineCoordinateSpace::World, false);
		Spline->AddSplinePoint(FVector(150.f, 50.f, 0.f), ESplineCoordinateSpace::World, true);
	}

	auto MakePreset = [](UComposableCameraTransitionBase* Inner) -> TStrongObjectPtr<UComposableCameraTransitionDataAsset>
	{
		TStrongObjectPtr<UComposableCameraTransitionDataAsset> Asset(NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage()));
		Inner->Rename(nullptr, Asset.Get());
		Asset->Transition = Inner;
		return Asset;
	};

	auto* LinearT = NewObject<UComposableCameraLinearTransition>(GetTransientPackage());
	LinearT->SetTransitionTime(0.4f);
	auto PresetLinear = MakePreset(LinearT);

	auto* CubicT = NewObject<UComposableCameraCubicTransition>(GetTransientPackage());
	CubicT->SetTransitionTime(0.4f);
	auto PresetCubic = MakePreset(CubicT);

	auto* CylT = NewObject<UComposableCameraCylindricalTransition>(GetTransientPackage());
	CylT->SetTransitionTime(0.4f);
	auto PresetCyl = MakePreset(CylT);

	auto* InertialT = NewObject<UComposableCameraInertializedTransition>(GetTransientPackage());
	InertialT->SetTransitionTime(0.4f);
	auto PresetInertial = MakePreset(InertialT);

	auto* SplineT = NewObject<UComposableCameraSplineTransition>(GetTransientPackage());
	SplineT->SetTransitionTime(0.4f);
	auto PresetSpline = MakePreset(SplineT);

	auto* GuidedT = NewObject<UComposableCameraPathGuidedTransition>(GetTransientPackage());
	GuidedT->SetTransitionTime(0.6f);
	GuidedT->Type = EComposableCameraPathGuidedTransitionType::Inertialized;
	GuidedT->RailActor = Rail;
	GuidedT->DrivingTransition = NewObject<UComposableCameraSmoothTransition>(GuidedT);
	GuidedT->DrivingTransition->SetTransitionTime(0.6f);
	auto PresetGuided = MakePreset(GuidedT);

	AActor* Subject = WorldScope.World->SpawnActor<AStaticMeshActor>(FVector(100.f, 0.f, 0.f), FRotator::ZeroRotator);
	auto* CompPresT = NewObject<UComposableCameraCompositionPreservingTransition>(GetTransientPackage());
	CompPresT->SetTransitionTime(0.5f);
	CompPresT->SubjectActorSource = EComposableCameraActorInputSource::ExplicitActor;
	CompPresT->SubjectActor = Subject;
	CompPresT->DrivingTransition = NewObject<UComposableCameraLinearTransition>(CompPresT);
	CompPresT->DrivingTransition->SetTransitionTime(0.5f);
	auto PresetCompPres = MakePreset(CompPresT);

	auto* DeoccT = NewObject<UComposableCameraDynamicDeocclusionTransition>(GetTransientPackage());
	DeoccT->SetTransitionTime(0.5f);
	DeoccT->DrivingTransition = NewObject<UComposableCameraEaseTransition>(DeoccT);
	DeoccT->DrivingTransition->SetTransitionTime(0.5f);
	auto PresetDeocc = MakePreset(DeoccT);

	ACameraActor* ExternalCamActor = WorldScope.World->SpawnActor<ACameraActor>(FVector(500.f, 0.f, 0.f), FRotator::ZeroRotator);

	// Baseline live UComposableCameraTransitionBase UObject count AFTER all authored assets exist.
	const int32 BaselineTransitionUObjects = CountLiveObjectsOfClass(UComposableCameraTransitionBase::StaticClass());
	const int32 BaselineNodeUObjects = CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass());

	// 1. Activate TypeA (cut), then TypeB (uses TypeB->EnterTransition Ease), then cycle through all built-in presets!
	PCM->ActivateNewCameraFromTypeAsset(TypeA.Get(), nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{});
	++GFrameCounter;
	PCM->UpdateCamera(0.016f);

	PCM->ActivateNewCameraFromTypeAsset(TypeB.Get(), nullptr, FComposableCameraActivateParams{}, FComposableCameraParameterBlock{});
	++GFrameCounter;
	PCM->UpdateCamera(0.1f);

	const TArray<UComposableCameraTransitionDataAsset*> AllBuiltInPresets = {
		PresetLinear.Get(),
		PresetCubic.Get(),
		PresetCyl.Get(),
		PresetInertial.Get(),
		PresetSpline.Get(),
		PresetGuided.Get(),
		PresetCompPres.Get(),
		PresetDeocc.Get()
	};
	for (int32 Index = 0; Index < AllBuiltInPresets.Num(); ++Index)
	{
		UComposableCameraTypeAsset* NextType = (Index % 2 == 0) ? TypeA.Get() : TypeB.Get();
		FComposableCameraActivateParams Params;
		Params.bFreezeSourceCamera = (Index % 3 == 0); // Exercises COW CloneFrozenSubtree + CloneEvaluator too!
		PCM->ActivateNewCameraFromTypeAsset(NextType, AllBuiltInPresets[Index], Params, FComposableCameraParameterBlock{});
		++GFrameCounter;
		PCM->UpdateCamera(0.1f);
		++GFrameCounter;
		PCM->UpdateCamera(0.25f);
	}

	// 2. Push temporary context with Composite PathGuided transition + external COW snapshot + PopActiveContext (uses TypeC->ExitTransition Smooth).
	const FName TempCtx = PCM->PushTemporaryCameraContext(TEXT("ZeroUObjTransCtx"));
	PCM->ActivateNewCameraFromTypeAsset(TypeC.Get(), PresetGuided.Get(), FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TempCtx);
	++GFrameCounter;
	PCM->UpdateCamera(0.1f);

	// Hold external snapshot reference across an intra-context switch to force CloneTreeNodeForMutation on PathGuided's composite DrivingEvaluator!
	UComposableCameraDirector* TempDir = PCM->GetContextStack()->GetDirectorForContext(TempCtx);
	TSharedPtr<FComposableCameraEvaluationTreeNode> HeldSnapshot = TempDir ? TempDir->GetEvaluationTree()->GetRootNode() : nullptr;
	PCM->ActivateNewCameraFromTypeAsset(TypeB.Get(), PresetCompPres.Get(), FComposableCameraActivateParams{}, FComposableCameraParameterBlock{}, TempCtx);
	++GFrameCounter;
	PCM->UpdateCamera(0.1f);
	HeldSnapshot.Reset();

	PCM->TerminateCurrentCamera();
	++GFrameCounter;
	PCM->UpdateCamera(0.1f);

	const int32 PostTypeAssetActivationsNodeUObjects = CountLiveObjectsOfClass(UComposableCameraCameraNodeBase::StaticClass());
	TestEqual(TEXT("Zero UComposableCameraCameraNodeBase UObjects allocated across all TypeAsset camera activations"),
		PostTypeAssetActivationsNodeUObjects, BaselineNodeUObjects);

	// 3. Engine SetViewTargetWithBlend (ViewTargetTransition evaluator directly from FViewTargetTransitionParams) + return blend!
	FViewTargetTransitionParams VTParams;
	VTParams.BlendTime = 0.3f;
	VTParams.BlendFunction = VTBlend_Cubic;
	PCM->SetViewTarget(ExternalCamActor, VTParams);
	++GFrameCounter;
	PCM->UpdateCamera(0.1f);
	PCM->SetViewTarget(Subject, VTParams);
	++GFrameCounter;
	PCM->UpdateCamera(0.5f);
	++GFrameCounter;
	PCM->UpdateCamera(0.5f);

	const int32 FinalTransitionUObjects = CountLiveObjectsOfClass(UComposableCameraTransitionBase::StaticClass());
	TestEqual(TEXT("Zero UComposableCameraTransitionBase UObjects allocated across all 11 built-in transitions, COW splits, context pops, and SetViewTarget blends"),
		FinalTransitionUObjects, BaselineTransitionUObjects);
	TestTrue(TEXT("Authored EnterTransition template remained untouched at Percentage == 0"),
		FMath::IsNearlyZero(AuthoredEnterEase->GetPercentage()) && !AuthoredEnterEase->IsFinished());

	// 4. Custom UComposableCameraTransitionBase subclass (UComposableCameraTestTransition) routes through FLegacyUObjectTransitionEvaluator,
	// cloning when activated through Director so the authored template stays untouched.
	TStrongObjectPtr<UComposableCameraTestTransition> CustomTemplate(NewObject<UComposableCameraTestTransition>(GetTransientPackage()));
	CustomTemplate->BlendFactor = 0.25f;
	TestFalse(TEXT("Custom UComposableCameraTransitionBase subclass reports HasNativeTransitionEvaluator() == false"),
		CustomTemplate->HasNativeTransitionEvaluator());

	UComposableCameraDirector* BaseDir = PCM->GetContextStack()->GetActiveDirector();
	if (TestNotNull(TEXT("BaseDir valid"), BaseDir))
	{
		// Flush any remaining inter-context pop blend on BaseDir directly before testing intra-context custom transition.
		++GFrameCounter;
		(void)BaseDir->Evaluate(1.0f);

		(void)BaseDir->ActivateNewCameraFromTypeAsset(
			PCM, TypeA.Get(), FComposableCameraParameterBlock{}, nullptr, FComposableCameraActivateParams{});
		++GFrameCounter;
		(void)BaseDir->Evaluate(0.016f);

		(void)BaseDir->ActivateNewCameraFromTypeAsset(
			PCM, TypeB.Get(), FComposableCameraParameterBlock{}, CustomTemplate.Get(), FComposableCameraActivateParams{});
		const auto& Root = BaseDir->GetEvaluationTree()->GetRootNode();
		TestTrue(TEXT("Director built FLegacyUObjectTransitionEvaluator cloning CustomTemplate"),
			Root.IsValid() && Root->IsInner()
			&& Root->AsInner().TransitionEvaluator.IsValid()
			&& Root->AsInner().TransitionEvaluator->GetLegacyUObjectTransition() != nullptr
			&& Root->AsInner().TransitionEvaluator->GetLegacyUObjectTransition() != CustomTemplate.Get());

		++GFrameCounter;
		const FComposableCameraPose CustomBlended = BaseDir->Evaluate(0.1f);
		TestTrue(TEXT("Custom legacy transition blends Lerp(0, 200, 0.25) = 50"),
			FMath::IsNearlyEqual(CustomBlended.Position.X, 50.0, 1e-2));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
