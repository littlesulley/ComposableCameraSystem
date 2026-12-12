// Copyright 2026 Sulley. All Rights Reserved.

#include "Widgets/SComposableCameraFindInGraph.h"

#include "DataAssets/ComposableCameraTypeAsset.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editors/ComposableCameraNodeGraph.h"
#include "Editors/ComposableCameraNodeGraphNode.h"
#include "Editors/ComposableCameraRerouteGraphNode.h"
#include "Editors/ComposableCameraVariableGraphNode.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "Nodes/ComposableCameraCameraNodeBase.h"
#include "Nodes/ComposableCameraComputeNodeBase.h"
#include "Nodes/ComposableCameraNodePinTypes.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleColors.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"

#define LOCTEXT_NAMESPACE "SComposableCameraFindInGraph"

namespace
{
	FString DescribeCameraPinType(
		EComposableCameraPinType PinType,
		const UScriptStruct* StructType,
		const UEnum* EnumType,
		const UFunction* SignatureFunction)
	{
		switch (PinType)
		{
		case EComposableCameraPinType::Bool:      return TEXT("Bool");
		case EComposableCameraPinType::Int32:     return TEXT("Int32");
		case EComposableCameraPinType::Float:     return TEXT("Float");
		case EComposableCameraPinType::Double:    return TEXT("Double");
		case EComposableCameraPinType::Vector2D:  return TEXT("Vector2D");
		case EComposableCameraPinType::Vector3D:  return TEXT("Vector3D");
		case EComposableCameraPinType::Vector4:   return TEXT("Vector4");
		case EComposableCameraPinType::Rotator:   return TEXT("Rotator");
		case EComposableCameraPinType::Transform: return TEXT("Transform");
		case EComposableCameraPinType::Name:      return TEXT("Name");
		case EComposableCameraPinType::Actor:     return TEXT("Actor");
		case EComposableCameraPinType::Object:    return TEXT("Object");
		case EComposableCameraPinType::Enum:
			return EnumType ? FString::Printf(TEXT("Enum (%s)"), *EnumType->GetName()) : TEXT("Enum");
		case EComposableCameraPinType::Struct:
			return StructType ? FString::Printf(TEXT("Struct (%s)"), *StructType->GetName()) : TEXT("Struct");
		case EComposableCameraPinType::Delegate:
			return SignatureFunction ? FString::Printf(TEXT("Delegate (%s)"), *SignatureFunction->GetName()) : TEXT("Delegate");
		default:
			return TEXT("Unknown");
		}
	}

	bool MatchesAllTokens(const TArray<FString>& Tokens, const FString& Haystack)
	{
		if (Tokens.IsEmpty())
		{
			return false;
		}
		for (const FString& Token : Tokens)
		{
			if (!Haystack.Contains(Token, ESearchCase::IgnoreCase))
			{
				return false;
			}
		}
		return true;
	}
}

