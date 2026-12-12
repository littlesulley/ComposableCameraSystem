// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "DataAssets/ComposableCameraTypeAssetInternal.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "UObject/UnrealType.h"

namespace
{
	/** Predicate matching BuildRuntimeDataLayoutUncached slot allocation rules so downstream variable passes agree on slot ownership. */
	bool CanAllocateDataBindingVariableSlot(const FComposableCameraInternalVariable& Var)
	{
		return !Var.VariableName.IsNone()
			&& Var.VariableType != EComposableCameraPinType::Delegate
			&& (Var.VariableType != EComposableCameraPinType::Struct || Var.StructType != nullptr)
			&& GetVariableSlotSize(Var.VariableType, Var.StructType) > 0;
	}
}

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

	if (!Compiled->PerFrameVariableResetOps.IsEmpty())
	{
		OutDataBlock.ResetSeedStorage = Compiled->SeedStorageWithVariables;
		OutDataBlock.ResetSeedStructSlots = Compiled->SeedStructSlotsWithVariables;
		OutDataBlock.ResetSeedObjectRefs = Compiled->SeedObjectRefsWithVariables;
		OutDataBlock.ResetSeedActorRefs.Reset();
	}

	ApplyParameterBlockInternal(
		OutDataBlock,
		Parameters,
		/*bInitializeVariables=*/false,
		/*bWarnOnMissingRequired=*/true,
		/*bApplyExposedVariables=*/true);
}

void UComposableCameraTypeAsset::ApplyParameterInputs(
	FComposableCameraRuntimeDataBlock& DataBlock,
	const FComposableCameraParameterBlock& Parameters,
	bool bApplyExposedVariables,
	bool bApplyExposedParameters) const
{
	ApplyParameterBlockInternal(
		DataBlock,
		Parameters,
		/*bInitializeVariables=*/false,
		/*bWarnOnMissingRequired=*/false,
		bApplyExposedVariables,
		bApplyExposedParameters);
}

