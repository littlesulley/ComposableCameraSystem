// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "AssetTypeCategories.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Toolkits/IToolkit.h"

class ISequencer;
class UMovieSceneSequence;
class UComposableCameraTypeAsset;
class UComposableCameraTypeAssetEditor;
class UComposableCameraTransitionTableDataAsset;
class UComposableCameraTransitionTableEditor;
class FComposableCameraNodeGraphPinFactory;
class FComposableCameraGraphNodeFactory;
class FComposableCameraTraceModule;
class FComposableCameraRewindDebuggerExtension;
class FComposableCameraRewindDebuggerTrackCreator;
class FComposableCameraUserDefinedStructChangeListener;

class FComposableCameraSystemEditorModule: public IModuleInterface
{
public:
 virtual ~FComposableCameraSystemEditorModule() override;
 virtual void StartupModule() override;
 virtual void ShutdownModule() override;
 UComposableCameraTypeAssetEditor* CreateComposableCameraTypeAssetEditor(const EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InitToolkitHost, UComposableCameraTypeAsset* TypeAsset);
 UComposableCameraTransitionTableEditor* CreateComposableCameraTransitionTableEditor(const EToolkitMode::Type Mode, const TSharedPtr<IToolkitHost>& InitToolkitHost, UComposableCameraTransitionTableDataAsset* TransitionTable);

 /** Find any currently-open Sequencer instance whose root sequence matches
 * `Sequence`. Returns nullptr when no open Sequencer is editing that
 * sequence. Used by the Shot Editor's preview viewport to resolve
 * per-section TargetActorOverrides (FMovieSceneObjectBindingID) to
 * live actors without baking a hard dep on LevelSequenceEditor. */
 TSharedPtr<ISequencer> FindOpenSequencerForSequence(UMovieSceneSequence* Sequence) const;

 /** Returns every live Sequencer instance currently tracked by the editor
 * module, pruning closed windows along the way. */
 TArray<TSharedPtr<ISequencer>> GetLiveSequencers() const;
private:
 void RegisterDetailsCustomizations();
 void UnregisterDetailsCustomizations();

 /** Registers FComposableCameraNodeGraphPinFactory with FEdGraphUtilities so
 * exposed input pins on UComposableCameraNodeGraphNode get the greyed-out
 * SComposableCameraExposedPin widget instead of the default SGraphPin. */
 void RegisterNodeGraphPinFactory();
 void UnregisterNodeGraphPinFactory();

 /** Registers FComposableCameraGraphNodeFactory with FEdGraphUtilities so
 * UComposableCameraNodeGraphNode instances get the custom
 * SComposableCameraGraphNode widget that renders debug overlays during PIE. */
 void RegisterGraphNodeFactory();
 void UnregisterGraphNodeFactory();

 void RegisterRewindDebuggerSupport();
 void UnregisterRewindDebuggerSupport();

 /** Kept alive for the lifetime of the module so FEdGraphUtilities' weak
 * reference stays resolvable. Reset in ShutdownModule after unregister. */
 TSharedPtr<FComposableCameraNodeGraphPinFactory> NodeGraphPinFactory;

 /** Kept alive for the lifetime of the module so the node factory registration
 * stays valid. Reset in ShutdownModule after unregister. */
 TSharedPtr<FComposableCameraGraphNodeFactory> GraphNodeFactory;

 TUniquePtr<FComposableCameraTraceModule> TraceModule;
 TSharedPtr<FComposableCameraRewindDebuggerExtension> RewindDebuggerExtension;
 TSharedPtr<FComposableCameraRewindDebuggerTrackCreator> RewindDebuggerTrackCreator;
 TUniquePtr<FComposableCameraUserDefinedStructChangeListener> UserDefinedStructChangeListener;
 FDelegateHandle UserDefinedStructReinstancedHandle;

 /** Registers two Sequencer track editors with ISequencerModule:
 *
 * 1. FComposableCameraLevelSequenceComponentTrackEditor - pure menu
 * extender on bindings of (or containing) a UComposableCameraLevelSequenceComponent;
 * surfaces "Camera Parameters" / "Camera Variables" entries in the
 * binding's `+Track` menu that materialise stock property tracks
 * on the bound component's TypeAsset bags.
 * 2. FComposableCameraPatchTrackEditor - owns the
 * UMovieSceneComposableCameraPatchTrack type; surfaces the root
 * "Add Track -> Composable Camera Patch Track" entry, paints
 * sections, and exposes per-section bag-leaf keying via the
 * section context menu.
 */
 void RegisterSequencerTrackEditor();
 void UnregisterSequencerTrackEditor();

 /** Handles returned by ISequencerModule::RegisterTrackEditor; passed back
 * to UnregisterTrackEditor on shutdown so Sequencer stops routing through
 * our factories. One handle per registered editor - both must be released
 * on module shutdown to avoid Sequencer double-registering on hot-reload. */
 FDelegateHandle LevelSequenceComponentTrackEditorHandle;
 FDelegateHandle PatchTrackEditorHandle;
 FDelegateHandle CameraInstanceTrackEditorHandle;

 /** Sequencer creation callback - adds the new instance to ActiveSequencers
 * so the Shot Editor's preview can later resolve binding overrides
 * against it. Registered against `ISequencerModule::OnSequencerCreated`
 * in StartupModule, unregistered in ShutdownModule. */
 void OnSequencerCreated(TSharedRef<ISequencer> InSequencer);
 void OnSequencerClosed(TSharedRef<ISequencer> InSequencer);
 void OnEditorShutdown();

 FDelegateHandle PreSequencerInitHandle;
 FDelegateHandle SequencerCreatedHandle;
 FDelegateHandle EditorShutdownHandle;

 /** Open Sequencers in creation order. Close events remove retained-but-closed
 * instances; lookup also prunes dead weak refs. */
 mutable TArray<TWeakPtr<ISequencer>> ActiveSequencers;
};

DECLARE_LOG_CATEGORY_EXTERN(LogComposableCameraSystemEditor, Log, All);
