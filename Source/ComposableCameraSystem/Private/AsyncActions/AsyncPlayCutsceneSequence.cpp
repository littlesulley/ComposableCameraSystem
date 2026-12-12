// Copyright 2026 Sulley. All Rights Reserved.

#include "AsyncActions/AsyncPlayCutsceneSequence.h"

#include "Engine/Engine.h"
#include "ComposableCameraSystemModule.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "LevelSequence.h"
#include "LevelSequencePlayer.h"
#include "LevelSequenceActor.h"
#include "GameFramework/PlayerController.h"
#include "Misc/ScopeExit.h"
#include "Utils/ComposableCameraProjectSettings.h"

UAsyncPlayCutsceneSequence* UAsyncPlayCutsceneSequence::Create(
	UObject* WorldContextObject,
	ULevelSequence* InLevelSequence,
	FName ContextName,
	UComposableCameraTransitionDataAsset* InEnterTransition,
	FMovieSceneSequencePlaybackSettings PlaybackSettings)
{
	UAsyncPlayCutsceneSequence* Action = NewObject<UAsyncPlayCutsceneSequence>();
	Action->LevelSequence = InLevelSequence;
	Action->CutsceneContextName = ContextName;
	Action->EnterTransition = InEnterTransition;
	Action->CachedPlaybackSettings = PlaybackSettings;
	Action->CachedWorld = GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::LogAndReturnNull);
	Action->RegisterWithGameInstance(WorldContextObject);
	return Action;
}

