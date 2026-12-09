// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraDynamicDeocclusionTransition.h"

#include "ComposableCameraSystemModule.h"
#include "Curves/CurveFloat.h"
#include "Kismet/GameplayStatics.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowDynamicDeocclusionTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.DynamicDeocclusion"),
		0,
		TEXT("Show DynamicDeocclusionTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in red accent.\n")
		TEXT("  - Every feeler ray emanating from the current blended pose,\n")
		TEXT("    drawn with its configured radius and length. Essential when\n")
		TEXT("    tuning feeler angles. You can see in 3D whether a feeler\n")
		TEXT("    actually points at the geometry it's supposed to dodge.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	class FDynamicDeocclusionTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FDynamicDeocclusionTransitionEvaluator(
			const UComposableCameraDynamicDeocclusionTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraDynamicDeocclusionTransition::StaticClass())
			, Feelers(InTemplate ? InTemplate->Feelers : TArray<FComposableCameraRayFeeler>{})
			, TraceChannel(InTemplate ? InTemplate->TraceChannel.GetValue() : ETraceTypeQuery::TraceTypeQuery1)
			, ActorTypesToIgnore(InTemplate ? InTemplate->ActorTypesToIgnore : TArray<TSoftClassPtr<AActor>>{})
			, DeocclusionSpeed(InTemplate ? InTemplate->DeocclusionSpeed : 1.f)
			, ResumeWaitingTime(InTemplate ? InTemplate->ResumeWaitingTime : 0.2f)
			, DeadPercentage(InTemplate ? InTemplate->DeadPercentage : 0.8f)
			, ResumeSpeed(InTemplate ? InTemplate->ResumeSpeed : 4.f)
		{
			if (InTemplate && InTemplate->DrivingTransition)
			{
				DrivingEvaluator = InTemplate->DrivingTransition->BuildTransitionEvaluator(
					InContextOwner, InOwningPCM, /*bCloneLegacyUObject=*/true);
			}
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			TSharedPtr<FDynamicDeocclusionTransitionEvaluator> Cloned =
				MakeEvaluator<FDynamicDeocclusionTransitionEvaluator>(*this);
			if (Cloned->DrivingEvaluator)
			{
				Cloned->DrivingEvaluator = Cloned->DrivingEvaluator->CloneEvaluator();
			}
			Cloned->ResolvedActorsToIgnore.Reset();
			return Cloned;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			FComposableCameraTransitionEvaluator::AddReferencedObjects(Collector);
			for (FComposableCameraRayFeeler& Feeler : Feelers)
			{
				Collector.AddReferencedObject(Feeler.StrengthCurve);
			}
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
			if (CVarShowDynamicDeocclusionTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}
			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionDynamicDeocclusion();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

			FComposableCameraPose BlendedPoseForFeelers;
			BlendedPoseForFeelers.Position = LastDebugBlended.Position;
			BlendedPoseForFeelers.Rotation = LastDebugBlended.Rotation;

			for (const FComposableCameraRayFeeler& Feeler : Feelers)
			{
				const FVector RayStart = Feeler.GetRayStartPosition(BlendedPoseForFeelers);
				const FVector RayEnd   = Feeler.GetRayEndPosition(BlendedPoseForFeelers);
				Draw.DrawLine(RayStart, RayEnd, AccentColor, /*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
				if (Feeler.Radius > 0.f)
				{
					Draw.DrawSphere(
						RayEnd, Feeler.Radius, AccentColor,
						/*Alpha=*/70, /*DepthPriority=*/SDPG_Foreground, /*bSolid=*/true,
						/*Segments=*/10, /*Thickness=*/0.0f, TEXT("Deocclusion Feeler"));
				}
			}
		}
