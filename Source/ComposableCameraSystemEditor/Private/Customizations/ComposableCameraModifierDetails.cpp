// Copyright 2026 Sulley. All Rights Reserved.

#include "Customizations/ComposableCameraModifierDetails.h"

#include "ClassViewerFilter.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailPropertyRow.h"
#include "PropertyHandle.h"
#include "IPropertyUtilities.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraModifierDetails"

namespace
{
	class FComposableCameraCustomModifierClassFilter final : public IClassViewerFilter
	{
	public:
		virtual bool IsClassAllowed(
			const FClassViewerInitializationOptions& InInitOptions,
			const UClass* InClass,
			TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			return InClass
				&& InClass != UComposableCameraModifierBase::StaticClass()
				&& InClass->IsChildOf(UComposableCameraModifierBase::StaticClass())
				&& !InClass->HasAnyClassFlags(
					CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists);
		}

		virtual bool IsUnloadedClassAllowed(
			const FClassViewerInitializationOptions& InInitOptions,
			const TSharedRef<const IUnloadedBlueprintData> InUnloadedClassData,
			TSharedRef<FClassViewerFilterFuncs> InFilterFuncs) override
		{
			return InUnloadedClassData->IsChildOf(UComposableCameraModifierBase::StaticClass())
				&& !InUnloadedClassData->HasAnyClassFlags(
					CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists);
		}
	};
}

FComposableCameraModifierDetails::~FComposableCameraModifierDetails()
{
	if (PostUndoRedoHandle.IsValid())
	{
		FEditorDelegates::PostUndoRedo.Remove(PostUndoRedoHandle);
		PostUndoRedoHandle.Reset();
	}
}

TSharedRef<IDetailCustomization> FComposableCameraModifierDetails::MakeInstance()
{
	return MakeShared<FComposableCameraModifierDetails>();
}

void FComposableCameraModifierDetails::Register(FPropertyEditorModule& PropertyEditorModule)
{
	PropertyEditorModule.RegisterCustomClassLayout(
		UComposableCameraNodeModifierDataAsset::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraModifierDetails::MakeInstance));
}

void FComposableCameraModifierDetails::Unregister(FPropertyEditorModule& PropertyEditorModule)
{
	if (UObjectInitialized())
	{
		PropertyEditorModule.UnregisterCustomClassLayout(
			UComposableCameraNodeModifierDataAsset::StaticClass()->GetFName());
	}
}

void FComposableCameraModifierDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	WeakPropertyUtilities = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
	if (!PostUndoRedoHandle.IsValid())
	{
		PostUndoRedoHandle = FEditorDelegates::PostUndoRedo.AddSP(
			this, &FComposableCameraModifierDetails::HandlePostUndoRedo);
	}
	TArray<TWeakObjectPtr<UObject>> CustomizedObjects;
	DetailBuilder.GetObjectsBeingCustomized(CustomizedObjects);
	ModifierAsset = CustomizedObjects.Num() == 1
		? Cast<UComposableCameraNodeModifierDataAsset>(CustomizedObjects[0].Get())
		: nullptr;

	SnapshotElements.Reset();
	if (const UComposableCameraNodeModifierDataAsset* Asset = ModifierAsset.Get())
	{
		SnapshotApplyMode = Asset->ApplyMode;
		SnapshotElements.Reserve(Asset->Modifiers.Num());
		for (const TObjectPtr<UComposableCameraModifierBase>& Entry : Asset->Modifiers)
		{
			FModifierElementSnapshot& Snap = SnapshotElements.AddDefaulted_GetRef();
			Snap.WeakModifier = Entry.Get();
			if (const UComposableCameraModifierBase* Mod = Entry.Get())
			{
				Snap.bUseCustomModifierClass = Mod->bUseCustomModifierClass;
				Snap.WeakNodeTemplate = Mod->NodeTemplate.Get();
				Snap.WeakCustomModifier = Mod->CustomModifier.Get();
			}
		}
	}

	const TSharedPtr<IPropertyHandle> ModifiersHandle = DetailBuilder.GetProperty(
		GET_MEMBER_NAME_CHECKED(UComposableCameraNodeModifierDataAsset, Modifiers));
	if (!ModifiersHandle.IsValid() || !ModifiersHandle->IsValidHandle())
	{
		return;
	}

	const TSharedPtr<IPropertyHandle> ApplyModeHandle = DetailBuilder.GetProperty(
		GET_MEMBER_NAME_CHECKED(UComposableCameraNodeModifierDataAsset, ApplyMode));
	if (ApplyModeHandle.IsValid() && ApplyModeHandle->IsValidHandle())
	{
		const TWeakPtr<IPropertyUtilities> LocalWeakUtilities = WeakPropertyUtilities;
		ApplyModeHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda(
			[LocalWeakUtilities]()
			{
				RefreshDetails(LocalWeakUtilities);
			}));
	}

	IDetailCategoryBuilder& Category = DetailBuilder.EditCategory(
		TEXT("Node Override"),
		LOCTEXT("NodeOverrideCategory", "Node Override"),
		ECategoryPriority::Important);

	if (const UComposableCameraNodeModifierDataAsset* Asset = ModifierAsset.Get();
		Asset
		&& Asset->ApplyMode == EComposableCameraModifierApplyMode::ModifyExistingInstance)
	{
		const bool bHasCustomModifier = Asset->Modifiers.ContainsByPredicate(
			[](const TObjectPtr<UComposableCameraModifierBase>& Modifier)
			{
				return Modifier && Modifier->bUseCustomModifierClass;
			});
		if (bHasCustomModifier)
		{
			Category.AddCustomRow(LOCTEXT("InPlaceCustomModifierErrorFilter", "In-place Custom Modifier error"))
			.WholeRowContent()
			[
				SNew(STextBlock)
				.Text(LOCTEXT("InPlaceCustomModifierError",
					"Modify Existing Instance supports Node Type overrides only. "
					"Custom Modifier Class entries are skipped at runtime."))
				.ColorAndOpacity(FLinearColor(1.f, 0.25f, 0.1f))
				.AutoWrapText(true)
				.Font(IDetailLayoutBuilder::GetDetailFontBold())
			];
		}
	}

	TSharedRef<FDetailArrayBuilder> ModifiersBuilder = MakeShared<FDetailArrayBuilder>(
		ModifiersHandle.ToSharedRef(),
		/* bGenerateHeader = */ true,
		/* bDisplayResetToDefault = */ true,
		/* bDisplayElementNum = */ true);
	ModifiersBuilder->SetDisplayName(LOCTEXT("ModifiersArray", "Modifiers"));
	ModifiersBuilder->OnGenerateArrayElementWidget(
		FOnGenerateArrayElementWidget::CreateSP(
			this, &FComposableCameraModifierDetails::GenerateModifierElement));
	Category.AddCustomBuilder(ModifiersBuilder);
}

void FComposableCameraModifierDetails::GenerateModifierElement(
	TSharedRef<IPropertyHandle> ElementHandle,
	int32 ArrayIndex,
	IDetailChildrenBuilder& ChildrenBuilder)
{
	const TWeakPtr<IPropertyUtilities> LocalWeakUtilities = WeakPropertyUtilities;
	UComposableCameraModifierBase* Modifier = EnsureWrapperForElement(ElementHandle, ArrayIndex);
	IDetailPropertyRow& ElementRow = ChildrenBuilder.AddProperty(ElementHandle);
	if (!Modifier)
	{
		return;
	}
	ElementHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda(
		[LocalWeakUtilities]()
		{
			RefreshDetails(LocalWeakUtilities);
		}));

	// Keep the array element row for index/insert/delete/reorder controls, but
	// replace its old polymorphic class picker with a compact mode summary.
	ElementRow.CustomWidget(/* bShowChildren = */ false)
	.NameContent()
	[
		ElementHandle->CreatePropertyNameWidget()
	]
	.ValueContent()
	.MinDesiredWidth(300.f)
	[
		SNew(STextBlock)
		.Text_Lambda([WeakModifier = TWeakObjectPtr<UComposableCameraModifierBase>(Modifier)]()
		{
			return GetModeSummary(WeakModifier);
		})
		.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		.Font(IDetailLayoutBuilder::GetDetailFont())
	];

	const TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier = Modifier;
	ChildrenBuilder.AddCustomRow(LOCTEXT("UseCustomModifierClassFilter", "Use Custom Modifier Class"))
	.NameContent()
	[
		SNew(STextBlock)
		.Text(LOCTEXT("UseCustomModifierClass", "Use Custom Modifier Class"))
		.ToolTipText(LOCTEXT("UseCustomModifierClassTooltip",
			"Unchecked: select a node type and override checked fields. Checked: select a custom Modifier subclass."))
		.Font(IDetailLayoutBuilder::GetDetailFont())
	]
	.ValueContent()
	[
		SNew(SCheckBox)
		.IsChecked_Lambda([WeakModifier]()
		{
			return GetModeCheckState(WeakModifier);
		})
		.OnCheckStateChanged_Lambda([WeakModifier, LocalWeakUtilities](ECheckBoxState NewState)
		{
			OnModeCheckStateChanged(WeakModifier, LocalWeakUtilities, NewState);
		})
	];

	if (Modifier->bUseCustomModifierClass)
	{
		AddCustomModifierRows(Modifier, ArrayIndex, ChildrenBuilder);
	}
	else
	{
		AddGenericModifierRows(Modifier, ArrayIndex, ChildrenBuilder);
	}
}

UComposableCameraModifierBase* FComposableCameraModifierDetails::EnsureWrapperForElement(
	const TSharedRef<IPropertyHandle>& ElementHandle,
	int32 ArrayIndex) const
{
	// Strictly read-only during CustomizeDetails: legacy wrapper and NodeTemplate
	// migrations run in UComposableCameraNodeModifierDataAsset::PostLoad / PostEditChangeProperty
	// and UComposableCameraModifierBase::PostLoad / PostEditChangeProperty so inspecting an
	// asset never mutates UObjects or marks packages dirty.
	if (const UComposableCameraNodeModifierDataAsset* Asset = ModifierAsset.Get();
		Asset && Asset->Modifiers.IsValidIndex(ArrayIndex))
	{
		UComposableCameraModifierBase* Existing = Asset->Modifiers[ArrayIndex].Get();
		return (Existing && Existing->GetClass() == UComposableCameraModifierBase::StaticClass())
			? Existing
			: nullptr;
	}

	UObject* ElementObject = nullptr;
	if (ElementHandle->GetValue(ElementObject) == FPropertyAccess::Success)
	{
		UComposableCameraModifierBase* Existing = Cast<UComposableCameraModifierBase>(ElementObject);
		return (Existing && Existing->GetClass() == UComposableCameraModifierBase::StaticClass())
			? Existing
			: nullptr;
	}
	return nullptr;
}

FText FComposableCameraModifierDetails::GetModeSummary(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier)
{
	const UComposableCameraModifierBase* Modifier = WeakModifier.Get();
	if (!Modifier)
	{
		return FText::GetEmpty();
	}
	if (Modifier->bUseCustomModifierClass)
	{
		return Modifier->CustomModifier
			? Modifier->CustomModifier->GetClass()->GetDisplayNameText()
			: LOCTEXT("CustomModifierModeSummary", "Custom Modifier Class");
	}
	return Modifier->NodeTemplate
		? Modifier->NodeTemplate->GetClass()->GetDisplayNameText()
		: LOCTEXT("NodeTypeModeSummary", "Node Type");
}

ECheckBoxState FComposableCameraModifierDetails::GetModeCheckState(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier)
{
	if (const UComposableCameraModifierBase* Modifier = WeakModifier.Get())
	{
		return Modifier->bUseCustomModifierClass
			? ECheckBoxState::Checked
			: ECheckBoxState::Unchecked;
	}
	return ECheckBoxState::Undetermined;
}

