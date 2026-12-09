// Copyright 2026 Sulley. All Rights Reserved.


#include "Actions/ComposableCameraResetPitchAction.h"

#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraInstance.h"

UComposableCameraResetPitchAction::UComposableCameraResetPitchAction(const FObjectInitializer& ObjectInitializer)
{
	ExecutionType = EComposableCameraActionExecutionType::PreCameraTick;
	ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
}

bool UComposableCameraResetPitchAction::CanExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose)
{
	const bool bHasUserInput = HasNonZero2DActionInput(RotateAction.Get());
	const double DeltaPitch = FMath::FindDeltaAngleDegrees(CurrentCameraPose.Rotation.Pitch, static_cast<double>(Pitch));
	const bool bCompleteRotate = FMath::Abs(DeltaPitch) <= 1e-2;
	return !bHasUserInput && !bCompleteRotate;
}

void UComposableCameraResetPitchAction::OnExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	const double CurrentPitch = CurrentCameraPose.Rotation.Pitch;
	const double ShortestTargetPitch = CurrentPitch + FMath::FindDeltaAngleDegrees(CurrentPitch, static_cast<double>(Pitch));

	TCameraInterpolator<TValueTypeWrapper<double>>* ActiveInterp = nullptr;
	if (Interpolator)
	{
		UComposableCameraInstance* ExecCam = GetCurrentExecutingCamera();
		for (int32 i = CameraInterps.Num() - 1; i >= 0; --i)
		{
			if (!CameraInterps[i].Camera.IsValid() && CameraInterps[i].Camera.IsStale())
			{
				CameraInterps.RemoveAtSwap(i, EAllowShrinking::No);
				continue;
			}
			if (CameraInterps[i].Camera.Get() == ExecCam)
			{
				ActiveInterp = CameraInterps[i].Interp.Get();
			}
		}
		if (!ActiveInterp)
		{
			FPerCameraInterpState& NewEntry = CameraInterps.AddDefaulted_GetRef();
			NewEntry.Camera = ExecCam;
			NewEntry.Interp = Interpolator->BuildDoubleInterpolator();
			ActiveInterp = NewEntry.Interp.Get();
		}
	}

	if (ActiveInterp)
	{
		ActiveInterp->Reset(CurrentPitch, ShortestTargetPitch);
		OutCameraPose.Rotation.Pitch = FRotator::NormalizeAxis(ActiveInterp->Run(DeltaTime));
	}
	else
	{
		OutCameraPose.Rotation.Pitch = FRotator::NormalizeAxis(FMath::FInterpTo(CurrentPitch, ShortestTargetPitch, DeltaTime, InterpSpeed));
	}
}
