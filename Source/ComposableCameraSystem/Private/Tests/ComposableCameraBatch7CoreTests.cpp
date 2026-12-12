// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Camera/CameraActor.h"
#include "Cameras/ComposableCameraCameraBase.h"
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
#include "LevelSequenceActor.h"
#include "LevelSequencePlayer.h"
#include "Math/ComposableCameraNoise.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "MovieScene.h"
#include "MovieSceneObjectBindingID.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraWaveShakeNode.h"
#include "Sections/MovieSceneCameraCutSection.h"
#include "StructUtils/InstancedStruct.h"
#include "Tests/ComposableCameraBatch6CoreTestObjects.h"
#include "Tests/ComposableCameraBatch7CoreTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "Tracks/MovieSceneCameraCutTrack.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphPin.h"
#include "Kismet2/StructureEditorUtils.h"
#include "StructUtils/UserDefinedStruct.h"
#endif

namespace ComposableCameraBatch7CoreTestsPrivate
{
	struct FBatch7WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch7WorldScope(const TArray<FName>& ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("Cutscene")) })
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

		virtual ~FBatch7WorldScope() override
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
			return TEXT("FBatch7WorldScope");
		}
	};

	static ULevelSequencePlayer* FindSpawnedSequencePlayer(UWorld* World)
	{
		if (!World)
		{
			return nullptr;
		}
		for (TActorIterator<ALevelSequenceActor> It(World); It; ++It)
		{
			if (ALevelSequenceActor* SeqActor = *It)
			{
				if (ULevelSequencePlayer* Player = SeqActor->GetSequencePlayer())
				{
					return Player;
				}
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
#endif
}

// ============================================================================
// 1. [P0-1] CompiledPinSlices layout-hash validation in OnBindPins, layout
//    ownership + clear on UDS PreChange (no dangling views), and MixingCamera
//    legacy ChildEvaluators UDS forwarding.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7CompiledPinSlicesSafetyTest,
	"ComposableCameraSystem.Batch7.Core.CompiledPinSlicesLayoutHashAndUDSPreChangeSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7CompiledPinSlicesSafetyTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch7CoreTestsPrivate;

	FBatch7WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	UClass* StructNodeClass = UComposableCameraBatch7StructNode::StaticClass();
#if WITH_EDITORONLY_DATA
	const int32 OrigSerial = StructNodeClass->FieldPathSerialNumber;
	ON_SCOPE_EXIT
	{
		StructNodeClass->FieldPathSerialNumber = OrigSerial;
	};
#endif

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch7CompiledSlices")));
	UComposableCameraBatch7StructNode* TemplateNode =
		NewObject<UComposableCameraBatch7StructNode>(TypeAsset.Get());
	TemplateNode->InputA = 11.f;
	TemplateNode->PodConfig.X = 4.f;
	TemplateNode->PodConfig.Y = 2.f;

	TypeAsset->NodeTemplates = { TemplateNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	TypeAsset->FullExecChain = { Exec0 };

	FComposableCameraExposedParameter InputAParam;
	InputAParam.ParameterName = TEXT("OverrideInputA");
	InputAParam.DisplayName = FText::FromString(TEXT("Override Input A"));
	InputAParam.PinType = EComposableCameraPinType::Float;
	InputAParam.TargetNodeIndex = 0;
	InputAParam.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, InputA);
	InputAParam.bRequired = false;
	TypeAsset->ExposedParameters.Add(InputAParam);
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	FComposableCameraParameterBlock Params;
	Params.SetFloat(TEXT("OverrideInputA"), 25.f);

	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();
	Eval.BindContext(Scope.PCM, CamInst.Get());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), Params);

	UTEST_TRUE("CompiledLayout valid", Eval.CompiledLayout.IsValid());
	UTEST_EQUAL("CompiledLayout has 1 node span", Eval.CompiledLayout->NodeSpans.Num(), 1);

	const uint64 ExpectedClassHash = UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(StructNodeClass);
	UTEST_EQUAL("CompiledNodeSpan recorded exact class-chain layout hash",
		Eval.CompiledLayout->NodeSpans[0].CompiledClassChainLayoutHash, ExpectedClassHash);

	FComposableCameraNodeEvaluator* LegacyEval = Eval.GetCameraNodeEvaluator(0);
	UTEST_NOT_NULL("Legacy node evaluator exists", LegacyEval);
	UComposableCameraBatch7StructNode* RuntimeNode =
		Cast<UComposableCameraBatch7StructNode>(LegacyEval->GetMutableUObjectNode());
	UTEST_NOT_NULL("Runtime legacy node exists", RuntimeNode);

	UTEST_TRUE("Compiled pin slices active after BuildFromTypeAsset", RuntimeNode->HasCompiledPinSlices());
	UTEST_EQUAL("Node retains owning CompiledLayout pointer",
		RuntimeNode->CompiledPinLayoutOwner.Get(), Eval.CompiledLayout.Get());
#if WITH_EDITORONLY_DATA
	UTEST_EQUAL("Node stored compiled hash from layout span",
		RuntimeNode->CompiledClassChainLayoutHash, ExpectedClassHash);
#endif

	CamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	const FComposableCameraPose InitialPose = CamInst->TickCamera(0.016f);
	UTEST_TRUE("Compiled path resolved InputA (25) + PodConfig.X (4) == 29",
		FMath::IsNearlyEqual(InitialPose.Position.Z, 29.0, 1e-2));

#if WITH_EDITORONLY_DATA
	// Simulate BP/class recompile bumping FieldPathSerialNumber while CompiledLayout still holds old span hash.
	++StructNodeClass->FieldPathSerialNumber;
	LegacyEval->BindPins();

	UTEST_FALSE("OnBindPins rejected stale CompiledNodeSpan instead of poisoning CompiledClassChainLayoutHash",
		RuntimeNode->HasCompiledPinSlices());
	UTEST_FALSE("CompiledPinLayoutOwner cleared when span hash mismatches",
		RuntimeNode->CompiledPinLayoutOwner.IsValid());

	// Fallback pin resolution and output write remain safe and accurate.
	++GFrameCounter;
	const FComposableCameraPose FallbackPose = CamInst->TickCamera(0.016f);
	UTEST_TRUE("Fallback uncompiled path still evaluates InputA (25) + PodConfig.X (4) == 29",
		FMath::IsNearlyEqual(FallbackPose.Position.Z, 29.0, 1e-2));

	// Restore serial number and rebind -> compiled slices re-attach cleanly.
	StructNodeClass->FieldPathSerialNumber = OrigSerial;
	LegacyEval->BindPins();
	UTEST_TRUE("Compiled pin slices re-attached once layout hash matches again", RuntimeNode->HasCompiledPinSlices());
#endif

