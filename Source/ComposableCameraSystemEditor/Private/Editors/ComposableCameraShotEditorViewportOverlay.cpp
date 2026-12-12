// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraShotEditorViewportClient.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Editors/ComposableCameraShotSubjectLabel.h"
#include "ComposableCameraEditorStyle.h"
#include "CanvasItem.h"
#include "CanvasTypes.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotTarget.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Math/ComposableCameraMath.h"
#include "Widgets/ComposableCameraShotSubjectGizmoUtils.h"
#include "Widgets/ComposableCameraShotViewportCanvasUtils.h"
#include "Widgets/ComposableCameraShotViewportOverlayUtils.h"

#define LOCTEXT_NAMESPACE "ComposableCameraShotEditorViewportOverlay"

namespace
{
	void DrawOverlayFill(FCanvas& Canvas, const FBox2D& Rect, FLinearColor Color)
	{
		FCanvasTileItem Tile(Rect.Min, Rect.GetSize(), Color);
		Tile.BlendMode = SE_BLEND_Translucent;
		Canvas.DrawItem(Tile);
	}

	void DrawOverlayText(FCanvas& Canvas, UFont* Font, FVector2D Position, const TCHAR* Text,
		FLinearColor Color, float MaxWidth, float TextScale = 1.f)
	{
		if (!Font || MaxWidth <= 0.f) return;
		FCanvasTextStringViewItem Item(Position, FStringView(Text), Font, Color);
		const float Scale = FMath::Min(TextScale, MaxWidth / FMath::Max(1, Font->GetStringSize(Text)));
		Item.Scale = FVector2D(Scale, Scale);
		Canvas.DrawItem(Item); // Draw consumes the view synchronously, while its stack buffer lives.
	}

	struct FShotHudCard
	{
		FCanvas& Canvas;
		TObjectPtr<UFont> Font; // Borrowed for this draw; GEngine owns the font.
		FBox2D Rect;
		const ComposableCameraSystem::ShotViewportOverlay::FHudLayout& Layout;
		int32 Row = 0;
		FShotHudCard(FCanvas& InCanvas, UFont* InFont, const ComposableCameraSystem::ShotViewportOverlay::FHudLayout& InLayout,
			FBox2D InRect, const TCHAR* Title)
			: Canvas(InCanvas), Font(InFont), Rect(InRect), Layout(InLayout)
		{
			if (!Rect.bIsValid) return;
			const float Scale = Layout.Scale;
			DrawOverlayFill(Canvas, Rect, FLinearColor(.012f, .015f, .019f, .88f));
			DrawOverlayFill(Canvas, FBox2D(Rect.Min, FVector2D(Rect.Max.X, Rect.Min.Y + Layout.HeaderHeight * Scale)), FLinearColor(.07f, .08f, .095f, .95f));
			DrawOverlayFill(Canvas, FBox2D(Rect.Min, Rect.Min + FVector2D(2.f, Layout.HeaderHeight) * Scale), FComposableCameraEditorColors::CameraNodeTitle);
			DrawOverlayText(Canvas, Font.Get(), Rect.Min + FVector2D(10.f, 5.f) * Scale, Title, FLinearColor::White, Rect.GetSize().X - 20.f * Scale, Scale);
		}
		void Add(const TCHAR* Label, const TCHAR* Value, FLinearColor Color = FLinearColor(.9f, .92f, .95f))
		{
			using namespace ComposableCameraSystem::ShotViewportOverlay;
			if (Row >= Layout.Rows(Rect)) return;
			const float Scale = Layout.Scale;
			const double Y = Rect.Min.Y + (FHudLayout::HeaderHeight + Row++ * FHudLayout::RowHeight) * Scale;
			if ((Row & 1) == 0) DrawOverlayFill(Canvas, FBox2D(FVector2D(Rect.Min.X, Y), FVector2D(Rect.Max.X, Y + FHudLayout::RowHeight * Scale)), FLinearColor(.1f, .11f, .12f, .15f));
			DrawOverlayText(Canvas, Font.Get(), FVector2D(Rect.Min.X + 10.f * Scale, Y + 2.f * Scale), Label, FLinearColor(.55f, .6f, .65f), 66.f * Scale, Scale);
			DrawOverlayText(Canvas, Font.Get(), FVector2D(Rect.Min.X + 84.f * Scale, Y + 2.f * Scale), Value, Color, Rect.GetSize().X - 94.f * Scale, Scale);
		}
	};


	// Handle visuals: placement anchor and aim anchor.
	constexpr float kHandleAnchorRadius = 10.f;
	constexpr float kHandleHoverRadiusBoost = 1.3f;
	constexpr float kHandleHitRadius = 14.f;
	const FLinearColor kHandlePlacementColor (1.f, 0.85f, 0.2f, 1.f); // yellow - Placement
	const FLinearColor kHandleAimColor (0.4f, 0.8f, 1.f, 1.f); // cyan - Aim
	const FLinearColor kHandleDisabledColor (0.45f, 0.45f, 0.5f, 0.6f); // greyed out
	const FLinearColor kHandleCrossColor (0.05f, 0.05f, 0.05f, 1.f); // dark cross overlay

	// Zone overlay visuals: Cinemachine-style framing zones.
	//
	// Each enabled `FShotScreenZones` paints two nested rectangles
	// centered on the anchor's authored `ScreenPosition` (NOT on the
	// anchor's projected pixel - the anchor floats inside the zone and
	// its drift relative to ScreenPosition is exactly the visual diagnosis
	// the zone overlay is meant to surface). Rendering uses translucent
	// fills (no border lines): a solid-fill inner rect for the dead zone,
	// plus four soft-zone "ring" tiles between dead and soft.
	//
	// Edges of both rects are LMB drag targets for single-side padding
	// edits. `kZoneEdgeHitThickness` is the hit-grab region perpendicular
	// to the edge - generous so designers can grab a thin edge without
	// pixel-precision aim. Hovered / actively-dragged edges get a thin
	// highlight line as visual feedback (the only line drawn in the zone
	// overlay; the resting state is fills only).
	constexpr float kZoneEdgeHitThickness = 8.f;
	constexpr float kZoneEdgeHighlightThickness = 2.5f;

	const FLinearColor kZoneDeadFillPlacement (1.f, 0.85f, 0.2f, 0.18f); // yellow ~18% - Placement
	const FLinearColor kZoneSoftFillPlacement (1.f, 0.85f, 0.2f, 0.08f); // yellow ~8%
	const FLinearColor kZoneDeadFillAim (0.4f, 0.8f, 1.f, 0.18f); // cyan ~18% - Aim
	const FLinearColor kZoneSoftFillAim (0.4f, 0.8f, 1.f, 0.08f); // cyan ~8%
	const FLinearColor kZoneEdgeHighlightColor(1.f, 1.f, 1.f, 0.85f); // white-ish on hover/drag

}

