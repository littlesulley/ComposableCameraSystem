// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "LevelSequence/ComposableCameraExposedBagUtils.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "UObject/UnrealType.h"
#if WITH_EDITOR
#include "Misc/DataValidation.h"
#include "UObject/ObjectSaveContext.h"
#include "DataAssets/ComposableCameraAssetValidation.h"
#endif

const FName FComposableCameraInternalVariable::InitialValuePropertyName(TEXT("InitialValue"));

bool FComposableCameraInternalVariable::HasTypedInitialValue() const
{
	const FPropertyBagPropertyDesc* Desc = InitialValueBag.FindPropertyDescByName(InitialValuePropertyName);
	return Desc && UE::ComposableCameras::ExposedBag::MatchesPinType(*Desc, VariableType, StructType, EnumType);
}

bool FComposableCameraInternalVariable::MigrateLegacyInitialValueString()
{
	if (HasTypedInitialValue() || InitialValueString.IsEmpty())
	{
		return false;
	}

	if (UE::ComposableCameras::ExposedBag::SetBagValueFromString(
		InitialValueBag, InitialValuePropertyName, VariableType, StructType, EnumType, InitialValueString))
	{
		InitialValueString.Reset();
		return true;
	}
	return false;
}

FString FComposableCameraInternalVariable::GetInitialValueAsString() const
{
	FString Out;
	if (UE::ComposableCameras::ExposedBag::CopyBagValueToString(
		InitialValueBag, InitialValuePropertyName, VariableType, StructType, EnumType, Out))
	{
		return Out;
	}
	return InitialValueString;
}

bool FComposableCameraInternalVariable::CopyInitialValueIntoBlock(
	FComposableCameraParameterBlock& OutBlock,
	FString* OutError) const
{
	if (HasTypedInitialValue())
	{
		UE::ComposableCameras::ExposedBag::CopyBagValueIntoBlock(
			InitialValueBag,
			InitialValuePropertyName,
			VariableType,
			StructType,
			EnumType,
			OutBlock,
			VariableName);
		return true;
	}

	if (InitialValueString.IsEmpty())
	{
		return false;
	}

	return FComposableCameraParameterBlock::ApplyStringValue(
		OutBlock,
		VariableName,
		VariableType,
		StructType,
		EnumType,
		InitialValueString,
		OutError);
}

namespace ComposableCameraTypeAssetPrivate
{
	/** Import complete values through canonical object slots; raw copies are POD-only. */
	static bool CopyParameterIntoByteSlot(const FComposableCameraParameterBlock& Parameters,
		FName Name, FComposableCameraRuntimeDataBlock& DataBlock, int32 Offset,
		int32 Size, EComposableCameraPinType PinType, const UScriptStruct* StructType)
	{
		const auto* Shape = DataBlock.SlotShapes.Find(Offset);
		if (!Shape || Shape->PinType != PinType || Shape->Size != Size
			|| Size <= 0 || Offset < 0 || Offset > DataBlock.Storage.Num() - Size) return false;
		if (PinType == EComposableCameraPinType::Struct
			&& (!StructType || Shape->StructType != StructType)) return false;
		if (PinType == EComposableCameraPinType::Actor)
		{
			AActor* Value = nullptr;
			if (Size != sizeof(Value) || !DataBlock.ActorReferenceSlots.Contains(Offset)
				|| !Parameters.Get<AActor*>(Name, Value)) return false;
			DataBlock.WriteValue<AActor*>(Offset, Value);
			return true;
		}
		if (PinType == EComposableCameraPinType::Object)
		{
			UObject* Value = nullptr;
			if (Size != sizeof(Value) || !DataBlock.ObjectReferenceSlots.Contains(Offset)
				|| !Parameters.Get<UObject*>(Name, Value)) return false;
			DataBlock.WriteValue<UObject*>(Offset, Value);
			return true;
		}
		return Parameters.CopyRawTo(Name, DataBlock.Storage.GetData() + Offset,
			Size, PinType, StructType) == Size;
	}

	/**
	 * Parse a variable's InitialValueString into a destination byte span using
	 * the same parser the DataTable row activation path uses.
	 *
	 * We route through FComposableCameraParameterBlock::ApplyStringValue +
	 * CopyRawTo rather than duplicating the type-dispatching parser: this
	 * guarantees that any value authored in a DataTable row, a K2 node default,
	 * or an InitialValueString is interpreted identically.
	 *
	 * No-ops on empty InitialValueString, unsupported types, or destination
	 * size mismatch. Never partially writes. Either the whole typed value
	 * lands in Dest or nothing does.
	 */
	static void ApplyInitialValueToSlot(
		const FComposableCameraInternalVariable& Var,
		FComposableCameraRuntimeDataBlock& DataBlock,
		int32 Offset,
		int32 DestSize,
		const TCHAR* OwnerName)
	{
		if (DestSize <= 0 || (!Var.HasTypedInitialValue() && Var.InitialValueString.IsEmpty()))
		{
			return;
		}

		FComposableCameraParameterBlock Scratch;
		FString ParseError;
		const bool bOk = Var.CopyInitialValueIntoBlock(Scratch, &ParseError);

		if (!bOk)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ApplyInitialValueToSlot: [%s] variable '%s' initial value parse failed (%s). Slot left zero-initialized."),
				OwnerName, *Var.VariableName.ToString(), *ParseError);
			return;
		}

		CopyParameterIntoByteSlot(Scratch, Var.VariableName, DataBlock, Offset,
			DestSize, Var.VariableType, Var.StructType);
	}
}

FString UComposableCameraTypeAsset::GetExposedParameterDefaultValue(
	const FComposableCameraExposedParameter& Param) const
{
	// Validate target node index.
	if (!NodeTemplates.IsValidIndex(Param.TargetNodeIndex))
	{
		return FString();
	}

	const UComposableCameraCameraNodeBase* Node = NodeTemplates[Param.TargetNodeIndex];
	if (!Node)
	{
		return FString();
	}

	// Check per-instance override first.
	if (NodePinOverrides.IsValidIndex(Param.TargetNodeIndex))
	{
		for (const FComposableCameraPinOverride& Override : NodePinOverrides[Param.TargetNodeIndex].Overrides)
		{
			if (Override.PinName == Param.TargetPinName && Override.bHasDefaultOverride)
			{
				return Override.DefaultValueOverride;
			}
		}
	}

	// Fall back to the class-level pin declaration default.
	TArray<FComposableCameraNodePinDeclaration> Pins;
	Node->GatherAllPinDeclarations(Pins);
	for (const FComposableCameraNodePinDeclaration& Decl : Pins)
	{
		if (Decl.PinName == Param.TargetPinName)
		{
			return Decl.DefaultValueString;
		}
	}

	return FString();
}

FComposableCameraRuntimeDataBlock UComposableCameraTypeAsset::BuildRuntimeDataLayout() const
{
	return GetCompiledLayout()->BaseLayoutDataBlock;
}