#if WITH_EDITOR
	// Verify UDS PreChange drops layout AND clears compiled slices (zero UAF / zero dangling TConstArrayView).
	TStrongObjectPtr<UUserDefinedStruct> UdsA(CreateTransientPodUDS(TEXT("S_Batch7SlicesUdsA")));
	TStrongObjectPtr<UUserDefinedStruct> UdsUnrelated(CreateTransientPodUDS(TEXT("S_Batch7SlicesUdsOther")));
	UTEST_NOT_NULL("Created transient UDS A", UdsA.Get());
	UTEST_NOT_NULL("Created unrelated UDS", UdsUnrelated.Get());

	FComposableCameraInternalVariable UdsVar;
	UdsVar.VariableGuid = FGuid::NewGuid();
	UdsVar.VariableName = TEXT("UdsConfigVar");
	UdsVar.VariableType = EComposableCameraPinType::Struct;
	UdsVar.StructType = UdsA.Get();
	TypeAsset->InternalVariables.Add(UdsVar);
	TypeAsset->Build(false);

	TStrongObjectPtr<UComposableCameraInstance> CamInst2(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval2 = CamInst2->GetEvaluator();
	Eval2.BindContext(Scope.PCM, CamInst2.Get());
	Eval2.BuildFromTypeAsset(TypeAsset.Get(), Params);

	UComposableCameraBatch7StructNode* RuntimeNode2 =
		Cast<UComposableCameraBatch7StructNode>(Eval2.GetCameraNodeEvaluator(0)->GetMutableUObjectNode());
	UTEST_NOT_NULL("RuntimeNode2 valid", RuntimeNode2);
	UTEST_TRUE("RuntimeNode2 has compiled pin slices before PreChange", RuntimeNode2->HasCompiledPinSlices());

	TWeakPtr<const FComposableCameraCompiledLayout> WeakLayout = Eval2.CompiledLayout;
	UTEST_TRUE("WeakLayout alive before PreChange", WeakLayout.IsValid());

	TypeAsset->InvalidateCompiledLayoutForStructChange(UdsA.Get());
	const bool bEval2Affected = Eval2.HandleUserDefinedStructPreChange(UdsA.Get());

	UTEST_TRUE("HandleUserDefinedStructPreChange reported affected", bEval2Affected);
	UTEST_FALSE("Eval2 CompiledLayout cleared on PreChange", Eval2.CompiledLayout.IsValid());
	UTEST_FALSE("RuntimeNode2 compiled pin slices cleared on PreChange", RuntimeNode2->HasCompiledPinSlices());
	UTEST_FALSE("RuntimeNode2 CompiledPinLayoutOwner released on PreChange", RuntimeNode2->CompiledPinLayoutOwner.IsValid());
	UTEST_FALSE("Old CompiledLayout destroyed immediately (no leaked/dangling slice owner)", WeakLayout.IsValid());

	// Calling ResolveAllInputPins and SetOutputPinValue while CompiledLayout is null must not crash.
	RuntimeNode2->ResolveAllInputPins();
	RuntimeNode2->SetOutputPinValue<float>(GET_MEMBER_NAME_CHECKED(UComposableCameraBatch7StructNode, OutputA), 77.f);

	// PostChange re-acquires CompiledLayout and re-attaches compiled slices.
	Eval2.HandleUserDefinedStructPostChange(UdsA.Get());
	UTEST_TRUE("Eval2 CompiledLayout restored on PostChange", Eval2.CompiledLayout.IsValid());
	UTEST_TRUE("RuntimeNode2 compiled pin slices restored on PostChange", RuntimeNode2->HasCompiledPinSlices());

	// Verify UComposableCameraMixingCameraNode forwards OnUserDefinedStructPreChange to legacy ChildEvaluators.
	TStrongObjectPtr<UComposableCameraMixingCameraNode> MixingNode(
		NewObject<UComposableCameraMixingCameraNode>(Scope.World));
	FComposableCameraMixingCameraNodeCameraDefinition CamDef;
	CamDef.CameraTypeAsset = TypeAsset.Get();
	MixingNode->Cameras.Add(CamDef);
	MixingNode->Initialize(nullptr, Scope.PCM);
	ON_SCOPE_EXIT
	{
		MixingNode->OnTeardown();
	};

	UTEST_FALSE("MixingNode OnUserDefinedStructPreChange returns false for unrelated UDS",
		MixingNode->OnUserDefinedStructPreChange(UdsUnrelated.Get()));
	UTEST_TRUE("MixingNode OnUserDefinedStructPreChange returns true and forwards for referenced UDS",
		MixingNode->OnUserDefinedStructPreChange(UdsA.Get()));
	MixingNode->OnUserDefinedStructPostChange(UdsA.Get());
#endif

	return true;
}

// ============================================================================
// 2. [P0-2] Non-native POD UUserDefinedStruct is excluded from byte-storage
//    (uses typed StructSlots), override-slot reallocation rejects stale byte
//    slots, and ResetStructSlotsForStructChange / ParameterBlock reset direct,
//    nested FInstancedStruct, and byte-storage entries safely across UDS edits.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7NonNativePodUDSOverrideSlotTest,
	"ComposableCameraSystem.Batch7.Core.NonNativePodUDSUsesStructSlotsAndOverrideSlotReallocSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7NonNativePodUDSOverrideSlotTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch7CoreTestsPrivate;

	// Native POD struct remains bytewise-safe.
	UScriptStruct* NativePodStruct = FComposableCameraBatch7PodStruct::StaticStruct();
	UTEST_TRUE("Native POD struct IsNative()", NativePodStruct->IsNative());
	UTEST_TRUE("Native POD struct IsBytewiseSafeStruct()", IsBytewiseSafeStruct(NativePodStruct));
	UTEST_EQUAL("Native POD struct GetPinTypeSize matches sizeof",
		GetPinTypeSize(EComposableCameraPinType::Struct, NativePodStruct),
		static_cast<int32>(sizeof(FComposableCameraBatch7PodStruct)));

