// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "Core/ComposableCameraEvaluator.h"
#include "GameFramework/Actor.h"
#include "Nodes/ComposableCameraReceivePivotActorNode.h"

namespace UE::ComposableCameras::Private
{
	// Resolve the actor actually sampled by the upstream node. Called only during a handoff
	// (source at activation, destination on its first tick after the upstream outputs are written).
	// Follow the compiled wires, never the editor graph or an assumed "PivotActor" parameter.
	inline const AActor* ResolvePivotTransferTarget(const FComposableCameraNodeEvaluator& Node,
		const AActor* StandaloneVelocityActor = nullptr)
	{
		const FComposableCameraEvaluator* Camera = Node.GetOwningEvaluator();
		const FComposableCameraRuntimeDataBlock* Block = Node.GetDataBlock();
		if (!Camera || !Block)
		{
			return nullptr;
		}

		static const FName PivotPosition(TEXT("PivotPosition"));
		static const FName PivotActorOut(TEXT("PivotActor_Out"));
		int32 Index = Node.GetRuntimeNodeIndex();
		for (int32 Remaining = Camera->GetNumCameraNodeSlots(); Remaining > 0; --Remaining)
		{
			const int32* Wire = Block->InputPinSourceOffsets.Find({ Index, PivotPosition });
			if (!Wire)
			{
				return Index == Node.GetRuntimeNodeIndex() ? StandaloneVelocityActor : nullptr;
			}
			int32 Effective = INDEX_NONE;
			if (!Block->ResolveEffectiveInputPinOffset(Index, PivotPosition, Effective) || Effective != *Wire)
			{
				return nullptr;
			}
			const FComposableCameraPinKey* Output = Block->OutputPinOffsets.FindKey(*Wire);
			if (!Output || Output->PinName != PivotPosition || Camera->IsCameraNodeMuted(Output->NodeIndex))
			{
				return nullptr;
			}
			Index = Output->NodeIndex;
			const FComposableCameraNodeEvaluator* Parent = Camera->GetCameraNodeEvaluator(Index);
			if (!Parent || Parent->IsTornDown())
			{
				return nullptr;
			}
			if (Parent->GetNodeClass() == UComposableCameraReceivePivotActorNode::StaticClass())
			{
				return Block->ReadOutputPin<AActor*>(Index, PivotActorOut);
			}
		}
		return nullptr;
	}
}
