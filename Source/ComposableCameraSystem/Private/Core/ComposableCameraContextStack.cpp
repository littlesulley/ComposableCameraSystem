// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraContextStack.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraAutoDirectorComponent.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "UObject/Package.h"
#include "Utils/ComposableCameraProjectSettings.h"

UComposableCameraContextStack::UComposableCameraContextStack(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
}

UComposableCameraDirector* UComposableCameraContextStack::EnsureContext(
	AComposableCameraPlayerCameraManager* PlayerCameraManager, FName ContextName)
{
	// If context already exists, move it to the top if needed and return its Director.
	const int32 ExistingIndex = FindContextIndex(ContextName);
	if (ExistingIndex != INDEX_NONE)
	{
		// Already on top. Nothing to do.
		if (ExistingIndex == Entries.Num() - 1)
		{
			return Entries[ExistingIndex].Director;
		}

		// Not on top. Move to top so it becomes the active context.
		FComposableCameraContextEntry Entry = Entries[ExistingIndex];
		Entries.RemoveAt(ExistingIndex);
		Entries.Add(Entry);

		UE_LOG(LogComposableCameraSystem, Log, TEXT("Moved camera context '%s' to top. Stack depth: %d."),
			*ContextName.ToString(), Entries.Num());

		return Entry.Director;
	}

	// Validate the name against project settings.
	const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
	if (!Settings->IsValidContextName(ContextName))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Context name '%s' not found in project settings."),
			*ContextName.ToString());
		return nullptr;
	}

	// Create a new Director for this context.
	UObject* DirectorOuter = PlayerCameraManager ? static_cast<UObject*>(PlayerCameraManager) : GetTransientPackage();
	const FName DirectorName = MakeUniqueObjectName(
		DirectorOuter,
		UComposableCameraDirector::StaticClass(),
		*FString::Printf(TEXT("Director_%s"), *ContextName.ToString()));
	UComposableCameraDirector* NewDirector = NewObject<UComposableCameraDirector>(
		DirectorOuter, UComposableCameraDirector::StaticClass(), DirectorName);

	// Build the entry and push on top (LIFO).
	FComposableCameraContextEntry NewEntry;
	NewEntry.Director = NewDirector;
	NewEntry.ContextName = ContextName;
	NewEntry.bIsBase = Entries.IsEmpty();

	Entries.Add(NewEntry);

	UE_LOG(LogComposableCameraSystem, Log, TEXT("Pushed camera context '%s'. Stack depth: %d."),
		*ContextName.ToString(), Entries.Num());

	return NewDirector;
}

FName UComposableCameraContextStack::PushTemporaryContext(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	FName DebugNameHint,
	FName InsertBelowContextName)
{
	if (Entries.IsEmpty())
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Cannot push a temporary camera context without a base context to restore."));
		return NAME_None;
	}

	FString HintToken = DebugNameHint.IsNone()
		? TEXT("Scoped")
		: DebugNameHint.ToString();
	for (int32 CharacterIndex = 0; CharacterIndex < HintToken.Len(); ++CharacterIndex)
	{
		TCHAR& Character = HintToken[CharacterIndex];
		if (!FChar::IsAlnum(Character) && Character != TEXT('_'))
		{
			Character = TEXT('_');
		}
	}
	HintToken.LeftInline(48, EAllowShrinking::No);
	FName ContextName;
	do
	{
		++NextTemporaryContextSerial;
		ContextName = FName(*FString::Printf(
			TEXT("__CCS_Temporary_%s_%llu"),
			*HintToken,
			NextTemporaryContextSerial));
	}
	while (IsContextNameInUse(ContextName));

	UObject* DirectorOuter = PlayerCameraManager ? static_cast<UObject*>(PlayerCameraManager) : GetTransientPackage();
	const FName DirectorName = MakeUniqueObjectName(
		DirectorOuter,
		UComposableCameraDirector::StaticClass(),
		*FString::Printf(TEXT("Director_%s"), *ContextName.ToString()));
	UComposableCameraDirector* NewDirector = NewObject<UComposableCameraDirector>(
		DirectorOuter,
		UComposableCameraDirector::StaticClass(),
		DirectorName);
	if (!NewDirector)
	{
		return NAME_None;
	}

	int32 InsertIndex = INDEX_NONE;
	if (!InsertBelowContextName.IsNone())
	{
		const int32 ExistingAboveIdx = FindContextIndex(InsertBelowContextName);
		if (ExistingAboveIdx != INDEX_NONE && !Entries[ExistingAboveIdx].bIsBase)
		{
			InsertIndex = ExistingAboveIdx;
		}
	}

	FComposableCameraContextEntry& NewEntry = (InsertIndex != INDEX_NONE)
		? Entries.InsertDefaulted_GetRef(InsertIndex)
		: Entries.AddDefaulted_GetRef();
	NewEntry.Director = NewDirector;
	NewEntry.ContextName = ContextName;
	NewEntry.bIsBase = false;

	UE_LOG(LogComposableCameraSystem, Log, TEXT(
		"Pushed temporary camera context '%s'. Stack depth: %d."),
		*ContextName.ToString(),
		Entries.Num());
	return ContextName;
}

