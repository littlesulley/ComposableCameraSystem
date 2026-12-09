// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraTransitionEvaluator.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "UObject/UObjectGlobals.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "SceneManagement.h"
#endif

DECLARE_CYCLE_STAT(TEXT("TransitionEvaluator Evaluate"), STAT_CCS_TransitionEvaluator_Evaluate, STATGROUP_CCS);

FComposableCameraTransitionEvaluator::FComposableCameraTransitionEvaluator(
	const UComposableCameraTransitionBase* InTemplateTransition,
	UObject* InContextOwner,
	AComposableCameraPlayerCameraManager* InOwningPCM,
	const UClass* ExplicitTransitionClass)
	: TemplateTransition(InTemplateTransition)
	, ContextOwner(InContextOwner)
	, OwningPCM(InOwningPCM)
{
	if (!OwningPCM.IsValid() && InContextOwner)
	{
		if (auto* AsPCM = Cast<AComposableCameraPlayerCameraManager>(InContextOwner))
		{
			OwningPCM = AsPCM;
		}
		else
		{
			OwningPCM = InContextOwner->GetTypedOuter<AComposableCameraPlayerCameraManager>();
		}
	}

	const UClass* EffectiveClass = ExplicitTransitionClass
		? ExplicitTransitionClass
		: (InTemplateTransition ? InTemplateTransition->GetClass() : UComposableCameraTransitionBase::StaticClass());
	if (EffectiveClass)
	{
		TransitionClassFName = EffectiveClass->GetFName();
		TransitionClassTraceName = EffectiveClass->GetName();
	}

	if (InTemplateTransition)
	{
		TransitionTime = InTemplateTransition->GetTransitionTime();
		RemainingTime = TransitionTime;
	}
}

void FComposableCameraTransitionEvaluator::CopyBaseStateFromTransitionObject(
	const UComposableCameraTransitionBase& SourceObject)
{
	TransitionTime = SourceObject.TransitionTime;
	RemainingTime = SourceObject.RemainingTime;
	Percentage = SourceObject.Percentage;
	bFinished = SourceObject.bFinished;
	bFirstFrame = SourceObject.bFirstFrame;
	InitParams = SourceObject.InitParams;
	InitialSourceRotation = SourceObject.InitialSourceRotation;
	InitialTargetRotation = SourceObject.InitialTargetRotation;
	InitialRotationDelta = SourceObject.InitialRotationDelta;
	PreviousSourceRotation = SourceObject.PreviousSourceRotation;
	PreviousTargetRotation = SourceObject.PreviousTargetRotation;
	AccumulatedSourceRotationOffset = SourceObject.AccumulatedSourceRotationOffset;
	AccumulatedTargetRotationOffset = SourceObject.AccumulatedTargetRotationOffset;
	bHasLockedRotationPathState = SourceObject.bHasLockedRotationPathState;
	if (!OwningPCM.IsValid() && SourceObject.CachedPlayerCameraManager.IsValid())
	{
		OwningPCM = SourceObject.CachedPlayerCameraManager;
	}
#if !UE_BUILD_SHIPPING
	LastDebugSource = SourceObject.LastDebugSource;
	LastDebugTarget = SourceObject.LastDebugTarget;
	LastDebugBlended = SourceObject.LastDebugBlended;
#endif
}

void FComposableCameraTransitionEvaluator::TransitionEnabled(
	const FComposableCameraTransitionInitParams& InInitParams,
	UObject* InContextOwner,
	AComposableCameraPlayerCameraManager* InOwningPCM)
{
	InitParams = InInitParams;
	bFinished = false;
	if (InContextOwner)
	{
		ContextOwner = InContextOwner;
	}
	if (InOwningPCM)
	{
		OwningPCM = InOwningPCM;
	}
	else if (!OwningPCM.IsValid() && ContextOwner.IsValid())
	{
		if (auto* AsPCM = Cast<AComposableCameraPlayerCameraManager>(ContextOwner.Get()))
		{
			OwningPCM = AsPCM;
		}
		else
		{
			OwningPCM = ContextOwner->GetTypedOuter<AComposableCameraPlayerCameraManager>();
		}
	}
}

