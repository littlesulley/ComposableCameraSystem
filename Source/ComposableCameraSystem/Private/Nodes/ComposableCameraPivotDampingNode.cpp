// Copyright 2026 Sulley. All Rights Reserved.

#include "Nodes/ComposableCameraPivotDampingNode.h"

#include "Kismet/KismetMathLibrary.h"
#include "Math/ComposableCameraMath.h"
#include "Nodes/ComposableCameraPivotStateTransfer.h"

#if !UE_BUILD_SHIPPING
#include "Debug/ComposableCameraDebugDrawSink.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "HAL/IConsoleManager.h"

namespace
{
	static TAutoConsoleVariable<int32> CVarShowPivotDampingGizmo(
		TEXT("CCS.Debug.Viewport.PivotDamping"),
		0,
		TEXT("Show PivotDampingNode gizmo (green sphere at the damped pivot. Lags behind raw pivot under motion).\n")
		TEXT("Requires `CCS.Debug.Viewport 1`. Works in both possessed play and F8 eject."),
		ECVF_Default);
}
#endif

void UComposableCameraPivotDampingNode::OnInitialize_Implementation()
{
	Super::OnInitialize_Implementation();

	UpwardInterpolator_T    = IsValid(UpwardInterpolator)    ? UpwardInterpolator->BuildDoubleInterpolator()    : nullptr;
	DownwardInterpolator_T  = IsValid(DownwardInterpolator)  ? DownwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	LeftwardInterpolator_T  = IsValid(LeftwardInterpolator)  ? LeftwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	RightwardInterpolator_T = IsValid(RightwardInterpolator) ? RightwardInterpolator->BuildDoubleInterpolator() : nullptr;
	ForwardInterpolator_T   = IsValid(ForwardInterpolator)   ? ForwardInterpolator->BuildDoubleInterpolator()   : nullptr;
	BackwardInterpolator_T  = IsValid(BackwardInterpolator)  ? BackwardInterpolator->BuildDoubleInterpolator()  : nullptr;
	RemainingLandingCatchupTime = 0.f;
	bWasGroundedLastTick = true;
	bHasLastLocalCameraRotation = false;
}

void UComposableCameraPivotDampingNode::OnFirstTickNode_Implementation()
{
	// PivotPosition is already resolved by the base-class ResolveAllInputPins()
	// prologue at this point. Seed LastPivotPosition to the actual runtime
	// position so the first frame produces zero delta and no damping artifact.
	LastPivotPosition = PivotPosition;
	bWasGroundedLastTick = bGrounded;
	RemainingLandingCatchupTime = 0.f;
	bHasLastLocalCameraRotation = false;
}

