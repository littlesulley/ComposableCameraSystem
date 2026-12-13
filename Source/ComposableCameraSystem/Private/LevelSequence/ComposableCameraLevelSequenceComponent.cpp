// Copyright 2026 Sulley. All Rights Reserved.

#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"

#include "CineCameraComponent.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "Debug/ComposableCameraTrace.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "EditorHooks/EditorHooks.h"
#include "GameFramework/Actor.h"
#include "IMovieScenePlayer.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "MovieScene.h"
#include "MovieSceneSequencePlayer.h"
#include "MovieSceneSpawnableAnnotation.h"
#include "MovieSceneSpawnRegister.h"
#include "Nodes/ComposableCameraCompositionFramingNode.h"
#include "Utils/ComposableCameraViewportUtils.h"

#if UE_COMPOSABLE_CAMERA_TRACE
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "ObjectTrace.h"
#endif

#if WITH_EDITOR
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "UObject/UnrealType.h"
#endif

namespace
{
	UComposableCameraLevelSequenceComponent::FRegisteredComponentSet GRegisteredLSComponents;

	bool AreOverlayParameterBlockEntriesEqual(
		const FComposableCameraParameterBlock& A,
		const FComposableCameraParameterBlock& B,
		FName Name)
	{
		const FComposableCameraParameterValue* ValA = A.Values.Find(Name);
		const FComposableCameraParameterValue* ValB = B.Values.Find(Name);
		if ((ValA != nullptr) != (ValB != nullptr))
		{
			return false;
		}
		if (ValA && ValB)
		{
			if (ValA->PinType != ValB->PinType
				|| ValA->StructType != ValB->StructType
				|| ValA->bHasObjectReference != ValB->bHasObjectReference)
			{
				return false;
			}
			if (ValA->bHasObjectReference)
			{
				return ValA->ObjectReference == ValB->ObjectReference;
			}
			return ValA->Data.Num() == ValB->Data.Num()
				&& (ValA->Data.Num() == 0
					|| FMemory::Memcmp(ValA->Data.GetData(), ValB->Data.GetData(), ValA->Data.Num()) == 0);
		}

		const FInstancedStruct* StructA = A.StructValues.Find(Name);
		const FInstancedStruct* StructB = B.StructValues.Find(Name);
		if ((StructA != nullptr) != (StructB != nullptr))
		{
			return false;
		}
		if (StructA && StructB)
		{
			if (!StructA->IsValid() || !StructB->IsValid())
			{
				return StructA->IsValid() == StructB->IsValid();
			}
			if (StructA->GetScriptStruct() != StructB->GetScriptStruct())
			{
				return false;
			}
			return StructA->GetScriptStruct()->CompareScriptStruct(
				StructA->GetMemory(), StructB->GetMemory(), PPF_None);
		}
		return A.HasValue(Name) == B.HasValue(Name);
	}

	void CopyParameterBlockEntry(
		const FComposableCameraParameterBlock& Src,
		FName Name,
		FComposableCameraParameterBlock& Dst)
	{
		if (const FComposableCameraParameterValue* Val = Src.Values.Find(Name))
		{
			FComposableCameraParameterValue Copy = *Val;
			Dst.StoreValue(Name, MoveTemp(Copy));
			return;
		}
		if (const FInstancedStruct* StructVal = Src.StructValues.Find(Name))
		{
			if (StructVal->IsValid())
			{
				Dst.SetStruct(Name, StructVal->GetScriptStruct(), StructVal->GetMemory());
			}
			else
			{
				Dst.RemoveValue(Name);
			}
			return;
		}
		if (const FScriptDelegate* DelVal = Src.DelegateValues.Find(Name))
		{
			Dst.SetDelegate(Name, *DelVal);
			return;
		}
		Dst.RemoveValue(Name);
	}

	void SnapshotPersistentExposedVariables(
		const UComposableCameraTypeAsset& Asset,
		const FComposableCameraParameterBlock& SourceParameters,
		FComposableCameraParameterBlock& OutSnapshot)
	{
		OutSnapshot.Reset();
		for (const FComposableCameraInternalVariable& Var : Asset.ExposedVariables)
		{
			if (Var.VariableName.IsNone() || Var.bResetEveryFrame)
			{
				continue;
			}
			if (SourceParameters.HasValue(Var.VariableName))
			{
				CopyParameterBlockEntry(SourceParameters, Var.VariableName, OutSnapshot);
			}
		}
	}

	bool IsRuntimeSequencePlayerOwningActor(
		IMovieScenePlayer& Player,
		AActor& Actor,
		const FMovieSceneSpawnableAnnotation& Annotation)
	{
		return Player.GetSpawnRegister()
			.FindSpawnedObject(Annotation.ObjectBindingID, Annotation.SequenceID)
			.Get() == &Actor;
	}

#if UE_COMPOSABLE_CAMERA_TRACE
	uint64 GetComposableCameraTraceObjectId(const UObject* Object)
	{
		return IsValid(Object) ? FObjectTrace::GetObjectId(Object) : 0;
	}

	FComposableCameraTracePose MakeTracePoseFromCCSPose(const FComposableCameraPose& Pose)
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
#endif

#if WITH_EDITOR
	bool DoesStructReferenceTargetStruct(const UStruct* Candidate, const UScriptStruct* Target, TSet<const UScriptStruct*>& Visited)
	{
		if (!Target)
		{
			return true;
		}
		if (!Candidate)
		{
			return false;
		}
		return FComposableCameraRuntimeDataBlock::DoesUStructReferenceStruct(Candidate, Target, Visited);
	}

	bool DoesParameterBlockReferenceStruct(const FComposableCameraParameterBlock& Block, const UScriptStruct* Target)
	{
		TSet<const UScriptStruct*> Visited;
		for (const TPair<FName, FInstancedStruct>& Pair : Block.StructValues)
		{
			if (!Target || FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(Pair.Value, Target))
			{
				return true;
			}
		}
		for (const TPair<FName, FComposableCameraParameterValue>& Pair : Block.Values)
		{
			if (Pair.Value.PinType == EComposableCameraPinType::Struct)
			{
				Visited.Reset();
				if (!Target || DoesStructReferenceTargetStruct(Pair.Value.StructType, Target, Visited))
				{
					return true;
				}
			}
		}
		return false;
	}

	bool ScrubParameterBlockForStruct(FComposableCameraParameterBlock& Block, const UScriptStruct* Target)
	{
		bool bRemovedAny = false;
		TSet<const UScriptStruct*> Visited;
		for (auto It = Block.StructValues.CreateIterator(); It; ++It)
		{
			if (!Target || FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(It.Value(), Target))
			{
				It.RemoveCurrent();
				bRemovedAny = true;
			}
		}
		for (auto It = Block.Values.CreateIterator(); It; ++It)
		{
			if (It.Value().PinType == EComposableCameraPinType::Struct)
			{
				Visited.Reset();
				if (!Target || DoesStructReferenceTargetStruct(It.Value().StructType, Target, Visited))
				{
					It.RemoveCurrent();
					bRemovedAny = true;
				}
			}
		}
		return bRemovedAny;
	}

	bool DoesDataBlockReferenceStruct(const FComposableCameraRuntimeDataBlock& DataBlock, const UScriptStruct* Target)
	{
		TSet<const UScriptStruct*> Visited;
		for (const FInstancedStruct& Slot : DataBlock.StructSlots)
		{
			if (Slot.IsValid())
			{
				if (!Target || FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(Slot, Target))
				{
					return true;
				}
			}
		}
		for (const FInstancedStruct& Slot : DataBlock.ResetSeedStructSlots)
		{
			if (Slot.IsValid())
			{
				if (!Target || FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(Slot, Target))
				{
					return true;
				}
			}
		}
		for (const TPair<int32, FComposableCameraRuntimeDataBlock::FSlotShape>& Pair : DataBlock.SlotShapes)
		{
			if (Pair.Value.PinType == EComposableCameraPinType::Struct && Pair.Value.StructType)
			{
				Visited.Reset();
				if (!Target || DoesStructReferenceTargetStruct(Pair.Value.StructType, Target, Visited))
				{
					return true;
				}
			}
		}
		return false;
	}

