// Copyright 2026 Sulley. All Rights Reserved.

#include "DataAssets/ComposableCameraTypeAsset.h"

#if WITH_EDITOR
#include "ComposableCameraSystemModule.h"
#include "DataAssets/ComposableCameraAssetValidation.h"
#include "Misc/DataValidation.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraMathNodes.h"
#include "UObject/UnrealType.h"
void UComposableCameraTypeAsset::Build(bool bLogResult)
{
	++EvaluationRevision;
	RebuildCompiledVariableReads();
	BuildStatus = CollectBuildMessages(BuildMessages);
	CachedCompiledLayout.Reset();
	(void)GetCompiledLayout();
	if (bLogResult)
	{
		UE_LOG(LogComposableCameraSystem, Log, TEXT("Build complete for '%s': %s (%d messages)."),
			*GetName(),
			BuildStatus == EComposableCameraBuildStatus::Success ? TEXT("Success") :
			BuildStatus == EComposableCameraBuildStatus::SuccessWithWarnings ? TEXT("Warnings") : TEXT("Failed"),
			BuildMessages.Num());
	}
}

EComposableCameraBuildStatus UComposableCameraTypeAsset::CollectBuildMessages(
	TArray<FComposableCameraBuildMessage>& OutMessages) const
{
	return CollectBuildMessagesInternal(OutMessages, /*bIncludeConnectionWarnings=*/true);
}

