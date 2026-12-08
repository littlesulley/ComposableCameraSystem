// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanel.h"
#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "CanvasItem.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/GameViewportClient.h"
#include "Engine/LocalPlayer.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "Slate/SceneViewport.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"
#include "Widgets/SViewport.h"

namespace ComposableCameraDebugPanelPrivate
{
	// ---- Primitive helpers --------------------------------------------
	void DrawFilledRect(UCanvas* Canvas, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color)
	{
		FCanvasTileItem Tile(Pos, Size, Color);
		Tile.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Tile);
	}

	void DrawBorder(UCanvas* Canvas, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color, float Thickness)
	{
		FCanvasBoxItem Box(Pos, Size);
		Box.SetColor(Color);
		Box.LineThickness = Thickness;
		Canvas->DrawItem(Box);
	}

	/** Measure a string's pixel width in the given font. Empty string ->0. */
	float MeasureTextWidth(UCanvas* Canvas, UFont* Font, const FString& Text)
	{
		if (Text.IsEmpty()) { return 0.f; }
		float XL = 0.f, YL = 0.f;
		Canvas->StrLen(Font, Text, XL, YL);
		return XL;
	}

	/** Draw text at (X, Y), truncating with "..." if it would exceed MaxX pixels
	 *  on the right. Uses a binary search over the input string length so long
	 *  strings converge in O(log n * StrLen). Degenerate case (MaxX too narrow
	 *  even for "...") silently drops the line. */
	float DrawTextLineClipped(UCanvas* Canvas, UFont* Font, const FString& InText,
		float X, float Y, float MaxX, const FLinearColor& Color)
	{
		const float MaxWidth = MaxX - X;
		if (MaxWidth <= 0.f || InText.IsEmpty())
		{
			return Y + KLineH;
		}

		const float FullWidth = MeasureTextWidth(Canvas, Font, InText);
		FString Text = InText;
		if (FullWidth > MaxWidth)
		{
			static const TCHAR* Ellipsis = TEXT("...");
			const float EllipsisWidth = MeasureTextWidth(Canvas, Font, Ellipsis);
			if (EllipsisWidth >= MaxWidth)
			{
				return Y + KLineH; // not enough room for anything meaningful
			}
			// Binary search: longest prefix that still fits with "..." appended.
			int32 Lo = 0;
			int32 Hi = InText.Len();
			while (Lo < Hi)
			{
				const int32 Mid = (Lo + Hi + 1) / 2;
				const FString Candidate = InText.Left(Mid) + Ellipsis;
				if (MeasureTextWidth(Canvas, Font, Candidate) <= MaxWidth)
				{
					Lo = Mid;
				}
				else
				{
					Hi = Mid - 1;
				}
			}
			Text = InText.Left(Lo) + Ellipsis;
		}

		FCanvasTextItem Item(FVector2D(X, Y), FText::FromString(Text), Font, Color);
		Item.EnableShadow(FLinearColor::Black);
		Canvas->DrawItem(Item);
		return Y + KLineH;
	}

} // namespace ComposableCameraDebugPanelPrivate

using namespace ComposableCameraDebugPanelPrivate;

