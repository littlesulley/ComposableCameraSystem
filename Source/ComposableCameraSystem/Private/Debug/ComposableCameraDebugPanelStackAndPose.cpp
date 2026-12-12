// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "Cameras/ComposableCameraCameraBase.h"
#include "CineCameraComponent.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "Debug/ComposableCameraViewportDebugLegendUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"

namespace ComposableCameraDebugPanelPrivate
{
	namespace
	{
		bool IsConsoleVarEnabled(const TCHAR* Name)
		{
			if (!Name)
			{
				return false;
			}
			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
			return CVar && CVar->GetInt() != 0;
		}

		bool ResolveNodeGizmoColor(const UClass* NodeClass, FLinearColor& OutColor)
		{
			if (!NodeClass)
			{
				return false;
			}
			for (const FComposableCameraViewportDebugLegendEntry& Entry : FComposableCameraViewportDebug::GetLegendEntries())
			{
				if (!Entry.bIsTransition && ComposableCameraViewportDebugLegend::EntryMatchesClass(Entry, NodeClass))
				{
					OutColor = FComposableCameraViewportDebugColors::ToLinearColor(Entry.Color);
					return true;
				}
			}
			return false;
		}

		FString FormatCompactOutputPin(
			const FComposableCameraRuntimeDataBlock& DataBlock,
			int32 NodeIndex,
			const FComposableCameraNodePinDeclaration& Pin)
		{
			const FComposableCameraPinKey Key{ NodeIndex, Pin.PinName };
			const int32* Offset = DataBlock.OutputPinOffsets.Find(Key);
			if (!Offset)
			{
				return TEXT("(no data)");
			}

			if (Pin.PinType == EComposableCameraPinType::Actor)
			{
				AActor* Actor = DataBlock.ReadValue<AActor*>(*Offset);
				return IsValid(Actor) ? SanitizeDebugDisplayValue(Actor->GetActorNameOrLabel()) : FString(TEXT("null"));
			}
			if (Pin.PinType == EComposableCameraPinType::Object)
			{
				UObject* Obj = DataBlock.ReadValue<UObject*>(*Offset);
				return IsValid(Obj) ? SanitizeDebugDisplayValue(Obj->GetName()) : FString(TEXT("null"));
			}
			if (Pin.PinType == EComposableCameraPinType::Vector3D)
			{
				const FVector V = DataBlock.ReadValue<FVector>(*Offset);
				const double MaxAbs = FMath::Max3(FMath::Abs(V.X), FMath::Abs(V.Y), FMath::Abs(V.Z));
				return MaxAbs >= 100.0
					? FString::Printf(TEXT("%.0f, %.0f, %.0f"), V.X, V.Y, V.Z)
					: FString::Printf(TEXT("%.1f, %.1f, %.1f"), V.X, V.Y, V.Z);
			}
			if (Pin.PinType == EComposableCameraPinType::Vector2D)
			{
				const FVector2D V = DataBlock.ReadValue<FVector2D>(*Offset);
				return FString::Printf(TEXT("%.1f, %.1f"), V.X, V.Y);
			}
			if (Pin.PinType == EComposableCameraPinType::Rotator)
			{
				const FRotator R = DataBlock.ReadValue<FRotator>(*Offset);
				return FString::Printf(TEXT("%.1f, %.1f, %.1f"), R.Pitch, R.Yaw, R.Roll);
			}

			TStringBuilder<160> Builder;
			ComposableCameraDebug::AppendTypedValue(Builder, DataBlock, *Offset, Pin.PinType, Pin.EnumType);
			return SanitizeDebugDisplayValue(FString(Builder));
		}

		FString FormatCompactTypedSlot(
			const FComposableCameraRuntimeDataBlock& DataBlock,
			int32 Offset,
			EComposableCameraPinType PinType,
			const UEnum* EnumType)
		{
			if (PinType == EComposableCameraPinType::Actor)
			{
				AActor* Actor = DataBlock.ReadValue<AActor*>(Offset);
				return IsValid(Actor) ? SanitizeDebugDisplayValue(Actor->GetActorNameOrLabel()) : FString(TEXT("null"));
			}
			if (PinType == EComposableCameraPinType::Object)
			{
				UObject* Obj = DataBlock.ReadValue<UObject*>(Offset);
				return IsValid(Obj) ? SanitizeDebugDisplayValue(Obj->GetName()) : FString(TEXT("null"));
			}
			TStringBuilder<160> Builder;
			ComposableCameraDebug::AppendTypedValue(Builder, DataBlock, Offset, PinType, EnumType);
			return SanitizeDebugDisplayValue(FString(Builder));
		}

		float GetStackTreeNodeRowHeight(const FComposableCameraTreeNodeSnapshot& Node, bool bActiveContext)
		{
			return (bActiveContext && Node.Kind == EComposableCameraTreeNodeKind::InnerTransition)
				? KTreeTransitionRowH
				: KRowH;
		}
	}

