// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

#define LOCTEXT_NAMESPACE "GraphFormatterK2"

namespace GraphFormatter::K2
{
FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BeginTransaction()
{
	const FText TransactionDescription =
		RoutesWires() ? LOCTEXT("FormatAndRouteK2GraphTransaction", "Format and Route Blueprint Graph")
					  : LOCTEXT("FormatK2GraphTransaction", "Format Blueprint Graph");
	GraphPackage = Graph.GetOutermost();
	bPackageWasDirty = GraphPackage != nullptr && GraphPackage->IsDirty();
	bCallerOwnsTransaction = TransactionOwner == EK2TransactionOwner::Caller;
	bOwnsOutermostTransaction = bCallerOwnsTransaction || (GEditor != nullptr && !GEditor->IsTransactionActive());
	if (RoutesWires() && !bOwnsOutermostTransaction)
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"Format with wire routing was refused because it was called inside another transaction, where a "
			"routing failure could not be rolled back on its own. Nothing was changed."
		);
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	Transaction.Emplace(TransactionDescription);
	if (!Transaction->IsOutstanding())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = UndoUnavailableMessage;
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	TransactionId = bCallerOwnsTransaction ? FGuid() : GetTopTransactionId();
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyNodeAndCommentMoves()
{
	Graph.Modify(false);
	for (const FNodePositionChange& Change : NodeChanges)
	{
		Change.Node->Modify();
		Change.Node->NodePosX = FMath::RoundToInt(Change.Position.X);
		Change.Node->NodePosY = FMath::RoundToInt(Change.Position.Y);
	}
	for (const FCommentBoundsChange& Change : CommentChanges)
	{
		Change.Comment->Modify();
		Change.Comment->SetBounds(FSlateRect(
			static_cast<float>(Change.Bounds.Min.X),
			static_cast<float>(Change.Bounds.Min.Y),
			static_cast<float>(Change.Bounds.Max.X),
			static_cast<float>(Change.Bounds.Max.Y)
		));
	}
	return EStep::Continue;
}

namespace
{
void CopyCommentAppearance(const UEdGraphNode_Comment& Source, UEdGraphNode_Comment& Piece)
{
	Piece.NodeComment = Source.NodeComment;
	Piece.CommentColor = Source.CommentColor;
	Piece.FontSize = Source.FontSize;
	Piece.bCommentBubbleVisible_InDetailsPanel = Source.bCommentBubbleVisible_InDetailsPanel;
	Piece.bColorCommentBubble = Source.bColorCommentBubble;
	Piece.bCommentBubbleVisible = Source.bCommentBubbleVisible;
	Piece.bCommentBubblePinned = Source.bCommentBubblePinned;
	Piece.MoveMode = Source.MoveMode;
	Piece.CommentDepth = Source.CommentDepth;
}

[[nodiscard]]
FSlateRect SlateRectOf(const FBox2D& Bounds)
{
	return FSlateRect(
		static_cast<float>(Bounds.Min.X),
		static_cast<float>(Bounds.Min.Y),
		static_cast<float>(Bounds.Max.X),
		static_cast<float>(Bounds.Max.Y)
	);
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyCommentSplits()
{
	TSet<UEdGraphNode_Comment*> RewrittenSources;
	for (UEdGraphNode_Comment* const Source : MembershipRewrites)
	{
		if (RewrittenSources.Contains(Source)) { continue; }
		RewrittenSources.Add(Source);
		Source->Modify();
		ResetToRecordedMembers(*Source);
	}
	for (const FCommentSplit& Split : CommentSplits)
	{
		if (!RewrittenSources.Contains(Split.Source))
		{
			RewrittenSources.Add(Split.Source);
			ResetToRecordedMembers(*Split.Source);
		}
		CreateCommentPiece(Split);
	}
	Result.CreatedCommentCount = CommentSplits.Num();
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::ResetToRecordedMembers(UEdGraphNode_Comment& Comment)
{
	Comment.ClearNodesUnderComment();
	for (UEdGraphNode* Member : CommentRecords[CommentRecordIndices.FindChecked(&Comment)].Members)
	{
		Comment.AddNodeUnderComment(Member);
	}
}

void FK2GraphFormatter::FFormatRun::CreateCommentPiece(const FCommentSplit& Split)
{
	UEdGraphNode_Comment& Piece = NewCommentNode(Split.Name);
	CopyCommentAppearance(*Split.Source, Piece);
	Piece.SetBounds(SlateRectOf(Split.Bounds));
	for (UEdGraphNode* Member : Split.Members)
	{
		Piece.AddNodeUnderComment(Member);
	}
	RecordSplitOrigin(Piece, *Split.Source);
}

UEdGraphNode_Comment& FK2GraphFormatter::FFormatRun::NewCommentNode(const FName Name)
{
	EObjectFlags ObjectFlags = RF_Transactional;
	if (Graph.HasAnyFlags(RF_Transient)) { ObjectFlags |= RF_Transient; }
	UEdGraphNode_Comment* Piece = NewObject<UEdGraphNode_Comment>(&Graph, Name, ObjectFlags);
	Graph.Nodes.Add(Piece);
	Piece->CreateNewGuid();
	Piece->PostPlacedNewNode();
	Piece->AllocateDefaultPins();
	return *Piece;
}

void FK2GraphFormatter::FFormatRun::RecordSplitOrigin(const UEdGraphNode_Comment& Piece, const UEdGraphNode_Comment& Source)
{
	if (GraphPackage == nullptr) { return; }
	FMetaData& MetaData = GraphPackage->GetMetaData();
	MetaData.SetValue(&Piece, CommentSplitOfMetadataKey, *Source.NodeGuid.ToString(EGuidFormats::Digits));
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyReroutes()
{
	if (RoutesWires())
	{
		const TSet<const UEdGraphNode*> KnotsBeforeApply = KnotsInGraph(Graph);
		RerouteResult = FK2RerouteRouter::ApplyPlan(Graph, ReroutePlan);
		if (RerouteResult.RoutedWires < ReroutePlan.Routes.Num()) { DetachSkippedRoutes(KnotsBeforeApply); }
		Result.RoutedWireCount = RerouteResult.RoutedWires;
		Result.CreatedKnotCount = RerouteResult.CreatedKnots;
		Result.SkippedRerouteWireCount = SafetySkippedRerouteWireCount + RerouteResult.SkippedWires;
		Result.Diagnostics.Append(RerouteResult.Diagnostics);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::DetachSkippedRoutes(const TSet<const UEdGraphNode*>& KnotsBeforeApply)
{
	for (const FPlannedReroute& PlannedRoute : ReroutePlan.Routes)
	{
		if (RouteInstallOf(PlannedRoute, KnotsBeforeApply) == ERouteInstall::Installed) { continue; }
		FAdapterEdgeRecord* ReadabilityEdge =
			ReadabilityEdgeRecords.FindByPredicate([&PlannedRoute](const FAdapterEdgeRecord& Edge)
												   { return Edge.Key == PlannedRoute.Edge.StableKey; });
		if (ReadabilityEdge != nullptr) { ReadabilityEdge->PlannedRouteWaypoints.Reset(); }
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RollBackFailedReroutes()
{
	if (RerouteResult.HasFatalError() && bOwnsOutermostTransaction && Transaction->IsOutstanding())
	{
		Transaction.Reset();
		if (bCallerOwnsTransaction)
		{
			Result.bCallerMustRollBack = true;
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.RoutedWireCount = 0;
			Result.CreatedKnotCount = 0;
			Result.CreatedCommentCount = 0;
			Result.Message = TEXT("A reroute boundary failed and its original direct link could not be restored.");
			return EStep::Finished;
		}
		const EOwnUndo Undo = UndoOwnTransaction(Transaction, TransactionId);
		const bool bRolledBack = Undo != EOwnUndo::Failed;
		Graph.NotifyGraphChanged();
		Result.Status = EK2FormatStatus::LayoutFailed;
		if (bRolledBack)
		{
			if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
			if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
			Result.RoutedWireCount = 0;
			Result.CreatedKnotCount = 0;
			Result.CreatedCommentCount = 0;
		}
		else
		{
			Graph.MarkPackageDirty();
			Result.MovedNodeCount = NodeChanges.Num();
			Result.ResizedCommentCount = CommentChanges.Num();
		}
		Result.Message =
			Undo == EOwnUndo::NothingRecorded
				? TEXT("A reroute boundary failed; the format had recorded no change, so the Undo history was left as it was.")
			: bRolledBack
				? TEXT("A reroute boundary failed and its original direct link could not be restored; the whole format was rolled back.")
				: TEXT(
					  "A reroute boundary failed and its original direct link could not be restored, and automatic "
					  "rollback failed. "
					  "Use Undo now."
				  );
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ScoreAppliedLayout()
{
	const int32 PlannedRoutes = ReroutePlan.Routes.Num();
	if (!RoutesWires() || !ReadabilityContext.IsSet() || RerouteResult.RoutedWires >= PlannedRoutes)
	{
		return EStep::Continue;
	}
	const FReadabilityMetrics Applied =
		EvaluateReadabilityCandidate((*ReadabilityContext), CandidateReadabilityPositions, EWirePaths::Planned).Metrics;
	Result.FormattedReadabilityPenalty = ComputeReadabilityPenalty(MakeReadabilityScoreTerms(Applied), LayoutCellSize);
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Score: %d of %d planned reroutes were installed; readability penalty planned %.2f, applied %.2f."),
			RerouteResult.RoutedWires,
			PlannedRoutes,
			Result.PlannedReadabilityPenalty.Get(0.0),
			Result.FormattedReadabilityPenalty.GetValue()
		)
	);
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FinishWhenUnmodified()
{
	Result.MovedNodeCount = NodeChanges.Num();
	Result.ResizedCommentCount = CommentChanges.Num();
	if (!Result.WasModified() && !RerouteResult.HasFatalError())
	{
		if (bCallerOwnsTransaction) { Transaction.Reset(); }
		else
		{
			Transaction->Cancel();
		}
		if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
		Result.Status = EK2FormatStatus::NoChanges;
		Result.bSafetyRejected = bPrimaryLayoutRejected;
		if (bPrimaryLayoutRejected)
		{
			Result.Message = TEXT("No safe formatting improvement was available; the authored graph was unchanged.");
		}
		else
		{
			Result.Message = RoutesWires() ? TEXT("The graph is already formatted and no wires required safe rerouting.")
										   : TEXT("The graph is already formatted.");
		}
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ClearCommentMetadata()
{
	for (const FCommentRecord& Record : CommentRecords)
	{
		UPackage* const CommentPackage = Record.Comment->GetOutermost();
		if (CommentPackage == nullptr) { continue; }
		FMetaData& MetaData = CommentPackage->GetMetaData();
		if (MetaData.HasValue(Record.Comment, CommentNonMembersMetadataKey))
		{
			MetaData.RemoveValue(Record.Comment, CommentNonMembersMetadataKey);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::MarkGraphModified()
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
	if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportOutcome()
{
	if (RerouteResult.HasFatalError())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"A reroute boundary failed and its original direct link could not be restored, and no transaction "
			"was recorded to roll back. Check the graph and use Undo if available."
		);
		return EStep::Finished;
	}
	Result.Status = EK2FormatStatus::Formatted;
	Result.Message = FString::Printf(
		TEXT("Formatted %d node(s), resized %d comment(s), and created %d reroute node(s)."),
		Result.MovedNodeCount,
		Result.ResizedCommentCount,
		Result.CreatedKnotCount
	);
	return EStep::Finished;
}

bool FK2GraphFormatter::FFormatRun::IsCommentMember(const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate) const
{
	if (const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(&Comment))
	{
		if (Absorbed->Contains(&Candidate)) { return true; }
	}
	return IsOriginalCommentMember(Graph, Geometry, Comment, Candidate);
}

const FAdapterPinRecord* FK2GraphFormatter::FFormatRun::EnsurePinRecord(UEdGraphPin& RequiredPin)
{
	if (const FAdapterPinRecord* Existing = PinRecords.Find(&RequiredPin)) { return Existing; }
	UEdGraphNode* Node = RequiredPin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return nullptr; }

	const FVector2D NodeSize = ResolveNodeSize(*Node, Geometry);
	int32 InputOrdinal = 0;
	int32 OutputOrdinal = 0;
	int32 ExecutionInputOrdinal = 0;
	int32 ExecutionOutputOrdinal = 0;
	for (int32 PinOrdinal = 0; PinOrdinal < Node->Pins.Num(); ++PinOrdinal)
	{
		UEdGraphPin* Pin = Node->Pins[PinOrdinal];
		if (Pin == nullptr || (Pin->Direction != EGPD_Input && Pin->Direction != EGPD_Output)) { continue; }
		const bool bInput = Pin->Direction == EGPD_Input;
		const bool bExecution = IsExecutionPin(*Pin);
		const int32 DirectionOrdinal = bInput ? InputOrdinal++ : OutputOrdinal++;
		int32 KindOrdinal = DirectionOrdinal;
		if (bExecution) { KindOrdinal = bInput ? ExecutionInputOrdinal++ : ExecutionOutputOrdinal++; }
		if (Pin != &RequiredPin) { continue; }

		FAdapterPinRecord Record;
		Record.Key = MakeStablePinKey(*Pin, PinOrdinal);
		Record.Offset = ResolvePinOffset(*Pin, Geometry, NodeSize, DirectionOrdinal);
		Record.SemanticOrder = DirectionOrdinal;
		Record.KindOrder = KindOrdinal;
		Record.bExecution = bExecution;
		Record.bPreferredExecutionPort = IsSpineExecutionPin(*Pin);
		PinRecords.Add(Pin, MoveTemp(Record));
		return PinRecords.Find(Pin);
	}
	return nullptr;
}

FSliceBoxes FK2GraphFormatter::FFormatRun::BuildSliceBoxes() const
{
	FSliceBoxes Boxes;
	if (SliceKeys.IsEmpty()) { return Boxes; }
	Boxes.Keys = SliceKeys;
	for (const TPair<const UEdGraphNode*, TArray<int32>>& Entry : SliceKeys)
	{
		UEdGraphNode* Node = const_cast<UEdGraphNode*>(Entry.Key);
		const FVector2D* Position = FinalNodePositions.Find(Node);
		const FVector2D* Size = PlannedNodeSizes.Find(Node);
		if (Position == nullptr || Size == nullptr) { continue; }
		const FBox2D NodeBox = MakeNodeBox(*Position, *Size);
		for (int32 Depth = 1; Depth <= Entry.Value.Num(); ++Depth)
		{
			const TConstArrayView<int32> Prefix = MakeArrayView(Entry.Value).Slice(0, Depth);
			FSliceBox* Slice =
				Boxes.Slices.FindByPredicate([Prefix](const FSliceBox& Box)
											 { return Box.Key.Num() == Prefix.Num() && IsSlicePrefix(Box.Key, Prefix); });
			if (Slice == nullptr)
			{
				Slice = &Boxes.Slices.AddDefaulted_GetRef();
				Slice->Key = TArray<int32>(Prefix);
			}
			Slice->Box += NodeBox;
		}
	}
	return Boxes;
}

namespace
{
[[nodiscard]]
TSet<FString> CommentGuidsOf(const TConstArrayView<const UEdGraphNode_Comment*> Comments)
{
	TSet<FString> Guids;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		Guids.Add(Comment->NodeGuid.ToString(EGuidFormats::Digits));
	}
	return Guids;
}

[[nodiscard]]
FKnotNetBand& FindOrAddBand(TArray<FKnotNetBand>& Bands, TMap<FString, int32>& BandIndices, const FString& Key)
{
	if (const int32* Existing = BandIndices.Find(Key)) { return Bands[*Existing]; }
	const int32 Index = Bands.AddDefaulted();
	BandIndices.Add(Key, Index);
	Bands[Index].Top = TNumericLimits<double>::Max();
	Bands[Index].Bottom = TNumericLimits<double>::Lowest();
	return Bands[Index];
}

void ExtendBandReach(FKnotNetBand& Band, const double SliceGap)
{
	const double Reach = SliceGap + RerouteKnotHeight * 0.5 - 1.0;
	Band.Top -= Reach;
	Band.Bottom += Reach;
}

void MergeBandMemberBoxes(FKnotNetBand& Band, const double SliceGap)
{
	Band.MemberBoxes.Sort([](const FBox2D& Left, const FBox2D& Right) { return Left.Min.Y < Right.Min.Y; });
	for (const FBox2D& Member : Band.MemberBoxes)
	{
		if (Band.Boxes.IsEmpty() || Member.Min.Y - Band.Boxes.Last().Max.Y >= SliceGap) { Band.Boxes.Add(Member); }
		else
		{
			Band.Boxes.Last() += Member;
		}
	}
}

void PadBandBoxes(FKnotNetBand& Band, const double Padding)
{
	for (FBox2D& Slice : Band.Boxes)
	{
		Slice = Slice.ExpandBy(Padding);
	}
}
} // namespace

TArray<FKnotNetBand> FK2GraphFormatter::FFormatRun::BuildCommentBands() const
{
	if (!Style.bAuthoredRerouteStaysInComment) { return TArray<FKnotNetBand>(); }
	TArray<FKnotNetBand> Bands = GatherCommentBandMembers();
	Bands.RemoveAll([](const FKnotNetBand& Band) { return Band.Members.IsEmpty(); });
	const double SliceGap = 2.0 * LayoutCellSize;
	for (FKnotNetBand& Band : Bands)
	{
		ExtendBandReach(Band, SliceGap);
		MergeBandMemberBoxes(Band, SliceGap);
		PadBandBoxes(Band, static_cast<double>(Settings.K2CommentPadding));
	}
	return Bands;
}

TArray<FKnotNetBand> FK2GraphFormatter::FFormatRun::GatherCommentBandMembers() const
{
	const TArray<const UEdGraphNode_Comment*> Comments = CommentsInStableOrder(Graph);
	const TSet<FString> Guids = CommentGuidsOf(Comments);
	TArray<FKnotNetBand> Bands;
	TMap<FString, int32> BandIndices;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		AddCommentBandMembers(*Comment, FindOrAddBand(Bands, BandIndices, ResolveCommentGroupKey(*Comment, Guids)));
	}
	return Bands;
}

bool FK2GraphFormatter::FFormatRun::IsCommentBandMember(
	const UEdGraphNode_Comment& Comment, const UEdGraphNode* Node, const FVector2D* Size
) const
{
	return Node != nullptr && Size != nullptr && !Node->IsA<UK2Node_Knot>() && !Node->IsA<UEdGraphNode_Comment>()
		&& IsCommentMember(Comment, *Node);
}

void FK2GraphFormatter::FFormatRun::AddCommentBandMembers(const UEdGraphNode_Comment& Comment, FKnotNetBand& Band) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		const FVector2D* Size = PlannedNodeSizes.Find(Planned.Key);
		if (!IsCommentBandMember(Comment, Planned.Key, Size)) { continue; }
		Band.Members.Add(Planned.Key);
		Band.Top = FMath::Min(Band.Top, Planned.Value.Y);
		Band.Bottom = FMath::Max(Band.Bottom, Planned.Value.Y + Size->Y);
		Band.MemberBoxes.Add(MakeNodeBox(Planned.Value, *Size));
	}
}

void FK2GraphFormatter::FFormatRun::BuildRerouteInputs()
{
	RerouteEdges.Reset();
	RerouteObstacles.Reset();
	RerouteEdges.Reserve(ReadabilityEdgeRecords.Num() + ValidatedGeneratedRoutes.Num());
	const FSliceBoxes RouteSlices = AvoidsOtherBranchPaths()
									  ? MakeSliceBoxesAt(RouteSliceKeys, CandidateReadabilityPositions, PlannedNodeSizes)
									  : FSliceBoxes();
	TSet<FString> AddedRerouteKeys;
	for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
	{
		if (!HasPlannedAnchor(*Edge.OutputPin) || !HasPlannedAnchor(*Edge.InputPin)) { continue; }
		AddPlannedRerouteEdge(Edge, RouteSlices);
		AddedRerouteKeys.Add(Edge.Key);
	}
	AddGeneratedRouteReservations(AddedRerouteKeys);
	AddRerouteObstacles();
}

bool FK2GraphFormatter::FFormatRun::AvoidsOtherBranchPaths() const
{ return RouteSliceLanes != ERoutesAvoidOtherBranchPaths::Off; }

bool FK2GraphFormatter::FFormatRun::HasPlannedAnchor(const UEdGraphPin& Pin) const
{ return CandidateReadabilityPositions.Contains(Pin.GetOwningNodeUnchecked()) && PinRecords.Contains(&Pin); }

FVector2D FK2GraphFormatter::FFormatRun::PlannedAnchorOf(const UEdGraphPin& Pin) const
{
	return CandidateReadabilityPositions.FindChecked(Pin.GetOwningNodeUnchecked()) + PinRecords.FindChecked(&Pin).Offset;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::PlannedComponentOf(UEdGraphNode* Node) const
{
	const int32* PlannedIndex = PlannedNodeIndices.Find(Node);
	if (PlannedIndex == nullptr) { return {}; }
	return PlannedNodes[*PlannedIndex].ComponentIndex;
}

bool FK2GraphFormatter::FFormatRun::IsReservationOnly(const FAdapterEdgeRecord& Edge) const
{
	UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	const bool bOutsideScope = !Scope.Contains(OutputNode) || !Scope.Contains(InputNode);
	const bool bNewInputWire = !Edge.bExistingGeneratedRoute && IsInputWire(*Edge.OutputPin, *Edge.InputPin);
	const bool bOnAuthoredLane = AuthoredLaneKnots.Contains(OutputNode) || AuthoredLaneKnots.Contains(InputNode);
	return bOutsideScope || bNewInputWire || bOnAuthoredLane || StaircaseExecEdgeKeys.Contains(Edge.Key);
}

void FK2GraphFormatter::FFormatRun::AddPlannedRerouteEdge(const FAdapterEdgeRecord& Edge, const FSliceBoxes& RouteSlices)
{
	UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	FRerouteEdge& RerouteEdge = RerouteEdges.AddDefaulted_GetRef();
	RerouteEdge.OutputPin = Edge.OutputPin;
	RerouteEdge.InputPin = Edge.InputPin;
	RerouteEdge.OutputAnchor = PlannedAnchorOf(*Edge.OutputPin);
	RerouteEdge.InputAnchor = PlannedAnchorOf(*Edge.InputPin);
	RerouteEdge.StableKey = Edge.Key;
	RerouteEdge.bExecution = Edge.bExecution;
	RerouteEdge.Tangents.Output = KnotTangentOf(OutputNode, PinRecords, CandidateReadabilityPositions);
	RerouteEdge.Tangents.Input = KnotTangentOf(InputNode, PinRecords, CandidateReadabilityPositions);
	RerouteEdge.bExistingGeneratedRoute = Edge.bExistingGeneratedRoute;
	RerouteEdge.bReservationOnly = IsReservationOnly(Edge);
	SetPreferredRoute(RerouteEdge, Edge);
	if (Style.bColumnReroutes && !Edge.bExistingGeneratedRoute && !bUsedConservativeFallback)
	{
		SetColumnLanes(RerouteEdge);
	}
	if (AvoidsOtherBranchPaths() && !Edge.bExistingGeneratedRoute && !RouteSlices.Keys.IsEmpty())
	{
		SetBranchPathLanes(RerouteEdge, RouteSlices);
	}
	RerouteEdge.RankSpan = RankSpanOf(RerouteEdge);
}

void FK2GraphFormatter::FFormatRun::SetPreferredRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge)
{
	if (Edge.bExistingGeneratedRoute)
	{
		KeepGeneratedRoute(RerouteEdge, Edge);
		return;
	}
	if (bUsedConservativeFallback) { return; }
	if (Edge.bExecution) { FollowExecutionCoreRoute(RerouteEdge); }
	else
	{
		FollowDataCoreLane(RerouteEdge);
	}
}

void FK2GraphFormatter::FFormatRun::KeepGeneratedRoute(FRerouteEdge& RerouteEdge, const FAdapterEdgeRecord& Edge)
{
	RerouteEdge.PreferredWaypoints = !Edge.PlannedRouteWaypoints.IsEmpty() ? Edge.PlannedRouteWaypoints
																		   : Edge.ExistingRouteWaypoints;
	if (RerouteEdge.PreferredWaypoints.IsEmpty())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("Could not validate the generated reroute chain for '%s'."), *Edge.Key));
	}
}

void FK2GraphFormatter::FFormatRun::FollowExecutionCoreRoute(FRerouteEdge& RerouteEdge) const
{
	const TArray<FVector2D>* CoreWaypoints = ExecutionRouteWaypoints.Find(RerouteEdge.StableKey);
	const TOptional<int32> Component = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	if (CoreWaypoints == nullptr || !Component.IsSet()) { return; }
	const FVector2D RouteOffset = AnchorOffset + FVector2D(0.0, ComponentVerticalShifts.FindRef(*Component));
	if (Style.bColumnReroutes && !CoreWaypoints->IsEmpty())
	{
		RerouteEdge.PreferredLaneY = (*CoreWaypoints)[0].Y + RouteOffset.Y;
		return;
	}
	RerouteEdge.PreferredWaypoints.Reserve(CoreWaypoints->Num());
	for (const FVector2D& Waypoint : *CoreWaypoints)
	{
		RerouteEdge.PreferredWaypoints.Add(Waypoint + RouteOffset);
	}
}

void FK2GraphFormatter::FFormatRun::FollowDataCoreLane(FRerouteEdge& RerouteEdge) const
{
	const TArray<FVector2D>* CoreWaypoints = DataRouteWaypoints.Find(RerouteEdge.StableKey);
	const TOptional<int32> Component = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	if (CoreWaypoints == nullptr || CoreWaypoints->IsEmpty() || !Component.IsSet()) { return; }
	RerouteEdge.PreferredLaneY = (*CoreWaypoints)[0].Y + AnchorOffset.Y + ComponentVerticalShifts.FindRef(*Component);
}

void FK2GraphFormatter::FFormatRun::SetColumnLanes(FRerouteEdge& RerouteEdge) const
{
	const TOptional<int32> OutputComponent = PlannedComponentOf(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	const TOptional<int32> InputComponent = PlannedComponentOf(RerouteEdge.InputPin->GetOwningNodeUnchecked());
	if (!OutputComponent.IsSet() || !InputComponent.IsSet()) { return; }
	RerouteEdge.ColumnSpans = MergeCloseSpans(ColumnsBetweenAnchors(RerouteEdge, *OutputComponent, *InputComponent));
	const bool bBackwardWire = RerouteEdge.InputAnchor.X <= RerouteEdge.OutputAnchor.X;
	if (bBackwardWire || *OutputComponent != *InputComponent)
	{
		AddGutterLanes(RerouteEdge, *OutputComponent, *InputComponent);
	}
}

TArray<FVector2D> FK2GraphFormatter::FFormatRun::ColumnsBetweenAnchors(
	const FRerouteEdge& RerouteEdge, const int32 OutputComponent, const int32 InputComponent
) const
{
	const double SpanLeft = FMath::Min(RerouteEdge.InputAnchor.X, RerouteEdge.OutputAnchor.X);
	const double SpanRight = FMath::Max(RerouteEdge.InputAnchor.X, RerouteEdge.OutputAnchor.X);
	TArray<FVector2D> Spans;
	for (const K2Layout::FPlannedColumn& Column : LayoutPlan.Columns)
	{
		if (Column.ComponentIndex != OutputComponent && Column.ComponentIndex != InputComponent) { continue; }
		const double Left = Column.Left + AnchorOffset.X;
		const double Right = Column.Right + AnchorOffset.X;
		if (Left > SpanLeft && Right < SpanRight) { Spans.Add(FVector2D(Left, Right)); }
	}
	Spans.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
	return Spans;
}

TArray<FVector2D> FK2GraphFormatter::FFormatRun::MergeCloseSpans(const TConstArrayView<FVector2D> Spans)
{
	TArray<FVector2D> Merged;
	for (const FVector2D& Span : Spans)
	{
		if (!Merged.IsEmpty() && Span.X <= Merged.Last().Y + 2.0 * RerouteKnotWidth)
		{
			Merged.Last().Y = FMath::Max(Merged.Last().Y, Span.Y);
		}
		else
		{
			Merged.Add(Span);
		}
	}
	return Merged;
}

void FK2GraphFormatter::FFormatRun::AddGutterLanes(
	FRerouteEdge& RerouteEdge, const int32 OutputComponent, const int32 InputComponent
) const
{
	for (const int32 Component : { InputComponent, OutputComponent })
	{
		const FBox2D* Bounds = ResolvedComponentBounds.Find(Component);
		if (Bounds == nullptr) { continue; }
		RerouteEdge.GutterLanesY.AddUnique(Bounds->Max.Y + LayoutCellSize);
		RerouteEdge.GutterLanesY.AddUnique(Bounds->Min.Y - LayoutCellSize);
		if (OutputComponent == InputComponent) { continue; }
		TArray<double>& Lanes = Component == OutputComponent ? RerouteEdge.OutputGutterLanesY
															 : RerouteEdge.InputGutterLanesY;
		Lanes = { Bounds->Min.Y - LayoutCellSize, Bounds->Max.Y + LayoutCellSize };
	}
}

void FK2GraphFormatter::FFormatRun::SetBranchPathLanes(FRerouteEdge& RerouteEdge, const FSliceBoxes& RouteSlices) const
{
	const UEdGraphNode* OutputNode = RerouteEdge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* InputNode = RerouteEdge.InputPin->GetOwningNodeUnchecked();
	const TArray<const UEdGraphNode*> Ends{ OutputNode, InputNode };
	RerouteEdge.ForeignSliceBoxes = ForeignSliceBoxes(&RouteSlices, Ends);
	const FBox2D Home = HomeSliceBox(RouteSlices, OutputNode, InputNode);
	if (!Home.bIsValid) { return; }
	const double Offset = RouteSliceLanes == ERoutesAvoidOtherBranchPaths::OnWithCellClearance
							? LayoutCellSize
							: static_cast<double>(Settings.K2ObstacleClearance) + 1.0;
	RerouteEdge.HomeSliceLanesY = {
		FMath::CeilToDouble((Home.Max.Y + Offset) / LayoutCellSize) * LayoutCellSize,
		FMath::FloorToDouble((Home.Min.Y - Offset) / LayoutCellSize) * LayoutCellSize,
	};
}

int32 FK2GraphFormatter::FFormatRun::RankSpanOf(const FRerouteEdge& RerouteEdge) const
{
	const int32* OutputRank = ExecutionRanks.Find(RerouteEdge.OutputPin->GetOwningNodeUnchecked());
	const int32* InputRank = ExecutionRanks.Find(RerouteEdge.InputPin->GetOwningNodeUnchecked());
	if (OutputRank != nullptr && InputRank != nullptr && *OutputRank != INDEX_NONE && *InputRank != INDEX_NONE)
	{
		return FMath::Abs(*InputRank - *OutputRank);
	}
	const double RankWidth = FMath::Max(1.0, static_cast<double>(Settings.K2HorizontalSpacing));
	return FMath::RoundToInt(FMath::Abs(RerouteEdge.InputAnchor.X - RerouteEdge.OutputAnchor.X) / RankWidth);
}

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteReservations(const TSet<FString>& AddedRerouteKeys)
{
	TArray<FString> ValidatedRouteKeys;
	ValidatedGeneratedRoutes.GetKeys(ValidatedRouteKeys);
	ValidatedRouteKeys.Sort();
	for (const FString& StableKey : ValidatedRouteKeys)
	{
		if (AddedRerouteKeys.Contains(StableKey)) { continue; }
		AddGeneratedRouteReservation(StableKey, ValidatedGeneratedRoutes.FindChecked(StableKey));
	}
}

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteReservation(const FString& StableKey, const FValidatedGeneratedRoute& ExistingRoute)
{
	UEdGraphNode* OutputNode = ExistingRoute.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* InputNode = ExistingRoute.InputPin->GetOwningNodeUnchecked();
	FRerouteEdge& Reservation = RerouteEdges.AddDefaulted_GetRef();
	Reservation.OutputPin = ExistingRoute.OutputPin;
	Reservation.InputPin = ExistingRoute.InputPin;
	Reservation.OutputAnchor = FinalOrAuthoredPosition(*OutputNode) + RoutePinOffset(*ExistingRoute.OutputPin);
	Reservation.InputAnchor = FinalOrAuthoredPosition(*InputNode) + RoutePinOffset(*ExistingRoute.InputPin);
	Reservation.StableKey = StableKey;
	Reservation.PreferredWaypoints = ExistingRoute.Waypoints;
	Reservation.bExecution = IsExecutionPin(*ExistingRoute.OutputPin);
	Reservation.Tangents.Output = KnotTangentOf(OutputNode, PinRecords, CandidateReadabilityPositions);
	Reservation.Tangents.Input = KnotTangentOf(InputNode, PinRecords, CandidateReadabilityPositions);
	Reservation.bExistingGeneratedRoute = true;
}

FVector2D FK2GraphFormatter::FFormatRun::FinalOrAuthoredPosition(const UEdGraphNode& Node) const
{
	if (const FVector2D* Final = FinalNodePositions.Find(&Node)) { return *Final; }
	return FVector2D(static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY));
}

FVector2D FK2GraphFormatter::FFormatRun::RoutePinOffset(const UEdGraphPin& Pin) const
{
	if (const FAdapterPinRecord* Existing = PinRecords.Find(&Pin)) { return Existing->Offset; }
	const UEdGraphNode& Node = *Pin.GetOwningNodeUnchecked();
	return ResolvePinOffset(Pin, Geometry, ResolveNodeSize(Node, Geometry), EarlierPinsInDirection(Pin));
}

int32 FK2GraphFormatter::FFormatRun::EarlierPinsInDirection(const UEdGraphPin& Pin)
{
	int32 Earlier = 0;
	for (const UEdGraphPin* Candidate : Pin.GetOwningNodeUnchecked()->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Earlier; }
	}
	return Earlier;
}

void FK2GraphFormatter::FFormatRun::AddRerouteObstacles()
{
	RerouteObstacles.Reserve(Graph.Nodes.Num());
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr || GraphNode->IsA<UEdGraphNode_Comment>()) { continue; }
		FRerouteObstacle& Obstacle = RerouteObstacles.AddDefaulted_GetRef();
		Obstacle.Node = GraphNode;
		Obstacle.Bounds = FinalBounds(*GraphNode);
	}
}

FRerouteSettings FK2GraphFormatter::FFormatRun::MakeRerouteSettings() const
{
	FRerouteSettings RerouteSettings;
	RerouteSettings.ObstacleClearance = static_cast<double>(Settings.K2ObstacleClearance);
	RerouteSettings.ChannelSpacing = static_cast<double>(Settings.K2RoutingChannelSpacing);
	RerouteSettings.MaxKnotsPerWire = Settings.K2MaxGeneratedKnots;
	RerouteSettings.LongDataWireRankThreshold = Settings.K2LongDataWireRankThreshold;
	RerouteSettings.PlanningWorkBudget = Settings.K2RoutingPlanningWorkBudget;
	RerouteSettings.bRouteDataWires = Settings.bRouteDataWires;
	RerouteSettings.bColumnReroutes = Style.bColumnReroutes;
	RerouteSettings.WireCheckShape = WireCheckShapeOf(Style);
	RerouteSettings.bReplaceExclusiveSourceLink = CVarAllowExecOutputReroutes.GetValueOnAnyThread() != 0;
	const auto SkipFar =
		static_cast<ESkipFarSegmentPairs>(ReadChoiceSwitch(CVarSkipFarSegmentPairs, SkipFarSegmentPairsChoices, 0));
	RerouteSettings.bSkipFarSegmentPairs = SkipFar == ESkipFarSegmentPairs::On;
	RerouteSettings.bRetryObstructedSkipFar = SkipFar == ESkipFarSegmentPairs::RetryBackwardOrUnderNode
										   || SkipFar == ESkipFarSegmentPairs::RetryBackward;
	RerouteSettings.bRetryBackwardOnly = SkipFar == ESkipFarSegmentPairs::RetryBackward;
	const auto StrictUnderNode = static_cast<EStrictWireUnderNodeTest>(
		ReadChoiceSwitch(CVarStrictWireUnderNodeTest, StrictWireUnderNodeTestChoices, 0)
	);
	RerouteSettings.bObstructionLikeScorecard = StrictUnderNode != EStrictWireUnderNodeTest::Off;
	RerouteSettings.bNearMissNeedsFewerCrossings = StrictUnderNode == EStrictWireUnderNodeTest::OnAndTryNearWires;
	RerouteSettings.AvoidOtherBranchPaths = ReadRoutesAvoidOtherBranchPaths();
	RerouteSettings.bLaneIntervalColoring = CVarLaneTakesFirstFreeRow.GetValueOnAnyThread() != 0;
	RerouteSettings.bDropsClearEndpoints = CVarRerouteDropClearsEndNode.GetValueOnAnyThread() != 0;
	RerouteSettings.bGutterCorridorRoutes = CVarRouteThroughGapsBetweenGroups.GetValueOnAnyThread() != 0;
	// WORKAROUND: Tidy moves these merge lanes one cell on press two (BP_AdvancedInteract, tidy_v2ac).
	RerouteSettings.bAllowMergeInputs = CVarRerouteExecMergeInputs.GetValueOnAnyThread() != 0 && !bTidyFromDocument;
	return RerouteSettings;
}

FK2GraphFormatter::FFormatRun::ECommentBounds FK2GraphFormatter::FFormatRun::ComputeCommentBounds(const int32 CommentIndex)
{
	FCommentRecord& Record = CommentRecords[CommentIndex];
	if (Record.Visit == ECommentVisit::Done) { return ECommentBounds::Planned; }
	if (Record.Visit == ECommentVisit::InProgress)
	{
		Result.Diagnostics.Add(
			FString::Printf(TEXT("Ignored cyclic comment membership at '%s'."), *Record.Comment->GetName())
		);
		return ECommentBounds::Cyclic;
	}
	Record.Visit = ECommentVisit::InProgress;
	FCommentContent Content;
	Content.bAllKept = bKeepAuthoredFrames && !Record.Members.IsEmpty();
	for (UEdGraphNode* Member : Record.Members)
	{
		AddMemberContent(*Member, Content);
	}
	Record.PlannedBounds = Content.Bounds.bIsValid
							 ? InflateBox(Content.Bounds, static_cast<double>(Settings.K2CommentPadding))
							 : Record.OriginalBounds;
	if (Content.bAllKept && Content.KeptShift.IsSet() && Content.Bounds.bIsValid)
	{
		Record.PlannedBounds =
			KeptFrameBounds(Record.OriginalBounds.ShiftBy(*Content.KeptShift), Record.PlannedBounds, Content.Bounds);
		Record.KeptBlockShift = Content.KeptShift;
	}
	Record.Visit = ECommentVisit::Done;
	CommentApplicationOrder.Add(CommentIndex);
	return ECommentBounds::Planned;
}

void FK2GraphFormatter::FFormatRun::FCommentContent::NoteKept(const FVector2D& Shift)
{
	bAllKept &= !KeptShift.IsSet() || KeptShift->Equals(Shift);
	KeptShift = Shift;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::NestedCommentIndexOf(UEdGraphNode& Member) const
{
	UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(&Member);
	if (Comment == nullptr) { return {}; }
	const int32* Index = CommentRecordIndices.Find(Comment);
	if (Index == nullptr) { return {}; }
	return *Index;
}

void FK2GraphFormatter::FFormatRun::AddMemberContent(UEdGraphNode& Member, FCommentContent& Content)
{
	const TOptional<int32> NestedIndex = NestedCommentIndexOf(Member);
	if (NestedIndex.IsSet()) { AddNestedCommentContent(*NestedIndex, Content); }
	else
	{
		AddMemberNodeContent(Member, Content);
	}
}

void FK2GraphFormatter::FFormatRun::AddNestedCommentContent(const int32 NestedIndex, FCommentContent& Content)
{
	if (ComputeCommentBounds(NestedIndex) == ECommentBounds::Planned)
	{
		Content.Bounds += CommentRecords[NestedIndex].PlannedBounds;
	}
	const TOptional<FVector2D>& NestedShift = CommentRecords[NestedIndex].KeptBlockShift;
	if (NestedShift.IsSet()) { Content.NoteKept(*NestedShift); }
	else
	{
		Content.bAllKept = false;
	}
}

void FK2GraphFormatter::FFormatRun::AddMemberNodeContent(UEdGraphNode& Member, FCommentContent& Content) const
{
	const FVector2D* PinnedPosition = Content.bAllKept ? TidyPinnedPositions->Find(&Member) : nullptr;
	const FVector2D* FinalPosition = FinalNodePositions.Find(&Member);
	if (PinnedPosition != nullptr && FinalPosition != nullptr) { Content.NoteKept(*FinalPosition - *PinnedPosition); }
	else
	{
		Content.bAllKept = false;
	}
	Content.Bounds += FinalBounds(Member);
}

FBox2D FK2GraphFormatter::FFormatRun::KeptFrameBounds(FBox2D Kept, const FBox2D& Fitted, const FBox2D& Content) const
{
	const auto Down = [this](const double Value) { return FMath::FloorToDouble(Value / GridSize) * GridSize; };
	const auto Up = [this](const double Value) { return FMath::CeilToDouble(Value / GridSize) * GridSize; };
	Kept.Min.X = FMath::Max(Kept.Min.X, Down(Fitted.Min.X));
	Kept.Min.Y = FMath::Max(Kept.Min.Y, Down(Fitted.Min.Y));
	Kept.Max.X = FMath::Min(Kept.Max.X, Up(Fitted.Max.X));
	Kept.Max.Y = FMath::Min(Kept.Max.Y, Up(Fitted.Max.Y));
	if (Content.Min.X < Kept.Min.X) { Kept.Min.X = Down(Content.Min.X); }
	if (Content.Min.Y < Kept.Min.Y) { Kept.Min.Y = Down(Content.Min.Y); }
	if (Content.Max.X > Kept.Max.X) { Kept.Max.X = Up(Content.Max.X); }
	if (Content.Max.Y > Kept.Max.Y) { Kept.Max.Y = Up(Content.Max.Y); }
	return Kept;
}

FBox2D FK2GraphFormatter::FFormatRun::FinalBounds(const UEdGraphNode& Node) const
{
	if (const UEdGraphNode_Comment* NodeComment = Cast<UEdGraphNode_Comment>(&Node))
	{
		if (const int32* Index = CommentRecordIndices.Find(NodeComment))
		{
			return CommentRecords[*Index].PlannedBounds;
		}
	}
	return PlannedNodeBox(Node);
}

FBox2D FK2GraphFormatter::FFormatRun::SnapToGrid(const FBox2D Box) const { return SnapBoxToGrid(Box, GridSize); }

void FK2GraphFormatter::FFormatRun::AbsorbEnclosed(
	const UEdGraphNode* Self, const TArray<UEdGraphNode*>& Members, FBox2D& Bounds, TArray<const UEdGraphNode*>& NonMembers
) const
{
	for (bool bGrew = true; bGrew;)
	{
		bGrew = false;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			const UEdGraphNode* Candidate = Pointer.Get();
			if (Candidate == nullptr || Candidate == Self || Members.Contains(Candidate)
				|| NonMembers.Contains(Candidate) || ValidatedGeneratedKnots.Contains(Candidate))
			{
				continue;
			}
			const FBox2D CandidateBounds = FinalBounds(*Candidate);
			if (!StrictlyContains(Bounds, CandidateBounds)) { continue; }
			NonMembers.Add(Candidate);
			const FBox2D Grown = SnapToGrid(Bounds + InflateBox(CandidateBounds, CommentPadding));
			bGrew |= !(Grown == Bounds);
			Bounds = Grown;
		}
	}
}
}

#undef LOCTEXT_NAMESPACE
