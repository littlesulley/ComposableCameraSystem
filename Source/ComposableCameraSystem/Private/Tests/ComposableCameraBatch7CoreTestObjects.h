// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "StructUtils/InstancedStruct.h"
#include "ComposableCameraBatch7CoreTestObjects.generated.h"

/** Native POD struct fixture (IsNative() == true, IsBytewiseSafeStruct() == true). */
USTRUCT()
struct FComposableCameraBatch7PodStruct
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	float X;

	UPROPERTY(EditAnywhere, Category = "Test")
	float Y;
};

/** Native non-POD struct fixture wrapping a dynamic FInstancedStruct payload for nested UDS reference tests. */
USTRUCT()
struct FComposableCameraBatch7InstancedHolderStruct
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	FInstancedStruct Inner;
};

/** Legacy UObject camera node fixture with float + native POD struct inputs and float output for Batch 7 tests. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch7StructNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float InputA = 5.f;

	UPROPERTY(EditAnywhere, Category = "Test")
	FComposableCameraBatch7PodStruct PodConfig = { 1.f, 2.f };

	UPROPERTY(Transient)
	float OutputA = 0.f;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, InputA);
			Pin.DisplayName = FText::FromString(TEXT("Input A"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Float;
			Pin.bRequired = false;
			Pin.DefaultValueString = FString::SanitizeFloat(InputA);
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, PodConfig);
			Pin.DisplayName = FText::FromString(TEXT("Pod Config"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Struct;
			Pin.StructType = FComposableCameraBatch7PodStruct::StaticStruct();
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, OutputA);
			Pin.DisplayName = FText::FromString(TEXT("Output A"));
			Pin.Direction = EComposableCameraPinDirection::Output;
			Pin.PinType = EComposableCameraPinType::Float;
			Pin.bRequired = false;
		}
	}

	virtual void OnTickNode_Implementation(
		float DeltaTime,
		const FComposableCameraPose& CurrentCameraPose,
		FComposableCameraPose& OutCameraPose) override
	{
		OutputA = InputA + PodConfig.X;
		SetOutputPinValue<float>(GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, OutputA), OutputA);
		OutCameraPose = CurrentCameraPose;
		OutCameraPose.Position.Z = static_cast<double>(OutputA);
	}
};

/** Helper UObject counting UAsyncPlayCutsceneSequence::OnFinished and OnCancelled broadcasts. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch7CutsceneEventCounter : public UObject
{
	GENERATED_BODY()

public:
	int32 FinishedCount = 0;
	int32 CancelledCount = 0;

	UFUNCTION()
	void HandleFinished()
	{
		++FinishedCount;
	}

	UFUNCTION()
	void HandleCancelled()
	{
		++CancelledCount;
	}
};
