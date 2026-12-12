// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Actions/ComposableCameraActionBase.h"
#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Interpolator/ComposableCameraInterpolatorBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerController.h"
#include "GameplayTagAssetInterface.h"
#include "GameplayTagContainer.h"
#include "Components/SceneComponent.h"
#include "ComposableCameraTestObjects.generated.h"

class AComposableCameraPlayerCameraManager;

DECLARE_DYNAMIC_DELEGATE(FComposableCameraMeshTestCallback);

UCLASS(Hidden, MinimalAPI)
class AComposableCameraMeshBindingTestController : public APlayerController
{
	GENERATED_BODY()
public:
	int32 CallbackCount = 0;
	UFUNCTION()
	void NotifyMeshAction() { ++CallbackCount; }
};

/**
 * A controllable transition for testing. Allows tests to manually set finished state
 * and control the blend output.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraTestTransition : public UComposableCameraTransitionBase
{
	GENERATED_BODY()

public:
	UComposableCameraTestTransition()
	{
		// Controllable test transition: stays active until SetFinished(true) is called.
		TransitionTime = 1000.f;
		RemainingTime = 1000.f;
	}

	/** Manually mark the transition as finished. */
	void SetFinished(bool bInFinished)
	{
		bFinished = bInFinished;
		if (!bInFinished && RemainingTime <= 0.f)
		{
			TransitionTime = 1000.f;
			RemainingTime = 1000.f;
		}
	}

	AComposableCameraPlayerCameraManager* GetCachedPlayerCameraManagerForTest() const
	{
		return GetOwningPlayerCameraManager();
	}

	/** The blend factor returned by this transition (0 = full source, 1 = full target). */
	UPROPERTY()
	float BlendFactor { 0.5f };

protected:
	virtual FComposableCameraPose OnEvaluate_Implementation(
		float DeltaTime,
		const FComposableCameraPose& CurrentSourcePose,
		const FComposableCameraPose& CurrentTargetPose) override
	{
		// Simple linear interpolation for predictable test output. Delegating to BlendBy
		// ensures we cover all pose fields (FOV, physical, projection) and respect the
		// "resolve FOV before blending" invariant.
		FComposableCameraPose Result = BlendPosesByLockedRotationPath(
			CurrentSourcePose,
			CurrentTargetPose,
			BlendFactor);
		return Result;
	}
};

