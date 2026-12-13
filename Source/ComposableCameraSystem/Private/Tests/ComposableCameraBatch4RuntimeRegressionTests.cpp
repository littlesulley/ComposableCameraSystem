// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "CineCameraComponent.h"
#include "Components/SphereComponent.h"
#include "Core/ComposableCameraAutoDirectorComponent.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "Engine/Engine.h"
#include "Engine/Scene.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "Interpolator/ComposableCameraSpringDamperInterpolator.h"
#include "LevelSequence.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "LevelSequence/ComposableCameraTypeAssetReference.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "MovieScene.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraDirectionalKickNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraOcclusionFadeNode.h"
#include "Nodes/ComposableCameraPivotRotateNode.h"
#include "Nodes/ComposableCameraScreenSpacePivotNode.h"
#include "Nodes/ComposableCameraSetRotationNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "Patches/ComposableCameraShakeSourceComponent.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#if WITH_EDITOR
#include "UObject/SavePackage.h"
#endif
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	class FBatch4RecordingReferenceCollector final : public FReferenceCollector
	{
	public:
		TArray<UObject*> Collected;

		virtual void HandleObjectReference(
			UObject*& InObject,
			const UObject* InReferencingObject,
			const FProperty* InReferencingProperty) override
		{
			if (InObject)
			{
				Collected.Add(InObject);
			}
		}

		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
	};
}

// ============================================================================
// 1. [P0-MS-01] ReseedDataBlockFromCompiledLayout prunes dynamic slots
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ReseedDataBlockPrunesDynamicSlotsTest,
	"ComposableCameraSystem.Batch4.Runtime.ReseedDataBlockPrunesDynamicSlots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ReseedDataBlockPrunesDynamicSlotsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovNode->FieldOfView = 70.f;
	TypeAsset->NodeTemplates.Add(FovNode);
	TypeAsset->NodePinOverrides.AddDefaulted();

	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});
	UTEST_TRUE("OwnedRuntimeDataBlock allocated", Evaluator.OwnedRuntimeDataBlock.IsValid());

	FComposableCameraRuntimeDataBlock& DB = *Evaluator.OwnedRuntimeDataBlock;
	const int32 BaseStorageSize = DB.Storage.Num();
	const int32 BaseStructCount = DB.StructSlots.Num();

	// Allocate dynamic override slots for POD, Actor, Object, and non-POD Struct.
	const int32 DynFloatOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, FComposableCameraPinKey{ 0, TEXT("DynFloat") },
		EComposableCameraPinType::Float, nullptr);
	const int32 DynActorOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, FComposableCameraPinKey{ 0, TEXT("DynActor") },
		EComposableCameraPinType::Actor, nullptr);
	const int32 DynObjectOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, FComposableCameraPinKey{ 0, TEXT("DynObject") },
		EComposableCameraPinType::Object, nullptr);
	const int32 DynStructOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, FComposableCameraPinKey{ 0, TEXT("DynStruct") },
		EComposableCameraPinType::Struct, FComposableCameraShot::StaticStruct());

	UTEST_TRUE("Dynamic float slot allocated past seed", DynFloatOff >= BaseStorageSize);
	UTEST_TRUE("Dynamic actor slot registered", DB.ActorReferenceSlots.Contains(DynActorOff));
	UTEST_TRUE("Dynamic object slot registered", DB.ObjectReferenceSlots.Contains(DynObjectOff));
	UTEST_TRUE("Dynamic struct slot allocated", DB.IsStructSlotOffset(DynStructOff));
	UTEST_TRUE("Dynamic struct shape registered", DB.SlotShapes.Contains(DynStructOff));

#if WITH_EDITOR
	const int32 DynLiveEditOff = DB.GetOrAllocateOverrideSlot(
		DB.LiveEditOverrideOffsets, FComposableCameraPinKey{ 0, TEXT("FieldOfView") },
		EComposableCameraPinType::Float, nullptr);
	UTEST_TRUE("Dynamic LiveEdit slot allocated", DynLiveEditOff >= BaseStorageSize);
#endif

	Evaluator.ResetState(FTransform::Identity);

	UTEST_EQUAL("Storage shrunk back to seed size", DB.Storage.Num(), BaseStorageSize);
	UTEST_EQUAL("StructSlots shrunk back to seed count", DB.StructSlots.Num(), BaseStructCount);
	UTEST_FALSE("Dynamic actor ref slot pruned", DB.ActorReferenceSlots.Contains(DynActorOff));
	UTEST_FALSE("Dynamic object ref slot pruned", DB.ObjectReferenceSlots.Contains(DynObjectOff));
	UTEST_FALSE("Dynamic POD slot shape pruned", DB.SlotShapes.Contains(DynFloatOff));
	UTEST_FALSE("Dynamic struct slot shape pruned", DB.SlotShapes.Contains(DynStructOff));
	UTEST_TRUE("ModifierOverrideOffsets cleared", DB.ModifierOverrideOffsets.IsEmpty());
#if WITH_EDITOR
	UTEST_TRUE("LiveEditOverrideOffsets cleared when no LiveEdit template active",
		DB.LiveEditOverrideOffsets.IsEmpty());
#endif

	return true;
}

// ============================================================================
// 2. [P0-MS-02] Ad-hoc InitializeNodes() resets stale pointers & sizes slab safely
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4AdHocInitializeNodesSafeSlotsTest,
	"ComposableCameraSystem.Batch4.Runtime.AdHocInitializeNodesSafeSlots",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4AdHocInitializeNodesSafeSlotsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraFieldOfViewNode> FovNode1(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	FovNode1->FieldOfView = 82.f;

	TStrongObjectPtr<UComposableCameraFieldOfViewNode> FovNode2(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	FovNode2->FieldOfView = 95.f;

	FComposableCameraEvaluator Evaluator;
	Evaluator.CameraNodes.Add(FovNode1.Get());
	Evaluator.CameraNodes.Add(nullptr); // Intentional null slot to catch stale pointer preservation.
	Evaluator.InitializeNodes();

	UTEST_EQUAL("Evaluator array matches node count on first ad-hoc wrap",
		Evaluator.CameraNodeEvaluators.Num(), 2);
	UTEST_NOT_NULL("Slot 0 wrapped", Evaluator.CameraNodeEvaluators[0]);
	UTEST_NULL("Slot 1 null stays null", Evaluator.CameraNodeEvaluators[1]);

	// Trigger a second ad-hoc wrap with a null at index 0 (which previously held a live pointer)
	// and a new native node at index 2 to verify stale pointers are cleared before ReserveSingleSlab.
	Evaluator.CameraNodes[0] = nullptr;
	Evaluator.CameraNodes.Add(FovNode2.Get());
	Evaluator.InitializeNodes();

	UTEST_EQUAL("Evaluator array matches node count after re-wrap",
		Evaluator.CameraNodeEvaluators.Num(), 3);
	UTEST_NULL("Slot 0 cleared cleanly to null", Evaluator.CameraNodeEvaluators[0]);
	UTEST_NULL("Slot 1 stays null", Evaluator.CameraNodeEvaluators[1]);
	UTEST_NOT_NULL("Slot 2 wrapped cleanly", Evaluator.CameraNodeEvaluators[2]);

	Evaluator.InvalidateTickCache();
	const FComposableCameraPose Pose = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Ad-hoc tick produced expected FOV from node 2",
		FMath::IsNearlyEqual(Pose.GetEffectiveFieldOfView(), 95.0, 0.01));

	return true;
}

// ============================================================================
// 3. [P0-MS-03] Standalone UComposableCameraCameraNodeBase evaluator GC & lifecycle
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4StandaloneEvaluatorGCLifecycleTest,
	"ComposableCameraSystem.Batch4.Runtime.StandaloneEvaluatorGCLifecycle",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4StandaloneEvaluatorGCLifecycleTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraOcclusionFadeNode> Node(
		NewObject<UComposableCameraOcclusionFadeNode>(GetTransientPackage()));
	UTEST_TRUE("OcclusionFadeNode has native evaluator", Node->HasNativeNodeEvaluator());

	Node->InitializeForEvaluator(nullptr, nullptr, nullptr);

	FComposableCameraPose InPose;
	FComposableCameraPose OutPose;
	Node->TickNode(0.016f, InPose, OutPose);

	// Invoke AddReferencedObjects directly to verify standalone evaluator GC forwarding runs cleanly.
	FBatch4RecordingReferenceCollector Collector;
	UComposableCameraCameraNodeBase::AddReferencedObjects(Node.Get(), Collector);

	// Re-initialize should cleanly StopEvaluation + Teardown previous standalone evaluator before slab destroy.
	Node->InitializeForEvaluator(nullptr, nullptr, nullptr);
	Node->OnEvaluationStopped();
	Node->OnTeardown();

	return true;
}

// ============================================================================
// 4. [P0-DC-01 & P1-MS-06] Pose::BlendBy PP linear interpolation + pool COW isolation
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4PoseBlendByPostProcessLinearTest,
	"ComposableCameraSystem.Batch4.Runtime.PoseBlendByPostProcessLinear",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4PoseBlendByPostProcessLinearTest::RunTest(const FString& Parameters)
{
	const FPostProcessSettings DefaultPP;

	// Case A: Identical overridden values on both sides must NOT dip 25% toward default at w=0.5.
	{
		FComposableCameraPose PoseA;
		FPostProcessSettings& PPA = PoseA.EnsureMutablePostProcessSettings();
		PPA.bOverride_BloomIntensity = true;
		PPA.BloomIntensity = 10.f;
		// Also set source-only override (VignetteIntensity) and stale non-overridden Sharpen.
		PPA.bOverride_VignetteIntensity = true;
		PPA.VignetteIntensity = 1.0f;
		PPA.bOverride_Sharpen = false;
		PPA.Sharpen = 99.f;

		FComposableCameraPose PoseB;
		FPostProcessSettings& PPB = PoseB.EnsureMutablePostProcessSettings();
		PPB.bOverride_BloomIntensity = true;
		PPB.BloomIntensity = 10.f;
		// Set stale non-overridden VignetteIntensity and other-only override (Sharpen).
		PPB.bOverride_VignetteIntensity = false;
		PPB.VignetteIntensity = 99.f;
		PPB.bOverride_Sharpen = true;
		PPB.Sharpen = 4.0f;

		PoseA.BlendBy(PoseB, 0.5f);
		const FPostProcessSettings* Result = PoseA.GetPostProcessSettings();
		UTEST_NOT_NULL("Blended PP payload present", Result);
		UTEST_TRUE("Both-overridden BloomIntensity has zero midpoint dip (10.0)",
			FMath::IsNearlyEqual(Result->BloomIntensity, 10.f, 1e-3f));
		UTEST_TRUE("Source-only VignetteIntensity blends linearly toward Default (not stale 99)",
			FMath::IsNearlyEqual(Result->VignetteIntensity, FMath::Lerp(1.0f, DefaultPP.VignetteIntensity, 0.5f), 1e-3f));
		UTEST_TRUE("Other-only Sharpen blends linearly from Default (not stale 99)",
			FMath::IsNearlyEqual(Result->Sharpen, FMath::Lerp(DefaultPP.Sharpen, 4.0f, 0.5f), 1e-3f));
	}

	// Case B: Asymmetric both-overridden lerp at w=0.25 -> exact (0.75*2 + 0.25*6) = 3.0.
	{
		FComposableCameraPose PoseA;
		PoseA.EnsureMutablePostProcessSettings().bOverride_BloomIntensity = true;
		PoseA.EnsureMutablePostProcessSettings().BloomIntensity = 2.f;

		FComposableCameraPose PoseB;
		PoseB.EnsureMutablePostProcessSettings().bOverride_BloomIntensity = true;
		PoseB.EnsureMutablePostProcessSettings().BloomIntensity = 6.f;

		PoseA.BlendBy(PoseB, 0.25f);
		UTEST_TRUE("Asymmetric both-overridden lerp at w=0.25 equals 3.0",
			FMath::IsNearlyEqual(PoseA.GetPostProcessSettings()->BloomIntensity, 3.f, 1e-3f));
	}

	// Case C: Pool Shutdown/Startup must NOT cause COW aliasing on shared pre-shutdown poses.
	{
		FComposableCameraPose Pose1;
		Pose1.EnsureMutablePostProcessSettings().bOverride_BloomIntensity = true;
		Pose1.EnsureMutablePostProcessSettings().BloomIntensity = 5.f;
		FComposableCameraPose Pose2 = Pose1; // Shares PostProcessPayload.

		FComposableCameraPose::ShutdownPostProcessPool();
		FComposableCameraPose::StartupPostProcessPool();

		// Mutating Pose2 must detach (COW) instead of mutating Pose1 in place.
		Pose2.EnsureMutablePostProcessSettings().BloomIntensity = 42.f;
		UTEST_TRUE("Pose1 preserved after pool restart + Pose2 COW mutation",
			FMath::IsNearlyEqual(Pose1.GetPostProcessSettings()->BloomIntensity, 5.f, 1e-3f));
		UTEST_TRUE("Pose2 updated cleanly",
			FMath::IsNearlyEqual(Pose2.GetPostProcessSettings()->BloomIntensity, 42.f, 1e-3f));
	}

	return true;
}

#if WITH_EDITOR
// ============================================================================
// 5. [P0-MS-05] LiveEdit 3-part struct-rooted subobject pin resolution
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4LiveEditThreePartSubobjectPinTest,
	"ComposableCameraSystem.Batch4.Runtime.LiveEditThreePartSubobjectPin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4LiveEditThreePartSubobjectPinTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraScreenSpacePivotNode> LiveNode(
		NewObject<UComposableCameraScreenSpacePivotNode>(GetTransientPackage()));
	UComposableCameraIIRInterpolator* BaseInterp =
		NewObject<UComposableCameraIIRInterpolator>(LiveNode.Get());
	BaseInterp->Speed = 2.f;
	LiveNode->TranslationParams.XInterpolator = BaseInterp;

	TStrongObjectPtr<UComposableCameraScreenSpacePivotNode> TrialValues(
		NewObject<UComposableCameraScreenSpacePivotNode>(GetTransientPackage()));
	UComposableCameraIIRInterpolator* TrialInterp =
		NewObject<UComposableCameraIIRInterpolator>(TrialValues.Get());
	TrialInterp->Speed = 12.5f;
	TrialValues->TranslationParams.XInterpolator = TrialInterp;

	FProperty* TranslationParamsProp = FindFProperty<FProperty>(
		UComposableCameraScreenSpacePivotNode::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UComposableCameraScreenSpacePivotNode, TranslationParams));
	UTEST_NOT_NULL("TranslationParams property found", TranslationParamsProp);

	LiveNode->SetLiveEditProperty(TranslationParamsProp, TrialValues.Get());

	const float ResolvedSpeed = LiveNode->GetInputPinValue<float>(TEXT("TranslationParams.XInterpolator.Speed"));
	UTEST_TRUE("3-part struct-rooted subobject pin resolves trial Speed (12.5)",
		FMath::IsNearlyEqual(ResolvedSpeed, 12.5f, 1e-3f));

	LiveNode->RemoveLiveEditProperty(TEXT("TranslationParams"));
	UTEST_FALSE("LiveEdit overrides cleared after removal", LiveNode->HasAnyLiveEditOverrides());

	return true;
}
#endif

// ============================================================================
// 6. [P1-MS-01] ExposedBag SetBagValueFromString SIMD alignment safety
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ExposedBagSimdAlignmentTest,
	"ComposableCameraSystem.Batch4.Runtime.ExposedBagSimdAlignment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ExposedBagSimdAlignmentTest::RunTest(const FString& Parameters)
{
	FInstancedPropertyBag Bag;
	const FTransform ExpectedTransform(
		FRotator(15.f, 45.f, 0.f).Quaternion(),
		FVector(100.0, -250.0, 42.0),
		FVector(1.0, 2.0, 3.0));
	FString Exported;
	TBaseStructure<FTransform>::Get()->ExportText(
		Exported, &ExpectedTransform, nullptr, nullptr, PPF_None, nullptr);

	FString Error;
	const bool bSet = UE::ComposableCameras::ExposedBag::SetBagValueFromString(
		Bag,
		TEXT("AlignedTransform"),
		EComposableCameraPinType::Struct,
		TBaseStructure<FTransform>::Get(),
		nullptr,
		Exported,
		&Error);
	UTEST_TRUE("SetBagValueFromString succeeded for 16-byte aligned FTransform struct", bSet);

	auto ReadBack = Bag.GetValueStruct<FTransform>(TEXT("AlignedTransform"));
	UTEST_TRUE("Bag returned valid FTransform value", ReadBack.HasValue());
	UTEST_TRUE("Round-tripped FTransform matches expected value",
		ReadBack.GetValue()->Equals(ExpectedTransform, 1e-3));

	return true;
}

