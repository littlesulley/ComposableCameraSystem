// Copyright 2026 Sulley. All Rights Reserved.

#include "Customizations/ComposableCameraParameterTableRowCustomization.h"

#include "Actions/ComposableCameraActionBase.h"
#include "AssetRegistry/AssetData.h"
#include "Customizations/ComposableCameraStringValueWidgets.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "Editor.h"
#include "GameFramework/Actor.h"
#include "IDetailChildrenBuilder.h"
#include "IDetailGroup.h"
#include "IPropertyUtilities.h"
#include "IStructureDetailsView.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "LevelSequence/ComposableCameraPinTypeUtils.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "PropertyCustomizationHelpers.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ScopedTransaction.h"
#include "SEnumCombo.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraParameterTableRowCustomization"

namespace
{
	void GatherActionExposedSchema(
		const UComposableCameraActionTypeAsset* ActionAsset,
		TArray<FComposableCameraExposedParameter>& OutParameters,
		TMap<FName, FString>* OutDefaults = nullptr)
	{
		if (!ActionAsset || !ActionAsset->ActionTemplate)
		{
			return;
		}

		const UObject* Template = ActionAsset->ActionTemplate;
		for (TFieldIterator<FProperty> It(Template->GetClass()); It; ++It)
		{
			const FProperty* Property = *It;
			if (!UComposableCameraActionTypeAsset::IsExposableProperty(Property))
			{
				continue;
			}

			FComposableCameraExposedParameter Parameter;
			UScriptStruct* StructType = nullptr;
			UEnum* EnumType = nullptr;
			if (!TryMapPropertyToPinType(Property, Parameter.PinType, StructType, EnumType))
			{
				continue;
			}

			Parameter.ParameterName = Property->GetFName();
			Parameter.StructType = StructType;
			Parameter.EnumType = EnumType;
			Parameter.DisplayName = Property->GetDisplayNameText();
			Parameter.Tooltip = Property->GetToolTipText();
			Parameter.bRequired = false;

			if (OutDefaults)
			{
				FString Default;
				if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
				{
					const UObject* Value = ObjectProperty->GetObjectPropertyValue_InContainer(Template);
					Default = Value ? Value->GetPathName() : TEXT("None");
				}
				else
				{
					Property->ExportTextItem_Direct(Default, Property->ContainerPtrToValuePtr<void>(Template), nullptr, nullptr, PPF_None);
				}
				OutDefaults->Add(Parameter.ParameterName, MoveTemp(Default));
			}

			OutParameters.Add(MoveTemp(Parameter));
		}
	}

	bool DoesPropertyReferenceUserStruct(const FProperty* Prop, const UUserDefinedStruct* Target, TSet<const UStruct*>& Visited);

	bool DoesStructReferenceUserStruct(const UStruct* Candidate, const UUserDefinedStruct* Target, TSet<const UStruct*>& Visited)
	{
		if (!Target)
		{
			return true;
		}
		if (!Candidate)
		{
			return false;
		}
		if (Candidate == Target)
		{
			return true;
		}
		if (!IsValid(Candidate) || Visited.Contains(Candidate))
		{
			return false;
		}
		Visited.Add(Candidate);
		for (TFieldIterator<FProperty> It(Candidate); It; ++It)
		{
			if (DoesPropertyReferenceUserStruct(*It, Target, Visited))
			{
				return true;
			}
		}
		return false;
	}

	bool DoesPropertyReferenceUserStruct(const FProperty* Prop, const UUserDefinedStruct* Target, TSet<const UStruct*>& Visited)
	{
		if (!Prop)
		{
			return false;
		}
		if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
		{
			return DoesStructReferenceUserStruct(StructProp->Struct, Target, Visited);
		}
		if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
		{
			return DoesPropertyReferenceUserStruct(ArrayProp->Inner, Target, Visited);
		}
		if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
		{
			return DoesPropertyReferenceUserStruct(SetProp->ElementProp, Target, Visited);
		}
		if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
		{
			return DoesPropertyReferenceUserStruct(MapProp->KeyProp, Target, Visited)
				|| DoesPropertyReferenceUserStruct(MapProp->ValueProp, Target, Visited);
		}
		return false;
	}

	UClass* ResolveNativeAllowedClass(UClass* CandidateClass, UClass* FallbackNativeClass)
	{
		UClass* Cur = CandidateClass;
		while (Cur && !Cur->HasAnyClassFlags(CLASS_Native))
		{
			Cur = Cur->GetSuperClass();
		}
		if (!Cur || (FallbackNativeClass && !Cur->IsChildOf(FallbackNativeClass)))
		{
			return FallbackNativeClass;
		}
		return Cur;
	}

	FOnShouldFilterAsset MakeNonNativeClassAssetFilter(TWeakObjectPtr<UClass> WeakAllowedObjClass)
	{
		return FOnShouldFilterAsset::CreateLambda([WeakAllowedObjClass](const FAssetData& Asset) -> bool
		{
			UClass* TargetClass = WeakAllowedObjClass.Get();
			if (!IsValid(TargetClass))
			{
				return true;
			}
			if (!Asset.IsValid())
			{
				return false;
			}
			if (const UObject* LoadedObj = Asset.FastGetAsset(/*bLoad=*/false))
			{
				return !LoadedObj->IsA(TargetClass);
			}
			if (const UClass* AssetClass = Asset.GetClass(EResolveClass::No))
			{
				return !AssetClass->IsChildOf(TargetClass);
			}
			return Asset.AssetClassPath != TargetClass->GetClassPathName();
		});
	}

	FOnShouldFilterActor MakeNonNativeClassActorFilter(TWeakObjectPtr<UClass> WeakAllowedObjClass)
	{
		return FOnShouldFilterActor::CreateLambda([WeakAllowedObjClass](const AActor* Actor) -> bool
		{
			UClass* TargetClass = WeakAllowedObjClass.Get();
			return IsValid(TargetClass) && Actor != nullptr && Actor->IsA(TargetClass);
		});
	}
}

FComposableCameraParameterTableRowCustomization::~FComposableCameraParameterTableRowCustomization()
{
	if (PostUndoRedoHandle.IsValid())
	{
		FEditorDelegates::PostUndoRedo.Remove(PostUndoRedoHandle);
		PostUndoRedoHandle.Reset();
	}
	DetachAllStructValues();
	UnbindAssetChangeDelegate();
}

void FComposableCameraParameterTableRowCustomization::DetachAllStructValues()
{
	for (const TSharedPtr<IStructureDetailsView>& View : StructDetailViews)
	{
		if (View.IsValid())
		{
			View->SetStructureData(nullptr);
		}
	}
	StructDetailViews.Empty();

	for (const TSharedPtr<FStructOnScope>& Scope : StructScopes)
	{
		if (Scope.IsValid())
		{
			Scope->Reset();
		}
	}
	StructScopes.Empty();
}

void FComposableCameraParameterTableRowCustomization::PreChange(
	const UUserDefinedStruct* Struct,
	FStructureEditorUtils::EStructureEditorChangeInfo /*Info*/)
{
	if (StructScopes.IsEmpty() && StructDetailViews.IsEmpty())
	{
		return;
	}

	bool bAffected = (Struct == nullptr);
	if (!bAffected)
	{
		for (const TSharedPtr<FStructOnScope>& Scope : StructScopes)
		{
			TSet<const UStruct*> Visited;
			if (Scope.IsValid()
				&& DoesStructReferenceUserStruct(Scope->GetStructPtr().GetEvenIfUnreachable(), Struct, Visited))
			{
				bAffected = true;
				break;
			}
		}
	}

	if (bAffected)
	{
		DetachAllStructValues();
		bPendingRefreshAfterStructChange = true;
	}
}

void FComposableCameraParameterTableRowCustomization::PostChange(
	const UUserDefinedStruct* Struct,
	FStructureEditorUtils::EStructureEditorChangeInfo /*Info*/)
{
	if (bPendingRefreshAfterStructChange || Struct == nullptr)
	{
		bPendingRefreshAfterStructChange = false;
		if (const TSharedPtr<IPropertyUtilities> PinnedUtils = CachedPropertyUtilities.Pin())
		{
			PinnedUtils->RequestForceRefresh();
		}
	}
}

void FComposableCameraParameterTableRowCustomization::HandlePostUndoRedo()
{
	bool bNeedsRefresh = !StructScopes.IsEmpty();
	if (!bNeedsRefresh && CameraTypeHandle.IsValid() && CameraTypeHandle->IsValidHandle())
	{
		UComposableCameraTypeAsset* LiveTypeAsset = nullptr;
		UComposableCameraActionTypeAsset* LiveActionAsset = nullptr;
		ResolveSelectedAssets(LiveTypeAsset, LiveActionAsset);

		UComposableCameraMeshProfile* LiveMeshProfile = nullptr;
		if (MeshProfileHandle.IsValid() && MeshProfileHandle->IsValidHandle())
		{
			UObject* RawProfileObj = nullptr;
			if (MeshProfileHandle->GetValue(RawProfileObj) == FPropertyAccess::Success)
			{
				LiveMeshProfile = Cast<UComposableCameraMeshProfile>(RawProfileObj);
			}
		}

		if (WatchedTypeAsset.IsStale() || LiveTypeAsset != WatchedTypeAsset.Get()
			|| WatchedActionAsset.IsStale() || LiveActionAsset != WatchedActionAsset.Get()
			|| WatchedMeshProfile.IsStale() || LiveMeshProfile != WatchedMeshProfile.Get())
		{
			bNeedsRefresh = true;
		}
	}

	if (!bNeedsRefresh)
	{
		return;
	}

	if (!StructScopes.IsEmpty() || !StructDetailViews.IsEmpty())
	{
		DetachAllStructValues();
	}
	if (const TSharedPtr<IPropertyUtilities> PinnedUtils = CachedPropertyUtilities.Pin())
	{
		PinnedUtils->RequestForceRefresh();
	}
}

