// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPerlinNoiseNode.h"

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraNodeEvaluator.h"

namespace
{
	FString ExportPerlinAxisDefault(const FComposableCameraPerlinAxisConfig& Config)
	{
		FString Out;
		const FComposableCameraPerlinAxisConfig DefaultCfg;
		FComposableCameraPerlinAxisConfig::StaticStruct()->ExportText(
			Out, &Config, &DefaultCfg, nullptr, PPF_None, nullptr);
		return Out;
	}

	class FPerlinNoiseNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraPerlinNoiseNode>
	{
		static constexpr int32 NumChannels = 7;

		TComposableCameraNodeInput<float> AmplitudeMultiplierIn;
		TComposableCameraNodeInput<float> FrequencyMultiplierIn;
		TComposableCameraNodeInput<int32> OctavesIn;
		TComposableCameraNodeInput<float> LacunarityIn;
		TComposableCameraNodeInput<float> PersistenceIn;
		TComposableCameraNodeEnumInput<EComposableCameraNoisePlaySpace> PlaySpaceIn;
		TComposableCameraNodeInput<FRotator> UserPlaySpaceRotationIn;

		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> LocXIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> LocYIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> LocZIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> RotPitchIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> RotYawIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> RotRollIn;
		TComposableCameraNodeStructInput<FComposableCameraPerlinAxisConfig> FOVIn;

		TComposableCameraNodeOutput<FVector> LocationOffsetOut;
		TComposableCameraNodeOutput<FRotator> RotationOffsetOut;
		TComposableCameraNodeOutput<float> FOVOffsetOut;
		TComposableCameraNodeOutput<float> NormalizedIntensityOut;

		ComposableCameraSystem::Noise::FPerlinNoise1D Generators[NumChannels];

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const UComposableCameraPerlinNoiseNode* T = GetNodeTemplate();
			Binder.BindInput(TEXT("AmplitudeMultiplier"), AmplitudeMultiplierIn, T->AmplitudeMultiplier);
			Binder.BindInput(TEXT("FrequencyMultiplier"), FrequencyMultiplierIn, T->FrequencyMultiplier);
			Binder.BindInput(TEXT("Octaves"), OctavesIn, T->Octaves);
			Binder.BindInput(TEXT("Lacunarity"), LacunarityIn, T->Lacunarity);
			Binder.BindInput(TEXT("Persistence"), PersistenceIn, T->Persistence);
			Binder.BindEnumInput(TEXT("PlaySpace"), PlaySpaceIn, T->PlaySpace);
			Binder.BindInput(TEXT("UserPlaySpaceRotation"), UserPlaySpaceRotationIn, T->UserPlaySpaceRotation);

			Binder.BindStructInput(TEXT("LocationX"), LocXIn, &T->LocationX);
			Binder.BindStructInput(TEXT("LocationY"), LocYIn, &T->LocationY);
			Binder.BindStructInput(TEXT("LocationZ"), LocZIn, &T->LocationZ);
			Binder.BindStructInput(TEXT("RotationPitch"), RotPitchIn, &T->RotationPitch);
			Binder.BindStructInput(TEXT("RotationYaw"), RotYawIn, &T->RotationYaw);
			Binder.BindStructInput(TEXT("RotationRoll"), RotRollIn, &T->RotationRoll);
			Binder.BindStructInput(TEXT("FOV"), FOVIn, &T->FOV);

			Binder.BindOutput(TEXT("LocationOffset"), LocationOffsetOut);
			Binder.BindOutput(TEXT("RotationOffset"), RotationOffsetOut);
			Binder.BindOutput(TEXT("FOVOffset"), FOVOffsetOut);
			Binder.BindOutput(TEXT("NormalizedIntensity"), NormalizedIntensityOut);
		}

