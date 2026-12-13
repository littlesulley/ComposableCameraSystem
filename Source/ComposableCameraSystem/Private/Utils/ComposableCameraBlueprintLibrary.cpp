// Copyright 2026 Sulley. All Rights Reserved.

#include "Utils/ComposableCameraBlueprintLibrary.h"

#include "Actions/ComposableCameraActionBase.h"
#include "AsyncActions/AsyncPlayCutsceneSequence.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Engine/DataTable.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Kismet/GameplayStatics.h"
#include "Misc/ScopeExit.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Patches/ComposableCameraPatchManager.h"
#include "UObject/FieldPath.h"
#include "UObject/FieldPathProperty.h"
#include "UObject/Script.h"
#include "UObject/ScriptInterface.h"
#include "UObject/SoftObjectPtr.h"
#include "UObject/Stack.h"
#include "UObject/StructOnScope.h"
#include "UObject/TextProperty.h"
#include "UObject/UnrealType.h"

UComposableCameraInstance* UComposableCameraBlueprintLibrary::ActivateComposableCameraFromTypeAsset(
	const UObject* WorldContextObject,
	int32 PlayerIndex,
	UComposableCameraTypeAsset* CameraTypeAsset,
	FName ContextName,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	FComposableCameraParameterBlock Parameters,
	FComposableCameraActivateParams ActivationParams)
{
	AComposableCameraPlayerCameraManager* PCM = GetComposableCameraPlayerCameraManager(WorldContextObject, PlayerIndex);
	if (PCM && CameraTypeAsset)
	{
		return PCM->ActivateNewCameraFromTypeAsset(
			CameraTypeAsset, TransitionOverride, ActivationParams, Parameters, ContextName);
	}

	return nullptr;
}

UAsyncPlayCutsceneSequence* UComposableCameraBlueprintLibrary::PlayCutsceneSequence(
	UObject* WorldContextObject,
	ULevelSequence* InLevelSequence,
	FName ContextName,
	UComposableCameraTransitionDataAsset* EnterTransition,
	FMovieSceneSequencePlaybackSettings PlaybackSettings)
{
	return UAsyncPlayCutsceneSequence::Create(
		WorldContextObject, InLevelSequence, ContextName, EnterTransition, PlaybackSettings);
}

UComposableCameraInstance* UComposableCameraBlueprintLibrary::ActivateComposableCameraFromDataTable(
	const UObject* WorldContextObject,
	int32 PlayerIndex,
	UDataTable* DataTable,
	FName RowName,
	FComposableCameraParameterBlock OverrideParameters)
{
	if (!DataTable)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ActivateComposableCameraFromDataTable: DataTable is null."));
		return nullptr;
	}

	if (!DataTable->GetRowStruct() || !DataTable->GetRowStruct()->IsChildOf(FComposableCameraParameterTableRow::StaticStruct()))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ActivateComposableCameraFromDataTable: DataTable '%s' has row struct '%s', expected FComposableCameraParameterTableRow or a derived struct."),
			*DataTable->GetName(),
			DataTable->GetRowStruct() ? *DataTable->GetRowStruct()->GetName() : TEXT("null"));
		return nullptr;
	}

	const FComposableCameraParameterTableRow* Row = DataTable->FindRow<FComposableCameraParameterTableRow>(
		RowName, TEXT("ActivateComposableCameraFromDataTable"));
	if (!Row)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ActivateComposableCameraFromDataTable: Row '%s' not found in DataTable '%s'."),
			*RowName.ToString(), *DataTable->GetName());
		return nullptr;
	}

	// Sync-load the camera type. DataTable paths are by definition synchronous
	// (we're inside a BP call) - callers that want async loading should use the
	// streamable manager directly and then call ActivateComposableCameraFromTypeAsset.
	UComposableCameraTypeAsset* TypeAsset = Row->CameraType.LoadSynchronous();
	if (!TypeAsset)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ActivateComposableCameraFromDataTable: Row '%s' has no valid CameraType."),
			*RowName.ToString());
		return nullptr;
	}

	FComposableCameraParameterBlock Params;
	const FString SourceDescription = FString::Printf(
		TEXT("DataTable '%s' row '%s'"),
		*DataTable->GetName(),
		*RowName.ToString());
	Row->BuildParameterBlock(*TypeAsset, Params, SourceDescription);

	// Merge per-call-site overrides on top of the row-parsed values. An override
	// entry for a given name replaces the row value entirely - this is how the
	// K2 node's "Add Override Pin" feature works: the row provides the base
	// configuration, and the override block carries per-call-site adjustments.
	for (TPair<FName, FComposableCameraParameterValue>& Entry : OverrideParameters.Values)
	{
		Params.StoreValue(Entry.Key, MoveTemp(Entry.Value));
	}
	for (TPair<FName, FInstancedStruct>& Entry : OverrideParameters.StructValues)
	{
		// SetStruct clears any same-name entry in Params.{Values, ActorValues,
		// ObjectValues, DelegateValues} as a side effect, so a row's POD entry
		// for the same name (left over from string parsing) is correctly
		// overridden by the K2 caller's struct value. Move semantics cannot
		// be used directly here because SetStruct copies via InitializeAs.
		if (Entry.Value.IsValid())
		{
			Params.SetStruct(Entry.Key, Entry.Value.GetScriptStruct(), Entry.Value.GetMemory());
		}
	}
	for (TPair<FName, FScriptDelegate>& Entry : OverrideParameters.DelegateValues)
	{
		// Route through SetDelegate so any same-name POD / actor / object /
		// struct entry left over from row parsing gets cleared. The previous
		// raw `.Add` left those parallel-map entries live, so a downstream
		// HasValue / Get<T> by name could read a stale value that the row
		// authored before the delegate override took effect.
		Params.SetDelegate(Entry.Key, Entry.Value);
	}

	// Resolve the transition override. Sync-load only if a path is set so we
	// don't stall on a null slot.
	UComposableCameraTransitionDataAsset* TransitionOverride = nullptr;
	if (!Row->TransitionOverride.IsNull())
	{
		TransitionOverride = Row->TransitionOverride.LoadSynchronous();
	}

	return ActivateComposableCameraFromTypeAsset(
		WorldContextObject,
		PlayerIndex,
		TypeAsset,
		Row->ContextName,
		TransitionOverride,
		Params,
		Row->ActivationParams);
}