#if WITH_EDITOR
	TStrongObjectPtr<UUserDefinedStruct> PodUds(CreateTransientPodUDS(TEXT("S_Batch7PodUds")));
	UTEST_NOT_NULL("Transient POD UUserDefinedStruct created", PodUds.Get());
	UTEST_FALSE("UUserDefinedStruct is NOT native", PodUds->IsNative());
	UTEST_TRUE("UUserDefinedStruct has positive size", PodUds->GetStructureSize() > 0);
	UTEST_FALSE("Non-native POD UUserDefinedStruct is NEVER bytewise-safe", IsBytewiseSafeStruct(PodUds.Get()));
	UTEST_EQUAL("Non-native POD UUserDefinedStruct routes to StructSlots (GetPinTypeSize == 0)",
		GetPinTypeSize(EComposableCameraPinType::Struct, PodUds.Get()), 0);

	FComposableCameraRuntimeDataBlock DB;
	const FComposableCameraPinKey DirectKey{ 0, TEXT("DirectPodUds") };
	const int32 DirectOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, DirectKey, EComposableCameraPinType::Struct, PodUds.Get());
	UTEST_TRUE("Override slot for POD UDS uses StructSlots synthetic offset", DB.IsStructSlotOffset(DirectOff));

	{
		FInstancedStruct DirectValue;
		DirectValue.InitializeAs(PodUds.Get());
		if (FInstancedStruct* DirectSlot = DB.TryGetStructSlotMutable(DirectOff))
		{
			*DirectSlot = MoveTemp(DirectValue);
		}
	}
	UTEST_NOT_NULL("Direct POD UDS value readable from StructSlots", DB.TryGetStructSlot(DirectOff, PodUds.Get()));

	// Simulate a stale byte-storage slot for PodUds in ModifierOverrideOffsets:
	// GetOrAllocateOverrideSlot must reject storage-class mismatch, drop stale SlotShape, and allocate StructSlot.
	const FComposableCameraPinKey StaleKey{ 0, TEXT("StaleByteUds") };
	const int32 StaleByteOff = DB.Storage.Num();
	const int32 PodUdsInitialSize = PodUds->GetStructureSize();
	DB.Storage.AddZeroed(PodUdsInitialSize);
	DB.TotalSize = DB.Storage.Num();
	DB.SlotShapes.Add(StaleByteOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Struct, PodUdsInitialSize, PodUds.Get() });
	DB.ModifierOverrideOffsets.Add(StaleKey, StaleByteOff);

	const int32 ReallocOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, StaleKey, EComposableCameraPinType::Struct, PodUds.Get());
	UTEST_TRUE("Reallocated slot migrated to StructSlots synthetic offset", DB.IsStructSlotOffset(ReallocOff));
	UTEST_FALSE("Stale byte SlotShape removed instead of recycled", DB.SlotShapes.Contains(StaleByteOff));

	// Populate:
	// (a) nested FInstancedStruct inside native holder struct referencing PodUds
	// (b) simulated raw byte-storage SlotShape referencing PodUds (non-zero bytes)
	// (c) unrelated native POD byte-storage slot
	const FComposableCameraPinKey HolderKey{ 0, TEXT("NestedHolder") };
	UScriptStruct* HolderStruct = FComposableCameraBatch7InstancedHolderStruct::StaticStruct();
	const int32 HolderOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, HolderKey, EComposableCameraPinType::Struct, HolderStruct);
	UTEST_TRUE("Holder struct allocated in StructSlots", DB.IsStructSlotOffset(HolderOff));
	{
		FComposableCameraBatch7InstancedHolderStruct HolderVal;
		HolderVal.Inner.InitializeAs(PodUds.Get());
		DB.WriteValue<FComposableCameraBatch7InstancedHolderStruct>(HolderOff, HolderVal);
	}
	UTEST_NOT_NULL("Nested holder struct readable before PreChange", DB.TryGetStructSlot(HolderOff, HolderStruct));

	const FComposableCameraPinKey ByteUdsKey{ 0, TEXT("RawByteUds") };
	const int32 ByteUdsOff = DB.Storage.Num();
	DB.Storage.AddUninitialized(PodUdsInitialSize);
	FMemory::Memset(DB.Storage.GetData() + ByteUdsOff, 0xAB, PodUdsInitialSize);
	DB.TotalSize = DB.Storage.Num();
	DB.SlotShapes.Add(ByteUdsOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Struct, PodUdsInitialSize, PodUds.Get() });
	DB.ModifierOverrideOffsets.Add(ByteUdsKey, ByteUdsOff);

	const FComposableCameraPinKey NativeKey{ 0, TEXT("UnrelatedNativePod") };
	const int32 NativeOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, NativeKey, EComposableCameraPinType::Struct, NativePodStruct);
	UTEST_FALSE("Unrelated native POD uses byte storage", DB.IsStructSlotOffset(NativeOff));
	DB.WriteValue<FComposableCameraBatch7PodStruct>(NativeOff, FComposableCameraBatch7PodStruct{ 3.f, 7.f });

	// Trigger ResetStructSlotsForStructChange(PodUds).
	const bool bAnyReset = DB.ResetStructSlotsForStructChange(PodUds.Get());
	UTEST_TRUE("ResetStructSlotsForStructChange returned true for PodUds", bAnyReset);
	UTEST_NULL("Direct PodUds StructSlot was reset", DB.TryGetStructSlot(DirectOff, PodUds.Get()));
	UTEST_NULL("Nested FInstancedStruct holder slot referencing PodUds was reset",
		DB.TryGetStructSlot(HolderOff, HolderStruct));
	UTEST_FALSE("Byte-storage PodUds SlotShape removed", DB.SlotShapes.Contains(ByteUdsOff));
	UTEST_FALSE("Byte-storage PodUds ModifierOverrideOffsets removed", DB.ModifierOverrideOffsets.Contains(ByteUdsKey));

	bool bAllZeroed = true;
	for (int32 i = 0; i < PodUdsInitialSize; ++i)
	{
		if (DB.Storage[ByteUdsOff + i] != 0)
		{
			bAllZeroed = false;
			break;
		}
	}
	UTEST_TRUE("Byte-storage PodUds bytes were zeroed on ResetStructSlotsForStructChange", bAllZeroed);
	UTEST_TRUE("Unrelated native POD slot preserved", DB.SlotShapes.Contains(NativeOff));
	const FComposableCameraBatch7PodStruct PreservedNative = DB.ReadValue<FComposableCameraBatch7PodStruct>(NativeOff);
	UTEST_TRUE("Unrelated native POD value intact", FMath::IsNearlyEqual(PreservedNative.X, 3.f, 1e-4f));

	// Mutate PodUds in-place: add an FString field so it grows in size and becomes non-POD!
	const FEdGraphPinType StringPinType(
		FName(TEXT("string")),
		NAME_None,
		nullptr,
		EPinContainerType::None,
		false,
		FEdGraphTerminalType());
	UTEST_TRUE("Adding FString variable to PodUds succeeded", FStructureEditorUtils::AddVariable(PodUds.Get(), StringPinType));
	UTEST_TRUE("Mutated PodUds grew larger than initial POD size", PodUds->GetStructureSize() > PodUdsInitialSize);
	UTEST_FALSE("Mutated PodUds still excluded from byte storage", IsBytewiseSafeStruct(PodUds.Get()));

	// Re-allocate and write fresh FInstancedStruct matching the grown non-POD layout cleanly.
	const int32 PostMutateOff = DB.GetOrAllocateOverrideSlot(
		DB.ModifierOverrideOffsets, DirectKey, EComposableCameraPinType::Struct, PodUds.Get());
	UTEST_TRUE("Post-mutation slot remains in StructSlots", DB.IsStructSlotOffset(PostMutateOff));
	FInstancedStruct GrownVal;
	GrownVal.InitializeAs(PodUds.Get());
	if (FInstancedStruct* PostMutateSlot = DB.TryGetStructSlotMutable(PostMutateOff))
	{
		*PostMutateSlot = GrownVal;
	}
	UTEST_NOT_NULL("Post-mutation non-POD UDS stored cleanly in StructSlots", DB.TryGetStructSlot(PostMutateOff, PodUds.Get()));

	// Verify FComposableCameraParameterBlock::ResetStructValuesForStructChange handles both
	// nested FInstancedStruct in StructValues and byte-stored Struct entries in Values.
	FComposableCameraParameterBlock ParamBlock;
	{
		FComposableCameraBatch7InstancedHolderStruct HolderVal;
		HolderVal.Inner.InitializeAs(PodUds.Get());
		ParamBlock.SetStruct(TEXT("NestedParam"), HolderStruct, &HolderVal);
	}
	{
		FComposableCameraBatch7PodStruct NativeVal{ 9.f, 4.f };
		FComposableCameraParameterValue ByteEntry;
		ByteEntry.Set(EComposableCameraPinType::Struct, NativeVal);
		ParamBlock.StoreValue(TEXT("NativeByteParam"), MoveTemp(ByteEntry));
	}
	UTEST_TRUE("ParameterBlock holds NestedParam in StructValues", ParamBlock.StructValues.Contains(TEXT("NestedParam")));
	UTEST_TRUE("ParameterBlock holds NativeByteParam in Values", ParamBlock.Values.Contains(TEXT("NativeByteParam")));

	UTEST_TRUE("ResetStructValuesForStructChange(PodUds) returned true",
		ParamBlock.ResetStructValuesForStructChange(PodUds.Get()));
	UTEST_FALSE("NestedParam removed from StructValues", ParamBlock.StructValues.Contains(TEXT("NestedParam")));
	UTEST_TRUE("Unrelated NativeByteParam preserved in Values", ParamBlock.Values.Contains(TEXT("NativeByteParam")));

	UTEST_TRUE("ResetStructValuesForStructChange(NativePodStruct) returned true",
		ParamBlock.ResetStructValuesForStructChange(NativePodStruct));
	UTEST_FALSE("NativeByteParam removed from Values", ParamBlock.Values.Contains(TEXT("NativeByteParam")));
	UTEST_FALSE("Second ResetStructValuesForStructChange(PodUds) returns false",
		ParamBlock.ResetStructValuesForStructChange(PodUds.Get()));
#endif

	return true;
}

// ============================================================================
// 3. [P0-3] UComposableCameraModifierRuntimeState revalidates cached FProperty*
//    and FieldOffset on class-chain layout hash mismatch, prunes deleted
//    properties safely, and clears struct snapshots/override slots on
//    HandleUserDefinedStructPreChange.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7ModifierRuntimeStateRevalidationTest,
	"ComposableCameraSystem.Batch7.Core.ModifierRuntimeStateRevalidatesPropertyAndUDSPreChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7ModifierRuntimeStateRevalidationTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch7CoreTestsPrivate;

	FBatch7WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	// --- Part A: Legacy node binding revalidation after FieldPathSerialNumber bump ---
	UClass* ModTestNodeClass = UComposableCameraModifierTestNode::StaticClass();
#if WITH_EDITORONLY_DATA
	const int32 OrigModNodeSerial = ModTestNodeClass->FieldPathSerialNumber;
	ON_SCOPE_EXIT
	{
		ModTestNodeClass->FieldPathSerialNumber = OrigModNodeSerial;
	};
#endif

	TStrongObjectPtr<UComposableCameraTypeAsset> LegacyTypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch7ModLegacy")));
	UComposableCameraModifierTestNode* LegacyTemplate =
		NewObject<UComposableCameraModifierTestNode>(LegacyTypeAsset.Get());
	LegacyTemplate->FloatValue = 10.f;
	LegacyTypeAsset->NodeTemplates = { LegacyTemplate };
	LegacyTypeAsset->NodePinOverrides.AddDefaulted();
	LegacyTypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	LegacyTypeAsset->FullExecChain = { Exec0 };
