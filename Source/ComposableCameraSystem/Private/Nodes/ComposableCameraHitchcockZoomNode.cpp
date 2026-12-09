// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraHitchcockZoomNode.h"

#include "Components/SkeletalMeshComponent.h"
#include "ComposableCameraSystemModule.h"
#include "Curves/CurveFloat.h"
#include "GameFramework/Actor.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowHitchcockZoomGizmo(
		TEXT("CCS.Debug.Viewport.HitchcockZoom"),
		0,
		TEXT("Show HitchcockZoomNode gizmo (purple spheres at target + camera, dolly axis line, and a current-FOV frustum on F8).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}
#endif

namespace
{
	// FOV is authored in degrees; clamp to a sane open range before passing
	// through tan/atan. tan(FOV/2) explodes as FOV approaches 180 deg, and near
	// 0 deg it underflows toward zero. Either extreme yields nonsense camera
	// distances (zero or infinity). 1 deg..179 deg is far wider than any real
	// cinematic use of the effect yet avoids the singularities.
	constexpr double MinSafeFOVDegrees = 1.0;
	constexpr double MaxSafeFOVDegrees = 179.0;

	// Distances below this floor are treated as unusable. The LockConstant
	// formula divides by sin/tan/2 at these distances and the derived FOV
	// shoots past MaxSafeFOV. Matches the "below this, there is no useful
	// DoF" floor at roughly a typical near plane.
	constexpr double MinSafeDistance = 1.0;
}

void UComposableCameraHitchcockZoomNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	ElapsedTime = 0.f;
	InitialDistance = 0.0;
	InitialFOVDegrees = 0.0;
	LockConstant = 0.0;
	bHasCapturedInitialState = false;
	bHasWarnedMissingPivot = false;
	bHasWarnedNearTarget = false;
	CachedSkeletalMesh.Reset();
	CachedPivotActor.Reset();
	CachedBoneName = NAME_None;
}

