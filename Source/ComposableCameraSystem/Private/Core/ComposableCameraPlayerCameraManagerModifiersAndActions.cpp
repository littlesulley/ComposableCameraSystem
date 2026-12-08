// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraSystemModule.h"
#include "Actions/ComposableCameraActionBase.h"
#include "Camera/CameraComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraModifierManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraTrace.h"
#include "Utils/ComposableCameraProjectSettings.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/PostProcessUtils.h"
#include "Engine/World.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraViewTargetProxyNode.h"
#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"


void AComposableCameraPlayerCameraManager::AddModifier(UComposableCameraNodeModifierDataAsset* ModifierAsset)
{
	if (!ModifierManager)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"AddModifier: ModifierManager is null. Aborting."));
		return;
	}
	ModifierManager->AddModifier(ModifierAsset);
	OnModifierChanged();
}

void AComposableCameraPlayerCameraManager::RemoveModifier(UComposableCameraNodeModifierDataAsset* ModifierAsset)
{
	if (!ModifierManager)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"RemoveModifier: ModifierManager is null. Aborting."));
		return;
	}
	ModifierManager->RemoveModifier(ModifierAsset);
	OnModifierChanged();
}

void AComposableCameraPlayerCameraManager::ReplaceModifiers(
	TConstArrayView<UComposableCameraNodeModifierDataAsset*> ModifierAssetsToRemove,
	TConstArrayView<UComposableCameraNodeModifierDataAsset*> ModifierAssetsToAdd,
	bool bReactivateCurrentCamera)
{
	if (!ModifierManager)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ReplaceModifiers: ModifierManager is null. Aborting."));
		return;
	}

	bool bChanged = false;
	for (UComposableCameraNodeModifierDataAsset* ModifierAsset : ModifierAssetsToRemove)
	{
		if (ModifierAsset)
		{
			ModifierManager->RemoveModifier(ModifierAsset);
			bChanged = true;
		}
	}
	for (UComposableCameraNodeModifierDataAsset* ModifierAsset : ModifierAssetsToAdd)
	{
		if (ModifierAsset)
		{
			ModifierManager->AddModifier(ModifierAsset);
			bChanged = true;
		}
	}

	if (bChanged && bReactivateCurrentCamera)
	{
		OnModifierChanged();
	}
}

void AComposableCameraPlayerCameraManager::RefreshEffectiveModifierSelection()
{
	if (!ModifierManager)
	{
		return;
	}
	LastModifierDecision.Reset();
	LastModifierDecisionCamera.Reset();
	if (IsValid(RunningCamera))
	{
		(void)ModifierManager->GetModifierData().UpdateEffectiveModifiers(RunningCamera);
		return;
	}
	ModifierManager->GetModifierData().GetEffectiveModifiers().Reset();
}

void AComposableCameraPlayerCameraManager::ApplyModifiers(
	UComposableCameraInstance* Camera,
	bool bRefreshModifierData,
	bool bApplyNodeTemplateModifiers,
	bool bApplyLegacyBlueprintModifiers)
{
	if (!IsValid(Camera) || Camera->IsRetired() || !ModifierManager)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ApplyModifiers: aborting (Camera=%s, ModifierManager=%s)."),
			IsValid(Camera) ? TEXT("valid") : TEXT("null/invalid"),
			ModifierManager ? TEXT("valid") : TEXT("null"));
		return;
	}

	if (bRefreshModifierData)
	{
		ModifierManager->GetModifierData().UpdateEffectiveModifiers(Camera);
	}

	const auto& Modifiers = ModifierManager->GetModifierData().EffectiveModifiers;
	Camera->ApplyEffectiveModifiers(Modifiers, bApplyNodeTemplateModifiers, bApplyLegacyBlueprintModifiers);
}

