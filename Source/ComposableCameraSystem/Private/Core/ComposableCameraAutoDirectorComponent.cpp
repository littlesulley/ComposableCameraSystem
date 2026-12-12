// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraAutoDirectorComponent.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraAutoDirectorEvaluationScope.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameplayTagAssetInterface.h"
#include "Utils/ComposableCameraProjectSettings.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraAutoDirectorComponent)

#if !UE_BUILD_SHIPPING
namespace ComposableCameraAutoDirectorDebugPrivate
{
	static TArray<TWeakObjectPtr<const UComposableCameraAutoDirectorComponent>> GActiveAutoDirectors;

	static void RegisterComponent(const UComposableCameraAutoDirectorComponent* Comp)
	{
		if (Comp)
		{
			GActiveAutoDirectors.AddUnique(Comp);
		}
	}

	static void UnregisterComponent(const UComposableCameraAutoDirectorComponent* Comp)
	{
		for (int32 i = GActiveAutoDirectors.Num() - 1; i >= 0; --i)
		{
			const UComposableCameraAutoDirectorComponent* Entry = GActiveAutoDirectors[i].Get();
			if (!Entry || Entry == Comp)
			{
				GActiveAutoDirectors.RemoveAtSwap(i, 1, EAllowShrinking::No);
			}
		}
	}
}
#endif

UComposableCameraAutoDirectorComponent::UComposableCameraAutoDirectorComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	PrimaryComponentTick.bStartWithTickEnabled = true;
	PrimaryComponentTick.TickGroup = TG_PrePhysics;
}

void UComposableCameraAutoDirectorComponent::BeginPlay()
{
	Super::BeginPlay();

#if !UE_BUILD_SHIPPING
	ComposableCameraAutoDirectorDebugPrivate::RegisterComponent(this);
#endif

	RebuildRuleAssetCache();
	if (bAutoEvaluate)
	{
		EvaluateDirector(0.0f);
	}
}

void UComposableCameraAutoDirectorComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	++EvaluationEpoch;

#if !UE_BUILD_SHIPPING
	ComposableCameraAutoDirectorDebugPrivate::UnregisterComponent(this);
#endif

	PopManagedTemporaryContextIfNeeded();

	ActiveRuleIndex = INDEX_NONE;
	ActiveRuleName = NAME_None;
	ActiveRuleElapsed = 0.0f;
	PendingRuleIndex = INDEX_NONE;
	PendingRuleElapsed = 0.0f;
	ActiveCameraInstance.Reset();
	LastActivatedSubject.Reset();

	Super::EndPlay(EndPlayReason);
}

void UComposableCameraAutoDirectorComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (bAutoEvaluate)
	{
		EvaluateDirector(DeltaTime);
	}
}

void UComposableCameraAutoDirectorComponent::SetAutoDirectorAsset(
	UComposableCameraAutoDirectorDataAsset* NewAsset,
	bool bEvaluateImmediately)
{
	++EvaluationEpoch;

	if (AutoDirectorAsset == NewAsset)
	{
		if (bEvaluateImmediately)
		{
			ForceReevaluateNow();
		}
		return;
	}

	const uint64 StartEpoch = EvaluationEpoch;
	PopManagedTemporaryContextIfNeeded();
	if (EvaluationEpoch != StartEpoch)
	{
		return;
	}

	AutoDirectorAsset = NewAsset;
	ActiveRuleIndex = INDEX_NONE;
	ActiveRuleName = NAME_None;
	ActiveRuleElapsed = 0.0f;
	PendingRuleIndex = INDEX_NONE;
	PendingRuleElapsed = 0.0f;
	ActiveCameraInstance.Reset();

	RebuildRuleAssetCache();

	if (bEvaluateImmediately)
	{
		EvaluateDirector(0.0f);
	}
}

void UComposableCameraAutoDirectorComponent::SetAutoEvaluateEnabled(bool bEnabled)
{
	bAutoEvaluate = bEnabled;
	SetComponentTickEnabled(bEnabled);
}

void UComposableCameraAutoDirectorComponent::AddCameraStateTag(FGameplayTag Tag)
{
	if (Tag.IsValid())
	{
		LooseTags.AddTag(Tag);
	}
}

