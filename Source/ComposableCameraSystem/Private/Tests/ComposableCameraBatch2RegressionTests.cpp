// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Actions/ComposableCameraResetPitchAction.h"
#include "AsyncActions/AsyncFloatCurveEvaluator.h"
#include "Camera/CameraActor.h"
#include "Camera/CameraComponent.h"
#include "Cameras/ComposableCameraCameraBase.h"
#include "Components/SphereComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Core/ComposableCameraContextStack.h"
#include "Core/ComposableCameraDirector.h"
#include "Core/ComposableCameraEvaluator.h"
#include "Core/ComposableCameraInstance.h"
#include "Core/ComposableCameraPlayerCameraManager.h"
#include "Curves/CurveFloat.h"
#include "DataAssets/ComposableCameraMeshProfile.h"
#include "DataAssets/ComposableCameraPatchTypeAsset.h"
#include "DataAssets/ComposableCameraTargetInfo.h"
#include "DataAssets/ComposableCameraTransitionDataAsset.h"
#include "DataAssets/ComposableCameraTypeAsset.h"
#include "Debug/ComposableCameraTraceTypes.h"
#include "Engine/Engine.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/World.h"
#include "Interpolator/ComposableCameraIIRInterpolator.h"
#include "Interpolator/ComposableCameraSpringDamperInterpolator.h"
#include "LevelSequence/ComposableCameraTypeAssetReference.h"
#include "MeshCamera/ComposableCameraMeshSurfaceStorageActor.h"
#include "MeshCamera/ComposableCameraMeshWorldSubsystem.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "MovieScene/ComposableCameraInstanceData.h"
#include "MovieScene/MovieSceneComposableCameraPatchSection.h"
#include "Nodes/ComposableCameraCameraOffsetNode.h"
#include "Nodes/ComposableCameraFieldOfViewNode.h"
#include "Nodes/ComposableCameraImpulseResolutionNode.h"
#include "Nodes/ComposableCameraLookAtNode.h"
#include "Nodes/ComposableCameraMixingCameraNode.h"
#include "Nodes/ComposableCameraViewTargetProxyNode.h"
#include "Serialization/BufferArchive.h"
#include "Transitions/ComposableCameraCylindricalTransition.h"
#include "Transitions/ComposableCameraLinearTransition.h"
#include "Transitions/ComposableCameraSplineTransition.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"
#include "Utils/ComposableCameraImpulseSphere.h"
#include "Utils/ComposableCameraProjectSettings.h"

namespace
{
	struct FBatch2TestWorldScope
	{
		TObjectPtr<UWorld> World = nullptr;
		APlayerController* PC = nullptr;
		AComposableCameraPlayerCameraManager* PCM = nullptr;

		explicit FBatch2TestWorldScope(bool bSpawnPlayerAndPCM = true)
		{
			World = UWorld::CreateWorld(EWorldType::Game, false);
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			World->InitializeActorsForPlay(FURL());
			World->BeginPlay();

			if (bSpawnPlayerAndPCM)
			{
				PC = World->SpawnActor<APlayerController>();
				PCM = World->SpawnActor<AComposableCameraPlayerCameraManager>();
				if (PC && PCM)
				{
					PCM->bUseClientSideCameraUpdates = false;
					PC->PlayerCameraManager = PCM;
					PCM->InitializeFor(PC);
				}
			}
		}

		~FBatch2TestWorldScope()
		{
			if (PC)
			{
				PC->PlayerCameraManager = nullptr;
			}
			if (World)
			{
				GEngine->DestroyWorldContext(World);
				World->DestroyWorld(false);
			}
		}
	};

	void AddBatch2MeshQuad(
		FComposableCameraMeshSurfaceAuthoringData& Source,
		const FGuid& LayerId,
		float MinX,
		float MaxX,
		float MinY,
		float MaxY,
		float Z = 0.f)
	{
		const int32 Base = Source.Vertices.Num();
		Source.Vertices.Append({
			FVector3f(MinX, MinY, Z),
			FVector3f(MaxX, MinY, Z),
			FVector3f(MaxX, MaxY, Z),
			FVector3f(MinX, MaxY, Z)
		});
		Source.Indices.Append({ Base, Base + 1, Base + 2, Base, Base + 2, Base + 3 });
		Source.TriangleLayerIds.Append({ LayerId, LayerId });
	}
}

