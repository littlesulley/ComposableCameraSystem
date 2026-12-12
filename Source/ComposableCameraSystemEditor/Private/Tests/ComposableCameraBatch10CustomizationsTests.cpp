// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Actions/ComposableCameraActionBase.h"
#include "AssetRegistry/AssetData.h"
#include "ComposableCameraK2ParameterPins.h"
#include "Curves/CurveFloat.h"
#include "Customizations/ComposableCameraInternalVariableCustomization.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DragAndDrop/AssetDragDropOp.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Actor.h"
#include "IDetailTreeNode.h"
#include "Input/DragAndDrop.h"
#include "Input/Events.h"
#include "IPropertyRowGenerator.h"
#include "IStructureDetailsView.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "Layout/Children.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Nodes/ComposableCameraBlueprintCameraNode.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "StructUtils/PropertyBag.h"
#include "TickableEditorObject.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectHash.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SWidget.h"

namespace
{
	template <typename TWidget>
	TSharedPtr<TWidget> FindFirstBatch10WidgetOfType(const TSharedPtr<SWidget>& Root, FName WidgetType)
	{
		if (!Root.IsValid())
		{
			return nullptr;
		}
		TSharedPtr<TWidget> Found;
		TFunction<void(const TSharedRef<SWidget>&)> Walk = [&](const TSharedRef<SWidget>& Widget)
		{
			if (Found.IsValid())
			{
				return;
			}
			if (Widget->GetType() == WidgetType)
			{
				Found = StaticCastSharedRef<TWidget>(Widget);
				return;
			}
			FChildren* Children = Widget->GetChildren();
			if (!Children)
			{
				return;
			}
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				Walk(Children->GetChildAt(Index));
			}
		};
		Walk(Root.ToSharedRef());
		return Found;
	}

	void ExpandAllBatch10TreeNodes(const TSharedRef<IPropertyRowGenerator>& Generator)
	{
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};
		for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
		{
			Visit(Root);
		}
	}

	void DestroyBatch10TransientPackage(UPackage*& Pkg)
	{
		if (!Pkg)
		{
			return;
		}
		TArray<UObject*> ObjectsInPkg;
		GetObjectsWithPackage(Pkg, ObjectsInPkg, /*bIncludeNestedObjects=*/true);
		for (UObject* Obj : ObjectsInPkg)
		{
			if (Obj)
			{
				Obj->ClearFlags(RF_Public | RF_Standalone);
				Obj->MarkAsGarbage();
			}
		}
		Pkg->ClearFlags(RF_Public | RF_Standalone);
		Pkg->MarkAsGarbage();
		Pkg = nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCCSExposedVariableNameLimitTest,
	"ComposableCameraSystem.Editor.Customizations.ExposedVariableNameLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSExposedVariableNameLimitTest::RunTest(const FString&)
{
	TStrongObjectPtr<UComposableCameraTypeAsset> Asset(NewObject<UComposableCameraTypeAsset>());
	Asset->ExposedVariables.AddDefaulted_GetRef().VariableName = TEXT("PublicInput");
	Asset->InternalVariables.AddDefaulted_GetRef().VariableName = TEXT("PrivateInput");
	FPropertyEditorModule& Module = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	const auto Rows = Module.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Rows->SetObjects({ Asset.Get() });

	TMap<FName, int32> Limits;
	TArray<TSharedRef<IDetailTreeNode>> Pending = Rows->GetRootTreeNodes();
	while (!Pending.IsEmpty())
	{
		const auto Row = Pending.Pop();
		TArray<TSharedRef<IDetailTreeNode>> Children;
		Row->GetChildren(Children, /*bInIgnoreVisibility=*/true);
		Pending.Append(Children);
		const auto Handle = Row->CreatePropertyHandle();
		if (!Handle || Handle->GetIndexInArray() != 0) continue;
		const auto NameHandle = Handle->GetChildHandle(
			GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, VariableName), /*bRecurse=*/false);
		FName Name;
		if (NameHandle && NameHandle->GetValue(Name) == FPropertyAccess::Success)
		{
			Limits.Add(Name, NameHandle->GetIntMetaData(TEXT("MaxLength")));
		}
	}

	const int32 PrefixLength = ComposableCameraK2ParameterPins::PinName(TEXT("X")).ToString().Len() - 1;
	UTEST_EQUAL("Both variable editors were inspected", Limits.Num(), 2);
	UTEST_EQUAL("Exposed variable reserves space for its K2 prefix",
		Limits.FindRef(TEXT("PublicInput")), NAME_SIZE - 1 - PrefixLength);
	UTEST_EQUAL("Internal variable keeps the default FName editor", Limits.FindRef(TEXT("PrivateInput")), 0);
	return true;
}

