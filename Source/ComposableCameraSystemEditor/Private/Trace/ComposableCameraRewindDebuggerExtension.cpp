// Copyright 2026 Sulley. All Rights Reserved.

#include "Trace/ComposableCameraRewindDebuggerExtension.h"

#include "CanvasItem.h"
#include "Debug/ComposableCameraViewportDebug.h"
#include "Debug/DebugDrawService.h"
#include "DrawDebugHelpers.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "IRewindDebugger.h"
#include "Trace/ComposableCameraTraceProvider.h"
#include "Trace/Trace.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"

namespace
{
	const TCHAR* GComposableCameraTraceChannelName = TEXT("ComposableCameraSystemChannel");

	static int32 GetComposableCameraPrimitiveSegments(const FComposableCameraDebugPrimitive& Primitive)
	{
		const int32 Segments = Primitive.Size > 0.0f ? FMath::RoundToInt(Primitive.Size) : 12;
		return FMath::Clamp(Segments, 4, 32);
	}

	static float GetComposableCameraFrustumScale(const FComposableCameraDebugPrimitive& Primitive)
	{
		return Primitive.Thickness > 0.0f ? Primitive.Thickness : 1.0f;
	}

	static bool GetComposableCameraPrimitiveLabelLocation(
		const FComposableCameraDebugPrimitive& Primitive,
		FVector& OutLocation)
	{
		if (Primitive.Label.IsNone() || Primitive.Radius <= 0.0f)
		{
			return false;
		}

		OutLocation = Primitive.A + FVector(0.f, 0.f, Primitive.Radius + 8.f);
		return true;
	}
}

FComposableCameraRewindDebuggerExtension::~FComposableCameraRewindDebuggerExtension()
{
	EnsureDebugDrawHooks(false);
}

void FComposableCameraRewindDebuggerExtension::RecordingStarted(IRewindDebugger* RewindDebugger)
{
	UE::Trace::ToggleChannel(GComposableCameraTraceChannelName, true);
}

void FComposableCameraRewindDebuggerExtension::RecordingStopped(IRewindDebugger* RewindDebugger)
{
	UE::Trace::ToggleChannel(GComposableCameraTraceChannelName, false);
}

void FComposableCameraRewindDebuggerExtension::Clear(IRewindDebugger* RewindDebugger)
{
	EnsureDebugDrawHooks(false);
	VisualizedWorld.Reset();
	bHasActiveFrame = false;
	bHasEvaluationFrame = false;
	LastTraceTime = -1.0;
	LastTargetActorId = 0;
}

void FComposableCameraRewindDebuggerExtension::Update(float DeltaTime, IRewindDebugger* RewindDebugger)
{
	if (!RewindDebugger || RewindDebugger->IsPIESimulating() || RewindDebugger->GetRecordingDuration() == 0.0)
	{
		EnsureDebugDrawHooks(false);
		return;
	}

	EnsureDebugDrawHooks(true);

	const double CurrentTraceTime = RewindDebugger->CurrentTraceTime();
	uint64 TargetActorId = 0;
	if (!GetTargetActorIdForPlayback(RewindDebugger, TargetActorId))
	{
		bHasActiveFrame = false;
		bHasEvaluationFrame = false;
		LastTraceTime = -1.0;
		LastTargetActorId = 0;
		return;
	}
	if (CurrentTraceTime == LastTraceTime && TargetActorId == LastTargetActorId && bHasActiveFrame)
	{
		return;
	}

	VisualizedWorld = RewindDebugger->GetWorldToVisualize();

	FComposableCameraActiveTraceFrame NewActiveFrame;
	FComposableCameraEvaluationTraceFrame NewEvaluationFrame;
	bool bNewHasEvaluationFrame = false;

	bHasActiveFrame = FindPlaybackFrames(
		RewindDebugger,
		TargetActorId,
		NewActiveFrame,
		NewEvaluationFrame,
		bNewHasEvaluationFrame);

	if (bHasActiveFrame)
	{
		LastTraceTime = CurrentTraceTime;
		LastTargetActorId = TargetActorId;
		ActiveFrame = MoveTemp(NewActiveFrame);
		EvaluationFrame = MoveTemp(NewEvaluationFrame);
		bHasEvaluationFrame = bNewHasEvaluationFrame;
	}
	else
	{
		LastTraceTime = -1.0;
		LastTargetActorId = 0;
		bHasEvaluationFrame = false;
	}
}

