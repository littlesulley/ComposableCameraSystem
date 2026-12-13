// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "ComposableCameraEdGraphPinTypeUtils.h"
#include "ComposableCameraK2ParameterPins.h"
#include "ComposableCameraEditorStyle.h"
#include "Editors/ComposableCameraConnectionDrawingPolicy.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraBeginPlayStartGraphNode.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphSchema_K2.h"
#include "GameFramework/Actor.h"
#include "GraphEditorActions.h"
#include "ScopedTransaction.h"
#include "ToolMenu.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Styling/AppStyle.h"
#include "UObject/UObjectIterator.h"
#include "Framework/Application/SlateApplication.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraNodeGraphSchema"

namespace ComposableCameraNodeGraphSchemaPrivate
{
	struct FChainMask
	{
		bool bHasCamera = false;
		bool bHasCompute = false;

		bool HasBoth() const
		{
			return bHasCamera && bHasCompute;
		}
	};

	static bool IsGetVariableNode(const UEdGraphNode* Node)
	{
		const UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node);
		return VarNode != nullptr && !VarNode->bIsSetter;
	}

	/** Cycle-guarded helper collecting all definite chains (Camera / Compute) reachable from Node.
	 *  For SetVariable nodes, traverses (a) ExecIn backward, (b) ExecOut forward (both through reroutes
	 *  and chained SetVariables), and (c) Value input's non-GetVariable upstream real nodes through reroutes. */
	static void CollectDefiniteChainsForNode(
		const UEdGraphNode* Node,
		FChainMask& OutMask,
		TSet<const UEdGraphNode*>& Visited)
	{
		if (!Node || Visited.Contains(Node))
		{
			return;
		}
		Visited.Add(Node);

		if (Node->IsA<UComposableCameraBeginPlayStartGraphNode>())
		{
			OutMask.bHasCompute = true;
			return;
		}

		if (Node->IsA<UComposableCameraStartGraphNode>() || Node->IsA<UComposableCameraOutputGraphNode>())
		{
			OutMask.bHasCamera = true;
			return;
		}

		if (const UComposableCameraNodeGraphNode* CameraGraphNode = Cast<UComposableCameraNodeGraphNode>(Node))
		{
			const bool bIsCompute = CameraGraphNode->NodeTemplate
				? CameraGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>()
				: CameraGraphNode->bIsComputeNode;
			if (bIsCompute)
			{
				OutMask.bHasCompute = true;
			}
			else
			{
				OutMask.bHasCamera = true;
			}
			return;
		}

		if (const UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
		{
			if (!VarNode->bIsSetter)
			{
				// Get variable nodes are chain-agnostic pure data readers.
				return;
			}

			auto WalkThroughReroutes = [&](const UEdGraphPin* StartPin, bool bWalkBackward)
			{
				if (!StartPin)
				{
					return;
				}
				TSet<const UComposableCameraRerouteGraphNode*> LocalVisitedKnots;
				TArray<const UEdGraphPin*, TInlineAllocator<8>> PinStack;
				PinStack.Add(StartPin);
				while (!PinStack.IsEmpty())
				{
					const UEdGraphPin* CurrPin = PinStack.Pop();
					for (const UEdGraphPin* Linked : CurrPin->LinkedTo)
					{
						const UEdGraphNode* Neighbor = Linked ? Linked->GetOwningNode() : nullptr;
						if (!Neighbor)
						{
							continue;
						}
						if (const UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(Neighbor))
						{
							if (!LocalVisitedKnots.Contains(Knot))
							{
								LocalVisitedKnots.Add(Knot);
								const UEdGraphPin* NextPin = bWalkBackward ? Knot->GetInputPin() : Knot->GetOutputPin();
								if (NextPin)
								{
									PinStack.Add(NextPin);
								}
							}
						}
						else if (!IsGetVariableNode(Neighbor))
						{
							CollectDefiniteChainsForNode(Neighbor, OutMask, Visited);
						}
					}
				}
			};

			// (a) ExecIn backward (through reroutes and chained SetVariable nodes).
			if (const UEdGraphPin* ExecIn = VarNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input))
			{
				WalkThroughReroutes(ExecIn, /*bWalkBackward=*/true);
			}

			// (b) ExecOut forward (through reroutes and chained SetVariable nodes).
			if (const UEdGraphPin* ExecOut = VarNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output))
			{
				WalkThroughReroutes(ExecOut, /*bWalkBackward=*/false);
			}

			// (c) Value input's non-GetVariable upstream real nodes (through reroutes).
			if (const UEdGraphPin* ValueIn = VarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input))
			{
				WalkThroughReroutes(ValueIn, /*bWalkBackward=*/true);
			}
			return;
		}

		if (const UComposableCameraRerouteGraphNode* Reroute = Cast<UComposableCameraRerouteGraphNode>(Node))
		{
			for (const UEdGraphPin* Pin : { Reroute->GetInputPin(), Reroute->GetOutputPin() })
			{
				if (!Pin)
				{
					continue;
				}
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					const UEdGraphNode* Neighbor = Linked ? Linked->GetOwningNode() : nullptr;
					if (Neighbor && !IsGetVariableNode(Neighbor))
					{
						CollectDefiniteChainsForNode(Neighbor, OutMask, Visited);
					}
				}
			}
			return;
		}

		OutMask.bHasCamera = true;
	}
}

// Connection Validation 