#if WITH_EDITOR
	LegacyTypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstance> LegacyCamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& LegacyEval = LegacyCamInst->GetEvaluator();
	LegacyEval.BindContext(Scope.PCM, LegacyCamInst.Get());
	LegacyEval.BuildFromTypeAsset(LegacyTypeAsset.Get(), FComposableCameraParameterBlock{});

	UComposableCameraModifierTestNode* RuntimeLegacyNode =
		Cast<UComposableCameraModifierTestNode>(LegacyEval.GetMutableCameraNodeUObject(0));
	UTEST_NOT_NULL("RuntimeLegacyNode valid", RuntimeLegacyNode);

	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> LegacyModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	LegacyModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	UComposableCameraModifierBase* LegacyMod = NewObject<UComposableCameraModifierBase>(LegacyModAsset.Get());
	UComposableCameraModifierTestNode* LegacyModTarget = NewObject<UComposableCameraModifierTestNode>(LegacyMod);
	LegacyModTarget->FloatValue = 55.f;
	LegacyMod->NodeTemplate = LegacyModTarget;
	LegacyMod->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue));
	LegacyModAsset->Modifiers.Add(LegacyMod);

	ComposableCameraModifier::T_EffectiveModifier LegacyEffectiveMods;
	ComposableCameraModifier::FModifierEntry LegacyEntry;
	LegacyEntry.Asset = LegacyModAsset.Get();
	LegacyEntry.Modifier = LegacyMod;
	LegacyEffectiveMods.FindOrAdd(ModTestNodeClass).Add(
		GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue), LegacyEntry);

	LegacyEval.ReconcileInPlaceEffectiveModifiersFromAssets(LegacyEffectiveMods);
	UTEST_NOT_NULL("ModifierRuntimeState created", LegacyEval.ModifierRuntimeState.Get());
	LegacyCamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	(void)LegacyCamInst->TickCamera(0.016f);
	UTEST_TRUE("FloatValue modified to 55.f on tick", FMath::IsNearlyEqual(RuntimeLegacyNode->FloatValue, 55.f, 1e-3f));

	UComposableCameraModifierRuntimeState* LegacyModState = LegacyEval.ModifierRuntimeState.Get();
	UTEST_EQUAL("1 NodeState tracked", LegacyModState->NodeStates.Num(), 1);
	FComposableCameraModifierNodeState& LegacyNodeState = LegacyModState->NodeStates[0];
	UTEST_EQUAL("CachedClassLayoutHash matches initial class layout",
		LegacyNodeState.CachedClassLayoutHash,
		UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(ModTestNodeClass));
	UTEST_EQUAL("1 PropertyState tracked", LegacyNodeState.Properties.Num(), 1);

	const FProperty* RealFloatProp = FindFProperty<FProperty>(
		ModTestNodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue));
	UTEST_NOT_NULL("Real FloatValue property exists", RealFloatProp);
	const int32 RealFloatOffset = RealFloatProp->GetOffset_ForInternal();

#if WITH_EDITORONLY_DATA
	// Corrupt cached FieldOffset, corrupt BaselineValue.PodBytes size, and inject a fake deleted property entry.
	LegacyNodeState.Properties[0].FieldOffset = 99999;
	LegacyNodeState.Properties[0].BaselineValue.PodBytes.Reset();
	LegacyNodeState.Properties[0].BaselineValue.PodBytes.Add(0xFF);
	{
		FComposableCameraModifierPropertyState DeletedPropState;
		DeletedPropState.PropertyName = TEXT("NonExistentDeletedProp");
		DeletedPropState.Property = const_cast<FProperty*>(RealFloatProp);
		DeletedPropState.FieldOffset = 88888;
		DeletedPropState.ValueKind = EComposableCameraModifierValueKind::Float;
		DeletedPropState.bPendingRemoval = false;
		LegacyNodeState.Properties.Add(DeletedPropState);
	}
	UTEST_EQUAL("2 PropertyStates before revalidation", LegacyNodeState.Properties.Num(), 2);

	++ModTestNodeClass->FieldPathSerialNumber;
	LegacyModState->BeginCameraTick(0.016f);
	LegacyModState->ApplyForNode(RuntimeLegacyNode);
	LegacyModState->EndCameraTick();

	UTEST_EQUAL("Deleted property pruned safely after revalidation", LegacyNodeState.Properties.Num(), 1);
	UTEST_EQUAL("Surviving FloatValue FieldOffset refreshed",
		LegacyNodeState.Properties[0].FieldOffset, RealFloatOffset);
	UTEST_EQUAL("Corrupted BaselineValue PodBytes re-captured to sizeof(float)",
		LegacyNodeState.Properties[0].BaselineValue.PodBytes.Num(), static_cast<int32>(sizeof(float)));
	UTEST_EQUAL("CachedClassLayoutHash updated to new serial hash",
		LegacyNodeState.CachedClassLayoutHash,
		UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(ModTestNodeClass));
	UTEST_TRUE("FloatValue still equals 55.f after revalidation",
		FMath::IsNearlyEqual(RuntimeLegacyNode->FloatValue, 55.f, 1e-3f));

	TArray<FComposableCameraModifierPropertyDebugSnapshot> DebugSnapshots;
	LegacyModState->BuildDebugSnapshot(DebugSnapshots);
	UTEST_EQUAL("BuildDebugSnapshot succeeds with 1 valid entry", DebugSnapshots.Num(), 1);
#endif

	// --- Part B: Native evaluator + HandleUserDefinedStructPreChange ---
	TStrongObjectPtr<UComposableCameraTypeAsset> WaveTypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch7ModWave")));
	UComposableCameraWaveShakeNode* WaveTemplate =
		NewObject<UComposableCameraWaveShakeNode>(WaveTypeAsset.Get());
	WaveTemplate->LocationZ.bEnabled = true;
	WaveTemplate->LocationZ.Amplitude = 2.f;
	WaveTemplate->LocationZ.Frequency = 1.f;
	WaveTypeAsset->NodeTemplates = { WaveTemplate };
	WaveTypeAsset->NodePinOverrides.AddDefaulted();
	WaveTypeAsset->ExecutionOrder = { 0 };
	WaveTypeAsset->FullExecChain = { Exec0 };
#if WITH_EDITOR
	WaveTypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstance> WaveCamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& WaveEval = WaveCamInst->GetEvaluator();
	WaveEval.BindContext(Scope.PCM, WaveCamInst.Get());
	WaveEval.BuildFromTypeAsset(WaveTypeAsset.Get(), FComposableCameraParameterBlock{});
	UTEST_TRUE("WaveShakeNode runs via native evaluator", WaveEval.GetMutableCameraNodeUObject(0) == nullptr);

	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> WaveModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	WaveModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	UComposableCameraModifierBase* WaveMod = NewObject<UComposableCameraModifierBase>(WaveModAsset.Get());
	UComposableCameraWaveShakeNode* WaveModTarget = NewObject<UComposableCameraWaveShakeNode>(WaveMod);
	WaveModTarget->LocationZ.bEnabled = true;
	WaveModTarget->LocationZ.Amplitude = 15.f;
	WaveModTarget->LocationZ.Frequency = 3.f;
	WaveMod->NodeTemplate = WaveModTarget;
	WaveMod->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraWaveShakeNode, LocationZ));
	WaveModAsset->Modifiers.Add(WaveMod);

	ComposableCameraModifier::T_EffectiveModifier WaveEffectiveMods;
	ComposableCameraModifier::FModifierEntry WaveEntry;
	WaveEntry.Asset = WaveModAsset.Get();
	WaveEntry.Modifier = WaveMod;
	WaveEffectiveMods.FindOrAdd(UComposableCameraWaveShakeNode::StaticClass()).Add(
		GET_MEMBER_NAME_CHECKED(UComposableCameraWaveShakeNode, LocationZ), WaveEntry);

	WaveEval.ReconcileInPlaceEffectiveModifiersFromAssets(WaveEffectiveMods);
	UTEST_NOT_NULL("Wave ModifierRuntimeState created", WaveEval.ModifierRuntimeState.Get());

	UComposableCameraModifierRuntimeState* WaveModState = WaveEval.ModifierRuntimeState.Get();
	const FComposableCameraPinKey LocZKey{ 0, GET_MEMBER_NAME_CHECKED(UComposableCameraWaveShakeNode, LocationZ) };
	UTEST_TRUE("LocationZ override slot allocated before PreChange",
		WaveEval.OwnedRuntimeDataBlock->ModifierOverrideOffsets.Contains(LocZKey));
	UTEST_EQUAL("Wave NodeState count is 1", WaveModState->NodeStates.Num(), 1);
	UTEST_TRUE("Wave NodeState CachedClassLayoutHash non-zero", WaveModState->NodeStates[0].CachedClassLayoutHash != 0);

