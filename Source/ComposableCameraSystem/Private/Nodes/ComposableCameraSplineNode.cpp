// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraSplineNode.h"

#include "CameraRig_Rail.h"
#include "ComposableCameraSystemModule.h"
#include "Components/SplineComponent.h"
#include "Curves/CurveFloat.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowSplineGizmo(
		TEXT("CCS.Debug.Viewport.Spline"),
		0,
		TEXT("Show SplineNode gizmo (violet polyline sampled 64 times along the spline + sphere at current camera position).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Works in both possessed play and F8 eject."),
		ECVF_Default);
}
#endif

void UComposableCameraSplineNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	MoveInterpolator_T = MoveInterpolator ? MoveInterpolator->BuildDoubleInterpolator() : nullptr;
	CurrentNormalizedPosition = Rail ? Rail->CurrentPositionOnRail : 0.f;
	ElapsedTimeForAutomaticMethod = 0.f;
	bHasInitializedPosition = false;
	bFirstLapIfLoop = true;
	bLoggedMissingError = false;
}

void UComposableCameraSplineNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (SplineType != EComposableCameraSplineNodeSplineType::BuiltInSpline)
	{
		if (!bLoggedMissingError)
		{
			bLoggedMissingError = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("SplineNode: SplineType=%d is not implemented yet; preserving upstream camera pose."),
				static_cast<int32>(SplineType));
		}
		return;
	}

	if (!Rail)
	{
		if (!bLoggedMissingError)
		{
			bLoggedMissingError = true;
			UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineNode: BuiltInSpline is used but Rail is nullptr; preserving upstream camera pose."));
		}
		return;
	}

	FVector OutPosition = OutCameraPose.Position;
	FRotator OutRotation = OutCameraPose.Rotation;
	if (!UpdateCameraPoseByBuiltInSpline(OutPosition, OutRotation, CurrentCameraPose, DeltaTime))
	{
		return;
	}

	OutCameraPose.Position = OutPosition;
	if (bLockOrientationOnSpline)
	{
		OutCameraPose.Rotation = OutRotation;
	}
}

void UComposableCameraSplineNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("SplineType");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "SplineType", "Spline Type");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraSplineNodeSplineType>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(SplineType)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "SplineTypeTip",
			"Which spline representation the camera follows (BuiltInSpline, Bezier, CubicHermite, BasicSpline, or NURBS).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("Rail");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "Rail", "Rail");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Actor;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "RailTip", "Rail actor whose spline the camera should follow (BuiltInSpline type).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("MoveMethod");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "MoveMethod", "Move Method");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraSplineNodeMoveMethod>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(MoveMethod)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "MoveMethodTip",
			"How the camera moves along the spline: Automatic (time-driven) or ClosestPoint (tracks an actor's projection).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("ClosestMoveMethodPivotActorSource");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "ClosestMoveMethodPivotActorSource", "Closest Move Method Pivot Actor Source");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(ClosestMoveMethodPivotActorSource)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "ClosestMoveMethodPivotActorSourceTip", "Selects whether ClosestPoint tracks the controller's controlled pawn or an explicit actor.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("ClosestMoveMethodPivotActor");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "ClosestMoveMethodPivotActor", "Closest Move Method Pivot Actor");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Actor;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "ClosestMoveMethodPivotActorTip", "Actor used for ClosestPoint move method; the camera tracks the closest spline point to this actor.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("AutomaticMoveCurve");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "AutomaticMoveCurve", "Automatic Move Curve");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Object;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "AutomaticMoveCurveTip", "Curve asset (X: normalized time [0,1], Y: normalized distance [0,1]) used for the Automatic move method.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("bLoop");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "bLoop", "Loop");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Bool;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = bLoop ? TEXT("true") : TEXT("false");
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "bLoopTip", "Whether the Automatic move method loops after Duration seconds.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("bLockOrientationOnSpline");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "bLockOrientationOnSpline", "Lock Orientation On Spline");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Bool;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = bLockOrientationOnSpline ? TEXT("true") : TEXT("false");
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "bLockOrientationOnSplineTip", "When true, camera orientation follows the spline's tangent direction.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("MoveOffset");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "MoveOffset", "Move Offset");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(MoveOffset);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "MoveOffsetTip", "Normalized offset [-1,1] applied to movement.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("Duration");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSplineNode", "Duration", "Duration");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(Duration);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSplineNode", "DurationTip", "Duration for Automatic move method.");
		OutPins.Add(PinDecl);
	}
}


