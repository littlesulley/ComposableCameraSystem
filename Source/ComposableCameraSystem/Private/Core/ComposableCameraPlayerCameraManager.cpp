// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraSystemModule.h"
#include "Actions/ComposableCameraActionBase.h"
#include "Camera/CameraComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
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
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Nodes/ComposableCameraViewTargetProxyNode.h"
#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"

#if UE_COMPOSABLE_CAMERA_TRACE
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "ObjectTrace.h"

static uint64 GetComposableCameraTraceObjectId(const UObject* Object)
{
	return IsValid(Object) ? FObjectTrace::GetObjectId(Object) : 0;
}

static FComposableCameraTracePose MakeTracePoseFromCCSPose(const FComposableCameraPose& Pose)
{
	FComposableCameraTracePose TracePose;
	TracePose.Location = Pose.Position;
	TracePose.Rotation = Pose.Rotation;
	TracePose.FieldOfView = static_cast<float>(Pose.GetEffectiveFieldOfView());
	TracePose.ProjectionMode = Pose.ProjectionMode;
	TracePose.bConstrainAspectRatio = Pose.ConstrainAspectRatio;
	TracePose.OrthoWidth = Pose.OrthographicWidth;
	TracePose.OrthoNearClipPlane = Pose.OrthoNearClipPlane;
	TracePose.OrthoFarClipPlane = Pose.OrthoFarClipPlane;
	return TracePose;
}

static FComposableCameraTracePose MakeTracePoseFromMinimalView(const FMinimalViewInfo& View)
{
	FComposableCameraTracePose TracePose;
	TracePose.Location = View.Location;
	TracePose.Rotation = View.Rotation;
	TracePose.FieldOfView = View.FOV;
	TracePose.ProjectionMode = View.ProjectionMode;
	TracePose.bConstrainAspectRatio = View.bConstrainAspectRatio;
	TracePose.OrthoWidth = View.OrthoWidth;
	TracePose.OrthoNearClipPlane = View.OrthoNearClipPlane;
	TracePose.OrthoFarClipPlane = View.OrthoFarClipPlane;
	return TracePose;
}
#endif // UE_COMPOSABLE_CAMERA_TRACE

AComposableCameraPlayerCameraManager::AComposableCameraPlayerCameraManager(const  FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	ContextStack = CreateDefaultSubobject<UComposableCameraContextStack>(TEXT("ContextStack"));
	ModifierManager = CreateDefaultSubobject<UComposableCameraModifierManager>(TEXT("ModifierManager"));
}

void AComposableCameraPlayerCameraManager::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	AComposableCameraPlayerCameraManager* This = CastChecked<AComposableCameraPlayerCameraManager>(InThis);
	This->PendingParameterBlock.AddReferencedObjects(Collector);
	Super::AddReferencedObjects(InThis, Collector);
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
	ContextStack->PopContext(ContextName, this, TransitionOverride, ActivationParams);
	RunningCamera = ContextStack->GetRunningCamera();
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
	ContextStack->PopActiveContext(this, TransitionOverride, ActivationParams);
	RunningCamera = ContextStack->GetRunningCamera();
}

int32 AComposableCameraPlayerCameraManager::GetContextStackDepth() const
{
	return ContextStack ? ContextStack->GetStackDepth() : 0;
}

FName AComposableCameraPlayerCameraManager::GetActiveContextName() const
{
	return ContextStack ? ContextStack->GetActiveContextName() : NAME_None;
}

void AComposableCameraPlayerCameraManager::BeginPlay()
{
	Super::BeginPlay();
}

void AComposableCameraPlayerCameraManager::InitializeFor(APlayerController* PlayerController)
{
	const UComposableCameraProjectSettings* Settings = GetDefault<UComposableCameraProjectSettings>();
	LoadedTransitionTable = Settings->TransitionTable.LoadSynchronous();
	if (!Settings->TransitionTable.IsNull() && !LoadedTransitionTable)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("Could not load configured TransitionTable '%s'. Camera transition defaults will be used."),
			*Settings->TransitionTable.ToSoftObjectPath().ToString());
	}

	Super::InitializeFor(PlayerController);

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

void AComposableCameraPlayerCameraManager::RegisterCameraForEvaluation(AComposableCameraCameraBase* Camera)
{
	if (IsValid(Camera))
	{
		RegisteredEvaluationCameras.AddUnique(Camera);
	}
}

void AComposableCameraPlayerCameraManager::ReconcileCameraEvaluation()
{
	for (int32 Index = RegisteredEvaluationCameras.Num() - 1; Index >= 0; --Index)
	{
		AComposableCameraCameraBase* Camera = RegisteredEvaluationCameras[Index].Get();
		if (!Camera)
		{
			RegisteredEvaluationCameras.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
		else if (Camera->IsEvaluationActive() && Camera->LastTickedFrameCounter != GFrameCounter)
		{
			Camera->StopEvaluation();
		}
	}
}

void AComposableCameraPlayerCameraManager::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	for (const TWeakObjectPtr<AComposableCameraCameraBase>& Camera : RegisteredEvaluationCameras)
	{
		if (Camera.IsValid())
		{
			Camera->StopEvaluation();
		}
	}
	RegisteredEvaluationCameras.Reset();
	Super::EndPlay(EndPlayReason);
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

	// Always pass through to Super with EMPTY transition params. We never
	// want the PCM's built-in PendingViewTarget blend. CCS handles all
	// blending through its own evaluation tree and transition system.
	// This keeps the PCM's ViewTarget in sync for external queries.
	Super::SetViewTarget(NewViewTarget, FViewTargetTransitionParams());

	// Only create a proxy for actors that have a top-level UCameraComponent -
	// one that IS the root component or is a direct child of root. This filters
	// out internal camera components buried inside other components (e.g.,
	// GameplayCameraComponent's OutputCameraComponent, which is a grandchild).
	// Actors without a qualifying camera (e.g. the player pawn) fall through
	// - CCS continues evaluating whatever cameras are already active.
	if (!NewViewTarget)
	{
		return;
	}

	UCameraComponent* ImplicitCameraComp = Cast<UCameraComponent>(NewViewTarget->GetRootComponent());
	if (!ImplicitCameraComp)
	{
		// Check direct children of root.
		USceneComponent* Root = NewViewTarget->GetRootComponent();
		if (Root)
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
		return;
	}

	// Don't activate if there's no context stack / director yet.
	if (!GetActiveDirectorSafe())
	{
		return;
	}

	TGuardValue<bool> ReentrancyGuard(bIsImplicitlyActivating, true);

	// Create a proxy camera with a ViewTargetProxyNode that reads from the
	// new view target's UCameraComponent each tick. NOT transient. The
	// context lifecycle is managed by whoever pushed it (PlayCutsceneSequence
	// pops explicitly; for arbitrary SetViewTarget, the user returns manually).
	FComposableCameraActivateParams ActivationParams;

	// Build the OnPreBeginplay callback that creates and wires the proxy node.
	// We capture NewViewTarget by weak pointer to guard against the actor being
	// destroyed between now and the callback (which fires synchronously, but
	// defensive coding is cheap here).
	TWeakObjectPtr<AActor> WeakTarget = NewViewTarget;
	FOnCameraFinishConstructed OnPreBeginplay;

	// FOnCameraFinishConstructed is a dynamic delegate. Cannot use BindLambda.
	// Instead, store the target and use a UFUNCTION-style callback. But we
	// don't want to add a UFUNCTION for this on the PCM (it's a hot path and
	// the target varies per call). Instead, we create the proxy node inline
	// after ActivateNewCamera returns, since the camera is already spawned
	// at that point and we have access to it.

	// Convert FViewTargetTransitionParams to a CCS transition.
	UComposableCameraTransitionBase* Transition = nullptr;
	if (TransitionParams.BlendTime > 0.f)
	{
		UComposableCameraViewTargetTransition* VTTransition =
			NewObject<UComposableCameraViewTargetTransition>(this);
		VTTransition->InitFromViewTargetParams(TransitionParams);
		Transition = VTTransition;
	}

	// Activate through the current active context's director (same-context activation).
	UComposableCameraDirector* ActiveDirector = GetActiveDirectorSafe();
	AComposableCameraCameraBase* ProxyCamera = ActiveDirector->ActivateNewCamera(
		this,
		AComposableCameraCameraBase::StaticClass(),
		Transition,
		ActivationParams,
		FOnCameraFinishConstructed());
	AComposableCameraCameraBase* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;

	if (!ProxyCamera)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SetViewTarget: Failed to create proxy camera for '%s'."),
			*NewViewTarget->GetName());
		return;
	}

	// Wire the proxy node to the camera. The camera was spawned with no nodes
	// (default AComposableCameraCameraBase has no nodes). We add a single
	// ViewTargetProxyNode pointing at the target actor.
	ProxyCamera->CameraNodes.Empty();
	ProxyCamera->ComputeNodes.Empty();

	UComposableCameraViewTargetProxyNode* ProxyNode =
		NewObject<UComposableCameraViewTargetProxyNode>(ProxyCamera);
	ProxyNode->SetViewTargetActor(NewViewTarget);
	ProxyCamera->CameraNodes.Add(ProxyNode);
	ProxyCamera->InitializeNodes();

	// Name the camera for debug identification.
	{
		const FName DesiredName(*FString::Printf(TEXT("ViewTargetProxy_%s"),
			*NewViewTarget->GetName()));
		const FName UniqueName = MakeUniqueObjectName(
			ProxyCamera->GetOuter(), ProxyCamera->GetClass(), DesiredName);
		ProxyCamera->Rename(*UniqueName.ToString());
#if WITH_EDITOR
		ProxyCamera->SetActorLabel(FString::Printf(TEXT("ViewTargetProxy_%s"),
			*NewViewTarget->GetName()));
#endif
	}

	ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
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