void AComposableCameraPlayerCameraManager::OnModifierChanged()
{
	if (!RunningCamera || !ModifierManager)
	{
		return;
	}

	const FComposableCameraModifierUpdateResult UpdateResult =
		ModifierManager->GetModifierData().UpdateEffectiveModifiers(RunningCamera);
	LastModifierDecisionCamera = RunningCamera;
	LastModifierDecision = UpdateResult.bChanged
		? TEXT("Effective Modifier Changed")
		: TEXT("No Effective Change");

	if (UpdateResult.bChanged
		&& !RunningCamera->IsTransient() /* Modifiers are only applicable for non-transient cameras. */)
	{
		if (!UpdateResult.bRequiresCameraReactivation)
		{
			LastModifierDecision = TEXT("In Place: Property Winner Changed");
			RunningCamera->ReconcileInPlaceEffectiveModifiersFromAssets(
				ModifierManager->GetModifierData().EffectiveModifiers);
			return;
		}

		UComposableCameraTransitionBase* Transition = UpdateResult.CameraTransition;
		if (!Transition && RunningCamera->GetEnterTransition())
		{
			Transition = DuplicateObject(RunningCamera->GetEnterTransition(), this);
		}
		RunningCamera = ReactivateCurrentCamera(Transition);
		LastModifierDecisionCamera = RunningCamera;
		LastModifierDecision = UpdateResult.ReactivationReason.IsEmpty()
			? TEXT("Reactivated: Legacy Modifier Changed")
			: FString::Printf(TEXT("Reactivated: %s"),
				*UpdateResult.ReactivationReason);
	}
	else if (UpdateResult.bChanged)
	{
		LastModifierDecision = TEXT("Transient Camera: Modifier Skipped");
	}
}

FString AComposableCameraPlayerCameraManager::GetRunningCameraModifierDecision() const
{
	return RunningCamera && LastModifierDecisionCamera.Get() == RunningCamera
		? LastModifierDecision
		: FString();
}

void AComposableCameraPlayerCameraManager::BindCameraActionToRunningCamera(UComposableCameraActionBase* Action)
{
	if (!Action || !RunningCamera)
	{
		return;
	}
	if (Action->bOnlyForCurrentCamera)
	{
		Action->BindScopedCamera(RunningCamera);
	}
	switch (Action->ExecutionType)
	{
	case EComposableCameraActionExecutionType::PreCameraTick:
	case EComposableCameraActionExecutionType::PostCameraTick:
		RunningCamera->RegisterCameraAction(Action);
		break;
	case EComposableCameraActionExecutionType::PreNodeTick:
	case EComposableCameraActionExecutionType::PostNodeTick:
		RunningCamera->RegisterNodeAction(Action);
		break;
	}
}

UComposableCameraActionBase* AComposableCameraPlayerCameraManager::AddCameraAction(
	TSubclassOf<UComposableCameraActionBase> ActionClass, bool bOnlyForCurrentCamera)
{
	if (!ActionClass)
	{
		return nullptr;
	}
	return RegisterCameraActionInstance(
		NewObject<UComposableCameraActionBase>(this, ActionClass),
		bOnlyForCurrentCamera);
}

UComposableCameraActionBase* AComposableCameraPlayerCameraManager::AddCameraActionFromAsset(
	UComposableCameraActionTypeAsset* ActionAsset,
	const FComposableCameraParameterBlock& Parameters,
	bool bOnlyForCurrentCamera)
{
	return RegisterCameraActionInstance(
		IsValid(ActionAsset) ? ActionAsset->CreateAction(this, Parameters) : nullptr,
		bOnlyForCurrentCamera);
}

UComposableCameraActionBase* AComposableCameraPlayerCameraManager::RegisterCameraActionInstance(
	UComposableCameraActionBase* Action, bool bOnlyForCurrentCamera)
{
	if (!IsValid(Action))
	{
		return nullptr;
	}
	if ((Action->ExpirationType & static_cast<uint8>(EComposableCameraActionExpirationType::Duration))
		&& Action->Duration <= 0.f)
	{
		return nullptr;
	}
	Action->bOnlyForCurrentCamera = bOnlyForCurrentCamera;
	Action->PlayerCameraManager = this;

	if (Action->bExclusiveByClass)
	{
		ExpireCameraAction(Action->GetClass());
	}

	if (bIsUpdatingActions)
	{
		// Re-entrant call from inside `UpdateActions`'s range-for over
		// `CameraActions`. Mutating the TSet now would invalidate the iterator.
		// Defer to the post-loop pending-add sweep. Add to TSet + Bind
		// happen there, so the new Action takes effect on the NEXT frame
		// (it does not retroactively join the iteration that spawned it,
		// which is the correct semantic -`OnCanExecute` would have to
		// re-run on the same frame to honour the spawn, which we'd never
		// promise).
		CameraActionsPendingAddScratch.AddUnique(Action);
		return Action;
	}

	CameraActions.Add(Action);
	BindCameraActionToRunningCamera(Action);
	return Action;
}

