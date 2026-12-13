// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "LevelSequence/ComposableCameraTypeAssetReference.h"
#include "Math/ComposableCameraNoise.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

namespace ComposableCameraBatch11RuntimeTestsPrivate
{
	static FComposableCameraInternalVariable& AddBatch11FloatVariable(
		TArray<FComposableCameraInternalVariable>& Vars, FName Name, bool bResetEveryFrame)
	{
		FComposableCameraInternalVariable& Var = Vars.AddDefaulted_GetRef();
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = Name;
		Var.VariableType = EComposableCameraPinType::Float;
		Var.bResetEveryFrame = bResetEveryFrame;
		return Var;
	}
}

// ---------------------------------------------------------------------------
// Cycle 11 (11C): ExposedParameters + ExposedVariables are distinct namespaces.
// Same-name entries must not clobber each other, and bResetEveryFrame variables
// must never enter the persistent snapshot.
// ---------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch11TypeAssetReferenceNamespaceSeparationTest,
	"ComposableCameraSystem.Batch11.TypeAssetReference.ParameterVariableNamespaceSeparation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch11TypeAssetReferenceNamespaceSeparationTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch11RuntimeTestsPrivate;

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

	FComposableCameraExposedParameter& Param = TypeAsset->ExposedParameters.AddDefaulted_GetRef();
	Param.ParameterName = TEXT("Shared");
	Param.PinType = EComposableCameraPinType::Float;

	AddBatch11FloatVariable(TypeAsset->ExposedVariables, TEXT("Shared"), false);
	AddBatch11FloatVariable(TypeAsset->ExposedVariables, TEXT("PerFrame"), true);

	FComposableCameraTypeAssetReference Ref;
	Ref.TypeAsset = TypeAsset.Get();
	Ref.RebuildBagsFromTypeAsset();

	UTEST_TRUE("Parameter bag holds Shared", Ref.Parameters.FindPropertyDescByName(TEXT("Shared")) != nullptr);
	UTEST_TRUE("Variable bag holds Shared", Ref.Variables.FindPropertyDescByName(TEXT("Shared")) != nullptr);

	UTEST_TRUE("Set parameter Shared", Ref.Parameters.SetValueFloat(TEXT("Shared"), 1.0f) == EPropertyBagResult::Success);
	UTEST_TRUE("Set variable Shared", Ref.Variables.SetValueFloat(TEXT("Shared"), 2.0f) == EPropertyBagResult::Success);
	UTEST_TRUE("Set variable PerFrame", Ref.Variables.SetValueFloat(TEXT("PerFrame"), 3.0f) == EPropertyBagResult::Success);

	FComposableCameraParameterBlock OutParams;
	FComposableCameraParameterBlock OutVars;
	FComposableCameraParameterBlock Snapshot;
	Ref.BuildParameterAndVariableBlocks(OutParams, OutVars, &Snapshot);

	float ParamValue = 0.f;
	float VarValue = 0.f;
	float PerFrameValue = 0.f;
	UTEST_TRUE("Parameter block has Shared", OutParams.Get(TEXT("Shared"), ParamValue));
	UTEST_TRUE("Variable block has Shared", OutVars.Get(TEXT("Shared"), VarValue));
	UTEST_TRUE("Variable block has PerFrame", OutVars.Get(TEXT("PerFrame"), PerFrameValue));
	UTEST_EQUAL("Parameter value not clobbered by same-name variable", ParamValue, 1.0f);
	UTEST_EQUAL("Variable value not clobbered by same-name parameter", VarValue, 2.0f);
	UTEST_EQUAL("PerFrame variable emitted", PerFrameValue, 3.0f);
	UTEST_FALSE("Parameter block must not contain variable-only names", OutParams.HasValue(TEXT("PerFrame")));
	UTEST_TRUE("Persistent variable snapshotted", Snapshot.HasValue(TEXT("Shared")));
	UTEST_FALSE("bResetEveryFrame variable never snapshotted", Snapshot.HasValue(TEXT("PerFrame")));

	// Second build with unchanged bags: persistent variable suppressed, per-frame always re-emitted.
	FComposableCameraParameterBlock OutParams2;
	FComposableCameraParameterBlock OutVars2;
	Ref.BuildParameterAndVariableBlocks(OutParams2, OutVars2, &Snapshot);
	UTEST_FALSE("Unchanged persistent variable not re-emitted", OutVars2.HasValue(TEXT("Shared")));
	UTEST_TRUE("Per-frame variable re-emitted every build", OutVars2.HasValue(TEXT("PerFrame")));
	UTEST_TRUE("Parameters always emitted", OutParams2.HasValue(TEXT("Shared")));

	return true;
}

