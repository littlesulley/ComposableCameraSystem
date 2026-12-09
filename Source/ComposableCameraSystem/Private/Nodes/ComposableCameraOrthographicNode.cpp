// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraOrthographicNode.h"

void UComposableCameraOrthographicNode::OnTickNode_Implementation(float DeltaTime,
                                                                  const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// All declared input pins match top-level UPROPERTY FNames and are
	// auto-resolved by ResolveAllInputPins().
	OutCameraPose.ProjectionMode     = ProjectionMode;
	OutCameraPose.OrthographicWidth  = FMath::Max(1.f, OrthographicWidth);
	OutCameraPose.OrthoNearClipPlane = FMath::Max(0.f, OrthoNearClipPlane);
	OutCameraPose.OrthoFarClipPlane  = FMath::Max(OutCameraPose.OrthoNearClipPlane + 1.f, OrthoFarClipPlane);
}

void UComposableCameraOrthographicNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: ProjectionMode
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "ProjectionMode";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Ortho_ProjectionIn", "Projection Mode");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<ECameraProjectionMode::Type>();
		Pin.bRequired = false;
		Pin.DefaultValueString = Pin.EnumType
			? Pin.EnumType->GetNameStringByValue(static_cast<int64>(ProjectionMode.GetValue()))
			: FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Ortho_ProjectionTooltip",
			"Projection mode (ECameraProjectionMode: Perspective or Orthographic).");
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

namespace
{
	class FOrthographicNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraOrthographicNode>
	{
		TComposableCameraNodeEnumInput<ECameraProjectionMode::Type> ProjectionModeIn;
		TComposableCameraNodeInput<float> OrthographicWidthIn;
		TComposableCameraNodeInput<float> OrthoNearClipPlaneIn;
		TComposableCameraNodeInput<float> OrthoFarClipPlaneIn;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("ProjectionMode"), ProjectionModeIn, T->ProjectionMode.GetValue());
			Binder.BindInput(TEXT("OrthographicWidth"), OrthographicWidthIn, T->OrthographicWidth);
			Binder.BindInput(TEXT("OrthoNearClipPlane"), OrthoNearClipPlaneIn, T->OrthoNearClipPlane);
			Binder.BindInput(TEXT("OrthoFarClipPlane"), OrthoFarClipPlaneIn, T->OrthoFarClipPlane);
		}

		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			OutCameraPose.ProjectionMode     = ProjectionModeIn.Get(DB);
			OutCameraPose.OrthographicWidth  = FMath::Max(1.f, OrthographicWidthIn.Get(DB));
			OutCameraPose.OrthoNearClipPlane = FMath::Max(0.f, OrthoNearClipPlaneIn.Get(DB));
			OutCameraPose.OrthoFarClipPlane  = FMath::Max(OutCameraPose.OrthoNearClipPlane + 1.f, OrthoFarClipPlaneIn.Get(DB));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraOrthographicNode, FOrthographicNodeEvaluator)
