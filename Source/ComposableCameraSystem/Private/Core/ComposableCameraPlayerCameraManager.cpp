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
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraViewTargetProxyNode.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"


AComposableCameraPlayerCameraManager::AComposableCameraPlayerCameraManager(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	ContextStack = CreateDefaultSubobject<UComposableCameraContextStack>(TEXT("ContextStack"));
	ModifierManager = CreateDefaultSubobject<UComposableCameraModifierManager>(TEXT("ModifierManager"));
	GlobalPatchManager = CreateDefaultSubobject<UComposableCameraPatchManager>(TEXT("GlobalPatchManager"));
}

void AComposableCameraPlayerCameraManager::PopCameraContext(
	FName ContextName,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams)
{
	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"PopCameraContext: ContextStack is null. Aborting."));
		return;
	}
	UComposableCameraInstance* PreviousCamera = RunningCamera;
	ContextStack->PopContext(ContextName, this, TransitionOverride, ActivationParams);
	if (ContextName == ImplicitViewTargetContextName)
	{
		ImplicitViewTargetContextName = NAME_None;
		PendingImplicitViewTarget.Reset();
	}
	RunningCamera = ContextStack->GetRunningCamera();
	if (RunningCamera != PreviousCamera)
	{
		OnModifierChanged();
	}
}

void AComposableCameraPlayerCameraManager::TerminateCurrentCamera(
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams)
{
	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"TerminateCurrentCamera: ContextStack is null. Aborting."));
		return;
	}
	const FName ActiveName = ContextStack->GetActiveContextName();
	UComposableCameraInstance* PreviousCamera = RunningCamera;
	ContextStack->PopActiveContext(this, TransitionOverride, ActivationParams);
	if (ActiveName == ImplicitViewTargetContextName && !ContextStack->GetDirectorForContext(ImplicitViewTargetContextName))
	{
		ImplicitViewTargetContextName = NAME_None;
		PendingImplicitViewTarget.Reset();
	}
	RunningCamera = ContextStack->GetRunningCamera();
	if (RunningCamera != PreviousCamera)
	{
		OnModifierChanged();
	}
}

int32 AComposableCameraPlayerCameraManager::GetContextStackDepth() const
{
	return ContextStack ? ContextStack->GetStackDepth() : 0;
}

FName AComposableCameraPlayerCameraManager::GetActiveContextName() const
{
	return ContextStack ? ContextStack->GetActiveContextName() : NAME_None;
}

void AComposableCameraPlayerCameraManager::SetExplicitViewTargetDirector(UComposableCameraDirector* InDirector)
{
	ExplicitViewTargetDirector = InDirector;
}

void AComposableCameraPlayerCameraManager::ClearExplicitViewTargetDirector(UComposableCameraDirector* InDirector)
{
	if (ExplicitViewTargetDirector.Get() == InDirector)
	{
		ExplicitViewTargetDirector.Reset();
	}
}

void AComposableCameraPlayerCameraManager::PushSuppressImplicitViewTargetActivation()
{
	++ImplicitViewTargetSuppressionCount;
}

void AComposableCameraPlayerCameraManager::PopSuppressImplicitViewTargetActivation()
{
	ImplicitViewTargetSuppressionCount = FMath::Max(0, ImplicitViewTargetSuppressionCount - 1);
}

FName AComposableCameraPlayerCameraManager::PushTemporaryCameraContext(FName DebugNameHint)
{
	return ContextStack
		? ContextStack->PushTemporaryContext(this, DebugNameHint)
		: NAME_None;
}

void AComposableCameraPlayerCameraManager::BeginPlay()
{
	Super::BeginPlay();
}

void AComposableCameraPlayerCameraManager::InitializeFor(APlayerController* PlayerController)
{
	QueuedCameraEvents.Reserve(8);
	const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
	LoadedTransitionTable = Settings->TransitionTable.LoadSynchronous();
	if (LoadedTransitionTable)
	{
		LoadedTransitionTable->PreloadPresets();
	}
	if (!Settings->TransitionTable.IsNull() && !LoadedTransitionTable)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("Could not load configured TransitionTable '%s'. Camera transition defaults will be used."),
			*Settings->TransitionTable.ToSoftObjectPath().ToString());
	}

	Super::InitializeFor(PlayerController);
	bHasLastDesiredView = false;
	bLastDesiredViewHadPostProcess = true;

	// Push the base context. The first entry in project settings.
	// Done here (not BeginPlay) because InitializeFor runs during PostInitializeComponents,
	// which is before any actor's BeginPlay. This ensures the base context exists when
	// gameplay code calls ActivateCamera in their BeginPlay.
	if (Settings->ContextNames.Num() > 0)
	{
		ContextStack->EnsureContext(this, Settings->ContextNames[0]);
	}
	else
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("No context names in project settings. Define at least one context (the base gameplay context)."));
	}
}

void AComposableCameraPlayerCameraManager::RegisterEvaluatorForEvaluation(const TWeakPtr<FComposableCameraEvaluator>& Evaluator)
{
	if (Evaluator.IsValid())
	{
		RegisteredEvaluators.AddUnique(Evaluator);
	}
}

