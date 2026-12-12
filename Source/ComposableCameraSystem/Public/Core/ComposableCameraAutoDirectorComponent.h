// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "GameplayTagContainer.h"
#include "ComposableCameraAutoDirectorComponent.generated.h"

class AActor;
class AComposableCameraPlayerCameraManager;
class APawn;
class APlayerController;
class UComposableCameraAutoDirectorDataAsset;
class UComposableCameraInstance;
class UComposableCameraTransitionDataAsset;
class UComposableCameraTypeAsset;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FOnComposableCameraAutoDirectorRuleChanged,
	FName, PreviousRuleName,
	FName, NewRuleName,
	int32, NewRuleIndex);

/**
 * Lightweight gameplay camera state evaluation component.
 *
 * Attach to a PlayerController or Pawn and assign a UComposableCameraAutoDirectorDataAsset.
 * Each frame (zero heap allocations on steady-state frames), aggregates GameplayTags from:
 *   1. Subject Actor / Possessed Pawn (via IGameplayTagAssetInterface, if implemented)
 *   2. Owning PlayerController (via IGameplayTagAssetInterface, if implemented)
 *   3. Component-owned LooseTags (mutated from Blueprint or C++ without requiring GAS)
 *
 * Evaluates enabled rules in priority order with ActivationDelay / MinActiveDuration anti-thrash
 * hysteresis, injects SubjectActor into PivotActor automatically, and respects external modal
 * contexts (such as Cutscenes) on the Tier-1 ContextStack.
 */