#if WITH_EDITOR
// ============================================================================
// 7. [P1-DC-01] ComputeAuthoringFingerprint covers all 12 inline math nodes
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4AuthoringFingerprintAll12MathNodesTest,
	"ComposableCameraSystem.Batch4.Runtime.AuthoringFingerprintAll12MathNodes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4AuthoringFingerprintAll12MathNodesTest::RunTest(const FString& Parameters)
{
	auto CheckNodeMutationChangesFingerprint = [this](
		const TCHAR* Label,
		UComposableCameraCameraNodeBase* Node,
		TFunctionRef<void()> Mutate) -> bool
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		Asset->NodeTemplates.Add(Node);
		Asset->NodePinOverrides.AddDefaulted();

		const uint64 Before = Asset->GetCompiledLayout()->AuthoringFingerprint;
		Mutate();
		const uint64 After = Asset->GetCompiledLayout()->AuthoringFingerprint;
		return TestNotEqual(Label, Before, After);
	};

	bool bAllPassed = true;

	{
		auto* N = NewObject<UComposableCameraScalarMathNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("ScalarMath"), N, [N]() { N->A = 3.5f; });
	}
	{
		auto* N = NewObject<UComposableCameraClampNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("Clamp"), N, [N]() { N->Maximum = 42.f; });
	}
	{
		auto* N = NewObject<UComposableCameraRemapNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("Remap"), N, [N]() { N->bClampInput = !N->bClampInput; });
	}
	{
		auto* N = NewObject<UComposableCameraLerpNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("Lerp"), N, [N]() { N->Alpha = 0.75f; });
	}
	{
		auto* N = NewObject<UComposableCameraSelectNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("Select"), N, [N]() { N->bCondition = !N->bCondition; });
	}
	{
		auto* N = NewObject<UComposableCameraFloatToDoubleNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("FloatToDouble"), N, [N]() { N->Value = 9.f; });
	}
	{
		auto* N = NewObject<UComposableCameraDoubleToFloatNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("DoubleToFloat"), N, [N]() { N->Value = 19.0; });
	}
	{
		auto* N = NewObject<UComposableCameraCompareNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("Compare"), N, [N]() { N->Tolerance = 0.25f; });
	}
	{
		auto* N = NewObject<UComposableCameraBooleanLogicNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("BooleanLogic"), N, [N]() { N->bA = !N->bA; });
	}
	{
		auto* N = NewObject<UComposableCameraVectorMathNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("VectorMath"), N, [N]() { N->Scalar = 7.f; });
	}
	{
		auto* N = NewObject<UComposableCameraMakeVectorNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("MakeVector"), N, [N]() { N->Z = 11.f; });
	}
	{
		auto* N = NewObject<UComposableCameraBreakVectorNode>(GetTransientPackage());
		bAllPassed &= CheckNodeMutationChangesFingerprint(TEXT("BreakVector"), N, [N]() { N->Value = FVector(1.0, 2.0, 3.0); });
	}

	return bAllPassed;
}
#endif

// ============================================================================
// 8. [P1-DC-02] Freezing an unevaluated ReferenceLeaf populates CachedPose at dt=0
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ReferenceLeafFreezeBeforeEvalTest,
	"ComposableCameraSystem.Batch4.Runtime.ReferenceLeafFreezeBeforeEval",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ReferenceLeafFreezeBeforeEvalTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraInstance> SourceCamera(
		NewObject<UComposableCameraInstance>(GetTransientPackage()));
	const FVector ExpectedPos(123.0, 456.0, 789.0);
	SourceCamera->ForcePoses(FTransform(FRotator::ZeroRotator, ExpectedPos));

	TSharedPtr<FComposableCameraEvaluationTreeNode> InnerLeaf = MakeShared<FComposableCameraEvaluationTreeNode>();
	InnerLeaf->Wrapper.Set<FComposableCameraEvaluationTreeLeafNodeWrapper>(
		FComposableCameraEvaluationTreeLeafNodeWrapper{ SourceCamera.Get() });

	FComposableCameraEvaluationTreeReferenceLeafNodeWrapper RefWrapper;
	RefWrapper.SnapshotRoot = InnerLeaf;
	RefWrapper.bFrozen = true; // Frozen BEFORE ever being evaluated (LastEvaluatedFrameCounter == MAX_uint64).

	FComposableCameraPose FirstPose;
	RefWrapper.EvaluateInto(0.5f, FirstPose);
	UTEST_TRUE("Frozen unevaluated ReferenceLeaf evaluates once at dt=0 instead of returning origin",
		FirstPose.Position.Equals(ExpectedPos, 1e-2));
	UTEST_NOT_EQUAL("LastEvaluatedFrameCounter populated after initial frozen capture",
		RefWrapper.LastEvaluatedFrameCounter, MAX_uint64);

	// Mutating underlying source camera after freeze capture must NOT alter cached pose.
	SourceCamera->ForcePoses(FTransform(FRotator::ZeroRotator, FVector(9999.0, 0.0, 0.0)));
	FComposableCameraPose SecondPose;
	RefWrapper.EvaluateInto(0.5f, SecondPose);
	UTEST_TRUE("Subsequent frozen ReferenceLeaf reads return cached pose",
		SecondPose.Position.Equals(ExpectedPos, 1e-2));

	return true;
}

// ============================================================================
// 9. [P1-DC-03] Native FComposableCameraTransitionEvaluator::CloneEvaluator()
//    isolates multicast delegates and resets bRetired
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4TransitionEvaluatorCloneDelegateIsolationTest,
	"ComposableCameraSystem.Batch4.Runtime.TransitionEvaluatorCloneDelegateIsolation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4TransitionEvaluatorCloneDelegateIsolationTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraLinearTransition> TransitionAsset(
		NewObject<UComposableCameraLinearTransition>(GetTransientPackage()));
	TransitionAsset->SetTransitionTime(0.25f);

	TSharedPtr<FComposableCameraTransitionEvaluator> SourceEval =
		TransitionAsset->BuildTransitionEvaluator(GetTransientPackage(), nullptr, /*bCloneLegacyUObject=*/true);
	UTEST_TRUE("Native transition evaluator built", SourceEval.IsValid());

	int32 SourceFinishCount = 0;
	SourceEval->OnTransitionFinishesDelegate.AddLambda([&SourceFinishCount]()
	{
		++SourceFinishCount;
	});

	TSharedPtr<FComposableCameraTransitionEvaluator> ClonedEval = SourceEval->CloneEvaluator();
	UTEST_TRUE("Cloned transition evaluator valid", ClonedEval.IsValid());
	UTEST_FALSE("Clone did not inherit source completion delegate",
		ClonedEval->OnTransitionFinishesDelegate.IsBound());

	int32 CloneFinishCount = 0;
	ClonedEval->OnTransitionFinishesDelegate.AddLambda([&CloneFinishCount]()
	{
		++CloneFinishCount;
	});

	FComposableCameraPose SrcPose;
	FComposableCameraPose DstPose;
	DstPose.Position = FVector(100.0, 0.0, 0.0);
	FComposableCameraPose OutPose;
	ClonedEval->EvaluateInto(0.5f, SrcPose, DstPose, OutPose);

	UTEST_EQUAL("Clone completion fired its own delegate once", CloneFinishCount, 1);
	UTEST_EQUAL("Clone completion did NOT fire source's delegate", SourceFinishCount, 0);

	return true;
}

// ============================================================================
// 10. [P2] AreParameterBlockEntriesEqual mismatched struct types + custom USTRUCT Set<T>
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch4ParameterBlockStructEqualityMismatchTest,
	"ComposableCameraSystem.Batch4.Runtime.ParameterBlockStructEqualityMismatch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch4ParameterBlockStructEqualityMismatchTest::RunTest(const FString& Parameters)
{
	// Verify TParameterStructType<T> resolves StaticStruct() for custom C++ USTRUCTs
	// without a TBaseStructure<T> specialization, while IsBytewiseSafeStruct still gates POD storage.
	FComposableCameraParameterValue CustomStructVal;
	FComposableCameraPatchActivateParams PatchParams;
	PatchParams.Duration = 3.5f;
	CustomStructVal.Set(EComposableCameraPinType::Struct, PatchParams);
	UTEST_EQUAL("TParameterStructType resolves StaticStruct() for custom C++ USTRUCT",
		CustomStructVal.StructType.Get(), FComposableCameraPatchActivateParams::StaticStruct());
	UTEST_EQUAL("Non-POD custom USTRUCT safely refused raw byte storage",
		CustomStructVal.Data.Num(), 0);

	// Verify bytewise-safe POD struct stores exact bytes through Set<T>.
	FComposableCameraParameterValue PodVal;
	const FGuid TestGuid = FGuid::NewGuid();
	PodVal.Set(EComposableCameraPinType::Struct, TestGuid);
	UTEST_EQUAL("POD struct resolves StructType", PodVal.StructType.Get(), TBaseStructure<FGuid>::Get());
	UTEST_EQUAL("POD struct bytes stored", PodVal.Data.Num(), static_cast<int32>(sizeof(FGuid)));

	// Verify FComposableCameraTypeAssetReference::BuildParameterBlock detects mismatched struct
	// types against InOutLastVariablesSnapshot (AreParameterBlockEntriesEqual must return false).
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	FComposableCameraInternalVariable& Var = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
	Var.VariableName = TEXT("ShotVar");
	Var.VariableType = EComposableCameraPinType::Struct;
	Var.StructType = FComposableCameraShot::StaticStruct();
	Var.bResetEveryFrame = false;

	FComposableCameraTypeAssetReference Ref;
	Ref.TypeAsset = TypeAsset.Get();
	Ref.RebuildBagsFromTypeAsset();

	// Seed snapshot with a DIFFERENT valid ScriptStruct under the same name.
	FComposableCameraParameterBlock Snapshot;
	FInstancedStruct Mismatched;
	Mismatched.InitializeAs<FComposableCameraActivateParams>();
	Snapshot.StructValues.Add(TEXT("ShotVar"), Mismatched);

	FComposableCameraParameterBlock OutBlock;
	Ref.BuildParameterBlock(OutBlock, &Snapshot);

	const FInstancedStruct* Emitted = OutBlock.StructValues.Find(TEXT("ShotVar"));
	UTEST_NOT_NULL("Mismatched struct type in snapshot caused fresh value emission", Emitted);
	UTEST_TRUE("Emitted struct has expected FComposableCameraShot type",
		Emitted->GetScriptStruct() == FComposableCameraShot::StaticStruct());

	return true;
}

// ============================================================================
// Cycle 1 Runtime Regression Tests
// ============================================================================

namespace
{
	struct FCycle1TestWorldScope
	{
		UWorld* World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		FCycle1TestWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		AComposableCameraPlayerCameraManager* SpawnInitializedPCM(
			const FVector& CameraLoc = FVector::ZeroVector,
			const FRotator& CameraRot = FRotator::ZeroRotator)
		{
			if (!World)
			{
				return nullptr;
			}
			if (!PCM)
			{
				PC = World->SpawnActor<APlayerController>();
				PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>(CameraLoc, CameraRot);
				if (PC && PCM)
				{
					if (!PC->HasActorBegunPlay()) PC->DispatchBeginPlay();
					if (!PCM->HasActorBegunPlay()) PCM->DispatchBeginPlay();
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

		~FCycle1TestWorldScope()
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
}

#if WITH_EDITOR
// ============================================================================
// C1-1. [P0] ResetState() replays LiveEdit overrides cleanly (Identical_InContainer arg order)
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1ResetStateLiveEditReplayTest,
	"ComposableCameraSystem.Batch4.Cycle1.ResetStateLiveEditReplay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1ResetStateLiveEditReplayTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovNode->FieldOfView = 70.f;
	TypeAsset->NodeTemplates.Add(FovNode);
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry E0;
	E0.EntryType = EComposableCameraExecEntryType::CameraNode;
	E0.CameraNodeIndex = 0;
	TypeAsset->FullExecChain = { E0 };
	TypeAsset->Build(false);

	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();

	TStrongObjectPtr<UComposableCameraFieldOfViewNode> TrialNode(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TrialNode->FieldOfView = 108.f;

	FProperty* FovProp = FindFProperty<FProperty>(
		UComposableCameraFieldOfViewNode::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	UTEST_NOT_NULL("FieldOfView property found", FovProp);

	UTEST_TRUE("SetNodeLiveEditProperty succeeded",
		Evaluator.SetNodeLiveEditProperty(0, FovProp, TrialNode.Get()));
	Evaluator.RefreshNodeLiveEditState(0, FovProp->GetFName());
	UTEST_TRUE("Node reports active LiveEdit overrides", Evaluator.NodeHasLiveEditOverrides(0));

	Evaluator.InvalidateTickCache();
	const FComposableCameraPose BeforeReset = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Pre-reset tick uses LiveEdit FOV (108)",
		FMath::IsNearlyEqual(BeforeReset.GetEffectiveFieldOfView(), 108.0, 1e-2));

	// Must replay LiveEdit overrides via ArrayIdx loop + PPF_DeepComparison as 4th arg (no OOB/crash).
	Evaluator.ResetState(FTransform::Identity);
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose AfterReset = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Post-reset tick preserves replayed LiveEdit FOV (108)",
		FMath::IsNearlyEqual(AfterReset.GetEffectiveFieldOfView(), 108.0, 1e-2));

	return true;
}
#endif

// ============================================================================
// C1-2. [P0] Cyclic SubGraphNode::GetPinDeclarations terminates without stack overflow
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1CyclicSubGraphPinDeclarationsTest,
	"ComposableCameraSystem.Batch4.Cycle1.CyclicSubGraphPinDeclarations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1CyclicSubGraphPinDeclarationsTest::RunTest(const FString& Parameters)
{
	// Case A: Mutual 2-cycle (AssetA -> AssetB -> AssetA) with mutually exposed parameters.
	TStrongObjectPtr<UComposableCameraTypeAsset> AssetA(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraTypeAsset> AssetB(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

	UComposableCameraSubGraphNode* SubAtoB = NewObject<UComposableCameraSubGraphNode>(AssetA.Get());
	SubAtoB->SubGraphAsset = AssetB.Get();
	AssetA->NodeTemplates.Add(SubAtoB);
	AssetA->NodePinOverrides.AddDefaulted();
	{
		FComposableCameraExposedParameter ParamA;
		ParamA.ParameterName = TEXT("ParamA");
		ParamA.PinType = EComposableCameraPinType::Float;
		ParamA.TargetNodeIndex = 0;
		ParamA.TargetPinName = TEXT("ParamB");
		AssetA->ExposedParameters.Add(ParamA);
	}

	UComposableCameraSubGraphNode* SubBtoA = NewObject<UComposableCameraSubGraphNode>(AssetB.Get());
	SubBtoA->SubGraphAsset = AssetA.Get();
	AssetB->NodeTemplates.Add(SubBtoA);
	AssetB->NodePinOverrides.AddDefaulted();
	{
		FComposableCameraExposedParameter ParamB;
		ParamB.ParameterName = TEXT("ParamB");
		ParamB.PinType = EComposableCameraPinType::Float;
		ParamB.TargetNodeIndex = 0;
		ParamB.TargetPinName = TEXT("ParamA");
		AssetB->ExposedParameters.Add(ParamB);
	}

	TArray<FComposableCameraNodePinDeclaration> PinsAB;
	SubAtoB->GetPinDeclarations(PinsAB);
	UTEST_EQUAL("Mutual cycle terminates cleanly and emits direct exposed param", PinsAB.Num(), 1);

	// Case B: Direct self-cycle (SelfAsset -> SelfAsset).
	TStrongObjectPtr<UComposableCameraTypeAsset> SelfAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* SelfSub = NewObject<UComposableCameraSubGraphNode>(SelfAsset.Get());
	SelfSub->SubGraphAsset = SelfAsset.Get();
	SelfAsset->NodeTemplates.Add(SelfSub);
	SelfAsset->NodePinOverrides.AddDefaulted();

	TArray<FComposableCameraNodePinDeclaration> PinsSelf;
	SelfSub->GetPinDeclarations(PinsSelf);
	UTEST_EQUAL("Self-referencing SubGraph returns empty pins without recursing", PinsSelf.Num(), 0);

	return true;
}

#if WITH_EDITOR
// ============================================================================
// C1-3. [P1] SubGraphNode bResetEveryFrame live input & persistent variable survival
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1SubGraphExposedVariableLifetimesTest,
	"ComposableCameraSystem.Batch4.Cycle1.SubGraphExposedVariableLifetimes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1SubGraphExposedVariableLifetimesTest::RunTest(const FString& Parameters)
{
	// Child SubGraph:
	//   - LiveFov (bResetEveryFrame = true, default 50.0) -> wired to FOV node
	//   - Accum   (bResetEveryFrame = false, default 10.0) -> Math(Add 5.0) -> SetVariable(Accum)
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(ChildAsset.Get());
	FovNode->FieldOfView = 50.f;
	UComposableCameraScalarMathNode* AddNode = NewObject<UComposableCameraScalarMathNode>(ChildAsset.Get());
	AddNode->Operation = EComposableCameraScalarOperation::Add;
	AddNode->B = 5.f;
	ChildAsset->NodeTemplates = { FovNode, AddNode };
	ChildAsset->NodePinOverrides.SetNum(2);

	const FGuid LiveFovGuid = FGuid::NewGuid();
	const FGuid AccumGuid = FGuid::NewGuid();
	{
		FComposableCameraInternalVariable LiveVar;
		LiveVar.VariableGuid = LiveFovGuid;
		LiveVar.VariableName = TEXT("LiveFov");
		LiveVar.VariableType = EComposableCameraPinType::Float;
		LiveVar.InitialValueString = TEXT("50");
		LiveVar.bResetEveryFrame = true;
		ChildAsset->ExposedVariables.Add(LiveVar);

		FComposableCameraInternalVariable AccumVar;
		AccumVar.VariableGuid = AccumGuid;
		AccumVar.VariableName = TEXT("Accum");
		AccumVar.VariableType = EComposableCameraPinType::Float;
		AccumVar.InitialValueString = TEXT("10");
		AccumVar.bResetEveryFrame = false;
		ChildAsset->ExposedVariables.Add(AccumVar);
	}
#if WITH_EDITORONLY_DATA
	{
		FComposableCameraVariableNodeRecord GetLive;
		GetLive.bIsSetter = false;
		GetLive.VariableGuid = LiveFovGuid;
		GetLive.VariableName = TEXT("LiveFov");
		GetLive.Connections.Add({ 0, TEXT("FieldOfView"), false });
		ChildAsset->VariableNodes.Add(GetLive);

		FComposableCameraVariableNodeRecord GetAccum;
		GetAccum.bIsSetter = false;
		GetAccum.VariableGuid = AccumGuid;
		GetAccum.VariableName = TEXT("Accum");
		GetAccum.Connections.Add({ 1, TEXT("A"), false });
		ChildAsset->VariableNodes.Add(GetAccum);
	}
#endif
	ChildAsset->ExecutionOrder = { 0, 1 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		FComposableCameraExecEntry E1;
		E1.EntryType = EComposableCameraExecEntryType::CameraNode;
		E1.CameraNodeIndex = 1;
		FComposableCameraExecEntry SetAccum;
		SetAccum.EntryType = EComposableCameraExecEntryType::SetVariable;
		SetAccum.CameraNodeIndex = 1;
		SetAccum.SourcePinName = TEXT("Result");
		SetAccum.VariableGuid = AccumGuid;
		SetAccum.VariableName = TEXT("Accum");
		SetAccum.VariableSlotSize = GetVariableSlotSize(EComposableCameraPinType::Float);
		ChildAsset->FullExecChain = { E0, E1, SetAccum };
	}
	ChildAsset->Build(false);

	// Parent Graph:
	//   - ParentMath (Add 0.0 -> emits 95.0) wired dynamically to SubGraphNode.LiveFov
	//   - Static NodePinOverride on SubGraphNode.Accum = "20" (persistent seed, must NOT overwrite on tick 2+!)
	//   - SubGraphNode.Accum (output) wired to DownstreamFov.FieldOfView? No, read SubGraphNode.Accum via OutputPin!
	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraScalarMathNode* DriverNode = NewObject<UComposableCameraScalarMathNode>(ParentAsset.Get());
	DriverNode->Operation = EComposableCameraScalarOperation::Add;
	DriverNode->A = 95.f;
	DriverNode->B = 0.f;
	UComposableCameraSubGraphNode* SubNode = NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubNode->SubGraphAsset = ChildAsset.Get();
	ParentAsset->NodeTemplates = { DriverNode, SubNode };
	ParentAsset->NodePinOverrides.SetNum(2);
	{
		FComposableCameraPinOverride AccumSeed;
		AccumSeed.PinName = TEXT("Accum");
		AccumSeed.bHasDefaultOverride = true;
		AccumSeed.DefaultValueOverride = TEXT("20");
		ParentAsset->NodePinOverrides[1].Overrides.Add(AccumSeed);
	}
	{
		FComposableCameraPinConnection LiveWire;
		LiveWire.SourceNodeIndex = 0;
		LiveWire.SourcePinName = TEXT("Result");
		LiveWire.TargetNodeIndex = 1;
		LiveWire.TargetPinName = TEXT("LiveFov");
		ParentAsset->PinConnections.Add(LiveWire);
	}
	ParentAsset->ExecutionOrder = { 0, 1 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		FComposableCameraExecEntry E1;
		E1.EntryType = EComposableCameraExecEntryType::CameraNode;
		E1.CameraNodeIndex = 1;
		ParentAsset->FullExecChain = { E0, E1 };
	}
	ParentAsset->Build(false);

	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(ParentAsset.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();

	// Tick 1: LiveFov driven to 95.0 (must survive PerFrameVariableResetOps!), Accum: 20 -> 25
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose Tick1 = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("bResetEveryFrame live parent input (95) survives PerFrameVariableResetOps on Tick 1",
		FMath::IsNearlyEqual(Tick1.GetEffectiveFieldOfView(), 95.0, 1e-2));
	const float Accum1 = Evaluator.OwnedRuntimeDataBlock->ReadOutputPin<float>(1, TEXT("Accum"));
	UTEST_TRUE("Persistent ExposedVariable seeded from static override (20) increments to 25 on Tick 1",
		FMath::IsNearlyEqual(Accum1, 25.f, 1e-2f));

	// Tick 2: Accum must NOT be reset to 20 by static default; must accumulate 25 -> 30!
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose Tick2 = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("bResetEveryFrame live parent input (95) survives PerFrameVariableResetOps on Tick 2",
		FMath::IsNearlyEqual(Tick2.GetEffectiveFieldOfView(), 95.0, 1e-2));
	const float Accum2 = Evaluator.OwnedRuntimeDataBlock->ReadOutputPin<float>(1, TEXT("Accum"));
	UTEST_TRUE("Persistent ExposedVariable survives across ticks (25 -> 30, not overwritten by static 20)",
		FMath::IsNearlyEqual(Accum2, 30.f, 1e-2f));

	return true;
}
#endif

// ============================================================================
// C1-4. [P1] ShakeSourceComponent ActiveHandles survives GC & StopAllCameraShakes retires shake
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1ShakeSourceHandlesSurviveGCTest,
	"ComposableCameraSystem.Batch4.Cycle1.ShakeSourceHandlesSurviveGC",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1ShakeSourceHandlesSurviveGCTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM(FVector::ZeroVector, FRotator::ZeroRotator);
	UTEST_NOT_NULL("PCM spawned", PCM);
	UComposableCameraPatchManager* GlobalMgr = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("GlobalPatchManager exists", GlobalMgr);

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> ShakeAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	ShakeAsset->DefaultEnterDuration = 0.0f;
	ShakeAsset->DefaultExitDuration = 0.0f;
	ShakeAsset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	UComposableCameraDirectionalKickNode* Kick = NewObject<UComposableCameraDirectionalKickNode>(ShakeAsset.Get());
	Kick->KickTranslation = FVector(15.0, 0.0, 0.0);
	ShakeAsset->NodeTemplates.Add(Kick);
	ShakeAsset->NodePinOverrides.AddDefaulted();
	ShakeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry E0;
	E0.EntryType = EComposableCameraExecEntryType::CameraNode;
	E0.CameraNodeIndex = 0;
	ShakeAsset->FullExecChain = { E0 };
#if WITH_EDITOR
	ShakeAsset->Build(false);
#endif

	AActor* SourceActor = Scope.World->SpawnActor<AActor>();
	UComposableCameraShakeSourceComponent* ShakeComp = NewObject<UComposableCameraShakeSourceComponent>(SourceActor);
	ShakeComp->RegisterComponentWithWorld(Scope.World);
	ShakeComp->SetWorldLocation(FVector::ZeroVector);
	ShakeComp->ShakeConfig.PatchAsset = ShakeAsset.Get();
	ShakeComp->InnerRadius = 100.0f;
	ShakeComp->OuterRadius = 500.0f;

	UTEST_EQUAL("StartCameraShake triggers 1 local player", ShakeComp->StartCameraShake(1.0f), 1);
	UTEST_EQUAL("GlobalPatchManager holds active shake", GlobalMgr->GetActivePatchCount(), 1);

	// Force full GC sweep: strong UPROPERTY ActiveHandles must keep the handle rooted!
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	ShakeComp->StopAllCameraShakes(/*bImmediate=*/true);
	(void)GlobalMgr->Apply(0.0f, FComposableCameraPose{});
	UTEST_EQUAL("StopAllCameraShakes retires active shake cleanly after GC",
		GlobalMgr->GetActivePatchCount(), 0);

	return true;
}

// ============================================================================
// C1-5. [P1] MeshWorldSubsystem finite Patch no infinite loop & bContextScoped respects Cutscene
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1MeshPatchStateMachineTest,
	"ComposableCameraSystem.Batch4.Cycle1.MeshPatchStateMachine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1MeshPatchStateMachineTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> Contexts(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Cycle1MeshBase") });

	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UComposableCameraMeshWorldSubsystem* Subsystem = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	UTEST_TRUE("Test fixtures valid", Scope.PC && PCM && Subsystem);

