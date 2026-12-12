// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Editors/ComposableCameraShotEditorDiagnostics.h"
#include "Misc/NotifyHook.h"
#include "Styling/SlateColor.h"
#include "Types/SlateEnums.h"
#include "Widgets/SCompoundWidget.h"
#include "UObject/WeakObjectPtr.h"

struct FComposableCameraShot;
class STextBlock;
class SShotEditorViewport;
class IStructureDetailsView;
class FStructOnScope;
class SComboButton;
class SWidget;
class FComposableCameraShotAuthoringSession;
class ISequencer;
class UMovieScene;
class SShotEditorAuthoringPanel;

// Forward decl must match the definition's base type (`: uint8`) - C++
// rejects mismatched underlying types between fwd-decl and definition.
enum class EShotEditorMode: uint8;
enum class EShotEditorReverseSolveStatus: uint8;

/**
 * Root widget for the Shot Editor. Owns the compact top bar, 3D preview
 * viewport, task navigation, left parameter pages, and active Shot context.
 *
 * Lifetime: held by the Shot Editor's SDockTab. Construct() runs once
 * when the tab is spawned; the widget persists across SetActiveShot()
 * calls (single-instance auto-switch per Q6 design).
 *
 * The active Shot pointer is RAW (not a TSharedPtr / smart wrapper)
 * because the data lives inside a UObject UPROPERTY (the host node's
 * `Shot`) - its lifetime is bounded by the host's. We hold a
 * TWeakObjectPtr to the host so we can detect host destruction (e.g.
 * Camera Type Asset closed, GC swept) and gracefully degrade to the
 * "No Shot loaded" placeholder.
 */
class COMPOSABLECAMERASYSTEMEDITOR_API SShotEditorRoot: public SCompoundWidget, public FNotifyHook // bridges struct-detail-view edits to host UObject's
	 // Modify() / PostEditChangeProperty so undo + host
	 // listeners (graph-node refresh, etc.) work.
{
public:
	SLATE_BEGIN_ARGS(SShotEditorRoot) : _PersistViewState(true) {}
		SLATE_ARGUMENT(bool, PersistViewState)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);
	virtual ~SShotEditorRoot() override;

	/** Currently bound host UObject, or nullptr when no Shot is loaded. Used
	 * by editor-side customizations that need the Section / ShotAsset
	 * context the IStructureDetailsView's `FStructOnScope` doesn't carry. */
	UObject* GetActiveHost() const { return ActiveHost.Get(); }
	TSharedPtr<FComposableCameraShotAuthoringSession> GetAuthoringSession() const { return AuthoringSession; }
	TSharedPtr<SShotEditorAuthoringPanel> GetAuthoringPanel() const { return AuthoringPanel; }
	TSharedPtr<SShotEditorViewport> GetViewport() const { return Viewport; }
	TSharedRef<SWidget> BuildHistoryMenu();
	EVisibility GetStatusBarVisibility() const;
	bool CanRevealDiagnostic() const;
#if WITH_DEV_AUTOMATION_TESTS
	TSharedPtr<STextBlock> GetHostNameLabelForTesting() const { return HostNameLabel; }
	FComposableCameraShot* GetActiveShotForTesting() const { return ActiveShot; }
	TSharedPtr<IStructureDetailsView> GetStructureDetailsViewForTesting() const { return StructureDetailsView; }
#endif

	/**
	 * Bind the editor to a specific Shot owned by HostObject. Triggers
	 * `OnActiveShotChanged`, which refreshes the header, preview proxies,
	 * AutoBounds caches, solver preview, and Details binding.
	 *
	 * Both args may be nullptr - clears the active context and shows the
	 * "No Shot loaded" placeholder.
	 */
	void SetActiveShot(FComposableCameraShot* Shot, UObject* HostObject);
	bool StartSequenceDraft(TSharedRef<ISequencer> Sequencer, FString& Error);
	bool ConfirmDiscardDraft() const;

	// SWidget interface - used to detect host destruction between frames
	// (the host's TWeakObjectPtr can go stale at any GC pass).
	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** Hotkeys: 1 = Compose (Drag), 2 = Inspect (Free) - only fire when no descendant
	 * text-input has captured keyboard focus (Slate's normal focus chain
	 * ensures this - text boxes consume the key first). */
	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;
	virtual bool SupportsKeyboardFocus() const override { return true; }

	// FNotifyHook - bridges struct-detail-view edits to the host UObject.
	// - NotifyPreChange: bare SaveToTransactionBuffer (no Sequencer invalidation).
	// - NotifyPostChange: session forwards one commit event with the host's
	// outer "Shot" property so host-level listeners
	// (graph-node visualization, Build pipeline, etc.)
	// react to Shot mutations identically to a direct
	// host-level edit.
	virtual void NotifyPreChange(FProperty* PropertyAboutToChange) override;
	virtual void NotifyPostChange(const FPropertyChangedEvent& PropertyChangedEvent,
		FProperty* PropertyThatChanged) override;

