// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraDirector.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/World.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	float SafeDeltaSeconds(const UWorld* World)
	{
		return World ? World->GetDeltaSeconds() : 0.f;
	}

	FTransform ComputeInitialTransform(
		const FComposableCameraActivateParams& ActivationParams,
		const AComposableCameraPlayerCameraManager* PlayerCameraManager,
		bool bAssetDefaultPreserveCameraPose = true)
	{
		FTransform InitialTransform = ActivationParams.InitialTransform;
		if (ActivationParams.bPreserveCameraPose && bAssetDefaultPreserveCameraPose && PlayerCameraManager)
		{
			InitialTransform.SetLocation(PlayerCameraManager->GetCameraLocation());
			InitialTransform.SetRotation(PlayerCameraManager->GetCameraRotation().Quaternion());
		}
		if (ActivationParams.bUseInitialTransformRotation)
		{
			InitialTransform.SetRotation(ActivationParams.InitialTransform.GetRotation());
		}
		return InitialTransform;
	}

	void InitializePreparedTransitionEvaluator(
		FComposableCameraTransitionEvaluator& Evaluator,
		UObject* ContextOwner,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& PreviousSourcePose,
		const UWorld* World)
	{
		FComposableCameraTransitionInitParams TransInitParams;
		TransInitParams.CurrentSourcePose = CurrentSourcePose;
		TransInitParams.PreviousSourcePose = PreviousSourcePose;
		TransInitParams.DeltaTime = SafeDeltaSeconds(World);
		Evaluator.TransitionEnabled(TransInitParams, ContextOwner, PlayerCameraManager);
		Evaluator.ResetTransitionState();
	}

	TSharedPtr<FComposableCameraTransitionEvaluator> PrepareTransitionEvaluator(
		const UComposableCameraTransitionBase* SourceTransition,
		UObject* ContextOwner,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& PreviousSourcePose,
		const UWorld* World,
		const TCHAR* CallSite)
	{
		if (!SourceTransition)
		{
			return nullptr;
		}
		TSharedPtr<FComposableCameraTransitionEvaluator> Evaluator =
			SourceTransition->BuildTransitionEvaluator(ContextOwner, PlayerCameraManager, /*bCloneLegacyUObject=*/true);
		if (!Evaluator)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("%s: BuildTransitionEvaluator returned null for transition '%s'. Falling back to hard cut."),
				CallSite, *GetNameSafe(SourceTransition));
			return nullptr;
		}
		InitializePreparedTransitionEvaluator(
			*Evaluator, ContextOwner, PlayerCameraManager, CurrentSourcePose, PreviousSourcePose, World);
		return Evaluator;
	}

	UComposableCameraInstance* CreateCameraInstanceForWorldOrNull(
		UObject* Outer,
		UWorld* World,
		const TCHAR* CallSite)
	{
		if (!World)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("%s: cannot create camera instance. World is null."), CallSite);
			return nullptr;
		}
		UComposableCameraInstance* Instance = NewObject<UComposableCameraInstance>(Outer ? Outer : static_cast<UObject*>(World));
		if (!Instance)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("%s: NewObject<UComposableCameraInstance> returned null."), CallSite);
		}
		return Instance;
	}

	UComposableCameraInstance* CreateCameraInstanceCheckedOrNull(
		UObject* Outer,
		UWorld* World,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		const TCHAR* CallSite)
	{
		if (!*CameraClass)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("%s: cannot create camera instance. CameraClass is null."), CallSite);
			return nullptr;
		}
		return CreateCameraInstanceForWorldOrNull(Outer, World, CallSite);
	}

	void PopulateAndFinishCameraInstance(
		UComposableCameraInstance* NewCamera,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		const FTransform& InitialTransform,
		bool bIsTransient,
		float LifeTime,
		const FOnCameraFinishConstructed* OnPreBeginplayEvent,
		bool bRefreshModifierData)
	{
		NewCamera->SetTransientLifetime(bIsTransient, LifeTime);
		NewCamera->ForcePoses(InitialTransform);

		if (*CameraClass && *CameraClass != AComposableCameraCameraBase::StaticClass())
		{
			NewCamera->BindToPlayerCameraManager(PlayerCameraManager);
			NewCamera->GetEvaluator().BuildFromCameraClass(CameraClass);
		}
		else
		{
			NewCamera->Initialize(PlayerCameraManager);
		}

		if (OnPreBeginplayEvent)
		{
			OnPreBeginplayEvent->ExecuteIfBound(NewCamera);
		}
		if (PlayerCameraManager)
		{
			PlayerCameraManager->ApplyModifiers(NewCamera, bRefreshModifierData);
		}
		NewCamera->BeginPlayCamera();
	}

	void PopulateAndFinishTypeAssetCameraInstance(
		UComposableCameraInstance* NewCamera,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& Parameters,
		const FTransform& InitialTransform,
		bool bIsTransient,
		float LifeTime,
		bool bRefreshModifierData)
	{
		NewCamera->SetTransientLifetime(bIsTransient, LifeTime);
		NewCamera->ForcePoses(InitialTransform);
		NewCamera->BindToPlayerCameraManager(PlayerCameraManager);

		UE::ComposableCameras::ConstructCameraFromTypeAsset(
			NewCamera,
			TypeAsset,
			Parameters,
			[PlayerCameraManager, bRefreshModifierData](UComposableCameraInstance* ConstructedCamera)
			{
				if (PlayerCameraManager)
				{
					PlayerCameraManager->ApplyModifiers(
						ConstructedCamera,
						bRefreshModifierData,
						/*bApplyNodeTemplateModifiers=*/true,
						/*bApplyLegacyBlueprintModifiers=*/false);
				}
			});

		if (PlayerCameraManager)
		{
			PlayerCameraManager->ApplyModifiers(
				NewCamera,
				/*bRefreshModifierData=*/false,
				/*bApplyNodeTemplateModifiers=*/false,
				/*bApplyLegacyBlueprintModifiers=*/true);
		}
		NewCamera->BeginPlayCamera();
	}
}