	UComposableCameraInstance* Gameplay = PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{},
		TEXT("Cycle1MeshBase"));
	UTEST_NOT_NULL("Base gameplay camera active", Gameplay);

	// Build a single ground triangle covering (0, 0, 0).
	AComposableCameraMeshSurfaceStorageActor* Storage =
		Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	AActor* Floor = Scope.World->SpawnActor<AActor>();
	USphereComponent* FloorComp = NewObject<USphereComponent>(Floor);
	Floor->AddInstanceComponent(FloorComp);
	FloorComp->RegisterComponent();
	FHitResult GroundHit(Floor, FloorComp, FVector::ZeroVector, FVector::UpVector);
	GroundHit.bBlockingHit = true;

	// Part A: Finite-duration Patch does NOT infinite-retrigger while player stays in zone.
	{
		TStrongObjectPtr<UComposableCameraMeshProfile> FinitePatchProfile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
		FinitePatchProfile->Type = EComposableCameraMeshProfileType::Patch;
		TStrongObjectPtr<UComposableCameraPatchTypeAsset> FinitePatchAsset(
			NewObject<UComposableCameraPatchTypeAsset>(FinitePatchProfile.Get()));
		FinitePatchProfile->Patch.PatchAsset = FinitePatchAsset.Get();
		FinitePatchProfile->Patch.bContextScoped = false;
		FinitePatchProfile->Patch.ActivationParams.bOverrideExpirationType = true;
		FinitePatchProfile->Patch.ActivationParams.ExpirationType =
			static_cast<uint8>(EComposableCameraPatchExpirationType::Duration);
		FinitePatchProfile->Patch.ActivationParams.bOverrideDuration = true;
		FinitePatchProfile->Patch.ActivationParams.Duration = 0.1f;
		FinitePatchProfile->Patch.ActivationParams.bOverrideEnterDuration = true;
		FinitePatchProfile->Patch.ActivationParams.EnterDuration = 0.0f;
		FinitePatchProfile->Patch.ActivationParams.bOverrideExitDuration = true;
		FinitePatchProfile->Patch.ActivationParams.ExitDuration = 0.0f;

		FComposableCameraMeshLayerDefinition LayerDef;
		LayerDef.LayerId = FGuid::NewGuid();
		LayerDef.Name = TEXT("FinitePatchZone");
		LayerDef.Profile = FinitePatchProfile.Get();

		FComposableCameraMeshSurfaceAuthoringData Surface;
		Surface.Vertices = { FVector3f(-100, -100, 0), FVector3f(100, -100, 0), FVector3f(0, 100, 0) };
		Surface.Indices = { 0, 1, 2 };
		Surface.TriangleLayerIds = { LayerDef.LayerId };
		Storage->SetAuthoringData({ LayerDef }, Surface);
		Subsystem->RegisterStorageActor(Storage);

		UComposableCameraPatchManager* GlobalMgr = PCM->GetGlobalPatchManager();
		UTEST_TRUE("Entering finite Patch zone succeeds", Subsystem->UpdateMeshLayers(Scope.PC, GroundHit, {}));
		UTEST_EQUAL("Finite Patch spawned on entry", GlobalMgr->GetActivePatchCount(), 1);

		(void)GlobalMgr->Apply(0.0f, FComposableCameraPose{});
		(void)GlobalMgr->Apply(0.2f, FComposableCameraPose{});
		UTEST_EQUAL("Finite Patch naturally expired after duration", GlobalMgr->GetActivePatchCount(), 0);

		// Calling UpdateMeshLayers again while remaining in zone MUST NOT re-spawn!
		UTEST_TRUE("Player still inside finite Patch zone", Subsystem->UpdateMeshLayers(Scope.PC, GroundHit, {}));
		UTEST_EQUAL("Expired finite Patch does not infinite-retrigger while staying in zone",
			GlobalMgr->GetActivePatchCount(), 0);

		// Leaving and re-entering triggers cleanly once more.
		Subsystem->UpdateMeshLayers(Scope.PC, FHitResult{}, {});
		UTEST_TRUE("Re-entering finite Patch zone triggers cleanly", Subsystem->UpdateMeshLayers(Scope.PC, GroundHit, {}));
		UTEST_EQUAL("Finite Patch spawns on fresh re-entry", GlobalMgr->GetActivePatchCount(), 1);

		Subsystem->ClearMeshLayers(Scope.PC);
		(void)GlobalMgr->Apply(0.0f, FComposableCameraPose{});
	}

	// Part B: bContextScoped Patch does NOT hijack an active external Cutscene context.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CutsceneAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		CutsceneAsset->NodeTemplates.Add(NewObject<UComposableCameraFieldOfViewNode>(CutsceneAsset.Get()));
		FName CutsceneContextName = NAME_None;
		UComposableCameraInstance* CutsceneCam = PCM->ActivateNewCameraFromTypeAssetInTemporaryContext(
			CutsceneAsset.Get(), nullptr, FComposableCameraActivateParams{},
			FComposableCameraParameterBlock{}, TEXT("Cutscene"), CutsceneContextName);
		UTEST_TRUE("External Cutscene context active on top",
			CutsceneCam != nullptr && PCM->GetActiveContextName() == CutsceneContextName);

		const UComposableCameraContextStack* Stack = PCM->GetContextStack();
		UComposableCameraDirector* BaseDirector = Stack ? Stack->GetDirectorForContext(TEXT("Cycle1MeshBase")) : nullptr;
		UComposableCameraDirector* CutsceneDirector = Stack ? Stack->GetDirectorForContext(CutsceneContextName) : nullptr;
		UTEST_TRUE("Both Base and Cutscene directors exist", BaseDirector && CutsceneDirector);

		TStrongObjectPtr<UComposableCameraMeshProfile> ScopedPatchProfile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
		ScopedPatchProfile->Type = EComposableCameraMeshProfileType::Patch;
		TStrongObjectPtr<UComposableCameraPatchTypeAsset> ScopedPatchAsset(
			NewObject<UComposableCameraPatchTypeAsset>(ScopedPatchProfile.Get()));
		ScopedPatchProfile->Patch.PatchAsset = ScopedPatchAsset.Get();
		ScopedPatchProfile->Patch.bContextScoped = true;
		ScopedPatchProfile->Patch.ActivationParams.bOverrideExpirationType = true;
		ScopedPatchProfile->Patch.ActivationParams.ExpirationType =
			static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);

		FComposableCameraMeshLayerDefinition LayerDef;
		LayerDef.LayerId = FGuid::NewGuid();
		LayerDef.Name = TEXT("ScopedPatchZone");
		LayerDef.Profile = ScopedPatchProfile.Get();

		FComposableCameraMeshSurfaceAuthoringData Surface;
		Surface.Vertices = { FVector3f(-100, -100, 0), FVector3f(100, -100, 0), FVector3f(0, 100, 0) };
		Surface.Indices = { 0, 1, 2 };
		Surface.TriangleLayerIds = { LayerDef.LayerId };
		Storage->SetAuthoringData({ LayerDef }, Surface);

		UTEST_TRUE("Entering bContextScoped Patch zone during Cutscene succeeds",
			Subsystem->UpdateMeshLayers(Scope.PC, GroundHit, {}));
		UTEST_EQUAL("Cutscene Director receives ZERO gameplay Mesh Patches",
			CutsceneDirector->GetPatchManager()->GetActivePatchCount(), 0);
		UTEST_EQUAL("Base gameplay Director receives the bContextScoped Mesh Patch underneath Cutscene",
			BaseDirector->GetPatchManager()->GetActivePatchCount(), 1);

		Subsystem->ClearMeshLayers(Scope.PC);
		PCM->PopCameraContext(CutsceneContextName);
	}

	return true;
}

// ============================================================================
// C1-6. [P1] InstanceData::ApplyInputs mismatched StructType in snapshot & multi-var apply
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle1InstanceInputsSnapshotSafetyTest,
	"ComposableCameraSystem.Batch4.Cycle1.InstanceInputsSnapshotSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle1InstanceInputsSnapshotSafetyTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraInternalVariable& StructVar = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		StructVar.VariableName = TEXT("VarStruct");
		StructVar.VariableType = EComposableCameraPinType::Struct;
		StructVar.StructType = FComposableCameraShot::StaticStruct();
		StructVar.bResetEveryFrame = false;

		FComposableCameraInternalVariable& FloatVar = TypeAsset->ExposedVariables.AddDefaulted_GetRef();
		FloatVar.VariableName = TEXT("VarFloat");
		FloatVar.VariableType = EComposableCameraPinType::Float;
		FloatVar.InitialValueString = TEXT("1");
		FloatVar.bResetEveryFrame = false;
	}

	TStrongObjectPtr<UComposableCameraInstanceData> InstanceData(
		NewObject<UComposableCameraInstanceData>(GetTransientPackage()));
	InstanceData->InitializeFromType(TypeAsset.Get());

	FComposableCameraShot TargetShot;
	TargetShot.Roll = 17.5f;
	InstanceData->Camera.Variables.SetValueStruct(TEXT("VarStruct"), FConstStructView::Make(TargetShot));
	InstanceData->Camera.Variables.SetValueFloat(TEXT("VarFloat"), 42.f);

	FComposableCameraRuntimeDataBlock Block;
	TypeAsset->InstantiateCompiledDataBlock(Block, FComposableCameraParameterBlock{});
	UTEST_TRUE("Initial VarFloat starts at 1.0",
		FMath::IsNearlyEqual(Block.ReadInternalVariable<float>(TEXT("VarFloat")), 1.f, 1e-3f));

	// Seed snapshot with a DIFFERENT UScriptStruct under the SAME property name "VarStruct"
	// (which previously bypassed GetClass() != GetClass() and type-confused Identical)
	// plus a stale VarFloat so BOTH persistent variables must be applied without short-circuiting VarFloat!
	FInstancedPropertyBag MismatchedSnapshot;
	MismatchedSnapshot.AddProperty(TEXT("VarStruct"), EPropertyBagPropertyType::Struct, FComposableCameraActivateParams::StaticStruct());
	MismatchedSnapshot.AddProperty(TEXT("VarFloat"), EPropertyBagPropertyType::Float);
	MismatchedSnapshot.SetValueFloat(TEXT("VarFloat"), 99.f);

	InstanceData->ApplyInputs(Block, /*bApplyPersistentVariables=*/false, &MismatchedSnapshot);

	const FComposableCameraShot AppliedShot = Block.ReadInternalVariable<FComposableCameraShot>(TEXT("VarStruct"));
	UTEST_TRUE("VarStruct applied cleanly without type confusion",
		FMath::IsNearlyEqual(AppliedShot.Roll, 17.5f, 1e-2f));
	UTEST_TRUE("Second persistent variable (VarFloat) also applied (not skipped by snapshot copy)",
		FMath::IsNearlyEqual(Block.ReadInternalVariable<float>(TEXT("VarFloat")), 42.f, 1e-2f));

	// Subsequent call with unchanged bag must NOT overwrite runtime mutations on persistent variables.
	Block.WriteInternalVariable<float>(TEXT("VarFloat"), 123.f);
	InstanceData->ApplyInputs(Block, /*bApplyPersistentVariables=*/false, &MismatchedSnapshot);
	UTEST_TRUE("Unchanged snapshot preserves runtime mutation on persistent VarFloat (123)",
		FMath::IsNearlyEqual(Block.ReadInternalVariable<float>(TEXT("VarFloat")), 123.f, 1e-2f));

	return true;
}

