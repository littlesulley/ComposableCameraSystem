// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "Modifiers/ComposableCameraModifierTransition.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/AlignmentTemplates.h"
#include "Tests/ComposableCameraBatch9RuntimeTestObjects.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/Script.h"
#include "UObject/Stack.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace ComposableCameraBatch9RuntimeTestsPrivate
{
	struct FBatch9WorldScope : public FGCObject
	{
		TArray<FName> OriginalContextNames;
		TObjectPtr<UWorld> World = nullptr;
		TObjectPtr<APlayerController> PC = nullptr;
		TObjectPtr<AComposableCameraPlayerCameraManager> PCM = nullptr;

		explicit FBatch9WorldScope(const TArray<FName>& ContextNames = { FName(TEXT("Gameplay")) })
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

		virtual ~FBatch9WorldScope() override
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
			return TEXT("FBatch9WorldScope");
		}
	};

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

	static void AppendPointer(TArray<uint8>& Buffer, const void* Ptr)
	{
		const ScriptPointerType RawPtr = reinterpret_cast<ScriptPointerType>(Ptr);
		AppendValue(Buffer, RawPtr);
	}

	static void AppendNameConst(TArray<uint8>& Buffer, FName Name)
	{
		Buffer.Add(static_cast<uint8>(EX_NameConst));
		const FScriptName ScriptName = NameToScriptName(Name);
		AppendValue(Buffer, ScriptName);
	}

	static void AppendStringConst(TArray<uint8>& Buffer, const char* AsciiStr)
	{
		Buffer.Add(static_cast<uint8>(EX_StringConst));
		const int32 LenWithNull = static_cast<int32>(FCStringAnsi::Strlen(AsciiStr)) + 1;
		AppendBytes(Buffer, AsciiStr, LenWithNull);
	}

	static void AppendInstanceVar(TArray<uint8>& Buffer, const FProperty* Prop)
	{
		Buffer.Add(static_cast<uint8>(EX_InstanceVariable));
		AppendPointer(Buffer, Prop);
	}

	static void AppendObjectConst(TArray<uint8>& Buffer, const UObject* Obj)
	{
		Buffer.Add(static_cast<uint8>(EX_ObjectConst));
		AppendPointer(Buffer, Obj);
	}

	static void AppendSwitchValueIntCases(
		TArray<uint8>& Code,
		const FProperty* IndexProp,
		const TArray<TPair<int32, TFunction<void(TArray<uint8>&)>>>& Cases,
		const TFunction<void(TArray<uint8>&)>& EmitDefault)
	{
		Code.Add(static_cast<uint8>(EX_SwitchValue));
		AppendValue<uint16>(Code, static_cast<uint16>(Cases.Num()));
		const int32 OffsetToEndPatchPos = Code.Num();
		AppendValue<CodeSkipSizeType>(Code, 0);

		AppendInstanceVar(Code, IndexProp);

		for (const auto& CaseEntry : Cases)
		{
			Code.Add(static_cast<uint8>(EX_IntConst));
			AppendValue<int32>(Code, CaseEntry.Key);
			const int32 OffsetToNextPatchPos = Code.Num();
			AppendValue<CodeSkipSizeType>(Code, 0);

			CaseEntry.Value(Code);

			const CodeSkipSizeType NextOffset = static_cast<CodeSkipSizeType>(Code.Num());
			FMemory::Memcpy(Code.GetData() + OffsetToNextPatchPos, &NextOffset, sizeof(CodeSkipSizeType));
		}

		EmitDefault(Code);

		const CodeSkipSizeType EndOffset = static_cast<CodeSkipSizeType>(Code.Num());
		FMemory::Memcpy(Code.GetData() + OffsetToEndPatchPos, &EndOffset, sizeof(CodeSkipSizeType));
	}
}

