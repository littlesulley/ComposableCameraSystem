// Copyright 2026 Sulley. All Rights Reserved.

#include "ComposableCameraSystemEditorModule.h"

#include "AssetToolsModule.h"
#include "Editor.h"
#include "Features/IModularFeatures.h"
#include "GameFramework/Actor.h"
#include "ISequencer.h"
#include "MovieSceneSequencePlayer.h"
#include "MovieSceneSpawnableAnnotation.h"
#include "MovieSceneSpawnRegister.h"
#include "UnrealClient.h"
#include "ComposableCameraEditorStyle.h"
#include "EdGraphUtilities.h"
#include "IAssetTools.h"
#include "ISequencerModule.h"
#include "AssetTools/ComposableCameraTransitionTableEditor.h"
#include "AssetTools/ComposableCameraTypeAssetEditor.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTransitionTableDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Kismet2/StructureEditorUtils.h"
#include "LevelSequence/ComposableCameraLevelSequenceComponent.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "StructUtils/UserDefinedStruct.h"
#include "StructUtilsDelegates.h"
#include "UObject/UObjectIterator.h"
#include "Toolkits/ComposableCameraTypeAssetEditorToolkit.h"
#include "Customizations/ComposableCameraInternalVariableCustomization.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraModifierDetails.h"
#include "Customizations/ComposableCameraNodeGraphNodeDetails.h"
#include "Customizations/ComposableCameraPatchSectionDetails.h"
#include "Customizations/ComposableCameraPatchTypeAssetCustomization.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "Customizations/ComposableCameraShotAnchorIndexCustomization.h"
#include "Customizations/ComposableCameraShotLayerModeCustomization.h"
#include "Customizations/ComposableCameraShotPlacementCustomization.h"
#include "Customizations/ComposableCameraTargetInfoCustomization.h"
#include "Customizations/ComposableCameraTypeAssetReferenceCustomization.h"
#include "EditorHooks/EditorHooks.h"
#include "Editors/ComposableCameraNodeGraphPinFactory.h"
#include "Editors/ComposableCameraGraphNodeFactory.h"
#include "Editors/ComposableCameraShotEditor.h"
#include "Editors/ComposableCameraSystemEditWindow.h"
#include "Sequencer/ComposableCameraLevelSequenceComponentTrackEditor.h"
#include "Sequencer/ComposableCameraPatchTrackEditor.h"
#include "Sequencer/ComposableCameraInstanceTrackEditor.h"
#include "Sequencer/ComposableCameraSequencerViewport.h"
#include "Editors/ComposableCameraInstanceEditorSession.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "Trace/ComposableCameraRewindDebuggerExtension.h"
#include "Trace/ComposableCameraRewindDebuggerTrack.h"
#include "Trace/ComposableCameraTraceModule.h"
#include "TraceServices/ModuleService.h"
#include "Utilities/ComposableCameraEditorToolsMenu.h"
#include "Utilities/ComposableCameraLevelSequenceSpawnTrackTool.h"
#include "Utilities/ComposableCameraMeshLayerTool.h"
#include "Utilities/ComposableCameraViewportTransformClipboard.h"

#define LOCTEXT_NAMESPACE "FComposableCameraSystemEditorModule"

DEFINE_LOG_CATEGORY(LogComposableCameraSystemEditor);

/** Module-level listener that invalidates cached compiled layouts and runtime struct slots
 *  in PreChange before UUserDefinedStruct in-place recompile grows or frees struct layouts,
 *  and refreshes affected evaluators / standalone nodes via
 *  UE::StructUtils::Delegates::OnUserDefinedStructReinstanced after FStructUtilsEditorModule
 *  has restored all FInstancedStruct / FInstancedPropertyBag references. */
