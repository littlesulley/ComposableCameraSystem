// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraFilmbackNode.h"

void UComposableCameraFilmbackNode::OnTickNode_Implementation(float DeltaTime,
                                                              const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// All declared input pins match top-level UPROPERTY FNames and are
	// auto-resolved by UComposableCameraCameraNodeBase::ResolveAllInputPins().
	OutCameraPose.SensorWidth   = FMath::Max(0.1f, SensorWidth);
	OutCameraPose.SensorHeight  = FMath::Max(0.1f, SensorHeight);
	OutCameraPose.SqueezeFactor = FMath::Max(0.01f, SqueezeFactor);
	// FilmbackNode::Overscan is authored in percentage [0..100%], while
	// FComposableCameraPose::Overscan is a fractional multiplier (0.1 = 10%).
	OutCameraPose.Overscan      = FMath::Max(0.f, Overscan * 0.01f);
	OutCameraPose.ConstrainAspectRatio              = bConstrainAspectRatio;
	OutCameraPose.OverrideAspectRatioAxisConstraint = bOverrideAspectRatioAxisConstraint;
	OutCameraPose.AspectRatioAxisConstraint         = AspectRatioAxisConstraint;
}

void UComposableCameraFilmbackNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: SensorWidth
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "SensorWidth";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_SensorWIn", "Sensor Width");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(SensorWidth);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_SensorWTooltip",
			"Sensor width in millimetres. Feeds FOV resolution when the pose is in focal-length mode.");
		OutPins.Add(Pin);
	}

	// Input: SensorHeight
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "SensorHeight";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_SensorHIn", "Sensor Height");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(SensorHeight);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_SensorHTooltip",
			"Sensor height in millimetres.");
		OutPins.Add(Pin);
	}

	// Input: SqueezeFactor
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "SqueezeFactor";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_SqueezeIn", "Squeeze Factor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(SqueezeFactor);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_SqueezeTooltip",
			"Anamorphic squeeze factor. 1.0 = spherical lens, 2.0 = classic 2x anamorphic.");
		OutPins.Add(Pin);
	}

	// Input: Overscan
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "Overscan";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_OverscanIn", "Overscan");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Overscan);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_OverscanTooltip",
			"Sensor overscan percentage (0 = none).");
		OutPins.Add(Pin);
	}

	// Input: bConstrainAspectRatio. Pin name keeps the `b` prefix so it matches
	// the UPROPERTY FName exactly (required by the Details customization).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bConstrainAspectRatio";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_ConstrainARIn", "Constrain Aspect Ratio");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.DefaultValueString = bConstrainAspectRatio ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_ConstrainARTooltip",
			"When true, letterbox / pillarbox so the viewport matches the sensor aspect ratio.");
		OutPins.Add(Pin);
	}

	// Input: bOverrideAspectRatioAxisConstraint. Same b-prefix rule.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bOverrideAspectRatioAxisConstraint";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_OverrideAxisIn", "Override Aspect Ratio Axis Constraint");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.DefaultValueString = bOverrideAspectRatioAxisConstraint ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_OverrideAxisTooltip",
			"When true, AspectRatioAxisConstraint overrides the project's default axis constraint.");
		OutPins.Add(Pin);
	}

	// Input: AspectRatioAxisConstraint
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "AspectRatioAxisConstraint";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Filmback_AxisIn", "Aspect Ratio Axis Constraint");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EAspectRatioAxisConstraint>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType
			? Pin.EnumType->GetNameStringByValue(static_cast<int64>(AspectRatioAxisConstraint.GetValue()))
			: FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Filmback_AxisTooltip",
			"Axis constraint (EAspectRatioAxisConstraint). Only honoured when OverrideAspectRatioAxisConstraint is true.");
		OutPins.Add(Pin);
	}
}

namespace
{
	class FFilmbackNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraFilmbackNode>
	{
		TComposableCameraNodeInput<float> SensorWidthIn;
		TComposableCameraNodeInput<float> SensorHeightIn;
		TComposableCameraNodeInput<float> SqueezeFactorIn;
		TComposableCameraNodeInput<float> OverscanIn;
		TComposableCameraNodeInput<bool> bConstrainAspectRatioIn;
		TComposableCameraNodeInput<bool> bOverrideAspectRatioAxisConstraintIn;
		TComposableCameraNodeEnumInput<EAspectRatioAxisConstraint> AspectRatioAxisConstraintIn;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("SensorWidth"), SensorWidthIn, T->SensorWidth);
			Binder.BindInput(TEXT("SensorHeight"), SensorHeightIn, T->SensorHeight);
			Binder.BindInput(TEXT("SqueezeFactor"), SqueezeFactorIn, T->SqueezeFactor);
			Binder.BindInput(TEXT("Overscan"), OverscanIn, T->Overscan);
			Binder.BindInput(TEXT("bConstrainAspectRatio"), bConstrainAspectRatioIn, T->bConstrainAspectRatio);
			Binder.BindInput(TEXT("bOverrideAspectRatioAxisConstraint"), bOverrideAspectRatioAxisConstraintIn, T->bOverrideAspectRatioAxisConstraint);
			Binder.BindEnumInput(TEXT("AspectRatioAxisConstraint"), AspectRatioAxisConstraintIn, T->AspectRatioAxisConstraint.GetValue());
		}

		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			OutCameraPose.SensorWidth   = FMath::Max(0.1f, SensorWidthIn.Get(DB));
			OutCameraPose.SensorHeight  = FMath::Max(0.1f, SensorHeightIn.Get(DB));
			OutCameraPose.SqueezeFactor = FMath::Max(0.01f, SqueezeFactorIn.Get(DB));
			OutCameraPose.Overscan      = FMath::Max(0.f, OverscanIn.Get(DB) * 0.01f);
			OutCameraPose.ConstrainAspectRatio              = bConstrainAspectRatioIn.Get(DB);
			OutCameraPose.OverrideAspectRatioAxisConstraint = bOverrideAspectRatioAxisConstraintIn.Get(DB);
			OutCameraPose.AspectRatioAxisConstraint         = AspectRatioAxisConstraintIn.Get(DB);
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraFilmbackNode, FFilmbackNodeEvaluator)
