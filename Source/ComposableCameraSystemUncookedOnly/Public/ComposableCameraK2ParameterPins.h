// Copyright 2026 Sulley. All Rights Reserved.
#pragma once
#include "CoreMinimal.h"

class FKismetCompilerContext;
class UEdGraph;
class UEdGraphPin;
class UK2Node;
class UK2Node_CallFunction;

/** Asset parameter names and fixed K2 control pins occupy separate namespaces. */
namespace ComposableCameraK2ParameterPins
{
	COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API FName PinName(FName ParameterName);
	COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API FName ParameterName(FName InternalPinName);
	/** Rename legacy roots and split children in place before K2 rewires by name. */
	COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API void MigrateLegacyPins(
		TConstArrayView<UEdGraphPin*> OldPins, TConstArrayView<FName> Parameters,
		TConstArrayView<FName> FixedInputs);
	/** Create an intermediate MakeLiteral node for an unconnected dynamic parameter pin's default value. */
	COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API UK2Node_CallFunction* MakeLiteralValueForPin(
		FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph,
		UK2Node* SourceNode, UEdGraphPin* SourceValuePin);
}