FComposableCameraRuntimeDataBlock UComposableCameraTypeAsset::BuildRuntimeDataLayoutUncached() const
{
	FComposableCameraRuntimeDataBlock DataBlock;

	// Phase 1: Gather all output pin declarations from all nodes.
	// Each output pin gets a slot in storage.
	int32 CurrentOffset = 0;

	auto AlignOffset = [&CurrentOffset](int32 Alignment)
	{
		if (Alignment > 1)
		{
			CurrentOffset = Align(CurrentOffset, Alignment);
		}
	};

	auto RegisterReferenceSlot = [&DataBlock](EComposableCameraPinType PinType, int32 Offset)
	{
		DataBlock.RegisterReferenceSlot(PinType, Offset);
	};

	// Slot allocation helper -- returns the offset to record in the relevant
	// offset table (OutputPinOffsets / ExposedParameterOffsets / etc.), or
	// INDEX_NONE if the pin's storage size is zero (caller decides whether to
	// log + skip).
	//
	// Two storage classes converge here:
	//   * POD (or pin types whose size is known constant): bytes live in
	//     Storage at a real offset advanced by `CurrentOffset`. Reference
	//     mirror tracking happens via RegisterReferenceSlot for Actor / Object
	//     pins.
	//   * non-POD struct (USTRUCT failing IsBytewiseSafeStruct): owned typed
	//     memory lives in StructSlots; the returned synthetic offset is
	//     >= StructSlotsOffsetBase and is rejected by the byte-storage check
	//     in ReadValue / WriteValue / RegisterReferenceSlot, redirecting
	//     reads / writes / GC to the FInstancedStruct slot.
	auto AllocateSlot = [&](EComposableCameraPinType PinType, UScriptStruct* StructType) -> int32
	{
		if (PinType == EComposableCameraPinType::Struct
			&& StructType != nullptr
			&& !IsBytewiseSafeStruct(StructType))
		{
			const int32 StructOffset = DataBlock.RegisterStructSlot(StructType);
			// Record the struct slot's shape too. Templated `ReadValue<T>` /
			// `WriteValue<T>` short-circuit struct-slot offsets via the
			// `IsStructSlotOffset` early-return when T itself is a USTRUCT;
			// this entry catches the OPPOSITE mistake. A non-struct T
			// (`float` / `bool` / etc.) accessing a struct-slot offset.
			// The recorded size is 0 (sentinel. Typed struct slots don't
			// have a meaningful byte size in the Storage sense) which
			// makes `Shape->Size != sizeof(T)` reliably trip on any T
			// other than... well, no T has sizeof 0. Always rejects.
			// Record StructType too. The templated read/write path's
			// struct-slot branch verifies T::StaticStruct() == StructType
			// before CopyScriptStruct so a stale offset table cannot drive
			// a wrong-shape T into the slot's typed memory.
			DataBlock.SlotShapes.Add(StructOffset,
				FComposableCameraRuntimeDataBlock::FSlotShape{ PinType, /*Size=*/0, StructType });
			return StructOffset;
		}

		const int32 Size = GetPinTypeSize(PinType, StructType);
		const int32 Align = GetPinTypeAlignment(PinType, StructType);
		if (Size <= 0)
		{
			return INDEX_NONE;
		}
		AlignOffset(Align);
		const int32 Offset = CurrentOffset;
		DataBlock.RegisterReferenceSlot(PinType, Offset);
		// Record shape for the templated read/write path's strict
		// validation. Stored as PinType+Size. Readers compare against
		// `ExpectedPinTypeFor<T>()` and `sizeof(T)`. For POD struct slots
		// (FVector / FRotator / user POD USTRUCTs that pass
		// IsBytewiseSafeStruct) we additionally record StructType so a
		// same-size cross-struct read (e.g. `ReadValue<FCustom12B>` against
		// an `FVector` slot) is refused by the symmetric struct-type check
		// in ReadValue / WriteValue.
		UScriptStruct* RecordStructType =
			(PinType == EComposableCameraPinType::Struct) ? StructType : nullptr;
		DataBlock.SlotShapes.Add(Offset,
			FComposableCameraRuntimeDataBlock::FSlotShape{ PinType, Size, RecordStructType });
		CurrentOffset += Size;
		return Offset;
	};

	// --- Output pin slots ---
	for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
	{
		const UComposableCameraCameraNodeBase* Node = NodeTemplates[NodeIdx];
		if (!Node)
		{
			continue;
		}

		TArray<FComposableCameraNodePinDeclaration> Pins;
		Node->GatherAllPinDeclarations(Pins);

		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			if (Pin.Direction != EComposableCameraPinDirection::Output)
			{
				continue;
			}

			const int32 Offset = AllocateSlot(Pin.PinType, Pin.StructType);
			if (Offset == INDEX_NONE)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: Output pin '%s' on node %d has zero size. Skipping."),
					*Pin.PinName.ToString(), NodeIdx);
				continue;
			}

			FComposableCameraPinKey Key;
			Key.NodeIndex = NodeIdx;
			Key.PinName = Pin.PinName;
			DataBlock.OutputPinOffsets.Add(Key, Offset);
		}
	}

	// --- Compute node output pin slots ---
	//
	// Compute nodes share the same OutputPinOffsets map as camera nodes, but
	// live in an offset index space: the runtime NodeIndex used for each
	// compute node's FComposableCameraPinKey is NodeTemplates.Num() + ComputeIdx.
	// This keeps output pin keys unique across the two chains without teaching
	// the key struct to disambiguate which chain a node belongs to, and it
	// matches the duplication order the activation path uses in
	// OnTypeAssetCameraConstructed (camera nodes first, compute nodes after).
	const int32 ComputeNodeIndexBase = NodeTemplates.Num();
	for (int32 ComputeIdx = 0; ComputeIdx < ComputeNodeTemplates.Num(); ++ComputeIdx)
	{
		const UComposableCameraComputeNodeBase* Node = ComputeNodeTemplates[ComputeIdx];
		if (!Node)
		{
			continue;
		}

		TArray<FComposableCameraNodePinDeclaration> Pins;
		Node->GatherAllPinDeclarations(Pins);

		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			if (Pin.Direction != EComposableCameraPinDirection::Output)
			{
				continue;
			}

			const int32 Offset = AllocateSlot(Pin.PinType, Pin.StructType);
			if (Offset == INDEX_NONE)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: Output pin '%s' on compute node %d has zero size. Skipping."),
					*Pin.PinName.ToString(), ComputeIdx);
				continue;
			}

			FComposableCameraPinKey Key;
			Key.NodeIndex = ComputeNodeIndexBase + ComputeIdx;
			Key.PinName = Pin.PinName;
			DataBlock.OutputPinOffsets.Add(Key, Offset);
		}
	}

	// --- Exposed parameter slots ---
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		const int32 Offset = AllocateSlot(Param.PinType, Param.StructType);
		if (Offset == INDEX_NONE)
		{
			continue;
		}
		DataBlock.ExposedParameterOffsets.Add(Param.ParameterName, Offset);
	}

	// --- Per-instance default override slots ---
	//
	// For each input pin on each node template that has an authored
	// FComposableCameraPinOverride::DefaultValueOverride (bHasDefaultOverride == true),
	// allocate a storage slot. The slot will be seeded later in this function,
	// once Storage has been allocated, by parsing the override string through
	// the shared parser and memcpy'ing the typed bytes into the slot.
	//
	// This is the 3rd priority in TryResolveInputPin, ranking below wired
	// connections and exposed parameters but above the node's class-level
	// fallback. The override data lives on the parallel NodePinOverrides array
	// (see EditorDesignDoc Section 4 "Per-Instance Pin Overrides"). Legacy assets saved
	// before NodePinOverrides existed have an empty array and are silently
	// skipped. Existing nodes keep working via their UPROPERTY fallback path
	// (e.g. UComposableCameraFieldOfViewNode reads FieldOfView directly when
	// GetInputPinValue returns zero).
	//
	// Slots are allocated even for pins that are also wired or exposed; those
	// slots are harmless waste (~ a few bytes per node) and the priority
	// ordering in TryResolveInputPin ensures they're never read. Keeping the
	// allocation loop unconditional also keeps BuildRuntimeDataLayout
	// independent of which connections exist at author time.
	const bool bHasNodePinOverrides = (NodePinOverrides.Num() == NodeTemplates.Num());
	if (bHasNodePinOverrides)
	{
		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraCameraNodeBase* Node = NodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			const TArray<FComposableCameraPinOverride>& Overrides =
				NodePinOverrides[NodeIdx].Overrides;
			if (Overrides.Num() == 0)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraPinOverride& Override : Overrides)
			{
				if (!Override.bHasDefaultOverride)
				{
					continue;
				}

				const FComposableCameraNodePinDeclaration* Decl = Pins.FindByPredicate(
					[&](const FComposableCameraNodePinDeclaration& P)
					{
						return P.PinName == Override.PinName
							&& P.Direction == EComposableCameraPinDirection::Input;
					});
				if (!Decl)
				{
					// Override references a pin that no longer exists on the node
					// class (e.g. a C++ pin was renamed or removed). Skip silently
					//. The stale entry is harmless, and the next sync will drop it
					// via the normal round-trip path.
					continue;
				}
				if (Decl->PinType == EComposableCameraPinType::Actor)
				{
					// Actor defaults cannot be reconstructed from the serialized
					// string channel: actors are live world objects, not assets.
					// Allocating a default slot here would leave it zero-filled,
					// then ResolveAllInputPins would treat that zero as an
					// explicit null and clobber the node template's UPROPERTY
					// fallback. Wired/exposed Actor inputs still get real slots
					// through the connection/exposed-parameter paths below.
					continue;
				}

				const int32 Offset = AllocateSlot(Decl->PinType, Decl->StructType);
				if (Offset == INDEX_NONE)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Override.PinName;
				DataBlock.DefaultValueOffsets.Add(Key, Offset);
			}
		}
	}

	// --- Compute node per-instance default override slots ---
	//
	// Mirrors the camera-node override slot allocation above, against the
	// parallel ComputeNodePinOverrides / ComputeNodeTemplates arrays and using
	// the ComputeNodeIndexBase offset index space so FComposableCameraPinKey
	// stays unique across chains.
	const bool bHasComputeNodePinOverrides =
		(ComputeNodePinOverrides.Num() == ComputeNodeTemplates.Num());
	if (bHasComputeNodePinOverrides)
	{
		for (int32 ComputeIdx = 0; ComputeIdx < ComputeNodeTemplates.Num(); ++ComputeIdx)
		{
			const UComposableCameraComputeNodeBase* Node = ComputeNodeTemplates[ComputeIdx];
			if (!Node)
			{
				continue;
			}

			const TArray<FComposableCameraPinOverride>& Overrides =
				ComputeNodePinOverrides[ComputeIdx].Overrides;
			if (Overrides.Num() == 0)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraPinOverride& Override : Overrides)
			{
				if (!Override.bHasDefaultOverride)
				{
					continue;
				}

				const FComposableCameraNodePinDeclaration* Decl = Pins.FindByPredicate(
					[&](const FComposableCameraNodePinDeclaration& P)
					{
						return P.PinName == Override.PinName
							&& P.Direction == EComposableCameraPinDirection::Input;
					});
				if (!Decl)
				{
					continue;
				}
				if (Decl->PinType == EComposableCameraPinType::Actor)
				{
					// See camera-node default override loop above. Actor defaults
					// cannot be parsed from strings; preserve the template fallback
					// instead of creating a null runtime default slot.
					continue;
				}

				const int32 Offset = AllocateSlot(Decl->PinType, Decl->StructType);
				if (Offset == INDEX_NONE)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = ComputeNodeIndexBase + ComputeIdx;
				Key.PinName = Override.PinName;
				DataBlock.DefaultValueOffsets.Add(Key, Offset);
			}
		}
	}

	// --- Internal variable slots ---
	for (const FComposableCameraInternalVariable& Var : InternalVariables)
	{
		const int32 Offset = AllocateSlot(Var.VariableType, Var.StructType);
		if (Offset == INDEX_NONE)
		{
			continue;
		}
		DataBlock.InternalVariableOffsets.Add(Var.VariableName, Offset);
	}

	// --- Exposed variable slots ---
	//
	// ExposedVariables share the InternalVariableOffsets map. From the runtime's
	// point of view (Get/Set variable graph nodes, parameter block application,
	// per-frame reads) there is no difference between "internal" and "exposed"
	//. The only distinction is that ApplyParameterBlock consults the caller's
	// block for exposed variables while internal variables get their initial
	// value purely from InitialValueString. Unifying the offset map keeps node
	// read/write code oblivious to the split.
	//
	// Name uniqueness across InternalVariables / ExposedVariables / ExposedParameters
	// is enforced in Build() above, but we still defensively skip on collision
	// here so a stale asset load with a duplicate name doesn't silently corrupt
	// the layout.
	for (const FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (DataBlock.InternalVariableOffsets.Contains(Var.VariableName))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] exposed variable '%s' collides with an existing internal variable of the same name. Skipping. Fix the duplicate in the type asset."),
				*GetName(), *Var.VariableName.ToString());
			continue;
		}

		const int32 Offset = AllocateSlot(Var.VariableType, Var.StructType);
		if (Offset == INDEX_NONE)
		{
			continue;
		}
		DataBlock.InternalVariableOffsets.Add(Var.VariableName, Offset);
	}

	// Allocate storage.
	DataBlock.TotalSize = CurrentOffset;
	DataBlock.Storage.SetNumZeroed(CurrentOffset);

	// SeedSlot helper -- shared by camera and compute per-instance default
	// override seeding. Parses ValueString through the central ApplyStringValue
	// parser into a scratch ParameterBlock, then copies into the slot that
	// matches the offset's storage class (POD bytes vs FInstancedStruct).
	auto SeedSlot = [&DataBlock, this](
		int32 Offset,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType,
		UEnum* EnumType,
		FName Name,
		const FString& ValueString,
		int32 NodeIdx,
		const TCHAR* NodeKind)
	{
		FComposableCameraParameterBlock Scratch;
		FString ParseError;
		const bool bOk = FComposableCameraParameterBlock::ApplyStringValue(
			Scratch, Name, PinType, StructType, EnumType, ValueString, &ParseError);
		if (!bOk)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] per-instance default for pin '%s' on %s node %d failed to parse (%s). Slot left zero-initialized."),
				*GetName(), *Name.ToString(), NodeKind, NodeIdx, *ParseError);
			return;
		}

		if (DataBlock.IsStructSlotOffset(Offset))
		{
			// Non-POD struct: parser produced an FInstancedStruct in
			// Scratch.StructValues; CopyScriptStruct into the destination
			// slot's owned memory (which BuildRuntimeDataLayout already
			// InitializeAs'd to the right struct type via RegisterStructSlot).
			if (FInstancedStruct* Src = Scratch.StructValues.Find(Name))
			{
				FInstancedStruct& Dst = DataBlock.GetStructSlotMutableChecked(Offset);
				check(Dst.IsValid() && Dst.GetScriptStruct() == Src->GetScriptStruct());
				Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src->GetMemory());
			}
			return;
		}

		// POD path: CopyRawTo is a no-op on PinType / exact-size mismatch,
		// so a stale override string from a previous type never corrupts
		// the slot. Pass the pin's CURRENT PinType so a row whose value
		// happens to match the slot size but not the type (e.g., Int32 vs
		// Float, both 4 B) is rejected too.
		const int32 Size = GetPinTypeSize(PinType, StructType);
		if (Size <= 0)
		{
			return;
		}
		ComposableCameraTypeAssetPrivate::CopyParameterIntoByteSlot(Scratch, Name, DataBlock,
			Offset, Size, PinType, StructType);
	};

	// --- Seed per-instance default override slots ---
	//
	// Now that Storage exists, walk NodePinOverrides a second time and parse
	// each override string through FComposableCameraParameterBlock::ApplyStringValue
	// (the same parser the DataTable row path and internal-variable initial-value
	// path use) and memcpy the typed bytes into the slot we allocated above.
	//
	// Parse failures log once per activation and leave the slot zero-initialized
	// (the initial state after SetNumZeroed) so a stale string from a previous
	// type can't corrupt an unrelated slot.
	if (bHasNodePinOverrides)
	{
		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraCameraNodeBase* Node = NodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			const TArray<FComposableCameraPinOverride>& Overrides =
				NodePinOverrides[NodeIdx].Overrides;
			if (Overrides.Num() == 0)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraPinOverride& Override : Overrides)
			{
				if (!Override.bHasDefaultOverride)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Override.PinName;
				const int32* Offset = DataBlock.DefaultValueOffsets.Find(Key);
				if (!Offset)
				{
					// Slot wasn't allocated (declaration not found, zero size);
					// nothing to seed.
					continue;
				}

				const FComposableCameraNodePinDeclaration* Decl = Pins.FindByPredicate(
					[&](const FComposableCameraNodePinDeclaration& P)
					{
						return P.PinName == Override.PinName
							&& P.Direction == EComposableCameraPinDirection::Input;
					});
				if (!Decl)
				{
					// Can't happen in practice because slot allocation above
					// uses the same predicate, but guard anyway so a future
					// refactor of either loop can't produce an out-of-bounds
					// write if they drift apart.
					continue;
				}

				SeedSlot(*Offset, Decl->PinType, Decl->StructType, Decl->EnumType,
					Override.PinName, Override.DefaultValueOverride, NodeIdx, TEXT("camera"));
			}
		}
	}

	// --- Seed compute node per-instance default override slots ---
	//
	// Mirrors the camera-node seed loop above. Walks ComputeNodePinOverrides
	// with the ComputeNodeIndexBase offset index space so the pin key lookup
	// matches the slots allocated earlier in the layout pass.
	if (bHasComputeNodePinOverrides)
	{
		for (int32 ComputeIdx = 0; ComputeIdx < ComputeNodeTemplates.Num(); ++ComputeIdx)
		{
			const UComposableCameraComputeNodeBase* Node = ComputeNodeTemplates[ComputeIdx];
			if (!Node)
			{
				continue;
			}

			const TArray<FComposableCameraPinOverride>& Overrides =
				ComputeNodePinOverrides[ComputeIdx].Overrides;
			if (Overrides.Num() == 0)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraPinOverride& Override : Overrides)
			{
				if (!Override.bHasDefaultOverride)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = ComputeNodeIndexBase + ComputeIdx;
				Key.PinName = Override.PinName;
				const int32* Offset = DataBlock.DefaultValueOffsets.Find(Key);
				if (!Offset)
				{
					continue;
				}

				const FComposableCameraNodePinDeclaration* Decl = Pins.FindByPredicate(
					[&](const FComposableCameraNodePinDeclaration& P)
					{
						return P.PinName == Override.PinName
							&& P.Direction == EComposableCameraPinDirection::Input;
					});
				if (!Decl)
				{
					continue;
				}

				SeedSlot(*Offset, Decl->PinType, Decl->StructType, Decl->EnumType,
					Override.PinName, Override.DefaultValueOverride, ComputeIdx, TEXT("compute"));
			}
		}
	}

	// Phase 2: Build the connection and exposure mappings for input pins.
	//
	// Every Add into InputPinSourceOffsets / ExposedInputPinOffsets is type-
	// validated against BOTH source and target pin declarations. The previous
	// behavior validated only that the source offset existed, so a stale asset
	// (saved before a pin was renamed / retyped), a hand-edited asset, or a
	// schema-bypass code path could wire a Float source into an Actor target.
	// The runtime would then read sizeof(AActor*) bytes from a 4-byte float
	// slot and dereference garbage as a UObject pointer, crashing inside
	// CopySlot's struct/POD discrimination check or at the first AActor::*
	// call.
	//
	// Per-node pin declarations are cached on first lookup because the same
	// target node typically receives several wired/exposed/variable inputs;
	// repeating GatherAllPinDeclarations once per Add would scale poorly on
	// graphs with high pin density. Cache key is the runtime NodeIndex space
	// (NodeTemplates < ComputeNodeIndexBase <=ComputeNodeTemplates).
	//
	// Storage uses TUniquePtr<TArray<...>> so the inner TArray's address stays
	// stable across cache growth. TMap::Add can rehash and move its values,
	// but the heap-allocated TArray that TUniquePtr owns does not. Without
	// this indirection, holding a pointer into one cached node's pin array
	// across a FindPinDecl call for a second node could deref reallocated
	// memory.
	TMap<int32, TUniquePtr<TArray<FComposableCameraNodePinDeclaration>>> NodePinCache;

	auto GetNodePinDecls = [&](int32 RuntimeNodeIndex) -> const TArray<FComposableCameraNodePinDeclaration>*
	{
		if (TUniquePtr<TArray<FComposableCameraNodePinDeclaration>>* Cached = NodePinCache.Find(RuntimeNodeIndex))
		{
			return Cached->Get();
		}
		TUniquePtr<TArray<FComposableCameraNodePinDeclaration>> Pins =
			MakeUnique<TArray<FComposableCameraNodePinDeclaration>>();
		if (RuntimeNodeIndex >= ComputeNodeIndexBase)
		{
			const int32 ComputeIdx = RuntimeNodeIndex - ComputeNodeIndexBase;
			if (!ComputeNodeTemplates.IsValidIndex(ComputeIdx) || !ComputeNodeTemplates[ComputeIdx])
			{
				return nullptr;
			}
			ComputeNodeTemplates[ComputeIdx]->GatherAllPinDeclarations(*Pins);
		}
		else
		{
			if (!NodeTemplates.IsValidIndex(RuntimeNodeIndex) || !NodeTemplates[RuntimeNodeIndex])
			{
				return nullptr;
			}
			NodeTemplates[RuntimeNodeIndex]->GatherAllPinDeclarations(*Pins);
		}
		const TArray<FComposableCameraNodePinDeclaration>* RawPtr = Pins.Get();
		NodePinCache.Add(RuntimeNodeIndex, MoveTemp(Pins));
		return RawPtr;
	};

	auto FindPinDecl = [&](int32 RuntimeNodeIndex, FName PinName, EComposableCameraPinDirection Dir)
		-> const FComposableCameraNodePinDeclaration*
	{
		const TArray<FComposableCameraNodePinDeclaration>* Pins = GetNodePinDecls(RuntimeNodeIndex);
		if (!Pins)
		{
			return nullptr;
		}
		return Pins->FindByPredicate([&](const FComposableCameraNodePinDeclaration& P)
		{
			return P.PinName == PinName && P.Direction == Dir;
		});
	};

	// Type-compatibility predicate. PinType must match exactly; for Struct
	// pins the StructType must match; for Enum pins the EnumType must match.
	// Other carrier metadata (DisplayName, Required, DefaultValue, Tooltip,
	// SignatureFunction) is irrelevant. Only what determines storage layout
	// and runtime read/write width matters here.
	auto ArePinTypesCompatible = [](
		EComposableCameraPinType TypeA, const UScriptStruct* StructA, const UEnum* EnumA,
		EComposableCameraPinType TypeB, const UScriptStruct* StructB, const UEnum* EnumB) -> bool
	{
		if (TypeA != TypeB)
		{
			return false;
		}
		if (TypeA == EComposableCameraPinType::Struct && StructA != StructB)
		{
			return false;
		}
		if (TypeA == EComposableCameraPinType::Enum && EnumA != EnumB)
		{
			return false;
		}
		return true;
	};

	// Wired connections: input pin ->source output pin offset.
	for (const FComposableCameraPinConnection& Conn : PinConnections)
	{
		FComposableCameraPinKey SourceKey;
		SourceKey.NodeIndex = Conn.SourceNodeIndex;
		SourceKey.PinName = Conn.SourcePinName;

		const int32* SourceOffset = DataBlock.OutputPinOffsets.Find(SourceKey);
		if (!SourceOffset)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Connection source pin '%s' on node %d not found. Skipping wire."),
				*GetName(), *Conn.SourcePinName.ToString(), Conn.SourceNodeIndex);
			continue;
		}

		const FComposableCameraNodePinDeclaration* SourceDecl =
			FindPinDecl(Conn.SourceNodeIndex, Conn.SourcePinName, EComposableCameraPinDirection::Output);
		const FComposableCameraNodePinDeclaration* TargetDecl =
			FindPinDecl(Conn.TargetNodeIndex, Conn.TargetPinName, EComposableCameraPinDirection::Input);
		if (!SourceDecl || !TargetDecl)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Connection target pin '%s' on node %d not declared (source pin '%s' on node %d). Skipping wire."),
				*GetName(), *Conn.TargetPinName.ToString(), Conn.TargetNodeIndex,
				*Conn.SourcePinName.ToString(), Conn.SourceNodeIndex);
			continue;
		}
		if (!ArePinTypesCompatible(
			SourceDecl->PinType, SourceDecl->StructType, SourceDecl->EnumType,
			TargetDecl->PinType, TargetDecl->StructType, TargetDecl->EnumType))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Connection pin-type mismatch: source '%s' on node %d (PinType=%d) ->target '%s' on node %d (PinType=%d). Skipping wire to prevent runtime read of incompatible-shape bytes."),
				*GetName(),
				*Conn.SourcePinName.ToString(), Conn.SourceNodeIndex, static_cast<int32>(SourceDecl->PinType),
				*Conn.TargetPinName.ToString(), Conn.TargetNodeIndex, static_cast<int32>(TargetDecl->PinType));
			continue;
		}

		FComposableCameraPinKey TargetKey;
		TargetKey.NodeIndex = Conn.TargetNodeIndex;
		TargetKey.PinName = Conn.TargetPinName;
		DataBlock.InputPinSourceOffsets.Add(TargetKey, *SourceOffset);
	}

	// Compute-chain wired connections. ComputePinConnections stores indices
	// in the compute node index space (0..ComputeNodeTemplates.Num()-1) on
	// both endpoints; the schema prevents cross-chain data wires so we never
	// see a camera-node endpoint on either side of one of these. Offset both
	// endpoints into the runtime NodeIndex space (NodeTemplates.Num() + idx)
	// so the lookups hit the compute output pin slots allocated above.
	for (const FComposableCameraPinConnection& Conn : ComputePinConnections)
	{
		const int32 RuntimeSourceIdx = ComputeNodeIndexBase + Conn.SourceNodeIndex;
		const int32 RuntimeTargetIdx = ComputeNodeIndexBase + Conn.TargetNodeIndex;

		FComposableCameraPinKey SourceKey;
		SourceKey.NodeIndex = RuntimeSourceIdx;
		SourceKey.PinName = Conn.SourcePinName;

		const int32* SourceOffset = DataBlock.OutputPinOffsets.Find(SourceKey);
		if (!SourceOffset)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Compute connection source pin '%s' on compute node %d not found. Skipping wire."),
				*GetName(), *Conn.SourcePinName.ToString(), Conn.SourceNodeIndex);
			continue;
		}

		const FComposableCameraNodePinDeclaration* SourceDecl =
			FindPinDecl(RuntimeSourceIdx, Conn.SourcePinName, EComposableCameraPinDirection::Output);
		const FComposableCameraNodePinDeclaration* TargetDecl =
			FindPinDecl(RuntimeTargetIdx, Conn.TargetPinName, EComposableCameraPinDirection::Input);
		if (!SourceDecl || !TargetDecl)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Compute connection target pin '%s' on compute node %d not declared (source pin '%s' on compute node %d). Skipping wire."),
				*GetName(), *Conn.TargetPinName.ToString(), Conn.TargetNodeIndex,
				*Conn.SourcePinName.ToString(), Conn.SourceNodeIndex);
			continue;
		}
		if (!ArePinTypesCompatible(
			SourceDecl->PinType, SourceDecl->StructType, SourceDecl->EnumType,
			TargetDecl->PinType, TargetDecl->StructType, TargetDecl->EnumType))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Compute connection pin-type mismatch: source '%s' on compute node %d (PinType=%d) ->target '%s' on compute node %d (PinType=%d). Skipping wire."),
				*GetName(),
				*Conn.SourcePinName.ToString(), Conn.SourceNodeIndex, static_cast<int32>(SourceDecl->PinType),
				*Conn.TargetPinName.ToString(), Conn.TargetNodeIndex, static_cast<int32>(TargetDecl->PinType));
			continue;
		}

		FComposableCameraPinKey TargetKey;
		TargetKey.NodeIndex = RuntimeTargetIdx;
		TargetKey.PinName = Conn.TargetPinName;
		DataBlock.InputPinSourceOffsets.Add(TargetKey, *SourceOffset);
	}

	// Exposed parameters: input pin ->parameter slot offset.
	//
	// Source side here is the FComposableCameraExposedParameter record itself
	//. It carries its own (PinType, StructType, EnumType) mirrored from the
	// pin it was originally exposed from. Validate the mirror still matches
	// the target node's current pin declaration so a parameter that was
	// exposed before its underlying pin's type was changed in C++ doesn't
	// silently route bytes of one shape into a slot of another shape.
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		const int32* ParamOffset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName);
		if (!ParamOffset)
		{
			continue;
		}

		const FComposableCameraNodePinDeclaration* TargetDecl =
			FindPinDecl(Param.TargetNodeIndex, Param.TargetPinName, EComposableCameraPinDirection::Input);
		if (!TargetDecl)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Exposed parameter '%s' targets undeclared pin '%s' on node %d. Skipping exposure."),
				*GetName(), *Param.ParameterName.ToString(),
				*Param.TargetPinName.ToString(), Param.TargetNodeIndex);
			continue;
		}
		if (!ArePinTypesCompatible(
			Param.PinType, Param.StructType, Param.EnumType,
			TargetDecl->PinType, TargetDecl->StructType, TargetDecl->EnumType))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Exposed parameter '%s' (PinType=%d) shape no longer matches target pin '%s' on node %d (PinType=%d). Skipping exposure. Re-expose the pin to refresh."),
				*GetName(), *Param.ParameterName.ToString(), static_cast<int32>(Param.PinType),
				*Param.TargetPinName.ToString(), Param.TargetNodeIndex, static_cast<int32>(TargetDecl->PinType));
			continue;
		}

		FComposableCameraPinKey TargetKey;
		TargetKey.NodeIndex = Param.TargetNodeIndex;
		TargetKey.PinName = Param.TargetPinName;
		DataBlock.ExposedInputPinOffsets.Add(TargetKey, *ParamOffset);
	}

	// Variable getter (Get) nodes: consumer input pin ->variable storage offset.
	//
	// Get variable graph nodes are pure editor constructs with no runtime
	// identity. They don't appear in NodeTemplates or ComputeNodeTemplates
	// and never execute.  When a consumer node's input pin is wired to a Get
	// node's output in the graph editor, the consumer should read directly
	// from the variable's InternalVariableOffsets slot (the same slot that
	// ApplyParameterBlock / initial-value seeding writes to).  The getter
	// node is transparent at runtime.
	//
	// Set variable nodes don't need this treatment: they are handled via
	// SetVariable exec chain entries that copy a source node's output pin
	// value into the variable's slot at execution time.
	auto ApplyCompiledVariableRead = [&](FName ResolvedName, const FComposableCameraInternalVariable* ResolvedVar, int32 RuntimeNodeIndex, FName TargetPinName, int32 AuthorNodeIdxForLog)
	{
		const int32* VarOffset = DataBlock.InternalVariableOffsets.Find(ResolvedName);
		if (!VarOffset)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Get variable node for '%s'. No InternalVariableOffset found. Connections from this getter will not resolve."),
				*GetName(), *ResolvedName.ToString());
			return;
		}

		FComposableCameraPinKey TargetKey;
		TargetKey.NodeIndex = RuntimeNodeIndex;
		TargetKey.PinName = TargetPinName;

		if (DataBlock.ExposedInputPinOffsets.Contains(TargetKey))
		{
			return;
		}

		const FComposableCameraNodePinDeclaration* TargetDecl =
			FindPinDecl(RuntimeNodeIndex, TargetPinName, EComposableCameraPinDirection::Input);
		if (!TargetDecl)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Get variable '%s' wired to undeclared pin '%s' on node %d. Skipping wire."),
				*GetName(), *ResolvedName.ToString(),
				*TargetPinName.ToString(), AuthorNodeIdxForLog);
			return;
		}
		if (ResolvedVar && !ArePinTypesCompatible(
			ResolvedVar->VariableType, ResolvedVar->StructType, ResolvedVar->EnumType,
			TargetDecl->PinType, TargetDecl->StructType, TargetDecl->EnumType))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] Get variable '%s' (VariableType=%d) shape mismatches consumer pin '%s' on node %d (PinType=%d). Skipping wire. Fix the variable type or rewire the consumer."),
				*GetName(), *ResolvedName.ToString(), static_cast<int32>(ResolvedVar->VariableType),
				*TargetPinName.ToString(), AuthorNodeIdxForLog, static_cast<int32>(TargetDecl->PinType));
			return;
		}

		DataBlock.InputPinSourceOffsets.Add(TargetKey, *VarOffset);
	};

	auto FindVarByName = [&](const TArray<FComposableCameraInternalVariable>& Vars, FName Name)
		-> const FComposableCameraInternalVariable*
	{
		for (const FComposableCameraInternalVariable& V : Vars)
		{
			if (V.VariableName == Name)
			{
				return &V;
			}
		}
		return nullptr;
	};

