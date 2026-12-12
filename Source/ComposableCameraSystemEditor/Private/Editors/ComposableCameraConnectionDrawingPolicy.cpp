// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraConnectionDrawingPolicy.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphSchema.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"

FComposableCameraConnectionDrawingPolicy::FComposableCameraConnectionDrawingPolicy(int32 InBackLayerID,
	int32 InFrontLayerID,
	float InZoomFactor,
	const FSlateRect& InClippingRect,
	FSlateWindowElementList& InDrawElements)
	: FConnectionDrawingPolicy(InBackLayerID, InFrontLayerID, InZoomFactor, InClippingRect, InDrawElements)
{
}

bool FComposableCameraConnectionDrawingPolicy::FindPinCenter(UEdGraphPin* Pin, FVector2f& OutCenter) const
{
	if (!Pin || !PinGeometries)
	{
		return false;
	}
	if (const TSharedPtr<SGraphPin>* PinWidget = PinToPinWidgetMap.Find(Pin))
	{
		if (PinWidget->IsValid())
		{
			if (const FArrangedWidget* PinEntry = PinGeometries->Find(PinWidget->ToSharedRef()))
			{
				OutCenter = FGeometryHelper::CenterOf(PinEntry->Geometry);
				return true;
			}
		}
	}
	return false;
}

bool FComposableCameraConnectionDrawingPolicy::GetAverageConnectedPosition(
	const UComposableCameraRerouteGraphNode* Knot,
	EEdGraphPinDirection Direction,
	FVector2f& OutPos) const
{
	if (!Knot)
	{
		return false;
	}

	FVector2f Result = FVector2f::ZeroVector;
	int32 ResultCount = 0;

	UEdGraphPin* Pin = (Direction == EGPD_Input) ? Knot->GetInputPin() : Knot->GetOutputPin();
	if (Pin)
	{
		for (UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			FVector2f CenterPoint;
			if (FindPinCenter(LinkedPin, CenterPoint))
			{
				Result += CenterPoint;
				++ResultCount;
			}
		}
	}

	if (ResultCount > 0)
	{
		OutPos = Result * (1.0f / static_cast<float>(ResultCount));
		return true;
	}
	return false;
}

bool FComposableCameraConnectionDrawingPolicy::ShouldChangeTangentForKnot(const UComposableCameraRerouteGraphNode* Knot)
{
	if (!Knot)
	{
		return false;
	}
	if (const bool* Cached = KnotToReversedDirectionMap.Find(Knot))
	{
		return *Cached;
	}

	bool bPinReversed = false;
	FVector2f AverageLeftPin;
	FVector2f AverageRightPin;
	FVector2f CenterPin;
	const bool bCenterValid = FindPinCenter(Knot->GetOutputPin(), CenterPin);
	const bool bLeftValid = GetAverageConnectedPosition(Knot, EGPD_Input, AverageLeftPin);
	const bool bRightValid = GetAverageConnectedPosition(Knot, EGPD_Output, AverageRightPin);

	if (bLeftValid && bRightValid)
	{
		bPinReversed = AverageRightPin.X < AverageLeftPin.X;
	}
	else if (bCenterValid)
	{
		if (bLeftValid)
		{
			bPinReversed = CenterPin.X < AverageLeftPin.X;
		}
		else if (bRightValid)
		{
			bPinReversed = AverageRightPin.X < CenterPin.X;
		}
	}

	KnotToReversedDirectionMap.Add(Knot, bPinReversed);
	return bPinReversed;
}

