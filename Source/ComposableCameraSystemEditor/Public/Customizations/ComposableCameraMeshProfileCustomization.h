// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "IDetailCustomization.h"
#include "UObject/WeakObjectPtr.h"

class FPropertyEditorModule;
class IPropertyUtilities;
class UComposableCameraMeshProfile;
enum class EComposableCameraMeshProfileType : uint8;

/** Selected-family Details layout for UComposableCameraMeshProfile. */
class COMPOSABLECAMERASYSTEMEDITOR_API FComposableCameraMeshProfileCustomization final
	: public IDetailCustomization
{
public:
	virtual ~FComposableCameraMeshProfileCustomization() override;

	static TSharedRef<IDetailCustomization> MakeInstance();
	static void Register(FPropertyEditorModule& PropertyEditorModule);
	static void Unregister(FPropertyEditorModule& PropertyEditorModule);

	virtual void CustomizeDetails(IDetailLayoutBuilder& DetailBuilder) override;

private:
	struct FProfileSnapshot
	{
		TWeakObjectPtr<UComposableCameraMeshProfile> WeakProfile;
		EComposableCameraMeshProfileType Type = static_cast<EComposableCameraMeshProfileType>(0);
		bool bNeedsTypeSelection = false;
	};

	void HandlePostUndoRedo();

	TWeakPtr<IPropertyUtilities> WeakPropertyUtilities;
	TArray<FProfileSnapshot> SnapshotProfiles;
	FDelegateHandle PostUndoRedoHandle;
};
