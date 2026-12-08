// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraEvaluator.h"

#include "Actions/ComposableCameraActionBase.h"
#include "Camera/CameraComponent.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraDebugSnapshot.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraModifierDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/World.h"
#include "Modifiers/ComposableCameraModifierBase.h"
#include "Modifiers/ComposableCameraModifierRuntimeState.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#include "Utils/ComposableCameraDebugFormatUtils.h"
#endif

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#endif

DECLARE_CYCLE_STAT(TEXT("Evaluator TickEvaluator"), STAT_CCS_Evaluator_TickEvaluator, STATGROUP_CCS);

namespace
{
	void DeepCloneNestedInstancedSubobjects(FProperty* RootProperty, UObject* Dst, const UObject* Src)
	{
		TMap<UObject*, UObject*> Replacements;
		UObject* MutableSrc = const_cast<UObject*>(Src);
		Replacements.Add(MutableSrc, Dst);

		for (TPropertyValueIterator<FObjectPropertyBase> It(Dst->GetClass(), MutableSrc); It; ++It)
		{
			if (!It.Key()->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				continue;
			}
			TArray<const FProperty*> Chain;
			It.GetPropertyChain(Chain);
			if (Chain.IsEmpty() || Chain.Last() != RootProperty)
			{
				continue;
			}
			UObject* Child = It.Key()->GetObjectPropertyValue(It.Value());
			if (!Child || !Child->IsIn(MutableSrc) || Replacements.Contains(Child))
			{
				continue;
			}

			TMap<UObject*, UObject*> Created;
			FObjectDuplicationParameters Params = InitStaticDuplicateObjectParams(
				Child,
				Dst,
				MakeUniqueObjectName(Dst, Child->GetClass(), Child->GetFName()));
			Params.FlagMask &= ~(RF_Public | RF_Standalone | RF_ArchetypeObject | RF_Transactional);
			Params.ApplyFlags |= Dst->GetMaskedFlags(RF_PropagateToSubObjects);
			Params.DuplicationSeed = Replacements;
			Params.CreatedObjects = &Created;
			UObject* Copy = StaticDuplicateObjectEx(Params);
			Replacements.Append(Created);
			Replacements.Add(Child, Copy);
		}

		FArchiveReplaceObjectRef<UObject> ReplaceRoot(
			Dst,
			Replacements,
			EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
		FArchiveReplaceObjectRef<UObject> ReplaceChildren(
			Dst,
			Replacements,
			EArchiveReplaceObjectFlags::IgnoreOuterRef | EArchiveReplaceObjectFlags::IgnoreArchetypeRef);
	}

	void ResetAuthoredPropertiesInPlace(UObject* Dst, const UObject* Src, const UClass* StopAtBaseClass)
	{
		if (!Dst || !Src || Dst->GetClass() != Src->GetClass())
		{
			return;
		}

		for (TFieldIterator<FProperty> It(Dst->GetClass()); It; ++It)
		{
			FProperty* Prop = *It;
			const UClass* OwnerClass = Prop->GetOwnerClass();
			if (!OwnerClass || OwnerClass == UObject::StaticClass()
				|| (StopAtBaseClass && StopAtBaseClass->IsChildOf(OwnerClass)))
			{
				continue;
			}

			const bool bIsBlueprintOwner = !OwnerClass->HasAnyClassFlags(CLASS_Native);
			if (Prop->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)
				|| (!bIsBlueprintOwner && !Prop->HasAnyPropertyFlags(CPF_Edit | CPF_BlueprintVisible | CPF_BlueprintAssignable)))
			{
				continue;
			}

			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop);
				ObjProp && ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				for (int32 ArrayIdx = 0; ArrayIdx < Prop->ArrayDim; ++ArrayIdx)
				{
					void* DstAddr = Prop->ContainerPtrToValuePtr<void>(Dst, ArrayIdx);
					const void* SrcAddr = Prop->ContainerPtrToValuePtr<void>(Src, ArrayIdx);
					UObject* DstSub = ObjProp->GetObjectPropertyValue(DstAddr);
					const UObject* SrcSub = ObjProp->GetObjectPropertyValue(SrcAddr);
					if (DstSub && SrcSub && DstSub->GetClass() == SrcSub->GetClass())
					{
						ResetAuthoredPropertiesInPlace(DstSub, SrcSub, nullptr);
					}
					else if (!SrcSub)
					{
						ObjProp->SetObjectPropertyValue(DstAddr, nullptr);
					}
					else
					{
						UObject* ClonedSub = DuplicateObject<UObject>(SrcSub, Dst);
						ObjProp->SetObjectPropertyValue(DstAddr, ClonedSub);
					}
				}
				continue;
			}

			Prop->CopyCompleteValue_InContainer(Dst, Src);
			if (Prop->HasAnyPropertyFlags(CPF_ContainsInstancedReference))
			{
				DeepCloneNestedInstancedSubobjects(Prop, Dst, Src);
			}
		}
	}

	void ReseedDataBlockFromCompiledLayout(
		FComposableCameraRuntimeDataBlock& DataBlock,
		const FComposableCameraCompiledLayout& Layout)
	{
		DataBlock.Storage = Layout.SeedStorageWithVariables;

		if (DataBlock.StructSlots.Num() == Layout.SeedStructSlotsWithVariables.Num())
		{
			for (int32 SlotIdx = 0; SlotIdx < DataBlock.StructSlots.Num(); ++SlotIdx)
			{
				FInstancedStruct& Dst = DataBlock.StructSlots[SlotIdx];
				const FInstancedStruct& Src = Layout.SeedStructSlotsWithVariables[SlotIdx];
				if (Dst.IsValid() && Src.IsValid() && Dst.GetScriptStruct() == Src.GetScriptStruct())
				{
					Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src.GetMemory());
				}
				else
				{
					Dst = Src;
				}
			}
		}
		else
		{
			DataBlock.StructSlots = Layout.SeedStructSlotsWithVariables;
		}

		for (TPair<int32, TObjectPtr<AActor>>& Pair : DataBlock.ActorReferenceSlots)
		{
			Pair.Value = nullptr;
		}
		for (TPair<int32, TObjectPtr<UObject>>& Pair : DataBlock.ObjectReferenceSlots)
		{
			const TObjectPtr<UObject>* Seeded = Layout.SeedObjectRefsWithVariables.Find(Pair.Key);
			Pair.Value = Seeded ? *Seeded : nullptr;
		}

		DataBlock.RefreshAllReferenceSlots();
	}

	FORCEINLINE void BroadcastEvaluatorActions(
		const TArray<TWeakObjectPtr<UComposableCameraActionBase>>& Actions,
		UComposableCameraInstance* CameraInstance,
		UClass* NodeClass,
		float DeltaTime,
		FComposableCameraPose& InOutPose)
	{
		if (Actions.IsEmpty())
		{
			return;
		}

		TArray<TWeakObjectPtr<UComposableCameraActionBase>, TInlineAllocator<8>> Snapshot;
		Snapshot.Reserve(Actions.Num());
		for (const TWeakObjectPtr<UComposableCameraActionBase>& Action : Actions)
		{
			Snapshot.Emplace(Action);
		}

		for (const TWeakObjectPtr<UComposableCameraActionBase>& Weak : Snapshot)
		{
			UComposableCameraActionBase* Action = Weak.Get();
			if (!IsValid(Action))
			{
				continue;
			}
			if (!NodeClass || Action->TargetNodeClass == NodeClass)
			{
				Action->ExecuteForCamera(CameraInstance, DeltaTime, InOutPose, InOutPose);
			}
		}
	}
}