class FComposableCameraUserDefinedStructChangeListener final : public FStructureEditorUtils::INotifyOnStructChanged
{
public:
	virtual void PreChange(
		const UUserDefinedStruct* ChangedStruct,
		FStructureEditorUtils::EStructureEditorChangeInfo /*Info*/) override
	{
		PendingStructs.RemoveAll([](const TWeakObjectPtr<const UUserDefinedStruct>& Weak)
		{
			return !Weak.IsValid();
		});
		if (IsValid(ChangedStruct))
		{
			PendingStructs.AddUnique(TWeakObjectPtr<const UUserDefinedStruct>(ChangedStruct));
		}

		for (TObjectIterator<UComposableCameraTypeAsset> It; It; ++It)
		{
			if (IsValid(*It))
			{
				It->InvalidateCompiledLayoutForStructChange(ChangedStruct);
			}
		}

		for (TObjectIterator<UComposableCameraInstance> It; It; ++It)
		{
			if (IsValid(*It) && !It->IsTemplate())
			{
				It->GetEvaluator().HandleUserDefinedStructPreChange(ChangedStruct);
			}
		}

		for (TObjectIterator<UComposableCameraPatchInstance> It; It; ++It)
		{
			if (IsValid(*It) && !It->IsTemplate() && It->Evaluator.IsValid())
			{
				It->Evaluator->HandleUserDefinedStructPreChange(ChangedStruct);
			}
		}

		for (TObjectIterator<UComposableCameraLevelSequenceComponent> It; It; ++It)
		{
			if (IsValid(*It) && !It->IsTemplate())
			{
				It->HandleUserDefinedStructPreChange(ChangedStruct);
			}
		}

		for (TObjectIterator<UComposableCameraCameraNodeBase> It; It; ++It)
		{
			if (IsValid(*It) && !It->IsTemplate())
			{
				It->OnUserDefinedStructPreChange(ChangedStruct);
			}
		}

		for (TObjectIterator<UComposableCameraModifierRuntimeState> It; It; ++It)
		{
			if (IsValid(*It) && !It->IsTemplate())
			{
				It->HandleUserDefinedStructPreChange(ChangedStruct);
			}
		}

		UE::ComposableCameras::NotifyCameraInstanceTrackInstancesUserDefinedStructPreChange(ChangedStruct);
	}

	virtual void PostChange(
		const UUserDefinedStruct* /*ChangedStruct*/,
		FStructureEditorUtils::EStructureEditorChangeInfo /*Info*/) override
	{
		// Intentionally a no-op: FStructUtilsEditorModule::PostChange runs VisitReferencedObjects
		// to restore FInstancedStruct / FInstancedPropertyBag from STRUCT_REINST_* back to
		// ChangedStruct and then broadcasts UE::StructUtils::Delegates::OnUserDefinedStructReinstanced.
		// Running our refresh here races TSet iteration order against FStructUtilsEditorModule::PostChange
		// and risks recompiling TypeAssets while InitialValueBag still points to STRUCT_REINST_*.
		// Refresh is driven from HandleUserDefinedStructReinstanced() instead.
	}

