// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraScreenSpacePivotNode.h"

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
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
	static TAutoConsoleVariable<int32> CVarShowScreenSpacePivotGizmo(
		TEXT("CCS.Debug.Viewport.ScreenSpacePivot"),
		0,
		TEXT("Show ScreenSpacePivotNode debug: teal sphere at world pivot (3D) +\n")
		TEXT("2D HUD overlay with the safe-zone rectangle, its center marker, and\n")
		TEXT("the projected pivot marker. Requires `CCS.Debug.Viewport 1`. The\n")
		TEXT("2D overlay only draws during PIE possessed play / standalone (the\n")
		TEXT("HUD pass doesn't fire during F8 eject); 3D sphere works everywhere."),
		ECVF_Default);
}
#endif

void UComposableCameraScreenSpacePivotNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	XInterpolator_T = TranslationParams.XInterpolator ? TranslationParams.XInterpolator->BuildDoubleInterpolator() : nullptr;
	YInterpolator_T = TranslationParams.YInterpolator ? TranslationParams.YInterpolator->BuildDoubleInterpolator() : nullptr;
	ZInterpolator_T = TranslationParams.ZInterpolator ? TranslationParams.ZInterpolator->BuildDoubleInterpolator() : nullptr;
	YawInterpolator_T = RotationParams.YawInterpolator ? RotationParams.YawInterpolator->BuildDoubleInterpolator() : nullptr;
	PitchInterpolator_T = RotationParams.PitchInterpolator ? RotationParams.PitchInterpolator->BuildDoubleInterpolator() : nullptr;
}

void UComposableCameraScreenSpacePivotNode::OnTickNode_Implementation(float DeltaTime,
                                                                      const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	FVector Pivot = GetCurrentPivot();
	
	if (Method == EComposableCameraScreenSpaceMethod::Translate)
	{
		FVector TranslateAmount = GetScreenSpaceTranslateAmount(Pivot, OutCameraPose, DeltaTime);

		// Write into OutCameraPose (preserve upstream same-frame position nodes)
		OutCameraPose.Position += TranslateAmount;
	}
	else if (Method == EComposableCameraScreenSpaceMethod::Rotate)
	{
		FRotator RotateAmount = GetScreenSpaceRotateAmount(Pivot, OutCameraPose, DeltaTime);

		// Write into OutCameraPose
		OutCameraPose.Rotation = (OutCameraPose.Rotation + RotateAmount).GetNormalized();
	}
}

void UComposableCameraScreenSpacePivotNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// NOTE: PivotSource and Method are declared as pins with bDefaultAsPin = false
	// so they render in the Details panel by default (design-time choice), but
	// remain individually promotable per-instance via the pin override toggle.
	// All pin names match their backing UPROPERTY FNames verbatim so the node
	// Details customization pairs them into single unified rows.

	// Input: PivotSource - selects WorldPosition vs ActorPosition pivot resolution.
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotSource");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotSource", "Pivot Source");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraScreenSpacePivotSource>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(PivotSource)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotSourceTip",
		"Selects whether the pivot is read from PivotWorldPosition (WorldPosition) or derived from PivotActor + PivotWorldUpOffset (ActorPosition).");
	OutPins.Add(PinDecl);

	// Input: PivotActorSource - consumed when PivotSource == ActorPosition.
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotActorSource");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotActorSource", "Pivot Actor Source");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(PivotActorSource)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotActorSourceTip",
		"Selects whether PivotActor comes from the controller's controlled pawn or an explicit actor when PivotSource is ActorPosition.");
	OutPins.Add(PinDecl);

	// Input: PivotWorldPosition - consumed when PivotSource == WorldPosition.
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotWorldPosition");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotWorldPosition", "Pivot World Position");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector3D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PivotWorldPosition.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotWorldPositionTip",
		"Pivot in world space. Used when PivotSource == WorldPosition.");
	OutPins.Add(PinDecl);

	// Input: PivotActor - consumed when PivotSource == ActorPosition.
	PinDecl.PinName = TEXT("PivotActor");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotActor", "Pivot Actor");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Actor;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotActorTip",
		"Actor whose world location supplies the pivot. Used when PivotSource == ActorPosition.");
	OutPins.Add(PinDecl);

	// Input: PivotWorldUpOffset - consumed when PivotSource == ActorPosition.
	PinDecl.PinName = TEXT("PivotWorldUpOffset");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotWorldUpOffset", "Pivot World Up Offset");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(PivotWorldUpOffset);
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "PivotWorldUpOffsetTip",
		"World-up offset added to PivotActor->GetActorLocation(). Used when PivotSource == ActorPosition.");
	OutPins.Add(PinDecl);

	// Input: Method - Translate vs Rotate strategy for keeping the pivot on-screen.
	PinDecl = {};
	PinDecl.PinName = TEXT("Method");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "Method", "Method");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraScreenSpaceMethod>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(Method)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "MethodTip",
		"How to keep the pivot within the safe zone - Translate moves the camera, Rotate turns the camera.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneCenter
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneCenter");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneCenter", "Safe Zone Center");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneCenter.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneCenterTip", "Screen space safe zone center.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneWidth
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneWidth");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneWidth", "Safe Zone Width");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneWidth.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneWidthTip", "Safe zone width bounds.");
	OutPins.Add(PinDecl);

	// Input: SafeZoneHeight
	PinDecl = {};
	PinDecl.PinName = TEXT("SafeZoneHeight");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneHeight", "Safe Zone Height");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector2D;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = SafeZoneHeight.ToString();
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "SafeZoneHeightTip", "Safe zone height bounds.");
	OutPins.Add(PinDecl);

	// Input: TranslationParams.CameraDistance
	PinDecl = {};
	PinDecl.PinName = TEXT("TranslationParams.CameraDistance");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "CameraDistance", "Translation Params: Camera Distance");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(TranslationParams.CameraDistance);
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraScreenSpacePivotNode", "CameraDistanceTip", "Desired camera distance to the pivot in Translate mode.");
	OutPins.Add(PinDecl);
}


