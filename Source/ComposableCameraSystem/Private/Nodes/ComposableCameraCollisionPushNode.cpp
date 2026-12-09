// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCollisionPushNode.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "CollisionShape.h"
#include "Components/SkeletalMeshComponent.h"
#include "Engine/World.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetMathLibrary.h"
#include "KismetTraceUtils.h"
#include "Kismet/KismetSystemLibrary.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowCollisionPushGizmo(
		TEXT("CCS.Debug.Viewport.CollisionPush"),
		0,
		TEXT("Show CollisionPushNode gizmos. Possessed play: trace sphere at pivot\n")
		TEXT("(green = clear, red = blocked) + hit sphere if blocked. F8 eject:\n")
		TEXT("adds the full pivot -> camera trace line and the self-collision\n")
		TEXT("sphere around the camera. Requires `CCS.Debug.Viewport 1`."),
		ECVF_Default);
}
#endif

namespace
{
	// Lazy-resolve the SkelMesh on `Actor` only when it differs from what the
	// cache last resolved against. PivotActor is an input pin so the active
	// actor can change every frame; resolving lazily avoids per-frame
	// `GetComponentByClass` walks while still picking up actor swaps and
	// component churn.
	static void ResolveSkelMeshForPivotActor(
		AActor* Actor,
		TWeakObjectPtr<USkeletalMeshComponent>& InOutSkelMesh,
		TWeakObjectPtr<AActor>& InOutLastResolvedActor)
	{
		if (!IsValid(Actor))
		{
			InOutSkelMesh.Reset();
			InOutLastResolvedActor.Reset();
			return;
		}
		if (InOutLastResolvedActor.Get() == Actor && InOutSkelMesh.IsValid())
		{
			return; // cache hit
		}
		InOutLastResolvedActor = Actor;
		InOutSkelMesh = Actor->GetComponentByClass<USkeletalMeshComponent>();
	}
}

void UComposableCameraCollisionPushNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	// Subobject pin values (e.g. PushInterpolator.Speed) are auto-applied by
	// the base class in Initialize(), before this OnInitialize runs.

	PushInterpolator_T = IsValid(PushInterpolator) ? PushInterpolator->BuildDoubleInterpolator() : nullptr;
	PullInterpolator_T = IsValid(PullInterpolator) ? PullInterpolator->BuildDoubleInterpolator() : nullptr;

	// Don't resolve the SkelMesh component here. PivotActor can be driven
	// by an input pin and change every frame. Resolution happens lazily in
	// Tick when the active PivotActor differs from `LastResolvedPivotActor`.
	SkeletalMeshComponentForPivotActor.Reset();
	LastResolvedPivotActor.Reset();
	bHasOriginalCameraPosition = false;
	bHasWarnedMissingPivot = false;
	OriginalCameraPosition = FVector::ZeroVector;
	LastOutputCameraPosition = FVector::ZeroVector;
	ElapsedExemptionTime = 0.;
	ElapsedPullOutDelay = 0.;
	CurrentDistanceFromCamera = 0.;
	CollisionCompressionAlpha = 0.f;
	SelfHitResultsScratch.Reset();

	// Snapshot the ignore-list once at activation. Earlier behavior was a
	// per-Tick `GetAllActorsOfClass` walk that scaled with the entire
	// world's actor count for every camera tick. Snapshotting here means
	// dynamically-spawned ignore-class actors created AFTER initialization
	// won't be in the list. Acceptable trade because (a) typical use is
	// "ignore the player capsule / specific level geo", which is stable
	// for the camera's lifetime, and (b) the snapshot uses TWeakObjectPtr
	// so destroyed entries silently drop on per-tick rebuild rather than
	// leaving dangling raw pointers in the trace ignore list.
	ActorsToIgnoreWeak.Reset();
	ResolvedActorsToIgnore.Reset();
	for (const TSoftClassPtr<AActor>& ActorType : ActorTypesToIgnore)
	{
		if (!ActorType.IsValid())
		{
			continue;
		}
		TArray<AActor*> Found;
		UGameplayStatics::GetAllActorsOfClass(this, ActorType.Get(), Found);
		ActorsToIgnoreWeak.Reserve(ActorsToIgnoreWeak.Num() + Found.Num());
		for (AActor* Ignored : Found)
		{
			ActorsToIgnoreWeak.Add(Ignored);
		}
	}
}

void UComposableCameraCollisionPushNode::OnPreTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	if (FComposableCameraNodeEvaluator* StandaloneEval = EnsureStandaloneNodeEvaluator())
	{
		StandaloneEval->PreTick(DeltaTime, CurrentCameraPose, OutCameraPose);
		return;
	}

	// Restore ONLY the in-flight pose for relative upstream movement nodes.
	// Never overwrite Evaluator->CameraPose here so LastFrameCameraPose retains
	// the true rendered post-collision pose for transition velocity estimation.
	if (bHasOriginalCameraPosition)
	{
		OutCameraPose.Position = OriginalCameraPosition;
	}
}

