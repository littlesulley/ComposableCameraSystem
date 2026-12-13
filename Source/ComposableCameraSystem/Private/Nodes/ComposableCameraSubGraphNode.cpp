// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraSubGraphNode.h"

#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraNodeEvaluator.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraRuntimeDataBlock.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringBuilder.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "UObject/LinkerLoad.h"

#define LOCTEXT_NAMESPACE "ComposableCameraSubGraphNode"

namespace
{
	void EnsureSubGraphAssetPreloadedIfNeeded(UComposableCameraTypeAsset* Asset)
	{
		if (!Asset)
		{
			return;
		}
		if (IsInGameThread() || Asset->IsPostLoadThreadSafe())
		{
			thread_local TSet<const UComposableCameraTypeAsset*> ActivePreloadAssets;
			if (ActivePreloadAssets.Contains(Asset))
			{
				return;
			}
			ActivePreloadAssets.Add(Asset);
			ON_SCOPE_EXIT
			{
				ActivePreloadAssets.Remove(Asset);
			};

			if (Asset->HasAnyFlags(RF_NeedLoad))
			{
				if (FLinkerLoad* Linker = Asset->GetLinker())
				{
					Linker->Preload(Asset);
				}
			}
			if (!Asset->HasAnyFlags(RF_NeedLoad))
			{
				Asset->ConditionalPostLoad();
			}
		}
	}

	FString SynthesizeFallbackDefaultString(
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType)
	{
		switch (PinType)
		{
		case EComposableCameraPinType::Bool:
			return TEXT("false");
		case EComposableCameraPinType::Int32:
		case EComposableCameraPinType::Float:
		case EComposableCameraPinType::Double:
			return TEXT("0");
		case EComposableCameraPinType::Name:
			return TEXT("None");
		case EComposableCameraPinType::Vector2D:
			return FVector2D::ZeroVector.ToString();
		case EComposableCameraPinType::Vector3D:
			return FVector::ZeroVector.ToString();
		case EComposableCameraPinType::Vector4:
			return FVector4(0.0, 0.0, 0.0, 0.0).ToString();
		case EComposableCameraPinType::Rotator:
			return FRotator::ZeroRotator.ToString();
		case EComposableCameraPinType::Transform:
			return FTransform::Identity.ToString();
		case EComposableCameraPinType::Enum:
			return (EnumType && EnumType->NumEnums() > 0)
				? EnumType->GetNameStringByIndex(0)
				: TEXT("0");
		case EComposableCameraPinType::Struct:
			return StructType ? TEXT("()") : FString();
		default:
			return FString();
		}
	}

	bool IsVariableWrittenBySubGraph(const UComposableCameraTypeAsset& Asset, FName VariableName, const FGuid& VariableGuid)
	{
		if (VariableName.IsNone() && !VariableGuid.IsValid())
		{
			return false;
		}
		auto ChainWritesVar = [&](const TArray<FComposableCameraExecEntry>& Chain) -> bool
		{
			for (const FComposableCameraExecEntry& Entry : Chain)
			{
				if (Entry.EntryType != EComposableCameraExecEntryType::SetVariable)
				{
					continue;
				}
				if ((!VariableName.IsNone() && Entry.VariableName == VariableName)
					|| (VariableGuid.IsValid() && Entry.VariableGuid == VariableGuid))
				{
					return true;
				}
			}
			return false;
		};
		return ChainWritesVar(Asset.FullExecChain) || ChainWritesVar(Asset.ComputeFullExecChain);
	}

	bool ValidateHierarchyRecursive(
		const UComposableCameraTypeAsset* Current,
		TArray<const UComposableCameraTypeAsset*, TInlineAllocator<16>>& Spine,
		FText& OutErrorMessage)
	{
		if (!Current)
		{
			return true;
		}
		if (Spine.Contains(Current))
		{
			FString ChainStr;
			for (const UComposableCameraTypeAsset* Ancestor : Spine)
			{
				if (!ChainStr.IsEmpty())
				{
					ChainStr += TEXT(" -> ");
				}
				ChainStr += Ancestor ? Ancestor->GetName() : TEXT("<null>");
			}
			ChainStr += TEXT(" -> ") + Current->GetName();
			OutErrorMessage = FText::Format(
				LOCTEXT("SubGraphCycleError", "Circular Sub-Graph reference detected: {0}."),
				FText::FromString(ChainStr));
			return false;
		}
		if (Spine.Num() > UComposableCameraSubGraphNode::MaxNestingDepth)
		{
			OutErrorMessage = FText::Format(
				LOCTEXT("SubGraphDepthError", "Sub-Graph nesting depth exceeds maximum limit ({0})."),
				FText::AsNumber(UComposableCameraSubGraphNode::MaxNestingDepth));
			return false;
		}

		Spine.Add(Current);
		for (const UComposableCameraCameraNodeBase* ChildNode : Current->NodeTemplates)
		{
			if (const UComposableCameraSubGraphNode* ChildSub = Cast<UComposableCameraSubGraphNode>(ChildNode))
			{
				for (int32 Branch = 0; Branch < ChildSub->GetBranchCount(); ++Branch)
				{
					if (!ValidateHierarchyRecursive(ChildSub->GetBranchAsset(Branch), Spine, OutErrorMessage))
					{
						Spine.Pop(EAllowShrinking::No);
						return false;
					}
				}
			}
			else if (const UComposableCameraMixingCameraNode* ChildMix = Cast<UComposableCameraMixingCameraNode>(ChildNode))
			{
				for (const FComposableCameraMixingCameraNodeCameraDefinition& Def : ChildMix->Cameras)
				{
					if (Def.CameraTypeAsset)
					{
						if (!ValidateHierarchyRecursive(Def.CameraTypeAsset.Get(), Spine, OutErrorMessage))
						{
							Spine.Pop(EAllowShrinking::No);
							return false;
						}
					}
				}
			}
		}
		Spine.Pop(EAllowShrinking::No);
		return true;
	}

