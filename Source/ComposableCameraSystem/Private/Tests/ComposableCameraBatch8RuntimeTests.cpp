// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Camera/CameraActor.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "LevelSequence.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "MovieScene.h"
#include "MovieSceneObjectBindingID.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "Templates/AlignmentTemplates.h"
#include "Tests/ComposableCameraBatch8RuntimeTestObjects.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/Script.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"
#include "UObject/Stack.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphPin.h"
#include "Kismet2/StructureEditorUtils.h"
#include "StructUtils/UserDefinedStruct.h"
#endif

namespace ComposableCameraBatch8RuntimeTestsPrivate
{
	struct FBatch8WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch8WorldScope(const TArray<FName>& ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("Cutscene")) })
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = ContextNames;

			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();

			PC = World->SpawnActor<APlayerController>();
			PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
			if (PC && PCM)
			{
				PC->PlayerCameraManager = PCM;
				PCM->InitializeFor(PC);
			}
		}

		virtual ~FBatch8WorldScope() override
		{
			if (PC)
			{
				PC->PlayerCameraManager = nullptr;
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			Settings->ContextNames = OriginalContextNames;
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(World);
			Collector.AddReferencedObject(PC);
			Collector.AddReferencedObject(PCM);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FBatch8WorldScope");
		}
	};

	static ALevelSequenceActor* FindSpawnedSequenceActor(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		for (TActorIterator<ALevelSequenceActor> It(World); It; ++It)
		{
			if (ALevelSequenceActor* SeqActor = *It)
			{
				return SeqActor;
			}
		}
		return nullptr;
	}

	static ULevelSequence* CreateShortCutsceneSequence(
		UWorld* World,
		ACameraActor* CutsceneCam,
		const TCHAR* Name,
		int32 FrameCount = 10)
	{
		ULevelSequence* Sequence = NewObject<ULevelSequence>(GetTransientPackage(), Name);
		Sequence->Initialize();
		UMovieScene* Scene = Sequence->GetMovieScene();
		if (Scene)
		{
			Scene->SetDisplayRate(FFrameRate(30, 1));
			Scene->SetTickResolutionDirectly(FFrameRate(30, 1));
			Scene->SetPlaybackRange(0, FrameCount);

			if (CutsceneCam)
			{
				const FGuid CutsceneCamGuid = Scene->AddPossessable(TEXT("CutsceneCam"), ACameraActor::StaticClass());
				Sequence->BindPossessableObject(CutsceneCamGuid, *CutsceneCam, World);

				if (UMovieSceneCameraCutTrack* CutTrack =
					Cast<UMovieSceneCameraCutTrack>(Scene->AddCameraCutTrack(UMovieSceneCameraCutTrack::StaticClass())))
				{
					if (UMovieSceneCameraCutSection* CutSection =
						CutTrack->AddNewCameraCut(UE::MovieScene::FRelativeObjectBindingID(CutsceneCamGuid), FFrameNumber(0)))
					{
						CutSection->SetRange(TRange<FFrameNumber>(0, FrameCount));
					}
				}
			}
		}
		return Sequence;
	}

	static void AppendBytes(TArray<uint8>& Buffer, const void* Src, int32 NumBytes)
	{
		const int32 StartIdx = Buffer.AddUninitialized(NumBytes);
		FMemory::Memcpy(Buffer.GetData() + StartIdx, Src, NumBytes);
	}

	template<typename T>
	static void AppendValue(TArray<uint8>& Buffer, const T& Value)
	{
		AppendBytes(Buffer, &Value, static_cast<int32>(sizeof(T)));
	}

	static void AppendNameConst(TArray<uint8>& Buffer, FName Name)
	{
		Buffer.Add(static_cast<uint8>(EX_NameConst));
		const FScriptName ScriptName = NameToScriptName(Name);
		AppendValue(Buffer, ScriptName);
	}

#if WITH_EDITOR
	static UUserDefinedStruct* CreateTransientPodUDS(const TCHAR* BaseName)
	{
		const FName UniqueName = MakeUniqueObjectName(GetTransientPackage(), UUserDefinedStruct::StaticClass(), FName(BaseName));
		UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
			GetTransientPackage(), UniqueName, RF_Transient);
		if (Struct)
		{
			const FEdGraphPinType FloatPinType(
				FName(TEXT("real")),
				FName(TEXT("float")),
				nullptr,
				EPinContainerType::None,
				false,
				FEdGraphTerminalType());
			FStructureEditorUtils::AddVariable(Struct, FloatPinType);
		}
		return Struct;
	}

	static UUserDefinedStruct* CreateTransientOuterUDS(const TCHAR* BaseName, UScriptStruct* InnerStruct)
	{
		const FName UniqueName = MakeUniqueObjectName(GetTransientPackage(), UUserDefinedStruct::StaticClass(), FName(BaseName));
		UUserDefinedStruct* Struct = FStructureEditorUtils::CreateUserDefinedStruct(
			GetTransientPackage(), UniqueName, RF_Transient);
		if (Struct && InnerStruct)
		{
			const FEdGraphPinType StructPinType(
				FName(TEXT("struct")),
				NAME_None,
				InnerStruct,
				EPinContainerType::None,
				false,
				FEdGraphTerminalType());
			FStructureEditorUtils::AddVariable(Struct, StructPinType);
		}
		return Struct;
	}
#endif
}

// ============================================================================
// 1. [P1] DoesStructReferenceStruct & LevelSequenceComponent::HandleUserDefinedStructPreChange
//    match UDSS_Duplicate shadow structs via UUserDefinedStruct::PrimaryStruct.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8PrimaryStructMatchingTest,
	"ComposableCameraSystem.Batch8.Runtime.PrimaryStructMatchingInPreChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8PrimaryStructMatchingTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

