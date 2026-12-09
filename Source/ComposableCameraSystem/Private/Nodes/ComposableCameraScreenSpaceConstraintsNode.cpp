// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraScreenSpaceConstraintsNode.h"

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMathLibrary.h"
#include "Math/ComposableCameraMath.h"
#include "Utils/ComposableCameraViewportUtils.h"

#if !UE_BUILD_SHIPPING
#include "CanvasItem.h"
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "Engine/Canvas.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "HAL/IConsoleManager.h"
#include "SceneView.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowScreenSpaceConstraintsGizmo(
		TEXT("CCS.Debug.Viewport.ScreenSpaceConstraints"),
		0,
		TEXT("Show ScreenSpaceConstraintsNode debug: pink sphere at the constrained\n")
		TEXT("actor (3D) + 2D HUD overlay with the safe-zone rectangle, its center\n")
		TEXT("marker, and the projected actor marker. Requires `CCS.Debug.Viewport 1`.\n")
		TEXT("The 2D overlay only draws during PIE possessed play / standalone."),
		ECVF_Default);
}
#endif

void UComposableCameraScreenSpaceConstraintsNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();
	LastValidPivotPosition = FVector::ZeroVector;
	bHasValidPivotPosition = false;
}

void UComposableCameraScreenSpaceConstraintsNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	FVector Pivot = FVector::ZeroVector;
	if (TryResolveCurrentPivot(Pivot))
	{
		LastValidPivotPosition = Pivot;
		bHasValidPivotPosition = true;
	}
	else if (bHasValidPivotPosition)
	{
		Pivot = LastValidPivotPosition;
	}
	else
	{
		return;
	}

	// Get aspect ratio and tangent of half horizontal FOV.
	auto [DegTanHalfHOR, AspectRatio] =
		GetTanHalfHORAndAspectRatio(OutCameraPose);
	
	if (Method == EComposableCameraScreenSpaceMethod::Translate)
	{
		FVector TranslateAmount = EnsureWithinBoundsTranslation(Pivot, OutCameraPose, AspectRatio, DegTanHalfHOR);

		// Write into OutCameraPose
		OutCameraPose.Position += TranslateAmount;
	}
	else if (Method == EComposableCameraScreenSpaceMethod::Rotate)
	{
		FRotator RotateAmount = EnsureWithinBoundsRotation(Pivot, OutCameraPose, AspectRatio, DegTanHalfHOR);

		// Write into OutCameraPose
		OutCameraPose.Rotation = (OutCameraPose.Rotation + RotateAmount).GetNormalized();
	}
}

void UComposableCameraScreenSpaceConstraintsNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// Input: PivotActorSource
	PinDecl.PinName = TEXT("PivotActorSource");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "PivotActorSource", "Pivot Actor Source");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(PivotActorSource)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "PivotActorSourceTip", "Selects whether the constrained actor comes from the controller's controlled pawn or an explicit actor.");
	OutPins.Add(PinDecl);

	// Input: PivotActor
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotActor");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "PivotActor", "Pivot Actor");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Actor;
	PinDecl.bRequired = false;
	PinDecl.DefaultValueString = FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "PivotActorTip", "Actor to constrain in screen space.");
	OutPins.Add(PinDecl);

	// Input: Method - Translate vs Rotate strategy for keeping the pivot on-screen.
	PinDecl = {};
	PinDecl.PinName = TEXT("Method");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "Method", "Method");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraScreenSpaceMethod>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(Method)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "MethodTip",
		"How to keep the pivot within the safe zone - Translate moves the camera, Rotate turns the camera.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneCenter
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneCenter");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneCenter", "Safe Zone Center");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneCenter.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneCenterTip", "Screen space safe zone center.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneWidth
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneWidth");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneWidth", "Safe Zone Width");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneWidth.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneWidthTip", "Safe zone width bounds.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneHeight
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneHeight");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneHeight", "Safe Zone Height");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneHeight.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpaceConstraintsNode", "SafeZoneHeightTip", "Safe zone height bounds.");
	OutPins.Add(PinDecl);
}


