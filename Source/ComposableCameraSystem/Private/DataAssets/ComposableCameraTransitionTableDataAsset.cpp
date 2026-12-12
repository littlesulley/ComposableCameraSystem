// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Misc/PackageName.h"
#include "Transitions/ComposableCameraTransitionBase.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#include "DataAssets/ComposableCameraAssetValidation.h"
#endif

#define LOCTEXT_NAMESPACE "ComposableCameraTransitionTableDataAsset"

namespace
{
	bool MatchesTypeAssetSlot(
		const TSoftObjectPtr<UComposableCameraTypeAsset>& Slot,
		const UComposableCameraTypeAsset* Candidate)
	{
		if (!Candidate || Slot.IsNull())
		{
			return false;
		}
		if (Slot.Get() == Candidate)
		{
			return true;
		}
		return Slot.ToSoftObjectPath() == FSoftObjectPath(Candidate);
	}
	int32 ScoreEndpointMatch(
		bool bMatchAny,
		const TSoftObjectPtr<UComposableCameraTypeAsset>& TypeSlot,
		const FGameplayTagQuery& TagQuery,
		const UComposableCameraTypeAsset* Candidate)
	{
		if (bMatchAny)
		{
			return 1;
		}
		if (!TypeSlot.IsNull())
		{
			if (!MatchesTypeAssetSlot(TypeSlot, Candidate))
			{
				return 0;
			}
			if (!TagQuery.IsEmpty())
			{
				return TagQuery.Matches(Candidate->CameraTags) ? 4 : 0;
			}
			return 3;
		}
		if (!TagQuery.IsEmpty())
		{
			return (Candidate && TagQuery.Matches(Candidate->CameraTags)) ? 2 : 0;
		}
		return 0;
	}

	FString FormatEndpointLabel(
		bool bMatchAny,
		const TSoftObjectPtr<UComposableCameraTypeAsset>& TypeSlot,
		const FGameplayTagQuery& TagQuery)
	{
		if (bMatchAny)
		{
			return TEXT("*");
		}
		if (!TypeSlot.IsNull())
		{
			const FString AssetShort = FPackageName::GetShortName(TypeSlot.GetAssetName());
			return TagQuery.IsEmpty() ? AssetShort : FString::Printf(TEXT("%s[+Tags]"), *AssetShort);
		}
		if (!TagQuery.IsEmpty())
		{
			const FString Desc = TagQuery.GetDescription();
			return Desc.IsEmpty() ? TEXT("[TagQuery]") : FString::Printf(TEXT("[Tags: %s]"), *Desc);
		}
		return TEXT("(None)");
	}
}

// ------------------------------------------------------------
// FComposableCameraTransitionTableEntry
// ------------------------------------------------------------

UComposableCameraTransitionBase* FComposableCameraTransitionTableEntry::ResolveEntryTransition() const
{
	if (Transition)
	{
		return Transition.Get();
	}
	if (!TransitionPreset.IsNull())
	{
		UComposableCameraTransitionDataAsset* Preset = TransitionPreset.Get();
		if (!Preset)
		{
			Preset = TransitionPreset.LoadSynchronous();
		}
		if (Preset)
		{
			return Preset->Transition.Get();
		}
	}
	return nullptr;
}

void FComposableCameraTransitionTableEntry::UpdateDisplayTitle()
{
	const bool bMissingSource = !bMatchAnySource && SourceTypeAsset.IsNull() && SourceTagQuery.IsEmpty();
	const bool bMissingTarget = !bMatchAnyTarget && TargetTypeAsset.IsNull() && TargetTagQuery.IsEmpty();

	const FString SourceName = FormatEndpointLabel(bMatchAnySource, SourceTypeAsset, SourceTagQuery);
	const FString TargetName = FormatEndpointLabel(bMatchAnyTarget, TargetTypeAsset, TargetTagQuery);

	const TCHAR* Arrow = bBidirectional ? TEXT("<->") : TEXT("->");

	if (bMissingSource && bMissingTarget)
	{
		DisplayTitle = FString::Printf(TEXT("%s %s %s  [Source and Target are both required]"), *SourceName, Arrow, *TargetName);
	}
	else if (bMissingSource)
	{
		DisplayTitle = FString::Printf(TEXT("%s %s %s  [Missing Source. Entry will be ignored]"), *SourceName, Arrow, *TargetName);
	}
	else if (bMissingTarget)
	{
		DisplayTitle = FString::Printf(TEXT("%s %s %s  [Missing Target. Entry will be ignored]"), *SourceName, Arrow, *TargetName);
	}
	else
	{
		DisplayTitle = FString::Printf(TEXT("%s %s %s"), *SourceName, Arrow, *TargetName);
	}
}

// ------------------------------------------------------------
// UComposableCameraTransitionTableDataAsset
// ------------------------------------------------------------

