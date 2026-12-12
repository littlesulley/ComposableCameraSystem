// Copyright 2026 Sulley. All Rights Reserved.

#include "Actions/ComposableCameraActionBase.h"

#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Engine/LocalPlayer.h"
#include "EnhancedInputSubsystems.h"
#include "EnhancedPlayerInput.h"
#include "GameFramework/PlayerController.h"
#include "UObject/StrongObjectPtr.h"

void UComposableCameraActionBase::BindScopedCamera(UComposableCameraInstance* InCamera)
{
	ScopedCamera = InCamera;
	bHasScopedCamera = (InCamera != nullptr);
}

bool UComposableCameraActionBase::OnCanExecute(float DeltaTime)
{
	if (!bCanExecuteManual)
	{
		return false;
	}
	if (bOnlyForCurrentCamera && bHasScopedCamera && (!ScopedCamera.IsValid() || ScopedCamera->IsRetired()))
	{
		return false;
	}

	bConditionCheckedThisUpdate = false;
	bCanExecuteCondition = true;
	bool bCanExecuteInstantThisTick { true };
	bool bCanExecuteDurationThisTick { true };

	if (ExpirationType & static_cast<uint8>(EComposableCameraActionExpirationType::Instant))
	{
		bCanExecuteInstantThisTick = bCanExecuteInstant;
		bCanExecuteInstant = false;
	}

	if (ExpirationType & static_cast<uint8>(EComposableCameraActionExpirationType::Duration))
	{
		if (Duration <= 0.f)
		{
			return false;
		}
		bCanExecuteDurationThisTick = bCanExecuteDuration;
		if (ElapsedTime += DeltaTime; ElapsedTime >= Duration)
		{
			bCanExecuteDuration = false;
		}
	}

	return bCanExecuteInstantThisTick && bCanExecuteDurationThisTick;
}

void UComposableCameraActionBase::ExecuteForCamera(UComposableCameraInstance* Camera,
	float DeltaTime, const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	if (!IsValid(Camera) || Camera->IsRetired() || !IsValid(PlayerCameraManager)
		|| !PlayerCameraManager->GetCameraActions().Contains(this))
	{
		return;
	}
	// CanExecute / OnExecute may call RemoveCameraAction(this) (dropping the sole GC root in
	// PCM->CameraActions) and then trigger GC. Keep `this` rooted until the guard below unwinds.
	// TStrongObjectPtr uses the UObject internal ref-count (no heap allocation on this hot path).
	const TStrongObjectPtr<UComposableCameraActionBase> SelfPin(this);
	TGuardValue<UComposableCameraInstance*> ExecutingCameraGuard(CurrentExecutingCamera, Camera);

	// A persistent action can be bound to both sides of a blend: only the
	// running camera may expire it. A current-camera-only action stays bound
	// to its original camera, which may still tick as a transition source.
	const bool bOwnsCondition = bOnlyForCurrentCamera
		|| Camera == PlayerCameraManager->RunningCamera;
	if ((ExpirationType & static_cast<uint8>(EComposableCameraActionExpirationType::Condition))
		&& bOwnsCondition)
	{
		if (!bConditionCheckedThisUpdate)
		{
			bConditionCheckedThisUpdate = true;
			bCanExecuteCondition = CanExecute(DeltaTime, CurrentCameraPose);
		}
		if (!bCanExecuteCondition)
		{
			PlayerCameraManager->RemoveCameraAction(this);
			return;
		}
	}

	// CanExecute is Blueprint-authored and may remove this action itself.
	if (IsValid(PlayerCameraManager)
		&& PlayerCameraManager->GetCameraActions().Contains(this))
	{
		OnExecute(DeltaTime, CurrentCameraPose, OutCameraPose);
	}
}

UEnhancedInputLocalPlayerSubsystem* UComposableCameraActionBase::ResolveInputSubsystem()
{
	if (!IsValid(PlayerCameraManager))
	{
		CachedSubsystem.Reset();
		CachedLocalPlayer.Reset();
		return nullptr;
	}
	APlayerController* PC = PlayerCameraManager->GetOwningPlayerController();
	if (!IsValid(PC))
	{
		CachedSubsystem.Reset();
		CachedLocalPlayer.Reset();
		return nullptr;
	}
	ULocalPlayer* LP = PC->GetLocalPlayer();
	if (!IsValid(LP))
	{
		CachedSubsystem.Reset();
		CachedLocalPlayer.Reset();
		return nullptr;
	}

	if (CachedLocalPlayer.Get() != LP)
	{
		CachedSubsystem.Reset();
		CachedLocalPlayer = LP;
	}

	if (UEnhancedInputLocalPlayerSubsystem* Cached = CachedSubsystem.Get())
	{
		return Cached;
	}

	UEnhancedInputLocalPlayerSubsystem* Subsystem =
		ULocalPlayer::GetSubsystem<UEnhancedInputLocalPlayerSubsystem>(LP);
	CachedSubsystem = Subsystem;
	return Subsystem;
}

bool UComposableCameraActionBase::HasNonZero2DActionInput(const UInputAction* InputAction)
{
	if (!InputAction)
	{
		return false;
	}
	if (UEnhancedInputLocalPlayerSubsystem* Subsystem = ResolveInputSubsystem())
	{
		if (UEnhancedPlayerInput* PlayerInput = Subsystem->GetPlayerInput())
		{
			const FInputActionValue Value = PlayerInput->GetActionValue(InputAction);
			return Value.Get<FVector2D>() != FVector2D::ZeroVector;
		}
	}
	return false;
}
