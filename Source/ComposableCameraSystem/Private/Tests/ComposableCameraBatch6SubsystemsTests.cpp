// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "CineCameraComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraTraceTypes.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "LevelSequence/ComposableCameraLevelSequenceActor.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceDynamic.h"
#include "Materials/MaterialInterface.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraOcclusionFadeNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Nodes/ComposableCameraWaveShakeNode.h"
#include "Serialization/BufferArchive.h"
#include "Serialization/MemoryReader.h"
#include "StructUtils/StructView.h"
#include "Tests/ComposableCameraReviewLifecycleTestObjects.h"
#include "Tests/ComposableCameraTestObjects.h"
#include "UObject/GarbageCollection.h"
#include "UObject/GCObject.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

namespace
{
	struct FBatch6SubsystemsWorldScope
	{
		UWorld* World = nullptr;

		FBatch6SubsystemsWorldScope()
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			if (World)
			{
				GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
				World->InitializeActorsForPlay(FURL());
				World->BeginPlay();
			}
		}

		~FBatch6SubsystemsWorldScope()
		{
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};

	class FBatch6ReferenceCollector final : public FReferenceCollector
	{
	public:
		TSet<const UObject*> Collected;

		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
		virtual void HandleObjectReference(
			UObject*& InObject,
			const UObject* /*InReferencingObject*/,
			const FProperty* /*InReferencingProperty*/) override
		{
			if (InObject)
			{
				Collected.Add(InObject);
			}
		}
	};

	UComposableCameraTypeAsset* MakeBatch6FixedZTypeAsset(float FixedZ)
	{
		UComposableCameraTypeAsset* TypeAsset = NewObject<UComposableCameraTypeAsset>(GetTransientPackage());
		UComposableCameraBatch1SubobjectTestNode* Node =
			NewObject<UComposableCameraBatch1SubobjectTestNode>(TypeAsset);
		Node->OptionalOffsetZ = FixedZ;
		Node->bOverwritePosition = true;
		TypeAsset->NodeTemplates = { Node };
		TypeAsset->NodePinOverrides.AddDefaulted();
		TypeAsset->ExecutionOrder = { 0 };
		FComposableCameraExecEntry Entry;
		Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
		Entry.CameraNodeIndex = 0;
		TypeAsset->FullExecChain = { Entry };
#if WITH_EDITOR
		TypeAsset->Build(false);
#endif
		return TypeAsset;
	}
}

