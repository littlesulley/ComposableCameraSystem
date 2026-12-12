// Copyright 2026 Sulley. All Rights Reserved.
#include "MeshCamera/ComposableCameraMeshLayerEditWork.h"
#include "HAL/PlatformMisc.h"
#include <atomic>

namespace UE::ComposableCamera::MeshEditor
{
	namespace
	{
		TUniquePtr<FQueuedThreadPool> EditPool;
		std::atomic<bool> GEditWorkShutDown{ false };
	}
	void StartupMeshLayerEditWork()
	{
		check(IsInGameThread());
		GEditWorkShutDown.store(false, std::memory_order_release);
	}
	FQueuedThreadPool* TryGetMeshLayerEditPool()
	{
		if (GEditWorkShutDown.load(std::memory_order_acquire))
		{
			return nullptr;
		}
		if (!EditPool)
		{
			if (!IsInGameThread())
			{
				return nullptr;
			}
			EditPool.Reset(FQueuedThreadPool::Allocate());
			const int32 NumWorkers = FMath::Clamp(FPlatformMisc::NumberOfWorkerThreadsToSpawn(), 4, 8);
			const bool bCreated = EditPool->Create(NumWorkers, 0, TPri_Normal, TEXT("CCSMeshEdit"));
			checkf(bCreated, TEXT("Cannot create Mesh Layer editor work pool"));
		}
		return EditPool.Get();
	}
	FQueuedThreadPool& GetMeshLayerEditPool()
	{
		FQueuedThreadPool* Pool = TryGetMeshLayerEditPool();
		checkf(Pool != nullptr, TEXT("Mesh Layer editor work pool requested after shutdown or off game thread"));
		return *Pool;
	}
	void ShutdownMeshLayerEditWork()
	{
		check(IsInGameThread());
		GEditWorkShutDown.store(true, std::memory_order_release);
		if (EditPool) { EditPool->Destroy(); EditPool.Reset(); }
	}
}
