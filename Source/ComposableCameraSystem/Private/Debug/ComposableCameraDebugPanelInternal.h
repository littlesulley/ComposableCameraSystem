// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING

#include "Actions/ComposableCameraActionBase.h"
#include "Containers/ArrayView.h"
#include "Core/ComposableCameraContextStack.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Fonts/SlateFontInfo.h"
#include "Layout/Geometry.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "Patches/ComposableCameraPatchTypes.h"

class AComposableCameraPlayerCameraManager;
class FSlateFontMeasure;
class FSlateWindowElementList;
class UClass;

namespace ComposableCameraDebugPanelPrivate
{
	// ---- Frosted-glass visual tokens (sRGB-accurate for Slate PackVertexColor) ----
	inline const FLinearColor CTextPrimary     = FLinearColor::FromSRGBColor(FColor(245, 248, 252, 245));
	inline const FLinearColor CTextSecondary   = FLinearColor::FromSRGBColor(FColor(214, 224, 238, 218));
	inline const FLinearColor CTextMuted       = FLinearColor::FromSRGBColor(FColor(165, 180, 202, 170));
	inline const FLinearColor CTextDim         = FLinearColor::FromSRGBColor(FColor(148, 163, 184, 118));

	inline const FLinearColor CAccentLive      = FLinearColor::FromSRGBColor(FColor( 52, 211, 153, 255)); // #34d399
	inline const FLinearColor CAccentLiveText  = FLinearColor::FromSRGBColor(FColor(110, 231, 183, 255)); // #6ee7b7
	inline const FLinearColor CAccentBlend     = FLinearColor::FromSRGBColor(FColor(251, 191,  36, 255)); // #fbbf24
	inline const FLinearColor CAccentBlendText = FLinearColor::FromSRGBColor(FColor(253, 230, 138, 255)); // #fde68a
	inline const FLinearColor CAccentSky       = FLinearColor::FromSRGBColor(FColor( 56, 189, 248, 255)); // #38bdf8
	inline const FLinearColor CAccentSkyText   = FLinearColor::FromSRGBColor(FColor(186, 230, 253, 255)); // #bae6fd
	inline const FLinearColor CAccentRef       = FLinearColor::FromSRGBColor(FColor(167, 139, 250, 255)); // #a78bfa
	inline const FLinearColor CAccentRefText   = FLinearColor::FromSRGBColor(FColor(221, 214, 254, 255)); // #ddd6fe
	inline const FLinearColor CAccentError     = FLinearColor::FromSRGBColor(FColor(248, 113, 113, 255)); // #f87171

	inline const FLinearColor CDivider         = FLinearColor::FromSRGBColor(FColor(255, 255, 255,  26));
	inline const FLinearColor CTreeGuide       = FLinearColor::FromSRGBColor(FColor(255, 255, 255,  46));
	inline const FLinearColor CWellFill        = FLinearColor::FromSRGBColor(FColor(255, 255, 255,  18));

	// ---- Compact layout metrics (logical Slate points) ----------------
	inline constexpr float KOuterMargin            = 10.f;
	inline constexpr float KEditorToolbarTopMargin = 42.f;
	inline constexpr float KIslandGap              = 6.f;
	inline constexpr float KColumnGap              = 8.f;
	inline constexpr float KCardPadX               = 10.f;
	inline constexpr float KCardPadY               = 7.f;
	inline constexpr float KRowH                   = 15.f;
	inline constexpr float KHeaderH                = 16.f;
	inline constexpr float KTreeTransitionRowH     = 18.f;
	inline constexpr float KDividerAdvance         = 6.f;
	inline constexpr float KIslandRadius           = 10.f;
	inline constexpr float KInlineCurveW           = 68.f;
	inline constexpr float KInlineCurveH           = 12.f;
	inline constexpr float KInlineBarW             = 48.f;
	inline constexpr float KInlineBarH             = 5.f;

	// ---- Paint context (valid for a single OnPaint pass) --------------
	struct FPanelPaintCtx
	{
		const FGeometry& Geom;
		FSlateWindowElementList& OutElements;
		const FSlateFontMeasure& FontMeasure;
		FSlateFontInfo SansFont;
		FSlateFontInfo SansBoldFont;
		FSlateFontInfo MonoFont;
		int32 BaseLayer = 0;
		bool bEnableBlur = true;
	};

	// ---- Slate post-process blur parameters ---------------------------
	struct FSlateBlurParams
	{
		int32 KernelSize = 19;
		int32 DownsampleAmount = 2;
		float ComputedStrength = 6.0f;
	};

