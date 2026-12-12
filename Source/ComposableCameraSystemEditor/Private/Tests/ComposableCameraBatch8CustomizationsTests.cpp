// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Actions/ComposableCameraMoveToAction.h"
#include "Animation/Skeleton.h"
#include "Components/SkeletalMeshComponent.h"
#include "Customizations/ComposableCameraMeshProfileCustomization.h"
#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "Customizations/ComposableCameraTargetInfoCustomization.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraShot.h"
#include "DataAssets/ComposableCameraShotAsset.h"
#include "DataAssets/ComposableCameraTargetInfo.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Editor.h"
#include "Editors/ComposableCameraShotEditor.h"
#include "Engine/Engine.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "GameFramework/Actor.h"
#include "IDetailsView.h"
#include "IDetailTreeNode.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "IPropertyRowGenerator.h"
#include "ISequencer.h"
#include "ISequencerModule.h"
#include "Layout/Children.h"
#include "LevelSequence.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "MovieScene.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraInstanceSection.h"
#include "MovieScene/MovieSceneComposableCameraInstanceTrack.h"
#include "PropertyEditorModule.h"
#include "PropertyHandle.h"
#include "ReferenceSkeleton.h"
#include "SSearchableComboBox.h"
#include "Tests/ComposableCameraTestSequencerSpawnRegister.h"
#include "TickableEditorObject.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableText.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SVirtualWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/SListView.h"

namespace
{
	template <typename TWidget>
	TSharedPtr<TWidget> FindFirstBatch8WidgetOfType(const TSharedPtr<SWidget>& Root, FName WidgetType)
	{
		if (!Root.IsValid())
		{
			return nullptr;
		}
		TSharedPtr<TWidget> Found;
		TFunction<void(const TSharedRef<SWidget>&)> Walk = [&](const TSharedRef<SWidget>& Widget)
		{
			if (Found.IsValid())
			{
				return;
			}
			if (Widget->GetType() == WidgetType)
			{
				Found = StaticCastSharedRef<TWidget>(Widget);
				return;
			}
			FChildren* Children = Widget->GetChildren();
			if (!Children)
			{
				return;
			}
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				Walk(Children->GetChildAt(Index));
			}
		};
		Walk(Root.ToSharedRef());
		return Found;
	}

	bool Batch8WidgetContainsText(const TSharedPtr<SWidget>& Root, const FString& Needle)
	{
		if (!Root.IsValid())
		{
			return false;
		}
		bool bFound = false;
		TFunction<void(const TSharedRef<SWidget>&)> Walk = [&](const TSharedRef<SWidget>& Widget)
		{
			if (bFound)
			{
				return;
			}
			if (Widget->GetType() == FName(TEXT("STextBlock"))
				&& StaticCastSharedRef<STextBlock>(Widget)->GetText().ToString().Contains(Needle))
			{
				bFound = true;
				return;
			}
			FChildren* Children = Widget->GetChildren();
			if (!Children)
			{
				return;
			}
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				Walk(Children->GetChildAt(Index));
			}
		};
		Walk(Root.ToSharedRef());
		return bFound;
	}

	USkeletalMesh* MakeBatch8TestSkeletalMesh(FName RootBoneName)
	{
		USkeleton* Skeleton = NewObject<USkeleton>(GetTransientPackage(), NAME_None, RF_Transient);
		USkeletalMesh* Mesh = NewObject<USkeletalMesh>(GetTransientPackage(), NAME_None, RF_Transient);
		Mesh->SetSkeleton(Skeleton);
		{
			FReferenceSkeletonModifier Modifier(Mesh->GetRefSkeleton(), Skeleton);
			Modifier.Add(FMeshBoneInfo(RootBoneName, RootBoneName.ToString(), INDEX_NONE), FTransform::Identity);
		}
		return Mesh;
	}

	struct FBatch8TargetInfoWidgets
	{
		TSharedPtr<STextBlock> EffectiveActorLabel;
		TSharedPtr<SSearchableComboBox> BoneCombo;
	};

	FBatch8TargetInfoWidgets ExtractTargetInfoWidgets(const TSharedRef<IPropertyRowGenerator>& Generator)
	{
		FBatch8TargetInfoWidgets Result;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			const FNodeWidgets Widgets = Node->CreateNodeWidgets();
			if (!Result.EffectiveActorLabel.IsValid() && Widgets.NameWidget.IsValid() && Widgets.ValueWidget.IsValid())
			{
				if (const TSharedPtr<STextBlock> NameText =
						FindFirstBatch8WidgetOfType<STextBlock>(Widgets.NameWidget, FName(TEXT("STextBlock")));
					NameText.IsValid() && NameText->GetText().ToString() == TEXT("Effective Actor"))
				{
					Result.EffectiveActorLabel =
						FindFirstBatch8WidgetOfType<STextBlock>(Widgets.ValueWidget, FName(TEXT("STextBlock")));
				}
			}
			if (!Result.BoneCombo.IsValid() && Widgets.ValueWidget.IsValid())
			{
				Result.BoneCombo = FindFirstBatch8WidgetOfType<SSearchableComboBox>(
					Widgets.ValueWidget, FName(TEXT("SSearchableComboBox")));
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};

		for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
		{
			Visit(Root);
		}
		return Result;
	}

	TArray<FString> ReadBoneComboOptions(const TSharedRef<SSearchableComboBox>& BoneCombo)
	{
		TArray<FString> Options;
		TSharedRef<SVirtualWindow> VirtualWindow = SNew(SVirtualWindow).Size(FVector2D(400.f, 300.f));
		VirtualWindow->SetContent(BoneCombo);
		FSlateApplication::Get().RegisterVirtualWindow(VirtualWindow);
		ON_SCOPE_EXIT
		{
			BoneCombo->SetIsOpen(false);
			VirtualWindow->SetContent(SNullWidget::NullWidget);
			FSlateApplication::Get().UnregisterVirtualWindow(VirtualWindow);
		};

		VirtualWindow->SlatePrepass(1.0f);
		BoneCombo->SetIsOpen(true, /*bFocusMenu=*/false);

		if (const TSharedPtr<SSearchableComboBox::SComboListType> ListView =
				FindFirstBatch8WidgetOfType<SSearchableComboBox::SComboListType>(
					BoneCombo, FName(TEXT("SComboListType"))))
		{
			for (const TSharedPtr<FString>& Item : ListView->GetItems())
			{
				if (Item.IsValid())
				{
					Options.Add(*Item);
				}
			}
		}
		return Options;
	}
}

