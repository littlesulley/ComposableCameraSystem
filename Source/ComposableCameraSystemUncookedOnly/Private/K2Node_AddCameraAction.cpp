// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_AddCameraAction.h"

#include "Actions/ComposableCameraActionBase.h"
#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "ComposableCameraK2ParameterPins.h"
#include "ComposableCameraSystemModule.h"
#include "Containers/Ticker.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_CallFunction.h"
#include "K2Node_ComposableCameraParameterizedBase.h"
#include "K2Node_TemporaryVariable.h"
#include "KismetCompiler.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/CompilerResultsLog.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Styling/AppStyle.h"
#include "Textures/SlateIcon.h"
#include "UObject/GarbageCollection.h"
#include "UObject/LinkerLoad.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectThreadContext.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_AddCameraAction"

const FName UK2Node_AddCameraAction::PN_PlayerCameraManager(TEXT("PlayerCameraManager"));
const FName UK2Node_AddCameraAction::PN_ActionAsset(TEXT("ActionAsset"));
const FName UK2Node_AddCameraAction::PN_OnlyForCurrentCamera(TEXT("bOnlyForCurrentCamera"));
const FName UK2Node_AddCameraAction::PN_ReturnValue(TEXT("ReturnValue"));

void UK2Node_AddCameraAction::PostLoad()
{
	Super::PostLoad();
	RecoverActionAssetFromPins(Pins, /*bClearIfEmpty=*/false);
	EnsureActionAssetPreloaded(CachedActionAsset);
	SubscribeToAssetChanges();

	bool bNeedsDeferredReconstruct = false;
	for (const UEdGraphPin* Pin : Pins)
	{
		if (Pin && Pin->bOrphanedPin)
		{
			bNeedsDeferredReconstruct = true;
			break;
		}
	}

	if (bNeedsDeferredReconstruct)
	{
		TWeakObjectPtr<UK2Node_AddCameraAction> WeakThis(this);
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([WeakThis](float) -> bool
		{
			if (UK2Node_AddCameraAction* StrongThis = WeakThis.Get())
			{
				UEdGraph* Graph = StrongThis->GetGraph();
				if (IsValid(StrongThis) && IsValid(Graph) && Graph->Nodes.Contains(StrongThis)
					&& FBlueprintEditorUtils::FindBlueprintForNode(StrongThis) != nullptr)
				{
					EnsureActionAssetPreloaded(StrongThis->CachedActionAsset);
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("K2 %s deferred PostLoad recovery: orphan pin detected; reconstructing now."),
						*StrongThis->GetClass()->GetName());
					StrongThis->ReconstructNode();
				}
			}
			return false;
		}), 0.0f);
	}
}

void UK2Node_AddCameraAction::BeginDestroy()
{
	if (PropertyChangedHandle.IsValid())
	{
		FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(PropertyChangedHandle);
		PropertyChangedHandle.Reset();
	}
	Super::BeginDestroy();
}

void UK2Node_AddCameraAction::PostPlacedNewNode()
{
	Super::PostPlacedNewNode();
	SubscribeToAssetChanges();
}

void UK2Node_AddCameraAction::PostPasteNode()
{
	Super::PostPasteNode();
	SubscribeToAssetChanges();
	ComposableCameraK2ParameterPins::SyncWorldContextPinAfterPaste(this);
}

void UK2Node_AddCameraAction::SubscribeToAssetChanges()
{
	if (!HasAnyFlags(RF_ClassDefaultObject) && !PropertyChangedHandle.IsValid())
	{
		PropertyChangedHandle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddUObject(
			this, &UK2Node_AddCameraAction::HandleObjectPropertyChanged);
	}
}