void AComposableCameraPlayerCameraManager::DisplayDebug(class UCanvas* Canvas,
	const FDebugDisplayInfo& DebugDisplay, float& YL, float& YPos)
{
	FDisplayDebugManager& DisplayDebugManager = Canvas->DisplayDebugManager;
	const FMinimalViewInfo& CurrentPOV = GetCameraCacheView();

	// Color schema:
	//   Section headers:  purple  FColor(100, 20, 100)  + LargeFont
	//   Content:          orange  FColor(222, 100, 5)
	//   Sub-headers:      teal    FColor(50, 180, 180)
	//   Values:           yellow  FColor(240, 210, 80)

	const auto DrawHeader = [&](const TCHAR* Text)
	{
		DisplayDebugManager.SetFont(GEngine->GetLargeFont());
		DisplayDebugManager.SetDrawColor(FColor(100, 20, 100));
		DisplayDebugManager.DrawString(FString::Printf(TEXT("\n%s"), Text));
	};

	const auto DrawSubHeader = [&](const TCHAR* Text)
	{
		DisplayDebugManager.SetFont(GEngine->GetLargeFont());
		DisplayDebugManager.SetDrawColor(FColor(50, 180, 180));
		DisplayDebugManager.DrawString(Text);
	};

	// ========== Camera Pose ==========
	DrawHeader(TEXT("Camera Pose"));
	DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
	DisplayDebugManager.DrawString(FString::Printf(TEXT("    Position:  %s"), *CurrentCameraPose.Position.ToCompactString()));
	DisplayDebugManager.DrawString(FString::Printf(TEXT("    Rotation:  %s"), *CurrentCameraPose.Rotation.ToCompactString()));
	DisplayDebugManager.DrawString(FString::Printf(TEXT("    FOV:       %.1f"), CurrentCameraPose.GetEffectiveFieldOfView()));
	DisplayDebugManager.DrawString(FString::Printf(TEXT("    Aspect:    %.3f"), CurrentPOV.AspectRatio));

	// ========== Running Camera ==========
	{
		const UComposableCameraTypeAsset* TypeAsset = RunningCamera ? RunningCamera->SourceTypeAsset.Get() : nullptr;
		const FString CameraDisplayName = TypeAsset
			? TypeAsset->GetName()
			: (RunningCamera && !RunningCamera->CameraTags.IsEmpty()
				? RunningCamera->CameraTags.ToStringSimple()
				: TEXT("(unknown)"));
		DrawHeader(*FString::Printf(TEXT("Running Camera: %s"), *CameraDisplayName));
	}

	if (RunningCamera)
	{
		const UComposableCameraTypeAsset* TypeAsset = RunningCamera->SourceTypeAsset.Get();

		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		DisplayDebugManager.DrawString(FString::Printf(TEXT("    Tags: %s"),
			RunningCamera->CameraTags.IsEmpty()
				? TEXT("(none)")
				: *RunningCamera->CameraTags.ToStringSimple()));

		if (RunningCamera->IsTransient())
		{
			DisplayDebugManager.DrawString(FString::Printf(TEXT("    Life: %.2f / %.2fs remaining"),
				RunningCamera->GetRemainingLifeTime(), RunningCamera->GetLifeTime()));
		}

		// ---- Camera Nodes ----
		const int32 ActiveNodeCount = [&]()
		{
			int32 Count = 0;
			for (const UComposableCameraCameraNodeBase* Node : RunningCamera->CameraNodes)
			{
				if (Node) ++Count;
			}
			return Count;
		}();

		DrawSubHeader(*FString::Printf(TEXT("  Camera Nodes (%d)"), ActiveNodeCount));
		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		for (int32 i = 0; i < RunningCamera->CameraNodes.Num(); ++i)
		{
			if (const UComposableCameraCameraNodeBase* Node = RunningCamera->CameraNodes[i])
			{
				DisplayDebugManager.DrawString(FString::Printf(TEXT("    [%2d] %s"), i,
					*Node->GetClass()->GetName()));
			}
		}

		// ---- Compute Nodes ----
		const int32 ActiveComputeCount = [&]()
		{
			int32 Count = 0;
			for (const UComposableCameraComputeNodeBase* Node : RunningCamera->ComputeNodes)
			{
				if (Node) ++Count;
			}
			return Count;
		}();

		if (ActiveComputeCount > 0)
		{
			DrawSubHeader(*FString::Printf(TEXT("  Compute Nodes (%d)"), ActiveComputeCount));
			DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
			for (int32 i = 0; i < RunningCamera->ComputeNodes.Num(); ++i)
			{
				if (const UComposableCameraComputeNodeBase* Node = RunningCamera->ComputeNodes[i])
				{
					DisplayDebugManager.DrawString(FString::Printf(TEXT("    [%2d] %s"), i,
						*Node->GetClass()->GetName()));
				}
			}
		}

		// ---- Exposed Parameters ----
		if (TypeAsset && RunningCamera->OwnedRuntimeDataBlock && RunningCamera->OwnedRuntimeDataBlock->IsValid())
		{
			const FComposableCameraRuntimeDataBlock& DataBlock = *RunningCamera->OwnedRuntimeDataBlock;
			const TArray<FComposableCameraExposedParameter>& Params = TypeAsset->GetExposedParameters();

			if (Params.Num() > 0)
			{
				DrawSubHeader(*FString::Printf(TEXT("  Exposed Parameters (%d)"), Params.Num()));
				DisplayDebugManager.SetDrawColor(FColor(240, 210, 80));
				TStringBuilder<192> Line;
				for (const FComposableCameraExposedParameter& Param : Params)
				{
					Line.Reset();
					Line.Appendf(TEXT("    %-24s = "), *Param.ParameterName.ToString());
					if (const int32* Offset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName))
					{
						ComposableCameraDebug::AppendTypedValue(Line, DataBlock, *Offset, Param.PinType, Param.EnumType);
					}
					else
					{
						Line.Append(TEXT("(unresolved)"));
					}
					DisplayDebugManager.DrawString(FString(Line));
				}
			}
		}

		// ---- Internal & Exposed Variables ----
		if (TypeAsset && RunningCamera->OwnedRuntimeDataBlock && RunningCamera->OwnedRuntimeDataBlock->IsValid())
		{
			const FComposableCameraRuntimeDataBlock& DataBlock = *RunningCamera->OwnedRuntimeDataBlock;

			// Build name->type, enum) map. EnumType is meaningful only for the
			// Enum pin type but keeping it in the same lookup avoids a second
			// pass over the variable arrays per debug frame.
			struct FVarTypeInfo { EComposableCameraPinType PinType; const UEnum* EnumType; };
			TMap<FName, FVarTypeInfo> VarTypes;
			for (const FComposableCameraInternalVariable& Var : TypeAsset->InternalVariables)
			{
				VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
			}
			for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
			{
				VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
			}

			if (DataBlock.InternalVariableOffsets.Num() > 0)
			{
				DrawSubHeader(*FString::Printf(TEXT("  Variables (%d)"), DataBlock.InternalVariableOffsets.Num()));
				DisplayDebugManager.SetDrawColor(FColor(240, 210, 80));
				TStringBuilder<192> Line;
				for (const auto& Pair : DataBlock.InternalVariableOffsets)
				{
					EComposableCameraPinType VarType = EComposableCameraPinType::Float;
					const UEnum* VarEnum = nullptr;
					if (const FVarTypeInfo* Found = VarTypes.Find(Pair.Key))
					{
						VarType = Found->PinType;
						VarEnum = Found->EnumType;
					}
					Line.Reset();
					Line.Appendf(TEXT("    %-24s = "), *Pair.Key.ToString());
					ComposableCameraDebug::AppendTypedValue(Line, DataBlock, Pair.Value, VarType, VarEnum);
					DisplayDebugManager.DrawString(FString(Line));
				}
			}
		}
	}
	else
	{
		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		DisplayDebugManager.DrawString(TEXT("    (none)"));
	}

	// ========== Context Stack & Evaluation Tree ==========
	DrawHeader(TEXT("Context Stack & Evaluation Tree"));

	if (ContextStack)
	{
		FComposableCameraContextStackSnapshot Snapshot;
		ContextStack->BuildDebugSnapshot(Snapshot);

		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));

		TStringBuilder<192> Line;

		Line.Reset();
		Line.Appendf(TEXT("    Context Stack (depth: %d, pending destroy: %d)"),
			Snapshot.LiveStackDepth, Snapshot.PendingDestroyCount);
		DisplayDebugManager.DrawString(FString(Line));

		// Walk live contexts first (emitted top ->base by BuildDebugSnapshot),
		// then pending-destroy ones. The `bIsPendingDestroy` flag distinguishes
		// them so we can render the "Pending Destroy:" sub-header once.
		bool bPendingHeaderEmitted = false;
		for (int32 LiveIdx = Snapshot.LiveStackDepth - 1, Ci = 0;
		     Ci < Snapshot.Contexts.Num(); ++Ci)
		{
			const FComposableCameraContextSnapshot& Context = Snapshot.Contexts[Ci];

			if (Context.bIsPendingDestroy)
			{
				if (!bPendingHeaderEmitted)
				{
					DisplayDebugManager.DrawString(TEXT("    Pending Destroy:"));
					bPendingHeaderEmitted = true;
				}
				Line.Reset();
				Line.Append(TEXT("       [pending] "));
				Context.ContextName.AppendString(Line);
				DisplayDebugManager.DrawString(FString(Line));
				continue;
			}

			// Live context header line. LiveIdx decrements as we walk top->base,
			// so it matches the old `[N]` index labels.
			Line.Reset();
			Line.Append(Context.bIsActive ? TEXT("    -> [") : TEXT("       ["));
			Line.Appendf(TEXT("%d] "), LiveIdx--);
			Context.ContextName.AppendString(Line);
			if (Context.bIsBase) { Line.Append(TEXT(" [base]")); }
			DisplayDebugManager.DrawString(FString(Line));

			// Director body. Running camera + last pose + tree.
			Line.Reset();
			Line.Append(TEXT("        Running Camera: "));
			Line.Append(Context.RunningCameraDisplay);
			DisplayDebugManager.DrawString(FString(Line));

			Line.Reset();
			Line.Append(TEXT("        Last Pose: "));
			Line.Append(Context.LastPose.Position.ToCompactString());
			Line.Append(TEXT("  Rot: "));
			Line.Append(Context.LastPose.Rotation.ToCompactString());
			Line.Appendf(TEXT("  FOV: %.1f"), Context.LastPose.GetEffectiveFieldOfView());
			DisplayDebugManager.DrawString(FString(Line));

			DisplayDebugManager.DrawString(TEXT("        Evaluation Tree:"));

			if (Context.TreeNodes.Num() == 0)
			{
				DisplayDebugManager.DrawString(TEXT("            (empty tree)"));
			}
			else
			{
				for (const FComposableCameraTreeNodeSnapshot& TreeNode : Context.TreeNodes)
				{
					Line.Reset();
					ComposableCameraDebug::AppendTreeNodeLine(Line, TreeNode, /*BaseIndentCols=*/12);
					DisplayDebugManager.DrawString(FString(Line));
				}
			}
		}
	}

	// ========== Camera Actions ==========
	DrawHeader(TEXT("Camera Actions"));

	if (CameraActions.Num() > 0)
	{
		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		for (const UComposableCameraActionBase* Action : CameraActions)
		{
			if (Action)
			{
				DisplayDebugManager.DrawString(FString::Printf(TEXT("    %s %s"),
					*Action->GetClass()->GetName(),
					Action->bOnlyForCurrentCamera ? TEXT("(camera-scoped)") : TEXT("(persistent)")));
			}
		}
	}
	else
	{
		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		DisplayDebugManager.DrawString(TEXT("    (none)"));
	}

	// ========== Modifiers ==========
	BuildModifierDebugString(DisplayDebugManager);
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