void UComposableCameraAutoDirectorComponent::RemoveCameraStateTag(FGameplayTag Tag)
{
	if (Tag.IsValid())
	{
		LooseTags.RemoveTag(Tag);
	}
}

void UComposableCameraAutoDirectorComponent::SetCameraStateTagActive(FGameplayTag Tag, bool bActive)
{
	if (!Tag.IsValid())
	{
		return;
	}
	if (bActive)
	{
		LooseTags.AddTag(Tag);
	}
	else
	{
		LooseTags.RemoveTag(Tag);
	}
}

void UComposableCameraAutoDirectorComponent::ClearCameraStateTags()
{
	LooseTags.Reset();
}

void UComposableCameraAutoDirectorComponent::SetExplicitSubjectActor(AActor* NewSubjectActor)
{
	if (ExplicitSubjectActor.Get() != NewSubjectActor)
	{
		++EvaluationEpoch;
		ExplicitSubjectActor = NewSubjectActor;
		ReleaseContextIfManagerChanged();
	}
}

void UComposableCameraAutoDirectorComponent::SetExplicitCameraManager(AComposableCameraPlayerCameraManager* NewCameraManager)
{
	if (ExplicitCameraManager.Get() != NewCameraManager)
	{
		++EvaluationEpoch;
		ExplicitCameraManager = NewCameraManager;
		ReleaseContextIfManagerChanged();
	}
#if !UE_BUILD_SHIPPING
	if (NewCameraManager)
	{
		ComposableCameraAutoDirectorDebugPrivate::RegisterComponent(this);
	}
#endif
}

void UComposableCameraAutoDirectorComponent::ForceReevaluateNow()
{
	RebuildRuleAssetCache();

	APlayerController* PC = nullptr;
	AActor* Subject = nullptr;
	AComposableCameraPlayerCameraManager* PCM = nullptr;
	if (ResolveExecutionContext(PC, Subject, PCM) && PCM)
	{
		if (const UComposableCameraContextStack* Stack = PCM->GetContextStack())
		{
			const FName TargetCtx = ManagedContextOwner.Get() == PCM && !ManagedTemporaryContextName.IsNone()
				? ManagedTemporaryContextName
				: (!ExplicitTargetContextName.IsNone()
					? ExplicitTargetContextName
					: (AutoDirectorAsset && !AutoDirectorAsset->TargetContextName.IsNone()
						? AutoDirectorAsset->TargetContextName
						: Stack->GetBaseContextName()));
			if (const UComposableCameraDirector* Dir = Stack->GetDirectorForContext(TargetCtx))
			{
				if (Dir->GetRunningCamera() != ActiveCameraInstance.Get())
				{
					ActiveCameraInstance.Reset();
				}
			}
		}
	}

	EvaluateDirector(0.0f);
}

void UComposableCameraAutoDirectorComponent::RebuildRuleAssetCache()
{
	CachedRuleTypeAssets.Reset();
	CachedRuleRowTransitions.Reset();
	CachedAssetForRules = AutoDirectorAsset;
	if (!AutoDirectorAsset)
	{
		return;
	}

	AutoDirectorAsset->PreloadAssets();
	CachedRuleTypeAssets.SetNum(AutoDirectorAsset->Rules.Num());
	CachedRuleRowTransitions.SetNum(AutoDirectorAsset->Rules.Num());
	for (int32 i = 0; i < AutoDirectorAsset->Rules.Num(); ++i)
	{
		const FComposableCameraAutoDirectorRule& Rule = AutoDirectorAsset->Rules[i];
		if (Rule.bEnabled)
		{
			const FComposableCameraParameterTableRow* OptionalRow = nullptr;
			CachedRuleTypeAssets[i] = Rule.ResolveTypeAsset(&OptionalRow, /*bAllowSynchronousLoad=*/true);
			if (Rule.CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow
				&& OptionalRow
				&& !OptionalRow->TransitionOverride.IsNull())
			{
				CachedRuleRowTransitions[i] = OptionalRow->TransitionOverride.LoadSynchronous();
			}
		}
	}
}

