// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraModifierManager.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTargetInfo.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/GCObject.h"
#include "UObject/GarbageCollection.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

#if WITH_EDITOR
#include "EdGraph/EdGraphPin.h"
#include "Kismet2/StructureEditorUtils.h"
#include "StructUtils/UserDefinedStruct.h"
#endif

namespace ComposableCameraBatch10RuntimeCoreTestsPrivate
{
	struct FBatch10WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch10WorldScope(const TArray<FName>& ContextNames = { FName(TEXT("Gameplay")) })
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

		virtual ~FBatch10WorldScope() override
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
			return TEXT("FBatch10WorldScope");
		}
	};

	static UClass* CreateTransientNodeSubClass(const TCHAR* NamePrefix)
	{
		const FName UniqueName = MakeUniqueObjectName(
			GetTransientPackage(),
			UClass::StaticClass(),
			FName(NamePrefix));
		UClass* NewClass = NewObject<UClass>(GetTransientPackage(), UniqueName, RF_Transient);
		NewClass->SetSuperStruct(UComposableCameraFieldOfViewNode::StaticClass());
		NewClass->Bind();
		NewClass->StaticLink(/*bRelinkExistingProperties=*/true);
		NewClass->ClassFlags |= CLASS_Hidden | CLASS_HideDropDown;
		NewClass->AssembleReferenceTokenStream();
		return NewClass;
	}

	class FRedirectClassReferenceCollector final : public FReferenceCollector
	{
	public:
		UObject* FromObject = nullptr;
		UObject* ToObject = nullptr;

		virtual void HandleObjectReference(
			UObject*& InObject,
			const UObject* /*InReferencingObject*/,
			const FProperty* /*InReferencingProperty*/) override
		{
			if (InObject == FromObject)
			{
				InObject = ToObject;
			}
		}

		virtual bool IsIgnoringArchetypeRef() const override { return false; }
		virtual bool IsIgnoringTransient() const override { return false; }
	};

#if WITH_EDITOR
	struct FBatch10PIEWorldScope : public FGCObject
	{
		TObjectPtr<UPackage> EditorPkg = nullptr;
		TObjectPtr<UPackage> OtherEditorPkg = nullptr;
		TObjectPtr<UPackage> PIEPkg = nullptr;
		TObjectPtr<UWorld> EditorWorld = nullptr;
		TObjectPtr<UWorld> OtherEditorWorld = nullptr;
		TObjectPtr<UWorld> PIEWorld = nullptr;

		explicit FBatch10PIEWorldScope(int32 InPIEInstance)
		{
			const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
			const FName MapName(*FString::Printf(TEXT("Batch10PIEMap_%s"), *Suffix));
			const FName OtherMapName(*FString::Printf(TEXT("Batch10OtherEdMap_%s"), *Suffix));

			EditorPkg = CreatePackage(*FString::Printf(TEXT("/Temp/%s"), *MapName.ToString()));
			EditorPkg->SetFlags(RF_Transient);
			EditorWorld = UWorld::CreateWorld(EWorldType::Editor, false, MapName, EditorPkg, /*bAddToRoot=*/false);
			if (EditorWorld)
			{
				FWorldContext& EditorCtx = GEngine->CreateNewWorldContext(EWorldType::Editor);
				EditorCtx.SetCurrentWorld(EditorWorld);
			}

			OtherEditorPkg = CreatePackage(*FString::Printf(TEXT("/Temp/%s"), *OtherMapName.ToString()));
			OtherEditorPkg->SetFlags(RF_Transient);
			OtherEditorWorld = UWorld::CreateWorld(EWorldType::Editor, false, OtherMapName, OtherEditorPkg, /*bAddToRoot=*/false);
			if (OtherEditorWorld)
			{
				FWorldContext& OtherCtx = GEngine->CreateNewWorldContext(EWorldType::Editor);
				OtherCtx.SetCurrentWorld(OtherEditorWorld);
			}

			PIEPkg = CreatePackage(*FString::Printf(TEXT("/Temp/UEDPIE_%d_%s"), InPIEInstance, *MapName.ToString()));
			PIEPkg->SetFlags(RF_Transient);
			PIEPkg->SetPIEInstanceID(InPIEInstance);
			PIEWorld = UWorld::CreateWorld(EWorldType::PIE, false, MapName, PIEPkg, /*bAddToRoot=*/false);
			if (PIEWorld)
			{
				FWorldContext& PIECtx = GEngine->CreateNewWorldContext(EWorldType::PIE);
				PIECtx.PIEInstance = InPIEInstance;
				PIECtx.SetCurrentWorld(PIEWorld);
				PIEWorld->InitializeActorsForPlay(FURL());
				PIEWorld->BeginPlay();
			}
		}

		virtual ~FBatch10PIEWorldScope() override
		{
			auto TeardownWorld = [](TObjectPtr<UWorld>& W)
			{
				if (W)
				{
					GEngine->DestroyWorldContext(W);
					W->DestroyWorld(false);
					W = nullptr;
				}
			};
			TeardownWorld(PIEWorld);
			TeardownWorld(OtherEditorWorld);
			TeardownWorld(EditorWorld);
		}

		virtual void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			Collector.AddReferencedObject(EditorPkg);
			Collector.AddReferencedObject(OtherEditorPkg);
			Collector.AddReferencedObject(PIEPkg);
			Collector.AddReferencedObject(EditorWorld);
			Collector.AddReferencedObject(OtherEditorWorld);
			Collector.AddReferencedObject(PIEWorld);
		}

		virtual FString GetReferencerName() const override
		{
			return TEXT("FBatch10PIEWorldScope");
		}
	};

	static FFloatProperty* FindFirstFloatProperty(const UScriptStruct* StructType)
	{
		if (!StructType)
		{
			return nullptr;
		}
		// Construction already advances to the first matching field.
		TFieldIterator<FFloatProperty> It(StructType);
		return It ? *It : nullptr;
	}

	static FString ExportUdsWithFloatValue(UScriptStruct* StructType, float Value)
	{
		FInstancedStruct Temp;
		Temp.InitializeAs(StructType);
		if (FFloatProperty* FloatProp = FindFirstFloatProperty(StructType))
		{
			FloatProp->SetPropertyValue_InContainer(Temp.GetMutableMemory(), Value);
		}
		FString Exported;
		StructType->ExportText(Exported, Temp.GetMemory(), nullptr, nullptr, PPF_None, nullptr);
		return Exported;
	}

	static bool ReadUdsFloatFromDataBlockSlot(
		const FComposableCameraRuntimeDataBlock& DB,
		int32 Offset,
		const UScriptStruct* StructType,
		float& OutVal)
	{
		const FFloatProperty* FloatProp = FindFirstFloatProperty(StructType);
		if (!FloatProp || !StructType)
		{
			return false;
		}
		const void* Mem = nullptr;
		if (DB.IsStructSlotOffset(Offset))
		{
			const FInstancedStruct* Slot = DB.TryGetStructSlot(Offset, StructType);
			if (!Slot || !Slot->IsValid())
			{
				return false;
			}
			Mem = Slot->GetMemory();
		}
		else
		{
			const int32 StructSize = StructType->GetStructureSize();
			if (Offset < 0 || StructSize <= 0 || Offset + StructSize > DB.Storage.Num())
			{
				return false;
			}
			Mem = DB.Storage.GetData() + Offset;
		}
		OutVal = FloatProp->GetPropertyValue_InContainer(Mem);
		return true;
	}
