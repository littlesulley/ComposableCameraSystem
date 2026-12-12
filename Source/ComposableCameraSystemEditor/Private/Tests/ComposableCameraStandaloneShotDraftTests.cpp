// Copyright 2026 Sulley. All Rights Reserved.
#include "DataAssets/ComposableCameraShotAsset.h"
#include "Editor.h"
#include "Editors/ComposableCameraShotAuthoringSession.h"
#include "Misc/AutomationTest.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraStandaloneShotDraftTest,
	"ComposableCameraSystem.ShotAuthoring.StandaloneDraftChanges",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraStandaloneShotDraftTest::RunTest(const FString&)
{
	FComposableCameraShotAuthoringSession Session;
	FString Error;
	TestFalse(TEXT("No source needs confirmation"), Session.HasModifiedDraft());
	if (!TestTrue(TEXT("Create an empty standalone shot"),
		Session.StartTemplateDraft(FComposableCameraShot(), FText::GetEmpty(), nullptr, Error))) return false;
	TestFalse(TEXT("Opening the draft is not an edit"), Session.HasModifiedDraft());
	TestTrue(TEXT("Add a subject slot"), Session.AddTarget(nullptr, Error));
	TestTrue(TEXT("Replacing or closing a modified standalone draft needs confirmation"), Session.HasModifiedDraft());
	Session.GetShot()->Lens.ManualFOV = 47.f;
	Session.NotifyViewportValueCommit();
	TestTrue(TEXT("Successive edits keep the same draft dirty"), Session.HasModifiedDraft());
	Session.Bind(Session.GetShot(), Session.GetHost());
	TestTrue(TEXT("Rebinding the current draft does not discard its edits"), Session.HasModifiedDraft());
	TestNull(TEXT("Cancelling Save as Preset creates no asset"),
		Session.SavePreset([]() -> UComposableCameraShotAsset* { return nullptr; }));
	TestTrue(TEXT("Cancelled save leaves the draft dirty"), Session.HasModifiedDraft());
	TStrongObjectPtr<UComposableCameraShotAsset> Preset(NewObject<UComposableCameraShotAsset>());
	const auto CreatePreset = [&Preset] { return Preset.Get(); };
	TestTrue(TEXT("Save copies the standalone composition"), Session.SavePreset(CreatePreset) == Preset.Get());
	TestEqual(TEXT("The preset holds the edited FOV"), Preset->Shot.Lens.ManualFOV, 47.f);
	TestFalse(TEXT("A saved composition needs no additional prompt"), Session.HasModifiedDraft());
	if (!TestTrue(TEXT("Add another subject after saving"), Session.AddTarget(nullptr, Error))) return false;
	TestTrue(TEXT("Editing the saved draft requires confirmation again"), Session.HasModifiedDraft());
	Session.SavePreset(CreatePreset);
	TestFalse(TEXT("A second successful save clears the prompt"), Session.HasModifiedDraft());
	if (!TestTrue(TEXT("Undo the last subject addition"), GEditor->UndoTransaction())) return false;
	TestEqual(TEXT("Undo changes only the draft"), Session.GetShot()->Targets.Num(), 1);
	TestEqual(TEXT("The preset remains independent"), Preset->Shot.Targets.Num(), 2);
	TestTrue(TEXT("Undo after saving changes the standalone composition"), Session.HasModifiedDraft());

	// Bind is performed after the existing discard dialog has been accepted.
	Session.Bind(nullptr, nullptr);
	TestFalse(TEXT("Discard clears the previous draft state"), Session.HasModifiedDraft());
	TestTrue(TEXT("Adding the first subject can also start a draft"), Session.AddTarget(nullptr, Error));
	TestTrue(TEXT("The implicit scratch draft is protected"), Session.HasModifiedDraft());

	TStrongObjectPtr<UComposableCameraShotAsset> Asset(NewObject<UComposableCameraShotAsset>());
	Session.Bind(&Asset->Shot, Asset.Get());
	TestFalse(TEXT("Switching to a shot asset clears draft state"), Session.HasModifiedDraft());
	Session.GetShot()->Lens.ManualFOV = 51.f;
	Session.NotifyViewportValueCommit();
	TestFalse(TEXT("Direct asset edits do not need a draft prompt"), Session.HasModifiedDraft());
	TestEqual(TEXT("Direct asset edits still reach the asset"), Asset->Shot.Lens.ManualFOV, 51.f);
	return true;
}
#endif