	bool DoesTypeAssetReferenceStruct(
		const UComposableCameraTypeAsset* Asset,
		const UScriptStruct* Target,
		TSet<const UComposableCameraTypeAsset*>& VisitedAssets)
	{
		if (!Asset || VisitedAssets.Contains(Asset))
		{
			return false;
		}
		if (!Target)
		{
			return true;
		}
		VisitedAssets.Add(Asset);

		TSet<const UScriptStruct*> Visited;
		for (const FComposableCameraExposedParameter& Param : Asset->ExposedParameters)
		{
			if (Param.StructType)
			{
				Visited.Reset();
				if (DoesStructReferenceTargetStruct(Param.StructType, Target, Visited))
				{
					return true;
				}
			}
		}
		for (const FComposableCameraInternalVariable& Var : Asset->ExposedVariables)
		{
			if (Var.StructType)
			{
				Visited.Reset();
				if (DoesStructReferenceTargetStruct(Var.StructType, Target, Visited))
				{
					return true;
				}
			}
		}
		for (const FComposableCameraInternalVariable& Var : Asset->InternalVariables)
		{
			if (Var.StructType)
			{
				Visited.Reset();
				if (DoesStructReferenceTargetStruct(Var.StructType, Target, Visited))
				{
					return true;
				}
			}
		}
		for (const UComposableCameraCameraNodeBase* NodeTemplate : Asset->NodeTemplates)
		{
			if (const UComposableCameraSubGraphNode* SubGraphNode = Cast<UComposableCameraSubGraphNode>(NodeTemplate))
			{
				for (int32 Branch = 0; Branch < SubGraphNode->GetBranchCount(); ++Branch)
				{
					if (DoesTypeAssetReferenceStruct(SubGraphNode->GetBranchAsset(Branch), Target, VisitedAssets))
					{
						return true;
					}
				}
			}
			else if (const UComposableCameraMixingCameraNode* MixNode = Cast<UComposableCameraMixingCameraNode>(NodeTemplate))
			{
				for (const FComposableCameraMixingCameraNodeCameraDefinition& Def : MixNode->Cameras)
				{
					if (DoesTypeAssetReferenceStruct(Def.CameraTypeAsset.Get(), Target, VisitedAssets))
					{
						return true;
					}
				}
			}
		}
		return false;
	}

	bool DoesEvaluatorReferenceStruct(const FComposableCameraEvaluator& Eval, const UScriptStruct* Target)
	{
		if (!Target)
		{
			return true;
		}
		if (DoesParameterBlockReferenceStruct(Eval.SourceParameterBlock, Target))
		{
			return true;
		}
		if (Eval.OwnedRuntimeDataBlock && DoesDataBlockReferenceStruct(*Eval.OwnedRuntimeDataBlock, Target))
		{
			return true;
		}
		if (Eval.CompiledLayout.IsValid())
		{
			if (DoesDataBlockReferenceStruct(Eval.CompiledLayout->BaseLayoutDataBlock, Target))
			{
				return true;
			}
			for (const FInstancedStruct& Slot : Eval.CompiledLayout->SeedStructSlotsWithVariables)
			{
				if (Slot.IsValid() && FComposableCameraRuntimeDataBlock::DoesInstancedStructReferenceStruct(Slot, Target))
				{
					return true;
				}
			}
		}
		if (Eval.SourceTypeAsset)
		{
			TSet<const UComposableCameraTypeAsset*> VisitedAssets;
			if (DoesTypeAssetReferenceStruct(Eval.SourceTypeAsset.Get(), Target, VisitedAssets))
			{
				return true;
			}
		}
		return false;
	}
#endif
}

UComposableCameraLevelSequenceComponent::UComposableCameraLevelSequenceComponent()
{
	PrimaryComponentTick.bCanEverTick = true;
	// Default off; OnRegister enables evaluation for every spawned LS actor.
	PrimaryComponentTick.bStartWithTickEnabled = false;
	// Editor preview & Sequencer scrubbing happen in editor-world tick;
	// SetComponentTickEnabled(true) within editor world respects this flag.
	bTickInEditor = true;

	// OutputCineCameraComponent is provided by the owning Actor:
	//   - AComposableCameraLevelSequenceActor assigns it during construction
	//     (the CineCamera is the Actor's RootComponent, created as a
	//     DefaultSubobject at the Actor level).
	//   - If the component is added to an arbitrary Actor (BlueprintSpawnableComponent),
	//     OnRegister falls back to FindComponentByClass on the owning Actor.
}

const UComposableCameraLevelSequenceComponent::FRegisteredComponentSet& UComposableCameraLevelSequenceComponent::GetRegisteredComponents()
{
	return GRegisteredLSComponents;
}

void UComposableCameraLevelSequenceComponent::OnRegister()
{
	Super::OnRegister();
	GRegisteredLSComponents.Add(this);

	// Fallback CineCamera lookup for arbitrary-Actor hosts (BlueprintSpawnableComponent).
	// AComposableCameraLevelSequenceActor pre-assigns OutputCineCameraComponent
	// in its constructor; for other hosts, find the first CineCamera on the
	// owning Actor. If none is found, projection is a no-op. The component
	// still evaluates, it just has no viewport terminal.
	if (!OutputCineCameraComponent)
	{
		if (AActor* Owner = GetOwner())
		{
			OutputCineCameraComponent = Owner->FindComponentByClass<UCineCameraComponent>();
		}
	}

	// Keep the bags in sync with the TypeAsset on first registration. Handles
	// loading a saved component whose TypeAsset interface has changed since the
	// last save (e.g. someone added a new ExposedParameter). MigrateToNewBagStruct
	// preserves existing values for surviving names + types.
	TypeAssetReference.RebuildBagsFromTypeAsset();

	// Spawn Tracks own actor lifetime; while the component exists, it evaluates.
	SetEvaluationEnabled(true);
}

void UComposableCameraLevelSequenceComponent::OnUnregister()
{
	GRegisteredLSComponents.Remove(this);
	// Editor-world counterpart to EndPlay. Sequencer Spawnable actors live in
	// the editor preview world (and in various transient worlds during asset
	// save / cook). Those worlds never invoke BeginPlay ->the actor's EndPlay
	// is never called ->our EndPlay override never runs->InternalCamera
	// leaks every time the Spawnable is destroyed and re-created. OnRegister /
	// OnUnregister fire reliably in both the editor and PIE, so cleaning up
	// here guarantees pairing.
	//
	// In PIE / Standalone, OnUnregister fires alongside the actor teardown
	// that also triggers EndPlay. The second DestroyInternalCamera is a no-op
	// because InternalCamera is already null. No double-free risk.
	DestroyInternalCamera();
	bHasCameraInstanceInitialTransform = false;
	Super::OnUnregister();
}

void UComposableCameraLevelSequenceComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	DestroyInternalCamera();
	bHasCameraInstanceInitialTransform = false;
	Super::EndPlay(EndPlayReason);
}

void UComposableCameraLevelSequenceComponent::BeginDestroy()
{
	GRegisteredLSComponents.Remove(this);
	Super::BeginDestroy();
}

void UComposableCameraLevelSequenceComponent::TickComponent(
	float DeltaTime,
	ELevelTick TickType,
	FActorComponentTickFunction* ThisTickFunction)
{
	Super::TickComponent(DeltaTime, TickType, ThisTickFunction);

	if (!bEvaluationEnabled || bCameraInstanceDriven)
	{
		return;
	}

	// Per-frame diagnostic. Enable with `Log LogComposableCameraSystem Verbose`
	// to see exactly which Spawnables are ticking each frame. Noisy at Verbose;
	// default Log level filters this out.
	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("LS tick [%s]"),
		GetOwner() ? *GetOwner()->GetName() : TEXT("<no owner>"));

	const bool bZeroDeltaEvaluation = bEvaluateNextTickWithZeroDelta;
	if (bZeroDeltaEvaluation)
	{
		bEvaluateNextTickWithZeroDelta = false;
	}

	const float EvaluationDeltaTime = bZeroDeltaEvaluation
		? 0.f
		: ResolveSequencerAwareDeltaTime(DeltaTime);
	EvaluateOnce(EvaluationDeltaTime);
}