#endif // WITH_EDITOR
}

// ============================================================================
// 1. [P0] UComposableCameraModifierManager & FComposableCameraEvaluator ARO
//    purge Garbage TSubclassOf map keys without UAF and rehash/merge
//    reinstanced OldClass -> NewClass keys.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10ModifierAndEvaluatorAROTest,
	"ComposableCameraSystem.Batch10.RuntimeCore.ModifierManagerAndEvaluatorAROPurgeGarbageClassKeysAndRehashReinstanced",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10ModifierAndEvaluatorAROTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10RuntimeCoreTestsPrivate;
	using namespace ComposableCameraModifier;

	TStrongObjectPtr<UComposableCameraModifierManager> ModMgr(
		NewObject<UComposableCameraModifierManager>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraInstance> CamInst(
		NewObject<UComposableCameraInstance>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> AssetA(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> AssetB(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	UTEST_TRUE("Fixtures allocated",
		ModMgr.IsValid() && CamInst.IsValid() && AssetA.IsValid() && AssetB.IsValid());

	UComposableCameraModifierBase* ModA = NewObject<UComposableCameraModifierBase>(AssetA.Get());
	UComposableCameraModifierBase* ModB = NewObject<UComposableCameraModifierBase>(AssetB.Get());
	AssetA->Modifiers.Add(ModA);
	AssetB->Modifiers.Add(ModB);

	const FModifierEntry EntryA{ ModA, AssetA.Get(), 10 };
	const FModifierEntry EntryB{ ModB, AssetB.Get(), 5 };

	// --- Part A: Garbage UClass key must be evicted cleanly on GC ---
	UClass* GarbageClass = CreateTransientNodeSubClass(TEXT("Batch10GarbageNodeClass"));
	UTEST_NOT_NULL("Transient GarbageClass created", GarbageClass);
	UTEST_TRUE("GarbageClass inherits UComposableCameraCameraNodeBase",
		GarbageClass->IsChildOf(UComposableCameraCameraNodeBase::StaticClass()));
	TWeakObjectPtr<UClass> WeakGarbageClass(GarbageClass);

	UClass* LiveClass = UComposableCameraFieldOfViewNode::StaticClass();
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();

	ModMgr->GetModifierData().ModifierData.FindOrAdd(GarbageClass).Add(EntryA);
	ModMgr->GetModifierData().ModifierData.FindOrAdd(LiveClass).Add(EntryB);

	ModMgr->GetModifierData().EffectiveModifiers.FindOrAdd(GarbageClass).Add(TEXT("FieldOfView"), EntryA);
	ModMgr->GetModifierData().EffectiveModifiers.FindOrAdd(LiveClass).Add(TEXT("FieldOfView"), EntryB);

	Eval.AppliedEffectiveModifiers.FindOrAdd(GarbageClass).Add(TEXT("FieldOfView"), EntryA);
	Eval.AppliedEffectiveModifiers.FindOrAdd(LiveClass).Add(TEXT("FieldOfView"), EntryB);

	UTEST_EQUAL("ModifierData initially has 2 keys", ModMgr->GetModifierData().ModifierData.Num(), 2);
	UTEST_EQUAL("EffectiveModifiers initially has 2 keys", ModMgr->GetModifierData().EffectiveModifiers.Num(), 2);
	UTEST_EQUAL("AppliedEffectiveModifiers initially has 2 keys", Eval.AppliedEffectiveModifiers.Num(), 2);

	GarbageClass->MarkAsGarbage();
	GarbageClass = nullptr;
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	UTEST_FALSE("GarbageClass was collected by GC", WeakGarbageClass.IsValid());
	UTEST_EQUAL("ModifierData purged garbage key cleanly", ModMgr->GetModifierData().ModifierData.Num(), 1);
	UTEST_EQUAL("EffectiveModifiers purged garbage key cleanly", ModMgr->GetModifierData().EffectiveModifiers.Num(), 1);
	UTEST_EQUAL("AppliedEffectiveModifiers purged garbage key cleanly", Eval.AppliedEffectiveModifiers.Num(), 1);

	UTEST_NOT_NULL("ModifierData retained LiveClass", ModMgr->GetModifierData().ModifierData.Find(LiveClass));
	UTEST_NOT_NULL("EffectiveModifiers retained LiveClass", ModMgr->GetModifierData().EffectiveModifiers.Find(LiveClass));
	UTEST_NOT_NULL("AppliedEffectiveModifiers retained LiveClass", Eval.AppliedEffectiveModifiers.Find(LiveClass));

	// Second GC pass must succeed with zero dangling-pointer dereference.
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

	// --- Part B: Reinstancing redirect OldClass -> NewClass rehashes & merges buckets ---
	TStrongObjectPtr<UClass> OldClass(CreateTransientNodeSubClass(TEXT("Batch10OldReinstNodeClass")));
	TStrongObjectPtr<UClass> NewClass(CreateTransientNodeSubClass(TEXT("Batch10NewReinstNodeClass")));
	UTEST_TRUE("OldClass and NewClass created", OldClass.IsValid() && NewClass.IsValid());

	ModMgr->GetModifierData().ModifierData.FindOrAdd(OldClass.Get()).Add(EntryA);
	ModMgr->GetModifierData().ModifierData.FindOrAdd(NewClass.Get()).Add(EntryB);

	ModMgr->GetModifierData().EffectiveModifiers.FindOrAdd(OldClass.Get()).Add(TEXT("PropFromOld"), EntryA);
	ModMgr->GetModifierData().EffectiveModifiers.FindOrAdd(NewClass.Get()).Add(TEXT("PropOnNew"), EntryB);

	Eval.AppliedEffectiveModifiers.FindOrAdd(OldClass.Get()).Add(TEXT("PropFromOld"), EntryA);
	Eval.AppliedEffectiveModifiers.FindOrAdd(NewClass.Get()).Add(TEXT("PropOnNew"), EntryB);

	FRedirectClassReferenceCollector RedirectCollector;
	RedirectCollector.FromObject = OldClass.Get();
	RedirectCollector.ToObject = NewClass.Get();

	UComposableCameraModifierManager::AddReferencedObjects(ModMgr.Get(), RedirectCollector);
	Eval.AddReferencedObjects(RedirectCollector);

	UTEST_NULL("ModifierData removed OldClass bucket", ModMgr->GetModifierData().ModifierData.Find(OldClass.Get()));
	UTEST_NULL("EffectiveModifiers removed OldClass bucket", ModMgr->GetModifierData().EffectiveModifiers.Find(OldClass.Get()));
	UTEST_NULL("AppliedEffectiveModifiers removed OldClass bucket", Eval.AppliedEffectiveModifiers.Find(OldClass.Get()));

	const TArray<FModifierEntry>* MergedModData = ModMgr->GetModifierData().ModifierData.Find(NewClass.Get());
	UTEST_NOT_NULL("ModifierData rehashed under NewClass", MergedModData);
	if (MergedModData)
	{
		UTEST_EQUAL("ModifierData merged both entries under NewClass", MergedModData->Num(), 2);
		UTEST_TRUE("ModifierData contains EntryA", MergedModData->Contains(EntryA));
		UTEST_TRUE("ModifierData contains EntryB", MergedModData->Contains(EntryB));
	}

	const T_PropertyModifier* MergedEff = ModMgr->GetModifierData().EffectiveModifiers.Find(NewClass.Get());
	UTEST_NOT_NULL("EffectiveModifiers rehashed under NewClass", MergedEff);
	if (MergedEff)
	{
		UTEST_TRUE("EffectiveModifiers merged PropFromOld", MergedEff->Contains(TEXT("PropFromOld")));
		UTEST_TRUE("EffectiveModifiers kept PropOnNew", MergedEff->Contains(TEXT("PropOnNew")));
	}

	const T_PropertyModifier* MergedApplied = Eval.AppliedEffectiveModifiers.Find(NewClass.Get());
	UTEST_NOT_NULL("AppliedEffectiveModifiers rehashed under NewClass", MergedApplied);
	if (MergedApplied)
	{
		UTEST_TRUE("AppliedEffectiveModifiers merged PropFromOld", MergedApplied->Contains(TEXT("PropFromOld")));
		UTEST_TRUE("AppliedEffectiveModifiers kept PropOnNew", MergedApplied->Contains(TEXT("PropOnNew")));
	}

	return true;
}

// ============================================================================
// 2. [P1] Zero-size (Delegate / null StructType) & duplicate-name variable
//    declarations agree on slot ownership across compiler & data binding.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10VariableSlotOwnershipTest,
	"ComposableCameraSystem.Batch10.RuntimeCore.TypeAssetDuplicateDelegateAndShadowedGuidVariableOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10VariableSlotOwnershipTest::RunTest(const FString& /*Parameters*/)
{
	// --- Part A: Unallocated Delegate InternalVariable("X", bResetEveryFrame=true)
	// must NOT shadow allocatable Float ExposedVariable("X", InitialValue=10.0, bResetEveryFrame=false). ---
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraScalarMathNode* MathNode = NewObject<UComposableCameraScalarMathNode>(Asset.Get());
		Asset->NodeTemplates = { MathNode };
		Asset->ExecutionOrder = { 0 };

		FComposableCameraInternalVariable DelegateVar;
		DelegateVar.VariableGuid = FGuid::NewGuid();
		DelegateVar.VariableName = TEXT("X");
		DelegateVar.VariableType = EComposableCameraPinType::Delegate;
		DelegateVar.bResetEveryFrame = true;
		Asset->InternalVariables.Add(DelegateVar);

		FComposableCameraInternalVariable FloatVar;
		FloatVar.VariableGuid = FGuid::NewGuid();
		FloatVar.VariableName = TEXT("X");
		FloatVar.VariableType = EComposableCameraPinType::Float;
		FloatVar.InitialValueString = TEXT("10.0");
		FloatVar.bResetEveryFrame = false;
		Asset->ExposedVariables.Add(FloatVar);

		FComposableCameraExecEntry ExecNode;
		ExecNode.EntryType = EComposableCameraExecEntryType::CameraNode;
		ExecNode.CameraNodeIndex = 0;

		FComposableCameraExecEntry SetVarEntry;
		SetVarEntry.EntryType = EComposableCameraExecEntryType::SetVariable;
		SetVarEntry.CameraNodeIndex = 0;
		SetVarEntry.SourcePinName = TEXT("Result");
		SetVarEntry.VariableGuid = FloatVar.VariableGuid;
		SetVarEntry.VariableName = TEXT("X");
		SetVarEntry.VariableSlotSize = GetVariableSlotSize(EComposableCameraPinType::Float);
		Asset->FullExecChain = { ExecNode, SetVarEntry };

		TSharedPtr<const FComposableCameraCompiledLayout> CompiledLayout;
		FComposableCameraRuntimeDataBlock DefaultDB;
		Asset->InstantiateCompiledDataBlock(DefaultDB, FComposableCameraParameterBlock{}, &CompiledLayout);

		UTEST_TRUE("CompiledLayout valid", CompiledLayout.IsValid());
		const int32* DefaultXOff = DefaultDB.InternalVariableOffsets.Find(TEXT("X"));
		UTEST_NOT_NULL("Slot allocated for ExposedVariable X", DefaultXOff);
		if (DefaultXOff)
		{
			UTEST_TRUE("Default InstantiateCompiledDataBlock seeds ExposedVariable X == 10.0f",
				FMath::IsNearlyEqual(DefaultDB.ReadValue<float>(*DefaultXOff), 10.0f, 1e-4f));
		}

		// No per-frame reset op may be attached from the unallocated Delegate declaration.
		bool bHasResetOpForX = false;
		if (CompiledLayout.IsValid())
		{
			for (const FComposableCameraCompiledResetOp& Op : CompiledLayout->PerFrameVariableResetOps)
			{
				if (Op.VariableName == TEXT("X"))
				{
					bHasResetOpForX = true;
				}
			}
		}
		UTEST_FALSE("Unallocated Delegate variable did NOT attach per-frame reset op to X", bHasResetOpForX);

		// ValidateSetVariableEntries must resolve X to the allocatable Float owner (not the Delegate).
		UTEST_FALSE("SetVariable targeting X (Float) is NOT disabled by unallocated Delegate shadow",
			DefaultDB.InvalidSetVariableExecEntries.Contains(1));

		// Caller override 99.f must apply to ExposedVariable X.
		FComposableCameraParameterBlock OverrideParams;
		OverrideParams.SetFloat(TEXT("X"), 99.0f);
		FComposableCameraRuntimeDataBlock OverrideDB;
		Asset->InstantiateCompiledDataBlock(OverrideDB, OverrideParams);
		const int32* OverrideXOff = OverrideDB.InternalVariableOffsets.Find(TEXT("X"));
		UTEST_NOT_NULL("OverrideDB has slot for X", OverrideXOff);
		if (OverrideXOff)
		{
			UTEST_TRUE("Caller override 99.0f applies to ExposedVariable X",
				FMath::IsNearlyEqual(OverrideDB.ReadValue<float>(*OverrideXOff), 99.0f, 1e-4f));
		}
	}

	// --- Part B: Shadowed GUID (Exposed Actor "Y" shadowed by Internal Float "Y")
	// must NOT wire an Actor input pin onto the Float variable's slot! ---
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraReceivePivotActorNode* PivotNode =
			NewObject<UComposableCameraReceivePivotActorNode>(Asset.Get());
		Asset->NodeTemplates = { PivotNode };
		Asset->ExecutionOrder = { 0 };
		Asset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };

		const FGuid GuidA = FGuid::NewGuid();
		const FGuid GuidB = FGuid::NewGuid();

		FComposableCameraInternalVariable InternalFloatY;
		InternalFloatY.VariableGuid = GuidA;
		InternalFloatY.VariableName = TEXT("Y");
		InternalFloatY.VariableType = EComposableCameraPinType::Float;
		InternalFloatY.InitialValueString = TEXT("5.0");
		Asset->InternalVariables.Add(InternalFloatY);

		FComposableCameraInternalVariable ShadowedActorY;
		ShadowedActorY.VariableGuid = GuidB;
		ShadowedActorY.VariableName = TEXT("Y");
		ShadowedActorY.VariableType = EComposableCameraPinType::Actor;
		Asset->ExposedVariables.Add(ShadowedActorY);

		const FComposableCameraPinKey ActorInputKey{ 0, TEXT("PivotActor") };

#if WITH_EDITORONLY_DATA
		FComposableCameraVariableNodeRecord ShadowedGetter;
		ShadowedGetter.NodeGuid = FGuid::NewGuid();
		ShadowedGetter.VariableGuid = GuidB;
		ShadowedGetter.VariableName = TEXT("Y");
		ShadowedGetter.bIsSetter = false;
		FComposableCameraVariablePinConnection Conn;
		Conn.CameraNodeIndex = 0;
		Conn.CameraPinName = TEXT("PivotActor");
		Conn.bIsComputeChain = false;
		ShadowedGetter.Connections.Add(Conn);
		Asset->VariableNodes.Add(ShadowedGetter);

		const TSharedRef<const FComposableCameraCompiledLayout> LayoutFromVarNodes = Asset->GetCompiledLayout();
		UTEST_FALSE("Shadowed Actor getter GUID must NOT bind PivotActor input pin to Float slot Y",
			LayoutFromVarNodes->BaseLayoutDataBlock.InputPinSourceOffsets.Contains(ActorInputKey));

#if WITH_EDITOR
		Asset->RebuildCompiledVariableReads();
		UTEST_TRUE("RebuildCompiledVariableReads skips shadowed getter GUID",
			Asset->CompiledVariableReads.IsEmpty());
#endif
#endif

		// Also verify the cooked CompiledVariableReads path rejects mismatched Actor pin <- Float slot Y.
		TStrongObjectPtr<UComposableCameraTypeAsset> CookedAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		CookedAsset->NodeTemplates = { NewObject<UComposableCameraReceivePivotActorNode>(CookedAsset.Get()) };
		CookedAsset->ExecutionOrder = { 0 };
		CookedAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
		CookedAsset->InternalVariables.Add(InternalFloatY);
		CookedAsset->ExposedVariables.Add(ShadowedActorY);

		FComposableCameraCompiledVariableRead ReadRec;
		ReadRec.VariableName = TEXT("Y");
		ReadRec.RuntimeNodeIndex = 0;
		ReadRec.TargetPinName = TEXT("PivotActor");
		CookedAsset->CompiledVariableReads.Add(ReadRec);

		const TSharedRef<const FComposableCameraCompiledLayout> CookedLayout = CookedAsset->GetCompiledLayout();
		UTEST_FALSE("CompiledVariableReads path rejects Actor input pin wired to Float owner slot Y",
			CookedLayout->BaseLayoutDataBlock.InputPinSourceOffsets.Contains(ActorInputKey));
	}

	return true;
}

