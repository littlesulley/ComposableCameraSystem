// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_ActivateComposableCameraFromDataTable.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "Engine/DataTable.h"
#include "K2Node_CallFunction.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "KismetCompiler.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UObjectGlobals.h"
#if WITH_EDITOR
#include "Editor.h"
#include "Subsystems/AssetEditorSubsystem.h"
#endif

#include "ComposableCameraK2ParameterPins.h"
#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_ActivateComposableCameraFromDataTable"

namespace
{
	UComposableCameraTypeAsset* ResolveRowCameraTypeSafe(const TSoftObjectPtr<UComposableCameraTypeAsset>& SoftCameraType)
	{
		if (SoftCameraType.IsNull() || !IsInGameThread() || IsGarbageCollecting() || UE::IsSavingPackage(nullptr))
		{
			return nullptr;
		}
		if (UComposableCameraTypeAsset* AlreadyLoaded = SoftCameraType.Get())
		{
			return AlreadyLoaded;
		}
		if (UComposableCameraTypeAsset* ResolvedInMemory =
			Cast<UComposableCameraTypeAsset>(SoftCameraType.ToSoftObjectPath().ResolveObject()))
		{
			return ResolvedInMemory;
		}
		if (ComposableCameraK2ParameterPins::CanSynchronouslyLoadAsset())
		{
			return SoftCameraType.LoadSynchronous();
		}
		return nullptr;
	}
}

const FName UK2Node_ActivateComposableCameraFromDataTable::DataTablePinName(TEXT("DataTable"));
const FName UK2Node_ActivateComposableCameraFromDataTable::RowNamePinName(TEXT("RowName"));
const FName UK2Node_ActivateComposableCameraFromDataTable::PN_PlayerIndex(TEXT("PlayerIndex"));
const FName UK2Node_ActivateComposableCameraFromDataTable::PN_ReturnValue(TEXT("ReturnValue"));

void UK2Node_ActivateComposableCameraFromDataTable::PostLoad()
{
	Super::PostLoad();
	RefreshWatchedDataTableSubscription();
}

void UK2Node_ActivateComposableCameraFromDataTable::BeginDestroy()
{
	UnsubscribeFromDataTableChanged();
	Super::BeginDestroy();
}

void UK2Node_ActivateComposableCameraFromDataTable::PostReconstructNode()
{
	Super::PostReconstructNode();
	RefreshWatchedDataTableSubscription();
}

void UK2Node_ActivateComposableCameraFromDataTable::PostPasteNode()
{
	Super::PostPasteNode();
	RefreshWatchedDataTableSubscription();
}

bool UK2Node_ActivateComposableCameraFromDataTable::CanJumpToDefinition() const
{
#if WITH_EDITOR
	return CachedTypeAsset != nullptr || ResolveLiteralDataTable() != nullptr;
#else
	return false;
#endif
}

void UK2Node_ActivateComposableCameraFromDataTable::JumpToDefinition() const
{
#if WITH_EDITOR
	UObject* TargetAsset = CachedTypeAsset ? static_cast<UObject*>(CachedTypeAsset.Get()) : static_cast<UObject*>(ResolveLiteralDataTable());
	if (TargetAsset && GEditor)
	{
		if (UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			AssetEditorSubsystem->OpenEditorForAsset(TargetAsset);
		}
	}
#endif
}

void UK2Node_ActivateComposableCameraFromDataTable::AllocateDefaultPins()
{
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	UEdGraphPin* PlayerIndexPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Int, PN_PlayerIndex);
	PlayerIndexPin->DefaultValue = TEXT("0");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UDataTable::StaticClass();
		CreatePin(EGPD_Input, PinType, DataTablePinName);
	}

	UEdGraphPin* RowNamePin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Name, RowNamePinName);
	RowNamePin->DefaultValue = TEXT("None");

	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraInstance::StaticClass();
		CreatePin(EGPD_Output, PinType, PN_ReturnValue);
	}

	CreateDynamicParameterPins();
	Super::AllocateDefaultPins();
}

FText UK2Node_ActivateComposableCameraFromDataTable::GetTooltipText() const
{
	if (CachedTypeAsset)
	{
		return FText::Format(
			LOCTEXT("TooltipWithAsset", "Activate camera from DataTable row (type '{0}') with optional parameter overrides."),
			FText::FromString(CachedTypeAsset->GetName()));
	}
	return LOCTEXT("TooltipGeneric", "Activate a composable camera from a DataTable row with optional parameter overrides.");
}

