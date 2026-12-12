// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraShotEditorViewportClient.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotTarget.h"
#include "Framework/Application/SlateApplication.h"
#include "Math/ComposableCameraMath.h"
#include "SceneManagement.h"
#include "ScopedTransaction.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/ComposableCameraShotSubjectGizmoUtils.h"
#include "Widgets/ComposableCameraShotViewportCanvasUtils.h"
#include "Widgets/ComposableCameraShotViewportOverlayUtils.h"

#define LOCTEXT_NAMESPACE "ComposableCameraShotEditorViewportGizmos"

bool FComposableCameraShotEditorViewportClient::ShowSubjectGuides() const
{
	const auto Session = AuthoringSession.Pin();
	return ActiveShot && ActiveHost.IsValid() && Session && Session->bShowSubjectGuide;
}

bool FComposableCameraShotEditorViewportClient::IsSubjectHandleValid(const FHandleScreenPosCache& H) const
{
	if (!ShowSubjectGuides() || !ActiveShot->Targets.IsValidIndex(H.SubjectIndex)
		|| H.SubjectCount != ActiveShot->Targets.Num() || H.AxisIndex < 0 || H.AxisIndex > 2
		|| H.SubjectRenderRect != GetRenderRect()
		|| !ComposableCameraSystem::ShotSubjectGizmo::CanDrag(H.PixelsPerUnit)) return false;
	const auto& Subject = ActiveShot->Targets[H.SubjectIndex];
	if (!Subject.Target.Offset.Equals(H.AuthoredOffset) || !Subject.ManualBoundsExtent.Equals(H.AuthoredExtent)
		|| !H.SubjectIdentity.Matches(Subject.Target) || !EnsureEffectiveShotCache()
		|| !CachedEffectiveShot.Targets.IsValidIndex(H.SubjectIndex)
		|| H.ResolvedSubjectActor.Get() != CachedEffectiveShot.Targets[H.SubjectIndex].Target.Actor.Get()) return false;
	FTransform Pivot;
	if (!CachedEffectiveShot.Targets[H.SubjectIndex].Target.ResolvePivotTransform(Pivot)) return false;
	return H.Type == EHandleType::SubjectOffsetAxis
		|| (H.Type == EHandleType::SubjectBoundsFace && Subject.BoundsShape == EShotTargetBoundsShape::ManualExtent);
}

bool FComposableCameraShotEditorViewportClient::ProjectWorldToViewport(const FVector& World, FVector2D& Pixel) const
{
	FVector2D Screen;
	if (!ComposableCameraSystem::ProjectWorldPointToScreen(World, GetViewLocation(), GetViewRotation(),
		FMath::Tan(FMath::DegreesToRadians(ViewFOV * .5f)), GetCameraAspectRatio(), Screen)) return false;
	Pixel = NormalizedScreenToPixel(Screen, GetRenderSize());
	return !Pixel.ContainsNaN();
}

void FComposableCameraShotEditorViewportClient::Draw(const FSceneView* View, FPrimitiveDrawInterface* PDI)
{
	FEditorViewportClient::Draw(View, PDI);
	DrawSubjectGuides(PDI);
}

void FComposableCameraShotEditorViewportClient::DrawSubjectGuides(FPrimitiveDrawInterface* PDI)
{
	if (!bShowCompositionGuides || !ActiveShot || !ActiveHost.IsValid() || !PDI || !Viewport) return;
	const bool bSubjectPage = ShowSubjectGuides();
	if (!bSubjectPage && ActiveShot->Lens.FOVMode != EShotFOVMode::SolvedFromBoundsFit) return;
	if (!EnsureEffectiveShotCache()) return;
	// Borrow the editor's resolved value cache; bounds refresh never touches authored/runtime storage.
	for (auto& Target : CachedEffectiveShot.Targets)
	{
		ComposableCameraSystem::ShotSubjectGizmo::FSubjectGeometry Geometry;
		if (!ComposableCameraSystem::ShotSubjectGizmo::Resolve(Target.Target, Geometry)) continue;
		if (bSubjectPage)
		{
			const FLinearColor PivotColor(.08f, .8f, .72f);
			PDI->DrawPoint(Geometry.Base, Geometry.bUsedBone ? FLinearColor(1.f, .65f, .2f) : FLinearColor::White, 6.f, SDPG_Foreground);
			PDI->DrawPoint(Geometry.Pivot, PivotColor, 9.f, SDPG_Foreground);
			PDI->DrawLine(Geometry.Base, Geometry.Pivot, PivotColor, SDPG_Foreground, 1.5f);
			// Short triad = placement heading. Solid offset axes/handles are drawn on Canvas.
			if (Geometry.bHasBasis)
				for (int32 Axis = 0; Axis < 3; ++Axis)
				{
					const FLinearColor Color = Axis == 0 ? FLinearColor(.8f, .3f, .3f) : Axis == 1 ? FLinearColor(.3f, .8f, .3f) : FLinearColor(.3f, .45f, 1.f);
					const FVector Direction = Geometry.BasisRotation.RotateVector(ComposableCameraSystem::ShotSubjectGizmo::Axis(Axis));
					PDI->DrawLine(Geometry.Base, Geometry.Base + Direction * 12., Color, SDPG_Foreground, .8f);
				}
		}
		if (Target.BoundsShape == EShotTargetBoundsShape::AutoFromComponentBounds) Target.RefreshAutoBoundsCache();
		if (!ComposableCameraSystem::ShotSubjectGizmo::HasBounds(Target)) continue;
		const bool bConsumed = CachedEffectiveShot.Lens.FOVMode == EShotFOVMode::SolvedFromBoundsFit && Target.BoundsContributionWeight > 0.f;
		if (!bSubjectPage && !bConsumed) continue;
		const FBox Box(Geometry.Pivot - Target.GetEffectiveBoundsExtent(), Geometry.Pivot + Target.GetEffectiveBoundsExtent());
		bool bAllInFront = true;
		FVector Vertices[8]; Box.GetVertices(Vertices);
		for (const auto& Vertex : Vertices)
		{
			FVector2D Pixel;
			if (!ProjectWorldToViewport(Vertex, Pixel)) { bAllInFront = false; break; }
		}
		const FLinearColor Color = !bConsumed ? FLinearColor(.5f, .55f, .6f)
			: bAllInFront ? FLinearColor(.2f, .9f, .3f) : FLinearColor(1.f, .85f, .2f);
		DrawWireBox(PDI, Box, Color, bSubjectPage ? SDPG_Foreground : SDPG_World, 1.5f);
	}
}