void UComposableCameraPivotDampingNode::OnTickNode_Implementation(float DeltaTime,
	const FComposableCameraPose& CurrentCameraPose, FComposableCameraPose& OutCameraPose)
{
	const FVector Pivot = PivotPosition;
	FRotator CameraRotation = OutCameraPose.Rotation;
	const FRotator FullNodeCameraRotation = CameraRotation;
	
	if (bMaintainCameraSpacePivotPosition && bHasLastLocalCameraRotation)
	{
		const FVector FakeCameraSpacePivotDirection = UKismetMathLibrary::LessLess_VectorRotator(
			Pivot - LastPivotPosition, LastLocalCameraRotation);
		LastPivotPosition = Pivot - UKismetMathLibrary::GreaterGreater_VectorRotator(FakeCameraSpacePivotDirection, FullNodeCameraRotation);
	}

	CameraRotation.Pitch = 0;
	
	FVector WorldSpacePivotDirection = Pivot - LastPivotPosition;
	FVector CameraSpacePivotDirection =
		UKismetMathLibrary::LessLess_VectorRotator(WorldSpacePivotDirection, CameraRotation);
	
	FVector CameraSpaceDampedPivotDirection = CameraSpacePivotDirection;
	
	if (CameraSpacePivotDirection.X > 0)
	{
		double NewX = CameraSpacePivotDirection.X;
		if (ForwardInterpolator_T)
		{
			ForwardInterpolator_T->Reset(0, CameraSpacePivotDirection.X);
			NewX = ForwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.X = NewX;
	}
	else
	{
		double NewX = CameraSpacePivotDirection.X;
		if (BackwardInterpolator_T)
		{
			BackwardInterpolator_T->Reset(0, CameraSpacePivotDirection.X);
			NewX = BackwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.X = NewX;
	}

	if (CameraSpacePivotDirection.Y > 0)
	{
		double NewY = CameraSpacePivotDirection.Y;
		if (RightwardInterpolator_T)
		{
			RightwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Y);
			NewY = RightwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Y = NewY;
	}
	else
	{
		double NewY = CameraSpacePivotDirection.Y;
		if (LeftwardInterpolator_T)
		{
			LeftwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Y);
			NewY = LeftwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Y = NewY;
	}

	if (bUseAirborneZDamping)
	{
		if (!bGrounded)
		{
			RemainingLandingCatchupTime = 0.f;
			CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
				DeltaTime,
				FMath::Max(0.f, AirborneZDampingTime),
				CameraSpacePivotDirection.Z);
		}
		else
		{
			if (!bWasGroundedLastTick)
			{
				RemainingLandingCatchupTime = FMath::Max(0.f, LandingCatchupDuration);
			}

			if (RemainingLandingCatchupTime > 0.f)
			{
				RemainingLandingCatchupTime = FMath::Max(0.f, RemainingLandingCatchupTime - FMath::Max(0.f, DeltaTime));
				CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
					DeltaTime,
					FMath::Max(0.f, LandingCatchupDampingTime),
					CameraSpacePivotDirection.Z);
			}
			else if (CameraSpacePivotDirection.Z > 0)
			{
				double NewZ = CameraSpacePivotDirection.Z;
				if (UpwardInterpolator_T)
				{
					UpwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
					NewZ = UpwardInterpolator_T->Run(DeltaTime);
				}
				CameraSpaceDampedPivotDirection.Z = NewZ;
			}
			else
			{
				double NewZ = CameraSpacePivotDirection.Z;
				if (DownwardInterpolator_T)
				{
					DownwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
					NewZ = DownwardInterpolator_T->Run(DeltaTime);
				}
				CameraSpaceDampedPivotDirection.Z = NewZ;
			}
		}
		bWasGroundedLastTick = bGrounded;
	}
	else if (CameraSpacePivotDirection.Z > 0)
	{
		double NewZ = CameraSpacePivotDirection.Z;
		if (UpwardInterpolator_T)
		{
			UpwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
			NewZ= UpwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Z = NewZ;
	}
	else
	{
		double NewZ = CameraSpacePivotDirection.Z;
		if (DownwardInterpolator_T)
		{
			DownwardInterpolator_T->Reset(0, CameraSpacePivotDirection.Z);
			NewZ= DownwardInterpolator_T->Run(DeltaTime);
		}
		CameraSpaceDampedPivotDirection.Z = NewZ;
	}
	
	FVector WorldSpaceDampedPivotPosition = UKismetMathLibrary::GreaterGreater_VectorRotator(
		CameraSpaceDampedPivotDirection, CameraRotation) + LastPivotPosition;
	
	SetOutputPinValue<FVector>("PivotPosition", WorldSpaceDampedPivotPosition);

	LastPivotPosition = WorldSpaceDampedPivotPosition;
	LastLocalCameraRotation = FullNodeCameraRotation;
	bHasLastLocalCameraRotation = true;
}

#if !UE_BUILD_SHIPPING
void UComposableCameraPivotDampingNode::DrawNodeDebug(FComposableCameraDebugDrawSink& Draw, bool /*bViewerIsOutsideCamera*/) const
{
	if (CVarShowPivotDampingGizmo.GetValueOnGameThread() == 0
		&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
		&& !Draw.ShouldForceDrawAllNodeGizmos()) { return; }
	// Damped pivot sits at the same character / world target location as the
	// raw pivot. Not on the camera. Occlusion gate doesn't apply.
	// Magenta to stay distinct from the green CollisionPush trace (same hue
	// family would blur together when both nodes are enabled at once).
	Draw.DrawSphere(LastPivotPosition, /*Radius=*/10.f, FComposableCameraViewportDebugColors::PivotDamping(),
		/*Alpha=*/100, /*DepthPriority=*/0, /*bSolid=*/true,
		/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot Damping"));
}
#endif

void UComposableCameraPivotDampingNode::GetPinDeclarations_Implementation(TArray<FComposableCameraNodePinDeclaration>& OutPins) const
{
	FComposableCameraNodePinDeclaration PinDecl;

	// PivotPosition Input
	PinDecl.PinName = TEXT("PivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPosition", "Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Vector3D;
	PinDecl.bRequired = true;
	PinDecl.DefaultValueString = PivotPosition.ToString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionTip", "Pivot position to damp.");
	OutPins.Add(PinDecl);

	// bMaintainCameraSpacePivotPosition Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bMaintainCameraSpacePivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "MaintainCSP", "Maintain Camera Space Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bMaintainCameraSpacePivotPosition ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "MaintainCSPTip",
		"When true, keeps the pivot's camera-space position stable across camera-rotation changes before damping.");
	OutPins.Add(PinDecl);

	// bUseAirborneZDamping Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bUseAirborneZDamping");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "bUseAirborneZDamping", "Use Airborne Z Damping");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bUseAirborneZDamping ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "bUseAirborneZDampingTip",
		"Enable separate airborne vs landing catch-up Z damping.");
	OutPins.Add(PinDecl);

	// bGrounded Input
	PinDecl = {};
	PinDecl.PinName = TEXT("bGrounded");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "bGrounded", "Grounded");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Bool;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = bGrounded ? TEXT("true") : TEXT("false");
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "bGroundedTip",
		"Whether the target character is currently grounded (true) or airborne (false).");
	OutPins.Add(PinDecl);

	// AirborneZDampingTime Input
	PinDecl = {};
	PinDecl.PinName = TEXT("AirborneZDampingTime");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "AirborneZDampingTime", "Airborne Z Damping Time");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(AirborneZDampingTime);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "AirborneZDampingTimeTip",
		"Exponential Z damping time in seconds while airborne.");
	OutPins.Add(PinDecl);

	// LandingCatchupDampingTime Input
	PinDecl = {};
	PinDecl.PinName = TEXT("LandingCatchupDampingTime");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDampingTime", "Landing Catchup Damping Time");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(LandingCatchupDampingTime);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDampingTimeTip",
		"Exponential Z damping time in seconds during landing catch-up.");
	OutPins.Add(PinDecl);

	// LandingCatchupDuration Input
	PinDecl = {};
	PinDecl.PinName = TEXT("LandingCatchupDuration");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDuration", "Landing Catchup Duration");
	PinDecl.Direction = EComposableCameraPinDirection::Input;
	PinDecl.PinType = EComposableCameraPinType::Float;
	PinDecl.bRequired = false;
	PinDecl.bDefaultAsPin = false;
	PinDecl.DefaultValueString = FString::SanitizeFloat(LandingCatchupDuration);
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "LandingCatchupDurationTip",
		"Duration in seconds after landing before returning to standard Upward/Downward interpolators.");
	OutPins.Add(PinDecl);

	// PivotPosition Output
	PinDecl = {};
	PinDecl.PinName = TEXT("PivotPosition");
	PinDecl.DisplayName = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionOutput", "Pivot Position");
	PinDecl.Direction = EComposableCameraPinDirection::Output;
	PinDecl.PinType = EComposableCameraPinType::Vector3D;
	PinDecl.bRequired = false;
	PinDecl.DefaultValueString = FString();
	PinDecl.Tooltip = NSLOCTEXT("ComposableCameraPivotDampingNode", "PivotPositionOutputTip", "Damped pivot position output.");
	OutPins.Add(PinDecl);
}

