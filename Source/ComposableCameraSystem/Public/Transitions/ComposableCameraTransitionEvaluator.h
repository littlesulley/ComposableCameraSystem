// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Transitions/ComposableCameraTransitionBase.h"

class AComposableCameraPlayerCameraManager;
class FComposableCameraDebugDrawSink;
class FReferenceCollector;
class UObject;
class UWorld;

/**
 * Non-UObject runtime evaluator for camera pose transitions.
 *
 * Separates immutable authored transition assets (`const UComposableCameraTransitionBase`)
 * from per-blend mutable state (`RemainingTime`, `Percentage`, locked rotation path,
 * polynomials, spline curves, feeler offsets), eliminating all `DuplicateObject` and
 * `NewObject` UObject allocations on camera switches, context pushes/pops, `SetViewTarget`,
 * and Copy-On-Write `EvaluationTree` snapshots.
 *
 * Blueprint or custom external C++ `UComposableCameraTransitionBase` subclasses that do
 * not override `BuildTransitionEvaluator` automatically route through
 * `FLegacyUObjectTransitionEvaluator`.
 */
class COMPOSABLECAMERASYSTEM_API FComposableCameraTransitionEvaluator
{
public:
	struct FDeleter
	{
		void operator()(FComposableCameraTransitionEvaluator* Evaluator) const
		{
			if (Evaluator)
			{
				if (!IsGarbageCollecting())
				{
					Evaluator->Retire();
				}
				delete Evaluator;
			}
		}
	};

	template <typename EvaluatorType, typename... ArgTypes>
	static TSharedPtr<EvaluatorType> MakeEvaluator(ArgTypes&&... Args)
	{
		return MakeShareable(new EvaluatorType(Forward<ArgTypes>(Args)...), FDeleter{});
	}

	explicit FComposableCameraTransitionEvaluator(
		const UComposableCameraTransitionBase* InTemplateTransition = nullptr,
		UObject* InContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* InOwningPCM = nullptr,
		const UClass* ExplicitTransitionClass = nullptr);

	virtual ~FComposableCameraTransitionEvaluator() = default;

	FComposableCameraTransitionEvaluator(const FComposableCameraTransitionEvaluator& Other)
		:
#if !UE_BUILD_SHIPPING
		LastDebugSource(Other.LastDebugSource)
		, LastDebugTarget(Other.LastDebugTarget)
		, LastDebugBlended(Other.LastDebugBlended)
		,
#endif
		TemplateTransition(Other.TemplateTransition)
		, ContextOwner(Other.ContextOwner)
		, OwningPCM(Other.OwningPCM)
		, TransitionClassFName(Other.TransitionClassFName)
		, TransitionClassTraceName(Other.TransitionClassTraceName)
		, TransitionTime(Other.TransitionTime)
		, RemainingTime(Other.RemainingTime)
		, Percentage(Other.Percentage)
		, bFinished(Other.bFinished)
		, bFirstFrame(Other.bFirstFrame)
		, bRetired(false)
		, InitParams(Other.InitParams)
		, InitialSourceRotation(Other.InitialSourceRotation)
		, InitialTargetRotation(Other.InitialTargetRotation)
		, InitialRotationDelta(Other.InitialRotationDelta)
		, PreviousSourceRotation(Other.PreviousSourceRotation)
		, PreviousTargetRotation(Other.PreviousTargetRotation)
		, AccumulatedSourceRotationOffset(Other.AccumulatedSourceRotationOffset)
		, AccumulatedTargetRotationOffset(Other.AccumulatedTargetRotationOffset)
		, bHasLockedRotationPathState(Other.bHasLockedRotationPathState)
	{
		// COW clones never inherit multicast completion delegates or retirement flags.
	}

