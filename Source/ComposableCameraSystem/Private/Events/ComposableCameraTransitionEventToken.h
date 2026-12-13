// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "Events/ComposableCameraEvents.h"

class AComposableCameraPlayerCameraManager;
class UComposableCameraEvaluationTree;
struct FComposableCameraEvaluationTreeInnerNodeWrapper;

/** A COW copy may finish while another path is still frozen. Only the first terminal result wins. */
struct FComposableCameraTransitionEventToken
{
	static void Start(
		UComposableCameraEvaluationTree& Tree,
		FComposableCameraEvaluationTreeInnerNodeWrapper& Inner,
		UComposableCameraInstance* Source,
		UComposableCameraInstance* Target);

	void Finish(bool bCompleted);
	~FComposableCameraTransitionEventToken();

private:
	TWeakObjectPtr<AComposableCameraPlayerCameraManager> Owner;
	FComposableCameraQueuedEvent Record;
};