private:
	/** Shot data being edited. NOT owned - host UObject's UPROPERTY owns
	 * it. nullptr when no Shot is bound (e.g. tab restored from saved
	 * layout before any node has triggered the open flow). */
	FComposableCameraShot* ActiveShot { nullptr };

	/** Weak ref to the host UObject (CompositionFramingNode, Shot Section,
	 * ShotAsset, etc.). Used as a liveness guard - when this
	 * goes stale we clear ActiveShot to avoid dangling-pointer reads. */
	TWeakObjectPtr<UObject> ActiveHost;

	/** Slot for the host context chain label ("Asset -> Node" or
	 * "LS->Track -> Section") so it can be re-driven on context swap
	 * without rebuilding the whole layout. */
	TSharedPtr<STextBlock> HostNameLabel;
	TWeakObjectPtr<UMovieScene> HostNameScene;
	FGuid HostNameSceneSignature;

	/** "Shots in Sequence" dropdown - visible when the active host belongs to a
	 * `UMovieSceneComposableCameraInstanceTrack`. Lists every Camera Instance track
	 * in the host's parent LevelSequence so the designer can jump between them
	 * without round-tripping through Sequencer. Hidden in the
	 * CameraTypeAsset / standalone-ShotAsset case. See Section 14 of EditorDesignDoc. */
	TSharedPtr<SComboButton> LSShotsCombo;

	/** The 3D preview viewport. Forwarded SetActiveShot calls drive proxy
	 * rebuilds + solver-driven camera updates inside this widget. */
	TSharedPtr<SShotEditorViewport> Viewport;
	TSharedPtr<FComposableCameraShotAuthoringSession> AuthoringSession;
	TSharedPtr<SShotEditorAuthoringPanel> AuthoringPanel;
	bool bAuthoringRefreshPending = false;
	bool bIsDestroying = false;
	bool bSyncingFromAuthoringSession = false;
	FDelegateHandle PreGCHandle;
	FDelegateHandle PostGCHandle;
	FDelegateHandle ObjectsReplacedHandle;
	FText CachedGenericStatus;

	/** Collapses the viewport-local command strip down to a small Tools
	 * button so it does not cover diagnostic HUD text. */
	bool bViewportToolbarCollapsed = false;
	bool bPreviewMaximized = false;
	bool bPersistViewState = true;
	float AuthoringFraction = .4f;
	bool bInitialShowHud = false;
	bool bInitialShowGuides = true;
	FShotEditorDiagnostic CachedDiagnostic;
	FText CachedDiagnosticText;

	/** Pending target mode requested while leaving Free mode. Applied only
	 * after the status-bar Save / Discard action is resolved. */
	EShotEditorMode PendingFreeExitMode {};
	bool bHasPendingFreeExitMode = false;
	EShotEditorReverseSolveStatus PendingFreeExitStatus {};

	/** Left-pane Advanced structure details view. Bound to the active Shot via
	 * FStructOnScope wrapping the raw `FComposableCameraShot*`
	 * inside the host UObject. The wrapper's `bOwnsMemory=false` because
	 * the host UObject owns the actual struct memory. NotifyHook (this
	 * widget) bridges edit events to host->Modify / PostEditChangeProperty
	 * so undo + host-level listeners stay in sync. */
	TSharedPtr<IStructureDetailsView> StructureDetailsView;
	TSharedPtr<class IDetailsView> InstanceDetailsView;

	/** Rebuilds the StructureDetailsView's data binding from the current
	 * ActiveShot + ActiveHost. Called from OnActiveShotChanged. Clears
	 * the panel when no Shot is bound. */
	void RefreshDetailsView();

	/** Immediately drops all non-owning FStructOnScope pointers across
	 * StructureDetailsView, InstanceDetailsView, AuthoringPanel, and Viewport. */
	void ClearBoundShotSourcesImmediately();

	/** Synchronize ActiveShot/ActiveHost/Viewport/Details from AuthoringSession without re-entering Bind. */
	void SyncFromAuthoringSession();

	/** GC & reinstancing guards for the non-owning FStructOnScope pointers. */
	void OnPreGarbageCollect();
	void OnPostGarbageCollect();
	void OnObjectsReplaced(const TMap<UObject*, UObject*>& ReplacementMap);

	/** Update label text, preview proxies, and Details panel when ActiveShot
	 * or ActiveHost changes. */
	void OnActiveShotChanged();

	/** Build task-specific authoring pages, including the full Advanced Details. */
	TSharedRef<SWidget> BuildDetailsPane();

	/** Build the right viewport pane plus its floating view-command strip. */
	TSharedRef<SWidget> BuildViewportPane();
	TSharedRef<SWidget> BuildViewportFloatingToolbar();
	EVisibility GetViewportToolbarControlsVisibility() const;
	FReply OnViewportToolbarToggleCollapsedClicked();
	void LoadPersistedLayoutState();
	void SavePersistedLayoutState() const;

	/**
	 * Compose the host-context chain shown in the header label:
	 * - Section host -> "{LS} -> {Track} -> {Section}"
	 * - CompositionFraming -> "{TypeAsset} -> {Node}"
	 * - ShotAsset host -> "{ShotAsset}"
	 * - Other / unknown -> "{HostName} ({HostClass})" fallback
	 * - No host bound -> instructional placeholder
	 *
	 * Used by both the header label and as the snapshot string pushed onto
	 * `FShotEditorHistory` when the editor binds a new context.
	 */
	FText BuildHostContextChain() const;
	void RefreshHostName(bool bForce = false);

	/** Build the dropdown panel listing every Camera Instance track in the active
	 * host's parent LevelSequence. The panel supports search, grouping,
	 * current-instance marking, and time suffixes. Row clicks route through
	 * `FComposableCameraShotEditor::OpenForCameraInstance`. Returns an
	 * empty placeholder when no LevelSequence is resolved. */
	TSharedRef<SWidget> BuildLSShotsMenu();

	/** Visibility predicate for `LSShotsCombo` - `EVisibility::Visible` when
	 * ActiveHost belongs to a `UMovieSceneComposableCameraInstanceTrack`. */
	EVisibility GetLSShotsComboVisibility() const;

	/** Apply a mode change. Shared between SSegmentedControl's OnValueChanged
	 * and the hotkey handler so both paths produce identical UX. No-op when
	 * Viewport is invalid or NewMode == current mode. */
	void TrySetMode(EShotEditorMode NewMode);
	void ClearPendingFreeExitMode();
	void QueueFreeExitStatus(EShotEditorMode NewMode);
	void ApplyPendingFreeExitMode(bool bSaveCurrentCamera);

	// Top bar commands and navigation
	//
	// Standard `FAssetEditorToolkit`-style chrome built inside the nomad
	// tab to give the Shot Editor the visual + functional feel of an asset
	// editor without inheriting the full toolkit (the Shot Editor's
	// single-instance + multi-host-type model doesn't fit `FBaseAssetToolkit`
	// - see EditorDesignDoc Section 23.1). The toolbar walks the active host's
	// outer chain to act on its containing asset / package.

	/** Build the single-row top bar: asset commands, active host breadcrumb,
	 * Sequencer Shot dropdown, recents, and viewport mode selector. */
	TSharedRef<class SWidget> BuildHeaderArea();
	TSharedRef<class SWidget> BuildTopBar();
	TSharedRef<class SWidget> BuildStatusBar();
	EVisibility GetStatusBarFreeExitActionsVisibility() const;
	FSlateColor GetStatusBarBackgroundColor() const;
	FSlateColor GetStatusBarTextColor() const;
	FText GetStatusBarText() const;
	EVisibility GetStatusBarDiagnosticActionVisibility() const;
	FReply OnRevealDiagnosticClicked();
	FText GetFreeExitStatusSaveTooltip() const;
	bool CanSaveFreeExitStatus() const;
	FReply OnFreeExitStatusSaveClicked();
	FReply OnFreeExitStatusDiscardClicked();
	FReply OnFreeExitStatusStayClicked();

	/** Build the compact asset command group (Save / Browse to Asset /
	 * Refresh). Wrapped in `FToolBarBuilder` so the command
	 * styling stays close to standard engine asset-editor chrome. */
	TSharedRef<class SWidget> BuildAssetToolbar();

	/** Save the package containing `ActiveHost` (CameraTypeAsset for
	 * CompositionFramingNode hosts, LevelSequence for Section hosts,
	 * ShotAsset itself when host IS a ShotAsset). Routes through
	 * `FEditorFileUtils::PromptForCheckoutAndSave` so the standard
	 * source-control / dirty checks fire. */
	void OnSaveClicked();
	bool CanSave() const;

	/** Sync the Content Browser to the outermost asset containing
	 * `ActiveHost`. Walks the outer chain until finding an object whose
	 * outer is the package, treating that as the asset to focus. */
	void OnBrowseClicked();
	bool CanBrowse() const;

	/** Force-rebuild the StructureDetailsView's binding to the active
	 * Shot - useful as a recovery action when a host-level edit didn't
	 * propagate cleanly to the panel. */
	void OnRefreshClicked();

	FReply OnResetViewportCameraClicked();
	bool CanResetViewportCamera() const;

	void OnCopyViewportCameraTransformClicked();
	bool CanCopyViewportCameraTransform() const;

	ECheckBoxState GetViewportDiagnosticHudCheckState() const;
	void OnViewportDiagnosticHudToggled(ECheckBoxState NewState);
	bool CanToggleViewportDiagnosticHud() const;

	ECheckBoxState GetViewportCompositionGuidesCheckState() const;
	void OnViewportCompositionGuidesToggled(ECheckBoxState NewState);
	bool CanToggleViewportCompositionGuides() const;

};
