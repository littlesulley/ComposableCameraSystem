// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraWaveShakeNode.h"

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraNodeEvaluator.h"

namespace
{
	FString ExportWaveAxisDefault(const FComposableCameraWaveAxisConfig& Config)
	{
		FString Out;
		const FComposableCameraWaveAxisConfig DefaultCfg;
		FComposableCameraWaveAxisConfig::StaticStruct()->ExportText(
			Out, &Config, &DefaultCfg, nullptr, PPF_None, nullptr);
		return Out;
	}

	class FWaveShakeNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraWaveShakeNode>
	{
		static constexpr int32 NumChannels = 7;

		TComposableCameraNodeInput<float> AmplitudeMultiplierIn;
		TComposableCameraNodeInput<float> FrequencyMultiplierIn;
		TComposableCameraNodeEnumInput<EComposableCameraNoiseWaveform> WaveformIn;
		TComposableCameraNodeEnumInput<EComposableCameraNoisePlaySpace> PlaySpaceIn;
		TComposableCameraNodeInput<FRotator> UserPlaySpaceRotationIn;

		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> LocXIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> LocYIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> LocZIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> RotPitchIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> RotYawIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> RotRollIn;
		TComposableCameraNodeStructInput<FComposableCameraWaveAxisConfig> FOVIn;

		TComposableCameraNodeOutput<FVector> LocationOffsetOut;
		TComposableCameraNodeOutput<FRotator> RotationOffsetOut;
		TComposableCameraNodeOutput<float> FOVOffsetOut;
		TComposableCameraNodeOutput<float> NormalizedIntensityOut;

		ComposableCameraSystem::Noise::FWaveOscillator1D Oscillators[NumChannels];

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const UComposableCameraWaveShakeNode* T = GetNodeTemplate();
			Binder.BindInput(TEXT("AmplitudeMultiplier"), AmplitudeMultiplierIn, T->AmplitudeMultiplier);
			Binder.BindInput(TEXT("FrequencyMultiplier"), FrequencyMultiplierIn, T->FrequencyMultiplier);
			Binder.BindEnumInput(TEXT("Waveform"), WaveformIn, T->Waveform);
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
			const UComposableCameraWaveShakeNode* T = GetNodeTemplate();
			const FComposableCameraRuntimeDataBlock* DB = GetDataBlock();

			const uint32 BaseSeed = static_cast<uint32>(T->Seed);
			const bool bDet = T->bDeterministicSeed;

			FComposableCameraWaveAxisConfig Scratch[NumChannels];
			const FComposableCameraWaveAxisConfig* Configs[NumChannels] = {
				&LocXIn.GetRef(DB, Scratch[0]),
				&LocYIn.GetRef(DB, Scratch[1]),
				&LocZIn.GetRef(DB, Scratch[2]),
				&RotPitchIn.GetRef(DB, Scratch[3]),
				&RotYawIn.GetRef(DB, Scratch[4]),
				&RotRollIn.GetRef(DB, Scratch[5]),
				&FOVIn.GetRef(DB, Scratch[6])
			};

			for (int32 i = 0; i < NumChannels; ++i)
			{
				const uint32 ChannelSeed = BaseSeed ^ (static_cast<uint32>(i + 1) * 0x85EBCA6Bu);
				Oscillators[i].Initialize(Configs[i]->InitialPhase, Configs[i]->PhaseOffsetDegrees, ChannelSeed, bDet);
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
			const EComposableCameraNoiseWaveform Wave = WaveformIn.Get(DB);

			FComposableCameraWaveAxisConfig Scratch[NumChannels];
			const FComposableCameraWaveAxisConfig* Configs[NumChannels] = {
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
				const FComposableCameraWaveAxisConfig& Cfg = *Configs[i];
				if (!Cfg.bEnabled || FMath::IsNearlyZero(Cfg.Amplitude))
				{
					continue;
				}
				const float NormSample = Oscillators[i].AdvanceNormalized(DeltaTime, Cfg.Frequency * EffectiveFreqMult, Wave);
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

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraWaveShakeNode, FWaveShakeNodeEvaluator)

UComposableCameraWaveShakeNode::UComposableCameraWaveShakeNode()
{
	PaletteCategory = TEXT("Noise & Shake");

	LocationZ.bEnabled = true;
	LocationZ.Amplitude = 2.0f;
	LocationZ.Frequency = 2.0f;

	RotationRoll.bEnabled = true;
	RotationRoll.Amplitude = 0.3f;
	RotationRoll.Frequency = 1.0f;
}

void UComposableCameraWaveShakeNode::OnTickNode_Implementation(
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

void UComposableCameraWaveShakeNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	auto AddAxisStructPin = [&OutPins](FName Name, const FText& Label, const FComposableCameraWaveAxisConfig& Value)
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = Name;
		Pin.DisplayName = Label;
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Struct;
		Pin.StructType = FComposableCameraWaveAxisConfig::StaticStruct();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = ExportWaveAxisDefault(Value);
		OutPins.Add(Pin);
	};

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("AmplitudeMultiplier");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "AmpMult", "Amplitude Multiplier");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = FString::SanitizeFloat(AmplitudeMultiplier);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FrequencyMultiplier");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "FreqMult", "Frequency Multiplier");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = FString::SanitizeFloat(FrequencyMultiplier);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Waveform");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "Waveform", "Waveform");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraNoiseWaveform>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(Waveform)) : FString();
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PlaySpace");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "PlaySpace", "Play Space");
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
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "UserPlaySpaceRot", "User Play Space Rotation");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Rotator;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = UserPlaySpaceRotation.ToString();
		OutPins.Add(Pin);
	}

	AddAxisStructPin(TEXT("LocationX"), NSLOCTEXT("ComposableCameraWaveShakeNode", "LocX", "Location X"), LocationX);
	AddAxisStructPin(TEXT("LocationY"), NSLOCTEXT("ComposableCameraWaveShakeNode", "LocY", "Location Y"), LocationY);
	AddAxisStructPin(TEXT("LocationZ"), NSLOCTEXT("ComposableCameraWaveShakeNode", "LocZ", "Location Z"), LocationZ);
	AddAxisStructPin(TEXT("RotationPitch"), NSLOCTEXT("ComposableCameraWaveShakeNode", "RotP", "Rotation Pitch"), RotationPitch);
	AddAxisStructPin(TEXT("RotationYaw"), NSLOCTEXT("ComposableCameraWaveShakeNode", "RotY", "Rotation Yaw"), RotationYaw);
	AddAxisStructPin(TEXT("RotationRoll"), NSLOCTEXT("ComposableCameraWaveShakeNode", "RotR", "Rotation Roll"), RotationRoll);
	AddAxisStructPin(TEXT("FOV"), NSLOCTEXT("ComposableCameraWaveShakeNode", "FOV", "FOV"), FOV);

	// Outputs
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("LocationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "LocOut", "Location Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("RotationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "RotOut", "Rotation Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Rotator;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FOVOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "FOVOut", "FOV Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("NormalizedIntensity");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraWaveShakeNode", "NormOut", "Normalized Intensity");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		OutPins.Add(Pin);
	}
}