void UComposableCameraHitchcockZoomNode::OnTickNode_Implementation(
	float DeltaTime, const FComposableCameraPose& /*CurrentCameraPose*/, FComposableCameraPose& OutCameraPose)
{
#if !UE_BUILD_SHIPPING
	bDebugDrivenThisTick = false;
	DebugCameraPosition = OutCameraPose.Position;
	DebugCameraRotation = OutCameraPose.Rotation;
#endif

	if (!bEnable)
	{
		// Pass-through this tick; do NOT advance ElapsedTime. When the
		// user re-enables, the effect resumes from exactly where it
		// paused. Also do NOT clear bHasCapturedInitialState so a mid-
		// effect disable/enable doesn't recapture against a different
		// initial pose.
		return;
	}

	FVector TargetPoint;
	if (!ResolveTargetPoint(TargetPoint))
	{
		if (!bHasWarnedMissingPivot)
		{
			bHasWarnedMissingPivot = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("HitchcockZoomNode: resolved PivotActor is null on '%s'; pass-through this tick."),
				*GetNameSafe(this));
		}
		return;
	}
	bHasWarnedMissingPivot = false;

	const FVector UpstreamPos = OutCameraPose.Position;

	// --- First-tick capture ----------------------------------------------
	bool bJustCapturedThisTick = false;
	if (!bHasCapturedInitialState)
	{
		const double Dist = FVector::Distance(UpstreamPos, TargetPoint);
		if (Dist < MinSafeDistance)
		{
			if (!bHasWarnedNearTarget)
			{
				bHasWarnedNearTarget = true;
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("HitchcockZoomNode: camera is within %.2f units of the target on first tick; waiting for upstream to settle."),
					MinSafeDistance);
			}
			return;
		}
		bHasWarnedNearTarget = false;

		InitialDistance = Dist;

		const double BaselineFOV = (InitialFOVOverride > 0.f)
			? static_cast<double>(InitialFOVOverride)
			: OutCameraPose.GetEffectiveFieldOfView();
		InitialFOVDegrees = FMath::Clamp<double>(BaselineFOV, MinSafeFOVDegrees, MaxSafeFOVDegrees);

		const double HalfFOVRad = FMath::DegreesToRadians(InitialFOVDegrees * 0.5);
		LockConstant = InitialDistance * FMath::Tan(HalfFOVRad);
		bHasCapturedInitialState = true;
		bJustCapturedThisTick = true;
	}

	// --- NormalizedTime (Once-only, clamps at [0, 1]) --------------------
	if (!bJustCapturedThisTick)
	{
		ElapsedTime = FMath::Max(0.f, ElapsedTime + (FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));
	}
	const double NormalizedTime = Duration > UE_KINDA_SMALL_NUMBER
		? FMath::Clamp<double>(ElapsedTime / Duration, 0.0, 1.0)
		: 1.0;

	// --- Solve FOV + Distance from the chosen driver ---------------------
	double FOVDegrees = InitialFOVDegrees;
	double Distance = InitialDistance;

	switch (Driver)
	{
	case EComposableCameraHitchcockZoomDriver::FromFOVDelta:
		{
			const double FOVDelta = FOVDeltaCurve
				? static_cast<double>(FOVDeltaCurve->GetFloatValue(static_cast<float>(NormalizedTime)))
				: 0.0;
			FOVDegrees = FMath::Clamp(InitialFOVDegrees + FOVDelta, MinSafeFOVDegrees, MaxSafeFOVDegrees);

			// Solve Distance from the lock constant. tan is monotonic on
			// (0 deg, 180 deg); clamping FOV above guarantees denominator is
			// strictly positive and finite.
			const double HalfFOVRad = FMath::DegreesToRadians(FOVDegrees * 0.5);
			const double TanHalf = FMath::Tan(HalfFOVRad);
			Distance = LockConstant / FMath::Max<double>(TanHalf, UE_KINDA_SMALL_NUMBER);
		}
		break;

	case EComposableCameraHitchcockZoomDriver::FromDistanceDelta:
		{
			const double DistDelta = DistanceDeltaCurve
				? static_cast<double>(DistanceDeltaCurve->GetFloatValue(static_cast<float>(NormalizedTime)))
				: 0.0;
			Distance = FMath::Max(InitialDistance + DistDelta, MinSafeDistance);

			// Solve FOV. atan is well-defined for all positive arguments;
			// the Max on Distance above keeps the arg bounded.
			const double HalfFOVRad = FMath::Atan(LockConstant / Distance);
			FOVDegrees = FMath::Clamp(
				FMath::RadiansToDegrees(HalfFOVRad * 2.0),
				MinSafeFOVDegrees, MaxSafeFOVDegrees);
		}
		break;
	}

	// --- User-facing distance clamp (safety rail for pathological curves) ---
	if (bClampCameraDistance)
	{
		const double RawLo = FMath::IsFinite(CameraDistanceClamp.Min) ? static_cast<double>(CameraDistanceClamp.Min) : MinSafeDistance;
		const double RawHi = FMath::IsFinite(CameraDistanceClamp.Max) ? static_cast<double>(CameraDistanceClamp.Max) : RawLo;
		const double SafeLo = FMath::Max<double>(MinSafeDistance, FMath::Min(RawLo, RawHi));
		const double SafeHi = FMath::Max<double>(SafeLo, FMath::Max(RawLo, RawHi));
		const double Clamped = FMath::Clamp(Distance, SafeLo, SafeHi);

		if (!FMath::IsNearlyEqual(Clamped, Distance))
		{
			Distance = Clamped;
			const double HalfFOVRad = FMath::Atan(LockConstant / Distance);
			FOVDegrees = FMath::Clamp(
				FMath::RadiansToDegrees(HalfFOVRad * 2.0),
				MinSafeFOVDegrees, MaxSafeFOVDegrees);
		}
	}

	// --- Resolve direction and apply -------------------------------------
	// Direction is re-read from the upstream pose every tick so an upstream
	// LookAt / CameraOffset can still steer the view direction during the
	// effect. Hitchcock owns only the radial distance + FOV.
	FVector Direction = (UpstreamPos - TargetPoint).GetSafeNormal();
	if (Direction.IsNearlyZero())
	{
		// Degenerate: camera coincides with target. Fall back to the
		// camera's forward vector so we still produce a usable direction
		// instead of leaving the camera at the target's position.
		Direction = OutCameraPose.Rotation.Vector();
		if (Direction.IsNearlyZero())
		{
			Direction = FVector::ForwardVector;
		}
	}

	OutCameraPose.Position = TargetPoint + Direction * Distance;
	OutCameraPose.FieldOfView = static_cast<float>(FOVDegrees);
	// Clear FocalLength so the pose is in FOV-mode regardless of what any
	// upstream LensNode authored. FOV is authoritative during the effect.
	OutCameraPose.FocalLength = -1.f;