// ============================================================================
// Cycle 2 Runtime Regression Tests
// ============================================================================

// ============================================================================
// C2-1. [P0] Cyclic MixingCameraNode (direct self-cycle & MixingCameraNode <-> SubGraphNode)
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2CyclicMixingCameraNodeTest,
	"ComposableCameraSystem.Batch4.Cycle2.CyclicMixingCameraNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2CyclicMixingCameraNodeTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	// Part A: Direct self-cycle (AssetSelf -> MixingCameraNode -> AssetSelf) must abort without stack overflow.
	AddExpectedError(TEXT("circular camera reference detected"), EAutomationExpectedErrorFlags::Contains, 1);
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> AssetSelf(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraMixingCameraNode* MixNode =
			NewObject<UComposableCameraMixingCameraNode>(AssetSelf.Get());
		FComposableCameraMixingCameraNodeCameraDefinition SelfDef;
		SelfDef.CameraTypeAsset = AssetSelf.Get();
		MixNode->Cameras.Add(SelfDef);
		AssetSelf->NodeTemplates.Add(MixNode);
		AssetSelf->NodePinOverrides.AddDefaulted();
		AssetSelf->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		AssetSelf->FullExecChain = { E0 };
#if WITH_EDITOR
		AssetSelf->Build(false);
#endif

		FComposableCameraEvaluator SelfEval;
		SelfEval.BindContext(PCM, PCM);
		SelfEval.BuildFromTypeAsset(AssetSelf.Get(), FComposableCameraParameterBlock{});
		SelfEval.BeginPlayEvaluator();
		SelfEval.StopEvaluation();
		SelfEval.TeardownNodes();
	}

	// Part B: Cross-node cycle (AssetMix -> MixingCameraNode(AssetSub) -> SubGraphNode(AssetMix))
	// must be caught by ValidateSubGraphHierarchy AND never overflow when built from either side.
	AddExpectedError(TEXT("Circular Sub-Graph reference detected"), EAutomationExpectedErrorFlags::Contains, 2);
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> AssetMix(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		TStrongObjectPtr<UComposableCameraTypeAsset> AssetSub(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

		UComposableCameraMixingCameraNode* MixNode =
			NewObject<UComposableCameraMixingCameraNode>(AssetMix.Get());
		FComposableCameraMixingCameraNodeCameraDefinition SubDef;
		SubDef.CameraTypeAsset = AssetSub.Get();
		MixNode->Cameras.Add(SubDef);
		AssetMix->NodeTemplates.Add(MixNode);
		AssetMix->NodePinOverrides.AddDefaulted();
		AssetMix->ExecutionOrder = { 0 };
		{
			FComposableCameraExecEntry E0;
			E0.EntryType = EComposableCameraExecEntryType::CameraNode;
			E0.CameraNodeIndex = 0;
			AssetMix->FullExecChain = { E0 };
		}

		UComposableCameraSubGraphNode* SubNode =
			NewObject<UComposableCameraSubGraphNode>(AssetSub.Get());
		SubNode->SubGraphAsset = AssetMix.Get();
		AssetSub->NodeTemplates.Add(SubNode);
		AssetSub->NodePinOverrides.AddDefaulted();
		AssetSub->ExecutionOrder = { 0 };
		{
			FComposableCameraExecEntry E0;
			E0.EntryType = EComposableCameraExecEntryType::CameraNode;
			E0.CameraNodeIndex = 0;
			AssetSub->FullExecChain = { E0 };
		}

#if WITH_EDITOR
		AssetMix->Build(false);
		AssetSub->Build(false);
#endif

		FText ValidationError;
		UTEST_FALSE("ValidateSubGraphHierarchy catches MixingCameraNode <-> SubGraphNode cycle",
			UComposableCameraSubGraphNode::ValidateSubGraphHierarchy(AssetSub.Get(), AssetMix.Get(), ValidationError));

		FComposableCameraEvaluator EvalFromMix;
		EvalFromMix.BindContext(PCM, PCM);
		EvalFromMix.BuildFromTypeAsset(AssetMix.Get(), FComposableCameraParameterBlock{});
		EvalFromMix.BeginPlayEvaluator();
		EvalFromMix.StopEvaluation();
		EvalFromMix.TeardownNodes();

		FComposableCameraEvaluator EvalFromSub;
		EvalFromSub.BindContext(PCM, PCM);
		EvalFromSub.BuildFromTypeAsset(AssetSub.Get(), FComposableCameraParameterBlock{});
		EvalFromSub.BeginPlayEvaluator();
		EvalFromSub.StopEvaluation();
		EvalFromSub.TeardownNodes();
	}

	return true;
}

#if WITH_EDITOR
// ============================================================================
// C2-2. [P1] SubGraphNode::OnReset clears activation-#1 stale SourceParameterBlock refs
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2SubGraphResetClearsStaleParamsTest,
	"ComposableCameraSystem.Batch4.Cycle2.SubGraphResetClearsStaleParams",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2SubGraphResetClearsStaleParamsTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* ChildFov =
		NewObject<UComposableCameraFieldOfViewNode>(ChildAsset.Get());
	ChildFov->FieldOfView = 70.f;
	ChildAsset->NodeTemplates = { ChildFov };
	ChildAsset->NodePinOverrides.SetNum(1);
	{
		FComposableCameraExposedParameter FovParam;
		FovParam.ParameterName = TEXT("ChildFov");
		FovParam.PinType = EComposableCameraPinType::Float;
		FovParam.TargetNodeIndex = 0;
		FovParam.TargetPinName = TEXT("FieldOfView");
		ChildAsset->ExposedParameters.Add(FovParam);

		FComposableCameraInternalVariable ObjVar;
		ObjVar.VariableName = TEXT("ChildObj");
		ObjVar.VariableType = EComposableCameraPinType::Object;
		ObjVar.bResetEveryFrame = false;
		ChildAsset->ExposedVariables.Add(ObjVar);
	}
	ChildAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		ChildAsset->FullExecChain = { E0 };
	}
	ChildAsset->Build(false);

	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* SubNode =
		NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubNode->SubGraphAsset = ChildAsset.Get();
	ParentAsset->NodeTemplates = { SubNode };
	ParentAsset->NodePinOverrides.SetNum(1);
	{
		FComposableCameraExposedParameter ParentFovParam;
		ParentFovParam.ParameterName = TEXT("ParentFov");
		ParentFovParam.PinType = EComposableCameraPinType::Float;
		ParentFovParam.TargetNodeIndex = 0;
		ParentFovParam.TargetPinName = TEXT("ChildFov");
		ParentAsset->ExposedParameters.Add(ParentFovParam);

		FComposableCameraExposedParameter ParentObjParam;
		ParentObjParam.ParameterName = TEXT("ParentObj");
		ParentObjParam.PinType = EComposableCameraPinType::Object;
		ParentObjParam.TargetNodeIndex = 0;
		ParentObjParam.TargetPinName = TEXT("ChildObj");
		ParentAsset->ExposedParameters.Add(ParentObjParam);
	}
	ParentAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		ParentAsset->FullExecChain = { E0 };
	}
	ParentAsset->Build(false);

	TStrongObjectPtr<UComposableCameraFieldOfViewNode> Activation1Obj(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));

	// Activation #1: pass ParentFov=105 and ParentObj=Activation1Obj.
	FComposableCameraParameterBlock Params1;
	Params1.SetFloat(TEXT("ParentFov"), 105.f);
	Params1.SetObject(TEXT("ParentObj"), Activation1Obj.Get());

	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(ParentAsset.Get(), Params1);
	Evaluator.BeginPlayEvaluator();
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose Pose1 = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Activation #1 applies ParentFov=105",
		FMath::IsNearlyEqual(Pose1.GetEffectiveFieldOfView(), 105.0, 1e-2));
	{
		FBatch4RecordingReferenceCollector Collector;
		Evaluator.AddReferencedObjects(Collector);
		UTEST_TRUE("Activation #1 holds reference to Activation1Obj",
			Collector.Collected.Contains(Activation1Obj.Get()));
	}

	// Activation #2 via ResetState with empty parameters: neither stale 105 FOV nor Activation1Obj ref may survive.
	FComposableCameraParameterBlock EmptyParams;
	Evaluator.ResetState(FTransform::Identity, &EmptyParams);
	Evaluator.BeginPlayEvaluator();
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose Pose2 = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Post-reset activation restores default ChildFov=70 (not stale 105)",
		FMath::IsNearlyEqual(Pose2.GetEffectiveFieldOfView(), 70.0, 1e-2));
	{
		FBatch4RecordingReferenceCollector Collector;
		Evaluator.AddReferencedObjects(Collector);
		UTEST_FALSE("Post-reset SubGraph evaluator no longer retains Activation #1 UObject ref in SourceParameterBlock",
			Collector.Collected.Contains(Activation1Obj.Get()));
	}

	return true;
}
#endif

// ============================================================================
// C2-3. [P1] In-place ModifyExistingInstance modifier on BuildFromCameraClass native camera
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2InPlaceModifierOnCameraClassTest,
	"ComposableCameraSystem.Batch4.Cycle2.InPlaceModifierOnCameraClass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2InPlaceModifierOnCameraClassTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	// Temporarily configure AComposableCameraCameraBase CDO with a native FieldOfView node (90 deg).
	AComposableCameraCameraBase* BaseCDO = GetMutableDefault<AComposableCameraCameraBase>();
	TStrongObjectPtr<UComposableCameraFieldOfViewNode> CdoFovNode(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	CdoFovNode->FieldOfView = 90.f;
	TGuardValue<TArray<TObjectPtr<UComposableCameraCameraNodeBase>>> CdoNodesGuard(
		BaseCDO->CameraNodes,
		TArray<TObjectPtr<UComposableCameraCameraNodeBase>>{ CdoFovNode.Get() });

	UComposableCameraInstance* CamInst = PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{});
	UTEST_NOT_NULL("BuildFromCameraClass camera activated", CamInst);
	// PopulateAndFinishCameraInstance only calls BuildFromCameraClass for subclasses of AComposableCameraCameraBase;
	// invoke BuildFromCameraClass directly here to simulate a Blueprint/C++ subclass with CDO CameraNodes.
	CamInst->GetEvaluator().BuildFromCameraClass(AComposableCameraCameraBase::StaticClass());
	CamInst->BeginPlayCamera();
	UTEST_FALSE("OwnedRuntimeDataBlock starts null on BuildFromCameraClass camera",
		CamInst->GetEvaluator().OwnedRuntimeDataBlock.IsValid());

	++GFrameCounter;
	const FComposableCameraPose BaselinePose = CamInst->TickCamera(1.f / 60.f);
	UTEST_TRUE("Baseline BuildFromCameraClass FOV is 90",
		FMath::IsNearlyEqual(BaselinePose.GetEffectiveFieldOfView(), 90.0, 1e-2));

	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	UComposableCameraModifierBase* ModWrapper = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
	UComposableCameraFieldOfViewNode* ModTemplate = NewObject<UComposableCameraFieldOfViewNode>(ModWrapper);
	ModTemplate->FieldOfView = 55.f;
	ModWrapper->NodeTemplate = ModTemplate;
	ModWrapper->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	ModAsset->Modifiers.Add(ModWrapper);

	PCM->AddModifier(ModAsset.Get());
	UTEST_TRUE("OwnedRuntimeDataBlock lazily allocated for in-place modifier on BuildFromCameraClass",
		CamInst->GetEvaluator().OwnedRuntimeDataBlock.IsValid());

	++GFrameCounter;
	const FComposableCameraPose ModifiedPose = CamInst->TickCamera(1.f / 60.f);
	UTEST_TRUE("In-place modifier overrides BuildFromCameraClass FOV to 55",
		FMath::IsNearlyEqual(ModifiedPose.GetEffectiveFieldOfView(), 55.0, 1e-2));

	CamInst->GetEvaluator().ResetState(FTransform::Identity);
	++GFrameCounter;
	const FComposableCameraPose PostResetPose = CamInst->TickCamera(1.f / 60.f);
	UTEST_TRUE("In-place modifier still overrides BuildFromCameraClass FOV to 55 after ResetState",
		FMath::IsNearlyEqual(PostResetPose.GetEffectiveFieldOfView(), 55.0, 1e-2));

	PCM->RemoveModifier(ModAsset.Get());
	return true;
}

// ============================================================================
// C2-4. [P1] Pop-while-push RefLeaf PatchManager dedup & same-frame unit-test advance
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2PopWhilePushPatchDedupTest,
	"ComposableCameraSystem.Batch4.Cycle2.PopWhilePushPatchDedup",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2PopWhilePushPatchDedupTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> Contexts(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Cycle2Base"), TEXT("Cycle2Overlay") });

	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	auto MakeSimpleFovType = [](float Fov) -> TStrongObjectPtr<UComposableCameraTypeAsset>
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraFieldOfViewNode* Node = NewObject<UComposableCameraFieldOfViewNode>(Asset.Get());
		Node->FieldOfView = Fov;
		Asset->NodeTemplates = { Node };
		Asset->NodePinOverrides.AddDefaulted();
		Asset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		Asset->FullExecChain = { E0 };
#if WITH_EDITOR
		Asset->Build(false);
#endif
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> BaseCamType = MakeSimpleFovType(90.f);
	TStrongObjectPtr<UComposableCameraTypeAsset> OverlayCamType = MakeSimpleFovType(60.f);

	UComposableCameraInstance* BaseCam = PCM->ActivateNewCameraFromTypeAsset(
		BaseCamType.Get(), nullptr, FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{}, TEXT("Cycle2Base"));
	UTEST_NOT_NULL("Base camera activated", BaseCam);

	UComposableCameraDirector* BaseDirector = PCM->GetContextStack()->GetDirectorForContext(TEXT("Cycle2Base"));
	UTEST_NOT_NULL("Base director exists", BaseDirector);
	UComposableCameraPatchManager* BasePatchMgr = BaseDirector->GetPatchManager();
	UTEST_NOT_NULL("Base patch manager exists", BasePatchMgr);

	// Patch 1: 1.0s linear enter envelope (manual expiration).
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> EnterPatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	EnterPatchAsset->DefaultEnterDuration = 1.0f;
	EnterPatchAsset->DefaultExitDuration = 0.0f;
	EnterPatchAsset->DefaultEaseType = EComposableCameraPatchEase::Linear;
	EnterPatchAsset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	{
		UComposableCameraFieldOfViewNode* PatchFov = NewObject<UComposableCameraFieldOfViewNode>(EnterPatchAsset.Get());
		PatchFov->FieldOfView = 50.f;
		EnterPatchAsset->NodeTemplates = { PatchFov };
		EnterPatchAsset->NodePinOverrides.AddDefaulted();
		EnterPatchAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		EnterPatchAsset->FullExecChain = { E0 };
#if WITH_EDITOR
		EnterPatchAsset->Build(false);
#endif
	}

	// Patch 2: Frame-polled continuous patch with 0s ExitDuration (would expire immediately if Apply ran twice without dedup).
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PolledPatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	PolledPatchAsset->DefaultEnterDuration = 0.0f;
	PolledPatchAsset->DefaultExitDuration = 0.0f;
	PolledPatchAsset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	{
		UComposableCameraDirectionalKickNode* Kick = NewObject<UComposableCameraDirectionalKickNode>(PolledPatchAsset.Get());
		Kick->KickTranslation = FVector(10.0, 0.0, 0.0);
		PolledPatchAsset->NodeTemplates = { Kick };
		PolledPatchAsset->NodePinOverrides.AddDefaulted();
		PolledPatchAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		PolledPatchAsset->FullExecChain = { E0 };
#if WITH_EDITOR
		PolledPatchAsset->Build(false);
#endif
	}

	TStrongObjectPtr<UComposableCameraPatchHandle> EnterHandle(
		BasePatchMgr->AddPatch(EnterPatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	UTEST_NOT_NULL("Enter patch added", EnterHandle.Get());

	BasePatchMgr->RequestPatchThisFrame(PolledPatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{});
	UTEST_EQUAL("Both patches active before pop-while-push", BasePatchMgr->GetActivePatchCount(), 2);

	// 1.0s linear transition for push & pop-while-push.
	TStrongObjectPtr<UComposableCameraTransitionDataAsset> TransitionAsset(
		NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage()));
	UComposableCameraLinearTransition* LinearTrans = NewObject<UComposableCameraLinearTransition>(TransitionAsset.Get());
	LinearTrans->SetTransitionTime(1.0f);
	TransitionAsset->Transition = LinearTrans;

	// Push Overlay with transition (creates RefLeaf pointing to BaseDirector + BasePatchMgr),
	// then immediately Pop Overlay with transition (BaseDirector's tree now has RefLeaf -> Overlay -> RefLeaf -> BasePatchMgr).
	PCM->ActivateNewCameraFromTypeAsset(
		OverlayCamType.Get(), TransitionAsset.Get(), FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{}, TEXT("Cycle2Overlay"));
	PCM->PopCameraContext(TEXT("Cycle2Overlay"), TransitionAsset.Get());

	// Evaluate BaseDirector once on a fresh frame while polling the frame-polled patch once.
	++GFrameCounter;
	BasePatchMgr->RequestPatchThisFrame(PolledPatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{});
	(void)BaseDirector->Evaluate(0.25f);

	UTEST_EQUAL("Frame-polled patch NOT prematurely expired by pop-while-push duplicate Apply",
		BasePatchMgr->GetActivePatchCount(), 2);
	UTEST_TRUE("Enter patch envelope stepped once (0.25s, not double-stepped to 0.50s)",
		FMath::IsNearlyEqual(EnterHandle->GetAlpha(), 0.25f, 1e-2f));

	// Part B: Consecutive Director->Evaluate calls WITHOUT pop-while-push on the SAME GFrameCounter
	// must still advance patch envelopes normally (preserving unit-test loops).
	BasePatchMgr->DestroyAll();
	// Re-activate BaseCam without transition to clear the pop-while-push RefLeaf.
	PCM->ActivateNewCameraFromTypeAsset(
		BaseCamType.Get(), nullptr, FComposableCameraActivateParams{},
		FComposableCameraParameterBlock{}, TEXT("Cycle2Base"));

	TStrongObjectPtr<UComposableCameraPatchHandle> LoopHandle(
		BasePatchMgr->AddPatch(EnterPatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	UTEST_NOT_NULL("Loop patch added", LoopHandle.Get());

	// Deliberately keep GFrameCounter unchanged across two Evaluate calls.
	(void)BaseDirector->Evaluate(0.2f);
	(void)BaseDirector->Evaluate(0.2f);
	UTEST_TRUE("Consecutive Director->Evaluate calls on same GFrameCounter advance envelope normally (0.4)",
		FMath::IsNearlyEqual(LoopHandle->GetAlpha(), 0.4f, 1e-2f));

	BasePatchMgr->DestroyAll();
	return true;
}

#if WITH_EDITOR
// ============================================================================
// C2-5. [P1] ResetState preserves LiveEdit override when value equals Base over DefaultPinOverride
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2ResetStateLiveEditEqualsBaseTest,
	"ComposableCameraSystem.Batch4.Cycle2.ResetStateLiveEditEqualsBase",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2ResetStateLiveEditEqualsBaseTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovNode->FieldOfView = 90.f; // Base template value = 90
	TypeAsset->NodeTemplates = { FovNode };
	TypeAsset->NodePinOverrides.SetNum(1);
	{
		// Default pin override = 60 (overrides Base=90 in compiled DataBlock).
		FComposableCameraPinOverride PinOv;
		PinOv.PinName = TEXT("FieldOfView");
		PinOv.bHasDefaultOverride = true;
		PinOv.DefaultValueOverride = TEXT("60");
		TypeAsset->NodePinOverrides[0].Overrides.Add(PinOv);
	}
	TypeAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { E0 };
	}
	TypeAsset->Build(false);

	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose InitialPose = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Initial FOV comes from DefaultPinOverride (60)",
		FMath::IsNearlyEqual(InitialPose.GetEffectiveFieldOfView(), 60.0, 1e-2));

	// LiveEdit sets FieldOfView to 90 (equal to Base template, overriding the DefaultPinOverride=60).
	TStrongObjectPtr<UComposableCameraFieldOfViewNode> TrialNode(
		NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
	TrialNode->FieldOfView = 90.f;
	FProperty* FovProp = FindFProperty<FProperty>(
		UComposableCameraFieldOfViewNode::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView));
	UTEST_NOT_NULL("FieldOfView property found", FovProp);

	UTEST_TRUE("SetNodeLiveEditProperty succeeded",
		Evaluator.SetNodeLiveEditProperty(0, FovProp, TrialNode.Get()));
	Evaluator.RefreshNodeLiveEditState(0, FovProp->GetFName());
	UTEST_TRUE("Node reports active LiveEdit overrides when value matches Base",
		Evaluator.NodeHasLiveEditOverrides(0));

	Evaluator.InvalidateTickCache();
	const FComposableCameraPose BeforeReset = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Pre-reset tick uses LiveEdit FOV (90)",
		FMath::IsNearlyEqual(BeforeReset.GetEffectiveFieldOfView(), 90.0, 1e-2));

	// ResetState must replay the LiveEdit override even though Live==Base, not drop back to DefaultPinOverride (60).
	Evaluator.ResetState(FTransform::Identity);
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose AfterReset = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("Post-reset tick preserves LiveEdit FOV (90) matching Base over DefaultPinOverride (60)",
		FMath::IsNearlyEqual(AfterReset.GetEffectiveFieldOfView(), 90.0, 1e-2));

	// Removing the LiveEdit property cleanly restores DefaultPinOverride (60) and clears override flag.
	Evaluator.RemoveNodeLiveEditProperty(0, FovProp->GetFName());
	Evaluator.RefreshNodeLiveEditState(0, FovProp->GetFName());
	UTEST_FALSE("NodeHasLiveEditOverrides returns false after removal",
		Evaluator.NodeHasLiveEditOverrides(0));
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose AfterRemove = Evaluator.TickEvaluator(0.016f);
	UTEST_TRUE("After LiveEdit removal, FOV returns to DefaultPinOverride (60)",
		FMath::IsNearlyEqual(AfterRemove.GetEffectiveFieldOfView(), 60.0, 1e-2));

	return true;
}
#endif