// ============================================================================
// 1. [P0 #1] Trace primitive deserialize rejects oversized FString & truncated Count
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6TraceDeserializeRejectsOversizedStringAndCountTest,
	"ComposableCameraSystem.Batch6.Subsystems.TraceDeserializeRejectsOversizedStringAndCount",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6TraceDeserializeRejectsOversizedStringAndCountTest::RunTest(const FString& /*Parameters*/)
{
	// Baseline: valid V2 payload with label round-trips cleanly.
	{
		TArray<FComposableCameraDebugPrimitive> ValidIn;
		ValidIn.Add(FComposableCameraDebugPrimitive::MakeSphere(
			FVector(10.0, 20.0, 30.0), 15.f, FColor::Cyan, 128, SDPG_World,
			/*bSolid=*/false, /*InSegments=*/12, /*InThickness=*/1.f, FName(TEXT("Batch6Label"))));

		TArray<uint8> Bytes;
		UTEST_TRUE("Valid trace primitive serializes", SerializeComposableCameraDebugPrimitives(ValidIn, Bytes));

		TArray<FComposableCameraDebugPrimitive> ValidOut;
		UTEST_TRUE("Valid trace primitive deserializes", DeserializeComposableCameraDebugPrimitives(Bytes, ValidOut));
		UTEST_EQUAL("Valid primitive count preserved", ValidOut.Num(), 1);
		UTEST_EQUAL("Valid label preserved", ValidOut[0].Label, FName(TEXT("Batch6Label")));
	}

	// Helper writing one ~160B V2 primitive payload with a crafted LabelString SaveNum.
	auto BuildCraftedLabelPayload = [](int32 CraftedSaveNum) -> TArray<uint8>
	{
		FBufferArchive Ar;
		uint8 Magic = 0xCC;
		uint8 Version = 2;
		int32 Count = 1;
		Ar << Magic << Version << Count;

		uint8 KindValue = static_cast<uint8>(EComposableCameraDebugPrimitiveKind::Sphere);
		FVector ZeroVec = FVector::ZeroVector;
		FRotator ZeroRot = FRotator::ZeroRotator;
		FColor White = FColor::White;
		float ZeroF = 0.f;
		uint8 Alpha = 255;
		uint8 DepthPriority = SDPG_World;

		Ar << KindValue << ZeroVec << ZeroVec << ZeroVec << ZeroVec << ZeroRot
		   << White << ZeroF << ZeroF << ZeroF << Alpha << DepthPriority;
		Ar << CraftedSaveNum;

		// Pad a few trailing bytes (~161B total) so minimum V2 primitive byte check passes
		// and FString deserialization itself hits ArMaxSerializeSize guard.
		uint8 Pad[12] = {};
		Ar.Serialize(Pad, sizeof(Pad));
		return MoveTemp(Ar);
	};

	// Oversized positive ANSI SaveNum = 0x7FFFFFFF must fail cleanly via ArMaxSerializeSize without OOM.
	{
		const TArray<uint8> OversizedPayload = BuildCraftedLabelPayload(0x7FFFFFFF);
		AddExpectedError(TEXT("String is too large"), EAutomationExpectedErrorFlags::Contains, 1, /*IsRegex=*/false);

		TArray<FComposableCameraDebugPrimitive> Out;
		UTEST_FALSE("Oversized positive LabelString SaveNum (0x7FFFFFFF) rejected",
			DeserializeComposableCameraDebugPrimitives(OversizedPayload, Out));
		UTEST_EQUAL("Output primitives empty after oversized string rejection", Out.Num(), 0);
	}

	// Oversized negative UTF-16 SaveNum = -0x7FFFFFFF must also fail cleanly without OOM.
	{
		const TArray<uint8> OversizedUtf16Payload = BuildCraftedLabelPayload(-0x7FFFFFFF);
		AddExpectedError(TEXT("String is too large"), EAutomationExpectedErrorFlags::Contains, 1, /*IsRegex=*/false);

		TArray<FComposableCameraDebugPrimitive> Out;
		UTEST_FALSE("Oversized negative UTF-16 LabelString SaveNum (-0x7FFFFFFF) rejected",
			DeserializeComposableCameraDebugPrimitives(OversizedUtf16Payload, Out));
		UTEST_EQUAL("Output primitives empty after oversized UTF-16 string rejection", Out.Num(), 0);
	}

	// Truncated V2 & V1 payloads claiming Count = 16384 must be rejected BEFORE OutPrimitives.Reserve(Count).
	for (uint8 StreamVer : { static_cast<uint8>(1), static_cast<uint8>(2) })
	{
		FBufferArchive TruncatedAr;
		uint8 Magic = 0xCC;
		uint8 Version = StreamVer;
		int32 Count = 16384;
		uint32 DummyTail = 0;
		TruncatedAr << Magic << Version << Count << DummyTail;

		TArray<FComposableCameraDebugPrimitive> Out;
		UTEST_FALSE("Truncated Count=16384 payload rejected cleanly",
			DeserializeComposableCameraDebugPrimitives(TruncatedAr, Out));
		UTEST_EQUAL("Output primitives empty after truncated Count rejection", Out.Num(), 0);
		UTEST_TRUE("OutPrimitives did not pre-reserve 16384 entries for truncated payload",
			Out.Max() < 16384);
	}

	return true;
}

// ============================================================================
// 2. [P1 #2] Mesh preview Serialize rejects oversized/truncated LayerPalette before allocate
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6MeshPreviewRejectsOversizedLayerPaletteTest,
	"ComposableCameraSystem.Batch6.Subsystems.MeshPreviewRejectsOversizedLayerPalette",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6MeshPreviewRejectsOversizedLayerPaletteTest::RunTest(const FString& /*Parameters*/)
{
	// Baseline: valid compact binary preview round-trips cleanly with manual PaletteCount loading.
	{
		FComposableCameraMeshSurfaceEditorPreview Source;
		Source.Version = 42;
		Source.CellSize = 25.0;
		Source.Bounds = FBox2D(FVector2D(-100.0, -50.0), FVector2D(100.0, 50.0));

		const FGuid CellLayerId = FGuid::NewGuid();
		const FGuid PatchLayerId = FGuid::NewGuid();
		FComposableCameraMeshPreviewCell& Cell = Source.Cells.AddDefaulted_GetRef();
		Cell.Position = FVector(10.0, 20.0, 30.0);
		Cell.Normal = FVector::UpVector;
		Cell.LayerId = CellLayerId;
		Cell.bFullCoverage = true;
		FComposableCameraMeshPreviewPatch& Patch = Cell.Patches.AddDefaulted_GetRef();
		Patch.LayerId = PatchLayerId;
		Patch.Normal = FVector::UpVector;
		Patch.Vertices = { FVector(0.0, 0.0, 0.0), FVector(10.0, 0.0, 0.0), FVector(0.0, 10.0, 0.0) };

		FBufferArchive Writer;
		UTEST_TRUE("Valid MeshSurfaceEditorPreview serializes", Source.Serialize(Writer));

		FMemoryReader Reader(Writer);
		FComposableCameraMeshSurfaceEditorPreview Loaded;
		UTEST_TRUE("Valid MeshSurfaceEditorPreview deserializes", Loaded.Serialize(Reader));
		UTEST_FALSE("Valid MeshSurfaceEditorPreview produces no archive error", Reader.IsError());
		UTEST_EQUAL("Round-trip Version matches", Loaded.Version, 42);
		UTEST_EQUAL("Round-trip cell count matches", Loaded.Cells.Num(), 1);
		UTEST_EQUAL("Round-trip Cell LayerId matches", Loaded.Cells[0].LayerId, CellLayerId);
		UTEST_EQUAL("Round-trip patch count matches", Loaded.Cells[0].Patches.Num(), 1);
		UTEST_EQUAL("Round-trip Patch LayerId matches", Loaded.Cells[0].Patches[0].LayerId, PatchLayerId);
	}

	auto BuildCraftedPreviewPayload = [](int32 CraftedPaletteCount) -> TArray<uint8>
	{
		FBufferArchive Ar;
		uint32 Magic = 0x43435350u; // 'CCSP'
		int32 StreamVersion = 1;
		int32 Version = 1;
		double CellSize = 10.0;
		FVector2D BoundsMin = FVector2D::ZeroVector;
		FVector2D BoundsMax = FVector2D::ZeroVector;
		uint8 BoundsValid = 0u;
		Ar << Magic << StreamVersion << Version << CellSize << BoundsMin << BoundsMax << BoundsValid;
		Ar << CraftedPaletteCount;
		return MoveTemp(Ar);
	};

	// Crafted PaletteCount = 0x7FFFFFFF must set Ar.IsError() cleanly before allocating LayerPalette.
	for (int32 BadPaletteCount : { 0x7FFFFFFF, 256, -1 })
	{
		const TArray<uint8> BadPayload = BuildCraftedPreviewPayload(BadPaletteCount);
		FMemoryReader Reader(BadPayload);

		FComposableCameraMeshSurfaceEditorPreview Preview;
		Preview.Cells.AddDefaulted(); // Ensure stale Cells are cleared on error.
		Preview.Serialize(Reader);

		UTEST_TRUE("Oversized/truncated/negative LayerPalette sets Ar.IsError()", Reader.IsError());
		UTEST_EQUAL("Preview Cells reset after LayerPalette validation failure", Preview.Cells.Num(), 0);
	}

	return true;
}

// ============================================================================
// 3. [P1 #3] LevelSequence reset applies current-frame values before OnInitialize & never pins Frame-0 AActor*
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6LevelSequenceResetAndNoFrame0PinTest,
	"ComposableCameraSystem.Batch6.Subsystems.LevelSequenceResetAppliesCurrentFrameBeforeInitAndNoFrame0Pin",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6LevelSequenceResetAndNoFrame0PinTest::RunTest(const FString& /*Parameters*/)
{
	FBatch6SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AComposableCameraLevelSequenceActor* LSActor =
		Scope.World->SpawnActor<AComposableCameraLevelSequenceActor>();
	AActor* Frame0Actor = Scope.World->SpawnActor<AActor>();
	AActor* Frame1Actor = Scope.World->SpawnActor<AActor>();
	UTEST_TRUE("LSActor and test actors spawned", LSActor && Frame0Actor && Frame1Actor);

	UComposableCameraLevelSequenceComponent* Output =
		LSActor->FindComponentByClass<UComposableCameraLevelSequenceComponent>();
	UTEST_NOT_NULL("LevelSequenceComponent exists", Output);
	Output->bCameraInstanceDriven = true;

	// Build TypeAsset: WaveShakeNode (reads LocationZ.PhaseOffsetDegrees inside OnInitialize!)
	// + Cycle5ObjectParamNode (reads SubjectActor).
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraWaveShakeNode* WaveNode =
		NewObject<UComposableCameraWaveShakeNode>(TypeAsset.Get());
	WaveNode->PlaySpace = EComposableCameraNoisePlaySpace::World;
	WaveNode->Waveform = EComposableCameraNoiseWaveform::Sine;
	WaveNode->LocationX.bEnabled = false;
	WaveNode->LocationY.bEnabled = false;
	WaveNode->LocationZ.bEnabled = true;
	WaveNode->LocationZ.Amplitude = 100.f;
	WaveNode->LocationZ.Frequency = 1.f;
	WaveNode->LocationZ.InitialPhase = EComposableCameraWaveInitialPhase::CustomDegrees;
	WaveNode->LocationZ.PhaseOffsetDegrees = 0.f;
	WaveNode->RotationPitch.bEnabled = false;
	WaveNode->RotationYaw.bEnabled = false;
	WaveNode->RotationRoll.bEnabled = false;
	WaveNode->FOV.bEnabled = false;

	UComposableCameraCycle5ObjectParamNode* SubjectNode =
		NewObject<UComposableCameraCycle5ObjectParamNode>(TypeAsset.Get());

	TypeAsset->NodeTemplates = { WaveNode, SubjectNode };
	TypeAsset->NodePinOverrides.SetNum(2);
	TypeAsset->ExecutionOrder = { 0, 1 };
	TypeAsset->FullExecChain = {
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 },
		FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 1 }
	};
	{
		FComposableCameraExposedParameter ShakeZParam;
		ShakeZParam.ParameterName = TEXT("ShakeZ");
		ShakeZParam.DisplayName = FText::FromString(TEXT("Shake Z"));
		ShakeZParam.PinType = EComposableCameraPinType::Struct;
		ShakeZParam.StructType = FComposableCameraWaveAxisConfig::StaticStruct();
		ShakeZParam.TargetNodeIndex = 0;
		ShakeZParam.TargetPinName = TEXT("LocationZ");
		TypeAsset->ExposedParameters.Add(ShakeZParam);

		FComposableCameraExposedParameter SubjectParam;
		SubjectParam.ParameterName = TEXT("SubjectActor");
		SubjectParam.DisplayName = FText::FromString(TEXT("Subject Actor"));
		SubjectParam.PinType = EComposableCameraPinType::Actor;
		SubjectParam.TargetNodeIndex = 1;
		SubjectParam.TargetPinName = TEXT("SubjectActor");
		TypeAsset->ExposedParameters.Add(SubjectParam);
	}
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstanceData> Values(
		NewObject<UComposableCameraInstanceData>(GetTransientPackage()));
	Values->InitializeFromType(TypeAsset.Get());

	// Frame 0: PhaseOffsetDegrees = 0 (sin(0) = 0), SubjectActor = Frame0Actor.
	FComposableCameraWaveAxisConfig Frame0Cfg = WaveNode->LocationZ;
	Frame0Cfg.PhaseOffsetDegrees = 0.f;
	UTEST_EQUAL("Set Frame-0 ShakeZ struct",
		Values->Camera.Parameters.SetValueStruct(TEXT("ShakeZ"), FConstStructView::Make(Frame0Cfg)),
		EPropertyBagResult::Success);
	UTEST_EQUAL("Set Frame-0 SubjectActor",
		Values->Camera.Parameters.SetValueObject(TEXT("SubjectActor"), Frame0Actor),
		EPropertyBagResult::Success);

	Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/false);
	UTEST_NOT_NULL("InternalEvaluator created", Output->GetInternalEvaluator());
	UTEST_TRUE("InternalEvaluator->SourceParameterBlock stays empty (never pins Frame-0)",
		Output->GetInternalEvaluator()->SourceParameterBlock.IsEmpty());
	UTEST_TRUE("Frame-0 WaveShake initializes at 0 deg (Z == 0)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Z, 0.0, 1e-2));
	UTEST_TRUE("Frame-0 SubjectActor active (Y == 333)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Y, 333.0, 1e-2));

	// Frame 1 with bReset = true: PhaseOffsetDegrees = 90 (sin(90) = 1 -> Z == 100), SubjectActor = Frame1Actor.
	FComposableCameraWaveAxisConfig Frame1Cfg = Frame0Cfg;
	Frame1Cfg.PhaseOffsetDegrees = 90.f;
	UTEST_EQUAL("Set Frame-1 ShakeZ struct",
		Values->Camera.Parameters.SetValueStruct(TEXT("ShakeZ"), FConstStructView::Make(Frame1Cfg)),
		EPropertyBagResult::Success);
	UTEST_EQUAL("Set Frame-1 SubjectActor",
		Values->Camera.Parameters.SetValueObject(TEXT("SubjectActor"), Frame1Actor),
		EPropertyBagResult::Success);

	Output->EvaluateCameraInstance(*Values.Get(), 0.f, /*bReset=*/true);
	UTEST_TRUE("Reset applies current-frame PhaseOffsetDegrees=90 BEFORE WaveShake::OnInitialize (Z == 100)",
		FMath::IsNearlyEqual(Output->OutputCineCameraComponent->GetComponentLocation().Z, 100.0, 1e-2));
	UTEST_TRUE("InternalEvaluator->SourceParameterBlock remains empty after reset",
		Output->GetInternalEvaluator()->SourceParameterBlock.IsEmpty());

	// Verify AddReferencedObjects no longer retains Frame0Actor once swapped to Frame1Actor.
	{
		FBatch6ReferenceCollector Collector;
		UComposableCameraLevelSequenceComponent::AddReferencedObjects(Output, Collector);
		UTEST_TRUE("ARO retains current Frame1Actor", Collector.Collected.Contains(Frame1Actor));
		UTEST_FALSE("ARO does NOT retain swapped-out Frame0Actor", Collector.Collected.Contains(Frame0Actor));
	}

	// Also verify SetSequencerPatchOverlay does not permanently pin Frame-0 AActor* in Overlay.Evaluator->SourceParameterBlock.
	{
		TStrongObjectPtr<UComposableCameraPatchTypeAsset> PatchAsset(
			NewObject<UComposableCameraPatchTypeAsset>(GetTransientPackage()));
		UComposableCameraCycle5ObjectParamNode* PatchNode =
			NewObject<UComposableCameraCycle5ObjectParamNode>(PatchAsset.Get());
		PatchAsset->NodeTemplates = { PatchNode };
		PatchAsset->NodePinOverrides.AddDefaulted();
		PatchAsset->ExecutionOrder = { 0 };
		PatchAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
		FComposableCameraExposedParameter PatchSubjectParam;
		PatchSubjectParam.ParameterName = TEXT("SubjectActor");
		PatchSubjectParam.PinType = EComposableCameraPinType::Actor;
		PatchSubjectParam.TargetNodeIndex = 0;
		PatchSubjectParam.TargetPinName = TEXT("SubjectActor");
		PatchAsset->ExposedParameters.Add(PatchSubjectParam);
#if WITH_EDITOR
		PatchAsset->Build(false);
#endif

		TStrongObjectPtr<UMovieSceneComposableCameraPatchSection> PatchSection(
			NewObject<UMovieSceneComposableCameraPatchSection>(GetTransientPackage()));
		PatchSection->PatchAsset = PatchAsset.Get();

		FComposableCameraParameterBlock PatchFrame0;
		PatchFrame0.SetActor(TEXT("SubjectActor"), Frame0Actor);
		Output->SetSequencerPatchOverlay(PatchSection.Get(), PatchFrame0, 1.f);

		FComposableCameraParameterBlock PatchFrame1;
		PatchFrame1.SetActor(TEXT("SubjectActor"), Frame1Actor);
		Output->SetSequencerPatchOverlay(PatchSection.Get(), PatchFrame1, 1.f);
		Output->FlushPendingSequencerPatchOverlays();

		FBatch6ReferenceCollector OverlayCollector;
		UComposableCameraLevelSequenceComponent::AddReferencedObjects(Output, OverlayCollector);
		UTEST_TRUE("Patch overlay ARO retains Frame1Actor", OverlayCollector.Collected.Contains(Frame1Actor));
		UTEST_FALSE("Patch overlay ARO does NOT permanently pin Frame0Actor",
			OverlayCollector.Collected.Contains(Frame0Actor));
	}

#if WITH_EDITOR
	// Verify HandleUserDefinedStructPreChange cleanly tears down matching internal evaluator.
	Output->HandleUserDefinedStructPreChange(FComposableCameraWaveAxisConfig::StaticStruct());
	UTEST_NULL("HandleUserDefinedStructPreChange releases matching InternalEvaluator",
		Output->GetInternalEvaluator());
#endif

	Output->ReleaseCameraInstance();
	return true;
}

// ============================================================================
// 4. [P1 #4] SubGraph delegate forwarding works and validates signatures strictly
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6SubGraphDelegateForwardingValidatesSignatureTest,
	"ComposableCameraSystem.Batch6.Subsystems.SubGraphDelegateForwardingValidatesSignature",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6SubGraphDelegateForwardingValidatesSignatureTest::RunTest(const FString& /*Parameters*/)
{
	FBatch6SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AComposableCameraReviewLifecycleController* ValidController =
		Scope.World->SpawnActor<AComposableCameraReviewLifecycleController>();
	AComposableCameraMeshBindingTestController* MismatchedController =
		Scope.World->SpawnActor<AComposableCameraMeshBindingTestController>();
	AComposableCameraPlayerCameraManager* PCM =
		Scope.World->SpawnActor<AComposableCameraPlayerCameraManager>();
	UTEST_TRUE("Controllers and PCM spawned", ValidController && MismatchedController && PCM);

	if (!ValidController->HasActorBegunPlay()) ValidController->DispatchBeginPlay();
	if (!PCM->HasActorBegunPlay()) PCM->DispatchBeginPlay();
	ValidController->PlayerCameraManager = PCM;
	PCM->InitializeFor(ValidController);
	ON_SCOPE_EXIT
	{
		if (ValidController)
		{
			ValidController->PlayerCameraManager = nullptr;
		}
	};

	// Child cameras for MixingCameraNode: CamA at Z=100, CamB at Z=300.
	TStrongObjectPtr<UComposableCameraTypeAsset> CamAssetA(MakeBatch6FixedZTypeAsset(100.f));
	TStrongObjectPtr<UComposableCameraTypeAsset> CamAssetB(MakeBatch6FixedZTypeAsset(300.f));

	const FDelegateProperty* WeightsProp = CastField<FDelegateProperty>(
		UComposableCameraMixingCameraNode::StaticClass()->FindPropertyByName(TEXT("OnReceiveMixingCameraWeights")));
	UTEST_TRUE("MixingCameraNode delegate property and signature exist",
		WeightsProp && WeightsProp->SignatureFunction);

	// ChildSubGraph containing MixingCameraNode with exposed delegate parameter "MixWeights".
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildSubGraph(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraMixingCameraNode* MixNode =
		NewObject<UComposableCameraMixingCameraNode>(ChildSubGraph.Get());
	MixNode->MixMode = EComposableCameraMixingCameraMode::PositionOnly;
	MixNode->WeightNormalizationMethod = EComposableCameraMixingCameraWeightNormalizationMethod::L1;
	{
		FComposableCameraMixingCameraNodeCameraDefinition DefA;
		DefA.CameraTypeAsset = CamAssetA.Get();
		DefA.ActivationParams.bPreserveCameraPose = false;
		FComposableCameraMixingCameraNodeCameraDefinition DefB;
		DefB.CameraTypeAsset = CamAssetB.Get();
		DefB.ActivationParams.bPreserveCameraPose = false;
		MixNode->Cameras = { DefA, DefB };
	}
	ChildSubGraph->NodeTemplates = { MixNode };
	ChildSubGraph->NodePinOverrides.AddDefaulted();
	ChildSubGraph->ExecutionOrder = { 0 };
	ChildSubGraph->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	{
		FComposableCameraExposedParameter ChildDelParam;
		ChildDelParam.ParameterName = TEXT("MixWeights");
		ChildDelParam.PinType = EComposableCameraPinType::Delegate;
		ChildDelParam.SignatureFunction = WeightsProp->SignatureFunction;
		ChildDelParam.TargetNodeIndex = 0;
		ChildDelParam.TargetPinName = TEXT("OnReceiveMixingCameraWeights");
		ChildSubGraph->ExposedParameters.Add(ChildDelParam);
	}
#if WITH_EDITOR
	ChildSubGraph->Build(false);
#endif

	// ParentAsset wrapping ChildSubGraph via SubGraphNode and re-exposing "MixWeights" as "ParentMixWeights".
	// Leave ParentDelParam.SignatureFunction == nullptr first to verify GatherAllPinDeclarations fallback too!
	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	UComposableCameraSubGraphNode* SubNode =
		NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubNode->SubGraphAsset = ChildSubGraph.Get();
	ParentAsset->NodeTemplates = { SubNode };
	ParentAsset->NodePinOverrides.AddDefaulted();
	ParentAsset->ExecutionOrder = { 0 };
	ParentAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
	{
		FComposableCameraExposedParameter ParentDelParam;
		ParentDelParam.ParameterName = TEXT("ParentMixWeights");
		ParentDelParam.PinType = EComposableCameraPinType::Delegate;
		ParentDelParam.SignatureFunction = nullptr; // Forces dynamic GatherAllPinDeclarations lookup!
		ParentDelParam.TargetNodeIndex = 0;
		ParentDelParam.TargetPinName = TEXT("MixWeights");
		ParentAsset->ExposedParameters.Add(ParentDelParam);
	}
#if WITH_EDITOR
	ParentAsset->Build(false);
#endif

	// Case A: Valid delegate (TArray<float>()) forwards through SubGraphNode and executes in MixingCameraNode.
	{
		FScriptDelegate ValidDel;
		ValidDel.BindUFunction(
			ValidController,
			GET_FUNCTION_NAME_CHECKED(AComposableCameraReviewLifecycleController, ProvideWeights));

		FComposableCameraParameterBlock Params;
		Params.SetDelegate(TEXT("ParentMixWeights"), ValidDel);

		FComposableCameraEvaluator Eval;
		Eval.BindContext(PCM, ValidController);
		Eval.BuildFromTypeAsset(ParentAsset.Get(), Params);
		Eval.BeginPlayEvaluator();
		ON_SCOPE_EXIT
		{
			Eval.StopEvaluation();
			Eval.TeardownNodes();
		};

		UTEST_TRUE("Valid delegate bound on Parent DataBlock dynamic SubGraph pin",
			Eval.OwnedRuntimeDataBlock
			&& Eval.OwnedRuntimeDataBlock->DelegateBindings.Contains(FComposableCameraPinKey{ 0, TEXT("MixWeights") }));

		const FComposableCameraPose Pose = Eval.TickEvaluator(0.016f);
		// ProvideWeights returns {1.f, 1.f} -> 50/50 mix of Z=100 and Z=300 => Z=200.
		UTEST_TRUE("Valid delegate executed inside SubGraph child MixingCameraNode (Z == 200)",
			FMath::IsNearlyEqual(Pose.Position.Z, 200.0, 1e-2));

		// Also verify ResetState preserves validated delegate forwarding cleanly.
		Eval.ResetState(FTransform::Identity);
		Eval.BeginPlayEvaluator();
		const FComposableCameraPose ResetPose = Eval.TickEvaluator(0.016f);
		UTEST_TRUE("Valid delegate still executes after ResetState (Z == 200)",
			FMath::IsNearlyEqual(ResetPose.Position.Z, 200.0, 1e-2));
	}

	// Case B: Mismatched signature delegate (void()) is rejected cleanly and NEVER bypasses into ChildDB.
	{
		// Populate explicit Param.SignatureFunction on Parent too to cover both lookup branches.
		ParentAsset->ExposedParameters[0].SignatureFunction = WeightsProp->SignatureFunction;

		FScriptDelegate BadDel;
		BadDel.BindUFunction(
			MismatchedController,
			GET_FUNCTION_NAME_CHECKED(AComposableCameraMeshBindingTestController, NotifyMeshAction));

		FComposableCameraParameterBlock BadParams;
		BadParams.SetDelegate(TEXT("ParentMixWeights"), BadDel);

		FComposableCameraEvaluator BadEval;
		BadEval.BindContext(PCM, ValidController);
		BadEval.BuildFromTypeAsset(ParentAsset.Get(), BadParams);
		BadEval.BeginPlayEvaluator();
		ON_SCOPE_EXIT
		{
			BadEval.StopEvaluation();
			BadEval.TeardownNodes();
		};

		UTEST_FALSE("Mismatched signature delegate rejected on Parent DataBlock",
			BadEval.OwnedRuntimeDataBlock
			&& BadEval.OwnedRuntimeDataBlock->DelegateBindings.Contains(FComposableCameraPinKey{ 0, TEXT("MixWeights") }));
		UTEST_EQUAL("Mismatched delegate function never invoked", MismatchedController->CallbackCount, 0);

		// Subcase B2: Directly inject a mismatched delegate into ParentDB before SubGraphNode::OnInitialize
		// (which runs RebuildTransferOps) to prove RebuildTransferOps never bypasses ChildAsset validation!
		BadEval.ResetState(
			FTransform::Identity,
			nullptr,
			[&BadDel](FComposableCameraEvaluator& E)
			{
				if (E.OwnedRuntimeDataBlock)
				{
					E.OwnedRuntimeDataBlock->DelegateBindings.Add(
						FComposableCameraPinKey{ 0, TEXT("MixWeights") },
						BadDel);
				}
			});
		BadEval.BeginPlayEvaluator();

		// MixingCameraNode logs an Error because no valid weight delegate is bound (0 weights vs 2 cameras).
		AddExpectedError(TEXT("The number of weights"), EAutomationExpectedErrorFlags::Contains, 1, /*IsRegex=*/false);
		const FComposableCameraPose BadPose = BadEval.TickEvaluator(0.016f);

		UTEST_EQUAL("Mismatched delegate was NOT bypassed into ChildDB->DelegateBindings or executed",
			MismatchedController->CallbackCount, 0);
		UTEST_FALSE("MixingCameraNode did not blend with a rejected delegate",
			FMath::IsNearlyEqual(BadPose.Position.Z, 200.0, 1.0));
	}

	return true;
}

// ============================================================================
// 5. [P1 #5] OcclusionFade GarbageCollectComplete restores material on standalone GC
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch6OcclusionFadeGarbageCollectCompleteRestoresMaterialTest,
	"ComposableCameraSystem.Batch6.Subsystems.OcclusionFadeGarbageCollectCompleteRestoresMaterial",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch6OcclusionFadeGarbageCollectCompleteRestoresMaterialTest::RunTest(const FString& /*Parameters*/)
{
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UMaterialInterface* BaseMat = UMaterial::GetDefaultMaterial(MD_Surface);
	TStrongObjectPtr<UMaterialInterface> FadeMatHolder(LoadObject<UMaterialInterface>(
		nullptr, TEXT("/Engine/BasicShapes/BasicShapeMaterial.BasicShapeMaterial")));
	if (!FadeMatHolder.IsValid() || FadeMatHolder.Get() == BaseMat)
	{
		FadeMatHolder.Reset(UMaterialInstanceDynamic::Create(BaseMat, GetTransientPackage()));
	}
	UMaterialInterface* FadeMat = FadeMatHolder.Get();
	UTEST_TRUE("Engine basic cube mesh and distinct materials loaded",
		CubeMesh && BaseMat && FadeMat && FadeMat != BaseMat);

	FBatch6SubsystemsWorldScope Scope;
	UTEST_NOT_NULL("Game world created", Scope.World);

	AStaticMeshActor* PropActor = Scope.World->SpawnActor<AStaticMeshActor>();
	UTEST_NOT_NULL("PropActor spawned", PropActor);
	UStaticMeshComponent* MeshComp = PropActor->GetStaticMeshComponent();
	UTEST_NOT_NULL("MeshComp exists", MeshComp);
	MeshComp->SetMobility(EComponentMobility::Movable);
	MeshComp->SetStaticMesh(CubeMesh);
	MeshComp->SetMaterial(0, BaseMat);
	MeshComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	MeshComp->SetCollisionObjectType(ECC_WorldDynamic);
	MeshComp->SetCollisionResponseToAllChannels(ECR_Block);
	MeshComp->UpdateBounds();
	PropActor->SetActorLocation(FVector(20.0, 0.0, 0.0));

	auto MakeStandaloneFadeNode = [&]() -> UComposableCameraOcclusionFadeNode*
	{
		// Outer is Scope.World (which stays alive across GC!) to verify standalone FOcclusionFadeNodeEvaluator
		// anchors on GetNodeTemplate() (the node itself), NOT GetEvaluationContextOwner() (Scope.World).
		UComposableCameraOcclusionFadeNode* Node =
			NewObject<UComposableCameraOcclusionFadeNode>(Scope.World);
		Node->OcclusionMaterial = FadeMat;
		Node->bFadeOccluders = false;
		Node->bFadeNearbyActors = true;
		Node->ProximityRadius = 150.f;
		Node->ProximityActorClass = AStaticMeshActor::StaticClass();
		return Node;
	};

	FComposableCameraPose CamPose;
	CamPose.Position = FVector::ZeroVector;

	// Part A: Standalone TickNode() (FOcclusionFadeNodeEvaluator path) + incremental GC purge
	// restores original BaseMat even though Scope.World (node Outer) remains alive.
	{
		UComposableCameraOcclusionFadeNode* FadeNode = MakeStandaloneFadeNode();
		FComposableCameraPose OutPose = CamPose;
		FadeNode->TickNode(0.016f, CamPose, OutPose);

		UMaterialInterface* FadedMat = MeshComp->GetMaterial(0);
		UMaterialInstanceDynamic* FadedMID = Cast<UMaterialInstanceDynamic>(FadedMat);
		UTEST_TRUE("Standalone OcclusionFadeNode::TickNode installs fade override",
			FadedMat == FadeMat || (FadedMID && FadedMID->Parent == FadeMat));

		TWeakObjectPtr<UComposableCameraOcclusionFadeNode> WeakNode(FadeNode);
		FadeNode->MarkAsGarbage();
		FadeNode = nullptr;

		// Run incremental GC (bPerformFullPurge = false) followed by IncrementalPurgeGarbage to completion
		// so GarbageCollectComplete fires at purge completion.
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge=*/false);
		while (IsIncrementalPurgePending())
		{
			IncrementalPurgeGarbage(/*bUseTimeLimit=*/true, /*TimeLimit=*/1.0);
		}

		UTEST_FALSE("Standalone OcclusionFadeNode destroyed by GC", WeakNode.IsValid());
		UTEST_TRUE("Original BaseMat restored after incremental GC completes",
			MeshComp->GetMaterial(0) == BaseMat);
	}

	// Part B: Explicitly verify BeginDestroy() unregisters standalone evaluator without mutating render state,
	// and FCoreUObjectDelegates::GarbageCollectComplete triggers PruneInvalidOwners() to restore BaseMat.
	{
		UComposableCameraOcclusionFadeNode* FadeNode2 = MakeStandaloneFadeNode();
		FComposableCameraPose OutPose = CamPose;
		FadeNode2->TickNode(0.016f, CamPose, OutPose);

		UMaterialInterface* FadedMat = MeshComp->GetMaterial(0);
		UMaterialInstanceDynamic* FadedMID = Cast<UMaterialInstanceDynamic>(FadedMat);
		UTEST_TRUE("Second standalone OcclusionFadeNode installs fade override",
			FadedMat == FadeMat || (FadedMID && FadedMID->Parent == FadeMat));

		// Simulate incremental-purge BeginDestroy occurring after PostGarbageCollect already ran.
		FadeNode2->ConditionalBeginDestroy();
		UTEST_TRUE("BeginDestroy does not mutate render state directly",
			MeshComp->GetMaterial(0) != BaseMat);

		// GarbageCollectComplete must trigger PruneInvalidOwners() and restore BaseMat.
		FCoreUObjectDelegates::GarbageCollectComplete.Broadcast();
		UTEST_TRUE("GarbageCollectComplete triggers PruneInvalidOwners() and restores BaseMat",
			MeshComp->GetMaterial(0) == BaseMat);

		FadeNode2->MarkAsGarbage();
		FadeNode2 = nullptr;
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	}

	// Part C: the displaced material may be a transient MID with no other owner.
	{
		TWeakObjectPtr<UMaterialInstanceDynamic> Original = UMaterialInstanceDynamic::Create(BaseMat, GetTransientPackage());
		MeshComp->SetMaterial(0, Original.Get());
		UComposableCameraOcclusionFadeNode* FadeNode = MakeStandaloneFadeNode();
		FComposableCameraPose OutPose = CamPose;
		FadeNode->TickNode(0.016f, CamPose, OutPose);
		const UMaterialInstanceDynamic* Installed = Cast<UMaterialInstanceDynamic>(MeshComp->GetMaterial(0));
		UTEST_TRUE("Fade swaps out the original MID and does not parent to it",
			Installed && Installed != Original.Get() && Installed->Parent != Original.Get());

		FadeNode->MarkAsGarbage();
		FString Referencer;
		const bool bHeldForRestore = FGCObject::GGCObjectReferencer->GetReferencerName(Original.Get(), Referencer)
			&& Referencer == TEXT("ComposableCameraOcclusionMaterialOwnership");
		TestTrue(TEXT("The registry reports the original MID even after losing its last owner"), bHeldForRestore);
		// On regression keep the test safe while the post-GC callback restores the material.
		TStrongObjectPtr<UMaterialInstanceDynamic> FailurePin(bHeldForRestore ? nullptr : Original.Get());
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge=*/true);
		UTEST_TRUE("The same live MID is restored after full GC",
			Original.IsValid() && MeshComp->GetMaterial(0) == Original.Get());
		MeshComp->SetMaterial(0, BaseMat);
		FailurePin.Reset();
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, /*bPerformFullPurge=*/true);
		UTEST_FALSE("The registry releases the displaced MID after restoration", Original.IsValid());
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
