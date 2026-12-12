// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraNodeGraph.h"

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraphSchema_K2.h"
#include "Editors/ComposableCameraBeginPlayStartGraphNode.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraNodeGraphSchema.h"
#include "Editors/ComposableCameraOutputGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraStartGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Logging/TokenizedMessage.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "UObject/LinkerLoad.h"

#define LOCTEXT_NAMESPACE "ComposableCameraNodeGraph"

namespace ComposableCameraNodeGraphPrivate
{
	/** Walk backwards from a data input pin through any chain of reroute nodes to
	 *  return the real non-reroute source output pin (or nullptr on dangling/cycle). */
	static UEdGraphPin* ResolveSourcePinThroughReroutes(UEdGraphPin* InputPin)
	{
		if (!InputPin || InputPin->LinkedTo.IsEmpty() || !InputPin->LinkedTo[0])
		{
			return nullptr;
		}
		TSet<const UEdGraphNode*> Visited;
		UEdGraphPin* Current = InputPin->LinkedTo[0];
		while (Current && Current->GetOwningNode())
		{
			const UComposableCameraRerouteGraphNode* Reroute =
				Cast<UComposableCameraRerouteGraphNode>(Current->GetOwningNode());
			if (!Reroute)
			{
				return Current;
			}
			if (Visited.Contains(Reroute))
			{
				return nullptr;
			}
			Visited.Add(Reroute);
			UEdGraphPin* RerouteIn = Reroute->GetInputPin();
			if (!RerouteIn || RerouteIn->LinkedTo.IsEmpty() || !RerouteIn->LinkedTo[0])
			{
				return nullptr;
			}
			Current = RerouteIn->LinkedTo[0];
		}
		return nullptr;
	}

	/** Walk forward from a data output pin through any branching tree of reroute
	 *  nodes to collect every real non-reroute target input pin. */
	static void CollectTargetPinsThroughReroutes(UEdGraphPin* OutputPin, TArray<UEdGraphPin*>& OutTargetPins)
	{
		if (!OutputPin)
		{
			return;
		}
		TSet<const UEdGraphNode*> Visited;
		TArray<UEdGraphPin*> Stack;
		Stack.Add(OutputPin);
		while (!Stack.IsEmpty())
		{
			UEdGraphPin* Current = Stack.Pop();
			for (UEdGraphPin* Linked : Current->LinkedTo)
			{
				if (!Linked || !Linked->GetOwningNode())
				{
					continue;
				}
				if (const UComposableCameraRerouteGraphNode* Reroute =
					Cast<UComposableCameraRerouteGraphNode>(Linked->GetOwningNode()))
				{
					if (!Visited.Contains(Reroute))
					{
						Visited.Add(Reroute);
						if (UEdGraphPin* RerouteOut = Reroute->GetOutputPin())
						{
							Stack.Add(RerouteOut);
						}
					}
				}
				else
				{
					OutTargetPins.Add(Linked);
				}
			}
		}
	}

	/** Walk forward from an exec output pin through any chain of reroute nodes
	 *  to find the next real non-reroute exec node (or nullptr on dangling/cycle). */
	static UEdGraphNode* ResolveNextExecNodeThroughReroutes(UEdGraphPin* ExecOutPin)
	{
		if (!ExecOutPin || ExecOutPin->LinkedTo.IsEmpty())
		{
			return nullptr;
		}

		auto IsValidExecTargetPin = [](const UEdGraphPin* TargetPin) -> bool
		{
			if (!TargetPin)
			{
				return false;
			}
			if (const UComposableCameraRerouteGraphNode* TargetReroute =
				Cast<UComposableCameraRerouteGraphNode>(TargetPin->GetOwningNode()))
			{
				return TargetPin == TargetReroute->GetInputPin();
			}
			return TargetPin->Direction == EGPD_Input
				&& TargetPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec;
		};

		TSet<const UEdGraphNode*> Visited;
		UEdGraphPin* TargetPin = ExecOutPin->LinkedTo[0];
		while (IsValidExecTargetPin(TargetPin))
		{
			UEdGraphNode* NextNode = TargetPin->GetOwningNode();
			if (!NextNode)
			{
				return nullptr;
			}
			const UComposableCameraRerouteGraphNode* Reroute = Cast<UComposableCameraRerouteGraphNode>(NextNode);
			if (!Reroute)
			{
				return NextNode;
			}
			if (Visited.Contains(Reroute))
			{
				return nullptr;
			}
			Visited.Add(Reroute);
			UEdGraphPin* RerouteOut = Reroute->GetOutputPin();
			if (!RerouteOut || RerouteOut->LinkedTo.IsEmpty())
			{
				return nullptr;
			}
			TargetPin = RerouteOut->LinkedTo[0];
		}
		return nullptr;
	}
}

UComposableCameraNodeGraph::UComposableCameraNodeGraph()
{
	Schema = UComposableCameraNodeGraphSchema::StaticClass();
}

void UComposableCameraNodeGraph::PostLoad()
{
	Super::PostLoad();

	if (!OwningTypeAsset)
	{
		OwningTypeAsset = Cast<UComposableCameraTypeAsset>(GetOuter());
	}
	if (OwningTypeAsset)
	{
		// UObject::ConditionalPostLoad runs subobject PostLoad (this graph) BEFORE the outer
		// TypeAsset's own PostLoad. Only bind transient template pointers here; never Build()
		// or mutate the asset/graph before OwningTypeAsset::PostLoad preloads its dependencies.
		if (OwningTypeAsset->HasAnyFlags(RF_NeedLoad))
		{
			if (FLinkerLoad* Linker = OwningTypeAsset->GetLinker())
			{
				Linker->Preload(OwningTypeAsset);
			}
		}
		if (!OwningTypeAsset->HasAnyFlags(RF_NeedLoad))
		{
			HydrateFromTypeAsset(/*bRunBuildAndMutate=*/false);
		}
	}
}

void UComposableCameraNodeGraph::PostEditUndo()
{
	Super::PostEditUndo();

	// Do NOT reconstruct pins or mutate sibling UEdGraphNodes here: during
	// FTransaction::Apply(), sibling nodes may still hold UnresolvedPinReferences
	// awaiting their own UEdGraphNode::PostEditUndo(). Full post-transaction graph
	// <-> TypeAsset reconciliation runs in FComposableCameraTypeAssetEditorToolkit::PostUndo/PostRedo.
	if (!OwningTypeAsset)
	{
		OwningTypeAsset = Cast<UComposableCameraTypeAsset>(GetOuter());
	}
}

