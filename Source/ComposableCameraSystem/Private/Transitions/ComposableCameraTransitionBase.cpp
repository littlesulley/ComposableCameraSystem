// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraTransitionBase.h"

#include "ComposableCameraSystemModule.h"   // STATGROUP_CCS
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "SceneManagement.h"   // SDPG_Foreground
#endif

namespace
{
	bool HasBlueprintTransitionFunction(const UClass* TransitionClass, FName FunctionName)
	{
		if (!TransitionClass || TransitionClass->HasAnyClassFlags(CLASS_Native))
		{
			return false;
		}
		const UFunction* Func = TransitionClass->FindFunctionByName(FunctionName);
		return Func && Func->GetOwnerClass() && !Func->GetOwnerClass()->HasAnyClassFlags(CLASS_Native);
	}
}

DECLARE_CYCLE_STAT(TEXT("Transition Evaluate"), STAT_CCS_Transition_Evaluate, STATGROUP_CCS);

void UComposableCameraTransitionBase::PostInitProperties()
{
	Super::PostInitProperties();
	CacheBlueprintDispatchFlags();
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		TransitionClassTraceName = GetClass()->GetName();
	}
}

void UComposableCameraTransitionBase::BeginDestroy()
{
	StandaloneEvaluator.Reset();
	Super::BeginDestroy();
}

void UComposableCameraTransitionBase::OnTransitionRetired()
{
	if (StandaloneEvaluator)
	{
		StandaloneEvaluator->Retire();
		StandaloneEvaluator.Reset();
	}
}

void UComposableCameraTransitionBase::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraTransitionBase* This = CastChecked<UComposableCameraTransitionBase>(InThis);
	if (This->StandaloneEvaluator)
	{
		This->StandaloneEvaluator->AddReferencedObjects(Collector);
	}
	Super::AddReferencedObjects(InThis, Collector);
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraTransitionBase::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FLegacyUObjectTransitionEvaluator>(
		this,
		ContextOwner,
		OwningPCM,
		bCloneLegacyUObject);
}

void UComposableCameraTransitionBase::CacheBlueprintDispatchFlags()
{
	const UClass* TransitionClass = GetClass();
	if (!TransitionClass || TransitionClass->HasAnyClassFlags(CLASS_Native))
	{
		bHasBlueprintBeginPlayOverride = false;
		bHasBlueprintEvaluateOverride = false;
		bHasBlueprintFinishedOverride = false;
		return;
	}
	static const FName NAME_OnBeginPlay(TEXT("OnBeginPlay"));
	static const FName NAME_OnEvaluate(TEXT("OnEvaluate"));
	static const FName NAME_OnFinished(TEXT("OnFinished"));
	bHasBlueprintBeginPlayOverride = HasBlueprintTransitionFunction(TransitionClass, NAME_OnBeginPlay);
	bHasBlueprintEvaluateOverride = HasBlueprintTransitionFunction(TransitionClass, NAME_OnEvaluate);
	bHasBlueprintFinishedOverride = HasBlueprintTransitionFunction(TransitionClass, NAME_OnFinished);
}

FComposableCameraPose UComposableCameraTransitionBase::Evaluate(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	if (HasNativeTransitionEvaluator())
	{
		if (!StandaloneEvaluator)
		{
			AComposableCameraPlayerCameraManager* EffectivePCM = CachedPlayerCameraManager.IsValid()
				? CachedPlayerCameraManager.Get()
				: GetTypedOuter<AComposableCameraPlayerCameraManager>();
			StandaloneEvaluator = BuildTransitionEvaluator(this, EffectivePCM, /*bCloneLegacyUObject=*/false);
			if (StandaloneEvaluator)
			{
				StandaloneEvaluator->CopyBaseStateFromTransitionObject(*this);
			}
		}

		if (StandaloneEvaluator)
		{
			const bool bWasFinished = bFinished;
			FComposableCameraPose OutResult;
			StandaloneEvaluator->EvaluateInto(DeltaTime, CurrentSourcePose, CurrentTargetPose, OutResult);

			TransitionTime = StandaloneEvaluator->GetTransitionTime();
			RemainingTime = StandaloneEvaluator->GetRemainingTime();
			Percentage = StandaloneEvaluator->GetPercentage();
			bFirstFrame = StandaloneEvaluator->IsFirstFrame();
#if !UE_BUILD_SHIPPING
			LastDebugSource = StandaloneEvaluator->LastDebugSource;
			LastDebugTarget = StandaloneEvaluator->LastDebugTarget;
			LastDebugBlended = StandaloneEvaluator->LastDebugBlended;
#endif
			if (!bWasFinished && StandaloneEvaluator->IsFinished())
			{
				TransitionFinished();
			}
			else
			{
				bFinished = StandaloneEvaluator->IsFinished();
			}
			return OutResult;
		}
	}

	SCOPE_CYCLE_COUNTER(STAT_CCS_Transition_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Transition_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(*TransitionClassTraceName);

	if (bFirstFrame)
	{
		InitializeLockedRotationPathState(CurrentSourcePose, CurrentTargetPose);
		if (bHasBlueprintBeginPlayOverride)
		{
			OnBeginPlay(DeltaTime, CurrentSourcePose, CurrentTargetPose);
		}
		else
		{
			OnBeginPlay_Implementation(DeltaTime, CurrentSourcePose, CurrentTargetPose);
		}
	}
	else
	{
		UpdateLockedRotationPathState(CurrentSourcePose, CurrentTargetPose);
	}

	// If no time remains, directly return the target pose.
	RemainingTime -= DeltaTime;
	if (RemainingTime <= 0.0f)
	{
		TransitionFinished();
		return CurrentTargetPose;
	}

	// Else, do evaluation.
	FComposableCameraPose OutResult = bHasBlueprintEvaluateOverride
		? OnEvaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose)
		: OnEvaluate_Implementation(DeltaTime, CurrentSourcePose, CurrentTargetPose);
	bFirstFrame = false;

	return OutResult;
}