namespace
{
	AComposableCameraPlayerCameraManager* ResolvePCMOrPlayerZero(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* ExplicitPCM,
		const TCHAR* CallerName)
	{
		if (ExplicitPCM)
		{
			return ExplicitPCM;
		}
		if (!WorldContextObject)
		{
			return nullptr;
		}
		APlayerController* PC = UGameplayStatics::GetPlayerController(WorldContextObject, 0);
		if (!PC || !PC->PlayerCameraManager)
		{
			return nullptr;
		}
		if (AComposableCameraPlayerCameraManager* CastPCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager))
		{
			return CastPCM;
		}
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("%s: Player 0's PlayerCameraManager is '%s', not AComposableCameraPlayerCameraManager. Configure PlayerCameraManagerClass = AComposableCameraPlayerCameraManager on your PlayerController."),
			CallerName,
			*PC->PlayerCameraManager->GetClass()->GetName());
		return nullptr;
	}
}

void UComposableCameraBlueprintLibrary::TerminateCurrentCamera(
	const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	FComposableCameraActivateParams ActivationParams)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("TerminateCurrentCamera")))
	{
		PCM->TerminateCurrentCamera(TransitionOverride, ActivationParams);
	}
}

void UComposableCameraBlueprintLibrary::PopCameraContext(
	const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	FName ContextName,
	UComposableCameraTransitionDataAsset* TransitionOverride,
	FComposableCameraActivateParams ActivationParams)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("PopCameraContext")))
	{
		PCM->PopCameraContext(ContextName, TransitionOverride, ActivationParams);
	}
}

int32 UComposableCameraBlueprintLibrary::GetCameraContextStackDepth(
	const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("GetCameraContextStackDepth")))
	{
		return PCM->GetContextStackDepth();
	}
	return 0;
}

FName UComposableCameraBlueprintLibrary::GetActiveContextName(
	const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("GetActiveContextName")))
	{
		return PCM->GetActiveContextName();
	}
	return NAME_None;
}

void UComposableCameraBlueprintLibrary::AddModifier(const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager, UComposableCameraNodeModifierDataAsset* ModifierAsset)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("AddModifier")))
	{
		PCM->AddModifier(ModifierAsset);
	}
}

void UComposableCameraBlueprintLibrary::RemoveModifier(const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager, UComposableCameraNodeModifierDataAsset* ModifierAsset)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("RemoveModifier")))
	{
		PCM->RemoveModifier(ModifierAsset);
	}
}

UComposableCameraActionBase* UComposableCameraBlueprintLibrary::AddAction(const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager, TSubclassOf<UComposableCameraActionBase> ActionClass, bool bOnlyForCurrentCamera)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("AddAction")))
	{
		return PCM->AddCameraAction(ActionClass, bOnlyForCurrentCamera);
	}

	return nullptr;
}

UComposableCameraActionBase* UComposableCameraBlueprintLibrary::AddActionFromAsset(
	const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager,
	UComposableCameraActionTypeAsset* ActionAsset,
	bool bOnlyForCurrentCamera,
	const FComposableCameraParameterBlock& Parameters)
{
	AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("AddActionFromAsset"));
	return PCM
		? PCM->AddCameraActionFromAsset(ActionAsset, Parameters, bOnlyForCurrentCamera)
		: nullptr;
}

void UComposableCameraBlueprintLibrary::RemoveActionInstance(
	UComposableCameraActionBase* Action)
{
	if (IsValid(Action) && IsValid(Action->PlayerCameraManager))
	{
		Action->PlayerCameraManager->RemoveCameraAction(Action);
	}
}

void UComposableCameraBlueprintLibrary::ExpireAction(const UObject* WorldContextObject,
	AComposableCameraPlayerCameraManager* PlayerCameraManager, TSubclassOf<UComposableCameraActionBase> ActionClass)
{
	if (AComposableCameraPlayerCameraManager* PCM = ResolvePCMOrPlayerZero(WorldContextObject, PlayerCameraManager, TEXT("ExpireAction")))
	{
		PCM->ExpireCameraAction(ActionClass);
	}
}

AComposableCameraPlayerCameraManager* UComposableCameraBlueprintLibrary::GetComposableCameraPlayerCameraManager(
	const UObject* WorldContextObject, int Index)
{
	APlayerController* PC = UGameplayStatics::GetPlayerController(WorldContextObject, Index);
	if (!PC || !PC->PlayerCameraManager)
	{
		return nullptr;
	}
	if (AComposableCameraPlayerCameraManager* CastPCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager))
	{
		return CastPCM;
	}
	UE_LOG(LogComposableCameraSystem, Warning,
		TEXT("GetComposableCameraPlayerCameraManager: Player %d's PlayerCameraManager is '%s', not AComposableCameraPlayerCameraManager. Configure PlayerCameraManagerClass = AComposableCameraPlayerCameraManager on your PlayerController."),
		Index,
		*PC->PlayerCameraManager->GetClass()->GetName());
	return nullptr;
}

FVector UComposableCameraBlueprintLibrary::MakeLiteralVector(FVector Value)
{
	return Value;
}

FVector4 UComposableCameraBlueprintLibrary::MakeLiteralVector4(FVector4 Value)
{
	return Value;
}

FVector2D UComposableCameraBlueprintLibrary::MakeLiteralVector2D(FVector2D Value)
{
	return Value;
}

FRotator UComposableCameraBlueprintLibrary::MakeLiteralRotator(FRotator Value)
{
	return Value;
}

FTransform UComposableCameraBlueprintLibrary::MakeLiteralTransform(FTransform Value)
{
	return Value;
}

UObject* UComposableCameraBlueprintLibrary::MakeLiteralObject(UObject* Value)
{
	return Value;
}

FName UComposableCameraBlueprintLibrary::MakeLiteralName(FName Value)
{
	return Value;
}

uint8 UComposableCameraBlueprintLibrary::MakeLiteralByte(uint8 Value)
{
	return Value;
}

//  Typed Parameter Block Setters 
//
// Thin wrappers over the FComposableCameraParameterBlock typed setters.
// K2 ExpandNode dispatches to these per pin type instead of routing every
// pin through the wildcard SetParameterBlockValue, sidestepping the UE 5.6
// BP wildcard bug for pin-default struct literals (see TechDoc.md 7.2).