FName UComposableCameraContextStack::FindLowestExternalContextAbove(TConstArrayView<FName> OwnedContexts) const
{
	if (Entries.Num() <= 1)
	{
		return NAME_None;
	}

	int32 LowerBoundIndex = INDEX_NONE;
	for (int32 Index = 0; Index < Entries.Num(); ++Index)
	{
		if (Entries[Index].bIsBase)
		{
			LowerBoundIndex = Index;
		}
		else
		{
			const FName Candidate = Entries[Index].ContextName;
			if (!Candidate.IsNone() && OwnedContexts.Contains(Candidate))
			{
				LowerBoundIndex = Index;
			}
		}
	}

	for (int32 Index = FMath::Max(0, LowerBoundIndex + 1); Index < Entries.Num(); ++Index)
	{
		if (Entries[Index].bIsBase)
		{
			continue;
		}
		const FName Candidate = Entries[Index].ContextName;
		if (!Candidate.IsNone() && !OwnedContexts.Contains(Candidate))
		{
			return Candidate;
		}
	}
	return NAME_None;
}

void UComposableCameraContextStack::PopContext(
	FName ContextName,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams)
{
	const int32 Index = FindContextIndex(ContextName);
	if (Index == INDEX_NONE)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Cannot pop context '%s': not on the stack."),
			*ContextName.ToString());
		return;
	}

	// Prevent popping the base context or the last remaining context.
	if (Entries.Num() <= 1 || Entries[Index].bIsBase)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Cannot pop the base camera context '%s'."),
			*ContextName.ToString());
		return;
	}

	// If this is the active (top) context, use the transition flow.
	if (Index == Entries.Num() - 1)
	{
		PopActiveContextInternal(PlayerCameraManager, TransitionOverride, ActivationParams);
		return;
	}

	// Remove the logical entry now; captured subtrees keep their leaf owners.
	FComposableCameraContextEntry Entry = MoveTemp(Entries[Index]);
	Entries.RemoveAt(Index, 1, EAllowShrinking::No);
	RetireContext(MoveTemp(Entry));

	UE_LOG(LogComposableCameraSystem, Log, TEXT("Popped non-active camera context '%s'. Stack depth: %d."),
		*ContextName.ToString(), Entries.Num());
}

