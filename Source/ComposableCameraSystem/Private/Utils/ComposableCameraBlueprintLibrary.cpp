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
#include "Kismet/GameplayStatics.h"
#include "Patches/ComposableCameraPatchHandle.h"
#include "Patches/ComposableCameraPatchInstance.h"
#include "Patches/ComposableCameraPatchManager.h"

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

	if (DataTable->GetRowStruct() != FComposableCameraParameterTableRow::StaticStruct())
	{
		UE_LOG(LogComposableCameraSystem, Warning,
			TEXT("ActivateComposableCameraFromDataTable: DataTable '%s' has row struct '%s', expected FComposableCameraParameterTableRow."),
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

DEFINE_FUNCTION(UComposableCameraBlueprintLibrary::execSetParameterBlockValue)
{
	P_GET_STRUCT_REF(FComposableCameraParameterBlock, ParameterBlock);
	P_GET_PROPERTY(FNameProperty, ParameterName);

	Stack.MostRecentPropertyAddress = nullptr;
	Stack.MostRecentPropertyContainer = nullptr;
	Stack.StepCompiledIn<FProperty>(nullptr);

	const FProperty* ValueProperty = Stack.MostRecentProperty;
	void* ValuePtr = Stack.MostRecentPropertyAddress;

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