// ============================================================================
// 3. [P1] PIE TargetInfo resolution rejects destroyed / Garbage zombie actors
//    and never leaks Editor-world actors into an active PIE session.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10TargetInfoPIEResolutionTest,
	"ComposableCameraSystem.Batch10.RuntimeCore.TargetInfoPIEResolutionRejectsGarbageAndEditorWorldFallback",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10TargetInfoPIEResolutionTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10RuntimeCoreTestsPrivate;

#if WITH_EDITOR
	if (!GIsEditor || !GEngine)
	{
		return true;
	}

	constexpr int32 TestPIEInstance = 73;
	const int32 SavedPIEInstanceID = UE::GetPlayInEditorID();
	ON_SCOPE_EXIT
	{
		UE::SetPlayInEditorID(SavedPIEInstanceID);
	};

	FBatch10PIEWorldScope PIEScope(TestPIEInstance);
	UTEST_TRUE("Editor, OtherEditor, and PIE worlds created",
		PIEScope.EditorWorld != nullptr
		&& PIEScope.OtherEditorWorld != nullptr
		&& PIEScope.PIEWorld != nullptr);

	auto SpawnNamedActor = [](UWorld* TargetWorld, FName ActorName) -> AActor*
	{
		FActorSpawnParameters Params;
		Params.Name = ActorName;
		Params.NameMode = FActorSpawnParameters::ESpawnActorNameMode::Required_Fatal;
		return TargetWorld->SpawnActor<AActor>(AActor::StaticClass(), FTransform::Identity, Params);
	};

	// --- Case A: Matching PIE package path (exercises FixupForPIE -> ResolveObject AND fallback) ---
	const FName TargetAName(TEXT("Batch10PIETargetA"));
	AActor* EditorActorA = SpawnNamedActor(PIEScope.EditorWorld, TargetAName);
	AActor* PIEActorA = SpawnNamedActor(PIEScope.PIEWorld, TargetAName);
	UTEST_TRUE("Case A actors spawned", IsValid(EditorActorA) && IsValid(PIEActorA));

	FComposableCameraTargetInfo TargetInfoA;
	TargetInfoA.Actor = EditorActorA;

	// Outside PIE: normal Editor resolution must stay intact.
	UE::SetPlayInEditorID(INDEX_NONE);
	UTEST_EQUAL("Non-PIE Editor mode resolves EditorActorA", TargetInfoA.ResolveActor(), EditorActorA);

	// Active PIE with live PIE counterpart: resolves PIEActorA.
	UE::SetPlayInEditorID(TestPIEInstance);
	UTEST_EQUAL("Active PIE resolves live PIEActorA", TargetInfoA.ResolveActor(), PIEActorA);

	// Destroy PIEActorA -> pre-GC must return nullptr (not zombie PIEActorA, not EditorActorA!).
	FComposableCameraTargetInfo DirectPIETargetA;
	DirectPIETargetA.Actor = PIEActorA;
	PIEActorA->Destroy();
	UTEST_NULL("Pre-GC destroyed PIE actor via Editor soft-ref returns nullptr (never zombie or Editor actor)",
		TargetInfoA.ResolveActor());
	UTEST_NULL("Pre-GC destroyed PIE actor via direct PIE soft-ref returns nullptr",
		DirectPIETargetA.ResolveActor());

	// Post-GC: must still return nullptr (never fall back to EditorActorA!).
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_NULL("Post-GC destroyed PIE actor via Editor soft-ref returns nullptr (never leaks EditorActorA)",
		TargetInfoA.ResolveActor());

	// Back outside PIE: EditorActorA still resolves normally.
	UE::SetPlayInEditorID(INDEX_NONE);
	UTEST_EQUAL("Non-PIE Editor mode still resolves EditorActorA after PIE actor GC",
		TargetInfoA.ResolveActor(), EditorActorA);

	// --- Case B: Editor-only actor with NO PIE counterpart must return nullptr during PIE ---
	AActor* EditorOnlyActor = SpawnNamedActor(PIEScope.EditorWorld, TEXT("Batch10EditorOnlyActor"));
	UTEST_TRUE("EditorOnlyActor spawned", IsValid(EditorOnlyActor));
	FComposableCameraTargetInfo EditorOnlyInfo;
	EditorOnlyInfo.Actor = EditorOnlyActor;

	UE::SetPlayInEditorID(TestPIEInstance);
	UTEST_NULL("Editor actor with no PIE counterpart returns nullptr during active PIE",
		EditorOnlyInfo.ResolveActor());

	UE::SetPlayInEditorID(INDEX_NONE);
	UTEST_EQUAL("EditorOnlyActor resolves normally outside PIE",
		EditorOnlyInfo.ResolveActor(), EditorOnlyActor);

	// --- Case C: Fallback RemapToPIECounterpartIfNeeded (StaticFindObjectFast path)
	// rejects pure EInternalObjectFlags::Garbage pre-GC and never leaks OtherEditorActor ---
	const FName TargetCName(TEXT("Batch10PIEFallbackTargetC"));
	AActor* OtherEditorActorC = SpawnNamedActor(PIEScope.OtherEditorWorld, TargetCName);
	AActor* PIEActorC = SpawnNamedActor(PIEScope.PIEWorld, TargetCName);
	UTEST_TRUE("Case C actors spawned", IsValid(OtherEditorActorC) && IsValid(PIEActorC));

	FComposableCameraTargetInfo TargetInfoC;
	TargetInfoC.Actor = OtherEditorActorC;

	UE::SetPlayInEditorID(TestPIEInstance);
	UTEST_EQUAL("Fallback RemapToPIECounterpartIfNeeded resolves live PIEActorC",
		TargetInfoC.ResolveActor(), PIEActorC);

	// Mark PIEActorC directly as Garbage (without Destroy) so StaticFindObjectFast's
	// EInternalObjectFlags::Garbage exclusion is directly exercised pre-GC.
	PIEActorC->MarkAsGarbage();
	UTEST_NULL("Pre-GC Garbage PIE actor rejected by StaticFindObjectFast fallback (never leaks OtherEditorActorC)",
		TargetInfoC.ResolveActor());

	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_NULL("Post-GC Garbage PIE actor returns nullptr (never leaks OtherEditorActorC)",
		TargetInfoC.ResolveActor());
