// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraInertializedTransition.h"

#include "ComposableCameraSystemModule.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowInertializedTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.Inertialized"),
		0,
		TEXT("Show InertializedTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in hot-pink accent.\n")
		TEXT("  - The polynomial path sampled as a 32-segment polyline. Usually\n")
		TEXT("    overshoots the straight source-to-target line. That overshoot\n")
		TEXT("    IS the signature of inertialization.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);

	constexpr int32 InertializedDebugSampleCount = 32;
}
#endif

template struct ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer>;
template struct ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer>;

namespace
{
	float ComputeInertializedAutoBlendTime(
		bool bAutoTransitionTime,
		float MaxAcceleration,
		float ConfiguredTransitionTime,
		float InDeltaTime,
		const FComposableCameraPose& LastSourceCameraPose,
		const FComposableCameraPose& ThisSourceCameraPose,
		const FComposableCameraPose& CurrentTargetPose)
	{
		if (!bAutoTransitionTime)
		{
			return ConfiguredTransitionTime;
		}
		if (MaxAcceleration <= UE_KINDA_SMALL_NUMBER)
		{
			return FMath::Max(ConfiguredTransitionTime, UE_KINDA_SMALL_NUMBER);
		}

		const FVector LastCameraLocation = LastSourceCameraPose.Position;
		const FVector ThisCameraLocation = ThisSourceCameraPose.Position;
		FVector InitialDirection = ThisCameraLocation - CurrentTargetPose.Position;
		const FVector PreviousDirection = LastCameraLocation - CurrentTargetPose.Position;
		const float InitialMagnitude = InitialDirection.Length();
		InitialDirection.Normalize();
		const float PreviousMagnitude = PreviousDirection.Dot(InitialDirection);
		const float Velocity = (InDeltaTime > UE_KINDA_SMALL_NUMBER)
			? ((InitialMagnitude - PreviousMagnitude) / InDeltaTime)
			: 0.f;

		float AutoBlendTime = 1.f;
		const float VelocitySqTerm = 64.f * Velocity * Velocity;
		float Discriminant = VelocitySqTerm + 80.f * MaxAcceleration * InitialMagnitude;
		if (Discriminant >= 0.f)
		{
			AutoBlendTime = FMath::Max(AutoBlendTime, (8.f * Velocity + FMath::Sqrt(Discriminant)) / (2.f * MaxAcceleration));
		}
		Discriminant = VelocitySqTerm - 80.f * MaxAcceleration * InitialMagnitude;
		if (Discriminant >= 0.f)
		{
			AutoBlendTime = FMath::Max(AutoBlendTime, (-8.f * Velocity + FMath::Sqrt(Discriminant)) / (2.f * MaxAcceleration));
		}
		return AutoBlendTime;
	}
}

FComposableCameraInertializedTransitionEvaluator::FComposableCameraInertializedTransitionEvaluator(
	const UComposableCameraInertializedTransition* InTemplate,
	UObject* InContextOwner,
	AComposableCameraPlayerCameraManager* InOwningPCM)
	: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraInertializedTransition::StaticClass())
	, bAutoTransitionTime(InTemplate ? InTemplate->bAutoTransitionTime : false)
	, MaxAcceleration(InTemplate ? InTemplate->MaxAcceleration : 100.f)
	, AdditiveCurve(InTemplate ? InTemplate->AdditiveCurve.Get() : nullptr)
	, AdditiveCurveWeight(InTemplate ? InTemplate->AdditiveCurveWeight : 0.5f)
	, AdditiveCurveShape(InTemplate ? InTemplate->AdditiveCurveShape : 10.f)
{
}

TSharedPtr<FComposableCameraTransitionEvaluator> FComposableCameraInertializedTransitionEvaluator::CloneEvaluator() const
{
	return MakeEvaluator<FComposableCameraInertializedTransitionEvaluator>(*this);
}

void FComposableCameraInertializedTransitionEvaluator::AddReferencedObjects(FReferenceCollector& Collector)
{
	FComposableCameraTransitionEvaluator::AddReferencedObjects(Collector);
	Collector.AddReferencedObject(AdditiveCurve);
}

