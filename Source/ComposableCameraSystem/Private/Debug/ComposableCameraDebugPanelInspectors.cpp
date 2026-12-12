// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraModifierManager.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Debug/ComposableCameraLogCapture.h"
#include "HAL/PlatformTime.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Misc/PackageName.h"
#include "UObject/UObjectHash.h"
#include "UObject/UnrealType.h"

using namespace ComposableCameraModifier;

namespace ComposableCameraDebugPanelPrivate
{
	namespace
	{
		constexpr int32 KMaxVisibleWarnings = 4;

		FString MakeShortActionClassName(const UClass* Class)
		{
			if (!Class)
			{
				return TEXT("(NullAction)");
			}
			FString Result = FName::NameToDisplayString(Class->GetName(), false);
			Result.RemoveFromStart(TEXT("Composable Camera "));
			Result.RemoveFromEnd(TEXT(" Action"));
			Result.TrimStartAndEndInline();
			return Result;
		}

		const TCHAR* ActionPhaseLabel(EComposableCameraActionExecutionType Exec)
		{
			switch (Exec)
			{
			case EComposableCameraActionExecutionType::PreCameraTick:  return TEXT("PRE CAM");
			case EComposableCameraActionExecutionType::PreNodeTick:    return TEXT("PRE NODE");
			case EComposableCameraActionExecutionType::PostNodeTick:   return TEXT("POST NODE");
			case EComposableCameraActionExecutionType::PostCameraTick: return TEXT("POST CAM");
			}
			return TEXT("ACTION");
		}

		FLinearColor ActionPhaseAccent(EComposableCameraActionExecutionType Exec)
		{
			switch (Exec)
			{
			case EComposableCameraActionExecutionType::PreCameraTick:  return CAccentSkyText;
			case EComposableCameraActionExecutionType::PreNodeTick:    return CAccentLiveText;
			case EComposableCameraActionExecutionType::PostNodeTick:   return CAccentBlendText;
			case EComposableCameraActionExecutionType::PostCameraTick: return CAccentRefText;
			}
			return CTextSecondary;
		}

		bool DoesModifierTargetExistOnCamera(const UComposableCameraInstance* Camera, const UClass* TargetClass)
		{
			if (!IsValid(Camera) || !TargetClass || !TargetClass->IsChildOf(UComposableCameraCameraNodeBase::StaticClass()))
			{
				return false;
			}
			return Camera->GetEvaluator().HasCameraNodeOfClass(
				TSubclassOf<UComposableCameraCameraNodeBase>(const_cast<UClass*>(TargetClass)));
		}

		const TCHAR* ModifierPropertyPhaseShort(EComposableCameraModifierPropertyPhase Phase)
		{
			switch (Phase)
			{
			case EComposableCameraModifierPropertyPhase::Entering:  return TEXT("ENTER");
			case EComposableCameraModifierPropertyPhase::Replacing: return TEXT("REPLACE");
			case EComposableCameraModifierPropertyPhase::Active:    return TEXT("ACTIVE");
			case EComposableCameraModifierPropertyPhase::Exiting:   return TEXT("EXIT");
			}
			return TEXT("?");
		}

		FString FormatCompactScalar(double Num)
		{
			if (FMath::IsNearlyEqual(Num, FMath::RoundToDouble(Num), 1e-4))
			{
				return FString::Printf(TEXT("%.1f"), Num);
			}
			FString S = FString::Printf(TEXT("%.2f"), Num);
			if (S.EndsWith(TEXT("0")) && !S.EndsWith(TEXT(".0")))
			{
				S.LeftChopInline(1, EAllowShrinking::No);
			}
			return S;
		}

		FString CompactModifierPropertyValue(const FString& InRaw)
		{
			FString Val = SanitizeDebugDisplayValue(InRaw);
			Val.TrimStartAndEndInline();
			if (Val.IsEmpty())
			{
				return Val;
			}

			// Pure scalar literal (e.g. "120.000000" -> "120.0", "0.250000" -> "0.25")
			bool bNumericCharsOnly = true;
			for (TCHAR Ch : Val)
			{
				if (!FChar::IsDigit(Ch) && Ch != TEXT('.') && Ch != TEXT('-') && Ch != TEXT('+') && Ch != TEXT('e') && Ch != TEXT('E'))
				{
					bNumericCharsOnly = false;
					break;
				}
			}
			if (bNumericCharsOnly)
			{
				double Parsed = 0.0;
				if (LexTryParseString(Parsed, *Val))
				{
					return FormatCompactScalar(Parsed);
				}
			}

			// ExportText math structs
			if (Val.StartsWith(TEXT("(")) && Val.EndsWith(TEXT(")")))
			{
				if (Val.StartsWith(TEXT("(X=")))
				{
					if (Val.Contains(TEXT("W=")))
					{
						FVector4 V4;
						if (V4.InitFromString(Val))
						{
							return FString::Printf(TEXT("(%.1f, %.1f, %.1f, %.1f)"), V4.X, V4.Y, V4.Z, V4.W);
						}
					}
					else if (Val.Contains(TEXT("Z=")))
					{
						FVector V3;
						if (V3.InitFromString(Val))
						{
							const double MaxAbs = FMath::Max3(FMath::Abs(V3.X), FMath::Abs(V3.Y), FMath::Abs(V3.Z));
							return MaxAbs >= 100.0
								? FString::Printf(TEXT("(%.0f, %.0f, %.0f)"), V3.X, V3.Y, V3.Z)
								: FString::Printf(TEXT("(%.1f, %.1f, %.1f)"), V3.X, V3.Y, V3.Z);
						}
					}
					else if (Val.Contains(TEXT("Y=")))
					{
						FVector2D V2;
						if (V2.InitFromString(Val))
						{
							return FString::Printf(TEXT("(%.1f, %.1f)"), V2.X, V2.Y);
						}
					}
				}
				else if (Val.StartsWith(TEXT("(Pitch=")))
				{
					FRotator R;
					if (R.InitFromString(Val))
					{
						return FString::Printf(TEXT("(%.1f°, %.1f°, %.1f°)"), R.Pitch, R.Yaw, R.Roll);
					}
				}
			}

			// Object / Class ExportText paths (e.g. "/Script/Engine.CurveFloat'/Game/Curves/CF_Aim.CF_Aim'")
			if (Val.Contains(TEXT("/")))
			{
				FString Trimmed = Val;
				if (Trimmed.EndsWith(TEXT("'")))
				{
					int32 QuoteIdx = INDEX_NONE;
					if (Trimmed.FindChar(TEXT('\''), QuoteIdx) && QuoteIdx + 1 < Trimmed.Len() - 1)
					{
						Trimmed = Trimmed.Mid(QuoteIdx + 1, Trimmed.Len() - QuoteIdx - 2);
					}
				}
				const FString ObjName = FPackageName::ObjectPathToObjectName(Trimmed);
				if (!ObjName.IsEmpty())
				{
					return SanitizeDebugDisplayValue(ObjName);
				}
			}

			return Val;
		}

