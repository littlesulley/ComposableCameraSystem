// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "ComposableCameraNamespaces.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Events/ComposableCameraEvents.h"
#include "UObject/Object.h"
#include "ComposableCameraInstance.generated.h"

class AComposableCameraPlayerCameraManager;
class FComposableCameraDebugDrawSink;
class UCanvas;
class UComposableCameraActionBase;
class UComposableCameraCameraNodeBase;
class UComposableCameraComputeNodeBase;
class UComposableCameraModifierTransitionBase;
class UComposableCameraTransitionBase;
class UComposableCameraTypeAsset;
struct FComposableCameraDebugSnapshot;
struct FComposableCameraEvaluationCameraLifetime;
struct FComposableCameraModifierPropertyDebugSnapshot;

DECLARE_DYNAMIC_MULTICAST_DELEGATE_OneParam(FOnComposableCameraInstanceRetired, UComposableCameraInstance*, CameraInstance);

/**
 * Lightweight UObject handle wrapping a pure FComposableCameraEvaluator for Tier 1/2 Gameplay cameras.
 *
 * Replaces World->SpawnActor<AComposableCameraCameraBase> across ContextStack, Director, EvaluationTree,
 * PlayerCameraManager, Blueprint activation nodes, and Editor LiveEdit / Debug tooling:
 *   - Zero AActor, USceneComponent, UCameraComponent, ULevel::Actors, or physics registration overhead.
 *   - Zero duplicated evaluation logic: all node execution, compiled RuntimeDataBlock evaluation,
 *     Modifier runtime state, Action hooks, and Debug snapshots delegate directly to Evaluator.
 *   - Deterministic synchronous retirement via Retire() + OnCameraRetired when the final
 *     EvaluationTree leaf releases its shared FComposableCameraEvaluationCameraLifetime token.
 */
