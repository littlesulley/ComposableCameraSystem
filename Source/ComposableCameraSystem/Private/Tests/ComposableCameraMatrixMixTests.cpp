// Copyright 2026 Sulley. All Rights Reserved.

#if WITH_DEV_AUTOMATION_TESTS

#include "Math/ComposableCameraMath.h"
#include "Misc/AutomationTest.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FComposableCameraMatrixMixTest,
	"ComposableCameraSystem.Nodes.MatrixMixOppositeCameras",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FComposableCameraMatrixMixTest::RunTest(const FString&)
{
	using ComposableCameraSystem::MatrixInterpRotation;
	const FRotator Front = FRotator::ZeroRotator;
	const FRotator Back(0.0, 180.0, 0.0);
	const auto [RearView, RearSeed] = MatrixInterpRotation({ Front, Back }, { 0.2f, 0.8f });
	TestTrue(TEXT("The default seed must not lock to the weaker front camera"),
		RearView.Equals(Back, 1.e-3));
	const auto [FrontView, FrontSeed] = MatrixInterpRotation({ Front, Back }, { 0.8f, 0.2f }, RearSeed);
	TestTrue(TEXT("Swapping weights recovers the opposite principal rotation"),
		FrontView.Equals(Front, 1.e-3));
	TestTrue(TEXT("A single contributing camera can be perpendicular to the seed"),
		MatrixInterpRotation({ Front, Back }, { 0.f, 1.f }, FrontSeed).first.Equals(Back, 1.e-3));

	// Arbitrary basis. Repeated cameras can collectively outweigh the largest single sample.
	const FRotator A(23.0, 37.0, -42.0);
	const FQuat QA = A.Quaternion();
	const FQuat QB = FQuat(FVector(1.0, 2.0, 3.0).GetSafeNormal(), UE_DOUBLE_PI) * QA;
	const FRotator B = QB.Rotator();
	const FVector4 SeedA(QA.X, QA.Y, QA.Z, QA.W);
	const auto [Combined, SeedB] = MatrixInterpRotation({ A, B, B }, { 0.4f, 0.3f, 0.3f }, SeedA);
	TestTrue(TEXT("Combined opposite views win in a rotated basis"), Combined.Quaternion().Equals(QB, 1.e-5));
	const auto [Tie, TieSeed] = MatrixInterpRotation({ A, B }, { 0.5f, 0.5f }, SeedB);
	TestTrue(TEXT("An exact tie preserves the previous winning orientation"), Tie.Quaternion().Equals(QB, 1.e-5));
	TestTrue(TEXT("A small weight lead breaks the tie"),
		MatrixInterpRotation({ A, B }, { 0.5001f, 0.4999f }, TieSeed).first.Quaternion().Equals(QA, 1.e-5));
	TestTrue(TEXT("Ordinary quarter-turn averaging retains its midpoint"),
		MatrixInterpRotation({ Front, FRotator(0.0, 90.0, 0.0) }, { 0.5f, 0.5f }).first.Equals(FRotator(0.0, 45.0, 0.0), 1.e-3));
	// Three mutually orthogonal cameras. Every individual covariance row
	// projected away from the previous winner still mixes the other two.
	const FQuat First(0.5, 0.5, 0.5, 0.5);
	const FQuat Second(0.5, -0.5, 0.5, -0.5);
	const FQuat Third(-0.5, 0.5, 0.5, -0.5);
	const TArray<FRotator> Directions{ First.Rotator(), Second.Rotator(), Third.Rotator() };
	const FVector4 Previous(Second.X, Second.Y, Second.Z, Second.W);
	TestTrue(TEXT("A third independent axis must not conceal the new principal direction"),
		MatrixInterpRotation(Directions, { 0.40f, 0.39f, 0.21f }, Previous).first.Quaternion().Equals(First, 1.e-5));
	TestTrue(TEXT("The previous winner stays stable in a three-camera tie for first"),
		MatrixInterpRotation(Directions, { 0.40f, 0.40f, 0.20f }, Previous).first.Quaternion().Equals(Second, 1.e-5));
	return true;
}

#endif
