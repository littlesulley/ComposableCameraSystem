// Copyright 2026 Sulley. All Rights Reserved.

#include "Core/ComposableCameraNodeEvaluator.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraCompiledLayout.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/World.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Serialization/ArchiveReplaceObjectRef.h"
#include "UObject/GCObject.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

DECLARE_CYCLE_STAT(TEXT("NodeEvaluator Tick"), STAT_CCS_NodeEvaluator_Tick, STATGROUP_CCS);

namespace ComposableCameraNodeEvaluatorPrivate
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
}

// ---------------------------------------------------------------------------
// FComposableCameraNodePinBinder
// ---------------------------------------------------------------------------

int32 FComposableCameraNodePinBinder::ResolveValidatedInputOffset(
	FName PinName,
	EComposableCameraPinType ExpectedType,
	int32 ExpectedSize,
	const UScriptStruct* ExpectedStruct) const
{
	if (!DataBlock || RuntimeNodeIndex < 0 || PinName.IsNone())
	{
		return INDEX_NONE;
	}

	int32 Offset = INDEX_NONE;
	if (!DataBlock->ResolveEffectiveInputPinOffset(RuntimeNodeIndex, PinName, Offset) || Offset < 0)
	{
		return INDEX_NONE;
	}

	const FComposableCameraRuntimeDataBlock::FSlotShape* Shape = DataBlock->SlotShapes.Find(Offset);
	if (!Shape || Shape->PinType != ExpectedType)
	{
		return INDEX_NONE;
	}

	if (ExpectedType == EComposableCameraPinType::Struct)
	{
		if (!ExpectedStruct || Shape->StructType != ExpectedStruct)
		{
			return INDEX_NONE;
		}
		if (DataBlock->IsStructSlotOffset(Offset))
		{
			return DataBlock->TryGetStructSlot(Offset, ExpectedStruct) ? Offset : INDEX_NONE;
		}
	}

	if (Shape->Size != ExpectedSize || Offset + ExpectedSize > DataBlock->Storage.Num())
	{
		return INDEX_NONE;
	}
	return Offset;
}

int32 FComposableCameraNodePinBinder::ResolveValidatedOutputOffset(
	FName PinName,
	EComposableCameraPinType ExpectedType,
	int32 ExpectedSize,
	const UScriptStruct* ExpectedStruct) const
{
	if (!DataBlock || RuntimeNodeIndex < 0 || PinName.IsNone())
	{
		return INDEX_NONE;
	}

	const int32* FoundOffset = DataBlock->OutputPinOffsets.Find(FComposableCameraPinKey{ RuntimeNodeIndex, PinName });
	if (!FoundOffset || *FoundOffset < 0)
	{
		return INDEX_NONE;
	}

	const int32 Offset = *FoundOffset;
	const FComposableCameraRuntimeDataBlock::FSlotShape* Shape = DataBlock->SlotShapes.Find(Offset);
	if (!Shape || Shape->PinType != ExpectedType)
	{
		return INDEX_NONE;
	}

	if (ExpectedType == EComposableCameraPinType::Struct)
	{
		if (!ExpectedStruct || Shape->StructType != ExpectedStruct)
		{
			return INDEX_NONE;
		}
		if (DataBlock->IsStructSlotOffset(Offset))
		{
			return DataBlock->TryGetStructSlot(Offset, ExpectedStruct) ? Offset : INDEX_NONE;
		}
	}

	if (Shape->Size != ExpectedSize || Offset + ExpectedSize > DataBlock->Storage.Num())
	{
		return INDEX_NONE;
	}
	return Offset;
}

// ---------------------------------------------------------------------------
// FComposableCameraNodeEvaluator
// ---------------------------------------------------------------------------