namespace
{
	// ---- Console variables ---------------------------------------------
	static TAutoConsoleVariable<int32> CVarPanelEnabled(
		TEXT("CCS.Debug.Panel"),
		0,
		TEXT("Toggle the in-viewport debug panel for ComposableCameraSystem.\n")
		TEXT("  0: disabled (draw delegate early-outs)\n")
		TEXT("  1: enabled (panel drawn every frame on every local viewport)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarPanelWidth(
		TEXT("CCS.Debug.Panel.Width"),
		0.32f,
		TEXT("Fraction of screen width occupied by the panel (clamped to 0.15-0.60)."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelPage(
		TEXT("CCS.Debug.Panel.Page"),
		0,
		TEXT("Zero-based page of debug regions when the panel exceeds viewport height."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelLegend(
		TEXT("CCS.Debug.Panel.Legend"),
		1,
		TEXT("Show the color legend region at the bottom of the debug panel.\n")
		TEXT("  0: legend region always hidden\n")
		TEXT("  1: legend shown when at least one viewport debug CVar\n")
		TEXT("     (CCS.Debug.Viewport.*) is enabled. Lists a color swatch\n")
		TEXT("     and label for each currently-drawing gizmo so the user\n")
		TEXT("     can match screen colors to node/transition names."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelWarnings(
		TEXT("CCS.Debug.Panel.Warnings"),
		1,
		TEXT("Show the Warnings region listing the most recent\n")
		TEXT("LogComposableCamera* warnings / errors captured by\n")
		TEXT("FComposableCameraLogCapture.\n")
		TEXT("  0: region always hidden\n")
		TEXT("  1: region shown when at least one entry is in the ring buffer\n")
		TEXT("     (entries age off naturally as new warnings arrive)."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelPatches(
		TEXT("CCS.Debug.Panel.Patches"),
		1,
		TEXT("Show the Patches region listing every active CameraPatch on the\n")
		TEXT("active context's Director and every Sequencer patch overlay.\n")
		TEXT("Each structured card shows source, phase, layer, Alpha/Time\n")
		TEXT("progress, and enabled expiration rules.\n")
		TEXT("  0: region always hidden\n")
		TEXT("  1: region always shown (uses '(None Tracked)' when empty)."),
		ECVF_Default);

	// ---- Module state --------------------------------------------------
	// Delegate handles for the two debug panels live down near the
	// `Initialize`/`Shutdown` implementation so the dual-channel
	// (Game + Editor) registration scheme is co-located with its
	// dedup wrapper. See the big comment block above `Initialize`.

	// ---- Pose History panel CVars --------------------------------------
	static TAutoConsoleVariable<int32> CVarPoseHistoryEnabled(
		TEXT("CCS.Debug.Panel.PoseHistory"),
		0,
		TEXT("Toggle the right-side Pose History panel.\n")
		TEXT("  0: disabled (draw delegate early-outs)\n")
		TEXT("  1: enabled. Draws 6 sparkline rows (Pos.X/Y/Z, Rot.P/Y/R)\n")
		TEXT("     showing the last ~2 seconds of pose history, plus a\n")
		TEXT("     mouse-hover scrub cursor that pops a tooltip with the\n")
		TEXT("     pose at the hovered frame."),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarPoseHistoryWidth(
		TEXT("CCS.Debug.Panel.PoseHistory.Width"),
		0.28f,
		TEXT("Fraction of screen width occupied by the Pose History panel\n")
		TEXT("(clamped to 0.15-0.50)."),
		ECVF_Default);


	// Find a ComposableCamera PCM. `UDebugDrawService::Draw`'s PC parameter is
	// nullptr on some call paths in UE 5.6 (the World-less `Draw(Flags, Canvas)`
	// overload, and some editor-PIE timings), so we fall back to scanning world
	// contexts for a PIE/Game world and grabbing its first local PC.
	static AComposableCameraPlayerCameraManager* ResolveDebugPanelPCM(UCanvas* Canvas, APlayerController* DelegatePC)
	{
		if (DelegatePC)
		{
			if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(DelegatePC->PlayerCameraManager))
			{
				return PCM;
			}
		}
		if (!GEngine) { return nullptr; }

		// Multi-client PIE / split-screen: resolve the exact UWorld and local player
		// owning this Canvas->SceneView before falling back to global world iteration.
		if (Canvas && Canvas->SceneView)
		{
			const FSceneView* SV = Canvas->SceneView;
			UWorld* ViewWorld = (SV->Family && SV->Family->Scene) ? SV->Family->Scene->GetWorld() : nullptr;
			if (ViewWorld && (ViewWorld->WorldType == EWorldType::PIE || ViewWorld->WorldType == EWorldType::Game))
			{
				if (SV->PlayerIndex != INDEX_NONE)
				{
					if (ULocalPlayer* LP = GEngine->GetLocalPlayerFromControllerId(ViewWorld, SV->PlayerIndex))
					{
						if (LP->PlayerController)
						{
							if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(LP->PlayerController->PlayerCameraManager))
							{
								return PCM;
							}
						}
					}
				}
				if (APlayerController* ViewPC = ViewWorld->GetFirstPlayerController())
				{
					if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(ViewPC->PlayerCameraManager))
					{
						return PCM;
					}
				}
			}
		}

		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (!World) { continue; }
			if (Ctx.WorldType != EWorldType::PIE && Ctx.WorldType != EWorldType::Game) { continue; }
			if (APlayerController* LocalPC = World->GetFirstPlayerController())
			{
				if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(LocalPC->PlayerCameraManager))
				{
					return PCM;
				}
			}
		}
		return nullptr;
	}

	// True if we're currently running a world where a PCM is expected to
	// exist: PIE (incl. F8-ejected PIE, which keeps the PIE world alive)
	// or a standalone Game world. Returns false in editor-idle state, so
	// the "no PCM found" banner in the main panel can stay silent when
	// the delegate fires via the `"Editor"` debug-draw channel while PIE
	// isn't running. Before dual-channel registration, this was never
	// ambiguous (the `"Game"` channel only fired when a game world was
	// active); adding the `"Editor"` channel made the distinction matter.
	static bool HasPIEOrGameWorld()
	{
		if (!GEngine) { return false; }
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if (Ctx.WorldType == EWorldType::PIE || Ctx.WorldType == EWorldType::Game)
			{
				if (Ctx.World())
				{
					return true;
				}
			}
		}
		return false;
	}

	// -----------------------------------------------------------------
	// Pose History panel (right-side, independent of main panel).
	//
	// 6 sparkline rows stacked vertically: Pos.X / Pos.Y / Pos.Z / Rot.P
	// / Rot.Y / Rot.R. Time axis is shared across all rows (left = oldest
	// of the ~2-second ring buffer, right = current frame). Each row
	// auto-normalizes its y-axis to its own min/max over the visible
	// window, so a 1 deg-yaw jitter and a 500-unit position spike both look
	// equally tall. Sparklines are about SHAPE, not absolute scale.
	//
	// Context-change markers: whenever two adjacent entries have
	// different ContextName, a thin vertical line crosses all six rows
	// at that position. Helps correlate pose spikes with context pushes.
	//
	// Mouse hover: when the mouse is inside the sparkline block, draw a
	// vertical cursor at the hovered frame's X position + a tooltip
	// block to the right (or left, if it would clip) showing the pose
	// values at that frame. No cursor when mouse is outside. Default
	// state is static sparklines only.
	// -----------------------------------------------------------------
	static constexpr float KPoseHistoryRowH       = 22.f; // per-sparkline row height
	static constexpr float KPoseHistoryLabelW     = 52.f; // left column for "Pos.X" / "Rot.Y" label
	static constexpr float KPoseHistoryValueW     = 60.f; // right column for current numeric value
	static constexpr int32 KPoseHistoryNumRows    = 6;

	static const FLinearColor CPoseHistoryLine    (0.95f, 0.88f, 0.55f, 0.95f); // warm curve
	static const FLinearColor CPoseHistoryBaseline(0.55f, 0.50f, 0.65f, 0.35f); // zero-line underlay
	static const FLinearColor CPoseHistoryContext (0.60f, 1.00f, 0.90f, 0.60f); // context-switch marker
	static const FLinearColor CPoseHistoryCursor  (1.00f, 0.60f, 0.20f, 0.95f); // hover cursor

	/** One sparkline row descriptor. Resolves an entry to the scalar
	 *  value that row tracks, plus knows how to format that scalar as a
	 *  display string. `Format` is a `TFunction` (not a printf-style
	 *  format string) because UE 5.6's `FString::Printf` requires a
	 *  `consteval` format literal. Runtime `const TCHAR*` variables are
	 *  rejected at compile time. Keeping the format call inside each
	 *  lambda keeps the literal visible to the compile-time check while
	 *  still letting per-row specs pick different widths (Position rows
	 *  use `%8.1f`, Rotation rows use `%+7.1f`). */
	struct FSparklineSpec
	{
		const TCHAR* Label;
		TFunction<float(const FComposableCameraPoseHistoryEntry&)> Extract;
		TFunction<FString(float)> Format;
	};

	/** Draw one sparkline row into a pre-computed rect.
	 *  @param RowRect     Outer bounds of the row (label + plot + value).
	 *  @param PlotLeft    Left X of the plot area.
	 *  @param PlotRight   Right X of the plot area.
	 *  @param History     Chronological history, oldest first.
	 *  @param Spec        Which scalar this row visualises.
	 *  @param HoverIdxOrNeg1  History index the mouse is over, or -1. */
	static void DrawSparklineRow(
		UCanvas* Canvas,
		UFont* BodyFont,
		const FVector2D& RowPos,
		float RowW,
		float PlotLeft,
		float PlotRight,
		const TArray<FComposableCameraPoseHistoryEntry>& History,
		const FSparklineSpec& Spec,
		int32 HoverIdxOrNeg1)
	{
		const float RowY    = RowPos.Y;
		const float PlotW   = FMath::Max(2.f, PlotRight - PlotLeft);
		const float PlotTop = RowY + 2.f;
		const float PlotBot = RowY + KPoseHistoryRowH - 2.f;
		const float PlotH   = FMath::Max(4.f, PlotBot - PlotTop);

		// Label column.
		DrawTextLineClipped(Canvas, BodyFont, Spec.Label,
			RowPos.X + 4.f, RowY + 4.f,
			RowPos.X + KPoseHistoryLabelW - 4.f, CLabel);

		if (History.Num() < 2)
		{
			// Not enough samples to draw a line. Just skip the plot,
			// keep the label visible so the layout doesn't jump on
			// startup while the ring warms up.
			return;
		}

		// Compute min/max over the history for this row's scalar.
		float MinV = FLT_MAX, MaxV = -FLT_MAX;
		for (const FComposableCameraPoseHistoryEntry& E : History)
		{
			const float V = Spec.Extract(E);
			MinV = FMath::Min(MinV, V);
			MaxV = FMath::Max(MaxV, V);
		}
		// Guard against flat-line rows. Avoid zero range so we don't
		// divide by zero; if all samples are equal, show a centered line.
		float Range = MaxV - MinV;
		if (Range < 1e-5f)
		{
			Range = 1.f;
			MinV -= 0.5f;
		}

		// Baseline (min-value horizontal line) for context. Looks like
		// a faint floor under the curve.
		DrawFilledRect(Canvas,
			FVector2D(PlotLeft, PlotBot - 1.f),
			FVector2D(PlotW, 1.f),
			CPoseHistoryBaseline);

		// Draw the polyline.
		const int32 N = History.Num();
		auto MapToXY = [&](int32 Idx) -> FVector2D
		{
			const float NormX = static_cast<float>(Idx) / static_cast<float>(N - 1);
			const float V     = Spec.Extract(History[Idx]);
			const float NormY = (V - MinV) / Range;  // 0..1 (0 = MinV at bottom)
			return FVector2D(PlotLeft + NormX * PlotW, PlotBot - NormY * PlotH);
		};

		// Two-pass fake AA: wider translucent halo + crisp opaque core.
		// FCanvasLineItem has no native AA, stacking the halo hides stair-stepping.
		const FLinearColor HaloColor =
			CPoseHistoryLine.CopyWithNewOpacity(CPoseHistoryLine.A * 0.35f);

		FVector2D Prev = MapToXY(0);
		for (int32 i = 1; i < N; ++i)
		{
			const FVector2D Cur = MapToXY(i);

			FCanvasLineItem Halo(Prev, Cur);
			Halo.SetColor(HaloColor);
			Halo.LineThickness = 2.6f;
			Canvas->DrawItem(Halo);

			FCanvasLineItem Core(Prev, Cur);
			Core.SetColor(CPoseHistoryLine);
			Core.LineThickness = 1.0f;
			Canvas->DrawItem(Core);

			Prev = Cur;
		}

		// Context-switch markers. Thin vertical lines wherever adjacent
		// entries' ContextName differs. Drawn in muted teal so they don't
		// compete with the curve.
		for (int32 i = 1; i < N; ++i)
		{
			if (History[i].ContextName != History[i - 1].ContextName)
			{
				const float NormX = static_cast<float>(i) / static_cast<float>(N - 1);
				const float MarkerX = PlotLeft + NormX * PlotW;
				DrawFilledRect(Canvas,
					FVector2D(MarkerX, PlotTop),
					FVector2D(1.f, PlotH),
					CPoseHistoryContext);
			}
		}

		// Hover cursor: a vertical line at the hovered frame. Tooltip is
		// drawn once outside this row (across all 6 rows); this function
		// only draws the cursor portion that lives in THIS row.
		if (HoverIdxOrNeg1 >= 0 && HoverIdxOrNeg1 < N)
		{
			const float NormX = static_cast<float>(HoverIdxOrNeg1) / static_cast<float>(N - 1);
			const float CursorX = PlotLeft + NormX * PlotW;
			DrawFilledRect(Canvas,
				FVector2D(CursorX, PlotTop),
				FVector2D(1.f, PlotH),
				CPoseHistoryCursor);
		}

		// Right-column current numeric value. Read from the newest
		// entry (or the hovered one if scrubbing).
		const FComposableCameraPoseHistoryEntry& DisplayEntry =
			(HoverIdxOrNeg1 >= 0 && HoverIdxOrNeg1 < N)
			? History[HoverIdxOrNeg1]
			: History.Last();
		const FString ValueStr = Spec.Format(Spec.Extract(DisplayEntry));
		DrawTextLineClipped(Canvas, BodyFont, ValueStr,
			PlotRight + 4.f, RowY + 4.f,
			RowPos.X + RowW - 4.f, CValue);
	}

	/**
	 * Resolve the mouse cursor's position in `Canvas`-local pixel coords,
	 * or return false if there's no meaningful answer.
	 *
	 * Why not `PlayerController::GetMousePosition`:
	 *   `UDebugDrawService` broadcasts delegates with PC = nullptr
	 *   (engine hardcodes it in `MulticastDelegate.Broadcast(Canvas, nullptr)`).
	 *   The PC path can still be tried via the PCM's owning controller,
	 *   but in game mode with the cursor captured, `GetMousePosition`
	 *   returns false even though the OS cursor has a position. We need
	 *   a path that works whether the cursor is captured or released.
	 *
	 * Strategy:
	 *   1. If Slate is initialized AND the game viewport widget has a
	 *      valid cached geometry, use `FSlateApplication::GetCursorPos()`
	 *      (absolute screen coords) and `Geom.AbsoluteToLocal` (handles
	 *      DPI + window chrome offset). This works in PIE both possessed
	 *      and F8-ejected.
	 *   2. Scale the widget-local position by `Canvas->SizeX / WidgetSize`
	 *      to get Canvas-pixel coords (Canvas pixel space and widget-
	 *      local space differ by the DPI / rendering scale factor).
	 *   3. Reject positions outside the widget bounds. A cursor that
	 *      left the viewport shouldn't show as "hovering frame N".
	 */
	static bool ResolveMouseCanvasPos(UCanvas* Canvas, const AComposableCameraPlayerCameraManager* PCM, float& OutX, float& OutY)
	{
		if (!Canvas || !FSlateApplication::IsInitialized()) { return false; }

		UWorld* PCMWorld = PCM ? PCM->GetWorld() : nullptr;
		UGameViewportClient* GVC = (PCMWorld && PCMWorld->GetGameViewport())
			? PCMWorld->GetGameViewport()
			: (GEngine ? GEngine->GameViewport.Get() : nullptr);
		if (!GVC) { return false; }

		TSharedPtr<SViewport> ViewportWidget = GVC->GetGameViewportWidget();
		if (!ViewportWidget.IsValid()) { return false; }

		const FGeometry Geom = ViewportWidget->GetCachedGeometry();
		const FVector2D WidgetSize = Geom.GetLocalSize();
		if (WidgetSize.X <= 0.f || WidgetSize.Y <= 0.f) { return false; }

		const FVector2D ScreenPos = FSlateApplication::Get().GetCursorPos();
		const FVector2D LocalPos  = Geom.AbsoluteToLocal(ScreenPos);

		if (LocalPos.X < 0.f || LocalPos.Y < 0.f ||
			LocalPos.X > WidgetSize.X || LocalPos.Y > WidgetSize.Y)
		{
			return false;
		}

		// Widget-local is in pre-render-scale pixels; Canvas->SizeX is the
		// backbuffer pixel dimension. They match exactly at DPI=1 and
		// scale=1, and differ proportionally otherwise. Compute the ratio
		// rather than assume.
		const double ScaleX = static_cast<double>(Canvas->SizeX) / static_cast<double>(WidgetSize.X);
		const double ScaleY = static_cast<double>(Canvas->SizeY) / static_cast<double>(WidgetSize.Y);
		OutX = static_cast<float>(LocalPos.X * ScaleX);
		OutY = static_cast<float>(LocalPos.Y * ScaleY);
		return true;
	}

	static void DrawPoseHistoryPanel(UCanvas* Canvas, APlayerController* PC)
	{
		if (CVarPoseHistoryEnabled.GetValueOnGameThread() == 0) { return; }
		if (!Canvas || Canvas->SizeX <= 0 || Canvas->SizeY <= 0) { return; }

		AComposableCameraPlayerCameraManager* PCM = ResolveDebugPanelPCM(Canvas, PC);
		if (!PCM) { return; }

		TArray<FComposableCameraPoseHistoryEntry> History;
		PCM->GetPoseHistory(History);

		UFont* HeaderFont = GEngine ? GEngine->GetMediumFont() : nullptr;
		UFont* BodyFont   = GEngine ? GEngine->GetSmallFont()  : nullptr;
		if (!HeaderFont || !BodyFont) { return; }

		// Layout: right-anchored panel. Width from CVar, height from row
		// count + title + padding. Panel sits mirrored from the main one.
		const float ScreenW = static_cast<float>(Canvas->SizeX);
		const float PanelW  = FMath::Clamp(CVarPoseHistoryWidth.GetValueOnGameThread(), 0.15f, 0.50f) * ScreenW;
		const float PanelH  = KTitleBarH + KPadding * 2.f + KPoseHistoryRowH * KPoseHistoryNumRows;
		const float PanelX  = ScreenW - PanelW - KMargin;
		const float PanelY  = KMargin;

		// Panel backdrop + border (same visual vocabulary as the main panel).
		DrawFilledRect(Canvas, FVector2D(PanelX, PanelY), FVector2D(PanelW, PanelH), CPanelBG);
		DrawBorder    (Canvas, FVector2D(PanelX, PanelY), FVector2D(PanelW, PanelH), CBorder, 1.5f);

		// Title bar.
		DrawFilledRect(Canvas,
			FVector2D(PanelX + KPadding, PanelY + KPadding),
			FVector2D(PanelW - 2.f * KPadding, KTitleBarH), CTitleBG);

		// Header text shows the elapsed window (e.g. "Pose History (1.87s, 112 frames)")
		// so users know the sparklines' time span at a glance. When the
		// `CCS.Debug.Panel.PoseHistory.Freeze` CVar is on, append a
		// `[FROZEN]` tag so the reader immediately understands why the
		// sparklines aren't scrolling.
		const bool bFrozen = AComposableCameraPlayerCameraManager::IsPoseHistoryFrozen();
		FString TitleStr = TEXT("Pose History");
		if (History.Num() >= 2)
		{
			const float Span = History.Last().GameTime - History[0].GameTime;
			TitleStr = FString::Printf(TEXT("Pose History  (%.2fs, %d frames)"), Span, History.Num());
		}
		if (bFrozen)
		{
			TitleStr += TEXT("  [FROZEN]");
		}
		// Frozen title renders in the same accent the pose-history cursor
		// uses (warm orange) so the frozen state visually matches the
		// vertical cursor line the user gets while hovering. Makes the
		// "this panel is holding its contents" affordance obvious.
		DrawTextLineClipped(Canvas, HeaderFont, TitleStr,
			PanelX + KPadding + 4.f, PanelY + KPadding + 2.f,
			PanelX + PanelW - KPadding, bFrozen ? CPoseHistoryCursor : CTitle);

		// Compute plot-area bounds once; shared across all 6 rows.
		const float RowsLeft   = PanelX + KPadding;
		const float RowsRight  = PanelX + PanelW - KPadding;
		const float PlotLeft   = RowsLeft + KPoseHistoryLabelW;
		const float PlotRight  = RowsRight - KPoseHistoryValueW;
		const float RowW       = RowsRight - RowsLeft;
		const float RowsTopY   = PanelY + KPadding + KTitleBarH;

		// Resolve mouse-hover frame index. Uses a Slate-based fallback
		// (see `ResolveMouseCanvasPos`) because the PlayerController
		// passed to our DebugDrawService callback is always nullptr:
		// engine broadcasts delegates with `PC=nullptr`. So we can't
		// rely on `PC->GetMousePosition`. The Slate path works in both
		// possessed PIE (when mouse is released via Shift+F1 or UI input
		// mode) and F8-ejected PIE (mouse naturally released).
		int32 HoverIdx = -1;
		float MouseX = 0.f, MouseY = 0.f;
		if (ResolveMouseCanvasPos(Canvas, PCM, MouseX, MouseY) && History.Num() >= 2)
		{
			const float RowsBottomY = RowsTopY + KPoseHistoryRowH * KPoseHistoryNumRows;
			const bool bMouseInPlot =
				MouseX >= PlotLeft && MouseX <= PlotRight &&
				MouseY >= RowsTopY  && MouseY <= RowsBottomY;
			if (bMouseInPlot)
			{
				const float NormX = (MouseX - PlotLeft) / FMath::Max(1.f, PlotRight - PlotLeft);
				HoverIdx = FMath::Clamp(
					FMath::RoundToInt(NormX * static_cast<float>(History.Num() - 1)),
					0, History.Num() - 1);
			}
		}

		// Six sparkline specs. Two formatter lambdas. Position values
		// up to ~99999.9 use `%8.1f`, rotations span -180..+180 so
		// `%+7.1f` gives a signed 7-wide column. Both lambdas embed the
		// format literal inline so UE 5.6's consteval format check
		// accepts them (stored as TFunction in the spec; a runtime
		// `const TCHAR*` would not compile).
		const auto FormatPos = [](float V) -> FString { return FString::Printf(TEXT("%8.1f"), V); };
		const auto FormatRot = [](float V) -> FString { return FString::Printf(TEXT("%+7.1f"), V); };

		const FSparklineSpec Specs[KPoseHistoryNumRows] = {
			{ TEXT("Pos.X"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Position.X);    }, FormatPos },
			{ TEXT("Pos.Y"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Position.Y);    }, FormatPos },
			{ TEXT("Pos.Z"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Position.Z);    }, FormatPos },
			{ TEXT("Rot.P"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Rotation.Pitch); }, FormatRot },
			{ TEXT("Rot.Y"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Rotation.Yaw);   }, FormatRot },
			{ TEXT("Rot.R"), [](const FComposableCameraPoseHistoryEntry& E){ return static_cast<float>(E.Rotation.Roll);  }, FormatRot },
		};