FVector UComposableCameraScreenSpaceConstraintsNode::EnsureWithinBoundsTranslation(const FVector& Pivot,
                                                                                   const FComposableCameraPose& CurrentPose, const float& AspectRatio, const float& TanHalfHOR)
{
	if (AspectRatio <= UE_KINDA_SMALL_NUMBER || TanHalfHOR <= UE_KINDA_SMALL_NUMBER)
	{
		return FVector::ZeroVector;
	}

	FVector CameraSpacePivotPosition = UKismetMathLibrary::LessLess_VectorRotator(Pivot - CurrentPose.Position, CurrentPose.Rotation);

	constexpr float MinSafeDepth = 1.0f;
	FVector MoveAmount { FVector::ZeroVector };
	float EffectiveDepth = CameraSpacePivotPosition.X;
	if (EffectiveDepth < MinSafeDepth)
	{
		// Pivot is at or behind the camera plane: translate the camera backward
		// so the pivot sits at MinSafeDepth in front of the camera, preventing
		// negative Width from inverting LeftBound/RightBound.
		MoveAmount.X = CameraSpacePivotPosition.X - MinSafeDepth;
		EffectiveDepth = MinSafeDepth;
	}

	const float Width = TanHalfHOR * EffectiveDepth * 2.0f;
	float LeftBound = (SafeZoneCenter.X + SafeZoneWidth.X) * Width;
	float RightBound = (SafeZoneCenter.X + SafeZoneWidth.Y) * Width;
	if (LeftBound > RightBound) { Swap(LeftBound, RightBound); }
	float BottomBound = (SafeZoneCenter.Y + SafeZoneHeight.X) * Width / AspectRatio;
	float TopBound = (SafeZoneCenter.Y + SafeZoneHeight.Y) * Width / AspectRatio;
	if (BottomBound > TopBound) { Swap(BottomBound, TopBound); }

	if (CameraSpacePivotPosition.Y < LeftBound)   MoveAmount.Y = CameraSpacePivotPosition.Y - LeftBound;
	if (CameraSpacePivotPosition.Y > RightBound)  MoveAmount.Y = CameraSpacePivotPosition.Y - RightBound;
	if (CameraSpacePivotPosition.Z < BottomBound) MoveAmount.Z = CameraSpacePivotPosition.Z - BottomBound;
	if (CameraSpacePivotPosition.Z > TopBound)    MoveAmount.Z = CameraSpacePivotPosition.Z - TopBound;

	return UKismetMathLibrary::GreaterGreater_VectorRotator(MoveAmount, CurrentPose.Rotation);
}

FRotator UComposableCameraScreenSpaceConstraintsNode::EnsureWithinBoundsRotation(const FVector& Pivot,
	const FComposableCameraPose& CurrentPose, float AspectRatio, float DegTanHalfHor)
{
	if (AspectRatio <= UE_KINDA_SMALL_NUMBER || DegTanHalfHor <= UE_KINDA_SMALL_NUMBER)
	{
		return FRotator::ZeroRotator;
	}

	const FVector Direction = Pivot - CurrentPose.Position;
	if (Direction.IsNearlyZero())
	{
		return FRotator::ZeroRotator;
	}

	FRotator DesiredRotation = CurrentPose.Rotation;
	const FVector CameraSpaceDirection = DesiredRotation.UnrotateVector(Direction);

	float MinX = SafeZoneCenter.X + SafeZoneWidth.X;
	float MaxX = SafeZoneCenter.X + SafeZoneWidth.Y;
	if (MinX > MaxX) { Swap(MinX, MaxX); }
	float MinY = SafeZoneCenter.Y + SafeZoneHeight.X;
	float MaxY = SafeZoneCenter.Y + SafeZoneHeight.Y;
	if (MinY > MaxY) { Swap(MinY, MaxY); }

	float ScreenPositionX = SafeZoneCenter.X;
	float ScreenPositionY = SafeZoneCenter.Y;
	if (CameraSpaceDirection.X > UE_KINDA_SMALL_NUMBER)
	{
		ScreenPositionX = FMath::Clamp(CameraSpaceDirection.Y / (2.0f * DegTanHalfHor * static_cast<float>(CameraSpaceDirection.X)), MinX, MaxX);
		ScreenPositionY = FMath::Clamp(CameraSpaceDirection.Z / (2.0f * DegTanHalfHor / AspectRatio * static_cast<float>(CameraSpaceDirection.X)), MinY, MaxY);
	}
	else
	{
		// Pivot is on or behind the camera plane: avoid division by <= 0 (NaN / mirrored sign)
		// and steer toward the nearest safe-zone edge matching the pivot's lateral/vertical side.
		ScreenPositionX = (CameraSpaceDirection.Y >= 0.0) ? MaxX : MinX;
		ScreenPositionY = (CameraSpaceDirection.Z >= 0.0) ? MaxY : MinY;
	}

	auto [Pitch, Yaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
		DegTanHalfHor,
		AspectRatio,
		Direction,
		ScreenPositionX,
		ScreenPositionY,
		static_cast<float>(CurrentPose.Rotation.Yaw));

	DesiredRotation.Yaw = Yaw;
	DesiredRotation.Pitch = Pitch;
	return (DesiredRotation - CurrentPose.Rotation).GetNormalized();
}