void FComposableCameraParameterTableRowCustomization::AddReferencedObjects(FReferenceCollector& Collector)
{
	for (const TSharedPtr<FStructOnScope>& Scope : StructScopes)
	{
		if (Scope.IsValid() && Scope->GetStructMemory() && Cast<UScriptStruct>(Scope->GetStructPtr().GetEvenIfUnreachable()))
		{
			Scope->AddReferencedObjects(Collector);
		}
	}
}

void FComposableCameraParameterTableRowCustomization::UnbindAssetChangeDelegate()
{
	if (AssetChangedDelegateHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(AssetChangedDelegateHandle);
		AssetChangedDelegateHandle.Reset();
	}
	WatchedMeshProfile.Reset();
	WatchedTypeAsset.Reset();
	WatchedActionAsset.Reset();
}

TSharedRef<IPropertyTypeCustomization> FComposableCameraParameterTableRowCustomization::MakeInstance()
{
	return MakeShared<FComposableCameraParameterTableRowCustomization>();
}

void FComposableCameraParameterTableRowCustomization::Register(FPropertyEditorModule& PropertyEditorModule)
{
	PropertyEditorModule.RegisterCustomPropertyTypeLayout(
		FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
}

void FComposableCameraParameterTableRowCustomization::Unregister(FPropertyEditorModule& PropertyEditorModule)
{
	if (UObjectInitialized())
	{
		PropertyEditorModule.UnregisterCustomPropertyTypeLayout(FComposableCameraExposedParameterValues::StaticStruct()->GetFName());
	}
}

void FComposableCameraParameterTableRowCustomization::CustomizeHeader(
	TSharedRef<IPropertyHandle> PropertyHandle,
	FDetailWidgetRow& HeaderRow,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	CachedPropertyUtilities = CustomizationUtils.GetPropertyUtilities();
	if (!PropertyHandle->IsValidHandle())
	{
		return;
	}
	HeaderRow.NameContent()
		[PropertyHandle->CreatePropertyNameWidget()];
}

void FComposableCameraParameterTableRowCustomization::ResolveSelectedAssets(
	UComposableCameraTypeAsset*& OutTypeAsset,
	UComposableCameraActionTypeAsset*& OutActionAsset) const
{
	OutTypeAsset = nullptr;
	OutActionAsset = nullptr;
	if (!CameraTypeHandle.IsValid() || !CameraTypeHandle->IsValidHandle())
	{
		return;
	}

	TArray<void*> RawData;
	CameraTypeHandle->AccessRawData(RawData);
	if (RawData.Num() != 1 || RawData[0] == nullptr)
	{
		return;
	}

	if (MeshProfileHandle.IsValid())
	{
		if (!MeshProfileHandle->IsValidHandle())
		{
			return;
		}
		UObject* RawProfileObj = nullptr;
		if (MeshProfileHandle->GetValue(RawProfileObj) == FPropertyAccess::Success)
		{
			if (const UComposableCameraMeshProfile* Profile = Cast<UComposableCameraMeshProfile>(RawProfileObj))
			{
				switch (Profile->Type)
				{
				case EComposableCameraMeshProfileType::CameraType:
					OutTypeAsset = Profile->Camera.CameraType.LoadSynchronous();
					break;
				case EComposableCameraMeshProfileType::Patch:
					OutTypeAsset = Profile->Patch.PatchAsset.LoadSynchronous();
					break;
				case EComposableCameraMeshProfileType::Action:
					OutActionAsset = Profile->Action.ActionAsset.LoadSynchronous();
					break;
				default:
					break;
				}
			}
		}
		return;
	}
	if (ActionAssetHandle.IsValid())
	{
		if (!ActionAssetHandle->IsValidHandle())
		{
			return;
		}
		if (CastField<FSoftObjectProperty>(ActionAssetHandle->GetProperty()))
		{
			TArray<void*> ActionRawData;
			ActionAssetHandle->AccessRawData(ActionRawData);
			if (ActionRawData.Num() > 0 && ActionRawData[0] != nullptr)
			{
				OutActionAsset = static_cast<const TSoftObjectPtr<UComposableCameraActionTypeAsset>*>(ActionRawData[0])->LoadSynchronous();
			}
		}
		else if (CastField<FObjectPropertyBase>(ActionAssetHandle->GetProperty()))
		{
			UObject* Obj = nullptr;
			if (ActionAssetHandle->GetValue(Obj) == FPropertyAccess::Success)
			{
				OutActionAsset = Cast<UComposableCameraActionTypeAsset>(Obj);
			}
		}
	}
	else if (PatchAssetHandle.IsValid())
	{
		if (!PatchAssetHandle->IsValidHandle())
		{
			return;
		}
		if (CastField<FSoftObjectProperty>(PatchAssetHandle->GetProperty()))
		{
			TArray<void*> PatchRawData;
			PatchAssetHandle->AccessRawData(PatchRawData);
			if (PatchRawData.Num() > 0 && PatchRawData[0] != nullptr)
			{
				OutTypeAsset = static_cast<const TSoftObjectPtr<UComposableCameraPatchTypeAsset>*>(PatchRawData[0])->LoadSynchronous();
			}
		}
		else if (CastField<FObjectPropertyBase>(PatchAssetHandle->GetProperty()))
		{
			UObject* Obj = nullptr;
			if (PatchAssetHandle->GetValue(Obj) == FPropertyAccess::Success)
			{
				OutTypeAsset = Cast<UComposableCameraPatchTypeAsset>(Obj);
			}
		}
	}
	else
	{
		if (CastField<FSoftObjectProperty>(CameraTypeHandle->GetProperty()))
		{
			if (RawData.Num() > 0 && RawData[0] != nullptr)
			{
				OutTypeAsset = static_cast<const TSoftObjectPtr<UComposableCameraTypeAsset>*>(RawData[0])->LoadSynchronous();
			}
		}
		else if (CastField<FObjectPropertyBase>(CameraTypeHandle->GetProperty()))
		{
			UObject* Obj = nullptr;
			if (CameraTypeHandle->GetValue(Obj) == FPropertyAccess::Success)
			{
				OutTypeAsset = Cast<UComposableCameraTypeAsset>(Obj);
			}
		}
	}
}

bool FComposableCameraParameterTableRowCustomization::MatchesLiveSchema(
	FName ParameterName,
	EComposableCameraPinType PinType,
	const UScriptStruct* StructType,
	const UEnum* EnumType,
	bool bForRuntimeBinding) const
{
	if (!CameraTypeHandle.IsValid() || !CameraTypeHandle->IsValidHandle())
	{
		return false;
	}
	if ((PinType == EComposableCameraPinType::Struct && !IsValid(StructType))
		|| (PinType == EComposableCameraPinType::Enum && !IsValid(EnumType)))
	{
		return false;
	}

	UComposableCameraTypeAsset* LiveTypeAsset = nullptr;
	UComposableCameraActionTypeAsset* LiveActionAsset = nullptr;
	ResolveSelectedAssets(LiveTypeAsset, LiveActionAsset);

	UComposableCameraMeshProfile* LiveMeshProfile = nullptr;
	if (MeshProfileHandle.IsValid())
	{
		if (!MeshProfileHandle->IsValidHandle())
		{
			return false;
		}
		UObject* RawProfileObj = nullptr;
		if (MeshProfileHandle->GetValue(RawProfileObj) == FPropertyAccess::Success)
		{
			LiveMeshProfile = Cast<UComposableCameraMeshProfile>(RawProfileObj);
		}
	}

	if (WatchedTypeAsset.IsStale() || LiveTypeAsset != WatchedTypeAsset.Get()
		|| WatchedActionAsset.IsStale() || LiveActionAsset != WatchedActionAsset.Get()
		|| WatchedMeshProfile.IsStale() || LiveMeshProfile != WatchedMeshProfile.Get())
	{
		return false;
	}

	if (LiveTypeAsset)
	{
		if (bForRuntimeBinding)
		{
			return false;
		}
		for (const FComposableCameraExposedParameter& Param : LiveTypeAsset->GetExposedParameters())
		{
			if (Param.ParameterName == ParameterName
				&& Param.PinType == PinType
				&& (PinType != EComposableCameraPinType::Struct || Param.StructType.Get() == StructType)
				&& (PinType != EComposableCameraPinType::Enum || Param.EnumType.Get() == EnumType))
			{
				return true;
			}
		}
		for (const FComposableCameraInternalVariable& Var : LiveTypeAsset->ExposedVariables)
		{
			if (!Var.VariableName.IsNone()
				&& Var.VariableName == ParameterName
				&& Var.VariableType == PinType
				&& (PinType != EComposableCameraPinType::Struct || Var.StructType.Get() == StructType)
				&& (PinType != EComposableCameraPinType::Enum || Var.EnumType.Get() == EnumType))
			{
				return true;
			}
		}
		return false;
	}

	if (LiveActionAsset && IsValid(LiveActionAsset->ActionTemplate))
	{
		const FProperty* Property = FindFProperty<FProperty>(LiveActionAsset->ActionTemplate->GetClass(), ParameterName);
		if (!Property || !UComposableCameraActionTypeAsset::IsExposableProperty(Property))
		{
			return false;
		}

		EComposableCameraPinType LivePinType = EComposableCameraPinType::Float;
		UScriptStruct* LiveStructType = nullptr;
		UEnum* LiveEnumType = nullptr;
		UFunction* SignatureFunction = nullptr;
		if (!TryMapPropertyToPinType(Property, LivePinType, LiveStructType, LiveEnumType, &SignatureFunction))
		{
			return false;
		}

		if (bForRuntimeBinding)
		{
			if (!GetActionConfigPtr())
			{
				return false;
			}
			const bool bIsRuntimeBindable = (LivePinType == EComposableCameraPinType::Actor
				|| LivePinType == EComposableCameraPinType::Delegate);
			return bIsRuntimeBindable && LivePinType == PinType;
		}

		if (GetActionConfigPtr()
			&& (LivePinType == EComposableCameraPinType::Actor || LivePinType == EComposableCameraPinType::Delegate))
		{
			return false;
		}

		return LivePinType == PinType
			&& (PinType != EComposableCameraPinType::Struct || LiveStructType == StructType)
			&& (PinType != EComposableCameraPinType::Enum || LiveEnumType == EnumType);
	}

	return false;
}

void FComposableCameraParameterTableRowCustomization::CustomizeChildren(
	TSharedRef<IPropertyHandle> PropertyHandle,
	IDetailChildrenBuilder& ChildBuilder,
	IPropertyTypeCustomizationUtils& CustomizationUtils)
{
	WrapperPropertyHandle = PropertyHandle;
	CachedPropertyUtilities = CustomizationUtils.GetPropertyUtilities();

	const TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakSelf =
		StaticCastSharedRef<FComposableCameraParameterTableRowCustomization>(AsShared());

	if (!PostUndoRedoHandle.IsValid())
	{
		PostUndoRedoHandle = FEditorDelegates::PostUndoRedo.AddLambda([WeakSelf]()
		{
			if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
			{
				Pinned->HandlePostUndoRedo();
			}
		});
	}

	UnbindAssetChangeDelegate();
	DetachAllStructValues();

	if (!PropertyHandle->IsValidHandle())
	{
		return;
	}

	RowPropertyHandle = PropertyHandle->GetParentHandle();
	if (!RowPropertyHandle.IsValid() || !RowPropertyHandle->IsValidHandle())
	{
		return;
	}

	CameraTypeHandle = RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraParameterTableRow, CameraType));
	PatchAssetHandle = RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshPatchConfig, PatchAsset));
	ActionAssetHandle = RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshActionConfig, ActionAsset));
	MeshProfileHandle = RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshLayerDefinition, Profile));
	if (PatchAssetHandle.IsValid() && !PatchAssetHandle->IsValidHandle())
	{
		PatchAssetHandle.Reset();
	}
	if (ActionAssetHandle.IsValid() && !ActionAssetHandle->IsValidHandle())
	{
		ActionAssetHandle.Reset();
	}
	if (MeshProfileHandle.IsValid() && !MeshProfileHandle->IsValidHandle())
	{
		MeshProfileHandle.Reset();
	}
	if (PatchAssetHandle.IsValid())
	{
		CameraTypeHandle = PatchAssetHandle;
	}
	if (ActionAssetHandle.IsValid())
	{
		CameraTypeHandle = ActionAssetHandle;
	}
	if (MeshProfileHandle.IsValid())
	{
		CameraTypeHandle = MeshProfileHandle;
	}
	PropertyBagHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraExposedParameterValues, PropertyBag));
	ValuesHandle = PropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraExposedParameterValues, Values));

	if (!CameraTypeHandle.IsValid() || !CameraTypeHandle->IsValidHandle()
		|| !PropertyBagHandle.IsValid() || !PropertyBagHandle->IsValidHandle()
		|| !ValuesHandle.IsValid() || !ValuesHandle->IsValidHandle())
	{
		return;
	}

	CameraTypeHandle->SetOnPropertyValueChanged(FSimpleDelegate::CreateLambda([WeakSelf]()
	{
		if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
		{
			Pinned->OnSelectedAssetChanged();
		}
	}));

	UComposableCameraTypeAsset* TypeAsset = nullptr;
	UComposableCameraActionTypeAsset* ActionAsset = nullptr;
	ResolveSelectedAssets(TypeAsset, ActionAsset);

	UComposableCameraMeshProfile* SelectedMeshProfile = nullptr;
	if (MeshProfileHandle.IsValid() && MeshProfileHandle->IsValidHandle())
	{
		UObject* RawProfileObj = nullptr;
		if (MeshProfileHandle->GetValue(RawProfileObj) == FPropertyAccess::Success)
		{
			SelectedMeshProfile = Cast<UComposableCameraMeshProfile>(RawProfileObj);
		}
	}

	if (SelectedMeshProfile || TypeAsset || ActionAsset)
	{
		WatchedMeshProfile = SelectedMeshProfile;
		WatchedTypeAsset = TypeAsset;
		WatchedActionAsset = ActionAsset;
		const TWeakObjectPtr<UObject> WeakProfile = SelectedMeshProfile;
		const TWeakObjectPtr<UObject> WeakAsset = TypeAsset ? static_cast<UObject*>(TypeAsset) : ActionAsset;
		const TWeakObjectPtr<UObject> WeakTemplate = ActionAsset ? ActionAsset->ActionTemplate.Get() : nullptr;
		const TWeakPtr<IPropertyUtilities> WeakUtils = CachedPropertyUtilities;

		AssetChangedDelegateHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda(
			[WeakProfile, WeakAsset, WeakTemplate, WeakUtils](UObject* Object, FPropertyChangedEvent&)
			{
				if (Object && (Object == WeakProfile.Get() || Object == WeakAsset.Get() || Object == WeakTemplate.Get()))
				{
					if (const TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
					{
						Utils->ForceRefresh();
					}
				}
			});
	}

	IDetailGroup& ParamsGroup = ChildBuilder.AddGroup(
		TEXT("ExposedParameters"),
		LOCTEXT("ExposedParametersGroup", "Exposed Parameters"));

	if (!TypeAsset && !(ActionAsset && ActionAsset->ActionTemplate))
	{
		ParamsGroup.AddWidgetRow()
			.WholeRowContent()
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoCameraTypeSelected", "Select an asset to see its parameters."))
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
		return;
	}

	TArray<FComposableCameraExposedParameter> ActionParameters;
	TMap<FName, FString> ActionDefaults;
	const TArray<FComposableCameraInternalVariable> NoVariables;
	if (ActionAsset && ActionAsset->ActionTemplate)
	{
		GatherActionExposedSchema(ActionAsset, ActionParameters, &ActionDefaults);
	}

	const FComposableCameraExposedParameterValues* ProfileBaseParameters = nullptr;
	if (SelectedMeshProfile)
	{
		switch (SelectedMeshProfile->Type)
		{
		case EComposableCameraMeshProfileType::CameraType:
			ProfileBaseParameters = &SelectedMeshProfile->Camera.Parameters;
			break;
		case EComposableCameraMeshProfileType::Patch:
			ProfileBaseParameters = &SelectedMeshProfile->Patch.Parameters;
			break;
		case EComposableCameraMeshProfileType::Action:
			ProfileBaseParameters = &SelectedMeshProfile->Action.Parameters;
			break;
		default:
			break;
		}
	}
	auto ResolveInheritedDefault = [ProfileBaseParameters](
		FName Name,
		EComposableCameraPinType InPinType,
		UScriptStruct* InStructType,
		UEnum* InEnumType,
		const FString& AssetDefault) -> FString
	{
		if (ProfileBaseParameters)
		{
			FString ProfileBagVal;
			if (UE::ComposableCameras::ExposedBag::CopyBagValueToString(
				ProfileBaseParameters->PropertyBag, Name, InPinType, InStructType, InEnumType, ProfileBagVal))
			{
				return ProfileBagVal;
			}
			if (const FString* LegacyVal = ProfileBaseParameters->Values.Find(Name))
			{
				return *LegacyVal;
			}
		}
		return AssetDefault;
	};

	const TArray<FComposableCameraExposedParameter>& Exposed = TypeAsset ? TypeAsset->GetExposedParameters() : ActionParameters;
	const TArray<FComposableCameraInternalVariable>& ExposedVars = TypeAsset ? TypeAsset->ExposedVariables : NoVariables;

	if (Exposed.Num() == 0)
	{
		ParamsGroup.AddWidgetRow()
			.WholeRowContent()
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoExposedParameters", "This asset has no exposed parameters."))
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			];
	}
	else
	{
		const bool bIsLayerOverride = MeshProfileHandle.IsValid() && MeshProfileHandle->IsValidHandle();
		for (const FComposableCameraExposedParameter& Param : Exposed)
		{
			const FName ParamName = Param.ParameterName;
			const EComposableCameraPinType PinType = Param.PinType;
			UScriptStruct* StructType = Param.StructType;
			UEnum* EnumType = Param.EnumType;
			const FString AssetDefault = TypeAsset
				? TypeAsset->GetExposedParameterDefaultValue(Param)
				: ActionDefaults.FindRef(ParamName);
			const FString ParamDefault = ResolveInheritedDefault(ParamName, PinType, StructType, EnumType, AssetDefault);

			const FText DisplayName = Param.DisplayName.IsEmpty()
				? FText::FromName(ParamName)
				: Param.DisplayName;

			const FText Tooltip = Param.Tooltip.IsEmpty()
				? GetFormatHint(PinType, StructType, EnumType)
				: FText::Format(
					LOCTEXT("ParameterTooltipWithFormat", "{0}\n\nExpected format: {1}"),
					Param.Tooltip,
					GetFormatHint(PinType, StructType, EnumType));

			// Layer.ParameterOverrides is an optional per-layer delta over MeshProfile, which already satisfies
			// required parameters. Never lock per-layer override checkboxes to Checked/Disabled.
			const bool bRequired = Param.bRequired && !bIsLayerOverride;

			ParamsGroup.AddWidgetRow()
				.FilterString(DisplayName)
				.RowTag(ParamName)
				.NameContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 4.f, 0.f)
					[
						SNew(SCheckBox)
						.IsEnabled(!bRequired)
						.IsChecked_Lambda([WeakSelf, ParamName, bRequired]() -> ECheckBoxState
						{
							if (bRequired)
							{
								return ECheckBoxState::Checked;
							}
							if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
							{
								return Pinned->IsParameterOverridden(ParamName)
									? ECheckBoxState::Checked
									: ECheckBoxState::Unchecked;
							}
							return ECheckBoxState::Unchecked;
						})
						.OnCheckStateChanged_Lambda(
							[WeakSelf, ParamName, PinType, WeakStructType = TWeakObjectPtr<UScriptStruct>(StructType), WeakEnumType = TWeakObjectPtr<UEnum>(EnumType), ParamDefault](ECheckBoxState NewState)
							{
								if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
								{
									Pinned->OnOverrideToggled(NewState, ParamName, PinType, WeakStructType, WeakEnumType, ParamDefault);
								}
							})
						.ToolTipText(LOCTEXT("OverrideCheckboxTooltip", "Override this parameter's default from the selected asset."))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(DisplayName)
						.ToolTipText(Tooltip)
						.Font(IDetailLayoutBuilder::GetDetailFont())
					]
				]
				.ValueContent()
				.MinDesiredWidth(200.f)
				.MaxDesiredWidth(600.f)
				[
					SNew(SBox)
					.IsEnabled_Lambda([WeakSelf, ParamName, bRequired]() -> bool
					{
						if (bRequired)
						{
							return true;
						}
						if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
						{
							return Pinned->IsParameterOverridden(ParamName);
						}
						return false;
					})
					[BuildTypedValueWidget(ParamName, PinType, StructType, EnumType, ParamDefault)]
				];
		}
	}

	if (ExposedVars.Num() > 0)
	{
		IDetailGroup& VarsGroup = ChildBuilder.AddGroup(
			TEXT("ExposedVariables"),
			LOCTEXT("ExposedVariablesGroup", "Exposed Variables"));

		for (const FComposableCameraInternalVariable& Var : ExposedVars)
		{
			if (Var.VariableName.IsNone())
			{
				continue;
			}

			const FName VarName = Var.VariableName;
			const EComposableCameraPinType PinType = Var.VariableType;
			UScriptStruct* StructType = Var.StructType;
			UEnum* EnumType = Var.EnumType;
			const FString VarDefault = ResolveInheritedDefault(VarName, PinType, StructType, EnumType, Var.GetInitialValueAsString());
			const FText DisplayName = FText::FromName(VarName);

			const FText Tooltip = Var.Tooltip.IsEmpty()
				? GetFormatHint(PinType, StructType, EnumType)
				: FText::Format(
					LOCTEXT("VariableTooltipWithFormat", "{0}\n\nExpected format: {1}"),
					Var.Tooltip,
					GetFormatHint(PinType, StructType, EnumType));

			VarsGroup.AddWidgetRow()
				.FilterString(DisplayName)
				.RowTag(VarName)
				.NameContent()
				[
					SNew(SHorizontalBox)
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 4.f, 0.f)
					[
						SNew(SCheckBox)
						.IsChecked_Lambda([WeakSelf, VarName]() -> ECheckBoxState
						{
							if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
							{
								return Pinned->IsParameterOverridden(VarName)
									? ECheckBoxState::Checked
									: ECheckBoxState::Unchecked;
							}
							return ECheckBoxState::Unchecked;
						})
						.OnCheckStateChanged_Lambda(
							[WeakSelf, VarName, PinType, WeakStructType = TWeakObjectPtr<UScriptStruct>(StructType), WeakEnumType = TWeakObjectPtr<UEnum>(EnumType), VarDefault](ECheckBoxState NewState)
							{
								if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
								{
									Pinned->OnOverrideToggled(NewState, VarName, PinType, WeakStructType, WeakEnumType, VarDefault);
								}
							})
						.ToolTipText(LOCTEXT(
							"OverrideVariableCheckboxTooltip",
							"When checked, the initial value in this row overrides the variable's default from the camera type asset."))
					]
					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Text(DisplayName)
						.ToolTipText(Tooltip)
						.Font(IDetailLayoutBuilder::GetDetailFont())
					]
				]
				.ValueContent()
				.MinDesiredWidth(200.f)
				.MaxDesiredWidth(600.f)
				[
					SNew(SBox)
					.IsEnabled_Lambda([WeakSelf, VarName]() -> bool
					{
						if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
						{
							return Pinned->IsParameterOverridden(VarName);
						}
						return false;
					})
					[BuildTypedValueWidget(VarName, PinType, StructType, EnumType, VarDefault)]
				];
		}
	}

	// Never mutate Wrapper->Values or Action->Bindings passively during CustomizeChildren:
	// opening an asset in Details must not dirty the package on read. If stale overrides exist,
	// offer an explicit one-click cleanup button; active asset selection swaps call PruneOrphanedOverrides.
	TSet<FName> KnownNames;
	KnownNames.Reserve(Exposed.Num() + ExposedVars.Num());
	for (const FComposableCameraExposedParameter& Param : Exposed)
	{
		KnownNames.Add(Param.ParameterName);
	}
	for (const FComposableCameraInternalVariable& Var : ExposedVars)
	{
		if (!Var.VariableName.IsNone())
		{
			KnownNames.Add(Var.VariableName);
		}
	}

	bool bHasOrphans = false;
	const bool bActionConfigUsesBindings = (GetActionConfigPtr() != nullptr);
	auto IsOrphanKey = [&KnownNames, &ActionParameters, bActionConfigUsesBindings](FName Key) -> bool
	{
		const FComposableCameraExposedParameter* ActionParameter = ActionParameters.FindByPredicate(
			[Key](const FComposableCameraExposedParameter& Parameter) { return Parameter.ParameterName == Key; });
		const bool bRequiresBinding = ActionParameter
			&& (ActionParameter->PinType == EComposableCameraPinType::Delegate
				|| (bActionConfigUsesBindings && ActionParameter->PinType == EComposableCameraPinType::Actor));
		return !KnownNames.Contains(Key) || bRequiresBinding;
	};
	if (const FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr())
	{
		for (const TPair<FName, FString>& Entry : Wrapper->Values)
		{
			if (IsOrphanKey(Entry.Key))
			{
				bHasOrphans = true;
				break;
			}
		}
		if (!bHasOrphans)
		{
			if (const UPropertyBag* BagStruct = Wrapper->PropertyBag.GetPropertyBagStruct())
			{
				for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
				{
					if (IsOrphanKey(Desc.Name))
					{
						bHasOrphans = true;
						break;
					}
				}
			}
		}
	}
	if (!bHasOrphans)
	{
		if (const FComposableCameraMeshActionConfig* Action = GetActionConfigPtr())
		{
			for (const auto& Entry : Action->Bindings)
			{
				const FProperty* Property = (ActionAsset && ActionAsset->ActionTemplate)
					? FindFProperty<FProperty>(ActionAsset->ActionTemplate->GetClass(), Entry.Key)
					: nullptr;
				const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
				if (!KnownNames.Contains(Entry.Key) || !(Property && (Property->IsA<FDelegateProperty>()
					|| (ObjectProperty && ObjectProperty->PropertyClass->IsChildOf(AActor::StaticClass())))))
				{
					bHasOrphans = true;
					break;
				}
			}
		}
	}

	if (bHasOrphans)
	{
		ParamsGroup.AddWidgetRow()
			.WholeRowContent()
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.OnClicked_Lambda([WeakSelf]() -> FReply
				{
					if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
					{
						Pinned->PruneOrphanedOverrides();
						Pinned->RequestRefresh();
					}
					return FReply::Handled();
				})
				[
					SNew(STextBlock)
					.Text(LOCTEXT("CleanUpOrphanOverridesButton", "Clean Up Orphaned Overrides"))
					.Font(IDetailLayoutBuilder::GetDetailFont())
				]
			];
	}
}

