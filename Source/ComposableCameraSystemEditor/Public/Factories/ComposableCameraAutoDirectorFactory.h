// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Factories/Factory.h"
#include "ComposableCameraAutoDirectorFactory.generated.h"

/**
 * Factory for creating UComposableCameraAutoDirectorDataAsset instances from the Content Browser.
 */
UCLASS(ClassGroup = ComposableCameraSystemEditor)
class COMPOSABLECAMERASYSTEMEDITOR_API UComposableCameraAutoDirectorFactory : public UFactory
{
	GENERATED_BODY()

public:
	UComposableCameraAutoDirectorFactory(const FObjectInitializer& ObjectInitializer);

	virtual UObject* FactoryCreateNew(
		UClass* Class,
		UObject* Parent,
		FName Name,
		EObjectFlags Flags,
		UObject* Context,
		FFeedbackContext* Warn) override;
	virtual bool ShouldShowInNewMenu() const override;
};