#if WITH_EDITORONLY_DATA
	if (VariableNodes.Num() > 0)
	{
		auto FindVarByGuid = [&](const TArray<FComposableCameraInternalVariable>& Vars, const FGuid& Guid)
			-> const FComposableCameraInternalVariable*
		{
			for (const FComposableCameraInternalVariable& V : Vars)
			{
				if (V.VariableGuid == Guid)
				{
					return &V;
				}
			}
			return nullptr;
		};

		for (const FComposableCameraVariableNodeRecord& Record : VariableNodes)
		{
			if (Record.bIsSetter)
			{
				continue;
			}

			FName ResolvedName = Record.VariableName;
			const FComposableCameraInternalVariable* ResolvedVar = nullptr;
			if (Record.VariableGuid.IsValid())
			{
				ResolvedVar = FindVarByGuid(InternalVariables, Record.VariableGuid);
				if (!ResolvedVar)
				{
					ResolvedVar = FindVarByGuid(ExposedVariables, Record.VariableGuid);
				}
				if (ResolvedVar)
				{
					ResolvedName = ResolvedVar->VariableName;
				}
			}
			if (!ResolvedVar)
			{
				ResolvedVar = FindVarByName(InternalVariables, ResolvedName);
			}
			if (!ResolvedVar)
			{
				ResolvedVar = FindVarByName(ExposedVariables, ResolvedName);
			}

			if (!DataBlock.InternalVariableOffsets.Contains(ResolvedName))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] Get variable node for '%s'. No InternalVariableOffset found. Connections from this getter will not resolve."),
					*GetName(), *ResolvedName.ToString());
				continue;
			}

			for (const FComposableCameraVariablePinConnection& Conn : Record.Connections)
			{
				if (Conn.CameraNodeIndex == INDEX_NONE)
				{
					continue;
				}
				const int32 RuntimeNodeIndex = Conn.bIsComputeChain
					? (ComputeNodeIndexBase + Conn.CameraNodeIndex)
					: Conn.CameraNodeIndex;
				ApplyCompiledVariableRead(ResolvedName, ResolvedVar, RuntimeNodeIndex, Conn.CameraPinName, Conn.CameraNodeIndex);
			}
		}
	}
	else
