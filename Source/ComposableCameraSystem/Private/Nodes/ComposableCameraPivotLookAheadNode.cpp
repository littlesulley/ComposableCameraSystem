// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPivotLookAheadNode.h"

#include "GameFramework/Actor.h"
#include "Nodes/ComposableCameraPivotStateTransfer.h"
#include "Utils/ComposableCameraActorInputSource.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowPivotLookAheadGizmo(
		TEXT("CCS.Debug.Viewport.PivotLookAhead"),
		0,
		TEXT("Show PivotLookAheadNode gizmo (orange sphere at the predicted pivot).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}
#endif

void UComposableCameraPivotLookAheadNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	LastPivotPosition = FVector::ZeroVector;
	SmoothedVelocity = FVector::ZeroVector;
	VelocitySmoothingVelocity = FVector::ZeroVector;
	bHasLastPivotPosition = false;

#if !UE_BUILD_SHIPPING
	LastOutputPivotPosition = FVector::ZeroVector;
#endif
}

void UComposableCameraPivotLookAheadNode::OnFirstTickNode_Implementation()
{
	LastPivotPosition = PivotPosition;
	bHasLastPivotPosition = true;
}

void UComposableCameraPivotLookAheadNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// Non-finite / negative dt (Sequencer reverse scrub) would hit CriticallyDampedSmoothing's
	// InvExpApprox pole and permanently poison the smoothed velocity state.
	DeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
	FVector ResolvedVelocity = FVector::ZeroVector;
	const AActor* EffectiveVelocityActor = ComposableCameraSystem::ResolveActorInput(
		VelocityActorSource, VelocityActor.Get(), GetOwningPlayerCameraManager(), this);

	if (IsValid(EffectiveVelocityActor))
	{
		ResolvedVelocity = EffectiveVelocityActor->GetVelocity();
	}
	else if (bHasLastPivotPosition && DeltaTime > UE_SMALL_NUMBER)
	{
		ResolvedVelocity = (PivotPosition - LastPivotPosition) / DeltaTime;
	}

	const double SafeVerticalScale = FMath::Clamp(
		static_cast<double>(FMath::IsFinite(VerticalVelocityScale) ? VerticalVelocityScale : 0.f),
		0.0,
		1.0);
	ResolvedVelocity.Z *= SafeVerticalScale;

	if (VelocityDampingTime > UE_SMALL_NUMBER)
	{
		double TargetVelocity = 0.0;
		FMath::CriticallyDampedSmoothing(
			SmoothedVelocity.X, VelocitySmoothingVelocity.X,
			ResolvedVelocity.X, TargetVelocity,
			DeltaTime, VelocityDampingTime);
		TargetVelocity = 0.0;
		FMath::CriticallyDampedSmoothing(
			SmoothedVelocity.Y, VelocitySmoothingVelocity.Y,
			ResolvedVelocity.Y, TargetVelocity,
			DeltaTime, VelocityDampingTime);
		TargetVelocity = 0.0;
		FMath::CriticallyDampedSmoothing(
			SmoothedVelocity.Z, VelocitySmoothingVelocity.Z,
			ResolvedVelocity.Z, TargetVelocity,
			DeltaTime, VelocityDampingTime);
	}
	else
	{
		SmoothedVelocity = ResolvedVelocity;
		VelocitySmoothingVelocity = FVector::ZeroVector;
	}

	FVector LookAheadOffset = SmoothedVelocity * FMath::Max(0.f, LookAheadTime);
	const double SafeMaxDist = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(MaxLookAheadDistance) ? MaxLookAheadDistance : 0.f));
	if (SafeMaxDist > 0.0)
	{
		LookAheadOffset = LookAheadOffset.GetClampedToMaxSize(SafeMaxDist);
	}
	const FVector PredictedPivot = PivotPosition + LookAheadOffset;
	SetOutputPinValue<FVector>(TEXT("PivotPosition"), PredictedPivot);

	LastPivotPosition = PivotPosition;
	bHasLastPivotPosition = true;

#if !UE_BUILD_SHIPPING
	LastOutputPivotPosition = PredictedPivot;
#endif
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPivotLookAheadNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowPivotLookAheadGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }

	constexpr uint8 KForeground = 1;
	Draw.DrawSphere(LastOutputPivotPosition, /*Radius=*/9.f, FComposableCameraViewportDebugColors::PivotLookAhead(),
		/*Alpha=*/105, KForeground, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot LookAhead"));
}
#endif

void UComposableCameraPivotLookAheadNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PivotPosition");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "PivotPositionIn", "Pivot Position");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.bRequired = true;
		Pin.DefaultValueString = PivotPosition.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "PivotPositionInTip",
			"Pivot position to project forward.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("VelocityActorSource");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityActorSource", "Velocity Actor Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(VelocityActorSource)) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityActorSourceTip",
			"Selects whether VelocityActor comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("VelocityActor");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityActor", "Velocity Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityActorTip",
			"Actor whose velocity drives look-ahead. If unresolved, pivot delta velocity is used.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("LookAheadTime");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "LookAheadTime", "Look Ahead Time");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(LookAheadTime);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "LookAheadTimeTip",
			"Seconds into the future to project the pivot using the resolved velocity.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("VelocityDampingTime");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityDampingTime", "Velocity Damping Time");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(VelocityDampingTime);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VelocityDampingTimeTip",
			"Time used to smooth velocity changes. Zero applies the resolved velocity immediately.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("MaxLookAheadDistance");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "MaxLookAheadDistance", "Max Look Ahead Distance");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(MaxLookAheadDistance);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "MaxLookAheadDistanceTip",
			"Maximum look-ahead offset distance in cm (0 = unclamped).");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("VerticalVelocityScale");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VerticalVelocityScale", "Vertical Velocity Scale");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(VerticalVelocityScale);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "VerticalVelocityScaleTip",
			"Scale [0..1] applied to vertical Z velocity (0 filters jump impulses).");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("PivotPosition");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "PivotPositionOut", "Pivot Position");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraPivotLookAheadNode", "PivotPositionOutTip",
			"Predicted pivot position after applying velocity look-ahead.");
		OutPins.Add(Pin);
	}
}

namespace
{
	class FPivotLookAheadNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraPivotLookAheadNode>
	{
		TComposableCameraNodeInput<FVector> PivotPositionIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> VelocityActorSourceIn;
		TComposableCameraNodeActorInput<AActor> VelocityActorIn;
		TComposableCameraNodeInput<float> LookAheadTimeIn;
		TComposableCameraNodeInput<float> VelocityDampingTimeIn;
		TComposableCameraNodeInput<float> MaxLookAheadDistanceIn;
		TComposableCameraNodeInput<float> VerticalVelocityScaleIn;
		TComposableCameraNodeOutput<FVector> PivotPositionOut;

		FVector LastPivotPosition = FVector::ZeroVector;
		FVector SmoothedVelocity = FVector::ZeroVector;
		FVector VelocitySmoothingVelocity = FVector::ZeroVector;
		bool bHasLastPivotPosition = false;
		TWeakObjectPtr<const AActor> LastVelocityActor;
		TWeakObjectPtr<const AActor> TransferTarget;
#if !UE_BUILD_SHIPPING
		FVector LastOutputPivotPosition = FVector::ZeroVector;
#endif

	protected:
		virtual FName GetStateTransferKey() const override
		{
			return GetNodeTemplate() ? GetNodeTemplate()->StateKey : NAME_None;
		}

