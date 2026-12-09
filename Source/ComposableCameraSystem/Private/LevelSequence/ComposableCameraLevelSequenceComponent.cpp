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

namespace
{
	TSet<TWeakObjectPtr<UComposableCameraLevelSequenceComponent>> GRegisteredLSComponents;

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

const TSet<TWeakObjectPtr<UComposableCameraLevelSequenceComponent>>& UComposableCameraLevelSequenceComponent::GetRegisteredComponents()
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
	if (!InternalEvaluator.IsValid() || TypeAssetReference.TypeAsset != Values.Camera.TypeAsset
		|| CameraInstanceTypeRevision != Values.Camera.TypeAsset->GetEvaluationRevision())
	{
		// TypeAsset swap or graph EvaluationRevision bump: rebuild node instances cleanly
		// while preserving active Sequencer Patch overlays.
		ReleaseInternalEvaluatorOnly();
		TypeAssetReference = Values.Camera;
		CameraInstanceTypeRevision = Values.Camera.TypeAsset->GetEvaluationRevision();
		EnsureInternalCamera();
		bReset = true;
	}
	else if (bReset && !Values.bComposition)
	{
		// Discontinuous seek / bound-component edit on the same compiled TypeAsset:
		// cold-reset node properties, interpolators, and SeedStorage in-place with
		// ZERO World->SpawnActor and ZERO DuplicateObject allocations.
		TypeAssetReference = Values.Camera;
		InternalEvaluator->ResetState(CameraInstanceInitialTransform);
	}
	if (!InternalEvaluator.IsValid()) return;
	if (InternalEvaluator->OwnedRuntimeDataBlock) Values.ApplyInputs(*InternalEvaluator->OwnedRuntimeDataBlock);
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
	InternalEvaluator->InvalidateTickCache();
	FComposableCameraPose Pose = InternalEvaluator->TickEvaluator(DeltaTime);
	const bool bOverlayApplied = !SequencerPatchOverlays.IsEmpty() && ApplySequencerPatchOverlays(Pose, DeltaTime);
	const EComposableCameraTraceProjectionStatus ProjectionStatus = ProjectPoseToCineCamera(Pose, bOverlayApplied);
	bHasCameraInstanceResult = (ProjectionStatus == EComposableCameraTraceProjectionStatus::ProjectedToCineCamera);
#if UE_COMPOSABLE_CAMERA_TRACE
	TraceLevelSequenceEvaluationFrame(Pose, ProjectionStatus, RewindTraceFrameCycle);
#endif
}

void UComposableCameraLevelSequenceComponent::ReleaseCameraInstance()
{
	if (bCameraInstanceDriven) DestroyInternalCamera();
	bHasCameraInstanceResult = false;
}

void UComposableCameraLevelSequenceComponent::EvaluateOnce(float DeltaTime)
{
	if (!TypeAssetReference.TypeAsset)
	{
		return;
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
		if (TypeAssetReference.TypeAsset)
		{
			ReusableEvaluationBlock.Reserve(TypeAssetReference.TypeAsset->ExposedParameters.Num()
				+ TypeAssetReference.TypeAsset->ExposedVariables.Num());
		}
		TypeAssetReference.BuildParameterBlock(ReusableEvaluationBlock, &LastAppliedVariablesSnapshot);
		TypeAssetReference.TypeAsset->ApplyParameterInputs(*InternalEvaluator->OwnedRuntimeDataBlock, ReusableEvaluationBlock);
	}

	FComposableCameraPose Pose = InternalEvaluator->TickEvaluator(DeltaTime);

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

void UComposableCameraLevelSequenceComponent::EnsureInternalCamera()
{
	if (InternalEvaluator.IsValid())
	{
		return;
	}

	UWorld* World = GetWorld();
	UComposableCameraTypeAsset* TypeAsset = TypeAssetReference.TypeAsset;
	if (!World || !TypeAsset)
	{
		return;
	}

	const FTransform SpawnTransform = bCameraInstanceDriven && bHasCameraInstanceInitialTransform
		? CameraInstanceInitialTransform
		: (GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity);

	FComposableCameraParameterBlock Block;
	TypeAssetReference.BuildParameterBlock(Block);
	LastAppliedVariablesSnapshot.Reset();
	for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
	{
		if (!Var.VariableName.IsNone())
		{
			UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
				TypeAssetReference.Variables, Var.VariableName, Var.VariableType, Var.StructType, Var.EnumType, LastAppliedVariablesSnapshot);
		}
	}

	TSharedRef<FComposableCameraEvaluator> NewEvaluator = MakeShared<FComposableCameraEvaluator>();
	NewEvaluator->ForcePoses(SpawnTransform);
	NewEvaluator->BindContext(/*InManager=*/nullptr, /*InContextOwner=*/this);
	NewEvaluator->BuildFromTypeAsset(TypeAsset, Block);
	InternalEvaluator = NewEvaluator;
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
	LastAppliedVariablesSnapshot.Reset();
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
	ReleaseInternalEvaluatorOnly();

	for (TPair<TWeakObjectPtr<UMovieSceneComposableCameraPatchSection>, FComposableCameraSequencerPatchOverlay>& Pair : SequencerPatchOverlays)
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
	SequencerPatchOverlays.Reset();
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
	if (!Section || !Section->PatchAsset)
	{
		return;
	}

	FComposableCameraSequencerPatchOverlay& Overlay = SequencerPatchOverlays.FindOrAdd(Section);

	const uint32 CurrentAssetRevision = Section->PatchAsset->GetEvaluationRevision();
	if (Overlay.Evaluator.IsValid()
		&& (Overlay.BuiltPatchAsset.Get() != Section->PatchAsset || Overlay.BuiltRevision != CurrentAssetRevision))
	{
		if (TSharedPtr<FComposableCameraEvaluator> OldEvaluator = MoveTemp(Overlay.Evaluator))
		{
			if (!IsGarbageCollecting())
			{
				OldEvaluator->StopEvaluation();
				OldEvaluator->TeardownNodes();
			}
		}
		Overlay.BuiltPatchAsset.Reset();
		Overlay.BuiltRevision = 0;
	}

	// Lazy-spawn the evaluator on first use or after PatchAsset / graph revision change.
	if (!Overlay.Evaluator.IsValid())
	{
		UWorld* World = GetWorld();
		if (!World)
		{
			SequencerPatchOverlays.Remove(Section);
			return;
		}

		TSharedRef<FComposableCameraEvaluator> NewEvaluator = MakeShared<FComposableCameraEvaluator>();
		NewEvaluator->ForcePoses(GetOwner() ? GetOwner()->GetActorTransform() : FTransform::Identity);
		NewEvaluator->BindContext(/*InManager=*/nullptr, /*InContextOwner=*/this);
		NewEvaluator->BuildFromTypeAsset(Section->PatchAsset, Parameters);
		NewEvaluator->BeginPlayEvaluator();
		Overlay.Evaluator = NewEvaluator;
		Overlay.BuiltPatchAsset = Section->PatchAsset;
		Overlay.BuiltRevision = CurrentAssetRevision;
	}

	Overlay.LatestParameters = Parameters;
	Overlay.Alpha = FMath::Clamp(EnvelopeAlpha, 0.f, 1.f);

	// Re-layer onto the cached base pose immediately when a paused/same-frame curve edit
	// updates a managed CameraInstance overlay without advancing the InstanceTrack clock.
	if (bCameraInstanceDriven && bHasCameraInstanceResult && InternalEvaluator.IsValid())
	{
		FComposableCameraPose PatchedPose = InternalEvaluator->CameraPose;
		const bool bOverlayApplied = ApplySequencerPatchOverlays(PatchedPose, 0.f);
		ProjectPoseToCineCamera(PatchedPose, bOverlayApplied);
	}
}

