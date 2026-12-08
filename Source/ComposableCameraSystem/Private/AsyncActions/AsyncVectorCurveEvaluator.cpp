// Copyright 2026 Sulley. All Rights Reserved.

#include "AsyncActions/AsyncVectorCurveEvaluator.h"

#include "Engine/Engine.h"
#include "Engine/World.h"

void UAsyncVectorCurveEvaluator::Tick(float DeltaTime)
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
			OnTick.Broadcast(Curve->GetVectorValue(0.f));
		}
		bShouldTick = false;
		OnComplete.Broadcast();
		SetReadyToDestroy();
		return;
	}
	
	const float SafeDeltaTime = FMath::IsFinite(DeltaTime) ? FMath::Max(DeltaTime, 0.f) : 0.f;
	ElapsedTime = FMath::Clamp(ElapsedTime + SafeDeltaTime, 0.f, Duration);
	const FVector Value = Curve->GetVectorValue(ElapsedTime);
	OnTick.Broadcast(Value);

	if (ElapsedTime >= Duration)
	{
		bShouldTick = false;
		OnComplete.Broadcast();
		SetReadyToDestroy();
	}
}

TStatId UAsyncVectorCurveEvaluator::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(FAsyncVectorCurveEvaluatorStat, STATGROUP_Tickables);
}

bool UAsyncVectorCurveEvaluator::IsTickable() const
{
	return bShouldTick
		&& !IsTemplate()
		&& !HasAnyFlags(RF_BeginDestroyed | RF_FinishDestroyed)
		&& !IsUnreachable()
		&& (!bHadWorldContext || (CachedWorld.IsValid() && !CachedWorld->IsPaused() && !CachedWorld->bIsTearingDown));
}

UAsyncVectorCurveEvaluator* UAsyncVectorCurveEvaluator::AsyncVectorCurveEvaluator(UObject* WorldContextObject,
	UCurveVector* Curve, float Duration)
{
	UAsyncVectorCurveEvaluator* Action = NewObject<UAsyncVectorCurveEvaluator>();

	Action->CachedWorld = GEngine ? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull) : nullptr;
	Action->bHadWorldContext = Action->CachedWorld.IsValid();
	Action->RegisterWithGameInstance(WorldContextObject);
	Action->Curve = Curve;
	Action->Duration = Duration;
	// Flip last so IsTickable cannot return true on a half-constructed action.
	Action->bShouldTick = true;
	return Action;
}
