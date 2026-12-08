// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "Cameras/ComposableCameraCameraBase.h"
#include "CanvasItem.h"
#include "CineCameraComponent.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraLogCapture.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "Debug/ComposableCameraViewportDebugLegendUtils.h"
#include "Engine/Canvas.h"
#include "GlobalRenderResources.h"
#include "HAL/IConsoleManager.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "TextureResource.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"

namespace ComposableCameraDebugPanelPrivate
{
	// Visual constants for the structured tree render.
	static constexpr float KTreeIndentPx           = 12.f;  // px added per depth level
	static constexpr float KTreeGutterInset        = 6.f;   // px from region left edge to first gutter
	static constexpr float KTreeGutterThick        = 1.f;   // px stem thickness
	static constexpr float KTreeElbowInset         = 4.f;   // px between elbow end and text start

	// Row height for InnerTransition rows. Taller than KLineH so the row
	// can fit the timing-curve sparkline below the text line. Other row
	// kinds (Leaf / ReferenceLeaf) stay at KLineH.
	//
	// 36 gives the curve area ~22 px of effective height, an order of
	// magnitude more readable than the original 22-row-height iteration
	// where the curve was squashed into ~7 px of vertical space and
	// reduced every curve shape to an indistinguishable faint line.
	static constexpr float KTreeTransitionLineH    = 36.f;
	// Vertical padding inside the transition row that separates the text
	// line from the curve area. Keeps the curve visually "below" the text
	// rather than hugging its descenders.
	static constexpr float KTreeCurveTopPad        = 2.f;
	// Number of curve-sample segments stored in the snapshot. The snapshot
	// stores NumSamples + 1 values; this is the segment count used by the
	// renderer's loops.
	static constexpr int32 KTreeCurveSampleCount   = 24;

	static const FLinearColor CTreeGutter     (0.55f, 0.45f, 0.75f, 0.55f);
	static const FLinearColor CProgressBar    (0.75f, 0.55f, 0.15f, 0.35f); // amber underlay (progress), translucent
	static const FLinearColor CCurveOutline   (1.00f, 0.92f, 0.70f, 0.90f); // warm cream. Curve outline
	static const FLinearColor CCurveAhead     (0.55f, 0.50f, 0.65f, 0.35f); // muted -"not yet reached" curve portion
	static const FLinearColor CDominantBar    (0.35f, 0.80f, 0.55f, 0.25f); // green underlay for the dominant leaf
	static const FLinearColor CBulletInactive (0.60f, 0.55f, 0.80f, 0.90f); // muted lilac for non-active context bullets

	/** Row height for a single tree-node entry in the stack/tree region.
	 *  InnerTransition rows are taller so the timing-curve sparkline fits
	 *  under the text line; every other kind stays at KLineH. Mirrors the
	 *  same logic `ComputeStackBodyHeight` and `DrawStackAndTreeStructured`
	 *  both need, so factored into one helper.
	 *
	 *  `bShowCurve` reflects whether THIS context is the active (top-of-stack)
	 *  one. During cross-context transitions the source/pending and target
	 *  contexts would otherwise both render full-height curve rows, doubling
	 *  the visual noise. Only the active context shows curves; every other
	 *  context collapses InnerTransition rows to a single-line progress
	 *  readout at `KLineH`. */
	static float GetTreeNodeRowHeight(const FComposableCameraTreeNodeSnapshot& TN, bool bShowCurve)
	{
		return (bShowCurve && TN.Kind == EComposableCameraTreeNodeKind::InnerTransition)
			? KTreeTransitionLineH
			: KLineH;
	}