void FComposableCameraNodeEvaluator::AssignIdentity(
	const UComposableCameraCameraNodeBase* InTemplateNode,
	FComposableCameraEvaluator* InOwningEvaluator,
	int32 InRuntimeNodeIndex,
	FComposableCameraRuntimeDataBlock* InExplicitDataBlock)
{
	TemplateNode = InTemplateNode;
	OwningEvaluator = InOwningEvaluator;
	ExplicitDataBlock = InExplicitDataBlock;
	RuntimeNodeIndex = InRuntimeNodeIndex;
#if CPUPROFILERTRACE_ENABLED
	CachedProfilerName = InTemplateNode ? InTemplateNode->GetClass()->GetName() : FString(TEXT("CameraNode"));
	CachedProfilerSpecId = 0;
#endif
}

void FComposableCameraNodeEvaluator::BindPins()
{
	FComposableCameraNodePinBinder Binder(GetDataBlock(), RuntimeNodeIndex);
	OnBindPins(Binder);
}

void FComposableCameraNodeEvaluator::Initialize()
{
	bHasHadFirstTick = false;
	BindPins();
	OnInitialize();
}

void FComposableCameraNodeEvaluator::Reset()
{
	bHasHadFirstTick = false;
	BindPins();
	OnReset();
}

void FComposableCameraNodeEvaluator::Tick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	SCOPE_CYCLE_COUNTER(STAT_CCS_NodeEvaluator_Tick);
	TRACE_CPUPROFILER_EVENT_SCOPE(CCS_NodeEvaluator_Tick);
#if CPUPROFILERTRACE_ENABLED
	FCpuProfilerTrace::FEventScope __NodeEvalScope(CachedProfilerSpecId, *CachedProfilerName, true, __FILE__, __LINE__);
#endif

	// Legacy UObject wrapper delegates straight to UComposableCameraCameraNodeBase::TickNode,
	// which handles its own aliasing snapshot, OnFirstTickNode, and debug pose recording.
	if (HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::IsLegacyUObjectWrapper))
	{
		OnTick(DeltaTime, CurrentPose, OutPose);
		return;
	}

	FComposableCameraPose InputPoseSnapshot;
	const FComposableCameraPose& SafeCurrentPose = (&CurrentPose == &OutPose)
		? (InputPoseSnapshot = CurrentPose)
		: CurrentPose;

	if (!bHasHadFirstTick)
	{
		bHasHadFirstTick = true;
		OnFirstTick();
	}

#if !UE_BUILD_SHIPPING
	DebugPoseBeforeTick = SafeCurrentPose;
	DebugPoseBeforeTick.ClearPostProcessSettings();
#endif

	OnTick(DeltaTime, SafeCurrentPose, OutPose);

#if !UE_BUILD_SHIPPING
	DebugPoseAfterTick = OutPose;
	DebugPoseAfterTick.ClearPostProcessSettings();
	bDebugWasTickedThisFrame = true;
#endif
}

void FComposableCameraNodeEvaluator::PreTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	FComposableCameraPose InputPoseSnapshot;
	const FComposableCameraPose& SafeCurrentPose = (&CurrentPose == &OutPose)
		? (InputPoseSnapshot = CurrentPose)
		: CurrentPose;
	OnPreTick(DeltaTime, SafeCurrentPose, OutPose);
}

void FComposableCameraNodeEvaluator::PostTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	FComposableCameraPose InputPoseSnapshot;
	const FComposableCameraPose& SafeCurrentPose = (&CurrentPose == &OutPose)
		? (InputPoseSnapshot = CurrentPose)
		: CurrentPose;
	OnPostTick(DeltaTime, SafeCurrentPose, OutPose);
}

void FComposableCameraNodeEvaluator::ExecuteBeginPlay()
{
	BindPins();
	OnExecuteBeginPlay();
}

void FComposableCameraNodeEvaluator::StopEvaluation()
{
	OnEvaluationStopped();
}

void FComposableCameraNodeEvaluator::Teardown()
{
	OnTeardown();
	InstancedSubobjectOverrides.Reset();
#if WITH_EDITOR
	LiveEditOverrideTemplate.Reset();
#endif
}

