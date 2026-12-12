// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraCameraNodeBase.h"
#include "ComposableCameraMixingCameraNode.generated.h"

class FReferenceCollector;
class UComposableCameraTypeAsset;
struct FComposableCameraEvaluator;

DECLARE_DYNAMIC_DELEGATE_RetVal(TArray<float>, FOnReceiveMixingCameraWeights);

/** Weight normalization method. */
UENUM()
enum class EComposableCameraMixingCameraWeightNormalizationMethod : uint8
{
	// Update rule: w_i <- |w_i| / (|w_1| + ... + |w_n|)
	L1,
	
	// Update rule: w_i <- w_i^2 / (w_1^2 + ... + w_n^2)
	L2,

	// Update rule: w_i <- exp(w_i) / (exp(w_1) + ... + exp(w_n))
	SoftMax
};

/** Mixing camera node mode. */
UENUM()
enum class EComposableCameraMixingCameraMode : uint8
{
	PositionOnly,
	RotationOnly,
	Both
};

/** Different methods to average rotations. Ref: https://sulley.cc/2024/01/11/20/06/. */
UENUM()
enum class EComposableCameraMixingCameraRotationMethod : uint8
{
	// Matrix interpolation.
	MatrixInterp,

	// Circular interpolation.
	CircularInterp,

	// Flip quaternion interpolation.
	QuaternionInterpolation,

	// Flip angle interpolation.
	AngleInterpolation
};

/**
 * Parameters when activating a new persistent camera.
 */
USTRUCT(BlueprintType)
struct FComposableCameraPersistentActivateParams
{
	GENERATED_BODY()

public:
	// Whether to preserve current camera pose when activating a new camera.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Input Parameters")
	bool bPreserveCameraPose { true };
	
	// Initial transform to seed the child evaluator if bPreserveCameraPose is false.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Input Parameters")
	FTransform InitialTransform;
};

USTRUCT()
struct FComposableCameraMixingCameraNodeCameraDefinition
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Input Parameters")
	TObjectPtr<UComposableCameraTypeAsset> CameraTypeAsset;

	UPROPERTY(EditAnywhere, Category = "Input Parameters")
	TSubclassOf<AComposableCameraCameraBase> CameraClass;

	UPROPERTY(EditAnywhere, Category = "Input Parameters")
	FComposableCameraPersistentActivateParams ActivationParams;
};

/**
 * Node for mixing multiple cameras. \n
 * This node will instantiate new camera instances specified by parameter Cameras. \n
 * During runtime, you should pass in a UpdateWeight function that provides weights for these cameras. Make sure all weights are greater than zero. \n
 * If one camera instance is not valid, its weight will be set to zero, then a squared normalization will be applied to normalize all weights.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (ToolTip = "Blends multiple camera poses using configurable weights and mixing methods."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraMixingCameraNode :
	public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
	friend class FCCSReviewMixingScratchTest;

public:
	UComposableCameraMixingCameraNode() { PaletteCategory = TEXT("Composition"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

public:
	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);

	virtual void OnInitialize_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void OnEvaluationStopped() override;
	virtual void OnTeardown() override;
	virtual void BeginDestroy() override;
#if WITH_EDITOR
	virtual void OnLiveEditRefresh(FName PropertyName) override;
	virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct) override;
	virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct) override;
#endif
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	// Calls PCM::CreateNewCamera during OnInitialize to spawn child cameras for
	// mixing; cannot run in the Level Sequence component path. LS Details panel
	// will warn; the node's OnInitialize early-returns when PCM is null.
	virtual EComposableCameraNodeLevelSequenceCompatibility GetLevelSequenceCompatibility_Implementation() const override
	{
		return EComposableCameraNodeLevelSequenceCompatibility::RequiresPCM;
	}

	// Same PCM dependency as the LS case, plus semantically this node produces
	// a mixed pose from child cameras. It ignores the upstream InPose, which
	// is the opposite of a Patch's read-modify-write contract.
	virtual EComposableCameraNodePatchCompatibility GetPatchCompatibility_Implementation() const override
	{
		return EComposableCameraNodePatchCompatibility::Incompatible;
	}

public:
	// Whether to only mix position, rotation or both.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	EComposableCameraMixingCameraMode MixMode { EComposableCameraMixingCameraMode::Both };

	// Weight normalization method.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters)
	EComposableCameraMixingCameraWeightNormalizationMethod WeightNormalizationMethod { EComposableCameraMixingCameraWeightNormalizationMethod::L2 };
	
	// Method to mix rotation.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (EditCondition = "MixMode == EComposableCameraMixingCameraMode::RotationOnly || MixMode == EComposableCameraMixingCameraMode::Both", EditConditionHides))
	EComposableCameraMixingCameraRotationMethod MixRotationMethod { EComposableCameraMixingCameraRotationMethod::MatrixInterp };

	// Epsilon for Circular Rotation Interpolation.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = InputParameters, meta = (ClampMin = "-1.0", ClampMax = "1.0", EditCondition = "MixRotationMethod == EComposableCameraMixingCameraRotationMethod::CircularInterp", EditConditionHides))
	float CircularInterpEpsilon { 0.25f };
	
	// Camera classes to instantiate.
	UPROPERTY(EditAnywhere, Category = InputParameters)
	TArray<FComposableCameraMixingCameraNodeCameraDefinition> Cameras;

	// Update weight function.
	UPROPERTY()
	FOnReceiveMixingCameraWeights OnReceiveMixingCameraWeights;

public:
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Node")
	void SetUpdateWeights(FOnReceiveMixingCameraWeights OnUpdateMixingCameraWeights);
	
private:
	/** Pure non-Actor child evaluators (zero SpawnActor). Tracked via AddReferencedObjects. */
	TArray<TSharedPtr<FComposableCameraEvaluator>> ChildEvaluators;

	/** Reused evaluation storage. Pose references remain visible to GC between ticks. */
	UPROPERTY(Transient)
	TArray<FComposableCameraPose> PosesScratch;
	TArray<FRotator> RotationsScratch;
	bool bEvaluatingMix = false;
	bool bHasWarnedWeightCountMismatch = false;

private:
	void PrepareEvaluationBuffers();
	bool NormalizeWeights(TArray<float>& Array);
	void TickCameras(TArray<FComposableCameraPose>& Poses, float DeltaTime);

	FVector GetMixedPosition(const TArray<FComposableCameraPose>& Poses, const TArray<float>& Weights);
	FRotator GetMixedRotation(const TArray<FComposableCameraPose>& Poses, const TArray<float>& Weights);
	double GetMixedFieldOfView(const TArray<FComposableCameraPose>& Poses, const TArray<float>& Weights);

	FVector4 InitialEigenVector { 0, 0, 0, 1 };
};