UMovieSceneSequencePlayer* UComposableCameraLevelSequenceComponent::ResolveOwningSequencePlayer()
{
	AActor* Owner = GetOwner();
	if (!Owner)
	{
		CachedOwningSequencePlayer.Reset();
		return nullptr;
	}

	const TOptional<FMovieSceneSpawnableAnnotation> Annotation = FMovieSceneSpawnableAnnotation::Find(Owner);
	if (!Annotation.IsSet())
	{
		CachedOwningSequencePlayer.Reset();
		return nullptr;
	}

	if (UMovieSceneSequencePlayer* CachedPlayer = CachedOwningSequencePlayer.Get())
	{
		if (IsRuntimeSequencePlayerOwningActor(*CachedPlayer, *Owner, Annotation.GetValue()))
		{
			return CachedPlayer;
		}
		CachedOwningSequencePlayer.Reset();
	}

	UWorld* World = Owner->GetWorld();
	if (!World)
	{
		return nullptr;
	}

	for (TActorIterator<ALevelSequenceActor> It(World); It; ++It)
	{
		ALevelSequenceActor* SequenceActor = *It;
		ULevelSequencePlayer* SequencePlayer = SequenceActor
			? SequenceActor->GetSequencePlayer()
			: nullptr;
		if (!SequencePlayer)
		{
			continue;
		}

		if (IsRuntimeSequencePlayerOwningActor(*SequencePlayer, *Owner, Annotation.GetValue()))
		{
			CachedOwningSequencePlayer = SequencePlayer;
			return SequencePlayer;
		}
	}

	return nullptr;
}

float UComposableCameraLevelSequenceComponent::ResolveSequencerAwareDeltaTime(float WorldDeltaTime)
{
	if (WorldDeltaTime <= 0.f)
	{
		return 0.f;
	}

	float EditorSequencerDeltaTime = 0.f;
	if (FGetEditorSequencerPlaybackDeltaTime::TryGetDeltaTime(
		GetOwner(),
		WorldDeltaTime,
		EditorSequencerDeltaTime))
	{
		return FMath::Max(EditorSequencerDeltaTime, 0.f);
	}

	if (UMovieSceneSequencePlayer* SequencePlayer = ResolveOwningSequencePlayer())
	{
		return SequencePlayer->IsPlaying()
			? WorldDeltaTime * FMath::Abs(SequencePlayer->GetPlayRate())
			: 0.f;
	}

	return WorldDeltaTime;
}

void UComposableCameraLevelSequenceComponent::EvaluateCameraInstance(
	const UComposableCameraInstanceData& Values, float DeltaTime, bool bReset)
{
	bHasCameraInstanceResult = false;
	if (!bCameraInstanceDriven || !Values.IsTypeInterfaceCurrent() || !Values.IsTypeInterfaceValid()) return;
	if (!bHasCameraInstanceInitialTransform)
	{
		CameraInstanceInitialTransform = GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity;
		bHasCameraInstanceInitialTransform = true;
	}
	bool bApplyPersistentVariables = bReset;
	bool bNeedsBeginPlay = false;
	bool bAlreadyAppliedInputs = false;
	if (!InternalEvaluator.IsValid() || TypeAssetReference.TypeAsset != Values.Camera.TypeAsset
		|| CameraInstanceTypeRevision != Values.Camera.TypeAsset->GetEvaluationRevision())
	{
		// TypeAsset swap or graph EvaluationRevision bump: rebuild node instances cleanly
		// while preserving active Sequencer Patch overlays.
		// Never copy Values.Camera bags (which contain transient runtime AActor* refs)
		// into the serialized UPROPERTY TypeAssetReference; only sync TypeAsset identity.
		ReleaseInternalEvaluatorOnly();
		TypeAssetReference.TypeAsset = Values.Camera.TypeAsset;
		TypeAssetReference.Parameters.Reset();
		TypeAssetReference.Variables.Reset();
		CameraInstanceTypeRevision = Values.Camera.TypeAsset->GetEvaluationRevision();
		EnsureInternalCamera(&Values);
		bReset = true;
		bApplyPersistentVariables = true;
		bNeedsBeginPlay = true;
		bAlreadyAppliedInputs = true;
	}
	else if (bReset && !Values.bComposition)
	{
		// Discontinuous seek / bound-component edit on the same compiled TypeAsset:
		// cold-reset node properties, interpolators, and SeedStorage in-place with
		// ZERO World->SpawnActor and ZERO DuplicateObject allocations.
		const TSharedPtr<FComposableCameraEvaluator> ResetEvaluator = InternalEvaluator;
		ResetEvaluator->ResetState(
			CameraInstanceInitialTransform,
			nullptr,
			[this, &Values](FComposableCameraEvaluator& Eval)
			{
				if (Eval.OwnedRuntimeDataBlock)
				{
					Values.ApplyInputs(
						*Eval.OwnedRuntimeDataBlock,
						/*bApplyPersistentVariables=*/true,
						&LastAppliedInstanceVariables);
				}
			});
		if (InternalEvaluator != ResetEvaluator) return;
		bApplyPersistentVariables = true;
		bNeedsBeginPlay = true;
		bAlreadyAppliedInputs = true;
	}
	if (!InternalEvaluator.IsValid()) return;
	// Initialize, BeginPlay and Tick can unregister the component. Keep the
	// evaluator's arena alive and publish only if this is still its owner.
	const TSharedPtr<FComposableCameraEvaluator> Evaluating = InternalEvaluator;
	if (!bAlreadyAppliedInputs && InternalEvaluator->OwnedRuntimeDataBlock)
	{
		Values.ApplyInputs(
			*InternalEvaluator->OwnedRuntimeDataBlock,
			bApplyPersistentVariables,
			&LastAppliedInstanceVariables);
	}
	if (bNeedsBeginPlay)
	{
		Evaluating->BeginPlayEvaluator();
		if (InternalEvaluator != Evaluating) return;
	}
	if (Values.bComposition)
	{
		const float EffectiveAspect = UE::ComposableCameras::GetEffectiveAspectRatioForCineCamera(OutputCineCameraComponent);
		if (!CachedFramingEvaluator)
		{
			CachedFramingEvaluator = InternalEvaluator->FindCameraNodeEvaluatorOfClass<FComposableCameraCompositionFramingNodeEvaluator>(
				UComposableCameraCompositionFramingNode::StaticClass());
		}
		if (CachedFramingEvaluator)
		{
			CachedFramingEvaluator->SetExternalAspectRatioOverride(EffectiveAspect);
			CachedFramingEvaluator->SetActiveShotsFromSequencer(Values.Shot, nullptr, nullptr, 0.f, bReset);
		}
		else
		{
			UComposableCameraCompositionFramingNode* Framing = CachedFramingNode.Get();
			if (!Framing)
			{
				for (UComposableCameraCameraNodeBase* Node : InternalEvaluator->CameraNodes)
				{
					if (auto* Found = Cast<UComposableCameraCompositionFramingNode>(Node))
					{
						Framing = Found;
						CachedFramingNode = Found;
						break;
					}
				}
			}
			if (Framing)
			{
				Framing->SetExternalAspectRatioOverride(EffectiveAspect);
				Framing->SetActiveShotsFromSequencer(Values.Shot, nullptr, nullptr, 0.f, bReset);
			}
		}
	}
	// A render frame can contain several MovieScene subframe samples.
#if UE_COMPOSABLE_CAMERA_TRACE
	const uint64 RewindTraceFrameCycle = FPlatformTime::Cycles64();
#endif
	Evaluating->InvalidateTickCache();
	FComposableCameraPose Pose = Evaluating->TickEvaluator(DeltaTime);
	if (InternalEvaluator != Evaluating) return;
	bSequencerPatchOverlayDirty = false;
	const bool bOverlayApplied = !SequencerPatchOverlays.IsEmpty() && ApplySequencerPatchOverlays(Pose, DeltaTime);
	if (InternalEvaluator != Evaluating) return;
	const EComposableCameraTraceProjectionStatus ProjectionStatus = ProjectPoseToCineCamera(Pose, bOverlayApplied);
	bHasCameraInstanceResult = (ProjectionStatus == EComposableCameraTraceProjectionStatus::ProjectedToCineCamera);
#if UE_COMPOSABLE_CAMERA_TRACE
	TraceLevelSequenceEvaluationFrame(Pose, ProjectionStatus, RewindTraceFrameCycle);
#endif
}

