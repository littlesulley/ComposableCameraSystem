// Copyright 2026 Sulley. All Rights Reserved.

#include "Widgets/SShotEditorRoot.h"
#include "Misc/MessageDialog.h"

#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editor.h"
#include "Editors/ComposableCameraShotEditor.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Widgets/SShotEditorAuthoringPanel.h"
#include "Widgets/ComposableCameraShotEditorStyle.h"
#include "Widgets/SShotEditorPreviewFrame.h"
#include "Widgets/SShotEditorPreviewLayout.h"
#include "ISequencer.h"
#include "Sequencer/ComposableCameraInstanceTrackEditor.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Editors/ComposableCameraShotEditorHistory.h"
#include "FileHelpers.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "IDetailsView.h"
#include "GameFramework/Actor.h"
#include "UObject/UnrealType.h"
#include "IStructureDetailsView.h"
#include "LevelSequence.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieSceneSection.h"
#include "MovieSceneTrack.h"
#include "MovieSceneBinding.h"
#include "Misc/ConfigCacheIni.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraCompositionFramingNode.h"
#include "PropertyEditorModule.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"
#include "Styling/AppStyle.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/ComposableCameraShotEditorLayoutState.h"
#include "Widgets/ComposableCameraShotEditorModeSwitchUtils.h"
#include "Widgets/ComposableCameraShotMenuUtils.h"
#include "Widgets/ComposableCameraShotRecentMenu.h"
#include "Widgets/ComposableCameraShotEditorStatusBarUtils.h"
#include "Widgets/ComposableCameraShotViewportToolbarUtils.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Input/SSegmentedControl.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SShotEditorViewport.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "SShotEditorRoot"

