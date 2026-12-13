/*---------------------------------------------------------------------------------------------
 *  Copyright (c) Howaajin. All rights reserved.
 *  Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "Formatter.h"
#include "FormatterCommands.h"
#include "FormatterGraph.h"
#include "GraphFormattingStyle.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2GraphFormatter.h"
#include "UEGraphAdapter.h"
#include "FormatterLog.h"

#include "BehaviorTree/BehaviorTree.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Notifications/NotificationManager.h"
#include "GraphEditor.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Math/Ray.h"
#include "Modules/ModuleManager.h"
#include "SGraphNodeComment.h"
#include "SGraphPanel.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "Widgets/Notifications/SNotificationList.h"

#define LOCTEXT_NAMESPACE "GraphFormatter"

struct FFormatter::FPendingK2Format
{
	TWeakPtr<SGraphEditor> Editor;
	TWeakObjectPtr<UEdGraph> Graph;
	TArray<TWeakObjectPtr<UEdGraphNode>> Scope;
	TSet<TWeakObjectPtr<UEdGraphNode>> ExplicitSelection;
	GraphFormatter::K2::EK2WireRouting WireRouting = GraphFormatter::K2::EK2WireRouting::Keep;
	GraphFormatter::EFormatLayout Layout = GraphFormatter::EFormatLayout::FollowStyle;
	bool bGraphChanged = false;
	int32 RetryCount = 0;
};

namespace
{
void ShowFormatterNotification(const FText& Text, const SNotificationItem::ECompletionState State)
{
	FNotificationInfo Info(Text);
	Info.bFireAndForget = true;
	Info.ExpireDuration = 4.0f;
	if (const TSharedPtr<SNotificationItem> Item = FSlateNotificationManager::Get().AddNotification(Info))
	{
		Item->SetCompletionState(State);
	}
}

FGuid GetTopUndoTransactionId()
{
	if (GEditor == nullptr || GEditor->Trans == nullptr) { return FGuid(); }
	return GEditor->Trans->GetUndoContext(true).TransactionId;
}

void ShowWorseThanAuthoredNotification(const GraphFormatter::K2::FK2FormatResult& Result)
{
	const FGuid FormatTransactionId = GetTopUndoTransactionId();
	FNotificationInfo Info(LOCTEXT("WorseThanAuthored", "Graph formatted, but the new layout scores worse than your layout."));
	Info.SubText = FText::Format(
		LOCTEXT(
			"WorseThanAuthoredDetail", "Readability penalty {0}, was {1} (lower is better). Undo restores your layout. Details: Output Log, LogGraphFormatter."
		),
		FText::AsNumber(FMath::RoundToInt(Result.FormattedReadabilityPenalty.Get(0.0))),
		FText::AsNumber(FMath::RoundToInt(Result.AuthoredReadabilityPenalty.Get(0.0)))
	);
	Info.Image = FAppStyle::GetBrush(TEXT("Icons.WarningWithColor"));
	Info.bUseSuccessFailIcons = false;
	Info.bFireAndForget = true;
	Info.ExpireDuration = 12.0f;
	Info.WidthOverride = 420.0f;
	const TSharedRef<TWeakPtr<SNotificationItem>> WeakItem = MakeShared<TWeakPtr<SNotificationItem>>();
	const auto UndoFormat = [FormatTransactionId, WeakItem]()
	{
		const bool bFormatIsTop = FormatTransactionId.IsValid() && GetTopUndoTransactionId() == FormatTransactionId;
		const bool bUndone = bFormatIsTop && GEditor->UndoTransaction();
		if (const TSharedPtr<SNotificationItem> Item = WeakItem->Pin())
		{
			Item->SetText(
				bUndone ? LOCTEXT("WorseThanAuthoredUndone", "Format undone. Your layout is back.")
						: LOCTEXT("WorseThanAuthoredNotUndone", "Not undone: the graph changed after the format. Use Edit > Undo History.")
			);
			Item->SetSubText(FText::GetEmpty());
			Item->SetCompletionState(bUndone ? SNotificationItem::CS_Success : SNotificationItem::CS_Fail);
			Item->ExpireAndFadeout();
		}
	};
	Info.ButtonDetails.Add(FNotificationButtonInfo(
		LOCTEXT("WorseThanAuthoredUndo", "Undo"),
		LOCTEXT("WorseThanAuthoredUndoTip", "Undo this format. Same as Ctrl+Z while nothing else has changed."),
		FSimpleDelegate::CreateLambda(UndoFormat),
		SNotificationItem::CS_None
	));
	*WeakItem = FSlateNotificationManager::Get().AddNotification(Info);
}

[[nodiscard]]
EFormatGate GateDisabledFormatting(const GraphFormatter::FGraphFormattingStyle& Style)
{
	if (!Style.bDisableFormat) { return EFormatGate::Proceed; }
	UE_LOG(LogGraphFormatter, Log, TEXT("Formatting is disabled for this asset by %s."), *Style.SourcePath);
	ShowFormatterNotification(
		FText::Format(
			LOCTEXT("FormattingDisabled", "Formatting is disabled for this asset by {0}."), FText::FromString(Style.SourcePath)
		),
		SNotificationItem::CS_None
	);
	return EFormatGate::Stop;
}

[[nodiscard]]
EFormatGate GateInvalidStyle(const GraphFormatter::FGraphFormattingStyle& Style)
{
	if (Style.bIsValid) { return EFormatGate::Proceed; }
	UE_LOG(
		LogGraphFormatter,
		Warning,
		TEXT("The .graph-format style at %s is invalid; nothing was formatted. %s"),
		*Style.SourcePath,
		*FString::Join(Style.Diagnostics, TEXT(" "))
	);
	ShowFormatterNotification(
		FText::Format(
			LOCTEXT("InvalidStyle", "The .graph-format style at {0} is invalid; nothing was formatted. See the log."),
			FText::FromString(Style.SourcePath)
		),
		SNotificationItem::CS_Fail
	);
	return EFormatGate::Stop;
}

[[nodiscard]]
EFormatGate GateUndoUnavailable(const FScopedTransaction& Transaction)
{
	if (Transaction.IsOutstanding()) { return EFormatGate::Proceed; }
	UE_LOG(LogGraphFormatter, Warning, TEXT("Nothing was moved: the editor is not recording Undo right now."));
	ShowFormatterNotification(
		LOCTEXT("UndoUnavailable", "Nothing was moved: the editor is not recording Undo right now. Try again."),
		SNotificationItem::CS_Fail
	);
	return EFormatGate::Stop;
}

void ReportReadOnlyGraph()
{
	UE_LOG(
		LogGraphFormatter,
		Warning,
		TEXT("Formatting was not started because the active graph is read-only. Stop simulation or open the Blueprint that owns the graph.")
	);
	ShowFormatterNotification(
		LOCTEXT(
			"ReadOnlyGraph", "Graph Formatter cannot change this read-only graph. Stop simulation, or open the Blueprint that owns the inherited graph."
		),
		SNotificationItem::CS_Fail
	);
}
} // namespace

void FFormatter::SetCurrentEditor(SGraphEditor* Editor, UObject* Object)
{
	CurrentEditor = Editor;
	IsVerticalLayout = false;
	IsBehaviorTree = false;
	IsBlueprint = false;
	if (Cast<UBehaviorTree>(Object))
	{
		IsVerticalLayout = true;
		IsBehaviorTree = true;
	}
	if (Cast<UBlueprint>(Object)) { IsBlueprint = true; }
	if (Object->GetClass()->GetName() == "NiagaraSystem") { IsVerticalLayout = true; }
}

bool FFormatter::IsAssetSupported(const UObject* Object)
{
	// WHY: the Material editor's graph belongs to a UPreviewMaterial copy of the asset (MaterialEditor.cpp
	// DuplicatePreviewMaterial), so the command target is that copy, not the UMaterial.
	static const TSet<FName> SupportedAssetTypes{
		FName(TEXT("Blueprint")),
		FName(TEXT("AnimBlueprint")),
		FName(TEXT("WidgetBlueprint")),
		FName(TEXT("BehaviorTree")),
		FName(TEXT("Material")),
		FName(TEXT("PreviewMaterial")),
		FName(TEXT("SoundCue")),
		FName(TEXT("NiagaraScript")),
		FName(TEXT("NiagaraSystem")),
		FName(TEXT("MetaSoundSource")),
		FName(TEXT("LevelScriptBlueprint")),
		FName(TEXT("EditorUtilityBlueprint")),
		FName(TEXT("EditorUtilityWidgetBlueprint")),
		FName(TEXT("PCGGraph")),
		FName(TEXT("InterchangeBlueprintPipelineBase")),
		FName(TEXT("MetaSoundPatch")),
	};
	return Object != nullptr && SupportedAssetTypes.Contains(Object->GetClass()->GetFName());
}

namespace
{
struct FWidgetTypeMatcher
{
	explicit FWidgetTypeMatcher(const FName InType)
		: TypeName(InType)
	{
	}

	[[nodiscard]]
	bool IsMatch(const TSharedRef<const SWidget>& InWidget) const
	{ return TypeName == InWidget->GetType(); }

	FName TypeName;
};
} // namespace

SGraphEditor* FFormatter::FindGraphEditorForTopLevelWindow()
{
	const FSlateApplication& Application = FSlateApplication::Get();
	const TSharedPtr<SWindow> ActiveWindow = Application.GetActiveTopLevelWindow();
	if (!ActiveWindow.IsValid()) { return nullptr; }
	const FGeometry InnerWindowGeometry = ActiveWindow->GetWindowGeometryInWindow();
	FArrangedChildren JustWindow(EVisibility::Visible);
	JustWindow.AddWidget(FArrangedWidget(ActiveWindow.ToSharedRef(), InnerWindowGeometry));

	FWidgetPath WidgetPath(ActiveWindow.ToSharedRef(), JustWindow);
	if (WidgetPath.ExtendPathTo(FWidgetTypeMatcher(TEXT("SGraphEditor")), EVisibility::Visible))
	{
		return StaticCast<SGraphEditor*>(&WidgetPath.GetLastWidget().Get());
	}
	return nullptr;
}

SGraphEditor* FFormatter::FindGraphEditorByCursor()
{
	FSlateApplication& Application = FSlateApplication::Get();
	const FWidgetPath WidgetPath =
		Application.LocateWindowUnderMouse(Application.GetCursorPos(), Application.GetInteractiveTopLevelWindows());
	for (int32 Index = WidgetPath.Widgets.Num() - 1; Index >= 0; --Index)
	{
		if (WidgetPath.Widgets[Index].Widget->GetTypeAsString() == TEXT("SGraphEditor"))
		{
			return StaticCast<SGraphEditor*>(&WidgetPath.Widgets[Index].Widget.Get());
		}
	}
	return nullptr;
}

SGraphPanel* FFormatter::GetCurrentPanel() const { return CurrentEditor->GetGraphPanel(); }

SGraphNode* FFormatter::GetWidget(const UEdGraphNode* Node) const
{
	const SGraphPanel* GraphPanel = GetCurrentPanel();
	if (GraphPanel == nullptr) { return nullptr; }
	const TSharedPtr<SGraphNode> NodeWidget = GraphPanel->GetNodeWidgetFromGuid(Node->NodeGuid);
	return NodeWidget.Get();
}

TSet<UEdGraphNode*> FFormatter::GetAllNodes() const
{
	TSet<UEdGraphNode*> Nodes;
	if (CurrentEditor)
	{
		for (UEdGraphNode* Node : CurrentEditor->GetCurrentGraph()->Nodes)
		{
			Nodes.Add(Node);
		}
	}
	return Nodes;
}

float FFormatter::GetCommentNodeTitleHeight(const UEdGraphNode* Node) const
{
	static const FSlateRect TitleBarOffset(13, 8, -3, 0);

	SGraphNode* CommentNode = GetWidget(Node);
	if (CommentNode == nullptr) { return 0; }
	const auto* NodeWidget = StaticCast<SGraphNodeComment*>(CommentNode);
	const FSlateRect Rect = NodeWidget->GetTitleRect();
	return Rect.GetSize().Y + TitleBarOffset.Top;
}

FVector2D FFormatter::GetNodeSize(const UEdGraphNode* Node) const
{
	FVector2f Minimum;
	FVector2f Maximum;
	if (const SGraphPanel* Panel = GetCurrentPanel(); Panel && Panel->GetBoundsForNode(Node, Minimum, Maximum))
	{
		const FVector2D Size = FVector2D(Maximum) - FVector2D(Minimum);
		if (Size.X > 0.0 && Size.Y > 0.0) { return Size; }
	}
	if (const SGraphNode* GraphNode = GetWidget(Node); GraphNode != nullptr)
	{
		const FVector2D Size(GraphNode->GetDesiredSize());
		if (Size.X > 0.0 && Size.Y > 0.0) { return Size; }
	}
	const double Width = Node->NodeWidth > 0 ? Node->NodeWidth : 160.0;
	const double Height = Node->NodeHeight > 0 ? Node->NodeHeight : 80.0;
	return FVector2D(Width, Height);
}

FVector2D FFormatter::GetNodePosition(const UEdGraphNode* Node) const
{
	if (const SGraphNode* GraphNode = GetWidget(Node); GraphNode != nullptr)
	{
		return FVector2D(GraphNode->GetPosition2f());
	}
	return FVector2D(Node->NodePosX, Node->NodePosY);
}

FVector2D FFormatter::GetPinOffset(const UEdGraphPin* Pin) const
{
	const SGraphNode* GraphNode = GetWidget(Pin->GetOwningNodeUnchecked());
	if (GraphNode == nullptr) { return FVector2D::ZeroVector; }
	const TSharedPtr<SGraphPin> PinWidget = GraphNode->FindWidgetForPin(const_cast<UEdGraphPin*>(Pin));
	if (!PinWidget.IsValid()) { return FVector2D::ZeroVector; }
	return PinWidget->GetNodeOffset();
}

FSlateRect FFormatter::GetNodesBound(const TSet<UEdGraphNode*>& Nodes) const
{
	FSlateRect Bound;
	for (const UEdGraphNode* Node : Nodes)
	{
		const FVector2D Pos = GetNodePosition(Node);
		const FVector2D Size = GetNodeSize(Node);
		const FSlateRect NodeBound = FSlateRect::FromPointAndExtent(Pos, Size);
		Bound = Bound.IsValid() ? Bound.Expand(NodeBound) : NodeBound;
	}
	return Bound;
}

TOptional<GraphFormatter::FGraphFormattingStyle> FFormatter::PreCommand()
{
	CancelPendingFormat();
	if (!CurrentEditor) { return {}; }
	CurrentGraph = CurrentEditor->GetCurrentGraph();
	if (!CurrentGraph) { return {}; }
	CurrentPanel = GetCurrentPanel();
	if (!CurrentPanel) { return {}; }
	if (!CurrentPanel->IsGraphEditable())
	{
		ReportReadOnlyGraph();
		return {};
	}

	CurrentPanel->Update();
	CurrentPanel->SlatePrepass();
	return GraphFormatter::FGraphFormattingStyle::LoadForGraph(*CurrentGraph);
}

void FFormatter::PostCommand() { }

ENodesMoved FFormatter::Translate(const TSet<UEdGraphNode*>& Nodes, FVector2D Offset) const
{
	if (!CurrentEditor || !CurrentEditor->GetCurrentGraph()) { return ENodesMoved::None; }
	if (Offset.X == 0 && Offset.Y == 0) { return ENodesMoved::None; }
	ENodesMoved Moved = ENodesMoved::None;
	for (UEdGraphNode* Node : Nodes)
	{
		if (!Node) { continue; }
		const int32 NewX = FMath::RoundToInt32(static_cast<double>(Node->NodePosX) + Offset.X);
		const int32 NewY = FMath::RoundToInt32(static_cast<double>(Node->NodePosY) + Offset.Y);
		if (Node->NodePosX == NewX && Node->NodePosY == NewY) { continue; }
		Node->Modify();
		Node->NodePosX = NewX;
		Node->NodePosY = NewY;
		Moved = ENodesMoved::Moved;
	}
	return Moved;
}

namespace
{
TSet<UEdGraphNode*> GetSelectedNodes(const SGraphEditor* GraphEditor)
{
	TSet<UEdGraphNode*> SelectedGraphNodes;
	for (UObject* Node : GraphEditor->GetSelectedNodes())
	{
		if (UEdGraphNode* GraphNode = Cast<UEdGraphNode>(Node)) { SelectedGraphNodes.Add(GraphNode); }
	}
	return SelectedGraphNodes;
}

bool IsNodeUnderRect(const TSharedRef<SGraphNode> InNodeWidget, const FSlateRect& Rect)
{
	const FVector2D InNodePosition(InNodeWidget->GetPosition2f());
	const FVector2D InNodeSize = InNodeWidget->GetDesiredSize();
	const FSlateRect NodeGeometryGraphSpace(FVector2f(InNodePosition), FVector2f(InNodePosition + InNodeSize));
	return FSlateRect::IsRectangleContained(Rect, NodeGeometryGraphSpace);
}
} // namespace

TSet<UEdGraphNode*> FFormatter::GetNodesUnderComment(const UEdGraphNode_Comment* CommentNode) const
{
	TSet<UEdGraphNode*> Result;
	if (IsAutoSizeComment)
	{
		const FCommentNodeSet& NodesUnderComment = CommentNode->GetNodesUnderComment();
		for (UObject* Object : NodesUnderComment)
		{
			if (UEdGraphNode* Node = Cast<UEdGraphNode>(Object)) { Result.Add(Node); }
		}
		return Result;
	}
	const SGraphNode* CommentNodeWidget = GetWidget(CommentNode);
	if (!CommentNodeWidget) { return Result; }
	const FVector2D CommentSize = CommentNodeWidget->GetDesiredSize();
	if (CommentSize.IsZero()) { return TSet<UEdGraphNode*>(); }
	SGraphPanel* Panel = GetCurrentPanel();
	FChildren* PanelChildren = Panel->GetVisibleChildren();
	const int32 NumChildren = PanelChildren->Num();
	const FVector2D CommentNodePosition(CommentNodeWidget->GetPosition2f());
	const FSlateRect CommentRect = FSlateRect(CommentNodePosition, CommentNodePosition + CommentSize);
	for (int32 NodeIndex = 0; NodeIndex < NumChildren; ++NodeIndex)
	{
		const TSharedRef<SGraphNode> SomeNodeWidget = StaticCastSharedRef<SGraphNode>(PanelChildren->GetChildAt(NodeIndex));
		UObject* GraphObject = SomeNodeWidget->GetObjectBeingDisplayed();
		if (GraphObject != CommentNode)
		{
			if (IsNodeUnderRect(SomeNodeWidget, CommentRect)) { Result.Add(Cast<UEdGraphNode>(GraphObject)); }
		}
	}
	return Result;
}

namespace
{
void AddCommentContentsRecursively(UEdGraphNode_Comment* Comment, TSet<UEdGraphNode*>& Nodes)
{
	if (!Comment) { return; }

	const TSet<UEdGraphNode*> Contents = FFormatter::Instance().GetNodesUnderComment(Comment);
	for (UEdGraphNode* Node : Contents)
	{
		if (!Node || Nodes.Contains(Node)) { continue; }
		Nodes.Add(Node);
		AddCommentContentsRecursively(Cast<UEdGraphNode_Comment>(Node), Nodes);
	}
}

TSet<UEdGraphNode*> DoSelectionStrategy(UEdGraph* Graph, TSet<UEdGraphNode*> Selected)
{
	if (Selected.Num() != 0)
	{
		TSet<UEdGraphNode*> SelectedGraphNodes;
		for (UEdGraphNode* GraphNode : Selected)
		{
			SelectedGraphNodes.Add(GraphNode);
			if (GraphNode->IsA(UEdGraphNode_Comment::StaticClass()))
			{
				AddCommentContentsRecursively(Cast<UEdGraphNode_Comment>(GraphNode), SelectedGraphNodes);
			}
		}
		return SelectedGraphNodes;
	}
	TSet<UEdGraphNode*> SelectedGraphNodes;
	for (UEdGraphNode* Node : Graph->Nodes)
	{
		SelectedGraphNodes.Add(Node);
	}
	return SelectedGraphNodes;
}
} // namespace

void FFormatter::BeginK2Format(
	const TSet<UEdGraphNode*>& Nodes,
	const GraphFormatter::K2::EK2WireRouting WireRouting,
	const GraphFormatter::EFormatLayout Layout
)
{
	CancelPendingFormat();
	if (!CurrentEditor || !CurrentGraph || !CurrentPanel || !FSlateApplication::IsInitialized()) { return; }

	PendingK2Format = MakeUnique<FPendingK2Format>();
	PendingK2Format->Editor = StaticCastSharedRef<SGraphEditor>(CurrentEditor->AsShared());
	PendingK2Format->Graph = CurrentGraph;
	PendingK2Format->WireRouting = WireRouting;
	PendingK2Format->Layout = Layout;
	PendingK2Format->Scope.Reserve(Nodes.Num());
	for (UEdGraphNode* Node : Nodes)
	{
		if (Node && Node->GetGraph() == CurrentGraph) { PendingK2Format->Scope.Add(Node); }
	}
	for (UEdGraphNode* Node : GetSelectedNodes(CurrentEditor))
	{
		PendingK2Format->ExplicitSelection.Add(Node);
	}

	K2GraphChangedHandle = CurrentGraph->AddOnGraphChangedHandler(
		FOnGraphChanged::FDelegate::CreateRaw(this, &FFormatter::HandlePendingGraphChanged)
	);
	K2PostTickHandle = FSlateApplication::Get().OnPostTick().AddRaw(this, &FFormatter::HandleK2PostTick);
}

void FFormatter::HandlePendingGraphChanged(const FEdGraphEditAction&)
{
	if (PendingK2Format) { PendingK2Format->bGraphChanged = true; }
}

struct FFormatter::FReadyK2Format
{
	TSharedPtr<SGraphEditor> Editor;
	UEdGraph* Graph = nullptr;
	GraphFormatter::K2::FGraphGeometrySnapshot Geometry;
	TSet<UEdGraphNode*> Scope;
	GraphFormatter::K2::EK2WireRouting WireRouting = GraphFormatter::K2::EK2WireRouting::Keep;
	GraphFormatter::EFormatLayout Layout = GraphFormatter::EFormatLayout::FollowStyle;
};

namespace
{
[[nodiscard]]
bool IsWorseThanAuthored(const GraphFormatter::K2::FK2FormatResult& Result)
{ return Result.Status == GraphFormatter::K2::EK2FormatStatus::Formatted && Result.ScoresWorseThanAuthored(); }

void LogK2FormatDiagnostics(const GraphFormatter::K2::FK2FormatResult& Result)
{
	const bool bWorseThanAuthored = IsWorseThanAuthored(Result);
	for (const FString& Diagnostic : Result.Diagnostics)
	{
		if (bWorseThanAuthored && Diagnostic.StartsWith(TEXT("Report: ")))
		{
			UE_LOG(LogGraphFormatter, Warning, TEXT("%s"), *Diagnostic);
		}
		else
		{
			UE_LOG(LogGraphFormatter, Log, TEXT("%s"), *Diagnostic);
		}
	}
}

[[nodiscard]]
SNotificationItem::ECompletionState K2ResultCompletionState(const GraphFormatter::K2::FK2FormatResult& Result)
{
	using GraphFormatter::K2::EK2FormatStatus;
	const bool bCleanNoChange = Result.Status == EK2FormatStatus::NoChanges && !Result.bSafetyRejected;
	return Result.Status == EK2FormatStatus::Formatted || bCleanNoChange ? SNotificationItem::CS_Success
																		 : SNotificationItem::CS_Fail;
}

void ReportK2FormatResult(const GraphFormatter::K2::FK2FormatResult& Result)
{
	LogK2FormatDiagnostics(Result);
	if (IsWorseThanAuthored(Result))
	{
		ShowWorseThanAuthoredNotification(Result);
		return;
	}
	if (Result.Message.IsEmpty()) { return; }
	ShowFormatterNotification(FText::FromString(Result.Message), K2ResultCompletionState(Result));
}

void ReportGeometryUnavailable(const GraphFormatter::K2::FGraphGeometrySnapshot& Geometry)
{
	for (const GraphFormatter::K2::FGraphGeometryDiagnostic& Diagnostic : Geometry.Diagnostics)
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("%s"), *Diagnostic.ToString());
	}
	ShowFormatterNotification(
		LOCTEXT("GeometryUnavailable", "Graph Formatter could not obtain reliable node geometry; no nodes were changed."),
		SNotificationItem::CS_Fail
	);
}
} // namespace

void FFormatter::HandleK2PostTick(float)
{
	TOptional<FReadyK2Format> Ready = TakeReadyK2Format();
	if (!Ready.IsSet()) { return; }
	TUniquePtr<GraphFormatter::FGraphFormattingStyle::FScopedRuleOverride> LayoutRules;
	if (const TOptional<FString> Rules = GraphFormatter::LayoutRuleOverride(Ready->Layout))
	{
		LayoutRules = MakeUnique<GraphFormatter::FGraphFormattingStyle::FScopedRuleOverride>(Rules.GetValue());
	}
	const GraphFormatter::K2::FK2FormatResult Result = GraphFormatter::K2::FK2GraphFormatter::Format(
		*Ready->Editor, *Ready->Graph, Ready->Geometry, Ready->Scope, Ready->WireRouting
	);
	ReportK2FormatResult(Result);
}

TOptional<FFormatter::FReadyK2Format> FFormatter::TakeReadyK2Format()
{
	const TSharedPtr<SGraphEditor> Editor = PendingK2Format ? PendingK2Format->Editor.Pin() : nullptr;
	UEdGraph* Graph = PendingK2Format ? PendingK2Format->Graph.Get() : nullptr;
	if (GetPendingFormatState(Editor.Get(), Graph) == EPendingFormatState::Stale)
	{
		CancelPendingFormat();
		return {};
	}
	SGraphPanel* Panel = TakeEditablePanel(*Editor);
	if (!Panel) { return {}; }
	GraphFormatter::K2::FGraphGeometrySnapshot Geometry = GraphFormatter::K2::FGraphGeometrySnapshot::Capture(*Panel);
	if (Geometry.ShouldRetry() && PendingK2Format->RetryCount++ == 0)
	{
		Panel->Update();
		return {};
	}
	if (!Geometry.IsReady())
	{
		CancelPendingFormat();
		ReportGeometryUnavailable(Geometry);
		return {};
	}
	FReadyK2Format Ready{ Editor,
						  Graph,
						  MoveTemp(Geometry),
						  LivePendingScope(*Graph),
						  PendingK2Format->WireRouting,
						  PendingK2Format->Layout };
	CancelPendingFormat();
	return Ready;
}

EPendingFormatState FFormatter::GetPendingFormatState(const SGraphEditor* Editor, const UEdGraph* Graph) const
{
	const bool bCurrent = PendingK2Format && Editor && Graph && !PendingK2Format->bGraphChanged
					   && Editor->GetCurrentGraph() == Graph
					   && GetPendingSelection(*Editor) == EPendingSelection::Unchanged;
	return bCurrent ? EPendingFormatState::Current : EPendingFormatState::Stale;
}

EPendingSelection FFormatter::GetPendingSelection(const SGraphEditor& Editor) const
{
	TSet<TWeakObjectPtr<UEdGraphNode>> CurrentSelection;
	for (UEdGraphNode* Node : GetSelectedNodes(&Editor))
	{
		CurrentSelection.Add(Node);
	}
	const bool bUnchanged = CurrentSelection.Num() == PendingK2Format->ExplicitSelection.Num()
						 && CurrentSelection.Includes(PendingK2Format->ExplicitSelection);
	return bUnchanged ? EPendingSelection::Unchanged : EPendingSelection::Changed;
}

SGraphPanel* FFormatter::TakeEditablePanel(const SGraphEditor& Editor)
{
	SGraphPanel* Panel = Editor.GetGraphPanel();
	if (!Panel)
	{
		CancelPendingFormat();
		return nullptr;
	}
	if (!Panel->IsGraphEditable())
	{
		CancelPendingFormat();
		ReportReadOnlyGraph();
		return nullptr;
	}
	return Panel;
}

TSet<UEdGraphNode*> FFormatter::LivePendingScope(const UEdGraph& Graph) const
{
	TSet<UEdGraphNode*> Scope;
	for (const TWeakObjectPtr<UEdGraphNode>& WeakNode : PendingK2Format->Scope)
	{
		if (UEdGraphNode* Node = WeakNode.Get(); Node && Node->GetGraph() == &Graph) { Scope.Add(Node); }
	}
	return Scope;
}

void FFormatter::CancelPendingFormat()
{
	if (K2PostTickHandle.IsValid() && FSlateApplication::IsInitialized())
	{
		FSlateApplication::Get().OnPostTick().Remove(K2PostTickHandle);
	}
	K2PostTickHandle.Reset();

	if (K2GraphChangedHandle.IsValid() && PendingK2Format)
	{
		if (UEdGraph* Graph = PendingK2Format->Graph.Get())
		{
			Graph->RemoveOnGraphChangedHandler(K2GraphChangedHandle);
		}
	}
	K2GraphChangedHandle.Reset();
	PendingK2Format.Reset();
}

namespace
{
[[nodiscard]]
EFormatterLayoutDirection LayoutDirectionOf(const FFormatter& Formatter)
{ return Formatter.IsVerticalLayout ? EFormatterLayoutDirection::Vertical : EFormatterLayoutDirection::Horizontal; }

[[nodiscard]]
FFormatterLayoutSettings MakeGenericLayoutSettings(const GraphFormatter::FGraphFormattingStyle& Style)
{
	FFormatterLayoutSettings Settings;
	Settings.PositioningAlgorithm = Style.GenericAlgorithm;
	Settings.CommentBorder = Style.GenericCommentPadding;
	Settings.HorizontalSpacing = Style.GenericLayerGap;
	Settings.VerticalSpacing = Style.GenericNodeGap;
	Settings.bEnableBlueprintParameterGroup = Style.bGenericGroupBlueprintInputs;
	Settings.SpacingFactorOfGroup = FVector2D(Style.GenericInputGroupSpacingScale);
	Settings.MaxOrderingIterations = Style.GenericCrossingReductionSweeps;
	return Settings;
}

[[nodiscard]]
bool CompareBehaviorTreeNodes(const FFormatterNode& A, const FFormatterNode& B)
{
	const FVector2D APosition = A.GetPosition();
	const FVector2D BPosition = B.GetPosition();
	if (!FMath::IsNearlyEqual(APosition.X, BPosition.X)) { return APosition.X < BPosition.X; }
	if (!FMath::IsNearlyEqual(APosition.Y, BPosition.Y)) { return APosition.Y < BPosition.Y; }
	return A.Guid < B.Guid;
}

[[nodiscard]]
bool HasLayoutBoundsChanged(const UEdGraphNode& Node, const FBox2D& Rect)
{
	const bool bMoved = Node.NodePosX != FMath::RoundToInt(Rect.Min.X) || Node.NodePosY != FMath::RoundToInt(Rect.Min.Y);
	const bool bResized = Node.IsA(UEdGraphNode_Comment::StaticClass())
					   && !FVector2D(Node.NodeWidth, Node.NodeHeight).Equals(Rect.GetSize(), 0.5);
	return bMoved || bResized;
}

[[nodiscard]]
TArray<TPair<UEdGraphNode*, FBox2D>> ChangedLayoutBounds(const TMap<void*, FBox2D>& BoundMap)
{
	TArray<TPair<UEdGraphNode*, FBox2D>> Changes;
	for (const TPair<void*, FBox2D>& Bound : BoundMap)
	{
		UEdGraphNode* Node = static_cast<UEdGraphNode*>(Bound.Key);
		if (Node && HasLayoutBoundsChanged(*Node, Bound.Value)) { Changes.Emplace(Node, Bound.Value); }
	}
	return Changes;
}

void ApplyLayoutBounds(UEdGraph& Graph, const TConstArrayView<TPair<UEdGraphNode*, FBox2D>> Changes)
{
	Graph.Modify();
	for (const TPair<UEdGraphNode*, FBox2D>& Change : Changes)
	{
		UEdGraphNode* Node = Change.Key;
		const FBox2D& Rect = Change.Value;
		Node->Modify();
		Node->NodePosX = FMath::RoundToInt(Rect.Min.X);
		Node->NodePosY = FMath::RoundToInt(Rect.Min.Y);
		if (UEdGraphNode_Comment* CommentNode = Cast<UEdGraphNode_Comment>(Node))
		{
			CommentNode->SetBounds(FSlateRect(Rect.Min, Rect.Max));
		}
	}
}

void NotifyGraphEdited(UEdGraph& Graph)
{
	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(&Graph))
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
	else
	{
		Graph.MarkPackageDirty();
	}
	Graph.NotifyGraphChanged();
}
} // namespace

void FFormatter::Format(const GraphFormatter::FFormatChoice Choice)
{
	const TOptional<GraphFormatter::FGraphFormattingStyle> Style = PreCommand();
	if (!Style.IsSet()) { return; }
	FormatCurrentGraph(*Style, Choice);
	PostCommand();
}

void FFormatter::FormatCurrentGraph(const GraphFormatter::FGraphFormattingStyle& Style, const GraphFormatter::FFormatChoice Choice)
{
	const TSet<UEdGraphNode*> Nodes = DoSelectionStrategy(CurrentGraph, GetSelectedNodes(CurrentEditor));
	if (GateDisabledFormatting(Style) == EFormatGate::Stop) { return; }
	if (GraphFormatter::K2::FK2GraphFormatter::CanFormat(*CurrentGraph, Nodes))
	{
		BeginK2Format(Nodes, GraphFormatter::ResolveWireRouting(Choice.Wires, Style), Choice.Layout);
		return;
	}
	FormatGenericGraph(Nodes, Style, Choice);
}

void FFormatter::FormatGenericGraph(
	const TSet<UEdGraphNode*>& Nodes, const GraphFormatter::FGraphFormattingStyle& Style, const GraphFormatter::FFormatChoice Choice
)
{
	if (Choice.Layout == GraphFormatter::EFormatLayout::Tidy)
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Tidy needs a Blueprint graph; no nodes were moved."));
		return;
	}
	if (GateInvalidStyle(Style) == EFormatGate::Stop) { return; }
	if (FormatWithGenericLayout(Nodes, MakeGenericLayoutSettings(Style)) == EFormatGate::Stop) { return; }
	if (Choice.Wires == GraphFormatter::EFormatWires::Route)
	{
		UE_LOG(LogGraphFormatter, Warning, TEXT("Wire routing is available only through the semantic K2 formatter."));
	}
}

EFormatGate FFormatter::FormatWithGenericLayout(const TSet<UEdGraphNode*>& Nodes, const FFormatterLayoutSettings& Settings)
{
	const TArray<TPair<UEdGraphNode*, FBox2D>> Changes = ComputeGenericLayout(Nodes, Settings);
	if (Changes.IsEmpty()) { return EFormatGate::Proceed; }
	const FScopedTransaction Transaction(FFormatterCommands::Get().FormatGraph->GetLabel());
	if (GateUndoUnavailable(Transaction) == EFormatGate::Stop) { return EFormatGate::Stop; }
	ApplyLayoutBounds(*CurrentGraph, Changes);
	NotifyGraphEdited(*CurrentGraph);
	return EFormatGate::Proceed;
}

TArray<TPair<UEdGraphNode*, FBox2D>> FFormatter::ComputeGenericLayout(
	const TSet<UEdGraphNode*>& Nodes, const FFormatterLayoutSettings& Settings
) const
{
	const FFormatterGraphConfig Config{ LayoutDirectionOf(*this), EFormatterGraphKind::Ordinary, Settings };
	const TUniquePtr<FFormatterGraph> Graph(UEGraphAdapter::Build(Nodes, Config));
	if (IsBehaviorTree) { Graph->NodeComparer = &CompareBehaviorTreeNodes; }
	Graph->Format();
	return ChangedLayoutBounds(Graph->GetBoundMap());
}

namespace
{
struct FFlowAxis
{
	EFormatterLayoutDirection Direction = EFormatterLayoutDirection::Horizontal;

	[[nodiscard]]
	bool IsVertical() const
	{ return Direction == EFormatterLayoutDirection::Vertical; }

	[[nodiscard]]
	FVector Forward() const
	{ return IsVertical() ? FVector(0, 1, 0) : FVector(1, 0, 0); }

	[[nodiscard]]
	FVector Backward() const
	{ return IsVertical() ? FVector(0, -1, 0) : FVector(-1, 0, 0); }

	[[nodiscard]]
	FVector FarEdge(const FSlateRect& Bound) const
	{ return IsVertical() ? FVector(0, Bound.Bottom, 0) : FVector(Bound.Right, 0, 0); }

	[[nodiscard]]
	FVector NearEdge(const FSlateRect& Bound) const
	{ return IsVertical() ? FVector(0, Bound.Top, 0) : FVector(Bound.Left, 0, 0); }
};

[[nodiscard]]
FVector2D ProjectAlongRay(const FVector2D& Origin, const FVector& Direction, const FVector& Target)
{
	const FRay Ray(FVector(Origin.X, Origin.Y, 0), Direction, true);
	return FVector2D(Ray.PointAt(Ray.GetParameter(Target)));
}

struct FPlaceBlockMove
{
	GraphFormatter::FPlaceBlockSides Sides;
	TSet<UEdGraphNode*> Moved;
};

[[nodiscard]]
TOptional<FPlaceBlockMove> PlanPlaceBlockMove(
	const FFormatter& Formatter, const TSet<UEdGraphNode*>& Selected, const EFormatterPinDirection Side
)
{
	const TOptional<FVector2D> LinkedCenter = UEGraphAdapter::GetNodesConnectCenter(Selected, Side);
	if (!LinkedCenter.IsSet()) { return {}; }
	const TSet<UEdGraphNode*> Linked = UEGraphAdapter::GetNodesConnected(Selected, Side);
	const FVector2D SelectedCenter =
		UEGraphAdapter::GetNodesConnectCenter(Selected, Side, EFormatterConnectCenterSide::SelectedPins).Get(*LinkedCenter);
	const bool bLinkedUpstream = Side == EFormatterPinDirection::In;
	FPlaceBlockMove Move;
	Move.Sides.UpstreamCenter = bLinkedUpstream ? *LinkedCenter : SelectedCenter;
	Move.Sides.UpstreamBound = Formatter.GetNodesBound(bLinkedUpstream ? Linked : Selected);
	Move.Sides.DownstreamCenter = bLinkedUpstream ? SelectedCenter : *LinkedCenter;
	Move.Sides.DownstreamBound = Formatter.GetNodesBound(bLinkedUpstream ? Selected : Linked);
	Move.Moved = bLinkedUpstream ? Selected : Linked;
	return Move;
}

[[nodiscard]]
ENodesMoved PlaceBlockAlong(
	const FFormatter& Formatter,
	const TSet<UEdGraphNode*>& Selected,
	const EFormatterPinDirection Side,
	const FFormatterLayoutSettings& Settings
)
{
	const TOptional<FPlaceBlockMove> Move = PlanPlaceBlockMove(Formatter, Selected, Side);
	if (!Move.IsSet()) { return ENodesMoved::None; }
	const FVector2D Offset = GraphFormatter::ComputePlaceBlockOffset(Move->Sides, LayoutDirectionOf(Formatter), Settings);
	return Formatter.Translate(Move->Moved, Offset);
}
} // namespace

FVector2D GraphFormatter::ComputePlaceBlockOffset(
	const FPlaceBlockSides& Sides, const EFormatterLayoutDirection Direction, const FFormatterLayoutSettings& Settings
)
{
	const FFlowAxis Axis{ Direction };
	const FVector2D To = ProjectAlongRay(Sides.UpstreamCenter, Axis.Forward(), Axis.FarEdge(Sides.UpstreamBound))
					   + Settings.LayerGap(Direction, EFormatterGraphKind::Ordinary);
	const FVector2D From = ProjectAlongRay(Sides.DownstreamCenter, Axis.Backward(), Axis.NearEdge(Sides.DownstreamBound));
	return To - From;
}

void FFormatter::PlaceBlock()
{
	const TOptional<GraphFormatter::FGraphFormattingStyle> Style = PreCommand();
	if (!Style.IsSet()) { return; }
	PlaceSelectedBlock(*Style);
	PostCommand();
}

void FFormatter::PlaceSelectedBlock(const GraphFormatter::FGraphFormattingStyle& Style)
{
	if (GateDisabledFormatting(Style) == EFormatGate::Stop || GateInvalidStyle(Style) == EFormatGate::Stop) { return; }
	const FFormatterLayoutSettings Settings = MakeGenericLayoutSettings(Style);
	const TSet<UEdGraphNode*> Selected = GetSelectedNodes(CurrentEditor);
	FScopedTransaction Transaction(FFormatterCommands::Get().PlaceBlock->GetLabel());
	if (GateUndoUnavailable(Transaction) == EFormatGate::Stop) { return; }
	const ENodesMoved SelectionMoved = PlaceBlockAlong(*this, Selected, EFormatterPinDirection::In, Settings);
	const ENodesMoved ConsumersMoved = PlaceBlockAlong(*this, Selected, EFormatterPinDirection::Out, Settings);
	if (SelectionMoved == ENodesMoved::None && ConsumersMoved == ENodesMoved::None)
	{
		Transaction.Cancel();
		return;
	}
	NotifyGraphEdited(*CurrentGraph);
}

FFormatter& FFormatter::Instance()
{
	static FFormatter Context;
	return Context;
}

FFormatter::FFormatter()
{
	if (FModuleManager::Get().GetModule(FName("AutoSizeComments"))) { IsAutoSizeComment = true; }
}

FFormatter::~FFormatter() { CancelPendingFormat(); }

#undef LOCTEXT_NAMESPACE
