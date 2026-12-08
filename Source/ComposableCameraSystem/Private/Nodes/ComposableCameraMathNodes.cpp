// Copyright 2026 Sulley. All Rights Reserved.
#include "Nodes/ComposableCameraMathNodes.h"

#include "Curves/CurveFloat.h"

namespace ComposableCameraMathNodesPrivate
{
	const FName ResultPinName(TEXT("Result"));

	void AddPin(TArray<FComposableCameraNodePinDeclaration>& Pins, FName Name,
		EComposableCameraPinType Type, const FString& DefaultValue = FString(),
		EComposableCameraPinDirection Direction = EComposableCameraPinDirection::Input)
	{
		FComposableCameraNodePinDeclaration& Pin = Pins.AddDefaulted_GetRef();
		Pin.PinName = Name;
		Pin.DisplayName = FText::FromString(FName::NameToDisplayString(Name.ToString(), Type == EComposableCameraPinType::Bool));
		Pin.PinType = Type;
		Pin.Direction = Direction;
		Pin.DefaultValueString = DefaultValue;
	}

	void AddFloat(TArray<FComposableCameraNodePinDeclaration>& Pins, FName Name, float Value)
	{
		AddPin(Pins, Name, EComposableCameraPinType::Float, FString::SanitizeFloat(Value));
	}

	void AddBool(TArray<FComposableCameraNodePinDeclaration>& Pins, FName Name, bool Value)
	{
		AddPin(Pins, Name, EComposableCameraPinType::Bool, Value ? TEXT("true") : TEXT("false"));
	}
}

void UComposableCameraScalarNodeBase::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	ComposableCameraMathNodesPrivate::AddPin(OutPins, ComposableCameraMathNodesPrivate::ResultPinName,
		EComposableCameraPinType::Float, FString(), EComposableCameraPinDirection::Output);
}

void UComposableCameraScalarNodeBase::PublishResult(float Value)
{
	Result = FMath::IsFinite(Value) ? Value : 0.f;
	SetOutputPinValue<float>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
}

void UComposableCameraScalarMathNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	float Value = 0.f;
	switch (Operation)
	{
	case EComposableCameraScalarOperation::Add: Value = A + B; break;
	case EComposableCameraScalarOperation::Subtract: Value = A - B; break;
	case EComposableCameraScalarOperation::Multiply: Value = A * B; break;
	case EComposableCameraScalarOperation::Divide: Value = FMath::Abs(B) <= UE_SMALL_NUMBER ? DivideByZeroValue : A / B; break;
	case EComposableCameraScalarOperation::Minimum: Value = FMath::IsFinite(A) && FMath::IsFinite(B) ? FMath::Min(A, B) : 0.f; break;
	case EComposableCameraScalarOperation::Maximum: Value = FMath::IsFinite(A) && FMath::IsFinite(B) ? FMath::Max(A, B) : 0.f; break;
	case EComposableCameraScalarOperation::Absolute: Value = FMath::Abs(A); break;
	default: break;
	}
	PublishResult(Value);
}

void UComposableCameraScalarMathNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("A"), A);
	AddFloat(OutPins, TEXT("B"), B);
	AddFloat(OutPins, TEXT("DivideByZeroValue"), DivideByZeroValue);
	AddPin(OutPins, TEXT("Operation"), EComposableCameraPinType::Enum,
		StaticEnum<EComposableCameraScalarOperation>()->GetNameStringByValue(static_cast<int64>(Operation)));
	OutPins.Last().EnumType = StaticEnum<EComposableCameraScalarOperation>();
	OutPins.Last().bDefaultAsPin = false;
}

void UComposableCameraClampNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	PublishResult(FMath::IsFinite(Value) && FMath::IsFinite(Minimum) && FMath::IsFinite(Maximum)
		? FMath::Clamp(Value, FMath::Min(Minimum, Maximum), FMath::Max(Minimum, Maximum)) : 0.f);
}

void UComposableCameraClampNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("Value"), Value);
	AddFloat(OutPins, TEXT("Minimum"), Minimum);
	AddFloat(OutPins, TEXT("Maximum"), Maximum);
}

void UComposableCameraRemapNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	if (!FMath::IsFinite(Value) || !FMath::IsFinite(InputMin) || !FMath::IsFinite(InputMax)
		|| !FMath::IsFinite(OutputMin) || !FMath::IsFinite(OutputMax))
	{
		PublishResult(0.f);
		return;
	}
	// Double intermediates prevent overflow when finite float endpoints have opposite signs.
	const double Width = static_cast<double>(InputMax) - InputMin;
	if (FMath::Abs(Width) <= UE_SMALL_NUMBER)
	{
		PublishResult(OutputMin);
		return;
	}
	double AlphaValue = (static_cast<double>(Value) - InputMin) / Width;
	if (bClampInput) AlphaValue = FMath::Clamp(AlphaValue, 0.0, 1.0);
	const double Mapped = FMath::Lerp(static_cast<double>(OutputMin), static_cast<double>(OutputMax), AlphaValue);
	PublishResult(FMath::IsFinite(Mapped) && FMath::Abs(Mapped) <= MAX_flt ? static_cast<float>(Mapped) : 0.f);
}

void UComposableCameraRemapNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("Value"), Value);
	AddFloat(OutPins, TEXT("InputMin"), InputMin);
	AddFloat(OutPins, TEXT("InputMax"), InputMax);
	AddFloat(OutPins, TEXT("OutputMin"), OutputMin);
	AddFloat(OutPins, TEXT("OutputMax"), OutputMax);
	AddBool(OutPins, TEXT("bClampInput"), bClampInput);
}

void UComposableCameraLerpNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	if (!FMath::IsFinite(A) || !FMath::IsFinite(B) || !FMath::IsFinite(Alpha))
	{
		PublishResult(0.f);
		return;
	}
	const double Weight = bClampAlpha ? FMath::Clamp(static_cast<double>(Alpha), 0.0, 1.0) : Alpha;
	const double Interpolated = FMath::Lerp(static_cast<double>(A), static_cast<double>(B), Weight);
	PublishResult(FMath::IsFinite(Interpolated) && FMath::Abs(Interpolated) <= MAX_flt ? static_cast<float>(Interpolated) : 0.f);
}

void UComposableCameraLerpNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("A"), A);
	AddFloat(OutPins, TEXT("B"), B);
	AddFloat(OutPins, TEXT("Alpha"), Alpha);
	AddBool(OutPins, TEXT("bClampAlpha"), bClampAlpha);
}

void UComposableCameraCurveSampleNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	PublishResult(IsValid(Curve) && FMath::IsFinite(Input) ? Curve->GetFloatValue(Input) : FallbackValue);
}

void UComposableCameraCurveSampleNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("Input"), Input);
	AddFloat(OutPins, TEXT("FallbackValue"), FallbackValue);
	AddPin(OutPins, TEXT("Curve"), EComposableCameraPinType::Object);
	OutPins.Last().bDefaultAsPin = false;
}

void UComposableCameraSelectNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	PublishResult(bCondition ? TrueValue : FalseValue);
}

void UComposableCameraSelectNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddBool(OutPins, TEXT("bCondition"), bCondition);
	AddFloat(OutPins, TEXT("TrueValue"), TrueValue);
	AddFloat(OutPins, TEXT("FalseValue"), FalseValue);
}

void UComposableCameraFloatToDoubleNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	Result = FMath::IsFinite(Value) ? static_cast<double>(Value) : 0.0;
	SetOutputPinValue<double>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
}

void UComposableCameraFloatToDoubleNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddFloat(OutPins, TEXT("Value"), Value);
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Double, FString(), EComposableCameraPinDirection::Output);
}

void UComposableCameraDoubleToFloatNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	PublishResult(FMath::IsFinite(Value)
		? static_cast<float>(FMath::Clamp(Value, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt))) : 0.f);
}

void UComposableCameraDoubleToFloatNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	Super::GetPinDeclarations_Implementation(OutPins);
	ComposableCameraMathNodesPrivate::AddPin(OutPins, TEXT("Value"), EComposableCameraPinType::Double, FString::SanitizeFloat(Value));
}

void UComposableCameraCompareNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	bool bOut = false;
	if (FMath::IsFinite(A) && FMath::IsFinite(B))
	{
		const float SafeTol = FMath::Max(0.f, FMath::IsFinite(Tolerance) ? Tolerance : 0.f);
		switch (Operation)
		{
		case EComposableCameraCompareOperation::Greater:        bOut = (A > B); break;
		case EComposableCameraCompareOperation::GreaterOrEqual: bOut = (A >= B); break;
		case EComposableCameraCompareOperation::Less:           bOut = (A < B); break;
		case EComposableCameraCompareOperation::LessOrEqual:    bOut = (A <= B); break;
		case EComposableCameraCompareOperation::NearlyEqual:    bOut = FMath::IsNearlyEqual(A, B, SafeTol); break;
		case EComposableCameraCompareOperation::NotEqual:       bOut = !FMath::IsNearlyEqual(A, B, SafeTol); break;
		default: break;
		}
	}
	bResult = bOut;
	SetOutputPinValue<bool>(ComposableCameraMathNodesPrivate::ResultPinName, bResult);
}

void UComposableCameraCompareNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Bool, FString(), EComposableCameraPinDirection::Output);
	AddFloat(OutPins, TEXT("A"), A);
	AddFloat(OutPins, TEXT("B"), B);
	AddFloat(OutPins, TEXT("Tolerance"), Tolerance);
	OutPins.Last().bDefaultAsPin = false;
	AddPin(OutPins, TEXT("Operation"), EComposableCameraPinType::Enum,
		StaticEnum<EComposableCameraCompareOperation>()->GetNameStringByValue(static_cast<int64>(Operation)));
	OutPins.Last().EnumType = StaticEnum<EComposableCameraCompareOperation>();
	OutPins.Last().bDefaultAsPin = false;
}

void UComposableCameraBooleanLogicNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	bool bOut = false;
	switch (Operation)
	{
	case EComposableCameraBooleanOperation::AND: bOut = (bA && bB); break;
	case EComposableCameraBooleanOperation::OR:  bOut = (bA || bB); break;
	case EComposableCameraBooleanOperation::XOR: bOut = (bA != bB); break;
	case EComposableCameraBooleanOperation::NOT: bOut = !bA; break;
	default: break;
	}
	bResult = bOut;
	SetOutputPinValue<bool>(ComposableCameraMathNodesPrivate::ResultPinName, bResult);
}

void UComposableCameraBooleanLogicNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Bool, FString(), EComposableCameraPinDirection::Output);
	AddBool(OutPins, TEXT("bA"), bA);
	AddBool(OutPins, TEXT("bB"), bB);
	AddPin(OutPins, TEXT("Operation"), EComposableCameraPinType::Enum,
		StaticEnum<EComposableCameraBooleanOperation>()->GetNameStringByValue(static_cast<int64>(Operation)));
	OutPins.Last().EnumType = StaticEnum<EComposableCameraBooleanOperation>();
	OutPins.Last().bDefaultAsPin = false;
}

void UComposableCameraIsValidActorNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	bResult = IsValid(Actor);
	SetOutputPinValue<bool>(ComposableCameraMathNodesPrivate::ResultPinName, bResult);
}

void UComposableCameraIsValidActorNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Bool, FString(), EComposableCameraPinDirection::Output);
	AddPin(OutPins, TEXT("Actor"), EComposableCameraPinType::Actor);
}

void UComposableCameraVectorMathNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	const FVector SafeA = A.ContainsNaN() ? FVector::ZeroVector : A;
	const FVector SafeB = B.ContainsNaN() ? FVector::ZeroVector : B;
	const float SafeS = FMath::IsFinite(Scalar) ? Scalar : 0.f;

	FVector Out = FVector::ZeroVector;
	switch (Operation)
	{
	case EComposableCameraVectorOperation::Add:      Out = SafeA + SafeB; break;
	case EComposableCameraVectorOperation::Subtract: Out = SafeA - SafeB; break;
	case EComposableCameraVectorOperation::Multiply: Out = SafeA * SafeB; break;
	case EComposableCameraVectorOperation::Scale:    Out = SafeA * static_cast<double>(SafeS); break;
	case EComposableCameraVectorOperation::Lerp:     Out = FMath::Lerp(SafeA, SafeB, FMath::Clamp(static_cast<double>(SafeS), 0.0, 1.0)); break;
	default: break;
	}
	Result = Out.ContainsNaN() ? FVector::ZeroVector : Out;
	SetOutputPinValue<FVector>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
}

void UComposableCameraVectorMathNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Vector3D, FString(), EComposableCameraPinDirection::Output);
	AddPin(OutPins, TEXT("A"), EComposableCameraPinType::Vector3D, A.ToString());
	AddPin(OutPins, TEXT("B"), EComposableCameraPinType::Vector3D, B.ToString());
	AddFloat(OutPins, TEXT("Scalar"), Scalar);
	AddPin(OutPins, TEXT("Operation"), EComposableCameraPinType::Enum,
		StaticEnum<EComposableCameraVectorOperation>()->GetNameStringByValue(static_cast<int64>(Operation)));
	OutPins.Last().EnumType = StaticEnum<EComposableCameraVectorOperation>();
	OutPins.Last().bDefaultAsPin = false;
}

void UComposableCameraScalarDamperNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();
	SmoothedValue = 0.f;
	bInitializedState = false;
}

