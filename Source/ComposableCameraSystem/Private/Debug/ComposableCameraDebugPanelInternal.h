// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"

#if !UE_BUILD_SHIPPING

#include "Actions/ComposableCameraActionBase.h"
#include "Core/ComposableCameraContextStack.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "Patches/ComposableCameraPatchTypes.h"

class AComposableCameraPlayerCameraManager;
class UCanvas;
class UFont;

namespace ComposableCameraDebugPanelPrivate
{
	// ---- Visual constants ---------------------------------------------
	inline const FLinearColor CPanelBG      (0.03f, 0.03f, 0.05f, 0.55f);
	inline const FLinearColor CTitleBG      (0.28f, 0.22f, 0.42f, 0.70f);
	inline const FLinearColor CBorder       (0.45f, 0.35f, 0.70f, 0.80f);
	inline const FLinearColor CTitle        (0.98f, 0.88f, 1.00f, 1.00f);
	inline const FLinearColor CLabel        (0.55f, 0.85f, 0.95f, 1.00f);
	inline const FLinearColor CValue        (1.00f, 0.85f, 0.35f, 1.00f);
	inline const FLinearColor CNeutral      (0.90f, 0.90f, 0.90f, 1.00f);
	inline const FLinearColor CLeaf         (0.55f, 0.95f, 0.55f, 1.00f);
	inline const FLinearColor CTransition   (1.00f, 0.85f, 0.35f, 1.00f);
	inline const FLinearColor CRefLeaf      (1.00f, 0.65f, 0.25f, 1.00f);
	inline const FLinearColor CDestroyed    (0.75f, 0.35f, 0.35f, 1.00f);
	inline const FLinearColor CActiveMarker (0.40f, 1.00f, 1.00f, 1.00f);

	inline constexpr float KMargin         = 8.f;
	inline constexpr float KPadding        = 5.f;
	inline constexpr float KTitleBarH      = 17.f;
	inline constexpr float KInterRegionGap = 3.f;
	inline constexpr float KLineH          = 12.f;

	// ---- Primitive drawing helpers ------------------------------------
	void DrawFilledRect(UCanvas* Canvas, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color);
	void DrawBorder(UCanvas* Canvas, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color, float Thickness = 1.f);
	float MeasureTextWidth(UCanvas* Canvas, UFont* Font, const FString& Text);
	float DrawTextLineClipped(UCanvas* Canvas, UFont* Font, const FString& InText,
		float X, float Y, float MaxX, const FLinearColor& Color);

	// ---- Shared region data types -------------------------------------
	struct FPanelCtx
	{
		UCanvas* Canvas                                 = nullptr;
		const AComposableCameraPlayerCameraManager* PCM = nullptr;
		UFont* HeaderFont                               = nullptr;
		UFont* BodyFont                                 = nullptr;
	};

	struct FPanelLine
	{
		FString      Label;
		FString      Value;
		FLinearColor Color;

		FPanelLine(FString InText, const FLinearColor& InColor)
			: Label(), Value(MoveTemp(InText)), Color(InColor)
		{}

		FPanelLine(FString InLabel, FString InValue, const FLinearColor& InColor)
			: Label(MoveTemp(InLabel)), Value(MoveTemp(InValue)), Color(InColor)
		{}
	};

	struct FPoseGroup
	{
		FString            Header;
		TArray<FPanelLine> Lines;
	};

	struct FActionDebugEntrySnapshot
	{
		EComposableCameraActionExecutionType ExecutionType =
			EComposableCameraActionExecutionType::PreCameraTick;
		FString Identity;
		FString Expiration;
		FString StableKey;
		bool bMissingTarget = false;
	};

	struct FActionDebugSnapshot
	{
		TArray<FActionDebugEntrySnapshot> Entries;
	};

	enum class EModifierDebugEntryStatus : uint8
	{
		Active,
		Partial,
		Unsupported,
		Shadowed,
		Filtered,
		NoTargetNode,
		Destroyed
	};

	struct FModifierDebugEntrySnapshot
	{
		EModifierDebugEntryStatus Status = EModifierDebugEntryStatus::Destroyed;
		EComposableCameraModifierApplyMode ApplyMode =
			EComposableCameraModifierApplyMode::ReactivateCamera;
		FString AssetName;
		FString ScopeSummary;
		FString BlendSummary;
		int32 Priority = 0;
	};