		const TCHAR* PatchPhaseShortLabel(EComposableCameraPatchPhase Phase)
		{
			switch (Phase)
			{
			case EComposableCameraPatchPhase::Entering: return TEXT("ENTER");
			case EComposableCameraPatchPhase::Active:   return TEXT("ACTIVE");
			case EComposableCameraPatchPhase::Exiting:  return TEXT("EXIT");
			case EComposableCameraPatchPhase::Expired:  return TEXT("EXPIRED");
			}
			return TEXT("PATCH");
		}

		FLinearColor PatchPhaseAccent(EComposableCameraPatchPhase Phase)
		{
			switch (Phase)
			{
			case EComposableCameraPatchPhase::Entering: return CAccentSky;
			case EComposableCameraPatchPhase::Active:   return CAccentLive;
			case EComposableCameraPatchPhase::Exiting:  return CAccentBlend;
			case EComposableCameraPatchPhase::Expired:  return CAccentError;
			}
			return CAccentSky;
		}

		FLinearColor PatchPhaseTextAccent(EComposableCameraPatchPhase Phase)
		{
			switch (Phase)
			{
			case EComposableCameraPatchPhase::Entering: return CAccentSkyText;
			case EComposableCameraPatchPhase::Active:   return CAccentLiveText;
			case EComposableCameraPatchPhase::Exiting:  return CAccentBlendText;
			case EComposableCameraPatchPhase::Expired:  return CAccentError;
			}
			return CAccentSkyText;
		}

