// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraRerouteGraphNode.h"

#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "GameFramework/Actor.h"
#include "UObject/Class.h"

#define LOCTEXT_NAMESPACE "ComposableCameraRerouteGraphNode"

const FName UComposableCameraRerouteGraphNode::PN_Input(TEXT("InputPin"));
const FName UComposableCameraRerouteGraphNode::PN_Output(TEXT("OutputPin"));

UComposableCameraRerouteGraphNode::UComposableCameraRerouteGraphNode()
{
	bCanRenameNode = true;
}

bool UComposableCameraRerouteGraphNode::CanCreateUnderSpecifiedSchema(const UEdGraphSchema* Schema) const
{
	return Schema && Schema->IsA<UComposableCameraNodeGraphSchema>();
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

void UComposableCameraRerouteGraphNode::NodeConnectionListChanged()
{
	Super::NodeConnectionListChanged();
	if (!GIsTransacting && Pins.Num() >= 2)
	{
		PropagatePinType();
	}
}

void UComposableCameraRerouteGraphNode::PostPasteNode()
{
	Super::PostPasteNode();
	if (Pins.Num() >= 2)
	{
		PropagatePinType();
	}
}

void UComposableCameraRerouteGraphNode::PostEditUndo()
{
	Super::PostEditUndo();

	// Do NOT call PropagatePinType() or mutate sibling links here: during
	// FTransaction::Apply(), sibling nodes may still hold UnresolvedPinReferences
	// awaiting their own UEdGraphNode::PostEditUndo(). Full post-transaction
	// reconciliation runs in UComposableCameraNodeGraph::HydrateFromTypeAsset() /
	// FComposableCameraTypeAssetEditorToolkit::PostUndo().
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

	FEdGraphPinType UpstreamType;
	UpstreamType.PinCategory = UEdGraphSchema_K2::PC_Wildcard;
	bool bFoundUpstreamType = false;

	FEdGraphPinType ConsumerType;
	ConsumerType.PinCategory = UEdGraphSchema_K2::PC_Wildcard;
	bool bFoundConsumerType = false;
	bool bConsumerConflict = false;

	while (!Stack.IsEmpty())
	{
		UComposableCameraRerouteGraphNode* Current = Stack.Pop();
		Component.Add(Current);

		UEdGraphPin* CurrentInPin = Current->GetInputPin();
		UEdGraphPin* CurrentOutPin = Current->GetOutputPin();

		for (UEdGraphPin* Pin : { CurrentInPin, CurrentOutPin })
		{
			if (!Pin)
			{
				continue;
			}
			const bool bIsInputSide = (Pin == CurrentInPin);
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
				else if (Linked->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard)
				{
					if (bIsInputSide)
					{
						if (!bFoundUpstreamType)
						{
							UpstreamType = Linked->PinType;
							bFoundUpstreamType = true;
						}
					}
					else if (!bFoundConsumerType)
					{
						ConsumerType = Linked->PinType;
						bFoundConsumerType = true;
					}
					else if (!bConsumerConflict)
					{
						if (ConsumerType.PinCategory == UEdGraphSchema_K2::PC_Object
							&& Linked->PinType.PinCategory == UEdGraphSchema_K2::PC_Object
							&& ConsumerType.ContainerType == Linked->PinType.ContainerType)
						{
							// Normalize untyped PC_Object (nullptr) to UObject::StaticClass() and keep
							// Actor vs non-Actor Object domains disjoint; promote only within the same
							// inheritance chain and flag unrelated sibling classes as a conflict.
							const UClass* BestRaw = Cast<UClass>(ConsumerType.PinSubCategoryObject.Get());
							const UClass* CandidateRaw = Cast<UClass>(Linked->PinType.PinSubCategoryObject.Get());
							const UClass* BestClass = BestRaw ? BestRaw : UObject::StaticClass();
							const UClass* CandidateClass = CandidateRaw ? CandidateRaw : UObject::StaticClass();
							if (BestClass->IsChildOf(AActor::StaticClass()) != CandidateClass->IsChildOf(AActor::StaticClass()))
							{
								bConsumerConflict = true;
							}
							else if (CandidateClass->IsChildOf(BestClass))
							{
								if (CandidateRaw || !BestRaw)
								{
									ConsumerType = Linked->PinType;
								}
							}
							else if (!BestClass->IsChildOf(CandidateClass))
							{
								bConsumerConflict = true;
							}
						}
						else if (Linked->PinType != ConsumerType)
						{
							bConsumerConflict = true;
						}
					}
				}
			}
		}
	}

	FEdGraphPinType ResolvedType;
	ResolvedType.PinCategory = UEdGraphSchema_K2::PC_Wildcard;
	if (bFoundUpstreamType)
	{
		ResolvedType = UpstreamType;
	}
	else if (bFoundConsumerType && !bConsumerConflict)
	{
		ResolvedType = ConsumerType;
	}

	const bool bIsExecType = (ResolvedType.PinCategory == UEdGraphSchema_K2::PC_Exec);
	if (bIsExecType)
	{
		// Break excess exec fan-in / fan-out links BEFORE stamping pin types so any detached
		// reroute subcomponent cleanly resets to PC_Wildcard instead of keeping stale PC_Exec.
		bool bBrokeAnyExecLink = false;
		for (UComposableCameraRerouteGraphNode* Knot : Component)
		{
			UEdGraphPin* InPin = Knot->GetInputPin();
			UEdGraphPin* OutPin = Knot->GetOutputPin();
			const bool bHasExcessIn = InPin && InPin->LinkedTo.Num() > 1;
			const bool bHasExcessOut = OutPin && OutPin->LinkedTo.Num() > 1;
			if (!bHasExcessIn && !bHasExcessOut)
			{
				continue;
			}
			Knot->Modify();
			auto BreakExcess = [&bBrokeAnyExecLink](UEdGraphPin* Pin)
			{
				if (!Pin)
				{
					return;
				}
				while (Pin->LinkedTo.Num() > 1)
				{
					UEdGraphPin* ExcessPin = Pin->LinkedTo.Last();
					if (ExcessPin && ExcessPin->GetOwningNode())
					{
						ExcessPin->GetOwningNode()->Modify();
					}
					Pin->BreakLinkTo(ExcessPin);
					bBrokeAnyExecLink = true;
				}
			};
			BreakExcess(InPin);
			BreakExcess(OutPin);
		}
		if (bBrokeAnyExecLink)
		{
			// Every knot in Component now has at most 1 input and 1 output link, so re-propagating
			// each post-split subcomponent is guaranteed not to break any further links.
			TSet<UComposableCameraRerouteGraphNode*> PostSplitVisited;
			for (UComposableCameraRerouteGraphNode* Knot : Component)
			{
				if (!PostSplitVisited.Contains(Knot))
				{
					Knot->PropagatePinTypeInternal(PostSplitVisited);
				}
			}
			return;
		}
	}

	for (UComposableCameraRerouteGraphNode* Knot : Component)
	{
		UEdGraphPin* InPin = Knot->GetInputPin();
		UEdGraphPin* OutPin = Knot->GetOutputPin();
		const bool bMutatesIn = InPin && InPin->PinType != ResolvedType;
		const bool bMutatesOut = OutPin && OutPin->PinType != ResolvedType;
		if (bMutatesIn || bMutatesOut)
		{
			Knot->Modify();
		}
		if (InPin)
		{
			InPin->PinType = ResolvedType;
		}
		if (OutPin)
		{
			OutPin->PinType = ResolvedType;
		}
	}
}

#undef LOCTEXT_NAMESPACE
