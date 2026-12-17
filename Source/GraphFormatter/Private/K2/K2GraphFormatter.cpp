// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2GraphFormatter.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Algo/NoneOf.h"
#include "Algo/Sort.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "FormatterSettings.h"
#include "GraphEditor.h"
#include "GraphFormatterChoices.h"
#include "GraphFormattingStyle.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2CommentFrames.h"
#include "K2/K2ExecutionSpine.h"
#include "K2/K2FormatRun.h"
#include "K2/K2Geometry.h"
#include "K2/K2InputWire.h"
#include "K2/K2LayoutCore.h"
#include "K2/K2PackageDirtyState.h"
#include "K2/K2ReadabilityScore.h"
#include "K2/K2RerouteCleanup.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_Knot.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "SNodePanel.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "Templates/ValueOrError.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "GraphFormatterK2"

namespace GraphFormatter::K2
{
EExecutionRootKind ClassifyExecutionRoot(const UEdGraphNode& Node)
{
	bool bHasExecutionOutput = false;
	bool bHasLinkedExecutionInput = false;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
		bHasExecutionOutput |= Pin->Direction == EGPD_Output;
		bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
	}
	return bHasExecutionOutput && !bHasLinkedExecutionInput ? EExecutionRootKind::Root : EExecutionRootKind::NotRoot;
}

TArray<const UEdGraphNode_Comment*> CommentsInStableOrder(const UEdGraph& Graph)
{
	TArray<const UEdGraphNode_Comment*> Comments;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get())) { Comments.Add(Comment); }
	}
	Comments.Sort([&Graph](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
				  { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
	return Comments;
}

bool FK2GraphFormatter::CanFormat(const UEdGraph& Graph, const TSet<UEdGraphNode*>& Scope)
{
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return false; }

	int32 RealNodeCount = 0;
	for (UEdGraphNode* Node : Scope)
	{
		if (Node == nullptr || Node->GetGraph() != &Graph) { return false; }
		if (Node->IsA<UEdGraphNode_Comment>()) { continue; }
		if (!Node->IsA<UK2Node>()) { return false; }
		++RealNodeCount;
	}

	return RealNodeCount > 0;
}

namespace
{
constexpr double WorseThanAuthoredTolerance = 0.01;

FK2FormatResult AddWorseThanAuthoredReport(FK2FormatResult Result)
{
	if (Result.Status == EK2FormatStatus::Formatted && Result.ScoresWorseThanAuthored())
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Report: the formatted layout scores worse than the authored graph (readability penalty %.2f, was %.2f)."),
				Result.FormattedReadabilityPenalty.GetValue(),
				Result.AuthoredReadabilityPenalty.GetValue()
			)
		);
	}
	return Result;
}
} // namespace

FK2FormatResult FK2GraphFormatter::Format(
	SGraphEditor& GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const EK2WireRouting WireRouting
)
{
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(Graph);
	return AddWorseThanAuthoredReport(FormatWithRerouteCleanup(&GraphEditor, Graph, Geometry, Scope, WireRouting, Style));
}

FK2FormatResult FK2GraphFormatter::Format(
	UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const TSet<UEdGraphNode*>& Scope, const EK2WireRouting WireRouting
)
{
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(Graph);
	return AddWorseThanAuthoredReport(FormatWithRerouteCleanup(nullptr, Graph, Geometry, Scope, WireRouting, Style));
}

bool FK2FormatResult::ScoresWorseThanAuthored() const
{
	if (!AuthoredReadabilityPenalty.IsSet() || !FormattedReadabilityPenalty.IsSet()) { return false; }
	double Reference = AuthoredReadabilityPenalty.GetValue();
	if (StartWiresUnderNodes.IsSet() && WiresUnderNodesBeforeCleanup.IsSet())
	{
		const int32 AddedByCleanup = StartWiresUnderNodes.GetValue() - WiresUnderNodesBeforeCleanup.GetValue();
		Reference = FMath::Min(Reference, Reference - AddedByCleanup * ReadabilityWeights::WireThroughNode);
	}
	return FormattedReadabilityPenalty.GetValue() > Reference + WorseThanAuthoredTolerance;
}

namespace
{
using FScopeFormatter = TFunctionRef<FK2FormatResult(const TSet<UEdGraphNode*>&, EK2TransactionOwner)>;

constexpr const TCHAR* NestedTransactionReason =
	TEXT("removing them needs this format's own undo step, and it runs inside another transaction.");

[[nodiscard]]
bool StyleAllowsRerouteCleanup(const FGraphFormattingStyle& Style)
{
	return Style.bIsValid && !Style.bDisableFormat && Style.bReplaceAuthoredReroutes
		&& Style.LayoutMode == EGraphFormatterK2LayoutMode::FullReflow;
}

[[nodiscard]]
FK2FormatResult KeepAuthorKnots(FK2FormatResult Result, const int32 KnotCount, const FString& Reason)
{
	Result.Diagnostics.Add(FString::Printf(TEXT("Kept %d author reroute node(s): %s"), KnotCount, *Reason));
	return Result;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> GraphNodePositions(const UEdGraph& Graph)
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node != nullptr) { Positions.Add(Node.Get(), FVector2D(Node->NodePosX, Node->NodePosY)); }
	}
	return Positions;
}