		FString FormatPatchExpirationChannels(const FComposableCameraPatchSnapshot& P)
		{
			TArray<FString, TInlineAllocator<4>> Parts;
			if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration))  { Parts.Add(TEXT("Dur")); }
			if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Manual))    { Parts.Add(TEXT("Manual")); }
			if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Condition)) { Parts.Add(TEXT("Cond")); }
			if (P.bExpireOnCameraChange)                                                                { Parts.Add(TEXT("CamChg")); }
			return FString::Join(Parts, TEXT("|"));
		}
	}

	// =====================================================================
	// Dedicated Modifiers Island (Per-Target-Node Grouped)
	// =====================================================================
	void BuildModifiersIsland(const AComposableCameraPlayerCameraManager* PCM, FModifiersIslandSnapshot& Out)
	{
		Out.Reset();
		if (!PCM)
		{
			return;
		}

		const UComposableCameraModifierManager* ModMgr = PCM->GetModifierManager();
		if (!ModMgr)
		{
			return;
		}

		const UComposableCameraInstance* Camera = PCM->GetRunningCamera();
		const bool bHasValidCamera = IsValid(Camera);
		Out.CameraTags = !bHasValidCamera
			? FString(TEXT("(no camera)"))
			: (Camera->GetCameraTags().IsEmpty()
				? FString(TEXT("(none)"))
				: Camera->GetCameraTags().ToStringSimple());

		// Gather live In-Place property bindings first so we know which (NodeClassPath, PropertyName)
		// slots already have live interpolated runtime snapshots.
		TArray<FComposableCameraModifierPropertyDebugSnapshot> LiveProperties;
		if (bHasValidCamera)
		{
			Camera->BuildModifierDebugSnapshot(LiveProperties);
		}

		const auto& Data = ModMgr->GetModifierData();

		for (const auto& NodePair : Data.ModifierData)
		{
			const UClass* TargetClass = NodePair.Key.Get();
			const auto& ModList = NodePair.Value;
			if (ModList.IsEmpty())
			{
				continue;
			}

			FModifierNodeGroupSnapshot& Group = Out.Groups.AddDefaulted_GetRef();
			Group.TargetNodeClassPath = TargetClass ? TargetClass->GetPathName() : FString();
			Group.TargetNodeName = MakeShortCameraNodeName(TargetClass);
			Group.bTargetNodePresent = DoesModifierTargetExistOnCamera(Camera, TargetClass);

			const T_PropertyModifier* EffectiveProps = Data.EffectiveModifiers.Find(NodePair.Key);

			// 1. Candidate rows under this Target Node
			for (const FModifierEntry& Entry : ModList)
			{
				++Out.RegisteredCount;
				FModifierCandidateRow& Cand = Group.Candidates.AddDefaulted_GetRef();

				if (!Entry.Modifier || !Entry.Asset)
				{
					Cand.StatusTag = TEXT("DEAD");
					Cand.StatusColor = CAccentError;
					Cand.Identity = TEXT("(Destroyed Entry)");
					Cand.SortRank = 6;
					Cand.bIsProblem = true;
					continue;
				}

				Cand.Priority = Entry.Asset->Priority;
				const FString AssetName = Entry.Asset->GetName();
				FString ScopeStr = Entry.Asset->CameraTagQuery.IsEmpty()
					? FString(TEXT("All"))
					: Entry.Asset->CameraTagQuery.GetDescription();
				if (ScopeStr.IsEmpty())
				{
					ScopeStr = TEXT("TagQuery");
				}
				Cand.Identity = FString::Printf(TEXT("%s [%s]"), *AssetName, *ScopeStr);

				const TCHAR* ModeLabel =
					(Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ModifyExistingInstance)
						? TEXT("InPlace")
						: TEXT("Reactivate");

				const bool bMatchesQuery = Camera && Entry.Asset->MatchesCameraTags(Camera->GetCameraTags());
				const bool bUnsupportedInPlace =
					Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ModifyExistingInstance
					&& !Entry.Modifier->UsesNodeTemplateOverride();

				int32 AuthoredPropCount = 0;
				int32 EffectivePropCount = 0;
				if (Entry.Modifier->UsesNodeTemplateOverride())
				{
					for (const FName PropName : Entry.Modifier->OverrideProperties)
					{
						if (PropName.IsNone())
						{
							continue;
						}
						++AuthoredPropCount;
						const FModifierEntry* Eff = EffectiveProps ? EffectiveProps->Find(PropName) : nullptr;
						if (Eff && *Eff == Entry)
						{
							++EffectivePropCount;
						}
					}
				}
				else
				{
					AuthoredPropCount = 1;
					const FModifierEntry* Eff = EffectiveProps ? EffectiveProps->Find(NAME_None) : nullptr;
					EffectivePropCount = (Eff && *Eff == Entry) ? 1 : 0;
				}

				const bool bIsEffective = EffectivePropCount > 0;
				const bool bIsPartial = bIsEffective && EffectivePropCount < AuthoredPropCount;

				if (!Group.bTargetNodePresent)
				{
					Cand.StatusTag = TEXT("NO NODE");
					Cand.StatusColor = CAccentBlendText;
					Cand.RightMeta = FString::Printf(TEXT("P%d · %s"), Cand.Priority, ModeLabel);
					Cand.SortRank = 5;
					Cand.bIsSecondary = true;
				}
				else if (!bMatchesQuery)
				{
					Cand.StatusTag = TEXT("FILTER");
					Cand.StatusColor = CTextDim;
					Cand.RightMeta = FString::Printf(TEXT("P%d · %s"), Cand.Priority, ModeLabel);
					Cand.SortRank = 4;
					Cand.bIsSecondary = true;
				}
				else if (bUnsupportedInPlace)
				{
					Cand.StatusTag = TEXT("UNSUPP");
					Cand.StatusColor = CAccentError;
					Cand.RightMeta = FString::Printf(TEXT("P%d · Custom+InPlace"), Cand.Priority);
					Cand.SortRank = 2;
					Cand.bIsProblem = true;
				}
				else if (bIsEffective)
				{
					Cand.StatusTag = bIsPartial ? TEXT("PARTIAL") : TEXT("ACTIVE");
					Cand.StatusColor = bIsPartial ? CAccentBlendText : CAccentLiveText;
					Cand.RightMeta = bIsPartial
						? FString::Printf(TEXT("%d/%d · P%d · %s"), EffectivePropCount, AuthoredPropCount, Cand.Priority, ModeLabel)
						: FString::Printf(TEXT("P%d · %s"), Cand.Priority, ModeLabel);
					Cand.SortRank = bIsPartial ? 1 : 0;
					++Out.ActiveCount;
					++Group.ActiveCount;
				}
				else
				{
					Cand.StatusTag = TEXT("SHADOW");
					Cand.StatusColor = CAccentSkyText;
					Cand.RightMeta = FString::Printf(TEXT("P%d · %s"), Cand.Priority, ModeLabel);
					Cand.SortRank = 3;
					Cand.bIsSecondary = true;
				}
			}

			Group.Candidates.Sort([](const FModifierCandidateRow& A, const FModifierCandidateRow& B)
			{
				if (A.SortRank != B.SortRank) { return A.SortRank < B.SortRank; }
				if (A.Priority != B.Priority) { return A.Priority > B.Priority; }
				return A.Identity < B.Identity;
			});

			// 2. Attach live In-Place runtime property rows belonging to this Target Node
			TSet<FString> CoveredPropertyNames;
			for (const FComposableCameraModifierPropertyDebugSnapshot& Prop : LiveProperties)
			{
				if (Prop.NodeClassPath != Group.TargetNodeClassPath)
				{
					continue;
				}
				CoveredPropertyNames.Add(Prop.PropertyName);

				FModifierPropertyRow& PropRow = Group.Properties.AddDefaulted_GetRef();
				PropRow.LeftLabel = Prop.OwnerName.IsEmpty()
					? FString::Printf(TEXT("↳ %s"), *Prop.PropertyName)
					: FString::Printf(TEXT("↳ %s ← %s"), *Prop.PropertyName, *Prop.OwnerName);

				const FString CleanCur = CompactModifierPropertyValue(Prop.CurrentValue);
				const FString CleanTgt = CompactModifierPropertyValue(Prop.TargetValue);

				if (Prop.Phase == EComposableCameraModifierPropertyPhase::Active)
				{
					PropRow.AccentColor = CAccentLive;
					PropRow.TextColor = CAccentLiveText;
					PropRow.Progress = -1.f;
					PropRow.RightSummary = CleanCur;
				}
				else
				{
					PropRow.AccentColor = (Prop.Phase == EComposableCameraModifierPropertyPhase::Exiting)
						? CAccentBlend
						: CAccentLive;
					PropRow.TextColor = (Prop.Phase == EComposableCameraModifierPropertyPhase::Exiting)
						? CAccentBlendText
						: CAccentLiveText;
					PropRow.Progress = FMath::Clamp(Prop.Progress, 0.f, 1.f);
					PropRow.RightSummary = (CleanCur.Len() + CleanTgt.Len() <= 24)
						? FString::Printf(TEXT("%s %.0f%% · %s→%s"),
							ModifierPropertyPhaseShort(Prop.Phase),
							PropRow.Progress * 100.f,
							*CleanCur,
							*CleanTgt)
						: FString::Printf(TEXT("%s %.0f%% · %s"),
							ModifierPropertyPhaseShort(Prop.Phase),
							PropRow.Progress * 100.f,
							*CleanCur);
				}
			}

			// 3. Also emit effective non-In-Place (ReactivateCamera / Custom) property ownership rows
			//    so stacked Reactivate modifiers show exact per-property winners on each Target Node!
			if (Group.bTargetNodePresent && EffectiveProps)
			{
				for (const TPair<FName, FModifierEntry>& EffPair : *EffectiveProps)
				{
					const FModifierEntry& Winner = EffPair.Value;
					if (!Winner.Asset || !Winner.Modifier)
					{
						continue;
					}
					const FString PropDisplay = EffPair.Key.IsNone()
						? FString(TEXT("(Custom Callback)"))
						: EffPair.Key.ToString();
					if (CoveredPropertyNames.Contains(PropDisplay))
					{
						continue;
					}

					FModifierPropertyRow& PropRow = Group.Properties.AddDefaulted_GetRef();
					PropRow.LeftLabel = FString::Printf(TEXT("↳ %s ← %s"), *PropDisplay, *Winner.Asset->GetName());
					PropRow.AccentColor = CAccentBlend;
					PropRow.TextColor = CAccentBlendText;
					PropRow.Progress = -1.f;

					FString AuthoredVal;
					if (Winner.Modifier->UsesNodeTemplateOverride() && Winner.Modifier->NodeTemplate && !EffPair.Key.IsNone())
					{
						if (const FProperty* Prop = Winner.Modifier->NodeTemplate->GetClass()->FindPropertyByName(EffPair.Key))
						{
							FString RawText;
							Prop->ExportTextItem_Direct(
								RawText,
								Prop->ContainerPtrToValuePtr<void>(Winner.Modifier->NodeTemplate.Get()),
								nullptr, nullptr, PPF_None);
							AuthoredVal = CompactModifierPropertyValue(RawText);
						}
					}

					FString ModeSuffix = Winner.Asset->OverrideEnterTransition
						? FString::Printf(TEXT("Reactivate (%s)"),
							*MakeShortTransitionLabel(Winner.Asset->OverrideEnterTransition->GetClass()->GetName()))
						: FString(TEXT("Reactivate"));
					PropRow.RightSummary = AuthoredVal.IsEmpty()
						? MoveTemp(ModeSuffix)
						: FString::Printf(TEXT("%s · %s"), *AuthoredVal, *ModeSuffix);
				}
			}

			Group.Properties.Sort([](const FModifierPropertyRow& A, const FModifierPropertyRow& B)
			{
				return A.LeftLabel < B.LeftLabel;
			});
		}

		// Catch any lingering exit-transition properties whose candidate asset was already unregistered
		for (const FComposableCameraModifierPropertyDebugSnapshot& Prop : LiveProperties)
		{
			const bool bMatchedExisting = Out.Groups.ContainsByPredicate(
				[&Prop](const FModifierNodeGroupSnapshot& G) { return G.TargetNodeClassPath == Prop.NodeClassPath; });
			if (bMatchedExisting)
			{
				continue;
			}

			FModifierNodeGroupSnapshot& Group = Out.Groups.AddDefaulted_GetRef();
			Group.TargetNodeClassPath = Prop.NodeClassPath;
			Group.TargetNodeName = SanitizeDebugDisplayValue(Prop.NodeClassName);
			Group.TargetNodeName.RemoveFromStart(TEXT("Composable Camera "));
			Group.TargetNodeName.RemoveFromEnd(TEXT(" Node"));
			Group.bTargetNodePresent = true;

			FModifierPropertyRow& PropRow = Group.Properties.AddDefaulted_GetRef();
			PropRow.LeftLabel = Prop.OwnerName.IsEmpty()
				? FString::Printf(TEXT("↳ %s"), *Prop.PropertyName)
				: FString::Printf(TEXT("↳ %s ← %s"), *Prop.PropertyName, *Prop.OwnerName);
			PropRow.AccentColor = CAccentBlend;
			PropRow.TextColor = CAccentBlendText;
			PropRow.Progress = FMath::Clamp(Prop.Progress, 0.f, 1.f);
			const FString CleanCur = CompactModifierPropertyValue(Prop.CurrentValue);
			const FString CleanTgt = CompactModifierPropertyValue(Prop.TargetValue);
			PropRow.RightSummary = (CleanCur.Len() + CleanTgt.Len() <= 24)
				? FString::Printf(TEXT("%s %.0f%% · %s→%s"),
					ModifierPropertyPhaseShort(Prop.Phase),
					PropRow.Progress * 100.f,
					*CleanCur,
					*CleanTgt)
				: FString::Printf(TEXT("%s %.0f%% · %s"),
					ModifierPropertyPhaseShort(Prop.Phase),
					PropRow.Progress * 100.f,
					*CleanCur);
		}

		// Present target nodes first, then alphabetical
		Out.Groups.Sort([](const FModifierNodeGroupSnapshot& A, const FModifierNodeGroupSnapshot& B)
		{
			if (A.bTargetNodePresent != B.bTargetNodePresent)
			{
				return A.bTargetNodePresent;
			}
			return A.TargetNodeName < B.TargetNodeName;
		});
	}

	float ComputeModifiersIslandHeight(const FModifiersIslandSnapshot& Snap)
	{
		if (Snap.IsEmpty())
		{
			return 0.f;
		}

		float H = KCardPadY * 2.f + KHeaderH;
		H += KRowH; // Camera Tags row

		for (const FModifierNodeGroupSnapshot& Group : Snap.Groups)
		{
			H += KDividerAdvance;
			H += KRowH; // Target Node group header row
			H += Group.Candidates.Num() * KRowH;
			H += Group.Properties.Num() * KRowH;
		}
		return H;
	}

	void PaintModifiersIsland(const FPanelPaintCtx& Ctx, const FModifiersIslandSnapshot& Snap, const FVector2D& Pos, float Width)
	{
		if (Snap.IsEmpty())
		{
			return;
		}

		const float Height = ComputeModifiersIslandHeight(Snap);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerRight = Pos.X + Width - KCardPadX;
		const float InnerW = FMath::Max(10.f, InnerRight - InnerLeft);
		float CursorY = Pos.Y + KCardPadY;

		// Header
		const FString HeaderMeta = FString::Printf(TEXT("%d Active / %d Reg"), Snap.ActiveCount, Snap.RegisteredCount);
		const float MetaLeft = DrawTextRightAligned(Ctx, Layer, HeaderMeta, Ctx.MonoFont,
			InnerLeft + 80.f, InnerRight, CursorY, Snap.ActiveCount > 0 ? CAccentLiveText : CTextDim);
		DrawTextClipped(Ctx, Layer, TEXT("Modifiers · By Target Node"), Ctx.SansBoldFont,
			InnerLeft, CursorY, MetaLeft - 6.f, CTextMuted);
		CursorY += KHeaderH;

		// Camera Tags row
		{
			const float ValLeft = DrawTextRightAligned(Ctx, Layer, Snap.CameraTags, Ctx.MonoFont,
				InnerLeft + 68.f, InnerRight, CursorY, CTextSecondary);
			DrawTextClipped(Ctx, Layer, TEXT("Cam Tags"), Ctx.SansFont,
				InnerLeft, CursorY, ValLeft - 6.f, CTextMuted);
			CursorY += KRowH;
		}

		// Per-Target-Node visual groups
		for (const FModifierNodeGroupSnapshot& Group : Snap.Groups)
		{
			DrawRect(Ctx, Layer, FVector2D(InnerLeft, CursorY + 2.f), FVector2D(InnerW, 1.f), CDivider);
			CursorY += KDividerAdvance;

			// Target Node header pill
			float GroupRightX = InnerRight - 4.f;
			if (Group.bTargetNodePresent)
			{
				DrawRoundedWell(Ctx, Layer, FVector2D(InnerLeft, CursorY + 0.5f), FVector2D(InnerW, KRowH - 1.f), CWellFill);
			}
			else
			{
				DrawWarnWell(Ctx, Layer, FVector2D(InnerLeft, CursorY + 0.5f), FVector2D(InnerW, KRowH - 1.f));
				GroupRightX = DrawTextRightAligned(Ctx, Layer + 1, TEXT("no node on camera"), Ctx.MonoFont,
					InnerLeft + 90.f, InnerRight - 4.f, CursorY, CAccentBlendText) - 6.f;
			}

			DrawDot(Ctx, Layer + 1, FVector2D(InnerLeft + 7.f, CursorY + KRowH * 0.5f), 2.3f,
				Group.bTargetNodePresent ? CAccentSky : CAccentBlend, false);
			DrawTextClipped(Ctx, Layer + 1, Group.TargetNodeName, Ctx.SansBoldFont,
				InnerLeft + 13.f, CursorY, GroupRightX,
				Group.bTargetNodePresent ? CAccentSkyText : CAccentBlendText);
			CursorY += KRowH;

			// Candidate rows
			const float MinCandRightX = InnerLeft + FMath::FloorToFloat(InnerW * 0.56f);
			for (const FModifierCandidateRow& Cand : Group.Candidates)
			{
				if (Cand.bIsProblem)
				{
					DrawErrorWell(Ctx, Layer, FVector2D(InnerLeft + 4.f, CursorY + 0.5f), FVector2D(InnerW - 4.f, KRowH - 1.f));
				}

				const float RightMetaLeft = DrawTextRightAligned(Ctx, Layer + 1, Cand.RightMeta, Ctx.MonoFont,
					MinCandRightX, InnerRight, CursorY,
					Cand.bIsProblem ? CAccentError : (Cand.bIsSecondary ? CTextDim : CTextSecondary));

				DrawTextClipped(Ctx, Layer + 1, Cand.StatusTag, Ctx.MonoFont,
					InnerLeft + 6.f, CursorY, InnerLeft + 58.f, Cand.StatusColor);
				DrawTextClipped(Ctx, Layer + 1, Cand.Identity, Ctx.SansFont,
					InnerLeft + 60.f, CursorY, RightMetaLeft - 6.f,
					Cand.bIsProblem ? CAccentError : (Cand.bIsSecondary ? CTextMuted : CTextPrimary));
				CursorY += KRowH;
			}

			// Effective Property ownership & live blend rows
			const float MinPropRightX = InnerLeft + FMath::FloorToFloat(InnerW * 0.56f);
			for (const FModifierPropertyRow& Prop : Group.Properties)
			{
				float RightLimit = DrawTextRightAligned(Ctx, Layer + 1, Prop.RightSummary, Ctx.MonoFont,
					MinPropRightX, InnerRight, CursorY, Prop.TextColor) - 6.f;

				if (Prop.Progress >= 0.f && (RightLimit - InnerLeft) > 130.f)
				{
					const float BarW = 36.f;
					const float BarX = RightLimit - BarW;
					const float BarY = CursorY + (KRowH - KInlineBarH) * 0.5f;
					DrawProgressBar(Ctx, Layer + 1, FVector2D(BarX, BarY), FVector2D(BarW, KInlineBarH), Prop.Progress, Prop.AccentColor);
					RightLimit = BarX - 6.f;
				}

				DrawTextClipped(Ctx, Layer + 1, Prop.LeftLabel, Ctx.MonoFont,
					InnerLeft + 10.f, CursorY, RightLimit, CTextSecondary);
				CursorY += KRowH;
			}
		}
	}

	// =====================================================================
	// Overlays Island: Actions / Patches / Warnings
	// =====================================================================
	void BuildOverlaysIsland(
		const AComposableCameraPlayerCameraManager* PCM,
		bool bWantPatches,
		bool bWantWarnings,
		FOverlaysIslandSnapshot& Out)
	{
		Out.Reset();
		if (!PCM)
		{
			return;
		}

		// ---- 1. Active Camera Actions (full bitmask expiration + scope + target) ----
		{
			struct FSortedActionItem
			{
				const UComposableCameraActionBase* Action = nullptr;
				FString Name;
				FString Key;
			};
			TArray<FSortedActionItem, TInlineAllocator<8>> Sorted;
			for (const UComposableCameraActionBase* Action : PCM->CameraActions)
			{
				if (!IsValid(Action))
				{
					continue;
				}
				Sorted.Add({ Action, MakeShortActionClassName(Action->GetClass()), Action->GetPathName() });
			}
			Sorted.Sort([](const FSortedActionItem& A, const FSortedActionItem& B)
			{
				if (A.Action->ExecutionType != B.Action->ExecutionType)
				{
					return static_cast<uint8>(A.Action->ExecutionType) < static_cast<uint8>(B.Action->ExecutionType);
				}
				return A.Name != B.Name ? (A.Name < B.Name) : (A.Key < B.Key);
			});

			for (const FSortedActionItem& Item : Sorted)
			{
				const UComposableCameraActionBase* Action = Item.Action;
				FActionOverlayRow& Row = Out.Actions.AddDefaulted_GetRef();
				Row.PhaseTag = ActionPhaseLabel(Action->ExecutionType);
				Row.PhaseColor = ActionPhaseAccent(Action->ExecutionType);

				const TCHAR* ScopeTag = Action->bOnlyForCurrentCamera ? TEXT("curr") : TEXT("persist");
				const bool bNodeScoped =
					Action->ExecutionType == EComposableCameraActionExecutionType::PreNodeTick ||
					Action->ExecutionType == EComposableCameraActionExecutionType::PostNodeTick;
				if (bNodeScoped)
				{
					Row.bMissingTarget = !Action->TargetNodeClass;
					const FString TargetShort = Action->TargetNodeClass
						? MakeShortCameraNodeName(Action->TargetNodeClass.Get())
						: FString(TEXT("MissingTarget"));
					Row.Identity = FString::Printf(TEXT("%s (%s) → %s"), *Item.Name, ScopeTag, *TargetShort);
				}
				else
				{
					Row.Identity = FString::Printf(TEXT("%s (%s)"), *Item.Name, ScopeTag);
				}

				const uint8 Bits = Action->ExpirationType;
				TArray<FString, TInlineAllocator<4>> ExpParts;
				if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Instant))
				{
					ExpParts.Add(TEXT("Instant"));
				}
				if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Duration))
				{
					if (Action->Duration > 0.f)
					{
						Row.Progress = FMath::Clamp(Action->GetElapsedTime() / Action->Duration, 0.f, 1.f);
					}
					ExpParts.Add(FString::Printf(TEXT("%.2f/%.2fs"), Action->GetElapsedTime(), Action->Duration));
				}
				if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Manual))
				{
					ExpParts.Add(TEXT("Manual"));
				}
				if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Condition))
				{
					ExpParts.Add(TEXT("Cond"));
				}
				Row.MetaText = ExpParts.Num() > 0 ? FString::Join(ExpParts, TEXT("|")) : FString(TEXT("NoExpire"));
			}
		}

		// ---- 2. Active Patches (Phase + Source/Host + Layer + Alpha + Time + Expire) ----
		if (bWantPatches)
		{
			TArray<FComposableCameraPatchSnapshot> PatchSnaps;
			const UComposableCameraContextStack* Stack = PCM->GetContextStack();
			const UComposableCameraDirector* ActiveDirector = Stack ? Stack->GetActiveDirector() : nullptr;
			if (const UComposableCameraPatchManager* DirMgr = ActiveDirector ? ActiveDirector->GetPatchManager() : nullptr)
			{
				DirMgr->BuildDebugSnapshot(PatchSnaps);
			}
			if (const UComposableCameraPatchManager* GlobalMgr = PCM->GetGlobalPatchManager())
			{
				GlobalMgr->BuildDebugSnapshot(PatchSnaps);
			}
			if (UWorld* World = PCM->GetWorld())
			{
				TArray<UObject*> RawLSComponents;
				GetObjectsOfClass(
					UComposableCameraLevelSequenceComponent::StaticClass(),
					RawLSComponents,
					/*bIncludeDerivedClasses=*/true,
					RF_ClassDefaultObject,
					EInternalObjectFlags::Garbage);
				for (UObject* Obj : RawLSComponents)
				{
					UComposableCameraLevelSequenceComponent* LSComp = Cast<UComposableCameraLevelSequenceComponent>(Obj);
					if (IsValid(LSComp) && LSComp->GetWorld() == World)
					{
						LSComp->BuildSequencerPatchSnapshot(PatchSnaps);
					}
				}
			}

			for (const FComposableCameraPatchSnapshot& P : PatchSnaps)
			{
				const EComposableCameraPatchPhase Phase = static_cast<EComposableCameraPatchPhase>(P.Phase);
				FPatchOverlayRow& Row = Out.Patches.AddDefaulted_GetRef();
				Row.PhaseTag = PatchPhaseShortLabel(Phase);
				Row.PhaseColor = PatchPhaseAccent(Phase);
				Row.TextColor = PatchPhaseTextAccent(Phase);
				Row.Progress = FMath::Clamp(P.Alpha, 0.f, 1.f);

				if (P.Source == EComposableCameraPatchSource::Sequencer)
				{
					const FString CleanHost = SanitizeDebugDisplayValue(P.HostActorName);
					Row.Identity = CleanHost.IsEmpty()
						? FString::Printf(TEXT("%s [SEQ L%d]"), *P.AssetName, P.LayerIndex)
						: FString::Printf(TEXT("%s [SEQ·%s L%d]"), *P.AssetName, *CleanHost, P.LayerIndex);
				}
				else
				{
					Row.Identity = FString::Printf(TEXT("%s [BP L%d]"), *P.AssetName, P.LayerIndex);
				}
				Row.RightValue = FString::Printf(TEXT("α %.2f"), P.Alpha);

				// Optional Row 2: Phase/Active timing & Expiration rules
				float Elapsed = 0.f;
				float Total = 0.f;
				if (Phase == EComposableCameraPatchPhase::Entering && P.EnterDuration > 0.f)
				{
					Elapsed = P.ElapsedInPhase;
					Total = P.EnterDuration;
				}
				else if (Phase == EComposableCameraPatchPhase::Exiting && P.ExitDuration > 0.f)
				{
					Elapsed = P.ElapsedInPhase;
					Total = P.ExitDuration;
				}
				else if (Phase == EComposableCameraPatchPhase::Active
					&& (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration))
					&& P.Duration > 0.f)
				{
					Elapsed = P.ElapsedTimeActive;
					Total = P.Duration;
				}

				const FString ExpStr = FormatPatchExpirationChannels(P);
				if (Total > 0.f || !ExpStr.IsEmpty())
				{
					Row.bHasDetailRow = true;
					if (Total > 0.f)
					{
						Row.TimeProgress = FMath::Clamp(Elapsed / Total, 0.f, 1.f);
						Row.DetailLeft = FString::Printf(TEXT("↳ Time %.2f/%.2fs"), Elapsed, Total);
					}
					else
					{
						Row.DetailLeft = TEXT("↳ Expire");
					}
					Row.DetailRight = ExpStr.IsEmpty() ? FString() : FString::Printf(TEXT("Exp: %s"), *ExpStr);
				}
			}
		}

		// ---- 3. Recent Warnings / Errors -------------------------------
		if (bWantWarnings)
		{
			TArray<FComposableCameraLogEntry> Entries;
			FComposableCameraLogCapture::GetRecentEntries(Entries);
			const double Now = FPlatformTime::Seconds();

			const int32 TotalCount = Entries.Num();
			const int32 ShowCount = FMath::Min(TotalCount, KMaxVisibleWarnings);
			for (int32 i = 0; i < ShowCount; ++i)
			{
				const FComposableCameraLogEntry& E = Entries[TotalCount - 1 - i];
				FWarningOverlayRow& Row = Out.Warnings.AddDefaulted_GetRef();

				switch (E.Verbosity)
				{
				case ELogVerbosity::Fatal:
				case ELogVerbosity::Error:
					Row.VerbTag = TEXT("ERR");
					Row.Color = CAccentError;
					break;
				default:
					Row.VerbTag = TEXT("WARN");
					Row.Color = CAccentBlendText;
					break;
				}

				Row.Message = E.Message;
				const double AgeSec = FMath::Max(0.0, Now - E.Timestamp);
				const FString AgeStr = AgeSec < 1.0
					? FString(TEXT("now"))
					: (AgeSec < 60.0
						? FString::Printf(TEXT("%.0fs"), AgeSec)
						: FString::Printf(TEXT("%.0fm"), AgeSec / 60.0));
				Row.AgeAndCount = (E.RepeatCount > 1)
					? FString::Printf(TEXT("%s · ×%d"), *AgeStr, E.RepeatCount)
					: AgeStr;
			}

			if (TotalCount > ShowCount)
			{
				FWarningOverlayRow& OverflowRow = Out.Warnings.AddDefaulted_GetRef();
				OverflowRow.VerbTag = TEXT("LOG");
				OverflowRow.Message = FString::Printf(TEXT("+%d older warning(s) captured"), TotalCount - ShowCount);
				OverflowRow.Color = CTextMuted;
			}
		}
	}

	float ComputeOverlaysIslandHeight(const FOverlaysIslandSnapshot& Snap)
	{
		if (Snap.IsEmpty())
		{
			return 0.f;
		}

		float H = KCardPadY * 2.f + KHeaderH;
		int32 ActiveGroups = 0;

		auto AddGroupH = [&](float GroupRowsH)
		{
			if (GroupRowsH <= 0.f)
			{
				return;
			}
			if (ActiveGroups > 0)
			{
				H += KDividerAdvance;
			}
			H += GroupRowsH;
			++ActiveGroups;
		};

		AddGroupH(Snap.Actions.Num() * KRowH);

		float PatchesH = 0.f;
		for (const FPatchOverlayRow& P : Snap.Patches)
		{
			PatchesH += KRowH + (P.bHasDetailRow ? KRowH : 0.f);
		}
		AddGroupH(PatchesH);

		AddGroupH(Snap.Warnings.Num() * KRowH);
		return H;
	}

	void PaintOverlaysIsland(const FPanelPaintCtx& Ctx, const FOverlaysIslandSnapshot& Snap, const FVector2D& Pos, float Width)
	{
		if (Snap.IsEmpty())
		{
			return;
		}

		const float Height = ComputeOverlaysIslandHeight(Snap);
		const int32 Layer = DrawGlassIsland(Ctx, Pos, FVector2D(Width, Height));

		const float InnerLeft = Pos.X + KCardPadX;
		const float InnerRight = Pos.X + Width - KCardPadX;
		const float InnerW = FMath::Max(10.f, InnerRight - InnerLeft);
		float CursorY = Pos.Y + KCardPadY;

		TArray<FString, TInlineAllocator<3>> SummaryParts;
		if (Snap.Actions.Num() > 0)  { SummaryParts.Add(FString::Printf(TEXT("%d Act"), Snap.Actions.Num())); }
		if (Snap.Patches.Num() > 0)  { SummaryParts.Add(FString::Printf(TEXT("%d Pat"), Snap.Patches.Num())); }
		if (Snap.Warnings.Num() > 0) { SummaryParts.Add(FString::Printf(TEXT("%d Warn"), Snap.Warnings.Num())); }
		const FString HeaderRight = FString::Join(SummaryParts, TEXT(" · "));

		const float MetaLeft = DrawTextRightAligned(Ctx, Layer, HeaderRight, Ctx.MonoFont,
			InnerLeft + 90.f, InnerRight, CursorY, CTextDim);
		DrawTextClipped(Ctx, Layer, TEXT("Actions · Patches · Logs"), Ctx.SansBoldFont,
			InnerLeft, CursorY, MetaLeft - 6.f, CTextMuted);
		CursorY += KHeaderH;

		int32 DrawnGroups = 0;
		auto BeginGroup = [&]()
		{
			if (DrawnGroups > 0)
			{
				DrawRect(Ctx, Layer, FVector2D(InnerLeft, CursorY + 2.f), FVector2D(InnerW, 1.f), CDivider);
				CursorY += KDividerAdvance;
			}
			++DrawnGroups;
		};

		// 1. Actions
		if (Snap.Actions.Num() > 0)
		{
			BeginGroup();
			for (const FActionOverlayRow& Row : Snap.Actions)
			{
				if (Row.bMissingTarget)
				{
					DrawErrorWell(Ctx, Layer, FVector2D(InnerLeft, CursorY), FVector2D(InnerW, KRowH));
				}

				float RightLimit = DrawTextRightAligned(Ctx, Layer + 1, Row.MetaText, Ctx.MonoFont,
					InnerLeft + 110.f, InnerRight, CursorY, Row.bMissingTarget ? CAccentError : CTextSecondary) - 6.f;
				if (Row.Progress >= 0.f && (RightLimit - InnerLeft) > 135.f)
				{
					const float BarW = 38.f;
					const float BarX = RightLimit - BarW;
					const float BarY = CursorY + (KRowH - KInlineBarH) * 0.5f;
					DrawProgressBar(Ctx, Layer + 1, FVector2D(BarX, BarY), FVector2D(BarW, KInlineBarH), Row.Progress, Row.PhaseColor);
					RightLimit = BarX - 6.f;
				}

				DrawTextClipped(Ctx, Layer + 1, Row.PhaseTag, Ctx.MonoFont,
					InnerLeft, CursorY, InnerLeft + 62.f, Row.bMissingTarget ? CAccentError : Row.PhaseColor);
				DrawTextClipped(Ctx, Layer + 1, Row.Identity, Ctx.SansFont,
					InnerLeft + 64.f, CursorY, RightLimit, Row.bMissingTarget ? CAccentError : CTextPrimary);
				CursorY += KRowH;
			}
		}

		// 2. Patches
		if (Snap.Patches.Num() > 0)
		{
			BeginGroup();
			for (const FPatchOverlayRow& Row : Snap.Patches)
			{
				float RightLimit = DrawTextRightAligned(Ctx, Layer + 1, Row.RightValue, Ctx.MonoFont,
					InnerLeft + 100.f, InnerRight, CursorY, Row.TextColor) - 6.f;

				if ((RightLimit - InnerLeft) > 125.f)
				{
					const float BarX = RightLimit - KInlineBarW;
					const float BarY = CursorY + (KRowH - KInlineBarH) * 0.5f;
					DrawProgressBar(Ctx, Layer + 1, FVector2D(BarX, BarY), FVector2D(KInlineBarW, KInlineBarH), Row.Progress, Row.PhaseColor);
					RightLimit = BarX - 6.f;
				}

				DrawTextClipped(Ctx, Layer + 1, Row.PhaseTag, Ctx.MonoFont,
					InnerLeft, CursorY, InnerLeft + 46.f, Row.TextColor);
				DrawTextClipped(Ctx, Layer + 1, Row.Identity, Ctx.SansFont,
					InnerLeft + 48.f, CursorY, RightLimit, CTextPrimary);
				CursorY += KRowH;

				if (Row.bHasDetailRow)
				{
					float DetailRightLimit = InnerRight;
					if (!Row.DetailRight.IsEmpty())
					{
						DetailRightLimit = DrawTextRightAligned(Ctx, Layer + 1, Row.DetailRight, Ctx.MonoFont,
							InnerLeft + 110.f, InnerRight, CursorY, CTextMuted) - 6.f;
					}
					if (Row.TimeProgress >= 0.f && (DetailRightLimit - InnerLeft) > 130.f)
					{
						const float BarW = 36.f;
						const float BarX = DetailRightLimit - BarW;
						const float BarY = CursorY + (KRowH - KInlineBarH) * 0.5f;
						DrawProgressBar(Ctx, Layer + 1, FVector2D(BarX, BarY), FVector2D(BarW, KInlineBarH), Row.TimeProgress, Row.PhaseColor);
						DetailRightLimit = BarX - 6.f;
					}
					DrawTextClipped(Ctx, Layer + 1, Row.DetailLeft, Ctx.MonoFont,
						InnerLeft + 10.f, CursorY, DetailRightLimit, CTextSecondary);
					CursorY += KRowH;
				}
			}
		}

		// 3. Warnings
		if (Snap.Warnings.Num() > 0)
		{
			BeginGroup();
			for (const FWarningOverlayRow& Row : Snap.Warnings)
			{
				if (Row.Color == CAccentError)
				{
					DrawErrorWell(Ctx, Layer, FVector2D(InnerLeft, CursorY + 0.5f), FVector2D(InnerW, KRowH - 1.f));
				}
				else if (Row.Color == CAccentBlendText)
				{
					DrawWarnWell(Ctx, Layer, FVector2D(InnerLeft, CursorY + 0.5f), FVector2D(InnerW, KRowH - 1.f));
				}

				float RightLimit = InnerRight - 4.f;
				if (!Row.AgeAndCount.IsEmpty())
				{
					RightLimit = DrawTextRightAligned(Ctx, Layer + 1, Row.AgeAndCount, Ctx.MonoFont,
						InnerLeft + 80.f, RightLimit, CursorY, CTextMuted) - 6.f;
				}

				DrawTextClipped(Ctx, Layer + 1, Row.VerbTag, Ctx.MonoFont,
					InnerLeft + 4.f, CursorY, InnerLeft + 38.f, Row.Color);
				DrawTextClipped(Ctx, Layer + 1, Row.Message, Ctx.SansFont,
					InnerLeft + 40.f, CursorY, RightLimit, Row.Color);
				CursorY += KRowH;
			}
		}
	}
}

#endif // !UE_BUILD_SHIPPING