void SShotEditorRoot::Construct(const FArguments& InArgs)
{
	bPersistViewState = InArgs._PersistViewState;
	const TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);
	AuthoringSession = MakeShared<FComposableCameraShotAuthoringSession>();
	AuthoringSession->OnChanged = [WeakSelf](bool bStructural)
	{
		if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
		{
			Self->bAuthoringRefreshPending |= bStructural;
		}
	};
	AuthoringSession->OnBeforeSourceChange = [WeakSelf]()
	{
		if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
		{
			if (!Self->bIsDestroying)
			{
				Self->ClearBoundShotSourcesImmediately();
			}
		}
	};
	AuthoringSession->OnSourceRebound = [WeakSelf]()
	{
		if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
		{
			Self->SyncFromAuthoringSession();
		}
	};
	PreGCHandle = FCoreUObjectDelegates::GetPreGarbageCollectDelegate().AddSP(this, &SShotEditorRoot::OnPreGarbageCollect);
	PostGCHandle = FCoreUObjectDelegates::GetPostGarbageCollect().AddSP(this, &SShotEditorRoot::OnPostGarbageCollect);
	ObjectsReplacedHandle = FCoreUObjectDelegates::OnObjectsReplaced.AddSP(this, &SShotEditorRoot::OnObjectsReplaced);
	// Build the structure details view BEFORE the Slate tree - its widget
	// becomes the Advanced page content. NotifyHook = this widget so each
	// property edit on the Shot routes through our NotifyPreChange /
	// NotifyPostChange to the host UObject (transaction snapshot + guarded commit).
	{
		FPropertyEditorModule& PropertyModule =
			FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");

		FDetailsViewArgs DetailsArgs;
		DetailsArgs.bAllowSearch = true;
		DetailsArgs.bShowOptions = false; // hide "Filter" / "Diff" UI clutter - single-Shot context
		DetailsArgs.bShowScrollBar = true;
		DetailsArgs.bUpdatesFromSelection = false;
		DetailsArgs.NotifyHook = this;
		DetailsArgs.NameAreaSettings = FDetailsViewArgs::HideNameArea;
		DetailsArgs.bAllowFavoriteSystem = false;

		FStructureDetailsViewArgs StructArgs;
		StructArgs.bShowAssets = true;
		StructArgs.bShowClasses = true;
		StructArgs.bShowInterfaces = true;
		StructArgs.bShowObjects = true;

		StructureDetailsView = PropertyModule.CreateStructureDetailView(DetailsArgs, StructArgs, /*StructData=*/nullptr);
		InstanceDetailsView = PropertyModule.CreateDetailView(DetailsArgs);
		InstanceDetailsView->SetIsPropertyVisibleDelegate(FIsPropertyVisible::CreateLambda([](const FPropertyAndParent& Item)
		{
			const FName Name = Item.Property.GetFName();
			const auto* Object = CastField<FObjectPropertyBase>(&Item.Property);
			return Name != GET_MEMBER_NAME_CHECKED(UComposableCameraInstanceData, Shot)
				&& Name != GET_MEMBER_NAME_CHECKED(UComposableCameraInstanceData, Subjects)
				&& Name != GET_MEMBER_NAME_CHECKED(UComposableCameraInstanceData, bComposition)
				&& Name != GET_MEMBER_NAME_CHECKED(UComposableCameraInstanceData, SourcePreset)
				&& !(Object && Object->PropertyClass->IsChildOf(AActor::StaticClass()));
		}));
		InstanceDetailsView->SetIsPropertyReadOnlyDelegate(FIsPropertyReadOnly::CreateLambda([](const FPropertyAndParent& Item)
		{
			const auto* Object = CastField<FObjectPropertyBase>(&Item.Property);
			return Item.Property.GetFName() == GET_MEMBER_NAME_CHECKED(FComposableCameraTypeAssetReference, TypeAsset)
				|| (Object && Object->PropertyClass->IsChildOf(AActor::StaticClass()));
		}));
		TWeakPtr<FComposableCameraShotAuthoringSession> WeakSession = AuthoringSession;
		InstanceDetailsView->SetIsPropertyEditingEnabledDelegate(FIsPropertyEditingEnabled::CreateLambda([WeakSession]()
		{
			const TSharedPtr<FComposableCameraShotAuthoringSession> SessionPtr = WeakSession.Pin();
			return SessionPtr.IsValid() && SessionPtr->CanEdit();
		}));
	}

	LoadPersistedLayoutState();
	const TSharedRef<SWidget> AuthoringPane = BuildDetailsPane();
	const TSharedRef<SWidget> PreviewPane = BuildViewportPane();
	Viewport->SetShowDiagnosticHud(bInitialShowHud);
	Viewport->SetShowCompositionGuides(bInitialShowGuides);

	ChildSlot
	[SNew(SVerticalBox)

		// Top bar: asset commands, host breadcrumb, Shot navigation dropdown,
		// recents, and the viewport mode selector in one row.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.f, 6.f, 8.f, 4.f)
		[BuildHeaderArea()]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.f, 0.f, 8.f, 8.f)
		[SNew(SBox).Visibility_Lambda([WeakSelf]()
			{
				const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
				return Self.IsValid() && Self->bPreviewMaximized ? EVisibility::Collapsed : EVisibility::Visible;
			})
			[AuthoringPanel->BuildNavigation()]]

		// Parameters and preview share the full remaining height; divider adjusts widths.
		+ SVerticalBox::Slot()
		.FillHeight(1.f)
		.Padding(8.f, 0.f, 8.f, 8.f)
		[SNew(SShotEditorPreviewLayout)
			.AuthoringFraction(AuthoringFraction)
			.OnAuthoringFractionChanged_Lambda([WeakSelf](float Value)
			{
				if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
				{
					Self->AuthoringFraction = Value;
					Self->SavePersistedLayoutState();
				}
			})
			.Authoring()[SNew(SBox).Visibility_Lambda([WeakSelf]()
			{
				const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
				return Self.IsValid() && Self->bPreviewMaximized ? EVisibility::Collapsed : EVisibility::Visible;
			})[AuthoringPane]]
			.Preview()[PreviewPane]]];
	Viewport->SetAuthoringSession(AuthoringSession);
}

SShotEditorRoot::~SShotEditorRoot()
{
	bIsDestroying = true;
	FCoreUObjectDelegates::GetPreGarbageCollectDelegate().Remove(PreGCHandle);
	FCoreUObjectDelegates::GetPostGarbageCollect().Remove(PostGCHandle);
	FCoreUObjectDelegates::OnObjectsReplaced.Remove(ObjectsReplacedHandle);
	PreGCHandle.Reset();
	PostGCHandle.Reset();
	ObjectsReplacedHandle.Reset();

	SavePersistedLayoutState();
	if (bPersistViewState && GConfig) GConfig->Flush(false, GEditorPerProjectIni);

	ClearBoundShotSourcesImmediately();
	ChildSlot.DetachWidget();
	if (AuthoringSession)
	{
		AuthoringSession->OnChanged = nullptr;
		AuthoringSession->OnBeforeSourceChange = nullptr;
		AuthoringSession->OnSourceRebound = nullptr;
		AuthoringSession->EndEdit();
	}
	StructureDetailsView.Reset();
	InstanceDetailsView.Reset();
	AuthoringPanel.Reset();
}

