// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Core/ComposableCameraTypeAssetInstantiator.h"
#include "Curves/CurveFloat.h"
#include "Curves/CurveVector.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editors/ComposableCameraLiveEditSession.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraTwoPointMoveNode.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/PropertyBag.h"
#include "StructUtils/StructView.h"
#include "StructUtils/UserDefinedStruct.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	struct FBatch8EditorWorldScope final : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch8EditorWorldScope(EWorldType::Type WorldType = EWorldType::Game)
		{
			UComposableCameraProjectSettings* Settings = GetMutableDefault<UComposableCameraProjectSettings>();
			OriginalContextNames = Settings->ContextNames;
			Settings->ContextNames = { FName(TEXT("Gameplay")), FName(TEXT("Cutscene")) };

			World = UWorld::CreateWorld(WorldType, false);
			if (World && GEngine)
			{
				FWorldContext& WorldContext = GEngine->CreateNewWorldContext(WorldType);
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
		}

		virtual ~FBatch8EditorWorldScope() override
		{
			if (PC)
			{
				PC->PlayerCameraManager = nullptr;
			}
			if (World)
			{
				if (GEngine)
				{
					GEngine->DestroyWorldContext(World);
				}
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
			return TEXT("FBatch8EditorWorldScope");
		}
	};

	const FFloatProperty* FindSingleFloatPropertyOnStruct(const UStruct* Struct)
	{
		if (!Struct)
		{
			return nullptr;
		}
		const FFloatProperty* Found = nullptr;
		for (TFieldIterator<FFloatProperty> It(Struct); It; ++It)
		{
			if (Found)
			{
				return nullptr;
			}
			Found = *It;
		}
		return Found;
	}
}