const FPinConnectionResponse UComposableCameraNodeGraphSchema::CanCreateConnection(const UEdGraphPin* A, const UEdGraphPin* B) const
{
	if (!A || !B)
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("NullPin", "Invalid pin."));
	}

	// Disallow self-connections.
	if (A->GetOwningNode() == B->GetOwningNode())
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW, LOCTEXT("SameNode", "Cannot connect a node to itself."));
	}

	// Ensure one is output and the other is input.
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;

	if (A->Direction == EGPD_Output && B->Direction == EGPD_Input)
	{
		OutputPin = A;
		InputPin = B;
	}
	else if (A->Direction == EGPD_Input && B->Direction == EGPD_Output)
	{
		OutputPin = B;
		InputPin = A;
	}
	else
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
			LOCTEXT("SameDirection", "Cannot connect two pins of the same direction."));
	}

	const bool bOutputIsWildcard = OutputPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard;
	const bool bInputIsWildcard = InputPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Wildcard;
	const bool bOutputIsWildcardReroute =
		bOutputIsWildcard && OutputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>();
	const bool bInputIsWildcardReroute =
		bInputIsWildcard && InputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>();

	// Execution pin handling
	const bool bIsExecConnection =
		OutputPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
	const bool bTargetIsExec =
		InputPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;

	// Exec pins can only connect to other exec pins (or a wildcard reroute).
	// Missing-variable PC_Wildcard data pins are NOT reroutes and must never connect to PC_Exec.
	if (!bOutputIsWildcardReroute && !bInputIsWildcardReroute && bIsExecConnection != bTargetIsExec)
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
			LOCTEXT("ExecMismatch", "Cannot connect execution pins to data pins."));
	}

	// Collect real non-reroute upstream sources and downstream targets (nodes and pins) across any reroute chains.
	TArray<const UEdGraphNode*, TInlineAllocator<4>> UpstreamRealNodes;
	TArray<const UEdGraphPin*, TInlineAllocator<4>> UpstreamRealPins;
	{
		if (!OutputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>())
		{
			UpstreamRealNodes.Add(OutputPin->GetOwningNode());
			UpstreamRealPins.Add(OutputPin);
		}
		else
		{
			TSet<const UEdGraphNode*> Visited;
			TArray<const UComposableCameraRerouteGraphNode*, TInlineAllocator<8>> KnotStack;
			KnotStack.Add(CastChecked<UComposableCameraRerouteGraphNode>(OutputPin->GetOwningNode()));
			while (!KnotStack.IsEmpty())
			{
				const UComposableCameraRerouteGraphNode* Knot = KnotStack.Pop();
				if (!Knot || Visited.Contains(Knot)) continue;
				Visited.Add(Knot);
				if (const UEdGraphPin* InPin = Knot->GetInputPin())
				{
					for (const UEdGraphPin* Linked : InPin->LinkedTo)
					{
						const UEdGraphNode* Owner = Linked ? Linked->GetOwningNode() : nullptr;
						if (!Owner) continue;
						if (const UComposableCameraRerouteGraphNode* PrevKnot = Cast<UComposableCameraRerouteGraphNode>(Owner))
						{
							KnotStack.Add(PrevKnot);
						}
						else
						{
							UpstreamRealNodes.AddUnique(Owner);
							UpstreamRealPins.AddUnique(Linked);
						}
					}
				}
			}
		}
	}

	TArray<const UEdGraphNode*, TInlineAllocator<8>> DownstreamRealNodes;
	TArray<const UEdGraphPin*, TInlineAllocator<8>> DownstreamRealPins;
	{
		if (!InputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>())
		{
			DownstreamRealNodes.Add(InputPin->GetOwningNode());
			DownstreamRealPins.Add(InputPin);
		}
		else
		{
			TSet<const UEdGraphNode*> Visited;
			TArray<const UComposableCameraRerouteGraphNode*, TInlineAllocator<8>> KnotStack;
			KnotStack.Add(CastChecked<UComposableCameraRerouteGraphNode>(InputPin->GetOwningNode()));
			while (!KnotStack.IsEmpty())
			{
				const UComposableCameraRerouteGraphNode* Knot = KnotStack.Pop();
				if (!Knot || Visited.Contains(Knot)) continue;
				Visited.Add(Knot);
				if (const UEdGraphPin* OutPin = Knot->GetOutputPin())
				{
					for (const UEdGraphPin* Linked : OutPin->LinkedTo)
					{
						const UEdGraphNode* Owner = Linked ? Linked->GetOwningNode() : nullptr;
						if (!Owner) continue;
						if (const UComposableCameraRerouteGraphNode* NextKnot = Cast<UComposableCameraRerouteGraphNode>(Owner))
						{
							KnotStack.Add(NextKnot);
						}
						else
						{
							DownstreamRealNodes.AddUnique(Owner);
							DownstreamRealPins.AddUnique(Linked);
						}
					}
				}
			}
		}
	}

	// Enforce exec-vs-data separation across wildcard reroutes (e.g. a wildcard reroute attached to
	// a missing-variable PC_Wildcard Value pin or conflicting data consumers must not bridge PC_Exec).
	const bool bAnyExecPin = bIsExecConnection || bTargetIsExec
		|| UpstreamRealPins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; })
		|| DownstreamRealPins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; });
	if (bAnyExecPin)
	{
		for (const UEdGraphPin* SrcPin : UpstreamRealPins)
		{
			if (SrcPin && SrcPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("ExecMismatch", "Cannot connect execution pins to data pins."));
			}
		}
		for (const UEdGraphPin* DstPin : DownstreamRealPins)
		{
			if (DstPin && DstPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("ExecMismatch", "Cannot connect execution pins to data pins."));
			}
		}
	}

	for (const UEdGraphNode* SrcNode : UpstreamRealNodes)
	{
		for (const UEdGraphNode* DstNode : DownstreamRealNodes)
		{
			if (SrcNode == DstNode)
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("SameNodeThroughReroute", "Cannot connect a node to itself."));
			}
			if (!bAnyExecPin
				&& SrcNode->IsA<UComposableCameraVariableGraphNode>()
				&& DstNode->IsA<UComposableCameraVariableGraphNode>())
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("VarToVar", "Variable nodes must be connected to camera node pins, not to each other."));
			}
		}
	}

	// Reject any directed cycle (reroute-to-reroute, multi-node exec cycle, or multi-node data cycle).
	{
		const bool bDomainExec = bAnyExecPin;
		const bool bRerouteOnlyCheck = OutputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>()
			&& InputPin->GetOwningNode()->IsA<UComposableCameraRerouteGraphNode>()
			&& bOutputIsWildcard && bInputIsWildcard
			&& !bAnyExecPin;

		TSet<const UEdGraphNode*> Visited;
		TArray<const UEdGraphNode*, TInlineAllocator<16>> Stack;
		Stack.Add(InputPin->GetOwningNode());
		while (!Stack.IsEmpty())
		{
			const UEdGraphNode* Curr = Stack.Pop();
			if (Curr == OutputPin->GetOwningNode())
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("GraphCycle", "Cannot create a cycle in the node graph."));
			}
			if (!Curr || Visited.Contains(Curr))
			{
				continue;
			}
			Visited.Add(Curr);

			if (const UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(Curr))
			{
				if (const UEdGraphPin* Out = Knot->GetOutputPin())
				{
					for (const UEdGraphPin* Linked : Out->LinkedTo)
					{
						if (Linked && Linked->GetOwningNode())
						{
							Stack.Add(Linked->GetOwningNode());
						}
					}
				}
			}
			else if (!bRerouteOnlyCheck)
			{
				for (const UEdGraphPin* OutPin : Curr->Pins)
				{
					if (!OutPin || OutPin->Direction != EGPD_Output)
					{
						continue;
					}
					const bool bPinIsExec = OutPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
					if (bPinIsExec != bDomainExec)
					{
						continue;
					}
					for (const UEdGraphPin* Linked : OutPin->LinkedTo)
					{
						if (Linked && Linked->GetOwningNode())
						{
							Stack.Add(Linked->GetOwningNode());
						}
					}
				}
			}
		}
	}

	// Cross-chain enforcement.
	// Allow cross-chain data wires from Get variable nodes (including via Reroutes).
	const bool bOutputIsGetVariable = [&]()
	{
		if (UpstreamRealNodes.IsEmpty())
		{
			return false;
		}
		for (const UEdGraphNode* SrcNode : UpstreamRealNodes)
		{
			if (!ComposableCameraNodeGraphSchemaPrivate::IsGetVariableNode(SrcNode))
			{
				return false;
			}
		}
		return true;
	}();

	// Enforce cross-chain isolation across every reachable real node (including SetVariable nodes'
	// ExecIn, ExecOut, and Value chains through reroutes and chained SetVariables).
	// GetVariable sources are pure chain-agnostic data readers and may fan out to both chains.
	if (!bOutputIsGetVariable)
	{
		ComposableCameraNodeGraphSchemaPrivate::FChainMask CombinedChains;
		TSet<const UEdGraphNode*> ChainVisited;
		for (const UEdGraphNode* SrcNode : UpstreamRealNodes)
		{
			if (!ComposableCameraNodeGraphSchemaPrivate::IsGetVariableNode(SrcNode))
			{
				ComposableCameraNodeGraphSchemaPrivate::CollectDefiniteChainsForNode(SrcNode, CombinedChains, ChainVisited);
			}
		}
		if (UpstreamRealNodes.IsEmpty())
		{
			ComposableCameraNodeGraphSchemaPrivate::CollectDefiniteChainsForNode(
				OutputPin->GetOwningNode(), CombinedChains, ChainVisited);
		}
		for (const UEdGraphNode* DstNode : DownstreamRealNodes)
		{
			ComposableCameraNodeGraphSchemaPrivate::CollectDefiniteChainsForNode(DstNode, CombinedChains, ChainVisited);
		}
		if (CombinedChains.HasBoth())
		{
			return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
				LOCTEXT("CrossChainDisallowed",
					"Cannot wire across the camera chain and BeginPlay compute chain."));
		}
	}

	// For exec connections: single connection per exec in AND per exec out.
	if (bAnyExecPin)
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_BREAK_OTHERS_AB,
			LOCTEXT("ExecConnectionAllowed", ""));
	}

	// Data pin handling
	const bool bSourceIsVariableNode =
		OutputPin->GetOwningNode()->IsA<UComposableCameraVariableGraphNode>();
	const bool bTargetIsVariableNode =
		InputPin->GetOwningNode()->IsA<UComposableCameraVariableGraphNode>();
	if (bSourceIsVariableNode && bTargetIsVariableNode)
	{
		return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
			LOCTEXT("VarToVar", "Variable nodes must be connected to camera node pins, not to each other."));
	}

	auto CheckPinTypeCompatibility = [](const FEdGraphPinType& SrcType, const FEdGraphPinType& DstType) -> TOptional<FPinConnectionResponse>
	{
		if (SrcType.PinCategory == UEdGraphSchema_K2::PC_Wildcard
			|| DstType.PinCategory == UEdGraphSchema_K2::PC_Wildcard)
		{
			return {};
		}
		if (!ArePinTypesCompatible(SrcType, DstType))
		{
			if (SrcType.PinCategory == UEdGraphSchema_K2::PC_Real
				&& DstType.PinCategory == UEdGraphSchema_K2::PC_Real
				&& SrcType.PinSubCategory != DstType.PinSubCategory)
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("FloatDoubleMismatch", "Float and Double pins cannot alias directly; insert a 'Math: Float To Double' or 'Math: Double To Float' node."));
			}
			return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
				LOCTEXT("TypeMismatch", "Pin types are not compatible."));
		}
		return {};
	};

	// Enforce type compatibility on direct endpoints (wildcard reroute pins accept any pin type).
	if (TOptional<FPinConnectionResponse> DirectMismatch = CheckPinTypeCompatibility(OutputPin->PinType, InputPin->PinType))
	{
		return DirectMismatch.GetValue();
	}

	// Enforce type compatibility across every reachable real (SrcPin, DstPin) pair through reroutes
	// so fanned-out reroutes cannot bypass covariant PC_Object downcast or Actor/Object domain checks.
	for (const UEdGraphPin* SrcPin : UpstreamRealPins)
	{
		for (const UEdGraphPin* DstPin : DownstreamRealPins)
		{
			if (TOptional<FPinConnectionResponse> PairMismatch = CheckPinTypeCompatibility(SrcPin->PinType, DstPin->PinType))
			{
				return PairMismatch.GetValue();
			}
		}
	}

	// Check that no downstream target input pin (directly or through reroutes) is exposed as a parameter.
	// (Only applicable to regular camera node graph nodes, not the Output node.)
	for (const UEdGraphPin* DstPin : DownstreamRealPins)
	{
		if (const UComposableCameraNodeGraphNode* TargetGraphNode =
			Cast<UComposableCameraNodeGraphNode>(DstPin->GetOwningNode()))
		{
			if (TargetGraphNode->IsInputPinExposed(DstPin->PinName))
			{
				return FPinConnectionResponse(CONNECT_RESPONSE_DISALLOW,
					LOCTEXT("PinExposed", "This input pin is exposed as a camera parameter. Unexpose it first."));
			}
		}
	}

	// Single source per input: break existing connections on whichever side is the input pin.
	return FPinConnectionResponse(
		(A == InputPin) ? CONNECT_RESPONSE_BREAK_OTHERS_A : CONNECT_RESPONSE_BREAK_OTHERS_B,
		LOCTEXT("ConnectionAllowed", ""));
}

bool UComposableCameraNodeGraphSchema::TryCreateConnection(UEdGraphPin* A, UEdGraphPin* B) const
{
	const FPinConnectionResponse Response = CanCreateConnection(A, B);
	if (Response.Response == CONNECT_RESPONSE_DISALLOW)
	{
		return false;
	}

	// Determine input and output.
	UEdGraphPin* OutputPin = (A->Direction == EGPD_Output) ? A: B;
	UEdGraphPin* InputPin = (A->Direction == EGPD_Input) ? A: B;

	// Break existing connections based on the response type.
	if (Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_AB)
	{
		// Exec pins: single connection per exec in AND per exec out.
		OutputPin->BreakAllPinLinks(/*bNotifyNodes=*/true);
		InputPin->BreakAllPinLinks(/*bNotifyNodes=*/true);
	}
	else if (Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_A)
	{
		A->BreakAllPinLinks(/*bNotifyNodes=*/true);
	}
	else if (Response.Response == CONNECT_RESPONSE_BREAK_OTHERS_B)
	{
		B->BreakAllPinLinks(/*bNotifyNodes=*/true);
	}

	OutputPin->MakeLinkTo(InputPin);

	if (UComposableCameraRerouteGraphNode* OutKnot = Cast<UComposableCameraRerouteGraphNode>(OutputPin->GetOwningNode()))
	{
		OutKnot->PropagatePinType();
	}
	if (UComposableCameraRerouteGraphNode* InKnot = Cast<UComposableCameraRerouteGraphNode>(InputPin->GetOwningNode()))
	{
		InKnot->PropagatePinType();
	}

	if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(OutputPin->GetOwningNode()->GetGraph()))
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}

	return true;
}

void UComposableCameraNodeGraphSchema::BreakSinglePinLink(UEdGraphPin* SourcePin, UEdGraphPin* TargetPin) const
{
	const FScopedTransaction Transaction(LOCTEXT("BreakSinglePinLink", "Break Pin Link"), !GIsTransacting);
	Super::BreakSinglePinLink(SourcePin, TargetPin);

	if (SourcePin)
	{
		if (UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(SourcePin->GetOwningNode()))
		{
			Knot->PropagatePinType();
		}
	}
	if (TargetPin)
	{
		if (UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(TargetPin->GetOwningNode()))
		{
			Knot->PropagatePinType();
		}
	}

	UEdGraphPin* AnyPin = SourcePin ? SourcePin : TargetPin;
	if (AnyPin && AnyPin->GetOwningNode())
	{
		if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(AnyPin->GetOwningNode()->GetGraph()))
		{
			NodeGraph->SyncAndNotifyGraphChanged();
		}
	}
}

void UComposableCameraNodeGraphSchema::BreakPinLinks(UEdGraphPin& TargetPin, bool bSendsNodeNotification) const
{
	const FScopedTransaction Transaction(LOCTEXT("BreakPinLinks", "Break Pin Links"), !GIsTransacting);
	TArray<UComposableCameraRerouteGraphNode*> AffectedKnots;
	if (UComposableCameraRerouteGraphNode* SelfKnot = Cast<UComposableCameraRerouteGraphNode>(TargetPin.GetOwningNode()))
	{
		AffectedKnots.Add(SelfKnot);
	}
	for (UEdGraphPin* Linked : TargetPin.LinkedTo)
	{
		if (Linked)
		{
			if (UComposableCameraRerouteGraphNode* LinkedKnot = Cast<UComposableCameraRerouteGraphNode>(Linked->GetOwningNode()))
			{
				AffectedKnots.AddUnique(LinkedKnot);
			}
		}
	}

	Super::BreakPinLinks(TargetPin, bSendsNodeNotification);

	for (UComposableCameraRerouteGraphNode* Knot : AffectedKnots)
	{
		Knot->PropagatePinType();
	}

	if (TargetPin.GetOwningNode())
	{
		if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(TargetPin.GetOwningNode()->GetGraph()))
		{
			NodeGraph->SyncAndNotifyGraphChanged();
		}
	}
}

void UComposableCameraNodeGraphSchema::BreakNodeLinks(UEdGraphNode& TargetNode) const
{
	const FScopedTransaction Transaction(LOCTEXT("BreakNodeLinks", "Break Node Links"), !GIsTransacting);
	TArray<UComposableCameraRerouteGraphNode*> AffectedKnots;
	if (UComposableCameraRerouteGraphNode* SelfKnot = Cast<UComposableCameraRerouteGraphNode>(&TargetNode))
	{
		AffectedKnots.Add(SelfKnot);
	}
	for (UEdGraphPin* Pin : TargetNode.Pins)
	{
		if (!Pin) continue;
		for (UEdGraphPin* Linked : Pin->LinkedTo)
		{
			if (Linked)
			{
				if (UComposableCameraRerouteGraphNode* LinkedKnot = Cast<UComposableCameraRerouteGraphNode>(Linked->GetOwningNode()))
				{
					AffectedKnots.AddUnique(LinkedKnot);
				}
			}
		}
	}

	Super::BreakNodeLinks(TargetNode);

	for (UComposableCameraRerouteGraphNode* Knot : AffectedKnots)
	{
		Knot->PropagatePinType();
	}

	if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(TargetNode.GetGraph()))
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}
}