bool UComposableCameraNodeGraph::HydrateFromTypeAsset(bool bRunBuildAndMutate)
{
	if (!OwningTypeAsset)
	{
		OwningTypeAsset = Cast<UComposableCameraTypeAsset>(GetOuter());
	}
	if (!OwningTypeAsset)
	{
		return false;
	}

	if (bRunBuildAndMutate)
	{
		OwningTypeAsset->EnsureTemplateGuids();
	}

	// Empty graph with no nodes at all cannot be hydrated (legacy or freshly created).
	if (Nodes.IsEmpty())
	{
		return false;
	}

	bool bHasStart = false;
	bool bHasOutput = false;
	for (const UEdGraphNode* Node : Nodes)
	{
		if (Cast<UComposableCameraStartGraphNode>(Node)) { bHasStart = true; }
		if (Cast<UComposableCameraOutputGraphNode>(Node)) { bHasOutput = true; }
	}
	if (!bHasStart || !bHasOutput)
	{
		return false;
	}

	TMap<FGuid, int32> CameraGuidToIndex;
	CameraGuidToIndex.Reserve(OwningTypeAsset->NodeTemplates.Num());
	for (int32 i = 0; i < OwningTypeAsset->NodeTemplates.Num(); ++i)
	{
		if (OwningTypeAsset->NodeTemplateGuids.IsValidIndex(i) && OwningTypeAsset->NodeTemplateGuids[i].IsValid())
		{
			CameraGuidToIndex.Add(OwningTypeAsset->NodeTemplateGuids[i], i);
		}
	}

	TMap<FGuid, int32> ComputeGuidToIndex;
	ComputeGuidToIndex.Reserve(OwningTypeAsset->ComputeNodeTemplates.Num());
	for (int32 i = 0; i < OwningTypeAsset->ComputeNodeTemplates.Num(); ++i)
	{
		if (OwningTypeAsset->ComputeNodeTemplateGuids.IsValidIndex(i) && OwningTypeAsset->ComputeNodeTemplateGuids[i].IsValid())
		{
			ComputeGuidToIndex.Add(OwningTypeAsset->ComputeNodeTemplateGuids[i], i);
		}
	}

	TSet<int32> HydratedCameraIndices;
	TSet<int32> HydratedComputeIndices;
	bool bAnyUnresolved = false;

	for (UEdGraphNode* EdNode : Nodes)
	{
		if (UComposableCameraRerouteGraphNode* Reroute = Cast<UComposableCameraRerouteGraphNode>(EdNode))
		{
			if (bRunBuildAndMutate)
			{
				Reroute->PropagatePinType();
			}
			continue;
		}

		UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(EdNode);
		if (!GraphNode)
		{
			continue;
		}

		if (bRunBuildAndMutate)
		{
			GraphNode->ClearCopyPasteCargo();
		}

		if (GraphNode->bIsComputeNode)
		{
			int32 Idx = INDEX_NONE;
			if (GraphNode->TemplateGuid.IsValid())
			{
				if (const int32* Found = ComputeGuidToIndex.Find(GraphNode->TemplateGuid);
					Found && !HydratedComputeIndices.Contains(*Found))
				{
					Idx = *Found;
				}
			}
			else if (OwningTypeAsset->ComputeNodeTemplates.IsValidIndex(GraphNode->NodeIndex)
				&& !HydratedComputeIndices.Contains(GraphNode->NodeIndex))
			{
				Idx = GraphNode->NodeIndex;
			}

			if (OwningTypeAsset->ComputeNodeTemplates.IsValidIndex(Idx) && OwningTypeAsset->ComputeNodeTemplates[Idx])
			{
				GraphNode->NodeTemplate = OwningTypeAsset->ComputeNodeTemplates[Idx];
				GraphNode->NodeIndex = Idx;
				GraphNode->TemplateGuid = OwningTypeAsset->ComputeNodeTemplateGuids[Idx];
				GraphNode->RuntimePinOverrides = OwningTypeAsset->ComputeNodePinOverrides.IsValidIndex(Idx)
					? OwningTypeAsset->ComputeNodePinOverrides[Idx].Overrides
					: TArray<FComposableCameraPinOverride>();
				HydratedComputeIndices.Add(Idx);
			}
			else
			{
				bAnyUnresolved = true;
			}
		}
		else
		{
			int32 Idx = INDEX_NONE;
			if (GraphNode->TemplateGuid.IsValid())
			{
				if (const int32* Found = CameraGuidToIndex.Find(GraphNode->TemplateGuid);
					Found && !HydratedCameraIndices.Contains(*Found))
				{
					Idx = *Found;
				}
			}
			else if (OwningTypeAsset->NodeTemplates.IsValidIndex(GraphNode->NodeIndex)
				&& !HydratedCameraIndices.Contains(GraphNode->NodeIndex))
			{
				Idx = GraphNode->NodeIndex;
			}

			if (OwningTypeAsset->NodeTemplates.IsValidIndex(Idx) && OwningTypeAsset->NodeTemplates[Idx])
			{
				GraphNode->NodeTemplate = OwningTypeAsset->NodeTemplates[Idx];
				GraphNode->NodeIndex = Idx;
				GraphNode->TemplateGuid = OwningTypeAsset->NodeTemplateGuids[Idx];
				GraphNode->RuntimePinOverrides = OwningTypeAsset->NodePinOverrides.IsValidIndex(Idx)
					? OwningTypeAsset->NodePinOverrides[Idx].Overrides
					: TArray<FComposableCameraPinOverride>();
				HydratedCameraIndices.Add(Idx);
			}
			else
			{
				bAnyUnresolved = true;
			}
		}
	}

	// Verify every non-null template on OwningTypeAsset is present in the graph.
	int32 ExpectedCameraCount = 0;
	for (const auto& T : OwningTypeAsset->NodeTemplates) { if (T) { ++ExpectedCameraCount; } }
	int32 ExpectedComputeCount = 0;
	for (const auto& T : OwningTypeAsset->ComputeNodeTemplates) { if (T) { ++ExpectedComputeCount; } }

	if (bAnyUnresolved
		|| HydratedCameraIndices.Num() != ExpectedCameraCount
		|| HydratedComputeIndices.Num() != ExpectedComputeCount)
	{
		return false;
	}

	if (bRunBuildAndMutate)
	{
		OwningTypeAsset->Build(/*bLogResult=*/false);
		ApplyBuildMessagesToGraphNodes();
	}
	return true;
}

void UComposableCameraNodeGraph::MarkPinContextMenuRequested()
{
	bPinContextMenuRequested = true;
}

bool UComposableCameraNodeGraph::ConsumePinContextMenuRequested()
{
	const bool bWasRequested = bPinContextMenuRequested;
	bPinContextMenuRequested = false;
	return bWasRequested;
}

void UComposableCameraNodeGraph::RequestShowRuntimeDebug(UComposableCameraNodeGraphNode* GraphNode)
{
	if (GraphNode)
	{
		RequestRuntimeDebugDelegate.Broadcast(GraphNode);
	}
}

void UComposableCameraNodeGraph::BuildVariableLookup(TMap<FGuid, FVariableLookupInfo>& OutLookup) const
{
	OutLookup.Reset();
	if (!OwningTypeAsset)
	{
		return;
	}

	OutLookup.Reserve(OwningTypeAsset->InternalVariables.Num() + OwningTypeAsset->ExposedVariables.Num());

	auto AddArray = [&OutLookup](const TArray<FComposableCameraInternalVariable>& Array, bool bSkipExisting)
	{
		for (const FComposableCameraInternalVariable& Var : Array)
		{
			if (!Var.VariableGuid.IsValid() || (bSkipExisting && OutLookup.Contains(Var.VariableGuid)))
			{
				continue;
			}
			FVariableLookupInfo Info;
			Info.Name = Var.VariableName;
			Info.SlotSize = GetVariableSlotSize(Var.VariableType, Var.StructType);
			OutLookup.Add(Var.VariableGuid, Info);
		}
	};

	AddArray(OwningTypeAsset->InternalVariables, /*bSkipExisting=*/false);
	AddArray(OwningTypeAsset->ExposedVariables, /*bSkipExisting=*/true);
}

FComposableCameraDetailsRebuildScope::FComposableCameraDetailsRebuildScope(UComposableCameraNodeGraph* InGraph)
	: Graph(InGraph)
{
	if (UComposableCameraNodeGraph* G = Graph.Get())
	{
		++G->DetailsRebuildScopeDepth;
	}
}