void FComposableCameraModifierDetails::OnModeCheckStateChanged(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier,
	TWeakPtr<IPropertyUtilities> WeakPropertyUtilities,
	ECheckBoxState NewState)
{
	UComposableCameraModifierBase* Modifier = WeakModifier.Get();
	if (!Modifier || NewState == ECheckBoxState::Undetermined)
	{
		return;
	}

	const bool bUseCustomModifierClass = NewState == ECheckBoxState::Checked;
	if (Modifier->bUseCustomModifierClass == bUseCustomModifierClass)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("ChangeModifierMode", "Change Modifier Mode"));
	Modifier->Modify();
	Modifier->bUseCustomModifierClass = bUseCustomModifierClass;
	Modifier->MarkPackageDirty();
	RefreshDetails(WeakPropertyUtilities);
}

void FComposableCameraModifierDetails::AddGenericModifierRows(
	UComposableCameraModifierBase* Modifier,
	int32 ArrayIndex,
	IDetailChildrenBuilder& ChildrenBuilder) const
{
	const TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier = Modifier;
	const TWeakPtr<IPropertyUtilities> LocalWeakUtilities = WeakPropertyUtilities;

	ChildrenBuilder.AddCustomRow(LOCTEXT("NodeTypeFilter", "Node Type"))
	.NameContent()
	[
		SNew(STextBlock)
		.Text(LOCTEXT("NodeType", "Node Type"))
		.ToolTipText(LOCTEXT("NodeTypeTooltip",
			"Camera node type to override. Includes built-in nodes and Blueprint subclasses."))
		.Font(IDetailLayoutBuilder::GetDetailFont())
	]
	.ValueContent()
	.MinDesiredWidth(300.f)
	[
		SNew(SClassPropertyEntryBox)
		.MetaClass(UComposableCameraCameraNodeBase::StaticClass())
		.SelectedClass_Lambda([WeakModifier]() -> const UClass*
		{
			const UComposableCameraModifierBase* CurrentModifier = WeakModifier.Get();
			return CurrentModifier && CurrentModifier->NodeTemplate
				? CurrentModifier->NodeTemplate->GetClass()
				: nullptr;
		})
		.OnSetClass_Lambda([WeakModifier, LocalWeakUtilities](const UClass* SelectedClass)
		{
			OnNodeClassSelected(WeakModifier, LocalWeakUtilities, SelectedClass);
		})
		.AllowNone(false)
	];

	UComposableCameraCameraNodeBase* NodeTemplate = Modifier->NodeTemplate;
	if (!NodeTemplate)
	{
		ChildrenBuilder.AddCustomRow(LOCTEXT("SelectNodeTypeFilter", "Select Node Type"))
	.WholeRowContent()
	[
			SNew(STextBlock)
			.Text(LOCTEXT("SelectNodeType", "Select a node type to expose its parameters."))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Font(IDetailLayoutBuilder::GetDetailFontItalic())
		];
		return;
	}

	const TArray<UObject*> ExternalObjects { NodeTemplate };
	TSet<FName> InPlaceInputProperties;
	{
		TArray<FComposableCameraNodePinDeclaration> Pins;
		NodeTemplate->GatherAllPinDeclarations(Pins);
		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			if (Pin.Direction == EComposableCameraPinDirection::Input
				&& Pin.PinType != EComposableCameraPinType::Delegate)
			{
				InPlaceInputProperties.Add(Pin.PinName);
			}
		}
	}
	const bool bInPlaceMode = ModifierAsset.IsValid()
		&& ModifierAsset->ApplyMode
			== EComposableCameraModifierApplyMode::ModifyExistingInstance;

	for (TFieldIterator<FProperty> PropertyIt(NodeTemplate->GetClass()); PropertyIt; ++PropertyIt)
	{
		FProperty* Property = *PropertyIt;
		if (!UComposableCameraModifierBase::IsNodePropertyOverridable(Property))
		{
			continue;
		}

		const FName PropertyName = Property->GetFName();
		const bool bInPlaceSupported = InPlaceInputProperties.Contains(PropertyName)
			|| NodeTemplate->SupportsInPlaceModifierProperty(PropertyName);
		const bool bContinuous =
			UComposableCameraModifierBase::IsNodePropertyContinuouslyBlendable(Property);
		FAddPropertyParams AddParams;
		AddParams.UniqueId(FName(*FString::Printf(
			TEXT("Modifier_%d_%s"), ArrayIndex, *PropertyName.ToString())));
		IDetailPropertyRow* Row = ChildrenBuilder.AddExternalObjectProperty(
			ExternalObjects, PropertyName, AddParams);
		if (!Row)
		{
			continue;
		}

		TSharedPtr<SWidget> NameWidget;
		TSharedPtr<SWidget> ValueWidget;
		Row->GetDefaultWidgets(NameWidget, ValueWidget);
		if (!ValueWidget.IsValid())
		{
			continue;
		}

		const TSharedPtr<IPropertyHandle> PropertyHandle = Row->GetPropertyHandle();
		Row->CustomWidget(/* bShowChildren = */ true)
		.NameContent()
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SCheckBox)
				.IsChecked_Lambda([WeakModifier, PropertyName]()
				{
					return GetOverrideCheckState(WeakModifier, PropertyName);
				})
				.OnCheckStateChanged_Lambda([WeakModifier, PropertyName](ECheckBoxState NewState)
				{
					OnOverrideCheckStateChanged(WeakModifier, NewState, PropertyName);
				})
				.ToolTipText(LOCTEXT("OverrideTooltip",
					"When checked, this value replaces the matching runtime camera-node property "
					"and wins over its graph wire or exposed parameter."))
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			.Padding(6.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Text(Property->GetDisplayNameText())
				.ToolTipText(Property->GetToolTipText())
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.f, 0.f, 0.f, 0.f)
			[
				SNew(STextBlock)
				.Visibility(bInPlaceMode ? EVisibility::Visible : EVisibility::Collapsed)
				.Text(bInPlaceSupported
					? (bContinuous
						? LOCTEXT("InPlaceBlendBadge", "Blend")
						: LOCTEXT("InPlaceStepBadge", "Step"))
					: LOCTEXT("InPlaceUnsupportedBadge", "Unsupported"))
				.ColorAndOpacity(bInPlaceSupported
					? FSlateColor::UseSubduedForeground()
					: FSlateColor(FLinearColor(1.f, 0.25f, 0.1f)))
				.ToolTipText(bInPlaceSupported
					? LOCTEXT("InPlaceSupportedTooltip",
						"Runtime binding is cached when the effective Modifier changes.")
					: LOCTEXT("InPlaceUnsupportedTooltip",
						"Add a matching input pin or opt this node property into runtime mutation."))
				.Font(IDetailLayoutBuilder::GetDetailFont())
			]
		]
		.ValueContent()
		[
			SNew(SBox)
			.IsEnabled_Lambda([WeakModifier, PropertyHandle, PropertyName,
				bInPlaceMode, bInPlaceSupported]()
			{
				return PropertyHandle.IsValid() && PropertyHandle->IsEditable()
					&& (!bInPlaceMode || bInPlaceSupported)
					&& GetOverrideCheckState(WeakModifier, PropertyName) == ECheckBoxState::Checked;
			})
			[ValueWidget.ToSharedRef()]
		];
	}
}