// ============================================================================
// 1. CORE-05, CORE-07, CORE-08: FrameCounter==0 sentinel, empty-source inter-context blend, SetViewTarget implicit context
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FCCSReviewViewTargetFallbackTest,
	"ComposableCameraSystem.Review.ViewTargetFallbackAfterImplicitPop",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FCCSReviewViewTargetFallbackTest::RunTest(const FString&)
{
	TGuardValue<TArray<FName>> ContextsGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames, TArray<FName>{ TEXT("Gameplay") });
	FBatch2TestWorldScope Scope;
	UTEST_NOT_NULL("PCM created", Scope.PCM);
	UTEST_NULL("No authored base camera", Scope.PCM->GetRunningCamera());
	ACameraActor* External = Scope.World->SpawnActor<ACameraActor>(FVector(900, 0, 200), FRotator::ZeroRotator);
	AActor* Fallback = Scope.World->SpawnActor<AStaticMeshActor>(FVector(-310, 0, 80), FRotator::ZeroRotator);
	UTEST_NOT_NULL("External camera created", External);
	UTEST_NOT_NULL("Noncamera target created", Fallback);
	Scope.PCM->SetViewTarget(External);
	Scope.PCM->UpdateCamera(0.016f);
	UTEST_TRUE("Implicit camera projected", Scope.PCM->GetCameraCacheView().Location.Equals(External->GetActorLocation(), 0.01));

	Scope.PCM->SetViewTarget(Fallback);
	UTEST_NULL("No CCS camera remains after pop", Scope.PCM->GetRunningCamera());
	FMinimalViewInfo Expected;
	Fallback->CalcCamera(0.016f, Expected);
	for (int32 Frame = 0; Frame < 2; ++Frame)
	{
		Scope.PCM->UpdateCamera(0.016f);
		TestTrue(TEXT("Engine ViewTarget replaces stale CCS view"),
			Scope.PCM->GetCameraCacheView().Location.Equals(Expected.Location, 0.01));
	}
	Scope.PCM->SetViewTarget(External);
	Scope.PCM->UpdateCamera(0.016f);
	TestTrue(TEXT("CCS can reacquire after fallback"), Scope.PCM->GetCameraCacheView().Location.Equals(External->GetActorLocation(), 0.01));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2CoreFixesTest,
	"ComposableCameraSystem.Batch2.Core.FrameZeroSentinelAndEmptySourceBlend",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2CoreFixesTest::RunTest(const FString& Parameters)
{
	TGuardValue<TArray<FName>> ContextsGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Gameplay"), TEXT("EmptyBase"), TEXT("OverlayCtx") });

	FBatch2TestWorldScope Scope(/*bSpawnPlayerAndPCM=*/true);
	UTEST_NOT_NULL("PCM valid", Scope.PCM);

	// CORE-05: FComposableCameraEvaluator must not skip evaluation on GFrameCounter == 0.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Type.Get());
		OffsetNode->CameraOffset = FVector(10.0, 20.0, 30.0);
		Type->NodeTemplates.Add(OffsetNode);
		Type->ExecutionOrder.Add(0);
		Type->Build(false);

		FComposableCameraEvaluator Eval;
		Eval.ForcePoses(FTransform::Identity);
		Eval.BindContext(Scope.PCM, Scope.PCM);
		Eval.BuildFromTypeAsset(Type.Get(), FComposableCameraParameterBlock{});
		Eval.BeginPlayEvaluator();

		const uint64 SavedFrameCounter = GFrameCounter;
		GFrameCounter = 0;
		ON_SCOPE_EXIT
		{
			GFrameCounter = SavedFrameCounter;
		};

		const FComposableCameraPose PoseAtFrameZero = Eval.TickEvaluator(1.f / 60.f);
		UTEST_TRUE("Frame 0 ticks node instead of hitting sentinel cache",
			PoseAtFrameZero.Position.Equals(FVector(10.0, 20.0, 30.0), 1e-2));
		Eval.StopEvaluation();
		Eval.TeardownNodes();
	}

	// CORE-07: Switching to a new context when the base context has NO active camera
	// must NOT blend from world origin (0,0,0).
	{
		UComposableCameraContextStack* Stack = NewObject<UComposableCameraContextStack>(Scope.PCM);
		UComposableCameraDirector* BaseDir = Stack->EnsureContext(Scope.PCM, TEXT("EmptyBase"));
		UTEST_NOT_NULL("Base director created", BaseDir);

		TStrongObjectPtr<UComposableCameraTypeAsset> TargetType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraCameraOffsetNode* TargetOffset = NewObject<UComposableCameraCameraOffsetNode>(TargetType.Get());
		TargetOffset->CameraOffset = FVector(500.0, 600.0, 700.0);
		TargetType->NodeTemplates.Add(TargetOffset);
		TargetType->ExecutionOrder.Add(0);
		TargetType->Build(false);

		UComposableCameraDirector* OverlayDir = Stack->EnsureContext(Scope.PCM, TEXT("OverlayCtx"));
		UTEST_NOT_NULL("Overlay director created", OverlayDir);

		UComposableCameraLinearTransition* Trans = NewObject<UComposableCameraLinearTransition>(GetTransientPackage());
		Trans->SetTransitionTime(1.0f);

		FComposableCameraActivateParams Params;
		UComposableCameraInstance* NewCam = OverlayDir->ActivateNewCameraFromTypeAssetWithReferenceSource(
			Scope.PCM,
			TargetType.Get(),
			FComposableCameraParameterBlock{},
			Trans,
			Params,
			BaseDir);
		UTEST_NOT_NULL("Camera activated on overlay context", NewCam);

		++GFrameCounter;
		const FComposableCameraPose OutPose = Stack->Evaluate(0.1f);
		UTEST_TRUE("Empty source context does not drag target toward (0,0,0)",
			OutPose.Position.Equals(FVector(500.0, 600.0, 700.0), 1e-2));
	}

	// CORE-08: SetViewTarget to an external ACameraActor pushes scoped implicit context,
	// and SetViewTarget back to a non-camera actor pops it cleanly.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> GameplayType(NewObject<UComposableCameraTypeAsset>(GetTransientPackage()));
		UComposableCameraCameraOffsetNode* GameplayOffset = NewObject<UComposableCameraCameraOffsetNode>(GameplayType.Get());
		GameplayOffset->CameraOffset = FVector(0.0, 0.0, 150.0);
		GameplayType->NodeTemplates.Add(GameplayOffset);
		GameplayType->ExecutionOrder.Add(0);
		GameplayType->Build(false);

		Scope.PCM->ActivateNewCameraFromTypeAsset(
			GameplayType.Get(),
			nullptr,
			FComposableCameraActivateParams{},
			FComposableCameraParameterBlock{},
			FName(TEXT("Gameplay")));
		const int32 BaseDepth = Scope.PCM->GetContextStackDepth();

		ACameraActor* ExternalCam = Scope.World->SpawnActor<ACameraActor>(FVector(900.0, 0.0, 200.0), FRotator::ZeroRotator);
		AActor* DummyPawnLikeActor = Scope.World->SpawnActor<AStaticMeshActor>(FVector::ZeroVector, FRotator::ZeroRotator);
		UTEST_NOT_NULL("External ACameraActor spawned", ExternalCam);
		UTEST_NOT_NULL("Non-camera target spawned", DummyPawnLikeActor);

		Scope.PCM->SetViewTarget(ExternalCam);
		UTEST_EQUAL("SetViewTarget(CameraActor) pushes temporary implicit context",
			Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

		++GFrameCounter;
		Scope.PCM->UpdateCamera(1.f / 60.f);
		UTEST_TRUE("Implicit ViewTargetProxy tracks ACameraActor location",
			Scope.PCM->GetCameraCacheView().Location.Equals(FVector(900.0, 0.0, 200.0), 1.0));

		Scope.PCM->SetViewTarget(DummyPawnLikeActor);
		UTEST_EQUAL("SetViewTarget(NonCameraActor) pops implicit context",
			Scope.PCM->GetContextStackDepth(), BaseDepth);
	}

	return true;
}

