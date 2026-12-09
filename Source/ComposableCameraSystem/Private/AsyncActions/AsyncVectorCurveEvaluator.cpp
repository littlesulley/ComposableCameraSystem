// Copyright 2026 Sulley. All Rights Reserved.

#include "AsyncActions/AsyncVectorCurveEvaluator.h"

#include "Engine/Engine.h"
#include "Engine/World.h"

void UAsyncVectorCurveEvaluator::StopAndCleanup()
{
	bShouldTick = false;
	if (WorldCleanupHandle.IsValid())
	{
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		WorldCleanupHandle.Reset();
	}
	Curve = nullptr;
	SetReadyToDestroy();
}

void UAsyncVectorCurveEvaluator::HandleWorldCleanup(UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
{
	if (!CachedWorld.IsValid() || CachedWorld.Get() == World)
	{
		OnTick.Clear();
		OnComplete.Clear();
		StopAndCleanup();
	}
}

void UAsyncVectorCurveEvaluator::BeginDestroy()
{
	bShouldTick = false;
	if (WorldCleanupHandle.IsValid())
	{
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		WorldCleanupHandle.Reset();
	}
	Super::BeginDestroy();
}

void UAsyncVectorCurveEvaluator::Tick(float DeltaTime)
{
	if (!CachedWorld.IsValid() || CachedWorld->bIsTearingDown)
	{
		OnTick.Clear();
		OnComplete.Clear();
		StopAndCleanup();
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
		StopAndCleanup();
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
		StopAndCleanup();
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
		&& CachedWorld.IsValid()
		&& !CachedWorld->IsPaused()
		&& !CachedWorld->bIsTearingDown;
}

UAsyncVectorCurveEvaluator* UAsyncVectorCurveEvaluator::AsyncVectorCurveEvaluator(
	UObject* WorldContextObject,
	UCurveVector* Curve,
	float Duration)
{
	UAsyncVectorCurveEvaluator* Action = NewObject<UAsyncVectorCurveEvaluator>();
	UWorld* ResolvedWorld = GEngine
		? GEngine->GetWorldFromContextObject(WorldContextObject, EGetWorldErrorMode::ReturnNull)
		: nullptr;
	Action->CachedWorld = ResolvedWorld;
	Action->bHadWorldContext = Action->CachedWorld.IsValid();
	if (!ResolvedWorld || ResolvedWorld->bIsTearingDown)
	{
		Action->bShouldTick = false;
		Action->SetReadyToDestroy();
		return Action;
	}

	Action->WorldCleanupHandle = FWorldDelegates::OnWorldCleanup.AddUObject(
		Action, &UAsyncVectorCurveEvaluator::HandleWorldCleanup);
	Action->RegisterWithGameInstance(WorldContextObject);
	Action->Curve = Curve;
	Action->Duration = Duration;
	Action->bShouldTick = true;
	return Action;
}