FComposableCameraEvaluator::~FComposableCameraEvaluator()
{
	if (!IsGarbageCollecting())
	{
		if (bEvaluationActive)
		{
			StopEvaluation();
		}
		TeardownNodes();
	}
}

UObject* FComposableCameraEvaluator::ResolveSubobjectOuter() const
{
	if (UObject* OwnerObj = ContextOwner.Get(); IsValid(OwnerObj))
	{
		return OwnerObj;
	}
	if (IsValid(CameraManager))
	{
		return CameraManager.Get();
	}
	return GetTransientPackage();
}

UComposableCameraInstance* FComposableCameraEvaluator::GetOwningCameraInstance() const
{
	return Cast<UComposableCameraInstance>(ContextOwner.Get());
}

void FComposableCameraEvaluator::Initialize(
	AComposableCameraPlayerCameraManager* InManager,
	UObject* InContextOwner)
{
	BindContext(InManager, InContextOwner);
	RefreshCameraTags();
	InitializeNodes();
}

void FComposableCameraEvaluator::RefreshCameraTags()
{
	CameraTagsTraceName = CameraTags.IsEmpty()
		? FString(TEXT("(none)"))
		: CameraTags.ToStringSimple();
}

void FComposableCameraEvaluator::BuildFromTypeAsset(
	UComposableCameraTypeAsset* TypeAsset,
	const FComposableCameraParameterBlock& ParameterBlock)
{
	auto NoOpPreInit = [](FComposableCameraEvaluator&) {};
	BuildFromTypeAsset(TypeAsset, ParameterBlock, NoOpPreInit);
}

void FComposableCameraEvaluator::BuildFromTypeAsset(
	UComposableCameraTypeAsset* TypeAsset,
	const FComposableCameraParameterBlock& ParameterBlock,
	TFunctionRef<void(FComposableCameraEvaluator&)> PreInitializeNodeCallback)
{
	if (!TypeAsset)
	{
		return;
	}

	if (bEvaluationActive)
	{
		StopEvaluation();
	}
	TeardownNodes();

	CameraTags = TypeAsset->CameraTags;
	if (CameraTags.IsEmpty() && TypeAsset->CameraTag.IsValid())
	{
		CameraTags.AddTag(TypeAsset->CameraTag);
	}
	RefreshCameraTags();

	SourceTypeAsset = TypeAsset;
	SourceCameraClass = nullptr;
	SourceParameterBlock = ParameterBlock;
	bDefaultPreserveCameraPose = TypeAsset->bDefaultPreserveCameraPose;

	CameraNodes.Empty();
	ComputeNodes.Empty();
	ComputeNodeTemplateIndices.Empty();
	PreTickNodes.Reset();
	PostTickNodes.Reset();

	UObject* NodeOuter = ResolveSubobjectOuter();
	TSharedRef<const FComposableCameraCompiledLayout> LayoutRef = TypeAsset->GetCompiledLayout();

	CameraNodes.SetNum(TypeAsset->NodeTemplates.Num());
	for (int32 i = 0; i < TypeAsset->NodeTemplates.Num(); ++i)
	{
		UComposableCameraCameraNodeBase* Template = TypeAsset->NodeTemplates[i];
		if (!Template)
		{
			CameraNodes[i] = nullptr;
			continue;
		}
		if (LayoutRef->bFilterOrphanCameraNodes
			&& LayoutRef->ActiveCameraNodeMask.IsValidIndex(i)
			&& !LayoutRef->ActiveCameraNodeMask[i])
		{
			CameraNodes[i] = nullptr;
			continue;
		}

		const FName DesiredName = !FindObjectFast<UObject>(NodeOuter, Template->GetFName())
			? Template->GetFName()
			: MakeUniqueObjectName(NodeOuter, Template->GetClass(), Template->GetFName());
		UComposableCameraCameraNodeBase* NodeInstance =
			DuplicateObject<UComposableCameraCameraNodeBase>(Template, NodeOuter, DesiredName);
		if (!NodeInstance)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("FComposableCameraEvaluator::BuildFromTypeAsset: Failed to duplicate node template %d (%s)."),
				i, *Template->GetClass()->GetName());
		}
		CameraNodes[i] = NodeInstance;
	}

	ComputeNodes.SetNum(TypeAsset->ComputeNodeTemplates.Num());
	ComputeNodeTemplateIndices.SetNum(TypeAsset->ComputeNodeTemplates.Num());
	for (int32 i = 0; i < TypeAsset->ComputeNodeTemplates.Num(); ++i)
	{
		ComputeNodeTemplateIndices[i] = i;
		UComposableCameraComputeNodeBase* Template = TypeAsset->ComputeNodeTemplates[i];
		if (!Template)
		{
			ComputeNodes[i] = nullptr;
			continue;
		}
		if (LayoutRef->bFilterOrphanComputeNodes
			&& LayoutRef->ActiveComputeNodeMask.IsValidIndex(i)
			&& !LayoutRef->ActiveComputeNodeMask[i])
		{
			ComputeNodes[i] = nullptr;
			continue;
		}

		const FName DesiredName = !FindObjectFast<UObject>(NodeOuter, Template->GetFName())
			? Template->GetFName()
			: MakeUniqueObjectName(NodeOuter, Template->GetClass(), Template->GetFName());
		UComposableCameraComputeNodeBase* NodeInstance =
			DuplicateObject<UComposableCameraComputeNodeBase>(Template, NodeOuter, DesiredName);
		if (!NodeInstance)
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("FComposableCameraEvaluator::BuildFromTypeAsset: Failed to duplicate compute node template %d (%s)."),
				i, *Template->GetClass()->GetName());
		}
		ComputeNodes[i] = NodeInstance;
	}

	OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
	TypeAsset->InstantiateCompiledDataBlock(*OwnedRuntimeDataBlock, ParameterBlock, &CompiledLayout);
	TypeAsset->ApplyDelegateBindings(CameraNodes, ParameterBlock);

	FComposableCameraRuntimeDataBlock* DataBlock = OwnedRuntimeDataBlock.Get();
	for (int32 i = 0; i < CameraNodes.Num(); ++i)
	{
		if (CameraNodes[i])
		{
			CameraNodes[i]->SetRuntimeDataBlock(DataBlock, i);
			CameraNodes[i]->SetCompiledPinSlices(
				LayoutRef->GetPinCopyOpsForNode(i),
				LayoutRef->GetOutputPinsForNode(i));
		}
	}

	const int32 ComputeNodeIndexBase = TypeAsset->NodeTemplates.Num();
	for (int32 i = 0; i < ComputeNodes.Num(); ++i)
	{
		if (ComputeNodes[i])
		{
			const int32 RuntimeIdx = ComputeNodeIndexBase + i;
			ComputeNodes[i]->SetRuntimeDataBlock(DataBlock, RuntimeIdx);
			ComputeNodes[i]->SetCompiledPinSlices(
				LayoutRef->GetPinCopyOpsForNode(RuntimeIdx),
				LayoutRef->GetOutputPinsForNode(RuntimeIdx));
		}
	}

	if (TypeAsset->ComputeFullExecChain.Num() == 0
		&& TypeAsset->ComputeExecutionOrder.Num() > 0
		&& ComputeNodes.Num() > 0)
	{
		TArray<TObjectPtr<UComposableCameraComputeNodeBase>> Reordered;
		TArray<int32> ReorderedIndices;
		Reordered.Reserve(ComputeNodes.Num());
		ReorderedIndices.Reserve(ComputeNodes.Num());
		for (const int32 AuthorIdx : TypeAsset->ComputeExecutionOrder)
		{
			if (ComputeNodes.IsValidIndex(AuthorIdx))
			{
				Reordered.Add(ComputeNodes[AuthorIdx]);
				ReorderedIndices.Add(AuthorIdx);
			}
		}
		for (int32 OrigIdx = 0; OrigIdx < ComputeNodes.Num(); ++OrigIdx)
		{
			UComposableCameraComputeNodeBase* Node = ComputeNodes[OrigIdx];
			if (Node && !Reordered.Contains(Node))
			{
				Reordered.Add(Node);
				ReorderedIndices.Add(OrigIdx);
			}
		}
		ComputeNodes = MoveTemp(Reordered);
		ComputeNodeTemplateIndices = MoveTemp(ReorderedIndices);
	}

	PreInitializeNodeCallback(*this);
	InitializeNodes();

	if (TypeAsset->EnterTransition && !EnterTransition)
	{
		EnterTransition = DuplicateObject<UComposableCameraTransitionBase>(TypeAsset->EnterTransition, NodeOuter);
	}

	LastTickedFrameCounter = MAX_uint64;
	bLastTickFramingFailed = false;
	++ResetGeneration;
}

