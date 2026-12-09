// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraViewTargetProxyNode.h"

#include "Camera/CameraComponent.h"
#include "GameFramework/Actor.h"

void UComposableCameraViewTargetProxyNode::SetViewTargetActor(AActor* InActor)
{
	ViewTargetActor = InActor;
	CachedCameraComponent = nullptr;
	if (!InActor)
	{
		return;
	}
	TInlineComponentArray<UCameraComponent*> CameraComponents;
	InActor->GetComponents<UCameraComponent>(CameraComponents);
	for (UCameraComponent* Cam : CameraComponents)
	{
		if (Cam && Cam->IsActive())
		{
			CachedCameraComponent = Cam;
			return;
		}
	}
	if (!CameraComponents.IsEmpty())
	{
		CachedCameraComponent = CameraComponents[0];
	}
}

void UComposableCameraViewTargetProxyNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	AActor* TargetActor = ViewTargetActor.Get();
	if (!IsValid(TargetActor) && !CachedCameraComponent.IsValid())
	{
		return;
	}

	FMinimalViewInfo ViewInfo;
	UCameraComponent* ActiveCam = nullptr;
	if (IsValid(TargetActor) && TargetActor->bFindCameraComponentWhenViewTarget)
	{
		if (UCameraComponent* Cached = CachedCameraComponent.Get(); IsValid(Cached) && Cached->IsActive())
		{
			ActiveCam = Cached;
		}
		else
		{
			TInlineComponentArray<UCameraComponent*> CameraComponents;
			TargetActor->GetComponents<UCameraComponent>(CameraComponents);
			for (UCameraComponent* Cam : CameraComponents)
			{
				if (IsValid(Cam) && Cam->IsActive())
				{
					ActiveCam = Cam;
					CachedCameraComponent = Cam;
					break;
				}
			}
			if (!ActiveCam && !CameraComponents.IsEmpty())
			{
				ActiveCam = CameraComponents[0];
				CachedCameraComponent = ActiveCam;
			}
		}
	}
	else if (!IsValid(TargetActor))
	{
		ActiveCam = CachedCameraComponent.Get();
	}

	if (IsValid(ActiveCam))
	{
		ActiveCam->GetCameraView(DeltaTime, ViewInfo);
	}
	else if (IsValid(TargetActor))
	{
		TargetActor->CalcCamera(DeltaTime, ViewInfo);
	}
	else
	{
		return;
	}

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

namespace
{
	class FViewTargetProxyNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraViewTargetProxyNode>
	{
		TWeakObjectPtr<AActor> LastSyncedTargetActor;
		TWeakObjectPtr<UCameraComponent> CachedCameraComponent;

	protected:
		virtual void OnInitialize() override
		{
			const auto* T = GetNodeTemplate();
			LastSyncedTargetActor = T->GetViewTargetActor();
			CachedCameraComponent = T->GetCachedCameraComponent();
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			const auto* T = GetNodeTemplate();
			AActor* TargetActor = T->GetViewTargetActor();
			if (TargetActor != LastSyncedTargetActor.Get())
			{
				LastSyncedTargetActor = TargetActor;
				CachedCameraComponent = T->GetCachedCameraComponent();
			}
			if (!IsValid(TargetActor) && !CachedCameraComponent.IsValid())
			{
				return;
			}

			FMinimalViewInfo ViewInfo;
			UCameraComponent* ActiveCam = nullptr;
			if (IsValid(TargetActor) && TargetActor->bFindCameraComponentWhenViewTarget)
			{
				if (UCameraComponent* Cached = CachedCameraComponent.Get(); IsValid(Cached) && Cached->IsActive())
				{
					ActiveCam = Cached;
				}
				else
				{
					TInlineComponentArray<UCameraComponent*> CameraComponents;
					TargetActor->GetComponents<UCameraComponent>(CameraComponents);
					for (UCameraComponent* Cam : CameraComponents)
					{
						if (IsValid(Cam) && Cam->IsActive())
						{
							ActiveCam = Cam;
							CachedCameraComponent = Cam;
							break;
						}
					}
					if (!ActiveCam && !CameraComponents.IsEmpty())
					{
						ActiveCam = CameraComponents[0];
						CachedCameraComponent = ActiveCam;
					}
				}
			}
			else if (!IsValid(TargetActor))
			{
				ActiveCam = CachedCameraComponent.Get();
			}

			if (IsValid(ActiveCam))
			{
				ActiveCam->GetCameraView(DeltaTime, ViewInfo);
			}
			else if (IsValid(TargetActor))
			{
				TargetActor->CalcCamera(DeltaTime, ViewInfo);
			}
			else
			{
				return;
			}

			OutCameraPose.Position = ViewInfo.Location;
			OutCameraPose.Rotation = ViewInfo.Rotation;
			OutCameraPose.SetFieldOfViewDegrees(ViewInfo.FOV);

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

			if (ViewInfo.PostProcessBlendWeight > 0.f)
			{
				OutCameraPose.SetPostProcessSettings(ViewInfo.PostProcessSettings);
			}
			else
			{
				OutCameraPose.ClearPostProcessSettings();
			}
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraViewTargetProxyNode, FViewTargetProxyNodeEvaluator)