void UComposableCameraCollisionPushNode::OnTickNode_Implementation(float DeltaTime,
                                                                   const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// Preserve unobstructed desired position even for static setups where no
	// upstream node rewrites Position each tick, without mutating Evaluator->CameraPose in OnPreTick.
	FVector DesiredCameraPosition = CurrentCameraPose.Position;
	if (bHasOriginalCameraPosition && CurrentCameraPose.Position.Equals(LastOutputCameraPosition, 1e-3))
	{
		DesiredCameraPosition = OriginalCameraPosition;
	}
	else
	{
		OriginalCameraPosition = DesiredCameraPosition;
		bHasOriginalCameraPosition = true;
	}

	AActor* InPivotActor = ComposableCameraSystem::ResolveActorInput(
		PivotActorSource, PivotActor.Get(), GetOwningPlayerCameraManager(), this);
	if (!IsValid(InPivotActor))
	{
		CollisionCompressionAlpha = 0.f;
		SetOutputPinValue<float>(TEXT("CollisionCompressionAlpha"), 0.f);
		if (!bHasWarnedMissingPivot)
		{
			bHasWarnedMissingPivot = true;
			UE_LOG(LogComposableCameraSystem, Warning, TEXT("Cannot find a valid pivot actor for collision push."));
		}
		return;
	}
	bHasWarnedMissingPivot = false;

	ResolveSkelMeshForPivotActor(InPivotActor, SkeletalMeshComponentForPivotActor, LastResolvedPivotActor);
	USkeletalMeshComponent* PivotSkelMesh = SkeletalMeshComponentForPivotActor.Get();

	FVector PivotPosition = FVector::ZeroVector;
	if (bUseBoneForDetection && IsValid(PivotSkelMesh) && !BoneName.IsNone() && PivotSkelMesh->DoesSocketExist(BoneName))
	{
		PivotPosition = PivotSkelMesh->GetSocketLocation(BoneName);
	}
	else
	{
		PivotPosition = InPivotActor->GetActorLocation() + FVector(0.0, 0.0, PivotZOffset);
	}

	if (GetWorld())
	{
		const FComposableCameraHitResult HitResult = FindCollisionPoint(
			DeltaTime, PivotPosition, DesiredCameraPosition, CurrentCameraPose.Rotation, InPivotActor);
		OutCameraPose.Position = ResolveArmCompression(DeltaTime, PivotPosition, DesiredCameraPosition, HitResult);
		LastOutputCameraPosition = OutCameraPose.Position;
	}
	SetOutputPinValue<float>(TEXT("CollisionCompressionAlpha"), CollisionCompressionAlpha);
}

void UComposableCameraCollisionPushNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// PivotActorSource Input
	PinDecl.PinName = TEXT("PivotActorSource");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotActorSource", "Pivot Actor Source");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(PivotActorSource)) : FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotActorSourceTip", "Selects whether the collision pivot comes from the controller's controlled pawn or an explicit actor.");
	OutPins.Add(PinDecl);

	// PivotActor Input
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotActor");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotActor", "Pivot Actor");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Actor;
	PinDecl.bRequired = false;
	PinDecl.DefaultValueString = FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotActorTip", "The actor from which to retrieve collision detection target position.");
	OutPins.Add(PinDecl);

	// SelfSphereDistanceOffsetFromCenter Input
	PinDecl = {};
	PinDecl.PinName = TEXT("SelfSphereDistanceOffsetFromCenter");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfSphereDistOffset", "Self Sphere Distance Offset");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(SelfSphereDistanceOffsetFromCenter);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfSphereDistOffsetTip",
		"Distance along the camera's forward axis between the self-collision sphere center and the camera position.");
	OutPins.Add(PinDecl);

	// ExtraPushDistance Input
	PinDecl = {};
	PinDecl.PinName = TEXT("ExtraPushDistance");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "ExtraPushDistance", "Extra Push Distance");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(ExtraPushDistance);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "ExtraPushDistanceTip",
		"Additional distance the camera is pushed toward the pivot after a collision is resolved.");
	OutPins.Add(PinDecl);

	// PivotZOffset Input
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotZOffset");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotZOffset", "Pivot Z Offset");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(PivotZOffset);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "PivotZOffsetTip",
		"World-space Z offset added to the pivot actor's location when sourcing the collision origin.");
	OutPins.Add(PinDecl);

	// bUseBoneForDetection Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bUseBoneForDetection");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "UseBoneForDetection", "Use Bone For Detection");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bUseBoneForDetection ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "UseBoneForDetectionTip",
		"When true, use the named bone on the pivot actor's skeletal mesh as the collision detection origin.");
	OutPins.Add(PinDecl);

	// BoneName Input
	PinDecl = {};
	PinDecl.PinName = TEXT("BoneName");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "BoneName", "Bone Name");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Name;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = BoneName.ToString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "BoneNameTip",
		"Name of the bone on the pivot actor's skeletal mesh used as the collision detection origin when bUseBoneForDetection is true.");
	OutPins.Add(PinDecl);

	// TraceCollisionChannel Input
	PinDecl = {};
	PinDecl.PinName = TEXT("TraceCollisionChannel");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceCollisionChannel", "Trace Collision Channel");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<ETraceTypeQuery>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(TraceCollisionChannel.GetValue())) : FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceCollisionChannelTip",
		"Collision channel used by the pivot-to-camera occlusion trace.");
	OutPins.Add(PinDecl);

	// SelfCollisionChannel Input
	PinDecl = {};
	PinDecl.PinName = TEXT("SelfCollisionChannel");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfCollisionChannel", "Self Collision Channel");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Enum;
	PinDecl.EnumType = StaticEnum<ETraceTypeQuery>();
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(SelfCollisionChannel.GetValue())) : FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfCollisionChannelTip",
		"Collision channel used by the self-collision sphere sweep around the camera.");
	OutPins.Add(PinDecl);

	// PullOutDelay Input
	PinDecl = {};
	PinDecl.PinName = TEXT("PullOutDelay");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "PullOutDelay", "Pull Out Delay");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(PullOutDelay);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "PullOutDelayTip",
		"Hold time in seconds after an obstacle clears before pulling the camera back out.");
	OutPins.Add(PinDecl);

	// bEnableWhiskerRays Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bEnableWhiskerRays");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "bEnableWhiskerRays", "Enable Whisker Rays");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bEnableWhiskerRays ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "bEnableWhiskerRaysTip",
		"Enable predictive side whisker rays to soften corner occlusion snaps.");
	OutPins.Add(PinDecl);

	// WhiskerAngleDegrees Input
	PinDecl = {};
	PinDecl.PinName = TEXT("WhiskerAngleDegrees");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerAngleDegrees", "Whisker Angle Degrees");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(WhiskerAngleDegrees);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerAngleDegreesTip",
		"Horizontal yaw spread angle in degrees for left and right predictive whisker rays.");
	OutPins.Add(PinDecl);

	// WhiskerDistanceRatio Input
	PinDecl = {};
	PinDecl.PinName = TEXT("WhiskerDistanceRatio");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerDistanceRatio", "Whisker Distance Ratio");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(WhiskerDistanceRatio);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerDistanceRatioTip",
		"Fraction of desired arm length probed by predictive whisker rays.");
	OutPins.Add(PinDecl);

	// WhiskerPullInWeight Input
	PinDecl = {};
	PinDecl.PinName = TEXT("WhiskerPullInWeight");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerPullInWeight", "Whisker Pull In Weight");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(WhiskerPullInWeight);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "WhiskerPullInWeightTip",
		"Blend weight [0..1] controlling how strongly a whisker hit pre-compresses the arm.");
	OutPins.Add(PinDecl);

	// bTraceUseSphere Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bTraceUseSphere");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "bTraceUseSphere", "Trace Use Sphere");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bTraceUseSphere ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "bTraceUseSphereTip", "When true, uses a sphere sweep instead of a line trace from pivot to camera.");
	OutPins.Add(PinDecl);

	// TraceSphereRadius Input
	PinDecl = {};
	PinDecl.PinName = TEXT("TraceSphereRadius");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceSphereRadius", "Trace Sphere Radius");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(TraceSphereRadius);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceSphereRadiusTip", "Radius of the pivot-to-camera sphere sweep.");
	OutPins.Add(PinDecl);

	// TraceOcclusionExemptionTime Input
	PinDecl = {};
	PinDecl.PinName = TEXT("TraceOcclusionExemptionTime");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceOcclusionExemptionTime", "Trace Occlusion Exemption Time");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(TraceOcclusionExemptionTime);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "TraceOcclusionExemptionTimeTip", "Seconds an occlusion must persist before pushing the camera.");
	OutPins.Add(PinDecl);

	// SelfSphereRadius Input
	PinDecl = {};
	PinDecl.PinName = TEXT("SelfSphereRadius");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfSphereRadius", "Self Sphere Radius");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Double;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(SelfSphereRadius);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "SelfSphereRadiusTip", "Radius of the self-collision sphere around the camera.");
	OutPins.Add(PinDecl);

	// CollisionCompressionAlpha Output
	PinDecl = {};
	PinDecl.PinName = TEXT("CollisionCompressionAlpha");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraCollisionPushNode", "CollisionCompressionAlpha", "Collision Compression Alpha");
	PinDecl.Direction = EComposableCameraPinDirection::Output;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraCollisionPushNode", "CollisionCompressionAlphaTip",
		"Normalized arm compression in [0, 1] (0 = unobstructed desired arm length, 1 = pushed all the way to pivot).");
	OutPins.Add(PinDecl);

	// Subobject pins (e.g. PushInterpolator.Speed) are auto-appended by
	// GatherAllPinDeclarations in the base class, no manual calls needed.
}


