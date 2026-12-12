// Copyright 2026 Sulley. All Rights Reserved.

#include "K2Node_PlayCutsceneSequence.h"

#include "BlueprintActionDatabaseRegistrar.h"
#include "BlueprintNodeSpawner.h"
#include "EdGraphSchema_K2.h"
#include "K2Node_AddDelegate.h"
#include "K2Node_AssignmentStatement.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_TemporaryVariable.h"
#include "KismetCompiler.h"
#include "Kismet/BlueprintAsyncActionBase.h"
#include "Kismet/KismetSystemLibrary.h"

#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "ComposableCameraK2ParameterPins.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "LevelSequence.h"
#include "MovieSceneSequencePlaybackSettings.h"
#include "Utils/ComposableCameraBlueprintLibrary.h"

#define LOCTEXT_NAMESPACE "K2Node_PlayCutsceneSequence"

// Well-Known Pin Names 

const FName UK2Node_PlayCutsceneSequence::PN_LevelSequence(TEXT("InLevelSequence"));
const FName UK2Node_PlayCutsceneSequence::PN_ContextName(TEXT("ContextName"));
const FName UK2Node_PlayCutsceneSequence::PN_EnterTransition(TEXT("EnterTransition"));
const FName UK2Node_PlayCutsceneSequence::PN_PlaybackSettings(TEXT("PlaybackSettings"));
const FName UK2Node_PlayCutsceneSequence::PN_CutsceneAction(TEXT("CutsceneAction"));
const FName UK2Node_PlayCutsceneSequence::PN_OnFinished(TEXT("OnFinished"));
const FName UK2Node_PlayCutsceneSequence::PN_OnCancelled(TEXT("OnCancelled"));

// Pin Allocation 

void UK2Node_PlayCutsceneSequence::PostPasteNode()
{
	Super::PostPasteNode();
	ComposableCameraK2ParameterPins::SyncWorldContextPinAfterPaste(this);
}

void UK2Node_PlayCutsceneSequence::AllocateDefaultPins()
{
	// Exec pins 
	CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Execute);
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, UEdGraphSchema_K2::PN_Then);

	// On Finished exec output - fires when the LS ends naturally.
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, PN_OnFinished);

	// On Cancelled exec output - fires when stopped early or cancelled on invalid setup.
	CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Exec, PN_OnCancelled);

	// Input data pins 
	ComposableCameraK2ParameterPins::CreateWorldContextPinIfNeeded(this);

	// Level Sequence (ULevelSequence*).
	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = ULevelSequence::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_LevelSequence);
	}

	// Context Name (FName).
	{
		UEdGraphPin* ContextPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Name, PN_ContextName);
		ContextPin->DefaultValue = TEXT("None");
	}

	// Enter Transition (UComposableCameraTransitionDataAsset*, optional).
	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UComposableCameraTransitionDataAsset::StaticClass();
		CreatePin(EGPD_Input, PinType, PN_EnterTransition);
	}

	// Playback Settings (FMovieSceneSequencePlaybackSettings struct).
	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Struct;
		PinType.PinSubCategoryObject = FMovieSceneSequencePlaybackSettings::StaticStruct();
		CreatePin(EGPD_Input, PinType, PN_PlaybackSettings);
	}

	// Output data pins 

	// Cutscene Action (UAsyncPlayCutsceneSequence*) - the action reference.
	{
		FEdGraphPinType PinType;
		PinType.PinCategory = UEdGraphSchema_K2::PC_Object;
		PinType.PinSubCategoryObject = UAsyncPlayCutsceneSequence::StaticClass();
		CreatePin(EGPD_Output, PinType, PN_CutsceneAction);
	}

	Super::AllocateDefaultPins();
}

// Node Display 

FText UK2Node_PlayCutsceneSequence::GetTooltipText() const
{
	return LOCTEXT("Tooltip",
		"Play a level sequence as a CCS-managed cutscene.\n\n"
		"Pushes a cutscene context and starts LS playback. Camera cuts within the LS "
		"are handled via the PCM's SetViewTarget override, creating transient proxy "
		"cameras in the cutscene context.\n\n"
		"Use the Cutscene Action output to call Stop Cutscene Sequence when needed.");
}

