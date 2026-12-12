// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"

#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"

namespace
{
	struct FQuantizedCorner64
	{
		int64 X = 0;
		int64 Y = 0;
		int64 Z = 0;

		bool operator==(const FQuantizedCorner64& Other) const
		{
			return X == Other.X && Y == Other.Y && Z == Other.Z;
		}
	};

	struct FQuantizedTriKey
	{
		int32 LayerIndex = 0;
		FQuantizedCorner64 C0;
		FQuantizedCorner64 C1;
		FQuantizedCorner64 C2;

		bool operator==(const FQuantizedTriKey& Other) const
		{
			return LayerIndex == Other.LayerIndex && C0 == Other.C0 && C1 == Other.C1 && C2 == Other.C2;
		}
	};

	uint32 GetTypeHash(const FQuantizedTriKey& Key)
	{
		auto HashCorner = [](const FQuantizedCorner64& V) -> uint32
		{
			return HashCombineFast(HashCombineFast(::GetTypeHash(V.X), ::GetTypeHash(V.Y)), ::GetTypeHash(V.Z));
		};
		uint32 H = ::GetTypeHash(Key.LayerIndex);
		H = HashCombineFast(H, HashCorner(Key.C0));
		H = HashCombineFast(H, HashCorner(Key.C1));
		return HashCombineFast(H, HashCorner(Key.C2));
	}
}

AComposableCameraMeshSurfaceStorageActor::AComposableCameraMeshSurfaceStorageActor()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = false;
	SetActorHiddenInGame(true);
	SetCanBeDamaged(false);
#if WITH_EDITORONLY_DATA
	bIsSpatiallyLoaded = false;
#endif

	USceneComponent* SceneRoot = CreateDefaultSubobject<USceneComponent>(TEXT("MeshSurfaceRoot"));
	SetRootComponent(SceneRoot);
}

void AComposableCameraMeshSurfaceStorageActor::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITORONLY_DATA
	bIsSpatiallyLoaded = false;
#endif
	RuntimeData.RebuildSpatialIndex();
}

void AComposableCameraMeshSurfaceStorageActor::RebuildQueryResources(bool bRebuildSpatialIndex)
{
	if (bRebuildSpatialIndex) { RuntimeData.RebuildSpatialIndex(); }
	if (HasActorBegunPlay())
	{
		if (UWorld* World = GetWorld())
		{
			if (UComposableCameraMeshWorldSubsystem* Subsystem = World->GetSubsystem<UComposableCameraMeshWorldSubsystem>())
			{
				Subsystem->RegisterStorageActor(this);
			}
		}
	}
}

#if WITH_EDITOR
void AComposableCameraMeshSurfaceStorageActor::PostEditUndo()
{
	Super::PostEditUndo();
#if WITH_EDITORONLY_DATA
	++EditorDataRevision;
#endif
	RebuildQueryResources();
}

void AComposableCameraMeshSurfaceStorageActor::PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation)
{
	Super::PostEditUndo(TransactionAnnotation);
#if WITH_EDITORONLY_DATA
	++EditorDataRevision;
#endif
	RebuildQueryResources();
}
#endif

void AComposableCameraMeshSurfaceStorageActor::BeginPlay()
{
	Super::BeginPlay();
	if (!RuntimeData.HasSpatialIndex()) RuntimeData.RebuildSpatialIndex();

	if (UComposableCameraMeshWorldSubsystem* Subsystem =
		GetWorld()->GetSubsystem<UComposableCameraMeshWorldSubsystem>())
	{
		Subsystem->RegisterStorageActor(this);
	}
}

void AComposableCameraMeshSurfaceStorageActor::EndPlay(const EEndPlayReason::Type EndPlayReason)
{
	if (UWorld* World = GetWorld())
	{
		if (UComposableCameraMeshWorldSubsystem* Subsystem =
			World->GetSubsystem<UComposableCameraMeshWorldSubsystem>())
		{
			Subsystem->UnregisterStorageActor(this);
		}
	}

	Super::EndPlay(EndPlayReason);
}

