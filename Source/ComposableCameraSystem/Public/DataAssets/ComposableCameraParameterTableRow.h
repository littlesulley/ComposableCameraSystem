// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Engine/DataTable.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "StructUtils/PropertyBag.h"
#include "ComposableCameraParameterTableRow.generated.h"

class UComposableCameraTypeAsset;
class UComposableCameraTransitionDataAsset;
struct FComposableCameraParameterBlock;

/**
 * Bag of serialized per-parameter values, keyed by the exposed parameter's
 * FName. Exists as a dedicated USTRUCT (rather than a naked TMap field on the
 * row) so the editor module can register an IPropertyTypeCustomization for it.
 *
 * WHY THIS WRAPPER EXISTS: UE's FStructureDetailsView. The panel used by the
 * DataTable editor to edit a row. Does NOT invoke IPropertyTypeCustomization
 * at the ROOT struct level. It only applies customizations to child struct
 * properties. If we customized FComposableCameraParameterTableRow directly,
 * the customization would never fire for DataTable row editing. Wrapping the
 * parameter map in this sub-struct gives us a child property that the details
 * view will route through our customization, and from there we walk up to
 * the parent row to find the sibling CameraType.
 *
 * At runtime, code reads Row.Parameters.Values directly. This struct exists
 * purely to give the editor a customization hook.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraExposedParameterValues
{
	GENERATED_BODY()

	/**
	 * Sparse typed override storage backed by UE's FInstancedPropertyBag.
	 * Only overridden parameters exist as properties in this bag; absent entries
	 * fall back to the selected CameraType / ActionTemplate defaults.
	 */
	UPROPERTY(EditAnywhere, Category = "Camera")
	FInstancedPropertyBag PropertyBag;

	/**
	 * Legacy string-serialized parameter overrides retained for backward
	 * compatibility with existing DataTable / MeshProfile assets. New editor
	 * writes populate PropertyBag and clear the corresponding key here.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	TMap<FName, FString> Values;

	/** True when PropertyBag holds an override for Name matching the requested pin type. */
	bool HasTypedValue(
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType = nullptr,
		const UEnum* EnumType = nullptr) const;

	/** True when either PropertyBag or legacy Values contains an override for Name. */
	bool HasAnyOverride(FName Name) const;

	/** True when neither PropertyBag nor legacy Values contains any entries. */
	bool IsEmpty() const;

	/** Overlay any overridden entries onto an existing parameter block built for TypeAsset. */
	void ApplyOverridesToTypeParameterBlock(
		const UComposableCameraTypeAsset& TypeAsset,
		FComposableCameraParameterBlock& InOutParameters,
		const FString& SourceDescription) const;

	/** Overlay any overridden entries onto an existing parameter block built for ActionAsset. */
	void ApplyOverridesToActionParameterBlock(
		const class UComposableCameraActionTypeAsset& ActionAsset,
		FComposableCameraParameterBlock& InOutParameters) const;
};

/**
 * DataTable row describing a camera-type activation. One row = one callable
 * "camera preset": the camera type to activate, the context to activate into,
 * an optional transition override, pose preservation, and the serialized values
 * for each exposed parameter on that type.
 *
 * Parameter values are stored as strings inside FComposableCameraExposedParameterValues
 * (see the rationale above that struct for why there's a wrapper). At activation
 * time, each entry is parsed by FComposableCameraParameterBlock::ApplyStringValue
 * using the type info from the selected CameraType's GetExposedParameters().
 * This keeps the row schema fixed (one USTRUCT for the whole DataTable) while
 * still allowing each row to carry whatever parameter set its selected camera
 * type happens to declare.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraParameterTableRow : public FTableRowBase
{
	GENERATED_BODY()

	/** The camera type this row activates. Soft-referenced so DataTable assets
	 *  don't force-load every camera type in the project at boot. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	TSoftObjectPtr<UComposableCameraTypeAsset> CameraType;

	/** Context to activate into. If NAME_None, the active context is used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera",
		meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames"))
	FName ContextName;

	/** Optional transition override. If null, the type asset's default
	 *  transition is used. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	TSoftObjectPtr<UComposableCameraTransitionDataAsset> TransitionOverride;

	/** Optional exit transition override used when popping a temporary context (e.g. exiting a Mesh Camera Layer). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	TSoftObjectPtr<UComposableCameraTransitionDataAsset> ExitTransitionOverride;

	/** Activation parameters forwarded to the context stack when this row is
	 *  used. Contains pose preservation, initial transform, transient settings,
	 *  etc.. Identical to the struct exposed on the K2 node. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	FComposableCameraActivateParams ActivationParams;

	/**
	 * Per-parameter values for this row's CameraType. The wrapper struct
	 * exists so the editor can hang an IPropertyTypeCustomization off it - customizations do not fire at the root of FStructureDetailsView, only
	 * on child struct properties.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (DisplayName = "Exposed Parameters"))
	FComposableCameraExposedParameterValues Parameters;

	/**
	 * Build the typed runtime parameter block represented by this row.
	 *
	 * Shared by DataTable activation and any asset that embeds this row schema
	 * (for example an Mesh Profile). Row overrides are parsed first; missing
	 * values fall back to CameraType defaults. Parse failures also attempt the
	 * corresponding type-asset default before leaving the slot unset.
	 *
	 * @param TypeAsset Resolved CameraType used for parameter type information.
	 * @param OutParameters Fresh output block. Existing contents are cleared.
	 * @param SourceDescription Human-readable source used by diagnostic logs.
	 */
	void BuildParameterBlock(
		const UComposableCameraTypeAsset& TypeAsset,
		FComposableCameraParameterBlock& OutParameters,
		const FString& SourceDescription) const;
};
