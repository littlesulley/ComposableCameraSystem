// Copyright 2026 Sulley. All Rights Reserved.
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "Misc/ScopeExit.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene.h"
#include "MovieSceneCommonHelpers.h"
#include "MovieScene/MovieSceneComposableCameraInstanceParameterTrack.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "UObject/LinkerLoad.h"
#include "UObject/UnrealType.h"

bool UMovieSceneComposableCameraInstanceTrack::IsInMovieScene() const
{
	const UMovieScene* Scene = GetTypedOuter<UMovieScene>();
	if (!Scene) return false;
	if (Scene->GetTracks().Contains(this)) return true;
	for (const FMovieSceneBinding& Binding : Scene->GetBindings())
		if (Binding.GetTracks().Contains(this)) return true;
	return false;
}
UMovieSceneComposableCameraInstanceTrack* UMovieSceneComposableCameraInstanceTrack::Find(UMovieScene* Scene, FGuid Binding)
{
	const FMovieSceneBinding* Object = Scene ? Scene->FindBinding(Binding) : nullptr;
	if (Object) for (UMovieSceneTrack* Track : Object->GetTracks())
		if (auto* InstanceTrack = Cast<UMovieSceneComposableCameraInstanceTrack>(Track)) return InstanceTrack;
	return nullptr;
}
UMovieSceneComposableCameraInstanceTrack* UMovieSceneComposableCameraInstanceTrack::FindForSection(const UMovieSceneSection& Section)
{
	if (auto* Track = Section.GetTypedOuter<UMovieSceneComposableCameraInstanceTrack>()) return Track;
	const auto* Track = Section.GetTypedOuter<UMovieSceneTrack>();
	return Track ? Find(Track->GetTypedOuter<UMovieScene>(), Track->FindObjectBindingGuid()) : nullptr;
}
UMovieSceneComposableCameraInstanceSection* UMovieSceneComposableCameraInstanceTrack::FindActiveSection(const UMovieSceneTrack& Track, FFrameTime Time)
{
	UMovieSceneComposableCameraInstanceSection* Result = nullptr;
	for (UMovieSceneSection* Section : Track.GetAllSections())
	{
		auto* Candidate = Cast<UMovieSceneComposableCameraInstanceSection>(Section);
		if (!Candidate || !Candidate->IsActive() || !Candidate->GetRange().Contains(Time.FloorToFrame())) continue;
		const FFrameNumber Start = Candidate->HasStartFrame() ? Candidate->GetInclusiveStartFrame() : FFrameNumber(MIN_int32);
		if (!Result || Start >= (Result->HasStartFrame() ? Result->GetInclusiveStartFrame() : FFrameNumber(MIN_int32))) Result = Candidate;
	}
	return Result;
}
void UMovieSceneComposableCameraInstanceTrack::EvaluateParameters(FFrameTime Time, TArrayView<const FComposableCameraInstanceField> Fields) const
{
	// Keep prototype channels readable. New parameter lanes take precedence per field.
	if (const auto* Section = FindActiveSection(*this, Time)) Section->Evaluate(Time, Fields);
	const UMovieScene* Scene = GetTypedOuter<UMovieScene>();
	const FMovieSceneBinding* Binding = Scene ? Scene->FindBinding(FindObjectBindingGuid()) : nullptr;
	if (Binding) for (const UMovieSceneTrack* Track : Binding->GetTracks())
		if (const auto* Parameter = Cast<UMovieSceneComposableCameraInstanceParameterTrack>(Track); Parameter && !Track->IsEvalDisabled())
			if (const auto* Section = FindActiveSection(*Track, Time))
				if (const auto* Field = Fields.FindByPredicate([&](const auto& Value) { return Value.Path == Parameter->Input; }))
					Section->Evaluate(Time, MakeArrayView(Field, 1));
}

