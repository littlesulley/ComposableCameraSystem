// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraImpulseResolutionNode.h"

#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "ComposableCameraSystemModule.h"
#include "Engine/OverlapResult.h"
#include "Engine/World.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "Utils/ComposableCameraImpulseShapeInterface.h"

namespace
{
	static FVector GatherCombinedImpulseForce(
		UWorld* World,
		const FVector& QueryPosition,
		const TArray<TWeakObjectPtr<AActor>>& ManualShapes,
		TArray<FOverlapResult>& OverlapScratch)
	{
		FVector CombinedForce = FVector::ZeroVector;
		TArray<AActor*, TInlineAllocator<8>> EvaluatedActors;

		auto TryAccumulateActor = [&](AActor* Actor)
		{
			if (!IsValid(Actor) || EvaluatedActors.Contains(Actor))
			{
				return;
			}
			if (IComposableCameraImpulseShapeInterface* Shape = Cast<IComposableCameraImpulseShapeInterface>(Actor))
			{
				EvaluatedActors.Add(Actor);
				CombinedForce += Shape->GetForce(QueryPosition);
			}
		};

		for (const TWeakObjectPtr<AActor>& WeakActor : ManualShapes)
		{
			TryAccumulateActor(WeakActor.Get());
		}

		if (World)
		{
			OverlapScratch.Reset();
			const FCollisionQueryParams QueryParams(SCENE_QUERY_STAT(ComposableCameraImpulseOverlap), false);
			const FCollisionObjectQueryParams ObjectParams(FCollisionObjectQueryParams::AllObjects);
			World->OverlapMultiByObjectType(
				OverlapScratch,
				QueryPosition,
				FQuat::Identity,
				ObjectParams,
				FCollisionShape::MakeSphere(10.0f),
				QueryParams);

			for (const FOverlapResult& Overlap : OverlapScratch)
			{
				TryAccumulateActor(Overlap.GetActor());
			}
			OverlapScratch.Reset();
		}

		return CombinedForce;
	}
}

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
		return !WeakActor.IsValid() || WeakActor.Get() == Shape;
	});
}

void UComposableCameraImpulseResolutionNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	Interpolator_T = Interpolator ? Interpolator->BuildVector3dInterpolator() : nullptr;
	RawVelocity = FVector::ZeroVector;
	OldVelocity = FVector::ZeroVector;
	ImpulseOffset = FVector::ZeroVector;
	LastOutputPosition = FVector::ZeroVector;
	bHasLastOutput = false;

	if (!IsGarbageCollecting() && IsValid(Sphere))
	{
		Sphere->DestroyComponent();
	}
	Sphere = nullptr;
}

void UComposableCameraImpulseResolutionNode::OnPreTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	if (FComposableCameraNodeEvaluator* StandaloneEval = EnsureStandaloneNodeEvaluator())
	{
		StandaloneEval->PreTick(DeltaTime, CurrentCameraPose, OutCameraPose);
		return;
	}

	if (bHasLastOutput && OutCameraPose.Position.Equals(LastOutputPosition, 1e-3))
	{
		OutCameraPose.Position -= ImpulseOffset;
		bHasLastOutput = false;
	}
}

