// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Async/Mutex.h"
#include "Async/UniqueLock.h"
#include "Containers/BitArray.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "Nodes/ComposableCameraNodePinTypes.h"

class FProperty;
class FReferenceCollector;

/**
 * Pre-folded per-frame input-pin copy instruction.
 *
 * Built once when UComposableCameraTypeAsset compiles its layout:
 *   Wired / Variable-Get > Exposed Parameter > Per-Instance Default Override.
 * Pins with none of those three sources emit NO instruction at all (the node
 * keeps its duplicated template UPROPERTY value with zero per-frame work).
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraCompiledPinCopyOp
{
	int32 SourceDataOffset = INDEX_NONE;
	int32 DestPropertyOffset = 0;
	int32 ByteSize = 0;
	EComposableCameraPinType PinType = EComposableCameraPinType::Float;
	/** Destination integer width in bytes (1, 2, 4, or 8) when PinType == Enum. */
	uint8 EnumDestWidth = 0;
	/** True when PinType == Bool and BackingProperty is a native C++ bool (false for uint8 : 1 bitfields). */
	bool bIsNativeBool = true;
	FName PinName;
	const FProperty* BackingProperty = nullptr;
};

/**
 * Pre-resolved output-pin slot descriptor for O(1) SetOutputPinValue writes
 * without per-frame TMap hashing in OutputPinOffsets or SlotShapes.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraCompiledOutputPinSlot
{
	FName PinName;
	int32 Offset = INDEX_NONE;
	int32 ByteSize = 0;
	EComposableCameraPinType PinType = EComposableCameraPinType::Float;
};

/** Contiguous slice indices into FComposableCameraCompiledLayout's flat op arrays for one runtime node. */
struct FComposableCameraCompiledNodeSpan
{
	int32 PinCopyOpStart = 0;
	int32 PinCopyOpCount = 0;
	int32 OutputPinStart = 0;
	int32 OutputPinCount = 0;
	/** Class-chain layout hash captured when this span's PinCopyOps were compiled. */
	uint64 CompiledClassChainLayoutHash = 0;
};

struct FComposableCameraCompiledFloatInput
{
	int32 DataOffset = INDEX_NONE;
	float Constant = 0.f;

	FORCEINLINE float Read(const uint8* StorageData, int32 StorageSize) const
	{
		if (DataOffset >= 0 && StorageSize - DataOffset >= static_cast<int32>(sizeof(float)))
		{
			float Value = 0.f;
			FMemory::Memcpy(&Value, StorageData + DataOffset, sizeof(float));
			return Value;
		}
		return Constant;
	}
};

struct FComposableCameraCompiledDoubleInput
{
	int32 DataOffset = INDEX_NONE;
	double Constant = 0.0;

	FORCEINLINE double Read(const uint8* StorageData, int32 StorageSize) const
	{
		if (DataOffset >= 0 && StorageSize - DataOffset >= static_cast<int32>(sizeof(double)))
		{
			double Value = 0.0;
			FMemory::Memcpy(&Value, StorageData + DataOffset, sizeof(double));
			return Value;
		}
		return Constant;
	}
};

struct FComposableCameraCompiledBoolInput
{
	int32 DataOffset = INDEX_NONE;
	bool bConstant = false;

	FORCEINLINE bool Read(const uint8* StorageData, int32 StorageSize) const
	{
		if (DataOffset >= 0 && StorageSize - DataOffset >= static_cast<int32>(sizeof(bool)))
		{
			uint8 RawByte = 0;
			FMemory::Memcpy(&RawByte, StorageData + DataOffset, sizeof(uint8));
			return RawByte != 0;
		}
		return bConstant;
	}
};

struct FComposableCameraCompiledInt64Input
{
	int32 DataOffset = INDEX_NONE;
	int64 Constant = 0;

	FORCEINLINE int64 Read(const uint8* StorageData, int32 StorageSize) const
	{
		if (DataOffset >= 0 && StorageSize - DataOffset >= static_cast<int32>(sizeof(int64)))
		{
			int64 Value = 0;
			FMemory::Memcpy(&Value, StorageData + DataOffset, sizeof(int64));
			return Value;
		}
		return Constant;
	}
};