void UComposableCameraContextStack::PopContextWithTransitionInstance(
	FName ContextName,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams)
{
	const int32 Index = FindContextIndex(ContextName);
	if (Index == INDEX_NONE)
	{
		return;
	}
	if (Entries.Num() <= 1 || Entries[Index].bIsBase)
	{
		return;
	}
	if (Index == Entries.Num() - 1)
	{
		PopActiveContextInternal(PlayerCameraManager, nullptr, ActivationParams, TransitionInstance);
		return;
	}
	FComposableCameraContextEntry Entry = MoveTemp(Entries[Index]);
	Entries.RemoveAt(Index, 1, EAllowShrinking::No);
	RetireContext(MoveTemp(Entry));
}

void UComposableCameraContextStack::PopContextWithTransitionEvaluator(
	FName ContextName,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
	const FComposableCameraActivateParams& ActivationParams)
{
	const int32 Index = FindContextIndex(ContextName);
	if (Index == INDEX_NONE)
	{
		return;
	}
	if (Entries.Num() <= 1 || Entries[Index].bIsBase)
	{
		return;
	}
	if (Index == Entries.Num() - 1)
	{
		PopActiveContextInternal(PlayerCameraManager, nullptr, ActivationParams, nullptr, MoveTemp(TransitionEvaluator));
		return;
	}
	FComposableCameraContextEntry Entry = MoveTemp(Entries[Index]);
	Entries.RemoveAt(Index, 1, EAllowShrinking::No);
	RetireContext(MoveTemp(Entry));
}

void UComposableCameraContextStack::PopActiveContext(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams)
{
	if (Entries.Num() <= 1 || Entries.Last().bIsBase)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Cannot pop the base camera context."));
		return;
	}

	PopActiveContextInternal(PlayerCameraManager, TransitionOverride, ActivationParams);
}

void UComposableCameraContextStack::PopActiveContextInternal(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams,
	UComposableCameraTransitionBase* DirectTransitionInstance,
	TSharedPtr<FComposableCameraTransitionEvaluator> DirectTransitionEvaluator)
{
	check(Entries.Num() > 1);

	// B = active (top) context being popped.
	FComposableCameraContextEntry PoppedEntry = Entries.Last();
	Entries.RemoveAt(Entries.Num() - 1);

	// A = new active (top) context after pop.
	FComposableCameraContextEntry& ResumeEntry = Entries.Last();

	UE_LOG(LogComposableCameraSystem, Log, TEXT("Popping active context '%s'. Resuming '%s'. Stack depth: %d."),
		*PoppedEntry.ContextName.ToString(), *ResumeEntry.ContextName.ToString(), Entries.Num());

	// Determine the camera instance for the resume context.
	UComposableCameraInstance* ResumingCamera = ResumeEntry.Director->GetRunningCamera();
	if (!ResumingCamera || !PlayerCameraManager)
	{
		RetireContext(MoveTemp(PoppedEntry));
		return;
	}

	if (!ActivationParams.bPreserveCameraPose)
	{
		FTransform ForcedTransform = ActivationParams.InitialTransform;
		ResumingCamera->ForcePoses(ForcedTransform);
	}
	else if (ActivationParams.bUseInitialTransformRotation)
	{
		const FTransform ForcedTransform(
			ActivationParams.InitialTransform.GetRotation(),
			ResumingCamera->GetCameraPose().Position);
		ResumingCamera->ForcePoses(ForcedTransform);
	}

	if (DirectTransitionEvaluator)
	{
		ResumeEntry.Director->ResumeCurrentCameraWithReferenceSourceEvaluator(
			MoveTemp(DirectTransitionEvaluator),
			PoppedEntry.Director,
			ActivationParams.bFreezeSourceCamera);
		RetireContext(MoveTemp(PoppedEntry));
		return;
	}

	// Resolve transition through the five-tier chain unless an explicit runtime instance was supplied.
	UComposableCameraInstance* PoppedCamera = PoppedEntry.Director->GetRunningCamera();
	const UComposableCameraTypeAsset* SourceTypeAsset =
		PoppedCamera ? PoppedCamera->GetSourceTypeAsset() : nullptr;
	const UComposableCameraTypeAsset* TargetTypeAsset =
		ResumingCamera->GetSourceTypeAsset();
	UComposableCameraTransitionBase* ResolvedTransition = DirectTransitionInstance
		? DirectTransitionInstance
		: PlayerCameraManager->ResolveTransition(SourceTypeAsset, TargetTypeAsset, TransitionOverride);

	if (!ResolvedTransition)
	{
		UE_LOG(LogComposableCameraSystem, Log, TEXT("Context '%s' popped with camera cut (no transition)."),
			*PoppedEntry.ContextName.ToString());
		RetireContext(MoveTemp(PoppedEntry));
		return;
	}

	TSharedPtr<FComposableCameraTransitionEvaluator> PopTransitionEval =
		ResolvedTransition->BuildTransitionEvaluator(ResumeEntry.Director, PlayerCameraManager, /*bCloneLegacyUObject=*/true);

	ResumeEntry.Director->ResumeCurrentCameraWithReferenceSourceEvaluator(
		MoveTemp(PopTransitionEval),
		PoppedEntry.Director,
		ActivationParams.bFreezeSourceCamera);

	RetireContext(MoveTemp(PoppedEntry));
}

