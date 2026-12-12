// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ComposableCameraBatch8RuntimeTestObjects.generated.h"

/** Test enum for Batch 8 CustomThunk literal bytecode regression coverage. */
UENUM()
enum class EComposableCameraBatch8TestEnum : uint8
{
	Alpha = 0,
	Beta = 5,
	Gamma = 12
};

/**
 * Legacy UObject camera node fixture whose GetPinDeclarations intentionally
 * mismatches backing UPROPERTY types (e.g. Transform pin on bool field,
 * Vector3D pin on float field, Float pin on FTransform field, Actor pin on
 * float field) with canary fields placed immediately after each target field
 * to detect any buffer overflow or type-confusion write.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch8MismatchedPinNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	bool TinyFlag = false;

	UPROPERTY(EditAnywhere, Category = "Test")
	uint32 CanaryAfterFlag = 0xDEADBEEFu;

	UPROPERTY(EditAnywhere, Category = "Test")
	float ScalarVal = 3.5f;

	UPROPERTY(EditAnywhere, Category = "Test")
	uint32 CanaryAfterScalar = 0xCAFEBABEu;

	UPROPERTY(EditAnywhere, Category = "Test")
	FTransform TransformVal = FTransform::Identity;

	UPROPERTY(EditAnywhere, Category = "Test")
	uint32 CanaryAfterTransform = 0x12345678u;

	UPROPERTY(EditAnywhere, Category = "Test")
	float NotAnObject = 1.25f;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, TinyFlag);
			Pin.DisplayName = FText::FromString(TEXT("Tiny Flag (Mismatched Transform)"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Transform;
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, ScalarVal);
			Pin.DisplayName = FText::FromString(TEXT("Scalar Val (Mismatched Vector3D)"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Vector3D;
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, TransformVal);
			Pin.DisplayName = FText::FromString(TEXT("Transform Val (Mismatched Float)"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Float;
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, NotAnObject);
			Pin.DisplayName = FText::FromString(TEXT("NotAnObject (Mismatched Actor)"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Actor;
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = FName(TEXT("EnumOut"));
			Pin.DisplayName = FText::FromString(TEXT("Enum Out"));
			Pin.Direction = EComposableCameraPinDirection::Output;
			Pin.PinType = EComposableCameraPinType::Enum;
			Pin.EnumType = StaticEnum<EComposableCameraBatch8TestEnum>();
			Pin.bRequired = false;
		}
	}
};

/** Helper UObject counting UAsyncPlayCutsceneSequence OnFinished / OnCancelled broadcasts. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch8CutsceneEventCounter : public UObject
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
