// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraPathGuidedTransition.h"
#include "Transitions/ComposableCameraInertializedTransition.h"
#include "CameraRig_Rail.h"
#include "ComposableCameraSystemModule.h"
#include "Components/SplineComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Kismet/KismetMathLibrary.h"
#include "Nodes/ComposableCameraSplineNode.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowPathGuidedTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.PathGuided"),
		0,
		TEXT("Show PathGuidedTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in coral accent.\n")
		TEXT("  - The rail spline the camera travels along, sampled as a\n")
		TEXT("    32-segment polyline. For Type=Inertialized this is the\n")
		TEXT("    authored RailActor's spline; for Type=Auto it is the\n")
		TEXT("    internally-generated spline that blends into / out of the\n")
		TEXT("    rail at the source/target positions.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

bool UComposableCameraPathGuidedTransition::ResolveAndValidateRail()
{
	// Sync-load the soft pointer; the user authored this slot so we want the
	// actor available now, not "eventually". Null/unloaded soft pointer is a
	// data error (transition wired with no rail). Log and bail so OnEvaluate's
	// nullcheck hard-cuts to the target pose.
	if (RailActor.IsNull())
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PathGuidedTransition: RailActor is unset. Transition will hard-cut to target."));
		return false;
	}

	Rail = RailActor.LoadSynchronous();
	if (!Rail)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PathGuidedTransition: RailActor '%s' failed to load. Transition will hard-cut to target."),
			*RailActor.ToString());
		return false;
	}

	const USplineComponent* RailSpline = Rail->GetRailSplineComponent();
	if (!RailSpline)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PathGuidedTransition: Rail '%s' has no spline component. Transition will hard-cut to target."),
			*Rail->GetName());
		Rail = nullptr;
		return false;
	}

	// One spline point is the absolute minimum for BuildInternalSpline's
	// `Points[0]` access and for SplineNode's distance sampling. Two would be
	// a degenerate straight line; one falls back to whatever the source/target
	// tangents synthesize. Either is recoverable; zero is not.
	if (RailSpline->GetNumberOfSplinePoints() < 1)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PathGuidedTransition: Rail '%s' spline has no points. Transition will hard-cut to target."),
			*Rail->GetName());
		Rail = nullptr;
		return false;
	}

	return true;
}

void UComposableCameraPathGuidedTransition::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraPathGuidedTransition* This = CastChecked<UComposableCameraPathGuidedTransition>(InThis);
	if (This->IntermediateEvaluator.IsValid())
	{
		This->IntermediateEvaluator->AddReferencedObjects(Collector);
	}
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraPathGuidedTransition::ResetEvaluatorState()
{
	TSharedPtr<FComposableCameraEvaluator> ReleasedEvaluator = MoveTemp(IntermediateEvaluator);
	if (ReleasedEvaluator.IsValid() && !IsGarbageCollecting())
	{
		ReleasedEvaluator->StopEvaluation();
		ReleasedEvaluator->TeardownNodes();
	}
	bHasInternalSpline = false;
	bExitTransitionArmed = false;
	InternalSplineCurves = FSplineCurves{};
}

void UComposableCameraPathGuidedTransition::OnTransitionRetired()
{
	ResetEvaluatorState();
	Super::OnTransitionRetired();
}

void UComposableCameraPathGuidedTransition::BeginDestroy()
{
	IntermediateEvaluator.Reset();
	bHasInternalSpline = false;
	Super::BeginDestroy();
}