void UK2Node_AddCameraAction::HandleObjectPropertyChanged(
	UObject* Object, FPropertyChangedEvent& /*Event*/)
{
	UEdGraph* Graph = GetGraph();
	if (bIsReconstructing || !CachedActionAsset || !IsValid(Graph) || !Graph->Nodes.Contains(this)
		|| (Object != CachedActionAsset
			&& Object != CachedActionAsset->ActionTemplate.Get()))
	{
		return;
	}
	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForNode(this))
	{
		ReconstructNode();
		if (!Blueprint->bBeingCompiled)
		{
			FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		}
	}
}

void UK2Node_AddCameraAction::AllocateDefaultPins()
{
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	FEdGraphPinType ObjectType;
	ObjectType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ObjectType.PinSubCategoryObject = AComposableCameraPlayerCameraManager::StaticClass();
	CreatePin(EGPD_Input, ObjectType, PN_PlayerCameraManager);
	ObjectType.PinSubCategoryObject = UComposableCameraActionTypeAsset::StaticClass();
	CreatePin(EGPD_Input, ObjectType, PN_ActionAsset);
	UEdGraphPin* ScopePin = CreatePin(EGPD_Input,
		UEdGraphSchema_K2::PC_Boolean, PN_OnlyForCurrentCamera);
	ScopePin->DefaultValue = TEXT("false");
	ObjectType.PinSubCategoryObject = UComposableCameraActionBase::StaticClass();
	CreatePin(EGPD_Output, ObjectType, PN_ReturnValue);

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

namespace
{
	void PreloadSingleActionObject(UObject* Object)
	{
		if (!Object)
		{
			return;
		}
		if (UComposableCameraTypeAsset* TypeAsset = Cast<UComposableCameraTypeAsset>(Object))
		{
			UK2Node_ComposableCameraParameterizedBase::EnsureObjectPreloaded(TypeAsset);
			return;
		}
		if (Object->HasAnyFlags(RF_NeedLoad))
		{
			if (FLinkerLoad* Linker = Object->GetLinker())
			{
				Linker->Preload(Object);
			}
		}
		if (!Object->HasAnyFlags(RF_NeedLoad)
			&& ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset()
			&& (IsInGameThread() || Object->IsPostLoadThreadSafe()))
		{
			Object->ConditionalPostLoad();
		}
	}
}

void UK2Node_AddCameraAction::EnsureActionAssetPreloaded(UComposableCameraActionTypeAsset* ActionAsset)
{
	if (!ActionAsset)
	{
		return;
	}

	PreloadSingleActionObject(ActionAsset);
	if (UComposableCameraActionBase* Template = ActionAsset->ActionTemplate.Get())
	{
		PreloadSingleActionObject(Template->GetClass());
		PreloadSingleActionObject(Template);
		for (TFieldIterator<FProperty> It(Template->GetClass()); It; ++It)
		{
			FProperty* Property = *It;
			if (!UComposableCameraActionTypeAsset::IsExposableProperty(Property))
			{
				continue;
			}
			EComposableCameraPinType PinType;
			UScriptStruct* StructType = nullptr;
			UEnum* EnumType = nullptr;
			UFunction* SignatureFunction = nullptr;
			if (TryMapPropertyToPinType(Property, PinType, StructType, EnumType, &SignatureFunction))
			{
				PreloadSingleActionObject(StructType);
				PreloadSingleActionObject(EnumType);
				PreloadSingleActionObject(SignatureFunction);
			}
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
			{
				PreloadSingleActionObject(ObjProp->PropertyClass);
			}
		}
	}
}

void UK2Node_AddCameraAction::RecoverActionAssetFromPins(
	const TArray<UEdGraphPin*>& InPins, bool bClearIfEmpty)
{
	for (const UEdGraphPin* Pin : InPins)
	{
		if (!Pin || Pin->PinName != PN_ActionAsset)
		{
			continue;
		}
		if (!Pin->LinkedTo.IsEmpty())
		{
			CachedActionAsset = nullptr;
		}
		else if (UComposableCameraActionTypeAsset* Resolved =
			Cast<UComposableCameraActionTypeAsset>(Pin->DefaultObject))
		{
			CachedActionAsset = Resolved;
		}
		else if (!Pin->DefaultValue.IsEmpty())
		{
			UObject* ResolvedObj = nullptr;
			if (IsInGameThread() && !IsGarbageCollecting() && !UE::IsSavingPackage(nullptr))
			{
				const FSoftObjectPath Path(Pin->DefaultValue);
				ResolvedObj = Path.ResolveObject();
				if (!ResolvedObj && ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset())
				{
					ResolvedObj = Path.TryLoad();
				}
			}
			if (UComposableCameraActionTypeAsset* Recovered = Cast<UComposableCameraActionTypeAsset>(ResolvedObj))
			{
				CachedActionAsset = Recovered;
			}
			else if (bClearIfEmpty && ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset())
			{
				// Only clear when a real load attempt was possible; an unresolved legacy path under
				// compile-on-load / IsRoutingPostLoad must not wipe a valid cached asset (which would
				// drop every dynamic parameter pin and orphan their links).
				CachedActionAsset = nullptr;
			}
		}
		else if (bClearIfEmpty)
		{
			CachedActionAsset = nullptr;
		}
		break;
	}
}

void UK2Node_AddCameraAction::PreloadRequiredAssets()
{
	RecoverActionAssetFromPins(Pins, /*bClearIfEmpty=*/false);
	EnsureActionAssetPreloaded(CachedActionAsset);
	if (IsInGameThread() && !IsGarbageCollecting() && !UE::IsSavingPackage(nullptr))
	{
		for (const UEdGraphPin* Pin : Pins)
		{
			if (!Pin
				|| Pin->Direction != EGPD_Input
				|| !ComposableCameraK2ParameterPins::IsHardObjectPinCategory(Pin->PinType.PinCategory))
			{
				continue;
			}
			if (Pin->DefaultObject != nullptr)
			{
				PreloadSingleActionObject(Pin->DefaultObject);
				continue;
			}
			const FString& CandidatePath = !Pin->DefaultValue.IsEmpty()
				? Pin->DefaultValue
				: Pin->AutogeneratedDefaultValue;
			if (CandidatePath.IsEmpty())
			{
				continue;
			}
			if (UObject* PreloadedObj = ComposableCameraK2ParameterPins::ResolveHardObjectForPin(Pin->PinType, CandidatePath))
			{
				PreloadSingleActionObject(PreloadedObj);
			}
		}
	}
	Super::PreloadRequiredAssets();
}

void UK2Node_AddCameraAction::CreateDynamicParameterPins()
{
	DynamicParameterPinNames.Reset();
	EnsureActionAssetPreloaded(CachedActionAsset);
	if (!CachedActionAsset || !CachedActionAsset->ActionTemplate)
	{
		AdvancedPinDisplay = ENodeAdvancedPins::NoPins;
		return;
	}
	for (TFieldIterator<FProperty> It(CachedActionAsset->ActionTemplate->GetClass()); It; ++It)
	{
		FProperty* Property = *It;
		if (!UComposableCameraActionTypeAsset::IsExposableProperty(Property))
		{
			continue;
		}
		EComposableCameraPinType PinType;
		UScriptStruct* StructType = nullptr;
		UEnum* EnumType = nullptr;
		UFunction* SignatureFunction = nullptr;
		if (!TryMapPropertyToPinType(Property, PinType, StructType, EnumType,
			&SignatureFunction))
		{
			continue;
		}
		const FName Name = Property->GetFName();
		const FName PinName = ComposableCameraK2ParameterPins::PinName(Name);
		if (FindPin(PinName))
		{
			continue;
		}
		FEdGraphPinType GraphType =
			ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
				PinType, StructType, EnumType, SignatureFunction);
		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			GraphType.PinSubCategoryObject = ObjectProperty->PropertyClass;
		}
		UEdGraphPin* Pin = CreatePin(EGPD_Input, GraphType, PinName);
		Pin->PinFriendlyName = Property->GetDisplayNameText();
		Pin->PinToolTip = Property->GetToolTipText().ToString();
		Pin->bAdvancedView = true;
		Pin->bDefaultValueIsIgnored = true;
		FString ExportedDefault;
		Property->ExportText_InContainer(
			0,
			ExportedDefault,
			CachedActionAsset->ActionTemplate,
			nullptr,
			CachedActionAsset->ActionTemplate,
			PPF_None);
		ComposableCameraK2ParameterPins::AssignK2PinDefaultFromCameraString(
			*Pin,
			this,
			PinType,
			StructType,
			EnumType,
			ExportedDefault,
			/*bSeedAutogeneratedDefault=*/true,
			/*bAllowDefaultObject=*/false);
		DynamicParameterPinNames.Add(Name);
	}
	AdvancedPinDisplay = DynamicParameterPinNames.IsEmpty()
		? ENodeAdvancedPins::NoPins : ENodeAdvancedPins::Hidden;
}