void AComposableCameraPlayerCameraManager::ReconcileCameraEvaluation()
{
	for (int32 Index = RegisteredEvaluators.Num() - 1; Index >= 0; --Index)
	{
		TSharedPtr<FComposableCameraEvaluator> Evaluator = RegisteredEvaluators[Index].Pin();
		if (!Evaluator.IsValid())
		{
			RegisteredEvaluators.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
		else if (Evaluator->IsEvaluationActive() && Evaluator->LastTickedFrameCounter != GFrameCounter)
		{
			Evaluator->StopEvaluation();
		}
	}
}

void AComposableCameraPlayerCameraManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	bCameraEventsClosed = true;
	QueuedCameraEvents.Reset();
	if (GlobalPatchManager)
	{
		GlobalPatchManager->DestroyAll();
	}
	for (const TWeakPtr<FComposableCameraEvaluator>& EvaluatorWeak : RegisteredEvaluators)
	{
		if (TSharedPtr<FComposableCameraEvaluator> Evaluator = EvaluatorWeak.Pin())
		{
			Evaluator->StopEvaluation();
		}
	}
	RegisteredEvaluators.Reset();
	Super::EndPlay(EndPlayReason);
}

void AComposableCameraPlayerCameraManager::ConstructImplicitViewTargetCamera(UComposableCameraInstance* Camera)
{
	if (!Camera)
	{
		return;
	}
	AActor* TargetActor = PendingImplicitViewTarget.Get();
	if (!TargetActor)
	{
		return;
	}

	Camera->GetCameraNodes().Empty();
	Camera->GetComputeNodes().Empty();

	UComposableCameraViewTargetProxyNode* ProxyNode =
		NewObject<UComposableCameraViewTargetProxyNode>(Camera);
	ProxyNode->SetViewTargetActor(TargetActor);
	Camera->GetCameraNodes().Add(ProxyNode);
	Camera->InitializeNodes();
}