// ============================================================================
// 1. [P0] StepBPEnumThunkInput & execSetParameterBlockValue handle EX_SwitchValue
//    and all 9 cast/container Kismet VM opcodes without NULL-pointer crash.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9EnumAndParamBlockOpcodeTest,
	"ComposableCameraSystem.Batch9.Runtime.EnumAndParamBlockThunksHandleSwitchValueAndCastContainerOpcodes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9EnumAndParamBlockOpcodeTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch9RuntimeTestsPrivate;

	TStrongObjectPtr<UComposableCameraBatch9ThunkHostNode> Host(
		NewObject<UComposableCameraBatch9ThunkHostNode>(GetTransientPackage()));
	TStrongObjectPtr<UComposableCameraBatch9TestObject> TestObj(
		NewObject<UComposableCameraBatch9TestObject>(GetTransientPackage()));
	TStrongObjectPtr<UFunction> ScriptFunc(
		NewObject<UFunction>(UComposableCameraBatch9ThunkHostNode::StaticClass(), NAME_None, RF_Transient));
	UTEST_TRUE("Test fixtures created", Host.IsValid() && TestObj.IsValid() && ScriptFunc.IsValid());

	Host->ObjectVar = TestObj.Get();
	Host->InterfaceVar.SetObject(TestObj.Get());
	Host->InterfaceVar.SetInterface(Cast<IComposableCameraBatch9TestInterface>(TestObj.Get()));
	Host->SourceDouble = 42.5;
	Host->SourceFloat = 12.25f;
	Host->EnumBranchVar = EComposableCameraBatch9TestEnum::Second;

	UClass* HostClass = UComposableCameraBatch9ThunkHostNode::StaticClass();
	FProperty* SwitchIndexProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, SwitchIndex));
	FProperty* SourceDoubleProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, SourceDouble));
	FProperty* SourceFloatProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, SourceFloat));
	FProperty* EnumBranchProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, EnumBranchVar));
	FArrayProperty* ArrayTemplateProp = FindFProperty<FArrayProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, ArrayTemplate));
	FSetProperty* SetTemplateProp = FindFProperty<FSetProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, SetTemplate));
	FMapProperty* MapTemplateProp = FindFProperty<FMapProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, MapTemplate));
	FProperty* ArrayInnerProp = ArrayTemplateProp ? ArrayTemplateProp->Inner : nullptr;
	FProperty* SetElemProp = SetTemplateProp ? SetTemplateProp->ElementProp : nullptr;
	FProperty* MapKeyProp = MapTemplateProp ? MapTemplateProp->KeyProp : nullptr;
	FProperty* MapValProp = MapTemplateProp ? MapTemplateProp->ValueProp : nullptr;
	FProperty* ObjectVarProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, ObjectVar));
	FProperty* InterfaceVarProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, InterfaceVar));
	FProperty* ParamBlockVarProp = FindFProperty<FProperty>(HostClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9ThunkHostNode, ParamBlockVar));
	UTEST_TRUE("All host properties resolved",
		SwitchIndexProp && SourceDoubleProp && SourceFloatProp && EnumBranchProp
		&& ArrayInnerProp && SetElemProp && MapKeyProp && MapValProp
		&& ObjectVarProp && InterfaceVarProp && ParamBlockVarProp);

	const FName OutPinName(TEXT("EnumOut"));
	const FName VarName(TEXT("EnumVar"));
	const FName ParamName(TEXT("Batch9Param"));

	FComposableCameraRuntimeDataBlock DataBlock;
	const int32 OutSlotOff = DataBlock.GetOrAllocateOverrideSlot(
		DataBlock.OutputPinOffsets, FComposableCameraPinKey{ 0, OutPinName }, EComposableCameraPinType::Enum, nullptr);
	DataBlock.WriteValue<int64>(OutSlotOff, 0);

	const int32 VarSlotOff = Align(DataBlock.Storage.Num(), static_cast<int32>(alignof(int64)));
	DataBlock.Storage.SetNumZeroed(VarSlotOff + static_cast<int32>(sizeof(int64)));
	DataBlock.TotalSize = DataBlock.Storage.Num();
	DataBlock.SlotShapes.Add(VarSlotOff, FComposableCameraRuntimeDataBlock::FSlotShape{
		EComposableCameraPinType::Enum, static_cast<int32>(sizeof(int64)), nullptr });
	DataBlock.InternalVariableOffsets.Add(VarName, VarSlotOff);
	DataBlock.WriteValue<int64>(VarSlotOff, 0);

	Host->BindContextForModifierScratch(nullptr, nullptr, nullptr, &DataBlock, 0);
	ON_SCOPE_EXIT
	{
		if (Host.IsValid())
		{
			Host->ClearContextForModifierScratch();
		}
	};

	UObject* BlueprintLibCDO = UComposableCameraBlueprintLibrary::StaticClass()->GetDefaultObject();
	UTEST_NOT_NULL("BlueprintLibrary CDO valid", BlueprintLibCDO);

	auto InvokeSetOutputPinEnum = [&](const TArray<uint8>& Bytecode) -> int32
	{
		ScriptFunc->Script = Bytecode;
		FFrame Frame(Host.Get(), ScriptFunc.Get(), nullptr);
		UComposableCameraCameraNodeBase::execSetOutputPinValueEnum(Host.Get(), Frame, nullptr);
		return static_cast<int32>(Frame.Code - ScriptFunc->Script.GetData());
	};

	auto InvokeSetInternalVarEnum = [&](const TArray<uint8>& Bytecode) -> int32
	{
		ScriptFunc->Script = Bytecode;
		FFrame Frame(Host.Get(), ScriptFunc.Get(), nullptr);
		UComposableCameraCameraNodeBase::execSetInternalVariableEnum(Host.Get(), Frame, nullptr);
		return static_cast<int32>(Frame.Code - ScriptFunc->Script.GetData());
	};

	auto InvokeSetParamBlockValue = [&](const TArray<uint8>& Bytecode) -> int32
	{
		ScriptFunc->Script = Bytecode;
		FFrame Frame(Host.Get(), ScriptFunc.Get(), nullptr);
		UComposableCameraBlueprintLibrary::execSetParameterBlockValue(BlueprintLibCDO, Frame, nullptr);
		return static_cast<int32>(Frame.Code - ScriptFunc->Script.GetData());
	};

	auto BuildEnumParamScript = [&](FName TargetName, const TFunction<void(TArray<uint8>&)>& EmitValueExpr)
	{
		TArray<uint8> Code;
		AppendNameConst(Code, TargetName);
		EmitValueExpr(Code);
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));
		return Code;
	};

	auto BuildParamBlockScript = [&](FName TargetParamName, const TFunction<void(TArray<uint8>&)>& EmitValueExpr)
	{
		TArray<uint8> Code;
		AppendInstanceVar(Code, ParamBlockVarProp);
		AppendNameConst(Code, TargetParamName);
		EmitValueExpr(Code);
		Code.Add(static_cast<uint8>(EX_EndFunctionParms));
		return Code;
	};

	// --- A. EX_SwitchValue selecting between EX_ByteConst enum cases + variable case + default ---
	{
		auto EmitEnumSwitch = [&](TArray<uint8>& Code)
		{
			TArray<TPair<int32, TFunction<void(TArray<uint8>&)>>> Cases;
			Cases.Emplace(0, [](TArray<uint8>& C)
			{
				C.Add(static_cast<uint8>(EX_ByteConst));
				C.Add(static_cast<uint8>(EComposableCameraBatch9TestEnum::First));
			});
			Cases.Emplace(1, [EnumBranchProp](TArray<uint8>& C)
			{
				AppendInstanceVar(C, EnumBranchProp);
			});
			AppendSwitchValueIntCases(Code, SwitchIndexProp, Cases, [](TArray<uint8>& C)
			{
				C.Add(static_cast<uint8>(EX_ByteConst));
				C.Add(static_cast<uint8>(EComposableCameraBatch9TestEnum::DefaultVal));
			});
		};

		const TArray<uint8> OutPinScript = BuildEnumParamScript(OutPinName, EmitEnumSwitch);
		const TArray<uint8> IntVarScript = BuildEnumParamScript(VarName, EmitEnumSwitch);
		const TArray<uint8> ParamBlockLiteralSwitch = BuildParamBlockScript(ParamName, EmitEnumSwitch);

		Host->SwitchIndex = 0;
		UTEST_EQUAL("EX_SwitchValue case 0 consumed full bytecode (SetOutputPinValueEnum)",
			InvokeSetOutputPinEnum(OutPinScript), OutPinScript.Num());
		UTEST_EQUAL("EX_SwitchValue case 0 wrote First (1)",
			DataBlock.ReadOutputPin<int64>(0, OutPinName), static_cast<int64>(EComposableCameraBatch9TestEnum::First));

		Host->SwitchIndex = 1;
		UTEST_EQUAL("EX_SwitchValue case 1 (variable branch) consumed full bytecode",
			InvokeSetOutputPinEnum(OutPinScript), OutPinScript.Num());
		UTEST_EQUAL("EX_SwitchValue case 1 wrote Second (7)",
			DataBlock.ReadOutputPin<int64>(0, OutPinName), static_cast<int64>(EComposableCameraBatch9TestEnum::Second));

		Host->SwitchIndex = 99;
		UTEST_EQUAL("EX_SwitchValue default branch consumed full bytecode (SetInternalVariableEnum)",
			InvokeSetInternalVarEnum(IntVarScript), IntVarScript.Num());
		UTEST_EQUAL("EX_SwitchValue default branch wrote DefaultVal (19)",
			DataBlock.ReadInternalVariable<int64>(VarName), static_cast<int64>(EComposableCameraBatch9TestEnum::DefaultVal));

		// On execSetParameterBlockValue: case 0 is literal EX_ByteConst (must NOT crash, must NOT write),
		// case 1 is addressable EnumBranchVar (MUST write 7 into ParamBlockVar!).
		Host->ParamBlockVar.Reset();
		Host->SwitchIndex = 0;
		UTEST_EQUAL("EX_SwitchValue literal case on SetParameterBlockValue consumed full bytecode",
			InvokeSetParamBlockValue(ParamBlockLiteralSwitch), ParamBlockLiteralSwitch.Num());
		UTEST_FALSE("EX_SwitchValue literal case did NOT write to ParamBlockVar",
			Host->ParamBlockVar.HasValue(ParamName));

		Host->SwitchIndex = 1;
		UTEST_EQUAL("EX_SwitchValue variable case on SetParameterBlockValue consumed full bytecode",
			InvokeSetParamBlockValue(ParamBlockLiteralSwitch), ParamBlockLiteralSwitch.Num());
		int64 StoredEnum = 0;
		UTEST_TRUE("EX_SwitchValue variable case wrote exact enum value to ParamBlockVar",
			Host->ParamBlockVar.Get<int64>(ParamName, StoredEnum)
			&& StoredEnum == static_cast<int64>(EComposableCameraBatch9TestEnum::Second));
	}

	// --- B. EX_ObjToInterfaceCast, EX_CrossInterfaceCast, EX_InterfaceToObjCast, EX_MetaCast ---
	auto VerifyNonAddressableExprOnBothThunks = [&](const TCHAR* Label, const TFunction<void(TArray<uint8>&)>& EmitExpr)
	{
		const int64 PrevPinVal = DataBlock.ReadOutputPin<int64>(0, OutPinName);
		const TArray<uint8> EnumScript = BuildEnumParamScript(OutPinName, EmitExpr);
		const int32 EnumConsumed = InvokeSetOutputPinEnum(EnumScript);
		TestEqual(FString::Printf(TEXT("%s consumed full bytecode in SetOutputPinValueEnum"), Label),
			EnumConsumed, EnumScript.Num());
		TestEqual(FString::Printf(TEXT("%s left EnumOut unchanged"), Label),
			DataBlock.ReadOutputPin<int64>(0, OutPinName), PrevPinVal);

		Host->ParamBlockVar.Reset();
		const TArray<uint8> ParamScript = BuildParamBlockScript(ParamName, EmitExpr);
		const int32 ParamConsumed = InvokeSetParamBlockValue(ParamScript);
		TestEqual(FString::Printf(TEXT("%s consumed full bytecode in SetParameterBlockValue"), Label),
			ParamConsumed, ParamScript.Num());
		TestFalse(FString::Printf(TEXT("%s did not write to ParamBlockVar"), Label),
			Host->ParamBlockVar.HasValue(ParamName));
	};

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_ObjToInterfaceCast"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_ObjToInterfaceCast));
		AppendPointer(C, UComposableCameraBatch9TestInterface::StaticClass());
		AppendObjectConst(C, TestObj.Get());
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_CrossInterfaceCast"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_CrossInterfaceCast));
		AppendPointer(C, UComposableCameraBatch9AltInterface::StaticClass());
		AppendInstanceVar(C, InterfaceVarProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_InterfaceToObjCast"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_InterfaceToObjCast));
		AppendPointer(C, UComposableCameraBatch9TestObject::StaticClass());
		AppendInstanceVar(C, InterfaceVarProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_MetaCast"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_MetaCast));
		AppendPointer(C, UObject::StaticClass());
		AppendObjectConst(C, UComposableCameraBatch9TestObject::StaticClass());
	});

	// --- C. EX_DynamicCast targeting BOTH a UObject class AND a UInterface class ---
	VerifyNonAddressableExprOnBothThunks(TEXT("EX_DynamicCast(UObjectClass)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_DynamicCast));
		AppendPointer(C, UComposableCameraBatch9TestObject::StaticClass());
		AppendInstanceVar(C, ObjectVarProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_DynamicCast(UInterfaceClass)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_DynamicCast));
		AppendPointer(C, UComposableCameraBatch9TestInterface::StaticClass());
		AppendInstanceVar(C, ObjectVarProp);
	});

	// --- D. EX_Cast (CST_DoubleToFloat, CST_FloatToDouble, CST_ObjectToBool, CST_InterfaceToBool, CST_ObjectToInterface) ---
	VerifyNonAddressableExprOnBothThunks(TEXT("EX_Cast(CST_DoubleToFloat)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_Cast));
		C.Add(static_cast<uint8>(CST_DoubleToFloat));
		AppendInstanceVar(C, SourceDoubleProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_Cast(CST_FloatToDouble)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_Cast));
		C.Add(static_cast<uint8>(CST_FloatToDouble));
		AppendInstanceVar(C, SourceFloatProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_Cast(CST_ObjectToBool)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_Cast));
		C.Add(static_cast<uint8>(CST_ObjectToBool));
		AppendInstanceVar(C, ObjectVarProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_Cast(CST_InterfaceToBool)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_Cast));
		C.Add(static_cast<uint8>(CST_InterfaceToBool));
		AppendInstanceVar(C, InterfaceVarProp);
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_Cast(CST_ObjectToInterface)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_Cast));
		C.Add(static_cast<uint8>(CST_ObjectToInterface));
		AppendPointer(C, UComposableCameraBatch9TestInterface::StaticClass());
		AppendInstanceVar(C, ObjectVarProp);
	});

	// --- E. EX_ArrayConst, EX_SetConst, EX_MapConst with non-POD FString elements (verifies no crash & clean element dtor) ---
	VerifyNonAddressableExprOnBothThunks(TEXT("EX_ArrayConst(FString)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_ArrayConst));
		AppendPointer(C, ArrayInnerProp);
		AppendValue<int32>(C, 2);
		AppendStringConst(C, "HeapAllocatedArrayStringAlpha_0123456789");
		AppendStringConst(C, "HeapAllocatedArrayStringBeta_9876543210");
		C.Add(static_cast<uint8>(EX_EndArrayConst));
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_SetConst(FString)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_SetConst));
		AppendPointer(C, SetElemProp);
		AppendValue<int32>(C, 2);
		AppendStringConst(C, "HeapAllocatedSetStringAlpha_0123456789");
		AppendStringConst(C, "HeapAllocatedSetStringBeta_9876543210");
		C.Add(static_cast<uint8>(EX_EndSetConst));
	});

	VerifyNonAddressableExprOnBothThunks(TEXT("EX_MapConst(FString->int32)"), [&](TArray<uint8>& C)
	{
		C.Add(static_cast<uint8>(EX_MapConst));
		AppendPointer(C, MapKeyProp);
		AppendPointer(C, MapValProp);
		AppendValue<int32>(C, 2);
		AppendStringConst(C, "HeapAllocatedMapKeyAlpha_0123456789");
		C.Add(static_cast<uint8>(EX_IntConst));
		AppendValue<int32>(C, 101);
		AppendStringConst(C, "HeapAllocatedMapKeyBeta_9876543210");
		C.Add(static_cast<uint8>(EX_IntConst));
		AppendValue<int32>(C, 202);
		C.Add(static_cast<uint8>(EX_EndMapConst));
	});

	return true;
}

