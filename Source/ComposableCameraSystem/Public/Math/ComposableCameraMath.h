// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Algo/MinElement.h"
#include "Kismet/KismetMathLibrary.h"

#include <array>
#include <type_traits>
#include <utility>

namespace ComposableCameraSystem
{
	inline float SmoothStep(float T)
	{
		return T * T * (3.f - 2.f * T);
	}

	inline float SmootherStep(float T)
	{
		return T * T * T * (T * (T * 6.f - 15.f) + 10.f);
	}

	inline double SimpleExpDamp(float DeltaTime, float DampTime, float Input)
	{
		if (DeltaTime <= 0.f)
		{
			return 0.f;
		}

		if (DampTime <= 0.f)
		{
			return Input;
		}

		float lnResidual = FMath::Loge(0.01);
		return Input * (1.0f - FMath::Exp(lnResidual * DeltaTime / DampTime));
	}

	inline double NormalizeYaw(double InYaw)
	{
		return FMath::UnwindDegrees(InYaw);
	}

	inline FVector4 NormalizeVector4(const FVector4& V, float Tolerance = UE_KINDA_SMALL_NUMBER)
	{
		float SquaredSum = V.X * V.X + V.Y * V.Y + V.Z * V.Z + V.W * V.W;
		
		if (SquaredSum > Tolerance)
		{
			const float Scale = FMath::InvSqrt(SquaredSum);
			return FVector4(V.X * Scale, V.Y * Scale, V.Z * Scale, V.W * Scale);
		}
		
		return V;
	}

	/** Apply Slerp to two normalized vectors. */
	inline FVector SlerpNormalized(const FVector& Start, const FVector& End, float Alpha)
	{
		float Dot = Start.Dot(End);
		float Theta = UKismetMathLibrary::DegAcos(Dot);
		
		if (FMath::IsNearlyEqual(FMath::Abs(Theta), 0.f, 1e-2))
		{
			return Start;
		}

		if (FMath::IsNearlyEqual(FMath::Abs(Theta), 180.f, 1e-2))
		{
			FVector UpAxis = UKismetMathLibrary::MakeRotFromX(Start).RotateVector(FVector::UpVector);
			return Start.RotateAngleAxis(Theta * Alpha, UpAxis);
		}
    
		float SinTheta = UKismetMathLibrary::DegSin(Theta);
		float StartRatio = UKismetMathLibrary::DegSin((1 - Alpha) * Theta) / SinTheta;
		float EndRatio = UKismetMathLibrary::DegSin(Alpha * Theta) / SinTheta;
    
		return StartRatio * Start + EndRatio * End;
	}

	/** Apply Slerp to two vectors, no normalization is needed. */
	inline FVector Slerp(const FVector& Start, const FVector& End, float Alpha)
	{
		const float StartMag = static_cast<float>(Start.Length());
		const float EndMag = static_cast<float>(End.Length());
		const float Mag = FMath::Lerp(StartMag, EndMag, Alpha);
		if (Mag <= UE_KINDA_SMALL_NUMBER)
		{
			return FVector::ZeroVector;
		}
		if (StartMag <= UE_KINDA_SMALL_NUMBER)
		{
			return End.GetSafeNormal() * Mag;
		}
		if (EndMag <= UE_KINDA_SMALL_NUMBER)
		{
			return Start.GetSafeNormal() * Mag;
		}

		const FVector StartDirection = Start / StartMag;
		const FVector EndDirection = End / EndMag;
		const FVector Direction = SlerpNormalized(StartDirection, EndDirection, Alpha);
		return Direction * Mag;
	}

