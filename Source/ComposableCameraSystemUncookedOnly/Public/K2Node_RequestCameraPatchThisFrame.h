// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "K2Node_ComposableCameraParameterizedBase.h"
#include "K2Node_RequestCameraPatchThisFrame.generated.h"

class UComposableCameraPatchTypeAsset;

/**
 * Custom K2 Node for frame-polled continuous Camera Patches (inspired by GameplayCameras'
 * RequestCameraShakeThisFrame). Call every tick while a continuous shake/overlay should run;
 * stopping calls automatically fades the Patch out via ExitDuration with zero handle management.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API UK2Node_RequestCameraPatchThisFrame : public UK2Node_ComposableCameraParameterizedBase
{
	GENERATED_BODY()

public:
	// UEdGraphNode Interface
	virtual void AllocateDefaultPins() override;
	virtual FText GetTooltipText() const override;
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override;
	virtual FLinearColor GetNodeTitleColor() const override;
	virtual void PinDefaultValueChanged(UEdGraphPin* Pin) override;
	virtual void PinConnectionListChanged(UEdGraphPin* Pin) override;

	// UK2Node Interface
	virtual void GetMenuActions(FBlueprintActionDatabaseRegistrar& ActionRegistrar) const override;
	virtual FText GetMenuCategory() const override;
	virtual void ExpandNode(FKismetCompilerContext& CompilerContext, UEdGraph* SourceGraph) override;

protected:
	// UK2Node_ComposableCameraParameterizedBase Interface
	virtual UComposableCameraTypeAsset* GetParameterSourceAsset() const override;
	virtual void RecoverParameterSourceAssetFromOldPins(const TArray<UEdGraphPin*>& OldPins) override;
	virtual void GetFixedInputPinNames(TArray<FName, TInlineAllocator<8>>& OutFixedInputNames) const override;
	virtual void OnPrePostLoadParameterSetup() override;
	virtual FText GetContextMenuSectionLabel() const override;
	virtual FText GetAssetKindDisplayName() const override;

private:
	void OnPatchAssetChanged();

	UPROPERTY()
	TObjectPtr<UComposableCameraPatchTypeAsset> CachedPatchAsset;

public:
	static const FName PN_PlayerIndex;
	static const FName PN_PatchAsset;
	static const FName PN_ContextName;
	static const FName PN_bGlobalPatch;
	static const FName PN_Params;
};