void FComposableCameraParameterTableRowCustomization::OnSelectedAssetChanged()
{
	PruneOrphanedOverrides();
	RequestRefresh();
}

void FComposableCameraParameterTableRowCustomization::PruneOrphanedOverrides()
{
	UComposableCameraTypeAsset* TypeAsset = nullptr;
	UComposableCameraActionTypeAsset* ActionAsset = nullptr;
	ResolveSelectedAssets(TypeAsset, ActionAsset);

	TArray<FComposableCameraExposedParameter> ActionParameters;
	if (ActionAsset && ActionAsset->ActionTemplate)
	{
		GatherActionExposedSchema(ActionAsset, ActionParameters);
	}

	const TArray<FComposableCameraInternalVariable> NoVariables;
	const TArray<FComposableCameraExposedParameter>& Exposed = TypeAsset ? TypeAsset->GetExposedParameters() : ActionParameters;
	const TArray<FComposableCameraInternalVariable>& ExposedVars = TypeAsset ? TypeAsset->ExposedVariables : NoVariables;

	TSet<FName> KnownNames;
	KnownNames.Reserve(Exposed.Num() + ExposedVars.Num());
	for (const FComposableCameraExposedParameter& Param : Exposed)
	{
		KnownNames.Add(Param.ParameterName);
	}
	for (const FComposableCameraInternalVariable& Var : ExposedVars)
	{
		if (!Var.VariableName.IsNone())
		{
			KnownNames.Add(Var.VariableName);
		}
	}

	if (FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr())
	{
		const bool bActionConfigUsesBindings = (GetActionConfigPtr() != nullptr);
		auto IsOrphanKey = [&KnownNames, &ActionParameters, bActionConfigUsesBindings](FName Key) -> bool
		{
			const FComposableCameraExposedParameter* ActionParameter = ActionParameters.FindByPredicate(
				[Key](const FComposableCameraExposedParameter& Parameter) { return Parameter.ParameterName == Key; });
			const bool bRequiresBinding = ActionParameter
				&& (ActionParameter->PinType == EComposableCameraPinType::Delegate
					|| (bActionConfigUsesBindings && ActionParameter->PinType == EComposableCameraPinType::Actor));
			return !KnownNames.Contains(Key) || bRequiresBinding;
		};

		TArray<FName> OrphanLegacyNames;
		for (const TPair<FName, FString>& Entry : Wrapper->Values)
		{
			if (IsOrphanKey(Entry.Key))
			{
				OrphanLegacyNames.Add(Entry.Key);
			}
		}

		TArray<FName> OrphanBagNames;
		if (const UPropertyBag* BagStruct = Wrapper->PropertyBag.GetPropertyBagStruct())
		{
			for (const FPropertyBagPropertyDesc& Desc : BagStruct->GetPropertyDescs())
			{
				if (IsOrphanKey(Desc.Name))
				{
					OrphanBagNames.Add(Desc.Name);
				}
			}
		}

		if ((OrphanLegacyNames.Num() > 0 || OrphanBagNames.Num() > 0)
			&& PropertyBagHandle.IsValid() && PropertyBagHandle->IsValidHandle()
			&& ValuesHandle.IsValid() && ValuesHandle->IsValidHandle())
		{
			const FScopedTransaction Transaction(LOCTEXT("PruneOrphanParameterOverrides", "Clean Up Orphaned Parameter Overrides"));
			PropertyBagHandle->NotifyPreChange();
			ValuesHandle->NotifyPreChange();
			for (const FName Name : OrphanBagNames)
			{
				Wrapper->PropertyBag.RemovePropertyByName(Name);
			}
			for (const FName Name : OrphanLegacyNames)
			{
				Wrapper->Values.Remove(Name);
			}
			if (PropertyBagHandle->IsValidHandle())
			{
				PropertyBagHandle->NotifyPostChange(EPropertyChangeType::ArrayRemove);
			}
			if (ValuesHandle->IsValidHandle())
			{
				ValuesHandle->NotifyPostChange(EPropertyChangeType::ArrayRemove);
			}
			if (PropertyBagHandle->IsValidHandle())
			{
				PropertyBagHandle->NotifyFinishedChangingProperties();
			}
			if (ValuesHandle->IsValidHandle())
			{
				ValuesHandle->NotifyFinishedChangingProperties();
			}
		}
	}

	if (FComposableCameraMeshActionConfig* Action = GetActionConfigPtr();
		Action && RowPropertyHandle.IsValid() && RowPropertyHandle->IsValidHandle())
	{
		const TSharedPtr<IPropertyHandle> BindingsHandle =
			RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshActionConfig, Bindings));
		TArray<FName> Removed;
		for (const auto& Entry : Action->Bindings)
		{
			const FProperty* Property = (ActionAsset && ActionAsset->ActionTemplate)
				? FindFProperty<FProperty>(ActionAsset->ActionTemplate->GetClass(), Entry.Key)
				: nullptr;
			const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
			if (!KnownNames.Contains(Entry.Key) || !(Property && (Property->IsA<FDelegateProperty>()
				|| (ObjectProperty && ObjectProperty->PropertyClass->IsChildOf(AActor::StaticClass())))))
			{
				Removed.Add(Entry.Key);
			}
		}
		if (!Removed.IsEmpty() && BindingsHandle.IsValid() && BindingsHandle->IsValidHandle())
		{
			const FScopedTransaction Transaction(LOCTEXT("PruneOrphanActionBindings", "Clean Up Orphaned Action Bindings"));
			BindingsHandle->NotifyPreChange();
			for (const FName Name : Removed)
			{
				Action->Bindings.Remove(Name);
			}
			if (BindingsHandle->IsValidHandle())
			{
				BindingsHandle->NotifyPostChange(EPropertyChangeType::ArrayRemove);
			}
			if (BindingsHandle->IsValidHandle())
			{
				BindingsHandle->NotifyFinishedChangingProperties();
			}
		}
	}
}

