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
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "Transitions/ComposableCameraViewTargetTransition.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugPanelData.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "UObject/UObjectHash.h"
#endif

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

void AComposableCameraPlayerCameraManager::DisplayDebug(class UCanvas* Canvas,
	const FDebugDisplayInfo& DebugDisplay, float& YL, float& YPos)
{
#if !UE_BUILD_SHIPPING
	if (!Canvas || !GEngine)
	{
		return;
	}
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
		const UComposableCameraTypeAsset* TypeAsset = RunningCamera ? RunningCamera->GetSourceTypeAsset() : nullptr;
		const FString CameraDisplayName = TypeAsset
			? TypeAsset->GetName()
			: (RunningCamera && !RunningCamera->GetCameraTags().IsEmpty()
				? RunningCamera->GetCameraTags().ToStringSimple()
				: TEXT("(unknown)"));
		DrawHeader(*FString::Printf(TEXT("Running Camera: %s"), *CameraDisplayName));
	}

	if (RunningCamera)
	{
		const FComposableCameraEvaluator& Eval = RunningCamera->GetEvaluator();
		const UComposableCameraTypeAsset* TypeAsset = Eval.SourceTypeAsset.Get();

		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		DisplayDebugManager.DrawString(FString::Printf(TEXT("    Tags: %s"),
			Eval.CameraTags.IsEmpty()
				? TEXT("(none)")
				: *Eval.CameraTags.ToStringSimple()));

		if (RunningCamera->IsTransient())
		{
			DisplayDebugManager.DrawString(FString::Printf(TEXT("    Life: %.2f / %.2fs remaining"),
				RunningCamera->GetRemainingLifeTime(), RunningCamera->GetLifeTime()));
		}

		// ---- Camera Nodes ----
		const int32 NumCameraSlots = Eval.GetNumCameraNodeSlots();
		const int32 ActiveNodeCount = [&]()
		{
			int32 Count = 0;
			for (int32 i = 0; i < NumCameraSlots; ++i)
			{
				if (Eval.GetCameraNodeTemplate(i)) ++Count;
			}
			return Count;
		}();

		DrawSubHeader(*FString::Printf(TEXT("  Camera Nodes (%d)"), ActiveNodeCount));
		DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
		for (int32 i = 0; i < NumCameraSlots; ++i)
		{
			if (const UComposableCameraCameraNodeBase* Node = Eval.GetCameraNodeTemplate(i))
			{
				DisplayDebugManager.DrawString(FString::Printf(TEXT("    [%2d] %s"), i,
					*Node->GetClass()->GetName()));
			}
		}

		// ---- Compute Nodes ----
		const int32 NumComputeSlots = Eval.GetNumComputeNodeSlots();
		const int32 ActiveComputeCount = [&]()
		{
			int32 Count = 0;
			for (int32 i = 0; i < NumComputeSlots; ++i)
			{
				if (Eval.GetComputeNodeTemplate(i)) ++Count;
			}
			return Count;
		}();

		if (ActiveComputeCount > 0)
		{
			DrawSubHeader(*FString::Printf(TEXT("  Compute Nodes (%d)"), ActiveComputeCount));
			DisplayDebugManager.SetDrawColor(FColor(222, 100, 5));
			for (int32 i = 0; i < NumComputeSlots; ++i)
			{
				if (const UComposableCameraComputeNodeBase* Node = Eval.GetComputeNodeTemplate(i))
				{
					DisplayDebugManager.DrawString(FString::Printf(TEXT("    [%2d] %s"), i,
						*Node->GetClass()->GetName()));
				}
			}
		}

		// ---- Exposed Parameters ----
		if (TypeAsset && Eval.OwnedRuntimeDataBlock && Eval.OwnedRuntimeDataBlock->IsValid())
		{
			const FComposableCameraRuntimeDataBlock& DataBlock = *Eval.OwnedRuntimeDataBlock;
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
		if (TypeAsset && Eval.OwnedRuntimeDataBlock && Eval.OwnedRuntimeDataBlock->IsValid())
		{
			const FComposableCameraRuntimeDataBlock& DataBlock = *Eval.OwnedRuntimeDataBlock;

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
#endif // !UE_BUILD_SHIPPING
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
	Frame.ContextStackDepth = GetContextStackDepth();

	if (APlayerController* PC = GetOwningPlayerController())
	{
		Frame.PlayerControllerId = GetComposableCameraTraceObjectId(PC);
		Frame.OwnerPawnId = GetComposableCameraTraceObjectId(PC->GetPawn());
	}

	if (AActor* ViewTargetActor = GetViewTarget())
	{
		Frame.ViewTargetActorId = GetComposableCameraTraceObjectId(ViewTargetActor);
	}

	if (ContextStack)
	{
		if (UComposableCameraDirector* ActiveDirector = ContextStack->GetActiveDirector())
		{
			if (UComposableCameraEvaluationTree* Tree = ActiveDirector->GetEvaluationTree())
			{
				const TSharedPtr<FComposableCameraEvaluationTreeNode>& Root = Tree->GetRootNode();
				if (Root.IsValid() && Root->IsInner())
				{
					const auto& RootInner = Root->AsInner();
					if (const FComposableCameraTransitionEvaluator* RootTransEval = RootInner.TransitionEvaluator.Get())
					{
						if (!RootTransEval->IsFinished())
						{
							Frame.TransitionName = RootTransEval->GetTransitionClassFName();
							Frame.TransitionBlendWeight = RootTransEval->GetBlendWeightAt(RootTransEval->GetPercentage());
						}
					}
					else if (const UComposableCameraTransitionBase* RootTrans = RootInner.Transition.Get())
					{
						if (!RootTrans->IsFinished())
						{
							Frame.TransitionName = RootTrans->GetClass()->GetFName();
							Frame.TransitionBlendWeight = RootTrans->GetBlendWeightAt(RootTrans->GetPercentage());
						}
					}
				}
			}
		}
	}

	if (RunningCamera)
	{
		Frame.CameraTypeAssetName = RunningCamera->GetSourceTypeAsset()
			? RunningCamera->GetSourceTypeAsset()->GetFName()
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

void AComposableCameraPlayerCameraManager::BuildModifierDebugString(FDisplayDebugManager& DisplayDebugManager)
{
#if !UE_BUILD_SHIPPING
	if (!ModifierManager || !GEngine)
	{
		return;
	}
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

		AddText(ModifierDataString, TEXT("%s[Camera Node] %s:\n"), *GetIndentString(), NodeClass ? *NodeClass->GetName() : TEXT("<null>"));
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
		
		AddText(EffectiveModifiersString, TEXT("%s[Camera Node] %s:\n"), *GetIndentString(), NodeClass ? *NodeClass->GetName() : TEXT("<null>"));
			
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
#endif // !UE_BUILD_SHIPPING
}

#if !UE_BUILD_SHIPPING
void AComposableCameraPlayerCameraManager::BuildActivePatchDebugSnapshot(
	TArray<FComposableCameraPatchSnapshot>& OutPatches) const
{
	OutPatches.Reset();
	const UComposableCameraDirector* Director = GetActiveDirectorSafe();
	if (const UComposableCameraPatchManager* Manager = Director ? Director->GetPatchManager() : nullptr)
	{
		Manager->AppendDebugSnapshot(OutPatches);
	}
	if (GlobalPatchManager)
	{
		GlobalPatchManager->AppendDebugSnapshot(OutPatches);
	}

	if (const UWorld* World = GetWorld())
	{
		TArray<UObject*> Components;
		GetObjectsOfClass(UComposableCameraLevelSequenceComponent::StaticClass(), Components,
			/*bIncludeDerivedClasses=*/true, RF_ClassDefaultObject, EInternalObjectFlags::Garbage);
		for (UObject* Object : Components)
		{
			const auto* Component = Cast<UComposableCameraLevelSequenceComponent>(Object);
			if (IsValid(Component) && Component->GetWorld() == World)
			{
				Component->BuildSequencerPatchSnapshot(OutPatches);
			}
		}
	}
}
#endif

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
