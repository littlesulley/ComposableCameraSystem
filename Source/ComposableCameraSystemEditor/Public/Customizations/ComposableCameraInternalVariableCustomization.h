// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IPropertyTypeCustomization.h"

class FPropertyEditorModule;
class FStructOnScope;
class IPropertyUtilities;
class IStructureDetailsView;
class UEnum;
class UScriptStruct;
enum class EComposableCameraPinType : uint8;

/**
 * Property type customization for FComposableCameraInternalVariable.
 * Replaces InitialValueString with type-aware Slate editors via ComposableCameraStringValueWidgets
 * and an inline IStructureDetailsView for arbitrary UScriptStruct defaults.
 */
class FComposableCameraInternalVariableCustomization : public IPropertyTypeCustomization
{
public:
	static TSharedRef<IPropertyTypeCustomization> MakeInstance();
	static void Register(FPropertyEditorModule& PropertyEditorModule);
	static void Unregister(FPropertyEditorModule& PropertyEditorModule);

	virtual void CustomizeHeader(
		TSharedRef<IPropertyHandle> PropertyHandle,
		FDetailWidgetRow& HeaderRow,
		IPropertyTypeCustomizationUtils& Utils) override;

	virtual void CustomizeChildren(
		TSharedRef<IPropertyHandle> PropertyHandle,
		IDetailChildrenBuilder& ChildBuilder,
		IPropertyTypeCustomizationUtils& Utils) override;

private:
	TSharedRef<SWidget> BuildTypedDefaultValueWidget(
		TSharedPtr<IPropertyHandle> VarHandle,
		TSharedPtr<IPropertyHandle> BagHandle,
		TSharedPtr<IPropertyHandle> LegacyStringHandle,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType);

	void BuildStructDefaultValueRows(
		IDetailChildrenBuilder& ChildBuilder,
		TSharedPtr<IPropertyHandle> VarHandle,
		TSharedPtr<IPropertyHandle> BagHandle,
		TSharedPtr<IPropertyHandle> LegacyStringHandle,
		UScriptStruct* InStructType);

	static TSharedRef<SWidget> BuildEnumTypePicker(TSharedPtr<IPropertyHandle> EnumTypeHandle);
	static TSharedRef<SWidget> BuildEnumTypeMenu(TSharedPtr<IPropertyHandle> EnumTypeHandle);
	static FText GetEnumTypeButtonText(TSharedPtr<IPropertyHandle> EnumTypeHandle);

	TSharedPtr<IPropertyHandle> StructHandle;
	TSharedPtr<IPropertyUtilities> PropertyUtilities;
	TSharedPtr<FStructOnScope> StructDefaultValueScope;
	TSharedPtr<IStructureDetailsView> StructDefaultValueView;
};