// ============================================================================
// [Cycle-10 P1] Both FComposableCameraInternalVariableCustomization and
// FComposableCameraParameterTableRowCustomization must remove stale container
// descriptors before AddProperty(..., bOverwrite=true), check CachedProperty &
// ValueTypeObject, and clear legacy fallback strings ONLY when SetValueStruct
// succeeds.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10StructPropertyBagContainerRebuildTest,
	"ComposableCameraSystem.Batch10.Editor.StructPropertyBagRebuildsContainerDescriptorAndPreservesFallbackOnFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10StructPropertyBagContainerRebuildTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized() || !GEditor || GEditor->IsTransactionActive())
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

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	UScriptStruct* ColorStruct = TBaseStructure<FLinearColor>::Get();
	UScriptStruct* Vec2Struct = TBaseStructure<FVector2D>::Get();
	UTEST_NOT_NULL("FLinearColor struct resolved", ColorStruct);
	UTEST_NOT_NULL("FVector2D struct resolved", Vec2Struct);

	auto ReadBagColor = [ColorStruct](const FInstancedPropertyBag& Bag, FName Name, FLinearColor& OutColor) -> bool
	{
		const auto Res = Bag.GetValueStruct(Name, ColorStruct);
		if (Res.HasValue() && Res.GetValue().IsValid() && Res.GetValue().GetScriptStruct() == ColorStruct)
		{
			OutColor = *reinterpret_cast<const FLinearColor*>(Res.GetValue().GetMemory());
			return true;
		}
		return false;
	};

	// ------------------------------------------------------------------------
	// Phase 1: FComposableCameraInternalVariableCustomization
	//   Seed InitialValueBag with Array<FLinearColor> + InitialValueString.
	// ------------------------------------------------------------------------
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Asset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transactional));
		FComposableCameraInternalVariable Var;
		Var.VariableGuid = FGuid::NewGuid();
		Var.VariableName = TEXT("ContainerStructVar");
		Var.VariableType = EComposableCameraPinType::Struct;
		Var.StructType = ColorStruct;
		Var.InitialValueBag.AddContainerProperty(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EPropertyBagContainerType::Array,
			EPropertyBagPropertyType::Struct,
			ColorStruct,
			/*bOverwrite=*/true);
		Var.InitialValueString = TEXT("(R=1.0,G=2.0,B=3.0,A=4.0)");
		Asset->InternalVariables.Add(MoveTemp(Var));

		const FPropertyBagPropertyDesc* SeedDesc = Asset->InternalVariables[0].InitialValueBag.FindPropertyDescByName(
			FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_NOT_NULL("InternalVar precondition: Array<Struct> descriptor seeded", SeedDesc);
		UTEST_TRUE("InternalVar precondition: descriptor has ContainerTypes.Num() > 0", SeedDesc->ContainerTypes.Num() > 0);
		UTEST_FALSE("InternalVar precondition: legacy InitialValueString populated",
			Asset->InternalVariables[0].InitialValueString.IsEmpty());

		TWeakPtr<FComposableCameraInternalVariableCustomization> WeakCustom;
		TSharedPtr<IPropertyRowGenerator> VarGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		VarGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraInternalVariable::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<FComposableCameraInternalVariableCustomization> Instance =
					MakeShared<FComposableCameraInternalVariableCustomization>();
				WeakCustom = Instance;
				return Instance;
			}));
		VarGen->SetObjects({ Asset.Get() });
		ExpandAllBatch10TreeNodes(VarGen.ToSharedRef());

		TSharedPtr<FComposableCameraInternalVariableCustomization> Custom = WeakCustom.Pin();
		UTEST_TRUE("InternalVar customization instantiated", Custom.IsValid());
		TSharedPtr<FStructOnScope> Scope = Custom->GetStructDefaultValueScopeForTesting();
		TSharedPtr<IStructureDetailsView> View = Custom->GetStructDefaultValueViewForTesting();
		UTEST_TRUE("InternalVar struct scope & view created", Scope.IsValid() && View.IsValid());

		// Hydrated from InitialValueString fallback because Array<Struct> did not match scalar Struct.
		const FLinearColor Hydrated = *reinterpret_cast<const FLinearColor*>(Scope->GetStructMemory());
		UTEST_TRUE("InternalVar scope hydrated R=1.0 from legacy string fallback", FMath::IsNearlyEqual(Hydrated.R, 1.0f, 1e-4f));
		UTEST_TRUE("InternalVar scope hydrated G=2.0 from legacy string fallback", FMath::IsNearlyEqual(Hydrated.G, 2.0f, 1e-4f));

		// Trigger struct edit in embedded IStructureDetailsView.
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->R = 77.f;
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->B = 88.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		const FPropertyBagPropertyDesc* UpdatedDesc = Asset->InternalVariables[0].InitialValueBag.FindPropertyDescByName(
			FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_NOT_NULL("InternalVar bag contains scalar Struct descriptor after edit", UpdatedDesc);
		UTEST_EQUAL("InternalVar descriptor ValueType is Struct",
			static_cast<int32>(UpdatedDesc->ValueType), static_cast<int32>(EPropertyBagPropertyType::Struct));
		UTEST_EQUAL("InternalVar descriptor ContainerTypes cleared (Num == 0)",
			static_cast<int32>(UpdatedDesc->ContainerTypes.Num()), 0);
		UTEST_EQUAL("InternalVar descriptor ValueTypeObject is FLinearColor",
			UpdatedDesc->ValueTypeObject.Get(), static_cast<const UObject*>(ColorStruct));
		UTEST_NOT_NULL("InternalVar descriptor CachedProperty is non-null", UpdatedDesc->CachedProperty);

		FLinearColor StoredColor = FLinearColor::Black;
		UTEST_TRUE("InternalVar SetValueStruct succeeded and readable",
			ReadBagColor(Asset->InternalVariables[0].InitialValueBag, FComposableCameraInternalVariable::InitialValuePropertyName, StoredColor));
		UTEST_TRUE("InternalVar stored edited R=77", FMath::IsNearlyEqual(StoredColor.R, 77.f, 1e-4f));
		UTEST_TRUE("InternalVar stored preserved G=2", FMath::IsNearlyEqual(StoredColor.G, 2.f, 1e-4f));
		UTEST_TRUE("InternalVar stored edited B=88", FMath::IsNearlyEqual(StoredColor.B, 88.f, 1e-4f));
		UTEST_TRUE("InternalVar legacy InitialValueString cleared after SetValueStruct success",
			Asset->InternalVariables[0].InitialValueString.IsEmpty());

		// Also verify wrong-struct scalar descriptor (FVector2D -> FLinearColor) is cleanly rebuilt and clears legacy string.
		Asset->InternalVariables[0].InitialValueBag.AddProperty(
			FComposableCameraInternalVariable::InitialValuePropertyName,
			EPropertyBagPropertyType::Struct,
			Vec2Struct,
			/*bOverwrite=*/true);
		Asset->InternalVariables[0].InitialValueString = TEXT("(R=9.0,G=8.0,B=7.0,A=6.0)");
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->A = 55.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		const FPropertyBagPropertyDesc* RebuiltDesc = Asset->InternalVariables[0].InitialValueBag.FindPropertyDescByName(
			FComposableCameraInternalVariable::InitialValuePropertyName);
		UTEST_NOT_NULL("InternalVar wrong-struct descriptor rebuilt", RebuiltDesc);
		UTEST_EQUAL("InternalVar rebuilt ValueTypeObject matches FLinearColor",
			RebuiltDesc->ValueTypeObject.Get(), static_cast<const UObject*>(ColorStruct));
		UTEST_TRUE("InternalVar rebuilt bag reads edited A=55",
			ReadBagColor(Asset->InternalVariables[0].InitialValueBag, FComposableCameraInternalVariable::InitialValuePropertyName, StoredColor)
			&& FMath::IsNearlyEqual(StoredColor.A, 55.f, 1e-4f));
		UTEST_TRUE("InternalVar legacy fallback cleared after wrong-struct rebuild success",
			Asset->InternalVariables[0].InitialValueString.IsEmpty());

		// Verify legacy fallback is preserved when the write is rejected (schema changed before refresh).
		Asset->InternalVariables[0].VariableType = EComposableCameraPinType::Float;
		Asset->InternalVariables[0].InitialValueString = TEXT("PreserveMeOnMismatch");
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));
		UTEST_EQUAL("InternalVar legacy fallback preserved when struct write is rejected",
			Asset->InternalVariables[0].InitialValueString, FString(TEXT("PreserveMeOnMismatch")));

		VarGen.Reset();
	}

	// ------------------------------------------------------------------------
	// Phase 2: FComposableCameraParameterTableRowCustomization
	//   Seed Wrapper->PropertyBag with Array<FLinearColor> + Values[ParamName].
	// ------------------------------------------------------------------------
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> CamAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		FComposableCameraExposedParameter StructParam;
		StructParam.ParameterName = TEXT("ContainerStructParam");
		StructParam.DisplayName = FText::FromString(TEXT("Container Struct Param"));
		StructParam.PinType = EComposableCameraPinType::Struct;
		StructParam.StructType = ColorStruct;
		CamAsset->ExposedParameters.Add(MoveTemp(StructParam));

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = CamAsset.Get();
		Profile->Camera.Parameters.PropertyBag.AddContainerProperty(
			TEXT("ContainerStructParam"),
			EPropertyBagContainerType::Array,
			EPropertyBagPropertyType::Struct,
			ColorStruct,
			/*bOverwrite=*/true);
		Profile->Camera.Parameters.Values.Add(TEXT("ContainerStructParam"), TEXT("(R=5.0,G=6.0,B=7.0,A=8.0)"));

		const FPropertyBagPropertyDesc* SeedDesc =
			Profile->Camera.Parameters.PropertyBag.FindPropertyDescByName(TEXT("ContainerStructParam"));
		UTEST_NOT_NULL("ParamTableRow precondition: Array<Struct> descriptor seeded", SeedDesc);
		UTEST_TRUE("ParamTableRow precondition: descriptor has ContainerTypes.Num() > 0", SeedDesc->ContainerTypes.Num() > 0);
		UTEST_TRUE("ParamTableRow precondition: legacy Values entry populated",
			Profile->Camera.Parameters.Values.Contains(TEXT("ContainerStructParam")));

		TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakCustom;
		TSharedPtr<IPropertyRowGenerator> ParamGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		ParamGen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		ParamGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<FComposableCameraParameterTableRowCustomization> Instance =
					MakeShared<FComposableCameraParameterTableRowCustomization>();
				WeakCustom = Instance;
				return Instance;
			}));
		ParamGen->SetObjects({ Profile.Get() });
		ExpandAllBatch10TreeNodes(ParamGen.ToSharedRef());

		TSharedPtr<FComposableCameraParameterTableRowCustomization> Custom = WeakCustom.Pin();
		UTEST_TRUE("ParamTableRow customization instantiated", Custom.IsValid());
		UTEST_EQUAL("ParamTableRow built 1 struct scope", Custom->GetStructScopesForTesting().Num(), 1);
		UTEST_EQUAL("ParamTableRow built 1 struct detail view", Custom->GetStructDetailViewsForTesting().Num(), 1);

		TSharedPtr<FStructOnScope> Scope = Custom->GetStructScopesForTesting()[0];
		TSharedPtr<IStructureDetailsView> View = Custom->GetStructDetailViewsForTesting()[0];
		UTEST_TRUE("ParamTableRow struct scope & view valid", Scope.IsValid() && View.IsValid());

		const FLinearColor Hydrated = *reinterpret_cast<const FLinearColor*>(Scope->GetStructMemory());
		UTEST_TRUE("ParamTableRow scope hydrated R=5.0 from legacy Values fallback", FMath::IsNearlyEqual(Hydrated.R, 5.0f, 1e-4f));

		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->R = 33.f;
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->A = 99.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));

		const FPropertyBagPropertyDesc* UpdatedDesc =
			Profile->Camera.Parameters.PropertyBag.FindPropertyDescByName(TEXT("ContainerStructParam"));
		UTEST_NOT_NULL("ParamTableRow bag contains scalar Struct descriptor after edit", UpdatedDesc);
		UTEST_EQUAL("ParamTableRow descriptor ValueType is Struct",
			static_cast<int32>(UpdatedDesc->ValueType), static_cast<int32>(EPropertyBagPropertyType::Struct));
		UTEST_EQUAL("ParamTableRow descriptor ContainerTypes cleared (Num == 0)",
			static_cast<int32>(UpdatedDesc->ContainerTypes.Num()), 0);
		UTEST_EQUAL("ParamTableRow descriptor ValueTypeObject is FLinearColor",
			UpdatedDesc->ValueTypeObject.Get(), static_cast<const UObject*>(ColorStruct));
		UTEST_NOT_NULL("ParamTableRow descriptor CachedProperty is non-null", UpdatedDesc->CachedProperty);

		FLinearColor StoredColor = FLinearColor::Black;
		UTEST_TRUE("ParamTableRow SetValueStruct succeeded and readable",
			ReadBagColor(Profile->Camera.Parameters.PropertyBag, TEXT("ContainerStructParam"), StoredColor));
		UTEST_TRUE("ParamTableRow stored edited R=33", FMath::IsNearlyEqual(StoredColor.R, 33.f, 1e-4f));
		UTEST_TRUE("ParamTableRow stored preserved G=6", FMath::IsNearlyEqual(StoredColor.G, 6.f, 1e-4f));
		UTEST_TRUE("ParamTableRow stored edited A=99", FMath::IsNearlyEqual(StoredColor.A, 99.f, 1e-4f));
		UTEST_FALSE("ParamTableRow legacy Values entry removed after SetValueStruct success",
			Profile->Camera.Parameters.Values.Contains(TEXT("ContainerStructParam")));

		// Verify stale struct view write is rejected by MatchesLiveSchema and preserves legacy Values fallback.
		CamAsset->ExposedParameters[0].PinType = EComposableCameraPinType::Float;
		CamAsset->ExposedParameters[0].StructType = nullptr;
		Profile->Camera.Parameters.Values.Add(TEXT("ContainerStructParam"), TEXT("KeepLegacyOnRejectedWrite"));
		reinterpret_cast<FLinearColor*>(Scope->GetStructMemory())->R = 123.f;
		View->GetOnFinishedChangingPropertiesDelegate().Broadcast(FPropertyChangedEvent(nullptr, EPropertyChangeType::ValueSet));
		UTEST_EQUAL("ParamTableRow legacy Values preserved when stale struct edit is rejected",
			Profile->Camera.Parameters.Values.FindRef(TEXT("ContainerStructParam")), FString(TEXT("KeepLegacyOnRejectedWrite")));
		UTEST_TRUE("ParamTableRow bag kept previous R=33 when stale struct edit was rejected",
			ReadBagColor(Profile->Camera.Parameters.PropertyBag, TEXT("ContainerStructParam"), StoredColor)
			&& FMath::IsNearlyEqual(StoredColor.R, 33.f, 1e-4f));

		ParamGen.Reset();
	}

	return true;
}