void FComposableCameraEvaluator::BuildFromCameraClass(TSubclassOf<AComposableCameraCameraBase> CameraClass)
{
	if (!*CameraClass)
	{
		return;
	}

	if (bEvaluationActive)
	{
		StopEvaluation();
	}
	TeardownNodes();

	const AComposableCameraCameraBase* CDO = CameraClass->GetDefaultObject<AComposableCameraCameraBase>();
	if (!CDO)
	{
		return;
	}

	CameraTags = CDO->CameraTags;
	if (CameraTags.IsEmpty() && CDO->CameraTag.IsValid())
	{
		CameraTags.AddTag(CDO->CameraTag);
	}
	RefreshCameraTags();

	if (const UCameraComponent* Comp = CDO->GetCameraComponent())
	{
		LensViewConfig.AspectRatio = Comp->AspectRatio;
		LensViewConfig.PostProcessBlendWeight = Comp->PostProcessBlendWeight;
		LensViewConfig.bConstrainAspectRatio = Comp->bConstrainAspectRatio;
		LensViewConfig.bOverrideAspectRatioAxisConstraint = Comp->bOverrideAspectRatioAxisConstraint;
		LensViewConfig.AspectRatioAxisConstraint = Comp->AspectRatioAxisConstraint;
	}

	CameraNodes.Empty(CDO->CameraNodes.Num());
	ComputeNodes.Empty(CDO->ComputeNodes.Num());
	ComputeNodeTemplateIndices.Reset();
	PreTickNodes.Reset();
	PostTickNodes.Reset();
	OwnedRuntimeDataBlock.Reset();
	CompiledLayout.Reset();
	SourceTypeAsset = nullptr;
	SourceCameraClass = CameraClass.Get();
	bDefaultPreserveCameraPose = CDO->bDefaultPreserveCameraPose;

	UObject* NodeOuter = ResolveSubobjectOuter();

	for (const UComposableCameraCameraNodeBase* Template : CDO->CameraNodes)
	{
		CameraNodes.Add(Template
			? DuplicateObject<UComposableCameraCameraNodeBase>(Template, NodeOuter)
			: nullptr);
	}
	for (const UComposableCameraComputeNodeBase* Template : CDO->ComputeNodes)
	{
		ComputeNodes.Add(Template
			? DuplicateObject<UComposableCameraComputeNodeBase>(Template, NodeOuter)
			: nullptr);
	}

	if (CDO->EnterTransition)
	{
		EnterTransition = DuplicateObject<UComposableCameraTransitionBase>(CDO->EnterTransition, NodeOuter);
	}
	else
	{
		EnterTransition = nullptr;
	}

	InitializeNodes();
	LastTickedFrameCounter = MAX_uint64;
	bLastTickFramingFailed = false;
	++ResetGeneration;
}

void FComposableCameraEvaluator::InitializeNodes()
{
	PreTickNodes.Reset();
	PostTickNodes.Reset();
	UComposableCameraInstance* OwnerInstance = GetOwningCameraInstance();

	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (Node)
		{
			Node->InitializeForEvaluator(this, OwnerInstance, CameraManager.Get());
			if (Node->WantsPreTick())
			{
				PreTickNodes.Add(Node);
			}
			if (Node->WantsPostTick())
			{
				PostTickNodes.Add(Node);
			}
		}
	}

	for (UComposableCameraComputeNodeBase* ComputeNode : ComputeNodes)
	{
		if (ComputeNode)
		{
			ComputeNode->InitializeForEvaluator(this, OwnerInstance, CameraManager.Get());
		}
	}
}

void FComposableCameraEvaluator::BeginPlayEvaluator()
{
	if (CompiledLayout.IsValid() && CompiledLayout->bHasCompiledComputeChain
		&& OwnedRuntimeDataBlock && OwnedRuntimeDataBlock->IsValid())
	{
		FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;
		for (const FComposableCameraCompiledExecStep& Step : CompiledLayout->ComputeExecSteps)
		{
			switch (Step.Kind)
			{
			case EComposableCameraCompiledStepKind::CameraNode:
				if (ComputeNodes.IsValidIndex(Step.NodeIndex) && ComputeNodes[Step.NodeIndex])
				{
					ComputeNodes[Step.NodeIndex]->ExecuteBeginPlay();
				}
				break;
			case EComposableCameraCompiledStepKind::CopyPodSlot:
				if (Step.ByteSize > 0
					&& Step.SourceOffset >= 0 && DataBlock.Storage.Num() - Step.SourceOffset >= Step.ByteSize
					&& Step.TargetOffset >= 0 && DataBlock.Storage.Num() - Step.TargetOffset >= Step.ByteSize
					&& Step.SourceOffset != Step.TargetOffset)
				{
					FMemory::Memcpy(
						DataBlock.Storage.GetData() + Step.TargetOffset,
						DataBlock.Storage.GetData() + Step.SourceOffset,
						Step.ByteSize);
				}
				break;
			case EComposableCameraCompiledStepKind::CopyActorSlot:
				DataBlock.WriteValue<AActor*>(Step.TargetOffset, DataBlock.ReadValue<AActor*>(Step.SourceOffset));
				break;
			case EComposableCameraCompiledStepKind::CopyObjectSlot:
				DataBlock.WriteValue<UObject*>(Step.TargetOffset, DataBlock.ReadValue<UObject*>(Step.SourceOffset));
				break;
			case EComposableCameraCompiledStepKind::CopyStructSlot:
			{
				const int32 SrcIdx = DataBlock.GetStructSlotIndex(Step.SourceOffset);
				const int32 DstIdx = DataBlock.GetStructSlotIndex(Step.TargetOffset);
				if (DataBlock.StructSlots.IsValidIndex(SrcIdx) && DataBlock.StructSlots.IsValidIndex(DstIdx))
				{
					const FInstancedStruct& Src = DataBlock.StructSlots[SrcIdx];
					FInstancedStruct& Dst = DataBlock.StructSlots[DstIdx];
					if (Src.IsValid() && Dst.IsValid() && Src.GetScriptStruct() == Dst.GetScriptStruct())
					{
						Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src.GetMemory());
					}
				}
				break;
			}
			default:
				break;
			}
		}
	}
	else
	{
		for (UComposableCameraComputeNodeBase* ComputeNode : ComputeNodes)
		{
			if (ComputeNode)
			{
				ComputeNode->ExecuteBeginPlay();
			}
		}
	}
}