void FComposableCameraShotEditorViewportClient::DrawCanvas(FViewport& InViewport, FSceneView& View, FCanvas& Canvas)
{
	FEditorViewportClient::DrawCanvas(InViewport, View, Canvas);

	if (!ActiveShot || !ActiveHost.IsValid())
	{
		CachedHandles.Reset();
		return;
	}
	if (bShowDiagnosticHud) DrawDiagnosticHud(Canvas);

	// D.4: draw screen-position handles on top of the HUD overlay.
	if (bShowCompositionGuides)
	{
		DrawHandles(InViewport, Canvas);
		DrawSubjectHandles(Canvas);
		if (ShowOrbitControl()) DrawOrbitControl(Canvas);
	}
	else
	{
		CachedHandles.Reset();
	}
}

void FComposableCameraShotEditorViewportClient::DrawDiagnosticHud(FCanvas& Canvas)
{
	using namespace ComposableCameraSystem::ShotViewportOverlay;
	using namespace ComposableCameraSystem::ShotEditorCanvas;
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font) return;
	const FIntRect RenderRect = GetRenderRect();
	const float Scale = ValidScale(Canvas.GetDPIScale());
	const FBox2D Image(ViewportToCanvas(FVector2D(RenderRect.Min), Scale), ViewportToCanvas(FVector2D(RenderRect.Max), Scale));
	const FHudLayout Layout = HudLayout(Image);
	if (!Layout.Camera.bIsValid) return;

	FShotHudCard Camera(Canvas, Font, Layout, Layout.Camera, TEXT("CAMERA"));
	FShotHudCard Composition(Canvas, Font, Layout, Layout.Composition, TEXT("COMPOSITION"));
	TCHAR Value[160];
	const FVector Position = GetViewLocation();
	const FRotator Rotation = GetViewRotation();
	Camera.Add(TEXT("View"), CurrentMode == EShotEditorMode::Drag ? TEXT("Compose") : TEXT("Inspect"));
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%d x %d  |  %.3f"), RenderRect.Width(), RenderRect.Height(), GetCameraAspectRatio());
	Camera.Add(TEXT("Frame"), Value);
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f, %.1f, %.1f cm"), Position.X, Position.Y, Position.Z);
	Camera.Add(TEXT("Position"), Value);
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("P %.1f  Y %.1f  R %.1f"), Rotation.Pitch, Rotation.Yaw, Rotation.Roll);
	Camera.Add(TEXT("Rotation"), Value);
	if (ActiveShot->Lens.FOVMode == EShotFOVMode::Manual && bHasCachedPriorPose && !FMath::IsNearlyEqual(ActiveShot->Lens.ManualFOV, ViewFOV, .05f))
		FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f -> %.1f deg"), ActiveShot->Lens.ManualFOV, ViewFOV);
	else FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f deg"), ViewFOV);
	Camera.Add(TEXT("FOV"), Value);
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f cm"), CachedFocusDistance);
	Camera.Add(TEXT("Focus"), bCachedDoFValid ? Value : TEXT("Not driven"));
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("f/%.2f"), CachedAperture);
	Camera.Add(TEXT("Aperture"), bCachedDoFValid ? Value : TEXT("Not driven"));
	if (bHasCachedPriorPose && CachedPriorRoll != TNumericLimits<float>::Max() && FMath::Abs(FRotator::NormalizeAxis(ActiveShot->Roll - CachedPriorRoll)) >= .05f)
		FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f -> %.1f deg"), ActiveShot->Roll, CachedPriorRoll);
	else FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f deg"), ActiveShot->Roll);
	Camera.Add(TEXT("Roll"), Value);

	const FShotPlacement& Placement = ActiveShot->Placement;
	Composition.Add(TEXT("Follow"), Placement.Mode == EShotPlacementMode::AnchorOrbit ? TEXT("Anchor Orbit") : Placement.Mode == EShotPlacementMode::AnchorAtScreen ? TEXT("Anchor At Screen") : TEXT("Fixed World Position"));
	if (bHasCachedPriorPose && CachedPriorDistance > 0.f && !FMath::IsNearlyEqual(Placement.Distance, CachedPriorDistance, .05f))
		FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f -> %.1f cm"), Placement.Distance, CachedPriorDistance);
	else FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f cm"), Placement.Distance);
	Composition.Add(TEXT("Distance"), Placement.Mode == EShotPlacementMode::FixedWorldPosition ? TEXT("Unused") : Value);

	FVector AnchorWorld = FVector::ZeroVector;
	const bool bAimUsed = ActiveShot->Aim.Mode == EShotAimMode::LookAtAnchor;
	const bool bAnchorOK = bAimUsed && EnsureEffectiveShotCache()
		&& CachedEffectiveShot.Aim.AimAnchor.ResolveWorldPosition(CachedEffectiveShot.Targets, AnchorWorld);
	FVector2D Projected = FVector2D::ZeroVector;
	const bool bInFront = bAnchorOK && ComposableCameraSystem::ProjectWorldPointToScreen(AnchorWorld, Position, Rotation,
		FMath::Tan(FMath::DegreesToRadians(ViewFOV * .5f)), GetCameraAspectRatio(), Projected);
	const FLinearColor StateColor = !bAimUsed || bInFront ? FComposableCameraEditorColors::CameraNodeTitle : FLinearColor(1.f, .45f, .25f);
	Composition.Add(TEXT("Aim"), !bAimUsed ? TEXT("Disabled") : !bAnchorOK ? TEXT("Unresolved") : !bInFront ? TEXT("Behind camera") : TEXT("Resolved"), StateColor);
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.3f, %.3f"), ActiveShot->Aim.ScreenPosition.X, ActiveShot->Aim.ScreenPosition.Y);
	Composition.Add(TEXT("Target"), bAimUsed ? Value : TEXT("Unused"));
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.3f, %.3f"), Projected.X, Projected.Y);
	Composition.Add(TEXT("Projected"), bInFront ? Value : TEXT("--"));
	const FVector2D Drift = Projected - ActiveShot->Aim.ScreenPosition;
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.3f, %.3f"), Drift.X, Drift.Y);
	Composition.Add(TEXT("Drift"), bInFront ? Value : TEXT("--"));
	Composition.Add(TEXT("Basis"), Placement.Mode != EShotPlacementMode::AnchorOrbit ? TEXT("Unused")
		: Placement.BasisFrame == EShotPlacementBasisFrame::World ? TEXT("World")
		: Placement.BasisFrame == EShotPlacementBasisFrame::InheritFromActor ? TEXT("Subject") : TEXT("Two Subjects"));
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("Y %.1f  P %.1f deg"), Placement.LocalCameraDirection.X, Placement.LocalCameraDirection.Y);
	Composition.Add(TEXT("Orbit"), Placement.Mode == EShotPlacementMode::AnchorOrbit ? Value : TEXT("Unused"));
	FCString::Snprintf(Value, UE_ARRAY_COUNT(Value), TEXT("%.1f, %.1f, %.1f cm"), AnchorWorld.X, AnchorWorld.Y, AnchorWorld.Z);
	Composition.Add(TEXT("Aim World"), bAnchorOK ? Value : TEXT("--"));
}

