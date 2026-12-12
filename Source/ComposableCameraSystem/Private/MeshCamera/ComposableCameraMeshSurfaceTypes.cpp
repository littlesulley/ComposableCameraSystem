// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"

#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Serialization/CustomVersion.h"
#include <algorithm>

namespace
{
	struct FComposableCameraMeshPreviewCustomVersion
	{
		enum Type
		{
			BeforeCustomVersionWasAdded = 0,
			CompactBinaryPreview = 1,
			VersionPlusOne,
			LatestVersion = VersionPlusOne - 1
		};

		static const FGuid GUID;
	};

	const FGuid FComposableCameraMeshPreviewCustomVersion::GUID(0x7C9E2A41, 0x5B384F1D, 0x92A0C6E3, 0x18F4D57B);
	FCustomVersionRegistration GRegisterComposableCameraMeshPreviewCustomVersion(
		FComposableCameraMeshPreviewCustomVersion::GUID,
		FComposableCameraMeshPreviewCustomVersion::LatestVersion,
		TEXT("ComposableCameraMeshPreviewVer"));
	bool MeshSurfaceRayIntersectsBounds(const FVector& Origin, const FVector& Direction,
		const FBox& Bounds, double MaxDistance)
	{
		// The triangle predicate admits a small barycentric edge tolerance. Pad
		// bounds proportionally so acceleration cannot reject those valid hits.
		const FBox Padded = Bounds.ExpandBy(
			Bounds.GetSize().GetMax() * (2.0 * UE_DOUBLE_KINDA_SMALL_NUMBER)
			+ UE_DOUBLE_SMALL_NUMBER);
		double Near = 0.0;
		double Far = MaxDistance;
		for (int32 Axis = 0; Axis < 3; ++Axis)
		{
			if (Direction[Axis] == 0.0)
			{
				if (Origin[Axis] < Padded.Min[Axis] || Origin[Axis] > Padded.Max[Axis]) return false;
				continue;
			}
			double Entry = (Padded.Min[Axis] - Origin[Axis]) / Direction[Axis];
			double Exit = (Padded.Max[Axis] - Origin[Axis]) / Direction[Axis];
			if (Entry > Exit) Swap(Entry, Exit);
			Near = FMath::Max(Near, Entry);
			Far = FMath::Min(Far, Exit);
			if (Near > Far) return false;
		}
		return Near <= Far;
	}

	bool IntersectRayTriangle(
		const FVector& Origin,
		const FVector& Direction,
		const FVector3f& Vertex0,
		const FVector3f& Vertex1,
		const FVector3f& Vertex2,
		double& OutDistance)
	{
		const FVector A(Vertex0);
		const FVector Edge1 = FVector(Vertex1) - A;
		const FVector Edge2 = FVector(Vertex2) - A;
		const FVector P = FVector::CrossProduct(Direction, Edge2);
		const double Determinant = FVector::DotProduct(Edge1, P);
		if (FMath::Abs(Determinant) <= UE_DOUBLE_SMALL_NUMBER)
		{
			return false;
		}

		const double InverseDeterminant = 1.0 / Determinant;
		const FVector T = Origin - A;
		const double U = FVector::DotProduct(T, P) * InverseDeterminant;
		if (U < -UE_DOUBLE_KINDA_SMALL_NUMBER || U > 1.0 + UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			return false;
		}

		const FVector Q = FVector::CrossProduct(T, Edge1);
		const double V = FVector::DotProduct(Direction, Q) * InverseDeterminant;
		if (V < -UE_DOUBLE_KINDA_SMALL_NUMBER || U + V > 1.0 + UE_DOUBLE_KINDA_SMALL_NUMBER)
		{
			return false;
		}

		const double Distance = FVector::DotProduct(Edge2, Q) * InverseDeterminant;
		if (Distance < 0.0)
		{
			return false;
		}

		OutDistance = Distance;
		return true;
	}
}

void FComposableCameraMeshSurfaceRuntimeData::Reset()
{
	Vertices.Reset();
	Indices.Reset();
	TriangleLayerIndices.Reset();
	LocalBounds = FBox(ForceInit);
	SpatialNodes.Reset();
	SpatialTriangleIndices.Reset();
	IndexedVertexCount = IndexedIndexCount = IndexedLayerIndexCount = 0;
}

bool FComposableCameraMeshSurfaceRuntimeData::IsConsistent() const
{
	return Indices.Num() % 3 == 0
		&& TriangleLayerIndices.Num() == Indices.Num() / 3;
}

