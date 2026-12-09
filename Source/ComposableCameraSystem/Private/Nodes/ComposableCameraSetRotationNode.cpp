// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraSetRotationNode.h"

#include "ComposableCameraSystemModule.h"
#include "GameFramework/Actor.h"
#include "Kismet/KismetMathLibrary.h"

namespace
{
	FRotator ApplySetRotationOffset(const FRotator& BaseRotation, const FRotator& RotationOffset)
	{
		const FQuat WorldYawQuat = FRotator(0.f, RotationOffset.Yaw, 0.f).Quaternion();
		const FQuat BaseQuat = BaseRotation.Quaternion();
		const FQuat LocalPitchRollQuat = FRotator(RotationOffset.Pitch, 0.f, RotationOffset.Roll).Quaternion();
		return (WorldYawQuat * BaseQuat * LocalPitchRollQuat).GetNormalized().Rotator();
	}

	bool TryResolveSetRotationContext(
		const AComposableCameraPlayerCameraManager* PCM,
		const UObject* ContextOwner,
		EComposableCameraSetRotationSource RotationSource,
		EComposableCameraActorInputSource RotationActorSource,
		AActor* RotationActor,
		EComposableCameraActorInputSource FirstActorSource,
		AActor* FirstActor,
		EComposableCameraActorInputSource SecondActorSource,
		AActor* SecondActor,
		const FVector& RotationVector,
		const FRotator& Rotation,
		const FRotator& RotationOffset,
		FRotator& OutRotation,
		bool bShouldLogWarning = true)
	{
		switch (RotationSource)
		{
		case EComposableCameraSetRotationSource::FromActor:
			{
				AActor* EffectiveRotationActor = ComposableCameraSystem::ResolveActorInput(
					RotationActorSource,
					RotationActor,
					PCM,
					ContextOwner);
				if (IsValid(EffectiveRotationActor))
				{
					OutRotation = UKismetMathLibrary::MakeRotFromX(EffectiveRotationActor->GetActorForwardVector());
					break;
				}

				if (bShouldLogWarning)
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("SetRotation: RotationSource=FromActor but resolved actor is null; preserving upstream rotation."));
				}
				return false;
			}