	struct FSubGraphSlotTransferOp
	{
		int32 SourceOffset = INDEX_NONE;
		int32 DestOffset = INDEX_NONE;
		bool bSyncResetSeed = false;
	};

	// Each child owns its evaluator, transfer plan and pending structure refreshes.
	class FSubGraphBranch
	{
		const TComposableCameraNodeEvaluator<UComposableCameraSubGraphNode>* Owner = nullptr;
		int32 BranchIndex = 0;

		FName ParentPinName(FName ChildName) const
		{
			return Owner->GetNodeTemplate()->GetProjectedPinName(BranchIndex, ChildName);
		}

		FComposableCameraEvaluator ChildEvaluator;
		/** Static-source (DefaultValueOverride / ExposedInputPin) ops for persistent (!bResetEveryFrame) ExposedVariables: seeded once on init/reset. */
		TArray<FSubGraphSlotTransferOp, TInlineAllocator<16>> InitInputTransferOps;
		/** Per-tick ops: ExposedParameters, bResetEveryFrame ExposedVariables (with ResetSeed sync), and dynamically driven persistent ExposedVariables. */
		TArray<FSubGraphSlotTransferOp, TInlineAllocator<16>> InputTransferOps;
		TArray<FSubGraphSlotTransferOp, TInlineAllocator<8>> OutputTransferOps;
		bool bChildValid = false;
#if WITH_EDITOR
		bool bNeedsParentInitReseedAfterStructChange = false;
		/** Child PostChange notifications deferred while the parent still has other pending UDS refreshes. */
		TArray<TWeakObjectPtr<const UScriptStruct>, TInlineAllocator<2>> DeferredChildPostChangeStructs;
		bool bDeferredWildcardChildPostChange = false;
		void ClearDeferredChildPostChanges()
		{
			DeferredChildPostChangeStructs.Reset();
			bDeferredWildcardChildPostChange = false;
		}
#endif

		bool TryCopyParentSlotIntoInitialBlock(
			FName DestParamName,
			EComposableCameraPinType ExpectedPinType,
			UScriptStruct* ExpectedStructType,
			FComposableCameraParameterBlock& OutBlock) const
		{
			const FComposableCameraRuntimeDataBlock* ParentDB = Owner->GetDataBlock();
			const int32 MyNodeIdx = Owner->GetRuntimeNodeIndex();
			if (!ParentDB || MyNodeIdx < 0 || DestParamName.IsNone())
			{
				return false;
			}

			if (ExpectedPinType == EComposableCameraPinType::Delegate)
			{
				if (const FScriptDelegate* BoundDel = ParentDB->DelegateBindings.Find(FComposableCameraPinKey{ MyNodeIdx, ParentPinName(DestParamName) }))
				{
					OutBlock.DelegateValues.Add(DestParamName, *BoundDel);
					return true;
				}
				return false;
			}

			int32 ParentOffset = INDEX_NONE;
			if (!ParentDB->ResolveEffectiveInputPinOffset(MyNodeIdx, ParentPinName(DestParamName), ParentOffset) || ParentOffset < 0)
			{
				return false;
			}

			const auto* SrcShape = ParentDB->SlotShapes.Find(ParentOffset);
			if (!SrcShape || SrcShape->PinType != ExpectedPinType)
			{
				return false;
			}

			if (ParentDB->IsStructSlotOffset(ParentOffset))
			{
				if (!ExpectedStructType || SrcShape->StructType != ExpectedStructType)
				{
					return false;
				}
				if (const FInstancedStruct* SrcStruct = ParentDB->TryGetStructSlot(ParentOffset, ExpectedStructType))
				{
					OutBlock.SetStruct(DestParamName, ExpectedStructType, SrcStruct->GetMemory());
					return true;
				}
				return false;
			}

			if (ExpectedPinType == EComposableCameraPinType::Actor)
			{
				OutBlock.SetActor(DestParamName, ParentDB->ReadValue<AActor*>(ParentOffset));
				return true;
			}
			if (ExpectedPinType == EComposableCameraPinType::Object)
			{
				OutBlock.SetObject(DestParamName, ParentDB->ReadValue<UObject*>(ParentOffset));
				return true;
			}

			if (ExpectedPinType == EComposableCameraPinType::Struct
				&& (!ExpectedStructType
					|| SrcShape->StructType != ExpectedStructType
					|| !IsBytewiseSafeStruct(ExpectedStructType)
					|| SrcShape->Size != ExpectedStructType->GetStructureSize()))
			{
				return false;
			}
			if (SrcShape->Size <= 0 || ParentOffset + SrcShape->Size > ParentDB->Storage.Num())
			{
				return false;
			}

			FComposableCameraParameterValue Entry;
			Entry.PinType = ExpectedPinType;
			Entry.StructType = (ExpectedPinType == EComposableCameraPinType::Struct) ? ExpectedStructType : nullptr;
			Entry.Data.SetNumUninitialized(SrcShape->Size);
			FMemory::Memcpy(Entry.Data.GetData(), ParentDB->Storage.GetData() + ParentOffset, SrcShape->Size);
			OutBlock.StoreValue(DestParamName, MoveTemp(Entry));
			return true;
		}