void FComposableCameraRewindDebuggerExtension::EnsureDebugDrawHooks(bool bRegistered)
{
	if (bRegistered)
	{
		if (!DebugDrawDelegateHandle.IsValid())
		{
			DebugDrawDelegateHandle = UDebugDrawService::Register(
				TEXT("GameplayDebug"),
				FDebugDrawDelegate::CreateRaw(this, &FComposableCameraRewindDebuggerExtension::DebugDrawLabels));
		}
		if (!DebugDrawTickerHandle.IsValid())
		{
			DebugDrawTickerHandle = FTSTicker::GetCoreTicker().AddTicker(
				FTickerDelegate::CreateRaw(this, &FComposableCameraRewindDebuggerExtension::TickDebugDraw3D),
				/*InDelay=*/0.f);
		}
		return;
	}

	if (DebugDrawDelegateHandle.IsValid())
	{
		UDebugDrawService::Unregister(DebugDrawDelegateHandle);
		DebugDrawDelegateHandle.Reset();
	}
	if (DebugDrawTickerHandle.IsValid())
	{
		FTSTicker::GetCoreTicker().RemoveTicker(DebugDrawTickerHandle);
		DebugDrawTickerHandle.Reset();
	}
}

bool FComposableCameraRewindDebuggerExtension::GetTargetActorIdForPlayback(
	IRewindDebugger* RewindDebugger,
	uint64& OutTargetActorId) const
{
	OutTargetActorId = 0;

	const TraceServices::IAnalysisSession* AnalysisSession = RewindDebugger
		? RewindDebugger->GetAnalysisSession()
		: nullptr;
	if (!AnalysisSession)
	{
		return false;
	}

	TraceServices::FAnalysisSessionReadScope SessionReadScope(*AnalysisSession);
	OutTargetActorId = RewindDebugger->GetTargetActorId();
	return true;
}

bool FComposableCameraRewindDebuggerExtension::FindPlaybackFrames(
	IRewindDebugger* RewindDebugger,
	uint64 TargetActorId,
	FComposableCameraActiveTraceFrame& OutActiveFrame,
	FComposableCameraEvaluationTraceFrame& OutEvaluationFrame,
	bool& bOutHasEvaluationFrame) const
{
	bOutHasEvaluationFrame = false;

	const TraceServices::IAnalysisSession* AnalysisSession = RewindDebugger ? RewindDebugger->GetAnalysisSession() : nullptr;
	if (!AnalysisSession)
	{
		return false;
	}

	TraceServices::FAnalysisSessionReadScope SessionReadScope(*AnalysisSession);

	const FComposableCameraTraceProvider* Provider =
		AnalysisSession->ReadProvider<FComposableCameraTraceProvider>(
			FComposableCameraTraceProvider::ProviderName);
	if (!Provider || !Provider->GetActiveTimeline())
	{
		return false;
	}

	const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(*AnalysisSession);
	TraceServices::FFrame Frame;
	if (!FrameProvider.GetFrameFromTime(ETraceFrameType::TraceFrameType_Game, RewindDebugger->CurrentTraceTime(), Frame))
	{
		return false;
	}

	bool bFoundActive = false;
	Provider->GetActiveTimeline()->EnumerateEvents(
		Frame.StartTime,
		Frame.EndTime,
		[this, TargetActorId, &OutActiveFrame, &bFoundActive](
			double EventStartTime,
			double EventEndTime,
			uint32 Depth,
			const FComposableCameraActiveTraceFrame& FrameData)
		{
			if (IsActiveFrameForTarget(FrameData, TargetActorId))
			{
				OutActiveFrame = FrameData;
				bFoundActive = true;
			}
			return TraceServices::EEventEnumerate::Continue;
		});

	if (!bFoundActive || !Provider->GetEvaluationTimeline())
	{
		return bFoundActive;
	}

	Provider->GetEvaluationTimeline()->EnumerateEvents(
		Frame.StartTime,
		Frame.EndTime,
		[this, &OutActiveFrame, &OutEvaluationFrame, &bOutHasEvaluationFrame](
			double EventStartTime,
			double EventEndTime,
			uint32 Depth,
			const FComposableCameraEvaluationTraceFrame& FrameData)
		{
			if (DoesEvaluationMatchActiveFrameForPlayback(OutActiveFrame, FrameData))
			{
				// Do not let a late-running implicit ViewTargetProxy PCM frame (CameraTypeAssetName == None)
				// overwrite a rich CCS_LevelSequence Shot evaluation frame for the same view target actor.
				const bool bKeepExistingLevelSequenceGizmos =
					bOutHasEvaluationFrame
					&& OutEvaluationFrame.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence
					&& FrameData.SourceKind == EComposableCameraTraceSourceKind::CCS_PCM
					&& FrameData.CameraTypeAssetName.IsNone()
					&& OutActiveFrame.ViewTargetActorId != 0
					&& OutEvaluationFrame.ViewTargetActorId == OutActiveFrame.ViewTargetActorId;
				if (!bKeepExistingLevelSequenceGizmos)
				{
					OutEvaluationFrame = FrameData;
					bOutHasEvaluationFrame = true;
				}
			}
			return TraceServices::EEventEnumerate::Continue;
		});

	return true;
}

