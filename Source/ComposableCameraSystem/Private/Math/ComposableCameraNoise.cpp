// Copyright 2026 Sulley. All Rights Reserved.

#include "Math/ComposableCameraNoise.h"

#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraEvaluator.h"

namespace ComposableCameraSystem::Noise
{
	namespace
	{
		FORCEINLINE uint32 SplitMix32(uint32 Value)
		{
			Value += 0x9E3779B9u;
			Value = (Value ^ (Value >> 16)) * 0x85EBCA6Bu;
			Value = (Value ^ (Value >> 13)) * 0xC2B2AE35u;
			return Value ^ (Value >> 16);
		}

		FORCEINLINE float HashToSignedUnitFloat(uint32 Hash)
		{
			// Map upper 24 bits uniformly into [-1.0f, 1.0f].
			const float Unit01 = static_cast<float>(Hash >> 8) * (1.0f / 16777215.0f);
			return Unit01 * 2.0f - 1.0f;
		}

		FORCEINLINE float QuinticSmoothStep(float T)
		{
			const float Clamped = FMath::Clamp(T, 0.0f, 1.0f);
			return Clamped * Clamped * Clamped * (Clamped * (Clamped * 6.0f - 15.0f) + 10.0f);
		}

		FORCEINLINE uint32 DrawRuntimeEntropySeed(uint32 Salt)
		{
			const uint64 Cycles = FPlatformTime::Cycles64();
			return SplitMix32(static_cast<uint32>(Cycles ^ (Cycles >> 32)) ^ Salt ^ static_cast<uint32>(FMath::Rand()));
		}
	}

	// -----------------------------------------------------------------------
	// FPerlinNoise1D
	// -----------------------------------------------------------------------

	float FPerlinNoise1D::SampleEndpoint(int32 OctaveIndex, uint32 LatticeIndex)
	{
		if (bDeterministic)
		{
			const uint32 Key = SplitMix32(BaseSeed ^ (static_cast<uint32>(OctaveIndex) * 0x27D4EB2Du) ^ LatticeIndex);
			return HashToSignedUnitFloat(Key);
		}

		RngState = SplitMix32(RngState + (static_cast<uint32>(OctaveIndex) * 0x165667B1u));
		return HashToSignedUnitFloat(RngState);
	}

	void FPerlinNoise1D::Initialize(
		float InBaseFrequency,
		int32 InNumOctaves,
		float InLacunarity,
		float InPersistence,
		uint32 InSeed,
		bool bInDeterministic)
	{
		bDeterministic = bInDeterministic;
		BaseSeed = bDeterministic ? SplitMix32(InSeed) : DrawRuntimeEntropySeed(InSeed);
		RngState = BaseSeed;

		BaseFrequency = FMath::Max(0.0f, FMath::IsFinite(InBaseFrequency) ? InBaseFrequency : 0.0f);
		NumOctaves = FMath::Clamp(InNumOctaves, 1, MaxOctaves);
		Lacunarity = FMath::Max(1.0f, FMath::IsFinite(InLacunarity) ? InLacunarity : 2.0f);
		Persistence = FMath::Clamp(FMath::IsFinite(InPersistence) ? InPersistence : 0.5f, 0.0f, 1.0f);

		float OctaveFreq = BaseFrequency;
		for (int32 i = 0; i < MaxOctaves; ++i)
		{
			FOctaveState& Oct = Octaves[i];
			Oct.Frequency = OctaveFreq;
			Oct.LatticeIndex = 0u;
			Oct.PhaseFraction = bDeterministic
				? FMath::Abs(HashToSignedUnitFloat(SplitMix32(BaseSeed ^ (static_cast<uint32>(i) * 0x9E3779B1u)))) * 0.5f
				: FMath::Abs(HashToSignedUnitFloat(SplitMix32(RngState + static_cast<uint32>(i) * 17u)));
			Oct.PrevSample = SampleEndpoint(i, 0u);
			Oct.NextSample = SampleEndpoint(i, 1u);
			OctaveFreq *= Lacunarity;
		}

		bInitialized = true;
	}

	void FPerlinNoise1D::UpdateParameters(
		float InBaseFrequency,
		int32 InNumOctaves,
		float InLacunarity,
		float InPersistence)
	{
		if (!bInitialized)
		{
			Initialize(InBaseFrequency, InNumOctaves, InLacunarity, InPersistence, BaseSeed, bDeterministic);
			return;
		}

		const float SafeFreq = FMath::Max(0.0f, FMath::IsFinite(InBaseFrequency) ? InBaseFrequency : 0.0f);
		const int32 ClampedOctaves = FMath::Clamp(InNumOctaves, 1, MaxOctaves);
		const float SafeLacunarity = FMath::Max(1.0f, FMath::IsFinite(InLacunarity) ? InLacunarity : 2.0f);
		const float SafePersistence = FMath::Clamp(FMath::IsFinite(InPersistence) ? InPersistence : 0.5f, 0.0f, 1.0f);

		BaseFrequency = SafeFreq;
		NumOctaves = ClampedOctaves;
		Lacunarity = SafeLacunarity;
		Persistence = SafePersistence;

		// Preserve each octave's PhaseFraction in [0, 1) directly so changing frequency
		// mid-shake never produces a spatial discontinuity.
		float OctaveFreq = BaseFrequency;
		for (int32 i = 0; i < MaxOctaves; ++i)
		{
			// Extreme BaseFrequency * Lacunarity^n can overflow to +Inf; an infinite frequency turns
			// PhaseFraction into NaN permanently (and FloorToInt(NaN) is UB). Clamp to finite range.
			if (!FMath::IsFinite(OctaveFreq))
			{
				OctaveFreq = TNumericLimits<float>::Max() * 0.5f;
			}
			Octaves[i].Frequency = FMath::Min(OctaveFreq, 1.0e6f);
			if (!FMath::IsFinite(Octaves[i].PhaseFraction))
			{
				Octaves[i].PhaseFraction = 0.0f;
			}
			OctaveFreq = FMath::Min(OctaveFreq * Lacunarity, 1.0e6f);
		}
	}

