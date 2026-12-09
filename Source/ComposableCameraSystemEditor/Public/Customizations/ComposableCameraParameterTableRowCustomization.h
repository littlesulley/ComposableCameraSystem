// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IPropertyTypeCustomization.h"
#include "Nodes/ComposableCameraNodePinTypes.h"

class FDetailWidgetRow;
class FPropertyEditorModule;
class FStructOnScope;
class IDetailChildrenBuilder;
class IPropertyHandle;
class IPropertyUtilities;
class IStructureDetailsView;
class UComposableCameraActionTypeAsset;
class UComposableCameraMeshProfile;
class UComposableCameraTypeAsset;
class UEnum;
class UScriptStruct;
struct FComposableCameraExposedParameterValues;
struct FComposableCameraMeshActionConfig;
struct FComposableCameraMeshParameterBinding;

/**
 * Property type customization for FComposableCameraExposedParameterValues.
 * Renders opt-in typed override rows via ComposableCameraStringValueWidgets without
 * capturing raw `this` in long-lived Slate lambdas or dirtying packages on passive read.
 */
class COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraParameterTableRowCustomization : public IPropertyTypeCustomization
{
public:
	~FComposableCameraParameterTableRowCustomization();

	static TSharedRef<IPropertyTypeCustomization> MakeInstance();
	static void Register(FPropertyEditorModule& PropertyEditorModule);
	static void Unregister(FPropertyEditorModule& PropertyEditorModule);

	virtual void CustomizeHeader(
		TSharedRef<IPropertyHandle> PropertyHandle,
		FDetailWidgetRow& HeaderRow,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;

	virtual void CustomizeChildren(
		TSharedRef<IPropertyHandle> PropertyHandle,
		IDetailChildrenBuilder& ChildBuilder,
		IPropertyTypeCustomizationUtils& CustomizationUtils) override;

private:
	FComposableCameraExposedParameterValues* GetWrapperPtr() const;
	FComposableCameraMeshActionConfig* GetActionConfigPtr() const;
	void ResolveSelectedAssets(UComposableCameraTypeAsset*& OutTypeAsset, UComposableCameraActionTypeAsset*& OutActionAsset) const;

	TSharedRef<SWidget> BuildRuntimeBindingWidget(FName Name, bool bDelegate, const FString& DefaultValue);
	void SetRuntimeBinding(FName Name, const FComposableCameraMeshParameterBinding& Binding);

	void OnSelectedAssetChanged();
	void PruneOrphanedOverrides();
	void RequestRefresh();

	bool IsParameterOverridden(FName ParameterName) const;
	void OnOverrideToggled(
		ECheckBoxState NewState,
		FName ParameterName,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		FString DefaultValue);

	FString GetParameterString(
		FName ParameterName,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& DefaultValue) const;
	void SetParameterString(
		FName ParameterName,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& NewValue);

	TSharedRef<SWidget> BuildTypedValueWidget(
		FName ParameterName,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& DefaultValue);

	TSharedRef<SWidget> BuildStructValueWidget(
		FName ParameterName,
		UScriptStruct* InStructType,
		const FString& DefaultValue);

	FText GetFormatHint(EComposableCameraPinType PinType, UScriptStruct* StructType, UEnum* EnumType) const;
	void UnbindAssetChangeDelegate();

	TSharedPtr<IPropertyHandle> WrapperPropertyHandle;
	TSharedPtr<IPropertyHandle> RowPropertyHandle;
	TSharedPtr<IPropertyHandle> CameraTypeHandle;
	TSharedPtr<IPropertyHandle> PatchAssetHandle;
	TSharedPtr<IPropertyHandle> ActionAssetHandle;
	TSharedPtr<IPropertyHandle> MeshProfileHandle;
	TSharedPtr<IPropertyHandle> PropertyBagHandle;
	TSharedPtr<IPropertyHandle> ValuesHandle;
	TSharedPtr<IPropertyUtilities> PropertyUtilities;

	FDelegateHandle AssetChangedDelegateHandle;
	TWeakObjectPtr<UComposableCameraMeshProfile> WatchedMeshProfile;
	TWeakObjectPtr<UComposableCameraTypeAsset> WatchedTypeAsset;
	TWeakObjectPtr<UComposableCameraActionTypeAsset> WatchedActionAsset;

	TArray<TSharedPtr<FStructOnScope>> StructScopes;
	TArray<TSharedPtr<IStructureDetailsView>> StructDetailViews;
};