void FComposableCameraNodeEvaluator::AddReferencedObjects(FReferenceCollector& Collector)
{
	if (HasEvaluatorFlags(EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects))
	{
		OnAddReferencedObjects(Collector);
	}
}

void FComposableCameraNodeEvaluator::SetInstancedSubobjectOverride(FName PropertyName, const UObject* OverrideTemplate)
{
	if (PropertyName.IsNone())
	{
		return;
	}
	for (int32 Index = 0; Index < InstancedSubobjectOverrides.Num(); ++Index)
	{
		if (InstancedSubobjectOverrides[Index].Key == PropertyName)
		{
			if (OverrideTemplate)
			{
				InstancedSubobjectOverrides[Index].Value = OverrideTemplate;
			}
			else
			{
				InstancedSubobjectOverrides.RemoveAtSwap(Index, 1, EAllowShrinking::No);
			}
			return;
		}
	}
	if (OverrideTemplate)
	{
		InstancedSubobjectOverrides.Emplace(PropertyName, OverrideTemplate);
	}
}

void FComposableCameraNodeEvaluator::ClearInstancedSubobjectOverrides()
{
	InstancedSubobjectOverrides.Reset();
}

const UObject* FComposableCameraNodeEvaluator::FindInstancedSubobjectOverride(FName PropertyName) const
{
	for (const auto& Pair : InstancedSubobjectOverrides)
	{
		if (Pair.Key == PropertyName)
		{
			return Pair.Value.Get();
		}
	}
	return nullptr;
}

#if WITH_EDITOR
const UComposableCameraCameraNodeBase* FComposableCameraNodeEvaluator::GetEffectiveTemplateBase() const
{
	return LiveEditOverrideTemplate.IsValid() ? LiveEditOverrideTemplate.Get() : TemplateNode;
}

UComposableCameraCameraNodeBase* FComposableCameraNodeEvaluator::EnsureLiveEditOverrideTemplate()
{
	if (!LiveEditOverrideTemplate.IsValid() && TemplateNode)
	{
		UComposableCameraCameraNodeBase* Cloned =
			DuplicateObject<UComposableCameraCameraNodeBase>(TemplateNode, GetTransientPackage());
		if (Cloned)
		{
			Cloned->SetFlags(RF_Transient);
			Cloned->ClearFlags(RF_Public | RF_Standalone | RF_Transactional);
			LiveEditOverrideTemplate.Reset(Cloned);
		}
	}
	return LiveEditOverrideTemplate.Get();
}

void FComposableCameraNodeEvaluator::ClearLiveEditOverrideTemplate()
{
	LiveEditOverrideTemplate.Reset();
}
#endif

UClass* FComposableCameraNodeEvaluator::GetNodeClass() const
{
	return TemplateNode ? TemplateNode->GetClass() : nullptr;
}

UWorld* FComposableCameraNodeEvaluator::GetWorld() const
{
	return OwningEvaluator ? OwningEvaluator->GetWorld() : nullptr;
}

AComposableCameraPlayerCameraManager* FComposableCameraNodeEvaluator::GetOwningPlayerCameraManager() const
{
	return OwningEvaluator ? OwningEvaluator->GetOwningPlayerCameraManager() : nullptr;
}

UComposableCameraInstance* FComposableCameraNodeEvaluator::GetOwningCamera() const
{
	return OwningEvaluator ? OwningEvaluator->GetOwningCameraInstance() : nullptr;
}

const UObject* FComposableCameraNodeEvaluator::GetEvaluationContextOwner() const
{
	if (OwningEvaluator)
	{
		if (const UObject* CtxOwner = OwningEvaluator->GetContextOwner())
		{
			return CtxOwner;
		}
	}
	return TemplateNode ? TemplateNode->GetOuter() : nullptr;
}

FComposableCameraRuntimeDataBlock* FComposableCameraNodeEvaluator::GetDataBlock() const
{
	if (ExplicitDataBlock)
	{
		return ExplicitDataBlock;
	}
	return OwningEvaluator ? OwningEvaluator->OwnedRuntimeDataBlock.Get() : nullptr;
}

FComposableCameraPose FComposableCameraNodeEvaluator::GetEvaluatedCameraPose() const
{
	return OwningEvaluator ? OwningEvaluator->CameraPose : FComposableCameraPose{};
}

void FComposableCameraNodeEvaluator::SetEvaluatedCameraPosePosition(const FVector& NewPosition) const
{
	if (OwningEvaluator)
	{
		OwningEvaluator->CameraPose.Position = NewPosition;
	}
}

bool FComposableCameraNodeEvaluator::SetEvaluatedInitialRotation(const FRotator& TargetRotation) const
{
	if (OwningEvaluator)
	{
		OwningEvaluator->CameraPose.Rotation = TargetRotation;
		OwningEvaluator->LastFrameCameraPose.Rotation = TargetRotation;
		return true;
	}
	return false;
}

void FComposableCameraNodeEvaluator::SetLastTickFramingFailed(bool bFailed) const
{
	if (OwningEvaluator)
	{
		OwningEvaluator->bLastTickFramingFailed = bFailed;
	}
}

FComposableCameraLensViewConfig FComposableCameraNodeEvaluator::GetLensViewConfig() const
{
	return OwningEvaluator ? OwningEvaluator->LensViewConfig : FComposableCameraLensViewConfig{};
}

void FComposableCameraNodeEvaluator::SetLensViewConfig(const FComposableCameraLensViewConfig& InConfig) const
{
	if (OwningEvaluator)
	{
		OwningEvaluator->LensViewConfig = InConfig;
	}
}

FGameplayTagContainer FComposableCameraNodeEvaluator::GetOwningCameraTags() const
{
	return OwningEvaluator ? OwningEvaluator->CameraTags : FGameplayTagContainer();
}

// ---------------------------------------------------------------------------
// FLegacyUObjectCameraNodeEvaluator
// ---------------------------------------------------------------------------

FLegacyUObjectCameraNodeEvaluator::FLegacyUObjectCameraNodeEvaluator(
	const UComposableCameraCameraNodeBase* InTemplate,
	UObject* InOuter,
	bool bWrapExistingInPlace)
{
	EComposableCameraNodeEvaluatorFlags Flags =
		EComposableCameraNodeEvaluatorFlags::NeedsAddReferencedObjects
		| EComposableCameraNodeEvaluatorFlags::IsLegacyUObjectWrapper;

	if (InTemplate)
	{
		if (bWrapExistingInPlace)
		{
			RuntimeInstance = const_cast<UComposableCameraCameraNodeBase*>(InTemplate);
			bOwnsClonedInstance = false;
		}
		else
		{
			UObject* EffectiveOuter = InOuter ? InOuter : GetTransientPackage();
			const FName DesiredName = !FindObjectFast<UObject>(EffectiveOuter, InTemplate->GetFName())
				? InTemplate->GetFName()
				: MakeUniqueObjectName(EffectiveOuter, InTemplate->GetClass(), InTemplate->GetFName());
			RuntimeInstance = DuplicateObject<UComposableCameraCameraNodeBase>(InTemplate, EffectiveOuter, DesiredName);
			bOwnsClonedInstance = true;
		}

		if (RuntimeInstance)
		{
			if (RuntimeInstance->WantsPreTick())
			{
				Flags |= EComposableCameraNodeEvaluatorFlags::WantsPreTick;
			}
			if (RuntimeInstance->WantsPostTick())
			{
				Flags |= EComposableCameraNodeEvaluatorFlags::WantsPostTick;
			}
		}
	}

	SetEvaluatorFlags(Flags);
}

