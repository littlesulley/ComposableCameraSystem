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
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "MovieScene/MovieSceneComposableCameraShotSection.h"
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

void UComposableCameraLevelSequenceComponent::OnRegister()
{
	Super::OnRegister();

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
			Framing->SetExternalAspectRatioOverride(UE::ComposableCameras::GetEffectiveAspectRatioForCineCamera(OutputCineCameraComponent));
			Framing->SetActiveShotsFromSequencer(Values.Shot, nullptr, nullptr, 0.f, bReset);
		}
	}
	// A render frame can contain several MovieScene subframe samples.
	InternalEvaluator->InvalidateTickCache();
	FComposableCameraPose Pose = InternalEvaluator->TickEvaluator(DeltaTime);
	if (!SequencerPatchOverlays.IsEmpty()) ApplySequencerPatchOverlays(Pose, DeltaTime);
	bHasCameraInstanceResult = ProjectPoseToCineCamera(Pose) == EComposableCameraTraceProjectionStatus::ProjectedToCineCamera;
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
		TypeAssetReference.BuildParameterBlock(ReusableEvaluationBlock);
		TypeAssetReference.TypeAsset->ApplyParameterInputs(*InternalEvaluator->OwnedRuntimeDataBlock, ReusableEvaluationBlock);
	}

	if (SequencerShotOverrides.Num() > 0)
	{
		ApplyActiveSequencerShotOverride();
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
	if (SequencerPatchOverlays.Num() > 0)
	{
		ApplySequencerPatchOverlays(Pose, DeltaTime);
	}

	const EComposableCameraTraceProjectionStatus ProjectionStatus = ProjectPoseToCineCamera(Pose);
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
	CachedFramingNode.Reset();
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

	SequencerShotOverrides.Reset();
	LastActivePrimarySection = nullptr;
	LastActiveSecondarySection = nullptr;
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

	// `SequencerShotOverrides` is also non-UPROPERTY (same TWeakObjectPtr-key
	// reflection constraint). Walk each entry's reflected USTRUCT graph so
	// the inner `EnterTransition` TObjectPtr and any UObject references
	// inside the `Shot` (FShotTarget actor refs) stay GC-pinned for the
	// lifetime of the entry.
	for (TPair<TWeakObjectPtr<UMovieSceneComposableCameraShotSection>, FComposableCameraSequencerShotEntry>& Pair : This->SequencerShotOverrides)
	{
		Collector.AddPropertyReferencesWithStructARO(
			FComposableCameraSequencerShotEntry::StaticStruct(),
			&Pair.Value);
	}

	Super::AddReferencedObjects(InThis, Collector);
}

