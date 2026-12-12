// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/SphereComponent.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Patches/ComposableCameraShakeSourceComponent.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraPatchOwnershipTest,
	"ComposableCameraSystem.Patches.MeshAndShakeSourceOwnership",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraPatchOwnershipTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Game, false);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
	World->InitializeActorsForPlay(FURL());
	World->BeginPlay();
	APlayerController* PC = World->SpawnActor<APlayerController>();
	AComposableCameraPlayerCameraManager* PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
	PC->PlayerCameraManager = PCM;
	PCM->InitializeFor(PC);
	ON_SCOPE_EXIT
	{
		PC->PlayerCameraManager = nullptr;
		GEngine->DestroyWorldContext(World);
		World->DestroyWorld(false);
	};

	UComposableCameraPatchManager* Manager = PCM->GetGlobalPatchManager();
	TStrongObjectPtr<UComposableCameraPatchTypeAsset> Asset(NewObject<UComposableCameraPatchTypeAsset>());
	Asset->DefaultExpirationType = static_cast<uint8>(EComposableCameraPatchExpirationType::Manual);
	Asset->DefaultEnterDuration = Asset->DefaultExitDuration = 0.f;
	Asset->DefaultSingleInstancePolicy = EComposableCameraPatchSingleInstancePolicy::IgnoreIfActive;
	TStrongObjectPtr<UComposableCameraPatchHandle> External(Manager->AddPatch(Asset.Get(), {}, {}));
	if (!TestNotNull(TEXT("External patch exists"), External.Get())) return false;

	UComposableCameraMeshWorldSubsystem* Layers = World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	auto* Storage = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	auto* Profile = NewObject<UComposableCameraMeshProfile>(Storage);
	Profile->Type = EComposableCameraMeshProfileType::Patch;
	Profile->Patch.PatchAsset = Asset.Get();
	Profile->Patch.bContextScoped = false;
	FComposableCameraMeshLayerDefinition Layer;
	Layer.LayerId = FGuid::NewGuid();
	Layer.Profile = Profile;
	FComposableCameraMeshSurfaceAuthoringData Geometry;
	Geometry.Vertices.Append({ FVector3f(-50,-50,0), FVector3f(50,-50,0), FVector3f(0,50,0) });
	Geometry.Indices.Append({ 0, 1, 2 });
	Geometry.TriangleLayerIds.Add(Layer.LayerId);
	Storage->SetAuthoringData({ Layer }, Geometry);
	Storage->DispatchBeginPlay();
	USphereComponent* Floor = NewObject<USphereComponent>(Storage);
	Floor->RegisterComponentWithWorld(World);
	FHitResult Ground(Storage, Floor, FVector::ZeroVector, FVector::UpVector);
	Ground.bBlockingHit = true;
	TestTrue(TEXT("Enter the layer during the external patch's Entering phase"), Layers->UpdateMeshLayers(PC, Ground, {}));
	TestEqual(TEXT("Layer does not start a duplicate"), Manager->GetActivePatchCount(), 1);
	Layers->ClearMeshLayers(PC);
	(void)Manager->Apply(0.1f, FComposableCameraPose{});
	TestTrue(TEXT("Leaving an ignored layer preserves the external patch"), External->IsActive());
	Manager->ExpirePatch(External.Get());
	(void)Manager->Apply(0.1f, FComposableCameraPose{});

	External.Reset(Manager->AddPatch(Asset.Get(), {}, {}));
	(void)Manager->Apply(0.1f, FComposableCameraPose{});
	auto* Source = NewObject<UComposableCameraShakeSourceComponent>(Storage);
	Source->RegisterComponentWithWorld(World);
	Source->SetWorldLocation(PCM->GetCameraLocation());
	Source->ShakeConfig.PatchAsset = Asset.Get();
	TestEqual(TEXT("Ignored shake affects no player"), Source->StartCameraShake(), 0);
	Source->StopAllCameraShakes(true);
	(void)Manager->Apply(0.1f, FComposableCameraPose{});
	TestTrue(TEXT("Stopping an ignored shake preserves the external patch"), External->IsActive());
	Manager->ExpirePatch(External.Get());
	(void)Manager->Apply(0.1f, FComposableCameraPose{});
	TestEqual(TEXT("The owner can still stop the patch"), Manager->GetActivePatchCount(), 0);

	const FArrayProperty* Handles = FindFProperty<FArrayProperty>(Source->GetClass(), TEXT("ActiveHandles"));
	if (!TestNotNull(TEXT("Shake source tracks GC handles"), Handles)) return false;
	for (const auto Policy : { EComposableCameraPatchSingleInstancePolicy::RefreshAndMaxScale,
		EComposableCameraPatchSingleInstancePolicy::RestartExisting })
	{
		Asset->DefaultSingleInstancePolicy = Policy;
		for (int32 Index = 0; Index < 16; ++Index)
		{
			Source->StartCameraShake();
		}
		TestEqual(TEXT("Single-instance policy keeps one instance"), Manager->GetActivePatchCount(), 1);
		const FScriptArrayHelper ActiveHandles(Handles, Handles->ContainerPtrToValuePtr<void>(Source));
		TestEqual(TEXT("Repeated triggers retain one handle per live instance"), ActiveHandles.Num(), 1);
		Source->StopAllCameraShakes(true);
		(void)Manager->Apply(0.1f, FComposableCameraPose{});
		TestEqual(TEXT("Owned instance stops normally"), Manager->GetActivePatchCount(), 0);
	}
	return true;
}

#endif
