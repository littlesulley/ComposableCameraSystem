// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraAutoDirectorDataAsset.h"

#include "ComposableCameraSystemModule.h"
#include "Core/ComposableCameraAutoDirectorEvaluationScope.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "GameFramework/Actor.h"
#include "GameFramework/Character.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PawnMovementComponent.h"
#include "UObject/Class.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(ComposableCameraAutoDirectorDataAsset)

UComposableCameraAutoDirectorConditionBase::UComposableCameraAutoDirectorConditionBase()
{
	RefreshBlueprintOverrideFlag();
}

void UComposableCameraAutoDirectorConditionBase::PostInitProperties()
{
	Super::PostInitProperties();
	RefreshBlueprintOverrideFlag();
}

void UComposableCameraAutoDirectorConditionBase::RefreshBlueprintOverrideFlag()
{
	const UClass* ThisClass = GetClass();
	static const FName EvalFuncName = GET_FUNCTION_NAME_CHECKED(UComposableCameraAutoDirectorConditionBase, K2_EvaluateCondition);
	bHasBlueprintEvaluateOverride = ThisClass && ThisClass->IsFunctionImplementedInScript(EvalFuncName);
}

bool UComposableCameraAutoDirectorConditionBase::Evaluate(
	const AActor* SubjectActor,
	const AComposableCameraPlayerCameraManager* CameraManager) const
{
	UE::ComposableCameras::AutoDirector::FEvaluationScope Scope(this, SubjectActor, CameraManager);
	if (!Scope.IsEntered())
	{
		return false;
	}
	if (bHasBlueprintEvaluateOverride)
	{
		return K2_EvaluateCondition(SubjectActor, CameraManager);
	}
	return EvaluateNative(SubjectActor, CameraManager);
}

bool UComposableCameraAutoDirectorSpeedCondition::EvaluateNative(
	const AActor* SubjectActor,
	const AComposableCameraPlayerCameraManager* /*CameraManager*/) const
{
	if (!IsValid(SubjectActor))
	{
		return false;
	}

	const FVector Velocity = SubjectActor->GetVelocity();
	const double SpeedSq = bHorizontalOnly ? Velocity.SizeSquared2D() : Velocity.SizeSquared();
	const double MinSq = FMath::Square(FMath::Max(0.0, static_cast<double>(MinSpeed)));
	if (SpeedSq < MinSq)
	{
		return false;
	}

	if (bUseMaxSpeed)
	{
		const double MaxSq = FMath::Square(FMath::Max(0.0, static_cast<double>(MaxSpeed)));
		if (SpeedSq > MaxSq)
		{
			return false;
		}
	}

	return true;
}

bool UComposableCameraAutoDirectorAirborneCondition::EvaluateNative(
	const AActor* SubjectActor,
	const AComposableCameraPlayerCameraManager* /*CameraManager*/) const
{
	const APawn* SubjectPawn = Cast<APawn>(SubjectActor);
	if (!SubjectPawn)
	{
		return false;
	}

	bool bIsFalling = false;
	if (const UPawnMovementComponent* MoveComp = SubjectPawn->GetMovementComponent())
	{
		bIsFalling = MoveComp->IsFalling();
	}

	return bRequireFalling ? bIsFalling : !bIsFalling;
}

bool UComposableCameraAutoDirectorCompoundCondition::EvaluateNative(
	const AActor* SubjectActor,
	const AComposableCameraPlayerCameraManager* CameraManager) const
{
	const int32 ChildCount = Conditions.Num();
	const bool bAll = bRequireAll;
	bool bAnyEvaluated = false;
	for (int32 Index = 0; Index < ChildCount; ++Index)
	{
		UComposableCameraAutoDirectorConditionBase* Child = Conditions[Index].Get();
		if (!IsValid(Child))
		{
			continue;
		}
		bAnyEvaluated = true;
		const bool bChildPassed = Child->Evaluate(SubjectActor, CameraManager);
		// Blueprint can change the array, including freeing its backing allocation.
		if (Conditions.Num() != ChildCount || Conditions[Index] != Child)
		{
			return false;
		}
		if (bAll && !bChildPassed)
		{
			return false;
		}
		if (!bAll && bChildPassed)
		{
			return true;
		}
	}

	if (!bAnyEvaluated)
	{
		return true;
	}
	return bAll;
}

void FComposableCameraAutoDirectorRule::RefreshDisplayTitle(int32 RuleIndex)
{
	const FString NamePart = !RuleName.IsNone()
		? RuleName.ToString()
		: FString::Printf(TEXT("Rule_%d"), RuleIndex);

	FString TargetPart;
	if (CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow)
	{
		TargetPart = !DataTableRow.RowName.IsNone()
			? FString::Printf(TEXT("Row:%s"), *DataTableRow.RowName.ToString())
			: TEXT("(Unassigned Row)");
	}
	else
	{
		TargetPart = !CameraType.IsNull()
			? CameraType.GetAssetName()
			: TEXT("(Unassigned Type)");
	}

	DisplayTitle = FString::Printf(
		TEXT("%s[P%d] %s -> %s"),
		bEnabled ? TEXT("") : TEXT("[Disabled] "),
		Priority,
		*NamePart,
		*TargetPart);
}