// ============================================================================
// 2. ML-R4: Mesh Layer bTraceComplex default & ExitSurfaceTolerance hysteresis
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2MeshHysteresisTest,
	"ComposableCameraSystem.Batch2.MeshCamera.ExitHysteresisAndTraceComplex",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2MeshHysteresisTest::RunTest(const FString& Parameters)
{
	FComposableCameraMeshLayerDefinition DefaultLayerDef;
	UTEST_TRUE("MeshLayerDefinition defaults bTraceComplex to true", DefaultLayerDef.bTraceComplex);

	TGuardValue<TArray<FName>> ContextsGuard(
		GetMutableDefault<UComposableCameraProjectSettings>()->ContextNames,
		TArray<FName>{ TEXT("Gameplay") });

	FBatch2TestWorldScope Scope(/*bSpawnPlayerAndPCM=*/true);
	UComposableCameraMeshWorldSubsystem* MeshSub = Scope.World->GetSubsystem<UComposableCameraMeshWorldSubsystem>();
	UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	UTEST_TRUE("Mesh hysteresis test setup valid", Scope.PC && Scope.PCM && MeshSub && CubeMesh);

	Scope.PCM->ActivateNewCamera(
		AComposableCameraCameraBase::StaticClass(),
		static_cast<UComposableCameraTransitionDataAsset*>(nullptr),
		FComposableCameraActivateParams{},
		FOnCameraFinishConstructed{},
		TEXT("Gameplay"));
	const int32 BaseDepth = Scope.PCM->GetContextStackDepth();

	AActor* FloorActor = Scope.World->SpawnActor<AActor>();
	UStaticMeshComponent* FloorComp = NewObject<UStaticMeshComponent>(FloorActor);
	FloorActor->AddInstanceComponent(FloorComp);
	FloorActor->SetRootComponent(FloorComp);
	FloorComp->SetStaticMesh(CubeMesh);
	FloorComp->SetMobility(EComponentMobility::Movable);
	FloorComp->SetCollisionEnabled(ECollisionEnabled::QueryOnly);
	FloorComp->RegisterComponentWithWorld(Scope.World);

	AComposableCameraMeshSurfaceStorageActor* Storage = Scope.World->SpawnActor<AComposableCameraMeshSurfaceStorageActor>();
	UTEST_NOT_NULL("StorageActor valid", Storage);

	TStrongObjectPtr<UComposableCameraMeshProfile> LayerProfile(NewObject<UComposableCameraMeshProfile>(GetTransientPackage()));
	LayerProfile->Type = EComposableCameraMeshProfileType::CameraType;
	UComposableCameraTypeAsset* LayerType = NewObject<UComposableCameraTypeAsset>(LayerProfile.Get());
	UComposableCameraCameraOffsetNode* LayerOffset = NewObject<UComposableCameraCameraOffsetNode>(LayerType);
	LayerOffset->CameraOffset = FVector(0.0, 0.0, 400.0);
	LayerType->NodeTemplates.Add(LayerOffset);
	LayerType->ExecutionOrder.Add(0);
	LayerType->Build(false);
	LayerProfile->Camera.CameraType = LayerType;

	FComposableCameraMeshSurfaceAuthoringData Source;
	FComposableCameraMeshLayerDefinition Layer;
	Layer.LayerId = FGuid::NewGuid();
	Layer.Name = TEXT("HysteresisLayer");
	Layer.Profile = LayerProfile.Get();
	AddBatch2MeshQuad(Source, Layer.LayerId, -200.f, 200.f, -200.f, 200.f, 0.f);
	Storage->SetAuthoringData(TArray<FComposableCameraMeshLayerDefinition>{ Layer }, Source);
	Storage->DispatchBeginPlay();

	FComposableCameraMeshGroundQueryParams Params;
	Params.SurfaceTolerance = 20.0;
	Params.ExitSurfaceTolerance = 60.0;

	auto MakeHitAtZ = [&](double Z) -> FHitResult
	{
		FHitResult Hit(FloorActor, FloorComp, FVector(0.0, 0.0, Z), FVector::UpVector);
		Hit.bBlockingHit = true;
		return Hit;
	};

	// Not yet active: Z = 40 (> SurfaceTolerance 20) must NOT enter.
	UTEST_FALSE("Inactive layer does not enter outside SurfaceTolerance",
		MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtZ(40.0), Params));
	UTEST_EQUAL("Context depth unchanged outside SurfaceTolerance", Scope.PCM->GetContextStackDepth(), BaseDepth);

	// Enter at Z = 10 (<= SurfaceTolerance 20).
	UTEST_TRUE("Layer enters within SurfaceTolerance",
		MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtZ(10.0), Params));
	UTEST_EQUAL("Temporary mesh context pushed on entry", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

	// Retain at Z = 45 (> SurfaceTolerance 20, <= ExitSurfaceTolerance 60).
	UTEST_TRUE("Active layer retained within ExitSurfaceTolerance",
		MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtZ(45.0), Params));
	UTEST_EQUAL("Temporary mesh context retained inside ExitSurfaceTolerance", Scope.PCM->GetContextStackDepth(), BaseDepth + 1);

	// Exit at Z = 75 (> ExitSurfaceTolerance 60).
	UTEST_FALSE("Active layer exits beyond ExitSurfaceTolerance",
		MeshSub->UpdateMeshLayers(Scope.PC, MakeHitAtZ(75.0), Params));
	UTEST_EQUAL("Temporary mesh context popped beyond ExitSurfaceTolerance", Scope.PCM->GetContextStackDepth(), BaseDepth);

	return true;
}