	float FPerlinNoise1D::GenerateNormalized(float DeltaTime)
	{
		if (!bInitialized)
		{
			Initialize(1.0f, 1, 2.0f, 0.5f, 0u, false);
		}

		const float SafeDt = FMath::IsFinite(DeltaTime) ? FMath::Max(0.0f, DeltaTime) : 0.0f;
		if (BaseFrequency <= UE_KINDA_SMALL_NUMBER)
		{
			return 0.0f;
		}

		float TotalValue = 0.0f;
		float AmplitudeSum = 0.0f;
		float OctaveAmp = 1.0f;

		for (int32 i = 0; i < NumOctaves; ++i)
		{
			FOctaveState& Oct = Octaves[i];
			const float PhaseAdvance = SafeDt * Oct.Frequency;
			const float NewPhase = Oct.PhaseFraction + PhaseAdvance;
			if (!FMath::IsFinite(NewPhase) || NewPhase >= static_cast<float>(MAX_int32))
			{
				Oct.PhaseFraction = 0.0f;
				continue;
			}
			const uint32 CrossedIntervals = static_cast<uint32>(FMath::Max(0, FMath::FloorToInt(NewPhase)));

			if (CrossedIntervals > 0u)
			{
				Oct.LatticeIndex += CrossedIntervals;
				if (CrossedIntervals == 1u)
				{
					Oct.PrevSample = Oct.NextSample;
					Oct.NextSample = SampleEndpoint(i, Oct.LatticeIndex + 1u);
				}
				else
				{
					Oct.PrevSample = SampleEndpoint(i, Oct.LatticeIndex);
					Oct.NextSample = SampleEndpoint(i, Oct.LatticeIndex + 1u);
				}
			}

			Oct.PhaseFraction = NewPhase - FMath::FloorToFloat(NewPhase);
			const float Alpha = QuinticSmoothStep(Oct.PhaseFraction);
			TotalValue += OctaveAmp * FMath::Lerp(Oct.PrevSample, Oct.NextSample, Alpha);
			AmplitudeSum += OctaveAmp;
			OctaveAmp *= Persistence;
		}

		return (AmplitudeSum > UE_KINDA_SMALL_NUMBER) ? (TotalValue / AmplitudeSum) : 0.0f;
	}

	// -----------------------------------------------------------------------
	// FWaveOscillator1D
	// -----------------------------------------------------------------------

	void FWaveOscillator1D::Initialize(
		EComposableCameraWaveInitialPhase PhaseMode,
		float PhaseOffsetDegrees,
		uint32 InSeed,
		bool bDeterministic)
	{
		switch (PhaseMode)
		{
		case EComposableCameraWaveInitialPhase::Random:
		{
			const uint32 Hash = bDeterministic ? SplitMix32(InSeed) : DrawRuntimeEntropySeed(InSeed);
			const double Unit01 = static_cast<double>(Hash >> 8) * (1.0 / 16777215.0);
			PhaseRadians = Unit01 * UE_DOUBLE_TWO_PI;
			break;
		}
		case EComposableCameraWaveInitialPhase::Zero:
		case EComposableCameraWaveInitialPhase::CustomDegrees:
		default:
			PhaseRadians = FMath::DegreesToRadians(static_cast<double>(
				FMath::IsFinite(PhaseOffsetDegrees) ? PhaseOffsetDegrees : 0.0f));
			PhaseRadians = FMath::Fmod(PhaseRadians, UE_DOUBLE_TWO_PI);
			if (PhaseRadians < 0.0)
			{
				PhaseRadians += UE_DOUBLE_TWO_PI;
			}
			break;
		}
	}

