// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

namespace
{
	class FViewTargetTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FViewTargetTransitionEvaluator(
			const UComposableCameraViewTargetTransition* InTemplate,
			const FViewTargetTransitionParams& InParams,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraViewTargetTransition::StaticClass())
			, ViewTargetParams(InParams)
		{
			SetTransitionTime(InParams.BlendTime);
			ResetTransitionState();
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			return MakeEvaluator<FViewTargetTransitionEvaluator>(*this);
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return ViewTargetParams.GetBlendAlpha(FMath::Clamp(NormalizedTime, 0.f, 1.f));
		}

	protected:
		virtual void OnEvaluate(
			float /*DeltaTime*/,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose,
			FComposableCameraPose& OutPose) override
		{
			const float TotalTime = GetTransitionTime();
			const float Elapsed = TotalTime - GetRemainingTime();
			const float TimeFactor = (TotalTime > 0.f)
				? FMath::Clamp(Elapsed / TotalTime, 0.f, 1.f)
				: 1.f;

			const float BlendWeight = ViewTargetParams.GetBlendAlpha(TimeFactor);
			Percentage = BlendWeight;
			BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendWeight, OutPose);
		}

	private:
		FViewTargetTransitionParams ViewTargetParams;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraViewTargetTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FViewTargetTransitionEvaluator>(
		this, ViewTargetParams, ContextOwner, OwningPCM);
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraViewTargetTransition::BuildEvaluatorFromViewTargetParams(
	const FViewTargetTransitionParams& InParams,
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM)
{
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FViewTargetTransitionEvaluator>(
		nullptr, InParams, ContextOwner, OwningPCM);
}

void UComposableCameraViewTargetTransition::InitFromViewTargetParams(const FViewTargetTransitionParams& InParams)
{
	ViewTargetParams = InParams;
	SetTransitionTime(InParams.BlendTime);
	ResetTransitionState();
}

FComposableCameraPose UComposableCameraViewTargetTransition::OnEvaluate_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	const float Elapsed = GetTransitionTime() - GetRemainingTime();
	const float TimeFactor = (GetTransitionTime() > 0.f)
		? FMath::Clamp(Elapsed / GetTransitionTime(), 0.f, 1.f)
		: 1.f;

	const float BlendWeight = ViewTargetParams.GetBlendAlpha(TimeFactor);
	Percentage = BlendWeight;

	return BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendWeight);
}

float UComposableCameraViewTargetTransition::GetBlendWeightAt(float NormalizedTime) const
{
	return ViewTargetParams.GetBlendAlpha(FMath::Clamp(NormalizedTime, 0.f, 1.f));
}

void UComposableCameraViewTargetTransition::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	Super::CopyRuntimeStateTo(Target);
	if (auto* TypedTarget = Cast<UComposableCameraViewTargetTransition>(Target))
	{
		TypedTarget->ViewTargetParams = ViewTargetParams;
	}
}
