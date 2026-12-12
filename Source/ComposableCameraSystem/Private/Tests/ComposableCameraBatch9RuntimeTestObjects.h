// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "UObject/Interface.h"
#include "ComposableCameraBatch9RuntimeTestObjects.generated.h"

/** Test enum for Batch 9 EX_SwitchValue / cast / container CustomThunk opcode coverage. */
UENUM()
enum class EComposableCameraBatch9TestEnum : uint8
{
	First = 1,
	Second = 7,
	DefaultVal = 19
};

/** Minimal UInterface fixture for EX_ObjToInterfaceCast / EX_CrossInterfaceCast / EX_DynamicCast tests. */
UINTERFACE(MinimalAPI)
class UComposableCameraBatch9TestInterface : public UInterface
{
	GENERATED_BODY()
};

class IComposableCameraBatch9TestInterface
{
	GENERATED_BODY()
};

/** Second UInterface fixture for EX_CrossInterfaceCast tests. */
UINTERFACE(MinimalAPI)
class UComposableCameraBatch9AltInterface : public UInterface
{
	GENERATED_BODY()
};

class IComposableCameraBatch9AltInterface
{
	GENERATED_BODY()
};

/** Minimal UObject implementing both Batch 9 test interfaces. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch9TestObject : public UObject, public IComposableCameraBatch9TestInterface, public IComposableCameraBatch9AltInterface
{
	GENERATED_BODY()
};

/**
 * Host camera node fixture providing reflected properties for constructing real
 * Kismet VM bytecode (EX_SwitchValue, EX_DynamicCast, EX_Cast, EX_ArrayConst,
 * EX_SetConst, EX_MapConst, etc.) in Batch 9 thunk regression tests.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch9ThunkHostNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY()
	int32 SwitchIndex = 0;

	UPROPERTY()
	double SourceDouble = 42.5;

	UPROPERTY()
	float SourceFloat = 12.25f;

	UPROPERTY()
	EComposableCameraBatch9TestEnum EnumBranchVar = EComposableCameraBatch9TestEnum::Second;

	UPROPERTY()
	TArray<FString> ArrayTemplate;

	UPROPERTY()
	TSet<FString> SetTemplate;

	UPROPERTY()
	TMap<FString, int32> MapTemplate;

	UPROPERTY()
	TObjectPtr<UObject> ObjectVar;

	UPROPERTY()
	TScriptInterface<IComposableCameraBatch9TestInterface> InterfaceVar;

	UPROPERTY()
	FComposableCameraParameterBlock ParamBlockVar;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
		Pin.PinName = FName(TEXT("EnumOut"));
		Pin.DisplayName = FText::FromString(TEXT("Enum Out"));
		Pin.Direction = EComposableCameraPinDirection::Output;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraBatch9TestEnum>();
		Pin.bRequired = false;
	}
};

/**
 * Legacy UObject camera node exposing a non-object-referencing GenericProperty
 * container (TArray<int32>) opted into in-place modifier mutation so Batch 9
 * can verify transient Shell UObject storage and layout-change revalidation.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch9GenericPropNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	TArray<int32> IntList;

	UPROPERTY(EditAnywhere, Category = "Test")
	FString Label = TEXT("BaselineLabel");

	virtual bool SupportsInPlaceModifierProperty(FName PropertyName) const override
	{
		return PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9GenericPropNode, IntList)
			|| PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9GenericPropNode, Label);
	}
};

/** Non-POD struct A for duplicate variable/parameter name type-confusion regression test. */
USTRUCT()
struct FComposableCameraBatch9NonPodStructA
{
	GENERATED_BODY()

	FComposableCameraBatch9NonPodStructA()
		: Count(0)
	{
	}

	UPROPERTY(EditAnywhere, Category = "Test")
	FString Tag;

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 Count;
};

/** Non-POD struct B with incompatible layout for duplicate variable/parameter name regression test. */
USTRUCT()
struct FComposableCameraBatch9NonPodStructB
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Category = "Test")
	TArray<FString> Items;

	UPROPERTY(EditAnywhere, Category = "Test")
	FString Note;
};

/** Legacy UObject camera node exposing PinA (NonPodStructA) and PinB (NonPodStructB). */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch9DualStructNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	FComposableCameraBatch9NonPodStructA PinA;

	UPROPERTY(EditAnywhere, Category = "Test")
	FComposableCameraBatch9NonPodStructB PinB;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinA);
			Pin.DisplayName = FText::FromString(TEXT("Pin A"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Struct;
			Pin.StructType = FComposableCameraBatch9NonPodStructA::StaticStruct();
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinB);
			Pin.DisplayName = FText::FromString(TEXT("Pin B"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Struct;
			Pin.StructType = FComposableCameraBatch9NonPodStructB::StaticStruct();
			Pin.bRequired = false;
		}
	}
};

/**
 * Legacy UObject camera node that mutates LensViewConfig and sets
 * bLastTickFramingFailed during tick for SubGraph propagation regression tests.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch9LensAndFramingMutatorNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	bool bMutateLens = true;

	UPROPERTY(EditAnywhere, Category = "Test")
	float DesiredAspectRatio = 2.35f;

	UPROPERTY(EditAnywhere, Category = "Test")
	float DesiredPostProcessBlendWeight = 0.65f;

	UPROPERTY(EditAnywhere, Category = "Test")
	bool bTriggerFramingFailed = true;

	virtual void OnTickNode_Implementation(
		float DeltaTime,
		const FComposableCameraPose& CurrentCameraPose,
		FComposableCameraPose& OutCameraPose) override
	{
		OutCameraPose = CurrentCameraPose;
		if (bMutateLens)
		{
			FComposableCameraLensViewConfig Lens = GetLensViewConfig();
			Lens.bConstrainAspectRatio = true;
			Lens.AspectRatio = DesiredAspectRatio;
			Lens.PostProcessBlendWeight = DesiredPostProcessBlendWeight;
			Lens.bOverrideAspectRatioAxisConstraint = true;
			Lens.AspectRatioAxisConstraint = AspectRatio_MaintainXFOV;
			SetLensViewConfig(Lens);
		}
		if (bTriggerFramingFailed)
		{
			SetLastTickFramingFailed(true);
		}
	}
};