void AComposableCameraPlayerCameraManager::SetViewTarget(AActor* NewViewTarget,
	FViewTargetTransitionParams TransitionParams)
{
	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("SetViewTarget called: NewViewTarget='%s'"),
		NewViewTarget ? *NewViewTarget->GetName() : TEXT("(null)"));

	// Guard against re-entrant calls. When we call ActivateNewCamera below,
	// the Director's internal bookkeeping may trigger Super::SetViewTarget,
	// which must not recurse back into implicit activation.
	if (bIsImplicitlyActivating)
	{
		Super::SetViewTarget(NewViewTarget, TransitionParams);
		return;
	}

	if (ImplicitViewTargetSuppressionCount > 0)
	{
		Super::SetViewTarget(NewViewTarget, FViewTargetTransitionParams());
		return;
	}

	// Always pass through to Super with EMPTY transition params. We never
	// want the PCM's built-in PendingViewTarget blend. CCS handles all
	// blending through its own evaluation tree and transition system.
	// This keeps the PCM's ViewTarget in sync for external queries.
	Super::SetViewTarget(NewViewTarget, FViewTargetTransitionParams());

	// Only create a proxy for actors that have a top-level UCameraComponent -
	// one that IS the root component or is a direct child of root. This filters
	// out internal camera components buried inside other components (e.g.,
	// GameplayCameraComponent's OutputCameraComponent, which is a grandchild).
	UCameraComponent* ImplicitCameraComp = NewViewTarget
		? Cast<UCameraComponent>(NewViewTarget->GetRootComponent())
		: nullptr;
	if (!ImplicitCameraComp && NewViewTarget)
	{
		if (USceneComponent* Root = NewViewTarget->GetRootComponent())
		{
			TArray<USceneComponent*> RootChildren;
			Root->GetChildrenComponents(false, RootChildren);
			for (USceneComponent* Child : RootChildren)
			{
				if (UCameraComponent* Cam = Cast<UCameraComponent>(Child))
				{
					ImplicitCameraComp = Cam;
					break;
				}
			}
		}
	}

	if (!ImplicitCameraComp)
	{
		// Switching back to a non-camera actor (e.g. PlayerPawn) pops any
		// standalone implicit ViewTarget temporary context so the underlying
		// gameplay camera seamlessly resumes instead of staying hijacked.
		if (!ImplicitViewTargetContextName.IsNone()
			&& ContextStack
			&& ContextStack->GetDirectorForContext(ImplicitViewTargetContextName))
		{
			TGuardValue<bool> ReentrancyGuard(bIsImplicitlyActivating, true);
			TSharedPtr<FComposableCameraTransitionEvaluator> ReturnTransitionEval;
			if (TransitionParams.BlendTime > 0.f)
			{
				ReturnTransitionEval = UComposableCameraViewTargetTransition::BuildEvaluatorFromViewTargetParams(
					TransitionParams, this, this);
			}
			const FName ContextToPop = ImplicitViewTargetContextName;
			ImplicitViewTargetContextName = NAME_None;
			PendingImplicitViewTarget.Reset();
			UComposableCameraInstance* PreviousCamera = RunningCamera;
			ContextStack->PopContextWithTransitionEvaluator(ContextToPop, this, MoveTemp(ReturnTransitionEval));
			RunningCamera = ContextStack->GetRunningCamera();
			if (RunningCamera != PreviousCamera)
			{
				OnModifierChanged();
			}
		}
		return;
	}

	UComposableCameraDirector* ActiveDirector = ResolveActiveDirectorOrFallback(TEXT("SetViewTarget"));
	if (!ActiveDirector)
	{
		return;
	}

	TGuardValue<bool> ReentrancyGuard(bIsImplicitlyActivating, true);

	FComposableCameraActivateParams ActivationParams;

	// Convert FViewTargetTransitionParams to a zero-UObject CCS transition evaluator.
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator;
	if (TransitionParams.BlendTime > 0.f)
	{
		TransitionEvaluator = UComposableCameraViewTargetTransition::BuildEvaluatorFromViewTargetParams(
			TransitionParams, this, this);
	}

	PendingImplicitViewTarget = NewViewTarget;
	FOnCameraFinishConstructed ConstructDelegate;
	ConstructDelegate.BindDynamic(this, &AComposableCameraPlayerCameraManager::ConstructImplicitViewTargetCamera);

	UComposableCameraInstance* ProxyCamera = nullptr;
	if (ExplicitViewTargetDirector.IsValid() && ActiveDirector == ExplicitViewTargetDirector.Get())
	{
		ProxyCamera = ActiveDirector->ActivateNewCameraWithTransitionEvaluator(
			this,
			AComposableCameraCameraBase::StaticClass(),
			MoveTemp(TransitionEvaluator),
			ActivationParams,
			ConstructDelegate);
	}
	else
	{
		UComposableCameraDirector* ImplicitDirector = (!ImplicitViewTargetContextName.IsNone() && ContextStack)
			? ContextStack->GetDirectorForContext(ImplicitViewTargetContextName)
			: nullptr;
		if (ImplicitDirector && ImplicitDirector == ActiveDirector)
		{
			ProxyCamera = ImplicitDirector->ActivateNewCameraWithTransitionEvaluator(
				this,
				AComposableCameraCameraBase::StaticClass(),
				MoveTemp(TransitionEvaluator),
				ActivationParams,
				ConstructDelegate);
		}
		else
		{
			if (ImplicitDirector && ContextStack)
			{
				ContextStack->PopContext(ImplicitViewTargetContextName, this);
				ImplicitViewTargetContextName = NAME_None;
				ActiveDirector = ResolveActiveDirectorOrFallback(TEXT("SetViewTarget"));
			}

			const FName TempContextName = ContextStack
				? ContextStack->PushTemporaryContext(this, TEXT("ImplicitViewTarget"))
				: NAME_None;
			UComposableCameraDirector* NewImplicitDirector = (!TempContextName.IsNone() && ContextStack)
				? ContextStack->GetDirectorForContext(TempContextName)
				: nullptr;
			if (NewImplicitDirector && ActiveDirector)
			{
				ProxyCamera = NewImplicitDirector->ActivateNewCameraWithReferenceSourceAndEvaluator(
					this,
					AComposableCameraCameraBase::StaticClass(),
					MoveTemp(TransitionEvaluator),
					ActivationParams,
					ConstructDelegate,
					ActiveDirector);
				if (ProxyCamera)
				{
					ImplicitViewTargetContextName = TempContextName;
				}
				else
				{
					ContextStack->PopContext(TempContextName, this);
				}
			}
			else if (ActiveDirector)
			{
				ProxyCamera = ActiveDirector->ActivateNewCameraWithTransitionEvaluator(
					this,
					AComposableCameraCameraBase::StaticClass(),
					MoveTemp(TransitionEvaluator),
					ActivationParams,
					ConstructDelegate);
			}
		}
	}

	if (!ProxyCamera)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SetViewTarget: Failed to create proxy camera for '%s'."),
			*NewViewTarget->GetName());
		RunningCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
		return;
	}

	{
		const FName DesiredName(*FString::Printf(TEXT("ViewTargetProxy_%s"),
			*NewViewTarget->GetName()));
		const FName UniqueName = MakeUniqueObjectName(
			ProxyCamera->GetOuter(), ProxyCamera->GetClass(), DesiredName);
		ProxyCamera->Rename(*UniqueName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
	}

	SetCameraPreBeginplayEvent(ProxyCamera, ConstructDelegate);
	UComposableCameraInstance* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;

	UE_LOG(LogComposableCameraSystem, Log,
		TEXT("SetViewTarget: Implicitly activated proxy camera for '%s' (BlendTime=%.2fs)."),
		*NewViewTarget->GetName(), TransitionParams.BlendTime);
}

void AComposableCameraPlayerCameraManager::ProcessViewRotation(float DeltaTime, FRotator& OutViewRotation,
	FRotator& OutDeltaRot)
{
	Super::ProcessViewRotation(DeltaTime, OutViewRotation, OutDeltaRot);
}


UComposableCameraDirector* AComposableCameraPlayerCameraManager::GetActiveDirectorSafe() const
{
	return ContextStack ? ContextStack->GetActiveDirector() : nullptr;
}

UComposableCameraDirector* AComposableCameraPlayerCameraManager::ResolveActiveDirectorOrFallback(const TCHAR* Caller)
{
	if (UComposableCameraDirector* Active = GetActiveDirectorSafe())
	{
		return Active;
	}

	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Error, TEXT(
			"%s: ContextStack is null. Cannot resolve a director."), Caller);
		return nullptr;
	}

	// Fall back to the project-settings base context (first configured name).
	const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
	if (Settings && Settings->ContextNames.Num() > 0)
	{
		if (UComposableCameraDirector* Base = ContextStack->EnsureContext(this, Settings->ContextNames[0]))
		{
			return Base;
		}
	}

	UE_LOG(LogComposableCameraSystem, Error, TEXT(
		"%s: no active director and no fallback base context available. "
		"Ensure at least one context name is configured in Project Settings > Composable Camera System."),
		Caller);
	return nullptr;
}