#if !UE_BUILD_SHIPPING
	DebugTargetPoint = TargetPoint;
	DebugCameraPosition = OutCameraPose.Position;
	DebugCameraRotation = OutCameraPose.Rotation;
	DebugCurrentFOV = FOVDegrees;
	bDebugDrivenThisTick = true;
#endif
}

bool UComposableCameraHitchcockZoomNode::ResolveTargetPoint(FVector& OutTargetPoint) const
{
	AActor* EffectivePivotActor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	if (!EffectivePivotActor)
	{
		return false;
	}

	if (bUseBoneForDetection && !BoneName.IsNone())
	{
		if (CachedPivotActor.Get() != EffectivePivotActor
			|| CachedBoneName != BoneName
			|| !CachedSkeletalMesh.IsValid())
		{
			CachedPivotActor = EffectivePivotActor;
			CachedBoneName = BoneName;
			CachedSkeletalMesh.Reset();

			TArray<USkeletalMeshComponent*, TInlineAllocator<4>> SkelComps;
			EffectivePivotActor->GetComponents<USkeletalMeshComponent>(SkelComps);
			for (USkeletalMeshComponent* Skel : SkelComps)
			{
				if (IsValid(Skel) && Skel->DoesSocketExist(BoneName))
				{
					CachedSkeletalMesh = Skel;
					break;
				}
			}
		}

		if (USkeletalMeshComponent* Skel = CachedSkeletalMesh.Get(); IsValid(Skel) && Skel->DoesSocketExist(BoneName))
		{
			OutTargetPoint = Skel->GetSocketLocation(BoneName);
			return true;
		}
		// Bone missing. Fall through to actor + Z offset.
	}

	OutTargetPoint = EffectivePivotActor->GetActorLocation() + FVector(0.f, 0.f, PivotZOffset);
	return true;
}

void UComposableCameraHitchcockZoomNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// PivotActor remains graph-exposed by default for explicit-actor workflows;
	// PivotActorSource is Details-only unless promoted per instance.

	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotActorSource";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_PivotActorSource", "Pivot Actor Source");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraActorInputSource>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType ? Pin.EnumType->GetNameStringByValue(static_cast<int64>(PivotActorSource)) : FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_PivotActorSource_Tip",
			"Selects whether the lock subject comes from the controller's controlled pawn or an explicit actor.");
		OutPins.Add(Pin);
	}

	// Input: PivotActor.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotActor";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_PivotActor", "Pivot Actor");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Actor;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = true;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_PivotActor_Tip",
			"Subject the effect locks on. Camera dollies along the camera-to-subject axis, FOV compensates to hold subject size.");
		OutPins.Add(Pin);
	}

	// Input: bUseBoneForDetection.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bUseBoneForDetection";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_UseBone", "Use Bone For Detection");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bUseBoneForDetection ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_UseBone_Tip",
			"When true, target point is sampled at BoneName on the pivot actor's skeletal mesh.");
		OutPins.Add(Pin);
	}

	// Input: BoneName.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "BoneName";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_BoneName", "Bone Name");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Name;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = BoneName.ToString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_BoneName_Tip",
			"Bone / socket name on the pivot actor's skeletal mesh.");
		OutPins.Add(Pin);
	}

	// Input: PivotZOffset.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "PivotZOffset";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_ZOffset", "Pivot Z Offset");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(PivotZOffset);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_ZOffset_Tip",
			"World-Z offset added to the actor location when bUseBoneForDetection is false.");
		OutPins.Add(Pin);
	}

	// Input: InitialFOVOverride.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "InitialFOVOverride";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_InitFOV", "Initial FOV Override");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(InitialFOVOverride);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_InitFOV_Tip",
			"Baseline FOV (degrees) for the effect. > 0 overrides whatever the upstream pose carried; -1 = use upstream.");
		OutPins.Add(Pin);
	}

	// Input: Driver enum.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "Driver";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Driver", "Driver");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Enum;
		Pin.EnumType = StaticEnum<EComposableCameraHitchcockZoomDriver>();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = Pin.EnumType
			? Pin.EnumType->GetNameStringByValue(static_cast<int64>(Driver))
			: FString();
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Driver_Tip",
			"Which authored curve drives the effect: FOV delta or camera-distance delta. The other quantity is solved from the frame-zero lock constant.");
		OutPins.Add(Pin);
	}

	// Input: FOVDeltaCurve.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "FOVDeltaCurve";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_FOVCurve", "FOV Delta Curve");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Object;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_FOVCurve_Tip",
			"Curve asset: X = normalized time [0,1], Y = degrees of DELTA from InitialFOV. Author Y(0) = 0.");
		OutPins.Add(Pin);
	}

	// Input: DistanceDeltaCurve.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "DistanceDeltaCurve";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_DistCurve", "Distance Delta Curve");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Object;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_DistCurve_Tip",
			"Curve asset: X = normalized time [0,1], Y = world-units DELTA from InitialDistance. Author Y(0) = 0.");
		OutPins.Add(Pin);
	}

	// Input: Duration.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "Duration";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Duration", "Duration");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::SanitizeFloat(Duration);
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Duration_Tip",
			"Seconds the effect takes to play. After that, curves are evaluated at NormalizedTime = 1 and the pose freezes.");
		OutPins.Add(Pin);
	}

	// Input: bEnable.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bEnable";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Enable", "Enable");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bEnable ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Enable_Tip",
			"Master toggle. When false, the node is a pass-through and ElapsedTime does not advance (mid-effect pause / resume).");
		OutPins.Add(Pin);
	}

	// Input: bClampCameraDistance.
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "bClampCameraDistance";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Clamp", "Clamp Camera Distance");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = bClampCameraDistance ? TEXT("true") : TEXT("false");
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Clamp_Tip",
			"When true, camera-to-subject distance is clamped to CameraDistanceClamp.");
		OutPins.Add(Pin);
	}

	// Input: CameraDistanceClamp (FFloatInterval struct pin).
	{
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = "CameraDistanceClamp";
		Pin.DisplayName = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Range", "Camera Distance Clamp");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Struct;
		Pin.StructType = TBaseStructure<FFloatInterval>::Get();
		Pin.bRequired = false;
		Pin.bDefaultAsPin = false;
		Pin.DefaultValueString = FString::Printf(TEXT("(Min=%s,Max=%s)"),
			*FString::SanitizeFloat(CameraDistanceClamp.Min),
			*FString::SanitizeFloat(CameraDistanceClamp.Max));
		Pin.Tooltip = NSLOCTEXT("ComposableCameraSystem", "Hitchcock_Range_Tip",
			"Min/max clamp on the derived camera-to-subject distance (safety rail for pathological curves).");
		OutPins.Add(Pin);
	}
}