/** Reflection fixture for Action asset Actor, Object and Delegate parameters. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraActionAssetTestAction : public UComposableCameraActionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	TObjectPtr<AActor> TargetActor;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	TObjectPtr<UObject> AssetObject;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	FComposableCameraMeshTestCallback Callback;
};

/** Authored class defaults for the class-based Action duration regression. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraTestZeroDurationAction : public UComposableCameraActionBase
{
	GENERATED_BODY()

public:
	UComposableCameraTestZeroDurationAction() { Duration = 0.f; }
};

UCLASS(Hidden, MinimalAPI)
class UComposableCameraTestNegativeDurationAction : public UComposableCameraActionBase
{
	GENERATED_BODY()

public:
	UComposableCameraTestNegativeDurationAction() { Duration = -1.f; }
};

UCLASS(Hidden, MinimalAPI)
class UComposableCameraTestConditionOnlyZeroDurationAction : public UComposableCameraActionBase
{
	GENERATED_BODY()

public:
	UComposableCameraTestConditionOnlyZeroDurationAction()
	{
		ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Condition);
		Duration = 0.f;
	}
};

/**
 * Reflected node used only by Modifier automation tests.
 *
 * It exposes every continuously blendable built-in type, one discrete type,
 * and one supported non-pin property. This keeps the transition matrix focused
 * on Modifier behavior instead of coupling each row to an unrelated production
 * node's tick logic.
 */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraModifierTestNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		auto AddInputPin = [&OutPins](
			FName PinName,
			EComposableCameraPinType PinType)
		{
			FComposableCameraNodePinDeclaration& Pin =
				OutPins.AddDefaulted_GetRef();
			Pin.PinName = PinName;
			Pin.DisplayName = FText::FromName(PinName);
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = PinType;
			Pin.bRequired = false;
		};

		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, FloatValue),
			EComposableCameraPinType::Float);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, DoubleValue),
			EComposableCameraPinType::Double);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, Vector2DValue),
			EComposableCameraPinType::Vector2D);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, Vector3DValue),
			EComposableCameraPinType::Vector3D);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, Vector4Value),
			EComposableCameraPinType::Vector4);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, RotatorValue),
			EComposableCameraPinType::Rotator);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, TransformValue),
			EComposableCameraPinType::Transform);
		AddInputPin(
			GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, DiscreteValue),
			EComposableCameraPinType::Bool);
	}

	virtual bool SupportsInPlaceModifierProperty(
		FName PropertyName) const override
	{
		return PropertyName == GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, LinearColorValue)
			|| PropertyName == GET_MEMBER_NAME_CHECKED(
				UComposableCameraModifierTestNode, NonPinFloatValue);
	}

	bool WasModifierPropertyNotified(FName PropertyName) const
	{
		return NotifiedProperties.Contains(PropertyName);
	}

	void ResetModifierNotifications()
	{
		NotifiedProperties.Reset();
	}

	UPROPERTY(EditAnywhere, Category = "Test")
	float FloatValue = 0.f;

	UPROPERTY(EditAnywhere, Category = "Test")
	double DoubleValue = 0.0;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector2D Vector2DValue = FVector2D::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector Vector3DValue = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector4 Vector4Value = FVector4(0.f, 0.f, 0.f, 0.f);

	UPROPERTY(EditAnywhere, Category = "Test")
	FRotator RotatorValue = FRotator::ZeroRotator;

	UPROPERTY(EditAnywhere, Category = "Test")
	FTransform TransformValue = FTransform::Identity;

	/** LinearColor has no dedicated pin type; exercise the non-pin opt-in path. */
	UPROPERTY(EditAnywhere, Category = "Test")
	FLinearColor LinearColorValue = FLinearColor::Transparent;

	/** Extra continuous value for explicit non-pin notification assertions. */
	UPROPERTY(EditAnywhere, Category = "Test")
	float NonPinFloatValue = 0.f;

	UPROPERTY(EditAnywhere, Category = "Test")
	bool DiscreteValue = false;

protected:
	virtual void OnModifierPropertyChanged(FName PropertyName) override
	{
		NotifiedProperties.Add(PropertyName);
	}

private:
	TSet<FName> NotifiedProperties;
};

/** 16-byte SIMD-aligned POD custom USTRUCT without native WithImportTextItem (FQuat member enforces alignof >= 16). */
USTRUCT(BlueprintType)
struct FComposableCameraSimdAlignedTestStruct
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	FQuat Rotation;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Test")
	float Scale;
};

template<>
struct TStructOpsTypeTraits<FComposableCameraSimdAlignedTestStruct>
	: public TStructOpsTypeTraitsBase2<FComposableCameraSimdAlignedTestStruct>
{
	enum
	{
		WithZeroConstructor = true,
	};
};

/** Per-instance Patch condition fixture verifying world context, duplication isolation, and dynamic expiration. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraTestPatchCondition : public UComposableCameraPatchConditionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	bool bAllowRemain = true;

	int32 EvalCount = 0;
	bool bSawValidWorld = false;

	virtual bool CanRemain_Implementation(float DeltaTime, const FComposableCameraPose& UpstreamPose) override
	{
		++EvalCount;
		bSawValidWorld = (GetWorld() != nullptr);
		return bAllowRemain;
	}
};

/** Instanced subobject fixture with adjacent bitfields + float for NODE-09 pin resolution tests. */
UCLASS(Hidden, MinimalAPI, EditInlineNew, DefaultToInstanced)
class UComposableCameraTestBitfieldSubobject : public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraTestBitfieldSubobject()
		: bFlagA(false)
		, bFlagB(true)
	{
	}

	UPROPERTY(EditAnywhere, Category = "Test")
	uint8 bFlagA : 1;

	UPROPERTY(EditAnywhere, Category = "Test")
	uint8 bFlagB : 1;

	UPROPERTY(EditAnywhere, Category = "Test")
	float Gain = 2.f;
};