#endif

	protected:
		virtual void OnBeginPlay(
			float /*DeltaTime*/,
			const FComposableCameraPose& /*CurrentSourcePose*/,
			const FComposableCameraPose& /*CurrentTargetPose*/) override
		{
			PreviousOffset = FVector::ZeroVector;
			ElapsedWaitingTime = 0.f;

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

			ActorsToIgnoreWeak.Reset();
			ResolvedActorsToIgnore.Reset();

			const UObject* WorldCtx = GetWorldContextObject();
			if (WorldCtx && GetWorld())
			{
				for (const TSoftClassPtr<AActor>& ActorType : ActorTypesToIgnore)
				{
					if (ActorType.IsValid())
					{
						TArray<AActor*> IgnoredActors;
						UGameplayStatics::GetAllActorsOfClass(WorldCtx, ActorType.Get(), IgnoredActors);
						ActorsToIgnoreWeak.Reserve(ActorsToIgnoreWeak.Num() + IgnoredActors.Num());
						for (AActor* Ignored : IgnoredActors)
						{
							ActorsToIgnoreWeak.Add(Ignored);
						}
					}
				}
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
					TEXT("DrivingTransition is not valid in ComposableCameraDynamicDeocclusionTransition."));
				OutPose = CurrentTargetPose;
				return;
			}

			FComposableCameraPose BasePose;
			DrivingEvaluator->EvaluateInto(DeltaTime, CurrentSourcePose, CurrentTargetPose, BasePose);
			OutPose = BasePose;
			OutPose.Position = PreviousOffset + BasePose.Position;
			FVector AggregateOffset = FVector::ZeroVector;

			const UObject* WorldCtx = GetWorldContextObject();
			if (WorldCtx && GetWorld() && !Feelers.IsEmpty())
			{
				ResolvedActorsToIgnore.Reset(ActorsToIgnoreWeak.Num());
				for (const TWeakObjectPtr<AActor>& Weak : ActorsToIgnoreWeak)
				{
					if (AActor* Live = Weak.Get(); IsValid(Live))
					{
						ResolvedActorsToIgnore.Add(Live);
					}
				}

				for (const FComposableCameraRayFeeler& Feeler : Feelers)
				{
					const FVector StartPosition = Feeler.GetRayStartPosition(OutPose);
					const FVector EndPosition = Feeler.GetRayEndPosition(OutPose);

					FHitResult Hit;
					UKismetSystemLibrary::SphereTraceSingle(
						WorldCtx,
						StartPosition,
						EndPosition,
						Feeler.Radius,
						TraceChannel,
						true,
						ResolvedActorsToIgnore,
						EDrawDebugTrace::None,
						Hit,
						true);

					if (Hit.bBlockingHit && Feeler.StrengthCurve)
					{
						const FVector Offset = OutPose.Rotation.RotateVector(Feeler.Offset.GetSafeNormal());
						AggregateOffset += Offset * Feeler.StrengthCurve->GetFloatValue(Hit.Distance);
					}
				}

				ResolvedActorsToIgnore.Reset();
			}

			if (AggregateOffset.IsZero())
			{
				ElapsedWaitingTime += DeltaTime;
			}
			else
			{
				ElapsedWaitingTime = 0.f;
			}

			const float TotalTransitionTime = GetTransitionTime();
			const float TransitionPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
				: 1.f;
			const float ClampedDeadPct = FMath::Clamp(DeadPercentage, 0.f, 1.f);
			const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
			FVector UnfadedOffset = PreviousOffset;
			FVector OutputOffset = PreviousOffset;
			if (ElapsedWaitingTime >= ResumeWaitingTime || TransitionPct >= ClampedDeadPct)
			{
				if (ResumeSpeed > UE_KINDA_SMALL_NUMBER)
				{
					UnfadedOffset = FMath::VInterpTo(PreviousOffset, FVector::ZeroVector, SafeDeltaTime, ResumeSpeed);
				}
				OutputOffset = UnfadedOffset;
				if (TransitionPct >= ClampedDeadPct)
				{
					const float TailSpan = FMath::Max(1.f - ClampedDeadPct, 1e-4f);
					const float TailAlpha = FMath::Clamp((TransitionPct - ClampedDeadPct) / TailSpan, 0.f, 1.f);
					const float SmoothFade = 1.f - (TailAlpha * TailAlpha * (3.f - 2.f * TailAlpha));
					OutputOffset *= SmoothFade;
				}
			}
			else if (DeocclusionSpeed > UE_KINDA_SMALL_NUMBER)
			{
				UnfadedOffset = FMath::VInterpTo(PreviousOffset, PreviousOffset + AggregateOffset, SafeDeltaTime, DeocclusionSpeed);
				OutputOffset = UnfadedOffset;
			}

			OutPose.Position = BasePose.Position + OutputOffset;
			PreviousOffset = UnfadedOffset;
			Percentage = DrivingEvaluator->GetPercentage();
		}

		virtual void OnTransitionRetired() override
		{
			if (DrivingEvaluator)
			{
				DrivingEvaluator->Retire();
			}
		}

	private:
		TSharedPtr<FComposableCameraTransitionEvaluator> DrivingEvaluator;
		TArray<FComposableCameraRayFeeler> Feelers;
		TEnumAsByte<ETraceTypeQuery> TraceChannel;
		TArray<TSoftClassPtr<AActor>> ActorTypesToIgnore;
		float DeocclusionSpeed = 1.f;
		float ResumeWaitingTime = 0.2f;
		float DeadPercentage = 0.8f;
		float ResumeSpeed = 4.f;

		FVector PreviousOffset = FVector::ZeroVector;
		float ElapsedWaitingTime = 0.f;
		TArray<TWeakObjectPtr<AActor>> ActorsToIgnoreWeak;
		TArray<AActor*> ResolvedActorsToIgnore;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraDynamicDeocclusionTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FDynamicDeocclusionTransitionEvaluator>(
		this, ContextOwner, OwningPCM);
}