UMovieSceneComposableCameraInstanceTrack::UMovieSceneComposableCameraInstanceTrack(const FObjectInitializer& Initializer)
	: Super(Initializer)
{
	Instance = CreateDefaultSubobject<UComposableCameraInstanceData>(TEXT("CameraInstance"));
	EvalOptions.bEvaluateInPreroll = false;
	EvalOptions.bEvaluateInPostroll = false;
#if WITH_EDITORONLY_DATA
	TrackTint = FColor(64, 160, 192, 65);
#endif
}

void UMovieSceneComposableCameraInstanceTrack::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITOR
	if (HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject) || !IsInGameThread())
	{
		return;
	}
	if (UMovieScene* Scene = GetTypedOuter<UMovieScene>())
	{
		RepairConsolidatedMigratedCameraCuts(*Scene);
	}
#endif
}

bool UMovieSceneComposableCameraInstanceTrack::RepairConsolidatedMigratedCameraCuts(UMovieScene& Scene)
{
#if !WITH_EDITOR
	(void)Scene;
	return false;
#else
	if (!IsInGameThread()
		|| Scene.HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject)
		|| Scene.IsReadOnly())
	{
		return false;
	}

	auto EnsurePreloadedAndPostLoaded = [](UObject* Obj) -> bool
	{
		if (!Obj)
		{
			return false;
		}
		if (Obj->HasAnyFlags(RF_NeedLoad))
		{
			if (FLinkerLoad* Linker = Obj->GetLinker())
			{
				Linker->Preload(Obj);
			}
		}
		if (Obj->HasAnyFlags(RF_NeedLoad))
		{
			return false;
		}
		Obj->ConditionalPostLoad();
		return true;
	};

	static TSet<const UMovieScene*> ActiveSceneRepairs;
	if (ActiveSceneRepairs.Contains(&Scene))
	{
		return false;
	}
	ActiveSceneRepairs.Add(&Scene);
	ON_SCOPE_EXIT
	{
		ActiveSceneRepairs.Remove(&Scene);
	};

	if (!EnsurePreloadedAndPostLoaded(&Scene))
	{
		return false;
	}

	auto* Cuts = Cast<UMovieSceneCameraCutTrack>(Scene.GetCameraCutTrack());
	if (!Cuts || !EnsurePreloadedAndPostLoaded(Cuts))
	{
		return false;
	}

	const TArray<UMovieSceneSection*> CutSectionsSnapshot = Cuts->GetAllSections();
	TSet<FMovieSceneObjectBindingID> ReferencedCutBindings;
	for (UMovieSceneSection* BaseSec : CutSectionsSnapshot)
	{
		if (!BaseSec)
		{
			continue;
		}
		if (!EnsurePreloadedAndPostLoaded(BaseSec))
		{
			return false;
		}
		if (const auto* CutSec = Cast<UMovieSceneCameraCutSection>(BaseSec); CutSec && CutSec->IsActive())
		{
			ReferencedCutBindings.Add(CutSec->GetCameraBindingID());
		}
	}

	bool bPreloadFailed = false;
	TArray<UMovieSceneComposableCameraInstanceTrack*> AllInstanceTracks;
	auto CollectTrack = [&AllInstanceTracks, &EnsurePreloadedAndPostLoaded, &bPreloadFailed](UMovieSceneTrack* Track)
	{
		if (bPreloadFailed)
		{
			return;
		}
		if (auto* InstanceTrack = Cast<UMovieSceneComposableCameraInstanceTrack>(Track))
		{
			if (!EnsurePreloadedAndPostLoaded(InstanceTrack))
			{
				bPreloadFailed = true;
				return;
			}
			for (UMovieSceneSection* Sec : InstanceTrack->GetAllSections())
			{
				if (Sec && !EnsurePreloadedAndPostLoaded(Sec))
				{
					bPreloadFailed = true;
					return;
				}
			}
			AllInstanceTracks.Add(InstanceTrack);
		}
	};
	for (UMovieSceneTrack* Track : Scene.GetTracks())
	{
		CollectTrack(Track);
	}
	for (const FMovieSceneBinding& Binding : static_cast<const UMovieScene&>(Scene).GetBindings())
	{
		for (UMovieSceneTrack* Track : Binding.GetTracks())
		{
			CollectTrack(Track);
		}
	}

	if (bPreloadFailed || AllInstanceTracks.Num() < 2)
	{
		return false;
	}

	const bool bDeterministicCook = IsRunningCookCommandlet();
	const FGuid SceneSeedSignature = Scene.GetSignature();
	const FGuid CutsSeedSignature = Cuts->GetSignature();
	uint32 DeterministicSerial = 1u;
	auto ApplyDeterministicSignatureIfCooking = [bDeterministicCook](UMovieSceneSignedObject* SignedObj, const FGuid& Seed, uint32 SaltA, uint32 SaltB)
	{
		if (!bDeterministicCook || !SignedObj)
		{
			return;
		}
		static FStructProperty* SignatureProp = FindFProperty<FStructProperty>(
			UMovieSceneSignedObject::StaticClass(), TEXT("Signature"));
		if (SignatureProp)
		{
			const FGuid SaltGuid(SaltA, SaltB, 0xCC510001u, 0xCC520002u);
			*SignatureProp->ContainerPtrToValuePtr<FGuid>(SignedObj) = FGuid::Combine(Seed, SaltGuid);
		}
	};

	auto GetSingleFiniteUnmanagedSection = [](UMovieSceneComposableCameraInstanceTrack* Track) -> UMovieSceneSection*
	{
		if (!Track || Track->IsEvalDisabled() || Track->ManagedCut != nullptr || !Track->OutputBinding.IsValid() || Track->GetAllSections().Num() != 1)
		{
			return nullptr;
		}
		UMovieSceneSection* Sec = Track->GetAllSections()[0];
		if (!Sec || !Sec->IsActive() || Sec->IsLocked())
		{
			return nullptr;
		}
		const TRange<FFrameNumber> Range = Sec->GetRange();
		return (!Range.IsEmpty() && Range.HasLowerBound() && Range.HasUpperBound()) ? Sec : nullptr;
	};

	struct FRepairSlice
	{
		UMovieSceneComposableCameraInstanceTrack* Track = nullptr;
		TRange<FFrameNumber> Range;
		int32 TrackOrder = 0;
	};

	auto SetRemainderRange = [](UMovieSceneCameraCutSection& Section, const TRange<FFrameNumber>& Remainder, const TRange<FFrameNumber>& OriginalOuterRange)
	{
		Section.SetRange(Remainder);
		if (Remainder.GetLowerBound() != OriginalOuterRange.GetLowerBound())
		{
			Section.Easing.AutoEaseInDuration = 0;
			Section.Easing.bManualEaseIn = false;
			Section.Easing.ManualEaseInDuration = 0;
		}
		if (Remainder.GetUpperBound() != OriginalOuterRange.GetUpperBound())
		{
			Section.Easing.AutoEaseOutDuration = 0;
			Section.Easing.bManualEaseOut = false;
			Section.Easing.ManualEaseOutDuration = 0;
		}
	};

	bool bAnyRepaired = false;
	const bool bAutoArrange = Cuts->IsAutoManagingSections();

	for (UMovieSceneSection* BaseSec : CutSectionsSnapshot)
	{
		auto* ConsolidatedCut = Cast<UMovieSceneCameraCutSection>(BaseSec);
		if (!ConsolidatedCut || !ConsolidatedCut->IsActive() || ConsolidatedCut->IsLocked() || !Cuts->HasSection(*ConsolidatedCut))
		{
			continue;
		}
		const TRange<FFrameNumber> ConsolidatedRange = ConsolidatedCut->GetRange();
		if (ConsolidatedRange.IsEmpty() || !ConsolidatedRange.HasLowerBound() || !ConsolidatedRange.HasUpperBound())
		{
			continue;
		}

		UMovieSceneComposableCameraInstanceTrack* PrimaryTrack = nullptr;
		TRange<FFrameNumber> PrimaryRange;
		int32 PrimaryOrder = INDEX_NONE;
		for (int32 Idx = 0; Idx < AllInstanceTracks.Num(); ++Idx)
		{
			UMovieSceneComposableCameraInstanceTrack* Candidate = AllInstanceTracks[Idx];
			if (Candidate->OutputBinding != ConsolidatedCut->GetCameraBindingID())
			{
				continue;
			}
			if (UMovieSceneSection* Sec = GetSingleFiniteUnmanagedSection(Candidate))
			{
				if (ConsolidatedRange != Sec->GetRange() && ConsolidatedRange.Contains(Sec->GetRange()))
				{
					PrimaryTrack = Candidate;
					PrimaryRange = Sec->GetRange();
					PrimaryOrder = Idx;
					break;
				}
			}
		}
		if (!PrimaryTrack)
		{
			continue;
		}

		TArray<FRepairSlice> Slices;
		Slices.Add({ PrimaryTrack, PrimaryRange, PrimaryOrder });
		for (int32 Idx = 0; Idx < AllInstanceTracks.Num(); ++Idx)
		{
			UMovieSceneComposableCameraInstanceTrack* Candidate = AllInstanceTracks[Idx];
			if (Candidate == PrimaryTrack || ReferencedCutBindings.Contains(Candidate->OutputBinding))
			{
				continue;
			}
			if (UMovieSceneSection* Sec = GetSingleFiniteUnmanagedSection(Candidate))
			{
				if (ConsolidatedRange.Contains(Sec->GetRange()))
				{
					Slices.Add({ Candidate, Sec->GetRange(), Idx });
				}
			}
		}
		if (Slices.Num() < 2)
		{
			continue;
		}

		Slices.Sort([](const FRepairSlice& A, const FRepairSlice& B)
		{
			const FFrameNumber StartA = A.Range.GetLowerBoundValue();
			const FFrameNumber StartB = B.Range.GetLowerBoundValue();
			return StartA != StartB ? StartA < StartB : A.TrackOrder < B.TrackOrder;
		});

		bool bHasOverlappingSlices = false;
		for (int32 SliceIdx = 1; SliceIdx < Slices.Num(); ++SliceIdx)
		{
			if (Slices[SliceIdx - 1].Range.Overlaps(Slices[SliceIdx].Range))
			{
				bHasOverlappingSlices = true;
				break;
			}
		}
		if (bHasOverlappingSlices)
		{
			continue;
		}

		if (!bAnyRepaired)
		{
			Cuts->SetIsAutoManagingSections(false);
			bAnyRepaired = true;
		}

		TArray<UMovieSceneCameraCutSection*> RemainingFragments;
		RemainingFragments.Add(ConsolidatedCut);

		for (const FRepairSlice& Slice : Slices)
		{
			TArray<UMovieSceneCameraCutSection*> NextFragments;
			for (UMovieSceneCameraCutSection* Frag : RemainingFragments)
			{
				if (!Frag->GetRange().Overlaps(Slice.Range))
				{
					NextFragments.Add(Frag);
					continue;
				}
				const TArray<TRange<FFrameNumber>> Remainders = TRange<FFrameNumber>::Difference(Frag->GetRange(), Slice.Range);
				if (Remainders.IsEmpty())
				{
					Cuts->RemoveSection(*Frag);
					continue;
				}
				UMovieSceneCameraCutSection* Right = (Remainders.Num() == 2)
					? DuplicateObject<UMovieSceneCameraCutSection>(Frag, Cuts)
					: nullptr;
				SetRemainderRange(*Frag, Remainders[0], ConsolidatedRange);
				ApplyDeterministicSignatureIfCooking(Frag, CutsSeedSignature, 0x1000u, DeterministicSerial++);
				NextFragments.Add(Frag);
				if (Right)
				{
					SetRemainderRange(*Right, Remainders[1], ConsolidatedRange);
					Cuts->AddSection(*Right);
					ApplyDeterministicSignatureIfCooking(Right, CutsSeedSignature, 0x2000u, DeterministicSerial++);
					NextFragments.Add(Right);
				}
			}
			RemainingFragments = MoveTemp(NextFragments);

			auto* NewCut = CastChecked<UMovieSceneCameraCutSection>(Cuts->CreateNewSection());
			NewCut->SetRange(Slice.Range);
			NewCut->SetCameraBindingID(Slice.Track->OutputBinding);
			Cuts->AddSection(*NewCut);
			ApplyDeterministicSignatureIfCooking(
				NewCut,
				FGuid::Combine(CutsSeedSignature, Slice.Track->GetSignature()),
				static_cast<uint32>(Slice.Range.GetLowerBoundValue().Value),
				static_cast<uint32>(Slice.Range.GetUpperBoundValue().Value));
			const FGuid TrackSeedSignature = Slice.Track->GetSignature();
			Slice.Track->ManagedCut = NewCut;
			Slice.Track->MarkAsChanged();
			ApplyDeterministicSignatureIfCooking(Slice.Track, TrackSeedSignature, 0x3000u, DeterministicSerial++);
			ReferencedCutBindings.Add(Slice.Track->OutputBinding);
		}
	}

	if (bAnyRepaired)
	{
		TArray<UMovieSceneSection*> Sorted = Cuts->GetAllSections();
		MovieSceneHelpers::SortConsecutiveSections(Sorted);
		Cuts->RemoveAllAnimationData();
		for (UMovieSceneSection* Sec : Sorted)
		{
			Cuts->AddSection(*Sec);
		}
		Cuts->SetIsAutoManagingSections(bAutoArrange);
		Cuts->MarkAsChanged();
		Scene.MarkAsChanged();
		ApplyDeterministicSignatureIfCooking(Cuts, CutsSeedSignature, 0x4000u, DeterministicSerial++);
		ApplyDeterministicSignatureIfCooking(&Scene, SceneSeedSignature, 0x5000u, DeterministicSerial++);
	}
	return bAnyRepaired;