void UComposableCameraLevelSequenceComponent::FlushPendingSequencerPatchOverlays()
{
	if (!bCameraInstanceDriven || !bSequencerPatchOverlayDirty || !bHasCameraInstanceResult || !InternalEvaluator.IsValid())
	{
		return;
	}
	bSequencerPatchOverlayDirty = false;
	const TSharedPtr<FComposableCameraEvaluator> Evaluating = InternalEvaluator;
	FComposableCameraPose PatchedPose = Evaluating->CameraPose;
	const bool bOverlayApplied = !SequencerPatchOverlays.IsEmpty() && ApplySequencerPatchOverlays(PatchedPose, 0.f);
	if (InternalEvaluator != Evaluating) return;
	ProjectPoseToCineCamera(PatchedPose, bOverlayApplied);
}

void UComposableCameraLevelSequenceComponent::ReleaseCameraInstance()
{
	if (bCameraInstanceDriven)
	{
		DestroyInternalCamera();
	}
	LastAppliedInstanceVariables.Reset();
	bSequencerPatchOverlayDirty = false;
	bHasCameraInstanceResult = false;
}

void UComposableCameraLevelSequenceComponent::EvaluateOnce(float DeltaTime)
{
	if (!TypeAssetReference.TypeAsset)
	{
		return;
	}

	// Detect TypeAsset swap / graph EvaluationRevision bump (e.g. Build in the Camera Graph
	// editor while this actor ticks in the editor viewport) so we never keep evaluating a stale
	// compiled layout with the new asset's parameter schema.
	if (InternalEvaluator.IsValid()
		&& (InternalEvaluator->SourceTypeAsset.Get() != TypeAssetReference.TypeAsset.Get()
			|| FreeStandingTypeRevision != TypeAssetReference.TypeAsset->GetEvaluationRevision()))
	{
		ReleaseInternalEvaluatorOnly();
		TypeAssetReference.RebuildBagsFromTypeAsset();
	}

	EnsureInternalCamera();

	if (!InternalEvaluator.IsValid())
	{
		return;
	}

#if UE_COMPOSABLE_CAMERA_TRACE
	const uint64 RewindTraceFrameCycle = FPlatformTime::Cycles64();
#endif

	if (InternalEvaluator->OwnedRuntimeDataBlock)
	{
		ReusableEvaluationBlock.Reset();
		ReusableVariableEvaluationBlock.Reset();
		if (TypeAssetReference.TypeAsset)
		{
			ReusableEvaluationBlock.Reserve(TypeAssetReference.TypeAsset->ExposedParameters.Num());
			ReusableVariableEvaluationBlock.Reserve(TypeAssetReference.TypeAsset->ExposedVariables.Num());
		}
		// Parameters and variables are separate slot namespaces: apply each only to its own
		// namespace so a same-named persistent variable is never overwritten by a parameter.
		TypeAssetReference.BuildParameterAndVariableBlocks(
			ReusableEvaluationBlock, ReusableVariableEvaluationBlock, &LastAppliedVariablesSnapshot);
		TypeAssetReference.TypeAsset->ApplyParameterInputs(*InternalEvaluator->OwnedRuntimeDataBlock, ReusableEvaluationBlock,
			/*bApplyExposedVariables=*/false, /*bApplyExposedParameters=*/true);
		TypeAssetReference.TypeAsset->ApplyParameterInputs(*InternalEvaluator->OwnedRuntimeDataBlock, ReusableVariableEvaluationBlock,
			/*bApplyExposedVariables=*/true, /*bApplyExposedParameters=*/false);
	}

	const TSharedPtr<FComposableCameraEvaluator> Evaluating = InternalEvaluator;
	FComposableCameraPose Pose = Evaluating->TickEvaluator(DeltaTime);
	if (InternalEvaluator != Evaluating) return;

	// Sequencer patch overlay pass. Runs in all worlds (Editor preview AND
	// PIE / Game / Standalone). Patches added through the BP library
	// `AddCameraPatch` go through a separate gameplay PCM/Director path; this
	// LS Component path handles ONLY Sequencer-driven patches whose section
	// has TargetActorBinding set to this actor. Applied AFTER InternalCamera's
	// tick + BEFORE projection so patches see the LS Component's clean base
	// pose as upstream and the CineCamera receives the final patched pose.
	// This intentionally also writes FOV (CineCamera's optics are touched
	// here) so DollyZoom-style patches preview correctly. The projection
	// path proper still leaves optics alone for the non-overlay case.
	//
	// Spawn Tracks own LS Actor lifetime, so Sequencer patches are visible
	// only while their host LS Actor exists and ticks.
	bool bOverlayApplied = false;
	if (SequencerPatchOverlays.Num() > 0)
	{
		bOverlayApplied = ApplySequencerPatchOverlays(Pose, DeltaTime);
		if (InternalEvaluator != Evaluating) return;
	}

	const EComposableCameraTraceProjectionStatus ProjectionStatus = ProjectPoseToCineCamera(Pose, bOverlayApplied);
#if UE_COMPOSABLE_CAMERA_TRACE
	TraceLevelSequenceEvaluationFrame(Pose, ProjectionStatus, RewindTraceFrameCycle);
#endif
}

#if WITH_EDITOR
void UComposableCameraLevelSequenceComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	const FName PropertyName = PropertyChangedEvent.GetPropertyName();
	const FName MemberName   = PropertyChangedEvent.MemberProperty
		? PropertyChangedEvent.MemberProperty->GetFName()
		: NAME_None;

	// Swapping the TypeAsset or rewiring the reference struct entirely: rebuild
	// both bags (names / types may have shifted) and spawn a fresh internal
	// camera so the Details-panel change is reflected in the viewport immediately.
	const bool bIsReferenceEdit =
		MemberName == GET_MEMBER_NAME_CHECKED(UComposableCameraLevelSequenceComponent, TypeAssetReference);

	const bool bIsTypeAssetEdit =
		PropertyName == GET_MEMBER_NAME_CHECKED(FComposableCameraTypeAssetReference, TypeAsset);

	if (bIsReferenceEdit || bIsTypeAssetEdit)
	{
		// TypeAsset swap: bag layout may change, exposed parameter set may
		// change, the whole camera-construction result could shift. Rebuild
		// from scratch.
		TypeAssetReference.RebuildBagsFromTypeAsset();
		RebuildInternalCamera();
		return;
	}

	// Bag value edits (Parameters / Variables) do not rebuild the camera.
	// The next TickComponent re-applies the bag via
	// ApplyParameterInputs, which is O(exposed-input count) and cheap
	// enough to pay once per frame. This also matches the Sequencer-driven
	// path: when a property track writes to the bag's backing field, the
	// same per-tick re-apply picks it up automatically. No special hook.
}