FComposableCameraDetailsRebuildScope::~FComposableCameraDetailsRebuildScope()
{
	UComposableCameraNodeGraph* G = Graph.Get();
	if (!G)
	{
		return;
	}

	if (G->DetailsRebuildScopeDepth > 0)
	{
		--G->DetailsRebuildScopeDepth;
	}

	if (G->DetailsRebuildScopeDepth > 0)
	{
		return;
	}

	if (G->bPendingSyncDuringDetailsRebuild)
	{
		G->bPendingSyncDuringDetailsRebuild = false;
		G->SyncToTypeAsset();
	}
}

template <typename TSentinelNode>
TSentinelNode* UComposableCameraNodeGraph::CreateSentinelGraphNode(const FVector2D& Position)
{
	TSentinelNode* Sentinel = NewObject<TSentinelNode>(this, NAME_None, RF_Transactional);
	Sentinel->CreateNewGuid();
	Sentinel->NodePosX = static_cast<int32>(Position.X);
	Sentinel->NodePosY = static_cast<int32>(Position.Y);
	Sentinel->AllocateDefaultPins();
	AddNode(Sentinel, /*bFromUI=*/false, /*bSelectNewNode=*/false);
	return Sentinel;
}

template <typename TNodeTemplate>
void UComposableCameraNodeGraph::RebuildChainGraphNodes(
	TConstArrayView<TObjectPtr<TNodeTemplate>> Templates,
	TConstArrayView<FGuid> SavedGuids,
	TConstArrayView<FVector2D> SavedPositions,
	TConstArrayView<FComposableCameraNodeTemplatePinOverrides> SavedOverrides,
	bool bIsCompute,
	float FallbackY,
	TArray<UComposableCameraNodeGraphNode*>& OutCreatedGraphNodes)
{
	constexpr float XSpacing = 300.0f;
	const bool bUseSavedLayout = (SavedPositions.Num() == Templates.Num());
	const bool bUseSavedOverrides = (SavedOverrides.Num() == Templates.Num());

	OutCreatedGraphNodes.Init(nullptr, Templates.Num());

	for (int32 i = 0; i < Templates.Num(); ++i)
	{
		UComposableCameraCameraNodeBase* NodeTemplate = Templates[i];
		if (!NodeTemplate)
		{
			continue;
		}

		UComposableCameraNodeGraphNode* GraphNode = NewObject<UComposableCameraNodeGraphNode>(this, NAME_None, RF_Transactional);
		GraphNode->NodeTemplate = NodeTemplate;
		GraphNode->NodeIndex = i;
		GraphNode->bIsComputeNode = bIsCompute;
		GraphNode->TemplateGuid = (SavedGuids.IsValidIndex(i) && SavedGuids[i].IsValid())
			? SavedGuids[i]
			: FGuid::NewGuid();
		GraphNode->CreateNewGuid();

		if (bUseSavedLayout)
		{
			const FVector2D& SavedPos = SavedPositions[i];
			GraphNode->NodePosX = static_cast<int32>(SavedPos.X);
			GraphNode->NodePosY = static_cast<int32>(SavedPos.Y);
		}
		else
		{
			GraphNode->NodePosX = static_cast<int32>(i * XSpacing);
			GraphNode->NodePosY = static_cast<int32>(FallbackY);
		}

		if (bUseSavedOverrides)
		{
			GraphNode->RuntimePinOverrides = SavedOverrides[i].Overrides;
		}
		else
		{
			GraphNode->RuntimePinOverrides.Reset();
		}

		GraphNode->AllocateDefaultPins();
		AddNode(GraphNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);
		OutCreatedGraphNodes[i] = GraphNode;
	}
}

void UComposableCameraNodeGraph::RebuildFromTypeAsset()
{
	if (!OwningTypeAsset || bIsRebuildingFromTypeAsset)
	{
		return;
	}
	TGuardValue<bool> RebuildGuard(bIsRebuildingFromTypeAsset, true);

	OwningTypeAsset->EnsureTemplateGuids();
	Modify();

	RebuildPhase_RemoveAllGraphNodes();

	UComposableCameraStartGraphNode* StartNode =
		CreateSentinelGraphNode<UComposableCameraStartGraphNode>(OwningTypeAsset->StartNodePosition);
	UComposableCameraBeginPlayStartGraphNode* BeginPlayStartNode =
		CreateSentinelGraphNode<UComposableCameraBeginPlayStartGraphNode>(OwningTypeAsset->BeginPlayStartNodePosition);

	TArray<UComposableCameraNodeGraphNode*> CreatedGraphNodes;
	RebuildChainGraphNodes<UComposableCameraCameraNodeBase>(
		OwningTypeAsset->NodeTemplates,
		OwningTypeAsset->NodeTemplateGuids,
		OwningTypeAsset->NodeTemplatePositions,
		OwningTypeAsset->NodePinOverrides,
		/*bIsCompute=*/false,
		/*FallbackY=*/0.0f,
		CreatedGraphNodes);

	TArray<UComposableCameraNodeGraphNode*> CreatedComputeGraphNodes;
	RebuildChainGraphNodes<UComposableCameraComputeNodeBase>(
		OwningTypeAsset->ComputeNodeTemplates,
		OwningTypeAsset->ComputeNodeTemplateGuids,
		OwningTypeAsset->ComputeNodeTemplatePositions,
		OwningTypeAsset->ComputeNodePinOverrides,
		/*bIsCompute=*/true,
		/*FallbackY=*/400.0f,
		CreatedComputeGraphNodes);

	UComposableCameraOutputGraphNode* OutputNode =
		CreateSentinelGraphNode<UComposableCameraOutputGraphNode>(OwningTypeAsset->OutputNodePosition);

	RebuildChainPinConnections(OwningTypeAsset->PinConnections, CreatedGraphNodes);
	RebuildChainPinConnections(OwningTypeAsset->ComputePinConnections, CreatedComputeGraphNodes);

	TMap<FGuid, UComposableCameraVariableGraphNode*> VariableNodeGuidToGraphNode;
	TMap<FGuid, UComposableCameraVariableGraphNode*> VariableGuidToSetGraphNode;
	RebuildPhase_RestoreVariableGraphNodes(
		CreatedGraphNodes,
		CreatedComputeGraphNodes,
		VariableNodeGuidToGraphNode,
		VariableGuidToSetGraphNode);

	UEdGraphPin* StartExecOutPin = StartNode
		? StartNode->FindPin(UComposableCameraStartGraphNode::PN_ExecOut, EGPD_Output)
		: nullptr;
	UEdGraphPin* OutputExecInPin = OutputNode
		? OutputNode->FindPin(UComposableCameraOutputGraphNode::PN_ExecIn, EGPD_Input)
		: nullptr;
	RebuildChainExecution(
		StartExecOutPin,
		OutputExecInPin,
		OwningTypeAsset->FullExecChain,
		OwningTypeAsset->ExecutionOrder,
		CreatedGraphNodes,
		VariableNodeGuidToGraphNode,
		VariableGuidToSetGraphNode);

	UEdGraphPin* BeginPlayExecOutPin = BeginPlayStartNode
		? BeginPlayStartNode->FindPin(UComposableCameraBeginPlayStartGraphNode::PN_ExecOut, EGPD_Output)
		: nullptr;
	RebuildChainExecution(
		BeginPlayExecOutPin,
		/*OptionalOutputExecInPin=*/nullptr,
		OwningTypeAsset->ComputeFullExecChain,
		OwningTypeAsset->ComputeExecutionOrder,
		CreatedComputeGraphNodes,
		VariableNodeGuidToGraphNode,
		VariableGuidToSetGraphNode);

	if (OwningTypeAsset)
	{
		OwningTypeAsset->Build(/*bLogResult=*/false);
		ApplyBuildMessagesToGraphNodes();
	}
}