// ============================================================================
// C2-6. [P1] PatchSection::TrySampleChannelForName ignores mismatched orphaned channels
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2PatchSectionOrphanChannelTypeSafetyTest,
	"ComposableCameraSystem.Batch4.Cycle2.PatchSectionOrphanChannelTypeSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2PatchSectionOrphanChannelTypeSafetyTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter ToggleParam;
		ToggleParam.ParameterName = TEXT("ToggleParam");
		ToggleParam.PinType = EComposableCameraPinType::Bool;
		PatchAsset->ExposedParameters.Add(ToggleParam);

		FComposableCameraExposedParameter VecParam;
		VecParam.ParameterName = TEXT("VecParam");
		VecParam.PinType = EComposableCameraPinType::Vector3D;
		PatchAsset->ExposedParameters.Add(VecParam);

		FComposableCameraExposedParameter FallbackVec;
		FallbackVec.ParameterName = TEXT("FallbackVec");
		FallbackVec.PinType = EComposableCameraPinType::Vector3D;
		PatchAsset->ExposedParameters.Add(FallbackVec);
	}

	TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> Section(
		NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage()));
	Section->PatchAsset = PatchAsset.Get();
	Section->RebuildBagsFromPatchAsset();
	Section->Parameters.SetValueStruct(TEXT("FallbackVec"), FVector(10.0, 20.0, 30.0));

	// Case A: Orphaned Scalar channel shadows a valid Bool channel of the same name.
	Section->AddScalarParameterKey(TEXT("ToggleParam"), FFrameNumber(0), 99.f);
	Section->AddBoolParameterKey(TEXT("ToggleParam"), FFrameNumber(0), true);

	// Case B: Orphaned Bool channel would corrupt a valid Vector3D channel of the same name.
	Section->AddBoolParameterKey(TEXT("VecParam"), FFrameNumber(0), true);
	Section->AddVectorParameterKey(TEXT("VecParam"), FFrameNumber(0), FVector(1.0, 2.0, 3.0));

	// Case C: Orphaned Bool channel with no matching Vector3D channel must fall back to bag cleanly.
	Section->AddBoolParameterKey(TEXT("FallbackVec"), FFrameNumber(0), true);

	FComposableCameraParameterBlock OutBlock;
	Section->BuildParameterBlock(FFrameTime(0), OutBlock);

	const FComposableCameraParameterValue* ToggleVal = OutBlock.Values.Find(TEXT("ToggleParam"));
	UTEST_NOT_NULL("ToggleParam sampled", ToggleVal);
	bool bToggle = false;
	UTEST_TRUE("ToggleParam has Bool type and sampled true (not shadowed by orphan Scalar)",
		ToggleVal->PinType == EComposableCameraPinType::Bool && ToggleVal->Get<bool>(bToggle) && bToggle);

	const FComposableCameraParameterValue* VecVal = OutBlock.Values.Find(TEXT("VecParam"));
	UTEST_NOT_NULL("VecParam sampled", VecVal);
	FVector SampledVec = FVector::ZeroVector;
	UTEST_TRUE("VecParam has Vector3D type and sampled (1,2,3) (not corrupted by orphan Bool)",
		VecVal->PinType == EComposableCameraPinType::Vector3D
		&& VecVal->Get<FVector>(SampledVec)
		&& SampledVec.Equals(FVector(1.0, 2.0, 3.0), 1e-2));

	const FComposableCameraParameterValue* FallbackVal = OutBlock.Values.Find(TEXT("FallbackVec"));
	UTEST_NOT_NULL("FallbackVec populated from bag", FallbackVal);
	FVector FallbackVecResult = FVector::ZeroVector;
	UTEST_TRUE("FallbackVec ignored orphan Bool and fell back to bag (10,20,30)",
		FallbackVal->PinType == EComposableCameraPinType::Vector3D
		&& FallbackVal->Get<FVector>(FallbackVecResult)
		&& FallbackVecResult.Equals(FVector(10.0, 20.0, 30.0), 1e-2));

	return true;
}

#if WITH_EDITOR
// ============================================================================
// C2-7. [P1] UComposableCameraInstanceData::PostEditUndo updates outer UMovieScene::GetSignature
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle2InstanceDataPostEditUndoSignatureTest,
	"ComposableCameraSystem.Batch4.Cycle2.InstanceDataPostEditUndoSignature",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle2InstanceDataPostEditUndoSignatureTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UMovieScene> Scene(NewObject<UMovieScene>(GetTransientPackage()));
	UMovieSceneComposableCameraInstanceTrack* Track =
		Scene->AddTrack<UMovieSceneComposableCameraInstanceTrack>();
	UTEST_NOT_NULL("InstanceTrack added to MovieScene", Track);
	UTEST_NOT_NULL("InstanceData created as subobject of Track", Track->Instance.Get());

	const FGuid TrackSigBefore = Track->GetSignature();
	const FGuid SceneSigBefore = Scene->GetSignature();

	Track->Instance->PostEditUndo();

	UTEST_TRUE("Track signature updated by InstanceData::PostEditUndo",
		Track->GetSignature() != TrackSigBefore);
	UTEST_TRUE("Outer MovieScene signature updated by InstanceData::PostEditUndo",
		Scene->GetSignature() != SceneSigBefore);

	return true;
}
#endif

// ============================================================================
// C3-1. [P1-1] bContextScoped Mesh Patch migrates across hard-cut sibling CameraType exit
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle3MeshPatchHardCutMigrationTest,
	"ComposableCameraSystem.Batch4.Cycle3.MeshPatchMigratesAcrossHardCutSiblingExit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle3MeshPatchHardCutMigrationTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> Contexts(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Cycle3MeshBase") });

	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UComposableCameraMeshWorldSubsystem* Subsystem = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	UTEST_TRUE("Test fixtures valid", Scope.PC && PCM && Subsystem);

	UComposableCameraInstance* BaseCam = PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{},
		TEXT("Cycle3MeshBase"));
	UTEST_NOT_NULL("Base gameplay camera active", BaseCam);

	const UComposableCameraContextStack* Stack = PCM->GetContextStack();
	UComposableCameraDirector* BaseDirector = Stack ? Stack->GetDirectorForContext(TEXT("Cycle3MeshBase")) : nullptr;
	UTEST_NOT_NULL("Base Director exists", BaseDirector);
	UComposableCameraPatchManager* BasePatchMgr = BaseDirector->GetPatchManager();
	UTEST_NOT_NULL("Base PatchManager exists", BasePatchMgr);

	// Floor actor for blocking GroundHit queries.
	AActor* Floor = Scope.World->SpawnActor<AActor>();
	USphereComponent* FloorComp = NewObject<USphereComponent>(Floor);
	Floor->SetRootComponent(FloorComp);
	Floor->AddInstanceComponent(FloorComp);
	FloorComp->RegisterComponent();

	FHitResult OverlapHit(Floor, FloorComp, FVector(0.0, 0.0, 0.0), FVector::UpVector);
	OverlapHit.bBlockingHit = true;

	FHitResult PatchOnlyHit(Floor, FloorComp, FVector(200.0, 0.0, 0.0), FVector::UpVector);
	PatchOnlyHit.bBlockingHit = true;

	// CameraType Layer A (no ExitTransitionOverride -> hard-cut RetireContext -> DestroyAll on exit).
	TStrongObjectPtr<UComposableCameraTypeAsset> ZoneCamAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(ZoneCamAsset.Get());
		FovNode->FieldOfView = 75.f;
		ZoneCamAsset->NodeTemplates = { FovNode };
		ZoneCamAsset->NodePinOverrides.AddDefaulted();
		ZoneCamAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		ZoneCamAsset->FullExecChain = { E0 };
#if WITH_EDITOR
		ZoneCamAsset->Build(false);
#endif
	}
	TStrongObjectPtr<UComposableCameraMeshProfile> CameraTypeProfile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	CameraTypeProfile->Type = EComposableCameraMeshProfileType::CameraType;
	CameraTypeProfile->Camera.CameraType = ZoneCamAsset.Get();

	// Manual bContextScoped Patch Layer B (survives sibling CameraType hard-cut exit).
	TStrongObjectPtr<UComposableCameraMeshProfile> ManualPatchProfile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	ManualPatchProfile->Type = EComposableCameraMeshProfileType::Patch;
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> ManualPatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(ManualPatchProfile.Get()));
	ManualPatchAsset->DefaultEnterDuration = 0.0f;
	ManualPatchAsset->DefaultExitDuration = 0.0f;
	ManualPatchProfile->Patch.PatchAsset = ManualPatchAsset.Get();
	ManualPatchProfile->Patch.bContextScoped = true;
	ManualPatchProfile->Patch.ActivationParams.bOverrideExpirationType = true;
	ManualPatchProfile->Patch.ActivationParams.ExpirationType =
		static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);

	// Finite bContextScoped Patch Layer C (finishes naturally before exit -> must NOT re-trigger).
	TStrongObjectPtr<UComposableCameraMeshProfile> FinitePatchProfile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	FinitePatchProfile->Type = EComposableCameraMeshProfileType::Patch;
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> FinitePatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(FinitePatchProfile.Get()));
	FinitePatchAsset->DefaultEnterDuration = 0.0f;
	FinitePatchAsset->DefaultExitDuration = 0.0f;
	FinitePatchProfile->Patch.PatchAsset = FinitePatchAsset.Get();
	FinitePatchProfile->Patch.bContextScoped = true;
	FinitePatchProfile->Patch.ActivationParams.bOverrideExpirationType = true;
	FinitePatchProfile->Patch.ActivationParams.ExpirationType =
		static_cast<uint8>(EComposableCameraPatchExpirationType::Duration);
	FinitePatchProfile->Patch.ActivationParams.bOverrideDuration = true;
	FinitePatchProfile->Patch.ActivationParams.Duration = 0.1f;

	// Part A: Sibling CameraType hard-cut exit migrates active manual Patch, does NOT re-trigger finished finite Patch.
	{
		AComposableCameraMeshSurfaceStorageActor* Storage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();

		FComposableCameraMeshLayerDefinition LayerA;
		LayerA.LayerId = FGuid::NewGuid();
		LayerA.Name = TEXT("HardCutCamZone");
		LayerA.Priority = 10;
		LayerA.Profile = CameraTypeProfile.Get();

		FComposableCameraMeshLayerDefinition LayerB;
		LayerB.LayerId = FGuid::NewGuid();
		LayerB.Name = TEXT("ManualScopedPatch");
		LayerB.Priority = 5;
		LayerB.Profile = ManualPatchProfile.Get();

		FComposableCameraMeshLayerDefinition LayerC;
		LayerC.LayerId = FGuid::NewGuid();
		LayerC.Name = TEXT("FiniteScopedPatch");
		LayerC.Priority = 1;
		LayerC.Profile = FinitePatchProfile.Get();

		// Tri 0: Layer A covers (0,0,0) only.
		// Tri 1 & 2: Layer B & Layer C cover both (0,0,0) and (200,0,0).
		FComposableCameraMeshSurfaceAuthoringData Surface;
		Surface.Vertices = {
			FVector3f(-50.f, -50.f, 0.f), FVector3f(50.f, -50.f, 0.f), FVector3f(0.f, 50.f, 0.f),
			FVector3f(-200.f, -200.f, 0.f), FVector3f(500.f, -200.f, 0.f), FVector3f(150.f, 500.f, 0.f)
		};
		Surface.Indices = { 0, 1, 2,  3, 4, 5,  3, 4, 5 };
		Surface.TriangleLayerIds = { LayerA.LayerId, LayerB.LayerId, LayerC.LayerId };
		Storage->SetAuthoringData({ LayerA, LayerB, LayerC }, Surface);
		Subsystem->RegisterStorageActor(Storage);

		UTEST_TRUE("Enter overlapping CameraType + Manual Patch + Finite Patch",
			Subsystem->UpdateMeshLayers(Scope.PC, OverlapHit, {}));
		// Sweep the expired pre-migration handles off BasePatchMgr.
		(void)BasePatchMgr->Apply(0.0f, FComposableCameraPose{});

		const FName CamZoneContext = PCM->GetActiveContextName();
		UTEST_TRUE("CameraType Layer A pushed temporary context on top of Base",
			CamZoneContext != TEXT("Cycle3MeshBase") && !CamZoneContext.IsNone());
		UComposableCameraDirector* ZoneDirector = Stack->GetDirectorForContext(CamZoneContext);
		UTEST_NOT_NULL("Zone Director exists", ZoneDirector);
		TWeakObjectPtr<UComposableCameraPatchManager> ZonePatchMgr = ZoneDirector->GetPatchManager();
		UTEST_TRUE("Zone PatchManager valid", ZonePatchMgr.IsValid());
		UTEST_EQUAL("Both bContextScoped Patches migrated onto Zone Director",
			ZonePatchMgr->GetActivePatchCount(), 2);
		UTEST_EQUAL("Base Director has 0 active Patches while Zone Director owns them",
			BasePatchMgr->GetActivePatchCount(), 0);

		// Let Finite Patch Layer C finish naturally BEFORE Layer A exits.
		(void)ZonePatchMgr->Apply(0.0f, FComposableCameraPose{});
		(void)ZonePatchMgr->Apply(0.2f, FComposableCameraPose{});
		UTEST_EQUAL("Finite Patch naturally expired; Manual Patch remains active on Zone Director",
			ZonePatchMgr->GetActivePatchCount(), 1);
		UTEST_FALSE("Natural expiry does NOT mark PatchManager as destroyed by teardown",
			ZonePatchMgr->WasDestroyedByTeardown());

		// Exit Layer A (hard cut -> RetireContext -> DestroyAll on ZonePatchMgr) while staying inside Layer B & Layer C.
		UTEST_TRUE("Move to Patch-only region (exits CameraType Layer A via hard cut)",
			Subsystem->UpdateMeshLayers(Scope.PC, PatchOnlyHit, {}));
		UTEST_EQUAL("Base context resumed after Layer A hard cut",
			PCM->GetActiveContextName(), FName(TEXT("Cycle3MeshBase")));
		if (ZonePatchMgr.IsValid())
		{
			UTEST_TRUE("Retired Zone PatchManager marked WasDestroyedByTeardown()",
				ZonePatchMgr->WasDestroyedByTeardown());
		}
		UTEST_EQUAL("Surviving Manual Patch migrated to Base Director while finished Finite Patch did NOT re-trigger",
			BasePatchMgr->GetActivePatchCount(), 1);

		// Repeated update while staying in Patch-only region remains stable at 1 active Patch.
		UTEST_TRUE("Subsequent update in Patch-only region stays stable",
			Subsystem->UpdateMeshLayers(Scope.PC, PatchOnlyHit, {}));
		UTEST_EQUAL("Active Patch count stays 1 (no duplicate or finite re-trigger)",
			BasePatchMgr->GetActivePatchCount(), 1);

		Subsystem->ClearMeshLayers(Scope.PC);
		(void)BasePatchMgr->Apply(0.0f, FComposableCameraPose{});
		UTEST_EQUAL("ClearMeshLayers cleans up migrated Patch", BasePatchMgr->GetActivePatchCount(), 0);
		Subsystem->UnregisterStorageActor(Storage);
	}

	// Part B: Unloading CameraType storage actor while sibling Patch storage survives still migrates Manual Patch.
	{
		AComposableCameraMeshSurfaceStorageActor* CamStorage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		AComposableCameraMeshSurfaceStorageActor* PatchStorage =
			Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();

		FComposableCameraMeshLayerDefinition CamLayer;
		CamLayer.LayerId = FGuid::NewGuid();
		CamLayer.Name = TEXT("UnloadableCamZone");
		CamLayer.Priority = 10;
		CamLayer.Profile = CameraTypeProfile.Get();

		FComposableCameraMeshLayerDefinition PatchLayer;
		PatchLayer.LayerId = FGuid::NewGuid();
		PatchLayer.Name = TEXT("SurvivingManualPatch");
		PatchLayer.Priority = 5;
		PatchLayer.Profile = ManualPatchProfile.Get();

		FComposableCameraMeshSurfaceAuthoringData Tri;
		Tri.Vertices = { FVector3f(-100.f, -100.f, 0.f), FVector3f(100.f, -100.f, 0.f), FVector3f(0.f, 100.f, 0.f) };
		Tri.Indices = { 0, 1, 2 };
		Tri.TriangleLayerIds = { CamLayer.LayerId };
		CamStorage->SetAuthoringData({ CamLayer }, Tri);

		FComposableCameraMeshSurfaceAuthoringData PatchTri = Tri;
		PatchTri.TriangleLayerIds = { PatchLayer.LayerId };
		PatchStorage->SetAuthoringData({ PatchLayer }, PatchTri);

		Subsystem->RegisterStorageActor(CamStorage);
		Subsystem->RegisterStorageActor(PatchStorage);

		UTEST_TRUE("Enter both storages", Subsystem->UpdateMeshLayers(Scope.PC, OverlapHit, {}));
		(void)BasePatchMgr->Apply(0.0f, FComposableCameraPose{});
		UTEST_EQUAL("Base has 0 Patches while CamStorage context is active", BasePatchMgr->GetActivePatchCount(), 0);

		// Unload CamStorage (hard-cuts CamLayer context -> DestroyAll) while PatchStorage remains registered.
		Subsystem->UnregisterStorageActor(CamStorage);
		UTEST_TRUE("Next update migrates surviving PatchStorage Manual Patch to Base Director",
			Subsystem->UpdateMeshLayers(Scope.PC, OverlapHit, {}));
		UTEST_EQUAL("Surviving Manual Patch active on Base Director after sibling storage unload",
			BasePatchMgr->GetActivePatchCount(), 1);

		Subsystem->ClearMeshLayers(Scope.PC);
		(void)BasePatchMgr->Apply(0.0f, FComposableCameraPose{});
		Subsystem->UnregisterStorageActor(PatchStorage);
	}

	return true;
}

