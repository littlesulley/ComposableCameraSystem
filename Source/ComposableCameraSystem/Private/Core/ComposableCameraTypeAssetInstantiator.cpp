// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraTypeAssetInstantiator.h"

#include "Core/ComposableCameraInstance.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "UObject/UObjectGlobals.h"

namespace UE::ComposableCameras
{
	void ConstructCameraFromTypeAsset(
		UComposableCameraInstance* Camera,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock)
	{
		auto NoPreInitializeCallback = [](UComposableCameraInstance*) {};
		ConstructCameraFromTypeAsset(Camera, TypeAsset, ParameterBlock, NoPreInitializeCallback);
	}

	void ConstructCameraFromTypeAsset(
		UComposableCameraInstance* Camera,
		UComposableCameraTypeAsset* TypeAsset,
		const FComposableCameraParameterBlock& ParameterBlock,
		TFunctionRef<void(UComposableCameraInstance*)> PreInitializeNodeCallback)
	{
		if (!Camera || !TypeAsset)
		{
			return;
		}

		{
			const FString AssetName = TypeAsset->GetName();
			const FName DesiredName(*FString::Printf(TEXT("Camera_%s"), *AssetName));
			const FName UniqueName = MakeUniqueObjectName(Camera->GetOuter(), Camera->GetClass(), DesiredName);
			Camera->Rename(*UniqueName.ToString(), nullptr, REN_DontCreateRedirectors | REN_NonTransactional);
		}

		Camera->GetEvaluator().BuildFromTypeAsset(
			TypeAsset,
			ParameterBlock,
			[Camera, &PreInitializeNodeCallback](FComposableCameraEvaluator&)
			{
				PreInitializeNodeCallback(Camera);
			});
	}
}