UComposableCameraActionBase* AComposableCameraPlayerCameraManager::FindCameraAction(
	TSubclassOf<UComposableCameraActionBase> ActionClass)
{
	for (UComposableCameraActionBase* Action : CameraActions)
	{
		if (Action && Action->GetClass() == ActionClass)
		{
			return Action;
		}
	}
	return nullptr;
}

void AComposableCameraPlayerCameraManager::UnbindCameraActionFromCamera(UComposableCameraActionBase* Action)
{
	if (!Action)
	{
		return;
	}
	auto UnbindEvaluator = [Action](FComposableCameraEvaluator& Eval)
	{
		Eval.UnregisterCameraAction(Action);
		Eval.UnregisterNodeAction(Action);
	};
	if (RunningCamera)
	{
		UnbindEvaluator(RunningCamera->GetEvaluator());
	}
	for (const TWeakPtr<FComposableCameraEvaluator>& WeakEval : RegisteredEvaluators)
	{
		if (TSharedPtr<FComposableCameraEvaluator> Eval = WeakEval.Pin())
		{
			UnbindEvaluator(*Eval);
		}
	}
}

void AComposableCameraPlayerCameraManager::RemoveCameraAction(UComposableCameraActionBase* Action)
{
	if (!Action)
	{
		return;
	}
	// Always do the unbind. That side is safe regardless of context.
	UnbindCameraActionFromCamera(Action);

	if (bIsUpdatingActions)
	{
		// Re-entrant call from inside `UpdateActions`'s range-for over
		// `CameraActions` (e.g. an Action's `OnCanExecute` callback decided
		// to remove itself, remove a sibling, or remove an action it just
		// spawned this same frame).
		//
		// Same-frame add-then-remove ordering: if `Action` was just queued
		// by a re-entrant `AddCameraAction` and hasn't reached the
		// `CameraActions` TSet yet, it lives only in
		// `CameraActionsPendingAddScratch`. Drop it from there and bail -
		// the post-loop pending-add sweep would otherwise still bind it
		// (the removal sweep can't catch it because it isn't in
		// `CameraActions` yet), defying the user's "remove" semantic.
		// `RemoveSingleSwap` returns 0 if not found, in which case the
		// Action is a normal CameraActions member and follows the regular
		// deferred-remove path.
		if (CameraActionsPendingAddScratch.RemoveSingleSwap(Action) > 0)
		{
			return;
		}

		// Mutating the TSet now would invalidate the iterator and crash on
		// the next advance. Defer to the post-loop scratch sweep.
		// AddUnique because the canonical !OnCanExecute branch in
		// UpdateActions may have already added this same Action to the
		// scratch.
		CameraActionsRemovalScratch.AddUnique(Action);
		return;
	}

	// Non-re-entrant path: do the full "remove and forget" public-API
	// semantic. FindCameraAction will no longer return this Action, and
	// BindCameraActionsForNewCamera will not re-bind it on the next camera
	// switch.
	CameraActions.Remove(Action);
}

void AComposableCameraPlayerCameraManager::ExpireCameraAction(TSubclassOf<UComposableCameraActionBase> ActionClass)
{
	if (!*ActionClass)
	{
		return;
	}
	for (UComposableCameraActionBase* Action : CameraActions)
	{
		if (Action && Action->IsA(ActionClass))
		{
			Action->ExpireAction();
		}
	}
	for (UComposableCameraActionBase* PendingAction : CameraActionsPendingAddScratch)
	{
		if (PendingAction && PendingAction->IsA(ActionClass))
		{
			PendingAction->ExpireAction();
		}
	}
}

void AComposableCameraPlayerCameraManager::BindCameraActionsForNewCamera(UComposableCameraInstance* Camera)
{
	if (!Camera)
	{
		return;
	}
	for (UComposableCameraActionBase* Action : GetCameraActions())
	{
		if (!Action || Action->bOnlyForCurrentCamera)
		{
			continue;
		}

		switch (Action->ExecutionType)
		{
		case EComposableCameraActionExecutionType::PreCameraTick:
		case EComposableCameraActionExecutionType::PostCameraTick:
			Camera->RegisterCameraAction(Action);
			break;
		case EComposableCameraActionExecutionType::PreNodeTick:
		case EComposableCameraActionExecutionType::PostNodeTick:
			Camera->RegisterNodeAction(Action);
			break;
		}
	}
}

const TSet<TObjectPtr<UComposableCameraActionBase>>& AComposableCameraPlayerCameraManager::GetCameraActions()
{
	return CameraActions;
}