	/**
	 * Closed-form solver for (Pitch X, Yaw Y) rotation (Roll = 0) such that
	 * the world-space ray `Direction` (from camera origin) projects onto the
	 * normalized screen coords `(ScreenX, ScreenY)` in [-0.5, 0.5]. Returns
	 * { Pitch, Yaw } in degrees, UE convention (positive pitch = up,
	 * positive yaw = right). Replaces the iterative Newton solver formerly
	 * duplicated inside ScreenSpacePivotNode and ScreenSpaceConstraintsNode.
	 *
	 * -- Derivation -------------------------------------------------------
	 *
	 * Camera basis under (Pitch X, Yaw Y, Roll 0), expressed in world frame:
	 *
	 *     F = ( cos X cos Y,  cos X sin Y,  sin X)        // forward (cam +X)
	 *     R = (-sin Y,        cos Y,        0    )        // right   (cam +Y)
	 *     U = (-sin X cos Y,. Sin X sin Y,  cos X)        // up      (cam +Z)
	 *
	 * Direction in camera space is Px = F*D, Py = R*D, Pz = U*D, with
	 * D = (A, B, C) = Direction.
	 *
	 * Screen mapping is Py / (2*m*Px) and Pz / (2*n*Px) where m = TanHalfHOR
	 * and n = TanHalfHOR / AspectRatio. Letting u = 2*ScreenX*m, v = 2*ScreenY*n,
	 * the constraint is
	 *
	 *     Py = u*Px,    Pz = v*Px                                   (?
	 *
	 * (? means(Px, Py, Pz) in(1, u, v). Geometrically: the pivot must lie on
	 * the ray from camera origin through the screen-plane point (1, u, v).
	 * The unit direction in camera space is therefore
	 *
	 *     d_cam = (1, u, v) / s,    s = in1 + u + v)
	 *
	 * The same physical ray in world frame is d_world = D / L, with L = -
	 * With R the camera-to-world rotation matrix (whose columns are F, R, U),
	 *
	 *     R * (1, u, v)- = K * (A, B, C)-        where K <=s / L
	 *
	 * Component-wise:
	 *
	 *     cos X cos Y - u sin Y - v sin X cos Y = K*A           (I)
	 *     cos X sin Y + u cos Y - v sin X sin Y = K*B           (II)
	 *     sin X            + v cos X            = K*C           (III)
	 *
	 * (III) contains only X. That is why the system decouples.
	 *
	 * Solve X.  By the harmonic identity
	 *     sin X + v cos X = in1+v) * sin(X + arctan v),
	 * (III) becomes
	 *     X = arcsin(K*C / in1+v)) - arctan v               --- (X)
	 * The other branch X =  - arcsin(...) - arctan v corresponds to a
	 * back-facing camera and is discarded.
	 *
	 * Solve Y.  With X known, let  = cos X - v sin X. (I)+(II) become a
	 * 2x2 linear system in (cos Y, sin Y):
	 *
	 *     [ . U] [cos Y]     [A]
	 *     [u   ] [sin Y] = K [B]
	 *
	 * Determinant  + u > 0 generically, Cramer gives a Y where K cancels:
	 *
	 *     Y = atan2(*B - u*A,  *A + u*B)                   --- (Y)
	 *
	 * Y is independent of --depends only on the direction of D.
	 *
	 * Consistency.  (X)+(III) automatically imply  + u = K(A + B),
	 * i.e. (cos Y, sin Y) lies on the unit circle. No extra check required
	 * in the regular regime.
	 *
	 * -- Edge cases -------------------------------------------------------
	 *
	 *   |T| > 1, T <=K*C / in1+v)
	 *       The pivot cannot be placed at (ScreenX, ScreenY) without
	 *       exceeding the FOV cone. Clamped to 1 so the pivot lands at the
	 *       closest reachable on-FOV pitch. EnsureWithinBoundsRotation
	 *       callers usually pre-clamp to a safe zone, so this hits only when
	 *       the pivot direction itself is outside the FOV.
	 *
	 *   A + B ->0    Direction parallel to world Z (gimbal lock). Yaw is
	 *       genuinely indeterminate at this configuration. A property of
	 *       the Pitch+Yaw parameterization, not of the algorithm. Returns
	 *       Yaw = 0 as the stable choice.
	 *
	 *   L <     Zero-length Direction (pivot at camera position). Returns
	 *       (0, 0); upstream code should guard before calling here.
	 */
	inline std::pair<float, float> SolveCameraRotationForScreenTarget(
		float TanHalfHOR,
		float AspectRatio,
		const FVector& Direction,
		float ScreenX,
		float ScreenY,
		float FallbackYaw = 0.f)
	{
		if (AspectRatio <= UE_KINDA_SMALL_NUMBER || TanHalfHOR <= UE_KINDA_SMALL_NUMBER)
		{
			return { 0.f, FallbackYaw };
		}

		// Math is done in double. Arcsin near 1 and atan2 near (0, 0) both
		// benefit from the extra precision; cost is negligible vs. the trig.
		const double TanHalfVOR = static_cast<double>(TanHalfHOR) / static_cast<double>(AspectRatio);
		const double u = 2.0 * ScreenX * TanHalfHOR;
		const double v = 2.0 * ScreenY * TanHalfVOR;
		const double s = FMath::Sqrt(1.0 + u * u + v * v);

		const double A = Direction.X;
		const double B = Direction.Y;
		const double C = Direction.Z;
		const double L = FMath::Sqrt(A * A + B * B + C * C);

		if (L < UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			return { 0.f, FallbackYaw };
		}

		const double K = s / L;

		// Solve X (Pitch) from equation (III).
		const double SqrtOnePlusVSq = FMath::Sqrt(1.0 + v * v);
		// T saturates at 1 when the pivot is outside the FOV cone; clamp
		// so arcsin stays in its real domain. Result is the closest in-FOV
		// pitch.
		const double T = FMath::Clamp((K * C) / SqrtOnePlusVSq, -1.0, 1.0);
		const double X = FMath::Asin(T) - FMath::Atan(v);

		// Solve Y (Yaw) from equations (I) and (II).
		if (A * A + B * B < UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			// Direction parallel to world Z. Gimbal lock: preserve FallbackYaw.
			return { static_cast<float>(FMath::RadiansToDegrees(X)), FallbackYaw };
		}

		const double SinX = FMath::Sin(X);
		const double CosX = FMath::Cos(X);
		const double Alpha = CosX - v * SinX;
		// When ScreenX == 0 (u == 0) and vertical pitch saturates (T == +-1),
		// Alpha = Cos(+-pi/2 - Atan(v)) - v*Sin(+-pi/2 - Atan(v)) == 0 identically,
		// which would feed Atan2(0, 0) = 0 deg and whip Yaw to world North.
		// Fall back directly to the target's horizontal bearing Atan2(B, A).
		const double Y = (Alpha * Alpha + u * u < UE_DOUBLE_KINDA_SMALL_NUMBER)
			? FMath::Atan2(B, A)
			: FMath::Atan2(Alpha * B - u * A, Alpha * A + u * B);

		return { static_cast<float>(FMath::RadiansToDegrees(X)),
		         static_cast<float>(FMath::RadiansToDegrees(Y)) };
	}

