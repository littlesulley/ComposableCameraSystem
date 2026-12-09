// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerComponent.h"

#include "CollisionQueryParams.h"
#include "Engine/World.h"
#include "GameFramework/Character.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"

namespace
{
	bool ShouldClearControllerMeshLayers(const UComposableCameraMeshLayerComponent* Self, APlayerController* OldController)
	{
		if (!Self || !OldController)
		{
			return false;
		}
		const AActor* Owner = Self->GetOwner();
		if (Owner == OldController)
		{
			return true;
		}
		const APawn* CurrentPawn = OldController->GetPawn();
		if (IsValid(CurrentPawn) && CurrentPawn != Owner
			&& CurrentPawn->FindComponentByClass<UComposableCameraMeshLayerComponent>() != nullptr)
		{
			return false;
		}
		return true;
	}
}

UComposableCameraMeshLayerComponent::UComposableCameraMeshLayerComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.TickGroup = TG_PostPhysics;
	QueryParams.SurfaceTolerance = 15.0;
	QueryParams.ExitSurfaceTolerance = 35.0;
	QueryParams.XYHysteresisMargin = 10.0;
}

void UComposableCameraMeshLayerComponent::BeginPlay()
{
	Super::BeginPlay();
	TimeSinceLastUpdate = UpdateInterval;
}

void UComposableCameraMeshLayerComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	ClearActiveMeshLayers();
	Super::EndPlay(EndPlayReason);
}

void UComposableCameraMeshLayerComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (UpdateInterval > 0.0f)
	{
		TimeSinceLastUpdate += DeltaTime;
		if (TimeSinceLastUpdate < UpdateInterval)
		{
			return;
		}
		TimeSinceLastUpdate = 0.0f;
	}

	EvaluateMeshLayersNow();
}

bool UComposableCameraMeshLayerComponent::EvaluateMeshLayersNow()
{
	UWorld* World = GetWorld();
	UComposableCameraMeshWorldSubsystem* Subsystem = World
		? World->GetSubsystem<UComposableCameraMeshWorldSubsystem>()
		: nullptr;
	if (!Subsystem)
	{
		return false;
	}

	APlayerController* PC = ResolveLocalPlayerController();
	if (LastBoundController.IsValid() && LastBoundController.Get() != PC)
	{
		if (ShouldClearControllerMeshLayers(this, LastBoundController.Get()))
		{
			Subsystem->ClearMeshLayers(LastBoundController.Get());
		}
		LastBoundController.Reset();
	}
	if (!PC)
	{
		return false;
	}

	LastBoundController = PC;
	FHitResult GroundHit;
	ResolveGroundHit(PC, GroundHit);
	return Subsystem->UpdateMeshLayers(PC, GroundHit, QueryParams);
}

void UComposableCameraMeshLayerComponent::ClearActiveMeshLayers()
{
	UWorld* World = GetWorld();
	UComposableCameraMeshWorldSubsystem* Subsystem = World
		? World->GetSubsystem<UComposableCameraMeshWorldSubsystem>()
		: nullptr;
	if (!Subsystem)
	{
		LastBoundController.Reset();
		return;
	}

	if (APlayerController* PC = LastBoundController.IsValid() ? LastBoundController.Get() : ResolveLocalPlayerController())
	{
		if (ShouldClearControllerMeshLayers(this, PC))
		{
			Subsystem->ClearMeshLayers(PC);
		}
	}
	LastBoundController.Reset();
}

APlayerController* UComposableCameraMeshLayerComponent::ResolveLocalPlayerController() const
{
	AActor* Owner = GetOwner();
	if (!IsValid(Owner))
	{
		return nullptr;
	}

	APlayerController* PC = Cast<APlayerController>(Owner);
	if (!PC)
	{
		if (const APawn* Pawn = Cast<APawn>(Owner))
		{
			PC = Cast<APlayerController>(Pawn->GetController());
		}
	}
	return (PC && PC->IsLocalController()) ? PC : nullptr;
}

bool UComposableCameraMeshLayerComponent::ResolveGroundHit(
	APlayerController* PlayerController,
	FHitResult& OutGroundHit) const
{
	OutGroundHit = FHitResult();
	const APawn* TargetPawn = Cast<APawn>(GetOwner());
	if (!TargetPawn && PlayerController)
	{
		TargetPawn = PlayerController->GetPawn();
	}
	if (!IsValid(TargetPawn))
	{
		return false;
	}

	if (bUseCharacterMovementFloor)
	{
		if (const ACharacter* Character = Cast<ACharacter>(TargetPawn))
		{
			if (const UCharacterMovementComponent* MoveComp = Character->GetCharacterMovement())
			{
				if (MoveComp->CurrentFloor.bBlockingHit && MoveComp->CurrentFloor.HitResult.IsValidBlockingHit())
				{
					OutGroundHit = MoveComp->CurrentFloor.HitResult;
					return true;
				}
			}
		}
	}

	UWorld* World = GetWorld();
	if (!World || FallbackTraceDistance <= 0.0f)
	{
		return false;
	}

	FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(CCSMeshLayerComponentFloor), bFallbackTraceComplex, TargetPawn);
	const FVector Start = TargetPawn->GetActorLocation();
	const FVector End = Start - FVector::UpVector * FallbackTraceDistance;
	return World->LineTraceSingleByChannel(OutGroundHit, Start, End, FallbackTraceChannel, TraceParams)
		&& OutGroundHit.IsValidBlockingHit();
}