		for (int32 Row = 0; Row < KPoseHistoryNumRows; ++Row)
		{
			const FVector2D RowPos(RowsLeft, RowsTopY + Row * KPoseHistoryRowH);
			DrawSparklineRow(Canvas, BodyFont, RowPos, RowW, PlotLeft, PlotRight,
				History, Specs[Row], HoverIdx);
		}

		// Tooltip (hover only). Placed to the LEFT of the cursor if there's
		// room, else to the right. Keeps it from clipping outside the
		// panel at the right edge.
		if (HoverIdx >= 0)
		{
			const FComposableCameraPoseHistoryEntry& E = History[HoverIdx];
			const float Now = History.Last().GameTime;
			const float Ago = Now - E.GameTime;

			const TArray<FString> Lines = {
				FString::Printf(TEXT("  t  -%.3fs"), Ago),
				FString::Printf(TEXT("  Pos  %.1f, %.1f, %.1f"), E.Position.X, E.Position.Y, E.Position.Z),
				FString::Printf(TEXT("  Rot  %+.1f, %+.1f, %+.1f"), E.Rotation.Pitch, E.Rotation.Yaw, E.Rotation.Roll),
				FString::Printf(TEXT("  FOV  %.1f"), E.FOVDegrees),
				FString::Printf(TEXT("  Ctx  %s"), *E.ContextName.ToString()),
			};

			// Measure the widest line for BG sizing.
			float MaxLineW = 0.f;
			for (const FString& L : Lines)
			{
				MaxLineW = FMath::Max(MaxLineW, MeasureTextWidth(Canvas, BodyFont, L));
			}
			const float TooltipW  = MaxLineW + 2.f * KPadding;
			const float TooltipH  = KLineH * Lines.Num() + 2.f * KPadding;

			// Position tooltip at the cursor. Prefer to the right; flip
			// if it'd overflow the panel.
			const float CursorScreenX = PlotLeft +
				static_cast<float>(HoverIdx) / static_cast<float>(FMath::Max(1, History.Num() - 1)) *
				(PlotRight - PlotLeft);
			float TooltipX = CursorScreenX + 8.f;
			if (TooltipX + TooltipW > PanelX + PanelW - KPadding)
			{
				TooltipX = CursorScreenX - 8.f - TooltipW;
			}
			const float TooltipY = FMath::Clamp(MouseY - TooltipH * 0.5f,
				RowsTopY, RowsTopY + KPoseHistoryRowH * KPoseHistoryNumRows - TooltipH);

			DrawFilledRect(Canvas, FVector2D(TooltipX, TooltipY),
				FVector2D(TooltipW, TooltipH),
				FLinearColor(0.05f, 0.05f, 0.08f, 0.90f));
			DrawBorder    (Canvas, FVector2D(TooltipX, TooltipY),
				FVector2D(TooltipW, TooltipH), CBorder, 1.f);
			for (int32 i = 0; i < Lines.Num(); ++i)
			{
				DrawTextLineClipped(Canvas, BodyFont, Lines[i],
					TooltipX + KPadding, TooltipY + KPadding + i * KLineH,
					TooltipX + TooltipW - KPadding, CValue);
			}
		}
	}

	// -----------------------------------------------------------------
	// Layout driver.
	// Computes each region's content lines once, then runs two passes:
	//   1. height pass: sum region heights, decide panel height.
	//   2. draw pass:   paint panel BG, then per-region title bar + body.
	// -----------------------------------------------------------------
	static void DrawPanel(UCanvas* Canvas, APlayerController* PC)
	{
		if (CVarPanelEnabled.GetValueOnGameThread() == 0) { return; }
		if (!Canvas || Canvas->SizeX <= 0 || Canvas->SizeY <= 0) { return; }

		// One-time trace. If this line never fires in the log, the delegate
		// is not being called at all (show-flag / registration / module-load
		// timing problem). If it fires but no panel appears, the downstream
		// PCM / rendering path is at fault.
		static bool bLoggedFirstFire = false;
		if (!bLoggedFirstFire)
		{
			bLoggedFirstFire = true;
			UE_LOG(LogComposableCameraSystem, Log,
				TEXT("CCS.Debug.Panel: draw delegate fired for the first time (Canvas=%dx%d, PC=%s)."),
				Canvas->SizeX, Canvas->SizeY,
				PC ? *PC->GetName() : TEXT("nullptr"));
		}

		AComposableCameraPlayerCameraManager* PCM = ResolveDebugPanelPCM(Canvas, PC);
		if (!PCM)
		{
			// In editor-idle (no PIE/Game world) the `"Editor"` channel
			// still fires our delegate each frame. That's expected, not
			// an error. Staying silent here keeps the editor viewport
			// clean while still giving us a visible red banner when PIE
			// IS running but the PCM genuinely isn't wired up (a real
			// setup bug worth surfacing).
			if (!HasPIEOrGameWorld()) { return; }

			// PIE / Game world exists but no CCS PCM found. Surface the
			// problem visibly. The banner disappears the moment a CCS PCM
			// comes online.
			UFont* BodyFont = GEngine ? GEngine->GetSmallFont() : nullptr;
			if (!BodyFont) { return; }
			const FString Text = TEXT("CCS.Debug.Panel: no AComposableCameraPlayerCameraManager found in PIE / Game world.");
			const FVector2D Pos(KMargin, KMargin);
			const FVector2D Size(720.f, 22.f);
			DrawFilledRect(Canvas, Pos, Size, FLinearColor(0.3f, 0.05f, 0.05f, 0.85f));
			DrawBorder    (Canvas, Pos, Size, FLinearColor(0.9f, 0.4f, 0.4f, 0.9f), 1.f);
			DrawTextLineClipped(Canvas, BodyFont, Text, Pos.X + KPadding, Pos.Y + 4.f,
				Pos.X + Size.X - KPadding, FLinearColor(1.f, 0.8f, 0.8f, 1.f));
			return;
		}

		FPanelCtx Ctx;
		Ctx.Canvas     = Canvas;
		Ctx.PCM        = PCM;
		Ctx.HeaderFont = GEngine->GetMediumFont();
		Ctx.BodyFont   = GEngine->GetSmallFont();
		if (!Ctx.HeaderFont || !Ctx.BodyFont) { return; }

		// Build the structured Context-Stack snapshot once per frame. This is
		// the data source for the Stack & Tree region. Structured fields
		// enable progress bars, indent stems, and dominant-leaf highlighting
		// that cannot be expressed through the line-based Lines path.
		FComposableCameraContextStackSnapshot StackSnapshot;
		if (const UComposableCameraContextStack* Stack = PCM->GetContextStack())
		{
			Stack->BuildDebugSnapshot(StackSnapshot);
		}

		// Build the legend rows once so we know whether to include the
		// region at all. Empty legend ->no region, no wasted title bar.
		// Gated by CCS.Debug.Panel.Legend (default on): zeroing it hides
		// the legend unconditionally even when gizmos are active.
		TArray<TPair<FString, FLinearColor>> LegendTransRows;
		TArray<TPair<FString, FLinearColor>> LegendNodeRows;
		const bool bWantLegend = CVarPanelLegend.GetValueOnGameThread() != 0;
		if (bWantLegend)
		{
			BuildLegendRows(Ctx, StackSnapshot, LegendTransRows, LegendNodeRows);
		}
		const float LegendH = bWantLegend
			? ComputeLegendBodyHeight(LegendTransRows, LegendNodeRows)
			: 0.f;
		const bool bHasLegend = LegendH > 0.f;

		// Build the warnings region's lines up front so we know whether
		// there are any entries worth showing. Gated by
		// CCS.Debug.Panel.Warnings (default on): zeroing hides unconditionally.
		FRegionLines WarningsRegion;
		bool bHasWarnings = false;
		if (CVarPanelWarnings.GetValueOnGameThread() != 0)
		{
			bHasWarnings = BuildWarningsLines(WarningsRegion);
		}

		// Build all region descriptors up front.
		// Region order (top->bottom): pose / stack / running camera /
		// actions / modifiers / patches / warnings / legend. Patches sits next
		// to its sibling "what's affecting the camera" data (Actions, Modifiers).
		// Warnings sits above Legend so "something is wrong" gets more screen
		// weight than "here's the color key".
		const bool bWantPatches = CVarPanelPatches.GetValueOnGameThread() != 0;
		const int32 NumRegions = 5
			+ (bWantPatches ? 1 : 0)
			+ (bHasWarnings ? 1 : 0)
			+ (bHasLegend ? 1 : 0);
		TArray<FRegionLines, TInlineAllocator<9>> Regions;
		Regions.SetNum(NumRegions);
		BuildPoseGroups         (Ctx, Regions[0]);

		// Region[1]: Context Stack & Evaluation Tree (structured, not text).
		Regions[1].Title            = TEXT("Context Stack & Evaluation Tree");
		Regions[1].bIsStackAndTree  = true;
		Regions[1].StackBodyHeight  = ComputeStackBodyHeight(StackSnapshot);

		BuildRunningCameraLines (Ctx, Regions[2]);
		BuildActionsLines       (Ctx, Regions[3]);
		BuildModifiersLines     (Ctx, Regions[4]);

		int32 NextRegionIdx = 5;
		if (bWantPatches)
		{
			BuildPatchesLines(Ctx, Regions[NextRegionIdx++]);
		}
		if (bHasWarnings)
		{
			Regions[NextRegionIdx++] = MoveTemp(WarningsRegion);
		}
		if (bHasLegend)
		{
			Regions[NextRegionIdx].Title            = TEXT("Legend");
			Regions[NextRegionIdx].bIsLegend        = true;
			Regions[NextRegionIdx].LegendBodyHeight = LegendH;
			++NextRegionIdx;
		}

		// Layout: left-aligned panel, width = clamped CVar fraction of screen width.
		const float ScreenW = static_cast<float>(Canvas->SizeX);
		const float ScreenH = static_cast<float>(Canvas->SizeY);
		const float PanelW  = FMath::Clamp(CVarPanelWidth.GetValueOnGameThread(), 0.15f, 0.60f) * ScreenW;
		const float PanelX  = KMargin;
		float       PanelY  = KMargin;

		// Height pass. Structured regions use their pre-computed body height.
		auto RegionBodyH = [](const FRegionLines& R) -> float
		{
			float RawH;
			if (R.bIsStackAndTree)      { RawH = R.StackBodyHeight; }
			else if (R.bIsLegend)       { RawH = R.LegendBodyHeight; }
			else if (R.bIsPose)         { RawH = R.PoseBodyHeight; }
			else if (R.bIsActions)      { RawH = R.ActionsBodyHeight; }
			else if (R.bIsPatches)      { RawH = R.PatchesBodyHeight; }
			else if (R.bIsModifiers)    { RawH = R.ModifiersBodyHeight; }
			else                        { RawH = R.Lines.Num() * KLineH; }
			return RawH + KPadding * 2.f;
		};

		float TotalH = 0.f;
		for (const FRegionLines& R : Regions)
		{
			TotalH += KTitleBarH + RegionBodyH(R) + KInterRegionGap;
		}
		if (TotalH > 0.f) { TotalH -= KInterRegionGap; } // trim trailing gap
		const float MaxH = ScreenH - 2.f * KMargin;
		if (MaxH < KTitleBarH + KPadding * 2.f) { return; }
		const bool bNeedsPages = TotalH + KPadding * 2.f > MaxH;
		const float FooterH = bNeedsPages ? KLineH + 2.f : 0.f;
		const float PageBudget = MaxH - KPadding * 2.f - FooterH;
		if (PageBudget < KTitleBarH + KPadding * 2.f) { return; }
		TArray<TPair<int32, int32>, TInlineAllocator<9>> Pages;
		int32 PageStart = 0;
		float PageUsedH = 0.f;
		for (int32 RegionIndex = 0; RegionIndex < Regions.Num(); ++RegionIndex)
		{
			const float RegionH = KTitleBarH + RegionBodyH(Regions[RegionIndex]);
			const float NeededH = PageUsedH > 0.f
				? RegionH + KInterRegionGap : RegionH;
			if (PageUsedH > 0.f && PageUsedH + NeededH > PageBudget)
			{
				Pages.Add(TPair<int32, int32>(PageStart, RegionIndex));
				PageStart = RegionIndex;
				PageUsedH = 0.f;
			}
			PageUsedH += PageUsedH > 0.f
				? RegionH + KInterRegionGap : RegionH;
		}
		Pages.Add(TPair<int32, int32>(PageStart, Regions.Num()));
		const int32 SelectedPage = FMath::Clamp(
			CVarPanelPage.GetValueOnGameThread(), 0, Pages.Num() - 1);
		const TPair<int32, int32> Page = Pages[SelectedPage];
		float SelectedContentH = 0.f;
		for (int32 RegionIndex = Page.Key; RegionIndex < Page.Value; ++RegionIndex)
		{
			if (SelectedContentH > 0.f) { SelectedContentH += KInterRegionGap; }
			SelectedContentH += KTitleBarH + RegionBodyH(Regions[RegionIndex]);
		}
		const bool bPageClipped = SelectedContentH > PageBudget;
		const float PanelH = FMath::Min(
			SelectedContentH + KPadding * 2.f + FooterH, MaxH);

		// Panel backdrop + outer border.
		DrawFilledRect(Canvas, FVector2D(PanelX, PanelY), FVector2D(PanelW, PanelH), CPanelBG);
		DrawBorder    (Canvas, FVector2D(PanelX, PanelY), FVector2D(PanelW, PanelH), CBorder, 1.5f);

		// Draw pass.
		float CursorY = PanelY + KPadding;
		const float RegionX = PanelX + KPadding;
		const float RegionW = PanelW - 2.f * KPadding;

		for (int32 RegionIndex = Page.Key; RegionIndex < Page.Value; ++RegionIndex)
		{
			const FRegionLines& R = Regions[RegionIndex];
			const float BodyH = RegionBodyH(R);
			const float RemainingH = PanelY + PanelH - KPadding - FooterH - CursorY;
			const float RegionH = FMath::Min(KTitleBarH + BodyH, RemainingH);

			// Clip if we're out of vertical room.
			if (RegionH < KTitleBarH) { break; }

			// Title bar only. The content area below reads straight through
			// the outer panel BG (single-layer translucency, game stays visible).
			DrawFilledRect(Canvas, FVector2D(RegionX, CursorY), FVector2D(RegionW, KTitleBarH), CTitleBG);
			DrawTextLineClipped(Canvas, Ctx.HeaderFont, R.Title,
				RegionX + KPadding, CursorY + 2.f,
				RegionX + RegionW - KPadding, CTitle);

			// Region border (outline only -1px, negligible coverage).
			DrawBorder(Canvas, FVector2D(RegionX, CursorY), FVector2D(RegionW, RegionH), CBorder, 1.f);

			// Body: structured tree, legend, or flat text lines.
			const FVector2D BodyPos(RegionX + KPadding, CursorY + KTitleBarH + KPadding);
			const FVector2D BodySize(RegionW - 2.f * KPadding,
				FMath::Max(0.f, RegionH - KTitleBarH - 2.f * KPadding));
			if (BodySize.Y < KLineH)
			{
				CursorY += RegionH + KInterRegionGap;
				continue;
			}
			if (R.bIsStackAndTree)
			{
				DrawStackAndTreeStructured(Ctx, StackSnapshot, BodyPos, BodySize);
			}
			else if (R.bIsLegend)
			{
				DrawLegendStructured(Ctx, LegendTransRows, LegendNodeRows, BodyPos, BodySize);
			}
			else if (R.bIsPose)
			{
				DrawPoseStructured(Ctx, R, BodyPos, BodySize);
			}
			else if (R.bIsActions)
			{
				DrawActionsStructured(
					Ctx, R.ActionSnapshot, BodyPos, BodySize);
			}
			else if (R.bIsPatches)
			{
				DrawPatchesStructured(Ctx, R.PatchSnapshots, BodyPos, BodySize);
			}
			else if (R.bIsModifiers)
			{
				DrawModifiersStructured(Ctx, R.ModifierSnapshot, BodyPos, BodySize);
			}
			else
			{
				const float MaxBodyY = BodyPos.Y + BodySize.Y;
				const float BodyRightX = BodyPos.X + BodySize.X;
				const bool bRunningCamera = R.Title == TEXT("Running Camera");
				const bool bWarnings = R.Title.StartsWith(TEXT("Warnings"));

				// Two-pass render with per-group Value-column alignment.
				//
				// Rationale: the Running Camera region mixes a short basic-info
				// block ("Class" / "Tag" / "Life") with a Data Block section
				// whose labels are much longer ("Exposed params", "Internal
				// vars"), plus Parameters / Variables with arbitrarily long
				// user-defined names. A single region-wide MaxLabelPx would
				// push "Class"' value far to the right to make room for the
				// longest Parameter name. Visually ugly. So we break rows
				// into GROUPS separated by full-line rows (empty Label:
				// section headers / placeholders / list items), compute
				// MaxLabelPx per group, and align only within each group.
				// Proportional font means pixel-measure is the only way to get
				// clean alignment; padding labels with spaces at build time
				// aligns on monospace only.
				//
				// `RowValueX[i]` stores the Value-column X for row i. Full-
				// line rows get `BodyPos.X` (they render unindented across
				// the whole body).
				constexpr float KLabelValueGap = 10.f;
				TArray<float, TInlineAllocator<64>> RowValueX;
				RowValueX.SetNum(R.Lines.Num());

				int32 GroupStart = 0;
				float GroupMaxLabelPx = 0.f;
				auto FlushGroup = [&](int32 EndExclusive)
				{
					const float VX = (GroupMaxLabelPx > 0.f)
						? BodyPos.X + GroupMaxLabelPx + KLabelValueGap
						: BodyPos.X;
					for (int32 j = GroupStart; j < EndExclusive; ++j)
					{
						RowValueX[j] = VX;
					}
					GroupStart = EndExclusive + 1;
					GroupMaxLabelPx = 0.f;
				};
				for (int32 i = 0; i < R.Lines.Num(); ++i)
				{
					const FPanelLine& L = R.Lines[i];
					if (L.Label.IsEmpty())
					{
						FlushGroup(i);
						RowValueX[i] = BodyPos.X;
					}
					else
					{
						GroupMaxLabelPx = FMath::Max(GroupMaxLabelPx,
							MeasureTextWidth(Canvas, Ctx.BodyFont, L.Label));
					}
				}
				if (GroupStart < R.Lines.Num())
				{
					FlushGroup(R.Lines.Num());
				}

				float LineY = BodyPos.Y;
				for (int32 i = 0; i < R.Lines.Num(); ++i)
				{
					if (LineY + KLineH > MaxBodyY) { break; }
					const FPanelLine& L = R.Lines[i];
					const bool bSection = bRunningCamera
						&& L.Label.IsEmpty() && L.Value.StartsWith(TEXT("-- "));
					const bool bNode = bRunningCamera
						&& L.Label.IsEmpty() && L.Value.StartsWith(TEXT("  ["));
					if (bSection || bNode || bWarnings)
					{
						DrawFilledRect(Canvas, FVector2D(BodyPos.X, LineY),
							FVector2D(BodySize.X, KLineH),
							bWarnings
								? FLinearColor(0.42f, 0.08f, 0.08f, 0.14f)
								: FLinearColor(0.12f, 0.22f, 0.34f, 0.18f));
						if (bWarnings)
						{
							DrawFilledRect(Canvas, FVector2D(BodyPos.X, LineY + 1.f),
								FVector2D(2.f, KLineH - 2.f), L.Color);
						}
					}
					if (L.Label.IsEmpty())
					{
						FString Display = L.Value;
						if (bSection)
						{
							Display.RemoveFromStart(TEXT("-- "));
							Display.RemoveFromEnd(TEXT(" --"));
						}
						DrawTextLineClipped(Canvas, Ctx.BodyFont, Display,
							BodyPos.X + (bSection || bNode ? 6.f : 0.f),
							LineY, BodyRightX - 4.f, L.Color);
					}
					else
					{
						const float VX = RowValueX[i];
						DrawTextLineClipped(Canvas, Ctx.BodyFont, L.Label,
							BodyPos.X + (bWarnings ? 6.f : 0.f), LineY,
							VX - 3.f, bWarnings ? L.Color : CLabel);
						DrawTextLineClipped(Canvas, Ctx.BodyFont, L.Value,
							VX, LineY, BodyRightX - 4.f,
							bWarnings ? CNeutral : L.Color);
					}
					LineY += KLineH;
				}
			}

			CursorY += RegionH + KInterRegionGap;
		}
		if (bNeedsPages)
		{
			const FString Footer = FString::Printf(
				TEXT("Page %d/%d  |  CCS.Debug.Panel.Page %d-%d%s"),
				SelectedPage + 1, Pages.Num(), 0, Pages.Num() - 1,
				bPageClipped ? TEXT("  |  block clipped") : TEXT(""));
			DrawTextLineClipped(Canvas, Ctx.BodyFont, Footer,
				PanelX + KPadding * 2.f,
				PanelY + PanelH - KPadding - FooterH + 1.f,
				PanelX + PanelW - KPadding * 2.f, CLabel);
		}
	}
} // anonymous namespace

