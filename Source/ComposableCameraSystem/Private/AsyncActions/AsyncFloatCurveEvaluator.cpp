// Copyright 2026 Sulley. All Rights Reserved.

#include "AsyncActions/AsyncFloatCurveEvaluator.h"

#include "Engine/Engine.h"
#include "Engine/World.h"

void UAsyncFloatCurveEvaluator::Tick(float DeltaTime)
{
	if (bHadWorldContext && (!CachedWorld.IsValid() || CachedWorld->bIsTearingDown))
	{
		bShouldTick = false;
		SetReadyToDestroy();
		return;
	}
	if (!Curve || !FMath::IsFinite(Duration) || Duration <= 0.f)
	{
		if (Curve && FMath::IsFinite(Duration) && Duration == 0.f)
		{
			OnTick.Broadcast(Curve->GetFloatValue(0.f));
		}
		bShouldTick = false;
		OnComplete.Broadcast();
		SetReadyToDestroy();
		return;
	}
	
	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
	ElapsedTime = FMath::Clamp(ElapsedTime + SafeDeltaTime, 0.f, Duration);
	const float Value = Curve->GetFloatValue(ElapsedTime);
	OnTick.Broadcast(Value);

	if (ElapsedTime >= Duration)
	{
		bShouldTick = false;
		OnComplete.Broadcast();
		SetReadyToDestroy();
	}
}

TStatId UAsyncFloatCurveEvaluator::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(FAsyncFloatCurveEvaluatorStat, STATGROUP_Tickables);
}

bool UAsyncFloatCurveEvaluator::IsTickable() const
{
	return bShouldTick
		&& !IsTemplate()
		&& !HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed)
		&& !IsUnreachable()
		&& (!bHadWorldContext || (CachedWorld.IsValid() && !CachedWorld->IsPaused() && !CachedWorld->bIsTearingDown));
}

UAsyncFloatCurveEvaluator* UAsyncFloatCurveEvaluator::AsyncFloatCurveEvaluator(UObject* WorldContextObject,
                                                                               UCurveFloat* Curve, float Duration)
{
	UAsyncFloatCurveEvaluator* Action = NewObject<UAsyncFloatCurveEvaluator>();

	Action->CachedWorld = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	Action->bHadWorldContext = Action->CachedWorld.IsValid();
	Action->RegisterWithGameInstance(WorldContextObject);
	Action->Curve = Curve;
	Action->Duration = Duration;
	// Flip last so IsTickable cannot return true on a half-constructed action.
	Action->bShouldTick = true;
	return Action;
}
