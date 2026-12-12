// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "GameplayTagContainer.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraTypes.h"
#include "Engine/EngineTypes.h"
#include "Engine/Scene.h"
#include "UObject/Object.h"
#include "ComposableCameraCameraBase.generated.h"

class UComposableCameraTransitionBase;
class UComposableCameraCameraNodeBase;
class UComposableCameraComputeNodeBase;
class UComposableCameraInstance;

/**
 * Camera pose state produced by node evaluation and consumed by the PCM.
 *
 * Field categories:
 *   - Transform (Position, Rotation). Always lerped.
 *   - FOV dual-mode (FieldOfView, FocalLength). A pose expresses FOV either in
 *     degrees (FieldOfView > 0) or via physical optics (FocalLength > 0), never
 *     both. Use GetEffectiveFieldOfView() to resolve to degrees. BlendBy()
 *     resolves both sides to degrees BEFORE lerping and emits a degrees-mode
 *     result (FocalLength = -1). See "FOV resolution invariant" in DesignDoc.
 *   - Physical camera (SensorWidth/Height, Aperture, FocusDistance, ISO, etc.).
 *     Always lerped; only applied to post-process when
 *     PhysicalCameraBlendWeight > 0 for DoF or ExposureBlendWeight > 0 for exposure.
 *   - Projection & aspect (ProjectionMode, ConstrainAspectRatio, ...).
 *     Booleans and enums snap at 50% blend factor; numerics (OrthographicWidth
 *     etc.) lerp normally.
 *   - Post-process (PostProcessSettings). Blended via
 *     FPostProcessUtils::BlendPostProcessSettings in BlendBy(). Individual
 *     properties are only active when their corresponding bOverride_* flag is
 *     true; a default-constructed FPostProcessSettings (all overrides off)
 *     contributes nothing, so cameras without a PostProcess node pay no cost.
 *     At apply-time in PopulateCameraViewFromCameraPose, pose PP is layered on top
 *     of the base PP settings using OverridePostProcessSettings.
 *
 * Sentinel semantics (<= 0 means "unset"):
 *   - FieldOfView: -1 means "use FocalLength".
 *   - FocusDistance: -1 means "no DoF override".
 *   These fields use LerpOptional semantics in BlendBy(): if one side is unset,
 *   the valid side's value is inherited across the blend rather than lerped
 *   through a meaningless range.
 */
USTRUCT(BlueprintType)
struct FComposableCameraPose
{
	GENERATED_BODY()

public:
	// --- Transform ---

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Transform")
	FVector Position { 0, 0, 0 };

	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Transform")
	FRotator Rotation { 0, 0, 0 };

	// --- FOV (dual-mode: specify either FieldOfView OR FocalLength, not both) ---

	/** Horizontal FOV in degrees. If <= 0, FocalLength is used instead. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|FOV")
	double FieldOfView { -1.0 };

	/** Focal length in mm. If <= 0, FieldOfView (in degrees) is used instead. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|FOV")
	float FocalLength { 35.f };

	// --- Physical camera (DoF / exposure inputs) ---

	/** Sensor width in mm. Super35 default. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float SensorWidth { 24.89f };

	/** Sensor height in mm. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float SensorHeight { 18.67f };

	/** Lens aperture in f-stops. Used for DoF when PhysicalCameraBlendWeight > 0. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float Aperture { 2.8f };

	/** Focus distance in world units. <= 0 means "no DoF override" (sentinel). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float FocusDistance { -1.f };

	/** Shutter speed in 1/seconds. Used for exposure when ExposureBlendWeight > 0. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float ShutterSpeed { 60.f };

	/** Sensor sensitivity in ISO. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float ISO { 100.f };

	/** Number of blades in the lens diaphragm (affects bokeh shape). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	int32 DiaphragmBladeCount { 8 };

	/** Anamorphic squeeze factor. 1.0 = spherical. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float SqueezeFactor { 1.f };

	/** Sensor overscan percentage (0 = none). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float Overscan { 0.f };

	/**
	 * Blend weight for physical-camera DoF post-process contribution.
	 * 0 = skip DoF-derived physical settings.
	 * 1 = apply DoF settings at full strength.
	 * Naturally gates the fade-in of DoF during non-physical -> physical transitions.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float PhysicalCameraBlendWeight { 0.f };

	/**
	 * Blend weight for physical-camera exposure contribution (ISO / ShutterSpeed).
	 * 0 = leave exposure untouched. 1 = apply exposure settings at full strength.
	 */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Physical")
	float ExposureBlendWeight { 0.f };

	// --- Projection & aspect ---

