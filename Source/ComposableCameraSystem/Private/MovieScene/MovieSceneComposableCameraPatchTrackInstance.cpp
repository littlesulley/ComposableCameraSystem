// Copyright 2026 Sulley. All Rights Reserved.

#include "MovieScene/MovieSceneComposableCameraPatchTrackInstance.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "EntitySystem/MovieSceneEntitySystemLinker.h"
#include "EntitySystem/MovieSceneInstanceRegistry.h"
#include "EntitySystem/MovieSceneSequenceInstance.h"
#include "GameFramework/Actor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "MovieScene.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "MovieSceneObjectBindingID.h"
#include "Patches/ComposableCameraPatchEnvelope.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MovieSceneComposableCameraPatchTrackInstance)

namespace
{
	/** Resolve `Section->TargetActorBinding` against the input's sequence
	 *  instance to its bound LS Actor's UComposableCameraLevelSequenceComponent.
	 *  Returns null on any miss (binding unset, actor not yet spawned, bound
	 *  object isn't an actor, actor has no LS Component). The TrackInstance
	 *  callbacks tolerate null. Silent skip with no log spam (this fires per
	 *  Sequencer scrub frame and any noise here would flood the log). */
	UComposableCameraLevelSequenceComponent* ResolvePatchTrackLSComponent(
		const UMovieSceneEntitySystemLinker* Linker,
		const FMovieSceneTrackInstanceInput& Input,
		const UMovieSceneComposableCameraPatchSection& Section)
	{
		if (!Linker || !Section.TargetActorBinding.IsValid())
		{
			return nullptr;
		}
		const UE::MovieScene::FInstanceRegistry* Registry = Linker->GetInstanceRegistry();
		if (!Registry || !Registry->IsHandleValid(Input.InstanceHandle))
		{
			return nullptr;
		}
		const UE::MovieScene::FSequenceInstance& Instance = Registry->GetInstance(Input.InstanceHandle);
		const TArrayView<TWeakObjectPtr<>> Objects =
			Section.TargetActorBinding.ResolveBoundObjects(Instance);
		if (Objects.Num() == 0)
		{
			return nullptr;
		}
		AActor* Actor = Cast<AActor>(Objects[0].Get());
		return Actor ? Actor->FindComponentByClass<UComposableCameraLevelSequenceComponent>() : nullptr;
	}

	/** Resolve the input's current subframe evaluation time via the linker's
	 *  instance registry. Falls back to the section's lower bound if the
	 *  registry lookup fails. */
	FFrameTime ResolveCurrentTime(
		const UMovieSceneEntitySystemLinker* Linker,
		const FMovieSceneTrackInstanceInput& Input)
	{
		if (Linker)
		{
			if (const UE::MovieScene::FInstanceRegistry* Registry = Linker->GetInstanceRegistry())
			{
				if (Registry->IsHandleValid(Input.InstanceHandle))
				{
					const UE::MovieScene::FSequenceInstance& Instance = Registry->GetInstance(Input.InstanceHandle);
					return Instance.GetContext().GetTime();
				}
			}
		}
		if (const UMovieSceneSection* Section = Input.Section)
		{
			const TRange<FFrameNumber> Range = Section->GetTrueRange();
			if (Range.HasLowerBound())
			{
				return FFrameTime(Range.GetLowerBoundValue());
			}
		}
		return FFrameTime(0);
	}

