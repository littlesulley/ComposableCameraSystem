// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraTransitionBase.h"
#include "ComposableCameraCylindricalTransition.generated.h"

struct FComposableCameraNearestPointsOnRaysResult
{
	FVector FirstPoint { FVector::ZeroVector };
	FVector SecondPoint { FVector::ZeroVector };
};

struct FComposableCameraRayDefinition
{
	FComposableCameraRayDefinition(FVector InOrigin, FVector InDirection, float InMinimumDistance)
		: Origin(InOrigin), Direction(InDirection), MinimumDistance(InMinimumDistance)
	{}

	FComposableCameraNearestPointsOnRaysResult FindNearestPointsByOtherRay(const FComposableCameraRayDefinition& OtherRay)
	{
		FComposableCameraNearestPointsOnRaysResult Result;
		
		FVector D1 = this->Direction.GetSafeNormal();
		FVector D2 = OtherRay.Direction.GetSafeNormal();
		
		FVector O1 = this->Origin + D1 * this->MinimumDistance;
		FVector O2 = OtherRay.Origin + D2 * OtherRay.MinimumDistance;
		FVector W0 = O1 - O2;
		
		const double W1 = FVector::DotProduct(D1, W0);
		const double W2 = FVector::DotProduct(D2, W0);
		const double Dot = FVector::DotProduct(D1, D2);
		const double Denom = 1.0 - Dot * Dot;

		auto ComputeParallelPoints = [&]() -> FComposableCameraNearestPointsOnRaysResult
		{
			FComposableCameraNearestPointsOnRaysResult ParallelResult;
			if (Dot > 0.0)
			{
				if (W2 <= 0.0)
				{
					ParallelResult.SecondPoint = O2;
					ParallelResult.FirstPoint = O1 + (-W1) * D1;
				}
				else
				{
					ParallelResult.FirstPoint = O1;
					ParallelResult.SecondPoint = O2 + W2 * D2;
				}
			}
			else
			{
				if (W2 <= 0.0)
				{
					ParallelResult.FirstPoint = O1;
					ParallelResult.SecondPoint = O2;
				}
				else
				{
					ParallelResult.FirstPoint = O1 + (-W1 * 0.5) * D1;
					ParallelResult.SecondPoint = O2 + (W2 * 0.5) * D2;
				}
			}
			return ParallelResult;
		};

		if (Denom <= 1e-7)
		{
			return ComputeParallelPoints();
		}

		double T1 = (Dot * W2 - W1) / Denom;
		double T2 = (W2 - Dot * W1) / Denom;

		// Considering if T1 or T2 is negative.
		if (T1 < 0.0 && T2 >= 0.0)
		{
			T1 = 0.0;
			T2 = FMath::Max(0.0, W2);
		}
		else if (T2 < 0.0 && T1 >= 0.0)
		{
			T2 = 0.0;
			T1 = FMath::Max(0.0, -W1);
		}
		else if (T1 < 0.0 && T2 < 0.0)
		{
			double BackupT1 = 0.0;
			double BackupT2 = 0.0;
			double BackupDist = FVector::Dist(O1, O2);
			T1 = BackupT1;
			T2 = BackupT2;

			BackupT1 = 0.0;
			BackupT2 = FMath::Max(0.0, W2);
			double Dist = FVector::Dist(O1 + BackupT1 * D1, O2 + BackupT2 * D2);
			if (Dist < BackupDist)
			{
				BackupDist = Dist;
				T1 = BackupT1;
				T2 = BackupT2;
			}

			BackupT1 = FMath::Max(0.0, -W1);
			BackupT2 = 0.0;
			Dist = FVector::Dist(O1 + BackupT1 * D1, O2 + BackupT2 * D2);
			if (Dist < BackupDist)
			{
				T1 = BackupT1;
				T2 = BackupT2;
			}
		}
		
		Result.FirstPoint = O1 + T1 * D1;
		Result.SecondPoint = O2 + T2 * D2;

		// Smoothly cross-fade near exact collinearity [1e-7, 1e-4] so rays crossing 0/180 deg never pop.
		if (Denom < 1e-4)
		{
			const FComposableCameraNearestPointsOnRaysResult ParallelResult = ComputeParallelPoints();
			const double Alpha = FMath::Clamp((Denom - 1e-7) / (1e-4 - 1e-7), 0.0, 1.0);
			Result.FirstPoint = FMath::Lerp(ParallelResult.FirstPoint, Result.FirstPoint, Alpha);
			Result.SecondPoint = FMath::Lerp(ParallelResult.SecondPoint, Result.SecondPoint, Alpha);
		}
		
		return Result;
	}

	// Origin of the ray.
	FVector Origin;

	// Direction of the ray.
	FVector Direction;

	// Minimum distance from the origin along direction.
	float MinimumDistance;
};

/**
 * Cylindrical transition.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraCylindricalTransition : public UComposableCameraTransitionBase
{
	GENERATED_BODY()

public:
	virtual bool HasNativeTransitionEvaluator() const override { return GetClass() == StaticClass(); }
	virtual TSharedPtr<FComposableCameraTransitionEvaluator> BuildTransitionEvaluator(
		UObject* ContextOwner = nullptr,
		AComposableCameraPlayerCameraManager* OwningPCM = nullptr,
		bool bCloneLegacyUObject = true) const override;

	virtual FComposableCameraPose OnEvaluate_Implementation(float DeltaTime, const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose) override;

	// Cylindrical uses SmootherStep on its timing axis (the arc path
	// blend). The spatial curve is separate (see DrawTransitionDebug).
	virtual float GetBlendWeightAt(float NormalizedTime) const override;

#if !UE_BUILD_SHIPPING
	// Gated on `CCS.Debug.Viewport.Transitions.Cylindrical`. Standard
	// source/target/progress markers in aqua accent. The curved path is
	// not explicitly polylined. Users can read the curvature off the
	// progress sphere's deviation from the white lerp baseline.
	virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

public:
	// Maintaining a minimum distance from origin along the camera's looking direction.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	float MinimumDistanceFromOrigin { 10.f };

	// Whether to lock the camera's rotation to the pivot.
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	bool bLockToPivot { true };
};
