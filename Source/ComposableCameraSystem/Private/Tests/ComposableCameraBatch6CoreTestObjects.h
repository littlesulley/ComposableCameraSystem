// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "GameFramework/Actor.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "UObject/UnrealType.h"
#include "ComposableCameraBatch6CoreTestObjects.generated.h"

/** Non-POD USTRUCT fixture holding both heap FString and GC-tracked UObject reference. */
USTRUCT()
struct FComposableCameraBatch6NonPodStruct
{
	GENERATED_BODY()

	UPROPERTY()
	FString Label;

	UPROPERTY()
	TObjectPtr<UObject> EmbeddedRef = nullptr;
};

/** Nested non-POD USTRUCT fixture containing a TArray of FComposableCameraBatch6NonPodStruct. */
USTRUCT()
struct FComposableCameraBatch6NestedNonPodStruct
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<FComposableCameraBatch6NonPodStruct> Items;
};

/** Legacy camera node fixture whose OnInitialize invokes a test-supplied re-entrant callback. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch6ReentrantInitNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	inline static TFunction<void()> GOnInitializeCallback;

#if WITH_DEV_AUTOMATION_TESTS
	inline static TFunction<void(UComposableCameraCameraNodeBase*)> GOnFirstTickCallback;
	virtual void OnFirstTickNode_Implementation() override
	{
		if (GOnFirstTickCallback)
		{
			GOnFirstTickCallback(this);
		}
	}

	inline static TFunction<void()> GOnTickCallback;
	virtual void OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&) override
	{
		if (GOnTickCallback)
		{
			GOnTickCallback();
		}
	}
#endif

	virtual void OnInitialize_Implementation() override
	{
		if (GOnInitializeCallback)
		{
			GOnInitializeCallback();
		}
	}
};

/** Custom whole-node modifier fixture that intercepts the BlueprintImplementableEvent ApplyModifier in C++. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch6CustomWholeNodeModifier : public UComposableCameraModifierBase
{
	GENERATED_BODY()

public:
	TFunction<void(UComposableCameraCameraNodeBase*)> OnApplyCallback;

	virtual void ProcessEvent(UFunction* Function, void* Parms) override
	{
		static const FName NAME_ApplyModifier(TEXT("ApplyModifier"));
		if (Function && Function->GetFName() == NAME_ApplyModifier && Parms)
		{
			if (const FObjectPropertyBase* NodeProp = FindFProperty<FObjectPropertyBase>(Function, TEXT("Node")))
			{
				UComposableCameraCameraNodeBase* TargetNode =
					Cast<UComposableCameraCameraNodeBase>(NodeProp->GetObjectPropertyValue_InContainer(Parms));
				if (OnApplyCallback)
				{
					OnApplyCallback(TargetNode);
				}
				return;
			}
		}
		Super::ProcessEvent(Function, Parms);
	}
};

/** Helper listener bound to ULevelSequencePlayer::OnStop to deterministically simulate MovieScene pre-animated ViewTarget restore during Stop(). */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch6CutsceneStopRestoreProxy : public UObject
{
	GENERATED_BODY()

public:
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> PCM;
	TWeakObjectPtr<AActor> RestoreViewTarget;
	bool bRestoreCalled = false;

	UFUNCTION()
	void HandleSequenceStop()
	{
		bRestoreCalled = true;
		if (PCM.IsValid() && RestoreViewTarget.IsValid())
		{
			PCM->SetViewTarget(RestoreViewTarget.Get());
		}
	}
};