void UAsyncPlayCutsceneSequence::Activate()
{
	if (bIsActive || bCapturingContext || bCleaningUp) return;
	bFinishedNaturally = false;
	if (!LevelSequence)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: LevelSequence is null. Action cancelled."));
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	// Find the CCS PCM.
	UWorld* World = CachedWorld.Get();
	if (!World)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: No valid world. Action cancelled."));
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	APlayerController* PC = World->GetFirstPlayerController();
	if (!PC)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: No player controller. Action cancelled."));
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	CachedPCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager);
	if (!CachedPCM.IsValid())
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: PlayerCameraManager is not AComposableCameraPlayerCameraManager. Action cancelled."));
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	// A cutscene owns a fresh context. When ContextName is omitted (NAME_None),
	// automatically allocate a unique temporary context so Blueprint authors work
	// out-of-the-box without pre-registering a context name in Project Settings.
	const UComposableCameraContextStack* Stack = CachedPCM->GetContextStack();
	if (!Stack || Stack->GetStackDepth() == 0)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: ContextStack is empty or unavailable. Action cancelled."));
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	bool bUsedTemporaryContext = false;
	UComposableCameraDirector* PrePushDirector = Stack->GetActiveDirector();
	PreCutsceneActiveContextName = Stack->GetActiveContextName();
	if (CutsceneContextName == NAME_None)
	{
		CutsceneContextName = CachedPCM->PushTemporaryCameraContext(TEXT("Cutscene"));
		if (CutsceneContextName == NAME_None)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("PlayCutsceneSequence: Failed to allocate temporary cutscene context. Action cancelled."));
			OnCancelled.Broadcast();
			SetReadyToDestroy();
			return;
		}
		bUsedTemporaryContext = true;
	}
	else if (Stack->GetDirectorForContext(CutsceneContextName)
		|| !GetDefault<UComposableCameraProjectSettings>()->IsValidContextName(CutsceneContextName))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: Context '%s' is already in use or unavailable."), *CutsceneContextName.ToString());
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	// 1. Push the cutscene context onto the context stack (or activate in the newly pushed temporary context).
	FOnCameraFinishConstructed CaptureOwner;
	CaptureOwner.BindDynamic(this, &UAsyncPlayCutsceneSequence::CaptureContextOwner);
	bCapturingContext = true;
	UComposableCameraInstance* DummyCamera = nullptr;
	if (bUsedTemporaryContext)
	{
		UComposableCameraDirector* TempDirector = Stack->GetDirectorForContext(CutsceneContextName);
		UComposableCameraTransitionBase* RawEnter =
			(EnterTransition && EnterTransition->Transition) ? EnterTransition->Transition.Get() : nullptr;
		if (TempDirector && PrePushDirector && PrePushDirector != TempDirector)
		{
			DummyCamera = TempDirector->ActivateNewCameraWithReferenceSource(
				CachedPCM.Get(),
				AComposableCameraCameraBase::StaticClass(),
				RawEnter,
				FComposableCameraActivateParams(),
				CaptureOwner,
				PrePushDirector);
		}
		else if (TempDirector)
		{
			DummyCamera = TempDirector->ActivateNewCamera(
				CachedPCM.Get(),
				AComposableCameraCameraBase::StaticClass(),
				RawEnter,
				FComposableCameraActivateParams(),
				CaptureOwner);
		}
	}
	else
	{
		DummyCamera = CachedPCM->ActivateNewCamera(
			AComposableCameraCameraBase::StaticClass(),
			EnterTransition.Get(),
			FComposableCameraActivateParams(),
			CaptureOwner,
			CutsceneContextName);
	}
	bCapturingContext = false;

	if (!IsValid(DummyCamera) || DummyCamera != InitialCamera.Get()
		|| !OwnedContextDirector.IsValid()
		|| Stack->GetDirectorForContext(CutsceneContextName) != OwnedContextDirector.Get())
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: Failed to push cutscene context '%s'. Action cancelled."),
			*CutsceneContextName.ToString());
		if (bUsedTemporaryContext && CachedPCM.IsValid() && Stack->GetDirectorForContext(CutsceneContextName))
		{
			CachedPCM->PopCameraContext(CutsceneContextName);
		}
		CleanUp();
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}
	CachedPCM->SetExplicitViewTargetDirector(OwnedContextDirector.Get());

	{
		const FName DesiredName(*FString::Printf(TEXT("CutsceneInitial_%s"),
			*LevelSequence->GetName()));
		const FName UniqueName = MakeUniqueObjectName(
			DummyCamera->GetOuter(), DummyCamera->GetClass(), DesiredName);
		DummyCamera->Rename(*UniqueName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
	}

	// 2. Create the LS player. Engine CameraCut calls will reach the PCM's
	//    SetViewTarget override, which handles proxy camera creation.
	//    Force bAutoPlay = false so CreateLevelSequencePlayer -> FinishSpawning ->
	//    BeginPlay never calls Play() synchronously before OnFinished/OnStop
	//    delegates are bound and bIsActive is set true.
	//    Force bDisableCameraCuts = false so CameraCut events flow through
	//    CCS's implicit activation path regardless of user settings.
	//    Force bPauseAtEnd = true on the underlying player so natural completion
	//    pauses and invokes OnFinished before any StopInternal() runs; otherwise
	//    UE's FinishPlaybackInternal() fires OnStop (broadcasting OnCancelled) and
	//    restores pre-animated ViewTarget outside our suppression guard before
	//    OnSequenceFinished() executes. CachedPlaybackSettings.bPauseAtEnd stays
	//    authoritative inside OnSequenceFinished().
	FMovieSceneSequencePlaybackSettings EffectiveSettings = CachedPlaybackSettings;
	EffectiveSettings.bAutoPlay = false;
	EffectiveSettings.bDisableCameraCuts = false;
	EffectiveSettings.bPauseAtEnd = true;

	ALevelSequenceActor* OutActor = nullptr;
	SequencePlayer = ULevelSequencePlayer::CreateLevelSequencePlayer(
		World, LevelSequence.Get(), EffectiveSettings, OutActor);
	SequenceActor = OutActor;

	if (!SequencePlayer || !SequenceActor)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("PlayCutsceneSequence: Failed to create LevelSequencePlayer. Cleaning up."));
		CleanUp();
		OnCancelled.Broadcast();
		SetReadyToDestroy();
		return;
	}

	// Bind the finish delegate for sequences that will end (non-infinite-loop).
	// When the LS finishes:
	//   - bPauseAtEnd=false ->pop context, clean up, broadcast OnFinished.
	//   - bPauseAtEnd=true  ->broadcast OnFinished but keep the cutscene context
	//     alive so the camera holds the final pose. The caller must eventually
	//     call StopCutsceneSequence() to tear down.
	if (CachedPlaybackSettings.LoopCount.Value != -1)
	{
		SequencePlayer->OnFinished.AddDynamic(this, &UAsyncPlayCutsceneSequence::OnSequenceFinished);
	}
	SequencePlayer->OnStop.AddDynamic(this, &UAsyncPlayCutsceneSequence::OnSequenceStopped);
	WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddUObject(this, &UAsyncPlayCutsceneSequence::HandleWorldCleanup);

	// 3. Start playback. The engine's CameraCut track will call SetViewTarget
	//    on the PCM for each camera cut, creating proxy cameras in the cutscene
	//    context with appropriate transitions.
	bIsActive = true;
	SequencePlayer->Play();

	UE_LOG(LogComposableCameraSystem, Log,
		TEXT("PlayCutsceneSequence: Started '%s' in context '%s'."),
		*LevelSequence->GetName(), *CutsceneContextName.ToString());
}

