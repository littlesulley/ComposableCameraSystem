// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraCameraNodeBase.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "ComposableCameraPivotDampingNode.generated.h"

/**
 * Node for damping (interpolating) the pivot position. This is done in the space projected onto the XY plane. \n
 * @InputParameter MaintainCameraSpacePivot: Whether to maintain camera space pivot position. \n
 * @InputParameter UpwardInterpolator: Interpolator when the pivot is moving upward. \n
 * @InputParameter DownwardInterpolator: Interpolator when the pivot is moving downward. \n
 * @InputParameter LeftwardInterpolator: Interpolator when the pivot is moving leftward. \n
 * @InputParameter RightwardInterpolator: Interpolator when the pivot is moving rightward. \n
 * @InputParameter ForwardInterpolator: Interpolator when the pivot is moving forward. \n
 * @InputParameter BackwardInterpolator: Interpolator when the pivot is moving backward. \n
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (ToolTip = "Smoothly interpolates pivot position movement with directional damping."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraPivotDampingNode
	: public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraPivotDampingNode() { PaletteCategory = TEXT("Pivot"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

public:
	virtual void OnInitialize_Implementation() override;
	virtual void OnFirstTickNode_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

#if !UE_BUILD_SHIPPING
	virtual void DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

	/** Optional unique key shared by two cameras. Carries damping history only for the same wired
	 * Receive Pivot Actor. Leave None to start at the new pivot. Both cameras must opt in. */
	UPROPERTY(EditAnywhere, Category = "State Transfer", meta = (NoModifierOverride))
	FName StateKey = NAME_None;

	// The pivot position to damp. Almost always driven by an upstream pivot-producing
	// node via wire (or a context parameter); kept as a UPROPERTY so the Details
	// panel renders a native FVector widget and an authored default is available
	// when unwired.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters)
	FVector PivotPosition { FVector::ZeroVector };

	// Whether to maintain camera space pivot position.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters)
	bool bMaintainCameraSpacePivotPosition { true };
	
	// Interpolator when the pivot is moving upward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> UpwardInterpolator;

	// Interpolator when the pivot is moving downward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> DownwardInterpolator;

	// Interpolator when the pivot is moving leftward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> LeftwardInterpolator;

	// Interpolator when the pivot is moving rightward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> RightwardInterpolator;

	// Interpolator when the pivot is moving forward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> ForwardInterpolator;

	// Interpolator when the pivot is moving backward.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> BackwardInterpolator;

	/** Enable dual-state airborne vs grounded Z damping (filters jump bobbing while catching up smoothly on landing). */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters)
	bool bUseAirborneZDamping { false };

	/** Grounded state input (true = character on floor/stairs, false = jumping/falling). Can be exposed as an input pin. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "bUseAirborneZDamping == true"))
	bool bGrounded { true };

	/** Exponential Z damping time (seconds) while airborne (!bGrounded). Larger values suppress jump Z bobbing. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "bUseAirborneZDamping == true", ClampMin = "0.0"))
	float AirborneZDampingTime { 0.45f };

	/** Exponential Z damping time (seconds) immediately after landing (bGrounded false -> true) to smoothly settle onto the new floor height. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "bUseAirborneZDamping == true", ClampMin = "0.0"))
	float LandingCatchupDampingTime { 0.12f };

	/** Duration (seconds) after landing during which LandingCatchupDampingTime remains active before returning to Upward/Downward interpolators. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "bUseAirborneZDamping == true", ClampMin = "0.0"))
	float LandingCatchupDuration { 0.25f };

private:
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> UpwardInterpolator_T;
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> DownwardInterpolator_T;
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> LeftwardInterpolator_T;
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> RightwardInterpolator_T;
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> ForwardInterpolator_T;
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<double>>> BackwardInterpolator_T;

	FVector LastPivotPosition;
	FRotator LastLocalCameraRotation { FRotator::ZeroRotator };
	float RemainingLandingCatchupTime { 0.f };
	bool bWasGroundedLastTick { true };
	bool bHasLastLocalCameraRotation { false };
};
