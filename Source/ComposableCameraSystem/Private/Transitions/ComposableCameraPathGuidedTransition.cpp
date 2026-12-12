// Copyright 2026 Sulley. All Rights Reserved.

#include "Transitions/ComposableCameraPathGuidedTransition.h"
#include "Transitions/ComposableCameraInertializedTransition.h"
#include "Transitions/ComposableCameraTransitionEvaluator.h"
#include "CameraRig_Rail.h"
#include "ComposableCameraSystemModule.h"
#include "Components/SplineComponent.h"
#include "Curves/CurveFloat.h"
#include "Kismet/KismetMathLibrary.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"
#include "SceneManagement.h"   // SDPG_Foreground

namespace
{
	static TAutoConsoleVariable<int32> CVarShowPathGuidedTransitionGizmo(
		TEXT("CCS.Debug.Viewport.Transitions.PathGuided"),
		0,
		TEXT("Show PathGuidedTransition gizmo:\n")
		TEXT("  - Standard source/target/progress triplet in coral accent.\n")
		TEXT("  - The rail spline the camera travels along, sampled as a\n")
		TEXT("    32-segment polyline. For Type=Inertialized this is the\n")
		TEXT("    authored RailActor's spline; for Type=Auto it is the\n")
		TEXT("    internally-generated spline that blends into / out of the\n")
		TEXT("    rail at the source/target positions.\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Gizmo disappears when the transition finishes."),
		ECVF_Default);
}
#endif