#if WITH_EDITOR
	UScriptStruct* WaveAxisStruct = FComposableCameraWaveAxisConfig::StaticStruct();
	UTEST_TRUE("HasPropertyReferencingStruct matches FComposableCameraWaveAxisConfig",
		WaveModState->HasPropertyReferencingStruct(WaveAxisStruct));

	// Invoke HandleUserDefinedStructPreChange through Evaluator (exercises Evaluator -> ModifierRuntimeState forwarding).
	const bool bWavePreAffected = WaveEval.HandleUserDefinedStructPreChange(WaveAxisStruct);
	UTEST_TRUE("WaveEval HandleUserDefinedStructPreChange returned true", bWavePreAffected);
	UTEST_EQUAL("Wave NodeState CachedClassLayoutHash cleared to 0",
		WaveModState->NodeStates[0].CachedClassLayoutHash, static_cast<uint64>(0));
	UTEST_FALSE("LocationZ BaselineValue cleared on PreChange",
		WaveModState->NodeStates[0].Properties[0].BaselineValue.bValid);
	UTEST_FALSE("LocationZ CurrentValue cleared on PreChange",
		WaveModState->NodeStates[0].Properties[0].CurrentValue.bValid);
	UTEST_EQUAL("LocationZ ModifierDataSlotOffset cleared to INDEX_NONE",
		WaveModState->NodeStates[0].Properties[0].ModifierDataSlotOffset, INDEX_NONE);
	UTEST_FALSE("LocationZ override slot removed from DataBlock ModifierOverrideOffsets",
		WaveEval.OwnedRuntimeDataBlock->ModifierOverrideOffsets.Contains(LocZKey));

	// PostChange + next tick cleanly re-resolves, re-allocates override slot, and applies Amplitude == 15.f.
	WaveEval.HandleUserDefinedStructPostChange(WaveAxisStruct);
	WaveCamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	(void)WaveCamInst->TickCamera(0.016f);

	UTEST_TRUE("Wave NodeState CachedClassLayoutHash refreshed after PostChange/Tick",
		WaveModState->NodeStates[0].CachedClassLayoutHash != 0);
	const int32* ReboundLocZOff = WaveEval.OwnedRuntimeDataBlock->ModifierOverrideOffsets.Find(LocZKey);
	UTEST_NOT_NULL("LocationZ override slot re-allocated after PostChange/Tick", ReboundLocZOff);
	if (ReboundLocZOff)
	{
		const FComposableCameraWaveAxisConfig ReadBack =
			WaveEval.OwnedRuntimeDataBlock->ReadValue<FComposableCameraWaveAxisConfig>(*ReboundLocZOff);
		UTEST_TRUE("Re-applied LocationZ override holds Amplitude == 15.f",
			FMath::IsNearlyEqual(ReadBack.Amplitude, 15.f, 1e-3f));
	}
#endif

	return true;
}