// ============================================================================
// 2. [P0] UComposableCameraModifierRuntimeState GenericProperty snapshots
//    always use a safe transient Shell UObject (no raw Malloc / DynamicPropertyStorage),
//    apply + restore cleanly, and clear/re-capture safely on layout hash change.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9ModifierGenericPropertyShellTest,
	"ComposableCameraSystem.Batch9.Runtime.ModifierRuntimeStateGenericPropertyUsesSafeShellAcrossContainerTypeChange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9ModifierGenericPropertyShellTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch9RuntimeTestsPrivate;

	FBatch9WorldScope Scope;
	UTEST_NOT_NULL("PCM spawned", Scope.PCM.Get());

	UClass* GenericNodeClass = UComposableCameraBatch9GenericPropNode::StaticClass();
#if WITH_EDITORONLY_DATA
	const int32 OrigSerial = GenericNodeClass->FieldPathSerialNumber;
	ON_SCOPE_EXIT
	{
		GenericNodeClass->FieldPathSerialNumber = OrigSerial;
	};
#endif

	const FProperty* IntListProp = FindFProperty<FProperty>(
		GenericNodeClass, GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9GenericPropNode, IntList));
	UTEST_NOT_NULL("IntList property found", IntListProp);
	{
		TArray<const FStructProperty*> Encountered;
		UTEST_FALSE("TArray<int32> IntList is non-object-referencing GenericProperty",
			IntListProp->ContainsObjectReference(Encountered));
	}

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch9GenericPropMod")));
	UComposableCameraBatch9GenericPropNode* TemplateNode =
		NewObject<UComposableCameraBatch9GenericPropNode>(TypeAsset.Get());
	TemplateNode->IntList = { 10, 20, 30 };

	TypeAsset->NodeTemplates = { TemplateNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	TypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	TypeAsset->FullExecChain = { Exec0 };
#if WITH_EDITOR
	TypeAsset->Build(false);
#endif

	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& Eval = CamInst->GetEvaluator();
	Eval.BindContext(Scope.PCM, CamInst.Get());
	Eval.BuildFromTypeAsset(TypeAsset.Get(), FComposableCameraParameterBlock{});

	UComposableCameraBatch9GenericPropNode* RuntimeNode =
		Cast<UComposableCameraBatch9GenericPropNode>(Eval.GetMutableCameraNodeUObject(0));
	UTEST_NOT_NULL("Runtime GenericPropNode created", RuntimeNode);
	UTEST_EQUAL("Initial IntList count == 3", RuntimeNode->IntList.Num(), 3);

	// Create ModifyExistingInstance modifier targeting IntList -> { 100, 200 } with a non-zero exit transition
	// so we also exercise SourceValue Shell capture.
	TStrongObjectPtr<UComposableCameraNodeModifierDataAsset> ModAsset(
		NewObject<UComposableCameraNodeModifierDataAsset>(GetTransientPackage()));
	ModAsset->ApplyMode = EComposableCameraModifierApplyMode::ModifyExistingInstance;
	UComposableCameraModifierTransitionBase* ExitTransition =
		NewObject<UComposableCameraModifierTransitionBase>(ModAsset.Get());
	ExitTransition->BlendFunction = EComposableCameraModifierBlendFunction::Linear;
	ExitTransition->Duration = 0.5f;
	ExitTransition->DiscreteSwitchWeight = 0.5f;
	ModAsset->OverrideExitValueTransition = ExitTransition;

	UComposableCameraModifierBase* Mod = NewObject<UComposableCameraModifierBase>(ModAsset.Get());
	UComposableCameraBatch9GenericPropNode* ModTarget =
		NewObject<UComposableCameraBatch9GenericPropNode>(Mod);
	ModTarget->IntList = { 100, 200 };
	Mod->NodeClass = GenericNodeClass;
	Mod->NodeTemplate = ModTarget;
	Mod->OverrideProperties.Add(GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9GenericPropNode, IntList));
	ModAsset->Modifiers.Add(Mod);

	ComposableCameraModifier::T_EffectiveModifier EffectiveMods;
	ComposableCameraModifier::FModifierEntry Entry;
	Entry.Asset = ModAsset.Get();
	Entry.Modifier = Mod;
	EffectiveMods.FindOrAdd(GenericNodeClass).Add(
		GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9GenericPropNode, IntList), Entry);

	Eval.ReconcileInPlaceEffectiveModifiersFromAssets(EffectiveMods);
	UComposableCameraModifierRuntimeState* ModState = Eval.ModifierRuntimeState.Get();
	UTEST_NOT_NULL("ModifierRuntimeState created", ModState);
	UTEST_EQUAL("1 NodeState tracked", ModState->NodeStates.Num(), 1);
	UTEST_EQUAL("1 PropertyState tracked", ModState->NodeStates[0].Properties.Num(), 1);

	FComposableCameraModifierPropertyState& PropState = ModState->NodeStates[0].Properties[0];
	UTEST_EQUAL("IntList classified as GenericProperty",
		PropState.ValueKind, EComposableCameraModifierValueKind::GenericProperty);
	UTEST_TRUE("BaselineValue is valid", PropState.BaselineValue.bValid);
	UTEST_NOT_NULL("Non-object-referencing TArray<int32> snapshot stored in transient Shell ObjectValue",
		PropState.BaselineValue.ObjectValue.Get());
	UTEST_TRUE("Baseline Shell has RF_Transient", PropState.BaselineValue.ObjectValue->HasAnyFlags(RF_Transient));
	UTEST_EQUAL("Baseline Shell class matches node class",
		PropState.BaselineValue.ObjectValue->GetClass(), GenericNodeClass);

	const TArray<int32> ExpectedBaseline{ 10, 20, 30 };
	const TArray<int32> ExpectedOverride{ 100, 200 };

	if (const UComposableCameraBatch9GenericPropNode* BaselineShell =
		Cast<UComposableCameraBatch9GenericPropNode>(PropState.BaselineValue.ObjectValue.Get()))
	{
		UTEST_EQUAL("Baseline Shell captured exact IntList elements",
			BaselineShell->IntList, ExpectedBaseline);
	}

	// Tick to apply modifier -> IntList becomes { 100, 200 }.
	CamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	(void)CamInst->TickCamera(0.016f);
	UTEST_EQUAL("Modifier applied IntList == { 100, 200 }",
		RuntimeNode->IntList, ExpectedOverride);

	// Begin exit transition (with Duration=0.5s) so SourceValue captures a Shell snapshot of { 100, 200 }.
	ComposableCameraModifier::T_EffectiveModifier EmptyMods;
	Eval.ReconcileInPlaceEffectiveModifiersFromAssets(EmptyMods);
	UTEST_TRUE("SourceValue valid during exit transition", PropState.SourceValue.bValid);
	UTEST_NOT_NULL("SourceValue also uses safe Shell ObjectValue", PropState.SourceValue.ObjectValue.Get());