void SComposableCameraFindInGraph::Construct(const FArguments& InArgs)
{
	WeakTypeAsset = InArgs._TypeAsset;
	WeakNodeGraph = InArgs._NodeGraph;
	OnJumpToNode = InArgs._OnJumpToNode;
	OnFocusTypeAssetRoot = InArgs._OnFocusTypeAssetRoot;
	OnDismissSearch = InArgs._OnDismissSearch;

	SummaryStatusText = LOCTEXT("InitialHint", "Type to search nodes, pins, overrides, parameters, variables, comments, 'muted', or 'error'.");

	const TWeakPtr<SComposableCameraFindInGraph> WeakSelf = SharedThis(this);

	ChildSlot
	[
		SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(6.f)
		[
			SNew(SVerticalBox)

			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(0.f, 0.f, 0.f, 6.f)
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText(LOCTEXT("SearchHint", "Find nodes, pins, parameters, variables, comments, 'muted', 'error'..."))
					.OnTextChanged(this, &SComposableCameraFindInGraph::OnSearchTextChanged)
					.OnTextCommitted(this, &SComposableCameraFindInGraph::OnSearchTextCommitted)
					.DelayChangeNotificationsWhileTyping(false)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(10.f, 0.f, 4.f, 0.f)
				[
					SNew(STextBlock)
					.Font(FCoreStyle::GetDefaultFontStyle("Regular", 9))
					.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					.Text_Lambda([WeakSelf]()
					{
						const TSharedPtr<SComposableCameraFindInGraph> Self = WeakSelf.Pin();
						return Self.IsValid() ? Self->SummaryStatusText : FText::GetEmpty();
					})
				]
			]

			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				SAssignNew(TreeView, STreeView<TSharedPtr<FComposableCameraGraphSearchResult>>)
				.TreeItemsSource(&RootItems)
				.OnGenerateRow(this, &SComposableCameraFindInGraph::OnGenerateRow)
				.OnGetChildren(this, &SComposableCameraFindInGraph::OnGetChildren)
				.OnSelectionChanged(this, &SComposableCameraFindInGraph::OnTreeSelectionChanged)
				.OnMouseButtonDoubleClick(this, &SComposableCameraFindInGraph::OnTreeMouseButtonDoubleClick)
				.SelectionMode(ESelectionMode::Single)
			]
		]
	];
}

void SComposableCameraFindInGraph::FocusSearchBox()
{
	RefreshSearchResults();
	if (SearchBox.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().SetKeyboardFocus(SearchBox, EFocusCause::SetDirectly);
	}
}

void SComposableCameraFindInGraph::SetSearchTargets(
	UComposableCameraTypeAsset* InTypeAsset,
	UComposableCameraNodeGraph* InNodeGraph)
{
	WeakTypeAsset = InTypeAsset;
	WeakNodeGraph = InNodeGraph;
	RefreshSearchResults();
}

void SComposableCameraFindInGraph::RefreshSearchResults()
{
	RebuildResults(CurrentSearchText.ToString());
}

FReply SComposableCameraFindInGraph::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	if (InKeyEvent.GetKey() == EKeys::Escape)
	{
		OnDismissSearch.ExecuteIfBound();
		return FReply::Handled();
	}
	if (InKeyEvent.GetKey() == EKeys::Enter && TreeView.IsValid())
	{
		const TArray<TSharedPtr<FComposableCameraGraphSearchResult>> Selected = TreeView->GetSelectedItems();
		if (!Selected.IsEmpty())
		{
			ActivateSearchResult(Selected[0]);
			return FReply::Handled();
		}
	}
	return SCompoundWidget::OnKeyDown(MyGeometry, InKeyEvent);
}

void SComposableCameraFindInGraph::OnSearchTextChanged(const FText& InFilterText)
{
	CurrentSearchText = InFilterText;
	RebuildResults(InFilterText.ToString());
}

void SComposableCameraFindInGraph::OnSearchTextCommitted(const FText& InFilterText, ETextCommit::Type CommitInfo)
{
	CurrentSearchText = InFilterText;
	RebuildResults(InFilterText.ToString());

	if (CommitInfo == ETextCommit::OnEnter)
	{
		for (const TSharedPtr<FComposableCameraGraphSearchResult>& Group : RootItems)
		{
			if (Group.IsValid() && !Group->Children.IsEmpty())
			{
				if (TreeView.IsValid())
				{
					TreeView->SetSelection(Group->Children[0], ESelectInfo::Direct);
				}
				ActivateSearchResult(Group->Children[0]);
				break;
			}
		}
	}
}

