// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "K2Node_ComposableCameraParameterizedBase.h"
#include "K2Node_AddWorldCameraPatch.generated.h"

class UComposableCameraPatchTypeAsset;

/**
 * Custom K2 Node for triggering a radially distance-attenuated spatial Camera Patch
 * (e.g. explosion / impact shake) across local players with typed exposed parameter pins.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API UK2Node_AddWorldCameraPatch : public UK2Node_ComposableCameraParameterizedBase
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
	void EnsurePatchOutputs();

	UPROPERTY()
	TObjectPtr<UComposableCameraPatchTypeAsset> CachedPatchAsset;

public:
	static const FName PN_PatchAsset;
	static const FName PN_Epicenter;
	static const FName PN_InnerRadius;
	static const FName PN_OuterRadius;
	static const FName PN_Falloff;
	static const FName PN_bOrientTowardsEpicenter;
	static const FName PN_Params;
	static const FName PN_ReturnValue;
	static const FName PN_PatchHandles;
};
