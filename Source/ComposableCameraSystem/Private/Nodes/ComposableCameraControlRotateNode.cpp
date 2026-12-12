// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraControlRotateNode.h"

#include "ComposableCameraSystemModule.h"
#include "EnhancedInputComponent.h"
#include "EnhancedInputSubsystems.h"
#include "InputAction.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Kismet/GameplayStatics.h"
#include "Math/ComposableCameraMath.h"

void UComposableCameraControlRotateNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	LastFrameCameraRotationInput = FVector2D::ZeroVector;

	// Do NOT resolve RotationInputActor / RotateAction here. Input pin values
	// are not yet applied at OnInitialize time (see UComposableCameraCameraNodeBase::OnInitialize
	// note). The binding is registered lazily in EnsureInputBinding(), called from OnTickNode.
	CachedInputComponent.Reset();
	LastBoundInputActor.Reset();
	LastBoundAction.Reset();
}

void UComposableCameraControlRotateNode::EnsureInputBinding(AActor* EffectiveRotationInputActor)
{
	const bool bActorChanged  = LastBoundInputActor.Get() != EffectiveRotationInputActor;
	const bool bActionChanged = LastBoundAction.Get()     != RotateAction;
	const bool bComponentDead = !CachedInputComponent.IsValid();

	if (!bActorChanged && !bActionChanged && !bComponentDead)
	{
		return;
	}

	CachedInputComponent.Reset();
	LastBoundInputActor = EffectiveRotationInputActor;
	LastBoundAction     = RotateAction;

	if (!IsValid(EffectiveRotationInputActor) || !IsValid(RotateAction))
	{
		return;
	}

	UEnhancedInputComponent* EIC = Cast<UEnhancedInputComponent>(EffectiveRotationInputActor->InputComponent);
	if (!EIC)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ControlRotate: actor '%s' has no UEnhancedInputComponent."), *EffectiveRotationInputActor->GetName());
		return;
	}

	CachedInputComponent = EIC;

	// Register the binding so the EnhancedInput system tracks the action value
	// for this component. The returned reference is intentionally discarded:
	// the underlying TArray<FEnhancedInputActionValueBinding> can reallocate
	// when other code calls BindActionValue, which would dangle any cached
	// pointer. Tick reads the live value via GetBoundActionValue (linear
	// search, safe across reallocations).
	EIC->BindActionValue(RotateAction);
}

void UComposableCameraControlRotateNode::OnTickNode_Implementation(
	float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	DeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
	AActor* EffectiveRotationInputActor = ComposableCameraSystem::ResolveActorInput(
		RotationInputActorSource, RotationInputActor.Get(), GetOwningPlayerCameraManager(), this);
	EnsureInputBinding(EffectiveRotationInputActor);

	FVector2D RawInput {};

	if (UEnhancedInputComponent* EIC = CachedInputComponent.Get();
		EIC && IsValid(RotateAction))
	{
		RawInput = EIC->GetBoundActionValue(RotateAction).Get<FVector2D>();
	}

	ApplyRotationInput(DeltaTime, RawInput, CurrentCameraPose, OutCameraPose);
}