	/**
	 * Forward projection: a world point ->normalized screen coords [-0.5, 0.5],
	 * matching the convention used by SafeZoneCenter on ScreenSpacePivotNode and
	 * Placement.ScreenPosition / Aim.ScreenPosition on the Shot data structs.
	 *
	 * Companion to SolveCameraRotationForScreenTarget (which goes the other
	 * direction). Both use the same projection model and the same screen-coord
	 * convention so callers can round-trip cleanly.
	 *
	 *   1. Transform WorldPoint into camera space:
	 *        P_cam = R?* (WorldPoint - CameraPos)
	 *      where R is the camera-to-world rotation. Px = depth (forward),
	 *      Py = right, Pz = up.
	 *
	 *   2. If Px <= 0, the point is behind the camera or on the near plane -
	 *      no valid screen projection. Returns false; OutScreenCoord left
	 *      unchanged.
	 *
	 *   3. Apply the perspective division using the screen-coord convention
	 *      (Py / (2m*Px), Pz / (2n*Px)) where m = tan(FOV_h/2),
	 *      n = m / AspectRatio.
	 *
	 * @param WorldPoint        Point to project.
	 * @param CameraPos         Camera world position.
	 * @param CameraRot         Camera world rotation (Pitch, Yaw, Roll allowed).
	 * @param TanHalfHOR        tan(FOV_horizontal / 2). Same input convention as
	 *                          SolveCameraRotationForScreenTarget.
	 * @param AspectRatio       Viewport aspect ratio (width / height).
	 * @param OutScreenCoord    Normalized screen coords in [-0.5, 0.5] when the
	 *                          point is on screen. But values OUTSIDE that range
	 *                          are returned for off-screen points (no clamping).
	 *                          The Composition Solver's micro-refinement pass
	 *                          uses the unclamped values as a gradient signal.
	 *
	 * @return  True iff the point is in front of the camera (Px > 0).
	 */
	inline bool ProjectWorldPointToScreen(
		const FVector& WorldPoint,
		const FVector& CameraPos,
		const FRotator& CameraRot,
		float TanHalfHOR,
		float AspectRatio,
		FVector2D& OutScreenCoord)
	{
		if (AspectRatio <= UE_KINDA_SMALL_NUMBER || TanHalfHOR <= UE_KINDA_SMALL_NUMBER)
		{
			return false;
		}
		const FVector PCam = CameraRot.UnrotateVector(WorldPoint - CameraPos);
		if (PCam.X <= UE_KINDA_SMALL_NUMBER)
		{
			return false;
		}

		const float TanHalfVOR = TanHalfHOR / AspectRatio;
		OutScreenCoord.X = PCam.Y / (2.f * TanHalfHOR * PCam.X);
		OutScreenCoord.Y = PCam.Z / (2.f * TanHalfVOR * PCam.X);
		return true;
	}