namespace
{
	bool HasRetainedCameraSource(const FComposableCameraContextEntry& Entry)
	{
		// Pruning can replace the original root while its enclosing reference
		// still applies this director's patches during a longer outer blend.
		const UComposableCameraEvaluationTree* Tree = Entry.Director ? Entry.Director->GetEvaluationTree() : nullptr;
		return Entry.RetiredRoot.IsValid() || (Tree && Tree->HasCapturedSnapshots());
	}
}

void UComposableCameraContextStack::RetireContext(FComposableCameraContextEntry Entry)
{
	if (!Entry.Director)
	{
		return;
	}

	if (UComposableCameraEvaluationTree* Tree = Entry.Director->GetEvaluationTree())
	{
		Entry.RetiredRoot = Tree->GetRootNode();
	}
	// Only the director's ownership is released. Captured trees retain cameras
	// until their final path disappears, including overlapping pop transitions.
	Entry.Director->DestroyAllCameras(/*bDestroyPatches=*/false);
	if (HasRetainedCameraSource(Entry))
	{
		PendingDestroyEntries.Add(MoveTemp(Entry));
	}
	else
	{
		Entry.Director->DestroyAllPatches();
	}
	PruneRetiredContexts();
}

void UComposableCameraContextStack::PruneRetiredContexts()
{
	while (true)
	{
		const int32 FoundIdx = PendingDestroyEntries.IndexOfByPredicate(
			[](const FComposableCameraContextEntry& Entry) { return !HasRetainedCameraSource(Entry); });
		if (FoundIdx == INDEX_NONE)
		{
			break;
		}
		FComposableCameraContextEntry Entry = MoveTemp(PendingDestroyEntries[FoundIdx]);
		PendingDestroyEntries.RemoveAt(FoundIdx, 1, EAllowShrinking::No);
		if (Entry.Director)
		{
			Entry.Director->DestroyAllPatches();
		}
	}
}