// ============================================================================
// C3-2. [P1-2 & P1-3] Immediate InstancedObject bind & explicit nullptr override on BuildFromCameraClass
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle3InstancedOverrideImmediateAndNullTest,
	"ComposableCameraSystem.Batch4.Cycle3.InstancedOverrideImmediateAndNullOnCameraClass",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle3InstancedOverrideImmediateAndNullTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	// Pivot actor rotated to Yaw = 90 deg so PivotRotateNode smoothing vs snap is directly measurable.
	AActor* PivotActor = Scope.World->SpawnActor<AActor>();
	UTEST_NOT_NULL("PivotActor spawned", PivotActor);
	USphereComponent* PivotRoot = NewObject<USphereComponent>(PivotActor);
	PivotActor->SetRootComponent(PivotRoot);
	PivotActor->AddInstanceComponent(PivotRoot);
	PivotRoot->RegisterComponent();
	PivotActor->SetActorRotation(FRotator(0.0, 90.0, 0.0));

	// Configure AComposableCameraCameraBase CDO with PivotRotateNode carrying a slow authored IIR interpolator (Speed=1).
	AComposableCameraCameraBase* BaseCDO = GetMutableDefault<AComposableCameraCameraBase>();
	TStrongObjectPtr<UComposableCameraPivotRotateNode> CdoRotateNode(
		NewObject<UComposableCameraPivotRotateNode>(GetTransientPackage()));
	CdoRotateNode->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
	CdoRotateNode->PivotActor = PivotActor;
	UComposableCameraIIRInterpolator* AuthoredSlowInterp =
		NewObject<UComposableCameraIIRInterpolator>(CdoRotateNode.Get());
	AuthoredSlowInterp->Speed = 1.f;
	AuthoredSlowInterp->bUseFixedStep = false;
	CdoRotateNode->Interpolator = AuthoredSlowInterp;

	TGuardValue<TArray<TObjectPtr<UComposableCameraCameraNodeBase>>> CdoNodesGuard(
		BaseCDO->CameraNodes,
		TArray<TObjectPtr<UComposableCameraCameraNodeBase>>{ CdoRotateNode.Get() });

	// Test A [P1-2]: ModifyExistingInstance modifier overriding Interpolator to a FAST interpolator (Speed=100)
	// must be bound immediately by ApplyInitialEffectiveModifiers (without requiring a subsequent BeginPlayEvaluator).
	{
		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> FastModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		FastModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
		UComposableCameraModifierBase* ModWrapper = NewObject<UComposableCameraModifierBase>(FastModAsset.Get());
		UComposableCameraPivotRotateNode* ModTemplate = NewObject<UComposableCameraPivotRotateNode>(ModWrapper);
		UComposableCameraIIRInterpolator* FastInterp = NewObject<UComposableCameraIIRInterpolator>(ModTemplate);
		FastInterp->Speed = 100.f;
		FastInterp->bUseFixedStep = false;
		ModTemplate->Interpolator = FastInterp;
		ModWrapper->NodeTemplate = ModTemplate;
		ModWrapper->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraPivotRotateNode, Interpolator));
		FastModAsset->Modifiers.Add(ModWrapper);

		ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
		ComposableCameraModifier::FModifierEntry Entry;
		Entry.Asset = FastModAsset.Get();
		Entry.Modifier = ModWrapper;
		EffectiveMods.FindOrAdd(UComposableCameraPivotRotateNode::StaticClass()).Add(
			GET_MEMBER_NAME_CHECKED(UComposableCameraPivotRotateNode, Interpolator), Entry);

		FComposableCameraEvaluator Eval;
		Eval.BindContext(PCM, PCM);
		Eval.BuildFromCameraClass(AComposableCameraCameraBase::StaticClass());
		Eval.ApplyEffectiveModifiers(EffectiveMods, /*bApplyNodeTemplateModifiers=*/true, /*bApplyLegacyBlueprintModifiers=*/false);

		FComposableCameraNodeEvaluator* NodeEval = Eval.GetCameraNodeEvaluator(0);
		UTEST_NOT_NULL("Native PivotRotateNode evaluator exists", NodeEval);
		const UObject* OverrideObj = nullptr;
		UTEST_TRUE("InstancedSubobjectOverride recorded immediately by ApplyInitialEffectiveModifiers",
			NodeEval->TryFindInstancedSubobjectOverride(TEXT("Interpolator"), OverrideObj) && OverrideObj != nullptr);

		// Tick directly WITHOUT calling BeginPlayEvaluator(): if BindPins() ran immediately, Speed=100 drives Yaw > 75 deg.
		FComposableCameraPose InputPose;
		InputPose.Rotation = FRotator::ZeroRotator;
		++GFrameCounter;
		const FComposableCameraPose OutPose = Eval.TickWithInputPose(0.05f, InputPose);
		UTEST_TRUE("Immediate BindPins() bound fast override interpolator (Yaw > 75, not slow ~4.4 deg)",
			OutPose.Rotation.Yaw > 75.0);
	}

	// Test B [P1-3]: Explicit nullptr override returns nullptr from ResolveInterpolatorTemplate (disables smoothing),
	// and RemoveModifier restores authored interpolator via ClearInstancedSubobjectOverride.
	{
		UComposableCameraInstance* CamInst = PCM->ActivateNewCamera(
			AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
			FComposableCameraActivateParams{},
			FOnCameraFinishConstructed{});
		UTEST_NOT_NULL("BuildFromCameraClass camera activated", CamInst);
		CamInst->GetEvaluator().BuildFromCameraClass(AComposableCameraCameraBase::StaticClass());
		CamInst->BeginPlayCamera();

		FComposableCameraNodeEvaluator* NodeEval = CamInst->GetEvaluator().GetCameraNodeEvaluator(0);
		UTEST_NOT_NULL("Native PivotRotateNode evaluator exists on running camera", NodeEval);
		const auto* TypedEval = static_cast<const TComposableCameraNodeEvaluator<UComposableCameraPivotRotateNode>*>(NodeEval);

		// Baseline tick with authored slow interpolator (Speed=1): smooth partial rotation (~4.4 deg).
		CamInst->ForcePoses(FTransform::Identity);
		++GFrameCounter;
		const FComposableCameraPose BaselinePose = CamInst->TickCamera(0.05f);
		UTEST_TRUE("Baseline authored slow interpolator damps yaw (1 < Yaw < 15)",
			BaselinePose.Rotation.Yaw > 1.0 && BaselinePose.Rotation.Yaw < 15.0);

		// Add ModifyExistingInstance modifier explicitly overriding Interpolator -> nullptr (None).
		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> NullModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		NullModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
		UComposableCameraModifierBase* NullModWrapper = NewObject<UComposableCameraModifierBase>(NullModAsset.Get());
		UComposableCameraPivotRotateNode* NullModTemplate = NewObject<UComposableCameraPivotRotateNode>(NullModWrapper);
		NullModTemplate->Interpolator = nullptr;
		NullModWrapper->NodeTemplate = NullModTemplate;
		NullModWrapper->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraPivotRotateNode, Interpolator));
		NullModAsset->Modifiers.Add(NullModWrapper);

		PCM->AddModifier(NullModAsset.Get());

		// Tick once so runtime modifier applies and disables smoothing.
		CamInst->ForcePoses(FTransform::Identity);
		++GFrameCounter;
		const FComposableCameraPose NullOverridePose = CamInst->TickCamera(0.05f);

		const UObject* StoredOverride = reinterpret_cast<const UObject*>(0x1);
		UTEST_TRUE("TryFindInstancedSubobjectOverride finds explicit nullptr override entry",
			NodeEval->TryFindInstancedSubobjectOverride(TEXT("Interpolator"), StoredOverride) && StoredOverride == nullptr);
		UTEST_NULL("ResolveInterpolatorTemplate returns nullptr (does NOT fall back to authored interpolator)",
			TypedEval->ResolveInterpolatorTemplate(TEXT("Interpolator"), AuthoredSlowInterp));
		UTEST_TRUE("Null interpolator override disables smoothing and snaps directly to target Yaw=90",
			FMath::IsNearlyEqual(NullOverridePose.Rotation.Yaw, 90.0, 1e-2));

		// RemoveModifier clears the override key via ClearInstancedSubobjectOverride -> restores authored interpolator.
		PCM->RemoveModifier(NullModAsset.Get());
		CamInst->ForcePoses(FTransform::Identity);
		++GFrameCounter;
		const FComposableCameraPose RestoredPose = CamInst->TickCamera(0.05f);

		UTEST_FALSE("RemoveModifier clears instanced subobject override key",
			NodeEval->TryFindInstancedSubobjectOverride(TEXT("Interpolator"), StoredOverride));
		UTEST_TRUE("ResolveInterpolatorTemplate restores authored interpolator after RemoveModifier",
			TypedEval->ResolveInterpolatorTemplate(TEXT("Interpolator"), AuthoredSlowInterp) == AuthoredSlowInterp);
		UTEST_TRUE("Restored authored slow interpolator damps yaw again (1 < Yaw < 15)",
			RestoredPose.Rotation.Yaw > 1.0 && RestoredPose.Rotation.Yaw < 15.0);
	}

	return true;
}

