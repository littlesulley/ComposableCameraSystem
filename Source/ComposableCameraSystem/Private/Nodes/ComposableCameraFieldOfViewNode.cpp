// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraFieldOfViewNode.h"

#include "Camera/CameraComponent.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Engine/LocalPlayer.h"
#include "GameFramework/PlayerController.h"
#include "Math/ComposableCameraMath.h"
#include "SceneView.h"
#include "Utils/ComposableCameraViewportUtils.h"

void UComposableCameraFieldOfViewNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();
	SmoothedDynamicFoV = -1.0;
}

void UComposableCameraFieldOfViewNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// ResolveAllInputPins has already applied this frame's dynamic settings.
	if (!bDynamicFov)
	{
		SmoothedDynamicFoV = -1.0;
		const double ClampedStaticFoV = FMath::Clamp(FMath::IsFinite(FieldOfView) ? double(FieldOfView) : 79.0, 1.0, 179.0);
		OutCameraPose.SetFieldOfViewDegrees(ClampedStaticFoV);
		return;
	}

	// Keep tan(FOV / 2) finite even for values supplied by runtime parameters.
	const double BoundA = FMath::Clamp(FMath::IsFinite(MinFoV) ? double(MinFoV) : 30.0, 1.0, 179.0);
	const double BoundB = FMath::Clamp(FMath::IsFinite(MaxFoV) ? double(MaxFoV) : 120.0, 1.0, 179.0);
	const double MinDegrees = FMath::Min(BoundA, BoundB);
	const double MaxDegrees = FMath::Max(BoundA, BoundB);
	const double FallbackDegrees = FMath::Clamp(FMath::IsFinite(FieldOfView) ? double(FieldOfView) : 79.0,
		MinDegrees, MaxDegrees);
	auto ApplyFallback = [&]()
	{
		SmoothedDynamicFoV = -1.0;
		OutCameraPose.SetFieldOfViewDegrees(FallbackDegrees);
	};
	if (CurrentCameraPose.ProjectionMode != ECameraProjectionMode::Perspective
		|| CurrentCameraPose.Position.ContainsNaN() || CurrentCameraPose.Rotation.ContainsNaN()
		|| !FMath::IsFinite(DesiredTargetViewportSize) || DesiredTargetViewportSize <= 0.f)
	{
		ApplyFallback();
		return;
	}

	// Build only the projection scale at 90 degrees. The engine handles
	// constrained aspect, MaintainX/Y/MajorAxis and the legacy MaintainY CVar.
	// Never sample the PCM's previous-frame projection or camera transform.
	const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
	const APlayerController* PlayerController = OwningPlayerCameraManager
		? OwningPlayerCameraManager->GetOwningPlayerController() : nullptr;
	const ULocalPlayer* LocalPlayer = PlayerController ? PlayerController->GetLocalPlayer() : nullptr;
	FIntPoint ViewportSize;
	int32 PlayerViewX = 0;
	int32 PlayerViewY = 0;
	if (PlayerController)
	{
		PlayerController->GetViewportSize(PlayerViewX, PlayerViewY);
	}
	if (PlayerViewX > 0 && PlayerViewY > 0)
	{
		// APlayerController::GetViewportSize already accounts for split-screen LocalPlayer->Size.
		ViewportSize = FIntPoint(PlayerViewX, PlayerViewY);
	}
	else
	{
		UE::ComposableCameras::TryGetEffectiveViewportSize(OwningPlayerCameraManager, ViewportSize);
		if (LocalPlayer)
		{
			ViewportSize.X = FMath::Max(1, FMath::FloorToInt(ViewportSize.X * LocalPlayer->Size.X));
			ViewportSize.Y = FMath::Max(1, FMath::FloorToInt(ViewportSize.Y * LocalPlayer->Size.Y));
		}
	}
	FMinimalViewInfo ReferenceView;
	ReferenceView.FOV = 90.f;
	ReferenceView.AspectRatio = FMath::IsFinite(LensConfig.AspectRatio) && LensConfig.AspectRatio > 0.f
		? LensConfig.AspectRatio
		: 16.f / 9.f;
	ReferenceView.bConstrainAspectRatio = CurrentCameraPose.ConstrainAspectRatio;
	if (CurrentCameraPose.OverrideAspectRatioAxisConstraint)
	{
		ReferenceView.AspectRatioAxisConstraint = CurrentCameraPose.AspectRatioAxisConstraint;
	}
	else if (LensConfig.bOverrideAspectRatioAxisConstraint)
	{
		ReferenceView.AspectRatioAxisConstraint = LensConfig.AspectRatioAxisConstraint;
	}
	const FIntRect ViewRect(0, 0, ViewportSize.X, ViewportSize.Y);
	FSceneViewProjectionData ProjectionData;
	ProjectionData.SetViewRectangle(ViewRect);
	FMinimalViewInfo::CalculateProjectionMatrixGivenViewRectangle(ReferenceView,
		LocalPlayer ? LocalPlayer->AspectRatioAxisConstraint : GetDefault<ULocalPlayer>()->AspectRatioAxisConstraint,
		ViewRect, ProjectionData);
	const double ScaleX = ProjectionData.ProjectionMatrix.M[0][0];
	const double ScaleY = ProjectionData.ProjectionMatrix.M[1][1];
	if (ReferenceView.ProjectionMode != ECameraProjectionMode::Perspective
		|| !FMath::IsFinite(ScaleX) || !FMath::IsFinite(ScaleY) || ScaleX <= 0.0 || ScaleY <= 0.0)
	{
		ApplyFallback();
		return;
	}

	FVector2D MinSlope(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
	FVector2D MaxSlope(TNumericLimits<double>::Lowest(), TNumericLimits<double>::Lowest());
	bool bHasTarget = false;
	bool bCrossesEyePlane = false;
	const FQuat CameraRotation = CurrentCameraPose.Rotation.Quaternion();
	for (const AActor* Actor : ActorsForDynamicFoV)
	{
		if (!IsValid(Actor)) continue;
		// Native component iteration, no component array or per-frame allocation.
		// Registered primitives include non-colliding visual geometry.
		const FBox Bounds = Actor->GetComponentsBoundingBox(true);
		if (!Bounds.IsValid || Bounds.Min.ContainsNaN() || Bounds.Max.ContainsNaN()
			|| Bounds.GetExtent().IsNearlyZero()) continue;
		FVector Corners[8];
		Bounds.GetVertices(Corners);
		double MinDepth = TNumericLimits<double>::Max();
		double MaxDepth = TNumericLimits<double>::Lowest();
		for (FVector& Corner : Corners)
		{
			Corner = CameraRotation.UnrotateVector(Corner - CurrentCameraPose.Position);
			MinDepth = FMath::Min(MinDepth, Corner.X);
			MaxDepth = FMath::Max(MaxDepth, Corner.X);
		}
		// A target wholly behind the eye cannot be framed by changing FOV.
		if (MaxDepth <= UE_KINDA_SMALL_NUMBER) continue;
		bHasTarget = true;
		if (MinDepth <= UE_KINDA_SMALL_NUMBER)
		{
			// A bound crossing the eye plane has no finite projected extent.
			bCrossesEyePlane = true;
			break;
		}
		for (const FVector& Corner : Corners)
		{
			const double Horizontal = Corner.Y / Corner.X;
			const double Vertical = Corner.Z / Corner.X;
			MinSlope.X = FMath::Min(MinSlope.X, Horizontal);
			MinSlope.Y = FMath::Min(MinSlope.Y, Vertical);
			MaxSlope.X = FMath::Max(MaxSlope.X, Horizontal);
			MaxSlope.Y = FMath::Max(MaxSlope.Y, Vertical);
		}
	}
	if (!bHasTarget)
	{
		ApplyFallback();
		return;
	}

	// Percent denotes the larger of group width/frame width and group
	// height/frame height. This node changes FOV only; aiming remains upstream.
	double TargetDegrees = MaxDegrees;
	if (!bCrossesEyePlane)
	{
		const double ReferenceShare = 0.5 * FMath::Max(
			(MaxSlope.X - MinSlope.X) * ScaleX, (MaxSlope.Y - MinSlope.Y) * ScaleY);
		const double DesiredShare = FMath::Min(double(DesiredTargetViewportSize), 200.0) * 0.01;
		TargetDegrees = FMath::Clamp(FMath::RadiansToDegrees(2.0 * FMath::Atan(ReferenceShare / DesiredShare)),
			MinDegrees, MaxDegrees);
	}
	if (SmoothedDynamicFoV < 0.0)
	{
		const double InitialDegrees = CurrentCameraPose.GetEffectiveFieldOfView();
		SmoothedDynamicFoV = FMath::IsFinite(InitialDegrees) ? InitialDegrees : FallbackDegrees;
	}
	SmoothedDynamicFoV = FMath::Clamp(SmoothedDynamicFoV, MinDegrees, MaxDegrees);
	if (!FMath::IsFinite(FoVDamping) || FoVDamping <= 0.f)
	{
		SmoothedDynamicFoV = TargetDegrees;
	}
	else
	{
		const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
		SmoothedDynamicFoV += ComposableCameraSystem::SimpleExpDamp(SafeDeltaTime, FoVDamping,
			static_cast<float>(TargetDegrees - SmoothedDynamicFoV));
	}
	OutCameraPose.SetFieldOfViewDegrees(FMath::Clamp(SmoothedDynamicFoV, MinDegrees, MaxDegrees));
}

void UComposableCameraFieldOfViewNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: override FOV value.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "FieldOfView";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_In", "Field Of View");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(FieldOfView);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_InTooltip",
			"Override the field of view. If not connected, the node's FieldOfView property is used.");
		OutPins.Add(Pin);
	}

	// Input: toggle dynamic FOV.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bDynamicFov";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_DynIn", "Dynamic FOV");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bDynamicFov ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_DynInTooltip",
			"When true, FOV is driven dynamically based on the actors tracked in ActorsForDynamicFoV.");
		OutPins.Add(Pin);
	}

	// Input: min FOV for dynamic mode.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "MinFoV";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_MinIn", "Min FOV");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(MinFoV);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_MinInTooltip",
			"Lower bound of the dynamic FOV range (degrees).");
		OutPins.Add(Pin);
	}

	// Input: max FOV for dynamic mode.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "MaxFoV";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_MaxIn", "Max FOV");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(MaxFoV);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_MaxInTooltip",
			"Upper bound of the dynamic FOV range (degrees).");
		OutPins.Add(Pin);
	}

	// Input: FoV damping.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "FoVDamping";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_DampIn", "FOV Damping");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(FoVDamping);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_DampInTooltip",
			"Seconds for dynamic FOV to settle by 99%. Zero applies the solved FOV immediately.");
		OutPins.Add(Pin);
	}

	// Input: desired target viewport size.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "DesiredTargetViewportSize";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FOV_VPSizeIn", "Desired Target Viewport Size");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(DesiredTargetViewportSize);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FOV_VPSizeInTooltip",
			"Desired maximum width/height of the tracked group's projected bounds as a percentage of the frame. Zero uses the static FOV clamped to the dynamic range.");
		OutPins.Add(Pin);
	}
}

