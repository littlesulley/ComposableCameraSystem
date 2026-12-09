// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Utils/ComposableCameraActorInputSource.h"
#include "ComposableCameraCameraNodeBase.h"
#include "ComposableCameraReceivePivotActorNode.generated.h"

class USkeletalMeshComponent;

/**
 * Reads a pivot actor's location and publishes it as the pivot position for downstream nodes.
 * This node runs every tick.
 */
UCLASS(NotBlueprintable, ClassGroup = ComposableCameraSystem, meta = (ToolTip = "Reads a pivot actor's location and publishes it as the pivot position for downstream nodes."))
class COMPOSABLECAMERASYSTEM_API UComposableCameraReceivePivotActorNode
	: public UComposableCameraCameraNodeBase
{
	GENERATED_BODY()

public:
	UComposableCameraReceivePivotActorNode() { PaletteCategory = TEXT("Pivot"); }
	COMPOSABLECAMERASYSTEM_DECLARE_CAMERA_NODE_EVALUATOR()
	
public:
	virtual void OnInitialize_Implementation() override;
	virtual void OnTickNode_Implementation(float DeltaTime, const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose) override;
	virtual void GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const override;

	// Overrides the Pivot component of the pose from an external actor. If the
	// upstream has a meaningful pivot already, this node discards it. Legitimate
	// use in a Patch (e.g. "retarget to a different actor for a moment") but
	// worth flagging as an author confirmation.
	virtual EComposableCameraNodePatchCompatibility GetPatchCompatibility_Implementation() const override
	{
		return EComposableCameraNodePatchCompatibility::CompatibleWithCaveat;
	}

#if !UE_BUILD_SHIPPING
	virtual void DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override;
#endif

public:
	// Selects whether the pivot actor is the controller's controlled pawn or
	// the explicitly supplied PivotActor.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters)
	EComposableCameraActorInputSource PivotActorSource { EComposableCameraActorInputSource::ExplicitActor };

	// Actor whose location is published as the pivot position. Typically driven
	// at runtime via a context parameter (e.g. the player pawn); kept as a
	// UPROPERTY so the Details panel renders a proper object picker and an
	// authored default is available when unwired.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "PivotActorSource == EComposableCameraActorInputSource::ExplicitActor", EditConditionHides))
	TObjectPtr<AActor> PivotActor;

	// Whether to use a bone as the target pivot point.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters)
	bool bUseBoneForPivot { false };

	// If use bone, specify the bone name. If we cannot find such a bone, will use the pivot actor's root position.
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = InputParameters, meta = (EditCondition = "bUseBoneForPivot == true"))
	FName BoneName;

private:
	// Cached SkelMesh on the currently-resolved PivotActor. TWeakObjectPtr
	// (not raw, not UPROPERTY). PivotActor is an input pin and can change
	// every frame, and the SkelMesh component on that actor can be
	// destroyed / re-spawned independently. Tick / DrawNodeDebug must
	// IsValid()-check before deref. Resolution happens lazily in Tick when
	// the active PivotActor differs from `LastResolvedPivotActor`.
	TWeakObjectPtr<USkeletalMeshComponent> SkeletalMeshComponentForPivotActor;
	TWeakObjectPtr<AActor> LastResolvedPivotActor;
	TWeakObjectPtr<AActor> LastEffectivePivotActor;
	FVector LastValidPivotPosition { FVector::ZeroVector };
	bool bHasValidPivotPosition { false };
};
