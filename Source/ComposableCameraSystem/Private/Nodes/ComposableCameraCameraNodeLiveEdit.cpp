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
	static bool ResolveLiveEditSubobjectLeafProperty(
		const UStruct* RootStruct,
		const void* RootContainer,
		const FString& DotPath,
		FProperty*& OutLeafProperty,
		const FObjectPropertyBase*& OutDirectOrNestedInstancedParent)
	{
		OutLeafProperty = nullptr;
		OutDirectOrNestedInstancedParent = nullptr;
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
				return false;
			}
			if (i == Segments.Num() - 1)
			{
				OutLeafProperty = Prop;
				return true;
			}
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				CurrContainer = StructProp->ContainerPtrToValuePtr<void>(CurrContainer);
				CurrStruct = StructProp->Struct;
				continue;
			}
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
			{
				if (!ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
				{
					return false;
				}
				UObject* SubObj = ObjProp->GetObjectPropertyValue_InContainer(CurrContainer);
				if (!SubObj)
				{
					return false;
				}
				OutDirectOrNestedInstancedParent = ObjProp;
				CurrContainer = SubObj;
				CurrStruct = SubObj->GetClass();
				continue;
			}
			return false;
		}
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
	// objects too, fixing references to siblings copied later in this operation.
	FArchiveReplaceObjectRef<UObject> ReplaceChildren(Destination, Replacements,
		EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
}

void UComposableCameraCameraNodeBase::SetLiveEditProperty(FProperty* Property, UComposableCameraCameraNodeBase* Values)
{
	if (!Property || !Values || Values->GetClass() != GetClass() || bLiveEditValuesApplied) return;
	if (!LiveEditValues)
	{
		LiveEditValues = NewObject<UComposableCameraCameraNodeBase>(this, GetClass(), NAME_None, RF_Transient);
	}
	CopyLiveEditProperty(Property, Values, LiveEditValues.Get());
	if (!HasLiveEditProperty(Property->GetFName()))
	{
		LiveEditProperties.Add({ Property->GetFName(), Property, Property->GetOffset_ForInternal() });
	}
	LiveEditPinProperties = LiveEditProperties;
	LiveEditSubobjectPins.Reset();
	TArray<FComposableCameraNodePinDeclaration> Pins;
	LiveEditValues->GatherAllPinDeclarations(Pins);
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
			const FObjectPropertyBase* InstancedParent = nullptr;
			if (ResolveLiveEditSubobjectLeafProperty(LiveEditValues->GetClass(), LiveEditValues.Get(), PinStr, LeafProp, InstancedParent) && LeafProp)
			{
				LiveEditPinProperties.Add({ Pin.PinName, LeafProp, LeafProp->GetOffset_ForInternal() });
				LiveEditSubobjectPins.Add(Pin.PinName, InstancedParent);
			}
		}
	}
}

void UComposableCameraCameraNodeBase::RemoveLiveEditProperty(FName Name)
{
	if (!bLiveEditValuesApplied)
	{
		LiveEditProperties.RemoveAll([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
		const FString RootPrefix = Name.ToString() + TEXT(".");
		LiveEditPinProperties.RemoveAll([Name, &RootPrefix](const FComposableCameraModifierPinOverrideBinding& Binding)
		{
			return Binding.PinName == Name || Binding.PinName.ToString().StartsWith(RootPrefix);
		});
		for (auto It = LiveEditSubobjectPins.CreateIterator(); It; ++It)
		{
			if (It.Key() == Name || It.Key().ToString().StartsWith(RootPrefix))
			{
				It.RemoveCurrent();
			}
		}
		if (LiveEditProperties.IsEmpty()) LiveEditValues = nullptr;
	}
}

bool UComposableCameraCameraNodeBase::HasLiveEditProperty(FName Name) const
{
	return LiveEditProperties.ContainsByPredicate([Name](const FComposableCameraModifierPinOverrideBinding& Binding) { return Binding.PinName == Name; });
}

void UComposableCameraCameraNodeBase::SwapLiveEditValues()
{
	if (!LiveEditValues || LiveEditProperties.IsEmpty()) return;
	for (const FComposableCameraModifierPinOverrideBinding& Binding : LiveEditProperties)
	{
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