EComposableCameraTraceProjectionStatus UComposableCameraLevelSequenceComponent::ProjectPoseToCineCamera(const FComposableCameraPose& Pose)
{
	if (!OutputCineCameraComponent)
	{
		return EComposableCameraTraceProjectionStatus::SkippedMissingOutputComponent;
	}

	// Framing solver failed this tick. Hold the CineCamera's current
	// transform instead of writing the upstream-default pose (which is
	// `(0, 0, 0)` for a freshly-spawned InternalCamera and would render
	// the camera at world origin). Hits the early-evaluation edge case:
	// evaluation may run before the Shot TrackInstance pushes its first
	// override, so the framing node
	// solves against its default empty Shot and fails. Without this
	// guard, the failure would burn an origin pose onto the CineCam
	// before the second `EvaluateOnce` (triggered by `SetSequencerShotOverride`'s
	// first-entry re-eval) can write the correct one, and the PCM POV
	// captured between the two writes (CameraCut TrackInstance fires in
	// evaluation phase too. Order vs. ours is undefined) would render
	// the actor at world origin for a frame.
	//
	// Cameras without a `CompositionFramingNode` never set this flag
	// (default `false`), so the projection runs unconditionally for them
	//. Preserves the original behavior for non-Shot-driven LS Actors.
	if (InternalEvaluator.IsValid() && InternalEvaluator->bLastTickFramingFailed)
	{
		return EComposableCameraTraceProjectionStatus::SkippedFramingFailed;
	}

	// Position + Rotation always. The unconditional baseline that the
	// camera-track / cut path relies on regardless of whether a Shot
	// Section is driving the LS Component this frame.
	OutputCineCameraComponent->SetWorldLocationAndRotation(Pose.Position, Pose.Rotation);

	// Managed instance outputs own their optics. The following legacy gate applies
	// to manually placed LS actors; instance outputs are also enabled below.
	// Lens fields (FOV / Aperture / FocusDistance) project onto the
	// CineCamera ONLY when a Sequencer Shot Section is
	// actively overriding the framing this frame. I.e.
	// `SequencerShotOverrides.Num() > 0`. The pose then carries the
	// solver's resolved Lens.* values from the active Shot's
	// `FShotPlacement` / `FShotLens` / `FShotFocus` authoring (per
	// `ApplySolverResultToPose` in `CompositionFramingNode.cpp`), and
	// the user's Shot Editor edits flow through to the rendered camera.
	//
	// Outside Section ranges the LS Component still ticks (per
	// `SetEvaluationEnabled` semantics), and `CompositionFramingNode`
	// still produces a pose with `PhysicalCameraBlendWeight = 1` from
	// the node's default-authored Shot. But those Lens values are
	// meaningless context (no Section asked for them) and writing them
	// here would clobber the designer-authored CineCamera optics
	// (recently made editable via the `OutputCineCameraComponent`
	// UPROPERTY). The Section-active check keeps free-standing LSActors
	// from stealing CineCam optic authoring, while Shot Sections still get
	// expected "Shot.Lens flows to CineCam" behaviour.
	//
	// Patch overlay path (`ApplySequencerPatchOverlays` above) writes a
	// FOV separately for DollyZoom etc.; that path still works because
	// it runs BEFORE `ProjectPoseToCineCamera` and modifies `Pose` in
	// place. The FOV we read here is already the patched one.
	const bool bSectionDriven = (SequencerShotOverrides.Num() > 0);
	if (bCameraInstanceDriven || (bSectionDriven && Pose.PhysicalCameraBlendWeight > 0.f))
	{
		// FOV: dual-mode resolution per invariant #15. `FocalLength < 0`
		// is the sentinel `CompositionFramingNode::ApplySolverResultToPose`
		// writes after a successful solve, signalling "use FieldOfView,
		// not FocalLength". `SetFieldOfView` updates `CurrentFocalLength`
		// to match the FOV given the current Filmback (non-destructive
		// to authored Filmback / sensor settings).
		if (Pose.FieldOfView > 0.f && Pose.FocalLength < 0.f)
		{
			OutputCineCameraComponent->SetFieldOfView(Pose.FieldOfView);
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
			// Update only the manual focus distance. Leave `FocusMethod`
			// alone so a CineCam authored in `Tracking` mode keeps its
			// tracking-target authoring. When CineCam is in `Manual`
			// mode the value flows through directly; in `Tracking` mode
			// the CineCam ignores `ManualFocusDistance` and our write is
			// inert (Tracking math wins, designer's choice). In `Disable`
			// mode our write also silently no-ops at render time, which
			// is the intended outcome: designer turned focus off, Shot's
			// computed FocusDistance is irrelevant.
			OutputCineCameraComponent->FocusSettings.ManualFocusDistance = Pose.FocusDistance;
		}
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

	// Lazy-spawn the evaluator on first use. PCM-independent construction
	// (Initialize(nullptr)). Same path PatchManager uses for runtime patch
	// evaluators, same path the LS Component uses for its own InternalCamera.
	// Reuse across frames; destroyed on RemoveSequencerPatchOverlay.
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
		Overlay.Evaluator = NewEvaluator;
	}

	Overlay.LatestParameters = Parameters;
	Overlay.Alpha = FMath::Clamp(EnvelopeAlpha, 0.f, 1.f);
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
}

