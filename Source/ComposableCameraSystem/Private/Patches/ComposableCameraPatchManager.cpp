// Copyright 2026 Sulley. All Rights Reserved.

#include "Patches/ComposableCameraPatchManager.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "Engine/World.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/StrongObjectPtr.h"
#include "Patches/ComposableCameraPatchEnvelope.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Stats/Stats.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

// `stat CCS` numeric counters for the per-frame Patch hot path. Sit alongside
// the existing PCM / Director / EvaluationTree counters in STATGROUP_CCS so a
// single `stat CCS` command surfaces patch overhead next to its peers.
DECLARE_CYCLE_STAT(TEXT("PatchManager Apply"),  STAT_CCS_PatchManager_Apply,  STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("Patch TickEvaluator"), STAT_CCS_Patch_TickEvaluator, STATGROUP_CCS);

namespace
{
	/**
	 * Advance the envelope state machine by DeltaTime.
	 *
	 *   Entering : alpha = ease(t),         t = ElapsedInPhase / EnterDuration; transition -> Active when t <=1.
	 *   Active   : alpha = 1; ElapsedTimeActive accumulates for Duration expiration.
	 *   Exiting  : alpha = ExitStartAlpha * (1 - ease(t)), t = ElapsedInPhase / ExitDuration; transition ->Expired when t <=1.
	 *   Expired  : no-op; Apply's end-of-pass sweep removes the entry.
	 *
	 * EnterDuration / ExitDuration <=0 short-circuit to the destination phase
	 * on the same call (no wasted frame at =0).
	 */
	void AdvancePatchEnvelope(UComposableCameraPatchInstance* Instance, float DeltaTime)
	{
		const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
		Instance->ElapsedInPhase += SafeDeltaTime;

		switch (Instance->Phase)
		{
			case EComposableCameraPatchPhase::Entering:
			{
				if (!FMath::IsFinite(Instance->EnterDuration) || Instance->EnterDuration <= 0.f)
				{
					Instance->Phase = EComposableCameraPatchPhase::Active;
					Instance->ElapsedInPhase = 0.f;
					Instance->CurrentAlpha = 1.f;
				}
				else
				{
					const float t = Instance->ElapsedInPhase / Instance->EnterDuration;
					Instance->CurrentAlpha = UE::ComposableCameras::PatchEnvelope::ApplyEase(Instance->EaseType, t);
					if (t >= 1.f)
					{
						Instance->Phase = EComposableCameraPatchPhase::Active;
						Instance->ElapsedInPhase = 0.f;
						Instance->CurrentAlpha = 1.f;
					}
				}
				break;
			}
			case EComposableCameraPatchPhase::Active:
			{
				Instance->ElapsedTimeActive += SafeDeltaTime;
				Instance->CurrentAlpha = 1.f;
				break;
			}
			case EComposableCameraPatchPhase::Exiting:
			{
				if (!FMath::IsFinite(Instance->ExitDuration) || Instance->ExitDuration <= 0.f)
				{
					Instance->Phase = EComposableCameraPatchPhase::Expired;
					Instance->CurrentAlpha = 0.f;
				}
				else
				{
					const float t = Instance->ElapsedInPhase / Instance->ExitDuration;
					Instance->CurrentAlpha =
						Instance->ExitStartAlpha * (1.f - UE::ComposableCameras::PatchEnvelope::ApplyEase(Instance->EaseType, t));
					if (t >= 1.f)
					{
						Instance->Phase = EComposableCameraPatchPhase::Expired;
						Instance->CurrentAlpha = 0.f;
					}
				}
				break;
			}
			case EComposableCameraPatchPhase::Expired:
				// Sweep handles removal; no work here.
				break;
		}
	}

	/**
	 * Shared "flip to Exiting" transition used by both manual ExpirePatch and
	 * automatic schedule expiration. Snapshots CurrentAlpha as the exit ramp's
	 * amplitude (so Entering-mid-fade ->Exiting doesn't pop) and short-circuits
	 * to Expired when there's nothing to fade from (alpha <=0 or ExitDuration <=0).
	 */
	void TransitionPatchToExiting(UComposableCameraPatchInstance* Instance)
	{
		Instance->ExitStartAlpha = Instance->CurrentAlpha;
		if (Instance->CurrentAlpha <= 0.f || !FMath::IsFinite(Instance->ExitDuration) || Instance->ExitDuration <= 0.f)
		{
			Instance->Phase = EComposableCameraPatchPhase::Expired;
			Instance->CurrentAlpha = 0.f;
		}
		else
		{
			Instance->Phase = EComposableCameraPatchPhase::Exiting;
			Instance->ElapsedInPhase = 0.f;
		}
	}

	void ExpirePatchInstance(UComposableCameraPatchInstance* Instance, float ExitDurationOverride)
	{
		if (!Instance || Instance->Phase == EComposableCameraPatchPhase::Exiting
			|| Instance->Phase == EComposableCameraPatchPhase::Expired)
		{
			return;
		}
		if (FMath::IsFinite(ExitDurationOverride) && ExitDurationOverride >= 0.f)
		{
			Instance->ExitDuration = ExitDurationOverride;
		}
		TransitionPatchToExiting(Instance);
	}

