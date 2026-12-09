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

namespace
{
	class FPostProcessNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraPostProcessNode>
	{
		TComposableCameraNodeInput<float> BlendWeightIn;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("BlendWeight"), BlendWeightIn, T->BlendWeight);
		}

		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float ClampedWeight = FMath::Clamp(BlendWeightIn.Get(DB), 0.f, 1.f);
			if (ClampedWeight <= UE_KINDA_SMALL_NUMBER)
			{
				return;
			}
			const FPostProcessSettings& SourcePP = GetNodeTemplate()->PostProcessSettings;
			FPostProcessSettings& TargetPP = OutCameraPose.EnsureMutablePostProcessSettings();
			if (ClampedWeight >= 1.f - UE_KINDA_SMALL_NUMBER)
			{
				FPostProcessUtils::OverridePostProcessSettings(TargetPP, SourcePP);
			}
			else
			{
				FPostProcessUtils::BlendPostProcessSettings(TargetPP, SourcePP, ClampedWeight);
				TargetPP.bOverride_DepthOfFieldFocalDistance |= SourcePP.bOverride_DepthOfFieldFocalDistance;
				TargetPP.bOverride_DepthOfFieldMatteBoxFlags |= SourcePP.bOverride_DepthOfFieldMatteBoxFlags;
				TargetPP.bOverride_LensFlareTints            |= SourcePP.bOverride_LensFlareTints;
				if (SourcePP.bOverride_MobileHQGaussian && ClampedWeight >= 0.5f)
				{
					TargetPP.bOverride_MobileHQGaussian = true;
					TargetPP.bMobileHQGaussian          = SourcePP.bMobileHQGaussian;
				}
			}
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraPostProcessNode, FPostProcessNodeEvaluator)
