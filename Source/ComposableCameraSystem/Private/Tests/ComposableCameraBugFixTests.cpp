// Copyright 2026 Sulley. All Rights Reserved.

// Tests for bugs fixed during the codebase review pass.
// BUG 4: ReactivateCurrentCamera null dereference
// BUG 6: SplineTransition Smooth vs Smoother produce different results

#if WITH_DEV_AUTOMATION_TESTS

#include "Math/ComposableCameraMath.h"
#include "Misc/ScopeExit.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "Debug/ComposableCameraViewportDebugLegendUtils.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "Interpolator/ComposableCameraSimpleSpringInterpolator.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraCollisionPushNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraLookAtNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraPostProcessNode.h"
#include "Nodes/ComposableCameraRotationConstraints.h"
#include "Nodes/ComposableCameraSetRotationNode.h"
#include "Nodes/ComposableCameraScreenSpacePivotNode.h"
#include "Nodes/ComposableCameraSpiralNode.h"
#include "Nodes/ComposableCameraSplineNode.h"
#include "Nodes/ComposableCameraVolumeConstraintNode.h"
#include "Transitions/ComposableCameraCylindricalTransition.h"
#include "Transitions/ComposableCameraInertializedTransition.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraSmoothTransition.h"
#include "Transitions/ComposableCameraSplineTransition.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Components/SceneComponent.h"
#include "Misc/AutomationTest.h"
#include "Curves/CurveFloat.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Kismet/KismetMathLibrary.h"

#define LOCTEXT_NAMESPACE "ComposableCameraBugFixTests"

namespace
{
	AActor* SpawnTestActorWithRoot(UWorld* World, const FVector& Location, const FRotator& Rotation = FRotator::ZeroRotator)
	{
		AActor* Actor = World ? World->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity) : nullptr;
		if (!Actor)
		{
			return nullptr;
		}

		USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("TestRoot"));
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocationAndRotation(Location, Rotation);
		return Actor;
	}

	const FComposableCameraViewportDebugLegendEntry* FindLegendEntryByLabel(const TCHAR* Label)
	{
		for (const FComposableCameraViewportDebugLegendEntry& Entry : FComposableCameraViewportDebug::GetLegendEntries())
		{
			if (Entry.Label && FCString::Strcmp(Entry.Label, Label) == 0)
			{
				return &Entry;
			}
		}
		return nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FViewportDebugLegendUsesSharedGizmoColorsTest,
	"System.Engine.ComposableCameraSystem.Debug.ViewportLegend.UsesSharedGizmoColors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FViewportDebugLegendUsesSharedGizmoColorsTest::RunTest(const FString& Parameters)
{
	auto FindLegendColor = [](TConstArrayView<FComposableCameraViewportDebugLegendEntry> Entries,
		const TCHAR* Label, FColor& OutColor) -> bool
	{
		for (const FComposableCameraViewportDebugLegendEntry& Entry : Entries)
		{
			if (Entry.Label && FCString::Strcmp(Entry.Label, Label) == 0)
			{
				OutColor = Entry.Color;
				return true;
			}
		}
		return false;
	};

	const TConstArrayView<FComposableCameraViewportDebugLegendEntry> Entries =
		FComposableCameraViewportDebug::GetLegendEntries();

	FColor LegendColor;
	UTEST_TRUE("LookAt legend entry exists",
		FindLegendColor(Entries, TEXT("LookAt"), LegendColor));
	const FColor LookAtColor = FComposableCameraViewportDebugColors::LookAt();
	UTEST_EQUAL("LookAt legend red matches its 3D sphere", LegendColor.R, LookAtColor.R);
	UTEST_EQUAL("LookAt legend green matches its 3D sphere", LegendColor.G, LookAtColor.G);
	UTEST_EQUAL("LookAt legend blue matches its 3D sphere", LegendColor.B, LookAtColor.B);

	UTEST_TRUE("CollisionPush legend entry exists",
		FindLegendColor(Entries, TEXT("CollisionPush"), LegendColor));
	const FColor CollisionPushColor = FComposableCameraViewportDebugColors::CollisionPushClear();
	UTEST_EQUAL("CollisionPush legend red matches its clear-state sphere", LegendColor.R, CollisionPushColor.R);
	UTEST_EQUAL("CollisionPush legend green matches its clear-state sphere", LegendColor.G, CollisionPushColor.G);
	UTEST_EQUAL("CollisionPush legend blue matches its clear-state sphere", LegendColor.B, CollisionPushColor.B);

	UTEST_TRUE("Spline node legend entry exists",
		FindLegendColor(Entries, TEXT("Spline (node)"), LegendColor));
	const FColor SplineColor = FComposableCameraViewportDebugColors::SplineNode();
	UTEST_EQUAL("Spline node legend red matches its 3D sphere", LegendColor.R, SplineColor.R);
	UTEST_EQUAL("Spline node legend green matches its 3D sphere", LegendColor.G, SplineColor.G);
	UTEST_EQUAL("Spline node legend blue matches its 3D sphere", LegendColor.B, SplineColor.B);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FViewportDebugLegendMatchesRuntimeClassesTest,
	"System.Engine.ComposableCameraSystem.Debug.ViewportLegend.MatchesRuntimeClasses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FViewportDebugLegendMatchesRuntimeClassesTest::RunTest(const FString& Parameters)
{
	const FComposableCameraViewportDebugLegendEntry* LookAtEntry = FindLegendEntryByLabel(TEXT("LookAt"));
	UTEST_TRUE("LookAt legend entry exists", LookAtEntry != nullptr);
	UTEST_TRUE("LookAt entry matches LookAt node class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*LookAtEntry, UComposableCameraLookAtNode::StaticClass()));
	UTEST_FALSE("LookAt entry does not match Spline node class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*LookAtEntry, UComposableCameraSplineNode::StaticClass()));

	const FComposableCameraViewportDebugLegendEntry* SplineNodeEntry = FindLegendEntryByLabel(TEXT("Spline (node)"));
	UTEST_TRUE("Spline node legend entry exists", SplineNodeEntry != nullptr);
	UTEST_TRUE("Spline node entry matches Spline node class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*SplineNodeEntry, UComposableCameraSplineNode::StaticClass()));
	UTEST_FALSE("Spline node entry does not match LookAt node class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*SplineNodeEntry, UComposableCameraLookAtNode::StaticClass()));

	const FComposableCameraViewportDebugLegendEntry* SmoothEntry = FindLegendEntryByLabel(TEXT("Smooth"));
	UTEST_TRUE("Smooth transition legend entry exists", SmoothEntry != nullptr);
	UTEST_TRUE("Smooth transition entry matches Smooth transition class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*SmoothEntry, UComposableCameraSmoothTransition::StaticClass()));
	UTEST_FALSE("Smooth transition entry does not match Linear transition class",
		ComposableCameraViewportDebugLegend::EntryMatchesClass(*SmoothEntry, UComposableCameraLinearTransition::StaticClass()));

	const FComposableCameraViewportDebugLegendEntry* SplineTransitionEntry = FindLegendEntryByLabel(TEXT("Spline (trans.)"));
	UTEST_TRUE("Spline transition legend entry exists", SplineTransitionEntry != nullptr);
	UTEST_TRUE("Spline transition entry matches Spline transition class name",
		ComposableCameraViewportDebugLegend::EntryMatchesClassName(*SplineTransitionEntry, UComposableCameraSplineTransition::StaticClass()->GetName()));
	UTEST_FALSE("Spline transition entry does not match Smooth transition class name",
		ComposableCameraViewportDebugLegend::EntryMatchesClassName(*SplineTransitionEntry, UComposableCameraSmoothTransition::StaticClass()->GetName()));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FViewportDebugSphereLabelsUseFrameLifetimeTest,
	"System.Engine.ComposableCameraSystem.Debug.ViewportSphereLabels.UseFrameLifetime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FViewportDebugSphereLabelsUseFrameLifetimeTest::RunTest(const FString& Parameters)
{
	UTEST_TRUE("Sphere labels use frame-local DrawDebugString lifetime",
		FMath::IsNearlyZero(FComposableCameraViewportDebug::GetSphereLabelDurationSeconds()));
	return true;
}

// ============================================================================
// Test: IIR fixed-step mode progresses when callers reset every frame
// BUG: Nodes such as ScreenSpacePivot and Spline reset their IIR interpolators
//      every tick from the current value to the latest target. At frame rates
//      above 120fps, fixed-step IIR stored the substep remainder but Reset()
//      either cleared it before enough time accumulated or held the output
//      until a later frame, causing packaged high-FPS cameras to freeze or
//      visibly stutter.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FIIRFixedStepPerFrameResetProgressesBelowMaxSubstepTest,
	"System.Engine.ComposableCameraSystem.Interpolator.IIR.FixedStepPerFrameResetProgressesBelowMaxSubstep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIIRFixedStepPerFrameResetProgressesBelowMaxSubstepTest::RunTest(const FString& Parameters)
{
	constexpr float SubframeDelta = 1.f / 240.f;

	TIIRInterpolator<double> Interpolator(10.f, true);
	Interpolator.Reset(0.0, 100.0);
	const double FirstValue = Interpolator.Run(SubframeDelta);

	Interpolator.Reset(FirstValue, 100.0);
	const double SecondValue = Interpolator.Run(SubframeDelta);

	UTEST_TRUE("Fixed-step IIR advances on the first sub-120Hz frame",
		FirstValue > 0.0);
	UTEST_TRUE("Repeated per-frame Reset below the fixed step advances every frame",
		SecondValue > FirstValue);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FIIRFixedStepZeroDeltaKeepsCurrentValueTest,
	"System.Engine.ComposableCameraSystem.Interpolator.IIR.FixedStepZeroDeltaKeepsCurrentValue",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIIRFixedStepZeroDeltaKeepsCurrentValueTest::RunTest(const FString& Parameters)
{
	TIIRInterpolator<double> Interpolator(10.f, true);
	Interpolator.Reset(25.0, 100.0);
	const double Value = Interpolator.Run(0.f);

	UTEST_TRUE("Zero DeltaTime keeps the current value",
		FMath::IsNearlyEqual(Value, 25.0, KINDA_SMALL_NUMBER));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FIIRFixedStepLargeDeltaUsesSubstepsTest,
	"System.Engine.ComposableCameraSystem.Interpolator.IIR.FixedStepLargeDeltaUsesSubsteps",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIIRFixedStepLargeDeltaUsesSubstepsTest::RunTest(const FString& Parameters)
{
	constexpr float StepDelta = 1.f / 120.f;
	constexpr float LargeDelta = 1.f / 30.f;
	constexpr double Target = 100.0;
	constexpr double Speed = 10.0;

	double Expected = 0.0;
	for (int32 StepIndex = 0; StepIndex < 4; ++StepIndex)
	{
		Expected = FMath::FInterpTo(Expected, Target, StepDelta, Speed);
	}

	TIIRInterpolator<double> Interpolator(Speed, true);
	Interpolator.Reset(0.0, Target);
	const double Value = Interpolator.Run(LargeDelta);

	UTEST_TRUE("Large DeltaTime uses fixed-size substeps",
		FMath::IsNearlyEqual(Value, Expected, KINDA_SMALL_NUMBER));
	UTEST_TRUE("Large DeltaTime does not snap directly to target",
		Value < Target);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FIIRNonFixedStepSubFrameDeltaProgressesTest,
	"System.Engine.ComposableCameraSystem.Interpolator.IIR.NonFixedStepSubFrameDeltaProgresses",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FIIRNonFixedStepSubFrameDeltaProgressesTest::RunTest(const FString& Parameters)
{
	TIIRInterpolator<double> Interpolator(10.f, false);
	Interpolator.Reset(0.0, 100.0);
	const double Value = Interpolator.Run(1.f / 240.f);

	UTEST_TRUE("Non-fixed IIR keeps original sub-frame behavior",
		Value > 0.0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSimpleSpringDoublePerFrameResetProgressesTowardTargetTest,
	"System.Engine.ComposableCameraSystem.Interpolator.SimpleSpring.DoublePerFrameResetProgressesTowardTarget",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSimpleSpringDoublePerFrameResetProgressesTowardTargetTest::RunTest(const FString& Parameters)
{
	TSimpleSpringInterpolator<double> Interpolator(1.f);
	Interpolator.Reset(0.0, 1.0);
	const double FirstValue = Interpolator.Run(1.f / 60.f);

	Interpolator.Reset(FirstValue, 1.0);
	const double SecondValue = Interpolator.Run(1.f / 60.f);

	UTEST_TRUE("First frame moves away from the current value",
		FirstValue > 0.0);
	UTEST_TRUE("Per-frame Reset keeps progressing toward the target",
		SecondValue > FirstValue);
	UTEST_TRUE("SimpleSpring double returns an absolute value, not only a delta",
		SecondValue < 1.0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSimpleSpringVectorPerFrameResetDoesNotDoubleAddCurrentTest,
	"System.Engine.ComposableCameraSystem.Interpolator.SimpleSpring.VectorPerFrameResetDoesNotDoubleAddCurrent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSimpleSpringVectorPerFrameResetDoesNotDoubleAddCurrentTest::RunTest(const FString& Parameters)
{
	TSimpleSpringInterpolator<FVector2d> Interpolator(1.f);
	Interpolator.Reset(FVector2d(0.5, 0.5), FVector2d(1.0, 1.0));
	const FVector2d Value = Interpolator.Run(1.f / 60.f);

	UTEST_TRUE("Vector SimpleSpring moves forward on X",
		Value.X > 0.5);
	UTEST_TRUE("Vector SimpleSpring moves forward on Y",
		Value.Y > 0.5);
	UTEST_TRUE("Vector SimpleSpring does not double-add the current X",
		Value.X < 1.0);
	UTEST_TRUE("Vector SimpleSpring does not double-add the current Y",
		Value.Y < 1.0);

	return true;
}

// ============================================================================
// Test: SmoothStep and SmootherStep produce different results (BUG 6)
// Verifies the Smooth/Smoother enum cases in SplineTransition call
// different math functions.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSmoothStepVsSmootherStepTest,
	"System.Engine.ComposableCameraSystem.Math.SmoothStepVsSmootherStep",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSmoothStepVsSmootherStepTest::RunTest(const FString& Parameters)
{
	// At T=0 and T=1 both functions return the same values (0 and 1).
	// At intermediate values they must differ.

	// T = 0
	UTEST_TRUE("SmoothStep(0) == 0", FMath::IsNearlyEqual(ComposableCameraSystem::SmoothStep(0.f), 0.f, 1e-6f));
	UTEST_TRUE("SmootherStep(0) == 0", FMath::IsNearlyEqual(ComposableCameraSystem::SmootherStep(0.f), 0.f, 1e-6f));

	// T = 1
	UTEST_TRUE("SmoothStep(1) == 1", FMath::IsNearlyEqual(ComposableCameraSystem::SmoothStep(1.f), 1.f, 1e-6f));
	UTEST_TRUE("SmootherStep(1) == 1", FMath::IsNearlyEqual(ComposableCameraSystem::SmootherStep(1.f), 1.f, 1e-6f));

	// T = 0.25. They must produce different values.
	{
		float Smooth = ComposableCameraSystem::SmoothStep(0.25f);
		float Smoother = ComposableCameraSystem::SmootherStep(0.25f);
		UTEST_FALSE("SmoothStep(0.25) != SmootherStep(0.25)", FMath::IsNearlyEqual(Smooth, Smoother, 1e-6f));

		// SmoothStep(0.25) = 0.25^2 * (3 - 2*0.25) = 0.0625 * 2.5 = 0.15625
		UTEST_TRUE("SmoothStep(0.25) = 0.15625", FMath::IsNearlyEqual(Smooth, 0.15625f, 1e-6f));

		// SmootherStep(0.25) = 0.25^3 * (0.25 * (0.25 * 6 - 15) + 10)
		//                    = 0.015625 * (0.25 * (-13.5) + 10)
		//                    = 0.015625 * 6.625 = 0.103515625
		UTEST_TRUE("SmootherStep(0.25) = 0.103516", FMath::IsNearlyEqual(Smoother, 0.103515625f, 1e-5f));
	}

	// T = 0.5. Both are 0.5 at the midpoint (symmetric).
	{
		float Smooth = ComposableCameraSystem::SmoothStep(0.5f);
		float Smoother = ComposableCameraSystem::SmootherStep(0.5f);
		UTEST_TRUE("SmoothStep(0.5) = 0.5", FMath::IsNearlyEqual(Smooth, 0.5f, 1e-6f));
		UTEST_TRUE("SmootherStep(0.5) = 0.5", FMath::IsNearlyEqual(Smoother, 0.5f, 1e-6f));
	}

	// T = 0.75. They must differ.
	{
		float Smooth = ComposableCameraSystem::SmoothStep(0.75f);
		float Smoother = ComposableCameraSystem::SmootherStep(0.75f);
		UTEST_FALSE("SmoothStep(0.75) != SmootherStep(0.75)", FMath::IsNearlyEqual(Smooth, Smoother, 1e-6f));
	}

	// Both functions should be monotonically increasing in [0, 1].
	{
		float PrevSmooth = 0.f;
		float PrevSmoother = 0.f;
		for (int i = 1; i <= 100; ++i)
		{
			float T = static_cast<float>(i) / 100.f;
			float S = ComposableCameraSystem::SmoothStep(T);
			float R = ComposableCameraSystem::SmootherStep(T);
			UTEST_TRUE("SmoothStep monotonic", S >= PrevSmooth - 1e-6f);
			UTEST_TRUE("SmootherStep monotonic", R >= PrevSmoother - 1e-6f);
			PrevSmooth = S;
			PrevSmoother = R;
		}
	}

	return true;
}

// ============================================================================
// Test: Director::ReactivateCurrentCamera with no running camera (BUG 4)
// Should return early without crashing.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FDirectorReactivateNoRunningCameraTest,
	"System.Engine.ComposableCameraSystem.Director.ReactivateNoRunningCamera",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FDirectorReactivateNoRunningCameraTest::RunTest(const FString& Parameters)
{
	// Create a Director with no running camera.
	UComposableCameraDirector* Director = NewObject<UComposableCameraDirector>();

	// ReactivateCurrentCamera should return early (nullptr) without crashing.
	UComposableCameraInstance* Result = Director->ReactivateCurrentCamera(
		nullptr,
		nullptr);

	UTEST_EQUAL("Returns nullptr when no running camera",
		Result, static_cast<UComposableCameraInstance*>(nullptr));

	return true;
}

// ============================================================================
// Test: LookAt preserves rotation when camera and target occupy the same point
// BUG: Spiral can place the camera exactly on its pivot (null/zero radius curve,
//      or a curve endpoint at radius 0). A downstream LookAt aimed at the same
//      pivot then asked FindLookAtRotation to solve a zero-length direction,
//      producing unstable/zero rotations instead of leaving the pose alone.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLookAtDegenerateTargetPreservesRotationTest,
	"System.Engine.ComposableCameraSystem.Nodes.LookAt.DegenerateTargetPreservesRotation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLookAtDegenerateTargetPreservesRotationTest::RunTest(const FString& Parameters)
{
	UComposableCameraLookAtNode* Node = NewObject<UComposableCameraLookAtNode>();
	Node->LookAtType = EComposableCameraLookAtType::ByPosition;
	Node->LookAtPosition = FVector::ZeroVector;
	Node->LookAtConstraintType = EComposableCameraLookAtConstraintType::Hard;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Position = FVector::ZeroVector;
	InPose.Rotation = FRotator(12.f, 34.f, 5.f);

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	UTEST_TRUE("Degenerate look-at keeps upstream rotation",
		OutPose.Rotation.Equals(InPose.Rotation, KINDA_SMALL_NUMBER));

	return true;
}

// ============================================================================
// Test: Spiral PivotActorInitialForward captures the pivot actor forward once
// BUG: PivotActorForward is live every frame; when LookAt syncs camera rotation
//      into ControlRotation and the pawn follows it, Spiral's basis changes
//      every frame and feeds back into LookAt. PivotActorInitialForward should
//      keep the actor-authored starting direction while ignoring later yaw.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSpiralPivotActorInitialForwardCapturesOnceTest,
	"System.Engine.ComposableCameraSystem.Nodes.Spiral.PivotActorInitialForwardCapturesOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSpiralPivotActorInitialForwardCapturesOnceTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	AActor* PivotActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator::ZeroRotator);

	UCurveFloat* RadiusCurve = NewObject<UCurveFloat>();
	RadiusCurve->FloatCurve.AddKey(0.f, 100.f);
	RadiusCurve->FloatCurve.AddKey(1.f, 100.f);

	UComposableCameraSpiralNode* Node = NewObject<UComposableCameraSpiralNode>();
	Node->PivotSourceType = EComposableCameraSpiralPivotSourceType::FromActor;
	Node->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->PivotActor = PivotActor;
	Node->RotationAxis = EComposableCameraSpiralRotationAxis::WorldUp;
	Node->ReferenceDirection = EComposableCameraSpiralReferenceDirection::PivotActorInitialForward;
	Node->RadiusCurve = RadiusCurve;
	Node->Duration = 10.f;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Position = FVector::ZeroVector;
	InPose.Rotation = FRotator::ZeroRotator;

	FComposableCameraPose FirstOutPose = InPose;
	Node->TickNode(0.016f, InPose, FirstOutPose);

	PivotActor->SetActorRotation(FRotator(0.f, 90.f, 0.f));

	FComposableCameraPose SecondOutPose = InPose;
	Node->TickNode(0.016f, InPose, SecondOutPose);


	UTEST_TRUE("Initial pivot actor forward stays captured",
		FirstOutPose.Position.Equals(FVector(100.f, 0.f, 0.f), KINDA_SMALL_NUMBER));
	UTEST_TRUE("Later pivot actor yaw does not rotate the spiral basis",
		SecondOutPose.Position.Equals(FirstOutPose.Position, KINDA_SMALL_NUMBER));

	return true;
}

// ============================================================================
// Test: Lens-only physical settings do not write exposure settings
// BUG: Lens/DoF application should not secretly enable physical exposure or
// write ISO. UE owns the physical relationship between f-stop and exposure
// when AutoExposureApplyPhysicalCameraExposure is enabled.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLensOnlyDoesNotWriteExposureSettingsTest,
	"System.Engine.ComposableCameraSystem.Pose.LensOnlyDoesNotWriteExposureSettings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLensOnlyDoesNotWriteExposureSettingsTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose Pose;
	Pose.PhysicalCameraBlendWeight = 1.f;
	Pose.ExposureBlendWeight = 0.f;
	Pose.ISO = 800.f;
	Pose.ShutterSpeed = 24.f;
	Pose.Aperture = 1.8f;
	Pose.FocusDistance = 500.f;

	FPostProcessSettings PostProcessSettings;
	PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure = true;
	PostProcessSettings.AutoExposureApplyPhysicalCameraExposure = true;
	PostProcessSettings.DepthOfFieldFstop = 4.f;
	PostProcessSettings.CameraISO = 100.f;
	Pose.ApplyPhysicalCameraSettings(PostProcessSettings);

	UTEST_TRUE("DoF f-stop is written by PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFstop);
	UTEST_TRUE("DoF focus is written by PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFocalDistance);
	UTEST_FALSE("ISO is not written by lens-only physical settings",
		PostProcessSettings.bOverride_CameraISO);
	UTEST_TRUE("ISO value is preserved",
		FMath::IsNearlyEqual(PostProcessSettings.CameraISO, 100.f, 1e-3f));
	UTEST_FALSE("Shutter is not written without ExposureBlendWeight",
		PostProcessSettings.bOverride_CameraShutterSpeed);
	UTEST_TRUE("Lens-only physical settings preserves existing physical exposure enabled state",
		PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure
		&& PostProcessSettings.AutoExposureApplyPhysicalCameraExposure);

	return true;
}

// ============================================================================
// Test: Lens-only physical settings do not enable physical exposure
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FLensOnlyDoesNotEnablePhysicalExposureTest,
	"System.Engine.ComposableCameraSystem.Pose.LensOnlyDoesNotEnablePhysicalExposure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FLensOnlyDoesNotEnablePhysicalExposureTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose Pose;
	Pose.PhysicalCameraBlendWeight = 1.f;
	Pose.ExposureBlendWeight = 0.f;
	Pose.Aperture = 1.8f;
	Pose.FocusDistance = 500.f;

	FPostProcessSettings PostProcessSettings;
	PostProcessSettings.AutoExposureApplyPhysicalCameraExposure = false;
	Pose.ApplyPhysicalCameraSettings(PostProcessSettings);

	UTEST_TRUE("DoF f-stop is written by PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFstop);
	UTEST_FALSE("Lens-only physical settings does not enable physical exposure",
		PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure);
	UTEST_FALSE("ISO is not written when physical exposure is disabled",
		PostProcessSettings.bOverride_CameraISO);

	return true;
}

// ============================================================================
// Test: DoF focus distance does not lerp out of Unreal's disabled sentinel
// BUG: DepthOfFieldFocalDistance default is 0, which UE treats as invalid /
// disabled. Lerp(0, Target, small weight) makes the focal plane only a few cm
// away during transitions, causing a full-screen blur spike.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhysicalBlendWeightDoesNotScaleFocusFromDisabledSentinelTest,
	"System.Engine.ComposableCameraSystem.Pose.PhysicalBlendWeightDoesNotScaleFocusFromDisabledSentinel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhysicalBlendWeightDoesNotScaleFocusFromDisabledSentinelTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose Pose;
	Pose.PhysicalCameraBlendWeight = 0.1f;
	Pose.Aperture = 2.8f;
	Pose.FocusDistance = 500.f;

	FPostProcessSettings PostProcessSettings;
	Pose.ApplyPhysicalCameraSettings(PostProcessSettings);

	UTEST_TRUE("DoF focus is written by partial PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFocalDistance);
	UTEST_TRUE("DoF focus snaps from disabled sentinel to target focus",
		FMath::IsNearlyEqual(PostProcessSettings.DepthOfFieldFocalDistance, 500.f, 1e-3f));
	UTEST_TRUE("DoF scale fades in from zero",
		PostProcessSettings.bOverride_DepthOfFieldScale
		&& FMath::IsNearlyEqual(PostProcessSettings.DepthOfFieldScale, 0.1f, 1e-3f));

	return true;
}

// ============================================================================
// Test: ExposureBlendWeight applies only exposure
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FExposureBlendWeightAppliesExposureOnlyTest,
	"System.Engine.ComposableCameraSystem.Pose.ExposureBlendWeightAppliesExposureOnly",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FExposureBlendWeightAppliesExposureOnlyTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose Pose;
	Pose.PhysicalCameraBlendWeight = 0.f;
	Pose.ExposureBlendWeight = 1.f;
	Pose.ISO = 800.f;
	Pose.ShutterSpeed = 24.f;
	Pose.Aperture = 1.8f;
	Pose.FocusDistance = 500.f;

	FPostProcessSettings PostProcessSettings;
	Pose.ApplyPhysicalCameraSettings(PostProcessSettings);

	UTEST_TRUE("ISO is written by ExposureBlendWeight",
		PostProcessSettings.bOverride_CameraISO);
	UTEST_TRUE("Shutter is written by ExposureBlendWeight",
		PostProcessSettings.bOverride_CameraShutterSpeed);
	UTEST_FALSE("ExposureBlendWeight does not toggle physical camera exposure",
		PostProcessSettings.bOverride_AutoExposureApplyPhysicalCameraExposure);
	UTEST_FALSE("DoF f-stop is not written without PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFstop);
	UTEST_FALSE("DoF focus is not written without PhysicalCameraBlendWeight",
		PostProcessSettings.bOverride_DepthOfFieldFocalDistance);

	return true;
}

// ============================================================================
// Test: ScreenSpacePivot ActorPosition uses the authored world-up offset
// BUG: GetCurrentPivot bypassed the already-resolved UPROPERTY values and read
//      the runtime data block directly, so Details-only values could resolve as
//      zero / null.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FScreenSpacePivotActorPositionUpOffsetTest,
	"System.Engine.ComposableCameraSystem.Nodes.ScreenSpacePivot.ActorPositionUsesUpOffset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FScreenSpacePivotActorPositionUpOffsetTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);

	AActor* PivotActor = SpawnTestActorWithRoot(
		World,
		FVector(1000.f, 0.f, 0.f),
		FRotator::ZeroRotator);

	UComposableCameraScreenSpacePivotNode* Node = NewObject<UComposableCameraScreenSpacePivotNode>();
	Node->PivotSource = EComposableCameraScreenSpacePivotSource::ActorPosition;
	Node->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->PivotActor = PivotActor;
	Node->PivotWorldUpOffset = 100.f;
	Node->PivotWorldPosition = FVector(1000.f, 0.f, 0.f);
	Node->Method = EComposableCameraScreenSpaceMethod::Rotate;
	Node->Initialize(Camera, nullptr);

	FComposableCameraPose InPose;
	InPose.Position = FVector::ZeroVector;
	InPose.Rotation = FRotator::ZeroRotator;
	InPose.SetFieldOfViewDegrees(90.f);

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	const bool bPitchStayedZero = FMath::IsNearlyZero(OutPose.Rotation.Pitch, 0.01f);


	UTEST_FALSE("ActorPosition up offset changes pitch", bPitchStayedZero);

	return true;
}

// ============================================================================
// Test: CollisionPush clears its previous position push before upstream nodes run
// BUG: OnPreTick wrote the unpushed position back to CameraPose, but TickCamera
//      had already copied CameraPose into the in-flight NewCameraPose, so upstream
//      nodes still saw the previous collision-pushed camera position.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCollisionPushPreTickRestoresInFlightPoseTest,
	"System.Engine.ComposableCameraSystem.Nodes.CollisionPush.PreTickRestoresInFlightPose",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCollisionPushPreTickRestoresInFlightPoseTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);

	AActor* PivotActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator::ZeroRotator);

	UComposableCameraCollisionPushNode* Node = NewObject<UComposableCameraCollisionPushNode>();
	Node->PivotActorSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->PivotActor = PivotActor;
	Node->Initialize(Camera, nullptr);

	FComposableCameraPose PreCollisionPose;
	PreCollisionPose.Position = FVector(100.f, 0.f, 50.f);
	PreCollisionPose.Rotation = FRotator::ZeroRotator;

	FComposableCameraPose TickOutPose = PreCollisionPose;
	Node->TickNode(0.016f, PreCollisionPose, TickOutPose);

	FComposableCameraPose NextFrameInFlightPose = PreCollisionPose;
	NextFrameInFlightPose.Position = FVector(25.f, 0.f, 50.f);
	Node->OnPreTick(0.016f, NextFrameInFlightPose, NextFrameInFlightPose);

	const bool bRestoredInFlightPose =
		NextFrameInFlightPose.Position.Equals(PreCollisionPose.Position, KINDA_SMALL_NUMBER);


	UTEST_TRUE("PreTick restores the in-flight pose, not only CameraPose", bRestoredInFlightPose);

	return true;
}

// ============================================================================
// Test: SetRotation writes the camera rotation from actor / vector / rotator
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSetRotationFromActorTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.FromActor",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSetRotationFromActorTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	AActor* ReferenceActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator(20.f, 45.f, 35.f));

	FComposableCameraRuntimeDataBlock RuntimeData;
	RuntimeData.Storage.SetNumZeroed(static_cast<int32>(sizeof(AActor*)));
	RuntimeData.SlotShapes.Add(0, {
		EComposableCameraPinType::Actor,
		static_cast<int32>(sizeof(AActor*)),
		nullptr
	});
	RuntimeData.RegisterReferenceSlot(EComposableCameraPinType::Actor, 0);
	RuntimeData.WriteValue<AActor*>(0, ReferenceActor);
	RuntimeData.DefaultValueOffsets.Add(FComposableCameraPinKey{0, TEXT("RotationActor")}, 0);

	UComposableCameraSetRotationNode* Node = NewObject<UComposableCameraSetRotationNode>();
	Node->RotationSource = EComposableCameraSetRotationSource::FromActor;
	Node->RotationActorSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->SetRuntimeDataBlock(&RuntimeData, 0);
	Node->Initialize(nullptr, nullptr);

	TestTrue(TEXT("ResolveAllInputPins initializes the rotation actor"),
		IsValid(ReferenceActor) && Node->RotationActor.Get() == ReferenceActor);

	FComposableCameraPose InPose;
	InPose.Rotation = FRotator::ZeroRotator;

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	const FRotator Expected = UKismetMathLibrary::MakeRotFromX(ReferenceActor->GetActorForwardVector());


	UTEST_TRUE("SetRotation FromActor uses actor forward",
		OutPose.Rotation.Equals(Expected, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSetRotationFromVectorTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.FromVector",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSetRotationFromVectorTest::RunTest(const FString& Parameters)
{
	UComposableCameraSetRotationNode* Node = NewObject<UComposableCameraSetRotationNode>();
	Node->RotationSource = EComposableCameraSetRotationSource::FromVector;
	Node->RotationVector = FVector(1.f, 1.f, 1.f);
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Rotation = FRotator::ZeroRotator;

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	const FRotator Expected = UKismetMathLibrary::MakeRotFromX(Node->RotationVector);
	UTEST_TRUE("SetRotation FromVector uses MakeRotFromX",
		OutPose.Rotation.Equals(Expected, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSetRotationFromRotatorTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.FromRotator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSetRotationFromRotatorTest::RunTest(const FString& Parameters)
{
	UComposableCameraSetRotationNode* Node = NewObject<UComposableCameraSetRotationNode>();
	Node->RotationSource = EComposableCameraSetRotationSource::FromRotator;
	Node->Rotation = FRotator(12.f, 34.f, 5.f);
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Rotation = FRotator::ZeroRotator;

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	UTEST_TRUE("SetRotation FromRotator writes literal rotation",
		OutPose.Rotation.Equals(Node->Rotation, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBeginPlaySetRotationFromRotatorTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.BeginPlayFromRotator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBeginPlaySetRotationFromRotatorTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);
	Camera->GetEvaluator().CameraPose.Rotation = FRotator::ZeroRotator;

	UComposableCameraBeginPlaySetRotationNode* Node = NewObject<UComposableCameraBeginPlaySetRotationNode>();
	Node->RotationSource = EComposableCameraSetRotationSource::FromRotator;
	Node->Rotation = FRotator(11.f, 22.f, 3.f);
	Node->Initialize(Camera, nullptr);
	Node->ExecuteBeginPlay();

	const FRotator ResultRotation = Camera->GetEvaluator().CameraPose.Rotation;
	const FRotator ResultLastFrameRotation = Camera->GetEvaluator().LastFrameCameraPose.Rotation;


	UTEST_TRUE("BeginPlay SetRotation writes initial camera rotation",
		ResultRotation.Equals(Node->Rotation, 0.01f));
	UTEST_TRUE("BeginPlay SetRotation seeds last-frame camera rotation",
		ResultLastFrameRotation.Equals(Node->Rotation, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBeginPlaySetRotationSeedsRotationConstraintsTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.BeginPlaySeedsRotationConstraints",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBeginPlaySetRotationSeedsRotationConstraintsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);
	Camera->GetEvaluator().CameraPose.Rotation = FRotator(0.f, 180.f, 0.f);
	Camera->GetEvaluator().LastFrameCameraPose.Rotation = Camera->GetEvaluator().CameraPose.Rotation;

	AActor* PivotActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator(0.f, 90.f, 0.f));

	UComposableCameraBeginPlaySetRotationNode* InitialRotationNode = NewObject<UComposableCameraBeginPlaySetRotationNode>();
	InitialRotationNode->RotationSource = EComposableCameraSetRotationSource::FromActor;
	InitialRotationNode->RotationActorSource = EComposableCameraActorInputSource::ExplicitActor;
	InitialRotationNode->RotationActor = PivotActor;
	InitialRotationNode->Initialize(Camera, nullptr);
	InitialRotationNode->ExecuteBeginPlay();

	UComposableCameraRotationConstraints* ConstraintNode = NewObject<UComposableCameraRotationConstraints>();
	ConstraintNode->bConstrainYaw = true;
	ConstraintNode->ConstrainYawType = EComposableCameraRotationConstrainType::ActorSpace;
	ConstraintNode->ActorForYawConstrainSource = EComposableCameraActorInputSource::ExplicitActor;
	ConstraintNode->ActorForYawConstrain = PivotActor;
	ConstraintNode->YawRange = FVector2D(-10.f, 10.f);
	ConstraintNode->bConstrainPitch = false;
	ConstraintNode->Initialize(Camera, nullptr);

	FComposableCameraPose OutPose = Camera->GetCameraPose();
	ConstraintNode->TickNode(0.016f, Camera->GetCameraPose(), OutPose);


	UTEST_TRUE("RotationConstraints starts from pivot forward instead of clamping old camera yaw",
		FMath::IsNearlyEqual(FMath::FindDeltaAngleDegrees(OutPose.Rotation.Yaw, 90.f), 0.f, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FBeginPlaySetRotationFeedsFirstRuntimeTickTest,
	"System.Engine.ComposableCameraSystem.Nodes.SetRotation.BeginPlayFeedsFirstRuntimeTick",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FBeginPlaySetRotationFeedsFirstRuntimeTickTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);
	FComposableCameraEvaluator& Eval = Camera->GetEvaluator();
	Eval.CameraPose.Rotation = FRotator(0.f, 180.f, 0.f);
	Eval.LastFrameCameraPose.Rotation = Eval.CameraPose.Rotation;

	AActor* PivotActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator(0.f, 90.f, 0.f));

	UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(World);

	UComposableCameraBeginPlaySetRotationNode* InitialRotationNode = NewObject<UComposableCameraBeginPlaySetRotationNode>(TypeAsset);
	InitialRotationNode->RotationSource = EComposableCameraSetRotationSource::FromActor;
	InitialRotationNode->RotationActorSource = EComposableCameraActorInputSource::ExplicitActor;

	UComposableCameraRotationConstraints* ConstraintNode = NewObject<UComposableCameraRotationConstraints>(TypeAsset);
	ConstraintNode->bConstrainYaw = true;
	ConstraintNode->ConstrainYawType = EComposableCameraRotationConstrainType::ActorSpace;
	ConstraintNode->ActorForYawConstrainSource = EComposableCameraActorInputSource::ExplicitActor;
	ConstraintNode->ActorForYawConstrain = PivotActor;
	ConstraintNode->YawRange = FVector2D(-10.f, 10.f);
	ConstraintNode->bConstrainPitch = false;

	TypeAsset->NodeTemplates = { ConstraintNode };
	TypeAsset->ComputeNodeTemplates = { InitialRotationNode };

	FComposableCameraExposedParameter& RotActorParam = TypeAsset->ExposedParameters.AddDefaulted_GetRef();
	RotActorParam.ParameterName = TEXT("RotationActor");
	RotActorParam.PinType = EComposableCameraPinType::Actor;
	RotActorParam.TargetNodeIndex = 1; // ComputeNodeTemplates[0] unified index = NodeTemplates.Num() + 0
	RotActorParam.TargetPinName = TEXT("RotationActor");

	FComposableCameraExecEntry ComputeEntry;
	ComputeEntry.EntryType = EComposableCameraExecEntryType::CameraNode;
	ComputeEntry.CameraNodeIndex = 0;
	TypeAsset->ComputeFullExecChain.Add(ComputeEntry);

	FComposableCameraExecEntry TickEntry;
	TickEntry.EntryType = EComposableCameraExecEntryType::CameraNode;
	TickEntry.CameraNodeIndex = 0;
	TypeAsset->FullExecChain.Add(TickEntry);

	FComposableCameraParameterBlock Params;
	Params.SetActor(TEXT("RotationActor"), PivotActor);

	Eval.BindContext(nullptr, Camera);
	Eval.BuildFromTypeAsset(TypeAsset, Params);

	FComposableCameraNodeEvaluator* RuntimeInitialRotationEval = Eval.GetComputeNodeEvaluator(0);
	AActor* ResolvedRotActor = nullptr;
	if (Eval.OwnedRuntimeDataBlock)
	{
		Eval.OwnedRuntimeDataBlock->TryResolveInputPin<AActor*>(1, TEXT("RotationActor"), ResolvedRotActor);
	}
	TestTrue(TEXT("Compute initialization resolves the rotation actor from its runtime slot in Arena"),
		IsValid(PivotActor)
		&& RuntimeInitialRotationEval != nullptr
		&& (Eval.ComputeNodes.IsEmpty() || Eval.ComputeNodes[0].Get() == nullptr)
		&& ResolvedRotActor == PivotActor);
	Camera->BeginPlayCamera();

	const FRotator BeginPlayRotation = Eval.CameraPose.Rotation;

	Camera->InvalidateTickCache();
	const FComposableCameraPose FirstTickPose = Camera->TickCamera(0.016f);


	UTEST_TRUE("BeginPlay chain sets camera to pivot actor forward before the first tick",
		FMath::IsNearlyEqual(FMath::FindDeltaAngleDegrees(BeginPlayRotation.Yaw, 90.f), 0.f, 0.01f));
	UTEST_TRUE("First TickCamera keeps the pivot-forward yaw inside RotationConstraints",
		FMath::IsNearlyEqual(FMath::FindDeltaAngleDegrees(FirstTickPose.Rotation.Yaw, 90.f), 0.f, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FActorPinDefaultOverrideDoesNotCreateNullRuntimeDefaultTest,
	"System.Engine.ComposableCameraSystem.TypeAsset.ActorPinDefaultOverrideDoesNotCreateNullRuntimeDefault",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FActorPinDefaultOverrideDoesNotCreateNullRuntimeDefaultTest::RunTest(const FString& Parameters)
{
	UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>();

	UComposableCameraBeginPlaySetRotationNode* ComputeNode =
		NewObject<UComposableCameraBeginPlaySetRotationNode>(TypeAsset);
	ComputeNode->RotationSource = EComposableCameraSetRotationSource::FromActor;
	TypeAsset->ComputeNodeTemplates.Add(ComputeNode);

	FComposableCameraNodeTemplatePinOverrides PinOverrides;
	FComposableCameraPinOverride ActorOverride;
	ActorOverride.PinName = TEXT("RotationActor");
	ActorOverride.bHasDefaultOverride = true;
	ActorOverride.DefaultValueOverride = TEXT("/Game/Maps/TestMap.TestMap:PersistentLevel.PivotActor");
	PinOverrides.Overrides.Add(ActorOverride);
	TypeAsset->ComputeNodePinOverrides.Add(PinOverrides);

	const FComposableCameraRuntimeDataBlock RuntimeData = TypeAsset->BuildRuntimeDataLayout();

	UTEST_FALSE("Actor per-instance defaults are not represented as null runtime defaults",
		RuntimeData.DefaultValueOffsets.Contains(FComposableCameraPinKey{0, TEXT("RotationActor")}));

	return true;
}

// ============================================================================
// Test: RotationConstraints ActorSpace reads explicit actors through the
// standard pin-to-UPROPERTY auto-resolution path.
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRotationConstraintsActorSpaceUsesExplicitActorPinDefaultsTest,
	"System.Engine.ComposableCameraSystem.Nodes.RotationConstraints.ActorSpaceUsesExplicitActorPinDefaults",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRotationConstraintsActorSpaceUsesExplicitActorPinDefaultsTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	AActor* ReferenceActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator(30.f, 90.f, 0.f));

	FComposableCameraRuntimeDataBlock RuntimeData;
	RuntimeData.Storage.SetNumZeroed(static_cast<int32>(sizeof(AActor*)) * 2);

	const int32 YawActorOffset = 0;
	const int32 PitchActorOffset = static_cast<int32>(sizeof(AActor*));
	RuntimeData.SlotShapes.Add(YawActorOffset, {
		EComposableCameraPinType::Actor,
		static_cast<int32>(sizeof(AActor*)),
		nullptr
	});
	RuntimeData.SlotShapes.Add(PitchActorOffset, {
		EComposableCameraPinType::Actor,
		static_cast<int32>(sizeof(AActor*)),
		nullptr
	});

	RuntimeData.RegisterReferenceSlot(EComposableCameraPinType::Actor, YawActorOffset);
	RuntimeData.RegisterReferenceSlot(EComposableCameraPinType::Actor, PitchActorOffset);
	RuntimeData.WriteValue<AActor*>(YawActorOffset, ReferenceActor);
	RuntimeData.WriteValue<AActor*>(PitchActorOffset, ReferenceActor);
	RuntimeData.DefaultValueOffsets.Add(FComposableCameraPinKey{0, TEXT("ActorForYawConstrain")}, YawActorOffset);
	RuntimeData.DefaultValueOffsets.Add(FComposableCameraPinKey{0, TEXT("ActorForPitchConstrain")}, PitchActorOffset);

	UComposableCameraRotationConstraints* Node = NewObject<UComposableCameraRotationConstraints>();
	Node->bConstrainYaw = true;
	Node->ConstrainYawType = EComposableCameraRotationConstrainType::ActorSpace;
	Node->ActorForYawConstrainSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->YawRange = FVector2D(-10.f, 10.f);

	Node->bConstrainPitch = true;
	Node->ConstrainPitchType = EComposableCameraRotationConstrainType::ActorSpace;
	Node->ActorForPitchConstrainSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->PitchRange = FVector2D(-5.f, 5.f);

	Node->SetRuntimeDataBlock(&RuntimeData, 0);
	Node->Initialize(nullptr, nullptr);

	UTEST_TRUE("ResolveAllInputPins writes yaw actor into UPROPERTY",
		Node->ActorForYawConstrain.Get() == ReferenceActor);
	UTEST_TRUE("ResolveAllInputPins writes pitch actor into UPROPERTY",
		Node->ActorForPitchConstrain.Get() == ReferenceActor);

	FComposableCameraPose InPose;
	InPose.Rotation = FRotator(50.f, 120.f, 0.f);

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	AddInfo(FString::Printf(
		TEXT("RotationConstraints ActorSpace result: Yaw=%.6f Pitch=%.6f, ExpectedYaw=100.000000 ExpectedPitch=35.000000"),
		OutPose.Rotation.Yaw,
		OutPose.Rotation.Pitch));

	UTEST_TRUE("Yaw range is centered on explicit actor forward",
		FMath::IsNearlyEqual(FMath::FindDeltaAngleDegrees(OutPose.Rotation.Yaw, 100.f), 0.f, 0.01f));
	UTEST_TRUE("Pitch range is centered on explicit actor forward",
		FMath::IsNearlyEqual(OutPose.Rotation.Pitch, 35.f, 0.01f));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FRotationConstraintsActorSpaceYawRangeWrapsAroundTest,
	"System.Engine.ComposableCameraSystem.Nodes.RotationConstraints.ActorSpaceYawRangeWrapsAround",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRotationConstraintsActorSpaceYawRangeWrapsAroundTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	AActor* ReferenceActor = SpawnTestActorWithRoot(
		World,
		FVector::ZeroVector,
		FRotator(0.f, 170.f, 0.f));

	UComposableCameraRotationConstraints* Node = NewObject<UComposableCameraRotationConstraints>();
	Node->bConstrainYaw = true;
	Node->ConstrainYawType = EComposableCameraRotationConstrainType::ActorSpace;
	Node->ActorForYawConstrainSource = EComposableCameraActorInputSource::ExplicitActor;
	Node->ActorForYawConstrain = ReferenceActor;
	Node->YawRange = FVector2D(-30.f, 30.f);
	Node->bConstrainPitch = false;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Rotation = FRotator(0.f, -175.f, 0.f);

	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);


	UTEST_TRUE("Yaw inside actor-relative range across +/-180 is preserved",
		FMath::IsNearlyEqual(FMath::FindDeltaAngleDegrees(OutPose.Rotation.Yaw, -175.f), 0.f, 0.01f));

	return true;
}

// ============================================================================
// Phase 0 Regression Tests
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase0ScreenSpacePivotPreservesUpstreamPositionTest,
	"System.Engine.ComposableCameraSystem.Phase0.ScreenSpacePivotPreservesUpstreamPosition",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase0ScreenSpacePivotPreservesUpstreamPositionTest::RunTest(const FString& Parameters)
{
	UComposableCameraScreenSpacePivotNode* Node = NewObject<UComposableCameraScreenSpacePivotNode>();
	Node->PivotSource = EComposableCameraScreenSpacePivotSource::WorldPosition;
	Node->PivotWorldPosition = FVector(500.f, 0.f, 100.f);
	Node->Method = EComposableCameraScreenSpaceMethod::Translate;
	Node->TranslationParams.CameraDistance = 200.f;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Position = FVector(100.f, 0.f, 100.f);
	InPose.Rotation = FRotator::ZeroRotator;
	FComposableCameraPose OutPose = InPose;

	// Previously crashed on null OwningCamera->GetCameraComponent() and overwrote upstream Position.
	Node->TickNode(0.016f, InPose, OutPose);

	UTEST_TRUE("Upstream X=100 + (400 - 200) shift places camera at X=300",
		FMath::IsNearlyEqual(OutPose.Position.X, 300.0, 0.5));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase0SplineNodeStubPreservesPoseTest,
	"System.Engine.ComposableCameraSystem.Phase0.SplineNodeStubPreservesPose",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase0SplineNodeStubPreservesPoseTest::RunTest(const FString& Parameters)
{
	UComposableCameraSplineNode* Node = NewObject<UComposableCameraSplineNode>();
	Node->SplineType = EComposableCameraSplineNodeSplineType::Bezier;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose InPose;
	InPose.Position = FVector(120.f, -340.f, 560.f);
	FComposableCameraPose OutPose = InPose;
	Node->TickNode(0.016f, InPose, OutPose);

	UTEST_TRUE("Unimplemented SplineType preserves upstream position instead of snapping to origin",
		OutPose.Position.Equals(InPose.Position, 0.01));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase0VolumeConstraintInteriorNoLagTest,
	"System.Engine.ComposableCameraSystem.Phase0.VolumeConstraintInteriorNoLag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase0VolumeConstraintInteriorNoLagTest::RunTest(const FString& Parameters)
{
	UComposableCameraVolumeConstraintNode* Node = NewObject<UComposableCameraVolumeConstraintNode>();
	Node->VolumeSource = EComposableCameraVolumeSource::Inline;
	Node->Shape = EComposableCameraVolumeShape::Box;
	Node->VolumeCenter = FVector::ZeroVector;
	Node->BoxExtents = FVector(500.f, 500.f, 500.f);

	UComposableCameraIIRInterpolator* Interp = NewObject<UComposableCameraIIRInterpolator>(Node);
	Interp->Speed = 2.f;
	Node->ClampInterpolator = Interp;
	Node->Initialize(nullptr, nullptr);

	FComposableCameraPose PoseA;
	PoseA.Position = FVector(50.f, 0.f, 0.f);
	Node->TickNode(0.016f, PoseA, PoseA);

	FComposableCameraPose PoseB;
	PoseB.Position = FVector(250.f, 100.f, -50.f);
	Node->TickNode(0.016f, PoseB, PoseB);

	UTEST_TRUE("Interior motion inside volume is passed through without interpolator lag",
		PoseB.Position.Equals(FVector(250.f, 100.f, -50.f), 0.01));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase0InertializedAndSplineTransitionMathTest,
	"System.Engine.ComposableCameraSystem.Phase0.InertializedAndSplineTransitionMath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase0InertializedAutoTimeAndSplineArcTest_Impl(FAutomationTestBase& Test)
{
	UComposableCameraInertializedTransition* Inertial = NewObject<UComposableCameraInertializedTransition>();
	Inertial->bAutoTransitionTime = true;
	Inertial->MaxAcceleration = 200.f;

	FComposableCameraTransitionInitParams Init;
	Init.PreviousSourcePose.Position = FVector(108.f, 0.f, 0.f);
	Init.CurrentSourcePose.Position = FVector(100.f, 0.f, 0.f); // Velocity = -500 cm/s toward origin
	Init.DeltaTime = 0.016f;
	Inertial->TransitionEnabled(Init);

	FComposableCameraPose TargetPose;
	TargetPose.Position = FVector::ZeroVector;
	Inertial->OnBeginPlay_Implementation(0.016f, Init.CurrentSourcePose, TargetPose);

	Test.TestTrue(TEXT("Negative velocity discriminant uses Velocity^2 and computes > 1s stopping time"),
		Inertial->GetTransitionTime() > 2.0f && FMath::IsFinite(Inertial->GetTransitionTime()));

	UComposableCameraSplineTransition* SplineTrans = NewObject<UComposableCameraSplineTransition>();
	SplineTrans->SplineType = EComposableCameraSplineTransitionType::Arc;
	SplineTrans->ArcAngle = 180.f;
	SplineTrans->SetTransitionTime(0.f);
	SplineTrans->ResetTransitionState();
	(void)SplineTrans->Evaluate(0.016f, Init.CurrentSourcePose, TargetPose);
	Test.TestEqual(TEXT("OnBeginPlay does not mutate authored ArcAngle UPROPERTY"), SplineTrans->ArcAngle, 180.f);

	const FComposableCameraPose EvalPose = SplineTrans->OnEvaluate_Implementation(0.016f, Init.CurrentSourcePose, TargetPose);
	Test.TestFalse(TEXT("Zero TransitionTime does not produce NaN in SplineTransition"), EvalPose.Position.ContainsNaN());
	return true;
}

bool FPhase0InertializedAndSplineTransitionMathTest::RunTest(const FString& Parameters)
{
	return FPhase0InertializedAutoTimeAndSplineArcTest_Impl(*this);
}

// ============================================================================
// Phase 1: Slim FComposableCameraPose COW PostProcess + Direct Vtable & PreTick Gate
// ============================================================================

static_assert(sizeof(FComposableCameraPose) <= 160, "FComposableCameraPose must stay compact without inline FPostProcessSettings");

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase1PoseCowPostProcessAndBlendTest,
	"System.Engine.ComposableCameraSystem.Phase1.PoseCowPostProcessAndBlend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase1PoseCowPostProcessAndBlendTest::RunTest(const FString& Parameters)
{
	FComposableCameraPose PlainA;
	FComposableCameraPose PlainB;
	PlainB.Position = FVector(200.f, 0.f, 0.f);

	UTEST_FALSE("Default pose carries no PostProcessPayload", PlainA.HasPostProcessSettings());
	PlainA.BlendBy(PlainB, 0.5f);
	UTEST_FALSE("Blending two non-PP poses stays payload-free", PlainA.HasPostProcessSettings());

	FComposableCameraPose PoseA;
	FPostProcessSettings& MutableA = PoseA.EnsureMutablePostProcessSettings();
	MutableA.bOverride_BloomIntensity = true;
	MutableA.BloomIntensity = 3.0f;

	FComposableCameraPose PoseB = PoseA;
	UTEST_TRUE("Copied pose shares COW payload pointer before mutation",
		PoseA.GetPostProcessSettings() == PoseB.GetPostProcessSettings());

	PoseB.EnsureMutablePostProcessSettings().BloomIntensity = 8.0f;
	UTEST_TRUE("Mutating copied pose splits COW payload",
		PoseA.GetPostProcessSettings() != PoseB.GetPostProcessSettings());
	UTEST_NEARLY_EQUAL("Original pose retains BloomIntensity=3.0",
		PoseA.GetPostProcessSettings()->BloomIntensity, 3.0f, 1e-3f);
	UTEST_NEARLY_EQUAL("Mutated copy holds BloomIntensity=8.0",
		PoseB.GetPostProcessSettings()->BloomIntensity, 8.0f, 1e-3f);

	FComposableCameraPose FromNoPP;
	FComposableCameraPose ToWithDoF;
	FPostProcessSettings& TargetPP = ToWithDoF.EnsureMutablePostProcessSettings();
	TargetPP.bOverride_DepthOfFieldFocalDistance = true;
	TargetPP.DepthOfFieldFocalDistance = 600.f;
	TargetPP.bOverride_MobileHQGaussian = true;
	TargetPP.bMobileHQGaussian = true;

	FromNoPP.BlendBy(ToWithDoF, 0.25f);
	UTEST_TRUE("One-sided blend into PP target acquires payload", FromNoPP.HasPostProcessSettings());
	UTEST_TRUE("DepthOfFieldFocalDistance override flag preserved across one-sided blend",
		FromNoPP.GetPostProcessSettings()->bOverride_DepthOfFieldFocalDistance != 0);
	UTEST_TRUE("MobileHQGaussian snaps on at positive weight",
		FromNoPP.GetPostProcessSettings()->bOverride_MobileHQGaussian != 0
		&& FromNoPP.GetPostProcessSettings()->bMobileHQGaussian != 0);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase1PreTickCapabilityGateAndPatchCowTest,
	"System.Engine.ComposableCameraSystem.Phase1.PreTickCapabilityGateAndPatchCow",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase1PreTickCapabilityGateAndPatchCowTest::RunTest(const FString& Parameters)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* Camera = NewObject<UComposableCameraInstance>(World);
	UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Camera);
	OffsetNode->CameraOffset = FVector(50.f, 0.f, 0.f);
	UComposableCameraPostProcessNode* PPNode = NewObject<UComposableCameraPostProcessNode>(Camera);
	PPNode->PostProcessSettings.bOverride_BloomIntensity = true;
	PPNode->PostProcessSettings.BloomIntensity = 4.5f;

	Camera->GetCameraNodes().Add(OffsetNode);
	Camera->GetCameraNodes().Add(PPNode);
	Camera->InitializeNodes();

	const bool bNoUnneededPreTick = Camera->GetEvaluator().PreTickNodes.IsEmpty();
	const bool bNoUnneededPostTick = Camera->GetEvaluator().PostTickNodes.IsEmpty();

	GFrameCounter++;
	FComposableCameraPose Frame1Pose = Camera->TickCamera(0.016f);
	const bool bFrame1HasBloom = Frame1Pose.HasPostProcessSettings()
		&& Frame1Pose.GetPostProcessSettings()->bOverride_BloomIntensity != 0;

	// Disabling bOverride_BloomIntensity on Frame 2 must not leave stale Frame 1 override stuck on CameraPose.
	PPNode->PostProcessSettings.bOverride_BloomIntensity = false;
	GFrameCounter++;
	FComposableCameraPose Frame2Pose = Camera->TickCamera(0.016f);
	const bool bFrame2ClearedBloom = Frame2Pose.HasPostProcessSettings()
		&& Frame2Pose.GetPostProcessSettings()->bOverride_BloomIntensity == 0;

	// Patch evaluator without PostProcessNode preserves upstream PostProcessPayload pointer without cloning.
	UComposableCameraInstance* PatchCamera = NewObject<UComposableCameraInstance>(World);
	UComposableCameraCameraOffsetNode* PatchOffset = NewObject<UComposableCameraCameraOffsetNode>(PatchCamera);
	PatchOffset->CameraOffset = FVector(0.f, 25.f, 0.f);
	PatchCamera->GetCameraNodes().Add(PatchOffset);
	PatchCamera->InitializeNodes();

	GFrameCounter++;
	FComposableCameraPose PatchOut = PatchCamera->TickWithInputPose(0.016f, Frame1Pose);
	const bool bSharedUpstreamPayload = (PatchOut.GetPostProcessSettings() == Frame1Pose.GetPostProcessSettings());

	// CollisionPushNode opts into WantsPreTick -> registers in PreTickNodes only.
	UComposableCameraCollisionPushNode* CollisionNode = NewObject<UComposableCameraCollisionPushNode>(Camera);
	Camera->GetCameraNodes().Add(CollisionNode);
	Camera->InitializeNodes();
	const bool bCollisionBoundPreTick = Camera->GetEvaluator().PreTickNodes.Contains(CollisionNode)
		&& Camera->GetEvaluator().PostTickNodes.IsEmpty();


	UTEST_TRUE("Standard nodes do not bind OnPreTick", bNoUnneededPreTick);
	UTEST_TRUE("Standard nodes do not bind OnPostTick", bNoUnneededPostTick);
	UTEST_TRUE("Frame 1 applies BloomIntensity override", bFrame1HasBloom);
	UTEST_TRUE("Frame 2 clears disabled PostProcess override", bFrame2ClearedBloom);
	UTEST_TRUE("Patch without PP shares upstream COW payload", bSharedUpstreamPayload);
	UTEST_TRUE("CollisionPushNode binds OnPreTick and leaves OnPostTick unbound", bCollisionBoundPreTick);

	return true;
}

// ============================================================================
// Phase 2: FComposableCameraCompiledLayout SeedStorage + Zero-Lookup Pin & Inline Math
// ============================================================================

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FPhase2CompiledLayoutSeedAndFastPathTest,
	"System.Engine.ComposableCameraSystem.Phase2.CompiledLayoutSeedAndFastPath",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FPhase2CompiledLayoutSeedAndFastPathTest::RunTest(const FString& Parameters)
{
	UComposableCameraTypeAsset* Asset = NewObject<UComposableCameraTypeAsset>();

	UComposableCameraScalarMathNode* MathAdd = NewObject<UComposableCameraScalarMathNode>(Asset);
	MathAdd->Operation = EComposableCameraScalarOperation::Add;
	UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Asset);
	UComposableCameraCameraOffsetNode* OrphanNode = NewObject<UComposableCameraCameraOffsetNode>(Asset);

	Asset->NodeTemplates = { MathAdd, FovNode, OrphanNode };
	Asset->NodePinOverrides.SetNum(3);

	FComposableCameraInternalVariable BaseVar;
	BaseVar.VariableGuid = FGuid::NewGuid();
	BaseVar.VariableName = TEXT("BaseFOV");
	BaseVar.VariableType = EComposableCameraPinType::Float;
	BaseVar.InitialValueString = TEXT("72.0");
	Asset->InternalVariables.Add(BaseVar);

	FComposableCameraInternalVariable ComputedVar;
	ComputedVar.VariableGuid = FGuid::NewGuid();
	ComputedVar.VariableName = TEXT("ComputedFOV");
	ComputedVar.VariableType = EComposableCameraPinType::Float;
	ComputedVar.InitialValueString = TEXT("0.0");
	Asset->InternalVariables.Add(ComputedVar);

	FComposableCameraInternalVariable BonusVar;
	BonusVar.VariableGuid = FGuid::NewGuid();
	BonusVar.VariableName = TEXT("BonusFOV");
	BonusVar.VariableType = EComposableCameraPinType::Float;
	BonusVar.InitialValueString = TEXT("15.0");
	Asset->ExposedVariables.Add(BonusVar);

	// Wire Get(BaseFOV) -> MathAdd.A and Get(BonusFOV) -> MathAdd.B via editor VariableNodes.
	{
		FComposableCameraVariableNodeRecord GetBase;
		GetBase.VariableGuid = BaseVar.VariableGuid;
		GetBase.VariableName = BaseVar.VariableName;
		GetBase.bIsSetter = false;
		FComposableCameraVariablePinConnection ConnA;
		ConnA.CameraNodeIndex = 0;
		ConnA.CameraPinName = TEXT("A");
		GetBase.Connections.Add(ConnA);
		Asset->VariableNodes.Add(GetBase);

		FComposableCameraVariableNodeRecord GetBonus;
		GetBonus.VariableGuid = BonusVar.VariableGuid;
		GetBonus.VariableName = BonusVar.VariableName;
		GetBonus.bIsSetter = false;
		FComposableCameraVariablePinConnection ConnB;
		ConnB.CameraNodeIndex = 0;
		ConnB.CameraPinName = TEXT("B");
		GetBonus.Connections.Add(ConnB);
		Asset->VariableNodes.Add(GetBonus);
	}

	// Wire MathAdd.Result -> FovNode.FieldOfView.
	{
		FComposableCameraPinConnection Wire;
		Wire.SourceNodeIndex = 0;
		Wire.SourcePinName = TEXT("Result");
		Wire.TargetNodeIndex = 1;
		Wire.TargetPinName = TEXT("FieldOfView");
		Asset->PinConnections.Add(Wire);
	}

	// Exec chain: MathAdd -> SetVariable(ComputedFOV = MathAdd.Result) -> FovNode (OrphanNode index 2 excluded).
	{
		FComposableCameraExecEntry Step0;
		Step0.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step0.CameraNodeIndex = 0;
		Asset->FullExecChain.Add(Step0);

		FComposableCameraExecEntry Step1;
		Step1.EntryType = EComposableCameraExecEntryType::SetVariable;
		Step1.CameraNodeIndex = 0;
		Step1.SourcePinName = TEXT("Result");
		Step1.VariableName = TEXT("ComputedFOV");
		Step1.VariableSlotSize = sizeof(float);
		Asset->FullExecChain.Add(Step1);

		FComposableCameraExecEntry Step2;
		Step2.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step2.CameraNodeIndex = 1;
		Asset->FullExecChain.Add(Step2);
	}

	Asset->Build(false);
	TSharedRef<const FComposableCameraCompiledLayout> Compiled = Asset->GetCompiledLayout();

	UTEST_EQUAL("VariableNodes lowered into 2 cooked CompiledVariableReads", Asset->CompiledVariableReads.Num(), 2);
	UTEST_EQUAL("Compiled exec chain has 3 steps", Compiled->CameraExecSteps.Num(), 3);
	UTEST_TRUE("Step 0 lowered to inline MathScalar",
		Compiled->CameraExecSteps[0].Kind == EComposableCameraCompiledStepKind::MathScalar);
	UTEST_TRUE("Step 1 lowered to pre-resolved CopyPodSlot",
		Compiled->CameraExecSteps[1].Kind == EComposableCameraCompiledStepKind::CopyPodSlot);
	UTEST_EQUAL("FovNode emits exactly 1 PinCopyOp (unwired pins emit zero ops)",
		Compiled->GetPinCopyOpsForNode(1).Num(), 1);

	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
	WorldContext.SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraInstance* CameraDefault = NewObject<UComposableCameraInstance>(World);
	UE::ComposableCameras::ConstructCameraFromTypeAsset(CameraDefault, Asset, FComposableCameraParameterBlock());

	const FComposableCameraEvaluator& DefaultEval = CameraDefault->GetEvaluator();
	const bool bOrphanSkipped = (DefaultEval.GetNumCameraNodeSlots() == 3
		&& DefaultEval.GetCameraNodeEvaluator(2) == nullptr
		&& CameraDefault->GetCameraNodes()[2] == nullptr);

	GFrameCounter++;
	const FComposableCameraPose PoseDefault = CameraDefault->TickCamera(0.016f);
	const double EvalFovDefault = PoseDefault.GetEffectiveFieldOfView();
	const float StoredVarDefault = CameraDefault->GetEvaluator().OwnedRuntimeDataBlock->ReadInternalVariable<float>(TEXT("ComputedFOV"));

	FComposableCameraParameterBlock OverrideParams;
	OverrideParams.SetFloat(TEXT("BonusFOV"), 28.0f);
	UComposableCameraInstance* CameraOverride = NewObject<UComposableCameraInstance>(World);
	UE::ComposableCameras::ConstructCameraFromTypeAsset(CameraOverride, Asset, OverrideParams);

	GFrameCounter++;
	const FComposableCameraPose PoseOverride = CameraOverride->TickCamera(0.016f);
	const double EvalFovOverride = PoseOverride.GetEffectiveFieldOfView();

	// Simulate cooked build: drop editor VariableNodes while keeping cooked CompiledVariableReads.
	Asset->VariableNodes.Empty();
	const FComposableCameraRuntimeDataBlock CookedBlock = Asset->BuildRuntimeDataLayout();
	const bool bCookedVarReadsIntact = CookedBlock.InputPinSourceOffsets.Contains(FComposableCameraPinKey{ 0, TEXT("A") })
		&& CookedBlock.InputPinSourceOffsets.Contains(FComposableCameraPinKey{ 0, TEXT("B") });


	UTEST_TRUE("Orphan node outside FullExecChain skipped during duplication", bOrphanSkipped);
	UTEST_NEARLY_EQUAL("SeedStorage + Inline Math evaluates 72 + 15 = 87 deg FOV", EvalFovDefault, 87.0, 1e-3);
	UTEST_NEARLY_EQUAL("Pre-resolved SetVariable CopyPodSlot writes 87.0f", StoredVarDefault, 87.0f, 1e-3f);
	UTEST_NEARLY_EQUAL("Caller override on SeedStorage evaluates 72 + 28 = 100 deg FOV", EvalFovOverride, 100.0, 1e-3);
	UTEST_TRUE("Cooked CompiledVariableReads resolves variable getters when VariableNodes is stripped", bCookedVarReadsIntact);

	return true;
}

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

// ============================================================================
// CylindricalTransition: Opposite-ray FirstPoint & Negative-T BackupT1/BackupT2
// ============================================================================

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCylindricalTransitionClosestPointsRayBugTest,
	"System.Engine.ComposableCameraSystem.Transitions.CylindricalClosestPointsOnRays",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCylindricalTransitionClosestPointsRayBugTest::RunTest(const FString& Parameters)
{
	// 1. Opposite diverging rays (Dot == -1, W2 <= 0): FirstPoint must be O1, not ZeroVector.
	FComposableCameraRayDefinition DivergingA(FVector(100.f, 0.f, 0.f), FVector(-1.f, 0.f, 0.f), 0.f);
	FComposableCameraRayDefinition DivergingB(FVector(200.f, 0.f, 0.f), FVector(1.f, 0.f, 0.f), 0.f);
	const FComposableCameraNearestPointsOnRaysResult DivergingRes = DivergingA.FindNearestPointsByOtherRay(DivergingB);
	UTEST_TRUE("Opposite diverging rays preserve FirstPoint == O1",
		DivergingRes.FirstPoint.Equals(FVector(100.f, 0.f, 0.f), 1e-3f)
		&& DivergingRes.SecondPoint.Equals(FVector(200.f, 0.f, 0.f), 1e-3f));

	// 2. Opposite overlapping rays (Dot == -1, W2 > 0): midpoint on both rays.
	FComposableCameraRayDefinition OverlapA(FVector(200.f, 0.f, 0.f), FVector(-1.f, 0.f, 0.f), 0.f);
	FComposableCameraRayDefinition OverlapB(FVector(100.f, 0.f, 0.f), FVector(1.f, 0.f, 0.f), 0.f);
	const FComposableCameraNearestPointsOnRaysResult OverlapRes = OverlapA.FindNearestPointsByOtherRay(OverlapB);
	UTEST_TRUE("Opposite overlapping rays compute midpoint for FirstPoint and SecondPoint",
		OverlapRes.FirstPoint.Equals(FVector(150.f, 0.f, 0.f), 1e-3f)
		&& OverlapRes.SecondPoint.Equals(FVector(150.f, 0.f, 0.f), 1e-3f));

	// 3. Skew/coplanar rays with unconstrained T1 < 0 && T2 < 0 where Case 3 (projected O1 vs O2) is strictly closer than O1 vs O2.
	FComposableCameraRayDefinition NegTA(FVector::ZeroVector, FVector(1.f, 0.f, 0.f), 0.f);
	FComposableCameraRayDefinition NegTB(FVector(10.f, 100.f, 0.f), FVector(0.8f, 0.6f, 0.f), 0.f);
	const FComposableCameraNearestPointsOnRaysResult NegTRes = NegTA.FindNearestPointsByOtherRay(NegTB);
	UTEST_TRUE("Negative T1/T2 fallback evaluates BackupT1 candidate instead of stale T1",
		NegTRes.FirstPoint.Equals(FVector(10.f, 0.f, 0.f), 1e-3f)
		&& NegTRes.SecondPoint.Equals(FVector(10.f, 100.f, 0.f), 1e-3f));

	return true;
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_DEV_AUTOMATION_TESTS