void FComposableCameraTransitionEvaluator::EvaluateInto(
	float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_TransitionEvaluator_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_TransitionEvaluator_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(*TransitionClassTraceName);

	const FComposableCameraPose* SourcePtr = &CurrentSourcePose;
	const FComposableCameraPose* TargetPtr = &CurrentTargetPose;
	FComposableCameraPose SourceSnapshot;
	FComposableCameraPose TargetSnapshot;
	if (&OutPose == &CurrentSourcePose)
	{
		SourceSnapshot = CurrentSourcePose;
		SourcePtr = &SourceSnapshot;
	}
	if (&OutPose == &CurrentTargetPose)
	{
		TargetSnapshot = CurrentTargetPose;
		TargetPtr = &TargetSnapshot;
	}

	if (bFirstFrame)
	{
		InitializeLockedRotationPathState(*SourcePtr, *TargetPtr);
		OnBeginPlay(DeltaTime, *SourcePtr, *TargetPtr);
	}
	else
	{
		UpdateLockedRotationPathState(*SourcePtr, *TargetPtr);
	}

	RemainingTime -= DeltaTime;
	if (RemainingTime <= 0.0f)
	{
		TransitionFinished();
		OutPose = *TargetPtr;
		return;
	}

	OnEvaluate(DeltaTime, *SourcePtr, *TargetPtr, OutPose);
	bFirstFrame = false;
}

void FComposableCameraTransitionEvaluator::TransitionFinished()
{
	bFinished = true;
	OnTransitionFinished();

	if (OnTransitionFinishesDelegate.IsBound())
	{
		OnTransitionFinishesDelegate.Broadcast();
		OnTransitionFinishesDelegate.Clear();
	}
}

void FComposableCameraTransitionEvaluator::SetTransitionTime(float NewTransitionTime)
{
	TransitionTime = NewTransitionTime;
	if (bFirstFrame)
	{
		RemainingTime = NewTransitionTime;
	}
}

void FComposableCameraTransitionEvaluator::ResetTransitionState()
{
	RemainingTime = TransitionTime;
	Percentage = 0.f;
	bFinished = false;
	bFirstFrame = true;
	bHasLockedRotationPathState = false;
	OnTransitionFinishesDelegate.Clear();
	InitialSourceRotation = FRotator::ZeroRotator;
	InitialTargetRotation = FRotator::ZeroRotator;
	InitialRotationDelta = FRotator::ZeroRotator;
	PreviousSourceRotation = FRotator::ZeroRotator;
	PreviousTargetRotation = FRotator::ZeroRotator;
	AccumulatedSourceRotationOffset = FRotator::ZeroRotator;
	AccumulatedTargetRotationOffset = FRotator::ZeroRotator;
}

void FComposableCameraTransitionEvaluator::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(TemplateTransition);
	InitParams.CurrentSourcePose.AddStructReferencedObjects(Collector);
	InitParams.PreviousSourcePose.AddStructReferencedObjects(Collector);
}

const UObject* FComposableCameraTransitionEvaluator::GetWorldContextObject() const
{
	if (const UObject* Owner = ContextOwner.Get())
	{
		if (Owner->GetWorld() || Owner->GetTypedOuter<AActor>())
		{
			return Owner;
		}
	}
	if (const AComposableCameraPlayerCameraManager* PCM = OwningPCM.Get())
	{
		return PCM;
	}
	if (const UObject* Owner = ContextOwner.Get())
	{
		return Owner;
	}
	return TemplateTransition.Get();
}

UWorld* FComposableCameraTransitionEvaluator::GetWorld() const
{
	if (const AComposableCameraPlayerCameraManager* PCM = OwningPCM.Get())
	{
		if (UWorld* World = PCM->GetWorld())
		{
			return World;
		}
	}
	if (const UObject* Owner = ContextOwner.Get())
	{
		if (UWorld* World = Owner->GetWorld())
		{
			return World;
		}
		if (const AActor* OuterActor = Owner->GetTypedOuter<AActor>())
		{
			return OuterActor->GetWorld();
		}
	}
	return TemplateTransition ? TemplateTransition->GetWorld() : nullptr;
}