float FComposableCameraInertializedTransitionEvaluator::ComputeActualBlendTime(
	float InDeltaTime,
	const FComposableCameraPose& LastSourceCameraPose,
	const FComposableCameraPose& ThisSourceCameraPose,
	const FComposableCameraPose& CurrentTargetPose) const
{
	return ComputeInertializedAutoBlendTime(
		bAutoTransitionTime,
		MaxAcceleration,
		TransitionTime,
		InDeltaTime,
		LastSourceCameraPose,
		ThisSourceCameraPose,
		CurrentTargetPose);
}

void FComposableCameraInertializedTransitionEvaluator::OnBeginPlay(
	float /*DeltaTime*/,
	const FComposableCameraPose& /*CurrentSourcePose*/,
	const FComposableCameraPose& CurrentTargetPose)
{
	const FComposableCameraPose& LastSourceCameraPose = InitParams.PreviousSourcePose;
	const FComposableCameraPose& ThisSourceCameraPose = InitParams.CurrentSourcePose;
	const float InitDeltaTime = InitParams.DeltaTime;

	TransitionTime = ComputeActualBlendTime(InitDeltaTime, LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose);
	RemainingTime = TransitionTime;

	PositionalInertializer = ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer>{
		LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime
	};
	RotationalInertializer = ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer>{
		LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime
	};

#if !UE_BUILD_SHIPPING
	DebugPathOffsets.Reset(InertializedDebugSampleCount + 1);
	for (int32 i = 0; i <= InertializedDebugSampleCount; ++i)
	{
		const float t = static_cast<float>(i) / static_cast<float>(InertializedDebugSampleCount);
		const float BlendDuration = t * TransitionTime;
		DebugPathOffsets.Add(PositionalInertializer.Evaluate(BlendDuration, FVector::ZeroVector));
	}
#endif
}