// ============================================================================
// [Cycle-10 P1] FComposableCameraParameterTableRowCustomization must:
//   1) Reject stale pre-refresh widget writes across deferred Undo/Redo when
//      CameraType or parameter schema changes (MatchesLiveSchema gate).
//   2) Fall back to AActor::StaticClass() (NOT UObject::StaticClass()) on
//      Mesh Layer Actor pins when WeakAllowedObjClass expires or is non-Actor,
//      keeping PropertyBag overrides readable via GetValueObject(Name, AActor).
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10ActorFallbackAndStaleUndoWriteTest,
	"ComposableCameraSystem.Batch10.Editor.ParameterTableRowActorFallbackUsesAActorAndRejectsStaleUndoSchemaWrite",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10ActorFallbackAndStaleUndoWriteTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized() || !GEditor || GEditor->IsTransactionActive())
	{
		return false;
	}

	UPackage* TempActorPkg = nullptr;
	UPackage* ActorNodePkg = nullptr;

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
		DestroyBatch10TransientPackage(TempActorPkg);
		DestroyBatch10TransientPackage(ActorNodePkg);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// ------------------------------------------------------------------------
	// Part 1: Deferred Undo switching CameraType (TypeAssetA <-> TypeAssetB)
	//   Invoking stale Bool checkbox / override toggle BEFORE ticking deferred
	//   refresh must NOT corrupt PropertyBag["ParamX"] = Float (5.0f).
	// ------------------------------------------------------------------------
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAssetA(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		{
			FComposableCameraExposedParameter FloatParam;
			FloatParam.ParameterName = TEXT("ParamX");
			FloatParam.DisplayName = FText::FromString(TEXT("Param X"));
			FloatParam.PinType = EComposableCameraPinType::Float;
			TypeAssetA->ExposedParameters.Add(MoveTemp(FloatParam));
		}

		TStrongObjectPtr<UComposableCameraTypeAsset> TypeAssetB(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		{
			FComposableCameraExposedParameter BoolParam;
			BoolParam.ParameterName = TEXT("ParamX");
			BoolParam.DisplayName = FText::FromString(TEXT("Param X"));
			BoolParam.PinType = EComposableCameraPinType::Bool;
			TypeAssetB->ExposedParameters.Add(MoveTemp(BoolParam));
		}

		TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		Profile->Type = EComposableCameraMeshProfileType::CameraType;
		Profile->Camera.CameraType = TypeAssetA.Get();
		Profile->Camera.Parameters.PropertyBag.AddProperty(TEXT("ParamX"), EPropertyBagPropertyType::Float);
		Profile->Camera.Parameters.PropertyBag.SetValueFloat(TEXT("ParamX"), 5.0f);

		// Record a real transaction switching CameraType from TypeAssetA -> TypeAssetB.
		{
			const FScopedTransaction Tx(FText::FromString(TEXT("SwitchCameraTypeAToB")));
			Profile->Modify();
			Profile->Camera.CameraType = TypeAssetB.Get();
		}
		UTEST_EQUAL("Precondition: CameraType is TypeAssetB before Undo",
			Profile->Camera.CameraType.LoadSynchronous(), TypeAssetB.Get());

		int32 RowsRefreshedCount = 0;
		TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Generator->OnRowsRefreshed().AddLambda([&RowsRefreshedCount]()
		{
			++RowsRefreshedCount;
		});
		Generator->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		Generator->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
		Generator->SetObjects({ Profile.Get() });

		auto CaptureParamXRow = [&](TSharedPtr<SCheckBox>& OutOverrideCheckBox, TSharedPtr<SCheckBox>& OutBoolValueCheckBox, TSharedPtr<SWidget>& OutValueWidget)
		{
			OutOverrideCheckBox.Reset();
			OutBoolValueCheckBox.Reset();
			OutValueWidget.Reset();
			TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
			{
				TArray<FString> Filters;
				Node->GetFilterStrings(Filters);
				if (Filters.Contains(TEXT("Param X")))
				{
					const FNodeWidgets Widgets = Node->CreateNodeWidgets();
					OutOverrideCheckBox = FindFirstBatch10WidgetOfType<SCheckBox>(Widgets.NameWidget, FName(TEXT("SCheckBox")));
					OutValueWidget = Widgets.ValueWidget;
					OutBoolValueCheckBox = FindFirstBatch10WidgetOfType<SCheckBox>(Widgets.ValueWidget, FName(TEXT("SCheckBox")));
				}
				TArray<TSharedRef<IDetailTreeNode>> Children;
				Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
				for (const TSharedRef<IDetailTreeNode>& Child : Children)
				{
					Visit(Child);
				}
			};
			for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
			{
				Visit(Root);
			}
		};

		TSharedPtr<SCheckBox> StaleOverrideCheckBox;
		TSharedPtr<SCheckBox> StaleBoolValueCheckBox;
		TSharedPtr<SWidget> InitialValueWidget;
		CaptureParamXRow(StaleOverrideCheckBox, StaleBoolValueCheckBox, InitialValueWidget);

		UTEST_TRUE("Precondition: Param X override checkbox captured for TypeAssetB", StaleOverrideCheckBox.IsValid());
		UTEST_TRUE("Precondition: Param X Bool value checkbox captured for TypeAssetB", StaleBoolValueCheckBox.IsValid());

		// Undo switches CameraType back to TypeAssetA (ParamX : Float = 5.0f) and queues deferred refresh.
		const int32 RefreshesBeforeUndo = RowsRefreshedCount;
		UTEST_TRUE("Undo reverts CameraType back to TypeAssetA", GEditor->UndoTransaction());
		UTEST_EQUAL("CameraType restored to TypeAssetA after Undo",
			Profile->Camera.CameraType.LoadSynchronous(), TypeAssetA.Get());

		// BEFORE ticking deferred refresh, invoke BOTH stale Bool value checkbox (SetParameterString)
		// and stale override checkbox (OnOverrideToggled): MatchesLiveSchema must reject both writes!
		StaleBoolValueCheckBox->ToggleCheckedState();
		StaleOverrideCheckBox->ToggleCheckedState();

		{
			const FPropertyBagPropertyDesc* DescAfterStale =
				Profile->Camera.Parameters.PropertyBag.FindPropertyDescByName(TEXT("ParamX"));
			UTEST_NOT_NULL("PropertyBag still contains ParamX after rejected stale writes", DescAfterStale);
			UTEST_EQUAL("Stale Bool widget write did NOT corrupt PropertyBag type away from Float",
				static_cast<int32>(DescAfterStale->ValueType), static_cast<int32>(EPropertyBagPropertyType::Float));
			const TValueOrError<float, EPropertyBagResult> FloatVal =
				Profile->Camera.Parameters.PropertyBag.GetValueFloat(TEXT("ParamX"));
			UTEST_TRUE("PropertyBag ParamX remains readable as Float", FloatVal.HasValue());
			UTEST_TRUE("PropertyBag ParamX preserved 5.0f after rejected stale writes",
				FMath::IsNearlyEqual(FloatVal.GetValue(), 5.0f, 1e-4f));
			UTEST_TRUE("Legacy Values map stayed empty after rejected stale writes",
				Profile->Camera.Parameters.Values.IsEmpty());
		}

		// Tick deferred refresh queued by HandlePostUndoRedo -> RequestForceRefresh.
		FTickableEditorObject::TickObjects(0.016f);
		UTEST_TRUE("PostUndoRedo on CameraType swap triggered deferred refresh", RowsRefreshedCount > RefreshesBeforeUndo);

		TSharedPtr<SCheckBox> RefreshedOverrideCheckBox;
		TSharedPtr<SCheckBox> RefreshedBoolValueCheckBox;
		TSharedPtr<SWidget> RefreshedValueWidget;
		CaptureParamXRow(RefreshedOverrideCheckBox, RefreshedBoolValueCheckBox, RefreshedValueWidget);
		UTEST_TRUE("Refreshed Param X row rebuilt value widget", RefreshedValueWidget.IsValid());
		UTEST_FALSE("Refreshed Param X row is no longer a Bool checkbox after reverting to TypeAssetA",
			RefreshedBoolValueCheckBox.IsValid());

		Generator.Reset();
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	}

	// ------------------------------------------------------------------------
	// Part 2: Expired WeakAllowedObjClass on Mesh Layer Actor pin falls back
	//   to AActor::StaticClass() (NOT UObject::StaticClass()), readable via
	//   Bag.GetValueObject(Name, AActor::StaticClass()).
	// ------------------------------------------------------------------------
	{
		const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
		TempActorPkg = CreatePackage(*(TEXT("/Temp/Batch10TempActorBP_") + UniqueId));
		TempActorPkg->SetFlags(RF_Transient);
		UBlueprint* TempActorBP = FKismetEditorUtilities::CreateBlueprint(
			AActor::StaticClass(),
			TempActorPkg,
			FName(*(TEXT("BP_Batch10TempActor_") + UniqueId)),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass());
		UTEST_NOT_NULL("TempActorBP created", TempActorBP);
		FKismetEditorUtilities::CompileBlueprint(TempActorBP);
		UClass* TempActorClass = TempActorBP->GeneratedClass;
		UTEST_NOT_NULL("TempActorClass compiled", TempActorClass);
		UTEST_FALSE("TempActorClass is non-native", TempActorClass->HasAnyClassFlags(CLASS_Native));
		UTEST_TRUE("TempActorClass derives from AActor", TempActorClass->IsChildOf(AActor::StaticClass()));

		ActorNodePkg = CreatePackage(*(TEXT("/Temp/Batch10ActorNodeBP_") + UniqueId));
		ActorNodePkg->SetFlags(RF_Transient);
		TStrongObjectPtr<UBlueprint> ActorNodeBP(FKismetEditorUtilities::CreateBlueprint(
			UComposableCameraBlueprintCameraNode::StaticClass(),
			ActorNodePkg,
			FName(*(TEXT("BP_Batch10ActorNode_") + UniqueId)),
			BPTYPE_Normal,
			UBlueprint::StaticClass(),
			UBlueprintGeneratedClass::StaticClass()));
		UTEST_NOT_NULL("ActorNodeBP created", ActorNodeBP.Get());

		FEdGraphPinType ActorPinVarType;
		ActorPinVarType.PinCategory = UEdGraphSchema_K2::PC_Object;
		ActorPinVarType.PinSubCategoryObject = TempActorClass;
		UTEST_TRUE("Added BP Actor variable to ActorNodeBP",
			FBlueprintEditorUtils::AddMemberVariable(ActorNodeBP.Get(), TEXT("TargetActor"), ActorPinVarType));
		FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(ActorNodeBP.Get(), TEXT("TargetActor"), /*bNewBlueprintOnly=*/false);
		FKismetEditorUtilities::CompileBlueprint(ActorNodeBP.Get());
		UTEST_NOT_NULL("ActorNodeBP GeneratedClass valid", ActorNodeBP->GeneratedClass.Get());

		TStrongObjectPtr<UComposableCameraTypeAsset> ActorTypeAsset(
			NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		UComposableCameraCameraNodeBase* ActorNodeTemplate =
			NewObject<UComposableCameraCameraNodeBase>(ActorTypeAsset.Get(), ActorNodeBP->GeneratedClass);
		UTEST_NOT_NULL("ActorNodeTemplate instantiated", ActorNodeTemplate);
		ActorTypeAsset->NodeTemplates.Add(ActorNodeTemplate);
		ActorTypeAsset->ExecutionOrder = { 0 };
		ActorTypeAsset->NodePinOverrides.SetNum(1);

		FComposableCameraExposedParameter ActorParam;
		ActorParam.ParameterName = TEXT("TargetActor");
		ActorParam.DisplayName = FText::FromString(TEXT("Target Actor"));
		ActorParam.PinType = EComposableCameraPinType::Actor;
		ActorParam.TargetNodeIndex = 0;
		ActorParam.TargetPinName = TEXT("TargetActor");
		ActorTypeAsset->ExposedParameters.Add(MoveTemp(ActorParam));

		TStrongObjectPtr<UComposableCameraMeshProfile> ActorProfile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		ActorProfile->Type = EComposableCameraMeshProfileType::CameraType;
		ActorProfile->Camera.CameraType = ActorTypeAsset.Get();

		TStrongObjectPtr<UComposableCameraMeshLayerSelection> Selection(
			NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional));
		Selection->Layer.Profile = ActorProfile.Get();
		Selection->Layer.ParameterOverrides.Values.Add(TEXT("TargetActor"), TEXT("LegacyActorFallback"));

		TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakCustom;
		TSharedPtr<IPropertyRowGenerator> LayerGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		LayerGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&WeakCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<FComposableCameraParameterTableRowCustomization> Instance =
					MakeShared<FComposableCameraParameterTableRowCustomization>();
				WeakCustom = Instance;
				return Instance;
			}));
		LayerGen->SetObjects({ Selection.Get() });

		TSharedPtr<SWidget> ActorEntryBox;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> VisitLayer = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!ActorEntryBox.IsValid())
			{
				TArray<FString> Filters;
				Node->GetFilterStrings(Filters);
				if (Filters.Contains(TEXT("Target Actor")))
				{
					const FNodeWidgets Widgets = Node->CreateNodeWidgets();
					ActorEntryBox = FindFirstBatch10WidgetOfType<SWidget>(Widgets.ValueWidget, FName(TEXT("SObjectPropertyEntryBox")));
				}
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				VisitLayer(Child);
			}
		};
		for (const TSharedRef<IDetailTreeNode>& Root : LayerGen->GetRootTreeNodes())
		{
			VisitLayer(Root);
		}

		TSharedPtr<FComposableCameraParameterTableRowCustomization> Custom = WeakCustom.Pin();
		UTEST_TRUE("Mesh Layer Actor customization instantiated", Custom.IsValid());
		UTEST_TRUE("Mesh Layer Actor row built SObjectPropertyEntryBox", ActorEntryBox.IsValid());
		TSharedPtr<SWidget> ActorDropTarget = FindFirstBatch10WidgetOfType<SWidget>(ActorEntryBox, FName(TEXT("SAssetDropTarget")));
		UTEST_TRUE("Mesh Layer Actor SObjectPropertyEntryBox has SAssetDropTarget", ActorDropTarget.IsValid());

		// Expire TempActorClass via GC while SObjectPropertyEntryBox and customization remain live.
		const TWeakObjectPtr<UClass> ExpiredActorClass(TempActorClass);
		TempActorClass = nullptr;
		TempActorBP = nullptr;
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
		DestroyBatch10TransientPackage(TempActorPkg);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
		UTEST_FALSE("Precondition: TempActorClass expired after GC", ExpiredActorClass.IsValid());

		TStrongObjectPtr<AActor> PlainActor(NewObject<AActor>(GetTransientPackage(), NAME_None, RF_Transient));
		UTEST_NOT_NULL("Transient plain AActor created", PlainActor.Get());

		// Dragging a plain AActor onto the expired non-native Actor picker must NOT crash (no UAF) and must reject drop.
		{
			const FAssetData PlainActorAssetData(PlainActor.Get());
			const FDragDropEvent DropEvent(FPointerEvent(), FAssetDragDropOp::New(PlainActorAssetData));
			ActorDropTarget->OnDragEnter(FGeometry(), DropEvent);
			const FReply DragOverReply = ActorDropTarget->OnDragOver(FGeometry(), DropEvent);
			UTEST_FALSE("Expired non-native Actor picker safely rejects plain AActor drag-over without UAF",
				DragOverReply.IsEventHandled());
			ActorDropTarget->OnDragLeave(DropEvent);
		}

		// Clearing override with expired WeakAllowedObjClass on an Actor pin must store AActor::StaticClass()
		// (NOT UObject::StaticClass()) so GetValueObject(Name, AActor::StaticClass()) succeeds!
		Custom->ApplyMeshLayerObjectOverrideForTesting(
			TEXT("TargetActor"),
			EComposableCameraPinType::Actor,
			ExpiredActorClass,
			/*bNonNativeAllowedClass=*/true,
			FAssetData());

		{
			const FComposableCameraExposedParameterValues& Overrides = Selection->Layer.ParameterOverrides;
			const FPropertyBagPropertyDesc* Desc = Overrides.PropertyBag.FindPropertyDescByName(TEXT("TargetActor"));
			UTEST_NOT_NULL("PropertyBag contains TargetActor descriptor after clear with expired class", Desc);
			UTEST_EQUAL("Actor pin fallback descriptor uses AActor::StaticClass() (NOT UObject::StaticClass())",
				Desc->ValueTypeObject.Get(), static_cast<const UObject*>(AActor::StaticClass()));
			const TValueOrError<UObject*, EPropertyBagResult> ReadActorRes =
				Overrides.PropertyBag.GetValueObject(TEXT("TargetActor"), AActor::StaticClass());
			UTEST_TRUE("Actor override is readable via Bag.GetValueObject(Name, AActor::StaticClass())",
				ReadActorRes.HasValue());
			UTEST_NULL("Cleared Actor override stores nullptr", ReadActorRes.GetValue());
			UTEST_FALSE("Legacy fallback removed after successful Actor PropertyBag write",
				Overrides.Values.Contains(TEXT("TargetActor")));
		}

		// Non-null AActor passed while non-native class is expired must be rejected (no type-safety bypass).
		Custom->ApplyMeshLayerObjectOverrideForTesting(
			TEXT("TargetActor"),
			EComposableCameraPinType::Actor,
			ExpiredActorClass,
			/*bNonNativeAllowedClass=*/true,
			FAssetData(PlainActor.Get()));
		{
			const TValueOrError<UObject*, EPropertyBagResult> ReadAfterRejected =
				Selection->Layer.ParameterOverrides.PropertyBag.GetValueObject(TEXT("TargetActor"), AActor::StaticClass());
			UTEST_TRUE("Actor override still readable after rejected non-native write", ReadAfterRejected.HasValue());
			UTEST_NULL("Expired non-native Actor override rejected unrelated plain AActor write", ReadAfterRejected.GetValue());
		}

		// Non-AActor WeakAllowedObjClass (e.g. UObject::StaticClass()) on an Actor pin must also clamp to AActor::StaticClass().
		Custom->ApplyMeshLayerObjectOverrideForTesting(
			TEXT("TargetActor"),
			EComposableCameraPinType::Actor,
			TWeakObjectPtr<UClass>(UObject::StaticClass()),
			/*bNonNativeAllowedClass=*/false,
			FAssetData(PlainActor.Get()));
		{
			const FPropertyBagPropertyDesc* Desc =
				Selection->Layer.ParameterOverrides.PropertyBag.FindPropertyDescByName(TEXT("TargetActor"));
			UTEST_NOT_NULL("PropertyBag descriptor exists after clamped Actor write", Desc);
			UTEST_EQUAL("Non-Actor AllowedObjClass clamped to AActor::StaticClass()",
				Desc->ValueTypeObject.Get(), static_cast<const UObject*>(AActor::StaticClass()));
			const TValueOrError<UObject*, EPropertyBagResult> ReadActorRes =
				Selection->Layer.ParameterOverrides.PropertyBag.GetValueObject(TEXT("TargetActor"), AActor::StaticClass());
			UTEST_TRUE("Clamped Actor override readable via GetValueObject(Name, AActor::StaticClass())",
				ReadActorRes.HasValue());
			UTEST_EQUAL("Clamped Actor override stored PlainActor",
				ReadActorRes.GetValue(), static_cast<UObject*>(PlainActor.Get()));
		}

		LayerGen.Reset();
		ActorNodeBP.Reset();
		ActorTypeAsset.Reset();
		ActorProfile.Reset();
		Selection.Reset();
	}

	return true;
}

