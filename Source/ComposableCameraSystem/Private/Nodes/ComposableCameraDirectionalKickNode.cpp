// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraDirectionalKickNode.h"

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraNodeEvaluator.h"

namespace
{
	/**
	 * Exact analytical 1D second-order homogeneous harmonic oscillator state (`x'' + 2*z*w*x' + w^2*x = 0`)
	 * returning normalized unit-peak response `x(t)` so kick amplitudes can be modulated cleanly.
	 */
	struct FUnitKickSpringState
	{
		double Displacement = 0.0;
		double Velocity = 0.0;

		static double ComputeImpulsePeakCalibrationVelocity(double Omega, double Zeta)
		{
			// Calibrate v(0) for x(0) = 0 so max_{t >= 0} x(t) == 1.0 analytically across under/critically/over-damped regimes!
			if (Omega <= UE_DOUBLE_SMALL_NUMBER)
			{
				return 0.0;
			}
			if (FMath::Abs(Zeta - 1.0) <= 1e-4)
			{
				// Critically damped: x(t) = v0 * t * exp(-w*t), peak at t = 1/w -> x_max = v0 / (w * e).
				return Omega * UE_DOUBLE_EULERS_NUMBER;
			}
			if (Zeta < 1.0)
			{
				// Underdamped: x(t) = (v0 / wd) * exp(-z*w*t) * sin(wd*t), first peak at wd*t = atan2(sqrt(1-z^2), z).
				const double SqrtTerm = FMath::Sqrt(1.0 - Zeta * Zeta);
				const double ThetaPeak = FMath::Atan2(SqrtTerm, Zeta);
				const double EnvelopeAtPeak = FMath::Exp(-(Zeta / SqrtTerm) * ThetaPeak) * SqrtTerm;
				return (EnvelopeAtPeak > UE_DOUBLE_SMALL_NUMBER) ? (Omega * SqrtTerm / EnvelopeAtPeak) : (Omega * UE_DOUBLE_EULERS_NUMBER);
			}

			// Overdamped (Zeta > 1): x(t) = (v0 / (2*w*s)) * (exp((-z+s)*w*t) - exp((-z-s)*w*t)), s = sqrt(z^2 - 1).
			const double S = FMath::Sqrt(Zeta * Zeta - 1.0);
			const double R1 = Zeta - S;
			const double R2 = Zeta + S;
			const double WtPeak = FMath::Loge(R2 / R1) / (2.0 * S);
			const double PeakPerUnitV0OverOmega = (FMath::Exp(-R1 * WtPeak) - FMath::Exp(-R2 * WtPeak)) / (2.0 * S);
			return (PeakPerUnitV0OverOmega > UE_DOUBLE_SMALL_NUMBER) ? (Omega / PeakPerUnitV0OverOmega) : (Omega * UE_DOUBLE_EULERS_NUMBER);
		}

		void Trigger(EComposableCameraKickExcitationMode Mode, float FrequencyHz, float DampingRatio)
		{
			const double SafeFreq = FMath::Max(0.1, static_cast<double>(FMath::IsFinite(FrequencyHz) ? FrequencyHz : 6.0f));
			const double SafeZeta = FMath::Max(0.05, static_cast<double>(FMath::IsFinite(DampingRatio) ? DampingRatio : 0.55f));
			const double Omega = UE_DOUBLE_TWO_PI * SafeFreq;

			if (Mode == EComposableCameraKickExcitationMode::InstantDisplacement)
			{
				Displacement = 1.0;
				Velocity = 0.0;
			}
			else
			{
				Displacement = 0.0;
				Velocity = ComputeImpulsePeakCalibrationVelocity(Omega, SafeZeta);
			}
		}