FComposableCameraExposedParameterValues* FComposableCameraParameterTableRowCustomization::GetWrapperPtr() const
{
	if (!WrapperPropertyHandle.IsValid() || !WrapperPropertyHandle->IsValidHandle())
	{
		return nullptr;
	}

	TArray<void*> RawData;
	WrapperPropertyHandle->AccessRawData(RawData);
	return (RawData.Num() == 1 && RawData[0] != nullptr)
		? static_cast<FComposableCameraExposedParameterValues*>(RawData[0])
		: nullptr;
}

FComposableCameraMeshActionConfig* FComposableCameraParameterTableRowCustomization::GetActionConfigPtr() const
{
	if (!RowPropertyHandle.IsValid() || !RowPropertyHandle->IsValidHandle())
	{
		return nullptr;
	}
	const FStructProperty* Property = CastField<FStructProperty>(RowPropertyHandle->GetProperty());
	if (!Property || Property->Struct != FComposableCameraMeshActionConfig::StaticStruct())
	{
		return nullptr;
	}
	TArray<void*> Data;
	RowPropertyHandle->AccessRawData(Data);
	return (Data.Num() == 1 && Data[0] != nullptr)
		? static_cast<FComposableCameraMeshActionConfig*>(Data[0])
		: nullptr;
}

