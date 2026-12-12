// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerModeToolkit.h"

#include "Editor.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "IDetailsView.h"
#include "IDetailCustomization.h"
#include "DetailLayoutBuilder.h"
#include "DetailCategoryBuilder.h"
#include "DetailWidgetRow.h"
#include "IDetailPropertyRow.h"
#include "PropertyHandle.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UICommandList.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "ScopedTransaction.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "UObject/UnrealType.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Toolkits/AssetEditorModeUILayer.h"
#include "Widgets/Colors/SColorBlock.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "ComposableCameraMeshLayerModeToolkit"

namespace
{
	constexpr float MeshActionWidth = 86.0f;
	constexpr float MeshActionHeight = 24.0f;
	const FButtonStyle& GetMeshSaveButtonStyle()
	{
		static const FButtonStyle Style = []()
		{
			FButtonStyle Result = FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
			Result.SetNormal(FSlateRoundedBoxBrush(FLinearColor(0.055f, 0.28f, 0.09f), 5.0f));
			Result.SetHovered(FSlateRoundedBoxBrush(FLinearColor(0.075f, 0.38f, 0.12f), 5.0f));
			Result.SetPressed(FSlateRoundedBoxBrush(FLinearColor(0.035f, 0.20f, 0.06f), 5.0f));
			Result.SetDisabled(FSlateRoundedBoxBrush(FLinearColor(0.045f, 0.12f, 0.055f), 5.0f));
			Result.SetNormalPadding(FMargin(0.0f)).SetPressedPadding(FMargin(0.0f));
			return Result;
		}();
		return Style;
	}
	const FButtonStyle& GetMeshDiscardButtonStyle()
	{
		static const FButtonStyle Style = []()
		{
			FButtonStyle Result = FAppStyle::Get().GetWidgetStyle<FButtonStyle>("Button");
			Result.SetNormal(FSlateRoundedBoxBrush(FLinearColor(0.12f, 0.12f, 0.12f), 5.0f));
			Result.SetHovered(FSlateRoundedBoxBrush(FLinearColor(0.18f, 0.18f, 0.18f), 5.0f));
			Result.SetPressed(FSlateRoundedBoxBrush(FLinearColor(0.08f, 0.08f, 0.08f), 5.0f));
			Result.SetDisabled(FSlateRoundedBoxBrush(FLinearColor(0.065f, 0.065f, 0.065f), 5.0f));
			Result.SetNormalPadding(FMargin(0.0f)).SetPressedPadding(FMargin(0.0f));
			return Result;
		}();
		return Style;
	}
	class FMeshToolDetailsCustomization : public IDetailCustomization
	{
	public:
		FMeshToolDetailsCustomization(TWeakObjectPtr<UComposableCameraMeshLayerToolSettings> InSettings,
			TWeakPtr<FComposableCameraMeshLayerModeToolkit> InToolkit) : Settings(InSettings), Toolkit(InToolkit) {}
		virtual void CustomizeDetails(IDetailLayoutBuilder& Builder) override
		{
			FText Heading = LOCTEXT("DrawOptions", "Draw Options");
			if (const auto* Pinned = Settings.Get())
			{
				if (Pinned->GetToolMode() == EComposableCameraMeshToolMode::Select) { Heading = LOCTEXT("SelectOptions", "Select Options"); }
				else if (Pinned->GetToolMode() == EComposableCameraMeshToolMode::Erase) { Heading = LOCTEXT("EraseOptions", "Erase Options"); }
				else if (Pinned->GetToolMode() == EComposableCameraMeshToolMode::Probe) { Heading = LOCTEXT("ProbeOptions", "Probe Options"); }
			}
			IDetailCategoryBuilder& Category = Builder.EditCategory(TEXT("Drawing"), Heading);
			if (Settings.IsValid() && Settings->GetToolMode() == EComposableCameraMeshToolMode::Draw)
			{
				const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = Toolkit;
				Category.AddCustomRow(LOCTEXT("DrawType", "Drawing Type"))
				.NameContent()
				[
					SNew(STextBlock)
					.Text(LOCTEXT("DrawType", "Drawing Type"))
					.ToolTipText(LOCTEXT("DrawTypeTooltip", "Choose Brush (B), Rectangle (R), Circle (O), or Polygon (G) while in Draw mode."))
					.Font(IDetailLayoutBuilder::GetDetailFont())
				]
				.ValueContent()
				.MinDesiredWidth(125.0f)
				[
					SNew(SComboButton)
					.OnGetMenuContent_Lambda([WeakToolkit]() -> TSharedRef<SWidget>
					{
						const auto Pinned = WeakToolkit.Pin();
						return Pinned ? Pinned->BuildDrawToolMenu() : SNullWidget::NullWidget;
					})
					.ToolTipText_Lambda([WeakToolkit]()
					{
						const auto Pinned = WeakToolkit.Pin();
						const auto* ModePtr = Pinned ? static_cast<FComposableCameraMeshLayerEdMode*>(Pinned->GetEditorMode()) : nullptr;
						const auto* ToolSettings = ModePtr ? ModePtr->GetSettings() : nullptr;
						return FComposableCameraMeshLayerEdMode::GetToolInstructions(
							ToolSettings ? ToolSettings->GetDrawTool() : EComposableCameraMeshDrawTool::Brush);
					})
					.ButtonContent()
					[
						SNew(STextBlock)
						.Font(IDetailLayoutBuilder::GetDetailFont())
						.Text_Lambda([WeakToolkit]()
						{
							const auto Pinned = WeakToolkit.Pin();
							const auto* ModePtr = Pinned ? static_cast<FComposableCameraMeshLayerEdMode*>(Pinned->GetEditorMode()) : nullptr;
							const auto* ToolSettings = ModePtr ? ModePtr->GetSettings() : nullptr;
							return ToolSettings
								? StaticEnum<EComposableCameraMeshDrawTool>()->GetDisplayNameTextByValue(static_cast<int64>(ToolSettings->GetDrawTool()))
								: FText::GetEmpty();
						})
					]
				];
			}
			else if (Settings.IsValid() && Settings->GetToolMode() == EComposableCameraMeshToolMode::Select)
			{
				const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = Toolkit;
				Category.AddCustomRow(LOCTEXT("DeleteShape", "Delete Selected Shape"))
				.WholeRowContent()
				[
					SNew(SBox)
					.Padding(0.0f, 2.0f)
					.HeightOverride(MeshActionHeight)
					[
						SNew(SButton)
						.HAlign(HAlign_Center).VAlign(VAlign_Center)
						.ContentPadding(FMargin(8.0f, 0.0f))
						.Text(LOCTEXT("DeleteShape", "Delete Selected Shape"))
						.ToolTipText(LOCTEXT("DeleteShapeTooltip", "Delete the selected Shape and its coverage (Delete).\nCtrl+Z restores it; Ctrl+Y reapplies deletion."))
						.IsEnabled_Lambda([WeakToolkit]()
						{
							const auto Pinned = WeakToolkit.Pin();
							const auto* Mode = Pinned ? static_cast<FComposableCameraMeshLayerEdMode*>(Pinned->GetEditorMode()) : nullptr;
							return Mode && Mode->HasActiveTargetLevel() && Mode->HasSelectedShape();
						})
						.OnClicked_Lambda([WeakToolkit]()
						{
							const auto Pinned = WeakToolkit.Pin();
							auto* Mode = Pinned ? static_cast<FComposableCameraMeshLayerEdMode*>(Pinned->GetEditorMode()) : nullptr;
							if (Mode && Mode->HasActiveTargetLevel()) { Mode->DeleteSelectedShape(); }
							return FReply::Handled();
						})
					]
				];
				const auto GridProperty = Builder.GetProperty(GET_MEMBER_NAME_CHECKED(UComposableCameraMeshLayerToolSettings, ShapeGridSize));
				Category.AddProperty(GridProperty);
			}
		}
	private:
		TWeakObjectPtr<UComposableCameraMeshLayerToolSettings> Settings;
		TWeakPtr<FComposableCameraMeshLayerModeToolkit> Toolkit;
	};

