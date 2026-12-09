// Copyright 2026 Sulley. All Rights Reserved.

#include "Trace/ComposableCameraRewindDebuggerTrack.h"

#include "Debug/ComposableCameraTraceTypes.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/Pawn.h"
#include "IRewindDebugger.h"
#include "Rendering/DrawElements.h"
#include "RewindDebuggerTrack.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Trace/ComposableCameraTraceProvider.h"
#include "TraceServices/Model/AnalysisSession.h"
#include "TraceServices/Model/Frames.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraRewindDebuggerTrack"

namespace
{
	static const FName GComposableCameraRewindTrackName(TEXT("ComposableCameraSystem"));

	static const TCHAR* SourceKindToText(EComposableCameraTraceSourceKind Kind)
	{
		switch (Kind)
		{
		case EComposableCameraTraceSourceKind::CCS_PCM:           return TEXT("CCS PCM");
		case EComposableCameraTraceSourceKind::CCS_LevelSequence: return TEXT("CCS LevelSequence");
		case EComposableCameraTraceSourceKind::Native_Camera:     return TEXT("Native Camera");
		default:                                                  return TEXT("Unknown");
		}
	}

	static const TCHAR* ProjectionStatusToText(EComposableCameraTraceProjectionStatus Status)
	{
		switch (Status)
		{
		case EComposableCameraTraceProjectionStatus::ProjectedToPCMCache:          return TEXT("Projected -> PCM Cache");
		case EComposableCameraTraceProjectionStatus::ProjectedToCineCamera:        return TEXT("Projected -> CineCamera");
		case EComposableCameraTraceProjectionStatus::SkippedFramingFailed:         return TEXT("Skipped (Framing Failed)");
		case EComposableCameraTraceProjectionStatus::SkippedMissingOutputComponent:return TEXT("Skipped (Missing Output)");
		default:                                                                   return TEXT("None");
		}
	}

	static FLinearColor ColorForCameraSegment(FName ContextName, FName CameraName, EComposableCameraTraceSourceKind Kind)
	{
		if (Kind == EComposableCameraTraceSourceKind::CCS_LevelSequence)
		{
			return FLinearColor(0.82f, 0.44f, 0.16f, 0.90f);
		}
		if (Kind == EComposableCameraTraceSourceKind::Native_Camera)
		{
			return FLinearColor(0.38f, 0.42f, 0.48f, 0.85f);
		}
		const uint32 Hash = HashCombine(GetTypeHash(ContextName), GetTypeHash(CameraName));
		const float Hue = static_cast<float>(Hash % 360u);
		return FLinearColor::MakeFromHSV8(
			static_cast<uint8>((Hue / 360.f) * 255.f),
			155,
			195).CopyWithNewOpacity(0.90f);
	}

	struct FComposableCameraTimelineSegment
	{
		double StartTime = 0.0;
		double EndTime = 0.0;
		FName ContextName = NAME_None;
		FName CameraName = NAME_None;
		int32 StackDepth = 0;
		EComposableCameraTraceSourceKind SourceKind = EComposableCameraTraceSourceKind::Unknown;
	};

	struct FComposableCameraTransitionSample
	{
		double Time = 0.0;
		float Weight = 0.0f;
	};