void FComposableCameraConnectionDrawingPolicy::DetermineWiringStyle(UEdGraphPin* OutputPin,
	UEdGraphPin* InputPin,
	FConnectionParams& Params)
{
	// Let the base class set up defaults first.
	FConnectionDrawingPolicy::DetermineWiringStyle(OutputPin, InputPin, Params);

	if (!OutputPin)
	{
		return;
	}

	if (const UEdGraphSchema* Schema = OutputPin->GetSchema())
	{
		Params.WireColor = Schema->GetPinTypeColor(OutputPin->PinType);
	}

	const UEdGraphNode* SourceNode = OutputPin->GetOwningNode();
	const UEdGraphNode* TargetNode = InputPin ? InputPin->GetOwningNode() : nullptr;

	if (const UComposableCameraRerouteGraphNode* OutputKnot = Cast<UComposableCameraRerouteGraphNode>(SourceNode))
	{
		if (ShouldChangeTangentForKnot(OutputKnot))
		{
			Params.StartDirection = EGPD_Input;
		}
	}
	if (const UComposableCameraRerouteGraphNode* InputKnot = Cast<UComposableCameraRerouteGraphNode>(TargetNode))
	{
		if (ShouldChangeTangentForKnot(InputKnot))
		{
			Params.EndDirection = EGPD_Output;
		}
	}

	// Only highlight exec wires - data wires keep their pin-type color.
	if (!InputPin || !IsExecPin(OutputPin))
	{
		if (HoveredPins.Num() > 0)
		{
			ApplyHoverDeemphasis(OutputPin, InputPin, Params.WireThickness, Params.WireColor);
		}
		return;
	}

	// Dim exec wires connected to a muted (bypassed) camera/compute node.
	const auto IsGraphNodeMuted = [](const UEdGraphNode* Candidate) -> bool
	{
		if (const UComposableCameraNodeGraphNode* CamNode = Cast<UComposableCameraNodeGraphNode>(Candidate))
		{
			return CamNode->NodeTemplate && CamNode->NodeTemplate->bIsMuted;
		}
		return false;
	};
	if (IsGraphNodeMuted(SourceNode) || IsGraphNodeMuted(TargetNode))
	{
		Params.WireColor = FLinearColor(0.55f, 0.55f, 0.58f, 0.42f);
		Params.WireThickness = 1.5f;
		if (HoveredPins.Num() > 0)
		{
			ApplyHoverDeemphasis(OutputPin, InputPin, Params.WireThickness, Params.WireColor);
		}
		return;
	}

	// If we are in an active PIE debug session and both connected nodes are debug-active, highlight the wire.
	const UEdGraph* OwningGraph = SourceNode ? SourceNode->GetGraph() : nullptr;
	if (HasActiveDebugSession(OwningGraph) && IsNodeDebugActive(SourceNode) && IsNodeDebugActive(TargetNode))
	{
		Params.WireColor = FLinearColor(0.2f, 0.85f, 0.4f, 1.0f); // bright green
		Params.WireThickness = 3.0f;
		Params.bDrawBubbles = true;
	}
	else if (HoveredPins.Num() > 0)
	{
		ApplyHoverDeemphasis(OutputPin, InputPin, Params.WireThickness, Params.WireColor);
	}
}

bool FComposableCameraConnectionDrawingPolicy::HasActiveDebugSession(const UEdGraph* Graph) const
{
	if (CachedGraphHasActiveDebugState >= 0)
	{
		return CachedGraphHasActiveDebugState == 1;
	}

	bool bActive = false;
	if (GEditor && GEditor->PlayWorld != nullptr && Graph)
	{
		for (const UEdGraphNode* Node : Graph->Nodes)
		{
			if (const UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(Node))
			{
				if (CameraNode->DebugState.bIsActive)
				{
					bActive = true;
					break;
				}
			}
			else if (const UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
			{
				if (VarNode->DebugState.bIsActive)
				{
					bActive = true;
					break;
				}
			}
		}
	}

	CachedGraphHasActiveDebugState = bActive ? 1 : 0;
	return bActive;
}

bool FComposableCameraConnectionDrawingPolicy::IsNodeDebugActive(const UEdGraphNode* Node)
{
	if (!Node)
	{
		return false;
	}

	if (const UComposableCameraRerouteGraphNode* Knot = Cast<UComposableCameraRerouteGraphNode>(Node))
	{
		TSet<const UEdGraphNode*> Visited;
		const UComposableCameraRerouteGraphNode* CurrIn = Knot;
		const UEdGraphNode* Upstream = nullptr;
		while (CurrIn && !Visited.Contains(CurrIn))
		{
			Visited.Add(CurrIn);
			const UEdGraphPin* InPin = CurrIn->GetInputPin();
			Upstream = (InPin && InPin->LinkedTo.Num() > 0 && InPin->LinkedTo[0]) ? InPin->LinkedTo[0]->GetOwningNode() : nullptr;
			CurrIn = Cast<UComposableCameraRerouteGraphNode>(Upstream);
		}

		Visited.Reset();
		const UComposableCameraRerouteGraphNode* CurrOut = Knot;
		const UEdGraphNode* Downstream = nullptr;
		while (CurrOut && !Visited.Contains(CurrOut))
		{
			Visited.Add(CurrOut);
			const UEdGraphPin* OutPin = CurrOut->GetOutputPin();
			Downstream = (OutPin && OutPin->LinkedTo.Num() > 0 && OutPin->LinkedTo[0]) ? OutPin->LinkedTo[0]->GetOwningNode() : nullptr;
			CurrOut = Cast<UComposableCameraRerouteGraphNode>(Downstream);
		}

		return Upstream && Downstream && !Upstream->IsA<UComposableCameraRerouteGraphNode>() && !Downstream->IsA<UComposableCameraRerouteGraphNode>()
			&& IsNodeDebugActive(Upstream) && IsNodeDebugActive(Downstream);
	}

	// Camera graph nodes - check DebugState.bIsActive.
	if (const UComposableCameraNodeGraphNode* CameraNode = Cast<UComposableCameraNodeGraphNode>(Node))
	{
		return CameraNode->DebugState.bIsActive;
	}

	// Variable graph nodes - check DebugState.bIsActive.
	if (const UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
	{
		return VarNode->DebugState.bIsActive;
	}

	// Sentinel nodes (Start, Output, BeginPlay Start) don't carry debug state.
	// Treat them as always-active so the highlight chain doesn't break at the
	// Start->first-camera-node or last-camera-node -> Output boundary.
	return true;
}

bool FComposableCameraConnectionDrawingPolicy::IsExecPin(const UEdGraphPin* Pin)
{
	return Pin && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
}