struct FComposableCameraCompiledVectorInput
{
	int32 DataOffset = INDEX_NONE;
	FVector Constant = FVector::ZeroVector;

	FORCEINLINE FVector Read(const uint8* StorageData, int32 StorageSize) const
	{
		if (DataOffset >= 0 && StorageSize - DataOffset >= static_cast<int32>(sizeof(FVector)))
		{
			FVector Value = FVector::ZeroVector;
			FMemory::Memcpy(&Value, StorageData + DataOffset, sizeof(FVector));
			return Value;
		}
		return Constant;
	}
};

enum class EComposableCameraCompiledStepKind : uint8
{
	CameraNode,
	CopyPodSlot,
	CopyActorSlot,
	CopyObjectSlot,
	CopyStructSlot,
	MathScalar,
	MathClamp,
	MathRemap,
	MathLerp,
	MathSelect,
	MathFloatToDouble,
	MathDoubleToFloat,
	MathCompare,
	MathBooleanLogic,
	MathVector,
	MathMakeVector,
	MathBreakVector,
};

/**
 * Pure POD inline math operator lowered from stateless math camera nodes
 * (Scalar, Clamp, Remap, Lerp, Select, FloatToDouble, DoubleToFloat, Compare,
 * BooleanLogic, Vector, MakeVector, BreakVector).
 * Executes directly on RuntimeDataBlock::Storage without touching UObjects or TMap lookups.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraCompiledMathPayload
{
	int32 ResultOffset = INDEX_NONE;
	int32 ResultOffset1 = INDEX_NONE;
	int32 ResultOffset2 = INDEX_NONE;
	FComposableCameraCompiledFloatInput Float0;
	FComposableCameraCompiledFloatInput Float1;
	FComposableCameraCompiledFloatInput Float2;
	FComposableCameraCompiledFloatInput Float3;
	FComposableCameraCompiledFloatInput Float4;
	FComposableCameraCompiledDoubleInput Double0;
	FComposableCameraCompiledBoolInput Bool0;
	FComposableCameraCompiledBoolInput Bool1;
	FComposableCameraCompiledInt64Input Int0;
	FComposableCameraCompiledVectorInput Vec0;
	FComposableCameraCompiledVectorInput Vec1;

	static FORCEINLINE void WriteFloatAtOffset(uint8* StorageData, int32 StorageSize, int32 Offset, float Value)
	{
		if (Offset >= 0 && StorageSize - Offset >= static_cast<int32>(sizeof(float)))
		{
			const float SafeValue = FMath::IsFinite(Value) ? Value : 0.f;
			FMemory::Memcpy(StorageData + Offset, &SafeValue, sizeof(float));
		}
	}

	FORCEINLINE void WriteFloatResult(uint8* StorageData, int32 StorageSize, float Value) const
	{
		WriteFloatAtOffset(StorageData, StorageSize, ResultOffset, Value);
	}

	FORCEINLINE void WriteBoolResult(uint8* StorageData, int32 StorageSize, bool bValue) const
	{
		if (ResultOffset >= 0 && StorageSize - ResultOffset >= static_cast<int32>(sizeof(uint8)))
		{
			const uint8 RawByte = bValue ? 1 : 0;
			FMemory::Memcpy(StorageData + ResultOffset, &RawByte, sizeof(uint8));
		}
	}

	FORCEINLINE void WriteVectorResult(uint8* StorageData, int32 StorageSize, const FVector& Value) const
	{
		if (ResultOffset >= 0 && StorageSize - ResultOffset >= static_cast<int32>(sizeof(FVector)))
		{
			const FVector SafeVec = Value.ContainsNaN() ? FVector::ZeroVector : Value;
			FMemory::Memcpy(StorageData + ResultOffset, &SafeVec, sizeof(FVector));
		}
	}

	void Execute(EComposableCameraCompiledStepKind Kind, uint8* StorageData, int32 StorageSize) const
	{
		if (!StorageData || ResultOffset < 0)
		{
			return;
		}

		switch (Kind)
		{
		case EComposableCameraCompiledStepKind::MathScalar:
		{
			const float A = Float0.Read(StorageData, StorageSize);
			const float B = Float1.Read(StorageData, StorageSize);
			const float DivZero = Float2.Read(StorageData, StorageSize);
			const int64 OpCode = Int0.Read(StorageData, StorageSize);
			float Out = 0.f;
			switch (OpCode)
			{
			case 0: Out = A + B; break; // Add
			case 1: Out = A - B; break; // Subtract
			case 2: Out = A * B; break; // Multiply
			case 3: Out = (FMath::Abs(B) <= UE_SMALL_NUMBER) ? DivZero : (A / B); break; // Divide
			case 4: Out = (FMath::IsFinite(A) && FMath::IsFinite(B)) ? FMath::Min(A, B) : 0.f; break; // Minimum
			case 5: Out = (FMath::IsFinite(A) && FMath::IsFinite(B)) ? FMath::Max(A, B) : 0.f; break; // Maximum
			case 6: Out = FMath::Abs(A); break; // Absolute
			default: break;
			}
			WriteFloatResult(StorageData, StorageSize, Out);
			break;
		}
		case EComposableCameraCompiledStepKind::MathClamp:
		{
			const float Val = Float0.Read(StorageData, StorageSize);
			const float MinV = Float1.Read(StorageData, StorageSize);
			const float MaxV = Float2.Read(StorageData, StorageSize);
			WriteFloatResult(StorageData, StorageSize,
				(FMath::IsFinite(Val) && FMath::IsFinite(MinV) && FMath::IsFinite(MaxV))
					? FMath::Clamp(Val, FMath::Min(MinV, MaxV), FMath::Max(MinV, MaxV))
					: 0.f);
			break;
		}
		case EComposableCameraCompiledStepKind::MathRemap:
		{
			const float Val = Float0.Read(StorageData, StorageSize);
			const float InMin = Float1.Read(StorageData, StorageSize);
			const float InMax = Float2.Read(StorageData, StorageSize);
			const float OutMin = Float3.Read(StorageData, StorageSize);
			const float OutMax = Float4.Read(StorageData, StorageSize);
			const bool bClamp = Bool0.Read(StorageData, StorageSize);
			if (!FMath::IsFinite(Val) || !FMath::IsFinite(InMin) || !FMath::IsFinite(InMax)
				|| !FMath::IsFinite(OutMin) || !FMath::IsFinite(OutMax))
			{
				WriteFloatResult(StorageData, StorageSize, 0.f);
				break;
			}
			const double Width = static_cast<double>(InMax) - InMin;
			if (FMath::Abs(Width) <= UE_SMALL_NUMBER)
			{
				WriteFloatResult(StorageData, StorageSize, OutMin);
				break;
			}
			double AlphaValue = (static_cast<double>(Val) - InMin) / Width;
			if (bClamp)
			{
				AlphaValue = FMath::Clamp(AlphaValue, 0.0, 1.0);
			}
			const double Mapped = FMath::Lerp(static_cast<double>(OutMin), static_cast<double>(OutMax), AlphaValue);
			WriteFloatResult(StorageData, StorageSize,
				(FMath::IsFinite(Mapped) && FMath::Abs(Mapped) <= MAX_flt) ? static_cast<float>(Mapped) : 0.f);
			break;
		}
		case EComposableCameraCompiledStepKind::MathLerp:
		{
			const float A = Float0.Read(StorageData, StorageSize);
			const float B = Float1.Read(StorageData, StorageSize);
			const float Alpha = Float2.Read(StorageData, StorageSize);
			const bool bClamp = Bool0.Read(StorageData, StorageSize);
			if (!FMath::IsFinite(A) || !FMath::IsFinite(B) || !FMath::IsFinite(Alpha))
			{
				WriteFloatResult(StorageData, StorageSize, 0.f);
				break;
			}
			const double Weight = bClamp ? FMath::Clamp(static_cast<double>(Alpha), 0.0, 1.0) : static_cast<double>(Alpha);
			const double Interpolated = FMath::Lerp(static_cast<double>(A), static_cast<double>(B), Weight);
			WriteFloatResult(StorageData, StorageSize,
				(FMath::IsFinite(Interpolated) && FMath::Abs(Interpolated) <= MAX_flt) ? static_cast<float>(Interpolated) : 0.f);
			break;
		}
		case EComposableCameraCompiledStepKind::MathSelect:
		{
			const bool bCond = Bool0.Read(StorageData, StorageSize);
			const float TrueV = Float0.Read(StorageData, StorageSize);
			const float FalseV = Float1.Read(StorageData, StorageSize);
			WriteFloatResult(StorageData, StorageSize, bCond ? TrueV : FalseV);
			break;
		}
		case EComposableCameraCompiledStepKind::MathFloatToDouble:
		{
			const float Val = Float0.Read(StorageData, StorageSize);
			if (ResultOffset >= 0 && StorageSize - ResultOffset >= static_cast<int32>(sizeof(double)))
			{
				const double SafeValue = FMath::IsFinite(Val) ? static_cast<double>(Val) : 0.0;
				FMemory::Memcpy(StorageData + ResultOffset, &SafeValue, sizeof(double));
			}
			break;
		}
		case EComposableCameraCompiledStepKind::MathDoubleToFloat:
		{
			const double Val = Double0.Read(StorageData, StorageSize);
			WriteFloatResult(StorageData, StorageSize,
				FMath::IsFinite(Val)
					? static_cast<float>(FMath::Clamp(Val, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt)))
					: 0.f);
			break;
		}
		case EComposableCameraCompiledStepKind::MathCompare:
		{
			const float A = Float0.Read(StorageData, StorageSize);
			const float B = Float1.Read(StorageData, StorageSize);
			const float Tol = Float2.Read(StorageData, StorageSize);
			const int64 OpCode = Int0.Read(StorageData, StorageSize);
			bool bOut = false;
			if (FMath::IsFinite(A) && FMath::IsFinite(B))
			{
				const float SafeTol = FMath::Max(0.f, FMath::IsFinite(Tol) ? Tol : 0.f);
				switch (OpCode)
				{
				case 0: bOut = (A > B); break; // Greater
				case 1: bOut = (A >= B); break; // GreaterOrEqual
				case 2: bOut = (A < B); break; // Less
				case 3: bOut = (A <= B); break; // LessOrEqual
				case 4: bOut = FMath::IsNearlyEqual(A, B, SafeTol); break; // NearlyEqual
				case 5: bOut = !FMath::IsNearlyEqual(A, B, SafeTol); break; // NotEqual
				default: break;
				}
			}
			WriteBoolResult(StorageData, StorageSize, bOut);
			break;
		}
		case EComposableCameraCompiledStepKind::MathBooleanLogic:
		{
			const bool bA = Bool0.Read(StorageData, StorageSize);
			const bool bB = Bool1.Read(StorageData, StorageSize);
			const int64 OpCode = Int0.Read(StorageData, StorageSize);
			bool bOut = false;
			switch (OpCode)
			{
			case 0: bOut = (bA && bB); break; // AND
			case 1: bOut = (bA || bB); break; // OR
			case 2: bOut = (bA != bB); break; // XOR
			case 3: bOut = !bA; break; // NOT
			default: break;
			}
			WriteBoolResult(StorageData, StorageSize, bOut);
			break;
		}
		case EComposableCameraCompiledStepKind::MathVector:
		{
			const FVector RawA = Vec0.Read(StorageData, StorageSize);
			const FVector RawB = Vec1.Read(StorageData, StorageSize);
			const float RawS = Float0.Read(StorageData, StorageSize);
			const int64 OpCode = Int0.Read(StorageData, StorageSize);
			const FVector SafeA = RawA.ContainsNaN() ? FVector::ZeroVector : RawA;
			const FVector SafeB = RawB.ContainsNaN() ? FVector::ZeroVector : RawB;
			const float SafeS = FMath::IsFinite(RawS) ? RawS : 0.f;
			FVector Out = FVector::ZeroVector;
			switch (OpCode)
			{
			case 0: Out = SafeA + SafeB; break; // Add
			case 1: Out = SafeA - SafeB; break; // Subtract
			case 2: Out = SafeA * SafeB; break; // Multiply
			case 3: Out = SafeA * static_cast<double>(SafeS); break; // Scale
			case 4: Out = FMath::Lerp(SafeA, SafeB, FMath::Clamp(static_cast<double>(SafeS), 0.0, 1.0)); break; // Lerp
			default: break;
			}
			WriteVectorResult(StorageData, StorageSize, Out);
			break;
		}
		case EComposableCameraCompiledStepKind::MathMakeVector:
		{
			const float X = Float0.Read(StorageData, StorageSize);
			const float Y = Float1.Read(StorageData, StorageSize);
			const float Z = Float2.Read(StorageData, StorageSize);
			WriteVectorResult(StorageData, StorageSize, FVector(
				FMath::IsFinite(X) ? static_cast<double>(X) : 0.0,
				FMath::IsFinite(Y) ? static_cast<double>(Y) : 0.0,
				FMath::IsFinite(Z) ? static_cast<double>(Z) : 0.0));
			break;
		}
		case EComposableCameraCompiledStepKind::MathBreakVector:
		{
			const FVector Raw = Vec0.Read(StorageData, StorageSize);
			const FVector Safe = Raw.ContainsNaN() ? FVector::ZeroVector : Raw;
			auto ClampToFloat = [](double V) -> float
			{
				return FMath::IsFinite(V)
					? static_cast<float>(FMath::Clamp(V, -static_cast<double>(MAX_flt), static_cast<double>(MAX_flt)))
					: 0.f;
			};
			WriteFloatAtOffset(StorageData, StorageSize, ResultOffset, ClampToFloat(Safe.X));
			WriteFloatAtOffset(StorageData, StorageSize, ResultOffset1, ClampToFloat(Safe.Y));
			WriteFloatAtOffset(StorageData, StorageSize, ResultOffset2, ClampToFloat(Safe.Z));
			break;
		}
		default:
			break;
		}
	}
};

/** Single pre-compiled step in either the per-frame camera chain or BeginPlay compute chain. */
struct FComposableCameraCompiledExecStep
{
	EComposableCameraCompiledStepKind Kind = EComposableCameraCompiledStepKind::CameraNode;
	int32 NodeIndex = INDEX_NONE;
	int32 SourceOffset = INDEX_NONE;
	int32 TargetOffset = INDEX_NONE;
	int32 ByteSize = 0;
	int32 MathPayloadIndex = INDEX_NONE;
};