#if WITH_EDITOR
	TStrongObjectPtr<UUserDefinedStruct> TargetUDS(CreateTransientPodUDS(TEXT("S_Batch8TargetUDS")));
	TStrongObjectPtr<UUserDefinedStruct> DuplicateShadow(CreateTransientPodUDS(TEXT("S_Batch8ShadowUDS")));
	TStrongObjectPtr<UUserDefinedStruct> UnrelatedUDS(CreateTransientPodUDS(TEXT("S_Batch8UnrelatedUDS")));
	UTEST_TRUE("All transient UDS fixtures created",
		TargetUDS.IsValid() && DuplicateShadow.IsValid() && UnrelatedUDS.IsValid());

	// Simulate FStructUtilsEditorModule::PreChange swapping live references to a UDSS_Duplicate shadow.
	DuplicateShadow->Status = UDSS_Duplicate;
	DuplicateShadow->PrimaryStruct = TargetUDS.Get();

	{
		TSet<const UScriptStruct*> Visited;
		UTEST_TRUE("DoesStructReferenceStruct matches DuplicateShadow -> TargetUDS via PrimaryStruct",
			FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(DuplicateShadow.Get(), TargetUDS.Get(), Visited));
	}
	{
		TSet<const UScriptStruct*> Visited;
		UTEST_TRUE("DoesStructReferenceStruct matches TargetUDS -> DuplicateShadow symmetrically",
			FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(TargetUDS.Get(), DuplicateShadow.Get(), Visited));
	}
	{
		TSet<const UScriptStruct*> Visited;
		UTEST_FALSE("DoesStructReferenceStruct does NOT match DuplicateShadow -> UnrelatedUDS",
			FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(DuplicateShadow.Get(), UnrelatedUDS.Get(), Visited));
	}

	// Verify DataBlock slot detection & reset recognize the UDSS_Duplicate shadow when PreChange receives TargetUDS.
	FComposableCameraRuntimeDataBlock DataBlock;
	const int32 ShadowSlotOffset = DataBlock.RegisterStructSlot(DuplicateShadow.Get());
	DataBlock.SlotShapes.Add(ShadowSlotOffset, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Struct, 0, DuplicateShadow.Get() });

	UTEST_TRUE("DataBlock::DoesReferenceStruct(TargetUDS) detects DuplicateShadow slot",
		DataBlock.DoesReferenceStruct(TargetUDS.Get()));
	UTEST_FALSE("DataBlock::DoesReferenceStruct(UnrelatedUDS) returns false",
		DataBlock.DoesReferenceStruct(UnrelatedUDS.Get()));
	UTEST_TRUE("DataBlock::ResetStructSlotsForStructChange(TargetUDS) resets DuplicateShadow slot",
		DataBlock.ResetStructSlotsForStructChange(TargetUDS.Get()));
	UTEST_FALSE("DuplicateShadow FInstancedStruct slot was reset",
		DataBlock.StructSlots[DataBlock.GetStructSlotIndex(ShadowSlotOffset)].IsValid());

	// Verify UComposableCameraLevelSequenceComponent::HandleUserDefinedStructPreChange scrubs
	// reflected transient FInstancedPropertyBag and FComposableCameraParameterBlock snapshots holding DuplicateShadow.
	FBatch8WorldScope Scope;
	UTEST_NOT_NULL("World created", Scope.World.Get());

	AComposableCameraLevelSequenceActor* LSActor = Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	UTEST_NOT_NULL("LSActor spawned", LSActor);
	UComposableCameraLevelSequenceComponent* LSComp =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LSComp exists", LSComp);

	FStructProperty* LastVarsProp = FindFProperty<FStructProperty>(
		UComposableCameraLevelSequenceComponent::StaticClass(), TEXT("LastAppliedInstanceVariables"));
	FStructProperty* ReusableBlockProp = FindFProperty<FStructProperty>(
		UComposableCameraLevelSequenceComponent::StaticClass(), TEXT("ReusableEvaluationBlock"));
	UTEST_TRUE("Reflected snapshot properties exist on LSComp", LastVarsProp != nullptr && ReusableBlockProp != nullptr);

	FInstancedPropertyBag* LastVarsBag = LastVarsProp->ContainerPtrToValuePtr<FInstancedPropertyBag>(LSComp);
	FComposableCameraParameterBlock* ReusableBlock =
		ReusableBlockProp->ContainerPtrToValuePtr<FComposableCameraParameterBlock>(LSComp);
	UTEST_TRUE("Snapshot pointers valid", LastVarsBag != nullptr && ReusableBlock != nullptr);

	LastVarsBag->AddProperty(TEXT("ShadowBagProp"), EPropertyBagPropertyType::Struct, DuplicateShadow.Get());
	FInstancedStruct ShadowParamInstance;
	ShadowParamInstance.InitializeAs(DuplicateShadow.Get());
	ReusableBlock->SetStruct(TEXT("ShadowParam"), DuplicateShadow.Get(), ShadowParamInstance.GetMemory());

	UTEST_TRUE("LastAppliedInstanceVariables populated with DuplicateShadow", LastVarsBag->IsValid());
	UTEST_TRUE("ReusableEvaluationBlock populated with DuplicateShadow", ReusableBlock->HasValue(TEXT("ShadowParam")));

	// Unrelated struct PreChange must NOT scrub the snapshots.
	LSComp->HandleUserDefinedStructPreChange(UnrelatedUDS.Get());
	UTEST_TRUE("Unrelated PreChange preserves LastAppliedInstanceVariables", LastVarsBag->IsValid());
	UTEST_TRUE("Unrelated PreChange preserves ReusableEvaluationBlock", ReusableBlock->HasValue(TEXT("ShadowParam")));

	// TargetUDS PreChange MUST recognize DuplicateShadow via PrimaryStruct and scrub both snapshots.
	LSComp->HandleUserDefinedStructPreChange(TargetUDS.Get());
	UTEST_FALSE("TargetUDS PreChange scrubbed LastAppliedInstanceVariables holding DuplicateShadow", LastVarsBag->IsValid());
	UTEST_FALSE("TargetUDS PreChange scrubbed ReusableEvaluationBlock holding DuplicateShadow",
		ReusableBlock->HasValue(TEXT("ShadowParam")));
