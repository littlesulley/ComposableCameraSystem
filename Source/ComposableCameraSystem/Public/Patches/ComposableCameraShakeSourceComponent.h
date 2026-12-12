// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Components/SceneComponent.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "ComposableCameraShakeSourceComponent.generated.h"

class UComposableCameraPatchHandle;
class UComposableCameraPatchTypeAsset;

/**
 * Authored Patch configuration block on UComposableCameraShakeSourceComponent.
 * Wrapped in a USTRUCT so FComposableCameraParameterTableRowCustomization resolves the sibling PatchAsset handle cleanly.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraShakeSourceConfig
{
	GENERATED_BODY()

	/** The Camera Patch asset (containing Perlin / Wave / DirectionalKick / PostProcess nodes) to play. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Shake")
	TObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset = nullptr;

	/** Optional envelope, layer, scale, and single-instance policy overrides. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Shake")
	FComposableCameraPatchActivateParams ActivationParams;

	/** Typed exposed-parameter and exposed-variable overrides for PatchAsset. */
	UPROPERTY(EditAnywhere, Category = "Camera Shake")
	FComposableCameraExposedParameterValues ParameterOverrides;
};

/**
 * Spatial camera shake emitter component that triggers distance-attenuated Camera Patches
 * across local ComposableCameraPlayerCameraManagers from its world transform.
 */
UCLASS(Blueprintable, ClassGroup = ComposableCameraSystem,
	meta = (BlueprintSpawnableComponent, DisplayName = "Composable Camera Shake Source"))
class COMPOSABLECAMERASYSTEM_API UComposableCameraShakeSourceComponent : public USceneComponent
{
	GENERATED_BODY()

public:
	UComposableCameraShakeSourceComponent();

	virtual void BeginPlay() override;
	virtual void EndPlay(const EEndPlayReason::Type EndPlayReason) override;

	/** Trigger the configured spatial Camera Patch across all local players within OuterRadius. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch")
	int32 StartCameraShake(float ScaleMultiplier = 1.0f);

	/** Trigger an explicit PatchAsset from this component's world location using this component's radial attenuation settings. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch")
	int32 StartCameraPatchShake(
		UComposableCameraPatchTypeAsset* InPatchAsset,
		float ScaleMultiplier = 1.0f);

	/** Stop all active Patch instances previously started by this component (bImmediate = true cuts with 0s exit, false uses authored ExitDuration). */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch")
	void StopAllCameraShakes(bool bImmediate = false);

	/** Compute the radial distance attenuation factor [0..1] for a listener at Location. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	float ComputeAttenuationFactor(const FVector& Location) const;

public:
	/** Patch asset, envelope/scale overrides, and typed parameter overrides. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Shake", meta = (ShowOnlyInnerProperties))
	FComposableCameraShakeSourceConfig ShakeConfig;

	/** Distance (cm) within which the shake plays at full 100% scale. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attenuation", meta = (ClampMin = "0.0"))
	float InnerRadius = 100.0f;

	/** Distance (cm) beyond which the shake falls off to 0% and is skipped completely. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attenuation", meta = (ClampMin = "0.0"))
	float OuterRadius = 1000.0f;

	/** Exponent shaping radial attenuation between InnerRadius and OuterRadius (1.0 = linear, 2.0 = quadratic). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attenuation", meta = (ClampMin = "0.0"))
	float Falloff = 1.0f;

	/** When true, overrides Noise/Kick PlaySpace with the world rotation pointing from this component's epicenter toward each player's camera. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Attenuation")
	bool bOrientTowardsEpicenter = false;

	/** Automatically invoke StartCameraShake() on BeginPlay. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera Shake")
	bool bAutoStart = false;

private:
	int32 TriggerInternal(
		UComposableCameraPatchTypeAsset* AssetToPlay,
		const FComposableCameraPatchActivateParams& BaseParams,
		const FComposableCameraExposedParameterValues* Overrides,
		float ScaleMultiplier);

	void PruneExpiredHandles();

	UPROPERTY(Transient)
	TArray<TObjectPtr<UComposableCameraPatchHandle>> ActiveHandles;
};
