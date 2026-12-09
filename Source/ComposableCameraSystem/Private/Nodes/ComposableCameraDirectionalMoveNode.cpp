// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraDirectionalMoveNode.h"

void UComposableCameraDirectionalMoveNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	ElapsedTime = 0.f;
}

void UComposableCameraDirectionalMoveNode::OnTickNode_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	ElapsedTime = FMath::Max(0.f, ElapsedTime + (FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));

	const float MoveTime = Duration >= 0.f
		? FMath::Clamp(ElapsedTime, 0.f, Duration)
		: ElapsedTime;
	const FVector LocalDirection = Direction.GetSafeNormal();
	const FVector WorldDirection = InitialTransform.TransformVectorNoScale(LocalDirection).GetSafeNormal();

	OutCameraPose.Position = InitialTransform.GetLocation() + WorldDirection * Speed * MoveTime;
	OutCameraPose.Rotation = InitialTransform.GetRotation().Rotator();
}

void UComposableCameraDirectionalMoveNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Direction");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Direction", "Direction");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Direction.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Direction_Tip",
			"Direction in camera-local space. X=forward, Y=right, Z=up. The value is normalized at runtime.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("InitialTransform");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_InitialTransform", "Initial Transform");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Transform;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = InitialTransform.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_InitialTransform_Tip",
			"Starting transform. Its rotation converts Direction from camera space to world space.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Speed");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Speed", "Speed");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Speed);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Speed_Tip",
			"Movement speed in centimeters per second.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Duration");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Duration", "Duration");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Duration);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "DirectionalMove_Duration_Tip",
			"Seconds spent moving. Negative values move forever; zero holds Initial Transform.");
		OutPins.Add(Pin);
	}
}

namespace
{
	class FDirectionalMoveNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraDirectionalMoveNode>
	{
		TComposableCameraNodeInput<FVector> DirectionIn;
		TComposableCameraNodeInput<FTransform> InitialTransformIn;
		TComposableCameraNodeInput<float> SpeedIn;
		TComposableCameraNodeInput<float> DurationIn;
		float ElapsedTime = 0.f;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Direction"), DirectionIn, T->Direction);
			Binder.BindInput(TEXT("InitialTransform"), InitialTransformIn, T->InitialTransform);
			Binder.BindInput(TEXT("Speed"), SpeedIn, T->Speed);
			Binder.BindInput(TEXT("Duration"), DurationIn, T->Duration);
		}

		virtual void OnInitialize() override
		{
			ElapsedTime = 0.f;
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			ElapsedTime = FMath::Max(0.f, ElapsedTime + (FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));

			const float DurationVal = DurationIn.Get(DB);
			const float MoveTime = DurationVal >= 0.f
				? FMath::Clamp(ElapsedTime, 0.f, DurationVal)
				: ElapsedTime;
			const FTransform InitTransform = InitialTransformIn.Get(DB);
			const FVector LocalDirection = DirectionIn.Get(DB).GetSafeNormal();
			const FVector WorldDirection = InitTransform.TransformVectorNoScale(LocalDirection).GetSafeNormal();

			OutCameraPose.Position = InitTransform.GetLocation() + WorldDirection * SpeedIn.Get(DB) * MoveTime;
			OutCameraPose.Rotation = InitTransform.GetRotation().Rotator();
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraDirectionalMoveNode, FDirectionalMoveNodeEvaluator)
