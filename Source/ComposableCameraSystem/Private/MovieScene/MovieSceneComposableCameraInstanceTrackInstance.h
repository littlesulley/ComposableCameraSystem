// Copyright 2026 Sulley. All Rights Reserved.
#pragma once
#include "CoreMinimal.h"
#include "EntitySystem/MovieSceneEntitySystem.h"
#include "EntitySystem/TrackInstance/MovieSceneTrackInstance.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/ComposableCameraInstanceTime.h"
#include "MovieSceneComposableCameraInstanceTrackInstance.generated.h"

class UComposableCameraLevelSequenceComponent;
class UMovieSceneTrackInstanceInstantiator;

USTRUCT()
struct FComposableCameraInstanceEvaluation
{
	GENERATED_BODY()
	UPROPERTY()
	FMovieSceneTrackInstanceInput Input;
	UPROPERTY()
	TObjectPtr<UComposableCameraInstanceData> Values;
	UPROPERTY()
	TWeakObjectPtr<UComposableCameraLevelSequenceComponent> Output;
	FGuid SourceSignature;
	FGuid SectionSignature;
	TArray<FComposableCameraInstanceField> Fields;
	TArray<double> Defaults;
	TArray<FTransform> ActorTransforms;
	FFrameTime LastTime;
	bool bReset = true;
	FComposableCameraInstanceTime Clock;
};

UCLASS()
class UMovieSceneComposableCameraInstanceTrackInstance : public UMovieSceneTrackInstance
{
	GENERATED_BODY()
	friend class FComposableCameraBatch7InstanceTrackUDSPreChangeTest;
public:
	void EvaluateFinalized();
#if WITH_EDITOR
	void HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct);
#endif
private:
#if WITH_EDITOR
	virtual void OnInitialize() override;
	void OnSubjectPropertyChanged(UObject* Object, FPropertyChangedEvent& Event);
#endif
	virtual void OnAnimate() override;
	virtual void OnInputAdded(const FMovieSceneTrackInstanceInput& Input) override;
	virtual void OnInputRemoved(const FMovieSceneTrackInstanceInput& Input) override;
	virtual void OnDestroyed() override;
	UPROPERTY()
	TArray<FComposableCameraInstanceEvaluation> Evaluations;
};

/**
 * Evaluates Composable Camera Instance tracks in ESystemPhase::Finalization after
 * component transforms, deferred movement flushes, and skeletal animations have settled,
 * avoiding Frame-0 origin reads and 1-frame subject lag.
 */
UCLASS()
class UMovieSceneComposableCameraInstanceFinalizationSystem : public UMovieSceneEntitySystem
{
	GENERATED_BODY()
public:
	UMovieSceneComposableCameraInstanceFinalizationSystem(const FObjectInitializer& ObjInit);
private:
	virtual void OnLink() override;
	virtual void OnUnlink() override;
	virtual void OnRun(FSystemTaskPrerequisites& InPrerequisites, FSystemSubsequentTasks& Subsequents) override;
	UPROPERTY()
	TObjectPtr<UMovieSceneTrackInstanceInstantiator> Instantiator;
};