	/** Power iteration to find dominant eigenvector of symmetric 4x4 quaternion covariance matrix. */
	inline FVector4 FindEigenVectorByPowerIteration(const FMatrix& M, const FVector4& V, const int Steps, const float Epsilon = UE_SMALL_NUMBER)
	{
		auto SafeLengthSq4 = [](const FVector4& Vec) -> double
		{
			return static_cast<double>(Vec.X) * Vec.X
				+ static_cast<double>(Vec.Y) * Vec.Y
				+ static_cast<double>(Vec.Z) * Vec.Z
				+ static_cast<double>(Vec.W) * Vec.W;
		};

		FVector4 EigenVector = (SafeLengthSq4(V) > 1e-12)
			? NormalizeVector4(V)
			: FVector4(0.0, 0.0, 0.0, 1.0);

		// A previous frame's seed can be a nonzero *minor* eigenvector when opposite
		// cameras swap weights. Power iteration alone would stay on it forever.
		const double Trace = M.M[0][0] + M.M[1][1] + M.M[2][2] + M.M[3][3];
		if (Trace <= 0.0)
		{
			return FVector4(0.0, 0.0, 0.0, 1.0);
		}
		const double SeedLengthSq = SafeLengthSq4(EigenVector);
		double EigenValue = Dot4(EigenVector, M.TransformFVector4(EigenVector)) / SeedLengthSq;
		// For a positive semidefinite covariance, no orthogonal direction can beat
		// a seed carrying more than half of the trace. Keep ties on the old path.
		if (2.0 * EigenValue <= Trace)
		{
			// Squaring advances all four basis directions together without changing
			// the eigenvectors. Normalize by trace to keep close races well scaled.
			// A single covariance row can mix the winner with weaker directions.
			FMatrix Power = M * (1.0 / Trace);
			for (int32 Step = 0; Step < Steps; ++Step)
			{
				FMatrix Next = Power * Power;
				Next *= 1.0 / (Next.M[0][0] + Next.M[1][1] + Next.M[2][2] + Next.M[3][3]);
				if (Next.Equals(Power, 1.e-12))
				{
					break;
				}
				Power = Next;
				if (2.0 * Dot4(EigenVector, Power.TransformFVector4(EigenVector)) > SeedLengthSq)
				{
					break;
				}
			}
			int32 Best = 0;
			for (int32 Axis = 1; Axis < 4; ++Axis)
			{
				if (Power.M[Axis][Axis] > Power.M[Best][Best]) Best = Axis;
			}
			const FVector4 Row(Power.M[Best][0], Power.M[Best][1], Power.M[Best][2], Power.M[Best][3]);
			const double LengthSq = SafeLengthSq4(Row);
			const double Score = Dot4(Row, M.TransformFVector4(Row)) / LengthSq;
			if (Score > EigenValue + Epsilon)
			{
				EigenValue = Score;
				EigenVector = Row / FMath::Sqrt(LengthSq);
			}
		}

		for (int i = 0; i < Steps; ++i)
		{
			const FVector4 Mul = M.TransformFVector4(EigenVector);
			if (SafeLengthSq4(Mul) <= 1e-12)
			{
				break;
			}
			FVector4 NewEigenVector = NormalizeVector4(Mul);
			if (Dot4(NewEigenVector, EigenVector) < 0.0f)
			{
				NewEigenVector = -NewEigenVector;
			}
			const double NewEigenValue = Dot4(NewEigenVector, M.TransformFVector4(NewEigenVector));

			if (FMath::Abs(EigenValue - NewEigenValue) < static_cast<double>(Epsilon)
				&& (1.0 - FMath::Abs(static_cast<double>(Dot4(NewEigenVector, EigenVector)))) < static_cast<double>(Epsilon))
			{
				EigenVector = NewEigenVector;
				break;
			}

			EigenVector = NewEigenVector;
			EigenValue = NewEigenValue;
		}

		EigenVector = NormalizeVector4(EigenVector);
		if (SafeLengthSq4(V) > 1e-12 && Dot4(EigenVector, V) < 0.0f)
		{
			EigenVector = -EigenVector;
		}
		return EigenVector;
	}

