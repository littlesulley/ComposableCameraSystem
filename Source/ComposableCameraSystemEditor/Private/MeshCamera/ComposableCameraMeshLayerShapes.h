// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "MeshCamera/ComposableCameraMeshSurfaceTypes.h"
#include "Templates/Function.h"
#include <atomic>

struct FComposableCameraMeshSurfaceAuthoringData;
struct FComposableCameraMeshAuthoredShape;
struct FComposableCameraMeshEraseStamp;

namespace UE::ComposableCamera::MeshEditor
{
	class FMeshLayerAuthoringIndex;
	enum class EShapeBuildResult : uint8
	{
		Success,
		PartialSurface,
		InvalidOutline,
		TooComplex,
		NoSurface
	};

	struct FEraseGeometryStats
	{
		int32 ConsideredTriangles = 0;
		int32 ClippedTriangles = 0;
		int32 RejectedTriangles = 0;
		/** Safely inside the prism: removed without per-plane polygon splitting. Included in ClippedTriangles. */
		int32 InteriorTriangles = 0;
	};

	/** Same exact prism subtraction, resumable between original candidate triangles. No source may change between advances. */
	class FEraseGeometryBuild
	{
	public:
		/** False for invalid input or an empty candidate set; neither case mutates source. */
		bool Begin(const FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId,
			const FComposableCameraMeshEraseStamp& Stamp, bool bRememberForShapes,
			FMeshLayerAuthoringIndex* SourceIndex = nullptr, bool bInFreehandOnly = false);
		bool Advance(FComposableCameraMeshSurfaceAuthoringData& Data, FMeshLayerAuthoringIndex* SourceIndex = nullptr,
			int32 MaxTriangles = MAX_int32, double TimeBudgetSeconds = 0.0);
		bool HasChanged() const { return bChanged; }
		const FBox2D& GetChangedBounds() const { return ChangedBounds; }
		const FEraseGeometryStats& GetStats() const { return Stats; }
	private:
		struct FCutPlane { FVector Normal; double Limit; };
		struct FPendingFragmentGroup
		{
			int32 OriginalTriangle = 0;
			FGuid Layer;
			FGuid Owner;
			TArray<FVector3f> Vertices;
		};
		TArray<FCutPlane, TInlineAllocator<34>> Planes;
		TArray<int32> Candidates;
		TArray<FPendingFragmentGroup> PendingFragments;
		TSet<FGuid> ErasedShapes, AlreadyErasedShapes;
		FComposableCameraMeshEraseStamp EraseStamp;
		FGuid EraseLayer;
		FBox2D ChangedBounds = FBox2D(ForceInit);
		FEraseGeometryStats Stats;
		int32 OriginalTriangleCount = 0, WorkIndex = 0;
		bool bIndexed = false, bHasShapeIds = false, bRemember = false, bFreehandOnly = false, bChanged = false, bFinished = true;
	};

	/** Resumable projection. Collision callbacks run only on the caller's thread. */
	class FProjectedShapeBuild
	{
	public:
		EShapeBuildResult Begin(TConstArrayView<FVector2D> Outline, double SampleSpacing, const FGuid& LayerId,
			int32 MaxTriangles = 16384, double SurfaceErrorTolerance = 1.0);
		bool Advance(TFunctionRef<bool(const FVector2D&, FVector&)> Project, int32 MaxQueries, double TimeBudgetSeconds = 0.0);
		/** Normals and projection direction use the same output frame as Position. Enables bounded planar step splitting. */
		bool AdvanceWithNormals(TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project, int32 MaxQueries,
			double TimeBudgetSeconds = 0.0, const FVector& ProjectionDirection = FVector::UpVector);
		bool IsFinished() const { return bFinished; }
		EShapeBuildResult GetResult() const { return Result; }
		FComposableCameraMeshSurfaceAuthoringData TakeData() { return MoveTemp(Data); }
		TConstArrayView<FVector2D> GetOutline() const { return Points; }
		TConstArrayView<int32> GetOutlineIndices() const { return OutlineIndices; }
	private:
		struct FTriangle { FVector2D A, B, C; int32 RefinementDepth = 0; };
		struct FSample { FVector Position = FVector::ZeroVector, Normal = FVector::ZeroVector; bool bValid = false; };
		struct FSupportPlane { FVector Position = FVector::ZeroVector, Normal = FVector::ZeroVector; };
		struct FSupportTriangle { FVector A, B, C; bool bValid = true; };
		struct FSupportedPatch
		{
			FTriangle Triangle;
			FSupportPlane Planes[2];
			FVector2D Cuts[2];
			double SideSigns[2] = {};
			int32 DegenerateSide = INDEX_NONE;
			int32 FirstTriangle = 0, TriangleCount = 0;
		};
		struct FSupportProbe { FVector2D Point; int32 Side = 0; };
		struct FDiscontinuityWork
		{
			FTriangle Triangle;
			FSupportPlane Planes[2];
			FVector Axis = FVector::UpVector;
			int32 CornerSides[3] = {}, CrossingEdges[2] = {};
			FVector2D Starts[2], Ends[2], Cuts[2];
			TArray<FVector2D, TInlineAllocator<4>> Polygons[2];
			TArray<FSupportProbe, TInlineAllocator<20>> Probes;
			int32 EdgeIndex = 0, EdgeIterations = 0, ProbeIndex = 0;
			int32 DegenerateSide = INDEX_NONE;
			bool bPrepared = false;
		};
		static void SplitTriangle(const FTriangle& Triangle, FTriangle& First, FTriangle& Second);
		void AppendEdgeSamples(const FVector2D& Start, const FVector2D& End, TArray<FVector, TInlineAllocator<16>>& Boundary, int32 Depth = 0) const;
		double CachedBoundaryError(const FTriangle& Triangle, bool& bInvalid) const;
		bool BeginDiscontinuity(const FTriangle& Triangle, const FVector& ProjectionDirection);
		int32 ClassifySupport(const FSample& Sample) const;
		bool ValidateSupportedBoundary(const FSupportedPatch& Patch) const;
		bool AdvanceDiscontinuity(TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project,
			int32& Queries, int32 MaxQueries, double Started, double TimeBudgetSeconds);
		TArray<FVector2D> Points;
		TArray<int32> OutlineIndices;
		TArray<FTriangle> Leaves;
		TArray<FTriangle> Completed;
		TArray<FSupportTriangle> SupportedTriangles;
		TArray<FSupportedPatch> SupportedPatches;
		TMap<FVector2D, FSample> Samples;
		FDiscontinuityWork Discontinuity;
		FComposableCameraMeshSurfaceAuthoringData Data;
		FGuid Layer;
		FVector CurrentVertices[7] = {};
		int32 LeafIndex = 0;
		int32 EmissionIndex = 0;
		int32 SupportEmissionIndex = 0, RecheckIndex = 0, SupportRecheckIndex = 0;
		int32 SampleIndex = 0;
		int32 SkippedCount = 0;
		int32 ValidSampleCount = 0;
		int32 TriangleLimit = 16384;
		double ApproximationError = 1.0;
		bool bLeafValid = true;
		bool bDiscontinuityActive = false;
		bool bFinished = true;
		EShapeBuildResult Result = EShapeBuildResult::InvalidOutline;
	};