AComposableCameraCameraBase* AComposableCameraPlayerCameraManager::CreateNewCamera(
	TSubclassOf<AComposableCameraCameraBase> CameraClass, const FComposableCameraActivateParams& ActivationParams)
{
	if (CameraClass == nullptr)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Camera class is null."));
		return nullptr;
	}
	if (!IsValid(CameraClass))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Camera class %s is not valid."),
			*CameraClass->StaticClass()->GetName());
		return nullptr;
	}

	UComposableCameraDirector* ActiveDirector = ResolveActiveDirectorOrFallback(TEXT("CreateNewCamera"));
	if (!ActiveDirector)
	{
		return nullptr;
	}

	return ActiveDirector->CreateNewCamera(this, CameraClass, ActivationParams);
}

AComposableCameraCameraBase* AComposableCameraPlayerCameraManager::ActivateNewCamera(
	TSubclassOf<AComposableCameraCameraBase> CameraClass,
	UComposableCameraTransitionDataAsset* Transition,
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
			*CameraClass->StaticClass()->GetName());
		return RunningCamera;
	}

	if (!Transition || !Transition->Transition)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Transition is not valid. Will use camera cut."));
	}

	// Determine the target Director. If a context name is specified, ensure that context exists.
	// If NAME_None and the stack is empty, fall back to the base context from project settings.
	UComposableCameraDirector* PreviousActiveDirector = GetActiveDirectorSafe();
	UComposableCameraDirector* TargetDirector = PreviousActiveDirector;
	bool bContextSwitched = false;

	if (ContextName != NAME_None && ContextStack)
	{
		const FName ActiveName = ContextStack->GetActiveContextName();

		// EnsureContext will auto-push if the context doesn't exist yet, or return the existing Director.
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
			// Check if we actually switched contexts (the target became the new active, or we're activating
			// on a non-active context).
			bContextSwitched = (TargetDirector != PreviousActiveDirector)
				&& (TargetDirector == GetActiveDirectorSafe());
		}
	}

	// If TargetDirector is still null (e.g. NAME_None on an empty stack), fall back to the
	// base context from project settings so the first activation doesn't crash.
	if (!TargetDirector)
	{
		TargetDirector = ResolveActiveDirectorOrFallback(TEXT("ActivateNewCamera (DataAsset)"));
		if (!TargetDirector)
		{
			return RunningCamera;
		}
	}

	// Activate the camera on the target Director.
	AComposableCameraCameraBase* NewCamera = nullptr;

	if (bContextSwitched && PreviousActiveDirector)
	{
		// Inter-context activation: route through ActivateNewCameraWithReferenceSource.
		// Whether there's a transition or a camera cut is handled internally -
		// the key distinction is that we're switching contexts and need the reference leaf path.
		UComposableCameraTransitionBase* ActivatingTransition = nullptr;
		NewCamera = TargetDirector->ActivateNewCameraWithReferenceSource(
			this, CameraClass, Transition, ActivationParams, OnPreBeginplayEvent, PreviousActiveDirector,
			&ActivatingTransition);

		// Any transient context that got demoted from the top by EnsureContext
		// (e.g. we're switching back to an existing context below a transient
		// one) needs an implicit pop. Its auto-pop loop is top-only, so
		// without this step it would be stranded on the stack.
		ContextStack->DemoteNonTopTransientContextsToPending(ActivatingTransition);
	}
	else
	{
		// Same-context activation. Normal path.
		NewCamera = TargetDirector->ActivateNewCamera(
			this, CameraClass, Transition, ActivationParams, OnPreBeginplayEvent);
	}

	// Retirement can synchronously pop/reorder contexts or activate another camera.
	// Publish the actual active camera, not the result captured before those callbacks.
	AComposableCameraCameraBase* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	if (IsValid(NewCamera) && RunningCamera == NewCamera && GetActiveDirectorSafe() == TargetDirector)
	{
		CurrentOnPreBeginplayEvent = OnPreBeginplayEvent;
	}
	else if (!IsValid(NewCamera))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Activating new camera of class %s failed, returning the currently running camera."),
			*CameraClass->StaticClass()->GetName());
	}

	return RunningCamera;
}

