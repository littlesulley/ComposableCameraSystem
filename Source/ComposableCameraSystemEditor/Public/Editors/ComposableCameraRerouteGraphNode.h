// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraphNode.h"
#include "ComposableCameraRerouteGraphNode.generated.h"

class UEdGraphPin;

/**
 * Lightweight reroute (knot) node for the Composable Camera node graph.
 * Renders via Unreal's native control-point knot widget (ShouldDrawNodeAsControlPointOnly),
 * auto-propagates pin types across chained reroutes (both data and exec wires),
 * and is transparently bypassed by UComposableCameraNodeGraph::SyncToTypeAsset.
 */
UCLASS()
class COMPOSABLECAMERASYSTEMEDITOR_API UComposableCameraRerouteGraphNode : public UEdGraphNode
{
	GENERATED_BODY()

public:
	UComposableCameraRerouteGraphNode();

	static const FName PN_Input;
	static const FName PN_Output;

	// UEdGraphNode interface
	virtual void AllocateDefaultPins() override;
	virtual FText GetTooltipText() const override;
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
	virtual void OnRenameNode(const FString& NewName) override;
	virtual bool ShouldOverridePinNames() const override { return true; }
	virtual FText GetPinNameOverride(const UEdGraphPin& Pin) const override { return FText::GetEmpty(); }
	virtual bool CanUserDeleteNode() const override { return true; }
	virtual bool CanDuplicateNode() const override { return true; }
	virtual bool CanCreateUnderSpecifiedSchema(const UEdGraphSchema* Schema) const override;
	virtual bool CanSplitPin(const UEdGraphPin* Pin) const override { return false; }
	virtual bool ShouldDrawNodeAsControlPointOnly(int32& OutInputPinIndex, int32& OutOutputPinIndex) const override
	{
		OutInputPinIndex = 0;
		OutOutputPinIndex = 1;
		return true;
	}
	virtual UEdGraphPin* GetPassThroughPin(const UEdGraphPin* FromPin) const override;
	virtual void PinConnectionListChanged(UEdGraphPin* Pin) override;
	/** UEdGraphNode::BreakAllNodeLinks (node deletion) notifies neighbors only via NodeConnectionListChanged. */
	virtual void NodeConnectionListChanged() override;
	virtual void PostPasteNode() override;
	virtual void PostEditUndo() override;

	UEdGraphPin* GetInputPin() const { return Pins.Num() > 0 ? Pins[0] : nullptr; }
	UEdGraphPin* GetOutputPin() const { return Pins.Num() > 1 ? Pins[1] : nullptr; }

	/** Synchronize this reroute's pin type (and connected reroute chain) from any real connected pin. */
	void PropagatePinType();

private:
	void PropagatePinTypeInternal(TSet<UComposableCameraRerouteGraphNode*>& Visited);
};
