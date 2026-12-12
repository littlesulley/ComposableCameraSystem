// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IPropertyTypeCustomization.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "UObject/GCObject.h"

class FPropertyEditorModule;
class FStructOnScope;
class IPropertyUtilities;
class IStructureDetailsView;
class UEnum;
class UScriptStruct;

/**
 * Property type customization for FComposableCameraInternalVariable.
 * Replaces InitialValueString with type-aware Slate editors via ComposableCameraStringValueWidgets
 * and an inline IStructureDetailsView for arbitrary UScriptStruct defaults.
 */
class FComposableCameraInternalVariableCustomization
	: public IPropertyTypeCustomization
	, public FGCObject
	, public FStructureEditorUtils::INotifyOnStructChanged
{
public:
	virtual ~FComposableCameraInternalVariableCustomization() override;

	static TSharedRef<IPropertyTypeCustomization> MakeInstance();
	static void Register(FPropertyEditorModule& PropertyEditorModule);
	static void Unregister(FPropertyEditorModule& PropertyEditorModule);

	// FGCObject Interface
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FComposableCameraInternalVariableCustomization"); }

	// FStructureEditorUtils::INotifyOnStructChanged Interface
	virtual void PreChange(const UUserDefinedStruct* Struct, FStructureEditorUtils::EStructureEditorChangeInfo Info) override;
	virtual void PostChange(const UUserDefinedStruct* Struct, FStructureEditorUtils::EStructureEditorChangeInfo Info) override;

#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<FStructOnScope> GetStructDefaultValueScopeForTesting() const { return StructDefaultValueScope; }
	TSharedPtr<IStructureDetailsView> GetStructDefaultValueViewForTesting() const { return StructDefaultValueView; }
#endif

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

	void DetachStructDefaultValue();
	void HandlePostUndoRedo();

	TSharedPtr<IPropertyHandle> StructHandle;
	TWeakPtr<IPropertyUtilities> CachedPropertyUtilities;
	TSharedPtr<FStructOnScope> StructDefaultValueScope;
	TSharedPtr<IStructureDetailsView> StructDefaultValueView;
	FDelegateHandle PostUndoRedoHandle;
	EComposableCameraPinType SnapshotVariableType = EComposableCameraPinType::Float;
	TWeakObjectPtr<UScriptStruct> SnapshotStructType;
	TWeakObjectPtr<UEnum> SnapshotEnumType;
	bool bHasSnapshot = false;
	bool bPendingRefreshAfterStructChange = false;
};