void FComposableCameraTransitionEvaluator::BlendPosesByLockedRotationPathInto(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	float TargetWeight,
	FComposableCameraPose& OutPose) const
{
	OutPose = CurrentSourcePose;
	OutPose.BlendBy(CurrentTargetPose, TargetWeight);
	OutPose.Rotation = BlendRotationByLockedPath(TargetWeight);
}

FComposableCameraPose FComposableCameraTransitionEvaluator::BlendPosesByLockedRotationPath(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	float TargetWeight) const
{
	FComposableCameraPose ResultPose;
	BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, TargetWeight, ResultPose);
	return ResultPose;
}

FRotator FComposableCameraTransitionEvaluator::BlendRotationByLockedPath(float TargetWeight) const
{
	const float ClampedWeight = FMath::Clamp(TargetWeight, 0.f, 1.f);
	const FRotator BaseRotation =
		(InitialSourceRotation + InitialRotationDelta * ClampedWeight).GetNormalized();
	return ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, ClampedWeight);
}

FRotator FComposableCameraTransitionEvaluator::ApplyLiveRotationOffsetsToBaseRotation(
	const FRotator& BaseRotation,
	float TargetWeight) const
{
	const float ClampedWeight = FMath::Clamp(TargetWeight, 0.f, 1.f);
	const FRotator SourceOffset = AccumulatedSourceRotationOffset * (1.f - ClampedWeight);
	const FRotator TargetOffset = AccumulatedTargetRotationOffset * ClampedWeight;
	return (BaseRotation + SourceOffset + TargetOffset).GetNormalized();
}

void FComposableCameraTransitionEvaluator::InitializeLockedRotationPathState(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	InitialSourceRotation = CurrentSourcePose.Rotation;
	InitialTargetRotation = CurrentTargetPose.Rotation;
	InitialRotationDelta = (InitialTargetRotation - InitialSourceRotation).GetNormalized();
	PreviousSourceRotation = InitialSourceRotation;
	PreviousTargetRotation = InitialTargetRotation;
	AccumulatedSourceRotationOffset = FRotator::ZeroRotator;
	AccumulatedTargetRotationOffset = FRotator::ZeroRotator;
	bHasLockedRotationPathState = true;
}

void FComposableCameraTransitionEvaluator::UpdateLockedRotationPathState(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	if (!bHasLockedRotationPathState)
	{
		InitializeLockedRotationPathState(CurrentSourcePose, CurrentTargetPose);
		return;
	}

	AccumulatedSourceRotationOffset += (CurrentSourcePose.Rotation - PreviousSourceRotation).GetNormalized();
	AccumulatedTargetRotationOffset += (CurrentTargetPose.Rotation - PreviousTargetRotation).GetNormalized();
	PreviousSourceRotation = CurrentSourcePose.Rotation;
	PreviousTargetRotation = CurrentTargetPose.Rotation;
}

