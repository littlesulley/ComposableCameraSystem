// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPivotOffsetNode.h"

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "GameFramework/Actor.h"
#include "Kismet/KismetMathLibrary.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	// Per-node opt-in toggle. The master `CCS.Debug.Viewport` CVar gates whether
	// *any* viewport debug draws at all; this CVar then controls whether this
	// specific node contributes its gizmo. Default off. Users opt in per node.
	static TAutoConsoleVariable<int32> CVarShowPivotOffsetGizmo(
		TEXT("CCS.Debug.Viewport.PivotOffset"),
		0,
		TEXT("Show PivotOffsetNode gizmo (yellow sphere at the post-offset pivot).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Works in both possessed play and F8 eject."),
		ECVF_Default);
}
#endif

void UComposableCameraPivotOffsetNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	// CurrentCameraPose at Initialize time is the outgoing camera's pose. The same
	// value AActor::BeginPlay used to pass into BeginPlayCamera. Read it from the PCM
	// so nodes that previously depended on the BeginPlayNode parameter still work.
	const FComposableCameraPose CurrentCameraPose = OwningPlayerCameraManager
		? OwningPlayerCameraManager->GetCurrentCameraPose()
		: FComposableCameraPose{};
	// InitializeForEvaluator already ran ResolveAllInputPins() before OnInitialize.
	UpdatePivotOffset(PivotPosition, CurrentCameraPose);
}

void UComposableCameraPivotOffsetNode::OnTickNode_Implementation(float DeltaTime,
                                                                 const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// PivotPosition and PivotOffset are pin-matched UPROPERTYs. Already resolved
	// by the base TickNode prologue. Read them directly.
	UpdatePivotOffset(PivotPosition, CurrentCameraPose);
}


void UComposableCameraPivotOffsetNode::UpdatePivotOffset(const FVector& InPivot, const FComposableCameraPose& CurrentCameraPose)
{
	FVector Pivot = InPivot;

	switch (PivotOffsetType)
	{
	case ECameraPivotOffset::ActorLocalSpace:
		if (AActor* EffectiveActorForLocalSpace = ComposableCameraSystem::ResolveActorInput(
			ActorForLocalSpaceSource, ActorForLocalSpace.Get(), GetOwningPlayerCameraManager(), this);
			IsValid(EffectiveActorForLocalSpace))
		{
			Pivot += EffectiveActorForLocalSpace->GetActorForwardVector() * PivotOffset[0];
			Pivot += EffectiveActorForLocalSpace->GetActorRightVector() * PivotOffset[1];
			Pivot += EffectiveActorForLocalSpace->GetActorUpVector() * PivotOffset[2];
		}
		else
		{
			Pivot += PivotOffset;
		}
		break;
	case ECameraPivotOffset::CameraSpace:
		{
			FRotator CameraRotation = CurrentCameraPose.Rotation;
			Pivot += UKismetMathLibrary::GetForwardVector(CameraRotation) * PivotOffset[0];
			Pivot += UKismetMathLibrary::GetRightVector(CameraRotation) * PivotOffset[1];
			Pivot += UKismetMathLibrary::GetUpVector(CameraRotation) * PivotOffset[2];
		}
		break;
	case ECameraPivotOffset::WorldSpace:
		Pivot += PivotOffset;
		break;
	}

	SetOutputPinValue<FVector>("PivotPosition", Pivot);

#if !UE_BUILD_SHIPPING
	LastComputedPivot = Pivot;
#endif
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPivotOffsetNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowPivotOffsetGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	// Pivot is out at the character / world target. Never sits on top of
	// the camera, so the occlusion gate doesn't apply here.
	Draw.DrawSphere(LastComputedPivot, /*Radius=*/10.f, FComposableCameraViewportDebugColors::PivotOffset(),
		/*Alpha=*/100, /*DepthPriority=*/0, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot Offset"));
}
#endif

void UComposableCameraPivotOffsetNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Input: pivot position to offset.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotPosition";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "PivotPos_In", "Pivot Position");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = true;
		Pin.DefaultValueString = PivotPosition.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "PivotPosInTooltip",
			"The pivot position to apply offset to.");
		OutPins.Add(Pin);
	}

	// Input: space in which PivotOffset is applied.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotOffsetType";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "PivotOffsetType_In", "Pivot Offset Type");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<ECameraPivotOffset>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType
			? Pin.EnumType->GetNameStringByValue(static_cast<int64>(PivotOffsetType))
			: FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "PivotOffsetType_InTooltip",
			"In which space to apply the pivot offset: world, actor-local, or camera space.");
		OutPins.Add(Pin);
	}

	// Input: actor source for ActorLocalSpace.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "ActorForLocalSpaceSource";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "ActorForLocalSpaceSource_In", "Actor For Local Space Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType
			? Pin.EnumType->GetNameStringByValue(static_cast<int64>(ActorForLocalSpaceSource))
			: FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "ActorForLocalSpaceSource_InTooltip",
			"Selects whether the local-space actor comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	// Input: explicit actor for ActorLocalSpace.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "ActorForLocalSpace";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "ActorForLocalSpace_In", "Actor For Local Space");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "ActorForLocalSpace_InTooltip",
			"Explicit actor determining local space when PivotOffsetType is ActorLocalSpace.");
		OutPins.Add(Pin);
	}

	// Input: the offset amount (interpreted per PivotOffsetType).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotOffset";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "PivotOffset_In", "Pivot Offset");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = PivotOffset.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "PivotOffset_InTooltip",
			"Offset applied to the pivot position. Interpreted as world / actor-local / camera space per PivotOffsetType.");
		OutPins.Add(Pin);
	}

	// Output: the offset pivot position.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotPosition";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "PivotPos_Out", "Pivot Position");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "PivotPosOutTooltip",
			"The pivot position after applying the offset.");
	OutPins.Add(Pin);
	}
}