// ============================================================================
// 3. NODE-10..15: Interpolators, Impulse O(dt), Mixing zero-weight, FOV clamp, Proxy CalcCamera, LookAt target loss
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2NodesAndInterpolatorsTest,
	"ComposableCameraSystem.Batch2.Nodes.InterpolatorsImpulseMixingFovProxyAndTargetLoss",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2NodesAndInterpolatorsTest::RunTest(const FString& Parameters)
{
	// NODE-10: SpringDamper zero frequency & near-critical damping + IIR Reset continuity.
	{
		TStrongObjectPtr<UComposableCameraSpringDamperInterpolator> ZeroFreqCfg(NewObject<UComposableCameraSpringDamperInterpolator>());
		ZeroFreqCfg->Frequency = 0.f;
		ZeroFreqCfg->DampRatio = 1.f;
		TSpringDamperInterpolator<double> ZeroFreqSpring(ZeroFreqCfg.Get());
		ZeroFreqSpring.Reset(5.0, 20.0);
		const double ZeroFreqOut = ZeroFreqSpring.Run(1.f / 60.f);
		UTEST_TRUE("Zero-frequency SpringDamper stays finite", FMath::IsFinite(ZeroFreqOut));

		TStrongObjectPtr<UComposableCameraSpringDamperInterpolator> NearCritCfg(NewObject<UComposableCameraSpringDamperInterpolator>());
		NearCritCfg->Frequency = 4.f;
		NearCritCfg->DampRatio = 1.0002f;
		TSpringDamperInterpolator<double> NearCritSpring(NearCritCfg.Get());
		NearCritSpring.Reset(0.0, 100.0);
		const double NearCritOut = NearCritSpring.Run(1.f / 60.f);
		UTEST_TRUE("Near-critical SpringDamper stays finite and advances", FMath::IsFinite(NearCritOut) && NearCritOut > 0.0);

		TIIRInterpolator<double> IIR(5.f, true);
		double Current = 0.0;
		for (int32 Step = 0; Step < 30; ++Step)
		{
			IIR.Reset(Current, 100.0);
			Current = IIR.Run(1.f / 60.f);
		}
		UTEST_TRUE("IIR interpolator converges smoothly across per-frame Reset()", Current > 50.0 && Current <= 100.0);
	}

	FBatch2TestWorldScope Scope(/*bSpawnPlayerAndPCM=*/true);

	// NODE-11: ImpulseSphere non-zero force at distance 0 + ImpulseResolutionNode frame-rate invariance (not O(dt^2)).
	{
		AComposableCameraImpulseSphere* Sphere = Scope.World->SpawnActor<AComposableCameraImpulseSphere>(FVector::ZeroVector, FRotator::ZeroRotator);
		UTEST_NOT_NULL("ImpulseSphere spawned", Sphere);
		Sphere->Radius = 500.f;
		Sphere->ForceCurve.GetRichCurve()->AddKey(0.f, 1000.f);
		Sphere->ForceCurve.GetRichCurve()->AddKey(500.f, 0.f);

		const FVector ZeroDistForce = Sphere->GetForce(FVector::ZeroVector);
		UTEST_TRUE("ImpulseSphere at distance 0 emits non-zero fallback force", !ZeroDistForce.IsNearlyZero());

		auto SimulateImpulseOverHalfSecond = [&](int32 NumSteps) -> double
		{
			UComposableCameraImpulseResolutionNode* ImpulseNode = NewObject<UComposableCameraImpulseResolutionNode>(Scope.PCM);
			ImpulseNode->VelocityDamping = 0.f;
			ImpulseNode->OnInitialize_Implementation();
			ImpulseNode->AddImpulseShape(Sphere);

			FComposableCameraPose Pose;
			Pose.Position = FVector(50.0, 0.0, 0.0);
			const float Dt = 0.5f / static_cast<float>(NumSteps);
			for (int32 i = 0; i < NumSteps; ++i)
			{
				ImpulseNode->TickNode(Dt, Pose, Pose);
			}
			ImpulseNode->OnEvaluationStopped();
			ImpulseNode->OnTeardown();
			return Pose.Position.X - 50.0;
		};

		const double Disp60 = SimulateImpulseOverHalfSecond(30);
		const double Disp120 = SimulateImpulseOverHalfSecond(60);
		UTEST_TRUE("Impulse displacement is positive and frame-rate consistent (not O(dt^2))",
			Disp60 > 10.0 && FMath::IsNearlyEqual(Disp60, Disp120, Disp60 * 0.15));
		Sphere->Destroy();
	}

	// NODE-12: MixingCameraNode with zero weights preserves upstream pose instead of snapping to (0,0,0).
	{
		UComposableCameraMixingCameraNode* MixNode = NewObject<UComposableCameraMixingCameraNode>(Scope.PCM);
		FComposableCameraPose UpstreamPose;
		UpstreamPose.Position = FVector(123.0, 456.0, 789.0);
		UpstreamPose.SetFieldOfViewDegrees(77.0);
		MixNode->TickNode(1.f / 60.f, UpstreamPose, UpstreamPose);
		UTEST_TRUE("Zero-weight MixingCameraNode preserves upstream position",
			UpstreamPose.Position.Equals(FVector(123.0, 456.0, 789.0), 1e-3));
		UTEST_TRUE("Zero-weight MixingCameraNode preserves upstream FOV",
			FMath::IsNearlyEqual(UpstreamPose.GetEffectiveFieldOfView(), 77.0, 1e-3));
	}

	// NODE-13: FieldOfViewNode clamps static FOV to [1, 179].
	{
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Scope.PCM);
		FovNode->bDynamicFov = false;
		FovNode->FieldOfView = 0.f;
		FComposableCameraPose Pose;
		FovNode->TickNode(1.f / 60.f, Pose, Pose);
		UTEST_TRUE("Static FOV 0 clamped to 1 deg", FMath::IsNearlyEqual(Pose.GetEffectiveFieldOfView(), 1.0, 1e-3));
		FovNode->FieldOfView = 240.f;
		FovNode->TickNode(1.f / 60.f, Pose, Pose);
		UTEST_TRUE("Static FOV 240 clamped to 179 deg", FMath::IsNearlyEqual(Pose.GetEffectiveFieldOfView(), 179.0, 1e-3));
	}

	// NODE-14: ViewTargetProxyNode falls back to TargetActor->CalcCamera when no UCameraComponent exists.
	{
		AActor* PlainActor = Scope.World->SpawnActor<AStaticMeshActor>(
			FVector(321.0, 654.0, 987.0), FRotator(10.0, 45.0, 0.0));
		UTEST_NOT_NULL("PlainActor spawned", PlainActor);
		UComposableCameraViewTargetProxyNode* ProxyNode = NewObject<UComposableCameraViewTargetProxyNode>(Scope.PCM);
		ProxyNode->SetViewTargetActor(PlainActor);
		FComposableCameraPose ProxyPose;
		ProxyNode->TickNode(1.f / 60.f, ProxyPose, ProxyPose);
		UTEST_TRUE("ViewTargetProxyNode tracks actor without UCameraComponent via CalcCamera",
			ProxyPose.Position.Equals(FVector(321.0, 654.0, 987.0), 1.0));
		PlainActor->Destroy();
	}

	// NODE-15: LookAtNode caches last valid target location and never whips toward (0,0,0) when target disappears.
	{
		AActor* Target = Scope.World->SpawnActor<AStaticMeshActor>(FVector(0.0, 1000.0, 200.0), FRotator::ZeroRotator);
		UComposableCameraLookAtNode* LookAt = NewObject<UComposableCameraLookAtNode>(Scope.PCM);
		LookAt->OnInitialize_Implementation();
		LookAt->LookAtActor = Target;

		FComposableCameraPose Pose;
		Pose.Position = FVector(500.0, 1000.0, 200.0); // Target is along -X from camera (Yaw = 180), whereas (0,0,0) is toward (-500, -1000, -200)!
		LookAt->TickNode(1.f / 60.f, Pose, Pose);
		const FRotator ValidRot = Pose.Rotation;

		LookAt->LookAtActor = nullptr;
		LookAt->TickNode(1.f / 60.f, Pose, Pose);
		UTEST_TRUE("LookAtNode retains cached target point on actor loss instead of snapping to (0,0,0)",
			Pose.Rotation.Equals(ValidRot, 0.5));
		Target->Destroy();
	}

	return true;
}