void UComposableCameraPathGuidedTransition::OnBeginPlay_Implementation(float DeltaTime,
                                                                       const FComposableCameraPose& CurrentSourcePose,
                                                                       const FComposableCameraPose& CurrentTargetPose)
{
	if (DrivingTransition)
	{
		float EffectiveTransitionTime = TransitionTime;
		if (EffectiveTransitionTime <= 0.f && DrivingTransition->GetTransitionTime() > 0.f)
		{
			EffectiveTransitionTime = DrivingTransition->GetTransitionTime();
			SetTransitionTime(EffectiveTransitionTime);
			RemainingTime = EffectiveTransitionTime;
		}
		DrivingTransition->TransitionEnabled(InitParams);
		DrivingTransition->SetTransitionTime(EffectiveTransitionTime);
		DrivingTransition->ResetTransitionState();
	}

	// Hard precondition for both branches: a usable rail spline. Spawning
	// actors before this check (the previous behavior) leaks them on bad data
	//. Every failed validation earlier left a half-initialized IntermediateCamera
	// or DebugSplineActor in the level. Resolving up-front keeps the failure
	// path actor-free; OnEvaluate's `if (!Rail) return CurrentTargetPose;`
	// then provides the visible behavior (hard-cut).
	if (!ResolveAndValidateRail())
	{
		return;
	}

	TWeakObjectPtr<UComposableCameraPathGuidedTransition> WeakSelf(this);
	OnTransitionFinishesDelegate.AddLambda([WeakSelf]()
	{
		if (UComposableCameraPathGuidedTransition* Self = WeakSelf.Get())
		{
			Self->ResetEvaluatorState();
		}
	});

	switch (Type)
	{
	case EComposableCameraPathGuidedTransitionType::Inertialized:
		{
			UComposableCameraSplineNode* SplineNode = NewObject<UComposableCameraSplineNode>(this, UComposableCameraSplineNode::StaticClass());
			if (!SplineNode)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("PathGuidedTransition (Inertialized): NewObject<UComposableCameraSplineNode> returned null. Falling back to hard cut."));
				ResetEvaluatorState();
				break;
			}
			SplineNode->SplineType = EComposableCameraSplineNodeSplineType::BuiltInSpline;
			SplineNode->Rail = Rail;
			SplineNode->MoveMethod = EComposableCameraSplineNodeMoveMethod::Automatic;
			SplineNode->AutomaticMoveCurve = SplineMoveCurve;
			SplineNode->Duration = TransitionTime;

			IntermediateEvaluator = MakeShared<FComposableCameraEvaluator>();
			IntermediateEvaluator->bIsTransient = false;
			IntermediateEvaluator->LifeTime = -1.f;
			IntermediateEvaluator->RemainingLifeTime = -1.f;
			IntermediateEvaluator->CameraNodes.Add(SplineNode);
			IntermediateEvaluator->Initialize(GetOwningPlayerCameraManager(), /*InContextOwner=*/this);

			// Enter transition.
			EnterTransition = NewObject<UComposableCameraInertializedTransition>(this, UComposableCameraInertializedTransition::StaticClass());
			if (!EnterTransition)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("PathGuidedTransition (Inertialized): NewObject<UComposableCameraInertializedTransition> returned null. Falling back to hard cut."));
				ResetEvaluatorState();
				break;
			}
			const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
			FComposableCameraTransitionInitParams EnterInitParams = InitParams;
			EnterTransition->TransitionEnabled(EnterInitParams);
			EnterTransition->SetTransitionTime(GuideStart * TransitionTime);
			EnterTransition->ResetTransitionState();

			// Pre-allocate ExitTransition outside OnEvaluate hot path; arm parameters when crossing GuideRange.Y.
			ExitTransition = NewObject<UComposableCameraInertializedTransition>(this, UComposableCameraInertializedTransition::StaticClass());
			bExitTransitionArmed = false;

			break;
		}
	case EComposableCameraPathGuidedTransitionType::Auto:
		{
			if (!BuildInternalSpline(CurrentTargetPose))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("PathGuidedTransition (Auto): BuildInternalSpline failed. Falling back to hard cut."));
				ResetEvaluatorState();
				break;
			}
			break;
		}
	}
}