void UComposableCameraNodeGraph::SyncToTypeAsset(bool bLogBuildResult)
{
	if (!OwningTypeAsset || bIsRebuildingFromTypeAsset || GIsTransacting || bIsSyncingToTypeAsset)
	{
		return;
	}
	TGuardValue<bool> SyncGuard(bIsSyncingToTypeAsset, true);

	OwningTypeAsset->Modify();

	TArray<UComposableCameraNodeGraphNode*> GraphNodes;
	TArray<UComposableCameraNodeGraphNode*> ComputeGraphNodes;
	TArray<UComposableCameraVariableGraphNode*> VariableGraphNodes;
	UComposableCameraStartGraphNode* StartNode = nullptr;
	UComposableCameraBeginPlayStartGraphNode* BeginPlayStartNode = nullptr;
	UComposableCameraOutputGraphNode* OutputNode = nullptr;
	SyncPhase_CollectGraphNodes(
		GraphNodes,
		ComputeGraphNodes,
		VariableGraphNodes,
		StartNode,
		BeginPlayStartNode,
		OutputNode);

	TMap<int32, UComposableCameraCameraNodeBase*> OldIndexToTemplate;
	SyncPhase_SnapshotOldTemplateIndices(OldIndexToTemplate);

	TMap<const UComposableCameraCameraNodeBase*, int32> TemplateToNewIndex;
	SyncPhase_RebuildNodeTemplatesAndPositions(GraphNodes, StartNode, OutputNode, TemplateToNewIndex);
	SyncPhase_RebuildComputeTemplatesAndPositions(ComputeGraphNodes, BeginPlayStartNode);

	SyncChainPinConnections(GraphNodes, /*bIsComputeChain=*/false, OwningTypeAsset->PinConnections);
	SyncChainPinConnections(ComputeGraphNodes, /*bIsComputeChain=*/true, OwningTypeAsset->ComputePinConnections);

	TMap<FGuid, FVariableLookupInfo> VariableLookup;
	BuildVariableLookup(VariableLookup);

	UEdGraphPin* StartExecOutPin = StartNode
		? StartNode->FindPin(UComposableCameraStartGraphNode::PN_ExecOut, EGPD_Output)
		: nullptr;
	SyncChainExecution(
		StartExecOutPin,
		/*bIsComputeChain=*/false,
		VariableLookup,
		OwningTypeAsset->ExecutionOrder,
		OwningTypeAsset->FullExecChain);

	SyncPhase_RebuildVariableNodeRecords(VariableGraphNodes);

	UEdGraphPin* BeginPlayExecOutPin = BeginPlayStartNode
		? BeginPlayStartNode->FindPin(UComposableCameraBeginPlayStartGraphNode::PN_ExecOut, EGPD_Output)
		: nullptr;
	SyncChainExecution(
		BeginPlayExecOutPin,
		/*bIsComputeChain=*/true,
		VariableLookup,
		OwningTypeAsset->ComputeExecutionOrder,
		OwningTypeAsset->ComputeFullExecChain);

	SyncPhase_MigrateExposedParameters(OldIndexToTemplate, TemplateToNewIndex);

	SyncChainPinOverrides(GraphNodes, OwningTypeAsset->NodePinOverrides);
	SyncChainPinOverrides(ComputeGraphNodes, OwningTypeAsset->ComputeNodePinOverrides);

	OwningTypeAsset->MarkPackageDirty();

	OwningTypeAsset->Build(bLogBuildResult);
	ApplyBuildMessagesToGraphNodes();
}

void UComposableCameraNodeGraph::SyncAndNotifyGraphChanged(bool bLogBuildResult)
{
	SyncToTypeAsset(bLogBuildResult);

	TGuardValue<bool> SyncGuard(bIsSyncingToTypeAsset, true);
	NotifyGraphChanged();
}

