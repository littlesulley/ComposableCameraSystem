// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCameraOffsetNode.h"

#include "Kismet/KismetMathLibrary.h"

namespace
{
	class FCameraOffsetNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraCameraOffsetNode>
	{
		TComposableCameraNodeInput<FVector> PivotPositionIn;
		TComposableCameraNodeInput<FVector> CameraOffsetIn;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("PivotPosition"), PivotPositionIn, T->PivotPosition);
			Binder.BindInput(TEXT("CameraOffset"), CameraOffsetIn, T->CameraOffset);
		}

		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const auto* T = GetNodeTemplate();
			const FRotator CameraRotation = OutCameraPose.Rotation;
			FVector EffectiveCameraOffset = CameraOffsetIn.Get(DB);
			if (const FRichCurve* ForwardDeltaCurve = T->ForwardOffsetDeltaByPitchCurve.GetRichCurveConst())
			{
				EffectiveCameraOffset.X += ForwardDeltaCurve->Eval(static_cast<float>(CameraRotation.Pitch));
			}

			OutCameraPose.Position = PivotPositionIn.Get(DB)
				+ UKismetMathLibrary::GetRightVector(CameraRotation) * EffectiveCameraOffset.Y
				+ UKismetMathLibrary::GetUpVector(CameraRotation) * EffectiveCameraOffset.Z
				+ UKismetMathLibrary::GetForwardVector(CameraRotation) * EffectiveCameraOffset.X;
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraCameraOffsetNode, FCameraOffsetNodeEvaluator)

void UComposableCameraCameraOffsetNode::OnTickNode_Implementation(
	float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// PivotPosition and CameraOffset are pin-matched UPROPERTYs. The base
	// TickNode prologue calls ResolveAllInputPins() before OnTickNode_Implementation
	// runs, so the members already reflect the wired / exposed / default value.
	FRotator CameraRotation = OutCameraPose.Rotation;
	FVector EffectiveCameraOffset = CameraOffset;
	if (FRichCurve* ForwardDeltaCurve = ForwardOffsetDeltaByPitchCurve.GetRichCurve())
	{
		EffectiveCameraOffset.X += ForwardDeltaCurve->Eval(CameraRotation.Pitch);
	}

	FVector OutPosition = PivotPosition
		+ UKismetMathLibrary::GetRightVector(CameraRotation) * EffectiveCameraOffset.Y
		+ UKismetMathLibrary::GetUpVector(CameraRotation) * EffectiveCameraOffset.Z
		+ UKismetMathLibrary::GetForwardVector(CameraRotation) * EffectiveCameraOffset.X;

	OutCameraPose.Position = OutPosition;
}


void UComposableCameraCameraOffsetNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: pivot position to offset from.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotPosition";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "CamOffset_PivotIn", "Pivot Position");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = true;
		Pin.DefaultValueString = PivotPosition.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "CamOffset_PivotInTooltip",
			"The pivot position to apply camera offset from (in camera space).");
		OutPins.Add(Pin);
	}

	// Input: camera-space offset applied on top of the pivot.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "CameraOffset";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "CamOffset_OffsetIn", "Camera Offset");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = false;
		Pin.DefaultValueString = CameraOffset.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "CamOffset_OffsetInTooltip",
			"Offset applied on top of the pivot in camera space (X=forward, Y=right, Z=up).");
		OutPins.Add(Pin);
	}
}
