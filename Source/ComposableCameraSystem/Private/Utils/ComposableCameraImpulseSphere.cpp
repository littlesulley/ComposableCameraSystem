// Copyright 2026 Sulley. All Rights Reserved.

#include "Utils/ComposableCameraImpulseSphere.h"

#include "Components/SphereComponent.h"


AComposableCameraImpulseSphere::AComposableCameraImpulseSphere()
{
	SphereComponent = CreateDefaultSubobject<USphereComponent>(TEXT("SphereComponent"));
	RootComponent = SphereComponent;
	SphereComponent->InitSphereRadius(Radius);
	SphereComponent->SetSphereRadius(Radius);
	SphereComponent->SetGenerateOverlapEvents(true);
	SphereComponent->OnComponentBeginOverlap.AddDynamic(this, &IComposableCameraImpulseShapeInterface::BindToOnComponentBeginOverlap);
	SphereComponent->OnComponentEndOverlap.AddDynamic(this, &IComposableCameraImpulseShapeInterface::BindToOnComponentEndOverlap);
}

FVector AComposableCameraImpulseSphere::GetForce(const FVector& CameraPosition)
{
	const FVector Origin = GetOrigin();
	FVector Direction = CameraPosition - Origin;
	const float Distance = static_cast<float>(Direction.Length());
	if (!Direction.Normalize())
	{
		Direction = GetActorForwardVector().GetSafeNormal();
		if (Direction.IsNearlyZero())
		{
			Direction = FVector::ForwardVector;
		}
	}

	float ForceMag = 0.f;
	if (const FRichCurve* Curve = ForceCurve.GetRichCurveConst())
	{
		ForceMag = Curve->Eval(Distance);
	}

	return Direction * ForceMag;
}

FVector AComposableCameraImpulseSphere::GetOrigin()
{
	return SphereComponent->GetComponentLocation();
}

#if WITH_EDITOR
void AComposableCameraImpulseSphere::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.Property != nullptr)
	{
		const FName PropertyName(PropertyChangedEvent.Property->GetName());
		if (PropertyName == GET_MEMBER_NAME_CHECKED(AComposableCameraImpulseSphere, Radius))
		{
			SphereComponent->SetSphereRadius(Radius);
		}
	}
}
#endif