bool UComposableCameraAutoDirectorComponent::ResolveExecutionContext(
	APlayerController*& OutController,
	AActor*& OutSubjectActor,
	AComposableCameraPlayerCameraManager*& OutCameraManager) const
{
	OutController = nullptr;
	OutSubjectActor = nullptr;
	OutCameraManager = ExplicitCameraManager.Get();

	AActor* OwnerActor = GetOwner();
	if (APawn* OwnerPawn = Cast<APawn>(OwnerActor))
	{
		OutSubjectActor = OwnerPawn;
		OutController = Cast<APlayerController>(OwnerPawn->GetController());
	}
	else if (APlayerController* OwnerPC = Cast<APlayerController>(OwnerActor))
	{
		OutController = OwnerPC;
		OutSubjectActor = OwnerPC->GetPawn();
	}
	else
	{
		OutSubjectActor = OwnerActor;
	}

	if (AActor* ExplicitSubject = ExplicitSubjectActor.Get(); IsValid(ExplicitSubject))
	{
		OutSubjectActor = ExplicitSubject;
		if (!OutController)
		{
			if (const APawn* SubjectPawn = Cast<APawn>(ExplicitSubject))
			{
				OutController = Cast<APlayerController>(SubjectPawn->GetController());
			}
		}
	}

	if (!OutCameraManager && OutController && OutController->IsLocalController())
	{
		OutCameraManager = Cast<AComposableCameraPlayerCameraManager>(OutController->PlayerCameraManager);
	}

	if (OutCameraManager && !OutController)
	{
		OutController = OutCameraManager->PCOwner;
		if (!OutSubjectActor && OutController)
		{
			OutSubjectActor = OutController->GetPawn();
		}
	}

	return IsValid(OutCameraManager);
}

void UComposableCameraAutoDirectorComponent::GatherAggregatedTags(
	const AActor* SubjectActor,
	const APlayerController* Controller)
{
	ScratchAggregatedTags.Reset();

	if (IsValid(SubjectActor))
	{
		if (const IGameplayTagAssetInterface* SubjectTagInterface = Cast<IGameplayTagAssetInterface>(SubjectActor))
		{
			ScratchInterfaceQueryTags.Reset();
			SubjectTagInterface->GetOwnedGameplayTags(ScratchInterfaceQueryTags);
			ScratchAggregatedTags.AppendTags(ScratchInterfaceQueryTags);
		}
	}

	if (IsValid(Controller) && Controller != SubjectActor)
	{
		if (const IGameplayTagAssetInterface* ControllerTagInterface = Cast<IGameplayTagAssetInterface>(Controller))
		{
			ScratchInterfaceQueryTags.Reset();
			ControllerTagInterface->GetOwnedGameplayTags(ScratchInterfaceQueryTags);
			ScratchAggregatedTags.AppendTags(ScratchInterfaceQueryTags);
		}
	}

	if (!LooseTags.IsEmpty())
	{
		ScratchAggregatedTags.AppendTags(LooseTags);
	}
}