bool AComposableCameraMeshSurfaceStorageActor::QueryLayers(
	const FVector& WorldPosition,
	double MaxWorldDistance,
	double SameSurfaceTolerance,
	FComposableCameraMeshLayerQueryResults& OutResults,
	double PreferredWorldDistance) const
{
	OutResults.Reset();
	const FTransform ActorTransform = GetActorTransform();
	if (WorldPosition.ContainsNaN()
		|| !FMath::IsFinite(MaxWorldDistance) || MaxWorldDistance < 0.0
		|| !FMath::IsFinite(SameSurfaceTolerance) || SameSurfaceTolerance < 0.0
		|| !FMath::IsFinite(PreferredWorldDistance)
		|| ActorTransform.ContainsNaN()
		|| ActorTransform.GetScale3D().GetAbsMin() <= UE_DOUBLE_SMALL_NUMBER)
	{
		return false;
	}

	const FVector LocalOrigin = ActorTransform.InverseTransformPosition(WorldPosition);
	const FVector LocalDirection = ActorTransform.InverseTransformVector(FVector::DownVector).GetSafeNormal();
	const double WorldUnitsPerLocalUnit = ActorTransform.TransformVector(LocalDirection).Length();
	if (LocalOrigin.ContainsNaN() || LocalDirection.ContainsNaN() || LocalDirection.IsNearlyZero()
		|| !FMath::IsFinite(WorldUnitsPerLocalUnit) || WorldUnitsPerLocalUnit <= UE_DOUBLE_SMALL_NUMBER)
	{
		return false;
	}

	const double LocalMaxDistance = MaxWorldDistance / WorldUnitsPerLocalUnit;
	const double LocalSameSurfaceTolerance = SameSurfaceTolerance / WorldUnitsPerLocalUnit;
	const double PreferredLocalDistance = (PreferredWorldDistance >= 0.0)
		? (PreferredWorldDistance / WorldUnitsPerLocalUnit)
		: -1.0;
	if (!FMath::IsFinite(LocalMaxDistance)
		|| !FMath::IsFinite(LocalSameSurfaceTolerance)
		|| !FMath::IsFinite(PreferredLocalDistance))
	{
		return false;
	}

	TArray<int32, TInlineAllocator<16>> LayerIndices;
	TArray<double, TInlineAllocator<16>> LayerRayDistances;
	FVector LocalSurfacePosition = FVector::ZeroVector;
	double LocalRayDistance = 0.0;
	if (!RuntimeData.QueryLocalRayLayers(
		LocalOrigin,
		LocalDirection,
		LocalMaxDistance,
		LocalSameSurfaceTolerance,
		LayerDefinitions,
		LayerIndices,
		LocalSurfacePosition,
		LocalRayDistance,
		nullptr,
		&LayerRayDistances,
		PreferredLocalDistance))
	{
		return false;
	}

	for (int32 ResultIndex = 0; ResultIndex < LayerIndices.Num(); ++ResultIndex)
	{
		const int32 LayerIndex = LayerIndices[ResultIndex];
		const FVector WorldSurfacePosition = ActorTransform.TransformPosition(
			LocalOrigin + LocalDirection * LayerRayDistances[ResultIndex]);
		const FComposableCameraMeshLayerDefinition& Layer = LayerDefinitions[LayerIndex];
		FComposableCameraMeshLayerQueryResult& Result = OutResults.AddDefaulted_GetRef();
		Result.LayerId = Layer.LayerId;
		Result.LayerName = Layer.Name;
		Result.LayerOrder = LayerIndex;
		Result.Priority = Layer.Priority;
		Result.Profile = Layer.Profile;
		Result.SurfacePosition = WorldSurfacePosition;
		Result.VerticalDistance = FVector::Distance(WorldPosition, WorldSurfacePosition);
		Result.StorageActor = const_cast<AComposableCameraMeshSurfaceStorageActor*>(this);
	}
	return !OutResults.IsEmpty();
}

