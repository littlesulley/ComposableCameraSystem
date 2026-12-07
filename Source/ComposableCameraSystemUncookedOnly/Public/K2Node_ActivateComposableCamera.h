// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "K2Node_ComposableCameraParameterizedBase.h"
#include "K2Node_ActivateComposableCamera.generated.h"

class UComposableCameraTypeAsset;

/**
 * Custom K2 Node for activating a camera from a Camera Type Asset with opt-in
 * dynamic Blueprint parameter and variable override pins.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEMUNCOOKEDONLY_API UK2Node_ActivateComposableCamera : public UK2Node_ComposableCameraParameterizedBase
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
	virtual void PostPlacedNewNode() override;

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
	virtual UClass* GetExpectedReturnValueClass() const override;
	virtual FName GetReturnValuePinName() const override { return PN_ReturnValue; }

private:
	void OnCameraTypeAssetChanged();

private:
	/** The camera type asset this node is configured for. Stored for serialization/reconstruction. */
	UPROPERTY()
	TObjectPtr<UComposableCameraTypeAsset> CachedTypeAsset;

	/** M1 migration flag preserving legacy pre-opt-in override layouts on first load. */
	UPROPERTY()
	bool bUserOverridesInitialized = false;

public:
	// Well-Known Pin Names
	static const FName PN_PlayerIndex;
	static const FName PN_CameraTypeAsset;
	static const FName PN_ContextName;
	static const FName PN_TransitionOverride;
	static const FName PN_ActivationParams;
	static const FName PN_ReturnValue;
};
