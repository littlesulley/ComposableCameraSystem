// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "ComposableCameraSystemModule.h"
#include "GameFramework/Actor.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Class.h"
#include <type_traits>
#include "ComposableCameraParameterBlock.generated.h"

class FReferenceCollector;

namespace UE::ComposableCameras::Private
{
	/** TBaseStructure covers native engine structs without StaticStruct();
	 *  fallback to T::StaticStruct() covers custom C++ POD USTRUCTs. */
	template<typename T, typename = void>
	struct THasBaseStructure : std::false_type {};

	template<typename T>
	struct THasBaseStructure<T, std::void_t<decltype(TBaseStructure<T>::Get())>> : std::true_type {};

	template<typename T, typename = void>
	struct THasStaticStruct : std::false_type {};

	template<typename T>
	struct THasStaticStruct<T, std::void_t<decltype(T::StaticStruct())>> : std::true_type {};

	template<typename T>
	struct TParameterStructType
	{
		static UScriptStruct* Get()
		{
			if constexpr (THasBaseStructure<T>::value)
			{
				return TBaseStructure<T>::Get();
			}
			else if constexpr (THasStaticStruct<T>::value)
			{
				return T::StaticStruct();
			}
			else
			{
				return nullptr;
			}
		}
	};
}

/**
 * A single parameter value in a ParameterBlock.
 * POD values use bytes; object values use a GC-visible reference field.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraParameterValue
{
	GENERATED_BODY()

	/** The pin type of this value. */
	UPROPERTY()
	EComposableCameraPinType PinType = EComposableCameraPinType::Float;

	/** POD bytes (up to FTransform 96B inline without heap allocation), or an object-address snapshot.
	 *  Object reads must use ObjectReference. */
	TArray<uint8, TInlineAllocator<96>> Data;

	/** Exact source type for generic POD Struct bytes; null for other pin types. */
	UPROPERTY()
	TObjectPtr<UScriptStruct> StructType = nullptr;

	/** Authoritative object storage: collectors may rewrite this field after ARO returns. */
	UPROPERTY()
	TObjectPtr<UObject> ObjectReference = nullptr;

	/** Distinguishes legacy serialized entries from a canonical explicit null. */
	UPROPERTY()
	bool bHasObjectReference = false;

	void PostSerialize(const FArchive& Ar);

	/** Set a typed bytewise value. Generic Struct values requiring GC or typed
	 *  ownership are rejected; use FComposableCameraParameterBlock::SetStruct. */
	template<typename T>
	void Set(EComposableCameraPinType InPinType, const T& Value)
	{
		PinType = InPinType;
		StructType = InPinType == EComposableCameraPinType::Struct
			? UE::ComposableCameras::Private::TParameterStructType<T>::Get() : nullptr;
		ObjectReference = nullptr;
		bHasObjectReference = false;
		if (PinType == EComposableCameraPinType::Struct && !IsBytewiseSafeStruct(StructType))
		{
			// Do not retain even a temporary untracked snapshot. A ParameterValue
			// can outlive this call or be inserted directly into Values by native code.
			Data.Reset();
			return;
		}
		if constexpr (std::is_pointer_v<T>
			&& std::is_base_of_v<UObject, std::remove_pointer_t<T>>)
		{
			ObjectReference = Value;
			bHasObjectReference = true;
		}
		Data.SetNumUninitialized(sizeof(T));
		FMemory::Memcpy(Data.GetData(), &Value, sizeof(T));
	}

	/** Get a typed value. Returns false on:
	 *    - byte-size mismatch (`Data.Num() != sizeof(T)`),
	 *    - PinType mismatch (e.g. `Get<float>` on an Int32 entry. Same size, wrong meaning),
	 *    - unsupported T (no PinType maps to this template parameter),
	 *    - for UObject pointers, when the stored pointer fails `IsA<T>()`.
	 *
	 *  Strict validation rationale: the prior signature only checked `Data.Num()`,
	 *  so any same-size cross-type read silently succeeded -`Get<float>` would
	 *  read an `int32` entry's bit pattern as a float, `Get<UCurveFloat*>` would
	 *  return any `UObject*` cast to `UCurveFloat*` regardless of actual class.
	 *  The runtime path is already guarded by `CopyRawTo`'s PinType + size
	 *  check; this validates the public C++ template entry point so manual
	 *  callers cannot type-pun through it either. */
	template<typename T>
	bool Get(T& OutValue) const
	{
		if (Data.Num() != sizeof(T))
		{
			return false;
		}

		// Compile-time map from T to the expected EComposableCameraPinType.
		// Mirrors `UE::ComposableCameras::Private::ExpectedPinTypeFor` in
		// ComposableCameraRuntimeDataBlock.h but is reproduced inline here so
		// this header doesn't need to pull in the heavier RuntimeDataBlock
		// include graph (Concepts/StaticStructProvider, Templates/Models).
		// Generic POD structs use CopyRawTo with an explicit expected StructType.
		// Non-POD structs live in FComposableCameraParameterBlock::StructValues.
		EComposableCameraPinType ExpectedType;
		if constexpr (std::is_same_v<T, bool>)            ExpectedType = EComposableCameraPinType::Bool;
		else if constexpr (std::is_same_v<T, int32>)      ExpectedType = EComposableCameraPinType::Int32;
		else if constexpr (std::is_same_v<T, float>)      ExpectedType = EComposableCameraPinType::Float;
		else if constexpr (std::is_same_v<T, double>)     ExpectedType = EComposableCameraPinType::Double;
		else if constexpr (std::is_same_v<T, FVector2D>)  ExpectedType = EComposableCameraPinType::Vector2D;
		else if constexpr (std::is_same_v<T, FVector>)    ExpectedType = EComposableCameraPinType::Vector3D;
		else if constexpr (std::is_same_v<T, FVector4>)   ExpectedType = EComposableCameraPinType::Vector4;
		else if constexpr (std::is_same_v<T, FRotator>)   ExpectedType = EComposableCameraPinType::Rotator;
		else if constexpr (std::is_same_v<T, FTransform>) ExpectedType = EComposableCameraPinType::Transform;
		else if constexpr (std::is_same_v<T, FName>)      ExpectedType = EComposableCameraPinType::Name;
		else if constexpr (std::is_same_v<T, int64>)      ExpectedType = EComposableCameraPinType::Enum;
		else if constexpr (std::is_pointer_v<T>
			&& std::is_base_of_v<AActor, std::remove_pointer_t<T>>)  ExpectedType = EComposableCameraPinType::Actor;
		else if constexpr (std::is_pointer_v<T>
			&& std::is_base_of_v<UObject, std::remove_pointer_t<T>>) ExpectedType = EComposableCameraPinType::Object;
		else
		{
			// Unknown T. Refuse rather than read raw bytes blindly.
			return false;
		}

		if (PinType != ExpectedType)
		{
			return false;
		}

		// Never read an object address from Data: its snapshot may predate GC.
		if constexpr (std::is_pointer_v<T>
			&& std::is_base_of_v<UObject, std::remove_pointer_t<T>>)
		{
			if (!bHasObjectReference)
			{
				return false;
			}
			UObject* Stored = ObjectReference.Get();
			if (!IsValid(Stored))
			{
				Stored = nullptr;
			}
			if (Stored && !Stored->IsA(std::remove_pointer_t<T>::StaticClass()))
			{
				return false;
			}
			OutValue = static_cast<T>(Stored);
			return true;
		}
		else
		{
			FMemory::Memcpy(&OutValue, Data.GetData(), sizeof(T));
			return true;
		}
	}
};

