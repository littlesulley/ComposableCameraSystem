// Copyright 2026 Sulley. All Rights Reserved.

#include "Cameras/ComposableCameraCameraBase.h"
#include <atomic>

#include "Camera/CameraComponent.h"
#include "Engine/PostProcessUtils.h"
#include "Templates/Atomic.h"
#include "UObject/UObjectGlobals.h"

namespace ComposableCameraPosePrivate
{
	/**
	 * Small reusable pool of FPostProcessSettings payloads backing FComposableCameraPose::PostProcessPayload.
	 *
	 * Every payload ever assigned to a pose is owned here (1 baseline ref in Slots).
	 * Consequently:
	 *   - Slot.IsUnique() (RefCount == 1)  => idle, reusable immediately with zero heap allocation.
	 *   - Payload.GetSharedReferenceCount() == 2 => exclusive to a single FComposableCameraPose, mutable in place.
	 *   - Payload.GetSharedReferenceCount() >  2 => shared across poses, Copy-on-Write into an idle pooled slot.
	 *
	 * Idle slots are scrubbed before every GC pass so stale UTexture/UMaterialInterface TObjectPtrs
	 * inside retired payloads never outlive a garbage collection cycle.
	 */
	struct FPostProcessPayloadPool
	{
		static constexpr int32 MaxRetainedIdleSlots = 32;

		FCriticalSection Mutex;
		TArray<TSharedPtr<FPostProcessSettings>> Slots;
		int32 Cursor = 0;
		std::atomic<bool> bPoolActive { true };
		std::atomic<uint32> PoolGeneration { 1 };
		FDelegateHandle PreGCDelegateHandle;
		const FPostProcessSettings DefaultSettings;

		FORCEINLINE bool IsExclusivelyOwnedBySinglePose(
			const TSharedPtr<FPostProcessSettings>& Payload,
			uint32 PayloadPoolGeneration) const
		{
			if (!Payload.IsValid())
			{
				return false;
			}
			if (PayloadPoolGeneration != 0
				&& bPoolActive.load(std::memory_order_acquire)
				&& PayloadPoolGeneration == PoolGeneration.load(std::memory_order_acquire))
			{
				return Payload.GetSharedReferenceCount() == 2;
			}
			return Payload.IsUnique();
		}

		TSharedPtr<FPostProcessSettings> AcquireInitialized(
			const FPostProcessSettings* CopyFrom,
			uint32& OutPoolGeneration)
		{
			FScopeLock Lock(&Mutex);
			if (!bPoolActive.load(std::memory_order_relaxed))
			{
				OutPoolGeneration = 0;
				return CopyFrom
					? MakeShared<FPostProcessSettings>(*CopyFrom)
					: MakeShared<FPostProcessSettings>(DefaultSettings);
			}

			OutPoolGeneration = PoolGeneration.load(std::memory_order_relaxed);
			const int32 Num = Slots.Num();
			for (int32 i = 0; i < Num; ++i)
			{
				const int32 Idx = (Cursor + i) % Num;
				TSharedPtr<FPostProcessSettings>& Candidate = Slots[Idx];
				if (Candidate.IsUnique())
				{
					*Candidate = CopyFrom ? *CopyFrom : DefaultSettings;
					Cursor = (Idx + 1) % Num;
					return Candidate;
				}
			}

			TSharedPtr<FPostProcessSettings> NewSlot = CopyFrom
				? MakeShared<FPostProcessSettings>(*CopyFrom)
				: MakeShared<FPostProcessSettings>(DefaultSettings);
			Slots.Add(NewSlot);
			Cursor = 0;
			return NewSlot;
		}

		void ScrubIdleSlotsForGC()
		{
			FScopeLock Lock(&Mutex);
			int32 IdleRetained = 0;
			for (int32 Idx = Slots.Num() - 1; Idx >= 0; --Idx)
			{
				TSharedPtr<FPostProcessSettings>& Slot = Slots[Idx];
				if (Slot.IsUnique())
				{
					if (IdleRetained >= MaxRetainedIdleSlots)
					{
						Slots.RemoveAtSwap(Idx, 1, EAllowShrinking::No);
					}
					else
					{
						*Slot = DefaultSettings;
						++IdleRetained;
					}
				}
			}
			Cursor = Slots.IsEmpty() ? 0 : (Cursor % Slots.Num());
		}