		virtual void OnStageStateTransfer(const FComposableCameraNodeEvaluator& Source) override
		{
			const auto& Previous = static_cast<const FPivotLookAheadNodeEvaluator&>(Source);
			TransferTarget = UE::ComposableCameras::Private::ResolvePivotTransferTarget(
				Previous, Previous.LastVelocityActor.Get());
			if (!TransferTarget.IsValid() || !Previous.bHasLastPivotPosition)
			{
				return;
			}
			LastPivotPosition = Previous.LastPivotPosition;
			SmoothedVelocity = Previous.SmoothedVelocity;
			VelocitySmoothingVelocity = Previous.VelocitySmoothingVelocity;
			LastVelocityActor = Previous.LastVelocityActor;
			bHasLastPivotPosition = true;
		}

		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("PivotPosition"), PivotPositionIn, T->PivotPosition);
			Binder.BindEnumInput(TEXT("VelocityActorSource"), VelocityActorSourceIn, T->VelocityActorSource);
			Binder.BindActorInput(TEXT("VelocityActor"), VelocityActorIn, T->VelocityActor.Get());
			Binder.BindInput(TEXT("LookAheadTime"), LookAheadTimeIn, T->LookAheadTime);
			Binder.BindInput(TEXT("VelocityDampingTime"), VelocityDampingTimeIn, T->VelocityDampingTime);
			Binder.BindInput(TEXT("MaxLookAheadDistance"), MaxLookAheadDistanceIn, T->MaxLookAheadDistance);
			Binder.BindInput(TEXT("VerticalVelocityScale"), VerticalVelocityScaleIn, T->VerticalVelocityScale);
			Binder.BindOutput(TEXT("PivotPosition"), PivotPositionOut);
		}

		virtual void OnInitialize() override
		{
			LastVelocityActor.Reset();
			TransferTarget.Reset();
			LastPivotPosition = FVector::ZeroVector;
			SmoothedVelocity = FVector::ZeroVector;
			VelocitySmoothingVelocity = FVector::ZeroVector;
			bHasLastPivotPosition = false;
#if !UE_BUILD_SHIPPING
			LastOutputPivotPosition = FVector::ZeroVector;
#endif
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			DeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector Pivot = PivotPositionIn.Get(DB);
			FVector ResolvedVelocity = FVector::ZeroVector;
			const AActor* EffectiveVelocityActor = ComposableCameraSystem::ResolveActorInput(
				VelocityActorSourceIn.Get(DB),
				VelocityActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());

			// Check transferred history only once, when the target actor pins have real values.
			if (!TransferTarget.IsExplicitlyNull())
			{
				if (!TransferTarget.IsValid() || LastVelocityActor.IsStale()
					|| LastVelocityActor.Get() != EffectiveVelocityActor
					|| TransferTarget.Get() != UE::ComposableCameras::Private::ResolvePivotTransferTarget(
						*this, EffectiveVelocityActor))
				{
					OnInitialize();
				}
				TransferTarget.Reset();
			}
			LastVelocityActor = EffectiveVelocityActor;

			if (IsValid(EffectiveVelocityActor))
			{
				ResolvedVelocity = EffectiveVelocityActor->GetVelocity();
			}
			else if (bHasLastPivotPosition && DeltaTime > UE_SMALL_NUMBER)
			{
				ResolvedVelocity = (Pivot - LastPivotPosition) / DeltaTime;
			}

			const float RawVertScale = VerticalVelocityScaleIn.Get(DB);
			const double SafeVerticalScale = FMath::Clamp(
				static_cast<double>(FMath::IsFinite(RawVertScale) ? RawVertScale : 0.f),
				0.0,
				1.0);
			ResolvedVelocity.Z *= SafeVerticalScale;

			const float DampingTime = VelocityDampingTimeIn.Get(DB);
			if (FMath::IsFinite(DampingTime) && DampingTime > UE_SMALL_NUMBER)
			{
				double TargetVelocity = 0.0;
				FMath::CriticallyDampedSmoothing(
					SmoothedVelocity.X, VelocitySmoothingVelocity.X,
					ResolvedVelocity.X, TargetVelocity,
					DeltaTime, DampingTime);
				TargetVelocity = 0.0;
				FMath::CriticallyDampedSmoothing(
					SmoothedVelocity.Y, VelocitySmoothingVelocity.Y,
					ResolvedVelocity.Y, TargetVelocity,
					DeltaTime, DampingTime);
				TargetVelocity = 0.0;
				FMath::CriticallyDampedSmoothing(
					SmoothedVelocity.Z, VelocitySmoothingVelocity.Z,
					ResolvedVelocity.Z, TargetVelocity,
					DeltaTime, DampingTime);
			}
			else
			{
				SmoothedVelocity = ResolvedVelocity;
				VelocitySmoothingVelocity = FVector::ZeroVector;
			}

			const float RawLookAheadTime = LookAheadTimeIn.Get(DB);
			FVector LookAheadOffset = SmoothedVelocity * FMath::Max(0.f, FMath::IsFinite(RawLookAheadTime) ? RawLookAheadTime : 0.f);
			const float RawMaxDist = MaxLookAheadDistanceIn.Get(DB);
			const double SafeMaxDist = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(RawMaxDist) ? RawMaxDist : 0.f));
			if (SafeMaxDist > 0.0)
			{
				LookAheadOffset = LookAheadOffset.GetClampedToMaxSize(SafeMaxDist);
			}
			const FVector PredictedPivot = Pivot + LookAheadOffset;
			PivotPositionOut.Write(DB, PredictedPivot);

			LastPivotPosition = Pivot;
			bHasLastPivotPosition = true;
#if !UE_BUILD_SHIPPING
			LastOutputPivotPosition = PredictedPivot;
#endif
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool) const override
		{
			if (CVarShowPivotLookAheadGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			constexpr uint8 KForeground = 1;
			Draw.DrawSphere(LastOutputPivotPosition, /*Radius=*/9.f, FComposableCameraViewportDebugColors::PivotLookAhead(),
				/*Alpha=*/105, KForeground, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot LookAhead"));
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraPivotLookAheadNode, FPivotLookAheadNodeEvaluator)
