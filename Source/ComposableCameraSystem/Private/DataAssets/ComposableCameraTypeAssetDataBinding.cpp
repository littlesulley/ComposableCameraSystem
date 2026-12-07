// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAssetInternal.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "UObject/UnrealType.h"
namespace ComposableCameraTypeAssetPrivate
{
	/** Import complete values through canonical object slots; raw copies are POD-only. */
	bool CopyParameterIntoByteSlot(const FComposableCameraParameterBlock& Parameters,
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
	void ApplyInitialValueToSlot(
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
#endif
