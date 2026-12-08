// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraRerouteGraphNode.h"

#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"

#define LOCTEXT_NAMESPACE "ComposableCameraRerouteGraphNode"

const FName UComposableCameraRerouteGraphNode::PN_Input(TEXT("InputPin"));
const FName UComposableCameraRerouteGraphNode::PN_Output(TEXT("OutputPin"));

UComposableCameraRerouteGraphNode::UComposableCameraRerouteGraphNode()
{
	bCanRenameNode = true;
}

void UComposableCameraRerouteGraphNode::AllocateDefaultPins()
{
	UEdGraphPin* InputPin = CreatePin(EGPD_Input, UEdGraphSchema_K2::PC_Wildcard, PN_Input);
	UEdGraphPin* OutputPin = CreatePin(EGPD_Output, UEdGraphSchema_K2::PC_Wildcard, PN_Output);
	InputPin->bDefaultValueIsIgnored = true;
	OutputPin->bDefaultValueIsIgnored = true;
}

FText UComposableCameraRerouteGraphNode::GetTooltipText() const
{
	return LOCTEXT("RerouteTooltip", "Reroute Node (reroutes wires)");
}

FText UComposableCameraRerouteGraphNode::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	if (TitleType == ENodeTitleType::EditableTitle)
	{
		return FText::FromString(NodeComment);
	}
	if (TitleType == ENodeTitleType::MenuTitle)
	{
		return LOCTEXT("RerouteMenuTitle", "Add Reroute Node...");
	}
	return LOCTEXT("RerouteTitle", "Reroute Node");
}

void UComposableCameraRerouteGraphNode::OnRenameNode(const FString& NewName)
{
	NodeComment = NewName;
}

UEdGraphPin* UComposableCameraRerouteGraphNode::GetPassThroughPin(const UEdGraphPin* FromPin) const
{
	if (!FromPin)
	{
		return nullptr;
	}
	if (FromPin == GetInputPin())
	{
		return GetOutputPin();
	}
	if (FromPin == GetOutputPin())
	{
		return GetInputPin();
	}
	return nullptr;
}

void UComposableCameraRerouteGraphNode::PinConnectionListChanged(UEdGraphPin* /*Pin*/)
{
	PropagatePinType();
}

void UComposableCameraRerouteGraphNode::PostEditUndo()
{
	Super::PostEditUndo();
	PropagatePinType();
}

void UComposableCameraRerouteGraphNode::PropagatePinType()
{
	TSet<UComposableCameraRerouteGraphNode*> Visited;
	PropagatePinTypeInternal(Visited);
}

void UComposableCameraRerouteGraphNode::PropagatePinTypeInternal(TSet<UComposableCameraRerouteGraphNode*>& Visited)
{
	// Collect the entire connected component of reroute nodes and find any
	// concrete (non-wildcard) pin attached to the component.
	TArray<UComposableCameraRerouteGraphNode*> Component;
	TArray<UComposableCameraRerouteGraphNode*> Stack;
	Stack.Add(this);
	Visited.Add(this);

	FEdGraphPinType ResolvedType;
	ResolvedType.PinCategory = UEdGraphSchema_K2::PC_Wildcard;
	bool bFoundConcreteType = false;

	while (!Stack.IsEmpty())
	{
		UComposableCameraRerouteGraphNode* Current = Stack.Pop();
		Component.Add(Current);

		for (UEdGraphPin* Pin : { Current->GetInputPin(), Current->GetOutputPin() })
		{
			if (!Pin)
			{
				continue;
			}
			for (UEdGraphPin* Linked : Pin->LinkedTo)
			{
				if (!Linked || !Linked->GetOwningNode())
				{
					continue;
				}
				if (UComposableCameraRerouteGraphNode* Neighbor = Cast<UComposableCameraRerouteGraphNode>(Linked->GetOwningNode()))
				{
					if (!Visited.Contains(Neighbor))
					{
						Visited.Add(Neighbor);
						Stack.Add(Neighbor);
					}
				}
				else if (!bFoundConcreteType && Linked->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard)
				{
					ResolvedType = Linked->PinType;
					bFoundConcreteType = true;
				}
			}
		}
	}

	const bool bIsExecType = (ResolvedType.PinCategory == UEdGraphSchema_K2::PC_Exec);
	for (UComposableCameraRerouteGraphNode* Knot : Component)
	{
		if (UEdGraphPin* InPin = Knot->GetInputPin())
		{
			InPin->PinType = ResolvedType;
			if (bIsExecType)
			{
				while (InPin->LinkedTo.Num() > 1)
				{
					InPin->BreakLinkTo(InPin->LinkedTo.Last());
				}
			}
		}
		if (UEdGraphPin* OutPin = Knot->GetOutputPin())
		{
			OutPin->PinType = ResolvedType;
			if (bIsExecType)
			{
				while (OutPin->LinkedTo.Num() > 1)
				{
					OutPin->BreakLinkTo(OutPin->LinkedTo.Last());
				}
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE
