// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanel.h"
#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "Brushes/SlateRoundedBoxBrush.h"
#include "Containers/Ticker.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Debug/ComposableCameraPoseHistoryData.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Rendering/DrawElements.h"
#include "Rendering/RenderingCommon.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "Styling/WidgetStyle.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"

#if WITH_EDITOR
#include "Editor.h"
#endif

namespace ComposableCameraDebugPanelPrivate
{
	namespace
	{
		struct FPanelSharedBrushes
		{
			FSlateRoundedBoxBrush IslandBlur  { FLinearColor::FromSRGBColor(FColor(18, 24, 36, 143)), KIslandRadius, FLinearColor::FromSRGBColor(FColor(255, 255, 255, 38)), 1.0f };
			FSlateRoundedBoxBrush IslandSolid { FLinearColor::FromSRGBColor(FColor(14, 19, 29, 214)), KIslandRadius, FLinearColor::FromSRGBColor(FColor(255, 255, 255, 42)), 1.0f };
			FSlateRoundedBoxBrush Well        { FLinearColor::White, 4.5f };
			FSlateRoundedBoxBrush DominantWell{ FLinearColor::FromSRGBColor(FColor( 52, 211, 153, 36)), 4.5f, FLinearColor::FromSRGBColor(FColor( 52, 211, 153, 72)), 1.0f };
			FSlateRoundedBoxBrush WarnWell    { FLinearColor::FromSRGBColor(FColor(251, 191,  36, 38)), 4.5f, FLinearColor::FromSRGBColor(FColor(251, 191,  36, 77)), 1.0f };
			FSlateRoundedBoxBrush ErrorWell   { FLinearColor::FromSRGBColor(FColor(239,  68,  68, 46)), 4.5f, FLinearColor::FromSRGBColor(FColor(248, 113, 113, 92)), 1.0f };
			FSlateRoundedBoxBrush Capsule     { FLinearColor::White };
		};

		const FPanelSharedBrushes& GetBrushes()
		{
			static const FPanelSharedBrushes Brushes;
			return Brushes;
		}
	}