void UComposableCameraLevelSequenceComponent::HandleUserDefinedStructPreChange(const UScriptStruct* ChangedStruct)
{
	if (InternalEvaluator.IsValid())
	{
		const bool bReferencedBeforePreChange = DoesEvaluatorReferenceStruct(*InternalEvaluator, ChangedStruct);
		const bool bEvalAffected = InternalEvaluator->HandleUserDefinedStructPreChange(ChangedStruct);
		if (bEvalAffected || bReferencedBeforePreChange)
		{
			ReleaseInternalEvaluatorOnly();
		}
	}

	if (ChangedStruct)
	{
		ReusableEvaluationBlock.ResetStructValuesForStructChange(ChangedStruct);
		ReusableVariableEvaluationBlock.ResetStructValuesForStructChange(ChangedStruct);
		ReusableOverlayEvaluationBlock.ResetStructValuesForStructChange(ChangedStruct);
		LastAppliedVariablesSnapshot.ResetStructValuesForStructChange(ChangedStruct);
	}
	ScrubParameterBlockForStruct(ReusableEvaluationBlock, ChangedStruct);
	ScrubParameterBlockForStruct(ReusableVariableEvaluationBlock, ChangedStruct);
	ScrubParameterBlockForStruct(ReusableOverlayEvaluationBlock, ChangedStruct);
	ScrubParameterBlockForStruct(LastAppliedVariablesSnapshot, ChangedStruct);

	if (const UPropertyBag* BagStruct = LastAppliedInstanceVariables.GetPropertyBagStruct())
	{
		TSet<const UScriptStruct*> Visited;
		if (!ChangedStruct || DoesStructReferenceTargetStruct(BagStruct, ChangedStruct, Visited))
		{
			LastAppliedInstanceVariables.Reset();
		}
	}

	bool bClearedAnyOverlay = false;
	TArray<TSharedPtr<FComposableCameraEvaluator>, TInlineAllocator<4>> ReleasedOverlays;
	for (TPair<TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>, FComposableCameraSequencerPatchOverlay>& Pair : SequencerPatchOverlays)
	{
		const bool bParamsMatched = ScrubParameterBlockForStruct(Pair.Value.LatestParameters, ChangedStruct);
		const bool bVarsMatched = ScrubParameterBlockForStruct(Pair.Value.LatestVariables, ChangedStruct);
		const bool bSnapshotMatched = ScrubParameterBlockForStruct(Pair.Value.LastAppliedVariablesSnapshot, ChangedStruct);
		if (ChangedStruct)
		{
			Pair.Value.LatestParameters.ResetStructValuesForStructChange(ChangedStruct);
			Pair.Value.LatestVariables.ResetStructValuesForStructChange(ChangedStruct);
			Pair.Value.LastAppliedVariablesSnapshot.ResetStructValuesForStructChange(ChangedStruct);
		}
		const bool bEvalReferencedBeforePreChange = Pair.Value.Evaluator.IsValid()
			&& DoesEvaluatorReferenceStruct(*Pair.Value.Evaluator, ChangedStruct);
		const bool bEvalAffected = Pair.Value.Evaluator.IsValid()
			&& Pair.Value.Evaluator->HandleUserDefinedStructPreChange(ChangedStruct);
		if (bParamsMatched || bVarsMatched || bSnapshotMatched || bEvalAffected || bEvalReferencedBeforePreChange)
		{
			if (Pair.Value.Evaluator)
			{
				ReleasedOverlays.Add(MoveTemp(Pair.Value.Evaluator));
			}
			Pair.Value.BuiltPatchAsset.Reset();
			Pair.Value.BuiltRevision = 0;
			Pair.Value.LastAppliedVariablesSnapshot.Reset();
			Pair.Value.bHasAppliedInitialVariables = false;
			bClearedAnyOverlay = true;
		}
	}

	// Teardown callbacks may remove or add sections. Finish the map walk first.
	if (!IsGarbageCollecting())
	{
		for (const TSharedPtr<FComposableCameraEvaluator>& Released : ReleasedOverlays)
		{
			Released->StopEvaluation();
			Released->TeardownNodes();
		}
	}
	if (bClearedAnyOverlay && bCameraInstanceDriven)
	{
		bSequencerPatchOverlayDirty = true;
	}
}
#endif

void UComposableCameraLevelSequenceComponent::SetEvaluationEnabled(bool bEnabled)
{
	const bool bWasEnabled = bEvaluationEnabled;

	if (bWasEnabled != bEnabled)
	{
		// Diagnostic: log local evaluation switches with the owning actor's name.
		// Enable with `Log LogComposableCameraSystem Log` (default). These
		// fire only on change, so they're low-noise.
		UE_LOG(LogComposableCameraSystem, Log,
			TEXT("LS evaluation [%s]: %s -> %s"),
			GetOwner() ? *GetOwner()->GetName() : TEXT("<no owner>"),
			bWasEnabled ? TEXT("ON") : TEXT("OFF"),
			bEnabled ? TEXT("ON") : TEXT("OFF"));
	}

	bEvaluationEnabled = bEnabled;
	SetComponentTickEnabled(bEnabled);
	if (!bEnabled)
	{
		bEvaluateNextTickWithZeroDelta = false;

		// Drop the internal camera when told to stop evaluating.
		DestroyInternalCamera();
		return;
	}

	// Defer the zero-delta warm-up until TickComponent,
	// after Sequencer property tracks have written current bag values.
	if (bEnabled && !bWasEnabled)
	{
		bEvaluateNextTickWithZeroDelta = true;
	}
}

void UComposableCameraLevelSequenceComponent::EnsureInternalCamera(const UComposableCameraInstanceData* InstanceValues)
{
	if (InternalEvaluator.IsValid())
	{
		return;
	}

	UWorld* World = GetWorld();
	UComposableCameraTypeAsset* TypeAsset = InstanceValues ? InstanceValues->Camera.TypeAsset.Get() : TypeAssetReference.TypeAsset.Get();
	if (!World || !TypeAsset)
	{
		return;
	}

	const FTransform SpawnTransform = bCameraInstanceDriven && bHasCameraInstanceInitialTransform
		? CameraInstanceInitialTransform
		: (GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity);

	TSharedRef<FComposableCameraEvaluator> NewEvaluator = MakeShared<FComposableCameraEvaluator>();
	NewEvaluator->ForcePoses(SpawnTransform);
	NewEvaluator->BindContext(/*InManager=*/nullptr, /*InContextOwner=*/this);

	// Install before initialization so GC can trace the new nodes and disabling
	// evaluation in InitializeNode cannot be undone by a late assignment.
	InternalEvaluator = NewEvaluator;
	FreeStandingTypeRevision = TypeAsset->GetEvaluationRevision();

	if (InstanceValues)
	{
		// Pass an empty SourceParameterBlock so Frame-0 values (especially AActor* subjects)
		// are never permanently pinned or replayed before InitializeNodes() on ResetState().
		// Apply current-frame InstanceValues inside PreInitializeNodeCallback right before InitializeNodes().
		LastAppliedVariablesSnapshot.Reset();
		LastAppliedInstanceVariables.Reset();
		NewEvaluator->BuildFromTypeAsset(
			TypeAsset,
			FComposableCameraParameterBlock{},
			[this, InstanceValues](FComposableCameraEvaluator& Eval)
			{
				if (Eval.OwnedRuntimeDataBlock)
				{
					InstanceValues->ApplyInputs(
						*Eval.OwnedRuntimeDataBlock,
						/*bApplyPersistentVariables=*/true,
						&LastAppliedInstanceVariables);
				}
			});
	}
	else
	{
		// Never pass Frame-0 values as SourceParameterBlock (it would permanently pin Actor/Object
		// refs across ResetState). Apply parameters and variables to their own namespaces inside
		// PreInitializeNodeCallback, and snapshot only persistent (!bResetEveryFrame) variables.
		FComposableCameraParameterBlock InitParams;
		FComposableCameraParameterBlock InitVars;
		LastAppliedVariablesSnapshot.Reset();
		TypeAssetReference.BuildParameterAndVariableBlocks(InitParams, InitVars, &LastAppliedVariablesSnapshot);
		// bResetEveryFrame variables are not snapshotted by the call above; persistent ones are.

		NewEvaluator->BuildFromTypeAsset(
			TypeAsset,
			FComposableCameraParameterBlock{},
			[TypeAsset, &InitParams, &InitVars](FComposableCameraEvaluator& Eval)
			{
				if (TypeAsset && Eval.OwnedRuntimeDataBlock)
				{
					TypeAsset->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, InitParams,
						/*bApplyExposedVariables=*/false, /*bApplyExposedParameters=*/true);
					TypeAsset->ApplyParameterInputs(*Eval.OwnedRuntimeDataBlock, InitVars,
						/*bApplyExposedVariables=*/true, /*bApplyExposedParameters=*/false);
					TypeAsset->ApplyDelegateBindingsToEvaluator(
						Eval.OwnedRuntimeDataBlock.Get(),
						Eval.CameraNodes,
						Eval.ComputeNodes,
						Eval.ComputeNodeTemplateIndices,
						InitParams,
						/*bWarnOnMissingRequired=*/false);
				}
			});
		if (InternalEvaluator == NewEvaluator)
		{
			NewEvaluator->BeginPlayEvaluator();
		}
	}
}

void UComposableCameraLevelSequenceComponent::RebuildInternalCamera()
{
	DestroyInternalCamera();
	EnsureInternalCamera();
}

void UComposableCameraLevelSequenceComponent::NotifyTypeAssetExternallyChanged()
{
	TypeAssetReference.RebuildBagsFromTypeAsset();
	RebuildInternalCamera();
}

