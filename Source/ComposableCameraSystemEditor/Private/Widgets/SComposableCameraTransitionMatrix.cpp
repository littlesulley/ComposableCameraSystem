// Copyright 2026 Sulley. All Rights Reserved.

#include "Widgets/SComposableCameraTransitionMatrix.h"

#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Modules/ModuleManager.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Transitions/ComposableCameraSmoothTransition.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SComposableCameraTransitionMatrix"

namespace
{
	FString ShortTransitionName(const UComposableCameraTransitionBase* Transition)
	{
		if (!Transition)
		{
			return TEXT("Cut");
		}
		FString Name = Transition->GetClass()->GetName();
		Name.RemoveFromStart(TEXT("ComposableCamera"));
		Name.RemoveFromEnd(TEXT("Transition"));
		Name.RemoveFromEnd(TEXT("_C"));
		if (Name.IsEmpty())
		{
			Name = Transition->GetClass()->GetDisplayNameText().ToString();
		}
		return FString::Printf(TEXT("%s %.2fs"), *Name, Transition->GetTransitionTime());
	}

	FLinearColor ColorForEvaluation(
		const FComposableCameraTransitionPairEvaluation& Eval,
		bool bSameDiagonal,
		bool bIsSelectedRule)
	{
		if (bIsSelectedRule)
		{
			return FLinearColor(0.08f, 0.38f, 0.72f, 1.0f);
		}
		if (Eval.HasConflictWarning())
		{
			return FLinearColor(0.45f, 0.26f, 0.05f, 0.95f);
		}
		switch (Eval.ResolutionSource)
		{
		case EComposableCameraTransitionResolutionSource::ExplicitTableEntry:
			return (Eval.WinningScore >= 6)
				? FLinearColor(0.08f, 0.28f, 0.24f, 0.95f)
				: FLinearColor(0.24f, 0.16f, 0.36f, 0.95f);
		case EComposableCameraTransitionResolutionSource::SourceExitFallback:
			return FLinearColor(0.22f, 0.24f, 0.14f, 0.85f);
		case EComposableCameraTransitionResolutionSource::TargetEnterFallback:
			return FLinearColor(0.14f, 0.22f, 0.28f, 0.85f);
		case EComposableCameraTransitionResolutionSource::HardCut:
		default:
			return bSameDiagonal
				? FLinearColor(0.08f, 0.08f, 0.09f, 0.55f)
				: FLinearColor(0.13f, 0.13f, 0.15f, 0.85f);
		}
	}
}

void SComposableCameraTransitionMatrix::Construct(const FArguments& InArgs)
{
	WeakTable = InArgs._TransitionTable;
	OnRuleSelected = InArgs._OnRuleSelected;

	const TWeakPtr<SComposableCameraTransitionMatrix> WeakSelf = SharedThis(this);

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(8.f)
		[
			SNew(SVerticalBox)

			// Toolbar & Filter Row
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, 6.f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				.MaxWidth(300.f)
				.VAlign(VAlign_Center)
				[
					SNew(SSearchBox)
					.HintText(LOCTEXT("FilterCamerasHint", "Filter camera types..."))
					.OnTextChanged_Lambda([WeakSelf](const FText& NewText)
					{
						if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
						{
							Self->CameraFilterText = NewText.ToString().TrimStartAndEnd();
							Self->RebuildMatrix();
						}
					})
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(12.f, 0.f, 0.f, 0.f)
				[
					SNew(SCheckBox)
					.IsChecked_Lambda([WeakSelf]()
					{
						const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin();
						return (Self.IsValid() && Self->bIncludeAllProjectCameraTypes)
							? ECheckBoxState::Checked
							: ECheckBoxState::Unchecked;
					})
					.OnCheckStateChanged_Lambda([WeakSelf](ECheckBoxState NewState)
					{
						if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
						{
							Self->bIncludeAllProjectCameraTypes = (NewState == ECheckBoxState::Checked);
							Self->RebuildMatrix();
						}
					})
					[
						SNew(STextBlock)
						.Text(LOCTEXT("IncludeAllProjectCameras", "Include All Project Camera Types"))
						.ToolTipText(LOCTEXT("IncludeAllProjectCamerasTip", "Include every UComposableCameraTypeAsset in the project Asset Registry, not only camera types already referenced by this table."))
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(12.f, 0.f, 0.f, 0.f)
				[
					SNew(SButton)
					.Text(LOCTEXT("RefreshMatrixBtn", "Refresh"))
					.OnClicked_Lambda([WeakSelf]()
					{
						if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
						{
							Self->RebuildMatrix();
						}
						return FReply::Handled();
					})
				]
			]

			// Diagnostics Banner
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, 8.f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor_Lambda([WeakSelf]()
				{
					const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin();
					return (Self.IsValid() && Self->bHasAnyDiagnosticWarning)
						? FLinearColor(0.38f, 0.22f, 0.04f, 0.9f)
						: FLinearColor(0.10f, 0.18f, 0.24f, 0.85f);
				})
				.Padding(FMargin(10.f, 5.f))
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.ColorAndOpacity(FLinearColor::White)
					.AutoWrapText(true)
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin();
						return Self.IsValid() ? Self->DiagnosticSummaryText : FText::GetEmpty();
					})
				]
			]

			// Legend Row
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, 6.f)
			[
				SNew(STextBlock)
				.Font(FCoreStyle::GetDefaultFontStyle("Regular", 8))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Text(LOCTEXT("MatrixLegend", "Rows = Source Camera  |  Columns = Target Camera  |  Scores: Exact+Tag [4] > Exact [3] > Tag [2] > * Any [1] (Pair Total 2..8)  |  Click cell to select or create rule"))
			]

			// Scrollable 2D Matrix Grid
			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				SNew(SScrollBox)
				.Orientation(Orient_Vertical)

				+ SScrollBox::Slot()
				[
					SNew(SScrollBox)
					.Orientation(Orient_Horizontal)

					+ SScrollBox::Slot()
					[
						SAssignNew(MatrixGrid, SGridPanel)
					]
				]
			]
		]
	];

	RebuildMatrix();
}