#if !UE_BUILD_SHIPPING
void UComposableCameraHitchcockZoomNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowHitchcockZoomGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	if (!bDebugDrivenThisTick) { return; }

	const FColor HitchcockColor = FComposableCameraViewportDebugColors::HitchcockZoom();

	// Sphere at the target point. The "lock subject".
	Draw.DrawSphere(DebugTargetPoint, /*Radius=*/8.f, HitchcockColor,
		/*Alpha=*/160, /*DepthPriority=*/0, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Hitchcock Target"));

	// Sphere at the current camera position. The "dolly endpoint".
	Draw.DrawSphere(DebugCameraPosition, /*Radius=*/8.f, HitchcockColor,
		/*Alpha=*/120, /*DepthPriority=*/0, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Hitchcock Camera"));

	if (bViewerIsOutsideCamera)
	{
		// Dolly axis. Line from target out to camera. View-aligned in
		// possessed play, only useful from F8 / SIE (matches LookAt /
		// CollisionPush / FocusPull precedent).
		Draw.DrawLine(DebugTargetPoint, DebugCameraPosition, HitchcockColor, /*Thickness=*/1.0f, /*DepthPriority=*/0);

		// Small frustum at the current FOV. Makes the zoom-change visible
		// from outside the camera. Aspect 16:9 is a cosmetic default; the
		// subject-size lock is invariant to aspect anyway.
		constexpr float FrustumScale = 50.f;
		FComposableCameraTracePose Pose;
		Pose.Location = DebugCameraPosition;
		Pose.Rotation = DebugCameraRotation;
		Pose.FieldOfView = static_cast<float>(DebugCurrentFOV);
		Draw.DrawCameraFrustum(Pose, HitchcockColor, /*DepthPriority=*/0, FrustumScale);
	}
}
#endif

namespace
{
	class FHitchcockZoomNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraHitchcockZoomNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> PivotActorSourceIn;
		TComposableCameraNodeActorInput<AActor> PivotActorIn;
		TComposableCameraNodeInput<bool> bUseBoneForDetectionIn;
		TComposableCameraNodeInput<FName> BoneNameIn;
		TComposableCameraNodeInput<float> PivotZOffsetIn;
		TComposableCameraNodeInput<float> InitialFOVOverrideIn;
		TComposableCameraNodeEnumInput<EComposableCameraHitchcockZoomDriver> DriverIn;
		TComposableCameraNodeObjectInput<UCurveFloat> FOVDeltaCurveIn;
		TComposableCameraNodeObjectInput<UCurveFloat> DistanceDeltaCurveIn;
		TComposableCameraNodeInput<float> DurationIn;
		TComposableCameraNodeInput<bool> bEnableIn;
		TComposableCameraNodeInput<bool> bClampCameraDistanceIn;
		TComposableCameraNodeStructInput<FFloatInterval> CameraDistanceClampIn;

		float ElapsedTime = 0.f;
		double InitialDistance = 0.0;
		double InitialFOVDegrees = 0.0;
		double LockConstant = 0.0;
		bool bHasCapturedInitialState = false;
		bool bHasWarnedMissingPivot = false;
		bool bHasWarnedNearTarget = false;

		TWeakObjectPtr<USkeletalMeshComponent> CachedSkeletalMesh;
		TWeakObjectPtr<AActor> CachedPivotActor;
		FName CachedBoneName = NAME_None;

#if !UE_BUILD_SHIPPING
		FVector DebugTargetPoint = FVector::ZeroVector;
		FVector DebugCameraPosition = FVector::ZeroVector;
		FRotator DebugCameraRotation = FRotator::ZeroRotator;
		double DebugCurrentFOV = 0.0;
		bool bDebugDrivenThisTick = false;
#endif

		bool ResolveTarget(const FComposableCameraRuntimeDataBlock* DB, FVector& OutTargetPoint)
		{
			AActor* EffectivePivotActor = ComposableCameraSystem::ResolveActorInput(
				PivotActorSourceIn.Get(DB),
				PivotActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());
			if (!IsValid(EffectivePivotActor))
			{
				return false;
			}

			const bool bUseBone = bUseBoneForDetectionIn.Get(DB);
			const FName Bone = BoneNameIn.Get(DB);
			if (bUseBone && !Bone.IsNone())
			{
				if (CachedPivotActor.Get() != EffectivePivotActor
					|| CachedBoneName != Bone
					|| !CachedSkeletalMesh.IsValid())
				{
					CachedPivotActor = EffectivePivotActor;
					CachedBoneName = Bone;
					CachedSkeletalMesh.Reset();

					TArray<USkeletalMeshComponent*, TInlineAllocator<4>> SkelComps;
					EffectivePivotActor->GetComponents<USkeletalMeshComponent>(SkelComps);
					for (USkeletalMeshComponent* Skel : SkelComps)
					{
						if (IsValid(Skel) && Skel->DoesSocketExist(Bone))
						{
							CachedSkeletalMesh = Skel;
							break;
						}
					}
				}

				if (USkeletalMeshComponent* Skel = CachedSkeletalMesh.Get(); IsValid(Skel) && Skel->DoesSocketExist(Bone))
				{
					OutTargetPoint = Skel->GetSocketLocation(Bone);
					return true;
				}
			}

			OutTargetPoint = EffectivePivotActor->GetActorLocation() + FVector(0.f, 0.f, PivotZOffsetIn.Get(DB));
			return true;
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("PivotActorSource"), PivotActorSourceIn, T->PivotActorSource);
			Binder.BindActorInput(TEXT("PivotActor"), PivotActorIn, T->PivotActor.Get());
			Binder.BindInput(TEXT("bUseBoneForDetection"), bUseBoneForDetectionIn, T->bUseBoneForDetection);
			Binder.BindInput(TEXT("BoneName"), BoneNameIn, T->BoneName);
			Binder.BindInput(TEXT("PivotZOffset"), PivotZOffsetIn, T->PivotZOffset);
			Binder.BindInput(TEXT("InitialFOVOverride"), InitialFOVOverrideIn, T->InitialFOVOverride);
			Binder.BindEnumInput(TEXT("Driver"), DriverIn, T->Driver);
			Binder.BindObjectInput(TEXT("FOVDeltaCurve"), FOVDeltaCurveIn, T->FOVDeltaCurve.Get());
			Binder.BindObjectInput(TEXT("DistanceDeltaCurve"), DistanceDeltaCurveIn, T->DistanceDeltaCurve.Get());
			Binder.BindInput(TEXT("Duration"), DurationIn, T->Duration);
			Binder.BindInput(TEXT("bEnable"), bEnableIn, T->bEnable);
			Binder.BindInput(TEXT("bClampCameraDistance"), bClampCameraDistanceIn, T->bClampCameraDistance);
			Binder.BindStructInput(TEXT("CameraDistanceClamp"), CameraDistanceClampIn, &T->CameraDistanceClamp);
		}

		virtual void OnInitialize() override
		{
			ElapsedTime = 0.f;
			InitialDistance = 0.0;
			InitialFOVDegrees = 0.0;
			LockConstant = 0.0;
			bHasCapturedInitialState = false;
			bHasWarnedMissingPivot = false;
			bHasWarnedNearTarget = false;
			CachedSkeletalMesh.Reset();
			CachedPivotActor.Reset();
			CachedBoneName = NAME_None;
#if !UE_BUILD_SHIPPING
			bDebugDrivenThisTick = false;
#endif
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
#if !UE_BUILD_SHIPPING
			bDebugDrivenThisTick = false;
			DebugCameraPosition = OutCameraPose.Position;
			DebugCameraRotation = OutCameraPose.Rotation;
#endif
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			if (!bEnableIn.Get(DB))
			{
				return;
			}

			FVector TargetPoint;
			if (!ResolveTarget(DB, TargetPoint))
			{
				if (!bHasWarnedMissingPivot)
				{
					bHasWarnedMissingPivot = true;
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("HitchcockZoomNode: resolved PivotActor is null on '%s'; pass-through this tick."),
						*GetNameSafe(GetNodeTemplate()));
				}
				return;
			}
			bHasWarnedMissingPivot = false;

			const FVector UpstreamPos = OutCameraPose.Position;
			bool bJustCapturedThisTick = false;
			if (!bHasCapturedInitialState)
			{
				const double Dist = FVector::Distance(UpstreamPos, TargetPoint);
				if (Dist < MinSafeDistance)
				{
					if (!bHasWarnedNearTarget)
					{
						bHasWarnedNearTarget = true;
						UE_LOG(LogComposableCameraSystem, Warning,
							TEXT("HitchcockZoomNode: camera is within %.2f units of the target on first tick; waiting for upstream to settle."),
							MinSafeDistance);
					}
					return;
				}
				bHasWarnedNearTarget = false;

				InitialDistance = Dist;
				const float OverrideFOV = InitialFOVOverrideIn.Get(DB);
				const double BaselineFOV = (OverrideFOV > 0.f)
					? static_cast<double>(OverrideFOV)
					: OutCameraPose.GetEffectiveFieldOfView();
				InitialFOVDegrees = FMath::Clamp<double>(BaselineFOV, MinSafeFOVDegrees, MaxSafeFOVDegrees);
				LockConstant = InitialDistance * FMath::Tan(FMath::DegreesToRadians(InitialFOVDegrees * 0.5));
				bHasCapturedInitialState = true;
				bJustCapturedThisTick = true;
			}

			if (!bJustCapturedThisTick)
			{
				ElapsedTime = FMath::Max(0.f, ElapsedTime + (FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));
			}
			const float DurationVal = DurationIn.Get(DB);
			const double NormalizedTime = DurationVal > UE_KINDA_SMALL_NUMBER
				? FMath::Clamp<double>(ElapsedTime / DurationVal, 0.0, 1.0)
				: 1.0;

			double FOVDegrees = InitialFOVDegrees;
			double Distance = InitialDistance;

			switch (DriverIn.Get(DB))
			{
			case EComposableCameraHitchcockZoomDriver::FromFOVDelta:
			{
				UCurveFloat* FOVCurve = FOVDeltaCurveIn.Get(DB);
				const double FOVDelta = IsValid(FOVCurve)
					? static_cast<double>(FOVCurve->GetFloatValue(static_cast<float>(NormalizedTime)))
					: 0.0;
				FOVDegrees = FMath::Clamp(InitialFOVDegrees + FOVDelta, MinSafeFOVDegrees, MaxSafeFOVDegrees);
				const double TanHalf = FMath::Tan(FMath::DegreesToRadians(FOVDegrees * 0.5));
				Distance = LockConstant / FMath::Max<double>(TanHalf, UE_KINDA_SMALL_NUMBER);
				break;
			}
			case EComposableCameraHitchcockZoomDriver::FromDistanceDelta:
			{
				UCurveFloat* DistCurve = DistanceDeltaCurveIn.Get(DB);
				const double DistDelta = IsValid(DistCurve)
					? static_cast<double>(DistCurve->GetFloatValue(static_cast<float>(NormalizedTime)))
					: 0.0;
				Distance = FMath::Max(InitialDistance + DistDelta, MinSafeDistance);
				const double HalfFOVRad = FMath::Atan(LockConstant / Distance);
				FOVDegrees = FMath::Clamp(FMath::RadiansToDegrees(HalfFOVRad * 2.0), MinSafeFOVDegrees, MaxSafeFOVDegrees);
				break;
			}
			}

			if (bClampCameraDistanceIn.Get(DB))
			{
				FFloatInterval ScratchClamp;
				const FFloatInterval& ClampRange = CameraDistanceClampIn.GetRef(DB, ScratchClamp);
				const double RawLo = FMath::IsFinite(ClampRange.Min) ? static_cast<double>(ClampRange.Min) : MinSafeDistance;
				const double RawHi = FMath::IsFinite(ClampRange.Max) ? static_cast<double>(ClampRange.Max) : RawLo;
				const double SafeLo = FMath::Max<double>(MinSafeDistance, FMath::Min(RawLo, RawHi));
				const double SafeHi = FMath::Max<double>(SafeLo, FMath::Max(RawLo, RawHi));
				const double Clamped = FMath::Clamp(Distance, SafeLo, SafeHi);

				if (!FMath::IsNearlyEqual(Clamped, Distance))
				{
					Distance = Clamped;
					const double HalfFOVRad = FMath::Atan(LockConstant / Distance);
					FOVDegrees = FMath::Clamp(FMath::RadiansToDegrees(HalfFOVRad * 2.0), MinSafeFOVDegrees, MaxSafeFOVDegrees);
				}
			}

			FVector Direction = (UpstreamPos - TargetPoint).GetSafeNormal();
			if (Direction.IsNearlyZero())
			{
				Direction = OutCameraPose.Rotation.Vector();
				if (Direction.IsNearlyZero())
				{
					Direction = FVector::ForwardVector;
				}
			}

			OutCameraPose.Position = TargetPoint + Direction * Distance;
			OutCameraPose.FieldOfView = static_cast<float>(FOVDegrees);
			OutCameraPose.FocalLength = -1.f;

#if !UE_BUILD_SHIPPING
			DebugTargetPoint = TargetPoint;
			DebugCameraPosition = OutCameraPose.Position;
			DebugCameraRotation = OutCameraPose.Rotation;
			DebugCurrentFOV = FOVDegrees;
			bDebugDrivenThisTick = true;
#endif
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowHitchcockZoomGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			if (!bDebugDrivenThisTick)
			{
				return;
			}

			const FColor HitchcockColor = FComposableCameraViewportDebugColors::HitchcockZoom();
			Draw.DrawSphere(DebugTargetPoint, /*Radius=*/8.f, HitchcockColor,
				/*Alpha=*/160, /*DepthPriority=*/0, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Hitchcock Target"));
			Draw.DrawSphere(DebugCameraPosition, /*Radius=*/8.f, HitchcockColor,
				/*Alpha=*/120, /*DepthPriority=*/0, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Hitchcock Camera"));

			if (bViewerIsOutsideCamera)
			{
				Draw.DrawLine(DebugTargetPoint, DebugCameraPosition, HitchcockColor, /*Thickness=*/1.0f, /*DepthPriority=*/0);
				constexpr float FrustumScale = 50.f;
				FComposableCameraTracePose Pose;
				Pose.Location = DebugCameraPosition;
				Pose.Rotation = DebugCameraRotation;
				Pose.FieldOfView = static_cast<float>(DebugCurrentFOV);
				Draw.DrawCameraFrustum(Pose, HitchcockColor, /*DepthPriority=*/0, FrustumScale);
			}
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraHitchcockZoomNode, FHitchcockZoomNodeEvaluator)