namespace
{
	class FPivotDampingNodeEvaluator : public TComposableCameraNodeEvaluator<UComposableCameraPivotDampingNode>
	{
		TComposableCameraNodeInput<FVector> PivotPositionIn;
		TComposableCameraNodeInput<bool> bMaintainCameraSpacePivotIn;
		TComposableCameraNodeInput<bool> bUseAirborneZDampingIn;
		TComposableCameraNodeInput<bool> bGroundedIn;
		TComposableCameraNodeInput<float> AirborneZDampingTimeIn;
		TComposableCameraNodeInput<float> LandingCatchupDampingTimeIn;
		TComposableCameraNodeInput<float> LandingCatchupDurationIn;

		TComposableCameraNodeInterpolatorInput<double> UpwardInterp;
		TComposableCameraNodeInterpolatorInput<double> DownwardInterp;
		TComposableCameraNodeInterpolatorInput<double> LeftwardInterp;
		TComposableCameraNodeInterpolatorInput<double> RightwardInterp;
		TComposableCameraNodeInterpolatorInput<double> ForwardInterp;
		TComposableCameraNodeInterpolatorInput<double> BackwardInterp;

		TComposableCameraNodeOutput<FVector> PivotPositionOut;

		FVector LastPivotPosition = FVector::ZeroVector;
		FRotator LastLocalCameraRotation = FRotator::ZeroRotator;
		float RemainingLandingCatchupTime = 0.f;
		bool bWasGroundedLastTick = true;
		bool bHasLastLocalCameraRotation = false;
		TWeakObjectPtr<const AActor> TransferTarget;
		bool bLastMaintainCameraSpace = false;
		bool bLastUseAirborneZDamping = false;