#if WITH_EDITORONLY_DATA
	// Simulate Blueprint recompile changing class layout hash (e.g. TArray<int32> -> TArray<FString>).
	// RevalidateNodePropertyBindings MUST safely clear SourceValue / CurrentValue and re-capture
	// BaselineValue into a fresh Shell without wild FMemory::Free or heap corruption.
	const UObject* OldBaselineShell = PropState.BaselineValue.ObjectValue.Get();
	++GenericNodeClass->FieldPathSerialNumber;
	ModState->RevalidateNodePropertyBindings(ModState->NodeStates[0], RuntimeNode);

	UTEST_FALSE("SourceValue cleared on class layout hash change", PropState.SourceValue.bValid);
	UTEST_NULL("SourceValue Shell released on class layout hash change", PropState.SourceValue.ObjectValue.Get());
	UTEST_TRUE("BaselineValue re-captured cleanly on class layout hash change", PropState.BaselineValue.bValid);
	UTEST_NOT_NULL("BaselineValue holds fresh transient Shell", PropState.BaselineValue.ObjectValue.Get());
	UTEST_TRUE("Old Baseline Shell replaced with fresh Shell",
		PropState.BaselineValue.ObjectValue.Get() != OldBaselineShell);
#endif

	// Complete exit transition -> RuntimeNode->IntList restores cleanly to baseline { 10, 20, 30 }.
	++GFrameCounter;
	(void)CamInst->TickCamera(0.6f);
	UTEST_EQUAL("Exiting modifier restored IntList to baseline { 10, 20, 30 }",
		RuntimeNode->IntList, ExpectedBaseline);
	UTEST_FALSE("All bindings pruned after exit", ModState->HasBindings());

	return true;
}