	// ---- Island 1: Current Pose ---------------------------------------
	void BuildPoseIsland(const AComposableCameraPlayerCameraManager* PCM, FPoseIslandSnapshot& Out)
	{
		Out.Reset();
		if (!PCM)
		{
			return;
		}

		const FComposableCameraPose& Pose = PCM->CurrentCameraPose;
		const FMinimalViewInfo POV = PCM->GetCameraCacheView();

		Out.Position = Pose.Position;
		Out.Rotation = Pose.Rotation;
		Out.EffectiveFOV = Pose.GetEffectiveFieldOfView();
		Out.FocalLength = Pose.FocalLength;
		Out.AspectRatio = POV.AspectRatio;
		Out.bOrthographic = (Pose.ProjectionMode == ECameraProjectionMode::Orthographic);
		Out.OrthoWidth = Pose.OrthographicWidth;
		Out.bDualFocalMode = (Pose.FieldOfView <= 0.0 && Pose.FocalLength > 0.f);

		const bool bPoseDriven = (Pose.PhysicalCameraBlendWeight > 0.f || Pose.ExposureBlendWeight > 0.f);
		UCineCameraComponent* CineCam = nullptr;
		if (!bPoseDriven)
		{
			if (AActor* ViewTarget = PCM->GetViewTarget())
			{
				CineCam = ViewTarget->FindComponentByClass<UCineCameraComponent>();
			}
		}

		if (bPoseDriven)
		{
			Out.bHasPhysical = true;
			Out.bFromCineCamera = false;

			TStringBuilder<160> B;
			if (Out.bDualFocalMode)
			{
				B.Appendf(TEXT("%.0fmm · "), Pose.FocalLength);
			}
			B.Appendf(TEXT("f/%.1f · Focus "), Pose.Aperture);
			if (Pose.FocusDistance > 0.f)
			{
				B.Appendf(TEXT("%.0fcm"), Pose.FocusDistance);
			}
			else
			{
				B.Append(TEXT("auto"));
			}
			B.Append(TEXT(" · ISO "));
			if (Pose.ExposureBlendWeight > 0.f)
			{
				B.Appendf(TEXT("%.0f"), Pose.ISO);
			}
			else
			{
				B.Append(TEXT("auto"));
			}
			Out.PhysicalSummary = FString(B);
		}
		else if (CineCam)
		{
			Out.bHasPhysical = true;
			Out.bFromCineCamera = true;

			const FPostProcessSettings& PP = CineCam->PostProcessSettings;
			TStringBuilder<160> B;
			B.Appendf(TEXT("%.0fmm · f/%.1f · Focus %.0fcm · ISO "),
				CineCam->CurrentFocalLength,
				CineCam->CurrentAperture,
				CineCam->CurrentFocusDistance);
			if (PP.bOverride_CameraISO)
			{
				B.Appendf(TEXT("%.0f"), PP.CameraISO);
			}
			else
			{
				B.Append(TEXT("auto"));
			}
			Out.PhysicalSummary = FString(B);
		}
	}

	float ComputePoseIslandHeight(const FPoseIslandSnapshot& Snap)
	{
		float Height = KCardPadY * 2.f + KRowH * 2.f;
		if (Snap.bHasPhysical)
		{
			Height += KDividerAdvance + KRowH;
		}
		return Height;
	}