	void HandleUserDefinedStructReinstanced(const UUserDefinedStruct& ChangedStruct)
	{
		const TWeakObjectPtr<const UUserDefinedStruct> ChangedWeak(&ChangedStruct);
		PendingStructs.RemoveAll([&ChangedWeak](const TWeakObjectPtr<const UUserDefinedStruct>& Weak)
		{
			return !Weak.IsValid() || Weak == ChangedWeak;
		});
		CompletedStructs.RemoveAll([](const TWeakObjectPtr<const UUserDefinedStruct>& Weak)
		{
			return !Weak.IsValid();
		});
		CompletedStructs.AddUnique(ChangedWeak);

		// For nested UDS edits (InnerUDS inside OuterUDS), FUserDefinedStructureCompilerUtils::CompileStruct
		// runs PreChange(Inner) -> PreChange(Outer) -> Compile -> PostChange(Inner) -> PostChange(Outer).
		// Defer evaluator refresh while a dependent outer UDS in PendingStructs has not yet run
		// FStructUtilsEditorModule::PostChange / VisitReferencedObjects to restore outer InitialValueBags.
		bool bHasPendingDependentStruct = false;
		for (const TWeakObjectPtr<const UUserDefinedStruct>& PendingWeak : PendingStructs)
		{
			const UUserDefinedStruct* Pending = PendingWeak.Get();
			if (!IsValid(Pending))
			{
				continue;
			}
			for (const TWeakObjectPtr<const UUserDefinedStruct>& CompletedWeak : CompletedStructs)
			{
				const UUserDefinedStruct* Completed = CompletedWeak.Get();
				if (!IsValid(Completed))
				{
					continue;
				}
				TSet<const UScriptStruct*> Visited;
				if (FComposableCameraRuntimeDataBlock::DoesStructReferenceStruct(Pending, Completed, Visited))
				{
					bHasPendingDependentStruct = true;
					break;
				}
			}
			if (bHasPendingDependentStruct)
			{
				break;
			}
		}

		if (bHasPendingDependentStruct)
		{
			return;
		}

		TArray<TWeakObjectPtr<const UUserDefinedStruct>> ToFlush = MoveTemp(CompletedStructs);
		CompletedStructs.Reset();

		// Drop any TypeAsset CachedCompiledLayout that another listener may have compiled
		// while a nested UDS was still mid-reinstantiation before refreshing evaluators.
		for (const TWeakObjectPtr<const UUserDefinedStruct>& WeakStruct : ToFlush)
		{
			if (const UUserDefinedStruct* Struct = WeakStruct.Get(); IsValid(Struct))
			{
				for (TObjectIterator<UComposableCameraTypeAsset> It; It; ++It)
				{
					if (IsValid(*It))
					{
						It->InvalidateCompiledLayoutForStructChange(Struct);
					}
				}
			}
		}

		for (const TWeakObjectPtr<const UUserDefinedStruct>& WeakStruct : ToFlush)
		{
			if (const UUserDefinedStruct* Struct = WeakStruct.Get(); IsValid(Struct))
			{
				for (TObjectIterator<UComposableCameraInstance> It; It; ++It)
				{
					if (IsValid(*It) && !It->IsTemplate())
					{
						It->GetEvaluator().HandleUserDefinedStructPostChange(Struct);
					}
				}

				for (TObjectIterator<UComposableCameraPatchInstance> It; It; ++It)
				{
					if (IsValid(*It) && !It->IsTemplate() && It->Evaluator.IsValid())
					{
						It->Evaluator->HandleUserDefinedStructPostChange(Struct);
					}
				}

				for (TObjectIterator<UComposableCameraCameraNodeBase> It; It; ++It)
				{
					if (IsValid(*It) && !It->IsTemplate())
					{
						It->OnUserDefinedStructPostChange(Struct);
					}
				}
			}
		}
	}

private:
	TArray<TWeakObjectPtr<const UUserDefinedStruct>> PendingStructs;
	TArray<TWeakObjectPtr<const UUserDefinedStruct>> CompletedStructs;
};

FComposableCameraSystemEditorModule::~FComposableCameraSystemEditorModule() = default;