void UComposableCameraContextStack::DemoteNonTopTransientContextsToPending()
{
	// This is an activation operation, not steady-state evaluation. Snapshot
	// only identities so retirement callbacks cannot invalidate the worklist.
	// The usual small stack stays inline; deeper activation stacks may allocate.
	TArray<TWeakObjectPtr<UComposableCameraDirector>, TInlineAllocator<8>> Candidates;
	Candidates.Reserve(FMath::Max(Entries.Num() - 1, 0));
	for (int32 Index = Entries.Num() - 2; Index >= 0; --Index)
	{
		Candidates.Add(Entries[Index].Director.Get());
	}
	for (const TWeakObjectPtr<UComposableCameraDirector>& Candidate : Candidates)
	{
		UComposableCameraDirector* Director = Candidate.Get();
		if (!Director)
		{
			continue;
		}
		const int32 Index = Entries.IndexOfByPredicate(
			[Director](const FComposableCameraContextEntry& Entry)
			{
				return Entry.Director == Director;
			});
		// A callback may have removed/recreated this Context or made it active.
		// Newly added Directors are left to their own activation operation.
		if (Index == INDEX_NONE || Index == Entries.Num() - 1 || Entries[Index].bIsBase)
		{
			continue;
		}
		UComposableCameraInstance* Camera = Director->GetRunningCamera();
		if (IsValid(Camera) && Camera->IsTransient())
		{
			FComposableCameraContextEntry Entry = MoveTemp(Entries[Index]);
			Entries.RemoveAt(Index, 1, EAllowShrinking::No);
			RetireContext(MoveTemp(Entry));
		}
	}
}

UComposableCameraDirector* UComposableCameraContextStack::GetActiveDirector() const
{
	if (Entries.Num() > 0)
	{
		return Entries.Last().Director;
	}
	return nullptr;
}

UComposableCameraDirector* UComposableCameraContextStack::GetDirectorForContext(FName ContextName) const
{
	const int32 Index = FindContextIndex(ContextName);
	if (Index != INDEX_NONE)
	{
		return Entries[Index].Director;
	}
	return nullptr;
}

FName UComposableCameraContextStack::GetContextNameForDirector(const UComposableCameraDirector* Director) const
{
	for (const FComposableCameraContextEntry& Entry : Entries)
	{
		if (Director && Entry.Director.Get() == Director)
		{
			return Entry.ContextName;
		}
	}
	return NAME_None;
}

UComposableCameraInstance* UComposableCameraContextStack::GetRunningCamera() const
{
	if (UComposableCameraDirector* Director = GetActiveDirector())
	{
		return Director->GetRunningCamera();
	}
	return nullptr;
}

FName UComposableCameraContextStack::GetActiveContextName() const
{
	if (Entries.Num() > 0)
	{
		return Entries.Last().ContextName;
	}
	return NAME_None;
}

DECLARE_CYCLE_STAT(TEXT("ContextStack Evaluate"), STAT_CCS_ContextStack_Evaluate, STATGROUP_CCS);

FComposableCameraPose UComposableCameraContextStack::Evaluate(float DeltaTime)
{
	FComposableCameraPose ResultPose;
	EvaluateInto(DeltaTime, ResultPose);
	return ResultPose;
}

void UComposableCameraContextStack::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_ContextStack_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_ContextStack_Evaluate);

	if (Entries.Num() == 0)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("Context stack is empty."));
		OutPose = FComposableCameraPose{};
		return;
	}

	UComposableCameraDirector* ActiveDirector = GetActiveDirector();
	if (!ActiveDirector)
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT("Active context '%s' has no Director."),
			*Entries.Last().ContextName.ToString());
		OutPose = FComposableCameraPose{};
		return;
	}

	ActiveDirector->EvaluateInto(DeltaTime, OutPose);

	if (Entries.Num() > 1 && !Entries.Last().bIsBase && GetActiveDirector() == ActiveDirector)
	{
		UComposableCameraInstance* RunningCamera = ActiveDirector->GetRunningCamera();
		if (IsValid(RunningCamera) && RunningCamera->IsTransient() && RunningCamera->IsFinished())
		{
			FName PoppedName = Entries.Last().ContextName;
			UE_LOG(LogComposableCameraSystem, Log, TEXT("Context '%s' auto-popping (camera finished)."),
				*PoppedName.ToString());

			AComposableCameraPlayerCameraManager* PCM = Cast<AComposableCameraPlayerCameraManager>(GetOuter());
			PopActiveContextInternal(PCM, nullptr);
		}
	}

	for (int32 Index = Entries.Num() - 1; Index >= 0; --Index)
	{
		if (!Entries.IsValidIndex(Index))
		{
			continue;
		}
		UComposableCameraDirector* Director = Entries[Index].Director;
		if (Director)
		{
			if (UComposableCameraEvaluationTree* Tree = Director->GetEvaluationTree())
			{
				Tree->PruneFinishedTransitions();
			}
		}
	}

	PruneRetiredContexts();
}