UCLASS(ClassGroup = ComposableCameraSystem, BlueprintType, Blueprintable, meta = (BlueprintSpawnableComponent))
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorComponent : public UActorComponent
{
	GENERATED_BODY()

public:
	UComposableCameraAutoDirectorComponent();

	/** Rule table driving automatic camera selection. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Auto Director")
	TObjectPtr<UComposableCameraAutoDirectorDataAsset> AutoDirectorAsset;

	/** When true, evaluates rules automatically every tick. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Auto Director")
	bool bAutoEvaluate = true;

	/**
	 * Optional component-level context override when AutoDirectorAsset uses BaseContext policy.
	 * Leave NAME_None to use AutoDirectorAsset->TargetContextName (or the foundational base context).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Auto Director",
		meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames"))
	FName ExplicitTargetContextName = NAME_None;

	/**
	 * Component-local gameplay tags merged with Subject and Controller IGameplayTagAssetInterface tags.
	 * Enables pure Blueprint / EnhancedInput camera state driving without requiring GameplayAbilities (GAS).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Auto Director|Tags")
	FGameplayTagContainer LooseTags;

	/** Broadcast whenever the active winning rule changes. */
	UPROPERTY(BlueprintAssignable, Category = "Auto Director")
	FOnComposableCameraAutoDirectorRuleChanged OnActiveRuleChanged;

	// --- Lifecycle ---------------------------------------------------------

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;
	virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;

	// --- Public Blueprint & C++ API ---------------------------------------

	/** Swap the active Auto-Director DataAsset at runtime, preload its rules, and optionally evaluate immediately. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void SetAutoDirectorAsset(UComposableCameraAutoDirectorDataAsset* NewAsset, bool bEvaluateImmediately = true);

	/** Enable or disable per-frame automatic evaluation. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void SetAutoEvaluateEnabled(bool bEnabled);

	/** Add a loose camera state tag (e.g. Camera.State.Aiming). */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void AddCameraStateTag(FGameplayTag Tag);

	/** Remove a loose camera state tag. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void RemoveCameraStateTag(FGameplayTag Tag);

	/** Set whether a loose camera state tag is present or absent. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void SetCameraStateTagActive(FGameplayTag Tag, bool bActive);

	/** Remove all loose camera state tags on this component. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void ClearCameraStateTags();

	/** Override the subject actor evaluated for tags, velocity, and PivotActor auto-binding (nullptr = auto-resolve possessed Pawn). */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void SetExplicitSubjectActor(AActor* NewSubjectActor);

	/** Override the target PlayerCameraManager (nullptr = auto-resolve from owning PlayerController). */
	void SetExplicitCameraManager(AComposableCameraPlayerCameraManager* NewCameraManager);

	/** Force an immediate rule evaluation pass (DeltaTime = 0). */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|AutoDirector")
	void ForceReevaluateNow();

	/** Run one deterministic evaluation step with explicit DeltaTime. */
	void EvaluateDirector(float DeltaTime);

	/** Name of the currently latched rule (or NAME_None if no rule is active). */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|AutoDirector")
	FName GetActiveRuleName() const { return ActiveRuleName; }

	/** Index of the currently latched rule in AutoDirectorAsset->Rules (or INDEX_NONE). */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|AutoDirector")
	int32 GetActiveRuleIndex() const { return ActiveRuleIndex; }

	/** Snapshot of the last aggregated GameplayTagContainer evaluated by this component. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|AutoDirector")
	const FGameplayTagContainer& GetLastAggregatedTags() const { return ScratchAggregatedTags; }

	/** Managed temporary context name when using ManagedTemporaryContext policy (NAME_None otherwise). */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|AutoDirector")
	FName GetManagedTemporaryContextName() const { return ManagedTemporaryContextName; }

#if !UE_BUILD_SHIPPING
	/** Locate the active AutoDirectorComponent driving the specified PCM (checks possessed Pawn first, then PC). */
	static const UComposableCameraAutoDirectorComponent* FindForCameraManager(const AComposableCameraPlayerCameraManager* CameraManager);

	/** Build a compact one-line diagnostic summary for Debug HUD and CCS.Dump.Stack / CCS.Dump.All. */
	FString BuildDebugSummary() const;
#endif

private:
	void RebuildRuleAssetCache();
	bool ResolveExecutionContext(
		APlayerController*& OutController,
		AActor*& OutSubjectActor,
		AComposableCameraPlayerCameraManager*& OutCameraManager) const;
	void GatherAggregatedTags(const AActor* SubjectActor, const APlayerController* Controller);
	int32 SelectHighestPriorityMatchingRule(
		const AActor* SubjectActor,
		const AComposableCameraPlayerCameraManager* CameraManager) const;
	bool ActivateWinningRule(
		int32 RuleIndex,
		AActor* SubjectActor,
		AComposableCameraPlayerCameraManager* CameraManager);
	void PopManagedTemporaryContextIfNeeded();
	void ReleaseContextIfManagerChanged();

	/** Preloaded TypeAssets parallel to AutoDirectorAsset->Rules so TickComponent never calls LoadSynchronous(). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UComposableCameraTypeAsset>> CachedRuleTypeAssets;

	/** Preloaded DataTableRow TransitionOverrides parallel to AutoDirectorAsset->Rules so TickComponent never calls LoadSynchronous(). */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UComposableCameraTransitionDataAsset>> CachedRuleRowTransitions;

	TWeakObjectPtr<AActor> ExplicitSubjectActor;
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> ExplicitCameraManager;
	TWeakObjectPtr<AActor> LastActivatedSubject;
	TWeakObjectPtr<UComposableCameraInstance> ActiveCameraInstance;
	TWeakObjectPtr<const UComposableCameraAutoDirectorDataAsset> CachedAssetForRules;

	/** Pre-allocated tag buffers reused across frames to guarantee zero heap allocations on Tick. */
	FGameplayTagContainer ScratchAggregatedTags;
	FGameplayTagContainer ScratchInterfaceQueryTags;

	int32 ActiveRuleIndex = INDEX_NONE;
	FName ActiveRuleName = NAME_None;
	float ActiveRuleElapsed = 0.0f;

	int32 PendingRuleIndex = INDEX_NONE;
	float PendingRuleElapsed = 0.0f;

	// Temporary names are unique only within the allocating player manager's stack.
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> ManagedContextOwner;
	FName ManagedTemporaryContextName = NAME_None;
	uint64 EvaluationEpoch = 0;
};
