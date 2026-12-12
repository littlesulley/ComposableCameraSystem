// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraPatchTypes.generated.h"

/**
 * Bitmask of expiration channels that may individually fire to retire a Patch.
 *
 * Mirrors the spirit of EComposableCameraActionExpirationType but is tailored to
 * Patch's "always has an enter/exit envelope" model. There is no Instant variant
 * because every Patch ramps in and out via its envelope.
 *
 * A Patch's effective expiration is the OR of its enabled channels: the first
 * channel to fire flips Phase to Exiting. Bits are independent and stack
 * additively. E.g. (Duration | Manual) means "expires after Duration seconds
 * OR when ExpirePatch is called, whichever comes first".
 */
UENUM(BlueprintType, meta = (Bitflags, UseEnumValuesAsMaskValuesInEditor = "true"))
enum class EComposableCameraPatchExpirationType : uint8
{
	None = 0 UMETA(Hidden),

	/** Expires after Duration seconds, counted from the moment the envelope reaches Active (alpha == 1). */
	Duration = 1 << 0,

	/** Expires only when ExpirePatch(handle) is called. */
	Manual = 1 << 1,

	/** Expires when the Patch asset's CanRemain() override returns false. */
	Condition = 1 << 2
};
ENUM_CLASS_FLAGS(EComposableCameraPatchExpirationType)


/**
 * Easing curve applied symmetrically to the enter and exit alpha ramps.
 *
 * Asset-only. There is no per-AddPatch override (an enum has no natural
 * sentinel value, and adding a parallel bool would make the API noisier). If a
 * runtime override is ever needed, add an explicit `Custom` member with a
 * companion `FRuntimeFloatCurve` pin.
 */
UENUM(BlueprintType)
enum class EComposableCameraPatchEase : uint8
{
	Linear,
	EaseIn,
	EaseOut,
	EaseInOut,
	Smooth
};


/**
 * Lifecycle phase of a Patch instance.
 *
 *   Entering : alpha ramping 0 ->1 over EnterDuration. Patch evaluator already ticks at full fidelity.
 *   Active   : alpha == 1, expiration channels are evaluated each frame.
 *   Exiting  : alpha ramping 1 ->0 over ExitDuration.
 *   Expired  : terminal; instance is removed at the end of PatchManager::Apply.
 */
UENUM(BlueprintType)
enum class EComposableCameraPatchPhase : uint8
{
	Entering,
	Active,
	Exiting,
	Expired
};

/**
 * Concurrency policy when adding a Patch whose asset already has a live instance on the same PatchManager.
 */
UENUM(BlueprintType)
enum class EComposableCameraPatchSingleInstancePolicy : uint8
{
	/** Multiple instances of the same Patch asset run and blend concurrently (default). */
	AllowMultiple,

	/** Reuses the existing live instance, restarting its envelope and resetting node evaluators (zero new allocations). */
	RestartExisting,

	/** Ignores the new request if an instance of the same Patch asset is currently Entering or Active. */
	IgnoreIfActive,

	/** Resets active duration elapsed time, promotes Scale to Max(ExistingScale, NewScale), and resumes Entering if mid-Exiting. */
	RefreshAndMaxScale
};