void UComposableCameraNodeGraph::ApplyBuildMessagesToGraphNodes()
{
	if (!OwningTypeAsset)
	{
		return;
	}

	TMap<int32, UComposableCameraNodeGraphNode*> IndexToCameraNode;
	TMap<int32, UComposableCameraNodeGraphNode*> IndexToComputeNode;
	IndexToCameraNode.Reserve(Nodes.Num());
	IndexToComputeNode.Reserve(Nodes.Num());

	for (UEdGraphNode* EdNode : Nodes)
	{
		if (!EdNode)
		{
			continue;
		}
		EdNode->bHasCompilerMessage = false;
		EdNode->ErrorType = EMessageSeverity::Info;
		EdNode->ErrorMsg.Reset();

		if (UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(EdNode))
		{
			if (GraphNode->NodeIndex != INDEX_NONE && GraphNode->NodeTemplate)
			{
				if (GraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
				{
					IndexToComputeNode.Add(GraphNode->NodeIndex, GraphNode);
				}
				else
				{
					IndexToCameraNode.Add(GraphNode->NodeIndex, GraphNode);
				}
			}
		}
	}

	for (const FComposableCameraBuildMessage& Msg : OwningTypeAsset->BuildMessages)
	{
		if (Msg.NodeIndex == INDEX_NONE)
		{
			continue;
		}

		TMap<int32, UComposableCameraNodeGraphNode*>& IndexToNode =
			Msg.bIsComputeChain ? IndexToComputeNode : IndexToCameraNode;
		UComposableCameraNodeGraphNode** Found = IndexToNode.Find(Msg.NodeIndex);
		if (!Found || !*Found)
		{
			continue;
		}

		UComposableCameraNodeGraphNode* Target = *Found;
		const int32 MappedSeverity = (Msg.Severity >= 2)
			? EMessageSeverity::Error
			: (Msg.Severity == 1 ? EMessageSeverity::Warning : EMessageSeverity::Info);

		if (!Target->bHasCompilerMessage || MappedSeverity < Target->ErrorType)
		{
			Target->ErrorType = MappedSeverity;
		}
		Target->bHasCompilerMessage = true;

		if (!Target->ErrorMsg.IsEmpty())
		{
			Target->ErrorMsg += TEXT("\n");
		}
		Target->ErrorMsg += Msg.Message.ToString();
	}
}

void UComposableCameraNodeGraph::SyncPhase_CollectGraphNodes(
	TArray<UComposableCameraNodeGraphNode*>& OutCameraGraphNodes,
	TArray<UComposableCameraNodeGraphNode*>& OutComputeGraphNodes,
	TArray<UComposableCameraVariableGraphNode*>& OutVariableGraphNodes,
	UComposableCameraStartGraphNode*& OutStartNode,
	UComposableCameraBeginPlayStartGraphNode*& OutBeginPlayStartNode,
	UComposableCameraOutputGraphNode*& OutOutputNode) const
{
	OutStartNode = nullptr;
	OutBeginPlayStartNode = nullptr;
	OutOutputNode = nullptr;

	for (UEdGraphNode* Node : Nodes)
	{
		if (UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(Node))
		{
			if (!GraphNode->NodeTemplate)
			{
				continue;
			}
			if (GraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>())
			{
				OutComputeGraphNodes.Add(GraphNode);
			}
			else
			{
				OutCameraGraphNodes.Add(GraphNode);
			}
		}
		else if (UComposableCameraVariableGraphNode* VarNode = Cast<UComposableCameraVariableGraphNode>(Node))
		{
			OutVariableGraphNodes.Add(VarNode);
		}
		else if (UComposableCameraOutputGraphNode* OutNode = Cast<UComposableCameraOutputGraphNode>(Node))
		{
			OutOutputNode = OutNode;
		}
		else if (UComposableCameraBeginPlayStartGraphNode* BpStNode = Cast<UComposableCameraBeginPlayStartGraphNode>(Node))
		{
			OutBeginPlayStartNode = BpStNode;
		}
		else if (UComposableCameraStartGraphNode* StNode = Cast<UComposableCameraStartGraphNode>(Node))
		{
			OutStartNode = StNode;
		}
	}

	// Preserve stable template array ordering by persistent TemplateGuid (falling
	// back to existing NodeIndex, then creation order in Nodes). Dragging a node
	// vertically or horizontally never permutes NodeTemplates indices.
	TMap<FGuid, int32> OldCameraOrder;
	TMap<FGuid, int32> OldComputeOrder;
	if (OwningTypeAsset)
	{
		for (int32 i = 0; i < OwningTypeAsset->NodeTemplateGuids.Num(); ++i)
		{
			if (OwningTypeAsset->NodeTemplateGuids[i].IsValid())
			{
				OldCameraOrder.Add(OwningTypeAsset->NodeTemplateGuids[i], i);
			}
		}
		for (int32 i = 0; i < OwningTypeAsset->ComputeNodeTemplateGuids.Num(); ++i)
		{
			if (OwningTypeAsset->ComputeNodeTemplateGuids[i].IsValid())
			{
				OldComputeOrder.Add(OwningTypeAsset->ComputeNodeTemplateGuids[i], i);
			}
		}
	}

	auto StableOrderSort = [](TArray<UComposableCameraNodeGraphNode*>& List, const TMap<FGuid, int32>& OldOrder)
	{
		TMap<const UComposableCameraNodeGraphNode*, int32> AppearanceOrder;
		AppearanceOrder.Reserve(List.Num());
		for (int32 i = 0; i < List.Num(); ++i)
		{
			AppearanceOrder.Add(List[i], i);
		}
		auto OrderKey = [&OldOrder](const UComposableCameraNodeGraphNode& N) -> int32
		{
			if (const int32* SavedIdx = N.TemplateGuid.IsValid() ? OldOrder.Find(N.TemplateGuid) : nullptr)
			{
				return *SavedIdx;
			}
			return (N.NodeIndex != INDEX_NONE) ? N.NodeIndex : MAX_int32;
		};
		List.Sort([&OrderKey, &AppearanceOrder](const UComposableCameraNodeGraphNode& A, const UComposableCameraNodeGraphNode& B)
		{
			const int32 KeyA = OrderKey(A);
			const int32 KeyB = OrderKey(B);
			if (KeyA != KeyB)
			{
				return KeyA < KeyB;
			}
			return AppearanceOrder.FindRef(&A) < AppearanceOrder.FindRef(&B);
		});
	};
	StableOrderSort(OutCameraGraphNodes, OldCameraOrder);
	StableOrderSort(OutComputeGraphNodes, OldComputeOrder);
}

void UComposableCameraNodeGraph::SyncPhase_SnapshotOldTemplateIndices(TMap<int32, UComposableCameraCameraNodeBase*>& OutOldIndexToTemplate) const
{
	for (int32 i = 0; i < OwningTypeAsset->NodeTemplates.Num(); ++i)
	{
		if (UComposableCameraCameraNodeBase* OldTemplate = OwningTypeAsset->NodeTemplates[i])
		{
			OutOldIndexToTemplate.Add(i, OldTemplate);
		}
	}
}

void UComposableCameraNodeGraph::SyncPhase_RebuildNodeTemplatesAndPositions(
	const TArray<UComposableCameraNodeGraphNode*>& GraphNodes,
	const UComposableCameraStartGraphNode* StartNode,
	const UComposableCameraOutputGraphNode* OutputNode,
	TMap<const UComposableCameraCameraNodeBase*, int32>& OutTemplateToNewIndex)
{
	TArray<TObjectPtr<UComposableCameraCameraNodeBase>> NewTemplates;
	TArray<FGuid> NewTemplateGuids;
	TArray<FVector2D> NewTemplatePositions;
	NewTemplates.Reserve(GraphNodes.Num());
	NewTemplateGuids.Reserve(GraphNodes.Num());
	NewTemplatePositions.Reserve(GraphNodes.Num());
	TSet<FGuid> SeenGuids;

	for (UComposableCameraNodeGraphNode* GraphNode : GraphNodes)
	{
		const int32 NewIndex = NewTemplates.Num();
		if (!GraphNode->TemplateGuid.IsValid() || SeenGuids.Contains(GraphNode->TemplateGuid))
		{
			GraphNode->TemplateGuid = FGuid::NewGuid();
		}
		SeenGuids.Add(GraphNode->TemplateGuid);
		GraphNode->bIsComputeNode = false;
		GraphNode->NodeIndex = NewIndex;
		OutTemplateToNewIndex.Add(GraphNode->NodeTemplate, NewIndex);
		NewTemplates.Add(GraphNode->NodeTemplate);
		NewTemplateGuids.Add(GraphNode->TemplateGuid);
		NewTemplatePositions.Add(FVector2D(GraphNode->NodePosX, GraphNode->NodePosY));
	}
	OwningTypeAsset->NodeTemplates = MoveTemp(NewTemplates);
	OwningTypeAsset->NodeTemplateGuids = MoveTemp(NewTemplateGuids);
	OwningTypeAsset->NodeTemplatePositions = MoveTemp(NewTemplatePositions);

	if (StartNode)
	{
		OwningTypeAsset->StartNodePosition = FVector2D(StartNode->NodePosX, StartNode->NodePosY);
	}
	if (OutputNode)
	{
		OwningTypeAsset->OutputNodePosition = FVector2D(OutputNode->NodePosX, OutputNode->NodePosY);
	}
}

void UComposableCameraNodeGraph::SyncPhase_RebuildComputeTemplatesAndPositions(
	const TArray<UComposableCameraNodeGraphNode*>& ComputeGraphNodes,
	const UComposableCameraBeginPlayStartGraphNode* BeginPlayStartNode)
{
	TArray<TObjectPtr<UComposableCameraComputeNodeBase>> NewComputeTemplates;
	TArray<FGuid> NewComputeGuids;
	TArray<FVector2D> NewComputePositions;
	NewComputeTemplates.Reserve(ComputeGraphNodes.Num());
	NewComputeGuids.Reserve(ComputeGraphNodes.Num());
	NewComputePositions.Reserve(ComputeGraphNodes.Num());
	TSet<FGuid> SeenGuids;

	for (UComposableCameraNodeGraphNode* ComputeGraphNode : ComputeGraphNodes)
	{
		UComposableCameraComputeNodeBase* ComputeTemplate =
			Cast<UComposableCameraComputeNodeBase>(ComputeGraphNode->NodeTemplate);
		checkf(ComputeTemplate,
			TEXT("Compute graph node bucket contained a non-compute NodeTemplate in SyncPhase_RebuildComputeTemplatesAndPositions"));

		const int32 NewIndex = NewComputeTemplates.Num();
		if (!ComputeGraphNode->TemplateGuid.IsValid() || SeenGuids.Contains(ComputeGraphNode->TemplateGuid))
		{
			ComputeGraphNode->TemplateGuid = FGuid::NewGuid();
		}
		SeenGuids.Add(ComputeGraphNode->TemplateGuid);
		ComputeGraphNode->bIsComputeNode = true;
		ComputeGraphNode->NodeIndex = NewIndex;
		NewComputeTemplates.Add(ComputeTemplate);
		NewComputeGuids.Add(ComputeGraphNode->TemplateGuid);
		NewComputePositions.Add(FVector2D(ComputeGraphNode->NodePosX, ComputeGraphNode->NodePosY));
	}
	OwningTypeAsset->ComputeNodeTemplates = MoveTemp(NewComputeTemplates);
	OwningTypeAsset->ComputeNodeTemplateGuids = MoveTemp(NewComputeGuids);
	OwningTypeAsset->ComputeNodeTemplatePositions = MoveTemp(NewComputePositions);

	if (BeginPlayStartNode)
	{
		OwningTypeAsset->BeginPlayStartNodePosition =
			FVector2D(BeginPlayStartNode->NodePosX, BeginPlayStartNode->NodePosY);
	}
}

void UComposableCameraNodeGraph::SyncChainPinConnections(
	const TArray<UComposableCameraNodeGraphNode*>& ChainNodes,
	bool bIsComputeChain,
	TArray<FComposableCameraPinConnection>& OutConnections) const
{
	TArray<FComposableCameraPinConnection> NewConnections;

	for (UComposableCameraNodeGraphNode* TargetGraphNode : ChainNodes)
	{
		for (UEdGraphPin* InputPin : TargetGraphNode->Pins)
		{
			if (!InputPin || InputPin->Direction != EGPD_Input || InputPin->LinkedTo.Num() == 0)
			{
				continue;
			}
			if (InputPin->PinType.PinCategory == UEdGraphSchema_K2::PC_Exec)
			{
				continue;
			}

			UEdGraphPin* LinkedOutputPin = ComposableCameraNodeGraphPrivate::ResolveSourcePinThroughReroutes(InputPin);
			if (!LinkedOutputPin)
			{
				continue;
			}

			const UComposableCameraNodeGraphNode* SourceGraphNode =
				Cast<UComposableCameraNodeGraphNode>(LinkedOutputPin->GetOwningNode());
			if (!SourceGraphNode || !SourceGraphNode->NodeTemplate)
			{
				continue;
			}

			const bool bSourceIsCompute = SourceGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>();
			if (bSourceIsCompute != bIsComputeChain)
			{
				continue;
			}

			FComposableCameraPinConnection Conn;
			Conn.SourceNodeIndex = SourceGraphNode->NodeIndex;
			Conn.SourcePinName = LinkedOutputPin->PinName;
			Conn.TargetNodeIndex = TargetGraphNode->NodeIndex;
			Conn.TargetPinName = InputPin->PinName;
			NewConnections.Add(Conn);
		}
	}

	OutConnections = MoveTemp(NewConnections);
}

void UComposableCameraNodeGraph::SyncChainExecution(
	UEdGraphPin* StartExecOutPin,
	bool bIsComputeChain,
	const TMap<FGuid, FVariableLookupInfo>& VariableLookup,
	TArray<int32>& OutExecutionOrder,
	TArray<FComposableCameraExecEntry>& OutFullExecChain) const
{
	OutExecutionOrder.Empty();
	OutFullExecChain.Empty();

	UEdGraphNode* NextExecNode = ComposableCameraNodeGraphPrivate::ResolveNextExecNodeThroughReroutes(StartExecOutPin);

	TSet<UEdGraphNode*> VisitedExecNodes;

	while (NextExecNode && !VisitedExecNodes.Contains(NextExecNode))
	{
		VisitedExecNodes.Add(NextExecNode);

		UEdGraphPin* ExecOutPin = nullptr;

		if (UComposableCameraNodeGraphNode* ExecGraphNode = Cast<UComposableCameraNodeGraphNode>(NextExecNode))
		{
			if (!ExecGraphNode->NodeTemplate)
			{
				break;
			}
			const bool bNodeIsCompute = ExecGraphNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>();
			if (bNodeIsCompute != bIsComputeChain)
			{
				break;
			}

			OutExecutionOrder.Add(ExecGraphNode->NodeIndex);

			FComposableCameraExecEntry Entry;
			Entry.EntryType = EComposableCameraExecEntryType::CameraNode;
			Entry.CameraNodeIndex = ExecGraphNode->NodeIndex;
			OutFullExecChain.Add(Entry);

			ExecOutPin = ExecGraphNode->FindPin(UComposableCameraNodeGraphNode::PN_ExecOut, EGPD_Output);
		}
		else if (UComposableCameraVariableGraphNode* VarExecNode = Cast<UComposableCameraVariableGraphNode>(NextExecNode))
		{
			if (!VarExecNode->bIsSetter)
			{
				break;
			}

			FComposableCameraExecEntry Entry;
			Entry.EntryType = EComposableCameraExecEntryType::SetVariable;
			Entry.VariableGuid = VarExecNode->VariableGuid;
			Entry.VariableNodeGuid = VarExecNode->NodeGuid;
			Entry.CameraNodeIndex = INDEX_NONE;

			if (const FVariableLookupInfo* Info = VariableLookup.Find(Entry.VariableGuid))
			{
				Entry.VariableName = Info->Name;
				Entry.VariableSlotSize = Info->SlotSize;
			}

			if (UEdGraphPin* ValuePin = VarExecNode->FindPin(UComposableCameraVariableGraphNode::PN_Value, EGPD_Input))
			{
				if (UEdGraphPin* SourcePin = ComposableCameraNodeGraphPrivate::ResolveSourcePinThroughReroutes(ValuePin))
				{
					if (const UComposableCameraNodeGraphNode* SourceNode =
						Cast<UComposableCameraNodeGraphNode>(SourcePin->GetOwningNode()))
					{
						if (SourceNode->NodeTemplate &&
							SourceNode->NodeTemplate->IsA<UComposableCameraComputeNodeBase>() == bIsComputeChain)
						{
							Entry.CameraNodeIndex = SourceNode->NodeIndex;
							Entry.SourcePinName = SourcePin->PinName;
						}
					}
				}
			}

			OutFullExecChain.Add(Entry);
			ExecOutPin = VarExecNode->FindPin(UComposableCameraVariableGraphNode::PN_ExecOut, EGPD_Output);
		}
		else
		{
			break;
		}

		NextExecNode = ComposableCameraNodeGraphPrivate::ResolveNextExecNodeThroughReroutes(ExecOutPin);
	}
}

void UComposableCameraNodeGraph::SyncPhase_RebuildVariableNodeRecords(const TArray<UComposableCameraVariableGraphNode*>& VariableGraphNodes)
{
	TArray<FComposableCameraVariableNodeRecord> NewVariableRecords;
	NewVariableRecords.Reserve(VariableGraphNodes.Num());

	for (UComposableCameraVariableGraphNode* VarNode : VariableGraphNodes)
	{
		if (!VarNode)
		{
			continue;
		}

		FComposableCameraVariableNodeRecord Record;
		Record.NodeGuid = VarNode->NodeGuid;
		Record.VariableGuid = VarNode->VariableGuid;
		Record.VariableName = VarNode->VariableName;
		Record.bIsSetter = VarNode->bIsSetter;
		Record.Position = FVector2D(VarNode->NodePosX, VarNode->NodePosY);

		const EComposableCameraGraphChain Chain = UComposableCameraNodeGraphSchema::ClassifyChainForNode(VarNode);
		Record.bIsComputeChain = (Chain == EComposableCameraGraphChain::Compute);

		if (UEdGraphPin* ValuePin = VarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value))
		{
			TArray<UEdGraphPin*> ResolvedPins;
			if (Record.bIsSetter)
			{
				if (UEdGraphPin* SrcPin = ComposableCameraNodeGraphPrivate::ResolveSourcePinThroughReroutes(ValuePin))
				{
					ResolvedPins.Add(SrcPin);
				}
			}
			else
			{
				ComposableCameraNodeGraphPrivate::CollectTargetPinsThroughReroutes(ValuePin, ResolvedPins);
			}

			for (UEdGraphPin* LinkedPin : ResolvedPins)
			{
				if (!LinkedPin)
				{
					continue;
				}

				const UComposableCameraNodeGraphNode* EndpointGraphNode =
					Cast<UComposableCameraNodeGraphNode>(LinkedPin->GetOwningNode());
				if (!EndpointGraphNode)
				{
					continue;
				}

				FComposableCameraVariablePinConnection VarConn;
				VarConn.CameraNodeIndex = EndpointGraphNode->NodeIndex;
				VarConn.CameraPinName = LinkedPin->PinName;
				const EComposableCameraGraphChain EndpointChain =
					UComposableCameraNodeGraphSchema::ClassifyChainForNode(EndpointGraphNode);
				VarConn.bIsComputeChain = (EndpointChain == EComposableCameraGraphChain::Compute);

				if (Record.bIsSetter
					&& Chain != EComposableCameraGraphChain::Unclassified
					&& VarConn.bIsComputeChain != Record.bIsComputeChain)
				{
					continue;
				}
				Record.Connections.Add(VarConn);
			}
		}

		NewVariableRecords.Add(MoveTemp(Record));
	}

	OwningTypeAsset->VariableNodes = MoveTemp(NewVariableRecords);
}