UComposableCameraTypeAsset* FComposableCameraAutoDirectorRule::ResolveTypeAsset(
	const FComposableCameraParameterTableRow** OutResolvedRow,
	bool bAllowSynchronousLoad) const
{
	if (OutResolvedRow)
	{
		*OutResolvedRow = nullptr;
	}

	if (CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow)
	{
		if (DataTableRow.IsNull())
		{
			return nullptr;
		}
		static const FString ContextStr(TEXT("ComposableCameraAutoDirectorRule::ResolveTypeAsset"));
		const FComposableCameraParameterTableRow* Row = DataTableRow.GetRow<FComposableCameraParameterTableRow>(ContextStr);
		if (!Row)
		{
			return nullptr;
		}
		if (OutResolvedRow)
		{
			*OutResolvedRow = Row;
		}
		return bAllowSynchronousLoad ? Row->CameraType.LoadSynchronous() : Row->CameraType.Get();
	}

	if (CameraType.IsNull())
	{
		return nullptr;
	}
	return bAllowSynchronousLoad ? CameraType.LoadSynchronous() : CameraType.Get();
}

void FComposableCameraAutoDirectorRule::BuildParameterBlock(
	const UComposableCameraTypeAsset& TypeAsset,
	AActor* SubjectActor,
	const FComposableCameraParameterTableRow* OptionalRow,
	FComposableCameraParameterBlock& OutParameters,
	const FString& SourceDescription) const
{
	if (CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow && OptionalRow)
	{
		OptionalRow->BuildParameterBlock(TypeAsset, OutParameters, SourceDescription);
	}
	else
	{
		FComposableCameraParameterTableRow TempRow;
		TempRow.CameraType = const_cast<UComposableCameraTypeAsset*>(&TypeAsset);
		TempRow.Parameters = ParameterOverrides;
		TempRow.BuildParameterBlock(TypeAsset, OutParameters, SourceDescription);
	}

	if (!bAutoBindSubjectActor || !IsValid(SubjectActor) || SubjectActorParameterName.IsNone())
	{
		return;
	}

	bool bAcceptsActorNamedTarget = false;
	for (const FComposableCameraExposedParameter& Param : TypeAsset.GetExposedParameters())
	{
		if (Param.ParameterName == SubjectActorParameterName && Param.PinType == EComposableCameraPinType::Actor)
		{
			bAcceptsActorNamedTarget = true;
			break;
		}
	}
	if (!bAcceptsActorNamedTarget)
	{
		for (const FComposableCameraInternalVariable& Var : TypeAsset.ExposedVariables)
		{
			if (Var.VariableName == SubjectActorParameterName && Var.VariableType == EComposableCameraPinType::Actor)
			{
				bAcceptsActorNamedTarget = true;
				break;
			}
		}
	}

	if (!bAcceptsActorNamedTarget)
	{
		return;
	}

	AActor* ExistingActor = nullptr;
	const FComposableCameraParameterValue* ExistingEntry = OutParameters.Values.Find(SubjectActorParameterName);
	const bool bAlreadyHasValidActor = ExistingEntry
		&& ExistingEntry->Get<AActor*>(ExistingActor)
		&& IsValid(ExistingActor);
	if (!bAlreadyHasValidActor)
	{
		OutParameters.Values.FindOrAdd(SubjectActorParameterName).Set(EComposableCameraPinType::Actor, SubjectActor);
	}
}

void UComposableCameraAutoDirectorDataAsset::PreloadAssets()
{
	RefreshRuleTitles();
	for (const FComposableCameraAutoDirectorRule& Rule : Rules)
	{
		if (!Rule.bEnabled)
		{
			continue;
		}
		const FComposableCameraParameterTableRow* OptionalRow = nullptr;
		(void)Rule.ResolveTypeAsset(&OptionalRow, /*bAllowSynchronousLoad=*/true);
		if (Rule.CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow
			&& OptionalRow
			&& !OptionalRow->TransitionOverride.IsNull())
		{
			(void)OptionalRow->TransitionOverride.LoadSynchronous();
		}
	}
}

void UComposableCameraAutoDirectorDataAsset::RefreshRuleTitles()
{
	for (int32 i = 0; i < Rules.Num(); ++i)
	{
		Rules[i].RefreshDisplayTitle(i);
	}
}

void UComposableCameraAutoDirectorDataAsset::PostLoad()
{
	Super::PostLoad();
	RefreshRuleTitles();
}

FPrimaryAssetId UComposableCameraAutoDirectorDataAsset::GetPrimaryAssetId() const
{
	return FPrimaryAssetId(TEXT("ComposableCameraAutoDirector"), GetFName());
}

#if WITH_EDITOR
void UComposableCameraAutoDirectorDataAsset::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	RefreshRuleTitles();
}
#endif
