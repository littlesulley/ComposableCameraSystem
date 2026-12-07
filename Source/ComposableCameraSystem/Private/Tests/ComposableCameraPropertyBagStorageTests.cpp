// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraLensNode.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraPropertyBagParameterRowTest,
	"ComposableCameraSystem.PropertyBag.ParameterTableRowRoundTripAndFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPropertyBagParameterRowTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>());
	auto* Lens = NewObject<UComposableCameraLensNode>(Type.Get());
	Lens->FocalLength = 50.f;
	Type->NodeTemplates.Add(Lens);
	Type->NodePinOverrides.AddDefaulted();

	auto& Param = Type->ExposedParameters.AddDefaulted_GetRef();
	Param.ParameterName = TEXT("FocalLength");
	Param.PinType = EComposableCameraPinType::Float;
	Param.TargetNodeIndex = 0;
	Param.TargetPinName = TEXT("FocalLength");

	auto& ExpVar = Type->ExposedVariables.AddDefaulted_GetRef();
	ExpVar.VariableName = TEXT("OffsetVec");
	ExpVar.VariableType = EComposableCameraPinType::Vector3D;
	TestTrue(TEXT("SetBagValueFromString populates vector"),
		UE::ComposableCameras::ExposedBag::SetBagValueFromString(
			ExpVar.InitialValueBag,
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EComposableCameraPinType::Vector3D,
			nullptr,
			nullptr,
			TEXT("(X=1.0,Y=2.0,Z=3.0)")));

	FComposableCameraParameterTableRow Row;
	// Typed PropertyBag override takes precedence over legacy Values and TypeAsset defaults.
	Row.Parameters.PropertyBag.AddProperty(TEXT("FocalLength"), EPropertyBagPropertyType::Float);
	Row.Parameters.PropertyBag.SetValueFloat(TEXT("FocalLength"), 85.f);
	Row.Parameters.Values.Add(TEXT("FocalLength"), TEXT("12.0")); // Stale legacy value must not win.

	FComposableCameraParameterBlock Block;
	Row.BuildParameterBlock(*Type.Get(), Block, TEXT("PropertyBagTest"));

	float OutFocal = 0.f;
	TestTrue(TEXT("FocalLength read from Block"), Block.Get<float>(TEXT("FocalLength"), OutFocal));
	TestEqual(TEXT("Typed PropertyBag wins over stale legacy Values"), OutFocal, 85.f);

	FVector OutVec = FVector::ZeroVector;
	TestTrue(TEXT("ExposedVariable initial value copied from InitialValueBag"), Block.Get<FVector>(TEXT("OffsetVec"), OutVec));
	TestTrue(TEXT("Vector value matches InitialValueBag"), OutVec.Equals(FVector(1.0, 2.0, 3.0), 0.01));

	// Verify legacy Values fallback still works when PropertyBag has no entry for that key.
	Row.Parameters.PropertyBag.RemovePropertyByName(TEXT("FocalLength"));
	Row.BuildParameterBlock(*Type.Get(), Block, TEXT("LegacyFallbackTest"));
	TestTrue(TEXT("Legacy fallback FocalLength read"), Block.Get<float>(TEXT("FocalLength"), OutFocal));
	TestEqual(TEXT("Legacy string value used when bag entry absent"), OutFocal, 12.f);

	// Verify type-mismatched PropertyBag entry is ignored safely.
	Row.Parameters.Values.Reset();
	Row.Parameters.PropertyBag.AddProperty(TEXT("FocalLength"), EPropertyBagPropertyType::Int32);
	Row.Parameters.PropertyBag.SetValueInt32(TEXT("FocalLength"), 999);
	Row.BuildParameterBlock(*Type.Get(), Block, TEXT("MismatchFallbackTest"));
	TestTrue(TEXT("Fallback to TypeAsset default after type mismatch"), Block.Get<float>(TEXT("FocalLength"), OutFocal));
	TestEqual(TEXT("TypeAsset default 50.0 used when bag type mismatches"), OutFocal, 50.f);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraInternalVariableBagMigrationTest,
	"ComposableCameraSystem.PropertyBag.InternalVariableLegacyMigration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraInternalVariableBagMigrationTest::RunTest(const FString& Parameters)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>());
	auto& IntVar = Type->InternalVariables.AddDefaulted_GetRef();
	IntVar.VariableName = TEXT("Counter");
	IntVar.VariableType = EComposableCameraPinType::Int32;
	IntVar.InitialValueString = TEXT("42");

	auto& RotVar = Type->ExposedVariables.AddDefaulted_GetRef();
	RotVar.VariableName = TEXT("AimRot");
	RotVar.VariableType = EComposableCameraPinType::Rotator;
	RotVar.InitialValueString = TEXT("(Pitch=10.0,Yaw=20.0,Roll=30.0)");

	TestFalse(TEXT("Before migration bag has no typed value"), IntVar.HasTypedInitialValue());
	TestTrue(TEXT("MigrateLegacyInitialValueString migrates Int32"), IntVar.MigrateLegacyInitialValueString());
	TestTrue(TEXT("Int32 now has typed bag value"), IntVar.HasTypedInitialValue());
	TestTrue(TEXT("Legacy string cleared after migration"), IntVar.InitialValueString.IsEmpty());
	TestEqual(TEXT("GetInitialValueAsString exports migrated Int32"), IntVar.GetInitialValueAsString(), TEXT("42"));

	TestTrue(TEXT("MigrateLegacyInitialValueString migrates Rotator"), RotVar.MigrateLegacyInitialValueString());
	TestTrue(TEXT("Rotator now has typed bag value"), RotVar.HasTypedInitialValue());
	TestTrue(TEXT("Rotator legacy string cleared"), RotVar.InitialValueString.IsEmpty());

	FComposableCameraRuntimeDataBlock DataBlock;
	FComposableCameraParameterBlock EmptyParams;
	Type->InstantiateCompiledDataBlock(DataBlock, EmptyParams);

	const int32* CounterOffset = DataBlock.InternalVariableOffsets.Find(TEXT("Counter"));
	const int32* AimRotOffset = DataBlock.InternalVariableOffsets.Find(TEXT("AimRot"));
	if (!TestNotNull(TEXT("Counter offset exists"), CounterOffset) || !TestNotNull(TEXT("AimRot offset exists"), AimRotOffset))
	{
		return false;
	}
	TestEqual(TEXT("RuntimeDataBlock seeded Int32 from InitialValueBag"), DataBlock.ReadValue<int32>(*CounterOffset), 42);
	TestTrue(TEXT("RuntimeDataBlock seeded Rotator from InitialValueBag"),
		DataBlock.ReadValue<FRotator>(*AimRotOffset).Equals(FRotator(10.0, 20.0, 30.0), 0.01));

	// Changing variable type invalidates old bag value cleanly (no cross-type corruption).
	IntVar.VariableType = EComposableCameraPinType::Float;
	TestFalse(TEXT("Changing VariableType invalidates stale Int32 bag"), IntVar.HasTypedInitialValue());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