void FComposableCameraShotEditorViewportClient::DrawOrbitControl(FCanvas& Canvas)
{
	using namespace ComposableCameraSystem::ShotViewportOverlay;
	using namespace ComposableCameraSystem::ShotEditorCanvas;
	const FIntRect RenderRect = GetRenderRect();
	const float Scale = ValidScale(Canvas.GetDPIScale());
	const FBox2D Image(ViewportToCanvas(FVector2D(RenderRect.Min), Scale), ViewportToCanvas(FVector2D(RenderRect.Max), Scale));
	const FOrbitControlLayout Layout = OrbitLayout(Image);
	if (!Layout.IsVisible()) return;
	OrbitControlDpiScale = Scale;
	const auto Session = AuthoringSession.Pin();
	const bool bInteractive = CurrentMode == EShotEditorMode::Drag && (!Session || Session->CanEdit());
	const bool bHighlighted = bInteractive && (HoveredHandleType == EHandleType::OrbitDirection || ActiveDragHandleType == EHandleType::OrbitDirection);
	const FLinearColor Accent = bInteractive ? FComposableCameraEditorColors::CameraNodeTitle : FLinearColor(.4f, .43f, .46f);
	DrawOverlayFill(Canvas, Layout.Panel, FLinearColor(.015f, .02f, .025f, .85f));
	DrawOverlayFill(Canvas, FBox2D(Layout.Panel.Min, FVector2D(Layout.Panel.Max.X, Layout.Panel.Min.Y + 22.f)), FLinearColor(.07f, .08f, .095f, .95f));
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	DrawOverlayText(Canvas, Font, Layout.Panel.Min + FVector2D(10.f, 4.f), TEXT("ORBIT  /  LOCAL BASIS"), FLinearColor(.8f, .84f, .88f), 144.f);
	FCanvasNGonItem Disc(Layout.Center, FVector2D(Layout.Radius, Layout.Radius), 36, FLinearColor(.04f, .05f, .065f, 1.f));
	Canvas.DrawItem(Disc);
	const auto Project = [&](const FVector& Point) { return Layout.Center + FVector2D(Point.Y, -Point.Z) * Layout.Radius; };
	const auto GridSegment = [&](const FVector& A, const FVector& B)
	{
		FCanvasLineItem Line(Project(A), Project(B));
		const bool bFront = A.X + B.X >= 0.f;
		Line.SetColor(bFront ? FLinearColor(.4f, .46f, .52f, bHighlighted ? .9f : .65f) : FLinearColor(.2f, .24f, .28f, .35f));
		Line.LineThickness = bFront ? 1.f : .5f;
		Canvas.DrawItem(Line);
	};
	// Latitude circles and longitude great circles. Fixed segment counts, no transient arrays.
	for (int32 Latitude = -60; Latitude <= 60; Latitude += 30)
	{
		FVector Previous = OrbitGlobePoint(FVector2D(0.f, Latitude));
		for (int32 Step = 1; Step <= 24; ++Step)
		{
			const FVector Point = OrbitGlobePoint(FVector2D(Step * 15.f, Latitude));
			GridSegment(Previous, Point); Previous = Point;
		}
	}
	for (int32 Longitude = 0; Longitude < 180; Longitude += 30)
	{
		FVector Previous = OrbitGlobePoint(FVector2D(Longitude, 0.f));
		for (int32 Step = 1; Step <= 24; ++Step)
		{
			const FVector Point = OrbitGlobePoint(FVector2D(Longitude, Step * 15.f));
			GridSegment(Previous, Point); Previous = Point;
		}
	}
	FVector2D Previous = Layout.Center + FVector2D(Layout.Radius, 0.f);
	for (int32 Step = 1; Step <= 36; ++Step)
	{
		const float Angle = Step * (2.f * PI / 36.f);
		const FVector2D Point = Layout.Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Layout.Radius;
		FCanvasLineItem Rim(Previous, Point); Rim.SetColor(Accent); Rim.LineThickness = bHighlighted ? 2.f : 1.f;
		Canvas.DrawItem(Rim); Previous = Point;
	}
	const FVector CameraPoint = OrbitGlobePoint(ActiveShot->Placement.LocalCameraDirection);
	const FVector2D Marker = Project(CameraPoint);
	FCanvasLineItem Radial(Layout.Center, Marker); Radial.SetColor(Accent); Radial.LineThickness = 1.5f; Canvas.DrawItem(Radial);
	FCanvasNGonItem Dot(Marker, FVector2D(4.f, 4.f), 12, CameraPoint.X >= 0.f ? Accent : FLinearColor(.6f, .64f, .68f));
	Canvas.DrawItem(Dot);
	TCHAR Angles[80];
	FCString::Snprintf(Angles, UE_ARRAY_COUNT(Angles), TEXT("Y %.1f   P %.1f"), ActiveShot->Placement.LocalCameraDirection.X, ActiveShot->Placement.LocalCameraDirection.Y);
	DrawOverlayText(Canvas, Font, Layout.Panel.Min + FVector2D(12.f, 113.f), Angles, FLinearColor(.9f, .93f, .95f), 140.f);
	const TCHAR* Hint = bInteractive ? TEXT("Drag orbit  |  Wheel distance")
		: Session && !Session->CanEdit() ? TEXT("Read-only source") : TEXT("Compose mode to edit");
	DrawOverlayText(Canvas, Font, Layout.Panel.Min + FVector2D(12.f, 128.f), Hint, FLinearColor(.5f, .56f, .61f), 140.f);
	if (bInteractive)
	{
		FHandleScreenPosCache Hit;
		Hit.Type = EHandleType::OrbitDirection;
		Hit.PixelPos = CanvasToViewport(Layout.Center, Scale);
		Hit.HitArea = CanvasHitAreaToViewport(FBox2D(Layout.Center - FVector2D(Layout.Radius, Layout.Radius), Layout.Center + FVector2D(Layout.Radius, Layout.Radius)), Scale);
		CachedHandles.Add(Hit);
	}
}

