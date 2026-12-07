// Copyright 2026 Sulley. All Rights Reserved.
#include "Sequencer/ComposableCameraShotAuthoring.h"

#include "ISequencer.h"
#include "MovieScene.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "MovieSceneSequence.h"
#include "MovieSceneSpawnableAnnotation.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Sections/MovieSceneSpawnSection.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "Tracks/MovieSceneSpawnTrack.h"

namespace ComposableCameraSystem::ShotAuthoring
{
bool ResolveSubjectBinding(ISequencer& Sequencer, AActor* Actor, bool bCreatePossessable,
	FMovieSceneObjectBindingID& Binding, FString& Reason)
{
	Binding = FMovieSceneObjectBindingID();
	if (!Actor) { Reason = TEXT("Choose a valid subject actor."); return false; }
	if (const auto Annotation = FMovieSceneSpawnableAnnotation::Find(Actor); Annotation.IsSet())
	{
		for (const TWeakObjectPtr<UObject> Object : Sequencer.FindBoundObjects(Annotation->ObjectBindingID, Annotation->SequenceID))
		{
			if (Object.Get() == Actor)
			{
				Binding = UE::MovieScene::FRelativeObjectBindingID(Sequencer.GetFocusedTemplateID(),
					Annotation->SequenceID, Annotation->ObjectBindingID, Sequencer);
				return true;
			}
		}
		Reason = TEXT("This subject is spawned by another Sequence player. Open its owning sequence or choose a level actor.");
		return false;
	}
	FGuid Guid = Sequencer.FindObjectId(*Actor, Sequencer.GetFocusedTemplateID());
	if (!Guid.IsValid())
	{
		const UMovieSceneSequence* Sequence = Sequencer.GetFocusedMovieSceneSequence();
		if (!Sequence || !Sequence->CanPossessObject(*Actor, Sequencer.GetPlaybackContext()))
		{ Reason = TEXT("This sequence cannot bind the selected subject."); return false; }
		if (!bCreatePossessable) return true;
		Guid = Sequencer.GetHandleToObject(Actor, true);
	}
	if (!Guid.IsValid()) { Reason = TEXT("Could not create the subject binding."); return false; }
	Binding = UE::MovieScene::FRelativeObjectBindingID(Guid);
	return true;
}

bool CanCreateRange(const UMovieScene& MovieScene, const FGuid& CameraBinding,
	const TRange<FFrameNumber>& Range, FString& Reason)
{
	if (MovieScene.IsReadOnly() || Range.IsEmpty() || !Range.HasLowerBound() || !Range.HasUpperBound())
	{
		Reason = TEXT("Sequence is read-only or the requested range is invalid.");
		return false;
	}
	if (const UMovieSceneCameraCutTrack* Cuts = Cast<UMovieSceneCameraCutTrack>(MovieScene.GetCameraCutTrack()))
	{
		const FMovieSceneObjectBindingID LocalBinding = UE::MovieScene::FRelativeObjectBindingID(CameraBinding);
		for (const UMovieSceneSection* Section : Cuts->GetAllSections())
		{
			if (!Section || !Section->IsActive() || TRange<FFrameNumber>::Intersection(Section->GetRange(), Range).IsEmpty()) continue;
			const UMovieSceneCameraCutSection* Cut = Cast<UMovieSceneCameraCutSection>(Section);
			if (!Cut || !CameraBinding.IsValid() || Cut->GetCameraBindingID() != LocalBinding || !Cut->GetRange().Contains(Range))
			{
				Reason = TEXT("Camera Cuts already occupy this range. Move the playhead to a gap or use the current camera inside its existing cut.");
				return false;
			}
		}
	}
	if (CameraBinding.IsValid())
	{
		for (const FMovieSceneBinding& Binding : MovieScene.GetBindings())
		{
			if (Binding.GetObjectGuid() != CameraBinding) continue;
			for (const UMovieSceneTrack* Track : Binding.GetTracks())
			{
				if (!Track || !Track->IsA<UMovieSceneComposableCameraInstanceTrack>()) continue;
				for (const UMovieSceneSection* Section : Track->GetAllSections())
				{
					if (Section && !TRange<FFrameNumber>::Intersection(Section->GetRange(), Range).IsEmpty())
					{
						Reason = TEXT("The Camera Instance Track already has a clip in this range. Move the playhead after it.");
						return false;
					}
				}
			}
		}
	}
	return true;
}

bool EnsureCameraSpawnRange(UMovieScene& Scene, const FGuid& CameraGuid, const TRange<FFrameNumber>& Range)
{
	if (Scene.IsReadOnly() || !CameraGuid.IsValid() || Range.IsEmpty() || !Range.HasLowerBound() || !Range.HasUpperBound()) return false;
	UMovieSceneSpawnTrack* Spawn = Scene.FindTrack<UMovieSceneSpawnTrack>(CameraGuid);
	if (!Spawn && !Scene.FindSpawnable(CameraGuid)) return true; // Ordinary Possessable.
	if (!Spawn) Spawn = Scene.AddTrack<UMovieSceneSpawnTrack>(CameraGuid);
	if (!Spawn) return false;
	int32 Priority = 0;
	for (const UMovieSceneSection* Existing : Spawn->GetAllSections())
	{
		Priority = FMath::Max(Priority, Existing->GetOverlapPriority());
		const auto* Section = Cast<UMovieSceneSpawnSection>(Existing);
		if (!Section || !Section->IsActive() || !Section->GetRange().Contains(Range)) continue;
		const auto& Channel = Section->GetChannel();
		bool Value = false;
		Channel.Evaluate(Range.GetLowerBoundValue(), Value);
		if (!Value) continue;
		bool bStaysTrue = true;
		for (int32 Index = 0; Index < Channel.GetTimes().Num(); ++Index)
			if (Range.Contains(Channel.GetTimes()[Index]) && !Channel.GetValues()[Index]) { bStaysTrue = false; break; }
		if (bStaysTrue && Spawn->GetAllSections().Num() == 1) return true;
	}
	if (Priority == MAX_int32) return false;
	Spawn->Modify(); Spawn->SetObjectId(CameraGuid);
	auto* Section = Cast<UMovieSceneSpawnSection>(Spawn->CreateNewSection());
	if (!Section) return false;
	Section->SetRange(Range); Section->SetRowIndex(0); Section->SetOverlapPriority(Priority + 1);
	Section->GetChannel().SetDefault(true); Spawn->AddSection(*Section);
	return true;
}
}