	protected:
		virtual FName GetStateTransferKey() const override
		{
			return GetNodeTemplate() ? GetNodeTemplate()->StateKey : NAME_None;
		}

		virtual void OnStageStateTransfer(const FComposableCameraNodeEvaluator& Source) override
		{
			const auto& Previous = static_cast<const FPivotDampingNodeEvaluator&>(Source);
			TransferTarget = UE::ComposableCameras::Private::ResolvePivotTransferTarget(Previous);
			if (!TransferTarget.IsValid() || !Previous.bHasLastLocalCameraRotation)
			{
				return;
			}
			LastPivotPosition = Previous.LastPivotPosition;
			LastLocalCameraRotation = Previous.LastLocalCameraRotation;
			RemainingLandingCatchupTime = Previous.RemainingLandingCatchupTime;
			bWasGroundedLastTick = Previous.bWasGroundedLastTick;
			bHasLastLocalCameraRotation = true;
			bLastMaintainCameraSpace = Previous.bLastMaintainCameraSpace;
			bLastUseAirborneZDamping = Previous.bLastUseAirborneZDamping;
			UpwardInterp.State.CopyHistoryFrom(Previous.UpwardInterp.State);
			DownwardInterp.State.CopyHistoryFrom(Previous.DownwardInterp.State);
			LeftwardInterp.State.CopyHistoryFrom(Previous.LeftwardInterp.State);
			RightwardInterp.State.CopyHistoryFrom(Previous.RightwardInterp.State);
			ForwardInterp.State.CopyHistoryFrom(Previous.ForwardInterp.State);
			BackwardInterp.State.CopyHistoryFrom(Previous.BackwardInterp.State);
		}

		virtual void OnBindPins(const FComposableCameraNodePinBinder& Binder) override
		{
			const auto* T = GetNodeTemplate();
			Binder.BindInput(TEXT("PivotPosition"), PivotPositionIn, T->PivotPosition);
			Binder.BindInput(TEXT("bMaintainCameraSpacePivotPosition"), bMaintainCameraSpacePivotIn, T->bMaintainCameraSpacePivotPosition);
			Binder.BindInput(TEXT("bUseAirborneZDamping"), bUseAirborneZDampingIn, T->bUseAirborneZDamping);
			Binder.BindInput(TEXT("bGrounded"), bGroundedIn, T->bGrounded);
			Binder.BindInput(TEXT("AirborneZDampingTime"), AirborneZDampingTimeIn, T->AirborneZDampingTime);
			Binder.BindInput(TEXT("LandingCatchupDampingTime"), LandingCatchupDampingTimeIn, T->LandingCatchupDampingTime);
			Binder.BindInput(TEXT("LandingCatchupDuration"), LandingCatchupDurationIn, T->LandingCatchupDuration);

			Binder.BindInterpolator(TEXT("UpwardInterpolator"), UpwardInterp, ResolveInterpolatorTemplate(TEXT("UpwardInterpolator"), T->UpwardInterpolator.Get()));
			Binder.BindInterpolator(TEXT("DownwardInterpolator"), DownwardInterp, ResolveInterpolatorTemplate(TEXT("DownwardInterpolator"), T->DownwardInterpolator.Get()));
			Binder.BindInterpolator(TEXT("LeftwardInterpolator"), LeftwardInterp, ResolveInterpolatorTemplate(TEXT("LeftwardInterpolator"), T->LeftwardInterpolator.Get()));
			Binder.BindInterpolator(TEXT("RightwardInterpolator"), RightwardInterp, ResolveInterpolatorTemplate(TEXT("RightwardInterpolator"), T->RightwardInterpolator.Get()));
			Binder.BindInterpolator(TEXT("ForwardInterpolator"), ForwardInterp, ResolveInterpolatorTemplate(TEXT("ForwardInterpolator"), T->ForwardInterpolator.Get()));
			Binder.BindInterpolator(TEXT("BackwardInterpolator"), BackwardInterp, ResolveInterpolatorTemplate(TEXT("BackwardInterpolator"), T->BackwardInterpolator.Get()));

			Binder.BindOutput(TEXT("PivotPosition"), PivotPositionOut);
		}

