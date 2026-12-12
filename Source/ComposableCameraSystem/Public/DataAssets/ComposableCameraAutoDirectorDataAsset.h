// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "DataAssets/ComposableCameraParameterTableRow.h"
#include "Engine/DataAsset.h"
#include "Engine/DataTable.h"
#include "GameplayTagContainer.h"
#include "ComposableCameraAutoDirectorDataAsset.generated.h"

class AActor;
class AComposableCameraPlayerCameraManager;
class FDataValidationContext;
class UComposableCameraTransitionDataAsset;
class UComposableCameraTypeAsset;
struct FComposableCameraParameterBlock;

/**
 * Determines how UComposableCameraAutoDirectorComponent interacts with Tier-1 ContextStack.
 */
UENUM(BlueprintType)
enum class EComposableCameraAutoDirectorContextPolicy : uint8
{
	/**
	 * Evaluates and activates rules inside the target gameplay context (defaults to the foundational
	 * base context). Mode switches blend smoothly in Tier-2 without pushing temporary contexts.
	 * If a modal context (e.g. Cutscene) sits above on ContextStack, updates the underlying context
	 * director in the background without pulling it to top or hijacking the modal camera.
	 */
	BaseContext UMETA(DisplayName = "Base / Named Gameplay Context"),

	/**
	 * Pushes a component-owned temporary context when any rule matches, inserting below any active
	 * external modal context (Cutscene) via FindLowestExternalContextAbove, and smoothly pops when
	 * no rule matches.
	 */
	ManagedTemporaryContext UMETA(DisplayName = "Managed Temporary Context"),
};

/**
 * Selects how a rule specifies its target camera configuration.
 */
UENUM(BlueprintType)
enum class EComposableCameraAutoDirectorCameraSource : uint8
{
	/** Direct reference to a Camera Type Asset plus inline typed Exposed Parameter overrides. */
	CameraTypeAsset UMETA(DisplayName = "Camera Type Asset"),

	/** Row handle into a DataTable of FComposableCameraParameterTableRow presets. */
	DataTableRow UMETA(DisplayName = "Parameter DataTable Row"),
};

/**
 * Optional instanced condition predicate evaluated alongside a rule's GameplayTagQuery.
 * Native C++ subclasses execute via direct vtable dispatch with zero ProcessEvent overhead;
 * Blueprint subclasses override Evaluate Condition (K2_EvaluateCondition).
 */
