// Copyright 2026 Sulley. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "IMovieSceneObjectSpawner.h"
#include "LevelSequenceSpawnRegister.h"
#include "Misc/Attribute.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS

/**
 * Bind a live getter delegate for FSequencerInitParams::PlaybackContext.
 *
 * In UE 5.6, FSequencer::UpdateCachedPlaybackContextAndClient() checks
 * PlaybackContextAttribute.IsBound() (not IsSet()) on every ForceEvaluate();
 * assigning a plain UObject* value leaves IsBound() false and wipes
 * CachedPlaybackContext to nullptr on the first evaluation.
 */
inline TAttribute<UObject*> MakeComposableCameraTestPlaybackContext(UObject* Context)
{
	TWeakObjectPtr<UObject> WeakContext(Context);
	return TAttribute<UObject*>::Create(TAttribute<UObject*>::FGetter::CreateLambda(
		[WeakContext]() -> UObject*
		{
			return WeakContext.Get();
		}));
}

/**
 * Headless LevelSequence SpawnRegister for Editor automation fixtures that invoke
 * ISequencerModule::CreateSequencer(Params) directly without opening FLevelSequenceEditorToolkit.
 *
 * When Params.SpawnRegister is left null, FSequencer falls back to FNullMovieSceneSpawnRegister
 * whose CanSpawnObject returns false and CreateNewSpawnableType returns NotSupported, breaking
 * Sequencer->MakeNewSpawnable(...) and Spawnable evaluation.
 */
class FComposableCameraTestSpawnRegister final : public FLevelSequenceSpawnRegister
{
public:
	virtual TValueOrError<FNewSpawnable, FText> CreateNewSpawnableType(
		UObject& SourceObject,
		UMovieScene& OwnerMovieScene,
		UActorFactory* ActorFactory = nullptr) override
	{
		for (const TSharedRef<IMovieSceneObjectSpawner>& Spawner : MovieSceneObjectSpawners)
		{
			TValueOrError<FNewSpawnable, FText> Result =
				Spawner->CreateNewSpawnableType(SourceObject, OwnerMovieScene, ActorFactory);
			if (Result.IsValid())
			{
				return Result;
			}
		}

		const FName TemplateName = MakeUniqueObjectName(&OwnerMovieScene, UObject::StaticClass(), SourceObject.GetFName());
		if (AActor* Actor = Cast<AActor>(&SourceObject))
		{
			const bool bWasTransactional = Actor->HasAnyFlags(RF_Transactional);
			if (!bWasTransactional)
			{
				Actor->SetFlags(RF_Transactional);
			}

			AActor* SpawnedTemplate = Cast<AActor>(
				StaticDuplicateObject(Actor, &OwnerMovieScene, TemplateName, RF_AllFlags));
			if (!bWasTransactional)
			{
				Actor->ClearFlags(RF_Transactional);
			}
			if (SpawnedTemplate)
			{
				SpawnedTemplate->DetachFromActor(FDetachmentTransformRules(EDetachmentRule::KeepRelative, false));
				SpawnedTemplate->bIsEditorPreviewActor = false;
				return MakeValue(FNewSpawnable(SpawnedTemplate, Actor->GetActorLabel()));
			}
		}
		else if (UClass* InClass = Cast<UClass>(&SourceObject); InClass && InClass->IsChildOf(AActor::StaticClass()))
		{
			UObject* ObjectTemplate = NewObject<UObject>(&OwnerMovieScene, InClass, TemplateName, RF_Transactional);
			return MakeValue(FNewSpawnable(ObjectTemplate, FName::NameToDisplayString(InClass->GetName(), false)));
		}

		return MakeError(FText::FromString(TEXT("Unable to create spawnable template in test fixture.")));
	}
};

inline TSharedRef<FMovieSceneSpawnRegister> MakeComposableCameraTestSpawnRegister()
{
	FModuleManager::Get().LoadModulePtr<IModuleInterface>(TEXT("LevelSequenceEditor"));
	return MakeShared<FComposableCameraTestSpawnRegister>();
}

#endif // WITH_DEV_AUTOMATION_TESTS
