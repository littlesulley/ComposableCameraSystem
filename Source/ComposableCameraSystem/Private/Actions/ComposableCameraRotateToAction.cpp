// Copyright 2026 Sulley. All Rights Reserved.

#include "Actions/ComposableCameraRotateToAction.h"

#include "Cameras/ComposableCameraCameraBase.h"

UComposableCameraRotateToAction::UComposableCameraRotateToAction(const FObjectInitializer& ObjectInitializer)
{
	ExecutionType = EComposableCameraActionExecutionType::PreCameraTick;
	ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
}

bool UComposableCameraRotateToAction::CanExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose)
{
	const bool bHasUserInput = HasNonZero2DActionInput(RotateAction.Get());
	const bool bCompleteRotate = CurrentCameraPose.Rotation.Equals(TargetRotation, 1e-1);
	return !bHasUserInput && !bCompleteRotate;
}

void UComposableCameraRotateToAction::OnExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (!Interp_T && Interpolator)
	{
		Interp_T = Interpolator->BuildRotatorInterpolator();
	}
	
	if (Interp_T)
	{
		Interp_T->Reset(CurrentCameraPose.Rotation, TargetRotation);
		OutCameraPose.Rotation = Interp_T->Run(DeltaTime);
	}
	else
	{
		OutCameraPose.Rotation = FMath::RInterpTo(CurrentCameraPose.Rotation, TargetRotation, DeltaTime, InterpSpeed);
	}
}