void SComposableCameraTransitionMatrix::SetSelectedEntryIndex(int32 InEntryIndex)
{
	if (SelectedEntryIndex != InEntryIndex)
	{
		SelectedEntryIndex = InEntryIndex;
		RebuildMatrix();
	}
}

void SComposableCameraTransitionMatrix::GatherEndpoints(TArray<FCameraEndpointItem>& OutEndpoints) const
{
	OutEndpoints.Reset();

	const UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	if (!Table)
	{
		return;
	}

	TSet<UComposableCameraTypeAsset*> UniqueAssets;
	auto TryCollectSoftSlot = [&](const TSoftObjectPtr<UComposableCameraTypeAsset>& Slot)
	{
		if (Slot.IsNull())
		{
			return;
		}
		UComposableCameraTypeAsset* Asset = Slot.Get();
		if (!Asset)
		{
			Asset = Slot.LoadSynchronous();
		}
		if (IsValid(Asset))
		{
			UniqueAssets.Add(Asset);
		}
	};

	for (const FComposableCameraTransitionTableEntry& Entry : Table->Entries)
	{
		TryCollectSoftSlot(Entry.SourceTypeAsset);
		TryCollectSoftSlot(Entry.TargetTypeAsset);
	}

	if (bIncludeAllProjectCameraTypes)
	{
		IAssetRegistry& Registry = FModuleManager::LoadModuleChecked<FAssetRegistryModule>(TEXT("AssetRegistry")).Get();
		TArray<FAssetData> FoundAssets;
		Registry.GetAssetsByClass(UComposableCameraTypeAsset::StaticClass()->GetClassPathName(), FoundAssets, /*bSearchSubClasses=*/true);
		for (const FAssetData& Data : FoundAssets)
		{
			if (UComposableCameraTypeAsset* Loaded = Cast<UComposableCameraTypeAsset>(Data.GetAsset()))
			{
				if (!Loaded->IsA<UComposableCameraPatchTypeAsset>())
				{
					UniqueAssets.Add(Loaded);
				}
			}
		}
	}

	TArray<UComposableCameraTypeAsset*> SortedAssets = UniqueAssets.Array();
	SortedAssets.Sort([](const UComposableCameraTypeAsset& A, const UComposableCameraTypeAsset& B)
	{
		return A.GetName() < B.GetName();
	});

	for (UComposableCameraTypeAsset* Asset : SortedAssets)
	{
		if (!CameraFilterText.IsEmpty() && !Asset->GetName().Contains(CameraFilterText, ESearchCase::IgnoreCase))
		{
			continue;
		}
		FCameraEndpointItem Item;
		Item.Asset = Asset;
		Item.ShortName = Asset->GetName();
		Item.FullPath = Asset->GetPathName();
		Item.bIsAnyWildcard = false;
		OutEndpoints.Add(MoveTemp(Item));
	}

	// Always include `* Any` wildcard endpoint at the end
	FCameraEndpointItem Wildcard;
	Wildcard.Asset = nullptr;
	Wildcard.ShortName = TEXT("* Any");
	Wildcard.FullPath = TEXT("Wildcard (bMatchAnySource / bMatchAnyTarget)");
	Wildcard.bIsAnyWildcard = true;
	OutEndpoints.Add(MoveTemp(Wildcard));
}