void UComposableCameraContextStack::BuildDebugSnapshot(FComposableCameraContextStackSnapshot& OutSnapshot) const
{
#if !UE_BUILD_SHIPPING
	OutSnapshot.Contexts.Reset();
	OutSnapshot.LiveStackDepth     = Entries.Num();
	OutSnapshot.PendingDestroyCount = PendingDestroyEntries.Num();
	OutSnapshot.AutoDirectorSummary.Reset();
	if (const AComposableCameraPlayerCameraManager* OwningPCM = Cast<AComposableCameraPlayerCameraManager>(GetOuter()))
	{
		if (const UComposableCameraAutoDirectorComponent* AutoDir = UComposableCameraAutoDirectorComponent::FindForCameraManager(OwningPCM))
		{
			OutSnapshot.AutoDirectorSummary = AutoDir->BuildDebugSummary();
		}
	}

	OutSnapshot.Contexts.Reserve(Entries.Num() + PendingDestroyEntries.Num());

	// Live entries emitted top ->base so the visual layout reads "active at the
	// top, base at the bottom" for every consumer (panel + showdebug + dumps).
	for (int32 i = Entries.Num() - 1; i >= 0; --i)
	{
		const FComposableCameraContextEntry& Entry = Entries[i];
		FComposableCameraContextSnapshot Snap;
		Snap.ContextName       = Entry.ContextName;
		Snap.bIsActive         = (i == Entries.Num() - 1);
		Snap.bIsBase           = Entry.bIsBase || (i == 0);
		Snap.bIsPendingDestroy = false;
		if (Entry.Director)
		{
			Entry.Director->BuildDebugSnapshot(Snap);
		}
		OutSnapshot.Contexts.Add(MoveTemp(Snap));
	}

	// Pending-destroy entries. Still evaluating through reference leaves,
	// shown after the live stack so the reader sees them "trailing off".
	for (const FComposableCameraContextEntry& Entry : PendingDestroyEntries)
	{
		FComposableCameraContextSnapshot Snap;
		Snap.ContextName       = Entry.ContextName;
		Snap.bIsActive         = false;
		Snap.bIsBase           = false;
		Snap.bIsPendingDestroy = true;
		if (Entry.Director)
		{
			Entry.Director->BuildDebugSnapshot(Snap);
		}
		OutSnapshot.Contexts.Add(MoveTemp(Snap));
	}
#else
	(void)OutSnapshot;
#endif
}

void UComposableCameraContextStack::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraContextStack* This = CastChecked<UComposableCameraContextStack>(InThis);
	for (FComposableCameraContextEntry& Entry : This->Entries)
	{
		Collector.AddReferencedObject(Entry.Director);
	}
	for (FComposableCameraContextEntry& Entry : This->PendingDestroyEntries)
	{
		Collector.AddReferencedObject(Entry.Director);
	}
	Super::AddReferencedObjects(InThis, Collector);
}

int32 UComposableCameraContextStack::FindContextIndex(FName ContextName) const
{
	for (int32 i = 0; i < Entries.Num(); ++i)
	{
		if (Entries[i].ContextName == ContextName)
		{
			return i;
		}
	}
	return INDEX_NONE;
}

bool UComposableCameraContextStack::IsContextNameInUse(FName ContextName) const
{
	if (FindContextIndex(ContextName) != INDEX_NONE)
	{
		return true;
	}

	return PendingDestroyEntries.ContainsByPredicate(
		[ContextName](const FComposableCameraContextEntry& Entry)
		{
			return Entry.ContextName == ContextName;
		});
}
