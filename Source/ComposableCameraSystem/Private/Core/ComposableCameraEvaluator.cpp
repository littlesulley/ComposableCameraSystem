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
	void WritePropertyToDataBlockOverrideSlot(
		FComposableCameraRuntimeDataBlock& DataBlock,
		TMap<FComposableCameraPinKey, int32>& TargetOverrideMap,
		int32 RuntimeNodeIndex,
		const FComposableCameraNodePinDeclaration& Pin,
		const FProperty* Property,
		const void* ContainerPtr)
	{
		if (!Property || !ContainerPtr || Pin.PinType == EComposableCameraPinType::Delegate)
		{
			return;
		}

		const int32 SlotOffset = DataBlock.GetOrAllocateOverrideSlot(
			TargetOverrideMap,
			FComposableCameraPinKey{ RuntimeNodeIndex, Pin.PinName },
			Pin.PinType,
			Pin.StructType);
		if (SlotOffset < 0)
		{
			return;
		}

		const void* ValuePtr = Property->ContainerPtrToValuePtr<void>(ContainerPtr);
		switch (Pin.PinType)
		{
		case EComposableCameraPinType::Bool:
			if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(Property))
			{
				if (SlotOffset + 1 <= DataBlock.Storage.Num())
				{
					DataBlock.Storage.GetData()[SlotOffset] = BoolProp->GetPropertyValue(ValuePtr) ? 1u : 0u;
				}
			}
			break;
		case EComposableCameraPinType::Enum:
		{
			int64 Canonical = 0;
			if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(Property))
			{
				if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
				{
					Canonical = Underlying->GetSignedIntPropertyValue(ValuePtr);
				}
			}
			else if (const FNumericProperty* NumProp = CastField<FNumericProperty>(Property))
			{
				Canonical = NumProp->GetSignedIntPropertyValue(ValuePtr);
			}
			if (SlotOffset + static_cast<int32>(sizeof(int64)) <= DataBlock.Storage.Num())
			{
				FMemory::Memcpy(DataBlock.Storage.GetData() + SlotOffset, &Canonical, sizeof(int64));
			}
			break;
		}
		case EComposableCameraPinType::Actor:
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
			{
				DataBlock.WriteValue<AActor*>(SlotOffset, Cast<AActor>(ObjProp->GetObjectPropertyValue(ValuePtr)));
			}
			break;
		case EComposableCameraPinType::Object:
			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property))
			{
				DataBlock.WriteValue<UObject*>(SlotOffset, ObjProp->GetObjectPropertyValue(ValuePtr));
			}
			break;
		case EComposableCameraPinType::Struct:
			if (DataBlock.IsStructSlotOffset(SlotOffset))
			{
				if (FInstancedStruct* Dst = DataBlock.TryGetStructSlotMutable(SlotOffset, Pin.StructType))
				{
					Dst->GetScriptStruct()->CopyScriptStruct(Dst->GetMutableMemory(), ValuePtr);
				}
			}
			else
			{
				const int32 Size = Property->GetSize();
				if (Size > 0 && SlotOffset + Size <= DataBlock.Storage.Num())
				{
					FMemory::Memcpy(DataBlock.Storage.GetData() + SlotOffset, ValuePtr, Size);
				}
			}
			break;
		default:
		{
			const int32 Size = Property->GetSize();
			if (Size > 0 && SlotOffset + Size <= DataBlock.Storage.Num())
			{
				FMemory::Memcpy(DataBlock.Storage.GetData() + SlotOffset, ValuePtr, Size);
			}
			break;
		}
		}
	}

	bool ResolvePropertyPathRecursive(
		const UStruct* CurrentStruct,
		const void* CurrentContainer,
		const FString& DottedPath,
		const FProperty*& OutLeafProperty,
		const void*& OutLeafContainer,
		int32& OutTopLevelFieldOffset)
	{
		OutLeafProperty = nullptr;
		OutLeafContainer = nullptr;
		OutTopLevelFieldOffset = INDEX_NONE;
		if (!CurrentStruct || !CurrentContainer || DottedPath.IsEmpty())
		{
			return false;
		}

		TArray<FString> Segments;
		DottedPath.ParseIntoArray(Segments, TEXT("."), /*InCullEmpty=*/true);
		if (Segments.IsEmpty())
		{
			return false;
		}

		const UStruct* IterStruct = CurrentStruct;
		const void* IterContainer = CurrentContainer;

		for (int32 SegIdx = 0; SegIdx < Segments.Num(); ++SegIdx)
		{
			const FProperty* Prop = FindFProperty<FProperty>(IterStruct, FName(*Segments[SegIdx]));
			if (!Prop)
			{
				return false;
			}
			if (SegIdx == 0)
			{
				OutTopLevelFieldOffset = Prop->GetOffset_ForInternal();
			}

			if (SegIdx == Segments.Num() - 1)
			{
				if (!Prop->HasAnyPropertyFlags(CPF_Edit))
				{
					return false;
				}
				OutLeafProperty = Prop;
				OutLeafContainer = IterContainer;
				return true;
			}

			if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop))
			{
				const UObject* SubObj = ObjProp->GetObjectPropertyValue(ObjProp->ContainerPtrToValuePtr<void>(IterContainer));
				if (!SubObj)
				{
					return false;
				}
				IterStruct = SubObj->GetClass();
				IterContainer = SubObj;
			}
			else if (const FStructProperty* StructProp = CastField<FStructProperty>(Prop))
			{
				if (!StructProp->Struct)
				{
					return false;
				}
				IterStruct = StructProp->Struct;
				IterContainer = StructProp->ContainerPtrToValuePtr<void>(IterContainer);
			}
			else
			{
				return false;
			}
		}
		return false;
	}

	void ReseedDataBlockFromCompiledLayout(
		FComposableCameraRuntimeDataBlock& DataBlock,
		const FComposableCameraCompiledLayout& Layout)
	{
		DataBlock.ModifierOverrideOffsets.Reset();
		DataBlock.TotalSize = Layout.SeedStorageWithVariables.Num();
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

		if (!Layout.PerFrameVariableResetOps.IsEmpty())
		{
			DataBlock.ResetSeedStorage = Layout.SeedStorageWithVariables;
			DataBlock.ResetSeedStructSlots = Layout.SeedStructSlotsWithVariables;
			DataBlock.ResetSeedObjectRefs = Layout.SeedObjectRefsWithVariables;
			DataBlock.ResetSeedActorRefs.Reset();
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

	FORCEINLINE bool HasTargetedActionForClass(
		const TArray<TWeakObjectPtr<UComposableCameraActionBase>>& Actions,
		const UClass* NodeClass)
	{
		if (Actions.IsEmpty() || !NodeClass)
		{
			return false;
		}
		for (const TWeakObjectPtr<UComposableCameraActionBase>& Weak : Actions)
		{
			const UComposableCameraActionBase* Action = Weak.Get();
			if (IsValid(Action) && Action->TargetNodeClass == NodeClass)
			{
				return true;
			}
		}
		return false;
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
	CameraNodeEvaluators.Reset();
	ComputeNodeEvaluators.Reset();
	PreTickNodeEvaluators.Reset();
	PostTickNodeEvaluators.Reset();
	GCReferencedNodeEvaluators.Reset();
	NodeEvaluatorStorage.DestroyObjects(/*bFreeMemory=*/true);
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

void FComposableCameraEvaluator::RebuildEvaluatorLists()
{
	PreTickNodeEvaluators.Reset();
	PostTickNodeEvaluators.Reset();
	GCReferencedNodeEvaluators.Reset();
	PreTickNodes.Reset();
	PostTickNodes.Reset();

	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (!NodeEval)
		{
			continue;
		}
		if (NodeEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::WantsPreTick))
		{
			PreTickNodeEvaluators.Add(NodeEval);
			if (UComposableCameraCameraNodeBase* LegacyObj = NodeEval->GetMutableUObjectNode())
			{
				PreTickNodes.Add(LegacyObj);
			}
		}
		if (NodeEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::WantsPostTick))
		{
			PostTickNodeEvaluators.Add(NodeEval);
			if (UComposableCameraCameraNodeBase* LegacyObj = NodeEval->GetMutableUObjectNode())
			{
				PostTickNodes.Add(LegacyObj);
			}
		}
		if (NodeEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects))
		{
			GCReferencedNodeEvaluators.Add(NodeEval);
		}
	}

	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval && ComputeEval->HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects))
		{
			GCReferencedNodeEvaluators.Add(ComputeEval);
		}
	}
}