FVector UComposableCameraScreenSpacePivotNode::GetScreenSpaceTranslateAmount(const FVector& Pivot,
                                                                             const FComposableCameraPose& OutCameraPose, float DeltaTime)
{
	double CameraDistance = TranslationParams.CameraDistance;
	FVector CameraPosition = OutCameraPose.Position;
	FRotator CameraRotation = OutCameraPose.Rotation;
	FVector CameraSpacePivotPosition = UKismetMathLibrary::LessLess_VectorRotator(Pivot - CameraPosition, CameraRotation);
	
	// Calculate camera space damped X axis (camera distance) offset.
	double CameraSpaceDampedXOffset = CameraSpacePivotPosition.X - CameraDistance;

	if (XInterpolator_T)
	{
		XInterpolator_T->Reset(0, CameraSpaceDampedXOffset);
		CameraSpaceDampedXOffset = XInterpolator_T->Run(DeltaTime);
	}
	
	// Get aspect ratio and tangent of half horizontal FOV.
	auto [DegTanHalfHOR, AspectRatio] =
		GetTanHalfHORAndAspectRatio(OutCameraPose);
	if (AspectRatio <= UE_KINDA_SMALL_NUMBER || DegTanHalfHOR <= UE_KINDA_SMALL_NUMBER)
	{
		return FVector::ZeroVector;
	}

	// Get the expected camera distance, clamped strictly into the front hemisphere.
	constexpr double MinSafeCameraDistance = 1.0;
	CameraDistance = CameraSpacePivotPosition.X - CameraSpaceDampedXOffset;
	if (CameraDistance < MinSafeCameraDistance)
	{
		CameraDistance = MinSafeCameraDistance;
		CameraSpaceDampedXOffset = CameraSpacePivotPosition.X - MinSafeCameraDistance;
	}

	// Calculate camera space damped Y/Z axis (camera distance) offset.
	float W = DegTanHalfHOR * CameraDistance * 2.0f;
	float DesiredCameraSpaceY = W * SafeZoneCenter.X;
	float DesiredCameraSpaceZ = W / AspectRatio * SafeZoneCenter.Y;
	
	double CameraSpaceDampedYOffset = CameraSpacePivotPosition.Y - DesiredCameraSpaceY;
	double CameraSpaceDampedZOffset = CameraSpacePivotPosition.Z - DesiredCameraSpaceZ;

	if (YInterpolator_T)
	{
		YInterpolator_T->Reset(0, CameraSpaceDampedYOffset);
		CameraSpaceDampedYOffset = YInterpolator_T->Run(DeltaTime);
	}
	if (ZInterpolator_T)
	{
		ZInterpolator_T->Reset(0, CameraSpaceDampedZOffset);
		CameraSpaceDampedZOffset = ZInterpolator_T->Run(DeltaTime);
	}

	// Ensure the pivot is within safe zone.
	FVector CameraSpaceDampedOffset { CameraSpaceDampedXOffset, CameraSpaceDampedYOffset, CameraSpaceDampedZOffset };
	EnsureWithinBoundsTranslation(CameraSpacePivotPosition, CameraSpaceDampedOffset, AspectRatio, DegTanHalfHOR, CameraDistance);

	// Convert to world space offset.
	return UKismetMathLibrary::GreaterGreater_VectorRotator(CameraSpaceDampedOffset, CameraRotation);
}