// ============================================================================
// [Cycle-8 P1] Nested UDS edit drives PostChange refresh via
// UE::StructUtils::Delegates::OnUserDefinedStructReinstanced (after
// FStructUtilsEditorModule restores FInstancedPropertyBag / FInstancedStruct)
// AND refreshes standalone UComposableCameraCameraNodeBase child evaluators.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8NestedUDSInitialValueAndStandaloneNodeTest,
	"ComposableCameraSystem.Batch8.Editor.NestedUDSEditPreservesInitialValueBagAndRefreshesStandaloneMixingNode",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8NestedUDSInitialValueAndStandaloneNodeTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEngine || (GEditor && GEditor->IsTransactionActive()))
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	const FEdGraphPinType FloatPinType(
		UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Float, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());
	const FEdGraphPinType DoublePinType(
		UEdGraphSchema_K2::PC_Real, UEdGraphSchema_K2::PC_Double, nullptr, EPinContainerType::None, false, FEdGraphTerminalType());

	// Dedicated transient packages (/Temp/...) are required so UE's UDS compiler
	// treats OuterUDS as a valid dependent struct during nested InnerUDS edits.
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* InnerPkg = CreatePackage(*(TEXT("/Temp/Batch8NestedUDSInner_") + Suffix));
	UPackage* OuterPkg = CreatePackage(*(TEXT("/Temp/Batch8NestedUDSOuter_") + Suffix));
	UTEST_NOT_NULL("Dedicated Inner UDS package created", InnerPkg);
	UTEST_NOT_NULL("Dedicated Outer UDS package created", OuterPkg);
	InnerPkg->SetFlags(RF_Transient);
	OuterPkg->SetFlags(RF_Transient);

	TStrongObjectPtr<UUserDefinedStruct> InnerUDS(
		FStructureEditorUtils::CreateUserDefinedStruct(InnerPkg, FName(*(TEXT("S_Batch8Inner_") + Suffix)), RF_Transient));
	TStrongObjectPtr<UUserDefinedStruct> OuterUDS(
		FStructureEditorUtils::CreateUserDefinedStruct(OuterPkg, FName(*(TEXT("S_Batch8Outer_") + Suffix)), RF_Transient));
	UTEST_NOT_NULL("InnerUDS created", InnerUDS.Get());
	UTEST_NOT_NULL("OuterUDS created", OuterUDS.Get());

	UTEST_TRUE("Add float variable to InnerUDS", FStructureEditorUtils::AddVariable(InnerUDS.Get(), FloatPinType));

	const FEdGraphPinType InnerStructPinType(
		UEdGraphSchema_K2::PC_Struct, NAME_None, InnerUDS.Get(), EPinContainerType::None, false, FEdGraphTerminalType());
	UTEST_TRUE("Add InnerUDS member to OuterUDS", FStructureEditorUtils::AddVariable(OuterUDS.Get(), InnerStructPinType));
	UTEST_TRUE("Add scalar float member to OuterUDS", FStructureEditorUtils::AddVariable(OuterUDS.Get(), FloatPinType));

	constexpr float AuthoredSeedValue = 42.0f;

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UComposableCameraFieldOfViewNode* FovNode =
		NewObject<UComposableCameraFieldOfViewNode>(TypeAsset.Get(), NAME_None, RF_Transient);
	FovNode->FieldOfView = 68.f;
	TypeAsset->NodeTemplates.Add(FovNode);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);

	FComposableCameraInternalVariable& OuterVar = TypeAsset->InternalVariables.AddDefaulted_GetRef();
	OuterVar.VariableGuid = FGuid::NewGuid();
	OuterVar.VariableName = TEXT("NestedOuterVar");
	OuterVar.VariableType = EComposableCameraPinType::Struct;
	OuterVar.StructType = OuterUDS.Get();
	OuterVar.InitialValueBag.AddProperty(
		FComposableCameraInternalVariable::InitialValuePropertyName,
		EPropertyBagPropertyType::Struct,
		OuterUDS.Get(),
		/*bOverwrite=*/true);
	UTEST_TRUE("OuterVar InitialValueBag matches OuterUDS before edit", OuterVar.HasTypedInitialValue());

	// Seed OuterUDS scalar field to 42.0f directly in InitialValueBag (no stack FInstancedStruct held across edit).
	{
		const TValueOrError<FStructView, EPropertyBagResult> BagStructRes =
			OuterVar.InitialValueBag.GetValueStruct(
				FComposableCameraInternalVariable::InitialValuePropertyName, OuterUDS.Get());
		UTEST_TRUE("InitialValueBag exposes OuterUDS FStructView", BagStructRes.HasValue());
		const FStructView OuterView = BagStructRes.GetValue();
		UTEST_TRUE("OuterView valid before edit", OuterView.IsValid() && OuterView.GetScriptStruct() == OuterUDS.Get());
		const FFloatProperty* OuterFloatProp = FindSingleFloatPropertyOnStruct(OuterUDS.Get());
		UTEST_NOT_NULL("OuterUDS scalar float property found before edit", OuterFloatProp);
		OuterFloatProp->SetPropertyValue_InContainer(OuterView.GetMemory(), AuthoredSeedValue);
	}

	FBatch8EditorWorldScope WorldScope(EWorldType::Game);
	UTEST_NOT_NULL("Transient world created", WorldScope.World.Get());
	UTEST_NOT_NULL("Transient PCM spawned", WorldScope.PCM.Get());

	TStrongObjectPtr<UComposableCameraInstance> LiveCamera(
		NewObject<UComposableCameraInstance>(WorldScope.World));
	UE::ComposableCameras::ConstructCameraFromTypeAsset(
		LiveCamera.Get(), TypeAsset.Get(), FComposableCameraParameterBlock());

	TStrongObjectPtr<UComposableCameraMixingCameraNode> StandaloneMixingNode(
		NewObject<UComposableCameraMixingCameraNode>(WorldScope.World));
	FComposableCameraMixingCameraNodeCameraDefinition MixDef;
	MixDef.CameraTypeAsset = TypeAsset.Get();
	StandaloneMixingNode->Cameras.Add(MixDef);
	StandaloneMixingNode->Initialize(nullptr, WorldScope.PCM);

	ON_SCOPE_EXIT
	{
		if (StandaloneMixingNode.IsValid())
		{
			StandaloneMixingNode->OnTeardown();
		}
		if (LiveCamera.IsValid())
		{
			LiveCamera->Retire();
		}
	};

	TWeakPtr<const FComposableCameraCompiledLayout> WeakLayoutBefore;
	{
		const TSharedRef<const FComposableCameraCompiledLayout> LayoutBefore = TypeAsset->GetCompiledLayout();
		WeakLayoutBefore = LayoutBefore;
		// Shared by: local LayoutBefore + TypeAsset->CachedCompiledLayout + LiveCamera + StandaloneMixingNode's child evaluator.
		UTEST_EQUAL("LayoutBefore shared by TypeAsset, LiveCamera, and standalone MixingNode child evaluator",
			LayoutBefore.GetSharedReferenceCount(), 4);

		const FFloatProperty* OuterFloatPropBefore = FindSingleFloatPropertyOnStruct(OuterUDS.Get());
		UTEST_NOT_NULL("OuterUDS float property found before nested edit", OuterFloatPropBefore);
		const int32* LiveOffBefore = LiveCamera->GetEvaluator().OwnedRuntimeDataBlock->InternalVariableOffsets.Find(TEXT("NestedOuterVar"));
		UTEST_NOT_NULL("LiveCamera has NestedOuterVar offset before edit", LiveOffBefore);
		const FInstancedStruct* LiveSlotBefore =
			LiveCamera->GetEvaluator().OwnedRuntimeDataBlock->TryGetStructSlot(*LiveOffBefore, OuterUDS.Get());
		UTEST_NOT_NULL("LiveCamera has OuterUDS struct slot before edit", LiveSlotBefore);
		UTEST_TRUE("LiveCamera seeded with 42.0f before nested edit",
			FMath::IsNearlyEqual(OuterFloatPropBefore->GetPropertyValue_InContainer(LiveSlotBefore->GetMemory()), AuthoredSeedValue, 1e-3f));
	}
	UTEST_TRUE("Precondition: WeakLayoutBefore alive before edit", WeakLayoutBefore.IsValid());

	// UPropertyBag owns an FStructProperty referencing OuterUDS, which logs this expected engine diagnostic
	// inside ReplaceStructWithTempDuplicate during nested UDS recompilation.
	AddExpectedError(
		TEXT("ReplaceStructWithTempDuplicate unknown owner"),
		EAutomationExpectedErrorFlags::Contains,
		/*Occurrences=*/-1,
		/*IsRegex=*/false);

	const int32 InnerSizeBefore = InnerUDS->GetStructureSize();
	const int32 OuterSizeBefore = OuterUDS->GetStructureSize();
	UTEST_TRUE("Add double variable to InnerUDS in-place (triggers nested Inner -> Outer recompile)",
		FStructureEditorUtils::AddVariable(InnerUDS.Get(), DoublePinType));
	UTEST_TRUE("InnerUDS layout grew in-place", InnerUDS->GetStructureSize() > InnerSizeBefore);
	UTEST_TRUE("OuterUDS layout grew in-place from nested InnerUDS edit", OuterUDS->GetStructureSize() > OuterSizeBefore);

	UTEST_FALSE("Old CompiledLayout released by TypeAsset, LiveCamera, and standalone MixingNode during PreChange",
		WeakLayoutBefore.IsValid());
	UTEST_TRUE("OuterVar InitialValueBag restored to OuterUDS after nested edit",
		TypeAsset->InternalVariables[0].HasTypedInitialValue());

	{
		const FFloatProperty* OuterFloatPropAfter = FindSingleFloatPropertyOnStruct(OuterUDS.Get());
		UTEST_NOT_NULL("OuterUDS scalar float property found after nested edit", OuterFloatPropAfter);

		// (a) Verify TypeAsset->GetCompiledLayout() preserved the authored 42.0f seed (NOT zeroed).
		const TSharedRef<const FComposableCameraCompiledLayout> LayoutAfter = TypeAsset->GetCompiledLayout();
		const int32* LayoutVarOffset = LayoutAfter->BaseLayoutDataBlock.InternalVariableOffsets.Find(TEXT("NestedOuterVar"));
		UTEST_NOT_NULL("CompiledLayout has NestedOuterVar offset after nested edit", LayoutVarOffset);
		UTEST_TRUE("NestedOuterVar uses StructSlots synthetic offset",
			LayoutAfter->BaseLayoutDataBlock.IsStructSlotOffset(*LayoutVarOffset));
		const int32 SeedSlotIndex = LayoutAfter->BaseLayoutDataBlock.GetStructSlotIndex(*LayoutVarOffset);
		UTEST_TRUE("CompiledLayout SeedStructSlotsWithVariables index valid",
			LayoutAfter->SeedStructSlotsWithVariables.IsValidIndex(SeedSlotIndex));
		const FInstancedStruct& CompiledSeedSlot = LayoutAfter->SeedStructSlotsWithVariables[SeedSlotIndex];
		UTEST_TRUE("CompiledLayout seed slot holds restored OuterUDS",
			CompiledSeedSlot.IsValid() && CompiledSeedSlot.GetScriptStruct() == OuterUDS.Get());
		const float CompiledSeedFloat = OuterFloatPropAfter->GetPropertyValue_InContainer(CompiledSeedSlot.GetMemory());
		UTEST_TRUE("CompiledLayout preserved authored 42.0f seed in OuterUDS (not zeroed)",
			FMath::IsNearlyEqual(CompiledSeedFloat, AuthoredSeedValue, 1e-3f));

		// (b) Verify LiveCamera's evaluator refreshed and preserved the authored 42.0f seed.
		UTEST_TRUE("LiveCamera CompiledLayout refreshed after nested UDS edit",
			LiveCamera->GetEvaluator().CompiledLayout.IsValid());
		UTEST_EQUAL("LiveCamera shares freshly compiled TypeAsset layout",
			LiveCamera->GetEvaluator().CompiledLayout.Get(), &LayoutAfter.Get());
		UTEST_NOT_NULL("LiveCamera OwnedRuntimeDataBlock valid",
			LiveCamera->GetEvaluator().OwnedRuntimeDataBlock.Get());
		const int32* LiveVarOffsetAfter =
			LiveCamera->GetEvaluator().OwnedRuntimeDataBlock->InternalVariableOffsets.Find(TEXT("NestedOuterVar"));
		UTEST_NOT_NULL("LiveCamera has NestedOuterVar offset after nested edit", LiveVarOffsetAfter);
		const FInstancedStruct* LiveSlotAfter =
			LiveCamera->GetEvaluator().OwnedRuntimeDataBlock->TryGetStructSlot(*LiveVarOffsetAfter, OuterUDS.Get());
		UTEST_NOT_NULL("LiveCamera struct slot restored with OuterUDS", LiveSlotAfter);
		const float LiveFloatAfter = OuterFloatPropAfter->GetPropertyValue_InContainer(LiveSlotAfter->GetMemory());
		UTEST_TRUE("LiveCamera evaluator preserved authored 42.0f seed in OuterUDS (not zeroed)",
			FMath::IsNearlyEqual(LiveFloatAfter, AuthoredSeedValue, 1e-3f));

		// (c) Verify standalone UComposableCameraMixingCameraNode's child evaluator received
		// OnUserDefinedStructPostChange and holds a valid non-null CompiledLayout matching LayoutAfter.
		// Refcount == 4: local LayoutAfter + TypeAsset->CachedCompiledLayout + LiveCamera + MixingNode child evaluator.
		UTEST_EQUAL("Standalone MixingNode child evaluator refreshed and shares LayoutAfter",
			LayoutAfter.GetSharedReferenceCount(), 4);

		// Tearing down StandaloneMixingNode must release exactly its child evaluator's CompiledLayout reference (4 -> 3).
		StandaloneMixingNode->OnTeardown();
		UTEST_EQUAL("Standalone MixingNode OnTeardown drops child evaluator CompiledLayout ref (4 -> 3)",
			LayoutAfter.GetSharedReferenceCount(), 3);
	}

	LiveCamera->Retire();
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