template<>
struct TStructOpsTypeTraits<FComposableCameraParameterValue>
	: public TStructOpsTypeTraitsBase2<FComposableCameraParameterValue>
{
	enum { WithPostSerialize = true };
};

/**
 * Container for parameter values passed by callers when activating a camera from a type asset.
 *
 * The K2Node fills this automatically from its dynamic pins. C++ callers fill it manually.
 * DataTable callers fill it by parsing row data.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraParameterBlock
{
	GENERATED_BODY()

	/** Typed object references and POD parameter values, keyed by name.
	 *  Delegates are stored in DelegateValues instead. */
	UPROPERTY()
	TMap<FName, FComposableCameraParameterValue> Values;

	/** Compatibility mirror. Values.ObjectReference owns reads and copies. */
	UPROPERTY()
	TMap<FName, TObjectPtr<AActor>> ActorValues;

	/** Compatibility mirror. Never import this map during ordinary reads or copies. */
	UPROPERTY()
	TMap<FName, TObjectPtr<UObject>> ObjectValues;

	/** Parallel storage for single-cast delegate bindings. Delegates are not
	 *  POD and cannot be stored in the byte-array-based FComposableCameraParameterValue.
	 *  They are applied at activation time via ApplyDelegateBindings (on the type
	 *  asset), which writes them into the target node's FDelegateProperty UPROPERTY
	 *  via reflection. */
	TMap<FName, FScriptDelegate> DelegateValues;

	/** Parallel storage for non-POD struct values (USTRUCTs containing FString /
	 *  FText / TArray / object refs / delegates -- anything `IsBytewiseSafeStruct`
	 *  rejects). The byte-array `Values` map cannot transport these because raw
	 *  memcpy aliases heap-owned storage and makes the GC blind to embedded
	 *  references; FInstancedStruct owns its memory, runs proper constructors /
	 *  destructors, and surfaces UObject references via AddStructReferencedObjects.
	 *  POD struct values (FVector / FRotator / FTransform / etc.) still go through
	 *  the byte-array `Values` map -- they're memcpy-safe and the existing offset
	 *  tables in RuntimeDataBlock are tighter. */
	UPROPERTY()
	TMap<FName, FInstancedStruct> StructValues;

	void Reserve(int32 Num)
	{
		// Only pre-size the primary Values map; parallel maps (Actor/Object mirrors,
		// non-POD Structs, Delegates) stay empty and zero-alloc unless actually used.
		Values.Reserve(Num);
	}

	/** Clear all entries while retaining hash-table bucket capacity for zero-alloc per-frame reuse. */
	void Reset()
	{
		Values.Reset();
		if (!ActorValues.IsEmpty()) { ActorValues.Reset(); }
		if (!ObjectValues.IsEmpty()) { ObjectValues.Reset(); }
		if (!DelegateValues.IsEmpty()) { DelegateValues.Reset(); }
		if (!StructValues.IsEmpty()) { StructValues.Reset(); }
	}

	bool IsEmpty() const
	{
		return Values.IsEmpty()
			&& ActorValues.IsEmpty()
			&& ObjectValues.IsEmpty()
			&& DelegateValues.IsEmpty()
			&& StructValues.IsEmpty();
	}

	/** Drop any value stored under Name across every storage class
	 *  (Values / ActorValues / ObjectValues / StructValues / DelegateValues).
	 *  After this call, `HasValue(Name)` returns false and downstream reads
	 *  fall through to the type asset's authored default.
	 *
	 *  Used by failure paths in `SetStruct` so a refused setter call does not
	 *  silently leave a previous-shape stale value live under the same name - the contract is "failed setter = no value here", not "old value
	 *  preserved". Public so callers that want to explicitly clear a slot
	 *  (e.g. a designer-driven "reset to default" affordance) have a single
	 *  entry point that handles all five maps. */
	void RemoveValue(FName Name)
	{
		if (!Values.IsEmpty()) { Values.Remove(Name); }
		if (!ActorValues.IsEmpty()) { ActorValues.Remove(Name); }
		if (!ObjectValues.IsEmpty()) { ObjectValues.Remove(Name); }
		if (!StructValues.IsEmpty()) { StructValues.Remove(Name); }
		if (!DelegateValues.IsEmpty()) { DelegateValues.Remove(Name); }
	}

	void StoreValue(FName Name, FComposableCameraParameterValue&& Entry)
	{
		if (!ActorValues.IsEmpty()) { ActorValues.Remove(Name); }
		if (!ObjectValues.IsEmpty()) { ObjectValues.Remove(Name); }
		if (!DelegateValues.IsEmpty()) { DelegateValues.Remove(Name); }
		if (!StructValues.IsEmpty()) { StructValues.Remove(Name); }

		if (Entry.PinType == EComposableCameraPinType::Actor && Entry.Data.Num() == sizeof(AActor*))
		{
			AActor* ActorValue = nullptr;
			Entry.Get<AActor*>(ActorValue);
			ActorValues.Add(Name, ActorValue);
		}
		else if (Entry.PinType == EComposableCameraPinType::Object && Entry.Data.Num() == sizeof(UObject*))
		{
			UObject* ObjectValue = nullptr;
			Entry.Get<UObject*>(ObjectValue);
			ObjectValues.Add(Name, ObjectValue);
		}

		Values.Add(Name, MoveTemp(Entry));
	}

	/** Set a non-POD struct parameter. The struct is copied into a fresh
	 *  FInstancedStruct via InitializeAs(StructType, Memory), which runs the
	 *  proper per-property copy (FString operator=, TArray copy, UObject ptr
	 *  etc.) and owns the result for the lifetime of this map entry. The
	 *  parallel `Values` / `ActorValues` / `ObjectValues` / `DelegateValues`
	 *  entries under the same Name are cleared so a subsequent Get-by-name
	 *  cannot read a stale POD-shaped entry for what is now a struct value. */
	void SetStruct(FName Name, const UScriptStruct* Struct, const void* Memory)
	{
		if (!Struct || !Memory)
		{
			// Failed setter call (caller passed garbage). Clear any prior
			// entry under this name so a downstream Get-by-name doesn't
			// return a stale POD-shaped value the caller intended to
			// replace -"failed = no value", not "failed = preserve old".
			RemoveValue(Name);
			return;
		}
		// Defense-in-depth: refuse to wrap our own infrastructure structs.
		// The Blueprint compiler can emit bytecode that resolves the
		// CustomStructureParam wildcard 'Value' arg to the FIRST arg's
		// type instead of the actually-wired type (a known UE BP bug for
		// certain wiring shapes -- e.g. literal default on a struct pin
		// without a wired Make node). When that happens, SetStruct would
		// be called with Struct = FComposableCameraParameterBlock::
		// StaticStruct() and Memory = some bogus stack location, and
		// FInstancedStruct::InitializeAs's CopyScriptStruct walks the
		// ParameterBlock's TMap fields reading bogus pointers, crashing
		// in TSet::operator=. Refuse the call instead.
		if (Struct == StaticStruct()
			|| Struct == FComposableCameraParameterValue::StaticStruct())
		{
			// Known UE 5.6 BP wildcard bug: when a CustomStructureParam pin
			// receives a pin-default literal routed through a MakeLiteral
			// intermediate (e.g. K2 Activate Camera Override Pin of type
			// Vector3D with a typed default like "(0,0,10000)"), the emitted
			// bytecode resolves the wildcard arg's FProperty to the
			// function's FIRST parameter type (FComposableCameraParameterBlock)
			// instead of the actual wired type (FVector). Calling
			// FInstancedStruct::InitializeAs with that mis-typed Struct +
			// the value bytes intended for FVector crashes inside
			// CopyScriptStruct (TSet::operator= on bogus memory).
			//
			// Workaround at the BP author level: wire a Make Vector / Make
			// Rotator / etc. node into the Override Pin instead of typing
			// the literal default directly. The wired path takes a different
			// ExpandNode branch (MovePinLinksToIntermediate) whose bytecode
			// is unaffected.
			//
			// Long-term fix is to refactor K2 ExpandNode to dispatch per
			// pin type to typed setters (SetParameterBlockVector etc.) so
			// the CustomStructureParam wildcard is only used for non-POD
			// struct values where it's actually needed; tracked separately.
			//
			// Until then, log once per call and refuse the setter so the
			// ApplyParameterBlock InitialValueString fallback handles the
			// missing value rather than silently corrupting memory.
			UE_LOG(LogComposableCameraSystem, Verbose,
				TEXT("SetStruct refused for CCS infrastructure type '%s'. K2 SetParameterBlockValue CustomThunk received a mis-typed wildcard arg from the BP compiler. With the typed-setter dispatch in K2 ExpandNode this should not normally trigger -- if you see this fire, the wildcard fallback (Enum / arbitrary Struct / Delegate) hit the same bug pattern and the value will silently not propagate."),
				*Struct->GetName());
			// Refused setter. Clear any stale parallel-map entry so the
			// runtime ApplyParameterBlock InitialValueString fallback (rather
			// than a previous-shape POD value under the same name) determines
			// what the variable resolves to.
			RemoveValue(Name);
			return;
		}

		// Success path: clear every other storage class first, then add the
		// fresh struct slot. RemoveValue covers Values / ActorValues /
		// ObjectValues / StructValues / DelegateValues. The StructValues
		// remove is harmless here (we re-Add immediately after) and keeps
		// the helper's "drop everything under Name" contract uniform.
		RemoveValue(Name);

		FInstancedStruct Slot;
		Slot.InitializeAs(Struct, static_cast<const uint8*>(Memory));
		StructValues.Add(Name, MoveTemp(Slot));
	}

	void AddReferencedObjects(FReferenceCollector& Collector);
	void PostSerialize(const FArchive& Ar);