void FComposableCameraParameterTableRowCustomization::RequestRefresh()
{
	if (const TSharedPtr<IPropertyUtilities> PinnedUtils = CachedPropertyUtilities.Pin())
	{
		PinnedUtils->ForceRefresh();
	}
}

bool FComposableCameraParameterTableRowCustomization::IsParameterOverridden(FName ParameterName) const
{
	if (const FComposableCameraMeshActionConfig* Action = GetActionConfigPtr(); Action && Action->Bindings.Contains(ParameterName))
	{
		return true;
	}
	if (const FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr())
	{
		return Wrapper->HasAnyOverride(ParameterName);
	}
	return false;
}

void FComposableCameraParameterTableRowCustomization::OnOverrideToggled(
	ECheckBoxState NewState,
	FName ParameterName,
	EComposableCameraPinType PinType,
	TWeakObjectPtr<UScriptStruct> WeakStructType,
	TWeakObjectPtr<UEnum> WeakEnumType,
	FString DefaultValue)
{
	UScriptStruct* StructType = WeakStructType.Get();
	UEnum* EnumType = WeakEnumType.Get();
	const bool bRuntimeBinding = (GetActionConfigPtr() != nullptr)
		&& (PinType == EComposableCameraPinType::Actor || PinType == EComposableCameraPinType::Delegate);
	if (!MatchesLiveSchema(ParameterName, PinType, StructType, EnumType, bRuntimeBinding))
	{
		return;
	}
	if (bRuntimeBinding)
	{
		if (FComposableCameraMeshActionConfig* Action = GetActionConfigPtr();
			Action && RowPropertyHandle.IsValid() && RowPropertyHandle->IsValidHandle()
			&& WatchedActionAsset.IsValid() && WatchedActionAsset->ActionTemplate)
		{
			const FProperty* Property = FindFProperty<FProperty>(WatchedActionAsset->ActionTemplate->GetClass(), ParameterName);
			const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
			const bool bVerifiedBinding = Property && (Property->IsA<FDelegateProperty>()
				|| (ObjectProperty && ObjectProperty->PropertyClass && ObjectProperty->PropertyClass->IsChildOf(AActor::StaticClass())));
			if (bVerifiedBinding)
			{
				const TSharedPtr<IPropertyHandle> Handle =
					RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshActionConfig, Bindings));
				if (!Handle.IsValid() || !Handle->IsValidHandle())
				{
					return;
				}
				const FScopedTransaction Transaction(LOCTEXT("ToggleBinding", "Toggle Mesh Parameter Binding"));
				Handle->NotifyPreChange();
				if (NewState == ECheckBoxState::Checked)
				{
					Action->Bindings.FindOrAdd(ParameterName);
				}
				else
				{
					Action->Bindings.Remove(ParameterName);
				}
				if (Handle->IsValidHandle())
				{
					Handle->NotifyPostChange(EPropertyChangeType::ValueSet);
				}
				if (Handle->IsValidHandle())
				{
					Handle->NotifyFinishedChangingProperties();
				}
			}
		}
		return;
	}

	FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr();
	if (!Wrapper
		|| !PropertyBagHandle.IsValid() || !PropertyBagHandle->IsValidHandle()
		|| !ValuesHandle.IsValid() || !ValuesHandle->IsValidHandle())
	{
		return;
	}

	if (NewState == ECheckBoxState::Checked)
	{
		FScopedTransaction Transaction(LOCTEXT("EnableParameterOverride", "Enable Parameter Override"));
		PropertyBagHandle->NotifyPreChange();
		ValuesHandle->NotifyPreChange();
		const FString SeedValue = (MeshProfileHandle.IsValid() && PinType == EComposableCameraPinType::Actor)
			? FString()
			: (Wrapper->Values.Contains(ParameterName)
				? Wrapper->Values.FindRef(ParameterName)
				: DefaultValue);
		if (UE::ComposableCameras::ExposedBag::SetBagValueFromString(
			Wrapper->PropertyBag, ParameterName, PinType, StructType, EnumType, SeedValue))
		{
			Wrapper->Values.Remove(ParameterName);
		}
		else
		{
			Wrapper->Values.FindOrAdd(ParameterName) = SeedValue;
		}
		if (PropertyBagHandle->IsValidHandle())
		{
			PropertyBagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		}
		if (ValuesHandle->IsValidHandle())
		{
			ValuesHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
		}
		if (PropertyBagHandle->IsValidHandle())
		{
			PropertyBagHandle->NotifyFinishedChangingProperties();
		}
		if (ValuesHandle->IsValidHandle())
		{
			ValuesHandle->NotifyFinishedChangingProperties();
		}
	}
	else
	{
		FScopedTransaction Transaction(LOCTEXT("DisableParameterOverride", "Disable Parameter Override"));
		PropertyBagHandle->NotifyPreChange();
		ValuesHandle->NotifyPreChange();
		Wrapper->PropertyBag.RemovePropertyByName(ParameterName);
		Wrapper->Values.Remove(ParameterName);
		if (PropertyBagHandle->IsValidHandle())
		{
			PropertyBagHandle->NotifyPostChange(EPropertyChangeType::ArrayRemove);
		}
		if (ValuesHandle->IsValidHandle())
		{
			ValuesHandle->NotifyPostChange(EPropertyChangeType::ArrayRemove);
		}
		if (PropertyBagHandle->IsValidHandle())
		{
			PropertyBagHandle->NotifyFinishedChangingProperties();
		}
		if (ValuesHandle->IsValidHandle())
		{
			ValuesHandle->NotifyFinishedChangingProperties();
		}
	}

	if (PinType == EComposableCameraPinType::Struct)
	{
		DetachAllStructValues();
		if (const TSharedPtr<IPropertyUtilities> PinnedUtils = CachedPropertyUtilities.Pin())
		{
			PinnedUtils->RequestForceRefresh();
		}
	}
}

