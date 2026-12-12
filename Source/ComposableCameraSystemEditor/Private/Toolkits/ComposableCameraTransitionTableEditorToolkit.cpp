// Copyright 2026 Sulley. All Rights Reserved.

#include "Toolkits/ComposableCameraTransitionTableEditorToolkit.h"

#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "Editor.h"
#include "Framework/Docking/LayoutExtender.h"
#include "IDetailsView.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "Styling/AppStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SComposableCameraTransitionMatrix.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraTransitionTableEditorToolkit"

const FName FComposableCameraTransitionTableEditorToolkit::MatrixTabId(TEXT("ComposableCameraTransitionTable_Matrix"));
const FName FComposableCameraTransitionTableEditorToolkit::DetailsTabId(TEXT("ComposableCameraTransitionTable_Details"));

FComposableCameraTransitionTableEditorToolkit::FComposableCameraTransitionTableEditorToolkit(UAssetEditor* InAssetEditor)
	: FBaseAssetToolkit(InAssetEditor)
{
	StandaloneDefaultLayout = FTabManager::NewLayout("ComposableCameraTransitionTableEditor_Layout_v1")
		->AddArea
		(
			FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Horizontal)
			->Split
			(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.62f)
				->AddTab(MatrixTabId, ETabState::OpenedTab)
			)
			->Split
			(
				FTabManager::NewStack()
				->SetSizeCoefficient(0.38f)
				->AddTab(DetailsTabId, ETabState::OpenedTab)
			)
		);
}

FComposableCameraTransitionTableEditorToolkit::~FComposableCameraTransitionTableEditorToolkit()
{
	if (GEditor)
	{
		GEditor->UnregisterForUndo(this);
	}
	if (TableDetailsView.IsValid())
	{
		if (DetailsChangedHandle.IsValid())
		{
			TableDetailsView->OnFinishedChangingProperties().Remove(DetailsChangedHandle);
			DetailsChangedHandle.Reset();
		}
		TableDetailsView->OnFinishedChangingProperties().RemoveAll(this);
	}
}

void FComposableCameraTransitionTableEditorToolkit::SetTransitionTable(UComposableCameraTransitionTableDataAsset* InTable)
{
	TransitionTable = InTable;
}

void FComposableCameraTransitionTableEditorToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	FAssetEditorToolkit::RegisterTabSpawners(InTabManager);

	const TSharedRef<FWorkspaceItem> LocalWorkspaceMenuCategory =
		InTabManager->AddLocalWorkspaceMenuCategory(LOCTEXT("WorkspaceMenu_TransitionTableEditor", "Camera Transition Table Editor"));

	InTabManager->RegisterTabSpawner(MatrixTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTransitionTableEditorToolkit::SpawnTab_Matrix))
		.SetDisplayName(LOCTEXT("MatrixTab", "Routing Matrix"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Viewports"));

	InTabManager->RegisterTabSpawner(DetailsTabId,
		FOnSpawnTab::CreateSP(this, &FComposableCameraTransitionTableEditorToolkit::SpawnTab_Details))
		.SetDisplayName(LOCTEXT("DetailsTab", "Rules & Details"))
		.SetGroup(LocalWorkspaceMenuCategory)
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Details"));
}

void FComposableCameraTransitionTableEditorToolkit::UnregisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	InTabManager->UnregisterTabSpawner(MatrixTabId);
	InTabManager->UnregisterTabSpawner(DetailsTabId);
	FAssetEditorToolkit::UnregisterTabSpawners(InTabManager);
}

void FComposableCameraTransitionTableEditorToolkit::CreateWidgets()
{
	RegisterToolbar();
	LayoutExtender = MakeShared<FLayoutExtender>();

	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	FDetailsViewArgs DetailsArgs;
	DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
	DetailsArgs.bHideSelectionTip = true;
	DetailsArgs.bAllowSearch = true;

	TableDetailsView = PropertyModule.CreateDetailView(DetailsArgs);
	DetailsView = TableDetailsView;
	DetailsChangedHandle = TableDetailsView->OnFinishedChangingProperties().AddRaw(
		this, &FComposableCameraTransitionTableEditorToolkit::OnDetailsPropertyChanged);

	if (UComposableCameraTransitionTableDataAsset* Table = TransitionTable.Get())
	{
		TableDetailsView->SetObject(Table);
	}
}

void FComposableCameraTransitionTableEditorToolkit::PostInitAssetEditor()
{
	FBaseAssetToolkit::PostInitAssetEditor();
	if (GEditor)
	{
		GEditor->RegisterForUndo(this);
	}
}

TSharedRef<SDockTab> FComposableCameraTransitionTableEditorToolkit::SpawnTab_Matrix(const FSpawnTabArgs& /*Args*/)
{
	MatrixWidget = SNew(SComposableCameraTransitionMatrix)
		.TransitionTable(TransitionTable.Get())
		.OnRuleSelected(this, &FComposableCameraTransitionTableEditorToolkit::OnMatrixRuleSelected);

	return SNew(SDockTab)
		.Label(LOCTEXT("MatrixTabLabel", "Routing Matrix"))
		[
			MatrixWidget.ToSharedRef()
		];
}