// ============================================================================
// 3. [P0] UComposableCameraTypeAsset safely handles duplicate InternalVariable /
//    ExposedVariable / ExposedParameter names with different non-POD USTRUCTs:
//    no check() crash, first-wins slot retains authored value without clobbering,
//    and Build() reports BuildStatus == Failed.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9DuplicateStructNamesTest,
	"ComposableCameraSystem.Batch9.Runtime.TypeAssetDuplicateVariableAndParameterNamesWithDifferentStructsSafe",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9DuplicateStructNamesTest::RunTest(const FString& /*Parameters*/)
{
	UScriptStruct* StructA = FComposableCameraBatch9NonPodStructA::StaticStruct();
	UScriptStruct* StructB = FComposableCameraBatch9NonPodStructB::StaticStruct();
	UTEST_FALSE("StructA is non-POD", IsBytewiseSafeStruct(StructA));
	UTEST_FALSE("StructB is non-POD", IsBytewiseSafeStruct(StructB));

	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch9DupStructs")));
	UComposableCameraBatch9DualStructNode* DualNode =
		NewObject<UComposableCameraBatch9DualStructNode>(TypeAsset.Get());
	DualNode->PinA.Tag = TEXT("FirstParam");
	DualNode->PinA.Count = 7;
	DualNode->PinB.Items = { TEXT("SecondItem") };
	DualNode->PinB.Note = TEXT("SecondParam");

	TypeAsset->NodeTemplates = { DualNode };
	TypeAsset->NodePinOverrides.AddDefaulted();
	{
		FComposableCameraPinOverride OvA;
		OvA.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinA);
		OvA.bHasDefaultOverride = true;
		OvA.DefaultValueOverride = TEXT("(Tag=\"FirstParam\",Count=7)");
		TypeAsset->NodePinOverrides[0].Overrides.Add(OvA);

		FComposableCameraPinOverride OvB;
		OvB.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinB);
		OvB.bHasDefaultOverride = true;
		OvB.DefaultValueOverride = TEXT("(Items=(\"SecondItem\"),Note=\"SecondParam\")");
		TypeAsset->NodePinOverrides[0].Overrides.Add(OvB);
	}

	TypeAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry Exec0;
	Exec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	Exec0.CameraNodeIndex = 0;
	TypeAsset->FullExecChain = { Exec0 };

	// InternalVariable "Config" = StructA (first-wins owner)
	{
		FComposableCameraInternalVariable VarA;
		VarA.VariableGuid = FGuid::NewGuid();
		VarA.VariableName = TEXT("Config");
		VarA.VariableType = EComposableCameraPinType::Struct;
		VarA.StructType = StructA;
		VarA.InitialValueString = TEXT("(Tag=\"AlphaInit\",Count=42)");
		VarA.bResetEveryFrame = false;
		TypeAsset->InternalVariables.Add(VarA);
	}
	// Duplicate InternalVariable "Config" = StructB (must be skipped safely)
	{
		FComposableCameraInternalVariable DupInternalVarB;
		DupInternalVarB.VariableGuid = FGuid::NewGuid();
		DupInternalVarB.VariableName = TEXT("Config");
		DupInternalVarB.VariableType = EComposableCameraPinType::Struct;
		DupInternalVarB.StructType = StructB;
		DupInternalVarB.InitialValueString = TEXT("(Items=(\"DupInternal\"),Note=\"BadInternal\")");
		DupInternalVarB.bResetEveryFrame = true;
		TypeAsset->InternalVariables.Add(DupInternalVarB);
	}
	// Colliding ExposedVariable "Config" = StructB (must be skipped safely without crashing or clobbering)
	{
		FComposableCameraInternalVariable ExpVarB;
		ExpVarB.VariableGuid = FGuid::NewGuid();
		ExpVarB.VariableName = TEXT("Config");
		ExpVarB.VariableType = EComposableCameraPinType::Struct;
		ExpVarB.StructType = StructB;
		ExpVarB.InitialValueString = TEXT("(Items=(\"ExposedItem\"),Note=\"BadExposed\")");
		ExpVarB.bResetEveryFrame = true;
		TypeAsset->ExposedVariables.Add(ExpVarB);
	}

	// Duplicate ExposedParameters both named "SharedParam" with different non-POD structs (StructA then StructB)
	{
		FComposableCameraExposedParameter ParamA;
		ParamA.ParameterName = TEXT("SharedParam");
		ParamA.PinType = EComposableCameraPinType::Struct;
		ParamA.StructType = StructA;
		ParamA.TargetNodeIndex = 0;
		ParamA.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinA);
		TypeAsset->ExposedParameters.Add(ParamA);

		FComposableCameraExposedParameter ParamB;
		ParamB.ParameterName = TEXT("SharedParam");
		ParamB.PinType = EComposableCameraPinType::Struct;
		ParamB.StructType = StructB;
		ParamB.TargetNodeIndex = 0;
		ParamB.TargetPinName = GET_MEMBER_NAME_CHECKED(UComposableCameraBatch9DualStructNode, PinB);
		TypeAsset->ExposedParameters.Add(ParamB);
	}