	class SComposableCameraRewindTimelineView : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SComposableCameraRewindTimelineView) {}
			SLATE_ARGUMENT(uint64, ObjectId)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			ObjectId = InArgs._ObjectId;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D(100.f, 20.f);
		}

		virtual int32 OnPaint(
			const FPaintArgs& Args,
			const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect,
			FSlateWindowElementList& OutDrawElements,
			int32 LayerId,
			const FWidgetStyle& InWidgetStyle,
			bool bParentEnabled) const override
		{
			const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
			const TraceServices::IAnalysisSession* Session = RewindDebugger ? RewindDebugger->GetAnalysisSession() : nullptr;
			if (!RewindDebugger || !Session)
			{
				return LayerId;
			}

			const TRange<double> ViewRange = RewindDebugger->GetCurrentTraceRange();
			if (!ViewRange.HasLowerBound() || !ViewRange.HasUpperBound())
			{
				return LayerId;
			}
			const double ViewStart = ViewRange.GetLowerBoundValue();
			const double ViewEnd = ViewRange.GetUpperBoundValue();
			const double ViewSpan = ViewEnd - ViewStart;
			const FVector2D LocalSize = AllottedGeometry.GetLocalSize();
			if (ViewSpan <= KINDA_SMALL_NUMBER || LocalSize.X <= 1.0 || LocalSize.Y <= 1.0)
			{
				return LayerId;
			}

			TArray<FComposableCameraTimelineSegment, TInlineAllocator<32>> Segments;
			TArray<TArray<FComposableCameraTransitionSample, TInlineAllocator<32>>, TInlineAllocator<8>> BlendRuns;
			{
				TraceServices::FAnalysisSessionReadScope ReadScope(*Session);
				const FComposableCameraTraceProvider* Provider =
					Session->ReadProvider<FComposableCameraTraceProvider>(FComposableCameraTraceProvider::ProviderName);
				if (!Provider)
				{
					return LayerId;
				}

				const uint64 EffectiveTargetId = ObjectId != 0 ? ObjectId : RewindDebugger->GetTargetActorId();
				auto MatchesEvalTarget = [EffectiveTargetId](const FComposableCameraEvaluationTraceFrame& Frame)
				{
					return EffectiveTargetId == 0
						|| Frame.OwnerPawnId == EffectiveTargetId
						|| Frame.ViewTargetActorId == EffectiveTargetId;
				};

				if (const auto* EvalTimeline = Provider->GetEvaluationTimeline())
				{
					double LastSampleTime = -1.0;
					double LastBlendSampleTime = -1.0;
					EvalTimeline->EnumerateEvents(
						FMath::Max(0.0, ViewStart - 0.1),
						ViewEnd + 0.1,
						[&](double EventStart, double /*EventEnd*/, uint32 /*Depth*/, const FComposableCameraEvaluationTraceFrame& Frame)
						{
							if (!MatchesEvalTarget(Frame))
							{
								return TraceServices::EEventEnumerate::Continue;
							}

							if (Frame.TransitionBlendWeight >= 0.0f)
							{
								if (BlendRuns.IsEmpty() || (EventStart - LastBlendSampleTime) > 0.15)
								{
									BlendRuns.AddDefaulted();
								}
								BlendRuns.Last().Add({ EventStart, FMath::Clamp(Frame.TransitionBlendWeight, 0.0f, 1.0f) });
								LastBlendSampleTime = EventStart;
							}

							const double SampleEnd = EventStart + 0.033;
							if (!Segments.IsEmpty())
							{
								FComposableCameraTimelineSegment& Prev = Segments.Last();
								const bool bCoincidentFrame = FMath::Abs(EventStart - LastSampleTime) <= 0.002;
								if (bCoincidentFrame
									&& Prev.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence
									&& Frame.SourceKind == EComposableCameraTraceSourceKind::CCS_PCM
									&& Frame.CameraTypeAssetName.IsNone())
								{
									Prev.EndTime = FMath::Max(Prev.EndTime, SampleEnd);
									return TraceServices::EEventEnumerate::Continue;
								}
								if (bCoincidentFrame
									&& Prev.SourceKind == EComposableCameraTraceSourceKind::CCS_PCM
									&& Prev.CameraName.IsNone()
									&& Frame.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence)
								{
									Prev.ContextName = Frame.ContextName;
									Prev.CameraName = Frame.CameraTypeAssetName;
									Prev.StackDepth = Frame.ContextStackDepth;
									Prev.SourceKind = Frame.SourceKind;
									Prev.EndTime = FMath::Max(Prev.EndTime, SampleEnd);
									LastSampleTime = EventStart;
									if (Segments.Num() >= 2)
									{
										FComposableCameraTimelineSegment& BeforePrev = Segments[Segments.Num() - 2];
										if (BeforePrev.ContextName == Prev.ContextName
											&& BeforePrev.CameraName == Prev.CameraName
											&& BeforePrev.StackDepth == Prev.StackDepth
											&& BeforePrev.SourceKind == Prev.SourceKind
											&& (Prev.StartTime - BeforePrev.StartTime) <= 0.15 + BeforePrev.EndTime - BeforePrev.StartTime)
										{
											BeforePrev.EndTime = FMath::Max(BeforePrev.EndTime, Prev.EndTime);
											Segments.Pop(EAllowShrinking::No);
										}
									}
									return TraceServices::EEventEnumerate::Continue;
								}

								const bool bSameState = Prev.ContextName == Frame.ContextName
									&& Prev.CameraName == Frame.CameraTypeAssetName
									&& Prev.StackDepth == Frame.ContextStackDepth
									&& Prev.SourceKind == Frame.SourceKind
									&& (EventStart - LastSampleTime) <= 0.15;
								if (bSameState)
								{
									Prev.EndTime = FMath::Max(Prev.EndTime, SampleEnd);
									LastSampleTime = EventStart;
									return TraceServices::EEventEnumerate::Continue;
								}
								if (EventStart > Prev.StartTime && EventStart < Prev.EndTime)
								{
									Prev.EndTime = EventStart;
								}
							}

							FComposableCameraTimelineSegment Seg;
							Seg.StartTime = EventStart;
							Seg.EndTime = SampleEnd;
							Seg.ContextName = Frame.ContextName;
							Seg.CameraName = Frame.CameraTypeAssetName;
							Seg.StackDepth = Frame.ContextStackDepth;
							Seg.SourceKind = Frame.SourceKind;
							Segments.Add(Seg);
							LastSampleTime = EventStart;
							return TraceServices::EEventEnumerate::Continue;
						});
				}
			}

			const FSlateBrush* WhiteBrush = FAppStyle::GetBrush("WhiteBrush");
			const FSlateFontInfo SmallFont = FCoreStyle::GetDefaultFontStyle("Regular", 8);
			const TSharedRef<FSlateFontMeasure> FontMeasure =
				FSlateApplication::Get().GetRenderer()->GetFontMeasureService();

			for (const FComposableCameraTimelineSegment& Seg : Segments)
			{
				const double ClampedStart = FMath::Clamp(Seg.StartTime, ViewStart, ViewEnd);
				const double ClampedEnd = FMath::Clamp(Seg.EndTime, ViewStart, ViewEnd);
				if (ClampedEnd <= ClampedStart)
				{
					continue;
				}

				const float X0 = static_cast<float>(((ClampedStart - ViewStart) / ViewSpan) * LocalSize.X);
				const float X1 = static_cast<float>(((ClampedEnd - ViewStart) / ViewSpan) * LocalSize.X);
				const float BarW = FMath::Max(2.0f, X1 - X0 - 1.0f);
				const float BarH = FMath::Max(4.0f, static_cast<float>(LocalSize.Y) - 4.0f);

				const FLinearColor BarColor = ColorForCameraSegment(Seg.ContextName, Seg.CameraName, Seg.SourceKind);
				FSlateDrawElement::MakeBox(
					OutDrawElements,
					LayerId,
					AllottedGeometry.ToPaintGeometry(FVector2f(BarW, BarH), FSlateLayoutTransform(FVector2f(X0, 2.0f))),
					WhiteBrush,
					ESlateDrawEffect::None,
					BarColor);

				if (BarW > 40.f)
				{
					const FString StackPrefix = Seg.StackDepth > 1
						? FString::Printf(TEXT("[S%d] "), Seg.StackDepth)
						: FString();
					const FString BaseLabel = !Seg.CameraName.IsNone()
						? (Seg.ContextName.IsNone()
							? Seg.CameraName.ToString()
							: FString::Printf(TEXT("%s: %s"), *Seg.ContextName.ToString(), *Seg.CameraName.ToString()))
						: (!Seg.ContextName.IsNone() ? Seg.ContextName.ToString() : SourceKindToText(Seg.SourceKind));
					const FString Label = StackPrefix + BaseLabel;

					const int32 LastCharIdx = FontMeasure->FindLastWholeCharacterIndexBeforeOffset(Label, SmallFont, BarW - 8.f);
					if (LastCharIdx > 0)
					{
						const FString Clipped = Label.Left(LastCharIdx);
						FSlateDrawElement::MakeText(
							OutDrawElements,
							LayerId + 1,
							AllottedGeometry.ToPaintGeometry(
								FVector2f(BarW - 6.f, BarH),
								FSlateLayoutTransform(FVector2f(X0 + 4.f, 3.f))),
							Clipped,
							SmallFont,
							ESlateDrawEffect::None,
							FLinearColor::White);
					}
				}
			}

			// Overlay transition blend weight curve [0..1] in gold across active transitions.
			const float CurveTopY = 3.0f;
			const float CurveBottomY = FMath::Max(CurveTopY + 2.0f, static_cast<float>(LocalSize.Y) - 3.0f);
			for (const auto& Run : BlendRuns)
			{
				if (Run.Num() < 2)
				{
					continue;
				}
				TArray<FVector2D> LinePoints;
				LinePoints.Reserve(Run.Num());
				for (const FComposableCameraTransitionSample& Sample : Run)
				{
					const float X = static_cast<float>(((Sample.Time - ViewStart) / ViewSpan) * LocalSize.X);
					const float Y = FMath::Lerp(CurveBottomY, CurveTopY, Sample.Weight);
					LinePoints.Add(FVector2D(X, Y));
				}
				FSlateDrawElement::MakeLines(
					OutDrawElements,
					LayerId + 2,
					AllottedGeometry.ToPaintGeometry(),
					LinePoints,
					ESlateDrawEffect::None,
					FLinearColor(1.0f, 0.85f, 0.25f, 0.95f),
					/*bAntialias=*/true,
					1.75f);
			}

			return LayerId + 3;
		}

	private:
		uint64 ObjectId = 0;
	};

	class FComposableCameraRewindDebuggerTrack
		: public RewindDebugger::FRewindDebuggerTrack
		, public TSharedFromThis<FComposableCameraRewindDebuggerTrack>
	{
	public:
		explicit FComposableCameraRewindDebuggerTrack(uint64 InObjectId)
			: ObjectId(InObjectId)
		{
		}

	private:
		virtual FName GetNameInternal() const override
		{
			return GComposableCameraRewindTrackName;
		}

		virtual FText GetDisplayNameInternal() const override
		{
			return LOCTEXT("TrackDisplayName", "Composable Camera");
		}

		virtual uint64 GetObjectIdInternal() const override
		{
			return ObjectId;
		}

		virtual FSlateIcon GetIconInternal() override
		{
			return FSlateIcon(FAppStyle::GetAppStyleSetName(), "ClassIcon.CameraComponent");
		}

		virtual bool HasDebugDataInternal() const override
		{
			return bHasAnyTraceData;
		}

		virtual bool UpdateInternal() override
		{
			const IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
			const TraceServices::IAnalysisSession* Session = RewindDebugger ? RewindDebugger->GetAnalysisSession() : nullptr;
			if (!RewindDebugger || !Session)
			{
				const bool bChanged = bHasAnyTraceData || bHasScrubbedEvalFrame || bHasScrubbedActiveFrame;
				bHasAnyTraceData = false;
				bHasScrubbedEvalFrame = false;
				bHasScrubbedActiveFrame = false;
				return bChanged;
			}

			bool bNewHasAnyData = false;
			bool bNewHasActive = false;
			bool bNewHasEval = false;
			FComposableCameraActiveTraceFrame NewActive;
			FComposableCameraEvaluationTraceFrame NewEval;

			{
				TraceServices::FAnalysisSessionReadScope ReadScope(*Session);
				const FComposableCameraTraceProvider* Provider =
					Session->ReadProvider<FComposableCameraTraceProvider>(FComposableCameraTraceProvider::ProviderName);
				if (Provider)
				{
					const uint64 EffectiveTargetId = ObjectId != 0 ? ObjectId : RewindDebugger->GetTargetActorId();
					if (const auto* ActiveTimeline = Provider->GetActiveTimeline())
					{
						bNewHasAnyData = ActiveTimeline->GetEventCount() > 0;
					}
					if (!bNewHasAnyData)
					{
						if (const auto* EvalTimeline = Provider->GetEvaluationTimeline())
						{
							bNewHasAnyData = EvalTimeline->GetEventCount() > 0;
						}
					}

					const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(*Session);
					TraceServices::FFrame Frame;
					if (FrameProvider.GetFrameFromTime(ETraceFrameType::TraceFrameType_Game, RewindDebugger->CurrentTraceTime(), Frame))
					{
						if (const auto* ActiveTimeline = Provider->GetActiveTimeline())
						{
							ActiveTimeline->EnumerateEvents(
								Frame.StartTime,
								Frame.EndTime,
								[&](double, double, uint32, const FComposableCameraActiveTraceFrame& Data)
								{
									if (EffectiveTargetId == 0 || Data.PawnId == EffectiveTargetId || Data.ViewTargetActorId == EffectiveTargetId)
									{
										NewActive = Data;
										bNewHasActive = true;
									}
									return TraceServices::EEventEnumerate::Continue;
								});
						}
						if (const auto* EvalTimeline = Provider->GetEvaluationTimeline())
						{
							EvalTimeline->EnumerateEvents(
								Frame.StartTime,
								Frame.EndTime,
								[&](double, double, uint32, const FComposableCameraEvaluationTraceFrame& Data)
								{
									const bool bMatch = bNewHasActive
										? (DoesComposableCameraEvaluationMatchActiveFrame(NewActive, Data)
											|| (Data.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence
												&& NewActive.ViewTargetActorId != 0
												&& NewActive.ViewTargetActorId == Data.ViewTargetActorId))
										: (EffectiveTargetId == 0 || Data.OwnerPawnId == EffectiveTargetId || Data.ViewTargetActorId == EffectiveTargetId);
									if (bMatch)
									{
										const bool bKeepExistingLevelSequence =
											bNewHasEval
											&& NewEval.SourceKind == EComposableCameraTraceSourceKind::CCS_LevelSequence
											&& Data.SourceKind == EComposableCameraTraceSourceKind::CCS_PCM
											&& Data.CameraTypeAssetName.IsNone()
											&& (!bNewHasActive || (NewActive.ViewTargetActorId != 0 && NewEval.ViewTargetActorId == NewActive.ViewTargetActorId));
										if (!bKeepExistingLevelSequence)
										{
											NewEval = Data;
											bNewHasEval = true;
										}
									}
									return TraceServices::EEventEnumerate::Continue;
								});
						}
					}
				}
			}

			const bool bVisibilityChanged = (bHasAnyTraceData != bNewHasAnyData);
			bHasAnyTraceData = bNewHasAnyData;
			bHasScrubbedActiveFrame = bNewHasActive;
			bHasScrubbedEvalFrame = bNewHasEval;
			ScrubbedActiveFrame = MoveTemp(NewActive);
			ScrubbedEvalFrame = MoveTemp(NewEval);
			return bVisibilityChanged;
		}

		virtual TSharedPtr<SWidget> GetTimelineViewInternal() override
		{
			if (!TimelineWidget.IsValid())
			{
				TimelineWidget = SNew(SComposableCameraRewindTimelineView)
					.ObjectId(ObjectId);
			}
			return TimelineWidget;
		}

		virtual TSharedPtr<SWidget> GetDetailsViewInternal() override
		{
			const TWeakPtr<FComposableCameraRewindDebuggerTrack> WeakTrack = AsWeak();
			return SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(8.f)
				[
					SNew(SVerticalBox)
					+ SVerticalBox::Slot().AutoHeight().Padding(0.f, 0.f, 0.f, 4.f)
					[
						SNew(STextBlock)
						.Font(FAppStyle::GetFontStyle("BoldFont"))
						.Text(LOCTEXT("RewindDetailsHeader", "Composable Camera Frame State"))
					]
					+ SVerticalBox::Slot().AutoHeight()
					[
						SNew(STextBlock)
						.Text_Lambda([WeakTrack]()
						{
							TSharedPtr<FComposableCameraRewindDebuggerTrack> Pin = WeakTrack.Pin();
							if (!Pin.IsValid() || (!Pin->bHasScrubbedEvalFrame && !Pin->bHasScrubbedActiveFrame))
							{
								return LOCTEXT("NoFrameAtCursor", "No Composable Camera trace frame at the current scrub time.");
							}

							FString Summary;
							if (Pin->bHasScrubbedEvalFrame)
							{
								const FComposableCameraEvaluationTraceFrame& E = Pin->ScrubbedEvalFrame;
								const FString TransitionSummary = (E.TransitionBlendWeight >= 0.0f)
									? FString::Printf(TEXT("%s (%.0f%%)"),
										E.TransitionName.IsNone() ? TEXT("Transition") : *E.TransitionName.ToString(),
										E.TransitionBlendWeight * 100.0f)
									: FString(TEXT("Idle (100%)"));
								Summary += FString::Printf(
									TEXT("Context: %s (Stack Depth: %d)  |  Camera Type: %s  |  Transition: %s\nSource: %s  |  Projection: %s  |  Gizmo Primitives: %d\nCCS Pose: Loc=(%.1f, %.1f, %.1f)  Rot=(P=%.1f, Y=%.1f, R=%.1f)  FOV=%.2f"),
									E.ContextName.IsNone() ? TEXT("(none)") : *E.ContextName.ToString(),
									E.ContextStackDepth,
									E.CameraTypeAssetName.IsNone() ? TEXT("(none)") : *E.CameraTypeAssetName.ToString(),
									*TransitionSummary,
									SourceKindToText(E.SourceKind),
									ProjectionStatusToText(E.ProjectionStatus),
									E.Primitives.Num(),
									E.CCSPose.Location.X, E.CCSPose.Location.Y, E.CCSPose.Location.Z,
									E.CCSPose.Rotation.Pitch, E.CCSPose.Rotation.Yaw, E.CCSPose.Rotation.Roll,
									E.CCSPose.FieldOfView);
							}
							if (Pin->bHasScrubbedActiveFrame)
							{
								if (!Summary.IsEmpty())
								{
									Summary += TEXT("\n");
								}
								const FComposableCameraActiveTraceFrame& A = Pin->ScrubbedActiveFrame;
								Summary += FString::Printf(
									TEXT("Rendered View: Source=%s  Loc=(%.1f, %.1f, %.1f)  Rot=(P=%.1f, Y=%.1f, R=%.1f)  FOV=%.2f"),
									SourceKindToText(A.SourceKind),
									A.RenderedPose.Location.X, A.RenderedPose.Location.Y, A.RenderedPose.Location.Z,
									A.RenderedPose.Rotation.Pitch, A.RenderedPose.Rotation.Yaw, A.RenderedPose.Rotation.Roll,
									A.RenderedPose.FieldOfView);
							}
							return FText::FromString(Summary);
						})
					]
				];
		}

	private:
		uint64 ObjectId = 0;
		bool bHasAnyTraceData = false;
		bool bHasScrubbedActiveFrame = false;
		bool bHasScrubbedEvalFrame = false;
		FComposableCameraActiveTraceFrame ScrubbedActiveFrame;
		FComposableCameraEvaluationTraceFrame ScrubbedEvalFrame;
		TSharedPtr<SWidget> TimelineWidget;
	};
}

FName FComposableCameraRewindDebuggerTrackCreator::GetTargetTypeNameInternal() const
{
	return APawn::StaticClass()->GetFName();
}

FName FComposableCameraRewindDebuggerTrackCreator::GetNameInternal() const
{
	return GComposableCameraRewindTrackName;
}

void FComposableCameraRewindDebuggerTrackCreator::GetTrackTypesInternal(
	TArray<RewindDebugger::FRewindDebuggerTrackType>& Types) const
{
	Types.Add({ GComposableCameraRewindTrackName, LOCTEXT("TrackTypeDisplayName", "Composable Camera") });
}

TSharedPtr<RewindDebugger::FRewindDebuggerTrack> FComposableCameraRewindDebuggerTrackCreator::CreateTrackInternal(
	uint64 ObjectId) const
{
	return MakeShared<FComposableCameraRewindDebuggerTrack>(ObjectId);
}

#undef LOCTEXT_NAMESPACE
