// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Templates/Function.h"

class UComposableCameraInstance;
class UComposableCameraTypeAsset;

namespace UE::ComposableCameras
{
	COMPOSABLECAMERASYSTEM_API void ConstructCameraFromTypeAsset(
		UComposableCameraInstance* Camera,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock);

	COMPOSABLECAMERASYSTEM_API void ConstructCameraFromTypeAsset(
		UComposableCameraInstance* Camera,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock,
		TFunctionRef<void(UComposableCameraInstance*)> PreInitializeNodeCallback);
}