FComposableCameraPose UComposableCameraPathGuidedTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	if (!DrivingTransition)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("DrivingTransition is not valid in ComposableCameraPathGuidedTransition."));
		return CurrentTargetPose;
	}
	if (!Rail)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineActor is not valid in ComposableCameraPathGuidedTransition."));
		return CurrentTargetPose;
	}

	const float TotalTransitionTime = GetTransitionTime();
	const float DurationPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
		? ((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime)
		: 1.f;

	// Base pose.
	FComposableCameraPose BasePose = DrivingTransition->Evaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose);
	FComposableCameraPose ResultPose = BasePose;
	Percentage = DrivingTransition->GetPercentage();

	switch (Type)
	{
	case EComposableCameraPathGuidedTransitionType::Inertialized:
		{
			if (!IntermediateEvaluator.IsValid())
			{
				return CurrentTargetPose;
			}
			const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
			const float GuideEnd = FMath::Clamp(static_cast<float>(FMath::Max(GuideRange.X, GuideRange.Y)), GuideStart, 1.f);
			FComposableCameraPose SplinePose = IntermediateEvaluator->TickEvaluator(DeltaTime);
			if (DurationPct < GuideStart)
			{
				FComposableCameraPose EnterPose = EnterTransition
					? EnterTransition->Evaluate(DeltaTime, CurrentSourcePose, SplinePose)
					: SplinePose;
				ResultPose.Position = EnterPose.Position;
			}
			else if (DurationPct <= GuideEnd)
			{
				ResultPose.Position = SplinePose.Position;
			}
			else
			{
				if (!ExitTransition)
				{
					ResultPose.Position = FMath::Lerp(
						SplinePose.Position,
						CurrentTargetPose.Position,
						(1.f - GuideEnd > UE_KINDA_SMALL_NUMBER) ? FMath::Clamp((DurationPct - GuideEnd) / (1.f - GuideEnd), 0.f, 1.f) : 1.f);
					break;
				}
				if (!bExitTransitionArmed)
				{
					FComposableCameraTransitionInitParams ExitInitParams;
					ExitInitParams.CurrentSourcePose = IntermediateEvaluator->CameraPose;
					ExitInitParams.PreviousSourcePose = IntermediateEvaluator->LastFrameCameraPose;
					ExitInitParams.DeltaTime = DeltaTime;
					ExitTransition->TransitionEnabled(ExitInitParams);
					ExitTransition->SetTransitionTime(GetTransitionTime() * FMath::Max(0.f, 1.f - GuideEnd));
					ExitTransition->ResetTransitionState();
					bExitTransitionArmed = true;
				}

				FComposableCameraPose ExitPose = ExitTransition->Evaluate(DeltaTime, SplinePose, CurrentTargetPose);
				ResultPose.Position = ExitPose.Position;
			}
			break;
		}
	case EComposableCameraPathGuidedTransitionType::Auto:
		{
			if (!bHasInternalSpline)
			{
				UE_LOG(LogComposableCameraSystem, Warning, TEXT("InternalSplineCurves is not valid in ComposableCameraPathGuidedTransition."));
				return CurrentTargetPose;
			}

			const float SplineLen = InternalSplineCurves.GetSplineLength();
			const float InputKey = InternalSplineCurves.ReparamTable.Eval(Percentage * SplineLen, 0.f);
			const FVector LocalPos = InternalSplineCurves.Position.Eval(InputKey, FVector::ZeroVector);
			ResultPose.Position = InternalSplineTransform.TransformPosition(LocalPos);
			break;
		}
	}

	// Transition-level debug draws were previously gated on the legacy
	// `PCM->bDrawDebugInformation` flag. That flag is removed as part of the
	// unified `CCS.Debug.Viewport` framework; transition-specific gizmos can
	// be re-added via a future `DrawTransitionDebug(FComposableCameraDebugDrawSink&)` virtual on
	// UComposableCameraTransitionBase, mirroring the per-node pattern on
	// UComposableCameraCameraNodeBase.

	return ResultPose;
}

