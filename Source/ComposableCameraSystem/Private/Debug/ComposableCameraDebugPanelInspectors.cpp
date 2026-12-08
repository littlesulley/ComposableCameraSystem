// Copyright 2026 Sulley. All Rights Reserved.

#include "Debug/ComposableCameraDebugPanelInternal.h"

#if !UE_BUILD_SHIPPING

#include "CanvasItem.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraModifierManager.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "Engine/Canvas.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Modifiers/ComposableCameraModifierTransition.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "UObject/UObjectIterator.h"
#include "Utils/ComposableCameraDebugFormatUtils.h"

using namespace ComposableCameraModifier;

namespace ComposableCameraDebugPanelPrivate
{
	// ---- Region: Actions ----------------------------------------------
	//
	// One action = one compact two-line card:
	//
	//   Identity [Scope | Target]                         EXECUTION PHASE
	//   Expire   Duration 0.20/1.00s | Manual
	//
	// Camera-scoped phases omit Target. Node-scoped phases show the target
	// node directly in the identity so missing targets are immediately
	// visible. CameraActions is a TSet, so the snapshot is sorted before
	// drawing to prevent rows jumping between frames.
	static const FLinearColor CActionPreCamera (0.55f, 0.85f, 0.95f, 1.00f);
	static const FLinearColor CActionPreNode   (0.48f, 0.95f, 0.62f, 1.00f);
	static const FLinearColor CActionPostNode  (1.00f, 0.82f, 0.35f, 1.00f);
	static const FLinearColor CActionPostCamera(0.80f, 0.66f, 1.00f, 1.00f);
	static const FLinearColor CActionMissing   (1.00f, 0.40f, 0.35f, 1.00f);
	static const FLinearColor CActionCardBG    (0.12f, 0.22f, 0.34f, 0.16f);
	static const FLinearColor CActionProblemBG (0.42f, 0.08f, 0.08f, 0.14f);

	static constexpr float KActionCardH = KLineH * 2.f + 2.f;
	static constexpr float KActionCardGap = 4.f;
	static constexpr float KActionRightInset = 12.f;

	static const TCHAR* ActionExecToStr(EComposableCameraActionExecutionType Exec)
	{
		switch (Exec)
		{
			case EComposableCameraActionExecutionType::PreCameraTick:  return TEXT("PRE CAMERA");
			case EComposableCameraActionExecutionType::PreNodeTick:    return TEXT("PRE NODE");
			case EComposableCameraActionExecutionType::PostNodeTick:   return TEXT("POST NODE");
			case EComposableCameraActionExecutionType::PostCameraTick: return TEXT("POST CAMERA");
		}
		return TEXT("?");
	}

	static FLinearColor ActionExecColor(EComposableCameraActionExecutionType Exec)
	{
		switch (Exec)
		{
			case EComposableCameraActionExecutionType::PreCameraTick:  return CActionPreCamera;
			case EComposableCameraActionExecutionType::PreNodeTick:    return CActionPreNode;
			case EComposableCameraActionExecutionType::PostNodeTick:   return CActionPostNode;
			case EComposableCameraActionExecutionType::PostCameraTick: return CActionPostCamera;
		}
		return CValue;
	}

	static FString MakeActionFriendlyClassName(const UClass* Class)
	{
		FString Result = Class
			? FName::NameToDisplayString(Class->GetName(), false)
			: FString(TEXT("(Null Action)"));
		Result.RemoveFromStart(TEXT("Composable Camera "));
		Result.RemoveFromEnd(TEXT(" Action"));
		return Result;
	}

	static FString MakeActionFriendlyTargetName(const UClass* Class)
	{
		FString Result = Class
			? FName::NameToDisplayString(Class->GetName(), false)
			: FString(TEXT("No Target"));
		Result.RemoveFromStart(TEXT("Composable Camera "));
		Result.RemoveFromEnd(TEXT(" Node"));
		return Result;
	}