void UComposableCameraDynamicDeocclusionTransition::OnBeginPlay_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	PreviousOffset = FVector::ZeroVector;
	ElapsedWaitingTime = 0.f;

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

	ActorsToIgnoreWeak.Reset();
	ResolvedActorsToIgnore.Reset();

	for (TSoftClassPtr<AActor> ActorType : ActorTypesToIgnore)
	{
		if (ActorType.IsValid())
		{
			TArray<AActor*> IgnoredActors;
			UGameplayStatics::GetAllActorsOfClass(this, ActorType.Get(), IgnoredActors);
			ActorsToIgnoreWeak.Reserve(ActorsToIgnoreWeak.Num() + IgnoredActors.Num());
			for (AActor* Ignored : IgnoredActors)
			{
				ActorsToIgnoreWeak.Add(Ignored);
			}
		}
	}
}

FComposableCameraPose UComposableCameraDynamicDeocclusionTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	if (!DrivingTransition)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("DrivingTransition is not valid in ComposableCameraDynamicDeocclusionTransition."));
		return CurrentTargetPose;
	}

	FComposableCameraPose BasePose = DrivingTransition->Evaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose);
	FComposableCameraPose CandidatePose = BasePose;
	CandidatePose.Position = PreviousOffset + BasePose.Position;
	FVector AggregateOffset = FVector::ZeroVector;

	ResolvedActorsToIgnore.Reset(ActorsToIgnoreWeak.Num());
	for (const TWeakObjectPtr<AActor>& Weak : ActorsToIgnoreWeak)
	{
		if (AActor* Live = Weak.Get(); IsValid(Live))
		{
			ResolvedActorsToIgnore.Add(Live);
		}
	}

	for (const auto& Feeler : Feelers)
	{
		FVector StartPosition = Feeler.GetRayStartPosition(CandidatePose);
		FVector EndPosition = Feeler.GetRayEndPosition(CandidatePose);

		FHitResult Hit;
		UKismetSystemLibrary::SphereTraceSingle(
			this,
			StartPosition,
			EndPosition,
			Feeler.Radius,
			TraceChannel,
			true,
			ResolvedActorsToIgnore,
			EDrawDebugTrace::None,
			Hit,
			true);

		if (Hit.bBlockingHit && Feeler.StrengthCurve)
		{
			FVector Offset = CandidatePose.Rotation.RotateVector(Feeler.Offset.GetSafeNormal());
			AggregateOffset += Offset * Feeler.StrengthCurve->GetFloatValue(Hit.Distance);
		}
	}

	if (AggregateOffset.IsZero())
	{
		ElapsedWaitingTime += DeltaTime;
	}
	else
	{
		ElapsedWaitingTime = 0.f;
	}

	const float TotalTransitionTime = GetTransitionTime();
	const float TransitionPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
		: 1.f;
	const float ClampedDeadPct = FMath::Clamp(DeadPercentage, 0.f, 1.f);
	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
	FVector UnfadedOffset = PreviousOffset;
	FVector OutputOffset = PreviousOffset;
	if (ElapsedWaitingTime >= ResumeWaitingTime || TransitionPct >= ClampedDeadPct)
	{
		if (ResumeSpeed > UE_KINDA_SMALL_NUMBER)
		{
			UnfadedOffset = FMath::VInterpTo(PreviousOffset, FVector::ZeroVector, SafeDeltaTime, ResumeSpeed);
		}
		OutputOffset = UnfadedOffset;
		if (TransitionPct >= ClampedDeadPct)
		{
			const float TailSpan = FMath::Max(1.f - ClampedDeadPct, 1e-4f);
			const float TailAlpha = FMath::Clamp((TransitionPct - ClampedDeadPct) / TailSpan, 0.f, 1.f);
			const float SmoothFade = 1.f - (TailAlpha * TailAlpha * (3.f - 2.f * TailAlpha));
			OutputOffset *= SmoothFade;
		}
	}
	else if (DeocclusionSpeed > UE_KINDA_SMALL_NUMBER)
	{
		UnfadedOffset = FMath::VInterpTo(PreviousOffset, PreviousOffset + AggregateOffset, SafeDeltaTime, DeocclusionSpeed);
		OutputOffset = UnfadedOffset;
	}

	CandidatePose.Position = BasePose.Position + OutputOffset;
	PreviousOffset = UnfadedOffset;
	Percentage = DrivingTransition->GetPercentage();
	ResolvedActorsToIgnore.Reset();
	return CandidatePose;
}

