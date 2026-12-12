// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "MovieSceneSequencePlaybackSettings.h"
#include "AsyncPlayCutsceneSequence.generated.h"

class ULevelSequence;
class ULevelSequencePlayer;
class ALevelSequenceActor;
class UComposableCameraTransitionDataAsset;
class AComposableCameraPlayerCameraManager;
class UComposableCameraDirector;

DECLARE_DYNAMIC_MULTICAST_DELEGATE(FOnCutsceneSequenceFinished);

/**
 * Action that plays a level sequence as a CCS cutscene.
 *
 * This is the high-level entry point for Level Sequence integration.
 * It handles:
 *   1. Pushing a cutscene context (inter-context transition from gameplay).
 *   2. Starting ULevelSequencePlayer playback with user-provided settings.
 *   3. Popping the cutscene context when the LS ends (or is manually stopped).
 * The configured context name must be unused. Cleanup pops only the Director
 * instance acquired by this action, never a later same-name replacement.
 *
 * Camera cuts within the LS are handled by the engine's CameraCut track, which
 * calls SetViewTarget on the PCM at each section boundary. The PCM's overridden
 * SetViewTarget creates transient proxy cameras for each LS camera actor and
 * activates them in the cutscene context's director with CCS transitions
 * converted from FViewTargetTransitionParams (implicit camera activation).
 *
 * Blueprint usage:
 *   The "Play Cutscene Sequence" K2 node (UK2Node_PlayCutsceneSequence)
 *   provides a "Cutscene Action" output pin and an "On Finished" exec pin.
 *   Cache the Cutscene Action to call StopCutsceneSequence() later.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UAsyncPlayCutsceneSequence
	: public UBlueprintAsyncActionBase
{
	GENERATED_BODY()

public:
	/**
	 * Create the action and register it with the game instance. Does NOT call
	 * Activate(). The K2 node's ExpandNode handles that after delegate binding.
	 *
	 * This is a plain C++ static, not a UFUNCTION. The Blueprint entry point is
	 * UComposableCameraBlueprintLibrary::PlayCutsceneSequence, which the K2 node
	 * calls via ExpandNode.
	 */
	static UAsyncPlayCutsceneSequence* Create(
		UObject* WorldContextObject,
		ULevelSequence* InLevelSequence,
		FName ContextName,
		UComposableCameraTransitionDataAsset* InEnterTransition,
		FMovieSceneSequencePlaybackSettings PlaybackSettings);

	/**
	 * Stop the cutscene, pop the cutscene context, and clean up all resources.
	 * Triggers an inter-context transition back to gameplay using ExitTransition.
	 *
	 * @param ExitTransition Optional transition for the context pop back to gameplay.
	 *        If nullptr, falls back to the resume camera's default enter transition.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|LevelSequence")
	void StopCutsceneSequence(UComposableCameraTransitionDataAsset* ExitTransition = nullptr);

	/** Fires when the level sequence finishes playing naturally (not fired on infinite loop, manual stop, or setup failure). */
	UPROPERTY(BlueprintAssignable, Category = "Async Action")
	FOnCutsceneSequenceFinished OnFinished;

	/** Fires when playback is stopped early (StopCutsceneSequence / SequencePlayer->Stop / world teardown) or cancelled due to invalid setup. */
	UPROPERTY(BlueprintAssignable, Category = "Async Action")
	FOnCutsceneSequenceFinished OnCancelled;

	// UBlueprintAsyncActionBase interface.
	virtual void Activate() override;
	virtual void BeginDestroy() override;

private:
	friend class FComposableCameraCutsceneOwnershipTest;

	/** Called when the LS player reports playback finished. */
	UFUNCTION()
	void OnSequenceFinished();

	/** Called when the LS player stops externally (e.g. direct SequencePlayer->Stop()). */
	UFUNCTION()
	void OnSequenceStopped();

	void HandleWorldCleanup(UWorld* InWorld, bool bSessionEnded, bool bCleanupResources);

	UFUNCTION()
	void CaptureContextOwner(class UComposableCameraInstance* Camera);

	/** Stop/destroy the player, then pop only the still-owned Context instance. */
	void CleanUp(UComposableCameraTransitionDataAsset* PopTransition = nullptr);

private:
	UPROPERTY(Transient)
	TObjectPtr<ULevelSequence> LevelSequence;

	UPROPERTY(Transient)
	TObjectPtr<ULevelSequencePlayer> SequencePlayer;

	UPROPERTY(Transient)
	TObjectPtr<ALevelSequenceActor> SequenceActor;

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraTransitionDataAsset> EnterTransition;

	UPROPERTY(Transient)
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> CachedPCM;

	/** Cached from the WorldContextObject in the factory. GetWorld() on the base class is unreliable. */
	TWeakObjectPtr<UWorld> CachedWorld;

	/** Only this Director instance may be popped by this action. */
	TWeakObjectPtr<UComposableCameraDirector> OwnedContextDirector;
	TWeakObjectPtr<class UComposableCameraInstance> InitialCamera;
	bool bCapturingContext = false;
	bool bCleaningUp = false;

	FName CutsceneContextName;
	FName PreCutsceneActiveContextName;
	FMovieSceneSequencePlaybackSettings CachedPlaybackSettings;
	FDelegateHandle WorldCleanupHandle;
	bool bIsActive { false };
	bool bFinishedNaturally { false };
};