	// The caller detaches the instance from ActivePatches before invoking this.
	// Publish terminal state and release node world effects/helper state deterministically.
	void DestroyPatchEvaluator(UComposableCameraPatchInstance* Instance)
	{
		if (!Instance)
		{
			return;
		}
		TSharedPtr<FComposableCameraEvaluator> Evaluator = MoveTemp(Instance->Evaluator);
		Instance->Phase = EComposableCameraPatchPhase::Expired;
		Instance->CurrentAlpha = 0.f;
		if (Evaluator.IsValid())
		{
			Evaluator->StopEvaluation();
			Evaluator->TeardownNodes();
		}
	}

	float SanitizePatchScale(float InScale)
	{
		return FMath::IsFinite(InScale) ? FMath::Max(0.f, InScale) : 1.f;
	}

	/** Non-finite / negative envelope durations would never satisfy `t >= 1` and hang the patch. */
	float SanitizePatchEnvelopeDuration(float InDuration)
	{
		return FMath::IsFinite(InDuration) ? FMath::Max(0.f, InDuration) : 0.f;
	}

	void ConfigureEvaluatorExternalContext(
		FComposableCameraEvaluator& Evaluator,
		float EffectiveScale,
		const FComposableCameraPatchActivateParams& Params)
	{
		// Values in [0..1] scale BlendBy linearly (covering non-noise PostProcess/FOV patches too)
		// without double-attenuating Noise/Kick nodes; values > 1.0 keep BlendBy in [0..1] while
		// amplifying procedural Noise/Kick nodes via ExternalAmplitudeScale.
		Evaluator.ExternalAmplitudeScale = FMath::Max(1.f, EffectiveScale);
		Evaluator.bHasExternalPlaySpaceOverride = Params.bOverridePlaySpace;
		Evaluator.ExternalPlaySpaceRotation = Params.UserPlaySpaceRotation;
	}

	void ResumeEnteringFromPartialAlpha(UComposableCameraPatchInstance* Instance, float NewEnterDuration)
	{
		Instance->EnterDuration = NewEnterDuration;
		const float PreservedAlpha = FMath::Clamp(Instance->CurrentAlpha, 0.f, 1.f);
		if (NewEnterDuration <= 0.f || PreservedAlpha >= 1.f - UE_KINDA_SMALL_NUMBER)
		{
			Instance->Phase = EComposableCameraPatchPhase::Active;
			Instance->ElapsedInPhase = 0.f;
			Instance->CurrentAlpha = 1.f;
		}
		else
		{
			Instance->Phase = EComposableCameraPatchPhase::Entering;
			// Approximate elapsed time matching PreservedAlpha so reversing mid-exit does not pop to 0.
			Instance->ElapsedInPhase = PreservedAlpha * NewEnterDuration;
		}
	}

	/**
	 * Check the Active-phase schedule for a Patch and flip to Exiting if any
	 * enabled channel fires. No-op if the Patch is not in Active phase.
	 *
	 * Channels checked, in first-to-fire order:
	 *   - Duration: ElapsedTimeActive <=Duration.
	 *   - Condition: Asset's CanRemain(DeltaTime, UpstreamPose) returns false.
	 *   - bExpireOnCameraChange: Director's RunningCamera differs from the
	 *     camera seen at AddPatch time.
	 *
	 * UpstreamPose is the pose the Patch would act on this frame (output of
	 * tree + all lower-layer Patches); Condition callbacks can inspect it to
	 * decide in/out. CurrentRunningCamera is the Director's RunningCamera
	 * resolved once per Apply and passed in to avoid per-patch outer walks.
	 */
	void CheckPatchScheduleExpiration(
		UComposableCameraPatchInstance* Instance,
		float DeltaTime,
		const FComposableCameraPose& UpstreamPose,
		UComposableCameraInstance* CurrentRunningCamera)
	{
		if (Instance->Phase != EComposableCameraPatchPhase::Active)
		{
			return;
		}

		const uint8 ExType = Instance->ExpirationType;
		bool bShouldExit = false;

		if ((ExType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration)) != 0
			&& Instance->ElapsedTimeActive >= Instance->Duration)
		{
			bShouldExit = true;
		}

		if (!bShouldExit
			&& (ExType & static_cast<uint8>(EComposableCameraPatchExpirationType::Condition)) != 0)
		{
			if (IsValid(Instance->ConditionInstance))
			{
				if (!Instance->ConditionInstance->CanRemain(DeltaTime, UpstreamPose))
				{
					bShouldExit = true;
				}
			}
			else if (UComposableCameraPatchTypeAsset* Asset = Instance->SourcePatchAsset.Get())
			{
				if (!Asset->CanRemain(DeltaTime, UpstreamPose))
				{
					bShouldExit = true;
				}
			}
		}

