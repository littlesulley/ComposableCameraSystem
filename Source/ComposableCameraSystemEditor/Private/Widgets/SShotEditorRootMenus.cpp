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


namespace
{
	FString BuildInstanceTimeSuffix(const UMovieSceneComposableCameraInstanceTrack& Track)
	{
		const UMovieScene* MovieScene = Track.GetTypedOuter<UMovieScene>();
		if (!MovieScene)
		{
			return FString();
		}
		const TArray<UMovieSceneSection*>& Sections = Track.GetAllSections();
		if (Sections.IsEmpty() || !Sections[0])
		{
			return TEXT("(No active clip)");
		}
		const FFrameRate TickResolution = MovieScene->GetTickResolution();
		const TRange<FFrameNumber> Range = Sections[0]->GetRange();
		if (Range.HasLowerBound() && Range.HasUpperBound())
		{
			const double StartSec = TickResolution.AsSeconds(FFrameTime(Range.GetLowerBoundValue()));
			const double EndSec = TickResolution.AsSeconds(FFrameTime(Range.GetUpperBoundValue()));
			return FString::Printf(TEXT("(%.2fs - %.2fs)"), StartSec, EndSec);
		}
		return TEXT("(Unbounded)");
	}

	struct FLSShotMenuEntry
	{
		TWeakObjectPtr<UMovieSceneComposableCameraInstanceTrack> Track;
		FString GroupLabel;
		FString TitleLabel;
		FString TimeRowSuffix;
		bool bIsCurrent = false;
	};
}

namespace
{
FText BuildInstanceContextChain(const UMovieSceneComposableCameraInstanceTrack& Track)
{
	UMovieScene* Scene = Track.GetTypedOuter<UMovieScene>();
	const auto* Sequence = Track.GetTypedOuter<UMovieSceneSequence>();
	const FGuid Binding = Track.FindObjectBindingGuid();
	return FText::Format(LOCTEXT("InstanceBreadcrumb", "{0} / {1}"),
		FText::FromString(Sequence ? Sequence->GetName() : FString()),
		Scene && Binding.IsValid() ? Scene->GetObjectDisplayName(Binding) : Track.GetDisplayName());
}
}

FText SShotEditorRoot::BuildHostContextChain() const
{
	if (const auto* Track = AuthoringSession->GetInstanceTrack())
		return BuildInstanceContextChain(*Track);
	if (AuthoringSession->IsSequenceDraft())
		return FText::Format(LOCTEXT("NamedSequenceDraftBreadcrumb", "{0} / {1} (Draft)"),
			FText::FromString(AuthoringSession->GetSequence()->GetName()), AuthoringSession->GetDraftName());
	if (!ActiveShot)
	{
		return LOCTEXT("NoShotLoadedLabel", "Create -> Choose a Shot template, Camera Type, or Create Empty Shot");
	}

	UObject* Host = ActiveHost.Get();
	if (!Host)
	{
		return LOCTEXT("ActiveHostStaleLabel", "Host destroyed");
	}

	// Standalone ShotAsset host -> just the asset name (no parent chain
	// makes sense - the asset is the endpoint).
	if (const UComposableCameraShotAsset* ShotAsset = Cast<UComposableCameraShotAsset>(Host))
	{
		if (ShotAsset->HasAnyFlags(RF_Transient))
			return AuthoringSession->GetDraftName().IsEmpty() ? LOCTEXT("DraftShot", "Draft Shot (use Save as Preset to keep it)")
				: FText::Format(LOCTEXT("NamedDraftShot", "{0} (Draft)"), AuthoringSession->GetDraftName());
		return FText::FromString(ShotAsset->GetName());
	}

	// Camera-graph node host (CompositionFramingNode, possibly other
	// solver-aware nodes in the future) -> "{TypeAsset} -> {Node}".
	if (const UComposableCameraCameraNodeBase* Node =
			Cast<UComposableCameraCameraNodeBase>(Host))
	{
		const UComposableCameraTypeAsset* TypeAsset =
			Node->GetTypedOuter<UComposableCameraTypeAsset>();
		const FString AssetName = TypeAsset
			? TypeAsset->GetName()
			: Node->GetOutermost()->GetName();
		return FText::FromString(FString::Printf(TEXT("%s -> %s"), *AssetName, *Node->GetName()));
	}

	// Unknown host shape - show enough identity for the designer to see what's
	// bound rather than a blank label.
	return FText::Format(LOCTEXT("ActiveHostFmt", "{0} ({1})"),
		FText::FromString(Host->GetName()),
		FText::FromString(Host->GetClass()->GetName()));
}

EVisibility SShotEditorRoot::GetLSShotsComboVisibility() const
{
	return AuthoringSession && AuthoringSession->GetInstanceTrack()
		? EVisibility::Visible : EVisibility::Collapsed;
}

TSharedRef<SWidget> SShotEditorRoot::BuildLSShotsMenu()
{
	UMovieSceneComposableCameraInstanceTrack* CurrentTrack =
		AuthoringSession ? AuthoringSession->GetInstanceTrack() : nullptr;
	UMovieScene* MovieScene = CurrentTrack ? CurrentTrack->GetTypedOuter<UMovieScene>() : nullptr;
	if (!MovieScene)
	{
		return SNew(SBox)
			.WidthOverride(420.f)
			.Padding(10.f)
			[SNew(STextBlock)
				.Text(LOCTEXT("LSShotsNoLS", "No LevelSequence resolved."))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())];
	}

	TSharedRef<TArray<FLSShotMenuEntry>> Entries = MakeShared<TArray<FLSShotMenuEntry>>();
	TSet<const UMovieSceneComposableCameraInstanceTrack*> SeenTracks;
	auto AddTrackEntry = [Entries, &SeenTracks, CurrentTrack, MovieScene](UMovieSceneComposableCameraInstanceTrack* Track)
	{
		if (!Track || SeenTracks.Contains(Track))
		{
			return;
		}
		SeenTracks.Add(Track);
		const FGuid Binding = Track->FindObjectBindingGuid();
		const FString CameraName = Binding.IsValid()
			? MovieScene->GetObjectDisplayName(Binding).ToString()
			: Track->GetDisplayName().ToString();
		FLSShotMenuEntry Entry;
		Entry.Track = Track;
		Entry.GroupLabel = Track->Instance && Track->Instance->bComposition ? TEXT("Composition Shots") : TEXT("Camera Instances");
		Entry.TitleLabel = CameraName;
		Entry.TimeRowSuffix = BuildInstanceTimeSuffix(*Track);
		Entry.bIsCurrent = (Track == CurrentTrack);
		Entries->Add(MoveTemp(Entry));
	};

	for (const FMovieSceneBinding& Binding : MovieScene->GetBindings())
	{
		for (UMovieSceneTrack* Track : Binding.GetTracks())
		{
			AddTrackEntry(Cast<UMovieSceneComposableCameraInstanceTrack>(Track));
		}
	}
	for (UMovieSceneTrack* Track : MovieScene->GetTracks())
	{
		AddTrackEntry(Cast<UMovieSceneComposableCameraInstanceTrack>(Track));
	}

	TSharedRef<FString> SearchText = MakeShared<FString>();
	TSharedRef<TSharedPtr<SScrollBox>> ResultsBoxRef = MakeShared<TSharedPtr<SScrollBox>>();
	TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);

	auto AddEmptyRow = [ResultsBoxRef](const FText& Message)
	{
		if (!ResultsBoxRef->IsValid())
		{
			return;
		}
		(*ResultsBoxRef)->AddSlot()
			.Padding(8.f, 10.f)
			[SNew(STextBlock)
				.Text(Message)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())];
	};

	auto RebuildResults = [WeakSelf, Entries, SearchText, ResultsBoxRef, AddEmptyRow]()
	{
		using ComposableCameraSystem::ShotEditorMenu::MatchesSearchFilter;

		if (!ResultsBoxRef->IsValid())
		{
			return;
		}

		(*ResultsBoxRef)->ClearChildren();
		if (Entries->Num() == 0)
		{
			AddEmptyRow(LOCTEXT("LSShotsEmpty", "No Camera Instances in this LevelSequence."));
			return;
		}

		FString LastGroupLabel;
		bool bAnyVisible = false;
		for (const FLSShotMenuEntry& Entry : *Entries)
		{
			if (!MatchesSearchFilter(Entry.GroupLabel, Entry.TitleLabel, Entry.TimeRowSuffix, *SearchText))
			{
				continue;
			}

			if (LastGroupLabel != Entry.GroupLabel)
			{
				LastGroupLabel = Entry.GroupLabel;
				(*ResultsBoxRef)->AddSlot()
					.Padding(8.f, bAnyVisible ? 8.f : 2.f, 8.f, 2.f)
					[SNew(STextBlock)
						.Text(FText::FromString(Entry.GroupLabel))
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())];
			}

			const TWeakObjectPtr<UMovieSceneComposableCameraInstanceTrack> WeakTrack = Entry.Track;
			const bool bIsCurrent = Entry.bIsCurrent;
			const FSlateColor TitleColor = bIsCurrent
				? FSlateColor(FLinearColor(1.f, 0.95f, 0.55f, 1.f))
				: FSlateColor::UseForeground();

			(*ResultsBoxRef)->AddSlot()
				.Padding(4.f, 1.f)
				[SNew(SButton)
					.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FButtonStyle>("SimpleButton"))
					.ContentPadding(FMargin(6.f, 4.f))
					.OnClicked_Lambda([WeakSelf, WeakTrack, bIsCurrent]() -> FReply
					{
						if (bIsCurrent)
						{
							return FReply::Handled();
						}
						if (UMovieSceneComposableCameraInstanceTrack* Live = WeakTrack.Get())
						{
							if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin(); Self && Self->LSShotsCombo.IsValid())
							{
								Self->LSShotsCombo->SetIsOpen(false);
							}
							FComposableCameraShotEditor::OpenForCameraInstance(Live);
						}
						return FReply::Handled();
					})
					[SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(0.f, 0.f, 6.f, 0.f)
						[SNew(SImage)
							.Image(FAppStyle::GetBrush("Icons.Check"))
							.Visibility(bIsCurrent ? EVisibility::Visible : EVisibility::Hidden)]

						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						.VAlign(VAlign_Center)
						[SNew(STextBlock)
							.Text(FText::FromString(Entry.TitleLabel))
							.ColorAndOpacity(TitleColor)]

						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(12.f, 0.f, 0.f, 0.f)
						[SNew(STextBlock)
							.Text(FText::FromString(Entry.TimeRowSuffix))
							.ColorAndOpacity(FSlateColor::UseSubduedForeground())]]];

			bAnyVisible = true;
		}

		if (!bAnyVisible)
		{
			AddEmptyRow(LOCTEXT("LSShotsNoMatches", "No matching cameras."));
		}
	};

	TSharedPtr<SScrollBox> ResultsBox;
	TSharedRef<SWidget> MenuWidget = SNew(SBox)
		.WidthOverride(460.f)
		.MaxDesiredHeight(520.f)
		[SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(6.f)
			[SNew(SVerticalBox)
				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.f, 0.f, 0.f, 6.f)
				[SNew(SSearchBox)
					.HintText(LOCTEXT("LSShotsSearchHint", "Search shots, tracks, or time"))
					.OnTextChanged_Lambda([SearchText, RebuildResults](const FText& NewText)
					{
						*SearchText = NewText.ToString();
						RebuildResults();
					})]

				+ SVerticalBox::Slot()
				.FillHeight(1.f)
				[SAssignNew(ResultsBox, SScrollBox)]]];

	*ResultsBoxRef = ResultsBox;
	RebuildResults();
	return MenuWidget;
}