#if WITH_EDITOR
	/** Reset and remove any StructValues or byte-stored Struct Values matching or nesting ChangedStruct before in-place UserDefinedStruct edits mutate its layout. Returns true if anything matched/removed. */
	bool ResetStructValuesForStructChange(const UScriptStruct* ChangedStruct);
#endif

	/**
	 * Engine reflection hook. Called automatically by `AddPropertyReferencesWithStructARO`
	 * (and any UPROPERTY-driven GC walk that reaches this struct) once the matching
	 * `TStructOpsTypeTraits` opt-in is declared below. Without this hook, embedding the
	 * struct as a UPROPERTY (`UComposableCameraPatchInstance::CachedParameters`,
	 * `UComposableCameraLevelSequenceComponent` overlay surfaces, ...) only walked the
	 * struct's reflected fields -`ActorValues` / `ObjectValues` / `StructValues` are
	 * `UPROPERTY` so reflection sees them, but `DelegateValues` is non-`UPROPERTY` and
	 * the `FScriptDelegate`'s bound target's strong-mark step (see `AddReferencedObjects`
	 * body) was therefore unreachable from any reflection-driven owner. Same hole for
	 * the `StructValues`-side `UScriptStruct` mark: reflection walks members, not type
	 * identity. Routing through `AddReferencedObjects` closes both gaps.
	 *
	 * Const because the trait expects `const`; the implementation `const_cast`s through
	 * to the non-const `AddReferencedObjects` since `FReferenceCollector::AddReferencedObject`
	 * needs a mutable `TObjectPtr<>&` reference.
	 */
	void AddStructReferencedObjects(FReferenceCollector& Collector) const
	{
		const_cast<FComposableCameraParameterBlock*>(this)->AddReferencedObjects(Collector);
	}

	/** Set a bool parameter. */
	void SetBool(FName Name, bool Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<bool>(EComposableCameraPinType::Bool, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set an int32 parameter. */
	void SetInt32(FName Name, int32 Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<int32>(EComposableCameraPinType::Int32, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a float parameter. */
	void SetFloat(FName Name, float Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<float>(EComposableCameraPinType::Float, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a double parameter. */
	void SetDouble(FName Name, double Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<double>(EComposableCameraPinType::Double, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a Vector parameter. */
	void SetVector(FName Name, const FVector& Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<FVector>(EComposableCameraPinType::Vector3D, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a Rotator parameter. */
	void SetRotator(FName Name, const FRotator& Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<FRotator>(EComposableCameraPinType::Rotator, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a Transform parameter. */
	void SetTransform(FName Name, const FTransform& Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<FTransform>(EComposableCameraPinType::Transform, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set an Actor pointer parameter. */
	void SetActor(FName Name, AActor* Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<AActor*>(EComposableCameraPinType::Actor, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a UObject pointer parameter. */
	void SetObject(FName Name, UObject* Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<UObject*>(EComposableCameraPinType::Object, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set an FName parameter. FName is POD (NAME_INDEX + NAME_NUMBER, 8 bytes) and
	 *  is memcpy-safe in the type-erased data storage. */
	void SetName(FName Name, FName Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<FName>(EComposableCameraPinType::Name, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set an enum parameter. Enums are always normalized to int64 in the data
	 *  storage, regardless of the backing property's actual underlying width.
	 *  The narrow-cast into the final storage happens at resolve time, where the
	 *  owning FProperty is known (see WriteEnumInt64ToProperty). */
	void SetEnum(FName Name, int64 Value)
	{
		FComposableCameraParameterValue Entry;
		Entry.Set<int64>(EComposableCameraPinType::Enum, Value);
		StoreValue(Name, MoveTemp(Entry));
	}

	/** Set a single-cast delegate binding. The delegate is stored in a parallel
	 *  map (not the POD byte array) and applied at activation time via
	 *  ApplyDelegateBindings on the type asset. */
	void SetDelegate(FName Name, const FScriptDelegate& Value)
	{
		if (!Values.IsEmpty()) { Values.Remove(Name); }
		if (!ActorValues.IsEmpty()) { ActorValues.Remove(Name); }
		if (!ObjectValues.IsEmpty()) { ObjectValues.Remove(Name); }
		if (!StructValues.IsEmpty()) { StructValues.Remove(Name); }
		DelegateValues.Add(Name, Value);
	}

	/** Check if a parameter exists by name (POD / actor / object / struct / delegate). */
	bool HasValue(FName Name) const
	{
		return Values.Contains(Name) || ActorValues.Contains(Name) || ObjectValues.Contains(Name)
			|| StructValues.Contains(Name) || DelegateValues.Contains(Name);
	}

	/** Try to get a typed value. Returns false if not found or type mismatch. */
	template<typename T>
	bool Get(FName Name, T& OutValue) const
	{
		if (const FComposableCameraParameterValue* Found = Values.Find(Name))
		{
			return Found->Get<T>(OutValue);
		}
		return false;
	}

	/** Copy a parameter's raw bytes into a destination buffer, with strict
	 *  PinType + exact-size validation, plus exact type identity for generic Structs.
	 *
	 *  Returns the number of bytes copied (== DestSize on success), or 0 on
	 *  any of: parameter not found, PinType mismatch, Data.Num() != DestSize,
	 *  or a generic Struct with missing/mismatched source or destination type.
	 *
	 *  Strict validation rationale: the prior signature accepted any source
	 *  size `<= DestSize` and silently memcpy'd. A stale row entry that
	 *  stored a Float (4 B Data) under a name now bound to an Actor target
	 *  slot (8 B Dest) landed 4 bytes of float data in the lower half of the
	 *  slot and left the upper 4 bytes whatever was already there; the
	 *  immediately following `RefreshReferenceSlot` reinterpreted the result
	 *  as `AActor*` and registered a fake pointer with the GC mirror. Next
	 *  sweep crashed. Equality-on-size plus a PinType match forces a clean
	 *  miss for any shape-wrong entry, and the caller's existing zero-init
	 *  of the destination keeps the slot empty rather than half-populated.
	 *
	 *  Generic Struct callers must provide ExpectedStructType. Equal byte sizes
	 *  do not establish compatibility: FGuid and FLinearColor both occupy 16 B.
	 *  Missing identity is rejected rather than inferred from the destination.
	 *  Structs requiring typed storage are also rejected, including hand-authored
	 *  or legacy byte entries that bypassed ParameterValue::Set.
	 */
	int32 CopyRawTo(
		FName Name,
		uint8* Dest,
		int32 DestSize,
		EComposableCameraPinType ExpectedPinType,
		const UScriptStruct* ExpectedStructType = nullptr) const
	{
		const FComposableCameraParameterValue* Found = Values.Find(Name);
		if (!Found || !Dest || DestSize <= 0)
		{
			return 0;
		}
		if (Found->PinType != ExpectedPinType)
		{
			return 0;
		}
		if (Found->Data.Num() != DestSize)
		{
			return 0;
		}
		if (ExpectedPinType == EComposableCameraPinType::Struct
			&& (!ExpectedStructType || Found->StructType != ExpectedStructType
				|| !IsBytewiseSafeStruct(ExpectedStructType)))
		{
			return 0;
		}
		if (ExpectedPinType == EComposableCameraPinType::Actor)
		{
			AActor* Value = nullptr;
			if (!Found->Get<AActor*>(Value)) return 0;
			FMemory::Memcpy(Dest, &Value, sizeof(Value));
		}
		else if (ExpectedPinType == EComposableCameraPinType::Object)
		{
			UObject* Value = nullptr;
			if (!Found->Get<UObject*>(Value)) return 0;
			FMemory::Memcpy(Dest, &Value, sizeof(Value));
		}
		else
		{
			FMemory::Memcpy(Dest, Found->Data.GetData(), DestSize);
		}
		return DestSize;
	}

	/**
	 * Parse a serialized string into a typed entry and store it under ParameterName.
	 *
	 * This is the single string-to-typed-value entry point shared by the DataTable
	 * activation path and the DataTable row property-type customization. The two
	 * sides must round-trip through the same parser so that anything you can type
	 * in the editor is accepted identically at runtime.
	 *
	 * Supported types:
	 *   Bool, Int32, Float, Double: LexFromString
	 *   Vector2D/3D/4, Rotator, Transform: ImportText on the matching core struct
	 *   Struct: ImportText on the provided StructType
	 *   Object: Resolved via FSoftObjectPath and sync-loaded
	 *   Name: FName::FromString (no Unicode canonicalization)
	 *   Enum: UEnum::GetValueByNameString, stored as int64
	 *
	 * Unsupported (returns false, writes OutError):
	 *   Actor. Actors are world-scoped and cannot be resolved from a DataTable
	 *           asset. Use Object with a soft path to a CDO/archetype instead if
	 *           you need a class reference.
	 *
	 * @param OutBlock        Parameter block to write into.
	 * @param ParameterName   Key the entry is stored under in OutBlock.Values.
	 * @param PinType         Target pin type. Dispatches the parse branch.
	 * @param StructType      Only read when PinType == Struct; ignored otherwise.
	 * @param EnumType        Only read when PinType == Enum; ignored otherwise.
	 *                        Used to parse the display / authored name back to an
	 *                        int64 value (UEnum::GetValueByNameString).
	 * @param ValueString     The serialized value. Empty input is treated as a
	 *                        parse failure so callers can decide whether to fall
	 *                        back to the node pin's authored default.
	 * @param OutError        Optional human-readable error written on failure.
	 * @return                true on success, false otherwise. On failure the
	 *                        OutBlock is left untouched for this key.
	 */
	static bool ApplyStringValue(
		FComposableCameraParameterBlock& OutBlock,
		FName ParameterName,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		const FString& ValueString,
		FString* OutError = nullptr);
};

template<>
struct TStructOpsTypeTraits<FComposableCameraParameterBlock>
	: public TStructOpsTypeTraitsBase2<FComposableCameraParameterBlock>
{
	enum
	{
		// Route GC mark through `AddStructReferencedObjects` whenever the
		// engine reflection walker reaches this struct (e.g. through an
		// owning `UPROPERTY FComposableCameraParameterBlock CachedParameters`
		// or an explicit `Collector.AddPropertyReferencesWithStructARO(
		// FComposableCameraParameterBlock::StaticStruct(), &ParamBlock)`).
		// Without the trait, the walker would only walk reflected fields
		// -`DelegateValues` is non-UPROPERTY, so its strong-mark step on
		// the `FScriptDelegate` target would be unreachable from every
		// reflection-driven owner, and the bound-object would silently
		// become eligible for collection.
		WithAddStructReferencedObjects = true,
		WithPostSerialize = true,
	};
};