		if (!bShouldExit && Instance->bExpireOnCameraChange)
		{
			if (Instance->RunningCameraAtAdd.Get() != CurrentRunningCamera)
			{
				bShouldExit = true;
			}
		}

		// CanRemain may already expire or destroy this instance through its manager.
		if (bShouldExit && Instance->Phase == EComposableCameraPatchPhase::Active)
		{
			TransitionPatchToExiting(Instance);
		}
	}
}

UComposableCameraPatchManager::UComposableCameraPatchManager()
{
	// Cold-path reservation. Per PatchSystemProposal Section 14: typical scene has
	// 0- active patches; reserving 8 keeps AddPatch alloc-free for the
	// overwhelming majority of usages.
	ActivePatches.Reserve(8);
	ApplyingPatches.Reserve(8);
}

UComposableCameraPatchHandle* UComposableCameraPatchManager::AddPatch(
	UComposableCameraPatchTypeAsset* PatchAsset,
	const FComposableCameraPatchActivateParams& Params,
	const FComposableCameraParameterBlock& ParameterBlock)
{
	if (bDestroyingAllPatches)
	{
		return nullptr;
	}
	if (!PatchAsset)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PatchManager::AddPatch rejected: PatchAsset is null."));
		return nullptr;
	}

	// Sentinel resolution. Each overridable field is gated by its own paired
	// bOverride* bool (FPostProcessSettings::bOverride_* idiom). Unchecked
	// means asset default; checked means caller value wins, even when the
	// value is 0.
	// See FComposableCameraPatchActivateParams doc for the full design rationale.
	const uint8 EffectiveExpirationType = Params.bOverrideExpirationType
		? Params.ExpirationType
		: PatchAsset->DefaultExpirationType;

	const float EffectiveDuration = Params.bOverrideDuration
		? Params.Duration
		: PatchAsset->DefaultDuration;

	if ((EffectiveExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration)) != 0
		&& (!FMath::IsFinite(EffectiveDuration) || EffectiveDuration <= 0.f))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PatchManager::AddPatch rejected: Duration channel enabled but resolved Duration is not a finite positive value ('%s')."),
			*PatchAsset->GetName());
		return nullptr;
	}

	const float EffectiveEnter = SanitizePatchEnvelopeDuration(Params.bOverrideEnterDuration
		? Params.EnterDuration
		: PatchAsset->DefaultEnterDuration);

	const float EffectiveExit = SanitizePatchEnvelopeDuration(Params.bOverrideExitDuration
		? Params.ExitDuration
		: PatchAsset->DefaultExitDuration);

	const int32 EffectiveLayer = Params.bOverrideLayerIndex
		? Params.LayerIndex
		: PatchAsset->DefaultLayerIndex;

	const float EffectiveScale = SanitizePatchScale(Params.Scale);
	const EComposableCameraPatchSingleInstancePolicy EffectivePolicy = Params.bOverrideSingleInstancePolicy
		? Params.SingleInstancePolicy
		: PatchAsset->DefaultSingleInstancePolicy;

	UWorld* World = GetWorld();
	if (!World)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PatchManager::AddPatch rejected: no UWorld reachable from PatchManager (typical for "
			     "test-only Director instances created without an Outer chain)."));
		return nullptr;
	}

	bDestroyedByTeardown = false;

	// Initialize can request the same asset before publication, or reset the
	// instance that is running its own restart. Never expose a partial instance.
	const uint64 BuildSerial = TeardownSerial;
	const bool bSingleInstance = EffectivePolicy != EComposableCameraPatchSingleInstancePolicy::AllowMultiple;
	if (bSingleInstance)
	{
		if (InitializingPatches.Contains(PatchAsset)) return nullptr;
		InitializingPatches.Add(PatchAsset);
	}
	ON_SCOPE_EXIT
	{
		if (bSingleInstance && BuildSerial == TeardownSerial)
		{
			InitializingPatches.Pop(EAllowShrinking::No);
		}
	};

	// Single-instance concurrency policies (skip frame-polled instances so explicit one-shot AddPatch
	// and continuous RequestPatchThisFrame remain independent unless explicitly sharing policy).
	if (bSingleInstance)
	{
		for (UComposableCameraPatchInstance* Existing : ActivePatches)
		{
			if (!Existing || Existing->bFramePolled || Existing->SourcePatchAsset != PatchAsset
				|| Existing->Phase == EComposableCameraPatchPhase::Expired)
			{
				continue;
			}

			if (EffectivePolicy == EComposableCameraPatchSingleInstancePolicy::IgnoreIfActive)
			{
				if (Existing->Phase == EComposableCameraPatchPhase::Entering
					|| Existing->Phase == EComposableCameraPatchPhase::Active)
				{
					UComposableCameraPatchHandle* ExistingHandle = NewObject<UComposableCameraPatchHandle>(this);
					ExistingHandle->BindInstance(Existing, /*bInRequestIgnored=*/true);
					return ExistingHandle;
				}
				continue;
			}

			if (EffectivePolicy == EComposableCameraPatchSingleInstancePolicy::RestartExisting)
			{
				const bool bLayerChanged = (Existing->LayerIndex != EffectiveLayer);
				Existing->LayerIndex = EffectiveLayer;
				Existing->ExpirationType = EffectiveExpirationType;
				Existing->Duration = EffectiveDuration;
				Existing->bExpireOnCameraChange = Params.bExpireOnCameraChange;
				Existing->EnterDuration = EffectiveEnter;
				Existing->ExitDuration = EffectiveExit;
				Existing->EaseType = PatchAsset->DefaultEaseType;
				Existing->Scale = EffectiveScale;
				Existing->WorldPatch.Reset();
				Existing->Phase = EComposableCameraPatchPhase::Entering;
				Existing->ElapsedInPhase = 0.f;
				Existing->ElapsedTimeActive = 0.f;
				Existing->CurrentAlpha = 0.f;
				Existing->ExitStartAlpha = 1.f;
				Existing->ConditionInstance = IsValid(PatchAsset->RemainCondition)
					? DuplicateObject<UComposableCameraPatchConditionBase>(PatchAsset->RemainCondition, Existing)
					: nullptr;
				if (UComposableCameraDirector* OwningDirector = GetTypedOuter<UComposableCameraDirector>())
				{
					Existing->RunningCameraAtAdd = OwningDirector->GetRunningCamera();
				}
				else if (AComposableCameraPlayerCameraManager* OwningPCMForRestart = GetTypedOuter<AComposableCameraPlayerCameraManager>())
				{
					Existing->RunningCameraAtAdd = OwningPCMForRestart->GetRunningCamera();
				}
				if (bLayerChanged)
				{
					ActivePatches.Sort([](const UComposableCameraPatchInstance& A, const UComposableCameraPatchInstance& B)
					{
						return (A.LayerIndex != B.LayerIndex) ? (A.LayerIndex < B.LayerIndex) : (A.PushSequence < B.PushSequence);
					});
				}
				// Initialize callbacks may pop the owning context or expire this patch.
				// Keep the instance and its evaluator alive across both callbacks.
				const TStrongObjectPtr<UComposableCameraPatchInstance> InstancePin(Existing);
				if (const TSharedPtr<FComposableCameraEvaluator> Evaluator = Existing->Evaluator)
				{
					ConfigureEvaluatorExternalContext(*Evaluator, EffectiveScale, Params);
					Evaluator->ResetState(FTransform::Identity, &ParameterBlock);
					if (Existing->Evaluator != Evaluator || Existing->Phase == EComposableCameraPatchPhase::Expired)
					{
						return nullptr;
					}
					Evaluator->BeginPlayEvaluator();
					if (Existing->Evaluator != Evaluator || Existing->Phase == EComposableCameraPatchPhase::Expired)
					{
						return nullptr;
					}
				}
				UComposableCameraPatchHandle* RestartedHandle = NewObject<UComposableCameraPatchHandle>(this);
				RestartedHandle->BindInstance(Existing);
				return RestartedHandle;
			}

			if (EffectivePolicy == EComposableCameraPatchSingleInstancePolicy::RefreshAndMaxScale)
			{
				Existing->ExpirationType = EffectiveExpirationType;
				Existing->Duration = EffectiveDuration;
				Existing->ExitDuration = EffectiveExit;
				Existing->ElapsedTimeActive = 0.f;
				Existing->Scale = FMath::Max(Existing->Scale, EffectiveScale);
				Existing->WorldPatch.Reset();
				if (Existing->Phase == EComposableCameraPatchPhase::Exiting)
				{
					ResumeEnteringFromPartialAlpha(Existing, EffectiveEnter);
				}
				if (Existing->Evaluator.IsValid())
				{
					ConfigureEvaluatorExternalContext(*Existing->Evaluator, Existing->Scale, Params);
					if (Existing->Evaluator->OwnedRuntimeDataBlock)
					{
						PatchAsset->ApplyParameterInputs(*Existing->Evaluator->OwnedRuntimeDataBlock, ParameterBlock);
					}
				}
				UComposableCameraPatchHandle* RefreshedHandle = NewObject<UComposableCameraPatchHandle>(this);
				RefreshedHandle->BindInstance(Existing);
				return RefreshedHandle;
			}
		}
	}

	// Build the runtime instance and pure non-Actor FComposableCameraEvaluator (zero SpawnActor).
	UComposableCameraPatchInstance* Instance = NewObject<UComposableCameraPatchInstance>(this);
	const TStrongObjectPtr<UComposableCameraPatchInstance> InstancePin(Instance);
	if (IsValid(PatchAsset->RemainCondition))
	{
		Instance->ConditionInstance = DuplicateObject<UComposableCameraPatchConditionBase>(
			PatchAsset->RemainCondition, Instance);
	}
	AComposableCameraPlayerCameraManager* OwningPCM = GetTypedOuter<AComposableCameraPlayerCameraManager>();
	TSharedRef<FComposableCameraEvaluator> Evaluator = MakeShared<FComposableCameraEvaluator>();
	// Expose the evaluator's UObject references to the instance's GC walk
	// before user code runs, without adding a half-built patch to ActivePatches.
	Instance->SourcePatchAsset = PatchAsset;
	Instance->Evaluator = Evaluator;
	ConfigureEvaluatorExternalContext(*Evaluator, EffectiveScale, Params);
	Evaluator->BindContext(/*InManager=*/OwningPCM, /*InContextOwner=*/Instance);
	Evaluator->BuildFromTypeAsset(PatchAsset, ParameterBlock);
	if (BuildSerial == TeardownSerial)
	{
		Evaluator->BeginPlayEvaluator();
	}
	if (BuildSerial != TeardownSerial)
	{
		DestroyPatchEvaluator(Instance);
		return nullptr;
	}

	// Release world effects when the owning context stops evaluating this Patch (for example, on suspend).
	if (OwningPCM)
	{
		OwningPCM->RegisterEvaluatorForEvaluation(Evaluator);
	}

	// Cache the asset name once for per-Apply Insights trace scope so the
	// hot path doesn't allocate an FString every frame per active patch.
	Instance->PatchAssetTraceName = PatchAsset->GetName();
	Instance->LayerIndex = EffectiveLayer;
	Instance->PushSequence = NextPushSequence++;
	Instance->ExpirationType = EffectiveExpirationType;
	Instance->Duration = EffectiveDuration;
	Instance->bExpireOnCameraChange = Params.bExpireOnCameraChange;
	Instance->EnterDuration = EffectiveEnter;
	Instance->ExitDuration = EffectiveExit;
	Instance->EaseType = PatchAsset->DefaultEaseType;
	// Patch starts in Entering at alpha = 0. Apply's AdvanceEnvelope ramps
	// alpha 0 ->1 over EnterDuration before the first BlendBy contribution.
	// EnterDuration <= 0 short-circuits to Active at alpha = 1 on the first
	// AdvanceEnvelope call. No wasted invisible frame.
	Instance->Phase = EComposableCameraPatchPhase::Entering;
	Instance->ElapsedInPhase = 0.f;
	Instance->ElapsedTimeActive = 0.f;
	Instance->CurrentAlpha = 0.f;
	Instance->Scale = EffectiveScale;
	Instance->ExitStartAlpha = 1.f;

	// Cache the Director's RunningCamera at AddPatch time so bExpireOnCameraChange
	// can detect subsequent camera changes per-patch. Resolved via the outer chain
	// (PatchManager->Director); a null Director yields a null weak ptr which
	// matches correctly against a subsequent null RunningCamera.
	if (UComposableCameraDirector* OwningDirector = GetTypedOuter<UComposableCameraDirector>())
	{
		Instance->RunningCameraAtAdd = OwningDirector->GetRunningCamera();
	}
	else if (OwningPCM)
	{
		Instance->RunningCameraAtAdd = OwningPCM->GetRunningCamera();
	}

	// Sorted insert by (LayerIndex ascending, PushSequence ascending). Linear scan
	// is appropriate for the expected size (<=~8 entries); the array is reserved
	// up front so this is O(N) without reallocation in the typical case.
	int32 InsertIndex = ActivePatches.Num();
	for (int32 i = 0; i < ActivePatches.Num(); ++i)
	{
		const UComposableCameraPatchInstance* Existing = ActivePatches[i];
		if (Existing && Instance->LayerIndex < Existing->LayerIndex)
		{
			InsertIndex = i;
			break;
		}
	}
	ActivePatches.Insert(Instance, InsertIndex);
	// Cold activation owns capacity growth, including additions made by callbacks
	// during Apply. Apply only retains copied instance pointers across callbacks.
	ApplyingPatches.Reserve(ActivePatches.Num());

	// Hand out the user-facing handle.
	UComposableCameraPatchHandle* Handle = NewObject<UComposableCameraPatchHandle>(this);
	Handle->BindInstance(Instance);

	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("PatchManager::AddPatch '%s' (layer=%d, seq=%d, expirationMask=0x%02x, scale=%.3f)."),
		*PatchAsset->GetName(), Instance->LayerIndex, Instance->PushSequence,
		Instance->ExpirationType, Instance->Scale);

	return Handle;
}