// ============================================================================
// [Cycle-10 P1] SObjectPropertyEntryBox must pass only a native ancestor
// UClass* to AllowedClass (filtering Blueprint subclasses via weak
// OnShouldFilterAsset) so SPropertyEditorAsset never holds a dangling raw
// UBlueprintGeneratedClass* after Blueprint force-delete / unload + GC.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch10ObjectPropertyEntryBoxNativeClassGCTest,
	"ComposableCameraSystem.Batch10.Editor.ObjectPropertyEntryBoxUsesNativeAllowedClassSafeAfterBlueprintClassGC",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch10ObjectPropertyEntryBoxNativeClassGCTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized() || !GEditor || GEditor->IsTransactionActive())
	{
		return false;
	}

	UPackage* TempAssetPkg = nullptr;
	UPackage* ActionBPPkg = nullptr;

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
		DestroyBatch10TransientPackage(TempAssetPkg);
		DestroyBatch10TransientPackage(ActionBPPkg);
		CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	};

	const FString UniqueId = FGuid::NewGuid().ToString(EGuidFormats::Digits);

	// 1. Create a transient Blueprint UObject subclass BP_TempAsset_C.
	TempAssetPkg = CreatePackage(*(TEXT("/Temp/Batch10TempAssetBP_") + UniqueId));
	TempAssetPkg->SetFlags(RF_Transient);
	UBlueprint* TempAssetBP = FKismetEditorUtilities::CreateBlueprint(
		UObject::StaticClass(),
		TempAssetPkg,
		FName(*(TEXT("BP_Batch10TempAsset_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass());
	UTEST_NOT_NULL("TempAssetBP created", TempAssetBP);
	FKismetEditorUtilities::CompileBlueprint(TempAssetBP);
	UClass* TempAssetClass = TempAssetBP->GeneratedClass;
	UTEST_NOT_NULL("TempAssetClass compiled", TempAssetClass);
	UTEST_FALSE("TempAssetClass is non-native", TempAssetClass->HasAnyClassFlags(CLASS_Native));

	// 2. Create a Blueprint UComposableCameraActionBase exposing a BP_TempAsset_C* property ("Payload").
	ActionBPPkg = CreatePackage(*(TEXT("/Temp/Batch10TempActionBP_") + UniqueId));
	ActionBPPkg->SetFlags(RF_Transient);
	TStrongObjectPtr<UBlueprint> ActionBP(FKismetEditorUtilities::CreateBlueprint(
		UComposableCameraActionBase::StaticClass(),
		ActionBPPkg,
		FName(*(TEXT("BP_Batch10TempAction_") + UniqueId)),
		BPTYPE_Normal,
		UBlueprint::StaticClass(),
		UBlueprintGeneratedClass::StaticClass()));
	UTEST_NOT_NULL("ActionBP created", ActionBP.Get());

	FEdGraphPinType PayloadVarType;
	PayloadVarType.PinCategory = UEdGraphSchema_K2::PC_Object;
	PayloadVarType.PinSubCategoryObject = TempAssetClass;
	UTEST_TRUE("Added BP_TempAsset_C variable Payload to ActionBP",
		FBlueprintEditorUtils::AddMemberVariable(ActionBP.Get(), TEXT("Payload"), PayloadVarType));
	FBlueprintEditorUtils::SetBlueprintOnlyEditableFlag(ActionBP.Get(), TEXT("Payload"), /*bNewBlueprintOnly=*/false);
	FKismetEditorUtilities::CompileBlueprint(ActionBP.Get());
	UTEST_NOT_NULL("ActionBP GeneratedClass compiled", ActionBP->GeneratedClass.Get());

	const FObjectPropertyBase* PayloadProp = FindFProperty<FObjectPropertyBase>(ActionBP->GeneratedClass, TEXT("Payload"));
	UTEST_NOT_NULL("ActionBP GeneratedClass has Payload FObjectPropertyBase", PayloadProp);
	UTEST_EQUAL("Payload PropertyClass is TempAssetClass", PayloadProp->PropertyClass.Get(), TempAssetClass);
	UTEST_TRUE("Payload property is exposable by UComposableCameraActionTypeAsset",
		UComposableCameraActionTypeAsset::IsExposableProperty(PayloadProp));

	TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(
		NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	ActionAsset->ActionTemplate = NewObject<UComposableCameraActionBase>(ActionAsset.Get(), ActionBP->GeneratedClass);
	UTEST_NOT_NULL("ActionTemplate instantiated from ActionBP", ActionAsset->ActionTemplate.Get());

	TStrongObjectPtr<UComposableCameraMeshProfile> ActionProfile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
	ActionProfile->Type = EComposableCameraMeshProfileType::Action;
	ActionProfile->Action.ActionAsset = ActionAsset.Get();

	TStrongObjectPtr<UComposableCameraMeshLayerSelection> LayerSelection(
		NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional));
	LayerSelection->Layer.Profile = ActionProfile.Get();

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto FindPayloadEntryBox = [](const TSharedRef<IPropertyRowGenerator>& Gen) -> TSharedPtr<SWidget>
	{
		TSharedPtr<SWidget> EntryBox;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!EntryBox.IsValid())
			{
				TArray<FString> Filters;
				Node->GetFilterStrings(Filters);
				if (Filters.Contains(TEXT("Payload")))
				{
					const FNodeWidgets Widgets = Node->CreateNodeWidgets();
					EntryBox = FindFirstBatch10WidgetOfType<SWidget>(Widgets.ValueWidget, FName(TEXT("SObjectPropertyEntryBox")));
				}
			}
			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};
		for (const TSharedRef<IDetailTreeNode>& Root : Gen->GetRootTreeNodes())
		{
			Visit(Root);
		}
		return EntryBox;
	};

	// Build BOTH SObjectPropertyEntryBox sites while TempAssetClass is live:
	//   Site A: Action Profile Object picker (GetActionConfigPtr() && PinType == Object)
	//   Site B: Mesh Layer Object picker (MeshProfileHandle && PinType == Object)
	TSharedPtr<IPropertyRowGenerator> ActionGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	ActionGen->RegisterInstancedCustomPropertyLayout(
		UComposableCameraMeshProfile::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
	ActionGen->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
	ActionGen->SetObjects({ ActionProfile.Get() });

	TSharedPtr<IPropertyRowGenerator> LayerGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	LayerGen->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
	LayerGen->SetObjects({ LayerSelection.Get() });

	TSharedPtr<SWidget> ActionEntryBox = FindPayloadEntryBox(ActionGen.ToSharedRef());
	TSharedPtr<SWidget> LayerEntryBox = FindPayloadEntryBox(LayerGen.ToSharedRef());
	UTEST_TRUE("Action Profile Payload row built SObjectPropertyEntryBox", ActionEntryBox.IsValid());
	UTEST_TRUE("Mesh Layer Payload row built SObjectPropertyEntryBox", LayerEntryBox.IsValid());

	TSharedPtr<SWidget> ActionDropTarget = FindFirstBatch10WidgetOfType<SWidget>(ActionEntryBox, FName(TEXT("SAssetDropTarget")));
	TSharedPtr<SWidget> LayerDropTarget = FindFirstBatch10WidgetOfType<SWidget>(LayerEntryBox, FName(TEXT("SAssetDropTarget")));
	TSharedPtr<SWidget> ActionPropEditorAsset = FindFirstBatch10WidgetOfType<SWidget>(ActionEntryBox, FName(TEXT("SPropertyEditorAsset")));
	TSharedPtr<SWidget> LayerPropEditorAsset = FindFirstBatch10WidgetOfType<SWidget>(LayerEntryBox, FName(TEXT("SPropertyEditorAsset")));
	UTEST_TRUE("Action SObjectPropertyEntryBox contains SAssetDropTarget & SPropertyEditorAsset",
		ActionDropTarget.IsValid() && ActionPropEditorAsset.IsValid());
	UTEST_TRUE("Layer SObjectPropertyEntryBox contains SAssetDropTarget & SPropertyEditorAsset",
		LayerDropTarget.IsValid() && LayerPropEditorAsset.IsValid());

	TStrongObjectPtr<UCurveFloat> UnrelatedCurve(
		NewObject<UCurveFloat>(GetTransientPackage(), NAME_None, RF_Transient));

	// Before GC: OnShouldFilterAsset must ACCEPT a BP_TempAsset_C instance and REJECT an unrelated UCurveFloat.
	{
		UObject* MatchingInstance = NewObject<UObject>(GetTransientPackage(), TempAssetClass, NAME_None, RF_Transient);
		UTEST_NOT_NULL("Matching BP_TempAsset_C instance created", MatchingInstance);
		const FAssetData MatchingAssetData(MatchingInstance);
		const FAssetData UnrelatedAssetData(UnrelatedCurve.Get());

		const FDragDropEvent MatchingDrag(FPointerEvent(), FAssetDragDropOp::New(MatchingAssetData));
		const FDragDropEvent UnrelatedDrag(FPointerEvent(), FAssetDragDropOp::New(UnrelatedAssetData));

		ActionDropTarget->OnDragEnter(FGeometry(), MatchingDrag);
		UTEST_TRUE("Action picker accepts matching BP_TempAsset_C instance before GC",
			ActionDropTarget->OnDragOver(FGeometry(), MatchingDrag).IsEventHandled());
		ActionDropTarget->OnDragLeave(MatchingDrag);

		ActionDropTarget->OnDragEnter(FGeometry(), UnrelatedDrag);
		UTEST_FALSE("Action picker filters out unrelated UCurveFloat before GC",
			ActionDropTarget->OnDragOver(FGeometry(), UnrelatedDrag).IsEventHandled());
		ActionDropTarget->OnDragLeave(UnrelatedDrag);

		LayerDropTarget->OnDragEnter(FGeometry(), MatchingDrag);
		UTEST_TRUE("Mesh Layer picker accepts matching BP_TempAsset_C instance before GC",
			LayerDropTarget->OnDragOver(FGeometry(), MatchingDrag).IsEventHandled());
		LayerDropTarget->OnDragLeave(MatchingDrag);

		LayerDropTarget->OnDragEnter(FGeometry(), UnrelatedDrag);
		UTEST_FALSE("Mesh Layer picker filters out unrelated UCurveFloat before GC",
			LayerDropTarget->OnDragOver(FGeometry(), UnrelatedDrag).IsEventHandled());
		LayerDropTarget->OnDragLeave(UnrelatedDrag);

		MatchingInstance->ClearFlags(RF_Public | RF_Standalone);
		MatchingInstance->MarkAsGarbage();
	}

	// 3. Mark BP_TempAsset_C garbage and run full GC while BOTH SObjectPropertyEntryBox widgets remain live.
	const TWeakObjectPtr<UClass> WeakTempAssetClass(TempAssetClass);
	TempAssetClass = nullptr;
	TempAssetBP = nullptr;
	if (GEditor)
	{
		GEditor->ResetTransaction(FText::GetEmpty());
	}
	DestroyBatch10TransientPackage(TempAssetPkg);
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	UTEST_FALSE("BP_TempAsset_C collected by GC", WeakTempAssetClass.IsValid());

	// 4. Exercise SlatePrepass, Tick, drag-over, filter, and drop on BOTH widgets after BP_TempAsset_C is freed:
	//    must NOT UAF-crash and must reject all drops safely.
	TSharedRef<SBox> ActionHost = SNew(SBox)[ActionEntryBox.ToSharedRef()];
	TSharedRef<SBox> LayerHost = SNew(SBox)[LayerEntryBox.ToSharedRef()];
	ActionHost->SlatePrepass(1.0f);
	LayerHost->SlatePrepass(1.0f);
	ActionEntryBox->Tick(FGeometry(), 0.0, 0.016f);
	ActionPropEditorAsset->Tick(FGeometry(), 0.0, 0.016f);
	LayerEntryBox->Tick(FGeometry(), 0.0, 0.016f);
	LayerPropEditorAsset->Tick(FGeometry(), 0.0, 0.016f);

	const FAssetData PostGcAssetData(UnrelatedCurve.Get());
	const FDragDropEvent PostGcDrag(FPointerEvent(), FAssetDragDropOp::New(PostGcAssetData));

	ActionDropTarget->OnDragEnter(FGeometry(), PostGcDrag);
	const FReply ActionDragOver = ActionDropTarget->OnDragOver(FGeometry(), PostGcDrag);
	const FReply ActionDrop = ActionDropTarget->OnDrop(FGeometry(), PostGcDrag);
	UTEST_FALSE("Action SObjectPropertyEntryBox rejects drag-over safely after BP class GC (zero UAF)",
		ActionDragOver.IsEventHandled());
	UTEST_FALSE("Action SObjectPropertyEntryBox rejects drop safely after BP class GC (zero UAF)",
		ActionDrop.IsEventHandled());

	LayerDropTarget->OnDragEnter(FGeometry(), PostGcDrag);
	const FReply LayerDragOver = LayerDropTarget->OnDragOver(FGeometry(), PostGcDrag);
	const FReply LayerDrop = LayerDropTarget->OnDrop(FGeometry(), PostGcDrag);
	UTEST_FALSE("Mesh Layer SObjectPropertyEntryBox rejects drag-over safely after BP class GC (zero UAF)",
		LayerDragOver.IsEventHandled());
	UTEST_FALSE("Mesh Layer SObjectPropertyEntryBox rejects drop safely after BP class GC (zero UAF)",
		LayerDrop.IsEventHandled());

	UTEST_TRUE("Action Profile parameters stayed clean after post-GC rejected drop",
		ActionProfile->Action.Parameters.IsEmpty());
	UTEST_TRUE("Mesh Layer overrides stayed clean after post-GC rejected drop",
		LayerSelection->Layer.ParameterOverrides.IsEmpty());

	ActionGen.Reset();
	LayerGen.Reset();
	ActionBP.Reset();
	ActionAsset.Reset();
	ActionProfile.Reset();
	LayerSelection.Reset();

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