FComposableCameraNodeEvaluator* FComposableCameraEvaluator::EnsureCameraNodeEvaluatorForSlot(int32 NodeIndex)
{
	if (CameraNodeEvaluators.IsValidIndex(NodeIndex) && CameraNodeEvaluators[NodeIndex])
	{
		return CameraNodeEvaluators[NodeIndex];
	}
	if (!SourceTypeAsset || !SourceTypeAsset->NodeTemplates.IsValidIndex(NodeIndex))
	{
		return nullptr;
	}
	const UComposableCameraCameraNodeBase* Template = SourceTypeAsset->NodeTemplates[NodeIndex].Get();
	if (!Template)
	{
		return nullptr;
	}

	if (!CameraNodeEvaluators.IsValidIndex(NodeIndex))
	{
		CameraNodeEvaluators.SetNumZeroed(SourceTypeAsset->NodeTemplates.Num());
	}
	if (!CameraNodes.IsValidIndex(NodeIndex))
	{
		CameraNodes.SetNumZeroed(SourceTypeAsset->NodeTemplates.Num());
	}

	FComposableCameraNodeEvaluatorBuilder Builder(
		NodeEvaluatorStorage,
		this,
		ResolveSubobjectOuter(),
		NodeIndex,
		/*bInWrapExisting=*/false);
	FComposableCameraNodeEvaluator* Built = Template->BuildNodeEvaluator(Builder);
	CameraNodeEvaluators[NodeIndex] = Built;
	CameraNodes[NodeIndex] = Built ? Built->GetMutableUObjectNode() : nullptr;
	if (Built)
	{
		Built->Initialize();
	}
	RebuildEvaluatorLists();
	return Built;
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

	CameraNodeEvaluators.Reset();
	ComputeNodeEvaluators.Reset();
	PreTickNodeEvaluators.Reset();
	PostTickNodeEvaluators.Reset();
	GCReferencedNodeEvaluators.Reset();
	CameraNodes.Empty();
	ComputeNodes.Empty();
	ComputeNodeTemplateIndices.Empty();
	PreTickNodes.Reset();
	PostTickNodes.Reset();

	UObject* NodeOuter = ResolveSubobjectOuter();
	TSharedRef<const FComposableCameraCompiledLayout> LayoutRef = TypeAsset->GetCompiledLayout();

	OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
	TypeAsset->InstantiateCompiledDataBlock(*OwnedRuntimeDataBlock, ParameterBlock, &CompiledLayout);

	const int32 NumCameraTemplates = TypeAsset->NodeTemplates.Num();
	const int32 NumComputeTemplates = TypeAsset->ComputeNodeTemplates.Num();
	NodeEvaluatorStorage.ReserveSingleSlab(
		LayoutRef->NodeEvaluatorArenaBytes,
		LayoutRef->NodeEvaluatorMaxAlignment,
		NumCameraTemplates + NumComputeTemplates);

	CameraNodeEvaluators.SetNumZeroed(NumCameraTemplates);
	CameraNodes.SetNumZeroed(NumCameraTemplates);

	for (int32 i = 0; i < NumCameraTemplates; ++i)
	{
		const UComposableCameraCameraNodeBase* Template = TypeAsset->NodeTemplates[i].Get();
		if (!Template)
		{
			continue;
		}
		if (LayoutRef->bFilterOrphanCameraNodes
			&& LayoutRef->ActiveCameraNodeMask.IsValidIndex(i)
			&& !LayoutRef->ActiveCameraNodeMask[i])
		{
			continue;
		}
		if (LayoutRef->LoweredInlineMathNodeMask.IsValidIndex(i)
			&& LayoutRef->LoweredInlineMathNodeMask[i])
		{
			// Stateless lowered math nodes execute directly from LayoutRef->MathPayloads on DataBlock bytes
			// with zero NodeEvaluator and zero UObject instantiation.
			continue;
		}

		FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, i, /*bInWrapExisting=*/false);
		FComposableCameraNodeEvaluator* NodeEval = Template->BuildNodeEvaluator(Builder);
		CameraNodeEvaluators[i] = NodeEval;
		CameraNodes[i] = NodeEval ? NodeEval->GetMutableUObjectNode() : nullptr;
	}

	const int32 ComputeNodeIndexBase = NumCameraTemplates;
	TArray<FComposableCameraNodeEvaluator*> RawComputeEvaluators;
	TArray<TObjectPtr<UComposableCameraComputeNodeBase>> RawComputeLegacyNodes;
	RawComputeEvaluators.SetNumZeroed(NumComputeTemplates);
	RawComputeLegacyNodes.SetNumZeroed(NumComputeTemplates);
	ComputeNodeTemplateIndices.SetNum(NumComputeTemplates);

	for (int32 i = 0; i < NumComputeTemplates; ++i)
	{
		ComputeNodeTemplateIndices[i] = i;
		const UComposableCameraComputeNodeBase* Template = TypeAsset->ComputeNodeTemplates[i].Get();
		if (!Template)
		{
			continue;
		}
		if (LayoutRef->bFilterOrphanComputeNodes
			&& LayoutRef->ActiveComputeNodeMask.IsValidIndex(i)
			&& !LayoutRef->ActiveComputeNodeMask[i])
		{
			continue;
		}

		const int32 RuntimeIdx = ComputeNodeIndexBase + i;
		FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, RuntimeIdx, /*bInWrapExisting=*/false);
		FComposableCameraNodeEvaluator* NodeEval = Template->BuildNodeEvaluator(Builder);
		RawComputeEvaluators[i] = NodeEval;
		RawComputeLegacyNodes[i] = NodeEval ? Cast<UComposableCameraComputeNodeBase>(NodeEval->GetMutableUObjectNode()) : nullptr;
	}

	if (TypeAsset->ComputeFullExecChain.Num() == 0
		&& TypeAsset->ComputeExecutionOrder.Num() > 0
		&& NumComputeTemplates > 0)
	{
		TArray<FComposableCameraNodeEvaluator*> ReorderedEvals;
		TArray<TObjectPtr<UComposableCameraComputeNodeBase>> ReorderedLegacy;
		TArray<int32> ReorderedIndices;
		ReorderedEvals.Reserve(NumComputeTemplates);
		ReorderedLegacy.Reserve(NumComputeTemplates);
		ReorderedIndices.Reserve(NumComputeTemplates);
		TBitArray<> Added(false, NumComputeTemplates);

		for (const int32 AuthorIdx : TypeAsset->ComputeExecutionOrder)
		{
			if (RawComputeEvaluators.IsValidIndex(AuthorIdx) && !Added[AuthorIdx])
			{
				Added[AuthorIdx] = true;
				ReorderedEvals.Add(RawComputeEvaluators[AuthorIdx]);
				ReorderedLegacy.Add(RawComputeLegacyNodes[AuthorIdx]);
				ReorderedIndices.Add(AuthorIdx);
			}
		}
		for (int32 OrigIdx = 0; OrigIdx < NumComputeTemplates; ++OrigIdx)
		{
			if (!Added[OrigIdx] && RawComputeEvaluators[OrigIdx])
			{
				Added[OrigIdx] = true;
				ReorderedEvals.Add(RawComputeEvaluators[OrigIdx]);
				ReorderedLegacy.Add(RawComputeLegacyNodes[OrigIdx]);
				ReorderedIndices.Add(OrigIdx);
			}
		}
		ComputeNodeEvaluators = MoveTemp(ReorderedEvals);
		ComputeNodes = MoveTemp(ReorderedLegacy);
		ComputeNodeTemplateIndices = MoveTemp(ReorderedIndices);
	}
	else
	{
		ComputeNodeEvaluators = MoveTemp(RawComputeEvaluators);
		ComputeNodes = MoveTemp(RawComputeLegacyNodes);
	}

	TypeAsset->ApplyDelegateBindingsToEvaluator(
		OwnedRuntimeDataBlock.Get(),
		CameraNodes,
		ComputeNodes,
		ComputeNodeTemplateIndices,
		ParameterBlock,
		/*bWarnOnMissingRequired=*/true);

	// Wire pins before PreInitializeNodeCallback so legacy modifiers inspecting pin bindings find DataBlock attached.
	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->BindPins();
		}
	}
	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval)
		{
			ComputeEval->BindPins();
		}
	}

	PreInitializeNodeCallback(*this);
	InitializeNodes();

	if (TypeAsset->EnterTransition && !EnterTransition)
	{
		EnterTransition = TypeAsset->EnterTransition;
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

	CameraNodeEvaluators.Reset();
	ComputeNodeEvaluators.Reset();
	PreTickNodeEvaluators.Reset();
	PostTickNodeEvaluators.Reset();
	GCReferencedNodeEvaluators.Reset();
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

	uint32 TotalBytes = 0;
	uint32 MaxAlign = 32;
	auto AccumSize = [&](const UComposableCameraCameraNodeBase* T)
	{
		if (T)
		{
			const FComposableCameraNodeEvaluatorSizeInfo Info = T->GetNodeEvaluatorSizeInfo();
			const uint32 A = FMath::Max<uint32>(Info.Alignment, 1u);
			MaxAlign = FMath::Max(MaxAlign, FMath::RoundUpToPowerOfTwo(A));
			TotalBytes = Align(TotalBytes, A) + FMath::Max<uint32>(Info.Size, 1u);
		}
	};
	for (const UComposableCameraCameraNodeBase* T : CDO->CameraNodes) { AccumSize(T); }
	for (const UComposableCameraComputeNodeBase* T : CDO->ComputeNodes) { AccumSize(T); }

	NodeEvaluatorStorage.ReserveSingleSlab(TotalBytes, MaxAlign, CDO->CameraNodes.Num() + CDO->ComputeNodes.Num());
	UObject* NodeOuter = ResolveSubobjectOuter();

	CameraNodeEvaluators.SetNumZeroed(CDO->CameraNodes.Num());
	CameraNodes.SetNumZeroed(CDO->CameraNodes.Num());
	for (int32 i = 0; i < CDO->CameraNodes.Num(); ++i)
	{
		if (const UComposableCameraCameraNodeBase* Template = CDO->CameraNodes[i])
		{
			FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, i, /*bInWrapExisting=*/false);
			FComposableCameraNodeEvaluator* NodeEval = Template->BuildNodeEvaluator(Builder);
			CameraNodeEvaluators[i] = NodeEval;
			CameraNodes[i] = NodeEval ? NodeEval->GetMutableUObjectNode() : nullptr;
		}
	}

	const int32 ComputeBase = CDO->CameraNodes.Num();
	ComputeNodeEvaluators.SetNumZeroed(CDO->ComputeNodes.Num());
	ComputeNodes.SetNumZeroed(CDO->ComputeNodes.Num());
	ComputeNodeTemplateIndices.SetNum(CDO->ComputeNodes.Num());
	for (int32 i = 0; i < CDO->ComputeNodes.Num(); ++i)
	{
		ComputeNodeTemplateIndices[i] = i;
		if (const UComposableCameraComputeNodeBase* Template = CDO->ComputeNodes[i])
		{
			FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, ComputeBase + i, /*bInWrapExisting=*/false);
			FComposableCameraNodeEvaluator* NodeEval = Template->BuildNodeEvaluator(Builder);
			ComputeNodeEvaluators[i] = NodeEval;
			ComputeNodes[i] = NodeEval ? Cast<UComposableCameraComputeNodeBase>(NodeEval->GetMutableUObjectNode()) : nullptr;
		}
	}

	EnterTransition = CDO->EnterTransition;

	InitializeNodes();
	LastTickedFrameCounter = MAX_uint64;
	bLastTickFramingFailed = false;
	++ResetGeneration;
}