bool FComposableCameraShotEditorViewportClient::HitTestHandles(int32 PixelX, int32 PixelY,
	FHandleScreenPosCache& OutHit) const
{
	// Iterate in reverse so handles drawn last (z-top in our DrawHandles
	// order) win the hit test on overlap. Top-of-z-order: dead-zone edges
	// > soft-zone edges > anchor disc (because anchors push *before* their
	// zone edges, and within a zone tier dead is pushed after soft). Net
	// effect: a click in the corner where an anchor disc and an edge box
	// both report a hit grabs the edge first, which matches user intent
	// (the anchor disc is the visible focal point but the edge is the
	// thinner / more deliberate target).
	OutHit = FHandleScreenPosCache{};
	const auto Session = AuthoringSession.Pin();
	if (!ActiveShot || !ActiveHost.IsValid() || !bShowCompositionGuides || CurrentMode != EShotEditorMode::Drag || (Session && !Session->CanEdit())) return false;
	for (int32 i = CachedHandles.Num() - 1; i >= 0; --i)
	{
		const FHandleScreenPosCache& H = CachedHandles[i];
		// Input can arrive between a mode edit and the next paint; reject stale cached hits.
		if (!ActiveShot
			|| (H.Type == EHandleType::PlacementAnchor && !ShowFollowHandle())
			|| (H.Type == EHandleType::AimAnchor && !ShowLookAtHandle())) continue;
		if ((H.Type == EHandleType::SubjectOffsetAxis || H.Type == EHandleType::SubjectBoundsFace) && !IsSubjectHandleValid(H)) continue;
		if (H.Type == EHandleType::OrbitDirection)
		{
			if (!ShowOrbitControl()) continue;
			using namespace ComposableCameraSystem::ShotEditorCanvas;
			const FIntRect Rect = GetRenderRect();
			const auto Layout = ComposableCameraSystem::ShotViewportOverlay::OrbitLayout(FBox2D(
				ViewportToCanvas(FVector2D(Rect.Min), OrbitControlDpiScale), ViewportToCanvas(FVector2D(Rect.Max), OrbitControlDpiScale)));
			if (Layout.Hit(ViewportToCanvas(FVector2D(PixelX, PixelY), OrbitControlDpiScale)))
			{
				OutHit = H;
				return true;
			}
			continue;
		}
		if (H.HitArea.IsInside(FVector2D(PixelX, PixelY)))
		{
			OutHit = H;
			return true;
		}
	}
	OutHit = FHandleScreenPosCache{};
	return false;
}