#if WITH_EDITOR
// ============================================================================
// C3-3. [P1-4] TypeAsset::PostLoad preloads NodeTemplates instanced subobjects before GetCompiledLayout()
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle3TypeAssetPostLoadPreloadsSubobjectsTest,
	"ComposableCameraSystem.Batch4.Cycle3.TypeAssetPostLoadPreloadsNodeInstancedSubobjects",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle3TypeAssetPostLoadPreloadsSubobjectsTest::RunTest(const FString& Parameters)
{
	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	const FString MountRoot = FString::Printf(TEXT("/Game/__CCSCycle3PostLoad_%s/"), *UniqueId);
	const FString TempDir = FPaths::Combine(
		FPaths::ProjectContentDir(), FString::Printf(TEXT("__CCSCycle3PostLoad_%s"), *UniqueId));
	const FString PkgName = MountRoot + TEXT("PostLoadSubobjectCamera");
	const FString AssetObjectPath = PkgName + TEXT(".PostLoadSubobjectCamera");

	IFileManager::Get().MakeDirectory(*TempDir, /*Tree=*/true);

	ON_SCOPE_EXIT
	{
		if (UPackage* LoadedPkg = FindPackage(nullptr, *PkgName))
		{
			ResetLoaders(LoadedPkg);
			TArray<UObject*> ObjectsInPkg;
			GetObjectsWithPackage(LoadedPkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
			for (UObject* Obj : ObjectsInPkg)
			{
				if (Obj)
				{
					Obj->ClearFlags(RF_Public | RF_Standalone);
					Obj->MarkAsGarbage();
				}
			}
			LoadedPkg->ClearFlags(RF_Public | RF_Standalone);
			LoadedPkg->MarkAsGarbage();
		}
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		IFileManager::Get().DeleteDirectory(*TempDir, /*RequireExists=*/false, /*Tree=*/true);
	};

	constexpr float AuthoredSpeed = 42.5f;

	// Create, build, save, and fully unload the package so reload exercises real linker PostLoad().
	{
		UPackage* Pkg = CreatePackage(*PkgName);
		UTEST_NOT_NULL("Temp package created", Pkg);

		UComposableCameraTypeAsset* CamAsset = NewObject<UComposableCameraTypeAsset>(
			Pkg, TEXT("PostLoadSubobjectCamera"), RF_Public | RF_Standalone);
		UComposableCameraPivotRotateNode* RotateNode = NewObject<UComposableCameraPivotRotateNode>(
			CamAsset, TEXT("PivotRotateTemplate"));
		UComposableCameraIIRInterpolator* Interp = NewObject<UComposableCameraIIRInterpolator>(
			RotateNode, TEXT("AuthoredIIR"));
		Interp->Speed = AuthoredSpeed; // Non-CDO value (CDO default is 1.0f).
		RotateNode->Interpolator = Interp;

		CamAsset->NodeTemplates = { RotateNode };
		CamAsset->NodeTemplateGuids = { FGuid::NewGuid() };
		CamAsset->NodePinOverrides.SetNum(1);
		CamAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		CamAsset->FullExecChain = { E0 };

		FComposableCameraExposedParameter SpeedParam;
		SpeedParam.ParameterName = TEXT("RotateSpeed");
		SpeedParam.DisplayName = FText::FromString(TEXT("Rotate Speed"));
		SpeedParam.PinType = EComposableCameraPinType::Float;
		SpeedParam.TargetNodeIndex = 0;
		SpeedParam.TargetPinName = TEXT("Interpolator.Speed");
		SpeedParam.bRequired = false;
		CamAsset->ExposedParameters.Add(SpeedParam);

		CamAsset->Build(/*bLogResult=*/false);

		const FString Filename = FPackageName::LongPackageNameToFilename(
			PkgName, FPackageName::GetAssetPackageExtension());
		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		SaveArgs.bSlowTask = false;
		UTEST_TRUE("Save temp TypeAsset package",
			UPackage::SavePackage(Pkg, CamAsset, *Filename, SaveArgs));

		ResetLoaders(Pkg);
		TArray<UObject*> ObjectsInPkg;
		GetObjectsWithPackage(Pkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
		for (UObject* Obj : ObjectsInPkg)
		{
			if (Obj)
			{
				Obj->ClearFlags(RF_Public | RF_Standalone);
				Obj->MarkAsGarbage();
			}
		}
		Pkg->ClearFlags(RF_Public | RF_Standalone);
		Pkg->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_NULL("Temp package fully unloaded before reload", FindPackage(nullptr, *PkgName));
	}

	// Reload from disk: PostLoad() must preload RotateNode->Interpolator BEFORE GetCompiledLayout().
	UComposableCameraTypeAsset* ReloadedAsset = LoadObject<UComposableCameraTypeAsset>(nullptr, *AssetObjectPath);
	UTEST_NOT_NULL("Reloaded TypeAsset from disk", ReloadedAsset);

	TSharedPtr<const FComposableCameraCompiledLayout> Layout = ReloadedAsset->GetCompiledLayout();
	UTEST_TRUE("Compiled layout exists after PostLoad", Layout.IsValid());

	const int32* ExposedSpeedOff = Layout->BaseLayoutDataBlock.ExposedParameterOffsets.Find(TEXT("RotateSpeed"));
	UTEST_NOT_NULL("Exposed RotateSpeed slot exists in compiled layout", ExposedSpeedOff);
	const float BakedExposedSpeed = Layout->BaseLayoutDataBlock.ReadValue<float>(*ExposedSpeedOff);
	UTEST_TRUE("PostLoad baked non-CDO Interpolator.Speed (42.5, not CDO default 1.0) into ExposedParameter slot",
		FMath::IsNearlyEqual(BakedExposedSpeed, AuthoredSpeed, 1e-2f));

	int32 InputSpeedOff = INDEX_NONE;
	UTEST_TRUE("ResolveEffectiveInputPinOffset finds Interpolator.Speed in compiled layout",
		Layout->BaseLayoutDataBlock.ResolveEffectiveInputPinOffset(0, TEXT("Interpolator.Speed"), InputSpeedOff));
	const float BakedInputSpeed = Layout->BaseLayoutDataBlock.ReadValue<float>(InputSpeedOff);
	UTEST_TRUE("PostLoad baked non-CDO Interpolator.Speed (42.5) into resolved input slot",
		FMath::IsNearlyEqual(BakedInputSpeed, AuthoredSpeed, 1e-2f));

	return true;
}
#endif

// ============================================================================
// Cycle 5 Runtime Regression Tests
// ============================================================================

// ============================================================================
// C5-1. [P0] Whole-node custom modifier subobject class swap safe & GC-rooted
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5WholeNodeModifierSubobjectClassSwapSafeTest,
	"ComposableCameraSystem.Batch4.Cycle5.WholeNodeModifierSubobjectClassSwapSafe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5WholeNodeModifierSubobjectClassSwapSafeTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	AActor* PivotActor = Scope.World->SpawnActor<AActor>();
	UTEST_NOT_NULL("PivotActor spawned", PivotActor);
	USphereComponent* PivotRoot = NewObject<USphereComponent>(PivotActor);
	PivotActor->SetRootComponent(PivotRoot);
	PivotActor->AddInstanceComponent(PivotRoot);
	PivotRoot->RegisterComponent();
	PivotActor->SetActorRotation(FRotator(0.0, 90.0, 0.0));

	// Part A: Swap IIRInterpolator (slow Speed=1) -> SpringDamperInterpolator (fast Frequency=80)
	// via whole-node ReactivateCamera modifier (NAME_None key).
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraPivotRotateNode* RotateNode =
			NewObject<UComposableCameraPivotRotateNode>(TypeAsset.Get());
		RotateNode->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
		RotateNode->PivotActor = PivotActor;
		UComposableCameraIIRInterpolator* SlowIIR =
			NewObject<UComposableCameraIIRInterpolator>(RotateNode);
		SlowIIR->Speed = 1.f;
		SlowIIR->bUseFixedStep = false;
		RotateNode->Interpolator = SlowIIR;

		TypeAsset->NodeTemplates = { RotateNode };
		TypeAsset->NodePinOverrides.AddDefaulted();
		TypeAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { E0 };
#if WITH_EDITOR
		TypeAsset->Build(false);
#endif

		TStrongObjectPtr<UComposableCameraInstance> CamInst(
			NewObject<UComposableCameraInstance>(Scope.World));
		CamInst->GetEvaluator().BindContext(PCM, CamInst.Get());
		CamInst->GetEvaluator().BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});

		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;
		UComposableCameraModifierBase* WholeNodeMod =
			NewObject<UComposableCameraModifierBase>(ModAsset.Get());
		UComposableCameraPivotRotateNode* ModTemplate =
			NewObject<UComposableCameraPivotRotateNode>(WholeNodeMod);
		UComposableCameraSpringDamperInterpolator* FastSpring =
			NewObject<UComposableCameraSpringDamperInterpolator>(ModTemplate);
		FastSpring->Frequency = 80.f;
		FastSpring->DampRatio = 1.f;
		ModTemplate->Interpolator = FastSpring;
		WholeNodeMod->NodeTemplate = ModTemplate;
		WholeNodeMod->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraPivotRotateNode, Interpolator));
		ModAsset->Modifiers.Add(WholeNodeMod);

		ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
		ComposableCameraModifier::FModifierEntry Entry;
		Entry.Asset = ModAsset.Get();
		Entry.Modifier = WholeNodeMod;
		EffectiveMods.FindOrAdd(UComposableCameraPivotRotateNode::StaticClass()).Add(NAME_None, Entry);

		CamInst->ApplyEffectiveModifiers(
			EffectiveMods,
			/*bApplyNodeTemplateModifiers=*/false,
			/*bApplyLegacyBlueprintModifiers=*/true);

		// Force GC: duplicated instanced subobject override must remain GC-rooted via evaluator AddReferencedObjects.
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		FComposableCameraNodeEvaluator* NodeEval = CamInst->GetEvaluator().GetCameraNodeEvaluator(0);
		UTEST_NOT_NULL("Native PivotRotateNode evaluator exists", NodeEval);
		const UObject* StoredOverride = nullptr;
		UTEST_TRUE("Whole-node modifier propagated instanced subobject override across GC",
			NodeEval->TryFindInstancedSubobjectOverride(TEXT("Interpolator"), StoredOverride)
			&& StoredOverride != nullptr
			&& StoredOverride->IsA<UComposableCameraSpringDamperInterpolator>());

		const auto* TypedEval =
			static_cast<const TComposableCameraNodeEvaluator<UComposableCameraPivotRotateNode>*>(NodeEval);
		UTEST_TRUE("ResolveInterpolatorTemplate returns SpringDamper override",
			TypedEval->ResolveInterpolatorTemplate(TEXT("Interpolator"), SlowIIR) == StoredOverride);

		CamInst->ForcePoses(FTransform::Identity);
		++GFrameCounter;
		const FComposableCameraPose OutPose = CamInst->TickCamera(0.05f);
		UTEST_TRUE("Swapped SpringDamperInterpolator drives Yaw > 60 deg (not slow IIR ~4.4 deg)",
			OutPose.Rotation.Yaw > 60.0);
	}

	// Part B: Same-named leaf property ("Interpolator.Speed") with different offset & type
	// across subclasses (PaddedInterpolatorA float vs smaller MismatchedInterpolatorB FName) must NOT OOB/crash.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraPivotRotateNode* RotateNode =
			NewObject<UComposableCameraPivotRotateNode>(TypeAsset.Get());
		UComposableCameraCycle5PaddedInterpolatorA* BaseInterp =
			NewObject<UComposableCameraCycle5PaddedInterpolatorA>(RotateNode);
		BaseInterp->Speed = 5.f;
		RotateNode->Interpolator = BaseInterp;

		TypeAsset->NodeTemplates = { RotateNode };
		TypeAsset->NodePinOverrides.AddDefaulted();
		TypeAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { E0 };
#if WITH_EDITOR
		TypeAsset->Build(false);
#endif

		TStrongObjectPtr<UComposableCameraInstance> CamInst(
			NewObject<UComposableCameraInstance>(Scope.World));
		CamInst->GetEvaluator().BindContext(PCM, CamInst.Get());
		CamInst->GetEvaluator().BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});

		TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
			NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
		ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;
		UComposableCameraModifierBase* WholeNodeMod =
			NewObject<UComposableCameraModifierBase>(ModAsset.Get());
		UComposableCameraPivotRotateNode* ModTemplate =
			NewObject<UComposableCameraPivotRotateNode>(WholeNodeMod);
		UComposableCameraCycle5MismatchedInterpolatorB* SwappedInterp =
			NewObject<UComposableCameraCycle5MismatchedInterpolatorB>(ModTemplate);
		SwappedInterp->Speed = TEXT("SwappedName");
		ModTemplate->Interpolator = SwappedInterp;
		WholeNodeMod->NodeTemplate = ModTemplate;
		WholeNodeMod->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraPivotRotateNode, Interpolator));
		ModAsset->Modifiers.Add(WholeNodeMod);

		ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
		ComposableCameraModifier::FModifierEntry Entry;
		Entry.Asset = ModAsset.Get();
		Entry.Modifier = WholeNodeMod;
		EffectiveMods.FindOrAdd(UComposableCameraPivotRotateNode::StaticClass()).Add(NAME_None, Entry);

		CamInst->ApplyEffectiveModifiers(
			EffectiveMods,
			/*bApplyNodeTemplateModifiers=*/false,
			/*bApplyLegacyBlueprintModifiers=*/true);

		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		FComposableCameraNodeEvaluator* NodeEval = CamInst->GetEvaluator().GetCameraNodeEvaluator(0);
		UTEST_NOT_NULL("Native PivotRotateNode evaluator exists for Part B", NodeEval);
		const UObject* StoredOverride = nullptr;
		UTEST_TRUE("Mismatched-property subobject swap propagated safely without OOB and survived GC",
			NodeEval->TryFindInstancedSubobjectOverride(TEXT("Interpolator"), StoredOverride)
			&& StoredOverride != nullptr
			&& StoredOverride->IsA<UComposableCameraCycle5MismatchedInterpolatorB>());
	}

	return true;
}

// ============================================================================
// C5-2. [P0] AutoDirector re-entrant asset swap during EvaluateDirector is safe
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5AutoDirectorReentrantAssetSwapSafeTest,
	"ComposableCameraSystem.Batch4.Cycle5.AutoDirectorReentrantAssetSwapSafe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5AutoDirectorReentrantAssetSwapSafeTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> Contexts(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Cycle5AutoDirBase") });

	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	AComposableCameraCycle5ReentrantTagPawn* Pawn =
		Scope.World->SpawnActor<AComposableCameraCycle5ReentrantTagPawn>();
	UTEST_NOT_NULL("Reentrant test pawn spawned", Pawn);

	UComposableCameraAutoDirectorComponent* AutoDir =
		NewObject<UComposableCameraAutoDirectorComponent>(Pawn);
	Pawn->AddInstanceComponent(AutoDir);
	AutoDir->RegisterComponent();
	AutoDir->SetAutoEvaluateEnabled(false);
	AutoDir->SetExplicitCameraManager(PCM);
	AutoDir->SetExplicitSubjectActor(Pawn);

	auto MakeSimpleTypeAsset = [](float Fov) -> UComposableCameraTypeAsset*
	{
		UComposableCameraTypeAsset* Asset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset);
		FovNode->FieldOfView = Fov;
		Asset->NodeTemplates = { FovNode };
		Asset->NodePinOverrides.AddDefaulted();
		Asset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		Asset->FullExecChain = { E0 };
#if WITH_EDITOR
		Asset->Build(false);
#endif
		return Asset;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeA(MakeSimpleTypeAsset(65.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeB(MakeSimpleTypeAsset(95.f));

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> SmallerAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage()));
	{
		FComposableCameraAutoDirectorRule SmallRule;
		SmallRule.RuleName = TEXT("SmallFallback");
		SmallRule.bEnabled = true;
		SmallRule.Priority = 1;
		SmallRule.CameraType = TypeB.Get();
		SmallerAsset->Rules.Add(SmallRule);
	}

	TStrongObjectPtr<UComposableCameraAutoDirectorDataAsset> LargerAsset(
		NewObject<UComposableCameraAutoDirectorDataAsset>(GetTransientPackage()));
	UComposableCameraCycle5ReentrantAutoDirectorCondition* ReentrantCond =
		NewObject<UComposableCameraCycle5ReentrantAutoDirectorCondition>(LargerAsset.Get());
	{
		FComposableCameraAutoDirectorRule R0;
		R0.RuleName = TEXT("DisabledRule0");
		R0.bEnabled = false;
		R0.Priority = 1;
		R0.CameraType = TypeA.Get();
		LargerAsset->Rules.Add(R0);

		FComposableCameraAutoDirectorRule R1;
		R1.RuleName = TEXT("DisabledRule1");
		R1.bEnabled = false;
		R1.Priority = 2;
		R1.CameraType = TypeA.Get();
		LargerAsset->Rules.Add(R1);

		FComposableCameraAutoDirectorRule R2;
		R2.RuleName = TEXT("LargeReentrantRule2");
		R2.bEnabled = true;
		R2.Priority = 10;
		R2.CameraType = TypeA.Get();
		R2.Condition = ReentrantCond;
		LargerAsset->Rules.Add(R2);
	}

	// Sub-case A: Condition clears AutoDirectorAsset to nullptr mid-evaluation.
	ReentrantCond->OnEvaluateCallback = [AutoDir]()
	{
		AutoDir->SetAutoDirectorAsset(nullptr, /*bEvaluateImmediately=*/false);
	};
	AutoDir->SetAutoDirectorAsset(LargerAsset.Get(), /*bEvaluateImmediately=*/false);
	AutoDir->EvaluateDirector(0.016f);

	UTEST_NULL("Asset cleared to nullptr without dereferencing stale pointer", AutoDir->AutoDirectorAsset.Get());
	UTEST_EQUAL("ActiveRuleIndex remains INDEX_NONE after re-entrant null swap",
		AutoDir->GetActiveRuleIndex(), INDEX_NONE);
	UTEST_EQUAL("ActiveRuleName remains NAME_None after re-entrant null swap",
		AutoDir->GetActiveRuleName(), FName(NAME_None));

	// Sub-case B: Condition at LargerAsset.Rules[2] swaps to SmallerAsset (1 rule) and evaluates immediately.
	// Outer frame must abort cleanly without OOB on Rules[2] and without clobbering SmallerAsset's active rule.
	ReentrantCond->OnEvaluateCallback = [AutoDir, SmallerPtr = SmallerAsset.Get()]()
	{
		AutoDir->SetAutoDirectorAsset(SmallerPtr, /*bEvaluateImmediately=*/true);
	};
	AutoDir->SetAutoDirectorAsset(LargerAsset.Get(), /*bEvaluateImmediately=*/false);
	AutoDir->EvaluateDirector(0.016f);

	UTEST_TRUE("AutoDirectorAsset swapped to SmallerAsset", AutoDir->AutoDirectorAsset.Get() == SmallerAsset.Get());
	UTEST_EQUAL("SmallerAsset active rule index (0) preserved (not clobbered by aborted outer index 2)",
		AutoDir->GetActiveRuleIndex(), 0);
	UTEST_EQUAL("SmallerAsset active rule name preserved",
		AutoDir->GetActiveRuleName(), FName(TEXT("SmallFallback")));

	// Sub-case C: IGameplayTagAssetInterface callback swaps asset to nullptr during GatherAggregatedTags.
	Pawn->OnQueryTagsCallback = [AutoDir]()
	{
		AutoDir->SetAutoDirectorAsset(nullptr, /*bEvaluateImmediately=*/false);
	};
	AutoDir->EvaluateDirector(0.016f);
	Pawn->OnQueryTagsCallback = nullptr;

	UTEST_NULL("Asset cleared safely during GatherAggregatedTags without null deref",
		AutoDir->AutoDirectorAsset.Get());
	UTEST_EQUAL("ActiveRuleIndex reset to INDEX_NONE after GatherAggregatedTags null swap",
		AutoDir->GetActiveRuleIndex(), INDEX_NONE);

	return true;
}

// ============================================================================
// C5-3. [P1] AddPatch RestartExisting re-duplicates RemainCondition instance
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5PatchRestartExistingResetsConditionInstanceTest,
	"ComposableCameraSystem.Batch4.Cycle5.PatchRestartExistingResetsConditionInstance",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5PatchRestartExistingResetsConditionInstanceTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	UComposableCameraPatchManager* PatchMgr = PCM->GetGlobalPatchManager();
	UTEST_NOT_NULL("Global PatchManager exists", PatchMgr);

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
		NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
	PatchAsset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Condition);
	PatchAsset->DefaultEnterDuration = 0.0f;
	PatchAsset->DefaultExitDuration = 0.5f;
	PatchAsset->DefaultSingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::RestartExisting;

	UComposableCameraCycle5LatchPatchCondition* CondTemplate =
		NewObject<UComposableCameraCycle5LatchPatchCondition>(PatchAsset.Get());
	CondTemplate->LatchAfterCalls = 2;
	PatchAsset->RemainCondition = CondTemplate;

	TStrongObjectPtr<UComposableCameraPatchHandle> InitialHandle(
		PatchMgr->AddPatch(PatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	UTEST_TRUE("Initial patch added", InitialHandle.IsValid() && InitialHandle->IsActive());

	FComposableCameraPose BasePose;
	// Call 1 & 2: remain true (Active).
	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Frame 1 stays Active", InitialHandle->GetPhase(), EComposableCameraPatchPhase::Active);

	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Frame 2 stays Active", InitialHandle->GetPhase(), EComposableCameraPatchPhase::Active);

	// Call 3: condition latches false permanently -> patch transitions to Exiting.
	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Frame 3 latches false and transitions to Exiting",
		InitialHandle->GetPhase(), EComposableCameraPatchPhase::Exiting);

	// RestartExisting while still in Exiting: must duplicate a fresh ConditionInstance (not keep latched false).
	TStrongObjectPtr<UComposableCameraPatchHandle> RestartedHandle(
		PatchMgr->AddPatch(PatchAsset.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	UTEST_TRUE("Restarted handle valid", RestartedHandle.IsValid());
	UTEST_EQUAL("Single active instance reused by RestartExisting", PatchMgr->GetActivePatchCount(), 1);

	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Restarted patch gets fresh ConditionInstance and stays Active on frame 1 (not Exiting)",
		RestartedHandle->GetPhase(), EComposableCameraPatchPhase::Active);

	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Restarted patch stays Active on frame 2",
		RestartedHandle->GetPhase(), EComposableCameraPatchPhase::Active);

	++GFrameCounter;
	(void)PatchMgr->Apply(0.016f, BasePose);
	UTEST_EQUAL("Fresh ConditionInstance latches false normally on frame 3",
		RestartedHandle->GetPhase(), EComposableCameraPatchPhase::Exiting);

	return true;
}