void FComposableCameraShotEditorViewportClient::DrawSubjectHandles(FCanvas& Canvas)
{
	if (!ShowSubjectGuides() || !EnsureEffectiveShotCache()) return;
	using namespace ComposableCameraSystem::ShotSubjectGizmo;
	using namespace ComposableCameraSystem::ShotEditorCanvas;
	const float Scale = ValidScale(Canvas.GetDPIScale());
	const FIntRect RenderRect = GetRenderRect();
	if (RenderRect.Width() <= 0 || RenderRect.Height() <= 0) return;
	const FBox2D Image(FVector2D(RenderRect.Min), FVector2D(RenderRect.Max));
	const FBox2D CanvasImage(ViewportToCanvas(Image.Min, Scale), ViewportToCanvas(Image.Max, Scale));
	const auto Session = AuthoringSession.Pin();
	const bool bEditable = CurrentMode == EShotEditorMode::Drag && Session && Session->CanEdit();
	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	const auto DrawLabel = [&](FVector2D Position, const TCHAR* Text, FLinearColor Color, float Width)
	{
		const double Margin = 2.;
		const double Height = Font ? Font->GetMaxCharHeight() : 0.;
		if (CanvasImage.GetSize().X < 2. * Margin || CanvasImage.GetSize().Y < Height + 2. * Margin) return;
		Position.X = FMath::Clamp(Position.X, CanvasImage.Min.X + Margin, CanvasImage.Max.X - Margin);
		Position.Y = FMath::Clamp(Position.Y, CanvasImage.Min.Y + Margin, CanvasImage.Max.Y - Height - Margin);
		DrawOverlayText(Canvas, Font, Position, Text, Color, FMath::Min(Width, float(CanvasImage.Max.X - Position.X - Margin)));
	};
	for (int32 Index = 0; Index < CachedEffectiveShot.Targets.Num(); ++Index)
	{
		const auto& Subject = CachedEffectiveShot.Targets[Index];
		if (!ActiveShot->Targets.IsValidIndex(Index)) continue;
		FSubjectGeometry Geometry;
		if (!Resolve(Subject.Target, Geometry)) continue;
		FVector2D PivotPixel;
		if (!ProjectWorldToViewport(Geometry.Pivot, PivotPixel)) continue;
		TCHAR Label[32];
		ComposableCameraSystem::ShotSubjectLabels::WriteLabel(Index, Label);
		if (Image.IsInside(PivotPixel))
			DrawLabel(ViewportToCanvas(PivotPixel, Scale) + FVector2D(8.f, -20.f), Label, FLinearColor::White, 96.f);
		// Approximate constant 36-Slate-unit axis length, stable across camera distance and editor DPI.
		const double Depth = GetViewRotation().Quaternion().UnrotateVector(Geometry.Pivot - GetViewLocation()).X;
		const double AxisLength = FMath::Max(1., Depth * 2. * FMath::Tan(FMath::DegreesToRadians(ViewFOV * .5f))
			* 36. * Scale / FMath::Max(1, RenderRect.Width()));
		const auto AddHandle = [&](EHandleType Type, int32 AxisIndex, float Sign, const FVector& Point, const FVector& Direction, FLinearColor Color)
		{
			FVector2D Pixel, AxisPixel;
			if (!ProjectWorldToViewport(Point, Pixel) || !ProjectWorldToViewport(Point + Direction * AxisLength, AxisPixel)
				|| !Image.IsInside(Pixel)) return;
			const FVector2D PixelsPerUnit = (AxisPixel - Pixel) / AxisLength;
			const bool bDraggable = bEditable && CanDrag(PixelsPerUnit);
			const bool bHover = HoveredHandleType == Type && HoveredSubjectIndex == Index
				&& HoveredSubjectAxis == AxisIndex && HoveredSubjectFaceSign == Sign;
			const bool bActive = ActiveDragHandleType == Type && ActiveSubjectHandle.SubjectIndex == Index
				&& ActiveSubjectHandle.AxisIndex == AxisIndex && ActiveSubjectHandle.FaceSign == Sign;
			if (!bDraggable) Color = kHandleDisabledColor;
			const FVector2D Center = ViewportToCanvas(Pixel, Scale);
			const float Radius = bHover || bActive ? 6.f : 4.f;
			if (Type == EHandleType::SubjectOffsetAxis)
			{
				FCanvasLineItem AxisLine(ViewportToCanvas(PivotPixel, Scale), Center);
				AxisLine.SetColor(Color); AxisLine.LineThickness = bHover || bActive ? 2.5f : 1.5f; Canvas.DrawItem(AxisLine);
				const TCHAR* Name = AxisIndex == 0 ? TEXT("X") : AxisIndex == 1 ? TEXT("Y") : TEXT("Z");
				DrawLabel(Center + FVector2D(6.f, -12.f), Name, Color, 20.f);
			}
			FCanvasNGonItem Disc(Center, FVector2D(Radius), 12, Color); Canvas.DrawItem(Disc);
			if (!bDraggable || CachedHandles.Num() >= CachedHandles.Max()) return;
			FHandleScreenPosCache Hit;
			Hit.Type = Type; Hit.SubjectIndex = Index; Hit.SubjectCount = ActiveShot->Targets.Num();
			Hit.AxisIndex = AxisIndex; Hit.FaceSign = Sign; Hit.PixelPos = Pixel; Hit.PixelsPerUnit = PixelsPerUnit;
			Hit.SubjectRenderRect = RenderRect;
			Hit.SubjectIdentity.Capture(ActiveShot->Targets[Index].Target);
			Hit.ResolvedSubjectActor = Subject.Target.Actor.Get();
			Hit.AuthoredOffset = ActiveShot->Targets[Index].Target.Offset;
			Hit.AuthoredExtent = ActiveShot->Targets[Index].ManualBoundsExtent;
			Hit.HitArea = FBox2D(FVector2D(FMath::Max(double(RenderRect.Min.X), Pixel.X - 8. * Scale), FMath::Max(double(RenderRect.Min.Y), Pixel.Y - 8. * Scale)),
				FVector2D(FMath::Min(double(RenderRect.Max.X), Pixel.X + 8. * Scale), FMath::Min(double(RenderRect.Max.Y), Pixel.Y + 8. * Scale)));
			CachedHandles.Add(Hit);
		};
		// Bounds faces first: offset axis endpoints take priority when controls overlap.
		if (Subject.BoundsShape == EShotTargetBoundsShape::ManualExtent)
			for (int32 AxisIndex = 0; AxisIndex < 3; ++AxisIndex)
				for (const float Sign : { -1.f, 1.f })
				{
					const FVector Direction = Axis(AxisIndex);
					AddHandle(EHandleType::SubjectBoundsFace, AxisIndex, Sign,
						Geometry.Pivot + Direction * FMath::Max(0., Subject.ManualBoundsExtent[AxisIndex]) * Sign,
						Direction, FLinearColor(1.f, .75f, .25f));
				}
		for (int32 AxisIndex = 0; AxisIndex < 3; ++AxisIndex)
		{
			const FVector Direction = Geometry.OffsetRotation.RotateVector(Axis(AxisIndex));
			const FLinearColor Color = AxisIndex == 0 ? FLinearColor(1.f, .25f, .25f) : AxisIndex == 1 ? FLinearColor(.25f, 1.f, .25f) : FLinearColor(.3f, .5f, 1.f);
			AddHandle(EHandleType::SubjectOffsetAxis, AxisIndex, 1.f, Geometry.Pivot + Direction * AxisLength, Direction, Color);
		}
	}
}

// D.4 implementation

FVector2D FComposableCameraShotEditorViewportClient::NormalizedScreenToPixel(const FVector2D& ScreenPos, const FIntPoint&) const
{
	// Solver convention: ScreenPos in [-0.5, 0.5], +Y up.
	// Pixel convention: origin top-left, +Y down.
	const FIntRect Rect = GetRenderRect();
	const FIntPoint Size = Rect.Size();
	const FIntPoint Origin = Rect.Min;
	return FVector2D(Origin.X + (ScreenPos.X + 0.5f) * Size.X,
		Origin.Y + (0.5f - ScreenPos.Y) * Size.Y);
}

