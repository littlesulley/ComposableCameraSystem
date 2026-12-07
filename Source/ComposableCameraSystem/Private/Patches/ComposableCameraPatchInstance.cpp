// Copyright 2026 Sulley. All Rights Reserved.

#include "Patches/ComposableCameraPatchInstance.h"
#include "Core/ComposableCameraEvaluator.h"

void UComposableCameraPatchInstance::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraPatchInstance* This = CastChecked<UComposableCameraPatchInstance>(InThis);
	if (This->Evaluator.IsValid())
	{
		This->Evaluator->AddReferencedObjects(Collector);
	}
	Super::AddReferencedObjects(InThis, Collector);
}
