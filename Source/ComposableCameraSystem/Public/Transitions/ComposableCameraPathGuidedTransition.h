// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/SplineComponent.h"
#include "ComposableCameraTransitionBase.h"
#include "ComposableCameraPathGuidedTransition.generated.h"

class ACameraRig_Rail;
class FReferenceCollector;
class UComposableCameraInertializedTransition;
struct FComposableCameraEvaluator;

UENUM()
enum class EComposableCameraPathGuidedTransitionType : uint8
{
	// Use inertialized camera as a bridge to achieve path guided transition.
	Inertialized,

	// Use auto-generated splines to achieve path guided transition. \n
	// @NOTE: This type won't update TargetCameraPose, so if the target camera is moving during transition, DO NOT use this type.
	Auto
};

/**
 * A transition which utilizes a path-(spline) to guide its position during transition.
 * This transition leverages two InertializedTransitions to achieve smoothness.
 * An intermediate camera will be spawned as a wrapper for the spline.
 * So this transition will be more expensive than other transitions.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraPathGuidedTransition : public UComposableCameraTransitionBase
{
	GENERATED_BODY()

public:
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	virtual bool HasNativeTransitionEvaluator() const override { return GetClass() == StaticClass(); }
	virtual TSharedPtr<FComposableCameraTransitionEvaluator> BuildTransitionEvaluator(
		UObject* ContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* OwningPCM = nullptr,
		bool bCloneLegacyUObject = true) const override;

	virtual void OnBeginPlay_Implementation(float DeltaTime, const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose) override;
	virtual FComposableCameraPose OnEvaluate_Implementation(float DeltaTime, const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose) override;

	// Delegates to the inner DrivingTransition's curve. PathGuided just
	// bends the spatial path, the timing is whatever the driving transition
	// authored. Falls back to linear if DrivingTransition is unset.
	virtual float GetBlendWeightAt(float NormalizedTime) const override;
	virtual void CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const override;
	virtual void OnTransitionRetired() override;
	virtual void BeginDestroy() override;

#if !UE_BUILD_SHIPPING
	// Gated on `CCS.Debug.Viewport.Transitions.PathGuided`. Standard triplet
	// in coral accent, plus the rail / internal spline the camera is
	// actually travelling along. For Type=Auto the internal spline is
	// procedurally generated at OnBeginPlay; for Type=Inertialized the
	// rail spline is what drives motion.
	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

public:
	// Driving transition for base camera transition. Used for both Inertialized and Auto.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Instanced, Category = "Transition")
	TObjectPtr<UComposableCameraTransitionBase> DrivingTransition;

	// Type of path guided transition.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transition")
	EComposableCameraPathGuidedTransitionType Type { EComposableCameraPathGuidedTransitionType::Inertialized };

	// The rail actor thet contains the desired guiding spline. The tangents of the spline should not be too small nor too large.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transition")
	TSoftObjectPtr<ACameraRig_Rail> RailActor;

	// Normalized timestamps to start/end guide. It's recommended to set a not-close-to-one end timestamp ensuring the camera can return to the desired target position smoothly.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transition", meta = (ClampMin = "0", ClampMax = "1", EditCondition = "Type == EComposableCameraPathGuidedTransitionType::Inertialized", EditConditionHides))
	FVector2D GuideRange { 0.25, 0.75 };

	// How the virtual camera should move on spline. This curve is normalized. Input range is [0,1], start c[0]=0, c[1]=1.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = "Transition", meta = (EditCondition = "Type == EComposableCameraPathGuidedTransitionType::Inertialized", EditConditionHides))
	TObjectPtr<UCurveFloat> SplineMoveCurve;

private:
	UPROPERTY()
	TObjectPtr<ACameraRig_Rail> Rail { nullptr };

	UPROPERTY()
	TObjectPtr<UComposableCameraInertializedTransition> EnterTransition { nullptr };

	UPROPERTY()
	TObjectPtr<UComposableCameraInertializedTransition> ExitTransition { nullptr };

	/** Zero-UObject inline rail state for Inertialized mode (no NewObject<UComposableCameraSplineNode> or IntermediateEvaluator). */
	FComposableCameraPose CurrentInertializedRailPose;
	FComposableCameraPose PreviousInertializedRailPose;
	float InertializedElapsedTime = 0.f;
	bool bInertializedRailReady = false;
	bool bHasSampledInertializedRail = false;
	bool bExitTransitionArmed = false;

	/** Pure non-Actor spline curves + world transform used in Auto mode (zero SpawnActor / USplineComponent). */
	FSplineCurves InternalSplineCurves;
	FTransform InternalSplineTransform = FTransform::Identity;
	bool bHasInternalSpline = false;

private:
	bool ResolveAndValidateRail();
	void ResetEvaluatorState();
	bool BuildInternalSpline(const FComposableCameraPose& CurrentTargetPose);
	FComposableCameraPose TickInertializedRailPose(float DeltaTime);
};