FText UK2Node_PlayCutsceneSequence::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	return LOCTEXT("NodeTitle", "Play Cutscene Sequence");
}

FLinearColor UK2Node_PlayCutsceneSequence::GetNodeTitleColor() const
{
	// Match the async action node color (dark blue-ish).
	return FLinearColor(0.0f, 0.15f, 0.36f);
}

FSlateIcon UK2Node_PlayCutsceneSequence::GetIconAndTint(FLinearColor& OutColor) const
{
	OutColor = FLinearColor(.823f, .823f, .823f);
	return FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.LevelSequenceActor");
}

bool UK2Node_PlayCutsceneSequence::IsCompatibleWithGraph(const UEdGraph* TargetGraph) const
{
	bool bIsCompatible = false;
	if (TargetGraph && TargetGraph->GetSchema())
	{
		const EGraphType GraphType = TargetGraph->GetSchema()->GetGraphType(TargetGraph);
		bIsCompatible = (GraphType == GT_Ubergraph || GraphType == GT_Macro);
	}
	return bIsCompatible && Super::IsCompatibleWithGraph(TargetGraph);
}

// Menu Actions 

void UK2Node_PlayCutsceneSequence::GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const
{
	UClass* ActionKey = GetClass();
	if (ActionRegistrar.IsOpenForRegistration(ActionKey))
	{
		UBlueprintNodeSpawner* NodeSpawner = UBlueprintNodeSpawner::Create(GetClass());
		NodeSpawner->DefaultMenuSignature.Category = GetMenuCategory();
		NodeSpawner->DefaultMenuSignature.MenuName =
			LOCTEXT("MenuName", "Play Cutscene Sequence");
		ActionRegistrar.AddBlueprintAction(ActionKey, NodeSpawner);
	}
}

FText UK2Node_PlayCutsceneSequence::GetMenuCategory() const
{
	return LOCTEXT("MenuCategory", "ComposableCameraSystem|Level Sequence");
}

// ExpandNode 