#endif
	{
		for (const FComposableCameraCompiledVariableRead& Read : CompiledVariableReads)
		{
			if (Read.RuntimeNodeIndex == INDEX_NONE || Read.VariableName.IsNone())
			{
				continue;
			}
			const FComposableCameraInternalVariable* ResolvedVar = FindVarByName(InternalVariables, Read.VariableName);
			if (!ResolvedVar)
			{
				ResolvedVar = FindVarByName(ExposedVariables, Read.VariableName);
			}
			ApplyCompiledVariableRead(Read.VariableName, ResolvedVar, Read.RuntimeNodeIndex, Read.TargetPinName, Read.RuntimeNodeIndex);
		}
	}

	// SetVariable exec entries: validate source-output-pin type vs target-
	// variable type. Without this pass, a stale entry whose source pin's
	// type no longer matches the variable's type reaches CopySlot at
	// runtime; the POD memcpy branch reads VariableSlotSize bytes from the
	// source offset regardless of how many bytes actually live there. Float
	// source -> Actor variable (8B target size) reads 4 bytes past the float
	// slot, then RefreshReferenceSlot reinterprets the resulting 8 bytes as
	// AActor* and registers the garbage pointer with the GC mirror. Next
	// GC sweep can crash. Validate once at activation; the runtime check is
	// a single TSet::Contains per entry per tick.
	auto ValidateSetVariableEntries = [&](
		const TArray<FComposableCameraExecEntry>& Chain,
		bool bIsComputeChain,
		TSet<int32>& OutInvalidIndices,
		const TCHAR* ChainKind)
	{
		for (int32 EntryIdx = 0; EntryIdx < Chain.Num(); ++EntryIdx)
		{
			const FComposableCameraExecEntry& Entry = Chain[EntryIdx];
			if (Entry.EntryType != EComposableCameraExecEntryType::SetVariable)
			{
				continue;
			}
			// Entries that the runtime already short-circuits on (no source
			// node wired, no variable name, zero size) need no validation:
			// the existing `<= 0` early-out covers them. Note: the
			// StructSlotSentinel value (TNumericLimits<int32>::Max()) is
			// positive, so non-POD struct variables still get validated here.
			if (Entry.CameraNodeIndex == INDEX_NONE
				|| Entry.VariableName.IsNone()
				|| Entry.VariableSlotSize <= 0)
			{
				continue;
			}

			const int32 RuntimeSourceIdx = bIsComputeChain
				? (ComputeNodeIndexBase + Entry.CameraNodeIndex)
				: Entry.CameraNodeIndex;
			const FComposableCameraNodePinDeclaration* SourceDecl = FindPinDecl(
				RuntimeSourceIdx, Entry.SourcePinName, EComposableCameraPinDirection::Output);

			// Variable lookup by name (matches the runtime
			// InternalVariableOffsets keying). Walk InternalVariables first,
			// then ExposedVariables. Same order BuildVariableLookup uses.
			const FComposableCameraInternalVariable* Var = nullptr;
			for (const FComposableCameraInternalVariable& V : InternalVariables)
			{
				if (V.VariableName == Entry.VariableName)
				{
					Var = &V;
					break;
				}
			}
			if (!Var)
			{
				for (const FComposableCameraInternalVariable& V : ExposedVariables)
				{
					if (V.VariableName == Entry.VariableName)
					{
						Var = &V;
						break;
					}
				}
			}

			if (!SourceDecl)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] %s SetVariable entry %d: source pin '%s' on node %d not declared. Disabling entry."),
					*GetName(), ChainKind, EntryIdx,
					*Entry.SourcePinName.ToString(), Entry.CameraNodeIndex);
				OutInvalidIndices.Add(EntryIdx);
				continue;
			}
			if (!Var)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] %s SetVariable entry %d: variable '%s' not found. Disabling entry."),
					*GetName(), ChainKind, EntryIdx, *Entry.VariableName.ToString());
				OutInvalidIndices.Add(EntryIdx);
				continue;
			}
			if (!ArePinTypesCompatible(
				SourceDecl->PinType, SourceDecl->StructType, SourceDecl->EnumType,
				Var->VariableType, Var->StructType, Var->EnumType))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] %s SetVariable entry %d: source pin '%s' on node %d (PinType=%d) ->variable '%s' (VariableType=%d). Type mismatch. Disabling entry to prevent runtime cross-slot read of %d bytes from a %d-byte source."),
					*GetName(), ChainKind, EntryIdx,
					*Entry.SourcePinName.ToString(), Entry.CameraNodeIndex, static_cast<int32>(SourceDecl->PinType),
					*Entry.VariableName.ToString(), static_cast<int32>(Var->VariableType),
					Entry.VariableSlotSize, GetPinTypeSize(SourceDecl->PinType, SourceDecl->StructType));
				OutInvalidIndices.Add(EntryIdx);
				continue;
			}

			// Type passed, now also check the serialized SlotSize matches the
			// variable's CURRENT type-derived size. Types can match while
			// SlotSize is stale: if the variable was originally Transform
			// (SlotSize=48) and later retyped to Float (SlotSize=4), the
			// editor sync MAY persist the entry with stale SlotSize=48 if the
			// SyncToTypeAsset path didn't re-walk this entry. CopySlot's POD
			// branch then reads 48 bytes from a 4-byte Float source slot,
			// overflowing into adjacent storage. Corrupts the next slot
			// (which might be an Actor/Object reference whose mirror gets
			// updated by RefreshReferenceSlot on a subsequent tick). The
			// `<= 0` early-out doesn't help because the stale size is
			// positive. Use `GetVariableSlotSize` (returns the
			// `StructSlotSentinel` for non-POD struct, real bytes for POD)
			// so this check works uniformly across all variable types.
			const int32 ExpectedSlotSize = GetVariableSlotSize(Var->VariableType, Var->StructType);
			if (Entry.VariableSlotSize != ExpectedSlotSize)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] %s SetVariable entry %d: variable '%s' currently expects SlotSize=%d but exec entry serialized SlotSize=%d (stale. Variable was retyped without re-syncing the asset). Disabling entry to prevent runtime cross-slot memcpy. Re-save the asset to refresh."),
					*GetName(), ChainKind, EntryIdx,
					*Entry.VariableName.ToString(), ExpectedSlotSize, Entry.VariableSlotSize);
				OutInvalidIndices.Add(EntryIdx);
			}
		}
	};

	ValidateSetVariableEntries(
		FullExecChain, /*bIsComputeChain=*/false,
		DataBlock.InvalidSetVariableExecEntries, TEXT("camera"));
	ValidateSetVariableEntries(
		ComputeFullExecChain, /*bIsComputeChain=*/true,
		DataBlock.InvalidSetVariableComputeExecEntries, TEXT("compute"));

	DataBlock.CompiledBindingMapCount =
		DataBlock.InputPinSourceOffsets.Num()
		+ DataBlock.ExposedInputPinOffsets.Num()
		+ DataBlock.DefaultValueOffsets.Num();

	return DataBlock;
}

#if WITH_EDITOR
uint64 UComposableCameraTypeAsset::ComputeAuthoringFingerprint() const
{
	uint64 Hash = static_cast<uint64>(EvaluationRevision) * 0x9E3779B97F4A7C15ULL;
	auto Mix = [&Hash](uint64 Value)
	{
		Hash ^= Value + 0x9E3779B97F4A7C15ULL + (Hash << 6) + (Hash >> 2);
	};
	auto MixClassChain = [&Mix](const UClass* Cls)
	{
		for (; Cls; Cls = Cls->GetSuperClass())
		{
			Mix(reinterpret_cast<UPTRINT>(Cls));
#if WITH_EDITORONLY_DATA
			Mix(static_cast<uint64>(Cls->FieldPathSerialNumber));
#endif
		}
	};

	Mix(static_cast<uint64>(NodeTemplates.Num()));
	for (const UComposableCameraCameraNodeBase* Node : NodeTemplates)
	{
		Mix(reinterpret_cast<UPTRINT>(Node));
		if (!Node)
		{
			continue;
		}
		MixClassChain(Node->GetClass());
		if (const auto* M = ExactCast<UComposableCameraScalarMathNode>(Node))
		{
			Mix(static_cast<uint64>(M->Operation));
			Mix(GetTypeHash(M->A));
			Mix(GetTypeHash(M->B));
			Mix(GetTypeHash(M->DivideByZeroValue));
		}
		else if (const auto* C = ExactCast<UComposableCameraClampNode>(Node))
		{
			Mix(GetTypeHash(C->Value));
			Mix(GetTypeHash(C->Minimum));
			Mix(GetTypeHash(C->Maximum));
		}
		else if (const auto* R = ExactCast<UComposableCameraRemapNode>(Node))
		{
			Mix(GetTypeHash(R->Value));
			Mix(GetTypeHash(R->InputMin));
			Mix(GetTypeHash(R->InputMax));
			Mix(GetTypeHash(R->OutputMin));
			Mix(GetTypeHash(R->OutputMax));
			Mix(R->bClampInput ? 1ULL : 0ULL);
		}
		else if (const auto* L = ExactCast<UComposableCameraLerpNode>(Node))
		{
			Mix(GetTypeHash(L->A));
			Mix(GetTypeHash(L->B));
			Mix(GetTypeHash(L->Alpha));
			Mix(L->bClampAlpha ? 1ULL : 0ULL);
		}
		else if (const auto* S = ExactCast<UComposableCameraSelectNode>(Node))
		{
			Mix(S->bCondition ? 1ULL : 0ULL);
			Mix(GetTypeHash(S->TrueValue));
			Mix(GetTypeHash(S->FalseValue));
		}
		else if (const auto* FTD = ExactCast<UComposableCameraFloatToDoubleNode>(Node))
		{
			Mix(GetTypeHash(FTD->Value));
		}
		else if (const auto* DTF = ExactCast<UComposableCameraDoubleToFloatNode>(Node))
		{
			Mix(GetTypeHash(DTF->Value));
		}
	}

	Mix(static_cast<uint64>(ComputeNodeTemplates.Num()));
	for (const UComposableCameraComputeNodeBase* Node : ComputeNodeTemplates)
	{
		Mix(reinterpret_cast<UPTRINT>(Node));
		if (Node)
		{
			MixClassChain(Node->GetClass());
		}
	}

	auto MixOverrides = [&Mix](const TArray<FComposableCameraNodeTemplatePinOverrides>& AllOverrides)
	{
		Mix(static_cast<uint64>(AllOverrides.Num()));
		for (const FComposableCameraNodeTemplatePinOverrides& NodeOv : AllOverrides)
		{
			Mix(static_cast<uint64>(NodeOv.Overrides.Num()));
			for (const FComposableCameraPinOverride& Ov : NodeOv.Overrides)
			{
				Mix(GetTypeHash(Ov.PinName));
				Mix(Ov.bHasDefaultOverride ? 1ULL : 0ULL);
				if (Ov.bHasDefaultOverride)
				{
					Mix(GetTypeHash(Ov.DefaultValueOverride));
				}
			}
		}
	};
	MixOverrides(NodePinOverrides);
	MixOverrides(ComputeNodePinOverrides);

	auto MixConns = [&Mix](const TArray<FComposableCameraPinConnection>& Conns)
	{
		Mix(static_cast<uint64>(Conns.Num()));
		for (const FComposableCameraPinConnection& C : Conns)
		{
			Mix(static_cast<uint64>(C.SourceNodeIndex));
			Mix(GetTypeHash(C.SourcePinName));
			Mix(static_cast<uint64>(C.TargetNodeIndex));
			Mix(GetTypeHash(C.TargetPinName));
		}
	};
	MixConns(PinConnections);
	MixConns(ComputePinConnections);

	Mix(static_cast<uint64>(ExecutionOrder.Num()));
	for (int32 Idx : ExecutionOrder) { Mix(static_cast<uint64>(Idx)); }
	Mix(static_cast<uint64>(ComputeExecutionOrder.Num()));
	for (int32 Idx : ComputeExecutionOrder) { Mix(static_cast<uint64>(Idx)); }

	auto MixChain = [&Mix](const TArray<FComposableCameraExecEntry>& Chain)
	{
		Mix(static_cast<uint64>(Chain.Num()));
		for (const FComposableCameraExecEntry& E : Chain)
		{
			Mix(static_cast<uint64>(E.EntryType));
			Mix(static_cast<uint64>(E.CameraNodeIndex));
			Mix(GetTypeHash(E.VariableName));
			Mix(GetTypeHash(E.SourcePinName));
			Mix(static_cast<uint64>(E.VariableSlotSize));
		}
	};
	MixChain(FullExecChain);
	MixChain(ComputeFullExecChain);

	Mix(static_cast<uint64>(ExposedParameters.Num()));
	for (const FComposableCameraExposedParameter& P : ExposedParameters)
	{
		Mix(GetTypeHash(P.ParameterName));
		Mix(static_cast<uint64>(P.PinType));
		Mix(reinterpret_cast<UPTRINT>(P.StructType.Get()));
		Mix(reinterpret_cast<UPTRINT>(P.EnumType.Get()));
		Mix(static_cast<uint64>(P.TargetNodeIndex));
		Mix(GetTypeHash(P.TargetPinName));
	}

	auto MixVars = [&Mix](const TArray<FComposableCameraInternalVariable>& Vars)
	{
		Mix(static_cast<uint64>(Vars.Num()));
		for (const FComposableCameraInternalVariable& V : Vars)
		{
			Mix(GetTypeHash(V.VariableName));
			Mix(GetTypeHash(V.VariableGuid));
			Mix(static_cast<uint64>(V.VariableType));
			Mix(reinterpret_cast<UPTRINT>(V.StructType.Get()));
			Mix(reinterpret_cast<UPTRINT>(V.EnumType.Get()));
			Mix(GetTypeHash(V.GetInitialValueAsString()));
		}
	};
	MixVars(InternalVariables);
	MixVars(ExposedVariables);

#if WITH_EDITORONLY_DATA
	Mix(static_cast<uint64>(VariableNodes.Num()));
	for (const FComposableCameraVariableNodeRecord& R : VariableNodes)
	{
		Mix(GetTypeHash(R.VariableName));
		Mix(GetTypeHash(R.VariableGuid));
		Mix(R.bIsSetter ? 1ULL : 0ULL);
		Mix(static_cast<uint64>(R.Connections.Num()));
		for (const FComposableCameraVariablePinConnection& C : R.Connections)
		{
			Mix(static_cast<uint64>(C.CameraNodeIndex));
			Mix(GetTypeHash(C.CameraPinName));
			Mix(C.bIsComputeChain ? 1ULL : 0ULL);
		}
	}
#endif
	Mix(static_cast<uint64>(CompiledVariableReads.Num()));
	return Hash;
}
#endif // WITH_EDITOR

TSharedRef<const FComposableCameraCompiledLayout> UComposableCameraTypeAsset::GetCompiledLayout() const
{
#if WITH_EDITOR
	const uint64 CurrentFingerprint = ComputeAuthoringFingerprint();
	if (CachedCompiledLayout.IsValid() && CachedCompiledLayout->AuthoringFingerprint == CurrentFingerprint)
	{
		return CachedCompiledLayout.ToSharedRef();
	}
	CachedCompiledLayout = CompileRuntimeLayoutInternal();
	CachedCompiledLayout->AuthoringFingerprint = CurrentFingerprint;
	return CachedCompiledLayout.ToSharedRef();
#else
	if (!CachedCompiledLayout.IsValid())
	{
		CachedCompiledLayout = CompileRuntimeLayoutInternal();
	}
	return CachedCompiledLayout.ToSharedRef();
#endif
}