TSharedRef<SWidget> SShotEditorRoot::BuildHistoryMenu()
{
	FMenuBuilder MenuBuilder(/*bShouldCloseAfterSelect=*/true, /*CommandList=*/nullptr);

	FShotEditorHistory::Get().PruneUnavailable();
	const TArray<FShotEditorHistoryEntry>& Entries =
		FShotEditorHistory::Get().GetEntries();
	MenuBuilder.BeginSection("RecentSources", LOCTEXT("RecentSources", "Recent sources - newest first"));
	if (Entries.IsEmpty())
	{
		MenuBuilder.AddMenuEntry(LOCTEXT("HistoryEmpty", "No recent sources. Open a Shot to get started."),
			FText::GetEmpty(), FSlateIcon(), FUIAction(),
			NAME_None, EUserInterfaceActionType::None);
		MenuBuilder.EndSection();
		return MenuBuilder.MakeWidget();
	}

	for (const FShotEditorHistoryEntry& Entry: Entries)
	{
		const TWeakObjectPtr<UObject> WeakHost = Entry.Host;
		const FSoftObjectPath HostPath = Entry.HostPath;

		const auto Presentation = ComposableCameraSystem::ShotRecentMenu::Describe(WeakHost.Get(), Entry.DisplayLabel);
		MenuBuilder.AddMenuEntry(
			FUIAction(FExecuteAction::CreateLambda([WeakHost, HostPath]()
				{
					// Re-resolve through the singleton so the live-then-
					// path fallback stays single-source.
					FShotEditorHistoryEntry Snapshot;
					Snapshot.Host = WeakHost;
					Snapshot.HostPath = HostPath;
					UObject* Host = FShotEditorHistory::ResolveHost(Snapshot);
					if (!Host)
					{
						FShotEditorHistory::Get().PruneUnavailable();
						return;
					}
					if (const auto* Values = Cast<UComposableCameraInstanceData>(Host))
					{
						FComposableCameraShotEditor::OpenForCameraInstance(Values->GetTypedOuter<UMovieSceneComposableCameraInstanceTrack>());
						return;
					}
					FComposableCameraShot* Shot = nullptr;
					if (UComposableCameraShotAsset* Asset =
							Cast<UComposableCameraShotAsset>(Host))
					{
						Shot = &Asset->Shot;
					}
					else if (UComposableCameraCompositionFramingNode* Composition =
							Cast<UComposableCameraCompositionFramingNode>(Host))
					{
						Shot = &Composition->Shot;
					}
					FComposableCameraShotEditor::OpenForShot(Shot, Host);
				}),
				FCanExecuteAction::CreateLambda([WeakHost]()
				{
					return FShotEditorHistory::IsHostAvailable(WeakHost.Get());
				})),
			ComposableCameraSystem::ShotRecentMenu::MakeEntry(Presentation, WeakHost == ActiveHost),
			NAME_None, Presentation.ToolTip);
	}

	MenuBuilder.EndSection();
	return MenuBuilder.MakeWidget(nullptr, 520);
}


// Asset toolbar

namespace
{
	/** Walk the host's outer chain to find the asset (the UObject whose
	 * outer is the package). Returns null when the host is null or
	 * somehow lacks a package - neither path should happen in practice
	 * but the null-guard keeps the toolbar safe under teardown races. */
	UObject* ResolveOutermostAsset(UObject* Host)
	{
		if (!Host)
		{
			return nullptr;
		}
		if (Host->HasAnyFlags(RF_Transient) || Host->GetOutermost() == GetTransientPackage()) return nullptr;
		UObject* Asset = Host;
		while (UObject* Outer = Asset->GetOuter())
		{
			if (Outer->IsA<UPackage>())
			{
				break;
			}
			Asset = Outer;
		}
		// Asset is now the topmost UObject below the package (the "primary
		// asset"). For a CompositionFramingNode host, that's the parent
		// CameraTypeAsset; for a Section host, that's the LevelSequence;
		// for a ShotAsset host, that's the ShotAsset itself.
		return (Asset && Asset->GetOutermost() != Asset) ? Asset: nullptr;
	}
}