/** Struct wrapper containing an Instanced subobject (models SpringDamper / Interpolator struct layout). */
USTRUCT()
struct FComposableCameraNestedSubobjectTestWrapper
{
	GENERATED_BODY()

	UPROPERTY(EditAnywhere, Instanced, Category = "Test")
	TObjectPtr<UComposableCameraTestBitfieldSubobject> InnerSubConfig = nullptr;
};

/** Camera node fixture for CORE-02 optional ExposedParameter defaults, NODE-09 subobject pins, and PTCH-02 PCM propagation. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch1SubobjectTestNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float OptionalOffsetZ = 75.f;

	UPROPERTY(EditAnywhere, Category = "Test")
	bool bOverwritePosition = false;

	UPROPERTY(EditAnywhere, Instanced, Category = "Test")
	TObjectPtr<UComposableCameraTestBitfieldSubobject> SubConfig = nullptr;

	UPROPERTY(EditAnywhere, Category = "Test")
	FComposableCameraNestedSubobjectTestWrapper NestedWrapper;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
		Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch1SubobjectTestNode, OptionalOffsetZ);
		Pin.DisplayName = FText::FromString(TEXT("Optional Offset Z"));
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Float;
		Pin.bRequired = false;
		Pin.DefaultValueString = FString::SanitizeFloat(OptionalOffsetZ);
	}

	virtual void OnTickNode_Implementation(
		float DeltaTime,
		const FComposableCameraPose& CurrentCameraPose,
		FComposableCameraPose& OutCameraPose) override
	{
		OutCameraPose = CurrentCameraPose;
		const float EffectiveGain = SubConfig ? SubConfig->Gain : 1.f;
		const float VarBonus = GetInternalVariable<float>(TEXT("SeededVar"));
		const double ComputedZ = static_cast<double>(OptionalOffsetZ * EffectiveGain + VarBonus);
		if (bOverwritePosition)
		{
			OutCameraPose.Position = FVector(0.0, 0.0, ComputedZ);
		}
		else
		{
			OutCameraPose.Position.Z += ComputedZ;
		}
	}
};

/** One-shot BeginPlay compute node fixture for PTCH-02 & SEQ-01 BeginPlayEvaluator() regression tests. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraBatch1TestComputeNode : public UComposableCameraComputeNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	float PublishedOffset = 48.f;

	int32 ExecuteCount = 0;

	virtual void ExecuteBeginPlay() override
	{
		++ExecuteCount;
		SetInternalVariable<float>(TEXT("SeededVar"), PublishedOffset);
	}
};

/** Test Pawn implementing IGameplayTagAssetInterface with controllable velocity and movable SceneComponent root. */
UCLASS(Hidden, MinimalAPI)
class AComposableCameraTaggedTestPawn : public APawn, public IGameplayTagAssetInterface
{
	GENERATED_BODY()

public:
	AComposableCameraTaggedTestPawn()
	{
		USceneComponent* Root = CreateDefaultSubobject<USceneComponent>(TEXT("Root"));
		Root->SetMobility(EComponentMobility::Movable);
		SetRootComponent(Root);
	}

	FGameplayTagContainer OwnedTags;
	FVector TestVelocity = FVector::ZeroVector;

	virtual void GetOwnedGameplayTags(FGameplayTagContainer& TagContainer) const override
	{
		// Deliberately overwrites TagContainer (matching several engine/game implementations)
		// to verify callers isolate interface queries into a scratch container before appending.
		TagContainer = OwnedTags;
	}

	virtual FVector GetVelocity() const override
	{
		return TestVelocity;
	}
};

// ============================================================================
// Cycle 5 Regression Test Fixtures
// ============================================================================

