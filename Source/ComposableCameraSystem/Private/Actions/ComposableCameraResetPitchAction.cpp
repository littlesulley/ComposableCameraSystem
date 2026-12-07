// Copyright 2026 Sulley. All Rights Reserved.


#include "Actions/ComposableCameraResetPitchAction.h"

#include "Cameras/ComposableCameraCameraBase.h"

UComposableCameraResetPitchAction::UComposableCameraResetPitchAction(const FObjectInitializer& ObjectInitializer)
{
	ExecutionType = EComposableCameraActionExecutionType::PreCameraTick;
	ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
}

bool UComposableCameraResetPitchAction::CanExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose)
{
	const bool bHasUserInput = HasNonZero2DActionInput(RotateAction.Get());
	const bool bCompleteRotate = FMath::IsNearlyEqual(CurrentCameraPose.Rotation.Pitch, Pitch, 1e-2);
	return !bHasUserInput && !bCompleteRotate;
}

void UComposableCameraResetPitchAction::OnExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (!Interp_T && Interpolator)
	{
		Interp_T = Interpolator->BuildDoubleInterpolator();
	}
	
	if (Interp_T)
	{
		Interp_T->Reset(CurrentCameraPose.Rotation.Pitch, Pitch);
		OutCameraPose.Rotation.Pitch = Interp_T->Run(DeltaTime);
	}
	else
	{
		OutCameraPose.Rotation.Pitch = FMath::FInterpTo(CurrentCameraPose.Rotation.Pitch, Pitch, DeltaTime, InterpSpeed);
	}
}