UCLASS(Abstract, Blueprintable, EditInlineNew, DefaultToInstanced, CollapseCategories, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorConditionBase : public UObject
{
	GENERATED_BODY()

public:
	UComposableCameraAutoDirectorConditionBase();

	virtual void PostInitProperties() override;

	/** Fast runtime entry point: avoids ProcessEvent unless a Blueprint subclass implements K2_EvaluateCondition. */
	bool Evaluate(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const;

protected:
	/** Native C++ predicate override. */
	virtual bool EvaluateNative(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const
	{
		return true;
	}

	/** Blueprint predicate override. Only called when implemented in a Blueprint subclass. */
	UFUNCTION(BlueprintImplementableEvent, Category = "Auto Director", meta = (DisplayName = "Evaluate Condition"))
	bool K2_EvaluateCondition(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const;

private:
	void RefreshBlueprintOverrideFlag();

	bool bHasBlueprintEvaluateOverride = false;
};

/**
 * Zero-allocation native condition matching subject actor velocity magnitude (2D horizontal or 3D).
 */
UCLASS(DisplayName = "Subject Speed Range", ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorSpeedCondition : public UComposableCameraAutoDirectorConditionBase
{
	GENERATED_BODY()

public:
	/** Measure horizontal XY speed only (recommended so vertical jump/fall speed does not trigger sprint cameras). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Speed")
	bool bHorizontalOnly = true;

	/** Minimum speed in cm/s (inclusive). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Speed", meta = (ClampMin = "0.0", UIMin = "0.0"))
	float MinSpeed = 300.0f;

	/** Enable an upper speed bound. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Speed")
	bool bUseMaxSpeed = false;

	/** Maximum speed in cm/s (inclusive) when bUseMaxSpeed is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Speed", meta = (EditCondition = "bUseMaxSpeed", ClampMin = "0.0", UIMin = "0.0"))
	float MaxSpeed = 1200.0f;

protected:
	virtual bool EvaluateNative(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const override;
};

/**
 * Zero-allocation native condition matching whether the subject pawn is airborne/falling or grounded.
 */
UCLASS(DisplayName = "Subject Airborne / Falling", ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorAirborneCondition : public UComposableCameraAutoDirectorConditionBase
{
	GENERATED_BODY()

public:
	/** True = match when falling/airborne; False = match when grounded (not falling). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Movement")
	bool bRequireFalling = true;

protected:
	virtual bool EvaluateNative(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const override;
};

/**
 * Logical AND / OR combinator over child conditions.
 */
UCLASS(DisplayName = "Compound Condition (AND / OR)", ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorCompoundCondition : public UComposableCameraAutoDirectorConditionBase
{
	GENERATED_BODY()

public:
	/** True = all non-null child conditions must pass (AND); False = at least one child condition must pass (OR). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Compound")
	bool bRequireAll = true;

	UPROPERTY(EditAnywhere, Instanced, BlueprintReadWrite, Category = "Compound")
	TArray<TObjectPtr<UComposableCameraAutoDirectorConditionBase>> Conditions;

protected:
	virtual bool EvaluateNative(const AActor* SubjectActor, const AComposableCameraPlayerCameraManager* CameraManager) const override;
};

/**
 * Single priority-ranked camera selection rule inside UComposableCameraAutoDirectorDataAsset.
 *
 * NOTE: The TypeAsset field is intentionally named `CameraType` so the editor's existing
 * `FComposableCameraParameterTableRowCustomization` automatically binds `ParameterOverrides`
 * to its exposed parameter / exposed variable schema via FInstancedPropertyBag.
 */
USTRUCT(BlueprintType)
struct COMPOSABLECAMERASYSTEM_API FComposableCameraAutoDirectorRule
{
	GENERATED_BODY()

	/** Summary title rendered on collapsed array rows in the Details panel. */
	UPROPERTY(VisibleAnywhere, Transient, Category = "Rule")
	FString DisplayTitle;

	/** Human-readable identifier surfaced in logs, Debug HUD, and GetActiveRuleName(). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rule")
	FName RuleName;

	/** Disabled rules are skipped during evaluation without removing authored configuration. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rule")
	bool bEnabled = true;

	/** Higher priority wins; ties break deterministically by earlier array index. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rule")
	int32 Priority = 0;

	/**
	 * Gameplay tag query evaluated against aggregated tags from SubjectPawn (IGameplayTagAssetInterface),
	 * PlayerController (IGameplayTagAssetInterface), and AutoDirectorComponent LooseTags.
	 * An empty TagQuery matches unconditionally (useful for a low-priority default Explore fallback rule).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Matching")
	FGameplayTagQuery TagQuery;

	/** Optional secondary C++ or Blueprint predicate evaluated only after TagQuery matches. */
	UPROPERTY(EditAnywhere, Instanced, BlueprintReadWrite, Category = "Matching")
	TObjectPtr<UComposableCameraAutoDirectorConditionBase> Condition;

	/** Selects direct TypeAsset + inline parameter bag vs reusable DataTable preset row. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	EComposableCameraAutoDirectorCameraSource CameraSource = EComposableCameraAutoDirectorCameraSource::CameraTypeAsset;

	/** Camera Type Asset activated when this rule wins (named CameraType for automatic PropertyBag UI binding). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera",
		meta = (EditCondition = "CameraSource == EComposableCameraAutoDirectorCameraSource::CameraTypeAsset", EditConditionHides))
	TSoftObjectPtr<UComposableCameraTypeAsset> CameraType;

	/** Sparse typed exposed parameter & exposed variable overrides for CameraType. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera",
		meta = (DisplayName = "Exposed Parameters",
			EditCondition = "CameraSource == EComposableCameraAutoDirectorCameraSource::CameraTypeAsset",
			EditConditionHides))
	FComposableCameraExposedParameterValues ParameterOverrides;

	/** Reusable preset row from a DataTable of FComposableCameraParameterTableRow. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera",
		meta = (EditCondition = "CameraSource == EComposableCameraAutoDirectorCameraSource::DataTableRow",
			EditConditionHides,
			RowType = "/Script/ComposableCameraSystem.ComposableCameraParameterTableRow"))
	FDataTableRowHandle DataTableRow;

	/**
	 * Automatically inject the evaluated SubjectActor (typically the possessed Pawn) into an exposed Actor
	 * parameter/variable on the target CameraTypeAsset (e.g. PivotActor) unless explicitly overridden.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera")
	bool bAutoBindSubjectActor = true;

	/** Exposed Actor parameter or variable name receiving SubjectActor when bAutoBindSubjectActor is true. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Camera", meta = (EditCondition = "bAutoBindSubjectActor"))
	FName SubjectActorParameterName = TEXT("PivotActor");

	/** Optional transition override; when null, falls back to TransitionTable -> ExitTransition -> EnterTransition -> Cut. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	TObjectPtr<UComposableCameraTransitionDataAsset> TransitionOverride;

	/** Pose preservation and initial transform settings passed to camera activation. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Transition")
	FComposableCameraActivateParams ActivationParams;

	/**
	 * Seconds this rule must remain the top-scoring candidate continuously before preempting the active rule.
	 * Filters 1-frame tag/velocity jitter without transition thrashing.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hysteresis", meta = (ClampMin = "0.0", UIMin = "0.0", Units = "s"))
	float ActivationDelay = 0.0f;

	/**
	 * Minimum seconds this rule stays latched after activation before normal rules can preempt it
	 * (unless the challenger sets bIgnoreMinDurationPreemption = true).
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hysteresis", meta = (ClampMin = "0.0", UIMin = "0.0", Units = "s"))
	float MinActiveDuration = 0.0f;

	/** Allows emergency rules (e.g. LockOn / Death / Finisher) to bypass the current rule's MinActiveDuration lock. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Hysteresis")
	bool bIgnoreMinDurationPreemption = false;

	/** Update DisplayTitle for Details array headers. */
	void RefreshDisplayTitle(int32 RuleIndex);

	/** Resolve the underlying UComposableCameraTypeAsset (loading if needed during Preload) and optional DataTable row. */
	UComposableCameraTypeAsset* ResolveTypeAsset(const FComposableCameraParameterTableRow** OutResolvedRow = nullptr, bool bAllowSynchronousLoad = true) const;

	/** Build the runtime FComposableCameraParameterBlock including SubjectActor auto-injection. */
	void BuildParameterBlock(
		const UComposableCameraTypeAsset& TypeAsset,
		AActor* SubjectActor,
		const FComposableCameraParameterTableRow* OptionalRow,
		FComposableCameraParameterBlock& OutParameters,
		const FString& SourceDescription) const;
};

/**
 * Data-driven rule table consumed by UComposableCameraAutoDirectorComponent to automate gameplay
 * camera selection from GameplayTags and lightweight conditions without Tick/Branch spaghetti.
 */
UCLASS(BlueprintType, ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraAutoDirectorDataAsset : public UPrimaryDataAsset
{
	GENERATED_BODY()

public:
	/** How winning rules activate onto the PCM's Tier-1 ContextStack. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Context")
	EComposableCameraAutoDirectorContextPolicy ContextPolicy = EComposableCameraAutoDirectorContextPolicy::BaseContext;

	/**
	 * Named context targeted when ContextPolicy == BaseContext.
	 * Leave NAME_None to target the foundational base context from Project Settings automatically.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Context",
		meta = (EditCondition = "ContextPolicy == EComposableCameraAutoDirectorContextPolicy::BaseContext",
			EditConditionHides,
			GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames"))
	FName TargetContextName = NAME_None;

	/** Debug name hint used when ContextPolicy == ManagedTemporaryContext pushes a temporary context. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Context",
		meta = (EditCondition = "ContextPolicy == EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext",
			EditConditionHides))
	FName TemporaryContextDebugName = TEXT("AutoDirector");

	/** Optional transition override used when ManagedTemporaryContext pops back to the underlying context. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Context",
		meta = (EditCondition = "ContextPolicy == EComposableCameraAutoDirectorContextPolicy::ManagedTemporaryContext",
			EditConditionHides))
	TObjectPtr<UComposableCameraTransitionDataAsset> PopTransitionOverride;

	/** Priority-evaluated camera selection rules. Higher Priority wins; array order breaks ties. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Rules", meta = (TitleProperty = "DisplayTitle"))
	TArray<FComposableCameraAutoDirectorRule> Rules;

	/** Preload all soft-referenced CameraTypeAssets and refresh rule titles. */
	void PreloadAssets();

	/** Refresh DisplayTitle strings on all rules. */
	void RefreshRuleTitles();

	virtual void PostLoad() override;
	virtual FPrimaryAssetId GetPrimaryAssetId() const override;

#if WITH_EDITOR
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif
};