// ---------------------------------------------------------------------------
// Cycle 11 (11A): DeduplicateExposedNames must propagate variable renames into
// SetVariable exec entries by GUID, so writes keep targeting the renamed decl.
// ---------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch11DeduplicatePropagatesSetVariableTest,
	"ComposableCameraSystem.Batch11.TypeAsset.DeduplicatePropagatesSetVariableRename",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch11DeduplicatePropagatesSetVariableTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch11RuntimeTestsPrivate;

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));

	const FComposableCameraInternalVariable& First =
		AddBatch11FloatVariable(TypeAsset->ExposedVariables, TEXT("Dup"), false);
	const FGuid FirstGuid = First.VariableGuid;
	const FComposableCameraInternalVariable& Second =
		AddBatch11FloatVariable(TypeAsset->InternalVariables, TEXT("Dup"), false);
	const FGuid SecondGuid = Second.VariableGuid;

	FComposableCameraExecEntry& EntryFirst = TypeAsset->FullExecChain.AddDefaulted_GetRef();
	EntryFirst.EntryType = EComposableCameraExecEntryType::SetVariable;
	EntryFirst.VariableGuid = FirstGuid;
	EntryFirst.VariableName = TEXT("Dup");

	FComposableCameraExecEntry& EntrySecond = TypeAsset->FullExecChain.AddDefaulted_GetRef();
	EntrySecond.EntryType = EComposableCameraExecEntryType::SetVariable;
	EntrySecond.VariableGuid = SecondGuid;
	EntrySecond.VariableName = TEXT("Dup");

	FComposableCameraExecEntry& ComputeEntry = TypeAsset->ComputeFullExecChain.AddDefaulted_GetRef();
	ComputeEntry.EntryType = EComposableCameraExecEntryType::SetVariable;
	ComputeEntry.VariableGuid = SecondGuid;
	ComputeEntry.VariableName = TEXT("Dup");

	AddExpectedMessage(TEXT("Duplicate internal variable name"), EAutomationExpectedErrorFlags::Contains, 1);
	UTEST_TRUE("Duplicate renamed", TypeAsset->DeduplicateExposedNames());

	const FName RenamedName = TypeAsset->InternalVariables[0].VariableName;
	UTEST_NOT_EQUAL("Internal variable renamed", RenamedName, FName(TEXT("Dup")));
	UTEST_EQUAL("Exposed variable keeps first name", TypeAsset->ExposedVariables[0].VariableName, FName(TEXT("Dup")));
	UTEST_EQUAL("SetVariable for first decl unchanged", TypeAsset->FullExecChain[0].VariableName, FName(TEXT("Dup")));
	UTEST_EQUAL("SetVariable for renamed decl follows GUID", TypeAsset->FullExecChain[1].VariableName, RenamedName);
	UTEST_EQUAL("Compute SetVariable for renamed decl follows GUID", TypeAsset->ComputeFullExecChain[0].VariableName, RenamedName);

	return true;
}

// ---------------------------------------------------------------------------
// Cycle 11 (11B): Perlin noise with absurd frequency/lacunarity must stay finite.
// ---------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch11PerlinExtremeFrequencyFiniteTest,
	"ComposableCameraSystem.Batch11.Noise.PerlinExtremeFrequencyStaysFinite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch11PerlinExtremeFrequencyFiniteTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraSystem::Noise;

	FPerlinNoise1D Noise;
	Noise.Initialize(1e30f, 4, 1e10f, 0.5f, 7u, true);
	for (int32 Step = 0; Step < 64; ++Step)
	{
		const float Sample = Noise.GenerateNormalized(1.0f / 60.0f);
		UTEST_TRUE("Sample finite under extreme frequency", FMath::IsFinite(Sample));
	}

	Noise.UpdateParameters(TNumericLimits<float>::Max(), 4, TNumericLimits<float>::Max(), 0.5f);
	for (int32 Step = 0; Step < 64; ++Step)
	{
		const float Sample = Noise.GenerateNormalized(1000.0f);
		UTEST_TRUE("Sample finite after extreme UpdateParameters + huge dt", FMath::IsFinite(Sample));
	}

	const float NaNValue = FMath::Sqrt(-1.0f);
	const float AfterNaN = Noise.GenerateNormalized(NaNValue);
	UTEST_TRUE("NaN DeltaTime does not poison output", FMath::IsFinite(AfterNaN));
	const float Recovered = Noise.GenerateNormalized(1.0f / 60.0f);
	UTEST_TRUE("Noise recovers after NaN DeltaTime", FMath::IsFinite(Recovered));

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
