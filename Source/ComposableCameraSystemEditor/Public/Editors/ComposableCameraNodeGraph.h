// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "EdGraph/EdGraph.h"
#include "ComposableCameraNodeGraph.generated.h"

class UComposableCameraBeginPlayStartGraphNode;
class UComposableCameraCameraNodeBase;
class UComposableCameraNodeGraphNode;
class UComposableCameraOutputGraphNode;
class UComposableCameraStartGraphNode;
class UComposableCameraTypeAsset;
class UComposableCameraVariableGraphNode;
class UEdGraphPin;
struct FComposableCameraExecEntry;
struct FComposableCameraNodeTemplatePinOverrides;
struct FComposableCameraPinConnection;

DECLARE_MULTICAST_DELEGATE_OneParam(
	FOnComposableCameraRequestRuntimeDebug,
	UComposableCameraNodeGraphNode*);

/**
 * EdGraph subclass representing the visual node graph for a Camera Type Asset.
 * RebuildFromTypeAsset and SyncToTypeAsset implement the two halves of the
 * editor <-> runtime asset round-trip, sharing parameterized chain helpers across
 * the per-frame camera chain and one-shot BeginPlay compute chain.
 */
UCLASS()
class COMPOSABLECAMERASYSTEMEDITOR_API UComposableCameraNodeGraph : public UEdGraph
{
	GENERATED_BODY()

public:
	UComposableCameraNodeGraph();
	virtual void PostLoad() override;
	virtual void PostEditUndo() override;

	/** The camera type asset that owns this graph. */
	UPROPERTY()
	TObjectPtr<UComposableCameraTypeAsset> OwningTypeAsset;

	/** Single-shot signal set when a pin context menu opens so incidental selection changes do not flip Details. */
	void MarkPinContextMenuRequested();
	bool ConsumePinContextMenuRequested();

	/** Broadcast a transient editor request to reveal one node in Runtime Debug. */
	void RequestShowRuntimeDebug(UComposableCameraNodeGraphNode* GraphNode);
	FOnComposableCameraRequestRuntimeDebug& OnRequestShowRuntimeDebug() { return RequestRuntimeDebugDelegate; }

	/** Reentrancy guards preventing mutual SyncToTypeAsset <-> RebuildFromTypeAsset recursion. */
	bool bIsRebuildingFromTypeAsset = false;
	bool bIsSyncingToTypeAsset = false;

	/** Coalescing depth counter for Details property-change rebuild cascades. */
	int32 DetailsRebuildScopeDepth = 0;
	bool bPendingSyncDuringDetailsRebuild = false;

	/** Hydrate Transient NodeTemplate and RuntimePinOverrides pointers on a persisted
	 *  EditorGraph from OwningTypeAsset via TemplateGuid (preserving Comments, Reroutes,
	 *  and exact layout without calling RemoveNode or dirtying the package). Returns
	 *  false when the persisted graph is empty or missing templates so the caller can
	 *  fall back to RebuildFromTypeAsset. When bRunBuildAndMutate is false (PostLoad),
	 *  only transient template pointers are bound: no GUID repair, reroute propagation,
	 *  Build(), or build-message mutation runs before OwningTypeAsset::PostLoad completes. */
	bool HydrateFromTypeAsset(bool bRunBuildAndMutate = true);

	/** Rebuild live UEdGraph nodes and wires from OwningTypeAsset's durable serialized arrays. */
	void RebuildFromTypeAsset();

	/** Synchronize OwningTypeAsset's durable arrays from the graph and run Build(bLogBuildResult). */
	void SyncToTypeAsset(bool bLogBuildResult = false);

	/** Run SyncToTypeAsset(bLogBuildResult) once, then broadcast NotifyGraphChanged() without triggering a second sync in Toolkit::OnGraphChanged. */
	void SyncAndNotifyGraphChanged(bool bLogBuildResult = false);

	/** Map current OwningTypeAsset->BuildMessages onto live graph nodes' UEdGraphNode error badges. */
	void ApplyBuildMessagesToGraphNodes();

private:
	UPROPERTY(Transient)
	bool bPinContextMenuRequested = false;

	FOnComposableCameraRequestRuntimeDebug RequestRuntimeDebugDelegate;

	struct FVariableLookupInfo
	{
		FName Name;
		int32 SlotSize = 0;
	};

	void BuildVariableLookup(TMap<FGuid, FVariableLookupInfo>& OutLookup) const;

	// SyncToTypeAsset phases & shared chain helpers
	void SyncPhase_CollectGraphNodes(
		TArray<UComposableCameraNodeGraphNode*>& OutCameraGraphNodes,
		TArray<UComposableCameraNodeGraphNode*>& OutComputeGraphNodes,
		TArray<UComposableCameraVariableGraphNode*>& OutVariableGraphNodes,
		UComposableCameraStartGraphNode*& OutStartNode,
		UComposableCameraBeginPlayStartGraphNode*& OutBeginPlayStartNode,
		UComposableCameraOutputGraphNode*& OutOutputNode) const;