void UComposableCameraImpulseResolutionNode::OnTickNode_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	FVector BasePosition = CurrentCameraPose.Position;
	if (bHasLastOutput && CurrentCameraPose.Position.Equals(LastOutputPosition, 1e-3))
	{
		BasePosition -= ImpulseOffset;
	}

	for (int32 i = ImpulseShapeActors.Num() - 1; i >= 0; --i)
	{
		AActor* Actor = ImpulseShapeActors[i].Get();
		if (!IsValid(Actor) || !Cast<IComposableCameraImpulseShapeInterface>(Actor))
		{
			ImpulseShapeActors.RemoveAtSwap(i, EAllowShrinking::No);
		}
	}

	TArray<FOverlapResult> LocalOverlaps;
	const FVector QueryPosition = BasePosition + ImpulseOffset;
	const FVector CombinedForce = GatherCombinedImpulseForce(GetWorld(), QueryPosition, ImpulseShapeActors, LocalOverlaps);

	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
	const float SafeDamping = FMath::IsFinite(VelocityDamping) ? FMath::Max(0.f, VelocityDamping) : 0.f;
	const float Decay = FMath::Exp(-SafeDamping * SafeDeltaTime);
	RawVelocity = (RawVelocity + CombinedForce * SafeDeltaTime) * Decay;

	FVector NewVelocity = RawVelocity;
	if (Interpolator_T)
	{
		Interpolator_T->Reset(OldVelocity, RawVelocity);
		NewVelocity = Interpolator_T->Run(SafeDeltaTime);
	}
	OldVelocity = NewVelocity;

	ImpulseOffset = (ImpulseOffset + NewVelocity * SafeDeltaTime) * Decay;
	OutCameraPose.Position = BasePosition + ImpulseOffset;
	LastOutputPosition = OutCameraPose.Position;
	bHasLastOutput = true;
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
void UComposableCameraImpulseResolutionNode::OnLiveEditRefresh(FName /*PropertyName*/)
{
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

namespace
{
	class FImpulseResolutionNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraImpulseResolutionNode>
	{
		TComposableCameraNodeInput<float> VelocityDampingIn;
		TComposableCameraNodeInterpolatorInput<FVector> VelocityInterp;

		TArray<FOverlapResult> OverlapScratch;
		FVector RawVelocity = FVector::ZeroVector;
		FVector OldVelocity = FVector::ZeroVector;
		FVector ImpulseOffset = FVector::ZeroVector;
		FVector LastOutputPosition = FVector::ZeroVector;
		bool bHasLastOutput = false;

	public:
		FImpulseResolutionNodeEvaluator()
		{
			SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::WantsPreTick);
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("VelocityDamping"), VelocityDampingIn, T->VelocityDamping);
			Binder.BindInterpolator(
				TEXT("Interpolator"),
				VelocityInterp,
				ResolveInterpolatorTemplate(TEXT("Interpolator"), T->Interpolator.Get()));
		}

		virtual void OnInitialize() override
		{
			VelocityInterp.ResetState();
			OverlapScratch.Reset();
			RawVelocity = FVector::ZeroVector;
			OldVelocity = FVector::ZeroVector;
			ImpulseOffset = FVector::ZeroVector;
			LastOutputPosition = FVector::ZeroVector;
			bHasLastOutput = false;
		}

		virtual void OnPreTick(
			float /*DeltaTime*/,
			const FComposableCameraPose& /*CurrentPose*/,
			FComposableCameraPose& OutPose) override
		{
			if (bHasLastOutput && OutPose.Position.Equals(LastOutputPosition, 1e-3))
			{
				OutPose.Position -= ImpulseOffset;
				bHasLastOutput = false;
			}
		}

		virtual void OnTick(
			float DeltaTime,
			const FComposableCameraPose& CurrentCameraPose,
			FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const auto* T = GetNodeTemplate();

			FVector BasePosition = CurrentCameraPose.Position;
			if (bHasLastOutput && CurrentCameraPose.Position.Equals(LastOutputPosition, 1e-3))
			{
				BasePosition -= ImpulseOffset;
			}

			const FVector QueryPosition = BasePosition + ImpulseOffset;
			const FVector CombinedForce = GatherCombinedImpulseForce(
				GetWorld(),
				QueryPosition,
				T->GetRegisteredImpulseShapes(),
				OverlapScratch);

			const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
			const float RawDamping = VelocityDampingIn.Get(DB);
			const float SafeDamping = FMath::IsFinite(RawDamping) ? FMath::Max(0.f, RawDamping) : 0.f;
			const float Decay = FMath::Exp(-SafeDamping * SafeDeltaTime);

			RawVelocity = (RawVelocity + CombinedForce * SafeDeltaTime) * Decay;
			const FVector EffectiveVelocity = VelocityInterp.Run(DB, OldVelocity, RawVelocity, SafeDeltaTime);
			OldVelocity = EffectiveVelocity;

			ImpulseOffset = (ImpulseOffset + EffectiveVelocity * SafeDeltaTime) * Decay;
			OutCameraPose.Position = BasePosition + ImpulseOffset;
			LastOutputPosition = OutCameraPose.Position;
			bHasLastOutput = true;
		}

		virtual void OnEvaluationStopped() override
		{
			OverlapScratch.Reset();
		}

		virtual void OnTeardown() override
		{
			OverlapScratch.Reset();
			bHasLastOutput = false;
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraImpulseResolutionNode, FImpulseResolutionNodeEvaluator)