	FName GetRootPropertyName(const FPropertyAndParent& Property)
	{
		return Property.ParentProperties.IsEmpty()
			? Property.Property.GetFName() : Property.ParentProperties.Last()->GetFName();
	}
}

FComposableCameraMeshLayerModeToolkit::FComposableCameraMeshLayerModeToolkit(
	FComposableCameraMeshLayerEdMode* InMode)
	: Mode(InMode)
{
}

FComposableCameraMeshLayerModeToolkit::~FComposableCameraMeshLayerModeToolkit()
{
	if (SelectionRefreshHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(SelectionRefreshHandle);
	}
}

FText FComposableCameraMeshLayerModeToolkit::GetBaseToolkitName() const
{
	return LOCTEXT("ToolkitName", "Mesh Camera Layers");
}

FName FComposableCameraMeshLayerModeToolkit::GetToolkitFName() const
{
	return TEXT("ComposableCameraMeshLayerToolkit");
}

FEdMode* FComposableCameraMeshLayerModeToolkit::GetEditorMode() const
{
	return Mode;
}

void FComposableCameraMeshLayerModeToolkit::Init(
	const TSharedPtr<IToolkitHost>& InitToolkitHost)
{
	InitializeDetailsViews();
	RefreshLayerItems();

	ToolkitContent =
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(8.0f)
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock)
				.Text_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetTargetLevelDisplayText() : FText::GetEmpty();
				})
				.ToolTipText(LOCTEXT("TargetLevelTooltip", "Active Level owning the Mesh Camera Layer document. Switching Current Level in the Levels window automatically switches documents."))
				.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
				.BorderBackgroundColor(FLinearColor(0.55f, 0.22f, 0.05f, 0.85f))
				.Padding(FMargin(6.0f, 4.0f))
				.Visibility_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel() && Pinned->Mode->IsTargetLevelLocked()
						? EVisibility::Visible
						: EVisibility::Collapsed;
				})
				[
					SNew(STextBlock)
					.AutoWrapText(true)
					.Text(LOCTEXT("TargetLevelLockedBanner", "Target Level is locked in the Levels window. Unlock it to Apply or Save."))
					.Font(FAppStyle::GetFontStyle("PropertyWindow.BoldFont"))
					.ColorAndOpacity(FLinearColor(1.0f, 0.85f, 0.45f))
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.DarkGroupBorder"))
				.BorderBackgroundColor(FLinearColor(0.45f, 0.28f, 0.08f, 0.85f))
				.Padding(FMargin(6.0f, 4.0f))
				.Visibility_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && !Pinned->Mode->HasActiveTargetLevel()
						? EVisibility::Visible
						: EVisibility::Collapsed;
				})
				[
					SNew(STextBlock)
					.AutoWrapText(true)
					.Text(LOCTEXT("TargetLevelDetachedBanner", "Current Level is hidden or detached. Unhide it or make a visible Level current in the Levels window to edit."))
					.Font(FAppStyle::GetFontStyle("PropertyWindow.BoldFont"))
					.ColorAndOpacity(FLinearColor(1.0f, 0.85f, 0.45f))
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 0.0f, 0.0f, 4.0f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("LayersHeading", "Layers"))
					.ToolTipText(LOCTEXT("LayersTooltip", "Select a Layer row to draw or edit its coverage.\nPrecedence follows Priority descending, then row order (higher rows tie-break above lower rows)."))
					.Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("AddLayer", "Add"))
					.ToolTipText(LOCTEXT("AddLayerTooltip", "Add and select a new mesh camera Layer."))
					.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
					{
						const auto Pinned = WeakToolkit.Pin();
						return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel();
					})
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleAddLayerClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("DuplicateLayer", "Dup"))
					.ToolTipText(LOCTEXT("DuplicateLayerTooltip", "Duplicate the selected Layer's settings, Profile, and ParameterOverrides into a new Layer."))
					.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
					{
						const auto Pinned = WeakToolkit.Pin();
						const auto* Settings = Pinned && Pinned->Mode ? Pinned->Mode->GetSettings() : nullptr;
						return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel()
							&& Settings && Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex);
					})
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleDuplicateLayerClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("ClearLayer", "Clear"))
					.ToolTipText(LOCTEXT("ClearLayerTooltip", "Clear all painted triangles and Shapes in the selected Layer (works even on the last Layer). Ctrl+Z restores it."))
					.IsEnabled(this, &FComposableCameraMeshLayerModeToolkit::CanClearActiveLayer)
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleClearLayerClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("DeleteLayer", "Del"))
					.ToolTipText(LOCTEXT("DeleteLayerTooltip", "Delete the selected Layer and its coverage. Ctrl+Z restores it."))
					.IsEnabled(this, &FComposableCameraMeshLayerModeToolkit::CanDeleteActiveLayer)
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleDeleteLayerClicked)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("MoveLayerUp", "Up"))
					.ToolTipText(LOCTEXT("MoveLayerUpTooltip", "Move the selected Layer above the previous row (tie-breaker for equal Priority)."))
					.IsEnabled(this, &FComposableCameraMeshLayerModeToolkit::CanMoveActiveLayer, -1)
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleMoveLayerClicked, -1)
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(1.5f, 0.0f)
				[
					SNew(SButton)
					.Text(LOCTEXT("MoveLayerDown", "Dn"))
					.ToolTipText(LOCTEXT("MoveLayerDownTooltip", "Move the selected Layer below the next row (tie-breaker for equal Priority)."))
					.IsEnabled(this, &FComposableCameraMeshLayerModeToolkit::CanMoveActiveLayer, 1)
					.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleMoveLayerClicked, 1)
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			[
				SNew(SBox)
				.MinDesiredHeight(72.0f)
				.MaxDesiredHeight(180.0f)
				[
					SAssignNew(LayerListView, SListView<FLayerListItem>)
					.ListItemsSource(&LayerItems)
					.SelectionMode(ESelectionMode::Single)
					.OnGenerateRow(this, &FComposableCameraMeshLayerModeToolkit::GenerateLayerRow)
					.OnSelectionChanged(this, &FComposableCameraMeshLayerModeToolkit::HandleLayerSelectionChanged)
				]
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.0f)
			.Padding(0.0f, 6.0f, 0.0f, 0.0f)
			[
				SNew(SScrollBox)
				+ SScrollBox::Slot()
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(STextBlock)
						.Text(LOCTEXT("SelectedLayerHeading", "Selected Layer"))
						.Font(FAppStyle::GetFontStyle("DetailsView.CategoryFontStyle"))
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						SNew(SBox)
						.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
						{
							const auto Pinned = WeakToolkit.Pin();
							return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel();
						})
						[
							LayerDetailsView.ToSharedRef()
						]
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					.Padding(0.0f, 4.0f)
					[
						SNew(SSeparator)
					]
					+ SVerticalBox::Slot()
					.AutoHeight()
					[
						BuildToolPanel()
					]
				]
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 6.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock)
				.AutoWrapText(true)
				.Visibility_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && !Pinned->Mode->GetStatusText().IsEmpty() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.ToolTipText_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetDocumentInfoText() : FText::GetEmpty();
				})
				.Text_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetStatusText() : FText::GetEmpty();
				})
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.0f, 4.0f, 0.0f, 4.0f)
			[
				SNew(STextBlock)
				.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetDocumentInfoText() : FText::GetEmpty();
				})
				.Text_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetCompactSummaryText() : FText::GetEmpty();
				})
			]
			+ SVerticalBox::Slot()
			.AutoHeight()
			.HAlign(HAlign_Left)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot().AutoWidth()
				[
					SNew(SBox).WidthOverride(MeshActionWidth).HeightOverride(MeshActionHeight)
					[
						SNew(SButton)
						.ButtonStyle(&GetMeshSaveButtonStyle())
						.ForegroundColor(FLinearColor::White)
						.HAlign(HAlign_Center).VAlign(VAlign_Center)
						.ContentPadding(FMargin(4.0f, 0.0f))
						.Text(LOCTEXT("Apply", "Apply"))
						.ToolTipText(LOCTEXT("ApplyTooltip", "Flush pending shapes and apply Mesh Camera Layer working data to the Level's StorageActor (automatically invoked on mode exit, Ctrl+S, and Play-In-Editor)."))
						.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
						{
							const auto Pinned = WeakToolkit.Pin();
							return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel()
								&& !Pinned->Mode->IsTargetLevelLocked()
								&& (Pinned->Mode->IsDirty() || Pinned->Mode->IsCreatingShapes() || Pinned->Mode->NeedsFlushToStorageActor());
						})
						.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleApplyClicked)
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBox).WidthOverride(MeshActionWidth).HeightOverride(MeshActionHeight)
					[
						SNew(SButton)
						.ButtonStyle(&GetMeshSaveButtonStyle())
						.ForegroundColor(FLinearColor::White)
						.HAlign(HAlign_Center).VAlign(VAlign_Center)
						.ContentPadding(FMargin(4.0f, 0.0f))
						.Text(LOCTEXT("Save", "Save"))
						.ToolTipText_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
						{
							const auto Pinned = WeakToolkit.Pin();
							return FText::Format(LOCTEXT("SaveTooltip", "Flush pending shapes, apply to Level, and save packages to disk.\n\n{0}"),
								Pinned && Pinned->Mode ? Pinned->Mode->GetDocumentInfoText() : FText::GetEmpty());
						})
						.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
						{
							const auto Pinned = WeakToolkit.Pin();
							return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel()
								&& !Pinned->Mode->IsTargetLevelLocked()
								&& (Pinned->Mode->IsDirty() || Pinned->Mode->IsCreatingShapes() || Pinned->Mode->NeedsFlushToStorageActor());
						})
						.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleSaveClicked)
					]
				]
				+ SHorizontalBox::Slot().AutoWidth().Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(SBox).WidthOverride(MeshActionWidth).HeightOverride(MeshActionHeight)
					[
						SNew(SButton)
						.ButtonStyle(&GetMeshDiscardButtonStyle())
						.ForegroundColor(FLinearColor::White)
						.HAlign(HAlign_Center).VAlign(VAlign_Center)
						.ContentPadding(FMargin(4.0f, 0.0f))
						.Text(LOCTEXT("Discard", "Discard"))
						.ToolTipText(LOCTEXT("DiscardTooltip", "Restore mesh camera Layers and coverage to the last successful Save, or the opening document if never saved. Cancel unfinished drawing. Ctrl+Z undoes Discard."))
						.IsEnabled_Lambda([WeakToolkit = TWeakPtr<FComposableCameraMeshLayerModeToolkit>(SharedThis(this))]()
						{
							const auto Pinned = WeakToolkit.Pin();
							return Pinned && Pinned->Mode && Pinned->Mode->CanDiscardWorkingData();
						})
						.OnClicked(this, &FComposableCameraMeshLayerModeToolkit::HandleDiscardClicked)
					]
				]
			]
		];

	FModeToolkit::Init(InitToolkitHost);
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	GetToolkitCommands()->MapAction(FGenericCommands::Get().Undo, FExecuteAction::CreateLambda([WeakToolkit]()
	{
		if (const auto Pinned = WeakToolkit.Pin(); Pinned && Pinned->Mode) { Pinned->Mode->CancelInteraction(); }
		if (GEditor) { GEditor->UndoTransaction(); }
	}));
	GetToolkitCommands()->MapAction(FGenericCommands::Get().Redo, FExecuteAction::CreateLambda([WeakToolkit]()
	{
		if (const auto Pinned = WeakToolkit.Pin(); Pinned && Pinned->Mode) { Pinned->Mode->CancelInteraction(); }
		if (GEditor) { GEditor->RedoTransaction(); }
	}));
	RefreshLayerItems();
}