void FComposableCameraSystemEditorModule::StartupModule()
{
	UMovieSceneComposableCameraInstanceSection::OnGetEditorValue.BindStatic(&FComposableCameraInstanceEditorSession::ReadEditorValue);
#if WITH_EDITOR
	// Editor active-viewport size resolver - lets `TryGetEffectiveViewportSize`
	// (runtime module) return the actual editor-scrub viewport dimensions
	// instead of falling back to 1920x1080. Without this, the Composition
	// Solver runs with a wrong aspect during editor scrub of LS Spawnables,
	// and anchor screen positions drift between Shot Editor preview and
	// LS playback. Pulls from the active level viewport (perspective
	// viewport when scrubbing through Sequencer in editor).
	FGetActiveEditorViewport::GetSizeDelegate.BindLambda([](FIntPoint& OutSize) -> bool
	{
		if (!GEditor)
		{
			return false;
		}
		FViewport* Viewport = GEditor->GetActiveViewport();
		if (!Viewport)
		{
			return false;
		}
		const FIntPoint Size = Viewport->GetSizeXY();
		if (Size.X <= 0 || Size.Y <= 0)
		{
			return false;
		}
		OutSize = Size;
		return true;
	});

	FGetEditorSequencerPlaybackDeltaTime::GetDeltaTimeDelegate.BindLambda(
		[this](const AActor* SpawnedActor, float WorldDeltaTime, float& OutDeltaTime) -> bool
	{
		if (!SpawnedActor)
		{
			return false;
		}

		const TOptional<FMovieSceneSpawnableAnnotation> Annotation =
			FMovieSceneSpawnableAnnotation::Find(const_cast<AActor*>(SpawnedActor));
		if (!Annotation.IsSet())
		{
			return false;
		}

		for (int32 i = ActiveSequencers.Num() - 1; i >= 0; --i)
		{
			TSharedPtr<ISequencer> Live = ActiveSequencers[i].Pin();
			if (!Live.IsValid())
			{
				ActiveSequencers.RemoveAt(i, EAllowShrinking::No);
				continue;
			}

			UObject* BoundSpawnedObject = Live->GetSpawnRegister()
				.FindSpawnedObject(Annotation->ObjectBindingID, Annotation->SequenceID)
				.Get();
			if (BoundSpawnedObject != SpawnedActor)
			{
				continue;
			}

			OutDeltaTime = Live->GetPlaybackStatus() == EMovieScenePlayerStatus::Playing
				? WorldDeltaTime * FMath::Abs(Live->GetPlaybackSpeed())
				: 0.f;
			return true;
		}

		return false;
	});

#endif
	// Initialize the editor style early so ClassIcon / ClassThumbnail brushes
	// are registered before the Content Browser renders any asset tiles.
	FComposableCameraEditorStyle::Initialize();
	FComposableCameraTypeAssetEditorCommands::Register();

	RegisterDetailsCustomizations();
	RegisterNodeGraphPinFactory();
	RegisterGraphNodeFactory();
	RegisterSequencerTrackEditor();
	FComposableCameraEditorToolsMenu::Register();
	FComposableCameraLevelSequenceSpawnTrackTool::Register();
	FComposableCameraMeshLayerTool::Register();
	FComposableCameraViewportTransformClipboard::Register();
	RegisterRewindDebuggerSupport();
	UserDefinedStructChangeListener = MakeUnique<FComposableCameraUserDefinedStructChangeListener>();
	FModuleManager::Get().LoadModule(TEXT("StructUtilsEditor"));
	UserDefinedStructReinstancedHandle = UE::StructUtils::Delegates::OnUserDefinedStructReinstanced.AddLambda(
		[Listener = UserDefinedStructChangeListener.Get()](const UUserDefinedStruct& ChangedStruct)
		{
			if (Listener)
			{
				Listener->HandleUserDefinedStructReinstanced(ChangedStruct);
			}
		});

	// Shot Editor - registers the nomad tab spawner with
	// FGlobalTabmanager + binds the runtime-side FOpenShotEditor delegate
	// so node CallInEditor buttons route into OpenForShot.
	FComposableCameraShotEditor::RegisterTabSpawner();
	FComposableCameraSystemEditWindow::RegisterTabSpawner();

	// Cache every Sequencer that opens so the Shot Editor's preview can
	// resolve per-section TargetActorOverrides (FMovieSceneObjectBindingID)
	// through the live Sequencer instance for the section's sequence.
	{
		ISequencerModule& SequencerModule = FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer");
		PreSequencerInitHandle = SequencerModule.RegisterOnPreSequencerInit(FOnPreSequencerInit::FDelegate::CreateLambda(
			[](TSharedRef<ISequencer>, TSharedRef<ISequencerObjectChangeListener>, const FSequencerInitParams& Params)
			{
				ComposableCameraSystem::SequencerViewport::PrepareForOpen(Params);
			}));
		SequencerCreatedHandle = SequencerModule.RegisterOnSequencerCreated(FOnSequencerCreated::FDelegate::CreateRaw(this, &FComposableCameraSystemEditorModule::OnSequencerCreated));
	}
	EditorShutdownHandle = FEditorDelegates::OnShutdownPostPackagesSaved.AddRaw(this, &FComposableCameraSystemEditorModule::OnEditorShutdown);
}