	/** Resolve the section's effective enter / exit duration in seconds for
	 *  the stateless envelope computation. Per-Params override wins; otherwise
	 *  fall back to section easing (converted via owning movie scene's tick
	 *  rate); otherwise asset's `DefaultEnterDuration` / `DefaultExitDuration`. */
	void ResolveEnvelopeDurations(
		const UMovieSceneComposableCameraPatchSection& Section,
		float& OutEnterSeconds,
		float& OutExitSeconds)
	{
		const UMovieScene* OwnerScene = Section.GetTypedOuter<UMovieScene>();
		const FFrameRate TickRate = OwnerScene ? OwnerScene->GetTickResolution() : FFrameRate(60000, 1);

		auto TicksToSeconds = [TickRate](int32 Ticks) -> float
		{
			return Ticks > 0 ? TickRate.AsSeconds(FFrameTime(Ticks)) : 0.f;
		};

		if (Section.Params.bOverrideEnterDuration)
		{
			OutEnterSeconds = Section.Params.EnterDuration;
		}
		else if (const float Eased = TicksToSeconds(Section.Easing.GetEaseInDuration()); Eased > 0.f)
		{
			OutEnterSeconds = Eased;
		}
		else
		{
			OutEnterSeconds = Section.PatchAsset ? Section.PatchAsset->DefaultEnterDuration : 0.f;
		}

		if (Section.Params.bOverrideExitDuration)
		{
			OutExitSeconds = Section.Params.ExitDuration;
		}
		else if (const float Eased = TicksToSeconds(Section.Easing.GetEaseOutDuration()); Eased > 0.f)
		{
			OutExitSeconds = Eased;
		}
		else
		{
			OutExitSeconds = Section.PatchAsset ? Section.PatchAsset->DefaultExitDuration : 0.f;
		}
	}
}

void UMovieSceneComposableCameraPatchTrackInstance::OnAnimate()
{
	UMovieSceneEntitySystemLinker* Linker = GetLinker();

	// Diagnostic: confirm OnAnimate is firing at all and how many inputs
	// the engine has handed us. Verbose so it doesn't spam in normal use,
	// but lets `Log LogComposableCameraSystem Verbose` reveal a silent
	// "TrackInstance never fires" bug. Same scope-level log pattern used by
	// other TrackInstances.
	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("PatchTrackInstance::OnAnimate fired with %d input(s)."),
		GetInputs().Num());

	for (const FMovieSceneTrackInstanceInput& Input : GetInputs())
	{
		UMovieSceneComposableCameraPatchSection* Section = Cast<UMovieSceneComposableCameraPatchSection>(Input.Section);
		const FOverlayInputKey InputKey{ Section, Input.InstanceHandle };
		UComposableCameraLevelSequenceComponent* PreviousTarget = nullptr;
		if (const TWeakObjectPtr<UComposableCameraLevelSequenceComponent>* FoundPrev = ActiveOverlayTargets.Find(InputKey))
		{
			PreviousTarget = FoundPrev->Get();
		}

		if (!Section || !Section->PatchAsset)
		{
			if (Section && IsValid(PreviousTarget))
			{
				PreviousTarget->RemoveSequencerPatchOverlay(Section);
			}
			ActiveOverlayTargets.Remove(InputKey);
			UE_LOG(LogComposableCameraSystem, Verbose,
				TEXT("  input '%s': skipped (no PatchAsset)."),
				Section ? *Section->GetName() : TEXT("<null>"));
			continue;
		}
		UComposableCameraLevelSequenceComponent* LSComp = ResolvePatchTrackLSComponent(Linker, Input, *Section);
		if (IsValid(PreviousTarget) && PreviousTarget != LSComp)
		{
			PreviousTarget->RemoveSequencerPatchOverlay(Section);
		}
		if (!LSComp)
		{
			ActiveOverlayTargets.Remove(InputKey);
			UE_LOG(LogComposableCameraSystem, Verbose,
				TEXT("  input '%s': skipped (TargetActorBinding %s did not resolve to an LS Component this frame)."),
				*Section->GetName(),
				Section->TargetActorBinding.IsValid() ? TEXT("set but unresolved") : TEXT("not set"));
			continue;
		}
		ActiveOverlayTargets.Add(InputKey, LSComp);

		const FFrameTime CurrentTime = ResolveCurrentTime(Linker, Input);

		// Envelope alpha. Stateless, recomputed each frame from subframe playhead vs
		// section bounds. Same ease curve as runtime PatchManager via shared
		// PatchEnvelope::ApplyEase.
		float EnterSeconds = 0.f;
		float ExitSeconds = 0.f;
		ResolveEnvelopeDurations(*Section, EnterSeconds, ExitSeconds);

		const UMovieScene* OwnerScene = Section->GetTypedOuter<UMovieScene>();
		const FFrameRate TickRate = OwnerScene ? OwnerScene->GetTickResolution() : FFrameRate(60000, 1);

		const TRange<FFrameNumber> Range = Section->GetTrueRange();
		const FFrameNumber SectionStart = Range.HasLowerBound() ? Range.GetLowerBoundValue() : FFrameNumber(0);
		const FFrameNumber SectionEnd   = Range.HasUpperBound() ? Range.GetUpperBoundValue() : FFrameNumber(MAX_int32);

		const float Alpha = UE::ComposableCameras::PatchEnvelope::ComputeStatelessAlpha(
			CurrentTime, SectionStart, SectionEnd,
			EnterSeconds, ExitSeconds,
			Section->PatchAsset->DefaultEaseType, TickRate);

		// Sample channel-driven parameters into persistent scratch block (channels override bag defaults).
		Section->BuildParameterAndVariableBlocks(CurrentTime, ScratchParameters, ScratchVariables);

		LSComp->SetSequencerPatchOverlay(Section, ScratchParameters, ScratchVariables, Alpha);
		ScratchParameters.Reset();
		ScratchVariables.Reset();

		UE_LOG(LogComposableCameraSystem, Verbose,
			TEXT("  input '%s' ->LSComp '%s', tick=%.3f, range=[%d..%d), enter=%.3fs, exit=%.3fs, alpha=%.3f"),
			*Section->GetName(),
			*LSComp->GetName(),
			CurrentTime.AsDecimal(),
			SectionStart.Value, SectionEnd.Value,
			EnterSeconds,
			ExitSeconds,
			Alpha);
	}
}

