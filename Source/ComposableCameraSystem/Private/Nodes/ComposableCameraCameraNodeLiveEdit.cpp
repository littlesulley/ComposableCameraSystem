// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraCameraNodeBase.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#if WITH_EDITOR
#include "Serialization/ArchiveReplaceObjectRef.h"
#endif

#if WITH_EDITOR
namespace
{
	template<typename FStepType>
	static bool ResolveLiveEditSubobjectLeafProperty(
		const UStruct* RootStruct,
		const void* RootContainer,
		const FString& DotPath,
		FProperty*& OutLeafProperty,
		TArray<FStepType>& OutPathSteps,
		TArray<TWeakObjectPtr<const UStruct>, TInlineAllocator<4>>* OutTrackedStructs = nullptr)
	{
		OutLeafProperty = nullptr;
		OutPathSteps.Reset();
		if (!RootStruct || !RootContainer || DotPath.IsEmpty())
		{
			return false;
		}

		TArray<FString> Segments;
		DotPath.ParseIntoArray(Segments, TEXT("."), /*InCullEmpty=*/true);
		if (Segments.IsEmpty())
		{
			return false;
		}

		const UStruct* CurrStruct = RootStruct;
		const void* CurrContainer = RootContainer;
		for (int32 i = 0; i < Segments.Num(); ++i)
		{
			FProperty* Prop = FindFProperty<FProperty>(CurrStruct, FName(*Segments[i]));
			if (!Prop)
			{
				OutPathSteps.Reset();
				return false;
			}
			if (i == Segments.Num() - 1)
			{
				OutLeafProperty = Prop;
				return true;
			}
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				if (!StructProp->Struct)
				{
					OutPathSteps.Reset();
					return false;
				}
				if (OutTrackedStructs)
				{
					OutTrackedStructs->AddUnique(StructProp->Struct.Get());
				}
				OutPathSteps.Add(FStepType{ StructProp, /*bIsInstancedObject=*/false });
				CurrContainer = StructProp->ContainerPtrToValuePtr<void>(CurrContainer);
				CurrStruct = StructProp->Struct;
				continue;
			}
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
			{
				if (!ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
				{
					OutPathSteps.Reset();
					return false;
				}
				UObject* SubObj = ObjProp->GetObjectPropertyValue_InContainer(CurrContainer);
				if (!SubObj)
				{
					OutPathSteps.Reset();
					return false;
				}
				if (OutTrackedStructs)
				{
					OutTrackedStructs->AddUnique(SubObj->GetClass());
				}
				OutPathSteps.Add(FStepType{ ObjProp, /*bIsInstancedObject=*/true });
				CurrContainer = SubObj;
				CurrStruct = SubObj->GetClass();
				continue;
			}
			OutPathSteps.Reset();
			return false;
		}
		OutPathSteps.Reset();
		return false;
	}
}

