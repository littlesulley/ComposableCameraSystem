// Copyright 2026 Sulley. All Rights Reserved.

#include "Customizations/ComposableCameraNodeGraphNodeDetails.h"

#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Nodes/ComposableCameraSubGraphNode.h"

#include "DetailCategoryBuilder.h"
#include "DetailLayoutBuilder.h"
#include "DetailWidgetRow.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "IDetailPropertyRow.h"
#include "IPropertyUtilities.h"
#include "PropertyEditorModule.h"
#include "ScopedTransaction.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SEditableTextBox.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "ComposableCameraNodeGraphNodeDetails"

TSharedRef<IDetailCustomization> FComposableCameraNodeGraphNodeDetails::MakeInstance()
{
	return MakeShared<FComposableCameraNodeGraphNodeDetails>();
}

void FComposableCameraNodeGraphNodeDetails::Register(FPropertyEditorModule& PropertyEditorModule)
{
	PropertyEditorModule.RegisterCustomClassLayout(UComposableCameraNodeGraphNode::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FComposableCameraNodeGraphNodeDetails::MakeInstance));
}

void FComposableCameraNodeGraphNodeDetails::Unregister(FPropertyEditorModule& PropertyEditorModule)
{
	if (UObjectInitialized())
	{
		PropertyEditorModule.UnregisterCustomClassLayout(UComposableCameraNodeGraphNode::StaticClass()->GetFName());
	}
}