void UComposableCameraTransitionTableDataAsset::PostLoad()
{
	Super::PostLoad();

	for (FComposableCameraTransitionTableEntry& Entry : Entries)
	{
		Entry.UpdateDisplayTitle();
	}
}

void UComposableCameraTransitionTableDataAsset::PreloadPresets()
{
	PreloadedPresets.Reset();
	for (const FComposableCameraTransitionTableEntry& Entry : Entries)
	{
		if (!Entry.Transition && !Entry.TransitionPreset.IsNull())
		{
			if (UComposableCameraTransitionDataAsset* Preset = Entry.TransitionPreset.LoadSynchronous())
			{
				PreloadedPresets.AddUnique(Preset);
			}
		}
	}
}

int32 UComposableCameraTransitionTableDataAsset::ScoreEntryForPair(
	const FComposableCameraTransitionTableEntry& Entry,
	const UComposableCameraTypeAsset* Source,
	const UComposableCameraTypeAsset* Target,
	bool* OutMatchedReverse)
{
	if (OutMatchedReverse)
	{
		*OutMatchedReverse = false;
	}

	int32 EntryScore = 0;
	{
		const int32 FwdSrc = ScoreEndpointMatch(Entry.bMatchAnySource, Entry.SourceTypeAsset, Entry.SourceTagQuery, Source);
		const int32 FwdDst = ScoreEndpointMatch(Entry.bMatchAnyTarget, Entry.TargetTypeAsset, Entry.TargetTagQuery, Target);
		if (FwdSrc > 0 && FwdDst > 0)
		{
			EntryScore = FwdSrc + FwdDst;
		}
	}
	if (Entry.bBidirectional)
	{
		const int32 RevSrc = ScoreEndpointMatch(Entry.bMatchAnyTarget, Entry.TargetTypeAsset, Entry.TargetTagQuery, Source);
		const int32 RevDst = ScoreEndpointMatch(Entry.bMatchAnySource, Entry.SourceTypeAsset, Entry.SourceTagQuery, Target);
		if (RevSrc > 0 && RevDst > 0)
		{
			const int32 RevScore = RevSrc + RevDst;
			if (RevScore > EntryScore)
			{
				EntryScore = RevScore;
				if (OutMatchedReverse)
				{
					*OutMatchedReverse = true;
				}
			}
		}
	}
	return EntryScore;
}

FComposableCameraTransitionPairEvaluation UComposableCameraTransitionTableDataAsset::EvaluatePairDetailed(
	const UComposableCameraTypeAsset* Source,
	const UComposableCameraTypeAsset* Target) const
{
	FComposableCameraTransitionPairEvaluation Result;
	if (!Source && !Target)
	{
		return Result;
	}

	struct FMatchedCandidate
	{
		int32 EntryIndex = INDEX_NONE;
		int32 Score = 0;
		bool bReverse = false;
		UComposableCameraTransitionBase* Transition = nullptr;
	};
	TArray<FMatchedCandidate, TInlineAllocator<8>> ValidCandidates;

	for (int32 EntryIdx = 0; EntryIdx < Entries.Num(); ++EntryIdx)
	{
		const FComposableCameraTransitionTableEntry& Entry = Entries[EntryIdx];
		bool bReverse = false;
		const int32 EntryScore = ScoreEntryForPair(Entry, Source, Target, &bReverse);
		if (EntryScore <= 0)
		{
			continue;
		}

		if (!Entry.Transition && Entry.TransitionPreset.IsNull())
		{
			Result.SkippedEmptyTransitionEntryIndices.Add(EntryIdx);
			continue;
		}

		UComposableCameraTransitionBase* Resolved = Entry.ResolveEntryTransition();
		if (!Resolved)
		{
			Result.SkippedEmptyTransitionEntryIndices.Add(EntryIdx);
			continue;
		}

		ValidCandidates.Add({ EntryIdx, EntryScore, bReverse, Resolved });
		if (EntryScore > Result.WinningScore)
		{
			Result.WinningScore = EntryScore;
			Result.WinningEntryIndex = EntryIdx;
			Result.bMatchedViaReverseDirection = bReverse;
			Result.ResolvedTransition = Resolved;
			Result.ResolutionSource = EComposableCameraTransitionResolutionSource::ExplicitTableEntry;
		}
	}

	if (Result.WinningEntryIndex != INDEX_NONE)
	{
		for (const FMatchedCandidate& Cand : ValidCandidates)
		{
			if (Cand.EntryIndex != Result.WinningEntryIndex && Cand.Score == Result.WinningScore)
			{
				Result.ShadowedEqualScoreEntryIndices.Add(Cand.EntryIndex);
			}
		}
		return Result;
	}

	if (Source && Source->ExitTransition)
	{
		Result.ResolvedTransition = Source->ExitTransition.Get();
		Result.ResolutionSource = EComposableCameraTransitionResolutionSource::SourceExitFallback;
		return Result;
	}
	if (Target && Target->EnterTransition)
	{
		Result.ResolvedTransition = Target->EnterTransition.Get();
		Result.ResolutionSource = EComposableCameraTransitionResolutionSource::TargetEnterFallback;
		return Result;
	}

	Result.ResolutionSource = EComposableCameraTransitionResolutionSource::HardCut;
	return Result;
}

