// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraCompositionPreservingTransition.h"

#include "ComposableCameraSystemModule.h"
#include "GameFramework/Actor.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "Utils/ComposableCameraActorInputSource.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowCompositionPreservingTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.CompositionPreserving"),
		0,
		TEXT("Show CompositionPreservingTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in turquoise accent.\n")
		TEXT("  - A line from source endpoint to the tracked subject.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	void BuildCompositionPreservingPoseInto(
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		const FVector& CapturedSubjectOffsetInSourceSpace,
		const FVector& CurrentSubjectLocation,
		const FRotator& DrivingRotation,
		float BlendWeight,
		FComposableCameraPose& OutPose)
	{
		const float ClampedBlendWeight = FMath::Clamp(BlendWeight, 0.f, 1.f);
		OutPose = CurrentSourcePose;
		OutPose.BlendBy(CurrentTargetPose, ClampedBlendWeight);

		const FVector LiveSubjectOffsetInTargetSpace =
			CurrentTargetPose.Rotation.UnrotateVector(CurrentSubjectLocation - CurrentTargetPose.Position);

		const FVector BlendedSubjectOffset = FMath::Lerp(
			CapturedSubjectOffsetInSourceSpace,
			LiveSubjectOffsetInTargetSpace,
			ClampedBlendWeight);
		OutPose.Position = CurrentSubjectLocation - DrivingRotation.RotateVector(BlendedSubjectOffset);
		OutPose.Rotation = DrivingRotation;
	}

	class FCompositionPreservingTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FCompositionPreservingTransitionEvaluator(
			const UComposableCameraCompositionPreservingTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraCompositionPreservingTransition::StaticClass())
			, SubjectActorSource(InTemplate ? InTemplate->SubjectActorSource : EComposableCameraActorInputSource::ControllerControlledPawn)
			, SubjectActor(InTemplate ? InTemplate->SubjectActor.Get() : nullptr)
		{
			if (InTemplate && InTemplate->DrivingTransition)
			{
				DrivingEvaluator = InTemplate->DrivingTransition->BuildTransitionEvaluator(
					InContextOwner, InOwningPCM, /*bCloneLegacyUObject=*/true);
			}
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			TSharedPtr<FCompositionPreservingTransitionEvaluator> Cloned =
				MakeEvaluator<FCompositionPreservingTransitionEvaluator>(*this);
			if (Cloned->DrivingEvaluator)
			{
				Cloned->DrivingEvaluator = Cloned->DrivingEvaluator->CloneEvaluator();
			}
			return Cloned;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			FComposableCameraTransitionEvaluator::AddReferencedObjects(Collector);
			Collector.AddReferencedObject(SubjectActor);
			if (DrivingEvaluator)
			{
				DrivingEvaluator->AddReferencedObjects(Collector);
			}
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return DrivingEvaluator
				? DrivingEvaluator->GetBlendWeightAt(NormalizedTime)
				: FMath::Clamp(NormalizedTime, 0.f, 1.f);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowCompositionPreservingTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCompositionPreserving();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

			AActor* Subject = ResolveSubjectActor();
			if (IsValid(Subject))
			{
				Draw.DrawLine(LastDebugSource.Position, Subject->GetActorLocation(), AccentColor,
					/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
			}
		}
#endif

	protected:
		virtual void OnBeginPlay(
			float /*DeltaTime*/,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& /*CurrentTargetPose*/) override
		{
			if (DrivingEvaluator)
			{
				float EffectiveTransitionTime = TransitionTime;
				if (EffectiveTransitionTime <= 0.f && DrivingEvaluator->GetTransitionTime() > 0.f)
				{
					EffectiveTransitionTime = DrivingEvaluator->GetTransitionTime();
					SetTransitionTime(EffectiveTransitionTime);
					RemainingTime = EffectiveTransitionTime;
				}
				DrivingEvaluator->TransitionEnabled(InitParams, GetContextOwner(), GetOwningPlayerCameraManager());
				DrivingEvaluator->SetTransitionTime(EffectiveTransitionTime);
				DrivingEvaluator->ResetTransitionState();
			}

			AActor* Subject = ResolveSubjectActor();
			if (IsValid(Subject))
			{
				const FVector SubjectOffsetFromSource = Subject->GetActorLocation() - CurrentSourcePose.Position;
				CapturedSubjectOffsetInSourceSpace = CurrentSourcePose.Rotation.UnrotateVector(SubjectOffsetFromSource);
				bHasCapturedSubjectComposition = true;
			}
			else
			{
				CapturedSubjectOffsetInSourceSpace = FVector::ZeroVector;
				bHasCapturedSubjectComposition = false;
			}
		}

		virtual void OnEvaluate(
			float DeltaTime,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose,
			FComposableCameraPose& OutPose) override
		{
			if (!DrivingEvaluator)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("CompositionPreservingTransition has no DrivingTransition. Falling back to target pose."));
				OutPose = CurrentTargetPose;
				return;
			}

			FComposableCameraPose DrivingPose;
			DrivingEvaluator->EvaluateInto(DeltaTime, CurrentSourcePose, CurrentTargetPose, DrivingPose);
			Percentage = DrivingEvaluator->IsFinished() ? 1.f : DrivingEvaluator->GetPercentage();

			AActor* Subject = ResolveSubjectActor();
			if (!bHasCapturedSubjectComposition || !IsValid(Subject))
			{
				OutPose = MoveTemp(DrivingPose);
				return;
			}

			BuildCompositionPreservingPoseInto(
				CurrentSourcePose,
				CurrentTargetPose,
				CapturedSubjectOffsetInSourceSpace,
				Subject->GetActorLocation(),
				DrivingPose.Rotation,
				Percentage,
				OutPose);
		}

		virtual void OnTransitionRetired() override
		{
			if (DrivingEvaluator)
			{
				DrivingEvaluator->Retire();
			}
		}

	private:
		AActor* ResolveSubjectActor() const
		{
			return ComposableCameraSystem::ResolveActorInput(
				SubjectActorSource,
				SubjectActor.Get(),
				GetOwningPlayerCameraManager(),
				GetWorldContextObject());
		}

		TSharedPtr<FComposableCameraTransitionEvaluator> DrivingEvaluator;
		EComposableCameraActorInputSource SubjectActorSource;
		TObjectPtr<AActor> SubjectActor = nullptr;
		FVector CapturedSubjectOffsetInSourceSpace = FVector::ZeroVector;
		bool bHasCapturedSubjectComposition = false;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraCompositionPreservingTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FCompositionPreservingTransitionEvaluator>(
		this, ContextOwner, OwningPCM);
}