namespace
{
	bool ResolveAndValidateRailActor(
		const TSoftObjectPtr<ACameraRig_Rail>& RailActorPtr,
		TObjectPtr<ACameraRig_Rail>& OutRail)
	{
		if (RailActorPtr.IsNull())
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("PathGuidedTransition: RailActor is unset. Transition will hard-cut to target."));
			OutRail = nullptr;
			return false;
		}

		ACameraRig_Rail* LoadedRail = RailActorPtr.Get();
		if (!LoadedRail)
		{
			LoadedRail = RailActorPtr.LoadSynchronous();
		}
		if (!IsValid(LoadedRail))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("PathGuidedTransition: RailActor '%s' failed to load. Transition will hard-cut to target."),
				*RailActorPtr.ToString());
			OutRail = nullptr;
			return false;
		}

		const USplineComponent* RailSpline = LoadedRail->GetRailSplineComponent();
		if (!IsValid(RailSpline))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("PathGuidedTransition: Rail '%s' has no spline component. Transition will hard-cut to target."),
				*LoadedRail->GetName());
			OutRail = nullptr;
			return false;
		}

		if (RailSpline->GetNumberOfSplinePoints() < 1)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("PathGuidedTransition: Rail '%s' spline has no points. Transition will hard-cut to target."),
				*LoadedRail->GetName());
			OutRail = nullptr;
			return false;
		}

		OutRail = LoadedRail;
		return true;
	}

	bool BuildPathGuidedInternalSpline(
		ACameraRig_Rail* Rail,
		const FVector& SourceWorldPosition,
		const FVector& TargetWorldPosition,
		FSplineCurves& OutSplineCurves,
		FTransform& OutSplineTransform)
	{
		const USplineComponent* SourceSpline = IsValid(Rail) ? Rail->GetRailSplineComponent() : nullptr;
		if (!IsValid(SourceSpline) || SourceSpline->GetNumberOfSplinePoints() < 1)
		{
			return false;
		}

		OutSplineTransform = SourceSpline->GetComponentTransform();
		TArray<FSplinePoint, TInlineAllocator<12>> Points;
		const int32 SourceCount = SourceSpline->GetNumberOfSplinePoints();
		Points.Reserve(SourceCount + 2);

		for (int32 i = 0; i < SourceCount; ++i)
		{
			Points.Add(SourceSpline->GetSplinePointAt(i, ESplineCoordinateSpace::Local));
		}

		FVector P0 = Points[0].Position;
		FVector D0 = Points[0].LeaveTangent.GetSafeNormal();
		FVector P1 = UKismetMathLibrary::InverseTransformLocation(OutSplineTransform, SourceWorldPosition);
		FVector D1 = (P0 - P1).GetSafeNormal();
		float L = (P0 - P1).Size();
		float C = L * FMath::Sqrt(FMath::Max(0.f, (1.f + D1.Dot(-D0)) / 2.f)) / 3.f;

		FSplinePoint FirstPoint;
		FirstPoint.Position = P1;
		FirstPoint.LeaveTangent = C * D1;
		FirstPoint.ArriveTangent = FirstPoint.LeaveTangent;
		FirstPoint.Type = ESplinePointType::CurveCustomTangent;
		Points.Insert(FirstPoint, 0);

		const int32 NumWithStart = Points.Num();
		P0 = Points[NumWithStart - 1].Position;
		D0 = Points[NumWithStart - 1].ArriveTangent.GetSafeNormal();
		P1 = UKismetMathLibrary::InverseTransformLocation(OutSplineTransform, TargetWorldPosition);
		D1 = (P1 - P0).GetSafeNormal();
		L = (P1 - P0).Size();
		C = L * FMath::Sqrt(FMath::Max(0.f, (1.f + D1.Dot(D0)) / 2.f)) / 3.f;

		FSplinePoint LastPoint;
		LastPoint.Position = P1;
		LastPoint.ArriveTangent = C * D1;
		LastPoint.LeaveTangent = LastPoint.ArriveTangent;
		LastPoint.Type = ESplinePointType::CurveCustomTangent;
		Points.Add(LastPoint);

		OutSplineCurves = FSplineCurves{};
		const int32 TotalPoints = Points.Num();
		OutSplineCurves.Position.Points.Reserve(TotalPoints);
		OutSplineCurves.Rotation.Points.Reserve(TotalPoints);
		OutSplineCurves.Scale.Points.Reserve(TotalPoints);

		for (int32 i = 0; i < TotalPoints; ++i)
		{
			const FSplinePoint& Pt = Points[i];
			const float Key = static_cast<float>(i);
			OutSplineCurves.Position.Points.Emplace(
				Key, Pt.Position, Pt.ArriveTangent, Pt.LeaveTangent,
				ConvertSplinePointTypeToInterpCurveMode(Pt.Type));
			OutSplineCurves.Rotation.Points.Emplace(
				Key, Pt.Rotation.Quaternion(), FQuat::Identity, FQuat::Identity, CIM_CurveAuto);
			OutSplineCurves.Scale.Points.Emplace(
				Key, Pt.Scale, FVector::ZeroVector, FVector::ZeroVector, CIM_CurveAuto);
		}

		OutSplineCurves.UpdateSpline(/*bClosedLoop=*/false);
		return true;
	}

	class FPathGuidedTransitionEvaluator final : public FComposableCameraTransitionEvaluator
	{
	public:
		FPathGuidedTransitionEvaluator(
			const UComposableCameraPathGuidedTransition* InTemplate,
			UObject* InContextOwner,
			AComposableCameraPlayerCameraManager* InOwningPCM)
			: FComposableCameraTransitionEvaluator(InTemplate, InContextOwner, InOwningPCM, UComposableCameraPathGuidedTransition::StaticClass())
			, Type(InTemplate ? InTemplate->Type : EComposableCameraPathGuidedTransitionType::Inertialized)
			, RailActor(InTemplate ? InTemplate->RailActor : TSoftObjectPtr<ACameraRig_Rail>())
			, GuideRange(InTemplate ? InTemplate->GuideRange : FVector2D(0.25, 0.75))
			, SplineMoveCurve(InTemplate ? InTemplate->SplineMoveCurve.Get() : nullptr)
			, EnterEvaluator(nullptr, InContextOwner, InOwningPCM)
			, ExitEvaluator(nullptr, InContextOwner, InOwningPCM)
		{
			if (InTemplate && InTemplate->DrivingTransition)
			{
				DrivingEvaluator = InTemplate->DrivingTransition->BuildTransitionEvaluator(
					InContextOwner, InOwningPCM, /*bCloneLegacyUObject=*/true);
			}
		}

		virtual TSharedPtr<FComposableCameraTransitionEvaluator> CloneEvaluator() const override
		{
			TSharedPtr<FPathGuidedTransitionEvaluator> Cloned = MakeEvaluator<FPathGuidedTransitionEvaluator>(*this);
			if (Cloned->DrivingEvaluator)
			{
				Cloned->DrivingEvaluator = Cloned->DrivingEvaluator->CloneEvaluator();
			}
			return Cloned;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			FComposableCameraTransitionEvaluator::AddReferencedObjects(Collector);
			Collector.AddReferencedObject(SplineMoveCurve);
			Collector.AddReferencedObject(Rail);
			CurrentInertializedRailPose.AddStructReferencedObjects(Collector);
			PreviousInertializedRailPose.AddStructReferencedObjects(Collector);
			EnterEvaluator.AddReferencedObjects(Collector);
			ExitEvaluator.AddReferencedObjects(Collector);
			if (DrivingEvaluator)
			{
				DrivingEvaluator->AddReferencedObjects(Collector);
			}
		}

		virtual float GetBlendWeightAt(float NormalizedTime) const override
		{
			return DrivingEvaluator
				? DrivingEvaluator->GetBlendWeightAt(NormalizedTime)
				: FMath::Clamp(NormalizedTime, 0.f, 1.f);
		}

#if !UE_BUILD_SHIPPING
		virtual void DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowPathGuidedTransitionGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
				&& !Draw.ShouldForceDrawAllTransitionGizmos())
			{
				return;
			}

			const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionPathGuided();
			DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

			constexpr int32 NumSamples = 32;
			if (Type == EComposableCameraPathGuidedTransitionType::Auto)
			{
				if (!bHasInternalSpline)
				{
					return;
				}
				const float SplineLength = InternalSplineCurves.GetSplineLength();
				if (SplineLength <= 0.f)
				{
					return;
				}
				auto EvalAutoWorldPos = [this](float Distance) -> FVector
				{
					const float Key = InternalSplineCurves.ReparamTable.Eval(Distance, 0.f);
					return InternalSplineTransform.TransformPosition(InternalSplineCurves.Position.Eval(Key, FVector::ZeroVector));
				};
				FVector PrevPoint = EvalAutoWorldPos(0.f);
				for (int32 i = 1; i <= NumSamples; ++i)
				{
					const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
					const FVector NextPoint = EvalAutoWorldPos(D);
					Draw.DrawLine(PrevPoint, NextPoint, AccentColor, /*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
					PrevPoint = NextPoint;
				}
				return;
			}

			const USplineComponent* SplineToDraw = IsValid(Rail) ? Rail->GetRailSplineComponent() : nullptr;
			if (!IsValid(SplineToDraw))
			{
				return;
			}
			const float SplineLength = SplineToDraw->GetSplineLength();
			if (SplineLength <= 0.f)
			{
				return;
			}
			FVector PrevPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World);
			for (int32 i = 1; i <= NumSamples; ++i)
			{
				const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
				const FVector NextPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(D, ESplineCoordinateSpace::World);
				Draw.DrawLine(PrevPoint, NextPoint, AccentColor, /*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
				PrevPoint = NextPoint;
			}
		}
#endif

	protected:
		virtual void OnBeginPlay(
			float /*DeltaTime*/,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose) override
		{
			if (DrivingEvaluator)
			{
				float EffectiveTransitionTime = TransitionTime;
				if (EffectiveTransitionTime <= 0.f && DrivingEvaluator->GetTransitionTime() > 0.f)
				{
					EffectiveTransitionTime = DrivingEvaluator->GetTransitionTime();
					SetTransitionTime(EffectiveTransitionTime);
					RemainingTime = EffectiveTransitionTime;
				}
				DrivingEvaluator->TransitionEnabled(InitParams, GetContextOwner(), GetOwningPlayerCameraManager());
				DrivingEvaluator->SetTransitionTime(EffectiveTransitionTime);
				DrivingEvaluator->ResetTransitionState();
			}

			if (!ResolveAndValidateRailActor(RailActor, Rail))
			{
				ResetEvaluatorState();
				return;
			}

			switch (Type)
			{
			case EComposableCameraPathGuidedTransitionType::Inertialized:
				{
					bInertializedRailReady = true;
					bHasSampledInertializedRail = false;
					InertializedElapsedTime = 0.f;
					CurrentInertializedRailPose = CurrentSourcePose;
					PreviousInertializedRailPose = CurrentSourcePose;

					const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
					EnterEvaluator.TransitionEnabled(InitParams, GetContextOwner(), GetOwningPlayerCameraManager());
					EnterEvaluator.SetTransitionTime(GuideStart * TransitionTime);
					EnterEvaluator.ResetTransitionState();

					ExitEvaluator.ResetTransitionState();
					bExitTransitionArmed = false;
					break;
				}
			case EComposableCameraPathGuidedTransitionType::Auto:
				{
					if (!BuildPathGuidedInternalSpline(
						Rail.Get(),
						InitParams.CurrentSourcePose.Position,
						CurrentTargetPose.Position,
						InternalSplineCurves,
						InternalSplineTransform))
					{
						UE_LOG(LogComposableCameraSystem, Warning,
							TEXT("PathGuidedTransition (Auto): BuildInternalSpline failed. Falling back to hard cut."));
						ResetEvaluatorState();
						break;
					}
					bHasInternalSpline = true;
					break;
				}
			}
		}

		virtual void OnEvaluate(
			float DeltaTime,
			const FComposableCameraPose& CurrentSourcePose,
			const FComposableCameraPose& CurrentTargetPose,
			FComposableCameraPose& OutPose) override
		{
			if (!DrivingEvaluator)
			{
				UE_LOG(LogComposableCameraSystem, Warning, TEXT("DrivingTransition is not valid in ComposableCameraPathGuidedTransition."));
				OutPose = CurrentTargetPose;
				return;
			}
			if (!IsValid(Rail))
			{
				UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineActor is not valid in ComposableCameraPathGuidedTransition."));
				OutPose = CurrentTargetPose;
				return;
			}

			const float TotalTransitionTime = GetTransitionTime();
			const float DurationPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
				: 1.f;

			DrivingEvaluator->EvaluateInto(DeltaTime, CurrentSourcePose, CurrentTargetPose, OutPose);
			Percentage = DrivingEvaluator->GetPercentage();

			switch (Type)
			{
			case EComposableCameraPathGuidedTransitionType::Inertialized:
				{
					if (!bInertializedRailReady)
					{
						OutPose = CurrentTargetPose;
						return;
					}
					const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
					const float GuideEnd = FMath::Clamp(static_cast<float>(FMath::Max(GuideRange.X, GuideRange.Y)), GuideStart, 1.f);
					const FComposableCameraPose& SplinePose = TickInertializedRailPose(DeltaTime);
					if (DurationPct < GuideStart)
					{
						FComposableCameraPose EnterPose;
						EnterEvaluator.EvaluateInto(DeltaTime, CurrentSourcePose, SplinePose, EnterPose);
						OutPose.Position = EnterPose.Position;
					}
					else if (DurationPct <= GuideEnd)
					{
						OutPose.Position = SplinePose.Position;
					}
					else
					{
						if (!bExitTransitionArmed)
						{
							FComposableCameraTransitionInitParams ExitInitParams;
							ExitInitParams.CurrentSourcePose = CurrentInertializedRailPose;
							ExitInitParams.PreviousSourcePose = PreviousInertializedRailPose;
							ExitInitParams.DeltaTime = DeltaTime;
							ExitEvaluator.TransitionEnabled(ExitInitParams, GetContextOwner(), GetOwningPlayerCameraManager());
							ExitEvaluator.SetTransitionTime(GetTransitionTime() * FMath::Max(0.f, 1.f - GuideEnd));
							ExitEvaluator.ResetTransitionState();
							bExitTransitionArmed = true;
						}

						FComposableCameraPose ExitPose;
						ExitEvaluator.EvaluateInto(DeltaTime, SplinePose, CurrentTargetPose, ExitPose);
						OutPose.Position = ExitPose.Position;
					}
					break;
				}
			case EComposableCameraPathGuidedTransitionType::Auto:
				{
					if (!bHasInternalSpline)
					{
						UE_LOG(LogComposableCameraSystem, Warning, TEXT("InternalSplineCurves is not valid in ComposableCameraPathGuidedTransition."));
						OutPose = CurrentTargetPose;
						return;
					}

					const float SplineLen = InternalSplineCurves.GetSplineLength();
					const float InputKey = InternalSplineCurves.ReparamTable.Eval(Percentage * SplineLen, 0.f);
					const FVector LocalPos = InternalSplineCurves.Position.Eval(InputKey, FVector::ZeroVector);
					OutPose.Position = InternalSplineTransform.TransformPosition(LocalPos);
					break;
				}
			}
		}

		virtual void OnTransitionFinished() override
		{
			ResetEvaluatorState();
		}

		virtual void OnTransitionRetired() override
		{
			ResetEvaluatorState();
			if (DrivingEvaluator)
			{
				DrivingEvaluator->Retire();
			}
		}

	private:
		void ResetEvaluatorState()
		{
			Rail = nullptr;
			bInertializedRailReady = false;
			bHasSampledInertializedRail = false;
			InertializedElapsedTime = 0.f;
			CurrentInertializedRailPose = FComposableCameraPose{};
			PreviousInertializedRailPose = FComposableCameraPose{};
			bHasInternalSpline = false;
			bExitTransitionArmed = false;
			InternalSplineCurves = FSplineCurves{};
		}

		const FComposableCameraPose& TickInertializedRailPose(float DeltaTime)
		{
			const USplineComponent* RailSpline = IsValid(Rail) ? Rail->GetRailSplineComponent() : nullptr;
			if (!IsValid(RailSpline))
			{
				return CurrentInertializedRailPose;
			}

			const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
			if (bHasSampledInertializedRail)
			{
				InertializedElapsedTime += SafeDeltaTime;
			}

			const float TotalDuration = GetTransitionTime();
			const float NormalizedTime = (TotalDuration > UE_KINDA_SMALL_NUMBER)
				? FMath::Clamp(InertializedElapsedTime / TotalDuration, 0.f, 1.f)
				: 1.f;
			const float NormalizedDist = SplineMoveCurve
				? FMath::Clamp(SplineMoveCurve->GetFloatValue(NormalizedTime), 0.f, 1.f)
				: NormalizedTime;

			const float SplineLen = RailSpline->GetSplineLength();
			FComposableCameraPose SampledPose = CurrentInertializedRailPose;
			SampledPose.Position = RailSpline->GetLocationAtDistanceAlongSpline(
				NormalizedDist * SplineLen, ESplineCoordinateSpace::World);

			PreviousInertializedRailPose = bHasSampledInertializedRail ? CurrentInertializedRailPose : SampledPose;
			CurrentInertializedRailPose = SampledPose;
			bHasSampledInertializedRail = true;
			return CurrentInertializedRailPose;
		}

		TSharedPtr<FComposableCameraTransitionEvaluator> DrivingEvaluator;
		EComposableCameraPathGuidedTransitionType Type;
		TSoftObjectPtr<ACameraRig_Rail> RailActor;
		FVector2D GuideRange;
		TObjectPtr<UCurveFloat> SplineMoveCurve = nullptr;
		TObjectPtr<ACameraRig_Rail> Rail = nullptr;

		FComposableCameraInertializedTransitionEvaluator EnterEvaluator;
		FComposableCameraInertializedTransitionEvaluator ExitEvaluator;

		FComposableCameraPose CurrentInertializedRailPose;
		FComposableCameraPose PreviousInertializedRailPose;
		float InertializedElapsedTime = 0.f;
		bool bInertializedRailReady = false;
		bool bHasSampledInertializedRail = false;
		bool bExitTransitionArmed = false;

		FSplineCurves InternalSplineCurves;
		FTransform InternalSplineTransform = FTransform::Identity;
		bool bHasInternalSpline = false;
	};
}