void UAsyncPlayCutsceneSequence::CaptureContextOwner(UComposableCameraInstance* Camera)
{
	// Capture before retirement callbacks can replace the named context. PCM may
	// retain this delegate for reactivation; only this activation can acquire it.
	if (bCapturingContext && CachedPCM.IsValid())
	{
		const UComposableCameraContextStack* Stack = CachedPCM->GetContextStack();
		OwnedContextDirector = Stack ? Stack->GetDirectorForContext(CutsceneContextName) : nullptr;
		InitialCamera = Camera;
	}
}

void UAsyncPlayCutsceneSequence::StopCutsceneSequence(UComposableCameraTransitionDataAsset* ExitTransition)
{
	if (!bIsActive)
	{
		return;
	}

	const bool bShouldBroadcastCancelled = !bFinishedNaturally;
	CleanUp(ExitTransition);
	if (bShouldBroadcastCancelled)
	{
		OnCancelled.Broadcast();
	}
	SetReadyToDestroy();
}

void UAsyncPlayCutsceneSequence::OnSequenceFinished()
{
	if (!bIsActive)
	{
		return;
	}

	UE_LOG(LogComposableCameraSystem, Log,
		TEXT("PlayCutsceneSequence: Sequence '%s' finished (PauseAtEnd=%s)."),
		LevelSequence ? *LevelSequence->GetName() : TEXT("(null)"),
		CachedPlaybackSettings.bPauseAtEnd ? TEXT("true") : TEXT("false"));

	bFinishedNaturally = true;
	if (CachedPlaybackSettings.bPauseAtEnd)
	{
		// The LS player is now paused at the last frame. Keep the cutscene
		// context alive so the camera holds on the final pose. The user
		// calls StopCutsceneSequence() when they're ready to leave.
		// We still broadcast OnFinished so Blueprint knows the sequence
		// reached its end and can react (e.g. show skip UI, start a timer).
		OnFinished.Broadcast();
	}
	else
	{
		CleanUp();
		OnFinished.Broadcast();
		SetReadyToDestroy();
	}
}

void UAsyncPlayCutsceneSequence::OnSequenceStopped()
{
	if (!bIsActive || bCleaningUp)
	{
		return;
	}

	// If an external caller invoked SequencePlayer->Stop() directly, MovieScene's
	// pre-animated ViewTarget restore ran inside StopInternal() before OnStop
	// broadcast. Pop any spurious implicit ViewTarget context it pushed on top.
	if (CachedPCM.IsValid())
	{
		if (const UComposableCameraContextStack* Stack = CachedPCM->GetContextStack())
		{
			const FName ActiveName = Stack->GetActiveContextName();
			if (!ActiveName.IsNone()
				&& ActiveName != CutsceneContextName
				&& ActiveName != PreCutsceneActiveContextName
				&& ActiveName.ToString().StartsWith(TEXT("__CCS_Temporary_ImplicitViewTarget_")))
			{
				CachedPCM->PopCameraContext(ActiveName);
			}
		}
	}

	const bool bShouldBroadcastCancelled = !bFinishedNaturally;
	CleanUp();
	if (bShouldBroadcastCancelled)
	{
		OnCancelled.Broadcast();
	}
	SetReadyToDestroy();
}