UComposableCameraInstance* AComposableCameraPlayerCameraManager::ActivateNewCamera(
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	UComposableCameraTransitionDataAsset* Transition,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent,
	FName ContextName)
{
	UComposableCameraTransitionBase* RawTransition =
		(Transition && Transition->Transition) ? Transition->Transition.Get() : nullptr;
	return ActivateNewCamera(
		CameraClass,
		RawTransition,
		ActivationParams,
		OnPreBeginplayEvent,
		ContextName);
}

void AComposableCameraPlayerCameraManager::SetCameraPreBeginplayEvent(
	UComposableCameraInstance* Camera,
	const FOnCameraFinishConstructed& Event)
{
	// Activation-time bookkeeping: weak keys must not accumulate after camera GC.
	for (auto It = PreBeginplayEventsByCamera.CreateIterator(); It; ++It)
	{
		if (!It.Key().IsValid())
		{
			It.RemoveCurrent();
		}
	}

	if (!IsValid(Camera))
	{
		return;
	}

	if (Event.IsBound())
	{
		PreBeginplayEventsByCamera.Add(Camera, Event);
	}
	else
	{
		PreBeginplayEventsByCamera.Remove(Camera);
	}
}

UComposableCameraInstance* AComposableCameraPlayerCameraManager::ReactivateCurrentCamera(UComposableCameraTransitionBase* Transition)
{
	if (!RunningCamera)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("ReactivateCurrentCamera: no running camera."));
		return nullptr;
	}

	UComposableCameraDirector* ActiveDirector = GetActiveDirectorSafe();
	if (!ActiveDirector)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ReactivateCurrentCamera: no active director (ContextStack=%s). Aborting; "
			"RunningCamera left untouched."),
			ContextStack ? TEXT("valid") : TEXT("null"));
		return RunningCamera;
	}

	// Replay only the delegate that was bound to THIS camera's activation (never another
	// camera's delegate left over from a popped context / implicit view-target proxy).
	FOnCameraFinishConstructed CameraEvent;
	if (const FOnCameraFinishConstructed* Found = PreBeginplayEventsByCamera.Find(RunningCamera))
	{
		CameraEvent = *Found;
	}
	ActiveDirector->ReactivateCurrentCamera(this, Transition, CameraEvent);
	UComposableCameraInstance* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	SetCameraPreBeginplayEvent(RunningCamera, CameraEvent);
	return RunningCamera;
}

UComposableCameraInstance* AComposableCameraPlayerCameraManager::ActivateNewCamera(
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent,
	FName ContextName)
{
	if (CameraClass == nullptr)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Camera class is null."));
		return RunningCamera;
	}
	if (!IsValid(CameraClass))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Camera class %s is not valid."),
			*GetNameSafe(CameraClass.Get()));
		return RunningCamera;
	}

	if (!TransitionInstance)
	{
		UE_LOG(LogComposableCameraSystem, Verbose, TEXT(
			"ActivateNewCamera: No transition specified; using camera cut."));
	}

	// Determine the target Director (same logic as the DataAsset overload).
	UComposableCameraDirector* PreviousActiveDirector = GetActiveDirectorSafe();
	UComposableCameraDirector* TargetDirector = PreviousActiveDirector;
	bool bContextSwitched = false;

	if (ContextName != NAME_None && ContextStack)
	{
		TargetDirector = ContextStack->EnsureContext(this, ContextName);
		if (!TargetDirector)
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT(
				"Failed to ensure context '%s'. Falling back to active context."),
				*ContextName.ToString());
			TargetDirector = GetActiveDirectorSafe();
		}
		else
		{
			bContextSwitched = (TargetDirector != PreviousActiveDirector)
				&& (TargetDirector == GetActiveDirectorSafe());
		}
	}

	if (!TargetDirector)
	{
		TargetDirector = ResolveActiveDirectorOrFallback(TEXT("ActivateNewCamera (Instance)"));
		if (!TargetDirector)
		{
			return RunningCamera;
		}
	}

	UComposableCameraInstance* NewCamera = nullptr;

	if (bContextSwitched && PreviousActiveDirector)
	{
		NewCamera = TargetDirector->ActivateNewCameraWithReferenceSource(
			this, CameraClass, TransitionInstance, ActivationParams, OnPreBeginplayEvent, PreviousActiveDirector);

		ContextStack->DemoteNonTopTransientContextsToPending();
	}
	else
	{
		NewCamera = TargetDirector->ActivateNewCamera(
			this, CameraClass, TransitionInstance, ActivationParams, OnPreBeginplayEvent);
	}

	UComposableCameraInstance* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	if (IsValid(NewCamera))
	{
		SetCameraPreBeginplayEvent(NewCamera, OnPreBeginplayEvent);
	}
	else

	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Activating new camera of class %s failed, returning the currently running camera."),
			*GetNameSafe(CameraClass.Get()));
	}

	return RunningCamera;
}

