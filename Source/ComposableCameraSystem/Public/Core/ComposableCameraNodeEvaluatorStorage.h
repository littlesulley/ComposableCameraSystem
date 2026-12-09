// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "HAL/UnrealMemory.h"
#include "Templates/AlignmentTemplates.h"
#include "Templates/EnableIf.h"
#include "Templates/PointerIsConvertibleFromTo.h"

/**
 * Compile-time size & alignment descriptor for pre-sizing FComposableCameraNodeEvaluatorStorage
 * inside FComposableCameraCompiledLayout so camera activation performs a single slab allocation.
 */
struct COMPOSABLECAMERASYSTEM_API FComposableCameraNodeEvaluatorSizeInfo
{
	uint32 Size = 0;
	uint32 Alignment = 32;

	template <typename EvaluatorType>
	static constexpr FComposableCameraNodeEvaluatorSizeInfo For()
	{
		return {
			static_cast<uint32>(sizeof(EvaluatorType)),
			static_cast<uint32>(alignof(EvaluatorType) > 32 ? alignof(EvaluatorType) : 32)
		};
	}
};

/**
 * Contiguous 32-byte-aligned Arena allocator for non-UObject FComposableCameraNodeEvaluator instances.
 *
 * Pre-reserving the total byte footprint computed by FComposableCameraCompiledLayout packs all
 * camera and compute node evaluators (plus their inline TCameraInterpolatorState members) into a
 * single cache-local allocation with zero UObject creation and deterministic reverse-order destruction.
 */
template <typename BaseEvaluatorType>
class TComposableCameraNodeEvaluatorStorage
{
public:
	static constexpr uint32 DefaultPageCapacity = 512;
	static constexpr uint32 DefaultPageAlignment = 32;

	TComposableCameraNodeEvaluatorStorage() = default;

	TComposableCameraNodeEvaluatorStorage(TComposableCameraNodeEvaluatorStorage&& Other) noexcept
		: Pages(MoveTemp(Other.Pages))
		, BuiltObjects(MoveTemp(Other.BuiltObjects))
	{
	}

	TComposableCameraNodeEvaluatorStorage& operator=(TComposableCameraNodeEvaluatorStorage&& Other) noexcept
	{
		if (this != &Other)
		{
			DestroyObjects(/*bFreeMemory=*/true);
			Pages = MoveTemp(Other.Pages);
			BuiltObjects = MoveTemp(Other.BuiltObjects);
		}
		return *this;
	}

	~TComposableCameraNodeEvaluatorStorage()
	{
		DestroyObjects(/*bFreeMemory=*/true);
	}

	TComposableCameraNodeEvaluatorStorage(const TComposableCameraNodeEvaluatorStorage&) = delete;
	TComposableCameraNodeEvaluatorStorage& operator=(const TComposableCameraNodeEvaluatorStorage&) = delete;

	/**
	 * Ensure the primary slab can hold at least TotalBytes at MaxAlignment in a single block.
	 * Destroys any existing objects before resizing.
	 */
	void ReserveSingleSlab(uint32 TotalBytes, uint32 MaxAlignment = DefaultPageAlignment, int32 ExpectedCount = 0)
	{
		DestroyObjects(/*bFreeMemory=*/false);
		if (ExpectedCount > 0)
		{
			BuiltObjects.Reserve(ExpectedCount);
		}
		if (TotalBytes == 0)
		{
			return;
		}

		const uint32 EffectiveAlignment = FMath::Max(DefaultPageAlignment, FMath::RoundUpToPowerOfTwo(MaxAlignment));
		if (Pages.Num() == 1 && Pages[0].Capacity >= TotalBytes && Pages[0].Alignment >= EffectiveAlignment)
		{
			Pages[0].Used = 0;
			return;
		}

		DestroyObjects(/*bFreeMemory=*/true);
		FPage& Page = Pages.AddDefaulted_GetRef();
		Page.Memory = static_cast<uint8*>(FMemory::Malloc(TotalBytes, EffectiveAlignment));
		Page.Capacity = TotalBytes;
		Page.Alignment = EffectiveAlignment;
		Page.Used = 0;
	}

	template <typename EvaluatorType, typename... ArgTypes>
	typename TEnableIf<TPointerIsConvertibleFromTo<EvaluatorType, BaseEvaluatorType>::Value, EvaluatorType*>::Type
	BuildEvaluator(ArgTypes&&... InArgs)
	{
		void* RawMemory = AllocateRaw(static_cast<uint32>(sizeof(EvaluatorType)), static_cast<uint32>(alignof(EvaluatorType)));
		EvaluatorType* Constructed = new (RawMemory) EvaluatorType(Forward<ArgTypes>(InArgs)...);
		BuiltObjects.Add(Constructed);
		return Constructed;
	}

	void DestroyObjects(bool bFreeMemory = false)
	{
		for (int32 Index = BuiltObjects.Num() - 1; Index >= 0; --Index)
		{
			if (BaseEvaluatorType* Obj = BuiltObjects[Index])
			{
				Obj->~BaseEvaluatorType();
			}
		}
		BuiltObjects.Reset();

		if (bFreeMemory)
		{
			for (FPage& Page : Pages)
			{
				if (Page.Memory)
				{
					FMemory::Free(Page.Memory);
					Page.Memory = nullptr;
				}
			}
			Pages.Reset();
		}
		else
		{
			for (FPage& Page : Pages)
			{
				Page.Used = 0;
			}
		}
	}

	int32 NumObjects() const { return BuiltObjects.Num(); }

	uint32 GetAllocatedBytes() const
	{
		uint32 Total = 0;
		for (const FPage& Page : Pages)
		{
			Total += Page.Capacity;
		}
		return Total;
	}

private:
	void* AllocateRaw(uint32 Sizeof, uint32 Alignof)
	{
		const uint32 SafeSize = FMath::Max<uint32>(Sizeof, 1u);
		const uint32 SafeAlign = FMath::Max<uint32>(Alignof, DefaultPageAlignment);

		for (FPage& Page : Pages)
		{
			uint8* AlignedPtr = Align(Page.Memory + Page.Used, SafeAlign);
			const PTRINT OffsetFromStart = AlignedPtr - Page.Memory;
			if (OffsetFromStart >= 0 && static_cast<uint32>(OffsetFromStart) + SafeSize <= Page.Capacity)
			{
				Page.Used = static_cast<uint32>(OffsetFromStart) + SafeSize;
				return AlignedPtr;
			}
		}

		const uint32 PageAlign = FMath::Max(DefaultPageAlignment, FMath::RoundUpToPowerOfTwo(SafeAlign));
		const uint32 PageCap = FMath::Max(DefaultPageCapacity, Align(SafeSize, PageAlign));
		FPage& NewPage = Pages.AddDefaulted_GetRef();
		NewPage.Memory = static_cast<uint8*>(FMemory::Malloc(PageCap, PageAlign));
		NewPage.Capacity = PageCap;
		NewPage.Alignment = PageAlign;
		NewPage.Used = SafeSize;
		return NewPage.Memory;
	}

private:
	struct FPage
	{
		uint8* Memory = nullptr;
		uint32 Capacity = 0;
		uint32 Used = 0;
		uint32 Alignment = 0;
	};

	TArray<FPage, TInlineAllocator<2>> Pages;
	TArray<BaseEvaluatorType*, TInlineAllocator<12>> BuiltObjects;
};