#endif // WITH_EDITOR

	return true;
}

// ============================================================================
// 4. [P1] FSubGraphNodeEvaluator::OnUserDefinedStructPostChange preserves
//    parent static overrides on persistent (!bResetEveryFrame) UDS
//    ExposedVariables across UDS recompile (including nested Grandparent->Mid->Child).
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10SubGraphUDSOverrideTest,
	"ComposableCameraSystem.Batch10.RuntimeCore.SubGraphUDSPostChangePreservesParentStaticOverrideOnPersistentVariable",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10SubGraphUDSOverrideTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch10RuntimeCoreTestsPrivate;

#if WITH_EDITOR
	UTEST_NULL("Null struct has no float property", FindFirstFloatProperty(nullptr));

	FBatch10WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	// Create dedicated transient /Temp/... UUserDefinedStruct with a float member.
	const FString Suffix = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	UPackage* TempUdsPkg = CreatePackage(*FString::Printf(TEXT("/Temp/Batch10SubGraphUds_%s"), *Suffix));
	UTEST_NOT_NULL("Temp UDS package created", TempUdsPkg);
	TempUdsPkg->SetFlags(RF_Transient);

	const FName UdsName(*FString::Printf(TEXT("S_Batch10PersistentUds_%s"), *Suffix));
	TStrongObjectPtr<UUserDefinedStruct> ConfigUDS(
		FStructureEditorUtils::CreateUserDefinedStruct(TempUdsPkg, UdsName, RF_Transient));
	UTEST_NOT_NULL("Transient UUserDefinedStruct created", ConfigUDS.Get());
	UTEST_NULL("UDS without float members has no float property", FindFirstFloatProperty(ConfigUDS.Get()));

	{
		const FEdGraphPinType FloatPinType(
			FName(TEXT("real")),
			FName(TEXT("float")),
			nullptr,
			EPinContainerType::None,
			false,
			FEdGraphTerminalType());
		UTEST_TRUE("Added float member to UDS", FStructureEditorUtils::AddVariable(ConfigUDS.Get(), FloatPinType));
	}
	UTEST_NOT_NULL("Float property exists on UDS", FindFirstFloatProperty(ConfigUDS.Get()));

	const FString ChildDefaultStr = ExportUdsWithFloatValue(ConfigUDS.Get(), 1.0f);
	const FString ParentOverrideStr = ExportUdsWithFloatValue(ConfigUDS.Get(), 42.0f);
	const FString GrandparentOverrideStr = ExportUdsWithFloatValue(ConfigUDS.Get(), 77.0f);

	const FName VarName(TEXT("PersistentConfig"));
	const FGuid ChildVarGuid = FGuid::NewGuid();

	// 1. ChildAsset: persistent (!bResetEveryFrame) UDS ExposedVariable defaulted to 1.0f.
	// Include a no-op ComputeFullExecChain SetVariable (CameraNodeIndex = INDEX_NONE) so
	// SubGraphNode publishes PersistentConfig as an output pin mirroring ChildDB's slot.
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch10SubGraphChild")));
	{
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(ChildAsset.Get());
		FovNode->FieldOfView = 80.f;
		ChildAsset->NodeTemplates = { FovNode };
		ChildAsset->NodePinOverrides.AddDefaulted();
		ChildAsset->ExecutionOrder = { 0 };
		ChildAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };

		FComposableCameraInternalVariable PersistentVar;
		PersistentVar.VariableGuid = ChildVarGuid;
		PersistentVar.VariableName = VarName;
		PersistentVar.VariableType = EComposableCameraPinType::Struct;
		PersistentVar.StructType = ConfigUDS.Get();
		PersistentVar.bResetEveryFrame = false;
		PersistentVar.InitialValueString = ChildDefaultStr;
		ChildAsset->ExposedVariables.Add(PersistentVar);

		FComposableCameraExecEntry PublishMirror;
		PublishMirror.EntryType = EComposableCameraExecEntryType::SetVariable;
		PublishMirror.CameraNodeIndex = INDEX_NONE;
		PublishMirror.VariableGuid = ChildVarGuid;
		PublishMirror.VariableName = VarName;
		PublishMirror.VariableSlotSize = 0;
		ChildAsset->ComputeFullExecChain = { PublishMirror };

		ChildAsset->Build(false);
	}

	// 2. ParentAsset: SubGraphNode(ChildAsset) overriding PersistentConfig via NodePinOverrides to 42.0f.
	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch10SubGraphParent")));
	{
		UComposableCameraSubGraphNode* SubNode = NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
		SubNode->SubGraphAsset = ChildAsset.Get();
		ParentAsset->NodeTemplates = { SubNode };
		ParentAsset->NodePinOverrides.SetNum(1);

		FComposableCameraPinOverride Override;
		Override.PinName = VarName;
		Override.bHasDefaultOverride = true;
		Override.DefaultValueOverride = ParentOverrideStr;
		ParentAsset->NodePinOverrides[0].Overrides.Add(Override);

		ParentAsset->ExecutionOrder = { 0 };
		ParentAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
		ParentAsset->Build(false);
	}

	TStrongObjectPtr<UComposableCameraInstance> ParentInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& ParentEval = ParentInst->GetEvaluator();
	ParentEval.BindContext(Scope.PCM, ParentInst.Get());
	ParentEval.BuildFromTypeAsset(ParentAsset.Get(), FComposableCameraParameterBlock{});
	ParentEval.BeginPlayEvaluator();

	const FComposableCameraPinKey OutKey{ 0, VarName };
	auto ReadChildPersistentFloat = [&](FComposableCameraEvaluator& EvalRef, float& OutFloat) -> bool
	{
		if (!EvalRef.OwnedRuntimeDataBlock)
		{
			return false;
		}
		const int32* OutOff = EvalRef.OwnedRuntimeDataBlock->OutputPinOffsets.Find(OutKey);
		if (!OutOff)
		{
			return false;
		}
		return ReadUdsFloatFromDataBlockSlot(*EvalRef.OwnedRuntimeDataBlock, *OutOff, ConfigUDS.Get(), OutFloat);
	};

	float ObservedFloat = 0.0f;
	UTEST_TRUE("Initial Child persistent UDS slot readable via SubGraph output pin",
		ReadChildPersistentFloat(ParentEval, ObservedFloat));
	UTEST_TRUE("Initial Child persistent UDS slot has Parent static override 42.0f (not 1.0f)",
		FMath::IsNearlyEqual(ObservedFloat, 42.0f, 1e-3f));

	// Phase A: Real UDS recompile via FStructureEditorUtils::AddVariable (adds FString -> POD to non-POD!).
	{
		const FEdGraphPinType StringPinType(
			FName(TEXT("string")),
			NAME_None,
			nullptr,
			EPinContainerType::None,
			false,
			FEdGraphTerminalType());
		UTEST_TRUE("Added FString member to UDS (real UDS recompile)",
			FStructureEditorUtils::AddVariable(ConfigUDS.Get(), StringPinType));
	}
	if (ParentEval.bNeedsCompiledLayoutRefreshAfterStructChange)
	{
		ParentEval.HandleUserDefinedStructPostChange(ConfigUDS.Get());
	}

	UTEST_TRUE("CompiledLayout valid after real UDS AddVariable recompile", ParentEval.CompiledLayout.IsValid());
	ObservedFloat = 0.0f;
	UTEST_TRUE("Child persistent UDS slot readable after real UDS recompile",
		ReadChildPersistentFloat(ParentEval, ObservedFloat));
	UTEST_TRUE("Child persistent UDS slot preserves Parent static override 42.0f after real UDS recompile",
		FMath::IsNearlyEqual(ObservedFloat, 42.0f, 1e-3f));

	ParentEval.InvalidateTickCache();
	(void)ParentEval.TickEvaluator(0.016f);
	ObservedFloat = 0.0f;
	UTEST_TRUE("Child persistent UDS slot readable after post-recompile tick",
		ReadChildPersistentFloat(ParentEval, ObservedFloat));
	UTEST_TRUE("Child persistent UDS slot remains 42.0f after post-recompile tick (not reverted to 1.0f)",
		FMath::IsNearlyEqual(ObservedFloat, 42.0f, 1e-3f));

	// Phase B: Direct PreChange -> PostChange simulation on non-POD UDS.
	ParentAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	ChildAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	UTEST_TRUE("Direct HandleUserDefinedStructPreChange affects ParentEval",
		ParentEval.HandleUserDefinedStructPreChange(ConfigUDS.Get()));
	UTEST_FALSE("CompiledLayout cleared during PreChange", ParentEval.CompiledLayout.IsValid());

	ParentEval.HandleUserDefinedStructPostChange(ConfigUDS.Get());
	UTEST_TRUE("CompiledLayout restored after direct PostChange", ParentEval.CompiledLayout.IsValid());

	ObservedFloat = 0.0f;
	UTEST_TRUE("Child persistent UDS slot readable immediately after direct PostChange",
		ReadChildPersistentFloat(ParentEval, ObservedFloat));
	UTEST_TRUE("Child persistent UDS slot restores 42.0f immediately after direct PostChange (not 1.0f)",
		FMath::IsNearlyEqual(ObservedFloat, 42.0f, 1e-3f));

	ParentEval.InvalidateTickCache();
	(void)ParentEval.TickEvaluator(0.016f);
	ObservedFloat = 0.0f;
	UTEST_TRUE("Child persistent UDS slot still 42.0f after subsequent tick",
		ReadChildPersistentFloat(ParentEval, ObservedFloat)
		&& FMath::IsNearlyEqual(ObservedFloat, 42.0f, 1e-3f));

	// Phase C: 3-level Grandparent -> Mid -> Child top-down propagation across PreChange/PostChange.
	TStrongObjectPtr<UComposableCameraTypeAsset> MidAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch10SubGraphMid")));
	{
		UComposableCameraSubGraphNode* MidSubNode = NewObject<UComposableCameraSubGraphNode>(MidAsset.Get());
		MidSubNode->SubGraphAsset = ChildAsset.Get();
		MidAsset->NodeTemplates = { MidSubNode };
		MidAsset->NodePinOverrides.AddDefaulted();
		MidAsset->ExecutionOrder = { 0 };

		FComposableCameraExposedParameter ForwardParam;
		ForwardParam.ParameterName = VarName;
		ForwardParam.PinType = EComposableCameraPinType::Struct;
		ForwardParam.StructType = ConfigUDS.Get();
		ForwardParam.TargetNodeIndex = 0;
		ForwardParam.TargetPinName = VarName;
		MidAsset->ExposedParameters.Add(ForwardParam);

		const FGuid MidOutGuid = FGuid::NewGuid();
		FComposableCameraInternalVariable MidOutVar;
		MidOutVar.VariableGuid = MidOutGuid;
		MidOutVar.VariableName = TEXT("MidOutConfig");
		MidOutVar.VariableType = EComposableCameraPinType::Struct;
		MidOutVar.StructType = ConfigUDS.Get();
		MidOutVar.bResetEveryFrame = false;
		MidAsset->ExposedVariables.Add(MidOutVar);

		FComposableCameraExecEntry ExecMidSub{ EComposableCameraExecEntryType::CameraNode, 0 };
		FComposableCameraExecEntry CopyChildOut;
		CopyChildOut.EntryType = EComposableCameraExecEntryType::SetVariable;
		CopyChildOut.CameraNodeIndex = 0;
		CopyChildOut.SourcePinName = VarName;
		CopyChildOut.VariableGuid = MidOutGuid;
		CopyChildOut.VariableName = TEXT("MidOutConfig");
		CopyChildOut.VariableSlotSize = GetVariableSlotSize(EComposableCameraPinType::Struct, ConfigUDS.Get());
		MidAsset->FullExecChain = { ExecMidSub, CopyChildOut };
		MidAsset->Build(false);
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> GrandparentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch10SubGraphGrandparent")));
	{
		UComposableCameraSubGraphNode* GPSubNode = NewObject<UComposableCameraSubGraphNode>(GrandparentAsset.Get());
		GPSubNode->SubGraphAsset = MidAsset.Get();
		GrandparentAsset->NodeTemplates = { GPSubNode };
		GrandparentAsset->NodePinOverrides.SetNum(1);

		FComposableCameraPinOverride GPOverride;
		GPOverride.PinName = VarName;
		GPOverride.bHasDefaultOverride = true;
		GPOverride.DefaultValueOverride = GrandparentOverrideStr;
		GrandparentAsset->NodePinOverrides[0].Overrides.Add(GPOverride);

		GrandparentAsset->ExecutionOrder = { 0 };
		GrandparentAsset->FullExecChain = { FComposableCameraExecEntry{ EComposableCameraExecEntryType::CameraNode, 0 } };
		GrandparentAsset->Build(false);
	}

	TStrongObjectPtr<UComposableCameraInstance> GPInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& GPEval = GPInst->GetEvaluator();
	GPEval.BindContext(Scope.PCM, GPInst.Get());
	GPEval.BuildFromTypeAsset(GrandparentAsset.Get(), FComposableCameraParameterBlock{});
	GPEval.BeginPlayEvaluator();
	GPEval.InvalidateTickCache();
	(void)GPEval.TickEvaluator(0.016f);

	const FComposableCameraPinKey GPOutKey{ 0, TEXT("MidOutConfig") };
	auto ReadGPPropagatedFloat = [&](float& OutFloat) -> bool
	{
		if (!GPEval.OwnedRuntimeDataBlock)
		{
			return false;
		}
		const int32* OutOff = GPEval.OwnedRuntimeDataBlock->OutputPinOffsets.Find(GPOutKey);
		if (!OutOff)
		{
			return false;
		}
		return ReadUdsFloatFromDataBlockSlot(*GPEval.OwnedRuntimeDataBlock, *OutOff, ConfigUDS.Get(), OutFloat);
	};

	ObservedFloat = 0.0f;
	UTEST_TRUE("Initial Grandparent->Mid->Child propagated UDS value == 77.0f",
		ReadGPPropagatedFloat(ObservedFloat) && FMath::IsNearlyEqual(ObservedFloat, 77.0f, 1e-3f));

	GrandparentAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	MidAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	ChildAsset->InvalidateCompiledLayoutForStructChange(ConfigUDS.Get());
	UTEST_TRUE("PreChange affects 3-level Grandparent evaluator",
		GPEval.HandleUserDefinedStructPreChange(ConfigUDS.Get()));
	GPEval.HandleUserDefinedStructPostChange(ConfigUDS.Get());
	GPEval.InvalidateTickCache();
	(void)GPEval.TickEvaluator(0.016f);

	ObservedFloat = 0.0f;
	UTEST_TRUE("Grandparent->Mid->Child preserves 77.0f across UDS PostChange (top-down propagation)",
		ReadGPPropagatedFloat(ObservedFloat) && FMath::IsNearlyEqual(ObservedFloat, 77.0f, 1e-3f));
#endif // WITH_EDITOR

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
