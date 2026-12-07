// Copyright 2026 Sulley. All Rights Reserved.

#include "Customizations/ComposableCameraInternalVariableCustomization.h"

#include "Customizations/ComposableCameraStringValueWidgets.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "EdGraphSchema_K2.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailChildrenBuilder.h"
#include "IPropertyUtilities.h"
#include "IStructureDetailsView.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectIterator.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraInternalVariableCustomization"

TSharedRef<IPropertyTypeCustomization> FComposableCameraInternalVariableCustomization::MakeInstance()
{
	return MakeShared<FComposableCameraInternalVariableCustomization>();
}

void FComposableCameraInternalVariableCustomization::Register(FPropertyEditorModule& PropertyEditorModule)
{
	PropertyEditorModule.RegisterCustomPropertyTypeLayout(
		FComposableCameraInternalVariable::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraInternalVariableCustomization::MakeInstance));
}

void FComposableCameraInternalVariableCustomization::Unregister(FPropertyEditorModule& PropertyEditorModule)
{
	if (UObjectInitialized())
	{
		PropertyEditorModule.UnregisterCustomPropertyTypeLayout(FComposableCameraInternalVariable::StaticStruct()->GetFName());
	}
}

void FComposableCameraInternalVariableCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> PropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& Utils)
{
	StructHandle = PropertyHandle;
	PropertyUtilities = Utils.GetPropertyUtilities();

	TSharedPtr<IPropertyHandle> NameHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, VariableName));

	HeaderRow.NameContent()
		[PropertyHandle->CreatePropertyNameWidget()]
		.ValueContent()
		.MinDesiredWidth(120.f)
		[NameHandle.IsValid() ? NameHandle->CreatePropertyValueWidget() : SNullWidget::NullWidget];
}

void FComposableCameraInternalVariableCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> PropertyHandle,
	IDetailChildrenBuilder& ChildBuilder,
	IPropertyTypeCustomizationUtils& Utils)
{
	TSharedPtr<IPropertyHandle> TypeHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, VariableType));
	TSharedPtr<IPropertyHandle> StructTypeHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, StructType));
	TSharedPtr<IPropertyHandle> EnumTypeHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, EnumType));
	TSharedPtr<IPropertyHandle> InitialValueBagHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, InitialValueBag));
	TSharedPtr<IPropertyHandle> InitialValueStringHandle =
		PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, InitialValueString));

	const TWeakPtr<IPropertyUtilities> WeakUtils = PropertyUtilities;
	auto BindRefreshOnChange = [&WeakUtils](const TSharedPtr<IPropertyHandle>& Handle)
	{
		if (Handle.IsValid())
		{
			Handle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakUtils]()
			{
				if (const TSharedPtr<IPropertyUtilities> PinnedUtils = WeakUtils.Pin())
				{
					PinnedUtils->ForceRefresh();
				}
			}));
		}
	};

	BindRefreshOnChange(TypeHandle);
	BindRefreshOnChange(StructTypeHandle);
	BindRefreshOnChange(EnumTypeHandle);

	uint32 NumChildren = 0;
	PropertyHandle->GetNumChildren(NumChildren);

	for (uint32 i = 0; i < NumChildren; ++i)
	{
		TSharedPtr<IPropertyHandle> ChildHandle = PropertyHandle->GetChildHandle(i);
		if (!ChildHandle.IsValid() || !ChildHandle->GetProperty())
		{
			continue;
		}

		const FName PropName = ChildHandle->GetProperty()->GetFName();
		if (PropName == GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, VariableGuid)
			|| PropName == GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, VariableName)
			|| PropName == GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, InitialValueString))
		{
			continue;
		}

		if (PropName == GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, EnumType))
		{
			ChildBuilder.AddCustomRow(LOCTEXT("EnumTypeSearchText", "Enum Type"))
				.NameContent()
				[ChildHandle->CreatePropertyNameWidget()]
				.ValueContent()
				.MinDesiredWidth(200.f)
				.MaxDesiredWidth(600.f)
				[BuildEnumTypePicker(EnumTypeHandle)];
			continue;
		}

		if (PropName == GET_MEMBER_NAME_CHECKED(FComposableCameraInternalVariable, InitialValueBag))
		{
			EComposableCameraPinType PinType = EComposableCameraPinType::Float;
			if (TypeHandle.IsValid())
			{
				uint8 TypeByte = 0;
				TypeHandle->GetValue(TypeByte);
				PinType = static_cast<EComposableCameraPinType>(TypeByte);
			}

			UScriptStruct* CurrentStructType = nullptr;
			if (StructTypeHandle.IsValid())
			{
				UObject* ObjValue = nullptr;
				StructTypeHandle->GetValue(ObjValue);
				CurrentStructType = Cast<UScriptStruct>(ObjValue);
			}

			UEnum* CurrentEnumType = nullptr;
			if (EnumTypeHandle.IsValid())
			{
				UObject* ObjValue = nullptr;
				EnumTypeHandle->GetValue(ObjValue);
				CurrentEnumType = Cast<UEnum>(ObjValue);
			}

			if (PinType == EComposableCameraPinType::Struct && CurrentStructType)
			{
				BuildStructDefaultValueRows(ChildBuilder, PropertyHandle, InitialValueBagHandle, InitialValueStringHandle, CurrentStructType);
			}
			else
			{
				ChildBuilder.AddCustomRow(LOCTEXT("InitialValueSearchText", "Initial Value"))
					.NameContent()
					[
						SNew(STextBlock)
						.Text(LOCTEXT("InitialValueLabel", "Initial Value"))
						.Font(IDetailLayoutBuilder::GetDetailFont())
					]
					.ValueContent()
					.MinDesiredWidth(200.f)
					.MaxDesiredWidth(600.f)
					[BuildTypedDefaultValueWidget(PropertyHandle, InitialValueBagHandle, InitialValueStringHandle, PinType, CurrentStructType, CurrentEnumType)];
			}
			continue;
		}

		ChildBuilder.AddProperty(ChildHandle.ToSharedRef());
	}
}