void FComposableCameraShotEditorViewportClient::StartHandleDrag(const FHandleScreenPosCache& Hit, int32 PixelX, int32 PixelY)
{
	const auto Session = AuthoringSession.Pin();
	if (!ActiveShot || !ActiveHost.IsValid() || !bShowCompositionGuides || CurrentMode != EShotEditorMode::Drag
		|| Hit.Type == EHandleType::None || IsEditingGesture() || (Session && !Session->CanEdit())) return;
	if ((Hit.Type == EHandleType::OrbitDirection && !ShowOrbitControl())
		|| (Hit.Type == EHandleType::PlacementAnchor && !ShowFollowHandle())
		|| (Hit.Type == EHandleType::AimAnchor && !ShowLookAtHandle())) return;
	const bool bSubject = Hit.Type == EHandleType::SubjectOffsetAxis || Hit.Type == EHandleType::SubjectBoundsFace;
	if (bSubject && !IsSubjectHandleValid(Hit)) return;
	DragTransaction = MakeUnique<FScopedTransaction>(Hit.Type == EHandleType::OrbitDirection
		? LOCTEXT("DragShotOrbit", "Orbit Shot Camera") : Hit.Type == EHandleType::SubjectOffsetAxis
		? LOCTEXT("DragSubjectOffset", "Move Shot Subject Pivot") : Hit.Type == EHandleType::SubjectBoundsFace
		? LOCTEXT("DragSubjectBounds", "Resize Shot Subject Bounds") : Hit.bIsZoneEdge
		? LOCTEXT("DragShotZoneEdge", "Resize Framing Zone") : LOCTEXT("DragShotScreenPosition", "Drag Shot Screen Position"));
	// Snapshot without Modify/OnObjectModified: Sequencer must not respawn a camera mid-gesture.
	SaveToTransactionBuffer(ActiveHost.Get(), /*bMarkDirty=*/false);
	ActiveDragHandleType = Hit.Type;
	bActiveDragIsZoneEdge = Hit.bIsZoneEdge;
	ActiveDragZoneIsSoft = Hit.bIsSoftZone;
	ActiveDragZoneEdgeIndex = Hit.EdgeIndex;
	OrbitDragLastMouse = FVector2D(PixelX, PixelY);
	OrbitDragDpiScale = OrbitControlDpiScale;
	bOrbitDragChanged = false;
	if (bSubject)
	{
		ActiveSubjectHandle = Hit;
		SubjectDragLastMouse = FVector2D(PixelX, PixelY);
		bSubjectDragChanged = false;
	}
}