AComposableCameraCameraBase* AComposableCameraPlayerCameraManager::ReactivateCurrentCamera(UComposableCameraTransitionBase* Transition)
{
	if (!RunningCamera)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("ReactivateCurrentCamera: no running camera."));
		return nullptr;
	}

	UComposableCameraDirector* ActiveDirector = GetActiveDirectorSafe();
	if (!ActiveDirector)
	{
		// RunningCamera exists but stack has no active director. Likely teardown,
		// context-init failure, or external clear. Don't try to fabricate a context
		// here (unlike CreateNewCamera, EnsureContext during teardown can re-spawn
		// state we're trying to drop). Leave RunningCamera as-is.
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ReactivateCurrentCamera: no active director (ContextStack=%s). Aborting; "
			"RunningCamera left untouched."),
			ContextStack ? TEXT("valid") : TEXT("null"));
		return RunningCamera;
	}

	// For type-asset cameras, restore the pending state so OnTypeAssetCameraConstructed
	// (fired via CurrentOnPreBeginplayEvent inside Director::ReactivateCurrentCamera)
	// can fully reconstruct the new camera from the same source asset and parameters.
	// Without this, PendingTypeAsset is null (cleared after the original activation),
	// and OnTypeAssetCameraConstructed early-returns. Producing an empty camera with
	// no nodes, no data block, and no exec chains.
	if (UComposableCameraTypeAsset* TypeAsset = RunningCamera->SourceTypeAsset.Get())
	{
		PendingTypeAsset = TypeAsset;
		PendingParameterBlock = RunningCamera->SourceParameterBlock;
	}

	TSubclassOf<AComposableCameraCameraBase> CameraClass = RunningCamera->GetClass();
	ActiveDirector->ReactivateCurrentCamera(this, CameraClass, Transition, CurrentOnPreBeginplayEvent);
	AComposableCameraCameraBase* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	return RunningCamera;
}