void FComposableCameraNodeGraphNodeDetails::CustomizeDetails(IDetailLayoutBuilder& DetailBuilder)
{
	// Resolve the single graph node. Multi-select bails because per-pin
	// state isn't meaningful across a heterogeneous selection.
	TArray<TWeakObjectPtr<UObject>> Objects;
	DetailBuilder.GetObjectsBeingCustomized(Objects);
	if (Objects.Num() != 1)
	{
		return;
	}

	UComposableCameraNodeGraphNode* GraphNode = Cast<UComposableCameraNodeGraphNode>(Objects[0].Get());
	if (!GraphNode || !GraphNode->NodeTemplate)
	{
		return;
	}

	WeakGraphNode = GraphNode;

	// Hide graph-node-level plumbing from the auto-generated grid.
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UComposableCameraNodeGraphNode, NodeTemplate));
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UComposableCameraNodeGraphNode, NodeIndex));
	DetailBuilder.HideProperty(GET_MEMBER_NAME_CHECKED(UComposableCameraNodeGraphNode, RuntimePinOverrides));

	// Build declared-input-pin lookup 
	TArray<FComposableCameraNodePinDeclaration> Declarations;
	GraphNode->NodeTemplate->GatherAllPinDeclarations(Declarations);

	// Map: PinName -> declaration index (input pins only).
	TMap<FName, int32> InputPinNameToIndex;
	for (int32 i = 0; i < Declarations.Num(); ++i)
	{
		if (Declarations[i].Direction == EComposableCameraPinDirection::Input)
		{
			InputPinNameToIndex.Add(Declarations[i].PinName, i);
		}
	}

	// Match UPROPERTYs to declared input pins 
	//
	// For each EditAnywhere UPROPERTY on the node template, check if its
	// name matches a declared input pin name exactly. If so, the Details
	// row gets the "As Pin / [Exposed]" control strip and the native
	// value widget is used as the default-value editor.
	//
	// PropNameToPinName maps each matched UPROPERTY FName to the pin FName
	// it represents. MatchedPinNames tracks which pins got matched so we
	// can emit string-fallback rows for the rest.
	TMap<FName, FName> PropNameToPinName;
	TSet<FName> MatchedPinNames;

	for (TFieldIterator<FProperty> PropIt(GraphNode->NodeTemplate->GetClass()); PropIt; ++PropIt)
	{
		FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}

		const FName PropName = Property->GetFName();

		if (InputPinNameToIndex.Contains(PropName))
		{
			PropNameToPinName.Add(PropName, PropName);
			MatchedPinNames.Add(PropName);
		}
	}

	// Unified "Properties" category 
	IDetailCategoryBuilder& PropertiesCategory = DetailBuilder.EditCategory(TEXT("Properties"),
		LOCTEXT("PropertiesCategory", "Properties"),
		ECategoryPriority::Important);

	const TArray<UObject*> ExternalObjects{ GraphNode->NodeTemplate.Get() };

	const TWeakPtr<FComposableCameraNodeGraphNodeDetails> WeakSelf =
		StaticCastSharedRef<FComposableCameraNodeGraphNodeDetails>(AsShared());

	// Helper: build the "As Pin" + "[Exposed]" widget strip 
	//
	// Reused by both the inline (CustomWidget) path and the sub-row fallback.
	auto BuildPinControlStrip = [WeakSelf](FName PinName) -> TSharedRef<SWidget>
	{
		return SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[SNew(SCheckBox)
				.IsChecked_Lambda([WeakSelf, PinName]()
				{
					if (const TSharedPtr<FComposableCameraNodeGraphNodeDetails> Pinned = WeakSelf.Pin())
					{
						return Pinned->GetAsPinCheckState(PinName);
					}
					return ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([WeakSelf, PinName](ECheckBoxState NewState)
				{
					if (const TSharedPtr<FComposableCameraNodeGraphNodeDetails> Pinned = WeakSelf.Pin())
					{
						Pinned->OnAsPinCheckChanged(NewState, PinName);
					}
				})
				.ToolTipText(LOCTEXT("AsPinCheckboxTooltip",
					"When checked, this input appears as a wireable / exposable pin on "
					"the graph node. When unchecked, the pin is hidden from the graph and "
					"the property value becomes a constant - turning this off on a wired "
					"or exposed pin auto-breaks the wire and auto-unexposes."))
				[SNew(STextBlock)
					.Text(LOCTEXT("AsPinLabel", "As Pin"))
					.Font(IDetailLayoutBuilder::GetDetailFont())]]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.f, 0.f, 0.f, 0.f)
			[SNew(STextBlock)
				.Text(LOCTEXT("ExposedChip", "[Exposed]"))
				.Font(IDetailLayoutBuilder::GetDetailFontItalic())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.Visibility_Lambda([WeakSelf, PinName]()
				{
					if (const TSharedPtr<FComposableCameraNodeGraphNodeDetails> Pinned = WeakSelf.Pin())
					{
						return Pinned->GetExposedChipVisibility(PinName);
					}
					return EVisibility::Collapsed;
				})
				.ToolTipText(LOCTEXT("ExposedChipTooltip",
					"This pin is exposed as a camera parameter. The value shown is the "
					"per-instance fallback; the runtime uses the exposed parameter value "
					"when one is provided."))];
	};

	// Detect subobject pin prefixes 
	//
	// Compound pin names like "PushInterpolator.Speed" indicate subobject
	// property pins. Build a set of prefixes (e.g. "PushInterpolator.")
	// so we can identify Instanced UPROPERTYs that have exposable children.
	TSet<FString> SubobjectPinPrefixes;
	for (const auto& Pair: InputPinNameToIndex)
	{
		const FString PinNameStr = Pair.Key.ToString();
		int32 DotIndex;
		if (PinNameStr.FindChar(TEXT('.'), DotIndex))
		{
			SubobjectPinPrefixes.Add(PinNameStr.Left(DotIndex + 1));
		}
	}

	// Surface NodeTemplate UPROPERTYs 
	//
	// Each UPROPERTY is added via AddExternalObjectProperty.
	//
	// Three property categories are handled differently:
	//
	// A. Top-level pin-matched properties -> CustomWidget(true) inlines
	// "As Pin" + "[Exposed]" controls on the same row.
	//
	// B. Instanced UObject properties with subobject pins -> the parent
	// row is added normally (class picker visible), then each of the
	// subobject's child properties is added as a separate external
	// property row, with pin controls on matched children.
	//
	// C. Non-pin UPROPERTYs -> plain native row, no controls.
	//
	// Every external-object property row gets a ForceRefreshDetails
	// callback so that EditCondition and subobject class changes trigger
	// a detail-panel rebuild.
	for (TFieldIterator<FProperty> PropIt(GraphNode->NodeTemplate->GetClass()); PropIt; ++PropIt)
	{
		FProperty* Property = *PropIt;
		if (!Property || !Property->HasAnyPropertyFlags(CPF_Edit))
		{
			continue;
		}

		const FName PropName = Property->GetFName();

		// Check if this is an Instanced subobject with compound pins 
		const FString PropPrefix = PropName.ToString() + TEXT(".");
		const bool bIsSubobjectWithPins =
			Property->HasAllPropertyFlags(CPF_InstancedReference) &&
			SubobjectPinPrefixes.Contains(PropPrefix);

		if (bIsSubobjectWithPins)
		{
			// Category B: Instanced subobject with exposable children.
			//
			// The parent row shows the class picker; its native child expansion
			// is suppressed via CustomWidget(false) so that we can add the
			// children ourselves with inline pin controls.

			IDetailPropertyRow* ParentRow = PropertiesCategory.AddExternalObjectProperty(ExternalObjects, PropName);
			if (ParentRow)
			{
				// Extract the class-picker value widget before switching to
				// custom mode (GetDefaultWidgets must be called first).
				TSharedPtr<SWidget> ParentNameWidget;
				TSharedPtr<SWidget> ParentValueWidget;
				ParentRow->GetDefaultWidgets(ParentNameWidget, ParentValueWidget);

				// Show only the class picker - no native child expansion.
				ParentRow->CustomWidget(/*bShowChildren=*/ false)
				.NameContent()
				[SNew(STextBlock)
					.Text(Property->GetDisplayNameText())
					.ToolTipText(Property->GetToolTipText())
					.Font(IDetailLayoutBuilder::GetDetailFontBold())]
				.ValueContent()
				[ParentValueWidget.ToSharedRef()];

				if (TSharedPtr<IPropertyHandle> Handle = ParentRow->GetPropertyHandle())
				{
					// When the class picker changes, the subobject's properties
					// (and therefore the compound pins) change entirely. Reconstruct
					// the graph node's pins first so the new declarations are in
					// place, then refresh the Details panel to show the new children.
					//
					// FComposableCameraDetailsRebuildScope coalesces the sync cascade
					// that ForceRefreshDetails triggers when it re-fires child
					// property-change lambdas. See the struct comment in
					// ComposableCameraNodeGraph.h for the full explanation.
					// Capture weak refs only - neither `this` (the IDetailCustomization)
					// nor `&DetailBuilder` is guaranteed to outlive the property
					// handle that owns this delegate. The Details panel can tear
					// down and rebuild the layout (selection change, refresh
					// cascade) while the underlying property handle survives,
					// firing this lambda against a freed customization /
					// destroyed IDetailLayoutBuilder. `WeakGraphNode` is the
					// customization member already; `IPropertyUtilities` lives
					// at the SDetailsView level (the actual long-lived owner)
					// and exposes `ForceRefresh()` as the safe replacement
					// for `IDetailLayoutBuilder::ForceRefreshDetails()`.
					const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
					const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
					Handle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
						[WeakNode, WeakUtils](const FPropertyChangedEvent& ChangeEvent)
						{
							// Skip Interactive ticks (SpinBox drag) - the gesture's
							// final commit fires the same delegate with ValueSet.
							// Without this guard, an unconditional ForceRefresh tears
							// down the SNumericEntryBox after the first drag tick.
							if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
							{
								return;
							}
							UComposableCameraNodeGraphNode* GN = WeakNode.Get();
							UComposableCameraNodeGraph* OwningGraph = GN
								? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
								: nullptr;
							FComposableCameraDetailsRebuildScope Scope(OwningGraph);

							if (GN)
							{
								GN->ReconstructPins();
								if (OwningGraph)
								{
									OwningGraph->NotifyGraphChanged();
								}
							}
							if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
							{
								Utils->ForceRefresh();
							}
						}));
				}
			}

			// Resolve the subobject pointer to add its child properties.
			const FObjectPropertyBase* ObjProp = CastField<FObjectPropertyBase>(Property);
			UObject* Subobject = ObjProp
				? ObjProp->GetObjectPropertyValue(ObjProp->ContainerPtrToValuePtr<void>(GraphNode->NodeTemplate.Get()))
				: nullptr;

			if (!Subobject)
			{
				continue;
			}

			// Add each child property as an indented external-object row.
			// All children get left padding so they visually nest under the
			// parent class picker. Pin-matched children additionally receive
			// the inline "As Pin" + "[Exposed]" control strip.
			const TArray<UObject*> SubExternalObjects{ Subobject };
			for (TFieldIterator<FProperty> SubPropIt(Subobject->GetClass()); SubPropIt; ++SubPropIt)
			{
				FProperty* SubProperty = *SubPropIt;
				if (!SubProperty || !SubProperty->HasAnyPropertyFlags(CPF_Edit))
				{
					continue;
				}

				const FName SubPropName = SubProperty->GetFName();
				IDetailPropertyRow* SubRow = PropertiesCategory.AddExternalObjectProperty(SubExternalObjects, SubPropName);
				if (!SubRow)
				{
					continue;
				}

				// Attach refresh callback for subobject property changes.
				if (TSharedPtr<IPropertyHandle> SubHandle = SubRow->GetPropertyHandle())
				{
					const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
					const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
					const TWeakObjectPtr<UObject> WeakSubObj = Subobject;
					const FName CompoundSubPinName(*(PropPrefix + SubProperty->GetName()));
					SubHandle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
						[WeakNode, WeakUtils, WeakSubObj, SubPropName, CompoundSubPinName](const FPropertyChangedEvent& ChangeEvent)
						{
							// Skip Interactive ticks (SpinBox drag).
							if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
							{
								return;
							}
							UComposableCameraNodeGraphNode* GN = WeakNode.Get();
							UComposableCameraNodeGraph* OwningGraph = GN
								? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
								: nullptr;
							FComposableCameraDetailsRebuildScope Scope(OwningGraph);

							if (GN && WeakSubObj.IsValid())
							{
								if (const FProperty* EditedSubProp = FindFProperty<FProperty>(WeakSubObj->GetClass(), SubPropName))
								{
									FString ExportedValue;
									EditedSubProp->ExportText_InContainer(0, ExportedValue, WeakSubObj.Get(), WeakSubObj.Get(), WeakSubObj.Get(), PPF_None);
									if (const FComposableCameraPinOverride* ExistingOverride = GN->FindPinOverride(CompoundSubPinName);
										ExistingOverride && ExistingOverride->bHasDefaultOverride)
									{
										GN->SetPinDefaultOverride(CompoundSubPinName, ExportedValue);
									}
									else if (UEdGraphPin* VisualPin = GN->FindPin(CompoundSubPinName, EGPD_Input))
									{
										VisualPin->DefaultValue = ExportedValue;
									}
								}
							}
							if (OwningGraph)
							{
								OwningGraph->NotifyGraphChanged();
							}
							if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
							{
								Utils->ForceRefresh();
							}
						}));
				}

				// Extract the native value widget before CustomWidget.
				TSharedPtr<SWidget> SubNameWidget;
				TSharedPtr<SWidget> SubValueWidget;
				SubRow->GetDefaultWidgets(SubNameWidget, SubValueWidget);

				// Indented name widget - shared by both pin-matched and plain children.
				TSharedRef<SWidget> IndentedName =
					SNew(SBox)
					.Padding(FMargin(12.f, 0.f, 0.f, 0.f))
					[SNew(STextBlock)
						.Text(SubProperty->GetDisplayNameText())
						.ToolTipText(SubProperty->GetToolTipText())
						.Font(IDetailLayoutBuilder::GetDetailFont())];

				// Check if this child property has a compound pin name.
				const FName CompoundPinName(*(PropPrefix + SubProperty->GetName()));
				const bool bHasPin = InputPinNameToIndex.Contains(CompoundPinName);

				if (bHasPin)
				{
					MatchedPinNames.Add(CompoundPinName);

					// Same decoupling pattern as Category A: REPLACE the row's
					// underlying EditCondition with an always-true attribute so
					// the pin control strip stays interactive regardless of
					// meta=EditCondition on the subobject child property.
					// IDetailPropertyRow::IsEnabled only narrows, it cannot
					// widen - EditCondition override is the only way to break
					// the auto-disable cascade. The native value widget below
					// is still greyed via IPropertyHandle::IsEditable() when
					// the real EditCondition evaluates to false.
					SubRow->EditCondition(TAttribute<bool>(true), FOnBooleanValueChanged());
					TSharedPtr<IPropertyHandle> SubRowHandle = SubRow->GetPropertyHandle();

					// Pin-matched child: indented name + value + pin controls.
					SubRow->CustomWidget(/*bShowChildren=*/ true)
					.NameContent()
					[IndentedName]
					.ValueContent()
					[SNew(SHorizontalBox)

						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						.VAlign(VAlign_Center)
						[SNew(SBox)
							.IsEnabled_Lambda([SubRowHandle]()
							{
								return SubRowHandle.IsValid() && SubRowHandle->IsEditable();
							})
							[SubValueWidget.ToSharedRef()]]

						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(8.f, 0.f, 0.f, 0.f)
						[BuildPinControlStrip(CompoundPinName)]];
				}
				else
				{
					// Non-pin child: indented name + native value, no pin controls.
					SubRow->CustomWidget(/*bShowChildren=*/ true)
					.NameContent()
					[IndentedName]
					.ValueContent()
					[SubValueWidget.ToSharedRef()];
				}
			}

			continue; // Parent + children handled, skip the top-level pin logic.
		}

		// Category B2 (`[P1-17]`): Struct property containing nested compound pins
		// (e.g. `TranslationParams.CameraDistance` or `TranslationParams.XInterpolator.Speed`).
		const FStructProperty* StructProp = CastField<FStructProperty>(Property);
		const bool bIsStructWithCompoundPins = StructProp && SubobjectPinPrefixes.Contains(PropPrefix);
		if (bIsStructWithCompoundPins)
		{
			IDetailPropertyRow* StructRow = PropertiesCategory.AddExternalObjectProperty(ExternalObjects, PropName);
			TSharedPtr<IPropertyHandle> StructHandle = StructRow ? StructRow->GetPropertyHandle() : nullptr;
			if (StructRow)
			{
				StructRow->CustomWidget(/*bShowChildren=*/false)
				.NameContent()
				[SNew(STextBlock)
					.Text(Property->GetDisplayNameText())
					.ToolTipText(Property->GetToolTipText())
					.Font(IDetailLayoutBuilder::GetDetailFontBold())];
			}

			void* StructPtr = StructProp->ContainerPtrToValuePtr<void>(GraphNode->NodeTemplate.Get());
			for (TFieldIterator<FProperty> FieldIt(StructProp->Struct); FieldIt; ++FieldIt)
			{
				FProperty* FieldProp = *FieldIt;
				if (!FieldProp || !FieldProp->HasAnyPropertyFlags(CPF_Edit))
				{
					continue;
				}

				const FName FieldName = FieldProp->GetFName();
				const FString TwoPartPinStr = PropPrefix + FieldProp->GetName();
				const FName TwoPartPinName(*TwoPartPinStr);
				TSharedPtr<IPropertyHandle> FieldHandle = StructHandle
					? StructHandle->GetChildHandle(FieldName, /*bRecurse=*/false)
					: nullptr;

				const FObjectPropertyBase* NestedInstancedObjProp =
					FieldProp->HasAnyPropertyFlags(CPF_InstancedReference)
						? CastField<FObjectPropertyBase>(FieldProp)
						: nullptr;

				if (NestedInstancedObjProp && FieldHandle.IsValid())
				{
					IDetailPropertyRow& SubObjRow = PropertiesCategory.AddProperty(FieldHandle);
					TSharedPtr<SWidget> SubObjNameWidget;
					TSharedPtr<SWidget> SubObjValueWidget;
					SubObjRow.GetDefaultWidgets(SubObjNameWidget, SubObjValueWidget);

					SubObjRow.CustomWidget(/*bShowChildren=*/false)
					.NameContent()
					[SNew(SBox)
						.Padding(FMargin(12.f, 0.f, 0.f, 0.f))
						[SNew(STextBlock)
							.Text(FieldProp->GetDisplayNameText())
							.ToolTipText(FieldProp->GetToolTipText())
							.Font(IDetailLayoutBuilder::GetDetailFontBold())]]
					.ValueContent()
					[SubObjValueWidget.ToSharedRef()];

					const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
					const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
					FieldHandle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
						[WeakNode, WeakUtils](const FPropertyChangedEvent& ChangeEvent)
						{
							if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
							{
								return;
							}
							UComposableCameraNodeGraphNode* GN = WeakNode.Get();
							UComposableCameraNodeGraph* OwningGraph = GN
								? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
								: nullptr;
							FComposableCameraDetailsRebuildScope Scope(OwningGraph);

							if (GN)
							{
								GN->ReconstructPins();
								if (OwningGraph)
								{
									OwningGraph->NotifyGraphChanged();
								}
							}
							if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
							{
								Utils->ForceRefresh();
							}
						}));

					UObject* NestedSubobject = NestedInstancedObjProp->GetObjectPropertyValue_InContainer(StructPtr);
					if (!NestedSubobject)
					{
						continue;
					}

					const FString ThreePartPrefix = TwoPartPinStr + TEXT(".");
					const TArray<UObject*> NestedExternalObjects{ NestedSubobject };
					for (TFieldIterator<FProperty> LeafIt(NestedSubobject->GetClass()); LeafIt; ++LeafIt)
					{
						FProperty* LeafProp = *LeafIt;
						if (!LeafProp || !LeafProp->HasAnyPropertyFlags(CPF_Edit))
						{
							continue;
						}

						const FName LeafPropName = LeafProp->GetFName();
						const FName ThreePartPinName(*(ThreePartPrefix + LeafProp->GetName()));
						IDetailPropertyRow* LeafRow = PropertiesCategory.AddExternalObjectProperty(NestedExternalObjects, LeafPropName);
						if (!LeafRow)
						{
							continue;
						}

						if (TSharedPtr<IPropertyHandle> LeafHandle = LeafRow->GetPropertyHandle())
						{
							const TWeakObjectPtr<UObject> WeakNestedObj = NestedSubobject;
							LeafHandle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
								[WeakNode, WeakUtils, WeakNestedObj, LeafPropName, ThreePartPinName](const FPropertyChangedEvent& ChangeEvent)
								{
									if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
									{
										return;
									}
									UComposableCameraNodeGraphNode* GN = WeakNode.Get();
									UComposableCameraNodeGraph* OwningGraph = GN
										? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
										: nullptr;
									FComposableCameraDetailsRebuildScope Scope(OwningGraph);

									if (GN && WeakNestedObj.IsValid())
									{
										if (const FProperty* EditedLeaf = FindFProperty<FProperty>(WeakNestedObj->GetClass(), LeafPropName))
										{
											FString ExportedValue;
											EditedLeaf->ExportText_InContainer(0, ExportedValue, WeakNestedObj.Get(), WeakNestedObj.Get(), WeakNestedObj.Get(), PPF_None);
											if (const FComposableCameraPinOverride* ExistingOverride = GN->FindPinOverride(ThreePartPinName);
												ExistingOverride && ExistingOverride->bHasDefaultOverride)
											{
												GN->SetPinDefaultOverride(ThreePartPinName, ExportedValue);
											}
											else if (UEdGraphPin* VisualPin = GN->FindPin(ThreePartPinName, EGPD_Input))
											{
												VisualPin->DefaultValue = ExportedValue;
											}
										}
									}
									if (OwningGraph)
									{
										OwningGraph->NotifyGraphChanged();
									}
									if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
									{
										Utils->ForceRefresh();
									}
								}));
						}

						TSharedPtr<SWidget> LeafNameWidget;
						TSharedPtr<SWidget> LeafValueWidget;
						LeafRow->GetDefaultWidgets(LeafNameWidget, LeafValueWidget);

						TSharedRef<SWidget> IndentedLeafName =
							SNew(SBox)
							.Padding(FMargin(24.f, 0.f, 0.f, 0.f))
							[SNew(STextBlock)
								.Text(LeafProp->GetDisplayNameText())
								.ToolTipText(LeafProp->GetToolTipText())
								.Font(IDetailLayoutBuilder::GetDetailFont())];

						if (InputPinNameToIndex.Contains(ThreePartPinName))
						{
							MatchedPinNames.Add(ThreePartPinName);
							LeafRow->EditCondition(TAttribute<bool>(true), FOnBooleanValueChanged());
							TSharedPtr<IPropertyHandle> LeafRowHandle = LeafRow->GetPropertyHandle();

							LeafRow->CustomWidget(/*bShowChildren=*/true)
							.NameContent()
							[IndentedLeafName]
							.ValueContent()
							[SNew(SHorizontalBox)
								+ SHorizontalBox::Slot()
								.FillWidth(1.f)
								.VAlign(VAlign_Center)
								[SNew(SBox)
									.IsEnabled_Lambda([LeafRowHandle]()
									{
										return LeafRowHandle.IsValid() && LeafRowHandle->IsEditable();
									})
									[LeafValueWidget.ToSharedRef()]]
								+ SHorizontalBox::Slot()
								.AutoWidth()
								.VAlign(VAlign_Center)
								.Padding(8.f, 0.f, 0.f, 0.f)
								[BuildPinControlStrip(ThreePartPinName)]];
						}
						else
						{
							LeafRow->CustomWidget(/*bShowChildren=*/true)
							.NameContent()
							[IndentedLeafName]
							.ValueContent()
							[LeafValueWidget.ToSharedRef()];
						}
					}
					continue;
				}

				if (!FieldHandle.IsValid())
				{
					continue;
				}

				IDetailPropertyRow& FieldRow = PropertiesCategory.AddProperty(FieldHandle);
				const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
				const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
				FieldHandle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
					[WeakNode, WeakUtils, PropName, FieldName, TwoPartPinName](const FPropertyChangedEvent& ChangeEvent)
					{
						if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
						{
							return;
						}
						UComposableCameraNodeGraphNode* GN = WeakNode.Get();
						UComposableCameraNodeGraph* OwningGraph = GN
							? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
							: nullptr;
						FComposableCameraDetailsRebuildScope Scope(OwningGraph);

						if (GN && GN->NodeTemplate)
						{
							if (const FStructProperty* OuterStructProp = FindFProperty<FStructProperty>(GN->NodeTemplate->GetClass(), PropName))
							{
								const void* OuterStructPtr = OuterStructProp->ContainerPtrToValuePtr<void>(GN->NodeTemplate);
								if (const FProperty* EditedField = FindFProperty<FProperty>(OuterStructProp->Struct, FieldName))
								{
									FString ExportedValue;
									EditedField->ExportText_InContainer(0, ExportedValue, OuterStructPtr, OuterStructPtr, GN->NodeTemplate, PPF_None);
									if (const FComposableCameraPinOverride* ExistingOverride = GN->FindPinOverride(TwoPartPinName);
										ExistingOverride && ExistingOverride->bHasDefaultOverride)
									{
										GN->SetPinDefaultOverride(TwoPartPinName, ExportedValue);
									}
									else if (UEdGraphPin* VisualPin = GN->FindPin(TwoPartPinName, EGPD_Input))
									{
										VisualPin->DefaultValue = ExportedValue;
									}
								}
							}
						}
						if (OwningGraph)
						{
							OwningGraph->NotifyGraphChanged();
						}
						if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
						{
							Utils->ForceRefresh();
						}
					}));

				TSharedPtr<SWidget> FieldNameWidget;
				TSharedPtr<SWidget> FieldValueWidget;
				FieldRow.GetDefaultWidgets(FieldNameWidget, FieldValueWidget);

				TSharedRef<SWidget> IndentedFieldName =
					SNew(SBox)
					.Padding(FMargin(12.f, 0.f, 0.f, 0.f))
					[SNew(STextBlock)
						.Text(FieldProp->GetDisplayNameText())
						.ToolTipText(FieldProp->GetToolTipText())
						.Font(IDetailLayoutBuilder::GetDetailFont())];

				if (InputPinNameToIndex.Contains(TwoPartPinName))
				{
					MatchedPinNames.Add(TwoPartPinName);
					FieldRow.EditCondition(TAttribute<bool>(true), FOnBooleanValueChanged());

					FieldRow.CustomWidget(/*bShowChildren=*/true)
					.NameContent()
					[IndentedFieldName]
					.ValueContent()
					[SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.FillWidth(1.f)
						.VAlign(VAlign_Center)
						[SNew(SBox)
							.IsEnabled_Lambda([FieldHandle]()
							{
								return FieldHandle.IsValid() && FieldHandle->IsEditable();
							})
							[FieldValueWidget.ToSharedRef()]]
						+ SHorizontalBox::Slot()
						.AutoWidth()
						.VAlign(VAlign_Center)
						.Padding(8.f, 0.f, 0.f, 0.f)
						[BuildPinControlStrip(TwoPartPinName)]];
				}
				else
				{
					FieldRow.CustomWidget(/*bShowChildren=*/true)
					.NameContent()
					[IndentedFieldName]
					.ValueContent()
					[FieldValueWidget.ToSharedRef()];
				}
			}

			continue;
		}

		// Category A & C: normal top-level properties 

		IDetailPropertyRow* Row = PropertiesCategory.AddExternalObjectProperty(ExternalObjects, PropName);
		if (!Row)
		{
			continue;
		}

		if (PropName == GET_MEMBER_NAME_CHECKED(UComposableCameraSubGraphNode, SubGraphAsset)
			&& GraphNode->NodeTemplate->IsA<UComposableCameraConditionalSubGraphNode>())
		{
			Row->DisplayName(LOCTEXT("ConditionalTrueAsset", "True Sub-Graph"));
		}

		// Force a full detail rebuild when any NodeTemplate property
		// changes, so EditCondition on sibling external properties is
		// re-evaluated (e.g. Method change reveals RelativeActor).
		//
		// Gate the refresh on ChangeType != Interactive so SpinBox drags
		// don't tear their own widget down each frame. Stock
		// SPropertyEditorNumeric writes per-tick with
		// EPropertyValueSetFlags::InteractiveChange | NotTransactable
		// during a drag, which fires this delegate every tick; an
		// unconditional ForceRefresh destroys the SNumericEntryBox after
		// the first tick (user-visible symptom: value changes by one tick
		// of motion then refuses to budge further). The final mouse-up
		// fires the same delegate with ChangeType == ValueSet (no
		// Interactive flag) which is what we actually need to re-evaluate
		// EditCondition on. See TechDoc 7.2.
		//
		// Instanced properties (interpolators, etc.) need extra handling:
		// when the subobject is initially None, no compound pins are
		// declared, so the property lands here instead of in Category B.
		// If the user then assigns a class, the new subobject's child
		// properties should become available as compound pins. We must
		// call ReconstructPins to pick those up, not just refresh the
		// Details panel.
		const bool bIsInstancedRef = Property->HasAnyPropertyFlags(CPF_InstancedReference);
		if (TSharedPtr<IPropertyHandle> Handle = Row->GetPropertyHandle())
		{
			if (bIsInstancedRef)
			{
				// See the compound-pin class picker site above for why this lambda
				// uses FComposableCameraDetailsRebuildScope: ForceRefreshDetails
				// re-fires child lambdas that would otherwise each run a full
				// SyncToTypeAsset.
				//
				// Captures are weak - `this` and `&DetailBuilder` are not
				// guaranteed to outlive the property handle. See the matching
				// site above for the full rationale.
				const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
				const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
				Handle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
					[WeakNode, WeakUtils](const FPropertyChangedEvent& ChangeEvent)
					{
						if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
						{
							return;
						}
						UComposableCameraNodeGraphNode* GN = WeakNode.Get();
						UComposableCameraNodeGraph* OwningGraph = GN
							? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
							: nullptr;
						FComposableCameraDetailsRebuildScope Scope(OwningGraph);

						if (GN)
						{
							GN->ReconstructPins();
							if (OwningGraph)
							{
								OwningGraph->NotifyGraphChanged();
							}
						}
						if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
						{
							Utils->ForceRefresh();
						}
					}));
			}
			else
			{
				const TWeakObjectPtr<UComposableCameraNodeGraphNode> WeakNode = WeakGraphNode;
				const TWeakPtr<IPropertyUtilities> WeakUtils = DetailBuilder.GetPropertyUtilities().ToWeakPtr();
				const FName MatchedPinName = PropNameToPinName.FindRef(PropName);
				Handle->SetOnPropertyValueChangedWithData(TDelegate<void(const FPropertyChangedEvent&)>::CreateLambda(
					[WeakNode, WeakUtils, PropName, MatchedPinName](const FPropertyChangedEvent& ChangeEvent)
					{
						if (ChangeEvent.ChangeType == EPropertyChangeType::Interactive)
						{
							return;
						}
						UComposableCameraNodeGraphNode* GN = WeakNode.Get();
						UComposableCameraNodeGraph* OwningGraph = GN
							? Cast<UComposableCameraNodeGraph>(GN->GetGraph())
							: nullptr;
						FComposableCameraDetailsRebuildScope Scope(OwningGraph);

						if (GN && GN->NodeTemplate && !MatchedPinName.IsNone())
						{
							if (const FProperty* EditedProp = FindFProperty<FProperty>(GN->NodeTemplate->GetClass(), PropName))
							{
								FString ExportedValue;
								EditedProp->ExportText_InContainer(0, ExportedValue, GN->NodeTemplate, GN->NodeTemplate, GN->NodeTemplate, PPF_None);
								if (const FComposableCameraPinOverride* ExistingOverride = GN->FindPinOverride(MatchedPinName);
									ExistingOverride && ExistingOverride->bHasDefaultOverride)
								{
									GN->SetPinDefaultOverride(MatchedPinName, ExportedValue);
								}
								else if (UEdGraphPin* VisualPin = GN->FindPin(MatchedPinName, EGPD_Input))
								{
									VisualPin->DefaultValue = ExportedValue;
								}
							}
						}
						if (OwningGraph)
						{
							OwningGraph->NotifyGraphChanged();
						}
						if (TSharedPtr<IPropertyUtilities> Utils = WeakUtils.Pin())
						{
							Utils->ForceRefresh();
						}
					}));
			}
		}

		const FName* FoundPinName = PropNameToPinName.Find(PropName);
		if (!FoundPinName)
		{
			// Category C: non-pin UPROPERTY - plain native row, no controls.
			continue;
		}

		// Category A: top-level pin-matched property.
		const FName PinName = *FoundPinName;

		// Decouple the row-wide enabled state from the property's
		// meta=EditCondition so the inline "As Pin" checkbox never greys out
		// even when a sibling EditCondition evaluates to false (e.g.
		// FilmbackNode's AspectRatioAxisConstraint gated by
		// bOverrideAspectRatioAxisConstraint). IDetailPropertyRow::IsEnabled
		// AND-combines with the auto-computed enabled state, so it can only
		// narrow, not widen - instead we REPLACE the underlying EditCondition
		// with an always-true attribute and no setter. This breaks the row's
		// auto-disable cascade entirely. The native ValueWidget below is
		// wrapped in an IsEnabled-driven SBox keyed off IPropertyHandle::
		// IsEditable(), which still reflects the real metadata-driven state
		// independent of this override - so only the pin control strip stays
		// interactive when the property is non-editable.
		Row->EditCondition(TAttribute<bool>(true), FOnBooleanValueChanged());
		TSharedPtr<IPropertyHandle> RowHandle = Row->GetPropertyHandle();

		// Extract the default value widget from the native row BEFORE
		// switching to CustomWidget mode. The name widget is built
		// manually - GetDefaultWidgets yields an empty/broken name for
		// some struct types.
		TSharedPtr<SWidget> NameWidget;
		TSharedPtr<SWidget> ValueWidget;
		Row->GetDefaultWidgets(NameWidget, ValueWidget);

		Row->CustomWidget(/*bShowChildren=*/ true)
		.NameContent()
		[SNew(STextBlock)
			.Text(Property->GetDisplayNameText())
			.ToolTipText(Property->GetToolTipText())
			.Font(IDetailLayoutBuilder::GetDetailFont())]
		.ValueContent()
		[SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			[
				// EditCondition / CPF_EditConst greying applied ONLY here, not
				// to the pin control strip to the right.
				SNew(SBox)
				.IsEnabled_Lambda([RowHandle]()
				{
					return RowHandle.IsValid() && RowHandle->IsEditable();
				})
				[ValueWidget.ToSharedRef()]]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.f, 0.f, 0.f, 0.f)
			[BuildPinControlStrip(PinName)]];
	}

	// Fallback rows for unmatched pins 
	//
	// Declared input pins that had no matching UPROPERTY (neither exact
	// nor Context-prefixed). Scalar types get a string-based text editor;
	// Actor/Object types get a read-only "None" label since a runtime object
	// reference cannot be meaningfully authored as a string.
	for (const FComposableCameraNodePinDeclaration& Decl: Declarations)
	{
		if (Decl.Direction != EComposableCameraPinDirection::Input)
		{
			continue;
		}
		if (MatchedPinNames.Contains(Decl.PinName))
		{
			continue;
		}

		const FName PinName = Decl.PinName;
		const FText DisplayName = Decl.DisplayName.IsEmpty()
			? FText::FromName(PinName)
			: Decl.DisplayName;
		const FString ClassDefault = Decl.DefaultValueString;

		// Build the value widget: text editor for scalars, read-only label
		// for Actor/Object/Delegate types that can only be wired or exposed.
		const bool bIsObjectType =
			Decl.PinType == EComposableCameraPinType::Actor ||
			Decl.PinType == EComposableCameraPinType::Object;
		const bool bIsDelegateType =
			Decl.PinType == EComposableCameraPinType::Delegate;

		TSharedRef<SWidget> ValueWidget = (bIsObjectType || bIsDelegateType)
			? StaticCastSharedRef<SWidget>(SNew(STextBlock)
				.Text(bIsDelegateType
					? LOCTEXT("DelegatePinNone", "Bind at activation")
					: LOCTEXT("ObjectPinNone", "None"))
				.Font(IDetailLayoutBuilder::GetDetailFont())
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.ToolTipText(bIsDelegateType
					? LOCTEXT("DelegatePinFallbackTooltip",
						"Delegate pins are bound at activation time through the K2 Activate Composable Camera node. "
						"Expose this pin as a camera parameter to make it available to callers.")
					: LOCTEXT("ObjectPinFallbackTooltip",
						"Actor/Object pins cannot have a default value. "
						"Wire this pin or expose it as a camera parameter.")))
			: StaticCastSharedRef<SWidget>(SNew(SEditableTextBox)
				.Text_Lambda([WeakSelf, PinName, ClassDefault]()
				{
					if (const TSharedPtr<FComposableCameraNodeGraphNodeDetails> Pinned = WeakSelf.Pin())
					{
						return Pinned->GetPinDefaultValueText(PinName, ClassDefault);
					}
					return FText::GetEmpty();
				})
				.OnTextCommitted_Lambda([WeakSelf, PinName]
					(const FText& NewText, ETextCommit::Type CommitType)
				{
					if (const TSharedPtr<FComposableCameraNodeGraphNodeDetails> Pinned = WeakSelf.Pin())
					{
						Pinned->OnPinDefaultValueCommitted(NewText, CommitType, PinName);
					}
				})
				.SelectAllTextWhenFocused(true)
				.ToolTipText(LOCTEXT("StringFallbackTooltip",
					"Default value for this pin (no matching UPROPERTY found). "
					"Enter the value as a string in the same format the runtime parses.")));

		PropertiesCategory.AddCustomRow(DisplayName)
		.NameContent()
		[SNew(STextBlock)
			.Text(DisplayName)
			.ToolTipText(Decl.Tooltip)
			.Font(IDetailLayoutBuilder::GetDetailFont())]
		.ValueContent()
		.MinDesiredWidth(200.f)
		[SNew(SHorizontalBox)

			// Value widget (text editor or read-only "None").
			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			[ValueWidget]

			// Reuse shared "As Pin" + "[Exposed]" strip.
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(8.f, 0.f, 0.f, 0.f)
			[BuildPinControlStrip(PinName)]];
	}

	// CallInEditor UFUNCTION buttons 
	//
	// Surface any UFUNCTION(CallInEditor) declared on the underlying camera
	// node template as a button row at the bottom of the Properties
	// category. UE's standard UObject Details handling auto-surfaces these,
	// but our custom layout above replaces the default category - so we
	// explicitly iterate the template's UFUNCTIONs here. Generalises:
	// any node that adds a zero-arg CallInEditor function gets a button
	// automatically.
	//
	// Only zero-arg, void-returning functions are wired up - matches the
	// stock UE Details panel CallInEditor behavior. Functions with params
	// would need a custom row with parameter widgets.
	for (TFieldIterator<UFunction> FuncIt(GraphNode->NodeTemplate->GetClass()); FuncIt; ++FuncIt)
	{
		UFunction* Func = *FuncIt;
		if (!Func || !Func->HasMetaData(TEXT("CallInEditor")) || Func->NumParms != 0)
		{
			continue;
		}

		const FString DisplayMeta = Func->GetMetaData(TEXT("DisplayName"));
		const FText DisplayText = DisplayMeta.IsEmpty()
			? FText::FromName(Func->GetFName())
			: FText::FromString(DisplayMeta);

		TWeakObjectPtr<UObject> WeakTemplate = GraphNode->NodeTemplate.Get();
		const FName FuncName = Func->GetFName();

		PropertiesCategory.AddCustomRow(DisplayText)
		.WholeRowContent()
		[SNew(SButton)
			.HAlign(HAlign_Center)
			.OnClicked_Lambda([WeakTemplate, FuncName]() -> FReply
			{
				if (UObject* Template = WeakTemplate.Get())
				{
					if (UFunction* F = Template->FindFunction(FuncName))
					{
						Template->ProcessEvent(F, nullptr);
					}
				}
				return FReply::Handled();
			})
			[SNew(STextBlock)
				.Text(DisplayText)
				.Font(IDetailLayoutBuilder::GetDetailFont())]];
	}
}