void FComposableCameraShotEditorViewportClient::ApplyDragToShot(int32 PixelX, int32 PixelY)
{
	const auto Session = AuthoringSession.Pin();
	if (!ActiveShot || !ActiveHost.IsValid() || !Viewport || !bShowCompositionGuides || CurrentMode != EShotEditorMode::Drag
		|| (Session && !Session->CanEdit()) || ActiveDragHandleType == EHandleType::None
		|| (ActiveDragHandleType == EHandleType::PlacementAnchor && !ShowFollowHandle())
		|| (ActiveDragHandleType == EHandleType::AimAnchor && !ShowLookAtHandle())
		|| (ActiveDragHandleType == EHandleType::OrbitDirection && !ShowOrbitControl())) return;
	if (ActiveDragHandleType == EHandleType::SubjectOffsetAxis || ActiveDragHandleType == EHandleType::SubjectBoundsFace)
	{
		if (!IsSubjectHandleValid(ActiveSubjectHandle)) { EndDrag(); return; }
		const FVector2D Mouse(PixelX, PixelY);
		const bool bShift = Viewport->KeyState(EKeys::LeftShift) || Viewport->KeyState(EKeys::RightShift);
		const bool bCtrl = Viewport->KeyState(EKeys::LeftControl) || Viewport->KeyState(EKeys::RightControl);
		const double Speed = bShift == bCtrl ? 1. : bShift ? 5. : .2;
		const double Delta = ComposableCameraSystem::ShotSubjectGizmo::DragDelta(Mouse - SubjectDragLastMouse, ActiveSubjectHandle.PixelsPerUnit, Speed);
		SubjectDragLastMouse = Mouse;
		if (!FMath::IsFinite(Delta)) return;
		auto& Subject = ActiveShot->Targets[ActiveSubjectHandle.SubjectIndex];
		double& Value = ActiveDragHandleType == EHandleType::SubjectOffsetAxis
			? Subject.Target.Offset[ActiveSubjectHandle.AxisIndex] : Subject.ManualBoundsExtent[ActiveSubjectHandle.AxisIndex];
		const double NewValue = ActiveDragHandleType == EHandleType::SubjectOffsetAxis ? Value + Delta
			: FMath::Max(0., Value + Delta * ActiveSubjectHandle.FaceSign);
		if (FMath::IsFinite(NewValue) && !FMath::IsNearlyEqual(Value, NewValue))
		{
			Value = NewValue;
			ActiveSubjectHandle.AuthoredOffset = Subject.Target.Offset;
			ActiveSubjectHandle.AuthoredExtent = Subject.ManualBoundsExtent;
			bSubjectDragChanged = true; NotifyInteractiveEdit();
		}
		return;
	}
	if (ActiveDragHandleType == EHandleType::OrbitDirection)
	{
		const FVector2D Mouse(PixelX, PixelY);
		const bool bShift = Viewport->KeyState(EKeys::LeftShift) || Viewport->KeyState(EKeys::RightShift);
		const bool bCtrl = Viewport->KeyState(EKeys::LeftControl) || Viewport->KeyState(EKeys::RightControl);
		const float Speed = bShift == bCtrl ? 1.f : bShift ? 5.f : .2f;
		const FVector2D Direction = ComposableCameraSystem::ShotViewportOverlay::DragOrbitDirection(
			ActiveShot->Placement.LocalCameraDirection, Mouse - OrbitDragLastMouse, OrbitDragDpiScale, Speed);
		OrbitDragLastMouse = Mouse;
		if (!Direction.Equals(ActiveShot->Placement.LocalCameraDirection))
		{
			ActiveShot->Placement.LocalCameraDirection = Direction;
			bOrbitDragChanged = true;
			NotifyInteractiveEdit();
		}
		return;
	}

	const FIntPoint VPSize = GetRenderSize();
	NotifyInteractiveEdit();

	// Zone-edge drag: cursor distance from SP center -> new padding
	//
	// Single-side semantics: each edge mutates exactly one of the four
	// padding scalars (Left / Right / Top / Bottom) on either dead or
	// soft zone. Zones are centered on `ScreenPosition` (NOT on anchor's
	// projected pixel), so the drag math anchors to SP's pixel - same
	// reference the renderer uses, so the dragged edge lands exactly
	// under the cursor.
	if (bActiveDragIsZoneEdge)
	{
		// Resolve which zones struct to mutate (matches DrawAnchorHandle's
		// ResolveZones logic - zones-edge drags can only fire when zones
		// are interactive, but keep the null check for defense).
		FShotScreenZones* Zones = nullptr;
		FVector2D AuthoredSP(0.f, 0.f);
		if (ActiveDragHandleType == EHandleType::PlacementAnchor
			&& ActiveShot->Placement.Mode == EShotPlacementMode::AnchorAtScreen)
		{
			Zones = &ActiveShot->Placement.PlacementZones;
			AuthoredSP = ActiveShot->Placement.ScreenPosition;
		}
		else if (ActiveDragHandleType == EHandleType::AimAnchor
			&& ActiveShot->Aim.Mode != EShotAimMode::NoOp)
		{
			Zones = &ActiveShot->Aim.AimZones;
			AuthoredSP = ActiveShot->Aim.ScreenPosition;
		}
		if (!Zones || !Zones->bEnabled)
		{
			return;
		}

		const FVector2D ZoneCenterPx = NormalizedScreenToPixel(AuthoredSP, VPSize);
		const float DXpx = static_cast<float>(PixelX) - ZoneCenterPx.X;
		const float DYpx = static_cast<float>(PixelY) - ZoneCenterPx.Y;
		const float VPWidth = FMath::Max(static_cast<float>(VPSize.X), 1.f);
		const float VPHeight = FMath::Max(static_cast<float>(VPSize.Y), 1.f);

		// Convert per-side cursor offset to a single normalized padding.
		// Padding is always non-negative; the matching axis sign on the
		// cursor offset determines whether the cursor is on the correct
		// side of SP at all (negative collapse padding to 0). Clamp to
		// [0, 0.5] = at most half a viewport per side.
		FShotScreenZonePadding& Active = ActiveDragZoneIsSoft ? Zones->SoftZone: Zones->DeadZone;
		FShotScreenZonePadding& Other = ActiveDragZoneIsSoft ? Zones->DeadZone: Zones->SoftZone;
		float NewPad = 0.f;
		float* ActivePadPtr = nullptr;
		float* OtherPadPtr = nullptr;
		switch (ActiveDragZoneEdgeIndex)
		{
		case 0: // Left - cursor must be to the LEFT of SP (DXpx < 0)
			NewPad = FMath::Clamp(-DXpx / VPWidth, 0.f, 0.5f);
			ActivePadPtr = &Active.Left;
			OtherPadPtr = &Other.Left;
			break;
		case 1: // Right - cursor must be to the RIGHT of SP (DXpx > 0)
			NewPad = FMath::Clamp(DXpx / VPWidth, 0.f, 0.5f);
			ActivePadPtr = &Active.Right;
			OtherPadPtr = &Other.Right;
			break;
		case 2: // Top - cursor must be ABOVE SP (DYpx < 0, +Y normalized = top)
			NewPad = FMath::Clamp(-DYpx / VPHeight, 0.f, 0.5f);
			ActivePadPtr = &Active.Top;
			OtherPadPtr = &Other.Top;
			break;
		case 3: // Bottom
			NewPad = FMath::Clamp(DYpx / VPHeight, 0.f, 0.5f);
			ActivePadPtr = &Active.Bottom;
			OtherPadPtr = &Other.Bottom;
			break;
		default:
			return;
		}
		check(ActivePadPtr && OtherPadPtr);
		*ActivePadPtr = NewPad;

		// Enforce the dead <= soft invariant on the same side only. Dragging
		// soft below dead pulls dead inward; dragging dead past soft pushes
		// soft outward. Other three sides are untouched - that's the whole
		// point of the asymmetric padding model.
		if (ActiveDragZoneIsSoft)
		{
			// Active = Soft side; Other = Dead side. Soft >= Dead invariant
			// pull Dead down to NewPad if Dead was larger.
			*OtherPadPtr = FMath::Min(*OtherPadPtr, NewPad);
		}
		else
		{
			// Active = Dead side; Other = Soft side. Push Soft up.
			*OtherPadPtr = FMath::Max(*OtherPadPtr, NewPad);
		}

		// Shift-symmetric drag - when the user holds Shift, mirror the
		// edited padding onto the opposite side of the same axis (Left
		// Right or Top Bottom). Cinemachine has the same modifier; the
		// expected designer flow is "default to single-side, hold Shift
		// when I want a centered zone". Modifier read is one Slate query
		// per frame during a drag - cheap. The opposite-side update goes
		// through the same dead/soft invariant clamp, with the *opposite*
		// pad as the active side now (so the invariant is enforced on
		// both sides of the axis).
		const bool bShiftHeld = FSlateApplication::IsInitialized()
			&& FSlateApplication::Get().GetModifierKeys().IsShiftDown();
		if (bShiftHeld)
		{
			float* MirrorActivePtr = nullptr;
			float* MirrorOtherPtr = nullptr;
			switch (ActiveDragZoneEdgeIndex)
			{
			case 0: MirrorActivePtr = &Active.Right; MirrorOtherPtr = &Other.Right; break; // Left Right
			case 1: MirrorActivePtr = &Active.Left; MirrorOtherPtr = &Other.Left; break;
			case 2: MirrorActivePtr = &Active.Bottom; MirrorOtherPtr = &Other.Bottom; break; // Top Bottom
			case 3: MirrorActivePtr = &Active.Top; MirrorOtherPtr = &Other.Top; break;
			}
			if (MirrorActivePtr && MirrorOtherPtr)
			{
				*MirrorActivePtr = NewPad;
				if (ActiveDragZoneIsSoft)
				{
					*MirrorOtherPtr = FMath::Min(*MirrorOtherPtr, NewPad);
				}
				else
				{
					*MirrorOtherPtr = FMath::Max(*MirrorOtherPtr, NewPad);
				}
			}
		}
		// Same Sequencer-respawn rationale as the anchor drag below - skip
		// per-frame PostEditChangeProperty.
		return;
	}

	FVector2D NewScreenPos = PixelToNormalizedScreen(PixelX, PixelY, VPSize);
	NewScreenPos.X = FMath::Clamp(NewScreenPos.X, -0.5f, 0.5f);
	NewScreenPos.Y = FMath::Clamp(NewScreenPos.Y, -0.5f, 0.5f);

	if (ActiveDragHandleType == EHandleType::PlacementAnchor)
	{
		ActiveShot->Placement.ScreenPosition = NewScreenPos;
	}
	else if (ActiveDragHandleType == EHandleType::AimAnchor)
	{
		ActiveShot->Aim.ScreenPosition = NewScreenPos;
	}

	// Skip per-frame PostEditChangeProperty(Interactive). For a section host,
	// firing this every mouse move triggers Sequencer's section-edit listener
	// chain, which transiently resets the source SK's bone array - that
	// surfaces as a one-frame A-pose flash on the preview proxy each frame
	// of the drag. The solver reads `ActiveShot` directly each tick, so the
	// live drag visualization is unaffected. The final ValueSet notification
	// fires once on EndDrag, which is enough for Details-panel refresh and
	// other commit-time listeners.
}