void SShotEditorRoot::ClearBoundShotSourcesImmediately()
{
	ActiveShot = nullptr;
	ActiveHost.Reset();
	bAuthoringRefreshPending = false;
	if (StructureDetailsView.IsValid())
	{
		StructureDetailsView->SetStructureData(nullptr);
	}
	if (InstanceDetailsView.IsValid())
	{
		InstanceDetailsView->SetObject(nullptr);
	}
	if (AuthoringPanel.IsValid())
	{
		AuthoringPanel->ClearImmediately();
	}
	if (Viewport.IsValid())
	{
		Viewport->SetActiveShot(nullptr, nullptr);
	}
}

void SShotEditorRoot::SyncFromAuthoringSession()
{
	if (bIsDestroying || !AuthoringSession.IsValid() || bSyncingFromAuthoringSession)
	{
		return;
	}
	TGuardValue<bool> ReentrancyGuard(bSyncingFromAuthoringSession, true);
	ActiveShot = AuthoringSession->GetShot();
	ActiveHost = AuthoringSession->GetHost();
	bAuthoringRefreshPending = false;
	OnActiveShotChanged();
}

void SShotEditorRoot::OnPreGarbageCollect()
{
	if (bIsDestroying)
	{
		return;
	}
	if (ActiveShot && (!ActiveHost.IsValid() || !AuthoringSession.IsValid() || ActiveShot != AuthoringSession->GetShot()))
	{
		if (AuthoringSession)
		{
			AuthoringSession->EndEdit();
		}
		ClearBoundShotSourcesImmediately();
	}
}

void SShotEditorRoot::OnPostGarbageCollect()
{
	if (bIsDestroying)
	{
		return;
	}
	if (ActiveShot && (!ActiveHost.IsValid() || !AuthoringSession.IsValid() || ActiveShot != AuthoringSession->GetShot()))
	{
		if (AuthoringSession)
		{
			AuthoringSession->EndEdit();
		}
		ClearBoundShotSourcesImmediately();
	}
}

void SShotEditorRoot::OnObjectsReplaced(const TMap<UObject*, UObject*>& ReplacementMap)
{
	if (bIsDestroying)
	{
		return;
	}
	UObject* RawHost = ActiveHost.Get(/*bEvenIfPendingKill=*/true);
	UObject* RawInstanceValues = AuthoringSession.IsValid() ? AuthoringSession->GetInstanceValues() : nullptr;
	const bool bStaleActiveShot = ActiveShot && (!ActiveHost.IsValid() || !AuthoringSession.IsValid() || ActiveShot != AuthoringSession->GetShot());
	const bool bReplacedHost = RawHost && ReplacementMap.Contains(RawHost);
	const bool bReplacedInstanceValues = RawInstanceValues && ReplacementMap.Contains(RawInstanceValues);
	if (bStaleActiveShot || bReplacedHost || bReplacedInstanceValues)
	{
		if (AuthoringSession)
		{
			AuthoringSession->EndEdit();
		}
		ClearBoundShotSourcesImmediately();
	}
}

void SShotEditorRoot::SetActiveShot(FComposableCameraShot* Shot, UObject* HostObject)
{
	if (HostObject != AuthoringSession->GetHost() && !ConfirmDiscardDraft()) return;
	{
		TGuardValue<bool> SuppressRebound(bSyncingFromAuthoringSession, true);
		AuthoringSession->Bind(Shot, HostObject);
	}
	ActiveShot = AuthoringSession->GetShot();
	ActiveHost = AuthoringSession->GetHost();
	OnActiveShotChanged();

	// Push the new context onto the persistent recents list. Skipped when no
	// host is bound (placeholder transitions shouldn't pollute the list).
	// `BuildHostContextChain` reads from ActiveShot/ActiveHost above so the
	// label snapshot reflects the post-swap state.
	if (HostObject)
	{
		FShotEditorHistory::Get().Push(HostObject, BuildHostContextChain());
	}
}