// ---------------------------------------------------------------------
// Dual-channel registration + per-(frame, FCanvas) dedup.
//
// Problem: `UDebugDrawService::Register(TEXT("Game"), ...)` only fires
// when the active viewport's `FEngineShowFlags.Game` is on. That's the
// runtime case (PIE Selected Viewport, packaged game). When the user
// presses F8 in PIE, the viewport swaps to an editor-style viewport
// whose ShowFlags have `Game = false` and `Editor = true`, so the
// "Game"-channel delegate stops firing and our debug panels disappear.
//
// Solution: register each panel's draw delegate twice. Once on
// `"Game"` and once on `"Editor"`.
//
// Why the dedup key must be `FCanvas*`, not `UCanvas*`:
//   `UDebugDrawService` reuses a SINGLE `UCanvas` transient singleton
//   (`FindObject<UCanvas>(GetTransientPackage(), TEXT("DebugCanvasObject"))`)
//   for every draw call, re-`Init`-ing it per call with the current
//   viewport's `FCanvas*` and `FSceneView*`. So the `UCanvas*` pointer
//   is IDENTICAL across every viewport's draw, which would make a
//   `UCanvas*`-keyed dedup treat all viewports as "same canvas" and
//   skip every call after the first one in a frame.
//
//   The underlying `FCanvas*` (stored in `UCanvas::Canvas`) does differ
//   per viewport draw. Each viewport renders with its own FCanvas on
//   the stack for that render pass. That's the right dedup axis.
//
// Flicker symptom this fixed: in F8-ejected PIE, the hidden game
// viewport and the visible editor viewport each issue their own
// `UDebugDrawService::Draw` call per frame. With a `UCanvas*`-keyed
// dedup, the first call in a frame (whichever viewport happened to
// draw first) "claimed" the frame and every subsequent call skipped.
// If the Game-channel call fired first (drawing on the invisible
// canvas) the user saw nothing that frame. When the mouse moved, Slate
// invalidated widgets at irregular intervals and re-ordered viewport
// draws, flipping which viewport got the frame's one draw. Visible /
// invisible alternation->per-frame flicker tied to mouse motion.
// Same-frame + same-FCanvas hits (both ShowFlags on for one viewport
// in a transient state) are the legitimate dedup case.
//
// Dedup is per-panel (two independent state pairs) so the main panel
// and pose-history panel can't mask each other's re-entry.
//
// Namespace-anonymous globals are fine here because the module
// Initialize / Shutdown own their full lifecycle. No GC tracking,
// no serialization.
// ---------------------------------------------------------------------
namespace
{
	FDelegateHandle GMainPanelGameHandle;
	FDelegateHandle GMainPanelEditorHandle;
	FDelegateHandle GPoseHistoryGameHandle;
	FDelegateHandle GPoseHistoryEditorHandle;