void UK2Node_AddCameraAction::ReallocatePinsDuringReconstruction(
	TArray<UEdGraphPin*>& OldPins)
{
	TGuardValue<bool> Guard(bIsReconstructing, true);
	RecoverActionAssetFromPins(OldPins, /*bClearIfEmpty=*/true);
	// PC_Object pins must never carry a DefaultValue string (DefaultValueSimpleValidation hard
	// error once RewireOldPinsToNewPins copies it). Migrate a legacy path to DefaultObject.
	for (UEdGraphPin* OldPin : OldPins)
	{
		if (OldPin && OldPin->PinName == PN_ActionAsset && OldPin->LinkedTo.IsEmpty()
			&& !OldPin->DefaultValue.IsEmpty())
		{
			if (!OldPin->DefaultObject && CachedActionAsset)
			{
				const FSoftObjectPath LegacyPath(OldPin->DefaultValue);
				if (LegacyPath == FSoftObjectPath(CachedActionAsset.Get()))
				{
					OldPin->DefaultObject = CachedActionAsset;
					OldPin->AutogeneratedDefaultValue.Empty();
				}
			}
			OldPin->DefaultValue.Empty();
			OldPin->DefaultTextValue = FText::GetEmpty();
		}
	}
	if (CachedActionAsset)
	{
		EnsureActionAssetPreloaded(CachedActionAsset);
	}
	if (!ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset())
	{
		AllocateDefaultPins();
		ComposableCameraK2ParameterPins::RestoreSplitPinsWithoutSyncLoad(this, OldPins);
	}
	else
	{
		Super::ReallocatePinsDuringReconstruction(OldPins);
	}
}

