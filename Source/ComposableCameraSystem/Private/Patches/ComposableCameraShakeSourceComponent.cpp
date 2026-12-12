// Copyright 2026 Sulley. All Rights Reserved.

#include "Patches/ComposableCameraShakeSourceComponent.h"

#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

UComposableCameraShakeSourceComponent::UComposableCameraShakeSourceComponent()
{
	PrimaryComponentTick.bCanEverTick = false;
}

void UComposableCameraShakeSourceComponent::BeginPlay()
{
	Super::BeginPlay();

	if (bAutoStart && ShakeConfig.PatchAsset)
	{
		StartCameraShake(1.0f);
	}
}

void UComposableCameraShakeSourceComponent::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	StopAllCameraShakes(/*bImmediate=*/true);
	Super::EndPlay(EndPlayReason);
}

int32 UComposableCameraShakeSourceComponent::StartCameraShake(float ScaleMultiplier)
{
	return TriggerInternal(
		ShakeConfig.PatchAsset.Get(),
		ShakeConfig.ActivationParams,
		&ShakeConfig.ParameterOverrides,
		ScaleMultiplier);
}

int32 UComposableCameraShakeSourceComponent::StartCameraPatchShake(
	UComposableCameraPatchTypeAsset* InPatchAsset,
	float ScaleMultiplier)
{
	const bool bMatchesConfiguredAsset = (InPatchAsset && InPatchAsset == ShakeConfig.PatchAsset.Get());
	return TriggerInternal(
		InPatchAsset,
		ShakeConfig.ActivationParams,
		bMatchesConfiguredAsset ? &ShakeConfig.ParameterOverrides : nullptr,
		ScaleMultiplier);
}

void UComposableCameraShakeSourceComponent::StopAllCameraShakes(bool bImmediate)
{
	const float ExitOverride = bImmediate ? 0.0f : -1.0f;
	for (int32 i = ActiveHandles.Num() - 1; i >= 0; --i)
	{
		if (UComposableCameraPatchHandle* Handle = ActiveHandles[i].Get(); IsValid(Handle))
		{
			if (Handle->IsActive())
			{
				UComposableCameraBlueprintLibrary::ExpireCameraPatch(Handle, ExitOverride);
			}
		}
	}
	ActiveHandles.Reset();
}

float UComposableCameraShakeSourceComponent::ComputeAttenuationFactor(const FVector& Location) const
{
	return UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(
		GetComponentLocation(),
		Location,
		InnerRadius,
		OuterRadius,
		Falloff);
}

int32 UComposableCameraShakeSourceComponent::TriggerInternal(
	UComposableCameraPatchTypeAsset* AssetToPlay,
	const FComposableCameraPatchActivateParams& BaseParams,
	const FComposableCameraExposedParameterValues* Overrides,
	float ScaleMultiplier)
{
	if (!AssetToPlay)
	{
		return 0;
	}

	const float SafeMultiplier = FMath::IsFinite(ScaleMultiplier) ? FMath::Max(0.0f, ScaleMultiplier) : 0.0f;
	if (SafeMultiplier <= UE_KINDA_SMALL_NUMBER)
	{
		return 0;
	}

	PruneExpiredHandles();

	FComposableCameraParameterBlock ParameterBlock;
	if (Overrides && !Overrides->IsEmpty())
	{
		Overrides->ApplyOverridesToTypeParameterBlock(*AssetToPlay, ParameterBlock, GetPathName());
	}

	FComposableCameraPatchActivateParams EffectiveParams = BaseParams;
	// FMath::Max(0, NaN) returns NaN (and SanitizePatchScale maps NaN to 1.0): reject non-finite first.
	EffectiveParams.Scale = (FMath::IsFinite(BaseParams.Scale) ? FMath::Max(0.0f, BaseParams.Scale) : 0.0f) * SafeMultiplier;

	TArray<UComposableCameraPatchHandle*> SpawnedHandles;
	const int32 AffectedCount = UComposableCameraBlueprintLibrary::AddWorldCameraPatchWithHandles(
		this,
		AssetToPlay,
		GetComponentLocation(),
		InnerRadius,
		OuterRadius,
		Falloff,
		bOrientTowardsEpicenter,
		EffectiveParams,
		ParameterBlock,
		&SpawnedHandles);

	for (UComposableCameraPatchHandle* Handle : SpawnedHandles)
	{
		// Restart/refresh can return a new handle for an instance we already track.
		if (!ActiveHandles.ContainsByPredicate([Instance = Handle->GetInstance()](const auto& Existing)
		{
			return Existing->GetInstance() == Instance;
		}))
		{
			ActiveHandles.Add(Handle);
		}
	}

	return AffectedCount;
}

void UComposableCameraShakeSourceComponent::PruneExpiredHandles()
{
	for (int32 i = ActiveHandles.Num() - 1; i >= 0; --i)
	{
		const UComposableCameraPatchHandle* Handle = ActiveHandles[i].Get();
		if (!IsValid(Handle) || !Handle->IsActive())
		{
			ActiveHandles.RemoveAtSwap(i, 1, EAllowShrinking::No);
		}
	}
}