bool FComposableCameraRewindDebuggerExtension::IsActiveFrameForTarget(
	const FComposableCameraActiveTraceFrame& Frame,
	uint64 TargetActorId) const
{
	return TargetActorId == 0
		|| Frame.PawnId == TargetActorId
		|| Frame.ViewTargetActorId == TargetActorId;
}

bool FComposableCameraRewindDebuggerExtension::DoesEvaluationMatchActiveFrameForPlayback(
	const FComposableCameraActiveTraceFrame& Active,
	const FComposableCameraEvaluationTraceFrame& Evaluation) const
{
	if (DoesComposableCameraEvaluationMatchActiveFrame(Active, Evaluation))
	{
		return true;
	}

	if (Evaluation.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence)
	{
		return Active.ViewTargetActorId != 0
			&& Active.ViewTargetActorId == Evaluation.ViewTargetActorId;
	}

	return false;
}

bool FComposableCameraRewindDebuggerExtension::TickDebugDraw3D(float /*DeltaTime*/)
{
	UWorld* World = VisualizedWorld.Get();
	if (!World || !bHasActiveFrame)
	{
		return true;
	}

	FComposableCameraDebugPrimitive ActiveFrustum =
		FComposableCameraDebugPrimitive::MakeCameraFrustum(
			ActiveFrame.RenderedPose,
			FColor(80, 200, 255),
			SDPG_Foreground,
			1.0f);
	DrawPrimitive3D(World, ActiveFrustum);

	if (bHasEvaluationFrame)
	{
		for (const FComposableCameraDebugPrimitive& Primitive : EvaluationFrame.Primitives)
		{
			DrawPrimitive3D(World, Primitive);
		}
	}

	return true;
}

void FComposableCameraRewindDebuggerExtension::DebugDrawLabels(
	UCanvas* Canvas,
	APlayerController* /*PlayerController*/)
{
	if (!Canvas || !Canvas->Canvas || !bHasActiveFrame || !bHasEvaluationFrame)
	{
		return;
	}

	for (const FComposableCameraDebugPrimitive& Primitive : EvaluationFrame.Primitives)
	{
		DrawPrimitiveLabel(Canvas, Primitive);
	}
}