void UComposableCameraControlRotateNode::ApplyRotationInput(
	float DeltaTime,
	FVector2D RawInput,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	OutCameraPose = CurrentCameraPose;
	FVector2D CameraRotationInputForThisFrame = RawInput;

	const double SafeDeadZone = FMath::Clamp(static_cast<double>(FMath::IsFinite(InputDeadZone) ? InputDeadZone : 0.f), 0.0, 0.95);
	if (SafeDeadZone > 0.0)
	{
		const double Mag = CameraRotationInputForThisFrame.Length();
		if (Mag <= SafeDeadZone)
		{
			CameraRotationInputForThisFrame = FVector2D::ZeroVector;
		}
		else
		{
			const double RescaledMag = (Mag - SafeDeadZone) / (1.0 - SafeDeadZone);
			CameraRotationInputForThisFrame = (CameraRotationInputForThisFrame / Mag) * RescaledMag;
		}
	}

	const double SafeExponent = FMath::Clamp(static_cast<double>(FMath::IsFinite(ResponseExponent) ? ResponseExponent : 1.f), 0.1, 5.0);
	if (!FMath::IsNearlyEqual(SafeExponent, 1.0))
	{
		const double Mag = CameraRotationInputForThisFrame.Length();
		if (Mag > UE_DOUBLE_SMALL_NUMBER)
		{
			CameraRotationInputForThisFrame = (CameraRotationInputForThisFrame / Mag) * FMath::Pow(Mag, SafeExponent);
		}
	}

	if (bInvertPitch)
	{
		CameraRotationInputForThisFrame.Y = -CameraRotationInputForThisFrame.Y;
	}

	const double SafeAimScale = FMath::Clamp(static_cast<double>(FMath::IsFinite(AimAssistSlowdown) ? AimAssistSlowdown : 1.f), 0.0, 2.0);
	// Apply speed (normalized rate: 1.0 = 60 deg/s when bScaleByDeltaTime is true) and aim-assist slowdown.
	CameraRotationInputForThisFrame.X = CameraRotationInputForThisFrame.X * HorizontalSpeed * SafeAimScale;
	CameraRotationInputForThisFrame.Y = CameraRotationInputForThisFrame.Y * VerticalSpeed * SafeAimScale;

	// Apply acceleration and deceleration in frame-rate-independent rate space.
	ApplyAcceleration(DeltaTime, HorizontalDamping, CameraRotationInputForThisFrame.X, LastFrameCameraRotationInput.X);
	ApplyAcceleration(DeltaTime, VerticalDamping, CameraRotationInputForThisFrame.Y, LastFrameCameraRotationInput.Y);
	LastFrameCameraRotationInput = CameraRotationInputForThisFrame;

	const double FrameScale = bScaleByDeltaTime ? (static_cast<double>(FMath::Max(0.f, DeltaTime)) * 60.0) : 1.0;
	const double DeltaYaw = CameraRotationInputForThisFrame.X * FrameScale;
	const double DeltaPitch = CameraRotationInputForThisFrame.Y * FrameScale;

	// Horizon-stabilized Euler integration: accumulate world Yaw and local Pitch
	// with [-89.9, 89.9] pole clamping so looking past zenith/nadir never flips
	// Yaw and Roll by 180 degrees.
	const double NewPitch = FMath::Clamp(
		FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Pitch) + DeltaPitch,
		-89.9,
		89.9);
	const double NewYaw = FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Yaw + DeltaYaw);
	const double PreservedRoll = FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Roll);
	OutCameraPose.Rotation = FRotator(NewPitch, NewYaw, PreservedRoll);

	// Write per-frame rotation delta to output pin for downstream nodes.
	SetOutputPinValue<FVector2D>("CameraRotationInput", FVector2D(DeltaYaw, DeltaPitch));
}

void UComposableCameraControlRotateNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("RotationInputActorSource");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "RotationInputActorSource", "Rotation Input Actor Source");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(RotationInputActorSource)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "RotationInputActorSourceTip", "Selects whether rotation input comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("RotationInputActor");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "RotationInputActor", "Rotation Input Actor");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Actor;
		PinDecl.bRequired = false;
		PinDecl.DefaultValueString = FString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "RotationInputActorTip", "Actor providing EnhancedInputComponent for camera rotation input.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("RotateAction");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "RotateAction", "Rotate Action");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Object;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "RotateActionTip", "Enhanced Input Action controlling 2D camera rotation.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("HorizontalSpeed");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "HorizontalSpeed", "Horizontal Speed");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(HorizontalSpeed);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "HorizontalSpeedTip", "Yaw input speed multiplier.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("VerticalSpeed");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "VerticalSpeed", "Vertical Speed");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(VerticalSpeed);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "VerticalSpeedTip", "Pitch input speed multiplier.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("HorizontalDamping");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "HorizontalDamping", "Horizontal Damping");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Vector2D;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = HorizontalDamping.ToString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "HorizontalDampingTip",
			"Accel (X) / decel (Y) time for yaw input in seconds.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("VerticalDamping");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "VerticalDamping", "Vertical Damping");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Vector2D;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = VerticalDamping.ToString();
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "VerticalDampingTip",
			"Accel (X) / decel (Y) time for pitch input in seconds.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("bInvertPitch");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "bInvertPitch", "Invert Pitch");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Bool;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = bInvertPitch ? TEXT("true") : TEXT("false");
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "bInvertPitchTip", "Invert the pitch axis direction.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("bScaleByDeltaTime");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "bScaleByDeltaTime", "Scale By Delta Time");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Bool;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = bScaleByDeltaTime ? TEXT("true") : TEXT("false");
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "bScaleByDeltaTimeTip", "Scale rotation rate by DeltaTime * 60 (1.0 = 60 deg/s) for frame-rate-independent gamepad/rate input.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("InputDeadZone");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "InputDeadZone", "Input Dead Zone");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(InputDeadZone);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "InputDeadZoneTip", "Radial dead zone [0..0.95] with smooth rescaling.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("ResponseExponent");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "ResponseExponent", "Response Exponent");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(ResponseExponent);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "ResponseExponentTip", "Power curve exponent applied to normalized stick magnitude (1.0 = linear).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("TurnAroundDampingMultiplier");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "TurnAroundDampingMultiplier", "Turn Around Damping Multiplier");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(TurnAroundDampingMultiplier);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "TurnAroundDampingMultiplierTip", "Damping time multiplier when input reverses sign (< 1.0 gives snappier turn-around).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("AimAssistSlowdown");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "AimAssistSlowdown", "Aim Assist Slowdown");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(AimAssistSlowdown);
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "AimAssistSlowdownTip", "Dynamic rotation rate multiplier (1.0 = normal speed, < 1.0 = target friction slowdown).");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("CameraRotationInput");
		PinDecl.DisplayName = NSLOCTEXT("UComposableCameraControlRotateNode", "CameraRotationInput", "Camera Rotation Input");
		PinDecl.Direction = EComposableCameraPinDirection::Output;
		PinDecl.PinType = EComposableCameraPinType::Vector2D;
		PinDecl.bRequired = false;
		PinDecl.Tooltip = NSLOCTEXT("UComposableCameraControlRotateNode", "CameraRotationInputTip", "Rotation input result for this frame.");
		OutPins.Add(PinDecl);
	}
}


void UComposableCameraControlRotateNode::ApplyAcceleration(float DeltaTime, const FVector2D& Damping, double& ThisFrameRotationInput,
                                                           const double& LastFrameRotationInput)
{
	double DampTime = FMath::Abs(ThisFrameRotationInput) > FMath::Abs(LastFrameRotationInput)
			? Damping.X
			: Damping.Y;

	if (ThisFrameRotationInput * LastFrameRotationInput < -UE_DOUBLE_SMALL_NUMBER)
	{
		const double SafeTurnMult = FMath::Clamp(
			static_cast<double>(FMath::IsFinite(TurnAroundDampingMultiplier) ? TurnAroundDampingMultiplier : 1.f),
			0.05,
			1.0);
		DampTime *= SafeTurnMult;
	}

	double Increment = ComposableCameraSystem::SimpleExpDamp(DeltaTime, static_cast<float>(DampTime), ThisFrameRotationInput - LastFrameRotationInput);
	ThisFrameRotationInput = LastFrameRotationInput + Increment;
}

namespace
{
	class FControlRotateNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraControlRotateNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> RotationInputActorSourceIn;
		TComposableCameraNodeActorInput<AActor> RotationInputActorIn;
		TComposableCameraNodeObjectInput<UInputAction> RotateActionIn;
		TComposableCameraNodeInput<float> HorizontalSpeedIn;
		TComposableCameraNodeInput<float> VerticalSpeedIn;
		TComposableCameraNodeInput<FVector2D> HorizontalDampingIn;
		TComposableCameraNodeInput<FVector2D> VerticalDampingIn;
		TComposableCameraNodeInput<bool> bInvertPitchIn;
		TComposableCameraNodeInput<bool> bScaleByDeltaTimeIn;
		TComposableCameraNodeInput<float> InputDeadZoneIn;
		TComposableCameraNodeInput<float> ResponseExponentIn;
		TComposableCameraNodeInput<float> TurnAroundDampingMultiplierIn;
		TComposableCameraNodeInput<float> AimAssistSlowdownIn;
		TComposableCameraNodeOutput<FVector2D> CameraRotationInputOut;