		double Step(float DeltaTime, float FrequencyHz, float DampingRatio)
		{
			const double Dt = FMath::IsFinite(DeltaTime) ? FMath::Max(0.0, static_cast<double>(DeltaTime)) : 0.0;
			if (Dt <= 0.0)
			{
				return Displacement;
			}

			const double SafeFreq = FMath::Max(0.1, static_cast<double>(FMath::IsFinite(FrequencyHz) ? FrequencyHz : 6.0f));
			const double Zeta = FMath::Max(0.05, static_cast<double>(FMath::IsFinite(DampingRatio) ? DampingRatio : 0.55f));
			const double Omega = UE_DOUBLE_TWO_PI * SafeFreq;

			const double X0 = Displacement;
			const double V0 = Velocity;

			if (FMath::Abs(Zeta - 1.0) <= 1e-4)
			{
				// Exact critically damped step
				const double ExpTerm = FMath::Exp(-Omega * Dt);
				const double C1 = X0;
				const double C2 = V0 + Omega * X0;
				Displacement = (C1 + C2 * Dt) * ExpTerm;
				Velocity = (C2 - Omega * (C1 + C2 * Dt)) * ExpTerm;
			}
			else if (Zeta < 1.0)
			{
				// Exact underdamped step
				const double SqrtTerm = FMath::Sqrt(1.0 - Zeta * Zeta);
				const double OmegaD = Omega * SqrtTerm;
				const double ExpTerm = FMath::Exp(-Zeta * Omega * Dt);
				const double CosTerm = FMath::Cos(OmegaD * Dt);
				const double SinTerm = FMath::Sin(OmegaD * Dt);
				const double B = (V0 + Zeta * Omega * X0) / OmegaD;

				Displacement = ExpTerm * (X0 * CosTerm + B * SinTerm);
				Velocity = ExpTerm * ((B * OmegaD - Zeta * Omega * X0) * CosTerm - (X0 * OmegaD + Zeta * Omega * B) * SinTerm);
			}
			else
			{
				// Exact overdamped step
				const double S = FMath::Sqrt(Zeta * Zeta - 1.0);
				const double Lambda1 = -Omega * (Zeta - S);
				const double Lambda2 = -Omega * (Zeta + S);
				const double Denom = Lambda1 - Lambda2;
				const double C1 = (V0 - Lambda2 * X0) / Denom;
				const double C2 = (Lambda1 * X0 - V0) / Denom;
				const double E1 = FMath::Exp(Lambda1 * Dt);
				const double E2 = FMath::Exp(Lambda2 * Dt);

				Displacement = C1 * E1 + C2 * E2;
				Velocity = C1 * Lambda1 * E1 + C2 * Lambda2 * E2;
			}

			return Displacement;
		}
	};

	class FDirectionalKickNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraDirectionalKickNode>
	{
		TComposableCameraNodeInput<float> KickScaleIn;
		TComposableCameraNodeInput<FVector> KickTranslationIn;
		TComposableCameraNodeInput<FRotator> KickRotationIn;
		TComposableCameraNodeInput<float> KickFOVIn;
		TComposableCameraNodeEnumInput<EComposableCameraKickExcitationMode> ExcitationModeIn;
		TComposableCameraNodeInput<float> SpringFrequencyIn;
		TComposableCameraNodeInput<float> SpringDampingRatioIn;
		TComposableCameraNodeEnumInput<EComposableCameraNoisePlaySpace> PlaySpaceIn;
		TComposableCameraNodeInput<FRotator> UserPlaySpaceRotationIn;

		TComposableCameraNodeOutput<FVector> LocationOffsetOut;
		TComposableCameraNodeOutput<FRotator> RotationOffsetOut;
		TComposableCameraNodeOutput<float> FOVOffsetOut;
		TComposableCameraNodeOutput<float> NormalizedEnvelopeOut;

		FUnitKickSpringState Spring;
		bool bTriggeredOnFirstTick = false;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const UComposableCameraDirectionalKickNode* T = GetNodeTemplate();
			Binder.BindInput(TEXT("KickScale"), KickScaleIn, T->KickScale);
			Binder.BindInput(TEXT("KickTranslation"), KickTranslationIn, T->KickTranslation);
			Binder.BindInput(TEXT("KickRotation"), KickRotationIn, T->KickRotation);
			Binder.BindInput(TEXT("KickFOV"), KickFOVIn, T->KickFOV);
			Binder.BindEnumInput(TEXT("ExcitationMode"), ExcitationModeIn, T->ExcitationMode);
			Binder.BindInput(TEXT("SpringFrequency"), SpringFrequencyIn, T->SpringFrequency);
			Binder.BindInput(TEXT("SpringDampingRatio"), SpringDampingRatioIn, T->SpringDampingRatio);
			Binder.BindEnumInput(TEXT("PlaySpace"), PlaySpaceIn, T->PlaySpace);
			Binder.BindInput(TEXT("UserPlaySpaceRotation"), UserPlaySpaceRotationIn, T->UserPlaySpaceRotation);