FRotator UComposableCameraScreenSpacePivotNode::GetScreenSpaceRotateAmount(const FVector& Pivot,
                                                                           const FComposableCameraPose& OutCameraPose, float DeltaTime)
{
	FRotator CameraRotation = OutCameraPose.Rotation;
	FVector CameraPosition = OutCameraPose.Position;

	const FVector Direction = Pivot - CameraPosition;

	// Get aspect ratio and tangent of half horizontal FOV.
	auto [DegTanHalfHOR, AspectRatio] =
		GetTanHalfHORAndAspectRatio(OutCameraPose);

	// Solve for the (Pitch, Yaw) that places the pivot at SafeZoneCenter.
	auto [Pitch, Yaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
		DegTanHalfHOR,
		AspectRatio,
		Direction,
		SafeZoneCenter.X,
		SafeZoneCenter.Y,
		static_cast<float>(CameraRotation.Yaw));

	FRotator DesiredRotation = { Pitch, Yaw, 0.f };
	FRotator DeltaRotation = UKismetMathLibrary::NormalizedDeltaRotator(DesiredRotation, CameraRotation);
	
	// Calculate damped delta rotation.
	if (YawInterpolator_T)
	{
		YawInterpolator_T->Reset(0, DeltaRotation.Yaw);
		DeltaRotation.Yaw = YawInterpolator_T->Run(DeltaTime);
	}
	if (PitchInterpolator_T)
	{
		PitchInterpolator_T->Reset(0, DeltaRotation.Pitch);
		DeltaRotation.Pitch = PitchInterpolator_T->Run(DeltaTime);
	}

	EnsureWithinBoundsRotation(CameraRotation, Direction, DeltaRotation, AspectRatio, DegTanHalfHOR);

	return DeltaRotation;
}

void UComposableCameraScreenSpacePivotNode::EnsureWithinBoundsTranslation(const FVector& CameraSpacePivotPosition,
                                                                          FVector& CameraSpaceDampedOffset, const float& AspectRatio, const float& TanHalfHOR, const float& CameraDistance)
{
	if (AspectRatio <= UE_KINDA_SMALL_NUMBER || TanHalfHOR <= UE_KINDA_SMALL_NUMBER)
	{
		return;
	}
	FVector DesiredCameraSpacePivotPosition = CameraSpacePivotPosition - CameraSpaceDampedOffset;

	const float EffectiveDistance = FMath::Max(CameraDistance, 1.0f);
	const float Width = TanHalfHOR * EffectiveDistance * 2.0f;
	float LeftBound = (SafeZoneCenter.X + SafeZoneWidth.X) * Width;
	float RightBound = (SafeZoneCenter.X + SafeZoneWidth.Y) * Width;
	if (LeftBound > RightBound) { Swap(LeftBound, RightBound); }
	float BottomBound = (SafeZoneCenter.Y + SafeZoneHeight.X) * Width / AspectRatio;
	float TopBound = (SafeZoneCenter.Y + SafeZoneHeight.Y) * Width / AspectRatio;
	if (BottomBound > TopBound) { Swap(BottomBound, TopBound); }
	
	if (DesiredCameraSpacePivotPosition.Y < LeftBound)   CameraSpaceDampedOffset.Y += DesiredCameraSpacePivotPosition.Y - LeftBound;
	if (DesiredCameraSpacePivotPosition.Y > RightBound)  CameraSpaceDampedOffset.Y += DesiredCameraSpacePivotPosition.Y - RightBound;
	if (DesiredCameraSpacePivotPosition.Z < BottomBound) CameraSpaceDampedOffset.Z += DesiredCameraSpacePivotPosition.Z - BottomBound;
	if (DesiredCameraSpacePivotPosition.Z > TopBound)    CameraSpaceDampedOffset.Z += DesiredCameraSpacePivotPosition.Z - TopBound;
}

