// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraViewTargetProxyNode.h"

#include "Camera/CameraComponent.h"

void UComposableCameraViewTargetProxyNode::SetViewTargetActor(AActor* InActor)
{
	ViewTargetActor = InActor;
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

	// These view properties are component-owned in CCS. Keep the proxy's
	// component current, including zero PP weight and a removed axis override.
	if (OwningCamera)
	{
		UCameraComponent* ProxyComponent = OwningCamera->GetCameraComponent();
		ProxyComponent->AspectRatio = ViewInfo.AspectRatio;
		ProxyComponent->PostProcessBlendWeight = ViewInfo.PostProcessBlendWeight;
		ProxyComponent->bOverrideAspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.IsSet();
		if (ViewInfo.AspectRatioAxisConstraint.IsSet())
		{
			ProxyComponent->AspectRatioAxisConstraint = ViewInfo.AspectRatioAxisConstraint.GetValue();
		}
	}

	// This proxy replaces the source view each frame. Assignment also removes
	// override flags that the source disabled since the previous frame.
	// CineCameraComponent's GetCameraView already bakes DoF/exposure into PP.
	OutCameraPose.PostProcessSettings = ViewInfo.PostProcessSettings;
}
