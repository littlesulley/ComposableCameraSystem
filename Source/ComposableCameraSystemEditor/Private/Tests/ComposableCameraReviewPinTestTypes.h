// Copyright 2026 Sulley. All Rights Reserved.
#pragma once

#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ComposableCameraReviewPinTestTypes.generated.h"

/** Blueprint supplies Payload so recompilation replaces its actual reflected property. */
UCLASS(Transient, Blueprintable)
class UComposableCameraReviewPinTestNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
};

/** Custom USTRUCT with 16-byte SIMD alignment for K2-01 unwired struct dynamic pin compilation & execution test. */
USTRUCT(BlueprintType)
struct FCCSK2CustomStructTestPayload
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	FQuat Orientation = FQuat::Identity;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	float Weight = 1.f;
};