	FComposableCameraTransitionEvaluator& operator=(const FComposableCameraTransitionEvaluator& Other)
	{
		if (this != &Other)
		{
			OnTransitionFinishesDelegate.Clear();
#if !UE_BUILD_SHIPPING
			LastDebugSource = Other.LastDebugSource;
			LastDebugTarget = Other.LastDebugTarget;
			LastDebugBlended = Other.LastDebugBlended;
#endif
			TemplateTransition = Other.TemplateTransition;
			ContextOwner = Other.ContextOwner;
			OwningPCM = Other.OwningPCM;
			TransitionClassFName = Other.TransitionClassFName;
			TransitionClassTraceName = Other.TransitionClassTraceName;
			TransitionTime = Other.TransitionTime;
			RemainingTime = Other.RemainingTime;
			Percentage = Other.Percentage;
			bFinished = Other.bFinished;
			bFirstFrame = Other.bFirstFrame;
			bRetired = false;
			InitParams = Other.InitParams;
			InitialSourceRotation = Other.InitialSourceRotation;
			InitialTargetRotation = Other.InitialTargetRotation;
			InitialRotationDelta = Other.InitialRotationDelta;
			PreviousSourceRotation = Other.PreviousSourceRotation;
			PreviousTargetRotation = Other.PreviousTargetRotation;
			AccumulatedSourceRotationOffset = Other.AccumulatedSourceRotationOffset;
			AccumulatedTargetRotationOffset = Other.AccumulatedTargetRotationOffset;
			bHasLockedRotationPathState = Other.bHasLockedRotationPathState;
		}
		return *this;
	}

	FComposableCameraTransitionEvaluator(FComposableCameraTransitionEvaluator&&) = default;
	FComposableCameraTransitionEvaluator& operator=(FComposableCameraTransitionEvaluator&&) = default;

	/** Initialize transition with source poses and optional evaluation context. */
	virtual void TransitionEnabled(
		const FComposableCameraTransitionInitParams& InInitParams,
		UObject* InContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* InOwningPCM = nullptr);

	/** Evaluate one frame into OutPose without intermediate pose return-by-value copies. */
	virtual void EvaluateInto(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		FComposableCameraPose& OutPose);

	/** Convenience value-returning wrapper matching UComposableCameraTransitionBase::Evaluate. */
	FComposableCameraPose Evaluate(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose)
	{
		FComposableCameraPose OutPose;
		EvaluateInto(DeltaTime, CurrentSourcePose, CurrentTargetPose, OutPose);
		return OutPose;
	}

	virtual void TransitionFinished();
	virtual void SetTransitionTime(float NewTransitionTime);
	virtual void ResetTransitionState();

	/** Deterministic retirement outside GC when the owning EvaluationTree releases this blend. */
	void Retire()
	{
		if (!bRetired)
		{
			bRetired = true;
			OnTransitionRetired();
		}
	}

	/** Pure C++ deep clone for Copy-On-Write EvaluationTree subtree splits (zero UObject allocation for built-in transitions). */
	virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const = 0;

	/** Report any UObject references (authored template, curves, explicit actors, rails, or legacy UObject fallback) to GC. */
	virtual void AddReferencedObjects(FReferenceCollector& Collector);

	/** Pure-math curve sample in [0, 1] for debug sparklines, trace channels, and Sequencer shot overlap easing. */
	virtual float GetBlendWeightAt(float NormalizedTime) const
	{
		return FMath::Clamp(NormalizedTime, 0.f, 1.f);
	}

	virtual bool IsFinished() const { return bFinished; }
	virtual float GetRemainingTime() const { return RemainingTime; }
	virtual float GetTransitionTime() const { return TransitionTime; }
	virtual float GetPercentage() const { return Percentage; }
	bool IsFirstFrame() const { return bFirstFrame; }

	const UComposableCameraTransitionBase* GetTemplateTransition() const { return TemplateTransition.Get(); }
	virtual UComposableCameraTransitionBase* GetLegacyUObjectTransition() const { return nullptr; }

	FName GetTransitionClassFName() const { return TransitionClassFName; }
	const FString& GetTransitionClassName() const { return TransitionClassTraceName; }

	UObject* GetContextOwner() const { return ContextOwner.Get(); }
	AComposableCameraPlayerCameraManager* GetOwningPlayerCameraManager() const { return OwningPCM.Get(); }
	const UObject* GetWorldContextObject() const;
	UWorld* GetWorld() const;

	void CopyBaseStateFromTransitionObject(const UComposableCameraTransitionBase& SourceObject);

