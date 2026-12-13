// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraInstance.h"

#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Engine/World.h"

UComposableCameraInstance::UComposableCameraInstance()
	: Evaluator(MakeShared<FComposableCameraEvaluator>())
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		Evaluator->BindContext(nullptr, this);
	}
}

void UComposableCameraInstance::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraInstance* This = CastChecked<UComposableCameraInstance>(InThis);
	This->Evaluator->AddReferencedObjects(Collector);
	Super::AddReferencedObjects(InThis, Collector);
}

UWorld* UComposableCameraInstance::GetWorld() const
{
	if (HasAllFlags(RF_ClassDefaultObject))
	{
		return nullptr;
	}
	if (AComposableCameraPlayerCameraManager* PCM = Evaluator->GetOwningPlayerCameraManager())
	{
		if (UWorld* PCMWorld = PCM->GetWorld())
		{
			return PCMWorld;
		}
	}
	if (UObject* Outer = GetOuter())
	{
		if (UWorld* AsWorld = Cast<UWorld>(Outer))
		{
			return AsWorld;
		}
		return Outer->GetWorld();
	}
	return nullptr;
}

void UComposableCameraInstance::BindToPlayerCameraManager(AComposableCameraPlayerCameraManager* InManager)
{
	Evaluator->BindContext(InManager, this);
	if (InManager)
	{
		InManager->RegisterEvaluatorForEvaluation(Evaluator);
		InManager->BindCameraActionsForNewCamera(this);
	}
}

void UComposableCameraInstance::Initialize(AComposableCameraPlayerCameraManager* InManager)
{
	BindToPlayerCameraManager(InManager);
	Evaluator->RefreshCameraTags();
	Evaluator->InitializeNodes();
}

TSharedPtr<FComposableCameraEvaluationCameraLifetime> UComposableCameraInstance::AcquireEvaluationLifetime()
{
	TSharedPtr<FComposableCameraEvaluationCameraLifetime> Lifetime = EvaluationLifetime.Pin();
	if (!Lifetime)
	{
		Lifetime = MakeShared<FComposableCameraEvaluationCameraLifetime>(this);
		EvaluationLifetime = Lifetime;
	}
	return Lifetime;
}

TSharedRef<FComposableCameraRetiredTransitionListeners> UComposableCameraInstance::AcquireTransitionListeners()
{
	if (auto Existing = PendingTransitionListeners.Pin())
	{
		return Existing.ToSharedRef();
	}
	auto Listeners = MakeShared<FComposableCameraRetiredTransitionListeners>();
	PendingTransitionListeners = Listeners;
	return Listeners;
}

void UComposableCameraInstance::Retire()
{
	if (bIsRetired)
	{
		return;
	}
	bIsRetired = true;

	if (!IsGarbageCollecting())
	{
		Evaluator->StopEvaluation();
		Evaluator->TeardownNodes();
		Evaluator->ClearActionBindings();
		OnCameraRetired.Broadcast(this);
		// The final leaf often releases the outgoing camera before the PCM dispatches
		// completion. Preserve only the bindings, including any made after activation.
		if (auto Listeners = PendingTransitionListeners.Pin())
		{
			Listeners->OnTransitionStarted = MoveTemp(OnTransitionStarted);
			Listeners->OnTransitionCompleted = MoveTemp(OnTransitionCompleted);
			Listeners->OnTransitionInterrupted = MoveTemp(OnTransitionInterrupted);
		}
		MarkAsGarbage();
	}
}

#if WITH_EDITOR
FComposableCameraDebugSnapshot UComposableCameraInstance::SnapshotDebugState() const
{
	return Evaluator->SnapshotDebugState();
}
#endif