void FComposableCameraShotEditorViewportClient::EndDrag()
{
	if (ActiveDragHandleType == EHandleType::None)
	{
		return;
	}

	// Final commit - ValueSet change type so host listeners that distinguish
	// "live drag" from "settled value" (e.g. expensive caches) update only
	// at the end.
	if ((ActiveDragHandleType == EHandleType::OrbitDirection && !bOrbitDragChanged)
		|| ((ActiveDragHandleType == EHandleType::SubjectOffsetAxis || ActiveDragHandleType == EHandleType::SubjectBoundsFace) && !bSubjectDragChanged))
	{
		if (DragTransaction) DragTransaction->Cancel();
	}
	else NotifyCommittedEdit();

	// Drop the transaction - destructor closes it; undo system records the
	// whole drag as a single step from its initial snapshot to here.
	DragTransaction.Reset();

	ActiveDragHandleType = EHandleType::None;
	bOrbitDragChanged = false;
	bSubjectDragChanged = false;
	ActiveSubjectHandle = {};
	bActiveDragIsZoneEdge = false;
	ActiveDragZoneIsSoft = false;
	ActiveDragZoneEdgeIndex = -1;
}

void FComposableCameraShotEditorViewportClient::StartRollDrag()
{
	const auto Session = AuthoringSession.Pin();
	if (!ActiveShot || !ActiveHost.IsValid() || !Viewport || bRollDragActive
		|| ActiveDragHandleType != EHandleType::None
		|| (Session && !Session->CanEdit()))
	{
		return; // can't start - no Shot, or already mid-gesture
	}

	RollTransaction = MakeUnique<FScopedTransaction>(LOCTEXT("DragShotRoll", "Drag Shot Roll"));
	if (UObject* Host = ActiveHost.Get())
	{
		// Same SaveToTransactionBuffer-bypass-Modify pattern as the LMB
		// handle drag (see InputKey LMB branch + TechDoc Section 7.2). For a
		// Sequencer Section host, `Modify()` broadcasts OnObjectModified
		// -> Sequencer invalidates eval cache -> Spawnable re-spawn ->
		// one-frame A-pose flash on every mid-drag write. The bypass
		// records the undo snapshot only; EndRollDrag's
		// PostEditChangeProperty(ValueSet) is the single broadcast.
		SaveToTransactionBuffer(Host, /*bMarkDirty=*/false);
	}
	bRollDragActive = true;
	RollDragLastMouseX = Viewport->GetMouseX();
}