void UK2Node_PlayCutsceneSequence::ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph)
{
	Super::ExpandNode(CompilerContext, SourceGraph);

	const UEdGraphSchema_K2* Schema = CompilerContext.GetSchema();

	UEdGraphPin* ExecPin = GetExecPin();
	UEdGraphPin* ThenPin = FindPinChecked(UEdGraphSchema_K2::PN_Then);
	UEdGraphPin* OnFinishedPin = FindPinChecked(PN_OnFinished);
	UEdGraphPin* CutsceneActionPin = FindPinChecked(PN_CutsceneAction);

	// Step 1: Create a temp variable for the proxy (UAsyncPlayCutsceneSequence*) 

	UK2Node_TemporaryVariable* ProxyTempVar =
		CompilerContext.SpawnIntermediateNode<UK2Node_TemporaryVariable>(this, SourceGraph);
	ProxyTempVar->VariableType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ProxyTempVar->VariableType.PinSubCategoryObject = UAsyncPlayCutsceneSequence::StaticClass();
	ProxyTempVar->AllocateDefaultPins();
	UEdGraphPin* ProxyVarPin = ProxyTempVar->GetVariablePin();

	// Step 2: Call the factory function (BlueprintLibrary::PlayCutsceneSequence) 

	UK2Node_CallFunction* CallFactory =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	CallFactory->SetFromFunction(UComposableCameraBlueprintLibrary::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UComposableCameraBlueprintLibrary, PlayCutsceneSequence)));
	CallFactory->AllocateDefaultPins();

	// Wire input pins to the factory call.
	// WorldContextObject is forwarded when explicitly exposed or auto-resolved via meta=(WorldContext).
	ComposableCameraK2ParameterPins::ForwardWorldContextPin(CompilerContext, this, CallFactory);
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_LevelSequence),
		*CallFactory->FindPinChecked(TEXT("InLevelSequence")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_ContextName),
		*CallFactory->FindPinChecked(TEXT("ContextName")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_EnterTransition),
		*CallFactory->FindPinChecked(TEXT("EnterTransition")));
	CompilerContext.MovePinLinksToIntermediate(*FindPinChecked(PN_PlaybackSettings),
		*CallFactory->FindPinChecked(TEXT("PlaybackSettings")));

	// Step 3: Assign factory return to temp variable 

	UK2Node_AssignmentStatement* AssignProxy =
		CompilerContext.SpawnIntermediateNode<UK2Node_AssignmentStatement>(this, SourceGraph);
	AssignProxy->AllocateDefaultPins();

	// The assignment's variable and value pin types must both be set explicitly;
	// the assignment node creates wildcard pins by default and the K2 compiler
	// raises "type of Variable is undetermined" if they remain unresolved.
	FEdGraphPinType ProxyPinType;
	ProxyPinType.PinCategory = UEdGraphSchema_K2::PC_Object;
	ProxyPinType.PinSubCategoryObject = UAsyncPlayCutsceneSequence::StaticClass();

	AssignProxy->GetVariablePin()->PinType = ProxyPinType;
	AssignProxy->GetValuePin()->PinType = ProxyPinType;

	// Wire: factory return -> assignment value.
	UEdGraphPin* FactoryReturnPin = CallFactory->GetReturnValuePin();
	FactoryReturnPin->MakeLinkTo(AssignProxy->GetValuePin());

	// Wire: temp var -> assignment variable.
	ProxyVarPin->MakeLinkTo(AssignProxy->GetVariablePin());

	// Step 4: Bind OnFinished delegate on the proxy 

	// Create a custom event that fires when OnFinished broadcasts.
	UK2Node_CustomEvent* OnFinishedEvent =
		CompilerContext.SpawnIntermediateNode<UK2Node_CustomEvent>(this, SourceGraph);
	OnFinishedEvent->CustomFunctionName =
		FName(*FString::Printf(TEXT("OnCutsceneFinished_%s"), *CompilerContext.GetGuid(this)));
	OnFinishedEvent->AllocateDefaultPins();

	// Move the OnFinished exec output pin links to the custom event's Then pin.
	CompilerContext.MovePinLinksToIntermediate(
		*OnFinishedPin,
		*OnFinishedEvent->FindPinChecked(UEdGraphSchema_K2::PN_Then));

	// Create AddDelegate node to bind the custom event to proxy->OnFinished.
	UK2Node_AddDelegate* AddDelegateNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_AddDelegate>(this, SourceGraph);
	AddDelegateNode->DelegateReference.SetExternalMember(FName(TEXT("OnFinished")), UAsyncPlayCutsceneSequence::StaticClass());
	AddDelegateNode->AllocateDefaultPins();

	// Wire: proxy temp var -> AddDelegate self (target object).
	if (UEdGraphPin* AddDelegateSelf = Schema->FindSelfPin(*AddDelegateNode, EGPD_Input))
	{
		ProxyVarPin->MakeLinkTo(AddDelegateSelf);
	}

	// Wire: custom event's delegate output -> AddDelegate's delegate input.
	if (UEdGraphPin* AddDelegateDelegatePin = AddDelegateNode->GetDelegatePin())
	{
		UEdGraphPin* EventDelegatePin = OnFinishedEvent->FindPinChecked(UK2Node_CustomEvent::DelegateOutputName);
		EventDelegatePin->MakeLinkTo(AddDelegateDelegatePin);
	}

	UEdGraphPin* LastDelegateThenPin = AddDelegateNode->FindPinChecked(UEdGraphSchema_K2::PN_Then);

	// Step 4b: Bind OnCancelled delegate if pin exists (null-safe for un-reconstructed legacy nodes).
	if (UEdGraphPin* OnCancelledPin = FindPin(PN_OnCancelled))
	{
		UK2Node_CustomEvent* OnCancelledEvent =
			CompilerContext.SpawnIntermediateNode<UK2Node_CustomEvent>(this, SourceGraph);
		OnCancelledEvent->CustomFunctionName =
			FName(*FString::Printf(TEXT("OnCutsceneCancelled_%s"), *CompilerContext.GetGuid(this)));
		OnCancelledEvent->AllocateDefaultPins();

		CompilerContext.MovePinLinksToIntermediate(
			*OnCancelledPin,
			*OnCancelledEvent->FindPinChecked(UEdGraphSchema_K2::PN_Then));

		UK2Node_AddDelegate* AddCancelledNode =
			CompilerContext.SpawnIntermediateNode<UK2Node_AddDelegate>(this, SourceGraph);
		AddCancelledNode->DelegateReference.SetExternalMember(FName(TEXT("OnCancelled")), UAsyncPlayCutsceneSequence::StaticClass());
		AddCancelledNode->AllocateDefaultPins();

		if (UEdGraphPin* AddCancelledSelf = Schema->FindSelfPin(*AddCancelledNode, EGPD_Input))
		{
			ProxyVarPin->MakeLinkTo(AddCancelledSelf);
		}
		if (UEdGraphPin* AddCancelledDelegatePin = AddCancelledNode->GetDelegatePin())
		{
			UEdGraphPin* CancelledEventPin = OnCancelledEvent->FindPinChecked(UK2Node_CustomEvent::DelegateOutputName);
			CancelledEventPin->MakeLinkTo(AddCancelledDelegatePin);
		}

		LastDelegateThenPin->MakeLinkTo(AddCancelledNode->FindPinChecked(UEdGraphSchema_K2::PN_Execute));
		LastDelegateThenPin = AddCancelledNode->FindPinChecked(UEdGraphSchema_K2::PN_Then);
	}

	// Step 5: Call Activate() on the proxy 

	UK2Node_CallFunction* CallActivate =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	CallActivate->SetFromFunction(UBlueprintAsyncActionBase::StaticClass()->FindFunctionByName(GET_FUNCTION_NAME_CHECKED(UBlueprintAsyncActionBase, Activate)));
	CallActivate->AllocateDefaultPins();

	// Wire: proxy temp var -> Activate self.
	if (UEdGraphPin* ActivateSelf = Schema->FindSelfPin(*CallActivate, EGPD_Input))
	{
		ProxyVarPin->MakeLinkTo(ActivateSelf);
	}

	// Step 6: Wire the Cutscene Action output pin 

	CompilerContext.MovePinLinksToIntermediate(*CutsceneActionPin, *ProxyVarPin);

	// Step 7: Guard against null Proxy before binding delegates / calling Activate, then wire execution chain
	//
	// ExecIn -> CallFactory -> AssignProxy -> IsValid(Proxy)?
	//                                            |-- True  -> AddDelegate(s) -> CallActivate -> ThenOut
	//                                            |-- False -> ThenOut
	UK2Node_CallFunction* IsValidFuncNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_CallFunction>(this, SourceGraph);
	IsValidFuncNode->SetFromFunction(UKismetSystemLibrary::StaticClass()->FindFunctionByName(
		GET_FUNCTION_NAME_CHECKED(UKismetSystemLibrary, IsValid)));
	IsValidFuncNode->AllocateDefaultPins();
	ProxyVarPin->MakeLinkTo(IsValidFuncNode->FindPinChecked(TEXT("Object")));

	UK2Node_IfThenElse* ValidateProxyNode =
		CompilerContext.SpawnIntermediateNode<UK2Node_IfThenElse>(this, SourceGraph);
	ValidateProxyNode->AllocateDefaultPins();
	IsValidFuncNode->GetReturnValuePin()->MakeLinkTo(ValidateProxyNode->GetConditionPin());

	CompilerContext.MovePinLinksToIntermediate(*ExecPin, *CallFactory->GetExecPin());
	CallFactory->GetThenPin()->MakeLinkTo(AssignProxy->GetExecPin());
	AssignProxy->GetThenPin()->MakeLinkTo(ValidateProxyNode->GetExecPin());
	ValidateProxyNode->GetThenPin()->MakeLinkTo(AddDelegateNode->FindPinChecked(UEdGraphSchema_K2::PN_Execute));
	LastDelegateThenPin->MakeLinkTo(CallActivate->GetExecPin());
	CompilerContext.MovePinLinksToIntermediate(*ThenPin, *CallActivate->GetThenPin());
	for (UEdGraphPin* DownstreamExec : CallActivate->GetThenPin()->LinkedTo)
	{
		if (DownstreamExec)
		{
			ValidateProxyNode->GetElsePin()->MakeLinkTo(DownstreamExec);
		}
	}

	// Clean up this node from the graph.
	BreakAllNodeLinks();
}

#undef LOCTEXT_NAMESPACE