	int32 DrawGlassIsland(const FPanelPaintCtx& Ctx, const FVector2D& Pos, const FVector2D& Size)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f)
		{
			return Ctx.BaseLayer;
		}

		const FGeometry IslandGeom = Ctx.Geom.MakeChild(Size, FSlateLayoutTransform(Pos));
		int32 NextLayer = Ctx.BaseLayer;

		if (Ctx.bEnableBlur && FPlatformMisc::SupportsBackbufferSampling())
		{
			constexpr FSlateBlurParams BlurParams = ComputeSlateBlurParams(12.0f);
			static_assert((BlurParams.KernelSize % 2) == 1 && BlurParams.KernelSize >= 3 && BlurParams.KernelSize <= 251,
				"MakePostProcessBlur requires an odd KernelSize in [3, 251] to stay in-bounds in AddSlatePostProcessBlurPass.");

			const FSlateRect ViewportRenderRect = Ctx.Geom.GetRenderBoundingRect();
			const FSlateRect ClippedRenderRect = IslandGeom.GetRenderBoundingRect().IntersectionWith(ViewportRenderRect);
			const FVector2D RenderSize = ClippedRenderRect.GetSize();
			if (ClippedRenderRect.IsValid() && RenderSize.X > 1.0f && RenderSize.Y > 1.0f)
			{
				const int32 RTWidth = BlurParams.DownsampleAmount > 0
					? FMath::DivideAndRoundUp(FMath::RoundToInt32(RenderSize.X), BlurParams.DownsampleAmount)
					: FMath::RoundToInt32(RenderSize.X);
				const int32 RTHeight = BlurParams.DownsampleAmount > 0
					? FMath::DivideAndRoundUp(FMath::RoundToInt32(RenderSize.Y), BlurParams.DownsampleAmount)
					: FMath::RoundToInt32(RenderSize.Y);
				if (RTWidth > 0 && RTHeight > 0)
				{
					const FPaintGeometry BlurPaintGeom(
						ClippedRenderRect.GetTopLeft(),
						RenderSize,
						IslandGeom.GetAccumulatedLayoutTransform().GetScale());

					Ctx.OutElements.PushClip(FSlateClippingZone(IslandGeom));
					FSlateDrawElement::MakePostProcessBlur(
						Ctx.OutElements,
						NextLayer,
						BlurPaintGeom,
						FVector4f(
							static_cast<float>(BlurParams.KernelSize),
							BlurParams.ComputedStrength,
							static_cast<float>(RTWidth),
							static_cast<float>(RTHeight)),
						BlurParams.DownsampleAmount,
						FVector4f(KIslandRadius * IslandGeom.Scale));
					Ctx.OutElements.PopClip();
					++NextLayer;
				}
			}
		}

		const FSlateRoundedBoxBrush& CardBrush = Ctx.bEnableBlur ? GetBrushes().IslandBlur : GetBrushes().IslandSolid;
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			NextLayer,
			IslandGeom.ToPaintGeometry(),
			&CardBrush,
			ESlateDrawEffect::None,
			CardBrush.GetTint(FWidgetStyle()));

		return NextLayer + 1;
	}

	void DrawRoundedWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& FillColor)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			&GetBrushes().Well,
			ESlateDrawEffect::None,
			FillColor);
	}

	void DrawDominantWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		const FSlateRoundedBoxBrush& Brush = GetBrushes().DominantWell;
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			&Brush,
			ESlateDrawEffect::None,
			Brush.GetTint(FWidgetStyle()));
	}

	void DrawWarnWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		const FSlateRoundedBoxBrush& Brush = GetBrushes().WarnWell;
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			&Brush,
			ESlateDrawEffect::None,
			Brush.GetTint(FWidgetStyle()));
	}

	void DrawErrorWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		const FSlateRoundedBoxBrush& Brush = GetBrushes().ErrorWell;
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			&Brush,
			ESlateDrawEffect::None,
			Brush.GetTint(FWidgetStyle()));
	}

	void DrawPill(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& FillColor)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			&GetBrushes().Capsule,
			ESlateDrawEffect::None,
			FillColor);
	}

	void DrawDot(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Center, float Radius, const FLinearColor& Color, bool bGlow)
	{
		if (Radius <= 0.f) { return; }
		if (bGlow)
		{
			const float HaloR = Radius * 2.1f;
			DrawPill(Ctx, Layer, Center - FVector2D(HaloR, HaloR), FVector2D(HaloR * 2.f, HaloR * 2.f),
				Color.CopyWithNewOpacity(Color.A * 0.24f));
		}
		DrawPill(Ctx, Layer, Center - FVector2D(Radius, Radius), FVector2D(Radius * 2.f, Radius * 2.f), Color);
	}

	void DrawRect(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		FSlateDrawElement::MakeBox(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(Size, FSlateLayoutTransform(Pos)),
			FCoreStyle::Get().GetBrush(TEXT("WhiteBrush")),
			ESlateDrawEffect::None,
			Color);
	}

	void DrawProgressBar(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, float Progress01, const FLinearColor& FillColor)
	{
		if (Size.X <= 0.f || Size.Y <= 0.f) { return; }
		DrawPill(Ctx, Layer, Pos, Size, FLinearColor(1.f, 1.f, 1.f, 0.10f));
		const float Clamped = FMath::Clamp(Progress01, 0.f, 1.f);
		if (Clamped > 0.01f)
		{
			const float FillW = FMath::Max(Size.Y, Size.X * Clamped);
			DrawPill(Ctx, Layer, Pos, FVector2D(FMath::Min(Size.X, FillW), Size.Y), FillColor);
		}
	}

	float MeasureTextWidth(const FPanelPaintCtx& Ctx, const FString& Text, const FSlateFontInfo& Font)
	{
		if (Text.IsEmpty())
		{
			return 0.f;
		}
		return static_cast<float>(Ctx.FontMeasure.Measure(Text, Font).X);
	}

	void DrawTextClipped(
		const FPanelPaintCtx& Ctx,
		int32 Layer,
		const FString& InText,
		const FSlateFontInfo& Font,
		float X,
		float Y,
		float MaxRightX,
		const FLinearColor& Color)
	{
		const float MaxWidth = MaxRightX - X;
		if (MaxWidth <= 2.f || InText.IsEmpty())
		{
			return;
		}

		const FStringView View(InText);
		const int32 LastFitIdx = Ctx.FontMeasure.FindLastWholeCharacterIndexBeforeOffset(
			View, Font, FMath::FloorToInt(MaxWidth));
		if (LastFitIdx == View.Len() - 1)
		{
			// Fast zero-alloc path: entire string fits.
			FSlateDrawElement::MakeText(
				Ctx.OutElements,
				Layer,
				Ctx.Geom.ToPaintGeometry(FVector2D(MaxWidth, KRowH), FSlateLayoutTransform(FVector2D(X, Y + 1.f))),
				InText,
				Font,
				ESlateDrawEffect::None,
				Color);
			return;
		}

		static const FString Ellipsis = TEXT("…");
		const float EllipsisW = MeasureTextWidth(Ctx, Ellipsis, Font);
		if (EllipsisW >= MaxWidth)
		{
			return;
		}

		const int32 PrefixLastIdx = Ctx.FontMeasure.FindLastWholeCharacterIndexBeforeOffset(
			View, Font, FMath::FloorToInt(MaxWidth - EllipsisW));
		const FString Clipped = (PrefixLastIdx >= 0)
			? (InText.Left(PrefixLastIdx + 1) + Ellipsis)
			: Ellipsis;

		FSlateDrawElement::MakeText(
			Ctx.OutElements,
			Layer,
			Ctx.Geom.ToPaintGeometry(FVector2D(MaxWidth, KRowH), FSlateLayoutTransform(FVector2D(X, Y + 1.f))),
			Clipped,
			Font,
			ESlateDrawEffect::None,
			Color);
	}

	float DrawTextRightAligned(
		const FPanelPaintCtx& Ctx,
		int32 Layer,
		const FString& InText,
		const FSlateFontInfo& Font,
		float MinLeftX,
		float RightX,
		float Y,
		const FLinearColor& Color)
	{
		if (InText.IsEmpty() || RightX <= MinLeftX + 2.f)
		{
			return RightX;
		}
		const float TextW = MeasureTextWidth(Ctx, InText, Font);
		const float DrawX = FMath::Max(MinLeftX, RightX - TextW);
		DrawTextClipped(Ctx, Layer, InText, Font, DrawX, Y, RightX + 1.f, Color);
		return DrawX;
	}

	void DrawInlineCurveSparkline(
		const FPanelPaintCtx& Ctx,
		int32 Layer,
		const FVector2D& Pos,
		const FVector2D& Size,
		TConstArrayView<float> Samples,
		float Progress01,
		const FLinearColor& AccentColor)
	{
		const int32 NumPts = Samples.Num();
		if (NumPts < 2 || Size.X <= 4.f || Size.Y <= 3.f)
		{
			return;
		}

		const float ClampedProgress = FMath::Clamp(Progress01, 0.f, 1.f);
		const float ProgressX = Pos.X + Size.X * ClampedProgress;
		const float BottomY = Pos.Y + Size.Y;
		const int32 SegCount = NumPts - 1;
		const float SegW = Size.X / static_cast<float>(SegCount);

		auto SampleY = [&](float SampleVal) -> float
		{
			return BottomY - FMath::Clamp(SampleVal, 0.f, 1.f) * (Size.Y - 1.f);
		};

		// 1. Gradient area-under-curve fill up to ProgressX
		if (ClampedProgress > 0.005f)
		{
			const FSlateResourceHandle WhiteHandle =
				FCoreStyle::Get().GetBrush(TEXT("WhiteBrush"))->GetRenderingResource();
			if (WhiteHandle.IsValid())
			{
				const FSlateRenderTransform& RenderXform = Ctx.Geom.GetAccumulatedRenderTransform();
				const FColor TopFill = AccentColor.CopyWithNewOpacity(0.34f).ToFColor(true);
				const FColor BotFill = AccentColor.CopyWithNewOpacity(0.03f).ToFColor(true);

				TArray<FSlateVertex> Verts;
				TArray<SlateIndex> Indices;
				Verts.Reserve(SegCount * 4 + 4);
				Indices.Reserve(SegCount * 6 + 6);

				auto AddTrapezoid = [&](float X0, float Y0, float X1, float Y1)
				{
					const SlateIndex Base = static_cast<SlateIndex>(Verts.Num());
					Verts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RenderXform, FVector2f(X0, Y0), FVector2f::ZeroVector, TopFill));
					Verts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RenderXform, FVector2f(X1, Y1), FVector2f::ZeroVector, TopFill));
					Verts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RenderXform, FVector2f(X1, BottomY), FVector2f::ZeroVector, BotFill));
					Verts.Add(FSlateVertex::Make<ESlateVertexRounding::Disabled>(RenderXform, FVector2f(X0, BottomY), FVector2f::ZeroVector, BotFill));
					Indices.Add(Base + 0); Indices.Add(Base + 1); Indices.Add(Base + 2);
					Indices.Add(Base + 0); Indices.Add(Base + 2); Indices.Add(Base + 3);
				};

				for (int32 i = 0; i < SegCount; ++i)
				{
					const float X0 = Pos.X + i * SegW;
					const float X1 = Pos.X + (i + 1) * SegW;
					if (X0 >= ProgressX)
					{
						break;
					}
					const float Y0 = SampleY(Samples[i]);
					const float Y1 = SampleY(Samples[i + 1]);
					if (X1 <= ProgressX + 0.01f)
					{
						AddTrapezoid(X0, Y0, X1, Y1);
					}
					else
					{
						const float T = (ProgressX - X0) / FMath::Max(1e-4f, X1 - X0);
						AddTrapezoid(X0, Y0, ProgressX, FMath::Lerp(Y0, Y1, T));
					}
				}

				if (Verts.Num() > 0)
				{
					FSlateDrawElement::MakeCustomVerts(
						Ctx.OutElements, Layer, WhiteHandle, Verts, Indices, nullptr, 0, 0);
				}
			}
		}

		// 2. Full curve track + reached curve highlight (GPU-antialiased MakeLines)
		TArray<FVector2f> FullPts;
		TArray<FVector2f> ReachedPts;
		FullPts.Reserve(NumPts);
		ReachedPts.Reserve(NumPts + 1);

		FVector2D PlayheadPos(Pos.X, SampleY(Samples[0]));
		for (int32 i = 0; i < NumPts; ++i)
		{
			const float X = Pos.X + i * SegW;
			const float Y = SampleY(Samples[i]);
			FullPts.Emplace(X, Y);

			if (X <= ProgressX + 0.01f)
			{
				ReachedPts.Emplace(X, Y);
				PlayheadPos = FVector2D(X, Y);
			}
			else if (i > 0 && (Pos.X + (i - 1) * SegW) < ProgressX)
			{
				const float PrevX = Pos.X + (i - 1) * SegW;
				const float PrevY = SampleY(Samples[i - 1]);
				const float T = (ProgressX - PrevX) / FMath::Max(1e-4f, X - PrevX);
				const float InterpY = FMath::Lerp(PrevY, Y, T);
				ReachedPts.Emplace(ProgressX, InterpY);
				PlayheadPos = FVector2D(ProgressX, InterpY);
			}
		}

		const FPaintGeometry RootPaintGeom = Ctx.Geom.ToPaintGeometry();
		FSlateDrawElement::MakeLines(
			Ctx.OutElements, Layer + 1, RootPaintGeom, MoveTemp(FullPts),
			ESlateDrawEffect::None, FLinearColor(1.f, 1.f, 1.f, 0.22f), true, 1.2f);
		if (ReachedPts.Num() >= 2)
		{
			FSlateDrawElement::MakeLines(
				Ctx.OutElements, Layer + 2, RootPaintGeom, MoveTemp(ReachedPts),
				ESlateDrawEffect::None, AccentColor, true, 1.6f);
		}

		// 3. Playhead dot
		DrawDot(Ctx, Layer + 3, PlayheadPos, 2.2f, AccentColor, false);
	}

	FString MakeShortCameraNodeName(const UClass* NodeClass)
	{
		if (!NodeClass)
		{
			return TEXT("(NullNode)");
		}
		FString Name = FName::NameToDisplayString(NodeClass->GetName(), false);
		Name.RemoveFromStart(TEXT("Composable Camera "));
		Name.RemoveFromEnd(TEXT(" Camera Node"));
		Name.RemoveFromEnd(TEXT(" Node"));
		Name.TrimStartAndEndInline();
		return Name;
	}

	FString MakeShortTransitionLabel(const FString& InLabel)
	{
		FString Clean = InLabel;
		Clean.RemoveFromStart(TEXT("ComposableCamera"));
		Clean.RemoveFromStart(TEXT("Composable Camera "));
		Clean.RemoveFromEnd(TEXT("Transition"));
		Clean.RemoveFromEnd(TEXT(" Transition"));
		Clean.TrimStartAndEndInline();
		return Clean.IsEmpty() ? InLabel : Clean;
	}

	FString SanitizeDebugDisplayValue(FString InValue)
	{
		// Strip WorldPartition / OFPA generated `_C_UAID_...` or `_UAID_...` actor suffixes
		int32 UaidIdx = InValue.Find(TEXT("_C_UAID_"), ESearchCase::CaseSensitive);
		if (UaidIdx != INDEX_NONE)
		{
			InValue.LeftInline(UaidIdx);
		}
		else
		{
			UaidIdx = InValue.Find(TEXT("_UAID_"), ESearchCase::CaseSensitive);
			if (UaidIdx != INDEX_NONE)
			{
				InValue.LeftInline(UaidIdx);
			}
		}
		return InValue;
	}
} // namespace ComposableCameraDebugPanelPrivate