	uint64            GLastMainPanelFrame      = 0;
	const FCanvas*    GLastMainPanelCanvas     = nullptr;
	uint64            GLastPoseHistoryFrame    = 0;
	const FCanvas*    GLastPoseHistoryCanvas   = nullptr;

	/** Per-viewport canvas identity key. `UCanvas` is a reused singleton
	 *  (see big comment above) but `UCanvas::Canvas` is the underlying
	 *  `FCanvas*` for THIS draw call's viewport, which is what we actually
	 *  want to dedup on. */
	static const FCanvas* GetDedupCanvasKey(const UCanvas* Canvas)
	{
		return Canvas ? Canvas->Canvas : nullptr;
	}

	/** Dedup wrapper for the main context-stack panel. See the big comment
	 *  above for why the dedup key is (frame, FCanvas*) and not just frame. */
	void DrawPanel_Dedup(UCanvas* Canvas, APlayerController* PC)
	{
		const uint64 Frame = GFrameCounter;
		const FCanvas* CanvasKey = GetDedupCanvasKey(Canvas);
		if (Frame == GLastMainPanelFrame && CanvasKey == GLastMainPanelCanvas) { return; }
		GLastMainPanelFrame  = Frame;
		GLastMainPanelCanvas = CanvasKey;
		DrawPanel(Canvas, PC);
	}