void UComposableCameraLevelSequenceComponent::ReleaseInternalEvaluatorOnly()
{
	CachedFramingEvaluator = nullptr;
	CachedFramingNode.Reset();
	ReusableEvaluationBlock.Reset();
	ReusableVariableEvaluationBlock.Reset();
	ReusableOverlayEvaluationBlock.Reset();
	LastAppliedVariablesSnapshot.Reset();
	LastAppliedInstanceVariables.Reset();
	FreeStandingTypeRevision = 0;
	if (TSharedPtr<FComposableCameraEvaluator> Released = MoveTemp(InternalEvaluator))
	{
		if (!IsGarbageCollecting())
		{
			Released->StopEvaluation();
			Released->TeardownNodes();
		}
	}
}

void UComposableCameraLevelSequenceComponent::DestroyInternalCamera()
{
	bHasCameraInstanceResult = false;
	FSequencerPatchOverlayMap RetiredOverlays = MoveTemp(SequencerPatchOverlays);
	ReleaseInternalEvaluatorOnly();

	for (auto& Pair : RetiredOverlays)
	{
		if (TSharedPtr<FComposableCameraEvaluator> ReleasedOverlay = MoveTemp(Pair.Value.Evaluator))
		{
			if (!IsGarbageCollecting())
			{
				ReleasedOverlay->StopEvaluation();
				ReleasedOverlay->TeardownNodes();
			}
		}
	}
}

void UComposableCameraLevelSequenceComponent::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraLevelSequenceComponent* This = CastChecked<UComposableCameraLevelSequenceComponent>(InThis);

	if (This->InternalEvaluator.IsValid())
	{
		This->InternalEvaluator->AddReferencedObjects(Collector);
	}

	for (TPair<TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>, FComposableCameraSequencerPatchOverlay>& Pair : This->SequencerPatchOverlays)
	{
		if (Pair.Value.Evaluator.IsValid())
		{
			Pair.Value.Evaluator->AddReferencedObjects(Collector);
		}
		Collector.AddPropertyReferencesWithStructARO(
			FComposableCameraParameterBlock::StaticStruct(),
			&Pair.Value.LatestParameters);
		Collector.AddPropertyReferencesWithStructARO(
			FComposableCameraParameterBlock::StaticStruct(),
			&Pair.Value.LatestVariables);
		Collector.AddPropertyReferencesWithStructARO(
			FComposableCameraParameterBlock::StaticStruct(),
			&Pair.Value.LastAppliedVariablesSnapshot);
	}

	Super::AddReferencedObjects(InThis, Collector);
}

EComposableCameraTraceProjectionStatus UComposableCameraLevelSequenceComponent::ProjectPoseToCineCamera(
	const FComposableCameraPose& Pose, bool bForceProjectOptics)
{
	if (!OutputCineCameraComponent)
	{
		return EComposableCameraTraceProjectionStatus::SkippedMissingOutputComponent;
	}

	if (InternalEvaluator.IsValid() && InternalEvaluator->bLastTickFramingFailed)
	{
		return EComposableCameraTraceProjectionStatus::SkippedFramingFailed;
	}

	OutputCineCameraComponent->SetWorldLocationAndRotation(Pose.Position, Pose.Rotation);

	// Managed instance outputs own their optics; free-standing LS actors leave
	// designer-authored CineCamera optics untouched unless an active Patch overlay forces FOV.
	if (bCameraInstanceDriven)
	{
		if ((Pose.FieldOfView > 0.f && Pose.FocalLength < 0.f) || bForceProjectOptics)
		{
			OutputCineCameraComponent->SetFieldOfView(static_cast<float>(Pose.GetEffectiveFieldOfView()));
		}
		else if (Pose.FocalLength > 0.f)
		{
			OutputCineCameraComponent->CurrentFocalLength = Pose.FocalLength;
		}

		if (Pose.Aperture > 0.f)
		{
			OutputCineCameraComponent->CurrentAperture = Pose.Aperture;
		}

		if (Pose.FocusDistance > 0.f)
		{
			OutputCineCameraComponent->FocusSettings.ManualFocusDistance = Pose.FocusDistance;
		}
	}
	else if (bForceProjectOptics)
	{
		OutputCineCameraComponent->SetFieldOfView(static_cast<float>(Pose.GetEffectiveFieldOfView()));
	}

	return EComposableCameraTraceProjectionStatus::ProjectedToCineCamera;
}

#if UE_COMPOSABLE_CAMERA_TRACE
void UComposableCameraLevelSequenceComponent::TraceLevelSequenceEvaluationFrame(
	const FComposableCameraPose& Pose,
	EComposableCameraTraceProjectionStatus ProjectionStatus,
	uint64 FrameCycle)
{
	if (!FComposableCameraTrace::IsTraceEnabled()) return;

	FComposableCameraEvaluationTraceFrame Frame;
	Frame.FrameCycle = FrameCycle;
	Frame.SourceKind = EComposableCameraTraceSourceKind::CCS_LevelSequence;
	Frame.ProjectionStatus = ProjectionStatus;
	Frame.WorldId = GetComposableCameraTraceObjectId(GetWorld());
	Frame.SourceObjectId = GetComposableCameraTraceObjectId(this);
	Frame.ViewTargetActorId = GetComposableCameraTraceObjectId(GetOwner());
	Frame.CameraTypeAssetName = TypeAssetReference.TypeAsset
		? TypeAssetReference.TypeAsset->GetFName()
		: NAME_None;
	Frame.CCSPose = MakeTracePoseFromCCSPose(Pose);

	if (InternalEvaluator.IsValid())
	{
		Frame.Primitives.Reserve(128);
		FComposableCameraPrimitiveCaptureSink Capture(Frame.Primitives);
		InternalEvaluator->DrawDebug(Capture, /*bDrawFrustum=*/true);
	}

	FComposableCameraTrace::TraceEvaluation(GetWorld(), Frame);
}
#endif

void UComposableCameraLevelSequenceComponent::SetSequencerPatchOverlay(
	UMovieSceneComposableCameraPatchSection* Section,
	const FComposableCameraParameterBlock& Parameters,
	float EnvelopeAlpha)
{
	// Legacy merged block: treat it as both the parameter and the variable source.
	SetSequencerPatchOverlay(Section, Parameters, Parameters, EnvelopeAlpha);
}

void UComposableCameraLevelSequenceComponent::SetSequencerPatchOverlay(
	UMovieSceneComposableCameraPatchSection* Section,
	const FComposableCameraParameterBlock& Parameters,
	const FComposableCameraParameterBlock& Variables,
	float EnvelopeAlpha)
{
	if (!Section || !Section->PatchAsset)
	{
		return;
	}

	const uint32 CurrentAssetRevision = Section->PatchAsset->GetEvaluationRevision();
	const auto* Previous = SequencerPatchOverlays.Find(Section);
	if (Previous && Previous->Evaluator.IsValid()
		&& (Previous->BuiltPatchAsset.Get() != Section->PatchAsset || Previous->BuiltRevision != CurrentAssetRevision))
	{
		RemoveSequencerPatchOverlay(Section);
		if (SequencerPatchOverlays.Contains(Section))
		{
			// Teardown installed a newer overlay for this same section.
			return;
		}
	}

	FComposableCameraSequencerPatchOverlay& Overlay = SequencerPatchOverlays.FindOrAdd(Section);
	Overlay.LatestParameters = Parameters;
	Overlay.LatestVariables = Variables;
	Overlay.Alpha = FMath::Clamp(EnvelopeAlpha, 0.f, 1.f);

	// Lazy-spawn the evaluator on first use or after PatchAsset / graph revision change.
	if (!Overlay.Evaluator.IsValid())
	{
		UWorld* World = GetWorld();
		if (!World)
		{
			SequencerPatchOverlays.Remove(Section);
			return;
		}

		UComposableCameraPatchTypeAsset* PatchAsset = Section->PatchAsset;
		TSharedRef<FComposableCameraEvaluator> NewEvaluator = MakeShared<FComposableCameraEvaluator>();
		NewEvaluator->ForcePoses(GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity);
		NewEvaluator->BindContext(/*InManager=*/nullptr, /*InContextOwner=*/this);
		// Finish all map writes before InitializeNode can remove this section
		// or cause the overlay map to reallocate.
		Overlay.Evaluator = NewEvaluator;
		Overlay.BuiltPatchAsset = PatchAsset;
		Overlay.BuiltRevision = CurrentAssetRevision;
		SnapshotPersistentExposedVariables(*PatchAsset, Variables, Overlay.LastAppliedVariablesSnapshot);
		Overlay.bHasAppliedInitialVariables = true;
		// Pass empty SourceParameterBlock so Frame-0 AActor* refs are never permanently pinned;
		// apply current-frame Parameters & delegates in PreInitializeNodeCallback before InitializeNodes().
		NewEvaluator->BuildFromTypeAsset(
			PatchAsset,
			FComposableCameraParameterBlock{},
			[PatchAsset, &Parameters, &Variables](FComposableCameraEvaluator& Eval)
			{
				if (PatchAsset && Eval.OwnedRuntimeDataBlock)
				{
					PatchAsset->ApplyParameterInputs(
						*Eval.OwnedRuntimeDataBlock,
						Parameters,
						/*bApplyExposedVariables=*/false,
						/*bApplyExposedParameters=*/true);
					PatchAsset->ApplyParameterInputs(
						*Eval.OwnedRuntimeDataBlock,
						Variables,
						/*bApplyExposedVariables=*/true,
						/*bApplyExposedParameters=*/false);
					PatchAsset->ApplyDelegateBindingsToEvaluator(
						Eval.OwnedRuntimeDataBlock.Get(),
						Eval.CameraNodes,
						Eval.ComputeNodes,
						Eval.ComputeNodeTemplateIndices,
						Parameters,
						/*bWarnOnMissingRequired=*/false);
				}
			});
		const auto* Current = SequencerPatchOverlays.Find(Section);
		if (!Current || Current->Evaluator != NewEvaluator) return;
		NewEvaluator->BeginPlayEvaluator();
	}

	// For bCameraInstanceDriven outputs, defer overlay evaluation to Finalization
	// (EvaluateCameraInstance / FlushPendingSequencerPatchOverlays) so N active patch
	// sections do not trigger O(N^2) dt=0 re-evaluations during MovieScene Evaluation phase.
	if (bCameraInstanceDriven)
	{
		bSequencerPatchOverlayDirty = true;
	}
}