void UComposableCameraPatchManager::RequestPatchThisFrame(
	UComposableCameraPatchTypeAsset* PatchAsset,
	const FComposableCameraPatchActivateParams& Params,
	const FComposableCameraParameterBlock& ParameterBlock)
{
	if (bDestroyingAllPatches || !PatchAsset)
	{
		return;
	}

	const float EffectiveScale = SanitizePatchScale(Params.Scale);
	const float EffectiveEnter = SanitizePatchEnvelopeDuration(Params.bOverrideEnterDuration ? Params.EnterDuration : PatchAsset->DefaultEnterDuration);
	const float EffectiveExit = SanitizePatchEnvelopeDuration(Params.bOverrideExitDuration ? Params.ExitDuration : PatchAsset->DefaultExitDuration);

	// Look for an existing frame-polled instance of this PatchAsset first.
	for (UComposableCameraPatchInstance* Existing : ActivePatches)
	{
		if (!Existing || !Existing->bFramePolled || Existing->SourcePatchAsset != PatchAsset
			|| Existing->Phase == EComposableCameraPatchPhase::Expired)
		{
			continue;
		}

		Existing->bPolledSinceLastApply = true;
		Existing->Scale = EffectiveScale;
		Existing->ExitDuration = EffectiveExit;
		if (Existing->Phase == EComposableCameraPatchPhase::Exiting)
		{
			ResumeEnteringFromPartialAlpha(Existing, EffectiveEnter);
		}
		if (Existing->Evaluator.IsValid())
		{
			ConfigureEvaluatorExternalContext(*Existing->Evaluator, EffectiveScale, Params);
			if (Existing->Evaluator->OwnedRuntimeDataBlock)
			{
				PatchAsset->ApplyParameterInputs(*Existing->Evaluator->OwnedRuntimeDataBlock, ParameterBlock);
			}
		}
		return;
	}

	// No existing frame-polled instance: create one forced onto Manual schedule (lifetime governed by per-frame polling).
	FComposableCameraPatchActivateParams PolledParams = Params;
	PolledParams.bOverrideExpirationType = true;
	PolledParams.ExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	PolledParams.bOverrideSingleInstancePolicy = true;
	PolledParams.SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::AllowMultiple;

	if (UComposableCameraPatchHandle* NewHandle = AddPatch(PatchAsset, PolledParams, ParameterBlock))
	{
		if (UComposableCameraPatchInstance* Instance = NewHandle->GetInstance())
		{
			Instance->bFramePolled = true;
			Instance->bPolledSinceLastApply = true;
		}
	}
}