FComposableCameraHitResult UComposableCameraCollisionPushNode::FindCollisionPoint(
	double DeltaTime,
	const FVector& PivotPosition,
	const FVector& CameraPosition,
	const FRotator& CameraRotation,
	AActor* InPivotActor)
{
	const FVector Start = PivotPosition;
	const FVector End = CameraPosition;
	const FVector Direction = (Start - End).GetSafeNormal();

	ResolvedActorsToIgnore.Reset(ActorsToIgnoreWeak.Num() + 2);
	if (IsValid(InPivotActor))
	{
		// Always ignore the pivot actor itself so traces starting inside the
		// player capsule / character mesh never self-collide and snap the camera to the pivot.
		ResolvedActorsToIgnore.Add(InPivotActor);
	}
	for (const TWeakObjectPtr<AActor>& Weak : ActorsToIgnoreWeak)
	{
		if (AActor* Live = Weak.Get(); IsValid(Live))
		{
			ResolvedActorsToIgnore.AddUnique(Live);
		}
	}

	FHitResult TraceCollisionHit;
	constexpr EDrawDebugTrace::Type DrawDebugType = EDrawDebugTrace::None;

	if (bTraceUseSphere)
	{
		UKismetSystemLibrary::SphereTraceSingle(this, Start, End, TraceSphereRadius, TraceCollisionChannel, false, ResolvedActorsToIgnore, DrawDebugType, TraceCollisionHit, true);
	}
	else
	{
		UKismetSystemLibrary::LineTraceSingle(this, Start, End, TraceCollisionChannel, false, ResolvedActorsToIgnore, DrawDebugType, TraceCollisionHit, true);
	}

	FVector PendingTargetPosition = CameraPosition;
	bool bInExemptionWindow = false;
	if (TraceCollisionHit.bBlockingHit)
	{
		ElapsedExemptionTime = FMath::Min(TraceOcclusionExemptionTime, ElapsedExemptionTime + DeltaTime);
		if (ElapsedExemptionTime >= TraceOcclusionExemptionTime)
		{
			PendingTargetPosition = TraceCollisionHit.Location + Direction * ExtraPushDistance;
		}
		else
		{
			bInExemptionWindow = true;
		}
	}
	else
	{
		ElapsedExemptionTime = 0.;
	}

	if (bEnableWhiskerRays && !bInExemptionWindow)
	{
		const FVector ArmFromPivot = End - Start;
		const double ArmLen = ArmFromPivot.Length();
		const double SafeRatio = FMath::Clamp(WhiskerDistanceRatio, 0.05, 1.0);
		const double SafeWeight = FMath::Clamp(WhiskerPullInWeight, 0.0, 1.0);
		const double SafeAngle = FMath::Clamp(WhiskerAngleDegrees, 1.0, 85.0);
		if (ArmLen > UE_DOUBLE_KINDA_SMALL_NUMBER && SafeWeight > UE_DOUBLE_SMALL_NUMBER)
		{
			const FVector ArmDirFromPivot = ArmFromPivot / ArmLen;
			const double WhiskerLen = ArmLen * SafeRatio;
			FCollisionQueryParams WhiskerParams(SCENE_QUERY_STAT(ComposableCameraWhiskerRay), false);
			WhiskerParams.AddIgnoredActors(ResolvedActorsToIgnore);
			const ECollisionChannel TraceChannel = UEngineTypes::ConvertToCollisionChannel(TraceCollisionChannel);

			double BestWhiskerFraction = 1.0;
			bool bAnyWhiskerHit = false;
			for (const double AngleSign : { -1.0, 1.0 })
			{
				const FVector WhiskerDir = ArmDirFromPivot.RotateAngleAxis(SafeAngle * AngleSign, FVector::UpVector);
				FHitResult WhiskerHit;
				if (GetWorld()->LineTraceSingleByChannel(
					WhiskerHit,
					Start,
					Start + WhiskerDir * WhiskerLen,
					TraceChannel,
					WhiskerParams))
				{
					bAnyWhiskerHit = true;
					BestWhiskerFraction = FMath::Min(BestWhiskerFraction, static_cast<double>(WhiskerHit.Time));
				}
			}

			if (bAnyWhiskerHit)
			{
				const double WhiskerClearArm = FMath::Max(0.0, BestWhiskerFraction * WhiskerLen - ExtraPushDistance);
				const double PredictiveArm = FMath::Lerp(ArmLen, WhiskerClearArm, SafeWeight);
				const double CurrentPendingArm = FVector::DotProduct(PendingTargetPosition - Start, ArmDirFromPivot);
				if (PredictiveArm < CurrentPendingArm)
				{
					PendingTargetPosition = Start + ArmDirFromPivot * PredictiveArm;
				}
			}
		}
	}

	const FVector CamForward = CameraRotation.Vector();
	FVector SelfCollisionStart = PendingTargetPosition + CamForward * SelfSphereDistanceOffsetFromCenter;
	const FVector SelfCollisionEnd = SelfCollisionStart + CamForward * 0.1;

	FHitResult SelfCollisionHit;
	UKismetSystemLibrary::SphereTraceSingle(this, SelfCollisionStart, SelfCollisionEnd, SelfSphereRadius, SelfCollisionChannel, false, ResolvedActorsToIgnore, DrawDebugType, SelfCollisionHit, true);

	if (SelfCollisionHit.bBlockingHit)
	{
		AActor* HitActor = SelfCollisionHit.GetActor();
		SelfCollisionStart = PivotPosition;
		SelfHitResultsScratch.Reset();

		FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(ComposableCameraSelfCollision), false);
		QueryParams.AddIgnoredActors(ResolvedActorsToIgnore);

		GetWorld()->SweepMultiByChannel(
			SelfHitResultsScratch,
			SelfCollisionStart,
			SelfCollisionEnd,
			FQuat::Identity,
			UEngineTypes::ConvertToCollisionChannel(SelfCollisionChannel),
			FCollisionShape::MakeSphere(FMath::Max(0.1f, static_cast<float>(SelfSphereRadius))),
			QueryParams,
			FCollisionResponseParams::DefaultResponseParam);

		for (const FHitResult& HitResult : SelfHitResultsScratch)
		{
			if (HitResult.GetActor() == HitActor
				&& !HitResult.bStartPenetrating
				&& HitResult.Time > UE_KINDA_SMALL_NUMBER)
			{
				const FVector SweepPushDir = (SelfCollisionStart - SelfCollisionEnd).GetSafeNormal();
				PendingTargetPosition = HitResult.Location + SweepPushDir * ExtraPushDistance;
				bInExemptionWindow = false;
				break;
			}
		}
		SelfHitResultsScratch.Reset();
	}

#if !UE_BUILD_SHIPPING
	LastTraceStart       = Start;
	LastTraceEnd         = End;
	LastSelfSphereCenter = SelfCollisionStart;
	bLastTraceBlocked    = TraceCollisionHit.bBlockingHit;
	LastTraceHitLocation = TraceCollisionHit.bBlockingHit ? TraceCollisionHit.Location : End;
#endif

	ResolvedActorsToIgnore.Reset();

	return FComposableCameraHitResult{
		.bHasHit = !PendingTargetPosition.Equals(CameraPosition, 1e-3),
		.bInExemptionWindow = bInExemptionWindow,
		.HitTargetLocation = PendingTargetPosition
	};
}

#if !UE_BUILD_SHIPPING
void UComposableCameraCollisionPushNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (CVarShowCollisionPushGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }

	// DepthPriority=1 (SDPG_Foreground) on every piece so the gizmos aren't
	// occluded by the character mesh or world geometry they sit on/inside.
	constexpr uint8 KForeground = 1;

	// Possessed play: just the pivot sphere (and hit sphere if blocked). A
	// line/arrow from pivot to camera is view-aligned in a standard 3rd-
	// person setup and every variant tried failed to read reliably. The
	// colour of the pivot sphere alone conveys "trace blocked this frame".
	// F8 eject: draw the full pivotamera trace line so the reader can see
	// what the trace is checking from the outside viewpoint.
	const FColor TraceColor = bLastTraceBlocked
		? FComposableCameraViewportDebugColors::CollisionPushBlocked()
		: FComposableCameraViewportDebugColors::CollisionPushClear();

	if (bViewerIsOutsideCamera)
	{
		Draw.DrawLine(LastTraceStart, LastTraceEnd, TraceColor, /*Thickness=*/0.f, KForeground);
	}

	// Trace sphere at pivot (start) when using sphere trace. Shows the actual
	// query geometry. Line trace: just a small marker.
	if (bTraceUseSphere)
	{
		Draw.DrawSphere(
			LastTraceStart, static_cast<float>(TraceSphereRadius),
			TraceColor, /*Alpha=*/90, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Collision Trace"));
	}
	else
	{
		Draw.DrawPoint(LastTraceStart, TraceColor, /*Size=*/8.f, KForeground);
	}

	// Hit location. Red sphere when blocked, to show where the push resolved to.
	if (bLastTraceBlocked)
	{
		Draw.DrawSphere(
			LastTraceHitLocation, /*Radius=*/5.f, FComposableCameraViewportDebugColors::CollisionPushHit(),
			/*Alpha=*/140, KForeground, /*bSolid=*/true,
			/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Collision Hit"));
	}

	// Self-collision sphere sits AT the camera's position. Hermetically
	// encloses the player's view during live gameplay. Only useful from
	// outside the camera, so suppress unless the viewer IS outside
	// (F8 eject / SIE / AlwaysShow). Same rationale as the frustum.
	// Extra-low alpha (60) because this is the LARGEST sphere in the
	// plugin (SelfSphereRadius can be 100+ units). A solid translucent
	// ball that big needs to stay ghost-like to not drown the view.
	if (bViewerIsOutsideCamera)
	{
		Draw.DrawSphere(
			LastSelfSphereCenter, static_cast<float>(SelfSphereRadius),
			FComposableCameraViewportDebugColors::CollisionPushSelf(),
			/*Alpha=*/60, KForeground, /*bSolid=*/true,
			/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Collision Self"));
	}
}
#endif

FVector UComposableCameraCollisionPushNode::ResolveArmCompression(
	double DeltaTime,
	const FVector& PivotPosition,
	const FVector& DesiredCameraPosition,
	const FComposableCameraHitResult& HitResult)
{
	const FVector ArmVec = DesiredCameraPosition - PivotPosition;
	const double DesiredArmLength = ArmVec.Length();
	if (DesiredArmLength <= UE_DOUBLE_KINDA_SMALL_NUMBER)
	{
		CurrentDistanceFromCamera = 0.0;
		CollisionCompressionAlpha = 0.f;
		return DesiredCameraPosition;
	}

	const FVector ArmDir = ArmVec / DesiredArmLength;
	CurrentDistanceFromCamera = FMath::Clamp(CurrentDistanceFromCamera, 0.0, DesiredArmLength);

	if (HitResult.bInExemptionWindow && !HitResult.bHasHit)
	{
		// Exemption window active: hold current compression instead of pulling
		// backward into the obstacle before the exemption timer expires.
		CollisionCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
		return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
	}

	double TargetCompression = 0.0;
	if (HitResult.bHasHit)
	{
		const double SafeArmLength = FMath::Clamp(
			FVector::DotProduct(HitResult.HitTargetLocation - PivotPosition, ArmDir),
			0.0,
			DesiredArmLength);
		TargetCompression = DesiredArmLength - SafeArmLength;
	}

	double CompressionDelta = TargetCompression - CurrentDistanceFromCamera;
	const bool bPushingInward = (CompressionDelta >= -1e-4);
	if (bPushingInward)
	{
		ElapsedPullOutDelay = 0.0;
	}
	else if (PullOutDelay > 0.0)
	{
		ElapsedPullOutDelay += FMath::Max(0.0, DeltaTime);
		if (ElapsedPullOutDelay < PullOutDelay)
		{
			CollisionCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
			return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
		}
	}

	TCameraInterpolator<TValueTypeWrapper<double>>* ActiveInterp =
		bPushingInward ? PushInterpolator_T.Get() : PullInterpolator_T.Get();
	if (ActiveInterp)
	{
		ActiveInterp->Reset(0.0, CompressionDelta);
		CompressionDelta = ActiveInterp->Run(static_cast<float>(DeltaTime));
	}

	CurrentDistanceFromCamera = FMath::Clamp(CurrentDistanceFromCamera + CompressionDelta, 0.0, DesiredArmLength);
	CollisionCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
	return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
}

namespace
{
	class FCollisionPushNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraCollisionPushNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> PivotActorSourceIn;
		TComposableCameraNodeActorInput<AActor> PivotActorIn;
		TComposableCameraNodeEnumInput<ETraceTypeQuery> TraceCollisionChannelIn;
		TComposableCameraNodeInput<bool> bTraceUseSphereIn;
		TComposableCameraNodeInput<double> TraceSphereRadiusIn;
		TComposableCameraNodeInput<double> TraceOcclusionExemptionTimeIn;
		TComposableCameraNodeEnumInput<ETraceTypeQuery> SelfCollisionChannelIn;
		TComposableCameraNodeInput<double> SelfSphereRadiusIn;
		TComposableCameraNodeInput<double> SelfSphereDistanceOffsetIn;
		TComposableCameraNodeInput<double> ExtraPushDistanceIn;
		TComposableCameraNodeInput<double> PullOutDelayIn;
		TComposableCameraNodeInput<bool> bEnableWhiskerRaysIn;
		TComposableCameraNodeInput<double> WhiskerAngleDegreesIn;
		TComposableCameraNodeInput<double> WhiskerDistanceRatioIn;
		TComposableCameraNodeInput<double> WhiskerPullInWeightIn;
		TComposableCameraNodeInput<double> PivotZOffsetIn;
		TComposableCameraNodeInput<bool> bUseBoneForDetectionIn;
		TComposableCameraNodeInput<FName> BoneNameIn;

		TComposableCameraNodeInterpolatorInput<double> PushInterp;
		TComposableCameraNodeInterpolatorInput<double> PullInterp;
		TComposableCameraNodeOutput<float> CompressionAlphaOut;

		TWeakObjectPtr<USkeletalMeshComponent> SkeletalMeshComponentForPivotActor;
		TWeakObjectPtr<AActor> LastResolvedPivotActor;
		TArray<TWeakObjectPtr<AActor>> ActorsToIgnoreWeak;
		TArray<AActor*> ResolvedActorsToIgnore;
		TArray<FHitResult> SelfHitResultsScratch;

		double ElapsedExemptionTime = 0.0;
		double ElapsedPullOutDelay = 0.0;
		double CurrentDistanceFromCamera = 0.0;
		FVector OriginalCameraPosition = FVector::ZeroVector;
		FVector LastOutputCameraPosition = FVector::ZeroVector;
		bool bHasOriginalCameraPosition = false;
		bool bHasWarnedMissingPivot = false;

#if !UE_BUILD_SHIPPING
		FVector LastTraceStart = FVector::ZeroVector;
		FVector LastTraceEnd = FVector::ZeroVector;
		FVector LastTraceHitLocation = FVector::ZeroVector;
		FVector LastSelfSphereCenter = FVector::ZeroVector;
		bool bLastTraceBlocked = false;
#endif

		FComposableCameraHitResult RunCollisionQueries(
			UWorld* World,
			const FComposableCameraRuntimeDataBlock* DB,
			double DeltaTime,
			const FVector& PivotPosition,
			const FVector& CameraPosition,
			const FRotator& CameraRotation,
			AActor* InPivotActor)
		{
			const FVector Start = PivotPosition;
			const FVector End = CameraPosition;
			const FVector Direction = (Start - End).GetSafeNormal();

			ResolvedActorsToIgnore.Reset(ActorsToIgnoreWeak.Num() + 2);
			if (IsValid(InPivotActor))
			{
				ResolvedActorsToIgnore.Add(InPivotActor);
			}
			for (const TWeakObjectPtr<AActor>& Weak : ActorsToIgnoreWeak)
			{
				if (AActor* Live = Weak.Get(); IsValid(Live))
				{
					ResolvedActorsToIgnore.AddUnique(Live);
				}
			}

			const ECollisionChannel TraceChannel = UEngineTypes::ConvertToCollisionChannel(TraceCollisionChannelIn.Get(DB));
			FCollisionQueryParams TraceParams(SCENE_QUERY_STAT(ComposableCameraCollisionTrace), false);
			TraceParams.AddIgnoredActors(ResolvedActorsToIgnore);

			FHitResult TraceCollisionHit;
			if (bTraceUseSphereIn.Get(DB))
			{
				const float SphereRad = FMath::Max(0.1f, static_cast<float>(TraceSphereRadiusIn.Get(DB)));
				World->SweepSingleByChannel(
					TraceCollisionHit,
					Start,
					End,
					FQuat::Identity,
					TraceChannel,
					FCollisionShape::MakeSphere(SphereRad),
					TraceParams);
			}
			else
			{
				World->LineTraceSingleByChannel(
					TraceCollisionHit,
					Start,
					End,
					TraceChannel,
					TraceParams);
			}

			const double ExemptionTime = FMath::Max(0.0, TraceOcclusionExemptionTimeIn.Get(DB));
			const double ExtraPush = ExtraPushDistanceIn.Get(DB);
			FVector PendingTargetPosition = CameraPosition;
			bool bInExemptionWindow = false;
			if (TraceCollisionHit.bBlockingHit)
			{
				ElapsedExemptionTime = FMath::Min(ExemptionTime, ElapsedExemptionTime + FMath::Max(0.0, DeltaTime));
				if (ElapsedExemptionTime >= ExemptionTime)
				{
					PendingTargetPosition = TraceCollisionHit.Location + Direction * ExtraPush;
				}
				else
				{
					bInExemptionWindow = true;
				}
			}
			else
			{
				ElapsedExemptionTime = 0.0;
			}

			if (bEnableWhiskerRaysIn.Get(DB) && !bInExemptionWindow)
			{
				const FVector ArmFromPivot = End - Start;
				const double ArmLen = ArmFromPivot.Length();
				const double SafeRatio = FMath::Clamp(WhiskerDistanceRatioIn.Get(DB), 0.05, 1.0);
				const double SafeWeight = FMath::Clamp(WhiskerPullInWeightIn.Get(DB), 0.0, 1.0);
				const double SafeAngle = FMath::Clamp(WhiskerAngleDegreesIn.Get(DB), 1.0, 85.0);
				if (ArmLen > UE_DOUBLE_KINDA_SMALL_NUMBER && SafeWeight > UE_DOUBLE_SMALL_NUMBER)
				{
					const FVector ArmDirFromPivot = ArmFromPivot / ArmLen;
					const double WhiskerLen = ArmLen * SafeRatio;
					FCollisionQueryParams WhiskerParams(SCENE_QUERY_STAT(ComposableCameraWhiskerRay), false);
					WhiskerParams.AddIgnoredActors(ResolvedActorsToIgnore);

					double BestWhiskerFraction = 1.0;
					bool bAnyWhiskerHit = false;
					for (const double AngleSign : { -1.0, 1.0 })
					{
						const FVector WhiskerDir = ArmDirFromPivot.RotateAngleAxis(SafeAngle * AngleSign, FVector::UpVector);
						FHitResult WhiskerHit;
						if (World->LineTraceSingleByChannel(
							WhiskerHit,
							Start,
							Start + WhiskerDir * WhiskerLen,
							TraceChannel,
							WhiskerParams))
						{
							bAnyWhiskerHit = true;
							BestWhiskerFraction = FMath::Min(BestWhiskerFraction, static_cast<double>(WhiskerHit.Time));
						}
					}

					if (bAnyWhiskerHit)
					{
						const double WhiskerClearArm = FMath::Max(0.0, BestWhiskerFraction * WhiskerLen - ExtraPush);
						const double PredictiveArm = FMath::Lerp(ArmLen, WhiskerClearArm, SafeWeight);
						const double CurrentPendingArm = FVector::DotProduct(PendingTargetPosition - Start, ArmDirFromPivot);
						if (PredictiveArm < CurrentPendingArm)
						{
							PendingTargetPosition = Start + ArmDirFromPivot * PredictiveArm;
						}
					}
				}
			}

			const FVector CamForward = CameraRotation.Vector();
			FVector SelfCollisionStart = PendingTargetPosition + CamForward * SelfSphereDistanceOffsetIn.Get(DB);
			const FVector SelfCollisionEnd = SelfCollisionStart + CamForward * 0.1;
			const float SelfRad = FMath::Max(0.1f, static_cast<float>(SelfSphereRadiusIn.Get(DB)));
			const ECollisionChannel SelfChannel = UEngineTypes::ConvertToCollisionChannel(SelfCollisionChannelIn.Get(DB));
			FCollisionQueryParams SelfParams(SCENE_QUERY_STAT(ComposableCameraSelfCollision), false);
			SelfParams.AddIgnoredActors(ResolvedActorsToIgnore);

			FHitResult SelfCollisionHit;
			World->SweepSingleByChannel(
				SelfCollisionHit,
				SelfCollisionStart,
				SelfCollisionEnd,
				FQuat::Identity,
				SelfChannel,
				FCollisionShape::MakeSphere(SelfRad),
				SelfParams);

			if (SelfCollisionHit.bBlockingHit)
			{
				AActor* HitActor = SelfCollisionHit.GetActor();
				SelfCollisionStart = PivotPosition;
				SelfHitResultsScratch.Reset();

				World->SweepMultiByChannel(
					SelfHitResultsScratch,
					SelfCollisionStart,
					SelfCollisionEnd,
					FQuat::Identity,
					SelfChannel,
					FCollisionShape::MakeSphere(SelfRad),
					SelfParams,
					FCollisionResponseParams::DefaultResponseParam);

				for (const FHitResult& HitResult : SelfHitResultsScratch)
				{
					if (HitResult.GetActor() == HitActor
						&& !HitResult.bStartPenetrating
						&& HitResult.Time > UE_KINDA_SMALL_NUMBER)
					{
						const FVector SweepPushDir = (SelfCollisionStart - SelfCollisionEnd).GetSafeNormal();
						PendingTargetPosition = HitResult.Location + SweepPushDir * ExtraPush;
						bInExemptionWindow = false;
						break;
					}
				}
				SelfHitResultsScratch.Reset();
			}

#if !UE_BUILD_SHIPPING
			LastTraceStart = Start;
			LastTraceEnd = End;
			LastSelfSphereCenter = SelfCollisionStart;
			bLastTraceBlocked = TraceCollisionHit.bBlockingHit;
			LastTraceHitLocation = TraceCollisionHit.bBlockingHit ? TraceCollisionHit.Location : End;
#endif
			ResolvedActorsToIgnore.Reset();

			return FComposableCameraHitResult{
				.bHasHit = !PendingTargetPosition.Equals(CameraPosition, 1e-3),
				.bInExemptionWindow = bInExemptionWindow,
				.HitTargetLocation = PendingTargetPosition
			};
		}

		FVector SolveArmCompression(
			FComposableCameraRuntimeDataBlock* DB,
			double DeltaTime,
			const FVector& PivotPosition,
			const FVector& DesiredCameraPosition,
			const FComposableCameraHitResult& HitResult,
			float& OutCompressionAlpha)
		{
			const FVector ArmVec = DesiredCameraPosition - PivotPosition;
			const double DesiredArmLength = ArmVec.Length();
			if (DesiredArmLength <= UE_DOUBLE_KINDA_SMALL_NUMBER)
			{
				CurrentDistanceFromCamera = 0.0;
				OutCompressionAlpha = 0.f;
				PushInterp.ResetState();
				PullInterp.ResetState();
				return DesiredCameraPosition;
			}

			const FVector ArmDir = ArmVec / DesiredArmLength;
			CurrentDistanceFromCamera = FMath::Clamp(CurrentDistanceFromCamera, 0.0, DesiredArmLength);

			if (HitResult.bInExemptionWindow && !HitResult.bHasHit)
			{
				OutCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
				return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
			}

			double TargetCompression = 0.0;
			if (HitResult.bHasHit)
			{
				const double SafeArmLength = FMath::Clamp(
					FVector::DotProduct(HitResult.HitTargetLocation - PivotPosition, ArmDir),
					0.0,
					DesiredArmLength);
				TargetCompression = DesiredArmLength - SafeArmLength;
			}

			double CompressionDelta = TargetCompression - CurrentDistanceFromCamera;
			const bool bPushingInward = (CompressionDelta >= -1e-4);
			const double PullDelay = FMath::Max(0.0, PullOutDelayIn.Get(DB));
			if (bPushingInward)
			{
				ElapsedPullOutDelay = 0.0;
				PullInterp.ResetState();
				CompressionDelta = PushInterp.DampDelta(DB, CompressionDelta, static_cast<float>(DeltaTime));
			}
			else
			{
				PushInterp.ResetState();
				if (PullDelay > 0.0)
				{
					ElapsedPullOutDelay += FMath::Max(0.0, DeltaTime);
					if (ElapsedPullOutDelay < PullDelay)
					{
						PullInterp.ResetState();
						OutCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
						return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
					}
				}
				CompressionDelta = PullInterp.DampDelta(DB, CompressionDelta, static_cast<float>(DeltaTime));
			}

			CurrentDistanceFromCamera = FMath::Clamp(CurrentDistanceFromCamera + CompressionDelta, 0.0, DesiredArmLength);
			OutCompressionAlpha = static_cast<float>(FMath::Clamp(CurrentDistanceFromCamera / DesiredArmLength, 0.0, 1.0));
			return DesiredCameraPosition - ArmDir * CurrentDistanceFromCamera;
		}

	public:
		FCollisionPushNodeEvaluator()
		{
			SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::WantsPreTick);
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("PivotActorSource"), PivotActorSourceIn, T->PivotActorSource);
			Binder.BindActorInput(TEXT("PivotActor"), PivotActorIn, T->PivotActor.Get());
			Binder.BindEnumInput(TEXT("TraceCollisionChannel"), TraceCollisionChannelIn, T->TraceCollisionChannel.GetValue());
			Binder.BindInput(TEXT("bTraceUseSphere"), bTraceUseSphereIn, T->bTraceUseSphere);
			Binder.BindInput(TEXT("TraceSphereRadius"), TraceSphereRadiusIn, T->TraceSphereRadius);
			Binder.BindInput(TEXT("TraceOcclusionExemptionTime"), TraceOcclusionExemptionTimeIn, T->TraceOcclusionExemptionTime);
			Binder.BindEnumInput(TEXT("SelfCollisionChannel"), SelfCollisionChannelIn, T->SelfCollisionChannel.GetValue());
			Binder.BindInput(TEXT("SelfSphereRadius"), SelfSphereRadiusIn, T->SelfSphereRadius);
			Binder.BindInput(TEXT("SelfSphereDistanceOffsetFromCenter"), SelfSphereDistanceOffsetIn, T->SelfSphereDistanceOffsetFromCenter);
			Binder.BindInput(TEXT("ExtraPushDistance"), ExtraPushDistanceIn, T->ExtraPushDistance);
			Binder.BindInput(TEXT("PullOutDelay"), PullOutDelayIn, T->PullOutDelay);
			Binder.BindInput(TEXT("bEnableWhiskerRays"), bEnableWhiskerRaysIn, T->bEnableWhiskerRays);
			Binder.BindInput(TEXT("WhiskerAngleDegrees"), WhiskerAngleDegreesIn, T->WhiskerAngleDegrees);
			Binder.BindInput(TEXT("WhiskerDistanceRatio"), WhiskerDistanceRatioIn, T->WhiskerDistanceRatio);
			Binder.BindInput(TEXT("WhiskerPullInWeight"), WhiskerPullInWeightIn, T->WhiskerPullInWeight);
			Binder.BindInput(TEXT("PivotZOffset"), PivotZOffsetIn, T->PivotZOffset);
			Binder.BindInput(TEXT("bUseBoneForDetection"), bUseBoneForDetectionIn, T->bUseBoneForDetection);
			Binder.BindInput(TEXT("BoneName"), BoneNameIn, T->BoneName);

			Binder.BindInterpolator(
				TEXT("PushInterpolator"),
				PushInterp,
				ResolveInterpolatorTemplate(TEXT("PushInterpolator"), T->PushInterpolator.Get()));
			Binder.BindInterpolator(
				TEXT("PullInterpolator"),
				PullInterp,
				ResolveInterpolatorTemplate(TEXT("PullInterpolator"), T->PullInterpolator.Get()));

			Binder.BindOutput(TEXT("CollisionCompressionAlpha"), CompressionAlphaOut);
		}

		virtual void OnInitialize() override
		{
			PushInterp.ResetState();
			PullInterp.ResetState();
			SkeletalMeshComponentForPivotActor.Reset();
			LastResolvedPivotActor.Reset();
			bHasOriginalCameraPosition = false;
			bHasWarnedMissingPivot = false;
			OriginalCameraPosition = FVector::ZeroVector;
			LastOutputCameraPosition = FVector::ZeroVector;
			ElapsedExemptionTime = 0.0;
			ElapsedPullOutDelay = 0.0;
			CurrentDistanceFromCamera = 0.0;
			SelfHitResultsScratch.Reset();
			ActorsToIgnoreWeak.Reset();
			ResolvedActorsToIgnore.Reset();

			if (UWorld* World = GetWorld())
			{
				for (const TSoftClassPtr<AActor>& ActorType : GetNodeTemplate()->ActorTypesToIgnore)
				{
					if (!ActorType.IsValid())
					{
						continue;
					}
					TArray<AActor*> Found;
					UGameplayStatics::GetAllActorsOfClass(World, ActorType.Get(), Found);
					ActorsToIgnoreWeak.Reserve(ActorsToIgnoreWeak.Num() + Found.Num());
					for (AActor* Ignored : Found)
					{
						ActorsToIgnoreWeak.Add(Ignored);
					}
				}
			}
		}

		virtual void OnPreTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			if (bHasOriginalCameraPosition)
			{
				OutCameraPose.Position = OriginalCameraPosition;
			}
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			FVector DesiredCameraPosition = CurrentCameraPose.Position;
			if (bHasOriginalCameraPosition && CurrentCameraPose.Position.Equals(LastOutputCameraPosition, 1e-3))
			{
				DesiredCameraPosition = OriginalCameraPosition;
			}
			else
			{
				OriginalCameraPosition = DesiredCameraPosition;
				bHasOriginalCameraPosition = true;
			}

			AActor* InPivotActor = ComposableCameraSystem::ResolveActorInput(
				PivotActorSourceIn.Get(DB),
				PivotActorIn.Get(DB),
				GetOwningPlayerCameraManager(),
				GetEvaluationContextOwner());
			if (!IsValid(InPivotActor))
			{
				CompressionAlphaOut.Write(DB, 0.f);
				if (!bHasWarnedMissingPivot)
				{
					bHasWarnedMissingPivot = true;
					UE_LOG(LogComposableCameraSystem, Warning, TEXT("Cannot find a valid pivot actor for collision push."));
				}
				return;
			}
			bHasWarnedMissingPivot = false;

			ResolveSkelMeshForPivotActor(InPivotActor, SkeletalMeshComponentForPivotActor, LastResolvedPivotActor);
			USkeletalMeshComponent* PivotSkelMesh = SkeletalMeshComponentForPivotActor.Get();
			const FName Bone = BoneNameIn.Get(DB);

			FVector PivotPosition = FVector::ZeroVector;
			if (bUseBoneForDetectionIn.Get(DB) && IsValid(PivotSkelMesh) && !Bone.IsNone() && PivotSkelMesh->DoesSocketExist(Bone))
			{
				PivotPosition = PivotSkelMesh->GetSocketLocation(Bone);
			}
			else
			{
				PivotPosition = InPivotActor->GetActorLocation() + FVector(0.0, 0.0, PivotZOffsetIn.Get(DB));
			}

			float AlphaOut = 0.f;
			if (UWorld* World = GetWorld())
			{
				const FComposableCameraHitResult HitResult = RunCollisionQueries(
					World, DB, DeltaTime, PivotPosition, DesiredCameraPosition, CurrentCameraPose.Rotation, InPivotActor);
				OutCameraPose.Position = SolveArmCompression(
					DB, DeltaTime, PivotPosition, DesiredCameraPosition, HitResult, AlphaOut);
				LastOutputCameraPosition = OutCameraPose.Position;
			}
			CompressionAlphaOut.Write(DB, AlphaOut);
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (CVarShowCollisionPushGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}

			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			constexpr uint8 KForeground = 1;
			const FColor TraceColor = bLastTraceBlocked
				? FComposableCameraViewportDebugColors::CollisionPushBlocked()
				: FComposableCameraViewportDebugColors::CollisionPushClear();

			if (bViewerIsOutsideCamera)
			{
				Draw.DrawLine(LastTraceStart, LastTraceEnd, TraceColor, /*Thickness=*/0.f, KForeground);
			}

			if (bTraceUseSphereIn.Get(DB))
			{
				Draw.DrawSphere(
					LastTraceStart, static_cast<float>(TraceSphereRadiusIn.Get(DB)),
					TraceColor, /*Alpha=*/90, KForeground, /*bSolid=*/true,
					/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Collision Trace"));
			}
			else
			{
				Draw.DrawPoint(LastTraceStart, TraceColor, /*Size=*/8.f, KForeground);
			}

			if (bLastTraceBlocked)
			{
				Draw.DrawSphere(
					LastTraceHitLocation, /*Radius=*/5.f, FComposableCameraViewportDebugColors::CollisionPushHit(),
					/*Alpha=*/140, KForeground, /*bSolid=*/true,
					/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Collision Hit"));
			}

			if (bViewerIsOutsideCamera)
			{
				Draw.DrawSphere(
					LastSelfSphereCenter, static_cast<float>(SelfSphereRadiusIn.Get(DB)),
					FComposableCameraViewportDebugColors::CollisionPushSelf(),
					/*Alpha=*/60, KForeground, /*bSolid=*/true,
					/*Segments=*/16, /*Thickness=*/0.0f, TEXT("Collision Self"));
			}
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraCollisionPushNode, FCollisionPushNodeEvaluator)