FText UK2Node_ActivateComposableCameraFromDataTable::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (CachedTypeAsset && (TitleType == ENodeTitleType::FullTitle || TitleType == ENodeTitleType::EditableTitle))
	{
		return FText::Format(
			LOCTEXT("NodeTitleWithAsset", "Activate Camera (DataTable)\n{0}"),
			FText::FromString(CachedTypeAsset->GetName()));
	}
	return LOCTEXT("NodeTitleGeneric", "Activate Camera (DataTable)");
}

FLinearColor UK2Node_ActivateComposableCameraFromDataTable::GetNodeTitleColor() const
{
	return FLinearColor::FromSRGBColor(FColor(20, 150, 140));
}

void UK2Node_ActivateComposableCameraFromDataTable::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* Spawner = UBlueprintNodeSpawner::Create(GetClass());
		Spawner->DefaultMenuSignature.Category = GetMenuCategory();
		Spawner->DefaultMenuSignature.MenuName = LOCTEXT("GenericMenuName", "Activate Camera (DataTable)");
		ActionRegistrar.AddBlueprintAction(ActionKey, Spawner);
	}
}

FText UK2Node_ActivateComposableCameraFromDataTable::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Camera");
}

void UK2Node_ActivateComposableCameraFromDataTable::PinDefaultValueChanged(UEdGraphPin* Pin)
{
	Super::PinDefaultValueChanged(Pin);

	if (!Pin || bIsReconstructing || bSuppressPinDefaultValueChanged)
	{
		return;
	}

	if (Pin->PinName == DataTablePinName)
	{
		RefreshWatchedDataTableSubscription();
		ClearRowNameIfInvalidForCurrentDataTable(/*bMarkBlueprintModified=*/true);
		OnDataTablePinChangedDelegate.Broadcast();
		ResolveCameraTypeFromDataTable();
	}
	else if (Pin->PinName == RowNamePinName)
	{
		ResolveCameraTypeFromDataTable();
	}
}

void UK2Node_ActivateComposableCameraFromDataTable::PinConnectionListChanged(UEdGraphPin* Pin)
{
	Super::PinConnectionListChanged(Pin);

	if (!Pin || bIsReconstructing)
	{
		return;
	}

	if (Pin->PinName == DataTablePinName)
	{
		RefreshWatchedDataTableSubscription();
		ClearRowNameIfInvalidForCurrentDataTable(/*bMarkBlueprintModified=*/true);
		OnDataTablePinChangedDelegate.Broadcast();
		ResolveCameraTypeFromDataTable();
	}
	else if (Pin->PinName == RowNamePinName)
	{
		ResolveCameraTypeFromDataTable();
	}
}

UComposableCameraTypeAsset* UK2Node_ActivateComposableCameraFromDataTable::FindCameraTypeInLiteralRow(const TCHAR* ContextString) const
{
	const UDataTable* DataTable = ResolveLiteralDataTable();
	if (!DataTable)
	{
		return nullptr;
	}

	const UEdGraphPin* RowNamePin = FindPin(RowNamePinName, EGPD_Input);
	if (!RowNamePin || RowNamePin->LinkedTo.Num() > 0)
	{
		return nullptr;
	}

	const FName RowName(*RowNamePin->GetDefaultAsString());
	if (RowName.IsNone())
	{
		return nullptr;
	}

	const FComposableCameraParameterTableRow* Row = DataTable->FindRow<FComposableCameraParameterTableRow>(RowName, ContextString);
	return Row ? ResolveRowCameraTypeSafe(Row->CameraType) : nullptr;
}

void UK2Node_ActivateComposableCameraFromDataTable::ResolveCameraTypeFromDataTable()
{
	UComposableCameraTypeAsset* NewAsset = FindCameraTypeInLiteralRow(TEXT("K2Node ResolveCameraType"));
	if (NewAsset != CachedTypeAsset)
	{
		CachedTypeAsset = NewAsset;
		PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/true);
	}
}

void UK2Node_ActivateComposableCameraFromDataTable::RefreshWatchedDataTableSubscription()
{
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		return;
	}

	UDataTable* CurrentTable = ResolveLiteralDataTable();
	if (WatchedDataTable.Get() == CurrentTable && (!CurrentTable || WatchedDataTableChangedHandle.IsValid()))
	{
		return;
	}

	UnsubscribeFromDataTableChanged();
	if (CurrentTable)
	{
		WatchedDataTable = CurrentTable;
		WatchedDataTableChangedHandle = CurrentTable->OnDataTableChanged().AddUObject(
			this, &UK2Node_ActivateComposableCameraFromDataTable::HandleWatchedDataTableChanged);
	}
}