TSharedPtr<FComposableCameraTransitionEvaluator> UComposableCameraPathGuidedTransition::BuildTransitionEvaluator(
	UObject* ContextOwner,
	AComposableCameraPlayerCameraManager* OwningPCM,
	bool bCloneLegacyUObject) const
{
	if (!HasNativeTransitionEvaluator())
	{
		return Super::BuildTransitionEvaluator(ContextOwner, OwningPCM, bCloneLegacyUObject);
	}
	return FComposableCameraTransitionEvaluator::MakeEvaluator<FPathGuidedTransitionEvaluator>(this, ContextOwner, OwningPCM);
}

bool UComposableCameraPathGuidedTransition::ResolveAndValidateRail()
{
	return ResolveAndValidateRailActor(RailActor, Rail);
}

void UComposableCameraPathGuidedTransition::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraPathGuidedTransition* This = CastChecked<UComposableCameraPathGuidedTransition>(InThis);
	This->CurrentInertializedRailPose.AddStructReferencedObjects(Collector);
	This->PreviousInertializedRailPose.AddStructReferencedObjects(Collector);
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraPathGuidedTransition::ResetEvaluatorState()
{
	Rail = nullptr;
	bInertializedRailReady = false;
	bHasSampledInertializedRail = false;
	InertializedElapsedTime = 0.f;
	CurrentInertializedRailPose = FComposableCameraPose{};
	PreviousInertializedRailPose = FComposableCameraPose{};
	bHasInternalSpline = false;
	bExitTransitionArmed = false;
	InternalSplineCurves = FSplineCurves{};
}