		void Startup()
		{
			FScopeLock Lock(&Mutex);
			if (!bPoolActive.load(std::memory_order_relaxed))
			{
				uint32 NextGen = PoolGeneration.load(std::memory_order_relaxed) + 1;
				if (NextGen == 0) { NextGen = 1; }
				PoolGeneration.store(NextGen, std::memory_order_release);
			}
			bPoolActive.store(true, std::memory_order_release);
			if (!PreGCDelegateHandle.IsValid())
			{
				PreGCDelegateHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddRaw(
					this, &FPostProcessPayloadPool::ScrubIdleSlotsForGC);
			}
		}

		void Shutdown()
		{
			FScopeLock Lock(&Mutex);
			bPoolActive.store(false, std::memory_order_release);
			if (PreGCDelegateHandle.IsValid())
			{
				FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(PreGCDelegateHandle);
				PreGCDelegateHandle.Reset();
			}
			Slots.Empty();
			Cursor = 0;
			uint32 NextGen = PoolGeneration.load(std::memory_order_relaxed) + 1;
			if (NextGen == 0) { NextGen = 1; }
			PoolGeneration.store(NextGen, std::memory_order_release);
		}
	};

	FPostProcessPayloadPool& GetPostProcessPayloadPool()
	{
		static FPostProcessPayloadPool Pool;
		return Pool;
	}

	constexpr float DefaultFallbackFocalLengthMM = 35.f;

	FORCEINLINE float LerpOptional(float From, float To, float Factor)
	{
		const bool bFromValid = (From > 0.f);
		const bool bToValid   = (To   > 0.f);

		if (bFromValid && bToValid) { return FMath::Lerp(From, To, Factor); }
		if (bToValid)               { return To; }
		if (bFromValid)             { return From; }
		return From;
	}
}

// -------------------------------------------------------------------
// FComposableCameraPose
// -------------------------------------------------------------------

FPostProcessSettings& FComposableCameraPose::EnsureMutablePostProcessSettings()
{
	auto& Pool = ComposableCameraPosePrivate::GetPostProcessPayloadPool();
	if (Pool.IsExclusivelyOwnedBySinglePose(PostProcessPayload, PostProcessPayloadPoolGeneration))
	{
		return *PostProcessPayload;
	}
	PostProcessPayload = Pool.AcquireInitialized(PostProcessPayload.Get(), PostProcessPayloadPoolGeneration);
	return *PostProcessPayload;
}

void FComposableCameraPose::SetPostProcessSettings(const FPostProcessSettings& InSettings)
{
	auto& Pool = ComposableCameraPosePrivate::GetPostProcessPayloadPool();
	if (Pool.IsExclusivelyOwnedBySinglePose(PostProcessPayload, PostProcessPayloadPoolGeneration))
	{
		*PostProcessPayload = InSettings;
		return;
	}
	PostProcessPayload = Pool.AcquireInitialized(&InSettings, PostProcessPayloadPoolGeneration);
}

void FComposableCameraPose::AddStructReferencedObjects(FReferenceCollector& Collector) const
{
	if (PostProcessPayload.IsValid())
	{
		Collector.AddPropertyReferencesWithStructARO(FPostProcessSettings::StaticStruct(), PostProcessPayload.Get());
	}
}

void FComposableCameraPose::StartupPostProcessPool()
{
	ComposableCameraPosePrivate::GetPostProcessPayloadPool().Startup();
}

void FComposableCameraPose::ShutdownPostProcessPool()
{
	ComposableCameraPosePrivate::GetPostProcessPayloadPool().Shutdown();
}

double FComposableCameraPose::GetEffectiveFieldOfView() const
{
	const bool bValidFocalLength = (FocalLength > 0.f);
	const bool bValidFieldOfView = (FieldOfView > 0.0);

	float EffectiveFocalLength = FocalLength;
	if (!bValidFocalLength && !bValidFieldOfView)
	{
		EffectiveFocalLength = ComposableCameraPosePrivate::DefaultFallbackFocalLengthMM;
	}

	if (EffectiveFocalLength > 0.f && !bValidFieldOfView)
	{
		const double SafeSensorW = FMath::Max(0.1, static_cast<double>(SensorWidth));
		const double SafeSqueeze = FMath::Max(0.01, static_cast<double>(SqueezeFactor));
		const double DesqueezedSensorWidth = SafeSensorW * SafeSqueeze;
		const double EffectiveOverscan = FMath::Max(0.01, 1.0 + static_cast<double>(Overscan));
		return FMath::Clamp(
			FMath::RadiansToDegrees(2.0 * FMath::Atan(DesqueezedSensorWidth * EffectiveOverscan / (2.0 * static_cast<double>(EffectiveFocalLength)))),
			1.0,
			179.0);
	}

	return FieldOfView;
}