void UComposableCameraTypeAsset::ApplyParameterBlockInternal(
	FComposableCameraRuntimeDataBlock& DataBlock,
	const FComposableCameraParameterBlock& Parameters,
	bool bInitializeVariables,
	bool bWarnOnMissingRequired,
	bool bApplyExposedVariables,
	bool bApplyExposedParameters) const
{
	using namespace ComposableCameraTypeAssetPrivate;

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
			FInstancedStruct* Dst = DataBlock.TryGetStructSlotMutable(Offset);
			if (!Dst || !Dst->IsValid() || Dst->GetScriptStruct() != Src->GetScriptStruct())
			{
				return false;
			}
			Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), Src->GetMemory());
			return true;
		}

		const int32 Size = GetPinTypeSize(PinType, StructType);
		if (Size <= 0)
		{
			return false;
		}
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
				FInstancedStruct* Dst = DataBlock.TryGetStructSlotMutable(Offset);
				if (!Dst || !Dst->IsValid() || !Src->IsValid() || Dst->GetScriptStruct() != Src->GetScriptStruct())
				{
					UE_LOG(LogComposableCameraSystem, Warning,
						TEXT("ApplyParameterBlock: [%s] struct slot type mismatch while seeding variable '%s' (slot='%s', value='%s'). Skipping seed."),
						*GetName(), *Var.VariableName.ToString(),
						(Dst && Dst->IsValid() && Dst->GetScriptStruct()) ? *Dst->GetScriptStruct()->GetName() : TEXT("invalid"),
						(Src->IsValid() && Src->GetScriptStruct()) ? *Src->GetScriptStruct()->GetName() : TEXT("invalid"));
					return;
				}
				Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), Src->GetMemory());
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
	// First-wins by ParameterName to match BuildRuntimeDataLayoutUncached slot ownership.
	TSet<FName> ClaimedParamNames;
	ClaimedParamNames.Reserve(ExposedParameters.Num());
	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (!bApplyExposedParameters)
		{
			break;
		}
		if (Param.PinType == EComposableCameraPinType::Delegate
			|| (Param.PinType == EComposableCameraPinType::Struct && !Param.StructType))
		{
			continue;
		}
		const int32* Offset = DataBlock.ExposedParameterOffsets.Find(Param.ParameterName);
		if (!Offset)
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedParamNames.Add(Param.ParameterName, &bAlreadyClaimed);
		if (bAlreadyClaimed)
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
	// Always claim first-wins variable names from InternalVariables (even when
	// bInitializeVariables is false) so a colliding ExposedVariable entry can
	// never overwrite or type-confuse an owning InternalVariable slot.
	TSet<FName> ClaimedVarNames;
	ClaimedVarNames.Reserve(InternalVariables.Num() + ExposedVariables.Num());
	for (const FComposableCameraInternalVariable& Var : InternalVariables)
	{
		if (!CanAllocateDataBindingVariableSlot(Var))
		{
			continue;
		}
		const int32* Offset = DataBlock.InternalVariableOffsets.Find(Var.VariableName);
		if (!Offset)
		{
			continue;
		}
		bool bAlreadyClaimed = false;
		ClaimedVarNames.Add(Var.VariableName, &bAlreadyClaimed);
		if (!bAlreadyClaimed && bInitializeVariables)
		{
			SeedFromInitialValue(Var, *Offset);
		}
	}

	// --- Exposed variables ---
	if (bApplyExposedVariables)
	{
		const bool bHasPerFrameResetSeeds =
			!DataBlock.ResetSeedStorage.IsEmpty() || !DataBlock.ResetSeedStructSlots.IsEmpty();

		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			if (!CanAllocateDataBindingVariableSlot(Var))
			{
				continue;
			}
			const int32* Offset = DataBlock.InternalVariableOffsets.Find(Var.VariableName);
			if (!Offset)
			{
				continue;
			}
			bool bAlreadyClaimed = false;
			ClaimedVarNames.Add(Var.VariableName, &bAlreadyClaimed);
			if (bAlreadyClaimed)
			{
				continue;
			}

			const bool bSupplied = CopyParamIntoSlot(
				Var.VariableName, *Offset, Var.VariableType, Var.StructType);
			if (!bSupplied && bInitializeVariables)
			{
				SeedFromInitialValue(Var, *Offset);
			}

			// Mirror caller-supplied initial values for `bResetEveryFrame` exposed variables
			// into per-instance ResetSeed buffers so per-frame reset ops restore the caller's
			// seed in O(1) without calling ApplyParameterInputs on the hot path or clobbering
			// persistent (`bResetEveryFrame == false`) exposed variables.
			if (bSupplied && Var.bResetEveryFrame && bHasPerFrameResetSeeds)
			{
				const int32 SlotOff = *Offset;
				if (DataBlock.IsStructSlotOffset(SlotOff))
				{
					const int32 Idx = DataBlock.GetStructSlotIndex(SlotOff);
					if (DataBlock.StructSlots.IsValidIndex(Idx) && DataBlock.ResetSeedStructSlots.IsValidIndex(Idx))
					{
						const FInstancedStruct& LiveSlot = DataBlock.StructSlots[Idx];
						FInstancedStruct& ResetSlot = DataBlock.ResetSeedStructSlots[Idx];
						if (LiveSlot.IsValid() && ResetSlot.IsValid() && LiveSlot.GetScriptStruct() == ResetSlot.GetScriptStruct())
						{
							ResetSlot.GetScriptStruct()->CopyScriptStruct(ResetSlot.GetMutableMemory(), LiveSlot.GetMemory());
						}
					}
				}
				else if (Var.VariableType == EComposableCameraPinType::Actor)
				{
					DataBlock.ResetSeedActorRefs.Add(SlotOff, DataBlock.ReadValue<AActor*>(SlotOff));
				}
				else if (Var.VariableType == EComposableCameraPinType::Object)
				{
					DataBlock.ResetSeedObjectRefs.Add(SlotOff, DataBlock.ReadValue<UObject*>(SlotOff));
				}
				else
				{
					const int32 ByteSize = GetPinTypeSize(Var.VariableType, Var.StructType);
					if (ByteSize > 0 && SlotOff >= 0
						&& SlotOff + ByteSize <= DataBlock.Storage.Num()
						&& SlotOff + ByteSize <= DataBlock.ResetSeedStorage.Num())
					{
						FMemory::Memcpy(
							DataBlock.ResetSeedStorage.GetData() + SlotOff,
							DataBlock.Storage.GetData() + SlotOff,
							ByteSize);
					}
				}
			}
		}
	}
}