// ============================================================================
// [Cycle-8 P0] FComposableCameraParameterTableRowCustomization must guard all
// IPropertyHandle accesses with IsValidHandle() and use WeakSelf lambdas on
// Slate callbacks so expired FPropertyNodes never dereference null in
// AccessRawData / NotifyPreChange / NotifyPostChange.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8ParameterTableRowStaleHandleTest,
	"ComposableCameraSystem.Batch8.Editor.ParameterTableRowCustomizationStaleHandleNoCrash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8ParameterTableRowStaleHandleTest::RunTest(const FString& /*Parameters*/)
{
	if (!FSlateApplication::IsInitialized())
	{
		return false;
	}

	ON_SCOPE_EXIT
	{
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	// Build a CameraType asset with exposed Bool + Name parameters and an exposed variable.
	TStrongObjectPtr<UComposableCameraTypeAsset> TypeAsset(
		NewObject<UComposableCameraTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	{
		FComposableCameraExposedParameter BoolParam;
		BoolParam.ParameterName = TEXT("bEnableFeature");
		BoolParam.DisplayName = FText::FromString(TEXT("Enable Feature"));
		BoolParam.PinType = EComposableCameraPinType::Bool;
		TypeAsset->ExposedParameters.Add(MoveTemp(BoolParam));

		FComposableCameraExposedParameter NameParam;
		NameParam.ParameterName = TEXT("ProfileTag");
		NameParam.DisplayName = FText::FromString(TEXT("Profile Tag"));
		NameParam.PinType = EComposableCameraPinType::Name;
		TypeAsset->ExposedParameters.Add(MoveTemp(NameParam));

		FComposableCameraInternalVariable FlagVar;
		FlagVar.VariableGuid = FGuid::NewGuid();
		FlagVar.VariableName = TEXT("ExposedFlagVar");
		FlagVar.VariableType = EComposableCameraPinType::Bool;
		TypeAsset->ExposedVariables.Add(MoveTemp(FlagVar));
	}

	TStrongObjectPtr<UComposableCameraMeshProfile> Profile(
		NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
	Profile->Type = EComposableCameraMeshProfileType::CameraType;
	Profile->Camera.CameraType = TypeAsset.Get();
	Profile->Camera.Parameters.Values.Add(TEXT("OrphanLegacyParam"), TEXT("123"));

	// Phase 1: CameraType profile via IPropertyRowGenerator — retain customization & widgets
	// across generator teardown so WeakSelf.Pin() succeeds on expired handles, then drop
	// the customization and verify zero strong cycles and safe degraded callbacks.
	{
		TSharedPtr<IPropertyTypeCustomization> CapturedCustomization;
		TSharedPtr<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Generator->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		Generator->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&CapturedCustomization]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<IPropertyTypeCustomization> Instance = FComposableCameraParameterTableRowCustomization::MakeInstance();
				CapturedCustomization = Instance;
				return Instance;
			}));

		Generator->SetObjects({ Profile.Get() });

		TSharedPtr<IPropertyHandle> ParametersHandle;
		TSharedPtr<SCheckBox> ParamOverrideCheckBox;
		TSharedPtr<SWidget> ParamValueWidget;
		TSharedPtr<SCheckBox> BoolValueCheckBox;
		TSharedPtr<SEditableTextBox> NameValueTextBox;
		TSharedPtr<SEditableText> NameValueEditableText;
		TSharedPtr<SCheckBox> VarOverrideCheckBox;
		TSharedPtr<SButton> OrphanCleanupButton;

		TFunction<void(const TSharedRef<IDetailTreeNode>&)> Visit = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!ParametersHandle.IsValid())
			{
				if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
					Handle.IsValid() && Handle->IsValidHandle() && Handle->GetProperty()
					&& Handle->GetProperty()->GetFName() == GET_MEMBER_NAME_CHECKED(FComposableCameraParameterTableRow, Parameters))
				{
					ParametersHandle = Handle;
				}
			}

			TArray<FString> Filters;
			Node->GetFilterStrings(Filters);
			const FNodeWidgets Widgets = Node->CreateNodeWidgets();

			if (Filters.Contains(TEXT("Enable Feature")))
			{
				ParamOverrideCheckBox = FindFirstBatch8WidgetOfType<SCheckBox>(Widgets.NameWidget, FName(TEXT("SCheckBox")));
				ParamValueWidget = Widgets.ValueWidget;
				BoolValueCheckBox = FindFirstBatch8WidgetOfType<SCheckBox>(Widgets.ValueWidget, FName(TEXT("SCheckBox")));
			}
			else if (Filters.Contains(TEXT("Profile Tag")))
			{
				NameValueTextBox = FindFirstBatch8WidgetOfType<SEditableTextBox>(Widgets.ValueWidget, FName(TEXT("SEditableTextBox")));
				NameValueEditableText = FindFirstBatch8WidgetOfType<SEditableText>(NameValueTextBox, FName(TEXT("SEditableText")));
			}
			else if (Filters.Contains(TEXT("ExposedFlagVar")))
			{
				VarOverrideCheckBox = FindFirstBatch8WidgetOfType<SCheckBox>(Widgets.NameWidget, FName(TEXT("SCheckBox")));
			}

			if (!OrphanCleanupButton.IsValid() && Widgets.WholeRowWidget.IsValid()
				&& Batch8WidgetContainsText(Widgets.WholeRowWidget, TEXT("Clean Up Orphaned Overrides")))
			{
				OrphanCleanupButton = FindFirstBatch8WidgetOfType<SButton>(Widgets.WholeRowWidget, FName(TEXT("SButton")));
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				Visit(Child);
			}
		};

		for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
		{
			Visit(Root);
		}

		UTEST_TRUE("ParameterTableRow customization instantiated", CapturedCustomization.IsValid());
		UTEST_TRUE("Parameters handle valid before teardown", ParametersHandle.IsValid() && ParametersHandle->IsValidHandle());
		UTEST_TRUE("Exposed param override checkbox captured", ParamOverrideCheckBox.IsValid());
		UTEST_TRUE("Exposed bool value checkbox captured", BoolValueCheckBox.IsValid() && ParamValueWidget.IsValid());
		UTEST_TRUE("Exposed name text box captured", NameValueTextBox.IsValid() && NameValueEditableText.IsValid());
		UTEST_TRUE("Exposed variable override checkbox captured", VarOverrideCheckBox.IsValid());
		UTEST_TRUE("Orphan cleanup button captured", OrphanCleanupButton.IsValid());

		TSharedRef<SBox> ParamValueHost = SNew(SBox)[ParamValueWidget.ToSharedRef()];
		TSharedRef<SBox> NameValueHost = SNew(SBox)[NameValueTextBox.ToSharedRef()];
		ParamValueHost->SlatePrepass(1.0f);
		NameValueHost->SlatePrepass(1.0f);
		UTEST_FALSE("Live override checkbox initially unchecked", ParamOverrideCheckBox->IsChecked());

		// Expire underlying FPropertyNodes while customization and Slate widgets stay alive.
		Generator->SetObjects({});
		FTickableEditorObject::TickObjects(0.016f);
		UTEST_FALSE("Parameters handle is stale after SetObjects({})", ParametersHandle->IsValidHandle());

		// Exercise live-customization / stale-handle paths (AccessRawData / NotifyPreChange / NotifyPostChange).
		UTEST_FALSE("Stale override checkbox degrades to unchecked", ParamOverrideCheckBox->IsChecked());
		ParamOverrideCheckBox->ToggleCheckedState();
		UTEST_FALSE("Stale variable checkbox degrades to unchecked", VarOverrideCheckBox->IsChecked());
		VarOverrideCheckBox->ToggleCheckedState();

		ParamValueHost->Invalidate(EInvalidateWidgetReason::Prepass);
		ParamValueHost->SlatePrepass(1.0f);
		ParamValueWidget->Tick(FGeometry(), 0.0, 0.016f);
		UTEST_FALSE("Stale bool value checkbox degrades to unchecked", BoolValueCheckBox->IsChecked());
		BoolValueCheckBox->ToggleCheckedState();

		NameValueHost->Invalidate(EInvalidateWidgetReason::Prepass);
		NameValueHost->SlatePrepass(1.0f);
		static_cast<SWidget&>(*NameValueTextBox).Tick(FGeometry(), 0.0, 0.016f);
		(void)NameValueTextBox->GetText();
		static_cast<SWidget&>(*NameValueEditableText).OnKeyDown(FGeometry(), FKeyEvent(EKeys::Enter, FModifierKeysState(), 0, false, 0, 0));
		static_cast<SWidget&>(*NameValueEditableText).OnFocusLost(FFocusEvent());