void FComposableCameraPose::SetFieldOfViewDegrees(double InFieldOfViewDegrees)
{
	FieldOfView = InFieldOfViewDegrees;
	FocalLength = -1.f;
}

bool FComposableCameraPose::ApplyPhysicalCameraSettings(FPostProcessSettings& InOutPostProcessSettings, bool bOverwriteSettings) const
{
	const float DoFWeight = FMath::Clamp(PhysicalCameraBlendWeight, 0.f, 1.f);
	const float ExposureWeight = FMath::Clamp(ExposureBlendWeight, 0.f, 1.f);

	if (DoFWeight <= 0.f && ExposureWeight <= 0.f)
	{
		return false;
	}

#define CCS_LERP_PP(SettingName, Value, Weight) \
	if (!InOutPostProcessSettings.bOverride_##SettingName || bOverwriteSettings) \
	{ \
		InOutPostProcessSettings.bOverride_##SettingName = true; \
		InOutPostProcessSettings.SettingName = FMath::Lerp(InOutPostProcessSettings.SettingName, static_cast<decltype(InOutPostProcessSettings.SettingName)>(Value), Weight); \
	}

#define CCS_LERP_DOF_FOCAL_DISTANCE(Value, Weight) \
	if (!InOutPostProcessSettings.bOverride_DepthOfFieldFocalDistance || bOverwriteSettings) \
	{ \
		InOutPostProcessSettings.bOverride_DepthOfFieldFocalDistance = true; \
		if (InOutPostProcessSettings.DepthOfFieldFocalDistance == 0.f || (Value) == 0.f) \
		{ \
			InOutPostProcessSettings.DepthOfFieldFocalDistance = (Value); \
		} \
		else \
		{ \
			InOutPostProcessSettings.DepthOfFieldFocalDistance = FMath::Lerp(InOutPostProcessSettings.DepthOfFieldFocalDistance, (Value), (Weight)); \
		} \
	}

	if (ExposureWeight > 0.f)
	{
		CCS_LERP_PP(CameraISO, ISO, ExposureWeight);
		CCS_LERP_PP(CameraShutterSpeed, ShutterSpeed, ExposureWeight);
	}

	if (DoFWeight > 0.f)
	{
		CCS_LERP_PP(DepthOfFieldFstop, Aperture, DoFWeight);
		CCS_LERP_PP(DepthOfFieldBladeCount, DiaphragmBladeCount, DoFWeight);

		if (FocusDistance > 0.f)
		{
			CCS_LERP_DOF_FOCAL_DISTANCE(FocusDistance, DoFWeight);
		}

		const float EffectiveOverscan = 1.f + Overscan;
		CCS_LERP_PP(DepthOfFieldScale, 1.f, DoFWeight);
		CCS_LERP_PP(DepthOfFieldSensorWidth, SensorWidth * EffectiveOverscan, DoFWeight);
		CCS_LERP_PP(DepthOfFieldSqueezeFactor, SqueezeFactor, DoFWeight);
	}

#undef CCS_LERP_DOF_FOCAL_DISTANCE
#undef CCS_LERP_PP

	return true;
}

void FComposableCameraPose::BlendBy(const FComposableCameraPose& Other, float OtherWeight)
{
	using namespace ComposableCameraPosePrivate;

	OtherWeight = FMath::Clamp(OtherWeight, 0.f, 1.f);

	Position = FMath::Lerp(Position, Other.Position, OtherWeight);

	const FRotator DeltaAng = (Other.Rotation - Rotation).GetNormalized();
	Rotation = (Rotation + OtherWeight * DeltaAng).GetNormalized();

	const double FromFOV = GetEffectiveFieldOfView();
	const double ToFOV   = Other.GetEffectiveFieldOfView();
	FieldOfView = FMath::Lerp(FromFOV, ToFOV, static_cast<double>(OtherWeight));
	FocalLength = -1.f;

	SensorWidth   = FMath::Lerp(SensorWidth,  Other.SensorWidth,  OtherWeight);
	SensorHeight  = FMath::Lerp(SensorHeight, Other.SensorHeight, OtherWeight);
	Aperture      = FMath::Lerp(Aperture,     Other.Aperture,     OtherWeight);
	ShutterSpeed  = FMath::Lerp(ShutterSpeed, Other.ShutterSpeed, OtherWeight);
	ISO           = FMath::Lerp(ISO,          Other.ISO,          OtherWeight);
	SqueezeFactor = FMath::Lerp(SqueezeFactor,Other.SqueezeFactor,OtherWeight);
	Overscan      = FMath::Lerp(Overscan,     Other.Overscan,     OtherWeight);
	DiaphragmBladeCount = FMath::RoundToInt(FMath::Lerp(static_cast<float>(DiaphragmBladeCount), static_cast<float>(Other.DiaphragmBladeCount), OtherWeight));
	PhysicalCameraBlendWeight = FMath::Lerp(PhysicalCameraBlendWeight, Other.PhysicalCameraBlendWeight, OtherWeight);
	ExposureBlendWeight = FMath::Lerp(ExposureBlendWeight, Other.ExposureBlendWeight, OtherWeight);

	FocusDistance = LerpOptional(FocusDistance, Other.FocusDistance, OtherWeight);

	OrthographicWidth  = FMath::Lerp(OrthographicWidth,  Other.OrthographicWidth,  OtherWeight);
	OrthoNearClipPlane = FMath::Lerp(OrthoNearClipPlane, Other.OrthoNearClipPlane, OtherWeight);
	OrthoFarClipPlane  = FMath::Lerp(OrthoFarClipPlane,  Other.OrthoFarClipPlane,  OtherWeight);

	if (OtherWeight >= 0.5f)
	{
		ProjectionMode                     = Other.ProjectionMode;
		ConstrainAspectRatio               = Other.ConstrainAspectRatio;
		OverrideAspectRatioAxisConstraint  = Other.OverrideAspectRatioAxisConstraint;
		AspectRatioAxisConstraint          = Other.AspectRatioAxisConstraint;
	}

	if (PostProcessPayload.Get() == Other.PostProcessPayload.Get() || OtherWeight <= 0.f)
	{
		return;
	}

	if (!Other.PostProcessPayload.IsValid())
	{
		if (OtherWeight >= 1.f - UE_KINDA_SMALL_NUMBER)
		{
			ClearPostProcessSettings();
			return;
		}
		// Symmetric post-process fade-out: FPostProcessUtils::BlendPostProcessSettings only blends
		// fields where Src.bOverride_* is true, so blend from DefaultSettings toward SourcePP by (1 - OtherWeight).
		const FPostProcessSettings SourcePP = *PostProcessPayload;
		FPostProcessSettings& MutableThisPP = EnsureMutablePostProcessSettings();
		MutableThisPP = ComposableCameraPosePrivate::GetPostProcessPayloadPool().DefaultSettings;
		FPostProcessUtils::BlendPostProcessSettings(MutableThisPP, SourcePP, 1.f - OtherWeight);

		MutableThisPP.bOverride_DepthOfFieldFocalDistance |= SourcePP.bOverride_DepthOfFieldFocalDistance;
		MutableThisPP.bOverride_DepthOfFieldMatteBoxFlags |= SourcePP.bOverride_DepthOfFieldMatteBoxFlags;
		MutableThisPP.bOverride_LensFlareTints            |= SourcePP.bOverride_LensFlareTints;
		if (SourcePP.bOverride_MobileHQGaussian && OtherWeight < 0.5f)
		{
			MutableThisPP.bOverride_MobileHQGaussian = true;
			MutableThisPP.bMobileHQGaussian          = SourcePP.bMobileHQGaussian;
		}
		return;
	}

	const FPostProcessSettings& OtherPP = *Other.PostProcessPayload;
	if (!PostProcessPayload.IsValid())
	{
		FPostProcessSettings& MutableThisPP = EnsureMutablePostProcessSettings();
		MutableThisPP = ComposableCameraPosePrivate::GetPostProcessPayloadPool().DefaultSettings;
		FPostProcessUtils::BlendPostProcessSettings(MutableThisPP, OtherPP, OtherWeight);
		MutableThisPP.bOverride_DepthOfFieldFocalDistance |= OtherPP.bOverride_DepthOfFieldFocalDistance;
		MutableThisPP.bOverride_DepthOfFieldMatteBoxFlags |= OtherPP.bOverride_DepthOfFieldMatteBoxFlags;
		MutableThisPP.bOverride_LensFlareTints            |= OtherPP.bOverride_LensFlareTints;
		if (OtherPP.bOverride_MobileHQGaussian)
		{
			MutableThisPP.bOverride_MobileHQGaussian = true;
			MutableThisPP.bMobileHQGaussian          = OtherPP.bMobileHQGaussian;
		}
		return;
	}

	// Both poses carry post-process payloads: sanitize each side against DefaultSettings so
	// un-overridden fields carry exact defaults, then perform a single linear blend from
	// CleanSource toward CleanOther by OtherWeight. This produces exact (1-w)*Source + w*Other
	// for fields overridden on both sides (no midpoint dip toward default), (1-w)*Source + w*Default
	// for source-only overrides, and (1-w)*Default + w*Other for other-only overrides.
	const FPostProcessSettings& DefaultPP = ComposableCameraPosePrivate::GetPostProcessPayloadPool().DefaultSettings;
	const FPostProcessSettings SourcePP = *PostProcessPayload;

	FPostProcessSettings CleanSource = DefaultPP;
	FPostProcessUtils::OverridePostProcessSettings(CleanSource, SourcePP);
	CleanSource.bOverride_DepthOfFieldFocalDistance = SourcePP.bOverride_DepthOfFieldFocalDistance;
	CleanSource.bOverride_DepthOfFieldMatteBoxFlags = SourcePP.bOverride_DepthOfFieldMatteBoxFlags;
	CleanSource.bOverride_LensFlareTints            = SourcePP.bOverride_LensFlareTints;
	CleanSource.bOverride_MobileHQGaussian          = SourcePP.bOverride_MobileHQGaussian;

	FPostProcessSettings CleanOther = DefaultPP;
	FPostProcessUtils::OverridePostProcessSettings(CleanOther, OtherPP);
	CleanOther.bOverride_DepthOfFieldFocalDistance  = OtherPP.bOverride_DepthOfFieldFocalDistance;
	CleanOther.bOverride_DepthOfFieldMatteBoxFlags  = OtherPP.bOverride_DepthOfFieldMatteBoxFlags;
	CleanOther.bOverride_LensFlareTints             = OtherPP.bOverride_LensFlareTints;
	CleanOther.bOverride_MobileHQGaussian           = OtherPP.bOverride_MobileHQGaussian;

	FPostProcessSettings& MutableThisPP = EnsureMutablePostProcessSettings();
	MutableThisPP = MoveTemp(CleanSource);
	FPostProcessUtils::BlendPostProcessSettings(MutableThisPP, CleanOther, OtherWeight);

	if (SourcePP.bOverride_LensFlareTints && !OtherPP.bOverride_LensFlareTints)
	{
		for (uint32 i = 0; i < 8; ++i)
		{
			MutableThisPP.LensFlareTints[i] = FMath::Lerp(SourcePP.LensFlareTints[i], DefaultPP.LensFlareTints[i], OtherWeight);
		}
	}

	MutableThisPP.bOverride_DepthOfFieldFocalDistance |= (SourcePP.bOverride_DepthOfFieldFocalDistance | OtherPP.bOverride_DepthOfFieldFocalDistance);
	MutableThisPP.bOverride_DepthOfFieldMatteBoxFlags |= (SourcePP.bOverride_DepthOfFieldMatteBoxFlags | OtherPP.bOverride_DepthOfFieldMatteBoxFlags);
	MutableThisPP.bOverride_LensFlareTints            |= (SourcePP.bOverride_LensFlareTints | OtherPP.bOverride_LensFlareTints);

	if (OtherPP.bOverride_MobileHQGaussian && OtherWeight >= 0.5f)
	{
		MutableThisPP.bOverride_MobileHQGaussian = true;
		MutableThisPP.bMobileHQGaussian          = OtherPP.bMobileHQGaussian;
	}
	else if (SourcePP.bOverride_MobileHQGaussian && OtherWeight < 0.5f)
	{
		MutableThisPP.bOverride_MobileHQGaussian = true;
		MutableThisPP.bMobileHQGaussian          = SourcePP.bMobileHQGaussian;
	}
	else if (OtherPP.bOverride_MobileHQGaussian)
	{
		MutableThisPP.bOverride_MobileHQGaussian = true;
		MutableThisPP.bMobileHQGaussian          = OtherPP.bMobileHQGaussian;
	}
}

// -------------------------------------------------------------------
// AComposableCameraCameraBase (Legacy CDO Schema Only)
// -------------------------------------------------------------------

AComposableCameraCameraBase::AComposableCameraCameraBase(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	PrimaryActorTick.bCanEverTick = false;
	SetCanBeDamaged(false);
	if (UCameraComponent* Comp = GetCameraComponent())
	{
		Comp->bConstrainAspectRatio = false;
	}
}
