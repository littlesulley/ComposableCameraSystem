// Copyright 2026 Sulley. All Rights Reserved.

#include "ComposableCameraSystemModule.h"

#include "Cameras/ComposableCameraCameraBase.h"
#include "Debug/ComposableCameraDebugPanel.h"
#include "Debug/ComposableCameraLogCapture.h"
#include "Debug/ComposableCameraShotZoneOverlay.h"
#include "Debug/ComposableCameraViewportDebug.h"

#define LOCTEXT_NAMESPACE "FComposableCameraSystemModule"

DEFINE_LOG_CATEGORY(LogComposableCameraSystem)

void FComposableCameraSystemModule::StartupModule()
{
	FComposableCameraPose::StartupPostProcessPool();

#if !UE_BUILD_SHIPPING
	// Install log capture BEFORE the draw hooks so any warnings /
	// errors emitted during their registration are captured too.
	FComposableCameraLogCapture::Install();

	FComposableCameraDebugPanel::Initialize();
	FComposableCameraViewportDebug::Initialize();
	FComposableCameraShotZoneOverlay::Initialize();
#endif
}

void FComposableCameraSystemModule::ShutdownModule()
{
#if !UE_BUILD_SHIPPING
	FComposableCameraShotZoneOverlay::Shutdown();
	FComposableCameraViewportDebug::Shutdown();
	FComposableCameraDebugPanel::Shutdown();

	// Uninstall last so we still catch warnings from the shutdown paths
	// of the draw hooks. Removing from GLog prevents dangling-pointer
	// Serialize() calls if any CCS logs fire after DLL unload.
	FComposableCameraLogCapture::Uninstall();
#endif

	FComposableCameraPose::ShutdownPostProcessPool();
}

IMPLEMENT_MODULE(FComposableCameraSystemModule, ComposableCameraSystem)

#undef LOCTEXT_NAMESPACE