using namespace ComposableCameraDebugPanelPrivate;

namespace
{
	// ---- Console variables (preserve exact names & types for ConsoleControls) ----
	static TAutoConsoleVariable<int32> CVarPanelEnabled(
		TEXT("CCS.Debug.Panel"),
		0,
		TEXT("Toggle the in-viewport frosted-glass debug panel for ComposableCameraSystem.\n")
		TEXT("  0: disabled (no Slate overlay mounted)\n")
		TEXT("  1: enabled"),
		ECVF_Default);

	static TAutoConsoleVariable<bool> CVarPanelBlur(
		TEXT("CCS.Debug.Panel.Blur"),
		true,
		TEXT("Toggle Slate background blur behind CCS debug HUD cards.\n")
		TEXT("  false: solid translucent cards (use when profiling strict GPU frame times)\n")
		TEXT("  true:  frosted-glass blur enabled (default)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarPanelWidth(
		TEXT("CCS.Debug.Panel.Width"),
		0.27f,
		TEXT("Fraction of viewport width occupied by each debug panel column (clamped to 0.15-0.60)."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelPage(
		TEXT("CCS.Debug.Panel.Page"),
		0,
		TEXT("Zero-based page index when debug islands exceed two-column viewport capacity."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelLegend(
		TEXT("CCS.Debug.Panel.Legend"),
		1,
		TEXT("Show active 3D viewport gizmo color swatches when CCS.Debug.Viewport is enabled."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelWarnings(
		TEXT("CCS.Debug.Panel.Warnings"),
		1,
		TEXT("Show recent LogComposableCamera* warnings and errors in the Active Overlays card."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPanelPatches(
		TEXT("CCS.Debug.Panel.Patches"),
		1,
		TEXT("Show active Director, Global, and Sequencer camera patches in the Active Overlays card."),
		ECVF_Default);

	static TAutoConsoleVariable<int32> CVarPoseHistoryEnabled(
		TEXT("CCS.Debug.Panel.PoseHistory"),
		0,
		TEXT("Toggle the right-side Pose History sparkline card.\n")
		TEXT("  0: disabled\n")
		TEXT("  1: enabled (6 sparkline rows with mouse-hover scrub preview)"),
		ECVF_Default);

	static TAutoConsoleVariable<float> CVarPoseHistoryWidth(
		TEXT("CCS.Debug.Panel.PoseHistory.Width"),
		0.23f,
		TEXT("Fraction of viewport width occupied by the Pose History card (clamped to 0.15-0.50)."),
		ECVF_Default);

	float ResolveTopSafeMargin()
	{
#if WITH_EDITOR
		if (GEditor && GEditor->bIsSimulatingInEditor)
		{
			// Clear UE 5.6's floating Level Editor viewport toolbar pills during F8 Eject / Simulate.
			return KEditorToolbarTopMargin;
		}
#endif
		return KOuterMargin;
	}

	AComposableCameraPlayerCameraManager* ResolvePCMForViewport(const UGameViewportClient* GVC)
	{
		if (GVC)
		{
			if (UWorld* World = GVC->GetWorld())
			{
				if (!World->bIsTearingDown && (World->WorldType == EWorldType::PIE || World->WorldType == EWorldType::Game))
				{
					if (GEngine)
					{
						if (APlayerController* FirstLocalPC = GEngine->GetFirstLocalPlayerController(World); IsValid(FirstLocalPC))
						{
							if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(FirstLocalPC->PlayerCameraManager); IsValid(PCM))
							{
								return PCM;
							}
						}
					}
					if (APlayerController* PC = World->GetFirstPlayerController(); IsValid(PC))
					{
						if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager); IsValid(PCM))
						{
							return PCM;
						}
					}
				}
				// Viewport is bound to a specific world: do not fall back across worlds to another PIE client's PCM.
				return nullptr;
			}
		}

		if (!GEngine)
		{
			return nullptr;
		}

		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			UWorld* World = Ctx.World();
			if (!World || World->bIsTearingDown)
			{
				continue;
			}
			if (Ctx.WorldType != EWorldType::PIE && Ctx.WorldType != EWorldType::Game)
			{
				continue;
			}
			if (APlayerController* PC = World->GetFirstPlayerController(); IsValid(PC))
			{
				if (auto* PCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager); IsValid(PCM))
				{
					return PCM;
				}
			}
		}
		return nullptr;
	}

	// =====================================================================
	// Per-viewport SLeafWidget overlay (zero child widgets, direct OnPaint)
	// =====================================================================
	class SComposableCameraDebugOverlay final : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SComposableCameraDebugOverlay)
		{
			_Visibility = EVisibility::HitTestInvisible;
		}
			SLATE_ARGUMENT(UGameViewportClient*, GameViewportClient)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			WeakGVC = InArgs._GameViewportClient;
			SetCanTick(false);
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D::ZeroVector;
		}

		virtual int32 OnPaint(
			const FPaintArgs& Args,
			const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements,
			int32 LayerId,
			const FWidgetStyle& InWidgetStyle,
			bool bParentEnabled) const override
		{
			const bool bDrawMain = CVarPanelEnabled.GetValueOnGameThread() != 0;
			const bool bDrawHistory = CVarPoseHistoryEnabled.GetValueOnGameThread() != 0;
			if ((!bDrawMain && !bDrawHistory) || !FSlateApplication::IsInitialized())
			{
				return LayerId;
			}

			FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer();
			if (!Renderer)
			{
				return LayerId;
			}

			// Normalize away SGameLayerManager's UMG SDPIScaler so small docked PIE viewports
			// render at crisp 1:1 monitor DPI instead of shrinking text via UUserInterfaceSettings.
			const SWindow* PaintWindow = OutDrawElements.GetPaintWindow();
			const float WindowDPIScale = PaintWindow
				? PaintWindow->GetDPIScaleFactor()
				: 1.0f;
			const float InvUMGScale = FMath::Clamp(
				WindowDPIScale / FMath::Max(0.05f, AllottedGeometry.Scale),
				0.25f,
				4.0f);
			const FVector2D ViewSize = AllottedGeometry.GetLocalSize() / InvUMGScale;
			if (ViewSize.X < 80.f || ViewSize.Y < 60.f)
			{
				return LayerId;
			}
			const FGeometry LogicalGeom = AllottedGeometry.MakeChild(
				ViewSize,
				FSlateLayoutTransform(InvUMGScale));

			const UGameViewportClient* GVC = WeakGVC.Get();
			AComposableCameraPlayerCameraManager* PCM = ResolvePCMForViewport(GVC);
			const float TopMargin = ResolveTopSafeMargin();

			FPanelPaintCtx Ctx{
				LogicalGeom,
				OutDrawElements,
				Renderer->GetFontMeasureService().Get(),
				FCoreStyle::GetDefaultFontStyle("Regular", 8),
				FCoreStyle::GetDefaultFontStyle("Bold", 8),
				FCoreStyle::GetDefaultFontStyle("Mono", 8),
				LayerId,
				CVarPanelBlur.GetValueOnGameThread()
			};

			if (!PCM)
			{
				UWorld* OwningWorld = GVC ? GVC->GetWorld() : nullptr;
				if (bDrawMain && OwningWorld && !OwningWorld->bIsTearingDown
					&& (OwningWorld->WorldType == EWorldType::PIE || OwningWorld->WorldType == EWorldType::Game))
				{
					const FString ErrMsg = TEXT("CCS.Debug.Panel: no AComposableCameraPlayerCameraManager in active world.");
					const float ErrW = FMath::Min(ViewSize.X - KOuterMargin * 2.f, MeasureTextWidth(Ctx, ErrMsg, Ctx.SansFont) + KCardPadX * 2.f + 16.f);
					const FVector2D ErrPos(KOuterMargin, TopMargin);
					const FVector2D ErrSize(FMath::Max(120.f, ErrW), KCardPadY * 2.f + KRowH);
					const int32 ContentLayer = DrawGlassIsland(Ctx, ErrPos, ErrSize);
					DrawErrorWell(Ctx, ContentLayer, ErrPos + FVector2D(3.f, 3.f), ErrSize - FVector2D(6.f, 6.f));
					DrawDot(Ctx, ContentLayer + 1, FVector2D(ErrPos.X + KCardPadX + 3.f, ErrPos.Y + ErrSize.Y * 0.5f), 3.f, CAccentError, false);
					DrawTextClipped(Ctx, ContentLayer + 1, ErrMsg, Ctx.SansFont,
						ErrPos.X + KCardPadX + 12.f, ErrPos.Y + KCardPadY, ErrPos.X + ErrSize.X - KCardPadX, CTextPrimary);
					return ContentLayer + 2;
				}
				return LayerId;
			}

			int32 MaxLayer = LayerId;
			float RightHistoryLeftEdge = ViewSize.X - KOuterMargin;

			if (bDrawHistory)
			{
				MaxLayer = FMath::Max(MaxLayer, PaintPoseHistoryCard(Ctx, PCM, ViewSize, TopMargin, RightHistoryLeftEdge));
			}
			if (bDrawMain)
			{
				MaxLayer = FMath::Max(MaxLayer, PaintMainIslands(Ctx, PCM, ViewSize, TopMargin, RightHistoryLeftEdge));
			}

			return MaxLayer;
		}

	private:
		enum class EIslandKind : uint8
		{
			Pose,
			Stack,
			RunningCamera,
			Modifiers,
			Overlays,
			Legend
		};

		struct FIslandEntry
		{
			EIslandKind Kind = EIslandKind::Pose;
			float Height = 0.f;
		};

		struct FPlacedIsland
		{
			EIslandKind Kind = EIslandKind::Pose;
			FVector2D Pos = FVector2D::ZeroVector;
			float Height = 0.f;
			float ClipHeight = 0.f;
		};

		int32 PaintMainIslands(
			const FPanelPaintCtx& Ctx,
			const AComposableCameraPlayerCameraManager* PCM,
			const FVector2D& ViewSize,
			float TopMargin,
			float RightLimitX) const
		{
			static FPoseIslandSnapshot ScratchPose;
			static FComposableCameraContextStackSnapshot ScratchStack;
			static FRunningCameraIslandSnapshot ScratchCamera;
			static FModifiersIslandSnapshot ScratchModifiers;
			static FOverlaysIslandSnapshot ScratchOverlays;
			static TArray<FLegendSwatchRow> ScratchLegend;

			// 1. Capture frame snapshots into reusable buffers
			BuildPoseIsland(PCM, ScratchPose);

			ScratchStack.Contexts.Reset();
			ScratchStack.LiveStackDepth = 0;
			ScratchStack.PendingDestroyCount = 0;
			if (const UComposableCameraContextStack* Stack = PCM->GetContextStack())
			{
				Stack->BuildDebugSnapshot(ScratchStack);
			}

			BuildRunningCameraIsland(PCM, ScratchCamera);
			BuildModifiersIsland(PCM, ScratchModifiers);
			BuildOverlaysIsland(
				PCM,
				CVarPanelPatches.GetValueOnGameThread() != 0,
				CVarPanelWarnings.GetValueOnGameThread() != 0,
				ScratchOverlays);

			ScratchLegend.Reset();
			if (CVarPanelLegend.GetValueOnGameThread() != 0)
			{
				BuildLegendSwatches(PCM, ScratchStack, ScratchLegend);
			}

			const float DesiredW = FMath::Clamp(CVarPanelWidth.GetValueOnGameThread(), 0.15f, 0.60f) * ViewSize.X;
			const float ColumnW = FMath::Clamp(DesiredW, FMath::Min(310.f, ViewSize.X - 2.f * KOuterMargin), ViewSize.X - 2.f * KOuterMargin);

			TArray<FIslandEntry, TInlineAllocator<6>> Islands;
			Islands.Add({ EIslandKind::Pose, ComputePoseIslandHeight(ScratchPose) });
			Islands.Add({ EIslandKind::Stack, ComputeStackIslandHeight(ScratchStack) });
			Islands.Add({ EIslandKind::RunningCamera, ComputeRunningCameraIslandHeight(ScratchCamera) });
			if (!ScratchModifiers.IsEmpty())
			{
				Islands.Add({ EIslandKind::Modifiers, ComputeModifiersIslandHeight(ScratchModifiers) });
			}
			if (!ScratchOverlays.IsEmpty())
			{
				Islands.Add({ EIslandKind::Overlays, ComputeOverlaysIslandHeight(ScratchOverlays) });
			}
			const float LegendH = ComputeLegendIslandHeight(ScratchLegend, ColumnW, Ctx);
			if (LegendH > 0.f)
			{
				Islands.Add({ EIslandKind::Legend, LegendH });
			}

			// 2. Pack islands into Column 0, auto-overflowing to Column 1 if vertical height is tight,
			//    and falling back to CVarPanelPage pagination only if all allowed columns fill up.
			const float MaxBottomY = ViewSize.Y - KOuterMargin;
			const bool bCanUseSecondCol = (KOuterMargin + ColumnW * 2.f + KColumnGap) <= (RightLimitX - KColumnGap);
			const int32 MaxColsPerPage = bCanUseSecondCol ? 2 : 1;

			struct FPageSlice
			{
				TArray<FPlacedIsland, TInlineAllocator<6>> Placed;
			};
			TArray<FPageSlice, TInlineAllocator<4>> Pages;
			Pages.AddDefaulted();

			int32 CurCol = 0;
			float CurY = TopMargin;

			for (const FIslandEntry& Isl : Islands)
			{
				const bool bColHasItems = (CurY > TopMargin + 0.5f);
				if (bColHasItems && (CurY + Isl.Height > MaxBottomY))
				{
					++CurCol;
					CurY = TopMargin;
					if (CurCol >= MaxColsPerPage)
					{
						Pages.AddDefaulted();
						CurCol = 0;
					}
				}

				const float ColX = KOuterMargin + CurCol * (ColumnW + KColumnGap);
				const float AvailH = FMath::Max(32.f, MaxBottomY - CurY);
				Pages.Last().Placed.Add({
					Isl.Kind,
					FVector2D(ColX, CurY),
					Isl.Height,
					FMath::Min(Isl.Height, AvailH)
				});

				CurY += FMath::Min(Isl.Height, AvailH) + KIslandGap;
			}

			const int32 SelectedPage = FMath::Clamp(CVarPanelPage.GetValueOnGameThread(), 0, Pages.Num() - 1);
			const FPageSlice& ActivePage = Pages[SelectedPage];

			// 3. Paint active page islands
			int32 OutLayer = Ctx.BaseLayer;
			for (const FPlacedIsland& Item : ActivePage.Placed)
			{
				const bool bNeedsClip = Item.Height > Item.ClipHeight + 0.5f;
				if (bNeedsClip)
				{
					const FGeometry ClipGeom = Ctx.Geom.MakeChild(
						FVector2D(ColumnW, Item.ClipHeight),
						FSlateLayoutTransform(Item.Pos));
					Ctx.OutElements.PushClip(FSlateClippingZone(ClipGeom));
				}

				switch (Item.Kind)
				{
				case EIslandKind::Pose:
					PaintPoseIsland(Ctx, ScratchPose, Item.Pos, ColumnW);
					break;
				case EIslandKind::Stack:
					PaintStackIsland(Ctx, ScratchStack, Item.Pos, ColumnW);
					break;
				case EIslandKind::RunningCamera:
					PaintRunningCameraIsland(Ctx, ScratchCamera, Item.Pos, ColumnW);
					break;
				case EIslandKind::Modifiers:
					PaintModifiersIsland(Ctx, ScratchModifiers, Item.Pos, ColumnW);
					break;
				case EIslandKind::Overlays:
					PaintOverlaysIsland(Ctx, ScratchOverlays, Item.Pos, ColumnW);
					break;
				case EIslandKind::Legend:
					PaintLegendIsland(Ctx, ScratchLegend, Item.Pos, ColumnW);
					break;
				}

				if (bNeedsClip)
				{
					Ctx.OutElements.PopClip();
				}
				OutLayer = FMath::Max(OutLayer, Ctx.BaseLayer + 6);
			}

			// Optional compact page badge if ultra-short viewport required >1 page
			if (Pages.Num() > 1)
			{
				const FString PageStr = FString::Printf(TEXT("Page %d/%d · CCS.Debug.Panel.Page"), SelectedPage + 1, Pages.Num());
				const float PillW = MeasureTextWidth(Ctx, PageStr, Ctx.MonoFont) + 16.f;
				const FVector2D PillPos(KOuterMargin, ViewSize.Y - KOuterMargin - 18.f);
				const int32 PillLayer = DrawGlassIsland(Ctx, PillPos, FVector2D(PillW, 18.f));
				DrawTextClipped(Ctx, PillLayer, PageStr, Ctx.MonoFont,
					PillPos.X + 8.f, PillPos.Y + 1.5f, PillPos.X + PillW - 6.f, CAccentBlendText);
				OutLayer = FMath::Max(OutLayer, PillLayer + 1);
			}

			return OutLayer;
		}

		int32 PaintPoseHistoryCard(
			const FPanelPaintCtx& Ctx,
			const AComposableCameraPlayerCameraManager* PCM,
			const FVector2D& ViewSize,
			float TopMargin,
			float& OutLeftEdgeX) const
		{
			static TArray<FComposableCameraPoseHistoryEntry> ScratchHistory;
			static TArray<FVector2f> ScratchSparkPts;

			ScratchHistory.Reset();
			PCM->GetPoseHistory(ScratchHistory);

			constexpr int32 KNumRows = 6;
			constexpr float KSparkRowH = 16.f;
			constexpr float KGroupGap = 5.f;

			const float DesiredW = FMath::Clamp(CVarPoseHistoryWidth.GetValueOnGameThread(), 0.15f, 0.50f) * ViewSize.X;
			const float CardW = FMath::Clamp(DesiredW, FMath::Min(270.f, ViewSize.X - 2.f * KOuterMargin), ViewSize.X - 2.f * KOuterMargin);
			const float CardH = KCardPadY * 2.f + KHeaderH + KNumRows * KSparkRowH + KGroupGap;
			const FVector2D CardPos(ViewSize.X - CardW - KOuterMargin, TopMargin);
			OutLeftEdgeX = CardPos.X;

			const int32 Layer = DrawGlassIsland(Ctx, CardPos, FVector2D(CardW, CardH));

			const float InnerLeft = CardPos.X + KCardPadX;
			const float InnerRight = CardPos.X + CardW - KCardPadX;
			const float PlotLeft = InnerLeft + 16.f;
			const float PlotRight = InnerRight - 54.f;
			const float PlotW = FMath::Max(12.f, PlotRight - PlotLeft);
			const float RowsTopY = CardPos.Y + KCardPadY + KHeaderH;

			// Mouse scrub resolution directly in logical Slate space (never overlaps right-side numbers!)
			int32 HoverIdx = INDEX_NONE;
			if (ScratchHistory.Num() >= 2)
			{
				const FVector2D LocalMouse = Ctx.Geom.AbsoluteToLocal(FSlateApplication::Get().GetCursorPos());
				const float RowsBottomY = RowsTopY + KNumRows * KSparkRowH + KGroupGap;
				if (LocalMouse.X >= PlotLeft && LocalMouse.X <= PlotRight
					&& LocalMouse.Y >= RowsTopY && LocalMouse.Y <= RowsBottomY)
				{
					const float NormX = (LocalMouse.X - PlotLeft) / PlotW;
					HoverIdx = FMath::Clamp(
						FMath::RoundToInt(NormX * static_cast<float>(ScratchHistory.Num() - 1)),
						0,
						ScratchHistory.Num() - 1);
				}
			}

			// Header: left title + right inline scrub readout (or window span / [FROZEN])
			const bool bFrozen = AComposableCameraPlayerCameraManager::IsPoseHistoryFrozen();
			FString HeaderRight;
			FLinearColor HeaderRightColor = CTextDim;
			if (HoverIdx != INDEX_NONE)
			{
				const FComposableCameraPoseHistoryEntry& Hovered = ScratchHistory[HoverIdx];
				const float Ago = FMath::Max(0.f, ScratchHistory.Last().GameTime - Hovered.GameTime);
				HeaderRight = FString::Printf(TEXT("-%.2fs · %.0f° · %s"),
					Ago, Hovered.FOVDegrees, *Hovered.ContextName.ToString());
				HeaderRightColor = CAccentBlendText;
			}
			else
			{
				if (ScratchHistory.Num() >= 2)
				{
					const float Span = ScratchHistory.Last().GameTime - ScratchHistory[0].GameTime;
					HeaderRight = FString::Printf(TEXT("%.1fs · %df"), Span, ScratchHistory.Num());
				}
				else
				{
					HeaderRight = TEXT("warming");
				}
				if (bFrozen)
				{
					HeaderRight += TEXT(" · FROZEN");
					HeaderRightColor = CAccentBlendText;
				}
			}

			const float HeaderRightStart = DrawTextRightAligned(Ctx, Layer, HeaderRight, Ctx.MonoFont,
				InnerLeft + 84.f, InnerRight, CardPos.Y + KCardPadY, HeaderRightColor);
			DrawTextClipped(Ctx, Layer, TEXT("Pose History"), Ctx.SansBoldFont,
				InnerLeft, CardPos.Y + KCardPadY, HeaderRightStart - 6.f, bFrozen ? CAccentBlendText : CTextMuted);

			struct FHistoryRowSpec
			{
				const TCHAR* AxisLabel;
				FLinearColor StrokeColor;
				double (*Extract)(const FComposableCameraPoseHistoryEntry&);
				bool bIsAngle;
			};

			static const FHistoryRowSpec Specs[KNumRows] = {
				{ TEXT("X"), CAccentSkyText,  [](const FComposableCameraPoseHistoryEntry& E) { return E.Position.X; },     false },
				{ TEXT("Y"), CAccentSkyText,  [](const FComposableCameraPoseHistoryEntry& E) { return E.Position.Y; },     false },
				{ TEXT("Z"), CAccentSkyText,  [](const FComposableCameraPoseHistoryEntry& E) { return E.Position.Z; },     false },
				{ TEXT("P"), CAccentLiveText, [](const FComposableCameraPoseHistoryEntry& E) { return E.Rotation.Pitch; }, true  },
				{ TEXT("Y"), CAccentLiveText, [](const FComposableCameraPoseHistoryEntry& E) { return E.Rotation.Yaw; },   true  },
				{ TEXT("R"), CAccentLiveText, [](const FComposableCameraPoseHistoryEntry& E) { return E.Rotation.Roll; },  true  }
			};

			const FPaintGeometry RootPaintGeom = Ctx.Geom.ToPaintGeometry();
			const int32 N = ScratchHistory.Num();

			for (int32 Row = 0; Row < KNumRows; ++Row)
			{
				if (Row == 3)
				{
					const float DivY = RowsTopY + 3 * KSparkRowH + 2.f;
					DrawRect(Ctx, Layer, FVector2D(InnerLeft, DivY), FVector2D(InnerRight - InnerLeft, 1.f), CDivider);
				}

				const float RowY = RowsTopY + Row * KSparkRowH + (Row >= 3 ? KGroupGap : 0.f);
				const float PlotTop = RowY + 2.5f;
				const float PlotBot = RowY + KSparkRowH - 2.5f;
				const float PlotH = FMath::Max(4.f, PlotBot - PlotTop);
				const FHistoryRowSpec& Spec = Specs[Row];

				DrawTextClipped(Ctx, Layer, Spec.AxisLabel, Ctx.MonoFont, InnerLeft, RowY, PlotLeft - 2.f, CTextMuted);

				if (N >= 2)
				{
					double MinV = DBL_MAX;
					double MaxV = -DBL_MAX;
					for (const FComposableCameraPoseHistoryEntry& E : ScratchHistory)
					{
						const double V = Spec.Extract(E);
						MinV = FMath::Min(MinV, V);
						MaxV = FMath::Max(MaxV, V);
					}
					double Range = MaxV - MinV;
					const bool bFlat = Range < 0.05;
					if (Range < 1e-5)
					{
						Range = 1.0;
						MinV -= 0.5;
					}

					// Context-switch vertical ticks
					for (int32 i = 1; i < N; ++i)
					{
						if (ScratchHistory[i].ContextName != ScratchHistory[i - 1].ContextName)
						{
							const float SwitchX = PlotLeft + (static_cast<float>(i) / static_cast<float>(N - 1)) * PlotW;
							DrawRect(Ctx, Layer, FVector2D(SwitchX, PlotTop), FVector2D(1.f, PlotH), FLinearColor(1.f, 1.f, 1.f, 0.22f));
						}
					}

					// Antialiased sparkline polyline
					ScratchSparkPts.Reset();
					ScratchSparkPts.Reserve(N);
					for (int32 i = 0; i < N; ++i)
					{
						const float X = PlotLeft + (static_cast<float>(i) / static_cast<float>(N - 1)) * PlotW;
						const float NormY = static_cast<float>((Spec.Extract(ScratchHistory[i]) - MinV) / Range);
						const float Y = PlotBot - NormY * PlotH;
						ScratchSparkPts.Emplace(X, Y);
					}

					FSlateDrawElement::MakeLines(
						Ctx.OutElements,
						Layer + 1,
						RootPaintGeom,
						ScratchSparkPts,
						ESlateDrawEffect::None,
						bFlat ? CTextDim : Spec.StrokeColor,
						true,
						1.4f);

					if (HoverIdx != INDEX_NONE)
					{
						const FVector2f HoveredPt = ScratchSparkPts[HoverIdx];
						DrawRect(Ctx, Layer + 2, FVector2D(HoveredPt.X, PlotTop), FVector2D(1.f, PlotH),
							CAccentBlend.CopyWithNewOpacity(0.70f));
						DrawDot(Ctx, Layer + 3, FVector2D(HoveredPt.X, HoveredPt.Y), 2.3f, CAccentBlend, false);
					}

					const FComposableCameraPoseHistoryEntry& ReadoutEntry =
						(HoverIdx != INDEX_NONE) ? ScratchHistory[HoverIdx] : ScratchHistory.Last();
					const double DisplayVal = Spec.Extract(ReadoutEntry);
					const FString ValStr = Spec.bIsAngle
						? FString::Printf(TEXT("%+.1f°"), DisplayVal)
						: FString::Printf(TEXT("%.0f"), DisplayVal);
					DrawTextRightAligned(Ctx, Layer + 1, ValStr, Ctx.MonoFont,
						PlotRight + 4.f, InnerRight, RowY,
						(HoverIdx != INDEX_NONE) ? CAccentBlendText : CTextPrimary);
				}
			}

			return Layer + 4;
		}

		TWeakObjectPtr<UGameViewportClient> WeakGVC;
	};

	// =====================================================================
	// Viewport overlay lifecycle manager (zero widgets mounted when off)
	// =====================================================================
	struct FMountedOverlayEntry
	{
		TWeakObjectPtr<UGameViewportClient> ViewportClient;
		TSharedPtr<SComposableCameraDebugOverlay> Widget;
	};

	TArray<FMountedOverlayEntry> GMountedOverlays;
	FTSTicker::FDelegateHandle GOverlaySyncTickerHandle;

	void UnmountAllOverlays()
	{
		if (FSlateApplication::IsInitialized() && !IsEngineExitRequested())
		{
			for (FMountedOverlayEntry& Entry : GMountedOverlays)
			{
				if (UGameViewportClient* GVC = Entry.ViewportClient.Get())
				{
					if (Entry.Widget.IsValid())
					{
						GVC->RemoveViewportWidgetContent(Entry.Widget.ToSharedRef());
					}
				}
			}
		}
		GMountedOverlays.Empty();
	}

	bool TickSyncDebugOverlays(float /*DeltaTime*/)
	{
		const bool bWantAny =
			CVarPanelEnabled.GetValueOnGameThread() != 0 ||
			CVarPoseHistoryEnabled.GetValueOnGameThread() != 0;

		if (!bWantAny)
		{
			if (!GMountedOverlays.IsEmpty())
			{
				UnmountAllOverlays();
			}
			return true;
		}

		if (!GEngine || !FSlateApplication::IsInitialized() || IsEngineExitRequested())
		{
			return true;
		}

		// Sweep stale or detached viewports (e.g. after PIE stop / DetachViewportClient)
		for (int32 i = GMountedOverlays.Num() - 1; i >= 0; --i)
		{
			UGameViewportClient* GVC = GMountedOverlays[i].ViewportClient.Get();
			const TSharedPtr<SComposableCameraDebugOverlay>& Widget = GMountedOverlays[i].Widget;
			const UWorld* World = GVC ? GVC->GetWorld() : nullptr;
			const bool bStillValid = IsValid(GVC)
				&& GVC->GetWindow().IsValid()
				&& World && !World->bIsTearingDown
				&& Widget.IsValid()
				&& Widget->GetParentWidget().IsValid();

			if (!bStillValid)
			{
				if (IsValid(GVC) && Widget.IsValid())
				{
					GVC->RemoveViewportWidgetContent(Widget.ToSharedRef());
				}
				GMountedOverlays.RemoveAtSwap(i);
			}
		}

		// Attach overlay to any active PIE / Game viewport not yet tracked
		for (const FWorldContext& Ctx : GEngine->GetWorldContexts())
		{
			if (Ctx.WorldType != EWorldType::PIE && Ctx.WorldType != EWorldType::Game)
			{
				continue;
			}
			UWorld* World = Ctx.World();
			UGameViewportClient* GVC = Ctx.GameViewport;
			if (!World || World->bIsTearingDown || !IsValid(GVC) || !GVC->GetWindow().IsValid())
			{
				continue;
			}

			const bool bAlreadyMounted = GMountedOverlays.ContainsByPredicate(
				[GVC](const FMountedOverlayEntry& Entry) { return Entry.ViewportClient.Get() == GVC; });
			if (bAlreadyMounted)
			{
				continue;
			}

			TSharedRef<SComposableCameraDebugOverlay> NewOverlay =
				SNew(SComposableCameraDebugOverlay)
				.GameViewportClient(GVC);
			GVC->AddViewportWidgetContent(NewOverlay, /*ZOrder=*/1000);
			GMountedOverlays.Add({ GVC, NewOverlay });
		}

		return true;
	}
} // anonymous namespace

void FComposableCameraDebugPanel::Initialize()
{
	if (!GOverlaySyncTickerHandle.IsValid())
	{
		GOverlaySyncTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateStatic(&TickSyncDebugOverlays));
	}
}

void FComposableCameraDebugPanel::Shutdown()
{
	if (GOverlaySyncTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(GOverlaySyncTickerHandle);
		GOverlaySyncTickerHandle.Reset();
	}
	UnmountAllOverlays();
}

#else // UE_BUILD_SHIPPING

void FComposableCameraDebugPanel::Initialize() {}
void FComposableCameraDebugPanel::Shutdown() {}

#endif // !UE_BUILD_SHIPPING