TSharedRef<SDockTab> FComposableCameraTransitionTableEditorToolkit::SpawnTab_Details(const FSpawnTabArgs& /*Args*/)
{
	const TWeakPtr<FComposableCameraTransitionTableEditorToolkit> WeakSelf = SharedThis(this);

	return SNew(SDockTab)
		.Label(LOCTEXT("DetailsTabLabel", "Rules & Details"))
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor(FLinearColor(0.08f, 0.24f, 0.42f, 0.9f))
				.Padding(FMargin(8.f, 5.f))
				.Visibility_Lambda([WeakSelf]()
				{
					const TSharedPtr<FComposableCameraTransitionTableEditorToolkit> Self = WeakSelf.Pin();
					if (!Self.IsValid() || Self->FocusedRuleIndex == INDEX_NONE)
					{
						return EVisibility::Collapsed;
					}
					const UComposableCameraTransitionTableDataAsset* Table = Self->TransitionTable.Get();
					return (Table && Table->Entries.IsValidIndex(Self->FocusedRuleIndex))
						? EVisibility::Visible
						: EVisibility::Collapsed;
				})
				[
					SNew(SHorizontalBox)

					+ SHorizontalBox::Slot()
					.FillWidth(1.f)
					.VAlign(VAlign_Center)
					[
						SNew(STextBlock)
						.Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
						.ColorAndOpacity(FLinearColor::White)
						.Text_Lambda([WeakSelf]()
						{
							const TSharedPtr<FComposableCameraTransitionTableEditorToolkit> Self = WeakSelf.Pin();
							if (!Self.IsValid())
							{
								return FText::GetEmpty();
							}
							const UComposableCameraTransitionTableDataAsset* Table = Self->TransitionTable.Get();
							if (!Table || !Table->Entries.IsValidIndex(Self->FocusedRuleIndex))
							{
								return FText::GetEmpty();
							}
							return FText::Format(
								LOCTEXT("FocusedRuleBannerFmt", "Selected Matrix Rule: Entries[{0}] — {1}"),
								FText::AsNumber(Self->FocusedRuleIndex),
								FText::FromString(Table->Entries[Self->FocusedRuleIndex].DisplayTitle));
						})
					]

					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						SNew(SButton)
						.ButtonStyle(FAppStyle::Get(), "SimpleButton")
						.Text(LOCTEXT("ClearRuleFocusBtn", "Clear"))
						.OnClicked_Lambda([WeakSelf]()
						{
							if (const TSharedPtr<FComposableCameraTransitionTableEditorToolkit> Self = WeakSelf.Pin())
							{
								Self->OnMatrixRuleSelected(INDEX_NONE);
								if (Self->MatrixWidget.IsValid())
								{
									Self->MatrixWidget->SetSelectedEntryIndex(INDEX_NONE);
								}
							}
							return FReply::Handled();
						})
					]
				]
			]

			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				TableDetailsView.IsValid() ? TableDetailsView->AsShared() : SNullWidget::NullWidget
			]
		];
}

void FComposableCameraTransitionTableEditorToolkit::OnDetailsPropertyChanged(const FPropertyChangedEvent& /*Event*/)
{
	if (MatrixWidget.IsValid())
	{
		MatrixWidget->RebuildMatrix();
	}
}

void FComposableCameraTransitionTableEditorToolkit::OnMatrixRuleSelected(int32 EntryIndex)
{
	FocusedRuleIndex = EntryIndex;
	if (TableDetailsView.IsValid())
	{
		TableDetailsView->ForceRefresh();
	}
}

void FComposableCameraTransitionTableEditorToolkit::PostUndo(bool /*bSuccess*/)
{
	if (TableDetailsView.IsValid())
	{
		TableDetailsView->ForceRefresh();
	}
	if (MatrixWidget.IsValid())
	{
		MatrixWidget->RebuildMatrix();
	}
}

void FComposableCameraTransitionTableEditorToolkit::PostRedo(bool bSuccess)
{
	PostUndo(bSuccess);
}

FText FComposableCameraTransitionTableEditorToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("ToolkitName", "Camera Transition Table Editor");
}

FName FComposableCameraTransitionTableEditorToolkit::GetToolkitFName() const
{
	return FName("ComposableCameraTransitionTableEditor");
}

FString FComposableCameraTransitionTableEditorToolkit::GetWorldCentricTabPrefix() const
{
	return LOCTEXT("WorldCentricTabPrefix", "TransitionTable ").ToString();
}

FLinearColor FComposableCameraTransitionTableEditorToolkit::GetWorldCentricTabColorScale() const
{
	return FLinearColor(0.55f, 0.25f, 0.65f, 0.5f);
}

#undef LOCTEXT_NAMESPACE