	/** Dedup wrapper for the right-side pose-history panel. */
	void DrawPoseHistoryPanel_Dedup(UCanvas* Canvas, APlayerController* PC)
	{
		const uint64 Frame = GFrameCounter;
		const FCanvas* CanvasKey = GetDedupCanvasKey(Canvas);
		if (Frame == GLastPoseHistoryFrame && CanvasKey == GLastPoseHistoryCanvas) { return; }
		GLastPoseHistoryFrame  = Frame;
		GLastPoseHistoryCanvas = CanvasKey;
		DrawPoseHistoryPanel(Canvas, PC);
	}
}

// ---------------------------------------------------------------------
// Public lifecycle.
// Called from the runtime module's StartupModule / ShutdownModule.
// ---------------------------------------------------------------------
void FComposableCameraDebugPanel::Initialize()
{
	// Main context-stack + modifier + logs panel. Dual-channel.
	if (!GMainPanelGameHandle.IsValid())
	{
		GMainPanelGameHandle = UDebugDrawService::Register(
			TEXT("Game"),
			FDebugDrawDelegate::CreateStatic(&DrawPanel_Dedup));
	}
	if (!GMainPanelEditorHandle.IsValid())
	{
		GMainPanelEditorHandle = UDebugDrawService::Register(
			TEXT("Editor"),
			FDebugDrawDelegate::CreateStatic(&DrawPanel_Dedup));
	}

	// Pose History panel. Also dual-channel. Registered separately so
	// `CCS.Debug.Panel` and `CCS.Debug.Panel.PoseHistory` CVars toggle
	// independently: either panel can be on without the other.
	if (!GPoseHistoryGameHandle.IsValid())
	{
		GPoseHistoryGameHandle = UDebugDrawService::Register(
			TEXT("Game"),
			FDebugDrawDelegate::CreateStatic(&DrawPoseHistoryPanel_Dedup));
	}
	if (!GPoseHistoryEditorHandle.IsValid())
	{
		GPoseHistoryEditorHandle = UDebugDrawService::Register(
			TEXT("Editor"),
			FDebugDrawDelegate::CreateStatic(&DrawPoseHistoryPanel_Dedup));
	}
}

void FComposableCameraDebugPanel::Shutdown()
{
	if (GMainPanelGameHandle.IsValid())
	{
		UDebugDrawService::Unregister(GMainPanelGameHandle);
		GMainPanelGameHandle.Reset();
	}
	if (GMainPanelEditorHandle.IsValid())
	{
		UDebugDrawService::Unregister(GMainPanelEditorHandle);
		GMainPanelEditorHandle.Reset();
	}
	if (GPoseHistoryGameHandle.IsValid())
	{
		UDebugDrawService::Unregister(GPoseHistoryGameHandle);
		GPoseHistoryGameHandle.Reset();
	}
	if (GPoseHistoryEditorHandle.IsValid())
	{
		UDebugDrawService::Unregister(GPoseHistoryEditorHandle);
		GPoseHistoryEditorHandle.Reset();
	}
}

#else // UE_BUILD_SHIPPING

void FComposableCameraDebugPanel::Initialize() {}
void FComposableCameraDebugPanel::Shutdown() {}

#endif // !UE_BUILD_SHIPPING