void UComposableCameraPathGuidedTransition::OnTransitionRetired()
{
	ResetEvaluatorState();
	Super::OnTransitionRetired();
}

void UComposableCameraPathGuidedTransition::BeginDestroy()
{
	bInertializedRailReady = false;
	bHasInternalSpline = false;
	Super::BeginDestroy();
}

FComposableCameraPose UComposableCameraPathGuidedTransition::TickInertializedRailPose(float DeltaTime)
{
	const USplineComponent* RailSpline = IsValid(Rail) ? Rail->GetRailSplineComponent() : nullptr;
	if (!IsValid(RailSpline))
	{
		return CurrentInertializedRailPose;
	}

	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(0.f, DeltaTime) : 0.f;
	if (bHasSampledInertializedRail)
	{
		InertializedElapsedTime += SafeDeltaTime;
	}

	const float TotalDuration = GetTransitionTime();
	const float NormalizedTime = (TotalDuration > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp(InertializedElapsedTime / TotalDuration, 0.f, 1.f)
		: 1.f;
	const float NormalizedDist = SplineMoveCurve
		? FMath::Clamp(SplineMoveCurve->GetFloatValue(NormalizedTime), 0.f, 1.f)
		: NormalizedTime;

	const float SplineLen = RailSpline->GetSplineLength();
	FComposableCameraPose SampledPose = CurrentInertializedRailPose;
	SampledPose.Position = RailSpline->GetLocationAtDistanceAlongSpline(NormalizedDist * SplineLen, ESplineCoordinateSpace::World);

	PreviousInertializedRailPose = bHasSampledInertializedRail ? CurrentInertializedRailPose : SampledPose;
	CurrentInertializedRailPose = SampledPose;
	bHasSampledInertializedRail = true;
	return CurrentInertializedRailPose;
}

void UComposableCameraPathGuidedTransition::OnBeginPlay_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose,
	const FComposableCameraPose& CurrentTargetPose)
{
	if (DrivingTransition)
	{
		float EffectiveTransitionTime = TransitionTime;
		if (EffectiveTransitionTime <= 0.f && DrivingTransition->GetTransitionTime() > 0.f)
		{
			EffectiveTransitionTime = DrivingTransition->GetTransitionTime();
			SetTransitionTime(EffectiveTransitionTime);
			RemainingTime = EffectiveTransitionTime;
		}
		DrivingTransition->TransitionEnabled(InitParams);
		DrivingTransition->SetTransitionTime(EffectiveTransitionTime);
		DrivingTransition->ResetTransitionState();
	}

	if (!ResolveAndValidateRail())
	{
		return;
	}

	TWeakObjectPtr<UComposableCameraPathGuidedTransition> WeakSelf(this);
	OnTransitionFinishesDelegate.AddLambda([WeakSelf]()
	{
		if (UComposableCameraPathGuidedTransition* Self = WeakSelf.Get())
		{
			Self->ResetEvaluatorState();
		}
	});

	switch (Type)
	{
	case EComposableCameraPathGuidedTransitionType::Inertialized:
		{
			bInertializedRailReady = true;
			bHasSampledInertializedRail = false;
			InertializedElapsedTime = 0.f;
			CurrentInertializedRailPose = CurrentSourcePose;
			PreviousInertializedRailPose = CurrentSourcePose;

			if (!EnterTransition)
			{
				EnterTransition = NewObject<UComposableCameraInertializedTransition>(this, UComposableCameraInertializedTransition::StaticClass());
			}
			if (!EnterTransition)
			{
				ResetEvaluatorState();
				break;
			}
			const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
			FComposableCameraTransitionInitParams EnterInitParams = InitParams;
			EnterTransition->TransitionEnabled(EnterInitParams);
			EnterTransition->SetTransitionTime(GuideStart * TransitionTime);
			EnterTransition->ResetTransitionState();

			if (!ExitTransition)
			{
				ExitTransition = NewObject<UComposableCameraInertializedTransition>(this, UComposableCameraInertializedTransition::StaticClass());
			}
			bExitTransitionArmed = false;
			break;
		}
	case EComposableCameraPathGuidedTransitionType::Auto:
		{
			if (!BuildInternalSpline(CurrentTargetPose))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("PathGuidedTransition (Auto): BuildInternalSpline failed. Falling back to hard cut."));
				ResetEvaluatorState();
			}
			break;
		}
	}
}