void SComposableCameraFindInGraph::RebuildResults(const FString& RawQuery)
{
	RootItems.Reset();
	TotalLeafMatchCount = 0;

	const FString Trimmed = RawQuery.TrimStartAndEnd();
	if (Trimmed.IsEmpty())
	{
		HighlightText = FText::GetEmpty();
		SummaryStatusText = LOCTEXT("EmptyQueryHint", "Type to search nodes, pins, overrides, parameters, variables, comments, 'muted', or 'error'.");
		if (TreeView.IsValid())
		{
			TreeView->RequestTreeRefresh();
		}
		return;
	}

	TArray<FString> Tokens;
	Trimmed.ParseIntoArrayWS(Tokens);
	HighlightText = FText::FromString(Tokens.IsEmpty() ? Trimmed : Tokens[0]);

	const UComposableCameraTypeAsset* Asset = WeakTypeAsset.Get();
	const UComposableCameraNodeGraph* Graph = WeakNodeGraph.Get();

	TSharedRef<FComposableCameraGraphSearchResult> NodesGroup = MakeShared<FComposableCameraGraphSearchResult>();
	NodesGroup->Kind = EComposableCameraGraphSearchMatchKind::CategoryHeader;
	NodesGroup->BadgeText = LOCTEXT("CatNodesBadge", "NODES");
	NodesGroup->BadgeColor = FLinearColor(0.12f, 0.36f, 0.62f, 1.0f);

	TSharedRef<FComposableCameraGraphSearchResult> PinsGroup = MakeShared<FComposableCameraGraphSearchResult>();
	PinsGroup->Kind = EComposableCameraGraphSearchMatchKind::CategoryHeader;
	PinsGroup->BadgeText = LOCTEXT("CatPinsBadge", "PINS");
	PinsGroup->BadgeColor = FLinearColor(0.16f, 0.48f, 0.34f, 1.0f);

	TSharedRef<FComposableCameraGraphSearchResult> ParamsVarsGroup = MakeShared<FComposableCameraGraphSearchResult>();
	ParamsVarsGroup->Kind = EComposableCameraGraphSearchMatchKind::CategoryHeader;
	ParamsVarsGroup->BadgeText = LOCTEXT("CatVarsBadge", "PARAMS & VARS");
	ParamsVarsGroup->BadgeColor = FLinearColor(0.45f, 0.25f, 0.62f, 1.0f);

	TSharedRef<FComposableCameraGraphSearchResult> CommentsGroup = MakeShared<FComposableCameraGraphSearchResult>();
	CommentsGroup->Kind = EComposableCameraGraphSearchMatchKind::CategoryHeader;
	CommentsGroup->BadgeText = LOCTEXT("CatCommentsBadge", "ANNOTATIONS");
	CommentsGroup->BadgeColor = FLinearColor(0.42f, 0.38f, 0.18f, 1.0f);

	TMap<int32, UComposableCameraNodeGraphNode*> CameraIdxToGraphNode;
	TMap<FGuid, TArray<UComposableCameraVariableGraphNode*>> VarGuidToGraphNodes;
	TMap<FName, TArray<UComposableCameraVariableGraphNode*>> VarNameToGraphNodes;

	if (Graph)
	{
		for (UEdGraphNode* RawNode : Graph->Nodes)
		{
			if (!RawNode)
			{
				continue;
			}

			if (UComposableCameraNodeGraphNode* CamGraphNode = Cast<UComposableCameraNodeGraphNode>(RawNode))
			{
				const UComposableCameraCameraNodeBase* Template = CamGraphNode->NodeTemplate.Get();
				const bool bIsCompute = Template && Template->IsA<UComposableCameraComputeNodeBase>();
				if (!bIsCompute && CamGraphNode->NodeIndex >= 0)
				{
					CameraIdxToGraphNode.Add(CamGraphNode->NodeIndex, CamGraphNode);
				}

				const FString TitleStr = CamGraphNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
				const FString ClassStr = Template ? Template->GetClass()->GetName() : FString();
				const FString CategoryStr = Template ? Template->PaletteCategory.ToString() : FString();
				const bool bMuted = Template && Template->bIsMuted;
				const bool bHasMsg = CamGraphNode->bHasCompilerMessage && !CamGraphNode->ErrorMsg.IsEmpty();

				FString StatusTokens;
				if (bMuted)
				{
					StatusTokens += TEXT(" muted bypass disabled ");
				}
				if (bHasMsg)
				{
					StatusTokens += (CamGraphNode->ErrorType <= EMessageSeverity::Error)
						? TEXT(" error invalid ")
						: TEXT(" warning ");
					StatusTokens += CamGraphNode->ErrorMsg;
				}

				const FString NodeHaystack = FString::Printf(
					TEXT("%s %s %s %s %s"),
					*TitleStr, *ClassStr, *CategoryStr, *CamGraphNode->NodeComment, *StatusTokens);

				if (MatchesAllTokens(Tokens, NodeHaystack))
				{
					TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
					Item->Kind = EComposableCameraGraphSearchMatchKind::Node;
					Item->Title = FText::FromString(TitleStr);

					FString Sub = FString::Printf(TEXT("[%s] %s"),
						CategoryStr.IsEmpty() ? TEXT("Node") : *CategoryStr,
						*ClassStr);
					if (!CamGraphNode->NodeComment.IsEmpty())
					{
						Sub += FString::Printf(TEXT("  // %s"), *CamGraphNode->NodeComment);
					}
					if (bHasMsg)
					{
						Sub += FString::Printf(TEXT("  (%s)"), *CamGraphNode->ErrorMsg);
					}
					Item->Subtitle = FText::FromString(Sub);
					Item->TargetNode = CamGraphNode;

					if (bMuted)
					{
						Item->BadgeText = LOCTEXT("MutedBadge", "MUTED");
						Item->BadgeColor = FLinearColor(0.68f, 0.42f, 0.08f, 1.0f);
					}
					else if (bHasMsg && CamGraphNode->ErrorType <= EMessageSeverity::Error)
					{
						Item->BadgeText = LOCTEXT("ErrorBadge", "ERROR");
						Item->BadgeColor = FLinearColor(0.72f, 0.16f, 0.16f, 1.0f);
					}
					else
					{
						Item->BadgeText = bIsCompute ? LOCTEXT("ComputeBadge", "COMPUTE") : LOCTEXT("CameraBadge", "NODE");
						Item->BadgeColor = bIsCompute
							? FLinearColor(0.18f, 0.45f, 0.55f, 1.0f)
							: FLinearColor(0.18f, 0.35f, 0.58f, 1.0f);
					}
					NodesGroup->Children.Add(Item);
				}

				// Search Pins & Overrides on this node
				if (Template)
				{
					TArray<FComposableCameraNodePinDeclaration> Decls;
					Template->GatherAllPinDeclarations(Decls);
					for (const FComposableCameraNodePinDeclaration& Decl : Decls)
					{
						const FString TypeDesc = DescribeCameraPinType(
							Decl.PinType, Decl.StructType, Decl.EnumType, Decl.SignatureFunction);
						const FString EffectiveDefault = (Decl.Direction == EComposableCameraPinDirection::Input)
							? CamGraphNode->GetEffectivePinDefault(Decl)
							: FString();
						const FComposableCameraPinOverride* Ov = CamGraphNode->FindPinOverride(Decl.PinName);
						const bool bOverridden = Ov && Ov->bHasDefaultOverride;
						const FName ExposedAs = (Decl.Direction == EComposableCameraPinDirection::Input)
							? CamGraphNode->GetExposedPinParameterName(Decl.PinName)
							: NAME_None;

						const FString PinHaystack = FString::Printf(
							TEXT("%s %s %s %s %s %s %s"),
							*TitleStr,
							*Decl.PinName.ToString(),
							*Decl.DisplayName.ToString(),
							*TypeDesc,
							*EffectiveDefault,
							bOverridden ? TEXT("override overridden") : TEXT(""),
							ExposedAs.IsNone() ? TEXT("") : *ExposedAs.ToString());

						if (MatchesAllTokens(Tokens, PinHaystack))
						{
							TSharedRef<FComposableCameraGraphSearchResult> PinItem = MakeShared<FComposableCameraGraphSearchResult>();
							PinItem->Kind = EComposableCameraGraphSearchMatchKind::Pin;
							PinItem->Title = FText::FromString(FString::Printf(
								TEXT("%s  •  %s (%s)"),
								*TitleStr,
								*Decl.PinName.ToString(),
								*TypeDesc));

							FString PinSub = (Decl.Direction == EComposableCameraPinDirection::Input)
								? TEXT("Input Pin")
								: TEXT("Output Pin");
							if (!ExposedAs.IsNone())
							{
								PinSub += FString::Printf(TEXT("  [Exposed as '%s']"), *ExposedAs.ToString());
							}
							else if (!EffectiveDefault.IsEmpty())
							{
								PinSub += FString::Printf(TEXT("  = %s%s"),
									*EffectiveDefault,
									bOverridden ? TEXT(" (override)") : TEXT(""));
							}
							PinItem->Subtitle = FText::FromString(PinSub);
							PinItem->BadgeText = (Decl.Direction == EComposableCameraPinDirection::Input)
								? LOCTEXT("PinInBadge", "IN")
								: LOCTEXT("PinOutBadge", "OUT");
							PinItem->BadgeColor = (Decl.Direction == EComposableCameraPinDirection::Input)
								? FLinearColor(0.16f, 0.48f, 0.34f, 1.0f)
								: FLinearColor(0.22f, 0.52f, 0.44f, 1.0f);
							PinItem->TargetNode = CamGraphNode;
							PinsGroup->Children.Add(PinItem);
						}
					}
				}
			}
			else if (UComposableCameraVariableGraphNode* VarGraphNode = Cast<UComposableCameraVariableGraphNode>(RawNode))
			{
				if (VarGraphNode->VariableGuid.IsValid())
				{
					VarGuidToGraphNodes.FindOrAdd(VarGraphNode->VariableGuid).Add(VarGraphNode);
				}
				if (!VarGraphNode->VariableName.IsNone())
				{
					VarNameToGraphNodes.FindOrAdd(VarGraphNode->VariableName).Add(VarGraphNode);
				}

				const FString TitleStr = VarGraphNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
				const FString VarNodeHaystack = FString::Printf(
					TEXT("%s %s %s variable %s"),
					*TitleStr,
					*VarGraphNode->VariableName.ToString(),
					VarGraphNode->bIsSetter ? TEXT("set setter") : TEXT("get getter"),
					*VarGraphNode->NodeComment);

				if (MatchesAllTokens(Tokens, VarNodeHaystack))
				{
					TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
					Item->Kind = EComposableCameraGraphSearchMatchKind::Variable;
					Item->Title = FText::FromString(TitleStr);
					Item->Subtitle = FText::FromString(VarGraphNode->bIsSetter
						? TEXT("Placed Set Variable Graph Node")
						: TEXT("Placed Get Variable Graph Node"));
					Item->BadgeText = VarGraphNode->bIsSetter ? LOCTEXT("VarSetBadge", "SET") : LOCTEXT("VarGetBadge", "GET");
					Item->BadgeColor = FLinearColor(0.45f, 0.25f, 0.62f, 1.0f);
					Item->TargetNode = VarGraphNode;
					ParamsVarsGroup->Children.Add(Item);
				}
			}
			else if (UEdGraphNode_Comment* CommentNode = Cast<UEdGraphNode_Comment>(RawNode))
			{
				const FString CommentHaystack = FString::Printf(TEXT("comment %s"), *CommentNode->NodeComment);
				if (MatchesAllTokens(Tokens, CommentHaystack))
				{
					TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
					Item->Kind = EComposableCameraGraphSearchMatchKind::CommentOrReroute;
					Item->Title = FText::FromString(CommentNode->NodeComment.IsEmpty() ? TEXT("(Empty Comment)") : CommentNode->NodeComment);
					Item->Subtitle = LOCTEXT("CommentSubtitle", "Comment Box");
					Item->BadgeText = LOCTEXT("CommentBadge", "COMMENT");
					Item->BadgeColor = FLinearColor(0.42f, 0.38f, 0.18f, 1.0f);
					Item->TargetNode = CommentNode;
					CommentsGroup->Children.Add(Item);
				}
			}
			else if (UComposableCameraRerouteGraphNode* RerouteNode = Cast<UComposableCameraRerouteGraphNode>(RawNode))
			{
				const FString RerouteTitle = RerouteNode->GetNodeTitle(ENodeTitleType::FullTitle).ToString();
				const FString RerouteHaystack = FString::Printf(TEXT("reroute knot %s %s"), *RerouteTitle, *RerouteNode->NodeComment);
				if (MatchesAllTokens(Tokens, RerouteHaystack))
				{
					TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
					Item->Kind = EComposableCameraGraphSearchMatchKind::CommentOrReroute;
					Item->Title = FText::FromString(RerouteNode->NodeComment.IsEmpty() ? TEXT("Reroute Knot") : RerouteNode->NodeComment);
					Item->Subtitle = LOCTEXT("RerouteSubtitle", "Wire Reroute Node");
					Item->BadgeText = LOCTEXT("RerouteBadge", "REROUTE");
					Item->BadgeColor = FLinearColor(0.35f, 0.35f, 0.38f, 1.0f);
					Item->TargetNode = RerouteNode;
					CommentsGroup->Children.Add(Item);
				}
			}
		}
	}

	// Search Asset-Level Exposed Parameters, Exposed Variables, and Internal Variables
	if (Asset)
	{
		for (const FComposableCameraExposedParameter& Param : Asset->ExposedParameters)
		{
			const FString TypeDesc = DescribeCameraPinType(Param.PinType, Param.StructType, Param.EnumType, Param.SignatureFunction);
			const FString DefaultStr = Asset->GetExposedParameterDefaultValue(Param);
			const FString ParamHaystack = FString::Printf(
				TEXT("parameter exposed %s %s %s %s %s %s"),
				*Param.ParameterName.ToString(),
				*Param.DisplayName.ToString(),
				*TypeDesc,
				*Param.TargetPinName.ToString(),
				*Param.Tooltip.ToString(),
				*DefaultStr);

			if (MatchesAllTokens(Tokens, ParamHaystack))
			{
				TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
				Item->Kind = EComposableCameraGraphSearchMatchKind::ExposedParameter;
				Item->Title = FText::FromString(FString::Printf(TEXT("%s (%s)"), *Param.ParameterName.ToString(), *TypeDesc));
				Item->Subtitle = FText::FromString(FString::Printf(
					TEXT("Exposed Parameter -> Node %d.%s%s"),
					Param.TargetNodeIndex,
					*Param.TargetPinName.ToString(),
					DefaultStr.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("  [Default: %s]"), *DefaultStr)));
				Item->BadgeText = LOCTEXT("ExposedParamBadge", "PARAM");
				Item->BadgeColor = FLinearColor(0.14f, 0.50f, 0.52f, 1.0f);
				if (UComposableCameraNodeGraphNode* const* FoundTarget = CameraIdxToGraphNode.Find(Param.TargetNodeIndex))
				{
					Item->TargetNode = *FoundTarget;
				}
				else
				{
					Item->bFocusTypeAssetDetails = true;
				}
				ParamsVarsGroup->Children.Add(Item);
			}
		}

		auto SearchVariableList = [&](const TArray<FComposableCameraInternalVariable>& Vars, bool bIsExposedVar)
		{
			for (const FComposableCameraInternalVariable& Var : Vars)
			{
				const FString TypeDesc = DescribeCameraPinType(Var.VariableType, Var.StructType, Var.EnumType, nullptr);
				const FString InitStr = Var.GetInitialValueAsString();
				const FString VarHaystack = FString::Printf(
					TEXT("variable %s %s %s %s %s"),
					bIsExposedVar ? TEXT("exposed") : TEXT("internal"),
					*Var.VariableName.ToString(),
					*TypeDesc,
					*Var.Tooltip.ToString(),
					*InitStr);

				if (MatchesAllTokens(Tokens, VarHaystack))
				{
					TSharedRef<FComposableCameraGraphSearchResult> Item = MakeShared<FComposableCameraGraphSearchResult>();
					Item->Kind = EComposableCameraGraphSearchMatchKind::Variable;
					Item->Title = FText::FromString(FString::Printf(TEXT("%s (%s)"), *Var.VariableName.ToString(), *TypeDesc));
					Item->Subtitle = FText::FromString(FString::Printf(
						TEXT("%s%s"),
						bIsExposedVar ? TEXT("Exposed Variable Definition") : TEXT("Internal Variable Definition"),
						InitStr.IsEmpty() ? TEXT("") : *FString::Printf(TEXT("  [Initial: %s]"), *InitStr)));
					Item->BadgeText = bIsExposedVar ? LOCTEXT("ExposedVarBadge", "EXPOSED VAR") : LOCTEXT("InternalVarBadge", "INTERNAL VAR");
					Item->BadgeColor = FLinearColor(0.45f, 0.25f, 0.62f, 1.0f);

					UComposableCameraVariableGraphNode* FirstPlaced = nullptr;
					if (Var.VariableGuid.IsValid())
					{
						if (const TArray<UComposableCameraVariableGraphNode*>* Placed = VarGuidToGraphNodes.Find(Var.VariableGuid))
						{
							if (!Placed->IsEmpty())
							{
								FirstPlaced = (*Placed)[0];
							}
						}
					}
					if (!FirstPlaced)
					{
						if (const TArray<UComposableCameraVariableGraphNode*>* Placed = VarNameToGraphNodes.Find(Var.VariableName))
						{
							if (!Placed->IsEmpty())
							{
								FirstPlaced = (*Placed)[0];
							}
						}
					}

					if (FirstPlaced)
					{
						Item->TargetNode = FirstPlaced;
					}
					else
					{
						Item->bFocusTypeAssetDetails = true;
					}
					ParamsVarsGroup->Children.Add(Item);
				}
			}
		};

		SearchVariableList(Asset->ExposedVariables, /*bIsExposedVar=*/true);
		SearchVariableList(Asset->InternalVariables, /*bIsExposedVar=*/false);
	}

	auto AppendGroupIfNonEmpty = [&](const TSharedRef<FComposableCameraGraphSearchResult>& Group, const FText& BaseLabel)
	{
		if (!Group->Children.IsEmpty())
		{
			Group->Title = FText::Format(LOCTEXT("CategoryCountFmt", "{0} ({1})"), BaseLabel, FText::AsNumber(Group->Children.Num()));
			TotalLeafMatchCount += Group->Children.Num();
			RootItems.Add(Group);
		}
	};

	AppendGroupIfNonEmpty(NodesGroup, LOCTEXT("NodesGroupTitle", "Nodes"));
	AppendGroupIfNonEmpty(PinsGroup, LOCTEXT("PinsGroupTitle", "Pins & Overrides"));
	AppendGroupIfNonEmpty(ParamsVarsGroup, LOCTEXT("ParamsVarsGroupTitle", "Parameters & Variables"));
	AppendGroupIfNonEmpty(CommentsGroup, LOCTEXT("CommentsGroupTitle", "Comments & Reroutes"));

	SummaryStatusText = TotalLeafMatchCount > 0
		? FText::Format(LOCTEXT("MatchCountFmt", "{0} matches"), FText::AsNumber(TotalLeafMatchCount))
		: LOCTEXT("NoMatchesFound", "No matches found");

	if (TreeView.IsValid())
	{
		TreeView->RequestTreeRefresh();
		for (const TSharedPtr<FComposableCameraGraphSearchResult>& Group : RootItems)
		{
			TreeView->SetItemExpansion(Group, true);
		}
	}
}