void FComposableCameraInertializedTransitionEvaluator::OnEvaluate(
	float /*DeltaTime*/,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	FComposableCameraPose& OutPose)
{
	const float BlendDuration = TransitionTime - RemainingTime;
	const float BlendPct = (TransitionTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp(BlendDuration / TransitionTime, 0.f, 1.f)
		: 1.f;
	Percentage = BlendPct;

	BlendPosesByLockedRotationPathInto(CurrentSourcePose, CurrentTargetPose, BlendPct, OutPose);

	if (AdditiveCurve)
	{
		OutPose.Position = PositionalInertializer.Evaluate(
			BlendDuration, CurrentTargetPose.Position, BlendPct, AdditiveCurve, AdditiveCurveWeight, AdditiveCurveShape);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(
			BlendDuration, GetInitialTargetRotation(), BlendPct, AdditiveCurve, AdditiveCurveWeight, AdditiveCurveShape);
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}
	else
	{
		OutPose.Position = PositionalInertializer.Evaluate(BlendDuration, CurrentTargetPose.Position);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(BlendDuration, GetInitialTargetRotation());
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}
}

#if !UE_BUILD_SHIPPING
void FComposableCameraInertializedTransitionEvaluator::DrawTransitionDebug(
	FComposableCameraDebugDrawSink& Draw,
	bool bViewerIsOutsideCamera) const
{
	if (CVarShowInertializedTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos())
	{
		return;
	}

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionInertialized();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	if (DebugPathOffsets.Num() < 2)
	{
		return;
	}

	const FVector TgtPos = LastDebugTarget.Position;
	FVector PrevPoint = DebugPathOffsets[0] + TgtPos;
	for (int32 i = 1; i < DebugPathOffsets.Num(); ++i)
	{
		const FVector NextPoint = DebugPathOffsets[i] + TgtPos;
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor, /*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraInertializedTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FComposableCameraInertializedTransitionEvaluator>(
		this, ContextOwner, OwningPCM);
}

void UComposableCameraInertializedTransition::OnBeginPlay_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	const FComposableCameraPose& LastSourceCameraPose = InitParams.PreviousSourcePose;
	const FComposableCameraPose& ThisSourceCameraPose = InitParams.CurrentSourcePose;
	const float InitDeltaTime = InitParams.DeltaTime;

	TransitionTime = GetActualBlendTime(InitDeltaTime, LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose);
	RemainingTime = TransitionTime;

	PositionalInertializer = ComposableCameraInitializer<FVector, ComposableCameraIndependentPositionalInertializer>{
		LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime
	};
	RotationalInertializer = ComposableCameraInitializer<FRotator, ComposableCameraRotationalInertializer>{
		LastSourceCameraPose, ThisSourceCameraPose, CurrentTargetPose, TransitionTime, InitDeltaTime
	};

#if !UE_BUILD_SHIPPING
	DebugPathOffsets.Reset();
	DebugPathOffsets.Reserve(InertializedDebugSampleCount + 1);
	for (int32 i = 0; i <= InertializedDebugSampleCount; ++i)
	{
		const float t = static_cast<float>(i) / static_cast<float>(InertializedDebugSampleCount);
		const float BlendDuration = t * TransitionTime;
		DebugPathOffsets.Add(PositionalInertializer.Evaluate(BlendDuration, FVector::ZeroVector));
	}
#endif
}

FComposableCameraPose UComposableCameraInertializedTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	const float BlendDuration = TransitionTime - RemainingTime;
	const float BlendPct = (TransitionTime > UE_KINDA_SMALL_NUMBER) ? FMath::Clamp(BlendDuration / TransitionTime, 0.f, 1.f) : 1.f;
	Percentage = BlendPct;

	FComposableCameraPose OutPose = BlendPosesByLockedRotationPath(CurrentSourcePose, CurrentTargetPose, BlendPct);
	if (AdditiveCurve)
	{
		OutPose.Position = PositionalInertializer.Evaluate(BlendDuration, CurrentTargetPose.Position, BlendPct, AdditiveCurve, AdditiveCurveWeight, AdditiveCurveShape);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(BlendDuration, GetInitialTargetRotation(), BlendPct, AdditiveCurve, AdditiveCurveWeight, AdditiveCurveShape);
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}
	else
	{
		OutPose.Position = PositionalInertializer.Evaluate(BlendDuration, CurrentTargetPose.Position);
		const FRotator BaseRotation = RotationalInertializer.Evaluate(BlendDuration, GetInitialTargetRotation());
		OutPose.Rotation = ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, BlendPct);
	}
	return OutPose;
}

void UComposableCameraInertializedTransition::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	Super::CopyRuntimeStateTo(Target);
	auto* TypedTarget = Cast<UComposableCameraInertializedTransition>(Target);
	if (!TypedTarget)
	{
		return;
	}
	TypedTarget->RotationalInertializer = RotationalInertializer;
	TypedTarget->PositionalInertializer = PositionalInertializer;
#if !UE_BUILD_SHIPPING
	TypedTarget->DebugPathOffsets = DebugPathOffsets;
#endif
}

float UComposableCameraInertializedTransition::GetActualBlendTime(float InDeltaTime,
	const FComposableCameraPose& LastSourceCameraPose,
	const FComposableCameraPose& ThisSourceCameraPose,
	const FComposableCameraPose& CurrentTargetPose)
{
	return ComputeInertializedAutoBlendTime(
		bAutoTransitionTime,
		MaxAcceleration,
		TransitionTime,
		InDeltaTime,
		LastSourceCameraPose,
		ThisSourceCameraPose,
		CurrentTargetPose);
}

#if !UE_BUILD_SHIPPING
void UComposableCameraInertializedTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowInertializedTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionInertialized();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	if (DebugPathOffsets.Num() < 2)
	{
		return;
	}

	const FVector TgtPos = LastDebugTarget.Position;
	FVector PrevPoint = DebugPathOffsets[0] + TgtPos;
	for (int32 i = 1; i < DebugPathOffsets.Num(); ++i)
	{
		const FVector NextPoint = DebugPathOffsets[i] + TgtPos;
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif
