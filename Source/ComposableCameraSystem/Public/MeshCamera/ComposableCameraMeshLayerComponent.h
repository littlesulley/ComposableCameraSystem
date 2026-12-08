// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "Engine/EngineTypes.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "ComposableCameraMeshLayerComponent.generated.h"

class APlayerController;

/**
 * Ready-to-use component that drives UComposableCameraMeshWorldSubsystem automatically
 * from an owning ACharacter, APawn, or APlayerController.
 *
 * On ACharacter (when bUseCharacterMovementFloor is true), reads CurrentFloor.HitResult
 * directly with zero extra scene traces. On non-Character Pawns or fallback, performs
 * a short downward floor line trace from the Pawn's location.
 */
UCLASS(BlueprintType, Blueprintable, ClassGroup = ComposableCameraSystem, meta = (BlueprintSpawnableComponent, DisplayName = "Composable Camera Mesh Layer Driver"))
class COMPOSABLECAMERASYSTEM_API UComposableCameraMeshLayerComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UComposableCameraMeshLayerComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	/** Immediately sample floor and reconcile Mesh Camera Layers for the resolved local player. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	bool EvaluateMeshLayersNow();

	/** Explicitly clear active Mesh Camera Layer effects for the resolved local player. */
	UFUNCTION(BlueprintCallable, Category = "Composable Camera System|Mesh Camera")
	void ClearActiveMeshLayers();

public:
	/** Height tolerance & exit hysteresis forwarded to UComposableCameraMeshWorldSubsystem::UpdateMeshLayers. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera")
	FComposableCameraMeshGroundQueryParams QueryParams;

	/** Minimum seconds between automatic queries. 0 evaluates every tick. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera", meta = (ClampMin = "0.0", Units = "s"))
	float UpdateInterval = 0.0f;

	/** Prefer ACharacter::GetCharacterMovement()->CurrentFloor.HitResult before falling back to a downward trace. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera")
	bool bUseCharacterMovementFloor = true;

	/** Fallback downward trace distance below the Pawn's location (in cm) when CurrentFloor is unavailable. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera|Fallback Trace", meta = (ClampMin = "1.0", Units = "cm"))
	float FallbackTraceDistance = 250.0f;

	/** Collision channel used for the fallback downward floor trace. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera|Fallback Trace")
	TEnumAsByte<ECollisionChannel> FallbackTraceChannel = ECC_Visibility;

	/** Whether the fallback downward floor trace tests complex triangle collision. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh Camera|Fallback Trace")
	bool bFallbackTraceComplex = false;

private:
	APlayerController* ResolveLocalPlayerController() const;
	bool ResolveGroundHit(APlayerController* PlayerController, FHitResult& OutGroundHit) const;

	TWeakObjectPtr<APlayerController> LastBoundController;
	float TimeSinceLastUpdate = 0.0f;
};