FString FComposableCameraParameterTableRowCustomization::GetParameterString(
	FName ParameterName,
	EComposableCameraPinType PinType,
	UScriptStruct* StructType,
	UEnum* EnumType,
	const FString& DefaultValue) const
{
	if (const FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr())
	{
		FString BagString;
		if (UE::ComposableCameras::ExposedBag::CopyBagValueToString(
			Wrapper->PropertyBag, ParameterName, PinType, StructType, EnumType, BagString))
		{
			return BagString;
		}
		if (const FString* Found = Wrapper->Values.Find(ParameterName))
		{
			return *Found;
		}
	}
	return DefaultValue;
}

void FComposableCameraParameterTableRowCustomization::SetParameterString(
	FName ParameterName,
	EComposableCameraPinType PinType,
	UScriptStruct* StructType,
	UEnum* EnumType,
	const FString& NewValue)
{
	if (!MatchesLiveSchema(ParameterName, PinType, StructType, EnumType, /*bForRuntimeBinding=*/false))
	{
		return;
	}
	FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr();
	if (!Wrapper
		|| !PropertyBagHandle.IsValid() || !PropertyBagHandle->IsValidHandle()
		|| !ValuesHandle.IsValid() || !ValuesHandle->IsValidHandle())
	{
		return;
	}

	FScopedTransaction Transaction(LOCTEXT("EditParameterValue_Typed", "Edit Parameter Value"));
	PropertyBagHandle->NotifyPreChange();
	ValuesHandle->NotifyPreChange();
	if (UE::ComposableCameras::ExposedBag::SetBagValueFromString(
		Wrapper->PropertyBag, ParameterName, PinType, StructType, EnumType, NewValue))
	{
		Wrapper->Values.Remove(ParameterName);
	}
	else
	{
		Wrapper->Values.FindOrAdd(ParameterName) = NewValue;
	}
	if (PropertyBagHandle->IsValidHandle())
	{
		PropertyBagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
	if (ValuesHandle->IsValidHandle())
	{
		ValuesHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
	if (PropertyBagHandle->IsValidHandle())
	{
		PropertyBagHandle->NotifyFinishedChangingProperties();
	}
	if (ValuesHandle->IsValidHandle())
	{
		ValuesHandle->NotifyFinishedChangingProperties();
	}
}

TSharedRef<SWidget> FComposableCameraParameterTableRowCustomization::BuildTypedValueWidget(
	FName ParameterName,
	EComposableCameraPinType PinType,
	UScriptStruct* StructType,
	UEnum* EnumType,
	const FString& DefaultValue)
{
	const TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakSelf =
		StaticCastSharedRef<FComposableCameraParameterTableRowCustomization>(AsShared());

	if (MeshProfileHandle.IsValid() && MeshProfileHandle->IsValidHandle()
		&& (PinType == EComposableCameraPinType::Actor || PinType == EComposableCameraPinType::Object))
	{
		UClass* FallbackNativeClass = (PinType == EComposableCameraPinType::Actor) ? AActor::StaticClass() : UObject::StaticClass();
		UClass* AllowedObjClass = FallbackNativeClass;
		if (WatchedActionAsset.IsValid() && WatchedActionAsset->ActionTemplate)
		{
			if (const FObjectPropertyBase* ActionProp = FindFProperty<FObjectPropertyBase>(WatchedActionAsset->ActionTemplate->GetClass(), ParameterName))
			{
				if (ActionProp->PropertyClass)
				{
					AllowedObjClass = ActionProp->PropertyClass;
				}
			}
		}
		else if (WatchedTypeAsset.IsValid())
		{
			if (const FComposableCameraExposedParameter* FoundParam = WatchedTypeAsset->GetExposedParameters().FindByPredicate(
				[ParameterName](const FComposableCameraExposedParameter& Candidate) { return Candidate.ParameterName == ParameterName; }))
			{
				if (WatchedTypeAsset->NodeTemplates.IsValidIndex(FoundParam->TargetNodeIndex))
				{
					if (const UObject* NodeTemplate = WatchedTypeAsset->NodeTemplates[FoundParam->TargetNodeIndex].Get())
					{
						if (const FObjectPropertyBase* DirectObjProp = FindFProperty<FObjectPropertyBase>(NodeTemplate->GetClass(), FoundParam->TargetPinName))
						{
							if (DirectObjProp->PropertyClass)
							{
								AllowedObjClass = DirectObjProp->PropertyClass;
							}
						}
						else if (const FStructProperty* PinStructProp = FindFProperty<FStructProperty>(NodeTemplate->GetClass(), FoundParam->TargetPinName))
						{
							for (TFieldIterator<FObjectPropertyBase> It(PinStructProp->Struct); It; ++It)
							{
								if (It->PropertyClass)
								{
									AllowedObjClass = It->PropertyClass;
									break;
								}
							}
						}
					}
				}
			}
		}
		if (!AllowedObjClass || (PinType == EComposableCameraPinType::Actor && !AllowedObjClass->IsChildOf(AActor::StaticClass())))
		{
			AllowedObjClass = FallbackNativeClass;
		}
		UClass* NativeAllowedClass = ResolveNativeAllowedClass(AllowedObjClass, FallbackNativeClass);
		const TWeakObjectPtr<UClass> WeakAllowedObjClass(AllowedObjClass);
		const bool bNonNativeAllowedClass = (AllowedObjClass != NativeAllowedClass);
		FOnShouldFilterAsset ShouldFilterAsset;
		FOnShouldFilterActor ShouldFilterActor;
		if (bNonNativeAllowedClass)
		{
			ShouldFilterAsset = MakeNonNativeClassAssetFilter(WeakAllowedObjClass);
			if (PinType == EComposableCameraPinType::Actor)
			{
				ShouldFilterActor = MakeNonNativeClassActorFilter(WeakAllowedObjClass);
			}
		}
		return SNew(SObjectPropertyEntryBox)
			.AllowedClass(NativeAllowedClass)
			.OnShouldFilterAsset(ShouldFilterAsset)
			.OnShouldFilterActor(ShouldFilterActor)
			.AllowClear(true)
			.ObjectPath_Lambda([WeakSelf, ParameterName]() -> FString
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					if (const FComposableCameraExposedParameterValues* Wrapper = Pinned->GetWrapperPtr())
					{
						if (auto R = Wrapper->PropertyBag.GetValueObject(ParameterName); R.HasValue() && IsValid(R.GetValue()))
						{
							return R.GetValue()->GetPathName();
						}
					}
				}
				return FString();
			})
			.OnObjectChanged_Lambda([WeakSelf, ParameterName, PinType, WeakAllowedObjClass, bNonNativeAllowedClass](const FAssetData& Asset)
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					Pinned->ApplyMeshLayerObjectOverride(ParameterName, PinType, WeakAllowedObjClass, bNonNativeAllowedClass, Asset);
				}
			});
	}

	if (GetActionConfigPtr() && (PinType == EComposableCameraPinType::Actor || PinType == EComposableCameraPinType::Delegate))
	{
		return BuildRuntimeBindingWidget(ParameterName, PinType == EComposableCameraPinType::Delegate, DefaultValue);
	}

	const TWeakObjectPtr<UScriptStruct> WeakStructType(StructType);
	const TWeakObjectPtr<UEnum> WeakEnumType(EnumType);

	if (GetActionConfigPtr() && PinType == EComposableCameraPinType::Object)
	{
		const FObjectPropertyBase* Property = (WatchedActionAsset.IsValid() && WatchedActionAsset->ActionTemplate)
			? FindFProperty<FObjectPropertyBase>(WatchedActionAsset->ActionTemplate->GetClass(), ParameterName)
			: nullptr;
		UClass* AllowedObjClass = (Property && Property->PropertyClass) ? Property->PropertyClass.Get() : UObject::StaticClass();
		UClass* NativeAllowedClass = ResolveNativeAllowedClass(AllowedObjClass, UObject::StaticClass());
		const TWeakObjectPtr<UClass> WeakAllowedObjClass(AllowedObjClass);
		const bool bNonNativeAllowedClass = (AllowedObjClass != NativeAllowedClass);
		FOnShouldFilterAsset ShouldFilterAsset;
		if (bNonNativeAllowedClass)
		{
			ShouldFilterAsset = MakeNonNativeClassAssetFilter(WeakAllowedObjClass);
		}
		return SNew(SObjectPropertyEntryBox)
			.AllowedClass(NativeAllowedClass)
			.OnShouldFilterAsset(ShouldFilterAsset)
			.ObjectPath_Lambda([WeakSelf, ParameterName, PinType, WeakStructType, WeakEnumType, DefaultValue]() -> FString
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					return Pinned->GetParameterString(ParameterName, PinType, WeakStructType.Get(), WeakEnumType.Get(), DefaultValue);
				}
				return DefaultValue;
			})
			.OnObjectChanged_Lambda([WeakSelf, ParameterName, PinType, WeakStructType, WeakEnumType, WeakAllowedObjClass, bNonNativeAllowedClass](const FAssetData& Asset)
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					UScriptStruct* LiveStructType = WeakStructType.Get();
					UEnum* LiveEnumType = WeakEnumType.Get();
					if (!Pinned->MatchesLiveSchema(ParameterName, PinType, LiveStructType, LiveEnumType, /*bForRuntimeBinding=*/false))
					{
						return;
					}
					if (Asset.IsValid())
					{
						if (bNonNativeAllowedClass && !WeakAllowedObjClass.IsValid())
						{
							return;
						}
						UClass* LiveAllowedClass = WeakAllowedObjClass.IsValid() ? WeakAllowedObjClass.Get() : UObject::StaticClass();
						UObject* ResolvedObj = Asset.GetAsset();
						if (!ResolvedObj || !ResolvedObj->IsA(LiveAllowedClass))
						{
							return;
						}
					}
					Pinned->SetParameterString(
						ParameterName,
						PinType,
						LiveStructType,
						LiveEnumType,
						Asset.IsValid() ? Asset.GetSoftObjectPath().ToString() : TEXT("None"));
				}
			});
	}

	if (PinType == EComposableCameraPinType::Struct)
	{
		if (StructType)
		{
			return BuildStructValueWidget(ParameterName, StructType, DefaultValue);
		}
		return SNew(STextBlock)
			.Text(LOCTEXT("StructTypeUnset", "Struct type not set - invalid parameter."))
			.Font(IDetailLayoutBuilder::GetDetailFontItalic())
			.ColorAndOpacity(FSlateColor::UseSubduedForeground());
	}

	auto GetValueString = [WeakSelf, ParameterName, PinType, WeakStructType, WeakEnumType, DefaultValue]() -> FString
	{
		if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
		{
			return Pinned->GetParameterString(ParameterName, PinType, WeakStructType.Get(), WeakEnumType.Get(), DefaultValue);
		}
		return DefaultValue;
	};

	auto SetValueString = [WeakSelf, ParameterName, PinType, WeakStructType, WeakEnumType](const FString& NewValue)
	{
		if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
		{
			UScriptStruct* LiveStructType = WeakStructType.Get();
			UEnum* LiveEnumType = WeakEnumType.Get();
			if ((PinType == EComposableCameraPinType::Struct && !IsValid(LiveStructType))
				|| (PinType == EComposableCameraPinType::Enum && !IsValid(LiveEnumType)))
			{
				return;
			}
			Pinned->SetParameterString(ParameterName, PinType, LiveStructType, LiveEnumType, NewValue);
		}
	};

	return ComposableCameraStringValueWidgets::BuildTypedStringValueWidget(
		PinType,
		StructType,
		EnumType,
		MoveTemp(GetValueString),
		MoveTemp(SetValueString),
		LOCTEXT("ActorObjectNotSupported", "Actor/Object types cannot be set from a DataTable row."),
		LOCTEXT("DelegateNotEditable", "Delegate parameters are bound at activation time, not from DataTable rows."),
		LOCTEXT("EnumTypeUnset", "Enum type not set on this parameter - re-expose from the camera node."));
}

