// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraEvents.generated.h"

class UComposableCameraInstance;

/** Which binding received this event, even if its original camera has retired. */
UENUM(BlueprintType)
enum class EComposableCameraTransitionRole : uint8
{
	Manager,
	Source,
	Target,
	SourceAndTarget
};

/** Describes the endpoints at installation. Either instance may have retired by delivery. */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraTransitionEvent
{
	GENERATED_BODY()

	/** Unique within the owning camera manager, shared by all copies of this blend. */
	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	int64 TransitionId = 0;

	/** Destination context, including a resumed or background context. */
	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	FName ContextName;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	FName TransitionClass;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	float Duration = 0.f;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	TWeakObjectPtr<UComposableCameraInstance> SourceCamera;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	TWeakObjectPtr<UComposableCameraInstance> TargetCamera;

	/** Type asset names survive retirement. Legacy cameras use their instance names. */
	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	FName SourceName;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	FName TargetName;

	UPROPERTY(BlueprintReadOnly, Category = "Camera")
	EComposableCameraTransitionRole Role = EComposableCameraTransitionRole::Manager;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FComposableCameraTransitionEventDelegate,
	const FComposableCameraTransitionEvent&, Event);

enum class EComposableCameraQueuedEventKind : uint8
{
	Started,
	Completed,
	Interrupted
};

/** A retired instance moves its weak delegate bindings here until pending transitions drain. */
struct FComposableCameraRetiredTransitionListeners
{
	FComposableCameraTransitionEventDelegate OnTransitionStarted;
	FComposableCameraTransitionEventDelegate OnTransitionCompleted;
	FComposableCameraTransitionEventDelegate OnTransitionInterrupted;
};

/** No strong UObject references. The queue must not delay camera retirement. */
struct FComposableCameraQueuedEvent
{
	EComposableCameraQueuedEventKind Kind = EComposableCameraQueuedEventKind::Started;
	FComposableCameraTransitionEvent Transition;
	TSharedPtr<FComposableCameraRetiredTransitionListeners> SourceListeners;
	TSharedPtr<FComposableCameraRetiredTransitionListeners> TargetListeners;
};