/**
 * Caller-provided activation parameters for AddPatch.
 *
 * Each "overridable" field is paired with a `bOverride*` bool tagged
 * `InlineEditConditionToggle` and gated by `EditCondition` on the value
 * field. The same idiom as `FPostProcessSettings::bOverride_*`.
 *
 * Two surfaces, two distinct workflows:
 *
 *   -Details panel (asset details, struct customization): the bool collapses
 *     into an inline checkbox next to the value field. Unchecked ->use asset
 *     default; checked ->caller value wins. Standard.
 *
 *   - BP `Make FComposableCameraPatchActivateParams` node: UE's
 *     MakeStructHandler treats `InlineEditConditionToggle` bools as *implicit*
 *     override flags. The bool's runtime value is forced TRUE for every value
 *     pin whose `bShowPin` flag is true on the MakeStruct node, and FALSE for
 *     pins whose `bShowPin` is false. **Important UI subtlety**: `bShowPin`
 *     is controlled ONLY by the node's details-panel "Show Pin For -
 *     checkboxes, not by the per-pin eye icon visible on the node body. The
 *     eye icon toggles a different state (advanced/visual collapse) and does
 *     NOT propagate to `bShowPin`, so clicking it leaves `bOverride*=true`
 *     even though the pin appears collapsed. Authoring rule: **to use asset
 *     defaults for a field, uncheck "Show Pin For [FieldName]" in the
 *     MakeStruct node's details panel** (selecting the node shows the list).
 *     (See `K2Node_MakeStruct.cpp:117` `CanBeExposed` returning false for
 *     `InlineEditConditionToggle` properties, and `MakeStructHandler.cpp:189`
 *     where `KCST_Assignment` of `bool = true` is injected only for properties
 *     whose `PropertyEntry.bShowPin` is true.)
 *
 * The paired-bool design (over float-zero sentinels) is what lets a caller
 * legitimately request a literal `0`. E.g. `EnterDuration = 0` for "no
 * fade-in". Without having that confused with "fall back to asset".
 *
 * Fields without an asset-side default -`bExpireOnCameraChange` is the only
 * one. Have no override toggle; the per-call value is always used.
 *
 * Exposed parameter / exposed variable values are passed separately as a
 * FComposableCameraParameterBlock argument to AddPatch. Mirroring the shape of
 * FComposableCameraActivateParams + ActivateComposableCameraFromTypeAsset, and
 * letting UK2Node_AddCameraPatch generate typed pins for each exposed name
 * without having to set-fields-in-struct on this struct.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraPatchActivateParams
{
	GENERATED_BODY()

	/** When true, EnterDuration overrides the asset's DefaultEnterDuration. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideEnterDuration = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch",
		meta = (ClampMin = "0.0", EditCondition = "bOverrideEnterDuration"))
	float EnterDuration = 0.f;

	/** When true, ExitDuration overrides the asset's DefaultExitDuration. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideExitDuration = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch",
		meta = (ClampMin = "0.0", EditCondition = "bOverrideExitDuration"))
	float ExitDuration = 0.f;

	/** When true, ExpirationType overrides the asset's DefaultExpirationType. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideExpirationType = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch",
		meta = (Bitmask, BitmaskEnum = "/Script/ComposableCameraSystem.EComposableCameraPatchExpirationType", EditCondition = "bOverrideExpirationType"))
	uint8 ExpirationType = 0;

	/** When true, Duration overrides the asset's DefaultDuration. Only consulted
	 *  when the Duration channel is enabled (either via the per-call ExpirationType
	 *  override or via the asset default). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideDuration = false;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch",
		meta = (ClampMin = "0.0", EditCondition = "bOverrideDuration"))
	float Duration = 0.f;

	/** If true, the Patch flips to Exiting when the owning Director's RunningCamera
	 *  changes. Stacks additively with the ExpirationType channels. No asset-side
	 *  default. Always uses this per-call value. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch")
	bool bExpireOnCameraChange = false;

	/** When true, LayerIndex below overrides the asset's DefaultLayerIndex. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideLayerIndex = false;

	/** Composition order. Lower runs earlier (matches GameplayCameras' StackOrder).
	 *  Only consulted when bOverrideLayerIndex is true; otherwise the asset's
	 *  DefaultLayerIndex wins. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (EditCondition = "bOverrideLayerIndex"))
	int32 LayerIndex = 0;

	/** Intensity / weight multiplier (>= 0). Values in [0..1] scale envelope blend weight linearly;
	 *  values > 1.0 keep envelope blend at 1.0 while amplifying procedural Noise/Kick node amplitudes. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (ClampMin = "0.0"))
	float Scale = 1.0f;

	/** When true, SingleInstancePolicy overrides the asset's DefaultSingleInstancePolicy. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverrideSingleInstancePolicy = false;

	/** Concurrency handling when an instance of the same PatchAsset is already active on the target PatchManager. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (EditCondition = "bOverrideSingleInstancePolicy"))
	EComposableCameraPatchSingleInstancePolicy SingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::AllowMultiple;

	/** When true, UserPlaySpaceRotation overrides Noise/Kick node play-space with an explicit world orientation (e.g. Epicenter -> Camera). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (InlineEditConditionToggle))
	bool bOverridePlaySpace = false;

	/** World-space reference orientation applied to Noise/Kick nodes inside this Patch when bOverridePlaySpace is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Patch", meta = (EditCondition = "bOverridePlaySpace"))
	FRotator UserPlaySpaceRotation = FRotator::ZeroRotator;
};