#if !UE_BUILD_SHIPPING
		OrphanCleanupButton->SimulateClick();
#endif
		UTEST_TRUE("Stale orphan cleanup button does not mutate asset",
			Profile->Camera.Parameters.Values.Contains(TEXT("OrphanLegacyParam")));

		// Release customization + generator while Slate widgets remain alive: no strong callback cycle.
		const TWeakPtr<IPropertyTypeCustomization> WeakCustom = CapturedCustomization;
		CapturedCustomization.Reset();
		Generator.Reset();
		UTEST_FALSE("Retained Slate callbacks do not keep customization strongly alive", WeakCustom.IsValid());

		// Re-drive all callbacks after customization destruction (WeakSelf.Pin() returns nullptr).
		UTEST_FALSE("Destroyed-customization override checkbox degrades cleanly", ParamOverrideCheckBox->IsChecked());
		ParamOverrideCheckBox->ToggleCheckedState();
		VarOverrideCheckBox->ToggleCheckedState();
		BoolValueCheckBox->ToggleCheckedState();
		(void)NameValueTextBox->GetText();
		static_cast<SWidget&>(*NameValueEditableText).OnKeyDown(FGeometry(), FKeyEvent(EKeys::Enter, FModifierKeysState(), 0, false, 0, 0));
#if !UE_BUILD_SHIPPING
		OrphanCleanupButton->SimulateClick();