void FComposableCameraSystemEditorModule::ShutdownModule()
{
	FEditorDelegates::OnShutdownPostPackagesSaved.Remove(EditorShutdownHandle);
	EditorShutdownHandle.Reset();
	if (PreSequencerInitHandle.IsValid())
	{
		if (ISequencerModule* SequencerModule = FModuleManager::GetModulePtr<ISequencerModule>("Sequencer"))
		{
			SequencerModule->UnregisterOnPreSequencerInit(PreSequencerInitHandle);
		}
		PreSequencerInitHandle.Reset();
	}
	for (const TWeakPtr<ISequencer>& WeakSequencer : ActiveSequencers)
	{
		if (const TSharedPtr<ISequencer> Sequencer = WeakSequencer.Pin()) Sequencer->OnCloseEvent().RemoveAll(this);
	}
	UMovieSceneComposableCameraInstanceSection::OnGetEditorValue.Unbind();
	if (UserDefinedStructReinstancedHandle.IsValid())
	{
		UE::StructUtils::Delegates::OnUserDefinedStructReinstanced.Remove(UserDefinedStructReinstancedHandle);
		UserDefinedStructReinstancedHandle.Reset();
	}
	UserDefinedStructChangeListener.Reset();
	UnregisterRewindDebuggerSupport();

#if WITH_EDITOR
	FGetActiveEditorViewport::GetSizeDelegate.Unbind();
	FGetEditorSequencerPlaybackDeltaTime::GetDeltaTimeDelegate.Unbind();
#endif
	if (SequencerCreatedHandle.IsValid())
	{
		if (ISequencerModule* SequencerModule = FModuleManager::GetModulePtr<ISequencerModule>("Sequencer"))
		{
			SequencerModule->UnregisterOnSequencerCreated(SequencerCreatedHandle);
		}
		SequencerCreatedHandle.Reset();
	}
	ActiveSequencers.Reset();

	FComposableCameraSystemEditWindow::UnregisterTabSpawner();
	FComposableCameraShotEditor::UnregisterTabSpawner();
	FComposableCameraViewportTransformClipboard::Unregister();
	FComposableCameraMeshLayerTool::Unregister();
	FComposableCameraLevelSequenceSpawnTrackTool::Unregister();
	FComposableCameraEditorToolsMenu::Unregister();
	UnregisterSequencerTrackEditor();
	UnregisterGraphNodeFactory();
	UnregisterNodeGraphPinFactory();
	UnregisterDetailsCustomizations();
	FComposableCameraTypeAssetEditorCommands::Unregister();
	FComposableCameraEditorStyle::Shutdown();
}

void FComposableCameraSystemEditorModule::RegisterRewindDebuggerSupport()
{
	if (!RewindDebuggerExtension.IsValid())
	{
		RewindDebuggerExtension = MakeShared<FComposableCameraRewindDebuggerExtension>();
		IModularFeatures::Get().RegisterModularFeature(
			IRewindDebuggerExtension::ModularFeatureName,
			RewindDebuggerExtension.Get());
	}

	if (!RewindDebuggerTrackCreator.IsValid())
	{
		RewindDebuggerTrackCreator = MakeShared<FComposableCameraRewindDebuggerTrackCreator>();
		IModularFeatures::Get().RegisterModularFeature(
			RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName,
			RewindDebuggerTrackCreator.Get());
	}

	if (!TraceModule.IsValid())
	{
		TraceModule = MakeUnique<FComposableCameraTraceModule>();
		IModularFeatures::Get().RegisterModularFeature(TraceServices::ModuleFeatureName, TraceModule.Get());
	}
}