void UComposableCameraPatchManager::ExpirePatch(
	UComposableCameraPatchHandle* Handle, float ExitDurationOverride)
{
	if (!Handle)
	{
		return;
	}
	UComposableCameraPatchInstance* Instance = Handle->GetInstance();
	if (!IsValid(Instance) || Instance->GetOuter() != this || !ActivePatches.Contains(Instance))
	{
		return;
	}

	// Idempotent: a second ExpirePatch on a Patch that's already exiting (or
	// expired) does nothing, which avoids resetting ElapsedInPhase and prolonging
	// the fade.
	if (Instance->Phase == EComposableCameraPatchPhase::Exiting ||
		Instance->Phase == EComposableCameraPatchPhase::Expired)
	{
		return;
	}

	ExpirePatchInstance(Instance, ExitDurationOverride);

	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("PatchManager::ExpirePatch (phase=%d, alpha=%.3f, exit=%.3fs)."),
		static_cast<int32>(Instance->Phase), Instance->ExitStartAlpha, Instance->ExitDuration);
}

FComposableCameraPose UComposableCameraPatchManager::Apply(
	float DeltaTime,
	const FComposableCameraPose& InputPose,
	bool bDeduplicateWithinFrame)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_PatchManager_Apply);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PatchManager_Apply);

	if (bApplyingPatches || bDestroyingAllPatches || ActivePatches.Num() == 0)
	{
		return InputPose;
	}
	TGuardValue<bool> ApplyingGuard(bApplyingPatches, true);
	ApplyingPatches.Reset();
	ApplyingPatches.Append(ActivePatches);

	// Resolve the owning Director's RunningCamera once per Apply. The schedule
	// check needs it for the bExpireOnCameraChange flag. A null Director (test
	// paths) yields a null camera, which matches correctly against any Patch's
	// RunningCameraAtAdd snapshot (null ->null is "no change").
	UComposableCameraDirector* OwningDirector = GetTypedOuter<UComposableCameraDirector>();
	AComposableCameraPlayerCameraManager* OwningPCM = GetTypedOuter<AComposableCameraPlayerCameraManager>();
	UComposableCameraInstance* CurrentRunningCamera = OwningDirector
		? OwningDirector->GetRunningCamera()
		: (OwningPCM ? OwningPCM->GetRunningCamera() : nullptr);

	// Guard against advancing patch envelopes twice in a single render frame
	// when a source PatchManager is traversed through both a pop-while-push
	// RefLeaf and the resumed Director's own Apply pass.
	// Note: manual unit tests calling Apply multiple times within the same
	// GFrameCounter (when OwningDirector && OwningPCM are not driving a frame
	// evaluation, or when DeltaTime == 0) still run normally; only non-zero
	// duplicate steps on the same frame clamp EnvelopeDeltaTime to 0.
	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
	const uint64 CurrentFrame = GFrameCounter;
	const bool bIsDuplicateSameFramePass = (bDeduplicateWithinFrame && LastEnvelopeStepFrame == CurrentFrame);
	const float EnvelopeDeltaTime = bIsDuplicateSameFramePass
		? 0.f
		: SafeDeltaTime;
	LastEnvelopeStepFrame = CurrentFrame;
	++ApplyCounter;

	// Iterate sorted ActivePatches (LayerIndex asc, PushSequence asc. See AddPatch).
	// For each patch:
	//   1. Advance the envelope state machine. May flip Phase and update CurrentAlpha.
	//   2. Check schedule channels (Duration / Condition / OnCameraChange). May flip
	//      Active->Exiting. Runs AFTER AdvanceEnvelope so Entering->Active ->schedule
	//      transitions can happen in the correct order on a single frame.
	//   3. If Expired (envelope finished, schedule fired with ExitDuration<=, or
	//      short-circuited via ExpirePatch), skip ticking.
	//   4. Otherwise, tick the evaluator with the running upstream pose and contribute
	//      its result by BlendBy at the new CurrentAlpha. The chain semantics let
	//      higher-layer patches see lower-layer patches' output as their upstream.
	FComposableCameraPose Result = InputPose;
	const int32 ApplyCount = ApplyingPatches.Num();
	for (int32 Index = 0; Index < ApplyCount; ++Index)
	{
		// Do not keep an array iterator/reference across callbacks: AddPatch may
		// reserve more snapshot capacity, while DestroyAll may clear ActivePatches.
		UComposableCameraPatchInstance* Instance = ApplyingPatches[Index];
		if (!Instance || Instance->Phase == EComposableCameraPatchPhase::Expired)
		{
			continue;
		}

		if (!bIsDuplicateSameFramePass && Instance->bFramePolled)
		{
			if (!Instance->bPolledSinceLastApply
				&& (Instance->Phase == EComposableCameraPatchPhase::Entering
					|| Instance->Phase == EComposableCameraPatchPhase::Active))
			{
				TransitionPatchToExiting(Instance);
			}
			Instance->bPolledSinceLastApply = false;
		}
		AdvancePatchEnvelope(Instance, EnvelopeDeltaTime);
		CheckPatchScheduleExpiration(Instance, EnvelopeDeltaTime, Result, CurrentRunningCamera);

		if (Instance->Phase == EComposableCameraPatchPhase::Expired)
		{
			continue;
		}
		TSharedPtr<FComposableCameraEvaluator> Evaluator = Instance->Evaluator;
		if (!Evaluator.IsValid())
		{
			continue;
		}
		float SafeScale = SanitizePatchScale(Instance->Scale);
		if (Instance->WorldPatch.IsSet())
		{
			// All world patches sample the same unshaken listener position. Lower layers
			// still feed Result to the evaluator but cannot push a listener across a radius.
			FComposableCameraWorldPatchState& Spatial = Instance->WorldPatch.GetValue();
			Spatial.Attenuation = UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(
				Spatial.Epicenter, InputPose.Position, Spatial.InnerRadius, Spatial.OuterRadius, Spatial.Falloff);
			SafeScale *= Spatial.Attenuation;
			if (Spatial.bOrientTowardsEpicenter && SafeScale > 0.f)
			{
				const FVector Direction = InputPose.Position - Spatial.Epicenter;
				if (!Direction.IsNearlyZero(UE_KINDA_SMALL_NUMBER))
				{
					Evaluator->bHasExternalPlaySpaceOverride = true;
					Evaluator->ExternalPlaySpaceRotation = Direction.Rotation();
				}
			}
		}
		if (SafeScale <= 0.f)
		{
			continue;
		}
		Evaluator->ExternalAmplitudeScale = FMath::Max(1.f, SafeScale);
		Evaluator->InvalidateTickCache();

		FComposableCameraPose Evaluated;
		{
			SCOPE_CYCLE_COUNTER(STAT_CCS_Patch_TickEvaluator);
			TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Patch_TickEvaluator);
			if (!Instance->PatchAssetTraceName.IsEmpty())
			{
				TRACE_CPUPROFILER_EVENT_SCOPE_STR(*Instance->PatchAssetTraceName);
			}
			Evaluated = Evaluator->TickWithInputPose(EnvelopeDeltaTime, Result);
		}
		if (Instance->Phase != EComposableCameraPatchPhase::Expired
			&& Instance->Evaluator == Evaluator)
		{
			const float EffectiveBlendWeight = Instance->CurrentAlpha * FMath::Clamp(SafeScale, 0.f, 1.f);
			Result.BlendBy(Evaluated, EffectiveBlendWeight);
		}
	}

	// Sweep the same batch by identity, never by an index retained across Destroy.
	// OnDestroyed can remove every remaining instance or insert a lower-layer one.
	for (int32 Index = ApplyCount - 1; Index >= 0; --Index)
	{
		UComposableCameraPatchInstance* Instance = ApplyingPatches[Index];
		if (!Instance || Instance->Phase == EComposableCameraPatchPhase::Expired)
		{
			const int32 ActiveIndex = ActivePatches.IndexOfByKey(Instance);
			if (ActiveIndex != INDEX_NONE)
			{
				ActivePatches.RemoveAt(ActiveIndex, 1, EAllowShrinking::No);
				DestroyPatchEvaluator(Instance);
			}
		}
	}
	ApplyingPatches.Reset();

	return Result;
}

