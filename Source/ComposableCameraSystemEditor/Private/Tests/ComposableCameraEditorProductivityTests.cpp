// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraphNode_Comment.h"
#include "Editors/ComposableCameraLiveEditSession.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Logging/TokenizedMessage.h"
#include "Misc/AutomationTest.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraSmoothTransition.h"
#include "UObject/GCObject.h"
#include "UObject/StrongObjectPtr.h"
#include "Widgets/SComposableCameraFindInGraph.h"
#include "Widgets/SComposableCameraTransitionMatrix.h"

namespace
{
	struct FProductivityPIEWorldScope : public FGCObject
	{
		TObjectPtr<UWorld> World = nullptr;

		FProductivityPIEWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::PIE, false);
		}

		~FProductivityPIEWorldScope()
		{
			if (World)
			{
				World->DestroyWorld(false);
			}
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(World);
		}
		virtual FString GetReferencerName() const override { return TEXT("FProductivityPIEWorldScope"); }
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraNodeMuteAndLiveEditTest,
	"ComposableCameraSystem.Editor.Productivity.NodeMuteEvaluationRoundTripAndLiveEdit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraNodeMuteAndLiveEditTest::RunTest(const FString& /*Parameters*/)
{
	FProductivityPIEWorldScope Scope;

	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	// Node 0: Lowered inline ScalarMath (60 + 25 = 85) -> wired into Node 1: FieldOfViewNode, followed by Node 2: CameraOffsetNode
	UComposableCameraScalarMathNode* MathNode = NewObject<UComposableCameraScalarMathNode>(Asset.Get(), NAME_None, RF_Transactional);
	MathNode->Operation = EComposableCameraScalarOperation::Add;
	MathNode->A = 60.f;
	MathNode->B = 25.f;

	UComposableCameraFieldOfViewNode* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(Asset.Get(), NAME_None, RF_Transactional);
	FOVNode->FieldOfView = 55.f;
	FOVNode->bIsMuted = true; // Authored muted!

	UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Asset.Get(), NAME_None, RF_Transactional);
	OffsetNode->CameraOffset = FVector(-180.0, 0.0, 40.0);

	Asset->NodeTemplates = { MathNode, FOVNode, OffsetNode };
	Asset->NodePinOverrides.SetNum(3);

	FComposableCameraPinConnection MathToFov;
	MathToFov.SourceNodeIndex = 0;
	MathToFov.SourcePinName = TEXT("Result");
	MathToFov.TargetNodeIndex = 1;
	MathToFov.TargetPinName = TEXT("FieldOfView");
	Asset->PinConnections.Add(MathToFov);

	Asset->ExecutionOrder = { 0, 1, 2 };
	for (int32 i = 0; i < 3; ++i)
	{
		Asset->FullExecChain.Add(FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, i });
	}
	Asset->Build(false);

	// 1. Verify Graph <-> TypeAsset round-trip preserves bIsMuted
	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset.Get(), NAME_None, RF_Transactional | RF_Transient);
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = Asset.Get();
	Asset->EditorGraph = Graph;
	Graph->RebuildFromTypeAsset();
	Graph->SyncToTypeAsset();
	TestTrue(TEXT("bIsMuted survives RebuildFromTypeAsset -> SyncToTypeAsset round-trip"),
		Asset->NodeTemplates[1] && Asset->NodeTemplates[1]->bIsMuted);
	TestFalse(TEXT("Unmuted sibling nodes stay unmuted after round-trip"),
		Asset->NodeTemplates[2]->bIsMuted);

	// 2. Verify runtime evaluation skips muted FOVNode while still executing OffsetNode
	TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(Scope.World));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), Asset.Get(), FComposableCameraParameterBlock{});

	++GFrameCounter;
	FComposableCameraPose Pose1 = Camera->GetEvaluator().TickEvaluator(0.016f);
	// Default FComposableCameraPose leaves FieldOfView unset (-1, 35mm Super35 ~39.15 deg); muted FOVNode (85 deg) is skipped!
	const FComposableCameraPose DefaultPose;
	TestTrue(TEXT("Muted FOVNode is bypassed during TickEvaluator (pose keeps default untouched FOV)"),
		Pose1.FieldOfView < 0.0 && FMath::IsNearlyEqual(Pose1.GetEffectiveFieldOfView(), DefaultPose.GetEffectiveFieldOfView(), 1e-3));
	TestTrue(TEXT("Downstream unmuted CameraOffsetNode still executes normally"),
		Pose1.Position.Equals(FVector(-180.0, 0.0, 40.0), 1e-2));

	// 3. Verify PIE LiveEdit hot-unmute, hot-mute, Reset, and ApplyToAsset
	FComposableCameraLiveEditSession Session;
	if (!TestTrue(TEXT("LiveEdit binds to PIE camera"), Session.BindCamera(Camera.Get())))
	{
		return false;
	}
	TestTrue(TEXT("LiveEdit reads authored mute state on Node 1"), Session.IsNodeMuted(1));

	FString Reason;
	TestTrue(TEXT("LiveEdit hot-unmutes Node 1 in PIE"), Session.SetNodeMuted(1, false, Reason));
	++GFrameCounter;
	FComposableCameraPose PoseUnmuted = Camera->GetEvaluator().TickEvaluator(0.016f);
	TestTrue(TEXT("Hot-unmuted FOVNode now applies wired 85 deg FOV from ScalarMath"),
		FMath::IsNearlyEqual(PoseUnmuted.GetEffectiveFieldOfView(), 85.0, 1e-2));

	// Also hot-mute lowered inline ScalarMathNode (Node 0) and verify LiveEdit reset restores both!
	TestTrue(TEXT("LiveEdit hot-mutes lowered inline ScalarMathNode (Node 0)"), Session.SetNodeMuted(0, true, Reason));
	TestTrue(TEXT("Session tracks mute changes"), Session.HasChanges() && Session.HasOverrides());

	TestTrue(TEXT("LiveEdit Reset restores baseline mute states"), Session.Reset());
	TestTrue(TEXT("Node 1 returns to baseline muted"), Session.IsNodeMuted(1));
	TestFalse(TEXT("Node 0 returns to baseline unmuted"), Session.IsNodeMuted(0));

	// ApplyToAsset commits mute toggle back onto authored NodeTemplates
	TestTrue(TEXT("Toggle Node 2 muted for ApplyToAsset"), Session.SetNodeMuted(2, true, Reason));
	TestTrue(TEXT("ApplyToAsset writes mute change to TypeAsset"), Session.ApplyToAsset(Reason));
	TestTrue(TEXT("Authored Node 2 template now persists bIsMuted = true"), Asset->NodeTemplates[2]->bIsMuted);

	Camera->Retire();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraFindInGraphSearchTest,
	"ComposableCameraSystem.Editor.Productivity.FindInGraphMultiDimensionSearch",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraFindInGraphSearchTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	UComposableCameraFieldOfViewNode* FOVNode = NewObject<UComposableCameraFieldOfViewNode>(Asset.Get());
	UComposableCameraCameraOffsetNode* MutedOffset = NewObject<UComposableCameraCameraOffsetNode>(Asset.Get());
	MutedOffset->bIsMuted = true;

	Asset->NodeTemplates = { FOVNode, MutedOffset };
	Asset->NodePinOverrides.SetNum(2);
	{
		FComposableCameraPinOverride Ov;
		Ov.PinName = TEXT("FieldOfView");
		Ov.bHasDefaultOverride = true;
		Ov.DefaultValueOverride = TEXT("88.5");
		Asset->NodePinOverrides[0].Overrides.Add(Ov);
	}

	FComposableCameraExposedParameter HeroFovParam;
	HeroFovParam.ParameterName = TEXT("HeroFOV");
	HeroFovParam.PinType = EComposableCameraPinType::Float;
	HeroFovParam.TargetNodeIndex = 0;
	HeroFovParam.TargetPinName = TEXT("FieldOfView");
	Asset->ExposedParameters.Add(HeroFovParam);

	FComposableCameraInternalVariable SprintVar;
	SprintVar.VariableGuid = FGuid::NewGuid();
	SprintVar.VariableName = TEXT("SprintBlendAlpha");
	SprintVar.VariableType = EComposableCameraPinType::Float;
	Asset->InternalVariables.Add(SprintVar);

	UComposableCameraNodeGraph* Graph = NewObject<UComposableCameraNodeGraph>(Asset.Get(), NAME_None, RF_Transactional | RF_Transient);
	Graph->Schema = UComposableCameraNodeGraphSchema::StaticClass();
	Graph->OwningTypeAsset = Asset.Get();
	Asset->EditorGraph = Graph;
	Graph->RebuildFromTypeAsset();

	// Place a Get Variable node and a Comment node on the canvas, plus flag an error on FOV graph node
	UComposableCameraVariableGraphNode* VarGetNode = NewObject<UComposableCameraVariableGraphNode>(Graph);
	VarGetNode->VariableGuid = SprintVar.VariableGuid;
	VarGetNode->VariableName = SprintVar.VariableName;
	VarGetNode->bIsSetter = false;
	VarGetNode->CreateNewGuid();
	VarGetNode->AllocateDefaultPins();
	Graph->AddNode(VarGetNode, false, false);

	UEdGraphNode_Comment* Comment = NewObject<UEdGraphNode_Comment>(Graph);
	Comment->CreateNewGuid();
	Comment->NodeComment = TEXT("Boss Arena Framing Section");
	Graph->AddNode(Comment, false, false);

	for (UEdGraphNode* Raw : Graph->Nodes)
	{
		if (UComposableCameraNodeGraphNode* CamGraphNode = Cast<UComposableCameraNodeGraphNode>(Raw))
		{
			if (CamGraphNode->NodeTemplate == FOVNode)
			{
				CamGraphNode->bHasCompilerMessage = true;
				CamGraphNode->ErrorType = EMessageSeverity::Error;
				CamGraphNode->ErrorMsg = TEXT("Synthetic test validation error");
			}
		}
	}

	UEdGraphNode* LastJumpedNode = nullptr;
	bool bFocusedAssetRoot = false;
	TSharedRef<SComposableCameraFindInGraph> FindWidget = SNew(SComposableCameraFindInGraph)
		.TypeAsset(Asset.Get())
		.NodeGraph(Graph)
		.OnJumpToNode_Lambda([&LastJumpedNode](UEdGraphNode* Node) { LastJumpedNode = Node; })
		.OnFocusTypeAssetRoot_Lambda([&bFocusedAssetRoot]() { bFocusedAssetRoot = true; });

	TArray<TSharedPtr<FComposableCameraGraphSearchResult>> Matches;

	// 1. Search "muted" -> finds MutedOffset node
	const int32 MutedCount = FindWidget->ExecuteSearchForTesting(TEXT("muted"), &Matches);
	TestEqual(TEXT("Searching 'muted' matches the single muted node"), MutedCount, 1);
	if (MutedCount == 1)
	{
		UComposableCameraNodeGraphNode* MatchedGraphNode = Cast<UComposableCameraNodeGraphNode>(Matches[0]->TargetNode.Get());
		TestTrue(TEXT("Matched muted graph node points to MutedOffset template"),
			MatchedGraphNode && MatchedGraphNode->NodeTemplate == MutedOffset);
	}

	// 2. Search "error" -> finds FOVNode flagged with compiler error
	TestEqual(TEXT("Searching 'error' matches the error-badged node"),
		FindWidget->ExecuteSearchForTesting(TEXT("error")), 1);

	// 3. Search "HeroFOV" -> finds both the exposed pin on FOVNode and the ExposedParameter definition
	TestTrue(TEXT("Searching 'HeroFOV' matches exposed parameter & pin"),
		FindWidget->ExecuteSearchForTesting(TEXT("HeroFOV")) >= 1);

	// 4. Search "SprintBlendAlpha" -> matches both internal variable definition and placed Get node
	TestEqual(TEXT("Searching 'SprintBlendAlpha' matches definition and placed Get node"),
		FindWidget->ExecuteSearchForTesting(TEXT("SprintBlendAlpha")), 2);

	// 5. Search "Boss Arena" -> matches comment box
	const int32 CommentCount = FindWidget->ExecuteSearchForTesting(TEXT("Boss Arena"), &Matches);
	TestEqual(TEXT("Searching 'Boss Arena' matches canvas comment box"), CommentCount, 1);
	if (CommentCount == 1)
	{
		TestEqual(TEXT("Comment result targets UEdGraphNode_Comment"), Matches[0]->TargetNode.Get(), static_cast<UEdGraphNode*>(Comment));
	}

	(void)LastJumpedNode;
	(void)bFocusedAssetRoot;
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraTransitionMatrixScoringAndConflictsTest,
	"ComposableCameraSystem.Editor.Productivity.TransitionTableMatrixScoringAndConflicts",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraTransitionMatrixScoringAndConflictsTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> CamA(NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CamA_MatrixTest")));
	TStrongObjectPtr<UComposableCameraTypeAsset> CamB(NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CamB_MatrixTest")));
	TStrongObjectPtr<UComposableCameraTypeAsset> CamC(NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("CamC_MatrixTest")));

	UComposableCameraLinearTransition* CamAExit = NewObject<UComposableCameraLinearTransition>(CamA.Get());
	CamAExit->SetTransitionTime(0.2f);
	CamA->ExitTransition = CamAExit;

	UComposableCameraSmoothTransition* CamBEnter = NewObject<UComposableCameraSmoothTransition>(CamB.Get());
	CamBEnter->SetTransitionTime(0.6f);
	CamB->EnterTransition = CamBEnter;

	TStrongObjectPtr<UComposableCameraTransitionTableDataAsset> Table(
		NewObject<UComposableCameraTransitionTableDataAsset>(GetTransientPackage(), NAME_None, RF_Transactional));

	// Verify fallback chain before adding table entries
	{
		const FComposableCameraTransitionPairEvaluation EvalAC = Table->EvaluatePairDetailed(CamA.Get(), CamC.Get());
		TestEqual(TEXT("CamA -> CamC falls back to Source.ExitTransition"),
			EvalAC.ResolutionSource, EComposableCameraTransitionResolutionSource::SourceExitFallback);
		TestEqual(TEXT("CamA -> CamC uses CamAExit"),
			EvalAC.ResolvedTransition, static_cast<UComposableCameraTransitionBase*>(CamAExit));

		const FComposableCameraTransitionPairEvaluation EvalCB = Table->EvaluatePairDetailed(CamC.Get(), CamB.Get());
		TestEqual(TEXT("CamC -> CamB falls back to Target.EnterTransition"),
			EvalCB.ResolutionSource, EComposableCameraTransitionResolutionSource::TargetEnterFallback);
		TestEqual(TEXT("CamC -> CamB uses CamBEnter"),
			EvalCB.ResolvedTransition, static_cast<UComposableCameraTransitionBase*>(CamBEnter));

		const FComposableCameraTransitionPairEvaluation EvalCA = Table->EvaluatePairDetailed(CamC.Get(), CamA.Get());
		TestEqual(TEXT("CamC -> CamA falls back to HardCut"),
			EvalCA.ResolutionSource, EComposableCameraTransitionResolutionSource::HardCut);
	}

	// Entry 0: Wildcard * -> CamB (Score = 1 + 3 = 4)
	{
		FComposableCameraTransitionTableEntry WildToB;
		WildToB.bMatchAnySource = true;
		WildToB.TargetTypeAsset = CamB.Get();
		UComposableCameraLinearTransition* T0 = NewObject<UComposableCameraLinearTransition>(Table.Get());
		T0->SetTransitionTime(0.3f);
		WildToB.Transition = T0;
		Table->Entries.Add(WildToB);
	}

	// Entry 1: Exact CamA -> CamB (Score = 3 + 3 = 6, beats Entry 0's Score 4)
	UComposableCameraSmoothTransition* T1 = NewObject<UComposableCameraSmoothTransition>(Table.Get());
	T1->SetTransitionTime(0.45f);
	{
		FComposableCameraTransitionTableEntry ExactAB;
		ExactAB.SourceTypeAsset = CamA.Get();
		ExactAB.TargetTypeAsset = CamB.Get();
		ExactAB.Transition = T1;
		Table->Entries.Add(ExactAB);
	}

	// Entry 2: Duplicate Equal-Score CamA -> CamB (Score = 6 -> shadowed by Entry 1!)
	{
		FComposableCameraTransitionTableEntry ShadowedAB;
		ShadowedAB.SourceTypeAsset = CamA.Get();
		ShadowedAB.TargetTypeAsset = CamB.Get();
		UComposableCameraLinearTransition* T2 = NewObject<UComposableCameraLinearTransition>(Table.Get());
		T2->SetTransitionTime(0.9f);
		ShadowedAB.Transition = T2;
		Table->Entries.Add(ShadowedAB);
	}

	const FComposableCameraTransitionPairEvaluation EvalAB = Table->EvaluatePairDetailed(CamA.Get(), CamB.Get());
	TestEqual(TEXT("Exact rule (Score 6) beats Wildcard rule (Score 4)"), EvalAB.WinningEntryIndex, 1);
	TestEqual(TEXT("Exact pair scores 6"), EvalAB.WinningScore, 6);
	TestEqual(TEXT("Runtime FindTransition matches EvaluatePairDetailed winner"),
		Table->FindTransition(CamA.Get(), CamB.Get()), static_cast<UComposableCameraTransitionBase*>(T1));
	TestEqual(TEXT("Equal-score duplicate rule #2 is flagged as shadowed"),
		EvalAB.ShadowedEqualScoreEntryIndices.Num(), 1);
	if (!EvalAB.ShadowedEqualScoreEntryIndices.IsEmpty())
	{
		TestEqual(TEXT("Shadowed rule index is 2"), EvalAB.ShadowedEqualScoreEntryIndices[0], 2);
	}

	// Build SComposableCameraTransitionMatrix and verify conflict detection + rule creation
	TSharedRef<SComposableCameraTransitionMatrix> Matrix = SNew(SComposableCameraTransitionMatrix)
		.TransitionTable(Table.Get());

	TestTrue(TEXT("Matrix detects equal-score conflict cell"),
		Matrix->GetTotalConflictCellCountForTesting() >= 1);

	const int32 CreatedIdx = Matrix->CreateRuleForPairForTesting(CamA.Get(), CamC.Get(), /*bBidirectional=*/true);
	TestTrue(TEXT("Matrix creates new bidirectional CamA <-> CamC rule"), CreatedIdx != INDEX_NONE);

	const FComposableCameraTransitionPairEvaluation EvalCA_After = Table->EvaluatePairDetailed(CamC.Get(), CamA.Get());
	TestEqual(TEXT("Reverse CamC -> CamA now resolves via newly created bidirectional rule"),
		EvalCA_After.WinningEntryIndex, CreatedIdx);
	TestTrue(TEXT("Reverse direction flag is recorded"), EvalCA_After.bMatchedViaReverseDirection);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