void FComposableCameraEvaluator::InitializeNodes()
{
	// Support ad-hoc C++ unit tests that populate `CameraNodes` / `ComputeNodes` directly
	// (`Camera->GetCameraNodes().Add(Node); Camera->Initialize(PCM);`) without BuildFromTypeAsset / BuildFromCameraClass.
	if (!SourceTypeAsset && !SourceCameraClass)
	{
		const bool bNeedsAdHocWrap =
			(CameraNodeEvaluators.Num() != CameraNodes.Num() || ComputeNodeEvaluators.Num() != ComputeNodes.Num());
		if (bNeedsAdHocWrap)
		{
			uint32 TotalBytes = 0;
			uint32 MaxAlign = 32;
			auto AccumAdHoc = [&](const UComposableCameraCameraNodeBase* N)
			{
				if (N)
				{
					const FComposableCameraNodeEvaluatorSizeInfo Info = N->GetNodeEvaluatorSizeInfo();
					const uint32 A = FMath::Max<uint32>(Info.Alignment, 1u);
					MaxAlign = FMath::Max(MaxAlign, FMath::RoundUpToPowerOfTwo(A));
					TotalBytes = Align(TotalBytes, A) + FMath::Max<uint32>(Info.Size, 1u);
				}
			};
			for (const UComposableCameraCameraNodeBase* N : CameraNodes) { AccumAdHoc(N); }
			for (const UComposableCameraComputeNodeBase* N : ComputeNodes) { AccumAdHoc(N); }

			NodeEvaluatorStorage.ReserveSingleSlab(TotalBytes, MaxAlign, CameraNodes.Num() + ComputeNodes.Num());
			UObject* NodeOuter = ResolveSubobjectOuter();

			CameraNodeEvaluators.SetNumZeroed(CameraNodes.Num());
			for (int32 i = 0; i < CameraNodes.Num(); ++i)
			{
				if (UComposableCameraCameraNodeBase* ExistingNode = CameraNodes[i].Get())
				{
					// Wrap ad-hoc caller UObjects in FLegacyUObjectCameraNodeEvaluator in-place so unit tests
					// mutating or inspecting `Result.Node->MyField` directly observe live changes.
					FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, i, /*bInWrapExisting=*/true);
					CameraNodeEvaluators[i] = Builder.Build<FLegacyUObjectCameraNodeEvaluator>(ExistingNode, ExistingNode, NodeOuter, /*bWrapExistingInPlace=*/true);
				}
			}

			const int32 ComputeBase = CameraNodes.Num();
			ComputeNodeEvaluators.SetNumZeroed(ComputeNodes.Num());
			for (int32 i = 0; i < ComputeNodes.Num(); ++i)
			{
				if (UComposableCameraComputeNodeBase* ExistingCompute = ComputeNodes[i].Get())
				{
					FComposableCameraNodeEvaluatorBuilder Builder(NodeEvaluatorStorage, this, NodeOuter, ComputeBase + i, /*bInWrapExisting=*/true);
					ComputeNodeEvaluators[i] = Builder.Build<FLegacyUObjectCameraNodeEvaluator>(ExistingCompute, ExistingCompute, NodeOuter, /*bWrapExistingInPlace=*/true);
				}
			}
		}
	}

	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->AssignIdentity(NodeEval->GetTemplateNode(), this, NodeEval->GetRuntimeNodeIndex());
			NodeEval->Initialize();
		}
	}

	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval)
		{
			ComputeEval->AssignIdentity(ComputeEval->GetTemplateNode(), this, ComputeEval->GetRuntimeNodeIndex());
			ComputeEval->Initialize();
		}
	}

	RebuildEvaluatorLists();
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
				if (ComputeNodeEvaluators.IsValidIndex(Step.NodeIndex) && ComputeNodeEvaluators[Step.NodeIndex])
				{
					ComputeNodeEvaluators[Step.NodeIndex]->ExecuteBeginPlay();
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
		for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
		{
			if (ComputeEval)
			{
				ComputeEval->ExecuteBeginPlay();
			}
		}
	}
}