void UComposableCameraPatchManager::ApplyParameterBlockToActivePatch(
	UComposableCameraPatchHandle* Handle,
	const FComposableCameraParameterBlock& Parameters)
{
	if (!Handle)
	{
		return;
	}
	UComposableCameraPatchInstance* Instance = Handle->GetInstance();
	if (!IsValid(Instance) || Instance->GetOuter() != this || !ActivePatches.Contains(Instance))
	{
		return;
	}
	// Skip Patches whose evaluator has already been destroyed (Expired and swept)
	// or that are mid-Exiting. Pushing parameters into a fade-out evaluator just
	// flickers the last visible alpha frames. Sequencer keying is for "live"
	// patches only; the exit ramp is its own concern.
	if (Instance->Phase == EComposableCameraPatchPhase::Exiting ||
		Instance->Phase == EComposableCameraPatchPhase::Expired)
	{
		return;
	}
	TSharedPtr<FComposableCameraEvaluator> Evaluator = Instance->Evaluator;
	if (!Evaluator.IsValid() || !Evaluator->OwnedRuntimeDataBlock)
	{
		return;
	}
	UComposableCameraPatchTypeAsset* Asset = Instance->SourcePatchAsset.Get();
	if (!Asset)
	{
		return;
	}
	Asset->ApplyParameterInputs(*Evaluator->OwnedRuntimeDataBlock, Parameters);
}

