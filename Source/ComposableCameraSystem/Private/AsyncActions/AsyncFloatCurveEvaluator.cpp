// Copyright 2026 Sulley. All Rights Reserved.

#include "AsyncActions/AsyncFloatCurveEvaluator.h"

#include "Engine/Engine.h"
#include "Engine/World.h"

void UAsyncFloatCurveEvaluator::StopAndCleanup()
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

void UAsyncFloatCurveEvaluator::HandleWorldCleanup(UWorld* World, bool /*bSessionEnded*/, bool /*bCleanupResources*/)
{
	if (!CachedWorld.IsValid() || CachedWorld.Get() == World)
	{
		OnTick.Clear();
		OnComplete.Clear();
		StopAndCleanup();
	}
}

void UAsyncFloatCurveEvaluator::BeginDestroy()
{
	bShouldTick = false;
	if (WorldCleanupHandle.IsValid())
	{
		FWorldDelegates::OnWorldCleanup.Remove(WorldCleanupHandle);
		WorldCleanupHandle.Reset();
	}
	Super::BeginDestroy();
}

void UAsyncFloatCurveEvaluator::Tick(float DeltaTime)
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
			OnTick.Broadcast(Curve->GetFloatValue(0.f));
		}
		bShouldTick = false;
		OnComplete.Broadcast();
		StopAndCleanup();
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
		StopAndCleanup();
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
		&& CachedWorld.IsValid()
		&& !CachedWorld->IsPaused()
		&& !CachedWorld->bIsTearingDown;
}

UAsyncFloatCurveEvaluator* UAsyncFloatCurveEvaluator::AsyncFloatCurveEvaluator(
	UObject* WorldContextObject,
	UCurveFloat* Curve,
	float Duration)
{
	UAsyncFloatCurveEvaluator* Action = NewObject<UAsyncFloatCurveEvaluator>();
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
		Action, &UAsyncFloatCurveEvaluator::HandleWorldCleanup);
	Action->RegisterWithGameInstance(WorldContextObject);
	Action->Curve = Curve;
	Action->Duration = Duration;
	Action->bShouldTick = true;
	return Action;
}