void UK2Node_AddCameraAction::RefreshAsset()
{
	UEdGraphPin* Pin = FindPin(PN_ActionAsset);
	UComposableCameraActionTypeAsset* NewAsset = Pin && Pin->LinkedTo.IsEmpty()
		? Cast<UComposableCameraActionTypeAsset>(Pin->DefaultObject) : nullptr;
	if (NewAsset == CachedActionAsset)
	{
		return;
	}
	CachedActionAsset = NewAsset;
	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForNode(this))
	{
		ReconstructNode();
		if (!Blueprint->bBeingCompiled)
		{
			FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
		}
	}
	else
	{
		for (const FName& OldName : DynamicParameterPinNames)
		{
			if (UEdGraphPin* OldPin = FindPin(ComposableCameraK2ParameterPins::PinName(OldName), EGPD_Input))
			{
				ComposableCameraK2ParameterPins::CollapseConsumedSplitPin(this, OldPin);
				OldPin->BreakAllPinLinks();
				RemovePin(OldPin);
			}
		}
		CreateDynamicParameterPins();
	}
}

void UK2Node_AddCameraAction::PinDefaultValueChanged(UEdGraphPin* Pin)
{
	Super::PinDefaultValueChanged(Pin);
	if (!bIsReconstructing && Pin && Pin->PinName == PN_ActionAsset)
	{
		RefreshAsset();
	}
}