int32 UComposableCameraAutoDirectorComponent::SelectHighestPriorityMatchingRule(
	const AActor* SubjectActor,
	const AComposableCameraPlayerCameraManager* CameraManager) const
{
	const UComposableCameraAutoDirectorDataAsset* EvalAsset = AutoDirectorAsset.Get();
	if (!EvalAsset)
	{
		return INDEX_NONE;
	}
	const uint64 StartEpoch = EvaluationEpoch;

	int32 BestIndex = INDEX_NONE;
	int32 BestPriority = TNumericLimits<int32>::Min();

	for (int32 i = 0; i < EvalAsset->Rules.Num(); ++i)
	{
		if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch || !EvalAsset->Rules.IsValidIndex(i))
		{
			return INDEX_NONE;
		}

		const FComposableCameraAutoDirectorRule& Rule = EvalAsset->Rules[i];
		if (!Rule.bEnabled)
		{
			continue;
		}

		const int32 RulePriority = Rule.Priority;

		// Short-circuit: earlier index wins equal priority, so only strictly higher priority can beat BestPriority.
		if (BestIndex != INDEX_NONE && RulePriority <= BestPriority)
		{
			continue;
		}

		UComposableCameraTypeAsset* CachedType = CachedRuleTypeAssets.IsValidIndex(i)
			? CachedRuleTypeAssets[i].Get()
			: Rule.ResolveTypeAsset(/*OutResolvedRow=*/nullptr, /*bAllowSynchronousLoad=*/false);
		if (!CachedType)
		{
			continue;
		}

		if (!Rule.TagQuery.IsEmpty() && !Rule.TagQuery.Matches(ScratchAggregatedTags))
		{
			continue;
		}

		if (const UComposableCameraAutoDirectorConditionBase* Condition = Rule.Condition.Get())
		{
			// Never hold a reference into EvalAsset->Rules across external Condition->Evaluate(...):
			// user callbacks may swap AutoDirectorAsset or re-enter EvaluateDirector.
			const bool bMatchedCondition = Condition->Evaluate(SubjectActor, CameraManager);
			if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch || !EvalAsset->Rules.IsValidIndex(i))
			{
				return INDEX_NONE;
			}
			if (!bMatchedCondition)
			{
				continue;
			}
		}

		BestIndex = i;
		BestPriority = RulePriority;
	}

	return BestIndex;
}