void UComposableCameraLevelSequenceComponent::ApplySequencerPatchOverlays(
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
		if (!Key || !IsValid(Key) || !Overlay->Evaluator.IsValid())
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

	// Patch-driven FOV writes need to land on the CineCamera too. The normal
	// ProjectPoseToCineCamera intentionally skips optics so designer / Sequencer
	// keys own them, but for overlay scenarios (DollyZoom etc.) we DO want the
	// patched FOV visible. Write FOV here (in addition to ProjectPoseToCineCamera's
	// later position+rotation write) so the CineCamera shows the patched optic.
	// `GetEffectiveFieldOfView` resolves dual-mode (FieldOfView vs FocalLength)
	// per invariant #15 in DesignDoc. Gives degrees regardless of which mode
	// the pose is in.
	if (bAnyOverlayApplied && OutputCineCameraComponent)
	{
		const float TargetFOV = InOutPose.GetEffectiveFieldOfView();
		OutputCineCameraComponent->SetFieldOfView(TargetFOV);
		UE_LOG(LogComposableCameraSystem, Verbose,
			TEXT("LS '%s' applied %d patch overlay(s); wrote pos=%s, FOV=%.2f to CineCamera."),
			GetOwner() ? *GetOwner()->GetName() : TEXT("<no owner>"),
			SortedKeys.Num(),
			*InOutPose.Position.ToCompactString(),
			TargetFOV);
	}
}

void UComposableCameraLevelSequenceComponent::SetSequencerShotOverride(
	UMovieSceneComposableCameraShotSection* Section,
	const FComposableCameraSequencerShotEntry& InEntry)
{
	if (!Section)
	{
		return;
	}

	// First-frame-of-section detection BEFORE FindOrAdd so we can tell a
	// genuinely-new override apart from a per-frame refresh of an existing one.
	const bool bIsNewEntry = (SequencerShotOverrides.Find(Section) == nullptr);

	// Whole-struct copy so the EnterTransition TObjectPtr inside the entry
	// is correctly tracked through TMap relocations (the prior field-by-field
	// assignment pattern was fine for a POD-y struct; once the struct holds
	// UPROPERTY-tracked TObjectPtrs, copy-assign is safer than partial writes).
	FComposableCameraSequencerShotEntry& Entry = SequencerShotOverrides.FindOrAdd(Section);
	Entry = InEntry;

	// First-frame-of-section fix.
	//
	// TrackInstance::OnAnimate can push a Shot override after this component
	// has already ticked for the frame. Re-run once at zero delta when a
	// section first appears so the CineCamera receives the authored Shot pose
	// before the cut renders. Steady-state frames use TickComponent only.
	if (bIsNewEntry && bEvaluationEnabled)
	{
		// `EvaluateOnce` would short-circuit through `TickCamera`'s
		// per-frame memoization if an earlier evaluation already ticked the
		// camera this frame (cached pose may have been solved against an empty
		// override map and is exactly the bad pose we're trying to
		// replace). LSComp's InternalCamera lives outside the snapshot
		// DAG, so bypassing the cache here is safe. See
		// `AComposableCameraCameraBase::InvalidateTickCache` doc.
		if (InternalEvaluator.IsValid())
		{
			InternalEvaluator->InvalidateTickCache();
		}
		bEvaluateNextTickWithZeroDelta = false;
		EvaluateOnce(0.f);
	}
}