void UComposableCameraTransitionBase::TransitionEnabled(const FComposableCameraTransitionInitParams& InInitParams)
{
	InitParams = InInitParams;
	bFinished = false;
	CacheBlueprintDispatchFlags();
	CachedPlayerCameraManager = GetTypedOuter<AComposableCameraPlayerCameraManager>();
	StandaloneEvaluator.Reset();
}

void UComposableCameraTransitionBase::TransitionFinished()
{
	bFinished = true;

	if (OnTransitionFinishesDelegate.IsBound())
	{
		OnTransitionFinishesDelegate.Broadcast();
		OnTransitionFinishesDelegate.Clear();
	}

	if (bHasBlueprintFinishedOverride)
	{
		OnFinished();
	}
}

void UComposableCameraTransitionBase::SetTransitionTime(float NewTransitionTime)
{
	TransitionTime = NewTransitionTime;
	if (bFirstFrame)
	{
		RemainingTime = NewTransitionTime;
	}
	if (StandaloneEvaluator)
	{
		StandaloneEvaluator->SetTransitionTime(NewTransitionTime);
	}
}

void UComposableCameraTransitionBase::ResetTransitionState()
{
	RemainingTime = TransitionTime;
	Percentage = 0.f;
	bFinished = false;
	bFirstFrame = true;
	bHasLockedRotationPathState = false;
	OnTransitionFinishesDelegate.Clear();
	StandaloneEvaluator.Reset();
	InitialSourceRotation = FRotator::ZeroRotator;
	InitialTargetRotation = FRotator::ZeroRotator;
	InitialRotationDelta = FRotator::ZeroRotator;
	PreviousSourceRotation = FRotator::ZeroRotator;
	PreviousTargetRotation = FRotator::ZeroRotator;
	AccumulatedSourceRotationOffset = FRotator::ZeroRotator;
	AccumulatedTargetRotationOffset = FRotator::ZeroRotator;
}

UComposableCameraTransitionBase* UComposableCameraTransitionBase::CloneTransitionInstance(UObject* NewOuter) const
{
	UObject* EffectiveOuter = NewOuter ? NewOuter : GetOuter();
	UComposableCameraTransitionBase* Cloned = DuplicateObject<UComposableCameraTransitionBase>(this, EffectiveOuter);
	if (Cloned)
	{
		CopyRuntimeStateTo(Cloned);
	}
	return Cloned;
}

void UComposableCameraTransitionBase::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	if (!Target)
	{
		return;
	}
	Target->InitialSourceRotation = InitialSourceRotation;
	Target->InitialTargetRotation = InitialTargetRotation;
	Target->InitialRotationDelta = InitialRotationDelta;
	Target->PreviousSourceRotation = PreviousSourceRotation;
	Target->PreviousTargetRotation = PreviousTargetRotation;
	Target->AccumulatedSourceRotationOffset = AccumulatedSourceRotationOffset;
	Target->AccumulatedTargetRotationOffset = AccumulatedTargetRotationOffset;
	Target->bHasLockedRotationPathState = bHasLockedRotationPathState;
	Target->CachedPlayerCameraManager = CachedPlayerCameraManager;
	Target->TransitionClassTraceName = TransitionClassTraceName;
	Target->CacheBlueprintDispatchFlags();
	if (StandaloneEvaluator)
	{
		Target->StandaloneEvaluator = StandaloneEvaluator->CloneEvaluator();
	}