std::pair<float, float> UComposableCameraScreenSpaceConstraintsNode::GetTanHalfHORAndAspectRatio(
	const FComposableCameraPose& OutCameraPose)
{
	FIntPoint ViewportSize;
	UE::ComposableCameras::TryGetEffectiveViewportSize(OwningPlayerCameraManager, ViewportSize);
	const int32 ViewportX = FMath::Max(1, ViewportSize.X);
	const int32 ViewportY = FMath::Max(1, ViewportSize.Y);

	const float EffectiveFOV = static_cast<float>(OutCameraPose.GetEffectiveFieldOfView());
	float DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
	float AspectRatio = static_cast<float>(ViewportX) / static_cast<float>(ViewportY);

	const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
	const float PoseSensorAspect = (OutCameraPose.SensorWidth > UE_KINDA_SMALL_NUMBER && OutCameraPose.SensorHeight > UE_KINDA_SMALL_NUMBER)
		? (OutCameraPose.SensorWidth * FMath::Max(0.01f, OutCameraPose.SqueezeFactor) / OutCameraPose.SensorHeight)
		: 1.777778f;
	const float CameraAspect = OutCameraPose.ConstrainAspectRatio
		? FMath::Max(PoseSensorAspect, 1e-3f)
		: FMath::Max(LensConfig.AspectRatio > UE_KINDA_SMALL_NUMBER ? LensConfig.AspectRatio : PoseSensorAspect, 1e-3f);
	const bool bConstrain = OutCameraPose.ConstrainAspectRatio || (OwningEvaluator && LensConfig.bConstrainAspectRatio);
	const bool bOverrideAxis = OutCameraPose.OverrideAspectRatioAxisConstraint || (OwningEvaluator && LensConfig.bOverrideAspectRatioAxisConstraint);
	const EAspectRatioAxisConstraint AxisConstraint = OutCameraPose.OverrideAspectRatioAxisConstraint
		? OutCameraPose.AspectRatioAxisConstraint.GetValue()
		: LensConfig.AspectRatioAxisConstraint.GetValue();

	if (!bConstrain)
	{
		if (bOverrideAxis)
		{
			switch (AxisConstraint)
			{
			case AspectRatio_MaintainXFOV:
				DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
				break;
			case AspectRatio_MaintainYFOV:
				DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f) / CameraAspect * AspectRatio;
				break;
			case AspectRatio_MajorAxisFOV:
				DegTanHalfHOR = (ViewportX > ViewportY)
					? UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f)
					: (UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f) / CameraAspect * AspectRatio);
				break;
			default:
				DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
				break;
			}
		}
	}
	else
	{
		AspectRatio = CameraAspect;
	}

	return { DegTanHalfHOR, AspectRatio };
}

bool UComposableCameraScreenSpaceConstraintsNode::TryResolveCurrentPivot(FVector& OutPivot) const
{
	AActor* InPivotActor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	if (IsValid(InPivotActor))
	{
		OutPivot = InPivotActor->GetActorLocation();
		return true;
	}
	return false;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraScreenSpaceConstraintsNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowScreenSpaceConstraintsGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	constexpr uint8 KForeground = 1;
	FVector Pivot = FVector::ZeroVector;
	if (!TryResolveCurrentPivot(Pivot))
	{
		if (!bHasValidPivotPosition)
		{
			return;
		}
		Pivot = LastValidPivotPosition;
	}
	Draw.DrawSphere(Pivot, /*Radius=*/8.f, FComposableCameraViewportDebugColors::ScreenSpaceConstraints(),
		/*Alpha=*/100, KForeground, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Screen Constraints"));
}

namespace
{
	/** Filled translucent rect - Canvas equivalent of AHUD::DrawRect. */
	void DrawScreenSpaceConstraintsCanvasRect(UCanvas* Canvas, float X, float Y, float W, float H, const FLinearColor& Color)
	{
		FCanvasTileItem Tile(FVector2D(X, Y), FVector2D(W, H), Color);
		Tile.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Tile);
	}
}

