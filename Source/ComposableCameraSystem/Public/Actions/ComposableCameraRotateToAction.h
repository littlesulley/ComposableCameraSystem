// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraActionBase.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "ComposableCameraRotateToAction.generated.h"

class UComposableCameraInterpolatorBase;

/**
 * Rotate camera to a given target rotation with some interpolator.
 * If the camera rotates to the target rotation or there is user input, the action will expire.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraRotateToAction : public UComposableCameraActionBase
{
	GENERATED_BODY()
	
public:
	UComposableCameraRotateToAction(const FObjectInitializer& ObjectInitializer);

	virtual bool CanExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose) override;
	virtual void OnExecute_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	
public:
	// Target rotation the camera rotates to.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action")
	FRotator TargetRotation;

	// Rotate action to read user input from. Used to detect whether user provides input.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action")
	TObjectPtr<UInputAction> RotateAction { nullptr };

	// Interpolator for camera rotation. If not specified, will use RInterpTo.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = "Action")
	TObjectPtr<UComposableCameraInterpolatorBase> Interpolator { nullptr };

	// The speed of RInterpTo when not specifying Interpolator. 
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Action", meta = (EditCondition = "Interpolator == nullptr", EditConditionHides))
	float InterpSpeed { 1.f };
	
private:
	struct FPerCameraInterpState
	{
		TWeakObjectPtr<UComposableCameraInstance> Camera;
		TUniquePtr<TCameraInterpolator<TValueTypeWrapper<FRotator>>> Interp;
	};
	TArray<FPerCameraInterpState, TInlineAllocator<2>> CameraInterps;
};