void FComposableCameraMeshLayerModeToolkit::InitializeDetailsViews()
{
	FPropertyEditorModule& Properties = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	FDetailsViewArgs Args;
	Args.bAllowSearch = false;
	Args.bHideSelectionTip = true;
	Args.bShowOptions = false;
	Args.bShowScrollBar = false;
	Args.NameAreaSettings = FDetailsViewArgs::HideNameArea;

	LayerDetailsView = Properties.CreateDetailView(Args);
	LayerDetailsView->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Property)
	{
		return GetRootPropertyName(Property) == GET_MEMBER_NAME_CHECKED(UComposableCameraMeshLayerSelection, Layer);
	}));
	LayerDetailsView->SetObject(Mode ? Mode->GetSelectionEditor() : nullptr);

	ShapeDetailsView = Properties.CreateDetailView(Args);
	ShapeDetailsView->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Property)
	{
		return GetRootPropertyName(Property) != GET_MEMBER_NAME_CHECKED(UComposableCameraMeshLayerSelection, Layer);
	}));
	ShapeDetailsView->SetObject(Mode ? Mode->GetSelectionEditor() : nullptr);

	ToolDetailsView = Properties.CreateDetailView(Args);
	const TWeakObjectPtr<UComposableCameraMeshLayerToolSettings> WeakSettings = Mode ? Mode->GetSettings() : nullptr;
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	ToolDetailsView->RegisterInstancedCustomPropertyLayout(UComposableCameraMeshLayerToolSettings::StaticClass(),
		FOnGetDetailCustomizationInstance::CreateLambda([WeakSettings, WeakToolkit]() -> TSharedRef<IDetailCustomization>
		{
			return MakeShared<FMeshToolDetailsCustomization>(WeakSettings, WeakToolkit);
		}));
	ToolDetailsView->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([WeakSettings](const FPropertyAndParent& Property)
	{
		const auto* Settings = WeakSettings.Get();
		return Settings && Settings->IsToolPropertyVisible(GetRootPropertyName(Property));
	}));
	ToolDetailsView->SetObject(Mode ? Mode->GetSettings() : nullptr);
}