bool FComposableCameraMeshSurfaceRuntimeData::HasSpatialIndex() const
{
	return !SpatialNodes.IsEmpty() && IndexedVertexCount == Vertices.Num()
		&& IndexedIndexCount == Indices.Num()
		&& IndexedLayerIndexCount == TriangleLayerIndices.Num();
}

void FComposableCameraMeshSurfaceRuntimeData::RebuildSpatialIndex()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshSurface_BuildSpatialIndex);
	SpatialNodes.Reset();
	SpatialTriangleIndices.Reset();
	LocalBounds = FBox(ForceInit);
	IndexedVertexCount = IndexedIndexCount = IndexedLayerIndexCount = 0;
	if (!IsConsistent()) return;

	const int32 TriangleCount = Indices.Num() / 3;
	TArray<FBox> TriangleBounds;
	TriangleBounds.SetNum(TriangleCount);
	SpatialTriangleIndices.Reserve(TriangleCount);
	for (int32 TriangleIndex = 0; TriangleIndex < TriangleCount; ++TriangleIndex)
	{
		FBox Bounds(ForceInit);
		bool bValid = true;
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{
			const int32 VertexIndex = Indices[TriangleIndex * 3 + Corner];
			if (!Vertices.IsValidIndex(VertexIndex) || Vertices[VertexIndex].ContainsNaN()) { bValid = false; break; }
			Bounds += FVector(Vertices[VertexIndex]);
		}
		if (bValid)
		{
			TriangleBounds[TriangleIndex] = Bounds;
			SpatialTriangleIndices.Add(TriangleIndex);
			LocalBounds += Bounds;
		}
	}
	if (!SpatialTriangleIndices.IsEmpty())
	{
		const uint32 MaxLeaves = FMath::RoundUpToPowerOfTwo(
			static_cast<uint32>(FMath::DivideAndRoundUp(SpatialTriangleIndices.Num(), 8)));
		SpatialNodes.Reserve(static_cast<int32>(MaxLeaves * 2 - 1));
		BuildSpatialNode(0, SpatialTriangleIndices.Num(), TriangleBounds);
		IndexedVertexCount = Vertices.Num();
		IndexedIndexCount = Indices.Num();
		IndexedLayerIndexCount = TriangleLayerIndices.Num();
	}
}

int32 FComposableCameraMeshSurfaceRuntimeData::BuildSpatialNode(
	int32 FirstTriangle, int32 NumTriangles, TConstArrayView<FBox> TriangleBounds)
{
	const int32 NodeIndex = SpatialNodes.AddDefaulted();
	FBox Bounds(ForceInit);
	FBox Centers(ForceInit);
	for (int32 Index = FirstTriangle; Index < FirstTriangle + NumTriangles; ++Index)
	{
		const FBox& Triangle = TriangleBounds[SpatialTriangleIndices[Index]];
		Bounds += Triangle;
		Centers += Triangle.GetCenter();
	}
	SpatialNodes[NodeIndex].Bounds = Bounds;
	if (NumTriangles <= 8)
	{
		SpatialNodes[NodeIndex].FirstTriangle = FirstTriangle;
		SpatialNodes[NodeIndex].NumTriangles = NumTriangles;
	}
	else
	{
		const FVector Extent = Centers.GetSize();
		int32 Axis = Extent.Y > Extent.X ? 1 : 0;
		if (Extent.Z > Extent[Axis]) Axis = 2;
		const int32 LeftCount = NumTriangles / 2;
		int32* First = SpatialTriangleIndices.GetData() + FirstTriangle;
		// Only median partition is required. Sorting every subtree made construction O(N log squared N).
		std::nth_element(First, First + LeftCount, First + NumTriangles,
			[TriangleBounds, Axis](int32 A, int32 B)
			{
				const double CenterA = TriangleBounds[A].GetCenter()[Axis];
				const double CenterB = TriangleBounds[B].GetCenter()[Axis];
				return CenterA == CenterB ? A < B : CenterA < CenterB;
			});
		BuildSpatialNode(FirstTriangle, LeftCount, TriangleBounds);
		BuildSpatialNode(FirstTriangle + LeftCount, NumTriangles - LeftCount, TriangleBounds);
	}
	// Recursive Add can relocate the array; reacquire by index after children.
	SpatialNodes[NodeIndex].EscapeIndex = SpatialNodes.Num();
	return NodeIndex;
}

