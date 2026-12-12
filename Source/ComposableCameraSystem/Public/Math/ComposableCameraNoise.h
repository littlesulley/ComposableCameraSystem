// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraNoise.generated.h"

struct FComposableCameraPose;
struct FComposableCameraEvaluator;

/**
 * Coordinate space in which procedural camera noise and directional shake offsets are applied.
 */
UENUM(BlueprintType)
enum class EComposableCameraNoisePlaySpace : uint8
{
	/** Offsets apply along the current camera pose's local Forward / Right / Up and Pitch / Yaw / Roll axes. */
	CameraLocal,

	/** Offsets apply along world X / Y / Z and world-space rotation axes. */
	World,

	/** Offsets apply in a caller- or pin-supplied world orientation frame (e.g. Epicenter -> Camera direction). */
	UserDefined
};

/**
 * Periodic waveform shapes for UComposableCameraWaveShakeNode.
 */
UENUM(BlueprintType)
enum class EComposableCameraNoiseWaveform : uint8
{
	Sine,
	Triangle,
	Sawtooth,
	Square
};

/**
 * Initial phase policy for individual harmonic wave axes.
 */
UENUM(BlueprintType)
enum class EComposableCameraWaveInitialPhase : uint8
{
	/** Starts at 0 degrees (plus PhaseOffsetDegrees). */
	Zero,

	/** Draws a random starting phase in [0, 360) on activation (deterministic when bDeterministicSeed is true). */
	Random,

	/** Uses PhaseOffsetDegrees directly. */
	CustomDegrees
};

/**
 * Authored per-axis configuration for multi-octave Perlin camera noise.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraPerlinAxisConfig
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise")
	bool bEnabled = false;

	/** Peak amplitude for this axis (cm for location, degrees for rotation/FOV). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (EditCondition = "bEnabled"))
	float Amplitude = 1.f;

	/** Base frequency in cycles per second (Hz). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Noise", meta = (EditCondition = "bEnabled", ClampMin = "0.0"))
	float Frequency = 1.f;
};

/**
 * Authored per-axis configuration for periodic harmonic wave camera shakes.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraWaveAxisConfig
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wave")
	bool bEnabled = false;

	/** Peak amplitude for this axis (cm for location, degrees for rotation/FOV). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wave", meta = (EditCondition = "bEnabled"))
	float Amplitude = 1.f;

	/** Oscillation frequency in cycles per second (Hz). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wave", meta = (EditCondition = "bEnabled", ClampMin = "0.0"))
	float Frequency = 1.f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wave", meta = (EditCondition = "bEnabled"))
	EComposableCameraWaveInitialPhase InitialPhase = EComposableCameraWaveInitialPhase::Zero;

	/** Phase offset in degrees added when InitialPhase != Random (or explicitly authored). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Wave", meta = (EditCondition = "bEnabled && InitialPhase != EComposableCameraWaveInitialPhase::Random"))
	float PhaseOffsetDegrees = 0.f;
};

namespace ComposableCameraSystem::Noise
{
	/**
	 * Zero-allocation, Arena-embeddable multi-octave 1D smooth value/Perlin noise generator.
	 *
	 * - Supports up to 4 octaves with configurable Lacunarity and Persistence.
	 * - Preserves relative interval phase on dynamic SetFrequency() changes so driving frequency
	 *   from live gameplay pins (vehicle speed, stamina, sprint ratio) never causes position pops.
	 * - Supports both deterministic SplitMix32 lattice hashing (reproducible across Sequencer scrubs
	 *   and unit tests) and local PCG-seeded runtime randomness (zero global RNG lock/state).
	 */
	struct COMPOSABLECAMERASYSTEM_API FPerlinNoise1D
	{
	public:
		static constexpr int32 MaxOctaves = 4;

		void Initialize(
			float InBaseFrequency,
			int32 InNumOctaves,
			float InLacunarity,
			float InPersistence,
			uint32 InSeed,
			bool bInDeterministic);

		/** Update tuning parameters mid-flight while preserving per-octave interval phase continuity. */
		void UpdateParameters(
			float InBaseFrequency,
			int32 InNumOctaves,
			float InLacunarity,
			float InPersistence);

		/** Advance by DeltaTime and return a normalized multi-octave sample in approximately [-1, 1]. */
		float GenerateNormalized(float DeltaTime);

	private:
		struct FOctaveState
		{
			float Frequency = 1.f;
			float PhaseFraction = 0.f;
			uint32 LatticeIndex = 0;
			float PrevSample = 0.f;
			float NextSample = 0.f;
		};

		float SampleEndpoint(int32 OctaveIndex, uint32 LatticeIndex);

		FOctaveState Octaves[MaxOctaves];
		float BaseFrequency = 1.f;
		float Lacunarity = 2.f;
		float Persistence = 0.5f;
		int32 NumOctaves = 1;
		uint32 BaseSeed = 0u;
		uint32 RngState = 0x853C49E6u;
		bool bDeterministic = false;
		bool bInitialized = false;
	};

	/**
	 * Zero-allocation, Arena-embeddable 1D periodic waveform oscillator with phase-continuous frequency modulation.
	 */
	struct COMPOSABLECAMERASYSTEM_API FWaveOscillator1D
	{
	public:
		void Initialize(
			EComposableCameraWaveInitialPhase PhaseMode,
			float PhaseOffsetDegrees,
			uint32 InSeed,
			bool bDeterministic);

		/** Advance phase by 2*PI * Frequency * DeltaTime and evaluate Waveform in [-1, 1]. */
		float AdvanceNormalized(
			float DeltaTime,
			float Frequency,
			EComposableCameraNoiseWaveform Waveform);

	private:
		double PhaseRadians = 0.0;
	};

	/**
	 * Resolve external amplitude multiplier from an owning FComposableCameraEvaluator (returns 1.0f when standalone).
	 */
	COMPOSABLECAMERASYSTEM_API float ResolveExternalAmplitudeScale(const FComposableCameraEvaluator* OwningEvaluator);

	/**
	 * Apply location (cm), rotation (deg), and optional FOV (deg) offsets onto InOutPose in the requested PlaySpace,
	 * honoring any external PlaySpace override pushed onto OwningEvaluator (e.g. bOrientTowardsEpicenter world shakes).
	 */
	COMPOSABLECAMERASYSTEM_API void ApplySpatialOffsetToPose(
		FComposableCameraPose& InOutPose,
		const FVector& LocationOffset,
		const FRotator& RotationOffset,
		float FOVOffset,
		bool bApplyFOV,
		EComposableCameraNoisePlaySpace PlaySpace,
		const FRotator& UserPlaySpaceRotation,
		const FComposableCameraEvaluator* OwningEvaluator);
}
