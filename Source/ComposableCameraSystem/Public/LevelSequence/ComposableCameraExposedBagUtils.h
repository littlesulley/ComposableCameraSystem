// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "StructUtils/PropertyBag.h"

class UEnum;
class UScriptStruct;
struct FComposableCameraParameterBlock;
struct FInstancedPropertyBag;

namespace UE::ComposableCameras::ExposedBag
{
	/**
	 * Build a single FPropertyBagPropertyDesc and, if the pin type is
	 * representable in a property bag, append it to OutDescs. Returns false for
	 * types we intentionally skip (currently just Delegate).
	 *
	 * The descriptor's PropertyFlags include CPF_Edit | CPF_Interp. CPF_Interp
	 * is what Sequencer's FindPropertySetter checks to decide whether the leaf
	 * is keyable. Without it CanKeyProperty returns false on every leaf and
	 * any track-editor parameter menu collapses. The flag propagates onto the
	 * dynamic FProperty that UPropertyBag::GetOrCreateFromDescs creates.
	 *
	 * Centralised here so both the LS Component (FComposableCameraTypeAssetReference)
	 * and the Patch Section (UMovieSceneComposableCameraPatchSection) use the
	 * exact same descriptor shape. Divergence there would mean only one of the
	 * two surfaces is keyable in Sequencer.
	 */
	COMPOSABLECAMERASYSTEM_API bool AddDescIfSupported(
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		TArray<FPropertyBagPropertyDesc>& OutDescs,
		const FInstancedPropertyBag* ExistingBag = nullptr);

	/**
	 * Copy a single bag value (keyed by Name) into OutBlock via the matching
	 * FComposableCameraParameterBlock typed setter. If TargetBlockName is set,
	 * stores under TargetBlockName instead of Name. If the bag has no value
	 * for Name, the block is left untouched and the camera will fall back to
	 * the node's authored default during ApplyParameterBlock.
	 */
	COMPOSABLECAMERASYSTEM_API void CopyBagValueIntoBlock(
		const FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		FComposableCameraParameterBlock& OutBlock,
		FName TargetBlockName = NAME_None);

	/** Returns true when Desc's stored bag type and metadata match the requested pin type. */
	COMPOSABLECAMERASYSTEM_API bool MatchesPinType(
		const FPropertyBagPropertyDesc& Desc,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType);

	/**
	 * Ensure Bag contains a property named Name matching (PinType, StructType, EnumType)
	 * and populate it from ValueString using the canonical ApplyStringValue parser.
	 * Empty ValueString leaves the typed property default-initialized and succeeds.
	 */
	COMPOSABLECAMERASYSTEM_API bool SetBagValueFromString(
		FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		const FString& ValueString,
		FString* OutError = nullptr);

	/**
	 * Export a typed property from Bag into Unreal's ExportText string format
	 * (or asset path / "None" for Object/Actor, or enum entry name for Enum).
	 * Returns false if Name is missing or its stored type does not match.
	 */
	COMPOSABLECAMERASYSTEM_API bool CopyBagValueToString(
		const FInstancedPropertyBag& Bag,
		FName Name,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		FString& OutString);
}