AComposableCameraCameraBase* AComposableCameraPlayerCameraManager::ActivateNewCamera(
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
			*CameraClass->StaticClass()->GetName());
		return RunningCamera;
	}

	if (!TransitionInstance)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Transition instance is not valid. Will use camera cut."));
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

	// Activate the camera on the target Director using the raw transition instance.
	AComposableCameraCameraBase* NewCamera = nullptr;

	if (bContextSwitched && PreviousActiveDirector)
	{
		// Inter-context activation with raw transition instance.
		UComposableCameraTransitionBase* ActivatingTransition = nullptr;
		NewCamera = TargetDirector->ActivateNewCameraWithReferenceSource(
			this, CameraClass, TransitionInstance, ActivationParams, OnPreBeginplayEvent, PreviousActiveDirector,
			&ActivatingTransition);

		// Retire buried transient contexts by identity. A cut can invoke external
		// destruction callbacks here, including another activation or Pop.
		ContextStack->DemoteNonTopTransientContextsToPending(ActivatingTransition);
	}
	else
	{
		// Same-context activation.
		NewCamera = TargetDirector->ActivateNewCamera(
			this, CameraClass, TransitionInstance, ActivationParams, OnPreBeginplayEvent);
	}

	// As in the asset overload, callbacks may supersede this activation before
	// demotion returns. The current stack remains authoritative.
	AComposableCameraCameraBase* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
	if (IsValid(NewCamera) && RunningCamera == NewCamera && GetActiveDirectorSafe() == TargetDirector)
	{
		CurrentOnPreBeginplayEvent = OnPreBeginplayEvent;
	}
	else if (!IsValid(NewCamera))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"Activating new camera of class %s failed, returning the currently running camera."),
			*CameraClass->StaticClass()->GetName());
	}

	return RunningCamera;
}

AComposableCameraCameraBase* AComposableCameraPlayerCameraManager::ActivateNewCameraFromTypeAsset(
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

	// Store the type asset and parameters for the dynamic delegate callback.
	// FOnCameraFinishConstructed is a dynamic delegate (DECLARE_DYNAMIC_DELEGATE_OneParam)
	// which doesn't support BindLambda. We use BindDynamic to a UFUNCTION instead.
	PendingTypeAsset = CameraTypeAsset;
	PendingParameterBlock = Parameters;

	FOnCameraFinishConstructed OnPreBeginplay;
	OnPreBeginplay.BindDynamic(this, &AComposableCameraPlayerCameraManager::OnTypeAssetCameraConstructed);

	// Resolve the transition through the five-tier chain:
	//   1. Caller override ->2. Table lookup ->3. Source ExitTransition
	//   ->4. Target EnterTransition ->5. Hard cut
	const UComposableCameraTypeAsset* SourceTypeAsset =
		RunningCamera ? RunningCamera->SourceTypeAsset.Get() : nullptr;
	UComposableCameraTransitionBase* ResolvedTransition =
		ResolveTransition(SourceTypeAsset, CameraTypeAsset, TransitionOverride);

	AComposableCameraCameraBase* NewCamera = ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		ResolvedTransition,
		ActivationParams,
		OnPreBeginplay,
		ContextName);

	return NewCamera;
}

AComposableCameraCameraBase*
AComposableCameraPlayerCameraManager::ActivateNewCameraFromTypeAssetInTemporaryContext(
	UComposableCameraTypeAsset* CameraTypeAsset,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	const FComposableCameraActivateParams& ActivationParams,
	const FComposableCameraParameterBlock& Parameters,
	FName DebugNameHint,
	FName& OutTemporaryContextName)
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
	AComposableCameraCameraBase* PreviousCamera = RunningCamera;
	if (!SourceDirector)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ActivateNewCameraFromTypeAssetInTemporaryContext: no source Context to restore."));
		return RunningCamera;
	}

	const FName TemporaryContextName =
		ContextStack->PushTemporaryContext(this, DebugNameHint);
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

	PendingTypeAsset = CameraTypeAsset;
	PendingParameterBlock = Parameters;
	FOnCameraFinishConstructed OnPreBeginplay;
	OnPreBeginplay.BindDynamic(
		this,
		&AComposableCameraPlayerCameraManager::OnTypeAssetCameraConstructed);

	const UComposableCameraTypeAsset* SourceTypeAsset =
		PreviousCamera ? PreviousCamera->SourceTypeAsset.Get() : nullptr;
	UComposableCameraTransitionBase* ResolvedTransition =
		ResolveTransition(SourceTypeAsset, CameraTypeAsset, TransitionOverride);
	AComposableCameraCameraBase* NewCamera =
		TargetDirector->ActivateNewCameraWithReferenceSource(
			this,
			AComposableCameraCameraBase::StaticClass(),
			ResolvedTransition,
			ActivationParams,
			OnPreBeginplay,
			SourceDirector);

	if (NewCamera && NewCamera != PreviousCamera)
	{
		CurrentOnPreBeginplayEvent = OnPreBeginplay;
		RunningCamera = NewCamera;
		OutTemporaryContextName = TemporaryContextName;
		return NewCamera;
	}

	// Spawn/activation failed before the construction callback could consume
	// these fields. Roll back both pending data and the empty scoped Context.
	PendingTypeAsset = nullptr;
	PendingParameterBlock = FComposableCameraParameterBlock();
	ContextStack->PopContext(TemporaryContextName, this);
	RunningCamera = ContextStack->GetRunningCamera();
	return RunningCamera;
}

