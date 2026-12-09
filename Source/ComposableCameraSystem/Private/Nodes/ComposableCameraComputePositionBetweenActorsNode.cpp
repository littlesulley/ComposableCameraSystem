// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraComputePositionBetweenActorsNode.h"

#include "ComposableCameraSystemModule.h"
#include "GameFramework/Actor.h"

namespace
{
	class FComputePositionBetweenActorsNodeEvaluator
		: public TComposableCameraNodeEvaluator<UComposableCameraComputePositionBetweenActorsNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> FirstSourceIn;
		TComposableCameraNodeActorInput<AActor> FirstActorIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> SecondSourceIn;
		TComposableCameraNodeActorInput<AActor> SecondActorIn;
		TComposableCameraNodeInput<float> AlphaIn;
		TComposableCameraNodeInput<float> HeightOffsetIn;
		TComposableCameraNodeOutput<FVector> PositionOut;

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("FirstActorSource"), FirstSourceIn, T->FirstActorSource);
			Binder.BindActorInput(TEXT("FirstActor"), FirstActorIn, T->FirstActor.Get());
			Binder.BindEnumInput(TEXT("SecondActorSource"), SecondSourceIn, T->SecondActorSource);
			Binder.BindActorInput(TEXT("SecondActor"), SecondActorIn, T->SecondActor.Get());
			Binder.BindInput(TEXT("Alpha"), AlphaIn, T->Alpha);
			Binder.BindInput(TEXT("HeightOffset"), HeightOffsetIn, T->HeightOffset);
			Binder.BindOutput(TEXT("Position"), PositionOut);
		}

		virtual void OnExecuteBeginPlay() override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			AActor* ResolvedFirstActor = ComposableCameraSystem::ResolveActorInput(
				FirstSourceIn.Get(DB),
				FirstActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());
			AActor* ResolvedSecondActor = ComposableCameraSystem::ResolveActorInput(
				SecondSourceIn.Get(DB),
				SecondActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());

			FVector Position = FVector::ZeroVector;
			if (IsValid(ResolvedFirstActor) && IsValid(ResolvedSecondActor))
			{
				const float ClampedAlpha = FMath::Clamp(AlphaIn.Get(DB), 0.f, 1.f);
				Position = FMath::Lerp(
					ResolvedFirstActor->GetActorLocation(),
					ResolvedSecondActor->GetActorLocation(),
					ClampedAlpha);
				Position.Z += HeightOffsetIn.Get(DB);
			}
			else
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ComputePositionBetweenActors: one or both actors are null (First=%s, Second=%s). Outputting zero position."),
					*GetNameSafe(ResolvedFirstActor),
					*GetNameSafe(ResolvedSecondActor));
			}

			PositionOut.Write(DB, Position);
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraComputePositionBetweenActorsNode, FComputePositionBetweenActorsNodeEvaluator)

void UComposableCameraComputePositionBetweenActorsNode::ExecuteBeginPlay()
{
	if (HasNativeNodeEvaluator())
	{
		Super::ExecuteBeginPlay();
		return;
	}
	ResolveAllInputPins();

	AActor* ResolvedFirstActor = ComposableCameraSystem::ResolveActorInput(
		FirstActorSource,
		FirstActor.Get(),
		GetOwningPlayerCameraManager(),
		this);
	AActor* ResolvedSecondActor = ComposableCameraSystem::ResolveActorInput(
		SecondActorSource,
		SecondActor.Get(),
		GetOwningPlayerCameraManager(),
		this);

	FVector Position = FVector::ZeroVector;
	if (IsValid(ResolvedFirstActor) && IsValid(ResolvedSecondActor))
	{
		const float ClampedAlpha = FMath::Clamp(Alpha, 0.f, 1.f);
		Position = FMath::Lerp(
			ResolvedFirstActor->GetActorLocation(),
			ResolvedSecondActor->GetActorLocation(),
			ClampedAlpha);
		Position.Z += HeightOffset;
	}
	else
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ComputePositionBetweenActors: one or both actors are null (First=%s, Second=%s). Outputting zero position."),
			*GetNameSafe(ResolvedFirstActor),
			*GetNameSafe(ResolvedSecondActor));
	}

	SetOutputPinValue<FVector>(TEXT("Position"), Position);
}

void UComposableCameraComputePositionBetweenActorsNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FirstActorSource");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FirstActorSource", "First Actor Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(FirstActorSource)) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FirstActorSourceTooltip",
			"Selects whether the first actor comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("FirstActor");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "FirstActor", "First Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "FirstActorTooltip",
			"Explicit actor used as the first interpolation endpoint.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("SecondActorSource");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "SecondActorSource", "Second Actor Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(SecondActorSource)) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "SecondActorSourceTooltip",
			"Selects whether the second actor comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("SecondActor");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "SecondActor", "Second Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "SecondActorTooltip",
			"Explicit actor used as the second interpolation endpoint.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Alpha");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "BetweenActorsAlpha", "Alpha");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Alpha);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "BetweenActorsAlphaTooltip",
			"Normalized position between first actor (0) and second actor (1).");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("HeightOffset");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "HeightOffset", "Height Offset");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(HeightOffset);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "HeightOffsetTooltip",
			"World-Z offset added after actor-position interpolation.");
		OutPins.Add(Pin);
	}

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = TEXT("Position");
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "BetweenActorsPosition", "Position");
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Vector3D;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "BetweenActorsPositionTooltip",
			"Computed world position between the two actors with Height Offset applied on world Z.");
		OutPins.Add(Pin);
	}
}
