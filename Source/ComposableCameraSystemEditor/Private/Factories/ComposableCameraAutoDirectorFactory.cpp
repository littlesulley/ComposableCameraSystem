// Copyright 2026 Sulley. All Rights Reserved.

#include "Factories/ComposableCameraAutoDirectorFactory.h"

#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraAutoDirectorFactory)

UComposableCameraAutoDirectorFactory::UComposableCameraAutoDirectorFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bCreateNew = true;
	bEditAfterNew = true;
	SupportedClass = UComposableCameraAutoDirectorDataAsset::StaticClass();
}

UObject* UComposableCameraAutoDirectorFactory::FactoryCreateNew(
	UClass* Class,
	UObject* Parent,
	FName Name,
	EObjectFlags Flags,
	UObject* /*Context*/,
	FFeedbackContext* /*Warn*/)
{
	return NewObject<UComposableCameraAutoDirectorDataAsset>(Parent, Class, Name, Flags | RF_Transactional);
}

bool UComposableCameraAutoDirectorFactory::ShouldShowInNewMenu() const
{
	return true;
}