void FComposableCameraEvaluator::ApplyOneShotModifiersToSlot(
	int32 NodeIndex,
	const ComposableCameraModifier::T_PropertyModifier& PropertyModifiers,
	bool bApplyNodeTemplateModifiers,
	bool bApplyLegacyBlueprintModifiers)
{
	const UComposableCameraCameraNodeBase* TemplateNode = GetCameraNodeTemplate(NodeIndex);
	if (!TemplateNode)
	{
		return;
	}

	// Materialize evaluator if a lowered inline-math node is targeted by an active modifier.
	FComposableCameraNodeEvaluator* NodeEval = GetCameraNodeEvaluator(NodeIndex);
	if (!NodeEval && SourceTypeAsset)
	{
		NodeEval = EnsureCameraNodeEvaluatorForSlot(NodeIndex);
	}
	UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(NodeIndex);

	if (MutableNode)
	{
		if (const ComposableCameraModifier::FModifierEntry* WholeNodeModifier =
			PropertyModifiers.Find(NAME_None))
		{
			if (WholeNodeModifier->Modifier
				&& WholeNodeModifier->Asset
				&& WholeNodeModifier->Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera
				&& bApplyLegacyBlueprintModifiers)
			{
				WholeNodeModifier->Modifier->ApplyModifierToNode(MutableNode);
			}
			return;
		}

		if (!bApplyNodeTemplateModifiers)
		{
			return;
		}
		for (const auto& PropertyModifier : PropertyModifiers)
		{
			const ComposableCameraModifier::FModifierEntry& Entry = PropertyModifier.Value;
			if (!PropertyModifier.Key.IsNone()
				&& Entry.Modifier
				&& Entry.Asset
				&& Entry.Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera)
			{
				Entry.Modifier->ApplyModifierPropertyToNode(MutableNode, PropertyModifier.Key);
			}
		}
		return;
	}

	// Native FComposableCameraNodeEvaluator path: apply overrides into OwnedRuntimeDataBlock->ModifierOverrideOffsets
	// and InstancedSubobjectOverrides with zero UObject retention.
	if (!NodeEval)
	{
		return;
	}

	if (!OwnedRuntimeDataBlock)
	{
		OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
	}
	FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;

	if (const ComposableCameraModifier::FModifierEntry* WholeNodeModifier =
		PropertyModifiers.Find(NAME_None))
	{
		if (WholeNodeModifier->Modifier
			&& WholeNodeModifier->Asset
			&& WholeNodeModifier->Asset->ApplyMode == EComposableCameraModifierApplyMode::ReactivateCamera
			&& bApplyLegacyBlueprintModifiers)
		{
			TStrongObjectPtr<UComposableCameraCameraNodeBase> Scratch(
				DuplicateObject<UComposableCameraCameraNodeBase>(TemplateNode, GetTransientPackage()));
			if (Scratch.IsValid())
			{
				Scratch->SetFlags(RF_Transient);
				Scratch->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
				WholeNodeModifier->Modifier->ApplyModifierToNode(Scratch.Get());

				TArray<FComposableCameraNodePinDeclaration> AllPins;
				TemplateNode->GatherAllPinDeclarations(AllPins);
				for (const FComposableCameraNodePinDeclaration& Pin : AllPins)
				{
					if (Pin.Direction != EComposableCameraPinDirection::Input
						|| DataBlock.InputPinSourceOffsets.Contains(FComposableCameraPinKey{ NodeIndex, Pin.PinName }))
					{
						continue;
					}
					const FProperty* LeafProp = nullptr;
					const void* ScratchContainer = nullptr;
					const void* BaseContainer = nullptr;
					int32 TopOffset = INDEX_NONE;
					if (ResolvePropertyPathRecursive(Scratch->GetClass(), Scratch.Get(), Pin.PinName.ToString(), LeafProp, ScratchContainer, TopOffset)
						&& ResolvePropertyPathRecursive(TemplateNode->GetClass(), TemplateNode, Pin.PinName.ToString(), LeafProp, BaseContainer, TopOffset)
						&& LeafProp)
					{
						const void* NewVal = LeafProp->ContainerPtrToValuePtr<void>(ScratchContainer);
						const void* OldVal = LeafProp->ContainerPtrToValuePtr<void>(BaseContainer);
						if (!LeafProp->Identical(NewVal, OldVal))
						{
							WritePropertyToDataBlockOverrideSlot(DataBlock, DataBlock.ModifierOverrideOffsets, NodeIndex, Pin, LeafProp, ScratchContainer);
						}
					}
				}
				NodeEval->BindPins();
			}
		}
		return;
	}

	if (!bApplyNodeTemplateModifiers)
	{
		return;
	}

	bool bModifiedAny = false;
	for (const auto& PropertyModifier : PropertyModifiers)
	{
		const FName PropName = PropertyModifier.Key;
		const ComposableCameraModifier::FModifierEntry& Entry = PropertyModifier.Value;
		if (PropName.IsNone()
			|| !Entry.Modifier
			|| !Entry.Modifier->NodeTemplate
			|| Entry.Modifier->NodeTemplate->GetClass() != TemplateNode->GetClass()
			|| !Entry.Asset
			|| Entry.Asset->ApplyMode != EComposableCameraModifierApplyMode::ReactivateCamera)
		{
			continue;
		}

		const FProperty* Prop = FindFProperty<FProperty>(TemplateNode->GetClass(), PropName);
		if (!UComposableCameraModifierBase::IsNodePropertyOverridable(Prop))
		{
			continue;
		}

		if (const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Prop);
			ObjProp && ObjProp->HasAnyPropertyFlags(CPF_InstancedReference))
		{
			const UObject* OverrideSub = ObjProp->GetObjectPropertyValue_InContainer(Entry.Modifier->NodeTemplate.Get());
			NodeEval->SetInstancedSubobjectOverride(PropName, OverrideSub);
			bModifiedAny = true;
			continue;
		}

		FComposableCameraNodePinDeclaration InputPin;
		if (TemplateNode->FindInputPinForModifierProperty(Prop, InputPin))
		{
			WritePropertyToDataBlockOverrideSlot(
				DataBlock,
				DataBlock.ModifierOverrideOffsets,
				NodeIndex,
				InputPin,
				Prop,
				Entry.Modifier->NodeTemplate.Get());
			bModifiedAny = true;
		}
	}

	if (bModifiedAny)
	{
		NodeEval->BindPins();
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

	const int32 NumSlots = GetNumCameraNodeSlots();
	for (int32 NodeIdx = 0; NodeIdx < NumSlots; ++NodeIdx)
	{
		const UComposableCameraCameraNodeBase* TemplateNode = GetCameraNodeTemplate(NodeIdx);
		if (!TemplateNode)
		{
			continue;
		}
		if (const ComposableCameraModifier::T_PropertyModifier* PropertyModifiers =
			Modifiers.Find(TemplateNode->GetClass()))
		{
			ApplyOneShotModifiersToSlot(NodeIdx, *PropertyModifiers, bApplyNodeTemplateModifiers, bApplyLegacyBlueprintModifiers);
		}
	}
}