	inline std::pair<FRotator, FVector4> MatrixInterpRotation(const TArray<FRotator>& Rotations, const TArray<float>& Weights, FVector4 InitialEigenVector = FVector4{ 0, 0, 0, 1})
	{
		// Must initialize as all-zeros
		FMatrix Accumulated = FMatrix(
			FPlane(0, 0, 0, 0),
			FPlane(0, 0, 0, 0),
			FPlane(0, 0, 0, 0),
			FPlane(0, 0, 0, 0)
		);

		for (int i = 0; i < Rotations.Num(); ++i)
		{
			FQuat Q = Rotations[i].Quaternion();

			FMatrix M = FMatrix(
				FPlane(Q.X * Q.X, Q.X * Q.Y, Q.X * Q.Z, Q.X * Q.W),
				FPlane(Q.Y * Q.X, Q.Y * Q.Y, Q.Y * Q.Z, Q.Y * Q.W),
				FPlane(Q.Z * Q.X, Q.Z * Q.Y, Q.Z * Q.Z, Q.Z * Q.W),
				FPlane(Q.W * Q.X, Q.W * Q.Y, Q.W * Q.Z, Q.W * Q.W)
			);

			Accumulated += M * Weights[i];
		}

		const double SeedLenSq = static_cast<double>(InitialEigenVector.X) * InitialEigenVector.X
			+ static_cast<double>(InitialEigenVector.Y) * InitialEigenVector.Y
			+ static_cast<double>(InitialEigenVector.Z) * InitialEigenVector.Z
			+ static_cast<double>(InitialEigenVector.W) * InitialEigenVector.W;
		InitialEigenVector = (SeedLenSq > 1e-12)
			? NormalizeVector4(InitialEigenVector)
			: FVector4(0.0, 0.0, 0.0, 1.0);
		FVector4 V = FindEigenVectorByPowerIteration(Accumulated, InitialEigenVector, 64);

		FQuat Q = FQuat(V.X, V.Y, V.Z, V.W);
		Q.Normalize();

		return { Q.Rotator(), V };
	}

	inline FRotator CircularInterpRotation(const TArray<FRotator>& Rotations, const TArray<float>& Weights, float Epsilon)
	{
		float SumSinYaw = 0.f, SumCosYaw = 0.f;
		float SumSinPitch = 0.f, SumCosPitch = 0.f;
		float SumSinRoll = 0.f, SumCosRoll = 0.f;

		for (int i = 0; i < Rotations.Num(); ++i)
		{
			FRotator Q = Rotations[i];
		
			SumSinYaw   += Weights[i] * UKismetMathLibrary::DegSin(Q.Yaw);
			SumCosYaw   += Weights[i] * UKismetMathLibrary::DegCos(Q.Yaw);
			SumSinPitch += Weights[i] * UKismetMathLibrary::DegSin(Q.Pitch);
			SumCosPitch += Weights[i] * UKismetMathLibrary::DegCos(Q.Pitch);
			SumSinRoll  += Weights[i] * UKismetMathLibrary::DegSin(Q.Roll);
			SumCosRoll  += Weights[i] * UKismetMathLibrary::DegCos(Q.Roll);
		}

		return FRotator(
			FMath::RadiansToDegrees(UKismetMathLibrary::Atan2(SumSinPitch, SumCosPitch + Epsilon)),
			FMath::RadiansToDegrees(UKismetMathLibrary::Atan2(SumSinYaw, SumCosYaw + Epsilon)),
			FMath::RadiansToDegrees(UKismetMathLibrary::Atan2(SumSinRoll, SumCosRoll + Epsilon))
		);
	}