void FComposableCameraEvaluator::ApplyEffectiveModifiers(
	const ComposableCameraModifier::T_EffectiveModifier& Modifiers,
	bool bApplyNodeTemplateModifiers,
	bool bApplyLegacyBlueprintModifiers)
{
	if (bApplyNodeTemplateModifiers || bApplyLegacyBlueprintModifiers)
	{
		AppliedEffectiveModifiers = Modifiers;
	}

	if (bApplyNodeTemplateModifiers)
	{
		bool bHasInPlaceModifier = false;
		for (const auto& NodePair : Modifiers)
		{
			for (const auto& PropertyPair : NodePair.Value)
			{
				const ComposableCameraModifier::FModifierEntry& Entry = PropertyPair.Value;
				if (Entry.Asset
					&& Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ModifyExistingInstance)
				{
					bHasInPlaceModifier = true;
					break;
				}
			}
			if (bHasInPlaceModifier)
			{
				break;
			}
		}

		if (bHasInPlaceModifier)
		{
			if (!ModifierRuntimeState)
			{
				ModifierRuntimeState = NewObject<UComposableCameraModifierRuntimeState>(ResolveSubobjectOuter());
			}
			ModifierRuntimeState->ApplyInitialEffectiveModifiers(*this, Modifiers);
		}
	}

	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (!Node)
		{
			continue;
		}

		const ComposableCameraModifier::T_PropertyModifier* PropertyModifiers =
			Modifiers.Find(Node->GetClass());
		if (!PropertyModifiers)
		{
			continue;
		}

		if (const ComposableCameraModifier::FModifierEntry* WholeNodeModifier =
			PropertyModifiers->Find(NAME_None))
		{
			if (WholeNodeModifier->Modifier
				&& WholeNodeModifier->Asset
				&& WholeNodeModifier->Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera
				&& bApplyLegacyBlueprintModifiers)
			{
				WholeNodeModifier->Modifier->ApplyModifierToNode(Node);
			}
			continue;
		}

		if (!bApplyNodeTemplateModifiers)
		{
			continue;
		}
		for (const auto& PropertyModifier : *PropertyModifiers)
		{
			const ComposableCameraModifier::FModifierEntry& Entry = PropertyModifier.Value;
			if (!PropertyModifier.Key.IsNone()
				&& Entry.Modifier
				&& Entry.Asset
				&& Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera)
			{
				Entry.Modifier->ApplyModifierPropertyToNode(Node, PropertyModifier.Key);
			}
		}
	}
}

void FComposableCameraEvaluator::ReconcileInPlaceEffectiveModifiersFromAssets(
	const ComposableCameraModifier::T_EffectiveModifier& Modifiers)
{
	if (!ModifierRuntimeState)
	{
		ModifierRuntimeState = NewObject<UComposableCameraModifierRuntimeState>(ResolveSubobjectOuter());
	}
	ModifierRuntimeState->ReconcileEffectiveModifiersFromAssets(*this, Modifiers);
}

void FComposableCameraEvaluator::ReconcileInPlaceModifiersFromAssets(
	const ComposableCameraModifier::T_NodeModifier& Modifiers)
{
	if (!ModifierRuntimeState)
	{
		ModifierRuntimeState = NewObject<UComposableCameraModifierRuntimeState>(ResolveSubobjectOuter());
	}
	ModifierRuntimeState->ReconcileModifiersFromAssets(*this, Modifiers);
}

void FComposableCameraEvaluator::ReconcileInPlaceModifiers(
	const ComposableCameraModifier::T_NodeModifier& Modifiers,
	UComposableCameraModifierTransitionBase* TransitionOverride)
{
	if (!ModifierRuntimeState)
	{
		ModifierRuntimeState = NewObject<UComposableCameraModifierRuntimeState>(ResolveSubobjectOuter());
	}
	ModifierRuntimeState->ReconcileModifiers(*this, Modifiers, TransitionOverride);
}