void UComposableCameraLevelSequenceComponent::RemoveSequencerPatchOverlay(
	UMovieSceneComposableCameraPatchSection* Section)
{
	if (!Section)
	{
		RemoveStaleSequencerPatchOverlays();
		return;
	}
	RemoveSequencerPatchOverlay(TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>(Section));
}

void UComposableCameraLevelSequenceComponent::RemoveSequencerPatchOverlay(
	const TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>& SectionKey)
{
	FComposableCameraSequencerPatchOverlay* Found = SequencerPatchOverlays.Find(SectionKey);
	if (!Found)
	{
		return;
	}

	TSharedPtr<FComposableCameraEvaluator> Released = MoveTemp(Found->Evaluator);
	SequencerPatchOverlays.Remove(SectionKey);
	if (Released && !IsGarbageCollecting())
	{
		Released->StopEvaluation();
		Released->TeardownNodes();
	}

	if (bCameraInstanceDriven)
	{
		bSequencerPatchOverlayDirty = true;
	}
}

void UComposableCameraLevelSequenceComponent::RemoveStaleSequencerPatchOverlays()
{
	TArray<TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>, TInlineAllocator<4>> StaleKeys;
	for (const auto& Pair : SequencerPatchOverlays)
	{
		if (!Pair.Key.IsValid())
		{
			StaleKeys.Add(Pair.Key);
		}
	}
	for (const auto& Key : StaleKeys)
	{
		RemoveSequencerPatchOverlay(Key);
	}
}

void UComposableCameraLevelSequenceComponent::ApplyOverlayParameterInputs(
	const UComposableCameraPatchTypeAsset& Asset,
	FComposableCameraSequencerPatchOverlay& Overlay)
{
	if (!Overlay.Evaluator.IsValid() || !Overlay.Evaluator->OwnedRuntimeDataBlock)
	{
		return;
	}

	FComposableCameraRuntimeDataBlock& DataBlock = *Overlay.Evaluator->OwnedRuntimeDataBlock;

	// Always apply ExposedParameters every tick (stateless parameter inputs), and only to the
	// parameter namespace so a same-named ExposedVariable slot is never clobbered.
	Asset.ApplyParameterInputs(DataBlock, Overlay.LatestParameters,
		/*bApplyExposedVariables=*/false, /*bApplyExposedParameters=*/true);

	if (Asset.ExposedVariables.IsEmpty())
	{
		Overlay.bHasAppliedInitialVariables = true;
		return;
	}

	// Filter ExposedVariables with the same semantics as FComposableCameraTypeAssetReference::BuildParameterBlock:
	// - bResetEveryFrame == true: always apply every frame (never pin in LastAppliedVariablesSnapshot).
	// - bResetEveryFrame == false: apply only on first init or when Sequencer value changed vs snapshot.
	ReusableOverlayEvaluationBlock.Reset();
	ReusableOverlayEvaluationBlock.Reserve(Asset.ExposedVariables.Num());
	bool bHasVariablesToApply = false;
	for (const FComposableCameraInternalVariable& Var : Asset.ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (Var.bResetEveryFrame)
		{
			if (Overlay.LatestVariables.HasValue(Var.VariableName))
			{
				CopyParameterBlockEntry(Overlay.LatestVariables, Var.VariableName, ReusableOverlayEvaluationBlock);
				bHasVariablesToApply = true;
			}
			continue;
		}

		const bool bChanged = !Overlay.bHasAppliedInitialVariables
			|| !AreOverlayParameterBlockEntriesEqual(Overlay.LastAppliedVariablesSnapshot, Overlay.LatestVariables, Var.VariableName);
		if (bChanged)
		{
			if (Overlay.LatestVariables.HasValue(Var.VariableName))
			{
				CopyParameterBlockEntry(Overlay.LatestVariables, Var.VariableName, ReusableOverlayEvaluationBlock);
				bHasVariablesToApply = true;
			}
			CopyParameterBlockEntry(Overlay.LatestVariables, Var.VariableName, Overlay.LastAppliedVariablesSnapshot);
		}
	}
	Overlay.bHasAppliedInitialVariables = true;

	if (bHasVariablesToApply)
	{
		Asset.ApplyParameterInputs(DataBlock, ReusableOverlayEvaluationBlock,
			/*bApplyExposedVariables=*/true, /*bApplyExposedParameters=*/false);
		ReusableOverlayEvaluationBlock.Reset();
	}
}