void UK2Node_ActivateComposableCameraFromDataTable::UnsubscribeFromDataTableChanged()
{
	if (WatchedDataTableChangedHandle.IsValid())
	{
		if (UDataTable* Table = WatchedDataTable.Get())
		{
			Table->OnDataTableChanged().Remove(WatchedDataTableChangedHandle);
		}
		WatchedDataTableChangedHandle.Reset();
	}
	WatchedDataTable.Reset();
}

void UK2Node_ActivateComposableCameraFromDataTable::HandleWatchedDataTableChanged()
{
	UEdGraph* Graph = GetGraph();
	if (bIsReconstructing || !IsValid(Graph) || !GetOuter() || !Graph->Nodes.Contains(this)
		|| FBlueprintEditorUtils::FindBlueprintForNode(this) == nullptr)
	{
		return;
	}

	ClearRowNameIfInvalidForCurrentDataTable(/*bMarkBlueprintModified=*/false);
	UComposableCameraTypeAsset* NewAsset = FindCameraTypeInLiteralRow(TEXT("K2Node DataTableChanged"));
	if (NewAsset != CachedTypeAsset)
	{
		CachedTypeAsset = NewAsset;
	}
	PruneOverridesAndReconstruct(/*bMarkBlueprintModified=*/false);
}

void UK2Node_ActivateComposableCameraFromDataTable::ClearRowNameIfInvalidForCurrentDataTable(bool bMarkBlueprintModified)
{
	UEdGraphPin* RowNamePin = FindPin(RowNamePinName, EGPD_Input);
	if (!RowNamePin || RowNamePin->LinkedTo.Num() > 0)
	{
		return;
	}

	const FString CurrentRowName = RowNamePin->GetDefaultAsString();
	if (CurrentRowName.IsEmpty() || CurrentRowName == FName(NAME_None).ToString())
	{
		return;
	}

	const UDataTable* DataTable = ResolveLiteralDataTable();
	if (!DataTable || DataTable->GetRowNames().Contains(FName(*CurrentRowName)))
	{
		return;
	}

	const FString NoneString = FName(NAME_None).ToString();
	TGuardValue<bool> SuppressGuard(bSuppressPinDefaultValueChanged, true);
	const bool bShouldMarkSchemaModified = bMarkBlueprintModified && (FBlueprintEditorUtils::FindBlueprintForNode(this) != nullptr);
	if (bMarkBlueprintModified)
	{
		RowNamePin->Modify();
	}
	if (const UEdGraphSchema* Schema = RowNamePin->GetSchema())
	{
		Schema->TrySetDefaultValue(*RowNamePin, NoneString, bShouldMarkSchemaModified);
	}
	else
	{
		if (bMarkBlueprintModified)
		{
			if (UEdGraphNode* OwningNode = RowNamePin->GetOwningNodeUnchecked())
			{
				OwningNode->Modify();
			}
		}
		RowNamePin->DefaultValue = NoneString;
	}
}

UScriptStruct* UK2Node_ActivateComposableCameraFromDataTable::GetRequiredRowStruct()
{
	return FComposableCameraParameterTableRow::StaticStruct();
}

UDataTable* UK2Node_ActivateComposableCameraFromDataTable::ResolveLiteralDataTable() const
{
	const UEdGraphPin* DataTablePin = FindPin(DataTablePinName, EGPD_Input);
	if (!DataTablePin || DataTablePin->LinkedTo.Num() > 0)
	{
		return nullptr;
	}

	UDataTable* DataTable = Cast<UDataTable>(DataTablePin->DefaultObject);
	if (!DataTable)
	{
		return nullptr;
	}

	EnsureObjectPreloaded(DataTable);

	const UScriptStruct* RowStruct = DataTable->GetRowStruct();
	return (RowStruct && RowStruct->IsChildOf(GetRequiredRowStruct())) ? DataTable : nullptr;
}

UComposableCameraTypeAsset* UK2Node_ActivateComposableCameraFromDataTable::GetParameterSourceAsset() const
{
	return CachedTypeAsset.Get();
}