			Binder.BindOutput(TEXT("LocationOffset"), LocationOffsetOut);
			Binder.BindOutput(TEXT("RotationOffset"), RotationOffsetOut);
			Binder.BindOutput(TEXT("FOVOffset"), FOVOffsetOut);
			Binder.BindOutput(TEXT("NormalizedIntensity"), NormalizedEnvelopeOut);
		}

		virtual void OnInitialize() override
		{
			Spring = FUnitKickSpringState{};
			bTriggeredOnFirstTick = false;
		}

		virtual void OnFirstTick() override
		{
			const FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			Spring.Trigger(
				ExcitationModeIn.Get(DB),
				SpringFrequencyIn.Get(DB),
				SpringDampingRatioIn.Get(DB));
			bTriggeredOnFirstTick = true;
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& /*CurrentPose*/, FComposableCameraPose& OutPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FComposableCameraEvaluator* Eval = GetOwningEvaluator();

			if (!bTriggeredOnFirstTick)
			{
				OnFirstTick();
			}

			const float UnitResponse = static_cast<float>(Spring.Step(
				DeltaTime,
				SpringFrequencyIn.Get(DB),
				SpringDampingRatioIn.Get(DB)));

			const float ExternalScale = ComposableCameraSystem::Noise::ResolveExternalAmplitudeScale(Eval);
			const float RawKickScale = KickScaleIn.Get(DB);
			const float EffectiveScale = (FMath::IsFinite(RawKickScale) ? RawKickScale : 0.f) * ExternalScale * UnitResponse;

			const FVector LocOffset = KickTranslationIn.Get(DB) * static_cast<double>(EffectiveScale);
			const FRotator BaseRot = KickRotationIn.Get(DB);
			const FRotator RotOffset(
				BaseRot.Pitch * static_cast<double>(EffectiveScale),
				BaseRot.Yaw * static_cast<double>(EffectiveScale),
				BaseRot.Roll * static_cast<double>(EffectiveScale));
			const float BaseFOV = KickFOVIn.Get(DB);
			const float FOVOffset = (FMath::IsFinite(BaseFOV) ? BaseFOV : 0.f) * EffectiveScale;
			const bool bApplyFOV = !FMath::IsNearlyZero(FOVOffset);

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
			NormalizedEnvelopeOut.Write(DB, FMath::Abs(EffectiveScale));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraDirectionalKickNode, FDirectionalKickNodeEvaluator)

UComposableCameraDirectionalKickNode::UComposableCameraDirectionalKickNode()
{
	PaletteCategory = TEXT("Noise & Shake");
}

void UComposableCameraDirectionalKickNode::OnTickNode_Implementation(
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

void UComposableCameraDirectionalKickNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("KickScale");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "KickScale", "Kick Scale");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = FString::SanitizeFloat(KickScale);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("KickTranslation");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "KickTranslation", "Kick Translation");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = KickTranslation.ToString();
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("KickRotation");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "KickRotation", "Kick Rotation");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Rotator;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = KickRotation.ToString();
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("KickFOV");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "KickFOV", "Kick FOV");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(KickFOV);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("ExcitationMode");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "ExcitationMode", "Excitation Mode");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraKickExcitationMode>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(ExcitationMode)) : FString();
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("SpringFrequency");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "SpringFrequency", "Spring Frequency");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(SpringFrequency);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("SpringDampingRatio");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "SpringDampingRatio", "Spring Damping Ratio");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(SpringDampingRatio);
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PlaySpace");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "PlaySpace", "Play Space");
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
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "UserPlaySpaceRot", "User Play Space Rotation");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Rotator;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = UserPlaySpaceRotation.ToString();
		OutPins.Add(Pin);
	}

	// Outputs
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("LocationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "LocOut", "Location Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("RotationOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "RotOut", "Rotation Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Rotator;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FOVOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "FOVOut", "FOV Offset");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		OutPins.Add(Pin);
	}
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("NormalizedIntensity");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraDirectionalKickNode", "NormOut", "Normalized Intensity");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Float;
		OutPins.Add(Pin);
	}
}