void FComposableCameraMeshLayerModeToolkit::HandleToolModeChanged(EComposableCameraMeshToolMode NewMode)
{
	if (Mode && Mode->GetSettings() && Mode->GetSettings()->GetToolMode() != NewMode)
	{
		// Complete a brush stroke / cancel a draft while the old tool is still active.
		Mode->ResetInteraction();
		Mode->GetSettings()->SetToolMode(NewMode);
		RefreshSelectionDetails();
	}
}

TSharedRef<SWidget> FComposableCameraMeshLayerModeToolkit::BuildDrawToolMenu()
{
	FMenuBuilder Menu(true, nullptr);
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	for (EComposableCameraMeshDrawTool ToolValue : {
		EComposableCameraMeshDrawTool::Brush,
		EComposableCameraMeshDrawTool::Rectangle,
		EComposableCameraMeshDrawTool::Circle,
		EComposableCameraMeshDrawTool::Polygon })
	{
		Menu.AddMenuEntry(
			StaticEnum<EComposableCameraMeshDrawTool>()->GetDisplayNameTextByValue(static_cast<int64>(ToolValue)),
			FComposableCameraMeshLayerEdMode::GetToolInstructions(ToolValue),
			FSlateIcon(),
			FUIAction(
				FExecuteAction::CreateLambda([WeakToolkit, ToolValue]()
				{
					const auto Pinned = WeakToolkit.Pin();
					if (Pinned && Pinned->Mode && Pinned->Mode->GetSettings())
					{
						Pinned->Mode->ResetInteraction();
						Pinned->Mode->GetSettings()->SetDrawTool(ToolValue);
						Pinned->RefreshSelectionDetails();
					}
				}),
				FCanExecuteAction(),
				FIsActionChecked::CreateLambda([WeakToolkit, ToolValue]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && Pinned->Mode->GetSettings()
						&& Pinned->Mode->GetSettings()->GetDrawTool() == ToolValue;
				})),
			NAME_None,
			EUserInterfaceActionType::RadioButton);
	}
	return Menu.MakeWidget();
}