void UComposableCameraLevelSequenceComponent::RemoveSequencerShotOverride(
	UMovieSceneComposableCameraShotSection* Section)
{
	if (!Section)
	{
		return;
	}

	const bool bRemovedPrimary = (LastActivePrimarySection.Get() == Section);
	const bool bRemovedSecondary = (LastActiveSecondarySection.Get() == Section);
	SequencerShotOverrides.Remove(Section);

	// TickComponent only calls ApplyActiveSequencerShotOverride while the
	// override map is non-empty, so the "empty map clears primary tracker"
	// branch inside ApplyActiveSequencerShotOverride is not guaranteed to
	// run. Clear here too: re-entering the same Section after a gap must
	// look like a fresh cut so framing-zone prior state is reseeded and the
	// first frame solves against the authored ScreenPosition.
	if (bRemovedPrimary || SequencerShotOverrides.Num() == 0)
	{
		LastActivePrimarySection = nullptr;
	}
	if (bRemovedSecondary || SequencerShotOverrides.Num() == 0)
	{
		LastActiveSecondarySection = nullptr;
	}
}

#if WITH_EDITOR
bool UComposableCameraLevelSequenceComponent::RefreshShotEditorPreview(
	UMovieSceneComposableCameraShotSection* Section, const FComposableCameraShot& EffectiveShot)
{
	FComposableCameraSequencerShotEntry* Entry = SequencerShotOverrides.Find(Section);
	if (!Entry || !bEvaluationEnabled || !InternalEvaluator.IsValid())
	{
		return false;
	}
	Entry->Shot = EffectiveShot;
	InternalEvaluator->InvalidateTickCache();
	EvaluateOnce(0.f);
	return true;
}
#endif