void UComposableCameraNodeGraph::SyncPhase_MigrateExposedParameters(
	const TMap<int32, UComposableCameraCameraNodeBase*>& OldIndexToTemplate,
	const TMap<const UComposableCameraCameraNodeBase*, int32>& TemplateToNewIndex)
{
	TArray<FComposableCameraExposedParameter> MigratedExposed;
	MigratedExposed.Reserve(OwningTypeAsset->ExposedParameters.Num());

	TMap<const UComposableCameraCameraNodeBase*, TArray<FComposableCameraNodePinDeclaration>> DeclarationsCache;

	for (FComposableCameraExposedParameter& Param : OwningTypeAsset->ExposedParameters)
	{
		UComposableCameraCameraNodeBase* const* OldTemplatePtr = OldIndexToTemplate.Find(Param.TargetNodeIndex);
		if (!OldTemplatePtr || !*OldTemplatePtr)
		{
			continue;
		}

		UComposableCameraCameraNodeBase* Template = *OldTemplatePtr;
		const int32* NewIndexPtr = TemplateToNewIndex.Find(Template);
		if (!NewIndexPtr)
		{
			continue;
		}

		// Validate that TargetPinName still exists as an input pin on NodeTemplate with a matching type.
		// Prune stale exposed entries whose pin was removed or changed type (e.g. after Blueprint recompile).
		TArray<FComposableCameraNodePinDeclaration>* CachedDecls = DeclarationsCache.Find(Template);
		if (!CachedDecls)
		{
			TArray<FComposableCameraNodePinDeclaration>& NewDecls = DeclarationsCache.Add(Template);
			Template->GatherAllPinDeclarations(NewDecls);
			CachedDecls = &NewDecls;
		}

		const FComposableCameraNodePinDeclaration* MatchingDecl = CachedDecls->FindByPredicate(
			[&Param](const FComposableCameraNodePinDeclaration& Decl)
			{
				return Decl.Direction == EComposableCameraPinDirection::Input
					&& Decl.PinName == Param.TargetPinName;
			});

		if (!MatchingDecl
			|| MatchingDecl->PinType != Param.PinType
			|| MatchingDecl->StructType != Param.StructType
			|| MatchingDecl->EnumType != Param.EnumType
			|| MatchingDecl->SignatureFunction != Param.SignatureFunction)
		{
			continue;
		}

		Param.TargetNodeIndex = *NewIndexPtr;
		MigratedExposed.Add(Param);
	}

	OwningTypeAsset->ExposedParameters = MoveTemp(MigratedExposed);
}