#if WITH_EDITORONLY_DATA
void AComposableCameraMeshSurfaceStorageActor::SetAuthoringData(
	const TArray<FComposableCameraMeshLayerDefinition>& InLayers,
	const FComposableCameraMeshSurfaceAuthoringData& InAuthoringData)
{
	// Compare once at an explicit mutation boundary, never in Query/Tick. Shape controls/ownership do not affect BVH.
	const bool bSameGeometry = AuthoringData.Vertices == InAuthoringData.Vertices
		&& AuthoringData.Indices == InAuthoringData.Indices && AuthoringData.TriangleLayerIds == InAuthoringData.TriangleLayerIds;
	bool bSameRows = LayerDefinitions.Num() == InLayers.Num(), bSameCoveragePolicy = bSameRows;
	for (int32 Index = 0; bSameRows && Index < InLayers.Num(); ++Index)
	{
		bSameRows = LayerDefinitions[Index].LayerId == InLayers[Index].LayerId;
		bSameCoveragePolicy &= bSameRows
			&& LayerDefinitions[Index].bEnabled == InLayers[Index].bEnabled
			&& LayerDefinitions[Index].Priority == InLayers[Index].Priority;
	}
	const bool bReuseQuery = InAuthoringData.IsConsistent() && bSameGeometry && bSameRows && (RuntimeData.HasSpatialIndex()
		|| (AuthoringData.Indices.IsEmpty() && RuntimeData.Indices.IsEmpty() && RuntimeData.TriangleLayerIndices.IsEmpty()));
	LayerDefinitions = InLayers;
	if (bSameGeometry)
	{
		AuthoringData.TriangleShapeIds = InAuthoringData.TriangleShapeIds;
		AuthoringData.Shapes = InAuthoringData.Shapes;
	}
	else { AuthoringData = InAuthoringData; }
	if (bReuseQuery)
	{
		++EditorDataRevision;
		if (!bSameCoveragePolicy) { EditorPreview = FComposableCameraMeshSurfaceEditorPreview(); }
		RebuildQueryResources(false); // Retain registration semantics for editor/PIE callers.
	}
	else { RebuildRuntimeData(); }
}