void UComposableCameraLevelSequenceComponent::RemoveSequencerPatchOverlay(
	UMovieSceneComposableCameraPatchSection* Section)
{
	if (!Section)
	{
		return;
	}

	FComposableCameraSequencerPatchOverlay* Found = SequencerPatchOverlays.Find(Section);
	if (!Found)
	{
		return;
	}

	if (TSharedPtr<FComposableCameraEvaluator> Released = MoveTemp(Found->Evaluator))
	{
		if (!IsGarbageCollecting())
		{
			Released->StopEvaluation();
			Released->TeardownNodes();
		}
	}
	SequencerPatchOverlays.Remove(Section);

	if (bCameraInstanceDriven && bHasCameraInstanceResult && InternalEvaluator.IsValid())
	{
		FComposableCameraPose PatchedPose = InternalEvaluator->CameraPose;
		const bool bOverlayApplied = !SequencerPatchOverlays.IsEmpty() && ApplySequencerPatchOverlays(PatchedPose, 0.f);
		ProjectPoseToCineCamera(PatchedPose, bOverlayApplied);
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
		if (Overlay->Alpha <= 0.f)
		{
			// Section is in-range but envelope says no contribution this frame
			// (e.g. exact section start before any ease has elapsed). Skip blend
			// to avoid a no-op BlendBy round-trip; the LatestParameters were
			// still cached so apply on the evaluator's runtime data block so
			// the next non-zero-alpha frame sees up-to-date values.
			if (UComposableCameraPatchTypeAsset* Asset = Key->PatchAsset)
			{
				if (Overlay->Evaluator->OwnedRuntimeDataBlock)
				{
					Asset->ApplyParameterInputs(*Overlay->Evaluator->OwnedRuntimeDataBlock, Overlay->LatestParameters);
				}
			}
			continue;
		}

		// Apply latest parameters to the evaluator's runtime data block before
		// ticking. Same path PatchManager::ApplyParameterBlockToActivePatch
		// uses, just inlined since we own the evaluator directly here.
		if (UComposableCameraPatchTypeAsset* Asset = Key->PatchAsset)
		{
			if (Overlay->Evaluator->OwnedRuntimeDataBlock)
			{
				Asset->ApplyParameterInputs(*Overlay->Evaluator->OwnedRuntimeDataBlock, Overlay->LatestParameters);
			}
		}

		// Tick patch evaluator with the running pose as upstream->blended
		// pose lerps toward evaluator's output by alpha. Same shape as
		// runtime PatchManager::Apply but stateless on the envelope side.
		// A render frame can contain several MovieScene subframe samples.
		Overlay->Evaluator->InvalidateTickCache();
		const FComposableCameraPose Evaluated = Overlay->Evaluator->TickWithInputPose(DeltaTime, InOutPose);
		InOutPose.BlendBy(Evaluated, Overlay->Alpha);
		bAnyOverlayApplied = true;
	}

	for (const FOverlayKey& WeakKey : ToPrune)
	{
		if (FComposableCameraSequencerPatchOverlay* Found = SequencerPatchOverlays.Find(WeakKey))
		{
			if (TSharedPtr<FComposableCameraEvaluator> Released = MoveTemp(Found->Evaluator))
			{
				if (!IsGarbageCollecting())
				{
					Released->StopEvaluation();
					Released->TeardownNodes();
				}
			}
		}
		SequencerPatchOverlays.Remove(WeakKey);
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