void FComposableCameraEvaluator::BuildModifierDebugSnapshot(
	TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const
{
	Out.Reset();
	if (ModifierRuntimeState)
	{
		ModifierRuntimeState->BuildDebugSnapshot(Out);
	}
}

void FComposableCameraEvaluator::RegisterCameraAction(UComposableCameraActionBase* Action)
{
	if (!Action)
	{
		return;
	}
	if (Action->ExecutionType == EComposableCameraActionExecutionType::PreCameraTick)
	{
		PreCameraTickActions.AddUnique(TWeakObjectPtr<UComposableCameraActionBase>(Action));
	}
	else if (Action->ExecutionType == EComposableCameraActionExecutionType::PostCameraTick)
	{
		PostCameraTickActions.AddUnique(TWeakObjectPtr<UComposableCameraActionBase>(Action));
	}
}

void FComposableCameraEvaluator::UnregisterCameraAction(UComposableCameraActionBase* Action)
{
	const TWeakObjectPtr<UComposableCameraActionBase> WeakAction(Action);
	PreCameraTickActions.RemoveSingleSwap(WeakAction);
	PostCameraTickActions.RemoveSingleSwap(WeakAction);
}

void FComposableCameraEvaluator::RegisterNodeAction(UComposableCameraActionBase* Action)
{
	if (!Action || !Action->TargetNodeClass)
	{
		return;
	}
	if (Action->ExecutionType == EComposableCameraActionExecutionType::PreNodeTick)
	{
		PreNodeTickActions.AddUnique(TWeakObjectPtr<UComposableCameraActionBase>(Action));
	}
	else if (Action->ExecutionType == EComposableCameraActionExecutionType::PostNodeTick)
	{
		PostNodeTickActions.AddUnique(TWeakObjectPtr<UComposableCameraActionBase>(Action));
	}
}

void FComposableCameraEvaluator::UnregisterNodeAction(UComposableCameraActionBase* Action)
{
	if (!Action)
	{
		return;
	}
	const TWeakObjectPtr<UComposableCameraActionBase> WeakAction(Action);
	PreNodeTickActions.RemoveSingleSwap(WeakAction);
	PostNodeTickActions.RemoveSingleSwap(WeakAction);
}

void FComposableCameraEvaluator::ClearActionBindings()
{
	PreCameraTickActions.Reset();
	PostCameraTickActions.Reset();
	PreNodeTickActions.Reset();
	PostNodeTickActions.Reset();
}

void FComposableCameraEvaluator::ResetState(
	const FTransform& InitialTransform,
	const FComposableCameraParameterBlock* OptionalParameters)
{
	if (bEvaluationActive)
	{
		StopEvaluation();
	}

	if (SourceTypeAsset)
	{
		for (int32 i = 0; i < CameraNodes.Num(); ++i)
		{
			UComposableCameraCameraNodeBase* Instance = CameraNodes[i].Get();
			const UComposableCameraCameraNodeBase* Template = SourceTypeAsset->NodeTemplates.IsValidIndex(i)
				? SourceTypeAsset->NodeTemplates[i].Get()
				: nullptr;
			if (Instance && Template)
			{
				ResetAuthoredPropertiesInPlace(Instance, Template, UComposableCameraCameraNodeBase::StaticClass());
				Instance->ClearModifierOverrideFieldOffsets();
			}
		}

		for (int32 i = 0; i < ComputeNodes.Num(); ++i)
		{
			UComposableCameraComputeNodeBase* Instance = ComputeNodes[i].Get();
			const int32 TemplateIdx = ComputeNodeTemplateIndices.IsValidIndex(i) ? ComputeNodeTemplateIndices[i] : i;
			const UComposableCameraComputeNodeBase* Template = SourceTypeAsset->ComputeNodeTemplates.IsValidIndex(TemplateIdx)
				? SourceTypeAsset->ComputeNodeTemplates[TemplateIdx].Get()
				: nullptr;
			if (Instance && Template)
			{
				ResetAuthoredPropertiesInPlace(Instance, Template, UComposableCameraComputeNodeBase::StaticClass());
			}
		}

		if (OwnedRuntimeDataBlock && CompiledLayout.IsValid())
		{
			ReseedDataBlockFromCompiledLayout(*OwnedRuntimeDataBlock, *CompiledLayout);
			const FComposableCameraParameterBlock& EffectiveParams = OptionalParameters
				? *OptionalParameters
				: SourceParameterBlock;
			if (!EffectiveParams.IsEmpty())
			{
				SourceTypeAsset->ApplyParameterInputs(*OwnedRuntimeDataBlock, EffectiveParams);
			}
			SourceTypeAsset->ApplyDelegateBindings(CameraNodes, EffectiveParams);
		}

		if (!AppliedEffectiveModifiers.IsEmpty())
		{
			for (UComposableCameraCameraNodeBase* Node : CameraNodes)
			{
				if (!Node)
				{
					continue;
				}
				const ComposableCameraModifier::T_PropertyModifier* PropertyModifiers =
					AppliedEffectiveModifiers.Find(Node->GetClass());
				if (!PropertyModifiers)
				{
					continue;
				}
				if (const ComposableCameraModifier::FModifierEntry* WholeNodeModifier =
					PropertyModifiers->Find(NAME_None))
				{
					if (WholeNodeModifier->Modifier
						&& WholeNodeModifier->Asset
						&& WholeNodeModifier->Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera)
					{
						WholeNodeModifier->Modifier->ApplyModifierToNode(Node);
					}
					continue;
				}
				for (const auto& PropertyModifier : *PropertyModifiers)
				{
					const ComposableCameraModifier::FModifierEntry& Entry = PropertyModifier.Value;
					if (!PropertyModifier.Key.IsNone()
						&& Entry.Modifier
						&& Entry.Asset
						&& Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera)
					{
						Entry.Modifier->ApplyModifierPropertyToNode(Node, PropertyModifier.Key);
					}
				}
			}
		}
		if (ModifierRuntimeState && ModifierRuntimeState->HasBindings())
		{
			ModifierRuntimeState->ReapplyAfterNodeReset();
		}
	}

	CameraPose = FComposableCameraPose{};
	LastFrameCameraPose = FComposableCameraPose{};
	ForcePoses(InitialTransform);

	RemainingLifeTime = bIsTransient ? LifeTime : -1.f;
	LastTickedFrameCounter = MAX_uint64;
	bLastTickFramingFailed = false;
	++ResetGeneration;

	InitializeNodes();
}

void FComposableCameraEvaluator::ForcePoses(const FTransform& Transform)
{
	CameraPose.Position = Transform.GetLocation();
	CameraPose.Rotation = Transform.GetRotation().Rotator();
	LastFrameCameraPose.Position = Transform.GetLocation();
	LastFrameCameraPose.Rotation = Transform.GetRotation().Rotator();
	ValidPoseHistoryCount = 0;
}

FComposableCameraPose FComposableCameraEvaluator::TickWithInputPose(
	float DeltaTime,
	const FComposableCameraPose& InputPose)
{
	CameraPose = InputPose;
	return TickEvaluatorInternal(DeltaTime, /*bPreserveInputPostProcess=*/true);
}

FComposableCameraPose FComposableCameraEvaluator::TickEvaluator(float DeltaTime)
{
	return TickEvaluatorInternal(DeltaTime, /*bPreserveInputPostProcess=*/false);
}

FComposableCameraPose FComposableCameraEvaluator::TickEvaluatorInternal(
	float DeltaTime,
	bool bPreserveInputPostProcess)
{
	bEvaluationActive = true;
	SCOPE_CYCLE_COUNTER(STAT_CCS_Evaluator_TickEvaluator);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_Evaluator_TickEvaluator);
	TRACE_CPUPROFILER_EVENT_SCOPE_STR(*CameraTagsTraceName);

	const uint64 CurrentFrame = GFrameCounter;
	if (LastTickedFrameCounter == CurrentFrame)
	{
		return CameraPose;
	}

	if (ModifierRuntimeState && ModifierRuntimeState->HasBindings())
	{
		ModifierRuntimeState->BeginCameraTick(DeltaTime);
	}

	if (CompiledLayout.IsValid()
		&& !CompiledLayout->PerFrameVariableResetOps.IsEmpty()
		&& OwnedRuntimeDataBlock
		&& OwnedRuntimeDataBlock->IsValid())
	{
		FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;
		bool bHasExposedVariableResetWithParams = false;
		for (const FComposableCameraCompiledResetOp& Op : CompiledLayout->PerFrameVariableResetOps)
		{
			if (DataBlock.IsStructSlotOffset(Op.Offset))
			{
				const int32 SlotIdx = DataBlock.GetStructSlotIndex(Op.Offset);
				if (DataBlock.StructSlots.IsValidIndex(SlotIdx)
					&& CompiledLayout->SeedStructSlotsWithVariables.IsValidIndex(SlotIdx))
				{
					FInstancedStruct& Dst = DataBlock.StructSlots[SlotIdx];
					const FInstancedStruct& Src = CompiledLayout->SeedStructSlotsWithVariables[SlotIdx];
					if (Dst.IsValid() && Src.IsValid() && Dst.GetScriptStruct() == Src.GetScriptStruct())
					{
						Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src.GetMemory());
					}
				}
			}
			else if (Op.PinType == EComposableCameraPinType::Actor)
			{
				DataBlock.WriteValue<AActor*>(Op.Offset, nullptr);
			}
			else if (Op.PinType == EComposableCameraPinType::Object)
			{
				const TObjectPtr<UObject>* Seeded = CompiledLayout->SeedObjectRefsWithVariables.Find(Op.Offset);
				DataBlock.WriteValue<UObject*>(Op.Offset, Seeded ? Seeded->Get() : nullptr);
			}
			else if (Op.ByteSize > 0
				&& Op.Offset >= 0
				&& DataBlock.Storage.Num() - Op.Offset >= Op.ByteSize
				&& CompiledLayout->SeedStorageWithVariables.Num() - Op.Offset >= Op.ByteSize)
			{
				FMemory::Memcpy(
					DataBlock.Storage.GetData() + Op.Offset,
					CompiledLayout->SeedStorageWithVariables.GetData() + Op.Offset,
					Op.ByteSize);
			}
			if (Op.bIsExposedVariable && !SourceParameterBlock.IsEmpty())
			{
				bHasExposedVariableResetWithParams = true;
			}
		}
		if (bHasExposedVariableResetWithParams && SourceTypeAsset)
		{
			SourceTypeAsset->ApplyParameterInputs(DataBlock, SourceParameterBlock);
		}
	}

#if !UE_BUILD_SHIPPING
	ClearNodeDebugFlags();