void UComposableCameraAutoDirectorComponent::EvaluateDirector(float DeltaTime)
{
	UE::ComposableCameras::AutoDirector::FEvaluationScope Scope(this, AutoDirectorAsset.Get());
	if (!Scope.IsEntered())
	{
		return;
	}
	const uint64 StartEpoch = ++EvaluationEpoch;
	if (!AutoDirectorAsset)
	{
		PopManagedTemporaryContextIfNeeded();
		return;
	}

	if (CachedAssetForRules.Get() != AutoDirectorAsset
		|| CachedRuleTypeAssets.Num() != AutoDirectorAsset->Rules.Num()
		|| CachedRuleRowTransitions.Num() != AutoDirectorAsset->Rules.Num())
	{
		RebuildRuleAssetCache();
	}

#if !UE_BUILD_SHIPPING
	ComposableCameraAutoDirectorDebugPrivate::RegisterComponent(this);
#endif

	APlayerController* Controller = nullptr;
	AActor* SubjectActor = nullptr;
	AComposableCameraPlayerCameraManager* PCM = nullptr;
	const bool bHasManager = ResolveExecutionContext(Controller, SubjectActor, PCM);
	const UComposableCameraAutoDirectorDataAsset* EvalAsset = AutoDirectorAsset.Get();
	if (!ManagedTemporaryContextName.IsNone() &&
		(!bHasManager || ManagedContextOwner.Get() != PCM))
	{
		PopManagedTemporaryContextIfNeeded();
	}
	if (!bHasManager || !EvalAsset || EvaluationEpoch != StartEpoch)
	{
		return;
	}

	const float ClampedDt = FMath::Max(0.0f, DeltaTime);
	if (ActiveRuleIndex != INDEX_NONE)
	{
		ActiveRuleElapsed += ClampedDt;
	}

	GatherAggregatedTags(SubjectActor, Controller);
	if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch || !EvalAsset)
	{
		return;
	}

	const int32 CandidateIndex = SelectHighestPriorityMatchingRule(SubjectActor, PCM);
	if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch || !EvalAsset)
	{
		return;
	}

	// Case A: Current active rule remains the top candidate.
	if (CandidateIndex == ActiveRuleIndex)
	{
		PendingRuleIndex = INDEX_NONE;
		PendingRuleElapsed = 0.0f;

		if (ActiveRuleIndex != INDEX_NONE && EvalAsset->Rules.IsValidIndex(ActiveRuleIndex))
		{
			const bool bSubjectSwapped = (LastActivatedSubject.Get() != SubjectActor);
			const bool bManagedContextLost =
				(EvalAsset->ContextPolicy == EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext)
				&& (ManagedTemporaryContextName.IsNone()
					|| !PCM->GetContextStack()
					|| PCM->GetContextStack()->GetDirectorForContext(ManagedTemporaryContextName) == nullptr);
			const bool bCameraMissing = !ActiveCameraInstance.IsValid()
				|| ActiveCameraInstance->GetOwningPlayerCameraManager() != PCM;

			if (bSubjectSwapped || bManagedContextLost || bCameraMissing)
			{
				ActivateWinningRule(ActiveRuleIndex, SubjectActor, PCM);
			}
		}
		return;
	}

	// Track continuous candidate duration for ActivationDelay debounce.
	if (PendingRuleIndex != CandidateIndex)
	{
		PendingRuleIndex = CandidateIndex;
		PendingRuleElapsed = ClampedDt;
	}
	else
	{
		PendingRuleElapsed += ClampedDt;
	}

	// Hysteresis Gate 1: MinActiveDuration lock on currently active rule.
	if (ActiveRuleIndex != INDEX_NONE && EvalAsset->Rules.IsValidIndex(ActiveRuleIndex))
	{
		const FComposableCameraAutoDirectorRule& CurrentRule = EvalAsset->Rules[ActiveRuleIndex];
		const bool bEmergencyPreempt =
			(CandidateIndex != INDEX_NONE)
			&& EvalAsset->Rules.IsValidIndex(CandidateIndex)
			&& EvalAsset->Rules[CandidateIndex].bIgnoreMinDurationPreemption;

		if (!bEmergencyPreempt
			&& CurrentRule.MinActiveDuration > 0.0f
			&& ActiveRuleElapsed < CurrentRule.MinActiveDuration)
		{
			return;
		}
	}

	// Case B: No rule matches.
	if (CandidateIndex == INDEX_NONE)
	{
		if (EvalAsset->ContextPolicy == EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext)
		{
			const FName PrevRuleName = ActiveRuleName;
			PopManagedTemporaryContextIfNeeded();
			if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch)
			{
				return;
			}
			ActiveRuleIndex = INDEX_NONE;
			ActiveRuleName = NAME_None;
			ActiveRuleElapsed = 0.0f;
			PendingRuleIndex = INDEX_NONE;
			PendingRuleElapsed = 0.0f;
			ActiveCameraInstance.Reset();
			if (!PrevRuleName.IsNone())
			{
				OnActiveRuleChanged.Broadcast(PrevRuleName, NAME_None, INDEX_NONE);
			}
		}
		return;
	}

	if (!EvalAsset->Rules.IsValidIndex(CandidateIndex))
	{
		return;
	}

	// Hysteresis Gate 2: Candidate ActivationDelay debounce.
	const float CandidateActivationDelay = EvalAsset->Rules[CandidateIndex].ActivationDelay;
	if (CandidateActivationDelay > 0.0f && PendingRuleElapsed + KINDA_SMALL_NUMBER < CandidateActivationDelay)
	{
		return;
	}

	const FName CandidateRuleName = !EvalAsset->Rules[CandidateIndex].RuleName.IsNone()
		? EvalAsset->Rules[CandidateIndex].RuleName
		: FName(*FString::Printf(TEXT("Rule_%d"), CandidateIndex));
	const FName PreviousRuleName = ActiveRuleName;
	if (ActivateWinningRule(CandidateIndex, SubjectActor, PCM))
	{
		if (AutoDirectorAsset.Get() != EvalAsset
			|| EvaluationEpoch != StartEpoch
			|| !EvalAsset->Rules.IsValidIndex(CandidateIndex))
		{
			return;
		}

		ActiveRuleIndex = CandidateIndex;
		ActiveRuleName = CandidateRuleName;
		ActiveRuleElapsed = 0.0f;
		PendingRuleIndex = INDEX_NONE;
		PendingRuleElapsed = 0.0f;

		if (PreviousRuleName != ActiveRuleName)
		{
			OnActiveRuleChanged.Broadcast(PreviousRuleName, ActiveRuleName, ActiveRuleIndex);
		}
	}
}