void UComposableCameraCameraNodeBase::CopyLiveEditProperty(FProperty* Property, UObject* Source, UObject* Destination)
{
	Property->CopyCompleteValue(Property->ContainerPtrToValuePtr<void>(Destination), Property->ContainerPtrToValuePtr<void>(Source));
	if (!Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference)) return;

	// Ordinary InstanceSubobjects can reuse a same-name destination without copying
	// the latest source contents. Give each edited configuration a fresh owned copy.
	TMap<UObject*, UObject*> Replacements;
	Replacements.Add(Source, Destination);
	for (TPropertyValueIterator<FObjectPropertyBase> It(Source->GetClass(), Source); It; ++It)
	{
		if (!It.Key()->HasAnyPropertyFlags(CPF_InstancedReference)) continue;
		TArray<const FProperty*> Chain;
		It.GetPropertyChain(Chain);
		if (Chain.IsEmpty() || Chain.Last() != Property) continue;
		UObject* Child = It.Key()->GetObjectPropertyValue(It.Value());
		if (!Child || !Child->IsIn(Source) || Replacements.Contains(Child)) continue;

		TMap<UObject*, UObject*> Created;
		FObjectDuplicationParameters Params = InitStaticDuplicateObjectParams(Child, Destination,
			MakeUniqueObjectName(Destination, Child->GetClass(), Child->GetFName()));
		Params.FlagMask &= ~(RF_Transient | RF_Public | RF_Standalone | RF_ArchetypeObject | RF_Transactional);
		Params.ApplyFlags |= Destination->GetMaskedFlags(RF_PropagateToSubObjects);
		Params.DuplicationSeed = Replacements;
		Params.CreatedObjects = &Created;
		UObject* Copy = StaticDuplicateObjectEx(Params);
		Replacements.Append(Created);
		Replacements.Add(Child, Copy);
	}
	FArchiveReplaceObjectRef<UObject> Replace(Destination, Replacements,
		EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
	// The first pass replaces root pointers. A second pass walks the fresh owned
	// child objects too, fixing references to siblings copied later in this operation.
	for (const TPair<UObject*, UObject*>& Pair : Replacements)
	{
		if (Pair.Key == Source || !Pair.Value || Pair.Value == Destination)
		{
			continue;
		}
		FArchiveReplaceObjectRef<UObject> ReplaceChild(Pair.Value, Replacements,
			EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
	}
}

uint64 UComposableCameraCameraNodeBase::ComputeLiveEditLayoutHash() const
{
	uint64 Hash = ComputeClassChainLayoutHash(GetClass());
	if (Hash == 0)
	{
		return 0;
	}
	if (const UComposableCameraCameraNodeBase* Trial = LiveEditValues.Get())
	{
		const uint64 TrialHash = ComputeClassChainLayoutHash(Trial->GetClass());
		Hash ^= TrialHash + 0x9E3779B97F4A7C15ULL + (Hash << 6) + (Hash >> 2);
	}
	for (const TWeakObjectPtr<const UStruct>& Tracked : LiveEditTrackedStructs)
	{
		const UStruct* Struct = Tracked.Get();
		if (!Struct)
		{
			return 0;
		}
		const uint64 StructHash = ComputeStructChainLayoutHash(Struct);
		Hash ^= StructHash + 0x9E3779B97F4A7C15ULL + (Hash << 6) + (Hash >> 2);
	}
	return Hash != 0 ? Hash : 1ULL;
}

void UComposableCameraCameraNodeBase::RebuildLiveEditSubobjectPinCaches()
{
	LiveEditPinProperties = LiveEditProperties;
	LiveEditSubobjectPinPaths.Reset();
	LiveEditTrackedStructs.Reset();

	const UComposableCameraCameraNodeBase* PinSource = bLiveEditValuesApplied ? this : LiveEditValues.Get();
	if (!PinSource || LiveEditProperties.IsEmpty())
	{
		LiveEditLayoutHash = LiveEditProperties.IsEmpty() ? 0 : ComputeLiveEditLayoutHash();
		return;
	}

	TArray<FComposableCameraNodePinDeclaration> Pins;
	PinSource->GatherAllPinDeclarations(Pins);
	for (const FComposableCameraModifierPinOverrideBinding& Root : LiveEditProperties)
	{
		if (!Root.Property || !Root.Property->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
		{
			continue;
		}
		const FString RootPrefix = Root.PinName.ToString() + TEXT(".");
		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			const FString PinStr = Pin.PinName.ToString();
			if (!PinStr.StartsWith(RootPrefix))
			{
				continue;
			}
			FProperty* LeafProp = nullptr;
			TArray<FLiveEditPropertyPathStep> PathSteps;
			if (ResolveLiveEditSubobjectLeafProperty(
				PinSource->GetClass(), PinSource, PinStr, LeafProp, PathSteps, &LiveEditTrackedStructs) && LeafProp)
			{
				LiveEditPinProperties.Add({ Pin.PinName, LeafProp, LeafProp->GetOffset_ForInternal(), LeafProp->GetFName() });
				LiveEditSubobjectPinPaths.Add(Pin.PinName, MoveTemp(PathSteps));
			}
		}
	}
	LiveEditLayoutHash = ComputeLiveEditLayoutHash();
}

void UComposableCameraCameraNodeBase::RevalidateLiveEditPropertyCaches()
{
	const uint64 CurrentHash = ComputeLiveEditLayoutHash();
	if (LiveEditLayoutHash != 0 && LiveEditLayoutHash == CurrentHash)
	{
		return;
	}

	const UClass* NodeClass = GetClass();
	if (!NodeClass || !IsValid(LiveEditValues) || LiveEditValues->GetClass() != NodeClass)
	{
		LiveEditProperties.Reset();
		LiveEditPinProperties.Reset();
		LiveEditSubobjectPinPaths.Reset();
		LiveEditTrackedStructs.Reset();
		LiveEditValues = nullptr;
		bLiveEditValuesApplied = false;
		LiveEditLayoutHash = 0;
		return;
	}

	for (int32 Index = LiveEditProperties.Num() - 1; Index >= 0; --Index)
	{
		FComposableCameraModifierPinOverrideBinding& Entry = LiveEditProperties[Index];
		const FName LookupName = !Entry.PropertyName.IsNone() ? Entry.PropertyName : Entry.PinName;
		const FProperty* FreshProp = !LookupName.IsNone()
			? NodeClass->FindPropertyByName(LookupName)
			: nullptr;
		if (FreshProp)
		{
			Entry.Property = FreshProp;
			Entry.FieldOffset = FreshProp->GetOffset_ForInternal();
			Entry.PropertyName = FreshProp->GetFName();
		}
		else
		{
			LiveEditProperties.RemoveAtSwap(Index, 1, EAllowShrinking::No);
		}
	}

	if (LiveEditProperties.IsEmpty())
	{
		LiveEditPinProperties.Reset();
		LiveEditSubobjectPinPaths.Reset();
		LiveEditTrackedStructs.Reset();
		LiveEditValues = nullptr;
		bLiveEditValuesApplied = false;
		LiveEditLayoutHash = 0;
		return;
	}

	RebuildLiveEditSubobjectPinCaches();
}

void UComposableCameraCameraNodeBase::SetLiveEditProperty(FProperty* Property, UComposableCameraCameraNodeBase* Values)
{
	if (!Property || !Values || Values->GetClass() != GetClass() || bLiveEditValuesApplied) return;
	if (!LiveEditProperties.IsEmpty() && ComputeLiveEditLayoutHash() != LiveEditLayoutHash)
	{
		RevalidateLiveEditPropertyCaches();
	}
	if (!LiveEditValues)
	{
		LiveEditValues = NewObject<UComposableCameraCameraNodeBase>(this, GetClass(), NAME_None, RF_Transient);
	}
	CopyLiveEditProperty(Property, Values, LiveEditValues.Get());
	const FName PropName = Property->GetFName();
	const int32 Offset = Property->GetOffset_ForInternal();
	bool bUpdated = false;
	for (FComposableCameraModifierPinOverrideBinding& Existing : LiveEditProperties)
	{
		if (Existing.PinName == PropName)
		{
			Existing.Property = Property;
			Existing.FieldOffset = Offset;
			Existing.PropertyName = PropName;
			bUpdated = true;
			break;
		}
	}
	if (!bUpdated)
	{
		LiveEditProperties.Add({ PropName, Property, Offset, PropName });
	}
	RebuildLiveEditSubobjectPinCaches();
}

void UComposableCameraCameraNodeBase::RemoveLiveEditProperty(FName Name)
{
	if (!bLiveEditValuesApplied)
	{
		LiveEditProperties.RemoveAll([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
		if (LiveEditProperties.IsEmpty())
		{
			LiveEditPinProperties.Reset();
			LiveEditSubobjectPinPaths.Reset();
			LiveEditTrackedStructs.Reset();
			LiveEditValues = nullptr;
			LiveEditLayoutHash = 0;
		}
		else
		{
			if (ComputeLiveEditLayoutHash() != LiveEditLayoutHash)
			{
				RevalidateLiveEditPropertyCaches();
			}
			else
			{
				RebuildLiveEditSubobjectPinCaches();
			}
		}
	}
}

bool UComposableCameraCameraNodeBase::HasLiveEditProperty(FName Name) const
{
	return LiveEditProperties.ContainsByPredicate([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
}

void UComposableCameraCameraNodeBase::SwapLiveEditValues()
{
	if (!LiveEditValues || LiveEditProperties.IsEmpty()) return;
	if (ComputeLiveEditLayoutHash() != LiveEditLayoutHash)
	{
		RevalidateLiveEditPropertyCaches();
		if (!LiveEditValues || LiveEditProperties.IsEmpty()) return;
	}
	for (const FComposableCameraModifierPinOverrideBinding& Binding : LiveEditProperties)
	{
		if (!Binding.Property) continue;
		void* Runtime = Binding.Property->ContainerPtrToValuePtr<void>(this);
		void* Trial = Binding.Property->ContainerPtrToValuePtr<void>(LiveEditValues.Get());
		if (const FBoolProperty* Bool = CastField<FBoolProperty>(Binding.Property))
		{
			for (int32 Index = 0; Index < Binding.Property->ArrayDim; ++Index)
			{
				void* RuntimeElement = static_cast<uint8*>(Runtime) + Index * Binding.Property->GetElementSize();
				void* TrialElement = static_cast<uint8*>(Trial) + Index * Binding.Property->GetElementSize();
				const bool Previous = Bool->GetPropertyValue(RuntimeElement);
				Bool->SetPropertyValue(RuntimeElement, Bool->GetPropertyValue(TrialElement));
				Bool->SetPropertyValue(TrialElement, Previous);
			}
		}
		else
		{
			// UE reflected value storage is relocatable. Swap owned array/struct/object
			// storage rather than copying/allocating complex values every frame.
			FMemory::Memswap(Runtime, Trial, Binding.Property->GetSize());
		}
	}
	bLiveEditValuesApplied = !bLiveEditValuesApplied;
}

void UComposableCameraCameraNodeBase::OnLiveEditRefresh(FName PropertyName)
{
	CacheBlueprintDispatchFlags();
	OnModifierPropertyChanged(PropertyName);
	if (PropertyName.IsNone())
	{
		bHasHadFirstTick = false;
		OnInitialize();
		return;
	}
	if (const FProperty* Prop = GetClass()->FindPropertyByName(PropertyName))
	{
		if (Prop->HasAnyPropertyFlags(CPF_InstancedReference | CPF_ContainsInstancedReference))
		{
			bHasHadFirstTick = false;
			OnInitialize();
		}
	}
}

void UComposableCameraCameraNodeBase::RefreshLiveEditState(FName PropertyName)
{
	if (bLiveEditValuesApplied) return;
	ResolveAllInputPins();
	SwapLiveEditValues();
	AutoApplySubobjectPinValues();
	OnLiveEditRefresh(PropertyName); // Rebuild only this node's derived state, at editor event time.
	SwapLiveEditValues();
}
#endif