		void BuildInitialParameterBlockFromUnwiredDefaults(
			const UComposableCameraTypeAsset& ChildAsset,
			FComposableCameraParameterBlock& OutBlock) const
		{
			// Seed defaults first, then overlay any parent-supplied slot values (including Actor / Object /
			// Struct / Delegate) so ChildAsset::InstantiateCompiledDataBlock neither warns spuriously on
			// required parameters already wired/exposed in the parent nor misses bResetEveryFrame seeds.
			for (const FComposableCameraExposedParameter& Param : ChildAsset.ExposedParameters)
			{
				if (Param.ParameterName.IsNone())
				{
					continue;
				}
				if (Param.PinType != EComposableCameraPinType::Delegate
					&& Param.PinType != EComposableCameraPinType::Actor)
				{
					const FString DefaultStr = ChildAsset.GetExposedParameterDefaultValue(Param);
					if (!DefaultStr.IsEmpty())
					{
						FComposableCameraParameterBlock::ApplyStringValue(
							OutBlock, Param.ParameterName, Param.PinType, Param.StructType, Param.EnumType, DefaultStr);
					}
				}
				TryCopyParentSlotIntoInitialBlock(Param.ParameterName, Param.PinType, Param.StructType, OutBlock);
			}
			for (const FComposableCameraInternalVariable& Var : ChildAsset.ExposedVariables)
			{
				if (!Var.VariableName.IsNone())
				{
					Var.CopyInitialValueIntoBlock(OutBlock);
					TryCopyParentSlotIntoInitialBlock(Var.VariableName, Var.VariableType, Var.StructType, OutBlock);
				}
			}
		}

		void RebuildTransferOps()
		{
			InitInputTransferOps.Reset();
			InputTransferOps.Reset();
			OutputTransferOps.Reset();

			if (!bChildValid)
			{
				return;
			}

			const UComposableCameraSubGraphNode* T = Owner->GetNodeTemplate();
			const UComposableCameraTypeAsset* ChildAsset = T ? T->GetBranchAsset(BranchIndex) : nullptr;
			const FComposableCameraRuntimeDataBlock* ParentDB = Owner->GetDataBlock();
			FComposableCameraRuntimeDataBlock* ChildDB = ChildEvaluator.OwnedRuntimeDataBlock.Get();
			const int32 MyNodeIdx = Owner->GetRuntimeNodeIndex();
			if (!ChildAsset || !ParentDB || !ChildDB || MyNodeIdx < 0)
			{
				return;
			}

			// 1. Input ExposedParameters -> ChildDB::ExposedParameterOffsets
			for (const FComposableCameraExposedParameter& Param : ChildAsset->ExposedParameters)
			{
				if (Param.ParameterName.IsNone())
				{
					continue;
				}
				if (Param.PinType == EComposableCameraPinType::Delegate)
				{
					// Delegates are forwarded via BuildInitialParameterBlockFromUnwiredDefaults into
					// ChildEvaluator's ParameterBlock and validated by ChildAsset::ApplyDelegateBindingsToEvaluator.
					continue;
				}

				int32 ParentOffset = INDEX_NONE;
				if (!ParentDB->ResolveEffectiveInputPinOffset(MyNodeIdx, ParentPinName(Param.ParameterName), ParentOffset) || ParentOffset < 0)
				{
					continue;
				}
				const int32* ChildOffset = ChildDB->ExposedParameterOffsets.Find(Param.ParameterName);
				if (!ChildOffset || *ChildOffset < 0)
				{
					continue;
				}

				const auto* SrcShape = ParentDB->SlotShapes.Find(ParentOffset);
				const auto* DstShape = ChildDB->SlotShapes.Find(*ChildOffset);
				if (SrcShape && DstShape
					&& SrcShape->PinType == DstShape->PinType
					&& SrcShape->Size == DstShape->Size
					&& SrcShape->StructType == DstShape->StructType)
				{
					InputTransferOps.Add({ ParentOffset, *ChildOffset, /*bSyncResetSeed=*/false });
				}
			}

			// 2. Input & Output ExposedVariables -> ChildDB::InternalVariableOffsets
			for (const FComposableCameraInternalVariable& Var : ChildAsset->ExposedVariables)
			{
				if (Var.VariableName.IsNone())
				{
					continue;
				}
				const int32* ChildVarOffset = ChildDB->InternalVariableOffsets.Find(Var.VariableName);
				if (!ChildVarOffset || *ChildVarOffset < 0)
				{
					continue;
				}
				const auto* ChildShape = ChildDB->SlotShapes.Find(*ChildVarOffset);
				if (!ChildShape)
				{
					continue;
				}

				const FComposableCameraPinKey PinKey{ MyNodeIdx, ParentPinName(Var.VariableName) };
				int32 ParentInOffset = INDEX_NONE;
				bool bDynamicSource = false;
#if WITH_EDITOR
				if (const int32* LiveEditOff = ParentDB->LiveEditOverrideOffsets.Find(PinKey))
				{
					ParentInOffset = *LiveEditOff;
					bDynamicSource = true;
				}
				else
#endif
				if (const int32* ModifierOff = ParentDB->ModifierOverrideOffsets.Find(PinKey))
				{
					ParentInOffset = *ModifierOff;
					bDynamicSource = true;
				}
				else if (const int32* WiredOff = ParentDB->InputPinSourceOffsets.Find(PinKey))
				{
					ParentInOffset = *WiredOff;
					bDynamicSource = true;
				}
				else if (const int32* ExposedOff = ParentDB->ExposedInputPinOffsets.Find(PinKey))
				{
					ParentInOffset = *ExposedOff;
					bDynamicSource = false;
				}
				else if (const int32* DefaultOff = ParentDB->DefaultValueOffsets.Find(PinKey))
				{
					ParentInOffset = *DefaultOff;
					bDynamicSource = false;
				}

				if (ParentInOffset >= 0)
				{
					if (const auto* ParentInShape = ParentDB->SlotShapes.Find(ParentInOffset))
					{
						if (ParentInShape->PinType == ChildShape->PinType
							&& ParentInShape->Size == ChildShape->Size
							&& ParentInShape->StructType == ChildShape->StructType)
						{
							if (Var.bResetEveryFrame)
							{
								// Pre-reserve ResetSeed ref-map slots off the hot path so per-tick sync never allocates.
								if (ChildShape->PinType == EComposableCameraPinType::Actor)
								{
									ChildDB->ResetSeedActorRefs.FindOrAdd(*ChildVarOffset);
								}
								else if (ChildShape->PinType == EComposableCameraPinType::Object)
								{
									ChildDB->ResetSeedObjectRefs.FindOrAdd(*ChildVarOffset);
								}
								InputTransferOps.Add({ ParentInOffset, *ChildVarOffset, /*bSyncResetSeed=*/true });
							}
							else if (bDynamicSource)
							{
								InputTransferOps.Add({ ParentInOffset, *ChildVarOffset, /*bSyncResetSeed=*/false });
							}
							else
							{
								// Persistent (!bResetEveryFrame) variable driven by static DefaultValue / ExposedInput:
								// seed once at init/reset so Compute and per-frame SetVariable mutations survive ticks.
								InitInputTransferOps.Add({ ParentInOffset, *ChildVarOffset, /*bSyncResetSeed=*/false });
							}
						}
					}
				}

				if (const int32* ParentOutOffset = ParentDB->OutputPinOffsets.Find(PinKey))
				{
					if (*ParentOutOffset >= 0)
					{
						if (const auto* ParentOutShape = ParentDB->SlotShapes.Find(*ParentOutOffset))
						{
							if (ParentOutShape->PinType == ChildShape->PinType
								&& ParentOutShape->Size == ChildShape->Size
								&& ParentOutShape->StructType == ChildShape->StructType)
							{
								OutputTransferOps.Add({ *ChildVarOffset, *ParentOutOffset, /*bSyncResetSeed=*/false });
							}
						}
					}
				}
			}
		}