// ============================================================================
// 4. [P1-1] Two-pass RevalidateInPlaceModifierOverrides prevents offset
//    collision erasure when properties swap offsets, preserves non-pin
//    offsets, and ResolveAllInputPins / AutoApplySubobjectPinValues /
//    ResolveCachedSubobjectPins guard-call revalidation before reading offsets.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7InPlaceModifierRevalidateTest,
	"ComposableCameraSystem.Batch7.Core.InPlaceModifierRevalidateNoOffsetCollisionAndPinResolveGuard",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7InPlaceModifierRevalidateTest::RunTest(const FString& Parameters)
{
#if WITH_EDITORONLY_DATA
	UClass* ModNodeClass = UComposableCameraModifierTestNode::StaticClass();
	UClass* SubNodeClass = UComposableCameraBatch1SubobjectTestNode::StaticClass();
	const int32 OrigModSerial = ModNodeClass->FieldPathSerialNumber;
	const int32 OrigSubSerial = SubNodeClass->FieldPathSerialNumber;
	ON_SCOPE_EXIT
	{
		ModNodeClass->FieldPathSerialNumber = OrigModSerial;
		SubNodeClass->FieldPathSerialNumber = OrigSubSerial;
	};

	const FProperty* FloatProp = FindFProperty<FProperty>(
		ModNodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue));
	const FProperty* DoubleProp = FindFProperty<FProperty>(
		ModNodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, DoubleValue));
	UTEST_NOT_NULL("FloatProp found", FloatProp);
	UTEST_NOT_NULL("DoubleProp found", DoubleProp);

	const int32 OffsetA = FloatProp->GetOffset_ForInternal();
	const int32 OffsetB = DoubleProp->GetOffset_ForInternal();
	UTEST_NOT_EQUAL("FloatValue and DoubleValue have distinct offsets", OffsetA, OffsetB);

	TStrongObjectPtr<UComposableCameraModifierTestNode> Node(
		NewObject<UComposableCameraModifierTestNode>(GetTransientPackage()));
	Node->FloatValue = 111.f;
	Node->DoubleValue = 222.0;

	// Build a DataBlock with competing values so ResolveAllInputPins would overwrite if offsets were erased.
	FComposableCameraRuntimeDataBlock DB;
	const int32 FloatDataOff = 0;
	const int32 DoubleDataOff = 8;
	DB.Storage.SetNumZeroed(16);
	DB.TotalSize = 16;
	DB.SlotShapes.Add(FloatDataOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Float, static_cast<int32>(sizeof(float)), nullptr });
	DB.SlotShapes.Add(DoubleDataOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Double, static_cast<int32>(sizeof(double)), nullptr });
	DB.DefaultValueOffsets.Add(
		FComposableCameraPinKey{ 0, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue) }, FloatDataOff);
	DB.DefaultValueOffsets.Add(
		FComposableCameraPinKey{ 0, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, DoubleValue) }, DoubleDataOff);
	DB.WriteValue<float>(FloatDataOff, 999.f);
	DB.WriteValue<double>(DoubleDataOff, 888.0);
	Node->SetRuntimeDataBlock(&DB, 0);

	Node->RegisterInPlaceModifierOverride(FloatProp, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue));
	Node->RegisterInPlaceModifierOverride(DoubleProp, GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, DoubleValue));

	// Simulate an exact A <-> B offset swap + a deleted entry (66666) + a preserved non-pin offset (77777).
	// Under the old single-pass algorithm, updating FloatValue (old=OffsetB -> new=OffsetA) and then
	// updating DoubleValue (old=OffsetA -> new=OffsetB) erased OffsetA right after FloatValue registered it!
	constexpr int32 DeletedOffset = 66666;
	constexpr int32 NonPinOffset = 77777;
	for (auto& Entry : Node->InPlaceModifierPinOverrides)
	{
		if (Entry.PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, FloatValue))
		{
			Entry.FieldOffset = OffsetB; // swapped!
		}
		else if (Entry.PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraModifierTestNode, DoubleValue))
		{
			Entry.FieldOffset = OffsetA; // swapped!
		}
	}
	{
		FComposableCameraModifierPinOverrideBinding DeletedEntry;
		DeletedEntry.Property = nullptr;
		DeletedEntry.PropertyName = TEXT("DeletedSwappedProp");
		DeletedEntry.PinName = TEXT("DeletedSwappedProp");
		DeletedEntry.FieldOffset = DeletedOffset;
		Node->InPlaceModifierPinOverrides.Add(DeletedEntry);
	}
	Node->ModifierOverrideFieldOffsets.Reset();
	Node->ModifierOverrideFieldOffsets.Add(OffsetB);
	Node->ModifierOverrideFieldOffsets.Add(OffsetA);
	Node->ModifierOverrideFieldOffsets.Add(DeletedOffset);
	Node->ModifierOverrideFieldOffsets.Add(NonPinOffset);

	// Bump serial number and call ResolveAllInputPins() directly (without calling RevalidateInPlaceModifierOverrides first).
	++ModNodeClass->FieldPathSerialNumber;
	Node->ResolveAllInputPins();

	UTEST_TRUE("OffsetA survived A<->B offset swap in ModifierOverrideFieldOffsets",
		Node->ModifierOverrideFieldOffsets.Contains(OffsetA));
	UTEST_TRUE("OffsetB survived A<->B offset swap in ModifierOverrideFieldOffsets",
		Node->ModifierOverrideFieldOffsets.Contains(OffsetB));
	UTEST_TRUE("Non-pin offset 77777 preserved across two-pass revalidation",
		Node->ModifierOverrideFieldOffsets.Contains(NonPinOffset));
	UTEST_FALSE("Deleted property offset 66666 removed",
		Node->ModifierOverrideFieldOffsets.Contains(DeletedOffset));
	UTEST_EQUAL("Deleted entry removed from InPlaceModifierPinOverrides (2 surviving)",
		Node->InPlaceModifierPinOverrides.Num(), 2);
	UTEST_TRUE("FloatValue (111.f) was NOT overwritten by DataBlock (999.f)",
		FMath::IsNearlyEqual(Node->FloatValue, 111.f, 1e-4f));
	UTEST_TRUE("DoubleValue (222.0) was NOT overwritten by DataBlock (888.0)",
		FMath::IsNearlyEqual(Node->DoubleValue, 222.0, 1e-4));

	// Verify AutoApplySubobjectPinValues() and ResolveCachedSubobjectPins() also guard-call revalidation.
	TStrongObjectPtr<UComposableCameraBatch1SubobjectTestNode> SubNode(
		NewObject<UComposableCameraBatch1SubobjectTestNode>(GetTransientPackage()));
	SubNode->SubConfig = NewObject<UComposableCameraTestBitfieldSubobject>(SubNode.Get());
	SubNode->SubConfig->Gain = 3.f;
	const FProperty* SubConfigProp = FindFProperty<FProperty>(
		SubNodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch1SubobjectTestNode, SubConfig));
	UTEST_NOT_NULL("SubConfig property found", SubConfigProp);
	const int32 SubConfigRealOffset = SubConfigProp->GetOffset_ForInternal();

	FComposableCameraRuntimeDataBlock SubDB;
	SubDB.Storage.SetNumZeroed(sizeof(float));
	SubDB.TotalSize = sizeof(float);
	SubDB.SlotShapes.Add(0, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Float, static_cast<int32>(sizeof(float)), nullptr });
	SubDB.DefaultValueOffsets.Add(FComposableCameraPinKey{ 0, TEXT("SubConfig.Gain") }, 0);
	SubDB.WriteValue<float>(0, 42.f);
	SubNode->SetRuntimeDataBlock(&SubDB, 0);

	SubNode->RegisterInPlaceModifierOverride(SubConfigProp, TEXT("SubConfig"));
	// Corrupt stored FieldOffset and bump serial number before Initialize() (which calls AutoApplySubobjectPinValues).
	SubNode->InPlaceModifierPinOverrides[0].FieldOffset = 55555;
	SubNode->ModifierOverrideFieldOffsets.Reset();
	SubNode->ModifierOverrideFieldOffsets.Add(55555);
	++SubNodeClass->FieldPathSerialNumber;
	SubNode->Initialize(nullptr, nullptr);

	UTEST_TRUE("AutoApplySubobjectPinValues guard revalidated SubConfig real offset",
		SubNode->ModifierOverrideFieldOffsets.Contains(SubConfigRealOffset));
	UTEST_TRUE("SubConfig.Gain stayed 3.f (modifier override shielded from DataBlock 42.f)",
		FMath::IsNearlyEqual(SubNode->SubConfig->Gain, 3.f, 1e-4f));

	// Corrupt again and tick (exercises ResolveCachedSubobjectPins guard).
	SubNode->InPlaceModifierPinOverrides[0].FieldOffset = 44444;
	SubNode->ModifierOverrideFieldOffsets.Reset();
	SubNode->ModifierOverrideFieldOffsets.Add(44444);
	++SubNodeClass->FieldPathSerialNumber;
	FComposableCameraPose InPose;
	FComposableCameraPose OutPose;
	SubNode->TickNode(0.016f, InPose, OutPose);

	UTEST_TRUE("ResolveCachedSubobjectPins guard revalidated SubConfig real offset",
		SubNode->ModifierOverrideFieldOffsets.Contains(SubConfigRealOffset));
	UTEST_TRUE("SubConfig.Gain remained 3.f after TickNode",
		FMath::IsNearlyEqual(SubNode->SubConfig->Gain, 3.f, 1e-4f));
#endif

	return true;
}