TSharedRef<SWidget> SShotEditorRoot::BuildHeaderArea()
{
	const TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);
	return SNew(SVerticalBox)
		+ SVerticalBox::Slot()
		.AutoHeight()
		[BuildTopBar()]

		+ SVerticalBox::Slot().AutoHeight().Padding(8.f, 4.f)
		[SNew(SHorizontalBox)
			.Visibility_Lambda([WeakSelf]()
			{
				const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
				return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->GetHost() ? EVisibility::Visible : EVisibility::Collapsed;
			})
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center)
			[SNew(SBorder).BorderImage(FAppStyle::GetBrush("WhiteBrush")).BorderBackgroundColor(FStyleColors::Secondary).Padding(8.f, 3.f)
				[SNew(STextBlock).Tag(FName(TEXT("ShotEditor.SourceState"))).Font(FCoreStyle::GetDefaultFontStyle("Bold", 9))
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						if (!Self.IsValid() || !Self->AuthoringSession) return FText::GetEmpty();
						const auto* Host = Self->AuthoringSession->GetHost();
						if (Self->AuthoringSession->IsSequenceDraft()) return LOCTEXT("StateDraft", "Draft");
						if (Self->AuthoringSession->GetInstanceTrack()) return LOCTEXT("StateInSequence", "In Sequence");
						if (Host && Host->HasAnyFlags(RF_Transient)) return LOCTEXT("StateDraft", "Draft");
						return LOCTEXT("StateAsset", "Asset");
					})]]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(8.f, 0.f)
			[SNew(STextBlock).Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
				.Text(LOCTEXT("EditingUnavailable", "Editing unavailable"))
				.Visibility_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->CanEdit() ? EVisibility::Collapsed : EVisibility::Visible;
				})]
			+ SHorizontalBox::Slot().FillWidth(1.f).VAlign(VAlign_Center)
			[SNew(SButton).ButtonStyle(FAppStyle::Get(), "SimpleButton").HAlign(HAlign_Left)
				.Visibility_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->IsGenericInstance() ? EVisibility::Visible : EVisibility::Collapsed;
				})
				.IsEnabled_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					const auto* Values = Self.IsValid() && Self->AuthoringSession ? Self->AuthoringSession->GetInstanceValues() : nullptr;
					return GEditor && Values && IsValid(Values->Camera.TypeAsset);
				})
				.ToolTipText(LOCTEXT("OpenSourceTypeTip", "Open the source Camera Type asset."))
				.OnClicked_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					const auto* Values = Self.IsValid() && Self->AuthoringSession ? Self->AuthoringSession->GetInstanceValues() : nullptr;
					if (GEditor && Values && IsValid(Values->Camera.TypeAsset))
						GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Values->Camera.TypeAsset.Get());
					return FReply::Handled();
				})
				[SNew(STextBlock).OverflowPolicy(ETextOverflowPolicy::Ellipsis).Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						const auto* Values = Self.IsValid() && Self->AuthoringSession ? Self->AuthoringSession->GetInstanceValues() : nullptr;
						return FText::Format(LOCTEXT("SourceCameraType", "Source: {0}"), Values && Values->Camera.TypeAsset
							? FText::FromString(Values->Camera.TypeAsset->GetName()) : LOCTEXT("MissingCameraType", "Missing Camera Type"));
					})]]]

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.f, 2.f, 0.f, 0.f)
		[BuildStatusBar()];
}