void FComposableCameraModifierDetails::AddCustomModifierRows(
	UComposableCameraModifierBase* Modifier,
	int32 ArrayIndex,
	IDetailChildrenBuilder& ChildrenBuilder) const
{
	const TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier = Modifier;
	const TWeakPtr<IPropertyUtilities> LocalWeakUtilities = WeakPropertyUtilities;
	const TSharedRef<FComposableCameraCustomModifierClassFilter> ClassFilter =
		MakeShared<FComposableCameraCustomModifierClassFilter>();

	ChildrenBuilder.AddCustomRow(LOCTEXT("CustomModifierClassFilter", "Custom Modifier Class"))
	.NameContent()
	[
		SNew(STextBlock)
		.Text(LOCTEXT("CustomModifierClass", "Custom Modifier Class"))
		.ToolTipText(LOCTEXT("CustomModifierClassTooltip",
			"User-authored Blueprint or C++ subclass of ComposableCameraModifierBase."))
		.Font(IDetailLayoutBuilder::GetDetailFont())
	]
	.ValueContent()
	.MinDesiredWidth(300.f)
	[
		SNew(SClassPropertyEntryBox)
		.MetaClass(UComposableCameraModifierBase::StaticClass())
		.SelectedClass_Lambda([WeakModifier]() -> const UClass*
		{
			const UComposableCameraModifierBase* CurrentModifier = WeakModifier.Get();
			return CurrentModifier && CurrentModifier->CustomModifier
				? CurrentModifier->CustomModifier->GetClass()
				: nullptr;
		})
		.OnSetClass_Lambda([WeakModifier, LocalWeakUtilities](const UClass* SelectedClass)
		{
			OnCustomModifierClassSelected(WeakModifier, LocalWeakUtilities, SelectedClass);
		})
		.ClassViewerFilters({ ClassFilter })
		.AllowAbstract(false)
		.AllowNone(false)
	];

	UComposableCameraModifierBase* CustomModifier = Modifier->CustomModifier.Get();
	if (!CustomModifier)
	{
		ChildrenBuilder.AddCustomRow(LOCTEXT("SelectCustomModifierClassFilter", "Select Custom Modifier Class"))
		.WholeRowContent()
		[
			SNew(STextBlock)
			.Text(LOCTEXT("SelectCustomModifierClass",
				"Select a custom Modifier class to expose its fields."))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			.Font(IDetailLayoutBuilder::GetDetailFontItalic())
		];
		return;
	}

	const TWeakObjectPtr<UComposableCameraModifierBase> WeakCustomModifier = CustomModifier;
	ChildrenBuilder.AddCustomRow(LOCTEXT("CustomTargetNodeClassFilter", "Node Class"))
	.NameContent()
	[
		SNew(STextBlock)
		.Text(LOCTEXT("CustomTargetNodeClass", "Node Class"))
		.ToolTipText(LOCTEXT("CustomTargetNodeClassTooltip",
			"Exact camera-node class passed to this custom modifier."))
		.Font(IDetailLayoutBuilder::GetDetailFont())
	]
	.ValueContent()
	.MinDesiredWidth(300.f)
	[
		SNew(SClassPropertyEntryBox)
		.MetaClass(UComposableCameraCameraNodeBase::StaticClass())
		.SelectedClass_Lambda([WeakCustomModifier]() -> const UClass*
		{
			const UComposableCameraModifierBase* CurrentModifier = WeakCustomModifier.Get();
			return CurrentModifier ? CurrentModifier->NodeClass.Get() : nullptr;
		})
		.OnSetClass_Lambda([WeakCustomModifier](const UClass* SelectedClass)
		{
			OnCustomTargetNodeClassSelected(WeakCustomModifier, SelectedClass);
		})
		.AllowAbstract(false)
		.AllowNone(false)
	];

	const FName ModePropertyName = GET_MEMBER_NAME_CHECKED(
		UComposableCameraModifierBase, bUseCustomModifierClass);
	const FName CustomObjectPropertyName = GET_MEMBER_NAME_CHECKED(
		UComposableCameraModifierBase, CustomModifier);
	const FName NodeTemplatePropertyName = GET_MEMBER_NAME_CHECKED(
		UComposableCameraModifierBase, NodeTemplate);
	const FName OverridePropertiesName = GET_MEMBER_NAME_CHECKED(
		UComposableCameraModifierBase, OverrideProperties);
	const FName NodeClassPropertyName = GET_MEMBER_NAME_CHECKED(
		UComposableCameraModifierBase, NodeClass);
	const TArray<UObject*> ExternalObjects { CustomModifier };

	for (TFieldIterator<FProperty> PropertyIt(CustomModifier->GetClass()); PropertyIt; ++PropertyIt)
	{
		FProperty* Property = *PropertyIt;
		const FName PropertyName = Property->GetFName();
		if (!Property->HasAnyPropertyFlags(CPF_Edit)
			|| Property->HasAnyPropertyFlags(CPF_EditConst | CPF_Transient | CPF_Deprecated)
			|| PropertyName == ModePropertyName
			|| PropertyName == CustomObjectPropertyName
			|| PropertyName == NodeTemplatePropertyName
			|| PropertyName == OverridePropertiesName
			|| PropertyName == NodeClassPropertyName)
		{
			continue;
		}

		FAddPropertyParams AddParams;
		AddParams.UniqueId(FName(*FString::Printf(
			TEXT("CustomModifier_%d_%s"), ArrayIndex, *PropertyName.ToString())));
		if (IDetailPropertyRow* Row = ChildrenBuilder.AddExternalObjectProperty(
			ExternalObjects, PropertyName, AddParams))
		{
			// Custom modifier objects are authored as asset templates. Keep their
			// EditDefaultsOnly fields writable even though they are nested objects.
			Row->IsEnabled(true);
		}
	}
}