void UComposableCameraScreenSpaceConstraintsNode::DrawNodeDebug2D(UCanvas* Canvas, APlayerController* PC) const
{
	if (!Canvas) { return; }
	if (CVarShowScreenSpaceConstraintsGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()) { return; }
	if (!OwningEvaluator) { return; }
	const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();

	// Exact port of the original HUD-PostRender path, adapted to the
	// UCanvas* + PC* signature of DrawNodeDebug2D. The constrained-aspect-
	// ratio branch uses LocalPlayer projection data for the letterbox
	// offset; if you simplify to a single branch you get the safe-zone
	// drawn in the wrong place in windowed PIE with a pillar-boxed view.
	constexpr FLinearColor RectColor        (1.0f, 0.85f, 0.92f, 0.8f);
	constexpr FLinearColor CenterColor      (1.0f, 0.80f, 0.88f, 0.8f);
	constexpr FLinearColor PivotCenterColor (1.0f, 0.70f, 0.82f, 0.8f);
	constexpr float Radius = 5.0f;

	const int32 ScreenWidth  = Canvas->SizeX;
	const int32 ScreenHeight = Canvas->SizeY;
	if (ScreenWidth <= 0 || ScreenHeight <= 0) { return; }

	const FComposableCameraPose EvalPose = GetEvaluatedCameraPose();
	const bool bConstrain = EvalPose.ConstrainAspectRatio || LensConfig.bConstrainAspectRatio;
	const float PoseSensorAspect = (EvalPose.SensorWidth > UE_KINDA_SMALL_NUMBER && EvalPose.SensorHeight > UE_KINDA_SMALL_NUMBER)
		? (EvalPose.SensorWidth * FMath::Max(0.01f, EvalPose.SqueezeFactor) / EvalPose.SensorHeight)
		: 1.777778f;
	const float EffectiveAspect = FMath::Max(
		EvalPose.ConstrainAspectRatio ? PoseSensorAspect : (LensConfig.AspectRatio > UE_KINDA_SMALL_NUMBER ? LensConfig.AspectRatio : PoseSensorAspect),
		1e-3f);

	FVector Pivot = FVector::ZeroVector;
	const bool bResolvedLive = TryResolveCurrentPivot(Pivot);
	const bool bHasPivot = bResolvedLive || bHasValidPivotPosition;
	if (!bResolvedLive && bHasValidPivotPosition)
	{
		Pivot = LastValidPivotPosition;
	}

	if (!bConstrain)
	{
		const float ScreenX = (SafeZoneCenter.X + 0.5f + SafeZoneWidth.X)  * ScreenWidth;
		const float ScreenY = (-SafeZoneCenter.Y + 0.5f - SafeZoneHeight.Y) * ScreenHeight;
		const float ScreenW = (SafeZoneWidth.Y  - SafeZoneWidth.X)  * ScreenWidth;
		const float ScreenH = (SafeZoneHeight.Y - SafeZoneHeight.X) * ScreenHeight;
		DrawScreenSpaceConstraintsCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

		const float CenterX = (SafeZoneCenter.X + 0.5f) * ScreenWidth;
		const float CenterY = (-SafeZoneCenter.Y + 0.5f) * ScreenHeight;
		DrawScreenSpaceConstraintsCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

		FVector2D ScreenPosition;
		if (bHasPivot && PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition))
		{
			DrawScreenSpaceConstraintsCanvasRect(Canvas,
				ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
				2.f * Radius, 2.f * Radius, PivotCenterColor);
		}
	}
	else
	{
		const float ViewportAspectRatio = static_cast<float>(ScreenWidth) / static_cast<float>(ScreenHeight);
		const float AspectRatio = EffectiveAspect;

		float ClampedScreenWidth  = ScreenWidth;
		float ClampedScreenHeight = ScreenHeight;
		if (ViewportAspectRatio > AspectRatio)
		{
			ClampedScreenWidth = ScreenHeight * AspectRatio;
		}
		else
		{
			ClampedScreenHeight = ScreenWidth / AspectRatio;
		}

		FVector2D ScreenOffset = FVector2D::ZeroVector;
		ULocalPlayer* const LP = PC ? PC->GetLocalPlayer() : nullptr;
		if (LP && LP->ViewportClient)
		{
			FSceneViewProjectionData ProjectionData;
			LP->GetProjectionData(LP->ViewportClient->Viewport, ProjectionData);
			ScreenOffset = FVector2D(ProjectionData.GetConstrainedViewRect().Min);
		}

		const float RatioX = ClampedScreenWidth  / ScreenWidth;
		const float RatioY = ClampedScreenHeight / ScreenHeight;

		const float ScreenX = (SafeZoneCenter.X * RatioX + 0.5f + SafeZoneWidth.X  * RatioX) * ScreenWidth  - ScreenOffset.X;
		const float ScreenY = (-SafeZoneCenter.Y * RatioY + 0.5f - SafeZoneHeight.Y * RatioY) * ScreenHeight - ScreenOffset.Y;
		const float ScreenW = (SafeZoneWidth.Y  * RatioX - SafeZoneWidth.X  * RatioX) * ScreenWidth;
		const float ScreenH = (SafeZoneHeight.Y * RatioY - SafeZoneHeight.X * RatioY) * ScreenHeight;
		DrawScreenSpaceConstraintsCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

		const float CenterX = (SafeZoneCenter.X  * RatioX + 0.5f) * ScreenWidth  - ScreenOffset.X;
		const float CenterY = (-SafeZoneCenter.Y * RatioY + 0.5f) * ScreenHeight - ScreenOffset.Y;
		DrawScreenSpaceConstraintsCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

		FVector2D ScreenPosition;
		if (bHasPivot && PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition, /*bPlayerViewportRelative=*/true))
		{
			DrawScreenSpaceConstraintsCanvasRect(Canvas,
				ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
				2.f * Radius, 2.f * Radius, PivotCenterColor);
		}
	}
}
#endif