bool UComposableCameraAutoDirectorComponent::ActivateWinningRule(
	int32 RuleIndex,
	AActor* SubjectActor,
	AComposableCameraPlayerCameraManager* CameraManager)
{
	const UComposableCameraAutoDirectorDataAsset* EvalAsset = AutoDirectorAsset.Get();
	const uint64 StartEpoch = EvaluationEpoch;
	if (!EvalAsset || !EvalAsset->Rules.IsValidIndex(RuleIndex) || !CameraManager)
	{
		return false;
	}

	const UComposableCameraContextStack* ContextStack = CameraManager->GetContextStack();
	if (!ContextStack)
	{
		return false;
	}

	const FComposableCameraAutoDirectorRule& Rule = AutoDirectorAsset->Rules[RuleIndex];
	const FComposableCameraParameterTableRow* OptionalRow = nullptr;
	UComposableCameraTypeAsset* TypeAsset = Rule.ResolveTypeAsset(&OptionalRow, /*bAllowSynchronousLoad=*/false);
	if (!TypeAsset && CachedRuleTypeAssets.IsValidIndex(RuleIndex))
	{
		TypeAsset = CachedRuleTypeAssets[RuleIndex].Get();
	}
	if (!TypeAsset || TypeAsset->NodeTemplates.IsEmpty())
	{
		return false;
	}

	FComposableCameraParameterBlock ParameterBlock;
	const FString SourceDesc = FString::Printf(
		TEXT("%s.Rules[%d](%s)"),
		*AutoDirectorAsset->GetName(),
		RuleIndex,
		*Rule.RuleName.ToString());
	Rule.BuildParameterBlock(*TypeAsset, SubjectActor, OptionalRow, ParameterBlock, SourceDesc);

	UComposableCameraTransitionDataAsset* EffectiveTransition = Rule.TransitionOverride.Get();
	FComposableCameraActivateParams EffectiveActivateParams = Rule.ActivationParams;
	if (Rule.CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow && OptionalRow)
	{
		if (!EffectiveTransition)
		{
			if (CachedRuleRowTransitions.IsValidIndex(RuleIndex) && CachedRuleRowTransitions[RuleIndex])
			{
				EffectiveTransition = CachedRuleRowTransitions[RuleIndex].Get();
			}
			else if (!OptionalRow->TransitionOverride.IsNull())
			{
				EffectiveTransition = OptionalRow->TransitionOverride.Get();
			}
		}
		EffectiveActivateParams = OptionalRow->ActivationParams;
	}

	UComposableCameraInstance* ResultingCamera = nullptr;

	if (AutoDirectorAsset->ContextPolicy == EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext)
	{
		UComposableCameraDirector* ExistingManagedDirector = !ManagedTemporaryContextName.IsNone()
			? ContextStack->GetDirectorForContext(ManagedTemporaryContextName)
			: nullptr;

		if (ExistingManagedDirector)
		{
			if (ContextStack->GetActiveContextName() == ManagedTemporaryContextName)
			{
				CameraManager->ActivateNewCameraFromTypeAsset(
					TypeAsset,
					EffectiveTransition,
					EffectiveActivateParams,
					ParameterBlock,
					ManagedTemporaryContextName);
				ResultingCamera = ExistingManagedDirector->GetRunningCamera();
			}
			else
			{
				// Modal external context (e.g. Cutscene) sits above our managed temporary context:
				// update our director in the background without pulling it to top.
				ResultingCamera = ExistingManagedDirector->ActivateNewCameraFromTypeAsset(
					CameraManager,
					TypeAsset,
					ParameterBlock,
					/*TransitionInstance=*/nullptr,
					EffectiveActivateParams);
				CameraManager->RefreshEffectiveModifierSelection();
			}
		}
		else
		{
			const FName InsertBelow = ContextStack->FindLowestExternalContextAbove(TConstArrayView<FName>());
			const FName DebugHint = !AutoDirectorAsset->TemporaryContextDebugName.IsNone()
				? AutoDirectorAsset->TemporaryContextDebugName
				: FName(TEXT("AutoDirector"));
			FName NewTempContext = NAME_None;
			ResultingCamera = CameraManager->ActivateNewCameraFromTypeAssetInTemporaryContext(
				TypeAsset,
				EffectiveTransition,
				EffectiveActivateParams,
				ParameterBlock,
				DebugHint,
				NewTempContext,
				InsertBelow);
			if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch)
			{
				if (!NewTempContext.IsNone() && IsValid(CameraManager) &&
					(ManagedContextOwner.Get() != CameraManager || NewTempContext != ManagedTemporaryContextName))
				{
					CameraManager->PopCameraContext(NewTempContext);
				}
				return false;
			}
			if (NewTempContext.IsNone())
			{
				return false;
			}
			const UComposableCameraDirector* ManagedDir = ContextStack->GetDirectorForContext(NewTempContext);
			if (!ManagedDir)
			{
				return false;
			}
			ManagedContextOwner = CameraManager;
			ManagedTemporaryContextName = NewTempContext;
			ResultingCamera = ManagedDir->GetRunningCamera();
		}
	}
	else
	{
		// BaseContext / Named Gameplay Context policy.
		FName EffectiveContextName = !ExplicitTargetContextName.IsNone()
			? ExplicitTargetContextName
			: AutoDirectorAsset->TargetContextName;
		if (EffectiveContextName.IsNone())
		{
			EffectiveContextName = ContextStack->GetBaseContextName();
		}
		if (EffectiveContextName.IsNone())
		{
			const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
			if (Settings && Settings->ContextNames.Num() > 0)
			{
				EffectiveContextName = Settings->ContextNames[0];
			}
		}

		const FName ActiveTopContext = ContextStack->GetActiveContextName();
		const bool bTargetIsTopOrStackEmpty =
			ActiveTopContext.IsNone()
			|| EffectiveContextName.IsNone()
			|| (ActiveTopContext == EffectiveContextName);

		if (bTargetIsTopOrStackEmpty)
		{
			CameraManager->ActivateNewCameraFromTypeAsset(
				TypeAsset,
				EffectiveTransition,
				EffectiveActivateParams,
				ParameterBlock,
				EffectiveContextName);
			if (const UComposableCameraDirector* Dir = !EffectiveContextName.IsNone()
				? ContextStack->GetDirectorForContext(EffectiveContextName)
				: ContextStack->GetActiveDirector())
			{
				ResultingCamera = Dir->GetRunningCamera();
			}
			else
			{
				ResultingCamera = CameraManager->GetRunningCamera();
			}
		}
		else
		{
			// CRITICAL: An external modal context (Cutscene, ImplicitViewTarget, etc.) is currently
			// above EffectiveContextName on ContextStack. Do NOT call EnsureContext (which would reorder
			// EffectiveContextName to top and hijack the Cutscene); update the underlying director in place!
			if (UComposableCameraDirector* UnderlyingDirector = ContextStack->GetDirectorForContext(EffectiveContextName))
			{
				ResultingCamera = UnderlyingDirector->ActivateNewCameraFromTypeAsset(
					CameraManager,
					TypeAsset,
					ParameterBlock,
					/*TransitionInstance=*/nullptr,
					EffectiveActivateParams);
				CameraManager->RefreshEffectiveModifierSelection();
			}
		}
	}

	if (AutoDirectorAsset.Get() != EvalAsset || EvaluationEpoch != StartEpoch)
	{
		return false;
	}

	if (!IsValid(ResultingCamera))
	{
		return false;
	}

	ActiveCameraInstance = ResultingCamera;
	LastActivatedSubject = SubjectActor;
	return true;
}