bool UComposableCameraNodeGraphSchema::SafeDeleteNodeFromGraph(UEdGraph* Graph, UEdGraphNode* NodeToDelete) const
{
	if (!Graph || !NodeToDelete || NodeToDelete->GetGraph() != Graph || !NodeToDelete->CanUserDeleteNode())
	{
		return false;
	}

	const FScopedTransaction Transaction(LOCTEXT("SafeDeleteNodeTransaction", "Delete Node"));
	Graph->Modify();
	NodeToDelete->Modify();
	NodeToDelete->DestroyNode();
	if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(Graph))
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}
	return true;
}

void UComposableCameraNodeGraphSchema::OnPinConnectionDoubleCicked(
	UEdGraphPin* PinA,
	UEdGraphPin* PinB,
	const FVector2f& GraphPosition) const
{
	if (!PinA || !PinB || !PinA->GetOwningNode() || !PinB->GetOwningNode())
	{
		return;
	}
	UEdGraph* Graph = PinA->GetOwningNode()->GetGraph();
	if (!Graph)
	{
		return;
	}

	UEdGraphPin* OutputPin = (PinA->Direction == EGPD_Output) ? PinA : PinB;
	UEdGraphPin* InputPin = (PinA->Direction == EGPD_Input) ? PinA : PinB;
	if (OutputPin->Direction != EGPD_Output || InputPin->Direction != EGPD_Input)
	{
		return;
	}

	// Match SGraphNodeKnot's SKnotNodeDefinitions::NodeSpacerSize (42x24) so the
	// control-point dot lands centered directly on the double-clicked wire.
	const FVector2f KnotSpacerSize(42.0f, 24.0f);
	const FVector2f KnotTopLeft = GraphPosition - (KnotSpacerSize * 0.5f);

	const FScopedTransaction Transaction(LOCTEXT("InsertRerouteNode", "Insert Reroute Node"));
	Graph->Modify();
	OutputPin->Modify();
	InputPin->Modify();

	UComposableCameraRerouteGraphNode* Reroute = NewObject<UComposableCameraRerouteGraphNode>(Graph, NAME_None, RF_Transactional);
	Reroute->CreateNewGuid();
	Reroute->NodePosX = FMath::RoundToInt(KnotTopLeft.X);
	Reroute->NodePosY = FMath::RoundToInt(KnotTopLeft.Y);
	Reroute->AllocateDefaultPins();
	Graph->AddNode(Reroute, /*bFromUI=*/true, /*bSelectNewNode=*/true);

	OutputPin->BreakLinkTo(InputPin);
	OutputPin->MakeLinkTo(Reroute->GetInputPin());
	Reroute->GetOutputPin()->MakeLinkTo(InputPin);
	Reroute->PropagatePinType();

	if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(Graph))
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}
}

// Context Menu 

/**
 * Graph action for spawning a new camera node.
 */
struct FComposableCameraNodeGraphSchemaAction_NewNode: public FEdGraphSchemaAction
{
	TSubclassOf<UComposableCameraCameraNodeBase> NodeClass;

	FComposableCameraNodeGraphSchemaAction_NewNode() {}

	FComposableCameraNodeGraphSchemaAction_NewNode(FText InNodeCategory, FText InMenuDesc, FText InToolTip, int32 InGrouping,
		TSubclassOf<UComposableCameraCameraNodeBase> InNodeClass)
		: FEdGraphSchemaAction(MoveTemp(InNodeCategory), MoveTemp(InMenuDesc), MoveTemp(InToolTip), InGrouping)
		, NodeClass(InNodeClass)
	{
	}

	virtual UEdGraphNode* PerformAction(UEdGraph* ParentGraph, UEdGraphPin* FromPin,
		const FVector2D Location, bool bSelectNewNode = true) override
	{
		if (!NodeClass || !ParentGraph)
		{
			return nullptr;
		}

		// Wrap both node creation and FromPin auto-wiring in a single outer
		// transaction so breaking any prior link on FromPin and wiring the new
		// node are recorded atomically with AddNodeToGraph (which opens a nested
		// FScopedTransaction). Ctrl+Z then removes the new node and restores
		// FromPin's previous connection cleanly with zero dangling pin links.
		FScopedTransaction Transaction(LOCTEXT("AddAndWireNode", "Add Camera Node"));
		UEdGraphNode* NewGraphNode = UComposableCameraNodeGraphSchema::AddNodeToGraph(ParentGraph, NodeClass, Location);
		if (!NewGraphNode)
		{
			Transaction.Cancel();
			return nullptr;
		}

		if (FromPin && ParentGraph->GetSchema())
		{
			const EEdGraphPinDirection TargetDirection = (FromPin->Direction == EGPD_Output) ? EGPD_Input : EGPD_Output;
			for (UEdGraphPin* CandidatePin : NewGraphNode->Pins)
			{
				if (CandidatePin && CandidatePin->Direction == TargetDirection && !CandidatePin->bHidden)
				{
					if (ParentGraph->GetSchema()->CanCreateConnection(FromPin, CandidatePin).Response != CONNECT_RESPONSE_DISALLOW)
					{
						if (UEdGraphNode* FromOwningNode = FromPin->GetOwningNode())
						{
							FromOwningNode->Modify();
						}
						ParentGraph->GetSchema()->TryCreateConnection(FromPin, CandidatePin);
						break;
					}
				}
			}
		}
		return NewGraphNode;
	}
};

/**
 * Graph action for spawning a Get/Set variable graph node.
 */
struct FComposableCameraNodeGraphSchemaAction_NewVariableNode: public FEdGraphSchemaAction
{
	/** Stable identity of the target internal variable. Preferred over VariableName
	 * because it survives renames. */
	FGuid VariableGuid;
	FName VariableName;
	bool bIsSetter = false;

	FComposableCameraNodeGraphSchemaAction_NewVariableNode() {}

	FComposableCameraNodeGraphSchemaAction_NewVariableNode(FText InNodeCategory, FText InMenuDesc, FText InToolTip, int32 InGrouping,
		FGuid InVariableGuid, FName InVariableName, bool bInIsSetter)
		: FEdGraphSchemaAction(MoveTemp(InNodeCategory), MoveTemp(InMenuDesc), MoveTemp(InToolTip), InGrouping)
		, VariableGuid(InVariableGuid)
		, VariableName(InVariableName)
		, bIsSetter(bInIsSetter)
	{
	}

	virtual UEdGraphNode* PerformAction(UEdGraph* ParentGraph, UEdGraphPin* FromPin,
		const FVector2D Location, bool bSelectNewNode = true) override
	{
		if (!ParentGraph || VariableName.IsNone())
		{
			return nullptr;
		}

		// Open our own transaction so Ctrl+Z cleanly removes the new variable
		// node AND any wire TryCreateConnection lays down below, as a single
		// atomic unit. UEdGraphSchema does not auto-wrap PerformAction in a
		// transaction; without this wrapping, the add-variable-node action
		// produces zero undo records. See the matching comment in
		// UComposableCameraNodeGraphSchema::AddNodeToGraph.
		const FScopedTransaction Transaction(bIsSetter
				? LOCTEXT("AddSetVariableNode", "Add Set Variable Node")
				: LOCTEXT("AddGetVariableNode", "Add Get Variable Node"));
		ParentGraph->Modify();

		UComposableCameraVariableGraphNode* NewVarNode = NewObject<UComposableCameraVariableGraphNode>(ParentGraph, NAME_None, RF_Transactional);
		NewVarNode->VariableGuid = VariableGuid;
		NewVarNode->VariableName = VariableName;
		NewVarNode->bIsSetter = bIsSetter;
		NewVarNode->CreateNewGuid();
		NewVarNode->NodePosX = Location.X;
		NewVarNode->NodePosY = Location.Y;
		NewVarNode->AllocateDefaultPins();

		ParentGraph->AddNode(NewVarNode, /*bFromUI=*/true, bSelectNewNode);

		// Auto-wire to the pin the user dragged from, if compatible. When
		// dragging off an exec pin onto a new Set node, prefer wiring into the
		// Set's exec pin rather than its Value pin (which would be a type
		// mismatch and silently fail). The schema's TryCreateConnection will
		// validate and break any incompatible link itself.
		if (FromPin)
		{
			const bool bFromExec = FromPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;

			UEdGraphPin* PreferredTarget = nullptr;
			if (bFromExec && bIsSetter)
			{
				PreferredTarget = (FromPin->Direction == EGPD_Output)
					? NewVarNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input)
					: NewVarNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
			}
			else
			{
				PreferredTarget = NewVarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value);
			}

			bool bAutoConnected = false;
			if (PreferredTarget)
			{
				bAutoConnected = ParentGraph->GetSchema()->TryCreateConnection(FromPin, PreferredTarget);
			}
			if (bAutoConnected)
			{
				return NewVarNode;
			}
		}

		if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(ParentGraph))
		{
			NodeGraph->SyncAndNotifyGraphChanged();
		}

		return NewVarNode;
	}
};

void UComposableCameraNodeGraphSchema::GetGraphContextActions(FGraphContextMenuBuilder& ContextMenuBuilder) const
{
	// Thin dispatcher: emit camera-node palette actions, then compute-node
	// palette actions, then variable palette actions if we can resolve the
	// owning type asset. Each sub-palette is implemented as an independent
	// static helper - adding a new palette category means adding a new
	// Build*PaletteActions call here, nothing else.

	BuildCameraNodePaletteActions(ContextMenuBuilder);
	BuildComputeNodePaletteActions(ContextMenuBuilder);

	// Variable palette requires the owning type asset for its InternalVariables
	// / ExposedVariables arrays. Prefer the graph's back-reference, fall back
	// to the graph outer for assets or paths that don't set OwningTypeAsset.
	UComposableCameraTypeAsset* TypeAsset = nullptr;
	if (const UComposableCameraNodeGraph* NodeGraph =
			Cast<UComposableCameraNodeGraph>(ContextMenuBuilder.CurrentGraph))
	{
		TypeAsset = NodeGraph->OwningTypeAsset;
	}
	if (!TypeAsset && ContextMenuBuilder.CurrentGraph)
	{
		TypeAsset = Cast<UComposableCameraTypeAsset>(ContextMenuBuilder.CurrentGraph->GetOuter());
	}

	if (TypeAsset)
	{
		BuildVariablePaletteActions(ContextMenuBuilder, TypeAsset);
	}

	struct FComposableCameraNodeGraphSchemaAction_NewReroute : public FEdGraphSchemaAction
	{
		FComposableCameraNodeGraphSchemaAction_NewReroute()
			: FEdGraphSchemaAction(
				LOCTEXT("UtilityCategory", "Utilities"),
				LOCTEXT("AddRerouteAction", "Add Reroute Node..."),
				LOCTEXT("AddRerouteTooltip", "Add a reroute knot node to organize wires."),
				0)
		{
		}

		virtual UEdGraphNode* PerformAction(UEdGraph* ParentGraph, UEdGraphPin* FromPin,
			const FVector2D Location, bool bSelectNewNode = true) override
		{
			if (!ParentGraph)
			{
				return nullptr;
			}
			const FVector2D KnotTopLeft = Location - FVector2D(21.0, 12.0);
			const FScopedTransaction Transaction(LOCTEXT("AddRerouteTransaction", "Add Reroute Node"));
			ParentGraph->Modify();
			UComposableCameraRerouteGraphNode* Reroute = NewObject<UComposableCameraRerouteGraphNode>(ParentGraph, NAME_None, RF_Transactional);
			Reroute->CreateNewGuid();
			Reroute->NodePosX = FMath::RoundToInt(KnotTopLeft.X);
			Reroute->NodePosY = FMath::RoundToInt(KnotTopLeft.Y);
			Reroute->AllocateDefaultPins();
			ParentGraph->AddNode(Reroute, /*bFromUI=*/true, bSelectNewNode);
			if (FromPin)
			{
				UEdGraphPin* TargetPin = (FromPin->Direction == EGPD_Output) ? Reroute->GetInputPin() : Reroute->GetOutputPin();
				if (TargetPin)
				{
					ParentGraph->GetSchema()->TryCreateConnection(FromPin, TargetPin);
				}
			}
			return Reroute;
		}
	};

	struct FComposableCameraNodeGraphSchemaAction_NewComment : public FEdGraphSchemaAction
	{
		FComposableCameraNodeGraphSchemaAction_NewComment()
			: FEdGraphSchemaAction(
				LOCTEXT("UtilityCategory", "Utilities"),
				LOCTEXT("AddCommentAction", "Add Comment..."),
				LOCTEXT("AddCommentTooltip", "Add a comment box to annotate and group nodes."),
				0)
		{
		}

		virtual UEdGraphNode* PerformAction(UEdGraph* ParentGraph, UEdGraphPin* /*FromPin*/,
			const FVector2D Location, bool bSelectNewNode = true) override
		{
			if (!ParentGraph)
			{
				return nullptr;
			}
			const FScopedTransaction Transaction(LOCTEXT("AddCommentTransaction", "Add Comment"));
			ParentGraph->Modify();
			UEdGraphNode_Comment* CommentNode = NewObject<UEdGraphNode_Comment>(ParentGraph, NAME_None, RF_Transactional);
			CommentNode->CreateNewGuid();
			CommentNode->NodePosX = FMath::RoundToInt(Location.X);
			CommentNode->NodePosY = FMath::RoundToInt(Location.Y);
			CommentNode->NodeWidth = 400;
			CommentNode->NodeHeight = 200;
			CommentNode->NodeComment = TEXT("Comment");
			ParentGraph->AddNode(CommentNode, /*bFromUI=*/true, bSelectNewNode);
			if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(ParentGraph))
			{
				if (NodeGraph->OwningTypeAsset)
				{
					NodeGraph->OwningTypeAsset->MarkPackageDirty();
				}
			}
			return CommentNode;
		}
	};

	ContextMenuBuilder.AddAction(MakeShared<FComposableCameraNodeGraphSchemaAction_NewReroute>());
	if (!ContextMenuBuilder.FromPin)
	{
		ContextMenuBuilder.AddAction(MakeShared<FComposableCameraNodeGraphSchemaAction_NewComment>());
	}
}