FComposableCameraPose UComposableCameraPathGuidedTransition::OnEvaluate_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentSourcePose, const FComposableCameraPose& CurrentTargetPose)
{
	if (!DrivingTransition)
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("DrivingTransition is not valid in ComposableCameraPathGuidedTransition."));
		return CurrentTargetPose;
	}
	if (!IsValid(Rail))
	{
		UE_LOG(LogComposableCameraSystem, Warning, TEXT("SplineActor is not valid in ComposableCameraPathGuidedTransition."));
		return CurrentTargetPose;
	}

	const float TotalTransitionTime = GetTransitionTime();
	const float DurationPct = (TotalTransitionTime > UE_KINDA_SMALL_NUMBER)
		? FMath::Clamp((TotalTransitionTime - GetRemainingTime()) / TotalTransitionTime, 0.f, 1.f)
		: 1.f;

	FComposableCameraPose BasePose = DrivingTransition->Evaluate(DeltaTime, CurrentSourcePose, CurrentTargetPose);
	FComposableCameraPose ResultPose = BasePose;
	Percentage = DrivingTransition->GetPercentage();

	switch (Type)
	{
	case EComposableCameraPathGuidedTransitionType::Inertialized:
		{
			if (!bInertializedRailReady)
			{
				return CurrentTargetPose;
			}
			const float GuideStart = FMath::Clamp(static_cast<float>(FMath::Min(GuideRange.X, GuideRange.Y)), 0.f, 1.f);
			const float GuideEnd = FMath::Clamp(static_cast<float>(FMath::Max(GuideRange.X, GuideRange.Y)), GuideStart, 1.f);
			FComposableCameraPose SplinePose = TickInertializedRailPose(DeltaTime);
			if (DurationPct < GuideStart)
			{
				FComposableCameraPose EnterPose = EnterTransition
					? EnterTransition->Evaluate(DeltaTime, CurrentSourcePose, SplinePose)
					: SplinePose;
				ResultPose.Position = EnterPose.Position;
			}
			else if (DurationPct <= GuideEnd)
			{
				ResultPose.Position = SplinePose.Position;
			}
			else
			{
				if (!ExitTransition)
				{
					ResultPose.Position = FMath::Lerp(
						SplinePose.Position,
						CurrentTargetPose.Position,
						(1.f - GuideEnd > UE_KINDA_SMALL_NUMBER) ? FMath::Clamp((DurationPct - GuideEnd) / (1.f - GuideEnd), 0.f, 1.f) : 1.f);
					break;
				}
				if (!bExitTransitionArmed)
				{
					FComposableCameraTransitionInitParams ExitInitParams;
					ExitInitParams.CurrentSourcePose = CurrentInertializedRailPose;
					ExitInitParams.PreviousSourcePose = PreviousInertializedRailPose;
					ExitInitParams.DeltaTime = DeltaTime;
					ExitTransition->TransitionEnabled(ExitInitParams);
					ExitTransition->SetTransitionTime(GetTransitionTime() * FMath::Max(0.f, 1.f - GuideEnd));
					ExitTransition->ResetTransitionState();
					bExitTransitionArmed = true;
				}

				FComposableCameraPose ExitPose = ExitTransition->Evaluate(DeltaTime, SplinePose, CurrentTargetPose);
				ResultPose.Position = ExitPose.Position;
			}
			break;
		}
	case EComposableCameraPathGuidedTransitionType::Auto:
		{
			if (!bHasInternalSpline)
			{
				UE_LOG(LogComposableCameraSystem, Warning, TEXT("InternalSplineCurves is not valid in ComposableCameraPathGuidedTransition."));
				return CurrentTargetPose;
			}

			const float SplineLen = InternalSplineCurves.GetSplineLength();
			const float InputKey = InternalSplineCurves.ReparamTable.Eval(Percentage * SplineLen, 0.f);
			const FVector LocalPos = InternalSplineCurves.Position.Eval(InputKey, FVector::ZeroVector);
			ResultPose.Position = InternalSplineTransform.TransformPosition(LocalPos);
			break;
		}
	}

	return ResultPose;
}

