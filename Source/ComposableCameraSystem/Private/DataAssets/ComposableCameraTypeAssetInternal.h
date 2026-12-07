// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraNodePinTypes.h"

struct FComposableCameraParameterBlock;
struct FComposableCameraRuntimeDataBlock;
struct FComposableCameraInternalVariable;
class UScriptStruct;

namespace ComposableCameraTypeAssetPrivate
{
	/** Import complete values through canonical object slots; raw copies are POD-only. */
	bool CopyParameterIntoByteSlot(
		const FComposableCameraParameterBlock& Parameters,
		FName Name,
		FComposableCameraRuntimeDataBlock& DataBlock,
		int32 Offset,
		int32 Size,
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType);

	/** Populate a runtime data block byte slot from an internal/exposed variable's initial value. */
	void ApplyInitialValueToSlot(
		const FComposableCameraInternalVariable& Var,
		FComposableCameraRuntimeDataBlock& DataBlock,
		int32 Offset,
		int32 DestSize,
		const TCHAR* OwnerName);
}