void FComposableCameraRewindDebuggerExtension::DrawPrimitive3D(
	UWorld* World,
	const FComposableCameraDebugPrimitive& Primitive) const
{
	if (!World)
	{
		return;
	}

	const FColor ColorWithAlpha(Primitive.Color.R, Primitive.Color.G, Primitive.Color.B, Primitive.Alpha);

	switch (Primitive.Kind)
	{
	case EComposableCameraDebugPrimitiveKind::Line:
		DrawDebugLine(World, Primitive.A, Primitive.B, Primitive.Color, false, 0.0f, Primitive.DepthPriority, Primitive.Thickness);
		break;
	case EComposableCameraDebugPrimitiveKind::Point:
		DrawDebugPoint(World, Primitive.A, Primitive.Size, Primitive.Color, false, 0.0f, Primitive.DepthPriority);
		break;
	case EComposableCameraDebugPrimitiveKind::Sphere:
		DrawDebugSphere(
			World,
			Primitive.A,
			Primitive.Radius,
			GetComposableCameraPrimitiveSegments(Primitive),
			ColorWithAlpha,
			false,
			0.0f,
			Primitive.DepthPriority,
			Primitive.Thickness);
		break;
	case EComposableCameraDebugPrimitiveKind::SolidSphere:
		{
			FComposableCameraViewportDebug::DrawSolidDebugSphere(
				World,
				Primitive.A,
				Primitive.Radius,
				Primitive.Color,
				Primitive.Alpha,
				GetComposableCameraPrimitiveSegments(Primitive),
				Primitive.DepthPriority,
				/*Label=*/nullptr);
		}
		break;
	case EComposableCameraDebugPrimitiveKind::Box:
		DrawDebugBox(
			World,
			Primitive.A,
			Primitive.Extent,
			Primitive.Rotation.Quaternion(),
			Primitive.Color,
			false,
			0.0f,
			Primitive.DepthPriority,
			Primitive.Thickness);
		break;
	case EComposableCameraDebugPrimitiveKind::CameraFrustum:
		DrawDebugCamera(
			World,
			Primitive.A,
			Primitive.Rotation,
			Primitive.Radius,
			GetComposableCameraFrustumScale(Primitive),
			Primitive.Color,
			false,
			0.0f,
			Primitive.DepthPriority);
		break;
	case EComposableCameraDebugPrimitiveKind::Plane:
		if (!Primitive.B.IsNearlyZero())
		{
			const FPlane Plane(Primitive.A, Primitive.B.GetSafeNormal());
			DrawDebugSolidPlane(
				World,
				Plane,
				Primitive.A,
				FVector2D(Primitive.Extent.X, Primitive.Extent.Y),
				Primitive.Color,
				false,
				0.0f,
				Primitive.DepthPriority);
		}
		break;
	default:
		break;
	}
}

void FComposableCameraRewindDebuggerExtension::DrawPrimitiveLabel(
	UCanvas* Canvas,
	const FComposableCameraDebugPrimitive& Primitive) const
{
	if (!Canvas || !Canvas->Canvas)
	{
		return;
	}

	if (Primitive.Kind != EComposableCameraDebugPrimitiveKind::Sphere
		&& Primitive.Kind != EComposableCameraDebugPrimitiveKind::SolidSphere)
	{
		return;
	}

	FVector LabelLocation;
	if (!GetComposableCameraPrimitiveLabelLocation(Primitive, LabelLocation))
	{
		return;
	}

	UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font)
	{
		return;
	}

	const FVector ScreenLocation = Canvas->Project(LabelLocation);
	if (ScreenLocation.Z <= 0.0f
		|| ScreenLocation.X < 0.0f
		|| ScreenLocation.X > static_cast<float>(Canvas->SizeX)
		|| ScreenLocation.Y < 0.0f
		|| ScreenLocation.Y > static_cast<float>(Canvas->SizeY))
	{
		return;
	}

	FCanvasTextItem TextItem(
		FVector2D(ScreenLocation.X, ScreenLocation.Y),
		FText::FromName(Primitive.Label),
		Font,
		FLinearColor::FromSRGBColor(FColor(Primitive.Color.R, Primitive.Color.G, Primitive.Color.B, 255)));
	TextItem.bCentreX = true;
	TextItem.EnableShadow(FLinearColor::Black);
	Canvas->Canvas->DrawItem(TextItem);
}
