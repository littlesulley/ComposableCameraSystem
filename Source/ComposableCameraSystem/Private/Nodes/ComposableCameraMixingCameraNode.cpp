// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraMixingCameraNode.h"

#include <algorithm>

#include "Algo/MaxElement.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Math/ComposableCameraMath.h"
#include "Misc/ScopeExit.h"

namespace
{
	constexpr int32 MixingCameraMaxNestingDepth = 8;

	struct FMixingCameraInitRecursionState
	{
		TArray<const UComposableCameraTypeAsset*, TInlineAllocator<16>> ActiveTypeAssets;
		TArray<const UClass*, TInlineAllocator<16>> ActiveCameraClasses;
		int32 CurrentDepth = 0;

		static FMixingCameraInitRecursionState& Get()
		{
			thread_local FMixingCameraInitRecursionState State;
			return State;
		}
	};

	bool BuildMixingChild(
		TArray<TSharedPtr<FComposableCameraEvaluator>>& Children,
		const TSharedRef<FComposableCameraEvaluator>& Child,
		const FComposableCameraMixingCameraNodeCameraDefinition& Definition)
	{
		// Both mixers trace children through this array. Initialization can collect
		// garbage or tear down the mixer before Build or BeginPlay returns.
		const int32 Index = Children.Add(Child);
		auto IsCurrentChild = [&] { return Children.IsValidIndex(Index) && Children[Index] == Child; };
		if (Definition.CameraTypeAsset)
		{
			Child->BuildFromTypeAsset(Definition.CameraTypeAsset.Get(), FComposableCameraParameterBlock{});
		}
		else
		{
			Child->BuildFromCameraClass(Definition.CameraClass);
		}
		if (!IsCurrentChild()) return false;
		Child->BeginPlayEvaluator();
		return IsCurrentChild();
	}
}

void UComposableCameraMixingCameraNode::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraMixingCameraNode* This = CastChecked<UComposableCameraMixingCameraNode>(InThis);
	for (TSharedPtr<FComposableCameraEvaluator>& Child : This->ChildEvaluators)
	{
		if (Child.IsValid())
		{
			Child->AddReferencedObjects(Collector);
		}
	}
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraMixingCameraNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	OnTeardown();
	bHasWarnedWeightCountMismatch = false;

	if (!OwningPlayerCameraManager)
	{
		return;
	}

	FMixingCameraInitRecursionState& RecursionState = FMixingCameraInitRecursionState::Get();
	const UComposableCameraTypeAsset* OwnerTypeAsset = OwningEvaluator
		? OwningEvaluator->SourceTypeAsset.Get()
		: GetTypedOuter<UComposableCameraTypeAsset>();
	const UClass* OwnerCameraClass = OwningEvaluator
		? OwningEvaluator->SourceCameraClass.Get()
		: nullptr;
	const bool bPushedOwnerAsset = OwnerTypeAsset && !RecursionState.ActiveTypeAssets.Contains(OwnerTypeAsset);
	if (bPushedOwnerAsset)
	{
		RecursionState.ActiveTypeAssets.Add(OwnerTypeAsset);
	}
	const bool bPushedOwnerClass = OwnerCameraClass && !RecursionState.ActiveCameraClasses.Contains(OwnerCameraClass);
	if (bPushedOwnerClass)
	{
		RecursionState.ActiveCameraClasses.Add(OwnerCameraClass);
	}
	ON_SCOPE_EXIT
	{
		if (bPushedOwnerAsset)
		{
			RecursionState.ActiveTypeAssets.RemoveSingleSwap(OwnerTypeAsset, EAllowShrinking::No);
		}
		if (bPushedOwnerClass)
		{
			RecursionState.ActiveCameraClasses.RemoveSingleSwap(OwnerCameraClass, EAllowShrinking::No);
		}
	};

	ChildEvaluators.Reserve(Cameras.Num());
	for (const FComposableCameraMixingCameraNodeCameraDefinition& Definition : Cameras)
	{
		if (!Definition.CameraTypeAsset && !*Definition.CameraClass)
		{
			ChildEvaluators.Add(nullptr);
			continue;
		}

		const UComposableCameraTypeAsset* ChildTypeAsset = Definition.CameraTypeAsset.Get();
		const UClass* ChildCameraClass = ChildTypeAsset ? nullptr : Definition.CameraClass.Get();
		if (RecursionState.CurrentDepth >= MixingCameraMaxNestingDepth)
		{
			UE_LOG(LogComposableCameraSystem, Error,
				TEXT("MixingCameraNode::OnInitialize aborted child '%s': nesting depth exceeds maximum limit (%d)."),
				ChildTypeAsset ? *ChildTypeAsset->GetName() : *GetNameSafe(ChildCameraClass),
				MixingCameraMaxNestingDepth);
			ChildEvaluators.Add(nullptr);
			continue;
		}
		if (ChildTypeAsset && RecursionState.ActiveTypeAssets.Contains(ChildTypeAsset))
		{
			UE_LOG(LogComposableCameraSystem, Error,
				TEXT("MixingCameraNode::OnInitialize aborted child '%s': circular camera reference detected."),
				*ChildTypeAsset->GetName());
			ChildEvaluators.Add(nullptr);
			continue;
		}
		if (ChildCameraClass && RecursionState.ActiveCameraClasses.Contains(ChildCameraClass))
		{
			UE_LOG(LogComposableCameraSystem, Error,
				TEXT("MixingCameraNode::OnInitialize aborted child class '%s': circular camera reference detected."),
				*ChildCameraClass->GetName());
			ChildEvaluators.Add(nullptr);
			continue;
		}

		if (ChildTypeAsset)
		{
			RecursionState.ActiveTypeAssets.Add(ChildTypeAsset);
		}
		else if (ChildCameraClass)
		{
			RecursionState.ActiveCameraClasses.Add(ChildCameraClass);
		}
		++RecursionState.CurrentDepth;
		ON_SCOPE_EXIT
		{
			--RecursionState.CurrentDepth;
			if (ChildTypeAsset)
			{
				RecursionState.ActiveTypeAssets.Pop(EAllowShrinking::No);
			}
			else if (ChildCameraClass)
			{
				RecursionState.ActiveCameraClasses.Pop(EAllowShrinking::No);
			}
		};

		FTransform InitialTransform = Definition.ActivationParams.InitialTransform;
		if (Definition.ActivationParams.bPreserveCameraPose)
		{
			InitialTransform.SetLocation(OwningPlayerCameraManager->GetCameraLocation());
			InitialTransform.SetRotation(OwningPlayerCameraManager->GetCameraRotation().Quaternion());
		}

		TSharedRef<FComposableCameraEvaluator> Child = MakeShared<FComposableCameraEvaluator>();
		Child->bIsTransient = false;
		Child->LifeTime = -1.f;
		Child->RemainingLifeTime = -1.f;
		Child->ForcePoses(InitialTransform);
		Child->BindContext(OwningPlayerCameraManager.Get(), /*InContextOwner=*/this);

		if (!BuildMixingChild(ChildEvaluators, Child, Definition)) return;
		OwningPlayerCameraManager->RegisterEvaluatorForEvaluation(Child);
	}
	PrepareEvaluationBuffers();
}