TSharedRef<SWidget> FComposableCameraMeshLayerModeToolkit::BuildToolPanel()
{
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SSegmentedControl<EComposableCameraMeshToolMode>)
			.Value_Lambda([WeakToolkit]()
			{
				const auto Pinned = WeakToolkit.Pin();
				return Pinned && Pinned->Mode && Pinned->Mode->GetSettings() ? Pinned->Mode->GetSettings()->GetToolMode() : EComposableCameraMeshToolMode::Draw;
			})
			.OnValueChanged(this, &FComposableCameraMeshLayerModeToolkit::HandleToolModeChanged)
			.UniformPadding(FMargin(12.0f, 6.0f))
			+ SSegmentedControl<EComposableCameraMeshToolMode>::Slot(EComposableCameraMeshToolMode::Draw)
				.Text(LOCTEXT("DrawMode", "Draw"))
				.ToolTip(LOCTEXT("DrawModeTooltip", "Draw coverage in the selected Layer (Hotkey: 1). Choose Brush (B), Rectangle (R), Circle (O), or Polygon (G) in Draw Options."))
			+ SSegmentedControl<EComposableCameraMeshToolMode>::Slot(EComposableCameraMeshToolMode::Select)
				.Text(LOCTEXT("SelectMode", "Select"))
				.ToolTip(FComposableCameraMeshLayerEdMode::GetToolInstructions(EComposableCameraMeshDrawTool::Select))
			+ SSegmentedControl<EComposableCameraMeshToolMode>::Slot(EComposableCameraMeshToolMode::Erase)
				.Text(LOCTEXT("EraseMode", "Erase"))
				.ToolTip(FComposableCameraMeshLayerEdMode::GetToolInstructions(EComposableCameraMeshDrawTool::Erase))
			+ SSegmentedControl<EComposableCameraMeshToolMode>::Slot(EComposableCameraMeshToolMode::Probe)
				.Text(LOCTEXT("ProbeMode", "Probe"))
				.ToolTip(FComposableCameraMeshLayerEdMode::GetToolInstructions(EComposableCameraMeshDrawTool::Probe))
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 4.0f, 0.0f, 0.0f)
		[
			ToolDetailsView.ToSharedRef()
		]
		+ SVerticalBox::Slot().AutoHeight()
		[
			SNew(SVerticalBox)
			.Visibility_Lambda([WeakToolkit]()
			{
				const auto Pinned = WeakToolkit.Pin();
				return Pinned && Pinned->Mode && Pinned->Mode->GetSettings() && Pinned->Mode->GetSettings()->GetToolMode() == EComposableCameraMeshToolMode::Select
					? EVisibility::Visible : EVisibility::Collapsed;
			})
			+ SVerticalBox::Slot().AutoHeight()
			[
				ShapeDetailsView.ToSharedRef()
			]
			+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 4.0f, 0.0f, 0.0f)
			[
				SNew(SButton)
				.HAlign(HAlign_Center)
				.Text(LOCTEXT("ClearShapeErasures", "Clear Shape Erasures"))
				.ToolTipText(LOCTEXT("ClearShapeErasuresTip", "Remove all erased cutouts from the selected Shape and restore its full projected floor outline."))
				.IsEnabled_Lambda([WeakToolkit]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel() && Pinned->Mode->HasSelectedShapeErasures();
				})
				.Visibility_Lambda([WeakToolkit]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && Pinned->Mode->HasSelectedShapeErasures() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.OnClicked_Lambda([WeakToolkit]()
				{
					if (const auto Pinned = WeakToolkit.Pin(); Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel())
					{
						Pinned->Mode->ClearSelectedShapeErasures();
					}
					return FReply::Handled();
				})
			]
		]
		+ SVerticalBox::Slot().AutoHeight().Padding(0.0f, 6.0f, 0.0f, 0.0f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("DetailsView.CategoryTop"))
			.Padding(8.0f)
			.Visibility_Lambda([WeakToolkit]()
			{
				const auto Pinned = WeakToolkit.Pin();
				return Pinned && Pinned->Mode && Pinned->Mode->GetSettings()
					&& Pinned->Mode->GetSettings()->GetToolMode() == EComposableCameraMeshToolMode::Probe
					? EVisibility::Visible
					: EVisibility::Collapsed;
			})
			[
				SNew(STextBlock)
				.AutoWrapText(true)
				.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
				.Text_Lambda([WeakToolkit]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode ? Pinned->Mode->GetProbeDiagnosticText() : FText::GetEmpty();
				})
			]
		];
}