#endif

	return true;
}

// ============================================================================
// 2. [P1] Nested UDS PostChange waits until ALL pending UDS edits complete
//    before re-instantiating CompiledLayout.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8NestedUDSPostChangeTest,
	"ComposableCameraSystem.Batch8.Runtime.NestedUDSPostChangeWaitsForAllPendingStructs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8NestedUDSPostChangeTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

#if WITH_EDITOR
	FBatch8WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	TStrongObjectPtr<UUserDefinedStruct> InnerUDS(CreateTransientPodUDS(TEXT("S_Batch8NestedInner")));
	TStrongObjectPtr<UUserDefinedStruct> OuterUDS(CreateTransientOuterUDS(TEXT("S_Batch8NestedOuter"), InnerUDS.Get()));
	UTEST_TRUE("InnerUDS and OuterUDS created", InnerUDS.IsValid() && OuterUDS.IsValid());

	{
		TSet<const UScriptStruct*> Visited;
		UTEST_TRUE("OuterUDS references InnerUDS",
			FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(OuterUDS.Get(), InnerUDS.Get(), Visited));
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch8NestedUDS")));
	UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovNode->FieldOfView = 75.f;
	TypeAsset->NodeTemplates = { FovNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	{
		FComposableCameraInternalVariable OuterVar;
		OuterVar.VariableGuid = FGuid::NewGuid();
		OuterVar.VariableName = TEXT("NestedConfig");
		OuterVar.VariableType = EComposableCameraPinType::Struct;
		OuterVar.StructType = OuterUDS.Get();
		TypeAsset->InternalVariables.Add(OuterVar);
	}
	TypeAsset->Build(false);

	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();
	Eval.BindContext(Scope.PCM, CamInst.Get());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});
	UTEST_TRUE("CompiledLayout valid initially", Eval.CompiledLayout.IsValid());
	UTEST_TRUE("PendingStructChanges empty initially", Eval.PendingStructChanges.IsEmpty());

	// Nested compile sequence: PreChange(InnerUDS) -> PreChange(OuterUDS) -> PostChange(InnerUDS) -> PostChange(OuterUDS).
	UTEST_TRUE("PreChange(InnerUDS) affected evaluator", Eval.HandleUserDefinedStructPreChange(InnerUDS.Get()));
	UTEST_FALSE("CompiledLayout cleared after PreChange(InnerUDS)", Eval.CompiledLayout.IsValid());
	UTEST_EQUAL("PendingStructChanges tracks InnerUDS (count == 1)", Eval.PendingStructChanges.Num(), 1);

	UTEST_TRUE("PreChange(OuterUDS) affected evaluator", Eval.HandleUserDefinedStructPreChange(OuterUDS.Get()));
	UTEST_FALSE("CompiledLayout still null after PreChange(OuterUDS)", Eval.CompiledLayout.IsValid());
	UTEST_EQUAL("PendingStructChanges tracks both InnerUDS and OuterUDS (count == 2)", Eval.PendingStructChanges.Num(), 2);

	// First PostChange (InnerUDS) MUST NOT recompile prematurely while OuterUDS is still pending!
	Eval.HandleUserDefinedStructPostChange(InnerUDS.Get());
	UTEST_FALSE("CompiledLayout MUST remain null after PostChange(InnerUDS) while OuterUDS is pending",
		Eval.CompiledLayout.IsValid());
	UTEST_EQUAL("PendingStructChanges still holds OuterUDS (count == 1)", Eval.PendingStructChanges.Num(), 1);
	UTEST_TRUE("bNeedsCompiledLayoutRefreshAfterStructChange remains true while OuterUDS pending",
		Eval.bNeedsCompiledLayoutRefreshAfterStructChange);

	// Second PostChange (OuterUDS) clears the last pending struct and restores CompiledLayout.
	Eval.HandleUserDefinedStructPostChange(OuterUDS.Get());
	UTEST_TRUE("CompiledLayout restored after PostChange(OuterUDS)", Eval.CompiledLayout.IsValid());
	UTEST_TRUE("PendingStructChanges empty after final PostChange", Eval.PendingStructChanges.IsEmpty());
	UTEST_FALSE("bPendingWildcardStructRefresh is false", Eval.bPendingWildcardStructRefresh);
	UTEST_FALSE("bNeedsCompiledLayoutRefreshAfterStructChange cleared", Eval.bNeedsCompiledLayoutRefreshAfterStructChange);

	// Wildcard PreChange(nullptr) must wait for PostChange(nullptr), not a specific struct PostChange.
	UTEST_TRUE("Wildcard PreChange(nullptr) affected evaluator", Eval.HandleUserDefinedStructPreChange(nullptr));
	UTEST_FALSE("CompiledLayout cleared on wildcard PreChange", Eval.CompiledLayout.IsValid());
	UTEST_TRUE("bPendingWildcardStructRefresh set", Eval.bPendingWildcardStructRefresh);

	Eval.HandleUserDefinedStructPostChange(InnerUDS.Get());
	UTEST_FALSE("CompiledLayout still null after specific PostChange while wildcard is pending", Eval.CompiledLayout.IsValid());

	Eval.HandleUserDefinedStructPostChange(nullptr);
	UTEST_TRUE("CompiledLayout restored after wildcard PostChange(nullptr)", Eval.CompiledLayout.IsValid());
	UTEST_FALSE("bPendingWildcardStructRefresh cleared", Eval.bPendingWildcardStructRefresh);
#endif

	return true;
}

// ============================================================================
// 3. [P1] HandleUserDefinedStructPostChange preserves active ReactivateCamera
//    one-shot modifiers AND PIE LiveEditOverrideOffsets on native evaluators.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8UDSPostChangePreservesOverridesTest,
	"ComposableCameraSystem.Batch8.Runtime.UDSPostChangePreservesReactivateModifiersAndLiveEditOverrides",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8UDSPostChangePreservesOverridesTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