void UComposableCameraNodeGraph::SyncChainPinOverrides(
	const TArray<UComposableCameraNodeGraphNode*>& ChainNodes,
	TArray<FComposableCameraNodeTemplatePinOverrides>& OutOverrides)
{
	TArray<FComposableCameraNodeTemplatePinOverrides> NewOverrides;
	NewOverrides.Reserve(ChainNodes.Num());

	for (UComposableCameraNodeGraphNode* GraphNode : ChainNodes)
	{
		FComposableCameraNodeTemplatePinOverrides Entry;
		Entry.Overrides = GraphNode->RuntimePinOverrides;
		NewOverrides.Add(MoveTemp(Entry));
	}

	OutOverrides = MoveTemp(NewOverrides);
}

void UComposableCameraNodeGraph::RebuildPhase_RemoveAllGraphNodes()
{
	const TArray<UEdGraphNode*> NodesToRemove = Nodes;
	for (UEdGraphNode* Node : NodesToRemove)
	{
		RemoveNode(Node);
	}
}

void UComposableCameraNodeGraph::RebuildChainPinConnections(
	TConstArrayView<FComposableCameraPinConnection> Connections,
	const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes)
{
	for (const FComposableCameraPinConnection& Connection : Connections)
	{
		if (!CreatedGraphNodes.IsValidIndex(Connection.SourceNodeIndex) ||
			!CreatedGraphNodes.IsValidIndex(Connection.TargetNodeIndex))
		{
			continue;
		}

		UComposableCameraNodeGraphNode* SourceGraphNode = CreatedGraphNodes[Connection.SourceNodeIndex];
		UComposableCameraNodeGraphNode* TargetGraphNode = CreatedGraphNodes[Connection.TargetNodeIndex];
		if (!SourceGraphNode || !TargetGraphNode)
		{
			continue;
		}

		UEdGraphPin* SourcePin = SourceGraphNode->FindPin(Connection.SourcePinName, EGPD_Output);
		UEdGraphPin* TargetPin = TargetGraphNode->FindPin(Connection.TargetPinName, EGPD_Input);
		if (SourcePin && TargetPin)
		{
			SourcePin->MakeLinkTo(TargetPin);
		}
	}
}

