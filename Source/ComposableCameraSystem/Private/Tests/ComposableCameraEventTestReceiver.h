// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Events/ComposableCameraEvents.h"
#include "ComposableCameraEventTestReceiver.generated.h"

/** Observe the same dynamic multicast delegates used by Blueprint listeners. */
UCLASS(Hidden, Transient)
class UComposableCameraEventTestReceiver : public UObject
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	TArray<int64> Started;
	TArray<int64> Completed;
	TArray<int64> Interrupted;
	FName LastContext;
	EComposableCameraTransitionRole StartRole = EComposableCameraTransitionRole::Manager;
	EComposableCameraTransitionRole EndRole = EComposableCameraTransitionRole::Manager;
	TFunction<void()> StartedCallback;

	UFUNCTION()
	void HandleStarted(const FComposableCameraTransitionEvent& Event)
	{
		Started.Add(Event.TransitionId);
		LastContext = Event.ContextName;
		StartRole = Event.Role;
		if (StartedCallback) StartedCallback();
	}

	UFUNCTION()
	void HandleCompleted(const FComposableCameraTransitionEvent& Event)
	{
		Completed.Add(Event.TransitionId);
		EndRole = Event.Role;
	}

	UFUNCTION()
	void HandleInterrupted(const FComposableCameraTransitionEvent& Event)
	{
		Interrupted.Add(Event.TransitionId);
		EndRole = Event.Role;
	}
#endif
};