void UK2Node_AddCameraAction::PinConnectionListChanged(UEdGraphPin* Pin)
{
	Super::PinConnectionListChanged(Pin);
	if (!bIsReconstructing && Pin && Pin->PinName == PN_ActionAsset)
	{
		RefreshAsset();
	}
}

FText UK2Node_AddCameraAction::GetTooltipText() const
{
	return LOCTEXT("Tooltip", "Add a fresh Action from a Composable Camera Action asset. Connected parameter pins override its authored defaults.");
}

FText UK2Node_AddCameraAction::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	return CachedActionAsset && TitleType == ENodeTitleType::FullTitle
		? FText::Format(LOCTEXT("AssetTitle", "Add Camera Action\n{0}"),
			FText::FromString(CachedActionAsset->GetName()))
		: LOCTEXT("Title", "Add Camera Action");
}

FLinearColor UK2Node_AddCameraAction::GetNodeTitleColor() const
{
	return FLinearColor(FColor(102, 90, 229));
}

FSlateIcon UK2Node_AddCameraAction::GetIconAndTint(FLinearColor& OutColor) const
{
	OutColor = FLinearColor(.823f, .823f, .823f);
	return FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.CameraComponent");
}

void UK2Node_AddCameraAction::GetMenuActions(
	FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	if (ActionRegistrar.IsOpenForRegistration(GetClass()))
	{
		UBlueprintNodeSpawner* Spawner = UBlueprintNodeSpawner::Create(GetClass());
		Spawner->DefaultMenuSignature.Category = GetMenuCategory();
		Spawner->DefaultMenuSignature.MenuName = LOCTEXT("MenuName", "Add Camera Action from Asset");
		ActionRegistrar.AddBlueprintAction(GetClass(), Spawner);
	}
}

FText UK2Node_AddCameraAction::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Action");
}

void UK2Node_AddCameraAction::ValidateNodeDuringCompilation(
	FCompilerResultsLog& MessageLog) const
{
	Super::ValidateNodeDuringCompilation(MessageLog);
	EnsureActionAssetPreloaded(CachedActionAsset);
	const UEdGraphPin* AssetPin = FindPin(PN_ActionAsset);
	if (AssetPin && AssetPin->LinkedTo.IsEmpty() && CachedActionAsset
		&& !CachedActionAsset->ActionTemplate)
	{
		MessageLog.Error(TEXT("Add Camera Action node @@ has an asset without an Action Template."), this);
	}
}