UComposableCameraDirector::UComposableCameraDirector(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		EvaluationTree = NewObject<UComposableCameraEvaluationTree>(this, TEXT("ComposableCameraEvaluationTree"));
		PatchManager = NewObject<UComposableCameraPatchManager>(this, TEXT("ComposableCameraPatchManager"));
	}
}

void UComposableCameraDirector::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraDirector* This = CastChecked<UComposableCameraDirector>(InThis);
	This->LastEvaluatedPose.AddStructReferencedObjects(Collector);
	This->PreviousEvaluatedPose.AddStructReferencedObjects(Collector);
	Super::AddReferencedObjects(InThis, Collector);
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCamera(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent)
{
	TSharedPtr<FComposableCameraTransitionEvaluator> Evaluator = TransitionInstance
		? TransitionInstance->BuildTransitionEvaluator(this, PlayerCameraManager, /*bCloneLegacyUObject=*/true)
		: nullptr;
	return ActivateNewCameraWithTransitionEvaluator(
		PlayerCameraManager,
		CameraClass,
		MoveTemp(Evaluator),
		ActivationParams,
		MoveTemp(OnPreBeginplayEvent));
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCameraWithTransitionEvaluator(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent)
{
	const AComposableCameraCameraBase* CDO = *CameraClass
		? CameraClass->GetDefaultObject<AComposableCameraCameraBase>()
		: nullptr;
	const FTransform InitialTransform = ComputeInitialTransform(
		ActivationParams,
		PlayerCameraManager,
		CDO ? CDO->bDefaultPreserveCameraPose : true);
	UWorld* World = PlayerCameraManager ? PlayerCameraManager->GetWorld() : GetWorld();
	UComposableCameraInstance* NewCamera = CreateCameraInstanceCheckedOrNull(
		this, World, CameraClass, TEXT("Director::ActivateNewCamera"));
	if (!NewCamera)
	{
		return nullptr;
	}
	// Outer == Director does not root NewCamera (GC traces child->outer only). Pin it and any
	// cloned legacy transition UObject across Blueprint callbacks until installed in the tree.
	const TStrongObjectPtr<UComposableCameraInstance> NewCameraPin(NewCamera);
	const TStrongObjectPtr<UComposableCameraTransitionBase> LegacyTransitionPin(
		TransitionEvaluator ? TransitionEvaluator->GetLegacyUObjectTransition() : nullptr);

	PopulateAndFinishCameraInstance(
		NewCamera,
		PlayerCameraManager,
		CameraClass,
		InitialTransform,
		ActivationParams.bIsTransient,
		ActivationParams.LifeTime,
		&OnPreBeginplayEvent,
		/*bRefreshModifierData=*/true);

	FComposableCameraPose CurrentSourcePose;
	FComposableCameraPose PreviousSourcePose;
	if (RunningCamera && TransitionEvaluator)
	{
		ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
		InitializePreparedTransitionEvaluator(
			*TransitionEvaluator, this, PlayerCameraManager, CurrentSourcePose, PreviousSourcePose, World);
	}
	else
	{
		TransitionEvaluator.Reset();
	}

	EvaluationTree->OnActivateNewCamera(NewCamera, MoveTemp(TransitionEvaluator), ActivationParams.bFreezeSourceCamera);
	RunningCamera = EvaluationTree->GetRunningCamera();
	return IsValid(NewCamera) && !NewCamera->IsRetired() && RunningCamera == NewCamera ? NewCamera : nullptr;
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCameraWithReferenceSource(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent,
	UComposableCameraDirector* SourceDirector)
{
	TSharedPtr<FComposableCameraTransitionEvaluator> Evaluator = TransitionInstance
		? TransitionInstance->BuildTransitionEvaluator(this, PlayerCameraManager, /*bCloneLegacyUObject=*/true)
		: nullptr;
	return ActivateNewCameraWithReferenceSourceAndEvaluator(
		PlayerCameraManager,
		CameraClass,
		MoveTemp(Evaluator),
		ActivationParams,
		MoveTemp(OnPreBeginplayEvent),
		SourceDirector);
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCameraWithReferenceSourceAndEvaluator(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
	const FComposableCameraActivateParams& ActivationParams,
	FOnCameraFinishConstructed OnPreBeginplayEvent,
	UComposableCameraDirector* SourceDirector)
{
	if (!ensureMsgf(SourceDirector, TEXT(
		"Director::ActivateNewCameraWithReferenceSource: SourceDirector is null. "
		"Inter-context activation requires a valid source director.")))
	{
		return nullptr;
	}

	const AComposableCameraCameraBase* CDO = *CameraClass
		? CameraClass->GetDefaultObject<AComposableCameraCameraBase>()
		: nullptr;
	const FTransform InitialTransform = ComputeInitialTransform(
		ActivationParams,
		PlayerCameraManager,
		CDO ? CDO->bDefaultPreserveCameraPose : true);
	UWorld* World = PlayerCameraManager ? PlayerCameraManager->GetWorld() : GetWorld();
	UComposableCameraInstance* NewCamera = CreateCameraInstanceCheckedOrNull(
		this, World, CameraClass, TEXT("Director::ActivateNewCameraWithReferenceSource"));
	if (!NewCamera)
	{
		return nullptr;
	}
	const TStrongObjectPtr<UComposableCameraInstance> NewCameraPin(NewCamera);
	const TStrongObjectPtr<UComposableCameraTransitionBase> LegacyTransitionPin(
		TransitionEvaluator ? TransitionEvaluator->GetLegacyUObjectTransition() : nullptr);

	PopulateAndFinishCameraInstance(
		NewCamera,
		PlayerCameraManager,
		CameraClass,
		InitialTransform,
		ActivationParams.bIsTransient,
		ActivationParams.LifeTime,
		&OnPreBeginplayEvent,
		/*bRefreshModifierData=*/true);

	FComposableCameraPose CurrentSourcePose;
	FComposableCameraPose PreviousSourcePose;
	const bool bSourceHasActiveCamera = SourceDirector->GetEvaluationTree() && SourceDirector->GetEvaluationTree()->HasActiveCamera();
	if (bSourceHasActiveCamera && TransitionEvaluator)
	{
		SourceDirector->ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
		InitializePreparedTransitionEvaluator(
			*TransitionEvaluator, this, PlayerCameraManager, CurrentSourcePose, PreviousSourcePose, World);
	}
	else
	{
		TransitionEvaluator.Reset();
	}

	EvaluationTree->OnActivateNewCameraWithReferenceSource(NewCamera, MoveTemp(TransitionEvaluator), SourceDirector, ActivationParams.bFreezeSourceCamera);
	RunningCamera = EvaluationTree->GetRunningCamera();
	return IsValid(NewCamera) && !NewCamera->IsRetired() && RunningCamera == NewCamera ? NewCamera : nullptr;
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCameraFromTypeAsset(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTypeAsset* TypeAsset,
	const FComposableCameraParameterBlock& Parameters,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams)
{
	if (!TypeAsset)
	{
		return nullptr;
	}

	const FTransform InitialTransform = ComputeInitialTransform(
		ActivationParams,
		PlayerCameraManager,
		TypeAsset->bDefaultPreserveCameraPose);
	UWorld* World = PlayerCameraManager ? PlayerCameraManager->GetWorld() : GetWorld();
	UComposableCameraInstance* NewCamera = CreateCameraInstanceForWorldOrNull(
		this, World, TEXT("Director::ActivateNewCameraFromTypeAsset"));
	if (!NewCamera)
	{
		return nullptr;
	}
	const TStrongObjectPtr<UComposableCameraInstance> NewCameraPin(NewCamera);

	PopulateAndFinishTypeAssetCameraInstance(
		NewCamera,
		PlayerCameraManager,
		TypeAsset,
		Parameters,
		InitialTransform,
		ActivationParams.bIsTransient,
		ActivationParams.LifeTime,
		/*bRefreshModifierData=*/true);

	FComposableCameraPose CurrentSourcePose;
	FComposableCameraPose PreviousSourcePose;
	if (RunningCamera)
	{
		ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
	}
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator = (TransitionInstance && RunningCamera)
		? PrepareTransitionEvaluator(
			TransitionInstance,
			this,
			PlayerCameraManager,
			CurrentSourcePose,
			PreviousSourcePose,
			World,
			TEXT("Director::ActivateNewCameraFromTypeAsset"))
		: nullptr;

	if (ActivationParams.bPreserveCameraPose && TypeAsset->bDefaultPreserveCameraPose
		&& IsValid(RunningCamera) && !RunningCamera->IsRetired())
	{
		NewCamera->GetEvaluator().TransferNodeStatesFrom(RunningCamera->GetEvaluator());
	}
	EvaluationTree->OnActivateNewCamera(NewCamera, MoveTemp(TransitionEvaluator), ActivationParams.bFreezeSourceCamera);
	RunningCamera = EvaluationTree->GetRunningCamera();
	return IsValid(NewCamera) && !NewCamera->IsRetired() && RunningCamera == NewCamera ? NewCamera : nullptr;
}

UComposableCameraInstance* UComposableCameraDirector::ActivateNewCameraFromTypeAssetWithReferenceSource(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTypeAsset* TypeAsset,
	const FComposableCameraParameterBlock& Parameters,
	UComposableCameraTransitionBase* TransitionInstance,
	const FComposableCameraActivateParams& ActivationParams,
	UComposableCameraDirector* SourceDirector)
{
	if (!TypeAsset || !ensureMsgf(SourceDirector, TEXT(
		"Director::ActivateNewCameraFromTypeAssetWithReferenceSource: SourceDirector is null. "
		"Inter-context activation requires a valid source director.")))
	{
		return nullptr;
	}

	const FTransform InitialTransform = ComputeInitialTransform(
		ActivationParams,
		PlayerCameraManager,
		TypeAsset->bDefaultPreserveCameraPose);
	UWorld* World = PlayerCameraManager ? PlayerCameraManager->GetWorld() : GetWorld();
	UComposableCameraInstance* NewCamera = CreateCameraInstanceForWorldOrNull(
		this, World, TEXT("Director::ActivateNewCameraFromTypeAssetWithReferenceSource"));
	if (!NewCamera)
	{
		return nullptr;
	}
	const TStrongObjectPtr<UComposableCameraInstance> NewCameraPin(NewCamera);

	PopulateAndFinishTypeAssetCameraInstance(
		NewCamera,
		PlayerCameraManager,
		TypeAsset,
		Parameters,
		InitialTransform,
		ActivationParams.bIsTransient,
		ActivationParams.LifeTime,
		/*bRefreshModifierData=*/true);

	FComposableCameraPose CurrentSourcePose;
	FComposableCameraPose PreviousSourcePose;
	const bool bSourceHasActiveCamera = SourceDirector->GetEvaluationTree() && SourceDirector->GetEvaluationTree()->HasActiveCamera();
	if (bSourceHasActiveCamera)
	{
		SourceDirector->ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
	}
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator = (TransitionInstance && bSourceHasActiveCamera)
		? PrepareTransitionEvaluator(
			TransitionInstance,
			this,
			PlayerCameraManager,
			CurrentSourcePose,
			PreviousSourcePose,
			World,
			TEXT("Director::ActivateNewCameraFromTypeAssetWithReferenceSource"))
		: nullptr;

	if (ActivationParams.bPreserveCameraPose && TypeAsset->bDefaultPreserveCameraPose && bSourceHasActiveCamera)
	{
		const UComposableCameraInstance* SourceCamera = SourceDirector->GetRunningCamera();
		if (IsValid(SourceCamera) && !SourceCamera->IsRetired())
		{
			NewCamera->GetEvaluator().TransferNodeStatesFrom(SourceCamera->GetEvaluator());
		}
	}
	EvaluationTree->OnActivateNewCameraWithReferenceSource(NewCamera, MoveTemp(TransitionEvaluator), SourceDirector, ActivationParams.bFreezeSourceCamera);
	RunningCamera = EvaluationTree->GetRunningCamera();
	return IsValid(NewCamera) && !NewCamera->IsRetired() && RunningCamera == NewCamera ? NewCamera : nullptr;
}

UComposableCameraInstance* UComposableCameraDirector::ReactivateCurrentCamera(
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionBase* Transition,
	const FOnCameraFinishConstructed& LegacyOnPreBeginplayEvent)
{
	if (!RunningCamera || !PlayerCameraManager)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("ReactivateCurrentCamera: no running camera or no PlayerCameraManager."));
		return nullptr;
	}

	const FTransform InitialTransform {
		PlayerCameraManager->GetCameraRotation().Quaternion(),
		PlayerCameraManager->GetCameraLocation()
	};

	UWorld* World = PlayerCameraManager->GetWorld();
	UComposableCameraTypeAsset* SourceTypeAsset = RunningCamera->GetSourceTypeAsset();
	UComposableCameraInstance* NewCamera = nullptr;
	TStrongObjectPtr<UComposableCameraInstance> NewCameraPin;

	if (SourceTypeAsset)
	{
		const FComposableCameraParameterBlock SourceParameters = RunningCamera->GetEvaluator().SourceParameterBlock;
		NewCamera = CreateCameraInstanceForWorldOrNull(this, World, TEXT("Director::ReactivateCurrentCamera"));
		if (!NewCamera)
		{
			return nullptr;
		}
		NewCameraPin.Reset(NewCamera);
		PopulateAndFinishTypeAssetCameraInstance(
			NewCamera,
			PlayerCameraManager,
			SourceTypeAsset,
			SourceParameters,
			InitialTransform,
			/*bIsTransient=*/false,
			/*LifeTime=*/-1.f,
			/*bRefreshModifierData=*/true);
	}
	else
	{
		TSubclassOf<AComposableCameraCameraBase> CameraClass = RunningCamera->GetEvaluator().SourceCameraClass
			? TSubclassOf<AComposableCameraCameraBase>(RunningCamera->GetEvaluator().SourceCameraClass.Get())
			: TSubclassOf<AComposableCameraCameraBase>(AComposableCameraCameraBase::StaticClass());
		NewCamera = CreateCameraInstanceCheckedOrNull(
			this, World, CameraClass, TEXT("Director::ReactivateCurrentCamera"));
		if (!NewCamera)
		{
			return nullptr;
		}
		NewCameraPin.Reset(NewCamera);
		PopulateAndFinishCameraInstance(
			NewCamera,
			PlayerCameraManager,
			CameraClass,
			InitialTransform,
			/*bIsTransient=*/false,
			/*LifeTime=*/-1.f,
			&LegacyOnPreBeginplayEvent,
			/*bRefreshModifierData=*/false);
	}

	FComposableCameraPose CurrentSourcePose;
	FComposableCameraPose PreviousSourcePose;
	ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator = PrepareTransitionEvaluator(
		Transition,
		this,
		PlayerCameraManager,
		CurrentSourcePose,
		PreviousSourcePose,
		World,
		TEXT("Director::ReactivateCurrentCamera"));

	EvaluationTree->OnActivateNewCamera(NewCamera, MoveTemp(TransitionEvaluator));
	RunningCamera = EvaluationTree->GetRunningCamera();
	return IsValid(NewCamera) && !NewCamera->IsRetired() && RunningCamera == NewCamera ? NewCamera : nullptr;
}

UComposableCameraInstance* UComposableCameraDirector::ResumeCurrentCameraWithReferenceSource(
	UComposableCameraTransitionBase* TransitionInstance,
	UComposableCameraDirector* SourceDirector,
	bool bFreezeSourceCamera)
{
	TSharedPtr<FComposableCameraTransitionEvaluator> Evaluator = TransitionInstance
		? TransitionInstance->BuildTransitionEvaluator(this, GetTypedOuter<AComposableCameraPlayerCameraManager>(), /*bCloneLegacyUObject=*/true)
		: nullptr;
	return ResumeCurrentCameraWithReferenceSourceEvaluator(MoveTemp(Evaluator), SourceDirector, bFreezeSourceCamera);
}

UComposableCameraInstance* UComposableCameraDirector::ResumeCurrentCameraWithReferenceSourceEvaluator(
	TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
	UComposableCameraDirector* SourceDirector,
	bool bFreezeSourceCamera)
{
	if (!ensureMsgf(SourceDirector, TEXT(
		"Director::ResumeCurrentCameraWithReferenceSource: SourceDirector is null. "
		"Pop-resume requires a valid source director to reference as blend source.")))
	{
		return nullptr;
	}

	if (!EvaluationTree || !EvaluationTree->HasActiveCamera())
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ResumeCurrentCameraWithReferenceSource: Director has no running camera to resume. Use ActivateNewCameraWithReferenceSource instead."));
		return nullptr;
	}

	if (TransitionEvaluator)
	{
		FComposableCameraPose CurrentSourcePose;
		FComposableCameraPose PreviousSourcePose;
		SourceDirector->ResolveTransitionSourcePoses(CurrentSourcePose, PreviousSourcePose);
		InitializePreparedTransitionEvaluator(
			*TransitionEvaluator,
			this,
			GetTypedOuter<AComposableCameraPlayerCameraManager>(),
			CurrentSourcePose,
			PreviousSourcePose,
			GetWorld());
	}

	EvaluationTree->OnResumeCurrentTreeWithReferenceSource(
		MoveTemp(TransitionEvaluator), SourceDirector, bFreezeSourceCamera);

	RunningCamera = EvaluationTree->GetRunningCamera();
	return RunningCamera;
}

DECLARE_CYCLE_STAT(TEXT("Director Evaluate"), STAT_CCS_Director_Evaluate, STATGROUP_CCS);

void UComposableCameraDirector::ResolveTransitionSourcePoses(
	FComposableCameraPose& OutCurrentPose,
	FComposableCameraPose& OutPreviousPose) const
{
	if (ValidPoseHistoryCount >= 2)
	{
		OutCurrentPose = LastEvaluatedPose;
		OutPreviousPose = PreviousEvaluatedPose;
		return;
	}
	if (ValidPoseHistoryCount == 1)
	{
		OutCurrentPose = LastEvaluatedPose;
		OutPreviousPose = LastEvaluatedPose;
		return;
	}
	if (IsValid(RunningCamera) && !RunningCamera->IsRetired())
	{
		OutCurrentPose = RunningCamera->GetCameraPose();
		OutPreviousPose = OutCurrentPose;
		return;
	}
	OutCurrentPose = LastEvaluatedPose;
	OutPreviousPose = LastEvaluatedPose;
}

FComposableCameraPose UComposableCameraDirector::Evaluate(float DeltaTime)
{
	FComposableCameraPose ResultPose;
	EvaluateInto(DeltaTime, ResultPose);
	return ResultPose;
}

void UComposableCameraDirector::EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_Director_Evaluate);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Director_Evaluate);

	if (ValidPoseHistoryCount > 0)
	{
		PreviousEvaluatedPose = LastEvaluatedPose;
	}
	const uint64 PatchApplySeqBeforeTree = PatchManager ? PatchManager->GetApplyCounter() : 0;
	EvaluationTree->EvaluateInto(DeltaTime, LastEvaluatedPose);

	if (PatchManager)
	{
		const bool bAlreadyAppliedDuringTreeEval = (PatchManager->GetApplyCounter() != PatchApplySeqBeforeTree);
		LastEvaluatedPose = PatchManager->Apply(DeltaTime, LastEvaluatedPose, bAlreadyAppliedDuringTreeEval);
	}

	if (ValidPoseHistoryCount == 0)
	{
		PreviousEvaluatedPose = LastEvaluatedPose;
	}
	if (ValidPoseHistoryCount < 2)
	{
		++ValidPoseHistoryCount;
	}

	RunningCamera = EvaluationTree->GetRunningCamera();
	OutPose = LastEvaluatedPose;
}