void UComposableCameraBlueprintLibrary::ResetParameterBlock(
	FComposableCameraParameterBlock& ParameterBlock)
{
	ParameterBlock.Reset();
}

void UComposableCameraBlueprintLibrary::SetParameterBlockBool(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, bool Value)
{
	ParameterBlock.SetBool(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockInt32(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, int32 Value)
{
	ParameterBlock.SetInt32(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockFloat(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, float Value)
{
	ParameterBlock.SetFloat(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockDouble(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, double Value)
{
	ParameterBlock.SetDouble(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockName(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FName Value)
{
	ParameterBlock.SetName(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockVector2D(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector2D Value)
{
	FComposableCameraParameterValue Entry;
	Entry.Set<FVector2D>(EComposableCameraPinType::Vector2D, Value);
	ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
}

void UComposableCameraBlueprintLibrary::SetParameterBlockVector(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector Value)
{
	ParameterBlock.SetVector(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockVector4(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector4 Value)
{
	FComposableCameraParameterValue Entry;
	Entry.Set<FVector4>(EComposableCameraPinType::Vector4, Value);
	ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
}

void UComposableCameraBlueprintLibrary::SetParameterBlockRotator(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FRotator Value)
{
	ParameterBlock.SetRotator(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockTransform(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FTransform Value)
{
	ParameterBlock.SetTransform(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockFloatInterval(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FFloatInterval Value)
{
	FComposableCameraParameterValue Entry;
	Entry.Set<FFloatInterval>(EComposableCameraPinType::Struct, Value);
	ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
}

void UComposableCameraBlueprintLibrary::SetParameterBlockActor(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, AActor* Value)
{
	ParameterBlock.SetActor(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockObject(
	FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, UObject* Value)
{
	ParameterBlock.SetObject(ParameterName, Value);
}

void UComposableCameraBlueprintLibrary::SetParameterBlockStructFromString(
	FComposableCameraParameterBlock& ParameterBlock,
	FName ParameterName,
	UScriptStruct* StructType,
	const FString& ValueString)
{
	if (!StructType)
	{
		ParameterBlock.RemoveValue(ParameterName);
		return;
	}

	if (ValueString.IsEmpty())
	{
		const int32 Size = StructType->GetStructureSize();
		if (Size <= 0)
		{
			ParameterBlock.RemoveValue(ParameterName);
			return;
		}
		if (IsBytewiseSafeStruct(StructType))
		{
			const uint32 Alignment = FMath::Max<uint32>(16u, static_cast<uint32>(StructType->GetMinAlignment()));
			void* TempMemory = FMemory::Malloc(Size, Alignment);
			FMemory::Memzero(TempMemory, Size);
			StructType->InitializeStruct(TempMemory);

			FComposableCameraParameterValue Entry;
			Entry.PinType = EComposableCameraPinType::Struct;
			Entry.StructType = StructType;
			Entry.Data.SetNumUninitialized(Size);
			FMemory::Memcpy(Entry.Data.GetData(), TempMemory, Size);

			StructType->DestroyStruct(TempMemory);
			FMemory::Free(TempMemory);
			ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
		}
		else
		{
			FInstancedStruct Slot;
			Slot.InitializeAs(StructType);
			ParameterBlock.SetStruct(ParameterName, StructType, Slot.GetMemory());
		}
		return;
	}

	FString ParseError;
	if (!FComposableCameraParameterBlock::ApplyStringValue(
		ParameterBlock,
		ParameterName,
		EComposableCameraPinType::Struct,
		StructType,
		nullptr,
		ValueString,
		&ParseError))
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("SetParameterBlockStructFromString: failed to parse '%s' for parameter '%s' (%s): %s"),
			*ValueString, *ParameterName.ToString(), *StructType->GetName(), *ParseError);
	}
}

//  Camera Patch

namespace
{
	// Shared drill helper: PCM->ContextStack -> (ActiveDirector | named-context Director)
	// ->PatchManager. NAME_None on ContextName means "active context", matching
	// AddModifier / AddCameraAction's implicit targeting. A non-None name that
	// isn't currently on the stack returns nullptr - the BP entry points log
	// and fail the activation.
	UComposableCameraPatchManager* ResolvePatchManager(
		AComposableCameraPlayerCameraManager* PCM, FName ContextName)
	{
		if (!PCM)
		{
			return nullptr;
		}
		const UComposableCameraContextStack* Stack = PCM->GetContextStack();
		if (!Stack)
		{
			return nullptr;
		}
		UComposableCameraDirector* Director = ContextName.IsNone()
			? Stack->GetActiveDirector()
			: Stack->GetDirectorForContext(ContextName);
		return Director ? Director->GetPatchManager() : nullptr;
	}
}

UComposableCameraPatchHandle* UComposableCameraBlueprintLibrary::AddCameraPatch(
	const UObject* WorldContextObject,
	int32 PlayerIndex,
	UComposableCameraPatchTypeAsset* PatchAsset,
	FName ContextName,
	FComposableCameraPatchActivateParams Params,
	FComposableCameraParameterBlock Parameters)
{
	if (!PatchAsset)
	{
		return nullptr;
	}
	AComposableCameraPlayerCameraManager* PlayerCameraManager =
		GetComposableCameraPlayerCameraManager(WorldContextObject, PlayerIndex);
	UComposableCameraPatchManager* Manager = ResolvePatchManager(PlayerCameraManager, ContextName);
	if (!Manager)
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("AddCameraPatch: no PatchManager reachable (PlayerIndex=%d, ContextName='%s'). "
			     "Either the player has no PCM, or the named context is not on the stack."),
			PlayerIndex,
			ContextName.IsNone() ? TEXT("<active>") : *ContextName.ToString());
		return nullptr;
	}
	return Manager->AddPatch(PatchAsset, Params, Parameters);
}

void UComposableCameraBlueprintLibrary::RequestCameraPatchThisFrame(
	const UObject* WorldContextObject,
	int32 PlayerIndex,
	UComposableCameraPatchTypeAsset* PatchAsset,
	FName ContextName,
	bool bGlobalPatch,
	FComposableCameraPatchActivateParams Params,
	FComposableCameraParameterBlock Parameters)
{
	if (!PatchAsset)
	{
		return;
	}
	AComposableCameraPlayerCameraManager* PlayerCameraManager =
		GetComposableCameraPlayerCameraManager(WorldContextObject, PlayerIndex);
	if (!PlayerCameraManager)
	{
		return;
	}
	UComposableCameraPatchManager* Manager = bGlobalPatch
		? PlayerCameraManager->GetGlobalPatchManager()
		: ResolvePatchManager(PlayerCameraManager, ContextName);
	if (!Manager)
	{
		return;
	}
	Manager->RequestPatchThisFrame(PatchAsset, Params, Parameters);
}

float UComposableCameraBlueprintLibrary::ComputeWorldCameraPatchAttenuation(
	FVector Epicenter,
	FVector ListenerLocation,
	float InnerRadius,
	float OuterRadius,
	float Falloff)
{
	const float SafeInner = FMath::IsFinite(InnerRadius) ? FMath::Max(0.f, InnerRadius) : 0.f;
	const float SafeOuter = FMath::IsFinite(OuterRadius) ? FMath::Max(0.f, OuterRadius) : 0.f;
	const float SafeFalloff = FMath::IsFinite(Falloff) ? FMath::Max(0.f, Falloff) : 1.f;

	if (SafeOuter <= 0.f)
	{
		return 0.f;
	}

	// The outer boundary wins even for equal or accidentally reversed radii.
	const double DistSquared = FVector::DistSquared(Epicenter, ListenerLocation);
	if (!FMath::IsFinite(DistSquared) || DistSquared >= FMath::Square(static_cast<double>(SafeOuter)))
	{
		return 0.f;
	}
	if (DistSquared <= FMath::Square(static_cast<double>(SafeInner)))
	{
		return 1.f;
	}

	const double Dist = FMath::Sqrt(DistSquared);
	const float Normalized = static_cast<float>((static_cast<double>(SafeOuter) - Dist) / static_cast<double>(SafeOuter - SafeInner));
	const float Clamped = FMath::Clamp(Normalized, 0.f, 1.f);
	return (SafeFalloff <= 0.f) ? 1.f : FMath::Pow(Clamped, SafeFalloff);
}

int32 UComposableCameraBlueprintLibrary::AddWorldCameraPatch(
	const UObject* WorldContextObject,
	UComposableCameraPatchTypeAsset* PatchAsset,
	FVector Epicenter,
	float InnerRadius,
	float OuterRadius,
	float Falloff,
	bool bOrientTowardsEpicenter,
	FComposableCameraPatchActivateParams Params,
	FComposableCameraParameterBlock Parameters)
{
	return AddWorldCameraPatchWithHandles(
		WorldContextObject,
		PatchAsset,
		Epicenter,
		InnerRadius,
		OuterRadius,
		Falloff,
		bOrientTowardsEpicenter,
		Params,
		Parameters,
		/*OutSpawnedHandles=*/nullptr);
}

int32 UComposableCameraBlueprintLibrary::AddWorldCameraPatchAndGetHandles(
	const UObject* WorldContextObject,
	UComposableCameraPatchTypeAsset* PatchAsset,
	FVector Epicenter,
	float InnerRadius,
	float OuterRadius,
	float Falloff,
	bool bOrientTowardsEpicenter,
	FComposableCameraPatchActivateParams Params,
	FComposableCameraParameterBlock Parameters,
	TArray<UComposableCameraPatchHandle*>& PatchHandles)
{
	return AddWorldCameraPatchWithHandles(WorldContextObject, PatchAsset, Epicenter,
		InnerRadius, OuterRadius, Falloff, bOrientTowardsEpicenter, Params, Parameters, &PatchHandles);
}

int32 UComposableCameraBlueprintLibrary::AddWorldCameraPatchWithHandles(
	const UObject* WorldContextObject,
	UComposableCameraPatchTypeAsset* PatchAsset,
	const FVector& Epicenter,
	float InnerRadius,
	float OuterRadius,
	float Falloff,
	bool bOrientTowardsEpicenter,
	const FComposableCameraPatchActivateParams& Params,
	const FComposableCameraParameterBlock& Parameters,
	TArray<UComposableCameraPatchHandle*>* OutSpawnedHandles)
{
	if (OutSpawnedHandles)
	{
		OutSpawnedHandles->Reset();
	}
	if (!WorldContextObject || !PatchAsset)
	{
		return 0;
	}
	UWorld* World = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	if (!World)
	{
		return 0;
	}

	const float BaseScale = FMath::IsFinite(Params.Scale) ? FMath::Max(0.f, Params.Scale) : 1.f;
	if (BaseScale <= UE_KINDA_SMALL_NUMBER)
	{
		return 0;
	}

	int32 AffectedCount = 0;
	for (FConstPlayerControllerIterator It = World->GetPlayerControllerIterator(); It; ++It)
	{
		const APlayerController* PC = It->Get();
		if (!PC || !PC->IsLocalController())
		{
			continue;
		}
		AComposableCameraPlayerCameraManager* PCM = Cast<AComposableCameraPlayerCameraManager>(PC->PlayerCameraManager);
		if (!PCM)
		{
			continue;
		}
		UComposableCameraPatchManager* GlobalMgr = PCM->GetGlobalPatchManager();
		if (!GlobalMgr)
		{
			continue;
		}

		const FVector CamLoc = PCM->GetCameraLocation();
		const float Attenuation = ComputeWorldCameraPatchAttenuation(Epicenter, CamLoc, InnerRadius, OuterRadius, Falloff);
		const float EffectiveScale = BaseScale * Attenuation;
		if (EffectiveScale <= UE_KINDA_SMALL_NUMBER)
		{
			continue;
		}

		FComposableCameraPatchActivateParams PlayerParams = Params;
		// The initial sample gates admission. Apply samples again at the current view
		// position, so keep the unattenuated scale for every accepted listener.
		PlayerParams.Scale = BaseScale;
		if (bOrientTowardsEpicenter)
		{
			const FVector FromEpicenter = CamLoc - Epicenter;
			if (!FromEpicenter.IsNearlyZero(UE_KINDA_SMALL_NUMBER))
			{
				PlayerParams.bOverridePlaySpace = true;
				PlayerParams.UserPlaySpaceRotation = FromEpicenter.Rotation();
			}
		}

		if (UComposableCameraPatchHandle* Handle = GlobalMgr->AddPatch(PatchAsset, PlayerParams, Parameters);
			Handle && !Handle->WasRequestIgnored())
		{
			UComposableCameraPatchInstance* Instance = Handle->GetInstance();
			if (!Instance)
			{
				continue;
			}
			Instance->WorldPatch = FComposableCameraWorldPatchState{
				Epicenter, InnerRadius, OuterRadius, Falloff, bOrientTowardsEpicenter, Attenuation };
			++AffectedCount;
			if (OutSpawnedHandles)
			{
				OutSpawnedHandles->Add(Handle);
			}
		}
	}

	return AffectedCount;
}

void UComposableCameraBlueprintLibrary::ExpireCameraPatch(
	UComposableCameraPatchHandle* Handle, float ExitDurationOverride)
{
	if (!Handle)
	{
		return;
	}
	UComposableCameraPatchInstance* Instance = Handle->GetInstance();
	if (!Instance)
	{
		return;
	}
	// PatchManager is the instance's outer (NewObject<...>(this) in AddPatch).
	UComposableCameraPatchManager* Manager = Instance->GetTypedOuter<UComposableCameraPatchManager>();
	if (!Manager)
	{
		return;
	}
	Manager->ExpirePatch(Handle, ExitDurationOverride);
}

void UComposableCameraBlueprintLibrary::ExpireWorldCameraPatch(
	const TArray<UComposableCameraPatchHandle*>& PatchHandles, float ExitDurationOverride)
{
	for (UComposableCameraPatchHandle* Handle : PatchHandles)
	{
		if (!IsValid(Handle) || Handle->WasRequestIgnored())
		{
			continue;
		}
		// A restart by an ordinary global patch can reuse a formerly spatial instance.
		const UComposableCameraPatchInstance* Instance = Handle->GetInstance();
		if (Instance && Instance->WorldPatch.IsSet())
		{
			ExpireCameraPatch(Handle, ExitDurationOverride);
		}
	}
}

void UComposableCameraBlueprintLibrary::ExpireAllPatchesOnContext(
	const UObject* WorldContextObject,
	int32 PlayerIndex,
	FName ContextName,
	float ExitDurationOverride)
{
	AComposableCameraPlayerCameraManager* PlayerCameraManager =
		GetComposableCameraPlayerCameraManager(WorldContextObject, PlayerIndex);
	UComposableCameraPatchManager* Manager = ResolvePatchManager(PlayerCameraManager, ContextName);
	if (!Manager)
	{
		// Quiet on the "no patches anywhere yet" path (Manager not yet built),
		// but log when the context name was an explicit miss - that's likely
		// a typo or a stale context reference.
		if (!ContextName.IsNone())
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("ExpireAllPatchesOnContext: context '%s' not on the stack (PlayerIndex=%d)."),
				*ContextName.ToString(), PlayerIndex);
		}
		return;
	}
	Manager->ExpireAll(ExitDurationOverride);
}

bool UComposableCameraBlueprintLibrary::IsPatchActive(const UComposableCameraPatchHandle* Handle)
{
	return Handle && Handle->IsActive();
}

EComposableCameraPatchPhase UComposableCameraBlueprintLibrary::GetPatchPhase(
	const UComposableCameraPatchHandle* Handle)
{
	return Handle ? Handle->GetPhase() : EComposableCameraPatchPhase::Expired;
}

float UComposableCameraBlueprintLibrary::GetPatchAlpha(const UComposableCameraPatchHandle* Handle)
{
	return Handle ? Handle->GetAlpha() : 0.f;
}

float UComposableCameraBlueprintLibrary::GetPatchElapsedTime(const UComposableCameraPatchHandle* Handle)
{
	return Handle ? Handle->GetElapsedTime() : 0.f;
}

#define LOCTEXT_NAMESPACE "ComposableCameraSystemBlueprintLibrary"

namespace
{
	/**
	 * Safely step the wildcard Value parameter off Stack without ever passing nullptr
	 * to Kismet VM opcodes that write unconditionally to RESULT_PARAM (literal constants,
	 * EX_SwitchValue, cast opcodes, and container constant opcodes).
	 *
	 * Preserves Stack.MostRecentProperty / Stack.MostRecentPropertyAddress for addressable
	 * property expressions (including variable branches inside EX_SwitchValue), and sets
	 * bOutConsumedNonAddressable = true when the evaluated expression yields a non-addressable
	 * literal/rvalue so the caller cleanly triggers LiteralException without crashing.
	 */
	void StepParameterBlockValueParamSafely(FFrame& Stack, bool& bOutConsumedNonAddressable, int32 Depth = 0)
	{
		constexpr int32 MaxSwitchRecursionDepth = 32;

		bOutConsumedNonAddressable = false;
		Stack.MostRecentProperty = nullptr;
		Stack.MostRecentPropertyAddress = nullptr;
		Stack.MostRecentPropertyContainer = nullptr;

		auto MarkNonAddressable = [&]()
		{
			bOutConsumedNonAddressable = true;
			Stack.MostRecentProperty = nullptr;
			Stack.MostRecentPropertyAddress = nullptr;
			Stack.MostRecentPropertyContainer = nullptr;
		};

		if (Stack.Code != nullptr)
		{
			switch (static_cast<EExprToken>(Stack.PeekCode()))
			{
			case EX_ByteConst:
			{
				uint8 DummyByte = 0;
				Stack.StepCompiledIn<FByteProperty>(&DummyByte);
				MarkNonAddressable();
				return;
			}
			case EX_IntConst:
			case EX_IntConstByte:
			case EX_IntZero:
			case EX_IntOne:
			{
				int32 DummyInt = 0;
				Stack.StepCompiledIn<FIntProperty>(&DummyInt);
				MarkNonAddressable();
				return;
			}
			case EX_Int64Const:
			{
				int64 DummyInt64 = 0;
				Stack.StepCompiledIn<FInt64Property>(&DummyInt64);
				MarkNonAddressable();
				return;
			}
			case EX_UInt64Const:
			{
				uint64 DummyUInt64 = 0;
				Stack.StepCompiledIn<FUInt64Property>(&DummyUInt64);
				MarkNonAddressable();
				return;
			}
			case EX_True:
			case EX_False:
			{
				bool DummyBool = false;
				Stack.StepCompiledIn<FBoolProperty>(&DummyBool);
				MarkNonAddressable();
				return;
			}
			case EX_ObjectConst:
			case EX_NoObject:
			case EX_Self:
			{
				UObject* DummyObj = nullptr;
				Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
				MarkNonAddressable();
				return;
			}
			case EX_NoInterface:
			{
				FScriptInterface DummyInterface;
				Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
				MarkNonAddressable();
				return;
			}
			case EX_NameConst:
			{
				FName DummyName = NAME_None;
				Stack.StepCompiledIn<FNameProperty>(&DummyName);
				MarkNonAddressable();
				return;
			}
			case EX_FloatConst:
			{
				float DummyFloat = 0.f;
				Stack.StepCompiledIn<FFloatProperty>(&DummyFloat);
				MarkNonAddressable();
				return;
			}
			case EX_DoubleConst:
			{
				double DummyDouble = 0.0;
				Stack.StepCompiledIn<FDoubleProperty>(&DummyDouble);
				MarkNonAddressable();
				return;
			}
			case EX_StringConst:
			case EX_UnicodeStringConst:
			{
				FString DummyString;
				Stack.StepCompiledIn<FStrProperty>(&DummyString);
				MarkNonAddressable();
				return;
			}
			case EX_VectorConst:
			{
				FVector DummyVector = FVector::ZeroVector;
				Stack.StepCompiledIn<FStructProperty>(&DummyVector);
				MarkNonAddressable();
				return;
			}
			case EX_Vector3fConst:
			{
				FVector3f DummyVector3f = FVector3f::ZeroVector;
				Stack.StepCompiledIn<FStructProperty>(&DummyVector3f);
				MarkNonAddressable();
				return;
			}
			case EX_RotationConst:
			{
				FRotator DummyRotator = FRotator::ZeroRotator;
				Stack.StepCompiledIn<FStructProperty>(&DummyRotator);
				MarkNonAddressable();
				return;
			}
			case EX_TransformConst:
			{
				FTransform DummyTransform = FTransform::Identity;
				Stack.StepCompiledIn<FStructProperty>(&DummyTransform);
				MarkNonAddressable();
				return;
			}
			case EX_TextConst:
			{
				FText DummyText;
				Stack.StepCompiledIn<FTextProperty>(&DummyText);
				MarkNonAddressable();
				return;
			}
			case EX_SoftObjectConst:
			{
				FSoftObjectPtr DummySoftObject;
				Stack.StepCompiledIn<FSoftObjectProperty>(&DummySoftObject);
				MarkNonAddressable();
				return;
			}
			case EX_FieldPathConst:
			{
				FFieldPath DummyFieldPath;
				Stack.StepCompiledIn<FFieldPathProperty>(&DummyFieldPath);
				MarkNonAddressable();
				return;
			}
			case EX_PropertyConst:
			{
				FProperty* DummyProp = nullptr;
				Stack.StepCompiledIn<FProperty>(&DummyProp);
				MarkNonAddressable();
				return;
			}
			case EX_SkipOffsetConst:
			{
				int32 DummySkip = 0;
				Stack.StepCompiledIn<FIntProperty>(&DummySkip);
				MarkNonAddressable();
				return;
			}
			case EX_InstanceDelegate:
			{
				FScriptDelegate DummyDelegate;
				Stack.StepCompiledIn<FDelegateProperty>(&DummyDelegate);
				MarkNonAddressable();
				return;
			}
			case EX_BitFieldConst:
			{
				uint64 DummyBitField = 0;
				Stack.StepCompiledIn<FBoolProperty>(&DummyBitField);
				MarkNonAddressable();
				return;
			}
			case EX_StructConst:
			{
				uint8* const SavedCode = Stack.Code;
				Stack.SkipCode(1);
				const UScriptStruct* LiteralStruct = Cast<UScriptStruct>(Stack.ReadObject());
				Stack.Code = SavedCode;
				if (LiteralStruct && LiteralStruct->GetStructureSize() > 0)
				{
					FStructOnScope DummyStruct(LiteralStruct);
					Stack.StepCompiledIn<FStructProperty>(DummyStruct.GetStructMemory());
				}
				else
				{
					Stack.StepCompiledIn<FStructProperty>(nullptr);
				}
				MarkNonAddressable();
				return;
			}
			case EX_SwitchValue:
			{
				Stack.SkipCode(1);
				const int32 NumCases = Stack.ReadWord();
				const CodeSkipSizeType OffsetToEnd = Stack.ReadCodeSkipCount();
				if (!Stack.Node
					|| OffsetToEnd > static_cast<CodeSkipSizeType>(Stack.Node->Script.Num())
					|| Depth >= MaxSwitchRecursionDepth)
				{
					if (Stack.Node && OffsetToEnd <= static_cast<CodeSkipSizeType>(Stack.Node->Script.Num()))
					{
						Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
					}
					MarkNonAddressable();
					return;
				}

				Stack.MostRecentProperty = nullptr;
				Stack.MostRecentPropertyAddress = nullptr;
				Stack.MostRecentPropertyContainer = nullptr;
				Stack.Step(Stack.Object, nullptr);

				const FProperty* IndexProperty = Stack.MostRecentProperty;
				const uint8* IndexAddress = Stack.MostRecentPropertyAddress;
				if (!IndexProperty || IndexProperty->GetSize() <= 0)
				{
					Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
					MarkNonAddressable();
					return;
				}

				const int32 IndexSize = IndexProperty->GetSize();
				const int32 IndexAlign = FMath::Max(IndexProperty->GetMinAlignment(), 1);
				alignas(16) uint8 InlineTempIndexMem[64];
				uint8* LocalTempIndexMem = InlineTempIndexMem;
				bool bHeapAllocatedIndexMem = false;
				if (IndexSize > static_cast<int32>(sizeof(InlineTempIndexMem)) || IndexAlign > 16)
				{
					LocalTempIndexMem = static_cast<uint8*>(FMemory::Malloc(IndexSize, IndexAlign));
					bHeapAllocatedIndexMem = true;
				}
				IndexProperty->InitializeValue(LocalTempIndexMem);
				ON_SCOPE_EXIT
				{
					IndexProperty->DestroyValue(LocalTempIndexMem);
					if (bHeapAllocatedIndexMem)
					{
						FMemory::Free(LocalTempIndexMem);
					}
				};

				bool bMatchedCase = false;
				for (int32 CaseIndex = 0; CaseIndex < NumCases; ++CaseIndex)
				{
					Stack.Step(Stack.Object, LocalTempIndexMem);
					const CodeSkipSizeType OffsetToNextCase = Stack.ReadCodeSkipCount();

					if (IndexAddress && IndexProperty->Identical(IndexAddress, LocalTempIndexMem))
					{
						StepParameterBlockValueParamSafely(Stack, bOutConsumedNonAddressable, Depth + 1);
						bMatchedCase = true;
						break;
					}

					if (OffsetToNextCase >= static_cast<CodeSkipSizeType>(Stack.Node->Script.Num()))
					{
						Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
						MarkNonAddressable();
						return;
					}
					Stack.Code = Stack.Node->Script.GetData() + OffsetToNextCase;
				}

				if (bMatchedCase)
				{
					Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
					return;
				}

				StepParameterBlockValueParamSafely(Stack, bOutConsumedNonAddressable, Depth + 1);
				Stack.Code = Stack.Node->Script.GetData() + OffsetToEnd;
				return;
			}
			case EX_ObjToInterfaceCast:
			case EX_CrossInterfaceCast:
			{
				FScriptInterface DummyInterface;
				Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
				MarkNonAddressable();
				return;
			}
			case EX_MetaCast:
			case EX_InterfaceToObjCast:
			{
				UObject* DummyObj = nullptr;
				Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
				MarkNonAddressable();
				return;
			}
			case EX_DynamicCast:
			{
				uint8* const SavedCode = Stack.Code;
				Stack.SkipCode(1);
				const UClass* TargetClass = Cast<UClass>(Stack.ReadObject());
				Stack.Code = SavedCode;
				if (TargetClass && TargetClass->HasAnyClassFlags(CLASS_Interface))
				{
					FScriptInterface DummyInterface;
					Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
				}
				else
				{
					UObject* DummyObj = nullptr;
					Stack.StepCompiledIn<FObjectPropertyBase>(&DummyObj);
				}
				MarkNonAddressable();
				return;
			}
			case EX_Cast:
			{
				const ECastToken CastToken = static_cast<ECastToken>(Stack.Code[1]);
				switch (CastToken)
				{
				case CST_ObjectToInterface:
				{
					FScriptInterface DummyInterface;
					Stack.StepCompiledIn<FInterfaceProperty>(&DummyInterface);
					break;
				}
				case CST_FloatToDouble:
				{
					double DummyDouble = 0.0;
					Stack.StepCompiledIn<FDoubleProperty>(&DummyDouble);
					break;
				}
				case CST_DoubleToFloat:
				{
					float DummyFloat = 0.f;
					Stack.StepCompiledIn<FFloatProperty>(&DummyFloat);
					break;
				}
				case CST_ObjectToBool:
				case CST_InterfaceToBool:
				{
					bool DummyBool = false;
					Stack.StepCompiledIn<FBoolProperty>(&DummyBool);
					break;
				}
				default:
				{
					alignas(16) uint8 DummyCastScratch[32] = {};
					Stack.StepCompiledIn<FProperty>(DummyCastScratch);
					break;
				}
				}
				MarkNonAddressable();
				return;
			}
			case EX_ArrayConst:
			{
				uint8* const SavedCode = Stack.Code;
				Stack.SkipCode(1);
				FProperty* InnerProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
				Stack.Code = SavedCode;
				Stack.MostRecentProperty = nullptr;

				FScriptArray DummyArray;
				Stack.StepCompiledIn<FArrayProperty>(&DummyArray);
				if (InnerProp)
				{
					FScriptArrayHelper ArrayHelper = FScriptArrayHelper::CreateHelperFormInnerProperty(InnerProp, &DummyArray);
					ArrayHelper.EmptyValues();
				}
				MarkNonAddressable();
				return;
			}
			case EX_SetConst:
			{
				uint8* const SavedCode = Stack.Code;
				Stack.SkipCode(1);
				FProperty* ElemProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
				Stack.Code = SavedCode;
				Stack.MostRecentProperty = nullptr;

				FScriptSet DummySet;
				Stack.StepCompiledIn<FSetProperty>(&DummySet);
				if (ElemProp)
				{
					FScriptSetHelper SetHelper = FScriptSetHelper::CreateHelperFormElementProperty(ElemProp, &DummySet);
					SetHelper.EmptyElements();
				}
				MarkNonAddressable();
				return;
			}
			case EX_MapConst:
			{
				uint8* const SavedCode = Stack.Code;
				Stack.SkipCode(1);
				FProperty* KeyProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
				FProperty* ValProp = CastField<FProperty>(Stack.ReadPropertyUnchecked());
				Stack.Code = SavedCode;
				Stack.MostRecentProperty = nullptr;

				FScriptMap DummyMap;
				Stack.StepCompiledIn<FMapProperty>(&DummyMap);
				if (KeyProp && ValProp)
				{
					FScriptMapHelper MapHelper = FScriptMapHelper::CreateHelperFormInnerProperties(KeyProp, ValProp, &DummyMap);
					MapHelper.EmptyValues();
				}
				MarkNonAddressable();
				return;
			}
			default:
				break;
			}
		}

		Stack.StepCompiledIn<FProperty>(nullptr);
	}
}

DEFINE_FUNCTION(UComposableCameraBlueprintLibrary::execSetParameterBlockValue)
{
	P_GET_STRUCT_REF(FComposableCameraParameterBlock, ParameterBlock);
	P_GET_PROPERTY(FNameProperty, ParameterName);

	bool bConsumedNonAddressable = false;
	StepParameterBlockValueParamSafely(Stack, bConsumedNonAddressable);

	const FProperty* ValueProperty = bConsumedNonAddressable ? nullptr : Stack.MostRecentProperty;
	void* ValuePtr = bConsumedNonAddressable ? nullptr : Stack.MostRecentPropertyAddress;

	P_FINISH;

	if (!ValuePtr)
	{
		FBlueprintExceptionInfo LiteralException(
			EBlueprintExceptionType::AbortExecution,
			FText::Format(
				LOCTEXT("LiteralWildcardSetParameterBlockValue",
					"SetParameterBlockValue cannot accept a literal wildcard value for parameter '{0}'. Wire this pin via Make Struct, a typed setter, or a temporary variable so the value arrives via property address."),
				FText::FromName(ParameterName)));
		FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, LiteralException);
		return;
	}

	if (ValueProperty == nullptr)
	{
		FBlueprintExceptionInfo ExceptionInfo(
			EBlueprintExceptionType::AbortExecution,
			LOCTEXT("InvalidSetParameterBlockValue", "Failed to resolve Value for SetParameterBlockValue"));
		FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, ExceptionInfo);
		return;
	}

	if (CastField<FDelegateProperty>(ValueProperty) != nullptr)
	{
		const FScriptDelegate& Delegate = *static_cast<const FScriptDelegate*>(ValuePtr);
		ParameterBlock.SetDelegate(ParameterName, Delegate);
		return;
	}

	P_NATIVE_BEGIN

	FComposableCameraParameterValue Entry;
	bool bHandled = false;

	if (const FEnumProperty* EnumProp = CastField<FEnumProperty>(ValueProperty))
	{
		if (const FNumericProperty* Underlying = EnumProp->GetUnderlyingProperty())
		{
			const int64 Value = Underlying->GetSignedIntPropertyValue(ValuePtr);
			Entry.Set<int64>(EComposableCameraPinType::Enum, Value);
			bHandled = true;
		}
	}
	else if (const FByteProperty* ByteProp = CastField<FByteProperty>(ValueProperty))
	{
		if (ByteProp->GetIntPropertyEnum() != nullptr)
		{
			const int64 Value = ByteProp->GetSignedIntPropertyValue(ValuePtr);
			Entry.Set<int64>(EComposableCameraPinType::Enum, Value);
		}
		else
		{
			const int32 Value = static_cast<int32>(ByteProp->GetUnsignedIntPropertyValue(ValuePtr));
			Entry.Set<int32>(EComposableCameraPinType::Int32, Value);
		}
		bHandled = true;
	}

	if (!bHandled)
	{
		if (const FObjectPropertyBase* ObjectProp = CastField<FObjectPropertyBase>(ValueProperty))
		{
			if (!ObjectProp->IsA<FObjectProperty>() && !ObjectProp->IsA<FClassProperty>())
			{
				FBlueprintExceptionInfo SoftRefException(
					EBlueprintExceptionType::AbortExecution,
					FText::Format(
						LOCTEXT("UnsupportedSoftObjectProperty",
							"SetParameterBlockValue does not support TSoftObjectPtr / TWeakObjectPtr / TLazyObjectPtr wildcards (parameter '{0}'). Resolve to a raw UObject* / TObjectPtr at the call site (e.g. via SoftObjectPtr::Get) before activation."),
						FText::FromName(ParameterName)));
				FBlueprintCoreDelegates::ThrowScriptException(P_THIS, Stack, SoftRefException);
				return;
			}

			UObject* ObjValue = ObjectProp->GetObjectPropertyValue(ValuePtr);
			const EComposableCameraPinType ObjPinType =
				(ObjectProp->PropertyClass && ObjectProp->PropertyClass->IsChildOf(AActor::StaticClass()))
				? EComposableCameraPinType::Actor
				: EComposableCameraPinType::Object;
			Entry.Set<UObject*>(ObjPinType, ObjValue);
			bHandled = true;
		}
	}

	if (!bHandled)
	{
		if (const FBoolProperty* BoolProp = CastField<FBoolProperty>(ValueProperty))
		{
			const bool Value = BoolProp->GetPropertyValue(ValuePtr);
			Entry.Set<bool>(EComposableCameraPinType::Bool, Value);
			bHandled = true;
		}
	}

	if (!bHandled)
	{
		bool bMemcpySafe = ValueProperty->IsA<FIntProperty>()
			|| ValueProperty->IsA<FFloatProperty>()
			|| ValueProperty->IsA<FDoubleProperty>()
			|| ValueProperty->IsA<FNameProperty>();

		const FStructProperty* StructProp = CastField<FStructProperty>(ValueProperty);
		if (StructProp && StructProp->Struct)
		{
			bMemcpySafe = IsBytewiseSafeStruct(StructProp->Struct);
		}

		if (bMemcpySafe)
		{
			EComposableCameraPinType DerivedPinType = EComposableCameraPinType::Float;
			if (ValueProperty->IsA<FIntProperty>())         { DerivedPinType = EComposableCameraPinType::Int32; }
			else if (ValueProperty->IsA<FFloatProperty>())  { DerivedPinType = EComposableCameraPinType::Float; }
			else if (ValueProperty->IsA<FDoubleProperty>()) { DerivedPinType = EComposableCameraPinType::Double; }
			else if (ValueProperty->IsA<FNameProperty>())   { DerivedPinType = EComposableCameraPinType::Name; }
			else if (StructProp && StructProp->Struct)
			{
				UScriptStruct* Struct = StructProp->Struct;
				if      (Struct == TBaseStructure<FVector>::Get())    { DerivedPinType = EComposableCameraPinType::Vector3D; }
				else if (Struct == TBaseStructure<FVector2D>::Get())  { DerivedPinType = EComposableCameraPinType::Vector2D; }
				else if (Struct == TBaseStructure<FVector4>::Get())   { DerivedPinType = EComposableCameraPinType::Vector4; }
				else if (Struct == TBaseStructure<FRotator>::Get())   { DerivedPinType = EComposableCameraPinType::Rotator; }
				else if (Struct == TBaseStructure<FTransform>::Get()) { DerivedPinType = EComposableCameraPinType::Transform; }
				else                                                   { DerivedPinType = EComposableCameraPinType::Struct; }
			}

			const int32 Size = ValueProperty->GetSize();
			Entry.PinType = DerivedPinType;
			Entry.StructType = DerivedPinType == EComposableCameraPinType::Struct
				? StructProp->Struct : nullptr;
			Entry.Data.SetNumUninitialized(Size);
			FMemory::Memcpy(Entry.Data.GetData(), ValuePtr, Size);
			ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
		}
		else if (StructProp && StructProp->Struct)
		{
			ParameterBlock.SetStruct(ParameterName, StructProp->Struct, ValuePtr);
		}
		else
		{
			UE_LOG(LogComposableCameraSystem, Warning,
				TEXT("SetParameterBlockValue: unsupported wildcard property type '%s' for parameter '%s'; entry skipped."),
				*ValueProperty->GetClass()->GetName(),
				*ParameterName.ToString());
		}
	}
	else
	{
		ParameterBlock.StoreValue(ParameterName, MoveTemp(Entry));
	}

	P_NATIVE_END
}

#undef LOCTEXT_NAMESPACE