void UComposableCameraAutoDirectorComponent::ReleaseContextIfManagerChanged()
{
	if (!ManagedTemporaryContextName.IsNone())
	{
		APlayerController* PC = nullptr;
		AActor* Subject = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;
		if (!ResolveExecutionContext(PC, Subject, PCM) || ManagedContextOwner.Get() != PCM)
		{
			PopManagedTemporaryContextIfNeeded();
		}
	}
}

void UComposableCameraAutoDirectorComponent::PopManagedTemporaryContextIfNeeded()
{
	const FName ContextToPop = ManagedTemporaryContextName;
	AComposableCameraPlayerCameraManager* CameraManager = ManagedContextOwner.Get();
	ManagedTemporaryContextName = NAME_None;
	ManagedContextOwner.Reset();
	if (ContextToPop.IsNone() || !CameraManager)
	{
		return;
	}
	const UWorld* World = CameraManager->GetWorld();
	const UComposableCameraContextStack* Stack = CameraManager->GetContextStack();
	if (World && !World->bIsTearingDown && Stack && Stack->GetDirectorForContext(ContextToPop))
	{
		UComposableCameraTransitionDataAsset* PopTrans = AutoDirectorAsset ? AutoDirectorAsset->PopTransitionOverride.Get() : nullptr;
		CameraManager->PopCameraContext(ContextToPop, PopTrans);
	}
}