ECheckBoxState FComposableCameraModifierDetails::GetOverrideCheckState(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier,
	FName PropertyName)
{
	if (const UComposableCameraModifierBase* Modifier = WeakModifier.Get())
	{
		return Modifier->OverrideProperties.Contains(PropertyName)
			? ECheckBoxState::Checked
			: ECheckBoxState::Unchecked;
	}
	return ECheckBoxState::Undetermined;
}

void FComposableCameraModifierDetails::OnOverrideCheckStateChanged(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier,
	ECheckBoxState NewState,
	FName PropertyName)
{
	UComposableCameraModifierBase* Modifier = WeakModifier.Get();
	if (!Modifier || NewState == ECheckBoxState::Undetermined)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("ToggleModifierPropertyOverride", "Toggle Node Property Override"));
	Modifier->Modify();
	if (NewState == ECheckBoxState::Checked)
	{
		Modifier->OverrideProperties.Add(PropertyName);
	}
	else
	{
		Modifier->OverrideProperties.Remove(PropertyName);
	}
	Modifier->MarkPackageDirty();
}

void FComposableCameraModifierDetails::OnNodeClassSelected(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier,
	TWeakPtr<IPropertyUtilities> WeakPropertyUtilities,
	const UClass* SelectedClass)
{
	UComposableCameraModifierBase* Modifier = WeakModifier.Get();
	if (!Modifier || !SelectedClass
		|| !SelectedClass->IsChildOf(UComposableCameraCameraNodeBase::StaticClass())
		|| SelectedClass->HasAnyClassFlags(CLASS_Abstract))
	{
		return;
	}
	if (Modifier->NodeTemplate && Modifier->NodeTemplate->GetClass() == SelectedClass)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("SelectModifierNodeType", "Select Modifier Node Type"));
	Modifier->Modify();
	UComposableCameraCameraNodeBase* NewTemplate = NewObject<UComposableCameraCameraNodeBase>(
		Modifier, const_cast<UClass*>(SelectedClass), NAME_None, RF_Transactional);
	if (!NewTemplate)
	{
		return;
	}
	Modifier->NodeTemplate = NewTemplate;
	Modifier->NodeClass = const_cast<UClass*>(SelectedClass);
	Modifier->OverrideProperties.Reset();
	Modifier->MarkPackageDirty();
	RefreshDetails(WeakPropertyUtilities);
}