bool UComposableCameraPathGuidedTransition::BuildInternalSpline(const FComposableCameraPose& CurrentTargetPose)
{
	bHasInternalSpline = BuildPathGuidedInternalSpline(
		Rail.Get(),
		InitParams.CurrentSourcePose.Position,
		CurrentTargetPose.Position,
		InternalSplineCurves,
		InternalSplineTransform);
	return bHasInternalSpline;
}

float UComposableCameraPathGuidedTransition::GetBlendWeightAt(float NormalizedTime) const
{
	if (DrivingTransition)
	{
		return DrivingTransition->GetBlendWeightAt(NormalizedTime);
	}
	return FMath::Clamp(NormalizedTime, 0.f, 1.f);
}

void UComposableCameraPathGuidedTransition::CopyRuntimeStateTo(UComposableCameraTransitionBase* Target) const
{
	Super::CopyRuntimeStateTo(Target);
	auto* TypedTarget = Cast<UComposableCameraPathGuidedTransition>(Target);
	if (!TypedTarget)
	{
		return;
	}
	TypedTarget->CurrentInertializedRailPose = CurrentInertializedRailPose;
	TypedTarget->PreviousInertializedRailPose = PreviousInertializedRailPose;
	TypedTarget->InertializedElapsedTime = InertializedElapsedTime;
	TypedTarget->bInertializedRailReady = bInertializedRailReady;
	TypedTarget->bHasSampledInertializedRail = bHasSampledInertializedRail;
	TypedTarget->bExitTransitionArmed = bExitTransitionArmed;
	TypedTarget->InternalSplineCurves = InternalSplineCurves;
	TypedTarget->InternalSplineTransform = InternalSplineTransform;
	TypedTarget->bHasInternalSpline = bHasInternalSpline;
	if (DrivingTransition)
	{
		if (TypedTarget->DrivingTransition && TypedTarget->DrivingTransition != DrivingTransition)
		{
			DrivingTransition->CopyRuntimeStateTo(TypedTarget->DrivingTransition);
		}
		else
		{
			TypedTarget->DrivingTransition = DrivingTransition->CloneTransitionInstance(TypedTarget);
		}
	}
	if (EnterTransition)
	{
		TypedTarget->EnterTransition = Cast<UComposableCameraInertializedTransition>(
			EnterTransition->CloneTransitionInstance(TypedTarget));
	}
	if (ExitTransition)
	{
		TypedTarget->ExitTransition = Cast<UComposableCameraInertializedTransition>(
			ExitTransition->CloneTransitionInstance(TypedTarget));
	}
	if (!bFirstFrame && !bFinished && IsValid(Rail))
	{
		TWeakObjectPtr<UComposableCameraPathGuidedTransition> WeakTarget(TypedTarget);
		TypedTarget->OnTransitionFinishesDelegate.AddLambda([WeakTarget]()
		{
			if (UComposableCameraPathGuidedTransition* Self = WeakTarget.Get())
			{
				Self->ResetEvaluatorState();
			}
		});
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPathGuidedTransition::DrawTransitionDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowPathGuidedTransitionGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllTransitionGizmos()
		&& !Draw.ShouldForceDrawAllTransitionGizmos()) { return; }

	const FColor AccentColor = FComposableCameraViewportDebugColors::TransitionPathGuided();
	DrawStandardTransitionDebug(Draw, bViewerIsOutsideCamera, AccentColor);

	constexpr int32 NumSamples = 32;
	if (Type == EComposableCameraPathGuidedTransitionType::Auto)
	{
		if (!bHasInternalSpline)
		{
			return;
		}
		const float SplineLength = InternalSplineCurves.GetSplineLength();
		if (SplineLength <= 0.f)
		{
			return;
		}
		auto EvalAutoWorldPos = [this](float Distance) -> FVector
		{
			const float Key = InternalSplineCurves.ReparamTable.Eval(Distance, 0.f);
			return InternalSplineTransform.TransformPosition(InternalSplineCurves.Position.Eval(Key, FVector::ZeroVector));
		};
		FVector PrevPoint = EvalAutoWorldPos(0.f);
		for (int32 i = 1; i <= NumSamples; ++i)
		{
			const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
			const FVector NextPoint = EvalAutoWorldPos(D);
			Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
				/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
			PrevPoint = NextPoint;
		}
		return;
	}

	const USplineComponent* SplineToDraw = IsValid(Rail) ? Rail->GetRailSplineComponent() : nullptr;
	if (!IsValid(SplineToDraw))
	{
		return;
	}

	const float SplineLength = SplineToDraw->GetSplineLength();
	if (SplineLength <= 0.f)
	{
		return;
	}

	FVector PrevPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(0.f, ESplineCoordinateSpace::World);
	for (int32 i = 1; i <= NumSamples; ++i)
	{
		const float D = SplineLength * (static_cast<float>(i) / static_cast<float>(NumSamples));
		const FVector NextPoint = SplineToDraw->GetLocationAtDistanceAlongSpline(D, ESplineCoordinateSpace::World);
		Draw.DrawLine(PrevPoint, NextPoint, AccentColor,
			/*Thickness=*/1.f, /*DepthPriority=*/SDPG_Foreground);
		PrevPoint = NextPoint;
	}
}
#endif