bool UComposableCameraPathGuidedTransition::BuildInternalSpline(const FComposableCameraPose& CurrentTargetPose)
{
	const USplineComponent* SourceSpline = Rail ? Rail->GetRailSplineComponent() : nullptr;
	if (!SourceSpline || SourceSpline->GetNumberOfSplinePoints() < 1)
	{
		return false;
	}

	InternalSplineTransform = SourceSpline->GetComponentTransform();
	TArray<FSplinePoint, TInlineAllocator<12>> Points;
	const int32 SourceCount = SourceSpline->GetNumberOfSplinePoints();
	Points.Reserve(SourceCount + 2);

	for (int32 i = 0; i < SourceCount; ++i)
	{
		Points.Add(SourceSpline->GetSplinePointAt(i, ESplineCoordinateSpace::Local));
	}

	// Prepend source camera pose point and append target camera pose point in local spline space.
	FVector P0 = Points[0].Position;
	FVector D0 = Points[0].LeaveTangent.GetSafeNormal();
	FVector P1 = UKismetMathLibrary::InverseTransformLocation(InternalSplineTransform, InitParams.CurrentSourcePose.Position);
	FVector D1 = (P0 - P1).GetSafeNormal();
	float L = (P0 - P1).Size();
	float C = L * FMath::Sqrt(FMath::Max(0.f, (1.f + D1.Dot(-D0)) / 2.f)) / 3.f;

	FSplinePoint FirstPoint;
	FirstPoint.Position = P1;
	FirstPoint.LeaveTangent = C * D1;
	FirstPoint.ArriveTangent = FirstPoint.LeaveTangent;
	FirstPoint.Type = ESplinePointType::CurveCustomTangent;
	Points.Insert(FirstPoint, 0);

	const int32 NumWithStart = Points.Num();
	P0 = Points[NumWithStart - 1].Position;
	D0 = Points[NumWithStart - 1].ArriveTangent.GetSafeNormal();
	P1 = UKismetMathLibrary::InverseTransformLocation(InternalSplineTransform, CurrentTargetPose.Position);
	D1 = (P1 - P0).GetSafeNormal();
	L = (P1 - P0).Size();
	C = L * FMath::Sqrt(FMath::Max(0.f, (1.f + D1.Dot(D0)) / 2.f)) / 3.f;

	FSplinePoint LastPoint;
	LastPoint.Position = P1;
	LastPoint.ArriveTangent = C * D1;
	LastPoint.LeaveTangent = LastPoint.ArriveTangent;
	LastPoint.Type = ESplinePointType::CurveCustomTangent;
	Points.Add(LastPoint);

	InternalSplineCurves = FSplineCurves{};
	const int32 TotalPoints = Points.Num();
	InternalSplineCurves.Position.Points.Reserve(TotalPoints);
	InternalSplineCurves.Rotation.Points.Reserve(TotalPoints);
	InternalSplineCurves.Scale.Points.Reserve(TotalPoints);

	for (int32 i = 0; i < TotalPoints; ++i)
	{
		const FSplinePoint& Pt = Points[i];
		const float Key = static_cast<float>(i);
		InternalSplineCurves.Position.Points.Emplace(
			Key,
			Pt.Position,
			Pt.ArriveTangent,
			Pt.LeaveTangent,
			ConvertSplinePointTypeToInterpCurveMode(Pt.Type));
		InternalSplineCurves.Rotation.Points.Emplace(
			Key,
			Pt.Rotation.Quaternion(),
			FQuat::Identity,
			FQuat::Identity,
			CIM_CurveAuto);
		InternalSplineCurves.Scale.Points.Emplace(
			Key,
			Pt.Scale,
			FVector::ZeroVector,
			FVector::ZeroVector,
			CIM_CurveAuto);
	}

	InternalSplineCurves.UpdateSpline(/*bClosedLoop=*/false);
	bHasInternalSpline = true;
	return true;
}

float UComposableCameraPathGuidedTransition::GetBlendWeightAt(float NormalizedTime) const
{
	// Timing curve delegates to the inner driving transition since
	// PathGuided only substitutes the spatial path. No driving transition
	// set (authoring incomplete) ->fall back to linear so the panel still
	// renders something rather than a flat zero.
	if (DrivingTransition)
	{
		return DrivingTransition->GetBlendWeightAt(NormalizedTime);
	}
	return FMath::Clamp(NormalizedTime, 0.f, 1.f);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPathGuidedTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowPathGuidedTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	// Coral accent. Warm but clearly distinct from Ease orange and
	// DynamicDeocclusion red.
	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionPathGuided();

	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	constexpr int32 NumSamples = 32;
	if (Type == EComposableCameraPathGuidedTransitionType::Auto)
	{
		if (!bHasInternalSpline)
		{
			return;
		}
		const float SplineLength = InternalSplineCurves.GetSplineLength();
		if (SplineLength <= 0.f)
		{
			return;
		}
		auto EvalAutoWorldPos = [this](float Distance) -> FVector
		{
			const float Key = InternalSplineCurves.ReparamTable.Eval(Distance, 0.f);
			return InternalSplineTransform.TransformPosition(InternalSplineCurves.Position.Eval(Key, FVector::ZeroVector));
		};
		FVector PrevPoint = EvalAutoWorldPos(0.f);
		for (int32 i = 1; i <= NumSamples; ++i)
		{
			const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
			const FVector NextPoint = EvalAutoWorldPos(D);
			Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
				/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
			PrevPoint = NextPoint;
		}
		return;
	}

	const USplineComponent* SplineToDraw = Rail ? Rail->GetRailSplineComponent() : nullptr;
	if (!SplineToDraw)
	{
		return;
	}

	const float SplineLength = SplineToDraw->GetSplineLength();
	if (SplineLength <= 0.f)
	{
		return;
	}

	FVector PrevPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World);
	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
		const FVector NextPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(D, ESplineCoordinateSpace::World);
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif
