// Copyright 2026 Sulley. All Rights Reserved.

#include "MeshCamera/ComposableCameraMeshLayerShapes.h"
#include "HAL/PlatformTime.h"

#include "Algo/Reverse.h"
#include "CompGeom/PolygonTriangulation.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "MeshCamera/ComposableCameraMeshLayerAuthoringIndex.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace UE::ComposableCamera::MeshEditor
{
	namespace
	{
		constexpr int32 MaxOutlinePoints = 256;
		constexpr int32 MaxShapeTriangles = 16384;
		constexpr double MinimumRefinementEdge = 2.5;
		constexpr double MissingSurfaceRefinementEdge = 10.0;
		constexpr int32 MaxRefinementDepth = 16;
		constexpr int32 MaxBoundaryIterations = 24;
		constexpr int32 MaxCachedEdgeDepth = MaxRefinementDepth + MaxBoundaryIterations;
		constexpr double PointTolerance = 0.001;

		bool HasValidTriangle(const FComposableCameraMeshSurfaceAuthoringData& Data, int32 Triangle)
		{
			const int32 Offset = Triangle * 3;
			return Data.Indices.IsValidIndex(Offset + 2)
				&& Data.Vertices.IsValidIndex(Data.Indices[Offset])
				&& Data.Vertices.IsValidIndex(Data.Indices[Offset + 1])
				&& Data.Vertices.IsValidIndex(Data.Indices[Offset + 2]);
		}

		double Cross2D(const FVector2D& A, const FVector2D& B) { return A.X * B.Y - A.Y * B.X; }

		bool WithinBoundaryContact(const FVector2D& Point, const FVector2D& A, const FVector2D& B, double Tolerance)
		{
			const FVector2D Segment = B - A;
			const double LengthSquared = Segment.SizeSquared();
			const double T = LengthSquared > 0.0 ? FMath::Clamp(FVector2D::DotProduct(Point - A, Segment) / LengthSquared, 0.0, 1.0) : 0.0;
			return (Point - (A + Segment * T)).SizeSquared() <= FMath::Square(Tolerance);
		}

		bool OnSegment(const FVector2D& A, const FVector2D& B, const FVector2D& P)
		{
			return FMath::Abs(Cross2D(B - A, P - A)) <= PointTolerance
				&& P.X >= FMath::Min(A.X, B.X) - PointTolerance && P.X <= FMath::Max(A.X, B.X) + PointTolerance
				&& P.Y >= FMath::Min(A.Y, B.Y) - PointTolerance && P.Y <= FMath::Max(A.Y, B.Y) + PointTolerance;
		}

		bool EdgesIntersect(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FVector2D& D)
		{
			const double AB_C = Cross2D(B - A, C - A), AB_D = Cross2D(B - A, D - A);
			const double CD_A = Cross2D(D - C, A - C), CD_B = Cross2D(D - C, B - C);
			return (AB_C * AB_D < 0.0 && CD_A * CD_B < 0.0)
				|| OnSegment(A, B, C) || OnSegment(A, B, D) || OnSegment(C, D, A) || OnSegment(C, D, B);
		}

		bool PrepareOutline(TConstArrayView<FVector2D> Input, TArray<FVector2D>& Points)
		{
			if (Input.Num() < 3 || Input.Num() > MaxOutlinePoints) { return false; }
			Points.Append(Input.GetData(), Input.Num());
			for (const FVector2D& Point : Points) { if (Point.ContainsNaN()) { return false; } }
			// Remove redundant straight-line vertices. Backtracking and touching edges remain invalid.
			for (int32 Index = 0; Index < Points.Num() && Points.Num() >= 3;)
			{
				const FVector2D Prev = Points[(Index + Points.Num() - 1) % Points.Num()];
				const FVector2D Next = Points[(Index + 1) % Points.Num()];
				if (Points[Index].Equals(Prev, PointTolerance)) { return false; }
				if (OnSegment(Prev, Next, Points[Index]))
				{
					Points.RemoveAt(Index);
					Index = 0;
				}
				else { ++Index; }
			}
			if (Points.Num() < 3) { return false; }
			double Area2 = 0.0;
			for (int32 Index = 0; Index < Points.Num(); ++Index)
			{
				const int32 Next = (Index + 1) % Points.Num();
				if (Points[Index].Equals(Points[Next], PointTolerance)) { return false; }
				Area2 += Cross2D(Points[Index] - Points[0], Points[Next] - Points[0]);
				for (int32 Other = Index + 1; Other < Points.Num(); ++Other)
				{
					const int32 OtherNext = (Other + 1) % Points.Num();
					if (Next == Other || OtherNext == Index) { continue; }
					if (EdgesIntersect(Points[Index], Points[Next], Points[Other], Points[OtherNext])) { return false; }
				}
			}
			if (!FMath::IsFinite(Area2) || FMath::Abs(Area2) <= PointTolerance) { return false; }
			if (Area2 < 0.0) { Algo::Reverse(Points); }
			return true;
		}

		bool PointInOrOnTriangle2D(const FVector2D& A, const FVector2D& B, const FVector2D& C, const FVector2D& P)
		{
			const double AB = Cross2D(B - A, P - A);
			const double BC = Cross2D(C - B, P - B);
			const double CA = Cross2D(A - C, P - C);
			return AB >= -PointTolerance * (B - A).Size()
				&& BC >= -PointTolerance * (C - B).Size()
				&& CA >= -PointTolerance * (A - C).Size();
		}

		void TriangulatePreparedOutline(const TArray<FVector2D>& Points, TArray<UE::Geometry::FIndex3i>& OutTriangles)
		{
			OutTriangles.Reset();
			const int32 VertexCount = Points.Num();
			if (VertexCount < 3) { return; }
			if (VertexCount == 3)
			{
				OutTriangles.Add(UE::Geometry::FIndex3i(0, 1, 2));
				return;
			}
			TArray<int32, TInlineAllocator<256>> Prev, Next;
			Prev.SetNumUninitialized(VertexCount);
			Next.SetNumUninitialized(VertexCount);
			for (int32 Index = 0; Index < VertexCount; ++Index)
			{
				Prev[Index] = Index - 1;
				Next[Index] = Index + 1;
			}
			Prev[0] = VertexCount - 1;
			Next[VertexCount - 1] = 0;
			int32 Ear = 0, EarTests = 0, Remaining = VertexCount;
			while (Remaining >= 3)
			{
				if (Remaining == 3)
				{
					OutTriangles.Add(UE::Geometry::FIndex3i(Prev[Ear], Ear, Next[Ear]));
					break;
				}
				const int32 AIndex = Prev[Ear], BIndex = Ear, CIndex = Next[Ear];
				const FVector2D& A = Points[AIndex];
				const FVector2D& B = Points[BIndex];
				const FVector2D& C = Points[CIndex];
				// Inclusive edge test prevents clipping an ear whose diagonal passes through a reflex vertex.
				bool bIsEar = Cross2D(B - A, C - A) > PointTolerance;
				for (int32 Test = Next[CIndex]; bIsEar && Test != AIndex; Test = Next[Test])
				{
					if (PointInOrOnTriangle2D(A, B, C, Points[Test])) { bIsEar = false; }
				}
				if (bIsEar)
				{
					OutTriangles.Add(UE::Geometry::FIndex3i(AIndex, BIndex, CIndex));
					Next[AIndex] = CIndex;
					Prev[CIndex] = AIndex;
					--Remaining;
					Ear = AIndex;
					EarTests = 0;
				}
				else
				{
					Ear = CIndex;
					if (++EarTests > Remaining) { OutTriangles.Reset(); return; }
				}
			}
		}
	}

	void BuildShapeOutline(const FComposableCameraMeshAuthoredShape& Shape, TArray<FVector2D>& OutOutline)
	{
		OutOutline.Reset();
		switch (Shape.Type)
		{
		case EComposableCameraMeshShapeType::Rectangle:
			if (Shape.ControlPoints.Num() == 2) { BuildRectangleOutline(Shape.ControlPoints[0], Shape.ControlPoints[1], OutOutline); }
			break;
		case EComposableCameraMeshShapeType::Circle:
			if (Shape.ControlPoints.Num() == 2) { BuildCircleOutline(Shape.ControlPoints[0], (Shape.ControlPoints[1] - Shape.ControlPoints[0]).Size(), Shape.CircleSegments, OutOutline); }
			break;
		case EComposableCameraMeshShapeType::Polygon:
			OutOutline = Shape.ControlPoints;
			break;
		}
	}

	FVector ShapePlanePosition(const FComposableCameraMeshAuthoredShape& Shape, const FVector2D& Point)
	{
		FVector Position(Point.X, Point.Y, Shape.PlaneOrigin.Z);
		if (FMath::Abs(Shape.PlaneNormal.Z) > UE_DOUBLE_SMALL_NUMBER)
		{
			Position.Z += FVector::DotProduct(Shape.PlaneOrigin - Position, Shape.PlaneNormal) / Shape.PlaneNormal.Z;
		}
		return Position;
	}

	FVector SampleShapeSurfacePosition(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		const FComposableCameraMeshAuthoredShape& Shape,
		TConstArrayView<int32> ShapeTriangles,
		const FVector2D& Point)
	{
		double NearestDistSq = UE_DOUBLE_BIG_NUMBER;
		double NearestZ = 0.0;
		bool bHasNearest = false;
		for (int32 Triangle : ShapeTriangles)
		{
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			const int32 Offset = Triangle * 3;
			const FVector A(Data.Vertices[Data.Indices[Offset]]);
			const FVector B(Data.Vertices[Data.Indices[Offset + 1]]);
			const FVector C(Data.Vertices[Data.Indices[Offset + 2]]);
			const FVector2D A2(A.X, A.Y), B2(B.X, B.Y), C2(C.X, C.Y);
			const double Denom = Cross2D(B2 - A2, C2 - A2);
			if (FMath::Abs(Denom) > UE_DOUBLE_SMALL_NUMBER)
			{
				const double U = Cross2D(Point - A2, C2 - A2) / Denom;
				const double V = Cross2D(B2 - A2, Point - A2) / Denom;
				const double W = 1.0 - U - V;
				if (U >= -1.e-3 && V >= -1.e-3 && W >= -1.e-3)
				{
					return FVector(Point.X, Point.Y, W * A.Z + U * B.Z + V * C.Z);
				}
			}
			for (const FVector& Corner : { A, B, C })
			{
				const double DistSq = FVector2D::DistSquared(Point, FVector2D(Corner.X, Corner.Y));
				if (DistSq < NearestDistSq)
				{
					NearestDistSq = DistSq;
					NearestZ = Corner.Z;
					bHasNearest = true;
				}
			}
		}
		const double MaxFallbackDist = FMath::Max(Shape.SampleSpacing * 2.0, 200.0);
		if (bHasNearest && NearestDistSq <= FMath::Square(MaxFallbackDist))
		{
			return FVector(Point.X, Point.Y, NearestZ);
		}
		return ShapePlanePosition(Shape, Point);
	}

	void AppendShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FComposableCameraMeshSurfaceAuthoringData& Added, const FGuid& ShapeId)
	{
		Data.TriangleShapeIds.SetNum(Data.TriangleLayerIds.Num());
		const int32 Base = Data.Vertices.Num();
		Data.Vertices.Append(Added.Vertices);
		for (int32 Index : Added.Indices) { Data.Indices.Add(Base + Index); }
		Data.TriangleLayerIds.Append(Added.TriangleLayerIds);
		for (int32 Index = 0; Index < Added.TriangleLayerIds.Num(); ++Index) { Data.TriangleShapeIds.Add(ShapeId); }
	}

	void RemoveShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& ShapeId)
	{
		if (!ShapeId.IsValid() || Data.TriangleShapeIds.IsEmpty())
		{
			return;
		}
		int32 OwnedTriangleCount = 0;
		const int32 TotalTriangles = Data.TriangleLayerIds.Num();
		for (int32 Triangle = 0; Triangle < TotalTriangles; ++Triangle)
		{
			if (Data.TriangleShapeIds.IsValidIndex(Triangle) && Data.TriangleShapeIds[Triangle] == ShapeId)
			{
				++OwnedTriangleCount;
			}
		}
		if (OwnedTriangleCount == 0)
		{
			return;
		}

		const int32 RemainingTriangles = FMath::Max(0, TotalTriangles - OwnedTriangleCount);
		FComposableCameraMeshSurfaceAuthoringData Remaining;
		Remaining.Shapes = Data.Shapes;
		Remaining.Vertices.Reserve(RemainingTriangles * 3);
		Remaining.Indices.Reserve(RemainingTriangles * 3);
		Remaining.TriangleLayerIds.Reserve(RemainingTriangles);
		Remaining.TriangleShapeIds.Reserve(RemainingTriangles);
		for (int32 Triangle = 0; Triangle < TotalTriangles; ++Triangle)
		{
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			const FGuid Owner = Data.TriangleShapeIds.IsValidIndex(Triangle) ? Data.TriangleShapeIds[Triangle] : FGuid();
			if (Owner == ShapeId) { continue; }
			const int32 Offset = Triangle * 3;
			const int32 Base = Remaining.Vertices.Num();
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{
				Remaining.Vertices.Add(Data.Vertices[Data.Indices[Offset + Corner]]);
				Remaining.Indices.Add(Base + Corner);
			}
			Remaining.TriangleLayerIds.Add(Data.TriangleLayerIds[Triangle]);
			Remaining.TriangleShapeIds.Add(Owner);
		}
		Data = MoveTemp(Remaining);
	}

	FGuid FindShapeOnRay(const FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId, const FVector& Origin, const FVector& Direction)
	{
		FGuid Result;
		double ClosestDistance = UE_DOUBLE_BIG_NUMBER;
		int32 SelectedShapeOrder = INDEX_NONE;
		for (int32 Triangle = Data.TriangleLayerIds.Num() - 1; Triangle >= 0; --Triangle)
		{
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			if (Data.TriangleLayerIds[Triangle] != LayerId || !Data.TriangleShapeIds.IsValidIndex(Triangle) || !Data.TriangleShapeIds[Triangle].IsValid()) { continue; }
			const int32 Offset = Triangle * 3;
			FVector Intersection, Normal;
			if (FMath::SegmentTriangleIntersection(Origin, Origin + Direction * HALF_WORLD_MAX,
				FVector(Data.Vertices[Data.Indices[Offset]]), FVector(Data.Vertices[Data.Indices[Offset + 1]]), FVector(Data.Vertices[Data.Indices[Offset + 2]]), Intersection, Normal))
			{
				const double Distance = FVector::Distance(Origin, Intersection);
				const FGuid Owner = Data.TriangleShapeIds[Triangle];
				const int32 ShapeOrder = Data.Shapes.IndexOfByPredicate([&Owner](const auto& Shape) { return Shape.ShapeId == Owner; });
				// Same-surface picking follows retained Shape order, independent of
				// triangle swap-removal or erase retessellation.
				if (Distance < ClosestDistance - PointTolerance
					|| (FMath::Abs(Distance - ClosestDistance) <= PointTolerance && ShapeOrder > SelectedShapeOrder))
				{
					ClosestDistance = Distance;
					Result = Owner;
					SelectedShapeOrder = ShapeOrder;
				}
			}
		}
		return Result;
	}

	FGuid FindShapeOnRayAcrossLayers(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FVector& Origin,
		const FVector& Direction,
		FGuid* OutLayerId)
	{
		if (OutLayerId) { OutLayerId->Invalidate(); }
		if (Layers.IsEmpty()) { return FGuid(); }

		TMap<FGuid, int32> EnabledLayerIndices;
		EnabledLayerIndices.Reserve(Layers.Num());
		for (int32 LayerIdx = 0; LayerIdx < Layers.Num(); ++LayerIdx)
		{
			if (Layers[LayerIdx].bEnabled && Layers[LayerIdx].LayerId.IsValid())
			{
				EnabledLayerIndices.Add(Layers[LayerIdx].LayerId, LayerIdx);
			}
		}
		if (EnabledLayerIndices.IsEmpty()) { return FGuid(); }

		FGuid Result;
		FGuid ResultLayerId;
		double ClosestDistance = UE_DOUBLE_BIG_NUMBER;
		int32 BestLayerIndex = INDEX_NONE;
		int32 BestLayerPriority = MIN_int32;
		int32 SelectedShapeOrder = INDEX_NONE;
		constexpr double SameFloorPickTolerance = 5.0;

		for (int32 Triangle = Data.TriangleLayerIds.Num() - 1; Triangle >= 0; --Triangle)
		{
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			if (!Data.TriangleShapeIds.IsValidIndex(Triangle) || !Data.TriangleShapeIds[Triangle].IsValid()) { continue; }
			const int32* LayerIdxPtr = EnabledLayerIndices.Find(Data.TriangleLayerIds[Triangle]);
			if (!LayerIdxPtr) { continue; }
			const int32 LayerIdx = *LayerIdxPtr;
			const int32 LayerPriority = Layers[LayerIdx].Priority;

			const int32 Offset = Triangle * 3;
			FVector Intersection, Normal;
			if (!FMath::SegmentTriangleIntersection(Origin, Origin + Direction * HALF_WORLD_MAX,
				FVector(Data.Vertices[Data.Indices[Offset]]),
				FVector(Data.Vertices[Data.Indices[Offset + 1]]),
				FVector(Data.Vertices[Data.Indices[Offset + 2]]),
				Intersection, Normal))
			{
				continue;
			}

			const double Distance = FVector::Distance(Origin, Intersection);
			const FGuid Owner = Data.TriangleShapeIds[Triangle];
			const int32 ShapeOrder = Data.Shapes.IndexOfByPredicate([&Owner](const auto& Shape) { return Shape.ShapeId == Owner; });
			const double EffectiveTol = (LayerIdx == BestLayerIndex) ? PointTolerance : SameFloorPickTolerance;

			bool bWins = false;
			if (!Result.IsValid() || Distance < ClosestDistance - EffectiveTol)
			{
				bWins = true;
			}
			else if (FMath::Abs(Distance - ClosestDistance) <= EffectiveTol)
			{
				if (LayerPriority != BestLayerPriority)
				{
					bWins = LayerPriority > BestLayerPriority;
				}
				else if (LayerIdx != BestLayerIndex)
				{
					bWins = LayerIdx < BestLayerIndex;
				}
				else
				{
					bWins = ShapeOrder > SelectedShapeOrder;
				}
			}

			if (bWins)
			{
				ClosestDistance = FMath::Min(ClosestDistance, Distance);
				Result = Owner;
				ResultLayerId = Layers[LayerIdx].LayerId;
				BestLayerIndex = LayerIdx;
				BestLayerPriority = LayerPriority;
				SelectedShapeOrder = ShapeOrder;
			}
		}

		if (OutLayerId) { *OutLayerId = ResultLayerId; }
		return Result;
	}

	FGuid FindLayerTriangleOnRay(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FVector& Origin,
		const FVector& Direction,
		bool* bOutIsFreehand)
	{
		if (bOutIsFreehand) { *bOutIsFreehand = false; }
		if (Layers.IsEmpty()) { return FGuid(); }

		TMap<FGuid, int32> EnabledLayerIndices;
		EnabledLayerIndices.Reserve(Layers.Num());
		for (int32 LayerIdx = 0; LayerIdx < Layers.Num(); ++LayerIdx)
		{
			if (Layers[LayerIdx].bEnabled && Layers[LayerIdx].LayerId.IsValid())
			{
				EnabledLayerIndices.Add(Layers[LayerIdx].LayerId, LayerIdx);
			}
		}
		if (EnabledLayerIndices.IsEmpty()) { return FGuid(); }

		FGuid BestLayerId;
		bool bBestFreehand = false;
		double ClosestDistance = UE_DOUBLE_BIG_NUMBER;
		int32 BestLayerIndex = INDEX_NONE;
		int32 BestPriority = MIN_int32;
		constexpr double SameFloorPickTolerance = 5.0;

		for (int32 Triangle = Data.TriangleLayerIds.Num() - 1; Triangle >= 0; --Triangle)
		{
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			const int32* LayerIdxPtr = EnabledLayerIndices.Find(Data.TriangleLayerIds[Triangle]);
			if (!LayerIdxPtr) { continue; }
			const int32 LayerIdx = *LayerIdxPtr;
			const int32 Priority = Layers[LayerIdx].Priority;
			const int32 Offset = Triangle * 3;
			FVector Intersection, Normal;
			if (!FMath::SegmentTriangleIntersection(Origin, Origin + Direction * HALF_WORLD_MAX,
				FVector(Data.Vertices[Data.Indices[Offset]]),
				FVector(Data.Vertices[Data.Indices[Offset + 1]]),
				FVector(Data.Vertices[Data.Indices[Offset + 2]]),
				Intersection, Normal))
			{
				continue;
			}
			const double Distance = FVector::Distance(Origin, Intersection);
			const bool bFreehand = !Data.TriangleShapeIds.IsValidIndex(Triangle) || !Data.TriangleShapeIds[Triangle].IsValid();
			const bool bWins = !BestLayerId.IsValid()
				|| Distance < ClosestDistance - SameFloorPickTolerance
				|| (FMath::Abs(Distance - ClosestDistance) <= SameFloorPickTolerance
					&& (Priority != BestPriority ? Priority > BestPriority : LayerIdx < BestLayerIndex));
			if (bWins)
			{
				ClosestDistance = FMath::Min(ClosestDistance, Distance);
				BestLayerId = Layers[LayerIdx].LayerId;
				BestLayerIndex = LayerIdx;
				BestPriority = Priority;
				bBestFreehand = bFreehand;
			}
		}

		if (bOutIsFreehand) { *bOutIsFreehand = bBestFreehand; }
		return BestLayerId;
	}

	bool FEraseGeometryBuild::Begin(const FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId,
		const FComposableCameraMeshEraseStamp& Stamp, bool bRememberForShapes,
		FMeshLayerAuthoringIndex* SourceIndex, bool bInFreehandOnly)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_EraseBegin);
		Planes.Reset(); Candidates.Reset(); PendingFragments.Reset(); ErasedShapes.Reset(); AlreadyErasedShapes.Reset(); Stats = {};
		ChangedBounds = FBox2D(ForceInit); bChanged = false; bFinished = true; WorkIndex = 0;
		if (!Data.IsConsistent() || Stamp.Radius <= 0.0 || Stamp.Depth <= 0.0) { return false; }
		EraseStamp = Stamp; EraseLayer = LayerId; bRemember = bRememberForShapes && !bInFreehandOnly; bFreehandOnly = bInFreehandOnly; bIndexed = SourceIndex != nullptr;
		OriginalTriangleCount = Data.TriangleLayerIds.Num();
		if (SourceIndex)
		{
			if (!SourceIndex->IsCurrent(Data)) { SourceIndex->Build(Data); }
			SourceIndex->FindEraseCandidates(Stamp, LayerId, Candidates);
		}
		if (OriginalTriangleCount == 0 || (bIndexed && Candidates.IsEmpty())) { return false; }
		// Subtract a 32-sided circular prism. Split in local 3D, preserving height.
		Planes.Add({Stamp.AxisZ, Stamp.Depth});
		Planes.Add({-Stamp.AxisZ, Stamp.Depth});
		for (int32 Side = 0; Side < 32; ++Side)
		{
			const double Angle = (Side + 0.5) * 2.0 * UE_DOUBLE_PI / 32;
			Planes.Add({Stamp.AxisX * FMath::Cos(Angle) + Stamp.AxisY * FMath::Sin(Angle), Stamp.Radius * FMath::Cos(UE_DOUBLE_PI / 32)});
		}
		bHasShapeIds = !Data.TriangleShapeIds.IsEmpty();
		if (bRememberForShapes && bHasShapeIds && !Data.Shapes.IsEmpty())
		{
			TSet<FGuid> CandidateOwners;
			if (bIndexed)
			{
				for (int32 CandidateTri : Candidates)
				{
					if (Data.TriangleShapeIds.IsValidIndex(CandidateTri) && Data.TriangleShapeIds[CandidateTri].IsValid())
					{
						CandidateOwners.Add(Data.TriangleShapeIds[CandidateTri]);
					}
				}
			}
			if (!bIndexed || !CandidateOwners.IsEmpty())
			{
				for (const auto& Shape : Data.Shapes)
				{
					if (bIndexed && !CandidateOwners.Contains(Shape.ShapeId))
					{
						continue;
					}
					if (Shape.Erasures.ContainsByPredicate([&Stamp](const auto& Old)
					{
						return Old.Center.Equals(Stamp.Center, 1.e-6) && Old.AxisX.Equals(Stamp.AxisX, 1.e-6)
							&& Old.AxisY.Equals(Stamp.AxisY, 1.e-6) && Old.AxisZ.Equals(Stamp.AxisZ, 1.e-6)
							&& FMath::IsNearlyEqual(Old.Radius, Stamp.Radius, 1.e-6) && FMath::IsNearlyEqual(Old.Depth, Stamp.Depth, 1.e-6);
					})) { AlreadyErasedShapes.Add(Shape.ShapeId); }
				}
			}
		}
		bFinished = false;
		return true;
	}

	bool FEraseGeometryBuild::Advance(FComposableCameraMeshSurfaceAuthoringData& Data, FMeshLayerAuthoringIndex* SourceIndex,
		int32 MaxTriangles, double TimeBudgetSeconds)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(CCS_MeshLayers_EraseGeometry);
		if (bFinished || MaxTriangles <= 0) { return bFinished; }
		check(!bIndexed || SourceIndex);
		const auto& Stamp = EraseStamp; const FGuid& LayerId = EraseLayer;
		FEraseGeometryStats* OutStats = &Stats;
		FBox2D* OutChangedBounds = &ChangedBounds;
		// The disk inside the 32-gon's apothem is a conservative containment test,
		// including nonorthogonal document axes. A margin keeps near-plane roundoff on exact clipping.
		const double InteriorMargin = FMath::Max3(1.0, Stamp.Radius, Stamp.Depth) * UE_DOUBLE_KINDA_SMALL_NUMBER;
		const double InteriorRadiusSquared = FMath::Square(FMath::Max(0.0, Planes[2].Limit - InteriorMargin));
		const double InteriorDepth = FMath::Max(0.0, Stamp.Depth - InteriorMargin);
		auto CollectFragments = [](TConstArrayView<FVector> Polygon, TArray<FVector3f>& OutVertices)
		{
			for (int32 Index = 1; Index + 1 < Polygon.Num(); ++Index)
			{
				if (FVector::CrossProduct(Polygon[Index] - Polygon[0], Polygon[Index + 1] - Polygon[0]).SizeSquared() < 1.e-12) { continue; }
				OutVertices.Add(FVector3f(Polygon[0]));
				OutVertices.Add(FVector3f(Polygon[Index]));
				OutVertices.Add(FVector3f(Polygon[Index + 1]));
			}
		};
		// Descending source indices: swap-removal can move only an already processed
		// triangle or a new fragment into the current slot. Never recut new fragments.
		const int32 WorkCount = bIndexed ? Candidates.Num() : OriginalTriangleCount;
		const double Started = FPlatformTime::Seconds();
		int32 Processed = 0;
		for (; WorkIndex < WorkCount; ++WorkIndex)
		{
			if (Processed >= MaxTriangles || (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds)) { return false; }
			++Processed;
			const int32 Triangle = bIndexed ? Candidates[WorkIndex] : OriginalTriangleCount - 1 - WorkIndex;
			if (OutStats) { ++OutStats->ConsideredTriangles; }
			if (!HasValidTriangle(Data, Triangle)) { continue; }
			const FGuid Owner = Data.TriangleShapeIds.IsValidIndex(Triangle) ? Data.TriangleShapeIds[Triangle] : FGuid();
			const int32 Offset = Triangle * 3;
			const FVector Original[] = {FVector(Data.Vertices[Data.Indices[Offset]]), FVector(Data.Vertices[Data.Indices[Offset + 1]]), FVector(Data.Vertices[Data.Indices[Offset + 2]])};
			const FGuid Layer = Data.TriangleLayerIds[Triangle];
			bool bOutside = Layer != LayerId || (bFreehandOnly && Owner.IsValid()) || AlreadyErasedShapes.Contains(Owner);
			FVector BrushCorners[] = {FVector::ZeroVector, FVector::ZeroVector, FVector::ZeroVector};
			// Cheap brush-space bounds reject distant triangles before polygon allocation.
			for (int32 AxisIndex = 0; AxisIndex < 3 && !bOutside; ++AxisIndex)
			{
				const FVector Axis = AxisIndex == 0 ? Stamp.AxisX : AxisIndex == 1 ? Stamp.AxisY : Stamp.AxisZ;
				const double Limit = AxisIndex == 2 ? Stamp.Depth : Stamp.Radius;
				const double A = FVector::DotProduct(Original[0] - Stamp.Center, Axis);
				const double B = FVector::DotProduct(Original[1] - Stamp.Center, Axis);
				const double C = FVector::DotProduct(Original[2] - Stamp.Center, Axis);
				BrushCorners[0][AxisIndex] = A; BrushCorners[1][AxisIndex] = B; BrushCorners[2][AxisIndex] = C;
				bOutside = FMath::Min3(A, B, C) > Limit || FMath::Max3(A, B, C) < -Limit;
			}
			if (bOutside)
			{
				if (OutStats) { ++OutStats->RejectedTriangles; }
				continue;
			}
			if (OutStats) { ++OutStats->ClippedTriangles; }
			bool bEntirelyInside = true;
			for (const FVector& Corner : BrushCorners)
			{
				bEntirelyInside &= FMath::Square(Corner.X) + FMath::Square(Corner.Y) < InteriorRadiusSquared
					&& FMath::Abs(Corner.Z) < InteriorDepth;
			}
			// A triangle clipped by 34 planes has at most 37 vertices. Inline scratch
			// avoids the old heap allocation on every plane of every candidate triangle.
			using FCutPolygon = TArray<FVector, TInlineAllocator<40>>;
			FCutPolygon Inside;
			Inside.Append(Original, UE_ARRAY_COUNT(Original));
			TArray<FCutPolygon, TInlineAllocator<34>> OutsidePieces;
			for (int32 PlaneIndex = 0; !bEntirelyInside && PlaneIndex < Planes.Num(); ++PlaneIndex)
			{
				const FCutPlane& Plane = Planes[PlaneIndex];
				if (Inside.Num() < 3) { break; }
				FCutPolygon NextInside, Outside;
				for (int32 Index = 0; Index < Inside.Num(); ++Index)
				{
					const FVector A = Inside[Index], B = Inside[(Index + 1) % Inside.Num()];
					const double DA = FVector::DotProduct(A - Stamp.Center, Plane.Normal) - Plane.Limit;
					const double DB = FVector::DotProduct(B - Stamp.Center, Plane.Normal) - Plane.Limit;
					if (DA <= 0.0) { NextInside.Add(A); } else { Outside.Add(A); }
					if ((DA <= 0.0) != (DB <= 0.0))
					{
						const FVector Intersection = FMath::Lerp(A, B, DA / (DA - DB));
						NextInside.Add(Intersection); Outside.Add(Intersection);
					}
				}
				if (Outside.Num() >= 3) { OutsidePieces.Add(MoveTemp(Outside)); }
				Inside = MoveTemp(NextInside);
			}
			double RemovedArea = 0.0;
			for (int32 Index = 1; Index + 1 < Inside.Num(); ++Index)
			{
				RemovedArea += FVector::CrossProduct(Inside[Index] - Inside[0], Inside[Index + 1] - Inside[0]).Size();
			}
			if (RemovedArea <= 1.e-6) { continue; }
			if (bEntirelyInside) { ++Stats.InteriorTriangles; }
			bChanged = true;
			if (OutChangedBounds)
			{
				// Outside the removed polygon, coverage is unchanged even if its source
				// triangulation differs. Keep remote cached partitions instead of recutting them.
				for (const FVector& Point : Inside) { *OutChangedBounds += FVector2D(Point.X, Point.Y); }
			}
			if (Owner.IsValid()) { ErasedShapes.Add(Owner); }
			if (SourceIndex)
			{
				SourceIndex->MarkChanged(Triangle, Triangle + 1);
				SourceIndex->MarkChanged(Data.TriangleLayerIds.Num() - 1, Data.TriangleLayerIds.Num());
			}
			Data.Indices.RemoveAtSwap(Offset, 3, EAllowShrinking::No);
			Data.TriangleLayerIds.RemoveAtSwap(Triangle, 1, EAllowShrinking::No);
			if (bHasShapeIds) { Data.TriangleShapeIds.RemoveAtSwap(Triangle, 1, EAllowShrinking::No); }
			if (!OutsidePieces.IsEmpty())
			{
				FPendingFragmentGroup Group;
				Group.OriginalTriangle = Triangle;
				Group.Layer = Layer;
				Group.Owner = Owner;
				for (const FCutPolygon& Piece : OutsidePieces) { CollectFragments(Piece, Group.Vertices); }
				if (!Group.Vertices.IsEmpty()) { PendingFragments.Add(MoveTemp(Group)); }
			}
		}
		bFinished = true;
		if (!bChanged) { return true; }
		if (!PendingFragments.IsEmpty())
		{
			// Candidates were swap-removed in descending order; append cut fragments in
			// ascending original triangle order so same-Layer tie precedence outside the cut is preserved.
			PendingFragments.Sort([](const FPendingFragmentGroup& A, const FPendingFragmentGroup& B)
			{
				return A.OriginalTriangle < B.OriginalTriangle;
			});
			const int32 FirstFragment = Data.TriangleLayerIds.Num();
			for (const FPendingFragmentGroup& Group : PendingFragments)
			{
				for (int32 VertexOffset = 0; VertexOffset + 2 < Group.Vertices.Num(); VertexOffset += 3)
				{
					const int32 Base = Data.Vertices.Num();
					Data.Vertices.Add(Group.Vertices[VertexOffset]);
					Data.Vertices.Add(Group.Vertices[VertexOffset + 1]);
					Data.Vertices.Add(Group.Vertices[VertexOffset + 2]);
					Data.Indices.Append({Base, Base + 1, Base + 2});
					Data.TriangleLayerIds.Add(Group.Layer);
					if (bHasShapeIds) { Data.TriangleShapeIds.Add(Group.Owner); }
				}
			}
			PendingFragments.Reset();
			if (SourceIndex) { SourceIndex->MarkChanged(FirstFragment, Data.TriangleLayerIds.Num()); }
		}
		// Retain untouched vertices/triangles and Shape buffers. Save's existing
		// orphan cleanup compacts unused vertices, outside interactive brush work.
		if (Data.Indices.IsEmpty()) { Data.Vertices.Reset(); }
		if (SourceIndex) { SourceIndex->RefreshChanged(Data); }
		if (bRemember)
		{
			for (FComposableCameraMeshAuthoredShape& Shape : Data.Shapes)
			{
				if (ErasedShapes.Contains(Shape.ShapeId)) { Shape.Erasures.Add(Stamp); }
			}
		}
		return true;
	}

	bool EraseShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId,
		const FComposableCameraMeshEraseStamp& Stamp, bool bRememberForShapes, FEraseGeometryStats* OutStats, FBox2D* OutChangedBounds,
		FMeshLayerAuthoringIndex* SourceIndex, bool bFreehandOnly)
	{
		FEraseGeometryBuild Build;
		if (Build.Begin(Data, LayerId, Stamp, bRememberForShapes, SourceIndex, bFreehandOnly)) { Build.Advance(Data, SourceIndex); }
		if (OutStats) { *OutStats = Build.GetStats(); }
		if (OutChangedBounds) { *OutChangedBounds = Build.GetChangedBounds(); }
		return Build.HasChanged();
	}

	namespace
	{
		bool IsEraseStampStrictlyContainedBy(
			const FComposableCameraMeshEraseStamp& Inner,
			const FComposableCameraMeshEraseStamp& Outer)
		{
			if (Inner.Radius <= 0.0 || Inner.Depth <= 0.0 || Outer.Radius <= 0.0 || Outer.Depth <= 0.0)
			{
				return false;
			}
			if (!Inner.AxisZ.Equals(Outer.AxisZ, 1.e-4))
			{
				return false;
			}
			const FVector Delta = Inner.Center - Outer.Center;
			const double DeltaZ = FMath::Abs(FVector::DotProduct(Delta, Outer.AxisZ));
			const double DeltaXY = FVector2D(
				FVector::DotProduct(Delta, Outer.AxisX),
				FVector::DotProduct(Delta, Outer.AxisY)).Size();
			const double OuterApothem = Outer.Radius * FMath::Cos(UE_DOUBLE_PI / 32.0);
			return (DeltaXY + Inner.Radius <= OuterApothem - 1.e-3)
				&& (DeltaZ + Inner.Depth <= Outer.Depth - 1.e-3);
		}
	}

	bool ReplayAndPruneShapeErasures(
		FComposableCameraMeshAuthoredShape& InOutShape,
		FComposableCameraMeshSurfaceAuthoringData& InOutGeometry,
		const std::atomic<bool>* AliveFlag)
	{
		if (InOutShape.Erasures.IsEmpty())
		{
			return true;
		}

		TArray<FComposableCameraMeshEraseStamp> Retained;
		Retained.Reserve(InOutShape.Erasures.Num());

		for (int32 Index = 0; Index < InOutShape.Erasures.Num(); ++Index)
		{
			if (AliveFlag && !AliveFlag->load(std::memory_order_relaxed))
			{
				return false;
			}

			const FComposableCameraMeshEraseStamp& Candidate = InOutShape.Erasures[Index];
			bool bSupersededByLaterStamp = false;
			for (int32 LaterIndex = Index + 1; LaterIndex < InOutShape.Erasures.Num(); ++LaterIndex)
			{
				if (IsEraseStampStrictlyContainedBy(Candidate, InOutShape.Erasures[LaterIndex]))
				{
					bSupersededByLaterStamp = true;
					break;
				}
			}
			if (bSupersededByLaterStamp)
			{
				continue;
			}

			if (EraseShapeGeometry(InOutGeometry, InOutShape.LayerId, Candidate, false))
			{
				Retained.Add(Candidate);
			}
		}

		InOutShape.Erasures = MoveTemp(Retained);
		return true;
	}

	FVector2D SnapShapePoint(const FVector2D& Point, double GridSize)
	{
		return FMath::IsFinite(GridSize) && GridSize > 0.0
			? FVector2D(FMath::GridSnap(Point.X, GridSize), FMath::GridSnap(Point.Y, GridSize)) : Point;
	}

	void BuildRectangleOutline(const FVector2D& Start, const FVector2D& End, TArray<FVector2D>& OutOutline)
	{
		OutOutline.Reset(4);
		OutOutline.Add(Start);
		OutOutline.Add(FVector2D(End.X, Start.Y));
		OutOutline.Add(End);
		OutOutline.Add(FVector2D(Start.X, End.Y));
	}

	void BuildCircleOutline(const FVector2D& Center, double Radius, int32 Segments, TArray<FVector2D>& OutOutline)
	{
		Segments = FMath::Clamp(Segments, 12, 128);
		OutOutline.Reset(Segments);
		for (int32 Index = 0; Index < Segments; ++Index)
		{
			const double Angle = 2.0 * UE_DOUBLE_PI * Index / Segments;
			OutOutline.Add(Center + FVector2D(FMath::Cos(Angle), FMath::Sin(Angle)) * Radius);
		}
	}

	void FProjectedShapeBuild::SplitTriangle(const FTriangle& Triangle, FTriangle& First, FTriangle& Second)
	{
		const double AB = (Triangle.B - Triangle.A).SizeSquared();
		const double BC = (Triangle.C - Triangle.B).SizeSquared();
		const double CA = (Triangle.A - Triangle.C).SizeSquared();
		const int32 Depth = Triangle.RefinementDepth + 1;
		if (AB >= BC && AB >= CA)
		{
			const FVector2D Mid = (Triangle.A + Triangle.B) * 0.5;
			First = {Triangle.A, Mid, Triangle.C, Depth}; Second = {Mid, Triangle.B, Triangle.C, Depth};
		}
		else if (BC >= CA)
		{
			const FVector2D Mid = (Triangle.B + Triangle.C) * 0.5;
			First = {Triangle.B, Mid, Triangle.A, Depth}; Second = {Mid, Triangle.C, Triangle.A, Depth};
		}
		else
		{
			const FVector2D Mid = (Triangle.C + Triangle.A) * 0.5;
			First = {Triangle.C, Mid, Triangle.B, Depth}; Second = {Mid, Triangle.A, Triangle.B, Depth};
		}
	}

	void FProjectedShapeBuild::AppendEdgeSamples(const FVector2D& Start, const FVector2D& End,
		TArray<FVector, TInlineAllocator<16>>& Boundary, int32 Depth) const
	{
		const FVector2D Mid = (Start + End) * 0.5;
		const FSample* Middle = Samples.Find(Mid);
		if (Depth < MaxCachedEdgeDepth && Middle && Middle->bValid && Mid != Start && Mid != End)
		{
			AppendEdgeSamples(Start, Mid, Boundary, Depth + 1);
			AppendEdgeSamples(Mid, End, Boundary, Depth + 1);
		}
		else { Boundary.Add(Samples.FindChecked(Start).Position); }
	}

	double FProjectedShapeBuild::CachedBoundaryError(const FTriangle& Triangle, bool& bInvalid) const
	{
		double Error = 0.0;
		auto Visit = [&](auto&& Self, const FVector2D& A, const FVector2D& B, const FVector& PA, const FVector& PB, int32 Depth) -> void
		{
			const FVector2D Mid = (A + B) * 0.5;
			if (Depth >= MaxCachedEdgeDepth || Mid == A || Mid == B) { return; }
			const FSample* Sample = Samples.Find(Mid);
			if (!Sample) { return; }
			if (!Sample->bValid) { bInvalid = true; return; }
			const FVector Expected = (PA + PB) * 0.5;
			Error = FMath::Max(Error, FVector::Distance(Sample->Position, Expected));
			Self(Self, A, Mid, PA, Expected, Depth + 1);
			Self(Self, Mid, B, Expected, PB, Depth + 1);
		};
		const FVector2D Corners[] = {Triangle.A, Triangle.B, Triangle.C};
		for (int32 Edge = 0; Edge < 3; ++Edge)
		{
			Visit(Visit, Corners[Edge], Corners[(Edge + 1) % 3], Samples.FindChecked(Corners[Edge]).Position,
				Samples.FindChecked(Corners[(Edge + 1) % 3]).Position, 0);
		}
		return Error;
	}

	int32 FProjectedShapeBuild::ClassifySupport(const FSample& Sample) const
	{
		if (!Sample.bValid || Sample.Normal.IsNearlyZero()) { return INDEX_NONE; }
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const auto& Plane = Discontinuity.Planes[Side];
			if (FVector::DotProduct(Sample.Normal, Plane.Normal) >= 1.0 - 1.e-6
				&& FMath::Abs(FVector::DotProduct(Sample.Position - Plane.Position, Plane.Normal)) <= ApproximationError * 0.01)
			{ return Side; }
		}
		return INDEX_NONE;
	}

	bool FProjectedShapeBuild::BeginDiscontinuity(const FTriangle& Triangle, const FVector& ProjectionDirection)
	{
		Discontinuity = FDiscontinuityWork();
		auto& Work = Discontinuity; Work.Triangle = Triangle; Work.Axis = ProjectionDirection.GetSafeNormal();
		if (ProjectionDirection.ContainsNaN() || Work.Axis.IsNearlyZero()) { return false; }
		const FVector2D Locations[] = {Triangle.A, Triangle.B, Triangle.C, (Triangle.A + Triangle.B) * 0.5,
			(Triangle.B + Triangle.C) * 0.5, (Triangle.C + Triangle.A) * 0.5, (Triangle.A + Triangle.B + Triangle.C) / 3.0};
		int32 Planes = 0;
		for (const FVector2D& Point : Locations)
		{
			const FSample Sample = Samples.FindChecked(Point);
			if (!Sample.bValid || Sample.Normal.IsNearlyZero() || FMath::Abs(FVector::DotProduct(Sample.Normal, Work.Axis)) < 1.e-4) { return false; }
			if (ClassifySupport(Sample) == INDEX_NONE)
			{
				if (Planes == 2) { return false; }
				Work.Planes[Planes++] = {Sample.Position, Sample.Normal};
			}
		}
		if (Planes != 2) { return false; }
		for (int32 Corner = 0; Corner < 3; ++Corner) { Work.CornerSides[Corner] = ClassifySupport(Samples.FindChecked(Locations[Corner])); }
		int32 Crossings = 0;
		for (int32 Edge = 0; Edge < 3; ++Edge)
		{
			if (Work.CornerSides[Edge] == Work.CornerSides[(Edge + 1) % 3]) { continue; }
			Work.CrossingEdges[Crossings] = Edge;
			FVector2D A = Locations[Edge], B = Locations[(Edge + 1) % 3];
			// A shared dyadic edge takes the same bisection path from either leaf.
			if (A.X > B.X || (A.X == B.X && A.Y > B.Y)) { Swap(A, B); }
			Work.Starts[Crossings] = A; Work.Ends[Crossings++] = B;
		}
		bDiscontinuityActive = Crossings == 2;
		return bDiscontinuityActive;
	}

	bool FProjectedShapeBuild::ValidateSupportedBoundary(const FSupportedPatch& Patch) const
	{
		const FVector2D Line = Patch.Cuts[1] - Patch.Cuts[0];
		auto Valid = [&](const FVector2D& Point, const FSample& Sample)
		{
			if (!Sample.bValid || Sample.Normal.IsNearlyZero()) { return false; }
			for (int32 Side = 0; Side < 2; ++Side)
			{
				const auto& Plane = Patch.Planes[Side];
				if (FVector::DotProduct(Sample.Normal, Plane.Normal) < 1.0 - 1.e-6
					|| FMath::Abs(FVector::DotProduct(Sample.Position - Plane.Position, Plane.Normal)) > ApproximationError * 0.01) { continue; }
				if (Patch.DegenerateSide != INDEX_NONE)
				{
					// A zero-area face may only touch this patch at its retained point
					// or edge. A zero line sign must never admit that face everywhere.
					return Side != Patch.DegenerateSide || WithinBoundaryContact(Point, Patch.Cuts[0], Patch.Cuts[1], ApproximationError * 1.e-4);
				}
				const double Sign = Cross2D(Line, Point - Patch.Cuts[0]);
				return Sign * Patch.SideSigns[Side] >= 0.0 || FMath::Abs(Sign) <= ApproximationError * 1.e-4 * Line.Size();
			}
			return false;
		};
		auto Visit = [&](auto&& Self, const FVector2D& A, const FVector2D& B, int32 Depth) -> bool
		{
			const FVector2D Mid = (A + B) * 0.5;
			if (Depth >= MaxCachedEdgeDepth || Mid == A || Mid == B) { return true; }
			const FSample* Sample = Samples.Find(Mid);
			return !Sample || (Valid(Mid, *Sample) && Self(Self, A, Mid, Depth + 1) && Self(Self, Mid, B, Depth + 1));
		};
		const FVector2D Corners[] = {Patch.Triangle.A, Patch.Triangle.B, Patch.Triangle.C};
		for (int32 Edge = 0; Edge < 3; ++Edge)
		{
			if (!Valid(Corners[Edge], Samples.FindChecked(Corners[Edge])) || !Visit(Visit, Corners[Edge], Corners[(Edge + 1) % 3], 0)) { return false; }
		}
		return true;
	}

	bool FProjectedShapeBuild::AdvanceDiscontinuity(TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project,
		int32& Queries, int32 MaxQueries, double Started, double TimeBudgetSeconds)
	{
		auto& Work = Discontinuity;
		auto Expired = [&]() { return TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds; };
		auto Reject = [&]() { ++SkippedCount; bDiscontinuityActive = false; return true; };
		auto Read = [&](const FVector2D& Point, FSample& Sample)
		{
			if (const auto* Cached = Samples.Find(Point)) { Sample = *Cached; return true; }
			if (Queries >= MaxQueries || Expired()) { return false; }
			Sample.bValid = Project(Point, Sample.Position, Sample.Normal) && !Sample.Position.ContainsNaN();
			Sample.Normal = Sample.Normal.ContainsNaN() ? FVector::ZeroVector : Sample.Normal.GetSafeNormal();
			Samples.Add(Point, Sample); ++Queries; return true;
		};
		const double BoundaryTolerance = ApproximationError * 1.e-4;
		while (Work.EdgeIndex < 2)
		{
			if (Expired()) { return false; }
			auto& A = Work.Starts[Work.EdgeIndex]; auto& B = Work.Ends[Work.EdgeIndex];
			const FVector2D Mid = (A + B) * 0.5;
			if ((B - A).SizeSquared() <= FMath::Square(BoundaryTolerance))
			{
				FVector2D Cut = Mid;
				const FVector2D Corners[] = {Work.Triangle.A, Work.Triangle.B, Work.Triangle.C};
				const int32 Edge = Work.CrossingEdges[Work.EdgeIndex];
				// If the final bracket still ends at an original edge corner, no
				// positive-area support of that side was observed inside this bracket.
				// Keep that exact contact instead of inventing a tiny sliver beside it.
				for (int32 Endpoint : {Edge, (Edge + 1) % 3})
				{
					if (A == Corners[Endpoint] || B == Corners[Endpoint]) { Cut = Corners[Endpoint]; break; }
				}
				Work.Cuts[Work.EdgeIndex++] = Cut; Work.EdgeIterations = 0; continue;
			}
			if (Work.EdgeIterations >= MaxBoundaryIterations || Mid == A || Mid == B) { return Reject(); }
			FSample Sample;
			if (!Read(Mid, Sample)) { return false; }
			const int32 Side = ClassifySupport(Sample);
			if (Side == INDEX_NONE) { return Reject(); } // Missing collision or a third support never becomes a bridge.
			if (Side == ClassifySupport(Samples.FindChecked(A))) { A = Mid; } else { B = Mid; }
			++Work.EdgeIterations;
		}
		if (!Work.bPrepared)
		{
			const auto& T = Work.Triangle;
			const FVector2D Corners[] = {T.A, T.B, T.C};
			const FVector2D Line = Work.Cuts[1] - Work.Cuts[0];
			for (int32 Side = 0; Side < 2; ++Side)
			{
				auto& Polygon = Work.Polygons[Side];
				auto AddDistinct = [&Polygon](const FVector2D& Point)
				{ if (Polygon.IsEmpty() || Polygon.Last() != Point) { Polygon.Add(Point); } };
				for (int32 Edge = 0; Edge < 3; ++Edge)
				{
					if (Work.CornerSides[Edge] == Side) { AddDistinct(Corners[Edge]); }
					for (int32 Cut = 0; Cut < 2; ++Cut) { if (Work.CrossingEdges[Cut] == Edge) { AddDistinct(Work.Cuts[Cut]); } }
				}
				if (Polygon.Num() > 1 && Polygon[0] == Polygon.Last()) { Polygon.Pop(EAllowShrinking::No); }
				if (Polygon.Num() < 3)
				{
					if (Work.DegenerateSide != INDEX_NONE) { return Reject(); }
					Work.DegenerateSide = Side;
				}
			}
			double SideSigns[2] = {};
			for (int32 Corner = 0; Corner < 3; ++Corner)
			{ SideSigns[Work.CornerSides[Corner]] += Cross2D(Line, Corners[Corner] - Work.Cuts[0]); }
			if (Work.DegenerateSide == INDEX_NONE && (Line.SizeSquared() == 0.0 || SideSigns[0] * SideSigns[1] >= 0.0)) { return Reject(); }
			const FVector2D Locations[] = {T.A, T.B, T.C, (T.A + T.B) * 0.5, (T.B + T.C) * 0.5,
				(T.C + T.A) * 0.5, (T.A + T.B + T.C) / 3.0};
			for (const auto& Point : Locations)
			{
				const int32 Side = ClassifySupport(Samples.FindChecked(Point));
				if (Side == INDEX_NONE) { return Reject(); }
				if (Work.DegenerateSide != INDEX_NONE)
				{
					if (Side == Work.DegenerateSide && !WithinBoundaryContact(Point, Work.Cuts[0], Work.Cuts[1], BoundaryTolerance)) { return Reject(); }
					continue;
				}
				const double Sign = Cross2D(Line, Point - Work.Cuts[0]);
				if (Sign * SideSigns[Side] < 0.0 && FMath::Abs(Sign) > BoundaryTolerance * Line.Size()) { return Reject(); }
			}
			for (int32 Side = 0; Side < 2; ++Side)
			{
				auto& Polygon = Work.Polygons[Side];
				if (Side == Work.DegenerateSide) { continue; }
				FVector2D Center = FVector2D::ZeroVector;
				for (const auto& Point : Polygon) { Center += Point; }
				Center /= Polygon.Num(); Work.Probes.Add({Center, Side});
				for (const auto& Point : Polygon) { Work.Probes.Add({(Center + Point) * 0.5, Side}); }
				// Validate both faces close to the inferred straight seam, not just their corners.
				for (double Fraction : {0.25, 0.5, 0.75})
				{
					const FVector2D OnSeam = FMath::Lerp(Work.Cuts[0], Work.Cuts[1], Fraction);
					// In a thin polygon, motion toward its centroid can be almost
					// parallel to the seam. Bound the perpendicular inset instead.
					const double Distance = Line.SizeSquared() > 0.0
						? FMath::Abs(Cross2D(Line, Center - OnSeam)) / Line.Size() : (Center - OnSeam).Size();
					if (Distance <= 0.0) { return Reject(); }
					// A nonzero thin face still needs actual probes, but those probes
					// must stay inside its own available width. Point contacts use a radial inset.
					Work.Probes.Add({FMath::Lerp(OnSeam, Center, FMath::Min(0.5, BoundaryTolerance * 8.0 / Distance)), Side});
				}
			}
			Work.bPrepared = true;
		}
		while (Work.ProbeIndex < Work.Probes.Num())
		{
			if (Expired()) { return false; }
			const auto Probe = Work.Probes[Work.ProbeIndex]; FSample Sample;
			if (!Read(Probe.Point, Sample)) { return false; }
			if (ClassifySupport(Sample) != Probe.Side) { return Reject(); }
			++Work.ProbeIndex;
		}
		const auto& T = Work.Triangle;
		const FVector PA = Samples.FindChecked(T.A).Position, PB = Samples.FindChecked(T.B).Position, PC = Samples.FindChecked(T.C).Position;
		const double Area2 = Cross2D(T.B - T.A, T.C - T.A);
		auto PositionOnPlane = [&](const FVector2D& Point, const FSupportPlane& Plane)
		{
			const double B = Cross2D(Point - T.A, T.C - T.A) / Area2;
			const double C = Cross2D(T.B - T.A, Point - T.A) / Area2;
			const FVector Position = PA + (PB - PA) * B + (PC - PA) * C;
			return Position + Work.Axis * (FVector::DotProduct(Plane.Position - Position, Plane.Normal) / FVector::DotProduct(Work.Axis, Plane.Normal));
		};
		const int32 Added = FMath::Max(Work.Polygons[0].Num() - 2, 0) + FMath::Max(Work.Polygons[1].Num() - 2, 0);
		if (SupportedTriangles.Num() + Completed.Num() + Added > TriangleLimit)
		{ Result = EShapeBuildResult::TooComplex; bFinished = true; bDiscontinuityActive = false; return true; }
		auto& Patch = SupportedPatches.AddDefaulted_GetRef(); Patch.Triangle = T;
		Patch.FirstTriangle = SupportedTriangles.Num(); Patch.TriangleCount = Added; Patch.DegenerateSide = Work.DegenerateSide;
		for (int32 Side = 0; Side < 2; ++Side) { Patch.Planes[Side] = Work.Planes[Side]; Patch.Cuts[Side] = Work.Cuts[Side]; }
		const FVector2D Corners[] = {T.A, T.B, T.C};
		for (int32 Corner = 0; Corner < 3; ++Corner)
		{ Patch.SideSigns[Work.CornerSides[Corner]] += Cross2D(Work.Cuts[1] - Work.Cuts[0], Corners[Corner] - Work.Cuts[0]); }
		for (int32 Side = 0; Side < 2; ++Side)
		{
			const auto& Polygon = Work.Polygons[Side];
			for (int32 Index = 1; Index + 1 < Polygon.Num(); ++Index)
			{
				SupportedTriangles.Add({PositionOnPlane(Polygon[0], Work.Planes[Side]),
					PositionOnPlane(Polygon[Index], Work.Planes[Side]), PositionOnPlane(Polygon[Index + 1], Work.Planes[Side])});
			}
		}
		bDiscontinuityActive = false; return true;
	}

	EShapeBuildResult FProjectedShapeBuild::Begin(TConstArrayView<FVector2D> Outline, double SampleSpacing, const FGuid& LayerId,
		int32 MaxTriangles, double SurfaceErrorTolerance)
	{
		Points.Reset(); OutlineIndices.Reset(); Leaves.Reset(); Completed.Reset(); SupportedTriangles.Reset(); SupportedPatches.Reset(); Samples.Reset(); Data.Reset();
		LeafIndex = EmissionIndex = SampleIndex = SkippedCount = ValidSampleCount = 0;
		SupportEmissionIndex = RecheckIndex = SupportRecheckIndex = 0; bDiscontinuityActive = false; Discontinuity = FDiscontinuityWork();
		TriangleLimit = FMath::Clamp(MaxTriangles, 1, MaxShapeTriangles);
		ApproximationError = SurfaceErrorTolerance;
		bLeafValid = true; bFinished = true;
		Result = EShapeBuildResult::InvalidOutline;
		Layer = LayerId;
		if (!LayerId.IsValid() || !FMath::IsFinite(SampleSpacing) || SampleSpacing < 10.0
			|| !FMath::IsFinite(ApproximationError) || ApproximationError <= 0.0 || !PrepareOutline(Outline, Points))
		{
			return EShapeBuildResult::InvalidOutline;
		}
		TArray<UE::Geometry::FIndex3i> Triangles;
		TriangulatePreparedOutline(Points, Triangles);
		if (Triangles.Num() != Points.Num() - 2) { return EShapeBuildResult::InvalidOutline; }
		TArray<FTriangle> Pending;
		for (const UE::Geometry::FIndex3i& Triangle : Triangles)
		{
			const FTriangle Candidate{Points[Triangle.A], Points[Triangle.B], Points[Triangle.C]};
			if (Cross2D(Candidate.B - Candidate.A, Candidate.C - Candidate.A) <= 0.0) { return EShapeBuildResult::InvalidOutline; }
			Pending.Add(Candidate);
			OutlineIndices.Append({Triangle.A, Triangle.B, Triangle.C});
		}
		const double MaxEdgeSquared = FMath::Square(SampleSpacing);
		while (!Pending.IsEmpty())
		{
			const FTriangle Triangle = Pending.Pop(EAllowShrinking::No);
			const double AB = (Triangle.B - Triangle.A).SizeSquared();
			const double BC = (Triangle.C - Triangle.B).SizeSquared();
			const double CA = (Triangle.A - Triangle.C).SizeSquared();
			if (FMath::Max3(AB, BC, CA) > MaxEdgeSquared)
			{
				FTriangle First, Second;
				SplitTriangle(Triangle, First, Second);
				Pending.Add(First); Pending.Add(Second);
			}
			else
			{
				Leaves.Add({Triangle.A, Triangle.B, Triangle.C});
			}
			if (Leaves.Num() + Pending.Num() > TriangleLimit) { Result = EShapeBuildResult::TooComplex; return Result; }
		}
		// Density is bounded before the first collision query; release creates only
		// the small outline preview. Projection resumes under a per-frame budget.
		Data.Vertices.Reserve(Leaves.Num() * 3); Data.Indices.Reserve(Leaves.Num() * 3);
		Data.TriangleLayerIds.Reserve(Leaves.Num()); Samples.Reserve(Leaves.Num() * 3);
		Result = EShapeBuildResult::Success; bFinished = false;
		return Result;
	}

	bool FProjectedShapeBuild::Advance(TFunctionRef<bool(const FVector2D&, FVector&)> Project, int32 MaxQueries, double TimeBudgetSeconds)
	{
		return AdvanceWithNormals([&](const FVector2D& Point, FVector& Position, FVector& Normal)
		{ Normal = FVector::ZeroVector; return Project(Point, Position); }, MaxQueries, TimeBudgetSeconds);
	}

	bool FProjectedShapeBuild::AdvanceWithNormals(TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project,
		int32 MaxQueries, double TimeBudgetSeconds, const FVector& ProjectionDirection)
	{
		if (bFinished || MaxQueries <= 0) { return bFinished; }
		const double Started = FPlatformTime::Seconds();
		int32 Queries = 0;
		if (LeafIndex < Leaves.Num()) { RecheckIndex = 0; }
		for (;;)
		{
			while (LeafIndex < Leaves.Num())
			{
				if (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds) { return false; }
				if (bDiscontinuityActive)
				{
					if (!AdvanceDiscontinuity(Project, Queries, MaxQueries, Started, TimeBudgetSeconds)) { return false; }
					if (bFinished) { return true; }
					++LeafIndex; SampleIndex = ValidSampleCount = 0; bLeafValid = true; continue;
				}
				const FTriangle Triangle = Leaves[LeafIndex];
				const FVector2D Locations[] = {Triangle.A, Triangle.B, Triangle.C,
					(Triangle.A + Triangle.B) * 0.5, (Triangle.B + Triangle.C) * 0.5,
					(Triangle.C + Triangle.A) * 0.5, (Triangle.A + Triangle.B + Triangle.C) / 3.0};
				const FVector2D& Point = Locations[SampleIndex];
				FSample Sample;
				if (const FSample* Existing = Samples.Find(Point)) { Sample = *Existing; }
				else
				{
					if (Queries >= MaxQueries) { return false; }
					Sample.bValid = Project(Point, Sample.Position, Sample.Normal) && !Sample.Position.ContainsNaN();
					Sample.Normal = Sample.Normal.ContainsNaN() ? FVector::ZeroVector : Sample.Normal.GetSafeNormal();
					Samples.Add(Point, Sample); ++Queries;
				}
				bLeafValid &= Sample.bValid;
				ValidSampleCount += Sample.bValid ? 1 : 0;
				CurrentVertices[SampleIndex] = Sample.Position;
				++SampleIndex;
				if (SampleIndex < static_cast<int32>(UE_ARRAY_COUNT(Locations))) { continue; }
				double Error = 0.0;
				if (bLeafValid)
				{
					for (int32 Edge = 0; Edge < 3; ++Edge)
					{
						Error = FMath::Max(Error, FVector::Distance(CurrentVertices[3 + Edge],
							(CurrentVertices[Edge] + CurrentVertices[(Edge + 1) % 3]) * 0.5));
					}
					Error = FMath::Max(Error, FVector::Distance(CurrentVertices[6],
						(CurrentVertices[0] + CurrentVertices[1] + CurrentVertices[2]) / 3.0));
					bool bInvalidBoundary = false;
					Error = FMath::Max(Error, CachedBoundaryError(Triangle, bInvalidBoundary));
					bLeafValid &= !bInvalidBoundary;
				}
				const double LongestEdgeSquared = FMath::Max3((Triangle.B - Triangle.A).SizeSquared(),
					(Triangle.C - Triangle.B).SizeSquared(), (Triangle.A - Triangle.C).SizeSquared());
				const double MinimumEdge = (bLeafValid ? MinimumRefinementEdge : MissingSurfaceRefinementEdge) * ApproximationError;
				if ((bLeafValid ? Error > ApproximationError : ValidSampleCount > 0)
					&& LongestEdgeSquared > FMath::Square(MinimumEdge) && Triangle.RefinementDepth < MaxRefinementDepth)
				{
					if (Leaves.Num() + 2 > TriangleLimit * 2)
					{
						Result = EShapeBuildResult::TooComplex; bFinished = true; return true;
					}
					FTriangle First, Second;
					SplitTriangle(Triangle, First, Second);
					Leaves.Add(First); Leaves.Add(Second);
				}
				else if (bLeafValid && Error <= ApproximationError) { Completed.Add(Triangle); }
				else if (bLeafValid && BeginDiscontinuity(Triangle, ProjectionDirection)) { continue; }
				else { ++SkippedCount; }
				++LeafIndex; SampleIndex = ValidSampleCount = 0; bLeafValid = true;
			}
			// A later step search can discover a different face on an earlier leaf's
			// edge. Revisit it before emission; blindly fanning those new samples bridges the step.
			bool bRequeued = false;
			while (RecheckIndex < Completed.Num())
			{
				if (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds) { return false; }
				bool bInvalid = false;
				if (CachedBoundaryError(Completed[RecheckIndex], bInvalid) > ApproximationError || bInvalid)
				{
					if (Leaves.Num() + 1 > TriangleLimit * 2) { Result = EShapeBuildResult::TooComplex; bFinished = true; return true; }
					Leaves.Add(Completed[RecheckIndex]); Completed.RemoveAt(RecheckIndex, 1, EAllowShrinking::No); bRequeued = true;
				}
				else { ++RecheckIndex; }
			}
			if (!bRequeued) { break; }
			RecheckIndex = 0;
		}
		while (SupportRecheckIndex < SupportedPatches.Num())
		{
			if (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds) { return false; }
			const auto& Patch = SupportedPatches[SupportRecheckIndex++];
			if (!ValidateSupportedBoundary(Patch))
			{
				++SkippedCount;
				for (int32 Index = 0; Index < Patch.TriangleCount; ++Index) { SupportedTriangles[Patch.FirstTriangle + Index].bValid = false; }
			}
		}
		// Emit only after all refinement samples are known. Both sides of a shared
		// edge use every cached midpoint, avoiding curved-surface T-junction cracks.
		while (EmissionIndex < Completed.Num())
		{
			if (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds) { return false; }
			const FTriangle& Triangle = Completed[EmissionIndex++];
			TArray<FVector, TInlineAllocator<16>> Boundary;
			AppendEdgeSamples(Triangle.A, Triangle.B, Boundary);
			AppendEdgeSamples(Triangle.B, Triangle.C, Boundary);
			AppendEdgeSamples(Triangle.C, Triangle.A, Boundary);
			const FVector Center = Samples.FindChecked((Triangle.A + Triangle.B + Triangle.C) / 3.0).Position;
			const FVector Corners[] = {Samples.FindChecked(Triangle.A).Position,
				Samples.FindChecked(Triangle.B).Position, Samples.FindChecked(Triangle.C).Position};
			const FVector Normal = FVector::CrossProduct(Corners[1] - Corners[0], Corners[2] - Corners[0]).GetSafeNormal();
			bool bPlanar = !Normal.IsNearlyZero() && FMath::Abs(FVector::DotProduct(Center - Corners[0], Normal)) <= 1.e-6;
			for (const FVector& Vertex : Boundary) { bPlanar &= FMath::Abs(FVector::DotProduct(Vertex - Corners[0], Normal)) <= 1.e-6; }
			const int32 AddedTriangles = bPlanar ? 1 : Boundary.Num();
			if (Data.TriangleLayerIds.Num() + AddedTriangles > TriangleLimit)
			{
				Result = EShapeBuildResult::TooComplex; bFinished = true; return true;
			}
			if (bPlanar)
			{
				const int32 Base = Data.Vertices.Num();
				for (const FVector& Corner : Corners) { Data.Vertices.Add(FVector3f(Corner)); }
				Data.Indices.Append({Base, Base + 1, Base + 2}); Data.TriangleLayerIds.Add(Layer);
			}
			else
			{
				const int32 Base = Data.Vertices.Add(FVector3f(Center));
				for (const FVector& Vertex : Boundary) { Data.Vertices.Add(FVector3f(Vertex)); }
				for (int32 Edge = 0; Edge < Boundary.Num(); ++Edge)
				{
					Data.Indices.Append({Base, Base + Edge + 1, Base + (Edge + 1) % Boundary.Num() + 1});
					Data.TriangleLayerIds.Add(Layer);
				}
			}
		}
		while (SupportEmissionIndex < SupportedTriangles.Num())
		{
			if (TimeBudgetSeconds > 0.0 && FPlatformTime::Seconds() - Started >= TimeBudgetSeconds) { return false; }
			const auto& Triangle = SupportedTriangles[SupportEmissionIndex++];
			if (!Triangle.bValid) { continue; }
			if (Data.TriangleLayerIds.Num() >= TriangleLimit) { Result = EShapeBuildResult::TooComplex; bFinished = true; return true; }
			const int32 Base = Data.Vertices.Num();
			Data.Vertices.Append({FVector3f(Triangle.A), FVector3f(Triangle.B), FVector3f(Triangle.C)});
			Data.Indices.Append({Base, Base + 1, Base + 2}); Data.TriangleLayerIds.Add(Layer);
		}
		bFinished = true;
		Result = Data.Indices.IsEmpty() ? EShapeBuildResult::NoSurface
			: SkippedCount > 0 ? EShapeBuildResult::PartialSurface : EShapeBuildResult::Success;
		return true;
	}

	EShapeBuildResult BuildProjectedShape(TConstArrayView<FVector2D> Outline, double SampleSpacing,
		const FGuid& LayerId, TFunctionRef<bool(const FVector2D&, FVector&)> Project,
		FComposableCameraMeshSurfaceAuthoringData& OutData, int32 MaxTriangles, double SurfaceErrorTolerance)
	{
		FProjectedShapeBuild Build;
		const EShapeBuildResult Started = Build.Begin(Outline, SampleSpacing, LayerId, MaxTriangles, SurfaceErrorTolerance);
		if (Started != EShapeBuildResult::Success) { return Started; }
		Build.Advance(Project, MAX_int32);
		const EShapeBuildResult Result = Build.GetResult();
		if (Result == EShapeBuildResult::Success || Result == EShapeBuildResult::PartialSurface) { OutData = Build.TakeData(); }
		return Result;
	}

	EShapeBuildResult BuildProjectedShapeWithNormals(TConstArrayView<FVector2D> Outline, double SampleSpacing,
		const FGuid& LayerId, TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project,
		FComposableCameraMeshSurfaceAuthoringData& OutData, int32 MaxTriangles, double SurfaceErrorTolerance, const FVector& ProjectionDirection)
	{
		FProjectedShapeBuild Build;
		const EShapeBuildResult Started = Build.Begin(Outline, SampleSpacing, LayerId, MaxTriangles, SurfaceErrorTolerance);
		if (Started != EShapeBuildResult::Success) { return Started; }
		Build.AdvanceWithNormals(Project, MAX_int32, 0.0, ProjectionDirection);
		const EShapeBuildResult Result = Build.GetResult();
		if (Result == EShapeBuildResult::Success || Result == EShapeBuildResult::PartialSurface) { OutData = Build.TakeData(); }
		return Result;
	}
}