void FComposableCameraParameterTableRowCustomization::ApplyMeshLayerObjectOverride(
	FName ParameterName,
	EComposableCameraPinType PinType,
	TWeakObjectPtr<UClass> WeakAllowedObjClass,
	bool bNonNativeAllowedClass,
	const FAssetData& Asset)
{
	if (!MatchesLiveSchema(ParameterName, PinType, nullptr, nullptr, /*bForRuntimeBinding=*/false))
	{
		return;
	}
	FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr();
	if (!Wrapper
		|| !PropertyBagHandle.IsValid() || !PropertyBagHandle->IsValidHandle()
		|| !ValuesHandle.IsValid() || !ValuesHandle->IsValidHandle())
	{
		return;
	}
	UClass* FallbackClass = (PinType == EComposableCameraPinType::Actor) ? AActor::StaticClass() : UObject::StaticClass();
	UClass* LiveAllowedClass = (WeakAllowedObjClass.IsValid()
		&& (PinType != EComposableCameraPinType::Actor || WeakAllowedObjClass->IsChildOf(AActor::StaticClass())))
		? WeakAllowedObjClass.Get()
		: FallbackClass;
	UObject* ResolvedObj = nullptr;
	if (Asset.IsValid())
	{
		if (bNonNativeAllowedClass && !WeakAllowedObjClass.IsValid())
		{
			return;
		}
		ResolvedObj = Asset.GetAsset();
		if (!ResolvedObj || !ResolvedObj->IsA(LiveAllowedClass))
		{
			return;
		}
	}
	FScopedTransaction Transaction(LOCTEXT("EditLayerObjectOverride", "Edit Layer Object Override"));
	PropertyBagHandle->NotifyPreChange();
	ValuesHandle->NotifyPreChange();
	const FPropertyBagPropertyDesc* Existing = Wrapper->PropertyBag.FindPropertyDescByName(ParameterName);
	if (!Existing
		|| Existing->ValueType != EPropertyBagPropertyType::Object
		|| Existing->ContainerTypes.Num() > 0
		|| Existing->ValueTypeObject.Get() != LiveAllowedClass
		|| !Existing->CachedProperty)
	{
		if (Existing && Existing->ContainerTypes.Num() > 0)
		{
			Wrapper->PropertyBag.RemovePropertyByName(ParameterName);
		}
		Wrapper->PropertyBag.AddProperty(ParameterName, EPropertyBagPropertyType::Object, LiveAllowedClass, /*bOverwrite=*/true);
	}
	if (Wrapper->PropertyBag.SetValueObject(ParameterName, ResolvedObj) == EPropertyBagResult::Success)
	{
		Wrapper->Values.Remove(ParameterName);
	}
	if (PropertyBagHandle->IsValidHandle())
	{
		PropertyBagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
	if (ValuesHandle->IsValidHandle())
	{
		ValuesHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
	if (PropertyBagHandle->IsValidHandle())
	{
		PropertyBagHandle->NotifyFinishedChangingProperties();
	}
	if (ValuesHandle->IsValidHandle())
	{
		ValuesHandle->NotifyFinishedChangingProperties();
	}
}

void FComposableCameraParameterTableRowCustomization::SetRuntimeBinding(
	FName Name,
	EComposableCameraPinType PinType,
	const FComposableCameraMeshParameterBinding& Binding)
{
	if (!MatchesLiveSchema(Name, PinType, nullptr, nullptr, /*bForRuntimeBinding=*/true))
	{
		return;
	}
	FComposableCameraMeshActionConfig* Action = GetActionConfigPtr();
	if (!Action || !RowPropertyHandle.IsValid() || !RowPropertyHandle->IsValidHandle())
	{
		return;
	}
	const TSharedPtr<IPropertyHandle> Handle =
		RowPropertyHandle->GetChildHandle(GET_MEMBER_NAME_CHECKED(FComposableCameraMeshActionConfig, Bindings));
	if (!Handle.IsValid() || !Handle->IsValidHandle())
	{
		return;
	}
	const FScopedTransaction Transaction(LOCTEXT("EditBinding", "Edit Mesh Parameter Binding"));
	Handle->NotifyPreChange();
	Action->Bindings.Add(Name, Binding);
	if (Handle->IsValidHandle())
	{
		Handle->NotifyPostChange(EPropertyChangeType::ValueSet);
	}
	if (Handle->IsValidHandle())
	{
		Handle->NotifyFinishedChangingProperties();
	}
}

TSharedRef<SWidget> FComposableCameraParameterTableRowCustomization::BuildRuntimeBindingWidget(
	FName Name,
	bool bDelegate,
	const FString& DefaultValue)
{
	const TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakSelf =
		StaticCastSharedRef<FComposableCameraParameterTableRowCustomization>(AsShared());
	const EComposableCameraPinType BindingPinType =
		bDelegate ? EComposableCameraPinType::Delegate : EComposableCameraPinType::Actor;

	TSharedRef<SVerticalBox> Box = SNew(SVerticalBox);
	Box->AddSlot().AutoHeight()
	[
		SNew(STextBlock)
		.Text(FText::FromString(DefaultValue))
		.Visibility_Lambda([WeakSelf, Name]() -> EVisibility
		{
			if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
			{
				return Pinned->IsParameterOverridden(Name) ? EVisibility::Collapsed : EVisibility::Visible;
			}
			return EVisibility::Visible;
		})
	];
	Box->AddSlot().AutoHeight()
	[
		SNew(SEnumComboBox, StaticEnum<EComposableCameraMeshParameterSource>())
		.Visibility_Lambda([WeakSelf, Name]() -> EVisibility
		{
			if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
			{
				return Pinned->IsParameterOverridden(Name) ? EVisibility::Visible : EVisibility::Collapsed;
			}
			return EVisibility::Collapsed;
		})
		.CurrentValue_Lambda([WeakSelf, Name]() -> int32
		{
			if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
			{
				const FComposableCameraMeshActionConfig* Action = Pinned->GetActionConfigPtr();
				return static_cast<int32>(Action ? Action->Bindings.FindRef(Name).Source : EComposableCameraMeshParameterSource::None);
			}
			return static_cast<int32>(EComposableCameraMeshParameterSource::None);
		})
		.OnEnumSelectionChanged_Lambda([WeakSelf, Name, BindingPinType](int32 Value, ESelectInfo::Type)
		{
			if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
			{
				if (const FComposableCameraMeshActionConfig* Action = Pinned->GetActionConfigPtr())
				{
					FComposableCameraMeshParameterBinding Binding = Action->Bindings.FindRef(Name);
					Binding.Source = static_cast<EComposableCameraMeshParameterSource>(Value);
					Pinned->SetRuntimeBinding(Name, BindingPinType, Binding);
				}
			}
		})
	];
	if (bDelegate)
	{
		Box->AddSlot().AutoHeight()
		[
			SNew(SEditableTextBox)
			.MaximumLength(NAME_SIZE - 1)
			.Visibility_Lambda([WeakSelf, Name]() -> EVisibility
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					return Pinned->IsParameterOverridden(Name) ? EVisibility::Visible : EVisibility::Collapsed;
				}
				return EVisibility::Collapsed;
			})
			.IsEnabled_Lambda([WeakSelf, Name]() -> bool
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					const FComposableCameraMeshActionConfig* Action = Pinned->GetActionConfigPtr();
					return Action && Action->Bindings.FindRef(Name).Source != EComposableCameraMeshParameterSource::None;
				}
				return false;
			})
			.HintText(LOCTEXT("DelegateFunction", "Matching function name on selected source"))
			.Text_Lambda([WeakSelf, Name]() -> FText
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					const FComposableCameraMeshActionConfig* Action = Pinned->GetActionConfigPtr();
					return Action ? FText::FromName(Action->Bindings.FindRef(Name).FunctionName) : FText::GetEmpty();
				}
				return FText::GetEmpty();
			})
			.OnTextCommitted_Lambda([WeakSelf, Name, BindingPinType](const FText& Text, ETextCommit::Type)
			{
				if (const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin())
				{
					if (const FComposableCameraMeshActionConfig* Action = Pinned->GetActionConfigPtr())
					{
						FComposableCameraMeshParameterBinding Binding = Action->Bindings.FindRef(Name);
						FString FunctionStr = Text.ToString();
						if (FunctionStr.Len() >= NAME_SIZE)
						{
							FunctionStr.LeftInline(NAME_SIZE - 1, EAllowShrinking::No);
						}
						Binding.FunctionName = FName(*FunctionStr);
						Pinned->SetRuntimeBinding(Name, BindingPinType, Binding);
					}
				}
			})
		];
	}
	return Box;
}