void FComposableCameraEvaluator::ReconcileInPlaceEffectiveModifiersFromAssets(
	const ComposableCameraModifier::T_EffectiveModifier& Modifiers)
{
	AppliedEffectiveModifiers = Modifiers;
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

	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->ClearInstancedSubobjectOverrides();
			NodeEval->RestoreBaselineBeforeReset();
		}
	}
	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval)
		{
			ComputeEval->ClearInstancedSubobjectOverrides();
			ComputeEval->RestoreBaselineBeforeReset();
		}
	}

	if (SourceTypeAsset)
	{
		if (OwnedRuntimeDataBlock && CompiledLayout.IsValid())
		{
			ReseedDataBlockFromCompiledLayout(*OwnedRuntimeDataBlock, *CompiledLayout);
			const FComposableCameraParameterBlock& EffectiveParams = OptionalParameters
				? *OptionalParameters
				: SourceParameterBlock;
			if (!EffectiveParams.IsEmpty())
			{
				SourceTypeAsset->ApplyParameterInputs(
					*OwnedRuntimeDataBlock,
					EffectiveParams,
					/*bApplyExposedVariables=*/true);
			}
			SourceTypeAsset->ApplyDelegateBindingsToEvaluator(
				OwnedRuntimeDataBlock.Get(),
				CameraNodes,
				ComputeNodes,
				ComputeNodeTemplateIndices,
				EffectiveParams,
				/*bWarnOnMissingRequired=*/false);
		}
	}
	else if (SourceCameraClass.Get() != nullptr && OwnedRuntimeDataBlock)
	{
		OwnedRuntimeDataBlock->ModifierOverrideOffsets.Reset();
	}

	if (!AppliedEffectiveModifiers.IsEmpty())
	{
		const int32 NumSlots = GetNumCameraNodeSlots();
		for (int32 NodeIdx = 0; NodeIdx < NumSlots; ++NodeIdx)
		{
			const UComposableCameraCameraNodeBase* TemplateNode = GetCameraNodeTemplate(NodeIdx);
			if (!TemplateNode)
			{
				continue;
			}
			if (const ComposableCameraModifier::T_PropertyModifier* PropertyModifiers =
				AppliedEffectiveModifiers.Find(TemplateNode->GetClass()))
			{
				ApplyOneShotModifiersToSlot(
					NodeIdx,
					*PropertyModifiers,
					/*bApplyNodeTemplateModifiers=*/true,
					/*bApplyLegacyBlueprintModifiers=*/true);
			}
		}
	}
	if (ModifierRuntimeState && ModifierRuntimeState->HasBindings())
	{
		ModifierRuntimeState->ReapplyAfterNodeReset(*this);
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

	const bool bHasModifierRuntimeBindings = ModifierRuntimeState && ModifierRuntimeState->HasBindings();
	if (bHasModifierRuntimeBindings)
	{
		ModifierRuntimeState->BeginCameraTick(DeltaTime);
	}

	if (CompiledLayout.IsValid()
		&& !CompiledLayout->PerFrameVariableResetOps.IsEmpty()
		&& OwnedRuntimeDataBlock
		&& OwnedRuntimeDataBlock->IsValid())
	{
		FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;
		const TArray<uint8>& ResetBytes = !DataBlock.ResetSeedStorage.IsEmpty()
			? DataBlock.ResetSeedStorage
			: CompiledLayout->SeedStorageWithVariables;
		const TArray<FInstancedStruct>& ResetStructs = !DataBlock.ResetSeedStructSlots.IsEmpty()
			? DataBlock.ResetSeedStructSlots
			: CompiledLayout->SeedStructSlotsWithVariables;
		const TMap<int32, TObjectPtr<UObject>>& ResetObjects = !DataBlock.ResetSeedStorage.IsEmpty() || !DataBlock.ResetSeedObjectRefs.IsEmpty()
			? DataBlock.ResetSeedObjectRefs
			: CompiledLayout->SeedObjectRefsWithVariables;

		for (const FComposableCameraCompiledResetOp& Op : CompiledLayout->PerFrameVariableResetOps)
		{
			if (DataBlock.IsStructSlotOffset(Op.Offset))
			{
				const int32 SlotIdx = DataBlock.GetStructSlotIndex(Op.Offset);
				if (DataBlock.StructSlots.IsValidIndex(SlotIdx)
					&& ResetStructs.IsValidIndex(SlotIdx))
				{
					FInstancedStruct& Dst = DataBlock.StructSlots[SlotIdx];
					const FInstancedStruct& Src = ResetStructs[SlotIdx];
					if (Dst.IsValid() && Src.IsValid() && Dst.GetScriptStruct() == Src.GetScriptStruct())
					{
						Dst.GetScriptStruct()->CopyScriptStruct(Dst.GetMutableMemory(), Src.GetMemory());
					}
				}
			}
			else if (Op.PinType == EComposableCameraPinType::Actor)
			{
				const TObjectPtr<AActor>* SeededActor = DataBlock.ResetSeedActorRefs.Find(Op.Offset);
				DataBlock.WriteValue<AActor*>(Op.Offset, SeededActor ? SeededActor->Get() : nullptr);
			}
			else if (Op.PinType == EComposableCameraPinType::Object)
			{
				const TObjectPtr<UObject>* SeededObj = ResetObjects.Find(Op.Offset);
				DataBlock.WriteValue<UObject*>(Op.Offset, SeededObj ? SeededObj->Get() : nullptr);
			}
			else if (Op.ByteSize > 0
				&& Op.Offset >= 0
				&& DataBlock.Storage.Num() - Op.Offset >= Op.ByteSize
				&& ResetBytes.Num() - Op.Offset >= Op.ByteSize)
			{
				FMemory::Memcpy(
					DataBlock.Storage.GetData() + Op.Offset,
					ResetBytes.GetData() + Op.Offset,
					Op.ByteSize);
			}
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
	for (FComposableCameraNodeEvaluator* PreEval : PreTickNodeEvaluators)
	{
		if (PreEval)
		{
			PreEval->PreTick(DeltaTime, NewCameraPose, NewCameraPose);
		}
	}

	const bool bHasPreNodeActions = !PreNodeTickActions.IsEmpty();
	const bool bHasPostNodeActions = !PostNodeTickActions.IsEmpty();
	const bool bHasAnyModifierDataOverrides = OwnedRuntimeDataBlock && !OwnedRuntimeDataBlock->ModifierOverrideOffsets.IsEmpty();

	auto ExecuteNodeEvaluatorSlot = [&](int32 SlotIdx)
	{
		FComposableCameraNodeEvaluator* NodeEval = CameraNodeEvaluators.IsValidIndex(SlotIdx)
			? CameraNodeEvaluators[SlotIdx]
			: nullptr;
		if (!NodeEval)
		{
			return;
		}
		UClass* NodeClass = NodeEval->GetNodeClass();
		if (bHasPreNodeActions)
		{
			BroadcastEvaluatorActions(PreNodeTickActions, OwnerInstance, NodeClass, DeltaTime, NewCameraPose);
		}
		if (bHasModifierRuntimeBindings)
		{
			ModifierRuntimeState->ApplyForNodeIndex(*this, SlotIdx);
		}
		NodeEval->Tick(DeltaTime, NewCameraPose, NewCameraPose);
		if (bHasPostNodeActions)
		{
			BroadcastEvaluatorActions(PostNodeTickActions, OwnerInstance, NodeClass, DeltaTime, NewCameraPose);
		}
	};

	if (CompiledLayout.IsValid() && OwnedRuntimeDataBlock && OwnedRuntimeDataBlock->IsValid())
	{
		FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;
#if WITH_EDITOR
		const bool bBindingsUnmodified = DataBlock.HasUnmodifiedCompiledBindings();
#endif

		for (const FComposableCameraCompiledExecStep& Step : CompiledLayout->CameraExecSteps)
		{
			switch (Step.Kind)
			{
			case EComposableCameraCompiledStepKind::CameraNode:
				ExecuteNodeEvaluatorSlot(Step.NodeIndex);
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
			{
				const UComposableCameraCameraNodeBase* MathTemplate = GetCameraNodeTemplate(Step.NodeIndex);
				const UClass* MathClass = MathTemplate ? MathTemplate->GetClass() : nullptr;

				// Per-node inline-math gate (`[P2-3]`): unrelated modifiers/actions on other nodes
				// never force lowered math nodes out of their zero-UObject inline byte fast path.
				bool bNodeHasOverride = false;
				if (bHasModifierRuntimeBindings && ModifierRuntimeState->HasBindingsForNodeIndex(Step.NodeIndex))
				{
					bNodeHasOverride = true;
				}
				if (!bNodeHasOverride && bHasAnyModifierDataOverrides)
				{
					for (const auto& Pair : DataBlock.ModifierOverrideOffsets)
					{
						if (Pair.Key.NodeIndex == Step.NodeIndex)
						{
							bNodeHasOverride = true;
							break;
						}
					}
				}
				if (!bNodeHasOverride
					&& (HasTargetedActionForClass(PreNodeTickActions, MathClass)
						|| HasTargetedActionForClass(PostNodeTickActions, MathClass)))
				{
					bNodeHasOverride = true;
				}
#if WITH_EDITOR
				if (!bBindingsUnmodified || NodeHasLiveEditOverrides(Step.NodeIndex))
				{
					bNodeHasOverride = true;
				}
#endif

				const bool bRunInline = !bNodeHasOverride
					&& CompiledLayout->MathPayloads.IsValidIndex(Step.MathPayloadIndex);
				if (bRunInline)
				{
					CompiledLayout->MathPayloads[Step.MathPayloadIndex].Execute(
						Step.Kind, DataBlock.Storage.GetData(), DataBlock.Storage.Num());
#if !UE_BUILD_SHIPPING
					if (FComposableCameraNodeEvaluator* ExistingEval = GetCameraNodeEvaluator(Step.NodeIndex))
					{
						ExistingEval->DebugPoseBeforeTick = NewCameraPose;
						ExistingEval->DebugPoseBeforeTick.ClearPostProcessSettings();
						ExistingEval->DebugPoseAfterTick = NewCameraPose;
						ExistingEval->DebugPoseAfterTick.ClearPostProcessSettings();
						ExistingEval->bDebugWasTickedThisFrame = true;
					}
#endif
				}
				else
				{
					EnsureCameraNodeEvaluatorForSlot(Step.NodeIndex);
					ExecuteNodeEvaluatorSlot(Step.NodeIndex);
				}
				break;
			}
			}
		}
	}
	else
	{
		for (int32 SlotIdx = 0; SlotIdx < CameraNodeEvaluators.Num(); ++SlotIdx)
		{
			ExecuteNodeEvaluatorSlot(SlotIdx);
		}
	}

	if (ModifierRuntimeState)
	{
		ModifierRuntimeState->EndCameraTick();
	}

	for (FComposableCameraNodeEvaluator* PostEval : PostTickNodeEvaluators)
	{
		if (PostEval)
		{
			PostEval->PostTick(DeltaTime, NewCameraPose, NewCameraPose);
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
	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->StopEvaluation();
		}
	}
	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval)
		{
			ComputeEval->StopEvaluation();
		}
	}
}