	FOnTransitionFinishes OnTransitionFinishesDelegate;

#if !UE_BUILD_SHIPPING
	UComposableCameraTransitionBase::FTransitionDebugSnapshot LastDebugSource;
	UComposableCameraTransitionBase::FTransitionDebugSnapshot LastDebugTarget;
	UComposableCameraTransitionBase::FTransitionDebugSnapshot LastDebugBlended;

	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const {}
	void DrawStandardTransitionDebug(
		FComposableCameraDebugDrawSink& Draw,
		bool bViewerIsOutsideCamera,
		const FColor& AccentColor) const;
#endif

protected:
	virtual void OnBeginPlay(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose) {}

	virtual void OnEvaluate(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		FComposableCameraPose& OutPose)
	{
		OutPose = CurrentTargetPose;
	}

	virtual void OnTransitionFinished() {}
	virtual void OnTransitionRetired() {}

	void BlendPosesByLockedRotationPathInto(
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		float TargetWeight,
		FComposableCameraPose& OutPose) const;

	FComposableCameraPose BlendPosesByLockedRotationPath(
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		float TargetWeight) const;

	FRotator BlendRotationByLockedPath(float TargetWeight) const;

	FRotator ApplyLiveRotationOffsetsToBaseRotation(
		const FRotator& BaseRotation,
		float TargetWeight) const;

	const FRotator& GetInitialTargetRotation() const { return InitialTargetRotation; }

	void InitializeLockedRotationPathState(
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose);

	void UpdateLockedRotationPathState(
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose);

protected:
	TObjectPtr<const UComposableCameraTransitionBase> TemplateTransition { nullptr };
	TWeakObjectPtr<UObject> ContextOwner;
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> OwningPCM;

	FName TransitionClassFName { NAME_None };
	FString TransitionClassTraceName;

	float TransitionTime { 0.5f };
	float RemainingTime { 0.5f };
	float Percentage { 0.f };
	bool bFinished { false };
	bool bFirstFrame { true };
	bool bRetired { false };

	FComposableCameraTransitionInitParams InitParams;

	FRotator InitialSourceRotation { FRotator::ZeroRotator };
	FRotator InitialTargetRotation { FRotator::ZeroRotator };
	FRotator InitialRotationDelta { FRotator::ZeroRotator };
	FRotator PreviousSourceRotation { FRotator::ZeroRotator };
	FRotator PreviousTargetRotation { FRotator::ZeroRotator };
	FRotator AccumulatedSourceRotationOffset { FRotator::ZeroRotator };
	FRotator AccumulatedTargetRotationOffset { FRotator::ZeroRotator };
	bool bHasLockedRotationPathState { false };
};

/**
 * Compatibility bridge evaluator for Blueprint transitions and custom external C++
 * `UComposableCameraTransitionBase` subclasses that do not implement a native evaluator.
 */
class COMPOSABLECAMERASYSTEM_API FLegacyUObjectTransitionEvaluator final
	: public FComposableCameraTransitionEvaluator
{
public:
	FLegacyUObjectTransitionEvaluator(
		const UComposableCameraTransitionBase* InSourceTransition,
		UObject* InContextOwner,
		AComposableCameraPlayerCameraManager* InOwningPCM,
		bool bCloneInstance);

	virtual void TransitionEnabled(
		const FComposableCameraTransitionInitParams& InInitParams,
		UObject* InContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* InOwningPCM = nullptr) override;

	virtual void EvaluateInto(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose,
		FComposableCameraPose& OutPose) override;

	virtual void TransitionFinished() override;
	virtual void SetTransitionTime(float NewTransitionTime) override;
	virtual void ResetTransitionState() override;

	virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override;
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual float GetBlendWeightAt(float NormalizedTime) const override;

	virtual bool IsFinished() const override;
	virtual float GetRemainingTime() const override;
	virtual float GetTransitionTime() const override;
	virtual float GetPercentage() const override;
	virtual UComposableCameraTransitionBase* GetLegacyUObjectTransition() const override { return TransitionObject.Get(); }

#if !UE_BUILD_SHIPPING
	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

protected:
	virtual void OnTransitionRetired() override;

private:
	TObjectPtr<UComposableCameraTransitionBase> TransitionObject { nullptr };
};