void UComposableCameraMixingCameraNode::PrepareEvaluationBuffers()
{
	PosesScratch.SetNum(ChildEvaluators.Num());
	RotationsScratch.SetNum(ChildEvaluators.Num());
}

void UComposableCameraMixingCameraNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	// A weight callback can reenter evaluation. Do not overwrite the outer scratch.
	if (bEvaluatingMix) return;
	TGuardValue<bool> EvaluatingGuard(bEvaluatingMix, true);
	// Retain the existing Blueprint delegate ABI. Its by-value return can allocate;
	// the node-owned pose and rotation arrays are prepared at initialization only.
	TArray<float> Weights = OnReceiveMixingCameraWeights.IsBound() ? OnReceiveMixingCameraWeights.Execute() : TArray<float>();

	if (Weights.Num() != ChildEvaluators.Num())
	{
		if (!bHasWarnedWeightCountMismatch)
		{
			bHasWarnedWeightCountMismatch = true;
			UE_LOG(LogComposableCameraSystem, Error, TEXT("The number of weights (%d) is not equal to the number of cameras (%d), will not proceed."), Weights.Num(), ChildEvaluators.Num());
		}
		return;
	}
	bHasWarnedWeightCountMismatch = false;
	if (PosesScratch.Num() != ChildEvaluators.Num() || RotationsScratch.Num() != ChildEvaluators.Num()) return;

	TArray<FComposableCameraPose>& Poses = PosesScratch;
	TickCameras(Poses, DeltaTime);
	if (!NormalizeWeights(Weights))
	{
		return;
	}

	switch (MixMode)
	{
	case EComposableCameraMixingCameraMode::PositionOnly:
		OutCameraPose.Position = GetMixedPosition(Poses, Weights);
		break;
	case EComposableCameraMixingCameraMode::RotationOnly:
		OutCameraPose.Rotation = GetMixedRotation(Poses, Weights);
		break;
	case EComposableCameraMixingCameraMode::Both:
		OutCameraPose.Position = GetMixedPosition(Poses, Weights);
		OutCameraPose.Rotation = GetMixedRotation(Poses, Weights);
		break;
	}

	// Mix FOV through effective-degrees so each mixed pose contributes its resolved FOV
	// regardless of whether it was expressed via FieldOfView or FocalLength. Emit the result
	// as a degrees-mode pose (FocalLength cleared). Same invariant as BlendBy().
	OutCameraPose.SetFieldOfViewDegrees(GetMixedFieldOfView(Poses, Weights));
}

void UComposableCameraMixingCameraNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	// Cameras (TArray of struct) is intentionally not exposed as a pin. It is consumed once at
	// OnInitialize. The four enum/float knobs below ARE per-frame relevant and follow the same
	// Details-only-by-default convention as the other nodes (bDefaultAsPin = false).
	// OnReceiveMixingCameraWeights is exposed as a delegate pin so callers can bind it at
	// activation time through the K2 ActivateComposableCamera node.
	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("MixMode");
		PinDecl.DisplayName = NSLOCTEXT("ComposableCameraMixingCameraNode", "MixMode", "Mix Mode");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraMixingCameraMode>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(MixMode)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("ComposableCameraMixingCameraNode", "MixModeTip",
			"Selects whether to mix position only, rotation only, or both. Note: when promoted to a context parameter, the value can change per frame regardless of the editor EditCondition cascade.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("WeightNormalizationMethod");
		PinDecl.DisplayName = NSLOCTEXT("ComposableCameraMixingCameraNode", "WeightNormalizationMethod", "Weight Normalization Method");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraMixingCameraWeightNormalizationMethod>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(WeightNormalizationMethod)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("ComposableCameraMixingCameraNode", "WeightNormalizationMethodTip",
			"Method used to normalize the per-camera weights before mixing: L1, L2, or SoftMax.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("MixRotationMethod");
		PinDecl.DisplayName = NSLOCTEXT("ComposableCameraMixingCameraNode", "MixRotationMethod", "Mix Rotation Method");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Enum;
		PinDecl.EnumType = StaticEnum<EComposableCameraMixingCameraRotationMethod>();
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = PinDecl.EnumType ? PinDecl.EnumType->GetNameStringByValue(static_cast<int64>(MixRotationMethod)) : FString();
		PinDecl.Tooltip = NSLOCTEXT("ComposableCameraMixingCameraNode", "MixRotationMethodTip",
			"Algorithm used to average rotations across mixed cameras. Only consulted when Mix Mode is RotationOnly or Both.");
		OutPins.Add(PinDecl);
	}

	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("CircularInterpEpsilon");
		PinDecl.DisplayName = NSLOCTEXT("ComposableCameraMixingCameraNode", "CircularInterpEpsilon", "Circular Interp Epsilon");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Float;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = false;
		PinDecl.DefaultValueString = FString::SanitizeFloat(CircularInterpEpsilon);
		PinDecl.Tooltip = NSLOCTEXT("ComposableCameraMixingCameraNode", "CircularInterpEpsilonTip",
			"Epsilon used by the Circular Interpolation rotation method. Only consulted when Mix Rotation Method is CircularInterp.");
		OutPins.Add(PinDecl);
	}

	// Delegate pin: OnReceiveMixingCameraWeights. Bound at activation time via
	// ApplyDelegateBindings. The signature function is retrieved from the
	// FDelegateProperty on this node's class; it carries the return type
	// (TArray<float>) that the K2 schema needs to validate wiring.
	{
		FComposableCameraNodePinDeclaration PinDecl;
		PinDecl.PinName = TEXT("OnReceiveMixingCameraWeights");
		PinDecl.DisplayName = NSLOCTEXT("ComposableCameraMixingCameraNode", "OnReceiveWeights", "On Receive Mixing Camera Weights");
		PinDecl.Direction = EComposableCameraPinDirection::Input;
		PinDecl.PinType = EComposableCameraPinType::Delegate;
		PinDecl.bRequired = false;
		PinDecl.bDefaultAsPin = true; // Delegates are meaningfully bindable only as pins, not from the Details panel.
		PinDecl.Tooltip = NSLOCTEXT("ComposableCameraMixingCameraNode", "OnReceiveWeightsTip",
			"Delegate called each tick to provide per-camera mixing weights. Must return a TArray<float> with one entry per camera.");

		// Extract the signature UFunction from the FDelegateProperty via reflection.
		if (const FDelegateProperty* DelegateProp = CastField<FDelegateProperty>(
				GetClass()->FindPropertyByName(TEXT("OnReceiveMixingCameraWeights"))))
		{
			PinDecl.SignatureFunction = DelegateProp->SignatureFunction;
		}
		OutPins.Add(PinDecl);
	}
}