TSharedRef<FComposableCameraCompiledLayout> UComposableCameraTypeAsset::CompileRuntimeLayoutInternal() const
{
	TSharedRef<FComposableCameraCompiledLayout> Layout = MakeShared<FComposableCameraCompiledLayout>();
	Layout->BaseLayoutDataBlock = BuildRuntimeDataLayoutUncached();
	const FComposableCameraRuntimeDataBlock& BaseBlock = Layout->BaseLayoutDataBlock;

	// Pre-bake variable initial values once into SeedStorageWithVariables / SeedStructSlotsWithVariables.
	{
		FComposableCameraRuntimeDataBlock Seeded = BaseBlock;
		FComposableCameraParameterBlock EmptyParams;
		ApplyParameterBlockInternal(Seeded, EmptyParams, /*bInitializeVariables=*/true, /*bWarnOnMissingRequired=*/false);
		Layout->SeedStorageWithVariables = MoveTemp(Seeded.Storage);
		Layout->SeedStructSlotsWithVariables = MoveTemp(Seeded.StructSlots);
		Layout->SeedObjectRefsWithVariables = MoveTemp(Seeded.ObjectReferenceSlots);
	}

	// Pre-compute active node masks for camera and compute chains.
	const int32 CameraNodeCount = NodeTemplates.Num();
	const int32 ComputeNodeCount = ComputeNodeTemplates.Num();
	Layout->ActiveCameraNodeMask.Init(false, CameraNodeCount);
	if (FullExecChain.Num() > 0)
	{
		for (const FComposableCameraExecEntry& Entry : FullExecChain)
		{
			if (CameraNodeCount > 0 && Entry.CameraNodeIndex >= 0 && Entry.CameraNodeIndex < CameraNodeCount)
			{
				Layout->ActiveCameraNodeMask[Entry.CameraNodeIndex] = true;
				Layout->bFilterOrphanCameraNodes = true;
			}
		}
	}
	else if (ExecutionOrder.Num() > 0)
	{
		for (const int32 Idx : ExecutionOrder)
		{
			if (Idx >= 0 && Idx < CameraNodeCount)
			{
				Layout->ActiveCameraNodeMask[Idx] = true;
				Layout->bFilterOrphanCameraNodes = true;
			}
		}
	}

	Layout->ActiveComputeNodeMask.Init(false, ComputeNodeCount);
	if (ComputeFullExecChain.Num() > 0)
	{
		for (const FComposableCameraExecEntry& Entry : ComputeFullExecChain)
		{
			if (ComputeNodeCount > 0 && Entry.CameraNodeIndex >= 0 && Entry.CameraNodeIndex < ComputeNodeCount)
			{
				Layout->ActiveComputeNodeMask[Entry.CameraNodeIndex] = true;
				Layout->bFilterOrphanComputeNodes = true;
			}
		}
	}
	else if (ComputeExecutionOrder.Num() > 0)
	{
		for (const int32 Idx : ComputeExecutionOrder)
		{
			if (Idx >= 0 && Idx < ComputeNodeCount)
			{
				Layout->ActiveComputeNodeMask[Idx] = true;
				Layout->bFilterOrphanComputeNodes = true;
			}
		}
	}

	// Compile per-node pin copy ops and output pin slots across unified RuntimeNodeIndex space.
	const int32 TotalRuntimeNodes = CameraNodeCount + ComputeNodeCount;
	Layout->NodeSpans.SetNum(TotalRuntimeNodes);

	for (int32 RuntimeIdx = 0; RuntimeIdx < TotalRuntimeNodes; ++RuntimeIdx)
	{
		const UComposableCameraCameraNodeBase* Template = (RuntimeIdx < CameraNodeCount)
			? NodeTemplates[RuntimeIdx].Get()
			: static_cast<const UComposableCameraCameraNodeBase*>(ComputeNodeTemplates[RuntimeIdx - CameraNodeCount].Get());

		FComposableCameraCompiledNodeSpan& Span = Layout->NodeSpans[RuntimeIdx];
		Span.PinCopyOpStart = Layout->PinCopyOps.Num();
		Span.OutputPinStart = Layout->OutputPinSlots.Num();
		if (!Template)
		{
			continue;
		}

		const auto BindingTable = Template->GetOrBuildPinBindings();
		for (const FComposableCameraNodePinBinding& Binding : BindingTable->InputBindings)
		{
			if (Binding.PinType == EComposableCameraPinType::Delegate)
			{
				continue;
			}
			int32 SourceOffset = INDEX_NONE;
			if (!BaseBlock.ResolveInputPinOffset(RuntimeIdx, Binding.PinName, SourceOffset))
			{
				continue;
			}

			const auto* Shape = BaseBlock.SlotShapes.Find(SourceOffset);
			if (!Shape || Shape->PinType != Binding.PinType)
			{
				continue;
			}
			if (Binding.PinType == EComposableCameraPinType::Struct && Shape->StructType != Binding.StructType)
			{
				continue;
			}

			int32 ByteSize = 0;
			if (!BaseBlock.IsStructSlotOffset(SourceOffset))
			{
				ByteSize = Shape->Size;
				if (ByteSize <= 0 || SourceOffset < 0 || SourceOffset + ByteSize > BaseBlock.TotalSize)
				{
					continue;
				}
			}

			uint8 EnumDestWidth = 0;
			bool bIsNativeBool = true;
			if (Binding.PinType == EComposableCameraPinType::Enum && Binding.BackingProperty)
			{
				if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Binding.BackingProperty))
				{
					if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
					{
						EnumDestWidth = static_cast<uint8>(Underlying->GetSize());
					}
				}
				else if (CastField<FByteProperty>(Binding.BackingProperty))
				{
					EnumDestWidth = 1;
				}
			}
			else if (Binding.PinType == EComposableCameraPinType::Bool)
			{
				const FBoolProperty* BoolProp = CastField<FBoolProperty>(Binding.BackingProperty);
				bIsNativeBool = BoolProp && BoolProp->IsNativeBool();
			}

			FComposableCameraCompiledPinCopyOp& Op = Layout->PinCopyOps.AddDefaulted_GetRef();
			Op.SourceDataOffset = SourceOffset;
			Op.DestPropertyOffset = Binding.FieldOffset;
			Op.ByteSize = ByteSize;
			Op.PinType = Binding.PinType;
			Op.EnumDestWidth = EnumDestWidth;
			Op.bIsNativeBool = bIsNativeBool;
			Op.PinName = Binding.PinName;
			Op.BackingProperty = Binding.BackingProperty;
		}
		Span.PinCopyOpCount = Layout->PinCopyOps.Num() - Span.PinCopyOpStart;

		TArray<FComposableCameraNodePinDeclaration> AllPins;
		Template->GatherAllPinDeclarations(AllPins);
		for (const FComposableCameraNodePinDeclaration& Pin : AllPins)
		{
			if (Pin.Direction != EComposableCameraPinDirection::Output)
			{
				continue;
			}
			const int32* OutOffset = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ RuntimeIdx, Pin.PinName });
			if (!OutOffset)
			{
				continue;
			}
			FComposableCameraCompiledOutputPinSlot& OutSlot = Layout->OutputPinSlots.AddDefaulted_GetRef();
			OutSlot.PinName = Pin.PinName;
			OutSlot.Offset = *OutOffset;
			OutSlot.ByteSize = BaseBlock.IsStructSlotOffset(*OutOffset) ? 0 : GetPinTypeSize(Pin.PinType, Pin.StructType);
			OutSlot.PinType = Pin.PinType;
		}
		Span.OutputPinCount = Layout->OutputPinSlots.Num() - Span.OutputPinStart;
	}

	auto ResolveFloatInput = [&](int32 RuntimeIdx, FName PinName, float DefaultConst) -> FComposableCameraCompiledFloatInput
	{
		FComposableCameraCompiledFloatInput In;
		In.Constant = DefaultConst;
		int32 Off = INDEX_NONE;
		if (BaseBlock.ResolveInputPinOffset(RuntimeIdx, PinName, Off))
		{
			const auto* Shape = BaseBlock.SlotShapes.Find(Off);
			if (Shape && Shape->PinType == EComposableCameraPinType::Float && Shape->Size == sizeof(float))
			{
				In.DataOffset = Off;
			}
		}
		return In;
	};
	auto ResolveDoubleInput = [&](int32 RuntimeIdx, FName PinName, double DefaultConst) -> FComposableCameraCompiledDoubleInput
	{
		FComposableCameraCompiledDoubleInput In;
		In.Constant = DefaultConst;
		int32 Off = INDEX_NONE;
		if (BaseBlock.ResolveInputPinOffset(RuntimeIdx, PinName, Off))
		{
			const auto* Shape = BaseBlock.SlotShapes.Find(Off);
			if (Shape && Shape->PinType == EComposableCameraPinType::Double && Shape->Size == sizeof(double))
			{
				In.DataOffset = Off;
			}
		}
		return In;
	};
	auto ResolveBoolInput = [&](int32 RuntimeIdx, FName PinName, bool bDefaultConst) -> FComposableCameraCompiledBoolInput
	{
		FComposableCameraCompiledBoolInput In;
		In.bConstant = bDefaultConst;
		int32 Off = INDEX_NONE;
		if (BaseBlock.ResolveInputPinOffset(RuntimeIdx, PinName, Off))
		{
			const auto* Shape = BaseBlock.SlotShapes.Find(Off);
			if (Shape && Shape->PinType == EComposableCameraPinType::Bool && Shape->Size == sizeof(bool))
			{
				In.DataOffset = Off;
			}
		}
		return In;
	};
	auto ResolveEnumInput = [&](int32 RuntimeIdx, FName PinName, int64 DefaultConst) -> FComposableCameraCompiledInt64Input
	{
		FComposableCameraCompiledInt64Input In;
		In.Constant = DefaultConst;
		int32 Off = INDEX_NONE;
		if (BaseBlock.ResolveInputPinOffset(RuntimeIdx, PinName, Off))
		{
			const auto* Shape = BaseBlock.SlotShapes.Find(Off);
			if (Shape && Shape->PinType == EComposableCameraPinType::Enum && Shape->Size == sizeof(int64))
			{
				In.DataOffset = Off;
			}
		}
		return In;
	};

	auto EmitCameraNodeStep = [&](int32 CameraNodeIdx, TArray<FComposableCameraCompiledExecStep>& OutSteps)
	{
		if (!NodeTemplates.IsValidIndex(CameraNodeIdx) || !NodeTemplates[CameraNodeIdx])
		{
			return;
		}
		const UComposableCameraCameraNodeBase* Node = NodeTemplates[CameraNodeIdx];
		FComposableCameraCompiledExecStep Step;
		Step.NodeIndex = CameraNodeIdx;
		Step.Kind = EComposableCameraCompiledStepKind::CameraNode;

		const int32* ResultOffset = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ CameraNodeIdx, TEXT("Result") });
		if (ResultOffset && *ResultOffset >= 0 && !BaseBlock.IsStructSlotOffset(*ResultOffset))
		{
			if (const auto* MathNode = ExactCast<UComposableCameraScalarMathNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("A"), MathNode->A);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("B"), MathNode->B);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("DivideByZeroValue"), MathNode->DivideByZeroValue);
				Payload.Int0 = ResolveEnumInput(CameraNodeIdx, TEXT("Operation"), static_cast<int64>(MathNode->Operation));
				Step.Kind = EComposableCameraCompiledStepKind::MathScalar;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* ClampNode = ExactCast<UComposableCameraClampNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("Value"), ClampNode->Value);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("Minimum"), ClampNode->Minimum);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("Maximum"), ClampNode->Maximum);
				Step.Kind = EComposableCameraCompiledStepKind::MathClamp;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* RemapNode = ExactCast<UComposableCameraRemapNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("Value"), RemapNode->Value);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("InputMin"), RemapNode->InputMin);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("InputMax"), RemapNode->InputMax);
				Payload.Float3 = ResolveFloatInput(CameraNodeIdx, TEXT("OutputMin"), RemapNode->OutputMin);
				Payload.Float4 = ResolveFloatInput(CameraNodeIdx, TEXT("OutputMax"), RemapNode->OutputMax);
				Payload.Bool0 = ResolveBoolInput(CameraNodeIdx, TEXT("bClampInput"), RemapNode->bClampInput);
				Step.Kind = EComposableCameraCompiledStepKind::MathRemap;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* LerpNode = ExactCast<UComposableCameraLerpNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("A"), LerpNode->A);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("B"), LerpNode->B);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("Alpha"), LerpNode->Alpha);
				Payload.Bool0 = ResolveBoolInput(CameraNodeIdx, TEXT("bClampAlpha"), LerpNode->bClampAlpha);
				Step.Kind = EComposableCameraCompiledStepKind::MathLerp;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* SelectNode = ExactCast<UComposableCameraSelectNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Bool0 = ResolveBoolInput(CameraNodeIdx, TEXT("bCondition"), SelectNode->bCondition);
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("TrueValue"), SelectNode->TrueValue);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("FalseValue"), SelectNode->FalseValue);
				Step.Kind = EComposableCameraCompiledStepKind::MathSelect;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* FTDNode = ExactCast<UComposableCameraFloatToDoubleNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("Value"), FTDNode->Value);
				Step.Kind = EComposableCameraCompiledStepKind::MathFloatToDouble;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* DTFNode = ExactCast<UComposableCameraDoubleToFloatNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Double0 = ResolveDoubleInput(CameraNodeIdx, TEXT("Value"), DTFNode->Value);
				Step.Kind = EComposableCameraCompiledStepKind::MathDoubleToFloat;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
		}

		OutSteps.Add(Step);
	};

	auto EmitSetVariableStep = [&](const FComposableCameraExecEntry& Entry, int32 RuntimeSourceIdx, TArray<FComposableCameraCompiledExecStep>& OutSteps)
	{
		const int32* SourceOffset = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ RuntimeSourceIdx, Entry.SourcePinName });
		const int32* VarOffset = BaseBlock.InternalVariableOffsets.Find(Entry.VariableName);
		if (!SourceOffset || !VarOffset)
		{
			return;
		}
		const auto* SrcShape = BaseBlock.SlotShapes.Find(*SourceOffset);
		const auto* DstShape = BaseBlock.SlotShapes.Find(*VarOffset);
		if (!SrcShape || !DstShape)
		{
			return;
		}

		const bool bSrcStruct = BaseBlock.IsStructSlotOffset(*SourceOffset);
		const bool bDstStruct = BaseBlock.IsStructSlotOffset(*VarOffset);
		if (bSrcStruct != bDstStruct)
		{
			return;
		}

		FComposableCameraCompiledExecStep Step;
		Step.SourceOffset = *SourceOffset;
		Step.TargetOffset = *VarOffset;

		if (bSrcStruct)
		{
			if (!SrcShape->StructType || SrcShape->StructType != DstShape->StructType)
			{
				return;
			}
			Step.Kind = EComposableCameraCompiledStepKind::CopyStructSlot;
			OutSteps.Add(Step);
			return;
		}

		if (SrcShape->PinType != DstShape->PinType || SrcShape->Size != DstShape->Size || SrcShape->Size <= 0)
		{
			return;
		}
		if (*SourceOffset < 0 || *SourceOffset + SrcShape->Size > BaseBlock.TotalSize
			|| *VarOffset < 0 || *VarOffset + DstShape->Size > BaseBlock.TotalSize)
		{
			return;
		}

		Step.ByteSize = SrcShape->Size;
		if (SrcShape->PinType == EComposableCameraPinType::Actor)
		{
			Step.Kind = EComposableCameraCompiledStepKind::CopyActorSlot;
		}
		else if (SrcShape->PinType == EComposableCameraPinType::Object)
		{
			Step.Kind = EComposableCameraCompiledStepKind::CopyObjectSlot;
		}
		else
		{
			Step.Kind = EComposableCameraCompiledStepKind::CopyPodSlot;
		}
		OutSteps.Add(Step);
	};

	// Compile CameraExecSteps.
	if (FullExecChain.Num() > 0)
	{
		Layout->CameraExecSteps.Reserve(FullExecChain.Num());
		for (int32 EntryIdx = 0; EntryIdx < FullExecChain.Num(); ++EntryIdx)
		{
			const FComposableCameraExecEntry& Entry = FullExecChain[EntryIdx];
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode)
			{
				EmitCameraNodeStep(Entry.CameraNodeIndex, Layout->CameraExecSteps);
			}
			else if (Entry.EntryType == EComposableCameraExecEntryType::SetVariable)
			{
				if (Entry.CameraNodeIndex == INDEX_NONE
					|| Entry.VariableName.IsNone()
					|| Entry.VariableSlotSize <= 0
					|| BaseBlock.InvalidSetVariableExecEntries.Contains(EntryIdx))
				{
					continue;
				}
				EmitSetVariableStep(Entry, Entry.CameraNodeIndex, Layout->CameraExecSteps);
			}
		}
	}
	else
	{
		Layout->CameraExecSteps.Reserve(CameraNodeCount);
		for (int32 i = 0; i < CameraNodeCount; ++i)
		{
			if (Layout->bFilterOrphanCameraNodes && !Layout->ActiveCameraNodeMask[i])
			{
				continue;
			}
			EmitCameraNodeStep(i, Layout->CameraExecSteps);
		}
	}

	// Compile ComputeExecSteps when ComputeFullExecChain is authored.
	if (ComputeFullExecChain.Num() > 0)
	{
		Layout->bHasCompiledComputeChain = true;
		Layout->ComputeExecSteps.Reserve(ComputeFullExecChain.Num());
		for (int32 EntryIdx = 0; EntryIdx < ComputeFullExecChain.Num(); ++EntryIdx)
		{
			const FComposableCameraExecEntry& Entry = ComputeFullExecChain[EntryIdx];
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode)
			{
				if (ComputeNodeTemplates.IsValidIndex(Entry.CameraNodeIndex) && ComputeNodeTemplates[Entry.CameraNodeIndex])
				{
					FComposableCameraCompiledExecStep Step;
					Step.Kind = EComposableCameraCompiledStepKind::CameraNode;
					Step.NodeIndex = Entry.CameraNodeIndex;
					Layout->ComputeExecSteps.Add(Step);
				}
			}
			else if (Entry.EntryType == EComposableCameraExecEntryType::SetVariable)
			{
				if (Entry.CameraNodeIndex == INDEX_NONE
					|| Entry.VariableName.IsNone()
					|| Entry.VariableSlotSize <= 0
					|| BaseBlock.InvalidSetVariableComputeExecEntries.Contains(EntryIdx))
				{
					continue;
				}
				EmitSetVariableStep(Entry, CameraNodeCount + Entry.CameraNodeIndex, Layout->ComputeExecSteps);
			}
		}
	}

	return Layout;
}

