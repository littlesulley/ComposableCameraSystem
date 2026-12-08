// Copyright 2026 Sulley. All Rights Reserved.

#include "Factories/ComposableCameraMeshProfileFactory.h"
#include "DataAssets/ComposableCameraMeshProfile.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraMeshProfileFactory)

UComposableCameraMeshProfileFactory::UComposableCameraMeshProfileFactory(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	bCreateNew = true;
	bEditAfterNew = true;
	SupportedClass = UComposableCameraMeshProfile::StaticClass();
}

UObject* UComposableCameraMeshProfileFactory::FactoryCreateNew(
	UClass* Class,
	UObject* Parent,
	FName Name,
	EObjectFlags Flags,
	UObject* Context,
	FFeedbackContext* Warn)
{
	return NewObject<UComposableCameraMeshProfile>(Parent, Class, Name, Flags | RF_Transactional);
}

bool UComposableCameraMeshProfileFactory::ConfigureProperties()
{
	return true;
}

bool UComposableCameraMeshProfileFactory::ShouldShowInNewMenu() const
{
	return true;
}