// ============================================================================
// 4. TRAN-03, TRAN-05, PTCH-04, ACT-03, ASYNC-01
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2TransitionsActionsAsyncTest,
	"ComposableCameraSystem.Batch2.TransitionsModifiersPatchesActionsAndAsync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2TransitionsActionsAsyncTest::RunTest(const FString& Parameters)
{
	// PTCH-04: New PatchTypeAsset has positive DefaultDuration (1.0s) out of the box.
	{
		TStrongObjectPtr<UComposableCameraPatchTypeAsset> Patch(NewObject<UComposableCameraPatchTypeAsset>());
		UTEST_TRUE("PatchTypeAsset DefaultDuration defaults to > 0", Patch->DefaultDuration > 0.f);
	}

	// TRAN-03: Symmetric post-process fade-out & midpoint discrete flag switch in BlendBy.
	{
		FComposableCameraPose SourcePose;
		SourcePose.ProjectionMode = ECameraProjectionMode::Orthographic;
		FPostProcessSettings& SrcPP = SourcePose.EnsureMutablePostProcessSettings();
		SrcPP.bOverride_VignetteIntensity = true;
		SrcPP.VignetteIntensity = 1.0f;

		FComposableCameraPose TargetPose; // No post-process payload, Perspective mode.
		TargetPose.ProjectionMode = ECameraProjectionMode::Perspective;

		FComposableCameraPose QuarterBlend = SourcePose;
		QuarterBlend.BlendBy(TargetPose, 0.25f);
		UTEST_EQUAL("Discrete ProjectionMode holds source before 50%",
			QuarterBlend.ProjectionMode.GetValue(), ECameraProjectionMode::Orthographic);
		UTEST_TRUE("Post-process payload stays active during fade-out", QuarterBlend.HasPostProcessSettings());
		UTEST_TRUE("VignetteIntensity fades smoothly instead of holding 1.0 until end",
			QuarterBlend.GetPostProcessSettings()->VignetteIntensity < 1.0f
			&& QuarterBlend.GetPostProcessSettings()->VignetteIntensity > 0.4f);

		FComposableCameraPose ThreeQuarterBlend = SourcePose;
		ThreeQuarterBlend.BlendBy(TargetPose, 0.75f);
		UTEST_EQUAL("Discrete ProjectionMode switches to target at >= 50%",
			ThreeQuarterBlend.ProjectionMode.GetValue(), ECameraProjectionMode::Perspective);
	}

	// TRAN-05: Cylindrical collinear & Spline pure vertical chord transitions produce finite poses.
	{
		FComposableCameraPose Src;
		Src.Position = FVector(0.0, 0.0, 100.0);
		Src.SetFieldOfViewDegrees(80.0);
		FComposableCameraPose Dst;
		Dst.Position = FVector(0.0, 0.0, 500.0);
		Dst.SetFieldOfViewDegrees(70.0);

		FComposableCameraTransitionInitParams InitParams;
		InitParams.CurrentSourcePose = Src;

		UComposableCameraSplineTransition* SplineTrans = NewObject<UComposableCameraSplineTransition>();
		SplineTrans->SetTransitionTime(1.0f);
		SplineTrans->TransitionEnabled(InitParams);
		const FComposableCameraPose VerticalMid = SplineTrans->Evaluate(0.5f, Src, Dst);
		UTEST_TRUE("Vertical-chord SplineTransition stays finite without gimbal NaN",
			!VerticalMid.Position.ContainsNaN() && !VerticalMid.Rotation.ContainsNaN());

		UComposableCameraCylindricalTransition* CylTrans = NewObject<UComposableCameraCylindricalTransition>();
		CylTrans->SetTransitionTime(1.0f);
		CylTrans->TransitionEnabled(InitParams);
		const FComposableCameraPose CollinearMid = CylTrans->Evaluate(0.5f, Src, Dst);
		UTEST_TRUE("Collinear CylindricalTransition stays finite",
			!CollinearMid.Position.ContainsNaN() && !CollinearMid.Rotation.ContainsNaN());
	}

	FBatch2TestWorldScope Scope(/*bSpawnPlayerAndPCM=*/true);

	// ACT-03: ResetPitchAction shortest-angle wrap (350 deg -> 0 deg goes +10 deg, not -350 deg).
	{
		UComposableCameraResetPitchAction* ResetPitch = NewObject<UComposableCameraResetPitchAction>(Scope.PCM);
		ResetPitch->Pitch = 0.f;
		ResetPitch->InterpSpeed = 10.f;
		FComposableCameraPose Pose;
		Pose.Rotation = FRotator(350.0, 90.0, 0.0);
		ResetPitch->OnExecute(1.f / 60.f, Pose, Pose);
		const double DeltaFromZero = FMath::Abs(FRotator::NormalizeAxis(Pose.Rotation.Pitch));
		UTEST_TRUE("ResetPitchAction moves along shortest angle from 350 deg toward 0 deg", DeltaFromZero <= 10.0 + 1e-3);
	}

	// ASYNC-01: AsyncFloatCurveEvaluator with negative duration does not trigger FMath::Clamp assertion.
	{
		UCurveFloat* Curve = NewObject<UCurveFloat>(GetTransientPackage());
		Curve->FloatCurve.AddKey(0.f, 1.f);
		Curve->FloatCurve.AddKey(1.f, 5.f);
		UAsyncFloatCurveEvaluator* Eval = UAsyncFloatCurveEvaluator::AsyncFloatCurveEvaluator(Scope.World, Curve, -2.0f);
		UTEST_NOT_NULL("AsyncFloatCurveEvaluator created", Eval);
		Eval->Activate();
		Eval->Tick(0.016f);
	}

	return true;
}

