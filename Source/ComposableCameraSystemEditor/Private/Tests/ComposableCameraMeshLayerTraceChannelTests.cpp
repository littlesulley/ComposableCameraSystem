// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "MeshCamera/ComposableCameraMeshLayerEdMode.h"
#include "MeshCamera/ComposableCameraMeshLayerToolSettings.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Actions/ComposableCameraActionBase.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraActionTypeAsset.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "CollisionQueryParams.h"
#include "Components/StaticMeshComponent.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Engine/StaticMesh.h"
#include "Engine/Engine.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "GameFramework/PlayerController.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Serialization/ObjectAndNameAsStringProxyArchive.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	class FMeshLayerTraceModeTools : public FEditorModeTools
	{
	public:
		explicit FMeshLayerTraceModeTools(UWorld& World) : FixtureWorld(&World) {}
		virtual UWorld* GetWorld() const override { return FixtureWorld.Get(); }
	private:
		TWeakObjectPtr<UWorld> FixtureWorld;
	};

	struct FMeshLayerGroundTestWorld
	{
		TObjectPtr<UWorld> World = UWorld::CreateWorld(EWorldType::Game, false);
		FMeshLayerGroundTestWorld()
		{
			if (!World) { return; }
			GEngine->CreateNewWorldContext(EWorldType::Game).SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL()); World->BeginPlay();
		}
		~FMeshLayerGroundTestWorld()
		{
			if (!World) { return; }
			GEngine->DestroyWorldContext(World); World->DestroyWorld(false);
		}
	};

	bool AddMeshLayerStairFloors(UWorld& World, UStaticMesh& Cube)
	{
		const double Boundaries[] = {-150.0, -20.0, 20.0, 150.0};
		for (int32 Step = 0; Step < 3; ++Step)
		{
			AActor* Actor = World.SpawnActor<AActor>();
			if (!Actor) { return false; }
			auto* Mesh = NewObject<UStaticMeshComponent>(Actor);
			Actor->AddInstanceComponent(Mesh); Actor->SetRootComponent(Mesh);
			Mesh->SetMobility(EComponentMobility::Movable); Mesh->SetStaticMesh(&Cube);
			// Extend lower treads slightly beneath upper risers so float32 Cube scale truncation
			// (-85 + 50 * float(1.3) vs 0 - 50 * float(0.4)) cannot open a 2e-6 cm void crack at X = +/-20.
			const double Start = Boundaries[Step];
			const double End = Boundaries[Step + 1] + (Step < 2 ? 1.0 : 0.0);
			Mesh->SetRelativeScale3D(FVector((End - Start) / 100.0, 3.0, 0.1));
			Actor->SetActorLocation(FVector((End + Start) * 0.5, 0, Step * 20.0 - 5.0));
			Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly); Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
			Mesh->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block);
			Mesh->SetCollisionResponseToChannel(ECC_Pawn, ECR_Block); Mesh->RegisterComponent();
		}
		return true;
	}

	// Write tagged data without the new field, reproducing an older Layer record.
	class FMeshLayerLegacyChannelWriter : public FObjectAndNameAsStringProxyArchive
	{
	public:
		explicit FMeshLayerLegacyChannelWriter(FArchive& Archive) : FObjectAndNameAsStringProxyArchive(Archive, false) {}
		virtual bool ShouldSkipProperty(const FProperty* Property) const override
		{
			return Property->GetFName() == GET_MEMBER_NAME_CHECKED(FComposableCameraMeshLayerDefinition, TraceChannel)
				|| FObjectAndNameAsStringProxyArchive::ShouldSkipProperty(Property);
		}
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraMeshLayerTraceChannelTest,
	"ComposableCameraSystem.Editor.MeshCamera.LayerTraceChannel",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshLayerTraceChannelTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor is available"), GEditor)) { return false; }
	UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false);
	if (!TestNotNull(TEXT("Isolated trace World exists"), World)) { return false; }
	const bool bResult = [this, World]()
	{
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!TestNotNull(TEXT("StaticMesh floor fixture loads"), Cube)) { return false; }
		auto AddFloor = [World, Cube](double Height, bool bCustomSurface)
		{
			AActor* Actor = World->SpawnActor<AActor>();
			if (!Actor) { return static_cast<UStaticMeshComponent*>(nullptr); }
			auto* Mesh = NewObject<UStaticMeshComponent>(Actor);
			Actor->AddInstanceComponent(Mesh);
			Actor->SetRootComponent(Mesh);
			Mesh->SetMobility(EComponentMobility::Movable);
			Mesh->SetStaticMesh(Cube);
			Mesh->SetRelativeScale3D(FVector(4, 4, 0.1));
			Actor->SetActorLocation(FVector(0, 0, Height - Cube->GetBoundingBox().Max.Z * 0.1));
			Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
			Mesh->SetCollisionObjectType(ECC_WorldStatic);
			Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
			Mesh->SetCollisionResponseToChannel(ECC_Visibility, bCustomSurface ? ECR_Ignore : ECR_Block);
			Mesh->SetCollisionResponseToChannel(ECC_Camera, bCustomSurface ? ECR_Block : ECR_Ignore);
			Mesh->SetCollisionResponseToChannel(ECC_GameTraceChannel1, bCustomSurface ? ECR_Block : ECR_Ignore);
			Mesh->RegisterComponent();
			return Mesh;
		};
		const auto* Lower = AddFloor(-20.0, false);
		const auto* Upper = AddFloor(0.0, true);
		if (!TestNotNull(TEXT("Visibility floor exists"), Lower)
			|| !TestNotNull(TEXT("Visibility-ignoring custom floor exists"), Upper)) { return false; }
		FMeshLayerTraceModeTools Owner(*World);
		FComposableCameraMeshLayerEdMode Mode;
		Mode.Owner = &Owner;
		Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
		Mode.SelectionEditor = NewObject<UComposableCameraMeshLayerSelection>();
		Mode.Settings->Layers.SetNum(2);
		Mode.Settings->NormalizeLayers();
		const FGuid FirstId = Mode.Settings->Layers[0].LayerId;
		const FGuid SecondId = Mode.Settings->Layers[1].LayerId;
		TestEqual(TEXT("New and legacy Layers default to Visibility"), Mode.Settings->Layers[0].TraceChannel.GetValue(), ECC_Visibility);
		Mode.Settings->Layers[1].TraceChannel = ECC_Camera;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CCSMeshLayerTraceChannelTest), true);
		const FVector Start(0, 0, 100), End(0, 0, -100);
		FHitResult Hit;
		TestTrue(TEXT("Default Layer traces through the ignored slab to the Visibility floor"),
			Mode.TraceLayerSurface(*World, FirstId, Start, End, Params, Hit) && Hit.GetComponent() == Lower);
		TestTrue(TEXT("A different Layer uses its own channel despite the first row being active"),
			Mode.TraceLayerSurface(*World, SecondId, Start, End, Params, Hit) && Hit.GetComponent() == Upper);
		TestFalse(TEXT("Unknown Layer cannot fall back to Visibility"),
			Mode.TraceLayerSurface(*World, FGuid::NewGuid(), Start, End, Params, Hit));

		Mode.Settings->BrushRadius = 30.0;
		for (ECollisionChannel Channel : {ECC_Visibility, ECC_Camera, ECC_GameTraceChannel1})
		{
			Mode.Settings->Layers[0].TraceChannel = Channel;
			Mode.Settings->WorkingData.Reset();
			if (!TestTrue(TEXT("Layer channel finds its brush center"), Mode.TraceLayerSurface(*World, FirstId, Start, End, Params, Hit))) { return false; }
			if (!TestTrue(TEXT("Real brush ring uses the same Layer channel"), Mode.AddProjectedBrushStamp(Hit, FirstId))) { return false; }
			const double ExpectedZ = Channel == ECC_Visibility ? -20.0 : 0.0;
			for (const FVector3f& Vertex : Mode.Settings->WorkingData.Vertices)
			{
				TestTrue(TEXT("Brush center and ring stay on the selected surface"), FMath::Abs(double(Vertex.Z) - ExpectedZ) < 1.e-4);
			}
		}
		Mode.Settings->Layers[0].TraceChannel = ECC_GameTraceChannel2;
		TestFalse(TEXT("An unblocked channel does not silently use Visibility"), Mode.TraceLayerSurface(*World, FirstId, Start, End, Params, Hit));
		Mode.Settings->Layers[0].TraceChannel = ECC_MAX;
		TestFalse(TEXT("Invalid serialized channels fail before issuing a physics query"), Mode.TraceLayerSurface(*World, FirstId, Start, End, Params, Hit));
		Mode.Settings->Layers[0].TraceChannel = ECC_GameTraceChannel1;
		Mode.Settings->WorkingData.Reset();
		for (EComposableCameraMeshShapeType Type : {EComposableCameraMeshShapeType::Rectangle,
			EComposableCameraMeshShapeType::Circle, EComposableCameraMeshShapeType::Polygon})
		{
			FComposableCameraMeshAuthoredShape Shape;
			Shape.ShapeId = FGuid::NewGuid(); Shape.LayerId = FirstId; Shape.Type = Type;
			Shape.ControlPoints = Type == EComposableCameraMeshShapeType::Polygon
				? TArray<FVector2D>{{-40, -40}, {40, -40}, {0, 40}}
				: Type == EComposableCameraMeshShapeType::Circle
					? TArray<FVector2D>{{0, 0}, {40, 0}} : TArray<FVector2D>{{-40, -40}, {40, 40}};
			if (!TestTrue(TEXT("Actual Shape projection accepts a custom-channel StaticMesh"), Mode.CommitEditedShape(Shape, false))) { return false; }
			for (const FVector3f& Vertex : Mode.Settings->WorkingData.Vertices)
			{
				TestTrue(TEXT("Rectangle/Circle/Polygon vertices remain on the custom floor"), FMath::Abs(double(Vertex.Z)) < 1.e-4);
			}
		}

		auto* Storage = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		if (!TestNotNull(TEXT("Saved document fixture exists"), Storage)) { return false; }
		Storage->SetAuthoringData(Mode.Settings->Layers, Mode.Settings->WorkingData);
		TestEqual(TEXT("Writing the document preserves the Layer Channel"), Storage->GetLayers()[0].TraceChannel.GetValue(), ECC_GameTraceChannel1);
		FComposableCameraMeshLayerQueryResults NativeLayers;
		TestTrue(TEXT("Custom-channel geometry remains queryable by the runtime triangle path"),
			Storage->QueryLayers(FVector(0, 0, 50), 100.0, 1.0, NativeLayers));
		Mode.Settings->Layers[0].TraceChannel = ECC_Visibility;
		Storage->SetAuthoringData(Mode.Settings->Layers, Mode.Settings->WorkingData);
		if (TestTrue(TEXT("Changing only Channel preserves baked camera coverage"),
			Storage->QueryLayers(FVector(0, 0, 50), 100.0, 1.0, NativeLayers))
			&& TestEqual(TEXT("The same Layer remains queryable"), NativeLayers.Num(), 1))
		{
			TestTrue(TEXT("Channel changes never reproject existing mesh heights"), FMath::IsNearlyZero(NativeLayers[0].SurfacePosition.Z));
		}
		Mode.Settings->Layers[0].TraceChannel = ECC_GameTraceChannel1;
		auto SavedLayer = Mode.Settings->Layers[0];
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		FObjectAndNameAsStringProxyArchive Save(Writer, false);
		FComposableCameraMeshLayerDefinition::StaticStruct()->SerializeItem(Save, &SavedLayer, nullptr);
		FMemoryReader Reader(Bytes);
		FObjectAndNameAsStringProxyArchive Load(Reader, false);
		FComposableCameraMeshLayerDefinition Reopened;
		FComposableCameraMeshLayerDefinition::StaticStruct()->SerializeItem(Load, &Reopened, nullptr);
		TestTrue(TEXT("Saved Layer retains channel and stable identity"), Reopened.TraceChannel == ECC_GameTraceChannel1 && Reopened.LayerId == FirstId);
		TArray<uint8> LegacyBytes;
		FMemoryWriter LegacyWriter(LegacyBytes);
		FMeshLayerLegacyChannelWriter LegacySave(LegacyWriter);
		FComposableCameraMeshLayerDefinition::StaticStruct()->SerializeItem(LegacySave, &SavedLayer, nullptr);
		FMemoryReader LegacyReader(LegacyBytes);
		FObjectAndNameAsStringProxyArchive LegacyLoad(LegacyReader, false);
		FComposableCameraMeshLayerDefinition LegacyLayer;
		FComposableCameraMeshLayerDefinition::StaticStruct()->SerializeItem(LegacyLoad, &LegacyLayer, nullptr);
		TestTrue(TEXT("An old record without Channel retains identity and loads as Visibility"),
			LegacyLayer.LayerId == FirstId && LegacyLayer.TraceChannel == ECC_Visibility);
		return true;
	}();
	World->DestroyWorld(false);
	return bResult;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraMeshUnevenBrushTest,
	"ComposableCameraSystem.Editor.MeshCamera.UnevenBrushProjection",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMeshUnevenBrushTest::RunTest(const FString&)
{
	if (!TestNotNull(TEXT("Editor transactions are available"), GEditor)
		|| !TestNotNull(TEXT("Engine is available"), GEngine)
		|| !TestFalse(TEXT("Projection fixture requires no unrelated transaction"), GEditor->IsTransactionActive())) { return false; }
	UWorld* World = UWorld::CreateWorld(EWorldType::EditorPreview, false);
	if (!TestNotNull(TEXT("Isolated projection World exists"), World)) { return false; }
	const bool bResult = [this, World]()
	{
		UStaticMesh* Sphere = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
		AActor* Floor = World->SpawnActor<AActor>();
		if (!TestNotNull(TEXT("Curved StaticMesh loads"), Sphere) || !TestNotNull(TEXT("Curved floor Actor exists"), Floor)) { return false; }
		const FVector Anchor(2000000, 2000000, 2000000);
		auto* Mesh = NewObject<UStaticMeshComponent>(Floor);
		Floor->AddInstanceComponent(Mesh); Floor->SetRootComponent(Mesh);
		Mesh->SetMobility(EComponentMobility::Movable); Mesh->SetStaticMesh(Sphere);
		Mesh->SetRelativeScale3D(FVector(4, 4, 1)); Floor->SetActorLocation(Anchor);
		Mesh->SetCollisionEnabled(ECollisionEnabled::QueryOnly); Mesh->SetCollisionResponseToAllChannels(ECR_Ignore);
		Mesh->SetCollisionResponseToChannel(ECC_Visibility, ECR_Block); Mesh->RegisterComponent();
		FMeshLayerTraceModeTools Owner(*World);
		FComposableCameraMeshLayerEdMode Mode;
		Mode.Owner = &Owner;
		Mode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
		Mode.Settings->Layers.SetNum(1); Mode.Settings->NormalizeLayers();
		Mode.Settings->BrushRadius = 100.0; Mode.AnchorTransform = FTransform(FQuat::Identity, Anchor, FVector(2, 3, 4));
		const FGuid LayerId = Mode.Settings->Layers[0].LayerId;
		FCollisionQueryParams Params(SCENE_QUERY_STAT(CCSMeshUnevenBrushTest), true);
		FHitResult Center;
		if (!TestTrue(TEXT("Complex trace finds curved brush center"),
			Mode.TraceLayerSurface(*World, LayerId, Anchor + FVector(0, 0, 150), Anchor, Params, Center))) { return false; }
		if (!TestTrue(TEXT("Actual Brush builds interior samples on uneven ground"), Mode.AddProjectedBrushStamp(Center, LayerId))) { return false; }
		auto* Storage = World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		if (!TestNotNull(TEXT("Saved brush document exists"), Storage)) { return false; }
		Storage->SetActorTransform(Mode.AnchorTransform); Storage->SetAuthoringData(Mode.Settings->Layers, Mode.Settings->WorkingData);
		bool bDetailed = false;
		for (const FVector3f& Vertex : Mode.Settings->WorkingData.Vertices)
		{
			const double Radius = Mode.AnchorTransform.TransformVector(FVector(Vertex.X, Vertex.Y, 0)).Size();
			bDetailed |= Radius > 1.0 && Radius < 70.0;
		}
		TestTrue(TEXT("Brush retains projected interior vertices instead of only a center/rim fan"), bDetailed);
		for (int32 X = -60; X <= 60; X += 30)
		{
			for (int32 Y = -60; Y <= 60; Y += 30)
			{
				FHitResult Ground;
				const FVector Start = Anchor + FVector(X, Y, 150);
				if (!TestTrue(TEXT("Interior physical floor trace succeeds"),
					Mode.TraceLayerSurface(*World, LayerId, Start, Anchor + FVector(X, Y, 0), Params, Ground))) { return false; }
				FComposableCameraMeshLayerQueryResults Hits;
				if (!TestTrue(TEXT("Saved brush follows actual curved ground within fitting tolerance, including far-origin precision"),
					Storage->QueryLayers(Ground.ImpactPoint + FVector(0, 0, 2), 4.0, 4.0, Hits)
					&& Hits.Num() == 1 && FMath::Abs(Hits[0].SurfacePosition.Z - Ground.ImpactPoint.Z) <= 1.1)) { return false; }
			}
		}

		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
		if (!TestNotNull(TEXT("Stair cube mesh loads"), Cube)
			|| !TestTrue(TEXT("Three separate real stair collision components exist"), AddMeshLayerStairFloors(*World, *Cube))) { return false; }
		FComposableCameraMeshLayerEdMode StairMode; StairMode.Owner = &Owner; StairMode.TargetLevel = World->PersistentLevel;
		StairMode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
		StairMode.Settings->Layers.AddDefaulted(); StairMode.Settings->NormalizeLayers();
		StairMode.Settings->BrushRadius = 90; StairMode.Settings->ProjectionDistance = 100;
		StairMode.Settings->TouchDocument(); StairMode.SavedRevision = StairMode.Settings->DocumentRevision;
		StairMode.bVisualizationDirty = false; // This fixture tests durable source, not editor publication.
		const FGuid StairLayer = StairMode.Settings->GetActiveLayerId();
		if (!TestTrue(TEXT("Budgeted Brush center hits the middle tread"), StairMode.TraceLayerSurface(*World, StairLayer,
			FVector(0, 0, 100), FVector(0, 0, -100), Params, StairMode.HoverHit))) { return false; }
		StairMode.bHasHoverHit = true; StairMode.BeginStroke(); StairMode.QueuePaintAtHover(nullptr);
		if (!TestTrue(TEXT("Main Brush input queues its stamp without writing source"), StairMode.QueuedStamps.Num() == 1
			&& StairMode.Settings->WorkingData.Indices.IsEmpty())) { StairMode.FinishStroke(true); return false; }
		StairMode.InputKey(nullptr, nullptr, EKeys::LeftMouseButton, IE_Released);
		int32 ProjectionSteps = 0;
		while (StairMode.bPainting && ProjectionSteps++ < 30000) { StairMode.AdvancePainting(1, 0.0, false); }
		if (!TestFalse(TEXT("One-query Brush slices complete the released stair stroke"), StairMode.bPainting))
		{ StairMode.FinishStroke(true); return false; }
		TestTrue(TEXT("Stair projection really resumed across multiple slices"), ProjectionSteps > 1);
		TestFalse(TEXT("Completed stair stroke closes its transaction"), GEditor->IsTransactionActive());
		const auto& StairSource = StairMode.Settings->WorkingData;
		if (!TestTrue(TEXT("Budgeted Brush commits bounded, consistent stair source"), StairSource.IsConsistent()
			&& !StairSource.Indices.IsEmpty() && StairSource.Indices.Num() / 3 <= 4096)) { return false; }
		bool bNoRiserBridges = true;
		for (int32 Index = 0; Index < StairSource.Indices.Num(); Index += 3)
		{
			const double A = StairSource.Vertices[StairSource.Indices[Index]].Z;
			const double B = StairSource.Vertices[StairSource.Indices[Index + 1]].Z;
			const double C = StairSource.Vertices[StairSource.Indices[Index + 2]].Z;
			bNoRiserBridges &= FMath::Max3(A, B, C) - FMath::Min3(A, B, C) < 0.1;
		}
		TestTrue(TEXT("Projected source contains tread polygons rather than ramps across risers"), bNoRiserBridges);
		{
			// The last tread ends at X=150. A radius-30 stamp centered at X=140
			// has both supported samples and real misses, independently of the step seam repair.
			FComposableCameraMeshLayerEdMode PartialMode; PartialMode.Owner = &Owner; PartialMode.TargetLevel = World->PersistentLevel;
			PartialMode.Settings = NewObject<UComposableCameraMeshLayerToolSettings>(GetTransientPackage(), NAME_None, RF_Transactional);
			PartialMode.Settings->Layers.AddDefaulted(); PartialMode.Settings->NormalizeLayers();
			PartialMode.Settings->BrushRadius = 30; PartialMode.Settings->ProjectionDistance = 100;
			PartialMode.Settings->TouchDocument(); PartialMode.SavedRevision = PartialMode.Settings->DocumentRevision;
			PartialMode.bVisualizationDirty = false;
			const FGuid PartialLayer = PartialMode.Settings->GetActiveLayerId();
			if (!TestTrue(TEXT("Partial Brush center lies on the last real tread"), PartialMode.TraceLayerSurface(*World, PartialLayer,
				FVector(140, 0, 100), FVector(140, 0, -100), Params, PartialMode.HoverHit)
				&& FMath::IsNearlyEqual(PartialMode.HoverHit.ImpactPoint.Z, 40.0, 0.01))) { return false; }
			FHitResult Missing;
			if (!TestFalse(TEXT("Outer portion of the partial Brush has no floor"), PartialMode.TraceLayerSurface(*World, PartialLayer,
				FVector(160, 0, 100), FVector(160, 0, -100), Params, Missing))) { return false; }
			PartialMode.bHasHoverHit = true; PartialMode.BeginStroke(); PartialMode.QueuePaintAtHover(nullptr);
			if (!TestEqual(TEXT("Partial Brush queues through the normal input path"), PartialMode.QueuedStamps.Num(), 1))
			{ PartialMode.FinishStroke(true); return false; }
			PartialMode.InputKey(nullptr, nullptr, EKeys::LeftMouseButton, IE_Released);
			for (int32 Slice = 0; Slice < 30000 && PartialMode.bPainting; ++Slice) { PartialMode.AdvancePainting(1, 0.0, false); }
			if (!TestFalse(TEXT("Partial Brush finishes its released transaction"), PartialMode.bPainting))
			{ PartialMode.FinishStroke(true); return false; }
			if (!TestFalse(TEXT("Partial Brush leaves no active editor transaction"), GEditor->IsTransactionActive()))
			{ PartialMode.FinishStroke(true); return false; }
			TestTrue(TEXT("Budgeted partial Brush retains its supported geometry"), PartialMode.Settings->WorkingData.IsConsistent()
				&& !PartialMode.Settings->WorkingData.Indices.IsEmpty());
			TestFalse(TEXT("Budgeted partial Brush preserves a visible partial-surface warning"), PartialMode.ShapeFeedback.IsEmpty());
			FComposableCameraMeshLayerEdMode LegacyPartial; LegacyPartial.Owner = &Owner;
			LegacyPartial.Settings = NewObject<UComposableCameraMeshLayerToolSettings>();
			LegacyPartial.Settings->Layers = PartialMode.Settings->Layers;
			LegacyPartial.Settings->BrushRadius = 30; LegacyPartial.Settings->ProjectionDistance = 100;
			TestTrue(TEXT("Synchronous partial Brush also retains supported geometry"), LegacyPartial.AddProjectedBrushStamp(PartialMode.HoverHit, PartialLayer)
				&& LegacyPartial.Settings->WorkingData.IsConsistent() && !LegacyPartial.Settings->WorkingData.Indices.IsEmpty());
			TestFalse(TEXT("Synchronous partial Brush preserves the same warning contract"), LegacyPartial.ShapeFeedback.IsEmpty());
			LegacyPartial.Owner = PartialMode.Owner = nullptr;
		}

		TGuardValue<TArray<FName>> Contexts(GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
			TArray<FName>{TEXT("MeshStairTest")});
		FMeshLayerGroundTestWorld Runtime;
		if (!TestNotNull(TEXT("Runtime ground fixture exists"), Runtime.World.Get())
			|| !TestTrue(TEXT("Runtime stair collision matches authored treads"), AddMeshLayerStairFloors(*Runtime.World, *Cube))) { return false; }
		auto* Subsystem = Runtime.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
		auto* PC = Runtime.World->SpawnActor<APlayerController>();
		auto* PCM = Runtime.World->SpawnActor<AComposableCameraPlayerCameraManager>();
		auto* RuntimeStorage = Runtime.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
		if (!TestTrue(TEXT("Runtime membership owners exist"), Subsystem && PC && PCM && RuntimeStorage)) { return false; }
		if (!PC->HasActorBegunPlay()) { PC->DispatchBeginPlay(); }
		if (!PCM->HasActorBegunPlay()) { PCM->DispatchBeginPlay(); }
		PC->PlayerCameraManager = PCM;
		PCM->InitializeFor(PC);
		ON_SCOPE_EXIT { if (IsValid(PC)) { PC->PlayerCameraManager = nullptr; } };
		if (!TestNotNull(TEXT("Stair Profile has a live camera owner"), PCM->ActivateNewCamera(AComposableCameraCameraBase::StaticClass(),
			static_cast<UComposableCameraTransitionDataAsset*>(nullptr), FComposableCameraActivateParams{},
			FOnCameraFinishConstructed{}, TEXT("MeshStairTest")))) { return false; }
		auto* Profile = NewObject<UComposableCameraMeshProfile>(); Profile->Type = EComposableCameraMeshProfileType::Action;
		auto* ActionAsset = NewObject<UComposableCameraActionTypeAsset>();
		ActionAsset->ActionTemplate = NewObject<UComposableCameraActionBase>(ActionAsset);
		ActionAsset->ActionTemplate->ExpirationType = static_cast<uint8>(EComposableCameraActionExpirationType::Manual);
		Profile->Action.ActionAsset = ActionAsset;
		auto RuntimeLayers = StairMode.Settings->Layers; RuntimeLayers[0].Profile = Profile;
		RuntimeStorage->SetAuthoringData(RuntimeLayers, StairSource); Subsystem->RegisterStorageActor(RuntimeStorage);
		FComposableCameraMeshGroundQueryParams GroundParams; GroundParams.SurfaceTolerance = 5.0;
		const TArray<double> PathX{-60, -40, -20.5, -20.25, -20.1, -19.9, -19.75, -19.5,
			0, 19.5, 19.75, 19.9, 20.1, 20.25, 20.5, 40, 60};
		UComposableCameraActionBase* FirstAction = nullptr;
		for (double Y : {0.0, 7.0})
		{
			for (int32 Direction = 0; Direction < 2; ++Direction)
			{
				for (int32 Sample = 0; Sample < PathX.Num(); ++Sample)
				{
					const double X = PathX[Direction == 0 ? Sample : PathX.Num() - 1 - Sample];
					FHitResult Ground;
					if (!TestTrue(TEXT("Business ground trace finds each physical tread beside the risers"), Runtime.World->LineTraceSingleByChannel(
						Ground, FVector(X, Y, 100), FVector(X, Y, -100), ECC_Pawn,
						FCollisionQueryParams(SCENE_QUERY_STAT(CCSMeshStairGroundTest), false)))) { return false; }
					FComposableCameraMeshLayerQueryResult Match;
					if (!TestTrue(FString::Printf(TEXT("Saved budgeted Brush matches physical stair ground at X=%.2f Y=%.2f"), X, Y),
						Subsystem->QueryMeshLayer(Ground, GroundParams, Match) && Match.LayerId == StairLayer
						&& Match.Profile == Profile && Match.VerticalDistance <= 1.1)) { return false; }
					if (!TestTrue(TEXT("Strict ground updates remain inside one painted Layer across the stairs"),
						Subsystem->UpdateMeshLayers(PC, Ground, GroundParams))
						|| !TestEqual(TEXT("Stair membership owns exactly one Profile Action"), PCM->GetCameraActions().Num(), 1)) { return false; }
					if (!FirstAction) { FirstAction = *PCM->GetCameraActions().CreateConstIterator(); }
					TestTrue(TEXT("Walking up and down preserves the exact Profile Action instance"), PCM->GetCameraActions().Contains(FirstAction));
				}
			}
		}
		TestFalse(TEXT("Missing business ground still exits instead of retaining the stair Profile"),
			Subsystem->UpdateMeshLayers(PC, FHitResult(), GroundParams));
		TestEqual(TEXT("Ground loss releases the stair Profile Action"), PCM->GetCameraActions().Num(), 0);
		StairMode.Owner = nullptr;
		return true;
	}();
	World->DestroyWorld(false);
	return bResult;
}

#endif