#if WITH_EDITOR
void UComposableCameraMixingCameraNode::OnLiveEditRefresh(FName PropertyName)
{
	if (PropertyName != GET_MEMBER_NAME_CHECKED(UComposableCameraMixingCameraNode, Cameras)) return;
	OnTeardown();
	OnInitialize();
}

bool UComposableCameraMixingCameraNode::OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct)
{
	bool bAffected = Super::OnUserDefinedStructPreChange(ChangedStruct);
	for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
	{
		if (Child.IsValid() && Child->HandleUserDefinedStructPreChange(ChangedStruct))
		{
			bAffected = true;
		}
	}
	return bAffected;
}

void UComposableCameraMixingCameraNode::OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct)
{
	Super::OnUserDefinedStructPostChange(ChangedStruct);
	for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
	{
		if (Child.IsValid())
		{
			Child->HandleUserDefinedStructPostChange(ChangedStruct);
		}
	}
}
#endif

void UComposableCameraMixingCameraNode::OnEvaluationStopped()
{
	if (!IsGarbageCollecting())
	{
		for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
		{
			if (Child.IsValid())
			{
				Child->StopEvaluation();
			}
		}
	}
	Super::OnEvaluationStopped();
}

void UComposableCameraMixingCameraNode::OnTeardown()
{
	if (!IsGarbageCollecting())
	{
		for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
		{
			if (Child.IsValid())
			{
				Child->StopEvaluation();
				Child->TeardownNodes();
			}
		}
	}
	ChildEvaluators.Reset();
	Super::OnTeardown();
}

void UComposableCameraMixingCameraNode::BeginDestroy()
{
	ChildEvaluators.Reset();
	Super::BeginDestroy();
}

void UComposableCameraMixingCameraNode::SetUpdateWeights(FOnReceiveMixingCameraWeights OnUpdateMixingCameraWeights)
{
	OnReceiveMixingCameraWeights = OnUpdateMixingCameraWeights;
}

bool UComposableCameraMixingCameraNode::NormalizeWeights(TArray<float>& Weights)
{
	if (Weights.IsEmpty() || Weights.Num() != ChildEvaluators.Num())
	{
		return false;
	}

	float MaxWeight = -TNumericLimits<float>::Max();
	bool bHasValidFiniteWeight = false;
	for (int32 Index = 0; Index < ChildEvaluators.Num(); ++Index)
	{
		if (ChildEvaluators[Index].IsValid() && FMath::IsFinite(Weights[Index]))
		{
			MaxWeight = FMath::Max(MaxWeight, Weights[Index]);
			bHasValidFiniteWeight = true;
		}
	}
	if (!bHasValidFiniteWeight)
	{
		return false;
	}

	float Accumulation = 0.f;
	for (int32 Index = 0; Index < ChildEvaluators.Num(); ++Index)
	{
		if (!ChildEvaluators[Index].IsValid() || !FMath::IsFinite(Weights[Index]))
		{
			Weights[Index] = 0.f;
			continue;
		}

		float CurrentWeight = 0.f;
		const float RawWeight = Weights[Index];

		switch (WeightNormalizationMethod)
		{
		case EComposableCameraMixingCameraWeightNormalizationMethod::L1:
			CurrentWeight = FMath::Abs(RawWeight);
			break;
		case EComposableCameraMixingCameraWeightNormalizationMethod::L2:
			CurrentWeight = RawWeight * RawWeight;
			break;
		case EComposableCameraMixingCameraWeightNormalizationMethod::SoftMax:
			CurrentWeight = FMath::Exp(RawWeight - MaxWeight);
			break;
		}

		Weights[Index] = CurrentWeight;
		Accumulation += CurrentWeight;
	}

	if (Accumulation <= UE_KINDA_SMALL_NUMBER || !FMath::IsFinite(Accumulation))
	{
		return false;
	}

	for (int32 Index = 0; Index < Weights.Num(); Index++)
	{
		Weights[Index] /= Accumulation;
	}
	return true;
}

void UComposableCameraMixingCameraNode::TickCameras(TArray<FComposableCameraPose>& Poses, float DeltaTime)
{
	// A child tick can re-enter teardown / live-edit refresh on this node and reset
	// ChildEvaluators. Pin each child and re-validate before writing the result.
	const int32 ExpectedNum = ChildEvaluators.Num();
	for (int32 Index = 0; Index < ExpectedNum; Index++)
	{
		if (ChildEvaluators.Num() != ExpectedNum || !Poses.IsValidIndex(Index))
		{
			return;
		}
		const TSharedPtr<FComposableCameraEvaluator> Child = ChildEvaluators[Index];
		FComposableCameraPose ChildPose = Child.IsValid() ? Child->TickEvaluator(DeltaTime) : FComposableCameraPose();
		if (ChildEvaluators.Num() != ExpectedNum || ChildEvaluators[Index] != Child || !Poses.IsValidIndex(Index))
		{
			return;
		}
		Poses[Index] = MoveTemp(ChildPose);
	}
}