#if !UE_BUILD_SHIPPING
	Target->LastDebugSource = LastDebugSource;
	Target->LastDebugTarget = LastDebugTarget;
	Target->LastDebugBlended = LastDebugBlended;
#endif
}

FComposableCameraPose UComposableCameraTransitionBase::BlendPosesByLockedRotationPath(
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose,
	float TargetWeight) const
{
	FComposableCameraPose ResultPose = CurrentSourcePose;
	ResultPose.BlendBy(CurrentTargetPose, TargetWeight);
	ResultPose.Rotation = BlendRotationByLockedPath(TargetWeight);
	return ResultPose;
}

FRotator UComposableCameraTransitionBase::BlendRotationByLockedPath(float TargetWeight) const
{
	const float ClampedWeight = FMath::Clamp(TargetWeight, 0.f, 1.f);
	const FRotator BaseRotation =
		(InitialSourceRotation + InitialRotationDelta * ClampedWeight).GetNormalized();
	return ApplyLiveRotationOffsetsToBaseRotation(BaseRotation, ClampedWeight);
}

FRotator UComposableCameraTransitionBase::ApplyLiveRotationOffsetsToBaseRotation(
	const FRotator& BaseRotation,
	float TargetWeight) const
{
	const float ClampedWeight = FMath::Clamp(TargetWeight, 0.f, 1.f);
	const FRotator SourceOffset = AccumulatedSourceRotationOffset * (1.f - ClampedWeight);
	const FRotator TargetOffset = AccumulatedTargetRotationOffset * ClampedWeight;
	return (BaseRotation + SourceOffset + TargetOffset).GetNormalized();
}

void UComposableCameraTransitionBase::InitializeLockedRotationPathState(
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

void UComposableCameraTransitionBase::UpdateLockedRotationPathState(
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
void UComposableCameraTransitionBase::DrawStandardTransitionDebug(
	FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera, const FColor& AccentColor) const
{
	// Color legend (fixed across every transition type):
	//   Source->green . Where the blend is coming FROM this frame
	//   Target->blue  . Where the blend is going TO this frame
	//   Progress->accent. The actual blended camera position this frame
	//                      (the per-transition AccentColor also identifies
	//                       which transition type is contributing when
	//                       multiple are active simultaneously)
	//
	// This helper is deliberately silent about the PATH between source
	// and target. Path shape depends on the transition type (straight for
	// Linear/Smooth/Ease/Cubic, arc for Cylindrical, polynomial for
	// Inertialized, authored curve for Spline, rail for PathGuided). Each
	// concrete override draws its own path polyline in the same AccentColor
	// on top of this helper's markers. See Section 3.20.4 in TechDoc.
	const FColor SourceColor = FComposableCameraViewportDebugColors::SourcePose();
	const FColor TargetColor = FComposableCameraViewportDebugColors::TargetPose();

	const FVector SrcPos   = LastDebugSource.Position;
	const FVector TgtPos   = LastDebugTarget.Position;
	const FVector BlendPos = LastDebugBlended.Position;

	// Sphere markers. Solid translucent via the draw sink so the
	// gizmo reads as a filled VOLUME rather than a busy wireframe. The
	// source/target endpoint spheres stay subtle (alpha 100 = ~39 %)
	// while the accent progress sphere is bumped up a touch (alpha 130)
	// so the camera's live position POPs relative to the fixed endpoints.
	// DepthPriority=SDPG_Foreground so the ball draws above scene
	// geometry even when sitting inside a mesh (e.g. camera embedded
	// in a character), same rule as the retired wireframe path.
	Draw.DrawSphere(SrcPos, /*Radius=*/7.5f, SourceColor, /*Alpha=*/100, /*DepthPriority=*/SDPG_Foreground, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Source"));
	Draw.DrawSphere(TgtPos, 7.5f, TargetColor, 100, SDPG_Foreground, true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Target"));
	Draw.DrawSphere(BlendPos, 10.f, AccentColor, /*Alpha=*/130, SDPG_Foreground, true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Transition Blend"));

	// Frustums only outside possess. The blended frustum is already painted
	// by the camera-level pass (AComposableCameraCameraBase::DrawCameraDebug
	// with bDrawFrustum=true) so we skip it here to avoid stacking on the
	// same pose. In possessed play the frustums would occlude the near
	// plane even at half scale, so they're gated out.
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
#endif // !UE_BUILD_SHIPPING