#if !UE_BUILD_SHIPPING
void FComposableCameraTransitionEvaluator::DrawStandardTransitionDebug(
	FComposableCameraDebugDrawSink& Draw,
	bool bViewerIsOutsideCamera,
	const FColor& AccentColor) const
{
	const FColor SourceColor = FComposableCameraViewportDebugColors::SourcePose();
	const FColor TargetColor = FComposableCameraViewportDebugColors::TargetPose();

	const FVector SrcPos   = LastDebugSource.Position;
	const FVector TgtPos   = LastDebugTarget.Position;
	const FVector BlendPos = LastDebugBlended.Position;

	Draw.DrawSphere(SrcPos, /*Radius=*/7.5f, SourceColor, /*Alpha=*/100, /*DepthPriority=*/SDPG_Foreground, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Source"));
	Draw.DrawSphere(TgtPos, 7.5f, TargetColor, 100, SDPG_Foreground, true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Target"));
	Draw.DrawSphere(BlendPos, 10.f, AccentColor, /*Alpha=*/130, SDPG_Foreground, true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Blend"));

	if (bViewerIsOutsideCamera)
	{
		FComposableCameraTracePose SourcePose;
		SourcePose.Location = SrcPos;
		SourcePose.Rotation = LastDebugSource.Rotation;
		SourcePose.FieldOfView = LastDebugSource.FOVDegrees;
		Draw.DrawCameraFrustum(SourcePose, SourceColor, /*DepthPriority=*/0, /*Scale=*/0.5f);

		FComposableCameraTracePose TargetPose;
		TargetPose.Location = TgtPos;
		TargetPose.Rotation = LastDebugTarget.Rotation;
		TargetPose.FieldOfView = LastDebugTarget.FOVDegrees;
		Draw.DrawCameraFrustum(TargetPose, TargetColor, /*DepthPriority=*/0, /*Scale=*/0.5f);
	}
}
#endif

// ----------------------------------------------------------------------------
// FLegacyUObjectTransitionEvaluator
// ----------------------------------------------------------------------------

FLegacyUObjectTransitionEvaluator::FLegacyUObjectTransitionEvaluator(
	const UComposableCameraTransitionBase* InSourceTransition,
	UObject* InContextOwner,
	AComposableCameraPlayerCameraManager* InOwningPCM,
	bool bCloneInstance)
	: FComposableCameraTransitionEvaluator(InSourceTransition, InContextOwner, InOwningPCM)
{
	if (!InSourceTransition)
	{
		return;
	}

	if (bCloneInstance)
	{
		UObject* EffectiveOuter = InContextOwner
			? InContextOwner
			: (InOwningPCM ? static_cast<UObject*>(InOwningPCM) : InSourceTransition->GetOuter());
		TransitionObject = InSourceTransition->CloneTransitionInstance(EffectiveOuter);
	}
	else
	{
		TransitionObject = const_cast<UComposableCameraTransitionBase*>(InSourceTransition);
	}

	if (TransitionObject && OwningPCM.IsValid() && !TransitionObject->CachedPlayerCameraManager.IsValid())
	{
		TransitionObject->CachedPlayerCameraManager = OwningPCM;
	}
}

void FLegacyUObjectTransitionEvaluator::TransitionEnabled(
	const FComposableCameraTransitionInitParams& InInitParams,
	UObject* InContextOwner,
	AComposableCameraPlayerCameraManager* InOwningPCM)
{
	FComposableCameraTransitionEvaluator::TransitionEnabled(InInitParams, InContextOwner, InOwningPCM);
	if (TransitionObject)
	{
		TransitionObject->TransitionEnabled(InInitParams);
		if (OwningPCM.IsValid())
		{
			TransitionObject->CachedPlayerCameraManager = OwningPCM;
		}
	}
}

void FLegacyUObjectTransitionEvaluator::EvaluateInto(
	float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	FComposableCameraPose& OutPose)
{
	if (!TransitionObject)
	{
		bFinished = true;
		OutPose = CurrentTargetPose;
		return;
	}

#if !UE_BUILD_SHIPPING
	TransitionObject->LastDebugSource = LastDebugSource;
	TransitionObject->LastDebugTarget = LastDebugTarget;
#endif

	const bool bWasFinished = TransitionObject->IsFinished();
	OutPose = TransitionObject->Evaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose);

#if !UE_BUILD_SHIPPING
	TransitionObject->LastDebugBlended = {
		OutPose.Position,
		OutPose.Rotation,
		static_cast<float>(OutPose.GetEffectiveFieldOfView())
	};
	LastDebugBlended = TransitionObject->LastDebugBlended;
#endif

	bFinished = TransitionObject->IsFinished();
	bFirstFrame = TransitionObject->bFirstFrame;
	TransitionTime = TransitionObject->GetTransitionTime();
	RemainingTime = TransitionObject->GetRemainingTime();
	Percentage = TransitionObject->GetPercentage();

	if (!bWasFinished && bFinished && OnTransitionFinishesDelegate.IsBound())
	{
		OnTransitionFinishesDelegate.Broadcast();
		OnTransitionFinishesDelegate.Clear();
	}
}

void FLegacyUObjectTransitionEvaluator::TransitionFinished()
{
	if (TransitionObject)
	{
		TransitionObject->TransitionFinished();
	}
	FComposableCameraTransitionEvaluator::TransitionFinished();
}

void FLegacyUObjectTransitionEvaluator::SetTransitionTime(float NewTransitionTime)
{
	FComposableCameraTransitionEvaluator::SetTransitionTime(NewTransitionTime);
	if (TransitionObject)
	{
		TransitionObject->SetTransitionTime(NewTransitionTime);
	}
}

void FLegacyUObjectTransitionEvaluator::ResetTransitionState()
{
	FComposableCameraTransitionEvaluator::ResetTransitionState();
	if (TransitionObject)
	{
		TransitionObject->ResetTransitionState();
	}
}

TSharedPtr<FComposableCameraTransitionEvaluator> FLegacyUObjectTransitionEvaluator::CloneEvaluator() const
{
	TSharedPtr<FLegacyUObjectTransitionEvaluator> Cloned = MakeEvaluator<FLegacyUObjectTransitionEvaluator>(
		TransitionObject.Get(),
		GetContextOwner(),
		GetOwningPlayerCameraManager(),
		/*bCloneInstance=*/true);
	Cloned->TemplateTransition = TemplateTransition;
#if !UE_BUILD_SHIPPING
	Cloned->LastDebugSource = LastDebugSource;
	Cloned->LastDebugTarget = LastDebugTarget;
	Cloned->LastDebugBlended = LastDebugBlended;
#endif
	return Cloned;
}

void FLegacyUObjectTransitionEvaluator::AddReferencedObjects(FReferenceCollector& Collector)
{
	if (TransitionObject)
	{
		Collector.AddReferencedObject(TransitionObject);
		if (TemplateTransition && TemplateTransition.Get() != TransitionObject.Get())
		{
			Collector.AddReferencedObject(TemplateTransition);
		}
	}
	else
	{
		FComposableCameraTransitionEvaluator::AddReferencedObjects(Collector);
	}
}

float FLegacyUObjectTransitionEvaluator::GetBlendWeightAt(float NormalizedTime) const
{
	return TransitionObject
		? TransitionObject->GetBlendWeightAt(NormalizedTime)
		: FComposableCameraTransitionEvaluator::GetBlendWeightAt(NormalizedTime);
}

bool FLegacyUObjectTransitionEvaluator::IsFinished() const
{
	return TransitionObject ? TransitionObject->IsFinished() : bFinished;
}

float FLegacyUObjectTransitionEvaluator::GetRemainingTime() const
{
	return TransitionObject ? TransitionObject->GetRemainingTime() : RemainingTime;
}

float FLegacyUObjectTransitionEvaluator::GetTransitionTime() const
{
	return TransitionObject ? TransitionObject->GetTransitionTime() : TransitionTime;
}

float FLegacyUObjectTransitionEvaluator::GetPercentage() const
{
	return TransitionObject ? TransitionObject->GetPercentage() : Percentage;
}

#if !UE_BUILD_SHIPPING
void FLegacyUObjectTransitionEvaluator::DrawTransitionDebug(
	FComposableCameraDebugDrawSink& Draw,
	bool bViewerIsOutsideCamera) const
{
	if (TransitionObject)
	{
		TransitionObject->LastDebugSource = LastDebugSource;
		TransitionObject->LastDebugTarget = LastDebugTarget;
		TransitionObject->LastDebugBlended = LastDebugBlended;
		TransitionObject->DrawTransitionDebug(Draw, bViewerIsOutsideCamera);
	}
}
#endif

void FLegacyUObjectTransitionEvaluator::OnTransitionRetired()
{
	if (TransitionObject)
	{
		TransitionObject->OnTransitionRetired();
	}
}