void UComposableCameraPatchManager::ExpireAll(float ExitDurationOverride)
{
	// The manager owns instances; public handles are optional and may have
	// been collected. Share the same envelope rules without consulting handles.
	for (UComposableCameraPatchInstance* Instance : ActivePatches)
	{
		if (!Instance)
		{
			continue;
		}
		if (Instance->Phase == EComposableCameraPatchPhase::Exiting ||
			Instance->Phase == EComposableCameraPatchPhase::Expired)
		{
			continue;
		}
		ExpirePatchInstance(Instance, ExitDurationOverride);
	}
}

void UComposableCameraPatchManager::DestroyAll()
{
	if (bDestroyingAllPatches)
	{
		return;
	}
	bDestroyedByTeardown = true;
	++TeardownSerial;
	InitializingPatches.Reset();
	TGuardValue<bool> DestroyingGuard(bDestroyingAllPatches, true);
	while (!ActivePatches.IsEmpty())
	{
		UComposableCameraPatchInstance* Instance = ActivePatches.Pop(EAllowShrinking::No);
		DestroyPatchEvaluator(Instance);
	}
}

void UComposableCameraPatchManager::BuildDebugSnapshot(
	TArray<FComposableCameraPatchSnapshot>& OutPatches) const
{
#if !UE_BUILD_SHIPPING
	OutPatches.Reset();
	AppendDebugSnapshot(OutPatches);
#else
	(void)OutPatches;
#endif
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPatchManager::AppendDebugSnapshot(TArray<FComposableCameraPatchSnapshot>& OutPatches) const
{
	const auto* Player = Cast<AComposableCameraPlayerCameraManager>(GetOuter());
	const EComposableCameraPatchSource Source = Player && Player->GetGlobalPatchManager() == this
		? EComposableCameraPatchSource::Global : EComposableCameraPatchSource::BlueprintLibrary;
	OutPatches.Reserve(OutPatches.Num() + ActivePatches.Num());
	for (const UComposableCameraPatchInstance* Instance : ActivePatches)
	{
		if (!Instance)
		{
			continue;
		}
		FComposableCameraPatchSnapshot& Snap = OutPatches.AddDefaulted_GetRef();
		Snap.Source = Source;
		if (const UComposableCameraPatchTypeAsset* Asset = Instance->SourcePatchAsset.Get())
		{
			Snap.AssetName = Asset->GetName();
		}
		else
		{
			Snap.AssetName = TEXT("(missing)");
		}
		Snap.LayerIndex            = Instance->LayerIndex;
		Snap.Phase                 = static_cast<int8>(Instance->Phase);
		Snap.Alpha                 = Instance->CurrentAlpha;
		if (Instance->WorldPatch.IsSet())
		{
			Snap.WorldAttenuation = Instance->WorldPatch->Attenuation;
		}
		Snap.ElapsedInPhase        = Instance->ElapsedInPhase;
		Snap.ElapsedTimeActive     = Instance->ElapsedTimeActive;
		Snap.EnterDuration         = Instance->EnterDuration;
		Snap.ExitDuration          = Instance->ExitDuration;
		Snap.Duration              = Instance->Duration;
		Snap.ExpirationType        = Instance->ExpirationType;
		Snap.bExpireOnCameraChange = Instance->bExpireOnCameraChange;
	}
}
#endif
