// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataAsset.h"
#include "GameplayTagContainer.h"

#if WITH_EDITOR
#include "Misc/DataValidation.h"
#endif

#include "ComposableCameraTransitionTableDataAsset.generated.h"

class UComposableCameraTransitionBase;
class UComposableCameraTransitionDataAsset;
class UComposableCameraTypeAsset;

/**
 * One entry in the transition routing table.
 *
 * Supports exact (Source -> Target) pairs, optional bidirectional matching (Source <-> Target),
 * explicit wildcard opt-ins (bMatchAnySource / bMatchAnyTarget), and reusable TransitionPreset data assets.
 * Exact matches always take precedence over wildcard matches.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraTransitionTableEntry
{
	GENERATED_BODY()

	/** When true, matches any source camera type (including initial activation with null source). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table")
	bool bMatchAnySource = false;

	/** Source camera type asset (optional when bMatchAnySource is true or SourceTagQuery is authored). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table", meta = (EditCondition = "!bMatchAnySource"))
	TSoftObjectPtr<UComposableCameraTypeAsset> SourceTypeAsset;

	/** Optional GameplayTag query matching Source->CameraTags (can be used standalone as a tag wildcard or combined with SourceTypeAsset). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table", meta = (EditCondition = "!bMatchAnySource"))
	FGameplayTagQuery SourceTagQuery;

	/** When true, matches any target camera type. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table")
	bool bMatchAnyTarget = false;

	/** Target camera type asset (optional when bMatchAnyTarget is true or TargetTagQuery is authored). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table", meta = (EditCondition = "!bMatchAnyTarget"))
	TSoftObjectPtr<UComposableCameraTypeAsset> TargetTypeAsset;

	/** Optional GameplayTag query matching Target->CameraTags (can be used standalone as a tag wildcard or combined with TargetTypeAsset). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table", meta = (EditCondition = "!bMatchAnyTarget"))
	FGameplayTagQuery TargetTagQuery;

	/** When true, this entry also matches the reverse direction (Target -> Source). */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table")
	bool bBidirectional = false;

	/** Inline transition instance to use (takes priority over TransitionPreset when non-null). */
	UPROPERTY(EditAnywhere, Instanced, Category = "Transition Table")
	TObjectPtr<UComposableCameraTransitionBase> Transition;

	/** Optional reusable transition preset asset used when inline Transition is null. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table")
	TSoftObjectPtr<UComposableCameraTransitionDataAsset> TransitionPreset;

	/** Computed display string for the array header (e.g. "ThirdPerson -> FirstPerson"). */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Transition Table")
	FString DisplayTitle;

	/** Rebuild DisplayTitle from current Source/Target. */
	void UpdateDisplayTitle();

	/** Resolve inline Transition or reusable TransitionPreset->Transition. */
	UComposableCameraTransitionBase* ResolveEntryTransition() const;
};

/** How a (Source, Target) camera pair resolved across the TransitionTable + asset fallback chain. */
UENUM(BlueprintType)
enum class EComposableCameraTransitionResolutionSource : uint8
{
	/** Matched an explicit rule in UComposableCameraTransitionTableDataAsset::Entries. */
	ExplicitTableEntry,
	/** No table rule matched; fell back to Source->ExitTransition. */
	SourceExitFallback,
	/** No table rule or Source->ExitTransition; fell back to Target->EnterTransition. */
	TargetEnterFallback,
	/** No transition matched anywhere; executes an immediate 0s hard cut. */
	HardCut
};

/**
 * Detailed evaluation & conflict diagnostic result for a single (Source, Target) camera pair.
 * Shared identically between runtime FindTransition() and the Editor's 2D Transition Matrix view.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraTransitionPairEvaluation
{
	UComposableCameraTransitionBase* ResolvedTransition = nullptr;
	EComposableCameraTransitionResolutionSource ResolutionSource = EComposableCameraTransitionResolutionSource::HardCut;
	int32 WinningEntryIndex = INDEX_NONE;
	int32 WinningScore = 0;
	bool bMatchedViaReverseDirection = false;

	/** Subsequent entries in declaration order that scored identically to WinningScore (silently shadowed!). */
	TArray<int32, TInlineAllocator<2>> ShadowedEqualScoreEntryIndices;

	/** Matching entries skipped because both inline Transition and TransitionPreset were unset. */
	TArray<int32, TInlineAllocator<2>> SkippedEmptyTransitionEntryIndices;

	bool HasConflictWarning() const
	{
		return !ShadowedEqualScoreEntryIndices.IsEmpty() || !SkippedEmptyTransitionEntryIndices.IsEmpty();
	}
};

/**
 * Data asset holding a transition routing table.
 *
 * Provides a centralized, project-level definition of which transition to use
 * when switching between camera type pairs. Referenced from
 * UComposableCameraProjectSettings::TransitionTable.
 *
 * Resolution order when switching from camera A to camera B:
 *
 *   1. Caller-supplied override (TransitionOverride parameter)
 *   2. Table lookup by (A, B) pair . This asset
 *   3. A's ExitTransition          . Source camera declares how to leave
 *   4. B's EnterTransition           . Target camera declares how to enter
 *   5. Hard cut (no transition)
 *
 * Steps 3 and 4 are per-camera-type-asset fields; step 2 is what this table
 * provides. Together they cover both project-wide gameplay routing and
 * per-camera self-contained transitions (puzzle, UI, cinematic cameras).
 *
 * @see UComposableCameraProjectSettings::TransitionTable
 * @see UComposableCameraTypeAsset::EnterTransition
 * @see UComposableCameraTypeAsset::ExitTransition
 */
UCLASS(BlueprintType, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraTransitionTableDataAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	/** The transition routing entries. Exact-match by (Source, Target) pair;
	 *  first matching entry in declaration order wins. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Transition Table",
		meta = (TitleProperty = "DisplayTitle"))
	TArray<FComposableCameraTransitionTableEntry> Entries;

	//~ Begin UObject Interface
#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif
	virtual void PostLoad() override;
	//~ End UObject Interface

	/**
	 * Look up the transition for an exact (Source, Target) pair.
	 *
	 * @param Source  The currently-active camera's type asset. Returns nullptr if null.
	 * @param Target  The camera type asset being activated. Returns nullptr if null.
	 * @return The matched transition, or nullptr if no entry matches.
	 */
	UComposableCameraTransitionBase* FindTransition(
		const UComposableCameraTypeAsset* Source,
		const UComposableCameraTypeAsset* Target) const;

	/** Compute the 2..8 specificity score (0 = non-match) of a single table entry for (Source -> Target). */
	static int32 ScoreEntryForPair(
		const FComposableCameraTransitionTableEntry& Entry,
		const UComposableCameraTypeAsset* Source,
		const UComposableCameraTypeAsset* Target,
		bool* OutMatchedReverse = nullptr);

	/**
	 * Evaluate a (Source, Target) pair across all table entries plus Source.ExitTransition / Target.EnterTransition
	 * fallbacks, capturing equal-score shadowing conflicts and empty-transition warnings.
	 */
	FComposableCameraTransitionPairEvaluation EvaluatePairDetailed(
		const UComposableCameraTypeAsset* Source,
		const UComposableCameraTypeAsset* Target) const;

	/** Preload and pin all soft TransitionPreset assets so runtime lookup never calls LoadSynchronous on hot paths. */
	void PreloadPresets();

private:
	UPROPERTY(Transient)
	TArray<TObjectPtr<UComposableCameraTransitionDataAsset>> PreloadedPresets;
};