UComposableCameraInstance* AComposableCameraPlayerCameraManager::ActivateNewCameraFromTypeAsset(
	UComposableCameraTypeAsset* CameraTypeAsset,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams,
	const FComposableCameraParameterBlock& Parameters,
	FName ContextName)
{
	if (!CameraTypeAsset)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("ActivateNewCameraFromTypeAsset: CameraTypeAsset is null."));
		return RunningCamera;
	}

	if (CameraTypeAsset->NodeTemplates.Num() == 0)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("ActivateNewCameraFromTypeAsset: CameraTypeAsset '%s' has no nodes."),
			*CameraTypeAsset->GetName());
		return RunningCamera;
	}

	const UComposableCameraTypeAsset* SourceTypeAsset =
		RunningCamera ? RunningCamera->GetSourceTypeAsset() : nullptr;
	UComposableCameraTransitionBase* ResolvedTransition =
		ResolveTransition(SourceTypeAsset, CameraTypeAsset, TransitionOverride);

	UComposableCameraDirector* PreviousActiveDirector = GetActiveDirectorSafe();
	UComposableCameraDirector* TargetDirector = PreviousActiveDirector;
	bool bContextSwitched = false;

	if (ContextName != NAME_None && ContextStack)
	{
		TargetDirector = ContextStack->EnsureContext(this, ContextName);
		if (!TargetDirector)
		{
			UE_LOG(LogComposableCameraSystem, Warning, TEXT(
				"Failed to ensure context '%s'. Falling back to active context."),
				*ContextName.ToString());
			TargetDirector = GetActiveDirectorSafe();
		}
		else
		{
			bContextSwitched = (TargetDirector != PreviousActiveDirector)
				&& (TargetDirector == GetActiveDirectorSafe());
		}
	}

	if (!TargetDirector)
	{
		TargetDirector = ResolveActiveDirectorOrFallback(TEXT("ActivateNewCameraFromTypeAsset"));
		if (!TargetDirector)
		{
			return RunningCamera;
		}
	}

	UComposableCameraInstance* NewCamera = nullptr;
	if (bContextSwitched && PreviousActiveDirector)
	{
		NewCamera = TargetDirector->ActivateNewCameraFromTypeAssetWithReferenceSource(
			this, CameraTypeAsset, Parameters, ResolvedTransition, ActivationParams, PreviousActiveDirector);
		ContextStack->DemoteNonTopTransientContextsToPending();
	}
	else
	{
		NewCamera = TargetDirector->ActivateNewCameraFromTypeAsset(
			this, CameraTypeAsset, Parameters, ResolvedTransition, ActivationParams);
	}

	UComposableCameraInstance* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	if (!IsValid(NewCamera))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAsset: Activating '%s' failed, returning the currently running camera."),
			*CameraTypeAsset->GetName());
	}

	return RunningCamera;
}

UComposableCameraInstance*
AComposableCameraPlayerCameraManager::ActivateNewCameraFromTypeAssetInTemporaryContext(
	UComposableCameraTypeAsset* CameraTypeAsset,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams,
	const FComposableCameraParameterBlock& Parameters,
	FName DebugNameHint,
	FName& OutTemporaryContextName,
	FName InsertBelowContextName)
{
	OutTemporaryContextName = NAME_None;
	if (!CameraTypeAsset)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAssetInTemporaryContext: CameraTypeAsset is null."));
		return RunningCamera;
	}
	if (CameraTypeAsset->NodeTemplates.IsEmpty())
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAssetInTemporaryContext: CameraTypeAsset '%s' has no nodes."),
			*CameraTypeAsset->GetName());
		return RunningCamera;
	}
	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAssetInTemporaryContext: ContextStack is null."));
		return RunningCamera;
	}

	UComposableCameraDirector* SourceDirector = GetActiveDirectorSafe();
	UComposableCameraInstance* PreviousCamera = RunningCamera;
	if (!SourceDirector)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAssetInTemporaryContext: no source Context to restore."));
		return RunningCamera;
	}

	const FName TemporaryContextName =
		ContextStack->PushTemporaryContext(this, DebugNameHint, InsertBelowContextName);
	UComposableCameraDirector* TargetDirector =
		ContextStack->GetDirectorForContext(TemporaryContextName);
	if (TemporaryContextName.IsNone())
	{
		return RunningCamera;
	}
	if (!TargetDirector)
	{
		ContextStack->PopContext(TemporaryContextName, this);
		RunningCamera = ContextStack->GetRunningCamera();
		return RunningCamera;
	}

	const bool bInsertedAsActiveTop = (ContextStack->GetActiveContextName() == TemporaryContextName);
	if (!bInsertedAsActiveTop)
	{
		UComposableCameraInstance* BackgroundCamera =
			TargetDirector->ActivateNewCameraFromTypeAsset(
				this,
				CameraTypeAsset,
				Parameters,
				nullptr,
				ActivationParams);
		RefreshEffectiveModifierSelection();
		if (BackgroundCamera)
		{
			RunningCamera = ContextStack->GetRunningCamera();
			OutTemporaryContextName = TemporaryContextName;
			return BackgroundCamera;
		}

		ContextStack->PopContext(TemporaryContextName, this);
		RunningCamera = ContextStack->GetRunningCamera();
		return nullptr;
	}

	const UComposableCameraTypeAsset* SourceTypeAsset =
		PreviousCamera ? PreviousCamera->GetSourceTypeAsset() : nullptr;
	UComposableCameraTransitionBase* ResolvedTransition =
		ResolveTransition(SourceTypeAsset, CameraTypeAsset, TransitionOverride);
	UComposableCameraInstance* NewCamera =
		TargetDirector->ActivateNewCameraFromTypeAssetWithReferenceSource(
			this,
			CameraTypeAsset,
			Parameters,
			ResolvedTransition,
			ActivationParams,
			SourceDirector);

	if (NewCamera && NewCamera != PreviousCamera)
	{
		RunningCamera = ContextStack->GetRunningCamera();
		OutTemporaryContextName = TemporaryContextName;
		return NewCamera;
	}

	ContextStack->PopContext(TemporaryContextName, this);
	RunningCamera = ContextStack->GetRunningCamera();
	return RunningCamera;
}