// Graph Palette Builders 

void UComposableCameraNodeGraphSchema::BuildCameraNodePaletteActions(FGraphContextMenuBuilder& ContextMenuBuilder)
{
	const UEdGraphPin* FromPin = ContextMenuBuilder.FromPin;
	const bool bFilterByDataPin = FromPin != nullptr
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard;
	if (bFilterByDataPin && ClassifyChainForNode(FromPin->GetOwningNode()) == EComposableCameraGraphChain::Compute)
	{
		return;
	}

	// Gather all non-abstract subclasses of UComposableCameraCameraNodeBase,
	// *excluding* compute node subclasses. The compute chain palette lives
	// in its own category (BuildComputeNodePaletteActions below) so authors
	// can't accidentally drop a compute node into the per-frame camera
	// palette and then be confused about why it doesn't tick.
	TArray<UClass*> NodeClasses;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		if (Class->IsChildOf(UComposableCameraCameraNodeBase::StaticClass())
			&& !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists)
			&& Class != UComposableCameraCameraNodeBase::StaticClass()
			&& !Class->IsChildOf(UComposableCameraComputeNodeBase::StaticClass())
			&& !Class->GetName().StartsWith(TEXT("SKEL_"))
			&& !Class->GetName().StartsWith(TEXT("REINST_")))
		{
			if (bFilterByDataPin)
			{
				UComposableCameraCameraNodeBase* MutableCDO =
					const_cast<UComposableCameraCameraNodeBase*>(Class->GetDefaultObject<UComposableCameraCameraNodeBase>());
				if (!MutableCDO)
				{
					continue;
				}
				const EComposableCameraPinDirection NeededDir = (FromPin->Direction == EGPD_Output)
					? EComposableCameraPinDirection::Input
					: EComposableCameraPinDirection::Output;
				TArray<FComposableCameraNodePinDeclaration> Decls;
				MutableCDO->GatherAllPinDeclarations(Decls);
				bool bHasCompatiblePin = false;
				for (const FComposableCameraNodePinDeclaration& Decl : Decls)
				{
					if (Decl.Direction != NeededDir)
					{
						continue;
					}
					if (Decl.Direction == EComposableCameraPinDirection::Input && !Decl.bDefaultAsPin)
					{
						continue;
					}
					const FEdGraphPinType CandidateType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
						Decl.PinType, Decl.StructType, Decl.EnumType, Decl.SignatureFunction);
					const bool bCompat = (FromPin->Direction == EGPD_Output)
						? ArePinTypesCompatible(FromPin->PinType, CandidateType)
						: ArePinTypesCompatible(CandidateType, FromPin->PinType);
					if (bCompat)
					{
						bHasCompatiblePin = true;
						break;
					}
				}
				if (!bHasCompatiblePin)
				{
					continue;
				}
			}
			NodeClasses.Add(Class);
		}
	}

	// Sort alphabetically by the *resolved* display name (the same name the
	// palette and the eventual graph node title will show), so a class that
	// declares `meta=(DisplayName="Aim Lock")` lands in 'A' rather than wherever
	// its raw `UComposableCameraXyzNode` identifier would have sorted to. For
	// classes with no DisplayName metadata, the helper just returns the legacy
	// munged name, which is monotonic in the class name - so this is a no-op
	// for every node class that exists today.
	NodeClasses.Sort([](const UClass& A, const UClass& B)
	{
		const FText DisplayA = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(&A);
		const FText DisplayB = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(&B);
		return DisplayA.CompareTo(DisplayB) < 0;
	});

	for (UClass* Class: NodeClasses)
	{
		// Display name resolution lives on the shared graph-node base so the
		// palette entry here matches the title that
		// UComposableCameraNodeGraphNode::GetNodeTitle will produce after the
		// node is dropped into the graph. Honors UCLASS meta=(DisplayName=...)
		// when present, falls back to legacy class-name munging otherwise.
		const FText MenuDesc = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(Class);
		FText Tooltip = FText::Format(LOCTEXT("AddNodeTooltip", "Add a {0} node"), MenuDesc);

		// Per-class palette category: read off the CDO's PaletteCategory
		// FName field. C++ nodes set it in their constructor; Blueprint
		// subclasses set it via Class Defaults. Fallback "Misc" when unset
		// or null CDO. The "|" separator nests the per-class subcategory
		// under the "Camera Nodes" root automatically (UE's
		// FEdGraphSchemaAction::Category honors "|" as a path delimiter).
		const UComposableCameraCameraNodeBase* NodeCDO =
			Class->GetDefaultObject<UComposableCameraCameraNodeBase>();
		const FName SubCategoryName = (NodeCDO && !NodeCDO->PaletteCategory.IsNone())
			? NodeCDO->PaletteCategory: FName(TEXT("Misc"));
		const FText Category = FText::Format(LOCTEXT("CameraNodesCategoryFmt", "Camera Nodes|{0}"),
			FText::FromName(SubCategoryName));

		TSharedPtr<FComposableCameraNodeGraphSchemaAction_NewNode> Action =
			MakeShared<FComposableCameraNodeGraphSchemaAction_NewNode>(Category, MenuDesc, Tooltip, 0,
				TSubclassOf<UComposableCameraCameraNodeBase>(Class));

		ContextMenuBuilder.AddAction(Action);
	}
}

void UComposableCameraNodeGraphSchema::BuildComputeNodePaletteActions(FGraphContextMenuBuilder& ContextMenuBuilder)
{
	const UEdGraphPin* FromPin = ContextMenuBuilder.FromPin;
	const bool bFilterByDataPin = FromPin != nullptr
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard;
	if (bFilterByDataPin && ClassifyChainForNode(FromPin->GetOwningNode()) == EComposableCameraGraphChain::Camera)
	{
		return;
	}

	// Gather all non-abstract subclasses of UComposableCameraComputeNodeBase.
	// Compute nodes inherit from UComposableCameraCameraNodeBase (they reuse
	// the pin plumbing), so BuildCameraNodePaletteActions above explicitly
	// filters them OUT to prevent double-listing. The palette category
	// "Compute Nodes" is the sole surface where a user can spawn a compute
	// node onto the graph.
	TArray<UClass*> ComputeClasses;
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		if (Class->IsChildOf(UComposableCameraComputeNodeBase::StaticClass())
			&& !Class->HasAnyClassFlags(CLASS_Abstract | CLASS_NewerVersionExists)
			&& Class != UComposableCameraComputeNodeBase::StaticClass()
			&& !Class->GetName().StartsWith(TEXT("SKEL_"))
			&& !Class->GetName().StartsWith(TEXT("REINST_")))
		{
			if (bFilterByDataPin)
			{
				UComposableCameraCameraNodeBase* MutableCDO =
					const_cast<UComposableCameraCameraNodeBase*>(Class->GetDefaultObject<UComposableCameraCameraNodeBase>());
				if (!MutableCDO)
				{
					continue;
				}
				const EComposableCameraPinDirection NeededDir = (FromPin->Direction == EGPD_Output)
					? EComposableCameraPinDirection::Input
					: EComposableCameraPinDirection::Output;
				TArray<FComposableCameraNodePinDeclaration> Decls;
				MutableCDO->GatherAllPinDeclarations(Decls);
				bool bHasCompatiblePin = false;
				for (const FComposableCameraNodePinDeclaration& Decl : Decls)
				{
					if (Decl.Direction != NeededDir)
					{
						continue;
					}
					if (Decl.Direction == EComposableCameraPinDirection::Input && !Decl.bDefaultAsPin)
					{
						continue;
					}
					const FEdGraphPinType CandidateType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
						Decl.PinType, Decl.StructType, Decl.EnumType, Decl.SignatureFunction);
					const bool bCompat = (FromPin->Direction == EGPD_Output)
						? ArePinTypesCompatible(FromPin->PinType, CandidateType)
						: ArePinTypesCompatible(CandidateType, FromPin->PinType);
					if (bCompat)
					{
						bHasCompatiblePin = true;
						break;
					}
				}
				if (!bHasCompatiblePin)
				{
					continue;
				}
			}
			ComputeClasses.Add(Class);
		}
	}

	// Same display-name resolution as the camera palette - honors
	// meta=(DisplayName="...") first, falls back to legacy munging.
	ComputeClasses.Sort([](const UClass& A, const UClass& B)
	{
		const FText DisplayA = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(&A);
		const FText DisplayB = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(&B);
		return DisplayA.CompareTo(DisplayB) < 0;
	});

	for (UClass* Class: ComputeClasses)
	{
		const FText MenuDesc = UComposableCameraGraphNodeBase::GetCameraNodeDisplayNameForClass(Class);
		const FText Tooltip = FText::Format(LOCTEXT("AddComputeNodeTooltip",
				"Add a {0} compute node (runs once on BeginPlay before the first tick)."),
			MenuDesc);

		// Same CDO-based per-class subcategory rule as the camera palette
		// above, just nested under "Compute Nodes" instead of "Camera Nodes".
		// Compute nodes inherit PaletteCategory from
		// UComposableCameraCameraNodeBase, so the read path is identical.
		const UComposableCameraCameraNodeBase* NodeCDO =
			Class->GetDefaultObject<UComposableCameraCameraNodeBase>();
		const FName SubCategoryName = (NodeCDO && !NodeCDO->PaletteCategory.IsNone())
			? NodeCDO->PaletteCategory: FName(TEXT("Misc"));
		const FText Category = FText::Format(LOCTEXT("ComputeNodesCategoryFmt", "Compute Nodes|{0}"),
			FText::FromName(SubCategoryName));

		TSharedPtr<FComposableCameraNodeGraphSchemaAction_NewNode> Action =
			MakeShared<FComposableCameraNodeGraphSchemaAction_NewNode>(Category, MenuDesc, Tooltip, 0,
				TSubclassOf<UComposableCameraCameraNodeBase>(Class));

		ContextMenuBuilder.AddAction(Action);
	}
}

