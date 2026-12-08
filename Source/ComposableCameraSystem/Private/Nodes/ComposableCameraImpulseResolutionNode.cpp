// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraImpulseResolutionNode.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Engine/World.h"
#include "GameFramework/WorldSettings.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Utils/ComposableCameraImpulseShapeInterface.h"

void UComposableCameraImpulseResolutionNode::AddImpulseShape(AActor* Shape)
{
	if (!IsValid(Shape))
	{
		return;
	}
	if (!Shape->GetClass()->ImplementsInterface(UComposableCameraImpulseShapeInterface::StaticClass()))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("AddImpulseShape: actor '%s' does not implement IComposableCameraImpulseShapeInterface. Rejected."),
			*Shape->GetName());
		return;
	}
	// AddUnique on a TWeakObjectPtr<AActor> compares the underlying pointer,
	// so a re-entered overlap on the same actor stays a single entry.
	ImpulseShapeActors.AddUnique(Shape);
}

void UComposableCameraImpulseResolutionNode::RemoveImpulseShape(AActor* Shape)
{
	if (!Shape)
	{
		return;
	}
	ImpulseShapeActors.RemoveAll([Shape](const TWeakObjectPtr<AActor>& WeakActor)
	{
		// Drop both the matching actor AND any incidentally-stale entries
		// while we're walking. Keeps the array small over long sessions
		// where End-Overlap fires were missed.
		return !WeakActor.IsValid() || WeakActor.Get() == Shape;
	});
}

void UComposableCameraImpulseResolutionNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	Interpolator_T = Interpolator ? Interpolator->BuildVector3dInterpolator() : nullptr;
	RawVelocity = FVector::ZeroVector;
	OldVelocity = FVector::ZeroVector;

	AActor* HostActor = OwningPlayerCameraManager.Get();
	if (!IsValid(HostActor))
	{
		if (const UObject* CtxOwner = GetEvaluationContextOwner())
		{
			HostActor = const_cast<AActor*>(Cast<AActor>(CtxOwner));
			if (!IsValid(HostActor))
			{
				HostActor = CtxOwner->GetTypedOuter<AActor>();
			}
		}
	}
	if (!IsValid(HostActor))
	{
		if (UWorld* World = GetWorld())
		{
			HostActor = World->GetWorldSettings();
		}
	}

	if (IsValid(HostActor))
	{
		if (!IsValid(Sphere))
		{
			UComposableCameraImpulseSphereComponent* ImpulseSphere =
				NewObject<UComposableCameraImpulseSphereComponent>(HostActor);
			ImpulseSphere->OwningImpulseNode = this;
			ImpulseSphere->SetAbsolute(true, true, true);
			ImpulseSphere->InitSphereRadius(10.0f);
			ImpulseSphere->SetGenerateOverlapEvents(true);
			ImpulseSphere->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			ImpulseSphere->SetCollisionResponseToAllChannels(ECR_Overlap);
			if (USceneComponent* HostRoot = HostActor->GetRootComponent())
			{
				ImpulseSphere->AttachToComponent(
					HostRoot,
					FAttachmentTransformRules::KeepWorldTransform);
			}
			HostActor->AddOwnedComponent(ImpulseSphere);
			ImpulseSphere->SetWorldLocation(GetEvaluatedCameraPose().Position);
			ImpulseSphere->RegisterComponent();
			Sphere = ImpulseSphere;
		}
		else
		{
			if (UComposableCameraImpulseSphereComponent* ImpulseSphere = Cast<UComposableCameraImpulseSphereComponent>(Sphere))
			{
				ImpulseSphere->OwningImpulseNode = this;
			}
			Sphere->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		}
	}
}

void UComposableCameraImpulseResolutionNode::OnTickNode_Implementation(float DeltaTime,
                                                                       const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	if (IsValid(Sphere))
	{
		if (Sphere->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
		{
			Sphere->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		}
		Sphere->SetWorldLocation(CurrentCameraPose.Position, /*bSweep=*/false, nullptr, ETeleportType::TeleportPhysics);
	}

	FVector CombinedForce = FVector::ZeroVector;

	// Iterate backwards so RemoveAtSwap-while-prune doesn't skip entries.
	// Resolve each weak in place: dead->drop (covers missed EndOverlap on
	// actor destruction / streaming-out); alive but interface gone->drop;
	// alive + interface ->call GetForce.
	for (int32 i = ImpulseShapeActors.Num() - 1; i >= 0; --i)
	{
		AActor* Actor = ImpulseShapeActors[i].Get();
		if (!IsValid(Actor))
		{
			ImpulseShapeActors.RemoveAtSwap(i, EAllowShrinking::No);
			continue;
		}
		IComposableCameraImpulseShapeInterface* Shape =
			Cast<IComposableCameraImpulseShapeInterface>(Actor);
		if (!Shape)
		{
			// Class no longer implements the interface (hot-reload / class
			// reinstancing edge case). Prune.
			ImpulseShapeActors.RemoveAtSwap(i, EAllowShrinking::No);
			continue;
		}
		CombinedForce += Shape->GetForce(CurrentCameraPose.Position);
	}

	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
	const float Decay = FMath::Exp(-FMath::Max(0.f, VelocityDamping) * SafeDeltaTime);
	RawVelocity = (RawVelocity + CombinedForce * SafeDeltaTime) * Decay;

	FVector NewVelocity = RawVelocity;
	if (Interpolator_T)
	{
		Interpolator_T->Reset(OldVelocity, RawVelocity);
		NewVelocity = Interpolator_T->Run(SafeDeltaTime);
	}
	
	OutCameraPose.Position += NewVelocity * SafeDeltaTime;
	OldVelocity = NewVelocity;
}

void UComposableCameraImpulseResolutionNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// Input: VelocityDamping
	PinDecl.PinName = TEXT("VelocityDamping");
	PinDecl.DisplayName = NSLOCTEXT("UComposableCameraImpulseResolutionNode", "VelocityDamping", "Velocity Damping");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(VelocityDamping);
	PinDecl.Tooltip = NSLOCTEXT("UComposableCameraImpulseResolutionNode", "VelocityDampingTip", "Controls camera movement speed (default from UPROPERTY).");
	OutPins.Add(PinDecl);
}

#if WITH_EDITOR
void UComposableCameraImpulseResolutionNode::OnLiveEditRefresh(FName PropertyName)
{
	// Keep the collision component and overlap registrations. Only rebuild configuration.
	Interpolator_T = Interpolator ? Interpolator->BuildVector3dInterpolator() : nullptr;
}
#endif

void UComposableCameraImpulseResolutionNode::OnEvaluationStopped()
{
	if (!IsGarbageCollecting() && IsValid(Sphere))
	{
		Sphere->SetCollisionEnabled(ECollisionEnabled::NoCollision);
	}
	Super::OnEvaluationStopped();
}

void UComposableCameraImpulseResolutionNode::OnTeardown()
{
	if (!IsGarbageCollecting() && IsValid(Sphere))
	{
		Sphere->DestroyComponent();
	}
	Sphere = nullptr;
	ImpulseShapeActors.Reset();
	Super::OnTeardown();
}

void UComposableCameraImpulseResolutionNode::BeginDestroy()
{
	Sphere = nullptr;
	Super::BeginDestroy();
}