[[nodiscard]]
bool IsAcceptedCleanFormat(const FK2FormatResult& Result)
{
	return Result.Status == EK2FormatStatus::Formatted || Result.WasModified()
		|| (Result.Status == EK2FormatStatus::NoChanges && !Result.bSafetyRejected);
}

[[nodiscard]]
FK2FormatResult WithCleanupWireScore(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes)
{
	if (!AuthoredWireNodes.bMeasurementIncomplete && !AuthoredWireNodes.bWorkBudgetExhausted)
	{
		Result.WiresUnderNodesBeforeCleanup = AuthoredWireNodes.WiresThroughNodes.Num();
	}
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Score: drawn wires under nodes before the reroute cleanup %d%s."),
			AuthoredWireNodes.WiresThroughNodes.Num(),
			Result.WiresUnderNodesBeforeCleanup.IsSet() ? TEXT("") : TEXT(" (incomplete)")
		)
	);
	return Result;
}

class FKnotSelection
{
public:
	FKnotSelection(SGraphEditor* InGraphEditor, const TConstArrayView<UK2Node_Knot*> Knots)
		: GraphEditor(InGraphEditor)
	{
		if (GraphEditor == nullptr) { return; }
		for (UK2Node_Knot* Knot : Knots)
		{
			if (GraphEditor->GetSelectedNodes().Contains(Knot)) { SelectedKnots.Add(Knot); }
		}
	}

	void Deselect() const
	{
		if (GraphEditor == nullptr) { return; }
		for (UEdGraphNode* Knot : SelectedKnots)
		{
			GraphEditor->SetNodeSelection(Knot, false);
		}
	}

	void Reselect() const
	{
		if (GraphEditor == nullptr) { return; }
		for (UEdGraphNode* Knot : SelectedKnots)
		{
			GraphEditor->SetNodeSelection(Knot, true);
		}
	}

private:
	SGraphEditor* GraphEditor;
	TArray<UEdGraphNode*> SelectedKnots;
};

class FRerouteCleanupFormat
{
public:
	FRerouteCleanupFormat(
		SGraphEditor* InGraphEditor,
		UEdGraph& InGraph,
		const TSet<UEdGraphNode*>& InScope,
		FK2RerouteCleanup& InCleanup,
		const FScopeFormatter InFormatScope
	)
		: Graph(InGraph)
		, Scope(InScope)
		, Cleanup(InCleanup)
		, FormatScope(InFormatScope)
		, KnotCount(InCleanup.GetKnots().Num())
		, Selection(InGraphEditor, InCleanup.GetKnots())
		, PackageState(InGraph)
	{
	}

	[[nodiscard]]
	FK2FormatResult Run(const FPhysicalWireNodeMetrics& AuthoredWireNodes);

private:
	[[nodiscard]]
	FK2FormatResult FormatWithoutKnots() const;
	[[nodiscard]]
	FK2FormatResult RollBack(FK2FormatResult Result);
	[[nodiscard]]
	FK2FormatResult RetryWithKnots(const FString& RejectedMessage);
	[[nodiscard]]
	FK2FormatResult Accept(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes) const;
	[[nodiscard]]
	FK2FormatResult MarkKnotOnlyChange(FK2FormatResult Result) const;

	UEdGraph& Graph;
	const TSet<UEdGraphNode*>& Scope;
	FK2RerouteCleanup& Cleanup;
	FScopeFormatter FormatScope;
	int32 KnotCount;
	FKnotSelection Selection;
	FPackageDirtyState PackageState;
	TOptional<FScopedTransaction> Transaction;
	FGuid TransactionId;
};

FK2FormatResult FRerouteCleanupFormat::Run(const FPhysicalWireNodeMetrics& AuthoredWireNodes)
{
	Transaction.Emplace(LOCTEXT("FormatAndRouteK2GraphTransaction", "Format and Route Blueprint Graph"));
	if (!Transaction->IsOutstanding())
	{
		return KeepAuthorKnots(FormatScope(Scope, EK2TransactionOwner::Format), KnotCount, UndoUnavailableMessage);
	}
	TransactionId = GetTopTransactionId();
	if (TValueOrError<void, FString> Applied = Cleanup.Apply(Graph); Applied.HasError())
	{
		Transaction->Cancel();
		PackageState.RestoreAfterFailure();
		return KeepAuthorKnots(FormatScope(Scope, EK2TransactionOwner::Format), KnotCount, Applied.GetError() + TEXT("."));
	}
	Selection.Deselect();
	FK2FormatResult Result = FormatWithoutKnots();
	if (Result.bCallerMustRollBack) { return RollBack(MoveTemp(Result)); }
	if (!IsAcceptedCleanFormat(Result)) { return RetryWithKnots(Result.Message); }
	return Accept(MoveTemp(Result), AuthoredWireNodes);
}