	/** Projection mode (Perspective or Orthographic). Snapped at 50% blend. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	TEnumAsByte<ECameraProjectionMode::Type> ProjectionMode { ECameraProjectionMode::Perspective };

	/** Whether to constrain aspect ratio (letterbox). Snapped at 50% blend. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	bool ConstrainAspectRatio { false };

	/** Whether to override the default aspect ratio axis constraint. Snapped at 50% blend. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	bool OverrideAspectRatioAxisConstraint { false };

	/** Axis constraint (only honored when OverrideAspectRatioAxisConstraint is true). Snapped at 50% blend. */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	TEnumAsByte<EAspectRatioAxisConstraint> AspectRatioAxisConstraint { EAspectRatioAxisConstraint::AspectRatio_MaintainYFOV };

	/** Orthographic view width in world units (only honored when ProjectionMode = Orthographic). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	float OrthographicWidth { 512.f };

	/** Ortho near clip plane (only honored when ProjectionMode = Orthographic). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	float OrthoNearClipPlane { 0.f };

	/** Ortho far clip plane (only honored when ProjectionMode = Orthographic). */
	UPROPERTY(VisibleAnywhere, BlueprintReadWrite, Category = "ComposableCameraSystem|CameraPose|Projection")
	float OrthoFarClipPlane { 10000.f };

	// --- Post-process (pooled Copy-on-Write) ---

private:
	/**
	 * Optional pooled Copy-on-Write post-process payload.
	 * Null when no node or proxy contributed post-process overrides, keeping
	 * sizeof(FComposableCameraPose) compact (~136 bytes vs ~2.5 KB) and making
	 * pose copies and blends zero-cost for the common non-PP case.
	 */
	TSharedPtr<FPostProcessSettings> PostProcessPayload;

	/** Generation token stamped by FPostProcessPayloadPool when PostProcessPayload was acquired
	 *  from the active pool; 0 means unpooled (exclusive when IsUnique()). Prevents COW aliasing
	 *  across pool Shutdown/Startup cycles. */
	uint32 PostProcessPayloadPoolGeneration = 0;

public:
	// --- API ---

	/** True when this pose carries post-process overrides. */
	bool HasPostProcessSettings() const { return PostProcessPayload.IsValid(); }

	/** Read-only pointer to this pose's post-process settings, or nullptr when unset. */
	const FPostProcessSettings* GetPostProcessSettings() const { return PostProcessPayload.Get(); }

	/** Acquire exclusive mutable post-process settings via the zero-alloc steady-state COW pool. */
	COMPOSABLECAMERASYSTEM_API FPostProcessSettings& EnsureMutablePostProcessSettings();

	/** Copy external post-process settings into this pose's pooled payload. */
	COMPOSABLECAMERASYSTEM_API void SetPostProcessSettings(const FPostProcessSettings& InSettings);

	/** Drop any post-process payload carried by this pose. */
	void ClearPostProcessSettings()
	{
		PostProcessPayload.Reset();
		PostProcessPayloadPoolGeneration = 0;
	}

	/** Surface UObject references inside PostProcessPayload (LUT textures, blendable materials) to GC. */
	COMPOSABLECAMERASYSTEM_API void AddStructReferencedObjects(class FReferenceCollector& Collector) const;

	/** Module lifecycle hooks for the reusable FPostProcessSettings payload pool. */
	static void StartupPostProcessPool();
	static void ShutdownPostProcessPool();

	/**
	 * Resolve the effective horizontal FOV in degrees.
	 * Uses FocalLength + SensorWidth if FocalLength > 0, otherwise uses FieldOfView directly.
	 * Falls back to a reasonable default if both are unset.
	 */
	COMPOSABLECAMERASYSTEM_API double GetEffectiveFieldOfView() const;

	/**
	 * Set FOV in degrees, clearing the FocalLength sentinel so this pose is unambiguously in degrees mode.
	 * Nodes that produce an FOV in degrees (like FieldOfViewNode) should call this instead of assigning FieldOfView directly.
	 */
	COMPOSABLECAMERASYSTEM_API void SetFieldOfViewDegrees(double InFieldOfViewDegrees);

	/**
	 * Apply physical-camera-derived settings (DoF, exposure) to a post-process settings block.
	 * DoF is gated by PhysicalCameraBlendWeight; exposure is gated by ExposureBlendWeight.
	 * The physical-exposure enable flag is preserved, not toggled here. When
	 * that flag is enabled upstream, Lens-driven f-stop changes follow UE's
	 * physical-camera semantics and may affect exposure.
	 *
	 * @param InOutPostProcessSettings  Target to modify.
	 * @param bOverwriteSettings        If true, overwrites already-set post-process entries; else only writes unset ones.
	 * @return true if any settings were written, false if the call was a no-op.
	 */
	COMPOSABLECAMERASYSTEM_API bool ApplyPhysicalCameraSettings(FPostProcessSettings& InOutPostProcessSettings, bool bOverwriteSettings = false) const;