UComposableCameraTransitionBase* UComposableCameraTransitionTableDataAsset::FindTransition(
	const UComposableCameraTypeAsset* Source,
	const UComposableCameraTypeAsset* Target) const
{
	if (!Source && !Target)
	{
		return nullptr;
	}

	UComposableCameraTransitionBase* BestTransition = nullptr;
	int32 BestScore = 0;

	for (const FComposableCameraTransitionTableEntry& Entry : Entries)
	{
		if (!Entry.Transition && Entry.TransitionPreset.IsNull())
		{
			continue;
		}

		const int32 EntryScore = ScoreEntryForPair(Entry, Source, Target);
		if (EntryScore <= BestScore)
		{
			continue;
		}

		UComposableCameraTransitionBase* Resolved = Entry.ResolveEntryTransition();
		if (!Resolved)
		{
			continue;
		}

		// Exact+Tag pair match (Score == 8) is maximal and returns immediately.
		if (EntryScore >= 8)
		{
			return Resolved;
		}

		BestScore = EntryScore;
		BestTransition = Resolved;
	}

	return BestTransition;
}

#if WITH_EDITOR
void UComposableCameraTransitionTableDataAsset::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	for (FComposableCameraTransitionTableEntry& Entry : Entries)
	{
		Entry.UpdateDisplayTitle();
	}
}

EDataValidationResult UComposableCameraTransitionTableDataAsset::IsDataValid(FDataValidationContext& Context) const
{
	EDataValidationResult Result = Super::IsDataValid(Context);
	const uint32 InitialErrors = Context.GetNumErrors();
	if (Result == EDataValidationResult::NotValidated)
	{
		Result = EDataValidationResult::Valid;
	}

	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		const FComposableCameraTransitionTableEntry& Entry = Entries[Index];

		if (!Entry.bMatchAnySource && Entry.SourceTypeAsset.IsNull() && Entry.SourceTagQuery.IsEmpty())
		{
			Context.AddError(FText::Format(
				LOCTEXT("MissingSource",
					"Entry [{0}] has no Source Type Asset or SourceTagQuery. Set a Source Type Asset, author SourceTagQuery, or enable bMatchAnySource."),
				FText::AsNumber(Index)));
			Result = EDataValidationResult::Invalid;
		}

		if (!Entry.bMatchAnyTarget && Entry.TargetTypeAsset.IsNull() && Entry.TargetTagQuery.IsEmpty())
		{
			Context.AddError(FText::Format(
				LOCTEXT("MissingTarget",
					"Entry [{0}] has no Target Type Asset or TargetTagQuery. Set a Target Type Asset, author TargetTagQuery, or enable bMatchAnyTarget."),
				FText::AsNumber(Index)));
			Result = EDataValidationResult::Invalid;
		}
		if (!Entry.bMatchAnySource && !Entry.SourceTypeAsset.IsNull())
		{
			ComposableCameraAssetValidation::ValidateSoftAsset(Entry.SourceTypeAsset.ToSoftObjectPath(),
				UComposableCameraTypeAsset::StaticClass(), Context, FString::Printf(TEXT("Entries[%d].SourceTypeAsset"), Index));
		}
		if (!Entry.bMatchAnyTarget && !Entry.TargetTypeAsset.IsNull())
		{
			ComposableCameraAssetValidation::ValidateSoftAsset(Entry.TargetTypeAsset.ToSoftObjectPath(),
				UComposableCameraTypeAsset::StaticClass(), Context, FString::Printf(TEXT("Entries[%d].TargetTypeAsset"), Index));
		}
		if (!Entry.TransitionPreset.IsNull())
		{
			ComposableCameraAssetValidation::ValidateSoftAsset(Entry.TransitionPreset.ToSoftObjectPath(),
				UComposableCameraTransitionDataAsset::StaticClass(), Context, FString::Printf(TEXT("Entries[%d].TransitionPreset"), Index));
		}

		if (!Entry.Transition && Entry.TransitionPreset.IsNull())
		{
			Context.AddWarning(FText::Format(
				LOCTEXT("MissingTransition",
					"Entry [{0}] has neither inline Transition nor TransitionPreset. This entry will be skipped at runtime."),
				FText::AsNumber(Index)));
		}
	}

	return Context.GetNumErrors() > InitialErrors ? EDataValidationResult::Invalid : Result;
}
#endif

#undef LOCTEXT_NAMESPACE
