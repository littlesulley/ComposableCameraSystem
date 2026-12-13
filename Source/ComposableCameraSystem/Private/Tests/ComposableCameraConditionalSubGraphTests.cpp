// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Tests/ComposableCameraReviewLifecycleTestObjects.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraConditionalBranchesTest,
	"ComposableCameraSystem.SubGraph.ConditionalBranches",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraConditionalBranchesTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Child(NewObject<UComposableCameraTypeAsset>());
	Child->NodeTemplates = { NewObject<UComposableCameraReviewCounterNode>(Child.Get()),
		NewObject<UComposableCameraFieldOfViewNode>(Child.Get()) };
	Child->ExecutionOrder = { 0, 1 };
	for (int32 Index : Child->ExecutionOrder)
	{
		auto& Step = Child->FullExecChain.AddDefaulted_GetRef();
		Step.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step.CameraNodeIndex = Index;
	}
	auto& Counter = Child->ExposedVariables.AddDefaulted_GetRef();
	Counter.VariableGuid = FGuid::NewGuid();
	Counter.VariableName = TEXT("Counter");
	Counter.VariableType = EComposableCameraPinType::Float;
	Counter.InitialValueString = TEXT("0");
	Counter.bResetEveryFrame = false;
	auto& Zoom = Child->ExposedParameters.AddDefaulted_GetRef();
	Zoom.ParameterName = TEXT("Zoom");
	Zoom.PinType = EComposableCameraPinType::Float;
	Zoom.TargetNodeIndex = 1;
	Zoom.TargetPinName = TEXT("FieldOfView");
	Child->Build(false);

	// The same asset is deliberately used twice. Its two counters must advance independently.
	TStrongObjectPtr<UComposableCameraTypeAsset> Parent(NewObject<UComposableCameraTypeAsset>());
	auto* Select = NewObject<UComposableCameraConditionalSubGraphNode>(Parent.Get());
	Select->SubGraphAsset = Child.Get();
	Select->FalseSubGraphAsset = Child.Get();
	Parent->NodeTemplates.Add(Select);
	Parent->ExecutionOrder.Add(0);
	Parent->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 });
	auto& Gate = Parent->ExposedParameters.AddDefaulted_GetRef();
	Gate.ParameterName = TEXT("Enabled");
	Gate.PinType = EComposableCameraPinType::Bool;
	Gate.TargetNodeIndex = 0;
	Gate.TargetPinName = TEXT("bCondition");
	Parent->NodePinOverrides.SetNum(1);
	auto Override = [&](FName Pin, const TCHAR* Value)
	{
		auto& Entry = Parent->NodePinOverrides[0].Overrides.AddDefaulted_GetRef();
		Entry.PinName = Pin;
		Entry.bHasDefaultOverride = true;
		Entry.DefaultValueOverride = Value;
	};
	Override(TEXT("True_Zoom"), TEXT("75"));
	Override(TEXT("False_Zoom"), TEXT("105"));
	Override(TEXT("True_Counter"), TEXT("10"));
	Override(TEXT("False_Counter"), TEXT("20"));
	Parent->Build(false);
	UTEST_EQUAL("Parent compiles", Parent->BuildStatus, EComposableCameraBuildStatus::Success);

	TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>());
	auto& Evaluator = Camera->GetEvaluator();
	FComposableCameraParameterBlock Params;
	Params.SetBool(TEXT("Enabled"), true);
	Evaluator.BuildFromTypeAsset(Parent.Get(), Params);
	Evaluator.BeginPlayEvaluator();
	UTEST_TRUE("Native wrapper uses the arena", Select->HasNativeNodeEvaluator());
	auto CheckBranch = [&](bool bTrue, double ExpectedCount, double ExpectedFov)
	{
		Params.SetBool(TEXT("Enabled"), bTrue);
		Parent->ApplyParameterInputs(*Evaluator.OwnedRuntimeDataBlock, Params, false, true);
		Evaluator.InvalidateTickCache();
		const FComposableCameraPose Result = Evaluator.TickEvaluator(1.f / 60.f);
		TestEqual(TEXT("Only the selected child advances"), Result.Position.X, ExpectedCount);
		TestTrue(TEXT("Each projection keeps its own FOV"), FMath::IsNearlyEqual(Result.GetEffectiveFieldOfView(), ExpectedFov, 0.01));
	};
	CheckBranch(true, 11.0, 75.0);
	CheckBranch(true, 12.0, 75.0);
	auto* BranchEvaluator = Evaluator.GetCameraNodeEvaluator(0);
	UTEST_NOT_NULL("Conditional evaluator installed", BranchEvaluator);
	TWeakObjectPtr<UComposableCameraCameraNodeBase> Trial(BranchEvaluator->EnsureLiveEditOverrideTemplate());
	UTEST_TRUE("Live Edit uses a private copy", Trial.IsValid() && Trial.Get() != Select);
	CollectGarbage(RF_NoFlags);
	TestTrue(TEXT("Evaluator owns the trial through GC"), Trial.IsValid() && BranchEvaluator->GetEffectiveTemplateBase() == Trial.Get());
	CheckBranch(false, 21.0, 105.0);
	BranchEvaluator->ClearLiveEditOverrideTemplate();
	TestTrue(TEXT("Discard restores the authored node"), BranchEvaluator->GetEffectiveTemplateBase() == Select);
	CheckBranch(true, 13.0, 75.0);
	Evaluator.StopEvaluation();
	CheckBranch(false, 22.0, 105.0);
	Evaluator.ResetState(FTransform::Identity);
	CheckBranch(true, 11.0, 75.0);
	CheckBranch(false, 21.0, 105.0);
	BranchEvaluator = Evaluator.GetCameraNodeEvaluator(0);
	UTEST_NOT_NULL("Conditional evaluator after reset", BranchEvaluator);
	auto* TrialNode = Cast<UComposableCameraConditionalSubGraphNode>(BranchEvaluator->EnsureLiveEditOverrideTemplate());
	UTEST_NOT_NULL("Trial conditional", TrialNode);
	const FName FalseAssetName = GET_MEMBER_NAME_CHECKED(UComposableCameraConditionalSubGraphNode, FalseSubGraphAsset);
	TrialNode->FalseSubGraphAsset = nullptr;
	BranchEvaluator->RefreshLiveEdit(FalseAssetName);
	FComposableCameraPose Upstream;
	Upstream.Position.X = 87.0;
	Upstream.SetFieldOfViewDegrees(66.0);
	Evaluator.InvalidateTickCache();
	const FComposableCameraPose PassThrough = Evaluator.TickWithInputPose(0.01f, Upstream);
	TestTrue(TEXT("Removing the active child cannot leak its previous pose"),
		PassThrough.Position.Equals(Upstream.Position) && FMath::IsNearlyEqual(PassThrough.GetEffectiveFieldOfView(), 66.0, 0.01));
	CheckBranch(true, 12.0, 75.0);
	BranchEvaluator->ClearLiveEditOverrideTemplate();
	BranchEvaluator->RefreshLiveEdit(FalseAssetName);
	CheckBranch(false, 21.0, 105.0);
	Evaluator.StopEvaluation();
	Evaluator.TeardownNodes();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraConditionalBranchValidationTest,
	"ComposableCameraSystem.SubGraph.ConditionalPassThroughAndValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraConditionalBranchValidationTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Parent(NewObject<UComposableCameraTypeAsset>());
	auto* Select = NewObject<UComposableCameraConditionalSubGraphNode>(Parent.Get());
	Select->bCondition = false;
	const FName MaxLength(*FString::ChrN(NAME_SIZE - 1, TEXT('X')));
	TestTrue(TEXT("An unrepresentable projected name is rejected before FName construction"),
		Select->GetProjectedPinName(1, MaxLength).IsNone());
	Parent->NodeTemplates.Add(Select);
	Parent->ExecutionOrder.Add(0);
	Parent->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 });
	Parent->Build(false);
	FComposableCameraEvaluator Evaluator;
	Evaluator.BuildFromTypeAsset(Parent.Get(), FComposableCameraParameterBlock{});
	Evaluator.BeginPlayEvaluator();
	FComposableCameraPose Input;
	Input.Position = FVector(22, 33, 44);
	Input.SetFieldOfViewDegrees(72.0);
	const FComposableCameraPose Result = Evaluator.TickWithInputPose(0.1f, Input);
	TestTrue(TEXT("Empty branch preserves input"), Result.Position.Equals(Input.Position)
		&& FMath::IsNearlyEqual(Result.GetEffectiveFieldOfView(), 72.0, 0.01));
	Evaluator.StopEvaluation();
	Evaluator.TeardownNodes();

	TStrongObjectPtr<UComposableCameraTypeAsset> Child(NewObject<UComposableCameraTypeAsset>());
	Select->FalseSubGraphAsset = Child.Get();
	Select->bCondition = true;
	Child->NodeTemplates.Add(NewObject<UComposableCameraMixingCameraNode>(Child.Get()));
	UTEST_EQUAL("Inactive branch still affects Sequencer compatibility",
		Select->GetLevelSequenceCompatibility(), EComposableCameraNodeLevelSequenceCompatibility::RequiresPCM);
	UTEST_EQUAL("Inactive branch still affects Patch compatibility",
		Select->GetPatchCompatibility(), EComposableCameraNodePatchCompatibility::Incompatible);
	auto* ReturnToParent = NewObject<UComposableCameraSubGraphNode>(Child.Get());
	ReturnToParent->SubGraphAsset = Parent.Get();
	Child->NodeTemplates.Add(ReturnToParent);
	FText Error;
	TestFalse(TEXT("False edge participates in cycle detection"),
		UComposableCameraSubGraphNode::ValidateSubGraphHierarchy(nullptr, Parent.Get(), Error));
	return true;
}

#endif