void UComposableCameraCompositionPreservingTransition::OnBeginPlay_Implementation(
	float /*DeltaTime*/,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& /*CurrentTargetPose*/)
{
	if (DrivingTransition)
	{
		float EffectiveTransitionTime = TransitionTime;
		if (EffectiveTransitionTime <= 0.f && DrivingTransition->GetTransitionTime() > 0.f)
		{
			EffectiveTransitionTime = DrivingTransition->GetTransitionTime();
			SetTransitionTime(EffectiveTransitionTime);
			RemainingTime = EffectiveTransitionTime;
		}

		DrivingTransition->TransitionEnabled(InitParams);
		DrivingTransition->SetTransitionTime(EffectiveTransitionTime);
		DrivingTransition->ResetTransitionState();
	}

	bHasCapturedSubjectComposition = CaptureInitialSubjectComposition(CurrentSourcePose);
}

FComposableCameraPose UComposableCameraCompositionPreservingTransition::OnEvaluate_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	if (!DrivingTransition)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("CompositionPreservingTransition has no DrivingTransition. Falling back to target pose."));
		return CurrentTargetPose;
	}

	const FComposableCameraPose DrivingPose =
		DrivingTransition->Evaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose);
	Percentage = DrivingTransition->IsFinished() ? 1.f : DrivingTransition->GetPercentage();

	AActor* Subject = ResolveSubjectActor();
	if (!bHasCapturedSubjectComposition || !IsValid(Subject))
	{
		return DrivingPose;
	}

	return BuildCompositionPreservingPose(
		CurrentSourcePose,
		CurrentTargetPose,
		Subject->GetActorLocation(),
		DrivingPose.Rotation,
		Percentage);
}

float UComposableCameraCompositionPreservingTransition::GetBlendWeightAt(float NormalizedTime) const
{
	if (DrivingTransition)
	{
		return DrivingTransition->GetBlendWeightAt(NormalizedTime);
	}
	return FMath::Clamp(NormalizedTime, 0.f, 1.f);
}

void UComposableCameraCompositionPreservingTransition::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	Super::CopyRuntimeStateTo(Target);
	auto* TypedTarget = Cast<UComposableCameraCompositionPreservingTransition>(Target);
	if (!TypedTarget)
	{
		return;
	}
	TypedTarget->CapturedSubjectOffsetInSourceSpace = CapturedSubjectOffsetInSourceSpace;
	TypedTarget->bHasCapturedSubjectComposition = bHasCapturedSubjectComposition;
	if (DrivingTransition)
	{
		if (TypedTarget->DrivingTransition && TypedTarget->DrivingTransition != DrivingTransition)
		{
			DrivingTransition->CopyRuntimeStateTo(TypedTarget->DrivingTransition);
		}
		else
		{
			TypedTarget->DrivingTransition = DrivingTransition->CloneTransitionInstance(TypedTarget);
		}
	}
}

AActor* UComposableCameraCompositionPreservingTransition::ResolveSubjectActor() const
{
	return ComposableCameraSystem::ResolveActorInput(
		SubjectActorSource,
		SubjectActor.Get(),
		GetOwningPlayerCameraManager(),
		this);
}

bool UComposableCameraCompositionPreservingTransition::CaptureInitialSubjectComposition(
	const FComposableCameraPose& CurrentSourcePose)
{
	AActor* Subject = ResolveSubjectActor();
	if (!IsValid(Subject))
	{
		return false;
	}

	const FVector SubjectOffsetFromSource = Subject->GetActorLocation() - CurrentSourcePose.Position;
	CapturedSubjectOffsetInSourceSpace =
		CurrentSourcePose.Rotation.UnrotateVector(SubjectOffsetFromSource);

	return true;
}

FComposableCameraPose UComposableCameraCompositionPreservingTransition::BuildCompositionPreservingPose(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	const FVector& CurrentSubjectLocation,
	const FRotator& DrivingRotation,
	float BlendWeight) const
{
	FComposableCameraPose OutPose;
	BuildCompositionPreservingPoseInto(
		CurrentSourcePose,
		CurrentTargetPose,
		CapturedSubjectOffsetInSourceSpace,
		CurrentSubjectLocation,
		DrivingRotation,
		BlendWeight,
		OutPose);
	return OutPose;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraCompositionPreservingTransition::DrawTransitionDebug(
	FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowCompositionPreservingTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionCompositionPreserving();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	AActor* Subject = ResolveSubjectActor();
	if (IsValid(Subject))
	{
		Draw.DrawLine(LastDebugSource.Position, Subject->GetActorLocation(), AccentColor,
			/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
	}
}
#endif
