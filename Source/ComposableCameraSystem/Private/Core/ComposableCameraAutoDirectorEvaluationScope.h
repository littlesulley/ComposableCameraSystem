// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "UObject/StrongObjectPtr.h"

namespace UE::ComposableCameras::AutoDirector
{
	// Keep only the active path. Siblings can share a condition and an asset swap can
	// evaluate immediately. Recursive callbacks never grow an allocating container.
	class FEvaluationScope final : private FNoncopyable
	{
	public:
		FEvaluationScope(const UObject* InTarget, const UObject* InContext, const UObject* InManager = nullptr)
			: Target(InTarget), Context(InContext), Manager(InManager), Parent(Head)
		{
			for (const FEvaluationScope* It = Parent; It; It = It->Parent)
			{
				if (It->Target.Get() == InTarget && It->Context == InContext && It->Manager == InManager)
				{
					return;
				}
			}
			Head = this;
		}

		~FEvaluationScope()
		{
			if (IsEntered())
			{
				Head = Parent;
			}
		}

		bool IsEntered() const { return Head == this; }

	private:
		inline static thread_local const FEvaluationScope* Head = nullptr;

		// A callback may remove the current condition and request GC. Context and
		// manager are identity tokens only and never dereferenced by this guard.
		TStrongObjectPtr<const UObject> Target;
		TObjectPtr<const UObject> Context;
		TObjectPtr<const UObject> Manager;
		const FEvaluationScope* Parent;
	};
}