/** Padded interpolator fixture with float Speed at a higher byte offset than smaller sibling subclasses. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5PaddedInterpolatorA : public UComposableCameraInterpolatorBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	FVector PaddingA = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Test")
	FVector PaddingB = FVector::ZeroVector;

	UPROPERTY(EditAnywhere, Category = "Test")
	float Speed = 1.f;
};

/** Smaller interpolator fixture with same-named Speed property of a DIFFERENT type at offset 0. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5MismatchedInterpolatorB : public UComposableCameraInterpolatorBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	FName Speed = TEXT("NotAFloat");
};

/** AutoDirector condition fixture whose EvaluateNative runs a test-supplied re-entrant callback. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5ReentrantAutoDirectorCondition : public UComposableCameraAutoDirectorConditionBase
{
	GENERATED_BODY()

public:
	TFunction<void()> OnEvaluateCallback;
	bool bReturnValue = true;
	mutable int32 EvalCount = 0;

protected:
	virtual bool EvaluateNative(
		const AActor* SubjectActor,
		const AComposableCameraPlayerCameraManager* CameraManager) const override
	{
		++EvalCount;
		if (OnEvaluateCallback)
		{
			OnEvaluateCallback();
		}
		return bReturnValue;
	}
};

/** Tagged pawn fixture whose GetOwnedGameplayTags runs an optional re-entrant callback. */
UCLASS(Hidden, MinimalAPI)
class AComposableCameraCycle5ReentrantTagPawn : public AComposableCameraTaggedTestPawn
{
	GENERATED_BODY()

public:
	TFunction<void()> OnQueryTagsCallback;

	virtual void GetOwnedGameplayTags(FGameplayTagContainer& TagContainer) const override
	{
		if (OnQueryTagsCallback)
		{
			OnQueryTagsCallback();
		}
		Super::GetOwnedGameplayTags(TagContainer);
	}
};

/** Stateful patch condition fixture that latches false permanently once EvalCount exceeds LatchAfterCalls. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5LatchPatchCondition : public UComposableCameraPatchConditionBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	int32 LatchAfterCalls = 2;

	int32 EvalCount = 0;
	bool bLatchedFalse = false;

	virtual bool CanRemain_Implementation(float DeltaTime, const FComposableCameraPose& UpstreamPose) override
	{
		if (bLatchedFalse)
		{
			return false;
		}
		++EvalCount;
		if (EvalCount > LatchAfterCalls)
		{
			bLatchedFalse = true;
			return false;
		}
		return true;
	}
};

/** Legacy camera node fixture whose OnTeardown invokes a static test callback across DuplicateObject clones. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5ReentrantTeardownNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	inline static TFunction<void(int32)> GOnTeardownCallback;

	UPROPERTY(EditAnywhere, Category = "Test")
	int32 TeardownId = 0;

	virtual void OnTeardown() override
	{
		if (GOnTeardownCallback)
		{
			GOnTeardownCallback(TeardownId);
		}
		Super::OnTeardown();
	}
};

/** Legacy camera node fixture exposing both a non-AActor UObject* pin and an AActor* pin for InstanceTrack tests. */
UCLASS(Hidden, MinimalAPI)
class UComposableCameraCycle5ObjectParamNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = "Test")
	TObjectPtr<UObject> CurveAsset = nullptr;

	UPROPERTY(EditAnywhere, Category = "Test")
	TObjectPtr<AActor> SubjectActor = nullptr;

	virtual void GetPinDeclarations_Implementation(
		TArray<FComposableCameraNodePinDeclaration>& OutPins) const override
	{
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraCycle5ObjectParamNode, CurveAsset);
			Pin.DisplayName = FText::FromString(TEXT("Curve Asset"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Object;
			Pin.bRequired = false;
		}
		{
			FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
			Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraCycle5ObjectParamNode, SubjectActor);
			Pin.DisplayName = FText::FromString(TEXT("Subject Actor"));
			Pin.Direction = EComposableCameraPinDirection::Input;
			Pin.PinType = EComposableCameraPinType::Actor;
			Pin.bRequired = false;
		}
	}

	virtual void OnTickNode_Implementation(
		float DeltaTime,
		const FComposableCameraPose& CurrentCameraPose,
		FComposableCameraPose& OutCameraPose) override
	{
		OutCameraPose = CurrentCameraPose;
		OutCameraPose.Position.X = (CurveAsset.Get() != nullptr) ? 777.0 : -1.0;
		OutCameraPose.Position.Y = (SubjectActor.Get() != nullptr) ? 333.0 : -1.0;
	}
};