void UComposableCameraTypeAsset::ApplyDelegateBindings(
	TConstArrayView<TObjectPtr<UComposableCameraCameraNodeBase>> InCameraNodes,
	const FComposableCameraParameterBlock& Parameters) const
{
	ApplyDelegateBindingsToEvaluator(
		nullptr,
		InCameraNodes,
		TConstArrayView<TObjectPtr<UComposableCameraComputeNodeBase>>(),
		TConstArrayView<int32>(),
		Parameters,
		/*bWarnOnMissingRequired=*/true);
}

void UComposableCameraTypeAsset::ApplyDelegateBindingsToEvaluator(
	FComposableCameraRuntimeDataBlock* DataBlock,
	TConstArrayView<TObjectPtr<UComposableCameraCameraNodeBase>> InCameraNodes,
	TConstArrayView<TObjectPtr<UComposableCameraComputeNodeBase>> InComputeNodes,
	TConstArrayView<int32> InComputeNodeTemplateIndices,
	const FComposableCameraParameterBlock& Parameters,
	bool bWarnOnMissingRequired) const
{
	if (DataBlock)
	{
		DataBlock->DelegateBindings.Reset();
	}

	const int32 CameraNodeCount = NodeTemplates.Num();

	for (const FComposableCameraExposedParameter& Param : ExposedParameters)
	{
		if (Param.PinType != EComposableCameraPinType::Delegate)
		{
			continue;
		}

		const FScriptDelegate* SourceDelegate = Parameters.DelegateValues.Find(Param.ParameterName);
		if (!SourceDelegate)
		{
			if (Param.bRequired && bWarnOnMissingRequired)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Required delegate parameter '%s' was not provided by the caller."),
					*Param.ParameterName.ToString());
			}
			continue;
		}

		const UComposableCameraCameraNodeBase* TemplateForValidation = nullptr;
		UComposableCameraCameraNodeBase* MutableRuntimeNode = nullptr;

		if (Param.TargetNodeIndex >= 0 && Param.TargetNodeIndex < CameraNodeCount)
		{
			TemplateForValidation = NodeTemplates[Param.TargetNodeIndex].Get();
			if (InCameraNodes.IsValidIndex(Param.TargetNodeIndex))
			{
				MutableRuntimeNode = InCameraNodes[Param.TargetNodeIndex].Get();
			}
		}
		else if (Param.TargetNodeIndex >= CameraNodeCount)
		{
			const int32 ComputeTemplateIdx = Param.TargetNodeIndex - CameraNodeCount;
			if (ComputeNodeTemplates.IsValidIndex(ComputeTemplateIdx))
			{
				TemplateForValidation = ComputeNodeTemplates[ComputeTemplateIdx].Get();
			}
			for (int32 RuntimeComputeIdx = 0; RuntimeComputeIdx < InComputeNodes.Num(); ++RuntimeComputeIdx)
			{
				const int32 MappedTemplateIdx = InComputeNodeTemplateIndices.IsValidIndex(RuntimeComputeIdx)
					? InComputeNodeTemplateIndices[RuntimeComputeIdx]
					: RuntimeComputeIdx;
				if (MappedTemplateIdx == ComputeTemplateIdx)
				{
					MutableRuntimeNode = InComputeNodes[RuntimeComputeIdx].Get();
					break;
				}
			}
		}

		const UComposableCameraCameraNodeBase* ClassSource = MutableRuntimeNode
			? MutableRuntimeNode
			: TemplateForValidation;
		if (!ClassSource)
		{
			continue;
		}

		FProperty* Prop = ClassSource->GetClass()->FindPropertyByName(Param.TargetPinName);
		FDelegateProperty* DelegateProp = CastField<FDelegateProperty>(Prop);
		const UFunction* ExpectedSignature = DelegateProp
			? DelegateProp->SignatureFunction.Get()
			: Param.SignatureFunction.Get();
		if (!DelegateProp && !ExpectedSignature)
		{
			TArray<FComposableCameraNodePinDeclaration> AllPins;
			ClassSource->GatherAllPinDeclarations(AllPins);
			for (const FComposableCameraNodePinDeclaration& Pin : AllPins)
			{
				if (Pin.Direction == EComposableCameraPinDirection::Input
					&& Pin.PinName == Param.TargetPinName
					&& Pin.PinType == EComposableCameraPinType::Delegate)
				{
					ExpectedSignature = Pin.SignatureFunction.Get();
					break;
				}
			}
		}
		if (!DelegateProp && !ExpectedSignature)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ApplyDelegateBindings: Could not find FDelegateProperty or dynamic Delegate SignatureFunction '%s' on node class '%s'."),
				*Param.TargetPinName.ToString(),
				*ClassSource->GetClass()->GetName());
			continue;
		}

		auto IsDelegateSignatureCompatible = [&]() -> bool
		{
			const UObject* BoundObj = SourceDelegate->GetUObject();
			if (!BoundObj)
			{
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
			if (!ExpectedSignature)
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Target delegate '%s' on node class '%s' has no SignatureFunction. Leaving target unbound."),
					*Param.TargetPinName.ToString(),
					*ClassSource->GetClass()->GetName());
				return false;
			}
			if (!SourceFunc->IsSignatureCompatibleWith(ExpectedSignature))
			{
				UE_LOG(LogComposableCameraSystem, Warning,
					TEXT("ApplyDelegateBindings: Source delegate '%s' (bound to '%s::%s') signature does not match target delegate '%s' on node class '%s' (expected '%s'). Leaving target unbound to prevent ProcessEvent parameter-frame mismatch."),
					*Param.ParameterName.ToString(),
					*BoundObj->GetClass()->GetName(),
					*SourceDelegate->GetFunctionName().ToString(),
					*Param.TargetPinName.ToString(),
					*ClassSource->GetClass()->GetName(),
					*ExpectedSignature->GetName());
				return false;
			}
			return true;
		};

		if (IsDelegateSignatureCompatible())
		{
			if (DataBlock)
			{
				DataBlock->DelegateBindings.Add(
					FComposableCameraPinKey{ Param.TargetNodeIndex, Param.TargetPinName },
					*SourceDelegate);
			}
			if (MutableRuntimeNode && DelegateProp)
			{
				if (FScriptDelegate* DestDelegate = DelegateProp->GetPropertyValuePtr_InContainer(MutableRuntimeNode))
				{
					*DestDelegate = *SourceDelegate;
				}
			}
		}
		else if (MutableRuntimeNode && DelegateProp)
		{
			if (FScriptDelegate* DestDelegate = DelegateProp->GetPropertyValuePtr_InContainer(MutableRuntimeNode))
			{
				DestDelegate->Unbind();
			}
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

	auto FindCanonicalSlotOwnerVar = [&](FName Name) -> const FComposableCameraInternalVariable*
	{
		for (const FComposableCameraInternalVariable& V : InternalVariables)
		{
			if (V.VariableName == Name && CanAllocateDataBindingVariableSlot(V))
			{
				return &V;
			}
		}
		for (const FComposableCameraInternalVariable& V : ExposedVariables)
		{
			if (V.VariableName == Name && CanAllocateDataBindingVariableSlot(V))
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
			continue;
		}
		if (!SlotOwnerVar || ResolvedName.IsNone())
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