void AComposableCameraMeshSurfaceStorageActor::RebuildRuntimeData()
{
	++EditorDataRevision;
	EditorPreview = FComposableCameraMeshSurfaceEditorPreview();
	RuntimeData.Reset();
	if (!AuthoringData.IsConsistent())
	{
		return;
	}

	TMap<FGuid, int32> LayerIndicesById;
	LayerIndicesById.Reserve(LayerDefinitions.Num());
	for (int32 LayerIndex = 0; LayerIndex < LayerDefinitions.Num(); ++LayerIndex)
	{
		if (LayerDefinitions[LayerIndex].LayerId.IsValid())
		{
			LayerIndicesById.Add(LayerDefinitions[LayerIndex].LayerId, LayerIndex);
		}
	}

	const int32 TriangleCount = AuthoringData.Indices.Num() / 3;
	RuntimeData.Vertices.Reserve(AuthoringData.Vertices.Num());
	RuntimeData.Indices.Reserve(AuthoringData.Indices.Num());
	RuntimeData.TriangleLayerIndices.Reserve(TriangleCount);
	TArray<int32> VertexRemap; VertexRemap.Init(INDEX_NONE, AuthoringData.Vertices.Num());

	auto QuantizeCorner = [](const FVector3f& V) -> FQuantizedCorner64
	{
		// 0.01 cm (0.1 mm) grid in int64 avoids int32 overflow on large worlds while keeping fan slivers distinct.
		return FQuantizedCorner64{
			FMath::RoundToInt64(static_cast<double>(V.X) * 100.0),
			FMath::RoundToInt64(static_cast<double>(V.Y) * 100.0),
			FMath::RoundToInt64(static_cast<double>(V.Z) * 100.0)
		};
	};
	auto LessCorner = [](const FQuantizedCorner64& A, const FQuantizedCorner64& B) -> bool
	{
		if (A.X != B.X) return A.X < B.X;
		if (A.Y != B.Y) return A.Y < B.Y;
		return A.Z < B.Z;
	};
	TSet<FQuantizedTriKey> SeenLayerTriangles;
	SeenLayerTriangles.Reserve(TriangleCount);

	for (int32 TriangleIndex = 0; TriangleIndex < TriangleCount; ++TriangleIndex)
	{
		const int32* LayerIndex = LayerIndicesById.Find(AuthoringData.TriangleLayerIds[TriangleIndex]);
		if (!LayerIndex)
		{
			continue;
		}

		const int32 SourceOffset = TriangleIndex * 3;
		const int32 SourceIndex0 = AuthoringData.Indices[SourceOffset];
		const int32 SourceIndex1 = AuthoringData.Indices[SourceOffset + 1];
		const int32 SourceIndex2 = AuthoringData.Indices[SourceOffset + 2];
		if (!AuthoringData.Vertices.IsValidIndex(SourceIndex0)
			|| !AuthoringData.Vertices.IsValidIndex(SourceIndex1)
			|| !AuthoringData.Vertices.IsValidIndex(SourceIndex2))
		{
			continue;
		}

		const FVector3f& V0 = AuthoringData.Vertices[SourceIndex0];
		const FVector3f& V1 = AuthoringData.Vertices[SourceIndex1];
		const FVector3f& V2 = AuthoringData.Vertices[SourceIndex2];
		// NaN/Inf corners make SizeSquared NaN/Inf, which slips past `<= 1e-6f`, poisons the BVH
		// bounds and breaks std::nth_element's strict weak ordering. Reject them explicitly.
		if (V0.ContainsNaN() || V1.ContainsNaN() || V2.ContainsNaN())
		{
			continue;
		}
		const float CrossSq = FVector3f::CrossProduct(V1 - V0, V2 - V0).SizeSquared();
		if (!FMath::IsFinite(CrossSq) || CrossSq <= 1e-6f)
		{
			continue;
		}

		// Deduplicate overlapping identical/near-identical triangles within the same Layer
		// (e.g. repeated brush strokes over the same region) while keeping AuthoringData lossless.
		// Never deduplicate ultra-thin fan slivers whose two base vertices fall into the same bucket,
		// otherwise adjacent non-overlapping slivers collapse onto the same key and open raycast seams.
		FQuantizedCorner64 Corners[3] = { QuantizeCorner(V0), QuantizeCorner(V1), QuantizeCorner(V2) };
		if (LessCorner(Corners[1], Corners[0])) { Swap(Corners[0], Corners[1]); }
		if (LessCorner(Corners[2], Corners[1])) { Swap(Corners[1], Corners[2]); }
		if (LessCorner(Corners[1], Corners[0])) { Swap(Corners[0], Corners[1]); }
		if (!(Corners[0] == Corners[1] || Corners[1] == Corners[2]))
		{
			const FQuantizedTriKey TriKey{ *LayerIndex, Corners[0], Corners[1], Corners[2] };
			bool bAlreadyInSet = false;
			SeenLayerTriangles.Add(TriKey, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				continue;
			}
		}

		// Keep source sharing. Expanding every corner tripled dense indexed meshes in saved/cooked packages.
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 SourceVertex = AuthoringData.Indices[SourceOffset + Corner];
			int32& TargetVertex = VertexRemap[SourceVertex];
			if (TargetVertex == INDEX_NONE) { TargetVertex = RuntimeData.Vertices.Add(AuthoringData.Vertices[SourceVertex]); }
			RuntimeData.Indices.Add(TargetVertex);
		}
		RuntimeData.TriangleLayerIndices.Add(*LayerIndex);

	}
	RebuildQueryResources();
}
#endif