	float FWaveOscillator1D::AdvanceNormalized(
		float DeltaTime,
		float Frequency,
		EComposableCameraNoiseWaveform Waveform)
	{
		const double SafeDt = FMath::IsFinite(DeltaTime) ? FMath::Max(0.0, static_cast<double>(DeltaTime)) : 0.0;
		const double SafeFreq = FMath::IsFinite(Frequency) ? FMath::Max(0.0, static_cast<double>(Frequency)) : 0.0;

		PhaseRadians = FMath::Fmod(PhaseRadians + UE_DOUBLE_TWO_PI * SafeFreq * SafeDt, UE_DOUBLE_TWO_PI);
		if (PhaseRadians < 0.0)
		{
			PhaseRadians += UE_DOUBLE_TWO_PI;
		}

		switch (Waveform)
		{
		case EComposableCameraNoiseWaveform::Sine:
			return static_cast<float>(FMath::Sin(PhaseRadians));

		case EComposableCameraNoiseWaveform::Triangle:
		{
			// Sin-aligned triangle wave: 0 at phase 0, +1 at pi/2, 0 at pi, -1 at 3pi/2.
			const double Unit = PhaseRadians / UE_DOUBLE_TWO_PI;
			if (Unit < 0.25)
			{
				return static_cast<float>(Unit * 4.0);
			}
			if (Unit < 0.75)
			{
				return static_cast<float>(2.0 - Unit * 4.0);
			}
			return static_cast<float>(Unit * 4.0 - 4.0);
		}

		case EComposableCameraNoiseWaveform::Sawtooth:
		{
			const double Unit = PhaseRadians / UE_DOUBLE_TWO_PI;
			return static_cast<float>(2.0 * Unit - 1.0);
		}

		case EComposableCameraNoiseWaveform::Square:
			return (PhaseRadians < UE_DOUBLE_PI) ? 1.0f : -1.0f;

		default:
			return static_cast<float>(FMath::Sin(PhaseRadians));
		}
	}

	// -----------------------------------------------------------------------
	// Spatial Application Helpers
	// -----------------------------------------------------------------------

	float ResolveExternalAmplitudeScale(const FComposableCameraEvaluator* OwningEvaluator)
	{
		if (!OwningEvaluator)
		{
			return 1.0f;
		}
		const float Raw = OwningEvaluator->ExternalAmplitudeScale;
		return FMath::IsFinite(Raw) ? FMath::Max(0.0f, Raw) : 1.0f;
	}

	void ApplySpatialOffsetToPose(
		FComposableCameraPose& InOutPose,
		const FVector& LocationOffset,
		const FRotator& RotationOffset,
		float FOVOffset,
		bool bApplyFOV,
		EComposableCameraNoisePlaySpace PlaySpace,
		const FRotator& UserPlaySpaceRotation,
		const FComposableCameraEvaluator* OwningEvaluator)
	{
		EComposableCameraNoisePlaySpace EffectiveSpace = PlaySpace;
		FRotator EffectiveUserRot = UserPlaySpaceRotation;
		if (OwningEvaluator && OwningEvaluator->bHasExternalPlaySpaceOverride)
		{
			EffectiveSpace = EComposableCameraNoisePlaySpace::UserDefined;
			EffectiveUserRot = OwningEvaluator->ExternalPlaySpaceRotation;
		}

		if (!LocationOffset.ContainsNaN() && !LocationOffset.IsNearlyZero(UE_KINDA_SMALL_NUMBER))
		{
			switch (EffectiveSpace)
			{
			case EComposableCameraNoisePlaySpace::CameraLocal:
				InOutPose.Position += InOutPose.Rotation.RotateVector(LocationOffset);
				break;
			case EComposableCameraNoisePlaySpace::World:
				InOutPose.Position += LocationOffset;
				break;
			case EComposableCameraNoisePlaySpace::UserDefined:
				InOutPose.Position += EffectiveUserRot.RotateVector(LocationOffset);
				break;
			}
		}

		if (!RotationOffset.ContainsNaN() && !RotationOffset.IsNearlyZero(UE_KINDA_SMALL_NUMBER))
		{
			const FQuat CamQuat = InOutPose.Rotation.Quaternion();
			const FQuat DeltaQuat = RotationOffset.Quaternion();

			switch (EffectiveSpace)
			{
			case EComposableCameraNoisePlaySpace::CameraLocal:
				InOutPose.Rotation = (CamQuat * DeltaQuat).Rotator();
				break;
			case EComposableCameraNoisePlaySpace::World:
				InOutPose.Rotation = (DeltaQuat * CamQuat).Rotator();
				break;
			case EComposableCameraNoisePlaySpace::UserDefined:
			{
				// Conjugate DeltaQuat from UserDefined basis into World space, then pre-multiply CamQuat
				// so blast-aligned shakes tilt the camera along the blast wave regardless of look direction.
				const FQuat UserQuat = EffectiveUserRot.Quaternion();
				const FQuat WorldDelta = UserQuat * DeltaQuat * UserQuat.Inverse();
				InOutPose.Rotation = (WorldDelta * CamQuat).Rotator();
				break;
			}
			}
		}

		if (bApplyFOV && FMath::IsFinite(FOVOffset) && FMath::Abs(FOVOffset) > UE_KINDA_SMALL_NUMBER)
		{
			const double NewFOV = FMath::Clamp(
				InOutPose.GetEffectiveFieldOfView() + static_cast<double>(FOVOffset),
				1.0,
				175.0);
			InOutPose.SetFieldOfViewDegrees(NewFOV);
		}
	}
}
