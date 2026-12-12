// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "ComposableCameraSubGraphNode.generated.h"

class UComposableCameraTypeAsset;

/**
 * Reusable sub-graph (Camera Prefab) node that executes an embedded UComposableCameraTypeAsset
 * inline (`InputPose -> ChildEvaluator -> OutPose`) with zero Actor or UObject node allocations.
 *
 * - Automatically projects the referenced SubGraphAsset's ExposedParameters and ExposedVariables
 *   as typed input pins on this node.
 * - Any ExposedVariable written via a `Set Variable` node inside SubGraphAsset is additionally
 *   projected as a typed output pin on this node so reusable data-shaping sub-graphs (e.g.
 *   `ReceivePivotActor -> PivotOffset -> PivotDamping -> Set DampedPivot`) can feed downstream nodes.
 * - Cycle and depth validation rejects direct (`A -> A`) and transitive (`A -> B -> A`) recursion
 *   at build time while permitting diamond DAG reuse (`A -> {B, C} -> D`).
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem,
	meta = (DisplayName = "Sub-Graph (Camera Prefab)", ToolTip = "Executes a reusable Camera Type Asset sub-graph inline, forwarding exposed parameters and variables."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraSubGraphNode : public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	static constexpr int32 MaxNestingDepth = 8;

	UComposableCameraSubGraphNode();
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()

	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;
	virtual EComposableCameraNodeLevelSequenceCompatibility GetLevelSequenceCompatibility_Implementation() const override;
	virtual EComposableCameraNodePatchCompatibility GetPatchCompatibility_Implementation() const override;

	/**
	 * Validate that embedding CandidateSubGraph inside OptionalRootOwner introduces neither a cycle
	 * along any active recursion spine nor a nesting depth exceeding MaxNestingDepth.
	 * Permits diamond DAG reuse where two sibling SubGraphNodes reference the same child asset.
	 */
	static bool ValidateSubGraphHierarchy(
		const UComposableCameraTypeAsset* OptionalRootOwner,
		const UComposableCameraTypeAsset* CandidateSubGraph,
		FText& OutErrorMessage);

public:
	/** Reusable Camera Type Asset (or Patch Type Asset) executed inline by this node. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "SubGraph", meta = (NoPinExposure))
	TObjectPtr<UComposableCameraTypeAsset> SubGraphAsset = nullptr;
};
