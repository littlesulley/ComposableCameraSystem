// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Core/ComposableCameraParameterBlock.h"
#include "Patches/ComposableCameraPatchTypes.h"
#include "Transitions/ComposableCameraTransitionBase.h"
#include "MovieSceneSequencePlaybackSettings.h"
#include "UObject/UnrealType.h"
#include "ComposableCameraBlueprintLibrary.generated.h"

class AComposableCameraPlayerCameraManager;
class UComposableCameraTransitionDataAsset;
class UAsyncPlayCutsceneSequence;
class ULevelSequence;
class UComposableCameraTypeAsset;
class UComposableCameraModifierBase;
class UComposableCameraActionBase;
class UComposableCameraActionTypeAsset;
class UComposableCameraInstance;
class UDataTable;
class UComposableCameraPatchTypeAsset;
class UComposableCameraPatchHandle;
struct FComposableCameraPatchActivateParams;

/**
 * Blueprint library.
 */
UCLASS(ClassGroup = ComposableCameraSystem)
class COMPOSABLECAMERASYSTEM_API UComposableCameraBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	/** Activate a composable camera from a Camera Type Asset (data-driven workflow). \n
	 * The type asset defines the node composition, exposed parameters, internal variables, and default transition. \n
	 *
	 * This function is hidden from the Blueprint palette because designers should author
	 * activation calls through UK2Node_ActivateComposableCamera instead - that K2 node
	 * generates a typed pin per exposed parameter and expands into this call at compile
	 * time. Exposing the raw FComposableCameraParameterBlock form in the BP menu would
	 * create a second, untyped, strictly worse workflow alongside the K2 node.
	 *
	 * @param WorldContextObject World context object. \n
	 * @param PlayerIndex Player index (0 for single player). \n
	 * @param CameraTypeAsset The camera type data asset to instantiate. \n
	 * @param ContextName Optional context name. If valid, the camera activates in the specified context (auto-pushing if needed). If NAME_None, activates in the current active context. \n
	 * @param TransitionOverride Optional transition. If nullptr, the type asset's EnterTransition is used. \n
	 * @param Parameters Parameter block with exposed parameter values for this camera type. \n
	 * @param ActivationParams Parameters to define transient, lifetime, and pose preservation behavior. \n
	 * @return The activated camera instance.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject"))
	static UComposableCameraInstance* ActivateComposableCameraFromTypeAsset(
		const UObject* WorldContextObject,
		int32 PlayerIndex,
		UComposableCameraTypeAsset* CameraTypeAsset,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		UComposableCameraTransitionDataAsset* TransitionOverride,
		FComposableCameraParameterBlock Parameters,
		FComposableCameraActivateParams ActivationParams);

	/** Activate a composable camera from a DataTable row.
	 *
	 * The row is expected to be of type FComposableCameraParameterTableRow. The
	 * row's CameraType is sync-loaded and its Parameters.Values map is parsed via
	 * FComposableCameraParameterBlock::ApplyStringValue using the type's exposed
	 * parameters. Parse failures are logged to LogComposableCameraSystem and
	 * fall back to the node pin's authored default so activation never
	 * refuses to proceed on a single bad cell; parameters with no valid source
	 * at all end up at the runtime data block's zero-initialized default.
	 *
	 * If OverrideParameters is non-empty, its entries take precedence over the
	 * row-parsed values - an override entry for a given name replaces the row
	 * value entirely. This is how the K2 node's "Add Override Pin" feature works:
	 * the row provides the base configuration, and the override block carries
	 * per-call-site adjustments authored on the K2 node's dynamic pins.
	 *
	 * This function is hidden from the Blueprint palette because designers should
	 * author DataTable-driven activation calls through UK2Node_ActivateComposableCameraFromDataTable
	 * instead - that K2 node provides a row-struct-filtered DataTable asset picker
	 * and a live row-name dropdown, and expands into this call at compile time.
	 *
	 * @param WorldContextObject   World context object.
	 * @param PlayerIndex          Player index (0 for single player).
	 * @param DataTable            DataTable asset containing the row.
	 * @param RowName              Name of the row to activate.  The row's
	 *                             ActivationParams struct is used directly.
	 * @param OverrideParameters   Optional per-call-site overrides that take
	 *                             precedence over the row's string-map values.
	 * @return The activated camera instance, or nullptr on failure.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Camera",
		meta = (WorldContext = "WorldContextObject", DisplayName = "Activate Camera From Data Table"))
	static UComposableCameraInstance* ActivateComposableCameraFromDataTable(
		const UObject* WorldContextObject,
		int32 PlayerIndex,
		UDataTable* DataTable,
		FName RowName,
		FComposableCameraParameterBlock OverrideParameters);

	/**
	 * Create and register a PlayCutsceneSequence action. Does NOT call Activate().
	 *
	 * This is BlueprintInternalUseOnly because the Blueprint entry point is
	 * UK2Node_PlayCutsceneSequence, which calls this function in its ExpandNode
	 * and then binds delegates + calls Activate() as separate expansion steps.
	 *
	 * The factory lives here (not on UAsyncPlayCutsceneSequence) to prevent
	 * UK2Node_AsyncAction from auto-registering a second, broken async node.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly,
		Category = "ComposableCameraSystem|LevelSequence",
		meta = (WorldContext = "WorldContextObject"))
	static UAsyncPlayCutsceneSequence* PlayCutsceneSequence(
		UObject* WorldContextObject,
		ULevelSequence* InLevelSequence,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		UComposableCameraTransitionDataAsset* EnterTransition = nullptr,
		FMovieSceneSequencePlaybackSettings PlaybackSettings = FMovieSceneSequencePlaybackSettings());

	/** Terminate the current camera - pops the active (top) context off the stack.
	 * The previous context resumes with an optional transition. Cannot pop the base context.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param TransitionOverride Optional transition. If nullptr, falls back to the resume camera's EnterTransition. \n
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Context", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static void TerminateCurrentCamera(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* PlayerCameraManager = nullptr,
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		FComposableCameraActivateParams ActivationParams = FComposableCameraActivateParams());

	/** Pop a specific camera context by name.
	 * If this is the active context, the previous context resumes with an optional transition.
	 * Cannot pop the base context if it is the last one remaining.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param ContextName The name identifying which context to pop. \n
	 * @param TransitionOverride Optional transition. If nullptr, falls back to the resume camera's EnterTransition. \n
	 * @param ActivationParams Optional activation params for the resume camera.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Context", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static void PopCameraContext(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		UComposableCameraTransitionDataAsset* TransitionOverride = nullptr,
		FComposableCameraActivateParams ActivationParams = FComposableCameraActivateParams());

	/** Get the current depth of the camera context stack.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @return The number of contexts on the stack (1 = base context only).
	 */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Context", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static int32 GetCameraContextStackDepth(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* PlayerCameraManager = nullptr);

	/** Get the name of the currently active (top) context.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager Optional player camera manager (auto-resolves Player 0 when nullptr). \n
	 * @return The active context's name.
	 */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Context", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static FName GetActiveContextName(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* PlayerCameraManager = nullptr);

	/** Add a modifier data asset. The Add Camera Modifier K2 node is the palette entry;
	 * this internal function remains available to existing Blueprint nodes and C++.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param ModifierAsset Data asset for modifiers to add.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject"))
	static void AddModifier(const UObject* WorldContextObject, AComposableCameraPlayerCameraManager* PlayerCameraManager, UComposableCameraNodeModifierDataAsset* ModifierAsset);

	/** Remove a modifier data asset.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param ModifierAsset Data asset for modifiers to remove.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static void RemoveModifier(const UObject* WorldContextObject, AComposableCameraPlayerCameraManager* PlayerCameraManager, UComposableCameraNodeModifierDataAsset* ModifierAsset);
	
	/** Add a camera action. Each call creates a separate instance.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param ActionClass The class of action you want to add. \n
	 * @param bOnlyForCurrentCamera If true, bind only to the current camera; it may keep ticking as a blend source.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject", DeterminesOutputType = "ActionClass", AdvancedDisplay = "PlayerCameraManager"))
	static UComposableCameraActionBase* AddAction(const UObject* WorldContextObject, AComposableCameraPlayerCameraManager* PlayerCameraManager, TSubclassOf<UComposableCameraActionBase> ActionClass, bool bOnlyForCurrentCamera = false);

	/** Add a duplicated Action template with caller values applied before registration.
	 * The custom K2 node supplies typed pins; this raw entry accepts C++ blocks. */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Action",
		meta = (WorldContext = "WorldContextObject"))
	static UComposableCameraActionBase* AddActionFromAsset(
		const UObject* WorldContextObject,
		AComposableCameraPlayerCameraManager* PlayerCameraManager,
		UComposableCameraActionTypeAsset* ActionAsset,
		bool bOnlyForCurrentCamera,
		const FComposableCameraParameterBlock& Parameters);

	/** Remove one instance by the handle returned from AddAction/AddActionFromAsset. */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Action")
	static void RemoveActionInstance(UComposableCameraActionBase* Action);

	/** Expire a camera action.
	 * @param WorldContextObject World context object. \n
	 * @param PlayerCameraManager The player camera manager, must be a ComposableCameraPlayerCameraManager. \n
	 * @param ActionClass The class of action you want to expire.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject", AdvancedDisplay = "PlayerCameraManager"))
	static void ExpireAction(const UObject* WorldContextObject, AComposableCameraPlayerCameraManager* PlayerCameraManager, TSubclassOf<UComposableCameraActionBase> ActionClass);

	/** Get player camera manager and cast it to ComposableCameraPlayerCameraManager. Can be null if it's not the type.
	 * @param Index Player index.
	 */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Camera", meta = (WorldContext = "WorldContextObject"))
	static AComposableCameraPlayerCameraManager* GetComposableCameraPlayerCameraManager(const UObject* WorldContextObject, int Index = 0);

	//  Camera Patch 
	//
	// BP authors interact with AddCameraPatch through UK2Node_AddCameraPatch,
	// which generates a typed pin per exposed parameter / exposed variable on
	// the selected PatchAsset and expands into the call below at compile time.
	// The raw library entry is BlueprintInternalUseOnly so the untyped form
	// (with a hand-built FComposableCameraParameterBlock) doesn't compete with
	// the K2 node in the palette.

	/**
	 * Add a Camera Patch on the active context's Director, or on a named
	 * context if ContextName is non-None.
	 *
	 * Hidden from the Blueprint palette - designers should author this through
	 * UK2Node_AddCameraPatch, which generates a typed pin per exposed parameter
	 * / exposed variable on the chosen Patch asset and expands into this call
	 * at compile time.
	 *
	 * @param PlayerIndex   Player index (0 for single player). Resolved to a
	 *                      UComposableCameraPlayerCameraManager via
	 *                      GetComposableCameraPlayerCameraManager - matches
	 *                      ActivateComposableCameraFromTypeAsset's PlayerIndex
	 *                      surface so the two K2 nodes feel like siblings.
	 * @param PatchAsset    The Patch type asset (a subclass of CameraTypeAsset).
	 * @param ContextName   NAME_None -> target the current active context (the
	 *                      common case). Otherwise the context with that name
	 *                      must already be on the stack - the patch attaches to
	 *                      THAT context's Director, even if it is currently
	 *                      buried below the active context. Patches on a buried
	 *                      context tick (their Director's Evaluate still runs)
	 *                      but are not user-visible until the context returns
	 *                      to the top - useful for staging gameplay overlays
	 *                      while a cutscene is playing.
	 * @param Params        Envelope / lifetime / composition activation parameters; see FComposableCameraPatchActivateParams docs for sentinels.
	 * @param Parameters    Exposed-parameter / exposed-variable values for the Patch evaluator. Same keyspace as the block accepted by ActivateComposableCameraFromTypeAsset.
	 * @return              A handle to the added Patch (nullptr on rejection - see log warning for the reason).
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Patch", meta = (WorldContext = "WorldContextObject"))
	static UComposableCameraPatchHandle* AddCameraPatch(
		const UObject* WorldContextObject,
		int32 PlayerIndex,
		UComposableCameraPatchTypeAsset* PatchAsset,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		FComposableCameraPatchActivateParams Params,
		FComposableCameraParameterBlock Parameters);

	/**
	 * Frame-polled continuous Camera Patch request (expanded from UK2Node_RequestCameraPatchThisFrame).
	 * Keeps a single frame-polled Patch instance alive as long as called each frame and automatically
	 * fades it out via ExitDuration on the first frame it is no longer requested.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Patch", meta = (WorldContext = "WorldContextObject"))
	static void RequestCameraPatchThisFrame(
		const UObject* WorldContextObject,
		int32 PlayerIndex,
		UComposableCameraPatchTypeAsset* PatchAsset,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		bool bGlobalPatch,
		FComposableCameraPatchActivateParams Params,
		FComposableCameraParameterBlock Parameters);

	/**
	 * Compute radial distance attenuation [0..1] for a spatial world Camera Patch / shake.
	 */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	static float ComputeWorldCameraPatchAttenuation(
		FVector Epicenter,
		FVector ListenerLocation,
		float InnerRadius,
		float OuterRadius,
		float Falloff = 1.0f);

	/**
	 * Trigger a radially distance-attenuated Camera Patch on all local ComposableCameraPlayerCameraManagers
	 * within OuterRadius of Epicenter (expanded from UK2Node_AddWorldCameraPatch).
	 * Each accepted listener samples distance to this fixed epicenter every frame. At or beyond
	 * OuterRadius the effect is silent. Returning before expiration restores the current falloff.
	 * Attaches to each affected player's GlobalPatchManager so world shakes survive context switches.
	 *
	 * @return Number of local players within range that received the Patch.
	 */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Patch", meta = (WorldContext = "WorldContextObject"))
	static int32 AddWorldCameraPatch(
		const UObject* WorldContextObject,
		UComposableCameraPatchTypeAsset* PatchAsset,
		FVector Epicenter,
		float InnerRadius,
		float OuterRadius,
		float Falloff,
		bool bOrientTowardsEpicenter,
		FComposableCameraPatchActivateParams Params,
		FComposableCameraParameterBlock Parameters);

	/** K2 expansion for callers that use the handles. Count-only calls skip collecting the array. */
	UFUNCTION(BlueprintCallable, BlueprintInternalUseOnly, Category = "ComposableCameraSystem|Patch", meta = (WorldContext = "WorldContextObject"))
	static int32 AddWorldCameraPatchAndGetHandles(
		const UObject* WorldContextObject,
		UComposableCameraPatchTypeAsset* PatchAsset,
		FVector Epicenter,
		float InnerRadius,
		float OuterRadius,
		float Falloff,
		bool bOrientTowardsEpicenter,
		FComposableCameraPatchActivateParams Params,
		FComposableCameraParameterBlock Parameters,
		TArray<UComposableCameraPatchHandle*>& PatchHandles);

	/** C++ entry point identical to AddWorldCameraPatch that optionally collects spawned per-player Patch handles. */
	static int32 AddWorldCameraPatchWithHandles(
		const UObject* WorldContextObject,
		UComposableCameraPatchTypeAsset* PatchAsset,
		const FVector& Epicenter,
		float InnerRadius,
		float OuterRadius,
		float Falloff,
		bool bOrientTowardsEpicenter,
		const FComposableCameraPatchActivateParams& Params,
		const FComposableCameraParameterBlock& Parameters,
		TArray<UComposableCameraPatchHandle*>* OutSpawnedHandles);

	/**
	 * Manually retire a Patch by its handle. Flips the Patch to Exiting via
	 * the normal envelope ramp; the actual removal happens at the end of the
	 * next Apply pass.
	 *
	 * @param Handle               Handle from Add Camera Patch or one element of Add World Camera Patch's Patch Handles.
	 * @param ExitDurationOverride < 0 -> use the Patch's authored ExitDuration. >= 0 replaces the per-Patch ExitDuration (pass 0 for an instant cut-off).
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch")
	static void ExpireCameraPatch(UComposableCameraPatchHandle* Handle, float ExitDurationOverride = -1.f);

	/**
	 * Stop the world patches in a saved Patch Handles array from Add World Camera Patch.
	 * Each handle follows the instance on its original player, even outside the radius.
	 * Empty, expired, ignored and non-world handles are safe to pass.
	 *
	 * @param PatchHandles         Save the array from Add World Camera Patch to stop those instances later.
	 * @param ExitDurationOverride Negative uses each patch's exit duration. Zero stops immediately.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch", meta = (Keywords = "stop remove shake"))
	static void ExpireWorldCameraPatch(const TArray<UComposableCameraPatchHandle*>& PatchHandles, float ExitDurationOverride = -1.f);

	/**
	 * Soft-expire every active Patch on the named context's Director. Each
	 * Patch flips to Exiting via its normal envelope ramp - mid-Entering
	 * patches fade out from their current alpha rather than popping to 1
	 * first. Already-Exiting / Expired patches are left alone (idempotent).
	 *
	 * @param ContextName          The context whose Director's PatchManager to sweep. NAME_None -> active context.
	 * @param ExitDurationOverride < 0 -> each patch keeps its own ExitDuration. >= 0 replaces every patch's ExitDuration uniformly.
	 */
	UFUNCTION(BlueprintCallable, Category = "ComposableCameraSystem|Patch", meta = (WorldContext = "WorldContextObject"))
	static void ExpireAllPatchesOnContext(
		const UObject* WorldContextObject,
		int32 PlayerIndex,
		UPARAM(meta = (GetOptions = "ComposableCameraSystem.ComposableCameraProjectSettings.GetContextNames")) FName ContextName,
		float ExitDurationOverride = -1.f);

	//  Camera Patch - handle introspection (BP-pure) 
	//
	// All four are weak-handle-safe: a stale handle (instance destroyed)
	// returns false / Expired / 0 / 0 respectively. Callers do NOT need to
	// null-check the handle on every call - a null handle is treated the same
	// as a stale one. Match the 12.1 surface of PatchSystemProposal.

	/** True iff the handle's instance is still alive AND in Entering / Active phase. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	static bool IsPatchActive(const UComposableCameraPatchHandle* Handle);

	/** Current lifecycle phase. Returns Expired when the handle is stale. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	static EComposableCameraPatchPhase GetPatchPhase(const UComposableCameraPatchHandle* Handle);

	/** Current envelope alpha [0..1]. Returns 0 when the handle is stale. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	static float GetPatchAlpha(const UComposableCameraPatchHandle* Handle);

	/** Cumulative time spent in Active phase (seconds). The Duration channel
	 *  fires when this reaches the Patch's resolved Duration. Returns 0 for a
	 *  stale handle or a Patch that hasn't reached Active yet. */
	UFUNCTION(BlueprintPure, Category = "ComposableCameraSystem|Patch")
	static float GetPatchElapsedTime(const UComposableCameraPatchHandle* Handle);

	/** Custom thunk function for setting a single value in a ParameterBlock.
	 * Used internally by UK2Node_ActivateComposableCamera to fill the parameter block at compile time.
	 * @param ParameterBlock The parameter block to modify.
	 * @param ParameterName The parameter name key.
	 * @param Value The value to set (type-erased via CustomStructureParam).
	 */
	UFUNCTION(BlueprintCallable, CustomThunk, meta = (BlueprintInternalUseOnly = "true", CustomStructureParam = "Value", AutoCreateRefTerm = "Value"))
	static void SetParameterBlockValue(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, const int32& Value);
	DECLARE_FUNCTION(execSetParameterBlockValue);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FVector MakeLiteralVector(FVector Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FVector4 MakeLiteralVector4(FVector4 Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FVector2D MakeLiteralVector2D(FVector2D Value);
	
	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FRotator MakeLiteralRotator(FRotator Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FTransform MakeLiteralTransform(FTransform Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintInternalUseOnly="true"))
	static UObject* MakeLiteralObject(UObject* Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static FName MakeLiteralName(FName Value);

	UFUNCTION(BlueprintPure, meta=(BlueprintThreadSafe, BlueprintInternalUseOnly="true"))
	static uint8 MakeLiteralByte(uint8 Value);

	//  Typed Parameter Block Setters 
	//
	// These exist to bypass a UE 5.6 BP compiler bug where bytecode emitted
	// for a CustomStructureParam wildcard arg routed through a MakeLiteralStruct
	// intermediate (the path the K2 ExpandNode takes for pin-default struct
	// literals) mis-types the wildcard's FProperty to the function's FIRST
	// parameter type instead of the actually-wired type. The wildcard
	// SetParameterBlockValue above is kept for pin types that genuinely need
	// runtime FProperty inspection (Enum width normalization, arbitrary
	// non-POD USTRUCT). Every other pin type maps to a typed setter below
	// so the BP compiler sees a concrete-typed parameter and the bug doesn't
	// trigger.
	//
	// All setters are BlueprintInternalUseOnly -- they exist solely as
	// SetFromFunction targets for K2 ExpandNode dispatch, never for direct
	// authoring.

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockBool(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, bool Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockInt32(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, int32 Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockFloat(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, float Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockDouble(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, double Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockName(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FName Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockVector2D(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector2D Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockVector(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockVector4(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FVector4 Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockRotator(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FRotator Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockTransform(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FTransform Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockFloatInterval(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, FFloatInterval Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockActor(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, AActor* Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockObject(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, UObject* Value);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void ResetParameterBlock(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock);

	UFUNCTION(BlueprintCallable, meta=(BlueprintInternalUseOnly="true"))
	static void SetParameterBlockStructFromString(UPARAM(ref) FComposableCameraParameterBlock& ParameterBlock, FName ParameterName, UScriptStruct* StructType, const FString& ValueString);
};
