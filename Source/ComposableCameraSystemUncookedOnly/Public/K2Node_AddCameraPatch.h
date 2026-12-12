// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "K2Node_ComposableCameraParameterizedBase.h"
#include "K2Node_AddCameraPatch.generated.h"

class UComposableCameraPatchTypeAsset;

/**
 * Custom K2 Node for adding a Camera Patch from a Patch Type Asset with opt-in
 * dynamic Blueprint parameter and variable override pins.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API UK2Node_AddCameraPatch : public UK2Node_ComposableCameraParameterizedBase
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

private:
	/** The Patch type asset this node is configured for. Stored for serialization/reconstruction. */
	UPROPERTY()
	TObjectPtr<UComposableCameraPatchTypeAsset> CachedPatchAsset;

public:
	// Well-Known Pin Names
	static const FName PN_PlayerIndex;
	static const FName PN_PatchAsset;
	static const FName PN_ContextName;
	static const FName PN_Params;
	static const FName PN_ReturnValue;
};