#if WITH_EDITOR
	FBatch8WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	TStrongObjectPtr<UUserDefinedStruct> ConfigUDS(CreateTransientPodUDS(TEXT("S_Batch8PreserveUDS")));
	UTEST_NOT_NULL("ConfigUDS created", ConfigUDS.Get());

	// TypeAsset with two native evaluators (FOV + CameraOffset) and a UDS internal variable.
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch8PreserveOverrides")));
	UComposableCameraFieldOfViewNode* FovTemplate = NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get());
	FovTemplate->FieldOfView = 90.f;
	UComposableCameraCameraOffsetNode* OffsetTemplate = NewObject<UComposableCameraCameraOffsetNode>(TypeAsset.Get());
	OffsetTemplate->CameraOffset = FVector(10.0, 0.0, 0.0);

	TypeAsset->NodeTemplates = { FovTemplate, OffsetTemplate };
	TypeAsset->NodePinOverrides.SetNum(2);
	TypeAsset->ExecutionOrder = { 0, 1 };
	TypeAsset->FullExecChain = {
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 },
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 1 }
	};
	{
		FComposableCameraInternalVariable UdsVar;
		UdsVar.VariableGuid = FGuid::NewGuid();
		UdsVar.VariableName = TEXT("ConfigStruct");
		UdsVar.VariableType = EComposableCameraPinType::Struct;
		UdsVar.StructType = ConfigUDS.Get();
		TypeAsset->InternalVariables.Add(UdsVar);
	}
	TypeAsset->Build(false);

	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();
	Eval.BindContext(Scope.PCM, CamInst.Get());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});
	UTEST_TRUE("Node 0 uses native evaluator (no mutable UObject)", Eval.GetMutableCameraNodeUObject(0) == nullptr);
	UTEST_TRUE("Node 1 uses native evaluator (no mutable UObject)", Eval.GetMutableCameraNodeUObject(1) == nullptr);
	UTEST_TRUE("OwnedRuntimeDataBlock valid", Eval.OwnedRuntimeDataBlock.IsValid());

	// 1. Apply a ReactivateCamera one-shot modifier overriding Node 0 FieldOfView = 62.f.
	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ReactivateCamera;

	UComposableCameraModifierBase* ModEntryObj = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
	UComposableCameraFieldOfViewNode* ModFovTemplate = NewObject<UComposableCameraFieldOfViewNode>(ModEntryObj);
	ModFovTemplate->FieldOfView = 62.f;
	ModEntryObj->NodeClass = UComposableCameraFieldOfViewNode::StaticClass();
	ModEntryObj->NodeTemplate = ModFovTemplate;
	ModEntryObj->OverrideProperties = { GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView) };
	ModAsset->Modifiers.Add(ModEntryObj);

	ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
	ComposableCameraModifier::FModifierEntry Entry;
	Entry.Modifier = ModEntryObj;
	Entry.Asset = ModAsset.Get();
	Entry.RegistrationOrder = 1;
	EffectiveMods.FindOrAdd(UComposableCameraFieldOfViewNode::StaticClass()).Add(
		GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView), Entry);

	Eval.ApplyEffectiveModifiers(EffectiveMods);

	// 2. Apply a PIE LiveEdit override on Node 1 CameraOffset = (111, 222, 333).
	TStrongObjectPtr<UComposableCameraCameraOffsetNode> LiveOffsetValues(
		NewObject<UComposableCameraCameraOffsetNode>(GetTransientPackage()));
	const FVector ExpectedLiveOffset(111.0, 222.0, 333.0);
	LiveOffsetValues->CameraOffset = ExpectedLiveOffset;
	FProperty* OffsetProp = FindFProperty<FProperty>(
		UComposableCameraCameraOffsetNode::StaticClass(),
		GET_MEMBER_NAME_CHECKED(UComposableCameraCameraOffsetNode, CameraOffset));
	UTEST_NOT_NULL("CameraOffset property found", OffsetProp);
	UTEST_TRUE("SetNodeLiveEditProperty succeeded on native Node 1",
		Eval.SetNodeLiveEditProperty(1, OffsetProp, LiveOffsetValues.Get()));

	const FComposableCameraPinKey ModFovKey{ 0, GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView) };
	const FComposableCameraPinKey LiveOffsetKey{ 1, GET_MEMBER_NAME_CHECKED(UComposableCameraCameraOffsetNode, CameraOffset) };

	UTEST_TRUE("ModifierOverrideOffsets contains FOV before UDS edit",
		Eval.OwnedRuntimeDataBlock->ModifierOverrideOffsets.Contains(ModFovKey));
	UTEST_TRUE("LiveEditOverrideOffsets contains CameraOffset before UDS edit",
		Eval.OwnedRuntimeDataBlock->LiveEditOverrideOffsets.Contains(LiveOffsetKey));

	// Trigger UDS layout invalidation + PreChange + PostChange.
	TypeAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	UTEST_TRUE("PreChange(ConfigUDS) returned true", Eval.HandleUserDefinedStructPreChange(ConfigUDS.Get()));
	UTEST_FALSE("CompiledLayout null during UDS edit", Eval.CompiledLayout.IsValid());

	Eval.HandleUserDefinedStructPostChange(ConfigUDS.Get());
	UTEST_TRUE("CompiledLayout restored after PostChange", Eval.CompiledLayout.IsValid());

	// Both the ReactivateCamera modifier override AND PIE LiveEdit override must be preserved in OwnedRuntimeDataBlock!
	const int32* PostModOff = Eval.OwnedRuntimeDataBlock->ModifierOverrideOffsets.Find(ModFovKey);
	const int32* PostLiveOff = Eval.OwnedRuntimeDataBlock->LiveEditOverrideOffsets.Find(LiveOffsetKey);
	UTEST_NOT_NULL("ReactivateCamera ModifierOverrideOffsets preserved after UDS PostChange", PostModOff);
	UTEST_NOT_NULL("PIE LiveEditOverrideOffsets preserved after UDS PostChange", PostLiveOff);

	if (PostModOff)
	{
		const float ReadFov = Eval.OwnedRuntimeDataBlock->ReadValue<float>(*PostModOff);
		UTEST_TRUE("Replayed ReactivateCamera modifier FOV == 62.f", FMath::IsNearlyEqual(ReadFov, 62.f, 1e-3f));
	}
	if (PostLiveOff)
	{
		const FVector ReadOffset = Eval.OwnedRuntimeDataBlock->ReadValue<FVector>(*PostLiveOff);
		UTEST_TRUE("Replayed PIE LiveEdit CameraOffset == (111, 222, 333)", ReadOffset.Equals(ExpectedLiveOffset, 1e-2));
	}

	// Verify live TickEvaluator observes BOTH preserved overrides via bound pins.
	Eval.ForcePoses(FTransform::Identity);
	Eval.InvalidateTickCache();
	const FComposableCameraPose PostPose = Eval.TickEvaluator(0.016f);
	UTEST_TRUE("Post-UDS TickEvaluator applies ReactivateCamera FOV == 62.f",
		FMath::IsNearlyEqual(PostPose.FieldOfView, 62.f, 1e-2f));
	UTEST_TRUE("Post-UDS TickEvaluator applies PIE LiveEdit CameraOffset",
		PostPose.Position.Equals(ExpectedLiveOffset, 1e-1));