		void ApplyTransferOpList(TConstArrayView<FSubGraphSlotTransferOp> Ops)
		{
			const FComposableCameraRuntimeDataBlock* ParentDB = Owner->GetDataBlock();
			FComposableCameraRuntimeDataBlock* ChildDB = ChildEvaluator.OwnedRuntimeDataBlock.Get();
			if (!ParentDB || !ChildDB)
			{
				return;
			}
			for (const FSubGraphSlotTransferOp& Op : Ops)
			{
				if (Op.bSyncResetSeed)
				{
					ChildDB->CopySlotFromIncludingResetSeed(*ParentDB, Op.SourceOffset, Op.DestOffset);
				}
				else
				{
					ChildDB->CopySlotFrom(*ParentDB, Op.SourceOffset, Op.DestOffset);
				}
			}
		}

		void PushInitialInputsToChild()
		{
			ApplyTransferOpList(InitInputTransferOps);
			ApplyTransferOpList(InputTransferOps);
		}

		void PushInputsToChild()
		{
			ApplyTransferOpList(InputTransferOps);
		}

		void PullOutputsFromChild()
		{
			FComposableCameraRuntimeDataBlock* ParentDB = Owner->GetDataBlock();
			const FComposableCameraRuntimeDataBlock* ChildDB = ChildEvaluator.OwnedRuntimeDataBlock.Get();
			if (!ParentDB || !ChildDB)
			{
				return;
			}
			for (const FSubGraphSlotTransferOp& Op : OutputTransferOps)
			{
				ParentDB->CopySlotFrom(*ChildDB, Op.SourceOffset, Op.DestOffset);
			}
		}

		void SyncExternalEvaluatorContext()
		{
			if (const FComposableCameraEvaluator* ParentEval = Owner->GetOwningEvaluator())
			{
				ChildEvaluator.LensViewConfig = ParentEval->LensViewConfig;
				ChildEvaluator.ExternalAmplitudeScale = ParentEval->ExternalAmplitudeScale;
				ChildEvaluator.bHasExternalPlaySpaceOverride = ParentEval->bHasExternalPlaySpaceOverride;
				ChildEvaluator.ExternalPlaySpaceRotation = ParentEval->ExternalPlaySpaceRotation;
			}
		}

		void PropagateChildEvaluatorResultsToParent()
		{
			if (FComposableCameraEvaluator* ParentEval = Owner->GetOwningEvaluator())
			{
				ParentEval->LensViewConfig = ChildEvaluator.LensViewConfig;
				if (ChildEvaluator.bLastTickFramingFailed)
				{
					ParentEval->bLastTickFramingFailed = true;
				}
			}
		}

	public:
		void Attach(const TComposableCameraNodeEvaluator<UComposableCameraSubGraphNode>& InOwner, int32 Index)
		{
			Owner = &InOwner;
			BranchIndex = Index;
		}

		void OnBindPins()
		{
			if (bChildValid)
			{
				RebuildTransferOps();
			}
		}