#endif

	FComposableCameraPose NewCameraPose = CameraPose;
	if (!bPreserveInputPostProcess)
	{
		NewCameraPose.ClearPostProcessSettings();
	}

	UComposableCameraInstance* OwnerInstance = GetOwningCameraInstance();

	if (!PreCameraTickActions.IsEmpty())
	{
		BroadcastEvaluatorActions(PreCameraTickActions, OwnerInstance, nullptr, DeltaTime, NewCameraPose);
	}
	for (UComposableCameraCameraNodeBase* PreNode : PreTickNodes)
	{
		if (PreNode)
		{
			PreNode->OnPreTick(DeltaTime, NewCameraPose, NewCameraPose);
		}
	}

	const bool bHasPreNodeActions = !PreNodeTickActions.IsEmpty();
	const bool bHasPostNodeActions = !PostNodeTickActions.IsEmpty();

	if (CompiledLayout.IsValid() && OwnedRuntimeDataBlock && OwnedRuntimeDataBlock->IsValid())
	{
		FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;
		const bool bCanInlineAllMath = !bHasPreNodeActions && !bHasPostNodeActions
			&& !(ModifierRuntimeState && ModifierRuntimeState->HasBindings())
#if WITH_EDITOR
			&& DataBlock.HasUnmodifiedCompiledBindings()
#endif
			;

		for (const FComposableCameraCompiledExecStep& Step : CompiledLayout->CameraExecSteps)
		{
			switch (Step.Kind)
			{
			case EComposableCameraCompiledStepKind::CameraNode:
			{
				if (CameraNodes.IsValidIndex(Step.NodeIndex))
				{
					if (UComposableCameraCameraNodeBase* Node = CameraNodes[Step.NodeIndex].Get())
					{
						if (bHasPreNodeActions)
						{
							BroadcastEvaluatorActions(PreNodeTickActions, OwnerInstance, Node->GetClass(), DeltaTime, NewCameraPose);
						}
						if (ModifierRuntimeState)
						{
							ModifierRuntimeState->ApplyForNode(Node);
						}
						Node->TickNode(DeltaTime, NewCameraPose, NewCameraPose);
						if (bHasPostNodeActions)
						{
							BroadcastEvaluatorActions(PostNodeTickActions, OwnerInstance, Node->GetClass(), DeltaTime, NewCameraPose);
						}
					}
				}
				break;
			}
			case EComposableCameraCompiledStepKind::CopyPodSlot:
			{
				if (Step.ByteSize > 0
					&& Step.SourceOffset >= 0 && DataBlock.Storage.Num() - Step.SourceOffset >= Step.ByteSize
					&& Step.TargetOffset >= 0 && DataBlock.Storage.Num() - Step.TargetOffset >= Step.ByteSize
					&& Step.SourceOffset != Step.TargetOffset)
				{
					FMemory::Memcpy(
						DataBlock.Storage.GetData() + Step.TargetOffset,
						DataBlock.Storage.GetData() + Step.SourceOffset,
						Step.ByteSize);
				}
				break;
			}
			case EComposableCameraCompiledStepKind::CopyActorSlot:
			{
				DataBlock.WriteValue<AActor*>(Step.TargetOffset, DataBlock.ReadValue<AActor*>(Step.SourceOffset));
				break;
			}
			case EComposableCameraCompiledStepKind::CopyObjectSlot:
			{
				DataBlock.WriteValue<UObject*>(Step.TargetOffset, DataBlock.ReadValue<UObject*>(Step.SourceOffset));
				break;
			}
			case EComposableCameraCompiledStepKind::CopyStructSlot:
			{
				const int32 SrcIdx = DataBlock.GetStructSlotIndex(Step.SourceOffset);
				const int32 DstIdx = DataBlock.GetStructSlotIndex(Step.TargetOffset);
				if (DataBlock.StructSlots.IsValidIndex(SrcIdx) && DataBlock.StructSlots.IsValidIndex(DstIdx))
				{
					const FInstancedStruct& Src = DataBlock.StructSlots[SrcIdx];
					FInstancedStruct& Dst = DataBlock.StructSlots[DstIdx];
					if (Src.IsValid() && Dst.IsValid() && Src.GetScriptStruct() == Dst.GetScriptStruct())
					{
						Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src.GetMemory());
					}
				}
				break;
			}
			default:
			{
				UComposableCameraCameraNodeBase* MathNode = CameraNodes.IsValidIndex(Step.NodeIndex)
					? CameraNodes[Step.NodeIndex].Get()
					: nullptr;
				const bool bRunInline = bCanInlineAllMath
#if WITH_EDITOR
					&& (!MathNode || !MathNode->HasAnyLiveEditOverrides())
#endif
					&& CompiledLayout->MathPayloads.IsValidIndex(Step.MathPayloadIndex);
				if (bRunInline)
				{
					CompiledLayout->MathPayloads[Step.MathPayloadIndex].Execute(
						Step.Kind, DataBlock.Storage.GetData(), DataBlock.Storage.Num());
#if !UE_BUILD_SHIPPING
					if (MathNode)
					{
						MathNode->DebugPoseBeforeTick = NewCameraPose;
						MathNode->DebugPoseBeforeTick.ClearPostProcessSettings();
						MathNode->DebugPoseAfterTick = NewCameraPose;
						MathNode->DebugPoseAfterTick.ClearPostProcessSettings();
						MathNode->bDebugWasTickedThisFrame = true;
					}
#endif
				}
				else if (MathNode)
				{
					if (bHasPreNodeActions)
					{
						BroadcastEvaluatorActions(PreNodeTickActions, OwnerInstance, MathNode->GetClass(), DeltaTime, NewCameraPose);
					}
					if (ModifierRuntimeState)
					{
						ModifierRuntimeState->ApplyForNode(MathNode);
					}
					MathNode->TickNode(DeltaTime, NewCameraPose, NewCameraPose);
					if (bHasPostNodeActions)
					{
						BroadcastEvaluatorActions(PostNodeTickActions, OwnerInstance, MathNode->GetClass(), DeltaTime, NewCameraPose);
					}
				}
				break;
			}
			}
		}
	}
	else
	{
		for (UComposableCameraCameraNodeBase* Node : CameraNodes)
		{
			if (Node)
			{
				if (bHasPreNodeActions)
				{
					BroadcastEvaluatorActions(PreNodeTickActions, OwnerInstance, Node->GetClass(), DeltaTime, NewCameraPose);
				}
				if (ModifierRuntimeState)
				{
					ModifierRuntimeState->ApplyForNode(Node);
				}
				Node->TickNode(DeltaTime, NewCameraPose, NewCameraPose);
				if (bHasPostNodeActions)
				{
					BroadcastEvaluatorActions(PostNodeTickActions, OwnerInstance, Node->GetClass(), DeltaTime, NewCameraPose);
				}
			}
		}
	}

	if (ModifierRuntimeState)
	{
		ModifierRuntimeState->EndCameraTick();
	}

	for (UComposableCameraCameraNodeBase* PostNode : PostTickNodes)
	{
		if (PostNode)
		{
			PostNode->OnPostTick(DeltaTime, NewCameraPose, NewCameraPose);
		}
	}
	if (!PostCameraTickActions.IsEmpty())
	{
		BroadcastEvaluatorActions(PostCameraTickActions, OwnerInstance, nullptr, DeltaTime, NewCameraPose);
	}

	if (ValidPoseHistoryCount > 0)
	{
		LastFrameCameraPose = CameraPose;
	}
	CameraPose = NewCameraPose;
	if (ValidPoseHistoryCount == 0)
	{
		LastFrameCameraPose = NewCameraPose;
	}
	if (ValidPoseHistoryCount < 2)
	{
		++ValidPoseHistoryCount;
	}

	if (bIsTransient)
	{
		RemainingLifeTime = FMath::Max(0.f, RemainingLifeTime - DeltaTime);
	}

	LastTickedFrameCounter = CurrentFrame;
	return CameraPose;
}

void FComposableCameraEvaluator::StopEvaluation()
{
	bEvaluationActive = false;
	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (IsValid(Node))
		{
			Node->OnEvaluationStopped();
		}
	}
	for (UComposableCameraComputeNodeBase* Node : ComputeNodes)
	{
		if (IsValid(Node))
		{
			Node->OnEvaluationStopped();
		}
	}
}

void FComposableCameraEvaluator::TeardownNodes()
{
	if (IsGarbageCollecting())
	{
		return;
	}
	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (IsValid(Node))
		{
			Node->OnTeardown();
		}
	}
	for (UComposableCameraComputeNodeBase* Node : ComputeNodes)
	{
		if (IsValid(Node))
		{
			Node->OnTeardown();
		}
	}
}