namespace
{
	class FPivotOffsetNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraPivotOffsetNode>
	{
		TComposableCameraNodeInput<FVector> PivotPositionIn;
		TComposableCameraNodeEnumInput<ECameraPivotOffset> PivotOffsetTypeIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> ActorSourceIn;
		TComposableCameraNodeActorInput<AActor> ActorForLocalSpaceIn;
		TComposableCameraNodeInput<FVector> PivotOffsetIn;
		TComposableCameraNodeOutput<FVector> PivotPositionOut;

#if !UE_BUILD_SHIPPING
		FVector LastComputedPivot = FVector::ZeroVector;
#endif

		void UpdatePivotOffset(const FComposableCameraPose& CurrentCameraPose)
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			FVector Pivot = PivotPositionIn.Get(DB);
			const FVector Offset = PivotOffsetIn.Get(DB);

			switch (PivotOffsetTypeIn.Get(DB))
			{
			case ECameraPivotOffset::ActorLocalSpace:
				if (AActor* EffectiveActor = ComposableCameraSystem::ResolveActorInput(
					ActorSourceIn.Get(DB),
					ActorForLocalSpaceIn.Get(DB),
					GetOwningPlayerCameraManager(),
					GetEvaluationContextOwner());
					IsValid(EffectiveActor))
				{
					Pivot += EffectiveActor->GetActorForwardVector() * Offset[0];
					Pivot += EffectiveActor->GetActorRightVector() * Offset[1];
					Pivot += EffectiveActor->GetActorUpVector() * Offset[2];
				}
				else
				{
					Pivot += Offset;
				}
				break;

			case ECameraPivotOffset::CameraSpace:
			{
				const FRotator CameraRotation = CurrentCameraPose.Rotation;
				Pivot += UKismetMathLibrary::GetForwardVector(CameraRotation) * Offset[0];
				Pivot += UKismetMathLibrary::GetRightVector(CameraRotation) * Offset[1];
				Pivot += UKismetMathLibrary::GetUpVector(CameraRotation) * Offset[2];
				break;
			}

			case ECameraPivotOffset::WorldSpace:
			default:
				Pivot += Offset;
				break;
			}

			PivotPositionOut.Write(DB, Pivot);
#if !UE_BUILD_SHIPPING
			LastComputedPivot = Pivot;
#endif
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("PivotPosition"), PivotPositionIn, T->PivotPosition);
			Binder.BindEnumInput(TEXT("PivotOffsetType"), PivotOffsetTypeIn, T->PivotOffsetType);
			Binder.BindEnumInput(TEXT("ActorForLocalSpaceSource"), ActorSourceIn, T->ActorForLocalSpaceSource);
			Binder.BindActorInput(TEXT("ActorForLocalSpace"), ActorForLocalSpaceIn, T->ActorForLocalSpace.Get());
			Binder.BindInput(TEXT("PivotOffset"), PivotOffsetIn, T->PivotOffset);
			Binder.BindOutput(TEXT("PivotPosition"), PivotPositionOut);
		}

		virtual void OnInitialize() override
		{
			const AComposableCameraPlayerCameraManager* PCM = GetOwningPlayerCameraManager();
			const FComposableCameraPose OutgoingPose = PCM ? PCM->GetCurrentCameraPose() : FComposableCameraPose{};
			UpdatePivotOffset(OutgoingPose);
		}

		virtual void OnTick(float, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose&) override
		{
			UpdatePivotOffset(CurrentCameraPose);
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool) const override
		{
			if (CVarShowPivotOffsetGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			Draw.DrawSphere(LastComputedPivot, /*Radius=*/10.f, FComposableCameraViewportDebugColors::PivotOffset(),
				/*Alpha=*/100, /*DepthPriority=*/0, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot Offset"));
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraPivotOffsetNode, FPivotOffsetNodeEvaluator)
