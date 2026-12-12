// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Math/ComposableCameraNoise.h"
#include "ComposableCameraDirectionalKickNode.generated.h"

/**
 * Initial excitation profile for UComposableCameraDirectionalKickNode.
 */
UENUM(BlueprintType)
enum class EComposableCameraKickExcitationMode : uint8
{
	/**
	 * Starts at zero displacement on Frame 0 and injects a peak-calibrated initial velocity so the camera
	 * whips smoothly out to the authored Kick amplitude before springing back (ideal for impacts, explosions, and landings).
	 */
	ImpulseWhip,

	/**
	 * Starts immediately at the authored Kick displacement and springs back toward zero
	 * (ideal for crisp firearm recoil snaps when paired with a very short Patch EnterDuration).
	 */
	InstantDisplacement
};

/**
 * Second-order spring-damped directional impulse/recoil kick camera node across Location, Rotation, and FOV.
 *
 * Unlike random Perlin noise, DirectionalKick imparts a coherent physical punch along a specific
 * translation, rotation, and/or FOV direction (e.g. upward/backward gun recoil, landing thud, or
 * blast wave push oriented away from an epicenter via AddWorldCameraPatch's bOrientTowardsEpicenter)
 * and recovers smoothly via an exact second-order harmonic spring damper.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem,
	meta = (DisplayName = "Directional Kick Shake", ToolTip = "Applies a spring-damped directional recoil or impact kick across location, rotation, and FOV."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraDirectionalKickNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraDirectionalKickNode();
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

public:
	/** Global scalar multiplying KickTranslation, KickRotation, and KickFOV. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float KickScale = 1.f;

	/** Peak translational kick offset in cm (e.g. X = -8 backward recoil, Z = -12 landing drop). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FVector KickTranslation = FVector::ZeroVector;

	/** Peak rotational kick in degrees (Pitch, Yaw, Roll). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FRotator KickRotation = FRotator(2.0, 0.0, 0.0);

	/** Peak FOV kick in degrees (positive = widen, negative = punch-in). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float KickFOV = 0.f;

	/** Excitation profile: zero-pop velocity whip vs immediate displacement snap. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraKickExcitationMode ExcitationMode = EComposableCameraKickExcitationMode::ImpulseWhip;

	/** Natural spring recovery frequency in Hz (higher = faster punch & return). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.1"))
	float SpringFrequency = 6.0f;

	/** Spring damping ratio (< 1.0 = underdamped overshoot/ring, 1.0 = critically damped smooth return, > 1.0 = overdamped). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.05"))
	float SpringDampingRatio = 0.55f;

	/** Coordinate space in which the kick is applied (overridden automatically by bOrientTowardsEpicenter world shakes). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraNoisePlaySpace PlaySpace = EComposableCameraNoisePlaySpace::CameraLocal;

	/** Custom world reference orientation used when PlaySpace == UserDefined. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters",
		meta = (EditCondition = "PlaySpace == EComposableCameraNoisePlaySpace::UserDefined"))
	FRotator UserPlaySpaceRotation = FRotator::ZeroRotator;
};