void FComposableCameraShotEditorViewportClient::ApplyRollDrag(int32 PixelX)
{
	if (!bRollDragActive) return;
	if (!ActiveShot || !ActiveHost.IsValid())
	{
		if (RollTransaction) RollTransaction->Cancel();
		RollTransaction.Reset();
		bRollDragActive = false;
		return;
	}
	const auto Session = AuthoringSession.Pin();
	if (Session && !Session->CanEdit())
	{
		EndRollDrag();
		return;
	}

	// 0.5 deg/pixel matches the perceived "feel" of base RMB-look's yaw
	// rate on a default 1920-wide viewport - quarter-width drag (~480 px)
	// gives ~240 deg of Roll, full-width drag wraps. Per-pixel rate feels
	// right for both fine adjustments and large rolls.
	constexpr float RollDegPerPixel = 0.5f;

	const int32 DeltaX = PixelX - RollDragLastMouseX;
	if (DeltaX != 0)
	{
		ActiveShot->Roll = FMath::UnwindDegrees(ActiveShot->Roll + DeltaX * RollDegPerPixel);
		NotifyInteractiveEdit();
		// No PostEditChangeProperty(Interactive) per frame - same
		// rationale as ApplyDragToShot. Drag mode picks up Shot.Roll
		// via the per-tick solver; Free mode picks it up via the
		// view.Roll = Shot.Roll sync at the end of
		// RunSolverAndDriveCamera. Both produce immediate visual
		// feedback within the same frame the cursor moves.
	}
	RollDragLastMouseX = PixelX;
}

void FComposableCameraShotEditorViewportClient::EndRollDrag()
{
	if (!bRollDragActive)
	{
		return;
	}

	NotifyCommittedEdit();

	RollTransaction.Reset();
	bRollDragActive = false;
}

bool FComposableCameraShotEditorViewportClient::TryAdjustDistanceFromMouseWheel(bool bScrollUp)
{
	// Wheel must not nest a transaction or emit a commit halfway through a captured gesture.
	if (IsEditingGesture()) return false;
	if (TSharedPtr<FComposableCameraShotAuthoringSession> Session = AuthoringSession.Pin(); Session && !Session->CanEdit()) return false;
	if (!HasValidActiveShot())
	{
		return false;
	}

	// Only AnchorOrbit / AnchorAtScreen consume Distance in the forward
	// solver. FixedWorldPosition reads `Placement.FixedWorldPosition`
	// directly and ignores Distance entirely - bumping it would silently
	// edit a hidden field with no visible effect, so refuse the wheel
	// instead.
	const EShotPlacementMode Mode = ActiveShot->Placement.Mode;
	if (Mode != EShotPlacementMode::AnchorOrbit
		&& Mode != EShotPlacementMode::AnchorAtScreen)
	{
		return false;
	}

	// Multiplicative zoom - feels uniform across distance ranges (a
	// click at 10 m moves by ~1 m; a click at 1 m moves by ~10 cm).
	// Scroll up = zoom in (distance shrinks); scroll down = zoom out.
	// Default 1.1x per click matches PIE / Persona / standard editor
	// viewport wheel dolly. Modifier keys scale the per-click *step*
	// (factor 1) to match DCC convention so a single rate doesn't
	// feel coarse-or-tedious depending on geometry scale: Shift = 5x
	// step (factor 1.5, ~50% per click) for fast traversal; Ctrl = 0.2x
	// step (factor 1.02, ~2% per click) for fine framing. Holding both
	// (or neither) falls back to the default - composing the two is
	// ambiguous (1x of default default), and refusing to disambiguate
	// is safer than picking arbitrarily.
	const bool bShiftHeld = Viewport
		&& (Viewport->KeyState(EKeys::LeftShift) || Viewport->KeyState(EKeys::RightShift));
	const bool bCtrlHeld = Viewport
		&& (Viewport->KeyState(EKeys::LeftControl) || Viewport->KeyState(EKeys::RightControl));
	const float ZoomFactor =
		ComposableCameraSystem::ShotEditorWheelMath::ComputeWheelZoomFactor(bShiftHeld, bCtrlHeld);

	const float OldDistance = ActiveShot->Placement.Distance;
	const float NewDistance = bScrollUp
		? OldDistance / ZoomFactor: OldDistance * ZoomFactor;
	// Clamp to the canonical authoring range. Lower bound matches the
	// solver's pre-flight floor (1cm); upper bound is the 100m soft cap
	// against scroll-spam (Shift+wheel reaches 1e9 in ~10 clicks
	// otherwise). UPROPERTY meta clamps the Details-panel slider to the
	// same range, but meta doesn't enforce on direct field writes -
	// gesture writers must opt in explicitly.
	const float ClampedDistance = FMath::Clamp(NewDistance, FShotPlacement::MinDistance, FShotPlacement::MaxDistance);

	if (FMath::IsNearlyEqual(ClampedDistance, OldDistance))
	{
		// Already at the floor and trying to shrink further - no-op,
		// don't bother with the transaction or notification.
		return false;
	}

	UObject* Host = ActiveHost.Get();
	{
		// One wheel click = one undo step. Snapshot without broadcasting
		// OnObjectModified; release emits one session-aware scalar commit.
		FScopedTransaction Tx(LOCTEXT("WheelAdjustShotDistance", "Adjust Shot Distance"));
		if (Host)
		{
			SaveToTransactionBuffer(Host, /*bMarkDirty=*/false);
		}
		ActiveShot->Placement.Distance = ClampedDistance;
		NotifyCommittedEdit();
	}
	return true;
}