void UComposableCameraNodeGraphSchema::BuildVariablePaletteActions(FGraphContextMenuBuilder& ContextMenuBuilder,
	const UComposableCameraTypeAsset* TypeAsset)
{
	// Add one Get and one Set action per variable declared on the type asset.
	// Variables live in two author-facing arrays: InternalVariables (fully
	// internal - the caller can't touch them at activation time) and
	// ExposedVariables (caller may override the initial value through the
	// ParameterBlock at activation, but after that they behave identically to
	// internal variables). From the graph's point of view both kinds are
	// first-class read/write slots, so the authoring affordance is the same.
	//
	// They're routed into separate palette sub-categories ("Variables|Get|
	// Internal" / "|Exposed") so the author can see at a glance which ones
	// accept caller overrides. Both kinds produce the same purple variable
	// graph node type - the runtime distinction lives purely on the type
	// asset, not on the node.
	//
	// Caller contract: TypeAsset must be non-null. The dispatcher above does
	// the null check once; we don't repeat it here.
	check(TypeAsset);

	const UEdGraphPin* FromPin = ContextMenuBuilder.FromPin;
	const bool bFilterByDataPin = FromPin != nullptr
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec
		&& FromPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Wildcard;
	if (bFilterByDataPin && FromPin->GetOwningNode() && FromPin->GetOwningNode()->IsA<UComposableCameraVariableGraphNode>())
	{
		return;
	}

	auto EmitVariableActions = [&ContextMenuBuilder, FromPin, bFilterByDataPin](const TArray<FComposableCameraInternalVariable>& Variables,
		const FText& GetCategory,
		const FText& SetCategory)
	{
		for (const FComposableCameraInternalVariable& Variable: Variables)
		{
			if (Variable.VariableName.IsNone())
			{
				continue;
			}

			bool bAllowGet = true;
			bool bAllowSet = true;
			if (bFilterByDataPin)
			{
				const FEdGraphPinType VarPinType = ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType(
					Variable.VariableType, Variable.StructType, Variable.EnumType);
				bAllowGet = (FromPin->Direction == EGPD_Input)
					&& ArePinTypesCompatible(VarPinType, FromPin->PinType);
				bAllowSet = (FromPin->Direction == EGPD_Output)
					&& ArePinTypesCompatible(FromPin->PinType, VarPinType);
			}

			// VariableName is both the runtime key AND the display label - 
			// there is no separate DisplayName field on
			// FComposableCameraInternalVariable.
			const FText DisplayName = FText::FromName(Variable.VariableName);

			// Get action.
			if (bAllowGet)
			{
				const FText MenuDesc = FText::Format(LOCTEXT("GetVarActionFmt", "Get {0}"), DisplayName);
				const FText Tooltip = FText::Format(LOCTEXT("GetVarActionTooltipFmt",
						"Add a Get node that reads the current value of '{0}'."),
					DisplayName);

				TSharedPtr<FComposableCameraNodeGraphSchemaAction_NewVariableNode> Action =
					MakeShared<FComposableCameraNodeGraphSchemaAction_NewVariableNode>(GetCategory, MenuDesc, Tooltip, 0,
						Variable.VariableGuid, Variable.VariableName, /*bInIsSetter=*/false);

				ContextMenuBuilder.AddAction(Action);
			}

			// Set action.
			if (bAllowSet)
			{
				const FText MenuDesc = FText::Format(LOCTEXT("SetVarActionFmt", "Set {0}"), DisplayName);
				const FText Tooltip = FText::Format(LOCTEXT("SetVarActionTooltipFmt",
						"Add a Set node that writes the connected value to '{0}'."),
					DisplayName);

				TSharedPtr<FComposableCameraNodeGraphSchemaAction_NewVariableNode> Action =
					MakeShared<FComposableCameraNodeGraphSchemaAction_NewVariableNode>(SetCategory, MenuDesc, Tooltip, 0,
						Variable.VariableGuid, Variable.VariableName, /*bInIsSetter=*/true);

				ContextMenuBuilder.AddAction(Action);
			}
		}
	};

	EmitVariableActions(TypeAsset->InternalVariables,
		LOCTEXT("InternalVariableGetCategory", "Variables|Get|Internal"),
		LOCTEXT("InternalVariableSetCategory", "Variables|Set|Internal"));

	EmitVariableActions(TypeAsset->ExposedVariables,
		LOCTEXT("ExposedVariableGetCategory", "Variables|Get|Exposed"),
		LOCTEXT("ExposedVariableSetCategory", "Variables|Set|Exposed"));
}

// Per-Node / Per-Pin Context Menu 

void UComposableCameraNodeGraphSchema::GetContextMenuActions(class UToolMenu* Menu, class UGraphNodeContextMenuContext* Context) const
{
	Super::GetContextMenuActions(Menu, Context);

	if (!Context || !Menu)
	{
		return;
	}

	const UEdGraphPin* ClickedPin = Context->Pin;
	const UEdGraphNode* ClickedNode = Context->Node;

	// Classify the right-click. Three mutually-exclusive branches:
	//
	// pin-on-node -> signal the graph so the toolkit's deferred selection
	// handler can suppress its details-panel repoint, then
	// add the pin quick-actions if the pin is an exposable
	// camera-node data input.
	//
	// node-only -> add runtime-debug and/or Delete node-body actions.
	//
	// neither->nothing (the graph-level palette is built elsewhere, in
	// GetGraphContextActions).
	//
	// The flag is set via MarkPinContextMenuRequested rather than a direct
	// field poke so the entire pin-context signal lifecycle lives in two
	// methods on UComposableCameraNodeGraph.
	if (ClickedPin && ClickedNode)
	{
		if (UComposableCameraNodeGraph* OwningGraph =
			Cast<UComposableCameraNodeGraph>(const_cast<UEdGraph*>(ClickedNode->GetGraph())))
		{
			OwningGraph->MarkPinContextMenuRequested();
		}

		if (UComposableCameraNodeGraphNode* CameraGraphNode =
			Cast<UComposableCameraNodeGraphNode>(const_cast<UEdGraphNode*>(ClickedNode)))
		{
			if (!CameraGraphNode->NodeTemplate)
			{
				return;
			}
			if (ClickedPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec)
			{
				BuildPinContextMenuActions(Menu, CameraGraphNode, ClickedPin);
			}
		}
		return;
	}

	if (ClickedNode)
	{
		BuildNodeContextMenuActions(Menu, ClickedNode);
	}
}

// Context Menu Builders 

UComposableCameraVariableGraphNode* UComposableCameraNodeGraphSchema::PromotePinToVariable(
	UComposableCameraNodeGraphNode* CameraGraphNode,
	FName PinName,
	EEdGraphPinDirection Direction,
	bool bExposedVariable)
{
	if (!CameraGraphNode || !CameraGraphNode->NodeTemplate || PinName.IsNone())
	{
		return nullptr;
	}

	UEdGraph* Graph = CameraGraphNode->GetGraph();
	UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(Graph);
	UComposableCameraTypeAsset* TypeAsset = NodeGraph ? NodeGraph->OwningTypeAsset.Get() : nullptr;
	if (!TypeAsset && Graph)
	{
		TypeAsset = Cast<UComposableCameraTypeAsset>(Graph->GetOuter());
	}
	if (!Graph || !TypeAsset)
	{
		return nullptr;
	}

	const EComposableCameraPinDirection ExpectedDeclDir = (Direction == EGPD_Input)
		? EComposableCameraPinDirection::Input
		: EComposableCameraPinDirection::Output;

	TArray<FComposableCameraNodePinDeclaration> Declarations;
	CameraGraphNode->NodeTemplate->GatherAllPinDeclarations(Declarations);
	const FComposableCameraNodePinDeclaration* FoundDecl = nullptr;
	for (const FComposableCameraNodePinDeclaration& Decl : Declarations)
	{
		if (Decl.PinName == PinName && Decl.Direction == ExpectedDeclDir)
		{
			FoundDecl = &Decl;
			break;
		}
	}
	if (!FoundDecl || FoundDecl->PinType == EComposableCameraPinType::Delegate)
	{
		return nullptr;
	}

	const FScopedTransaction Transaction(bExposedVariable
		? LOCTEXT("PromotePinToExposedVariableTransaction", "Promote Pin to Exposed Variable")
		: LOCTEXT("PromotePinToInternalVariableTransaction", "Promote Pin to Internal Variable"));
	Graph->Modify();
	TypeAsset->Modify();
	CameraGraphNode->Modify();

	if (Direction == EGPD_Input && CameraGraphNode->IsInputPinExposed(PinName))
	{
		CameraGraphNode->UnexposePinParameter(PinName);
	}

	const FName UniqueVarName = TypeAsset->MakeUniqueExposedName(PinName);
	FComposableCameraInternalVariable NewVar;
	NewVar.VariableGuid = FGuid::NewGuid();
	NewVar.VariableName = UniqueVarName;
	NewVar.VariableType = FoundDecl->PinType;
	NewVar.StructType = FoundDecl->StructType;
	NewVar.EnumType = FoundDecl->EnumType;
	NewVar.Tooltip = FoundDecl->Tooltip;
	if (Direction == EGPD_Input)
	{
		if (const UEdGraphPin* ExistingPin = CameraGraphNode->FindPin(PinName, EGPD_Input))
		{
			if (!ExistingPin->DefaultValue.IsEmpty())
			{
				NewVar.InitialValueString = ExistingPin->DefaultValue;
			}
			else if (IsValid(ExistingPin->DefaultObject))
			{
				NewVar.InitialValueString = ExistingPin->DefaultObject->GetPathName();
			}
		}
		if (NewVar.InitialValueString.IsEmpty())
		{
			NewVar.InitialValueString = CameraGraphNode->GetEffectivePinDefault(*FoundDecl);
		}
		NewVar.MigrateLegacyInitialValueString();
	}
	else
	{
		NewVar.InitialValueString = FoundDecl->DefaultValueString;
		NewVar.MigrateLegacyInitialValueString();
	}

	if (bExposedVariable)
	{
		TypeAsset->ExposedVariables.Add(MoveTemp(NewVar));
	}
	else
	{
		TypeAsset->InternalVariables.Add(MoveTemp(NewVar));
	}
	const FGuid CreatedGuid = bExposedVariable
		? TypeAsset->ExposedVariables.Last().VariableGuid
		: TypeAsset->InternalVariables.Last().VariableGuid;

	const bool bIsSetter = (Direction == EGPD_Output);
	UComposableCameraVariableGraphNode* NewVarNode = NewObject<UComposableCameraVariableGraphNode>(Graph, NAME_None, RF_Transactional);
	NewVarNode->VariableGuid = CreatedGuid;
	NewVarNode->VariableName = UniqueVarName;
	NewVarNode->bIsSetter = bIsSetter;
	NewVarNode->CreateNewGuid();
	NewVarNode->NodePosX = CameraGraphNode->NodePosX + (bIsSetter ? 260 : -240);
	NewVarNode->NodePosY = CameraGraphNode->NodePosY + 40;
	NewVarNode->AllocateDefaultPins();
	Graph->AddNode(NewVarNode, /*bFromUI=*/true, /*bSelectNewNode=*/true);

	UEdGraphPin* TargetNodePin = CameraGraphNode->FindPin(PinName, Direction);
	UEdGraphPin* ValuePin = NewVarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value);
	if (TargetNodePin && ValuePin && Graph->GetSchema())
	{
		Graph->GetSchema()->TryCreateConnection(TargetNodePin, ValuePin);
	}
	else if (NodeGraph)
	{
		NodeGraph->SyncAndNotifyGraphChanged();
	}

	TypeAsset->MarkPackageDirty();
	if (FProperty* VarProp = UComposableCameraTypeAsset::StaticClass()->FindPropertyByName(
		bExposedVariable
			? GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, ExposedVariables)
			: GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, InternalVariables)))
	{
		FPropertyChangedEvent PropEvent(VarProp, EPropertyChangeType::ArrayAdd);
		FCoreUObjectDelegates::OnObjectPropertyChanged.Broadcast(TypeAsset, PropEvent);
	}

	return NewVarNode;
}