UComposableCameraTransitionBase* AComposableCameraPlayerCameraManager::ResolveTransition(
	const UComposableCameraTypeAsset* SourceTypeAsset,
	const UComposableCameraTypeAsset* TargetTypeAsset,
	UComposableCameraTransitionDataAsset* CallerOverride) const
{
	// Tier 1: caller-supplied override.
	if (CallerOverride && CallerOverride->Transition)
	{
		return CallerOverride->Transition;
	}

	// Tier 2: project-level transition table lookup.
	if (const UComposableCameraTransitionTableDataAsset* Table = LoadedTransitionTable.Get())
	{
		if (UComposableCameraTransitionBase* TableMatch = Table->FindTransition(SourceTypeAsset, TargetTypeAsset))
		{
			return TableMatch;
		}
	}

	// Tier 3: source camera's exit transition.
	if (SourceTypeAsset && SourceTypeAsset->ExitTransition)
	{
		return SourceTypeAsset->ExitTransition;
	}

	// Tier 4: target camera's enter transition (EnterTransition).
	if (TargetTypeAsset && TargetTypeAsset->EnterTransition)
	{
		return TargetTypeAsset->EnterTransition;
	}

	// Tier 5: hard cut.
	return nullptr;
}


void AComposableCameraPlayerCameraManager::PopulateCameraViewFromCameraPose(
	const FComposableCameraPose& OutPose,
	FMinimalViewInfo& DesiredView) const
{
	// Transform & FOV: pose is authoritative. Resolve FOV to degrees via GetEffectiveFieldOfView()
	// so physical-mode poses (FocalLength-based) and degrees-mode poses (FieldOfView-based) both work,
	// and so the blended-output invariant (FocalLength = -1, FieldOfView in degrees) is respected.
	DesiredView.Location   = OutPose.Position;
	DesiredView.Rotation   = OutPose.Rotation;
	const double EffectiveFOV = OutPose.GetEffectiveFieldOfView();
	DesiredView.FOV        = static_cast<float>(EffectiveFOV);
	DesiredView.DesiredFOV = static_cast<float>(EffectiveFOV);

	// Projection & aspect: pose-authoritative. Nodes can override per-camera, otherwise defaults apply.
	DesiredView.ProjectionMode        = OutPose.ProjectionMode;
	DesiredView.bConstrainAspectRatio = OutPose.ConstrainAspectRatio;
	DesiredView.OrthoWidth            = OutPose.OrthographicWidth;
	DesiredView.OrthoNearClipPlane    = OutPose.OrthoNearClipPlane;
	DesiredView.OrthoFarClipPlane     = OutPose.OrthoFarClipPlane;
	// The cached view may contain last frame's override. An unset optional
	// must remain unset so the current LocalPlayer default can take effect.
	DesiredView.AspectRatioAxisConstraint.Reset();
	if (OutPose.OverrideAspectRatioAxisConstraint)
	{
		DesiredView.AspectRatioAxisConstraint = OutPose.AspectRatioAxisConstraint;
	}

	if (RunningCamera)
	{
		const FComposableCameraLensViewConfig& LensConfig = RunningCamera->GetEvaluator().LensViewConfig;
		DesiredView.AspectRatio = LensConfig.AspectRatio;
		DesiredView.bConstrainAspectRatio |= LensConfig.bConstrainAspectRatio;
		if (!OutPose.OverrideAspectRatioAxisConstraint && LensConfig.bOverrideAspectRatioAxisConstraint)
		{
			DesiredView.AspectRatioAxisConstraint = LensConfig.AspectRatioAxisConstraint;
		}
		DesiredView.PostProcessBlendWeight = LensConfig.PostProcessBlendWeight;
	}

	const FPostProcessSettings* PosePP = OutPose.GetPostProcessSettings();
	const bool bHasPhysicalPP = (OutPose.PhysicalCameraBlendWeight > 0.f) || (OutPose.ExposureBlendWeight > 0.f);
	const bool bNeedsPostProcessWrite = (PosePP != nullptr) || bHasPhysicalPP;
	if (bNeedsPostProcessWrite || bLastDesiredViewHadPostProcess)
	{
		static const FPostProcessSettings DefaultBasePostProcessSettings{};
		DesiredView.PostProcessSettings = DefaultBasePostProcessSettings;
	}
	bLastDesiredViewHadPostProcess = bNeedsPostProcessWrite;

	// Layer 1: Apply pose's post-process settings on top of the component's base ONLY when present.
	if (PosePP)
	{
		FPostProcessUtils::OverridePostProcessSettings(DesiredView.PostProcessSettings, *PosePP);
	}

	// Layer 2: Apply physical camera settings (DoF, exposure) on top.
	if (bHasPhysicalPP)
	{
		OutPose.ApplyPhysicalCameraSettings(DesiredView.PostProcessSettings, /*bOverwriteSettings=*/false);
	}
}


DECLARE_CYCLE_STAT(TEXT("PCM DoUpdateCamera"), STAT_CCS_PCM_DoUpdateCamera, STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("PCM UpdateActions"),  STAT_CCS_PCM_UpdateActions,  STATGROUP_CCS);

void AComposableCameraPlayerCameraManager::DoUpdateCamera(float DeltaTime)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_PCM_DoUpdateCamera);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_DoUpdateCamera);
	const bool bOutermostUpdate = !bInsideCameraUpdate;
	TGuardValue<bool> UpdateGuard(bInsideCameraUpdate, true);
	ON_SCOPE_EXIT
	{
		if (bOutermostUpdate) DispatchCameraEvents();
	};
#if UE_COMPOSABLE_CAMERA_TRACE
	const uint64 RewindTraceFrameCycle = FPlatformTime::Cycles64();
#endif

	// We still call Super so engine-level PCM bookkeeping (its own modifier stack, ViewTarget
	// plumbing, post-process blendable accumulation) runs, but Super also writes its own view
	// into the camera cache, which we do NOT want to be authoritative. Instead, our
	// ContextStack->Evaluate output is authoritative.
	//
	// The cache is double-filled per frame on purpose:
	//   (1) FillCameraCache(LastDesiredView) here. Restores last frame's pose, because
	//       UpdateActions / ContextStack->Evaluate may call GetCameraCacheView() and must
	//       see the prior-frame camera view, not whatever Super just wrote.
	//   (2) FillCameraCache(DesiredView) at the bottom. Publishes this frame's evaluated
	//       pose so the engine renders from it.
	// Do not collapse one of these fills away; the intermediate stale-restore is load-bearing.
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_Super_DoUpdateCamera);
		Super::DoUpdateCamera(DeltaTime);
	}
	// When the last temporary camera goes away, Super has already computed
	// the real ViewTarget. End CCS cache ownership before restoring anything.
	if (bHasLastDesiredView && (!ContextStack || !ContextStack->GetRunningCamera()))
	{
		bHasLastDesiredView = false;
		LastDesiredView = FMinimalViewInfo{};
	}
	if (bHasLastDesiredView)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_RestorePriorFrameCache);
		FillCameraCache(LastDesiredView);
	}

	// Update camera actions.
	UpdateActions(DeltaTime);

	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"DoUpdateCamera: ContextStack is null. Skipping CCS evaluation for this frame."));
		ReconcileCameraEvaluation();
		return;
	}

	if (!ContextStack->GetRunningCamera())
	{
		ReconcileCameraEvaluation();
		return;
	}

	ContextStack->EvaluateInto(DeltaTime, CurrentCameraPose);
	if (GlobalPatchManager)
	{
		CurrentCameraPose = GlobalPatchManager->Apply(DeltaTime, CurrentCameraPose);
	}
	ReconcileCameraEvaluation();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_PostEvaluate);

		UComposableCameraInstance* PreviousCamera = RunningCamera;
		RunningCamera = ContextStack->GetRunningCamera();
		CurrentContext = ContextStack->GetActiveContextName();
		if (RunningCamera != PreviousCamera)
		{
			OnModifierChanged();
			RunningCamera = ContextStack->GetRunningCamera();
			CurrentContext = ContextStack->GetActiveContextName();
		}
		if (!bHasLastDesiredView)
		{
			LastDesiredView = GetCameraCacheView();
			bLastDesiredViewHadPostProcess = true;
		}
		PopulateCameraViewFromCameraPose(CurrentCameraPose, LastDesiredView);
		bHasLastDesiredView = true;
		SetActorLocationAndRotation(
			LastDesiredView.Location,
			LastDesiredView.Rotation,
			/*bSweep=*/false,
			/*OutSweepHitResult=*/nullptr,
			ETeleportType::TeleportPhysics);

		if (bSyncToControlRotation && (!bSyncControlRotationOnlyInBaseContext || ContextStack->IsBaseContextActive()))
		{
			if (APlayerController* PC = GetOwningPlayerController())
			{
				FRotator SyncRotation = LastDesiredView.Rotation;
				if (bStripRollWhenSyncingControlRotation)
				{
					SyncRotation.Roll = 0.f;
				}
				PC->SetControlRotation(SyncRotation);
			}
		}

#if UE_COMPOSABLE_CAMERA_TRACE
		TraceCCSEvaluationFrame(
			CurrentCameraPose,
			EComposableCameraTraceProjectionStatus::ProjectedToPCMCache,
			RewindTraceFrameCycle);
#endif
		FillCameraCache(LastDesiredView);
#if UE_COMPOSABLE_CAMERA_TRACE
		TraceActiveCameraFrame(
			LastDesiredView,
			RunningCamera ? EComposableCameraTraceSourceKind::CCS_PCM : EComposableCameraTraceSourceKind::Unknown,
			RewindTraceFrameCycle);
#endif
	}