	/**
	 * Blend this pose toward Other by OtherWeight in [0, 1].
	 * Blend rules (see struct comment for categories):
	 *   - Position: linear lerp.
	 *   - Rotation: delta-angle lerp (normalized).
	 *   - FOV: resolve both sides via GetEffectiveFieldOfView(), lerp degrees, emit degrees-mode result (FocalLength = -1).
	 *   - Physical numerics: linear lerp.
	 *   - Sentinel fields (FocusDistance): LerpOptional. Inherit valid side if the other is unset.
	 *   - Projection booleans/enums: snap at OtherWeight >= 0.5.
	 */
	COMPOSABLECAMERASYSTEM_API void BlendBy(const FComposableCameraPose& Other, float OtherWeight);
};

template<>
struct TStructOpsTypeTraits<FComposableCameraPose> : public TStructOpsTypeTraitsBase2<FComposableCameraPose>
{
	enum
	{
		WithAddStructReferencedObjects = true,
	};
};

/**
 * Parameters when activating a new camera.
 */
USTRUCT(BlueprintType)
struct FComposableCameraActivateParams
{
	GENERATED_BODY()

	FComposableCameraActivateParams() = default;
	FComposableCameraActivateParams(const FTransform& InInitialTransform) : InitialTransform(InInitialTransform) {}
	FComposableCameraActivateParams(
		bool bInPreserveCameraPose,
		const FTransform& InInitialTransform,
		bool bInUseInitialTransformRotation,
		bool bInIsTransient,
		float InLifeTime)
			: bPreserveCameraPose(bInPreserveCameraPose)
			, InitialTransform(InInitialTransform)
			, bUseInitialTransformRotation(bInUseInitialTransformRotation)
			, bIsTransient(bInIsTransient)
			, LifeTime(InLifeTime)
	{}

public:
	// Whether to preserve current camera pose when activating a new camera.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	bool bPreserveCameraPose { true };
	
	// Initial transform to spawn the camera if bPreserveCameraPose is false.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	FTransform InitialTransform;

	// Whether to use InitialTransform's rotation to override the new camera's rotation, regardless of bPreserveCameraPose.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	bool bUseInitialTransformRotation { false };

	// Whether to freeze the outgoing (source) camera during the transition.
	// When true, the source camera stops ticking and holds its last evaluated pose
	// while the transition blends to the new camera. Has no effect if there is no transition.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	bool bFreezeSourceCamera { false };

	// Whether this camera is transient.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	bool bIsTransient = false;

	// The life time if this camera is transient.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Activation")
	float LifeTime = 0.f;
};

/** Called when the camera instance finishes constructed, before BeginPlayCamera is called. */
DECLARE_DYNAMIC_DELEGATE_OneParam(FOnCameraFinishConstructed, UComposableCameraInstance*, Camera);

/**
 * Legacy CDO-only camera class schema retained strictly so pre-TypeAsset camera Blueprints on disk
 * deserialize cleanly and can be lowered into FComposableCameraEvaluator via BuildFromCameraClass.
 *
 * Runtime NEVER spawns AComposableCameraCameraBase actors; all Gameplay, Patch, Sequencer, Mixing,
 * and Transition cameras evaluate exclusively through FComposableCameraEvaluator / UComposableCameraInstance.
 */
UCLASS(DefaultToInstanced, BlueprintType, NotBlueprintable, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API AComposableCameraCameraBase
	: public ACameraActor
{
	GENERATED_BODY()

public:
	AComposableCameraCameraBase(const FObjectInitializer& ObjectInitializer);

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ComposableCameraSystem|Composable Camera")
	FGameplayTagContainer CameraTags;

	UPROPERTY(BlueprintReadOnly, Category = "ComposableCameraSystem|Composable Camera",
		meta = (DeprecatedProperty, DeprecationMessage = "Use CameraTags instead."))
	FGameplayTag CameraTag {};

	UPROPERTY(EditDefaultsOnly, Instanced, Category = "ComposableCameraSystem|Composable Camera")
	TObjectPtr<UComposableCameraTransitionBase> EnterTransition;

	UPROPERTY(EditDefaultsOnly, BlueprintReadOnly, Category = "ComposableCameraSystem|Composable Camera")
	bool bDefaultPreserveCameraPose { true };

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "ComposableCameraSystem|Composable Camera")
	TArray<TObjectPtr<UComposableCameraCameraNodeBase>> CameraNodes;

	UPROPERTY(EditAnywhere, BlueprintReadOnly, Instanced, Category = "ComposableCameraSystem|Composable Camera")
	TArray<TObjectPtr<UComposableCameraComputeNodeBase>> ComputeNodes;
};