bool UComposableCameraLevelSequenceComponent::ApplySequencerPatchOverlays(
	FComposableCameraPose& InOutPose, float DeltaTime)
{
	// Stable iteration order: snapshot the WEAK keys (NOT raw pointers. A
	// stale weak key resolves to null but its TMap hash still matches the
	// original-section hash, so Remove(WeakKey) hits the right slot. Pushing
	// raw nullptr through Find/Remove would miss stale entries entirely
	// because TWeakObjectPtr(nullptr) has a different hash from a stale
	// TWeakObjectPtr that originally pointed at a now-GC'd section). Sort by
	// the section's resolved LayerIndex so editor-preview composition is
	// deterministic and matches PIE's PatchManager ordering.
	//
	// Per-frame snapshot+sort is the simple correct shape: TInlineAllocator
	// keeps the typical small-N case stack-resident, sort is O(N log N) on
	// a handful of overlays. A previous attempt at a dirty-sorted cache
	// regressed correctness. Designer-driven LayerIndex changes don't
	// flow through the per-frame Set path, so the cache stayed stale until
	// the next add/remove. Reverted to the always-rebuild form; the saved
	// cycles weren't worth the additional invariant.
	using FOverlayKey = TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>;
	TArray<FOverlayKey, TInlineAllocator<8>> SortedKeys;
	SortedKeys.Reserve(SequencerPatchOverlays.Num());
	for (const TPair<FOverlayKey, FComposableCameraSequencerPatchOverlay>& Pair : SequencerPatchOverlays)
	{
		SortedKeys.Add(Pair.Key);
	}
	SortedKeys.Sort([](const FOverlayKey& A, const FOverlayKey& B)
	{
		const UMovieSceneComposableCameraPatchSection* AObj = A.Get();
		const UMovieSceneComposableCameraPatchSection* BObj = B.Get();
		// Stale (null) keys sort last so the walk prunes them after applying
		// every live overlay; stable order between two stale keys is irrelevant.
		if (!AObj && !BObj) { return false; }
		if (!AObj) { return false; }
		if (!BObj) { return true; }
		auto LayerOf = [](const UMovieSceneComposableCameraPatchSection& S) -> int32
		{
			if (!S.PatchAsset) { return 0; }
			return S.Params.bOverrideLayerIndex ? S.Params.LayerIndex : S.PatchAsset->DefaultLayerIndex;
		};
		return LayerOf(*AObj) < LayerOf(*BObj);
	});

	bool bAnyOverlayApplied = false;

	// Stale-entry collection. Sections that have been GC'd or whose evaluator
	// is invalid. Cleaned up after the walk to avoid mid-iteration map mutation.
	TArray<FOverlayKey, TInlineAllocator<4>> ToPrune;

	for (const FOverlayKey& WeakKey : SortedKeys)
	{
		FComposableCameraSequencerPatchOverlay* Overlay = SequencerPatchOverlays.Find(WeakKey);
		if (!Overlay) { continue; }
		UMovieSceneComposableCameraPatchSection* Key = WeakKey.Get();
		if (!Key || !IsValid(Key) || !Key->PatchAsset || !Overlay->Evaluator.IsValid()
			|| Overlay->BuiltPatchAsset.Get() != Key->PatchAsset
			|| Overlay->BuiltRevision != Key->PatchAsset->GetEvaluationRevision())
		{
			ToPrune.Add(WeakKey);
			continue;
		}
		if (UComposableCameraPatchTypeAsset* Asset = Key->PatchAsset)
		{
			ApplyOverlayParameterInputs(*Asset, *Overlay);
		}
		if (Overlay->Alpha <= 0.f)
		{
			// Section is in-range but envelope says no contribution this frame
			// (e.g. exact section start before any ease has elapsed). Skip blend
			// to avoid a no-op BlendBy round-trip; latest inputs were still synced
			// above so the next non-zero-alpha frame sees up-to-date values.
			continue;
		}

		const float SafeScale = FMath::IsFinite(Key->Params.Scale) ? FMath::Max(0.f, Key->Params.Scale) : 1.f;
		if (SafeScale <= 0.f)
		{
			continue;
		}
		Overlay->Evaluator->ExternalAmplitudeScale = FMath::Max(1.f, SafeScale);
		Overlay->Evaluator->bHasExternalPlaySpaceOverride = Key->Params.bOverridePlaySpace;
		Overlay->Evaluator->ExternalPlaySpaceRotation = Key->Params.UserPlaySpaceRotation;

		// Tick patch evaluator with the running pose as upstream->blended
		// pose lerps toward evaluator's output by alpha. Same shape as
		// runtime PatchManager::Apply but stateless on the envelope side.
		// A render frame can contain several MovieScene subframe samples.
		const TSharedPtr<FComposableCameraEvaluator> Evaluating = Overlay->Evaluator;
		Evaluating->InvalidateTickCache();
		const FComposableCameraPose Evaluated = Evaluating->TickWithInputPose(DeltaTime, InOutPose);
		Overlay = SequencerPatchOverlays.Find(WeakKey);
		if (!Overlay || Overlay->Evaluator != Evaluating) continue;
		InOutPose.BlendBy(Evaluated, Overlay->Alpha * FMath::Clamp(SafeScale, 0.f, 1.f));
		bAnyOverlayApplied = true;
	}

	for (const FOverlayKey& WeakKey : ToPrune)
	{
		RemoveSequencerPatchOverlay(WeakKey);
	}

	if (bAnyOverlayApplied)
	{
		UE_LOG(LogComposableCameraSystem, Verbose,
			TEXT("LS '%s' applied %d patch overlay(s); pos=%s, FOV=%.2f."),
			GetOwner() ? *GetOwner()->GetName() : TEXT("<no owner>"),
			SortedKeys.Num(),
			*InOutPose.Position.ToCompactString(),
			InOutPose.GetEffectiveFieldOfView());
	}
	return bAnyOverlayApplied;
}

void UComposableCameraLevelSequenceComponent::BuildSequencerPatchSnapshot(
	TArray<FComposableCameraPatchSnapshot>& OutPatches) const
{
	if (SequencerPatchOverlays.Num() == 0)
	{
		return;
	}

	// Sort by section's effective LayerIndex. Same order as ApplySequencerPatchOverlays
	// so panel rows reflect actual composition order. Matches PatchManager's
	// (LayerIndex asc) sort convention so the merged BP+Sequencer list reads
	// consistently regardless of which path produced each entry.
	TArray<UMovieSceneComposableCameraPatchSection*> SortedKeys;
	SortedKeys.Reserve(SequencerPatchOverlays.Num());
	for (const TPair<TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>, FComposableCameraSequencerPatchOverlay>& Pair : SequencerPatchOverlays)
	{
		// Resolve weak key once; null = section GC'd, skip from the panel.
		// Stale entries get cleaned up by the prune pass inside
		// ApplySequencerPatchOverlays. The debug panel just doesn't show them.
		if (UMovieSceneComposableCameraPatchSection* Key = Pair.Key.Get(); IsValid(Key))
		{
			SortedKeys.Add(Key);
		}
	}
	SortedKeys.Sort([](const UMovieSceneComposableCameraPatchSection& A,
	                   const UMovieSceneComposableCameraPatchSection& B)
	{
		auto LayerOf = [](const UMovieSceneComposableCameraPatchSection& S) -> int32
		{
			if (!S.PatchAsset) return 0;
			return S.Params.bOverrideLayerIndex ? S.Params.LayerIndex : S.PatchAsset->DefaultLayerIndex;
		};
		return LayerOf(A) < LayerOf(B);
	});

	const FString HostName = GetOwner() ? GetOwner()->GetName() : TEXT("<no owner>");

	for (UMovieSceneComposableCameraPatchSection* Section : SortedKeys)
	{
		const FComposableCameraSequencerPatchOverlay* Overlay = SequencerPatchOverlays.Find(Section);
		if (!Overlay)
		{
			continue;
		}

		FComposableCameraPatchSnapshot& Snap = OutPatches.AddDefaulted_GetRef();
		Snap.AssetName = Section->PatchAsset ? Section->PatchAsset->GetName() : TEXT("(missing)");
		Snap.LayerIndex = Section->PatchAsset
			? (Section->Params.bOverrideLayerIndex ? Section->Params.LayerIndex : Section->PatchAsset->DefaultLayerIndex)
			: 0;
		// Sequencer envelope is stateless. Alpha alone carries phase info.
		// Encode phase as Active (1) so the panel doesn't try to render
		// "Entering" / "Exiting" timer rows that would always read zero.
		Snap.Phase = 1;
		Snap.Alpha = Overlay->Alpha;
		Snap.ElapsedInPhase = 0.f;
		Snap.ElapsedTimeActive = 0.f;
		// Convert section duration to seconds for the Duration field display.
		const TRange<FFrameNumber> Range = Section->GetTrueRange();
		float SectionSeconds = 0.f;
		if (Range.HasLowerBound() && Range.HasUpperBound())
		{
			if (const UMovieScene* OwnerScene = Section->GetTypedOuter<UMovieScene>())
			{
				const FFrameRate TickRate = OwnerScene->GetTickResolution();
				const int32 SizeTicks = (Range.GetUpperBoundValue() - Range.GetLowerBoundValue()).Value;
				SectionSeconds = TickRate.AsSeconds(FFrameTime(SizeTicks));
			}
		}
		Snap.Duration = SectionSeconds;
		// Per-Params overrides win, else asset defaults. Same precedence the
		// runtime overlay path uses; the values the user actually sees in the
		// envelope ramp this frame.
		Snap.EnterDuration = Section->Params.bOverrideEnterDuration
			? Section->Params.EnterDuration
			: (Section->PatchAsset ? Section->PatchAsset->DefaultEnterDuration : 0.f);
		Snap.ExitDuration = Section->Params.bOverrideExitDuration
			? Section->Params.ExitDuration
			: (Section->PatchAsset ? Section->PatchAsset->DefaultExitDuration : 0.f);
		Snap.ExpirationType = 0;
		Snap.bExpireOnCameraChange = false;
		Snap.Source = EComposableCameraPatchSource::Sequencer;
		Snap.HostActorName = HostName;
	}
}
