// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAssetInternal.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "Nodes/ComposableCameraSubGraphNode.h"
#include "UObject/UnrealType.h"

namespace
{
	/** Predicate matching BuildRuntimeDataLayoutUncached slot allocation rules so downstream variable passes agree on slot ownership. */
	bool CanAllocateVariableSlot(const FComposableCameraInternalVariable& Var)
	{
		return !Var.VariableName.IsNone()
			&& Var.VariableType != EComposableCameraPinType::Delegate
			&& (Var.VariableType != EComposableCameraPinType::Struct || Var.StructType != nullptr)
			&& GetVariableSlotSize(Var.VariableType, Var.StructType) > 0;
	}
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
		if (DataBlock.ExposedParameterOffsets.Contains(Param.ParameterName))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] duplicate exposed parameter '%s'. Skipping duplicate (first declaration wins)."),
				*GetName(), *Param.ParameterName.ToString());
			continue;
		}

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
		if (!CanAllocateVariableSlot(Var))
		{
			continue;
		}
		if (DataBlock.InternalVariableOffsets.Contains(Var.VariableName))
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("BuildRuntimeDataLayout: [%s] duplicate internal variable '%s'. Skipping duplicate (first declaration wins)."),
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
		if (!CanAllocateVariableSlot(Var))
		{
			continue;
		}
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
				FInstancedStruct* Dst = DataBlock.TryGetStructSlotMutable(Offset);
				if (!Dst || !Dst->IsValid() || !Src->IsValid() || Dst->GetScriptStruct() != Src->GetScriptStruct())
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("BuildRuntimeDataLayout: [%s] struct slot type mismatch while seeding '%s' on %s node %d (slot='%s', value='%s'). Skipping seed."),
						*GetName(), *Name.ToString(), NodeKind, NodeIdx,
						(Dst && Dst->IsValid() && Dst->GetScriptStruct()) ? *Dst->GetScriptStruct()->GetName() : TEXT("invalid"),
						(Src->IsValid() && Src->GetScriptStruct()) ? *Src->GetScriptStruct()->GetName() : TEXT("invalid"));
					return;
				}
				Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), Src->GetMemory());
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

	// --- Seed exposed parameter slots with authored defaults ---
	//
	// Optional (!bRequired) exposed parameters may be omitted by callers
	// (K2 nodes without override pins, C++ callers passing partial blocks,
	// MixingCameraNode, PathGuidedTransition). Seed every exposed parameter
	// slot with its authored default so omitted parameters preserve the
	// node's configured value instead of reading zero-initialized bytes.
	// Track ClaimedParamNames (first-wins) so skipped duplicate entries never
	// overwrite or type-confuse the owning slot.
	TSet<FName> ClaimedParamNames;
	ClaimedParamNames.Reserve(ExposedParameters.Num());
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.PinType == EComposableCameraPinType::Delegate
			|| (Param.PinType == EComposableCameraPinType::Struct && !Param.StructType))
		{
			continue;
		}
		const int32* ParamOffset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName);
		if (!ParamOffset)
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedParamNames.Add(Param.ParameterName, &bAlreadyClaimed);
		if (bAlreadyClaimed)
		{
			continue;
		}
		if (Param.PinType == EComposableCameraPinType::Actor)
		{
			continue;
		}

		if (Param.PinType == EComposableCameraPinType::Object)
		{
			const FString DefaultObjPath = GetExposedParameterDefaultValue(Param);
			if (!DefaultObjPath.IsEmpty())
			{
				const UComposableCameraCameraNodeBase* TargetNode = NodeTemplates.IsValidIndex(Param.TargetNodeIndex)
					? NodeTemplates[Param.TargetNodeIndex].Get()
					: (ComputeNodeTemplates.IsValidIndex(Param.TargetNodeIndex - ComputeNodeIndexBase)
						? static_cast<const UComposableCameraCameraNodeBase*>(ComputeNodeTemplates[Param.TargetNodeIndex - ComputeNodeIndexBase].Get())
						: nullptr);
				bool bSeededDirectObject = false;
				if (TargetNode)
				{
					const auto BindingTable = TargetNode->GetOrBuildPinBindings();
					for (const FComposableCameraNodePinBinding& Binding : BindingTable->InputBindings)
					{
						if (Binding.PinName == Param.TargetPinName && Binding.BackingProperty)
						{
							if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Binding.BackingProperty))
							{
								UObject* ObjVal = ObjProp->GetObjectPropertyValue_InContainer(TargetNode);
								if (ObjVal && ObjVal->GetPathName() == DefaultObjPath)
								{
									DataBlock.WriteValue<UObject*>(*ParamOffset, ObjVal);
									bSeededDirectObject = true;
								}
							}
							break;
						}
					}
				}
				if (!bSeededDirectObject)
				{
					SeedSlot(*ParamOffset, Param.PinType, Param.StructType, Param.EnumType,
						Param.ParameterName, DefaultObjPath, Param.TargetNodeIndex, TEXT("exposed-parameter"));
				}
			}
			continue;
		}

		const FString DefaultVal = GetExposedParameterDefaultValue(Param);
		if (!DefaultVal.IsEmpty())
		{
			SeedSlot(*ParamOffset, Param.PinType, Param.StructType, Param.EnumType,
				Param.ParameterName, DefaultVal, Param.TargetNodeIndex, TEXT("exposed-parameter"));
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
	TSet<FName> ClaimedExposureNames;
	ClaimedExposureNames.Reserve(ExposedParameters.Num());
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.PinType == EComposableCameraPinType::Delegate
			|| (Param.PinType == EComposableCameraPinType::Struct && !Param.StructType))
		{
			continue;
		}
		const int32* ParamOffset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName);
		if (!ParamOffset)
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedExposureNames.Add(Param.ParameterName, &bAlreadyClaimed);
		if (bAlreadyClaimed)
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
			if (V.VariableName == Name && CanAllocateVariableSlot(V))
			{
				return &V;
			}
		}
		return nullptr;
	};

	auto FindCanonicalSlotOwnerVar = [&](FName Name) -> const FComposableCameraInternalVariable*
	{
		if (const FComposableCameraInternalVariable* InternalVar = FindVarByName(InternalVariables, Name))
		{
			return InternalVar;
		}
		return FindVarByName(ExposedVariables, Name);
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

			const FComposableCameraInternalVariable* SlotOwnerVar = FindCanonicalSlotOwnerVar(ResolvedName);
			if (ResolvedVar && ResolvedVar != SlotOwnerVar)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("BuildRuntimeDataLayout: [%s] Get variable node for '%s' (Guid=%s) references a shadowed or unallocated variable declaration; skipping wire to prevent cross-type slot aliasing."),
					*GetName(), *ResolvedName.ToString(), *Record.VariableGuid.ToString());
				continue;
			}
			if (!ResolvedVar)
			{
				ResolvedVar = SlotOwnerVar;
			}

			if (!SlotOwnerVar || !DataBlock.InternalVariableOffsets.Contains(ResolvedName))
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
			const FComposableCameraInternalVariable* ResolvedVar = FindCanonicalSlotOwnerVar(Read.VariableName);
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
			// InternalVariableOffsets keying and slot-allocation eligibility).
			const FComposableCameraInternalVariable* Var = FindCanonicalSlotOwnerVar(Entry.VariableName);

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
			// GUID-first identity: if the entry's VariableGuid resolves to a different
			// declaration than the name's canonical slot owner (e.g. a stale name after a
			// PostLoad dedupe rename), never write into another variable's slot.
			if (Entry.VariableGuid.IsValid())
			{
				const FComposableCameraInternalVariable* GuidVar = nullptr;
				for (const TArray<FComposableCameraInternalVariable>* Vars : { &InternalVariables, &ExposedVariables })
				{
					for (const FComposableCameraInternalVariable& V : *Vars)
					{
						if (V.VariableGuid == Entry.VariableGuid)
						{
							GuidVar = &V;
							break;
						}
					}
					if (GuidVar) { break; }
				}
				if (GuidVar && GuidVar != Var)
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("BuildRuntimeDataLayout: [%s] %s SetVariable entry %d: name '%s' resolves to a different declaration than its VariableGuid ('%s'). Disabling entry to prevent cross-variable writes."),
						*GetName(), ChainKind, EntryIdx, *Entry.VariableName.ToString(), *GuidVar->VariableName.ToString());
					OutInvalidIndices.Add(EntryIdx);
					continue;
				}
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
		Mix(Node->bIsMuted ? 1ULL : 0ULL);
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
		else if (const auto* Sub = Cast<UComposableCameraSubGraphNode>(Node))
		{
			if (const auto* Conditional = Cast<UComposableCameraConditionalSubGraphNode>(Sub))
			{
				Mix(Conditional->bCondition ? 1ULL : 0ULL);
			}
			for (int32 Branch = 0; Branch < Sub->GetBranchCount(); ++Branch)
			{
				const UComposableCameraTypeAsset* Child = Sub->GetBranchAsset(Branch);
				Mix(reinterpret_cast<UPTRINT>(Child));
				if (Child && Child != this)
				{
					Mix(static_cast<uint64>(Child->GetEvaluationRevision()));
				}
			}
		}
		else if (const auto* DTF = ExactCast<UComposableCameraDoubleToFloatNode>(Node))
		{
			Mix(GetTypeHash(DTF->Value));
		}
		else if (const auto* Cmp = ExactCast<UComposableCameraCompareNode>(Node))
		{
			Mix(static_cast<uint64>(Cmp->Operation));
			Mix(GetTypeHash(Cmp->A));
			Mix(GetTypeHash(Cmp->B));
			Mix(GetTypeHash(Cmp->Tolerance));
		}
		else if (const auto* Logic = ExactCast<UComposableCameraBooleanLogicNode>(Node))
		{
			Mix(static_cast<uint64>(Logic->Operation));
			Mix(Logic->bA ? 1ULL : 0ULL);
			Mix(Logic->bB ? 1ULL : 0ULL);
		}
		else if (const auto* Vec = ExactCast<UComposableCameraVectorMathNode>(Node))
		{
			Mix(static_cast<uint64>(Vec->Operation));
			Mix(GetTypeHash(Vec->A));
			Mix(GetTypeHash(Vec->B));
			Mix(GetTypeHash(Vec->Scalar));
		}
		else if (const auto* MakeVec = ExactCast<UComposableCameraMakeVectorNode>(Node))
		{
			Mix(GetTypeHash(MakeVec->X));
			Mix(GetTypeHash(MakeVec->Y));
			Mix(GetTypeHash(MakeVec->Z));
		}
		else if (const auto* BreakVec = ExactCast<UComposableCameraBreakVectorNode>(Node))
		{
			Mix(GetTypeHash(BreakVec->Value));
		}
	}

	Mix(static_cast<uint64>(ComputeNodeTemplates.Num()));
	for (const UComposableCameraComputeNodeBase* Node : ComputeNodeTemplates)
	{
		Mix(reinterpret_cast<UPTRINT>(Node));
		if (Node)
		{
			MixClassChain(Node->GetClass());
			Mix(Node->bIsMuted ? 1ULL : 0ULL);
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

	auto MixStructType = [&Mix](const UScriptStruct* RootStruct)
	{
		TSet<const UScriptStruct*, DefaultKeyFuncs<const UScriptStruct*>, TInlineSetAllocator<8>> Visited;
		auto MixPropertyStruct = [](const FProperty* Prop, auto& MixStructRef, auto& MixPropRef) -> void
		{
			if (!Prop)
			{
				return;
			}
			if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				MixStructRef(StructProp->Struct.Get(), MixStructRef, MixPropRef);
			}
			else if (const FArrayProperty* ArrayProp = CastField<FArrayProperty>(Prop))
			{
				MixPropRef(ArrayProp->Inner, MixStructRef, MixPropRef);
			}
			else if (const FSetProperty* SetProp = CastField<FSetProperty>(Prop))
			{
				MixPropRef(SetProp->ElementProp, MixStructRef, MixPropRef);
			}
			else if (const FMapProperty* MapProp = CastField<FMapProperty>(Prop))
			{
				MixPropRef(MapProp->KeyProp, MixStructRef, MixPropRef);
				MixPropRef(MapProp->ValueProp, MixStructRef, MixPropRef);
			}
		};
		auto MixStructRecursive = [&Mix, &Visited](const UScriptStruct* StructType, auto& MixStructRef, auto& MixPropRef) -> void
		{
			Mix(reinterpret_cast<UPTRINT>(StructType));
			if (!StructType || Visited.Contains(StructType))
			{
				return;
			}
			Visited.Add(StructType);
			Mix(static_cast<uint64>(StructType->GetStructureSize()));
#if WITH_EDITORONLY_DATA
			Mix(static_cast<uint64>(StructType->FieldPathSerialNumber));
#endif
			for (TFieldIterator<FProperty> PropIt(StructType); PropIt; ++PropIt)
			{
				MixPropRef(*PropIt, MixStructRef, MixPropRef);
			}
		};
		MixStructRecursive(RootStruct, MixStructRecursive, MixPropertyStruct);
	};

	Mix(static_cast<uint64>(ExposedParameters.Num()));
	for (const FComposableCameraExposedParameter& P : ExposedParameters)
	{
		Mix(GetTypeHash(P.ParameterName));
		Mix(static_cast<uint64>(P.PinType));
		MixStructType(P.StructType.Get());
		Mix(reinterpret_cast<UPTRINT>(P.EnumType.Get()));
		Mix(static_cast<uint64>(P.TargetNodeIndex));
		Mix(GetTypeHash(P.TargetPinName));
		Mix(GetTypeHash(GetExposedParameterDefaultValue(P)));
	}

	auto MixVars = [&Mix, &MixStructType](const TArray<FComposableCameraInternalVariable>& Vars)
	{
		Mix(static_cast<uint64>(Vars.Num()));
		for (const FComposableCameraInternalVariable& V : Vars)
		{
			Mix(GetTypeHash(V.VariableName));
			Mix(GetTypeHash(V.VariableGuid));
			Mix(static_cast<uint64>(V.VariableType));
			MixStructType(V.StructType.Get());
			Mix(reinterpret_cast<UPTRINT>(V.EnumType.Get()));
			Mix(V.bResetEveryFrame ? 1ULL : 0ULL);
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

	// Compile per-frame variable reset ops (bResetEveryFrame == true).
	// First-wins across InternalVariables -> ExposedVariables so a shadowed
	// duplicate entry cannot attach a reset op to another variable's slot.
	TSet<FName> ClaimedResetVarNames;
	ClaimedResetVarNames.Reserve(InternalVariables.Num() + ExposedVariables.Num());
	auto AppendResetOps = [&](const TArray<FComposableCameraInternalVariable>& Vars, bool bIsExposed)
	{
		for (const FComposableCameraInternalVariable& Var : Vars)
		{
			if (!CanAllocateVariableSlot(Var))
			{
				continue;
			}
			const int32* VarOffset = BaseBlock.InternalVariableOffsets.Find(Var.VariableName);
			if (!VarOffset)
			{
				continue;
			}
			bool bAlreadyClaimed = false;
			ClaimedResetVarNames.Add(Var.VariableName, &bAlreadyClaimed);
			if (bAlreadyClaimed || !Var.bResetEveryFrame)
			{
				continue;
			}
			const auto* Shape = BaseBlock.SlotShapes.Find(*VarOffset);
			if (!Shape)
			{
				continue;
			}
			FComposableCameraCompiledResetOp& Op = Layout->PerFrameVariableResetOps.AddDefaulted_GetRef();
			Op.VariableName = Var.VariableName;
			Op.Offset = *VarOffset;
			Op.ByteSize = BaseBlock.IsStructSlotOffset(*VarOffset) ? 0 : Shape->Size;
			Op.PinType = Shape->PinType;
			Op.bIsExposedVariable = bIsExposed;
		}
	};
	AppendResetOps(InternalVariables, /*bIsExposed=*/false);
	AppendResetOps(ExposedVariables, /*bIsExposed=*/true);

	// Pre-compute active node masks for camera and compute chains.
	const int32 CameraNodeCount = NodeTemplates.Num();
	const int32 ComputeNodeCount = ComputeNodeTemplates.Num();
	Layout->ActiveCameraNodeMask.Init(false, CameraNodeCount);
	Layout->LoweredInlineMathNodeMask.Init(false, CameraNodeCount);
	if (FullExecChain.Num() > 0)
	{
		Layout->bFilterOrphanCameraNodes = true;
		for (const FComposableCameraExecEntry& Entry : FullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& CameraNodeCount > 0
				&& Entry.CameraNodeIndex >= 0
				&& Entry.CameraNodeIndex < CameraNodeCount)
			{
				Layout->ActiveCameraNodeMask[Entry.CameraNodeIndex] = true;
			}
		}
	}
	else if (ExecutionOrder.Num() > 0)
	{
		Layout->bFilterOrphanCameraNodes = true;
		for (const int32 Idx : ExecutionOrder)
		{
			if (Idx >= 0 && Idx < CameraNodeCount)
			{
				Layout->ActiveCameraNodeMask[Idx] = true;
			}
		}
	}

	Layout->ActiveComputeNodeMask.Init(false, ComputeNodeCount);
	if (ComputeFullExecChain.Num() > 0)
	{
		Layout->bFilterOrphanComputeNodes = true;
		for (const FComposableCameraExecEntry& Entry : ComputeFullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& ComputeNodeCount > 0
				&& Entry.CameraNodeIndex >= 0
				&& Entry.CameraNodeIndex < ComputeNodeCount)
			{
				Layout->ActiveComputeNodeMask[Entry.CameraNodeIndex] = true;
			}
		}
	}
	else if (ComputeExecutionOrder.Num() > 0)
	{
		Layout->bFilterOrphanComputeNodes = true;
		for (const int32 Idx : ComputeExecutionOrder)
		{
			if (Idx >= 0 && Idx < ComputeNodeCount)
			{
				Layout->ActiveComputeNodeMask[Idx] = true;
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
		Span.CompiledClassChainLayoutHash =
			UComposableCameraCameraNodeBase::ComputeClassChainLayoutHash(Template->GetClass());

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
	auto ResolveVectorInput = [&](int32 RuntimeIdx, FName PinName, const FVector& DefaultConst) -> FComposableCameraCompiledVectorInput
	{
		FComposableCameraCompiledVectorInput In;
		In.Constant = DefaultConst;
		int32 Off = INDEX_NONE;
		if (BaseBlock.ResolveInputPinOffset(RuntimeIdx, PinName, Off))
		{
			const auto* Shape = BaseBlock.SlotShapes.Find(Off);
			if (Shape && Shape->PinType == EComposableCameraPinType::Vector3D && Shape->Size == sizeof(FVector))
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
#if UE_BUILD_SHIPPING
		if (Node->bIsMuted)
		{
			return;
		}
#endif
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
			else if (const auto* CmpNode = ExactCast<UComposableCameraCompareNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("A"), CmpNode->A);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("B"), CmpNode->B);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("Tolerance"), CmpNode->Tolerance);
				Payload.Int0 = ResolveEnumInput(CameraNodeIdx, TEXT("Operation"), static_cast<int64>(CmpNode->Operation));
				Step.Kind = EComposableCameraCompiledStepKind::MathCompare;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* LogicNode = ExactCast<UComposableCameraBooleanLogicNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Bool0 = ResolveBoolInput(CameraNodeIdx, TEXT("bA"), LogicNode->bA);
				Payload.Bool1 = ResolveBoolInput(CameraNodeIdx, TEXT("bB"), LogicNode->bB);
				Payload.Int0 = ResolveEnumInput(CameraNodeIdx, TEXT("Operation"), static_cast<int64>(LogicNode->Operation));
				Step.Kind = EComposableCameraCompiledStepKind::MathBooleanLogic;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* VecNode = ExactCast<UComposableCameraVectorMathNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Vec0 = ResolveVectorInput(CameraNodeIdx, TEXT("A"), VecNode->A);
				Payload.Vec1 = ResolveVectorInput(CameraNodeIdx, TEXT("B"), VecNode->B);
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("Scalar"), VecNode->Scalar);
				Payload.Int0 = ResolveEnumInput(CameraNodeIdx, TEXT("Operation"), static_cast<int64>(VecNode->Operation));
				Step.Kind = EComposableCameraCompiledStepKind::MathVector;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
			else if (const auto* MakeVecNode = ExactCast<UComposableCameraMakeVectorNode>(Node))
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = *ResultOffset;
				Payload.Float0 = ResolveFloatInput(CameraNodeIdx, TEXT("X"), MakeVecNode->X);
				Payload.Float1 = ResolveFloatInput(CameraNodeIdx, TEXT("Y"), MakeVecNode->Y);
				Payload.Float2 = ResolveFloatInput(CameraNodeIdx, TEXT("Z"), MakeVecNode->Z);
				Step.Kind = EComposableCameraCompiledStepKind::MathMakeVector;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
		}
		else if (const auto* BreakVecNode = ExactCast<UComposableCameraBreakVectorNode>(Node))
		{
			const int32* OutX = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ CameraNodeIdx, TEXT("X") });
			const int32* OutY = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ CameraNodeIdx, TEXT("Y") });
			const int32* OutZ = BaseBlock.OutputPinOffsets.Find(FComposableCameraPinKey{ CameraNodeIdx, TEXT("Z") });
			const int32 OffX = (OutX && *OutX >= 0 && !BaseBlock.IsStructSlotOffset(*OutX)) ? *OutX : INDEX_NONE;
			const int32 OffY = (OutY && *OutY >= 0 && !BaseBlock.IsStructSlotOffset(*OutY)) ? *OutY : INDEX_NONE;
			const int32 OffZ = (OutZ && *OutZ >= 0 && !BaseBlock.IsStructSlotOffset(*OutZ)) ? *OutZ : INDEX_NONE;
			if (OffX >= 0)
			{
				FComposableCameraCompiledMathPayload Payload;
				Payload.ResultOffset = OffX;
				Payload.ResultOffset1 = OffY;
				Payload.ResultOffset2 = OffZ;
				Payload.Vec0 = ResolveVectorInput(CameraNodeIdx, TEXT("Value"), BreakVecNode->Value);
				Step.Kind = EComposableCameraCompiledStepKind::MathBreakVector;
				Step.MathPayloadIndex = Layout->MathPayloads.Add(Payload);
			}
		}

		if (Step.Kind != EComposableCameraCompiledStepKind::CameraNode
			&& Layout->LoweredInlineMathNodeMask.IsValidIndex(CameraNodeIdx))
		{
			Layout->LoweredInlineMathNodeMask[CameraNodeIdx] = true;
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
	else if (ExecutionOrder.Num() > 0)
	{
		Layout->CameraExecSteps.Reserve(ExecutionOrder.Num());
		TBitArray<> Emitted(false, CameraNodeCount);
		for (const int32 OrderedIdx : ExecutionOrder)
		{
			if (OrderedIdx >= 0 && OrderedIdx < CameraNodeCount && !Emitted[OrderedIdx])
			{
				Emitted[OrderedIdx] = true;
				EmitCameraNodeStep(OrderedIdx, Layout->CameraExecSteps);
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

	// Pre-compute exact contiguous Arena byte footprint for active non-lowered Node Evaluators.
	{
		uint32 TotalArenaBytes = 0;
		uint32 MaxArenaAlign = 32;
		auto AccumulateEvaluatorSize = [&](const UComposableCameraCameraNodeBase* Template)
		{
			if (!Template)
			{
				return;
			}
#if UE_BUILD_SHIPPING
			if (Template->bIsMuted)
			{
				return;
			}
#endif
			const FComposableCameraNodeEvaluatorSizeInfo Info = Template->GetNodeEvaluatorSizeInfo();
			const uint32 AlignVal = FMath::Max<uint32>(Info.Alignment, 1u);
			MaxArenaAlign = FMath::Max(MaxArenaAlign, FMath::RoundUpToPowerOfTwo(AlignVal));
			TotalArenaBytes = Align(TotalArenaBytes, AlignVal) + FMath::Max<uint32>(Info.Size, 1u);
		};

		for (int32 i = 0; i < CameraNodeCount; ++i)
		{
			if (Layout->bFilterOrphanCameraNodes && !Layout->ActiveCameraNodeMask[i])
			{
				continue;
			}
			if (Layout->LoweredInlineMathNodeMask.IsValidIndex(i) && Layout->LoweredInlineMathNodeMask[i])
			{
				continue;
			}
			AccumulateEvaluatorSize(NodeTemplates[i].Get());
		}
		for (int32 i = 0; i < ComputeNodeCount; ++i)
		{
			if (Layout->bFilterOrphanComputeNodes && !Layout->ActiveComputeNodeMask[i])
			{
				continue;
			}
			AccumulateEvaluatorSize(ComputeNodeTemplates[i].Get());
		}

		Layout->NodeEvaluatorArenaBytes = TotalArenaBytes;
		Layout->NodeEvaluatorMaxAlignment = MaxArenaAlign;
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
#if UE_BUILD_SHIPPING
					if (ComputeNodeTemplates[Entry.CameraNodeIndex]->bIsMuted)
					{
						continue;
					}
#endif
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