		virtual void OnInitialize() override
		{
			TransferTarget.Reset();
			UpwardInterp.ResetState();
			DownwardInterp.ResetState();
			LeftwardInterp.ResetState();
			RightwardInterp.ResetState();
			ForwardInterp.ResetState();
			BackwardInterp.ResetState();
			LastPivotPosition = FVector::ZeroVector;
			LastLocalCameraRotation = FRotator::ZeroRotator;
			RemainingLandingCatchupTime = 0.f;
			bWasGroundedLastTick = true;
			bHasLastLocalCameraRotation = false;
		}

		virtual void OnFirstTick() override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			if (bHasLastLocalCameraRotation)
			{
				if (TransferTarget.IsValid()
					&& TransferTarget.Get() == UE::ComposableCameras::Private::ResolvePivotTransferTarget(*this)
					&& bLastMaintainCameraSpace == bMaintainCameraSpacePivotIn.Get(DB)
					&& bLastUseAirborneZDamping == bUseAirborneZDampingIn.Get(DB))
				{
					TransferTarget.Reset();
					return;
				}
				// A changed target or space invalidates spring velocities as well as the pivot.
				OnInitialize();
			}
			LastPivotPosition = PivotPositionIn.Get(DB);
			bWasGroundedLastTick = bGroundedIn.Get(DB);
			RemainingLandingCatchupTime = 0.f;
			bHasLastLocalCameraRotation = false;
		}