void UAsyncPlayCutsceneSequence::HandleWorldCleanup(UWorld* InWorld, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
{
	if (InWorld && InWorld == CachedWorld.Get() && !bCleaningUp)
	{
		const bool bShouldBroadcastCancelled = bIsActive && !bFinishedNaturally;
		CleanUp();
		if (bShouldBroadcastCancelled)
		{
			OnCancelled.Broadcast();
		}
		SetReadyToDestroy();
	}
}

void UAsyncPlayCutsceneSequence::BeginDestroy()
{
	if (WorldCleanupHandle.IsValid())
	{
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		WorldCleanupHandle.Reset();
	}
	Super::BeginDestroy();
}

void UAsyncPlayCutsceneSequence::CleanUp(UComposableCameraTransitionDataAsset* PopTransition)
{
	if (bCleaningUp) return;
	TGuardValue<bool> CleaningGuard(bCleaningUp, true);
	bIsActive = false;

	if (WorldCleanupHandle.IsValid())
	{
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		WorldCleanupHandle.Reset();
	}

	// Release our identity before callbacks. A replacement with the same name
	// belongs to its new owner, even if the old Director is still retained by GC.
	const TWeakObjectPtr<UComposableCameraDirector> Director = OwnedContextDirector;
	OwnedContextDirector.Reset();
	InitialCamera.Reset();

	// Stop/Destroy before clearing ExplicitViewTargetDirector and before popping:
	// Sequencer can restore its pre-animated ViewTarget during Stop/EndPlay, and
	// camera-cut disabling does not suppress UE's preanimated-state restore path.
	// Suppress implicit ViewTarget activation around Stop/Destroy so restoring an
	// ACameraActor ViewTarget cannot push a rogue __CCS_Temporary_ImplicitViewTarget_*
	// context on top of ContextStack.
	{
		const TWeakObjectPtr<AComposableCameraPlayerCameraManager> SuppressPCM = CachedPCM;
		if (SuppressPCM.IsValid())
		{
			SuppressPCM->PushSuppressImplicitViewTargetActivation();
		}
		ON_SCOPE_EXIT
		{
			if (SuppressPCM.IsValid())
			{
				SuppressPCM->PopSuppressImplicitViewTargetActivation();
			}
		};

		if (IsValid(SequencePlayer))
		{
			SequencePlayer->OnFinished.RemoveDynamic(this, &UAsyncPlayCutsceneSequence::OnSequenceFinished);
			SequencePlayer->OnStop.RemoveDynamic(this, &UAsyncPlayCutsceneSequence::OnSequenceStopped);
			SequencePlayer->Stop();
		}
		SequencePlayer = nullptr;
		if (IsValid(SequenceActor))
		{
			// EndPlay also stops/tears down the player; finish that before the Pop.
			SequenceActor->Destroy();
		}
		SequenceActor = nullptr;

		if (CachedPCM.IsValid() && Director.IsValid())
		{
			CachedPCM->ClearExplicitViewTargetDirector(Director.Get());
		}
	}

	// Stop/EndPlay may invoke external delegates. Recheck after those callbacks and
	// pop only our owned cutscene Director instance.
	if (CachedPCM.IsValid() && Director.IsValid())
	{
		const UComposableCameraContextStack* Stack = CachedPCM->GetContextStack();
		if (Stack && Stack->GetDirectorForContext(CutsceneContextName) == Director.Get())
		{
			CachedPCM->PopCameraContext(CutsceneContextName, PopTransition);
		}
	}
}