		void OnInitialize()
		{
			OnEvaluationStopped();
			if (Owner->IsTornDown()) return;
			ChildEvaluator.TeardownNodes();
			if (Owner->IsTornDown()) return;
			InitInputTransferOps.Reset();
			InputTransferOps.Reset();
			OutputTransferOps.Reset();
			bChildValid = false;
#if WITH_EDITOR
			bNeedsParentInitReseedAfterStructChange = false;
			ClearDeferredChildPostChanges();
#endif

			const UComposableCameraSubGraphNode* T = Owner->GetNodeTemplate();
			UComposableCameraTypeAsset* ChildAsset = T ? T->GetBranchAsset(BranchIndex) : nullptr;
			if (!ChildAsset)
			{
				return;
			}

			const UComposableCameraTypeAsset* ParentOwnerAsset = Owner->GetOwningEvaluator()
				? Owner->GetOwningEvaluator()->SourceTypeAsset.Get()
				: T->GetTypedOuter<UComposableCameraTypeAsset>();

			FText HierarchyError;
			if (!UComposableCameraSubGraphNode::ValidateSubGraphHierarchy(ParentOwnerAsset, ChildAsset, HierarchyError))
			{
				UE_LOG(LogComposableCameraSystem, Error, TEXT("SubGraphNode::OnInitialize aborted: %s"), *HierarchyError.ToString());
				return;
			}

			FComposableCameraParameterBlock InitialBlock;
			BuildInitialParameterBlockFromUnwiredDefaults(*ChildAsset, InitialBlock);

			UObject* ContextOwner = const_cast<UObject*>(Owner->GetEvaluationContextOwner());
			ChildEvaluator.BindContext(Owner->GetOwningPlayerCameraManager(), ContextOwner);
			SyncExternalEvaluatorContext();
			ChildEvaluator.BuildFromTypeAsset(
				ChildAsset,
				InitialBlock,
				[this](FComposableCameraEvaluator&)
				{
					bChildValid = true;
					RebuildTransferOps();
					PushInitialInputsToChild();
				});
			if (Owner->IsTornDown() || !bChildValid) return;
			ChildEvaluator.BeginPlayEvaluator();
			if (!Owner->IsTornDown() && bChildValid) PullOutputsFromChild();
		}

		void OnReset()
		{
#if WITH_EDITOR
			bNeedsParentInitReseedAfterStructChange = false;
			ClearDeferredChildPostChanges();
#endif
			if (!bChildValid)
			{
				OnInitialize();
				return;
			}
			const UComposableCameraSubGraphNode* T = Owner->GetNodeTemplate();
			const UComposableCameraTypeAsset* ChildAsset = T ? T->GetBranchAsset(BranchIndex) : nullptr;
			if (!ChildAsset)
			{
				OnTeardown();
				return;
			}

			FComposableCameraParameterBlock FreshBlock;
			BuildInitialParameterBlockFromUnwiredDefaults(*ChildAsset, FreshBlock);
			ChildEvaluator.SourceParameterBlock = FreshBlock;

			SyncExternalEvaluatorContext();
			ChildEvaluator.ResetState(
				FTransform::Identity,
				&FreshBlock,
				[this](FComposableCameraEvaluator&)
				{
					RebuildTransferOps();
					PushInitialInputsToChild();
				});
			if (Owner->IsTornDown() || !bChildValid) return;
			ChildEvaluator.BeginPlayEvaluator();
			if (!Owner->IsTornDown() && bChildValid) PullOutputsFromChild();
		}

		void OnTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose)
		{
			if (!bChildValid)
			{
				OutPose = CurrentPose;
				return;
			}

			SyncExternalEvaluatorContext();
			PushInputsToChild();
			ChildEvaluator.InvalidateTickCache();
			ChildEvaluator.bLastTickFramingFailed = false;
			const FComposableCameraPose& Result = ChildEvaluator.TickWithInputPose(DeltaTime, CurrentPose);
			if (Owner->IsTornDown() || !bChildValid) return;
			OutPose = Result;
			PropagateChildEvaluatorResultsToParent();
			PullOutputsFromChild();
		}

		void OnEvaluationStopped()
		{
			if (bChildValid && ChildEvaluator.IsEvaluationActive())
			{
				ChildEvaluator.StopEvaluation();
			}
		}

		void OnTeardown()
		{
			OnEvaluationStopped();
			ChildEvaluator.TeardownNodes();
			InitInputTransferOps.Reset();
			InputTransferOps.Reset();
			OutputTransferOps.Reset();
			bChildValid = false;
#if WITH_EDITOR
			bNeedsParentInitReseedAfterStructChange = false;
			ClearDeferredChildPostChanges();
#endif
		}