void FComposableCameraMeshLayerModeToolkit::RefreshDocument()
{
	RefreshLayerItems();
}

void FComposableCameraMeshLayerModeToolkit::RefreshSelectionDetails()
{
	if ((!LayerDetailsView.IsValid() && !ShapeDetailsView.IsValid() && !ToolDetailsView.IsValid()) || SelectionRefreshHandle.IsValid()) { return; }
	// IDetailsView has only ForceRefresh. Defer it beyond property/Undo callbacks.
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	SelectionRefreshHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
		[WeakToolkit](float)
		{
			if (const TSharedPtr<FComposableCameraMeshLayerModeToolkit> Pinned = WeakToolkit.Pin())
			{
				// A queued request can predate slider capture. Never replace its widget
				// before PropertyEditor closes the transaction on mouse release.
				if (GEditor && GEditor->IsTransactionActive()) { return true; }
				Pinned->SelectionRefreshHandle.Reset();
				if (Pinned->LayerDetailsView.IsValid()) { Pinned->LayerDetailsView->ForceRefresh(); }
				if (Pinned->ShapeDetailsView.IsValid()) { Pinned->ShapeDetailsView->ForceRefresh(); }
				if (Pinned->ToolDetailsView.IsValid()) { Pinned->ToolDetailsView->ForceRefresh(); }
			}
			return false;
		}));
}

void FComposableCameraMeshLayerModeToolkit::RequestModeUITabs()
{
	FModeToolkit::RequestModeUITabs();
	if (ModeUILayer.IsValid())
	{
		PrimaryTabInfo.OnSpawnTab = FOnSpawnTab::CreateSP(
			SharedThis(this),
			&FComposableCameraMeshLayerModeToolkit::SpawnPrimaryTab);
		ModeUILayer.Pin()->SetModePanelInfo(
			UAssetEditorUISubsystem::TopLeftTabID,
			PrimaryTabInfo);
	}
}

TSharedRef<SDockTab> FComposableCameraMeshLayerModeToolkit::SpawnPrimaryTab(
	const FSpawnTabArgs& Args)
{
	TSharedRef<SDockTab> Tab = FModeToolkit::CreatePrimaryModePanel(Args);
	Tab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateSP(
		SharedThis(this),
		&FComposableCameraMeshLayerModeToolkit::HandlePrimaryTabClosed));
	return Tab;
}