void FComposableCameraSystemEditorModule::UnregisterRewindDebuggerSupport()
{
	if (RewindDebuggerTrackCreator.IsValid())
	{
		IModularFeatures::Get().UnregisterModularFeature(
			RewindDebugger::IRewindDebuggerTrackCreator::ModularFeatureName,
			RewindDebuggerTrackCreator.Get());
		RewindDebuggerTrackCreator.Reset();
	}

	if (RewindDebuggerExtension.IsValid())
	{
		IModularFeatures::Get().UnregisterModularFeature(
			IRewindDebuggerExtension::ModularFeatureName,
			RewindDebuggerExtension.Get());
		RewindDebuggerExtension.Reset();
	}

	if (TraceModule.IsValid())
	{
		IModularFeatures::Get().UnregisterModularFeature(TraceServices::ModuleFeatureName, TraceModule.Get());
		TraceModule.Reset();
	}
}

void FComposableCameraSystemEditorModule::OnSequencerCreated(TSharedRef<ISequencer> InSequencer)
{
	ActiveSequencers.Add(InSequencer);
	InSequencer->OnCloseEvent().AddRaw(this, &FComposableCameraSystemEditorModule::OnSequencerClosed);
	UE_LOG(LogComposableCameraSystemEditor, Log,
		TEXT("Cached new Sequencer (focused sequence: %s). Total tracked: %d."),
		InSequencer->GetFocusedMovieSceneSequence()
		? *InSequencer->GetFocusedMovieSceneSequence()->GetName()
		: TEXT("<none>"),
		ActiveSequencers.Num());
}

void FComposableCameraSystemEditorModule::OnSequencerClosed(TSharedRef<ISequencer> InSequencer)
{
	InSequencer->OnCloseEvent().RemoveAll(this);
	ActiveSequencers.RemoveAll([&](const TWeakPtr<ISequencer>& WeakSequencer)
	{
		return !WeakSequencer.IsValid() || WeakSequencer.Pin() == InSequencer;
	});
}

void FComposableCameraSystemEditorModule::OnEditorShutdown()
{
	ComposableCameraSystem::SequencerViewport::RestoreBeforeShutdown(ActiveSequencers);
}

TSharedPtr<ISequencer> FComposableCameraSystemEditorModule::FindOpenSequencerForSequence(UMovieSceneSequence* Sequence) const
{
	if (!Sequence)
	{
		return nullptr;
	}

	// Close notifications remove live-but-closed instances; also prune dead refs.
	TSharedPtr<ISequencer> Hit;
	int32 LiveCount = 0;
	for (int32 i = ActiveSequencers.Num() - 1; i >= 0; --i)
	{
		TSharedPtr<ISequencer> Live = ActiveSequencers[i].Pin();
		if (!Live.IsValid())
		{
			ActiveSequencers.RemoveAt(i, EAllowShrinking::No);
			continue;
		}
		++LiveCount;
		if (!Hit.IsValid())
		{
			// Prefer the focused sequence - handles sub-sequence sub-sections
			// correctly. Falls back to root sequence equality otherwise.
			if (Live->GetFocusedMovieSceneSequence() == Sequence
				|| Live->GetRootMovieSceneSequence() == Sequence)
			{
				Hit = Live;
			}
		}
	}

	UE_LOG(LogComposableCameraSystemEditor, Verbose,
		TEXT("FindOpenSequencerForSequence('%s'): %d live Sequencers tracked -> %s."),
		*Sequence->GetName(), LiveCount,
		Hit.IsValid() ? TEXT("HIT") : TEXT("MISS (no Sequencer is focused on this sequence)"));

	return Hit;
}