		case EComposableCameraSetRotationSource::FromTwoActors:
			{
				AActor* EffectiveFirstActor = ComposableCameraSystem::ResolveActorInput(
					FirstActorSource,
					FirstActor,
					PCM,
					ContextOwner);
				AActor* EffectiveSecondActor = ComposableCameraSystem::ResolveActorInput(
					SecondActorSource,
					SecondActor,
					PCM,
					ContextOwner);
				if (!IsValid(EffectiveFirstActor) || !IsValid(EffectiveSecondActor))
				{
					if (bShouldLogWarning)
					{
						UE_LOG(LogComposableCameraSystem, Warning,
							TEXT("SetRotation: RotationSource=FromTwoActors but one or both actors are null; preserving upstream rotation."));
					}
					return false;
				}

				const FVector Direction = EffectiveSecondActor->GetActorLocation() - EffectiveFirstActor->GetActorLocation();
				if (!Direction.IsNearlyZero())
				{
					OutRotation = UKismetMathLibrary::MakeRotFromX(Direction);
					break;
				}

				if (bShouldLogWarning)
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("SetRotation: RotationSource=FromTwoActors but actor positions are identical; preserving upstream rotation."));
				}
				return false;
			}

		case EComposableCameraSetRotationSource::FromVector:
			if (!RotationVector.IsNearlyZero())
			{
				OutRotation = UKismetMathLibrary::MakeRotFromX(RotationVector);
				break;
			}

			if (bShouldLogWarning)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("SetRotation: RotationSource=FromVector but RotationVector is zero; preserving upstream rotation."));
			}
			return false;

		case EComposableCameraSetRotationSource::FromRotator:
			OutRotation = Rotation;
			break;

		default:
			return false;
		}

		OutRotation = ApplySetRotationOffset(OutRotation, RotationOffset);
		return true;
	}

	bool TryResolveSetRotation(
		const UComposableCameraCameraNodeBase* Node,
		EComposableCameraSetRotationSource RotationSource,
		EComposableCameraActorInputSource RotationActorSource,
		AActor* RotationActor,
		EComposableCameraActorInputSource FirstActorSource,
		AActor* FirstActor,
		EComposableCameraActorInputSource SecondActorSource,
		AActor* SecondActor,
		const FVector& RotationVector,
		const FRotator& Rotation,
		const FRotator& RotationOffset,
		FRotator& OutRotation,
		bool bShouldLogWarning = true)
	{
		return TryResolveSetRotationContext(
			Node ? Node->GetOwningPlayerCameraManager() : nullptr,
			Node,
			RotationSource,
			RotationActorSource,
			RotationActor,
			FirstActorSource,
			FirstActor,
			SecondActorSource,
			SecondActor,
			RotationVector,
			Rotation,
			RotationOffset,
			OutRotation,
			bShouldLogWarning);
	}

	void DeclareSetRotationPins(
		TArray<FComposableCameraNodePinDeclaration>& OutPins,
		EComposableCameraSetRotationSource RotationSource,
		EComposableCameraActorInputSource RotationActorSource,
		EComposableCameraActorInputSource FirstActorSource,
		EComposableCameraActorInputSource SecondActorSource,
		const FVector& RotationVector,
		const FRotator& Rotation,
		const FRotator& RotationOffset)
	{
		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("RotationSource");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationSource", "Rotation Source");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Enum;
			PinDecl.EnumType = StaticEnum<EComposableCameraSetRotationSource>();
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(RotationSource)) : FString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationSourceTip", "Selects whether camera rotation is set from an actor, two actors, vector, or rotator.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("RotationActorSource");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationActorSource", "Rotation Actor Source");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Enum;
			PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(RotationActorSource)) : FString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationActorSourceTip", "Selects whether RotationActor comes from an explicit actor or the controller's controlled pawn.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("RotationActor");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationActor", "Rotation Actor");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Actor;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationActorTip", "Actor whose forward vector defines the replacement rotation.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("FirstActorSource");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "FirstActorSource", "First Actor Source");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Enum;
			PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(FirstActorSource)) : FString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "FirstActorSourceTip", "Selects whether FirstActor comes from an explicit actor or the controller's controlled pawn.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("FirstActor");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "FirstActor", "First Actor");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Actor;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "FirstActorTip", "First endpoint for FromTwoActors.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("SecondActorSource");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "SecondActorSource", "Second Actor Source");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Enum;
			PinDecl.EnumType = StaticEnum<EComposableCameraActorInputSource>();
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(SecondActorSource)) : FString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "SecondActorSourceTip", "Selects whether SecondActor comes from an explicit actor or the controller's controlled pawn.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("SecondActor");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "SecondActor", "Second Actor");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Actor;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "SecondActorTip", "Second endpoint for FromTwoActors.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("RotationVector");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationVector", "Rotation Vector");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Vector3D;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = RotationVector.ToString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationVectorTip", "Forward vector used to build the replacement rotation.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("Rotation");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "Rotation", "Rotation");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Rotator;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = Rotation.ToString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationTip", "Literal replacement rotation.");
			OutPins.Add(PinDecl);
		}

		{
			FComposableCameraNodePinDeclaration PinDecl;
			PinDecl.PinName = TEXT("RotationOffset");
			PinDecl.DisplayName = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationOffset", "Rotation Offset");
			PinDecl.Direction = EComposableCameraPinDirection::Input;
			PinDecl.PinType = EComposableCameraPinType::Rotator;
			PinDecl.bRequired = false;
			PinDecl.bDefaultAsPin = false;
			PinDecl.DefaultValueString = RotationOffset.ToString();
			PinDecl.Tooltip = NSLOCTEXT("UComposableCameraSetRotationNode", "RotationOffsetTip", "Additional rotation applied after the base rotation is resolved. Yaw uses world Z; pitch and roll use the resolved local rotation.");
			OutPins.Add(PinDecl);
		}
	}
}

void UComposableCameraSetRotationNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();
	bHasWarnedInvalidSource = false;
}

void UComposableCameraSetRotationNode::OnTickNode_Implementation(
	float /*DeltaTime*/, const FComposableCameraPose& /*CurrentCameraPose*/, FComposableCameraPose& OutCameraPose)
{
	FRotator TargetRotation;
	if (TryResolveSetRotation(
		this,
		RotationSource,
		RotationActorSource,
		RotationActor.Get(),
		FirstActorSource,
		FirstActor.Get(),
		SecondActorSource,
		SecondActor.Get(),
		RotationVector,
		Rotation,
		RotationOffset,
		TargetRotation,
		!bHasWarnedInvalidSource))
	{
		bHasWarnedInvalidSource = false;
		OutCameraPose.Rotation = TargetRotation;
	}
	else
	{
		bHasWarnedInvalidSource = true;
	}
}

void UComposableCameraSetRotationNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	DeclareSetRotationPins(
		OutPins,
		RotationSource,
		RotationActorSource,
		FirstActorSource,
		SecondActorSource,
		RotationVector,
		Rotation,
		RotationOffset);
}

void UComposableCameraBeginPlaySetRotationNode::ExecuteBeginPlay()
{
	if (HasNativeNodeEvaluator())
	{
		Super::ExecuteBeginPlay();
		return;
	}
	ResolveAllInputPins();

	FRotator TargetRotation;
	if (!TryResolveSetRotation(
		this,
		RotationSource,
		RotationActorSource,
		RotationActor.Get(),
		FirstActorSource,
		FirstActor.Get(),
		SecondActorSource,
		SecondActor.Get(),
		RotationVector,
		Rotation,
		RotationOffset,
		TargetRotation))
	{
		return;
	}

	if (!SetEvaluatedInitialRotation(TargetRotation))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SetRotation: BeginPlay node has no owning camera or evaluator; cannot set initial rotation."));
		return;
	}

	const UObject* OwnerContext = GetEvaluationContextOwner();
	UE_LOG(LogComposableCameraSystem, Verbose,
		TEXT("SetRotation: BeginPlay wrote initial rotation %s on %s."),
		*TargetRotation.ToCompactString(),
		OwnerContext ? *OwnerContext->GetName() : TEXT("(evaluator)"));
}

void UComposableCameraBeginPlaySetRotationNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	DeclareSetRotationPins(
		OutPins,
		RotationSource,
		RotationActorSource,
		FirstActorSource,
		SecondActorSource,
		RotationVector,
		Rotation,
		RotationOffset);
}

namespace
{
	template <typename SetRotNodeClass>
	class TSetRotationNodeEvaluatorBase : public TComposableCameraNodeEvaluator<SetRotNodeClass>
	{
	protected:
		TComposableCameraNodeEnumInput<EComposableCameraSetRotationSource> RotationSourceIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> RotationActorSourceIn;
		TComposableCameraNodeActorInput<AActor> RotationActorIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> FirstActorSourceIn;
		TComposableCameraNodeActorInput<AActor> FirstActorIn;
		TComposableCameraNodeEnumInput<EComposableCameraActorInputSource> SecondActorSourceIn;
		TComposableCameraNodeActorInput<AActor> SecondActorIn;
		TComposableCameraNodeInput<FVector> RotationVectorIn;
		TComposableCameraNodeInput<FRotator> RotationIn;
		TComposableCameraNodeInput<FRotator> RotationOffsetIn;
		bool bHasWarnedInvalidSource = false;

		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const SetRotNodeClass* T = this->GetNodeTemplate();
			Binder.BindEnumInput(TEXT("RotationSource"), RotationSourceIn, T->RotationSource);
			Binder.BindEnumInput(TEXT("RotationActorSource"), RotationActorSourceIn, T->RotationActorSource);
			Binder.BindActorInput(TEXT("RotationActor"), RotationActorIn, T->RotationActor.Get());
			Binder.BindEnumInput(TEXT("FirstActorSource"), FirstActorSourceIn, T->FirstActorSource);
			Binder.BindActorInput(TEXT("FirstActor"), FirstActorIn, T->FirstActor.Get());
			Binder.BindEnumInput(TEXT("SecondActorSource"), SecondActorSourceIn, T->SecondActorSource);
			Binder.BindActorInput(TEXT("SecondActor"), SecondActorIn, T->SecondActor.Get());
			Binder.BindInput(TEXT("RotationVector"), RotationVectorIn, T->RotationVector);
			Binder.BindInput(TEXT("Rotation"), RotationIn, T->Rotation);
			Binder.BindInput(TEXT("RotationOffset"), RotationOffsetIn, T->RotationOffset);
		}

		virtual void OnInitialize() override
		{
			bHasWarnedInvalidSource = false;
		}

		bool ResolveTargetRotation(FRotator& OutRotation, bool bShouldLogWarning) const
		{
			FComposableCameraRuntimeDataBlock* DB = this->GetDataBlock();
			return TryResolveSetRotationContext(
				this->GetOwningPlayerCameraManager(),
				this->GetEvaluationContextOwner(),
				RotationSourceIn.Get(DB),
				RotationActorSourceIn.Get(DB),
				RotationActorIn.Get(DB),
				FirstActorSourceIn.Get(DB),
				FirstActorIn.Get(DB),
				SecondActorSourceIn.Get(DB),
				SecondActorIn.Get(DB),
				RotationVectorIn.Get(DB),
				RotationIn.Get(DB),
				RotationOffsetIn.Get(DB),
				OutRotation,
				bShouldLogWarning);
		}
	};

	class FSetRotationNodeEvaluator : public TSetRotationNodeEvaluatorBase<UComposableCameraSetRotationNode>
	{
	protected:
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FRotator TargetRotation;
			if (ResolveTargetRotation(TargetRotation, !bHasWarnedInvalidSource))
			{
				bHasWarnedInvalidSource = false;
				OutCameraPose.Rotation = TargetRotation;
			}
			else
			{
				bHasWarnedInvalidSource = true;
			}
		}
	};

	class FBeginPlaySetRotationNodeEvaluator : public TSetRotationNodeEvaluatorBase<UComposableCameraBeginPlaySetRotationNode>
	{
	protected:
		virtual void OnExecuteBeginPlay() override
		{
			FRotator TargetRotation;
			if (!ResolveTargetRotation(TargetRotation, /*bShouldLogWarning=*/true))
			{
				return;
			}
			if (!SetEvaluatedInitialRotation(TargetRotation))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("SetRotation: BeginPlay node has no owning camera or evaluator; cannot set initial rotation."));
				return;
			}
			const UObject* OwnerContext = GetEvaluationContextOwner();
			UE_LOG(LogComposableCameraSystem, Verbose,
				TEXT("SetRotation: BeginPlay wrote initial rotation %s on %s."),
				*TargetRotation.ToCompactString(),
				OwnerContext ? *OwnerContext->GetName() : TEXT("(evaluator)"));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraSetRotationNode, FSetRotationNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraBeginPlaySetRotationNode, FBeginPlaySetRotationNodeEvaluator)
