// Copyright 2026 Sulley. All Rights Reserved.

#include "Events/ComposableCameraEvents.h"
#include "Events/ComposableCameraTransitionEventToken.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

namespace UE::ComposableCameras::Events
{
	template<typename ReceiverType>
	static const FComposableCameraTransitionEventDelegate& SelectDelegate(
		const ReceiverType& Receiver, EComposableCameraQueuedEventKind Kind)
	{
		switch (Kind)
		{
		case EComposableCameraQueuedEventKind::Started: return Receiver.OnTransitionStarted;
		case EComposableCameraQueuedEventKind::Completed: return Receiver.OnTransitionCompleted;
		case EComposableCameraQueuedEventKind::Interrupted: return Receiver.OnTransitionInterrupted;
		}
		checkNoEntry();
		return Receiver.OnTransitionInterrupted;
	}

	static void NotifyEndpoint(const TWeakObjectPtr<UComposableCameraInstance>& Camera,
		const TSharedPtr<FComposableCameraRetiredTransitionListeners>& Listeners,
		EComposableCameraQueuedEventKind Kind, FComposableCameraTransitionEvent& Event, EComposableCameraTransitionRole Role)
	{
		if (!Listeners) return;
		Event.Role = Role;
		if (const UComposableCameraInstance* Live = Camera.Get())
		{
			const auto& Delegate = SelectDelegate(*Live, Kind);
			if (Delegate.IsBound())
			{
				// A listener may cut away, retire this instance and run GC inside Broadcast.
				// Take a copy only for a bound live endpoint at event delivery.
				const FComposableCameraTransitionEventDelegate Snapshot = Delegate;
				Snapshot.Broadcast(Event);
			}
		}
		else
		{
			SelectDelegate(*Listeners, Kind).Broadcast(Event);
		}
	}
}

void FComposableCameraTransitionEventToken::Start(
	UComposableCameraEvaluationTree& Tree,
	FComposableCameraEvaluationTreeInnerNodeWrapper& Inner,
	UComposableCameraInstance* Source,
	UComposableCameraInstance* Target)
{
	AComposableCameraPlayerCameraManager* Manager = Tree.GetTypedOuter<AComposableCameraPlayerCameraManager>();
	if (!Manager)
	{
		Manager = Inner.TransitionEvaluator->GetOwningPlayerCameraManager();
	}
	if (!IsValid(Manager) || Manager->bCameraEventsClosed)
	{
		return;
	}

	const auto CameraName = [](const UComposableCameraInstance* Camera) -> FName
	{
		if (!IsValid(Camera)) return NAME_None;
		const UComposableCameraTypeAsset* Asset = Camera->GetSourceTypeAsset();
		return Asset ? Asset->GetFName() : Camera->GetFName();
	};

	Inner.EventToken = MakeShared<FComposableCameraTransitionEventToken>();
	Inner.EventToken->Owner = Manager;
	FComposableCameraQueuedEvent& StartRecord = Inner.EventToken->Record;
	if (IsValid(Source)) StartRecord.SourceListeners = Source->AcquireTransitionListeners();
	if (IsValid(Target)) StartRecord.TargetListeners = Target->AcquireTransitionListeners();
	FComposableCameraTransitionEvent& Data = StartRecord.Transition;
	Data.TransitionId = ++Manager->NextTransitionId;
	if (const UComposableCameraContextStack* Stack = Manager->GetContextStack())
	{
		Data.ContextName = Stack->GetContextNameForDirector(Tree.GetTypedOuter<UComposableCameraDirector>());
	}
	Data.TransitionClass = Inner.TransitionEvaluator->GetTransitionClassFName();
	Data.Duration = Inner.TransitionEvaluator->GetTransitionTime();
	Data.SourceCamera = Source;
	Data.TargetCamera = Target;
	Data.SourceName = CameraName(Source);
	Data.TargetName = CameraName(Target);

	// Reserve both records at installation, including all still-outstanding ends.
	auto& Queue = Manager->QueuedCameraEvents;
	const int32 Required = Queue.Num() + Manager->OpenTransitionCount + 2;
	if (Required > Queue.Max())
	{
		Queue.Reserve(FMath::Max(Required, Queue.Max() * 2));
	}
	++Manager->OpenTransitionCount;
	Queue.Add(StartRecord);
}

void FComposableCameraTransitionEventToken::Finish(bool bCompleted)
{
	AComposableCameraPlayerCameraManager* Manager = Owner.Get();
	if (Manager && !Manager->bCameraEventsClosed)
	{
		--Manager->OpenTransitionCount;
		Record.Kind = bCompleted ? EComposableCameraQueuedEventKind::Completed : EComposableCameraQueuedEventKind::Interrupted;
		Manager->QueuedCameraEvents.Add(MoveTemp(Record));
	}
	Owner.Reset();
}

FComposableCameraTransitionEventToken::~FComposableCameraTransitionEventToken()
{
	// No UObject calls from GC, and never broadcast from a tree destructor.
	if (IsInGameThread() && !IsGarbageCollecting())
	{
		Finish(false);
	}
}

void AComposableCameraPlayerCameraManager::DispatchCameraEvents()
{
	using namespace UE::ComposableCameras::Events;
	const int32 BatchSize = QueuedCameraEvents.Num();
	if (BatchSize == 0 || bCameraEventsClosed) return;

	// Pin the record by value. A callback may relocate the queue or retire either endpoint.
	for (int32 Index = 0; Index < BatchSize; ++Index)
	{
		FComposableCameraQueuedEvent Record = MoveTemp(QueuedCameraEvents[Index]);
		SelectDelegate(*this, Record.Kind).Broadcast(Record.Transition);
		if (bCameraEventsClosed) return;

		const bool bSameCamera = Record.SourceListeners == Record.TargetListeners;
		NotifyEndpoint(Record.Transition.SourceCamera, Record.SourceListeners, Record.Kind, Record.Transition,
			bSameCamera ? EComposableCameraTransitionRole::SourceAndTarget : EComposableCameraTransitionRole::Source);
		if (bCameraEventsClosed) return;
		if (!bSameCamera)
		{
			NotifyEndpoint(Record.Transition.TargetCamera, Record.TargetListeners, Record.Kind, Record.Transition,
				EComposableCameraTransitionRole::Target);
			if (bCameraEventsClosed) return;
		}
	}
	QueuedCameraEvents.RemoveAt(0, BatchSize, EAllowShrinking::No);
}