void FLegacyUObjectCameraNodeEvaluator::OnBindPins(const FComposableCameraNodePinBinder& Binder)
{
	if (!RuntimeInstance)
	{
		return;
	}

	FComposableCameraRuntimeDataBlock* DataBlock = GetDataBlock();
	if (DataBlock && RuntimeNodeIndex >= 0)
	{
		RuntimeInstance->SetRuntimeDataBlock(DataBlock, RuntimeNodeIndex);
		if (OwningEvaluator && OwningEvaluator->CompiledLayout.IsValid())
		{
			const FComposableCameraCompiledLayout& Layout = *OwningEvaluator->CompiledLayout;
			RuntimeInstance->SetCompiledPinSlices(
				Layout.GetPinCopyOpsForNode(RuntimeNodeIndex),
				Layout.GetOutputPinsForNode(RuntimeNodeIndex));
		}
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnInitialize()
{
	if (!RuntimeInstance)
	{
		return;
	}
	RuntimeInstance->InitializeForEvaluator(
		OwningEvaluator,
		GetOwningCamera(),
		GetOwningPlayerCameraManager());
#if !UE_BUILD_SHIPPING
	bDebugWasTickedThisFrame = false;
#endif
}

void FLegacyUObjectCameraNodeEvaluator::OnRestoreBaseline()
{
	if (RuntimeInstance && TemplateNode && bOwnsClonedInstance)
	{
		const UClass* StopAtClass = RuntimeInstance->IsA<UComposableCameraComputeNodeBase>()
			? UComposableCameraComputeNodeBase::StaticClass()
			: UComposableCameraCameraNodeBase::StaticClass();
		ComposableCameraNodeEvaluatorPrivate::ResetAuthoredPropertiesInPlace(RuntimeInstance, TemplateNode, StopAtClass);
		RuntimeInstance->ClearModifierOverrideFieldOffsets();
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnReset()
{
	OnRestoreBaseline();
	OnInitialize();
}

void FLegacyUObjectCameraNodeEvaluator::OnTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	if (!RuntimeInstance)
	{
		return;
	}
	RuntimeInstance->TickNode(DeltaTime, CurrentPose, OutPose);
#if !UE_BUILD_SHIPPING
	DebugPoseBeforeTick = RuntimeInstance->DebugPoseBeforeTick;
	DebugPoseAfterTick = RuntimeInstance->DebugPoseAfterTick;
	bDebugWasTickedThisFrame = RuntimeInstance->bDebugWasTickedThisFrame;
#endif
}

void FLegacyUObjectCameraNodeEvaluator::OnPreTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	if (RuntimeInstance)
	{
		RuntimeInstance->OnPreTick(DeltaTime, CurrentPose, OutPose);
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnPostTick(
	float DeltaTime,
	const FComposableCameraPose& CurrentPose,
	FComposableCameraPose& OutPose)
{
	if (RuntimeInstance)
	{
		RuntimeInstance->OnPostTick(DeltaTime, CurrentPose, OutPose);
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnExecuteBeginPlay()
{
	if (UComposableCameraComputeNodeBase* ComputeNode = Cast<UComposableCameraComputeNodeBase>(RuntimeInstance))
	{
		if (ComputeNode->ShouldAutoResolveInputPins())
		{
			ComputeNode->ResolveAllInputPins();
		}
		ComputeNode->ExecuteBeginPlay();
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnEvaluationStopped()
{
	if (IsValid(RuntimeInstance))
	{
		RuntimeInstance->OnEvaluationStopped();
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnTeardown()
{
	if (IsValid(RuntimeInstance))
	{
		RuntimeInstance->OnTeardown();
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnAddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObject(RuntimeInstance);
}

#if !UE_BUILD_SHIPPING
void FLegacyUObjectCameraNodeEvaluator::OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool bViewerIsOutsideCamera) const
{
	if (RuntimeInstance)
	{
		RuntimeInstance->DrawNodeDebug(Draw, bViewerIsOutsideCamera);
	}
}

void FLegacyUObjectCameraNodeEvaluator::OnDrawDebug2D(UCanvas* Canvas, APlayerController* PC) const
{
	if (RuntimeInstance)
	{
		RuntimeInstance->DrawNodeDebug2D(Canvas, PC);
	}
}
#endif