#endif
	}

	// Phase 2: Action profile exercises stale RowPropertyHandle in GetActionConfigPtr() -> AccessRawData.
	{
		TStrongObjectPtr<UComposableCameraActionTypeAsset> ActionAsset(
			NewObject<UComposableCameraActionTypeAsset>(GetTransientPackage(), NAME_None, RF_Transient));
		ActionAsset->ActionTemplate = NewObject<UComposableCameraMoveToAction>(ActionAsset.Get(), NAME_None, RF_Transient);

		TStrongObjectPtr<UComposableCameraMeshProfile> ActionProfile(
			NewObject<UComposableCameraMeshProfile>(GetTransientPackage(), NAME_None, RF_Transactional));
		ActionProfile->Type = EComposableCameraMeshProfileType::Action;
		ActionProfile->Action.ActionAsset = ActionAsset.Get();
		ActionProfile->Action.Parameters.Values.Add(TEXT("OrphanActionParam"), TEXT("1"));

		TSharedPtr<IPropertyTypeCustomization> CapturedActionCustom;
		TSharedPtr<IPropertyRowGenerator> ActionGen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		ActionGen->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		ActionGen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&CapturedActionCustom]() -> TSharedRef<IPropertyTypeCustomization>
			{
				TSharedRef<IPropertyTypeCustomization> Instance = FComposableCameraParameterTableRowCustomization::MakeInstance();
				CapturedActionCustom = Instance;
				return Instance;
			}));

		ActionGen->SetObjects({ ActionProfile.Get() });

		TSharedPtr<IPropertyHandle> ActionParamsHandle;
		TSharedPtr<SCheckBox> ActionOverrideCheckBox;
		TSharedPtr<SButton> ActionOrphanButton;
		TFunction<void(const TSharedRef<IDetailTreeNode>&)> VisitAction = [&](const TSharedRef<IDetailTreeNode>& Node)
		{
			if (!ActionParamsHandle.IsValid())
			{
				if (const TSharedPtr<IPropertyHandle> Handle = Node->CreatePropertyHandle();
					Handle.IsValid() && Handle->IsValidHandle() && Handle->GetProperty()
					&& Handle->GetProperty()->GetFName() == GET_MEMBER_NAME_CHECKED(FComposableCameraMeshActionConfig, Parameters))
				{
					ActionParamsHandle = Handle;
				}
			}

			TArray<FString> Filters;
			Node->GetFilterStrings(Filters);
			const FNodeWidgets Widgets = Node->CreateNodeWidgets();
			if (Filters.Contains(TEXT("Target Position")))
			{
				ActionOverrideCheckBox = FindFirstBatch8WidgetOfType<SCheckBox>(Widgets.NameWidget, FName(TEXT("SCheckBox")));
			}
			if (!ActionOrphanButton.IsValid() && Widgets.WholeRowWidget.IsValid()
				&& Batch8WidgetContainsText(Widgets.WholeRowWidget, TEXT("Clean Up Orphaned Overrides")))
			{
				ActionOrphanButton = FindFirstBatch8WidgetOfType<SButton>(Widgets.WholeRowWidget, FName(TEXT("SButton")));
			}

			TArray<TSharedRef<IDetailTreeNode>> Children;
			Node->GetChildren(Children, /*bInIgnoreVisibility=*/true);
			for (const TSharedRef<IDetailTreeNode>& Child : Children)
			{
				VisitAction(Child);
			}
		};

		for (const TSharedRef<IDetailTreeNode>& Root : ActionGen->GetRootTreeNodes())
		{
			VisitAction(Root);
		}

		UTEST_TRUE("Action ParameterTableRow customization instantiated", CapturedActionCustom.IsValid());
		UTEST_TRUE("Action Parameters handle valid before teardown",
			ActionParamsHandle.IsValid() && ActionParamsHandle->IsValidHandle());
		UTEST_TRUE("Action override checkbox captured", ActionOverrideCheckBox.IsValid());
		UTEST_TRUE("Action orphan cleanup button captured", ActionOrphanButton.IsValid());

		ActionGen->SetObjects({});
		FTickableEditorObject::TickObjects(0.016f);
		UTEST_FALSE("Action Parameters handle is stale after teardown", ActionParamsHandle->IsValidHandle());

		UTEST_FALSE("Stale action override checkbox degrades cleanly", ActionOverrideCheckBox->IsChecked());
		ActionOverrideCheckBox->ToggleCheckedState();
