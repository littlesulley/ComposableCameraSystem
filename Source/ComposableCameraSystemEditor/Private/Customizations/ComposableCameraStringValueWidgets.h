// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Widgets/SWidget.h"

class UEnum;
class UScriptStruct;

/**
 * Shared string-backed Slate value editors (Bool, Int32, Float, Double,
 * Vector2D/3D/4, Rotator, Transform, Name, Enum, Text) with per-spinner drag
 * caching so interactive drags never trigger mid-gesture Details rebuilds.
 */
namespace ComposableCameraStringValueWidgets
{
	using FGetStringFn = TFunction<FString()>;
	using FSetStringFn = TFunction<void(const FString&)>;

	TSharedRef<SWidget> BuildTypedStringValueWidget(
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		FGetStringFn GetString,
		FSetStringFn SetString,
		const FText& UnsupportedObjectText,
		const FText& UnsupportedDelegateText,
		const FText& MissingEnumText);

	TSharedRef<SWidget> BuildTransformStringValueWidget(
		FGetStringFn GetString,
		FSetStringFn SetString);
}
