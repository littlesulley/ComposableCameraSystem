// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPivotDampingNode.h"

#include "Kismet/KismetMathLibrary.h"
#include "Math/ComposableCameraMath.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowPivotDampingGizmo(
		TEXT("CCS.Debug.Viewport.PivotDamping"),
		0,
		TEXT("Show PivotDampingNode gizmo (green sphere at the damped pivot. Lags behind raw pivot under motion).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Works in both possessed play and F8 eject."),
		ECVF_Default);
}
#endif

void UComposableCameraPivotDampingNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	UpwardInterpolator_T    = IsValid(UpwardInterpolator)    ? UpwardInterpolator->BuildDoubleInterpolator()    : nullptr;
	DownwardInterpolator_T  = IsValid(DownwardInterpolator)  ? DownwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	LeftwardInterpolator_T  = IsValid(LeftwardInterpolator)  ? LeftwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	RightwardInterpolator_T = IsValid(RightwardInterpolator) ? RightwardInterpolator->BuildDoubleInterpolator() : nullptr;
	ForwardInterpolator_T   = IsValid(ForwardInterpolator)   ? ForwardInterpolator->BuildDoubleInterpolator()   : nullptr;
	BackwardInterpolator_T  = IsValid(BackwardInterpolator)  ? BackwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	RemainingLandingCatchupTime = 0.f;
	bWasGroundedLastTick = true;
}

void UComposableCameraPivotDampingNode::OnFirstTickNode_Implementation()
{
	// PivotPosition is already resolved by the base-class ResolveAllInputPins()
	// prologue at this point. Seed LastPivotPosition to the actual runtime
	// position so the first frame produces zero delta and no damping artifact.
	LastPivotPosition = PivotPosition;
	bWasGroundedLastTick = bGrounded;
	RemainingLandingCatchupTime = 0.f;
}

void UComposableCameraPivotDampingNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// PivotPosition and bMaintainCameraSpacePivotPosition are pin-matched
	// UPROPERTYs already resolved by the base TickNode prologue.
	const FVector Pivot = PivotPosition;

	// The rotation must be determined before this node. 
	// If you are using the ControlRotation node, place it before this node.
	FRotator CameraRotation = OutCameraPose.Rotation;
	
	if (bMaintainCameraSpacePivotPosition)
	{
		const FRotator LastCameraRotation = OwningEvaluator
			? GetEvaluatedCameraPose().Rotation
			: CurrentCameraPose.Rotation;
		FVector FakeCameraSpacePivotDirection = UKismetMathLibrary::LessLess_VectorRotator(
			Pivot - LastPivotPosition, LastCameraRotation);
		LastPivotPosition = Pivot - UKismetMathLibrary::GreaterGreater_VectorRotator(FakeCameraSpacePivotDirection, CameraRotation);
	}

	CameraRotation.Pitch = 0;
	
	FVector WorldSpacePivotDirection = Pivot - LastPivotPosition;
	FVector CameraSpacePivotDirection =
		UKismetMathLibrary::LessLess_VectorRotator(WorldSpacePivotDirection, CameraRotation);
	
	FVector CameraSpaceDampedPivotDirection = CameraSpacePivotDirection;
	
	if (CameraSpacePivotDirection.X > 0)
	{
		double NewX = CameraSpacePivotDirection.X;
		if (ForwardInterpolator_T)
		{
			ForwardInterpolator_T->Reset(0, CameraSpacePivotDirection.X);
			NewX = ForwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.X = NewX;
	}
	else
	{
		double NewX = CameraSpacePivotDirection.X;
		if (BackwardInterpolator_T)
		{
			BackwardInterpolator_T->Reset(0, CameraSpacePivotDirection.X);
			NewX = BackwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.X = NewX;
	}

	if (CameraSpacePivotDirection.Y > 0)
	{
		double NewY = CameraSpacePivotDirection.Y;
		if (RightwardInterpolator_T)
		{
			RightwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Y);
			NewY = RightwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Y = NewY;
	}
	else
	{
		double NewY = CameraSpacePivotDirection.Y;
		if (LeftwardInterpolator_T)
		{
			LeftwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Y);
			NewY = LeftwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Y = NewY;
	}

	if (bUseAirborneZDamping)
	{
		if (!bGrounded)
		{
			RemainingLandingCatchupTime = 0.f;
			CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
				DeltaTime,
				FMath::Max(0.f, AirborneZDampingTime),
				CameraSpacePivotDirection.Z);
		}
		else
		{
			if (!bWasGroundedLastTick)
			{
				RemainingLandingCatchupTime = FMath::Max(0.f, LandingCatchupDuration);
			}

			if (RemainingLandingCatchupTime > 0.f)
			{
				RemainingLandingCatchupTime = FMath::Max(0.f, RemainingLandingCatchupTime - FMath::Max(0.f, DeltaTime));
				CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
					DeltaTime,
					FMath::Max(0.f, LandingCatchupDampingTime),
					CameraSpacePivotDirection.Z);
			}
			else if (CameraSpacePivotDirection.Z > 0)
			{
				double NewZ = CameraSpacePivotDirection.Z;
				if (UpwardInterpolator_T)
				{
					UpwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
					NewZ = UpwardInterpolator_T->Run(DeltaTime);
				}
				CameraSpaceDampedPivotDirection.Z = NewZ;
			}
			else
			{
				double NewZ = CameraSpacePivotDirection.Z;
				if (DownwardInterpolator_T)
				{
					DownwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
					NewZ = DownwardInterpolator_T->Run(DeltaTime);
				}
				CameraSpaceDampedPivotDirection.Z = NewZ;
			}
		}
		bWasGroundedLastTick = bGrounded;
	}
	else if (CameraSpacePivotDirection.Z > 0)
	{
		double NewZ = CameraSpacePivotDirection.Z;
		if (UpwardInterpolator_T)
		{
			UpwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
			NewZ= UpwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Z = NewZ;
	}
	else
	{
		double NewZ = CameraSpacePivotDirection.Z;
		if (DownwardInterpolator_T)
		{
			DownwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
			NewZ= DownwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Z = NewZ;
	}
	
	FVector WorldSpaceDampedPivotPosition = UKismetMathLibrary::GreaterGreater_VectorRotator(
		CameraSpaceDampedPivotDirection, CameraRotation) + LastPivotPosition;
	
	SetOutputPinValue<FVector>("PivotPosition", WorldSpaceDampedPivotPosition);

	LastPivotPosition = WorldSpaceDampedPivotPosition;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPivotDampingNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowPivotDampingGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	// Damped pivot sits at the same character / world target location as the
	// raw pivot. Not on the camera. Occlusion gate doesn't apply.
	// Magenta to stay distinct from the green CollisionPush trace (same hue
	// family would blur together when both nodes are enabled at once).
	Draw.DrawSphere(LastPivotPosition, /*Radius=*/10.f, FComposableCameraViewportDebugColors::PivotDamping(),
		/*Alpha=*/100, /*DepthPriority=*/0, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot Damping"));
}
#endif

void UComposableCameraPivotDampingNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// PivotPosition Input
	PinDecl.PinName = TEXT("PivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPosition", "Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector3D;
	PinDecl.bRequired = true;
	PinDecl.DefaultValueString = PivotPosition.ToString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionTip", "Pivot position to damp.");
	OutPins.Add(PinDecl);

	// bMaintainCameraSpacePivotPosition Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bMaintainCameraSpacePivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "MaintainCSP", "Maintain Camera Space Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bMaintainCameraSpacePivotPosition ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "MaintainCSPTip",
		"When true, keeps the pivot's camera-space position stable across camera-rotation changes before damping.");
	OutPins.Add(PinDecl);

	// bUseAirborneZDamping Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bUseAirborneZDamping");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "bUseAirborneZDamping", "Use Airborne Z Damping");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bUseAirborneZDamping ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "bUseAirborneZDampingTip",
		"Enable separate airborne vs landing catch-up Z damping.");
	OutPins.Add(PinDecl);

	// bGrounded Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bGrounded");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "bGrounded", "Grounded");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bGrounded ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "bGroundedTip",
		"Whether the target character is currently grounded (true) or airborne (false).");
	OutPins.Add(PinDecl);

	// AirborneZDampingTime Input
	PinDecl = {};
	PinDecl.PinName = TEXT("AirborneZDampingTime");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "AirborneZDampingTime", "Airborne Z Damping Time");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(AirborneZDampingTime);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "AirborneZDampingTimeTip",
		"Exponential Z damping time in seconds while airborne.");
	OutPins.Add(PinDecl);

	// LandingCatchupDampingTime Input
	PinDecl = {};
	PinDecl.PinName = TEXT("LandingCatchupDampingTime");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDampingTime", "Landing Catchup Damping Time");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(LandingCatchupDampingTime);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDampingTimeTip",
		"Exponential Z damping time in seconds during landing catch-up.");
	OutPins.Add(PinDecl);

	// LandingCatchupDuration Input
	PinDecl = {};
	PinDecl.PinName = TEXT("LandingCatchupDuration");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDuration", "Landing Catchup Duration");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(LandingCatchupDuration);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDurationTip",
		"Duration in seconds after landing before returning to standard Upward/Downward interpolators.");
	OutPins.Add(PinDecl);

	// PivotPosition Output
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionOutput", "Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Output;
	PinDecl.PinType = EComposableCameraPinType::Vector3D;
	PinDecl.bRequired = false;
	PinDecl.DefaultValueString = FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionOutputTip", "Damped pivot position output.");
	OutPins.Add(PinDecl);
}
