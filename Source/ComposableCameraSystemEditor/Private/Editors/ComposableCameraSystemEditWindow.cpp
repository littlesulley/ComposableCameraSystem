// Copyright 2026 Sulley. All Rights Reserved.

#include "Editors/ComposableCameraSystemEditWindow.h"

#include "ComposableCameraEditorStyle.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SComposableCameraSystemEditWindow.h"
#include "Widgets/SNullWidget.h"

#define LOCTEXT_NAMESPACE "ComposableCameraSystemEditWindow"

namespace
{
	TWeakPtr<SComposableCameraSystemEditWindow> LiveWindow;
	TWeakPtr<SDockTab> LiveTab;
}

const FName FComposableCameraSystemEditWindow::TabId(TEXT("ComposableCameraSystemEditWindow"));

void FComposableCameraSystemEditWindow::RegisterTabSpawner()
{
	FGlobalTabmanager::Get()->RegisterNomadTabSpawner(TabId,
		FOnSpawnTab::CreateStatic(&FComposableCameraSystemEditWindow::SpawnTab))
		.SetDisplayName(LOCTEXT("Title", "Composable Camera System Edit Window"))
		.SetTooltipText(LOCTEXT("Tooltip", "Welcome, learning resources and live CCS debugging tools."))
		.SetIcon(FSlateIcon(FComposableCameraEditorStyle::Get()->GetStyleSetName(),
			"ComposableCamera.EditWindow", "ComposableCamera.EditWindow.Small"))
		.SetMenuType(ETabSpawnerMenuType::Hidden); // Explicit entry in the shared CCS Tools submenu.
}

void FComposableCameraSystemEditWindow::UnregisterTabSpawner()
{
	LiveWindow.Reset();
	if (FSlateApplication::IsInitialized())
	{
		TSharedPtr<SDockTab> Tab = LiveTab.Pin();
		if (!Tab.IsValid())
		{
			Tab = FGlobalTabmanager::Get()->FindExistingLiveTab(FTabId(TabId));
		}
		if (Tab.IsValid())
		{
			// Drop value attributes and callbacks while their module still exists.
			Tab->SetCanCloseTab(SDockTab::FCanCloseTab());
			Tab->SetContent(SNullWidget::NullWidget);
			Tab->RequestCloseTab();
		}
		FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(TabId);
	}
	LiveTab.Reset();
}

TSharedRef<SDockTab> FComposableCameraSystemEditWindow::SpawnTab(const FSpawnTabArgs& /*Args*/)
{
	TSharedRef<SComposableCameraSystemEditWindow> Content = SNew(SComposableCameraSystemEditWindow);
	LiveWindow = Content;
	TSharedRef<SDockTab> Tab = SNew(SDockTab)
		.TabRole(ETabRole::NomadTab)
		.Label(LOCTEXT("Title", "Composable Camera System Edit Window"))
		[Content];
	LiveTab = Tab;
	return Tab;
}

void FComposableCameraSystemEditWindow::OpenLiveEditing(UComposableCameraInstance* Camera)
{
	FGlobalTabmanager::Get()->TryInvokeTab(FTabId(TabId));
	if (const auto Window = LiveWindow.Pin()) Window->OpenLiveEditing(Camera);
}

#undef LOCTEXT_NAMESPACE