namespace
{
	class FFieldOfViewNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraFieldOfViewNode>
	{
		TComposableCameraNodeInput<float> FieldOfViewIn;
		TComposableCameraNodeInput<bool> bDynamicFovIn;
		TComposableCameraNodeInput<float> MinFoVIn;
		TComposableCameraNodeInput<float> MaxFoVIn;
		TComposableCameraNodeInput<float> FoVDampingIn;
		TComposableCameraNodeInput<float> DesiredTargetViewportSizeIn;
		double SmoothedDynamicFoV = -1.0;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("FieldOfView"), FieldOfViewIn, T->FieldOfView);
			Binder.BindInput(TEXT("bDynamicFov"), bDynamicFovIn, T->bDynamicFov);
			Binder.BindInput(TEXT("MinFoV"), MinFoVIn, T->MinFoV);
			Binder.BindInput(TEXT("MaxFoV"), MaxFoVIn, T->MaxFoV);
			Binder.BindInput(TEXT("FoVDamping"), FoVDampingIn, T->FoVDamping);
			Binder.BindInput(TEXT("DesiredTargetViewportSize"), DesiredTargetViewportSizeIn, T->DesiredTargetViewportSize);
		}

		virtual void OnInitialize() override
		{
			SmoothedDynamicFoV = -1.0;
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float StaticFoVVal = FieldOfViewIn.Get(DB);
			if (!bDynamicFovIn.Get(DB))
			{
				SmoothedDynamicFoV = -1.0;
				const double ClampedStaticFoV = FMath::Clamp(FMath::IsFinite(StaticFoVVal) ? double(StaticFoVVal) : 79.0, 1.0, 179.0);
				OutCameraPose.SetFieldOfViewDegrees(ClampedStaticFoV);
				return;
			}

			const float RawMin = MinFoVIn.Get(DB);
			const float RawMax = MaxFoVIn.Get(DB);
			const float DesiredSize = DesiredTargetViewportSizeIn.Get(DB);
			const float DampingVal = FoVDampingIn.Get(DB);
			const double BoundA = FMath::Clamp(FMath::IsFinite(RawMin) ? double(RawMin) : 30.0, 1.0, 179.0);
			const double BoundB = FMath::Clamp(FMath::IsFinite(RawMax) ? double(RawMax) : 120.0, 1.0, 179.0);
			const double MinDegrees = FMath::Min(BoundA, BoundB);
			const double MaxDegrees = FMath::Max(BoundA, BoundB);
			const double FallbackDegrees = FMath::Clamp(FMath::IsFinite(StaticFoVVal) ? double(StaticFoVVal) : 79.0, MinDegrees, MaxDegrees);
			auto ApplyFallback = [&]()
			{
				SmoothedDynamicFoV = -1.0;
				OutCameraPose.SetFieldOfViewDegrees(FallbackDegrees);
			};

			if (CurrentCameraPose.ProjectionMode != ECameraProjectionMode::Perspective
				|| CurrentCameraPose.Position.ContainsNaN() || CurrentCameraPose.Rotation.ContainsNaN()
				|| !FMath::IsFinite(DesiredSize) || DesiredSize <= 0.f)
			{
				ApplyFallback();
				return;
			}

			const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
			AComposableCameraPlayerCameraManager* PCM = GetOwningPlayerCameraManager();
			const APlayerController* PlayerController = PCM ? PCM->GetOwningPlayerController() : nullptr;
			const ULocalPlayer* LocalPlayer = PlayerController ? PlayerController->GetLocalPlayer() : nullptr;
			FIntPoint ViewportSize;
			int32 PlayerViewX = 0;
			int32 PlayerViewY = 0;
			if (PlayerController)
			{
				PlayerController->GetViewportSize(PlayerViewX, PlayerViewY);
			}
			if (PlayerViewX > 0 && PlayerViewY > 0)
			{
				ViewportSize = FIntPoint(PlayerViewX, PlayerViewY);
			}
			else
			{
				UE::ComposableCameras::TryGetEffectiveViewportSize(PCM, ViewportSize);
				if (LocalPlayer)
				{
					ViewportSize.X = FMath::Max(1, FMath::FloorToInt(ViewportSize.X * LocalPlayer->Size.X));
					ViewportSize.Y = FMath::Max(1, FMath::FloorToInt(ViewportSize.Y * LocalPlayer->Size.Y));
				}
			}

			FMinimalViewInfo ReferenceView;
			ReferenceView.FOV = 90.f;
			ReferenceView.AspectRatio = FMath::IsFinite(LensConfig.AspectRatio) && LensConfig.AspectRatio > 0.f
				? LensConfig.AspectRatio
				: 16.f / 9.f;
			ReferenceView.bConstrainAspectRatio = CurrentCameraPose.ConstrainAspectRatio;
			if (CurrentCameraPose.OverrideAspectRatioAxisConstraint)
			{
				ReferenceView.AspectRatioAxisConstraint = CurrentCameraPose.AspectRatioAxisConstraint;
			}
			else if (LensConfig.bOverrideAspectRatioAxisConstraint)
			{
				ReferenceView.AspectRatioAxisConstraint = LensConfig.AspectRatioAxisConstraint;
			}
			const FIntRect ViewRect(0, 0, ViewportSize.X, ViewportSize.Y);
			FSceneViewProjectionData ProjectionData;
			ProjectionData.SetViewRectangle(ViewRect);
			FMinimalViewInfo::CalculateProjectionMatrixGivenViewRectangle(
				ReferenceView,
				LocalPlayer ? LocalPlayer->AspectRatioAxisConstraint : GetDefault<ULocalPlayer>()->AspectRatioAxisConstraint,
				ViewRect,
				ProjectionData);
			const double ScaleX = ProjectionData.ProjectionMatrix.M[0][0];
			const double ScaleY = ProjectionData.ProjectionMatrix.M[1][1];
			if (ReferenceView.ProjectionMode != ECameraProjectionMode::Perspective
				|| !FMath::IsFinite(ScaleX) || !FMath::IsFinite(ScaleY) || ScaleX <= 0.0 || ScaleY <= 0.0)
			{
				ApplyFallback();
				return;
			}

			FVector2D MinSlope(TNumericLimits<double>::Max(), TNumericLimits<double>::Max());
			FVector2D MaxSlope(TNumericLimits<double>::Lowest(), TNumericLimits<double>::Lowest());
			bool bHasTarget = false;
			bool bCrossesEyePlane = false;
			const FQuat CameraRotation = CurrentCameraPose.Rotation.Quaternion();
			for (const AActor* Actor : GetNodeTemplate()->ActorsForDynamicFoV)
			{
				if (!IsValid(Actor)) continue;
				const FBox Bounds = Actor->GetComponentsBoundingBox(true);
				if (!Bounds.IsValid || Bounds.Min.ContainsNaN() || Bounds.Max.ContainsNaN()
					|| Bounds.GetExtent().IsNearlyZero()) continue;
				FVector Corners[8];
				Bounds.GetVertices(Corners);
				double MinDepth = TNumericLimits<double>::Max();
				double MaxDepth = TNumericLimits<double>::Lowest();
				for (FVector& Corner : Corners)
				{
					Corner = CameraRotation.UnrotateVector(Corner - CurrentCameraPose.Position);
					MinDepth = FMath::Min(MinDepth, Corner.X);
					MaxDepth = FMath::Max(MaxDepth, Corner.X);
				}
				if (MaxDepth <= UE_KINDA_SMALL_NUMBER) continue;
				bHasTarget = true;
				if (MinDepth <= UE_KINDA_SMALL_NUMBER)
				{
					bCrossesEyePlane = true;
					break;
				}
				for (const FVector& Corner : Corners)
				{
					const double Horizontal = Corner.Y / Corner.X;
					const double Vertical = Corner.Z / Corner.X;
					MinSlope.X = FMath::Min(MinSlope.X, Horizontal);
					MinSlope.Y = FMath::Min(MinSlope.Y, Vertical);
					MaxSlope.X = FMath::Max(MaxSlope.X, Horizontal);
					MaxSlope.Y = FMath::Max(MaxSlope.Y, Vertical);
				}
			}
			if (!bHasTarget)
			{
				ApplyFallback();
				return;
			}

			double TargetDegrees = MaxDegrees;
			if (!bCrossesEyePlane)
			{
				const double ReferenceShare = 0.5 * FMath::Max(
					(MaxSlope.X - MinSlope.X) * ScaleX, (MaxSlope.Y - MinSlope.Y) * ScaleY);
				const double DesiredShare = FMath::Min(double(DesiredSize), 200.0) * 0.01;
				TargetDegrees = FMath::Clamp(FMath::RadiansToDegrees(2.0 * FMath::Atan(ReferenceShare / DesiredShare)),
					MinDegrees, MaxDegrees);
			}
			if (SmoothedDynamicFoV < 0.0)
			{
				const double InitialDegrees = CurrentCameraPose.GetEffectiveFieldOfView();
				SmoothedDynamicFoV = FMath::IsFinite(InitialDegrees) ? InitialDegrees : FallbackDegrees;
			}
			SmoothedDynamicFoV = FMath::Clamp(SmoothedDynamicFoV, MinDegrees, MaxDegrees);
			if (!FMath::IsFinite(DampingVal) || DampingVal <= 0.f)
			{
				SmoothedDynamicFoV = TargetDegrees;
			}
			else
			{
				const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
				SmoothedDynamicFoV += ComposableCameraSystem::SimpleExpDamp(SafeDeltaTime, DampingVal,
					static_cast<float>(TargetDegrees - SmoothedDynamicFoV));
			}
			OutCameraPose.SetFieldOfViewDegrees(FMath::Clamp(SmoothedDynamicFoV, MinDegrees, MaxDegrees));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraFieldOfViewNode, FFieldOfViewNodeEvaluator)
