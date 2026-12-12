// Copyright 2026 Sulley. All Rights Reserved.
#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Tests/ComposableCameraBatch6CoreTestObjects.h"
#include "UObject/GCObject.h"

namespace ComposableCameraReviewMixing
{
	// Trace the runtime clone during its callback without collecting an unprotected node.
	class FChildCollector final : public FReferenceCollector
	{
	public:
		bool bFoundChild = false;

		virtual void HandleObjectReference(UObject*& Object, const UObject*, const FProperty*) override
		{
			if (auto* Child = Cast<UComposableCameraBatch6ReentrantInitNode>(Object); Child && Child->GetOwningEvaluator())
			{
				bFoundChild = true;
			}
		}
		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
	};

	void BuildAsset(UComposableCameraTypeAsset* Asset, UComposableCameraCameraNodeBase* Node)
	{
		Asset->NodeTemplates.Add(Node);
		Asset->NodePinOverrides.AddDefaulted();
		Asset->ExecutionOrder.Add(0);
		auto& Step = Asset->FullExecChain.AddDefaulted_GetRef();
		Step.EntryType = EComposableCameraExecEntryType::CameraNode;
		Step.CameraNodeIndex = 0;
		Asset->Build(false);
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewMixingChildReferences,
	"ComposableCameraSystem.Review.EvaluatorCallbacks.MixingChildReferences",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewMixingChildReferences::RunTest(const FString&)
{
	using namespace ComposableCameraReviewMixing;
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	ON_SCOPE_EXIT
	{
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	auto* PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_NOT_NULL("Player camera manager", PCM);

	auto* Child = NewObject<UComposableCameraTypeAsset>();
	BuildAsset(Child, NewObject<UComposableCameraBatch6ReentrantInitNode>(Child));
	FComposableCameraMixingCameraNodeCameraDefinition Definition;
	Definition.CameraTypeAsset = Child;
	Definition.ActivationParams.bPreserveCameraPose = false;

	int32 Initializers = 0;
	auto CheckParent = [&](UComposableCameraTypeAsset* Asset, const TCHAR* Label)
	{
		auto* Camera = NewObject<UComposableCameraInstance>(PCM);
		Camera->GetEvaluator().BindContext(PCM, Camera);
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
		{
			++Initializers;
			FChildCollector Collector;
			UComposableCameraInstance::AddReferencedObjects(Camera, Collector);
			TestTrue(Label, Collector.bFoundChild);
		};
		Camera->GetEvaluator().BuildFromTypeAsset(Asset, {});
		UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
		Camera->Retire();
	};

	auto* Parent = NewObject<UComposableCameraTypeAsset>();
	auto* Mixer = NewObject<UComposableCameraMixingCameraNode>(Parent);
	Mixer->Cameras.Add(Definition);
	BuildAsset(Parent, Mixer);
	CheckParent(Parent, TEXT("Native mixer traces the child during initialization"));

	auto* Graph = NewObject<UComposableCameraTypeAsset>();
	auto* SubGraph = NewObject<UComposableCameraSubGraphNode>(Graph);
	SubGraph->SubGraphAsset = Child;
	BuildAsset(Graph, SubGraph);
	CheckParent(Graph, TEXT("Subgraph traces the child during initialization"));

	auto* Legacy = NewObject<UComposableCameraMixingCameraNode>(PCM);
	Legacy->BindContextForModifierScratch(nullptr, nullptr, PCM, nullptr, INDEX_NONE);
	Legacy->Cameras.Add(Definition);
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		++Initializers;
		FChildCollector Collector;
		UComposableCameraMixingCameraNode::AddReferencedObjects(Legacy, Collector);
		TestTrue(TEXT("Legacy mixer traces the child during initialization"), Collector.bFoundChild);
	};
	Legacy->OnInitialize_Implementation();
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
	Legacy->OnTeardown();
	TestEqual(TEXT("All three children initialized"), Initializers, 3);

	// Teardown in the first child's initializer cancels construction of its sibling.
	auto* TwoChildParent = NewObject<UComposableCameraTypeAsset>();
	auto* TwoChildMixer = NewObject<UComposableCameraMixingCameraNode>(TwoChildParent);
	TwoChildMixer->Cameras = { Definition, Definition };
	BuildAsset(TwoChildParent, TwoChildMixer);
	auto* Camera = NewObject<UComposableCameraInstance>(PCM);
	Camera->GetEvaluator().BindContext(PCM, Camera);
	Initializers = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		if (++Initializers == 1) Camera->GetEvaluator().TeardownNodes();
	};
	Camera->GetEvaluator().BuildFromTypeAsset(TwoChildParent, {});
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
	TestEqual(TEXT("Native mixer stops building after teardown"), Initializers, 1);
	Camera->Retire();

	Legacy->Cameras.Add(Definition);
	Initializers = 0;
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = [&]
	{
		if (++Initializers == 1) Legacy->OnTeardown();
	};
	Legacy->OnInitialize_Implementation();
	UComposableCameraBatch6ReentrantInitNode::GOnInitializeCallback = nullptr;
	TestEqual(TEXT("Legacy mixer stops building after teardown"), Initializers, 1);
	return true;
}
#endif