UWorld* FComposableCameraEvaluator::GetWorld() const
{
	if (IsValid(CameraManager))
	{
		if (UWorld* PCMWorld = CameraManager->GetWorld())
		{
			return PCMWorld;
		}
	}
	if (UObject* OwnerObj = ContextOwner.Get())
	{
		if (UWorld* AsWorld = Cast<UWorld>(OwnerObj))
		{
			return AsWorld;
		}
		if (UWorld* OwnerWorld = OwnerObj->GetWorld())
		{
			return OwnerWorld;
		}
		if (UObject* Outer = OwnerObj->GetOuter())
		{
			if (UWorld* OuterAsWorld = Cast<UWorld>(Outer))
			{
				return OuterAsWorld;
			}
			return Outer->GetWorld();
		}
	}
	return nullptr;
}

UComposableCameraCameraNodeBase* FComposableCameraEvaluator::GetNodeByClass(
	TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const
{
	if (!*NodeClass)
	{
		return nullptr;
	}
	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (Node && Node->GetClass() == NodeClass)
		{
			return Node;
		}
	}
	return nullptr;
}

void FComposableCameraEvaluator::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(CameraManager);
	Collector.AddReferencedObject(SourceTypeAsset);
	Collector.AddReferencedObject(SourceCameraClass);
	Collector.AddReferencedObject(ModifierRuntimeState);
	Collector.AddReferencedObject(EnterTransition);
	Collector.AddReferencedObjects(CameraNodes);
	Collector.AddReferencedObjects(ComputeNodes);
	Collector.AddReferencedObjects(PreTickNodes);
	Collector.AddReferencedObjects(PostTickNodes);

	CameraPose.AddStructReferencedObjects(Collector);
	LastFrameCameraPose.AddStructReferencedObjects(Collector);
	SourceParameterBlock.AddReferencedObjects(Collector);

	for (auto& EffectivePair : AppliedEffectiveModifiers)
	{
		for (auto& PropertyPair : EffectivePair.Value)
		{
			if (PropertyPair.Value.Modifier)
			{
				Collector.AddReferencedObject(PropertyPair.Value.Modifier);
			}
			if (PropertyPair.Value.Asset)
			{
				Collector.AddReferencedObject(PropertyPair.Value.Asset);
			}
		}
	}

	if (OwnedRuntimeDataBlock)
	{
		OwnedRuntimeDataBlock->AddReferencedObjects(Collector);
	}
	if (CompiledLayout.IsValid())
	{
		const_cast<FComposableCameraCompiledLayout*>(CompiledLayout.Get())->AddReferencedObjects(Collector);
	}
}

#if WITH_EDITOR
namespace ComposableCameraEvaluatorDebugSnapshotPrivate
{
	FString ExportPropertyValue(const FProperty* Property, const void* Container)
	{
		if (!Property || !Container)
		{
			return TEXT("(unavailable)");
		}

		FString Value;
		Property->ExportTextItem_Direct(
			Value,
			Property->ContainerPtrToValuePtr<void>(Container),
			nullptr,
			nullptr,
			PPF_None);
		return Value;
	}

	bool TryExportPropertyPath(
		const UObject* RootObject,
		FName PropertyPath,
		FString& OutValue,
		int32& OutTopLevelFieldOffset)
	{
		OutTopLevelFieldOffset = INDEX_NONE;
		if (!RootObject || PropertyPath.IsNone())
		{
			return false;
		}

		FString ParentName;
		FString ChildName;
		if (!PropertyPath.ToString().Split(TEXT("."), &ParentName, &ChildName))
		{
			const FProperty* Property = FindFProperty<FProperty>(RootObject->GetClass(), PropertyPath);
			if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
			{
				return false;
			}
			OutTopLevelFieldOffset = Property->GetOffset_ForInternal();
			OutValue = ExportPropertyValue(Property, RootObject);
			return true;
		}

		const FObjectPropertyBase* ParentProperty = CastField<FObjectPropertyBase>(
			FindFProperty<FProperty>(RootObject->GetClass(), FName(*ParentName)));
		if (!ParentProperty)
		{
			return false;
		}
		OutTopLevelFieldOffset = ParentProperty->GetOffset_ForInternal();

		const UObject* Subobject = ParentProperty->GetObjectPropertyValue(
			ParentProperty->ContainerPtrToValuePtr<void>(RootObject));
		const FProperty* ChildProperty = Subobject
			? FindFProperty<FProperty>(Subobject->GetClass(), FName(*ChildName))
			: nullptr;
		if (!ChildProperty || !ChildProperty->HasAnyPropertyFlags(CPF_Edit))
		{
			return false;
		}

		OutValue = ExportPropertyValue(ChildProperty, Subobject);
		return true;
	}

	FString FormatResolvedInputValue(
		const FComposableCameraRuntimeDataBlock& DataBlock,
		int32 Offset,
		const FComposableCameraNodePinDeclaration& Pin)
	{
		const UScriptStruct* StructType = Pin.StructType.Get();
		if (Pin.PinType != EComposableCameraPinType::Struct || !StructType)
		{
			return ComposableCameraDebug::FormatTypedValue(
				DataBlock, Offset, Pin.PinType, Pin.EnumType);
		}

		const void* StructMemory = nullptr;
		if (DataBlock.IsStructSlotOffset(Offset))
		{
			if (const FInstancedStruct* Slot = DataBlock.TryGetStructSlot(Offset, StructType))
			{
				StructMemory = Slot->GetMemory();
			}
		}
		else
		{
			const FComposableCameraRuntimeDataBlock::FSlotShape* Shape = DataBlock.SlotShapes.Find(Offset);
			const int32 StructSize = StructType->GetStructureSize();
			if (Shape
				&& Shape->PinType == EComposableCameraPinType::Struct
				&& Shape->StructType.Get() == StructType
				&& Shape->Size == StructSize
				&& Offset >= 0
				&& DataBlock.Storage.Num() - Offset >= StructSize)
			{
				StructMemory = DataBlock.Storage.GetData() + Offset;
			}
		}

		if (!StructMemory)
		{
			return TEXT("(no data)");
		}

		FString Value;
		StructType->ExportText(Value, StructMemory, nullptr, nullptr, PPF_None, nullptr);
		return Value;
	}

	void AppendRemainingEditableProperties(
		const UObject* Object,
		const FString& NamePrefix,
		const FString& DisplayPrefix,
		const TSet<FName>& DeclaredParameterNames,
		TArray<FComposableCameraNodeParameterDebugValue>& OutValues,
		bool bSkipNodeBaseProperties)
	{
		if (!Object)
		{
			return;
		}

		for (TFieldIterator<FProperty> PropIt(Object->GetClass()); PropIt; ++PropIt)
		{
			const FProperty* Property = *PropIt;
			if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
			{
				continue;
			}
			if (bSkipNodeBaseProperties
				&& Property->GetOwnerClass() == UComposableCameraCameraNodeBase::StaticClass())
			{
				continue;
			}

			const FString PropertyName = NamePrefix + Property->GetName();
			const FName ParameterName(*PropertyName);
			const FString PropertyDisplayName = DisplayPrefix + Property->GetDisplayNameText().ToString();

			if (Property->HasAnyPropertyFlags(CPF_InstancedReference))
			{
				const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
				const UObject* Subobject = ObjectProperty
					? ObjectProperty->GetObjectPropertyValue(ObjectProperty->ContainerPtrToValuePtr<void>(Object))
					: nullptr;
				if (Subobject)
				{
					AppendRemainingEditableProperties(
						Subobject,
						PropertyName + TEXT("."),
						PropertyDisplayName + TEXT(" > "),
						DeclaredParameterNames,
						OutValues,
						/*bSkipNodeBaseProperties=*/false);
				}
				else if (!DeclaredParameterNames.Contains(ParameterName))
				{
					OutValues.Add({ ParameterName, PropertyDisplayName, TEXT("null") });
				}
				continue;
			}

			if (DeclaredParameterNames.Contains(ParameterName))
			{
				continue;
			}

			OutValues.Add({
				ParameterName,
				PropertyDisplayName,
				ExportPropertyValue(Property, Object)
			});
		}
	}
}

