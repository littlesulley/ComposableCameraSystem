// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Tests/ComposableCameraMeshLayerTestHarness.h"

#include "Customizations/ComposableCameraParameterTableRowCustomization.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "EditorViewportClient.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "IDetailTreeNode.h"
#include "IPropertyRowGenerator.h"
#include "Layout/Children.h"
#include "MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h"
#include "MeshCamera/ComposableCameraMeshLayerEditPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerEdModeInternal.h"
#include "MeshCamera/ComposableCameraMeshLayerModeToolkit.h"
#include "MeshCamera/ComposableCameraMeshLayerPreviewBuild.h"
#include "MeshCamera/ComposableCameraMeshLayerRendering.h"
#include "MeshCamera/ComposableCameraMeshLayerSavedPreview.h"
#include "MeshCamera/ComposableCameraMeshLayerShapes.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "UnrealClient.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
	class FMeshUXTestModeTools : public FEditorModeTools
	{
	public:
		explicit FMeshUXTestModeTools(UWorld& InWorld) : TestWorld(&InWorld) {}
		virtual UWorld* GetWorld() const override { return TestWorld; }
	private:
		UWorld* TestWorld = nullptr;
	};

	class FMeshUXTestViewport : public FViewport
	{
	public:
		explicit FMeshUXTestViewport(FViewportClient* InClient) : FViewport(InClient) { SizeX = 800; SizeY = 600; }
		bool bRightDown = false;
		virtual void* GetWindow() override { return nullptr; }
		virtual void MoveWindow(int32, int32, int32, int32) override {}
		virtual void Destroy() override {}
		virtual bool SetUserFocus(bool) override { return false; }
		virtual bool KeyState(FKey Key) const override { return Key == EKeys::RightMouseButton && bRightDown; }
		virtual int32 GetMouseX() const override { return 400; }
		virtual int32 GetMouseY() const override { return 300; }
		virtual void GetMousePos(FIntPoint& MousePosition, const bool = true) override { MousePosition = FIntPoint(400, 300); }
		virtual void SetMouse(int32, int32) override {}
		virtual void ProcessInput(float) override {}
		virtual FVector2D VirtualDesktopPixelToViewport(FIntPoint) const override { return FVector2D(0.5, 0.5); }
		virtual FIntPoint ViewportToVirtualDesktopPixel(FVector2D) const override { return FIntPoint(400, 300); }
		virtual void InvalidateDisplay() override {}
		virtual void DeferInvalidateHitProxy() override {}
		virtual FViewportFrame* GetViewportFrame() override { return nullptr; }
	};

	void AddMeshUXFlatFloorTriangle(
		FComposableCameraMeshSurfaceAuthoringData& Data,
		const FGuid& LayerId,
		float Z,
		const FVector2D& Offset = FVector2D::ZeroVector,
		const FGuid& ShapeId = FGuid())
	{
		const int32 Base = Data.Vertices.Num();
		Data.Vertices.Append({
			FVector3f(static_cast<float>(Offset.X), static_cast<float>(Offset.Y), Z),
			FVector3f(static_cast<float>(Offset.X + 200.0), static_cast<float>(Offset.Y), Z),
			FVector3f(static_cast<float>(Offset.X), static_cast<float>(Offset.Y + 200.0), Z)
		});
		Data.Indices.Append({ Base, Base + 1, Base + 2 });
		Data.TriangleLayerIds.Add(LayerId);
		Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num() - 1);
		Data.TriangleShapeIds.Add(ShapeId);
	}

	TSharedPtr<SCheckBox> FindMeshUXFirstCheckBoxInWidget(const TSharedPtr<SWidget>& Widget)
	{
		if (!Widget.IsValid()) { return nullptr; }
		if (Widget->GetType() == FName(TEXT("SCheckBox")))
		{
			return StaticCastSharedPtr<SCheckBox>(Widget);
		}
		FChildren* Children = Widget->GetChildren();
		for (int32 Idx = 0; Children && Idx < Children->Num(); ++Idx)
		{
			if (TSharedPtr<SCheckBox> Found = FindMeshUXFirstCheckBoxInWidget(Children->GetChildAt(Idx)))
			{
				return Found;
			}
		}
		return nullptr;
	}

	void GatherMeshUXDetailNodes(const TSharedRef<IDetailTreeNode>& Root, TArray<TSharedRef<IDetailTreeNode>>& Out)
	{
		Out.Add(Root);
		TArray<TSharedRef<IDetailTreeNode>> Children;
		Root->GetChildren(Children, true);
		for (const TSharedRef<IDetailTreeNode>& Child : Children)
		{
			GatherMeshUXDetailNodes(Child, Out);
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshPriorityCoverageTest,
	"ComposableCameraSystem.Editor.MeshCamera.PriorityVisualCoverageAndLiveInvalidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshPriorityCoverageTest::RunTest(const FString&)
{
	using namespace UE::ComposableCamera::MeshEditor;

	TArray<FComposableCameraMeshLayerDefinition> Layers;
	Layers.SetNum(2);
	Layers[0].LayerId = FGuid::NewGuid();
	Layers[0].Priority = 0;
	Layers[1].LayerId = FGuid::NewGuid();
	Layers[1].Priority = 10; // Lower row has higher Priority -> must win visual coverage!

	FComposableCameraMeshSurfaceAuthoringData Data;
	AddMeshUXFlatFloorTriangle(Data, Layers[0].LayerId, 0.0f);
	AddMeshUXFlatFloorTriangle(Data, Layers[1].LayerId, 0.0f);

	FResolvedSurfaceVisualization AuthoringVis;
	BuildAuthoringVisualization(Data, Layers, AuthoringVis);
	if (!TestFalse(TEXT("Coverage cells resolved"), AuthoringVis.Cells.IsEmpty()))
	{
		return false;
	}
	for (const FResolvedSurfaceCell& Cell : AuthoringVis.Cells)
	{
		for (const FResolvedSurfacePatch& Patch : Cell.Patches)
		{
			TestEqual(TEXT("Higher-Priority lower row wins visual coverage"), Patch.LayerIndex, 1);
		}
	}

	// Verify incremental FAuthoringVisualizationUpdate agrees with Priority precedence.
	FResolvedSurfaceVisualization IncrementalVis;
	FAuthoringVisualizationUpdate Update;
	Update.Begin(Data, Layers, IncrementalVis, nullptr, nullptr);
	while (!Update.Advance(Data, Layers, IncrementalVis, 256)) {}
	TestEqual(TEXT("Incremental resolver matches cell count"), IncrementalVis.Cells.Num(), AuthoringVis.Cells.Num());
	for (const FResolvedSurfaceCell& Cell : IncrementalVis.Cells)
	{
		TestEqual(TEXT("Incremental dominant layer honors Priority"), Cell.LayerIndex, 1);
	}

	// Verify live Priority edit in ApplySelectedLayer invalidates coverage.
	FTestableMeshLayerEdMode Mode;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
	Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>();
	Mode.Settings->Layers = Layers;
	Mode.Settings->NormalizeLayers();
	Mode.Settings->WorkingData = Data;
	Mode.Settings->OnLayerDataChanged.BindRaw(&Mode, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);
	Mode.bVisualizationDirty = false;
	Mode.SelectionEditor->Layer = Mode.Settings->Layers[0];
	Mode.SelectionEditor->Layer.Priority = 25;
	Mode.ApplySelectedLayer();
	TestTrue(TEXT("Editing Layer Priority invalidates cached coverage immediately"), Mode.bVisualizationDirty);
	Mode.Settings->OnLayerDataChanged.Unbind();

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshInputAndFlushTest,
	"ComposableCameraSystem.Editor.MeshCamera.ViewportInputLifecycleAndPendingShapeFlush",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshInputAndFlushTest::RunTest(const FString&)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Disposable Editor World created"), World))
	{
		return false;
	}

	const bool bPassed = [this, World]() -> bool
	{
		TSharedRef<FMeshUXTestModeTools> Tools = MakeShared<FMeshUXTestModeTools>(*World);
		FEditorViewportClient Client(&Tools.Get());
		FMeshUXTestViewport Viewport(&Client);
		Client.Viewport = &Viewport;
		ON_SCOPE_EXIT { Client.Viewport = nullptr; };

		FTestableMeshLayerEdMode Mode;
		Mode.Owner = &Tools.Get();
		ON_SCOPE_EXIT { Mode.Owner = nullptr; };
		Mode.TargetLevel = World->PersistentLevel;
		Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
		Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional);
		Mode.Settings->Layers.AddDefaulted();
		Mode.Settings->NormalizeLayers();
		Mode.Settings->Layers[0].TraceChannel = ECC_Camera;

		// Spawn a queryable floor so FlushPendingShapes / ApplyWorkingDataToLevel can trace it.
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		AActor* Floor = World->SpawnActor<AActor>();
		if (!TestTrue(TEXT("Cube and Floor actor exist"), Cube && Floor))
		{
			return false;
		}
		UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(Floor);
		Floor->SetRootComponent(FloorComp);
		Floor->AddInstanceComponent(FloorComp);
		FloorComp->SetMobility(EComponentMobility::Movable);
		FloorComp->SetStaticMesh(Cube);
		FloorComp->SetRelativeScale3D(FVector(20.0, 20.0, 0.1));
		Floor->SetActorLocation(FVector(0.0, 0.0, -5.0));
		FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		FloorComp->SetCollisionResponseToAllChannels(ECR_Ignore);
		FloorComp->SetCollisionResponseToChannel(ECC_Camera, ECR_Block);
		FloorComp->RegisterComponent();

		// 1. Polygon draft survives RightMouseButton (camera rotation) AND LostFocus.
		Mode.Settings->Tool = EComposableCameraMeshDrawTool::Polygon;
		Mode.bHasHoverHit = true;
		Mode.HoverHit.ImpactPoint = FVector(0.0, 0.0, 0.0);
		Mode.HoverHit.ImpactNormal = FVector::UpVector;
		Mode.BeginShape();
		Mode.ShapePoints.Add(FVector2D(120.0, 0.0));
		Mode.InputKey(&Client, &Viewport, EKeys::RightMouseButton, IE_Pressed);
		TestTrue(TEXT("RMB camera rotation does not cancel Polygon draft"),
			Mode.bDrawingShape && Mode.ShapePoints.Num() == 2);

		Mode.LostFocus(&Client, &Viewport);
		TestTrue(TEXT("LostFocus preserves multi-click Polygon vertices"),
			Mode.bDrawingShape && Mode.ShapePoints.Num() == 2);
		Mode.CancelInteraction();

		// 2. [ / ] brush radius & tool hotkeys (suppressed while RMB is held for WASD fly).
		const double InitialRadius = Mode.Settings->BrushRadius;
		TestTrue(TEXT("RightBracket grows BrushRadius"),
			Mode.InputKey(&Client, &Viewport, EKeys::RightBracket, IE_Pressed)
			&& Mode.Settings->BrushRadius > InitialRadius);
		Viewport.bRightDown = true;
		Mode.InputKey(&Client, &Viewport, EKeys::R, IE_Pressed);
		TestTrue(TEXT("WASD/R camera fly while RMB held does not switch draw tool"),
			Mode.Settings->Tool == EComposableCameraMeshDrawTool::Polygon);
		Viewport.bRightDown = false;
		TestTrue(TEXT("Hotkey 3 switches to Erase when RMB is not held"),
			Mode.InputKey(&Client, &Viewport, EKeys::Three, IE_Pressed)
			&& Mode.Settings->Tool == EComposableCameraMeshDrawTool::Erase);

		// 3. Queued PendingShape is flushed synchronously by ApplyWorkingDataToLevel().
		FComposableCameraMeshAuthoredShape PendingRect;
		PendingRect.ShapeId = FGuid::NewGuid();
		PendingRect.LayerId = Mode.Settings->GetActiveLayerId();
		PendingRect.Type = EComposableCameraMeshShapeType::Rectangle;
		PendingRect.ControlPoints = { FVector2D(-80.0, -80.0), FVector2D(80.0, 80.0) };
		PendingRect.SampleSpacing = 80.0;
		if (!TestTrue(TEXT("Pending rectangle queued"), Mode.QueueShapeCreation(PendingRect, World) && Mode.IsCreatingShapes()))
		{
			return false;
		}
		Mode.InputKey(&Client, &Viewport, EKeys::RightMouseButton, IE_Pressed);
		TestTrue(TEXT("RMB does not discard PendingShapes"), Mode.IsCreatingShapes());

		TestTrue(TEXT("ApplyWorkingDataToLevel flushes PendingShapes and writes to StorageActor"),
			Mode.ApplyWorkingDataToLevel());
		TestFalse(TEXT("PendingShapes drained cleanly"), Mode.IsCreatingShapes());
		AComposableCameraMeshSurfaceStorageActor* SavedActor = Mode.FindStorageActor();
		TestTrue(TEXT("StorageActor received flushed shape triangles"),
			SavedActor != nullptr && !SavedActor->GetRuntimeData().Indices.IsEmpty()
			&& SavedActor->GetAuthoringData().Shapes.Num() == 1);

		Mode.Owner = nullptr;
		return true;
	}();

	World->DestroyWorld(false);
	return bPassed;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshSelectAndElevationTest,
	"ComposableCameraSystem.Editor.MeshCamera.CrossLayerSelectHandlesAndElevationDrag",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshSelectAndElevationTest::RunTest(const FString&)
{
	using namespace UE::ComposableCamera::MeshEditor;

	FTestableMeshLayerEdMode Mode;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>(GetTransientPackage(), NAME_None, RF_Transactional);
	Mode.Settings->Layers.SetNum(2);
	Mode.Settings->NormalizeLayers();
	Mode.Settings->Layers[0].Priority = 0;
	Mode.Settings->Layers[1].Priority = 5;

	// Shape on Layer 0 + Shape on Layer 1 + Freehand triangle on Layer 0.
	FComposableCameraMeshAuthoredShape Rect0;
	Rect0.ShapeId = FGuid::NewGuid();
	Rect0.LayerId = Mode.Settings->Layers[0].LayerId;
	Rect0.Type = EComposableCameraMeshShapeType::Rectangle;
	Rect0.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(100.0, 100.0) };
	FComposableCameraMeshEraseStamp Hole;
	Hole.Center = FVector(50.0, 50.0, 0.0);
	Hole.Radius = 10.0;
	Hole.Depth = 20.0;
	Rect0.Erasures.Add(Hole);

	TArray<FVector2D> Outline;
	FComposableCameraMeshSurfaceAuthoringData Geo0;
	BuildShapeOutline(Rect0, Outline);
	BuildProjectedShape(Outline, 100.0, Rect0.LayerId,
		[](const FVector2D& Pt, FVector& Out) { Out = FVector(Pt.X, Pt.Y, 0.0); return true; }, Geo0);
	AppendShapeGeometry(Mode.Settings->WorkingData, Geo0, Rect0.ShapeId);
	Mode.Settings->WorkingData.Shapes.Add(Rect0);

	FComposableCameraMeshAuthoredShape Poly1;
	Poly1.ShapeId = FGuid::NewGuid();
	Poly1.LayerId = Mode.Settings->Layers[1].LayerId;
	Poly1.Type = EComposableCameraMeshShapeType::Polygon;
	Poly1.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(120.0, 0.0), FVector2D(0.0, 120.0) };
	FComposableCameraMeshSurfaceAuthoringData Geo1;
	BuildShapeOutline(Poly1, Outline);
	BuildProjectedShape(Outline, 120.0, Poly1.LayerId,
		[](const FVector2D& Pt, FVector& Out) { Out = FVector(Pt.X, Pt.Y, 0.0); return true; }, Geo1);
	AppendShapeGeometry(Mode.Settings->WorkingData, Geo1, Poly1.ShapeId);
	Mode.Settings->WorkingData.Shapes.Add(Poly1);

	AddMeshUXFlatFloorTriangle(Mode.Settings->WorkingData, Mode.Settings->Layers[0].LayerId, 0.0f, FVector2D(500.0, 500.0));

	// 1. Cross-layer picking chooses Layer 1 (Priority 5) over Layer 0 (Priority 0) at (25, 25).
	FGuid PickedLayerId;
	const FGuid PickedShapeId = FindShapeOnRayAcrossLayers(
		Mode.Settings->WorkingData,
		Mode.Settings->Layers,
		FVector(25.0, 25.0, 500.0),
		FVector::DownVector,
		&PickedLayerId);
	TestTrue(TEXT("Cross-layer pick resolves higher-priority Layer 1 Shape"),
		PickedShapeId == Poly1.ShapeId && PickedLayerId == Mode.Settings->Layers[1].LayerId);

	bool bIsFreehand = false;
	const FGuid FreehandLayer = FindLayerTriangleOnRay(
		Mode.Settings->WorkingData,
		Mode.Settings->Layers,
		FVector(520.0, 520.0, 500.0),
		FVector::DownVector,
		&bIsFreehand);
	TestTrue(TEXT("Freehand triangle ray query identifies unstructured Brush mesh"),
		FreehandLayer == Mode.Settings->Layers[0].LayerId && bIsFreehand);

	// 2. Overlays include both enabled layers, 8 Rectangle handles, and 6 (3+3) Polygon handles.
	Mode.RebuildShapeOverlays();
	TestEqual(TEXT("Overlays built for all enabled layers"), Mode.ShapeOverlays.Num(), 2);
	const auto* RectOverlay = Mode.ShapeOverlays.FindByPredicate([&](const auto& O) { return O.ShapeId == Rect0.ShapeId; });
	const auto* PolyOverlay = Mode.ShapeOverlays.FindByPredicate([&](const auto& O) { return O.ShapeId == Poly1.ShapeId; });
	if (!TestTrue(TEXT("Both shape overlays exist"), RectOverlay && PolyOverlay))
	{
		return false;
	}
	TestEqual(TEXT("Rectangle exposes 4 corner + 4 edge handles"), RectOverlay->Controls.Num(), 8);
	TestEqual(TEXT("Polygon exposes 3 vertex + 3 edge-midpoint handles"), PolyOverlay->Controls.Num(), 6);

	// 3. Dragging Rectangle right-edge handle (index 5) updates X1 only; dragging whole Rectangle to Z=350 updates PlaneOrigin.Z and Erasures.Z!
	Mode.SelectedShapeId = Rect0.ShapeId;
	Mode.bEditingShape = true;
	Mode.EditControlIndex = 5;
	Mode.bHasHoverHit = true;
	Mode.HoverHit.ImpactPoint = FVector(180.0, 40.0, 0.0);
	Mode.UpdateEditPreview();
	TestTrue(TEXT("Rectangle right-edge handle resizes X1 while preserving Y0/Y1"),
		FMath::IsNearlyEqual(Mode.EditShape.ControlPoints[1].X, 180.0)
		&& FMath::IsNearlyEqual(Mode.EditShape.ControlPoints[0].Y, 0.0)
		&& FMath::IsNearlyEqual(Mode.EditShape.ControlPoints[1].Y, 100.0));

	Mode.EditControlIndex = INDEX_NONE;
	Mode.EditDragStart = FVector2D(50.0, 50.0);
	Mode.HoverHit.ImpactPoint = FVector(250.0, 150.0, 350.0);
	Mode.UpdateEditPreview();
	TestTrue(TEXT("Cross-elevation whole-shape drag updates PlaneOrigin.Z and Erasure.Center.Z to target floor"),
		FMath::IsNearlyEqual(Mode.EditShape.PlaneOrigin.Z, 350.0)
		&& Mode.EditShape.Erasures.Num() == 1
		&& FMath::IsNearlyEqual(Mode.EditShape.Erasures[0].Center.Z, 350.0));

	// 4. Dragging Polygon edge-midpoint handle (index 3 = N + 0) inserts a 4th vertex cleanly.
	Mode.Settings->SelectLayer(Poly1.LayerId);
	Mode.SelectedShapeId = Poly1.ShapeId;
	Mode.bEditingShape = true;
	Mode.EditControlIndex = 3;
	Mode.HoverHit.ImpactPoint = FVector(60.0, -40.0, 0.0);
	Mode.UpdateEditPreview();
	TestEqual(TEXT("Dragging Polygon edge-midpoint handle inserts a new vertex"), Mode.EditShape.ControlPoints.Num(), 4);
	TestTrue(TEXT("Inserted vertex placed at dragged position"), Mode.EditShape.ControlPoints[1].Equals(FVector2D(60.0, -40.0)));
	Mode.CancelInteraction();

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshBrushDedupAndClearTest,
	"ComposableCameraSystem.Editor.MeshCamera.FreehandBrushDedupAndLayerActions",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshBrushDedupAndClearTest::RunTest(const FString&)
{
	using namespace UE::ComposableCamera::MeshEditor;

	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Editor World created"), World))
	{
		return false;
	}

	const bool bPassed = [this, World]() -> bool
	{
		TSharedRef<FMeshUXTestModeTools> Tools = MakeShared<FMeshUXTestModeTools>(*World);
		FTestableMeshLayerEdMode Mode;
		Mode.Owner = &Tools.Get();
		Mode.TargetLevel = World->PersistentLevel;
		Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
		Mode.Settings->Layers.AddDefaulted();
		Mode.Settings->NormalizeLayers();
		Mode.Settings->Layers[0].TraceChannel = ECC_Camera;
		Mode.Settings->BrushRadius = 100.0;

		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		AActor* Floor = World->SpawnActor<AActor>();
		if (!TestTrue(TEXT("Floor mesh exists"), Cube && Floor))
		{
			return false;
		}
		UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(Floor);
		Floor->SetRootComponent(FloorComp);
		Floor->AddInstanceComponent(FloorComp);
		FloorComp->SetMobility(EComponentMobility::Movable);
		FloorComp->SetStaticMesh(Cube);
		FloorComp->SetRelativeScale3D(FVector(20.0, 20.0, 0.1));
		Floor->SetActorLocation(FVector(0.0, 0.0, -5.0));
		FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
		FloorComp->SetCollisionResponseToAllChannels(ECR_Ignore);
		FloorComp->SetCollisionResponseToChannel(ECC_Camera, ECR_Block);
		FloorComp->RegisterComponent();

		const FGuid LayerId = Mode.Settings->GetActiveLayerId();

		// Author a retained Rectangle Shape at (0,0)..(80,80), then paint 5 overlapping freehand stamps at (0,0).
		FComposableCameraMeshAuthoredShape AuthoredRect;
		AuthoredRect.ShapeId = FGuid::NewGuid();
		AuthoredRect.LayerId = LayerId;
		AuthoredRect.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(80.0, 80.0) };
		TArray<FVector2D> Outline;
		FComposableCameraMeshSurfaceAuthoringData RectGeo;
		BuildShapeOutline(AuthoredRect, Outline);
		BuildProjectedShape(Outline, 100.0, LayerId,
			[](const FVector2D& Pt, FVector& Out) { Out = FVector(Pt.X, Pt.Y, 0.0); return true; }, RectGeo);
		const int32 ShapeTriCount = RectGeo.TriangleLayerIds.Num();
		AppendShapeGeometry(Mode.Settings->WorkingData, RectGeo, AuthoredRect.ShapeId);
		Mode.Settings->WorkingData.Shapes.Add(AuthoredRect);

		FHitResult StampHit;
		StampHit.ImpactPoint = FVector(0.0, 0.0, 0.0);
		StampHit.ImpactNormal = FVector::UpVector;

		TestTrue(TEXT("First freehand stamp succeeds"), Mode.AddProjectedBrushStamp(StampHit, LayerId));
		const int32 TrisAfterOneStamp = Mode.Settings->WorkingData.TriangleLayerIds.Num();

		for (int32 Repeat = 0; Repeat < 4; ++Repeat)
		{
			TestTrue(TEXT("Repeated overlapping freehand stamp succeeds"), Mode.AddProjectedBrushStamp(StampHit, LayerId));
		}
		const int32 TrisAfterFiveIdenticalStamps = Mode.Settings->WorkingData.TriangleLayerIds.Num();

		// Freehand overlap subtraction prevents 5x linear pile-up while preserving authored Shape triangles!
		TestTrue(TEXT("Overlapping freehand stamps stay bounded well below 5x pile-up"),
			TrisAfterFiveIdenticalStamps < ShapeTriCount + (TrisAfterOneStamp - ShapeTriCount) * 3);
		int32 SurvivingShapeTris = 0;
		for (const FGuid& Owner : Mode.Settings->WorkingData.TriangleShapeIds)
		{
			if (Owner == AuthoredRect.ShapeId) { ++SurvivingShapeTris; }
		}
		TestEqual(TEXT("Freehand overlap subtraction never clips authored Shape triangles"), SurvivingShapeTris, ShapeTriCount);
		TestTrue(TEXT("Freehand overlap subtraction never records erasures on authored Shapes"),
			Mode.Settings->WorkingData.Shapes[0].Erasures.IsEmpty());

		// Test ClearActiveLayerGeometry on a single-layer document + DuplicateActiveLayer.
		TestTrue(TEXT("HasActiveLayerGeometry is true before clear"), Mode.Settings->HasActiveLayerGeometry());
		TestTrue(TEXT("ClearActiveLayerGeometry works even on the sole remaining Layer"), Mode.Settings->ClearActiveLayerGeometry());
		TestTrue(TEXT("Layer geometry and Shapes cleared"),
			Mode.Settings->WorkingData.Indices.IsEmpty() && Mode.Settings->WorkingData.Shapes.IsEmpty());

		Mode.Settings->Layers[0].Priority = 7;
		Mode.Settings->Layers[0].Name = TEXT("Arena");
		const int32 DupIdx = Mode.Settings->DuplicateActiveLayer();
		TestEqual(TEXT("DuplicateActiveLayer inserts and selects the copy"), DupIdx, 1);
		TestTrue(TEXT("Duplicated Layer inherits Priority and receives distinct GUID"),
			Mode.Settings->Layers[1].Priority == 7 && Mode.Settings->Layers[1].LayerId != LayerId);

		Mode.Owner = nullptr;
		return true;
	}();

	World->DestroyWorld(false);
	return bPassed;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshLayerCopyNameTest,
	"ComposableCameraSystem.Editor.MeshCamera.DuplicateLayerNameBoundary",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshLayerCopyNameTest::RunTest(const FString&)
{
	UComposableCameraMeshLayerToolSettings* Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
	Settings->AddLayer();
	const FString BaseName = FString::ChrN(NAME_SIZE - 6, TEXT('L'));
	Settings->Layers[0].Name = *BaseName;

	const int32 First = Settings->DuplicateActiveLayer();
	TestTrue(TEXT("The last fitting suffix is preserved"), Settings->Layers[First].Name.ToString() == BaseName + TEXT(" Copy"));
	const int32 Second = Settings->DuplicateActiveLayer();
	TestTrue(TEXT("Copying a maximum-length label keeps the label"), Settings->Layers[Second].Name == Settings->Layers[First].Name);
	TestTrue(TEXT("Identically labelled layers have independent identities"), Settings->Layers[Second].LayerId != Settings->Layers[First].LayerId);
	TestTrue(TEXT("Original label is unchanged"), Settings->Layers[0].Name.ToString() == BaseName);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshProbeTwoStoreyTest,
	"ComposableCameraSystem.Editor.MeshCamera.ProbeTwoStoreyAndSteepSlopeParity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshProbeTwoStoreyTest::RunTest(const FString&)
{
	FTestableMeshLayerEdMode Mode;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
	Mode.Settings->Layers.SetNum(2);
	Mode.Settings->NormalizeLayers();
	Mode.Settings->Layers[0].Name = TEXT("MultiFloorLayer");
	Mode.Settings->Layers[0].bEnabled = true;
	Mode.Settings->Layers[1].Name = TEXT("DisabledGroundLayer");
	Mode.Settings->Layers[1].bEnabled = false;

	// Layer 0 covers BOTH Z=0 (ground floor) AND Z=180 (upper balcony directly above at the same XY!).
	AddMeshUXFlatFloorTriangle(Mode.Settings->WorkingData, Mode.Settings->Layers[0].LayerId, 0.0f);
	AddMeshUXFlatFloorTriangle(Mode.Settings->WorkingData, Mode.Settings->Layers[0].LayerId, 180.0f);
	// Disabled Layer 1 covers Z=0 at (500, 500), while enabled Layer 0 has an upper balcony at Z=180 at (500, 500).
	AddMeshUXFlatFloorTriangle(Mode.Settings->WorkingData, Mode.Settings->Layers[1].LayerId, 0.0f, FVector2D(500.0, 500.0));
	AddMeshUXFlatFloorTriangle(Mode.Settings->WorkingData, Mode.Settings->Layers[0].LayerId, 180.0f, FVector2D(500.0, 500.0));
	Mode.Settings->TouchDocument();

	FHitResult GroundHit;
	GroundHit.ImpactPoint = FVector(40.0, 40.0, 0.0);
	GroundHit.ImpactNormal = FVector::UpVector;

	FComposableCameraMeshLayerEdMode::FProbeDiagnosticResult Result;
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, Result);
	if (!TestEqual(TEXT("Upper balcony of same Layer does NOT shadow valid ground-floor match"), Result.MatchedLayers.Num(), 1))
	{
		return false;
	}
	TestTrue(TEXT("Matched ground-floor surface Z=0"), FMath::IsNearlyEqual(Result.MatchedLayers[0].VerticalDistance, 0.0, 1.e-3));

	// At (540, 540, 0), enabled Layer 0 is 180 cm above (height miss), while disabled Layer 1 is right at Z=0!
	GroundHit.ImpactPoint = FVector(540.0, 540.0, 0.0);
	Mode.EvaluateProbeAtWorldHit(GroundHit, 15.0, Result);
	TestTrue(TEXT("No enabled Layer matched within tolerance"), Result.MatchedLayers.IsEmpty());
	TestTrue(TEXT("Probe detects both height-rejected upper Layer AND disabled ground Layer simultaneously"),
		Result.NearestRejectedLayerId == Mode.Settings->Layers[0].LayerId && Result.bHitDisabledLayerOnly);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshLayerRequiredOverrideTest,
	"ComposableCameraSystem.Editor.MeshCamera.LayerParameterOverridesUnlockedRequired",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshLayerRequiredOverrideTest::RunTest(const FString&)
{
	UComposableCameraTypeAsset* CameraAsset = NewObject<UComposableCameraTypeAsset>();
	FComposableCameraExposedParameter ReqParam;
	ReqParam.ParameterName = TEXT("RequiredDistance");
	ReqParam.DisplayName = FText::FromString(TEXT("Required Distance"));
	ReqParam.PinType = EComposableCameraPinType::Float;
	ReqParam.bRequired = true;
	CameraAsset->ExposedParameters.Add(ReqParam);

	UComposableCameraMeshProfile* Profile = NewObject<UComposableCameraMeshProfile>();
	Profile->Type = EComposableCameraMeshProfileType::CameraType;
	Profile->Camera.CameraType = CameraAsset;
	Profile->Camera.Parameters.Values.Add(TEXT("RequiredDistance"), TEXT("650.0"));

	UComposableCameraMeshLayerSelection* Selection = NewObject<UComposableCameraMeshLayerSelection>();
	Selection->Layer.LayerId = FGuid::NewGuid();
	Selection->Layer.Profile = Profile;

	FPropertyEditorModule& PropModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
	TSharedRef<IPropertyRowGenerator> Generator = PropModule.CreatePropertyRowGenerator(FPropertyRowGeneratorArgs());
	Generator->RegisterInstancedCustomPropertyTypeLayout(
		FComposableCameraExposedParameterValues::StaticStruct()->GetFName(),
		FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FComposableCameraParameterTableRowCustomization::MakeInstance));
	Generator->SetObjects({ Selection });

	TArray<TSharedRef<IDetailTreeNode>> AllNodes;
	for (const TSharedRef<IDetailTreeNode>& Root : Generator->GetRootTreeNodes())
	{
		GatherMeshUXDetailNodes(Root, AllNodes);
	}

	TSharedPtr<SCheckBox> FoundOverrideCheckbox;
	for (const TSharedRef<IDetailTreeNode>& Node : AllNodes)
	{
		TArray<FString> FilterStrings;
		Node->GetFilterStrings(FilterStrings);
		if (FilterStrings.Contains(TEXT("Required Distance")) || Node->GetNodeName() == FName(TEXT("RequiredDistance")))
		{
			FNodeWidgets Widgets = Node->CreateNodeWidgets();
			FoundOverrideCheckbox = FindMeshUXFirstCheckBoxInWidget(Widgets.NameWidget);
			break;
		}
	}

	if (!TestTrue(TEXT("Found RequiredDistance override checkbox on Layer.ParameterOverrides"), FoundOverrideCheckbox.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("Per-layer override checkbox is enabled (not locked by bRequired)"), FoundOverrideCheckbox->IsEnabled());
	TestFalse(TEXT("Per-layer override checkbox starts unchecked when Layer has no override"), FoundOverrideCheckbox->IsChecked());

	return true;
}

// ============================================================================
// 5. Poisoned empty EditorPreview fallback & self-heal, camera-focus progressive
//    tile streaming, zero-rebuild AddLayer fast path, and Drawing Type in Details.
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraMeshPoisonedSavedPreviewAndStreamingTest,
	"ComposableCameraSystem.Editor.MeshCamera.PoisonedEmptySavedPreviewFallbackAndProgressiveStreaming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshPoisonedSavedPreviewAndStreamingTest::RunTest(const FString& /*Parameters*/)
{
	UWorld* World = UWorld::CreateWorld(EWorldType::Editor, false);
	if (!TestNotNull(TEXT("Transient editor world created"), World))
	{
		return false;
	}
	ON_SCOPE_EXIT
	{
		World->DestroyWorld(false);
	};

	AComposableCameraMeshSurfaceStorageActor* Actor = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	if (!TestNotNull(TEXT("StorageActor spawned"), Actor))
	{
		return false;
	}

	TArray<FComposableCameraMeshLayerDefinition> Layers;
	FComposableCameraMeshLayerDefinition& Layer = Layers.AddDefaulted_GetRef();
	Layer.LayerId = FGuid::NewGuid();
	Layer.Name = TEXT("Layer_Main");
	Layer.bEnabled = true;

	FComposableCameraMeshSurfaceAuthoringData Authoring;
	FComposableCameraMeshAuthoredShape& Shape = Authoring.Shapes.AddDefaulted_GetRef();
	Shape.ShapeId = FGuid::NewGuid();
	Shape.LayerId = Layer.LayerId;
	Shape.Type = EComposableCameraMeshShapeType::Rectangle;
	Shape.ControlPoints = { FVector2D(0.0, 0.0), FVector2D(200.0, 200.0) };
	AddMeshUXFlatFloorTriangle(Authoring, Layer.LayerId, 0.0f, FVector2D(-3000.0, 0.0));
	AddMeshUXFlatFloorTriangle(Authoring, Layer.LayerId, 0.0f, FVector2D(0.0, 0.0), Shape.ShapeId);
	AddMeshUXFlatFloorTriangle(Authoring, Layer.LayerId, 0.0f, FVector2D(3000.0, 0.0));

	Actor->SetAuthoringData(Layers, Authoring);
	if (!TestFalse(TEXT("Cooked RuntimeData contains painted floor triangles"), Actor->GetRuntimeData().Indices.IsEmpty()))
	{
		return false;
	}

	// Inject the exact poisoned saved preview signature observed in DefaultLevel.umap:
	// Version = 1, CellSize = 10.0, Bounds = invalid, Cells = [].
	FComposableCameraMeshSurfaceEditorPreview Poisoned;
	Poisoned.Version = 1;
	Poisoned.CellSize = 10.0;
	Poisoned.Bounds = FBox2D(ForceInit);
	Actor->SetEditorPreview(MoveTemp(Poisoned));
	TestTrue(TEXT("Poisoned EditorPreview has Version=1 with zero cells"),
		Actor->GetEditorPreview().Version == 1 && Actor->GetEditorPreview().Cells.IsEmpty());

	// 1. Standalone / Show preview builder must reject empty SavedPreview when RuntimeData has enabled triangles.
	{
		UE::ComposableCamera::MeshEditor::FPreviewGeometryBuild ShowBuild;
		ShowBuild.Begin(
			Actor->GetRuntimeData(),
			Actor->GetLayers(),
			/*bEditorChunks=*/false,
			/*bStreamTiles=*/false,
			FVector::ZeroVector,
			&Actor->GetEditorPreview());
		UE::ComposableCamera::MeshEditor::FPreviewGeometryBuildResult ShowResult;
		const double Deadline = FPlatformTime::Seconds() + 5.0;
		bool bCompleted = false;
		while (FPlatformTime::Seconds() < Deadline)
		{
			if (ShowBuild.TakeResult(ShowResult) && ShowResult.bComplete)
			{
				bCompleted = true;
				break;
			}
			FPlatformProcess::SleepNoStats(0.001f);
		}
		TestTrue(TEXT("Show preview falls back to RuntimeData instead of trusting poisoned empty SavedPreview"),
			bCompleted && ShowResult.ExpectedTriangles > 0 && !ShowResult.LocalMeshes.IsEmpty());
	}

	// 2. Camera-focus progressive streaming emits nearest tile around LocalFocus first rather than waiting for whole level.
	{
		UE::ComposableCamera::MeshEditor::FMeshLayerDocumentBuild StreamBuild;
		const FGuid StreamRev = FGuid::NewGuid();
		const FVector2D CameraFocus(3050.0, 50.0);
		StreamBuild.StartResident(Authoring, Layers, StreamRev, &Actor->GetEditorPreview(), nullptr, true, CameraFocus, /*bStreamTiles=*/true);
		TestTrue(TEXT("StartResident enters streaming mode"), StreamBuild.IsResident() && StreamBuild.IsStreaming());

		UE::ComposableCamera::MeshEditor::FPreparedEditPreview FirstBatch;
		TArray<FIntPoint> StreamedTileOrder;
		UE::ComposableCamera::MeshEditor::FDocumentPreviewResult StreamResult;
		int32 StreamBatches = 0;
		const double StreamDeadline = FPlatformTime::Seconds() + 5.0;
		bool bStreamFinished = false;
		while (FPlatformTime::Seconds() < StreamDeadline)
		{
			UE::ComposableCamera::MeshEditor::FPreparedEditPreview Batch;
			while (StreamBuild.TakeTile(StreamRev, Batch))
			{
				if (StreamBatches == 0) { FirstBatch = Batch; }
				for (const auto& Tile : Batch.Tiles) { StreamedTileOrder.AddUnique(Tile.Tile); }
				++StreamBatches;
			}
			if (StreamBuild.Take(StreamRev, StreamResult))
			{
				bStreamFinished = true;
				break;
			}
			FPlatformProcess::SleepNoStats(0.001f);
		}
		TestTrue(TEXT("Progressive tile stream completes across multiple batches"), bStreamFinished && StreamBatches >= 3 && StreamedTileOrder.Num() >= 3);
		if (!FirstBatch.Tiles.IsEmpty() && FirstBatch.CellSize > 0.0)
		{
			const double TileSize = FirstBatch.CellSize * UE::ComposableCamera::MeshEditor::EditPreviewTileCells;
			const FVector2D FirstCenter = FVector2D(FirstBatch.Tiles[0].Tile.X + 0.5, FirstBatch.Tiles[0].Tile.Y + 0.5) * TileSize;
			const FVector2D LastCenter = FVector2D(StreamedTileOrder.Last().X + 0.5, StreamedTileOrder.Last().Y + 0.5) * TileSize;
			TestTrue(TEXT("Tile nearest camera focus streams before distant tiles"),
				FVector2D::DistSquared(FirstCenter, CameraFocus) < FVector2D::DistSquared(LastCenter, CameraFocus));
		}
	}

	// 3. Edit Mode open rebuilds shape overlays immediately, reconstructs coverage, self-heals on Apply,
	//    and AddLayer retains existing coverage without triggering a full-document rebuild!
	FMeshUXTestModeTools ModeTools(*World);
	FTestableMeshLayerEdMode Mode;
	Mode.Owner = &ModeTools;
	Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
	TestFalse(TEXT("Occluded wireframe assist defaults to false"), Mode.Settings->bShowOccludedWireframe);
	Mode.Settings->OnLayerDataChanged.BindRaw(&Mode, &FComposableCameraMeshLayerEdMode::MarkLayerDataDirty);
	if (!TestTrue(TEXT("InitializeWorkingDocument succeeds on level with poisoned EditorPreview"), Mode.InitializeWorkingDocument()))
	{
		return false;
	}
	TestEqual(TEXT("Shape outlines are populated immediately on InitializeWorkingDocument"), Mode.ShapeOverlays.Num(), 1);

	Mode.AdvanceDocumentPreview(FVector2D::ZeroVector, /*bWait=*/true);
	TestTrue(TEXT("Edit Mode reconstructs non-empty coverage patches despite poisoned Version=1 empty cache"),
		UE::ComposableCamera::MeshEditor::HasVisualizationPatches(Mode.GetVisualization()));
	TestTrue(TEXT("EditPreview GPU tile components are ready for TargetLevel"),
		Mode.EditPreview->IsReadyFor(World->PersistentLevel));

	// Adding a brand-new empty Layer must NOT invalidate bVisualizationDirty or launch a background full rebuild!
	const int32 AddedIdx = Mode.Settings->AddLayer();
	TestEqual(TEXT("AddLayer appends second Layer"), AddedIdx, 1);
	TestTrue(TEXT("AddLayer retains resolved coverage in O(1) without full-level rebuild"),
		!Mode.bVisualizationDirty && !Mode.DocumentBuild->HasPending()
		&& UE::ComposableCamera::MeshEditor::HasVisualizationPatches(Mode.GetVisualization()));

	// Simulate an empty in-memory visualization cache while WorkingData still owns enabled triangles,
	// confirming ApplyWorkingDataToLevel never re-serializes an empty Version=1 cache over non-empty source.
	Mode.RetireEditingCheckpoint();
	Mode.Visualization.Reset();
	Mode.bVisualizationDirty = false;
	TestTrue(TEXT("ApplyWorkingDataToLevel succeeds"), Mode.ApplyWorkingDataToLevel());
	TestTrue(TEXT("ApplyWorkingDataToLevel self-heals StorageActor EditorPreview to non-empty cells"),
		Actor->GetEditorPreview().Version == 1 && !Actor->GetEditorPreview().Cells.IsEmpty());

	// 4. Toolkit places Drawing Type inside Draw Options Details rather than a dedicated sub-bar.
	const TSharedRef<FComposableCameraMeshLayerModeToolkit> Toolkit = MakeShared<FComposableCameraMeshLayerModeToolkit>(&Mode);
	Toolkit->InitializeDetailsViewsForTesting();
	const TSharedRef<SWidget> ToolPanel = Toolkit->BuildToolPanelForTesting();
	const TSharedRef<SBox> HostBox = SNew(SBox).WidthOverride(300.0f)[ToolPanel];
	HostBox->Invalidate(EInvalidateWidgetReason::Prepass);
	HostBox->SlatePrepass(1.0f);
	{
		const FGeometry Geo = FGeometry::MakeRoot(FVector2D(400.0f, 800.0f), FSlateLayoutTransform());
		TFunction<void(const TSharedRef<SWidget>&)> TickRec;
		TickRec = [&](const TSharedRef<SWidget>& W)
		{
			W->Tick(Geo, 0.0, 0.016f);
			FChildren* Kids = W->GetChildren();
			for (int32 Idx = 0; Kids && Idx < Kids->Num(); ++Idx)
			{
				TickRec(Kids->GetChildAt(Idx));
			}
		};
		TickRec(Toolkit->GetToolDetailsViewForTesting().ToSharedRef());
		HostBox->SlatePrepass(1.0f);
	}

	FChildren* PanelSlots = ToolPanel->GetChildren();
	TestTrue(TEXT("BuildToolPanel has 4 slots with no separate Draw sub-bar"), PanelSlots && PanelSlots->Num() == 4);

	bool bFoundDrawingTypeLabel = false;
	bool bFoundDrawingTypeCombo = false;
	TFunction<void(const TSharedRef<SWidget>&)> InspectDetails;
	InspectDetails = [&](const TSharedRef<SWidget>& Widget)
	{
		if (Widget->GetType() == FName(TEXT("STextBlock")))
		{
			if (StaticCastSharedRef<STextBlock>(Widget)->GetText().ToString() == TEXT("Drawing Type"))
			{
				bFoundDrawingTypeLabel = true;
			}
		}
		if (Widget->GetType() == FName(TEXT("SComboButton")))
		{
			bFoundDrawingTypeCombo = true;
		}
		FChildren* Kids = Widget->GetChildren();
		for (int32 Idx = 0; Kids && Idx < Kids->Num(); ++Idx)
		{
			InspectDetails(Kids->GetChildAt(Idx));
		}
	};
	InspectDetails(Toolkit->GetToolDetailsViewForTesting().ToSharedRef());
	TestTrue(TEXT("Draw Options Details exposes Drawing Type dropdown parameter row"), bFoundDrawingTypeLabel && bFoundDrawingTypeCombo);

	Mode.Settings->OnLayerDataChanged.Unbind();
	Mode.CancelDocumentBuild();
	Mode.EditPreview->Reset();
	Mode.Owner = nullptr;
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
