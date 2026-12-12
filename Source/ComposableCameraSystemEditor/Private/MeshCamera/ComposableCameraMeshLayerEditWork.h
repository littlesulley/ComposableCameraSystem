// Copyright 2026 Sulley. All Rights Reserved.
#pragma once
#include "Async/Async.h"
#include "Async/Future.h"
#include "Misc/QueuedThreadPool.h"
#include <type_traits>

namespace UE::ComposableCamera::MeshEditor
{
	void StartupMeshLayerEditWork();
	FQueuedThreadPool* TryGetMeshLayerEditPool();
	FQueuedThreadPool& GetMeshLayerEditPool();
	void ShutdownMeshLayerEditWork();
	/** Native computation and retirement share a module-owned pool. Close cancels; unload joins. */
	template<typename Callable>
	auto AsyncMeshLayerEdit(Callable&& Work)
	{
		using ResultType = std::decay_t<decltype(Forward<Callable>(Work)())>;
		if (FQueuedThreadPool* Pool = TryGetMeshLayerEditPool())
		{
			return AsyncPool(*Pool, Forward<Callable>(Work));
		}
		// After shutdown, execute inline synchronously so retired snapshots free cleanly
		// without respawning worker threads after module unload.
		TPromise<ResultType> Promise;
		if constexpr (std::is_void_v<ResultType>)
		{
			Forward<Callable>(Work)();
			Promise.SetValue();
		}
		else
		{
			Promise.SetValue(Forward<Callable>(Work)());
		}
		return Promise.GetFuture();
	}
}