FComposableCameraDebugSnapshot FComposableCameraEvaluator::SnapshotDebugState() const
{
	FComposableCameraDebugSnapshot Snapshot;
	Snapshot.FinalPose = CameraPose;
	Snapshot.FinalPose.ClearPostProcessSettings();

	Snapshot.NodeEntries.Reserve(CameraNodes.Num());

	for (int32 i = 0; i < CameraNodes.Num(); ++i)
	{
		const UComposableCameraCameraNodeBase* Node = CameraNodes[i];
		if (!Node)
		{
			continue;
		}

		FComposableCameraNodeDebugEntry Entry;
		Entry.NodeIndex = i;
		Entry.NodeDisplayName = Node->GetClass()->GetName();
		Entry.bWasTicked = Node->bDebugWasTickedThisFrame;
		Entry.PoseAfterNode = Node->DebugPoseAfterTick;

		TArray<FComposableCameraNodePinDeclaration> Pins;
		Node->GatherAllPinDeclarations(Pins);
		TSet<FName> DeclaredParameterNames;
		DeclaredParameterNames.Reserve(Pins.Num());

		for (const FComposableCameraNodePinDeclaration& Pin : Pins)
		{
			if (Pin.Direction != EComposableCameraPinDirection::Input)
			{
				continue;
			}

			DeclaredParameterNames.Add(Pin.PinName);
			FString PropertyValue;
			int32 TopLevelFieldOffset = INDEX_NONE;
			const bool bHasPropertyValue = ComposableCameraEvaluatorDebugSnapshotPrivate::TryExportPropertyPath(
				Node, Pin.PinName, PropertyValue, TopLevelFieldOffset);
			const bool bModifierOwnsProperty = bHasPropertyValue
				&& Node->HasModifierOverrideFieldOffset(TopLevelFieldOffset);

			int32 ResolvedOffset = INDEX_NONE;
			const bool bHasResolvedValue = OwnedRuntimeDataBlock
				&& OwnedRuntimeDataBlock->IsValid()
				&& OwnedRuntimeDataBlock->ResolveInputPinOffset(i, Pin.PinName, ResolvedOffset);

			FString Formatted;
			if (bHasResolvedValue
				&& !bModifierOwnsProperty
				&& Pin.PinType != EComposableCameraPinType::Delegate)
			{
				Formatted = ComposableCameraEvaluatorDebugSnapshotPrivate::FormatResolvedInputValue(
					*OwnedRuntimeDataBlock, ResolvedOffset, Pin);
			}
			else if (bHasPropertyValue)
			{
				Formatted = MoveTemp(PropertyValue);
			}
			else
			{
				Formatted = Pin.DefaultValueString;
			}

			const FString DisplayName = Pin.DisplayName.IsEmpty()
				? FName::NameToDisplayString(Pin.PinName.ToString(), /*bIsBool=*/false)
				: Pin.DisplayName.ToString();
			Entry.ParameterValues.Add({ Pin.PinName, DisplayName, MoveTemp(Formatted) });
		}

		ComposableCameraEvaluatorDebugSnapshotPrivate::AppendRemainingEditableProperties(
			Node,
			FString(),
			FString(),
			DeclaredParameterNames,
			Entry.ParameterValues,
			/*bSkipNodeBaseProperties=*/true);

		if (OwnedRuntimeDataBlock && OwnedRuntimeDataBlock->IsValid())
		{
			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Output)
				{
					continue;
				}

				FString Formatted = ComposableCameraDebug::FormatOutputPinValue(
					*OwnedRuntimeDataBlock, i, Pin.PinName, Pin.PinType, Pin.EnumType);
				Entry.OutputPinValues.Emplace(Pin.PinName, MoveTemp(Formatted));
			}
		}

		Snapshot.NodeEntries.Add(MoveTemp(Entry));
	}

	const UComposableCameraTypeAsset* TypeAsset = SourceTypeAsset.Get();
	if (OwnedRuntimeDataBlock && OwnedRuntimeDataBlock->IsValid() && TypeAsset)
	{
		for (const auto& Pair : OwnedRuntimeDataBlock->ExposedParameterOffsets)
		{
			EComposableCameraPinType ParamType = EComposableCameraPinType::Float;
			const UEnum* ParamEnum = nullptr;
			for (const FComposableCameraExposedParameter& Param : TypeAsset->ExposedParameters)
			{
				if (Param.ParameterName == Pair.Key)
				{
					ParamType = Param.PinType;
					ParamEnum = Param.EnumType;
					break;
				}
			}
			Snapshot.ExposedParameterValues.Emplace(
				Pair.Key,
				ComposableCameraDebug::FormatTypedValue(*OwnedRuntimeDataBlock, Pair.Value, ParamType, ParamEnum));
		}

		struct FVarTypeInfo { EComposableCameraPinType PinType; const UEnum* EnumType; };
		TMap<FName, FVarTypeInfo> VarTypes;
		for (const FComposableCameraInternalVariable& Var : TypeAsset->InternalVariables)
		{
			VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
		}
		for (const FComposableCameraInternalVariable& Var : TypeAsset->ExposedVariables)
		{
			VarTypes.Add(Var.VariableName, { Var.VariableType, Var.EnumType });
		}

		for (const auto& Pair : OwnedRuntimeDataBlock->InternalVariableOffsets)
		{
			EComposableCameraPinType VarType = EComposableCameraPinType::Float;
			const UEnum* VarEnum = nullptr;
			if (const FVarTypeInfo* Found = VarTypes.Find(Pair.Key))
			{
				VarType = Found->PinType;
				VarEnum = Found->EnumType;
			}
			Snapshot.InternalVariableValues.Emplace(
				Pair.Key,
				ComposableCameraDebug::FormatTypedValue(*OwnedRuntimeDataBlock, Pair.Value, VarType, VarEnum));
		}
	}

	Snapshot.bIsValid = true;
	return Snapshot;
}
#endif

#if !UE_BUILD_SHIPPING
void FComposableCameraEvaluator::ClearNodeDebugFlags()
{
	for (UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (Node)
		{
			Node->bDebugWasTickedThisFrame = false;
		}
	}
}

void FComposableCameraEvaluator::DrawDebug(UWorld* World, bool bDrawFrustum) const
{
	FComposableCameraLiveDebugDrawSink Draw(World);
	DrawDebug(Draw, bDrawFrustum);
}

void FComposableCameraEvaluator::DrawDebug(FComposableCameraDebugDrawSink& Draw, bool bDrawFrustum) const
{
	if (bDrawFrustum)
	{
		FComposableCameraTracePose Pose;
		Pose.Location = CameraPose.Position;
		Pose.Rotation = CameraPose.Rotation;
		Pose.FieldOfView = CameraPose.GetEffectiveFieldOfView();
		Draw.DrawCameraFrustum(Pose, FColor::Yellow, /*DepthPriority=*/0, /*Scale=*/1.f);
	}

	for (const UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (Node)
		{
			Node->DrawNodeDebug(Draw, /*bViewerIsOutsideCamera=*/bDrawFrustum);
		}
	}
}

void FComposableCameraEvaluator::DrawDebug2D(UCanvas* Canvas, APlayerController* PC) const
{
	if (!Canvas)
	{
		return;
	}
	for (const UComposableCameraCameraNodeBase* Node : CameraNodes)
	{
		if (Node)
		{
			Node->DrawNodeDebug2D(Canvas, PC);
		}
	}
}
#endif