	// ---- Region: Current Pose -----------------------------------------
	/** Populate the Current Pose region as four labelled groups, laid out
	 *  across two columns by the renderer:
	 *    Left column: Transform, Context
	 *    Right column: Projection, Physical
	 *
	 *  Left/right split is controlled by `PoseLeftGroupCount`. The Physical
	 *  group collapses to a single `Status: off` line when the pose's
	 *  `PhysicalCameraBlendWeight <= 0` (the common case), so the right
	 *  column stays short unless DoF / exposure are actually active.
	 *
	 *  All reads go through the same public pose / POV accessors the
	 *  single-column version used. No new state, no hot-path allocation
	 *  concerns beyond the existing debug-panel baseline. */
	void BuildPoseGroups(const FPanelCtx& Ctx, FRegionLines& Out)
	{
		Out.Title   = TEXT("Current Pose");
		Out.bIsPose = true;

		const FComposableCameraPose& Pose = Ctx.PCM->CurrentCameraPose;
		const FMinimalViewInfo POV = Ctx.PCM->GetCameraCacheView();

		auto AddGroup = [&](const TCHAR* HeaderStr) -> FPoseGroup&
		{
			FPoseGroup& G = Out.PoseGroups.AddDefaulted_GetRef();
			G.Header = HeaderStr;
			return G;
		};

		TStringBuilder<128> B;

		// ---- Transform (left) ----
		{
			FPoseGroup& Transform = AddGroup(TEXT("Transform"));

			B.Reset(); ComposableCameraDebug::AppendVector(B, Pose.Position);
			Transform.Lines.Add({ TEXT("Position"), FString(B), CValue });

			B.Reset(); ComposableCameraDebug::AppendRotator(B, Pose.Rotation);
			Transform.Lines.Add({ TEXT("Rotation"), FString(B), CValue });

			B.Reset(); ComposableCameraDebug::AppendVector(B, Pose.Rotation.Vector());
			Transform.Lines.Add({ TEXT("Forward"), FString(B), CValue });
		}

		// ---- Context (left) ----
		{
			FPoseGroup& Context = AddGroup(TEXT("Context"));

			B.Reset();
			if (Ctx.PCM->CurrentContext.IsNone())
			{
				B.Append(TEXT("None"));
			}
			else
			{
				Ctx.PCM->CurrentContext.AppendString(B);
			}
			Context.Lines.Add({ TEXT("Active"), FString(B), CValue });
		}

		Out.PoseLeftGroupCount = Out.PoseGroups.Num();

		// ---- Projection (right) ----
		{
			FPoseGroup& Proj = AddGroup(TEXT("Projection"));

			const bool bOrtho = (Pose.ProjectionMode == ECameraProjectionMode::Orthographic);
			Proj.Lines.Add({ TEXT("Mode"),
				FString(bOrtho ? TEXT("Orthographic") : TEXT("Perspective")),
				CValue });

			// FOV dual-mode: show degrees + parenthetical focal length when
			// the pose is in FocalLength mode (sentinel: FieldOfView <= 0).
			B.Reset();
			B.Appendf(TEXT("%.1f"), Pose.GetEffectiveFieldOfView());
			if (Pose.FieldOfView <= 0.0 && Pose.FocalLength > 0.f)
			{
				B.Appendf(TEXT("  (from %.0fmm)"), Pose.FocalLength);
			}
			Proj.Lines.Add({ TEXT("FOV"), FString(B), CValue });

			B.Reset(); B.Appendf(TEXT("%.3f"), POV.AspectRatio);
			Proj.Lines.Add({ TEXT("Aspect"), FString(B), CValue });

			if (bOrtho)
			{
				B.Reset(); B.Appendf(TEXT("%.0f"), Pose.OrthographicWidth);
				Proj.Lines.Add({ TEXT("Ortho W"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.0f"), Pose.OrthoNearClipPlane);
				Proj.Lines.Add({ TEXT("Ortho Near"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.0f"), Pose.OrthoFarClipPlane);
				Proj.Lines.Add({ TEXT("Ortho Far"), FString(B), CValue });
			}
		}

		// ---- Physical (right) ----
		//
		// Three-way data source. The pose's Physical block is the "CCS-side
		// physical contribution gate". It only carries meaningful values
		// when a LensNode (or similar) has driven `PhysicalCameraBlendWeight`
		// above 0. In the proxy-via-CineCamera path (e.g. Level Sequence
		// Camera Cut Track ->LS Actor ->ViewTargetProxyNode writes the pose),
		// the CineCamera already bakes DoF / exposure into PostProcessSettings
		// itself, so the pose's BlendWeight stays 0 and the raw Aperture /
		// Focus / ISO etc. fields keep their struct defaults (not real values).
		// Showing those defaults would be misleading. Instead we detect the
		// CineCamera on the PCM's current view target and read physical info
		// straight off it.
		//
		//   1. `PhysicalCameraBlendWeight > 0`     ->pose-driven (6 rows).
		//   2. BlendWeight == 0 AND ViewTarget has UCineCameraComponent
		//                                           ->CineCamera-driven (6 rows).
		//   3. neither                              ->single "Status: off" row.
		{
			const bool bPoseDriven = (Pose.PhysicalCameraBlendWeight > 0.f || Pose.ExposureBlendWeight > 0.f);

			UCineCameraComponent* CineCam = nullptr;
			if (!bPoseDriven)
			{
				if (AActor* ViewTarget = Ctx.PCM->GetViewTarget())
				{
					CineCam = ViewTarget->FindComponentByClass<UCineCameraComponent>();
				}
			}

			// Header discriminator. The "(CineCamera)" suffix makes the
			// data source visible at a glance without spending an extra
			// full row on a "Source:" line.
			FPoseGroup& Phys = AddGroup(
				bPoseDriven ? TEXT("Physical")
				: (CineCam  ? TEXT("Physical (CineCamera)")
				            : TEXT("Physical")));

			if (bPoseDriven)
			{
				B.Reset(); B.Appendf(TEXT("%.2f"), Pose.PhysicalCameraBlendWeight);
				Phys.Lines.Add({ TEXT("DoF Weight"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.2f"), Pose.ExposureBlendWeight);
				Phys.Lines.Add({ TEXT("Exposure Wt"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("f/%.1f"), Pose.Aperture);
				Phys.Lines.Add({ TEXT("Aperture"), FString(B), CValue });

				B.Reset();
				if (Pose.FocusDistance > 0.f)
				{
					B.Appendf(TEXT("%.0f cm"), Pose.FocusDistance);
				}
				else
				{
					B.Append(TEXT("auto"));
				}
				Phys.Lines.Add({ TEXT("Focus"), FString(B), CValue });

				B.Reset();
				if (Pose.ExposureBlendWeight > 0.f) { B.Appendf(TEXT("%.0f"), Pose.ISO); }
				else                                { B.Append(TEXT("auto")); }
				Phys.Lines.Add({ TEXT("ISO"), FString(B), CValue });

				B.Reset();
				if (Pose.ExposureBlendWeight > 0.f) { B.Appendf(TEXT("1/%.0fs"), Pose.ShutterSpeed); }
				else                                { B.Append(TEXT("auto")); }
				Phys.Lines.Add({ TEXT("Shutter"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.1f x %.1f mm"), Pose.SensorWidth, Pose.SensorHeight);
				Phys.Lines.Add({ TEXT("Sensor"), FString(B), CValue });
			}
			else if (CineCam)
			{
				// Focal length is in the Physical group on this branch (not
				// the Projection group's `FOV (from Nmm)` annotation) because
				// the proxy writes FOV in degrees-mode via SetFieldOfViewDegrees
				//. The pose no longer knows the underlying focal length, but
				// the CineCamera still does and it's physical-optics info.
				B.Reset(); B.Appendf(TEXT("%.1f mm"), CineCam->CurrentFocalLength);
				Phys.Lines.Add({ TEXT("Focal"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("f/%.1f"), CineCam->CurrentAperture);
				Phys.Lines.Add({ TEXT("Aperture"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.0f cm"), CineCam->CurrentFocusDistance);
				Phys.Lines.Add({ TEXT("Focus"), FString(B), CValue });

				// ISO / Shutter on a CineCamera come from PostProcessSettings
				// overrides. No override means engine default / auto-exposure,
				// so show "auto" rather than the uninitialized numeric slot.
				const FPostProcessSettings& PP = CineCam->PostProcessSettings;

				B.Reset();
				if (PP.bOverride_CameraISO) { B.Appendf(TEXT("%.0f"), PP.CameraISO); }
				else                        { B.Append(TEXT("auto")); }
				Phys.Lines.Add({ TEXT("ISO"), FString(B), CValue });

				B.Reset();
				if (PP.bOverride_CameraShutterSpeed) { B.Appendf(TEXT("1/%.0fs"), PP.CameraShutterSpeed); }
				else                                 { B.Append(TEXT("auto")); }
				Phys.Lines.Add({ TEXT("Shutter"), FString(B), CValue });

				B.Reset(); B.Appendf(TEXT("%.1f x %.1f mm"),
					CineCam->Filmback.SensorWidth,
					CineCam->Filmback.SensorHeight);
				Phys.Lines.Add({ TEXT("Sensor"), FString(B), CValue });
			}
			else
			{
				// Collapsed form. Pose has no physical contribution and the
				// view target isn't a CineCamera we could mine data from.
				Phys.Lines.Add({ TEXT("Status"), TEXT("off"), CNeutral });
			}
		}

		// Body height = tallest column. Each group contributes
		// 1 (header) + Lines.Num() lines of KLineH.
		auto GroupLineCount = [](const FPoseGroup& G) -> int32
		{
			return 1 + G.Lines.Num();
		};
		int32 LeftLines = 0;
		int32 RightLines = 0;
		for (int32 i = 0; i < Out.PoseGroups.Num(); ++i)
		{
			const int32 N = GroupLineCount(Out.PoseGroups[i]);
			if (i < Out.PoseLeftGroupCount) { LeftLines  += N; }
			else                            { RightLines += N; }
		}
		Out.PoseBodyHeight = KLineH * static_cast<float>(FMath::Max(LeftLines, RightLines));
	}

	// ---- Region: Context Stack & Evaluation Tree (structured) ---------
	/** Height of the structured tree body, in pixels. One line per context
	 *  header, then per-node rows using `GetTreeNodeRowHeight` (taller for
	 *  InnerTransition rows to fit the timing-curve sparkline). */
	float ComputeStackBodyHeight(const FComposableCameraContextStackSnapshot& Snapshot)
	{
		if (Snapshot.Contexts.Num() == 0)
		{
			return KLineH; // "(empty)" placeholder line
		}
		float H = 0.f;
		for (const FComposableCameraContextSnapshot& Ctxt : Snapshot.Contexts)
		{
			H += KLineH; // context header
			const bool bShowCurve = Ctxt.bIsActive;
			for (const FComposableCameraTreeNodeSnapshot& TN : Ctxt.TreeNodes)
			{
				H += GetTreeNodeRowHeight(TN, bShowCurve);
			}
		}
		return H;
	}

	/** Draw a leaf/inner/ref-leaf label, including the InnerTransition row's
	 *  timing-curve sparkline and progress fill, plus the active-leaf highlight.
	 *
	 *  Layout of an InnerTransition row (RowH = KTreeTransitionLineH):
	 *    [ LineY                    ] text line (KLineH = 13 tall)
	 *    [ LineY + KLineH + pad ->  ] curve area: amber area-under-curve up
	 *                                 to TransitionProgress + cream outline
	 *                                 polyline across the whole [0..1] span
	 *
	 *  Leaf / ReferenceLeaf rows are single-line (RowH = KLineH). They only
	 *  get the dominant-leaf highlight underlay. `RowH` lets the function
	 *  know how much vertical space it owns without re-deriving it.
	 *
	 *  Disambiguation policy (unchanged):
	 *   - Tree connectors (`|/L``|/L``|/L` are drawn by the caller as geometric rects.
	 *   - RefLeaf uses `[ref]` label prefix. Dominant leaf is green underlay
	 *     + CActiveMarker text color. No `*` / `->` glyphs overloaded. */
	static void DrawTreeNodeLine(
		UCanvas* Canvas,
		UFont* Font,
		const FComposableCameraTreeNodeSnapshot& TN,
		float LineY,
		float RowH,
		float TextX,
		float RightX,
		bool bShowCurve)
	{
		if (TN.Kind == EComposableCameraTreeNodeKind::InnerTransition && bShowCurve)
		{
			// Transition row: reserve KLineH at top for text; use the extra
			// space below for the blend-curve sparkline + progress fill.
			const float CurveTop     = LineY + KLineH + KTreeCurveTopPad;
			const float CurveBottom  = LineY + RowH - 1.f;         // 1px padding off the bottom edge
			const float CurveHeight  = FMath::Max(2.f, CurveBottom - CurveTop);
			const float CurveLeftX   = TextX;
			const float CurveRightX  = RightX - 4.f;               // match progress-bar right inset
			const float CurveWidth   = FMath::Max(0.f, CurveRightX - CurveLeftX);

			if (CurveWidth > 0.f && TN.BlendCurveSamples.Num() == KTreeCurveSampleCount + 1)
			{
				const float Progress  = FMath::Clamp(TN.TransitionProgress, 0.f, 1.f);
				const float ProgressX = CurveLeftX + CurveWidth * Progress;
				const float SampleColumnW = CurveWidth / static_cast<float>(KTreeCurveSampleCount);

				// 1. Continuous area-under-curve fill via trapezoidal
				//    triangles. Each of the 24 sample intervals becomes
				//    one trapezoid (top = the curve segment between
				//    samples[i] and samples[i+1]; bottom = CurveBottom),
				//    rendered as two triangles submitted together in
				//    one FCanvasTriangleItem. Produces a genuine
				//    continuous-looking fill. The top edge is literally
				//    the piecewise-linear reconstruction of the snapshot
				//    curve, no staircasing. 24 intervals x 2 tris = 48
				//    tris per transition per frame; if the interval
				//    containing ProgressX splits for the amber/ahead
				//    boundary, up to 4 tris for that one interval (so
				//    max 50 tris overall).
				//
				//    Two colors: amber left of ProgressX ("reached"),
				//    muted grey-purple right of it ("ahead"). Hard split
				//    at ProgressX with an interpolated Y-midpoint so the
				//    boundary reads as a sharp vertical edge following
				//    the curve.
				TArray<FCanvasUVTri, TInlineAllocator<64>> FillTris;
				FillTris.Reserve(KTreeCurveSampleCount * 2 + 2);

				const FLinearColor FillReached = CProgressBar;
				const FLinearColor FillAhead   = CCurveAhead;

				auto PushTri = [&](const FVector2D& A, const FVector2D& B, const FVector2D& C, const FLinearColor& Color)
				{
					FCanvasUVTri Tri;
					Tri.V0_Pos = A; Tri.V0_UV = FVector2D::ZeroVector; Tri.V0_Color = Color;
					Tri.V1_Pos = B; Tri.V1_UV = FVector2D::ZeroVector; Tri.V1_Color = Color;
					Tri.V2_Pos = C; Tri.V2_UV = FVector2D::ZeroVector; Tri.V2_Color = Color;
					FillTris.Add(Tri);
				};
				auto PushTrapezoid = [&](float XL, float YL, float XR, float YR, const FLinearColor& Color)
				{
					// Trapezoid TL (XL, YL) - TR (XR, YR) - BR (XR, Bottom) - BL (XL, Bottom).
					// Split into two triangles (TL, TR, BR) and (TL, BR, BL).
					const FVector2D TL(XL, YL);
					const FVector2D TR(XR, YR);
					const FVector2D BL(XL, CurveBottom);
					const FVector2D BR(XR, CurveBottom);
					PushTri(TL, TR, BR, Color);
					PushTri(TL, BR, BL, Color);
				};

				for (int32 i = 0; i < KTreeCurveSampleCount; ++i)
				{
					const float X0 = CurveLeftX + i * SampleColumnW;
					const float X1 = CurveLeftX + (i + 1) * SampleColumnW;
					const float Y0 = CurveBottom - FMath::Clamp(TN.BlendCurveSamples[i],     0.f, 1.f) * CurveHeight;
					const float Y1 = CurveBottom - FMath::Clamp(TN.BlendCurveSamples[i + 1], 0.f, 1.f) * CurveHeight;

					// A tiny epsilon guards against numerical noise when
					// ProgressX lands exactly on a sample boundary.
					constexpr float KSplitEps = 0.01f;
					if (X1 <= ProgressX + KSplitEps)
					{
						PushTrapezoid(X0, Y0, X1, Y1, FillReached);
					}
					else if (X0 >= ProgressX - KSplitEps)
					{
						PushTrapezoid(X0, Y0, X1, Y1, FillAhead);
					}
					else
					{
						// Split the interval at ProgressX. Two trapezoids,
						// meeting at (ProgressX, Ymid) where Ymid is the
						// linear interpolation of Y0..Y1 at ProgressX.
						const float T    = (ProgressX - X0) / (X1 - X0);
						const float Ymid = FMath::Lerp(Y0, Y1, T);
						PushTrapezoid(X0,         Y0,   ProgressX, Ymid, FillReached);
						PushTrapezoid(ProgressX,  Ymid, X1,        Y1,   FillAhead);
					}
				}

				if (FillTris.Num() > 0)
				{
					// FCanvasTriangleItem takes a default TArray. Copy
					// the inline-allocated list once here. Cheap; triangle
					// count is bounded by ~50.
					TArray<FCanvasUVTri> TriList(FillTris);
					FCanvasTriangleItem TriItem(TriList, GWhiteTexture);
					TriItem.BlendMode = SE_BLEND_Translucent;
					Canvas->DrawItem(TriItem);
				}

				// 2. Curve outline. Thin polyline on top so the line
				//    reads clearly above the filled area. The outline is
				//    the same set of 24 segments the trapezoid tops use,
				//    so the two are pixel-aligned.
				// Two-pass fake AA: wider translucent halo + crisp opaque core.
				// FCanvasLineItem has no native AA, stacking the halo hides stair-stepping.
				const FLinearColor OutlineHalo =
					CCurveOutline.CopyWithNewOpacity(CCurveOutline.A * 0.35f);
				for (int32 i = 0; i < KTreeCurveSampleCount; ++i)
				{
					const float X0 = CurveLeftX + i * SampleColumnW;
					const float X1 = CurveLeftX + (i + 1) * SampleColumnW;
					const float Y0 = CurveBottom - FMath::Clamp(TN.BlendCurveSamples[i],     0.f, 1.f) * CurveHeight;
					const float Y1 = CurveBottom - FMath::Clamp(TN.BlendCurveSamples[i + 1], 0.f, 1.f) * CurveHeight;

					FCanvasLineItem Halo(FVector2D(X0, Y0), FVector2D(X1, Y1));
					Halo.SetColor(OutlineHalo);
					Halo.LineThickness = 2.8f;
					Canvas->DrawItem(Halo);

					FCanvasLineItem Core(FVector2D(X0, Y0), FVector2D(X1, Y1));
					Core.SetColor(CCurveOutline);
					Core.LineThickness = 1.2f;
					Canvas->DrawItem(Core);
				}
			}
			else if (TN.TransitionProgress >= 0.f)
			{
				// Fallback for the rare case the snapshot wasn't populated
				// with curve samples (shouldn't happen post-Step-3, but
				// defend against it): fall back to the old flat amber bar
				// behind the text so users still see SOME progress signal.
				const float Progress = FMath::Clamp(TN.TransitionProgress, 0.f, 1.f);
				const float BarW = FMath::Max(0.f, (RightX - TextX - 4.f) * Progress);
				if (BarW > 0.f)
				{
					DrawFilledRect(Canvas,
						FVector2D(TextX, LineY + 1.f),
						FVector2D(BarW, KLineH - 2.f),
						CProgressBar);
				}
			}
		}
		else if (TN.bIsDominantLeaf && !TN.bDestroyed)
		{
			DrawFilledRect(Canvas,
				FVector2D(TextX, LineY + 1.f),
				FVector2D(FMath::Max(0.f, RightX - TextX - 4.f), KLineH - 2.f),
				CDominantBar);
		}

		// Role within parent transition.
		//   In the ACTIVE tree the ONLY parent type is Inner (transition), so
		//   any non-root node is necessarily a child of a transition. Its role
		//   ("source" vs "target") is trivially `Left ->bIsLastSibling=false`,
		//   `Right ->bIsLastSibling=true`. No extra snapshot field needed.
		//   Root nodes (Depth == 0) have no role and print without prefix.
		//   EXCEPTION: when a RefLeaf inlines its referenced subtree, the
		//   direct child of the RefLeaf (tagged `bIsReferencedRoot`) sits at
		//   Depth > 0 but its parent is a ReferenceLeaf, not a transition,
		//   so no source/target role applies and the prefix is suppressed.
		const TCHAR* RolePrefix = TEXT("");
		if (TN.Depth > 0 && !TN.bIsReferencedRoot)
		{
			RolePrefix = TN.bIsLastSibling ? TEXT("[to] ") : TEXT("[from] ");
		}

		// Compose body text + pick color.
		FString Text;
		FLinearColor LineColor = CNeutral;
		switch (TN.Kind)
		{
			case EComposableCameraTreeNodeKind::Leaf:
			{
				Text = FString::Printf(TEXT("%s[leaf] %s"), RolePrefix, *TN.DisplayLabel);
				if (TN.bIsTransient)
				{
					Text += FString::Printf(TEXT("  (%.1f/%.1fs)"), TN.LifeElapsed, TN.LifeTotal);
				}
				LineColor = TN.bDestroyed
					? CDestroyed
					: (TN.bIsDominantLeaf ? CActiveMarker : CLeaf);
				break;
			}
			case EComposableCameraTreeNodeKind::ReferenceLeaf:
			{
				Text = FString::Printf(TEXT("%s[ref] %s"), RolePrefix, *TN.DisplayLabel);
				LineColor = TN.bDestroyed ? CDestroyed : CRefLeaf;
				break;
			}
			case EComposableCameraTreeNodeKind::InnerTransition:
			{
				if (TN.TransitionProgress >= 0.f)
				{
					Text = FString::Printf(TEXT("%s%s   %.0f%%  (%.2f/%.2fs)"),
						RolePrefix,
						*TN.DisplayLabel,
						TN.TransitionProgress * 100.f,
						TN.TransitionElapsed,
						TN.TransitionTotal);
				}
				else
				{
					Text = FString::Printf(TEXT("%s%s"), RolePrefix, *TN.DisplayLabel);
				}
				LineColor = TN.bDestroyed ? CDestroyed : CTransition;
				break;
			}
		}

		// Inlined referenced subtree (nodes flattened from a RefLeaf's
		// SnapshotRoot) renders at reduced brightness so the reader sees it
		// as "historical / source-side", not as part of the active tree.
		// Lerp toward the panel's neutral text color so every kind's hue
		// stays recognizable (green leaves stay greenish, amber transitions
		// stay amber-ish), just less vivid.
		if (TN.bInReferencedSubtree)
		{
			LineColor = FMath::Lerp(LineColor, CNeutral, 0.45f);
		}

		DrawTextLineClipped(Canvas, Font, Text, TextX, LineY, RightX, LineColor);
	}

	/** Render the Context Stack & Tree region using a structured snapshot.
	 *  Draws context headers, flattened DFS tree nodes, indentation stems,
	 *  elbow connectors, transition progress bars, and dominant-leaf highlight. */
	void DrawStackAndTreeStructured(
		const FPanelCtx& Ctx,
		const FComposableCameraContextStackSnapshot& Snapshot,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont*   Font   = Ctx.BodyFont;
		const float X      = BodyPos.X;
		const float RightX = BodyPos.X + BodySize.X;
		const float MaxY   = BodyPos.Y + BodySize.Y;
		float Y = BodyPos.Y;

		if (Snapshot.Contexts.Num() == 0)
		{
			if (Y + KLineH <= MaxY)
			{
				DrawTextLineClipped(Canvas, Font, TEXT("(empty)"), X, Y, RightX, CDestroyed);
			}
			return;
		}

		// Bullet width reserved on every context-header line so active /
		// inactive / pending lines all start their text at the same X and
		// the reader can compare names without visual drift.
		const float KHeaderBulletW   = 6.f;
		const float KHeaderTextInset = 12.f;

		for (const FComposableCameraContextSnapshot& Ctxt : Snapshot.Contexts)
		{
			if (Y + KLineH > MaxY) { break; }

			// Only the active (top-of-stack) context renders transition
			// timing-curve sparklines. During a cross-context transition
			// the source/pending and target contexts would otherwise both
			// draw full-height curves for the same blend, doubling the
			// visual noise in the panel. Non-active contexts still show
			// their InnerTransition rows, just as single-line progress
			// readouts (same height as a leaf row).
			const bool bShowCurve = Ctxt.bIsActive;

			// Context bullet: every context gets one for visual alignment, color
			// encodes state (pending->red, active->cyan, live-inactive->lilac).
			// The constant left inset means context names line up vertically
			// across the entire stack, and state reads from the bullet alone.
			FLinearColor BulletColor;
			if (Ctxt.bIsPendingDestroy) { BulletColor = CDestroyed; }
			else if (Ctxt.bIsActive)    { BulletColor = CActiveMarker; }
			else                        { BulletColor = CBulletInactive; }
			DrawFilledRect(Canvas, FVector2D(X, Y),
				FVector2D(FMath::Max(0.f, RightX - X), KLineH),
				Ctxt.bIsActive
					? FLinearColor(0.10f, 0.30f, 0.32f, 0.20f)
					: FLinearColor(0.12f, 0.22f, 0.34f, 0.12f));
			DrawFilledRect(Canvas,
				FVector2D(X, Y + FMath::RoundToFloat(KLineH * 0.3f)),
				FVector2D(KHeaderBulletW, FMath::RoundToFloat(KLineH * 0.4f)),
				BulletColor);

			// Context header text.
			FString Header;
			FLinearColor HeaderColor;
			if (Ctxt.bIsPendingDestroy)
			{
				Header = FString::Printf(TEXT("[pending] %s"), *Ctxt.ContextName.ToString());
				HeaderColor = CDestroyed;
			}
			else
			{
				const TCHAR* BaseMark = Ctxt.bIsBase ? TEXT("  (base)") : TEXT("");
				Header = FString::Printf(TEXT("%s%s"), *Ctxt.ContextName.ToString(), BaseMark);
				HeaderColor = Ctxt.bIsActive ? CActiveMarker : CNeutral;
			}
			DrawTextLineClipped(Canvas, Font, Header, X + KHeaderTextInset, Y, RightX, HeaderColor);
			Y += KLineH;

			// Tree nodes (DFS pre-order, flattened). Draw proper geometric
			// ``|/L`/ `|/L`/  connectors using bIsLastSibling + AncestorLastFlagsBitmask.
			//
			//   Rules:
			//     - For each column L in [0, Depth-2]: draw a continuation stem
			//       ` iff bit (L+1) of AncestorLastFlagsBitmask is 0, i.e. the
			//       ancestor at depth L+1 was NOT the last child of its parent.
			//     - At column Depth-1: draw the node's own connector:
			//         `|/L`(last sibling): half-height stem topid + horizontal mid tick
			//         `|/L`(middle child): full-height stem topottom + horizontal mid tick
			//     - Root (Depth == 0): no connectors.
			for (const FComposableCameraTreeNodeSnapshot& TN : Ctxt.TreeNodes)
			{
				// Row height depends on node kind. InnerTransition rows
				// are taller because they host the blend-curve sparkline,
				// but only in the active context (see `bShowCurve` above).
				const float RowH = GetTreeNodeRowHeight(TN, bShowCurve);
				if (Y + RowH > MaxY) { break; }

				// Connector mid point stays aligned with the TEXT center
				// (which always sits in the top KLineH of the row), not
				// with the row center. That way the elbow tick points at
				// the text on tall transition rows too.
				const float TextMidY = Y + FMath::RoundToFloat(KLineH * 0.5f);

				// Continuation stems for ancestors still "in progress".
				// Stretch to the full row height so tall transition rows
				// don't leave a visual gap in the vertical stem.
				for (int32 L = 0; L + 1 < TN.Depth; ++L)
				{
					const float StemX = X + KTreeGutterInset + L * KTreeIndentPx;
					if (StemX + KTreeGutterThick > RightX) { break; } // past right edge
					const bool bAncestorAtLPlus1Last =
						((L + 1) < 32) && ((TN.AncestorLastFlagsBitmask & (1u << (L + 1))) != 0);
					if (!bAncestorAtLPlus1Last)
					{
						DrawFilledRect(Canvas,
							FVector2D(StemX, Y),
							FVector2D(KTreeGutterThick, RowH),
							CTreeGutter);
					}
				}

				// Own connector at column Depth-1. Guard against narrow panels.
				if (TN.Depth > 0)
				{
					const float StemX = X + KTreeGutterInset + (TN.Depth - 1) * KTreeIndentPx;
					if (StemX + KTreeGutterThick <= RightX)
					{
						// bIsLastSibling (`|/L`: stem from top down to text mid.
						// Middle child (`|/L`: stem spans the full row height.
						const float StemH = TN.bIsLastSibling ? (TextMidY - Y) : RowH;
						DrawFilledRect(Canvas,
							FVector2D(StemX, Y),
							FVector2D(KTreeGutterThick, StemH),
							CTreeGutter);
						// Elbow tick. Aligned with text mid, clipped to available width.
						const float ElbowMaxW = FMath::Min(KTreeIndentPx, RightX - StemX);
						if (ElbowMaxW > 0.f)
						{
							DrawFilledRect(Canvas,
								FVector2D(StemX, TextMidY),
								FVector2D(ElbowMaxW, KTreeGutterThick),
								CTreeGutter);
						}
					}
				}

				const float TextX = X + KTreeGutterInset + TN.Depth * KTreeIndentPx + KTreeElbowInset;
				DrawTreeNodeLine(Canvas, Font, TN, Y, RowH, TextX, RightX, bShowCurve);
				Y += RowH;
			}
		}
	}

	// ---- Region: Running Camera ---------------------------------------
	void BuildRunningCameraLines(const FPanelCtx& Ctx, FRegionLines& Out)
	{
		const UComposableCameraInstance* CameraInstance = Ctx.PCM->GetRunningCamera();
		Out.Title = TEXT("Running Camera");
		if (!CameraInstance)
		{
			Out.Lines.Add({ TEXT("(none)"), CDestroyed });
			return;
		}
		const FComposableCameraEvaluator* Camera = &CameraInstance->GetEvaluator();

		const UComposableCameraTypeAsset* TypeAsset = Camera->SourceTypeAsset.Get();
		const FString DisplayName = TypeAsset
			? TypeAsset->GetName()
			: (!Camera->CameraTags.IsEmpty() ? Camera->CameraTags.ToStringSimple() : CameraInstance->GetName());
		Out.Lines.Add({ TEXT("Class"), DisplayName, CValue });
		Out.Lines.Add({ TEXT("Tags"),
			Camera->CameraTags.IsEmpty() ? FString(TEXT("(none)")) : Camera->CameraTags.ToStringSimple(),
			CValue });
		if (Camera->IsTransient())
		{
			Out.Lines.Add({ TEXT("Life"),
				FString::Printf(TEXT("%.2f / %.2fs remaining"),
					Camera->GetRemainingLifeTime(), Camera->GetLifeTime()),
				CValue });
		}

		// Node list. Walked in EXECUTION ORDER, not CameraNodes-array index
		// order. The camera's tick loop in `AComposableCameraCameraBase::TickCamera`
		// walks `FullExecChain` (editor-built from graph exec-pin wiring) when
		// it's populated, so the Panel's display matches what the runtime
		// actually does. Falls back to linear CameraNodes order when
		// FullExecChain is absent. Matches the same fallback in TickCamera
		// so legacy / non-type-asset cameras still show correctly.
		//
		// Step numbers ([1], [2], ...) are 1-based execution positions, NOT
		// CameraNodes array indices. An earlier iteration used the array
		// index which caused user confusion when the graph's exec wiring
		// ordered nodes differently from how they were added to the array.
		//
		// SetVariable exec-chain entries are shown as indented subtle lines
		// (->arrow) interleaved between node steps so the user can see
		// "after this node runs, copy its output pin into this variable"
		//. Matching the camera's tick interleave exactly.

		const bool bHasDataBlock = Camera->OwnedRuntimeDataBlock && Camera->OwnedRuntimeDataBlock->IsValid();
		const FComposableCameraRuntimeDataBlock* DBForOutputs = bHasDataBlock
			? Camera->OwnedRuntimeDataBlock.Get()
			: nullptr;

		// Helper: emit one node header line + its output pin lines into Out.Lines.
		// Extracted so both the exec-chain walk and the fallback walk call
		// identical code.
		auto EmitNodeLines = [&](int32 StepNum, int32 NodeArrayIdx, const UComposableCameraCameraNodeBase* Node)
		{
			Out.Lines.Add({ FString::Printf(TEXT("  [%2d] %s"), StepNum,
				*Node->GetClass()->GetName()), CNeutral });

			// Emit output-pin values for this node. GatherAllPinDeclarations
			// is non-const on the base (it calls the BlueprintNativeEvent
			// GetPinDeclarations), so const_cast. Same pattern editor-side
			// SnapshotDebugState uses. The call is semantically read-only,
			// it just fills the OutPins array we pass in.
			if (!DBForOutputs) { return; }

			TArray<FComposableCameraNodePinDeclaration> Pins;
			const_cast<UComposableCameraCameraNodeBase*>(Node)->GatherAllPinDeclarations(Pins);

			TStringBuilder<192> B;
			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Output) { continue; }
				B.Reset();
				B.Append(TEXT("= "));
				ComposableCameraDebug::AppendOutputPinValue(
					B, *DBForOutputs, NodeArrayIdx, Pin.PinName, Pin.PinType, Pin.EnumType);
				// Leading whitespace on the Label places pin lines under the
				// node header's text inset; value column aligns per-node
				// because each node header is a full-line row that closes
				// the preceding KV group.
				Out.Lines.Add({
					FString::Printf(TEXT("         %s"), *Pin.PinName.ToString()),
					FString(B),
					CValue });
			}
		};

		if (TypeAsset && TypeAsset->FullExecChain.Num() > 0)
		{
			// Exec-chain path. The canonical order the camera actually ticks in.
			// Count nodes + count SetVariable entries separately for the header.
			int32 NodeStepsInChain = 0;
			int32 SetVarStepsInChain = 0;
			for (const FComposableCameraExecEntry& Entry : TypeAsset->FullExecChain)
			{
				if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode)    { ++NodeStepsInChain; }
				else if (Entry.EntryType == EComposableCameraExecEntryType::SetVariable) { ++SetVarStepsInChain; }
			}
			if (SetVarStepsInChain > 0)
			{
				Out.Lines.Add({ FString::Printf(TEXT("-- Nodes (%d, exec order; +%d var writes) --"),
					NodeStepsInChain, SetVarStepsInChain), CLabel });
			}
			else
			{
				Out.Lines.Add({ FString::Printf(TEXT("-- Nodes (%d, exec order) --"),
					NodeStepsInChain), CLabel });
			}

			int32 StepNum = 0;
			for (const FComposableCameraExecEntry& Entry : TypeAsset->FullExecChain)
			{
				switch (Entry.EntryType)
				{
					case EComposableCameraExecEntryType::CameraNode:
					{
						if (!Camera->CameraNodes.IsValidIndex(Entry.CameraNodeIndex)) { break; }
						const UComposableCameraCameraNodeBase* Node = Camera->CameraNodes[Entry.CameraNodeIndex];
						if (!Node) { break; }
						++StepNum;
						EmitNodeLines(StepNum, Entry.CameraNodeIndex, Node);
						break;
					}
					case EComposableCameraExecEntryType::SetVariable:
					{
						// Subtle, indented line between node steps: shows the
						// variable write that happens right after the previous
						// node's tick. CNeutral keeps it demoted below the
						// colored pin-value lines (the actual current variable
						// value is visible in the Variables section below).
						Out.Lines.Add({
							FString::Printf(TEXT("       -> set %s = <%s>"),
								*Entry.VariableName.ToString(),
								*Entry.SourcePinName.ToString()),
							CNeutral });
						break;
					}
				}
			}
		}
		else
		{
			// Fallback: FullExecChain absent (legacy / non-type-asset camera).
			// Walk CameraNodes linearly. Matches the fallback branch in
			// TickCamera exactly.
			int32 NodeCount = 0;
			for (const UComposableCameraCameraNodeBase* Node : Camera->CameraNodes) { if (Node) { ++NodeCount; } }
			Out.Lines.Add({ FString::Printf(TEXT("-- Nodes (%d, array order) --"), NodeCount), CLabel });

			int32 StepNum = 0;
			for (int32 i = 0; i < Camera->CameraNodes.Num(); ++i)
			{
				const UComposableCameraCameraNodeBase* Node = Camera->CameraNodes[i];
				if (!Node) { continue; }
				++StepNum;
				EmitNodeLines(StepNum, i, Node);
			}
		}

		// Exposed parameters + internal variables (read from runtime data block)
		if (TypeAsset && Camera->OwnedRuntimeDataBlock && Camera->OwnedRuntimeDataBlock->IsValid())
		{
			const FComposableCameraRuntimeDataBlock& DB = *Camera->OwnedRuntimeDataBlock;
			const TArray<FComposableCameraExposedParameter>& Params = TypeAsset->GetExposedParameters();
			if (Params.Num() > 0)
			{
				Out.Lines.Add({ FString::Printf(TEXT("-- Parameters (%d) --"), Params.Num()), CLabel });
				TStringBuilder<192> B;
				for (const FComposableCameraExposedParameter& P : Params)
				{
					B.Reset();
					B.Append(TEXT("= "));
					if (const int32* Offset = DB.ExposedParameterOffsets.Find(P.ParameterName))
					{
						ComposableCameraDebug::AppendTypedValue(B, DB, *Offset, P.PinType, P.EnumType);
					}
					else
					{
						B.Append(TEXT("(unresolved)"));
					}
					Out.Lines.Add({
						FString::Printf(TEXT("  %s"), *P.ParameterName.ToString()),
						FString(B),
						CValue });
				}
			}

			if (DB.InternalVariableOffsets.Num() > 0)
			{
				// Build a quick PinType map for formatting (same pattern as DisplayDebug).
				struct FVarTypeInfo { EComposableCameraPinType PinType; const UEnum* EnumType; };
				TMap<FName, FVarTypeInfo> VarTypes;
				VarTypes.Reserve(TypeAsset->InternalVariables.Num() + TypeAsset->ExposedVariables.Num());
				for (const FComposableCameraInternalVariable& Var : TypeAsset->InternalVariables)
				{
					VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
				}
				for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
				{
					VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
				}

				Out.Lines.Add({ FString::Printf(TEXT("-- Variables (%d) --"), DB.InternalVariableOffsets.Num()), CLabel });
				TStringBuilder<192> B;
				for (const auto& Pair : DB.InternalVariableOffsets)
				{
					EComposableCameraPinType PinType = EComposableCameraPinType::Float;
					const UEnum* EnumType = nullptr;
					if (const FVarTypeInfo* Found = VarTypes.Find(Pair.Key))
					{
						PinType = Found->PinType;
						EnumType = Found->EnumType;
					}
					B.Reset();
					B.Append(TEXT("= "));
					ComposableCameraDebug::AppendTypedValue(B, DB, Pair.Value, PinType, EnumType);
					Out.Lines.Add({
						FString::Printf(TEXT("  %s"), *Pair.Key.ToString()),
						FString(B),
						CValue });
				}
			}

			// ---- Data Block stats ----
			// Purely diagnostic view of the runtime data block's layout. Answers
			// "how big is this camera's flat storage" and "which slot dominates"
			// without having to attach a debugger.
			//
			// The data block has TWO storage pools that share the offset map
			// keys: byte `Storage` for POD slots (offset < StructSlotsOffsetBase)
			// and the typed `StructSlots` array for non-POD struct slots
			// (offset >= StructSlotsOffsetBase, indexed by Offset - base). Sizes
			// must be computed differently per pool. POD slot size is the
			// distance to the next consecutive POD offset (with `Storage.Num()`
			// as the upper bound for the last POD slot), struct slot size is
			// the struct's own `GetStructureSize()`. Subtracting a struct-pool
			// synthetic offset from a POD offset (the previous code did this
			// across the boundary) produced a phantom ~1 GB "size" for the
			// last POD slot before the struct pool, hiding which slot was
			// actually the largest.
			//
			// The four sources below are the four that actually occupy slots;
			// InputPinSourceOffsets / ExposedInputPinOffsets are pure wiring
			// tables pointing back into those slots.
			struct FSlotRef
			{
				int32 Offset;
				FComposableCameraPinKey PinKey;   // zero-initialized for non-pin slots
				FName ScalarName;                  // valid for param / var slots
				uint8 Kind;                        // 0=pin, 1=param, 2=var, 3=default
			};
			TArray<FSlotRef, TInlineAllocator<64>> Slots;
			Slots.Reserve(DB.OutputPinOffsets.Num()
						+ DB.ExposedParameterOffsets.Num()
						+ DB.InternalVariableOffsets.Num()
						+ DB.DefaultValueOffsets.Num());
			for (const auto& P : DB.OutputPinOffsets)       { Slots.Add({ P.Value, P.Key,          NAME_None, 0 }); }
			for (const auto& P : DB.ExposedParameterOffsets){ Slots.Add({ P.Value, {},             P.Key,     1 }); }
			for (const auto& P : DB.InternalVariableOffsets){ Slots.Add({ P.Value, {},             P.Key,     2 }); }
			for (const auto& P : DB.DefaultValueOffsets)    { Slots.Add({ P.Value, P.Key,          NAME_None, 3 }); }
			Slots.Sort([](const FSlotRef& A, const FSlotRef& B) { return A.Offset < B.Offset; });

			int32 LargestIdx  = INDEX_NONE;
			int32 LargestSize = 0;
			for (int32 i = 0; i < Slots.Num(); ++i)
			{
				const int32 Start = Slots[i].Offset;
				int32 Size = 0;
				if (DB.IsStructSlotOffset(Start))
				{
					// Struct-pool slot. Query the typed FInstancedStruct for
					// its actual struct size. Layout-padding context doesn't
					// apply here (each slot owns its own heap allocation).
					const FInstancedStruct& Instance = DB.GetStructSlotChecked(Start);
					if (Instance.IsValid() && Instance.GetScriptStruct())
					{
						Size = Instance.GetScriptStruct()->GetStructureSize();
					}
				}
				else
				{
					// POD slot. Look at the next sorted slot to bound the
					// size, but only if that next slot is also a POD slot;
					// otherwise we're at the boundary between the two pools
					// and must use `Storage.Num()` as the upper bound to
					// avoid the cross-pool phantom-size bug.
					int32 NextBoundary = DB.Storage.Num();
					if (i + 1 < Slots.Num())
					{
						const int32 NextOffset = Slots[i + 1].Offset;
						if (!DB.IsStructSlotOffset(NextOffset))
						{
							NextBoundary = NextOffset;
						}
					}
					Size = NextBoundary - Start;
				}
				if (Size > LargestSize) { LargestSize = Size; LargestIdx = i; }
			}

			Out.Lines.Add({ TEXT("-- Data Block --"), CLabel });
			TStringBuilder<192> DbLine;

			Out.Lines.Add({
				TEXT("  Storage"),
				FString::Printf(TEXT("%d B"), DB.Storage.Num()),
				CValue });

			DbLine.Reset();
			DbLine.Appendf(TEXT("%d"), DB.OutputPinOffsets.Num());
			if (LargestIdx != INDEX_NONE && Slots[LargestIdx].Kind == 0)
			{
				DbLine.Appendf(TEXT("  (largest: node[%d].%s, %d B)"),
					Slots[LargestIdx].PinKey.NodeIndex,
					*Slots[LargestIdx].PinKey.PinName.ToString(),
					LargestSize);
			}
			Out.Lines.Add({ TEXT("  Output pins"), FString(DbLine), CValue });

			Out.Lines.Add({
				TEXT("  Exposed params"),
				FString::Printf(TEXT("%d"), DB.ExposedParameterOffsets.Num()),
				CValue });

			Out.Lines.Add({
				TEXT("  Internal vars"),
				FString::Printf(TEXT("%d"), DB.InternalVariableOffsets.Num()),
				CValue });

			Out.Lines.Add({
				TEXT("  Defaults"),
				FString::Printf(TEXT("%d"), DB.DefaultValueOffsets.Num()),
				CValue });

			// When the largest slot is not an output pin, surface it on a
			// separate line so the "largest" signal isn't lost.
			if (LargestIdx != INDEX_NONE && Slots[LargestIdx].Kind != 0)
			{
				static const TCHAR* const KindPrefix[] = { TEXT(""), TEXT("param"), TEXT("var"), TEXT("default") };
				DbLine.Reset();
				if (Slots[LargestIdx].Kind == 3)
				{
					DbLine.Appendf(TEXT("%s[%d].%s, %d B"),
						KindPrefix[Slots[LargestIdx].Kind],
						Slots[LargestIdx].PinKey.NodeIndex,
						*Slots[LargestIdx].PinKey.PinName.ToString(),
						LargestSize);
				}
				else
				{
					DbLine.Appendf(TEXT("%s.%s, %d B"),
						KindPrefix[Slots[LargestIdx].Kind],
						*Slots[LargestIdx].ScalarName.ToString(),
						LargestSize);
				}
				Out.Lines.Add({ TEXT("  Largest slot"), FString(DbLine), CValue });
			}
		}
	}

	// ---- Region: Warnings --------------------------------------------
	//
	// Reads the FComposableCameraLogCapture ring buffer and emits one
	// line per captured entry, newest at the top. Each line is prefixed
	// with an age tag ("Xs ago" / "just now") so the user can tell
	// stale warnings from fresh ones at a glance, and colored by
	// verbosity (Error = red-ish, Warning = amber).
	//
	// Returns false when the buffer is empty AND the caller should skip
	// the region entirely (we don't want an always-on "Warnings (0)"
	// that adds panel height every frame even when nothing is wrong).
	static const FLinearColor CWarnError   (1.00f, 0.40f, 0.35f, 1.00f);
	static const FLinearColor CWarnWarning (1.00f, 0.80f, 0.35f, 1.00f);
	static const FLinearColor CWarnFatal   (1.00f, 0.25f, 0.60f, 1.00f);

	bool BuildWarningsLines(FRegionLines& Out)
	{
		TArray<FComposableCameraLogEntry> Entries;
		FComposableCameraLogCapture::GetRecentEntries(Entries);
		if (Entries.Num() == 0) { return false; }

		Out.Title = FString::Printf(TEXT("Warnings  (%d)"), Entries.Num());

		const double Now = FPlatformTime::Seconds();

		// Newest first. The ring buffer appends to the end, so we walk
		// backwards.
		for (int32 i = Entries.Num() - 1; i >= 0; --i)
		{
			const FComposableCameraLogEntry& Entry = Entries[i];

			const double AgeSeconds = FMath::Max(0.0, Now - Entry.Timestamp);
			FString AgeStr;
			if (AgeSeconds < 1.0)      { AgeStr = TEXT("just now"); }
			else if (AgeSeconds < 60.0) { AgeStr = FString::Printf(TEXT("%.0fs ago"), AgeSeconds); }
			else                        { AgeStr = FString::Printf(TEXT("%.0fm ago"), AgeSeconds / 60.0); }

			// One-letter verbosity prefix so wide category names don't eat
			// the whole line: F=Fatal, E=Error, W=Warning. The color on
			// the line itself already encodes verbosity; the letter is a
			// compact textual tag for copy/paste.
			const TCHAR* VerbTag = TEXT("?");
			FLinearColor LineColor = CNeutral;
			switch (Entry.Verbosity)
			{
				case ELogVerbosity::Fatal:   VerbTag = TEXT("F"); LineColor = CWarnFatal;   break;
				case ELogVerbosity::Error:   VerbTag = TEXT("E"); LineColor = CWarnError;   break;
				case ELogVerbosity::Warning: VerbTag = TEXT("W"); LineColor = CWarnWarning; break;
				default: break;
			}

			// Strip the "LogComposableCamera" prefix to save horizontal
			// space. Every line has the same prefix, so the remaining
			// suffix (`System` / `SystemEditor`) is what's distinguishing.
			FString CatShort = Entry.CategoryName.ToString();
			if (CatShort.StartsWith(TEXT("LogComposableCamera")))
			{
				CatShort.RightChopInline(FCString::Strlen(TEXT("LogComposableCamera")));
			}

			// Keep severity, age, and category in the measured left column;
			// long messages clip in the remaining width.
			FString DisplayMessage = Entry.Message;
			if (Entry.RepeatCount > 1)
			{
				DisplayMessage += FString::Printf(TEXT("  (x%d)"), Entry.RepeatCount);
			}
			Out.Lines.Add({
				FString::Printf(TEXT("[%s] %s %s"), VerbTag, *AgeStr, *CatShort),
				MoveTemp(DisplayMessage), LineColor });
		}

		return true;
	}

	// ---- Region: Legend -----------------------------------------------
	//
	// Matches screen colors to node/transition names. The rows come from
	// FComposableCameraViewportDebug's shared legend metadata so the panel
	// swatches and 3D gizmos use one color source.

	// Universal transition endpoint markers. Source/target colors painted
	// by DrawStandardTransitionDebug. Only relevant when at least one
	// transition CVar is on, so we gate these on the Transitions.All CVar
	// OR any per-transition entry being enabled.
	static const FLinearColor CLegendSource =
		FComposableCameraViewportDebugColors::ToLinearColor(FComposableCameraViewportDebugColors::SourcePose());
	static const FLinearColor CLegendTarget =
		FComposableCameraViewportDebugColors::ToLinearColor(FComposableCameraViewportDebugColors::TargetPose());

	/** Read an int32 CVar by name. Returns false if the CVar doesn't exist
	 *  or is zero. String lookup is done fresh each call. Fine at legend
	 *  frequency because the metadata list is small and fixed. */
	static bool IsCVarEnabled(const TCHAR* Name)
	{
		if (!Name) { return false; }
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
		return CVar && CVar->GetInt() != 0;
	}

	static bool IsLegendEntryEnabledByCVar(
		const FComposableCameraViewportDebugLegendEntry& E,
		bool bShowAllTransitions,
		bool bShowAllNodes)
	{
		return E.bIsTransition
			? (bShowAllTransitions || IsCVarEnabled(E.CVarName))
			: (bShowAllNodes       || IsCVarEnabled(E.CVarName));
	}

	static bool IsLegendEntryRelevantToRunningCamera(
		const FComposableCameraViewportDebugLegendEntry& E,
		const UComposableCameraInstance* RunningCamera)
	{
		if (!RunningCamera)
		{
			return false;
		}

		for (const UComposableCameraCameraNodeBase* Node : RunningCamera->GetCameraNodes())
		{
			if (Node && ComposableCameraViewportDebugLegend::EntryMatchesClass(E, Node->GetClass()))
			{
				return true;
			}
		}
		return false;
	}

	static bool IsLegendEntryRelevantToActiveTransitions(
		const FComposableCameraViewportDebugLegendEntry& E,
		const FComposableCameraContextStackSnapshot& StackSnapshot)
	{
		for (const FComposableCameraContextSnapshot& Context : StackSnapshot.Contexts)
		{
			if (!Context.bIsActive || Context.bIsPendingDestroy)
			{
				continue;
			}

			for (const FComposableCameraTreeNodeSnapshot& TreeNode : Context.TreeNodes)
			{
				if (TreeNode.Kind != EComposableCameraTreeNodeKind::InnerTransition || TreeNode.bDestroyed)
				{
					continue;
				}

				if (ComposableCameraViewportDebugLegend::EntryMatchesClassName(E, TreeNode.DisplayLabel))
				{
					return true;
				}
			}
			return false;
		}
		return false;
	}

	/** Populate a list of legend entries to actually show this frame.
	 *  Two parallel arrays are built. One per column (transitions on
	 *  the left, nodes on the right). Emptiness of both columns means
	 *  the region is hidden entirely by the height-pass.
	 *
	 *  Legend is only useful when viewport debug is actually drawing
	 *  colors. If the master `CCS.Debug.Viewport` gate is off, every
	 *  per-item CVar is inert and we'd end up labelling colors that
	 *  aren't on screen. Early-return empty in that case. */
	void BuildLegendRows(
		const FPanelCtx& Ctx,
		const FComposableCameraContextStackSnapshot& StackSnapshot,
		TArray<TPair<FString, FLinearColor>>& OutTransitionRows,
		TArray<TPair<FString, FLinearColor>>& OutNodeRows)
	{
		if (!IsCVarEnabled(TEXT("CCS.Debug.Viewport")))
		{
			return;
		}

		const bool bShowAllTransitions = IsCVarEnabled(TEXT("CCS.Debug.Viewport.Transitions.All"));
		const bool bShowAllNodes       = IsCVarEnabled(TEXT("CCS.Debug.Viewport.Nodes.All"));
		const UComposableCameraInstance* RunningCamera = Ctx.PCM ? Ctx.PCM->GetRunningCamera() : nullptr;
		TArray<TPair<FString, FLinearColor>> TransitionRows;

		for (const FComposableCameraViewportDebugLegendEntry& E : FComposableCameraViewportDebug::GetLegendEntries())
		{
			const bool bEnabled = IsLegendEntryEnabledByCVar(E, bShowAllTransitions, bShowAllNodes);
			if (!bEnabled) { continue; }

			if (E.bIsTransition)
			{
				if (!IsLegendEntryRelevantToActiveTransitions(E, StackSnapshot)) { continue; }
				TransitionRows.Add({ E.Label, FComposableCameraViewportDebugColors::ToLinearColor(E.Color) });
			}
			else
			{
				if (!IsLegendEntryRelevantToRunningCamera(E, RunningCamera)) { continue; }
				OutNodeRows.Add({ E.Label, FComposableCameraViewportDebugColors::ToLinearColor(E.Color) });
			}
		}

		// Universal source/target colors are painted by standard transition
		// debug only when a relevant transition row can also draw.
		if (TransitionRows.Num() > 0)
		{
			OutTransitionRows.Add({ TEXT("Source pose"), CLegendSource });
			OutTransitionRows.Add({ TEXT("Target pose"), CLegendTarget });
			for (TPair<FString, FLinearColor>& Row : TransitionRows)
			{
				OutTransitionRows.Add(MoveTemp(Row));
			}
		}
	}

	/** Number of rows the Nodes section occupies when split across two
	 *  sub-columns. First sub-column takes the ceiling half so odd counts
	 *  land with an extra entry on the left, matching typical top-to-bottom
	 *  reading order. */
	static int32 NodeSubColumnRows(int32 TotalNodeRows)
	{
		return (TotalNodeRows + 1) / 2;
	}

	/** Height (in px) the legend region would occupy this frame. Zero if
	 *  both columns are empty. Used to skip the region entirely. */
	float ComputeLegendBodyHeight(
		const TArray<TPair<FString, FLinearColor>>& TransRows,
		const TArray<TPair<FString, FLinearColor>>& NodeRows)
	{
		const int32 Rows = FMath::Max(TransRows.Num(), NodeSubColumnRows(NodeRows.Num()));
		if (Rows == 0) { return 0.f; }

		// One sub-header ("Transitions" / "Nodes") + N rows. All columns
		// share a common header line at the top, giving +1 line.
		return KLineH * (Rows + 1);
	}

	/** Render the legend in three columns: transitions on the left, then the
	 *  node list flowed into two sub-columns on the right (top-to-bottom,
	 *  left-to-right). Each row: 10x10 filled rect + 4px gap + label text.
	 *
	 *  The node list outgrew a single column once the per-node gizmo count
	 *  crossed ~10; splitting keeps the legend body at roughly the same
	 *  height as the transition list instead of forcing the panel to grow
	 *  vertically just to show all node entries. */
	void DrawLegendStructured(
		const FPanelCtx& Ctx,
		const TArray<TPair<FString, FLinearColor>>& TransRows,
		const TArray<TPair<FString, FLinearColor>>& NodeRows,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont*   Font   = Ctx.BodyFont;
		const float MaxY = BodyPos.Y + BodySize.Y;

		constexpr float KSwatchSize = 10.f;
		constexpr float KSwatchGap  = 4.f;

		// Three-column layout: transitions | nodes-A | nodes-B
		// Two inter-column gaps of KPadding. Negative ColumnW is clamped
		// to 0 so an absurdly narrow panel degrades gracefully.
		const float ColumnW = FMath::Max(0.f, (BodySize.X - 2.f * KPadding) / 3.f);
		const float Col0X   = BodyPos.X;
		const float Col1X   = BodyPos.X + ColumnW + KPadding;
		const float Col2X   = BodyPos.X + 2.f * (ColumnW + KPadding);

		// Column headers. Skip for empty columns so the layout doesn't
		// show an orphan "Transitions" / "Nodes" label above a blank list.
		float Y = BodyPos.Y;
		if (Y + KLineH > MaxY) { return; }
		if (TransRows.Num() > 0)
		{
			DrawTextLineClipped(Canvas, Font, TEXT("Transitions"),
				Col0X, Y, Col0X + ColumnW, CLabel);
		}
		if (NodeRows.Num() > 0)
		{
			// Single "Nodes" header above the first sub-column. The second
			// sub-column reads as a visual continuation; duplicating the
			// header would just add noise.
			DrawTextLineClipped(Canvas, Font, TEXT("Nodes"),
				Col1X, Y, Col1X + ColumnW, CLabel);
		}
		Y += KLineH;

		auto DrawColumn = [&](const TArray<TPair<FString, FLinearColor>>& Rows,
		                      int32 StartIdx, int32 EndExclusive, float ColX)
		{
			float RowY = Y;
			for (int32 i = StartIdx; i < EndExclusive; ++i)
			{
				if (RowY + KLineH > MaxY) { break; }
				const TPair<FString, FLinearColor>& Row = Rows[i];

				// Color swatch aligned to the text baseline. Vertically
				// centered in the line by shifting down by ~1.5px.
				DrawFilledRect(Canvas,
					FVector2D(ColX, RowY + (KLineH - KSwatchSize) * 0.5f),
					FVector2D(KSwatchSize, KSwatchSize),
					Row.Value);

				DrawTextLineClipped(Canvas, Font, Row.Key,
					ColX + KSwatchSize + KSwatchGap, RowY,
					ColX + ColumnW, CValue);

				RowY += KLineH;
			}
		};

		DrawColumn(TransRows, 0, TransRows.Num(), Col0X);

		const int32 NodeSplit = NodeSubColumnRows(NodeRows.Num());
		DrawColumn(NodeRows, 0,         NodeSplit,       Col1X);
		DrawColumn(NodeRows, NodeSplit, NodeRows.Num(), Col2X);
	}

	// ---- Structured render for the Current Pose region ---------------
	//
	// Splits the body area in two equal columns separated by KPadding, then
	// walks `R.PoseGroups`: indices [0..PoseLeftGroupCount) render into the
	// left column, the rest into the right. Each group has a tinted header
	// and KV rows; the Value-column X is computed
	// per-group from the widest label in that group so values align cleanly
	// within a group without pushing short-label groups' values far right.
	//
	// Rows are line-clipped vertically against the column's bottom edge so
	// a too-tall group (e.g. a vertically-cramped viewport) silently drops
	// trailing lines rather than overdrawing neighbouring regions. The
	// height estimator in PaintPanel sizes the region to the tallest
	// column, so under normal conditions every row has room.
	void DrawPoseStructured(
		const FPanelCtx& Ctx,
		const FRegionLines& R,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont*   Font   = Ctx.BodyFont;

		constexpr float KColumnGap     = KPadding;
		constexpr float KLabelValueGap = 10.f;

		const float ColumnW = FMath::Max(0.f, (BodySize.X - KColumnGap) * 0.5f);
		const float LeftX   = BodyPos.X;
		const float RightX  = BodyPos.X + ColumnW + KColumnGap;
		const float MaxY    = BodyPos.Y + BodySize.Y;

		auto DrawColumn = [&](float ColX, int32 StartIdx, int32 EndExclusive)
		{
			const float ColRightX = ColX + ColumnW;
			float Y = BodyPos.Y;

			for (int32 GI = StartIdx; GI < EndExclusive; ++GI)
			{
				const FPoseGroup& G = R.PoseGroups[GI];
				const float GroupH = (1 + G.Lines.Num()) * KLineH;
				const float VisibleH = FMath::Min(GroupH, MaxY - Y);
				if (VisibleH <= 0.f) { return; }
				DrawFilledRect(Canvas, FVector2D(ColX, Y),
					FVector2D(ColumnW, VisibleH),
					FLinearColor(0.12f, 0.22f, 0.34f, 0.16f));
				if (Y + KLineH > MaxY) { return; }
				DrawTextLineClipped(Canvas, Font, G.Header,
					ColX + 6.f, Y, ColRightX - 4.f, CLabel);
				Y += KLineH;

				// Per-group label alignment. Proportional font means measure
				// the widest label in this group so all values in the group
				// line up at the same X.
				float MaxLabelPx = 0.f;
				for (const FPanelLine& L : G.Lines)
				{
					MaxLabelPx = FMath::Max(MaxLabelPx,
						MeasureTextWidth(Canvas, Font, L.Label));
				}
				const float ValueX = ColX + 6.f + MaxLabelPx + KLabelValueGap;

				for (const FPanelLine& L : G.Lines)
				{
					if (Y + KLineH > MaxY) { return; }
					DrawTextLineClipped(Canvas, Font, L.Label,
						ColX + 6.f, Y, ValueX - 3.f, CNeutral);
					DrawTextLineClipped(Canvas, Font, L.Value,
						ValueX, Y, ColRightX - 4.f, L.Color);
					Y += KLineH;
				}
			}
		};

		DrawColumn(LeftX,  0,                          R.PoseLeftGroupCount);
		DrawColumn(RightX, R.PoseLeftGroupCount,       R.PoseGroups.Num());
	}
} // namespace ComposableCameraDebugPanelPrivate

#endif // !UE_BUILD_SHIPPING