FVector UComposableCameraMixingCameraNode::GetMixedPosition(const TArray<FComposableCameraPose>& Poses,
	const TArray<float>& Weights)
{
	FVector OutPosition = FVector::ZeroVector;

	for (int32 Index = 0; Index < Poses.Num(); Index++)
	{
		OutPosition += Weights[Index] * Poses[Index].Position;
	}

	return OutPosition;
}

FRotator UComposableCameraMixingCameraNode::GetMixedRotation(const TArray<FComposableCameraPose>& Poses,
	const TArray<float>& Weights)
{
	TArray<FRotator>& Rotations = RotationsScratch;
	std::transform(Poses.GetData(), Poses.GetData() + Poses.Num(), Rotations.GetData(),
		[](const FComposableCameraPose& Pose){
		return Pose.Rotation;
	});

	switch (MixRotationMethod)
	{
	case EComposableCameraMixingCameraRotationMethod::MatrixInterp: {
		auto [Rotation, EigenVector] = ComposableCameraSystem::MatrixInterpRotation(Rotations, Weights, InitialEigenVector);
		InitialEigenVector = EigenVector;
		return Rotation;
	}
	case EComposableCameraMixingCameraRotationMethod::CircularInterp:
		return ComposableCameraSystem::CircularInterpRotation(Rotations, Weights, CircularInterpEpsilon);
	case EComposableCameraMixingCameraRotationMethod::QuaternionInterpolation:
		return ComposableCameraSystem::QuaternionInterpRotation(Rotations, Weights);
	case EComposableCameraMixingCameraRotationMethod::AngleInterpolation:
		return ComposableCameraSystem::AngleInterpRotation(Rotations, Weights);
	}

	return FRotator{};
}

double UComposableCameraMixingCameraNode::GetMixedFieldOfView(const TArray<FComposableCameraPose>& Poses,
	const TArray<float>& Weights)
{
	double OutFieldOfView = 0.f;

	for (int32 Index = 0; Index < Poses.Num(); Index++)
	{
		// Resolve each pose's effective FOV (handles both degrees-mode and physical-mode poses)
		// before weighting, so mixing correctly handles a mix of physical and non-physical cameras.
		OutFieldOfView += Weights[Index] * Poses[Index].GetEffectiveFieldOfView();
	}

	return OutFieldOfView;
}

namespace
{
	class FMixingCameraNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraMixingCameraNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraMixingCameraMode> MixModeIn;
		TComposableCameraNodeEnumInput<EComposableCameraMixingCameraWeightNormalizationMethod> NormalizationMethodIn;
		TComposableCameraNodeEnumInput<EComposableCameraMixingCameraRotationMethod> RotationMethodIn;
		TComposableCameraNodeInput<float> CircularInterpEpsilonIn;
		TComposableCameraNodeDelegateInput UpdateWeightsDelegateIn;

		TArray<TSharedPtr<FComposableCameraEvaluator>> ChildEvaluators;
		TArray<FComposableCameraPose> PosesScratch;
		TArray<FRotator> RotationsScratch;
		FVector4 InitialEigenVector{ 0, 0, 0, 1 };
		bool bEvaluatingMix = false;
		bool bHasWarnedWeightCountMismatch = false;