// ============================================================================
// 5. [P1-2] UAsyncPlayCutsceneSequence default natural finish (bPauseAtEnd=false)
//    fires OnFinished (NOT OnCancelled) and suppresses implicit ViewTarget
//    hijack; bPauseAtEnd=true holds context until StopCutsceneSequence; external
//    SequencePlayer->Stop() fires OnCancelled and cleans up any rogue implicit
//    ViewTarget context.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7CutsceneNaturalFinishTest,
	"ComposableCameraSystem.Batch7.Core.AsyncPlayCutsceneNaturalFinishFiresOnFinishedNotCancelled",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7CutsceneNaturalFinishTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch7CoreTestsPrivate;

	FBatch7WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());
	UTEST_NOT_NULL("PC spawned", Scope.PC.Get());
	const UComposableCameraContextStack* Stack = Scope.PCM->GetContextStack();
	UTEST_NOT_NULL("ContextStack exists", Stack);

	// Establish foundational gameplay camera context.
	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams(),
		FOnCameraFinishConstructed(),
		TEXT("Gameplay"));
	UTEST_EQUAL("Base context stack depth is 1", Stack->GetStackDepth(), 1);

	ACameraActor* PreCutsceneCam = Scope.World->SpawnActor<ACameraActor>();
	ACameraActor* CutsceneCam = Scope.World->SpawnActor<ACameraActor>();
	UTEST_NOT_NULL("PreCutsceneCam spawned", PreCutsceneCam);
	UTEST_NOT_NULL("CutsceneCam spawned", CutsceneCam);

	// --- Sub-case A: Default bPauseAtEnd = false natural completion ---
	{
		Scope.PCM->APlayerCameraManager::SetViewTarget(PreCutsceneCam);
		TStrongObjectPtr<ULevelSequence> SeqA(CreateShortCutsceneSequence(Scope.World, CutsceneCam, TEXT("LS_Batch7NaturalA"), 10));
		FMovieSceneSequencePlaybackSettings SettingsA;
		SettingsA.bPauseAtEnd = false;

		TStrongObjectPtr<UAsyncPlayCutsceneSequence> ActionA(UAsyncPlayCutsceneSequence::Create(
			Scope.World, SeqA.Get(), TEXT("Cutscene"), nullptr, SettingsA));
		UTEST_NOT_NULL("Sub-case A: Action created", ActionA.Get());

		TStrongObjectPtr<UComposableCameraBatch7CutsceneEventCounter> CounterA(
			NewObject<UComposableCameraBatch7CutsceneEventCounter>(GetTransientPackage()));
		ActionA->OnFinished.AddDynamic(CounterA.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleFinished);
		ActionA->OnCancelled.AddDynamic(CounterA.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleCancelled);

		ActionA->Activate();
		ULevelSequencePlayer* PlayerA = FindSpawnedSequencePlayer(Scope.World);
		UTEST_NOT_NULL("Sub-case A: SpawnedPlayer found", PlayerA);
		UTEST_EQUAL("Sub-case A: Stack depth is 2 while playing", Stack->GetStackDepth(), 2);

		// Simulate CameraCut ViewTarget switch and bind restore proxy onto OnStop.
		Scope.PCM->SetViewTarget(CutsceneCam);
		TStrongObjectPtr<UComposableCameraBatch6CutsceneStopRestoreProxy> RestoreProxyA(
			NewObject<UComposableCameraBatch6CutsceneStopRestoreProxy>(GetTransientPackage()));
		RestoreProxyA->PCM = Scope.PCM;
		RestoreProxyA->RestoreViewTarget = PreCutsceneCam;
		PlayerA->OnStop.AddDynamic(RestoreProxyA.Get(), &UComposableCameraBatch6CutsceneStopRestoreProxy::HandleSequenceStop);

		// Advance deterministically past the 10-frame (0.33s) sequence duration.
		for (int32 Step = 0; Step < 8 && CounterA->FinishedCount == 0 && CounterA->CancelledCount == 0; ++Step)
		{
			PlayerA->Update(0.25f);
		}

		UTEST_EQUAL("Sub-case A: OnFinished fired exactly once on natural completion", CounterA->FinishedCount, 1);
		UTEST_EQUAL("Sub-case A: OnCancelled did NOT fire on natural completion", CounterA->CancelledCount, 0);
		UTEST_TRUE("Sub-case A: CleanUp ran Stop() and triggered suppressed pre-animated ViewTarget restore",
			RestoreProxyA->bRestoreCalled);
		UTEST_EQUAL("Sub-case A: Stack depth returned to 1 (no rogue implicit ViewTarget context)",
			Stack->GetStackDepth(), 1);
		UTEST_EQUAL("Sub-case A: Active context is Gameplay",
			Stack->GetActiveContextName(), FName(TEXT("Gameplay")));
	}

	// --- Sub-case B: bPauseAtEnd = true holds context until explicit StopCutsceneSequence ---
	{
		Scope.PCM->APlayerCameraManager::SetViewTarget(PreCutsceneCam);
		TStrongObjectPtr<ULevelSequence> SeqB(CreateShortCutsceneSequence(Scope.World, CutsceneCam, TEXT("LS_Batch7PauseEndB"), 10));
		FMovieSceneSequencePlaybackSettings SettingsB;
		SettingsB.bPauseAtEnd = true;

		TStrongObjectPtr<UAsyncPlayCutsceneSequence> ActionB(UAsyncPlayCutsceneSequence::Create(
			Scope.World, SeqB.Get(), TEXT("Cutscene"), nullptr, SettingsB));
		UTEST_NOT_NULL("Sub-case B: Action created", ActionB.Get());

		TStrongObjectPtr<UComposableCameraBatch7CutsceneEventCounter> CounterB(
			NewObject<UComposableCameraBatch7CutsceneEventCounter>(GetTransientPackage()));
		ActionB->OnFinished.AddDynamic(CounterB.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleFinished);
		ActionB->OnCancelled.AddDynamic(CounterB.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleCancelled);

		ActionB->Activate();
		ULevelSequencePlayer* PlayerB = FindSpawnedSequencePlayer(Scope.World);
		UTEST_NOT_NULL("Sub-case B: SpawnedPlayer found", PlayerB);

		for (int32 Step = 0; Step < 8 && CounterB->FinishedCount == 0 && CounterB->CancelledCount == 0; ++Step)
		{
			PlayerB->Update(0.25f);
		}

		UTEST_EQUAL("Sub-case B: OnFinished fired on natural end", CounterB->FinishedCount, 1);
		UTEST_EQUAL("Sub-case B: OnCancelled did NOT fire", CounterB->CancelledCount, 0);
		UTEST_EQUAL("Sub-case B: Cutscene context remains held while paused at end", Stack->GetStackDepth(), 2);

		ActionB->StopCutsceneSequence();
		UTEST_EQUAL("Sub-case B: OnCancelled still 0 after stopping paused-at-end cutscene", CounterB->CancelledCount, 0);
		UTEST_EQUAL("Sub-case B: Stack depth returned to 1 after StopCutsceneSequence", Stack->GetStackDepth(), 1);
	}

	// --- Sub-case C: External SequencePlayer->Stop() fires OnCancelled and cleans up spurious implicit context ---
	{
		Scope.PCM->APlayerCameraManager::SetViewTarget(PreCutsceneCam);
		TStrongObjectPtr<ULevelSequence> SeqC(CreateShortCutsceneSequence(Scope.World, CutsceneCam, TEXT("LS_Batch7ExtStopC"), 120));
		FMovieSceneSequencePlaybackSettings SettingsC;
		SettingsC.bPauseAtEnd = false;

		TStrongObjectPtr<UAsyncPlayCutsceneSequence> ActionC(UAsyncPlayCutsceneSequence::Create(
			Scope.World, SeqC.Get(), TEXT("Cutscene"), nullptr, SettingsC));
		UTEST_NOT_NULL("Sub-case C: Action created", ActionC.Get());

		TStrongObjectPtr<UComposableCameraBatch7CutsceneEventCounter> CounterC(
			NewObject<UComposableCameraBatch7CutsceneEventCounter>(GetTransientPackage()));
		ActionC->OnFinished.AddDynamic(CounterC.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleFinished);
		ActionC->OnCancelled.AddDynamic(CounterC.Get(), &UComposableCameraBatch7CutsceneEventCounter::HandleCancelled);

		ActionC->Activate();
		ULevelSequencePlayer* PlayerC = FindSpawnedSequencePlayer(Scope.World);
		UTEST_NOT_NULL("Sub-case C: SpawnedPlayer found", PlayerC);
		UTEST_EQUAL("Sub-case C: Stack depth is 2 while playing", Stack->GetStackDepth(), 2);

		// Simulate MovieScene StopInternal's exact ordering during an external Stop():
		// RestorePreAnimatedState() restores PreCutsceneCam (pushing a spurious
		// __CCS_Temporary_ImplicitViewTarget_* context if ExplicitViewTargetDirector is not
		// capturing it) BEFORE OnStop.Broadcast() invokes ActionC->OnSequenceStopped().
		Scope.PCM->ClearExplicitViewTargetDirector(Stack->GetActiveDirector());
		Scope.PCM->SetViewTarget(PreCutsceneCam);
		UTEST_EQUAL("Sub-case C: Simulated pre-animated restore pushed rogue implicit context (depth == 3)",
			Stack->GetStackDepth(), 3);
		UTEST_TRUE("Sub-case C: Top context before OnStop is rogue ImplicitViewTarget",
			Stack->GetActiveContextName().ToString().StartsWith(TEXT("__CCS_Temporary_ImplicitViewTarget_")));

		// External caller invokes SequencePlayer->Stop() directly (bypassing ActionC->StopCutsceneSequence()).
		PlayerC->Stop();

		UTEST_EQUAL("Sub-case C: OnCancelled fired once on external stop", CounterC->CancelledCount, 1);
		UTEST_EQUAL("Sub-case C: OnFinished did NOT fire on external stop", CounterC->FinishedCount, 0);
		UTEST_EQUAL("Sub-case C: Stack depth returned to 1 (rogue implicit ViewTarget context cleaned up)",
			Stack->GetStackDepth(), 1);
		UTEST_EQUAL("Sub-case C: Active context is Gameplay",
			Stack->GetActiveContextName(), FName(TEXT("Gameplay")));
		UTEST_FALSE("Sub-case C: Active context is not a rogue ImplicitViewTarget temporary context",
			Stack->GetActiveContextName().ToString().StartsWith(TEXT("__CCS_Temporary_ImplicitViewTarget_")));
	}

	return true;
}