TSharedRef<SWidget> SShotEditorRoot::BuildTopBar()
{
	const TWeakPtr<SShotEditorRoot> WeakSelf = SharedThis(this);
	return SNew(SBorder)
		.BorderImage(ComposableCameraSystem::ShotEditorStyle::NavigationBrush())
		.BorderBackgroundColor(FLinearColor::White)
		.Padding(8.f, 4.f)
		[SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[BuildAssetToolbar()]

			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			.Padding(8.f, 0.f, 8.f, 0.f)
			[SAssignNew(HostNameLabel, STextBlock)
				.Text(BuildHostContextChain())
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				.ToolTipText_Lambda([WeakSelf]()
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() ? Self->BuildHostContextChain() : FText::GetEmpty();
				})
				.ColorAndOpacity(FLinearColor(0.9f, 0.9f, 0.95f, 1.f))]

			// "Shots" - dropdown of all Shot sections in the active host's
			// parent LevelSequence. Hidden in non-LS contexts.
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 4.f, 0.f)
			[SAssignNew(LSShotsCombo, SComboButton)
				.Visibility(this, &SShotEditorRoot::GetLSShotsComboVisibility)
				.ToolTipText(LOCTEXT("LSShotsTooltip",
					"Jump to another Shot section in this LevelSequence. "
					"Only shown when the active Shot's host is a "
					"Sequencer Section - for CameraTypeAsset / "
					"standalone ShotAsset hosts there's no sibling list."))
				.OnGetMenuContent(this, &SShotEditorRoot::BuildLSShotsMenu)
				.ButtonContent()
				[SNew(STextBlock).Text(LOCTEXT("LSShotsLabel", "Shots"))]]

			// "Recent" - last 20 hosts the editor was bound to (most recent
			// first). Backed by FShotEditorHistory.
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 8.f, 0.f)
			[SNew(SComboButton)
				.ToolTipText(LOCTEXT("HistoryTooltip",
					"Reopen a recently edited Shot or camera instance. The last 20 sources are saved "
					"for this project across editor restarts, newest first."))
				.OnGetMenuContent(this, &SShotEditorRoot::BuildHistoryMenu)
				.ButtonContent()
				[SNew(STextBlock).Text(LOCTEXT("HistoryLabel", "Recent"))]]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[SNew(SSegmentedControl<EShotEditorMode>).Tag(FName(TEXT("ShotEditor.ModeSelector"))).Style(ComposableCameraSystem::ShotEditorStyle::ModeStyle())
				.Value_Lambda([WeakSelf]() -> EShotEditorMode
				{
					const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
					return Self.IsValid() && Self->Viewport.IsValid()
						? Self->Viewport->GetMode()
						: EShotEditorMode::Drag;
				})
				.OnValueChanged_Lambda([WeakSelf](EShotEditorMode NewMode)
				{
					if (const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin())
					{
						Self->TrySetMode(NewMode);
					}
				})
				+ SSegmentedControl<EShotEditorMode>::Slot(EShotEditorMode::Drag)
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->IsGenericInstance() ? LOCTEXT("ModeCamera", "Camera") : LOCTEXT("ModeDrag", "Compose");
					})
					.ToolTip_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->IsGenericInstance() ? LOCTEXT("ModeCameraTip", "View this camera's evaluated output. Edit its exposed inputs in Parameters and Subjects.") : LOCTEXT("ModeDragTip",
						"Compose: the Shot drives the camera. Drag visible guides "
						"to edit composition; wheel adjusts follow distance, Alt+RMB "
						"adjusts roll. Select Follow, Aim or Subjects to show their guides.");
					})
				+ SSegmentedControl<EShotEditorMode>::Slot(EShotEditorMode::Free)
					.Text(LOCTEXT("ModeFree", "Inspect"))
					.ToolTip_Lambda([WeakSelf]()
					{
						const TSharedPtr<SShotEditorRoot> Self = WeakSelf.Pin();
						return Self.IsValid() && Self->AuthoringSession && Self->AuthoringSession->IsGenericInstance() ? LOCTEXT("GenericInspectTip", "Freely inspect the level. Returning to Camera restores its evaluated view without changing inputs.") : LOCTEXT("ModeFreeTip",
						"Inspect: freely orbit, pan and dolly the preview camera. "
						"Guides are read-only; lens and focus still preview live. "
						"Alt+RMB adjusts roll on editable Shots. Returning to Compose "
						"shows Save / Discard / Stay for the current framing.");
					})]];
}

TSharedRef<SWidget> SShotEditorRoot::BuildStatusBar()
{
	return SNew(SBorder)
		.Visibility(this, &SShotEditorRoot::GetStatusBarVisibility)
		.BorderBackgroundColor(this, &SShotEditorRoot::GetStatusBarBackgroundColor)
		.Padding(6.f, 4.f)
		[SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			[SNew(STextBlock)
				.Text(this, &SShotEditorRoot::GetStatusBarText)
				.AutoWrapText(true)
				.ColorAndOpacity(this, &SShotEditorRoot::GetStatusBarTextColor)]
			+ SHorizontalBox::Slot().AutoWidth().VAlign(VAlign_Center).Padding(6.f, 0.f)
			[SNew(SButton).Tag(FName(TEXT("ShotEditor.RevealDiagnostic")))
				.Visibility(this, &SShotEditorRoot::GetStatusBarDiagnosticActionVisibility)
				.IsEnabled(this, &SShotEditorRoot::CanRevealDiagnostic)
				.OnClicked(this, &SShotEditorRoot::OnRevealDiagnosticClicked)
				.ToolTipText(LOCTEXT("RevealDiagnosticTip", "Open and highlight the related parameters."))
				[SNew(STextBlock).Text(LOCTEXT("RevealDiagnostic", "Show parameters"))]]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.f, 0.f, 0.f, 0.f)
			[SNew(SHorizontalBox)
				.Visibility(this, &SShotEditorRoot::GetStatusBarFreeExitActionsVisibility)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				[SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.IsEnabled(this, &SShotEditorRoot::CanSaveFreeExitStatus)
					.OnClicked(this, &SShotEditorRoot::OnFreeExitStatusSaveClicked)
					.ToolTipText(this, &SShotEditorRoot::GetFreeExitStatusSaveTooltip)
					[SNew(STextBlock)
						.Text(LOCTEXT("FreeExitPromptSave", "Save"))]]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(4.f, 0.f, 0.f, 0.f)
				[SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.OnClicked(this, &SShotEditorRoot::OnFreeExitStatusDiscardClicked)
					.ToolTipText(LOCTEXT("FreeExitPromptDiscardTooltip",
						"Discard the Free camera pose and switch modes."))
					[SNew(STextBlock)
						.Text(LOCTEXT("FreeExitPromptDiscard", "Discard"))]]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.Padding(4.f, 0.f, 0.f, 0.f)
				[SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.OnClicked(this, &SShotEditorRoot::OnFreeExitStatusStayClicked)
					.ToolTipText(LOCTEXT("FreeExitPromptStayTooltip",
						"Stay in Free mode."))
					[SNew(STextBlock)
						.Text(LOCTEXT("FreeExitPromptStay", "Stay"))]]]];
}

