// Copyright 2026 Sulley. All Rights Reserved.

#include "Actions/ComposableCameraRotateToAction.h"

#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraInstance.h"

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
	TCameraInterpolator<TValueTypeWrapper<FRotator>>* ActiveInterp = nullptr;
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
			NewEntry.Interp = Interpolator->BuildRotatorInterpolator();
			ActiveInterp = NewEntry.Interp.Get();
		}
	}

	if (ActiveInterp)
	{
		ActiveInterp->Reset(CurrentCameraPose.Rotation, TargetRotation);
		OutCameraPose.Rotation = ActiveInterp->Run(DeltaTime);
	}
	else
	{
		OutCameraPose.Rotation = FMath::RInterpTo(CurrentCameraPose.Rotation, TargetRotation, DeltaTime, InterpSpeed);
	}
}