	/** Format the ExpirationType bitmask as a pipe-separated list, with
	 *  per-bit extras (Duration shows ElapsedTime/Duration). Ordering
	 *  matches the enum declaration so unrelated actions read the same
	 *  left-to-right even when they have different active bits. */
	static FString FormatActionExpiration(const UComposableCameraActionBase* Action)
	{
		if (!Action) { return FString(); }
		const uint8 Bits = Action->ExpirationType;

		TArray<FString, TInlineAllocator<4>> Parts;
		if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Instant))
		{
			Parts.Add(TEXT("Instant"));
		}
		if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Duration))
		{
			Parts.Add(FString::Printf(TEXT("Duration %.2f/%.2fs"),
				Action->GetElapsedTime(), Action->Duration));
		}
		if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Manual))
		{
			Parts.Add(TEXT("Manual"));
		}
		if (Bits & static_cast<uint8>(EComposableCameraActionExpirationType::Condition))
		{
			Parts.Add(TEXT("Condition"));
		}

		if (Parts.Num() == 0) { return TEXT("(No Expiration Rules)"); }
		return FString::Join(Parts, TEXT(" | "));
	}

	static float ComputeActionsBodyHeight(const FActionDebugSnapshot& Snapshot)
	{
		if (Snapshot.Entries.IsEmpty())
		{
			return KLineH;
		}
		return Snapshot.Entries.Num() * KActionCardH
			+ (Snapshot.Entries.Num() - 1) * KActionCardGap;
	}

	void BuildActionsLines(const FPanelCtx& Ctx, FRegionLines& Out)
	{
		Out.bIsActions = true;
		const TSet<TObjectPtr<UComposableCameraActionBase>>& Actions = Ctx.PCM->CameraActions;

		for (const UComposableCameraActionBase* Action : Actions)
		{
			if (!Action) { continue; }

			FActionDebugEntrySnapshot& Entry =
				Out.ActionSnapshot.Entries.AddDefaulted_GetRef();
			Entry.ExecutionType = Action->ExecutionType;
			Entry.Expiration = FormatActionExpiration(Action);
			Entry.StableKey = Action->GetPathName();

			const FString ActionName =
				MakeActionFriendlyClassName(Action->GetClass());
			const TCHAR* Scope = Action->bOnlyForCurrentCamera
				? TEXT("Current Camera")
				: TEXT("Persistent");
			const EComposableCameraActionExecutionType Exec = Action->ExecutionType;
			const bool bNeedsTarget =
				Exec == EComposableCameraActionExecutionType::PreNodeTick ||
				Exec == EComposableCameraActionExecutionType::PostNodeTick;
			if (bNeedsTarget)
			{
				Entry.bMissingTarget = !Action->TargetNodeClass;
				const FString TargetName =
					MakeActionFriendlyTargetName(Action->TargetNodeClass.Get());
				Entry.Identity = FString::Printf(
					TEXT("%s  [%s | %s]"),
					*ActionName,
					Scope,
					*TargetName);
			}
			else
			{
				Entry.Identity = FString::Printf(
					TEXT("%s  [%s]"),
					*ActionName,
					Scope);
			}
		}

		Out.ActionSnapshot.Entries.Sort(
			[](const FActionDebugEntrySnapshot& A,
				const FActionDebugEntrySnapshot& B)
			{
				if (A.ExecutionType != B.ExecutionType)
				{
					return static_cast<uint8>(A.ExecutionType)
						< static_cast<uint8>(B.ExecutionType);
				}
				if (A.Identity != B.Identity)
				{
					return A.Identity < B.Identity;
				}
				return A.StableKey < B.StableKey;
			});

		Out.Title = FString::Printf(
			TEXT("Actions  [%d Registered]"),
			Actions.Num());
		Out.ActionsBodyHeight =
			ComputeActionsBodyHeight(Out.ActionSnapshot);
	}

	void DrawActionsStructured(
		const FPanelCtx& Ctx,
		const FActionDebugSnapshot& Snapshot,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont* Font = Ctx.BodyFont;
		const float RightX = BodyPos.X + BodySize.X;
		const float ContentRightX =
			FMath::Max(BodyPos.X, RightX - KActionRightInset);
		const float MaxY = BodyPos.Y + BodySize.Y;

		if (Snapshot.Entries.IsEmpty())
		{
			DrawTextLineClipped(Canvas, Font, TEXT("(None Registered)"),
				BodyPos.X, BodyPos.Y, ContentRightX, CNeutral);
			return;
		}

		float CursorY = BodyPos.Y;
		const float ExpireLabelW =
			MeasureTextWidth(Canvas, Font, TEXT("Expire"));
		const float ExpireValueGap = 10.f;

		for (int32 EntryIndex = 0;
			EntryIndex < Snapshot.Entries.Num();
			++EntryIndex)
		{
			if (CursorY + KActionCardH > MaxY)
			{
				return;
			}

			const FActionDebugEntrySnapshot& Entry =
				Snapshot.Entries[EntryIndex];
			const FLinearColor PhaseColor =
				ActionExecColor(Entry.ExecutionType);

			DrawFilledRect(Canvas,
				FVector2D(BodyPos.X, CursorY),
				FVector2D(BodySize.X, KActionCardH),
				Entry.bMissingTarget ? CActionProblemBG : CActionCardBG);
			DrawFilledRect(Canvas,
				FVector2D(BodyPos.X, CursorY + 1.f),
				FVector2D(3.f, KActionCardH - 2.f),
				Entry.bMissingTarget ? CActionMissing : PhaseColor);

			const float ContentX =
				FMath::Min(BodyPos.X + 8.f, ContentRightX);
			const FString ExecutionText =
				ActionExecToStr(Entry.ExecutionType);
			const float ExecutionWidth =
				MeasureTextWidth(Canvas, Font, ExecutionText);
			const float ExecutionX = FMath::Clamp(
				ContentRightX - ExecutionWidth,
				ContentX,
				ContentRightX);
			DrawTextLineClipped(Canvas, Font, Entry.Identity,
				ContentX, CursorY, ExecutionX - 6.f,
				Entry.bMissingTarget ? CActionMissing : CValue);
			DrawTextLineClipped(Canvas, Font, ExecutionText,
				ExecutionX, CursorY, ContentRightX, PhaseColor);

			const float ExpireValueX = FMath::Min(
				ContentX + ExpireLabelW + ExpireValueGap,
				ContentRightX);
			DrawTextLineClipped(Canvas, Font, TEXT("Expire"),
				ContentX, CursorY + KLineH,
				ExpireValueX - 3.f, CLabel);
			DrawTextLineClipped(Canvas, Font, Entry.Expiration,
				ExpireValueX, CursorY + KLineH,
				ContentRightX, CNeutral);

			CursorY += KActionCardH;
			if (EntryIndex + 1 < Snapshot.Entries.Num())
			{
				CursorY += KActionCardGap;
			}
		}
	}

	// ---- Region: Modifiers --------------------------------------------
	//
	// One target node class = one visual group. Each registered candidate is
	// shown once, with a status that explains the selection result:
	//
	//   ACTIVE       selected and applied to the running camera.
	//   PARTIAL      selected for some, but not all, authored properties.
	//   UNSUPPORTED  selected Custom callback in In-Place mode; runtime skips it.
	//   SHADOWED     query matched, but another candidate won.
	//   FILTERED     camera tag query did not match.
	//   NO NODE      running camera has no exact target node class.
	//   DESTROYED    stale/null entry.
	//
	// Every candidate has two fixed rows: identity (including scope) and blend.
	// This removes the old duplicated Effective + All lists and
	// makes selection reasons readable without decoding a long text line.
	static const FLinearColor CModifierInactive(0.70f, 0.88f, 1.00f, 1.00f);
	static const FLinearColor CModifierFiltered(0.62f, 0.62f, 0.68f, 1.00f);
	static const FLinearColor CModifierMissing(1.00f, 0.68f, 0.28f, 1.00f);
	static const FLinearColor CModifierUnsupported(1.00f, 0.40f, 0.35f, 1.00f);
	static const FLinearColor CModifierInPlace(0.48f, 0.95f, 0.62f, 1.00f);
	static const FLinearColor CModifierReactivate(1.00f, 0.80f, 0.35f, 1.00f);
	static const FLinearColor CModifierGroupBG(0.22f, 0.20f, 0.34f, 0.48f);
	static const FLinearColor CModifierActiveBG(0.08f, 0.38f, 0.42f, 0.18f);
	static const FLinearColor CModifierProblemBG(0.42f, 0.08f, 0.08f, 0.14f);

	static constexpr float KModifierGroupHeaderH = 17.f;
	static constexpr float KModifierCandidateH = KLineH * 2.f + 2.f;
	static constexpr float KModifierPropertyH = KLineH * 2.f + 2.f;
	static constexpr float KModifierCandidateGap = 2.f;
	static constexpr float KModifierGroupGap = 5.f;
	static constexpr float KModifierRightInset = 12.f;

	static FString MakeModifierFriendlyClassName(const UClass* Class)
	{
		return Class
			? FName::NameToDisplayString(Class->GetName(), false)
			: FString(TEXT("(Null Class)"));
	}

	static FString MakeModifierCompactTransitionName(const UClass* Class)
	{
		FString Result = MakeModifierFriendlyClassName(Class);
		Result.RemoveFromStart(TEXT("Composable Camera "));
		Result.RemoveFromEnd(TEXT(" Transition"));
		return Result;
	}

	static const TCHAR* ModifierStatusLabel(EModifierDebugEntryStatus Status)
	{
		switch (Status)
		{
			case EModifierDebugEntryStatus::Active:       return TEXT("ACTIVE");
			case EModifierDebugEntryStatus::Partial:      return TEXT("PARTIAL");
			case EModifierDebugEntryStatus::Unsupported:  return TEXT("UNSUPPORTED");
			case EModifierDebugEntryStatus::Shadowed:     return TEXT("SHADOWED");
			case EModifierDebugEntryStatus::Filtered:     return TEXT("FILTERED");
			case EModifierDebugEntryStatus::NoTargetNode: return TEXT("NO NODE");
			case EModifierDebugEntryStatus::Destroyed:    return TEXT("DESTROYED");
		}
		return TEXT("?");
	}

	static const TCHAR* ModifierPropertyPhaseLabel(
		EComposableCameraModifierPropertyPhase Phase)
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

	static FLinearColor ModifierStatusColor(EModifierDebugEntryStatus Status)
	{
		switch (Status)
		{
			case EModifierDebugEntryStatus::Active:       return CActiveMarker;
			case EModifierDebugEntryStatus::Partial:      return CActiveMarker;
			case EModifierDebugEntryStatus::Unsupported:  return CModifierUnsupported;
			case EModifierDebugEntryStatus::Shadowed:     return CModifierInactive;
			case EModifierDebugEntryStatus::Filtered:     return CModifierFiltered;
			case EModifierDebugEntryStatus::NoTargetNode: return CModifierMissing;
			case EModifierDebugEntryStatus::Destroyed:    return CDestroyed;
		}
		return CNeutral;
	}

	static int32 ModifierStatusSortRank(EModifierDebugEntryStatus Status)
	{
		switch (Status)
		{
			case EModifierDebugEntryStatus::Active:       return 0;
			case EModifierDebugEntryStatus::Partial:      return 1;
			case EModifierDebugEntryStatus::Unsupported:  return 2;
			case EModifierDebugEntryStatus::Shadowed:     return 3;
			case EModifierDebugEntryStatus::Filtered:     return 4;
			case EModifierDebugEntryStatus::NoTargetNode: return 5;
			case EModifierDebugEntryStatus::Destroyed:    return 6;
		}
		return 7;
	}

	static const TCHAR* ModifierBlendFunctionLabel(
		EComposableCameraModifierBlendFunction BlendFunction)
	{
		switch (BlendFunction)
		{
			case EComposableCameraModifierBlendFunction::Linear:       return TEXT("Linear");
			case EComposableCameraModifierBlendFunction::SmoothStep:   return TEXT("Smooth");
			case EComposableCameraModifierBlendFunction::SmootherStep: return TEXT("Smoother");
			case EComposableCameraModifierBlendFunction::EaseIn:       return TEXT("Ease In");
			case EComposableCameraModifierBlendFunction::EaseOut:      return TEXT("Ease Out");
			case EComposableCameraModifierBlendFunction::EaseInOut:    return TEXT("Ease In/Out");
			case EComposableCameraModifierBlendFunction::CustomCurve:  return TEXT("Curve");
		}
		return TEXT("?");
	}

	static FString FormatModifierValueTransition(
		const UComposableCameraModifierTransitionBase* Transition)
	{
		if (!Transition || Transition->Duration <= 0.f)
		{
			return TEXT("Immediate");
		}
		return FString::Printf(TEXT("%s %.2fs"),
			ModifierBlendFunctionLabel(Transition->BlendFunction),
			Transition->Duration);
	}

	static FString FormatModifierCameraTransition(
		const UComposableCameraTransitionBase* Transition)
	{
		return Transition
			? MakeModifierCompactTransitionName(Transition->GetClass())
			: FString(TEXT("Camera Default"));
	}

	static FString FormatModifierBlend(
		const UComposableCameraNodeModifierDataAsset* Asset)
	{
		if (!Asset)
		{
			return TEXT("(Invalid)");
		}

		if (Asset->ApplyMode == EComposableCameraModifierApplyMode::ModifyExistingInstance)
		{
			const UComposableCameraModifierTransitionBase* ReplaceTransition =
				Asset->OverrideReplaceValueTransition
					? Asset->OverrideReplaceValueTransition.Get()
					: nullptr;
			const FString EnterSummary = FormatModifierValueTransition(
				Asset->OverrideEnterValueTransition.Get());
			const FString ReplaceSummary = ReplaceTransition
				? FormatModifierValueTransition(ReplaceTransition)
				: FString(TEXT("Legacy"));
			const FString ExitSummary = FormatModifierValueTransition(
				Asset->OverrideExitValueTransition.Get());
			return FString::Printf(
				TEXT("Enter: %s  Replace: %s  Exit: %s"),
				*EnterSummary,
				*ReplaceSummary,
				*ExitSummary);
		}

		return FString::Printf(TEXT("Enter: %s  Exit: %s"),
			*FormatModifierCameraTransition(Asset->OverrideEnterTransition.Get()),
			*FormatModifierCameraTransition(Asset->OverrideExitTransition.Get()));
	}

	static bool ModifierTargetExistsOnCamera(
		const UComposableCameraInstance* Camera,
		const UClass* TargetClass)
	{
		if (!Camera || !TargetClass)
		{
			return false;
		}

		for (const UComposableCameraCameraNodeBase* Node : Camera->GetCameraNodes())
		{
			if (Node && Node->GetClass() == TargetClass)
			{
				return true;
			}
		}
		return false;
	}

	static float ComputeModifiersBodyHeight(
		const FModifierDebugSnapshot& Snapshot)
	{
		if (!Snapshot.bHasManager)
		{
			return KLineH;
		}

		float Height = KLineH; // running-camera tag context
		if (!Snapshot.LastDecision.IsEmpty())
		{
			Height += KLineH;
		}
		if (Snapshot.Groups.IsEmpty())
		{
			return Height + KLineH;
		}

		for (const FModifierDebugGroupSnapshot& Group : Snapshot.Groups)
		{
			Height += KModifierGroupHeaderH;
			if (Group.Entries.IsEmpty())
			{
				Height += KLineH;
			}
			else
			{
				Height += Group.Entries.Num() * KModifierCandidateH;
				Height += FMath::Max(0, Group.Entries.Num() - 1)
					* KModifierCandidateGap;
			}
			Height += Group.RuntimeProperties.Num() * KModifierPropertyH;
			Height += KModifierGroupGap;
		}
		return Height - KModifierGroupGap;
	}

	void BuildModifiersLines(const FPanelCtx& Ctx, FRegionLines& Out)
	{
		Out.Title = TEXT("Modifiers");
		Out.bIsModifiers = true;
		FModifierDebugSnapshot& Snapshot = Out.ModifierSnapshot;

		const UComposableCameraModifierManager* ModMgr = Ctx.PCM->GetModifierManager();
		if (!ModMgr)
		{
			Out.ModifiersBodyHeight = ComputeModifiersBodyHeight(Snapshot);
			return;
		}
		Snapshot.bHasManager = true;
		Snapshot.LastDecision =
			Ctx.PCM->GetRunningCameraModifierDecision();

		const UComposableCameraInstance* Camera = Ctx.PCM->GetRunningCamera();
		Snapshot.CameraTags = !Camera
			? FString(TEXT("(No Running Camera)"))
			: Camera->GetCameraTags().IsEmpty()
				? FString(TEXT("(None)"))
				: Camera->GetCameraTags().ToStringSimple();

		const auto& Data = ModMgr->GetModifierData();
		const auto& AllMods = Data.ModifierData;
		const auto& Effective = Data.EffectiveModifiers;

		for (const auto& NodePair : AllMods)
		{
			const auto& NodeClass = NodePair.Key;
			const auto& ModList = NodePair.Value;
			const UClass* TargetClass = NodeClass.Get();

			FModifierDebugGroupSnapshot& Group =
				Snapshot.Groups.AddDefaulted_GetRef();
			Group.TargetNodeClassPath = TargetClass
				? TargetClass->GetPathName() : FString();
			Group.TargetNodeName = MakeModifierFriendlyClassName(TargetClass);
			Group.bTargetNodePresent =
				ModifierTargetExistsOnCamera(Camera, TargetClass);

			const T_PropertyModifier* EffectiveProperties =
				Effective.Find(NodeClass);
			for (const FModifierEntry& Entry : ModList)
			{
				++Snapshot.RegisteredCount;
				FModifierDebugEntrySnapshot& EntrySnapshot =
					Group.Entries.AddDefaulted_GetRef();

				if (!Entry.Modifier || !Entry.Asset)
				{
					EntrySnapshot.AssetName = TEXT("(Destroyed Entry)");
					EntrySnapshot.ScopeSummary = TEXT("Invalid Scope");
					EntrySnapshot.BlendSummary = TEXT("(Unavailable)");
					EntrySnapshot.Status =
						EModifierDebugEntryStatus::Destroyed;
					continue;
				}

				EntrySnapshot.AssetName = Entry.Asset->GetName();
				EntrySnapshot.Priority = Entry.Asset->Priority;
				EntrySnapshot.ApplyMode = Entry.Asset->ApplyMode;
				EntrySnapshot.BlendSummary =
					FormatModifierBlend(Entry.Asset.Get());

				FString QueryDescription = Entry.Asset->CameraTagQuery.IsEmpty()
					? FString(TEXT("All Cameras"))
					: Entry.Asset->CameraTagQuery.GetDescription();
				if (QueryDescription.IsEmpty())
				{
					QueryDescription = TEXT("Tag Query");
				}
				EntrySnapshot.ScopeSummary = MoveTemp(QueryDescription);

				const bool bMatchesQuery =
					Camera && Entry.Asset->MatchesCameraTags(Camera->GetCameraTags());
				const bool bUnsupportedInPlaceCustom =
					Entry.Asset->ApplyMode
						== EComposableCameraModifierApplyMode::ModifyExistingInstance
					&& !Entry.Modifier->UsesNodeTemplateOverride();
				int32 AuthoredPropertyCount = 0;
				int32 EffectivePropertyCount = 0;
				if (Entry.Modifier->UsesNodeTemplateOverride())
				{
					for (const FName PropertyName
						: Entry.Modifier->OverrideProperties)
					{
						if (PropertyName.IsNone())
						{
							continue;
						}
						++AuthoredPropertyCount;
						const FModifierEntry* EffectiveEntry =
							EffectiveProperties
								? EffectiveProperties->Find(PropertyName)
								: nullptr;
						if (EffectiveEntry && *EffectiveEntry == Entry)
						{
							++EffectivePropertyCount;
						}
					}
				}
				else
				{
					AuthoredPropertyCount = 1;
					const FModifierEntry* EffectiveEntry =
						EffectiveProperties
							? EffectiveProperties->Find(NAME_None)
							: nullptr;
					EffectivePropertyCount =
						EffectiveEntry && *EffectiveEntry == Entry ? 1 : 0;
				}
				const bool bIsEffective = EffectivePropertyCount > 0;
				const bool bIsPartiallyEffective =
					bIsEffective
					&& EffectivePropertyCount < AuthoredPropertyCount;

				if (!Group.bTargetNodePresent)
				{
					EntrySnapshot.Status =
						EModifierDebugEntryStatus::NoTargetNode;
				}
				else if (!bMatchesQuery)
				{
					EntrySnapshot.Status =
						EModifierDebugEntryStatus::Filtered;
				}
				else if (bUnsupportedInPlaceCustom)
				{
					EntrySnapshot.Status =
						EModifierDebugEntryStatus::Unsupported;
				}
				else if (bIsEffective)
				{
					EntrySnapshot.Status =
						bIsPartiallyEffective
							? EModifierDebugEntryStatus::Partial
							: EModifierDebugEntryStatus::Active;
					++Snapshot.ActiveCount;
				}
				else
				{
					EntrySnapshot.Status =
						EModifierDebugEntryStatus::Shadowed;
				}
			}

			Group.Entries.Sort(
				[](const FModifierDebugEntrySnapshot& A,
					const FModifierDebugEntrySnapshot& B)
				{
					const int32 StatusA = ModifierStatusSortRank(A.Status);
					const int32 StatusB = ModifierStatusSortRank(B.Status);
					if (StatusA != StatusB)
					{
						return StatusA < StatusB;
					}
					if (A.Priority != B.Priority)
					{
						return A.Priority > B.Priority;
					}
					return A.AssetName < B.AssetName;
				});
		}

		if (Camera)
		{
			TArray<FComposableCameraModifierPropertyDebugSnapshot> LiveProperties;
			Camera->BuildModifierDebugSnapshot(LiveProperties);
			for (FComposableCameraModifierPropertyDebugSnapshot& Property
				: LiveProperties)
			{
				FModifierDebugGroupSnapshot* Group =
					Snapshot.Groups.FindByPredicate(
						[&Property](const FModifierDebugGroupSnapshot& Candidate)
						{
							return Candidate.TargetNodeClassPath
								== Property.NodeClassPath;
						});
				if (!Group)
				{
					Group = &Snapshot.Groups.AddDefaulted_GetRef();
					Group->TargetNodeClassPath = Property.NodeClassPath;
					Group->TargetNodeName = Property.NodeClassName;
					Group->bTargetNodePresent = true;
				}
				Group->RuntimeProperties.Add(MoveTemp(Property));
			}
		}
		for (FModifierDebugGroupSnapshot& Group : Snapshot.Groups)
		{
			Group.RuntimeProperties.Sort(
				[](const FComposableCameraModifierPropertyDebugSnapshot& A,
					const FComposableCameraModifierPropertyDebugSnapshot& B)
				{
					return A.PropertyName == B.PropertyName
						? A.OwnerName < B.OwnerName
						: A.PropertyName < B.PropertyName;
				});
		}

		Snapshot.Groups.Sort(
			[](const FModifierDebugGroupSnapshot& A,
				const FModifierDebugGroupSnapshot& B)
			{
				return A.TargetNodeName < B.TargetNodeName;
			});

		Out.Title = FString::Printf(
			TEXT("Modifiers  [%d Active / %d Registered]"),
			Snapshot.ActiveCount,
			Snapshot.RegisteredCount);
		Out.ModifiersBodyHeight = ComputeModifiersBodyHeight(Snapshot);
	}

	void DrawModifiersStructured(
		const FPanelCtx& Ctx,
		const FModifierDebugSnapshot& Snapshot,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont* Font = Ctx.BodyFont;
		const float RightX = BodyPos.X + BodySize.X;
		const float ContentRightX =
			FMath::Max(BodyPos.X, RightX - KModifierRightInset);
		const float MaxY = BodyPos.Y + BodySize.Y;

		if (!Snapshot.bHasManager)
		{
			DrawTextLineClipped(Canvas, Font, TEXT("(No Modifier Manager)"),
				BodyPos.X, BodyPos.Y, ContentRightX, CDestroyed);
			return;
		}

		float CursorY = BodyPos.Y;
		if (CursorY + KLineH > MaxY) { return; }
		const FString CameraTagsLabel = TEXT("Camera Tags");
		const float CameraTagsValueX = BodyPos.X
			+ MeasureTextWidth(Canvas, Font, CameraTagsLabel) + 10.f;
		DrawTextLineClipped(Canvas, Font, CameraTagsLabel,
			BodyPos.X, CursorY, CameraTagsValueX - 4.f, CLabel);
		DrawTextLineClipped(Canvas, Font, Snapshot.CameraTags,
			CameraTagsValueX, CursorY, ContentRightX, CNeutral);
		CursorY += KLineH;
		if (!Snapshot.LastDecision.IsEmpty())
		{
			if (CursorY + KLineH > MaxY) { return; }
			const FString DecisionLabel = TEXT("Last Change");
			const float DecisionValueX = BodyPos.X
				+ MeasureTextWidth(Canvas, Font, DecisionLabel) + 10.f;
			DrawTextLineClipped(Canvas, Font, DecisionLabel,
				BodyPos.X, CursorY, DecisionValueX - 4.f, CLabel);
			DrawTextLineClipped(Canvas, Font, Snapshot.LastDecision,
				DecisionValueX, CursorY, ContentRightX,
				Snapshot.LastDecision.StartsWith(TEXT("Reactivated"))
					? CModifierReactivate
					: Snapshot.LastDecision.StartsWith(TEXT("In Place"))
						? CModifierInPlace : CNeutral);
			CursorY += KLineH;
		}

		if (Snapshot.Groups.IsEmpty())
		{
			if (CursorY + KLineH <= MaxY)
			{
				DrawTextLineClipped(Canvas, Font, TEXT("(None Registered)"),
					BodyPos.X, CursorY, ContentRightX, CNeutral);
			}
			return;
		}

		constexpr float KStatusColumnW = 88.f;
		const float DetailLabelW =
			MeasureTextWidth(Canvas, Font, TEXT("Blend"));
		const float DetailValueGap = 10.f;

		for (const FModifierDebugGroupSnapshot& Group : Snapshot.Groups)
		{
			if (CursorY + KModifierGroupHeaderH > MaxY)
			{
				return;
			}

			const FLinearColor GroupColor = Group.bTargetNodePresent
				? CModifierGroupBG
				: FLinearColor(0.40f, 0.18f, 0.08f, 0.42f);
			DrawFilledRect(Canvas,
				FVector2D(BodyPos.X, CursorY),
				FVector2D(BodySize.X, KModifierGroupHeaderH),
				GroupColor);

			const FString CountText = FString::Printf(
				TEXT("%d Candidate%s"),
				Group.Entries.Num(),
				Group.Entries.Num() == 1 ? TEXT("") : TEXT("s"));
			const float CountWidth = MeasureTextWidth(Canvas, Font, CountText);
			const float CountMinX =
				FMath::Min(BodyPos.X + 80.f, ContentRightX);
			const float CountX = FMath::Clamp(
				ContentRightX - CountWidth,
				CountMinX,
				ContentRightX);
			DrawTextLineClipped(Canvas, Font, Group.TargetNodeName,
				BodyPos.X + 5.f, CursorY + 2.f, CountX - 5.f, CLabel);
			DrawTextLineClipped(Canvas, Font, CountText,
				CountX, CursorY + 2.f, ContentRightX,
				Group.bTargetNodePresent ? CNeutral : CModifierMissing);
			CursorY += KModifierGroupHeaderH;

			if (Group.Entries.IsEmpty())
			{
				DrawTextLineClipped(Canvas, Font, TEXT("  (None)"),
					BodyPos.X, CursorY, ContentRightX, CNeutral);
				CursorY += KLineH;
			}

			for (int32 EntryIndex = 0;
				EntryIndex < Group.Entries.Num();
				++EntryIndex)
			{
				if (CursorY + KModifierCandidateH > MaxY)
				{
					return;
				}

				const FModifierDebugEntrySnapshot& Entry =
					Group.Entries[EntryIndex];
				const FLinearColor StatusColor =
					ModifierStatusColor(Entry.Status);

				if (Entry.Status == EModifierDebugEntryStatus::Active
					|| Entry.Status == EModifierDebugEntryStatus::Partial)
				{
					DrawFilledRect(Canvas,
						FVector2D(BodyPos.X, CursorY),
						FVector2D(BodySize.X, KModifierCandidateH),
						CModifierActiveBG);
				}
				else if (Entry.Status == EModifierDebugEntryStatus::Unsupported
					|| Entry.Status == EModifierDebugEntryStatus::Destroyed)
				{
					DrawFilledRect(Canvas,
						FVector2D(BodyPos.X, CursorY),
						FVector2D(BodySize.X, KModifierCandidateH),
						CModifierProblemBG);
				}

				DrawFilledRect(Canvas,
					FVector2D(BodyPos.X, CursorY + 1.f),
					FVector2D(3.f, KModifierCandidateH - 2.f),
					StatusColor);

				const float ContentX = BodyPos.X + 8.f;
				const float AssetX = ContentX + KStatusColumnW;
				const TCHAR* ModeText =
					Entry.ApplyMode
						== EComposableCameraModifierApplyMode::ModifyExistingInstance
					? TEXT("IN PLACE")
					: TEXT("REACTIVATE");
				const FString Meta = FString::Printf(
					TEXT("P%d  %s"), Entry.Priority, ModeText);
				const float MetaWidth = MeasureTextWidth(Canvas, Font, Meta);
				const float MetaMinX = FMath::Min(AssetX, ContentRightX);
				const float MetaX = FMath::Clamp(
					ContentRightX - MetaWidth,
					MetaMinX,
					ContentRightX);

				DrawTextLineClipped(Canvas, Font,
					ModifierStatusLabel(Entry.Status),
					ContentX, CursorY, AssetX - 4.f, StatusColor);
				const FString ModifierIdentity = Entry.ScopeSummary.IsEmpty()
					? Entry.AssetName
					: FString::Printf(TEXT("%s  [%s]"),
						*Entry.AssetName,
						*Entry.ScopeSummary);
				DrawTextLineClipped(Canvas, Font, ModifierIdentity,
					AssetX, CursorY, MetaX - 6.f, CValue);
				DrawTextLineClipped(Canvas, Font, Meta,
					MetaX, CursorY, ContentRightX,
					Entry.ApplyMode
						== EComposableCameraModifierApplyMode::ModifyExistingInstance
						? CModifierInPlace
						: CModifierReactivate);

				const float DetailX = AssetX;
				const float DetailValueX =
					DetailX + DetailLabelW + DetailValueGap;
				DrawTextLineClipped(Canvas, Font, TEXT("Blend"),
					DetailX, CursorY + KLineH,
					DetailValueX - 3.f, CLabel);
				DrawTextLineClipped(Canvas, Font, Entry.BlendSummary,
					DetailValueX, CursorY + KLineH,
					ContentRightX, CNeutral);

				CursorY += KModifierCandidateH;
				if (EntryIndex + 1 < Group.Entries.Num())
				{
					CursorY += KModifierCandidateGap;
				}
			}

			for (const FComposableCameraModifierPropertyDebugSnapshot& Property
				: Group.RuntimeProperties)
			{
				if (CursorY + KModifierPropertyH > MaxY)
				{
					return;
				}
				const float PropertyX = BodyPos.X + 12.f;
				const FString Phase = Property.Phase
					== EComposableCameraModifierPropertyPhase::Active
						? FString(TEXT("ACTIVE"))
						: FString::Printf(TEXT("%s  %.0f%%"),
							ModifierPropertyPhaseLabel(Property.Phase),
							Property.Progress * 100.f);
				const float PhaseWidth = MeasureTextWidth(Canvas, Font, Phase);
				const float PhaseX = FMath::Clamp(
					ContentRightX - PhaseWidth,
					FMath::Min(PropertyX + 70.f, ContentRightX),
					ContentRightX);
				const FString Identity = Property.OwnerName.IsEmpty()
					? Property.PropertyName
					: FString::Printf(TEXT("%s  /  %s"),
						*Property.PropertyName, *Property.OwnerName);
				DrawTextLineClipped(Canvas, Font, Identity,
					PropertyX, CursorY, PhaseX - 6.f, CValue);
				DrawTextLineClipped(Canvas, Font, Phase,
					PhaseX, CursorY, ContentRightX, CModifierInPlace);

				const float TargetX = PropertyX
					+ (ContentRightX - PropertyX) * 0.5f;
				const FString CurrentText = FString::Printf(
					TEXT("Now: %s"), *Property.CurrentValue);
				const FString TargetText = FString::Printf(
					TEXT("Target: %s"), *Property.TargetValue);
				DrawTextLineClipped(Canvas, Font, CurrentText,
					PropertyX, CursorY + KLineH, TargetX - 5.f, CNeutral);
				DrawTextLineClipped(Canvas, Font, TargetText,
					TargetX, CursorY + KLineH, ContentRightX, CNeutral);
				CursorY += KModifierPropertyH;
			}

			CursorY += KModifierGroupGap;
		}
	}

	// ---- Region: Patches ---------------------------------------------
	//
	// Compact card per patch, designed to read at a glance:
	//
	//   ACTIVE   AssetName [BP]                              L0
	//            Alpha  [bar] 1.00
	//            Time   [bar] 7.39 / 10.00 s
	//            Expire Duration | Manual | Camera Change
	//
	// Source, lifecycle, layer, progress, and expiration remain visible.
	// Text columns are measured and share the same right safety inset as
	// Actions and Modifiers.
	static const FLinearColor CPatchEntering(0.55f, 0.85f, 0.95f, 1.00f); // cyan-ish (matches CLabel)
	static const FLinearColor CPatchActive  (0.45f, 0.95f, 0.55f, 1.00f); // green
	static const FLinearColor CPatchExiting (1.00f, 0.82f, 0.35f, 1.00f); // amber
	static const FLinearColor CPatchExpired (0.75f, 0.45f, 0.45f, 1.00f); // muted red
	static const FLinearColor CPatchCardBG  (0.12f, 0.22f, 0.34f, 0.16f);
	static const FLinearColor CPatchExpiredBG(0.42f, 0.08f, 0.08f, 0.12f);

	static FLinearColor PatchPhaseColor(EComposableCameraPatchPhase Phase)
	{
		switch (Phase)
		{
			case EComposableCameraPatchPhase::Entering: return CPatchEntering;
			case EComposableCameraPatchPhase::Active:   return CPatchActive;
			case EComposableCameraPatchPhase::Exiting:  return CPatchExiting;
			case EComposableCameraPatchPhase::Expired:  return CPatchExpired;
		}
		return CValue;
	}

	static const TCHAR* PatchPhaseLabel(EComposableCameraPatchPhase Phase)
	{
		switch (Phase)
		{
			case EComposableCameraPatchPhase::Entering: return TEXT("ENTERING");
			case EComposableCameraPatchPhase::Active:   return TEXT("ACTIVE");
			case EComposableCameraPatchPhase::Exiting:  return TEXT("EXITING");
			case EComposableCameraPatchPhase::Expired:  return TEXT("EXPIRED");
		}
		return TEXT("?");
	}

	// Spelled-out channel names joined by " | ". Returns empty when no
	// channel and no camera-change rule is enabled.
	static FString FormatPatchExpirationLine(const FComposableCameraPatchSnapshot& P)
	{
		TArray<FString, TInlineAllocator<4>> Channels;
		if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration))  Channels.Add(TEXT("Duration"));
		if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Manual))    Channels.Add(TEXT("Manual"));
		if (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Condition)) Channels.Add(TEXT("Condition"));
		if (P.bExpireOnCameraChange)
		{
			Channels.Add(TEXT("Camera Change"));
		}
		return FString::Join(Channels, TEXT(" | "));
	}

	// Row heights / paddings for the structured Patches render.
	static constexpr float KPatchIdentityRowH   = KLineH;   // identity line
	static constexpr float KPatchBarRowH        = 18.f;     // alpha or time bar row
	static constexpr float KPatchBarHeight      = 8.f;      // filled-rect thickness
	static constexpr float KPatchBarTopInset    = 5.f;      // distance from row top to bar top
	static constexpr float KPatchBarLabelGap    = 6.f;      // gap between label text and bar
	static constexpr float KPatchBarValueGap    = 8.f;      // gap between bar right edge and numeric value
	static constexpr float KPatchInterRowGap    = 2.f;      // gap between consecutive rows within one patch
	static constexpr float KPatchInterPatchGap  = 6.f;      // gap between adjacent patches
	static constexpr float KPatchStatusColumnW  = 82.f;
	static constexpr float KPatchRightInset     = 12.f;

	static bool PatchHasTimeBar(const FComposableCameraPatchSnapshot& P, EComposableCameraPatchPhase Phase)
	{
		if (Phase == EComposableCameraPatchPhase::Entering && P.EnterDuration > 0.f) return true;
		if (Phase == EComposableCameraPatchPhase::Exiting  && P.ExitDuration  > 0.f) return true;
		if (Phase == EComposableCameraPatchPhase::Active
			&& (P.ExpirationType & static_cast<uint8>(EComposableCameraPatchExpirationType::Duration))
			&& P.Duration > 0.f)
		{
			return true;
		}
		return false;
	}

	static bool PatchHasExpire(const FComposableCameraPatchSnapshot& P)
	{
		return P.ExpirationType != 0 || P.bExpireOnCameraChange;
	}

	static float ComputePatchRowHeight(const FComposableCameraPatchSnapshot& P)
	{
		const EComposableCameraPatchPhase Phase = static_cast<EComposableCameraPatchPhase>(P.Phase);
		float H = KPatchIdentityRowH
		        + KPatchInterRowGap + KPatchBarRowH; // identity + Alpha bar always
		if (PatchHasTimeBar(P, Phase)) H += KPatchInterRowGap + KPatchBarRowH;
		if (PatchHasExpire(P))         H += KPatchInterRowGap + KLineH;
		return H;
	}

	static float ComputePatchesBodyHeight(const TArray<FComposableCameraPatchSnapshot>& Snap)
	{
		if (Snap.Num() == 0)
		{
			return KLineH;
		}
		float H = 0.f;
		for (int32 i = 0; i < Snap.Num(); ++i)
		{
			if (i > 0) H += KPatchInterPatchGap;
			H += ComputePatchRowHeight(Snap[i]);
		}
		return H;
	}

	void BuildPatchesLines(const FPanelCtx& Ctx, FRegionLines& Out)
	{
		Out.bIsPatches = true;

		// Source 1: BP path: PCM->ContextStack ->ActiveDirector->PatchManager.
		// One snapshot row per patch added via UComposableCameraBlueprintLibrary::AddCameraPatch.
		const UComposableCameraContextStack* Stack = Ctx.PCM->GetContextStack();
		UComposableCameraDirector* Director = Stack ? Stack->GetActiveDirector() : nullptr;
		if (const UComposableCameraPatchManager* Manager = Director ? Director->GetPatchManager() : nullptr)
		{
			Manager->BuildDebugSnapshot(Out.PatchSnapshots);
		}
		if (const UComposableCameraPatchManager* GlobalManager = Ctx.PCM->GetGlobalPatchManager())
		{
			GlobalManager->BuildDebugSnapshot(Out.PatchSnapshots);
		}

		// Source 2: Sequencer path: query the per-class UObject hash bucket via
		// GetObjectsOfClass (O(K) instead of TObjectIterator's O(N) full GUObjectArray scan).
		if (UWorld* World = Ctx.PCM->GetWorld())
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
				if (!LSComp || !IsValid(LSComp) || LSComp->GetWorld() != World)
				{
					continue;
				}
				LSComp->BuildSequencerPatchSnapshot(Out.PatchSnapshots);
			}
		}

		Out.Title = FString::Printf(
			TEXT("Patches  [%d Tracked]"),
			Out.PatchSnapshots.Num());
		Out.PatchesBodyHeight =
			ComputePatchesBodyHeight(Out.PatchSnapshots);
	}

	/**
	 * Render a single progress bar row: "Label  [bar      ] value".
	 *
	 * Layout (left->right, pixel offsets from BarOriginX):
	 *   [0 .. LabelW)                                   . Label text
	 *   [LabelW .. BarRight)                            . Bar (bg + filled fill + outline)
	 *   [BarRight + gap .. RightX)                      . Value text, right-aligned
	 *
	 * The bar's background alpha is 0.15 and the fill alpha is 0.75. Same
	 * ratio the Stack & Tree transition row uses, so the visual weight of
	 * "how much is done" versus "total length" reads consistently.
	 */
	static void DrawPatchBarRow(
		const FPanelCtx& Ctx,
		float BarOriginX, float RowY, float RightX,
		const TCHAR* LabelText, float Progress01,
		const FString& ValueText, const FLinearColor& Hue)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont*   Font   = Ctx.BodyFont;

		const float LabelX  = BarOriginX;
		const float LabelW =
			MeasureTextWidth(Canvas, Font, TEXT("Expire"));
		const float BarX    = FMath::Min(
			LabelX + LabelW + KPatchBarLabelGap,
			RightX);
		const float ValueW  = MeasureTextWidth(Canvas, Font, ValueText);
		const float ValueX  = FMath::Clamp(
			RightX - ValueW,
			FMath::Min(BarX, RightX),
			RightX);
		const float BarRight = FMath::Max(BarX, ValueX - KPatchBarValueGap);
		const float BarW    = BarRight - BarX;

		// Label (neutral. The bar carries the phase color).
		DrawTextLineClipped(Canvas, Font, LabelText,
			LabelX, RowY + KPatchBarTopInset - 4.f,
			FMath::Min(LabelX + LabelW, RightX), CNeutral);

		// Bar body (bg + fill + outline).
		const float BarY = RowY + KPatchBarTopInset;
		const FLinearColor BarBgColor  (Hue.R, Hue.G, Hue.B, 0.15f);
		const FLinearColor BarFillColor(Hue.R, Hue.G, Hue.B, 0.75f);
		const FLinearColor BarBorderColor(Hue.R, Hue.G, Hue.B, 0.35f);
		if (BarW > 0.f)
		{
			DrawFilledRect(Canvas, FVector2D(BarX, BarY), FVector2D(BarW, KPatchBarHeight), BarBgColor);
			const float FillW = BarW * FMath::Clamp(Progress01, 0.f, 1.f);
			if (FillW > 0.f)
			{
				DrawFilledRect(Canvas, FVector2D(BarX, BarY), FVector2D(FillW, KPatchBarHeight), BarFillColor);
			}
			DrawBorder(Canvas, FVector2D(BarX, BarY), FVector2D(BarW, KPatchBarHeight), BarBorderColor, 1.f);
		}

		// Value (numeric). Right-aligned.
		DrawTextLineClipped(Canvas, Font, ValueText,
			ValueX, RowY + KPatchBarTopInset - 4.f, RightX, CNeutral);
	}

	/**
	 * Render the Patches region. For each patch:
	 *   Row A: phase + source-aware identity + layer.
	 *   Row B: "Alpha  [bar] 1.00" progress bar.
	 *   Row C: "Time   [bar] X.XX / Y.YY s". Only when a meaningful denominator
	 *          exists (Entering/EnterDuration, Exiting/ExitDuration,
	 *          Active/Duration-channel).
	 *   Row D: "Expire  Duration | Manual | Condition | Camera Change". Only when
	 *          at least one channel or the OnCameraChange flag is on.
	 *
	 * The Time bar progress semantic matches the phase's natural direction:
	 *   Entering->ElapsedInPhase / EnterDuration (fills up as it enters)
	 *   Exiting->ElapsedInPhase / ExitDuration  (fills up as it exits;
	 *               author reads "how far through the fade-out I am")
	 *   Active->ElapsedTimeActive / Duration   (fills up toward expiration)
	 */
	void DrawPatchesStructured(
		const FPanelCtx& Ctx,
		const TArray<FComposableCameraPatchSnapshot>& Snap,
		const FVector2D& BodyPos,
		const FVector2D& BodySize)
	{
		UCanvas* Canvas = Ctx.Canvas;
		UFont*   Font   = Ctx.BodyFont;
		const float RightX = BodyPos.X + BodySize.X;
		const float ContentRightX =
			FMath::Max(BodyPos.X, RightX - KPatchRightInset);
		const float MaxY = BodyPos.Y + BodySize.Y;
		float CursorY = BodyPos.Y;

		if (Snap.Num() == 0)
		{
			DrawTextLineClipped(Canvas, Font, TEXT("(None Tracked)"),
				BodyPos.X, CursorY, ContentRightX, CNeutral);
			return;
		}

		for (int32 i = 0; i < Snap.Num(); ++i)
		{
			if (i > 0) CursorY += KPatchInterPatchGap;

			const FComposableCameraPatchSnapshot& P = Snap[i];
			const EComposableCameraPatchPhase Phase = static_cast<EComposableCameraPatchPhase>(P.Phase);
			const FLinearColor Hue = PatchPhaseColor(Phase);
			const float CardHeight = ComputePatchRowHeight(P);
			if (CursorY + CardHeight > MaxY)
			{
				return;
			}

			DrawFilledRect(Canvas,
				FVector2D(BodyPos.X, CursorY),
				FVector2D(BodySize.X, CardHeight),
				Phase == EComposableCameraPatchPhase::Expired
					? CPatchExpiredBG
					: CPatchCardBG);
			DrawFilledRect(Canvas,
				FVector2D(BodyPos.X, CursorY + 1.f),
				FVector2D(3.f, CardHeight - 2.f),
				Hue);

			const float ContentX =
				FMath::Min(BodyPos.X + 8.f, ContentRightX);
			const float IdentityX =
				FMath::Min(ContentX + KPatchStatusColumnW, ContentRightX);
			const FString LayerText =
				FString::Printf(TEXT("L%d"), P.LayerIndex);
			const float LayerWidth =
				MeasureTextWidth(Canvas, Font, LayerText);
			const float LayerX = FMath::Clamp(
				ContentRightX - LayerWidth,
				IdentityX,
				ContentRightX);
			FString Identity;
			if (P.Source == EComposableCameraPatchSource::Sequencer)
			{
				Identity = FString::Printf(
					TEXT("%s  [SEQ | %s]"),
					*P.AssetName,
					*P.HostActorName);
			}
			else
			{
				Identity = FString::Printf(TEXT("%s  [BP]"), *P.AssetName);
			}
			DrawTextLineClipped(Canvas, Font, PatchPhaseLabel(Phase),
				ContentX, CursorY, IdentityX - 4.f, Hue);
			DrawTextLineClipped(Canvas, Font, Identity,
				IdentityX, CursorY, LayerX - 6.f, CValue);
			DrawTextLineClipped(Canvas, Font, LayerText,
				LayerX, CursorY, ContentRightX, Hue);
			CursorY += KPatchIdentityRowH;

			// Row B: Alpha bar (always).
			const float BarOriginX = IdentityX;
			CursorY += KPatchInterRowGap;
			DrawPatchBarRow(Ctx, BarOriginX, CursorY, ContentRightX,
				TEXT("Alpha"), P.Alpha, FString::Printf(TEXT("%.2f"), P.Alpha), Hue);
			CursorY += KPatchBarRowH;

			// Row C: Time bar (conditional).
			if (PatchHasTimeBar(P, Phase))
			{
				CursorY += KPatchInterRowGap;
				float Elapsed = 0.f, Total = 0.f;
				if (Phase == EComposableCameraPatchPhase::Entering)
				{
					Elapsed = P.ElapsedInPhase; Total = P.EnterDuration;
				}
				else if (Phase == EComposableCameraPatchPhase::Exiting)
				{
					Elapsed = P.ElapsedInPhase; Total = P.ExitDuration;
				}
				else // Active + Duration channel
				{
					Elapsed = P.ElapsedTimeActive; Total = P.Duration;
				}
				const float TimeProgress = Total > 0.f
					? FMath::Clamp(Elapsed / Total, 0.f, 1.f) : 0.f;
				DrawPatchBarRow(Ctx, BarOriginX, CursorY, ContentRightX,
					TEXT("Time"), TimeProgress,
					FString::Printf(TEXT("%.2f / %.2f s"), Elapsed, Total), Hue);
				CursorY += KPatchBarRowH;
			}

			// Row D: Expire (conditional).
			if (PatchHasExpire(P))
			{
				CursorY += KPatchInterRowGap;
				const float ExpireLabelW =
					MeasureTextWidth(Canvas, Font, TEXT("Expire"));
				const float ExpireValueX = FMath::Min(
					BarOriginX + ExpireLabelW + 10.f,
					ContentRightX);
				DrawTextLineClipped(Canvas, Font, TEXT("Expire"),
					BarOriginX, CursorY,
					ExpireValueX - 3.f, CLabel);
				DrawTextLineClipped(Canvas, Font,
					FormatPatchExpirationLine(P),
					ExpireValueX, CursorY,
					ContentRightX, CNeutral);
				CursorY += KLineH;
			}
		}
	}
} // namespace ComposableCameraDebugPanelPrivate

#endif // !UE_BUILD_SHIPPING