bool FComposableCameraMeshSurfaceRuntimeData::QueryLocalRayLayers(
	const FVector& LocalOrigin,
	const FVector& LocalDirection,
	double MaxDistance,
	double SameSurfaceTolerance,
	TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
	TArray<int32, TInlineAllocator<16>>& OutLayerIndices,
	FVector& OutLocalSurfacePosition,
	double& OutRayDistance,
	int32* OutTriangleTests,
	TArray<double, TInlineAllocator<16>>* OutLayerRayDistances,
	double PreferredRayDistance) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshSurface_Query);
	OutLayerIndices.Reset();
	if (OutLayerRayDistances) OutLayerRayDistances->Reset();
	if (OutTriangleTests) *OutTriangleTests = 0;
	if (!IsConsistent() || Vertices.IsEmpty() || Indices.IsEmpty()
		|| LocalOrigin.ContainsNaN()
		|| LocalDirection.ContainsNaN()
		|| !FMath::IsFinite(MaxDistance) || MaxDistance < 0.0
		|| !FMath::IsFinite(SameSurfaceTolerance) || SameSurfaceTolerance < 0.0
		|| !FMath::IsFinite(PreferredRayDistance))
	{
		return false;
	}

	const FVector Direction = LocalDirection.GetSafeNormal();
	if (Direction.ContainsNaN() || Direction.IsNearlyZero())
	{
		return false;
	}

	bool bFound = false;
	double BestDistance = MaxDistance;

	// No lazy index construction or traversal stack allocation in this hot path.
	// Standalone/legacy callers without a rebuilt index retain the linear path.
	auto VisitTriangles = [&](auto&& GetLimit, auto&& Visitor)
	{
		if (!HasSpatialIndex())
		{
			for (int32 TriangleIndex = 0; TriangleIndex < Indices.Num() / 3; ++TriangleIndex)
			{
				Visitor(TriangleIndex);
			}
			return;
		}
		int32 NodeIndex = 0;
		while (NodeIndex < SpatialNodes.Num())
		{
			const FSpatialNode& Node = SpatialNodes[NodeIndex];
			if (!MeshSurfaceRayIntersectsBounds(LocalOrigin, Direction, Node.Bounds, GetLimit()))
			{
				NodeIndex = Node.EscapeIndex;
				continue;
			}
			if (Node.NumTriangles == 0) { ++NodeIndex; continue; }
			for (int32 Index = Node.FirstTriangle; Index < Node.FirstTriangle + Node.NumTriangles; ++Index)
			{
				Visitor(SpatialTriangleIndices[Index]);
			}
			NodeIndex = Node.EscapeIndex;
		}
	};

	auto GetTriangleHit = [&](int32 TriangleIndex, double& OutDistance)
	{
		const int32 LayerIndex = TriangleLayerIndices[TriangleIndex];
		if (!Layers.IsValidIndex(LayerIndex) || !Layers[LayerIndex].bEnabled)
		{
			return false;
		}

		const int32 IndexOffset = TriangleIndex * 3;
		const int32 Index0 = Indices[IndexOffset];
		const int32 Index1 = Indices[IndexOffset + 1];
		const int32 Index2 = Indices[IndexOffset + 2];
		if (!Vertices.IsValidIndex(Index0)
			|| !Vertices.IsValidIndex(Index1)
			|| !Vertices.IsValidIndex(Index2)
			|| Vertices[Index0].ContainsNaN()
			|| Vertices[Index1].ContainsNaN()
			|| Vertices[Index2].ContainsNaN())
		{
			return false;
		}
		if (OutTriangleTests) ++*OutTriangleTests;
		return IntersectRayTriangle(
			LocalOrigin,
			Direction,
			Vertices[Index0],
			Vertices[Index1],
			Vertices[Index2],
			OutDistance) && OutDistance <= MaxDistance;
	};

	const bool bUsePreferredDistance = PreferredRayDistance >= 0.0;
	auto IsCloserToTarget = [](double Target, double Candidate, double Current) -> bool
	{
		const double CandidateDelta = FMath::Abs(Candidate - Target);
		const double CurrentDelta = FMath::Abs(Current - Target);
		return (CandidateDelta != CurrentDelta)
			? (CandidateDelta < CurrentDelta)
			: (Candidate < Current);
	};

	TArray<TPair<int32, double>, TInlineAllocator<16>> LayerHits;
	if (bUsePreferredDistance && SameSurfaceTolerance < MaxDistance)
	{
		// Two-pass stackless traversal when filtering a narrow tolerance band around PreferredRayDistance:
		// Pass 1 finds the exact global BestDistance closest to PreferredRayDistance (zero LayerHits writes).
		// Pass 2 collects each Layer's hit closest to BestDistance within [BestDistance - SameSurfaceTolerance,
		// Min(MaxDistance, BestDistance + SameSurfaceTolerance)] so a multi-elevation Layer with another hit
		// slightly closer to PreferredRayDistance cannot shadow its valid hit on BestDistance's surface.
		VisitTriangles(
			[MaxDistance]() { return MaxDistance; },
			[&](int32 TriangleIndex)
			{
				double Distance = 0.0;
				if (!GetTriangleHit(TriangleIndex, Distance))
				{
					return;
				}
				if (!bFound || IsCloserToTarget(PreferredRayDistance, Distance, BestDistance))
				{
					bFound = true;
					BestDistance = Distance;
				}
			});

		if (!bFound)
		{
			return false;
		}

		const double MinAllowedDistance = BestDistance - SameSurfaceTolerance;
		const double MaxAllowedDistance = FMath::Min(MaxDistance, BestDistance + SameSurfaceTolerance);
		VisitTriangles(
			[MaxAllowedDistance]() { return MaxAllowedDistance; },
			[&](int32 TriangleIndex)
			{
				const int32 LayerIndex = TriangleLayerIndices[TriangleIndex];
				double Distance = 0.0;
				if (!GetTriangleHit(TriangleIndex, Distance))
				{
					return;
				}
				if (Distance < MinAllowedDistance || Distance > MaxAllowedDistance
					|| FMath::Abs(Distance - BestDistance) > SameSurfaceTolerance)
				{
					return;
				}
				if (auto* Hit = LayerHits.FindByPredicate([LayerIndex](const auto& Candidate)
					{ return Candidate.Key == LayerIndex; }))
				{
					if (IsCloserToTarget(BestDistance, Distance, Hit->Value))
					{
						Hit->Value = Distance;
					}
				}
				else
				{
					LayerHits.Emplace(LayerIndex, Distance);
				}
			});
	}
	else
	{
		// Single-pass stackless fast path:
		// - When !bUsePreferredDistance: collect each Layer's nearest-to-origin hit while monotonically
		//   tightening the BVH bound to Min(MaxDistance, BestDistance + SameSurfaceTolerance).
		// - When bUsePreferredDistance && SameSurfaceTolerance >= MaxDistance: every hit in [0, MaxDistance]
		//   is guaranteed within SameSurfaceTolerance of BestDistance, so single-pass preferred selection is exact.
		auto IsCloserSinglePass = [bUsePreferredDistance, PreferredRayDistance, &IsCloserToTarget](double Candidate, double Current) -> bool
		{
			return bUsePreferredDistance
				? IsCloserToTarget(PreferredRayDistance, Candidate, Current)
				: (Candidate < Current);
		};

		VisitTriangles(
			[&]()
			{
				if (bUsePreferredDistance)
				{
					return MaxDistance;
				}
				return bFound ? FMath::Min(MaxDistance, BestDistance + SameSurfaceTolerance) : MaxDistance;
			},
			[&](int32 TriangleIndex)
			{
				const int32 LayerIndex = TriangleLayerIndices[TriangleIndex];
				double Distance = 0.0;
				if (!GetTriangleHit(TriangleIndex, Distance))
				{
					return;
				}
				if (!bFound || IsCloserSinglePass(Distance, BestDistance))
				{
					bFound = true;
					BestDistance = Distance;
				}
				if (auto* Hit = LayerHits.FindByPredicate([LayerIndex](const auto& Candidate)
					{ return Candidate.Key == LayerIndex; }))
				{
					if (IsCloserSinglePass(Distance, Hit->Value))
					{
						Hit->Value = Distance;
					}
				}
				else
				{
					LayerHits.Emplace(LayerIndex, Distance);
				}
			});

		if (!bFound)
		{
			return false;
		}

		LayerHits.RemoveAllSwap([&](const TPair<int32, double>& Hit)
		{
			return FMath::Abs(Hit.Value - BestDistance) > SameSurfaceTolerance;
		}, EAllowShrinking::No);
	}

	if (LayerHits.IsEmpty())
	{
		return false;
	}

	LayerHits.Sort([](const auto& A, const auto& B) { return A.Key < B.Key; });
	for (const auto& Hit : LayerHits)
	{
		OutLayerIndices.Add(Hit.Key);
		if (OutLayerRayDistances)
		{
			OutLayerRayDistances->Add(Hit.Value);
		}
	}

	OutRayDistance = BestDistance;
	OutLocalSurfacePosition = LocalOrigin + Direction * BestDistance;
	return true;
}