void UComposableCameraTypeAsset::InstantiateCompiledDataBlock(
	FComposableCameraRuntimeDataBlock& OutDataBlock,
	const FComposableCameraParameterBlock& Parameters,
	TSharedPtr<const FComposableCameraCompiledLayout>* OutLayout) const
{
	TSharedRef<const FComposableCameraCompiledLayout> Compiled = GetCompiledLayout();
	if (OutLayout)
	{
		*OutLayout = Compiled;
	}

	OutDataBlock = Compiled->BaseLayoutDataBlock;
	OutDataBlock.Storage = Compiled->SeedStorageWithVariables;
	OutDataBlock.StructSlots = Compiled->SeedStructSlotsWithVariables;
	OutDataBlock.ObjectReferenceSlots = Compiled->SeedObjectRefsWithVariables;
	OutDataBlock.RefreshAllReferenceSlots();

	ApplyParameterBlockInternal(
		OutDataBlock,
		Parameters,
		/*bInitializeVariables=*/false,
		/*bWarnOnMissingRequired=*/true);
}

void UComposableCameraTypeAsset::ApplyParameterInputs(
	FComposableCameraRuntimeDataBlock& DataBlock,
	const FComposableCameraParameterBlock& Parameters) const
{
	ApplyParameterBlockInternal(
		DataBlock,
		Parameters,
		/*bInitializeVariables=*/false,
		/*bWarnOnMissingRequired=*/false);
}

void UComposableCameraTypeAsset::ApplyParameterBlockInternal(
	FComposableCameraRuntimeDataBlock& DataBlock,
	const FComposableCameraParameterBlock& Parameters,
	bool bInitializeVariables,
	bool bWarnOnMissingRequired) const
{
	using namespace ComposableCameraTypeAssetPrivate;

	// Slot-write helpers that dispatch on the runtime offset's storage class
	// (POD bytes vs FInstancedStruct slot). The three roles (ExposedParameter,
	// InternalVariable, ExposedVariable) converge through these so non-POD
	// struct support stays uniform across them.
	auto CopyParamIntoSlot = [&DataBlock, &Parameters](
		FName Name,
		int32 Offset,
		EComposableCameraPinType PinType,
		UScriptStruct* StructType) -> bool
	{
		if (DataBlock.IsStructSlotOffset(Offset))
		{
			const FInstancedStruct* Src = Parameters.StructValues.Find(Name);
			if (!Src || !Src->IsValid())
			{
				return false;
			}
			FInstancedStruct& Dst = DataBlock.GetStructSlotMutableChecked(Offset);
			if (!Dst.IsValid() || Dst.GetScriptStruct() != Src->GetScriptStruct())
			{
				// Type mismatch (asset edit since activation, or a stale
				// caller value) -- skip silently rather than corrupt the slot.
				return false;
			}
			Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src->GetMemory());
			return true;
		}

		const int32 Size = GetPinTypeSize(PinType, StructType);
		if (Size <= 0)
		{
			return false;
		}
		// Strict CopyRawTo: only succeeds when caller's parameter PinType
		// matches the slot's PinType, exact Struct identity and byte size. Stale
		// caller values that have the right name but the wrong shape are
		// rejected. Runtime falls back to whatever the slot already holds
		// (zero-init or initial-value seed).
		return CopyParameterIntoByteSlot(Parameters, Name, DataBlock, Offset, Size, PinType, StructType);
	};

	auto SeedFromInitialValue = [&DataBlock, this](
		const FComposableCameraInternalVariable& Var,
		int32 Offset)
	{
		if (DataBlock.IsStructSlotOffset(Offset))
		{
			if (!Var.HasTypedInitialValue() && Var.InitialValueString.IsEmpty())
			{
				return;
			}
			FComposableCameraParameterBlock Scratch;
			FString ParseError;
			const bool bOk = Var.CopyInitialValueIntoBlock(Scratch, &ParseError);
			if (!bOk)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyParameterBlock: [%s] initial value for variable '%s' failed to apply (%s). Slot left default-initialized."),
					*GetName(), *Var.VariableName.ToString(), *ParseError);
				return;
			}
			if (FInstancedStruct* Src = Scratch.StructValues.Find(Var.VariableName))
			{
				FInstancedStruct& Dst = DataBlock.GetStructSlotMutableChecked(Offset);
				check(Dst.IsValid() && Dst.GetScriptStruct() == Src->GetScriptStruct());
				Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src->GetMemory());
			}
			return;
		}

		const int32 Size = GetPinTypeSize(Var.VariableType, Var.StructType);
		if (Size <= 0)
		{
			return;
		}
		ApplyInitialValueToSlot(Var, DataBlock, Offset, Size, *GetName());
	};

	// --- Exposed parameters ---
	// Caller value only: the default lives on the node's pin (resolved by
	// GetExposedParameterDefaultValue at the caller site: K2 node, DataTable
	// row). By the time we get here, either the ParameterBlock has an entry
	// or the slot stays zero / default-initialized.
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		const int32* Offset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName);
		if (!Offset)
		{
			continue;
		}

		const bool bSupplied = CopyParamIntoSlot(
			Param.ParameterName, *Offset, Param.PinType, Param.StructType);

		if (!bSupplied && Param.bRequired && bWarnOnMissingRequired)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ApplyParameterBlock: Required parameter '%s' was not provided by the caller."),
				*Param.ParameterName.ToString());
		}
	}

	// --- Internal variables ---
	// Caller cannot reach these; the only initial-value source is the variable's
	// own InitialValueString. We apply it here (at instantiation) rather than in
	// BuildRuntimeDataLayout so the data block layout step stays a pure offset
	// computation, and so the initial-value parse failure path logs exactly
	// once per activation instead of once per layout rebuild.
	if (bInitializeVariables)
	{
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			const int32* Offset = DataBlock.InternalVariableOffsets.Find(Var.VariableName);
			if (Offset) SeedFromInitialValue(Var, *Offset);
		}
	}

	// --- Exposed variables ---
	// Caller-provided value wins. At initialization only, absent values fall back to
	// the variable's InitialValueString so the author's default in the Details
	// panel is honored. This mirrors the DataTable row path's node-pin-default
	// fallback for exposed parameters.
	for (const FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		const int32* Offset = DataBlock.InternalVariableOffsets.Find(Var.VariableName);
		if (!Offset)
		{
			continue;
		}

		const bool bSupplied = CopyParamIntoSlot(
			Var.VariableName, *Offset, Var.VariableType, Var.StructType);
		if (!bSupplied && bInitializeVariables)
		{
			SeedFromInitialValue(Var, *Offset);
		}
	}
}

void UComposableCameraTypeAsset::ApplyDelegateBindings(
	TConstArrayView<TObjectPtr<UComposableCameraCameraNodeBase>> InCameraNodes,
	const FComposableCameraParameterBlock& Parameters) const
{
	if (Parameters.DelegateValues.Num() == 0)
	{
		return;
	}

	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.PinType != EComposableCameraPinType::Delegate)
		{
			continue;
		}

		const FScriptDelegate* SourceDelegate = Parameters.DelegateValues.Find(Param.ParameterName);
		if (!SourceDelegate)
		{
			if (Param.bRequired)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Required delegate parameter '%s' was not provided by the caller."),
					*Param.ParameterName.ToString());
			}
			continue;
		}

		if (!InCameraNodes.IsValidIndex(Param.TargetNodeIndex))
		{
			continue;
		}

		UComposableCameraCameraNodeBase* Node = InCameraNodes[Param.TargetNodeIndex].Get();
		if (!Node)
		{
			continue;
		}

		// Find the FDelegateProperty on the node by the pin's target name and write
		// the bound delegate directly into the node's UPROPERTY via reflection.
		FProperty* Prop = Node->GetClass()->FindPropertyByName(Param.TargetPinName);
		FDelegateProperty* DelegateProp = CastField<FDelegateProperty>(Prop);
		if (!DelegateProp)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ApplyDelegateBindings: Could not find FDelegateProperty '%s' on node class '%s'."),
				*Param.TargetPinName.ToString(),
				*Node->GetClass()->GetName());
			continue;
		}

		FScriptDelegate* DestDelegate = DelegateProp->GetPropertyValuePtr_InContainer(Node);
		if (!DestDelegate)
		{
			continue;
		}

		// Verify the source delegate's bound function signature matches the
		// target FDelegateProperty's expected signature before assigning.
		// FScriptDelegate carries (UObject* Object, FName FunctionName) only
		//. No signature record. So a stale BP / mistyped C++ caller can
		// install a delegate whose UFunction has a different parameter
		// layout than the target. If left unchecked, the eventual `Execute`
		// call walks the wrong parameter frame: ProcessEvent reads garbage
		// args / corrupts callee stack / asserts. Resolve the source's
		// UFunction by name on its bound UObject and compare against
		// `DelegateProp->SignatureFunction` via `IsSignatureCompatibleWith`
		// (the same predicate UE itself uses for delegate binding
		// validation). On mismatch, leave the target unbound and log so
		// the user can correct the wiring.
		auto IsDelegateSignatureCompatible = [&]() -> bool
		{
			// `FScriptDelegate::GetUObject()` is const-qualified and returns
			// `const UObject*`; `FindFunction` is const on UObject so we
			// can resolve through the const pointer. We don't need to
			// mutate the bound object here, only inspect its class.
			const UObject* BoundObj = SourceDelegate->GetUObject();
			if (!BoundObj)
			{
				// Empty/cleared delegate is fine. Assigning a default-
				// constructed FScriptDelegate is the documented way to
				// "unbind" the target.
				return true;
			}
			UFunction* SourceFunc = BoundObj->FindFunction(SourceDelegate->GetFunctionName());
			if (!SourceFunc)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Source delegate '%s' bound to '%s::%s' but the function does not exist on the bound object. Leaving target unbound."),
					*Param.ParameterName.ToString(),
					*BoundObj->GetClass()->GetName(),
					*SourceDelegate->GetFunctionName().ToString());
				return false;
			}
			if (!DelegateProp->SignatureFunction)
			{
				// Unusual. Target FDelegateProperty has no signature
				// recorded. Refuse rather than guess.
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Target FDelegateProperty '%s' on node class '%s' has no SignatureFunction. Leaving target unbound."),
					*Param.TargetPinName.ToString(),
					*Node->GetClass()->GetName());
				return false;
			}
			if (!SourceFunc->IsSignatureCompatibleWith(DelegateProp->SignatureFunction))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Source delegate '%s' (bound to '%s::%s') signature does not match target FDelegateProperty '%s' on node class '%s' (expected '%s'). Leaving target unbound to prevent ProcessEvent parameter-frame mismatch."),
					*Param.ParameterName.ToString(),
					*BoundObj->GetClass()->GetName(),
					*SourceDelegate->GetFunctionName().ToString(),
					*Param.TargetPinName.ToString(),
					*Node->GetClass()->GetName(),
					*DelegateProp->SignatureFunction->GetName());
				return false;
			}
			return true;
		};

		if (IsDelegateSignatureCompatible())
		{
			*DestDelegate = *SourceDelegate;
		}
		else
		{
			// Clear the target so a stale binding from a previous activation
			// doesn't survive the rejected new binding.
			DestDelegate->Unbind();
		}
	}
}

#if WITH_EDITOR
void UComposableCameraTypeAsset::RebuildCompiledVariableReads()
{
	CompiledVariableReads.Reset();
#if WITH_EDITORONLY_DATA
	const int32 ComputeNodeIndexBase = NodeTemplates.Num();
	auto FindVarByGuid = [&](const TArray<FComposableCameraInternalVariable>& Vars, const FGuid& Guid)
		-> const FComposableCameraInternalVariable*
	{
		for (const FComposableCameraInternalVariable& V : Vars)
		{
			if (V.VariableGuid == Guid)
			{
				return &V;
			}
		}
		return nullptr;
	};

	for (const FComposableCameraVariableNodeRecord& Record : VariableNodes)
	{
		if (Record.bIsSetter)
		{
			continue;
		}
		FName ResolvedName = Record.VariableName;
		if (Record.VariableGuid.IsValid())
		{
			if (const FComposableCameraInternalVariable* Var = FindVarByGuid(InternalVariables, Record.VariableGuid))
			{
				ResolvedName = Var->VariableName;
			}
			else if (const FComposableCameraInternalVariable* ExpVar = FindVarByGuid(ExposedVariables, Record.VariableGuid))
			{
				ResolvedName = ExpVar->VariableName;
			}
		}
		if (ResolvedName.IsNone())
		{
			continue;
		}
		for (const FComposableCameraVariablePinConnection& Conn : Record.Connections)
		{
			if (Conn.CameraNodeIndex == INDEX_NONE || Conn.CameraPinName.IsNone())
			{
				continue;
			}
			FComposableCameraCompiledVariableRead& Out = CompiledVariableReads.AddDefaulted_GetRef();
			Out.VariableName = ResolvedName;
			Out.RuntimeNodeIndex = Conn.bIsComputeChain
				? (ComputeNodeIndexBase + Conn.CameraNodeIndex)
				: Conn.CameraNodeIndex;
			Out.TargetPinName = Conn.CameraPinName;
		}
	}
#endif
}