EComposableCameraBuildStatus UComposableCameraTypeAsset::CollectBuildMessagesInternal(
	TArray<FComposableCameraBuildMessage>& OutMessages, bool bIncludeConnectionWarnings) const
{
	OutMessages.Reset();
	EComposableCameraBuildStatus Status = EComposableCameraBuildStatus::Success;

	// Check: empty node chain.
	if (NodeTemplates.Num() == 0)
	{
		FComposableCameraBuildMessage Msg;
		Msg.Severity = 1; // Warning
		Msg.Message = FText::FromString(TEXT("Camera type has no nodes."));
		OutMessages.Add(Msg);
		Status = EComposableCameraBuildStatus::SuccessWithWarnings;
	}

	// Check: null node templates.
	for (int32 i = 0; i < NodeTemplates.Num(); ++i)
	{
		if (!NodeTemplates[i])
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2; // Error
			Msg.Message = FText::Format(
				FText::FromString(TEXT("Node at index {0} is null.")),
				FText::AsNumber(i));
			Msg.NodeIndex = i;
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}
	for (int32 i = 0; i < ComputeNodeTemplates.Num(); ++i)
	{
		if (!ComputeNodeTemplates[i])
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2; // Error
			Msg.Message = FText::Format(
				FText::FromString(TEXT("Compute node at index {0} is null.")),
				FText::AsNumber(i));
			Msg.NodeIndex = i;
			Msg.bIsComputeChain = true;
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}

	// Check: duplicate exposed parameter names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			if (SeenNames.Contains(Param.ParameterName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate exposed parameter name: '{0}'.")),
					FText::FromName(Param.ParameterName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Param.ParameterName);
		}
	}

	// Check: duplicate internal variable names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			if (SeenNames.Contains(Var.VariableName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate internal variable name: '{0}'.")),
					FText::FromName(Var.VariableName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Var.VariableName);
		}
	}

	// Check: duplicate exposed variable names.
	{
		TSet<FName> SeenNames;
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			if (SeenNames.Contains(Var.VariableName))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Duplicate exposed variable name: '{0}'.")),
					FText::FromName(Var.VariableName));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			SeenNames.Add(Var.VariableName);
		}
	}

	// Check: cross-set name uniqueness across ExposedParameters / InternalVariables
	// / ExposedVariables.
	//
	// All three collections share the runtime's FName keyspace inside the data
	// block. ExposedParameters land in ExposedParameterOffsets, both variable
	// kinds land in InternalVariableOffsets, and the caller's ParameterBlock is
	// indexed by name only. A collision between any two of these would either
	// overwrite a slot (ExposedVariable vs InternalVariable, caught defensively
	// in BuildRuntimeDataLayout) or silently misroute a caller value (exposed
	// parameter vs exposed variable with the same name would both try to read
	// the caller's block under identical keys). Flag it here at author time so
	// the user catches it in the editor rather than at runtime.
	{
		TMap<FName, const TCHAR*> NameSources; // FName ->"source category label"
		auto ClaimName = [&](FName Name, const TCHAR* Category)
		{
			if (Name.IsNone())
			{
				return;
			}
			if (const TCHAR* const* ExistingCategory = NameSources.Find(Name))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Name collision: '{0}' is declared as both a {1} and a {2}. Each exposed parameter, internal variable, and exposed variable must have a unique name.")),
					FText::FromName(Name),
					FText::FromString(*ExistingCategory),
					FText::FromString(Category));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
			else
			{
				NameSources.Add(Name, Category);
			}
		};

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			ClaimName(Param.ParameterName, TEXT("exposed parameter"));
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			ClaimName(Var.VariableName, TEXT("internal variable"));
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			ClaimName(Var.VariableName, TEXT("exposed variable"));
		}
	}

	// Check: Struct pin entries must have a non-null StructType. Both POD and
	// non-POD struct pin types are now supported by the runtime -- POD goes
	// through the byte-array Storage path, non-POD through the typed
	// FInstancedStruct slot pool (see TechDoc.md Section 7.2 "ParameterBlock /
	// RuntimeDataBlock POD-vs-typed dispatch"). What still fails is a Struct
	// pin type with no StructType set: the layout pass cannot register a
	// slot, the parser cannot parse a value, and the runtime would silently
	// drop the field. Flag those at authoring time.
	{
		auto ValidateStructTypeOrFlag = [&OutMessages, &Status](
			EComposableCameraPinType PinType,
			UScriptStruct* StructType,
			FName Name,
			const TCHAR* Kind)
		{
			if (PinType != EComposableCameraPinType::Struct)
			{
				return;
			}
			if (!StructType)
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("{0} '{1}' has Struct pin type but no StructType set.")),
					FText::FromString(Kind),
					FText::FromName(Name));
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
		};

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			ValidateStructTypeOrFlag(Param.PinType, Param.StructType, Param.ParameterName,
				TEXT("Exposed parameter"));
		}
		for (const FComposableCameraInternalVariable& Var : ExposedVariables)
		{
			ValidateStructTypeOrFlag(Var.VariableType, Var.StructType, Var.VariableName,
				TEXT("Exposed variable"));
		}
		for (const FComposableCameraInternalVariable& Var : InternalVariables)
		{
			ValidateStructTypeOrFlag(Var.VariableType, Var.StructType, Var.VariableName,
				TEXT("Internal variable"));
		}
	}

	// Check: valid indices only.
	for (const FComposableCameraPinConnection& Conn : PinConnections)
	{
		if (Conn.SourceNodeIndex < 0 || Conn.SourceNodeIndex >= NodeTemplates.Num()
			|| Conn.TargetNodeIndex < 0 || Conn.TargetNodeIndex >= NodeTemplates.Num())
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2;
			Msg.Message = FText::FromString(TEXT("Connection references out-of-bounds node index."));
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}
	for (const FComposableCameraPinConnection& Conn : ComputePinConnections)
	{
		if (Conn.SourceNodeIndex < 0 || Conn.SourceNodeIndex >= ComputeNodeTemplates.Num()
			|| Conn.TargetNodeIndex < 0 || Conn.TargetNodeIndex >= ComputeNodeTemplates.Num())
		{
			FComposableCameraBuildMessage Msg;
			Msg.Severity = 2;
			Msg.Message = FText::FromString(TEXT("Compute connection references out-of-bounds compute node index."));
			Msg.bIsComputeChain = true;
			if (Conn.TargetNodeIndex >= 0 && Conn.TargetNodeIndex < ComputeNodeTemplates.Num())
			{
				Msg.NodeIndex = Conn.TargetNodeIndex;
				Msg.PinName = Conn.TargetPinName;
			}
			OutMessages.Add(Msg);
			Status = EComposableCameraBuildStatus::Failed;
		}
	}

	// Check: exposed + wired conflict (safety net).
	{
		TSet<FComposableCameraPinKey> WiredInputs;
		for (const FComposableCameraPinConnection& Conn : PinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			WiredInputs.Add(Key);
		}

		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Param.TargetNodeIndex;
			Key.PinName = Param.TargetPinName;

			if (WiredInputs.Contains(Key))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 2;
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Pin '{0}' on node {1} is both wired and exposed as parameter '{2}'. A pin cannot be both.")),
					FText::FromName(Param.TargetPinName),
					FText::AsNumber(Param.TargetNodeIndex),
					FText::FromName(Param.ParameterName));
				Msg.NodeIndex = Param.TargetNodeIndex;
				Msg.PinName = Param.TargetPinName;
				OutMessages.Add(Msg);
				Status = EComposableCameraBuildStatus::Failed;
			}
		}
	}

	// Check: unwired required input pins.
	{
		// Collect all input pins that have a data source: direct wire,
		// exposed parameter, variable Get node connection, or per-instance
		// default override.
		TSet<FComposableCameraPinKey> ResolvedInputs;

		// 1. Direct camera-node-to-camera-node data wires.
		for (const FComposableCameraPinConnection& Conn : PinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			ResolvedInputs.Add(Key);
		}

		// 2. Exposed parameters (promoted input pins).
		for (const FComposableCameraExposedParameter& Param : ExposedParameters)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Param.TargetNodeIndex;
			Key.PinName = Param.TargetPinName;
			ResolvedInputs.Add(Key);
		}

		// 3. Variable Get node connections. A Get node's output wired to a
		//    camera node's input pin feeds data from the variable. Compute
		//    connections are tracked in their own index space below.
		for (const FComposableCameraVariableNodeRecord& VarRec : VariableNodes)
		{
			if (VarRec.bIsSetter)
			{
				continue;
			}
			for (const FComposableCameraVariablePinConnection& VarConn : VarRec.Connections)
			{
				if (VarConn.bIsComputeChain)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = VarConn.CameraNodeIndex;
				Key.PinName = VarConn.CameraPinName;
				ResolvedInputs.Add(Key);
			}
		}

		// 4. Per-instance default overrides set in the Details panel.
		for (int32 OverrideIdx = 0; OverrideIdx < NodePinOverrides.Num(); ++OverrideIdx)
		{
			for (const FComposableCameraPinOverride& Override : NodePinOverrides[OverrideIdx].Overrides)
			{
				if (Override.bHasDefaultOverride)
				{
					FComposableCameraPinKey Key;
					Key.NodeIndex = OverrideIdx;
					Key.PinName = Override.PinName;
					ResolvedInputs.Add(Key);
				}
			}
		}

		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraCameraNodeBase* Node = NodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Input)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Pin.PinName;

				if (!ResolvedInputs.Contains(Key))
				{
					// When the pin declaration leaves DefaultValueString empty,
					// check whether the node class has an EditAnywhere UPROPERTY
					// with the same name. If so, the UPROPERTY's C++ initializer
					// serves as the implicit default and the node reads directly
					// from its member variable. No warning needed.
					const bool bHasDefaultValue = !Pin.DefaultValueString.IsEmpty();
					bool bHasPropertyDefault = false;
					if (!bHasDefaultValue)
					{
						const FProperty* Prop = Node->GetClass()->FindPropertyByName(Pin.PinName);
						bHasPropertyDefault = Prop && Prop->HasAnyPropertyFlags(CPF_Edit);
					}

					if (Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 2;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on node {1} ({2}) is not connected, not exposed, and has no default value.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						Status = EComposableCameraBuildStatus::Failed;
					}
					else if (!bIncludeConnectionWarnings)
					{
						continue;
					}
					else if (Pin.bRequired && (bHasDefaultValue || bHasPropertyDefault))
					{
						// Required pin with a static fallback (declaration
						// DefaultValueString or same-named EditAnywhere
						// UPROPERTY), but no wire / exposure / variable-get /
						// per-instance default override. The asset still runs
						//. The runtime resolves the pin from whichever
						// fallback is present. But the author declared
						// `bRequired = true` to signal "this value matters",
						// and relying on an implicit fallback usually means
						// the author *intended* to supply a value and just
						// forgot. A warning gives the inline badge path
						// something to surface without blocking saves the
						// way an Error would.
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on node {1} ({2}) has no connection, exposure, or per-instance override. It will use the pin declaration's default or the node's same-named UPROPERTY. Wire it, expose it as a parameter, or set a default override to make the intent explicit.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
					else if (!Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault && Pin.PinType != EComposableCameraPinType::Actor && Pin.PinType != EComposableCameraPinType::Object && Pin.PinType != EComposableCameraPinType::Delegate)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Optional input pin '{0}' on node {1} ({2}) has no connection and no default value. Will use zero.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
				}
			}
		}
	}

	// Check: unwired required input pins on BeginPlay compute nodes.
	{
		TSet<FComposableCameraPinKey> ResolvedComputeInputs;

		for (const FComposableCameraPinConnection& Conn : ComputePinConnections)
		{
			FComposableCameraPinKey Key;
			Key.NodeIndex = Conn.TargetNodeIndex;
			Key.PinName = Conn.TargetPinName;
			ResolvedComputeInputs.Add(Key);
		}

		for (const FComposableCameraVariableNodeRecord& VarRec : VariableNodes)
		{
			if (VarRec.bIsSetter)
			{
				continue;
			}
			for (const FComposableCameraVariablePinConnection& VarConn : VarRec.Connections)
			{
				if (!VarConn.bIsComputeChain)
				{
					continue;
				}
				FComposableCameraPinKey Key;
				Key.NodeIndex = VarConn.CameraNodeIndex;
				Key.PinName = VarConn.CameraPinName;
				ResolvedComputeInputs.Add(Key);
			}
		}

		for (int32 OverrideIdx = 0; OverrideIdx < ComputeNodePinOverrides.Num(); ++OverrideIdx)
		{
			for (const FComposableCameraPinOverride& Override : ComputeNodePinOverrides[OverrideIdx].Overrides)
			{
				if (Override.bHasDefaultOverride)
				{
					FComposableCameraPinKey Key;
					Key.NodeIndex = OverrideIdx;
					Key.PinName = Override.PinName;
					ResolvedComputeInputs.Add(Key);
				}
			}
		}

		for (int32 NodeIdx = 0; NodeIdx < ComputeNodeTemplates.Num(); ++NodeIdx)
		{
			const UComposableCameraComputeNodeBase* Node = ComputeNodeTemplates[NodeIdx];
			if (!Node)
			{
				continue;
			}

			TArray<FComposableCameraNodePinDeclaration> Pins;
			Node->GatherAllPinDeclarations(Pins);

			for (const FComposableCameraNodePinDeclaration& Pin : Pins)
			{
				if (Pin.Direction != EComposableCameraPinDirection::Input)
				{
					continue;
				}

				FComposableCameraPinKey Key;
				Key.NodeIndex = NodeIdx;
				Key.PinName = Pin.PinName;

				if (!ResolvedComputeInputs.Contains(Key))
				{
					const bool bHasDefaultValue = !Pin.DefaultValueString.IsEmpty();
					bool bHasPropertyDefault = false;
					if (!bHasDefaultValue)
					{
						const FProperty* Prop = Node->GetClass()->FindPropertyByName(Pin.PinName);
						bHasPropertyDefault = Prop && Prop->HasAnyPropertyFlags(CPF_Edit);
					}

					if (Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 2;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on compute node {1} ({2}) is not connected and has no default value.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						Status = EComposableCameraBuildStatus::Failed;
					}
					else if (!bIncludeConnectionWarnings)
					{
						continue;
					}
					else if (Pin.bRequired && (bHasDefaultValue || bHasPropertyDefault))
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Required input pin '{0}' on compute node {1} ({2}) has no connection or per-instance override. It will use the pin declaration's default or the node's same-named UPROPERTY. Wire it, connect a variable Get, or set a default override to make the intent explicit.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
					else if (!Pin.bRequired && !bHasDefaultValue && !bHasPropertyDefault && Pin.PinType != EComposableCameraPinType::Actor && Pin.PinType != EComposableCameraPinType::Object && Pin.PinType != EComposableCameraPinType::Delegate)
					{
						FComposableCameraBuildMessage Msg;
						Msg.Severity = 1;
						Msg.Message = FText::Format(
							FText::FromString(TEXT("Optional input pin '{0}' on compute node {1} ({2}) has no connection and no default value. Will use zero.")),
							FText::FromString(Pin.PinName.ToString()),
							FText::AsNumber(NodeIdx),
							FText::FromString(Node->GetClass()->GetName()));
						Msg.NodeIndex = NodeIdx;
						Msg.bIsComputeChain = true;
						Msg.PinName = Pin.PinName;
						OutMessages.Add(Msg);
						if (Status == EComposableCameraBuildStatus::Success)
						{
							Status = EComposableCameraBuildStatus::SuccessWithWarnings;
						}
					}
				}
			}
		}
	}

	// Check: camera node templates not reachable from the Start sentinel via
	// exec wires. The runtime's per-frame TickCamera walks FullExecChain when
	// it's non-empty (the design's authoritative tick-order surface) and any
	// node template whose index never appears in that array is silently dropped
	// to nullptr during ConstructCameraFromTypeAsset, so the node never ticks
	// at runtime even though it shows up in the graph.
	//
	// Surface that explicitly here. Designers visually rearranging two nodes
	// without wiring Start -> A -> B -> Output got a Patch / Camera asset that
	// silently fell back to the empty-chain linear walk and ticked in
	// NodeTemplates author order; the workaround was the hostile "delete and
	// re-add in the desired order" dance. A warning on each unwired camera
	// node makes the missing exec wires visible in the editor banner and the
	// per-node inline badge, so the canvas layout vs runtime tick order
	// mismatch isn't a silent footgun anymore.
	//
	// Only emitted when FullExecChain is non-empty (i.e. SOME exec wiring
	// exists) -- a Patch or asset with zero exec wires is handled by the
	// "Camera type has no nodes." / "no exec chain reachable" message above
	// and at the runtime fallback, both of which already cover the edge case.
	if (bIncludeConnectionWarnings && FullExecChain.Num() > 0)
	{
		TSet<int32> ReachableCameraNodeIndices;
		for (const FComposableCameraExecEntry& Entry : FullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& Entry.CameraNodeIndex != INDEX_NONE)
			{
				ReachableCameraNodeIndices.Add(Entry.CameraNodeIndex);
			}
		}
		for (int32 NodeIdx = 0; NodeIdx < NodeTemplates.Num(); ++NodeIdx)
		{
			if (!NodeTemplates[NodeIdx])
			{
				continue;
			}
			if (!ReachableCameraNodeIndices.Contains(NodeIdx))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 1; // Warning
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Camera node {0} ({1}) is not wired into the execution chain (no path from Start through this node to Output). It will not tick at runtime.")),
					FText::AsNumber(NodeIdx),
					FText::FromString(NodeTemplates[NodeIdx]->GetClass()->GetName()));
				Msg.NodeIndex = NodeIdx;
				OutMessages.Add(Msg);
				if (Status == EComposableCameraBuildStatus::Success)
				{
					Status = EComposableCameraBuildStatus::SuccessWithWarnings;
				}
			}
		}
	}

	// Same check for the BeginPlay compute chain. ComputeFullExecChain plays
	// the same role for one-shot compute nodes that FullExecChain plays for
	// per-frame camera nodes (TechDoc Section 6 / Section 4 lifecycle). A compute
	// node template not reachable from BeginPlay Start gets the same silent
	// nullptr-and-skip treatment in ConstructCameraFromTypeAsset's compute
	// duplication loop, so authoring an orphan compute node should produce the
	// same actionable warning rather than a quiet "ExecuteBeginPlay never ran".
	if (bIncludeConnectionWarnings && ComputeFullExecChain.Num() > 0)
	{
		TSet<int32> ReachableComputeNodeIndices;
		for (const FComposableCameraExecEntry& Entry : ComputeFullExecChain)
		{
			if (Entry.EntryType == EComposableCameraExecEntryType::CameraNode
				&& Entry.CameraNodeIndex != INDEX_NONE)
			{
				ReachableComputeNodeIndices.Add(Entry.CameraNodeIndex);
			}
		}
		for (int32 NodeIdx = 0; NodeIdx < ComputeNodeTemplates.Num(); ++NodeIdx)
		{
			if (!ComputeNodeTemplates[NodeIdx])
			{
				continue;
			}
			if (!ReachableComputeNodeIndices.Contains(NodeIdx))
			{
				FComposableCameraBuildMessage Msg;
				Msg.Severity = 1; // Warning
				Msg.Message = FText::Format(
					FText::FromString(TEXT("Compute node {0} ({1}) is not wired into the BeginPlay execution chain (no path from BeginPlay Start through this node). ExecuteBeginPlay will not run.")),
					FText::AsNumber(NodeIdx),
					FText::FromString(ComputeNodeTemplates[NodeIdx]->GetClass()->GetName()));
				Msg.NodeIndex = NodeIdx;
				Msg.bIsComputeChain = true;
				OutMessages.Add(Msg);
				if (Status == EComposableCameraBuildStatus::Success)
				{
					Status = EComposableCameraBuildStatus::SuccessWithWarnings;
				}
			}
		}
	}

	// Subclass extension point. Append any validation from the concrete asset
	// class (e.g. UComposableCameraPatchTypeAsset checks node Patch compatibility).
	// Each appended message's severity rolls Status up toward the more
	// severe category so the editor banner / per-node badges reflect it.
	{
		TArray<FComposableCameraBuildMessage> ExtraMessages;
		ComposableCameraAssetValidation::CollectTypeMessages(*this, ExtraMessages);
		ValidateAdditional(ExtraMessages);
		for (const FComposableCameraBuildMessage& Msg : ExtraMessages)
		{
			OutMessages.Add(Msg);
			if (Msg.Severity >= 2) // Error
			{
				Status = EComposableCameraBuildStatus::Failed;
			}
			else if (Msg.Severity == 1 && Status == EComposableCameraBuildStatus::Success) // Warning
			{
				Status = EComposableCameraBuildStatus::SuccessWithWarnings;
			}
		}
	}

	return Status;
}

EDataValidationResult UComposableCameraTypeAsset::IsDataValid(FDataValidationContext& Context) const
{
	const EDataValidationResult ParentResult = Super::IsDataValid(Context);
	TArray<FComposableCameraBuildMessage> Messages;
	// The graph already shows wiring warnings in Build Messages and on the nodes.
	// Forwarding them to UE's on-save validator opens a second Message Log window.
	const bool bIncludeConnectionWarnings = Context.GetValidationUsecase() != EDataValidationUsecase::Save;
	const EComposableCameraBuildStatus Status = CollectBuildMessagesInternal(Messages, bIncludeConnectionWarnings);
	for (const FComposableCameraBuildMessage& Message : Messages)
	{
		if (Message.Severity >= 2) Context.AddError(Message.Message);
		else if (Message.Severity == 1) Context.AddWarning(Message.Message);
	}
	return ParentResult == EDataValidationResult::Invalid || Status == EComposableCameraBuildStatus::Failed
		? EDataValidationResult::Invalid : EDataValidationResult::Valid;
}
#endif // WITH_EDITOR