void AComposableCameraPlayerCameraManager::OnTypeAssetCameraConstructed(AComposableCameraCameraBase* Camera)
{
	// Delegate to the PCM-independent free function that does all the real work
	// (node duplication, data block layout, parameter block application, per-node
	// Initialize dispatch, enter-transition copy). This path is shared with the
	// Level Sequence component path, which calls ConstructCameraFromTypeAsset
	// directly with no PCM involvement at all.
	UComposableCameraTypeAsset* TypeAsset = PendingTypeAsset.Get();
	UE::ComposableCameras::ConstructCameraFromTypeAsset(
		Camera, TypeAsset, PendingParameterBlock,
		[this](AComposableCameraCameraBase* ConstructedCamera)
		{
			if (!ModifierManager || !ConstructedCamera)
			{
				return;
			}

			// CameraNodes now exist, so filtering effective modifiers by exact
			// node class is valid. Apply only data-driven templates before node
			// initialization; legacy Blueprint callbacks keep their old post-init
			// execution timing in Director::ActivateNewCamera.
			ModifierManager->GetModifierData().UpdateEffectiveModifiers(ConstructedCamera);
			ConstructedCamera->ApplyEffectiveModifiers(
				ModifierManager->GetModifierData().EffectiveModifiers,
				/* bApplyNodeTemplateModifiers = */ true,
				/* bApplyLegacyBlueprintModifiers = */ false);
		});

	// Clear pending state regardless of outcome; if the construct call
	// early-returned due to null inputs we still don't want stale pending state
	// leaking into the next activation.
	PendingTypeAsset = nullptr;
	PendingParameterBlock = FComposableCameraParameterBlock();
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

FOnCameraFinishConstructed AComposableCameraPlayerCameraManager::PrepareResumeCallback(AComposableCameraCameraBase* Camera)
{
	if (Camera)
	{
		if (UComposableCameraTypeAsset* TypeAsset = Camera->SourceTypeAsset.Get())
		{
			PendingTypeAsset = TypeAsset;
			PendingParameterBlock = Camera->SourceParameterBlock;

			FOnCameraFinishConstructed Callback;
			Callback.BindDynamic(this, &AComposableCameraPlayerCameraManager::OnTypeAssetCameraConstructed);
			return Callback;
		}
	}
	return FOnCameraFinishConstructed{};
}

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

void AComposableCameraPlayerCameraManager::ApplyModifiers(AComposableCameraCameraBase* Camera, bool bRefreshModifierData)
{
	if (!IsValid(Camera) || !ModifierManager)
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
	Camera->ApplyEffectiveModifiers(Modifiers);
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
		&& !RunningCamera->bIsTransient /* Modifiers are only applicable for non-transient cameras. */)
	{
		if (!UpdateResult.bRequiresCameraReactivation)
		{
			LastModifierDecision = TEXT("In Place: Property Winner Changed");
			RunningCamera->ReconcileInPlaceEffectiveModifiersFromAssets(
				ModifierManager->GetModifierData().EffectiveModifiers);
			return;
		}

		UComposableCameraTransitionBase* Transition = UpdateResult.CameraTransition;
		if (!Transition && RunningCamera->EnterTransition)
		{
			Transition = DuplicateObject(RunningCamera->EnterTransition, this);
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
	if (!Action || !RunningCamera)
	{
		return;
	}
	RunningCamera->OnActionPreTick.RemoveDynamic(Action, &UComposableCameraActionBase::OnExecute);
	RunningCamera->OnActionPostTick.RemoveDynamic(Action, &UComposableCameraActionBase::OnExecute);
	RunningCamera->UnregisterCameraAction(Action);
	RunningCamera->UnregisterNodeAction(Action);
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
	if (auto* Action = FindCameraAction(ActionClass))
	{
		Action->ExpireAction();
	}
}

void AComposableCameraPlayerCameraManager::BindCameraActionsForNewCamera(AComposableCameraCameraBase* Camera)
{
	for (auto* Action: GetCameraActions())
	{
		if (!Action || Action->bOnlyForCurrentCamera)
		{
			continue;
		}

		switch (Action->ExecutionType)
		{
		case EComposableCameraActionExecutionType::PreCameraTick:
		case EComposableCameraActionExecutionType::PostCameraTick:
			{
				Camera->RegisterCameraAction(Action);
				break;
			}
		case EComposableCameraActionExecutionType::PreNodeTick:
		case EComposableCameraActionExecutionType::PostNodeTick:
			{
				Camera->RegisterNodeAction(Action);
				break;
			}
		}
	}
}

void AComposableCameraPlayerCameraManager::ResumeCamera(AComposableCameraCameraBase* ResumeCamera, UComposableCameraTransitionBase* Transition,
	EComposableCameraResumeCameraTransformSchema TransformSchema, FTransform SpecifiedTransform, bool bUseSpecifiedRotation)
{
	if (!IsValid(ResumeCamera))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ResumeCamera: input camera is null or invalid. Aborting."));
		return;
	}

	UComposableCameraDirector* ActiveDirector = GetActiveDirectorSafe();
	if (!ActiveDirector)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"ResumeCamera: no active director (ContextStack=%s). Aborting."),
			ContextStack ? TEXT("valid") : TEXT("null"));
		return;
	}

	FTransform InitialTransform {};

	switch (TransformSchema)
	{
	case EComposableCameraResumeCameraTransformSchema::PreserveCurrent:
		InitialTransform.SetLocation(GetCameraLocation());
		InitialTransform.SetRotation(GetCameraRotation().Quaternion());
		break;
	case EComposableCameraResumeCameraTransformSchema::PreserveResumed:
		InitialTransform.SetLocation(ResumeCamera->CameraPose.Position);
		InitialTransform.SetRotation(ResumeCamera->CameraPose.Rotation.Quaternion());
		break;
	case EComposableCameraResumeCameraTransformSchema::Specified:
		InitialTransform = SpecifiedTransform;
		break;
	}

	if (bUseSpecifiedRotation)
	{
		InitialTransform.SetRotation(SpecifiedTransform.GetRotation());
	}

	ActiveDirector->ResumeCamera(ResumeCamera, Transition, InitialTransform);
	AComposableCameraCameraBase* ActiveCamera = ContextStack ? ContextStack->GetRunningCamera() : nullptr;
	RunningCamera = IsValid(ActiveCamera) ? ActiveCamera : nullptr;
}

const TSet<UComposableCameraActionBase*>& AComposableCameraPlayerCameraManager::GetCameraActions()
{
	return CameraActions;
}

FMinimalViewInfo AComposableCameraPlayerCameraManager::GetCameraViewFromCameraPose(const FComposableCameraPose& OutPose) const
{
	FMinimalViewInfo DesiredView = GetCameraCacheView();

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
		UCameraComponent* CameraComponent = RunningCamera->GetCameraComponent();
		// AspectRatio value itself is still owned by the component (it's a viewport-shape property,
		// not a per-frame blendable one). Axis-constraint override above takes precedence if set.
		DesiredView.AspectRatio = CameraComponent->AspectRatio;
		if (!OutPose.OverrideAspectRatioAxisConstraint && CameraComponent->bOverrideAspectRatioAxisConstraint)
		{
			DesiredView.AspectRatioAxisConstraint = CameraComponent->AspectRatioAxisConstraint;
		}
		// Start from the component's designer-authored post-process as the base layer.
		DesiredView.PostProcessSettings    = CameraComponent->PostProcessSettings;
		DesiredView.PostProcessBlendWeight = CameraComponent->PostProcessBlendWeight;
	}

	// Layer 1: Apply pose's post-process settings on top of the component's base.
	// Only properties whose bOverride_* flag is true in the pose are overridden;
	// cameras without a PostProcess node have all overrides off and this is a no-op.
	FPostProcessUtils::OverridePostProcessSettings(DesiredView.PostProcessSettings, OutPose.PostProcessSettings);

	// Layer 2: Apply physical camera settings (DoF, exposure) on top.
	// No-op when both physical DoF and exposure blend weights are <= 0.
	OutPose.ApplyPhysicalCameraSettings(DesiredView.PostProcessSettings, /*bOverwriteSettings=*/false);

	return DesiredView;
}

#if UE_COMPOSABLE_CAMERA_TRACE
void AComposableCameraPlayerCameraManager::TraceCCSEvaluationFrame(
	const FComposableCameraPose& Pose,
	EComposableCameraTraceProjectionStatus ProjectionStatus,
	uint64 FrameCycle)
{
	if (!FComposableCameraTrace::IsTraceEnabled()) return;

	FComposableCameraEvaluationTraceFrame Frame;
	Frame.FrameCycle = FrameCycle;
	Frame.SourceKind = EComposableCameraTraceSourceKind::CCS_PCM;
	Frame.ProjectionStatus = ProjectionStatus;
	Frame.SourceObjectId = GetComposableCameraTraceObjectId(this);
	Frame.WorldId = GetComposableCameraTraceObjectId(GetWorld());
	Frame.CCSPose = MakeTracePoseFromCCSPose(Pose);
	Frame.ContextName = CurrentContext;

	if (APlayerController* PC = GetOwningPlayerController())
	{
		Frame.PlayerControllerId = GetComposableCameraTraceObjectId(PC);
		Frame.OwnerPawnId = GetComposableCameraTraceObjectId(PC->GetPawn());
	}

	if (AActor* ViewTargetActor = GetViewTarget())
	{
		Frame.ViewTargetActorId = GetComposableCameraTraceObjectId(ViewTargetActor);
	}

	if (RunningCamera)
	{
		Frame.CameraTypeAssetName = RunningCamera->SourceTypeAsset
			? RunningCamera->SourceTypeAsset->GetFName()
			: RunningCamera->GetFName();

		Frame.Primitives.Reserve(128);
		FComposableCameraPrimitiveCaptureSink Capture(Frame.Primitives);
		RunningCamera->DrawCameraDebug(Capture, /*bDrawFrustum=*/true);

		if (ContextStack)
		{
			if (UComposableCameraDirector* ActiveDirector = ContextStack->GetActiveDirector())
			{
				if (UComposableCameraEvaluationTree* Tree = ActiveDirector->GetEvaluationTree())
				{
					Tree->DrawTransitionsDebug(Capture, /*bViewerIsOutsideCamera=*/true);
				}
			}
		}
	}

	FComposableCameraTrace::TraceEvaluation(GetWorld(), Frame);
}