bool SShotEditorRoot::StartSequenceDraft(TSharedRef<ISequencer> Sequencer, FString& Error)
{
	if (!ConfirmDiscardDraft()) { Error = TEXT("The current draft was kept."); return false; }
	{
		TGuardValue<bool> SuppressRebound(bSyncingFromAuthoringSession, true);
		if (!AuthoringSession->StartSequenceDraft(Sequencer, Error)) return false;
	}
	ActiveShot = AuthoringSession->GetShot(); ActiveHost = AuthoringSession->GetHost();
	AuthoringPanel->ShowSubjects();
	OnActiveShotChanged();
	return true;
}

void SShotEditorRoot::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
{
	SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

	AuthoringSession->Tick();
	FComposableCameraShot* ResolvedShot = AuthoringSession->GetShot();
	if (ActiveShot != ResolvedShot || ActiveHost.Get() != AuthoringSession->GetHost())
	{
		AuthoringSession->EndEdit();
		ActiveShot = ResolvedShot;
		ActiveHost = AuthoringSession->GetHost();
		bAuthoringRefreshPending = false;
		OnActiveShotChanged();
	}
	else if (bAuthoringRefreshPending && !AuthoringSession->IsEditing() && !Viewport->IsEditingGesture()
		&& (!GEditor || !GEditor->IsTransactionActive()))
	{
		bAuthoringRefreshPending = false;
		RefreshDetailsView();
		AuthoringPanel->Refresh();
	}
	if (!GEditor || !GEditor->IsTransactionActive()) RefreshHostName();
	// Status visibility changes image geometry. Publish diagnostics only between gestures.
	if (!AuthoringSession->IsEditing() && !Viewport->IsEditingGesture() && (!GEditor || !GEditor->IsTransactionActive()))
	{
		const auto Diagnostic = Viewport->GetPreviewDiagnostic();
		CachedGenericStatus = AuthoringSession->GetGenericStatus();
		if (!(Diagnostic == CachedDiagnostic))
		{
			CachedDiagnostic = Diagnostic;
			CachedDiagnosticText = Diagnostic.ToText();
		}
	}
}

void SShotEditorRoot::OnActiveShotChanged()
{
	CachedGenericStatus = FText::GetEmpty();
	CachedDiagnostic = {};
	CachedDiagnosticText = FText::GetEmpty();
	bAuthoringRefreshPending = false;
	ClearPendingFreeExitMode();

	RefreshHostName(true);
	if (Viewport.IsValid())
	{
		Viewport->SetActiveShot(ActiveShot, ActiveHost.Get());
		if (AuthoringSession->IsSequenceDraft() || AuthoringSession->IsGenericInstance()) Viewport->SetMode(EShotEditorMode::Drag);
	}

	// Details panel: re-bind to the new Shot (or clear stale non-owning FStructOnScope synchronously
	// if no valid Shot is bound, while still requesting Refresh so Generic Instance panels rebuild).
	RefreshDetailsView();
	if (AuthoringPanel)
	{
		if (!ActiveShot || !ActiveHost.IsValid())
		{
			AuthoringPanel->ClearImmediately();
		}
		AuthoringPanel->Refresh();
	}
}

void SShotEditorRoot::RefreshHostName(bool bForce)
{
	const auto* Sequence = AuthoringSession->GetSequence();
	UMovieScene* Scene = Sequence ? Sequence->GetMovieScene() : nullptr;
	const FGuid Signature = Scene ? Scene->GetSignature() : FGuid();
	if (!bForce && HostNameScene.Get() == Scene && HostNameSceneSignature == Signature) return;
	HostNameScene = Scene;
	HostNameSceneSignature = Signature;
	if (HostNameLabel) HostNameLabel->SetText(BuildHostContextChain());
}