TArray<TSharedPtr<ISequencer>> FComposableCameraSystemEditorModule::GetLiveSequencers() const
{
	TArray<TSharedPtr<ISequencer>> LiveSequencers;
	for (int32 i = ActiveSequencers.Num() - 1; i >= 0; --i)
	{
		TSharedPtr<ISequencer> Live = ActiveSequencers[i].Pin();
		if (!Live.IsValid())
		{
			ActiveSequencers.RemoveAt(i, EAllowShrinking::No);
			continue;
		}

		LiveSequencers.Add(Live);
	}

	return LiveSequencers;
}

UComposableCameraTypeAssetEditor* FComposableCameraSystemEditorModule::
CreateComposableCameraTypeAssetEditor(const EToolkitMode::Type Mode,
	const TSharedPtr<IToolkitHost>& InitToolkitHost, UComposableCameraTypeAsset* TypeAsset)
{
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	UComposableCameraTypeAssetEditor* AssetEditor = NewObject<UComposableCameraTypeAssetEditor>(AssetEditorSubsystem, NAME_None, RF_Transient);
	AssetEditor->Initialize(TypeAsset);
	return AssetEditor;
}

UComposableCameraTransitionTableEditor* FComposableCameraSystemEditorModule::
CreateComposableCameraTransitionTableEditor(const EToolkitMode::Type /*Mode*/,
	const TSharedPtr<IToolkitHost>& /*InitToolkitHost*/, UComposableCameraTransitionTableDataAsset* TransitionTable)
{
	UAssetEditorSubsystem* AssetEditorSubsystem = GEditor->GetEditorSubsystem<UAssetEditorSubsystem>();
	UComposableCameraTransitionTableEditor* AssetEditor = NewObject<UComposableCameraTransitionTableEditor>(AssetEditorSubsystem, NAME_None, RF_Transient);
	AssetEditor->Initialize(TransitionTable);
	return AssetEditor;
}

void FComposableCameraSystemEditorModule::RegisterDetailsCustomizations()
{
	FPropertyEditorModule& PropertyEditorModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>("PropertyEditor");

	FComposableCameraInternalVariableCustomization::Register(PropertyEditorModule);
	FComposableCameraMeshProfileCustomization::Register(PropertyEditorModule);
	FComposableCameraModifierDetails::Register(PropertyEditorModule);
	FComposableCameraParameterTableRowCustomization::Register(PropertyEditorModule);
	FComposableCameraNodeGraphNodeDetails::Register(PropertyEditorModule);
	FComposableCameraTypeAssetReferenceCustomization::Register(PropertyEditorModule);
	FComposableCameraPatchTypeAssetCustomization::Register(PropertyEditorModule);
	FComposableCameraPatchSectionDetails::Register(PropertyEditorModule);
	FComposableCameraTargetInfoCustomization::Register(PropertyEditorModule);
	FShotPlacementCustomization::Register(PropertyEditorModule);
	FShotLayerModeCustomization::Register(PropertyEditorModule);
	FShotAnchorIndexCustomization::Register(PropertyEditorModule);
}

void FComposableCameraSystemEditorModule::UnregisterDetailsCustomizations()
{
	FPropertyEditorModule* PropertyEditorModule = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor");

	if (PropertyEditorModule)
	{
		FComposableCameraInternalVariableCustomization::Unregister(*PropertyEditorModule);
		FComposableCameraMeshProfileCustomization::Unregister(*PropertyEditorModule);
		FComposableCameraModifierDetails::Unregister(*PropertyEditorModule);
		FComposableCameraParameterTableRowCustomization::Unregister(*PropertyEditorModule);
		FComposableCameraNodeGraphNodeDetails::Unregister(*PropertyEditorModule);
		FComposableCameraTypeAssetReferenceCustomization::Unregister(*PropertyEditorModule);
		FComposableCameraPatchTypeAssetCustomization::Unregister(*PropertyEditorModule);
		FComposableCameraPatchSectionDetails::Unregister(*PropertyEditorModule);
		FComposableCameraTargetInfoCustomization::Unregister(*PropertyEditorModule);
		FShotPlacementCustomization::Unregister(*PropertyEditorModule);
		FShotLayerModeCustomization::Unregister(*PropertyEditorModule);
		FShotAnchorIndexCustomization::Unregister(*PropertyEditorModule);
	}
}