#endif

	return true;
}

// ============================================================================
// 4. [P1] UAsyncPlayCutsceneSequence::Activate forces EffectiveSettings.bAutoPlay = false
//    so BeginPlay never triggers synchronous Play() before delegate binding and bIsActive = true.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8AsyncCutsceneDisablesAutoPlayTest,
	"ComposableCameraSystem.Batch8.Runtime.AsyncPlayCutsceneSequenceDisablesAutoPlay",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8AsyncCutsceneDisablesAutoPlayTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

	FBatch8WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());
	const UComposableCameraContextStack* Stack = Scope.PCM->GetContextStack();
	UTEST_NOT_NULL("ContextStack exists", Stack);

	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams(),
		FOnCameraFinishConstructed(),
		TEXT("Gameplay"));
	UTEST_EQUAL("Base context depth is 1", Stack->GetStackDepth(), 1);

	ACameraActor* CutsceneCam = Scope.World->SpawnActor<ACameraActor>();
	UTEST_NOT_NULL("CutsceneCam spawned", CutsceneCam);

	TStrongObjectPtr<ULevelSequence> Seq(CreateShortCutsceneSequence(Scope.World, CutsceneCam, TEXT("LS_Batch8AutoPlay"), 10));
	FMovieSceneSequencePlaybackSettings Settings;
	Settings.bAutoPlay = true;
	Settings.bPauseAtEnd = false;

	TStrongObjectPtr<UAsyncPlayCutsceneSequence> Action(UAsyncPlayCutsceneSequence::Create(
		Scope.World, Seq.Get(), TEXT("Cutscene"), nullptr, Settings));
	UTEST_NOT_NULL("Action created", Action.Get());

	TStrongObjectPtr<UComposableCameraBatch8CutsceneEventCounter> Counter(
		NewObject<UComposableCameraBatch8CutsceneEventCounter>(GetTransientPackage()));
	Action->OnFinished.AddDynamic(Counter.Get(), &UComposableCameraBatch8CutsceneEventCounter::HandleFinished);
	Action->OnCancelled.AddDynamic(Counter.Get(), &UComposableCameraBatch8CutsceneEventCounter::HandleCancelled);

	Action->Activate();

	ALevelSequenceActor* SeqActor = FindSpawnedSequenceActor(Scope.World);
	UTEST_NOT_NULL("Spawned LevelSequenceActor found", SeqActor);
	UTEST_FALSE("EffectiveSettings.bAutoPlay forced to false on spawned LevelSequenceActor",
		SeqActor->PlaybackSettings.bAutoPlay);

	ULevelSequencePlayer* Player = SeqActor->GetSequencePlayer();
	UTEST_NOT_NULL("SequencePlayer exists", Player);
	UTEST_TRUE("SequencePlayer is playing after Activate()", Player->IsPlaying());
	UTEST_EQUAL("Cutscene context active (depth == 2)", Stack->GetStackDepth(), 2);
	UTEST_EQUAL("Neither OnFinished nor OnCancelled fired prematurely during Activate()",
		Counter->FinishedCount + Counter->CancelledCount, 0);

	// Advance to natural completion and verify delegates were bound cleanly and context pops.
	for (int32 Step = 0; Step < 8 && Counter->FinishedCount == 0 && Counter->CancelledCount == 0; ++Step)
	{
		Player->Update(0.25f);
	}

	UTEST_EQUAL("OnFinished fired exactly once", Counter->FinishedCount, 1);
	UTEST_EQUAL("OnCancelled remained 0", Counter->CancelledCount, 0);
	UTEST_EQUAL("Context stack popped cleanly back to depth 1", Stack->GetStackDepth(), 1);

	return true;
}