void SShotEditorRoot::RefreshDetailsView()
{
	if (InstanceDetailsView) InstanceDetailsView->SetObject(AuthoringSession->IsGenericInstance() ? AuthoringSession->GetInstanceValues() : nullptr, true);
	if (!StructureDetailsView.IsValid())
	{
		return;
	}

	if (ActiveShot && ActiveHost.IsValid())
	{
		// FStructOnScope wrapping a raw struct pointer inside a UObject -
		// the constructor `(UScriptStruct*, uint8*)` sets `OwnsMemory=false`
		// so the wrapper does NOT free the memory in its destructor (the
		// host UObject owns it). Liveness is guarded by ActiveHost weak
		// ref + Tick() - if the host is GC'd, Tick() clears ActiveShot
		// and re-triggers RefreshDetailsView with nullptr.
		TSharedPtr<FStructOnScope> StructData = MakeShared<FStructOnScope>(FComposableCameraShot::StaticStruct(),
			reinterpret_cast<uint8*>(ActiveShot));
		StructureDetailsView->SetStructureData(StructData);
	}
	else
	{
		StructureDetailsView->SetStructureData(nullptr);
	}
}

TSharedRef<SWidget> SShotEditorRoot::BuildDetailsPane()
{
	SAssignNew(AuthoringPanel, SShotEditorAuthoringPanel)
		.Session(AuthoringSession).NotifyHook(this).AdvancedContent(StructureDetailsView->GetWidget())
		.InstanceContent(InstanceDetailsView.ToSharedRef()).PersistViewState(bPersistViewState);
	return AuthoringPanel.ToSharedRef();
}

bool SShotEditorRoot::ConfirmDiscardDraft() const
{
	return !AuthoringSession->HasModifiedDraft() || FMessageDialog::Open(EAppMsgType::YesNo,
		LOCTEXT("DiscardDraft", "Discard this modified draft? It has not been inserted into Level Sequence.")) == EAppReturnType::Yes;
}

TSharedRef<SWidget> SShotEditorRoot::BuildViewportPane()
{
	const TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);
	return SNew(SBorder).BorderImage(FAppStyle::GetBrush("Brushes.Background")).Padding(0.f)
		[SNew(SShotEditorPreviewFrame)
			.AspectRatio_Lambda([WeakSelf]()
			{
				const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
				return Self.IsValid() && Self->AuthoringSession ? FOptionalSize(Self->AuthoringSession->GetPreviewAspectRatio()) : FOptionalSize(16.f / 9.f);
			})
			[SNew(SOverlay)
				+ SOverlay::Slot()[SAssignNew(Viewport, SShotEditorViewport)]
				+ SOverlay::Slot().HAlign(HAlign_Right).VAlign(VAlign_Top).Padding(8.f)
				[BuildViewportFloatingToolbar()]]];
}

TSharedRef<SWidget> SShotEditorRoot::BuildViewportFloatingToolbar()
{
	const TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("Brushes.Panel"))
		.BorderBackgroundColor(FLinearColor::White)
		.Padding(8.f, 6.f)
		[SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.Padding(0.f, 0.f, 4.f, 0.f)
			[SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.OnClicked(this, &SShotEditorRoot::OnViewportToolbarToggleCollapsedClicked)
				.ToolTipText(LOCTEXT("ViewportToolbarToggleTooltip",
					"Show or collapse viewport tools."))
				[SNew(STextBlock)
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						return Self.IsValid() && Self->bViewportToolbarCollapsed
							? LOCTEXT("ViewportToolbarExpand", "Tools +")
							: LOCTEXT("ViewportToolbarCollapse", "Tools -");
					})]]

			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(0.f, 0.f, 4.f, 0.f)
			[SNew(SButton).Tag(FName(TEXT("ShotEditor.MaximizePreview")))
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.IsEnabled_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() && Self->AuthoringSession && !Self->AuthoringSession->IsEditing() && (!GEditor || !GEditor->IsTransactionActive());
				})
				.ToolTipText(LOCTEXT("MaximizePreviewTip", "Hide the authoring pane to enlarge the preview. Restore keeps the previous pane widths."))
				.OnClicked_Lambda([WeakSelf]()
				{
					if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
					{
						Self->bPreviewMaximized = !Self->bPreviewMaximized;
					}
					return FReply::Handled();
				})
				[SNew(STextBlock).Text_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() && Self->bPreviewMaximized ? LOCTEXT("RestorePreview", "Restore") : LOCTEXT("MaximizePreview", "Maximize");
				})]]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			[SNew(SHorizontalBox)
				.Visibility(this, &SShotEditorRoot::GetViewportToolbarControlsVisibility)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, 4.f, 0.f)
				[SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.IsEnabled(this, &SShotEditorRoot::CanResetViewportCamera)
					.OnClicked(this, &SShotEditorRoot::OnResetViewportCameraClicked)
					.ToolTipText(LOCTEXT("ViewportToolbarResetTooltip",
						"Reset the Free camera back to the current solved Shot pose."))
					[SNew(STextBlock)
						.Text(LOCTEXT("ViewportToolbarReset", "Reset"))]]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(0.f, 0.f, 4.f, 0.f)
				[SNew(SCheckBox)
					.IsChecked(this, &SShotEditorRoot::GetViewportDiagnosticHudCheckState)
					.OnCheckStateChanged(this, &SShotEditorRoot::OnViewportDiagnosticHudToggled)
					.IsEnabled(this, &SShotEditorRoot::CanToggleViewportDiagnosticHud)
					.ToolTipText(LOCTEXT("ViewportToolbarHudTooltip",
						"Show or hide diagnostic HUD text."))
					[SNew(STextBlock)
						.Text(LOCTEXT("ViewportToolbarHud", "HUD"))]]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[SNew(SCheckBox)
					.IsChecked(this, &SShotEditorRoot::GetViewportCompositionGuidesCheckState)
					.OnCheckStateChanged(this, &SShotEditorRoot::OnViewportCompositionGuidesToggled)
					.IsEnabled(this, &SShotEditorRoot::CanToggleViewportCompositionGuides)
					.ToolTipText(LOCTEXT("ViewportToolbarGuidesTooltip",
						"Show or hide handles, framing zones, and bounds guides."))
					[SNew(STextBlock)
						.Text(LOCTEXT("ViewportToolbarGuides", "Guides"))]]]];
}