	FVector2D SnapShapePoint(const FVector2D& Point, double GridSize);
	void BuildRectangleOutline(const FVector2D& Start, const FVector2D& End, TArray<FVector2D>& OutOutline);
	void BuildCircleOutline(const FVector2D& Center, double Radius, int32 Segments, TArray<FVector2D>& OutOutline);
	void BuildShapeOutline(const FComposableCameraMeshAuthoredShape& Shape, TArray<FVector2D>& OutOutline);
	FVector ShapePlanePosition(const FComposableCameraMeshAuthoredShape& Shape, const FVector2D& Point);
	FVector SampleShapeSurfacePosition(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		const FComposableCameraMeshAuthoredShape& Shape,
		TConstArrayView<int32> ShapeTriangles,
		const FVector2D& Point);
	void AppendShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FComposableCameraMeshSurfaceAuthoringData& Added, const FGuid& ShapeId);
	void RemoveShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& ShapeId);
	FGuid FindShapeOnRay(const FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId, const FVector& Origin, const FVector& Direction);
	FGuid FindShapeOnRayAcrossLayers(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FVector& Origin,
		const FVector& Direction,
		FGuid* OutLayerId = nullptr);
	FGuid FindLayerTriangleOnRay(
		const FComposableCameraMeshSurfaceAuthoringData& Data,
		TConstArrayView<FComposableCameraMeshLayerDefinition> Layers,
		const FVector& Origin,
		const FVector& Direction,
		bool* bOutIsFreehand = nullptr);

	/** Convex-prism subtraction, preserving interpolated heights and triangle ownership. */
	bool EraseShapeGeometry(FComposableCameraMeshSurfaceAuthoringData& Data, const FGuid& LayerId,
		const FComposableCameraMeshEraseStamp& Stamp, bool bRememberForShapes = true,
		FEraseGeometryStats* OutStats = nullptr, FBox2D* OutChangedBounds = nullptr,
		FMeshLayerAuthoringIndex* SourceIndex = nullptr, bool bFreehandOnly = false);

	/** Replays retained Shape.Erasures onto rebuilt Shape geometry while pruning stamps superseded by a later enclosing stamp or disjoint from the rebuilt Shape. Returns false only if cancelled via AliveFlag. */
	bool ReplayAndPruneShapeErasures(
		FComposableCameraMeshAuthoredShape& InOutShape,
		FComposableCameraMeshSurfaceAuthoringData& InOutGeometry,
		const std::atomic<bool>* AliveFlag = nullptr);

	/** Authoring work only. Project returns output-frame coordinates; error tolerance uses those units. Failures preserve OutData. */
	EShapeBuildResult BuildProjectedShape(
		TConstArrayView<FVector2D> Outline,
		double SampleSpacing,
		const FGuid& LayerId,
		TFunctionRef<bool(const FVector2D&, FVector&)> Project,
		FComposableCameraMeshSurfaceAuthoringData& OutData, int32 MaxTriangles = 16384, double SurfaceErrorTolerance = 1.0);
	EShapeBuildResult BuildProjectedShapeWithNormals(
		TConstArrayView<FVector2D> Outline, double SampleSpacing, const FGuid& LayerId,
		TFunctionRef<bool(const FVector2D&, FVector&, FVector&)> Project,
		FComposableCameraMeshSurfaceAuthoringData& OutData, int32 MaxTriangles = 16384,
		double SurfaceErrorTolerance = 1.0, const FVector& ProjectionDirection = FVector::UpVector);
}