FK2FormatResult FRerouteCleanupFormat::FormatWithoutKnots() const
{
	TSet<UEdGraphNode*> CleanScope = Scope;
	for (UK2Node_Knot* Knot : Cleanup.GetKnots())
	{
		CleanScope.Remove(Knot);
	}
	return FormatScope(CleanScope, EK2TransactionOwner::Caller);
}

FK2FormatResult FRerouteCleanupFormat::RollBack(FK2FormatResult Result)
{
	const EOwnUndo Undo = UndoOwnTransaction(Transaction, TransactionId);
	Graph.NotifyGraphChanged();
	Result.bCallerMustRollBack = false;
	if (Undo == EOwnUndo::Failed)
	{
		Graph.MarkPackageDirty();
		Result.RemovedKnotCount = KnotCount;
		Result.Message += TEXT(" Automatic rollback failed. Use Undo now.");
		return Result;
	}
	PackageState.RestoreAfterFailure();
	Selection.Reselect();
	Result.Message += TEXT(" The whole format, including the removed reroute nodes, was rolled back.");
	return Result;
}

FK2FormatResult FRerouteCleanupFormat::RetryWithKnots(const FString& RejectedMessage)
{
	Cleanup.Restore(Graph);
	Transaction->Cancel();
	PackageState.RestoreAfterFailure();
	Graph.NotifyGraphChanged();
	Selection.Reselect();
	FK2FormatResult Retry = FormatScope(Scope, EK2TransactionOwner::Format);
	Retry.Diagnostics.Insert(
		FString::Printf(
			TEXT("Kept %d author reroute node(s): the format without them ended with '%s'."), KnotCount, *RejectedMessage
		),
		0
	);
	return Retry;
}

FK2FormatResult FRerouteCleanupFormat::Accept(FK2FormatResult Result, const FPhysicalWireNodeMetrics& AuthoredWireNodes) const
{
	Cleanup.Commit();
	Result.RemovedKnotCount = KnotCount;
	FK2FormatResult Scored = WithCleanupWireScore(MoveTemp(Result), AuthoredWireNodes);
	if (Scored.Status == EK2FormatStatus::NoChanges) { return MarkKnotOnlyChange(MoveTemp(Scored)); }
	Scored.Message += FString::Printf(TEXT(" Removed %d author reroute node(s)."), KnotCount);
	return Scored;
}

FK2FormatResult FRerouteCleanupFormat::MarkKnotOnlyChange(FK2FormatResult Result) const
{
	Result.Status = EK2FormatStatus::Formatted;
	Result.Message = FString::Printf(TEXT("Removed %d author reroute node(s); no node had to move."), KnotCount);
	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(&Graph))
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
	else
	{
		Graph.MarkPackageDirty();
	}
	Graph.NotifyGraphChanged();
	return Result;
}
} // namespace

FK2FormatResult FK2GraphFormatter::FormatWithRerouteCleanup(
	SGraphEditor* GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const EK2WireRouting WireRouting,
	const FGraphFormattingStyle& Style
)
{
	const FAbsorbedCommentMembers NoAbsorbedMembers;
	const auto FormatScope = [&](const TSet<UEdGraphNode*>& FormatNodes, const EK2TransactionOwner Owner)
	{
		return FormatInternal(
			{ GraphEditor, &Graph, &Geometry, &FormatNodes, WireRouting, &NoAbsorbedMembers, 0, nullptr, &Style, Owner }
		);
	};
	const bool bCleanupPossible = WireRouting == EK2WireRouting::Route && Geometry.IsReady() && CanFormat(Graph, Scope)
							   && StyleAllowsRerouteCleanup(Style);
	if (!bCleanupPossible) { return FormatScope(Scope, EK2TransactionOwner::Format); }
	FK2RerouteCleanup Cleanup;
	Cleanup.Find(Graph, Scope);
	if (Cleanup.IsEmpty()) { return FormatScope(Scope, EK2TransactionOwner::Format); }
	if (GEditor == nullptr || GEditor->IsTransactionActive())
	{
		return KeepAuthorKnots(
			FormatScope(Scope, EK2TransactionOwner::Format), Cleanup.GetKnots().Num(), NestedTransactionReason
		);
	}
	FRerouteCleanupFormat CleanupFormat(GraphEditor, Graph, Scope, Cleanup, FormatScope);
	// WHY: this runs before any format run, where checks always used the spline shape; kept so the cleanup score is unchanged.
	const FPhysicalWireNodeMetrics AuthoredWireNodes = MeasurePhysicalWireNodeIntersections(
		Graph, Geometry, GraphNodePositions(Graph), EWireCheckShape::Spline, Style.WorkBudgetPerPass
	);
	return CleanupFormat.Run(AuthoredWireNodes);
}

FK2FormatResult FK2GraphFormatter::FormatInternal(const FFormatRequest& Request)
{
	FFormatRun Run(Request);
	return Run.Execute();
}
} // namespace GraphFormatter::K2

#undef LOCTEXT_NAMESPACE