EVisibility SShotEditorRoot::GetViewportToolbarControlsVisibility() const
{
	using namespace ComposableCameraSystem::ShotEditorViewportToolbar;
	return ShouldShowToolbarExpandedControls(bViewportToolbarCollapsed)
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

FReply SShotEditorRoot::OnViewportToolbarToggleCollapsedClicked()
{
	bViewportToolbarCollapsed = !bViewportToolbarCollapsed;
	SavePersistedLayoutState();
	return FReply::Handled();
}

void SShotEditorRoot::LoadPersistedLayoutState()
{
	using namespace ComposableCameraSystem::ShotEditorLayout;
	const FShotEditorLayoutState LayoutState = bPersistViewState && GConfig ? ReadLayoutState(*GConfig, GEditorPerProjectIni) : FShotEditorLayoutState{};
	bViewportToolbarCollapsed = LayoutState.bViewportToolbarCollapsed;
	AuthoringFraction = LayoutState.AuthoringFraction;
	bInitialShowHud = LayoutState.bShowHud;
	bInitialShowGuides = LayoutState.bShowGuides;
}

void SShotEditorRoot::SavePersistedLayoutState() const
{
	if (!bPersistViewState || !GConfig)
	{
		return;
	}

	using namespace ComposableCameraSystem::ShotEditorLayout;
	auto State = ReadLayoutState(*GConfig, GEditorPerProjectIni);
	State.bViewportToolbarCollapsed = bViewportToolbarCollapsed;
	State.AuthoringFraction = AuthoringFraction;
	if (Viewport)
	{
		State.bShowHud = Viewport->GetShowDiagnosticHud();
		State.bShowGuides = Viewport->GetShowCompositionGuides();
	}
	WriteLayoutState(*GConfig, GEditorPerProjectIni, State);
}

void SShotEditorRoot::NotifyPreChange(FProperty* /*PropertyAboutToChange*/)
{
	if (bIsDestroying || !AuthoringSession.IsValid())
	{
		return;
	}
	// Snapshot pre-edit state for undo via the bare-bones path -
	// SaveToTransactionBuffer records the snapshot without firing
	// FCoreUObjectDelegates::OnObjectModified or
	// UMovieSceneSignedObject::MarkAsChanged. Both of those are listened
	// to by Sequencer; their handlers invalidate evaluation caches and
	// re-spawn Spawnables, which arrives as a one-tick ref-pose flash on
	// any Spawnable bound to the section/host. Without this guard,
	// dragging a slider in the Details panel's struct view (Anchor Screen
	// Position, Distance, ManualFOV, etc.) blinks the preview character
	// to A-pose for every frame of the drag.
	if (UObject* Host = ActiveHost.Get())
	{
		SaveToTransactionBuffer(Host, /*bMarkDirty=*/false);
	}
}

void SShotEditorRoot::NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent, FProperty* /*PropertyThatChanged*/)
{
	if (bIsDestroying || !AuthoringSession.IsValid())
	{
		return;
	}
	AuthoringSession->NotifyNativePropertyChange(PropertyChangedEvent);
}