#if !UE_BUILD_SHIPPING
		ActionOrphanButton->SimulateClick();
#endif

		CapturedActionCustom.Reset();
		ActionGen.Reset();
	}

	// Phase 3: Real IDetailsView SetObject(Profile) -> SetObject(nullptr) deferred-delete pass.
	{
		int32 DetailsCustomizationBuilds = 0;
		TSharedRef<IDetailsView> DetailsView = PropModule.CreateDetailView(FDetailsViewArgs());
		DetailsView->RegisterInstancedCustomPropertyLayout(
			UComposableCameraMeshProfile::StaticClass(),
			FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraMeshProfileCustomization::MakeInstance));
		DetailsView->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&DetailsCustomizationBuilds]() -> TSharedRef<IPropertyTypeCustomization>
			{
				++DetailsCustomizationBuilds;
				return FComposableCameraParameterTableRowCustomization::MakeInstance();
			}));

		DetailsView->SetObject(Profile.Get());
		UTEST_TRUE("IDetailsView instantiated ParameterTableRowCustomization", DetailsCustomizationBuilds > 0);
		DetailsView->SetObject(nullptr);
		static_cast<SWidget&>(*DetailsView).Tick(FGeometry(), 0.0, 0.016f);
		FTickableEditorObject::TickObjects(0.016f);
	}

	return true;
}

