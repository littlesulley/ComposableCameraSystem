// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPostProcessNode.h"

#include "Engine/PostProcessUtils.h"

void UComposableCameraPostProcessNode::OnTickNode_Implementation(float DeltaTime,
                                                                 const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	const float ClampedWeight = FMath::Clamp(BlendWeight, 0.f, 1.f);
	if (ClampedWeight <= UE_KINDA_SMALL_NUMBER)
	{
		return;
	}
	FPostProcessSettings& TargetPP = OutCameraPose.EnsureMutablePostProcessSettings();
	if (ClampedWeight >= 1.f - UE_KINDA_SMALL_NUMBER)
	{
		FPostProcessUtils::OverridePostProcessSettings(TargetPP, PostProcessSettings);
	}
	else
	{
		FPostProcessUtils::BlendPostProcessSettings(TargetPP, PostProcessSettings, ClampedWeight);
		TargetPP.bOverride_DepthOfFieldFocalDistance |= PostProcessSettings.bOverride_DepthOfFieldFocalDistance;
		TargetPP.bOverride_DepthOfFieldMatteBoxFlags |= PostProcessSettings.bOverride_DepthOfFieldMatteBoxFlags;
		TargetPP.bOverride_LensFlareTints            |= PostProcessSettings.bOverride_LensFlareTints;
		if (PostProcessSettings.bOverride_MobileHQGaussian && ClampedWeight >= 0.5f)
		{
			TargetPP.bOverride_MobileHQGaussian = true;
			TargetPP.bMobileHQGaussian          = PostProcessSettings.bMobileHQGaussian;
		}
	}
}

void UComposableCameraPostProcessNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration Pin;
	Pin.PinName = TEXT("BlendWeight");
	Pin.DisplayName = NSLOCTEXT("ComposableCameraPostProcessNode", "BlendWeight", "Blend Weight");
	Pin.Direction = EComposableCameraPinDirection::Input;
	Pin.PinType = EComposableCameraPinType::Float;
	Pin.bRequired = false;
	Pin.bDefaultAsPin = true;
	Pin.DefaultValueString = FString::SanitizeFloat(BlendWeight);
	Pin.Tooltip = NSLOCTEXT("ComposableCameraPostProcessNode", "BlendWeightTip",
		"Blend weight in [0, 1] scaling this node's post-process contribution (0 = skipped, 1 = full override).");
	OutPins.Add(Pin);
}