// ============================================================================
// 5. [P0] FindInputPinForModifierProperty & TryCopyUnderlyingInputPinToProperty
//    reject mismatched pin/property types without heap buffer overflow or type confusion.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8ModifierPinTypeMismatchTest,
	"ComposableCameraSystem.Batch8.Runtime.ModifierPinTypeMismatchPreventedInFindAndCopy",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8ModifierPinTypeMismatchTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UComposableCameraBatch8MismatchedPinNode> Node(
		NewObject<UComposableCameraBatch8MismatchedPinNode>(GetTransientPackage()));
	UTEST_NOT_NULL("MismatchedPinNode created", Node.Get());

	UClass* NodeClass = UComposableCameraBatch8MismatchedPinNode::StaticClass();
	const FProperty* TinyFlagProp = FindFProperty<FProperty>(
		NodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, TinyFlag));
	const FProperty* ScalarValProp = FindFProperty<FProperty>(
		NodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, ScalarVal));
	const FProperty* TransformValProp = FindFProperty<FProperty>(
		NodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, TransformVal));
	const FProperty* NotAnObjectProp = FindFProperty<FProperty>(
		NodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch8MismatchedPinNode, NotAnObject));
	UTEST_TRUE("All test properties found",
		TinyFlagProp && ScalarValProp && TransformValProp && NotAnObjectProp);

	// Populate a DataBlock with non-trivial values for every mismatched declared pin.
	FComposableCameraRuntimeDataBlock DataBlock;
	const int32 TransformSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.DefaultValueOffsets,
		FComposableCameraPinKey{ 0, TinyFlagProp->GetFName() },
		EComposableCameraPinType::Transform,
		nullptr);
	const int32 VectorSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.DefaultValueOffsets,
		FComposableCameraPinKey{ 0, ScalarValProp->GetFName() },
		EComposableCameraPinType::Vector3D,
		nullptr);
	const int32 FloatSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.DefaultValueOffsets,
		FComposableCameraPinKey{ 0, TransformValProp->GetFName() },
		EComposableCameraPinType::Float,
		nullptr);
	const int32 ActorSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.DefaultValueOffsets,
		FComposableCameraPinKey{ 0, NotAnObjectProp->GetFName() },
		EComposableCameraPinType::Actor,
		nullptr);

	DataBlock.WriteValue<FTransform>(TransformSlotOff,
		FTransform(FRotator(15.0, 25.0, 35.0), FVector(100.0, 200.0, 300.0), FVector(2.0, 3.0, 4.0)));
	DataBlock.WriteValue<FVector>(VectorSlotOff, FVector(11.0, 22.0, 33.0));
	DataBlock.WriteValue<float>(FloatSlotOff, 42.f);
	DataBlock.WriteValue<AActor*>(ActorSlotOff, nullptr);

	Node->BindContextForModifierScratch(nullptr, nullptr, nullptr, &DataBlock, 0);
	ON_SCOPE_EXIT
	{
		if (Node.IsValid())
		{
			Node->ClearContextForModifierScratch();
		}
	};

	// 1. FindInputPinForModifierProperty must reject all four mismatched declarations.
	FComposableCameraNodePinDeclaration FoundPin;
	UTEST_FALSE("FindInputPinForModifierProperty rejects Transform pin for bool TinyFlag",
		Node->FindInputPinForModifierProperty(TinyFlagProp, FoundPin));
	UTEST_FALSE("FindInputPinForModifierProperty rejects Vector3D pin for float ScalarVal",
		Node->FindInputPinForModifierProperty(ScalarValProp, FoundPin));
	UTEST_FALSE("FindInputPinForModifierProperty rejects Float pin for FTransform TransformVal",
		Node->FindInputPinForModifierProperty(TransformValProp, FoundPin));
	UTEST_FALSE("FindInputPinForModifierProperty rejects Actor pin for float NotAnObject",
		Node->FindInputPinForModifierProperty(NotAnObjectProp, FoundPin));

	// 2. Direct TryCopyUnderlyingInputPinToProperty calls with mismatched declarations must refuse cleanly
	//    without writing or overflowing into adjacent canary memory.
	{
		FComposableCameraNodePinDeclaration BadTransformPin;
		BadTransformPin.PinName = TinyFlagProp->GetFName();
		BadTransformPin.Direction = EComposableCameraPinDirection::Input;
		BadTransformPin.PinType = EComposableCameraPinType::Transform;
		UTEST_FALSE("TryCopyUnderlyingInputPinToProperty refuses Transform -> bool",
			Node->TryCopyUnderlyingInputPinToProperty(BadTransformPin, TinyFlagProp, Node.Get()));
		UTEST_FALSE("TinyFlag untouched", Node->TinyFlag);
		UTEST_EQUAL("CanaryAfterFlag untouched (no buffer overflow)", Node->CanaryAfterFlag, 0xDEADBEEFu);
	}
	{
		FComposableCameraNodePinDeclaration BadVectorPin;
		BadVectorPin.PinName = ScalarValProp->GetFName();
		BadVectorPin.Direction = EComposableCameraPinDirection::Input;
		BadVectorPin.PinType = EComposableCameraPinType::Vector3D;
		UTEST_FALSE("TryCopyUnderlyingInputPinToProperty refuses Vector3D -> float",
			Node->TryCopyUnderlyingInputPinToProperty(BadVectorPin, ScalarValProp, Node.Get()));
		UTEST_TRUE("ScalarVal untouched", FMath::IsNearlyEqual(Node->ScalarVal, 3.5f, 1e-4f));
		UTEST_EQUAL("CanaryAfterScalar untouched (no buffer overflow)", Node->CanaryAfterScalar, 0xCAFEBABEu);
	}
	{
		FComposableCameraNodePinDeclaration BadFloatPin;
		BadFloatPin.PinName = TransformValProp->GetFName();
		BadFloatPin.Direction = EComposableCameraPinDirection::Input;
		BadFloatPin.PinType = EComposableCameraPinType::Float;
		UTEST_FALSE("TryCopyUnderlyingInputPinToProperty refuses Float -> FTransform",
			Node->TryCopyUnderlyingInputPinToProperty(BadFloatPin, TransformValProp, Node.Get()));
		UTEST_TRUE("TransformVal untouched", Node->TransformVal.Equals(FTransform::Identity));
		UTEST_EQUAL("CanaryAfterTransform untouched", Node->CanaryAfterTransform, 0x12345678u);
	}
	{
		FComposableCameraNodePinDeclaration BadActorPin;
		BadActorPin.PinName = NotAnObjectProp->GetFName();
		BadActorPin.Direction = EComposableCameraPinDirection::Input;
		BadActorPin.PinType = EComposableCameraPinType::Actor;
		UTEST_FALSE("TryCopyUnderlyingInputPinToProperty refuses Actor -> float",
			Node->TryCopyUnderlyingInputPinToProperty(BadActorPin, NotAnObjectProp, Node.Get()));
		UTEST_TRUE("NotAnObject untouched", FMath::IsNearlyEqual(Node->NotAnObject, 1.25f, 1e-4f));
	}

	// 3. Cross-class Destination check (!Property->IsInContainer(Destination->GetClass())).
	{
		TStrongObjectPtr<UComposableCameraFieldOfViewNode> UnrelatedNode(
			NewObject<UComposableCameraFieldOfViewNode>(GetTransientPackage()));
		FComposableCameraNodePinDeclaration FloatPin;
		FloatPin.PinName = TransformValProp->GetFName();
		FloatPin.Direction = EComposableCameraPinDirection::Input;
		FloatPin.PinType = EComposableCameraPinType::Float;
		UTEST_FALSE("TryCopyUnderlyingInputPinToProperty rejects property not belonging to Destination class",
			Node->TryCopyUnderlyingInputPinToProperty(FloatPin, ScalarValProp, UnrelatedNode.Get()));
	}

	return true;
}