void AComposableCameraPlayerCameraManager::TraceActiveCameraFrame(
	const FMinimalViewInfo& RenderedView,
	EComposableCameraTraceSourceKind SourceKind,
	uint64 FrameCycle)
{
	if (!FComposableCameraTrace::IsTraceEnabled()) return;

	FComposableCameraActiveTraceFrame Frame;
	Frame.FrameCycle = FrameCycle;
	Frame.SourceKind = SourceKind;
	Frame.RenderedPose = MakeTracePoseFromMinimalView(RenderedView);
	Frame.WorldId = GetComposableCameraTraceObjectId(GetWorld());
	Frame.PlayerCameraManagerId = GetComposableCameraTraceObjectId(this);

	if (APlayerController* PC = GetOwningPlayerController())
	{
		Frame.PlayerControllerId = GetComposableCameraTraceObjectId(PC);
		Frame.PawnId = GetComposableCameraTraceObjectId(PC->GetPawn());
	}

	if (AActor* ViewTargetActor = GetViewTarget())
	{
		Frame.ViewTargetActorId = GetComposableCameraTraceObjectId(ViewTargetActor);
		if (UCameraComponent* CameraComponent = ViewTargetActor->FindComponentByClass<UCameraComponent>())
		{
			Frame.CameraComponentId = GetComposableCameraTraceObjectId(CameraComponent);
		}
	}

	FComposableCameraTrace::TraceActiveCamera(GetWorld(), Frame);
}
#endif // UE_COMPOSABLE_CAMERA_TRACE

DECLARE_CYCLE_STAT(TEXT("PCM DoUpdateCamera"), STAT_CCS_PCM_DoUpdateCamera, STATGROUP_CCS);
DECLARE_CYCLE_STAT(TEXT("PCM UpdateActions"),  STAT_CCS_PCM_UpdateActions,  STATGROUP_CCS);

void AComposableCameraPlayerCameraManager::DoUpdateCamera(float DeltaTime)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_PCM_DoUpdateCamera);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_DoUpdateCamera);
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
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_RestorePriorFrameCache);
		FillCameraCache(LastDesiredView);
	}

	// Update camera actions.
	UpdateActions(DeltaTime);

	// Per-frame guard for ContextStack. Tick is the hot path. If the stack
	// subobject is missing (post-teardown reentry, exotic spawn order, GC race
	// before the next frame), bail out cleanly. Super::DoUpdateCamera already
	// ran above and the prior-frame cache is already restored, so the engine
	// sees a stable view and does not crash; we just skip our own Evaluate /
	// writeback for this frame.
	if (!ContextStack)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT(
			"DoUpdateCamera: ContextStack is null. Skipping CCS evaluation for this frame."));
		ReconcileCameraEvaluation();
		return;
	}

	FComposableCameraPose OutPose = ContextStack->Evaluate(DeltaTime);
	// Reconcile after the entire tree and patch pass: live referenced cameras
	// still contribute, while suspended/frozen cameras release world effects.
	ReconcileCameraEvaluation();

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_PCM_PostEvaluate);

		// Update RunningCamera and debug state. May change due to context auto-pop.
		RunningCamera = ContextStack->GetRunningCamera();
		CurrentContext = ContextStack->GetActiveContextName();
		FMinimalViewInfo DesiredView = GetCameraViewFromCameraPose(OutPose);
		CurrentCameraPose = OutPose;

		// Actor writeback is intentionally limited to Location / Rotation / FOV. I.e. things an
		// external observer would reasonably query on the camera actor. ProjectionMode, ortho
		// params, and PostProcessSettings are NOT pushed back onto the component: the component
		// holds the designer-authored post-process settings that GetCameraViewFromCameraPose reads
		// each frame, and nodes layer physical-camera/PP modifications transiently per-frame.
		// Writing PP back onto the component would create a feedback loop.
		if (RunningCamera)
		{
			RunningCamera->SetActorLocation(DesiredView.Location);
			RunningCamera->SetActorRotation(DesiredView.Rotation);
			RunningCamera->GetCameraComponent()->FieldOfView = DesiredView.FOV;
		}

		if (bSyncToControlRotation)
		{
			if (APlayerController* PC = GetOwningPlayerController())
			{
				PC->SetControlRotation(DesiredView.Rotation);
			}
		}

		LastDesiredView = DesiredView;
#if UE_COMPOSABLE_CAMERA_TRACE
		TraceCCSEvaluationFrame(
			OutPose,
			EComposableCameraTraceProjectionStatus::ProjectedToPCMCache,
			RewindTraceFrameCycle);
#endif
		FillCameraCache(DesiredView);