void FComposableCameraModifierDetails::OnCustomModifierClassSelected(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakModifier,
	TWeakPtr<IPropertyUtilities> WeakPropertyUtilities,
	const UClass* SelectedClass)
{
	UComposableCameraModifierBase* Modifier = WeakModifier.Get();
	if (!Modifier || !SelectedClass
		|| SelectedClass == UComposableCameraModifierBase::StaticClass()
		|| !SelectedClass->IsChildOf(UComposableCameraModifierBase::StaticClass())
		|| SelectedClass->HasAnyClassFlags(
			CLASS_Abstract | CLASS_Deprecated | CLASS_NewerVersionExists))
	{
		return;
	}
	if (Modifier->CustomModifier
		&& Modifier->CustomModifier->GetClass() == SelectedClass)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT(
		"SelectCustomModifierClass", "Select Custom Modifier Class"));
	Modifier->Modify();
	UComposableCameraModifierBase* NewCustomModifier = NewObject<UComposableCameraModifierBase>(
		Modifier, const_cast<UClass*>(SelectedClass), NAME_None, RF_Transactional);
	if (!NewCustomModifier)
	{
		return;
	}
	Modifier->CustomModifier = NewCustomModifier;
	Modifier->MarkPackageDirty();
	RefreshDetails(WeakPropertyUtilities);
}