	void PaintPoseIsland(const FPanelPaintCtx& Ctx, const FPoseIslandSnapshot& Snap, const FVector2D& Pos, float Width)
	{
		const float Height = ComputePoseIslandHeight(Snap);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerRight = Pos.X + Width - KCardPadX;
		const float InnerW = FMath::Max(10.f, InnerRight - InnerLeft);
		const float TopY = Pos.Y + KCardPadY;

		// Left 67%: tabular Pos / Rot. Right 33%: peer-hierarchy FOV / Projection.
		const float SplitX = InnerLeft + FMath::FloorToFloat(InnerW * 0.67f);
		const float LeftRightX = SplitX - 7.f;
		const float RightLeftX = SplitX + 7.f;

		DrawRect(Ctx, Layer, FVector2D(SplitX, TopY + 1.f), FVector2D(1.f, KRowH * 2.f - 2.f), CDivider);

		const float LabelW = 26.f;
		const float CoordStart = InnerLeft + LabelW;
		const float CoordW = FMath::Max(9.f, (LeftRightX - CoordStart) / 3.f);

		// Row 0: Pos (X, Y, Z) | FOV (or OrthoW)
		DrawTextClipped(Ctx, Layer, TEXT("Pos"), Ctx.SansFont, InnerLeft, TopY, CoordStart - 2.f, CTextMuted);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f"), Snap.Position.X), Ctx.MonoFont,
			CoordStart, CoordStart + CoordW, TopY, CTextPrimary);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f"), Snap.Position.Y), Ctx.MonoFont,
			CoordStart + CoordW + 2.f, CoordStart + CoordW * 2.f, TopY, CTextPrimary);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f"), Snap.Position.Z), Ctx.MonoFont,
			CoordStart + CoordW * 2.f + 2.f, LeftRightX, TopY, CTextPrimary);

		if (Snap.bOrthographic)
		{
			DrawTextClipped(Ctx, Layer, TEXT("Ortho"), Ctx.SansFont, RightLeftX, TopY, RightLeftX + 34.f, CTextMuted);
			DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.0f"), Snap.OrthoWidth), Ctx.MonoFont,
				RightLeftX + 34.f, InnerRight, TopY, CTextPrimary);
		}
		else
		{
			DrawTextClipped(Ctx, Layer, TEXT("FOV"), Ctx.SansFont, RightLeftX, TopY, RightLeftX + 28.f, CTextMuted);
			DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f°"), Snap.EffectiveFOV), Ctx.MonoFont,
				RightLeftX + 28.f, InnerRight, TopY, CTextPrimary);
		}

		// Row 1: Rot (P, Y, R) | Persp/Ortho + Aspect
		const float Row1Y = TopY + KRowH;
		DrawTextClipped(Ctx, Layer, TEXT("Rot"), Ctx.SansFont, InnerLeft, Row1Y, CoordStart - 2.f, CTextMuted);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f°"), Snap.Rotation.Pitch), Ctx.MonoFont,
			CoordStart, CoordStart + CoordW, Row1Y, CTextSecondary);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f°"), Snap.Rotation.Yaw), Ctx.MonoFont,
			CoordStart + CoordW + 2.f, CoordStart + CoordW * 2.f, Row1Y, CTextSecondary);
		const bool bNearZeroRoll = FMath::Abs(Snap.Rotation.Roll) < 0.05;
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.1f°"), bNearZeroRoll ? 0.0 : Snap.Rotation.Roll), Ctx.MonoFont,
			CoordStart + CoordW * 2.f + 2.f, LeftRightX, Row1Y, bNearZeroRoll ? CTextDim : CTextSecondary);

		DrawTextClipped(Ctx, Layer, Snap.bOrthographic ? TEXT("Ortho") : TEXT("Persp"), Ctx.SansFont,
			RightLeftX, Row1Y, RightLeftX + 36.f, CTextMuted);
		DrawTextRightAligned(Ctx, Layer, FString::Printf(TEXT("%.2f"), Snap.AspectRatio), Ctx.MonoFont,
			RightLeftX + 36.f, InnerRight, Row1Y, CTextSecondary);

		// Optional Row 2: Physical / CineCamera optics summary
		if (Snap.bHasPhysical)
		{
			const float DivY = Row1Y + KRowH + 2.f;
			DrawRect(Ctx, Layer, FVector2D(InnerLeft, DivY), FVector2D(InnerW, 1.f), CDivider);
			const float Row2Y = Row1Y + KRowH + KDividerAdvance;
			const FString LensLabel = Snap.bFromCineCamera ? TEXT("Lens (Cine)") : TEXT("Lens");
			const float LensLabelW = MeasureTextWidth(Ctx, LensLabel, Ctx.SansFont) + 8.f;
			DrawTextClipped(Ctx, Layer, LensLabel, Ctx.SansFont, InnerLeft, Row2Y, InnerLeft + LensLabelW, CTextMuted);
			DrawTextRightAligned(Ctx, Layer, Snap.PhysicalSummary, Ctx.MonoFont,
				InnerLeft + LensLabelW, InnerRight, Row2Y, CTextSecondary);
		}
	}

	// ---- Island 2: Context Stack & Blend Tree -------------------------
	float ComputeStackIslandHeight(const FComposableCameraContextStackSnapshot& Snap)
	{
		float H = KCardPadY * 2.f + KHeaderH;
		if (!Snap.AutoDirectorSummary.IsEmpty())
		{
			H += KRowH + KDividerAdvance;
		}
		if (Snap.Contexts.IsEmpty())
		{
			return H + KRowH;
		}

		for (int32 CtxIdx = 0; CtxIdx < Snap.Contexts.Num(); ++CtxIdx)
		{
			if (CtxIdx > 0)
			{
				H += KDividerAdvance;
			}
			const FComposableCameraContextSnapshot& Ctxt = Snap.Contexts[CtxIdx];
			H += KRowH; // context row
			for (const FComposableCameraTreeNodeSnapshot& Node : Ctxt.TreeNodes)
			{
				H += GetStackTreeNodeRowHeight(Node, Ctxt.bIsActive);
			}
		}
		return H;
	}

	void PaintStackIsland(const FPanelPaintCtx& Ctx, const FComposableCameraContextStackSnapshot& Snap, const FVector2D& Pos, float Width)
	{
		const float Height = ComputeStackIslandHeight(Snap);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerRight = Pos.X + Width - KCardPadX;
		const float InnerW = FMath::Max(10.f, InnerRight - InnerLeft);
		float CursorY = Pos.Y + KCardPadY;

		// Island header
		const FString StackMeta = Snap.PendingDestroyCount > 0
			? FString::Printf(TEXT("Stack: %d (+%d)"), Snap.LiveStackDepth, Snap.PendingDestroyCount)
			: FString::Printf(TEXT("Stack: %d"), Snap.LiveStackDepth);
		const float MetaLeft = DrawTextRightAligned(Ctx, Layer, StackMeta, Ctx.MonoFont,
			InnerLeft + 100.f, InnerRight, CursorY, CTextDim);
		DrawTextClipped(Ctx, Layer, TEXT("Context Stack & Blend Tree"), Ctx.SansBoldFont,
			InnerLeft, CursorY, MetaLeft - 6.f, CTextMuted);
		CursorY += KHeaderH;

		if (!Snap.AutoDirectorSummary.IsEmpty())
		{
			DrawTextClipped(Ctx, Layer, FString::Printf(TEXT("AutoDir  %s"), *Snap.AutoDirectorSummary),
				Ctx.MonoFont, InnerLeft, CursorY, InnerRight, CAccentSkyText);
			CursorY += KRowH;
			DrawRect(Ctx, Layer, FVector2D(InnerLeft, CursorY + 2.f), FVector2D(InnerW, 1.f), CDivider);
			CursorY += KDividerAdvance;
		}

		if (Snap.Contexts.IsEmpty())
		{
			DrawTextClipped(Ctx, Layer, TEXT("(empty)"), Ctx.MonoFont, InnerLeft, CursorY, InnerRight, CAccentError);
			return;
		}

		constexpr float KTreeIndent = 11.f;
		constexpr float KTreeBaseInset = 7.f;

		for (int32 CtxIdx = 0; CtxIdx < Snap.Contexts.Num(); ++CtxIdx)
		{
			const FComposableCameraContextSnapshot& Ctxt = Snap.Contexts[CtxIdx];
			if (CtxIdx > 0)
			{
				DrawRect(Ctx, Layer, FVector2D(InnerLeft, CursorY + 2.f), FVector2D(InnerW, 1.f), CDivider);
				CursorY += KDividerAdvance;
			}

			bool bHasActiveBlend = false;
			for (const FComposableCameraTreeNodeSnapshot& TN : Ctxt.TreeNodes)
			{
				if (TN.Kind == EComposableCameraTreeNodeKind::InnerTransition && !TN.bDestroyed)
				{
					bHasActiveBlend = true;
					break;
				}
			}

			const FLinearColor DotColor = Ctxt.bIsPendingDestroy
				? CAccentError
				: (Ctxt.bIsActive ? (bHasActiveBlend ? CAccentBlend : CAccentLive) : CTextDim);
			DrawDot(Ctx, Layer, FVector2D(InnerLeft + 3.5f, CursorY + KRowH * 0.5f), 3.f, DotColor, Ctxt.bIsActive && !Ctxt.bIsPendingDestroy);

			const FString RightStatus = Ctxt.bIsPendingDestroy
				? TEXT("PENDING")
				: (Ctxt.bIsActive ? (bHasActiveBlend ? TEXT("BLENDING") : TEXT("ACTIVE")) : TEXT("SUSPENDED"));
			const FLinearColor StatusColor = Ctxt.bIsPendingDestroy
				? CAccentError
				: (Ctxt.bIsActive ? (bHasActiveBlend ? CAccentBlendText : CAccentLiveText) : CTextDim);
			const float StatusLeftX = DrawTextRightAligned(Ctx, Layer, RightStatus, Ctx.MonoFont,
				InnerLeft + 80.f, InnerRight, CursorY, StatusColor);

			const FString CtxTitle = Ctxt.ContextName.ToString();
			const float NameStartX = InnerLeft + 12.f;
			DrawTextClipped(Ctx, Layer, CtxTitle, Ctxt.bIsActive ? Ctx.SansBoldFont : Ctx.SansFont,
				NameStartX, CursorY, StatusLeftX - 6.f, Ctxt.bIsActive ? CTextPrimary : CTextSecondary);

			if (Ctxt.bIsBase)
			{
				const float NameW = MeasureTextWidth(Ctx, CtxTitle, Ctxt.bIsActive ? Ctx.SansBoldFont : Ctx.SansFont);
				if (NameStartX + NameW + 40.f < StatusLeftX)
				{
					DrawTextClipped(Ctx, Layer, TEXT("(base)"), Ctx.SansFont,
						NameStartX + NameW + 5.f, CursorY, StatusLeftX - 6.f, CTextDim);
				}
			}
			CursorY += KRowH;

			// Flattened DFS evaluation tree
			for (const FComposableCameraTreeNodeSnapshot& TN : Ctxt.TreeNodes)
			{
				const float RowH = GetStackTreeNodeRowHeight(TN, Ctxt.bIsActive);
				const float MidY = CursorY + RowH * 0.5f;

				// Ancestor vertical guide stems
				for (int32 L = 0; L + 1 < TN.Depth; ++L)
				{
					const float StemX = InnerLeft + KTreeBaseInset + L * KTreeIndent;
					const bool bAncestorLast = ((L + 1) < 32) && ((TN.AncestorLastFlagsBitmask & (1u << (L + 1))) != 0);
					if (!bAncestorLast)
					{
						DrawRect(Ctx, Layer, FVector2D(StemX, CursorY), FVector2D(1.f, RowH), CTreeGuide);
					}
				}

				// Own tree connector (root at Depth 0 still gets a subtle left stem under the context dot)
				const float OwnStemX = InnerLeft + KTreeBaseInset + FMath::Max(0, TN.Depth - 1) * KTreeIndent;
				if (TN.Depth == 0)
				{
					DrawRect(Ctx, Layer, FVector2D(InnerLeft + 3.f, CursorY), FVector2D(1.f, RowH), CTreeGuide);
				}
				else
				{
					const float StemH = TN.bIsLastSibling ? (MidY - CursorY) : RowH;
					DrawRect(Ctx, Layer, FVector2D(OwnStemX, CursorY), FVector2D(1.f, StemH), CTreeGuide);
					DrawRect(Ctx, Layer, FVector2D(OwnStemX, MidY), FVector2D(KTreeIndent - 3.f, 1.f), CTreeGuide);
				}

				const float RowContentX = (TN.Depth == 0)
					? (InnerLeft + 11.f)
					: (InnerLeft + KTreeBaseInset + TN.Depth * KTreeIndent);
				const float RowContentW = FMath::Max(16.f, InnerRight - RowContentX);

				// Subtle row wells for dominant leaf and transitions
				if (TN.bIsDominantLeaf && !TN.bDestroyed && !TN.bInReferencedSubtree)
				{
					DrawDominantWell(Ctx, Layer, FVector2D(RowContentX, CursorY + 0.5f), FVector2D(RowContentW, RowH - 1.f));
				}
				else if (TN.Kind == EComposableCameraTreeNodeKind::InnerTransition && Ctxt.bIsActive)
				{
					DrawRoundedWell(Ctx, Layer, FVector2D(RowContentX, CursorY + 0.5f), FVector2D(RowContentW, RowH - 1.f), CWellFill);
				}

				const float TextY = CursorY + (RowH - KRowH) * 0.5f;
				float LeftCursor = RowContentX + 5.f;
				float RightLimit = InnerRight - 4.f;
				const float DimAlpha = TN.bInReferencedSubtree ? 0.62f : 1.0f;

				// Optional role prefix (from / to)
				if (TN.Depth > 0 && !TN.bIsReferencedRoot)
				{
					const FString RoleStr = TN.bIsLastSibling ? TEXT("to") : TEXT("from");
					const FLinearColor RoleColor = (TN.bIsDominantLeaf && !TN.bInReferencedSubtree)
						? CAccentLiveText.CopyWithNewOpacity(0.80f)
						: CTextDim;
					DrawTextClipped(Ctx, Layer, RoleStr, Ctx.MonoFont, LeftCursor, TextY, RightLimit, RoleColor);
					LeftCursor += MeasureTextWidth(Ctx, RoleStr, Ctx.MonoFont) + 5.f;
				}

				switch (TN.Kind)
				{
				case EComposableCameraTreeNodeKind::InnerTransition:
				{
					// Right-aligned progress + inline S-curve sparkline on the same row!
					if (TN.TransitionProgress >= 0.f)
					{
						const FString PctText = (TN.TransitionTotal > 0.f)
							? FString::Printf(TEXT("%.0f%% %.2fs"), TN.TransitionProgress * 100.f, TN.TransitionElapsed)
							: FString::Printf(TEXT("%.0f%%"), TN.TransitionProgress * 100.f);
						RightLimit = DrawTextRightAligned(Ctx, Layer, PctText, Ctx.MonoFont,
							LeftCursor + 40.f, RightLimit, TextY,
							CAccentBlendText.CopyWithNewOpacity(DimAlpha)) - 6.f;

						if (Ctxt.bIsActive && TN.BlendCurveSamples.Num() >= 2 && (RightLimit - LeftCursor) >= (KInlineCurveW + 56.f))
						{
							const float CurveX = RightLimit - KInlineCurveW;
							const float CurveY = CursorY + (RowH - KInlineCurveH) * 0.5f;
							DrawInlineCurveSparkline(Ctx, Layer + 1,
								FVector2D(CurveX, CurveY),
								FVector2D(KInlineCurveW, KInlineCurveH),
								TN.BlendCurveSamples,
								TN.TransitionProgress,
								CAccentBlend);
							RightLimit = CurveX - 6.f;
						}
					}

					const FString KindStr = TEXT("BLEND");
					DrawTextClipped(Ctx, Layer + 1, KindStr, Ctx.MonoFont, LeftCursor, TextY, RightLimit,
						(TN.bDestroyed ? CAccentError : CAccentBlendText).CopyWithNewOpacity(DimAlpha));
					LeftCursor += MeasureTextWidth(Ctx, KindStr, Ctx.MonoFont) + 5.f;

					DrawTextClipped(Ctx, Layer + 1, MakeShortTransitionLabel(TN.DisplayLabel), Ctx.SansFont,
						LeftCursor, TextY, RightLimit, CTextPrimary.CopyWithNewOpacity(DimAlpha));
					break;
				}
				case EComposableCameraTreeNodeKind::ReferenceLeaf:
				{
					const FString KindStr = TEXT("REF");
					DrawTextClipped(Ctx, Layer + 1, KindStr, Ctx.MonoFont, LeftCursor, TextY, RightLimit,
						(TN.bDestroyed ? CAccentError : CAccentRefText).CopyWithNewOpacity(DimAlpha));
					LeftCursor += MeasureTextWidth(Ctx, KindStr, Ctx.MonoFont) + 5.f;

					DrawTextClipped(Ctx, Layer + 1, SanitizeDebugDisplayValue(TN.DisplayLabel), Ctx.SansFont,
						LeftCursor, TextY, RightLimit, CTextSecondary.CopyWithNewOpacity(DimAlpha));
					break;
				}
				case EComposableCameraTreeNodeKind::Leaf:
				{
					if (TN.bIsTransient)
					{
						const FString LifeStr = FString::Printf(TEXT("%.1f/%.1fs"), TN.LifeElapsed, TN.LifeTotal);
						RightLimit = DrawTextRightAligned(Ctx, Layer + 1, LifeStr, Ctx.MonoFont,
							LeftCursor + 50.f, RightLimit, TextY,
							TN.bIsDominantLeaf ? CAccentLiveText : CTextMuted) - 6.f;
					}

					const FString KindStr = TEXT("LEAF");
					const FLinearColor KindColor = TN.bDestroyed
						? CAccentError
						: (TN.bIsDominantLeaf && !TN.bInReferencedSubtree ? CAccentLiveText : CTextMuted);
					DrawTextClipped(Ctx, Layer + 1, KindStr, Ctx.MonoFont, LeftCursor, TextY, RightLimit,
						KindColor.CopyWithNewOpacity(DimAlpha));
					LeftCursor += MeasureTextWidth(Ctx, KindStr, Ctx.MonoFont) + 5.f;

					DrawTextClipped(Ctx, Layer + 1, SanitizeDebugDisplayValue(TN.DisplayLabel), Ctx.MonoFont,
						LeftCursor, TextY, RightLimit, CTextPrimary.CopyWithNewOpacity(DimAlpha));
					break;
				}
				}

				CursorY += RowH;
			}
		}
	}

	// ---- Island 3: Running Camera (Unified Execution-Order Node List) -
	void BuildRunningCameraIsland(const AComposableCameraPlayerCameraManager* PCM, FRunningCameraIslandSnapshot& Out)
	{
		Out.Reset();
		if (!PCM)
		{
			return;
		}

		const UComposableCameraInstance* CameraInstance = PCM->GetRunningCamera();
		if (!IsValid(CameraInstance))
		{
			return;
		}

		Out.bHasCamera = true;
		const FComposableCameraEvaluator& Camera = CameraInstance->GetEvaluator();
		const UComposableCameraTypeAsset* TypeAsset = Camera.SourceTypeAsset.Get();

		Out.CameraName = TypeAsset
			? TypeAsset->GetName()
			: (!Camera.CameraTags.IsEmpty() ? Camera.CameraTags.ToStringSimple() : CameraInstance->GetName());
		Out.CameraTags = Camera.CameraTags.IsEmpty() ? FString() : Camera.CameraTags.ToStringSimple();
		Out.bIsTransient = Camera.IsTransient();
		if (Out.bIsTransient)
		{
			Out.RemainingLife = Camera.GetRemainingLifeTime();
			Out.TotalLife = Camera.GetLifeTime();
		}

		const FComposableCameraRuntimeDataBlock* DB =
			(Camera.OwnedRuntimeDataBlock && Camera.OwnedRuntimeDataBlock->IsValid())
				? Camera.OwnedRuntimeDataBlock.Get()
				: nullptr;
		if (DB)
		{
			Out.DataBlockBytes = DB->Storage.Num();
		}

		auto AppendNodeRow = [&](int32 StepNum, int32 NodeArrayIdx, const UComposableCameraCameraNodeBase* Node)
		{
			FCameraPipelineRow& Row = Out.Rows.AddDefaulted_GetRef();
			Row.bIsSetVariable = false;
			Row.StepNumber = StepNum;
			Row.Label = MakeShortCameraNodeName(Node->GetClass());

			FLinearColor GizmoColor;
			const bool bHasGizmo = ResolveNodeGizmoColor(Node->GetClass(), GizmoColor);

			TArray<TPair<FString, FString>, TInlineAllocator<4>> Outputs;
			if (DB)
			{
				TArray<FComposableCameraNodePinDeclaration> Pins;
				const_cast<UComposableCameraCameraNodeBase*>(Node)->GatherAllPinDeclarations(Pins);
				for (const FComposableCameraNodePinDeclaration& Pin : Pins)
				{
					if (Pin.Direction != EComposableCameraPinDirection::Output)
					{
						continue;
					}
					Outputs.Emplace(Pin.PinName.ToString(), FormatCompactOutputPin(*DB, NodeArrayIdx, Pin));
				}
			}

			Row.DotColor = bHasGizmo
				? GizmoColor
				: (Outputs.Num() > 0 ? CTextSecondary : CTextDim);

			if (Outputs.Num() == 1)
			{
				Row.InlineSummary = MoveTemp(Outputs[0].Value);
			}
			else if (Outputs.Num() == 2 && (Outputs[0].Value.Len() + Outputs[1].Value.Len() <= 34))
			{
				Row.InlineSummary = FString::Printf(TEXT("%s · %s"), *Outputs[0].Value, *Outputs[1].Value);
			}
			else if (Outputs.Num() >= 2)
			{
				Row.InlineSummary = MoveTemp(Outputs[0].Value);
				for (int32 i = 1; i < Outputs.Num(); ++i)
				{
					Row.ExtraOutputs.Add(MoveTemp(Outputs[i]));
				}
			}
		};

		if (TypeAsset && TypeAsset->FullExecChain.Num() > 0)
		{
			int32 StepNum = 0;
			const int32 NumCameraSlots = Camera.GetNumCameraNodeSlots();
			for (const FComposableCameraExecEntry& Entry : TypeAsset->FullExecChain)
			{
				if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode)
				{
					if (Entry.CameraNodeIndex < 0 || Entry.CameraNodeIndex >= NumCameraSlots)
					{
						continue;
					}
					const UComposableCameraCameraNodeBase* Node = Camera.GetCameraNodeTemplate(Entry.CameraNodeIndex);
					if (!Node)
					{
						continue;
					}
					++StepNum;
					AppendNodeRow(StepNum, Entry.CameraNodeIndex, Node);
				}
				else if (Entry.EntryType == EComposableCameraExecEntryType::SetVariable)
				{
					FCameraPipelineRow& Row = Out.Rows.AddDefaulted_GetRef();
					Row.bIsSetVariable = true;
					Row.Label = FString::Printf(TEXT("↳ %s ← %s"),
						*Entry.VariableName.ToString(),
						*Entry.SourcePinName.ToString());
				}
			}
			Out.ExecNodeCount = StepNum;
		}
		else
		{
			int32 StepNum = 0;
			const int32 NumCameraSlots = Camera.GetNumCameraNodeSlots();
			for (int32 i = 0; i < NumCameraSlots; ++i)
			{
				const UComposableCameraCameraNodeBase* Node = Camera.GetCameraNodeTemplate(i);
				if (!Node)
				{
					continue;
				}
				++StepNum;
				AppendNodeRow(StepNum, i, Node);
			}
			Out.ExecNodeCount = StepNum;
		}

		// Exposed parameters + internal variables
		if (TypeAsset && DB)
		{
			for (const FComposableCameraExposedParameter& Param : TypeAsset->GetExposedParameters())
			{
				FString ValueStr = TEXT("(unresolved)");
				if (const int32* Offset = DB->ExposedParameterOffsets.Find(Param.ParameterName))
				{
					ValueStr = FormatCompactTypedSlot(*DB, *Offset, Param.PinType, Param.EnumType);
				}
				Out.Parameters.Emplace(Param.ParameterName.ToString(), MoveTemp(ValueStr));
			}

			if (DB->InternalVariableOffsets.Num() > 0)
			{
				struct FVarTypeInfo
				{
					EComposableCameraPinType PinType;
					const UEnum* EnumType;
				};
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

				for (const TPair<FName, int32>& Pair : DB->InternalVariableOffsets)
				{
					EComposableCameraPinType PinType = EComposableCameraPinType::Float;
					const UEnum* EnumType = nullptr;
					if (const FVarTypeInfo* Found = VarTypes.Find(Pair.Key))
					{
						PinType = Found->PinType;
						EnumType = Found->EnumType;
					}
					Out.Variables.Emplace(
						Pair.Key.ToString(),
						FormatCompactTypedSlot(*DB, Pair.Value, PinType, EnumType));
				}
				Out.Variables.Sort([](const TPair<FString, FString>& A, const TPair<FString, FString>& B)
				{
					return A.Key < B.Key;
				});
			}
		}
	}

	float ComputeRunningCameraIslandHeight(const FRunningCameraIslandSnapshot& Snap)
	{
		float H = KCardPadY * 2.f + KHeaderH;
		if (!Snap.bHasCamera)
		{
			return H + KRowH;
		}

		if (Snap.Rows.IsEmpty())
		{
			H += KRowH;
		}
		else
		{
			for (const FCameraPipelineRow& Row : Snap.Rows)
			{
				H += KRowH + Row.ExtraOutputs.Num() * KRowH;
			}
		}

		const int32 TagRows = (!Snap.CameraTags.IsEmpty() ? 1 : 0);
		const int32 BindingRows = TagRows + Snap.Parameters.Num() + Snap.Variables.Num();
		if (BindingRows > 0)
		{
			H += KDividerAdvance + BindingRows * KRowH;
		}
		return H;
	}

	void PaintRunningCameraIsland(const FPanelPaintCtx& Ctx, const FRunningCameraIslandSnapshot& Snap, const FVector2D& Pos, float Width)
	{
		const float Height = ComputeRunningCameraIslandHeight(Snap);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerRight = Pos.X + Width - KCardPadX;
		const float InnerW = FMath::Max(10.f, InnerRight - InnerLeft);
		float CursorY = Pos.Y + KCardPadY;

		FString Meta = Snap.bHasCamera
			? FString::Printf(TEXT("%d exec · %d B"), Snap.ExecNodeCount, Snap.DataBlockBytes)
			: FString(TEXT("idle"));
		if (Snap.bIsTransient)
		{
			Meta += FString::Printf(TEXT(" · %.1f/%.1fs"), Snap.RemainingLife, Snap.TotalLife);
		}
		const float MetaLeft = DrawTextRightAligned(Ctx, Layer, Meta, Ctx.MonoFont,
			InnerLeft + 100.f, InnerRight, CursorY, CTextDim);
		DrawTextClipped(Ctx, Layer, TEXT("Running Camera · Nodes"), Ctx.SansBoldFont,
			InnerLeft, CursorY, MetaLeft - 6.f, CTextMuted);
		CursorY += KHeaderH;

		if (!Snap.bHasCamera)
		{
			DrawTextClipped(Ctx, Layer, TEXT("(none)"), Ctx.MonoFont, InnerLeft, CursorY, InnerRight, CTextDim);
			return;
		}

		if (Snap.Rows.IsEmpty())
		{
			DrawTextClipped(Ctx, Layer, TEXT("(no nodes)"), Ctx.MonoFont, InnerLeft, CursorY, InnerRight, CTextDim);
			CursorY += KRowH;
		}
		else
		{
			// Continuous execution rail along the left edge of the unified node list
			float TotalRowsH = 0.f;
			for (const FCameraPipelineRow& Row : Snap.Rows)
			{
				TotalRowsH += KRowH + Row.ExtraOutputs.Num() * KRowH;
			}
			DrawRect(Ctx, Layer, FVector2D(InnerLeft + 2.f, CursorY + 2.f), FVector2D(1.f, FMath::Max(2.f, TotalRowsH - 4.f)), CTreeGuide);

			const float StepX = InnerLeft + 8.f;
			const float DotCenterX = StepX + 18.f;
			const float NameX = DotCenterX + 7.f;

			for (const FCameraPipelineRow& Row : Snap.Rows)
			{
				if (Row.bIsSetVariable)
				{
					DrawTextClipped(Ctx, Layer, Row.Label, Ctx.MonoFont,
						NameX + 4.f, CursorY, InnerRight, CTextMuted);
					CursorY += KRowH;
					continue;
				}

				DrawTextClipped(Ctx, Layer, FString::Printf(TEXT("%02d"), Row.StepNumber), Ctx.MonoFont,
					StepX, CursorY, DotCenterX - 3.f, CTextDim);
				DrawDot(Ctx, Layer, FVector2D(DotCenterX, CursorY + KRowH * 0.5f), 2.5f, Row.DotColor, false);

				float NameRightLimit = InnerRight;
				if (!Row.InlineSummary.IsEmpty())
				{
					const float MinValueLeft = InnerLeft + FMath::FloorToFloat(InnerW * 0.44f);
					NameRightLimit = DrawTextRightAligned(Ctx, Layer, Row.InlineSummary, Ctx.MonoFont,
						MinValueLeft, InnerRight, CursorY, CTextSecondary) - 6.f;
				}

				DrawTextClipped(Ctx, Layer, Row.Label, Ctx.SansFont,
					NameX, CursorY, NameRightLimit, CTextPrimary);
				CursorY += KRowH;

				for (const TPair<FString, FString>& Extra : Row.ExtraOutputs)
				{
					const float ValLeft = DrawTextRightAligned(Ctx, Layer, Extra.Value, Ctx.MonoFont,
						NameX + 44.f, InnerRight, CursorY, CTextSecondary);
					DrawTextClipped(Ctx, Layer, Extra.Key, Ctx.MonoFont,
						NameX + 8.f, CursorY, ValLeft - 6.f, CTextDim);
					CursorY += KRowH;
				}
			}
		}

		// Camera Tags + Exposed Parameters + Internal Variables footer
		if (!Snap.CameraTags.IsEmpty() || Snap.Parameters.Num() > 0 || Snap.Variables.Num() > 0)
		{
			DrawRect(Ctx, Layer, FVector2D(InnerLeft, CursorY + 2.f), FVector2D(InnerW, 1.f), CDivider);
			CursorY += KDividerAdvance;

			if (!Snap.CameraTags.IsEmpty())
			{
				const float ValLeft = DrawTextRightAligned(Ctx, Layer, Snap.CameraTags, Ctx.MonoFont,
					InnerLeft + 56.f, InnerRight, CursorY, CTextSecondary);
				DrawTextClipped(Ctx, Layer, TEXT("Tags"), Ctx.MonoFont,
					InnerLeft, CursorY, ValLeft - 6.f, CTextMuted);
				CursorY += KRowH;
			}
			for (const TPair<FString, FString>& Param : Snap.Parameters)
			{
				const float ValLeft = DrawTextRightAligned(Ctx, Layer, Param.Value, Ctx.MonoFont,
					InnerLeft + 80.f, InnerRight, CursorY, CAccentBlendText);
				DrawTextClipped(Ctx, Layer, FString::Printf(TEXT("Param · %s"), *Param.Key), Ctx.MonoFont,
					InnerLeft, CursorY, ValLeft - 6.f, CTextMuted);
				CursorY += KRowH;
			}
			for (const TPair<FString, FString>& Var : Snap.Variables)
			{
				const float ValLeft = DrawTextRightAligned(Ctx, Layer, Var.Value, Ctx.MonoFont,
					InnerLeft + 80.f, InnerRight, CursorY, CAccentSkyText);
				DrawTextClipped(Ctx, Layer, FString::Printf(TEXT("Var · %s"), *Var.Key), Ctx.MonoFont,
					InnerLeft, CursorY, ValLeft - 6.f, CTextMuted);
				CursorY += KRowH;
			}
		}
	}

	// ---- Island 5: Active Viewport Gizmo Legend -----------------------
	void BuildLegendSwatches(
		const AComposableCameraPlayerCameraManager* PCM,
		const FComposableCameraContextStackSnapshot& StackSnap,
		TArray<FLegendSwatchRow>& OutSwatches)
	{
		OutSwatches.Reset();
		if (!PCM || !IsConsoleVarEnabled(TEXT("CCS.Debug.Viewport")))
		{
			return;
		}

		const bool bAllTransitions = IsConsoleVarEnabled(TEXT("CCS.Debug.Viewport.Transitions.All"));
		const bool bAllNodes = IsConsoleVarEnabled(TEXT("CCS.Debug.Viewport.Nodes.All"));
		const UComposableCameraInstance* RunningCamera = PCM->GetRunningCamera();

		auto IsRelevantToCamera = [&](const FComposableCameraViewportDebugLegendEntry& E) -> bool
		{
			if (!IsValid(RunningCamera))
			{
				return false;
			}
			const FComposableCameraEvaluator& Eval = RunningCamera->GetEvaluator();
			const int32 NumSlots = Eval.GetNumCameraNodeSlots();
			for (int32 SlotIdx = 0; SlotIdx < NumSlots; ++SlotIdx)
			{
				const UComposableCameraCameraNodeBase* NodeTemplate = Eval.GetCameraNodeTemplate(SlotIdx);
				if (NodeTemplate && ComposableCameraViewportDebugLegend::EntryMatchesClass(E, NodeTemplate->GetClass()))
				{
					return true;
				}
			}
			return false;
		};

		auto IsRelevantToActiveTransitions = [&](const FComposableCameraViewportDebugLegendEntry& E) -> bool
		{
			for (const FComposableCameraContextSnapshot& Context : StackSnap.Contexts)
			{
				if (!Context.bIsActive || Context.bIsPendingDestroy)
				{
					continue;
				}
				for (const FComposableCameraTreeNodeSnapshot& TreeNode : Context.TreeNodes)
				{
					if (TreeNode.Kind == EComposableCameraTreeNodeKind::InnerTransition
						&& !TreeNode.bDestroyed
						&& ComposableCameraViewportDebugLegend::EntryMatchesClassName(E, TreeNode.DisplayLabel))
					{
						return true;
					}
				}
				return false;
			}
			return false;
		};

		TArray<FLegendSwatchRow, TInlineAllocator<8>> TransitionSwatches;
		TArray<FLegendSwatchRow, TInlineAllocator<12>> NodeSwatches;

		for (const FComposableCameraViewportDebugLegendEntry& E : FComposableCameraViewportDebug::GetLegendEntries())
		{
			const bool bEnabled = E.bIsTransition
				? (bAllTransitions || IsConsoleVarEnabled(E.CVarName))
				: (bAllNodes || IsConsoleVarEnabled(E.CVarName));
			if (!bEnabled)
			{
				continue;
			}

			if (E.bIsTransition)
			{
				if (IsRelevantToActiveTransitions(E))
				{
					TransitionSwatches.Add({ E.Label, FComposableCameraViewportDebugColors::ToLinearColor(E.Color) });
				}
			}
			else if (IsRelevantToCamera(E))
			{
				NodeSwatches.Add({ E.Label, FComposableCameraViewportDebugColors::ToLinearColor(E.Color) });
			}
		}

		if (TransitionSwatches.Num() > 0)
		{
			OutSwatches.Add({ TEXT("Source Pose"),
				FComposableCameraViewportDebugColors::ToLinearColor(FComposableCameraViewportDebugColors::SourcePose()) });
			OutSwatches.Add({ TEXT("Target Pose"),
				FComposableCameraViewportDebugColors::ToLinearColor(FComposableCameraViewportDebugColors::TargetPose()) });
			OutSwatches.Append(MoveTemp(TransitionSwatches));
		}
		OutSwatches.Append(MoveTemp(NodeSwatches));
	}

	float ComputeLegendIslandHeight(const TArray<FLegendSwatchRow>& Swatches, float /*Width*/, const FPanelPaintCtx& /*Ctx*/)
	{
		if (Swatches.IsEmpty())
		{
			return 0.f;
		}
		const int32 NumRows = (Swatches.Num() + 2) / 3; // 3 compact swatches per row
		return KCardPadY * 2.f + NumRows * KRowH;
	}

	void PaintLegendIsland(const FPanelPaintCtx& Ctx, const TArray<FLegendSwatchRow>& Swatches, const FVector2D& Pos, float Width)
	{
		if (Swatches.IsEmpty())
		{
			return;
		}

		const float Height = ComputeLegendIslandHeight(Swatches, Width, Ctx);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerW = FMath::Max(12.f, Width - 2.f * KCardPadX);
		const float ColW = InnerW / 3.f;
		const float TopY = Pos.Y + KCardPadY;

		for (int32 i = 0; i < Swatches.Num(); ++i)
		{
			const int32 Row = i / 3;
			const int32 Col = i % 3;
			const float CellX = InnerLeft + Col * ColW;
			const float CellY = TopY + Row * KRowH;

			DrawDot(Ctx, Layer, FVector2D(CellX + 3.5f, CellY + KRowH * 0.5f), 3.f, Swatches[i].Color, false);
			DrawTextClipped(Ctx, Layer, Swatches[i].Label, Ctx.SansFont,
				CellX + 10.f, CellY, CellX + ColW - 3.f, CTextSecondary);
		}
	}
}

#endif // !UE_BUILD_SHIPPING