void UComposableCameraDirector::DestroyAllCameras(bool bDestroyPatches)
{
	if (EvaluationTree)
	{
		EvaluationTree->DestroyAll();
	}
	if (bDestroyPatches && PatchManager)
	{
		PatchManager->DestroyAll();
	}
	ValidPoseHistoryCount = 0;
	RunningCamera = EvaluationTree ? EvaluationTree->GetRunningCamera() : nullptr;
}

void UComposableCameraDirector::DestroyAllPatches()
{
	if (PatchManager)
	{
		PatchManager->DestroyAll();
	}
}

void UComposableCameraDirector::BuildDebugSnapshot(FComposableCameraContextSnapshot& OutSnapshot) const
{
#if !UE_BUILD_SHIPPING
	if (IsValid(RunningCamera) && !RunningCamera->IsRetired())
	{
		if (const UComposableCameraTypeAsset* TA = RunningCamera->GetSourceTypeAsset())
		{
			OutSnapshot.RunningCameraDisplay = TA->GetName();
		}
		else if (!RunningCamera->GetCameraTags().IsEmpty())
		{
			OutSnapshot.RunningCameraDisplay = RunningCamera->GetCameraTags().ToStringSimple();
		}
		else
		{
			OutSnapshot.RunningCameraDisplay = RunningCamera->GetName();
		}
	}
	else
	{
		OutSnapshot.RunningCameraDisplay = TEXT("(none)");
	}

	OutSnapshot.LastPose = LastEvaluatedPose;
	OutSnapshot.LastPose.ClearPostProcessSettings();

	OutSnapshot.TreeNodes.Reset();
	if (EvaluationTree)
	{
		EvaluationTree->BuildDebugSnapshot(OutSnapshot.TreeNodes);
	}

	OutSnapshot.Patches.Reset();
	if (PatchManager)
	{
		PatchManager->BuildDebugSnapshot(OutSnapshot.Patches);
	}
#else
	(void)OutSnapshot;
#endif
}
