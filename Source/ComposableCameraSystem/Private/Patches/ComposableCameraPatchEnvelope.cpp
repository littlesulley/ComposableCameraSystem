// Copyright 2026 Sulley. All Rights Reserved.

#include "Patches/ComposableCameraPatchEnvelope.h"

namespace UE::ComposableCameras::PatchEnvelope
{
	float ApplyEase(EComposableCameraPatchEase Ease, float t)
	{
		t = FMath::Clamp(t, 0.f, 1.f);
		switch (Ease)
		{
			case EComposableCameraPatchEase::Linear:
				return t;
			case EComposableCameraPatchEase::EaseIn:
				return t * t;
			case EComposableCameraPatchEase::EaseOut:
				return 1.f - (1.f - t) * (1.f - t);
			case EComposableCameraPatchEase::EaseInOut:
				return t < 0.5f
					? 2.f * t * t
					: 1.f - 2.f * (1.f - t) * (1.f - t);
			case EComposableCameraPatchEase::Smooth:
				return t * t * (3.f - 2.f * t); // smoothstep
		}
		return t;
	}

	float ComputeStatelessAlpha(
		FFrameTime CurrentTime,
		FFrameNumber SectionStart,
		FFrameNumber SectionEnd,
		float EnterDurationSeconds,
		float ExitDurationSeconds,
		EComposableCameraPatchEase Ease,
		FFrameRate TickRate)
	{
		const double CurrentTick = CurrentTime.AsDecimal();
		const double StartTick = static_cast<double>(SectionStart.Value);
		const double EndTick = static_cast<double>(SectionEnd.Value);

		// Outside the section bounds -> no contribution.
		if (CurrentTick < StartTick || CurrentTick >= EndTick)
		{
			return 0.f;
		}

		// Subframe-accurate enter/exit tick durations via double tick math.
		double EnterTicks = (EnterDurationSeconds > 0.f)
			? (static_cast<double>(EnterDurationSeconds) * TickRate.AsDecimal())
			: 0.0;
		double ExitTicks = (ExitDurationSeconds > 0.f)
			? (static_cast<double>(ExitDurationSeconds) * TickRate.AsDecimal())
			: 0.0;

		const double SectionSizeTicks = EndTick - StartTick;
		if (const double SumTicks = EnterTicks + ExitTicks; SumTicks > SectionSizeTicks && SumTicks > 0.0)
		{
			EnterTicks = (EnterTicks * SectionSizeTicks) / SumTicks;
			ExitTicks = SectionSizeTicks - EnterTicks;
		}

		const double EnterEnd = StartTick + EnterTicks;
		const double ExitStart = EndTick - ExitTicks;

		if (EnterTicks > 0.0 && CurrentTick < EnterEnd)
		{
			const float t = static_cast<float>((CurrentTick - StartTick) / EnterTicks);
			return ApplyEase(Ease, t);
		}

		if (ExitTicks > 0.0 && CurrentTick >= ExitStart)
		{
			const float t = static_cast<float>((CurrentTick - ExitStart) / ExitTicks);
			return 1.f - ApplyEase(Ease, t);
		}

		return 1.f;
	}

	float ComputeStatelessAlpha(
		FFrameNumber CurrentFrame,
		FFrameNumber SectionStart,
		FFrameNumber SectionEnd,
		float EnterDurationSeconds,
		float ExitDurationSeconds,
		EComposableCameraPatchEase Ease,
		FFrameRate TickRate)
	{
		return ComputeStatelessAlpha(
			FFrameTime(CurrentFrame),
			SectionStart,
			SectionEnd,
			EnterDurationSeconds,
			ExitDurationSeconds,
			Ease,
			TickRate);
	}
}