bool FComposableCameraMeshSurfaceEditorPreview::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FComposableCameraMeshPreviewCustomVersion::GUID);

	// Struct carries zero UObject references; short-circuit GC/reference collectors.
	if (Ar.IsObjectReferenceCollector() || Ar.IsModifyingWeakAndStrongReferences())
	{
		return true;
	}
	if (Ar.IsCountingMemory())
	{
		Cells.CountBytes(Ar);
		for (FComposableCameraMeshPreviewCell& Cell : Cells)
		{
			Cell.Patches.CountBytes(Ar);
			for (FComposableCameraMeshPreviewPatch& Patch : Cell.Patches)
			{
				Patch.Vertices.CountBytes(Ar);
			}
		}
		return true;
	}

	// Text formats and legacy persistent .umap packages saved before CompactBinaryPreview
	// fall back to standard tagged property serialization.
	if (Ar.IsTextFormat()
		|| (Ar.IsLoading()
			&& Ar.IsPersistent()
			&& Ar.CustomVer(FComposableCameraMeshPreviewCustomVersion::GUID) < FComposableCameraMeshPreviewCustomVersion::CompactBinaryPreview))
	{
		return false;
	}

	constexpr uint32 PreviewBinaryMagic = 0x43435350u; // 'CCSP'
	constexpr int32 PreviewStreamVersion = 1;
	constexpr int32 MaxSaneCellCount = 16 * 1024 * 1024;
	constexpr int32 MaxSanePatchCount = 65536;
	constexpr int32 MaxSaneVertexCount = 65536;

	uint32 Magic = PreviewBinaryMagic;
	int32 StreamVersion = PreviewStreamVersion;
	Ar << Magic;
	Ar << StreamVersion;
	if (Ar.IsLoading() && (Magic != PreviewBinaryMagic || StreamVersion != PreviewStreamVersion))
	{
		Ar.SetError();
		return true;
	}

	Ar << Version;
	Ar << CellSize;
	Ar << Bounds.Min;
	Ar << Bounds.Max;
	uint8 BoundsValid = Bounds.bIsValid ? 1u : 0u;
	Ar << BoundsValid;
	if (Ar.IsLoading())
	{
		Bounds.bIsValid = (BoundsValid != 0u);
	}

	if (Ar.IsSaving())
	{
		TArray<FGuid> LayerPalette;
		TMap<FGuid, int32> PaletteMap;
		auto InternGuid = [&LayerPalette, &PaletteMap](const FGuid& Id) -> int32
		{
			if (!Id.IsValid())
			{
				return INDEX_NONE;
			}
			if (const int32* Existing = PaletteMap.Find(Id))
			{
				return *Existing;
			}
			const int32 NewIdx = LayerPalette.Add(Id);
			PaletteMap.Add(Id, NewIdx);
			return NewIdx;
		};

		for (const FComposableCameraMeshPreviewCell& Cell : Cells)
		{
			InternGuid(Cell.LayerId);
			for (const FComposableCameraMeshPreviewPatch& Patch : Cell.Patches)
			{
				InternGuid(Patch.LayerId);
			}
		}

		Ar << LayerPalette;
		int32 CellCount = Cells.Num();
		Ar << CellCount;
		for (FComposableCameraMeshPreviewCell& Cell : Cells)
		{
			Ar << Cell.Position;
			Ar << Cell.Normal;
			int32 CellLayerIdx = Cell.LayerId.IsValid() ? PaletteMap.FindChecked(Cell.LayerId) : INDEX_NONE;
			Ar << CellLayerIdx;
			uint8 FullCov = Cell.bFullCoverage ? 1u : 0u;
			Ar << FullCov;

			int32 PatchCount = Cell.Patches.Num();
			Ar << PatchCount;
			for (FComposableCameraMeshPreviewPatch& Patch : Cell.Patches)
			{
				int32 PatchLayerIdx = Patch.LayerId.IsValid() ? PaletteMap.FindChecked(Patch.LayerId) : INDEX_NONE;
				Ar << PatchLayerIdx;
				Ar << Patch.Normal;
				Ar << Patch.Vertices;
			}
		}
	}
	else if (Ar.IsLoading())
	{
		auto HasRemainingBytes = [&Ar](int64 RequiredBytes) -> bool
		{
			if (RequiredBytes <= 0)
			{
				return true;
			}
			const int64 TotalSize = Ar.TotalSize();
			if (TotalSize < 0)
			{
				return true;
			}
			const int64 CurrentPos = Ar.Tell();
			return CurrentPos >= 0 && CurrentPos <= TotalSize && (TotalSize - CurrentPos) >= RequiredBytes;
		};

		int32 PaletteCount = 0;
		Ar << PaletteCount;
		if (PaletteCount < 0 || PaletteCount > MaxSaneCellCount || Ar.IsError()
			|| !HasRemainingBytes(static_cast<int64>(PaletteCount) * static_cast<int64>(sizeof(FGuid))))
		{
			Cells.Reset();
			Ar.SetError();
			return true;
		}
		TArray<FGuid> LayerPalette;
		LayerPalette.SetNum(PaletteCount);
		for (int32 PaletteIdx = 0; PaletteIdx < PaletteCount; ++PaletteIdx)
		{
			Ar << LayerPalette[PaletteIdx];
		}
		if (Ar.IsError())
		{
			Cells.Reset();
			return true;
		}

		int32 CellCount = 0;
		Ar << CellCount;
		constexpr int64 MinBytesPerCell = sizeof(FVector3f) * 2 + sizeof(int32) + sizeof(uint8) + sizeof(int32);
		if (CellCount < 0 || CellCount > MaxSaneCellCount || Ar.IsError()
			|| !HasRemainingBytes(static_cast<int64>(CellCount) * MinBytesPerCell))
		{
			Cells.Reset();
			Ar.SetError();
			return true;
		}

		Cells.Reset(CellCount);
		Cells.SetNum(CellCount);
		for (int32 CellIdx = 0; CellIdx < CellCount; ++CellIdx)
		{
			if (Ar.IsError() || Ar.AtEnd())
			{
				Cells.Reset();
				Ar.SetError();
				return true;
			}
			FComposableCameraMeshPreviewCell& Cell = Cells[CellIdx];
			Ar << Cell.Position;
			Ar << Cell.Normal;
			int32 CellLayerIdx = INDEX_NONE;
			Ar << CellLayerIdx;
			Cell.LayerId = LayerPalette.IsValidIndex(CellLayerIdx) ? LayerPalette[CellLayerIdx] : FGuid();
			uint8 FullCov = 0u;
			Ar << FullCov;
			Cell.bFullCoverage = (FullCov != 0u);

			int32 PatchCount = 0;
			Ar << PatchCount;
			constexpr int64 MinBytesPerPatch = sizeof(int32) + sizeof(FVector3f) + sizeof(int32);
			if (PatchCount < 0 || PatchCount > MaxSanePatchCount || Ar.IsError()
				|| !HasRemainingBytes(static_cast<int64>(PatchCount) * MinBytesPerPatch))
			{
				Cells.Reset();
				Ar.SetError();
				return true;
			}

			Cell.Patches.SetNum(PatchCount);
			for (int32 PatchIdx = 0; PatchIdx < PatchCount; ++PatchIdx)
			{
				if (Ar.IsError() || Ar.AtEnd())
				{
					Cells.Reset();
					Ar.SetError();
					return true;
				}
				FComposableCameraMeshPreviewPatch& Patch = Cell.Patches[PatchIdx];
				int32 PatchLayerIdx = INDEX_NONE;
				Ar << PatchLayerIdx;
				Patch.LayerId = LayerPalette.IsValidIndex(PatchLayerIdx) ? LayerPalette[PatchLayerIdx] : FGuid();
				Ar << Patch.Normal;
				int32 VertCount = 0;
				Ar << VertCount;
				if (VertCount < 0 || VertCount > MaxSaneVertexCount || Ar.IsError()
					|| !HasRemainingBytes(static_cast<int64>(VertCount) * static_cast<int64>(sizeof(FVector2f))))
				{
					Cells.Reset();
					Ar.SetError();
					return true;
				}
				Patch.Vertices.SetNumUninitialized(VertCount);
				for (int32 VIdx = 0; VIdx < VertCount; ++VIdx)
				{
					Ar << Patch.Vertices[VIdx];
				}
			}
		}
		if (Ar.IsError())
		{
			Cells.Reset();
			return true;
		}
	}

	return true;
}