void UComposableCameraTypeAsset::PreSave(FObjectPreSaveContext SaveContext)
{
	EnsureTemplateGuids();
	RebuildCompiledVariableReads();
	Super::PreSave(SaveContext);
}

void UComposableCameraTypeAsset::Build(bool bLogResult)
{
	++EvaluationRevision;
	RebuildCompiledVariableReads();
	BuildStatus = CollectBuildMessages(BuildMessages);
	CachedCompiledLayout.Reset();
	(void)GetCompiledLayout();
	if (bLogResult)
	{
		UE_LOG(LogComposableCameraSystem, Log, TEXT("Build complete for '%s': %s (%d messages)."),
			*GetName(),
			BuildStatus == EComposableCameraBuildStatus::Success ? TEXT("Success") :
			BuildStatus == EComposableCameraBuildStatus::SuccessWithWarnings ? TEXT("Warnings") : TEXT("Failed"),
			BuildMessages.Num());
	}
}

EComposableCameraBuildStatus UComposableCameraTypeAsset::CollectBuildMessages(
	TArray<FComposableCameraBuildMessage>& OutMessages) const
{
	OutMessages.Reset();
	EComposableCameraBuildStatus Status = EComposableCameraBuildStatus::Success;

	// Check: empty node chain.
	if (NodeTemplates.Num() == 0)
	{
		FComposableCameraBuildMessage Msg;
		Msg.Severity = 1; // Warning
		Msg.Message = FText::FromString(TEXT("Camera type has no nodes."));
		OutMessages.Add(Msg);
		Status = EComposableCameraBuildStatus::SuccessWithWarnings;
	}

	// Check: null node templates.
	for (int32 i = 0; i < NodeTemplates.Num(); ++i)
	{
		if (!NodeTemplates[i])
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2; // Error
			Msg.Message = FText::Format(
				FText::FromString(TEXT("Node at index {0} is null.")),
				FText::AsNumber(i));
			Msg.NodeIndex = i;
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}
	for (int32 i = 0; i < ComputeNodeTemplates.Num(); ++i)
	{
		if (!ComputeNodeTemplates[i])
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2; // Error
			Msg.Message = FText::Format(
				FText::FromString(TEXT("Compute node at index {0} is null.")),
				FText::AsNumber(i));
			Msg.NodeIndex = i;
			Msg.bIsComputeChain = true;
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}

	// Check: duplicate exposed parameter names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			if (SeenNames.Contains(Param.ParameterName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate exposed parameter name: '{0}'.")),
					FText::FromName(Param.ParameterName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Param.ParameterName);
		}
	}

	// Check: duplicate internal variable names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			if (SeenNames.Contains(Var.VariableName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate internal variable name: '{0}'.")),
					FText::FromName(Var.VariableName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Var.VariableName);
		}
	}

	// Check: duplicate exposed variable names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			if (SeenNames.Contains(Var.VariableName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate exposed variable name: '{0}'.")),
					FText::FromName(Var.VariableName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Var.VariableName);
		}
	}

	// Check: cross-set name uniqueness across ExposedParameters / InternalVariables
	// / ExposedVariables.
	//
	// All three collections share the runtime's FName keyspace inside the data
	// block. ExposedParameters land in ExposedParameterOffsets, both variable
	// kinds land in InternalVariableOffsets, and the caller's ParameterBlock is
	// indexed by name only. A collision between any two of these would either
	// overwrite a slot (ExposedVariable vs InternalVariable, caught defensively
	// in BuildRuntimeDataLayout) or silently misroute a caller value (exposed
	// parameter vs exposed variable with the same name would both try to read
	// the caller's block under identical keys). Flag it here at author time so
	// the user catches it in the editor rather than at runtime.
	{
		TMap<FName, const TCHAR*> NameSources; // FName ->"source category label"
		auto ClaimName = [&](FName Name, const TCHAR* Category)
		{
			if (Name.IsNone())
			{
				return;
			}
			if (const TCHAR* const* ExistingCategory = NameSources.Find(Name))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Name collision: '{0}' is declared as both a {1} and a {2}. Each exposed parameter, internal variable, and exposed variable must have a unique name.")),
					FText::FromName(Name),
					FText::FromString(*ExistingCategory),
					FText::FromString(Category));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			else
			{
				NameSources.Add(Name, Category);
			}
		};

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			ClaimName(Param.ParameterName, TEXT("exposed parameter"));
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			ClaimName(Var.VariableName, TEXT("internal variable"));
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			ClaimName(Var.VariableName, TEXT("exposed variable"));
		}
	}

	// Check: Struct pin entries must have a non-null StructType. Both POD and
	// non-POD struct pin types are now supported by the runtime -- POD goes
	// through the byte-array Storage path, non-POD through the typed
	// FInstancedStruct slot pool (see TechDoc.md Section 7.2 "ParameterBlock /
	// RuntimeDataBlock POD-vs-typed dispatch"). What still fails is a Struct
	// pin type with no StructType set: the layout pass cannot register a
	// slot, the parser cannot parse a value, and the runtime would silently
	// drop the field. Flag those at authoring time.
	{
		auto ValidateStructTypeOrFlag = [&OutMessages, &Status](
			EComposableCameraPinType PinType,
			UScriptStruct* StructType,
			FName Name,
			const TCHAR* Kind)
		{
			if (PinType != EComposableCameraPinType::Struct)
			{
				return;
			}
			if (!StructType)
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("{0} '{1}' has Struct pin type but no StructType set.")),
					FText::FromString(Kind),
					FText::FromName(Name));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
		};

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			ValidateStructTypeOrFlag(Param.PinType, Param.StructType, Param.ParameterName,
				TEXT("Exposed parameter"));
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			ValidateStructTypeOrFlag(Var.VariableType, Var.StructType, Var.VariableName,
				TEXT("Exposed variable"));
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			ValidateStructTypeOrFlag(Var.VariableType, Var.StructType, Var.VariableName,
				TEXT("Internal variable"));
		}
	}

	// Check: valid indices only.
	for (const FComposableCameraPinConnection& Conn : PinConnections)
	{
		if (Conn.SourceNodeIndex < 0 || Conn.SourceNodeIndex >= NodeTemplates.Num()
			|| Conn.TargetNodeIndex < 0 || Conn.TargetNodeIndex >= NodeTemplates.Num())
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2;
			Msg.Message = FText::FromString(TEXT("Connection references out-of-bounds node index."));
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}
	for (const FComposableCameraPinConnection& Conn : ComputePinConnections)
	{
		if (Conn.SourceNodeIndex < 0 || Conn.SourceNodeIndex >= ComputeNodeTemplates.Num()
			|| Conn.TargetNodeIndex < 0 || Conn.TargetNodeIndex >= ComputeNodeTemplates.Num())
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2;
			Msg.Message = FText::FromString(TEXT("Compute connection references out-of-bounds compute node index."));
			Msg.bIsComputeChain = true;
			if (Conn.TargetNodeIndex >= 0 && Conn.TargetNodeIndex < ComputeNodeTemplates.Num())
			{
				Msg.NodeIndex = Conn.TargetNodeIndex;
				Msg.PinName = Conn.TargetPinName;
			}
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}

	// Check: exposed + wired conflict (safety net).
	{
		TSet<FComposableCameraPinKey> WiredInputs;
		for (const FComposableCameraPinConnection& Conn : PinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			WiredInputs.Add(Key);
		}

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Param.TargetNodeIndex;
			Key.PinName = Param.TargetPinName;

			if (WiredInputs.Contains(Key))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Pin '{0}' on node {1} is both wired and exposed as parameter '{2}'. A pin cannot be both.")),
					FText::FromName(Param.TargetPinName),
					FText::AsNumber(Param.TargetNodeIndex),
					FText::FromName(Param.ParameterName));
				Msg.NodeIndex = Param.TargetNodeIndex;
				Msg.PinName = Param.TargetPinName;
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
		}
	}

	// Check: unwired required input pins.
	{
		// Collect all input pins that have a data source: direct wire,
		// exposed parameter, variable Get node connection, or per-instance
		// default override.
		TSet<FComposableCameraPinKey> ResolvedInputs;

		// 1. Direct camera-node-to-camera-node data wires.
		for (const FComposableCameraPinConnection& Conn : PinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			ResolvedInputs.Add(Key);
		}

		// 2. Exposed parameters (promoted input pins).
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Param.TargetNodeIndex;
			Key.PinName = Param.TargetPinName;
			ResolvedInputs.Add(Key);
		}

		// 3. Variable Get node connections. A Get node's output wired to a
		//    camera node's input pin feeds data from the variable. Compute
		//    connections are tracked in their own index space below.
		for (const FComposableCameraVariableNodeRecord& VarRec : VariableNodes)
		{
			if (VarRec.bIsSetter)
			{
				continue;
			}
			for (const FComposableCameraVariablePinConnection& VarConn : VarRec.Connections)
			{
				if (VarConn.bIsComputeChain)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = VarConn.CameraNodeIndex;
				Key.PinName = VarConn.CameraPinName;
				ResolvedInputs.Add(Key);
			}
		}

		// 4. Per-instance default overrides set in the Details panel.
		for (int32 OverrideIdx = 0; OverrideIdx < NodePinOverrides.Num(); ++OverrideIdx)
		{
			for (const FComposableCameraPinOverride& Override : NodePinOverrides[OverrideIdx].Overrides)
			{
				if (Override.bHasDefaultOverride)
				{
					FComposableCameraPinKey Key;
					Key.NodeIndex = OverrideIdx;
					Key.PinName = Override.PinName;
					ResolvedInputs.Add(Key);
				}
			}
		}

		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraCameraNodeBase* Node = NodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Input)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Pin.PinName;

				if (!ResolvedInputs.Contains(Key))
				{
					// When the pin declaration leaves DefaultValueString empty,
					// check whether the node class has an EditAnywhere UPROPERTY
					// with the same name. If so, the UPROPERTY's C++ initializer
					// serves as the implicit default and the node reads directly
					// from its member variable. No warning needed.
					const bool bHasDefaultValue = !Pin.DefaultValueString.IsEmpty();
					bool bHasPropertyDefault = false;
					if (!bHasDefaultValue)
					{
						const FProperty* Prop = Node->GetClass()->FindPropertyByName(Pin.PinName);
						bHasPropertyDefault = Prop && Prop->HasAnyPropertyFlags(CPF_Edit);
					}

					if (Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 2;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on node {1} ({2}) is not connected, not exposed, and has no default value.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						Status = EComposableCameraBuildStatus::Failed;
					}
					else if (Pin.bRequired && (bHasDefaultValue || bHasPropertyDefault))
					{
						// Required pin with a static fallback (declaration
						// DefaultValueString or same-named EditAnywhere
						// UPROPERTY), but no wire / exposure / variable-get /
						// per-instance default override. The asset still runs
						//. The runtime resolves the pin from whichever
						// fallback is present. But the author declared
						// `bRequired = true` to signal "this value matters",
						// and relying on an implicit fallback usually means
						// the author *intended* to supply a value and just
						// forgot. A warning gives the inline badge path
						// something to surface without blocking saves the
						// way an Error would.
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on node {1} ({2}) has no connection, exposure, or per-instance override. It will use the pin declaration's default or the node's same-named UPROPERTY. Wire it, expose it as a parameter, or set a default override to make the intent explicit.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
					else if (!Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Optional input pin '{0}' on node {1} ({2}) has no connection and no default value. Will use zero.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
				}
			}
		}
	}

	// Check: unwired required input pins on BeginPlay compute nodes.
	{
		TSet<FComposableCameraPinKey> ResolvedComputeInputs;

		for (const FComposableCameraPinConnection& Conn : ComputePinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			ResolvedComputeInputs.Add(Key);
		}

		for (const FComposableCameraVariableNodeRecord& VarRec : VariableNodes)
		{
			if (VarRec.bIsSetter)
			{
				continue;
			}
			for (const FComposableCameraVariablePinConnection& VarConn : VarRec.Connections)
			{
				if (!VarConn.bIsComputeChain)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = VarConn.CameraNodeIndex;
				Key.PinName = VarConn.CameraPinName;
				ResolvedComputeInputs.Add(Key);
			}
		}

		for (int32 OverrideIdx = 0; OverrideIdx < ComputeNodePinOverrides.Num(); ++OverrideIdx)
		{
			for (const FComposableCameraPinOverride& Override : ComputeNodePinOverrides[OverrideIdx].Overrides)
			{
				if (Override.bHasDefaultOverride)
				{
					FComposableCameraPinKey Key;
					Key.NodeIndex = OverrideIdx;
					Key.PinName = Override.PinName;
					ResolvedComputeInputs.Add(Key);
				}
			}
		}

		for (int32 NodeIdx = 0; NodeIdx < ComputeNodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraComputeNodeBase* Node = ComputeNodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Input)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Pin.PinName;

				if (!ResolvedComputeInputs.Contains(Key))
				{
					const bool bHasDefaultValue = !Pin.DefaultValueString.IsEmpty();
					bool bHasPropertyDefault = false;
					if (!bHasDefaultValue)
					{
						const FProperty* Prop = Node->GetClass()->FindPropertyByName(Pin.PinName);
						bHasPropertyDefault = Prop && Prop->HasAnyPropertyFlags(CPF_Edit);
					}

					if (Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 2;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on compute node {1} ({2}) is not connected and has no default value.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						Status = EComposableCameraBuildStatus::Failed;
					}
					else if (Pin.bRequired && (bHasDefaultValue || bHasPropertyDefault))
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on compute node {1} ({2}) has no connection or per-instance override. It will use the pin declaration's default or the node's same-named UPROPERTY. Wire it, connect a variable Get, or set a default override to make the intent explicit.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
					else if (!Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Optional input pin '{0}' on compute node {1} ({2}) has no connection and no default value. Will use zero.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
				}
			}
		}
	}

	// Check: camera node templates not reachable from the Start sentinel via
	// exec wires. The runtime's per-frame TickCamera walks FullExecChain when
	// it's non-empty (the design's authoritative tick-order surface) and any
	// node template whose index never appears in that array is silently dropped
	// to nullptr during ConstructCameraFromTypeAsset, so the node never ticks
	// at runtime even though it shows up in the graph.
	//
	// Surface that explicitly here. Designers visually rearranging two nodes
	// without wiring Start -> A -> B -> Output got a Patch / Camera asset that
	// silently fell back to the empty-chain linear walk and ticked in
	// NodeTemplates author order; the workaround was the hostile "delete and
	// re-add in the desired order" dance. A warning on each unwired camera
	// node makes the missing exec wires visible in the editor banner and the
	// per-node inline badge, so the canvas layout vs runtime tick order
	// mismatch isn't a silent footgun anymore.
	//
	// Only emitted when FullExecChain is non-empty (i.e. SOME exec wiring
	// exists) -- a Patch or asset with zero exec wires is handled by the
	// "Camera type has no nodes." / "no exec chain reachable" message above
	// and at the runtime fallback, both of which already cover the edge case.
	if (FullExecChain.Num() > 0)
	{
		TSet<int32> ReachableCameraNodeIndices;
		for (const FComposableCameraExecEntry& Entry : FullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& Entry.CameraNodeIndex != INDEX_NONE)
			{
				ReachableCameraNodeIndices.Add(Entry.CameraNodeIndex);
			}
		}
		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			if (!NodeTemplates[NodeIdx])
			{
				continue;
			}
			if (!ReachableCameraNodeIndices.Contains(NodeIdx))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 1; // Warning
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Camera node {0} ({1}) is not wired into the execution chain (no path from Start through this node to Output). It will not tick at runtime.")),
					FText::AsNumber(NodeIdx),
					FText::FromString(NodeTemplates[NodeIdx]->GetClass()->GetName()));
				Msg.NodeIndex = NodeIdx;
				OutMessages.Add(Msg);
				if (Status == EComposableCameraBuildStatus::Success)
				{
					Status = EComposableCameraBuildStatus::SuccessWithWarnings;
				}
			}
		}
	}

	// Same check for the BeginPlay compute chain. ComputeFullExecChain plays
	// the same role for one-shot compute nodes that FullExecChain plays for
	// per-frame camera nodes (TechDoc Section 6 / Section 4 lifecycle). A compute
	// node template not reachable from BeginPlay Start gets the same silent
	// nullptr-and-skip treatment in ConstructCameraFromTypeAsset's compute
	// duplication loop, so authoring an orphan compute node should produce the
	// same actionable warning rather than a quiet "ExecuteBeginPlay never ran".
	if (ComputeFullExecChain.Num() > 0)
	{
		TSet<int32> ReachableComputeNodeIndices;
		for (const FComposableCameraExecEntry& Entry : ComputeFullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& Entry.CameraNodeIndex != INDEX_NONE)
			{
				ReachableComputeNodeIndices.Add(Entry.CameraNodeIndex);
			}
		}
		for (int32 NodeIdx = 0; NodeIdx < ComputeNodeTemplates.Num(); ++NodeIdx)
		{
			if (!ComputeNodeTemplates[NodeIdx])
			{
				continue;
			}
			if (!ReachableComputeNodeIndices.Contains(NodeIdx))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 1; // Warning
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Compute node {0} ({1}) is not wired into the BeginPlay execution chain (no path from BeginPlay Start through this node). ExecuteBeginPlay will not run.")),
					FText::AsNumber(NodeIdx),
					FText::FromString(ComputeNodeTemplates[NodeIdx]->GetClass()->GetName()));
				Msg.NodeIndex = NodeIdx;
				Msg.bIsComputeChain = true;
				OutMessages.Add(Msg);
				if (Status == EComposableCameraBuildStatus::Success)
				{
					Status = EComposableCameraBuildStatus::SuccessWithWarnings;
				}
			}
		}
	}

	// Subclass extension point. Append any validation from the concrete asset
	// class (e.g. UComposableCameraPatchTypeAsset checks node Patch compatibility).
	// Each appended message's severity rolls Status up toward the more
	// severe category so the editor banner / per-node badges reflect it.
	{
		TArray<FComposableCameraBuildMessage> ExtraMessages;
		ComposableCameraAssetValidation::CollectTypeMessages(*this, ExtraMessages);
		ValidateAdditional(ExtraMessages);
		for (const FComposableCameraBuildMessage& Msg : ExtraMessages)
		{
			OutMessages.Add(Msg);
			if (Msg.Severity >= 2) // Error
			{
				Status = EComposableCameraBuildStatus::Failed;
			}
			else if (Msg.Severity == 1 && Status == EComposableCameraBuildStatus::Success) // Warning
			{
				Status = EComposableCameraBuildStatus::SuccessWithWarnings;
			}
		}
	}

	return Status;
}

