// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Object.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Debug/ComposableCameraDebugPanelData.h"
#include "ComposableCameraDirector.generated.h"

class AComposableCameraPlayerCameraManager;
class UComposableCameraInstance;
class UComposableCameraEvaluationTree;
class UComposableCameraTransitionBase;
class UComposableCameraTypeAsset;
class UComposableCameraPatchManager;
class FComposableCameraTransitionEvaluator;
struct FComposableCameraParameterBlock;

UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraDirector : public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraDirector(const FObjectInitializer& ObjectInitializer);

	/**
	 * Create and activate a camera. Returns this request's new camera only while
	 * it remains this tree's target; failure or a superseding callback returns nullptr.
	 */
	UComposableCameraInstance* ActivateNewCamera(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent);

	UComposableCameraInstance* ActivateNewCameraWithTransitionEvaluator(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent);

	UComposableCameraInstance* ActivateNewCameraWithReferenceSource(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent,
		UComposableCameraDirector* SourceDirector);

	UComposableCameraInstance* ActivateNewCameraWithReferenceSourceAndEvaluator(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		TSubclassOf<AComposableCameraCameraBase> CameraClass,
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		const FComposableCameraActivateParams& ActivationParams,
		FOnCameraFinishConstructed OnPreBeginplayEvent,
		UComposableCameraDirector* SourceDirector);

	UComposableCameraInstance* ActivateNewCameraFromTypeAsset(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& Parameters,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams);

	UComposableCameraInstance* ActivateNewCameraFromTypeAssetWithReferenceSource(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& Parameters,
		UComposableCameraTransitionBase* TransitionInstance,
		const FComposableCameraActivateParams& ActivationParams,
		UComposableCameraDirector* SourceDirector);

	UComposableCameraInstance* ResumeCurrentCameraWithReferenceSource(
		UComposableCameraTransitionBase* TransitionInstance,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);

	UComposableCameraInstance* ResumeCurrentCameraWithReferenceSourceEvaluator(
		TSharedPtr<FComposableCameraTransitionEvaluator> TransitionEvaluator,
		UComposableCameraDirector* SourceDirector,
		bool bFreezeSourceCamera = false);

	/** Recreate the current camera; returns the new instance only if it remains the tree's target. */
	UComposableCameraInstance* ReactivateCurrentCamera(
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraTransitionBase* Transition,
		const FOnCameraFinishConstructed& LegacyOnPreBeginplayEvent = FOnCameraFinishConstructed());

	[[nodiscard]] FComposableCameraPose Evaluate(float DeltaTime);
	void EvaluateInto(float DeltaTime, FComposableCameraPose& OutPose);

	/** Get the currently running (target) camera in this Director's evaluation tree. */
	UComposableCameraInstance* GetRunningCamera() const { return RunningCamera; }

	/** Read-only access to the director's evaluation tree.
	 *  Intended for debug tooling (viewport debug transition walker,
	 *  snapshot builders, tests). Returns the raw pointer. Do not cache
	 *  it across activations, since the tree is torn down with the director. */
	UComposableCameraEvaluationTree* GetEvaluationTree() const { return EvaluationTree; }

	/** Access to this director's PatchManager. Owns active camera patches and
	 *  applies them after the evaluation tree. */
	UComposableCameraPatchManager* GetPatchManager() const { return PatchManager; }

	/** Get the last evaluated (blended) pose from this Director. */
	const FComposableCameraPose& GetLastEvaluatedPose() const { return LastEvaluatedPose; }

	/** Get the previous frame's evaluated (blended) pose from this Director. */
	const FComposableCameraPose& GetPreviousEvaluatedPose() const { return PreviousEvaluatedPose; }

	/** Number of evaluated frames stored in pose history (0, 1, or 2). */
	uint8 GetValidPoseHistoryCount() const { return ValidPoseHistoryCount; }

	/** Resolve current & previous source poses safely even on Frame 0/1 before 2 ticks have run. */
	void ResolveTransitionSourcePoses(FComposableCameraPose& OutCurrentPose, FComposableCameraPose& OutPreviousPose) const;

	/** Destroy all cameras in this Director's evaluation tree. Called when a context is popped. */
	void DestroyAllCameras(bool bDestroyPatches = true);

	/** Tear down active patches on this Director after any retired pop snapshot finishes. */
	void DestroyAllPatches();

	/** Populate the context snapshot's director-owned fields: RunningCameraDisplay,
	 *  LastPose, and the flattened TreeNodes (via the evaluation tree). The
	 *  ContextName / active / base / pending-destroy flags are populated by the
	 *  caller (UComposableCameraContextStack::BuildDebugSnapshot) since only
	 *  the stack knows its own structure. */
	void BuildDebugSnapshot(FComposableCameraContextSnapshot& OutSnapshot) const;

	/** Walk UObject references inside the non-UPROPERTY cached poses
	 *  `LastEvaluatedPose` / `PreviousEvaluatedPose`. Both poses' embedded
	 *  `FPostProcessSettings` carries TObjectPtr references to materials /
	 *  textures / WeightedBlendables that would otherwise be GC-blind here
	 *  (the poses are not reflected fields on this UObject). */
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

private:
	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraEvaluationTree> EvaluationTree { nullptr };

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraInstance> RunningCamera { nullptr };

	UPROPERTY(Transient)
	TObjectPtr<UComposableCameraPatchManager> PatchManager;

	FComposableCameraPose LastEvaluatedPose;
	FComposableCameraPose PreviousEvaluatedPose;
	uint8 ValidPoseHistoryCount { 0 };
};