void UComposableCameraNodeGraphSchema::BuildPinContextMenuActions(UToolMenu* Menu,
	UComposableCameraNodeGraphNode* CameraGraphNode,
	const UEdGraphPin* ClickedPin)
{
	if (!Menu || !CameraGraphNode || !CameraGraphNode->NodeTemplate || !ClickedPin)
	{
		return;
	}

	const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakGraphNode(CameraGraphNode);
	const FName PinName = ClickedPin->PinName;
	const EEdGraphPinDirection PinDirection = ClickedPin->Direction;
	const bool bIsComputeNode = CameraGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>();

	if (PinDirection == EGPD_Input && !bIsComputeNode)
	{
		FToolMenuSection& Section = Menu->AddSection("ComposableCameraParameter",
			LOCTEXT("ParameterSectionLabel", "Camera Parameter"));

		const bool bIsExposed = CameraGraphNode->IsInputPinExposed(PinName);
		if (bIsExposed)
		{
			Section.AddMenuEntry(
				"UnexposeParameter",
				LOCTEXT("UnexposeParameter", "Unexpose Parameter"),
				LOCTEXT("UnexposeParameterTooltip", "Remove this pin from the camera type's exposed parameters."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([WeakGraphNode, PinName]()
				{
					if (UComposableCameraNodeGraphNode* Node = WeakGraphNode.Get())
					{
						const FScopedTransaction Transaction(LOCTEXT("UnexposeParameterAction", "Unexpose Camera Parameter"));
						Node->UnexposePinParameter(PinName);
					}
				}))
			);

			Section.AddMenuEntry(
				"RenameExposedParameter",
				LOCTEXT("RenameExposedParameter", "Rename Exposed Parameter..."),
				LOCTEXT("RenameExposedParameterTooltip", "Rename this exposed camera parameter without unexposing it."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([WeakGraphNode, PinName]()
				{
					UComposableCameraNodeGraphNode* Node = WeakGraphNode.Get();
					if (!Node || !FSlateApplication::IsInitialized())
					{
						return;
					}
					const FName CurrentParamName = Node->GetExposedPinParameterName(PinName);
					if (CurrentParamName.IsNone())
					{
						return;
					}

					TSharedRef<SWindow> Dialog = SNew(SWindow)
						.Title(LOCTEXT("RenameExposedParameterDialogTitle", "Rename Exposed Parameter"))
						.SizingRule(ESizingRule::Autosized)
						.SupportsMaximize(false)
						.SupportsMinimize(false);

					TSharedRef<FString> PendingText = MakeShared<FString>(CurrentParamName.ToString());
					const TWeakPtr<SWindow> WeakDialog = Dialog;
					auto CommitRename = [WeakGraphNode, PinName, WeakDialog, PendingText]()
					{
						if (UComposableCameraNodeGraphNode* PinnedNode = WeakGraphNode.Get())
						{
							const FString Trimmed = PendingText->TrimStartAndEnd();
							// The OK button bypasses SEditableTextBox's OnTextCommitted length check.
							if (Trimmed.Len() > ComposableCameraK2ParameterPins::MaxParameterNameLength)
							{
								return;
							}
							if (!Trimmed.IsEmpty())
							{
								const FScopedTransaction Transaction(LOCTEXT("RenameExposedParameterAction", "Rename Exposed Camera Parameter"));
								PinnedNode->RenameExposedPinParameter(PinName, FName(*Trimmed));
							}
						}
						if (TSharedPtr<SWindow> PinnedDialog = WeakDialog.Pin())
						{
							PinnedDialog->RequestDestroyWindow();
						}
					};

					Dialog->SetContent(
						SNew(SBox)
						.MinDesiredWidth(280.f)
						.Padding(12.f)
						[
							SNew(SVerticalBox)
							+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 8.f)
							[
								SNew(SEditableTextBox)
								.Text(FText::FromName(CurrentParamName))
								.MaximumLength(ComposableCameraK2ParameterPins::MaxParameterNameLength)
								.SelectAllTextWhenFocused(true)
								.OnTextChanged_Lambda([PendingText](const FText& NewText)
								{
									*PendingText = NewText.ToString();
								})
								.OnTextCommitted_Lambda([PendingText, CommitRename](const FText& CommittedText, ETextCommit::Type CommitType)
								{
									if (CommitType == ETextCommit::OnEnter)
									{
										*PendingText = CommittedText.ToString();
										CommitRename();
									}
								})
							]
							+ SVerticalBox::Slot().AutoHeight().HAlign(HAlign_Right)
							[
								SNew(SHorizontalBox)
								+ SHorizontalBox::Slot().AutoWidth().Padding(0.f, 0.f, 6.f, 0.f)
								[
									SNew(SButton)
									.Text(LOCTEXT("RenameConfirmButton", "OK"))
									.OnClicked_Lambda([CommitRename]()
									{
										CommitRename();
										return FReply::Handled();
									})
								]
								+ SHorizontalBox::Slot().AutoWidth()
								[
									SNew(SButton)
									.Text(LOCTEXT("RenameCancelButton", "Cancel"))
									.OnClicked_Lambda([WeakDialog]()
									{
										if (TSharedPtr<SWindow> PinnedDialog = WeakDialog.Pin())
										{
											PinnedDialog->RequestDestroyWindow();
										}
										return FReply::Handled();
									})
								]
							]
						]);

					FSlateApplication::Get().AddModalWindow(Dialog, FSlateApplication::Get().GetActiveTopLevelWindow());
				}))
			);
		}
		else
		{
			Section.AddMenuEntry(
				"ExposeAsParameter",
				LOCTEXT("ExposeAsParameter", "Expose as Camera Parameter"),
				LOCTEXT("ExposeAsParameterTooltip", "Expose this input pin as a parameter callers can set when activating this camera type."),
				FSlateIcon(),
				FUIAction(FExecuteAction::CreateLambda([WeakGraphNode, PinName]()
				{
					if (UComposableCameraNodeGraphNode* Node = WeakGraphNode.Get())
					{
						const FScopedTransaction Transaction(LOCTEXT("ExposeParameterAction", "Expose Camera Parameter"));
						Node->ExposePinAsParameter(PinName);
					}
				}))
			);
		}
	}

	if (ClickedPin->PinType.PinCategory != UEdGraphSchema_K2::PC_Delegate)
	{
		FToolMenuSection& VarSection = Menu->AddSection("ComposableCameraPinVariables",
			LOCTEXT("PinVariableSectionLabel", "Variables"));

		VarSection.AddMenuEntry(
			"PromoteToInternalVariable",
			LOCTEXT("PromoteToInternalVariable", "Promote to Internal Variable"),
			LOCTEXT("PromoteToInternalVariableTooltip", "Create a new internal variable matching this pin and wire a Get/Set variable node."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([WeakGraphNode, PinName, PinDirection]()
			{
				if (UComposableCameraNodeGraphNode* Node = WeakGraphNode.Get())
				{
					PromotePinToVariable(Node, PinName, PinDirection, /*bExposedVariable=*/false);
				}
			}))
		);

		VarSection.AddMenuEntry(
			"PromoteToExposedVariable",
			LOCTEXT("PromoteToExposedVariable", "Promote to Exposed Variable"),
			LOCTEXT("PromoteToExposedVariableTooltip", "Create a new caller-overridable exposed variable matching this pin and wire a Get/Set variable node."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([WeakGraphNode, PinName, PinDirection]()
			{
				if (UComposableCameraNodeGraphNode* Node = WeakGraphNode.Get())
				{
					PromotePinToVariable(Node, PinName, PinDirection, /*bExposedVariable=*/true);
				}
			}))
		);
	}
}