// ============================================================================
// 6. [P1-3] Editing / pre-changing an unrelated UUserDefinedStruct preserves
//    CompiledLayout and EvaluationRevision on unaffected active evaluators,
//    while affected evaluators drop and cleanly restore via PostChange or
//    ResetState().
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch7UnrelatedUDSPreservesCompiledLayoutTest,
	"ComposableCameraSystem.Batch7.Core.UnrelatedUDSPreChangePreservesActiveEvaluatorCompiledLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch7UnrelatedUDSPreservesCompiledLayoutTest::RunTest(const FString& Parameters)
{
	using namespace ComposableCameraBatch7CoreTestsPrivate;

#if WITH_EDITOR
	FBatch7WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	TStrongObjectPtr<UUserDefinedStruct> StructA(CreateTransientPodUDS(TEXT("S_Batch7UnrelatedA")));
	TStrongObjectPtr<UUserDefinedStruct> StructB(CreateTransientPodUDS(TEXT("S_Batch7UnrelatedB")));
	UTEST_NOT_NULL("StructA created", StructA.Get());
	UTEST_NOT_NULL("StructB created", StructB.Get());

	// TypeAssetA references StructA via an InternalVariable.
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAssetA(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch7RefStructA")));
	UComposableCameraFieldOfViewNode* FovA = NewObject<UComposableCameraFieldOfViewNode>(TypeAssetA.Get());
	FovA->FieldOfView = 70.f;
	TypeAssetA->NodeTemplates = { FovA };
	TypeAssetA->NodePinOverrides.AddDefaulted();
	TypeAssetA->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	TypeAssetA->FullExecChain = { Exec0 };
	{
		FComposableCameraInternalVariable VarA;
		VarA.VariableGuid = FGuid::NewGuid();
		VarA.VariableName = TEXT("ConfigA");
		VarA.VariableType = EComposableCameraPinType::Struct;
		VarA.StructType = StructA.Get();
		TypeAssetA->InternalVariables.Add(VarA);
	}
	TypeAssetA->Build(false);

	// TypeAssetB references NO UserDefinedStruct: ScalarMath (50 + 35 = 85) -> FieldOfView.
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAssetB(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch7NoUdsB")));
	UComposableCameraScalarMathNode* MathB = NewObject<UComposableCameraScalarMathNode>(TypeAssetB.Get());
	MathB->Operation = EComposableCameraScalarOperation::Add;
	MathB->A = 50.f;
	MathB->B = 35.f;
	UComposableCameraFieldOfViewNode* FovB = NewObject<UComposableCameraFieldOfViewNode>(TypeAssetB.Get());
	FovB->FieldOfView = 90.f;

	TypeAssetB->NodeTemplates = { MathB, FovB };
	TypeAssetB->NodePinOverrides.SetNum(2);
	TypeAssetB->ExecutionOrder = { 0, 1 };
	FComposableCameraExecEntry Exec1;
	Exec1.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec1.CameraNodeIndex = 1;
	TypeAssetB->FullExecChain = { Exec0, Exec1 };
	{
		FComposableCameraPinConnection Link;
		Link.SourceNodeIndex = 0;
		Link.SourcePinName = GET_MEMBER_NAME_CHECKED(UComposableCameraScalarNodeBase, Result);
		Link.TargetNodeIndex = 1;
		Link.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraFieldOfViewNode, FieldOfView);
		TypeAssetB->PinConnections.Add(Link);
	}
	TypeAssetB->Build(false);

	TStrongObjectPtr<UComposableCameraInstance> CamInstA(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& EvalA = CamInstA->GetEvaluator();
	EvalA.BindContext(Scope.PCM, CamInstA.Get());
	EvalA.BuildFromTypeAsset(TypeAssetA.Get(), FComposableCameraParameterBlock{});

	TStrongObjectPtr<UComposableCameraInstance> CamInstB(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& EvalB = CamInstB->GetEvaluator();
	EvalB.BindContext(Scope.PCM, CamInstB.Get());
	EvalB.BuildFromTypeAsset(TypeAssetB.Get(), FComposableCameraParameterBlock{});

	UTEST_TRUE("EvalA has valid CompiledLayout", EvalA.CompiledLayout.IsValid());
	UTEST_TRUE("EvalB has valid CompiledLayout", EvalB.CompiledLayout.IsValid());

	const FComposableCameraCompiledLayout* OrigLayoutB = EvalB.CompiledLayout.Get();
	const uint32 OrigRevA = TypeAssetA->GetEvaluationRevision();
	const uint32 OrigRevB = TypeAssetB->GetEvaluationRevision();

	// 1. Editing unrelated StructA must NOT invalidate TypeAssetB or EvalB.
	TypeAssetB->InvalidateCompiledLayoutForStructChange(StructA.Get());
	const bool bEvalBAffected = EvalB.HandleUserDefinedStructPreChange(StructA.Get());

	UTEST_FALSE("EvalB HandleUserDefinedStructPreChange(StructA) returned false", bEvalBAffected);
	UTEST_EQUAL("EvalB CompiledLayout pointer untouched", EvalB.CompiledLayout.Get(), OrigLayoutB);
	UTEST_EQUAL("TypeAssetB EvaluationRevision untouched", TypeAssetB->GetEvaluationRevision(), OrigRevB);
	UTEST_FALSE("EvalB does not need CompiledLayout refresh", EvalB.bNeedsCompiledLayoutRefreshAfterStructChange);

	// EvalB still ticks its compiled ScalarMath -> FOV chain cleanly (50 + 35 = 85).
	CamInstB->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	const FComposableCameraPose PoseB = CamInstB->TickCamera(0.016f);
	UTEST_TRUE("EvalB compiled math + FOV chain still evaluates 85.f",
		FMath::IsNearlyEqual(PoseB.FieldOfView, 85.f, 1e-2f));

	// 2. Editing unrelated StructB also leaves TypeAssetA untouched.
	TypeAssetA->InvalidateCompiledLayoutForStructChange(StructB.Get());
	UTEST_EQUAL("TypeAssetA EvaluationRevision untouched for unrelated StructB",
		TypeAssetA->GetEvaluationRevision(), OrigRevA);
	UTEST_FALSE("EvalA HandleUserDefinedStructPreChange(StructB) returned false",
		EvalA.HandleUserDefinedStructPreChange(StructB.Get()));
	UTEST_TRUE("EvalA CompiledLayout preserved for unrelated StructB", EvalA.CompiledLayout.IsValid());

	// 3. Editing referenced StructA DOES invalidate TypeAssetA and EvalA, and PostChange restores it.
	TypeAssetA->InvalidateCompiledLayoutForStructChange(StructA.Get());
	UTEST_TRUE("TypeAssetA EvaluationRevision bumped for referenced StructA",
		TypeAssetA->GetEvaluationRevision() > OrigRevA);
	const bool bEvalAAffected = EvalA.HandleUserDefinedStructPreChange(StructA.Get());
	UTEST_TRUE("EvalA HandleUserDefinedStructPreChange(StructA) returned true", bEvalAAffected);
	UTEST_FALSE("EvalA CompiledLayout cleared for referenced StructA", EvalA.CompiledLayout.IsValid());
	UTEST_TRUE("EvalA flagged bNeedsCompiledLayoutRefreshAfterStructChange",
		EvalA.bNeedsCompiledLayoutRefreshAfterStructChange);

	EvalA.HandleUserDefinedStructPostChange(StructA.Get());
	UTEST_TRUE("EvalA CompiledLayout re-acquired on PostChange", EvalA.CompiledLayout.IsValid());
	UTEST_FALSE("EvalA refresh flag cleared on PostChange", EvalA.bNeedsCompiledLayoutRefreshAfterStructChange);

	// 4. Verify ResetState() also recovers CompiledLayout if called before HandleUserDefinedStructPostChange.
	TypeAssetA->InvalidateCompiledLayoutForStructChange(StructA.Get());
	UTEST_TRUE("Second PreChange on EvalA returned true", EvalA.HandleUserDefinedStructPreChange(StructA.Get()));
	UTEST_FALSE("EvalA CompiledLayout cleared before ResetState", EvalA.CompiledLayout.IsValid());

	EvalA.ResetState(FTransform::Identity);
	UTEST_TRUE("ResetState re-acquired EvalA CompiledLayout", EvalA.CompiledLayout.IsValid());
	UTEST_FALSE("ResetState cleared bNeedsCompiledLayoutRefreshAfterStructChange",
		EvalA.bNeedsCompiledLayoutRefreshAfterStructChange);
#endif

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
