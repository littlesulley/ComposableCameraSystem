// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Templates/SubclassOf.h"
#include "UObject/Object.h"
#include "ComposableCameraActionBase.generated.h"

class AComposableCameraPlayerCameraManager;
class UEnhancedInputLocalPlayerSubsystem;
class UInputAction;
class ULocalPlayer;
class UComposableCameraInstance;
class UComposableCameraCameraNodeBase;
struct FComposableCameraPose;

UENUM(BlueprintType, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EComposableCameraActionExpirationType : uint8
{
	None = 0 UMETA(Hidden),
	
	// This action only persists for one frame.
	Instant = 1 << 0,
	
	// This action lasts for a fixed duration. Can also be removed manully or by condition.
	Duration = 1 << 1,
	
	// This action lasts indefinitive, must be removed manually through node ExpireAction. 
	Manual = 1 << 2,
	
	// This action expires according to some user-provided condition.
	Condition = 1 << 3
};
ENUM_CLASS_FLAGS(EComposableCameraActionExpirationType)


UENUM(BlueprintType)
enum class EComposableCameraActionExecutionType : uint8
{
	// This action is executed before camera is evaluated.
	PreCameraTick,
	
	// This action is executed before the node whose class matches TargetNodeClass is evaluated.
	// If TargetNodeClass is unset or no matching node exists on the camera, this action is ignored.
	PreNodeTick,

	// This action is executed after the node whose class matches TargetNodeClass is evaluated.
	// If TargetNodeClass is unset or no matching node exists on the camera, this action is ignored.
	PostNodeTick,
	
	// This action is executed after camera is evaluated.
	PostCameraTick
};

/**
 * A camera action is a hook where you can do anything before/after a camera is evaluated, or before/after some node is evaluated.
 */
UCLASS(Blueprintable, BlueprintType, DefaultToInstanced, EditInlineNew, CollapseCategories, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraActionBase : public UObject
{
	GENERATED_BODY()
	
public:
	// When will this action get executed.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Action")
	EComposableCameraActionExecutionType ExecutionType { EComposableCameraActionExecutionType::PreCameraTick };

	// Target node class for node-scoped execution. Exact class match, matching the Modifier system.
	// Only meaningful when ExecutionType is PreNodeTick or PostNodeTick.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Action",
		meta = (EditCondition = "ExecutionType == EComposableCameraActionExecutionType::PreNodeTick || ExecutionType == EComposableCameraActionExecutionType::PostNodeTick",
				EditConditionHides))
	TSubclassOf<UComposableCameraCameraNodeBase> TargetNodeClass;

	// How will this action get expired.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Action", meta = (Bitmask, BitmaskEnum = "/Script/ComposableCameraSystem.EComposableCameraActionExpirationType"))
	uint8 ExpirationType { static_cast<uint8>(EComposableCameraActionExpirationType::Duration | EComposableCameraActionExpirationType::Condition) };
	
	// Duration if this action expiration type is Duration. If <=0, this action will not be added.
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Action", meta = (EditCondition = "(ExpirationType & 2) != 0", EditConditionHides))
	float Duration { 1.f };

public:
	// Advance frame-based expiration. Pose-dependent Condition is checked at the
	// camera execution hook, where the local pose is available.
	bool OnCanExecute(float DeltaTime);
	void ExecuteForCamera(UComposableCameraInstance* Camera, float DeltaTime,
		const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);
	
	// Predicate checked once per PCM update at this action's hook. Persistent
	// actions use the running camera; current-camera-only actions use their
	// bound camera. CurrentCameraPose is that camera's local pose at the hook.
	// False expires the action. Only called when Condition is enabled.
	UFUNCTION(BlueprintNativeEvent, DisplayName = "CanExecute", Category = "ComposableCameraSystem|Action")
	bool CanExecute(float DeltaTime, const FComposableCameraPose& CurrentCameraPose);
	virtual bool CanExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose) { return true; }
	
	// Do something for this action.
	UFUNCTION(BlueprintNativeEvent, DisplayName = "OnExecute", Category = "ComposableCameraSystem|Action")
	void OnExecute(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose);
	virtual void OnExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) {}

	// Manually expire this action.
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Action")
	void ExpireAction()
	{
		bCanExecuteManual = false;
	}

	/** Bind a camera-scoped (bOnlyForCurrentCamera) action to its owning camera instance so it automatically expires once that camera retires. */
	void BindScopedCamera(UComposableCameraInstance* InCamera);

public:
	UPROPERTY(BlueprintReadOnly, EditDefaultsOnly, Category = "Action")
	bool bOnlyForCurrentCamera { true };

	/** When true, registering a new instance of this action class automatically expires any existing active instance of the same class. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Action")
	bool bExclusiveByClass { false };

	UPROPERTY(BlueprintReadOnly, Category = "Action")
	TObjectPtr<AComposableCameraPlayerCameraManager> PlayerCameraManager { nullptr };

	/** Time since this action began ticking, in seconds. Only meaningful when
	 *  ExpirationType has the Duration bit set (Duration expiration fires
	 *  when ElapsedTime >= Duration). Exposed for debug tooling (the
	 *  Actions panel region); gameplay code should not poll it. Use the
	 *  lifecycle hooks instead. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Action")
	float GetElapsedTime() const { return ElapsedTime; }

protected:
	/** Walk PCM -> OwningPC -> LocalPlayer with per-link IsValid and controller-swap cache invalidation. */
	UEnhancedInputLocalPlayerSubsystem* ResolveInputSubsystem();

	/** True when InputAction resolves to a non-zero 2D look axis vector on the owning local player. */
	bool HasNonZero2DActionInput(const UInputAction* InputAction);

	/** Camera instance currently invoking CanExecute / OnExecute inside ExecuteForCamera. */
	UComposableCameraInstance* GetCurrentExecutingCamera() const { return CurrentExecutingCamera; }

private:
	TWeakObjectPtr<UEnhancedInputLocalPlayerSubsystem> CachedSubsystem;
	TWeakObjectPtr<ULocalPlayer> CachedLocalPlayer;
	TWeakObjectPtr<UComposableCameraInstance> ScopedCamera;
	UComposableCameraInstance* CurrentExecutingCamera { nullptr };
	bool bHasScopedCamera { false };

	bool bCanExecuteInstant { true };
	bool bCanExecuteDuration { true };
	bool bCanExecuteManual { true };
	bool bCanExecuteCondition { true };
	bool bConditionCheckedThisUpdate { false };

	float ElapsedTime { 0.f };
};