// ============================================================================
// [Cycle-8 P1] FComposableCameraTargetInfoCustomization::ResolveLSOverrideContext
// must only fall back to FComposableCameraShotEditor::GetCurrentLiveHost() when
// OuterObjects is empty (IStructureDetailsView / FStructOnScope). Standalone
// UComposableCameraShotAsset Details views must never inherit an unrelated LS
// override from an open Shot Editor.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch8TargetInfoNoCrossAssetContaminationTest,
	"ComposableCameraSystem.Batch8.Editor.TargetInfoCustomizationDoesNotContaminateStandaloneShotAsset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch8TargetInfoNoCrossAssetContaminationTest::RunTest(const FString& /*Parameters*/)
{
	if (!GEditor || !GEngine || GEditor->IsTransactionActive() || !FSlateApplication::IsInitialized())
	{
		return false;
	}

	UWorld* TestWorld = UWorld::CreateWorld(EWorldType::Game, false);
	UTEST_NOT_NULL("Test world created", TestWorld);
	GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(TestWorld);
	ON_SCOPE_EXIT
	{
		GEngine->DestroyWorldContext(TestWorld);
		TestWorld->DestroyWorld(false);
	};
	TestWorld->InitializeActorsForPlay(FURL());
	TestWorld->BeginPlay();

	// Two distinct transient skeletal meshes so bone-picker hijacking is immediately observable.
	TStrongObjectPtr<USkeletalMesh> LSMeshA(MakeBatch8TestSkeletalMesh(TEXT("LSOverrideBoneA")));
	TStrongObjectPtr<USkeletalMesh> StandaloneMeshB(MakeBatch8TestSkeletalMesh(TEXT("StandaloneBoneB")));
	UTEST_NOT_NULL("LS test skeletal mesh created", LSMeshA.Get());
	UTEST_NOT_NULL("Standalone test skeletal mesh created", StandaloneMeshB.Get());

	AActor* LSActorA = TestWorld->SpawnActor<AActor>();
	UTEST_NOT_NULL("LS override actor A spawned", LSActorA);
	LSActorA->SetActorLabel(TEXT("LSOverrideActorA"), /*bMarkDirty=*/false);
	USkeletalMeshComponent* SkelCompA = NewObject<USkeletalMeshComponent>(LSActorA, NAME_None, RF_Transient);
	SkelCompA->SetSkinnedAsset(LSMeshA.Get());
	LSActorA->AddOwnedComponent(SkelCompA);
	LSActorA->AddInstanceComponent(SkelCompA);
	UTEST_EQUAL("LSActorA resolves LSMeshA",
		LSActorA->FindComponentByClass<USkeletalMeshComponent>()->GetSkeletalMeshAsset(), LSMeshA.Get());

	AActor* StandaloneActorB = TestWorld->SpawnActor<AActor>();
	UTEST_NOT_NULL("Standalone actor B spawned", StandaloneActorB);
	StandaloneActorB->SetActorLabel(TEXT("StandaloneActorB"), /*bMarkDirty=*/false);
	USkeletalMeshComponent* SkelCompB = NewObject<USkeletalMeshComponent>(StandaloneActorB, NAME_None, RF_Transient);
	SkelCompB->SetSkinnedAsset(StandaloneMeshB.Get());
	StandaloneActorB->AddOwnedComponent(SkelCompB);
	StandaloneActorB->AddInstanceComponent(SkelCompB);
	UTEST_EQUAL("StandaloneActorB resolves StandaloneMeshB",
		StandaloneActorB->FindComponentByClass<USkeletalMeshComponent>()->GetSkeletalMeshAsset(), StandaloneMeshB.Get());

	// Build a Level Sequence with a ComposableCameraInstanceTrack whose Target[0] is overridden to LSActorA.
	TStrongObjectPtr<ULevelSequence> Sequence(
		NewObject<ULevelSequence>(GetTransientPackage(), NAME_None, RF_Transactional));
	Sequence->Initialize();
	UMovieScene* Scene = Sequence->GetMovieScene();
	UTEST_NOT_NULL("MovieScene created", Scene);
	Scene->SetTickResolutionDirectly(FFrameRate(24, 1));
	Scene->SetDisplayRate(FFrameRate(24, 1));
	Scene->SetPlaybackRange(0, 240);

	UMovieSceneComposableCameraInstanceTrack* Track = Scene->AddTrack<UMovieSceneComposableCameraInstanceTrack>();
	UTEST_NOT_NULL("CameraInstance track created", Track);

	FComposableCameraShot InitShot;
	InitShot.Targets.SetNum(1);
	InitShot.Targets[0].Target.bUseBoneAsPivot = true;
	Track->Instance->InitializeFromShot(InitShot);

	UMovieSceneComposableCameraInstanceSection* Section =
		CastChecked<UMovieSceneComposableCameraInstanceSection>(Track->CreateNewSection());
	Section->SetRange(TRange<FFrameNumber>(0, 100));
	Track->AddSection(*Section);

	const FGuid ActorABindingGuid = Scene->AddPossessable(TEXT("LSActorABinding"), AActor::StaticClass());
	Sequence->BindPossessableObject(ActorABindingGuid, *LSActorA, TestWorld);

	const FName Target0InputPath(*FString::Printf(
		TEXT("Shot.Targets.%s.Target.Actor"),
		*Track->Instance->Shot.Targets[0].SubjectId.ToString(EGuidFormats::Digits)));
	bool bBoundTarget0 = false;
	for (FComposableCameraInstanceBinding& Slot : Track->Instance->Subjects)
	{
		if (Slot.Input == Target0InputPath)
		{
			Slot.Binding = UE::MovieScene::FRelativeObjectBindingID(ActorABindingGuid);
			bBoundTarget0 = true;
			break;
		}
	}
	UTEST_TRUE("Target[0] subject slot bound to LSActorA", bBoundTarget0);

	FSequencerInitParams SeqParams;
	SeqParams.RootSequence = Sequence.Get();
	SeqParams.PlaybackContext = MakeComposableCameraTestPlaybackContext(TestWorld);
	SeqParams.SpawnRegister = MakeComposableCameraTestSpawnRegister();
	SeqParams.ViewParams.UniqueName = TEXT("Batch8TargetInfoCrossAssetIsolation");
	TSharedPtr<ISequencer> Sequencer =
		FModuleManager::LoadModuleChecked<ISequencerModule>("Sequencer").CreateSequencer(SeqParams);
	UTEST_TRUE("Sequencer created", Sequencer.IsValid());

	ON_SCOPE_EXIT
	{
		if (Sequencer.IsValid())
		{
			Sequencer->Close();
		}
	};

	Sequencer->SetLocalTimeDirectly(FFrameTime(0));
	Sequencer->ForceEvaluate();

	// Ensure clean Shot Editor tab lifecycle before and after the test.
	if (FComposableCameraShotEditor::FindLiveTab().IsValid())
	{
		FComposableCameraShotEditor::UnregisterTabSpawner();
	}
	if (!FGlobalTabmanager::Get()->HasTabSpawner(FComposableCameraShotEditor::TabId))
	{
		FComposableCameraShotEditor::RegisterTabSpawner();
	}

	ON_SCOPE_EXIT
	{
		FComposableCameraShotEditor::UnregisterTabSpawner();
		FComposableCameraShotEditor::RegisterTabSpawner();
		if (GEditor)
		{
			GEditor->ResetTransaction(FText::GetEmpty());
		}
	};

	// Open Shot Editor on the Level Sequence UComposableCameraInstanceData.
	FComposableCameraShotEditor::OpenForShot(&Track->Instance->Shot, Track->Instance);
	UTEST_EQUAL("Shot Editor live host is Track->Instance",
		FComposableCameraShotEditor::GetCurrentLiveHost(),
		static_cast<UObject*>(Track->Instance.Get()));

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));

	auto MakeTargetGenerator = [&PropModule]() -> TSharedRef<IPropertyRowGenerator>
	{
		TSharedRef<IPropertyRowGenerator> Gen = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
		Gen->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraTargetInfo::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraTargetInfoCustomization::MakeInstance));
		return Gen;
	};

	// Precondition / Control 1: Struct-only view (Shot Editor IStructureDetailsView path, empty OuterObjects)
	// MUST still fall back to GetCurrentLiveHost() and resolve LSActorA + LSOverrideBoneA.
	{
		TSharedRef<IPropertyRowGenerator> StructGen = MakeTargetGenerator();
		StructGen->SetStructure(MakeShared<FStructOnScope>(
			FComposableCameraShot::StaticStruct(),
			reinterpret_cast<uint8*>(&Track->Instance->Shot)));

		const FBatch8TargetInfoWidgets Widgets = ExtractTargetInfoWidgets(StructGen);
		UTEST_TRUE("Struct view Effective Actor widget captured", Widgets.EffectiveActorLabel.IsValid());
		UTEST_TRUE("Struct view BoneCombo widget captured", Widgets.BoneCombo.IsValid());

		const FString EffectiveText = Widgets.EffectiveActorLabel->GetText().ToString();
		UTEST_TRUE("Struct view (Shot Editor path) resolves LSOverrideActorA",
			EffectiveText.Contains(TEXT("LSOverrideActorA")));
		UTEST_TRUE("Struct view (Shot Editor path) displays LS binding name",
			EffectiveText.Contains(TEXT("LSActorABinding")));

		const TArray<FString> Options = ReadBoneComboOptions(Widgets.BoneCombo.ToSharedRef());
		UTEST_TRUE("Struct view BoneCombo sources LSOverrideBoneA from LSActorA",
			Options.Contains(TEXT("LSOverrideBoneA")));
		UTEST_FALSE("Struct view BoneCombo does not list StandaloneBoneB",
			Options.Contains(TEXT("StandaloneBoneB")));
	}

	// Precondition / Control 2: Direct UComposableCameraInstanceData Details view resolves LSActorA via OuterObjects.
	{
		TSharedRef<IPropertyRowGenerator> InstanceGen = MakeTargetGenerator();
		InstanceGen->SetObjects({ Track->Instance.Get() });

		const FBatch8TargetInfoWidgets Widgets = ExtractTargetInfoWidgets(InstanceGen);
		UTEST_TRUE("InstanceData Effective Actor widget captured", Widgets.EffectiveActorLabel.IsValid());
		UTEST_TRUE("InstanceData BoneCombo widget captured", Widgets.BoneCombo.IsValid());

		UTEST_TRUE("InstanceData Details view resolves LSOverrideActorA",
			Widgets.EffectiveActorLabel->GetText().ToString().Contains(TEXT("LSOverrideActorA")));

		const TArray<FString> Options = ReadBoneComboOptions(Widgets.BoneCombo.ToSharedRef());
		UTEST_TRUE("InstanceData BoneCombo lists LSOverrideBoneA",
			Options.Contains(TEXT("LSOverrideBoneA")));
	}

	// Regression A: Standalone UComposableCameraShotAsset with EditorPreviewMesh = StandaloneMeshB
	// inspected while Shot Editor is still open on Track->Instance MUST NOT inherit LSActorA.
	TStrongObjectPtr<UComposableCameraShotAsset> StandalonePreviewAsset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	StandalonePreviewAsset->Shot.Targets.SetNum(1);
	StandalonePreviewAsset->Shot.Targets[0].Target.bUseBoneAsPivot = true;