FVector2D FComposableCameraShotEditorViewportClient::PixelToNormalizedScreen(int32 PixelX, int32 PixelY, const FIntPoint&) const
{
	const FIntRect Rect = GetRenderRect();
	const FIntPoint Size = Rect.Size();
	const FIntPoint Origin = Rect.Min;
	const float W = static_cast<float>(FMath::Max(Size.X, 1));
	const float H = static_cast<float>(FMath::Max(Size.Y, 1));
	return FVector2D(static_cast<float>(PixelX - Origin.X) / W - 0.5f,
		0.5f - static_cast<float>(PixelY - Origin.Y) / H);
}

void FComposableCameraShotEditorViewportClient::DrawHandles(FViewport& InViewport, FCanvas& Canvas)
{
	CachedHandles.Reset();
	if (!HasValidActiveShot())
	{
		return;
	}

	const FIntPoint VPSize = GetRenderSize();
	using namespace ComposableCameraSystem::ShotEditorCanvas;
	const float CanvasScale = ValidScale(Canvas.GetDPIScale());
	const float CanvasWidth = static_cast<float>(VPSize.X) / CanvasScale;
	const float CanvasHeight = static_cast<float>(VPSize.Y) / CanvasScale;
	const auto ScreenToCanvas = [&](const FVector2D& ScreenPosition)
	{
		return ViewportToCanvas(NormalizedScreenToPixel(ScreenPosition, VPSize), CanvasScale);
	};

	// Per-mode drawing rules:
	// - All modes draw handles at the LIVE PROJECTION of each anchor's
	// resolved world point through the current camera. This makes the
	// handle "follow the anchor's actor" - changing
	// `Placement.PlacementAnchor.TargetIndex` visibly moves the yellow
	// handle to wherever the new target projects, even before the
	// designer drags it.
	// - Exception: while a handle is *actively being dragged*, it
	// follows the cursor (which equals the just-written
	// `Placement.ScreenPosition` / `Aim.ScreenPosition`) so the drag
	// UX is responsive without a one-frame lag.
	// - Drag mode: full color, hit-tested. Free: greyed out,
	// non-interactive.
	const TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin();
	const bool bInteractive = CurrentMode == EShotEditorMode::Drag && (!Session || Session->CanEdit());
	const bool bDisabled = !bInteractive;

	// Screen controls require both the selected editor section and a consuming solver mode.
	const bool bShowAim = ShowLookAtHandle();
	const bool bShowPlacement = ShowFollowHandle();
	const bool bAimDisabled = bDisabled;
	const bool bAimInteractive = bInteractive && bShowAim;
	const bool bPlacementDisabled = bDisabled;
	const bool bPlacementInteractive = bInteractive && bShowPlacement;

	UFont* HandleLabelFont = GEngine ? GEngine->GetSmallFont() : nullptr;

	// Pre-compute camera state for live projection.
	const FVector CamPos = GetViewLocation();
	const FRotator CamRot = GetViewRotation();
	const float LiveAspect = GetCameraAspectRatio();
	const float TanHalfHOR = FMath::Tan(FMath::DegreesToRadians(ViewFOV * 0.5f));

	// Helper: draw filled circle + cross overlay at a given pixel pos.
	auto DrawHandleAt = [&Canvas](const FVector2D& PixelPos, float Radius, const FLinearColor& Fill, bool bWithCross)
	{
		FCanvasNGonItem Disc(PixelPos, FVector2D(Radius, Radius), 24, Fill);
		Canvas.DrawItem(Disc);

		if (bWithCross)
		{
			const float CrossArm = Radius * 0.55f;
			FCanvasLineItem H(FVector2D(PixelPos.X - CrossArm, PixelPos.Y),
				FVector2D(PixelPos.X + CrossArm, PixelPos.Y));
			H.SetColor(kHandleCrossColor);
			H.LineThickness = 1.5f;
			Canvas.DrawItem(H);

			FCanvasLineItem V(FVector2D(PixelPos.X, PixelPos.Y - CrossArm),
				FVector2D(PixelPos.X, PixelPos.Y + CrossArm));
			V.SetColor(kHandleCrossColor);
			V.LineThickness = 1.5f;
			Canvas.DrawItem(V);
		}
	};

	// Project the resolved anchor world point through the current camera.
	// `AnchorAccessor` extracts the relevant anchor from the override-
	// resolved EffectiveShot. Returns false (OutNorm untouched) when the
	// anchor can't resolve or the world point is behind camera - caller
	// falls back to the authored ScreenPosition in that case so the
	// handle stays visible during transient unresolvable states.
	auto ProjectAnchorWorld = [&](auto AnchorAccessor, FVector2D& OutNorm) -> bool
	{
		FComposableCameraShot EffectiveShot;
		FVector AnchorWorld;
		if (!BuildEffectiveShotForPreview(EffectiveShot))
		{
			return false;
		}
		const FComposableCameraAnchorSpec& Anchor = AnchorAccessor(EffectiveShot);
		if (!Anchor.ResolveWorldPosition(EffectiveShot.Targets, AnchorWorld))
		{
			return false;
		}
		FVector2D Projected;
		if (!ComposableCameraSystem::ProjectWorldPointToScreen(AnchorWorld, CamPos, CamRot, TanHalfHOR, LiveAspect, Projected))
		{
			return false;
		}
		OutNorm = Projected;
		return true;
	};

	auto DrawAnchorHandle = [&](EHandleType HandleType,
		const FVector2D& AuthoredScreenPos,
		auto AnchorAccessor,
		const FLinearColor& AnchorColor,
		const TCHAR* LabelText,
		bool bHandleDisabled,
		bool bHandleInteractive)
	{
		// The disc represents the AUTHORED ScreenPosition - the designer's
		// "I want the anchor here" target - so it always
		// renders at `AuthoredScreenPos`, regardless of whether zones
		// are on or where the anchor currently projects. Drag mutates
		// this same field, so the disc naturally tracks the cursor 1:1.
		// The anchor's actual projected position (which can drift away
		// from SP inside the dead zone) is shown as a separate read-only
		// marker further down - only when zones are enabled, because
		// zones-off keeps projection SP and the marker would just
		// double-stamp the disc.
		const FVector2D NormPos = AuthoredScreenPos;
		const FVector2D PixelPos = ScreenToCanvas(NormPos);
		// Anchor hover should only fire when the cursor is on the anchor's
		// own disc - NOT when it's on one of the anchor's zone edges (which
		// also share `HoveredHandleType == HandleType`). The `!bHoveredIsZoneEdge`
		// guard separates the two so zone-edge hover doesn't visually inflate
		// the anchor disc.
		const bool bHovered = bHandleInteractive
			&& HoveredHandleType == HandleType
			&& !bHoveredIsZoneEdge
			&& ActiveDragHandleType == EHandleType::None;
		// Likewise: the anchor "is being dragged" only when the active drag
		// is the anchor disc itself, not a zone edge attached to this anchor.
		const bool bDragging = ActiveDragHandleType == HandleType
			&& !bActiveDragIsZoneEdge;
		const FLinearColor Fill = bHandleDisabled ? kHandleDisabledColor: AnchorColor;
		const float Radius = (bHovered || bDragging)
			? kHandleAnchorRadius * kHandleHoverRadiusBoost: kHandleAnchorRadius;
		DrawHandleAt(PixelPos, Radius, Fill, /*bWithCross=*/!bHandleDisabled);

		// Centered label above the disc - same hue family as the handle but
		// drops to the disabled grey when the handle is non-interactive so
		// the visual coupling between text + disc is preserved.
		if (HandleLabelFont && LabelText)
		{
			const FVector2D LabelPos(PixelPos.X,
				PixelPos.Y - Radius - 14.f);
			FCanvasTextItem Label(LabelPos, FText::FromString(LabelText),
				HandleLabelFont, Fill);
			Label.bCentreX = true;
			Label.EnableShadow(FLinearColor::Black);
			Canvas.DrawItem(Label);
		}

		// E.1: hover tooltip - when the cursor is over an interactive handle
		// (Drag mode + mode-config that consumes ScreenPosition), show
		// authored ScreenPosition + projected world position + Distance
		// (Placement only) below-right of the disc. Designer doesn't need
		// the Details panel open just to inspect anchor values during
		// rapid composition iteration. Resolves the anchor world position
		// inline because it's only computed on hover (rare, no hot-path
		// concern) - keeps the lambda free of extra threaded outputs.
		if (bHovered && HandleLabelFont)
		{
			FVector AnchorWorld = FVector::ZeroVector;
			bool bHaveWorld = false;
			{
				FComposableCameraShot EffectiveShot;
				if (BuildEffectiveShotForPreview(EffectiveShot))
				{
					const FComposableCameraAnchorSpec& Anchor =
						AnchorAccessor(EffectiveShot);
					bHaveWorld = Anchor.ResolveWorldPosition(EffectiveShot.Targets, AnchorWorld);
				}
			}

			TArray<FString, TInlineAllocator<4>> Lines;
			Lines.Add(FString::Printf(TEXT("%s anchor"), LabelText));
			if (HandleType == EHandleType::PlacementAnchor)
			{
				Lines.Add(FString::Printf(TEXT("Distance: %.1f cm"),
					ActiveShot->Placement.Distance));
			}
			Lines.Add(FString::Printf(TEXT("Screen: (%.3f, %.3f)"),
				AuthoredScreenPos.X, AuthoredScreenPos.Y));
			Lines.Add(bHaveWorld
				? FString::Printf(TEXT("World: (%.0f, %.0f, %.0f)"),
					AnchorWorld.X, AnchorWorld.Y, AnchorWorld.Z)
				: FString(TEXT("World: unresolved")));

			float TipY = PixelPos.Y + Radius + 6.f;
			const float TipX = PixelPos.X + Radius + 6.f;
			for (const FString& Line: Lines)
			{
				FCanvasTextItem Item(FVector2D(TipX, TipY),
					FText::FromString(Line),
					HandleLabelFont, Fill);
				Item.EnableShadow(FLinearColor::Black);
				Canvas.DrawItem(Item);
				TipY += 14.f;
			}
		}

		if (bHandleInteractive)
		{
			FHandleScreenPosCache AnchorCache;
			AnchorCache.PixelPos = CanvasToViewport(PixelPos, CanvasScale);
			AnchorCache.Type = HandleType;
			AnchorCache.bIsZoneEdge = false;
			// Anchor hit area = square inscribing the hit-test radius. Square
			// (vs. true circle) keeps hit math uniform with edge entries while
			// only marginally over-claiming the corner pixels.
			AnchorCache.HitArea = CanvasHitAreaToViewport(FBox2D(PixelPos - FVector2D(kHandleHitRadius, kHandleHitRadius),
				PixelPos + FVector2D(kHandleHitRadius, kHandleHitRadius)), CanvasScale);
			CachedHandles.Add(AnchorCache);
		}

		// Zone overlay.
		//
		// Centered on the anchor's current displayed pixel position. Drawing
		// here (not in a separate pass) means the rects auto-track the anchor
		// - both during projection-driven motion ("the actor moved") and
		// during an active anchor drag (PixelPos = cursor pos in that case).
		// Resolves the zones data via accessor lambdas so we don't have to
		// branch on HandleType inside the draw block.
		auto ResolveZones = [&]() -> const FShotScreenZones*
		{
			if (HandleType == EHandleType::PlacementAnchor)
			{
				// Placement zones only consume `Placement.ScreenPosition`
				// (i.e., `AnchorAtScreen`); other modes silently ignore the
				// zone struct. Skip the overlay there to avoid implying an
				// effect the solver won't honor.
				if (ActiveShot->Placement.Mode != EShotPlacementMode::AnchorAtScreen)
				{
					return nullptr;
				}
				return &ActiveShot->Placement.PlacementZones;
			}
			else if (HandleType == EHandleType::AimAnchor)
			{
				// AimZones is meaningless under `NoOp` (Aim layer doesn't
				// read `ScreenPosition` at all) - same-rationale skip.
				if (ActiveShot->Aim.Mode == EShotAimMode::NoOp)
				{
					return nullptr;
				}
				return &ActiveShot->Aim.AimZones;
			}
			return nullptr;
		};

		const FShotScreenZones* Zones = ResolveZones();
		if (Zones && Zones->bEnabled && bHandleInteractive)
		{
			// Zone center = ScreenPosition (the AUTHORED screen target,
			// not the anchor's currently-projected position). Anchor
			// floats inside the zone - its disc may sit anywhere within
			// the rect during a hold; the rect itself stays anchored to
			// SP. Convert SP from normalized `[-0.5, 0.5]` to pixel.
			const FVector2D ZoneCenterPx = ScreenToCanvas(AuthoredScreenPos);

			// Per-side pixel paddings. Normalized full-viewport span = 1.0
			// (X) / 1.0 (Y), so pixel padding = padding_normalized x VPSize.
			const float DeadLpx = Zones->DeadZone.Left * CanvasWidth;
			const float DeadRpx = Zones->DeadZone.Right * CanvasWidth;
			const float DeadTpx = Zones->DeadZone.Top * CanvasHeight; // top = +Y normalized = -Y canvas
			const float DeadBpx = Zones->DeadZone.Bottom * CanvasHeight;
			const float SoftLpx = FMath::Max(Zones->SoftZone.Left, Zones->DeadZone.Left) * CanvasWidth;
			const float SoftRpx = FMath::Max(Zones->SoftZone.Right, Zones->DeadZone.Right) * CanvasWidth;
			const float SoftTpx = FMath::Max(Zones->SoftZone.Top, Zones->DeadZone.Top) * CanvasHeight;
			const float SoftBpx = FMath::Max(Zones->SoftZone.Bottom, Zones->DeadZone.Bottom) * CanvasHeight;

			// Pixel-space rectangles (top-left to bottom-right corners).
			// "Top" in our normalized convention = +Y (upward) = numerically
			// smaller pixel Y, so Dead's top-left pixel uses (-Left, -Top).
			const FBox2D DeadRectPx(FVector2D(ZoneCenterPx.X - DeadLpx, ZoneCenterPx.Y - DeadTpx),
				FVector2D(ZoneCenterPx.X + DeadRpx, ZoneCenterPx.Y + DeadBpx));
			const FBox2D SoftRectPx(FVector2D(ZoneCenterPx.X - SoftLpx, ZoneCenterPx.Y - SoftTpx),
				FVector2D(ZoneCenterPx.X + SoftRpx, ZoneCenterPx.Y + SoftBpx));

			// Dead zone is intentionally unfilled now (see below). The
			// `kZoneDeadFill*` constants are retained for symmetry with
			// the LS overlay, which still references them through the
			// shared draw helper signature; not used here.
			const FLinearColor SoftFill = (HandleType == EHandleType::PlacementAnchor)
				? kZoneSoftFillPlacement: kZoneSoftFillAim;

			// Translucent rect tile helper. SE_BLEND_Translucent so multiple
			// stacked panels (e.g. when both anchors' zones overlap) blend
			// rather than punching through.
			auto DrawFilledTile = [&Canvas](const FBox2D& Box, const FLinearColor& Color)
			{
				if (Box.GetSize().X <= 0.f || Box.GetSize().Y <= 0.f)
				{
					return;
				}
				FCanvasTileItem Tile(Box.Min,
					FVector2D(Box.GetSize().X, Box.GetSize().Y),
					Color);
				Tile.BlendMode = SE_BLEND_Translucent;
				Canvas.DrawItem(Tile);
			};

			// Soft "ring" - Soft Dead area, four tiles
			// Layout:
			//
			// TOP
			//
			// LEFT (DEAD) RIGHT
			//
			// BOTTOM
			//
			// Top spans full Soft width x (DeadTop SoftTop) height.
			// Bot spans full Soft width x (SoftBottom DeadBottom) height.
			// Left spans (SoftLeft DeadLeft) wide x Dead height.
			// Right spans (SoftRight DeadRight) wide x Dead height.
			// Each tile is no-op when the corresponding side has Dead == Soft
			// (degenerate / authored matching values) - DrawFilledTile early
			// outs on zero size.
			DrawFilledTile(FBox2D(FVector2D(SoftRectPx.Min.X, SoftRectPx.Min.Y),
				FVector2D(SoftRectPx.Max.X, DeadRectPx.Min.Y)), SoftFill);
			DrawFilledTile(FBox2D(FVector2D(SoftRectPx.Min.X, DeadRectPx.Max.Y),
				FVector2D(SoftRectPx.Max.X, SoftRectPx.Max.Y)), SoftFill);
			DrawFilledTile(FBox2D(FVector2D(SoftRectPx.Min.X, DeadRectPx.Min.Y),
				FVector2D(DeadRectPx.Min.X, DeadRectPx.Max.Y)), SoftFill);
			DrawFilledTile(FBox2D(FVector2D(DeadRectPx.Max.X, DeadRectPx.Min.Y),
				FVector2D(SoftRectPx.Max.X, DeadRectPx.Max.Y)), SoftFill);

			// Dead inner - intentionally NOT filled
			// Visually "empty" inside the dead zone - the soft ring frames
			// the area without obscuring whatever the camera is currently
			// holding on. Edges remain interactive: `CacheZoneEdges` below
			// still pushes hit areas for L/R/T/B of the dead rect, so
			// designers can grab the (invisible) inner edges and drag to
			// resize. Compared to drawing a faint inner fill, the empty
			// interior reads more like "this is the hold zone, don't
			// touch" without competing with the framed subject for
			// attention.

			// Edge hit-cache + hover/drag highlight lines
			// Each enabled zone contributes 4 edge entries (L/R/T/B).
			// `EdgeRect(rect, edge)` is a thin rect along the matching
			// side of `rect`, `kZoneEdgeHitThickness` perpendicular.
			auto EdgeRect = [&](const FBox2D& Rect, int32 EdgeIndex) -> FBox2D
			{
				const float HitHalf = kZoneEdgeHitThickness * 0.5f;
				switch (EdgeIndex)
				{
				case 0: return FBox2D( // Left edge - vertical at Rect.Min.X
					FVector2D(Rect.Min.X - HitHalf, Rect.Min.Y),
					FVector2D(Rect.Min.X + HitHalf, Rect.Max.Y));
				case 1: return FBox2D( // Right edge - vertical at Rect.Max.X
					FVector2D(Rect.Max.X - HitHalf, Rect.Min.Y),
					FVector2D(Rect.Max.X + HitHalf, Rect.Max.Y));
				case 2: return FBox2D( // Top edge - horizontal at Rect.Min.Y
					FVector2D(Rect.Min.X, Rect.Min.Y - HitHalf),
					FVector2D(Rect.Max.X, Rect.Min.Y + HitHalf));
				case 3: return FBox2D( // Bottom edge - horizontal at Rect.Max.Y
					FVector2D(Rect.Min.X, Rect.Max.Y - HitHalf),
					FVector2D(Rect.Max.X, Rect.Max.Y + HitHalf));
				}
				return FBox2D(ForceInit);
			};

			auto CacheZoneEdges = [&](const FBox2D& Rect, bool bSoft)
			{
				for (int32 Edge = 0; Edge < 4; ++Edge)
				{
					FHandleScreenPosCache EdgeCache;
					// Center of the edge - used as anchor for tooltips /
					// the highlight line midpoint.
					switch (Edge)
					{
					case 0: EdgeCache.PixelPos = FVector2D(Rect.Min.X, (Rect.Min.Y + Rect.Max.Y) * 0.5f); break;
					case 1: EdgeCache.PixelPos = FVector2D(Rect.Max.X, (Rect.Min.Y + Rect.Max.Y) * 0.5f); break;
					case 2: EdgeCache.PixelPos = FVector2D((Rect.Min.X + Rect.Max.X) * 0.5f, Rect.Min.Y); break;
					case 3: EdgeCache.PixelPos = FVector2D((Rect.Min.X + Rect.Max.X) * 0.5f, Rect.Max.Y); break;
					}
					EdgeCache.Type = HandleType;
					EdgeCache.PixelPos = CanvasToViewport(EdgeCache.PixelPos, CanvasScale);
					EdgeCache.bIsZoneEdge = true;
					EdgeCache.bIsSoftZone = bSoft;
					EdgeCache.EdgeIndex = Edge;
					EdgeCache.HitArea = CanvasHitAreaToViewport(EdgeRect(Rect, Edge), CanvasScale);
					CachedHandles.Add(EdgeCache);

					// Hover / drag highlight - single thin line along the
					// edge so the designer sees which edge they're about
					// to grab. Resting state has no border (just the
					// translucent fills above).
					const bool bHoveredHere = bHandleInteractive
						&& bHoveredIsZoneEdge
						&& HoveredHandleType == HandleType
						&& HoveredZoneIsSoft == bSoft
						&& HoveredZoneEdgeIndex == Edge
						&& ActiveDragHandleType == EHandleType::None;
					const bool bDraggingHere = bActiveDragIsZoneEdge
						&& ActiveDragHandleType == HandleType
						&& ActiveDragZoneIsSoft == bSoft
						&& ActiveDragZoneEdgeIndex == Edge;
					FVector2D A, B;
					switch (Edge)
					{
					case 0: A = FVector2D(Rect.Min.X, Rect.Min.Y); B = FVector2D(Rect.Min.X, Rect.Max.Y); break;
					case 1: A = FVector2D(Rect.Max.X, Rect.Min.Y); B = FVector2D(Rect.Max.X, Rect.Max.Y); break;
					case 2: A = FVector2D(Rect.Min.X, Rect.Min.Y); B = FVector2D(Rect.Max.X, Rect.Min.Y); break;
					case 3: A = FVector2D(Rect.Min.X, Rect.Max.Y); B = FVector2D(Rect.Max.X, Rect.Max.Y); break;
					}

					if (bHoveredHere || bDraggingHere)
					{
						FCanvasLineItem Highlight(A, B);
						Highlight.SetColor(kZoneEdgeHighlightColor);
						Highlight.LineThickness = kZoneEdgeHighlightThickness;
						Canvas.DrawItem(Highlight);

						// Numeric label - show the active padding value
						// for the hovered/dragged edge so designers can
						// dial precise sizes without opening the Details
						// panel. Resolved inline from the (Zones, bSoft,
						// Edge) tuple.
						if (HandleLabelFont)
						{
							const FShotScreenZonePadding& Pad =
								bSoft ? Zones->SoftZone: Zones->DeadZone;
							float PadValue = 0.f;
							const TCHAR* SideLabel = TEXT("");
							switch (Edge)
							{
							case 0: PadValue = Pad.Left; SideLabel = TEXT("L"); break;
							case 1: PadValue = Pad.Right; SideLabel = TEXT("R"); break;
							case 2: PadValue = Pad.Top; SideLabel = TEXT("T"); break;
							case 3: PadValue = Pad.Bottom; SideLabel = TEXT("B"); break;
							}
							const FString LabelText = FString::Printf(TEXT("%s %s: %.3f"),
								bSoft ? TEXT("Soft") : TEXT("Dead"),
								SideLabel, PadValue);

							// Anchor the label adjacent to the edge
							// midpoint, with a small offset away from the
							// rect so it doesn't overlap the highlight line.
							const FVector2D EdgeMid = (A + B) * 0.5f;
							FVector2D LabelOffset(0.f, 0.f);
							switch (Edge)
							{
							case 0: LabelOffset = FVector2D(-72.f, -7.f); break;
							case 1: LabelOffset = FVector2D(6.f, -7.f); break;
							case 2: LabelOffset = FVector2D(6.f, -18.f); break;
							case 3: LabelOffset = FVector2D(6.f, 4.f); break;
							}
							FCanvasTextItem Label(EdgeMid + LabelOffset,
								FText::FromString(LabelText),
								HandleLabelFont, kZoneEdgeHighlightColor);
							Label.EnableShadow(FLinearColor::Black);
							Canvas.DrawItem(Label);
						}
					}
					else if ((B - A).SizeSquared() > 1.f)
					{
						// Subtle 1px resting hairline so grab-targets remain visible even when DeadZone == SoftZone.
						FCanvasLineItem Hairline(A, B);
						Hairline.SetColor(FLinearColor(SoftFill.R, SoftFill.G, SoftFill.B, bSoft ? 0.22f : 0.38f));
						Hairline.LineThickness = 1.0f;
						Canvas.DrawItem(Hairline);
					}
				}
			};

			// Cache push order matters: HitTestHandles iterates in reverse
			// so the LAST-pushed entry wins on overlap. Push soft first
			// (outer edges), then dead (inner edges) - when a click could
			// hit either (Soft-side Dead-side, e.g. authored matching),
			// the dead edge wins, matching the visual "smaller rect on top".
			CacheZoneEdges(SoftRectPx, /*bSoft=*/true);
			CacheZoneEdges(DeadRectPx, /*bSoft=*/false);

			// Live-position marker - anchor's projected pixel
			// The main disc (filled, drawn earlier) sits at the AUTHORED
			// ScreenPosition (drag target). This second marker shows
			// where the anchor IS this frame - its world point projected
			// through the live camera. Inside the dead zone the two
			// drift apart; outside they converge. Read-only - no hit
			// area, no drag, smaller than the main disc, half-alpha.
			{
				FVector2D ProjNorm;
				if (ProjectAnchorWorld(AnchorAccessor, ProjNorm))
				{
					const FVector2D ProjPx = ScreenToCanvas(ProjNorm);
					constexpr float kProjRingRadius = 5.f;
					constexpr float kProjCrossArm = 4.f;
					const FLinearColor ProjColor(AnchorColor.R, AnchorColor.G, AnchorColor.B, 0.55f);

					constexpr int32 kProjRingSegs = 16;
					FVector2D PrevPt(ProjPx.X + kProjRingRadius, ProjPx.Y);
					for (int32 s = 1; s <= kProjRingSegs; ++s)
					{
						const float T = (s / static_cast<float>(kProjRingSegs)) * 2.f * PI;
						const FVector2D Pt(ProjPx.X + FMath::Cos(T) * kProjRingRadius,
							ProjPx.Y + FMath::Sin(T) * kProjRingRadius);
						FCanvasLineItem Seg(PrevPt, Pt);
						Seg.SetColor(ProjColor); Seg.LineThickness = 1.f;
						Canvas.DrawItem(Seg);
						PrevPt = Pt;
					}
					FCanvasLineItem H(FVector2D(ProjPx.X - kProjCrossArm, ProjPx.Y),
						FVector2D(ProjPx.X + kProjCrossArm, ProjPx.Y));
					H.SetColor(ProjColor); H.LineThickness = 1.f;
					Canvas.DrawItem(H);
					FCanvasLineItem V(FVector2D(ProjPx.X, ProjPx.Y - kProjCrossArm),
						FVector2D(ProjPx.X, ProjPx.Y + kProjCrossArm));
					V.SetColor(ProjColor); V.LineThickness = 1.f;
					Canvas.DrawItem(V);
				}
				// Anchor unresolvable / behind camera: silently skip.
				// The disc at SP is enough on its own; the absent marker
				// implicitly says "we can't tell where the anchor is".
			}
		}
	};

	// Orbit still uses its world anchor, but has no Follow screen-position control.
	if (bShowPlacement) DrawAnchorHandle(EHandleType::PlacementAnchor,
		ActiveShot->Placement.ScreenPosition,
		[](const FComposableCameraShot& S) -> const FComposableCameraAnchorSpec&
		{ return S.Placement.PlacementAnchor; },
		kHandlePlacementColor,
		TEXT("Follow"),
		bPlacementDisabled,
		bPlacementInteractive);

	if (bShowAim) DrawAnchorHandle(EHandleType::AimAnchor,
		ActiveShot->Aim.ScreenPosition,
		[](const FComposableCameraShot& S) -> const FComposableCameraAnchorSpec&
		{ return S.Aim.AimAnchor; },
		kHandleAimColor,
		TEXT("Aim"),
		bAimDisabled,
		bAimInteractive);
}

#undef LOCTEXT_NAMESPACE