void UK2Node_AddCameraAction::ExpandNode(
	FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	UK2Node_TemporaryVariable* BlockNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_TemporaryVariable>(this, SourceGraph);
	BlockNode->VariableType.PinCategory = UEdGraphSchema_K2::PC_Struct;
	BlockNode->VariableType.PinSubCategoryObject = FComposableCameraParameterBlock::StaticStruct();
	BlockNode->AllocateDefaultPins();
	UEdGraphPin* BlockPin = BlockNode->GetVariablePin();

	UK2Node_CallFunction* ResetBeforeNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	ResetBeforeNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ResetParameterBlock)));
	ResetBeforeNode->AllocateDefaultPins();
	BlockPin->MakeLinkTo(ResetBeforeNode->FindPinChecked(TEXT("ParameterBlock")));

	UEdGraphPin* FirstSetterExec = ResetBeforeNode->GetExecPin();
	UEdGraphPin* PreviousThen = ResetBeforeNode->GetThenPin();
	for (FName Name : DynamicParameterPinNames)
	{
		UEdGraphPin* Input = FindPin(ComposableCameraK2ParameterPins::PinName(Name));
		if (!Input)
		{
			continue;
		}
		const bool bIsSplitPin = Input->SubPins.Num() > 0;
		const bool bHasLink = ComposableCameraK2ParameterPins::HasAnyPinLink(Input);
		const bool bHasSplitEdit = bIsSplitPin && !bHasLink && ComposableCameraK2ParameterPins::HasAnyModifiedPinDefault(Input);
		if (!bHasLink && !bHasSplitEdit)
		{
			if (bIsSplitPin)
			{
				ComposableCameraK2ParameterPins::CollapseConsumedSplitPin(this, Input);
			}
			continue;
		}
		const FName SetterName =
			ComposableCameraEdGraphPinTypeUtils::ResolveTypedSetterFunctionName(Input->PinType);
		UFunction* Setter = UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(SetterName);
		if (!Setter)
		{
			CompilerContext.MessageLog.Error(TEXT("Add Camera Action node @@ has an unsupported parameter pin."), this);
			BreakAllNodeLinks();
			return;
		}
		UK2Node_CallFunction* SetterNode =
			CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
		SetterNode->SetFromFunction(Setter);
		SetterNode->AllocateDefaultPins();
		BlockPin->MakeLinkTo(SetterNode->FindPinChecked(TEXT("ParameterBlock")));
		SetterNode->FindPinChecked(TEXT("ParameterName"))->DefaultValue = Name.ToString();
		UEdGraphPin* ValuePin = SetterNode->FindPinChecked(TEXT("Value"));
		const bool bIsWildcardSetter =
			(SetterName == GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, SetParameterBlockValue));
		if (bIsWildcardSetter)
		{
			ValuePin->PinType = Input->PinType;
		}
		if (bIsSplitPin)
		{
			const bool bTransferred = ComposableCameraK2ParameterPins::TransferSplitPinToSetterValue(
				CompilerContext, SourceGraph, this, Input, ValuePin, bIsWildcardSetter);
			ComposableCameraK2ParameterPins::CollapseConsumedSplitPin(this, Input);
			if (!bTransferred)
			{
				CompilerContext.MessageLog.Error(TEXT("Add Camera Action node @@ failed to expand split struct parameter pin."), this);
				BreakAllNodeLinks();
				return;
			}
		}
		else
		{
			CompilerContext.MovePinLinksToIntermediate(*Input, *ValuePin);
		}
		if (!FirstSetterExec)
		{
			FirstSetterExec = SetterNode->GetExecPin();
		}
		if (PreviousThen)
		{
			PreviousThen->MakeLinkTo(SetterNode->GetExecPin());
		}
		PreviousThen = SetterNode->GetThenPin();
	}

	Super::ExpandNode(CompilerContext, SourceGraph);

	UK2Node_CallFunction* AddNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	AddNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, AddActionFromAsset)));
	AddNode->AllocateDefaultPins();
	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, AddNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlayerCameraManager),
		*AddNode->FindPinChecked(PN_PlayerCameraManager));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ActionAsset),
		*AddNode->FindPinChecked(PN_ActionAsset));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_OnlyForCurrentCamera),
		*AddNode->FindPinChecked(PN_OnlyForCurrentCamera));
	BlockPin->MakeLinkTo(AddNode->FindPinChecked(TEXT("Parameters")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ReturnValue),
		*AddNode->GetReturnValuePin());
	UK2Node_CallFunction* ResetAfterNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	ResetAfterNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ResetParameterBlock)));
	ResetAfterNode->AllocateDefaultPins();
	BlockPin->MakeLinkTo(ResetAfterNode->FindPinChecked(TEXT("ParameterBlock")));

	CompilerContext.MovePinLinksToIntermediate(*GetExecPin(),
		*(FirstSetterExec ? FirstSetterExec : AddNode->GetExecPin()));
	if (PreviousThen)
	{
		PreviousThen->MakeLinkTo(AddNode->GetExecPin());
	}
	AddNode->GetThenPin()->MakeLinkTo(ResetAfterNode->GetExecPin());
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(UEdGraphSchema_K2::PN_Then),
		*ResetAfterNode->GetThenPin());
	BreakAllNodeLinks();
}

#undef LOCTEXT_NAMESPACE