#if WITH_EDITORONLY_DATA
	StandalonePreviewAsset->Shot.Targets[0].Target.EditorPreviewMesh = StandaloneMeshB.Get();
#endif

	{
		TSharedRef<IPropertyRowGenerator> StandaloneGen = MakeTargetGenerator();
		StandaloneGen->SetObjects({ StandalonePreviewAsset.Get() });

		const FBatch8TargetInfoWidgets Widgets = ExtractTargetInfoWidgets(StandaloneGen);
		UTEST_TRUE("Standalone preview ShotAsset Effective Actor widget captured", Widgets.EffectiveActorLabel.IsValid());
		UTEST_TRUE("Standalone preview ShotAsset BoneCombo widget captured", Widgets.BoneCombo.IsValid());

		const FString EffectiveText = Widgets.EffectiveActorLabel->GetText().ToString();
		UTEST_EQUAL("Standalone ShotAsset Effective Actor stays (no override)",
			EffectiveText, FString(TEXT("(no override)")));
		UTEST_FALSE("Standalone ShotAsset Effective Actor does not mention LSOverrideActorA",
			EffectiveText.Contains(TEXT("LSOverrideActorA")));
		Widgets.EffectiveActorLabel->Invalidate(EInvalidateWidgetReason::Prepass);
		Widgets.EffectiveActorLabel->SlatePrepass(1.0f);
		UTEST_TRUE("Standalone ShotAsset Effective Actor uses subdued color",
			Widgets.EffectiveActorLabel->GetColorAndOpacity() == FSlateColor::UseSubduedForeground());

		const TArray<FString> Options = ReadBoneComboOptions(Widgets.BoneCombo.ToSharedRef());
#if WITH_EDITORONLY_DATA
		UTEST_TRUE("Standalone ShotAsset BoneCombo preserves its own EditorPreviewMesh bone (StandaloneBoneB)",
			Options.Contains(TEXT("StandaloneBoneB")));
#endif
		UTEST_FALSE("Standalone ShotAsset BoneCombo does not hijack LSOverrideBoneA from open Shot Editor",
			Options.Contains(TEXT("LSOverrideBoneA")));
	}

	// Also exercise standalone UComposableCameraShotAsset in a real IDetailsView while Shot Editor is open.
	{
		int32 DetailsTargetBuilds = 0;
		TSharedRef<IDetailsView> DetailsView = PropModule.CreateDetailView(FDetailsViewArgs());
		DetailsView->RegisterInstancedCustomPropertyTypeLayout(
			FComposableCameraTargetInfo::StaticStruct()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateLambda([&DetailsTargetBuilds]() -> TSharedRef<IPropertyTypeCustomization>
			{
				++DetailsTargetBuilds;
				return FComposableCameraTargetInfoCustomization::MakeInstance();
			}));
		DetailsView->SetObject(StandalonePreviewAsset.Get());
		UTEST_TRUE("Standalone ShotAsset IDetailsView instantiated TargetInfoCustomization", DetailsTargetBuilds > 0);
		DetailsView->SetObject(nullptr);
	}

	// Regression B: Standalone UComposableCameraShotAsset with its own authored Actor (StandaloneActorB)
	// MUST resolve StandaloneBoneB and NOT LSOverrideActorA / LSOverrideBoneA.
	TStrongObjectPtr<UComposableCameraShotAsset> StandaloneActorAsset(
		NewObject<UComposableCameraShotAsset>(GetTransientPackage(), NAME_None, RF_Transient));
	StandaloneActorAsset->Shot.Targets.SetNum(1);
	StandaloneActorAsset->Shot.Targets[0].Target.bUseBoneAsPivot = true;
	StandaloneActorAsset->Shot.Targets[0].Target.Actor = StandaloneActorB;

	{
		TSharedRef<IPropertyRowGenerator> StandaloneActorGen = MakeTargetGenerator();
		StandaloneActorGen->SetObjects({ StandaloneActorAsset.Get() });

		const FBatch8TargetInfoWidgets Widgets = ExtractTargetInfoWidgets(StandaloneActorGen);
		UTEST_TRUE("Standalone actor ShotAsset Effective Actor widget captured", Widgets.EffectiveActorLabel.IsValid());
		UTEST_TRUE("Standalone actor ShotAsset BoneCombo widget captured", Widgets.BoneCombo.IsValid());

		const FString EffectiveText = Widgets.EffectiveActorLabel->GetText().ToString();
		UTEST_EQUAL("Standalone actor ShotAsset Effective Actor stays (no override)",
			EffectiveText, FString(TEXT("(no override)")));
		UTEST_FALSE("Standalone actor ShotAsset Effective Actor does not mention LSOverrideActorA",
			EffectiveText.Contains(TEXT("LSOverrideActorA")));

		const TArray<FString> Options = ReadBoneComboOptions(Widgets.BoneCombo.ToSharedRef());
		UTEST_TRUE("Standalone actor ShotAsset BoneCombo lists StandaloneBoneB from StandaloneActorB",
			Options.Contains(TEXT("StandaloneBoneB")));
		UTEST_FALSE("Standalone actor ShotAsset BoneCombo does not hijack LSOverrideBoneA",
			Options.Contains(TEXT("LSOverrideBoneA")));
	}

	// Explicitly verify Shot Editor tab cleans up without leaving a live tab behind.
	FComposableCameraShotEditor::UnregisterTabSpawner();
	FComposableCameraShotEditor::RegisterTabSpawner();
	UTEST_FALSE("No dangling Shot Editor tab remains after cleanup",
		FComposableCameraShotEditor::FindLiveTab().IsValid());
	UTEST_NULL("Shot Editor live host cleared after cleanup",
		FComposableCameraShotEditor::GetCurrentLiveHost());

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