	public:
		FMixingCameraNodeEvaluator()
		{
			SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects);
		}

		virtual ~FMixingCameraNodeEvaluator() override
		{
			TeardownChildren();
		}

	private:
		void TeardownChildren()
		{
			if (!IsGarbageCollecting())
			{
				for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
				{
					if (Child.IsValid())
					{
						Child->StopEvaluation();
						Child->TeardownNodes();
					}
				}
			}
			ChildEvaluators.Reset();
		}

		bool NormalizeChildWeights(
			TArray<float>& Weights,
			EComposableCameraMixingCameraWeightNormalizationMethod NormMethod) const
		{
			if (Weights.IsEmpty() || Weights.Num() != ChildEvaluators.Num())
			{
				return false;
			}

			float MaxWeight = -TNumericLimits<float>::Max();
			bool bHasValidFiniteWeight = false;
			for (int32 i = 0; i < ChildEvaluators.Num(); ++i)
			{
				if (ChildEvaluators[i].IsValid() && FMath::IsFinite(Weights[i]))
				{
					MaxWeight = FMath::Max(MaxWeight, Weights[i]);
					bHasValidFiniteWeight = true;
				}
			}
			if (!bHasValidFiniteWeight)
			{
				return false;
			}

			float Accumulation = 0.f;
			for (int32 i = 0; i < ChildEvaluators.Num(); ++i)
			{
				if (!ChildEvaluators[i].IsValid() || !FMath::IsFinite(Weights[i]))
				{
					Weights[i] = 0.f;
					continue;
				}

				float CurrentWeight = 0.f;
				const float RawWeight = Weights[i];
				switch (NormMethod)
				{
				case EComposableCameraMixingCameraWeightNormalizationMethod::L1:
					CurrentWeight = FMath::Abs(RawWeight);
					break;
				case EComposableCameraMixingCameraWeightNormalizationMethod::L2:
					CurrentWeight = RawWeight * RawWeight;
					break;
				case EComposableCameraMixingCameraWeightNormalizationMethod::SoftMax:
					CurrentWeight = FMath::Exp(RawWeight - MaxWeight);
					break;
				}
				Weights[i] = CurrentWeight;
				Accumulation += CurrentWeight;
			}

			if (Accumulation <= UE_KINDA_SMALL_NUMBER || !FMath::IsFinite(Accumulation))
			{
				return false;
			}

			for (int32 i = 0; i < Weights.Num(); ++i)
			{
				Weights[i] /= Accumulation;
			}
			return true;
		}

	protected:
#if WITH_EDITOR
		virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct) override
		{
			bool bAnyAffected = false;
			for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
			{
				if (Child.IsValid() && Child->HandleUserDefinedStructPreChange(ChangedStruct))
				{
					bAnyAffected = true;
				}
			}
			return bAnyAffected;
		}

		virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct) override
		{
			for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
			{
				if (Child.IsValid())
				{
					Child->HandleUserDefinedStructPostChange(ChangedStruct);
				}
			}
		}
