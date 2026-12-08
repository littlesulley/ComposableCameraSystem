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

public:
	virtual void OnInitialize_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void OnEvaluationStopped() override;
	virtual void OnTeardown() override;
	virtual void BeginDestroy() override;
#if WITH_EDITOR
	virtual void OnLiveEditRefresh(FName PropertyName) override;
#endif
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

public:
	void AddImpulseShape(AActor* Shape);
	void RemoveImpulseShape(AActor* Shape);
	USphereComponent* GetImpulseSphereComponent() const { return Sphere; }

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

	// Weak refs by design. The previous strong `TScriptInterface` array kept
	// destroyed actors alive whenever the corresponding `EndOverlap` event was
	// missed (actor PendingKill, level-streamed-out, or the overlap component
	// was destroyed before broadcasting). The weak form lets each entry self-
	// invalidate on actor destruction; OnTickNode resolves + prunes stale
	// entries before calling the interface, and AddImpulseShape validates
	// that the actor implements `IComposableCameraImpulseShapeInterface`
	// before storing. A non-implementing actor passed in by mistake is
	// rejected at Add-time rather than dispatched against a null interface
	// vtable at Tick-time.
	TArray<TWeakObjectPtr<AActor>> ImpulseShapeActors;

	FVector RawVelocity { FVector::ZeroVector };
	FVector OldVelocity { FVector::ZeroVector };
	TUniquePtr<TCameraInterpolator<TValueTypeWrapper<FVector>>> Interpolator_T;
};