// ============================================================================
// C5-4. [P1] ContextStack::PruneRetiredContexts handles re-entrant teardown safely
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5ContextStackPruneRetiredReentrantSafeTest,
	"ComposableCameraSystem.Batch4.Cycle5.ContextStackPruneRetiredReentrantSafe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5ContextStackPruneRetiredReentrantSafeTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> Contexts(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Cycle5Base"), TEXT("Cycle5CtxA"), TEXT("Cycle5CtxB") });

	FCycle1TestWorldScope Scope;
	AComposableCameraPlayerCameraManager* PCM = Scope.SpawnInitializedPCM();
	UTEST_NOT_NULL("PCM spawned", PCM);

	UTEST_NOT_NULL("Base camera activated",
		PCM->ActivateNewCamera(
			AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
			FComposableCameraActivateParams{},
			FOnCameraFinishConstructed{},
			TEXT("Cycle5Base")));
	UTEST_NOT_NULL("CtxA camera activated",
		PCM->ActivateNewCamera(
			AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
			FComposableCameraActivateParams{},
			FOnCameraFinishConstructed{},
			TEXT("Cycle5CtxA")));
	UTEST_NOT_NULL("CtxB camera activated",
		PCM->ActivateNewCamera(
			AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
			FComposableCameraActivateParams{},
			FOnCameraFinishConstructed{},
			TEXT("Cycle5CtxB")));

	auto MakeTeardownPatch = [](int32 Id) -> UComposableCameraPatchTypeAsset*
	{
		UComposableCameraPatchTypeAsset* Patch = NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage());
		Patch->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
		Patch->DefaultEnterDuration = 0.0f;
		Patch->DefaultExitDuration = 0.0f;
		UComposableCameraCycle5ReentrantTeardownNode* Node =
			NewObject<UComposableCameraCycle5ReentrantTeardownNode>(Patch);
		Node->TeardownId = Id;
		Patch->NodeTemplates = { Node };
		Patch->NodePinOverrides.AddDefaulted();
		Patch->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		Patch->FullExecChain = { E0 };
#if WITH_EDITOR
		Patch->Build(false);
#endif
		return Patch;
	};

	const UComposableCameraContextStack* Stack = PCM->GetContextStack();
	UTEST_NOT_NULL("ContextStack exists", Stack);
	UComposableCameraDirector* DirA = Stack->GetDirectorForContext(TEXT("Cycle5CtxA"));
	UComposableCameraDirector* DirB = Stack->GetDirectorForContext(TEXT("Cycle5CtxB"));
	UTEST_TRUE("Directors A and B exist", DirA && DirB && DirA->GetPatchManager() && DirB->GetPatchManager());

	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchA(MakeTeardownPatch(1));
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchB(MakeTeardownPatch(2));
	TStrongObjectPtr<UComposableCameraPatchHandle> HandleA(
		DirA->GetPatchManager()->AddPatch(PatchA.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	TStrongObjectPtr<UComposableCameraPatchHandle> HandleB(
		DirB->GetPatchManager()->AddPatch(PatchB.Get(), FComposableCameraPatchActivateParams{}, FComposableCameraParameterBlock{}));
	UTEST_TRUE("Both context patches active", HandleA.IsValid() && HandleB.IsValid());

	// Pop CtxB with a finite transition so CtxB enters PendingDestroyEntries with a live RetiredRoot.
	TStrongObjectPtr<UComposableCameraTransitionDataAsset> PopTransAsset(
		NewObject<UComposableCameraTransitionDataAsset>(GetTransientPackage()));
	UComposableCameraLinearTransition* LinearTrans =
		NewObject<UComposableCameraLinearTransition>(PopTransAsset.Get());
	LinearTrans->SetTransitionTime(0.1f);
	PopTransAsset->Transition = LinearTrans;

	PCM->PopCameraContext(TEXT("Cycle5CtxB"), PopTransAsset.Get());

	FComposableCameraContextStackSnapshot SnapBefore;
	Stack->BuildDebugSnapshot(SnapBefore);
	UTEST_EQUAL("CtxB held in PendingDestroyEntries during pop transition", SnapBefore.PendingDestroyCount, 1);

	int32 TeardownCountA = 0;
	int32 TeardownCountB = 0;
	bool bTriggeredReentrantPop = false;
	ON_SCOPE_EXIT
	{
		UComposableCameraCycle5ReentrantTeardownNode::GOnTeardownCallback = nullptr;
	};
	UComposableCameraCycle5ReentrantTeardownNode::GOnTeardownCallback =
		[PCM, &TeardownCountA, &TeardownCountB, &bTriggeredReentrantPop](int32 TeardownId)
	{
		if (TeardownId == 2)
		{
			++TeardownCountB;
			if (!bTriggeredReentrantPop)
			{
				bTriggeredReentrantPop = true;
				// Re-enter PopCameraContext -> RetireContext -> PruneRetiredContexts while outer prune runs.
				PCM->PopCameraContext(TEXT("Cycle5CtxA"), nullptr);
			}
		}
		else if (TeardownId == 1)
		{
			++TeardownCountA;
		}
	};

	// Advance past transition duration: collapses RefLeaf, drops CtxB RetiredRoot, and triggers PruneRetiredContexts.
	++GFrameCounter;
	FComposableCameraPose EvalPose;
	const_cast<UComposableCameraContextStack*>(PCM->GetContextStack())->EvaluateInto(0.2f, EvalPose);

	UTEST_EQUAL("CtxB patch torn down exactly once", TeardownCountB, 1);
	UTEST_EQUAL("Re-entrantly popped CtxA patch torn down exactly once", TeardownCountA, 1);
	UTEST_EQUAL("Active context returned cleanly to Cycle5Base",
		PCM->GetActiveContextName(), FName(TEXT("Cycle5Base")));

	FComposableCameraContextStackSnapshot SnapAfter;
	Stack->BuildDebugSnapshot(SnapAfter);
	UTEST_EQUAL("PendingDestroyEntries empty after re-entrant prune", SnapAfter.PendingDestroyCount, 0);

	return true;
}

// ============================================================================
// C5-5. [P1] OcclusionFadeNode BeginDestroy & Evaluator dtor never lazily construct FGCObject
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5OcclusionFadeBeginDestroyDoesNotConstructGCObjectTest,
	"ComposableCameraSystem.Batch4.Cycle5.OcclusionFadeBeginDestroyDoesNotConstructGCObject",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5OcclusionFadeBeginDestroyDoesNotConstructGCObjectTest::RunTest(const FString& Parameters)
{
	const bool bConstructedBefore = UComposableCameraOcclusionFadeNode::IsFadeMaterialOwnershipConstructedForTest();
	const uint64 GetCallsBefore = UComposableCameraOcclusionFadeNode::GetFadeMaterialOwnershipGetCountForTest();

	// Case A: Standalone uninitialized UComposableCameraOcclusionFadeNode (Token == 0) through OnTeardown + real GC BeginDestroy().
	{
		TWeakObjectPtr<UComposableCameraOcclusionFadeNode> WeakNode =
			NewObject<UComposableCameraOcclusionFadeNode>(GetTransientPackage());
		UTEST_TRUE("Node created", WeakNode.IsValid());
		UTEST_EQUAL("Fresh node has Token == 0 before Initialize",
			WeakNode->GetStandaloneFadeOwnerTokenForTest(), static_cast<uint64>(0));

		WeakNode->OnTeardown();
		WeakNode->MarkAsGarbage();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

		UTEST_FALSE("Node destroyed by GC (BeginDestroy ran)", WeakNode.IsValid());
	}

	// Case B: Uninitialized native FOcclusionFadeNodeEvaluator destroyed without ever calling Initialize().
	{
		TStrongObjectPtr<UComposableCameraOcclusionFadeNode> Template(
			NewObject<UComposableCameraOcclusionFadeNode>(GetTransientPackage()));
		FComposableCameraNodeEvaluatorStorage Storage;
		const FComposableCameraNodeEvaluatorSizeInfo SizeInfo = Template->GetNodeEvaluatorSizeInfo();
		Storage.ReserveSingleSlab(SizeInfo.Size, FMath::Max<uint32>(SizeInfo.Alignment, 1u), 1);
		FComposableCameraNodeEvaluatorBuilder Builder(
			Storage, nullptr, GetTransientPackage(), 0, /*bInWrapExisting=*/false);
		FComposableCameraNodeEvaluator* Eval = Template->BuildNodeEvaluator(Builder);
		UTEST_NOT_NULL("Native OcclusionFadeNode evaluator built", Eval);
		Storage.DestroyObjects(/*bFreeMemory=*/true);
	}

	UTEST_EQUAL("BeginDestroy / OnTeardown / Evaluator dtor never invoked Ownership::Get()",
		UComposableCameraOcclusionFadeNode::GetFadeMaterialOwnershipGetCountForTest(), GetCallsBefore);
	UTEST_EQUAL("Ownership FGCObject construction state unchanged",
		UComposableCameraOcclusionFadeNode::IsFadeMaterialOwnershipConstructedForTest(), bConstructedBefore);

	return true;
}

// ============================================================================
// C5-6. [P1] LevelSequenceComponent runs BeginPlay compute node on build & reset
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5LevelSequenceComponentRunsBeginPlayComputeNodeTest,
	"ComposableCameraSystem.Batch4.Cycle5.LevelSequenceComponentRunsBeginPlayComputeNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5LevelSequenceComponentRunsBeginPlayComputeNodeTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	UTEST_NOT_NULL("Game world exists", Scope.World);

	AActor* TargetActor = Scope.World->SpawnActor<AActor>();
	UTEST_NOT_NULL("TargetActor spawned", TargetActor);
	USphereComponent* TargetRoot = NewObject<USphereComponent>(TargetActor);
	TargetActor->SetRootComponent(TargetRoot);
	TargetActor->AddInstanceComponent(TargetRoot);
	TargetRoot->RegisterComponent();
	TargetActor->SetActorRotation(FRotator(0.0, 75.0, 0.0));

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovNode->FieldOfView = 70.f;
	TypeAsset->NodeTemplates = { FovNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { E0 };
	}

	UComposableCameraBeginPlaySetRotationNode* BeginPlayRotNode =
		NewObject<UComposableCameraBeginPlaySetRotationNode>(TypeAsset.Get());
	BeginPlayRotNode->RotationSource = EComposableCameraSetRotationSource::FromActor;
	BeginPlayRotNode->RotationActorSource = EComposableCameraActorInputSource::ExplicitActor;
	BeginPlayRotNode->RotationActor = TargetActor;
	TypeAsset->ComputeNodeTemplates = { BeginPlayRotNode };
	TypeAsset->ComputeExecutionOrder = { 0 };
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	// Part A: EvaluateCameraInstance path (initial build + continuous advance + cold reset).
	{
		AComposableCameraLevelSequenceActor* LSActor =
			Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
		UTEST_NOT_NULL("LSActor spawned", LSActor);
		UComposableCameraLevelSequenceComponent* Output =
			LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
		UTEST_NOT_NULL("LSComponent exists", Output);
		Output->bCameraInstanceDriven = true;

		TStrongObjectPtr<UComposableCameraInstanceData> Values(
			NewObject<UComposableCameraInstanceData>(GetTransientPackage()));
		Values->InitializeFromType(TypeAsset.Get());

		Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/false);
		UTEST_TRUE("Initial EvaluateCameraInstance executes BeginPlaySetRotation (Yaw == 75)",
			FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentRotation().Yaw, 75.0, 1e-2));

		// Continuous step without reset must keep the BeginPlay rotation (BeginPlay is one-shot).
		TargetActor->SetActorRotation(FRotator(0.0, 135.0, 0.0));
		Output->EvaluateCameraInstance(*Values.Get(), 0.016f, /*bReset=*/false);
		UTEST_TRUE("Continuous step preserves initial BeginPlay Yaw (75)",
			FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentRotation().Yaw, 75.0, 1e-2));

		// Cold reset must re-execute BeginPlayEvaluator() and pick up updated Yaw (135).
		Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/true);
		UTEST_TRUE("Reset EvaluateCameraInstance re-runs BeginPlaySetRotation (Yaw == 135)",
			FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentRotation().Yaw, 135.0, 1e-2));

		Output->ReleaseCameraInstance();
	}

	// Part B: EvaluateOnce / EnsureInternalCamera(!InstanceValues) path.
	{
		AComposableCameraLevelSequenceActor* LSActor2 =
			Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
		UTEST_NOT_NULL("LSActor2 spawned", LSActor2);
		UComposableCameraLevelSequenceComponent* Output2 =
			LSActor2->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
		UTEST_NOT_NULL("LSComponent2 exists", Output2);
		Output2->bCameraInstanceDriven = false;
		Output2->TypeAssetReference.TypeAsset = TypeAsset.Get();

		Output2->TickComponent(0.016f, LEVELTICK_All, nullptr);
		UTEST_TRUE("EvaluateOnce / EnsureInternalCamera executes BeginPlaySetRotation (Yaw == 135)",
			FMath::IsNearlyEqual(Output2->OutputCineCameraComponent->GetComponentRotation().Yaw, 135.0, 1e-2));
	}

	return true;
}

// ============================================================================
// C5-7. [P1] InstanceTrack preserves non-AActor UObject* refs across transient suppression
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraCycle5InstanceTrackPreservesNonActorObjectAcrossSuppressionTest,
	"ComposableCameraSystem.Batch4.Cycle5.InstanceTrackPreservesNonActorObjectAcrossSuppression",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraCycle5InstanceTrackPreservesNonActorObjectAcrossSuppressionTest::RunTest(const FString& Parameters)
{
	FCycle1TestWorldScope Scope;
	UTEST_NOT_NULL("Game world exists", Scope.World);

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	AActor* SubjectActor = Scope.World->SpawnActor<AActor>();
	UTEST_TRUE("LSActor and SubjectActor spawned", LSActor && SubjectActor);

	UComposableCameraLevelSequenceComponent* Output =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LSComponent exists", Output);

	TStrongObjectPtr<UCurveFloat> TestCurve(
		NewObject<UCurveFloat>(GetTransientPackage()));

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraCycle5ObjectParamNode* ObjNode =
		NewObject<UComposableCameraCycle5ObjectParamNode>(TypeAsset.Get());
	TypeAsset->NodeTemplates = { ObjNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { E0 };
	}
	{
		FComposableCameraExposedParameter CurveParam;
		CurveParam.ParameterName = TEXT("CurveAsset");
		CurveParam.DisplayName = FText::FromString(TEXT("Curve Asset"));
		CurveParam.PinType = EComposableCameraPinType::Object;
		CurveParam.TargetNodeIndex = 0;
		CurveParam.TargetPinName = TEXT("CurveAsset");
		CurveParam.bRequired = false;
		TypeAsset->ExposedParameters.Add(CurveParam);

		FComposableCameraExposedParameter SubjectParam;
		SubjectParam.ParameterName = TEXT("SubjectActor");
		SubjectParam.DisplayName = FText::FromString(TEXT("Subject Actor"));
		SubjectParam.PinType = EComposableCameraPinType::Actor;
		SubjectParam.TargetNodeIndex = 0;
		SubjectParam.TargetPinName = TEXT("SubjectActor");
		SubjectParam.bRequired = false;
		TypeAsset->ExposedParameters.Add(SubjectParam);
	}
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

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
	const EPropertyBagResult SetCurveResult =
		Track->Instance->Camera.Parameters.SetValueObject(TEXT("CurveAsset"), TestCurve.Get());
	UTEST_EQUAL("Non-AActor CurveAsset stored in Parameters bag", SetCurveResult, EPropertyBagResult::Success);

	for (FComposableCameraInstanceBinding& Slot : Track->Instance->Subjects)
	{
		if (Slot.Input == TEXT("Parameters.SubjectActor"))
		{
			Slot.Binding = UE::MovieScene::FRelativeObjectBindingID(SubjectBindingGuid);
		}
	}

	// SectionA spans [0, 120); overlapping SectionB spans [30, 60) and transiently suppresses SectionA.
	UMovieSceneSection* SectionA = Track->CreateNewSection();
	SectionA->SetRange(TRange<FFrameNumber>(0, 120));
	Track->AddSection(*SectionA);

	UMovieSceneSection* SectionB = Track->CreateNewSection();
	SectionB->SetRange(TRange<FFrameNumber>(30, 60));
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

	// Frame 10: SectionA active -> both CurveAsset (X=777) and SubjectActor (Y=333) live.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(10)), EUpdatePositionMethod::Jump));
	UTEST_TRUE("Frame 10 (SectionA active) sees CurveAsset (X == 777)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, 777.0, 1e-2));
	UTEST_TRUE("Frame 10 (SectionA active) sees SubjectActor (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	// Frame 40: SectionB suppresses SectionA -> ClearEvaluationObjectRefs runs on SectionA.
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(40)), EUpdatePositionMethod::Jump));
	UTEST_TRUE("Frame 40 (SectionB active) sees CurveAsset (X == 777)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, 777.0, 1e-2));

	// Frame 80: SectionB ended, SectionA resumes WITHOUT bConfigurationChanged ->
	// non-AActor CurveAsset must still be intact (not wiped to nullptr during suppression).
	Player->SetPlaybackPosition(FMovieSceneSequencePlaybackParams(FFrameTime(FFrameNumber(80)), EUpdatePositionMethod::Jump));
	UTEST_TRUE("Frame 80 (SectionA resumed after suppression) preserves non-AActor CurveAsset (X == 777)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().X, 777.0, 1e-2));
	UTEST_TRUE("Frame 80 (SectionA resumed after suppression) re-resolves AActor SubjectActor (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