void UK2Node_ActivateComposableCameraFromDataTable::RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins)
{
	UDataTable* RecoveredDataTable = RecoverAssetFromObjectPin<UDataTable>(OldPins, DataTablePinName, /*bSkipIfLinked=*/true);
	if (!RecoveredDataTable)
	{
		return;
	}

	FName RecoveredRowName = NAME_None;
	for (const UEdGraphPin* OldPin : OldPins)
	{
		if (OldPin && OldPin->PinName == RowNamePinName && OldPin->LinkedTo.Num() == 0)
		{
			const FString RowNameStr = OldPin->GetDefaultAsString();
			if (!RowNameStr.IsEmpty())
			{
				RecoveredRowName = FName(*RowNameStr);
			}
			break;
		}
	}

	if (RecoveredRowName.IsNone())
	{
		return;
	}

	const UScriptStruct* RowStruct = RecoveredDataTable->GetRowStruct();
	if (RowStruct && RowStruct->IsChildOf(GetRequiredRowStruct()))
	{
		const FComposableCameraParameterTableRow* Row =
			RecoveredDataTable->FindRow<FComposableCameraParameterTableRow>(RecoveredRowName, TEXT("K2Node Reallocate self-heal"));
		if (Row && !Row->CameraType.IsNull())
		{
			if (UComposableCameraTypeAsset* Recovered = ResolveRowCameraTypeSafe(Row->CameraType))
			{
				EnsureSourceAssetPreloaded(Recovered);
				CachedTypeAsset = Recovered;
			}
		}
	}
}

void UK2Node_ActivateComposableCameraFromDataTable::GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const
{
	OutFixedInputNames.Append({
		UEdGraphSchema_K2::PN_Execute,
		ComposableCameraK2ParameterPins::PN_WorldContextObject,
		PN_PlayerIndex,
		DataTablePinName,
		RowNamePinName
	});
}

void UK2Node_ActivateComposableCameraFromDataTable::PreloadRequiredAssets()
{
	if (UDataTable* Table = ResolveLiteralDataTable())
	{
		EnsureObjectPreloaded(Table);
	}
	if (!CachedTypeAsset)
	{
		RecoverParameterSourceAssetFromOldPins(Pins);
	}
	if (UComposableCameraTypeAsset* ResolvedAsset = FindCameraTypeInLiteralRow(TEXT("K2Node PreloadRequiredAssets")))
	{
		EnsureSourceAssetPreloaded(ResolvedAsset);
		CachedTypeAsset = ResolvedAsset;
	}
	Super::PreloadRequiredAssets();
}

void UK2Node_ActivateComposableCameraFromDataTable::OnPrePostLoadParameterSetup()
{
	if (UComposableCameraTypeAsset* ResolvedAsset = FindCameraTypeInLiteralRow(TEXT("K2Node PostLoad")))
	{
		EnsureSourceAssetPreloaded(ResolvedAsset);
		CachedTypeAsset = ResolvedAsset;
	}
	else if (CachedTypeAsset)
	{
		EnsureSourceAssetPreloaded(CachedTypeAsset);
	}
}

UClass* UK2Node_ActivateComposableCameraFromDataTable::GetExpectedReturnValueClass() const
{
	return UComposableCameraInstance::StaticClass();
}

void UK2Node_ActivateComposableCameraFromDataTable::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	UEdGraphPin* TempBlockVarPin = nullptr;
	UEdGraphPin* FirstSetterExec = nullptr;
	UEdGraphPin* LastSetterThen = nullptr;
	ExpandParameterBlockSetters(CompilerContext, SourceGraph, TempBlockVarPin, FirstSetterExec, LastSetterThen);

	Super::ExpandNode(CompilerContext, SourceGraph);

	UK2Node_CallFunction* ActivateNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	ActivateNode->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, ActivateComposableCameraFromDataTable)));
	ActivateNode->AllocateDefaultPins();

	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, ActivateNode);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlayerIndex), *ActivateNode->FindPinChecked(TEXT("PlayerIndex")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(DataTablePinName), *ActivateNode->FindPinChecked(TEXT("DataTable")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(RowNamePinName), *ActivateNode->FindPinChecked(TEXT("RowName")));
	TempBlockVarPin->MakeLinkTo(ActivateNode->FindPinChecked(TEXT("OverrideParameters")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ReturnValue), *ActivateNode->GetReturnValuePin());

	FinalizeExpandedCallNode(CompilerContext, SourceGraph, ActivateNode, TempBlockVarPin, FirstSetterExec, LastSetterThen);
}

#undef LOCTEXT_NAMESPACE