EMouseCursor::Type FComposableCameraShotEditorViewportClient::GetCursor(FViewport* InViewport, int32 X, int32 Y)
{
	if (bShowCompositionGuides && (ShowOrbitControl() || ShowSubjectGuides()))
	{
		const auto Session = AuthoringSession.Pin();
		if (CurrentMode == EShotEditorMode::Drag && (!Session || Session->CanEdit()))
		{
			if (ActiveDragHandleType == EHandleType::OrbitDirection || ActiveDragHandleType == EHandleType::SubjectOffsetAxis
				|| ActiveDragHandleType == EHandleType::SubjectBoundsFace) return EMouseCursor::GrabHandClosed;
			FHandleScreenPosCache Hit;
			if (HitTestHandles(X, Y, Hit) && (Hit.Type == EHandleType::OrbitDirection || Hit.Type == EHandleType::SubjectOffsetAxis
				|| Hit.Type == EHandleType::SubjectBoundsFace)) return EMouseCursor::GrabHand;
		}
	}
	return FEditorViewportClient::GetCursor(InViewport, X, Y);
}

bool FComposableCameraShotEditorViewportClient::InputKey(const FInputKeyEventArgs& EventArgs)
{
	const auto Session = AuthoringSession.Pin();
	const bool bReadOnly = Session && !Session->CanEdit();
	// Release can arrive after a lock change and before Tick closes the gesture.
	if (EventArgs.Event == IE_Released)
	{
		if (EventArgs.Key == EKeys::RightMouseButton && bRollDragActive) { EndRollDrag(); return true; }
		if (EventArgs.Key == EKeys::LeftMouseButton && ActiveDragHandleType != EHandleType::None) { EndDrag(); return true; }
	}
	// Read-only authoring disables mouse writes; keyboard shortcuts still route normally.
	// Inspect retains native camera navigation, including Alt+RMB dolly when Roll cannot be authored.
	if (bReadOnly && CurrentMode != EShotEditorMode::Free && EventArgs.Key.IsMouseButton()) return true;
	// Helper: is Alt currently held? Used by the Alt+RMB Roll path.
	const auto IsAltHeld = [&]() -> bool
	{
		return Viewport
			&& (Viewport->KeyState(EKeys::LeftAlt)
				|| Viewport->KeyState(EKeys::RightAlt));
	};

	// Alt+RMB Roll drag - supported in Drag and Free modes.
	// Detected at the top so it preempts the
	// mode-specific mouse-handling branches below: in Drag mode it runs
	// before the catch-all "eat all mouse buttons" guard; in Free mode it
	// runs before the fall-through to base-class RMB-look. The
	// gesture writes `Shot.Roll` (NOT view-rotation Roll) inside a
	// transaction so Ctrl+Z restores the prior value - Drag mode picks
	// up the change via the next-tick solver, Free mode via the
	// view.Roll = Shot.Roll sync at the bottom of RunSolverAndDriveCamera.
	// Returning `true` on the press makes Slate capture the mouse for us
	// (same path the LMB handle drag uses), so CapturedMouseMove fires for
	// the gesture's motion regardless of which mode we're in.
	if (EventArgs.Key == EKeys::RightMouseButton && Viewport)
	{
		if (EventArgs.Event == IE_Pressed && IsAltHeld() && !bRollDragActive && !bReadOnly)
		{
			StartRollDrag();
			return true;
		}
	}

	// Drag mode: solver drives the camera, designer interacts only through
	// the on-screen anchor handles. LMB-on-handle starts a drag; every
	// other mouse input is **eaten** so the base class can't engage its
	// orbit / pan / dolly camera-track behavior. Free camera movement is
	// the Free mode's job - Drag stays solver-authoritative.
	if (CurrentMode == EShotEditorMode::Drag)
	{
		if (EventArgs.Key == EKeys::LeftMouseButton && Viewport)
		{
			if (EventArgs.Event == IE_Pressed && HasValidActiveShot())
			{
				FHandleScreenPosCache Hit;
				if (HitTestHandles(Viewport->GetMouseX(), Viewport->GetMouseY(), Hit))
				{
					StartHandleDrag(Hit, Viewport->GetMouseX(), Viewport->GetMouseY());
					return true;
				}
				// LMB pressed off-handle in Drag mode -> eat so base class
				// doesn't start a camera-track gesture.
				return true;
			}
			if (EventArgs.Event == IE_Released)
			{
				if (ActiveDragHandleType != EHandleType::None)
				{
					EndDrag();
				}
				return true; // eat release regardless of whether a drag was active
			}
		}

		// Mouse wheel -> modify `Shot.Placement.Distance` for the modes
		// that read it (AnchorOrbit / AnchorAtScreen). FixedWorldPosition
		// ignores the wheel (helper returns false) and the event drops
		// through to the general mouse-button eater below - so the wheel
		// is silent in that mode rather than being a base-class dolly
		// (which would be confusing in Drag mode where the camera is
		// solver-driven). Note: `MouseScrollUp` / `MouseScrollDown` come
		// in as IE_Pressed events (no IE_Released for wheel ticks);
		// they're FKey instances that report `IsMouseButton() == true`,
		// so the catch-all below would eat them otherwise - handle here
		// first.
		if ((EventArgs.Key == EKeys::MouseScrollUp || EventArgs.Key == EKeys::MouseScrollDown)
			&& EventArgs.Event == IE_Pressed)
		{
			if (TryAdjustDistanceFromMouseWheel(EventArgs.Key == EKeys::MouseScrollUp))
			{
				return true;
			}
			// Fall through - FixedWorldPosition mode returns false; the
			// catch-all below still consumes the wheel so base class
			// doesn't dolly the camera (preserving the "Drag mode is
			// solver-authoritative" invariant from Section 23.x).
		}

		// Any other mouse button (RMB / MMB / unhandled wheel) -> eat so
		// base class can't engage RMB-look / MMB-pan / wheel-zoom.
		// Keyboard falls through so editor-wide shortcuts (Ctrl+Z etc.)
		// still work.
		if (EventArgs.Key.IsMouseButton())
		{
			return true;
		}
		return FEditorViewportClient::InputKey(EventArgs);
	}

	return FEditorViewportClient::InputKey(EventArgs);
}

