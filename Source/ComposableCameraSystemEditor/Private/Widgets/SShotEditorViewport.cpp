// Copyright 2026 Sulley. All Rights Reserved.

#include "Widgets/SShotEditorViewport.h"

#include "AdvancedPreviewScene.h"
#include "Editors/ComposableCameraShotEditorViewportClient.h"
#include "Utilities/ComposableCameraViewportTransformClipboard.h"

void SShotEditorViewport::Construct(const FArguments& /*InArgs*/)
{
	// Create the PreviewScene first - the client constructor takes a pointer
	// to it, so it must exist before MakeEditorViewportClient runs.
	//
	// FAdvancedPreviewScene gives the standard "asset preview" look:
	// sky sphere + skylight + reflection capture + floor mesh + post-process,
	// loaded from the project's UAssetViewerSettings profile (same source
	// the StaticMesh / Anim / Persona editors use). Plain FPreviewScene
	// would only give a directional + sky light with a flat dark grey
	// background - wrong baseline for camera framing where designers need
	// to see how the subject reads against environment cues.
	PreviewScene = MakeUnique<FAdvancedPreviewScene>(
		FPreviewScene::ConstructionValues()
			.SetCreatePhysicsScene(false) // we don't simulate
			.SetTransactional(false)      // don't track edits in undo
			.AllowAudioPlayback(false));  // no sound in preview

	SEditorViewport::Construct(SEditorViewport::FArguments());
}

SShotEditorViewport::~SShotEditorViewport()
{
	// Two interlocking lifetime concerns (research Q7 + destruction-order
	// review):
	//
	// 1. Research Q7 lifetime gotcha #1 - clear the client's `Viewport`
	// pointer so a paint between now and the actual client destruction
	// doesn't dereference a freed FViewport.
	//
	// 2. The base `SEditorViewport` ALSO holds a TSharedPtr to our client.
	// Our member destruction order is reverse-decl: `ViewportClient`
	// (this widget's local copy) -> `PreviewScene`. After our members
	// are destroyed, `~SEditorViewport` runs and only THEN drops the
	// base's ref to the client -> the client's destructor finally fires.
	// By that time our `PreviewScene` is already torn down, so the
	// client cannot safely call `Proxy->Destroy()`. Drain proxies HERE,
	// while everything is still alive, via the explicit
	// `ReleaseSceneResources` API.
	if (ViewportClient.IsValid())
	{
		ViewportClient->Viewport = nullptr;
		ViewportClient->ReleaseSceneResources();
	}
	// Release SEditorViewport::Client BEFORE PreviewScene destructs so ~FEditorViewportClient
	// never runs with a dangling PreviewScene pointer. Do NOT call SceneViewport.Reset() here:
	// SEditorViewport::~SEditorViewport() asserts check(SceneViewport.IsUnique()), which is false
	// on a null TSharedPtr.
	ViewportClient.Reset();
	Client.Reset();
	PreviewScene.Reset();
}

void SShotEditorViewport::SetActiveShot(FComposableCameraShot* Shot, UObject* HostObject)
{
	if (ViewportClient.IsValid())
	{
		ViewportClient->SetActiveShot(Shot, HostObject);
	}
}

void SShotEditorViewport::SetMode(EShotEditorMode InMode)
{
	if (ViewportClient.IsValid())
	{
		ViewportClient->SetMode(InMode);
	}
}

void SShotEditorViewport::SetAuthoringSession(TSharedPtr<FComposableCameraShotAuthoringSession> Session)
{
	if (ViewportClient) ViewportClient->SetAuthoringSession(Session);
}

bool SShotEditorViewport::IsEditingGesture() const
{
	return ViewportClient && ViewportClient->IsEditingGesture();
}

EShotEditorMode SShotEditorViewport::GetMode() const
{
	return ViewportClient.IsValid() ? ViewportClient->GetMode() : EShotEditorMode::Drag;
}

EShotEditorReverseSolveStatus SShotEditorViewport::DiagnoseReverseSolveCurrentCamera() const
{
	return ViewportClient.IsValid()
		? ViewportClient->DiagnoseReverseSolveCurrentCamera()
		: EShotEditorReverseSolveStatus::NoActiveShot;
}

bool SShotEditorViewport::CanReverseSolveCurrentCamera() const
{
	return ViewportClient.IsValid() && ViewportClient->CanReverseSolveCurrentCamera();
}

bool SShotEditorViewport::ReverseSolveCurrentCameraToShot()
{
	return ViewportClient.IsValid() && ViewportClient->ReverseSolveCurrentCameraToShot();
}

void SShotEditorViewport::ResetViewToShot()
{
	if (ViewportClient.IsValid())
	{
		ViewportClient->ResetViewToShot();
	}
}

bool SShotEditorViewport::CopyCurrentCameraTransformToClipboard() const
{
	return ViewportClient.IsValid()
		&& FComposableCameraViewportTransformClipboard::CopyViewportCameraTransform(
			*ViewportClient,
			NSLOCTEXT("SShotEditorViewport", "ShotEditorViewport", "Shot Editor viewport"));
}

bool SShotEditorViewport::GetShowDiagnosticHud() const
{
	return ViewportClient.IsValid() ? ViewportClient->GetShowDiagnosticHud() : true;
}

void SShotEditorViewport::SetShowDiagnosticHud(bool bInShowDiagnosticHud)
{
	if (ViewportClient.IsValid())
	{
		ViewportClient->SetShowDiagnosticHud(bInShowDiagnosticHud);
	}
}

bool SShotEditorViewport::GetShowCompositionGuides() const
{
	return ViewportClient.IsValid() ? ViewportClient->GetShowCompositionGuides() : true;
}

void SShotEditorViewport::SetShowCompositionGuides(bool bInShowCompositionGuides)
{
	if (ViewportClient.IsValid())
	{
		ViewportClient->SetShowCompositionGuides(bInShowCompositionGuides);
	}
}

TSharedRef<FEditorViewportClient> SShotEditorViewport::MakeEditorViewportClient()
{
	check(PreviewScene.IsValid());
	ViewportClient = MakeShared<FComposableCameraShotEditorViewportClient>(PreviewScene.Get(), SharedThis(this));
	return ViewportClient.ToSharedRef();
}
FShotEditorDiagnostic SShotEditorViewport::GetPreviewDiagnostic() const
{
	return ViewportClient ? ViewportClient->GetPreviewDiagnostic() : FShotEditorDiagnostic{};
}