#if !UE_BUILD_SHIPPING
	// Pose history capture happens AFTER the frame's pose is finalized so
	// the ring buffer holds the exact value the engine renders from, not
	// an intermediate. Gated at compile time. Shipping builds strip the
	// ring entirely (see header guard on the members).
	CaptureCurrentFrameToPoseHistory();
#endif
}

void AComposableCameraPlayerCameraManager::UpdateActions(float DeltaTime)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_PCM_UpdateActions);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_UpdateActions);

	if (CameraActions.IsEmpty())
	{
		return;
	}

	// Reuse the member scratch buffer instead of allocating a fresh TSet
	// every frame. `Reset()` preserves the underlying TArray capacity so
	// steady-state operation is allocation-free. We don't need set
	// semantics. Actions can't appear twice in the source TSet, and the
	// later `CameraActions.Remove(Action)` is a single hash lookup either
	// way.
	//
	// CameraActionsRemovalScratch is intentionally NOT UPROPERTY and NOT
	// TWeakObjectPtr. It holds raw `UComposableCameraActionBase*` for
	// the duration of this function only. Across-frame holds would be
	// unsafe (GC can't see raw UObject* in a non-UPROPERTY field, so an
	// entry pointing at a since-collected action would dangle). Both the
	// `Reset()` at function entry AND the explicit `Reset()` at function
	// exit below guarantee the scratch is empty whenever execution is
	// outside this function. GC walks therefore never see a stale raw
	// pointer in this slot. Removal-scratch entries are ALSO members of
	// the GC-visible `CameraActions` TSet for the duration of the
	// function (the post-loop `CameraActions.Remove` is what drops them),
	// so even within the function the entries stay root-reachable
	// independently of the scratch. The raw form is doubly safe here.
	//
	// CameraActionsPendingAddScratch IS `UPROPERTY(Transient)` with
	// `TObjectPtr<>` element type because its entries have NOT yet been
	// registered in any reflected container -`NewObject`-fresh actions
	// the re-entrant `AddCameraAction` produced. A GC pass triggered
	// during a future re-entrant action update would otherwise reclaim
	// the half-constructed action. The TObjectPtr
	// inside the UPROPERTY array keeps it root-reachable for the entire
	// gap. Same `Reset()` at entry/exit applies.
	CameraActionsRemovalScratch.Reset();
	CameraActionsPendingAddScratch.Reset();

	// `bIsUpdatingActions` lets BOTH the public `RemoveCameraAction` AND
	// the public `AddCameraAction` know they're being called re-entrantly
	// from inside our range-for. When set:
	//   * Remove: skips the `CameraActions.Remove(...)` step (would invalidate
	//     this iterator) and queues into `CameraActionsRemovalScratch`.
	//   * Add: skips `CameraActions.Add(...)` + the bind to RunningCamera and
	//     queues into `CameraActionsPendingAddScratch`; both happen in the
	//     post-loop sweep so the new Action takes effect next frame.
	// `TGuardValue` resets the flag on every exit path.
	TGuardValue<bool> UpdateScope(bIsUpdatingActions, true);

	for (UComposableCameraActionBase* Action : CameraActions)
	{
		if (!Action)
		{
			CameraActionsRemovalScratch.AddUnique(Action);
			continue;
		}
		if (CameraActionsRemovalScratch.Contains(Action))
		{
			continue;
		}

		if (!Action->OnCanExecute(DeltaTime))
		{
			// Unbind only. The TSet removal happens in the post-loop
			// scratch sweep. Calling the public `RemoveCameraAction` here
			// would normally do both the unbind AND a
			// `CameraActions.Remove(Action)` while we're iterating
			// `CameraActions`, which is unsafe. But the
			// `bIsUpdatingActions` guard above re-routes the public path
			// to defer-via-scratch, so even an indirect callback into
			// RemoveCameraAction is safe here.
			UnbindCameraActionFromCamera(Action);
			CameraActionsRemovalScratch.AddUnique(Action);
		}
	}

	for (UComposableCameraActionBase* Action : CameraActionsRemovalScratch)
	{
		CameraActions.Remove(Action);
	}

	// Post-removal sweep for re-entrant-add. Order matters: do removals
	// first, THEN adds. A re-entrant flow that removed an Action and then
	// added one of the same class within the same `OnCanExecute` callback
	// would otherwise see the Add silently no-op against the still-present
	// pre-remove entry. Same-frame Add+Remove of the SAME action is
	// handled inside `RemoveCameraAction`'s re-entrant branch (it pulls
	// the entry back out of the pending-add scratch), so any action that
	// reaches this loop is one the caller still wants live.
	for (const TObjectPtr<UComposableCameraActionBase>& PendingAction : CameraActionsPendingAddScratch)
	{
		UComposableCameraActionBase* Action = PendingAction.Get();
		if (!IsValid(Action) || CameraActionsRemovalScratch.Contains(Action))
		{
			continue;
		}
		CameraActions.Add(Action);
		BindCameraActionToRunningCamera(Action);
	}

	// Drop raw pointers before returning. See top-of-function rationale
	// for why these scratches must never carry references outside the
	// function's stack frame. Both removal AND pending-add scratches must
	// be empty at exit so a GC sweep between frames cannot encounter a
	// stale raw `UObject*`.
	CameraActionsRemovalScratch.Reset();
	CameraActionsPendingAddScratch.Reset();
}

