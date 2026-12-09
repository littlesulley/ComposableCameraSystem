// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/SphereComponent.h"
#include "ComposableCameraCameraNodeBase.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "ComposableCameraImpulseResolutionNode.generated.h"

class UComposableCameraImpulseResolutionNode;
class UComposableCameraInterpolatorBase;
class IComposableCameraImpulseShapeInterface;

/**
 * Lightweight overlap sphere component linking world trigger overlaps directly back to its owning
 * UComposableCameraImpulseResolutionNode without requiring an AComposableCameraCameraBase actor.
 */
UCLASS(Hidden, Transient, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraImpulseSphereComponent : public USphereComponent
{
	GENERATED_BODY()

public:
	TWeakObjectPtr<UComposableCameraImpulseResolutionNode> OwningImpulseNode;
};

/**
 * Node for resolving impulse shapes including impulse box and impulse sphere.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (ToolTip = "Resolves camera velocity based on impulse shapes with damping."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraImpulseResolutionNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraImpulseResolutionNode() { PaletteCategory = TEXT("Composition"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

public:
	virtual void OnInitialize_Implementation() override;
	virtual void OnPreTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void OnEvaluationStopped() override;
	virtual void OnTeardown() override;
	virtual void BeginDestroy() override;
#if WITH_EDITOR
	virtual void OnLiveEditRefresh(FName PropertyName) override;
#endif
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	virtual bool WantsPreTick() const override { return true; }

public:
	void AddImpulseShape(AActor* Shape);
	void RemoveImpulseShape(AActor* Shape);
	USphereComponent* GetImpulseSphereComponent() const { return Sphere; }
	const TArray<TWeakObjectPtr<AActor>>& GetRegisteredImpulseShapes() const { return ImpulseShapeActors; }

public:
	// Controls how fast the camera moves.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	float VelocityDamping { 1.f };

	// Controls how fast the camera updates its velocity.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Instanced, Category = InputParameters)
	TObjectPtr<UComposableCameraInterpolatorBase> Interpolator;
	
private:
	UPROPERTY()
	TObjectPtr<USphereComponent> Sphere;

	TArray<TWeakObjectPtr<AActor>> ImpulseShapeActors;

	FVector RawVelocity { FVector::ZeroVector };
	FVector OldVelocity { FVector::ZeroVector };
	FVector ImpulseOffset { FVector::ZeroVector };
	FVector LastOutputPosition { FVector::ZeroVector };
	bool bHasLastOutput { false };
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<FVector>>> Interpolator_T;
};
