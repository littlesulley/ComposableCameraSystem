// Copyright 2026 Sulley. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/PlayerController.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ComposableCameraReviewLifecycleTestObjects.generated.h"

/** External lifetime observer: deliberately outside camera evaluation callbacks. */
UCLASS(Hidden, MinimalAPI)
class AComposableCameraReviewLifecycleController : public APlayerController
{
	GENERATED_BODY()
public:
	TFunction<void(AActor*)> DestroyedCallback;
	UFUNCTION()
	void ObserveDestroyed(AActor* Actor)
	{
		if (DestroyedCallback) DestroyedCallback(Actor);
	}
	UFUNCTION()
	TArray<float> ProvideWeights() { return {1.f, 1.f}; }
};

UCLASS(Hidden, MinimalAPI)
class UComposableCameraReviewCounterNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& Input,
		FComposableCameraPose& Output) override
	{
		const float Value = GetInternalVariable<float>(TEXT("Counter")) + 1.f;
		SetInternalVariable<float>(TEXT("Counter"), Value);
		Output.Position.X = Value;
	}
};