// ============================================================================
// [Cycle-8 P1] FComposableCameraLiveEditSession::CopyDataBlockPinIntoProperty
// enforces runtime UObject class/validity checks (no C++ type confusion when
// syncing Object/Actor pins into native node proxies).
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8LiveEditCopyDataBlockTypeSafetyTest,
	"ComposableCameraSystem.Batch8.Editor.LiveEditCopyDataBlockPinIntoPropertyTypeSafety",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8LiveEditCopyDataBlockTypeSafetyTest::RunTest(const FString& /*Parameters*/)
{
	TStrongObjectPtr<UWorld> PieWorld(UWorld::CreateWorld(EWorldType::PIE, false));
	UTEST_NOT_NULL("PIE world created", PieWorld.Get());

	ON_SCOPE_EXIT
	{
		if (PieWorld.IsValid())
		{
			PieWorld->DestroyWorld(false);
			PieWorld.Reset();
		}
	};

	TStrongObjectPtr<UCurveFloat> TemplateDefaultCurve(
		NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UCurveFloat> ValidOverrideCurve(
		NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient));
	TStrongObjectPtr<UCurveVector> WrongClassObject(
		NewObject<UCurveVector>(GetTransientPackage(), NAME_None, RF_Transient));
	UTEST_NOT_NULL("Template default UCurveFloat created", TemplateDefaultCurve.Get());
	UTEST_NOT_NULL("Valid override UCurveFloat created", ValidOverrideCurve.Get());
	UTEST_NOT_NULL("Wrong-class UCurveVector created", WrongClassObject.Get());

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	UComposableCameraTwoPointMoveNode* MoveTemplate =
		NewObject<UComposableCameraTwoPointMoveNode>(TypeAsset.Get(), NAME_None, RF_Transient);
	// Seed a valid template default so rejecting wrong-class / garbage parameters proves
	// CopyDataBlockPinIntoProperty actively clears EditingNode->Curve to nullptr.
	MoveTemplate->Curve = TemplateDefaultCurve.Get();
	TypeAsset->NodeTemplates.Add(MoveTemplate);
	TypeAsset->ExecutionOrder = { 0 };
	TypeAsset->NodePinOverrides.SetNum(1);

	FComposableCameraExposedParameter CurveParam;
	CurveParam.ParameterName = TEXT("MoveCurve");
	CurveParam.PinType = EComposableCameraPinType::Object;
	CurveParam.TargetNodeIndex = 0;
	CurveParam.TargetPinName = TEXT("Curve");
	TypeAsset->ExposedParameters.Add(CurveParam);

	// Case 1: Wrong-class UObject* (UCurveVector passed to UCurveFloat property) -> EditingNode->Curve == nullptr.
	{
		FComposableCameraParameterBlock Params;
		Params.SetObject(TEXT("MoveCurve"), WrongClassObject.Get());

		TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(PieWorld.Get()));
		UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), TypeAsset.Get(), Params);
		ON_SCOPE_EXIT
		{
			if (Camera.IsValid())
			{
				Camera->Retire();
			}
		};

		UTEST_NULL("TwoPointMoveNode runs via native evaluator (exercises SyncUnderlyingPinsToProxy / CopyDataBlockPinIntoProperty)",
			Camera->GetEvaluator().GetMutableCameraNodeUObject(0));

		FComposableCameraLiveEditSession Session;
		UTEST_TRUE("LiveEdit session bound for wrong-class test", Session.BindCamera(Camera.Get()));
		UTEST_TRUE("Node 0 selected for wrong-class test", Session.SelectNode(0));

		UComposableCameraTwoPointMoveNode* EditingNode =
			Cast<UComposableCameraTwoPointMoveNode>(Session.GetEditingNode(0));
		UTEST_NOT_NULL("EditingNode is UComposableCameraTwoPointMoveNode", EditingNode);
		UTEST_NULL("Wrong-class UCurveVector rejected -> EditingNode->Curve is nullptr",
			EditingNode->Curve.Get());

		Session.DetachRuntime();
	}

	// Case 2: Valid UCurveFloat* -> EditingNode->Curve populated with ValidOverrideCurve.
	{
		FComposableCameraParameterBlock Params;
		Params.SetObject(TEXT("MoveCurve"), ValidOverrideCurve.Get());

		TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(PieWorld.Get()));
		UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), TypeAsset.Get(), Params);
		ON_SCOPE_EXIT
		{
			if (Camera.IsValid())
			{
				Camera->Retire();
			}
		};

		FComposableCameraLiveEditSession Session;
		UTEST_TRUE("LiveEdit session bound for valid-curve test", Session.BindCamera(Camera.Get()));
		UTEST_TRUE("Node 0 selected for valid-curve test", Session.SelectNode(0));

		UComposableCameraTwoPointMoveNode* EditingNode =
			Cast<UComposableCameraTwoPointMoveNode>(Session.GetEditingNode(0));
		UTEST_NOT_NULL("EditingNode valid for valid-curve test", EditingNode);
		UTEST_EQUAL("Valid UCurveFloat accepted -> EditingNode->Curve matches ValidOverrideCurve",
			EditingNode->Curve.Get(), ValidOverrideCurve.Get());

		Session.DetachRuntime();
	}

	// Case 3: Garbage / pending-kill UCurveFloat* (MarkAsGarbage()) -> EditingNode->Curve == nullptr.
	{
		UCurveFloat* GarbageCurve = NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient);
		UTEST_NOT_NULL("Transient GarbageCurve created", GarbageCurve);

		FComposableCameraParameterBlock Params;
		Params.SetObject(TEXT("MoveCurve"), GarbageCurve);

		TStrongObjectPtr<UComposableCameraInstance> Camera(NewObject<UComposableCameraInstance>(PieWorld.Get()));
		UE::ComposableCameras::ConstructCameraFromTypeAsset(Camera.Get(), TypeAsset.Get(), Params);
		ON_SCOPE_EXIT
		{
			if (Camera.IsValid())
			{
				Camera->Retire();
			}
		};

		// Mark the referenced curve garbage before LiveEditSession syncs underlying pins into the proxy.
		GarbageCurve->MarkAsGarbage();
		UTEST_FALSE("GarbageCurve is no longer IsValid()", IsValid(GarbageCurve));

		FComposableCameraLiveEditSession Session;
		UTEST_TRUE("LiveEdit session bound for garbage-object test", Session.BindCamera(Camera.Get()));
		UTEST_TRUE("Node 0 selected for garbage-object test", Session.SelectNode(0));

		UComposableCameraTwoPointMoveNode* EditingNode =
			Cast<UComposableCameraTwoPointMoveNode>(Session.GetEditingNode(0));
		UTEST_NOT_NULL("EditingNode valid for garbage-object test", EditingNode);
		UTEST_NULL("Garbage/pending-kill UCurveFloat rejected -> EditingNode->Curve is nullptr",
			EditingNode->Curve.Get());

		Session.DetachRuntime();
	}

	if (PieWorld.IsValid())
	{
		PieWorld->DestroyWorld(false);
		PieWorld.Reset();
	}
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