#if WITH_EDITOR
	TypeAsset->Build(false);
	UTEST_EQUAL("BuildStatus reports Failed for duplicate variable/parameter names",
		TypeAsset->BuildStatus, EComposableCameraBuildStatus::Failed);
	UTEST_TRUE("BuildMessages contains duplicate/collision errors", TypeAsset->BuildMessages.Num() >= 2);
#endif

	// Pass a caller ParameterBlock supplying "Config" as StructB (should NOT clobber InternalVariable StructA)
	// and omitting "SharedParam" (first-wins StructA default must survive intact).
	FComposableCameraParameterBlock CallerParams;
	{
		FComposableCameraBatch9NonPodStructB CallerValB;
		CallerValB.Items = { TEXT("CallerOverride") };
		CallerValB.Note = TEXT("ShouldNotClobber");
		CallerParams.SetStruct(TEXT("Config"), StructB, &CallerValB);
	}

	FComposableCameraRuntimeDataBlock DataBlock;
	TSharedPtr<const FComposableCameraCompiledLayout> CompiledLayout;
	TypeAsset->InstantiateCompiledDataBlock(DataBlock, CallerParams, &CompiledLayout);
	UTEST_TRUE("CompiledLayout valid after InstantiateCompiledDataBlock", CompiledLayout.IsValid());

	// 1. Verify "Config" variable slot is StructA and retained AlphaInit / 42 untouched.
	const int32* ConfigVarOffset = DataBlock.InternalVariableOffsets.Find(TEXT("Config"));
	UTEST_NOT_NULL("Config variable offset exists", ConfigVarOffset);
	if (ConfigVarOffset)
	{
		UTEST_TRUE("Config slot is a StructSlot", DataBlock.IsStructSlotOffset(*ConfigVarOffset));
		const FInstancedStruct* ConfigSlot = DataBlock.TryGetStructSlot(*ConfigVarOffset, StructA);
		UTEST_NOT_NULL("Config slot owns StructA (first-wins)", ConfigSlot);
		if (ConfigSlot)
		{
			const FComposableCameraBatch9NonPodStructA* ValA =
				ConfigSlot->GetPtr<FComposableCameraBatch9NonPodStructA>();
			UTEST_NOT_NULL("StructA pointer valid", ValA);
			if (ValA)
			{
				UTEST_EQUAL("Config.Tag preserved as AlphaInit", ValA->Tag, FString(TEXT("AlphaInit")));
				UTEST_EQUAL("Config.Count preserved as 42", ValA->Count, 42);
			}
		}
	}

	// 2. Verify "SharedParam" exposed parameter slot is StructA and retained FirstParam / 7 untouched.
	const int32* SharedParamOffset = DataBlock.ExposedParameterOffsets.Find(TEXT("SharedParam"));
	UTEST_NOT_NULL("SharedParam offset exists", SharedParamOffset);
	if (SharedParamOffset)
	{
		UTEST_TRUE("SharedParam slot is a StructSlot", DataBlock.IsStructSlotOffset(*SharedParamOffset));
		const FInstancedStruct* ParamSlot = DataBlock.TryGetStructSlot(*SharedParamOffset, StructA);
		UTEST_NOT_NULL("SharedParam slot owns StructA (first-wins)", ParamSlot);
		if (ParamSlot)
		{
			const FComposableCameraBatch9NonPodStructA* ValA =
				ParamSlot->GetPtr<FComposableCameraBatch9NonPodStructA>();
			UTEST_NOT_NULL("SharedParam StructA pointer valid", ValA);
			if (ValA)
			{
				UTEST_EQUAL("SharedParam.Tag preserved as FirstParam", ValA->Tag, FString(TEXT("FirstParam")));
				UTEST_EQUAL("SharedParam.Count preserved as 7", ValA->Count, 7);
			}
		}
	}

	// 3. Verify shadowed ExposedVariable "Config" (bResetEveryFrame=true) did NOT attach a reset op to owning InternalVariable.
	if (CompiledLayout.IsValid())
	{
		const bool bHasConfigResetOp = CompiledLayout->PerFrameVariableResetOps.ContainsByPredicate(
			[](const FComposableCameraCompiledResetOp& Op) { return Op.VariableName == TEXT("Config"); });
		UTEST_FALSE("Shadowed duplicate Config did not inject PerFrameVariableResetOp", bHasConfigResetOp);
	}

	return true;
}