#if UE_COMPOSABLE_CAMERA_TRACE
		TraceActiveCameraFrame(
			DesiredView,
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

		if (!Action->OnCanExecute(DeltaTime, CurrentCameraPose))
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
		if (!IsValid(Action))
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

void AComposableCameraPlayerCameraManager::BuildModifierDebugString(FDisplayDebugManager& DisplayDebugManager)
{
	const auto& ModifierDataStruct = ModifierManager->GetModifierData();
	const auto& ModifierData = ModifierDataStruct.ModifierData;
	const auto& EffectiveModifiers = ModifierDataStruct.EffectiveModifiers;
	
	TStringBuilder<512> ModifierDataString;
	TStringBuilder<512> EffectiveModifiersString;
	TStringBuilder<512> Formatter;
	int IndentLevel = 0;
	
	const auto AddText = [&](auto& Builder, const TCHAR* Fmt, ...)
	{
		va_list Args;
		va_start(Args, Fmt);
		{
			Formatter.Reset();
			Formatter.AppendV(Fmt, Args);
			const TCHAR* Message = Formatter.ToString();
			Builder.Append(Message);
		}
		va_end(Args);
	};
	
	const auto GetIndentString = [&]()
	{
		return FString::ChrN(IndentLevel * 8, ' ');
	};
	
	DisplayDebugManager.SetFont(GEngine->GetLargeFont());

	// Build All Modifiers.
	DisplayDebugManager.SetDrawColor(FColor( 100, 20, 100 ));
	DisplayDebugManager.DrawString(FString("\nAll Modifiers"));
	DisplayDebugManager.SetDrawColor(FColor( 222, 100, 5 ));

	for (const auto& NodeModifiers : ModifierData)
	{
		const auto& NodeClass = NodeModifiers.Key;
		const auto& Modifiers = NodeModifiers.Value;

		AddText(ModifierDataString, TEXT("%s[Camera Node] %s:\n"), *GetIndentString(), *NodeClass->GetName());
		++IndentLevel;
		for (const auto& Modifier : Modifiers)
		{
			if (Modifier.Asset && Modifier.Modifier)
			{
				const FString QueryDescription = Modifier.Asset->CameraTagQuery.IsEmpty()
					? FString(TEXT("All Cameras"))
					: Modifier.Asset->CameraTagQuery.GetDescription();
				AddText(ModifierDataString,
					TEXT("%s[Modifier] %s from [Asset] %s with priority %d, query: %s\n"),
					*GetIndentString(),
					*Modifier.Modifier->GetName(),
					*Modifier.Asset->GetName(),
					Modifier.Asset->Priority,
					QueryDescription.IsEmpty() ? TEXT("Tag Query") : *QueryDescription);
			}
		}
		--IndentLevel;
	}
	
	DisplayDebugManager.DrawString(ModifierDataString.ToString());
	
	// Build Effective Modifiers.
	IndentLevel = 0;
	DisplayDebugManager.SetDrawColor(FColor( 100, 20, 100 ));
	DisplayDebugManager.DrawString(FString("Effective Modifiers"));
	DisplayDebugManager.SetDrawColor(FColor( 222, 100, 5 ));
	
	for (const auto& EffectiveModifier : EffectiveModifiers)
	{
		const auto& NodeClass = EffectiveModifier.Key;
		
		AddText(EffectiveModifiersString, TEXT("%s[Camera Node] %s:\n"), *GetIndentString(), *NodeClass->GetName());
			
		++IndentLevel;
		
		for (const auto& PropertyModifier : EffectiveModifier.Value)
		{
			const auto& Modifier = PropertyModifier.Value;
			if (Modifier.Asset && Modifier.Modifier)
			{
				const FString PropertyLabel = PropertyModifier.Key.IsNone()
					? FString(TEXT("Whole Node"))
					: PropertyModifier.Key.ToString();
				AddText(EffectiveModifiersString,
					TEXT("%s[Property] %s -> [Modifier] %s from [Asset] %s with priority %d\n"),
					*GetIndentString(),
					*PropertyLabel,
					*Modifier.Modifier->GetName(),
					*Modifier.Asset->GetName(),
					Modifier.Asset->Priority);
			}
		}
		
		--IndentLevel;
	}
	
	DisplayDebugManager.DrawString(EffectiveModifiersString.ToString());
}

void AComposableCameraPlayerCameraManager::GetPoseHistory(TArray<FComposableCameraPoseHistoryEntry>& OutHistory) const
{
	OutHistory.Reset();
#if !UE_BUILD_SHIPPING
	if (PoseHistoryCountUsed == 0)
	{
		return;
	}

	OutHistory.Reserve(PoseHistoryCountUsed);

	// When the ring is partially full (early frames) the oldest entry
	// sits at index 0 and the newest at PoseHistoryCountUsed - 1. When
	// full, the oldest is at PoseHistoryHead (the next-write slot, which
	// overwrote the oldest last tick) and we walk forward wrapping.
	const int32 Start = (PoseHistoryCountUsed == PoseHistoryCapacity)
		? PoseHistoryHead
		: 0;

	for (int32 i = 0; i < PoseHistoryCountUsed; ++i)
	{
		const int32 SrcIdx = (Start + i) % PoseHistoryCapacity;
		OutHistory.Add(PoseHistoryRing[SrcIdx]);
	}
#endif
}

#if !UE_BUILD_SHIPPING

/**
 * Freeze switch for the pose-history ring buffer.
 *
 * When set to 1, `CaptureCurrentFrameToPoseHistory` becomes a no-op -
 * the ring buffer stops receiving new entries, so the Pose History
 * debug panel's sparklines freeze in place. Intended for inspecting
 * the exact shape of a transition after the fact without the curves
 * scrolling away.
 *
 * The ring buffer is NOT cleared when freeze toggles back off. Capture
 * just resumes writing at the current head, which means the first frames
 * after unfreezing are mixed with up-to-2s-old pre-freeze content until
 * the ring rolls over. Acceptable trade-off for a debug tool. Clearing
 * would lose any "what led up to this" context the user might want.
 *
 * Lives here (not in the debug-panel cpp) because the gate is applied
 * at the capture site; the panel doesn't need to know about it.
 */
static TAutoConsoleVariable<int32> CVarPoseHistoryFreeze(
	TEXT("CCS.Debug.Panel.PoseHistory.Freeze"),
	0,
	TEXT("Freeze the pose-history ring buffer. 0=capture live (default), 1=stop capturing new entries so the sparkline panel holds its current shape."),
	ECVF_Default);

/** Read-only accessor for the debug panel so it can render a [FROZEN]
 *  indicator without duplicating the CVar declaration. Debug-only,
 *  compiled out in shipping along with the rest of the panel. */
bool AComposableCameraPlayerCameraManager::IsPoseHistoryFrozen()
{
	return CVarPoseHistoryFreeze.GetValueOnGameThread() != 0;
}

void AComposableCameraPlayerCameraManager::CaptureCurrentFrameToPoseHistory()
{
	// Freeze gate: when on, do nothing. The sparkline panel keeps
	// rendering whatever was in the ring at the moment the freeze
	// engaged. See the CVar comment for the resume-from-head rationale.
	if (CVarPoseHistoryFreeze.GetValueOnGameThread() != 0)
	{
		return;
	}

	// Lazy allocation: reserve the full capacity on first call so the
	// steady-state ring never reallocates. We don't pre-reserve in the
	// constructor because that'd pay 6 KB of memory in non-shipping even
	// when the Pose History panel is never shown. Pushing it to the
	// first real tick delays it until the camera is actually running.
	if (PoseHistoryRing.Num() == 0)
	{
		PoseHistoryRing.SetNum(PoseHistoryCapacity);
	}

	FComposableCameraPoseHistoryEntry& Slot = PoseHistoryRing[PoseHistoryHead];
	Slot.Position     = CurrentCameraPose.Position;
	Slot.Rotation     = CurrentCameraPose.Rotation;
	Slot.FOVDegrees   = static_cast<float>(CurrentCameraPose.GetEffectiveFieldOfView());
	Slot.GameTime     = GetWorld() ? static_cast<float>(GetWorld()->GetTimeSeconds()) : 0.f;
	Slot.ContextName  = CurrentContext;

	// Advance the head; wrap via modulo.
	PoseHistoryHead = (PoseHistoryHead + 1) % PoseHistoryCapacity;
	// PoseHistoryCountUsed grows until it hits capacity, then stays.
	if (PoseHistoryCountUsed < PoseHistoryCapacity)
	{
		++PoseHistoryCountUsed;
	}
}
#else
bool AComposableCameraPlayerCameraManager::IsPoseHistoryFrozen()
{
	return false;
}
#endif // !UE_BUILD_SHIPPING