UCLASS(BlueprintType, Transient, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraInstance : public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraInstance();

	static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	virtual UWorld* GetWorld() const override;

	/** Direct access to the underlying unified evaluation kernel. */
	FORCEINLINE FComposableCameraEvaluator& GetEvaluator() { return Evaluator.Get(); }
	FORCEINLINE const FComposableCameraEvaluator& GetEvaluator() const { return Evaluator.Get(); }

	/** Bind owning PCM, register evaluator for evaluation reconciliation, and bind active PCM actions without running InitializeNodes. */
	void BindToPlayerCameraManager(AComposableCameraPlayerCameraManager* InManager);

	/** Bind owning PCM, register evaluator for evaluation reconciliation, bind active PCM actions, and initialize existing nodes. */
	void Initialize(AComposableCameraPlayerCameraManager* InManager);

	/** Re-initialize all CameraNodes and ComputeNodes on the underlying evaluator. */
	void InitializeNodes() { Evaluator->InitializeNodes(); }

	/** Run the one-shot BeginPlay compute chain on the underlying evaluator. */
	void BeginPlayCamera() { Evaluator->BeginPlayEvaluator(); }

	/** Evaluate one frame (idempotent per GFrameCounter within the EvaluationTree DAG). */
	[[nodiscard]] FComposableCameraPose TickCamera(float DeltaTime) { return Evaluator->TickEvaluator(DeltaTime); }

	/** Evaluate one frame seeded from an upstream pose (preserving COW PostProcessPayload). */
	[[nodiscard]] FComposableCameraPose TickWithInputPose(float DeltaTime, const FComposableCameraPose& InputPose)
	{
		return Evaluator->TickWithInputPose(DeltaTime, InputPose);
	}

	void InvalidateTickCache() { Evaluator->InvalidateTickCache(); }
	void ForcePoses(const FTransform& Transform) { Evaluator->ForcePoses(Transform); }
	void RefreshCameraTags() { Evaluator->RefreshCameraTags(); }

	void SetTransientLifetime(bool bInIsTransient, float InLifeTime)
	{
		Evaluator->bIsTransient = bInIsTransient;
		Evaluator->LifeTime = bInIsTransient ? InLifeTime : -1.f;
		Evaluator->RemainingLifeTime = bInIsTransient ? InLifeTime : -1.f;
	}

	/** Shared retirement token acquired by every EvaluationTree leaf referencing this camera instance. */
	TSharedPtr<FComposableCameraEvaluationCameraLifetime> AcquireEvaluationLifetime();

	/**
	 * Deterministically stop evaluation, tear down node resources, broadcast OnCameraRetired,
	 * and mark this UObject as garbage so IsValid(Instance) becomes false immediately.
	 */
	void Retire();
	bool IsRetired() const { return bIsRetired; }

	/** Fired synchronously when this camera instance retires (replacing AActor::OnDestroyed). */
	UPROPERTY(BlueprintAssignable, Category = "ComposableCameraSystem|Camera")
	FOnComposableCameraInstanceRetired OnCameraRetired;

	/** A blend involving this instance started. Role identifies the source or target. */
	UPROPERTY(BlueprintAssignable, Transient, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionStarted;

	/** The blend completed. The original camera may already have retired by delivery. */
	UPROPERTY(BlueprintAssignable, Transient, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionCompleted;

	/** A blend involving this instance lost its last active path before completion. */
	UPROPERTY(BlueprintAssignable, Transient, Category = "ComposableCameraSystem|Events")
	FComposableCameraTransitionEventDelegate OnTransitionInterrupted;

	/** Reserve storage at blend installation for listeners still bound at retirement. */
	TSharedRef<FComposableCameraRetiredTransitionListeners> AcquireTransitionListeners();

	// --- Modifiers & Actions Forwarding ----------------------------------

	void ApplyEffectiveModifiers(
		const ComposableCameraModifier::T_EffectiveModifier& Modifiers,
		bool bApplyNodeTemplateModifiers = true,
		bool bApplyLegacyBlueprintModifiers = true)
	{
		Evaluator->ApplyEffectiveModifiers(Modifiers, bApplyNodeTemplateModifiers, bApplyLegacyBlueprintModifiers);
	}

	void ReconcileInPlaceEffectiveModifiersFromAssets(const ComposableCameraModifier::T_EffectiveModifier& Modifiers)
	{
		Evaluator->ReconcileInPlaceEffectiveModifiersFromAssets(Modifiers);
	}

	void ReconcileInPlaceModifiersFromAssets(const ComposableCameraModifier::T_NodeModifier& Modifiers)
	{
		Evaluator->ReconcileInPlaceModifiersFromAssets(Modifiers);
	}

	void ReconcileInPlaceModifiers(
		const ComposableCameraModifier::T_NodeModifier& Modifiers,
		UComposableCameraModifierTransitionBase* TransitionOverride)
	{
		Evaluator->ReconcileInPlaceModifiers(Modifiers, TransitionOverride);
	}

	void BuildModifierDebugSnapshot(TArray<FComposableCameraModifierPropertyDebugSnapshot>& Out) const
	{
		Evaluator->BuildModifierDebugSnapshot(Out);
	}

	void RegisterCameraAction(UComposableCameraActionBase* Action) { Evaluator->RegisterCameraAction(Action); }
	void RegisterNodeAction(UComposableCameraActionBase* Action) { Evaluator->RegisterNodeAction(Action); }

	// --- Blueprint & Runtime Query API -----------------------------------

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera", meta = (DeterminesOutputType = "NodeClass"))
	UComposableCameraCameraNodeBase* GetNodeByClass(TSubclassOf<UComposableCameraCameraNodeBase> NodeClass) const
	{
		return Evaluator->GetNodeByClass(NodeClass);
	}

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	AComposableCameraPlayerCameraManager* GetOwningPlayerCameraManager() const
	{
		return Evaluator->GetOwningPlayerCameraManager();
	}

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	FComposableCameraPose GetCameraPose() const { return Evaluator->CameraPose; }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	FComposableCameraPose GetLastFrameCameraPose() const { return Evaluator->LastFrameCameraPose; }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	UComposableCameraTypeAsset* GetSourceTypeAsset() const { return Evaluator->SourceTypeAsset.Get(); }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	FGameplayTagContainer GetCameraTags() const { return Evaluator->CameraTags; }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	bool IsTransient() const { return Evaluator->IsTransient(); }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	float GetLifeTime() const { return Evaluator->GetLifeTime(); }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	float GetRemainingLifeTime() const { return Evaluator->GetRemainingLifeTime(); }

	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera")
	bool IsFinished() const { return Evaluator->IsFinished(); }

	TArray<TObjectPtr<UComposableCameraCameraNodeBase>>& GetCameraNodes() { return Evaluator->CameraNodes; }
	const TArray<TObjectPtr<UComposableCameraCameraNodeBase>>& GetCameraNodes() const { return Evaluator->CameraNodes; }

	TArray<TObjectPtr<UComposableCameraComputeNodeBase>>& GetComputeNodes() { return Evaluator->ComputeNodes; }
	const TArray<TObjectPtr<UComposableCameraComputeNodeBase>>& GetComputeNodes() const { return Evaluator->ComputeNodes; }

	UComposableCameraTransitionBase* GetEnterTransition() const { return Evaluator->EnterTransition.Get(); }

#if WITH_EDITOR
	FComposableCameraDebugSnapshot SnapshotDebugState() const;
#endif

#if !UE_BUILD_SHIPPING
	void DrawCameraDebug(UWorld* World, bool bDrawFrustum) const { Evaluator->DrawDebug(World, bDrawFrustum); }
	void DrawCameraDebug(FComposableCameraDebugDrawSink& Draw, bool bDrawFrustum) const { Evaluator->DrawDebug(Draw, bDrawFrustum); }
	void DrawCameraDebug2D(UCanvas* Canvas, APlayerController* PC) const { Evaluator->DrawDebug2D(Canvas, PC); }
#endif

private:
	TSharedRef<FComposableCameraEvaluator> Evaluator;
	TWeakPtr<FComposableCameraEvaluationCameraLifetime> EvaluationLifetime;
	TWeakPtr<FComposableCameraRetiredTransitionListeners> PendingTransitionListeners;
	bool bIsRetired = false;
};
