// Copyright 2026 Sulley. All Rights Reserved.
#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ComposableCameraMathNodes.generated.h"

class UCurveFloat;

UENUM(BlueprintType)
enum class EComposableCameraScalarOperation : uint8
{
	Add,
	Subtract,
	Multiply,
	Divide,
	Minimum,
	Maximum,
	Absolute
};

/** Stateless data operators on the per-frame Start chain. Place before consumers.
 * They preserve the incoming pose; disconnected operators are not evaluated on demand. */
UCLASS(Abstract, NotBlueprintable, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraScalarNodeBase : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraScalarNodeBase() { PaletteCategory = TEXT("Math"); }
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	float Result = 0.f;

protected:
	/** Every evaluation publishes a value. Non-finite results become zero. */
	void PublishResult(float Value);
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Scalar", ToolTip = "Per-frame scalar arithmetic. Connect execution before result consumers. Does not change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraScalarMathNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraScalarOperation Operation = EComposableCameraScalarOperation::Add;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float A = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float B = 0.f;
	/** Used for division when abs(B) <= UE_SMALL_NUMBER. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float DivideByZeroValue = 0.f;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Clamp", ToolTip = "Clamps a scalar each frame. Reversed limits are sorted. Does not change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraClampNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Value = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Minimum = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Maximum = 1.f;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Remap Range", ToolTip = "Maps an input range to an output range each frame. Supports reversed ranges. Does not change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraRemapNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Value = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float InputMin = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float InputMax = 1.f;
	/** Also used when the input range has zero/near-zero width. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float OutputMin = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float OutputMax = 1.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	bool bClampInput = true;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Lerp", ToolTip = "Interpolates two scalar inputs each frame. Does not change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraLerpNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float A = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float B = 1.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Alpha = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	bool bClampAlpha = true;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Sample Curve", ToolTip = "Samples a Curve Float at the supplied input each frame, using its extrapolation settings. Does not change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraCurveSampleNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	TObjectPtr<UCurveFloat> Curve;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Input = 0.f;
	/** Used when Curve is unset or Input is not finite. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float FallbackValue = 0.f;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Select", ToolTip = "Selects one scalar input each frame. Does not control execution of upstream nodes or change camera pose."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraSelectNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	bool bCondition = false;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float TrueValue = 1.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float FalseValue = 0.f;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Float To Double"))
class COMPOSABLECAMERASYSTEM_API UComposableCameraFloatToDoubleNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraFloatToDoubleNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Value = 0.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	double Result = 0.0;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Double To Float", ToolTip = "Converts to float, saturating finite values to the float range. Non-finite input produces zero."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraDoubleToFloatNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	double Value = 0.0;
};

UENUM(BlueprintType)
enum class EComposableCameraCompareOperation : uint8
{
	Greater,
	GreaterOrEqual,
	Less,
	LessOrEqual,
	NearlyEqual,
	NotEqual
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Compare", ToolTip = "Compares two scalar values each frame and outputs a Bool for conditional branching (e.g. Select nodes)."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraCompareNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraCompareNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraCompareOperation Operation = EComposableCameraCompareOperation::Greater;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float A = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float B = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.0"))
	float Tolerance = 1e-4f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	bool bResult = false;
};

UENUM(BlueprintType)
enum class EComposableCameraBooleanOperation : uint8
{
	AND,
	OR,
	XOR,
	NOT
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Boolean Logic", ToolTip = "Evaluates boolean logic (AND / OR / XOR / NOT) on per-frame boolean pins."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraBooleanLogicNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraBooleanLogicNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraBooleanOperation Operation = EComposableCameraBooleanOperation::AND;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	bool bA = false;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	bool bB = false;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	bool bResult = false;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Is Valid Actor", ToolTip = "Outputs true when the supplied Actor input pin resolves to a live, non-destroyed actor."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraIsValidActorNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraIsValidActorNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	TObjectPtr<AActor> Actor = nullptr;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	bool bResult = false;
};

UENUM(BlueprintType)
enum class EComposableCameraVectorOperation : uint8
{
	Add,
	Subtract,
	Multiply,
	Scale,
	Lerp
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Vector", ToolTip = "Per-frame 3D vector arithmetic and interpolation. Does not change camera pose directly."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraVectorMathNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraVectorMathNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	EComposableCameraVectorOperation Operation = EComposableCameraVectorOperation::Add;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FVector A = FVector::ZeroVector;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FVector B = FVector::ZeroVector;
	/** Scale factor (for Scale) or interpolation alpha [0..1] (for Lerp). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Scalar = 1.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	FVector Result = FVector::ZeroVector;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Scalar Damper", ToolTip = "Stateful frame-rate independent exponential smoothing operator for scalar signals."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraScalarDamperNode : public UComposableCameraScalarNodeBase
{
	GENERATED_BODY()
public:
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnInitialize_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Value = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.0"))
	float Speed = 10.f;

private:
	float SmoothedValue = 0.f;
	bool bInitializedState = false;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Vector Damper", ToolTip = "Stateful frame-rate independent exponential smoothing operator for 3D vector signals."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraVectorDamperNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraVectorDamperNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnInitialize_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FVector Value = FVector::ZeroVector;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters", meta = (ClampMin = "0.0"))
	float Speed = 10.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	FVector Result = FVector::ZeroVector;

private:
	FVector SmoothedValue = FVector::ZeroVector;
	bool bInitializedState = false;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Make Vector", ToolTip = "Assembles a 3D Vector from X, Y, and Z scalar inputs each frame."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraMakeVectorNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraMakeVectorNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float X = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Y = 0.f;
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	float Z = 0.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	FVector Result = FVector::ZeroVector;
};

UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (DisplayName = "Math: Break Vector", ToolTip = "Splits a 3D Vector into X, Y, and Z scalar outputs each frame."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraBreakVectorNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()
public:
	UComposableCameraBreakVectorNode() { PaletteCategory = TEXT("Math"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "InputParameters")
	FVector Value = FVector::ZeroVector;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	float X = 0.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	float Y = 0.f;
	UPROPERTY(Transient, BlueprintReadOnly, Category = "Output")
	float Z = 0.f;
};