void UComposableCameraScreenSpacePivotNode::EnsureWithinBoundsRotation(const FRotator& CameraRotation, const FVector& Direction, FRotator& DeltaRotation,
	float AspectRatio, float DegTanHalfHor)
{
	if (AspectRatio <= UE_KINDA_SMALL_NUMBER || DegTanHalfHor <= UE_KINDA_SMALL_NUMBER || Direction.IsNearlyZero())
	{
		return;
	}
	FRotator DesiredRotation = (CameraRotation + DeltaRotation).GetNormalized();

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
		ScreenPositionX = (CameraSpaceDirection.Y >= 0.0) ? MaxX : MinX;
		ScreenPositionY = (CameraSpaceDirection.Z >= 0.0) ? MaxY : MinY;
	}

	auto [Pitch, Yaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
		DegTanHalfHor,
		AspectRatio,
		Direction,
		ScreenPositionX,
		ScreenPositionY,
		static_cast<float>(DesiredRotation.Yaw));

	DesiredRotation.Yaw = Yaw;
	DesiredRotation.Pitch = Pitch;
	DeltaRotation = (DesiredRotation - CameraRotation).GetNormalized();
}

std::pair<float, float> UComposableCameraScreenSpacePivotNode::GetTanHalfHORAndAspectRatio(const FComposableCameraPose& OutCameraPose)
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

