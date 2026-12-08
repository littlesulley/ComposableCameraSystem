// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraActionBase.h"
#include "ComposableCameraMoveToAction.generated.h"

/**
 * This action moves the camera to a given position, regardless of camera rotation.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraMoveToAction : public UComposableCameraActionBase
{
	GENERATED_BODY()

public:
	UComposableCameraMoveToAction(const FObjectInitializer& ObjectInitializer);

	virtual bool CanExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose) override;
	virtual void OnExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;

	// Target position the camera moves to.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action")
	FVector TargetPosition { FVector::ZeroVector };

	// Move speed.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action")
	float MoveSpeed { 1.f };

	// Distance threshold in cm within which TargetPosition is considered reached.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action", meta = (ClampMin = "0.01"))
	float ArrivalTolerance { 0.5f };

private:
	struct FPerCameraMoveState
	{
		TWeakObjectPtr<UComposableCameraInstance> Camera;
		FVector CurrentMovedPosition { FVector::ZeroVector };
	};
	TArray<FPerCameraMoveState, TInlineAllocator<2>> PerCameraStates;
};