// Private helpers 

UComposableCameraNodeGraphNode* FComposableCameraNodeGraphNodeDetails::GetGraphNode() const
{
	return WeakGraphNode.Get();
}

ECheckBoxState FComposableCameraNodeGraphNodeDetails::GetAsPinCheckState(FName PinName) const
{
	if (UComposableCameraNodeGraphNode* GraphNode = GetGraphNode())
	{
		return GraphNode->GetEffectivePinAsPin(PinName)
			? ECheckBoxState::Checked: ECheckBoxState::Unchecked;
	}
	return ECheckBoxState::Undetermined;
}

void FComposableCameraNodeGraphNodeDetails::OnAsPinCheckChanged(ECheckBoxState NewState, FName PinName)
{
	UComposableCameraNodeGraphNode* GraphNode = GetGraphNode();
	if (!GraphNode || NewState == ECheckBoxState::Undetermined)
	{
		return;
	}

	const bool bNewAsPin = (NewState == ECheckBoxState::Checked);

	UComposableCameraNodeGraph* OwningGraph =
		Cast<UComposableCameraNodeGraph>(GraphNode->GetGraph());

	// FScopedTransaction MUST outlive FComposableCameraDetailsRebuildScope so the
	// coalesced SyncToTypeAsset() in ~Scope runs INSIDE the transaction.
	FScopedTransaction Transaction(LOCTEXT("ToggleAsPin", "Toggle Pin Visibility"));
	FComposableCameraDetailsRebuildScope Scope(OwningGraph);
	if (OwningGraph)
	{
		OwningGraph->Modify();
	}
	GraphNode->SetPinAsPin(PinName, bNewAsPin);
	GraphNode->ReconstructPins();

	if (OwningGraph)
	{
		OwningGraph->NotifyGraphChanged();
	}
	// ~Scope runs SyncToTypeAsset before ~Transaction closes.
}