EVisibility SShotEditorRoot::GetStatusBarVisibility() const
{
	if (AuthoringSession->IsGenericInstance()) return CachedGenericStatus.IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
	const EShotEditorMode CurrentMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	const ComposableCameraSystem::ShotEditorStatusBar::FShotEditorStatusBarState State =
		ComposableCameraSystem::ShotEditorStatusBar::ResolveStatusBarState(
			ActiveShot != nullptr,
			ActiveHost.IsValid(),
			bHasPendingFreeExitMode,
			CurrentMode, CachedDiagnostic.HasIssue());
	return ComposableCameraSystem::ShotEditorStatusBar::ShouldShowStatusBar(State)
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

EVisibility SShotEditorRoot::GetStatusBarFreeExitActionsVisibility() const
{
	if (AuthoringSession->IsGenericInstance()) return EVisibility::Collapsed;
	const EShotEditorMode CurrentMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	const ComposableCameraSystem::ShotEditorStatusBar::FShotEditorStatusBarState State =
		ComposableCameraSystem::ShotEditorStatusBar::ResolveStatusBarState(
			ActiveShot != nullptr,
			ActiveHost.IsValid(),
			bHasPendingFreeExitMode,
			CurrentMode, CachedDiagnostic.HasIssue());
	return State.Actions == ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarActions::FreeExit
		? EVisibility::Visible
		: EVisibility::Collapsed;
}

FSlateColor SShotEditorRoot::GetStatusBarBackgroundColor() const
{
	if (AuthoringSession->IsGenericInstance()) return FSlateColor(FLinearColor(0.16f, 0.12f, 0.05f, 1.f));
	const EShotEditorMode CurrentMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	const ComposableCameraSystem::ShotEditorStatusBar::FShotEditorStatusBarState State =
		ComposableCameraSystem::ShotEditorStatusBar::ResolveStatusBarState(
			ActiveShot != nullptr,
			ActiveHost.IsValid(),
			bHasPendingFreeExitMode,
			CurrentMode, CachedDiagnostic.HasIssue());

	switch (State.Kind)
	{
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Info:
		return FSlateColor(FLinearColor(0.06f, 0.09f, 0.12f, 1.f));
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Warning:
		return FSlateColor(FLinearColor(0.16f, 0.12f, 0.05f, 1.f));
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Hidden:
	default:
		return FSlateColor(FLinearColor::Transparent);
	}
}

FSlateColor SShotEditorRoot::GetStatusBarTextColor() const
{
	if (AuthoringSession->IsGenericInstance()) return FSlateColor(FLinearColor(0.95f, 0.88f, 0.66f, 1.f));
	const EShotEditorMode CurrentMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	const ComposableCameraSystem::ShotEditorStatusBar::FShotEditorStatusBarState State =
		ComposableCameraSystem::ShotEditorStatusBar::ResolveStatusBarState(
			ActiveShot != nullptr,
			ActiveHost.IsValid(),
			bHasPendingFreeExitMode,
			CurrentMode, CachedDiagnostic.HasIssue());

	switch (State.Kind)
	{
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Info:
		return FSlateColor(FLinearColor(0.72f, 0.82f, 0.92f, 1.f));
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Warning:
		return FSlateColor(FLinearColor(0.95f, 0.88f, 0.66f, 1.f));
	case ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarKind::Hidden:
	default:
		return FSlateColor::UseForeground();
	}
}

FText SShotEditorRoot::GetStatusBarText() const
{
	if (AuthoringSession->IsGenericInstance()) return CachedGenericStatus;
	const EShotEditorMode CurrentMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	const ComposableCameraSystem::ShotEditorStatusBar::FShotEditorStatusBarState State =
		ComposableCameraSystem::ShotEditorStatusBar::ResolveStatusBarState(
			ActiveShot != nullptr,
			ActiveHost.IsValid(),
			bHasPendingFreeExitMode,
			CurrentMode, CachedDiagnostic.HasIssue());

	if (State.Actions == ComposableCameraSystem::ShotEditorStatusBar::EShotEditorStatusBarActions::FreeExit)
	{
		if (PendingFreeExitStatus == EShotEditorReverseSolveStatus::Ok)
		{
			return LOCTEXT("FreeExitPromptReady",
				"Free camera moved. Save framing before leaving Free?");
		}

		return FText::Format(LOCTEXT("FreeExitPromptUnavailable",
			"Free camera moved. Save unavailable: {0}"),
			ShotEditorReverseSolveStatusToText(PendingFreeExitStatus));
	}

	if (ActiveShot && !ActiveHost.IsValid())
	{
		return LOCTEXT("StatusBarHostDestroyed",
			"Host destroyed. Shot context cleared; reopen from the source asset or Sequencer section.");
	}

	if (!ActiveShot)
	{
		return LOCTEXT("StatusBarNoShotLoaded",
			"No Shot loaded. Open a Shot from a CompositionFramingNode, Shot asset, or Sequencer section.");
	}

	return CachedDiagnosticText;
}

EVisibility SShotEditorRoot::GetStatusBarDiagnosticActionVisibility() const
{
	if (AuthoringSession->IsGenericInstance()) return EVisibility::Collapsed;
	using namespace ComposableCameraSystem::ShotEditorStatusBar;
	const auto State = ResolveStatusBarState(ActiveShot != nullptr, ActiveHost.IsValid(), bHasPendingFreeExitMode,
		Viewport ? Viewport->GetMode() : EShotEditorMode::Drag, CachedDiagnostic.HasIssue());
	return State.Actions == EShotEditorStatusBarActions::Diagnostic ? EVisibility::Visible : EVisibility::Collapsed;
}

bool SShotEditorRoot::CanRevealDiagnostic() const
{
	return Viewport && AuthoringPanel && ActiveShot && ActiveHost.IsValid()
		&& Viewport->GetPreviewDiagnostic().HasIssue()
		&& Viewport->GetPreviewDiagnostic() == CachedDiagnostic
		&& Viewport->GetPreviewDiagnostic().Issue != EShotEditorDiagnosticIssue::SourceUnavailable
		&& !Viewport->IsEditingGesture() && !AuthoringSession->IsEditing()
		&& (!GEditor || !GEditor->IsTransactionActive());
}

FReply SShotEditorRoot::OnRevealDiagnosticClicked()
{
	if (CanRevealDiagnostic()) AuthoringPanel->RevealDiagnostic(Viewport->GetPreviewDiagnostic());
	return FReply::Handled();
}

FText SShotEditorRoot::GetFreeExitStatusSaveTooltip() const
{
	if (PendingFreeExitStatus == EShotEditorReverseSolveStatus::Ok)
	{
		return LOCTEXT("FreeExitPromptSaveTooltip",
			"Save the current Free camera pose into Shot params and switch modes.");
	}

	return FText::Format(LOCTEXT("FreeExitPromptSaveUnavailableTooltip",
		"Save is unavailable: {0}"),
		ShotEditorReverseSolveStatusToText(PendingFreeExitStatus));
}

bool SShotEditorRoot::CanSaveFreeExitStatus() const
{
	return bHasPendingFreeExitMode
		&& ActiveShot
		&& ActiveHost.IsValid()
		&& Viewport.IsValid()
		&& AuthoringSession->CanEdit()
		&& PendingFreeExitStatus == EShotEditorReverseSolveStatus::Ok;
}

FReply SShotEditorRoot::OnFreeExitStatusSaveClicked()
{
	ApplyPendingFreeExitMode(/*SaveCurrentCamera=*/true);
	return FReply::Handled();
}

FReply SShotEditorRoot::OnFreeExitStatusDiscardClicked()
{
	ApplyPendingFreeExitMode(/*SaveCurrentCamera=*/false);
	return FReply::Handled();
}

FReply SShotEditorRoot::OnFreeExitStatusStayClicked()
{
	ClearPendingFreeExitMode();
	return FReply::Handled();
}

TSharedRef<SWidget> SShotEditorRoot::BuildAssetToolbar()
{
	FToolBarBuilder ToolbarBuilder(/*InCommandList=*/nullptr,
		FMultiBoxCustomization::None);
	ToolbarBuilder.SetStyle(&FAppStyle::Get(), "AssetEditorToolbar");

	ToolbarBuilder.BeginSection("Asset");
	{
		// Use the modern `Icons.*` style names - they're registered as
		// 20x20 SVG brushes engine-wide, so Save / Browse / Refresh end up
		// the same size. The legacy `AssetEditor.SaveAsset` brush is a
		// 40x40 PNG meant for the big asset-editor toolbar, while
		// `SystemWideCommands.FindInContentBrowser` is a 20x20 - mixing
		// them gave inconsistent button sizes.
		ToolbarBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSP(this, &SShotEditorRoot::OnSaveClicked),
				FCanExecuteAction::CreateSP(this, &SShotEditorRoot::CanSave)),
			NAME_None,
			LOCTEXT("ToolbarSave", "Save"),
			LOCTEXT("ToolbarSaveTooltip",
				"Save the asset that contains the active Shot's host. For a "
				"CompositionFramingNode host this is the parent CameraTypeAsset; "
				"for a Sequencer Section host it's the LevelSequence; for a "
				"ShotAsset host it's the asset itself."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Save"));

		ToolbarBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSP(this, &SShotEditorRoot::OnBrowseClicked),
				FCanExecuteAction::CreateSP(this, &SShotEditorRoot::CanBrowse)),
			NAME_None,
			LOCTEXT("ToolbarBrowse", "Browse"),
			LOCTEXT("ToolbarBrowseTooltip",
				"Show the active host's containing asset in the Content Browser."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.BrowseContent"));
	}
	ToolbarBuilder.EndSection();

	ToolbarBuilder.BeginSection("Details");
	{
		ToolbarBuilder.AddToolBarButton(FUIAction(FExecuteAction::CreateSP(this, &SShotEditorRoot::OnRefreshClicked)),
			NAME_None,
			LOCTEXT("ToolbarRefresh", "Refresh"),
			LOCTEXT("ToolbarRefreshTooltip",
				"Rebuild the Details panel's binding to the active Shot. "
				"Useful when a host-level edit didn't propagate cleanly."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Refresh"));
	}
	ToolbarBuilder.EndSection();

	return ToolbarBuilder.MakeWidget();
}

void SShotEditorRoot::OnSaveClicked()
{
	if (!CanSave()) return;
	UObject* Host = ActiveHost.Get();
	if (!Host)
	{
		return;
	}
	UPackage* Pkg = Host->GetOutermost();
	if (!Pkg)
	{
		return;
	}
	// Standard editor save path - runs source-control checkout / dirty
	// dialog as needed. `bCheckDirty=false` so we save unconditionally
	// (designer hit Save explicitly).
	TArray<UPackage*> Packages = { Pkg };
	FEditorFileUtils::PromptForCheckoutAndSave(Packages, /*bCheckDirty=*/false, /*bPromptToSave=*/false);
}

bool SShotEditorRoot::CanSave() const
{
	return ActiveHost.IsValid() && !ActiveHost->HasAnyFlags(RF_Transient) && ActiveHost->GetOutermost() != GetTransientPackage();
}

void SShotEditorRoot::OnBrowseClicked()
{
	UObject* Asset = ResolveOutermostAsset(ActiveHost.Get());
	if (!Asset || !GEditor)
	{
		return;
	}
	GEditor->SyncBrowserToObjects(TArray<UObject*>{ Asset });
}

bool SShotEditorRoot::CanBrowse() const
{
	return ResolveOutermostAsset(ActiveHost.Get()) != nullptr;
}

void SShotEditorRoot::OnRefreshClicked()
{
	AuthoringSession->RequestPreview();
	bAuthoringRefreshPending = true;
}

FReply SShotEditorRoot::OnResetViewportCameraClicked()
{
	if (Viewport.IsValid())
	{
		Viewport->ResetViewToShot();
	}
	return FReply::Handled();
}

bool SShotEditorRoot::CanResetViewportCamera() const
{
	using namespace ComposableCameraSystem::ShotEditorViewportToolbar;
	const EShotEditorMode ViewportMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	return IsToolbarActionEnabled(EViewportToolbarAction::ResetView,
		Viewport.IsValid(),
		ActiveShot != nullptr && ActiveHost.IsValid(),
		ViewportMode);
}

void SShotEditorRoot::OnCopyViewportCameraTransformClicked()
{
	if (Viewport.IsValid())
	{
		Viewport->CopyCurrentCameraTransformToClipboard();
	}
}

bool SShotEditorRoot::CanCopyViewportCameraTransform() const
{
	return Viewport.IsValid();
}

ECheckBoxState SShotEditorRoot::GetViewportDiagnosticHudCheckState() const
{
	return Viewport.IsValid() && Viewport->GetShowDiagnosticHud()
		? ECheckBoxState::Checked
		: ECheckBoxState::Unchecked;
}

void SShotEditorRoot::OnViewportDiagnosticHudToggled(ECheckBoxState NewState)
{
	if (Viewport.IsValid())
	{
		Viewport->SetShowDiagnosticHud(NewState == ECheckBoxState::Checked);
		SavePersistedLayoutState();
	}
}

bool SShotEditorRoot::CanToggleViewportDiagnosticHud() const
{
	using namespace ComposableCameraSystem::ShotEditorViewportToolbar;
	const EShotEditorMode ViewportMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	return IsToolbarActionEnabled(EViewportToolbarAction::ToggleDiagnosticHud,
		Viewport.IsValid(),
		ActiveShot != nullptr && ActiveHost.IsValid(),
		ViewportMode);
}

ECheckBoxState SShotEditorRoot::GetViewportCompositionGuidesCheckState() const
{
	return Viewport.IsValid() && Viewport->GetShowCompositionGuides()
		? ECheckBoxState::Checked
		: ECheckBoxState::Unchecked;
}

void SShotEditorRoot::OnViewportCompositionGuidesToggled(ECheckBoxState NewState)
{
	if (Viewport.IsValid())
	{
		Viewport->SetShowCompositionGuides(NewState == ECheckBoxState::Checked);
		SavePersistedLayoutState();
	}
}

bool SShotEditorRoot::CanToggleViewportCompositionGuides() const
{
	using namespace ComposableCameraSystem::ShotEditorViewportToolbar;
	const EShotEditorMode ViewportMode = Viewport.IsValid()
		? Viewport->GetMode()
		: EShotEditorMode::Drag;
	return IsToolbarActionEnabled(EViewportToolbarAction::ToggleCompositionGuides,
		Viewport.IsValid(),
		ActiveShot != nullptr && ActiveHost.IsValid(),
		ViewportMode);
}

#undef LOCTEXT_NAMESPACE