/** Pre-compiled per-frame reset operation for FComposableCameraInternalVariable with bResetEveryFrame == true. */
struct FComposableCameraCompiledResetOp
{
	FName VariableName;
	int32 Offset = INDEX_NONE;
	int32 ByteSize = 0;
	EComposableCameraPinType PinType = EComposableCameraPinType::Float;
	bool bIsExposedVariable = false;
};

/**
 * Immutable compiled runtime artifact owned by UComposableCameraTypeAsset and shared
 * via TSharedPtr<const FComposableCameraCompiledLayout> with active camera instances.
 *
 * Eliminates:
 *   1. Activation-time string parsing (DefaultValueOverride + InternalVariables + ExposedVariables)
 *      via pre-baked SeedStorageWithVariables / SeedStructSlotsWithVariables.
 *   2. Per-frame GPinBindingCacheCS mutex lock and 3-4 TMap lookups per input pin via PinCopyOps.
 *   3. Per-frame TMap lookups on SetOutputPinValue via OutputPinSlots.
 *   4. Per-frame TMap / TSet lookups on SetVariable via pre-resolved Copy*Slot steps.
 *   5. Per-frame UObject dispatch on stateless Math nodes via inline MathPayloads.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraCompiledLayout
{
	uint64 AuthoringFingerprint = 0;

	/** Layout + DefaultValueOverride-seeded block (exact return template for BuildRuntimeDataLayout()). */
	FComposableCameraRuntimeDataBlock BaseLayoutDataBlock;

	/** Pre-baked storage image with DefaultValueOverrides + InternalVariables + ExposedVariables already parsed. */
	TArray<uint8> SeedStorageWithVariables;
	TArray<FInstancedStruct> SeedStructSlotsWithVariables;
	TMap<int32, TObjectPtr<UObject>> SeedObjectRefsWithVariables;

	/** Pre-computed reachability masks so ConstructCameraFromTypeAsset allocates no TSet on activation. */
	TBitArray<> ActiveCameraNodeMask;
	TBitArray<> ActiveComputeNodeMask;
	/** Camera nodes lowered to pure inline MathPayloads (need zero runtime NodeEvaluator / UObject unless targeted by Modifiers/LiveEdit). */
	TBitArray<> LoweredInlineMathNodeMask;
	bool bFilterOrphanCameraNodes = false;
	bool bFilterOrphanComputeNodes = false;

	/** Pre-calculated Arena slab footprint for all active non-lowered camera + compute node evaluators. */
	uint32 NodeEvaluatorArenaBytes = 0;
	uint32 NodeEvaluatorMaxAlignment = 32;

	/** Flat contiguous tables shared read-only by all instances of this camera type. */
	TArray<FComposableCameraCompiledPinCopyOp> PinCopyOps;
	TArray<FComposableCameraCompiledOutputPinSlot> OutputPinSlots;
	TArray<FComposableCameraCompiledNodeSpan> NodeSpans;
	TArray<FComposableCameraCompiledMathPayload> MathPayloads;
	TArray<FComposableCameraCompiledExecStep> CameraExecSteps;
	TArray<FComposableCameraCompiledExecStep> ComputeExecSteps;
	TArray<FComposableCameraCompiledResetOp> PerFrameVariableResetOps;
	bool bHasCompiledComputeChain = false;

	TConstArrayView<FComposableCameraCompiledPinCopyOp> GetPinCopyOpsForNode(int32 RuntimeNodeIndex) const
	{
		if (!NodeSpans.IsValidIndex(RuntimeNodeIndex) || NodeSpans[RuntimeNodeIndex].PinCopyOpCount <= 0)
		{
			return {};
		}
		const FComposableCameraCompiledNodeSpan& Span = NodeSpans[RuntimeNodeIndex];
		return TConstArrayView<FComposableCameraCompiledPinCopyOp>(PinCopyOps.GetData() + Span.PinCopyOpStart, Span.PinCopyOpCount);
	}

	TConstArrayView<FComposableCameraCompiledOutputPinSlot> GetOutputPinsForNode(int32 RuntimeNodeIndex) const
	{
		if (!NodeSpans.IsValidIndex(RuntimeNodeIndex) || NodeSpans[RuntimeNodeIndex].OutputPinCount <= 0)
		{
			return {};
		}
		const FComposableCameraCompiledNodeSpan& Span = NodeSpans[RuntimeNodeIndex];
		return TConstArrayView<FComposableCameraCompiledOutputPinSlot>(OutputPinSlots.GetData() + Span.OutputPinStart, Span.OutputPinCount);
	}

	void AddReferencedObjects(FReferenceCollector& Collector)
	{
		// One compiled layout is shared (TSharedPtr) between the TypeAsset cache and every live
		// evaluator. Parallel GC can run their AROs concurrently and KillReference() writes
		// nullptr non-atomically into these slots, so serialize collection on the shared layout.
		UE::TUniqueLock<UE::FMutex> Lock(GCReferenceMutex.Mutex);
		BaseLayoutDataBlock.AddReferencedObjects(Collector);
		for (auto& Pair : SeedObjectRefsWithVariables)
		{
			Collector.AddReferencedObject(Pair.Value);
		}
		for (FInstancedStruct& Slot : SeedStructSlotsWithVariables)
		{
			Slot.AddStructReferencedObjects(Collector);
		}
	}

	/** Copyable wrapper so the layout stays copy/move-constructible. Copies get a fresh mutex. */
	struct FGCMutex
	{
		mutable UE::FMutex Mutex;
		FGCMutex() = default;
		FGCMutex(const FGCMutex&) {}
		FGCMutex& operator=(const FGCMutex&) { return *this; }
	};
	FGCMutex GCReferenceMutex;
};