void SComposableCameraFindInGraph::ActivateSearchResult(const TSharedPtr<FComposableCameraGraphSearchResult>& Item)
{
	if (!Item.IsValid() || Item->Kind == EComposableCameraGraphSearchMatchKind::CategoryHeader)
	{
		return;
	}
	if (UEdGraphNode* Target = Item->TargetNode.Get())
	{
		OnJumpToNode.ExecuteIfBound(Target);
	}
	else if (Item->bFocusTypeAssetDetails)
	{
		OnFocusTypeAssetRoot.ExecuteIfBound();
	}
}

TSharedRef<ITableRow> SComposableCameraFindInGraph::OnGenerateRow(
	TSharedPtr<FComposableCameraGraphSearchResult> InItem,
	const TSharedRef<STableViewBase>& OwnerTable)
{
	const bool bIsHeader = InItem->Kind == EComposableCameraGraphSearchMatchKind::CategoryHeader;
	const FSlateFontInfo TitleFont = FCoreStyle::GetDefaultFontStyle(bIsHeader ? "Bold" : "Regular", bIsHeader ? 9 : 9);
	const FSlateFontInfo SubFont = FCoreStyle::GetDefaultFontStyle("Regular", 8);
	const FSlateFontInfo BadgeFont = FCoreStyle::GetDefaultFontStyle("Bold", 7);

	return SNew(STableRow<TSharedPtr<FComposableCameraGraphSearchResult>>, OwnerTable)
		.Padding(FMargin(4.f, 2.f))
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 8.f, 0.f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("WhiteBrush"))
				.BorderBackgroundColor(InItem->BadgeColor)
				.Padding(FMargin(5.f, 1.5f))
				[
					SNew(STextBlock)
					.Text(InItem->BadgeText)
					.Font(BadgeFont)
					.ColorAndOpacity(FLinearColor::White)
				]
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 10.f, 0.f)
			[
				SNew(STextBlock)
				.Text(InItem->Title)
				.HighlightText(bIsHeader ? FText::GetEmpty() : HighlightText)
				.Font(TitleFont)
				.ColorAndOpacity(bIsHeader ? FStyleColors::ForegroundHeader : FStyleColors::Foreground)
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(InItem->Subtitle)
				.HighlightText(bIsHeader ? FText::GetEmpty() : HighlightText)
				.Font(SubFont)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		];
}