	void SyncPhase_SnapshotOldTemplateIndices(TMap<int32, UComposableCameraCameraNodeBase*>& OutOldIndexToTemplate) const;

	void SyncPhase_RebuildNodeTemplatesAndPositions(
		const TArray<UComposableCameraNodeGraphNode*>& GraphNodes,
		const UComposableCameraStartGraphNode* StartNode,
		const UComposableCameraOutputGraphNode* OutputNode,
		TMap<const UComposableCameraCameraNodeBase*, int32>& OutTemplateToNewIndex);

	void SyncPhase_RebuildComputeTemplatesAndPositions(
		const TArray<UComposableCameraNodeGraphNode*>& ComputeGraphNodes,
		const UComposableCameraBeginPlayStartGraphNode* BeginPlayStartNode);

	void SyncChainPinConnections(
		const TArray<UComposableCameraNodeGraphNode*>& ChainNodes,
		bool bIsComputeChain,
		TArray<FComposableCameraPinConnection>& OutConnections) const;

	void SyncChainExecution(
		UEdGraphPin* StartExecOutPin,
		bool bIsComputeChain,
		const TMap<FGuid, FVariableLookupInfo>& VariableLookup,
		TArray<int32>& OutExecutionOrder,
		TArray<FComposableCameraExecEntry>& OutFullExecChain) const;

	void SyncPhase_RebuildVariableNodeRecords(const TArray<UComposableCameraVariableGraphNode*>& VariableGraphNodes);

	void SyncPhase_MigrateExposedParameters(
		const TMap<int32, UComposableCameraCameraNodeBase*>& OldIndexToTemplate,
		const TMap<const UComposableCameraCameraNodeBase*, int32>& TemplateToNewIndex);

	static void SyncChainPinOverrides(
		const TArray<UComposableCameraNodeGraphNode*>& ChainNodes,
		TArray<FComposableCameraNodeTemplatePinOverrides>& OutOverrides);

	// RebuildFromTypeAsset phases & shared chain helpers
	void RebuildPhase_RemoveAllGraphNodes();

	template <typename TSentinelNode>
	TSentinelNode* CreateSentinelGraphNode(const FVector2D& Position);

	template <typename TNodeTemplate>
	void RebuildChainGraphNodes(
		TConstArrayView<TObjectPtr<TNodeTemplate>> Templates,
		TConstArrayView<FGuid> SavedGuids,
		TConstArrayView<FVector2D> SavedPositions,
		TConstArrayView<FComposableCameraNodeTemplatePinOverrides> SavedOverrides,
		bool bIsCompute,
		float FallbackY,
		TArray<UComposableCameraNodeGraphNode*>& OutCreatedGraphNodes);

	static void RebuildChainPinConnections(
		TConstArrayView<FComposableCameraPinConnection> Connections,
		const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes);

	void RebuildPhase_RestoreVariableGraphNodes(
		const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes,
		const TArray<UComposableCameraNodeGraphNode*>& CreatedComputeGraphNodes,
		TMap<FGuid, UComposableCameraVariableGraphNode*>& OutVariableNodeGuidToGraphNode,
		TMap<FGuid, UComposableCameraVariableGraphNode*>& OutVariableGuidToSetGraphNode);

	static void RebuildChainExecution(
		UEdGraphPin* StartExecOutPin,
		UEdGraphPin* OptionalOutputExecInPin,
		TConstArrayView<FComposableCameraExecEntry> FullExecChain,
		TConstArrayView<int32> LegacyExecutionOrder,
		const TArray<UComposableCameraNodeGraphNode*>& CreatedGraphNodes,
		const TMap<FGuid, UComposableCameraVariableGraphNode*>& VariableNodeGuidToGraphNode,
		const TMap<FGuid, UComposableCameraVariableGraphNode*>& VariableGuidToSetGraphNode);
};

/**
 * RAII helper that brackets a Details-panel property-change lambda so every
 * transitively triggered NotifyGraphChanged is coalesced into a single
 * SyncToTypeAsset call when the outermost scope unwinds.
 */
struct COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraDetailsRebuildScope
{
	FComposableCameraDetailsRebuildScope(UComposableCameraNodeGraph* InGraph);
	~FComposableCameraDetailsRebuildScope();

	FComposableCameraDetailsRebuildScope(const FComposableCameraDetailsRebuildScope&) = delete;
	FComposableCameraDetailsRebuildScope& operator=(const FComposableCameraDetailsRebuildScope&) = delete;

private:
	TWeakObjectPtr<UComposableCameraNodeGraph> Graph;
};