		TWeakObjectPtr<UEnhancedInputComponent> CachedInputComponent;
		TWeakObjectPtr<AActor> LastBoundInputActor;
		TWeakObjectPtr<UInputAction> LastBoundAction;
		FVector2D LastFrameCameraRotationInput = FVector2D::ZeroVector;

		void EnsureInputBinding(AActor* EffectiveActor, UInputAction* ActiveAction)
		{
			const bool bActorChanged = LastBoundInputActor.Get() != EffectiveActor;
			const bool bActionChanged = LastBoundAction.Get() != ActiveAction;
			const bool bComponentDead = !CachedInputComponent.IsValid();
			if (!bActorChanged && !bActionChanged && !bComponentDead)
			{
				return;
			}

			CachedInputComponent.Reset();
			LastBoundInputActor = EffectiveActor;
			LastBoundAction = ActiveAction;

			if (!IsValid(EffectiveActor) || !IsValid(ActiveAction))
			{
				return;
			}

			UEnhancedInputComponent* EIC = Cast<UEnhancedInputComponent>(EffectiveActor->InputComponent);
			if (!EIC)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ControlRotate: actor '%s' has no UEnhancedInputComponent."),
					*EffectiveActor->GetName());
				return;
			}

			CachedInputComponent = EIC;
			EIC->BindActionValue(ActiveAction);
		}

		static void ApplyAxisAcceleration(
			float DeltaTime,
			const FVector2D& Damping,
			float TurnAroundMult,
			double& InOutThisFrame,
			double LastFrame)
		{
			double DampTime = FMath::Abs(InOutThisFrame) > FMath::Abs(LastFrame) ? Damping.X : Damping.Y;
			if (InOutThisFrame * LastFrame < -UE_DOUBLE_SMALL_NUMBER)
			{
				const double SafeTurnMult = FMath::Clamp(
					static_cast<double>(FMath::IsFinite(TurnAroundMult) ? TurnAroundMult : 1.f),
					0.05,
					1.0);
				DampTime *= SafeTurnMult;
			}
			const double Increment = ComposableCameraSystem::SimpleExpDamp(
				DeltaTime, static_cast<float>(DampTime), InOutThisFrame - LastFrame);
			InOutThisFrame = LastFrame + Increment;
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("RotationInputActorSource"), RotationInputActorSourceIn, T->RotationInputActorSource);
			Binder.BindActorInput(TEXT("RotationInputActor"), RotationInputActorIn, T->RotationInputActor.Get());
			Binder.BindObjectInput(TEXT("RotateAction"), RotateActionIn, T->RotateAction.Get());
			Binder.BindInput(TEXT("HorizontalSpeed"), HorizontalSpeedIn, T->HorizontalSpeed);
			Binder.BindInput(TEXT("VerticalSpeed"), VerticalSpeedIn, T->VerticalSpeed);
			Binder.BindInput(TEXT("HorizontalDamping"), HorizontalDampingIn, T->HorizontalDamping);
			Binder.BindInput(TEXT("VerticalDamping"), VerticalDampingIn, T->VerticalDamping);
			Binder.BindInput(TEXT("bInvertPitch"), bInvertPitchIn, T->bInvertPitch);
			Binder.BindInput(TEXT("bScaleByDeltaTime"), bScaleByDeltaTimeIn, T->bScaleByDeltaTime);
			Binder.BindInput(TEXT("InputDeadZone"), InputDeadZoneIn, T->InputDeadZone);
			Binder.BindInput(TEXT("ResponseExponent"), ResponseExponentIn, T->ResponseExponent);
			Binder.BindInput(TEXT("TurnAroundDampingMultiplier"), TurnAroundDampingMultiplierIn, T->TurnAroundDampingMultiplier);
			Binder.BindInput(TEXT("AimAssistSlowdown"), AimAssistSlowdownIn, T->AimAssistSlowdown);
			Binder.BindOutput(TEXT("CameraRotationInput"), CameraRotationInputOut);
		}

		virtual void OnInitialize() override
		{
			LastFrameCameraRotationInput = FVector2D::ZeroVector;
			CachedInputComponent.Reset();
			LastBoundInputActor.Reset();
			LastBoundAction.Reset();
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override
		{
			DeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			AActor* EffectiveActor = ComposableCameraSystem::ResolveActorInput(
				RotationInputActorSourceIn.Get(DB),
				RotationInputActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());
			UInputAction* ActiveAction = RotateActionIn.Get(DB);
			EnsureInputBinding(EffectiveActor, ActiveAction);

			FVector2D RawInput = FVector2D::ZeroVector;
			if (UEnhancedInputComponent* EIC = CachedInputComponent.Get(); EIC && IsValid(ActiveAction))
			{
				RawInput = EIC->GetBoundActionValue(ActiveAction).Get<FVector2D>();
			}

			OutCameraPose = CurrentCameraPose;
			FVector2D RateInput = RawInput;

			const float RawDeadZone = InputDeadZoneIn.Get(DB);
			const double SafeDeadZone = FMath::Clamp(static_cast<double>(FMath::IsFinite(RawDeadZone) ? RawDeadZone : 0.f), 0.0, 0.95);
			if (SafeDeadZone > 0.0)
			{
				const double Mag = RateInput.Length();
				if (Mag <= SafeDeadZone)
				{
					RateInput = FVector2D::ZeroVector;
				}
				else
				{
					const double RescaledMag = (Mag - SafeDeadZone) / (1.0 - SafeDeadZone);
					RateInput = (RateInput / Mag) * RescaledMag;
				}
			}

			const float RawExp = ResponseExponentIn.Get(DB);
			const double SafeExponent = FMath::Clamp(static_cast<double>(FMath::IsFinite(RawExp) ? RawExp : 1.f), 0.1, 5.0);
			if (!FMath::IsNearlyEqual(SafeExponent, 1.0))
			{
				const double Mag = RateInput.Length();
				if (Mag > UE_DOUBLE_SMALL_NUMBER)
				{
					RateInput = (RateInput / Mag) * FMath::Pow(Mag, SafeExponent);
				}
			}

			if (bInvertPitchIn.Get(DB))
			{
				RateInput.Y = -RateInput.Y;
			}

			const float RawAimScale = AimAssistSlowdownIn.Get(DB);
			const double SafeAimScale = FMath::Clamp(static_cast<double>(FMath::IsFinite(RawAimScale) ? RawAimScale : 1.f), 0.0, 2.0);
			RateInput.X *= HorizontalSpeedIn.Get(DB) * SafeAimScale;
			RateInput.Y *= VerticalSpeedIn.Get(DB) * SafeAimScale;

			const float TurnMult = TurnAroundDampingMultiplierIn.Get(DB);
			ApplyAxisAcceleration(DeltaTime, HorizontalDampingIn.Get(DB), TurnMult, RateInput.X, LastFrameCameraRotationInput.X);
			ApplyAxisAcceleration(DeltaTime, VerticalDampingIn.Get(DB), TurnMult, RateInput.Y, LastFrameCameraRotationInput.Y);
			LastFrameCameraRotationInput = RateInput;

			const double FrameScale = bScaleByDeltaTimeIn.Get(DB) ? (static_cast<double>(FMath::Max(0.f, DeltaTime)) * 60.0) : 1.0;
			const double DeltaYaw = RateInput.X * FrameScale;
			const double DeltaPitch = RateInput.Y * FrameScale;

			const double NewPitch = FMath::Clamp(
				FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Pitch) + DeltaPitch,
				-89.9,
				89.9);
			const double NewYaw = FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Yaw + DeltaYaw);
			const double PreservedRoll = FRotator::NormalizeAxis(CurrentCameraPose.Rotation.Roll);
			OutCameraPose.Rotation = FRotator(NewPitch, NewYaw, PreservedRoll);

			CameraRotationInputOut.Write(DB, FVector2D(DeltaYaw, DeltaPitch));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraControlRotateNode, FControlRotateNodeEvaluator)
