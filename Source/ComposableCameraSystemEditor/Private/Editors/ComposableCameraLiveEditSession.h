// Copyright 2026 Sulley. All Rights Reserved.

#pragma once

#include "CoreMinimal.h"
#include "Delegates/Delegate.h"
#include "UObject/GCObject.h"
#include "UObject/UObjectGlobals.h"

class UComposableCameraInstance;
class UComposableCameraCameraNodeBase;
class UComposableCameraTypeAsset;
class FProperty;

/** Editor-only trial values. Runtime objects are weak; only authored-template proxies are GC roots. */
class FComposableCameraLiveEditSession : public FGCObject
{
public:
	FComposableCameraLiveEditSession();
	virtual ~FComposableCameraLiveEditSession() override;
	FComposableCameraLiveEditSession(const FComposableCameraLiveEditSession&) = delete;
	FComposableCameraLiveEditSession& operator=(const FComposableCameraLiveEditSession&) = delete;

	bool BindCamera(UComposableCameraInstance* InCamera);
	bool SelectNode(int32 NodeIndex);
	UComposableCameraCameraNodeBase* GetEditingNode() const;
	UComposableCameraCameraNodeBase* GetEditingNode(int32 NodeIndex) const;
	int32 FindEditingNode(UObject* Object, FName& PropertyName) const;
	UComposableCameraInstance* GetCamera() const { return Camera.Get(); }
	int32 GetSelectedNodeIndex() const { return SelectedNodeIndex; }
	TArray<int32> GetNodeIndices() const;
	bool HasChanges() const;
	bool HasOverrides() const;
	bool IsLive() const;
	bool CanEditProperty(FName PropertyName, FString& OutReason) const;
	bool ApplyProperty(FName PropertyName, FString& OutReason);
	bool IsNodeMuted(int32 NodeIndex) const;
	bool SetNodeMuted(int32 NodeIndex, bool bMuted, FString& OutReason);
	bool ToggleSelectedNodeMuted(FString& OutReason);
	bool ApplyToAsset(FString& OutReason);
	bool Reset();
	void DetachRuntime();
	FString DescribeProperties() const;
	uint64 GetSessionRevision() const { return SessionRevision; }
	FSimpleDelegate OnSessionInvalidated;
	static bool IsLiveEditProperty(const FProperty* Property);

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override;
	virtual FString GetReferencerName() const override { return TEXT("FComposableCameraLiveEditSession"); }

private:
	struct FNodeState
	{
		int32 RuntimeIndex = INDEX_NONE;
		TWeakObjectPtr<UComposableCameraCameraNodeBase> SourceTemplate;
		TWeakObjectPtr<UComposableCameraCameraNodeBase> RuntimeNode;
		TObjectPtr<UComposableCameraCameraNodeBase> EditingNode;
		TObjectPtr<UComposableCameraCameraNodeBase> BaselineNode;
		TObjectPtr<UComposableCameraCameraNodeBase> AcceptedNode;
		TMap<FName, FString> SourceDefaults;
		TMap<FName, FString> SourceValues;
		TMap<FName, FString> AcceptedValues;
		TSet<FName> ChangedProperties;
		TSet<FName> OverrideProperties;
		/** Live-edit properties whose PIE-only references were cleared by DetachRuntime (Name -> scrubbed value signature). */
		TMap<FName, FString> ScrubbedPieSignatures;
		bool bBaselineMuted = false;
		bool bSourceMuted = false;
		bool bMuteChanged = false;
		bool bMuteOverridden = false;
	};
	FNodeState* FindSelectedState();
	const FNodeState* FindSelectedState() const;
	bool WriteRuntimeProperty(FNodeState& State, FName Name, UObject* Values, bool bRestoring);
	void CaptureSourceValues(FNodeState& State);
	void HandleObjectsReinstanced(const FCoreUObjectDelegates::FReplacementObjectMap& ReplacementMap);

	TWeakObjectPtr<UComposableCameraInstance> Camera;
	TWeakObjectPtr<UComposableCameraTypeAsset> SourceAsset;
	TArray<TWeakObjectPtr<UComposableCameraCameraNodeBase>> SourceTemplates;
	TArray<TWeakObjectPtr<UComposableCameraCameraNodeBase>> RuntimeNodes;
	TArray<FNodeState> Nodes;
	TArray<int32> StartNodeOrder;
	int32 SelectedNodeIndex = INDEX_NONE;
	uint64 SessionRevision = 0;
	FDelegateHandle ObjectsReinstancedHandle;
};