#if !UE_BUILD_SHIPPING
const UComposableCameraAutoDirectorComponent* UComposableCameraAutoDirectorComponent::FindForCameraManager(
	const AComposableCameraPlayerCameraManager* CameraManager)
{
	if (!IsValid(CameraManager))
	{
		return nullptr;
	}

	if (const APlayerController* PC = CameraManager->PCOwner)
	{
		if (const APawn* Pawn = PC->GetPawn())
		{
			if (const UComposableCameraAutoDirectorComponent* PawnComp = Pawn->FindComponentByClass<UComposableCameraAutoDirectorComponent>())
			{
				if (PawnComp->AutoDirectorAsset)
				{
					return PawnComp;
				}
			}
		}
		if (const UComposableCameraAutoDirectorComponent* PCComp = PC->FindComponentByClass<UComposableCameraAutoDirectorComponent>())
		{
			if (PCComp->AutoDirectorAsset)
			{
				return PCComp;
			}
		}
	}

	for (int32 i = ComposableCameraAutoDirectorDebugPrivate::GActiveAutoDirectors.Num() - 1; i >= 0; --i)
	{
		const UComposableCameraAutoDirectorComponent* Comp = ComposableCameraAutoDirectorDebugPrivate::GActiveAutoDirectors[i].Get();
		if (!IsValid(Comp))
		{
			ComposableCameraAutoDirectorDebugPrivate::GActiveAutoDirectors.RemoveAtSwap(i, 1, EAllowShrinking::No);
			continue;
		}
		if (!Comp->AutoDirectorAsset)
		{
			continue;
		}
		APlayerController* ResolvedPC = nullptr;
		AActor* ResolvedSubject = nullptr;
		AComposableCameraPlayerCameraManager* ResolvedPCM = nullptr;
		if (Comp->ResolveExecutionContext(ResolvedPC, ResolvedSubject, ResolvedPCM) && ResolvedPCM == CameraManager)
		{
			return Comp;
		}
	}

	return nullptr;
}

FString UComposableCameraAutoDirectorComponent::BuildDebugSummary() const
{
	if (!AutoDirectorAsset)
	{
		return FString();
	}

	FString RulePart = TEXT("(none)");
	if (ActiveRuleIndex != INDEX_NONE && AutoDirectorAsset->Rules.IsValidIndex(ActiveRuleIndex))
	{
		const FComposableCameraAutoDirectorRule& Rule = AutoDirectorAsset->Rules[ActiveRuleIndex];
		RulePart = FString::Printf(TEXT("[P%d] %s"), Rule.Priority, *ActiveRuleName.ToString());
	}

	FString PendingPart;
	if (PendingRuleIndex != INDEX_NONE
		&& PendingRuleIndex != ActiveRuleIndex
		&& AutoDirectorAsset->Rules.IsValidIndex(PendingRuleIndex))
	{
		const FComposableCameraAutoDirectorRule& PendingRule = AutoDirectorAsset->Rules[PendingRuleIndex];
		const FString PendingName = !PendingRule.RuleName.IsNone()
			? PendingRule.RuleName.ToString()
			: FString::Printf(TEXT("Rule_%d"), PendingRuleIndex);
		PendingPart = FString::Printf(TEXT(" (pending %s %.2fs)"), *PendingName, PendingRuleElapsed);
	}

	const FString TagsPart = ScratchAggregatedTags.IsEmpty()
		? TEXT("∅")
		: ScratchAggregatedTags.ToStringSimple();

	return FString::Printf(
		TEXT("%s · %s%s | Tags: %s"),
		*AutoDirectorAsset->GetName(),
		*RulePart,
		*PendingPart,
		*TagsPart);
}
#endif