// ============================================================================
// 4. [P1] FSubGraphNodeEvaluator::OnTick propagates LensViewConfig mutations
//    and bLastTickFramingFailed from child SubGraph back to parent evaluator.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch9SubGraphLensAndFramingTest,
	"ComposableCameraSystem.Batch9.Runtime.SubGraphPropagatesLensViewConfigAndFramingFailedToParentEvaluator",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch9SubGraphLensAndFramingTest::RunTest(const FString& /*Parameters*/)
{
	using namespace ComposableCameraBatch9RuntimeTestsPrivate;

	FBatch9WorldScope Scope;
	UTEST_NOT_NULL("World created", Scope.World.Get());

	// 1. Child SubGraph containing a node that mutates LensViewConfig and sets SetLastTickFramingFailed(true).
	TStrongObjectPtr<UComposableCameraTypeAsset> ChildAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch9SubGraphChild")));
	UComposableCameraBatch9LensAndFramingMutatorNode* ChildMutator =
		NewObject<UComposableCameraBatch9LensAndFramingMutatorNode>(ChildAsset.Get());
	ChildMutator->bMutateLens = true;
	ChildMutator->DesiredAspectRatio = 2.35f;
	ChildMutator->DesiredPostProcessBlendWeight = 0.65f;
	ChildMutator->bTriggerFramingFailed = true;

	ChildAsset->NodeTemplates = { ChildMutator };
	ChildAsset->NodePinOverrides.AddDefaulted();
	ChildAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry ChildExec0;
	ChildExec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	ChildExec0.CameraNodeIndex = 0;
	ChildAsset->FullExecChain = { ChildExec0 };
#if WITH_EDITOR
	ChildAsset->Build(false);
#endif

	// 2. Parent TypeAsset embedding ChildAsset via UComposableCameraSubGraphNode.
	TStrongObjectPtr<UComposableCameraTypeAsset> ParentAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), TEXT("DA_Batch9SubGraphParent")));
	UComposableCameraSubGraphNode* SubGraphNode =
		NewObject<UComposableCameraSubGraphNode>(ParentAsset.Get());
	SubGraphNode->SubGraphAsset = ChildAsset.Get();

	ParentAsset->NodeTemplates = { SubGraphNode };
	ParentAsset->NodePinOverrides.AddDefaulted();
	ParentAsset->ExecutionOrder = { 0 };
	FComposableCameraExecEntry ParentExec0;
	ParentExec0.EntryType = EComposableCameraExecEntryType::CameraNode;
	ParentExec0.CameraNodeIndex = 0;
	ParentAsset->FullExecChain = { ParentExec0 };