float UComposableCameraDynamicDeocclusionTransition::GetBlendWeightAt(float NormalizedTime) const
{
	if (DrivingTransition)
	{
		return DrivingTransition->GetBlendWeightAt(NormalizedTime);
	}
	return FMath::Clamp(NormalizedTime, 0.f, 1.f);
}

void UComposableCameraDynamicDeocclusionTransition::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	Super::CopyRuntimeStateTo(Target);
	auto* TypedTarget = Cast<UComposableCameraDynamicDeocclusionTransition>(Target);
	if (!TypedTarget)
	{
		return;
	}
	TypedTarget->PreviousOffset = PreviousOffset;
	TypedTarget->ElapsedWaitingTime = ElapsedWaitingTime;
	TypedTarget->ActorsToIgnoreWeak = ActorsToIgnoreWeak;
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

#if !UE_BUILD_SHIPPING
void UComposableCameraDynamicDeocclusionTransition::DrawTransitionDebug(
	FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowDynamicDeocclusionTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionDynamicDeocclusion();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	FComposableCameraPose BlendedPoseForFeelers;
	BlendedPoseForFeelers.Position = LastDebugBlended.Position;
	BlendedPoseForFeelers.Rotation = LastDebugBlended.Rotation;

	for (const FComposableCameraRayFeeler& Feeler : Feelers)
	{
		const FVector RayStart = Feeler.GetRayStartPosition(BlendedPoseForFeelers);
		const FVector RayEnd   = Feeler.GetRayEndPosition(BlendedPoseForFeelers);
		Draw.DrawLine(RayStart, RayEnd, AccentColor,
			/*Thickness=*/0.f, /*DepthPriority=*/SDPG_Foreground);
		if (Feeler.Radius > 0.f)
		{
			Draw.DrawSphere(
				RayEnd, Feeler.Radius, AccentColor,
				/*Alpha=*/70, /*DepthPriority=*/SDPG_Foreground, /*bSolid=*/true,
				/*Segments=*/10, /*Thickness=*/0.0f, TEXT("Deocclusion Feeler"));
		}
	}
}
#endif