	/**
	 * Computes odd-kernel post-process blur parameters matching SBackgroundBlur::ComputeEffectiveKernelSize.
	 * UE 5.6 AddSlatePostProcessBlurPass (SlatePostProcessor.cpp:342-352) assumes KernelSize is odd and packs
	 * 2 samples per FVector4f up to MAX_BLUR_SAMPLES (63 -> max safe odd KernelSize = 251); any KernelSize % 4 == 0
	 * (such as 36) writes one element past WeightsAndOffsets.Num() on the Render Thread.
	 */
	constexpr FSlateBlurParams ComputeSlateBlurParams(float InStrength)
	{
		constexpr int32 MinKernelSize = 3;
		constexpr int32 MaxSafeOddKernelSize = 251;
		constexpr int32 Downsample2Threshold = 9;
		constexpr int32 Downsample4Threshold = 64;

		float Strength = (InStrength < 0.5f) ? 0.5f : InStrength;
		int32 KernelSize = static_cast<int32>(Strength * 3.0f + 0.5f);
		int32 DownsampleAmount = 0;

		if (KernelSize > Downsample2Threshold)
		{
			DownsampleAmount = (KernelSize >= Downsample4Threshold) ? 4 : 2;
			KernelSize /= DownsampleAmount;
			Strength /= static_cast<float>(DownsampleAmount);
		}

		if ((KernelSize % 2) == 0)
		{
			++KernelSize;
		}
		if (KernelSize < MinKernelSize)
		{
			KernelSize = MinKernelSize;
		}
		if (KernelSize > MaxSafeOddKernelSize)
		{
			KernelSize = MaxSafeOddKernelSize;
		}

		return { KernelSize, DownsampleAmount, Strength };
	}