void SComposableCameraTransitionMatrix::RebuildMatrix()
{
	if (!MatrixGrid.IsValid())
	{
		return;
	}

	MatrixGrid->ClearChildren();
	CachedConflictCellCount = 0;
	CachedIncompleteRuleCount = 0;
	bHasAnyDiagnosticWarning = false;

	UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	if (!Table)
	{
		DiagnosticSummaryText = LOCTEXT("NoTableBound", "No Transition Table bound.");
		return;
	}

	for (const FComposableCameraTransitionTableEntry& Entry : Table->Entries)
	{
		const bool bMissingSrc = !Entry.bMatchAnySource && Entry.SourceTypeAsset.IsNull() && Entry.SourceTagQuery.IsEmpty();
		const bool bMissingDst = !Entry.bMatchAnyTarget && Entry.TargetTypeAsset.IsNull() && Entry.TargetTagQuery.IsEmpty();
		const bool bMissingTrans = !Entry.Transition && Entry.TransitionPreset.IsNull();
		if (bMissingSrc || bMissingDst || bMissingTrans)
		{
			++CachedIncompleteRuleCount;
		}
	}

	TArray<FCameraEndpointItem> Endpoints;
	GatherEndpoints(Endpoints);

	const FSlateFontInfo HeaderFont = FCoreStyle::GetDefaultFontStyle("Bold", 8);

	// Corner Cell (0, 0)
	MatrixGrid->AddSlot(0, 0)
	.Padding(2.f)
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
		.BorderBackgroundColor(FLinearColor(0.07f, 0.07f, 0.08f, 1.0f))
		.Padding(FMargin(8.f, 6.f))
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(LOCTEXT("CornerHeader", "Source \\ Target"))
			.Font(HeaderFont)
			.ColorAndOpacity(FStyleColors::ForegroundHeader)
		]
	];

	// Column Headers (Target)
	for (int32 ColIdx = 0; ColIdx < Endpoints.Num(); ++ColIdx)
	{
		const FCameraEndpointItem& TargetItem = Endpoints[ColIdx];
		MatrixGrid->AddSlot(ColIdx + 1, 0)
		.Padding(2.f)
		[
			SNew(SBox)
			.MinDesiredWidth(135.f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor(TargetItem.bIsAnyWildcard
					? FLinearColor(0.18f, 0.12f, 0.24f, 1.0f)
					: FLinearColor(0.10f, 0.11f, 0.13f, 1.0f))
				.Padding(FMargin(6.f, 6.f))
				.HAlign(HAlign_Center)
				.VAlign(VAlign_Center)
				.ToolTipText(FText::FromString(FString::Printf(TEXT("Target: %s"), *TargetItem.FullPath)))
				[
					SNew(STextBlock)
					.Text(FText::FromString(FString::Printf(TEXT("-> %s"), *TargetItem.ShortName)))
					.Font(HeaderFont)
					.ColorAndOpacity(FLinearColor::White)
				]
			]
		];
	}

	// Rows (Source) + Evaluated Cells
	for (int32 RowIdx = 0; RowIdx < Endpoints.Num(); ++RowIdx)
	{
		const FCameraEndpointItem& SourceItem = Endpoints[RowIdx];

		MatrixGrid->AddSlot(0, RowIdx + 1)
		.Padding(2.f)
		[
			SNew(SBox)
			.MinDesiredWidth(150.f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor(SourceItem.bIsAnyWildcard
					? FLinearColor(0.18f, 0.12f, 0.24f, 1.0f)
					: FLinearColor(0.10f, 0.11f, 0.13f, 1.0f))
				.Padding(FMargin(8.f, 6.f))
				.VAlign(VAlign_Center)
				.ToolTipText(FText::FromString(FString::Printf(TEXT("Source: %s"), *SourceItem.FullPath)))
				[
					SNew(STextBlock)
					.Text(FText::FromString(SourceItem.ShortName))
					.Font(HeaderFont)
					.ColorAndOpacity(FLinearColor::White)
				]
			]
		];

		for (int32 ColIdx = 0; ColIdx < Endpoints.Num(); ++ColIdx)
		{
			MatrixGrid->AddSlot(ColIdx + 1, RowIdx + 1)
			.Padding(2.f)
			[
				BuildCellWidget(SourceItem, Endpoints[ColIdx])
			];
		}
	}

	bHasAnyDiagnosticWarning = (CachedConflictCellCount > 0 || CachedIncompleteRuleCount > 0);
	if (bHasAnyDiagnosticWarning)
	{
		DiagnosticSummaryText = FText::Format(
			LOCTEXT("DiagWarnFmt", "⚠ {0} Rules  |  {1} Equal-Score / Empty-Rule Cell Warnings  |  {2} Incomplete Rules (hover highlighted cells for details)"),
			FText::AsNumber(Table->Entries.Num()),
			FText::AsNumber(CachedConflictCellCount),
			FText::AsNumber(CachedIncompleteRuleCount));
	}
	else
	{
		DiagnosticSummaryText = FText::Format(
			LOCTEXT("DiagOkFmt", "✓ {0} Rules  |  {1} Camera Endpoints  |  0 Shadowing Conflicts"),
			FText::AsNumber(Table->Entries.Num()),
			FText::AsNumber(FMath::Max(0, Endpoints.Num() - 1)));
	}
}