void FComposableCameraModifierDetails::OnCustomTargetNodeClassSelected(
	TWeakObjectPtr<UComposableCameraModifierBase> WeakCustomModifier,
	const UClass* SelectedClass)
{
	UComposableCameraModifierBase* CustomModifier = WeakCustomModifier.Get();
	if (!CustomModifier || !SelectedClass
		|| !SelectedClass->IsChildOf(UComposableCameraCameraNodeBase::StaticClass())
		|| SelectedClass->HasAnyClassFlags(CLASS_Abstract)
		|| CustomModifier->NodeClass.Get() == SelectedClass)
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT(
		"SelectCustomModifierTargetNodeClass", "Select Custom Modifier Node Class"));
	CustomModifier->Modify();
	CustomModifier->NodeClass = const_cast<UClass*>(SelectedClass);
	CustomModifier->MarkPackageDirty();
}

void FComposableCameraModifierDetails::RefreshDetails(
	TWeakPtr<IPropertyUtilities> WeakPropertyUtilities)
{
	if (const TSharedPtr<IPropertyUtilities> PropertyUtilities = WeakPropertyUtilities.Pin())
	{
		PropertyUtilities->ForceRefresh();
	}
}

void FComposableCameraModifierDetails::HandlePostUndoRedo()
{
	const UComposableCameraNodeModifierDataAsset* Asset = ModifierAsset.Get();
	if (!Asset)
	{
		return;
	}

	bool bChanged = (Asset->ApplyMode != SnapshotApplyMode)
		|| (Asset->Modifiers.Num() != SnapshotElements.Num());
	if (!bChanged)
	{
		for (int32 i = 0; i < SnapshotElements.Num(); ++i)
		{
			const FModifierElementSnapshot& Snap = SnapshotElements[i];
			const UComposableCameraModifierBase* LiveMod = Asset->Modifiers[i].Get();
			if (Snap.WeakModifier.IsStale() || Snap.WeakModifier.Get() != LiveMod)
			{
				bChanged = true;
				break;
			}
			if (LiveMod)
			{
				if (LiveMod->bUseCustomModifierClass != Snap.bUseCustomModifierClass
					|| Snap.WeakNodeTemplate.IsStale() || Snap.WeakNodeTemplate.Get() != LiveMod->NodeTemplate.Get()
					|| Snap.WeakCustomModifier.IsStale() || Snap.WeakCustomModifier.Get() != LiveMod->CustomModifier.Get())
				{
					bChanged = true;
					break;
				}
			}
		}
	}

	if (bChanged)
	{
		if (const TSharedPtr<IPropertyUtilities> PinnedUtils = WeakPropertyUtilities.Pin())
		{
			PinnedUtils->RequestForceRefresh();
		}
	}
}

#undef LOCTEXT_NAMESPACE