		void OnAddReferencedObjects(FReferenceCollector& Collector)
		{
			ChildEvaluator.AddReferencedObjects(Collector);
		}

#if WITH_EDITOR
		bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct)
		{
			if (bChildValid)
			{
				const bool bAffected = ChildEvaluator.HandleUserDefinedStructPreChange(ChangedStruct);
				// Only re-seed the child's static parent inputs when the child ITSELF must rebuild
				// its data block. A purely descendant-affected child keeps its live persistent
				// variables; pushing init inputs would clobber them.
				if (bAffected && ChildEvaluator.bNeedsCompiledLayoutRefreshAfterStructChange)
				{
					bNeedsParentInitReseedAfterStructChange = true;
				}
				return bAffected;
			}
			return false;
		}

		void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct)
		{
			if (!bChildValid)
			{
				return;
			}

			const FComposableCameraEvaluator* ParentEval = Owner->GetOwningEvaluator();
			const bool bParentReady = !ParentEval || !ParentEval->bNeedsCompiledLayoutRefreshAfterStructChange;

			if (bNeedsParentInitReseedAfterStructChange && !bParentReady)
			{
				// The parent is still waiting on another struct: its data block (our init-input
				// source) is stale. Defer the child's rebuild so it (and its own SubGraph
				// children) never instantiate from authored defaults instead of parent overrides.
				if (ChangedStruct == nullptr)
				{
					bDeferredWildcardChildPostChange = true;
				}
				else
				{
					DeferredChildPostChangeStructs.AddUnique(TWeakObjectPtr<const UScriptStruct>(ChangedStruct));
				}
				return;
			}

			if (bNeedsParentInitReseedAfterStructChange)
			{
				const UComposableCameraSubGraphNode* T = Owner->GetNodeTemplate();
				if (const UComposableCameraTypeAsset* ChildAsset = T ? T->GetBranchAsset(BranchIndex) : nullptr)
				{
					FComposableCameraParameterBlock RefreshedBlock;
					BuildInitialParameterBlockFromUnwiredDefaults(*ChildAsset, RefreshedBlock);
					ChildEvaluator.SourceParameterBlock = MoveTemp(RefreshedBlock);
				}
			}

			// Replay deferred notifications top-down now that the parent is ready.
			if (bDeferredWildcardChildPostChange)
			{
				ClearDeferredChildPostChanges();
				ChildEvaluator.HandleUserDefinedStructPostChange(nullptr);
			}
			else if (!DeferredChildPostChangeStructs.IsEmpty())
			{
				const TArray<TWeakObjectPtr<const UScriptStruct>, TInlineAllocator<2>> Deferred = MoveTemp(DeferredChildPostChangeStructs);
				ClearDeferredChildPostChanges();
				for (const TWeakObjectPtr<const UScriptStruct>& DeferredStruct : Deferred)
				{
					if (const UScriptStruct* Struct = DeferredStruct.Get(); Struct && Struct != ChangedStruct)
					{
						ChildEvaluator.HandleUserDefinedStructPostChange(Struct);
					}
				}
			}
			ChildEvaluator.HandleUserDefinedStructPostChange(ChangedStruct);
			RebuildTransferOps();

			if (bNeedsParentInitReseedAfterStructChange
				&& bParentReady
				&& !ChildEvaluator.bNeedsCompiledLayoutRefreshAfterStructChange)
			{
				bNeedsParentInitReseedAfterStructChange = false;
				PushInitialInputsToChild();
				PullOutputsFromChild();
			}
		}

		void OnLiveEditRefresh(FName PropertyName)
		{
			const FName AssetProperty = BranchIndex == 0
				? GET_MEMBER_NAME_CHECKED(UComposableCameraSubGraphNode, SubGraphAsset)
				: GET_MEMBER_NAME_CHECKED(UComposableCameraConditionalSubGraphNode, FalseSubGraphAsset);
			if (PropertyName == AssetProperty)
			{
				OnInitialize();
			}
			else
			{
				RebuildTransferOps();
			}
		}
#endif

#if !UE_BUILD_SHIPPING
		void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
		{
			if (bChildValid)
			{
				ChildEvaluator.DrawDebug(Draw, /*bDrawFrustum=*/false);
			}
		}
#endif
	};

	// A plain Sub-Graph keeps exactly one child. Conditional branches are prebuilt
	// in the parent arena and never allocate or rebuild a child when switching.
	template<int32 BranchCount>
	class TSubGraphNodeEvaluator final : public TComposableCameraNodeEvaluator<UComposableCameraSubGraphNode>
	{
		FSubGraphBranch Branches[BranchCount];
		TComposableCameraNodeInput<bool> Condition;
		int32 ActiveBranch = INDEX_NONE;

	public:
		TSubGraphNodeEvaluator()
		{
			SetEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects);
			for (int32 Index = 0; Index < BranchCount; ++Index)
			{
				Branches[Index].Attach(*this, Index);
			}
		}

	protected:
		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			if constexpr (BranchCount == 2)
			{
				const auto* Node = CastChecked<UComposableCameraConditionalSubGraphNode>(GetNodeTemplate());
				Binder.BindInput(TEXT("bCondition"), Condition, Node->bCondition);
			}
			for (FSubGraphBranch& Branch : Branches) Branch.OnBindPins();
		}

		virtual void OnInitialize() override
		{
			ActiveBranch = INDEX_NONE;
			for (FSubGraphBranch& Branch : Branches)
			{
				Branch.OnInitialize();
				if (IsTornDown()) return;
			}
		}

		virtual void OnReset() override
		{
			ActiveBranch = INDEX_NONE;
			for (FSubGraphBranch& Branch : Branches)
			{
				Branch.OnReset();
				if (IsTornDown()) return;
			}
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose& CurrentPose, FComposableCameraPose& OutPose) override
		{
			int32 Next = 0;
			if constexpr (BranchCount == 2)
			{
				Next = Condition.Get(GetDataBlock()) ? 0 : 1;
			}
			if (ActiveBranch != INDEX_NONE && ActiveBranch != Next)
			{
				OnEvaluationStopped();
				if (IsTornDown()) return;
			}
			ActiveBranch = Next;
			Branches[Next].OnTick(DeltaTime, CurrentPose, OutPose);
		}

		virtual void OnEvaluationStopped() override
		{
			if (ActiveBranch != INDEX_NONE)
			{
				const int32 Previous = ActiveBranch;
				ActiveBranch = INDEX_NONE;
				Branches[Previous].OnEvaluationStopped();
			}
		}

		virtual void OnTeardown() override
		{
			ActiveBranch = INDEX_NONE;
			for (FSubGraphBranch& Branch : Branches) Branch.OnTeardown();
		}

		virtual void OnAddReferencedObjects(FReferenceCollector& Collector) override
		{
			for (FSubGraphBranch& Branch : Branches) Branch.OnAddReferencedObjects(Collector);
		}