TSharedRef<SWidget> SComposableCameraTransitionMatrix::BuildCellWidget(
	const FCameraEndpointItem& RowSource,
	const FCameraEndpointItem& ColTarget)
{
	const UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	UComposableCameraTypeAsset* SrcAsset = RowSource.Asset.Get();
	UComposableCameraTypeAsset* DstAsset = ColTarget.Asset.Get();

	const bool bBothAny = RowSource.bIsAnyWildcard && ColTarget.bIsAnyWildcard;
	const bool bSameConcreteDiagonal = !RowSource.bIsAnyWildcard && !ColTarget.bIsAnyWildcard && SrcAsset == DstAsset;

	FComposableCameraTransitionPairEvaluation Eval;
	if (Table)
	{
		if (bBothAny)
		{
			// Special `* Any -> * Any` cell: check entries where both bMatchAnySource && bMatchAnyTarget are true
			for (int32 Idx = 0; Idx < Table->Entries.Num(); ++Idx)
			{
				const FComposableCameraTransitionTableEntry& Entry = Table->Entries[Idx];
				if (Entry.bMatchAnySource && Entry.bMatchAnyTarget)
				{
					if (UComposableCameraTransitionBase* Trans = Entry.ResolveEntryTransition())
					{
						if (Eval.WinningEntryIndex == INDEX_NONE)
						{
							Eval.WinningEntryIndex = Idx;
							Eval.WinningScore = 2;
							Eval.ResolvedTransition = Trans;
							Eval.ResolutionSource = EComposableCameraTransitionResolutionSource::ExplicitTableEntry;
						}
						else
						{
							Eval.ShadowedEqualScoreEntryIndices.Add(Idx);
						}
					}
					else
					{
						Eval.SkippedEmptyTransitionEntryIndices.Add(Idx);
					}
				}
			}
		}
		else
		{
			Eval = Table->EvaluatePairDetailed(SrcAsset, DstAsset);
		}
	}

	if (Eval.HasConflictWarning())
	{
		++CachedConflictCellCount;
	}

	const bool bIsSelected = (Eval.WinningEntryIndex != INDEX_NONE && Eval.WinningEntryIndex == SelectedEntryIndex);
	const FLinearColor CellBg = ColorForEvaluation(Eval, bSameConcreteDiagonal, bIsSelected);

	FString MainLine = ShortTransitionName(Eval.ResolvedTransition);
	FString BadgeLine;
	switch (Eval.ResolutionSource)
	{
	case EComposableCameraTransitionResolutionSource::ExplicitTableEntry:
		BadgeLine = Eval.bMatchedViaReverseDirection
			? FString::Printf(TEXT("#%d [↔ %d]"), Eval.WinningEntryIndex, Eval.WinningScore)
			: FString::Printf(TEXT("#%d [%d]"), Eval.WinningEntryIndex, Eval.WinningScore);
		break;
	case EComposableCameraTransitionResolutionSource::SourceExitFallback:
		BadgeLine = TEXT("Fallback: Src.Exit");
		break;
	case EComposableCameraTransitionResolutionSource::TargetEnterFallback:
		BadgeLine = TEXT("Fallback: Dst.Enter");
		break;
	case EComposableCameraTransitionResolutionSource::HardCut:
	default:
		MainLine = bSameConcreteDiagonal ? TEXT("—") : TEXT("Hard Cut");
		BadgeLine = bSameConcreteDiagonal ? TEXT("Same Camera") : TEXT("No Rule");
		break;
	}

	if (Eval.HasConflictWarning())
	{
		MainLine = TEXT("⚠ ") + MainLine;
	}

	// Build rich diagnostic tooltip
	FString TooltipStr = FString::Printf(TEXT("%s  ->  %s\nResult: %s (%s)"),
		*RowSource.ShortName, *ColTarget.ShortName, *MainLine, *BadgeLine);
	if (Eval.WinningEntryIndex != INDEX_NONE && Table && Table->Entries.IsValidIndex(Eval.WinningEntryIndex))
	{
		TooltipStr += FString::Printf(TEXT("\nWinning Rule [%d]: %s (Score %d)"),
			Eval.WinningEntryIndex,
			*Table->Entries[Eval.WinningEntryIndex].DisplayTitle,
			Eval.WinningScore);
	}
	if (!Eval.ShadowedEqualScoreEntryIndices.IsEmpty())
	{
		TArray<FString> IndicesStr;
		for (int32 ShadowIdx : Eval.ShadowedEqualScoreEntryIndices)
		{
			IndicesStr.Add(FString::Printf(TEXT("#%d"), ShadowIdx));
		}
		TooltipStr += FString::Printf(
			TEXT("\n⚠ CONFLICT: Equal-score rules [%s] also scored %d and are silently shadowed by rule #%d!"),
			*FString::Join(IndicesStr, TEXT(", ")),
			Eval.WinningScore,
			Eval.WinningEntryIndex);
	}
	if (!Eval.SkippedEmptyTransitionEntryIndices.IsEmpty())
	{
		TArray<FString> EmptyStr;
		for (int32 EmptyIdx : Eval.SkippedEmptyTransitionEntryIndices)
		{
			EmptyStr.Add(FString::Printf(TEXT("#%d"), EmptyIdx));
		}
		TooltipStr += FString::Printf(
			TEXT("\n⚠ EMPTY RULE: Matching rule(s) [%s] have neither inline Transition nor TransitionPreset!"),
			*FString::Join(EmptyStr, TEXT(", ")));
	}
	TooltipStr += TEXT("\n\nLeft-click: Select rule (or create if empty)  |  Right-click: Rule actions");

	const TWeakPtr<SComposableCameraTransitionMatrix> WeakSelf = SharedThis(this);
	const FCameraEndpointItem CapturedSrc = RowSource;
	const FCameraEndpointItem CapturedDst = ColTarget;
	const FComposableCameraTransitionPairEvaluation CapturedEval = Eval;

	return SNew(SBox)
		.MinDesiredWidth(135.f)
		.MinDesiredHeight(44.f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
			.BorderBackgroundColor(CellBg)
			.Padding(FMargin(6.f, 4.f))
			.ToolTipText(FText::FromString(TooltipStr))
			.OnMouseButtonDown_Lambda([WeakSelf, CapturedSrc, CapturedDst, CapturedEval](const FGeometry&, const FPointerEvent& MouseEvent) -> FReply
			{
				const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin();
				if (!Self.IsValid())
				{
					return FReply::Unhandled();
				}
				if (MouseEvent.GetEffectingButton() == EKeys::RightMouseButton)
				{
					Self->OpenCellActionMenu(CapturedSrc, CapturedDst, CapturedEval);
					return FReply::Handled();
				}
				if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton)
				{
					if (CapturedEval.WinningEntryIndex != INDEX_NONE)
					{
						Self->SelectedEntryIndex = CapturedEval.WinningEntryIndex;
						Self->OnRuleSelected.ExecuteIfBound(CapturedEval.WinningEntryIndex);
						Self->RebuildMatrix();
					}
					else
					{
						Self->OpenCellActionMenu(CapturedSrc, CapturedDst, CapturedEval);
					}
					return FReply::Handled();
				}
				return FReply::Unhandled();
			})
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				[
					SNew(STextBlock)
					.Text(FText::FromString(MainLine))
					.Font(FCoreStyle::GetDefaultFontStyle("Bold", 8))
					.ColorAndOpacity(FLinearColor::White)
				]

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 2.f, 0.f, 0.f)
				[
					SNew(STextBlock)
					.Text(FText::FromString(BadgeLine))
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 7))
					.ColorAndOpacity(FLinearColor(0.82f, 0.85f, 0.90f, 0.85f))
				]
			]
		];
}