TSharedRef<SWidget> FComposableCameraInternalVariableCustomization::BuildTypedDefaultValueWidget(
	TSharedPtr<IPropertyHandle> VarHandle,
	TSharedPtr<IPropertyHandle> BagHandle,
	TSharedPtr<IPropertyHandle> LegacyStringHandle,
	EComposableCameraPinType PinType,
	UScriptStruct* StructType,
	UEnum* EnumType)
{
	if (!VarHandle.IsValid() || !BagHandle.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	auto GetValueString = [VarHandle]() -> FString
	{
		if (VarHandle.IsValid() && VarHandle->IsValidHandle())
		{
			TArray<void*> RawData;
			VarHandle->AccessRawData(RawData);
			if (RawData.Num() == 1 && RawData[0])
			{
				return static_cast<const FComposableCameraInternalVariable*>(RawData[0])->GetInitialValueAsString();
			}
		}
		return FString();
	};

	auto SetValueString = [VarHandle, BagHandle, LegacyStringHandle, PinType, StructType, EnumType](const FString& NewValue)
	{
		if (!VarHandle.IsValid() || !VarHandle->IsValidHandle() || !BagHandle.IsValid() || !BagHandle->IsValidHandle())
		{
			return;
		}
		TArray<void*> RawData;
		VarHandle->AccessRawData(RawData);
		if (RawData.Num() != 1 || !RawData[0])
		{
			return;
		}
		FComposableCameraInternalVariable* Var = static_cast<FComposableCameraInternalVariable*>(RawData[0]);

		const FScopedTransaction Transaction(LOCTEXT("EditInternalVarInitialValue", "Edit Variable Initial Value"));
		BagHandle->NotifyPreChange();
		if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyPreChange();
		if (UE::ComposableCameras::ExposedBag::SetBagValueFromString(
			Var->InitialValueBag,
			FComposableCameraInternalVariable::InitialValuePropertyName,
			PinType,
			StructType,
			EnumType,
			NewValue))
		{
			Var->InitialValueString.Reset();
		}
		else
		{
			Var->InitialValueString = NewValue;
		}
		BagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		BagHandle->NotifyFinishedChangingProperties();
		if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyFinishedChangingProperties();
	};

	return ComposableCameraStringValueWidgets::BuildTypedStringValueWidget(
		PinType,
		StructType,
		EnumType,
		MoveTemp(GetValueString),
		MoveTemp(SetValueString),
		LOCTEXT("ActorObjectNotSupported", "Actor/Object cannot be set as a default value."),
		LOCTEXT("DelegateNoDefault", "Delegate parameters are bound at activation time."),
		LOCTEXT("EnumTypeMissing", "Set an Enum Type to enable selection."));
}

void FComposableCameraInternalVariableCustomization::BuildStructDefaultValueRows(
	IDetailChildrenBuilder& ChildBuilder,
	TSharedPtr<IPropertyHandle> VarHandle,
	TSharedPtr<IPropertyHandle> BagHandle,
	TSharedPtr<IPropertyHandle> LegacyStringHandle,
	UScriptStruct* InStructType)
{
	if (!VarHandle.IsValid() || !BagHandle.IsValid() || !InStructType)
	{
		return;
	}

	StructDefaultValueScope = MakeShared<FStructOnScope>(InStructType);

	{
		TArray<void*> RawData;
		VarHandle->AccessRawData(RawData);
		if (RawData.Num() == 1 && RawData[0])
		{
			const FComposableCameraInternalVariable* Var = static_cast<const FComposableCameraInternalVariable*>(RawData[0]);
			bool bLoadedFromBag = false;
			if (Var->HasTypedInitialValue())
			{
				if (auto R = Var->InitialValueBag.GetValueStruct(FComposableCameraInternalVariable::InitialValuePropertyName, InStructType);
					R.HasValue() && R.GetValue().IsValid() && R.GetValue().GetScriptStruct() == InStructType)
				{
					InStructType->CopyScriptStruct(StructDefaultValueScope->GetStructMemory(), R.GetValue().GetMemory());
					bLoadedFromBag = true;
				}
			}
			if (!bLoadedFromBag && !Var->InitialValueString.IsEmpty())
			{
				InStructType->ImportText(
					*Var->InitialValueString,
					StructDefaultValueScope->GetStructMemory(),
					/*OwnerObject=*/nullptr,
					PPF_None,
					GLog,
					InStructType->GetName(),
					/*bAllowNativeOverride=*/true);
			}
		}
	}

	FPropertyEditorModule& PropertyModule =
		FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");

	FDetailsViewArgs ViewArgs;
	ViewArgs.bHideSelectionTip = true;
	ViewArgs.bAllowSearch = false;
	ViewArgs.bShowOptions = false;
	ViewArgs.bShowPropertyMatrixButton = false;
	ViewArgs.bShowKeyablePropertiesOption = false;
	ViewArgs.bShowAnimatedPropertiesOption = false;
	ViewArgs.bShowScrollBar = false;

	FStructureDetailsViewArgs StructViewArgs;
	StructDefaultValueView = PropertyModule.CreateStructureDetailView(ViewArgs, StructViewArgs, StructDefaultValueScope);

	TWeakPtr<FStructOnScope> WeakScope = StructDefaultValueScope;
	StructDefaultValueView->GetOnFinishedChangingPropertiesDelegate().AddLambda(
		[WeakScope, VarHandle, BagHandle, LegacyStringHandle, InStructType](const FPropertyChangedEvent&)
		{
			TSharedPtr<FStructOnScope> ScopePinned = WeakScope.Pin();
			if (!ScopePinned.IsValid()
				|| !VarHandle.IsValid() || !VarHandle->IsValidHandle()
				|| !BagHandle.IsValid() || !BagHandle->IsValidHandle())
			{
				return;
			}
			TArray<void*> RawData;
			VarHandle->AccessRawData(RawData);
			if (RawData.Num() != 1 || !RawData[0])
			{
				return;
			}
			FComposableCameraInternalVariable* Var = static_cast<FComposableCameraInternalVariable*>(RawData[0]);

			const FScopedTransaction Transaction(LOCTEXT("EditInternalVarStructInitialValue", "Edit Variable Struct Initial Value"));
			BagHandle->NotifyPreChange();
			if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyPreChange();
			if (!Var->HasTypedInitialValue())
			{
				Var->InitialValueBag.AddProperty(
					FComposableCameraInternalVariable::InitialValuePropertyName,
					EPropertyBagPropertyType::Struct,
					InStructType,
					/*bOverwrite=*/true);
			}
			Var->InitialValueBag.SetValueStruct(
				FComposableCameraInternalVariable::InitialValuePropertyName,
				FConstStructView(InStructType, ScopePinned->GetStructMemory()));
			Var->InitialValueString.Reset();
			BagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
			if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
			BagHandle->NotifyFinishedChangingProperties();
			if (LegacyStringHandle.IsValid()) LegacyStringHandle->NotifyFinishedChangingProperties();
		});

	TSharedPtr<SWidget> ViewWidget = StructDefaultValueView->GetWidget();

	ChildBuilder.AddCustomRow(LOCTEXT("StructInitialValueSearch", "Initial Value"))
		.WholeRowContent()
		.MinDesiredWidth(300.f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 2.f, 0.f, 4.f)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("StructInitialValueLabel", "Initial Value"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[ViewWidget.IsValid() ? ViewWidget.ToSharedRef() : SNullWidget::NullWidget]
		];
}

TSharedRef<SWidget> FComposableCameraInternalVariableCustomization::BuildEnumTypePicker(TSharedPtr<IPropertyHandle> EnumTypeHandle)
{
	if (!EnumTypeHandle.IsValid())
	{
		return SNullWidget::NullWidget;
	}

	return SNew(SComboButton)
		.ContentPadding(FMargin(4.f, 1.f))
		.OnGetMenuContent_Lambda([EnumTypeHandle]()
		{
			return BuildEnumTypeMenu(EnumTypeHandle);
		})
		.ButtonContent()
		[
			SNew(STextBlock)
			.Font(IDetailLayoutBuilder::GetDetailFont())
			.Text_Lambda([EnumTypeHandle]()
			{
				return GetEnumTypeButtonText(EnumTypeHandle);
			})
		];
}

TSharedRef<SWidget> FComposableCameraInternalVariableCustomization::BuildEnumTypeMenu(TSharedPtr<IPropertyHandle> EnumTypeHandle)
{
	FMenuBuilder MenuBuilder(/*bShouldCloseWindowAfterMenuSelection=*/true, nullptr);

	MenuBuilder.AddMenuEntry(
		LOCTEXT("EnumTypeNone", "None"),
		LOCTEXT("EnumTypeNoneTooltip", "Clear the selected enum type."),
		FSlateIcon(),
		FUIAction(FExecuteAction::CreateLambda([EnumTypeHandle]()
		{
			if (EnumTypeHandle.IsValid() && EnumTypeHandle->IsValidHandle())
			{
				EnumTypeHandle->SetValue(static_cast<UObject*>(nullptr));
			}
		})));

	MenuBuilder.AddMenuSeparator();

	TArray<UEnum*> SortedEnums;
	for (TObjectIterator<UEnum> It; It; ++It)
	{
		UEnum* EnumCandidate = *It;
		if (EnumCandidate && UEdGraphSchema_K2::IsAllowableBlueprintVariableType(EnumCandidate))
		{
			SortedEnums.Add(EnumCandidate);
		}
	}

	SortedEnums.Sort([](const UEnum& A, const UEnum& B)
	{
		return A.GetName().Compare(B.GetName(), ESearchCase::IgnoreCase) < 0;
	});

	for (UEnum* EnumValue : SortedEnums)
	{
		MenuBuilder.AddMenuEntry(
			FText::FromString(EnumValue->GetName()),
			FText::FromString(EnumValue->GetPathName()),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([EnumTypeHandle, EnumValue]()
			{
				if (EnumTypeHandle.IsValid() && EnumTypeHandle->IsValidHandle())
				{
					EnumTypeHandle->SetValue(static_cast<UObject*>(EnumValue));
				}
			})));
	}

	return MenuBuilder.MakeWidget();
}

FText FComposableCameraInternalVariableCustomization::GetEnumTypeButtonText(TSharedPtr<IPropertyHandle> EnumTypeHandle)
{
	if (!EnumTypeHandle.IsValid() || !EnumTypeHandle->IsValidHandle())
	{
		return LOCTEXT("EnumTypeNone", "None");
	}
	UObject* CurrentValue = nullptr;
	EnumTypeHandle->GetValue(CurrentValue);
	if (const UEnum* CurrentEnum = Cast<UEnum>(CurrentValue))
	{
		return FText::FromString(CurrentEnum->GetName());
	}
	return LOCTEXT("EnumTypeNone", "None");
}

#undef LOCTEXT_NAMESPACE