void UComposableCameraLevelSequenceComponent::ApplyActiveSequencerShotOverride()
{
	if (!InternalEvaluator.IsValid())
	{
		return;
	}

	// Collect valid entries sorted ascending by RowIndex.
	// Lowest RowIndex (Sequencer's "top row") = primary / outgoing.
	// Next-lowest RowIndex = secondary / incoming for the active overlap.
	// Third+ entries are silently dropped; only primary + one secondary
	// overlap participate in the blend.
	//
	// Stale entries (section GC'd) are pruned in the same pass to keep
	// the map tight.
	TArray<TWeakObjectPtr<UMovieSceneComposableCameraShotSection>> ToPrune;
	struct FSortedEntry
	{
		UMovieSceneComposableCameraShotSection*       Section;
		const FComposableCameraSequencerShotEntry*    Entry;
	};
	TArray<FSortedEntry, TInlineAllocator<4>> SortedEntries;
	for (const TPair<TWeakObjectPtr<UMovieSceneComposableCameraShotSection>, FComposableCameraSequencerShotEntry>& Pair : SequencerShotOverrides)
	{
		if (!Pair.Key.IsValid())
		{
			ToPrune.Add(Pair.Key);
			continue;
		}
		SortedEntries.Add({ Pair.Key.Get(), &Pair.Value });
	}
	for (const TWeakObjectPtr<UMovieSceneComposableCameraShotSection>& Stale : ToPrune)
	{
		SequencerShotOverrides.Remove(Stale);
	}

	if (SortedEntries.Num() == 0)
	{
		// No active overrides. Clear the primary-section tracker so the
		// next override that arrives is treated as a fresh cut. Without
		// this, the gap-between-sections case would compare the new
		// section against the last one before the gap and (if they match)
		// fail to reseed even though the camera held its last pose
		// across the gap.
		LastActivePrimarySection = nullptr;
		LastActiveSecondarySection = nullptr;
		return;
	}

	SortedEntries.Sort([](const FSortedEntry& A, const FSortedEntry& B)
	{
		return A.Entry->RowIndex < B.Entry->RowIndex;
	});

	const FComposableCameraSequencerShotEntry* Primary = SortedEntries[0].Entry;
	const FComposableCameraSequencerShotEntry* Secondary =
		SortedEntries.Num() >= 2 ? SortedEntries[1].Entry : nullptr;
	UMovieSceneComposableCameraShotSection* PrimarySection = SortedEntries[0].Section;
	UMovieSceneComposableCameraShotSection* SecondarySection =
		SortedEntries.Num() >= 2 ? SortedEntries[1].Section : nullptr;

	// Find the first UComposableCameraCompositionFramingNode on the
	// InternalCamera's CameraNodes array. The DefaultShotTypeAsset bootstrap
	// guarantees exactly one CompositionFramingNode for the
	// AComposableCameraLevelSequenceShotActor flow; this "first found" rule
	// only matters when a power user pairs the generic LSActor with a custom
	// TypeAsset that contains multiple framing nodes (push to first; their
	// problem to architect around).
	UComposableCameraCompositionFramingNode* Framing = CachedFramingNode.Get();
	if (!Framing)
	{
		for (UComposableCameraCameraNodeBase* Node : InternalEvaluator->CameraNodes)
		{
			if (UComposableCameraCompositionFramingNode* Cast0 = Cast<UComposableCameraCompositionFramingNode>(Node))
			{
				Framing = Cast0;
				CachedFramingNode = Cast0;
				break;
			}
		}
	}

	if (!Framing)
	{
		UE_LOG(LogComposableCameraSystem, Verbose,
			TEXT("LS '%s': active Shot override but InternalCamera has no UComposableCameraCompositionFramingNode. Silent skip."),
			GetOwner() ? *GetOwner()->GetName() : TEXT("<no owner>"));
		return;
	}

	// Push the effective render aspect to the framing node BEFORE pushing
	// shot data, so the next OnTickNode's solver sees the up-to-date value.
	// `GetEffectiveAspectRatioForCineCamera` resolves through:
	//   - CineCam->bConstrainAspectRatio == true->CineCam->AspectRatio
	//     (filmback letterbox; renderer always crops to this regardless of
	//     viewport shape, solver must match for anchor screen positions to
	//     land where designers expect).
	//   - CineCam->bConstrainAspectRatio == false ->live viewport aspect,
	//     resolved through `TryGetEffectiveViewportSize` (game viewport in
	//     PIE, editor active viewport during scrub via the new
	//     `FGetActiveEditorViewport` hook). Tracks the level viewport in
	//     real time so resizing the viewport repositions anchors correctly.
	const float EffectiveAspect =
		UE::ComposableCameras::GetEffectiveAspectRatioForCineCamera(OutputCineCameraComponent);
	Framing->SetExternalAspectRatioOverride(EffectiveAspect);

	// Detect primary/secondary Section identity changes. If current primary
	// was last frame's secondary, this is the authored overlap handoff
	// (A+B->B) and the framing node should promote secondary prior state.
	// A changed secondary reseeds its own prior cache (A+B->A+C).
	// Otherwise a changed primary is a true hard cut and should reseed.
	const bool bPrimaryChanged = (LastActivePrimarySection.Get() != PrimarySection);
	UMovieSceneComposableCameraShotSection* LastSecondarySection = LastActiveSecondarySection.Get();
	const bool bPrimaryWasPreviousSecondary =
		bPrimaryChanged && LastSecondarySection == PrimarySection;
	const bool bSecondaryChanged = (LastSecondarySection != SecondarySection);
	LastActivePrimarySection = PrimarySection;
	LastActiveSecondarySection = SecondarySection;

	// Push (Primary, Secondary?, Transition?, Alpha) tuple to the framing
	// node. The node's `SetActiveShotsFromSequencer` decides whether to run
	// the two-solver blend (F.4) based on whether secondary + transition
	// are both non-null. When `Secondary->EnterTransition` is null, the
	// node treats it as a hard cut. Primary is the sole solver input
	// throughout the overlap.
	if (Secondary)
	{
		Framing->SetActiveShotsFromSequencer(
			Primary->Shot,
			&Secondary->Shot,
			Secondary->EnterTransition,
			Secondary->BlendAlpha,
			bPrimaryChanged,
			bPrimaryWasPreviousSecondary,
			bSecondaryChanged);
	}
	else
	{
		Framing->SetActiveShotsFromSequencer(
			Primary->Shot,
			/*InSecondaryShot=*/nullptr,
			/*InTransition=*/nullptr,
			/*InAlpha=*/0.0f,
			bPrimaryChanged,
			bPrimaryWasPreviousSecondary,
			bSecondaryChanged);
	}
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