// ============================================================================
// 5. SEQ-02, SEQ-04, SHOT-01, DBG-03
// ============================================================================
IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FComposableCameraBatch2SequencerTargetAndTraceTest,
	"ComposableCameraSystem.Batch2.SequencerTargetInfoAndTrace",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraBatch2SequencerTargetAndTraceTest::RunTest(const FString& Parameters)
{
	// SEQ-02: RebuildBagsFromTypeAsset & RebuildBagsFromPatchAsset seed newly exposed float & vector defaults.
	{
		TStrongObjectPtr<UComposableCameraTypeAsset> Type(NewObject<UComposableCameraTypeAsset>());
		UComposableCameraCameraOffsetNode* OffsetNode = NewObject<UComposableCameraCameraOffsetNode>(Type.Get());
		OffsetNode->CameraOffset = FVector(15.0, 25.0, 35.0);
		UComposableCameraFieldOfViewNode* FovNode = NewObject<UComposableCameraFieldOfViewNode>(Type.Get());
		FovNode->FieldOfView = 68.f;
		Type->NodeTemplates = { OffsetNode, FovNode };

		FComposableCameraExposedParameter& FovParam = Type->ExposedParameters.AddDefaulted_GetRef();
		FovParam.ParameterName = TEXT("ExposedFOV");
		FovParam.PinType = EComposableCameraPinType::Float;
		FovParam.TargetNodeIndex = 1;
		FovParam.TargetPinName = TEXT("FieldOfView");
		Type->Build(false);

		FComposableCameraTypeAssetReference Ref;
		Ref.TypeAsset = Type.Get();
		Ref.RebuildBagsFromTypeAsset();
		UTEST_TRUE("Newly exposed float parameter seeded with node default (68)",
			FMath::IsNearlyEqual(Ref.Parameters.GetValueFloat(TEXT("ExposedFOV")).GetValue(), 68.f, 1e-3f));

		// Override ExposedFOV to 82, then expose a new Vector3D parameter and rebuild.
		Ref.Parameters.SetValueFloat(TEXT("ExposedFOV"), 82.f);
		FComposableCameraExposedParameter& VecParam = Type->ExposedParameters.AddDefaulted_GetRef();
		VecParam.ParameterName = TEXT("ExposedOffset");
		VecParam.PinType = EComposableCameraPinType::Vector3D;
		VecParam.TargetNodeIndex = 0;
		VecParam.TargetPinName = TEXT("CameraOffset");
		Type->Build(false);

		Ref.RebuildBagsFromTypeAsset();
		UTEST_TRUE("Existing float override (82) survives RebuildBagsFromTypeAsset",
			FMath::IsNearlyEqual(Ref.Parameters.GetValueFloat(TEXT("ExposedFOV")).GetValue(), 82.f, 1e-3f));
		const auto SeededVec = Ref.Parameters.GetValueStruct<FVector>(TEXT("ExposedOffset"));
		UTEST_TRUE("Newly exposed Vector3D parameter seeded with (15, 25, 35)",
			SeededVec.HasValue() && SeededVec.GetValue()->Equals(FVector(15.0, 25.0, 35.0), 1e-3));

		// SEQ-04: Swapping Camera.TypeAsset on UComposableCameraInstanceData via PostEditChangeProperty
		// to an incompatible TypeAsset B must NOT brick with TypeInterfaceError.
		TStrongObjectPtr<UComposableCameraTypeAsset> TypeB(NewObject<UComposableCameraTypeAsset>());
		UComposableCameraFieldOfViewNode* FovB = NewObject<UComposableCameraFieldOfViewNode>(TypeB.Get());
		FovB->FieldOfView = 52.f;
		TypeB->NodeTemplates = { FovB };
		FComposableCameraExposedParameter& OtherParam = TypeB->ExposedParameters.AddDefaulted_GetRef();
		OtherParam.ParameterName = TEXT("CompletelyDifferentParam");
		OtherParam.PinType = EComposableCameraPinType::Float;
		OtherParam.TargetNodeIndex = 0;
		OtherParam.TargetPinName = TEXT("FieldOfView");
		TypeB->Build(false);

		TStrongObjectPtr<UComposableCameraInstanceData> InstanceData(NewObject<UComposableCameraInstanceData>());
		InstanceData->InitializeFromType(Type.Get());
		UTEST_TRUE("Initial TypeA interface valid", InstanceData->IsTypeInterfaceValid());

		InstanceData->Camera.TypeAsset = TypeB.Get();
		FProperty* TypeAssetProp = FComposableCameraTypeAssetReference::StaticStruct()->FindPropertyByName(
			GET_MEMBER_NAME_CHECKED(FComposableCameraTypeAssetReference, TypeAsset));
		FPropertyChangedEvent SwapEvent(TypeAssetProp, EPropertyChangeType::ValueSet);
		InstanceData->PostEditChangeProperty(SwapEvent);
		UTEST_TRUE("Swapping Camera.TypeAsset to TypeB succeeds without false TypeInterfaceError",
			InstanceData->IsTypeInterfaceValid());
		UTEST_TRUE("TypeB parameter seeded to 52",
			FMath::IsNearlyEqual(
				InstanceData->Camera.Parameters.GetValueFloat(TEXT("CompletelyDifferentParam")).GetValue(),
				52.f,
				1e-3f));
	}

	// SHOT-01: TargetInfo resolves direct actor cleanly outside PIE.
	{
		FBatch2TestWorldScope Scope(/*bSpawnPlayerAndPCM=*/false);
		AActor* Actor = Scope.World->SpawnActor<AStaticMeshActor>(FVector(42.0, 84.0, 126.0), FRotator::ZeroRotator);
		FComposableCameraTargetInfo TargetInfo;
		TargetInfo.Actor = Actor;
		FVector Point = FVector::ZeroVector;
		UTEST_TRUE("TargetInfo resolves actor position", TargetInfo.ResolveWorldPoint(Point));
		UTEST_TRUE("Resolved point matches actor", Point.Equals(FVector(42.0, 84.0, 126.0), 1e-3));
	}

	// DBG-03: DeserializeComposableCameraDebugPrimitives truncates > NAME_SIZE labels without asserting.
	{
		FString OversizedLabel;
		OversizedLabel.Reserve(1500);
		for (int32 i = 0; i < 1400; ++i)
		{
			OversizedLabel.AppendChar(TEXT('A'));
		}

		FBufferArchive Ar;
		uint8 Magic = 0xCC;
		uint8 Version = 2;
		int32 Count = 1;
		Ar << Magic;
		Ar << Version;
		Ar << Count;

		uint8 Kind = static_cast<uint8>(EComposableCameraDebugPrimitiveKind::Sphere);
		FVector Zero = FVector::ZeroVector;
		FRotator ZeroRot = FRotator::ZeroRotator;
		FColor Color = FColor::White;
		float Radius = 10.f, Size = 0.f, Thickness = 1.f;
		uint8 Alpha = 255, Depth = SDPG_World;
		Ar << Kind << Zero << Zero << Zero << Zero << ZeroRot << Color << Radius << Size << Thickness << Alpha << Depth;
		Ar << OversizedLabel;

		TArray<FComposableCameraDebugPrimitive> OutPrims;
		UTEST_TRUE("Oversized primitive label deserializes safely",
			DeserializeComposableCameraDebugPrimitives(Ar, OutPrims));
		UTEST_EQUAL("One primitive decoded", OutPrims.Num(), 1);
		UTEST_EQUAL("Truncated label length is NAME_SIZE - 1", OutPrims[0].Label.ToString().Len(), NAME_SIZE - 1);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