// ============================================================================
// 6. [P0] Enum CustomThunks (execSetOutputPinValueEnum & execSetInternalVariableEnum)
//    handle literal Kismet bytecode (EX_ByteConst / EX_IntConst / EX_True / etc.)
//    without null-pointer dereference crash and write exact enum values.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8EnumCustomThunkLiteralBytecodeTest,
	"ComposableCameraSystem.Batch8.Runtime.EnumCustomThunkHandlesLiteralBytecodeWithoutCrash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8EnumCustomThunkLiteralBytecodeTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

	TStrongObjectPtr<UComposableCameraBatch8MismatchedPinNode> Node(
		NewObject<UComposableCameraBatch8MismatchedPinNode>(GetTransientPackage()));
	UTEST_NOT_NULL("Node created", Node.Get());

	UFunction* SetOutPinFunc = UComposableCameraCameraNodeBase::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraCameraNodeBase, SetOutputPinValueEnum));
	UFunction* SetIntVarFunc = UComposableCameraCameraNodeBase::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraCameraNodeBase, SetInternalVariableEnum));
	UTEST_TRUE("Enum setter UFunctions found", SetOutPinFunc != nullptr && SetIntVarFunc != nullptr);

#if WITH_METADATA
	UTEST_EQUAL("SetOutputPinValueEnum has AutoCreateRefTerm=Value",
		SetOutPinFunc->GetMetaData(TEXT("AutoCreateRefTerm")), FString(TEXT("Value")));
	UTEST_EQUAL("SetInternalVariableEnum has AutoCreateRefTerm=Value",
		SetIntVarFunc->GetMetaData(TEXT("AutoCreateRefTerm")), FString(TEXT("Value")));
#endif

	const FName OutPinName(TEXT("EnumOut"));
	const FName VarName(TEXT("EnumVar"));

	FComposableCameraRuntimeDataBlock DataBlock;
	const int32 OutSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.OutputPinOffsets, FComposableCameraPinKey{ 0, OutPinName }, EComposableCameraPinType::Enum, nullptr);
	DataBlock.WriteValue<int64>(OutSlotOff, 0);

	// Allocate an internal variable slot in DataBlock for EnumVar.
	const int32 VarSlotOff = Align(DataBlock.Storage.Num(), static_cast<int32>(alignof(int64)));
	DataBlock.Storage.SetNumZeroed(VarSlotOff + static_cast<int32>(sizeof(int64)));
	DataBlock.TotalSize = DataBlock.Storage.Num();
	DataBlock.SlotShapes.Add(VarSlotOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Enum, static_cast<int32>(sizeof(int64)), nullptr });
	DataBlock.InternalVariableOffsets.Add(VarName, VarSlotOff);
	DataBlock.WriteValue<int64>(VarSlotOff, 0);

	Node->BindContextForModifierScratch(nullptr, nullptr, nullptr, &DataBlock, 0);
	ON_SCOPE_EXIT
	{
		if (Node.IsValid())
		{
			Node->ClearContextForModifierScratch();
		}
	};

	auto InvokeSetOutputPin = [&](const TArray<uint8>& Bytecode)
	{
		FFrame Frame(Node.Get(), SetOutPinFunc, nullptr);
		Frame.Code = const_cast<uint8*>(Bytecode.GetData());
		UComposableCameraCameraNodeBase::execSetOutputPinValueEnum(Node.Get(), Frame, nullptr);
		return static_cast<int32>(Frame.Code - Bytecode.GetData());
	};

	auto InvokeSetInternalVar = [&](const TArray<uint8>& Bytecode)
	{
		FFrame Frame(Node.Get(), SetIntVarFunc, nullptr);
		Frame.Code = const_cast<uint8*>(Bytecode.GetData());
		UComposableCameraCameraNodeBase::execSetInternalVariableEnum(Node.Get(), Frame, nullptr);
		return static_cast<int32>(Frame.Code - Bytecode.GetData());
	};

	// 1. EX_ByteConst (most common Blueprint enum literal) -> SetOutputPinValueEnum writes 5.
	{
		TArray<uint8> Code;
		AppendNameConst(Code, OutPinName);
		Code.Add(static_cast<uint8>(EX_ByteConst));
		Code.Add(static_cast<uint8>(EComposableCameraBatch8TestEnum::Beta));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetOutputPin(Code);
		UTEST_EQUAL("EX_ByteConst consumed full bytecode including EX_EndFunctionParms", Consumed, Code.Num());
		UTEST_EQUAL("EX_ByteConst wrote Beta (5) to EnumOut",
			DataBlock.ReadOutputPin<int64>(0, OutPinName), static_cast<int64>(5));
	}

	// 2. EX_IntConst -> SetOutputPinValueEnum writes 12.
	{
		TArray<uint8> Code;
		AppendNameConst(Code, OutPinName);
		Code.Add(static_cast<uint8>(EX_IntConst));
		AppendValue<int32>(Code, static_cast<int32>(EComposableCameraBatch8TestEnum::Gamma));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetOutputPin(Code);
		UTEST_EQUAL("EX_IntConst consumed full bytecode", Consumed, Code.Num());
		UTEST_EQUAL("EX_IntConst wrote Gamma (12) to EnumOut",
			DataBlock.ReadOutputPin<int64>(0, OutPinName), static_cast<int64>(12));
	}

	// 3. Non-enum literal EX_True on SetOutputPinValueEnum -> NO crash, clean code advance, value unchanged (12).
	{
		TArray<uint8> Code;
		AppendNameConst(Code, OutPinName);
		Code.Add(static_cast<uint8>(EX_True));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetOutputPin(Code);
		UTEST_EQUAL("EX_True consumed full bytecode cleanly", Consumed, Code.Num());
		UTEST_EQUAL("EX_True did NOT overwrite EnumOut (stays 12)",
			DataBlock.ReadOutputPin<int64>(0, OutPinName), static_cast<int64>(12));
	}

	// 4. EX_ByteConst -> SetInternalVariableEnum writes 5.
	{
		TArray<uint8> Code;
		AppendNameConst(Code, VarName);
		Code.Add(static_cast<uint8>(EX_ByteConst));
		Code.Add(static_cast<uint8>(EComposableCameraBatch8TestEnum::Beta));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetInternalVar(Code);
		UTEST_EQUAL("InternalVar EX_ByteConst consumed full bytecode", Consumed, Code.Num());
		UTEST_EQUAL("InternalVar EX_ByteConst wrote Beta (5)",
			DataBlock.ReadInternalVariable<int64>(VarName), static_cast<int64>(5));
	}

	// 5. EX_Int64Const -> SetInternalVariableEnum writes 42.
	{
		TArray<uint8> Code;
		AppendNameConst(Code, VarName);
		Code.Add(static_cast<uint8>(EX_Int64Const));
		AppendValue<int64>(Code, 42);
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetInternalVar(Code);
		UTEST_EQUAL("InternalVar EX_Int64Const consumed full bytecode", Consumed, Code.Num());
		UTEST_EQUAL("InternalVar EX_Int64Const wrote 42",
			DataBlock.ReadInternalVariable<int64>(VarName), static_cast<int64>(42));
	}

	// 6. Non-enum literal EX_FloatConst on SetInternalVariableEnum -> NO crash, clean advance, value unchanged (42).
	{
		TArray<uint8> Code;
		AppendNameConst(Code, VarName);
		Code.Add(static_cast<uint8>(EX_FloatConst));
		AppendValue<float>(Code, 3.25f);
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetInternalVar(Code);
		UTEST_EQUAL("InternalVar EX_FloatConst consumed full bytecode cleanly", Consumed, Code.Num());
		UTEST_EQUAL("InternalVar EX_FloatConst did NOT overwrite EnumVar (stays 42)",
			DataBlock.ReadInternalVariable<int64>(VarName), static_cast<int64>(42));
	}

	return true;
}