void FComposableCameraEvaluator::TeardownNodes()
{
	if (IsGarbageCollecting())
	{
		return;
	}
	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->Teardown();
		}
	}
	for (FComposableCameraNodeEvaluator* ComputeEval : ComputeNodeEvaluators)
	{
		if (ComputeEval)
		{
			ComputeEval->Teardown();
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

int32 FComposableCameraEvaluator::GetNumCameraNodeSlots() const
{
	if (SourceTypeAsset)
	{
		return FMath::Max(SourceTypeAsset->NodeTemplates.Num(), CameraNodeEvaluators.Num());
	}
	return FMath::Max(CameraNodeEvaluators.Num(), CameraNodes.Num());
}

FComposableCameraNodeEvaluator* FComposableCameraEvaluator::GetCameraNodeEvaluator(int32 NodeIndex) const
{
	return CameraNodeEvaluators.IsValidIndex(NodeIndex) ? CameraNodeEvaluators[NodeIndex] : nullptr;
}

const UComposableCameraCameraNodeBase* FComposableCameraEvaluator::GetCameraNodeTemplate(int32 NodeIndex) const
{
	if (CameraNodeEvaluators.IsValidIndex(NodeIndex) && CameraNodeEvaluators[NodeIndex])
	{
		return CameraNodeEvaluators[NodeIndex]->GetTemplateNode();
	}
	if (CameraNodes.IsValidIndex(NodeIndex) && CameraNodes[NodeIndex])
	{
		return CameraNodes[NodeIndex].Get();
	}
	if (SourceTypeAsset && SourceTypeAsset->NodeTemplates.IsValidIndex(NodeIndex))
	{
		if (CompiledLayout.IsValid()
			&& CompiledLayout->bFilterOrphanCameraNodes
			&& CompiledLayout->ActiveCameraNodeMask.IsValidIndex(NodeIndex)
			&& !CompiledLayout->ActiveCameraNodeMask[NodeIndex])
		{
			return nullptr;
		}
		return SourceTypeAsset->NodeTemplates[NodeIndex].Get();
	}
	return nullptr;
}

UComposableCameraCameraNodeBase* FComposableCameraEvaluator::GetMutableCameraNodeUObject(int32 NodeIndex) const
{
	if (CameraNodeEvaluators.IsValidIndex(NodeIndex) && CameraNodeEvaluators[NodeIndex])
	{
		return CameraNodeEvaluators[NodeIndex]->GetMutableUObjectNode();
	}
	return CameraNodes.IsValidIndex(NodeIndex) ? CameraNodes[NodeIndex].Get() : nullptr;
}

int32 FComposableCameraEvaluator::GetNumComputeNodeSlots() const
{
	return FMath::Max(ComputeNodeEvaluators.Num(), ComputeNodes.Num());
}

FComposableCameraNodeEvaluator* FComposableCameraEvaluator::GetComputeNodeEvaluator(int32 ComputeIndex) const
{
	return ComputeNodeEvaluators.IsValidIndex(ComputeIndex) ? ComputeNodeEvaluators[ComputeIndex] : nullptr;
}

const UComposableCameraComputeNodeBase* FComposableCameraEvaluator::GetComputeNodeTemplate(int32 ComputeIndex) const
{
	if (ComputeNodeEvaluators.IsValidIndex(ComputeIndex) && ComputeNodeEvaluators[ComputeIndex])
	{
		return Cast<UComposableCameraComputeNodeBase>(ComputeNodeEvaluators[ComputeIndex]->GetEffectiveTemplateBase());
	}
	if (ComputeNodes.IsValidIndex(ComputeIndex) && ComputeNodes[ComputeIndex])
	{
		return ComputeNodes[ComputeIndex].Get();
	}
	if (SourceTypeAsset)
	{
		const int32 TemplateIdx = ComputeNodeTemplateIndices.IsValidIndex(ComputeIndex)
			? ComputeNodeTemplateIndices[ComputeIndex]
			: ComputeIndex;
		if (SourceTypeAsset->ComputeNodeTemplates.IsValidIndex(TemplateIdx))
		{
			return SourceTypeAsset->ComputeNodeTemplates[TemplateIdx].Get();
		}
	}
	return nullptr;
}

bool FComposableCameraEvaluator::HasCameraNodeOfClass(
	TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const
{
	if (!*NodeClass)
	{
		return false;
	}
	const int32 NumSlots = GetNumCameraNodeSlots();
	for (int32 i = 0; i < NumSlots; ++i)
	{
		const UComposableCameraCameraNodeBase* Template = GetCameraNodeTemplate(i);
		if (Template && Template->GetClass() == NodeClass)
		{
			return true;
		}
	}
	return false;
}

UComposableCameraCameraNodeBase* FComposableCameraEvaluator::GetNodeByClass(
	TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const
{
	if (!*NodeClass)
	{
		return nullptr;
	}
	const int32 NumSlots = GetNumCameraNodeSlots();
	for (int32 i = 0; i < NumSlots; ++i)
	{
		if (UComposableCameraCameraNodeBase* Mutable = GetMutableCameraNodeUObject(i))
		{
			if (Mutable->GetClass() == NodeClass)
			{
				return Mutable;
			}
		}
		if (const UComposableCameraCameraNodeBase* Template = GetCameraNodeTemplate(i))
		{
			if (Template->GetClass() == NodeClass)
			{
				return const_cast<UComposableCameraCameraNodeBase*>(Template);
			}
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

	for (FComposableCameraNodeEvaluator* GCEval : GCReferencedNodeEvaluators)
	{
		if (GCEval)
		{
			GCEval->AddReferencedObjects(Collector);
		}
	}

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
bool FComposableCameraEvaluator::SetNodeLiveEditProperty(
	int32 NodeIndex,
	FProperty* Property,
	UComposableCameraCameraNodeBase* Values)
{
	if (!Property || !Values)
	{
		return false;
	}
	if (UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(NodeIndex))
	{
		MutableNode->SetLiveEditProperty(Property, Values);
		return true;
	}

	FComposableCameraNodeEvaluator* NodeEval = EnsureCameraNodeEvaluatorForSlot(NodeIndex);
	if (!NodeEval)
	{
		return false;
	}

	UComposableCameraCameraNodeBase* LiveTemplate = NodeEval->EnsureLiveEditOverrideTemplate();
	if (!LiveTemplate || LiveTemplate->GetClass() != Values->GetClass())
	{
		return false;
	}

	UComposableCameraCameraNodeBase::CopyLiveEditProperty(Property, Values, LiveTemplate);

	if (!OwnedRuntimeDataBlock)
	{
		OwnedRuntimeDataBlock = MakeUnique<FComposableCameraRuntimeDataBlock>();
	}
	FComposableCameraRuntimeDataBlock& DataBlock = *OwnedRuntimeDataBlock;

	// Sync top-level and nested 2-part/3-part subobject pins rooted at `Property` (`[P1-17]`).
	const FString RootPrefix = Property->GetName() + TEXT(".");
	for (auto It = DataBlock.LiveEditOverrideOffsets.CreateIterator(); It; ++It)
	{
		if (It.Key().NodeIndex == NodeIndex)
		{
			const FString PinStr = It.Key().PinName.ToString();
			if (It.Key().PinName == Property->GetFName() || PinStr.StartsWith(RootPrefix))
			{
				It.RemoveCurrent();
			}
		}
	}

	TArray<FComposableCameraNodePinDeclaration> AllPins;
	LiveTemplate->GatherAllPinDeclarations(AllPins);
	for (const FComposableCameraNodePinDeclaration& Pin : AllPins)
	{
		if (Pin.Direction != EComposableCameraPinDirection::Input)
		{
			continue;
		}
		const FString PinStr = Pin.PinName.ToString();
		if (Pin.PinName != Property->GetFName() && !PinStr.StartsWith(RootPrefix))
		{
			continue;
		}
		const FProperty* LeafProp = nullptr;
		const void* LeafContainer = nullptr;
		int32 UnusedTopOffset = INDEX_NONE;
		if (ResolvePropertyPathRecursive(LiveTemplate->GetClass(), LiveTemplate, PinStr, LeafProp, LeafContainer, UnusedTopOffset))
		{
			WritePropertyToDataBlockOverrideSlot(
				DataBlock,
				DataBlock.LiveEditOverrideOffsets,
				NodeIndex,
				Pin,
				LeafProp,
				LeafContainer);
		}
	}

	return true;
}

void FComposableCameraEvaluator::RemoveNodeLiveEditProperty(int32 NodeIndex, FName PropertyName)
{
	if (UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(NodeIndex))
	{
		MutableNode->RemoveLiveEditProperty(PropertyName);
		return;
	}

	FComposableCameraNodeEvaluator* NodeEval = GetCameraNodeEvaluator(NodeIndex);
	if (!NodeEval)
	{
		return;
	}

	if (OwnedRuntimeDataBlock)
	{
		const FString RootPrefix = PropertyName.ToString() + TEXT(".");
		for (auto It = OwnedRuntimeDataBlock->LiveEditOverrideOffsets.CreateIterator(); It; ++It)
		{
			if (It.Key().NodeIndex == NodeIndex)
			{
				const FString PinStr = It.Key().PinName.ToString();
				if (It.Key().PinName == PropertyName || PinStr.StartsWith(RootPrefix))
				{
					It.RemoveCurrent();
				}
			}
		}
	}

	if (const UComposableCameraCameraNodeBase* BaseTemplate = NodeEval->GetTemplateNode())
	{
		if (NodeEval->HasLiveEditOverrideTemplate())
		{
			UComposableCameraCameraNodeBase* LiveTemplate = NodeEval->EnsureLiveEditOverrideTemplate();
			if (FProperty* Prop = FindFProperty<FProperty>(BaseTemplate->GetClass(), PropertyName))
			{
				UComposableCameraCameraNodeBase::CopyLiveEditProperty(
					Prop,
					const_cast<UComposableCameraCameraNodeBase*>(BaseTemplate),
					LiveTemplate);
			}
		}
	}

	if (!NodeHasLiveEditOverrides(NodeIndex))
	{
		NodeEval->ClearLiveEditOverrideTemplate();
	}
}

void FComposableCameraEvaluator::RefreshNodeLiveEditState(int32 NodeIndex, FName PropertyName)
{
	if (UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(NodeIndex))
	{
		MutableNode->RefreshLiveEditState(PropertyName);
		return;
	}
	if (FComposableCameraNodeEvaluator* NodeEval = GetCameraNodeEvaluator(NodeIndex))
	{
		NodeEval->RefreshLiveEdit(PropertyName);
	}
}

bool FComposableCameraEvaluator::NodeHasLiveEditOverrides(int32 NodeIndex) const
{
	if (const UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(NodeIndex))
	{
		return MutableNode->HasAnyLiveEditOverrides();
	}
	if (OwnedRuntimeDataBlock)
	{
		for (const auto& Pair : OwnedRuntimeDataBlock->LiveEditOverrideOffsets)
		{
			if (Pair.Key.NodeIndex == NodeIndex)
			{
				return true;
			}
		}
	}
	if (const FComposableCameraNodeEvaluator* NodeEval = GetCameraNodeEvaluator(NodeIndex))
	{
		if (NodeEval->HasLiveEditOverrideTemplate())
		{
			const UComposableCameraCameraNodeBase* Base = NodeEval->GetTemplateNode();
			const UComposableCameraCameraNodeBase* Live = NodeEval->GetEffectiveTemplateBase();
			if (Base && Live && Base != Live)
			{
				for (TFieldIterator<FProperty> It(Base->GetClass()); It; ++It)
				{
					const FProperty* Prop = *It;
					if (Prop && Prop->HasAnyPropertyFlags(CPF_Edit)
						&& !Prop->HasAnyPropertyFlags(CPF_Transient | CPF_Deprecated)
						&& !Prop->Identical_InContainer(Base, Live))
					{
						return true;
					}
				}
			}
		}
	}
	return false;
}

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

		const FProperty* LeafProp = nullptr;
		const void* LeafContainer = nullptr;
		if (!ResolvePropertyPathRecursive(
			RootObject->GetClass(),
			RootObject,
			PropertyPath.ToString(),
			LeafProp,
			LeafContainer,
			OutTopLevelFieldOffset))
		{
			return false;
		}

		OutValue = ExportPropertyValue(LeafProp, LeafContainer);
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

	const int32 NumSlots = GetNumCameraNodeSlots();
	Snapshot.NodeEntries.Reserve(NumSlots);

	for (int32 i = 0; i < NumSlots; ++i)
	{
		const UComposableCameraCameraNodeBase* TemplateNode = GetCameraNodeTemplate(i);
		const UComposableCameraCameraNodeBase* MutableNode = GetMutableCameraNodeUObject(i);
		const FComposableCameraNodeEvaluator* NodeEval = GetCameraNodeEvaluator(i);
		const UComposableCameraCameraNodeBase* InspectNode = MutableNode
			? MutableNode
			: (NodeEval ? NodeEval->GetEffectiveTemplateBase() : TemplateNode);
		if (!InspectNode)
		{
			continue;
		}

		const bool bLoweredActiveMath = !NodeEval
			&& CompiledLayout.IsValid()
			&& CompiledLayout->LoweredInlineMathNodeMask.IsValidIndex(i)
			&& CompiledLayout->LoweredInlineMathNodeMask[i];

		FComposableCameraNodeDebugEntry Entry;
		Entry.NodeIndex = i;
		Entry.NodeDisplayName = InspectNode->GetClass()->GetName();
		Entry.bWasTicked = NodeEval
			? NodeEval->bDebugWasTickedThisFrame
			: (bLoweredActiveMath && LastTickedFrameCounter != MAX_uint64);
		Entry.PoseAfterNode = NodeEval ? NodeEval->DebugPoseAfterTick : Snapshot.FinalPose;

		TArray<FComposableCameraNodePinDeclaration> Pins;
		InspectNode->GatherAllPinDeclarations(Pins);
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
				InspectNode, Pin.PinName, PropertyValue, TopLevelFieldOffset);
			const bool bLegacyModifierOwnsProperty = MutableNode
				&& bHasPropertyValue
				&& MutableNode->HasModifierOverrideFieldOffset(TopLevelFieldOffset);

			int32 ResolvedOffset = INDEX_NONE;
			const bool bHasResolvedValue = OwnedRuntimeDataBlock
				&& OwnedRuntimeDataBlock->IsValid()
				&& OwnedRuntimeDataBlock->ResolveEffectiveInputPinOffset(i, Pin.PinName, ResolvedOffset);

			FString Formatted;
			if (bHasResolvedValue
				&& !bLegacyModifierOwnsProperty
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
			InspectNode,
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
	for (FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->bDebugWasTickedThisFrame = false;
			if (UComposableCameraCameraNodeBase* Mutable = NodeEval->GetMutableUObjectNode())
			{
				Mutable->bDebugWasTickedThisFrame = false;
			}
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

	for (const FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->DrawDebug(Draw, /*bViewerIsOutsideCamera=*/bDrawFrustum);
		}
	}
}

void FComposableCameraEvaluator::DrawDebug2D(UCanvas* Canvas, APlayerController* PC) const
{
	if (!Canvas)
	{
		return;
	}
	for (const FComposableCameraNodeEvaluator* NodeEval : CameraNodeEvaluators)
	{
		if (NodeEval)
		{
			NodeEval->DrawDebug2D(Canvas, PC);
		}
	}
}
#endif