		virtual void OnTick(float DeltaTime, const FComposableCameraPose&, FComposableCameraPose& OutCameraPose) override
		{
			FComposableCameraRuntimeDataBlock* DB = GetDataBlock();
			const FVector Pivot = PivotPositionIn.Get(DB);
			const FRotator FullNodeCameraRotation = OutCameraPose.Rotation;

			bLastMaintainCameraSpace = bMaintainCameraSpacePivotIn.Get(DB);
			bLastUseAirborneZDamping = bUseAirborneZDampingIn.Get(DB);
			if (bLastMaintainCameraSpace && bHasLastLocalCameraRotation)
			{
				const FVector FakeCameraSpacePivotDirection = UKismetMathLibrary::LessLess_VectorRotator(
					Pivot - LastPivotPosition, LastLocalCameraRotation);
				LastPivotPosition = Pivot - UKismetMathLibrary::GreaterGreater_VectorRotator(FakeCameraSpacePivotDirection, FullNodeCameraRotation);
			}

			FRotator PlanarCameraRotation = FullNodeCameraRotation;
			PlanarCameraRotation.Pitch = 0.0;

			const FVector WorldSpacePivotDirection = Pivot - LastPivotPosition;
			const FVector CameraSpacePivotDirection =
				UKismetMathLibrary::LessLess_VectorRotator(WorldSpacePivotDirection, PlanarCameraRotation);
			FVector CameraSpaceDampedPivotDirection = CameraSpacePivotDirection;

			if (CameraSpacePivotDirection.X > 0.0)
			{
				BackwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.X = ForwardInterp.DampDelta(DB, CameraSpacePivotDirection.X, DeltaTime);
			}
			else
			{
				ForwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.X = BackwardInterp.DampDelta(DB, CameraSpacePivotDirection.X, DeltaTime);
			}

			if (CameraSpacePivotDirection.Y > 0.0)
			{
				LeftwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.Y = RightwardInterp.DampDelta(DB, CameraSpacePivotDirection.Y, DeltaTime);
			}
			else
			{
				RightwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.Y = LeftwardInterp.DampDelta(DB, CameraSpacePivotDirection.Y, DeltaTime);
			}

			if (bLastUseAirborneZDamping)
			{
				const bool bGrounded = bGroundedIn.Get(DB);
				if (!bGrounded)
				{
					UpwardInterp.ResetState();
					DownwardInterp.ResetState();
					RemainingLandingCatchupTime = 0.f;
					CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
						DeltaTime,
						FMath::Max(0.f, AirborneZDampingTimeIn.Get(DB)),
						CameraSpacePivotDirection.Z);
				}
				else
				{
					if (!bWasGroundedLastTick)
					{
						RemainingLandingCatchupTime = FMath::Max(0.f, LandingCatchupDurationIn.Get(DB));
					}

					if (RemainingLandingCatchupTime > 0.f)
					{
						UpwardInterp.ResetState();
						DownwardInterp.ResetState();
						RemainingLandingCatchupTime = FMath::Max(0.f, RemainingLandingCatchupTime - FMath::Max(0.f, DeltaTime));
						CameraSpaceDampedPivotDirection.Z = ComposableCameraSystem::SimpleExpDamp(
							DeltaTime,
							FMath::Max(0.f, LandingCatchupDampingTimeIn.Get(DB)),
							CameraSpacePivotDirection.Z);
					}
					else if (CameraSpacePivotDirection.Z > 0.0)
					{
						DownwardInterp.ResetState();
						CameraSpaceDampedPivotDirection.Z = UpwardInterp.DampDelta(DB, CameraSpacePivotDirection.Z, DeltaTime);
					}
					else
					{
						UpwardInterp.ResetState();
						CameraSpaceDampedPivotDirection.Z = DownwardInterp.DampDelta(DB, CameraSpacePivotDirection.Z, DeltaTime);
					}
				}
				bWasGroundedLastTick = bGrounded;
			}
			else if (CameraSpacePivotDirection.Z > 0.0)
			{
				DownwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.Z = UpwardInterp.DampDelta(DB, CameraSpacePivotDirection.Z, DeltaTime);
			}
			else
			{
				UpwardInterp.ResetState();
				CameraSpaceDampedPivotDirection.Z = DownwardInterp.DampDelta(DB, CameraSpacePivotDirection.Z, DeltaTime);
			}

			const FVector WorldSpaceDampedPivotPosition = UKismetMathLibrary::GreaterGreater_VectorRotator(
				CameraSpaceDampedPivotDirection, PlanarCameraRotation) + LastPivotPosition;

			PivotPositionOut.Write(DB, WorldSpaceDampedPivotPosition);
			LastPivotPosition = WorldSpaceDampedPivotPosition;
			LastLocalCameraRotation = FullNodeCameraRotation;
			bHasLastLocalCameraRotation = true;
		}

#if !UE_BUILD_SHIPPING
		virtual void OnDrawDebug(FComposableCameraDebugDrawSink& Draw, bool) const override
		{
			if (CVarShowPivotDampingGizmo.GetValueOnGameThread() == 0
				&& !FComposableCameraViewportDebug::ShouldShowAllNodeGizmos()
				&& !Draw.ShouldForceDrawAllNodeGizmos())
			{
				return;
			}
			Draw.DrawSphere(LastPivotPosition, /*Radius=*/10.f, FComposableCameraViewportDebugColors::PivotDamping(),
				/*Alpha=*/100, /*DepthPriority=*/0, /*bSolid=*/true,
				/*Segments=*/12, /*Thickness=*/0.0f, TEXT("Pivot Damping"));
		}
#endif
	};
}

COMPOSABLECAMERASYSTEM_DEFINE_CAMERA_NODE_EVALUATOR(UComposableCameraPivotDampingNode, FPivotDampingNodeEvaluator)
