// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IPropertyTypeCustomization.h"
#include "Kismet2/StructureEditorUtils.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "UObject/GCObject.h"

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
struct FAssetData;
struct FComposableCameraExposedParameterValues;
struct FComposableCameraMeshActionConfig;
struct FComposableCameraMeshParameterBinding;

/**
 * Property type customization for FComposableCameraExposedParameterValues.
 * Renders opt-in typed override rows via ComposableCameraStringValueWidgets without
 * capturing raw `this` in long-lived Slate lambdas or dirtying packages on passive read.
 */
class COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraParameterTableRowCustomization
	: public IPropertyTypeCustomization
	, public FGCObject
	, public FStructureEditorUtils::INotifyOnStructChanged
{
public:
	virtual ~FComposableCameraParameterTableRowCustomization() override;

	static TSharedRef<IPropertyTypeCustomization> MakeInstance();
	static void Register(FPropertyEditorModule& PropertyEditorModule);
	static void Unregister(FPropertyEditorModule& PropertyEditorModule);

	// FGCObject Interface
	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FComposableCameraParameterTableRowCustomization"); }

	// FStructureEditorUtils::INotifyOnStructChanged Interface
	virtual void PreChange(const UUserDefinedStruct* Struct, FStructureEditorUtils::EStructureEditorChangeInfo Info) override;
	virtual void PostChange(const UUserDefinedStruct* Struct, FStructureEditorUtils::EStructureEditorChangeInfo Info) override;

#if WITH_DEV_AUTOMATION_TESTS
	const TArray<TSharedPtr<FStructOnScope>>& GetStructScopesForTesting() const { return StructScopes; }
	const TArray<TSharedPtr<IStructureDetailsView>>& GetStructDetailViewsForTesting() const { return StructDetailViews; }
	void ApplyMeshLayerObjectOverrideForTesting(
		FName ParameterName,
		EComposableCameraPinType PinType,
		TWeakObjectPtr<UClass> WeakAllowedObjClass,
		bool bNonNativeAllowedClass,
		const FAssetData& Asset)
	{
		ApplyMeshLayerObjectOverride(ParameterName, PinType, WeakAllowedObjClass, bNonNativeAllowedClass, Asset);
	}
#endif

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
	bool MatchesLiveSchema(
		FName ParameterName,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		bool bForRuntimeBinding = false) const;

	TSharedRef<SWidget> BuildRuntimeBindingWidget(FName Name, bool bDelegate, const FString& DefaultValue);
	void SetRuntimeBinding(FName Name, EComposableCameraPinType PinType, const FComposableCameraMeshParameterBinding& Binding);
	void ApplyMeshLayerObjectOverride(
		FName ParameterName,
		EComposableCameraPinType PinType,
		TWeakObjectPtr<UClass> WeakAllowedObjClass,
		bool bNonNativeAllowedClass,
		const FAssetData& Asset);

	void OnSelectedAssetChanged();
	void PruneOrphanedOverrides();
	void RequestRefresh();

	bool IsParameterOverridden(FName ParameterName) const;
	void OnOverrideToggled(
		ECheckBoxState NewState,
		FName ParameterName,
		EComposableCameraPinType PinType,
		TWeakObjectPtr<UScriptStruct> WeakStructType,
		TWeakObjectPtr<UEnum> WeakEnumType,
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
	void DetachAllStructValues();
	void HandlePostUndoRedo();

	TSharedPtr<IPropertyHandle> WrapperPropertyHandle;
	TSharedPtr<IPropertyHandle> RowPropertyHandle;
	TSharedPtr<IPropertyHandle> CameraTypeHandle;
	TSharedPtr<IPropertyHandle> PatchAssetHandle;
	TSharedPtr<IPropertyHandle> ActionAssetHandle;
	TSharedPtr<IPropertyHandle> MeshProfileHandle;
	TSharedPtr<IPropertyHandle> PropertyBagHandle;
	TSharedPtr<IPropertyHandle> ValuesHandle;
	TWeakPtr<IPropertyUtilities> CachedPropertyUtilities;

	FDelegateHandle AssetChangedDelegateHandle;
	FDelegateHandle PostUndoRedoHandle;
	TWeakObjectPtr<UComposableCameraMeshProfile> WatchedMeshProfile;
	TWeakObjectPtr<UComposableCameraTypeAsset> WatchedTypeAsset;
	TWeakObjectPtr<UComposableCameraActionTypeAsset> WatchedActionAsset;

	TArray<TSharedPtr<FStructOnScope>> StructScopes;
	TArray<TSharedPtr<IStructureDetailsView>> StructDetailViews;
	bool bPendingRefreshAfterStructChange = false;
};
