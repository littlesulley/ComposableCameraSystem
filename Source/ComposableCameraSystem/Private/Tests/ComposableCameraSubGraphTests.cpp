// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/SceneComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraPivotOffsetNode.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/StrongObjectPtr.h"

namespace
{
	struct FSubGraphTestWorldScope
	{
		UWorld* World = nullptr;

		FSubGraphTestWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		~FSubGraphTestWorldScope()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};
	struct FTestEvaluatorGCScope : public FGCObject
	{
		FComposableCameraEvaluator& Ref;
		explicit FTestEvaluatorGCScope(FComposableCameraEvaluator& InRef) : Ref(InRef) {}
		virtual void AddReferencedObjects(FReferenceCollector& Collector) override { Ref.AddReferencedObjects(Collector); }
		virtual FString GetReferencerName() const override { return TEXT("FTestEvaluatorGCScope"); }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraSubGraphNestedParameterAndOutputTest,
	"ComposableCameraSystem.SubGraph.NestedParameterAndOutputPinForwarding",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraSubGraphNestedParameterAndOutputTest::RunTest(const FString& /*Parameters*/)
{
	FSubGraphTestWorldScope Scope;
	AActor* PivotActor = Scope.World->SpawnActor<AActor>();
	USceneComponent* RootComp = NewObject<USceneComponent>(PivotActor, TEXT("TestRoot"));
	RootComp->Mobility = EComponentMobility::Movable;
	PivotActor->SetRootComponent(RootComp);
	RootComp->RegisterComponent();
	PivotActor->SetActorLocation(FVector(100.0, 200.0, 300.0));

	// 1. Leaf Sub-Graph: ReceivePivotActor (exposed 'Subject') -> PivotOffset (exposed 'LocalOffset') -> SetVariable('OutPivot')
	TStrongObjectPtr<UComposableCameraTypeAsset> LeafSubGraph(NewObject<UComposableCameraTypeAsset>());
	UComposableCameraReceivePivotActorNode* ReceivePivot = NewObject<UComposableCameraReceivePivotActorNode>(LeafSubGraph.Get());
	UComposableCameraPivotOffsetNode* PivotOffset = NewObject<UComposableCameraPivotOffsetNode>(LeafSubGraph.Get());
	LeafSubGraph->NodeTemplates = { ReceivePivot, PivotOffset };

	// Wire ReceivePivot.PivotPosition -> PivotOffset.PivotPosition
	FComposableCameraPinConnection InternalWire;
	InternalWire.SourceNodeIndex = 0;
	InternalWire.SourcePinName = TEXT("PivotPosition");
	InternalWire.TargetNodeIndex = 1;
	InternalWire.TargetPinName = TEXT("PivotPosition");
	LeafSubGraph->PinConnections.Add(InternalWire);

	// Expose Subject (Actor) and LocalOffset (Vector3D)
	{
		FComposableCameraExposedParameter SubjectParam;
		SubjectParam.ParameterName = TEXT("Subject");
		SubjectParam.PinType = EComposableCameraPinType::Actor;
		SubjectParam.TargetNodeIndex = 0;
		SubjectParam.TargetPinName = TEXT("PivotActor");
		SubjectParam.bRequired = true;
		LeafSubGraph->ExposedParameters.Add(SubjectParam);

		FComposableCameraExposedParameter OffsetParam;
		OffsetParam.ParameterName = TEXT("LocalOffset");
		OffsetParam.PinType = EComposableCameraPinType::Vector3D;
		OffsetParam.TargetNodeIndex = 1;
		OffsetParam.TargetPinName = TEXT("PivotOffset");
		LeafSubGraph->ExposedParameters.Add(OffsetParam);
	}

	// Declare ExposedVariable 'OutPivot' written by SetVariable so SubGraphNode publishes it as an Output pin!
	FGuid OutPivotGuid = FGuid::NewGuid();
	{
		FComposableCameraInternalVariable OutPivotVar;
		OutPivotVar.VariableGuid = OutPivotGuid;
		OutPivotVar.VariableName = TEXT("OutPivot");
		OutPivotVar.VariableType = EComposableCameraPinType::Vector3D;
		LeafSubGraph->ExposedVariables.Add(OutPivotVar);
	}

	LeafSubGraph->ExecutionOrder = { 0, 1 };
	{
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		FComposableCameraExecEntry E1;
		E1.EntryType = EComposableCameraExecEntryType::CameraNode;
		E1.CameraNodeIndex = 1;
		FComposableCameraExecEntry SetVar;
		SetVar.EntryType = EComposableCameraExecEntryType::SetVariable;
		SetVar.CameraNodeIndex = 1;
		SetVar.SourcePinName = TEXT("PivotPosition");
		SetVar.VariableGuid = OutPivotGuid;
		SetVar.VariableName = TEXT("OutPivot");
		SetVar.VariableSlotSize = GetVariableSlotSize(EComposableCameraPinType::Vector3D);
		LeafSubGraph->FullExecChain = { E0, E1, SetVar };
	}
	LeafSubGraph->Build(false);

	// 2. Parent Graph: SubGraphNode(LeafSubGraph) -> CameraOffsetNode (wired from SubGraphNode.OutPivot) -> FOVSubGraph
	TStrongObjectPtr<UComposableCameraTypeAsset> FOVSubGraph(NewObject<UComposableCameraTypeAsset>());
	{
		UComposableCameraFieldOfViewNode* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(FOVSubGraph.Get());
		FOVSubGraph->NodeTemplates = { FOVNode };
		FComposableCameraExposedParameter FOVParam;
		FOVParam.ParameterName = TEXT("TargetFOV");
		FOVParam.PinType = EComposableCameraPinType::Float;
		FOVParam.TargetNodeIndex = 0;
		FOVParam.TargetPinName = TEXT("FieldOfView");
		FOVSubGraph->ExposedParameters.Add(FOVParam);
		FOVSubGraph->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E0;
		E0.EntryType = EComposableCameraExecEntryType::CameraNode;
		E0.CameraNodeIndex = 0;
		FOVSubGraph->FullExecChain = { E0 };
		FOVSubGraph->Build(false);
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(NewObject<UComposableCameraTypeAsset>());
	UComposableCameraSubGraphNode* SubPivotNode = NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubPivotNode->SubGraphAsset = LeafSubGraph.Get();

	UComposableCameraCameraOffsetNode* CamOffsetNode = NewObject<UComposableCameraCameraOffsetNode>(ParentAsset.Get());
	CamOffsetNode->CameraOffset = FVector(-250.0, 0.0, 50.0);

	UComposableCameraSubGraphNode* SubFOVNode = NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubFOVNode->SubGraphAsset = FOVSubGraph.Get();

	ParentAsset->NodeTemplates = { SubPivotNode, CamOffsetNode, SubFOVNode };

	// Per-instance NodePinOverrides on SubPivotNode.LocalOffset and SubFOVNode.TargetFOV
	ParentAsset->NodePinOverrides.SetNum(3);
	{
		FComposableCameraPinOverride LocalOffsetOverride;
		LocalOffsetOverride.PinName = TEXT("LocalOffset");
		LocalOffsetOverride.bHasDefaultOverride = true;
		LocalOffsetOverride.DefaultValueOverride = FVector(0.0, 0.0, 80.0).ToString();
		ParentAsset->NodePinOverrides[0].Overrides.Add(LocalOffsetOverride);

		FComposableCameraPinOverride FOVOverride;
		FOVOverride.PinName = TEXT("TargetFOV");
		FOVOverride.bHasDefaultOverride = true;
		FOVOverride.DefaultValueOverride = TEXT("77.5");
		ParentAsset->NodePinOverrides[2].Overrides.Add(FOVOverride);
	}

	// Re-expose SubPivotNode.Subject as ParentAsset's own 'MainSubject' ExposedParameter
	{
		FComposableCameraExposedParameter ReExposedSubject;
		ReExposedSubject.ParameterName = TEXT("MainSubject");
		ReExposedSubject.PinType = EComposableCameraPinType::Actor;
		ReExposedSubject.TargetNodeIndex = 0;
		ReExposedSubject.TargetPinName = TEXT("Subject");
		ReExposedSubject.bRequired = true;
		ParentAsset->ExposedParameters.Add(ReExposedSubject);
	}

	// Wire SubPivotNode.OutPivot -> CamOffsetNode.PivotPosition!
	{
		FComposableCameraPinConnection OutPivotWire;
		OutPivotWire.SourceNodeIndex = 0;
		OutPivotWire.SourcePinName = TEXT("OutPivot");
		OutPivotWire.TargetNodeIndex = 1;
		OutPivotWire.TargetPinName = TEXT("PivotPosition");
		ParentAsset->PinConnections.Add(OutPivotWire);
	}

	ParentAsset->ExecutionOrder = { 0, 1, 2 };
	for (int32 i = 0; i < 3; ++i)
	{
		FComposableCameraExecEntry Step;
		Step.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step.CameraNodeIndex = i;
		ParentAsset->FullExecChain.Add(Step);
	}
	ParentAsset->Build(false);
	TestEqual(TEXT("Parent with 2 SubGraphNodes builds cleanly without errors"),
		ParentAsset->BuildStatus, EComposableCameraBuildStatus::Success);

	// 3. Evaluate ParentAsset in Arena evaluator (zero runtime UObject node clones!)
	FComposableCameraParameterBlock Params;
	Params.SetActor(TEXT("MainSubject"), PivotActor);

	FComposableCameraEvaluator Evaluator;
	FTestEvaluatorGCScope EvalGC(Evaluator);
	Evaluator.BindContext(nullptr, Scope.World);
	Evaluator.BuildFromTypeAsset(ParentAsset.Get(), Params);
	Evaluator.BeginPlayEvaluator();

	TestNull(TEXT("SubGraphNode runs natively in Arena without UObject clone"), Evaluator.CameraNodes[0].Get());

	// Survives GC via FSubGraphNodeEvaluator::OnAddReferencedObjects
	CollectGarbage(RF_NoFlags);

	const FComposableCameraPose Result = Evaluator.TickEvaluator(0.016f);
	// Expected position: PivotActor (100, 200, 300) + LocalOffset (0, 0, 80) + CamOffset (-250, 0, 50) = (-150, 200, 430)
	TestTrue(TEXT("SubGraph forwards Actor & Vector inputs and emits OutPivot to downstream CameraOffset"),
		Result.Position.Equals(FVector(-150.0, 200.0, 430.0), 1e-2));
	TestTrue(TEXT("Second SubGraph applies overridden TargetFOV (77.5 deg)"),
		FMath::IsNearlyEqual(Result.GetEffectiveFieldOfView(), 77.5, 1e-2));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraSubGraphCycleAndDiamondValidationTest,
	"ComposableCameraSystem.SubGraph.CycleRejectionAndDiamondReuse",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraSubGraphCycleAndDiamondValidationTest::RunTest(const FString& /*Parameters*/)
{
	FSubGraphTestWorldScope Scope;

	// 1. Diamond DAG reuse: Root -> {BranchB, BranchC} -> SharedLeaf must SUCCEED!
	TStrongObjectPtr<UComposableCameraTypeAsset> SharedLeaf(NewObject<UComposableCameraTypeAsset>());
	{
		UComposableCameraPivotOffsetNode* N = NewObject<UComposableCameraPivotOffsetNode>(SharedLeaf.Get());
		SharedLeaf->NodeTemplates = { N };
		SharedLeaf->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E{ EComposableCameraExecEntryType::CameraNode, 0 };
		SharedLeaf->FullExecChain = { E };
		SharedLeaf->Build(false);
	}

	auto MakeBranch = [&](UComposableCameraTypeAsset* Child)
	{
		UComposableCameraTypeAsset* Branch = NewObject<UComposableCameraTypeAsset>();
		UComposableCameraSubGraphNode* Sub = NewObject<UComposableCameraSubGraphNode>(Branch);
		Sub->SubGraphAsset = Child;
		Branch->NodeTemplates = { Sub };
		Branch->ExecutionOrder = { 0 };
		FComposableCameraExecEntry E{ EComposableCameraExecEntryType::CameraNode, 0 };
		Branch->FullExecChain = { E };
		Branch->Build(false);
		return Branch;
	};

	TStrongObjectPtr<UComposableCameraTypeAsset> BranchB(MakeBranch(SharedLeaf.Get()));
	TStrongObjectPtr<UComposableCameraTypeAsset> BranchC(MakeBranch(SharedLeaf.Get()));

	TStrongObjectPtr<UComposableCameraTypeAsset> DiamondRoot(NewObject<UComposableCameraTypeAsset>());
	{
		UComposableCameraSubGraphNode* Sub1 = NewObject<UComposableCameraSubGraphNode>(DiamondRoot.Get());
		Sub1->SubGraphAsset = BranchB.Get();
		UComposableCameraSubGraphNode* Sub2 = NewObject<UComposableCameraSubGraphNode>(DiamondRoot.Get());
		Sub2->SubGraphAsset = BranchC.Get();
		DiamondRoot->NodeTemplates = { Sub1, Sub2 };
		DiamondRoot->ExecutionOrder = { 0, 1 };
		DiamondRoot->FullExecChain = {
			FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 },
			FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 1 }
		};
		DiamondRoot->Build(false);
	}
	TestNotEqual(TEXT("Diamond DAG reuse is valid (not flagged as a cycle)"),
		DiamondRoot->BuildStatus, EComposableCameraBuildStatus::Failed);

	// 2. Direct self-cycle (A -> A) and transitive cycle (BranchB -> DiamondRoot -> BranchB) must FAIL validation and safely no-op at runtime!
	TStrongObjectPtr<UComposableCameraTypeAsset> SelfCycle(NewObject<UComposableCameraTypeAsset>());
	{
		UComposableCameraSubGraphNode* Sub = NewObject<UComposableCameraSubGraphNode>(SelfCycle.Get());
		Sub->SubGraphAsset = SelfCycle.Get();
		SelfCycle->NodeTemplates = { Sub };
		SelfCycle->ExecutionOrder = { 0 };
		SelfCycle->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
		SelfCycle->Build(false);
	}
	TestEqual(TEXT("Direct self-cycle fails Build validation"),
		SelfCycle->BuildStatus, EComposableCameraBuildStatus::Failed);

	// Transitive cycle: SharedLeaf -> DiamondRoot -> BranchB -> SharedLeaf
	UComposableCameraSubGraphNode* BackEdge = NewObject<UComposableCameraSubGraphNode>(SharedLeaf.Get());
	BackEdge->SubGraphAsset = DiamondRoot.Get();
	SharedLeaf->NodeTemplates.Add(BackEdge);
	DiamondRoot->Build(false);
	TestEqual(TEXT("Transitive 3-hop Sub-Graph cycle fails Build validation"),
		DiamondRoot->BuildStatus, EComposableCameraBuildStatus::Failed);

	// Runtime safety guard: evaluating an unvalidated cyclic asset must abort cleanly without stack overflow!
	AddExpectedError(TEXT("Circular Sub-Graph reference detected"), EAutomationExpectedErrorFlags::Contains, 2);
	FComposableCameraEvaluator CyclicEval;
	CyclicEval.BindContext(nullptr, Scope.World);
	CyclicEval.BuildFromTypeAsset(DiamondRoot.Get(), FComposableCameraParameterBlock{});
	CyclicEval.BeginPlayEvaluator();
	const FComposableCameraPose SafePose = CyclicEval.TickEvaluator(0.016f);
	TestTrue(TEXT("Cyclic Sub-Graph short-circuits safely without crashing"), SafePose.Position.IsNearlyZero());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