		virtual void OnInitialize() override
		{
			const UComposableCameraPerlinNoiseNode* T = GetNodeTemplate();
			const FComposableCameraRuntimeDataBlock* DB = GetDataBlock();

			const float FreqMult = FMath::Max(0.f, FrequencyMultiplierIn.Get(DB));
			const int32 NumOctaves = FMath::Clamp(OctavesIn.Get(DB), 1, ComposableCameraSystem::Noise::FPerlinNoise1D::MaxOctaves);
			const float Lac = FMath::Max(1.f, LacunarityIn.Get(DB));
			const float Pers = FMath::Clamp(PersistenceIn.Get(DB), 0.f, 1.f);
			const uint32 BaseSeed = static_cast<uint32>(T->Seed);
			const bool bDet = T->bDeterministicSeed;

			FComposableCameraPerlinAxisConfig Scratch;
			const float BaseFreqs[NumChannels] = {
				LocXIn.GetRef(DB, Scratch).Frequency,
				LocYIn.GetRef(DB, Scratch).Frequency,
				LocZIn.GetRef(DB, Scratch).Frequency,
				RotPitchIn.GetRef(DB, Scratch).Frequency,
				RotYawIn.GetRef(DB, Scratch).Frequency,
				RotRollIn.GetRef(DB, Scratch).Frequency,
				FOVIn.GetRef(DB, Scratch).Frequency
			};

			for (int32 i = 0; i < NumChannels; ++i)
			{
				// Give each channel a distinct prime-salted seed so X/Y/Z and Pitch/Yaw/Roll are uncorrelated.
				const uint32 ChannelSeed = BaseSeed ^ (static_cast<uint32>(i + 1) * 0x9E3779B1u);
				Generators[i].Initialize(BaseFreqs[i] * FreqMult, NumOctaves, Lac, Pers, ChannelSeed, bDet);
			}
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& /*CurrentPose*/, FComposableCameraPose& OutPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FComposableCameraEvaluator* Eval = GetOwningEvaluator();

			const float ExternalScale = ComposableCameraSystem::Noise::ResolveExternalAmplitudeScale(Eval);
			const float RawAmpMult = AmplitudeMultiplierIn.Get(DB);
			const float EffectiveAmpMult = (FMath::IsFinite(RawAmpMult) ? RawAmpMult : 0.f) * ExternalScale;

			const float RawFreqMult = FrequencyMultiplierIn.Get(DB);
			const float EffectiveFreqMult = FMath::IsFinite(RawFreqMult) ? FMath::Max(0.f, RawFreqMult) : 0.f;
			const int32 NumOctaves = FMath::Clamp(OctavesIn.Get(DB), 1, ComposableCameraSystem::Noise::FPerlinNoise1D::MaxOctaves);
			const float Lac = FMath::Max(1.f, LacunarityIn.Get(DB));
			const float Pers = FMath::Clamp(PersistenceIn.Get(DB), 0.f, 1.f);

			FComposableCameraPerlinAxisConfig Scratch[NumChannels];
			const FComposableCameraPerlinAxisConfig* Configs[NumChannels] = {
				&LocXIn.GetRef(DB, Scratch[0]),
				&LocYIn.GetRef(DB, Scratch[1]),
				&LocZIn.GetRef(DB, Scratch[2]),
				&RotPitchIn.GetRef(DB, Scratch[3]),
				&RotYawIn.GetRef(DB, Scratch[4]),
				&RotRollIn.GetRef(DB, Scratch[5]),
				&FOVIn.GetRef(DB, Scratch[6])
			};

			float Samples[NumChannels] = {};
			float PeakNorm = 0.f;
			for (int32 i = 0; i < NumChannels; ++i)
			{
				const FComposableCameraPerlinAxisConfig& Cfg = *Configs[i];
				if (!Cfg.bEnabled || FMath::IsNearlyZero(Cfg.Amplitude))
				{
					continue;
				}
				Generators[i].UpdateParameters(Cfg.Frequency * EffectiveFreqMult, NumOctaves, Lac, Pers);
				const float NormSample = Generators[i].GenerateNormalized(DeltaTime);
				Samples[i] = NormSample * Cfg.Amplitude * EffectiveAmpMult;
				PeakNorm = FMath::Max(PeakNorm, FMath::Abs(NormSample) * FMath::Abs(EffectiveAmpMult));
			}

			const FVector LocOffset(Samples[0], Samples[1], Samples[2]);
			const FRotator RotOffset(Samples[3], Samples[4], Samples[5]);
			const float FOVOffset = Samples[6];
			const bool bApplyFOV = Configs[6]->bEnabled && !FMath::IsNearlyZero(FOVOffset);

			ComposableCameraSystem::Noise::ApplySpatialOffsetToPose(
				OutPose,
				LocOffset,
				RotOffset,
				FOVOffset,
				bApplyFOV,
				PlaySpaceIn.Get(DB),
				UserPlaySpaceRotationIn.Get(DB),
				Eval);

			LocationOffsetOut.Write(DB, LocOffset);
			RotationOffsetOut.Write(DB, RotOffset);
			FOVOffsetOut.Write(DB, FOVOffset);
			NormalizedIntensityOut.Write(DB, PeakNorm);
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraPerlinNoiseNode, FPerlinNoiseNodeEvaluator)

UComposableCameraPerlinNoiseNode::UComposableCameraPerlinNoiseNode()
{
	PaletteCategory = TEXT("Noise & Shake");

	RotationPitch.bEnabled = true;
	RotationPitch.Amplitude = 0.5f;
	RotationPitch.Frequency = 6.0f;

	RotationYaw.bEnabled = true;
	RotationYaw.Amplitude = 0.4f;
	RotationYaw.Frequency = 5.0f;

	RotationRoll.bEnabled = true;
	RotationRoll.Amplitude = 0.25f;
	RotationRoll.Frequency = 4.5f;
}

void UComposableCameraPerlinNoiseNode::OnTickNode_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	if (FComposableCameraNodeEvaluator* Eval = EnsureStandaloneNodeEvaluator())
	{
		Eval->BindPins();
		Eval->Tick(DeltaTime, CurrentCameraPose, OutCameraPose);
	}
}

void UComposableCameraPerlinNoiseNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	auto AddAxisStructPin = [&OutPins](FName Name, const FText& Label, const FComposableCameraPerlinAxisConfig& Value)
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = Name;
		Pin.DisplayName = Label;
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Struct;
		Pin.StructType = FComposableCameraPerlinAxisConfig::StaticStruct();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = ExportPerlinAxisDefault(Value);
		OutPins.Add(Pin);
	};

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("AmplitudeMultiplier");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "AmpMult", "Amplitude Multiplier");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = FString::SanitizeFloat(AmplitudeMultiplier);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "AmpMultTip", "Global multiplier scaling all enabled noise channel amplitudes.");
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FrequencyMultiplier");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "FreqMult", "Frequency Multiplier");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = FString::SanitizeFloat(FrequencyMultiplier);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "FreqMultTip", "Phase-continuous global multiplier scaling all enabled channel frequencies.");
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Octaves");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "Octaves", "Octaves");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Int32;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::FromInt(Octaves);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Lacunarity");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "Lacunarity", "Lacunarity");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Lacunarity);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Persistence");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "Persistence", "Persistence");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Persistence);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PlaySpace");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "PlaySpace", "Play Space");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraNoisePlaySpace>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(PlaySpace)) : FString();
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("UserPlaySpaceRotation");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "UserPlaySpaceRot", "User Play Space Rotation");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Rotator;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = UserPlaySpaceRotation.ToString();
		OutPins.Add(Pin);
	}

	AddAxisStructPin(TEXT("LocationX"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "LocX", "Location X"), LocationX);
	AddAxisStructPin(TEXT("LocationY"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "LocY", "Location Y"), LocationY);
	AddAxisStructPin(TEXT("LocationZ"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "LocZ", "Location Z"), LocationZ);
	AddAxisStructPin(TEXT("RotationPitch"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "RotP", "Rotation Pitch"), RotationPitch);
	AddAxisStructPin(TEXT("RotationYaw"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "RotY", "Rotation Yaw"), RotationYaw);
	AddAxisStructPin(TEXT("RotationRoll"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "RotR", "Rotation Roll"), RotationRoll);
	AddAxisStructPin(TEXT("FOV"), NSLOCTEXT("ComposableCameraPerlinNoiseNode", "FOV", "FOV"), FOV);

	// Outputs
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("LocationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "LocOut", "Location Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "LocOutTip", "Generated local-frame positional noise offset (cm) before PlaySpace rotation.");
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("RotationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "RotOut", "Rotation Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Rotator;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "RotOutTip", "Generated local-frame rotational noise offset (degrees).");
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FOVOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "FOVOut", "FOV Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("NormalizedIntensity");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "NormOut", "Normalized Intensity");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPerlinNoiseNode", "NormOutTip", "Instantaneous peak normalized noise intensity (>= 0), suitable for driving PostProcess effects.");
		OutPins.Add(Pin);
	}
}
