// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluationTree.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace ComposableCameraReviewSafetyTests
{
struct FWorldScope
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	FWorldScope()
	{
		GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
		World->InitializeActorsForPlay(FURL());
		World->BeginPlay();
	}
	~FWorldScope()
	{
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	}
};

class FCountingCollector : public FReferenceCollector
{
public:
	TMap<UObject*, int32> Visits;
	UObject* ClearObject = nullptr;
	virtual bool IsIgnoringArchetypeRef() const override { return false; }
	virtual bool IsIgnoringTransient() const override { return false; }
protected:
	virtual void HandleObjectReference(UObject*& Object, const UObject*, const FProperty*) override
	{
		if (Object) ++Visits.FindOrAdd(Object);
		if (Object == ClearObject) Object = nullptr;
	}
};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraDAGReferenceVisitsTest,
	"System.Engine.ComposableCameraSystem.ReviewSafety.DAGReferenceVisits",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FComposableCameraDAGReferenceVisitsTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraReviewSafetyTests;
	FWorldScope Scope;
	auto* Camera = NewObject<UComposableCameraInstance>(Scope.World);
	auto* Target = NewObject<UComposableCameraInstance>(Scope.World);
	auto* Transition = NewObject<UComposableCameraTestTransition>();
	auto* Tree = NewObject<UComposableCameraEvaluationTree>();
	Tree->OnActivateNewCamera(Camera, nullptr);
	Tree->OnActivateNewCamera(Target, Transition);
	auto& Root = Tree->GetRootNode()->AsInner();
	auto Shared = Root.LeftNode;
	for (int32 Index = 0; Index < 10; ++Index)
	{
		auto Parent = MakeShared<FComposableCameraEvaluationTreeNode>();
		FComposableCameraEvaluationTreeInnerNodeWrapper Inner;
		Inner.Transition = Transition;
		Inner.LeftNode = Shared;
		Inner.RightNode = Shared;
		Parent->Wrapper.Set<FComposableCameraEvaluationTreeInnerNodeWrapper>(MoveTemp(Inner));
		Shared = Parent;
	}
	Root.LeftNode = Shared;
	FCountingCollector Collector;
	UComposableCameraEvaluationTree::AddReferencedObjects(Tree, Collector);
	TestEqual(TEXT("Shared camera reference submitted once"), Collector.Visits.FindRef(Camera), 1);
	TestEqual(TEXT("All eleven distinct transition slots submitted"), Collector.Visits.FindRef(Transition), 11);
	TestTrue(TEXT("Unshared target also collected"), Collector.Visits.FindRef(Target) > 0);
	Tree->DestroyAll();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraPodReferenceStorageTest,
	"System.Engine.ComposableCameraSystem.ReviewSafety.PodReferenceStorage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FComposableCameraPodReferenceStorageTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraReviewSafetyTests;
	// A transient reflected type models a legacy POD with an object field without
	// introducing a new raw UObject UPROPERTY into production or UHT fixtures.
	auto* Struct = NewObject<UScriptStruct>();
	auto* Reference = new FObjectProperty(Struct, TEXT("Reference"), RF_Public);
	Reference->PropertyClass = UComposableCameraTypeAsset::StaticClass();
	Struct->AddCppProperty(Reference);
	Struct->Bind();
	Struct->StaticLink(true);
	Struct->StructFlags = static_cast<EStructFlags>(Struct->StructFlags | STRUCT_IsPlainOldData);
	TestFalse(TEXT("POD alone does not permit untracked references"), IsBytewiseSafeStruct(Struct));
	TestTrue(TEXT("Numeric POD remains bytewise"), IsBytewiseSafeStruct(TBaseStructure<FGuid>::Get()));
	FComposableCameraParameterValue NativeUnsafe;
	NativeUnsafe.Set<int32>(EComposableCameraPinType::Int32, 123);
	NativeUnsafe.Set<FComposableCameraPose>(EComposableCameraPinType::Struct, FComposableCameraPose{});
	TestTrue(TEXT("Native generic setter rejects reference-bearing struct bytes"), NativeUnsafe.Data.IsEmpty());
	TestTrue(TEXT("Rejected setter retains exact type identity"), NativeUnsafe.StructType == FComposableCameraPose::StaticStruct());

	// Hand-authored/legacy entries can bypass Set<T>. The raw consumer must also
	// reject an unsafe shape, even when its identity and byte size match exactly.
	FComposableCameraParameterBlock RawParameters;
	FComposableCameraParameterValue RawUnsafe;
	RawUnsafe.PinType = EComposableCameraPinType::Struct;
	RawUnsafe.StructType = Struct;
	RawUnsafe.Data.SetNumZeroed(Struct->GetStructureSize());
	RawParameters.StoreValue(TEXT("RawPayload"), MoveTemp(RawUnsafe));
	TArray<uint8> Destination;
	Destination.Init(0xA5, Struct->GetStructureSize());
	TestEqual(TEXT("Matching unsafe struct cannot be copied as raw bytes"),
		RawParameters.CopyRawTo(TEXT("RawPayload"), Destination.GetData(), Destination.Num(),
			EComposableCameraPinType::Struct, Struct), 0);
	TestTrue(TEXT("Rejected copy preserves destination"),
		!Destination.ContainsByPredicate([](uint8 Byte) { return Byte != 0xA5; }));

	const FGuid ExpectedGuid(1, 2, 3, 4);
	FComposableCameraParameterValue NativeSafe;
	NativeSafe.Set<FGuid>(EComposableCameraPinType::Struct, ExpectedGuid);
	RawParameters.StoreValue(TEXT("Guid"), MoveTemp(NativeSafe));
	FGuid CopiedGuid;
	TestEqual(TEXT("Pure numeric POD still copies"), RawParameters.CopyRawTo(TEXT("Guid"),
		reinterpret_cast<uint8*>(&CopiedGuid), sizeof(CopiedGuid), EComposableCameraPinType::Struct,
		TBaseStructure<FGuid>::Get()), int32(sizeof(CopiedGuid)));
	TestTrue(TEXT("Pure numeric POD retains its value"), CopiedGuid == ExpectedGuid);
	auto* Asset = NewObject<UComposableCameraTypeAsset>();
	FComposableCameraExposedParameter Parameter;
	Parameter.ParameterName = TEXT("Payload");
	Parameter.PinType = EComposableCameraPinType::Struct;
	Parameter.StructType = Struct;
	Asset->ExposedParameters.Add(Parameter);
	auto Block = Asset->BuildRuntimeDataLayout();
	const int32* Offset = Block.ExposedParameterOffsets.Find(TEXT("Payload"));
	UTEST_NOT_NULL("Payload offset exists", Offset);
	UTEST_TRUE("Object-bearing POD uses typed slot", Block.IsStructSlotOffset(*Offset));
	auto* Slot = Block.TryGetStructSlotMutable(*Offset, Struct);
	UTEST_NOT_NULL("Typed slot exists", Slot);
	auto* Value = NewObject<UComposableCameraTypeAsset>();
	Reference->SetObjectPropertyValue(Reference->ContainerPtrToValuePtr<void>(Slot->GetMutableMemory()), Value);
	FCountingCollector Collector;
	Collector.ClearObject = Value;
	Block.AddReferencedObjects(Collector);
	TestTrue(TEXT("Embedded reference submitted"), Collector.Visits.FindRef(Value) > 0);
	TestNull(TEXT("Collector rewrite persists in payload"), Reference->GetObjectPropertyValue(
		Reference->ContainerPtrToValuePtr<void>(Slot->GetMutableMemory())));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraCutsceneOwnershipTest,
	"System.Engine.ComposableCameraSystem.ReviewSafety.CutsceneContextOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FComposableCameraCutsceneOwnershipTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraReviewSafetyTests;
	FWorldScope Scope;
	auto* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
	TGuardValue<TArray<FName>> Names(Settings->ContextNames, { TEXT("Gameplay"), TEXT("Cutscene") });
	auto* PC = Scope.World->SpawnActor<APlayerController>();
	auto* PCM = Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	PC->PlayerCameraManager = PCM;
	ON_SCOPE_EXIT
	{
		if (PC)
		{
			PC->PlayerCameraManager = nullptr;
		}
	};
	PCM->InitializeFor(PC);
	auto* Stack = PCM->GetContextStack();
	UTEST_NOT_NULL("PCM stack exists", Stack);
	auto CreateCutscene = [PCM, Stack]()
	{
		PCM->ActivateNewCamera(AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
			FComposableCameraActivateParams(), FOnCameraFinishConstructed(), TEXT("Cutscene"));
		return Stack->GetDirectorForContext(TEXT("Cutscene"));
	};
	auto* Original = CreateCutscene();
	UTEST_NOT_NULL("Original context created", Original);
	auto* Action = NewObject<UAsyncPlayCutsceneSequence>();
	Action->CachedPCM = PCM;
	Action->CutsceneContextName = TEXT("Cutscene");
	Action->OwnedContextDirector = Original;
	PCM->PopCameraContext(TEXT("Cutscene"));
	auto* Replacement = CreateCutscene();
	UTEST_NOT_NULL("Replacement context created", Replacement);
	UTEST_TRUE("Replacement identity differs", Original != Replacement);
	Action->CleanUp();
	TestTrue(TEXT("Old action preserves replacement"), Stack->GetDirectorForContext(TEXT("Cutscene")) == Replacement);
	Action->OwnedContextDirector = Replacement;
	Action->CleanUp();
	TestNull(TEXT("Owner can clean its own context"), Stack->GetDirectorForContext(TEXT("Cutscene")));
	Action->CleanUp();
	TestEqual(TEXT("Repeated cleanup preserves base"), Stack->GetStackDepth(), 1);
	return true;
}
#endif