FVector UComposableCameraScreenSpacePivotNode::GetCurrentPivot() const
{
	switch (PivotSource)
	{
	case EComposableCameraScreenSpacePivotSource::WorldPosition:
		return PivotWorldPosition;

	case EComposableCameraScreenSpacePivotSource::ActorPosition:
		{
			// Pin-matched UPROPERTYs are resolved by the base TickNode prologue.
			// Read the members here so Details-only defaults work the same as
			// promoted / wired pins.
			AActor* Actor = ComposableCameraSystem::ResolveActorInput(
				PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
			if (IsValid(Actor))
			{
				return Actor->GetActorLocation() + FVector::UpVector * PivotWorldUpOffset;
			}
			return PivotWorldPosition;
		}
	}

	// Defensive: new enum case added without a branch above.
	return FVector::ZeroVector;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraScreenSpacePivotNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowScreenSpacePivotGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	// Sphere at the resolved world pivot. `GetCurrentPivot()` returns either
	// `PivotWorldPosition` or `PivotActor->GetActorLocation() + up-offset`
	// depending on `PivotSource` - same resolution the tick path uses.
	constexpr uint8 KForeground = 1;
	const FVector Pivot = GetCurrentPivot();
	Draw.DrawSphere(Pivot, /*Radius=*/8.f, FComposableCameraViewportDebugColors::ScreenSpacePivot(),
		/*Alpha=*/100, KForeground, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Screen Pivot"));
}

namespace
{
	/** Filled translucent rect - Canvas equivalent of AHUD::DrawRect. */
	void DrawScreenSpacePivotCanvasRect(UCanvas* Canvas, float X, float Y, float W, float H, const FLinearColor& Color)
	{
		FCanvasTileItem Tile(FVector2D(X, Y), FVector2D(W, H), Color);
		Tile.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Tile);
	}
}

void UComposableCameraScreenSpacePivotNode::DrawNodeDebug2D(UCanvas* Canvas, APlayerController* PC) const
{
	if (!Canvas) { return; }
	if (CVarShowScreenSpacePivotGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()) { return; }
	if (!OwningEvaluator) { return; }
	const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();

	// Preserves the exact math of the original HUD-PostRender implementation.
	// The constrained-aspect-ratio branch in particular uses the LocalPlayer's
	// ProjectionData to account for the letterboxed viewport offset - if you
	// simplify to a single branch you get the safe-zone drawn in the wrong
	// place in letterboxed PIE sessions. Don't collapse the two cases.
	constexpr FLinearColor RectColor        (0.8f, 0.9f, 1.0f, 0.8f);
	constexpr FLinearColor CenterColor      (0.7f, 0.9f, 1.0f, 0.8f);
	constexpr FLinearColor PivotCenterColor (0.6f, 0.78f, 1.0f, 0.8f);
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

	const FVector Pivot = GetCurrentPivot();

	if (!bConstrain)
	{
		const float ScreenX = (SafeZoneCenter.X + 0.5f + SafeZoneWidth.X)  * ScreenWidth;
		const float ScreenY = (-SafeZoneCenter.Y + 0.5f - SafeZoneHeight.Y) * ScreenHeight;
		const float ScreenW = (SafeZoneWidth.Y  - SafeZoneWidth.X)  * ScreenWidth;
		const float ScreenH = (SafeZoneHeight.Y - SafeZoneHeight.X) * ScreenHeight;
		DrawScreenSpacePivotCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

		const float CenterX = (SafeZoneCenter.X + 0.5f) * ScreenWidth;
		const float CenterY = (-SafeZoneCenter.Y + 0.5f) * ScreenHeight;
		DrawScreenSpacePivotCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

		FVector2D ScreenPosition;
		if (PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition))
		{
			DrawScreenSpacePivotCanvasRect(Canvas,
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

		// Read the letterboxed-viewport offset via the LocalPlayer's projection
		// data - this is the step that keeps the rect aligned when PIE runs
		// windowed with a pillar-boxed game area.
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
		DrawScreenSpacePivotCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

		const float CenterX = (SafeZoneCenter.X  * RatioX + 0.5f) * ScreenWidth  - ScreenOffset.X;
		const float CenterY = (-SafeZoneCenter.Y * RatioY + 0.5f) * ScreenHeight - ScreenOffset.Y;
		DrawScreenSpacePivotCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

		FVector2D ScreenPosition;
		if (PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition, /*bPlayerViewportRelative=*/true))
		{
			DrawScreenSpacePivotCanvasRect(Canvas,
				ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
				2.f * Radius, 2.f * Radius, PivotCenterColor);
		}
	}
}
#endif

namespace
{
	class FScreenSpacePivotNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraScreenSpacePivotNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraScreenSpacePivotSource> PivotSourceIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> PivotActorSourceIn;
		TComposableCameraNodeInput<FVector> PivotWorldPositionIn;
		TComposableCameraNodeActorInput<AActor> PivotActorIn;
		TComposableCameraNodeInput<float> PivotWorldUpOffsetIn;
		TComposableCameraNodeEnumInput<EComposableCameraScreenSpaceMethod> MethodIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneCenterIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneWidthIn;
		TComposableCameraNodeInput<FVector2D> SafeZoneHeightIn;
		TComposableCameraNodeInput<double> CameraDistanceIn;

		TComposableCameraNodeInterpolatorInput<double> XInterp;
		TComposableCameraNodeInterpolatorInput<double> YInterp;
		TComposableCameraNodeInterpolatorInput<double> ZInterp;
		TComposableCameraNodeInterpolatorInput<double> YawInterp;
		TComposableCameraNodeInterpolatorInput<double> PitchInterp;

		FVector ResolvePivot(const FComposableCameraRuntimeDataBlock* DB) const
		{
			switch (PivotSourceIn.Get(DB))
			{
			case EComposableCameraScreenSpacePivotSource::WorldPosition:
				return PivotWorldPositionIn.Get(DB);
			case EComposableCameraScreenSpacePivotSource::ActorPosition:
			{
				AActor* Actor = ComposableCameraSystem::ResolveActorInput(
					PivotActorSourceIn.Get(DB),
					PivotActorIn.Get(DB),
					GetOwningPlayerCameraManager(),
					GetEvaluationContextOwner());
				if (IsValid(Actor))
				{
					return Actor->GetActorLocation() + FVector::UpVector * PivotWorldUpOffsetIn.Get(DB);
				}
				return PivotWorldPositionIn.Get(DB);
			}
			default:
				return FVector::ZeroVector;
			}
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
			Binder.BindEnumInput(TEXT("PivotSource"), PivotSourceIn, T->PivotSource);
			Binder.BindEnumInput(TEXT("PivotActorSource"), PivotActorSourceIn, T->PivotActorSource);
			Binder.BindInput(TEXT("PivotWorldPosition"), PivotWorldPositionIn, T->PivotWorldPosition);
			Binder.BindActorInput(TEXT("PivotActor"), PivotActorIn, T->PivotActor.Get());
			Binder.BindInput(TEXT("PivotWorldUpOffset"), PivotWorldUpOffsetIn, T->PivotWorldUpOffset);
			Binder.BindEnumInput(TEXT("Method"), MethodIn, T->Method);
			Binder.BindInput(TEXT("SafeZoneCenter"), SafeZoneCenterIn, T->SafeZoneCenter);
			Binder.BindInput(TEXT("SafeZoneWidth"), SafeZoneWidthIn, T->SafeZoneWidth);
			Binder.BindInput(TEXT("SafeZoneHeight"), SafeZoneHeightIn, T->SafeZoneHeight);
			Binder.BindInput(TEXT("TranslationParams.CameraDistance"), CameraDistanceIn, T->TranslationParams.CameraDistance);

			Binder.BindInterpolator(
				TEXT("TranslationParams.XInterpolator"),
				XInterp,
				ResolveInterpolatorTemplate(TEXT("TranslationParams.XInterpolator"), T->TranslationParams.XInterpolator.Get()));
			Binder.BindInterpolator(
				TEXT("TranslationParams.YInterpolator"),
				YInterp,
				ResolveInterpolatorTemplate(TEXT("TranslationParams.YInterpolator"), T->TranslationParams.YInterpolator.Get()));
			Binder.BindInterpolator(
				TEXT("TranslationParams.ZInterpolator"),
				ZInterp,
				ResolveInterpolatorTemplate(TEXT("TranslationParams.ZInterpolator"), T->TranslationParams.ZInterpolator.Get()));
			Binder.BindInterpolator(
				TEXT("RotationParams.YawInterpolator"),
				YawInterp,
				ResolveInterpolatorTemplate(TEXT("RotationParams.YawInterpolator"), T->RotationParams.YawInterpolator.Get()));
			Binder.BindInterpolator(
				TEXT("RotationParams.PitchInterpolator"),
				PitchInterp,
				ResolveInterpolatorTemplate(TEXT("RotationParams.PitchInterpolator"), T->RotationParams.PitchInterpolator.Get()));
		}

		virtual void OnInitialize() override
		{
			XInterp.ResetState();
			YInterp.ResetState();
			ZInterp.ResetState();
			YawInterp.ResetState();
			PitchInterp.ResetState();
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector Pivot = ResolvePivot(DB);
			const FVector2D Center = SafeZoneCenterIn.Get(DB);
			const FVector2D ZoneW = SafeZoneWidthIn.Get(DB);
			const FVector2D ZoneH = SafeZoneHeightIn.Get(DB);
			auto [DegTanHalfHOR, AspectRatio] = ComputeProjectionMetrics(OutCameraPose);

			const EComposableCameraScreenSpaceMethod ActiveMethod = MethodIn.Get(DB);
			if (ActiveMethod == EComposableCameraScreenSpaceMethod::Translate)
			{
				YawInterp.ResetState();
				PitchInterp.ResetState();
				if (AspectRatio <= UE_KINDA_SMALL_NUMBER || DegTanHalfHOR <= UE_KINDA_SMALL_NUMBER)
				{
					return;
				}

				double CameraDistance = CameraDistanceIn.Get(DB);
				const FVector CameraPosition = OutCameraPose.Position;
				const FRotator CameraRotation = OutCameraPose.Rotation;
				const FVector CameraSpacePivotPosition = UKismetMathLibrary::LessLess_VectorRotator(Pivot - CameraPosition, CameraRotation);

				double CameraSpaceDampedXOffset = XInterp.DampDelta(DB, CameraSpacePivotPosition.X - CameraDistance, DeltaTime);

				constexpr double MinSafeCameraDistance = 1.0;
				CameraDistance = CameraSpacePivotPosition.X - CameraSpaceDampedXOffset;
				if (CameraDistance < MinSafeCameraDistance)
				{
					CameraDistance = MinSafeCameraDistance;
					CameraSpaceDampedXOffset = CameraSpacePivotPosition.X - MinSafeCameraDistance;
				}

				const float W = DegTanHalfHOR * static_cast<float>(CameraDistance) * 2.0f;
				const float DesiredCameraSpaceY = W * static_cast<float>(Center.X);
				const float DesiredCameraSpaceZ = W / AspectRatio * static_cast<float>(Center.Y);

				const double CameraSpaceDampedYOffset = YInterp.DampDelta(DB, CameraSpacePivotPosition.Y - DesiredCameraSpaceY, DeltaTime);
				const double CameraSpaceDampedZOffset = ZInterp.DampDelta(DB, CameraSpacePivotPosition.Z - DesiredCameraSpaceZ, DeltaTime);

				FVector CameraSpaceDampedOffset{ CameraSpaceDampedXOffset, CameraSpaceDampedYOffset, CameraSpaceDampedZOffset };
				const FVector DesiredCameraSpacePivotPosition = CameraSpacePivotPosition - CameraSpaceDampedOffset;
				const float EffectiveDistance = FMath::Max(static_cast<float>(CameraDistance), 1.0f);
				const float BoundW = DegTanHalfHOR * EffectiveDistance * 2.0f;
				float LeftBound = static_cast<float>(Center.X + ZoneW.X) * BoundW;
				float RightBound = static_cast<float>(Center.X + ZoneW.Y) * BoundW;
				if (LeftBound > RightBound) { Swap(LeftBound, RightBound); }
				float BottomBound = static_cast<float>(Center.Y + ZoneH.X) * BoundW / AspectRatio;
				float TopBound = static_cast<float>(Center.Y + ZoneH.Y) * BoundW / AspectRatio;
				if (BottomBound > TopBound) { Swap(BottomBound, TopBound); }

				if (DesiredCameraSpacePivotPosition.Y < LeftBound)   CameraSpaceDampedOffset.Y += DesiredCameraSpacePivotPosition.Y - LeftBound;
				if (DesiredCameraSpacePivotPosition.Y > RightBound)  CameraSpaceDampedOffset.Y += DesiredCameraSpacePivotPosition.Y - RightBound;
				if (DesiredCameraSpacePivotPosition.Z < BottomBound) CameraSpaceDampedOffset.Z += DesiredCameraSpacePivotPosition.Z - BottomBound;
				if (DesiredCameraSpacePivotPosition.Z > TopBound)    CameraSpaceDampedOffset.Z += DesiredCameraSpacePivotPosition.Z - TopBound;

				OutCameraPose.Position += UKismetMathLibrary::GreaterGreater_VectorRotator(CameraSpaceDampedOffset, CameraRotation);
			}
			else if (ActiveMethod == EComposableCameraScreenSpaceMethod::Rotate)
			{
				XInterp.ResetState();
				YInterp.ResetState();
				ZInterp.ResetState();

				const FRotator CameraRotation = OutCameraPose.Rotation;
				const FVector Direction = Pivot - OutCameraPose.Position;

				auto [Pitch, Yaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
					DegTanHalfHOR,
					AspectRatio,
					Direction,
					static_cast<float>(Center.X),
					static_cast<float>(Center.Y),
					static_cast<float>(CameraRotation.Yaw));

				const FRotator DesiredCenterRot{ Pitch, Yaw, 0.f };
				FRotator DeltaRotation = UKismetMathLibrary::NormalizedDeltaRotator(DesiredCenterRot, CameraRotation);
				DeltaRotation.Yaw = YawInterp.DampDelta(DB, DeltaRotation.Yaw, DeltaTime);
				DeltaRotation.Pitch = PitchInterp.DampDelta(DB, DeltaRotation.Pitch, DeltaTime);

				if (AspectRatio > UE_KINDA_SMALL_NUMBER && DegTanHalfHOR > UE_KINDA_SMALL_NUMBER && !Direction.IsNearlyZero())
				{
					FRotator DesiredRotation = (CameraRotation + DeltaRotation).GetNormalized();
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

					auto [ClampedPitch, ClampedYaw] = ComposableCameraSystem::SolveCameraRotationForScreenTarget(
						DegTanHalfHOR,
						AspectRatio,
						Direction,
						ScreenPositionX,
						ScreenPositionY,
						static_cast<float>(DesiredRotation.Yaw));
					DesiredRotation.Yaw = ClampedYaw;
					DesiredRotation.Pitch = ClampedPitch;
					DeltaRotation = (DesiredRotation - CameraRotation).GetNormalized();
				}

				OutCameraPose.Rotation = (OutCameraPose.Rotation + DeltaRotation).GetNormalized();
			}
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool) const override
		{
			if (CVarShowScreenSpacePivotGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			constexpr uint8 KForeground = 1;
			Draw.DrawSphere(ResolvePivot(GetDataBlock()), /*Radius=*/8.f, FComposableCameraViewportDebugColors::ScreenSpacePivot(),
				/*Alpha=*/100, KForeground, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Screen Pivot"));
		}

		virtual void OnDrawDebug2D(UCanvas* Canvas, APlayerController* PC) const override
		{
			if (!Canvas || !GetOwningEvaluator())
			{
				return;
			}
			if (CVarShowScreenSpacePivotGizmo.GetValueOnGameThread() == 0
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
			const FVector Pivot = ResolvePivot(DB);

			const FComposableCameraLensViewConfig LensConfig = GetLensViewConfig();
			const FComposableCameraPose EvalPose = GetEvaluatedCameraPose();
			const bool bConstrain = EvalPose.ConstrainAspectRatio || LensConfig.bConstrainAspectRatio;
			const float PoseSensorAspect = (EvalPose.SensorWidth > UE_KINDA_SMALL_NUMBER && EvalPose.SensorHeight > UE_KINDA_SMALL_NUMBER)
				? (EvalPose.SensorWidth * FMath::Max(0.01f, EvalPose.SqueezeFactor) / EvalPose.SensorHeight)
				: 1.777778f;
			const float EffectiveAspect = FMath::Max(
				EvalPose.ConstrainAspectRatio ? PoseSensorAspect : (LensConfig.AspectRatio > UE_KINDA_SMALL_NUMBER ? LensConfig.AspectRatio : PoseSensorAspect),
				1e-3f);

			constexpr FLinearColor RectColor(0.8f, 0.9f, 1.0f, 0.8f);
			constexpr FLinearColor CenterColor(0.7f, 0.9f, 1.0f, 0.8f);
			constexpr FLinearColor PivotCenterColor(0.6f, 0.78f, 1.0f, 0.8f);
			constexpr float Radius = 5.0f;

			if (!bConstrain)
			{
				const float ScreenX = static_cast<float>(Center.X + 0.5 + ZoneW.X) * ScreenWidth;
				const float ScreenY = static_cast<float>(-Center.Y + 0.5 - ZoneH.Y) * ScreenHeight;
				const float ScreenW = static_cast<float>(ZoneW.Y - ZoneW.X) * ScreenWidth;
				const float ScreenH = static_cast<float>(ZoneH.Y - ZoneH.X) * ScreenHeight;
				DrawScreenSpacePivotCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

				const float CenterX = static_cast<float>(Center.X + 0.5) * ScreenWidth;
				const float CenterY = static_cast<float>(-Center.Y + 0.5) * ScreenHeight;
				DrawScreenSpacePivotCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

				FVector2D ScreenPosition;
				if (PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition))
				{
					DrawScreenSpacePivotCanvasRect(Canvas,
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
				DrawScreenSpacePivotCanvasRect(Canvas, ScreenX, ScreenY, ScreenW, ScreenH, RectColor);

				const float CenterX = (static_cast<float>(Center.X) * RatioX + 0.5f) * ScreenWidth - ScreenOffset.X;
				const float CenterY = (-static_cast<float>(Center.Y) * RatioY + 0.5f) * ScreenHeight - ScreenOffset.Y;
				DrawScreenSpacePivotCanvasRect(Canvas, CenterX - Radius, CenterY - Radius, 2.f * Radius, 2.f * Radius, CenterColor);

				FVector2D ScreenPosition;
				if (PC && UGameplayStatics::ProjectWorldToScreen(PC, Pivot, ScreenPosition, /*bPlayerViewportRelative=*/true))
				{
					DrawScreenSpacePivotCanvasRect(Canvas,
						ScreenPosition.X - Radius, ScreenPosition.Y - Radius,
						2.f * Radius, 2.f * Radius, PivotCenterColor);
				}
			}
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraScreenSpacePivotNode, FScreenSpacePivotNodeEvaluator)
