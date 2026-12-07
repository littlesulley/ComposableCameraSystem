// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraViewTargetProxyNode.h"

#include "Camera/CameraComponent.h"

void UComposableCameraViewTargetProxyNode::SetViewTargetActor(AActor* InActor)
{
	CachedCameraComponent = InActor ? InActor->FindComponentByClass<UCameraComponent>() : nullptr;
}

void UComposableCameraViewTargetProxyNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	UCameraComponent* CameraComp = CachedCameraComponent.Get();
	if (!CameraComp)
	{
		return;
	}

	FMinimalViewInfo ViewInfo;
	CameraComp->GetCameraView(DeltaTime, ViewInfo);

	// Transform.
	OutCameraPose.Position = ViewInfo.Location;
	OutCameraPose.Rotation = ViewInfo.Rotation;

	// FOV: always in degrees mode.
	OutCameraPose.SetFieldOfViewDegrees(ViewInfo.FOV);

	// Projection.
	OutCameraPose.ProjectionMode = ViewInfo.ProjectionMode;
	OutCameraPose.ConstrainAspectRatio = ViewInfo.bConstrainAspectRatio;
	OutCameraPose.OverrideAspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.IsSet();
	if (ViewInfo.AspectRatioAxisConstraint.IsSet())
	{
		OutCameraPose.AspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.GetValue();
	}
	OutCameraPose.OrthographicWidth = ViewInfo.OrthoWidth;
	OutCameraPose.OrthoNearClipPlane = ViewInfo.OrthoNearClipPlane;
	OutCameraPose.OrthoFarClipPlane = ViewInfo.OrthoFarClipPlane;

	// These view properties live on LensViewConfig (mirrored onto the proxy's
	// UCameraComponent when backed by an actor), including zero PP weight and a removed axis override.
	FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
	LensConfig.AspectRatio = ViewInfo.AspectRatio;
	LensConfig.PostProcessBlendWeight = ViewInfo.PostProcessBlendWeight;
	LensConfig.bConstrainAspectRatio = ViewInfo.bConstrainAspectRatio;
	LensConfig.bOverrideAspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.IsSet();
	if (ViewInfo.AspectRatioAxisConstraint.IsSet())
	{
		LensConfig.AspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.GetValue();
	}
	SetLensViewConfig(LensConfig);

	// This proxy replaces the source view each frame. Assignment also removes
	// override flags that the source disabled since the previous frame.
	// CineCameraComponent's GetCameraView already bakes DoF/exposure into PP.
	if (ViewInfo.PostProcessBlendWeight > 0.f)
	{
		OutCameraPose.SetPostProcessSettings(ViewInfo.PostProcessSettings);
	}
	else
	{
		OutCameraPose.ClearPostProcessSettings();
	}
}