void SShotEditorRoot::TrySetMode(EShotEditorMode NewMode)
{
	if (!Viewport.IsValid())
	{
		return;
	}
	const EShotEditorMode OldMode = Viewport->GetMode();
	if (AuthoringSession->IsGenericInstance())
	{
		ClearPendingFreeExitMode(); Viewport->SetMode(NewMode); return;
	}

	using namespace ComposableCameraSystem::ShotEditorModeSwitch;
	switch (ClassifyModeRequest(OldMode, NewMode))
	{
	case EModeRequestHandling::Ignore:
		return;
	case EModeRequestHandling::ShowFreeExitStatus:
		QueueFreeExitStatus(NewMode);
		return;
	case EModeRequestHandling::ApplyImmediately:
		ClearPendingFreeExitMode();
		Viewport->SetMode(NewMode);
		return;
	}

	return;
}

void SShotEditorRoot::ClearPendingFreeExitMode()
{
	bHasPendingFreeExitMode = false;
	PendingFreeExitMode = EShotEditorMode::Drag;
	PendingFreeExitStatus = EShotEditorReverseSolveStatus::Ok;
}

void SShotEditorRoot::QueueFreeExitStatus(EShotEditorMode NewMode)
{
	if (!Viewport.IsValid())
	{
		ClearPendingFreeExitMode();
		return;
	}

	PendingFreeExitMode = NewMode;
	bHasPendingFreeExitMode = true;
	PendingFreeExitStatus = Viewport->DiagnoseReverseSolveCurrentCamera();
}

void SShotEditorRoot::ApplyPendingFreeExitMode(bool bSaveCurrentCamera)
{
	if (!bHasPendingFreeExitMode)
	{
		return;
	}
	if (!Viewport.IsValid())
	{
		ClearPendingFreeExitMode();
		return;
	}

	if (bSaveCurrentCamera && !Viewport->ReverseSolveCurrentCameraToShot())
	{
		PendingFreeExitStatus = Viewport->DiagnoseReverseSolveCurrentCamera();
		return;
	}

	const EShotEditorMode ModeToApply = PendingFreeExitMode;
	ClearPendingFreeExitMode();
	Viewport->SetMode(ModeToApply);
}

FReply SShotEditorRoot::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if ((InKeyEvent.IsControlDown() || InKeyEvent.IsCommandDown())
		&& InKeyEvent.IsAltDown()
		&& !InKeyEvent.IsShiftDown()
		&& InKeyEvent.GetKey() == EKeys::C
		&& CanCopyViewportCameraTransform())
	{
		OnCopyViewportCameraTransformClicked();
		return FReply::Handled();
	}

	if ((InKeyEvent.IsControlDown() || InKeyEvent.IsCommandDown())
		&& !InKeyEvent.IsShiftDown()
		&& !InKeyEvent.IsAltDown()
		&& InKeyEvent.GetKey() == EKeys::B
		&& CanBrowse())
	{
		OnBrowseClicked();
		return FReply::Handled();
	}

	// Only fire on plain key presses (no modifiers) - leaves Ctrl+1 / Alt+2
	// etc. free for stock editor shortcuts.
	if (InKeyEvent.IsControlDown() || InKeyEvent.IsShiftDown()
		|| InKeyEvent.IsAltDown() || InKeyEvent.IsCommandDown())
	{
		return FReply::Unhandled();
	}

	const FKey Key = InKeyEvent.GetKey();
	const bool bHandled =
		(Key == EKeys::One && (TrySetMode(EShotEditorMode::Drag), true)) ||
		(Key == EKeys::Two && (TrySetMode(EShotEditorMode::Free), true));

	if (bHandled)
	{
		// Restore keyboard focus to this root widget after mode shortcuts.
		// Free-exit confirmation lives in the status bar, so focus does not
		// leave Slate.
		FSlateApplication::Get().SetKeyboardFocus(SharedThis(this), EFocusCause::SetDirectly);
		return FReply::Handled();
	}

	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}


#undef LOCTEXT_NAMESPACE