void UMovieSceneComposableCameraPatchTrackInstance::OnInputRemoved(const FMovieSceneTrackInstanceInput& InInput)
{
	ScratchParameters.Reset();
	UMovieSceneComposableCameraPatchSection* Section = Cast<UMovieSceneComposableCameraPatchSection>(InInput.Section);
	const FOverlayInputKey InputKey{ Section, InInput.InstanceHandle };
	TWeakObjectPtr<UComposableCameraLevelSequenceComponent> PrevTargetWeak;
	ActiveOverlayTargets.RemoveAndCopyValue(InputKey, PrevTargetWeak);
	UComposableCameraLevelSequenceComponent* PrevComp = PrevTargetWeak.Get();
	if (!Section)
	{
		if (IsValid(PrevComp))
		{
			PrevComp->RemoveStaleSequencerPatchOverlays();
		}
		for (auto It = ActiveOverlayTargets.CreateIterator(); It; ++It)
		{
			if (!It.Key().Section.IsValid())
			{
				if (UComposableCameraLevelSequenceComponent* Comp = It.Value().Get(); IsValid(Comp))
				{
					Comp->RemoveSequencerPatchOverlay(It.Key().Section);
				}
				It.RemoveCurrent();
			}
		}
		return;
	}
	if (IsValid(PrevComp))
	{
		PrevComp->RemoveSequencerPatchOverlay(Section);
	}
	if (UComposableCameraLevelSequenceComponent* LSComp = ResolvePatchTrackLSComponent(GetLinker(), InInput, *Section))
	{
		if (LSComp != PrevComp)
		{
			LSComp->RemoveSequencerPatchOverlay(Section);
		}
	}
}

void UMovieSceneComposableCameraPatchTrackInstance::OnDestroyed()
{
	for (const TPair<FOverlayInputKey, TWeakObjectPtr<UComposableCameraLevelSequenceComponent>>& Pair : ActiveOverlayTargets)
	{
		UComposableCameraLevelSequenceComponent* TrackedComp = Pair.Value.Get();
		if (IsValid(TrackedComp))
		{
			TrackedComp->RemoveSequencerPatchOverlay(Pair.Key.Section);
			TrackedComp->RemoveStaleSequencerPatchOverlays();
		}
	}
	UMovieSceneEntitySystemLinker* Linker = GetLinker();
	for (const FMovieSceneTrackInstanceInput& Input : GetInputs())
	{
		UMovieSceneComposableCameraPatchSection* Section = Cast<UMovieSceneComposableCameraPatchSection>(Input.Section);
		if (!Section)
		{
			continue;
		}
		if (UComposableCameraLevelSequenceComponent* LSComp = ResolvePatchTrackLSComponent(Linker, Input, *Section))
		{
			LSComp->RemoveSequencerPatchOverlay(Section);
		}
	}
	ActiveOverlayTargets.Reset();
	ScratchParameters.Reset();
}