void FComposableCameraShotEditorViewportClient::CapturedMouseMove(FViewport* InViewport, int32 InMouseX, int32 InMouseY)
{
	if (ActiveDragHandleType != EHandleType::None)
	{
		ApplyDragToShot(InMouseX, InMouseY);
		return; // don't forward - base would interpret as camera-track drag
	}
	if (bRollDragActive)
	{
		ApplyRollDrag(InMouseX);
		return; // don't forward - base would yaw the camera
	}
	FEditorViewportClient::CapturedMouseMove(InViewport, InMouseX, InMouseY);
}

void FComposableCameraShotEditorViewportClient::MouseMove(FViewport* InViewport, int32 X, int32 Y)
{
	FEditorViewportClient::MouseMove(InViewport, X, Y);

	// Hover detection - only meaningful in Drag mode (handles are
	// non-interactive in Free).
	if (CurrentMode != EShotEditorMode::Drag
		|| ActiveDragHandleType != EHandleType::None)
	{
		HoveredHandleType = EHandleType::None;
		bHoveredIsZoneEdge = false;
		HoveredZoneIsSoft = false;
		HoveredZoneEdgeIndex = -1;
		return;
	}
	FHandleScreenPosCache Hit;
	if (HitTestHandles(X, Y, Hit))
	{
		HoveredHandleType = Hit.Type;
		bHoveredIsZoneEdge = Hit.bIsZoneEdge;
		HoveredZoneIsSoft = Hit.bIsSoftZone;
		HoveredZoneEdgeIndex = Hit.EdgeIndex;
		HoveredSubjectIndex = Hit.SubjectIndex;
		HoveredSubjectAxis = Hit.AxisIndex;
		HoveredSubjectFaceSign = Hit.FaceSign;
	}
	else
	{
		HoveredHandleType = EHandleType::None;
		bHoveredIsZoneEdge = false;
		HoveredZoneIsSoft = false;
		HoveredZoneEdgeIndex = -1;
	}
}

#undef LOCTEXT_NAMESPACE