namespace
{
	class FScreenSpaceConstraintsNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraScreenSpaceConstraintsNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> PivotActorSourceIn;
		TComposableCameraNodeActorInput<AActor> PivotActorIn;
		TComposableCameraNodeEnumInput<EComposableCameraScreenSpaceMethod> MethodIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneCenterIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneWidthIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneHeightIn;

		FVector LastValidPivotPosition = FVector::ZeroVector;
		bool bHasValidPivotPosition = false;

		bool TryResolvePivot(const FComposableCameraRuntimeDataBlock* DB, FVector& OutPivot) const
		{
			AActor* InPivotActor = ComposableCameraSystem::ResolveActorInput(
				PivotActorSourceIn.Get(DB),
				PivotActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());
			if (IsValid(InPivotActor))
			{
				OutPivot = InPivotActor->GetActorLocation();
				return true;
			}
			return false;
		}

		std::pair<float, float> ComputeProjectionMetrics(const FComposableCameraPose& OutCameraPose) const
		{
			FIntPoint ViewportSize;
			UE::ComposableCameras::TryGetEffectiveViewportSize(GetOwningPlayerCameraManager(), ViewportSize);
			const int32 ViewportX = FMath::Max(1, ViewportSize.X);
			const int32 ViewportY = FMath::Max(1, ViewportSize.Y);

			const float EffectiveFOV = static_cast<float>(OutCameraPose.GetEffectiveFieldOfView());
			float DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
			float AspectRatio = static_cast<float>(ViewportX) / static_cast<float>(ViewportY);

			const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
			const float PoseSensorAspect = (OutCameraPose.SensorWidth > UE_KINDA_SMALL_NUMBER && OutCameraPose.SensorHeight > UE_KINDA_SMALL_NUMBER)
				? (OutCameraPose.SensorWidth * FMath::Max(0.01f, OutCameraPose.SqueezeFactor) / OutCameraPose.SensorHeight)
				: 1.777778f;
			const float CameraAspect = OutCameraPose.ConstrainAspectRatio
				? FMath::Max(PoseSensorAspect, 1e-3f)
				: FMath::Max(LensConfig.AspectRatio > UE_KINDA_SMALL_NUMBER ? LensConfig.AspectRatio : PoseSensorAspect, 1e-3f);
			const bool bConstrain = OutCameraPose.ConstrainAspectRatio || (GetOwningEvaluator() && LensConfig.bConstrainAspectRatio);
			const bool bOverrideAxis = OutCameraPose.OverrideAspectRatioAxisConstraint || (GetOwningEvaluator() && LensConfig.bOverrideAspectRatioAxisConstraint);
			const EAspectRatioAxisConstraint AxisConstraint = OutCameraPose.OverrideAspectRatioAxisConstraint
				? OutCameraPose.AspectRatioAxisConstraint.GetValue()
				: LensConfig.AspectRatioAxisConstraint.GetValue();

			if (!bConstrain)
			{
				if (bOverrideAxis)
				{
					switch (AxisConstraint)
					{
					case AspectRatio_MaintainXFOV:
						DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
						break;
					case AspectRatio_MaintainYFOV:
						DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f) / CameraAspect * AspectRatio;
						break;
					case AspectRatio_MajorAxisFOV:
						DegTanHalfHOR = (ViewportX > ViewportY)
							? UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f)
							: (UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f) / CameraAspect * AspectRatio);
						break;
					default:
						DegTanHalfHOR = UKismetMathLibrary::DegTan(EffectiveFOV / 2.0f);
						break;
					}
				}
			}
			else
			{
				AspectRatio = CameraAspect;
			}
			return { DegTanHalfHOR, AspectRatio };
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("PivotActorSource"), PivotActorSourceIn, T->PivotActorSource);
			Binder.BindActorInput(TEXT("PivotActor"), PivotActorIn, T->PivotActor.Get());
			Binder.BindEnumInput(TEXT("Method"), MethodIn, T->Method);
			Binder.BindInput(TEXT("SafeZoneCenter"), SafeZoneCenterIn, T->SafeZoneCenter);
			Binder.BindInput(TEXT("SafeZoneWidth"), SafeZoneWidthIn, T->SafeZoneWidth);
			Binder.BindInput(TEXT("SafeZoneHeight"), SafeZoneHeightIn, T->SafeZoneHeight);
		}

		virtual void OnInitialize() override
		{
			LastValidPivotPosition = FVector::ZeroVector;
			bHasValidPivotPosition = false;
		}

		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			FVector Pivot = FVector::ZeroVector;
			if (TryResolvePivot(DB, Pivot))
			{
				LastValidPivotPosition = Pivot;
				bHasValidPivotPosition = true;
			}
			else if (bHasValidPivotPosition)
			{
				Pivot = LastValidPivotPosition;
			}
			else
			{
				return;
			}

			const FVector2D Center = SafeZoneCenterIn.Get(DB);
			const FVector2D ZoneW = SafeZoneWidthIn.Get(DB);
			const FVector2D ZoneH = SafeZoneHeightIn.Get(DB);
			auto [DegTanHalfHOR, AspectRatio] = ComputeProjectionMetrics(OutCameraPose);
			if (AspectRatio <= UE_KINDA_SMALL_NUMBER || DegTanHalfHOR <= UE_KINDA_SMALL_NUMBER)
			{
				return;
			}

			const EComposableCameraScreenSpaceMethod ActiveMethod = MethodIn.Get(DB);
			if (ActiveMethod == EComposableCameraScreenSpaceMethod::Translate)
			{
				const FVector CameraSpacePivotPosition = UKismetMathLibrary::LessLess_VectorRotator(Pivot - OutCameraPose.Position, OutCameraPose.Rotation);
				constexpr float MinSafeDepth = 1.0f;
				FVector MoveAmount = FVector::ZeroVector;
				float EffectiveDepth = static_cast<float>(CameraSpacePivotPosition.X);
				if (EffectiveDepth < MinSafeDepth)
				{
					MoveAmount.X = CameraSpacePivotPosition.X - MinSafeDepth;
					EffectiveDepth = MinSafeDepth;
				}

				const float Width = DegTanHalfHOR * EffectiveDepth * 2.0f;
				float LeftBound = static_cast<float>(Center.X + ZoneW.X) * Width;
				float RightBound = static_cast<float>(Center.X + ZoneW.Y) * Width;
				if (LeftBound > RightBound) { Swap(LeftBound, RightBound); }
				float BottomBound = static_cast<float>(Center.Y + ZoneH.X) * Width / AspectRatio;
				float TopBound = static_cast<float>(Center.Y + ZoneH.Y) * Width / AspectRatio;
				if (BottomBound > TopBound) { Swap(BottomBound, TopBound); }

				if (CameraSpacePivotPosition.Y < LeftBound)   MoveAmount.Y = CameraSpacePivotPosition.Y - LeftBound;
				if (CameraSpacePivotPosition.Y > RightBound)  MoveAmount.Y = CameraSpacePivotPosition.Y - RightBound;
				if (CameraSpacePivotPosition.Z < BottomBound) MoveAmount.Z = CameraSpacePivotPosition.Z - BottomBound;
				if (CameraSpacePivotPosition.Z > TopBound)    MoveAmount.Z = CameraSpacePivotPosition.Z - TopBound;

				OutCameraPose.Position += UKismetMathLibrary::GreaterGreater_VectorRotator(MoveAmount, OutCameraPose.Rotation);
			}
			else if (ActiveMethod == EComposableCameraScreenSpaceMethod::Rotate)
			{
				const FVector Direction = Pivot - OutCameraPose.Position;
				if (Direction.IsNearlyZero())
				{
					return;
				}

				FRotator DesiredRotation = OutCameraPose.Rotation;
				const FVector CameraSpaceDirection = DesiredRotation.UnrotateVector(Direction);

				float MinX = static_cast<float>(Center.X + ZoneW.X);
				float MaxX = static_cast<float>(Center.X + ZoneW.Y);
				if (MinX > MaxX) { Swap(MinX, MaxX); }
				float MinY = static_cast<float>(Center.Y + ZoneH.X);
				float MaxY = static_cast<float>(Center.Y + ZoneH.Y);
				if (MinY > MaxY) { Swap(MinY, MaxY); }

				float ScreenPositionX = static_cast<float>(Center.X);
				float ScreenPositionY = static_cast<float>(Center.Y);
				if (CameraSpaceDirection.X > UE_KINDA_SMALL_NUMBER)
				{
					ScreenPositionX = FMath::Clamp(static_cast<float>(CameraSpaceDirection.Y) / (2.0f * DegTanHalfHOR * static_cast<float>(CameraSpaceDirection.X)), MinX, MaxX);
					ScreenPositionY = FMath::Clamp(static_cast<float>(CameraSpaceDirection.Z) / (2.0f * DegTanHalfHOR / AspectRatio * static_cast<float>(CameraSpaceDirection.X)), MinY, MaxY);
				}
				else
				{
					ScreenPositionX = (CameraSpaceDirection.Y >= 0.0) ? MaxX : MinX;
					ScreenPositionY = (CameraSpaceDirection.Z >= 0.0) ? MaxY : MinY;
				}

				auto [Pitch, Yaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
					DegTanHalfHOR,
					AspectRatio,
					Direction,
					ScreenPositionX,
					ScreenPositionY,
					static_cast<float>(OutCameraPose.Rotation.Yaw));

				DesiredRotation.Yaw = Yaw;
				DesiredRotation.Pitch = Pitch;
				OutCameraPose.Rotation = (OutCameraPose.Rotation + (DesiredRotation - OutCameraPose.Rotation).GetNormalized()).GetNormalized();
			}
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool) const override
		{
			if (CVarShowScreenSpaceConstraintsGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			constexpr uint8 KForeground = 1;
			FVector Pivot = FVector::ZeroVector;
			if (!TryResolvePivot(GetDataBlock(), Pivot))
			{
				if (!bHasValidPivotPosition)
				{
					return;
				}
				Pivot = LastValidPivotPosition;
			}
			Draw.DrawSphere(Pivot, /*Radius=*/8.f, FComposableCameraViewportDebugColors::ScreenSpaceConstraints(),
				/*Alpha=*/100, KForeground, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Screen Constraints"));
		}

		virtual void OnDrawDebug2D(UCanvas* Canvas, APlayerController* PC) const override
		{
			if (!Canvas || !GetOwningEvaluator())
			{
				return;
			}
			if (CVarShowScreenSpaceConstraintsGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos())
			{
				return;
			}

			const int32 ScreenWidth = Canvas->SizeX;
			const int32 ScreenHeight = Canvas->SizeY;
			if (ScreenWidth <= 0 || ScreenHeight <= 0)
			{
				return;
			}

			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector2D Center = SafeZoneCenterIn.Get(DB);
			const FVector2D ZoneW = SafeZoneWidthIn.Get(DB);
			const FVector2D ZoneH = SafeZoneHeightIn.Get(DB);

			FVector Pivot = FVector::ZeroVector;
			const bool bResolvedLive = TryResolvePivot(DB, Pivot);
			const bool bHasPivot = bResolvedLive || bHasValidPivotPosition;
			if (!bResolvedLive && bHasValidPivotPosition)
			{
				Pivot = LastValidPivotPosition;
			}

			const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
			const FComposableCameraPose EvalPose = GetEvaluatedCameraPose();
			const bool bConstrain = EvalPose.ConstrainAspectRatio || LensConfig.bConstrainAspectRatio;
			const float PoseSensorAspect = (EvalPose.SensorWidth > UE_KINDA_SMALL_NUMBER && EvalPose.SensorHeight > UE_KINDA_SMALL_NUMBER)
				? (EvalPose.SensorWidth * FMath::Max(0.01f, EvalPose.SqueezeFactor) / EvalPose.SensorHeight)
				: 1.777778f;
			const float EffectiveAspect = FMath::Max(
				EvalPose.ConstrainAspectRatio ? PoseSensorAspect : (LensConfig.AspectRatio > UE_KINDA_SMALL_NUMBER ? LensConfig.AspectRatio : PoseSensorAspect),
				1e-3f);

			constexpr FLinearColor RectColor(1.0f, 0.85f, 0.92f, 0.8f);
			constexpr FLinearColor CenterColor(1.0f, 0.80f, 0.88f, 0.8f);
			constexpr FLinearColor PivotCenterColor(1.0f, 0.70f, 0.82f, 0.8f);
			constexpr float Radius = 5.0f;

			if (!bConstrain)
			{
				const float ScreenX = static_cast<float>(Center.X + 0.5 + ZoneW.X) * ScreenWidth;
				const float ScreenY = static_cast<float>(-Center.Y + 0.5 - ZoneH.Y) * ScreenHeight;
				const float ScreenW = static_cast<float>(ZoneW.Y - ZoneW.X) * ScreenWidth;
				const float ScreenH = static_cast<float>(ZoneH.Y - ZoneH.X) * ScreenHeight;
				DrawScreenSpaceConstraintsCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

				const float CenterX = static_cast<float>(Center.X + 0.5) * ScreenWidth;
				const float CenterY = static_cast<float>(-Center.Y + 0.5) * ScreenHeight;
				DrawScreenSpaceConstraintsCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

				FVector2D ScreenPosition;
				if (bHasPivot && PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition))
				{
					DrawScreenSpaceConstraintsCanvasRect(Canvas,
						ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
						2.f * Radius, 2.f * Radius, PivotCenterColor);
				}
			}
			else
			{
				const float ViewportAspectRatio = static_cast<float>(ScreenWidth) / static_cast<float>(ScreenHeight);
				float ClampedScreenWidth = static_cast<float>(ScreenWidth);
				float ClampedScreenHeight = static_cast<float>(ScreenHeight);
				if (ViewportAspectRatio > EffectiveAspect)
				{
					ClampedScreenWidth = ScreenHeight * EffectiveAspect;
				}
				else
				{
					ClampedScreenHeight = ScreenWidth / EffectiveAspect;
				}

				FVector2D ScreenOffset = FVector2D::ZeroVector;
				ULocalPlayer* const LP = PC ? PC->GetLocalPlayer() : nullptr;
				if (LP && LP->ViewportClient)
				{
					FSceneViewProjectionData ProjectionData;
					LP->GetProjectionData(LP->ViewportClient->Viewport, ProjectionData);
					ScreenOffset = FVector2D(ProjectionData.GetConstrainedViewRect().Min);
				}

				const float RatioX = ClampedScreenWidth / ScreenWidth;
				const float RatioY = ClampedScreenHeight / ScreenHeight;

				const float ScreenX = (static_cast<float>(Center.X) * RatioX + 0.5f + static_cast<float>(ZoneW.X) * RatioX) * ScreenWidth - ScreenOffset.X;
				const float ScreenY = (-static_cast<float>(Center.Y) * RatioY + 0.5f - static_cast<float>(ZoneH.Y) * RatioY) * ScreenHeight - ScreenOffset.Y;
				const float ScreenW = (static_cast<float>(ZoneW.Y) * RatioX - static_cast<float>(ZoneW.X) * RatioX) * ScreenWidth;
				const float ScreenH = (static_cast<float>(ZoneH.Y) * RatioY - static_cast<float>(ZoneH.X) * RatioY) * ScreenHeight;
				DrawScreenSpaceConstraintsCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

				const float CenterX = (static_cast<float>(Center.X) * RatioX + 0.5f) * ScreenWidth - ScreenOffset.X;
				const float CenterY = (-static_cast<float>(Center.Y) * RatioY + 0.5f) * ScreenHeight - ScreenOffset.Y;
				DrawScreenSpaceConstraintsCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

				FVector2D ScreenPosition;
				if (bHasPivot && PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition, /*bPlayerViewportRelative=*/true))
				{
					DrawScreenSpaceConstraintsCanvasRect(Canvas,
						ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
						2.f * Radius, 2.f * Radius, PivotCenterColor);
				}
			}
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraScreenSpaceConstraintsNode, FScreenSpaceConstraintsNodeEvaluator)