void UComposableCameraNodeGraph::RebuildPhase_RestoreVariableGraphNodes(
	const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes,
	const TArray<UComposableCameraNodeGraphNode*>& CreatedComputeGraphNodes,
	TMap<FGuid, UComposableCameraVariableGraphNode*>& OutVariableNodeGuidToGraphNode,
	TMap<FGuid, UComposableCameraVariableGraphNode*>& OutVariableGuidToSetGraphNode)
{
	for (const FComposableCameraVariableNodeRecord& Record : OwningTypeAsset->VariableNodes)
	{
		UComposableCameraVariableGraphNode* VarNode =
			NewObject<UComposableCameraVariableGraphNode>(this, NAME_None, RF_Transactional);

		VarNode->VariableGuid = Record.VariableGuid;
		VarNode->VariableName = Record.VariableName;
		if (!VarNode->VariableGuid.IsValid() && !Record.VariableName.IsNone())
		{
			auto BackfillFromArray = [&](const TArray<FComposableCameraInternalVariable>& Array) -> bool
			{
				for (const FComposableCameraInternalVariable& Variable : Array)
				{
					if (Variable.VariableName == Record.VariableName && Variable.VariableGuid.IsValid())
					{
						VarNode->VariableGuid = Variable.VariableGuid;
						return true;
					}
				}
				return false;
			};

			if (!BackfillFromArray(OwningTypeAsset->InternalVariables))
			{
				BackfillFromArray(OwningTypeAsset->ExposedVariables);
			}
		}

		VarNode->bIsSetter = Record.bIsSetter;
		if (Record.NodeGuid.IsValid())
		{
			VarNode->NodeGuid = Record.NodeGuid;
		}
		else
		{
			VarNode->CreateNewGuid();
		}
		VarNode->NodePosX = static_cast<int32>(Record.Position.X);
		VarNode->NodePosY = static_cast<int32>(Record.Position.Y);
		VarNode->AllocateDefaultPins();
		AddNode(VarNode, /*bFromUI=*/false, /*bSelectNewNode=*/false);

		if (VarNode->NodeGuid.IsValid())
		{
			OutVariableNodeGuidToGraphNode.Add(VarNode->NodeGuid, VarNode);
		}
		if (VarNode->VariableGuid.IsValid() && VarNode->bIsSetter)
		{
			OutVariableGuidToSetGraphNode.Add(VarNode->VariableGuid, VarNode);
		}

		UEdGraphPin* ValuePin = VarNode->FindPin(UComposableCameraVariableGraphNode::PN_Value);
		if (!ValuePin)
		{
			continue;
		}

		for (const FComposableCameraVariablePinConnection& Conn : Record.Connections)
		{
			const bool bConnectionIsComputeChain =
				Conn.bIsComputeChain || (Record.bIsSetter && Record.bIsComputeChain);
			const TArray<UComposableCameraNodeGraphNode*>& EndpointGraphNodes =
				bConnectionIsComputeChain ? CreatedComputeGraphNodes : CreatedGraphNodes;
			if (!EndpointGraphNodes.IsValidIndex(Conn.CameraNodeIndex))
			{
				continue;
			}

			UComposableCameraNodeGraphNode* EndpointGraphNode = EndpointGraphNodes[Conn.CameraNodeIndex];
			if (!EndpointGraphNode)
			{
				continue;
			}

			const EEdGraphPinDirection PinDir = Record.bIsSetter ? EGPD_Output : EGPD_Input;
			if (UEdGraphPin* EndpointPin = EndpointGraphNode->FindPin(Conn.CameraPinName, PinDir))
			{
				ValuePin->MakeLinkTo(EndpointPin);
			}
		}
	}
}

void UComposableCameraNodeGraph::RebuildChainExecution(
	UEdGraphPin* StartExecOutPin,
	UEdGraphPin* OptionalOutputExecInPin,
	TConstArrayView<FComposableCameraExecEntry> FullExecChain,
	TConstArrayView<int32> LegacyExecutionOrder,
	const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes,
	const TMap<FGuid, UComposableCameraVariableGraphNode*>& VariableNodeGuidToGraphNode,
	const TMap<FGuid, UComposableCameraVariableGraphNode*>& VariableGuidToSetGraphNode)
{
	if (FullExecChain.Num() > 0)
	{
		auto FindExecPin = [&](int32 ChainIndex, EEdGraphPinDirection Dir) -> UEdGraphPin*
		{
			if (!FullExecChain.IsValidIndex(ChainIndex))
			{
				return nullptr;
			}
			const FComposableCameraExecEntry& Entry = FullExecChain[ChainIndex];
			switch (Entry.EntryType)
			{
			case EComposableCameraExecEntryType::CameraNode:
			{
				if (CreatedGraphNodes.IsValidIndex(Entry.CameraNodeIndex) && CreatedGraphNodes[Entry.CameraNodeIndex])
				{
					const FName PinName = (Dir == EGPD_Input)
						? UComposableCameraNodeGraphNode::PN_ExecIn
						: UComposableCameraNodeGraphNode::PN_ExecOut;
					return CreatedGraphNodes[Entry.CameraNodeIndex]->FindPin(PinName, Dir);
				}
				return nullptr;
			}
			case EComposableCameraExecEntryType::SetVariable:
			{
				UComposableCameraVariableGraphNode* VarNode = nullptr;
				if (Entry.VariableNodeGuid.IsValid())
				{
					if (UComposableCameraVariableGraphNode* const* VarNodePtr =
						VariableNodeGuidToGraphNode.Find(Entry.VariableNodeGuid))
					{
						VarNode = *VarNodePtr;
					}
				}
				if (VarNode && !VarNode->bIsSetter)
				{
					VarNode = nullptr;
				}
				if (!VarNode)
				{
					if (UComposableCameraVariableGraphNode* const* VarNodePtr =
						VariableGuidToSetGraphNode.Find(Entry.VariableGuid))
					{
						VarNode = *VarNodePtr;
					}
				}
				if (VarNode && VarNode->bIsSetter)
				{
					const FName PinName = (Dir == EGPD_Input)
						? UComposableCameraVariableGraphNode::PN_ExecIn
						: UComposableCameraVariableGraphNode::PN_ExecOut;
					return VarNode->FindPin(PinName, Dir);
				}
				return nullptr;
			}
			}
			return nullptr;
		};

		if (StartExecOutPin)
		{
			if (UEdGraphPin* FirstExecIn = FindExecPin(0, EGPD_Input))
			{
				StartExecOutPin->MakeLinkTo(FirstExecIn);
			}
		}

		for (int32 i = 0; i < FullExecChain.Num() - 1; ++i)
		{
			UEdGraphPin* OutPin = FindExecPin(i, EGPD_Output);
			UEdGraphPin* InPin = FindExecPin(i + 1, EGPD_Input);
			if (OutPin && InPin)
			{
				OutPin->MakeLinkTo(InPin);
			}
		}

		if (OptionalOutputExecInPin)
		{
			if (UEdGraphPin* LastExecOut = FindExecPin(FullExecChain.Num() - 1, EGPD_Output))
			{
				LastExecOut->MakeLinkTo(OptionalOutputExecInPin);
			}
		}
	}
	else if (LegacyExecutionOrder.Num() > 0)
	{
		auto FindNodeExecPin = [&](int32 NodeIdx, EEdGraphPinDirection Dir) -> UEdGraphPin*
		{
			if (!CreatedGraphNodes.IsValidIndex(NodeIdx) || !CreatedGraphNodes[NodeIdx])
			{
				return nullptr;
			}
			const FName PinName = (Dir == EGPD_Input)
				? UComposableCameraNodeGraphNode::PN_ExecIn
				: UComposableCameraNodeGraphNode::PN_ExecOut;
			return CreatedGraphNodes[NodeIdx]->FindPin(PinName, Dir);
		};

		if (StartExecOutPin)
		{
			if (UEdGraphPin* FirstExecIn = FindNodeExecPin(LegacyExecutionOrder[0], EGPD_Input))
			{
				StartExecOutPin->MakeLinkTo(FirstExecIn);
			}
		}

		for (int32 i = 0; i < LegacyExecutionOrder.Num() - 1; ++i)
		{
			UEdGraphPin* OutPin = FindNodeExecPin(LegacyExecutionOrder[i], EGPD_Output);
			UEdGraphPin* InPin = FindNodeExecPin(LegacyExecutionOrder[i + 1], EGPD_Input);
			if (OutPin && InPin)
			{
				OutPin->MakeLinkTo(InPin);
			}
		}

		if (OptionalOutputExecInPin)
		{
			if (UEdGraphPin* LastExecOut = FindNodeExecPin(LegacyExecutionOrder.Last(), EGPD_Output))
			{
				LastExecOut->MakeLinkTo(OptionalOutputExecInPin);
			}
		}
	}
}

#undef LOCTEXT_NAMESPACE
