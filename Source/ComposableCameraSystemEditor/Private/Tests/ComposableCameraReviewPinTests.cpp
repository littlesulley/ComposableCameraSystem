// Copyright 2026 Sulley. All Rights Reserved.
#include "Tests/ComposableCameraReviewPinTestTypes.h"
#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraph.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Engine/DataTable.h"
#include "K2Node_ActivateComposableCamera.h"
#include "K2Node_ActivateComposableCameraFromDataTable.h"
#include "K2Node_AddCameraAction.h"
#include "K2Node_CustomEvent.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

void UComposableCameraReviewPinTestNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration Pin;
	Pin.PinName = TEXT("Payload");
	Pin.PinType = EComposableCameraPinType::Object;
	Pin.Direction = EComposableCameraPinDirection::Input;
	OutPins.Add(Pin);
}

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewPinRecompileTest,
	"ComposableCameraSystem.Editor.PinBindings.BlueprintRecompileInvalidatesLayout",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewPinRecompileTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraReviewPinTestNode::StaticClass(), GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("CCSReviewPinLayout")),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
	if (!TestNotNull(TEXT("Blueprint created"), Blueprint.Get())) return false;
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	UClass* OriginalClass = Blueprint->GeneratedClass;
	const auto* BeforeNode = Cast<UComposableCameraReviewPinTestNode>(OriginalClass->GetDefaultObject());
	const auto Before = BeforeNode->GetOrBuildPinBindings();
	TestEqual(TEXT("Unbacked declaration has no binding"), Before->InputBindings.Num(), 0);
	FEdGraphPinType ObjectType;
	ObjectType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ObjectType.PinSubCategoryObject = UObject::StaticClass();
	TestTrue(TEXT("Add actual Blueprint property"), FBlueprintEditorUtils::AddMemberVariable(Blueprint.Get(), TEXT("Payload"), ObjectType));
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	TestTrue(TEXT("UE recompiles the same class identity"), Blueprint->GeneratedClass == OriginalClass);
	const auto* AfterNode = Cast<UComposableCameraReviewPinTestNode>(Blueprint->GeneratedClass->GetDefaultObject());
	const auto After = AfterNode->GetOrBuildPinBindings();
	if (!TestEqual(TEXT("Recompiled property is discovered"), After->InputBindings.Num(), 1)) return false;
	TestTrue(TEXT("Binding uses current reflected property"), After->InputBindings[0].BackingProperty == FindFProperty<FProperty>(Blueprint->GeneratedClass, TEXT("Payload")));
	FBlueprintEditorUtils::RemoveMemberVariable(Blueprint.Get(), TEXT("Payload"));
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	const auto* RemovedNode = Cast<UComposableCameraReviewPinTestNode>(Blueprint->GeneratedClass->GetDefaultObject());
	TestEqual(TEXT("Removed field cannot remain in binding table"), RemovedNode->GetOrBuildPinBindings()->InputBindings.Num(), 0);
	TestEqual(TEXT("Retained table owner still has its snapshot"), After->InputBindings.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewK2PinIdentityTest,
	"ComposableCameraSystem.Editor.K2.DynamicPins.StaticNameCollision",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewK2PinIdentityTest::RunTest(const FString&)
{
	TStrongObjectPtr<UBlueprint> Blueprint(FKismetEditorUtilities::CreateBlueprint(UObject::StaticClass(), GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("CCSReviewK2Pins")), BPTYPE_Normal,
		UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
	UEdGraph* Graph = FBlueprintEditorUtils::CreateNewGraph(Blueprint.Get(), TEXT("Pins"), UEdGraph::StaticClass(), UEdGraphSchema_K2::StaticClass());
	FBlueprintEditorUtils::AddUbergraphPage(Blueprint.Get(), Graph);
	auto* Node = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(Node);
	Node->CreateNewGuid();
	Node->AllocateDefaultPins();
	auto* Asset = NewObject<UComposableCameraTypeAsset>(Node);
	FComposableCameraExposedParameter Parameter;
	Parameter.ParameterName = TEXT("PlayerIndex");
	Parameter.PinType = EComposableCameraPinType::Int32;
	Parameter.bRequired = true;
	Asset->ExposedParameters.Add(Parameter);
	Node->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = Asset;
	Node->PinDefaultValueChanged(Node->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));
	int32 ControlCount = 0;
	UEdGraphPin* ParameterPin = nullptr;
	for (UEdGraphPin* Pin : Node->Pins)
	{
		if (Pin->PinName == TEXT("PlayerIndex")) ++ControlCount;
		else if (Pin->Direction == EGPD_Input && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Int) ParameterPin = Pin;
	}
	TestEqual(TEXT("Control pin retains unique identity"), ControlCount, 1);
	if (!TestNotNull(TEXT("Separate parameter pin exists"), ParameterPin)) return false;
	Node->FindPinChecked(TEXT("PlayerIndex"))->DefaultValue = TEXT("2");
	ParameterPin->DefaultValue = TEXT("37");
	// Model an old saved node before reconstruction. Old fixed and dynamic
	// names overlap; migrate the actual dynamic pin, not the first name match.
	ParameterPin->PinName = TEXT("PlayerIndex");
	FindFProperty<FBoolProperty>(Node->GetClass(), TEXT("bDynamicPinsNamespaced"))->SetPropertyValue_InContainer(Node, false);
	auto* ValueNode = NewObject<UEdGraphNode>(Graph);
	Graph->AddNode(ValueNode);
	UEdGraphPin* ValuePin = ValueNode->CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Int, TEXT("Value"));
	ValuePin->MakeLinkTo(ParameterPin);
	Node->ReconstructNode();
	TestEqual(TEXT("Control default survives reconstruction"), Node->FindPinChecked(TEXT("PlayerIndex"))->DefaultValue, FString(TEXT("2")));
	UEdGraphPin* Migrated = Node->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("PlayerIndex")), EGPD_Input);
	if (!TestNotNull(TEXT("Legacy parameter got independent identity"), Migrated)) return false;
	TestEqual(TEXT("Legacy parameter default retained"), Migrated->DefaultValue, FString(TEXT("37")));
	TestTrue(TEXT("Legacy parameter link retained"), Migrated->LinkedTo.Contains(ValuePin));
	TestTrue(TEXT("Fixed control did not steal parameter link"), Node->FindPinChecked(TEXT("PlayerIndex"))->LinkedTo.IsEmpty());
	Asset->ExposedParameters.Reset();
	Node->ReconstructNode();
	TestNotNull(TEXT("Removing parameter retains fixed pin"), Node->FindPin(TEXT("PlayerIndex")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSReviewK2SplitPinMigrationTest,
	"ComposableCameraSystem.Editor.K2.DynamicPins.LegacySplitPinMigration",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSReviewK2SplitPinMigrationTest::RunTest(const FString&)
{
	TStrongObjectPtr<UEdGraphNode> Node(NewObject<UEdGraphNode>());
	UEdGraphPin* Root = Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Struct, TEXT("Offset"));
	UEdGraphPin* Child = Node->CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Real, TEXT("Offset_X"));
	Child->ParentPin = Root;
	Root->SubPins.Add(Child);
	Child->DefaultValue = TEXT("14.25");
	const FName Parameters[] = { TEXT("Offset") };
	ComposableCameraK2ParameterPins::MigrateLegacyPins(Node->Pins, Parameters, {});
	TestEqual(TEXT("Root identity migrated"), Root->PinName, ComposableCameraK2ParameterPins::PinName(TEXT("Offset")));
	TestEqual(TEXT("Split child identity migrated"), Child->PinName, ComposableCameraK2ParameterPins::PinName(TEXT("Offset_X")));
	TestEqual(TEXT("Child default retained"), Child->DefaultValue, FString(TEXT("14.25")));
	TestTrue(TEXT("Split ownership retained"), Child->ParentPin == Root && Root->SubPins.Contains(Child));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSPhase0DataTableK2OverrideAndEnumTest,
	"ComposableCameraSystem.Editor.Phase0.DataTableK2PreservesRowRequiredAndCompilesEnum",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSPhase0DataTableK2OverrideAndEnumTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	{
		FComposableCameraExposedParameter ReqFloat;
		ReqFloat.ParameterName = TEXT("Distance");
		ReqFloat.PinType = EComposableCameraPinType::Float;
		ReqFloat.bRequired = true;
		TypeAsset->ExposedParameters.Add(ReqFloat);

		FComposableCameraExposedParameter OptEnum;
		OptEnum.ParameterName = TEXT("Mode");
		OptEnum.PinType = EComposableCameraPinType::Enum;
		OptEnum.EnumType = StaticEnum<EComposableCameraPinType>();
		OptEnum.bRequired = true;
		TypeAsset->ExposedParameters.Add(OptEnum);
	}

	TStrongObjectPtr<UDataTable> Table(NewObject<UDataTable>(GetTransientPackage()));
	Table->RowStruct = FComposableCameraParameterTableRow::StaticStruct();
	FComposableCameraParameterTableRow Row;
	Row.CameraType = TypeAsset.Get();
	Row.Parameters.Values.Add(TEXT("Distance"), TEXT("250.0"));
	Table->AddRow(TEXT("DefaultShot"), Row);

	TStrongObjectPtr<UBlueprint> Blueprint(FKismetEditorUtilities::CreateBlueprint(
		AActor::StaticClass(), GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("CCSPhase0DataTableK2")),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
	UEdGraph* Graph = Blueprint->UbergraphPages.Num() > 0 ? Blueprint->UbergraphPages[0] : nullptr;
	if (!TestNotNull(TEXT("Ubergraph exists"), Graph)) return false;

	auto* DTNode = NewObject<UK2Node_ActivateComposableCameraFromDataTable>(Graph);
	Graph->AddNode(DTNode);
	DTNode->CreateNewGuid();
	DTNode->AllocateDefaultPins();
	DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName)->DefaultObject = Table.Get();
	DTNode->PinDefaultValueChanged(DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName));
	DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName)->DefaultValue = TEXT("DefaultShot");
	DTNode->PinDefaultValueChanged(DTNode->FindPinChecked(UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName));

	UEdGraphPin* DistPin = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Distance")), EGPD_Input);
	TestNotNull(TEXT("Required Distance pin created"), DistPin);
	if (DistPin)
	{
		TestEqual(TEXT("Autogenerated default matches seeded default"), DistPin->DefaultValue, DistPin->AutogeneratedDefaultValue);
	}

	UEdGraphPin* ModePin = DTNode->FindPin(ComposableCameraK2ParameterPins::PinName(TEXT("Mode")), EGPD_Input);
	if (TestNotNull(TEXT("Enum Mode pin created"), ModePin))
	{
		ModePin->DefaultValue = TEXT("Float");
	}

	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	TestTrue(TEXT("Blueprint with DataTable Enum override pin compiles cleanly"), Blueprint->Status != BS_Error);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSBatch1UnwiredCustomStructK2CompileTest,
	"ComposableCameraSystem.Batch1.Editor.K2.UnwiredCustomStructDynamicPinCompiles",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FCCSBatch1UnwiredCustomStructK2CompileTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
	FComposableCameraExposedParameter CustomStructParam;
	CustomStructParam.ParameterName = TEXT("CustomPayload");
	CustomStructParam.PinType = EComposableCameraPinType::Struct;
	CustomStructParam.StructType = FCCSK2CustomStructTestPayload::StaticStruct();
	CustomStructParam.bRequired = true;
	TypeAsset->ExposedParameters.Add(CustomStructParam);

	TStrongObjectPtr<UBlueprint> Blueprint(FKismetEditorUtilities::CreateBlueprint(
		AActor::StaticClass(), GetTransientPackage(),
		MakeUniqueObjectName(GetTransientPackage(), UBlueprint::StaticClass(), TEXT("CCSBatch1UnwiredCustomStructK2")),
		BPTYPE_Normal, UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass()));
	UEdGraph* Graph = Blueprint->UbergraphPages.Num() > 0 ? Blueprint->UbergraphPages[0] : nullptr;
	if (!TestNotNull(TEXT("Ubergraph exists"), Graph)) return false;

	auto* EntryEvent = NewObject<UK2Node_CustomEvent>(Graph);
	Graph->AddNode(EntryEvent);
	EntryEvent->CustomFunctionName = TEXT("TriggerCameraWithUnwiredStruct");
	EntryEvent->CreateNewGuid();
	EntryEvent->AllocateDefaultPins();

	auto* ActivateNode = NewObject<UK2Node_ActivateComposableCamera>(Graph);
	Graph->AddNode(ActivateNode);
	ActivateNode->CreateNewGuid();
	ActivateNode->AllocateDefaultPins();
	ActivateNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset)->DefaultObject = TypeAsset.Get();
	ActivateNode->PinDefaultValueChanged(ActivateNode->FindPinChecked(UK2Node_ActivateComposableCamera::PN_CameraTypeAsset));

	EntryEvent->FindPinChecked(UEdGraphSchema_K2::PN_Then)->MakeLinkTo(
		ActivateNode->FindPinChecked(UEdGraphSchema_K2::PN_Execute));

	UEdGraphPin* StructPin = ActivateNode->FindPin(
		ComposableCameraK2ParameterPins::PinName(TEXT("CustomPayload")), EGPD_Input);
	if (!TestNotNull(TEXT("Custom USTRUCT dynamic pin allocated"), StructPin)) return false;
	TestTrue(TEXT("Custom USTRUCT pin remains unwired"), StructPin->LinkedTo.IsEmpty());

	// Case 1: Unwired with empty/default pin string.
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	TestTrue(TEXT("Reachable K2 node with unwired empty custom USTRUCT pin compiles without wildcard error"),
		Blueprint->Status != BS_Error);

	// Case 2: Unwired with authored literal text.
	FCCSK2CustomStructTestPayload Authored;
	Authored.Weight = 4.5f;
	FCCSK2CustomStructTestPayload::StaticStruct()->ExportText(
		StructPin->DefaultValue, &Authored, nullptr, nullptr, PPF_None, nullptr);
	FKismetEditorUtilities::CompileBlueprint(Blueprint.Get());
	TestTrue(TEXT("Reachable K2 node with unwired authored custom USTRUCT pin compiles without wildcard error"),
		Blueprint->Status != BS_Error);

	return true;
}
#endif