void SComposableCameraTransitionMatrix::OpenCellActionMenu(
	const FCameraEndpointItem& RowSource,
	const FCameraEndpointItem& ColTarget,
	const FComposableCameraTransitionPairEvaluation& Eval)
{
	if (!FSlateApplication::IsInitialized())
	{
		return;
	}

	const TWeakPtr<SComposableCameraTransitionMatrix> WeakSelf = SharedThis(this);
	const TWeakObjectPtr<UComposableCameraTypeAsset> WeakSrc = RowSource.Asset;
	const TWeakObjectPtr<UComposableCameraTypeAsset> WeakDst = ColTarget.Asset;
	const bool bAnySrc = RowSource.bIsAnyWildcard;
	const bool bAnyDst = ColTarget.bIsAnyWildcard;
	const int32 WinIdx = Eval.WinningEntryIndex;

	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/true, nullptr);

	if (WinIdx != INDEX_NONE)
	{
		MenuBuilder.BeginSection("ExistingRule", FText::Format(LOCTEXT("RuleSectionFmt", "Winning Rule #{0}"), FText::AsNumber(WinIdx)));

		MenuBuilder.AddMenuEntry(
			FText::Format(LOCTEXT("FocusRuleEntry", "Select Rule #{0} in Details"), FText::AsNumber(WinIdx)),
			LOCTEXT("FocusRuleEntryTip", "Highlight and focus this entry in the Transition Table Details view."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([WeakSelf, WinIdx]()
			{
				if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
				{
					Self->SelectedEntryIndex = WinIdx;
					Self->OnRuleSelected.ExecuteIfBound(WinIdx);
					Self->RebuildMatrix();
				}
			})));

		MenuBuilder.AddMenuEntry(
			LOCTEXT("ToggleBidirectionalEntry", "Toggle Bidirectional (<->)"),
			LOCTEXT("ToggleBidirectionalEntryTip", "Toggle bBidirectional on the winning rule."),
			FSlateIcon(),
			FUIAction(FExecuteAction::CreateLambda([WeakSelf, WinIdx]()
			{
				if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
				{
					Self->ToggleRuleBidirectional(WinIdx);
				}
			})));

		MenuBuilder.AddMenuEntry(
			FText::Format(LOCTEXT("DeleteRuleEntry", "Delete Rule #{0}"), FText::AsNumber(WinIdx)),
			LOCTEXT("DeleteRuleEntryTip", "Remove this rule from the Transition Table."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Delete"),
			FUIAction(FExecuteAction::CreateLambda([WeakSelf, WinIdx]()
			{
				if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
				{
					Self->DeleteRule(WinIdx);
				}
			})));

		MenuBuilder.EndSection();
	}

	MenuBuilder.BeginSection("CreateRule", LOCTEXT("CreateRuleSection", "Create New Rule"));

	MenuBuilder.AddMenuEntry(
		FText::Format(LOCTEXT("CreateDirectedFmt", "Create Rule: {0} -> {1}"),
			FText::FromString(RowSource.ShortName), FText::FromString(ColTarget.ShortName)),
		LOCTEXT("CreateDirectedTip", "Append a new directed rule initialized with a default 0.4s Smooth Transition."),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Plus"),
		FUIAction(FExecuteAction::CreateLambda([WeakSelf, WeakSrc, bAnySrc, WeakDst, bAnyDst]()
		{
			if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
			{
				Self->CreateNewRule(WeakSrc.Get(), bAnySrc, WeakDst.Get(), bAnyDst, /*bBidirectional=*/false);
			}
		})));

	if (!bAnySrc && !bAnyDst && WeakSrc.Get() != WeakDst.Get())
	{
		MenuBuilder.AddMenuEntry(
			FText::Format(LOCTEXT("CreateBidirFmt", "Create Bidirectional Rule: {0} <-> {1}"),
				FText::FromString(RowSource.ShortName), FText::FromString(ColTarget.ShortName)),
			LOCTEXT("CreateBidirTip", "Append a new bidirectional rule matching both A -> B and B -> A."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Plus"),
			FUIAction(FExecuteAction::CreateLambda([WeakSelf, WeakSrc, WeakDst]()
			{
				if (const TSharedPtr<SComposableCameraTransitionMatrix> Self = WeakSelf.Pin())
				{
					Self->CreateNewRule(WeakSrc.Get(), /*bAnySource=*/false, WeakDst.Get(), /*bAnyTarget=*/false, /*bBidirectional=*/true);
				}
			})));
	}

	MenuBuilder.EndSection();

	FSlateApplication::Get().PushMenu(
		AsShared(),
		FWidgetPath(),
		MenuBuilder.MakeWidget(),
		FSlateApplication::Get().GetCursorPos(),
		FPopupTransitionEffect(FPopupTransitionEffect::ContextMenu));
}

int32 SComposableCameraTransitionMatrix::CreateNewRule(
	UComposableCameraTypeAsset* Source,
	bool bAnySource,
	UComposableCameraTypeAsset* Target,
	bool bAnyTarget,
	bool bBidirectional)
{
	UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	if (!Table)
	{
		return INDEX_NONE;
	}
	if (!bAnySource && !Source)
	{
		return INDEX_NONE;
	}
	if (!bAnyTarget && !Target)
	{
		return INDEX_NONE;
	}

	const FScopedTransaction Transaction(LOCTEXT("CreateTransitionRuleTx", "Create Transition Table Rule"));
	Table->Modify();

	FComposableCameraTransitionTableEntry NewEntry;
	NewEntry.bMatchAnySource = bAnySource;
	NewEntry.SourceTypeAsset = bAnySource ? nullptr : Source;
	NewEntry.bMatchAnyTarget = bAnyTarget;
	NewEntry.TargetTypeAsset = bAnyTarget ? nullptr : Target;
	NewEntry.bBidirectional = bBidirectional;

	UComposableCameraSmoothTransition* DefaultSmooth = NewObject<UComposableCameraSmoothTransition>(
		Table, NAME_None, RF_Transactional);
	DefaultSmooth->SetTransitionTime(0.4f);
	NewEntry.Transition = DefaultSmooth;
	NewEntry.UpdateDisplayTitle();

	const int32 NewIdx = Table->Entries.Add(MoveTemp(NewEntry));
	Table->MarkPackageDirty();

	SelectedEntryIndex = NewIdx;
	OnRuleSelected.ExecuteIfBound(NewIdx);
	RebuildMatrix();
	return NewIdx;
}

void SComposableCameraTransitionMatrix::ToggleRuleBidirectional(int32 EntryIndex)
{
	UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	if (!Table || !Table->Entries.IsValidIndex(EntryIndex))
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("ToggleBidirectionalTx", "Toggle Transition Rule Bidirectional"));
	Table->Modify();
	Table->Entries[EntryIndex].bBidirectional = !Table->Entries[EntryIndex].bBidirectional;
	Table->Entries[EntryIndex].UpdateDisplayTitle();
	Table->MarkPackageDirty();
	RebuildMatrix();
}

