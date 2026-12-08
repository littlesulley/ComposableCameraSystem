// Copyright 2026 Sulley. All Rights Reserved.

#include "Actions/ComposableCameraMoveToAction.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"

UComposableCameraMoveToAction::UComposableCameraMoveToAction(const FObjectInitializer& ObjectInitializer)
{
	ExecutionType = EComposableCameraActionExecutionType::PostCameraTick;
	ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
}

bool UComposableCameraMoveToAction::CanExecute_Implementation(float DeltaTime,
                                                              const FComposableCameraPose& CurrentCameraPose)
{
	if (CurrentCameraPose.Position.Equals(TargetPosition, ArrivalTolerance))
	{
		return false;
	}
	if (UComposableCameraInstance* Camera = GetCurrentExecutingCamera())
	{
		for (const FPerCameraMoveState& Entry : PerCameraStates)
		{
			if (Entry.Camera.Get() == Camera)
			{
				return !Entry.CurrentMovedPosition.Equals(TargetPosition, ArrivalTolerance);
			}
		}
	}
	return true;
}

void UComposableCameraMoveToAction::OnExecute_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	UComposableCameraInstance* Camera = GetCurrentExecutingCamera();
	for (int32 Index = PerCameraStates.Num() - 1; Index >= 0; --Index)
	{
		if (!PerCameraStates[Index].Camera.IsValid())
		{
			PerCameraStates.RemoveAtSwap(Index, EAllowShrinking::No);
		}
	}

	FPerCameraMoveState* Found = nullptr;
	if (Camera)
	{
		for (FPerCameraMoveState& Entry : PerCameraStates)
		{
			if (Entry.Camera.Get() == Camera)
			{
				Found = &Entry;
				break;
			}
		}
	}

	const FVector BasePosition = Found ? Found->CurrentMovedPosition : CurrentCameraPose.Position;
	const FVector NextPosition = FMath::VInterpTo(
		BasePosition,
		TargetPosition,
		DeltaTime,
		MoveSpeed);
	if (Found)
	{
		Found->CurrentMovedPosition = NextPosition;
	}
	else if (Camera)
	{
		FPerCameraMoveState& Added = PerCameraStates.AddDefaulted_GetRef();
		Added.Camera = Camera;
		Added.CurrentMovedPosition = NextPosition;
	}
	OutCameraPose.Position = NextPosition;
}
