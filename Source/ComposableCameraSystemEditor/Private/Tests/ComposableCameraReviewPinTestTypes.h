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