	struct FModifierDebugGroupSnapshot
	{
		FString TargetNodeClassPath;
		FString TargetNodeName;
		bool bTargetNodePresent = false;
		TArray<FModifierDebugEntrySnapshot> Entries;
		TArray<FComposableCameraModifierPropertyDebugSnapshot> RuntimeProperties;
	};

	struct FModifierDebugSnapshot
	{
		bool bHasManager = false;
		FString CameraTags;
		FString LastDecision;
		int32 ActiveCount = 0;
		int32 RegisteredCount = 0;
		TArray<FModifierDebugGroupSnapshot> Groups;
	};

	struct FRegionLines
	{
		FString Title;
		TArray<FPanelLine> Lines;

		bool  bIsStackAndTree = false;
		float StackBodyHeight = 0.f;

		bool  bIsLegend        = false;
		float LegendBodyHeight = 0.f;

		bool  bIsPose            = false;
		TArray<FPoseGroup> PoseGroups;
		float PoseBodyHeight     = 0.f;
		int32 PoseLeftGroupCount = 0;

		bool bIsActions = false;
		FActionDebugSnapshot ActionSnapshot;
		float ActionsBodyHeight = 0.f;

		bool  bIsPatches = false;
		TArray<FComposableCameraPatchSnapshot> PatchSnapshots;
		float PatchesBodyHeight = 0.f;

		bool bIsModifiers = false;
		FModifierDebugSnapshot ModifierSnapshot;
		float ModifiersBodyHeight = 0.f;
	};

	// ---- Stack / Pose / RunningCamera / Warnings / Legend -------------
	void BuildPoseGroups(const FPanelCtx& Ctx, FRegionLines& Out);
	void DrawPoseStructured(const FPanelCtx& Ctx, const FRegionLines& R, const FVector2D& BodyPos, const FVector2D& BodySize);
	float ComputeStackBodyHeight(const FComposableCameraContextStackSnapshot& Snapshot);
	void DrawStackAndTreeStructured(const FPanelCtx& Ctx, const FComposableCameraContextStackSnapshot& Snapshot,
		const FVector2D& BodyPos, const FVector2D& BodySize);
	void BuildRunningCameraLines(const FPanelCtx& Ctx, FRegionLines& Out);
	bool BuildWarningsLines(FRegionLines& Out);
	void BuildLegendRows(const FPanelCtx& Ctx, const FComposableCameraContextStackSnapshot& StackSnapshot,
		TArray<TPair<FString, FLinearColor>>& OutTransitionRows,
		TArray<TPair<FString, FLinearColor>>& OutNodeRows);
	float ComputeLegendBodyHeight(const TArray<TPair<FString, FLinearColor>>& TransRows,
		const TArray<TPair<FString, FLinearColor>>& NodeRows);
	void DrawLegendStructured(const FPanelCtx& Ctx,
		const TArray<TPair<FString, FLinearColor>>& TransRows,
		const TArray<TPair<FString, FLinearColor>>& NodeRows,
		const FVector2D& BodyPos, const FVector2D& BodySize);

	// ---- Inspectors: Actions / Modifiers / Patches --------------------
	void BuildActionsLines(const FPanelCtx& Ctx, FRegionLines& Out);
	void DrawActionsStructured(const FPanelCtx& Ctx, const FActionDebugSnapshot& Snapshot,
		const FVector2D& BodyPos, const FVector2D& BodySize);
	void BuildModifiersLines(const FPanelCtx& Ctx, FRegionLines& Out);
	void DrawModifiersStructured(const FPanelCtx& Ctx, const FModifierDebugSnapshot& Snapshot,
		const FVector2D& BodyPos, const FVector2D& BodySize);
	void BuildPatchesLines(const FPanelCtx& Ctx, FRegionLines& Out);
	void DrawPatchesStructured(const FPanelCtx& Ctx, const TArray<FComposableCameraPatchSnapshot>& Snap,
		const FVector2D& BodyPos, const FVector2D& BodySize);
}

#endif // !UE_BUILD_SHIPPING