#endif

		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("MixMode"), MixModeIn, T->MixMode);
			Binder.BindEnumInput(TEXT("WeightNormalizationMethod"), NormalizationMethodIn, T->WeightNormalizationMethod);
			Binder.BindEnumInput(TEXT("MixRotationMethod"), RotationMethodIn, T->MixRotationMethod);
			Binder.BindInput(TEXT("CircularInterpEpsilon"), CircularInterpEpsilonIn, T->CircularInterpEpsilon);
			Binder.BindDelegateInput(TEXT("OnReceiveMixingCameraWeights"), UpdateWeightsDelegateIn, &T->OnReceiveMixingCameraWeights);
		}

		virtual void OnInitialize() override
		{
			TeardownChildren();
			bHasWarnedWeightCountMismatch = false;
			InitialEigenVector = FVector4(0, 0, 0, 1);

			AComposableCameraPlayerCameraManager* PCM = GetOwningPlayerCameraManager();
			const auto* T = GetNodeTemplate();
			if (!PCM || !T)
			{
				PosesScratch.Reset();
				RotationsScratch.Reset();
				return;
			}

			const UObject* ContextOwner = GetEvaluationContextOwner();
			if (!ContextOwner)
			{
				ContextOwner = PCM;
			}

			FMixingCameraInitRecursionState& RecursionState = FMixingCameraInitRecursionState::Get();
			const FComposableCameraEvaluator* OwnerEval = GetOwningEvaluator();
			const UComposableCameraTypeAsset* OwnerTypeAsset = OwnerEval
				? OwnerEval->SourceTypeAsset.Get()
				: T->GetTypedOuter<UComposableCameraTypeAsset>();
			const UClass* OwnerCameraClass = OwnerEval
				? OwnerEval->SourceCameraClass.Get()
				: nullptr;
			const bool bPushedOwnerAsset = OwnerTypeAsset && !RecursionState.ActiveTypeAssets.Contains(OwnerTypeAsset);
			if (bPushedOwnerAsset)
			{
				RecursionState.ActiveTypeAssets.Add(OwnerTypeAsset);
			}
			const bool bPushedOwnerClass = OwnerCameraClass && !RecursionState.ActiveCameraClasses.Contains(OwnerCameraClass);
			if (bPushedOwnerClass)
			{
				RecursionState.ActiveCameraClasses.Add(OwnerCameraClass);
			}
			ON_SCOPE_EXIT
			{
				if (bPushedOwnerAsset)
				{
					RecursionState.ActiveTypeAssets.RemoveSingleSwap(OwnerTypeAsset, EAllowShrinking::No);
				}
				if (bPushedOwnerClass)
				{
					RecursionState.ActiveCameraClasses.RemoveSingleSwap(OwnerCameraClass, EAllowShrinking::No);
				}
			};

			ChildEvaluators.Reserve(T->Cameras.Num());
			for (const FComposableCameraMixingCameraNodeCameraDefinition& Definition : T->Cameras)
			{
				if (!Definition.CameraTypeAsset && !*Definition.CameraClass)
				{
					ChildEvaluators.Add(nullptr);
					continue;
				}

				const UComposableCameraTypeAsset* ChildTypeAsset = Definition.CameraTypeAsset.Get();
				const UClass* ChildCameraClass = ChildTypeAsset ? nullptr : Definition.CameraClass.Get();
				if (RecursionState.CurrentDepth >= MixingCameraMaxNestingDepth)
				{
					UE_LOG(LogComposableCameraSystem, Error,
						TEXT("FMixingCameraNodeEvaluator::OnInitialize aborted child '%s': nesting depth exceeds maximum limit (%d)."),
						ChildTypeAsset ? *ChildTypeAsset->GetName() : *GetNameSafe(ChildCameraClass),
						MixingCameraMaxNestingDepth);
					ChildEvaluators.Add(nullptr);
					continue;
				}
				if (ChildTypeAsset && RecursionState.ActiveTypeAssets.Contains(ChildTypeAsset))
				{
					UE_LOG(LogComposableCameraSystem, Error,
						TEXT("FMixingCameraNodeEvaluator::OnInitialize aborted child '%s': circular camera reference detected."),
						*ChildTypeAsset->GetName());
					ChildEvaluators.Add(nullptr);
					continue;
				}
				if (ChildCameraClass && RecursionState.ActiveCameraClasses.Contains(ChildCameraClass))
				{
					UE_LOG(LogComposableCameraSystem, Error,
						TEXT("FMixingCameraNodeEvaluator::OnInitialize aborted child class '%s': circular camera reference detected."),
						*ChildCameraClass->GetName());
					ChildEvaluators.Add(nullptr);
					continue;
				}

				if (ChildTypeAsset)
				{
					RecursionState.ActiveTypeAssets.Add(ChildTypeAsset);
				}
				else if (ChildCameraClass)
				{
					RecursionState.ActiveCameraClasses.Add(ChildCameraClass);
				}
				++RecursionState.CurrentDepth;
				ON_SCOPE_EXIT
				{
					--RecursionState.CurrentDepth;
					if (ChildTypeAsset)
					{
						RecursionState.ActiveTypeAssets.Pop(EAllowShrinking::No);
					}
					else if (ChildCameraClass)
					{
						RecursionState.ActiveCameraClasses.Pop(EAllowShrinking::No);
					}
				};

				FTransform InitialTransform = Definition.ActivationParams.InitialTransform;
				if (Definition.ActivationParams.bPreserveCameraPose)
				{
					InitialTransform.SetLocation(PCM->GetCameraLocation());
					InitialTransform.SetRotation(PCM->GetCameraRotation().Quaternion());
				}

				TSharedRef<FComposableCameraEvaluator> Child = MakeShared<FComposableCameraEvaluator>();
				Child->bIsTransient = false;
				Child->LifeTime = -1.f;
				Child->RemainingLifeTime = -1.f;
				Child->ForcePoses(InitialTransform);
				Child->BindContext(PCM, const_cast<UObject*>(ContextOwner));

				if (!BuildMixingChild(ChildEvaluators, Child, Definition)) return;
				PCM->RegisterEvaluatorForEvaluation(Child);
			}

			PosesScratch.SetNum(ChildEvaluators.Num());
			RotationsScratch.SetNum(ChildEvaluators.Num());
		}

		virtual void OnEvaluationStopped() override
		{
			if (!IsGarbageCollecting())
			{
				for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
				{
					if (Child.IsValid())
					{
						Child->StopEvaluation();
					}
				}
			}
		}

		virtual void OnTeardown() override
		{
			TeardownChildren();
			PosesScratch.Reset();
			RotationsScratch.Reset();
		}

		virtual void OnAddReferencedObjects(FReferenceCollector& Collector) override
		{
			for (TSharedPtr<FComposableCameraEvaluator>& Child : ChildEvaluators)
			{
				if (Child.IsValid())
				{
					Child->AddReferencedObjects(Collector);
				}
			}
			for (FComposableCameraPose& Pose : PosesScratch)
			{
				Pose.AddStructReferencedObjects(Collector);
			}
		}

#if WITH_EDITOR
		virtual void OnLiveEditRefresh(FName PropertyName) override
		{
			if (PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraMixingCameraNode, Cameras))
			{
				OnInitialize();
			}
		}