#if WITH_EDITOR
		virtual bool OnUserDefinedStructPreChange(const UScriptStruct* ChangedStruct) override
		{
			bool bAffected = false;
			for (FSubGraphBranch& Branch : Branches)
			{
				bAffected |= Branch.OnUserDefinedStructPreChange(ChangedStruct);
			}
			return bAffected;
		}

		virtual void OnUserDefinedStructPostChange(const UScriptStruct* ChangedStruct) override
		{
			for (FSubGraphBranch& Branch : Branches) Branch.OnUserDefinedStructPostChange(ChangedStruct);
		}

		virtual void OnLiveEditRefresh(FName PropertyName) override
		{
			for (FSubGraphBranch& Branch : Branches)
			{
				Branch.OnLiveEditRefresh(PropertyName);
				if (IsTornDown()) return;
			}
		}
#endif

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const override
		{
			if (ActiveBranch != INDEX_NONE) Branches[ActiveBranch].OnDrawDebug(Draw, bViewerIsOutsideCamera);
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraSubGraphNode, TSubGraphNodeEvaluator<1>)
COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraConditionalSubGraphNode, TSubGraphNodeEvaluator<2>)

UComposableCameraSubGraphNode::UComposableCameraSubGraphNode()
{
	PaletteCategory = TEXT("Composition");
}

bool UComposableCameraSubGraphNode::ValidateSubGraphHierarchy(
	const UComposableCameraTypeAsset* OptionalRootOwner,
	const UComposableCameraTypeAsset* CandidateSubGraph,
	FText& OutErrorMessage)
{
	if (!CandidateSubGraph)
	{
		return true;
	}
	TArray<const UComposableCameraTypeAsset*, TInlineAllocator<16>> Spine;
	if (OptionalRootOwner)
	{
		Spine.Add(OptionalRootOwner);
	}
	return ValidateHierarchyRecursive(CandidateSubGraph, Spine, OutErrorMessage);
}

void UComposableCameraSubGraphNode::OnTickNode_Implementation(
	float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose,
	FComposableCameraPose& OutCameraPose)
{
	if (FComposableCameraNodeEvaluator* Eval = EnsureStandaloneNodeEvaluator())
	{
		Eval->BindPins();
		Eval->Tick(DeltaTime, CurrentCameraPose, OutCameraPose);
	}
}

UComposableCameraTypeAsset* UComposableCameraSubGraphNode::GetBranchAsset(int32 Index) const
{
	return Index == 0 ? SubGraphAsset.Get() : nullptr;
}

UComposableCameraTypeAsset* UComposableCameraConditionalSubGraphNode::GetBranchAsset(int32 Index) const
{
	return Index == 1 ? FalseSubGraphAsset.Get() : Super::GetBranchAsset(Index);
}

FName UComposableCameraSubGraphNode::GetProjectedPinName(int32 BranchIndex, FName ChildName) const
{
	if (GetBranchCount() == 1 || ChildName.IsNone()) return ChildName;
	TStringBuilder<NAME_SIZE + 32> Qualified;
	Qualified << (BranchIndex == 0 ? TEXT("True_") : TEXT("False_")) << ChildName;
	return Qualified.Len() < NAME_SIZE ? FName(Qualified.ToString()) : NAME_None;
}

void UComposableCameraSubGraphNode::GetPinDeclarations_Implementation(
	TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	if (const auto* Conditional = Cast<UComposableCameraConditionalSubGraphNode>(this))
	{
		FComposableCameraNodePinDeclaration& Pin = OutPins.AddDefaulted_GetRef();
		Pin.PinName = GET_MEMBER_NAME_CHECKED(UComposableCameraConditionalSubGraphNode, bCondition);
		Pin.DisplayName = LOCTEXT("Condition", "Condition");
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = EComposableCameraPinType::Bool;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = Conditional->bCondition ? TEXT("true") : TEXT("false");
	}
	for (int32 Index = 0; Index < GetBranchCount(); ++Index)
	{
		AppendBranchPins(Index, OutPins);
	}
}