	// ---- Low-level Slate drawing primitives ---------------------------
	int32 DrawGlassIsland(const FPanelPaintCtx& Ctx, const FVector2D& Pos, const FVector2D& Size);
	void DrawRoundedWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& FillColor);
	void DrawDominantWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size);
	void DrawWarnWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size);
	void DrawErrorWell(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size);
	void DrawPill(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& FillColor);
	void DrawDot(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Center, float Radius, const FLinearColor& Color, bool bGlow = false);
	void DrawRect(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color);
	void DrawProgressBar(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size, float Progress01, const FLinearColor& FillColor);

	float MeasureTextWidth(const FPanelPaintCtx& Ctx, const FString& Text, const FSlateFontInfo& Font);
	void DrawTextClipped(const FPanelPaintCtx& Ctx, int32 Layer, const FString& InText, const FSlateFontInfo& Font,
		float X, float Y, float MaxRightX, const FLinearColor& Color);
	float DrawTextRightAligned(const FPanelPaintCtx& Ctx, int32 Layer, const FString& InText, const FSlateFontInfo& Font,
		float MinLeftX, float RightX, float Y, const FLinearColor& Color);
	void DrawInlineCurveSparkline(const FPanelPaintCtx& Ctx, int32 Layer, const FVector2D& Pos, const FVector2D& Size,
		TConstArrayView<float> Samples, float Progress01, const FLinearColor& AccentColor);

	// ---- Display-name sanitizers --------------------------------------
	FString MakeShortCameraNodeName(const UClass* NodeClass);
	FString MakeShortTransitionLabel(const FString& InLabel);
	FString SanitizeDebugDisplayValue(FString InValue);

	// ---- Island snapshot models ---------------------------------------
	struct FPoseIslandSnapshot
	{
		FVector Position = FVector::ZeroVector;
		FRotator Rotation = FRotator::ZeroRotator;
		float EffectiveFOV = 90.f;
		float FocalLength = 0.f;
		float AspectRatio = 1.778f;
		float OrthoWidth = 0.f;
		bool bOrthographic = false;
		bool bDualFocalMode = false;
		bool bHasPhysical = false;
		bool bFromCineCamera = false;
		FString PhysicalSummary;

		void Reset()
		{
			*this = FPoseIslandSnapshot{};
		}
	};

	struct FCameraPipelineRow
	{
		bool bIsSetVariable = false;
		int32 StepNumber = 0;
		FString Label;
		FString InlineSummary;
		TArray<TPair<FString, FString>> ExtraOutputs;
		FLinearColor DotColor = CTextDim;
	};

	struct FRunningCameraIslandSnapshot
	{
		bool bHasCamera = false;
		FString CameraName;
		FString CameraTags;
		bool bIsTransient = false;
		float RemainingLife = 0.f;
		float TotalLife = 0.f;
		int32 ExecNodeCount = 0;
		int32 DataBlockBytes = 0;
		TArray<FCameraPipelineRow> Rows;
		TArray<TPair<FString, FString>> Parameters;
		TArray<TPair<FString, FString>> Variables;

		void Reset()
		{
			bHasCamera = false;
			CameraName.Reset();
			CameraTags.Reset();
			bIsTransient = false;
			RemainingLife = 0.f;
			TotalLife = 0.f;
			ExecNodeCount = 0;
			DataBlockBytes = 0;
			Rows.Reset();
			Parameters.Reset();
			Variables.Reset();
		}
	};

	struct FActionOverlayRow
	{
		FString PhaseTag;
		FLinearColor PhaseColor = CAccentSky;
		FString Identity;
		FString MetaText;
		float Progress = -1.f;
		bool bMissingTarget = false;
	};

	struct FModifierCandidateRow
	{
		FString StatusTag;
		FLinearColor StatusColor = CAccentLiveText;
		FString Identity;      // AssetName [Scope]
		FString RightMeta;     // P10 · InPlace / P5 · Reactivate
		int32 SortRank = 0;
		int32 Priority = 0;
		bool bIsProblem = false;
		bool bIsSecondary = false;
	};

	struct FModifierPropertyRow
	{
		FString LeftLabel;     // ↳ PropertyName ← WinningModifierAsset
		FString RightSummary;  // ENTER 72% · -220→-150 (or ACTIVE · -150 / REACTIVATE)
		FLinearColor AccentColor = CAccentLive;
		FLinearColor TextColor = CAccentLiveText;
		float Progress = -1.f;
	};

	struct FModifierNodeGroupSnapshot
	{
		FString TargetNodeClassPath;
		FString TargetNodeName;
		bool bTargetNodePresent = false;
		int32 ActiveCount = 0;
		TArray<FModifierCandidateRow> Candidates;
		TArray<FModifierPropertyRow> Properties;
	};

	struct FModifiersIslandSnapshot
	{
		int32 ActiveCount = 0;
		int32 RegisteredCount = 0;
		FString CameraTags;
		FString LastDecision;
		TArray<FModifierNodeGroupSnapshot> Groups;

		bool IsEmpty() const
		{
			return Groups.IsEmpty();
		}

		void Reset()
		{
			ActiveCount = 0;
			RegisteredCount = 0;
			CameraTags.Reset();
			LastDecision.Reset();
			Groups.Reset();
		}
	};

	struct FPatchOverlayRow
	{
		FString PhaseTag;
		FLinearColor PhaseColor = CAccentSky;
		FLinearColor TextColor = CAccentSkyText;
		FString Identity;
		FString RightValue;
		float Progress = 0.f;

		bool bHasDetailRow = false;
		FString DetailLeft;
		FString DetailRight;
		float TimeProgress = -1.f;
	};

	struct FWarningOverlayRow
	{
		FString VerbTag;
		FString Message;
		FString AgeAndCount;
		FLinearColor Color = CAccentBlend;
	};

	struct FOverlaysIslandSnapshot
	{
		TArray<FActionOverlayRow> Actions;
		TArray<FPatchOverlayRow> Patches;
		TArray<FWarningOverlayRow> Warnings;

		bool IsEmpty() const
		{
			return Actions.IsEmpty() && Patches.IsEmpty() && Warnings.IsEmpty();
		}

		void Reset()
		{
			Actions.Reset();
			Patches.Reset();
			Warnings.Reset();
		}
	};

	struct FLegendSwatchRow
	{
		FString Label;
		FLinearColor Color = FLinearColor::White;
	};

	// ---- Pose / Stack / RunningCamera / Legend ------------------------
	void BuildPoseIsland(const AComposableCameraPlayerCameraManager* PCM, FPoseIslandSnapshot& Out);
	float ComputePoseIslandHeight(const FPoseIslandSnapshot& Snap);
	void PaintPoseIsland(const FPanelPaintCtx& Ctx, const FPoseIslandSnapshot& Snap, const FVector2D& Pos, float Width);

	float ComputeStackIslandHeight(const FComposableCameraContextStackSnapshot& Snap);
	void PaintStackIsland(const FPanelPaintCtx& Ctx, const FComposableCameraContextStackSnapshot& Snap, const FVector2D& Pos, float Width);

	void BuildRunningCameraIsland(const AComposableCameraPlayerCameraManager* PCM, FRunningCameraIslandSnapshot& Out);
	float ComputeRunningCameraIslandHeight(const FRunningCameraIslandSnapshot& Snap);
	void PaintRunningCameraIsland(const FPanelPaintCtx& Ctx, const FRunningCameraIslandSnapshot& Snap, const FVector2D& Pos, float Width);

	void BuildLegendSwatches(const AComposableCameraPlayerCameraManager* PCM,
		const FComposableCameraContextStackSnapshot& StackSnap,
		TArray<FLegendSwatchRow>& OutSwatches);
	float ComputeLegendIslandHeight(const TArray<FLegendSwatchRow>& Swatches, float Width, const FPanelPaintCtx& Ctx);
	void PaintLegendIsland(const FPanelPaintCtx& Ctx, const TArray<FLegendSwatchRow>& Swatches, const FVector2D& Pos, float Width);

	// ---- Modifiers (per-target-node grouped) & Overlays ---------------
	void BuildModifiersIsland(const AComposableCameraPlayerCameraManager* PCM, FModifiersIslandSnapshot& Out);
	float ComputeModifiersIslandHeight(const FModifiersIslandSnapshot& Snap);
	void PaintModifiersIsland(const FPanelPaintCtx& Ctx, const FModifiersIslandSnapshot& Snap, const FVector2D& Pos, float Width);

	void BuildOverlaysIsland(const AComposableCameraPlayerCameraManager* PCM,
		bool bWantPatches, bool bWantWarnings, FOverlaysIslandSnapshot& Out);
	float ComputeOverlaysIslandHeight(const FOverlaysIslandSnapshot& Snap);
	void PaintOverlaysIsland(const FPanelPaintCtx& Ctx, const FOverlaysIslandSnapshot& Snap, const FVector2D& Pos, float Width);
}

#endif // !UE_BUILD_SHIPPING
