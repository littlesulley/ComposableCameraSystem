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

// ---------------------------------------------------------------------------
// Native Arena Node Evaluators (Zero DuplicateObject)
// ---------------------------------------------------------------------------

namespace
{
	FORCEINLINE float SanitizeFiniteFloat(float V)
	{
		return FMath::IsFinite(V) ? V : 0.f;
	}

	class FScalarMathNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraScalarMathNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraScalarOperation> OperationIn;
		TComposableCameraNodeInput<float> AIn;
		TComposableCameraNodeInput<float> BIn;
		TComposableCameraNodeInput<float> DivZeroIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("Operation"), OperationIn, T->Operation);
			Binder.BindInput(TEXT("A"), AIn, T->A);
			Binder.BindInput(TEXT("B"), BIn, T->B);
			Binder.BindInput(TEXT("DivideByZeroValue"), DivZeroIn, T->DivideByZeroValue);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float A = AIn.Get(DB);
			const float B = BIn.Get(DB);
			const float DivZero = DivZeroIn.Get(DB);
			float Val = 0.f;
			switch (OperationIn.Get(DB))
			{
			case EComposableCameraScalarOperation::Add: Val = A + B; break;
			case EComposableCameraScalarOperation::Subtract: Val = A - B; break;
			case EComposableCameraScalarOperation::Multiply: Val = A * B; break;
			case EComposableCameraScalarOperation::Divide: Val = FMath::Abs(B) <= UE_SMALL_NUMBER ? DivZero : A / B; break;
			case EComposableCameraScalarOperation::Minimum: Val = FMath::IsFinite(A) && FMath::IsFinite(B) ? FMath::Min(A, B) : 0.f; break;
			case EComposableCameraScalarOperation::Maximum: Val = FMath::IsFinite(A) && FMath::IsFinite(B) ? FMath::Max(A, B) : 0.f; break;
			case EComposableCameraScalarOperation::Absolute: Val = FMath::Abs(A); break;
			default: break;
			}
			ResultOut.Write(DB, SanitizeFiniteFloat(Val));
		}
	};

	class FClampNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraClampNode>
	{
		TComposableCameraNodeInput<float> ValueIn;
		TComposableCameraNodeInput<float> MinIn;
		TComposableCameraNodeInput<float> MaxIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindInput(TEXT("Minimum"), MinIn, T->Minimum);
			Binder.BindInput(TEXT("Maximum"), MaxIn, T->Maximum);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float V = ValueIn.Get(DB);
			const float Lo = MinIn.Get(DB);
			const float Hi = MaxIn.Get(DB);
			ResultOut.Write(DB, (FMath::IsFinite(V) && FMath::IsFinite(Lo) && FMath::IsFinite(Hi))
				? FMath::Clamp(V, FMath::Min(Lo, Hi), FMath::Max(Lo, Hi)) : 0.f);
		}
	};

	class FRemapNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraRemapNode>
	{
		TComposableCameraNodeInput<float> ValueIn, InMinIn, InMaxIn, OutMinIn, OutMaxIn;
		TComposableCameraNodeInput<bool> ClampIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindInput(TEXT("InputMin"), InMinIn, T->InputMin);
			Binder.BindInput(TEXT("InputMax"), InMaxIn, T->InputMax);
			Binder.BindInput(TEXT("OutputMin"), OutMinIn, T->OutputMin);
			Binder.BindInput(TEXT("OutputMax"), OutMaxIn, T->OutputMax);
			Binder.BindInput(TEXT("bClampInput"), ClampIn, T->bClampInput);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float Val = ValueIn.Get(DB);
			const float InMin = InMinIn.Get(DB);
			const float InMax = InMaxIn.Get(DB);
			const float OutMin = OutMinIn.Get(DB);
			const float OutMax = OutMaxIn.Get(DB);
			if (!FMath::IsFinite(Val) || !FMath::IsFinite(InMin) || !FMath::IsFinite(InMax)
				|| !FMath::IsFinite(OutMin) || !FMath::IsFinite(OutMax))
			{
				ResultOut.Write(DB, 0.f);
				return;
			}
			const double Width = static_cast<double>(InMax) - InMin;
			if (FMath::Abs(Width) <= UE_SMALL_NUMBER)
			{
				ResultOut.Write(DB, SanitizeFiniteFloat(OutMin));
				return;
			}
			double AlphaValue = (static_cast<double>(Val) - InMin) / Width;
			if (ClampIn.Get(DB)) AlphaValue = FMath::Clamp(AlphaValue, 0.0, 1.0);
			const double Mapped = FMath::Lerp(static_cast<double>(OutMin), static_cast<double>(OutMax), AlphaValue);
			ResultOut.Write(DB, (FMath::IsFinite(Mapped) && FMath::Abs(Mapped) <= MAX_flt) ? static_cast<float>(Mapped) : 0.f);
		}
	};

	class FLerpNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraLerpNode>
	{
		TComposableCameraNodeInput<float> AIn, BIn, AlphaIn;
		TComposableCameraNodeInput<bool> ClampIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("A"), AIn, T->A);
			Binder.BindInput(TEXT("B"), BIn, T->B);
			Binder.BindInput(TEXT("Alpha"), AlphaIn, T->Alpha);
			Binder.BindInput(TEXT("bClampAlpha"), ClampIn, T->bClampAlpha);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float A = AIn.Get(DB);
			const float B = BIn.Get(DB);
			const float Alpha = AlphaIn.Get(DB);
			if (!FMath::IsFinite(A) || !FMath::IsFinite(B) || !FMath::IsFinite(Alpha))
			{
				ResultOut.Write(DB, 0.f);
				return;
			}
			const double Weight = ClampIn.Get(DB) ? FMath::Clamp(static_cast<double>(Alpha), 0.0, 1.0) : static_cast<double>(Alpha);
			const double Interp = FMath::Lerp(static_cast<double>(A), static_cast<double>(B), Weight);
			ResultOut.Write(DB, (FMath::IsFinite(Interp) && FMath::Abs(Interp) <= MAX_flt) ? static_cast<float>(Interp) : 0.f);
		}
	};

	class FCurveSampleNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraCurveSampleNode>
	{
		TComposableCameraNodeObjectInput<UCurveFloat> CurveIn;
		TComposableCameraNodeInput<float> InputIn, FallbackIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindObjectInput(TEXT("Curve"), CurveIn, T->Curve.Get());
			Binder.BindInput(TEXT("Input"), InputIn, T->Input);
			Binder.BindInput(TEXT("FallbackValue"), FallbackIn, T->FallbackValue);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			UCurveFloat* Curve = CurveIn.Get(DB);
			const float InVal = InputIn.Get(DB);
			const float Out = (IsValid(Curve) && FMath::IsFinite(InVal)) ? Curve->GetFloatValue(InVal) : FallbackIn.Get(DB);
			ResultOut.Write(DB, SanitizeFiniteFloat(Out));
		}
	};

	class FSelectNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraSelectNode>
	{
		TComposableCameraNodeInput<bool> CondIn;
		TComposableCameraNodeInput<float> TrueIn, FalseIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("bCondition"), CondIn, T->bCondition);
			Binder.BindInput(TEXT("TrueValue"), TrueIn, T->TrueValue);
			Binder.BindInput(TEXT("FalseValue"), FalseIn, T->FalseValue);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			ResultOut.Write(DB, SanitizeFiniteFloat(CondIn.Get(DB) ? TrueIn.Get(DB) : FalseIn.Get(DB)));
		}
	};

	class FFloatToDoubleNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraFloatToDoubleNode>
	{
		TComposableCameraNodeInput<float> ValueIn;
		TComposableCameraNodeOutput<double> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float Val = ValueIn.Get(DB);
			ResultOut.Write(DB, FMath::IsFinite(Val) ? static_cast<double>(Val) : 0.0);
		}
	};

	class FDoubleToFloatNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraDoubleToFloatNode>
	{
		TComposableCameraNodeInput<double> ValueIn;
		TComposableCameraNodeOutput<float> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const double Val = ValueIn.Get(DB);
			ResultOut.Write(DB, FMath::IsFinite(Val)
				? static_cast<float>(FMath::Clamp(Val, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt)))
				: 0.f);
		}
	};

	class FCompareNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraCompareNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraCompareOperation> OpIn;
		TComposableCameraNodeInput<float> AIn, BIn, TolIn;
		TComposableCameraNodeOutput<bool> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("Operation"), OpIn, T->Operation);
			Binder.BindInput(TEXT("A"), AIn, T->A);
			Binder.BindInput(TEXT("B"), BIn, T->B);
			Binder.BindInput(TEXT("Tolerance"), TolIn, T->Tolerance);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float A = AIn.Get(DB);
			const float B = BIn.Get(DB);
			bool bOut = false;
			if (FMath::IsFinite(A) && FMath::IsFinite(B))
			{
				const float Tol = TolIn.Get(DB);
				const float SafeTol = FMath::Max(0.f, FMath::IsFinite(Tol) ? Tol : 0.f);
				switch (OpIn.Get(DB))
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
			ResultOut.Write(DB, bOut);
		}
	};

	class FBooleanLogicNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraBooleanLogicNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraBooleanOperation> OpIn;
		TComposableCameraNodeInput<bool> AIn, BIn;
		TComposableCameraNodeOutput<bool> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("Operation"), OpIn, T->Operation);
			Binder.BindInput(TEXT("bA"), AIn, T->bA);
			Binder.BindInput(TEXT("bB"), BIn, T->bB);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const bool bA = AIn.Get(DB);
			const bool bB = BIn.Get(DB);
			bool bOut = false;
			switch (OpIn.Get(DB))
			{
			case EComposableCameraBooleanOperation::AND: bOut = (bA && bB); break;
			case EComposableCameraBooleanOperation::OR:  bOut = (bA || bB); break;
			case EComposableCameraBooleanOperation::XOR: bOut = (bA != bB); break;
			case EComposableCameraBooleanOperation::NOT: bOut = !bA; break;
			default: break;
			}
			ResultOut.Write(DB, bOut);
		}
	};

	class FIsValidActorNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraIsValidActorNode>
	{
		TComposableCameraNodeActorInput<AActor> ActorIn;
		TComposableCameraNodeOutput<bool> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindActorInput(TEXT("Actor"), ActorIn, T->Actor.Get());
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			ResultOut.Write(DB, IsValid(ActorIn.Get(DB)));
		}
	};

	class FVectorMathNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraVectorMathNode>
	{
		TComposableCameraNodeEnumInput<EComposableCameraVectorOperation> OpIn;
		TComposableCameraNodeInput<FVector> AIn, BIn;
		TComposableCameraNodeInput<float> ScalarIn;
		TComposableCameraNodeOutput<FVector> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindEnumInput(TEXT("Operation"), OpIn, T->Operation);
			Binder.BindInput(TEXT("A"), AIn, T->A);
			Binder.BindInput(TEXT("B"), BIn, T->B);
			Binder.BindInput(TEXT("Scalar"), ScalarIn, T->Scalar);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector RawA = AIn.Get(DB);
			const FVector RawB = BIn.Get(DB);
			const float RawS = ScalarIn.Get(DB);
			const FVector SafeA = RawA.ContainsNaN() ? FVector::ZeroVector : RawA;
			const FVector SafeB = RawB.ContainsNaN() ? FVector::ZeroVector : RawB;
			const float SafeS = FMath::IsFinite(RawS) ? RawS : 0.f;
			FVector Out = FVector::ZeroVector;
			switch (OpIn.Get(DB))
			{
			case EComposableCameraVectorOperation::Add:      Out = SafeA + SafeB; break;
			case EComposableCameraVectorOperation::Subtract: Out = SafeA - SafeB; break;
			case EComposableCameraVectorOperation::Multiply: Out = SafeA * SafeB; break;
			case EComposableCameraVectorOperation::Scale:    Out = SafeA * static_cast<double>(SafeS); break;
			case EComposableCameraVectorOperation::Lerp:     Out = FMath::Lerp(SafeA, SafeB, FMath::Clamp(static_cast<double>(SafeS), 0.0, 1.0)); break;
			default: break;
			}
			ResultOut.Write(DB, Out.ContainsNaN() ? FVector::ZeroVector : Out);
		}
	};

	class FScalarDamperNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraScalarDamperNode>
	{
		TComposableCameraNodeInput<float> ValueIn, SpeedIn;
		TComposableCameraNodeOutput<float> ResultOut;
		float SmoothedValue = 0.f;
		bool bInitializedState = false;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindInput(TEXT("Speed"), SpeedIn, T->Speed);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnInitialize() override
		{
			SmoothedValue = 0.f;
			bInitializedState = false;
		}
		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float RawVal = ValueIn.Get(DB);
			const float Target = FMath::IsFinite(RawVal) ? RawVal : 0.f;
			if (!bInitializedState)
			{
				SmoothedValue = Target;
				bInitializedState = true;
				ResultOut.Write(DB, SanitizeFiniteFloat(SmoothedValue));
				return;
			}
			const float RawSpeed = SpeedIn.Get(DB);
			const float SafeSpeed = FMath::Max(0.f, FMath::IsFinite(RawSpeed) ? RawSpeed : 0.f);
			const float SafeDT = FMath::Max(0.f, FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f);
			if (SafeSpeed > UE_KINDA_SMALL_NUMBER)
			{
				const float Alpha = 1.f - FMath::Exp(-SafeSpeed * SafeDT);
				SmoothedValue = FMath::Lerp(SmoothedValue, Target, FMath::Clamp(Alpha, 0.f, 1.f));
			}
			ResultOut.Write(DB, SanitizeFiniteFloat(SmoothedValue));
		}
	};

	class FVectorDamperNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraVectorDamperNode>
	{
		TComposableCameraNodeInput<FVector> ValueIn;
		TComposableCameraNodeInput<float> SpeedIn;
		TComposableCameraNodeOutput<FVector> ResultOut;
		FVector SmoothedValue = FVector::ZeroVector;
		bool bInitializedState = false;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindInput(TEXT("Speed"), SpeedIn, T->Speed);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnInitialize() override
		{
			SmoothedValue = FVector::ZeroVector;
			bInitializedState = false;
		}
		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector RawVal = ValueIn.Get(DB);
			const FVector Target = RawVal.ContainsNaN() ? FVector::ZeroVector : RawVal;
			if (!bInitializedState)
			{
				SmoothedValue = Target;
				bInitializedState = true;
				ResultOut.Write(DB, SmoothedValue);
				return;
			}
			const float RawSpeed = SpeedIn.Get(DB);
			const double SafeSpeed = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(RawSpeed) ? RawSpeed : 0.f));
			const double SafeDT = FMath::Max(0.0, static_cast<double>(FMath::IsFinite(DeltaTime) ? DeltaTime : 0.f));
			if (SafeSpeed > UE_DOUBLE_KINDA_SMALL_NUMBER)
			{
				const double Alpha = FMath::Clamp(1.0 - FMath::Exp(-SafeSpeed * SafeDT), 0.0, 1.0);
				SmoothedValue = FMath::Lerp(SmoothedValue, Target, Alpha);
			}
			ResultOut.Write(DB, SmoothedValue.ContainsNaN() ? FVector::ZeroVector : SmoothedValue);
		}
	};

	class FMakeVectorNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraMakeVectorNode>
	{
		TComposableCameraNodeInput<float> XIn, YIn, ZIn;
		TComposableCameraNodeOutput<FVector> ResultOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("X"), XIn, T->X);
			Binder.BindInput(TEXT("Y"), YIn, T->Y);
			Binder.BindInput(TEXT("Z"), ZIn, T->Z);
			Binder.BindOutput(ComposableCameraMathNodesPrivate::ResultPinName, ResultOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const float X = XIn.Get(DB);
			const float Y = YIn.Get(DB);
			const float Z = ZIn.Get(DB);
			ResultOut.Write(DB, FVector(
				FMath::IsFinite(X) ? static_cast<double>(X) : 0.0,
				FMath::IsFinite(Y) ? static_cast<double>(Y) : 0.0,
				FMath::IsFinite(Z) ? static_cast<double>(Z) : 0.0));
		}
	};

	class FBreakVectorNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraBreakVectorNode>
	{
		TComposableCameraNodeInput<FVector> ValueIn;
		TComposableCameraNodeOutput<float> XOut, YOut, ZOut;
	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("Value"), ValueIn, T->Value);
			Binder.BindOutput(TEXT("X"), XOut);
			Binder.BindOutput(TEXT("Y"), YOut);
			Binder.BindOutput(TEXT("Z"), ZOut);
		}
		virtual void OnTick(float, const FComposableCameraPose&, FComposableCameraPose&) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector Raw = ValueIn.Get(DB);
			const FVector Safe = Raw.ContainsNaN() ? FVector::ZeroVector : Raw;
			auto ClampToFloat = [](double V) -> float
			{
				return FMath::IsFinite(V)
					? static_cast<float>(FMath::Clamp(V, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt)))
					: 0.f;
			};
			XOut.Write(DB, ClampToFloat(Safe.X));
			YOut.Write(DB, ClampToFloat(Safe.Y));
			ZOut.Write(DB, ClampToFloat(Safe.Z));
		}
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraScalarMathNode, FScalarMathNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraClampNode, FClampNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraRemapNode, FRemapNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraLerpNode, FLerpNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraCurveSampleNode, FCurveSampleNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraSelectNode, FSelectNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraFloatToDoubleNode, FFloatToDoubleNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraDoubleToFloatNode, FDoubleToFloatNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraCompareNode, FCompareNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraBooleanLogicNode, FBooleanLogicNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraIsValidActorNode, FIsValidActorNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraVectorMathNode, FVectorMathNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraScalarDamperNode, FScalarDamperNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraVectorDamperNode, FVectorDamperNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraMakeVectorNode, FMakeVectorNodeEvaluator)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraBreakVectorNode, FBreakVectorNodeEvaluator)