EVisibility FComposableCameraNodeGraphNodeDetails::GetExposedChipVisibility(FName PinName) const
{
	if (UComposableCameraNodeGraphNode* GraphNode = GetGraphNode())
	{
		if (GraphNode->IsInputPinExposed(PinName))
		{
			return EVisibility::Visible;
		}
	}
	return EVisibility::Collapsed;
}

FText FComposableCameraNodeGraphNodeDetails::GetPinDefaultValueText(FName PinName, FString ClassDefault) const
{
	if (UComposableCameraNodeGraphNode* GraphNode = GetGraphNode())
	{
		if (const FComposableCameraPinOverride* Override = GraphNode->FindPinOverride(PinName))
		{
			if (Override->bHasDefaultOverride)
			{
				return FText::FromString(Override->DefaultValueOverride);
			}
		}
	}
	return FText::FromString(ClassDefault);
}

void FComposableCameraNodeGraphNodeDetails::OnPinDefaultValueCommitted(const FText& NewText, ETextCommit::Type CommitType, FName PinName)
{
	if (CommitType != ETextCommit::OnEnter && CommitType != ETextCommit::OnUserMovedFocus)
	{
		return;
	}

	UComposableCameraNodeGraphNode* GraphNode = GetGraphNode();
	if (!GraphNode)
	{
		return;
	}

	UComposableCameraNodeGraph* OwningGraph =
		Cast<UComposableCameraNodeGraph>(GraphNode->GetGraph());

	// FScopedTransaction MUST outlive FComposableCameraDetailsRebuildScope so the
	// coalesced SyncToTypeAsset() in ~Scope runs INSIDE the transaction.
	FScopedTransaction Transaction(LOCTEXT("EditPinDefault", "Edit Pin Default Value"));
	FComposableCameraDetailsRebuildScope Scope(OwningGraph);
	if (OwningGraph)
	{
		OwningGraph->Modify();
	}
	GraphNode->SetPinDefaultOverride(PinName, NewText.ToString());

	if (OwningGraph)
	{
		OwningGraph->NotifyGraphChanged();
	}
	// ~Scope runs SyncToTypeAsset before ~Transaction closes.
}

#undef LOCTEXT_NAMESPACE