void UComposableCameraNodeGraphSchema::BuildNodeContextMenuActions(UToolMenu* Menu,
	const UEdGraphNode* ClickedNode)
{
	// Caller already verified: non-null ClickedNode and no ClickedPin.
	// Runtime-debug navigation applies only to active camera nodes. Delete
	// remains available only for user-deletable nodes.
	if (const UComposableCameraNodeGraphNode* CameraNode =
		Cast<UComposableCameraNodeGraphNode>(ClickedNode))
	{
		if (CameraNode->NodeTemplate)
		{
			FToolMenuSection& ExecutionSection = Menu->AddSection(
				"ComposableCameraNodeExecution",
				LOCTEXT("NodeExecutionSectionLabel", "Execution"));
			const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakMuteNode(
				const_cast<UComposableCameraNodeGraphNode*>(CameraNode));
			const bool bCurrentlyMuted = CameraNode->NodeTemplate->bIsMuted;

			ExecutionSection.AddMenuEntry(
				"ToggleMuteCameraNode",
				bCurrentlyMuted
					? LOCTEXT("UnmuteCameraNode", "Unmute Node (D)")
					: LOCTEXT("MuteCameraNode", "Mute / Bypass Node (D)"),
				LOCTEXT("ToggleMuteCameraNodeTooltip", "Bypass this node during camera evaluation so the upstream pose passes through unchanged (Shortcut: D)."),
				FSlateIcon(FAppStyle::GetAppStyleSetName(), bCurrentlyMuted ? "Icons.Visible" : "Icons.Hidden"),
				FUIAction(FExecuteAction::CreateLambda([WeakMuteNode]()
				{
					UComposableCameraNodeGraphNode* Node = WeakMuteNode.Get();
					if (!Node || !Node->NodeTemplate)
					{
						return;
					}
					const FScopedTransaction Transaction(Node->NodeTemplate->bIsMuted
						? LOCTEXT("UnmuteNodeTx", "Unmute Camera Node")
						: LOCTEXT("MuteNodeTx", "Mute Camera Node"));
					if (UEdGraph* Graph = Node->GetGraph())
					{
						Graph->Modify();
					}
					Node->Modify();
					Node->NodeTemplate->Modify();
					Node->NodeTemplate->bIsMuted = !Node->NodeTemplate->bIsMuted;
					if (UComposableCameraNodeGraph* CamGraph = Cast<UComposableCameraNodeGraph>(Node->GetGraph()))
					{
						if (CamGraph->OwningTypeAsset)
						{
							CamGraph->OwningTypeAsset->Modify();
						}
						CamGraph->SyncAndNotifyGraphChanged();
					}
				})));
		}

		if (const UComposableCameraSubGraphNode* SubGraphNode = Cast<UComposableCameraSubGraphNode>(CameraNode->NodeTemplate))
		{
			FToolMenuSection& SubGraphSection = Menu->AddSection(
				"ComposableCameraSubGraph",
				LOCTEXT("SubGraphSectionLabel", "Sub-Graph"));
			for (int32 Branch = 0; Branch < SubGraphNode->GetBranchCount(); ++Branch)
			{
				const TWeakObjectPtr<UComposableCameraTypeAsset> WeakSubAsset(SubGraphNode->GetBranchAsset(Branch));
				const FText OpenLabel = SubGraphNode->GetBranchCount() == 1
					? LOCTEXT("OpenSubGraphAsset", "Open Sub-Graph Asset")
					: (Branch == 0 ? LOCTEXT("OpenTrueSubGraph", "Open True Sub-Graph") : LOCTEXT("OpenFalseSubGraph", "Open False Sub-Graph"));
				SubGraphSection.AddMenuEntry(
					Branch == 0 ? FName(TEXT("OpenSubGraphAsset")) : FName(TEXT("OpenFalseSubGraphAsset")),
					OpenLabel,
					LOCTEXT("OpenSubGraphAssetTooltip", "Open the referenced Camera Type Asset in its visual graph editor."),
					FSlateIcon(FAppStyle::GetAppStyleSetName(), "SystemWideCommands.FindInContentBrowser.Small"),
					FUIAction(
						FExecuteAction::CreateLambda([WeakSubAsset]()
						{
							if (UComposableCameraTypeAsset* SubAsset = WeakSubAsset.Get())
							{
								if (GEditor)
								{
									if (UAssetEditorSubsystem* Subsys = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
									{
										Subsys->OpenEditorForAsset(SubAsset);
									}
								}
							}
						}),
						FCanExecuteAction::CreateLambda([WeakSubAsset]()
						{
							return WeakSubAsset.IsValid();
						})));
			}
		}

		if (!CameraNode->NodeTemplate ||
			!CameraNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
		{
			FToolMenuSection& DebugSection = Menu->AddSection(
				"ComposableCameraRuntimeDebug",
				LOCTEXT("RuntimeDebugSectionLabel", "Runtime Debug"));
			const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakCameraNode(
				const_cast<UComposableCameraNodeGraphNode*>(CameraNode));

			DebugSection.AddMenuEntry(
				"ShowRuntimeDebugInformation",
				LOCTEXT("ShowRuntimeDebugInformation", "Show Debug Information"),
				LOCTEXT("ShowRuntimeDebugInformationTooltip",
					"Open Runtime Debug, reveal this active node, and expand its values."),
				FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Info"),
				FUIAction(
					FExecuteAction::CreateLambda([WeakCameraNode]()
					{
						UComposableCameraNodeGraphNode* Node = WeakCameraNode.Get();
						if (!Node || !Node->DebugState.bHasRuntimeData || !Node->DebugState.bIsActive)
						{
							return;
						}
						if (UComposableCameraNodeGraph* Graph =
							Cast<UComposableCameraNodeGraph>(Node->GetGraph()))
						{
							Graph->RequestShowRuntimeDebug(Node);
						}
					}),
					FCanExecuteAction::CreateLambda([WeakCameraNode]()
					{
						const UComposableCameraNodeGraphNode* Node = WeakCameraNode.Get();
						return Node && Node->DebugState.bHasRuntimeData && Node->DebugState.bIsActive;
					})));
		}
	}

	if (!ClickedNode->CanUserDeleteNode())
	{
		return;
	}

	//
	// The FGenericCommands::Delete binding routes through the graph editor's
	// command list (see FComposableCameraTypeAssetEditorToolkit::CreateGraphEditorCommands),
	// which honors CanUserDeleteNode on each selected node. We use a lambda
	// here rather than routing to that binding because the tool menu context
	// doesn't always carry the graph editor widget's command list, and we
	// need a deterministic single-node delete that works from any menu entry
	// point. Multi-select deletion still goes through the command list and
	// DeleteSelectedNodes().
	FToolMenuSection& NodeSection = Menu->AddSection("ComposableCameraNodeActions",
		LOCTEXT("NodeActionsSectionLabel", "Node Actions"));

	const TWeakObjectPtr<UEdGraphNode> WeakClickedNode(const_cast<UEdGraphNode*>(ClickedNode));

	NodeSection.AddMenuEntry(
		"DeleteNode",
		LOCTEXT("DeleteNode", "Delete"),
		LOCTEXT("DeleteNodeTooltip", "Delete this node from the graph."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Delete"),
		FUIAction(FExecuteAction::CreateLambda([WeakClickedNode]()
			{
				UEdGraphNode* MutableNode = WeakClickedNode.Get();
				if (IsValid(MutableNode) && MutableNode->CanUserDeleteNode())
				{
					const FScopedTransaction Transaction(LOCTEXT("DeleteNodeTransaction", "Delete Node"));
					UEdGraph* Graph = MutableNode->GetGraph();
					if (Graph)
					{
						Graph->Modify();
					}
					MutableNode->Modify();
					MutableNode->DestroyNode();
					if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(Graph))
					{
						NodeGraph->SyncAndNotifyGraphChanged();
					}
				}
			}),
			FCanExecuteAction::CreateLambda([WeakClickedNode]()
			{
				const UEdGraphNode* Node = WeakClickedNode.Get();
				return IsValid(Node) && Node->CanUserDeleteNode();
			})
		)
	);
}

// Pin Colors 

FLinearColor UComposableCameraNodeGraphSchema::GetPinTypeColor(const FEdGraphPinType& PinType) const
{
	// The palette itself lives in `FComposableCameraEditorColors` - see
	// ComposableCameraEditorStyle.h for the full table and the rationale
	// for keeping pin colors centralised.

	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Exec)
	{
		return FComposableCameraEditorColors::PinExec;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Boolean)
	{
		return FComposableCameraEditorColors::PinBool;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Int)
	{
		return FComposableCameraEditorColors::PinInt;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Real)
	{
		return FComposableCameraEditorColors::PinFloat;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Struct)
	{
		if (PinType.PinSubCategoryObject == TBaseStructure<FVector>::Get()
			|| PinType.PinSubCategoryObject == TBaseStructure<FVector2D>::Get()
			|| PinType.PinSubCategoryObject == TBaseStructure<FVector4>::Get())
		{
			return FComposableCameraEditorColors::PinVector;
		}
		if (PinType.PinSubCategoryObject == TBaseStructure<FRotator>::Get())
		{
			return FComposableCameraEditorColors::PinRotator;
		}
		if (PinType.PinSubCategoryObject == TBaseStructure<FTransform>::Get())
		{
			return FComposableCameraEditorColors::PinTransform;
		}
		return FComposableCameraEditorColors::PinStructGeneric;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Object)
	{
		return FComposableCameraEditorColors::PinObject;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Name)
	{
		return FComposableCameraEditorColors::PinName;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Byte)
	{
		// Enums are PC_Byte with a UEnum sub-category object (see
		// ComposableCameraEdGraphPinTypeUtils::MakeEdGraphPinTypeFromCameraPinType).
		// Plain (non-enum) byte pins also land here - visually distinct from
		// every other category in the schema, so the shared color is fine.
		return FComposableCameraEditorColors::PinByteEnum;
	}
	if (PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate)
	{
		return FComposableCameraEditorColors::PinDelegate;
	}

	return FComposableCameraEditorColors::PinDefault;
}

// Connection Drawing 

FConnectionDrawingPolicy* UComposableCameraNodeGraphSchema::CreateConnectionDrawingPolicy(int32 InBackLayerID,
	int32 InFrontLayerID,
	float InZoomFactor,
	const FSlateRect& InClippingRect,
	FSlateWindowElementList& InDrawElements,
	UEdGraph* InGraphObj) const
{
	return new FComposableCameraConnectionDrawingPolicy(InBackLayerID, InFrontLayerID, InZoomFactor, InClippingRect, InDrawElements);
}

// Default Nodes 

void UComposableCameraNodeGraphSchema::CreateDefaultNodesForGraph(UEdGraph& Graph) const
{
	// This path fires for brand-new graphs that have never been rebuilt from
	// a type asset (i.e. right after asset creation, before the toolkit's
	// first RebuildFromTypeAsset). For any subsequent open, EditorGraph is
	// Transient so the graph starts empty and RebuildFromTypeAsset creates
	// all sentinels via its own phase functions - the defaults here are only
	// seen during initial asset authoring.
	//
	// Three sentinels are created unconditionally: the per-frame Start (top
	// left), the BeginPlay compute-chain Start (below the per-frame Start),
	// and the Output terminator (far right). The compute-chain sentinel has
	// no terminator - compute nodes chain off it freely and the runtime
	// executes whatever walk-order falls out at BeginPlay.

	// Create the Start node (far left).
	UComposableCameraStartGraphNode* StartNode = NewObject<UComposableCameraStartGraphNode>(
		&Graph, NAME_None, RF_Transactional);
	StartNode->CreateNewGuid();
	StartNode->NodePosX = -300.0f;
	StartNode->NodePosY = 0.0f;
	StartNode->AllocateDefaultPins();
	Graph.AddNode(StartNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);

	// Create the BeginPlay Start node below the main Start. Position is
	// taken from the type asset when we can resolve it; otherwise we fall
	// back to the UPROPERTY default (-300, 400). The fallback is important
	// because CreateDefaultNodesForGraph can be invoked on a graph whose
	// OwningTypeAsset back-reference hasn't been wired yet (schema calls do
	// not flow through the toolkit that sets it).
	UComposableCameraBeginPlayStartGraphNode* BeginPlayStartNode =
		NewObject<UComposableCameraBeginPlayStartGraphNode>(&Graph, NAME_None, RF_Transactional);
	BeginPlayStartNode->CreateNewGuid();

	FVector2D BeginPlayStartPos(-300.0, 400.0);
	if (const UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(&Graph))
	{
		if (NodeGraph->OwningTypeAsset)
		{
			BeginPlayStartPos = NodeGraph->OwningTypeAsset->BeginPlayStartNodePosition;
		}
	}
	BeginPlayStartNode->NodePosX = static_cast<int32>(BeginPlayStartPos.X);
	BeginPlayStartNode->NodePosY = static_cast<int32>(BeginPlayStartPos.Y);
	BeginPlayStartNode->AllocateDefaultPins();
	Graph.AddNode(BeginPlayStartNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);

	// Create the Output node (far right).
	UComposableCameraOutputGraphNode* OutputNode = NewObject<UComposableCameraOutputGraphNode>(
		&Graph, NAME_None, RF_Transactional);
	OutputNode->CreateNewGuid();
	OutputNode->NodePosX = 600.0f;
	OutputNode->NodePosY = 0.0f;
	OutputNode->AllocateDefaultPins();
	Graph.AddNode(OutputNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
}

// Static Helpers 

UEdGraphNode* UComposableCameraNodeGraphSchema::AddNodeToGraph(UEdGraph* Graph, TSubclassOf<UComposableCameraCameraNodeBase> NodeClass, const FVector2D& Location)
{
	if (!Graph || !NodeClass)
	{
		return nullptr;
	}

	// Find the owning type asset.
	UComposableCameraTypeAsset* TypeAsset = nullptr;
	if (UComposableCameraNodeGraph* NodeGraph = Cast<UComposableCameraNodeGraph>(Graph))
	{
		TypeAsset = NodeGraph->OwningTypeAsset;
	}

	if (!TypeAsset)
	{
		TypeAsset = Cast<UComposableCameraTypeAsset>(Graph->GetOuter());
	}

	if (!TypeAsset)
	{
		return nullptr;
	}

	// Compute nodes are also UComposableCameraCameraNodeBase subclasses (they
	// reuse the pin plumbing) but live in a separate template array on the
	// type asset (ComputeNodeTemplates) and participate in the one-shot
	// BeginPlay exec chain rather than the per-frame camera chain. Route
	// them into the correct durable array here so the NodeIndex the graph
	// node caches is consistent with whichever array it will be resolved
	// against during future Rebuild calls.
	const bool bIsComputeClass = NodeClass->IsChildOf(UComposableCameraComputeNodeBase::StaticClass());

	// Open our own transaction so Ctrl+Z cleanly removes the new NodeTemplate,
	// the new UEdGraphNode, and any pin defaults it inherited - as a single
	// atomic unit. UEdGraphSchema does NOT auto-wrap PerformAction in a
	// transaction the way K2's FEdGraphSchemaAction_K2NewNode does, and
	// UEdGraph::AddNode / UObject::Modify are no-ops without an active
	// FScopedTransaction on the stack. Without this wrapping, the node-create
	// produces zero undo records, and a subsequent Expose/Unexpose transaction
	// can appear to "swallow" the node-create on Ctrl+Z because it's the only
	// nearby transaction the user sees in the buffer.
	const FScopedTransaction Transaction(bIsComputeClass
			? LOCTEXT("AddComputeNode", "Add Compute Node")
			: LOCTEXT("AddCameraNode", "Add Camera Node"));
	Graph->Modify();
	TypeAsset->Modify();

	// Create the node template on the type asset. Compute and camera node
	// classes share the same base type so NewObject is identical - the only
	// thing that differs is which array we stash the resulting template in
	// and which NodeIndex space it lives in.
	UComposableCameraCameraNodeBase* NewNodeTemplate = NewObject<UComposableCameraCameraNodeBase>(TypeAsset, NodeClass, NAME_None, RF_Transactional);

	int32 NewNodeIndex = INDEX_NONE;
	if (bIsComputeClass)
	{
		UComposableCameraComputeNodeBase* NewComputeTemplate =
			Cast<UComposableCameraComputeNodeBase>(NewNodeTemplate);
		// NewObject<UComposableCameraCameraNodeBase>(..., NodeClass, ...)
		// succeeded above with a compute class, so this cast must succeed
		// too - but assert via check() to surface a typo (e.g. filtering the
		// palette against the wrong base) as a hard failure rather than a
		// silent index mismatch.
		check(NewComputeTemplate);
		NewNodeIndex = TypeAsset->ComputeNodeTemplates.Add(NewComputeTemplate);
	}
	else
	{
		NewNodeIndex = TypeAsset->NodeTemplates.Add(NewNodeTemplate);
	}

	// Create the graph node. The same UComposableCameraNodeGraphNode class
	// is reused for both camera and compute graph nodes - the distinction
	// is entirely in the underlying template class, which the sync/rebuild
	// phases classify at round-trip time.
	UComposableCameraNodeGraphNode* GraphNode = NewObject<UComposableCameraNodeGraphNode>(Graph, NAME_None, RF_Transactional);
	GraphNode->NodeTemplate = NewNodeTemplate;
	GraphNode->NodeIndex = NewNodeIndex;
	GraphNode->bIsComputeNode = bIsComputeClass;
	GraphNode->TemplateGuid = FGuid::NewGuid();
	if (bIsComputeClass)
	{
		TypeAsset->ComputeNodeTemplateGuids.SetNum(TypeAsset->ComputeNodeTemplates.Num());
		TypeAsset->ComputeNodeTemplateGuids[NewNodeIndex] = GraphNode->TemplateGuid;
	}
	else
	{
		TypeAsset->NodeTemplateGuids.SetNum(TypeAsset->NodeTemplates.Num());
		TypeAsset->NodeTemplateGuids[NewNodeIndex] = GraphNode->TemplateGuid;
	}
	GraphNode->CreateNewGuid();
	GraphNode->NodePosX = Location.X;
	GraphNode->NodePosY = Location.Y;
	GraphNode->AllocateDefaultPins();
	GraphNode->Modify();

	Graph->AddNode(GraphNode, /*bFromUI=*/true, /*bSelectNewNode=*/true);

	if (UComposableCameraNodeGraph* CameraGraph = Cast<UComposableCameraNodeGraph>(Graph))
	{
		CameraGraph->SyncAndNotifyGraphChanged();
	}
	else
	{
		TypeAsset->MarkPackageDirty();
	}

	return GraphNode;
}

EComposableCameraGraphChain UComposableCameraNodeGraphSchema::ClassifyChainForNode(const UEdGraphNode* Node)
{
	// Compute-side identities: the BeginPlay Start sentinel and any graph
	// node whose underlying NodeTemplate is a compute node class.
	//
	// Variable Set nodes are dynamically classified by following their ExecIn
	// wire backward to the nearest node with a definitive classification
	// (sentinel or camera/compute graph node). This supports variable nodes
	// living on either chain - the first exec wire determines the chain.
	//
	// Variable Get nodes (no exec pins) are chain-agnostic pure data readers.
	// They default to Camera for classification purposes, but
	// CanCreateConnection relaxes the cross-chain check for Get node data
	// wires so they can feed into either chain's node pins.
	//
	// Everything else - main Start sentinel, Output sentinel, regular camera
	// graph nodes - falls into the camera chain.

	if (!Node)
	{
		return EComposableCameraGraphChain::Camera;
	}

	if (Node->IsA<UComposableCameraBeginPlayStartGraphNode>())
	{
		return EComposableCameraGraphChain::Compute;
	}

	if (const UComposableCameraRerouteGraphNode* Reroute = Cast<UComposableCameraRerouteGraphNode>(Node))
	{
		TSet<const UEdGraphNode*> Visited;
		TArray<const UComposableCameraRerouteGraphNode*> Stack;
		Stack.Add(Reroute);
		Visited.Add(Reroute);
		while (!Stack.IsEmpty())
		{
			const UComposableCameraRerouteGraphNode* Curr = Stack.Pop();
			for (const UEdGraphPin* Pin : { Curr->GetInputPin(), Curr->GetOutputPin() })
			{
				if (!Pin) continue;
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					const UEdGraphNode* Neighbor = Linked ? Linked->GetOwningNode() : nullptr;
					if (!Neighbor || Visited.Contains(Neighbor)) continue;
					Visited.Add(Neighbor);
					if (const UComposableCameraRerouteGraphNode* NeighborKnot = Cast<UComposableCameraRerouteGraphNode>(Neighbor))
					{
						Stack.Add(NeighborKnot);
					}
					else
					{
						const EComposableCameraGraphChain NeighborChain = ClassifyChainForNode(Neighbor);
						if (NeighborChain != EComposableCameraGraphChain::Unclassified)
						{
							return NeighborChain;
						}
					}
				}
			}
		}
		return EComposableCameraGraphChain::Unclassified;
	}

	if (const UComposableCameraNodeGraphNode* CameraGraphNode = Cast<UComposableCameraNodeGraphNode>(Node))
	{
		if (CameraGraphNode->NodeTemplate &&
			CameraGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
		{
			return EComposableCameraGraphChain::Compute;
		}
	}

	// Variable Set nodes: follow the exec chain backward to determine which
	// chain they belong to. The exec chain is linear (one ExecIn per node),
	// so we walk backward iteratively until we hit a node with a definitive
	// classification. Cycle guard prevents infinite loops on malformed graphs.
	if (const UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
	{
		if (VarNode->bIsSetter)
		{
			TSet<const UEdGraphNode*> Visited;
			Visited.Add(Node);

			const UEdGraphNode* Current = Node;
			while (Current)
			{
				// Find the ExecIn pin on the current node (including Exec Reroute knots).
				const UEdGraphPin* ExecIn = nullptr;
				if (const UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(Current))
				{
					ExecIn = Knot->GetInputPin();
				}
				else
				{
					ExecIn = Current->FindPin(UComposableCameraVariableGraphNode::PN_ExecIn, EGPD_Input);
					if (!ExecIn)
					{
						ExecIn = Current->FindPin(UComposableCameraGraphNodeBase::PN_ExecIn, EGPD_Input);
					}
				}
				if (!ExecIn || ExecIn->LinkedTo.Num() == 0 || !ExecIn->LinkedTo[0])
				{
					break;
				}

				UEdGraphNode* Predecessor = ExecIn->LinkedTo[0]->GetOwningNode();
				if (!Predecessor || Visited.Contains(Predecessor))
				{
					break;
				}
				Visited.Add(Predecessor);

				// Check if the predecessor has a definitive classification.
				if (Predecessor->IsA<UComposableCameraStartGraphNode>())
				{
					return EComposableCameraGraphChain::Camera;
				}
				if (Predecessor->IsA<UComposableCameraBeginPlayStartGraphNode>())
				{
					return EComposableCameraGraphChain::Compute;
				}
				if (const UComposableCameraNodeGraphNode* PredGraphNode =
					Cast<UComposableCameraNodeGraphNode>(Predecessor))
				{
					if (PredGraphNode->NodeTemplate &&
						PredGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
					{
						return EComposableCameraGraphChain::Compute;
					}
					return EComposableCameraGraphChain::Camera;
				}

				// Predecessor is another variable Set node or an Exec Reroute - keep walking.
				Current = Predecessor;
			}

			// If ExecIn is unwired, fall back to any unambiguous chain reachable via ExecOut or Value.
			ComposableCameraNodeGraphSchemaPrivate::FChainMask FallbackChains;
			TSet<const UEdGraphNode*> FallbackVisited;
			ComposableCameraNodeGraphSchemaPrivate::CollectDefiniteChainsForNode(VarNode, FallbackChains, FallbackVisited);
			if (FallbackChains.bHasCamera && !FallbackChains.bHasCompute)
			{
				return EComposableCameraGraphChain::Camera;
			}
			if (FallbackChains.bHasCompute && !FallbackChains.bHasCamera)
			{
				return EComposableCameraGraphChain::Compute;
			}

			return EComposableCameraGraphChain::Unclassified;
		}

		// Get nodes are chain-agnostic pure data readers; returning Unclassified keeps
		// downstream Reroute nodes chain-agnostic too so GetVariable -> Reroute -> Compute works.
		return EComposableCameraGraphChain::Unclassified;
	}

	return EComposableCameraGraphChain::Camera;
}

bool UComposableCameraNodeGraphSchema::ArePinTypesCompatible(const FEdGraphPinType& SourceType, const FEdGraphPinType& TargetType)
{
	// Exact category match required.
	if (SourceType.PinCategory != TargetType.PinCategory)
	{
		return false;
	}

	// The data block aliases connected storage; it does not insert a numeric cast.
	// Use the explicit Math conversion nodes to cross float/double boundaries.
	if (SourceType.PinCategory == UEdGraphSchema_K2::PC_Real)
	{
		return SourceType.PinSubCategory == TargetType.PinSubCategory;
	}

	// For Enum / Byte type, the specific UEnum must match.
	if (SourceType.PinCategory == UEdGraphSchema_K2::PC_Byte)
	{
		return SourceType.PinSubCategoryObject == TargetType.PinSubCategoryObject;
	}

	// For Delegate type, signature UFunction must match when specified.
	if (SourceType.PinCategory == UEdGraphSchema_K2::PC_Delegate)
	{
		auto ResolveDelegateSignature = [](const FSimpleMemberReference& Ref) -> UFunction*
		{
			if (Ref.MemberName.IsNone())
			{
				return nullptr;
			}
			if (UClass* ParentClass = Ref.GetMemberParentClass())
			{
				return ParentClass->FindFunctionByName(Ref.MemberName);
			}
			if (UPackage* ParentPkg = Cast<UPackage>(Ref.MemberParent))
			{
				return FindObject<UFunction>(ParentPkg, *Ref.MemberName.ToString());
			}
			return nullptr;
		};

		UFunction* SourceFunc = ResolveDelegateSignature(SourceType.PinSubCategoryMemberReference);
		UFunction* TargetFunc = ResolveDelegateSignature(TargetType.PinSubCategoryMemberReference);
		if (SourceFunc && TargetFunc)
		{
			return SourceFunc == TargetFunc || SourceFunc->IsSignatureCompatibleWith(TargetFunc);
		}
		return SourceType.PinSubCategoryMemberReference == TargetType.PinSubCategoryMemberReference;
	}

	// For Struct type, the specific struct must match.
	if (SourceType.PinCategory == UEdGraphSchema_K2::PC_Struct)
	{
		return SourceType.PinSubCategoryObject == TargetType.PinSubCategoryObject;
	}

	// For Object type, enforce covariant inheritance (OutputClass must be TargetClass or a subclass;
	// disallow unsafe downcasts such as AActor* -> ACharacter*) AND keep Actor vs non-Actor Object
	// domains disjoint (runtime FComposableCameraRuntimeDataBlock stores Actor pins in weak
	// ActorReferenceSlots and Object pins in strong ObjectReferenceSlots).
	if (SourceType.PinCategory == UEdGraphSchema_K2::PC_Object)
	{
		const UClass* SourceClass = Cast<UClass>(SourceType.PinSubCategoryObject.Get());
		const UClass* TargetClass = Cast<UClass>(TargetType.PinSubCategoryObject.Get());
		const UClass* EffectiveSource = SourceClass ? SourceClass : UObject::StaticClass();
		const UClass* EffectiveTarget = TargetClass ? TargetClass : UObject::StaticClass();
		if (EffectiveSource->IsChildOf(AActor::StaticClass()) != EffectiveTarget->IsChildOf(AActor::StaticClass()))
		{
			return false;
		}
		return EffectiveSource->IsChildOf(EffectiveTarget);
	}

	// Bool, Int32 - exact match (already matched by category).
	return true;
}

#undef LOCTEXT_NAMESPACE