void FComposableCameraSystemEditorModule::RegisterNodeGraphPinFactory()
{
	// FEdGraphUtilities holds a TWeakPtr to each registered visual pin
	// factory, so the module must retain a TSharedPtr for the factory to
	// survive past this function. Stored in NodeGraphPinFactory and reset in
	// UnregisterNodeGraphPinFactory.
	NodeGraphPinFactory = MakeShared<FComposableCameraNodeGraphPinFactory>();
	FEdGraphUtilities::RegisterVisualPinFactory(NodeGraphPinFactory);
}

void FComposableCameraSystemEditorModule::UnregisterNodeGraphPinFactory()
{
	if (NodeGraphPinFactory.IsValid())
	{
		FEdGraphUtilities::UnregisterVisualPinFactory(NodeGraphPinFactory);
		NodeGraphPinFactory.Reset();
	}
}

void FComposableCameraSystemEditorModule::RegisterGraphNodeFactory()
{
	GraphNodeFactory = MakeShared<FComposableCameraGraphNodeFactory>();
	FEdGraphUtilities::RegisterVisualNodeFactory(GraphNodeFactory);
}

void FComposableCameraSystemEditorModule::UnregisterGraphNodeFactory()
{
	if (GraphNodeFactory.IsValid())
	{
		FEdGraphUtilities::UnregisterVisualNodeFactory(GraphNodeFactory);
		GraphNodeFactory.Reset();
	}
}

void FComposableCameraSystemEditorModule::RegisterSequencerTrackEditor()
{
	ISequencerModule& SequencerModule = FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer");
	CameraInstanceTrackEditorHandle = SequencerModule.RegisterTrackEditor(FOnCreateTrackEditor::CreateStatic(
		&FComposableCameraInstanceTrackEditor::CreateTrackEditor));
	LevelSequenceComponentTrackEditorHandle = SequencerModule.RegisterTrackEditor(FOnCreateTrackEditor::CreateStatic(
		&FComposableCameraLevelSequenceComponentTrackEditor::CreateTrackEditor));
	PatchTrackEditorHandle = SequencerModule.RegisterTrackEditor(FOnCreateTrackEditor::CreateStatic(
		&FComposableCameraPatchTrackEditor::CreateTrackEditor));
}

void FComposableCameraSystemEditorModule::UnregisterSequencerTrackEditor()
{
	ISequencerModule* SequencerModule = FModuleManager::GetModulePtr<ISequencerModule>("Sequencer");
	if (CameraInstanceTrackEditorHandle.IsValid())
	{
		if (SequencerModule) SequencerModule->UnRegisterTrackEditor(CameraInstanceTrackEditorHandle);
		CameraInstanceTrackEditorHandle.Reset();
	}
	if (LevelSequenceComponentTrackEditorHandle.IsValid())
	{
		if (SequencerModule)
		{
			SequencerModule->UnRegisterTrackEditor(LevelSequenceComponentTrackEditorHandle);
		}
		LevelSequenceComponentTrackEditorHandle.Reset();
	}
	if (PatchTrackEditorHandle.IsValid())
	{
		if (SequencerModule)
		{
			SequencerModule->UnRegisterTrackEditor(PatchTrackEditorHandle);
		}
		PatchTrackEditorHandle.Reset();
	}
}

IMPLEMENT_MODULE(FComposableCameraSystemEditorModule, ComposableCameraSystemEditor)

#undef LOCTEXT_NAMESPACE