void SComposableCameraFindInGraph::OnGetChildren(
	TSharedPtr<FComposableCameraGraphSearchResult> InItem,
	TArray<TSharedPtr<FComposableCameraGraphSearchResult>>& OutChildren)
{
	if (InItem.IsValid())
	{
		OutChildren = InItem->Children;
	}
}

void SComposableCameraFindInGraph::OnTreeSelectionChanged(
	TSharedPtr<FComposableCameraGraphSearchResult> Item,
	ESelectInfo::Type SelectInfo)
{
	if (SelectInfo != ESelectInfo::Direct && Item.IsValid())
	{
		ActivateSearchResult(Item);
	}
}

void SComposableCameraFindInGraph::OnTreeMouseButtonDoubleClick(TSharedPtr<FComposableCameraGraphSearchResult> Item)
{
	ActivateSearchResult(Item);
}

#if WITH_DEV_AUTOMATION_TESTS
int32 SComposableCameraFindInGraph::ExecuteSearchForTesting(
	const FString& Query,
	TArray<TSharedPtr<FComposableCameraGraphSearchResult>>* OutLeafMatches)
{
	CurrentSearchText = FText::FromString(Query);
	RebuildResults(Query);
	if (OutLeafMatches)
	{
		OutLeafMatches->Reset();
		for (const TSharedPtr<FComposableCameraGraphSearchResult>& Group : RootItems)
		{
			if (Group.IsValid())
			{
				OutLeafMatches->Append(Group->Children);
			}
		}
	}
	return TotalLeafMatchCount;
}
#endif

#undef LOCTEXT_NAMESPACE