bool UComposableCameraSplineNode::UpdateCameraPoseByBuiltInSpline(FVector& OutPosition, FRotator& OutRotation,
	const FComposableCameraPose& CurrentCameraPose, float DeltaTime)
{
	USplineComponent* Spline = Rail ? Rail->GetRailSplineComponent() : nullptr;
	if (!Spline)
	{
		if (!bLoggedMissingError)
		{
			bLoggedMissingError = true;
			UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineNode: Rail has no SplineComponent; preserving upstream camera pose."));
		}
		return false;
	}

	const float SplineLength = Spline->GetSplineLength();
	if (SplineLength <= UE_KINDA_SMALL_NUMBER)
	{
		OutPosition = Spline->GetLocationAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World);
		if (bLockOrientationOnSpline)
		{
			OutRotation = Spline->GetQuaternionAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World).Rotator();
		}
		return true;
	}

	if (!bHasInitializedPosition)
	{
		CurrentNormalizedPosition = Rail->CurrentPositionOnRail;
		bHasInitializedPosition = true;
	}

	switch (MoveMethod)
	{
	case EComposableCameraSplineNodeMoveMethod::ClosestPoint:
		{
			AActor* EffectivePivotActor = ComposableCameraSystem::ResolveActorInput(
				ClosestMoveMethodPivotActorSource, ClosestMoveMethodPivotActor.Get(), GetOwningPlayerCameraManager(), this);
			if (!IsValid(EffectivePivotActor))
			{
				if (!bLoggedMissingError)
				{
					bLoggedMissingError = true;
					UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineNode: Resolved ClosestMoveMethodPivotActor is null; preserving upstream camera pose."));
				}
				return false;
			}

			const float InputKey = Spline->FindInputKeyClosestToWorldLocation(EffectivePivotActor->GetActorLocation());
			const float Distance = Spline->GetDistanceAlongSplineAtSplineInputKey(InputKey);
			float TargetPosition = (Distance / SplineLength) + MoveOffset;
			const float CurrentPosition = CurrentNormalizedPosition;

			if (MoveInterpolator_T)
			{
				MoveInterpolator_T->Reset(CurrentPosition, TargetPosition);
				TargetPosition = MoveInterpolator_T->Run(DeltaTime);
			}

			TargetPosition = FMath::Clamp(TargetPosition, 0.0f, 1.0f);
			CurrentNormalizedPosition = TargetPosition;
			
			OutPosition = Spline->GetLocationAtDistanceAlongSpline(SplineLength * TargetPosition, ESplineCoordinateSpace::World);
			if (bLockOrientationOnSpline)
			{
				OutRotation = Spline->GetQuaternionAtDistanceAlongSpline(SplineLength * TargetPosition, ESplineCoordinateSpace::World).Rotator();
			}

			return true;
		}
	case EComposableCameraSplineNodeMoveMethod::Automatic:
		{
			if (!AutomaticMoveCurve)
			{
				if (!bLoggedMissingError)
				{
					bLoggedMissingError = true;
					UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineNode: AutomaticMoveCurve is null; preserving upstream camera pose."));
				}
				return false;
			}

			const float SafeDuration = FMath::Max(Duration, UE_KINDA_SMALL_NUMBER);
			ElapsedTimeForAutomaticMethod += DeltaTime;
			if (ElapsedTimeForAutomaticMethod > SafeDuration)
			{
				if (bLoop)
				{
					ElapsedTimeForAutomaticMethod = FMath::Fmod(ElapsedTimeForAutomaticMethod, SafeDuration);
				}
				else
				{
					ElapsedTimeForAutomaticMethod = SafeDuration;
				}
			}
			
			const float CurrentPosition = CurrentNormalizedPosition;
			float TargetPosition = AutomaticMoveCurve->GetFloatValue(ElapsedTimeForAutomaticMethod / SafeDuration);

			if (bFirstLapIfLoop && TargetPosition < CurrentPosition)
			{
				bFirstLapIfLoop = false;
			}

			TargetPosition += MoveOffset;

			if (TargetPosition < 0.f)
			{
				if ((bLoop && bFirstLapIfLoop) || !bLoop)
				{
					TargetPosition = 0.f;
				}
				else
				{
					TargetPosition += 1.0f;
				}
			}

			if (CurrentPosition > TargetPosition && bLoop)
			{
				TargetPosition += 1.0f;
			}
			
			if (MoveInterpolator_T)
			{
				MoveInterpolator_T->Reset(CurrentPosition, TargetPosition);
				TargetPosition = MoveInterpolator_T->Run(DeltaTime);
			}

			if (bLoop)
			{
				TargetPosition = FMath::Fmod(TargetPosition, 1.0f);
				if (TargetPosition < 0.f)
				{
					TargetPosition += 1.0f;
				}
			}
			else
			{
				TargetPosition = FMath::Clamp(TargetPosition, 0.f, 1.f);
			}

			CurrentNormalizedPosition = TargetPosition;

			OutPosition = Spline->GetLocationAtDistanceAlongSpline(SplineLength * TargetPosition, ESplineCoordinateSpace::World);
			if (bLockOrientationOnSpline)
			{
				OutRotation = Spline->GetQuaternionAtDistanceAlongSpline(SplineLength * TargetPosition, ESplineCoordinateSpace::World).Rotator();
			}

			return true;
		}
	}
	return false;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraSplineNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (SplineType != EComposableCameraSplineNodeSplineType::BuiltInSpline) { return; }
	const USplineComponent* Spline = Rail ? Rail->GetRailSplineComponent() : nullptr;
	if (!Spline) { return; }
	if (CVarShowSplineGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }

	constexpr int32 SampleCount = 64;
	const float TotalLength = Spline->GetSplineLength();
	if (TotalLength <= SMALL_NUMBER) { return; }

	const FColor SplineColor = FComposableCameraViewportDebugColors::SplineNode();
	FVector PrevPoint = Spline->GetLocationAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World);
	for (int32 i = 1; i <= SampleCount; ++i)
	{
		const float Distance = TotalLength * (static_cast<float>(i) / static_cast<float>(SampleCount));
		const FVector NextPoint = Spline->GetLocationAtDistanceAlongSpline(Distance, ESplineCoordinateSpace::World);
		Draw.DrawLine(PrevPoint, NextPoint, SplineColor, /*Thickness=*/1.5f, /*DepthPriority=*/0);
		PrevPoint = NextPoint;
	}

	if (OwningEvaluator)
	{
		Draw.DrawSphere(
			GetEvaluatedCameraPose().Position,
			/*Radius=*/9.f, SplineColor,
			/*Alpha=*/120, /*DepthPriority=*/0, /*bSolid=*/true,
			/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Spline Camera"));
	}
}
#endif