#if WITH_EDITOR
	ParentAsset->Build(false);
#endif

	// 3. Evaluate parent camera instance and verify LensViewConfig + bLastTickFramingFailed propagate!
	TStrongObjectPtr<UComposableCameraInstance> CamInst(NewObject<UComposableCameraInstance>(Scope.World));
	FComposableCameraEvaluator& ParentEval = CamInst->GetEvaluator();
	ParentEval.BindContext(Scope.PCM, CamInst.Get());
	ParentEval.BuildFromTypeAsset(ParentAsset.Get(), FComposableCameraParameterBlock{});
	ParentEval.BeginPlayEvaluator();

	UTEST_FALSE("Parent LensViewConfig.bConstrainAspectRatio starts false", ParentEval.LensViewConfig.bConstrainAspectRatio);
	UTEST_FALSE("Parent bLastTickFramingFailed starts false", ParentEval.bLastTickFramingFailed);

	CamInst->ForcePoses(FTransform::Identity);
	++GFrameCounter;
	(void)CamInst->TickCamera(0.016f);

	UTEST_TRUE("Parent LensViewConfig.bConstrainAspectRatio propagated as true",
		ParentEval.LensViewConfig.bConstrainAspectRatio);
	UTEST_TRUE("Parent LensViewConfig.AspectRatio propagated as 2.35f",
		FMath::IsNearlyEqual(ParentEval.LensViewConfig.AspectRatio, 2.35f, 1e-3f));
	UTEST_TRUE("Parent LensViewConfig.PostProcessBlendWeight propagated as 0.65f",
		FMath::IsNearlyEqual(ParentEval.LensViewConfig.PostProcessBlendWeight, 0.65f, 1e-3f));
	UTEST_TRUE("Parent LensViewConfig.bOverrideAspectRatioAxisConstraint propagated as true",
		ParentEval.LensViewConfig.bOverrideAspectRatioAxisConstraint);
	UTEST_EQUAL("Parent LensViewConfig.AspectRatioAxisConstraint propagated as MaintainXFOV",
		static_cast<EAspectRatioAxisConstraint>(ParentEval.LensViewConfig.AspectRatioAxisConstraint.GetValue()),
		AspectRatio_MaintainXFOV);
	UTEST_TRUE("Parent bLastTickFramingFailed propagated as true from child SubGraph",
		ParentEval.bLastTickFramingFailed);

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
