// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Math/ComposableCameraNoise.h"
#include "ComposableCameraWaveShakeNode.generated.h"

/**
 * Periodic harmonic wave oscillator camera node (Sine / Triangle / Sawtooth / Square)
 * across Location (X/Y/Z), Rotation (Pitch/Yaw/Roll), and FOV.
 *
 * Designed for rhythmic camera motion such as footsteps, sprinting head-bob, idle breathing,
 * heartbeat pulses, and engine/machinery vibration. Supports phase-continuous dynamic frequency
 * and amplitude modulation via input pins.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem,
	meta = (DisplayName = "Wave Oscillator Shake", ToolTip = "Applies periodic harmonic wave oscillation across camera location, rotation, and FOV."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraWaveShakeNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraWaveShakeNode();
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

public:
	/** Global scalar multiplying all enabled channel amplitudes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float AmplitudeMultiplier = 1.f;

	/** Global scalar multiplying all enabled channel frequencies (phase-continuous when modulated dynamically). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.0"))
	float FrequencyMultiplier = 1.f;

	/** Waveform shape evaluated across all enabled axes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraNoiseWaveform Waveform = EComposableCameraNoiseWaveform::Sine;

	/** Coordinate space in which generated offsets are applied. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraNoisePlaySpace PlaySpace = EComposableCameraNoisePlaySpace::CameraLocal;

	/** Custom world reference orientation used when PlaySpace == UserDefined. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters",
		meta = (EditCondition = "PlaySpace == EComposableCameraNoisePlaySpace::UserDefined"))
	FRotator UserPlaySpaceRotation = FRotator::ZeroRotator;

	/** When true, Random initial-phase channels use Seed deterministically (recommended for Sequencer). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Seed", meta = (NoPinExposure))
	bool bDeterministicSeed = false;

	/** Deterministic seed salt when bDeterministicSeed is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Seed", meta = (EditCondition = "bDeterministicSeed", NoPinExposure))
	int32 Seed = 2026;

	// --- Location Channels (cm) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraWaveAxisConfig LocationX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraWaveAxisConfig LocationY;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraWaveAxisConfig LocationZ;

	// --- Rotation Channels (degrees) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraWaveAxisConfig RotationPitch;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraWaveAxisConfig RotationYaw;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraWaveAxisConfig RotationRoll;

	// --- Lens Channels (degrees) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "FOV")
	FComposableCameraWaveAxisConfig FOV;
};