	inline FRotator QuaternionInterpRotation(const TArray<FRotator>& Rotations, const TArray<float>& Weights)
	{
		FQuat R {0, 0, 0, 0};

		for (int i = 0; i < Rotations.Num(); ++i)
		{
			FQuat Q = Rotations[i].Quaternion();

			if (UKismetMathLibrary::Vector4_DotProduct(FVector4(R.W, R.X, R.Y, R.Z), FVector4(Q.W, Q.X, Q.Y, Q.Z)) >= 0)
			{
				R += Weights[i] * Q;
			}
			else
			{
				R -= Weights[i] * Q;
			}
		}

		return R.GetNormalized().Rotator();
	}

	inline FRotator AngleInterpRotation(const TArray<FRotator>& Rotations, const TArray<float>& Weights)
	{
		// No contributions (empty arrays or all zero weights) resolve to zero rotation.
		FRotator AccumulatedRotation = FRotator::ZeroRotator;
		float TotalWeight = 0.0f;
		bool bHasSeed = false;

		const int32 Count = FMath::Min(Rotations.Num(), Weights.Num());
		for (int32 i = 0; i < Count; ++i)
		{
			const float Weight = Weights[i];
			if (!FMath::IsFinite(Weight) || Weight == 0.f)
			{
				continue;
			}

			const FRotator NormalizedSample(
				FRotator::NormalizeAxis(Rotations[i].Pitch),
				FRotator::NormalizeAxis(Rotations[i].Yaw),
				FRotator::NormalizeAxis(Rotations[i].Roll));

			TotalWeight += Weight;
			if (!bHasSeed)
			{
				AccumulatedRotation = NormalizedSample;
				bHasSeed = true;
				continue;
			}
			if (FMath::Abs(TotalWeight) <= UE_KINDA_SMALL_NUMBER)
			{
				continue;
			}

			const float Alpha = Weight / TotalWeight;
			AccumulatedRotation.Pitch = FRotator::NormalizeAxis(
				AccumulatedRotation.Pitch + Alpha * FRotator::NormalizeAxis(NormalizedSample.Pitch - AccumulatedRotation.Pitch));
			AccumulatedRotation.Yaw = FRotator::NormalizeAxis(
				AccumulatedRotation.Yaw + Alpha * FRotator::NormalizeAxis(NormalizedSample.Yaw - AccumulatedRotation.Yaw));
			AccumulatedRotation.Roll = FRotator::NormalizeAxis(
				AccumulatedRotation.Roll + Alpha * FRotator::NormalizeAxis(NormalizedSample.Roll - AccumulatedRotation.Roll));
		}

		return AccumulatedRotation;
	}

	template<typename... Args>
		requires (std::is_floating_point_v<Args> && ...)
	inline float GetClosestAngleDegree(float InAngle, Args... Angles)
	{
		constexpr static uint32 AngleCount = sizeof...(Angles);
		std::array<float, AngleCount> AnglesArray = { Angles... };

		const float* TargetAnglePtr = Algo::MinElement(AnglesArray, [InAngle](const float& A, const float& B)
		{
			float DeltaA = FMath::Abs(FMath::FindDeltaAngleDegrees(InAngle, A));
			float DeltaB = FMath::Abs(FMath::FindDeltaAngleDegrees(InAngle, B));
			return DeltaA < DeltaB;
		});
		
		return *TargetAnglePtr;
	}
}