#endif

		virtual void OnTick(
			float DeltaTime,
			const FComposableCameraPose& /*CurrentCameraPose*/,
			FComposableCameraPose& OutCameraPose) override
		{
			if (bEvaluatingMix)
			{
				return;
			}
			TGuardValue<bool> EvaluatingGuard(bEvaluatingMix, true);

			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			TArray<float> Weights;
			if (const FScriptDelegate* RawDelegate = UpdateWeightsDelegateIn.Get(DB, GetRuntimeNodeIndex());
				RawDelegate && RawDelegate->IsBound())
			{
				FOnReceiveMixingCameraWeights TypedDelegate;
				static_cast<FScriptDelegate&>(TypedDelegate) = *RawDelegate;
				if (TypedDelegate.IsBound())
				{
					Weights = TypedDelegate.Execute();
				}
			}

			if (Weights.Num() != ChildEvaluators.Num())
			{
				if (!bHasWarnedWeightCountMismatch)
				{
					bHasWarnedWeightCountMismatch = true;
					UE_LOG(LogComposableCameraSystem, Error,
						TEXT("The number of weights (%d) is not equal to the number of cameras (%d), will not proceed."),
						Weights.Num(), ChildEvaluators.Num());
				}
				return;
			}
			bHasWarnedWeightCountMismatch = false;
			if (PosesScratch.Num() != ChildEvaluators.Num() || RotationsScratch.Num() != ChildEvaluators.Num())
			{
				return;
			}

			const int32 ExpectedNum = ChildEvaluators.Num();
			for (int32 i = 0; i < ExpectedNum; ++i)
			{
				// Pin the child: a re-entrant teardown / live-edit refresh during its tick can
				// drop the sole owner (UAF) and empty PosesScratch (OOB write).
				const TSharedPtr<FComposableCameraEvaluator> Child = ChildEvaluators[i];
				FComposableCameraPose ChildPose = Child.IsValid() ? Child->TickEvaluator(DeltaTime) : FComposableCameraPose();
				if (ChildEvaluators.Num() != ExpectedNum
					|| PosesScratch.Num() != ExpectedNum
					|| RotationsScratch.Num() != ExpectedNum
					|| Weights.Num() != ExpectedNum
					|| ChildEvaluators[i] != Child)
				{
					return;
				}
				PosesScratch[i] = MoveTemp(ChildPose);
			}

			if (!NormalizeChildWeights(Weights, NormalizationMethodIn.Get(DB)))
			{
				return;
			}

			auto ComputeMixedPos = [&]() -> FVector
			{
				FVector OutPos = FVector::ZeroVector;
				for (int32 i = 0; i < PosesScratch.Num(); ++i)
				{
					OutPos += Weights[i] * PosesScratch[i].Position;
				}
				return OutPos;
			};

			auto ComputeMixedRot = [&]() -> FRotator
			{
				for (int32 i = 0; i < PosesScratch.Num(); ++i)
				{
					RotationsScratch[i] = PosesScratch[i].Rotation;
				}
				switch (RotationMethodIn.Get(DB))
				{
				case EComposableCameraMixingCameraRotationMethod::MatrixInterp:
					{
						auto [Rotation, EigenVec] = ComposableCameraSystem::MatrixInterpRotation(
							RotationsScratch, Weights, InitialEigenVector);
						InitialEigenVector = EigenVec;
						return Rotation;
					}
				case EComposableCameraMixingCameraRotationMethod::CircularInterp:
					return ComposableCameraSystem::CircularInterpRotation(
						RotationsScratch, Weights, CircularInterpEpsilonIn.Get(DB));
				case EComposableCameraMixingCameraRotationMethod::QuaternionInterpolation:
					return ComposableCameraSystem::QuaternionInterpRotation(RotationsScratch, Weights);
				case EComposableCameraMixingCameraRotationMethod::AngleInterpolation:
					return ComposableCameraSystem::AngleInterpRotation(RotationsScratch, Weights);
				}
				return FRotator::ZeroRotator;
			};

			switch (MixModeIn.Get(DB))
			{
			case EComposableCameraMixingCameraMode::PositionOnly:
				OutCameraPose.Position = ComputeMixedPos();
				break;
			case EComposableCameraMixingCameraMode::RotationOnly:
				OutCameraPose.Rotation = ComputeMixedRot();
				break;
			case EComposableCameraMixingCameraMode::Both:
				OutCameraPose.Position = ComputeMixedPos();
				OutCameraPose.Rotation = ComputeMixedRot();
				break;
			}

			double MixedFov = 0.0;
			for (int32 i = 0; i < PosesScratch.Num(); ++i)
			{
				MixedFov += Weights[i] * PosesScratch[i].GetEffectiveFieldOfView();
			}
			OutCameraPose.SetFieldOfViewDegrees(MixedFov);
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraMixingCameraNode, FMixingCameraNodeEvaluator)