EDataValidationResult UComposableCameraTypeAsset::IsDataValid(FDataValidationContext& Context) const
{
	const EDataValidationResult ParentResult = Super::IsDataValid(Context);
	TArray<FComposableCameraBuildMessage> Messages;
	const EComposableCameraBuildStatus Status = CollectBuildMessages(Messages);
	for (const FComposableCameraBuildMessage& Message : Messages)
	{
		if (Message.Severity >= 2) Context.AddError(Message.Message);
		else if (Message.Severity == 1) Context.AddWarning(Message.Message);
	}
	return ParentResult == EDataValidationResult::Invalid || Status == EComposableCameraBuildStatus::Failed
		? EDataValidationResult::Invalid : EDataValidationResult::Valid;
}

void UComposableCameraTypeAsset::EnsureInternalVariableGuids()
{
	bool bDirtied = false;
	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (!Var.VariableGuid.IsValid())
		{
			Var.VariableGuid = FGuid::NewGuid();
			bDirtied = true;
		}
	}
	if (bDirtied)
	{
		// Legacy migration. Don't dirty the package on load; the save will
		// pick up the new GUIDs the next time the user edits the asset.
	}
}

void UComposableCameraTypeAsset::EnsureTemplateGuids()
{
#if WITH_EDITORONLY_DATA
	auto EnsureArray = [](TArray<FGuid>& Guids, int32 TargetCount)
	{
		Guids.SetNum(TargetCount);
		TSet<FGuid> Seen;
		Seen.Reserve(TargetCount);
		for (FGuid& Id : Guids)
		{
			if (!Id.IsValid() || Seen.Contains(Id))
			{
				Id = FGuid::NewGuid();
			}
			Seen.Add(Id);
		}
	};
	EnsureArray(NodeTemplateGuids, NodeTemplates.Num());
	EnsureArray(ComputeNodeTemplateGuids, ComputeNodeTemplates.Num());
#endif
}

void UComposableCameraTypeAsset::EnsureExposedVariableGuids()
{
	// Mirror of EnsureInternalVariableGuids(). ExposedVariables share the
	// same struct type and the same GUID-based identity rules (editor graph
	// nodes resolve them by VariableGuid primary, VariableName fallback), so
	// they need the exact same migration pass.
	bool bDirtied = false;
	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (!Var.VariableGuid.IsValid())
		{
			Var.VariableGuid = FGuid::NewGuid();
			bDirtied = true;
		}
	}
	if (bDirtied)
	{
		// Same rationale as the internal variant. PostLoad migration should
		// not mark the package dirty; the next user edit will persist the new
		// GUIDs naturally.
	}
}

FName UComposableCameraTypeAsset::MakeUniqueExposedName(FName BaseName, FName NameAlreadyOwned) const
{
	// Empty / None names cannot be made unique. Bail out and let the caller
	// decide what to do (typically they shouldn't be calling us with NAME_None
	// in the first place, but defending against it keeps the helper safe).
	if (BaseName.IsNone())
	{
		return BaseName;
	}

	// Build the set of currently-used names across all three collections.
	// The cross-set uniqueness invariant is enforced at Build() time, but
	// PostLoad migration may be running on legacy assets where it has not
	// yet been satisfied. That's exactly why this helper exists.
	TSet<FName> UsedNames;
	UsedNames.Reserve(ExposedParameters.Num() + ExposedVariables.Num() + InternalVariables.Num());

	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (!Param.ParameterName.IsNone() && Param.ParameterName != NameAlreadyOwned)
		{
			UsedNames.Add(Param.ParameterName);
		}
	}
	for (const FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (!Var.VariableName.IsNone() && Var.VariableName != NameAlreadyOwned)
		{
			UsedNames.Add(Var.VariableName);
		}
	}
	for (const FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (!Var.VariableName.IsNone() && Var.VariableName != NameAlreadyOwned)
		{
			UsedNames.Add(Var.VariableName);
		}
	}

	// Fast path: BaseName is already free.
	if (!UsedNames.Contains(BaseName))
	{
		return BaseName;
	}

	// Suffix path: try BaseName_2, BaseName_3, ... until we find a free slot.
	// Start at 2 because the unsuffixed BaseName is conceptually "_1" and is
	// what the user typed; matching the convention humans use when naming
	// duplicates by hand.
	const FString BaseString = BaseName.ToString();
	for (int32 Suffix = 2; Suffix < TNumericLimits<int32>::Max(); ++Suffix)
	{
		const FName Candidate(*FString::Printf(TEXT("%s_%d"), *BaseString, Suffix));
		if (!UsedNames.Contains(Candidate))
		{
			return Candidate;
		}
	}

	// Pathological. Couldn't find a free name in 2 billion tries. Return the
	// base and let downstream validation flag it. This branch is unreachable
	// in any sane authoring scenario.
	return BaseName;
}

bool UComposableCameraTypeAsset::DeduplicateExposedNames()
{
	// We walk all three collections in a fixed order and track every name
	// we've already seen. The first occurrence of any name is preserved
	// untouched; subsequent occurrences get suffixed.
	//
	// Order matters: ExposedParameters->ExposedVariables ->InternalVariables.
	// ExposedParameters come first because they're directly user-facing on K2
	// nodes. Preserving their authored names preserves any existing K2 node
	// override-pin selections (UK2Node_ActivateComposableCamera::UserOverrideNames
	// keys on these names).
	TSet<FName> SeenNames;
	SeenNames.Reserve(ExposedParameters.Num() + ExposedVariables.Num() + InternalVariables.Num());
	bool bAnyRenamed = false;

	auto Suffix = [&SeenNames](FName BaseName) -> FName
	{
		// Local mirror of the MakeUniqueExposedName suffix loop, but keyed on
		// SeenNames (the names we've already committed to during this pass)
		// rather than the live asset state. This avoids the case where two
		// duplicates of the same name would both look free against the asset
		// (because we haven't renamed either yet) and end up colliding with
		// each other after the rename.
		const FString BaseString = BaseName.ToString();
		for (int32 SuffixIndex = 2; SuffixIndex < TNumericLimits<int32>::Max(); ++SuffixIndex)
		{
			const FName Candidate(*FString::Printf(TEXT("%s_%d"), *BaseString, SuffixIndex));
			if (!SeenNames.Contains(Candidate))
			{
				return Candidate;
			}
		}
		return BaseName;
	};

	for (FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Param.ParameterName))
		{
			const FName OldName = Param.ParameterName;
			const FName NewName = Suffix(OldName);
			Param.ParameterName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate exposed parameter name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Param.ParameterName);
		}
	}

	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Var.VariableName))
		{
			const FName OldName = Var.VariableName;
			const FName NewName = Suffix(OldName);
			Var.VariableName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate exposed variable name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Var.VariableName);
		}
	}

	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		if (SeenNames.Contains(Var.VariableName))
		{
			const FName OldName = Var.VariableName;
			const FName NewName = Suffix(OldName);
			Var.VariableName = NewName;
			SeenNames.Add(NewName);
			bAnyRenamed = true;
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("[%s] Duplicate internal variable name '%s' renamed to '%s' during PostLoad migration."),
				*GetName(), *OldName.ToString(), *NewName.ToString());
		}
		else
		{
			SeenNames.Add(Var.VariableName);
		}
	}

	return bAnyRenamed;
}

void UComposableCameraTypeAsset::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	++EvaluationRevision;
	CachedCompiledLayout.Reset();
	const FName PropertyName = PropertyChangedEvent.PropertyChain.GetActiveMemberNode()
		? PropertyChangedEvent.PropertyChain.GetActiveMemberNode()->GetValue()->GetFName()
		: NAME_None;

	if (PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, InternalVariables))
	{
		EnsureInternalVariableGuids();
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(UComposableCameraTypeAsset, ExposedVariables))
	{
		EnsureExposedVariableGuids();
	}

	RebuildCompiledVariableReads();
	Super::PostEditChangeChainProperty(PropertyChangedEvent);
}

void UComposableCameraTypeAsset::PostEditUndo()
{
	Super::PostEditUndo();
	++EvaluationRevision;
	CachedCompiledLayout.Reset();
	RebuildCompiledVariableReads();
}
#endif

void UComposableCameraTypeAsset::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	UComposableCameraTypeAsset* This = CastChecked<UComposableCameraTypeAsset>(InThis);
	if (This->CachedCompiledLayout.IsValid())
	{
		This->CachedCompiledLayout->AddReferencedObjects(Collector);
	}
	Super::AddReferencedObjects(InThis, Collector);
}

void UComposableCameraTypeAsset::PostLoad()
{
	Super::PostLoad();

	if (CameraTag.IsValid())
	{
		if (CameraTags.IsEmpty())
		{
			CameraTags.AddTag(CameraTag);
		}
		CameraTag = FGameplayTag::EmptyTag;
	}

	for (FComposableCameraInternalVariable& Var : InternalVariables)
	{
		Var.MigrateLegacyInitialValueString();
	}
	for (FComposableCameraInternalVariable& Var : ExposedVariables)
	{
		Var.MigrateLegacyInitialValueString();
	}

#if WITH_EDITOR
	EnsureInternalVariableGuids();
	EnsureExposedVariableGuids();
	EnsureTemplateGuids();
	DeduplicateExposedNames();
	RebuildCompiledVariableReads();
#endif

	if (!HasAnyFlags(RF_ClassDefaultObject | RF_NeedLoad))
	{
		for (UComposableCameraCameraNodeBase* Node : NodeTemplates)
		{
			if (Node)
			{
				Node->ConditionalPostLoad();
			}
		}
		for (UComposableCameraComputeNodeBase* Node : ComputeNodeTemplates)
		{
			if (Node)
			{
				Node->ConditionalPostLoad();
			}
		}
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			if (Param.StructType) { Param.StructType->ConditionalPostLoad(); }
			if (Param.EnumType) { Param.EnumType->ConditionalPostLoad(); }
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			if (Var.StructType) { Var.StructType->ConditionalPostLoad(); }
			if (Var.EnumType) { Var.EnumType->ConditionalPostLoad(); }
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			if (Var.StructType) { Var.StructType->ConditionalPostLoad(); }
			if (Var.EnumType) { Var.EnumType->ConditionalPostLoad(); }
		}
		CachedCompiledLayout.Reset();
		(void)GetCompiledLayout();
	}
}

FPrimaryAssetId UComposableCameraTypeAsset::GetPrimaryAssetId() const
{
	return FPrimaryAssetId("ComposableCameraType", GetFName());
}