void SComposableCameraTransitionMatrix::DeleteRule(int32 EntryIndex)
{
	UComposableCameraTransitionTableDataAsset* Table = WeakTable.Get();
	if (!Table || !Table->Entries.IsValidIndex(EntryIndex))
	{
		return;
	}

	const FScopedTransaction Transaction(LOCTEXT("DeleteTransitionRuleTx", "Delete Transition Table Rule"));
	Table->Modify();
	Table->Entries.RemoveAt(EntryIndex);
	Table->MarkPackageDirty();

	if (SelectedEntryIndex == EntryIndex)
	{
		SelectedEntryIndex = INDEX_NONE;
	}
	else if (SelectedEntryIndex > EntryIndex)
	{
		--SelectedEntryIndex;
	}
	OnRuleSelected.ExecuteIfBound(SelectedEntryIndex);
	RebuildMatrix();
}

#if WITH_DEV_AUTOMATION_TESTS
int32 SComposableCameraTransitionMatrix::CreateRuleForPairForTesting(
	UComposableCameraTypeAsset* Source,
	UComposableCameraTypeAsset* Target,
	bool bBidirectional)
{
	return CreateNewRule(Source, Source == nullptr, Target, Target == nullptr, bBidirectional);
}
#endif

#undef LOCTEXT_NAMESPACE