#endif
}

void UMovieSceneComposableCameraInstanceTrack::AddSection(UMovieSceneSection& Section)
{
	if (SupportsType(Section.GetClass())) Sections.AddUnique(&Section);
}
bool UMovieSceneComposableCameraInstanceTrack::SupportsType(TSubclassOf<UMovieSceneSection> SectionClass) const
{
	return SectionClass == UMovieSceneComposableCameraInstanceSection::StaticClass();
}
UMovieSceneSection* UMovieSceneComposableCameraInstanceTrack::CreateNewSection()
{
	auto* Section = NewObject<UMovieSceneComposableCameraInstanceSection>(this, NAME_None, RF_Transactional);
	if (const UMovieScene* Scene = GetTypedOuter<UMovieScene>())
		Section->SetRange(TRange<FFrameNumber>(0, (5.0 * Scene->GetTickResolution()).FloorToFrame()));
	return Section;
}
const TArray<UMovieSceneSection*>& UMovieSceneComposableCameraInstanceTrack::GetAllSections() const { return Sections; }
bool UMovieSceneComposableCameraInstanceTrack::HasSection(const UMovieSceneSection& Section) const { return Sections.Contains(&Section); }
bool UMovieSceneComposableCameraInstanceTrack::IsEmpty() const { return Sections.IsEmpty(); }
void UMovieSceneComposableCameraInstanceTrack::RemoveSection(UMovieSceneSection& Section) { Sections.Remove(&Section); }
void UMovieSceneComposableCameraInstanceTrack::RemoveSectionAt(int32 Index) { Sections.RemoveAt(Index); }
void UMovieSceneComposableCameraInstanceTrack::RemoveAllAnimationData() { Sections.Reset(); }
#if WITH_EDITORONLY_DATA
FText UMovieSceneComposableCameraInstanceTrack::GetDefaultDisplayName() const { return NSLOCTEXT("ComposableCameraInstance", "Track", "Camera Instance"); }
#endif