void FComposableCameraMeshLayerModeToolkit::HandlePrimaryTabClosed(
	TSharedRef<SDockTab> /*ClosedTab*/)
{
	if (Mode)
	{
		Mode->RequestCloseFromToolkit();
	}
}

void FComposableCameraMeshLayerModeToolkit::RefreshLayerItems()
{
	LayerItems.Reset();
	UComposableCameraMeshLayerToolSettings* Settings = Mode ? Mode->GetSettings() : nullptr;
	if (Settings)
	{
		LayerItems.Reserve(Settings->Layers.Num());
		for (const FComposableCameraMeshLayerDefinition& Layer : Settings->Layers)
		{
			LayerItems.Add(MakeShared<FGuid>(Layer.LayerId));
		}
	}

	if (LayerListView.IsValid())
	{
		LayerListView->ClearSelection();
		LayerListView->RequestListRefresh();
		if (Settings)
		{
			const FGuid ActiveLayerId = Settings->GetActiveLayerId();
			if (const FLayerListItem* ActiveItem = LayerItems.FindByPredicate(
				[ActiveLayerId](const FLayerListItem& Item)
				{
					return Item.IsValid() && *Item == ActiveLayerId;
				}))
			{
				LayerListView->SetSelection(*ActiveItem, ESelectInfo::Direct);
			}
		}
	}

	RefreshActiveLayerDetails();
}

void FComposableCameraMeshLayerModeToolkit::ReleaseActiveLayerDetails()
{
	// The UObject proxy remains valid when document arrays relocate or undo restores them.
}

void FComposableCameraMeshLayerModeToolkit::RefreshActiveLayerDetails()
{
	ReleaseActiveLayerDetails();
	UComposableCameraMeshLayerToolSettings* Settings = Mode ? Mode->GetSettings() : nullptr;
	if (!LayerDetailsView.IsValid() || !Settings
		|| !Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex))
	{
		return;
	}

	Mode->RefreshSelectionEditor();
}

const FComposableCameraMeshLayerDefinition*
FComposableCameraMeshLayerModeToolkit::FindLayer(FLayerListItem Item) const
{
	const UComposableCameraMeshLayerToolSettings* Settings = Mode ? Mode->GetSettings() : nullptr;
	return Settings && Item.IsValid()
		? Settings->Layers.FindByPredicate(
			[LayerId = *Item](const FComposableCameraMeshLayerDefinition& Layer)
			{
				return Layer.LayerId == LayerId;
			})
		: nullptr;
}

TSharedRef<ITableRow> FComposableCameraMeshLayerModeToolkit::GenerateLayerRow(
	FLayerListItem Item,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	const TWeakPtr<FComposableCameraMeshLayerModeToolkit> WeakToolkit = SharedThis(this);
	return SNew(STableRow<FLayerListItem>, OwnerTable)
		.Padding(FMargin(4.0f, 2.5f))
		[
			SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SColorBlock)
				.Color_Lambda([WeakToolkit, Item]() -> FLinearColor
				{
					const auto Pinned = WeakToolkit.Pin();
					const FComposableCameraMeshLayerDefinition* Layer = Pinned ? Pinned->FindLayer(Item) : nullptr;
					if (!Layer) { return FLinearColor::Transparent; }
					FLinearColor Swatch = Layer->DebugColor;
					Swatch.A = 1.0f;
					return Swatch;
				})
				.Size(FVector2D(14.0f, 14.0f))
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SCheckBox)
				.IsEnabled_Lambda([WeakToolkit]()
				{
					const auto Pinned = WeakToolkit.Pin();
					return Pinned && Pinned->Mode && Pinned->Mode->HasActiveTargetLevel();
				})
				.IsChecked_Lambda([WeakToolkit, Item]() -> ECheckBoxState
				{
					const auto Pinned = WeakToolkit.Pin();
					const FComposableCameraMeshLayerDefinition* Layer = Pinned ? Pinned->FindLayer(Item) : nullptr;
					return (Layer && Layer->bEnabled) ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.ToolTipText(LOCTEXT("LayerEnabledTooltip", "Enable this Layer for preview and runtime queries."))
				.OnCheckStateChanged(
					this,
					&FComposableCameraMeshLayerModeToolkit::HandleLayerEnabledChanged,
					Item)
			]
			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda([WeakToolkit, Item]() -> FText
				{
					const auto Pinned = WeakToolkit.Pin();
					const FComposableCameraMeshLayerDefinition* Layer = Pinned ? Pinned->FindLayer(Item) : nullptr;
					return Layer ? FText::FromName(Layer->Name) : FText::GetEmpty();
				})
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.0f, 0.0f, 2.0f, 0.0f)
			[
				SNew(STextBlock)
				.Font(FAppStyle::GetFontStyle("PropertyWindow.NormalFont"))
				.ColorAndOpacity_Lambda([WeakToolkit, Item]() -> FSlateColor
				{
					const auto Pinned = WeakToolkit.Pin();
					const FComposableCameraMeshLayerDefinition* Layer = Pinned ? Pinned->FindLayer(Item) : nullptr;
					return (Layer && !IsValid(Layer->Profile))
						? FSlateColor(FLinearColor(0.95f, 0.72f, 0.25f))
						: FSlateColor::UseSubduedForeground();
				})
				.Text_Lambda([WeakToolkit, Item]() -> FText
				{
					const auto Pinned = WeakToolkit.Pin();
					const FComposableCameraMeshLayerDefinition* Layer = Pinned ? Pinned->FindLayer(Item) : nullptr;
					if (!Layer) { return FText::GetEmpty(); }
					const FString ProfileLabel = IsValid(Layer->Profile)
						? Layer->Profile->GetName()
						: TEXT("No Profile");
					return FText::FromString(FString::Printf(TEXT("[P%d] %s"), Layer->Priority, *ProfileLabel));
				})
			]
		];
}