void UComposableCameraScalarDamperNode::OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose&)
{
	const float Target = FMath::IsFinite(Value) ? Value : 0.f;
	if (!bInitializedState)
	{
		SmoothedValue = Target;
		bInitializedState = true;
		PublishResult(SmoothedValue);
		return;
	}
	const float SafeSpeed = FMath::Max(0.f, FMath::IsFinite(Speed) ? Speed : 0.f);
	const float SafeDT = FMath::Max(0.f, FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f);
	if (SafeSpeed <= UE_KINDA_SMALL_NUMBER)
	{
		PublishResult(SmoothedValue);
		return;
	}
	const float Alpha = 1.f - FMath::Exp(-SafeSpeed * SafeDT);
	SmoothedValue = FMath::Lerp(SmoothedValue, Target, FMath::Clamp(Alpha, 0.f, 1.f));
	PublishResult(SmoothedValue);
}

void UComposableCameraScalarDamperNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	Super::GetPinDeclarations_Implementation(OutPins);
	AddFloat(OutPins, TEXT("Value"), Value);
	AddFloat(OutPins, TEXT("Speed"), Speed);
}

void UComposableCameraVectorDamperNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();
	SmoothedValue = FVector::ZeroVector;
	bInitializedState = false;
}

void UComposableCameraVectorDamperNode::OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose&)
{
	const FVector Target = Value.ContainsNaN() ? FVector::ZeroVector : Value;
	if (!bInitializedState)
	{
		SmoothedValue = Target;
		bInitializedState = true;
		Result = SmoothedValue;
		SetOutputPinValue<FVector>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
		return;
	}
	const double SafeSpeed = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(Speed) ? Speed : 0.f));
	const double SafeDT = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));
	if (SafeSpeed > UE_DOUBLE_KINDA_SMALL_NUMBER)
	{
		const double Alpha = FMath::Clamp(1.0 - FMath::Exp(-SafeSpeed * SafeDT), 0.0, 1.0);
		SmoothedValue = FMath::Lerp(SmoothedValue, Target, Alpha);
	}
	Result = SmoothedValue.ContainsNaN() ? FVector::ZeroVector : SmoothedValue;
	SetOutputPinValue<FVector>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
}

void UComposableCameraVectorDamperNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Vector3D, FString(), EComposableCameraPinDirection::Output);
	AddPin(OutPins, TEXT("Value"), EComposableCameraPinType::Vector3D, Value.ToString());
	AddFloat(OutPins, TEXT("Speed"), Speed);
}

void UComposableCameraMakeVectorNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	const double SafeX = FMath::IsFinite(X) ? static_cast<double>(X) : 0.0;
	const double SafeY = FMath::IsFinite(Y) ? static_cast<double>(Y) : 0.0;
	const double SafeZ = FMath::IsFinite(Z) ? static_cast<double>(Z) : 0.0;
	Result = FVector(SafeX, SafeY, SafeZ);
	SetOutputPinValue<FVector>(ComposableCameraMathNodesPrivate::ResultPinName, Result);
}

void UComposableCameraMakeVectorNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, ResultPinName, EComposableCameraPinType::Vector3D, FString(), EComposableCameraPinDirection::Output);
	AddFloat(OutPins, TEXT("X"), X);
	AddFloat(OutPins, TEXT("Y"), Y);
	AddFloat(OutPins, TEXT("Z"), Z);
}

void UComposableCameraBreakVectorNode::OnTickNode_Implementation(float, const FComposableCameraPose&, FComposableCameraPose&)
{
	const FVector Safe = Value.ContainsNaN() ? FVector::ZeroVector : Value;
	auto ClampToFloat = [](double V) -> float
	{
		return FMath::IsFinite(V)
			? static_cast<float>(FMath::Clamp(V, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt)))
			: 0.f;
	};
	X = ClampToFloat(Safe.X);
	Y = ClampToFloat(Safe.Y);
	Z = ClampToFloat(Safe.Z);
	SetOutputPinValue<float>(TEXT("X"), X);
	SetOutputPinValue<float>(TEXT("Y"), Y);
	SetOutputPinValue<float>(TEXT("Z"), Z);
}

void UComposableCameraBreakVectorNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	using namespace ComposableCameraMathNodesPrivate;
	AddPin(OutPins, TEXT("Value"), EComposableCameraPinType::Vector3D, Value.ToString());
	AddPin(OutPins, TEXT("X"), EComposableCameraPinType::Float, FString(), EComposableCameraPinDirection::Output);
	AddPin(OutPins, TEXT("Y"), EComposableCameraPinType::Float, FString(), EComposableCameraPinDirection::Output);
	AddPin(OutPins, TEXT("Z"), EComposableCameraPinType::Float, FString(), EComposableCameraPinDirection::Output);
}