TSharedRef<SWidget> FComposableCameraParameterTableRowCustomization::BuildStructValueWidget(
	FName ParameterName,
	UScriptStruct* InStructType,
	const FString& DefaultValue)
{
	TSharedPtr<FStructOnScope> StructScope = MakeShared<FStructOnScope>(InStructType);

	bool bLoadedFromBag = false;
	if (const FComposableCameraExposedParameterValues* Wrapper = GetWrapperPtr();
		Wrapper && Wrapper->HasTypedValue(ParameterName, EComposableCameraPinType::Struct, InStructType))
	{
		if (auto R = Wrapper->PropertyBag.GetValueStruct(ParameterName, InStructType);
			R.HasValue() && R.GetValue().IsValid() && R.GetValue().GetScriptStruct() == InStructType)
		{
			InStructType->CopyScriptStruct(StructScope->GetStructMemory(), R.GetValue().GetMemory());
			bLoadedFromBag = true;
		}
	}

	if (!bLoadedFromBag)
	{
		const FString CurrentValue = GetParameterString(ParameterName, EComposableCameraPinType::Struct, InStructType, nullptr, DefaultValue);
		if (!CurrentValue.IsEmpty())
		{
			InStructType->ImportText(
				*CurrentValue,
				StructScope->GetStructMemory(),
				/*OwnerObject=*/nullptr,
				PPF_None,
				GLog,
				InStructType->GetName(),
				/*bAllowNativeOverride=*/true);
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
	TSharedPtr<IStructureDetailsView> StructView =
		PropertyModule.CreateStructureDetailView(ViewArgs, StructViewArgs, StructScope);

	const TWeakPtr<FComposableCameraParameterTableRowCustomization> WeakSelf =
		StaticCastSharedRef<FComposableCameraParameterTableRowCustomization>(AsShared());
	TWeakPtr<FStructOnScope> WeakScope = StructScope;
	const TWeakObjectPtr<UScriptStruct> WeakStructType(InStructType);
	TSharedPtr<IPropertyHandle> CapturedWrapperHandle = WrapperPropertyHandle;
	TSharedPtr<IPropertyHandle> CapturedBagHandle = PropertyBagHandle;
	TSharedPtr<IPropertyHandle> CapturedValuesHandle = ValuesHandle;
	StructView->GetOnFinishedChangingPropertiesDelegate().AddLambda(
		[WeakSelf, WeakScope, CapturedWrapperHandle, CapturedBagHandle, CapturedValuesHandle, ParameterName, WeakStructType](const FPropertyChangedEvent&)
		{
			const TSharedPtr<FComposableCameraParameterTableRowCustomization> Pinned = WeakSelf.Pin();
			TSharedPtr<FStructOnScope> ScopePinned = WeakScope.Pin();
			UScriptStruct* LiveStructType = WeakStructType.Get();
			if (!Pinned.IsValid() || !ScopePinned.IsValid() || !ScopePinned->IsValid() || !IsValid(LiveStructType) || ScopePinned->GetStruct() != LiveStructType
				|| !CapturedWrapperHandle.IsValid() || !CapturedWrapperHandle->IsValidHandle()
				|| !CapturedBagHandle.IsValid() || !CapturedBagHandle->IsValidHandle()
				|| !CapturedValuesHandle.IsValid() || !CapturedValuesHandle->IsValidHandle())
			{
				return;
			}
			if (!Pinned->MatchesLiveSchema(ParameterName, EComposableCameraPinType::Struct, LiveStructType, nullptr, /*bForRuntimeBinding=*/false))
			{
				return;
			}

			TArray<void*> RawData;
			CapturedWrapperHandle->AccessRawData(RawData);
			if (RawData.Num() != 1 || RawData[0] == nullptr)
			{
				return;
			}
			FComposableCameraExposedParameterValues* Wrapper =
				static_cast<FComposableCameraExposedParameterValues*>(RawData[0]);

			FScopedTransaction Transaction(LOCTEXT("EditParameterValue_Typed_Struct", "Edit Parameter Value"));
			CapturedBagHandle->NotifyPreChange();
			CapturedValuesHandle->NotifyPreChange();
			const FPropertyBagPropertyDesc* Existing = Wrapper->PropertyBag.FindPropertyDescByName(ParameterName);
			if (!Existing
				|| Existing->ValueType != EPropertyBagPropertyType::Struct
				|| Existing->ContainerTypes.Num() > 0
				|| Existing->ValueTypeObject.Get() != LiveStructType
				|| !Existing->CachedProperty)
			{
				if (Existing && Existing->ContainerTypes.Num() > 0)
				{
					Wrapper->PropertyBag.RemovePropertyByName(ParameterName);
				}
				Wrapper->PropertyBag.AddProperty(ParameterName, EPropertyBagPropertyType::Struct, LiveStructType, /*bOverwrite=*/true);
			}
			if (Wrapper->PropertyBag.SetValueStruct(ParameterName, FConstStructView(LiveStructType, ScopePinned->GetStructMemory())) == EPropertyBagResult::Success)
			{
				Wrapper->Values.Remove(ParameterName);
			}
			if (CapturedBagHandle->IsValidHandle())
			{
				CapturedBagHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
			}
			if (CapturedValuesHandle->IsValidHandle())
			{
				CapturedValuesHandle->NotifyPostChange(EPropertyChangeType::ValueSet);
			}
			if (CapturedBagHandle->IsValidHandle())
			{
				CapturedBagHandle->NotifyFinishedChangingProperties();
			}
			if (CapturedValuesHandle->IsValidHandle())
			{
				CapturedValuesHandle->NotifyFinishedChangingProperties();
			}
		});

	StructScopes.Add(StructScope);
	StructDetailViews.Add(StructView);

	TSharedPtr<SWidget> ViewWidget = StructView->GetWidget();
	return ViewWidget.IsValid() ? ViewWidget.ToSharedRef() : SNullWidget::NullWidget;
}

FText FComposableCameraParameterTableRowCustomization::GetFormatHint(
	EComposableCameraPinType PinType,
	UScriptStruct* StructType,
	UEnum* EnumType) const
{
	if (GetActionConfigPtr())
	{
		if (PinType == EComposableCameraPinType::Actor)
		{
			return LOCTEXT("HintMeshActor", "Choose a per-player source compatible with this Actor input, or None.");
		}
		if (PinType == EComposableCameraPinType::Delegate)
		{
			return LOCTEXT("HintMeshDelegate", "Choose a per-player source and a function matching this Delegate's signature, or None.");
		}
	}

	switch (PinType)
	{
	case EComposableCameraPinType::Bool:
		return LOCTEXT("HintBool", "true / false");
	case EComposableCameraPinType::Int32:
		return LOCTEXT("HintInt32", "integer (e.g. 42)");
	case EComposableCameraPinType::Float:
		return LOCTEXT("HintFloat", "float (e.g. 3.14)");
	case EComposableCameraPinType::Double:
		return LOCTEXT("HintDouble", "double (e.g. 3.14159)");
	case EComposableCameraPinType::Vector2D:
		return LOCTEXT("HintVector2D", "(X=1.0,Y=2.0)");
	case EComposableCameraPinType::Vector3D:
		return LOCTEXT("HintVector3D", "(X=1.0,Y=2.0,Z=3.0)");
	case EComposableCameraPinType::Vector4:
		return LOCTEXT("HintVector4", "(X=1.0,Y=2.0,Z=3.0,W=4.0)");
	case EComposableCameraPinType::Rotator:
		return LOCTEXT("HintRotator", "(Pitch=0.0,Yaw=0.0,Roll=0.0)");
	case EComposableCameraPinType::Transform:
		return LOCTEXT("HintTransform", "(Rotation=(X=0,Y=0,Z=0,W=1),Translation=(X=0,Y=0,Z=0),Scale3D=(X=1,Y=1,Z=1))");
	case EComposableCameraPinType::Actor:
		return LOCTEXT("HintActor", "Actor parameters cannot be set from a DataTable row - use Object with a class/archetype soft path instead.");
	case EComposableCameraPinType::Object:
		return LOCTEXT("HintObject", "Soft object path (e.g. /Game/Path/ToAsset.ToAsset)");
	case EComposableCameraPinType::Struct:
		return StructType
			? FText::Format(LOCTEXT("HintStruct", "Struct literal for {0} (use Unreal's ImportText format)"), FText::FromString(StructType->GetName()))
			: LOCTEXT("HintStructNoType", "Struct literal (StructType unset - invalid pin)");
	case EComposableCameraPinType::Name:
		return LOCTEXT("HintName", "FName text (e.g. MyTag)");
	case EComposableCameraPinType::Enum:
		return EnumType
			? FText::Format(LOCTEXT("HintEnum", "Enum entry name for {0} (e.g. {0}::SomeValue)"), FText::FromString(EnumType->GetName()))
			: LOCTEXT("HintEnumNoType", "Enum entry name (EnumType unset - invalid pin)");
	case EComposableCameraPinType::Delegate:
		return LOCTEXT("HintDelegate", "Delegates cannot be set from DataTable rows - bind at activation time through the K2 node.");
	default:
		return FText::GetEmpty();
	}
}

#undef LOCTEXT_NAMESPACE