void UComposableCameraSubGraphNode::AppendBranchPins(
	int32 BranchIndex, TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	UComposableCameraTypeAsset* TargetAsset = GetBranchAsset(BranchIndex);
	if (!TargetAsset)
	{
		return;
	}

	const UComposableCameraTypeAsset* OwnerAsset = GetTypedOuter<UComposableCameraTypeAsset>();
	if (OwnerAsset && TargetAsset == OwnerAsset)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SubGraphNode::GetPinDeclarations skipped self-referencing SubGraphAsset '%s'."),
			*TargetAsset->GetName());
		return;
	}

	thread_local TSet<const UComposableCameraTypeAsset*> ActivePinDeclarationAssets;
	if (ActivePinDeclarationAssets.Contains(TargetAsset))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SubGraphNode::GetPinDeclarations detected cyclic SubGraphAsset reference '%s'; aborting recursion."),
			*TargetAsset->GetName());
		return;
	}

	const bool bInsertedOwner = OwnerAsset && !ActivePinDeclarationAssets.Contains(OwnerAsset);
	if (bInsertedOwner)
	{
		ActivePinDeclarationAssets.Add(OwnerAsset);
	}
	ActivePinDeclarationAssets.Add(TargetAsset);
	ON_SCOPE_EXIT
	{
		ActivePinDeclarationAssets.Remove(TargetAsset);
		if (bInsertedOwner)
		{
			ActivePinDeclarationAssets.Remove(OwnerAsset);
		}
	};

	EnsureSubGraphAssetPreloadedIfNeeded(TargetAsset);

	auto AddBranchInput = [this, BranchIndex, &OutPins](FComposableCameraNodePinDeclaration&& Input)
	{
		if (GetBranchCount() > 1)
		{
			Input.PinName = GetProjectedPinName(BranchIndex, Input.PinName);
			// Validation reports invalid names. Keep a malformed asset inspectable in the graph.
			if (Input.PinName.IsNone() || OutPins.ContainsByPredicate([&Input](const auto& Existing)
				{ return Existing.PinName == Input.PinName; }))
			{
				return;
			}
			Input.DisplayName = FText::Format(
				BranchIndex == 0 ? LOCTEXT("TrueBranchPin", "True - {0}") : LOCTEXT("FalseBranchPin", "False - {0}"),
				Input.DisplayName);
		}
		OutPins.Add(MoveTemp(Input));
	};

	for (const FComposableCameraExposedParameter& Param : TargetAsset->ExposedParameters)
	{
		if (Param.ParameterName.IsNone())
		{
			continue;
		}
		FComposableCameraNodePinDeclaration Pin;
		Pin.PinName = Param.ParameterName;
		Pin.DisplayName = Param.DisplayName.IsEmpty() ? FText::FromName(Param.ParameterName) : Param.DisplayName;
		Pin.Direction = EComposableCameraPinDirection::Input;
		Pin.PinType = Param.PinType;
		Pin.StructType = Param.StructType;
		Pin.EnumType = Param.EnumType;
		Pin.SignatureFunction = Param.SignatureFunction;
		Pin.bRequired = Param.bRequired;
		Pin.bDefaultAsPin = true;
		Pin.DefaultValueString = TargetAsset->GetExposedParameterDefaultValue(Param);
		if (Pin.DefaultValueString.IsEmpty())
		{
			Pin.DefaultValueString = SynthesizeFallbackDefaultString(Param.PinType, Param.StructType, Param.EnumType);
		}
		Pin.Tooltip = Param.Tooltip;
		AddBranchInput(MoveTemp(Pin));
	}

	for (const FComposableCameraInternalVariable& Var : TargetAsset->ExposedVariables)
	{
		if (Var.VariableName.IsNone())
		{
			continue;
		}
		FString InitialStr = Var.GetInitialValueAsString();
		if (InitialStr.IsEmpty())
		{
			InitialStr = SynthesizeFallbackDefaultString(Var.VariableType, Var.StructType, Var.EnumType);
		}

		FComposableCameraNodePinDeclaration InPin;
		InPin.PinName = Var.VariableName;
		InPin.DisplayName = FText::FromName(Var.VariableName);
		InPin.Direction = EComposableCameraPinDirection::Input;
		InPin.PinType = Var.VariableType;
		InPin.StructType = Var.StructType;
		InPin.EnumType = Var.EnumType;
		InPin.bRequired = false;
		InPin.bDefaultAsPin = true;
		InPin.DefaultValueString = InitialStr;
		InPin.Tooltip = Var.Tooltip;
		AddBranchInput(MoveTemp(InPin));

		// A branch may not run. Never expose stale outputs from the inactive child.
		if (GetBranchCount() == 1 && IsVariableWrittenBySubGraph(*TargetAsset, Var.VariableName, Var.VariableGuid))
		{
			FComposableCameraNodePinDeclaration OutPin;
			OutPin.PinName = Var.VariableName;
			OutPin.DisplayName = FText::FromName(Var.VariableName);
			OutPin.Direction = EComposableCameraPinDirection::Output;
			OutPin.PinType = Var.VariableType;
			OutPin.StructType = Var.StructType;
			OutPin.EnumType = Var.EnumType;
			OutPin.Tooltip = Var.Tooltip;
			OutPins.Add(MoveTemp(OutPin));
		}
	}
}

EComposableCameraNodeLevelSequenceCompatibility UComposableCameraSubGraphNode::GetLevelSequenceCompatibility_Implementation() const
{
	for (int32 Index = 0; Index < GetBranchCount(); ++Index)
	{
		const UComposableCameraTypeAsset* Asset = GetBranchAsset(Index);
		FText Error;
		if (!Asset || !ValidateSubGraphHierarchy(GetTypedOuter<UComposableCameraTypeAsset>(), Asset, Error)) continue;

		for (const UComposableCameraCameraNodeBase* Child : Asset->NodeTemplates)
		{
			if (Child && Child->GetLevelSequenceCompatibility() == EComposableCameraNodeLevelSequenceCompatibility::RequiresPCM)
			{
				return EComposableCameraNodeLevelSequenceCompatibility::RequiresPCM;
			}
		}
	}
	return EComposableCameraNodeLevelSequenceCompatibility::Compatible;
}

EComposableCameraNodePatchCompatibility UComposableCameraSubGraphNode::GetPatchCompatibility_Implementation() const
{
	EComposableCameraNodePatchCompatibility Worst = EComposableCameraNodePatchCompatibility::Compatible;
	for (int32 Index = 0; Index < GetBranchCount(); ++Index)
	{
		const UComposableCameraTypeAsset* Asset = GetBranchAsset(Index);
		FText Error;
		if (!Asset || !ValidateSubGraphHierarchy(GetTypedOuter<UComposableCameraTypeAsset>(), Asset, Error)) continue;

		for (const UComposableCameraCameraNodeBase* Child : Asset->NodeTemplates)
		{
			if (!Child) continue;
			const EComposableCameraNodePatchCompatibility ChildCompat = Child->GetPatchCompatibility();
			if (ChildCompat == EComposableCameraNodePatchCompatibility::Incompatible) return ChildCompat;
			if (ChildCompat == EComposableCameraNodePatchCompatibility::CompatibleWithCaveat) Worst = ChildCompat;
		}
	}
	return Worst;
}

#undef LOCTEXT_NAMESPACE
