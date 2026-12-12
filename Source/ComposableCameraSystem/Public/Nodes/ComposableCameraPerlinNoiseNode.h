// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Math/ComposableCameraNoise.h"
#include "ComposableCameraPerlinNoiseNode.generated.h"

/**
 * Multi-octave 1D Perlin/value noise camera node for procedural camera shake, handheld breathing,
 * and speed-driven vibration across Location (X/Y/Z), Rotation (Pitch/Yaw/Roll), and FOV.
 *
 * Usable both inline inside a UComposableCameraTypeAsset (continuous handheld sway / speed buffet)
 * and inside a UComposableCameraPatchTypeAsset (layered explosion / hit / recoil shakes).
 * Preserves relative interval phase under dynamic FrequencyMultiplier changes and supports
 * deterministic seeding for reproducible Sequencer timeline scrubbing.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem,
	meta = (DisplayName = "Perlin Noise Shake", ToolTip = "Applies multi-octave procedural Perlin noise across camera location, rotation, and FOV."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraPerlinNoiseNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraPerlinNoiseNode();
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

	/** Number of noise octaves summed per enabled channel [1..4]. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "1", ClampMax = "4"))
	int32 Octaves = 2;

	/** Frequency multiplier per successive octave (>= 1.0). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "1.0"))
	float Lacunarity = 2.f;

	/** Amplitude multiplier per successive octave [0..1]. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float Persistence = 0.5f;

	/** Coordinate space in which generated offsets are applied (overridden automatically by bOrientTowardsEpicenter world shakes). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraNoisePlaySpace PlaySpace = EComposableCameraNoisePlaySpace::CameraLocal;

	/** Custom world reference orientation used when PlaySpace == UserDefined. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters",
		meta = (EditCondition = "PlaySpace == EComposableCameraNoisePlaySpace::UserDefined"))
	FRotator UserPlaySpaceRotation = FRotator::ZeroRotator;

	/** When true, initializes all noise channels deterministically from Seed (recommended for Sequencer shakes). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Seed", meta = (NoPinExposure))
	bool bDeterministicSeed = false;

	/** Deterministic seed salt when bDeterministicSeed is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Seed", meta = (EditCondition = "bDeterministicSeed", NoPinExposure))
	int32 Seed = 1337;

	// --- Location Channels (cm) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraPerlinAxisConfig LocationX;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraPerlinAxisConfig LocationY;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Location")
	FComposableCameraPerlinAxisConfig LocationZ;

	// --- Rotation Channels (degrees) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraPerlinAxisConfig RotationPitch;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraPerlinAxisConfig RotationYaw;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rotation")
	FComposableCameraPerlinAxisConfig RotationRoll;

	// --- Lens Channels (degrees) ---

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "FOV")
	FComposableCameraPerlinAxisConfig FOV;
};
