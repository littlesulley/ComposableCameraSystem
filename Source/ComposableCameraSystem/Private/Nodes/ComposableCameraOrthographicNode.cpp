// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraOrthographicNode.h"

void UComposableCameraOrthographicNode::OnTickNode_Implementation(float DeltaTime,
                                                                  const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// OrthographicWidth, OrthoNearClipPlane, and OrthoFarClipPlane match top-level
	// UPROPERTY FNames and are auto-resolved by ResolveAllInputPins().
	// ProjectionMode is declared as an Int32 pin (backing UPROPERTY is TEnumAsByte).
	const int32 PinProjectionMode = GetInputPinValue<int32>("ProjectionMode");

	if (PinProjectionMode > 0 && PinProjectionMode <= static_cast<int32>(ECameraProjectionMode::Orthographic))
	{
		OutCameraPose.ProjectionMode = static_cast<ECameraProjectionMode::Type>(PinProjectionMode);
	}
	else
	{
		OutCameraPose.ProjectionMode = ProjectionMode;
	}

	OutCameraPose.OrthographicWidth  = OrthographicWidth;
	OutCameraPose.OrthoNearClipPlane = OrthoNearClipPlane;
	OutCameraPose.OrthoFarClipPlane  = OrthoFarClipPlane;
}

void UComposableCameraOrthographicNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: ProjectionMode (as int32. Enum index into ECameraProjectionMode)
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "ProjectionMode";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Ortho_ProjectionIn", "Projection Mode");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Int32;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::FromInt(static_cast<int32>(ProjectionMode.GetValue()));
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Ortho_ProjectionTooltip",
			"Projection mode index (ECameraProjectionMode: 0 = Perspective, 1 = Orthographic). Pin value 0 falls back to UPROPERTY.");
		OutPins.Add(Pin);
	}

	// Input: OrthographicWidth
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "OrthographicWidth";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Ortho_WidthIn", "Orthographic Width");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(OrthographicWidth);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Ortho_WidthTooltip",
			"Orthographic view width in world units.");
		OutPins.Add(Pin);
	}

	// Input: OrthoNearClipPlane
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "OrthoNearClipPlane";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Ortho_NearIn", "Near Clip Plane");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(OrthoNearClipPlane);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Ortho_NearTooltip",
			"Ortho near clip plane in world units. Pin value 0 falls back to UPROPERTY.");
		OutPins.Add(Pin);
	}

	// Input: OrthoFarClipPlane
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "OrthoFarClipPlane";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Ortho_FarIn", "Far Clip Plane");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(OrthoFarClipPlane);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Ortho_FarTooltip",
			"Ortho far clip plane in world units.");
		OutPins.Add(Pin);
	}
}