// ============================================================================
// 7. [P0] UComposableCameraBlueprintLibrary::execSetParameterBlockValue
//    handles literal Kismet bytecode (EX_ByteConst / EX_FloatConst / EX_True)
//    without null-pointer dereference crash and cleanly triggers LiteralException.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8SetParamBlockThunkLiteralBytecodeTest,
	"ComposableCameraSystem.Batch8.Runtime.SetParameterBlockValueThunkHandlesLiteralBytecodeWithoutCrash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8SetParamBlockThunkLiteralBytecodeTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch8RuntimeTestsPrivate;

	UFunction* SetParamFunc = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, SetParameterBlockValue));
	UTEST_NOT_NULL("SetParameterBlockValue UFunction found", SetParamFunc);

#if WITH_METADATA
	UTEST_EQUAL("SetParameterBlockValue has AutoCreateRefTerm=Value",
		SetParamFunc->GetMetaData(TEXT("AutoCreateRefTerm")), FString(TEXT("Value")));
#endif

	UObject* CDO = UComposableCameraBlueprintLibrary::StaticClass()->GetDefaultObject();
	UTEST_NOT_NULL("BlueprintLibrary CDO valid", CDO);

	const FName ParamName(TEXT("LiteralTestParam"));

	auto InvokeSetParamBlock = [&](const TArray<uint8>& Bytecode)
	{
		FFrame Frame(CDO, SetParamFunc, nullptr);
		Frame.Code = const_cast<uint8*>(Bytecode.GetData());
		UComposableCameraBlueprintLibrary::execSetParameterBlockValue(CDO, Frame, nullptr);
		return static_cast<int32>(Frame.Code - Bytecode.GetData());
	};

	// 1. EX_ByteConst literal -> no null-deref crash, clean code advance.
	{
		TArray<uint8> Code;
		Code.Add(static_cast<uint8>(EX_Nothing)); // ParameterBlock ref temp
		AppendNameConst(Code, ParamName);
		Code.Add(static_cast<uint8>(EX_ByteConst));
		Code.Add(static_cast<uint8>(7));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetParamBlock(Code);
		UTEST_EQUAL("EX_ByteConst consumed full bytecode cleanly", Consumed, Code.Num());
	}

	// 2. EX_FloatConst literal -> no null-deref crash, clean code advance.
	{
		TArray<uint8> Code;
		Code.Add(static_cast<uint8>(EX_Nothing));
		AppendNameConst(Code, ParamName);
		Code.Add(static_cast<uint8>(EX_FloatConst));
		AppendValue<float>(Code, 1.5f);
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetParamBlock(Code);
		UTEST_EQUAL("EX_FloatConst consumed full bytecode cleanly", Consumed, Code.Num());
	}

	// 3. EX_True literal -> no null-deref crash, clean code advance.
	{
		TArray<uint8> Code;
		Code.Add(static_cast<uint8>(EX_Nothing));
		AppendNameConst(Code, ParamName);
		Code.Add(static_cast<uint8>(EX_True));
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));

		const int32 Consumed = InvokeSetParamBlock(Code);
		UTEST_EQUAL("EX_True consumed full bytecode cleanly", Consumed, Code.Num());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
