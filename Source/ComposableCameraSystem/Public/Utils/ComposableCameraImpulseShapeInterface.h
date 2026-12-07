// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraImpulseResolutionNode.h"
#include "UObject/Interface.h"
#include "ComposableCameraImpulseShapeInterface.generated.h"

UINTERFACE()
class COMPOSABLECAMERASYSTEM_API UComposableCameraImpulseShapeInterface : public UInterface
{
	GENERATED_BODY()
};

class IComposableCameraImpulseShapeInterface
{
	GENERATED_BODY()

public:
	virtual FVector GetForce(const FVector& CameraPosition) = 0;
	virtual FVector GetOrigin() = 0;
	virtual AActor* GetSelf() = 0;

	UFUNCTION()
	virtual void BindToOnComponentBeginOverlap(
		UPrimitiveComponent* OverlappedComponent,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		int32 OtherBodyIndex,
		bool bFromSweep,
		const FHitResult& SweepResult)
	{
		if (const auto* ImpulseSphere = Cast<UComposableCameraImpulseSphereComponent>(OtherComp))
		{
			if (UComposableCameraImpulseResolutionNode* Node = ImpulseSphere->OwningImpulseNode.Get(); IsValid(Node))
			{
				Node->AddImpulseShape(GetSelf());
			}
		}
	}

	UFUNCTION()
	virtual void BindToOnComponentEndOverlap(
		UPrimitiveComponent* OverlappedComponent,
		AActor* OtherActor,
		UPrimitiveComponent* OtherComp,
		int32 OtherBodyIndex)
	{
		if (const auto* ImpulseSphere = Cast<UComposableCameraImpulseSphereComponent>(OtherComp))
		{
			if (UComposableCameraImpulseResolutionNode* Node = ImpulseSphere->OwningImpulseNode.Get(); IsValid(Node))
			{
				Node->RemoveImpulseShape(GetSelf());
			}
		}
	}
};