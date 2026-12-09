// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

/**
 * Runtime in-viewport frosted-glass debug HUD for the Composable Camera System.
 *
 * Toggled via `CCS.Debug.Panel 0|1` (and `CCS.Debug.Panel.PoseHistory 0|1` for
 * the right-side pose-history sparklines). When enabled, mounts a lightweight
 * hit-test-invisible `SLeafWidget` overlay onto each active `UGameViewportClient`
 * and paints floating rounded frosted-glass islands directly in `OnPaint`:
 *   1. Current Pose              — Tabular Pos / Rot / FOV / Aspect (+ Lens when active)
 *   2. Context Stack & BlendTree — Live context stack + binary evaluation tree with inline S-curves
 *   3. Running Camera · Nodes    — Unified execution-order node list, pin outputs, and variables
 *   4. Active Overlays           — Active Actions, Modifiers, Patches, and Warnings (auto-hidden when empty)
 *   5. Gizmo Legend              — Active 3D viewport gizmo color swatches (when `CCS.Debug.Viewport` is on)
 *
 * Automatically flows overflow islands into a second column on short viewports,
 * falling back to `CCS.Debug.Panel.Page` pagination on ultra-compact screens.
 * Frosted background blur can be toggled independently via `CCS.Debug.Panel.Blur 0|1`.
 *
 * When disabled (`CCS.Debug.Panel 0` and `CCS.Debug.Panel.PoseHistory 0`), no Slate
 * widgets remain mounted in the viewport overlay, incurring zero Prepass or Paint cost.
 * Stripped completely in Shipping builds (`#if !UE_BUILD_SHIPPING`).
 */
class COMPOSABLECAMERASYSTEM_API FComposableCameraDebugPanel
{
public:
	/** Install the viewport overlay lifecycle hook. Idempotent. */
	static void Initialize();

	/** Remove all mounted viewport overlays and unregister hooks. Idempotent. */
	static void Shutdown();
};