void FComposableCameraMeshLayerModeToolkit::HandleLayerSelectionChanged(
	FLayerListItem Item,
	ESelectInfo::Type /*SelectInfo*/)
{
	UComposableCameraMeshLayerToolSettings* Settings = Mode ? Mode->GetSettings() : nullptr;
	if (Settings && Item.IsValid() && Settings->SelectLayer(*Item))
	{
		RefreshActiveLayerDetails();
		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports();
		}
	}
}

void FComposableCameraMeshLayerModeToolkit::HandleLayerEnabledChanged(
	ECheckBoxState NewState,
	FLayerListItem Item)
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return;
	}
	UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings();
	if (!Settings || !Item.IsValid())
	{
		return;
	}

	if (FComposableCameraMeshLayerDefinition* Layer = Settings->Layers.FindByPredicate(
		[LayerId = *Item](const FComposableCameraMeshLayerDefinition& Candidate)
		{
			return Candidate.LayerId == LayerId;
		}))
	{
		if (Layer->bEnabled == (NewState == ECheckBoxState::Checked)) { return; }
		Settings->OnBeforeEdit.ExecuteIfBound();
		const FScopedTransaction Transaction(LOCTEXT("EnableLayerTransaction", "Toggle Mesh Camera Layer"));
		Settings->Modify();
		Layer->bEnabled = NewState == ECheckBoxState::Checked;
		Settings->NotifyLayerDataChanged();
		Mode->RefreshSelectionEditor();
		if (LayerListView.IsValid())
		{
			LayerListView->RequestListRefresh();
		}
	}
}

FReply FComposableCameraMeshLayerModeToolkit::HandleAddLayerClicked()
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return FReply::Handled();
	}
	ReleaseActiveLayerDetails();
	if (UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings())
	{
		Settings->AddLayer();
		RefreshLayerItems();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleDuplicateLayerClicked()
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return FReply::Handled();
	}
	ReleaseActiveLayerDetails();
	if (UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings())
	{
		Settings->DuplicateActiveLayer();
		RefreshLayerItems();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleClearLayerClicked()
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return FReply::Handled();
	}
	ReleaseActiveLayerDetails();
	if (UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings())
	{
		Settings->ClearActiveLayerGeometry();
		RefreshLayerItems();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleDeleteLayerClicked()
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return FReply::Handled();
	}
	ReleaseActiveLayerDetails();
	if (UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings())
	{
		Settings->RemoveActiveLayer();
		RefreshLayerItems();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleMoveLayerClicked(int32 Direction)
{
	if (!Mode || !Mode->HasActiveTargetLevel())
	{
		return FReply::Handled();
	}
	ReleaseActiveLayerDetails();
	if (UComposableCameraMeshLayerToolSettings* Settings = Mode->GetSettings())
	{
		Settings->MoveActiveLayer(Direction);
		RefreshLayerItems();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleApplyClicked()
{
	if (Mode && Mode->HasActiveTargetLevel())
	{
		Mode->ApplyWorkingDataToLevel();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleSaveClicked()
{
	if (Mode && Mode->HasActiveTargetLevel())
	{
		Mode->SaveWorkingData();
	}
	return FReply::Handled();
}

FReply FComposableCameraMeshLayerModeToolkit::HandleDiscardClicked()
{
	ReleaseActiveLayerDetails();
	if (!Mode || !Mode->DiscardWorkingData()) { RefreshLayerItems(); }
	return FReply::Handled();
}

bool FComposableCameraMeshLayerModeToolkit::CanClearActiveLayer() const
{
	const UComposableCameraMeshLayerToolSettings* Settings = Mode && Mode->HasActiveTargetLevel() ? Mode->GetSettings() : nullptr;
	return Settings && Settings->HasActiveLayerGeometry();
}

bool FComposableCameraMeshLayerModeToolkit::CanDeleteActiveLayer() const
{
	const UComposableCameraMeshLayerToolSettings* Settings = Mode && Mode->HasActiveTargetLevel() ? Mode->GetSettings() : nullptr;
	return Settings && Settings->Layers.Num() > 1
		&& Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex);
}

bool FComposableCameraMeshLayerModeToolkit::CanMoveActiveLayer(int32 Direction) const
{
	const UComposableCameraMeshLayerToolSettings* Settings = Mode && Mode->HasActiveTargetLevel() ? Mode->GetSettings() : nullptr;
	return Settings && Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex)
		&& Settings->Layers.IsValidIndex(Settings->ActiveLayerIndex + FMath::Sign(Direction));
}

#undef LOCTEXT_NAMESPACE
