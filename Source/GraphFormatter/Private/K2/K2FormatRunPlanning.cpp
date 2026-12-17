// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
FString CommentFrameKey(const UEdGraphNode_Comment& Comment)
{ return Comment.NodeGuid.ToString(EGuidFormats::Digits); }

[[nodiscard]]
bool IsInSideShiftRows(const FCommentFrameSideShift& Side, const double Y)
{ return Y >= Side.BandTop && Y <= Side.BandBottom; }
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::SeparateCommentFrames()
{
	if (bPreserveHumanLayout || !bFormatsWholeGraph) { return EStep::Continue; }
	const FCommentFrameSet Frames = CollectCommentFrames();
	constexpr int32 MaximumFrameShifts = 32;
	for (int32 ShiftIndex = 0; ShiftIndex < MaximumFrameShifts; ++ShiftIndex)
	{
		if (SeparateCommentFramesOnce(Frames) == EFrameShift::None) { break; }
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::FCommentFrameSet FK2GraphFormatter::FFormatRun::CollectCommentFrames() const
{
	const TArray<const UEdGraphNode_Comment*> Comments = CommentsInStableOrder(Graph);
	FCommentFrameSet Frames;
	Frames.Nodes = PlannedFrameNodes();
	Frames.Membership = CollectFrameMembership(Comments, Frames.Nodes);
	Frames.UnsplittableKeys = UnsplittableFrameKeys(Comments);
	Frames.Counted = FrameEnclosureCounting(Frames.Nodes);
	Frames.Bands = FrameBands(Frames.Nodes);
	return Frames;
}

TArray<UEdGraphNode*> FK2GraphFormatter::FFormatRun::PlannedFrameNodes() const
{
	TArray<UEdGraphNode*> Nodes;
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key != nullptr && !Planned.Key->IsA<UEdGraphNode_Comment>() && PlannedNodeSizes.Contains(Planned.Key))
		{
			Nodes.Add(Planned.Key);
		}
	}
	return Nodes;
}

FK2GraphFormatter::FFormatRun::FFrameMembership FK2GraphFormatter::FFormatRun::CollectFrameMembership(
	const TConstArrayView<const UEdGraphNode_Comment*> Comments, const TConstArrayView<UEdGraphNode*> Nodes
) const
{
	FFrameMembership Membership;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		const FString Key = CommentFrameKey(*Comment);
		if (!Membership.Members.Contains(Key)) { Membership.Keys.Add(Key); }
		TArray<int32>& Members = Membership.Members.FindOrAdd(Key);
		for (int32 NodeIndex = 0; NodeIndex < Nodes.Num(); ++NodeIndex)
		{
			const UEdGraphNode* Node = Nodes[NodeIndex];
			if (!ValidatedGeneratedKnots.Contains(Node) && IsCommentMember(*Comment, *Node))
			{
				Members.AddUnique(NodeIndex);
			}
		}
	}
	return Membership;
}

TSet<FString> FK2GraphFormatter::FFormatRun::UnsplittableFrameKeys(const TConstArrayView<const UEdGraphNode_Comment*> Comments) const
{
	TSet<FString> Keys;
	for (const UEdGraphNode_Comment* Comment : Comments)
	{
		for (const UEdGraphNode_Comment* Other : Comments)
		{
			if (Other != Comment && IsCommentMember(*Comment, *Other)) { Keys.Add(CommentFrameKey(*Comment)); }
		}
	}
	return Keys;
}

TArray<EEnclosureCounting> FK2GraphFormatter::FFormatRun::FrameEnclosureCounting(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<EEnclosureCounting> Counting;
	Counting.Reserve(Nodes.Num());
	for (const UEdGraphNode* Node : Nodes)
	{
		Counting.Add(ValidatedGeneratedKnots.Contains(Node) ? EEnclosureCounting::Ignore : EEnclosureCounting::Count);
	}
	return Counting;
}

FCommentFrameSpacing FK2GraphFormatter::FFormatRun::CommentFrameSpacing() const
{ return FCommentFrameSpacing{ static_cast<double>(Settings.K2CommentPadding), GridSize, LayoutCellSize }; }

TArray<int32> FK2GraphFormatter::FFormatRun::FrameBands(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<int32> Bands;
	Bands.Reserve(Nodes.Num());
	for (UEdGraphNode* Node : Nodes)
	{
		const int32* PlannedIndex = PlannedNodeIndices.Find(Node);
		Bands.Add(PlannedIndex != nullptr ? PlannedNodes[*PlannedIndex].ComponentIndex : INDEX_NONE);
	}
	return Bands;
}

TArray<FBox2D> FK2GraphFormatter::FFormatRun::PlannedFrameBoxes(const TConstArrayView<UEdGraphNode*> Nodes) const
{
	TArray<FBox2D> Boxes;
	Boxes.Reserve(Nodes.Num());
	for (UEdGraphNode* Node : Nodes)
	{
		Boxes.Add(MakeNodeBox(FinalNodePositions.FindChecked(Node), PlannedNodeSizes.FindChecked(Node)));
	}
	return Boxes;
}

FK2GraphFormatter::FFormatRun::FCommentFrameGroups FK2GraphFormatter::FFormatRun::SliceCommentFrames(
	const FCommentFrameSet& Frames, const TConstArrayView<FBox2D> Boxes
) const
{
	FCommentFrameGroups Groups;
	for (const FString& Key : Frames.Membership.Keys)
	{
		for (TArray<int32>& Slice : SlicesOfFrame(Frames, Key, Boxes))
		{
			Groups.Groups.Add(MoveTemp(Slice));
			Groups.Keys.Add(Key);
		}
	}
	return Groups;
}

TArray<TArray<int32>> FK2GraphFormatter::FFormatRun::SlicesOfFrame(
	const FCommentFrameSet& Frames, const FString& Key, const TConstArrayView<FBox2D> Boxes
) const
{
	const TArray<int32>& Members = Frames.Membership.Members.FindChecked(Key);
	if (Frames.UnsplittableKeys.Contains(Key) || Members.Num() < 2) { return TArray<TArray<int32>>{ Members }; }
	return SplitCommentSlices(Boxes, Frames.Counted, Members, CommentFrameSpacing());
}

FK2GraphFormatter::FFormatRun::EFrameShift FK2GraphFormatter::FFormatRun::SeparateCommentFramesOnce(const FCommentFrameSet& Frames)
{
	const TArray<FBox2D> Boxes = PlannedFrameBoxes(Frames.Nodes);
	const FCommentFrameGroups Groups = SliceCommentFrames(Frames, Boxes);
	const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(Boxes, Groups.Groups, CommentFrameSpacing());
	if (!Shift.IsSet() || Shift->Delta <= 0.0) { return ShiftFramesSideways(Frames, Boxes, Groups); }
	ShiftFramesDown(Shift->Line, Shift->Delta);
	return EFrameShift::Moved;
}

FK2GraphFormatter::FFormatRun::EFrameShift FK2GraphFormatter::FFormatRun::ShiftFramesSideways(
	const FCommentFrameSet& Frames, const TConstArrayView<FBox2D> Boxes, const FCommentFrameGroups& Groups
)
{
	const TOptional<FCommentFrameSideShift> Side =
		FindCommentFrameSideShift(Boxes, Frames.Bands, Groups.Groups, CommentFrameSpacing());
	if (!Side.IsSet()) { return EFrameShift::None; }
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment frames: moved %d node(s) right by %.0f so comment group '%s' clears '%s'."),
			Side->MovedNodes.Num(),
			Side->Delta,
			*Groups.Keys[Side->PushedGroup],
			*Groups.Keys[Side->KeptGroup]
		)
	);
	ShiftFramesRight(Frames.Nodes, *Side);
	return EFrameShift::Moved;
}

void FK2GraphFormatter::FFormatRun::ShiftFramesDown(const double Line, const double Delta)
{
	for (TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Value.Y >= Line) { Planned.Value.Y += Delta; }
	}
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (PlannedNode.Position.Y >= Line) { PlannedNode.Position.Y += Delta; }
	}
	ShiftLanesDown(Line, Delta);
	ShiftComponentBoundsDown(Line, Delta);
	ForEachExecutionRouteWaypoint(
		[Line, Delta](FVector2D& Waypoint, const double OffsetY)
		{
			if (Waypoint.Y + OffsetY >= Line) { Waypoint.Y += Delta; }
		}
	);
}

void FK2GraphFormatter::FFormatRun::ShiftLanesDown(const double Line, const double Delta)
{
	for (FRerouteLane& Lane : DocumentLanes)
	{
		if (Lane.Y >= Line) { Lane.Y += Delta; }
		for (FVector2D& Point : Lane.Path)
		{
			if (Point.Y >= Line) { Point.Y += Delta; }
		}
	}
}

void FK2GraphFormatter::FFormatRun::ShiftComponentBoundsDown(const double Line, const double Delta)
{
	for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
	{
		if (Bounds.Value.Min.Y >= Line) { Bounds.Value.Min.Y += Delta; }
		if (Bounds.Value.Max.Y >= Line) { Bounds.Value.Max.Y += Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ShiftFramesRight(
	const TConstArrayView<UEdGraphNode*> FrameNodes, const FCommentFrameSideShift& Side
)
{
	TSet<const UEdGraphNode*> Moved;
	for (const int32 NodeIndex : Side.MovedNodes)
	{
		UEdGraphNode* Node = FrameNodes[NodeIndex];
		Moved.Add(Node);
		FinalNodePositions.FindChecked(Node).X += Side.Delta;
	}
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (Moved.Contains(PlannedNode.Node)) { PlannedNode.Position.X += Side.Delta; }
	}
	ShiftLanesRight(Side);
	ShiftComponentBoundsRight(Side);
	ForEachExecutionRouteWaypoint(
		[this, &Side](FVector2D& Waypoint, const double OffsetY)
		{
			if (Waypoint.X + AnchorOffset.X >= Side.Line && IsInSideShiftRows(Side, Waypoint.Y + OffsetY))
			{
				Waypoint.X += Side.Delta;
			}
		}
	);
}

void FK2GraphFormatter::FFormatRun::ShiftLanesRight(const FCommentFrameSideShift& Side)
{
	for (FRerouteLane& Lane : DocumentLanes)
	{
		for (FVector2D& Point : Lane.Path)
		{
			if (IsInSideShiftRows(Side, Point.Y) && Point.X >= Side.Line) { Point.X += Side.Delta; }
		}
		if (!IsInSideShiftRows(Side, Lane.Y)) { continue; }
		if (Lane.Left >= Side.Line) { Lane.Left += Side.Delta; }
		if (Lane.Right >= Side.Line) { Lane.Right += Side.Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ShiftComponentBoundsRight(const FCommentFrameSideShift& Side)
{
	for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
	{
		if (Bounds.Value.Max.Y < Side.BandTop || Bounds.Value.Min.Y > Side.BandBottom) { continue; }
		if (Bounds.Value.Min.X >= Side.Line) { Bounds.Value.Min.X += Side.Delta; }
		if (Bounds.Value.Max.X >= Side.Line) { Bounds.Value.Max.X += Side.Delta; }
	}
}

void FK2GraphFormatter::FFormatRun::ForEachExecutionRouteWaypoint(
	const TFunctionRef<void(FVector2D& Waypoint, double OffsetY)> Visit
)
{
	TSet<FString> Visited;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		TArray<FVector2D>* Waypoints = ExecutionRouteWaypoints.Find(Edge.Key);
		const int32* PlannedIndex = PlannedNodeIndices.Find(Edge.OutputPin->GetOwningNodeUnchecked());
		if (Waypoints == nullptr || PlannedIndex == nullptr || Visited.Contains(Edge.Key)) { continue; }
		Visited.Add(Edge.Key);
		const double OffsetY = AnchorOffset.Y + ComponentVerticalShifts.FindRef(PlannedNodes[*PlannedIndex].ComponentIndex);
		for (FVector2D& Waypoint : *Waypoints)
		{
			Visit(Waypoint, OffsetY);
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanGeneratedKnots()
{
	FGeneratedRoutePlan Plan;
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		Edge.PlannedRouteWaypoints.Reset();
		if (!IsPlannableGeneratedTrunk(Edge)) { continue; }
		const TOptional<FEndpointShift> Shift = GeneratedRouteEndpointShift(Edge);
		if (!Shift.IsSet()) { continue; }
		if (PlanGeneratedTrunk(Edge, *Shift, Plan) == EKnotPlan::Conflict) { return FailConflictingGeneratedKnot(); }
		Plan.Waypoints.Add(Edge.Key, Edge.PlannedRouteWaypoints);
	}
	PlanGeneratedTaps(Plan.Waypoints);
	CopyPlannedWaypointsToReadabilityEdges(Plan.Waypoints);
	return EStep::Continue;
}

TOptional<FEndpointShift> FK2GraphFormatter::FFormatRun::GeneratedRouteEndpointShift(const FAdapterEdgeRecord& Edge) const
{
	const TOptional<FVector2D> Output = PinAnchorShift(*Edge.OutputPin);
	const TOptional<FVector2D> Input = PinAnchorShift(*Edge.InputPin);
	if (!Output.IsSet() || !Input.IsSet()) { return {}; }
	return FEndpointShift{ *Output, *Input };
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::PinAnchorShift(const UEdGraphPin& Pin) const
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const int32* NodeIndex = NodeRecordIndices.Find(Node);
	const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin);
	const FVector2D* FinalPosition = FinalNodePositions.Find(Node);
	if (NodeIndex == nullptr || PinRecord == nullptr || FinalPosition == nullptr) { return {}; }
	const FVector2D OriginalAnchor = NodeRecords[*NodeIndex].OriginalPosition + PinRecord->Offset;
	return *FinalPosition + PinRecord->Offset - OriginalAnchor;
}

EKnotPlan FK2GraphFormatter::FFormatRun::PlanGeneratedTrunk(
	FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, FGeneratedRoutePlan& Plan
)
{
	Edge.PlannedRouteWaypoints.Reserve(Edge.ExistingGeneratedKnots.Num());
	for (int32 KnotIndex = 0; KnotIndex < Edge.ExistingGeneratedKnots.Num(); ++KnotIndex)
	{
		const FPlannedKnot Knot = PlanGeneratedKnot(Edge, Shift, KnotIndex);
		if (ClaimGeneratedKnot(Edge.ExistingGeneratedKnots[KnotIndex], Knot.TopLeft, Plan) == EKnotPlan::Conflict)
		{
			return EKnotPlan::Conflict;
		}
		Edge.PlannedRouteWaypoints.Add(Knot.Center);
	}
	return EKnotPlan::Planned;
}

FPlannedKnot FK2GraphFormatter::FFormatRun::PlanGeneratedKnot(
	const FAdapterEdgeRecord& Edge, const FEndpointShift& Shift, const int32 KnotIndex
) const
{
	const UEdGraphNode* Knot = Edge.ExistingGeneratedKnots[KnotIndex];
	const FVector2D OriginalKnotTopLeft(static_cast<double>(Knot->NodePosX), static_cast<double>(Knot->NodePosY));
	const FVector2D CenterOffset = Edge.ExistingRouteWaypoints[KnotIndex] - OriginalKnotTopLeft;
	const double Alpha = static_cast<double>(KnotIndex + 1) / static_cast<double>(Edge.ExistingGeneratedKnots.Num() + 1);
	const FVector2D InterpolatedDelta = FMath::Lerp(Shift.Output, Shift.Input, Alpha);
	const FVector2D SnappedDelta(
		FMath::GridSnap(InterpolatedDelta.X, GridSize), FMath::GridSnap(InterpolatedDelta.Y, GridSize)
	);
	const FVector2D UnroundedKnotTopLeft = Edge.ExistingRouteWaypoints[KnotIndex] + SnappedDelta - CenterOffset;
	const FVector2D PlannedKnotTopLeft{
		static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.X)),
		static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.Y)),
	};
	return FPlannedKnot{ PlannedKnotTopLeft, PlannedKnotTopLeft + CenterOffset };
}

EKnotPlan FK2GraphFormatter::FFormatRun::ClaimGeneratedKnot(UEdGraphNode* Knot, const FVector2D& TopLeft, FGeneratedRoutePlan& Plan)
{
	if (const FVector2D* ExistingPosition = Plan.KnotPositions.Find(Knot))
	{
		return ExistingPosition->Equals(TopLeft) ? EKnotPlan::Planned : EKnotPlan::Conflict;
	}
	Plan.KnotPositions.Add(Knot, TopLeft);
	FinalNodePositions.Add(Knot, TopLeft);
	PlannedNodeSizes.Add(Knot, ResolveNodeSize(*Knot, Geometry));
	return EKnotPlan::Planned;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FailConflictingGeneratedKnot()
{
	Result.Status = EK2FormatStatus::LayoutFailed;
	Result.Message = TEXT("A generated reroute node belonged to conflicting logical routes; no graph state was changed.");
	return EStep::Finished;
}

void FK2GraphFormatter::FFormatRun::PlanGeneratedTaps(TMap<FString, TArray<FVector2D>>& Waypoints)
{
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (Edge.TapOfKey.IsEmpty() || !Edge.bExistingGeneratedRoute) { continue; }
		const TArray<FVector2D>* Trunk = Waypoints.Find(Edge.TapOfKey);
		if (Trunk == nullptr || Trunk->Num() < Edge.ExistingGeneratedKnots.Num()) { continue; }
		Edge.PlannedRouteWaypoints.Append(Trunk->GetData(), Edge.ExistingGeneratedKnots.Num());
		Waypoints.Add(Edge.Key, Edge.PlannedRouteWaypoints);
	}
}

void FK2GraphFormatter::FFormatRun::CopyPlannedWaypointsToReadabilityEdges(const TMap<FString, TArray<FVector2D>>& Waypoints)
{
	for (FAdapterEdgeRecord& ReadabilityEdge : ReadabilityEdgeRecords)
	{
		if (const TArray<FVector2D>* PlannedWaypoints = Waypoints.Find(ReadabilityEdge.Key))
		{
			ReadabilityEdge.PlannedRouteWaypoints = *PlannedWaypoints;
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectCandidatePositions()
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key != nullptr) { Result.PrimaryCandidatePositions.Add(Planned.Key->GetFName(), Planned.Value); }
	}
	OriginalNodePositions.Reserve(NodeRecords.Num() + StationaryReadabilityPositions.Num());
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		OriginalNodePositions.Add(Node.Node, Node.OriginalPosition);
	}
	CandidateReadabilityPositions = FinalNodePositions;
	for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
	{
		OriginalNodePositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		if (!CandidateReadabilityPositions.Contains(StationaryPosition.Key))
		{
			CandidateReadabilityPositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		}
	}
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
FVector2D ShiftForPinnedNode(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& BlockShifts)
{
	if (const FVector2D* Shift = BlockShifts.Find(&Node)) { return *Shift; }
	for (const UEdGraphPin* GraphPin : Node.Pins)
	{
		if (GraphPin == nullptr) { continue; }
		for (const UEdGraphPin* Linked : GraphPin->LinkedTo)
		{
			if (Linked == nullptr) { continue; }
			if (const FVector2D* Shift = BlockShifts.Find(Linked->GetOwningNodeUnchecked())) { return *Shift; }
		}
	}
	return FVector2D::ZeroVector;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyTidyPins()
{
	if (TidyPinnedPositions == nullptr || TidyPinnedPositions->IsEmpty()) { return EStep::Continue; }
	const TMap<UEdGraphNode*, FVector2D> BlockShifts = PinnedBlockShifts();
	for (const TPair<UEdGraphNode*, FVector2D>& Pin : *TidyPinnedPositions)
	{
		FVector2D* Final = FinalNodePositions.Find(Pin.Key);
		if (Final != nullptr) { *Final = Pin.Value + ShiftForPinnedNode(*Pin.Key, BlockShifts); }
	}
	DropRoutesTouchingPinnedNodes();
	CandidateReadabilityPositions = FinalNodePositions;
	for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
	{
		CandidateReadabilityPositions.FindOrAdd(StationaryPosition.Key, StationaryPosition.Value);
	}
	return EStep::Continue;
}

TMap<UEdGraphNode*, FVector2D> FK2GraphFormatter::FFormatRun::PinnedBlockShifts() const
{
	TMap<UEdGraphNode*, FVector2D> BlockShifts;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!TidyPinnedPositions->Contains(PlannedNode.Node)) { continue; }
		const FVector2D Shift(
			ComponentHorizontalShifts.FindRef(PlannedNode.ComponentIndex),
			ComponentVerticalShifts.FindRef(PlannedNode.ComponentIndex)
		);
		BlockShifts.Add(PlannedNode.Node, Shift);
	}
	return BlockShifts;
}

void FK2GraphFormatter::FFormatRun::DropRoutesTouchingPinnedNodes()
{
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (TidyPinnedPositions->Contains(Edge.OutputPin->GetOwningNodeUnchecked())
			|| TidyPinnedPositions->Contains(Edge.InputPin->GetOwningNodeUnchecked()))
		{
			ExecutionRouteWaypoints.Remove(Edge.Key);
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::DecideTidySections()
{
	if (!bTidyFromDocument || bTidyKeptDecided) { return EStep::Continue; }
	const TMap<int32, TSet<UEdGraphNode*>> SectionNodes = GroupTidySections();
	FTidySectionVerdicts Verdicts;
	for (const TPair<int32, TSet<UEdGraphNode*>>& Section : SectionNodes)
	{
		JudgeTidySection(Section.Key, Section.Value, Verdicts);
	}
	if (Verdicts.Pinned.IsEmpty())
	{
		Result.Diagnostics.Append(Verdicts.Diagnostics);
		return EStep::Continue;
	}
	return ReplanAroundKeptSections(Verdicts, SectionNodes.Num());
}

TMap<int32, TSet<UEdGraphNode*>> FK2GraphFormatter::FFormatRun::GroupTidySections() const
{
	TMap<UEdGraphNode*, int32> SectionOf;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!PlannedNode.Node->IsA<UK2Node_Knot>()) { SectionOf.Add(PlannedNode.Node, PlannedNode.ComponentIndex); }
	}
	for (const FAdapterNodeRecord& Record : NodeRecords)
	{
		if (!Record.Node->IsA<UK2Node_Knot>() || SectionOf.Contains(Record.Node)) { continue; }
		const TOptional<int32> Section = KnotSectionOf(*Record.Node, SectionOf);
		if (Section.IsSet()) { SectionOf.Add(Record.Node, *Section); }
	}
	TMap<int32, TSet<UEdGraphNode*>> SectionNodes;
	for (const TPair<UEdGraphNode*, int32>& Pair : SectionOf)
	{
		SectionNodes.FindOrAdd(Pair.Value).Add(Pair.Key);
	}
	return SectionNodes;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::KnotSectionOf(const UEdGraphNode& Knot, const TMap<UEdGraphNode*, int32>& SectionOf)
{
	TArray<const UEdGraphNode*> Pending{ &Knot };
	TSet<const UEdGraphNode*> Visited{ &Knot };
	int32 Section = INDEX_NONE;
	while (!Pending.IsEmpty())
	{
		const UEdGraphNode* Current = Pending.Pop(EAllowShrinking::No);
		for (const UEdGraphPin* Pin : Current->Pins)
		{
			for (const UEdGraphPin* Linked : Pin != nullptr ? Pin->LinkedTo : TArray<UEdGraphPin*>())
			{
				UEdGraphNode* Other = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
				if (Other == nullptr || Visited.Contains(Other)) { continue; }
				Visited.Add(Other);
				if (Other->IsA<UK2Node_Knot>())
				{
					Pending.Add(Other);
					continue;
				}
				const int32* OtherSection = SectionOf.Find(Other);
				if (OtherSection == nullptr || (Section != INDEX_NONE && Section != *OtherSection)) { return {}; }
				Section = *OtherSection;
			}
		}
	}
	if (Section == INDEX_NONE) { return {}; }
	return Section;
}

void FK2GraphFormatter::FFormatRun::JudgeTidySection(
	const int32 SectionKey, const TSet<UEdGraphNode*>& Members, FTidySectionVerdicts& Verdicts
) const
{
	const TArray<FAdapterNodeRecord> SectionRecords =
		NodeRecords.FilterByPredicate([&Members](const FAdapterNodeRecord& Record)
									  { return Members.Contains(Record.Node); });
	TMap<UEdGraphNode*, FVector2D> SectionPositions = OriginalNodePositions;
	const ETidyPush Push = PushApartOverlaps(SectionRecords, SectionPositions);
	const TArray<FAdapterEdgeRecord> SectionEdges = EdgesWithin(Members);
	const FReadabilityLimits Limits = LimitsFor(ReadabilityRules(), EWirePaths::Current);
	const FReadabilityMetrics Authored =
		MeasureReadability({ SectionRecords, SectionEdges, PinRecords, SectionPositions }, Limits);
	const FReadabilityMetrics Planned =
		MeasureReadability({ SectionRecords, SectionEdges, PinRecords, CandidateReadabilityPositions }, Limits);
	const ETidyVerdict Verdict = TidyVerdictOf(Authored, Planned);
	Verdicts.Diagnostics.Add(DescribeTidySection(SectionKey, Members.Num(), Authored, Planned, Verdict));
	if (Verdict == ETidyVerdict::Rebuild) { return; }
	for (UEdGraphNode* Node : Members)
	{
		Verdicts.Pinned.Add(Node, SectionPositions.FindChecked(Node));
	}
	++(Push == ETidyPush::Pushed ? Verdicts.PushedSections : Verdicts.KeptSections);
}

TArray<const FAdapterNodeRecord*> FK2GraphFormatter::FFormatRun::AuthoredReadingOrder(
	const TConstArrayView<FAdapterNodeRecord> Records
)
{
	TArray<const FAdapterNodeRecord*> Order;
	for (const FAdapterNodeRecord& Record : Records)
	{
		if (!Record.Node->IsA<UK2Node_Knot>()) { Order.Add(&Record); }
	}
	Order.Sort(
		[](const FAdapterNodeRecord& A, const FAdapterNodeRecord& B)
		{
			if (A.OriginalPosition.Y != B.OriginalPosition.Y) { return A.OriginalPosition.Y < B.OriginalPosition.Y; }
			if (A.OriginalPosition.X != B.OriginalPosition.X) { return A.OriginalPosition.X < B.OriginalPosition.X; }
			return A.Key < B.Key;
		}
	);
	return Order;
}

FVector2D FK2GraphFormatter::FFormatRun::FirstFreeRowBelow(
	FVector2D Position, const FVector2D& Size, const TConstArrayView<FBox2D> PlacedBoxes
) const
{
	const auto Overlaps = [&Position, &Size](const FBox2D& Other)
	{ return HasPositiveAreaIntersection(MakeNodeBox(Position, Size), Other, ReadabilityEpsilon); };
	while (const FBox2D* Hit = PlacedBoxes.FindByPredicate(Overlaps))
	{
		Position.Y = FMath::CeilToDouble((Hit->Max.Y + GridSize) / GridSize) * GridSize;
	}
	return Position;
}

FK2GraphFormatter::FFormatRun::ETidyPush FK2GraphFormatter::FFormatRun::PushApartOverlaps(
	const TConstArrayView<FAdapterNodeRecord> Records, TMap<UEdGraphNode*, FVector2D>& SectionPositions
) const
{
	ETidyPush Push = ETidyPush::Unchanged;
	TArray<FBox2D> PlacedBoxes;
	for (const FAdapterNodeRecord* Record : AuthoredReadingOrder(Records))
	{
		const FVector2D Position = FirstFreeRowBelow(Record->OriginalPosition, Record->Size, PlacedBoxes);
		PlacedBoxes.Add(MakeNodeBox(Position, Record->Size));
		if (Position.Equals(Record->OriginalPosition)) { continue; }
		SectionPositions.FindChecked(Record->Node) = Position;
		Push = ETidyPush::Pushed;
	}
	return Push;
}

TArray<FAdapterEdgeRecord> FK2GraphFormatter::FFormatRun::EdgesWithin(const TSet<UEdGraphNode*>& Members) const
{
	TArray<FAdapterEdgeRecord> SectionEdges;
	for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
	{
		if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr) { continue; }
		const bool bInside = Members.Contains(Edge.OutputPin->GetOwningNodeUnchecked())
						  && Members.Contains(Edge.InputPin->GetOwningNodeUnchecked());
		if (!bInside) { continue; }
		FAdapterEdgeRecord& SectionEdge = SectionEdges.Add_GetRef(Edge);
		SectionEdge.bExistingGeneratedRoute = false;
		SectionEdge.ExistingGeneratedKnots.Reset();
		SectionEdge.ExistingRouteWaypoints.Reset();
	}
	return SectionEdges;
}

int32 FK2GraphFormatter::FFormatRun::TidyDefects(const FReadabilityMetrics& Metrics)
{
	return Metrics.VisibleOverlapPairCount + Metrics.BackwardExecutionEdgeCount
		 + Metrics.NonStraightPreferredExecutionEdgeCount + Metrics.WiresThroughNodes.Num();
}

int32 FK2GraphFormatter::FFormatRun::TidyCrossings(const FReadabilityMetrics& Metrics)
{ return Metrics.ExecutionWireCrossingCount + Metrics.DataWireCrossingCount; }

FK2GraphFormatter::FFormatRun::ETidyVerdict FK2GraphFormatter::FFormatRun::TidyVerdictOf(
	const FReadabilityMetrics& Authored, const FReadabilityMetrics& Planned
)
{
	if (Authored.bWorkBudgetExhausted || Planned.bWorkBudgetExhausted) { return ETidyVerdict::NotMeasured; }
	const bool bFewerDefects = TidyDefects(Planned) < TidyDefects(Authored);
	const bool bNoNewCrossings = TidyCrossings(Planned) <= TidyCrossings(Authored);
	return bFewerDefects && bNoNewCrossings ? ETidyVerdict::Rebuild : ETidyVerdict::Keep;
}

FString FK2GraphFormatter::FFormatRun::DescribeTidySection(
	const int32 SectionKey,
	const int32 NodeCount,
	const FReadabilityMetrics& Authored,
	const FReadabilityMetrics& Planned,
	const ETidyVerdict Verdict
)
{
	const TCHAR* VerdictText = Verdict == ETidyVerdict::NotMeasured ? TEXT("keep (not measured, budget)")
							 : Verdict == ETidyVerdict::Rebuild     ? TEXT("rebuild")
																	: TEXT("keep");
	return FString::Printf(
		TEXT(
			"Tidy from Document: section %d (%d nodes) authored defects %d (overlap %d, backward %d, bent %d, under "
			"%d) "
			"crossings %d; document defects %d (overlap %d, backward %d, bent %d, under %d) crossings %d; %s."
		),
		SectionKey,
		NodeCount,
		TidyDefects(Authored),
		Authored.VisibleOverlapPairCount,
		Authored.BackwardExecutionEdgeCount,
		Authored.NonStraightPreferredExecutionEdgeCount,
		Authored.WiresThroughNodes.Num(),
		TidyCrossings(Authored),
		TidyDefects(Planned),
		Planned.VisibleOverlapPairCount,
		Planned.BackwardExecutionEdgeCount,
		Planned.NonStraightPreferredExecutionEdgeCount,
		Planned.WiresThroughNodes.Num(),
		TidyCrossings(Planned),
		VerdictText
	);
}

bool FK2GraphFormatter::FFormatRun::HasNonCommentInScope() const
{
	for (UEdGraphNode* Node : Scope)
	{
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>()) { return true; }
	}
	return false;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReplanAroundKeptSections(
	FTidySectionVerdicts& Verdicts, const int32 SectionCount
)
{
	const FString KeptDiagnostic = FString::Printf(
		TEXT("Tidy from Document: kept %d and pushed apart %d of %d subsection(s) in their authored place."),
		Verdicts.KeptSections,
		Verdicts.PushedSections,
		SectionCount
	);
	if (!HasNonCommentInScope())
	{
		FK2FormatResult KeptResult;
		KeptResult.Status = EK2FormatStatus::NoChanges;
		KeptResult.Message = TEXT("Every subsection already meets the Tidy checks; no graph state was changed.");
		KeptResult.Diagnostics.Add(KeptDiagnostic);
		KeptResult.Diagnostics.Append(Verdicts.Diagnostics);
		Result = KeptResult;
		return EStep::Finished;
	}
	TSet<UEdGraphNode*> RemainingScope;
	for (UEdGraphNode* Node : Scope)
	{
		if (Node != nullptr) { RemainingScope.Add(Node); }
	}
	FFormatRequest Replan = MakeRequest();
	Replan.Scope = &RemainingScope;
	Replan.TidyPinnedPositions = &Verdicts.Pinned;
	FK2FormatResult Replanned = FormatInternal(Replan);
	Replanned.Diagnostics.Insert(Verdicts.Diagnostics, 0);
	Replanned.Diagnostics.Insert(KeptDiagnostic, 0);
	Result = Replanned;
	return EStep::Finished;
}

FReadabilityRules FK2GraphFormatter::FFormatRun::ReadabilityRules() const
{
	return {
		Settings.K2RoutingPlanningWorkBudget,
		LayoutCellSize,
		bPreserveHumanLayout ? ELayoutIntent::PreserveHuman : ELayoutIntent::Canonical,
		WireCheckShapeOf(Style),
	};
}

FPhysicalWireNodeMetrics FK2GraphFormatter::FFormatRun::MeasurePhysicalWires(
	const TMap<UEdGraphNode*, FVector2D>& Positions, const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides
) const
{
	const FReadabilityRules Rules = ReadabilityRules();
	return MeasurePhysicalWireNodeIntersections(
		Graph, Geometry, Positions, Rules.WireCheckShape, Rules.WorkBudget, PlannedRouteOverrides
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::MeasureCandidate()
{
	const FReadabilityRules Rules = ReadabilityRules();
	OriginalReadability = MeasureReadability(
		{ ReadabilityNodeRecords, ReadabilityEdgeRecords, PinRecords, OriginalNodePositions },
		LimitsFor(Rules, EWirePaths::Current)
	);
	OriginalPhysicalWireNodes = MeasurePhysicalWires(OriginalNodePositions);
	ReadabilityContext.Emplace(
		FReadabilityEvaluationContext{
			ReadabilityNodeRecords,
			NodeRecords,
			ReadabilityEdgeRecords,
			PinRecords,
			OriginalNodePositions,
			OriginalReadability,
			Rules,
		}
	);
	CandidateEvaluation =
		EvaluateReadabilityCandidate((*ReadabilityContext), CandidateReadabilityPositions, EWirePaths::Planned);
	CandidateReadability = CandidateEvaluation.Metrics;
	ReadabilityRegression = CandidateEvaluation.Regression;
	CandidatePhysicalWireNodes = MeasurePhysicalWires(CandidateReadabilityPositions);
	if (const FString PhysicalRegression =
			FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, CandidatePhysicalWireNodes);
		!PhysicalRegression.IsEmpty())
	{
		ReadabilityRegression = PhysicalRegression;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportCandidateAnalysis()
{
	{
		TMap<const UEdGraphNode*, int32> PlannedComponents;
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			PlannedComponents.Add(PlannedNode.Node, PlannedNode.ComponentIndex);
		}
		if (FString Analysis = DescribeNewWireNodeHits(
				OriginalPhysicalWireNodes, CandidatePhysicalWireNodes, ExecutionRanks, PlannedComponents
			);
			!Analysis.IsEmpty())
		{
			Result.Diagnostics.Add(MoveTemp(Analysis));
		}
		if (CandidateReadability.BackwardDataDistance > OriginalReadability.BackwardDataDistance + LayoutCellSize)
		{
			TArray<TPair<double, FString>> Grown;
			for (const TPair<FString, double>& Edge : CandidateReadability.BackwardDataDistances)
			{
				const double Before = OriginalReadability.BackwardDataDistances.FindRef(Edge.Key);
				if (Edge.Value > Before + ReadabilityEpsilon) { Grown.Emplace(Edge.Value - Before, Edge.Key); }
			}
			Grown.Sort([](const TPair<double, FString>& A, const TPair<double, FString>& B) { return A.Key > B.Key; });
			TArray<FString> Lines;
			for (int32 Index = 0; Index < FMath::Min(4, Grown.Num()); ++Index)
			{
				Lines.Add(FString::Printf(TEXT("+%.0f %s"), Grown[Index].Key, *Grown[Index].Value));
			}
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Backward data analysis: distance %.0f->%.0f; largest growth %s"),
					OriginalReadability.BackwardDataDistance,
					CandidateReadability.BackwardDataDistance,
					*FString::Join(Lines, TEXT(" ; "))
				)
			);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportPrimaryRegression()
{
	bUsedConservativeFallback = false;
	if (!bPreserveHumanLayout && !ReadabilityRegression.IsEmpty())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("Report: compared with the authored graph, %s."), *ReadabilityRegression));
		ReadabilityRegression.Reset();
	}
	PrimaryReadabilityRegression = ReadabilityRegression;
	bPrimaryLayoutRejected = !PrimaryReadabilityRegression.IsEmpty();
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::TryConservativeFallback()
{
	if (!bPrimaryLayoutRejected) { return EStep::Continue; }
	const FFallbackShapeLimits ShapeLimits = BuildFallbackShapeLimits(
		NodeRecords, EdgeRecords, PinRecords, OriginalNodePositions, CandidateReadabilityPositions, LayoutCellSize
	);
	const FFallbackCommentGuard CommentGuard(MakeFallbackCommentInputs(), CollectFallbackComments(), OriginalNodePositions);
	const FConservativeFallbackResult Fallback = BuildConvergedConservativeFallback(
		(*ReadabilityContext),
		EdgeRecords,
		CandidateReadabilityPositions,
		[this](const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions)
		{ return RebuildFallbackPreferredPositions(AcceptedPositions); },
		[this, &ShapeLimits, &CommentGuard](const TMap<UEdGraphNode*, FVector2D>& Positions)
		{ return FindFallbackPhysicalRegression(ShapeLimits, CommentGuard, Positions); }
	);
	ApplyConservativeFallback(Fallback);
	return EStep::Continue;
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FK2GraphFormatter::FFormatRun::RebuildFallbackPreferredPositions(
	const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
) const
{
	const TOptional<K2Layout::FGraphSnapshot> RefinedSnapshot = SnapshotAtPositions(AcceptedPositions);
	if (!RefinedSnapshot.IsSet()) { return {}; }
	const K2Layout::FLayoutPlan RefinedPlan = K2Layout::BuildLayout(*RefinedSnapshot, LayoutSettings);
	if (RefinedPlan.HasErrors() || RefinedPlan.Nodes.Num() != RefinedSnapshot->Nodes.Num()) { return {}; }
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositions =
		PreferredPositionsFromPlan(RefinedPlan, AcceptedPositions);
	if (!PreferredPositions.IsSet()) { return {}; }
	const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
		BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, *PreferredPositions);
	for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
	{
		PreferredPositions->FindOrAdd(Alignment.Key) = Alignment.Value;
	}
	return PreferredPositions;
}

TOptional<K2Layout::FGraphSnapshot> FK2GraphFormatter::FFormatRun::SnapshotAtPositions(
	const TMap<UEdGraphNode*, FVector2D>& Positions
) const
{
	K2Layout::FGraphSnapshot Snapshot = LayoutSnapshot;
	for (K2Layout::FNodeSnapshot& Node : Snapshot.Nodes)
	{
		UEdGraphNode* const* GraphNode = NodesByKey.Find(Node.Key.Value);
		const FVector2D* Position = GraphNode != nullptr ? Positions.Find(*GraphNode) : nullptr;
		if (Position == nullptr) { return {}; }
		Node.OriginalPosition = *Position;
		Node.bHasOriginalPosition = true;
	}
	return Snapshot;
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FK2GraphFormatter::FFormatRun::PreferredPositionsFromPlan(
	const K2Layout::FLayoutPlan& Plan, const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions
) const
{
	TMap<UEdGraphNode*, FVector2D> PreferredPositions = AcceptedPositions;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : Plan.Nodes)
	{
		UEdGraphNode* const* GraphNode = NodesByKey.Find(PlannedNode.Node.Value);
		if (GraphNode == nullptr) { return {}; }
		if ((*GraphNode)->IsA<UK2Node_Knot>()) { continue; }
		PreferredPositions.FindOrAdd(*GraphNode) = FVector2D{
			static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X)),
			static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y)),
		};
	}
	return PreferredPositions;
}

FFallbackCommentInputs FK2GraphFormatter::FFormatRun::MakeFallbackCommentInputs() const
{
	TMap<const UEdGraphNode*, FVector2D> NodeSizes;
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		NodeSizes.Add(Node.Node, Node.Size);
	}
	return FFallbackCommentInputs{
		Graph,
		Geometry,
		ValidatedGeneratedKnots,
		MoveTemp(NodeSizes),
		static_cast<double>(Settings.K2CommentPadding),
		GridSize,
	};
}

TArray<FFallbackComment> FK2GraphFormatter::FFormatRun::CollectFallbackComments() const
{
	TArray<FFallbackComment> Comments;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get());
		if (Comment == nullptr) { continue; }
		FFallbackComment& Record = Comments.AddDefaulted_GetRef();
		Record.Comment = Comment;
		Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
		Record.Members = CollectFallbackCommentMembers(*Comment);
	}
	Comments.Sort(
		[](const FFallbackComment& Left, const FFallbackComment& Right)
		{
			const double LeftArea = Left.OriginalBounds.GetArea();
			const double RightArea = Right.OriginalBounds.GetArea();
			return LeftArea != RightArea ? LeftArea < RightArea : Left.Comment->GetName() < Right.Comment->GetName();
		}
	);
	return Comments;
}

TSet<const UEdGraphNode*> FK2GraphFormatter::FFormatRun::CollectFallbackCommentMembers(const UEdGraphNode_Comment& Comment) const
{
	TSet<const UEdGraphNode*> Members;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Candidate = Pointer.Get();
		if (Candidate != nullptr && !ValidatedGeneratedKnots.Contains(Candidate) && IsCommentMember(Comment, *Candidate))
		{
			Members.Add(Candidate);
		}
	}
	return Members;
}

FString FK2GraphFormatter::FFormatRun::FindFallbackPhysicalRegression(
	const FFallbackShapeLimits& ShapeLimits,
	const FFallbackCommentGuard& CommentGuard,
	const TMap<UEdGraphNode*, FVector2D>& Positions
) const
{
	if (FString ShapeRegression = FindFallbackShapeRegression(ShapeLimits, NodeRecords, EdgeRecords, PinRecords, Positions);
		!ShapeRegression.IsEmpty())
	{
		return ShapeRegression;
	}
	if (FString CommentRegression = CommentGuard.FindNewViolation(Positions); !CommentRegression.IsEmpty())
	{
		return CommentRegression;
	}
	return FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, MeasurePhysicalWires(Positions));
}

bool FK2GraphFormatter::FFormatRun::IsFallbackAdmissible(const FConservativeFallbackResult& Fallback) const
{ return !Style.bRequireStableResult || Fallback.bReachedFixedPoint; }

bool FK2GraphFormatter::FFormatRun::NeedsFallbackPhysicalCheck(const FConservativeFallbackResult& Fallback) const
{
	const bool bChangesWires = Fallback.MovedNodeCount > 0 || RoutesWires();
	return bChangesWires && !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback);
}

void FK2GraphFormatter::FFormatRun::ApplyConservativeFallback(const FConservativeFallbackResult& Fallback)
{
	Result.FallbackEvaluatedStepCount = Fallback.EvaluatedStepCount;
	FPhysicalWireNodeMetrics FallbackPhysicalWireNodes = OriginalPhysicalWireNodes;
	FString FallbackPhysicalRegression;
	if (NeedsFallbackPhysicalCheck(Fallback))
	{
		FallbackPhysicalWireNodes = MeasurePhysicalWires(Fallback.Positions);
		FallbackPhysicalRegression = FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, FallbackPhysicalWireNodes);
	}
	const bool bAcceptable = !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback)
						  && FallbackPhysicalRegression.IsEmpty();
	if (bAcceptable)
	{
		Result.ConservativeFallback = EK2FallbackOutcome::Adopted;
		AdoptConservativeFallback(Fallback, MoveTemp(FallbackPhysicalWireNodes));
		return;
	}
	Result.ConservativeFallback = RejectedFallbackOutcome(Fallback);
	ReportRejectedFallback(Fallback, FallbackPhysicalRegression);
}

void FK2GraphFormatter::FFormatRun::AdoptConservativeFallback(
	const FConservativeFallbackResult& Fallback, FPhysicalWireNodeMetrics FallbackPhysicalWireNodes
)
{
	bUsedConservativeFallback = true;
	for (TPair<UEdGraphNode*, FVector2D>& PlannedPosition : FinalNodePositions)
	{
		if (const FVector2D* FallbackPosition = Fallback.Positions.Find(PlannedPosition.Key))
		{
			PlannedPosition.Value = *FallbackPosition;
		}
	}
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		Edge.PlannedRouteWaypoints.Reset();
	}
	for (FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
	{
		Edge.PlannedRouteWaypoints.Reset();
	}
	CandidateReadabilityPositions = Fallback.Positions;
	CandidateReadability = Fallback.Readability;
	CandidatePhysicalWireNodes = MoveTemp(FallbackPhysicalWireNodes);
	ReadabilityRegression.Reset();
	ReportAdoptedFallback(Fallback);
}

void FK2GraphFormatter::FFormatRun::ReportAdoptedFallback(const FConservativeFallbackResult& Fallback)
{
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Primary layout was unsafe because %s; retained %d independently safe move(s)."),
			*PrimaryReadabilityRegression,
			Fallback.MovedNodeCount
		)
	);
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Accepted safety metrics: overlaps=%d->%d, wire-under-node=%d->%d, "
				"execution-crossings=%d->%d, data-crossings=%d->%d, measured-nodes=%d, "
				"measured-wires=%d, physical-wire-under-node=%d->%d, physical-wires=%d."
			),
			OriginalReadability.OverlapPairCount,
			CandidateReadability.OverlapPairCount,
			OriginalReadability.WiresThroughNodes.Num(),
			CandidateReadability.WiresThroughNodes.Num(),
			OriginalReadability.ExecutionWireCrossingCount,
			CandidateReadability.ExecutionWireCrossingCount,
			OriginalReadability.DataWireCrossingCount,
			CandidateReadability.DataWireCrossingCount,
			CandidateReadability.MeasuredNodeCount,
			CandidateReadability.MeasuredWirePathCount,
			OriginalPhysicalWireNodes.WiresThroughNodes.Num(),
			CandidatePhysicalWireNodes.WiresThroughNodes.Num(),
			CandidatePhysicalWireNodes.MeasuredWirePathCount
		)
	);
	Result.Diagnostics.Append(Fallback.Diagnostics);
}

void FK2GraphFormatter::FFormatRun::ReportRejectedFallback(
	const FConservativeFallbackResult& Fallback, const FString& FallbackPhysicalRegression
)
{
	if (!FallbackPhysicalRegression.IsEmpty())
	{
		Result.Diagnostics.Append(Fallback.Diagnostics);
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("The physical graph safety oracle rejected the conservative fallback because %s."), *FallbackPhysicalRegression
			)
		);
		return;
	}
	if (Fallback.Readability.bWorkBudgetExhausted)
	{
		Result.Diagnostics.Append(Fallback.Diagnostics);
		Result.Diagnostics.Add(
			TEXT("The conservative fallback ran out of work budget before it settled, so it was not applied.")
		);
		return;
	}
	if (IsFallbackAdmissible(Fallback)) { return; }
	Result.Diagnostics.Append(Fallback.Diagnostics);
	Result.Diagnostics.Add(
		TEXT("The project style requires a one-click fixed point, so the unstable partial layout was not applied.")
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RejectUnsafeLayout()
{
	if (!ReadabilityRegression.IsEmpty() && !RoutesWires())
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.bSafetyRejected = true;
		Result.Message = TEXT("The readability safety gate kept the authored graph unchanged.");
		Result.Diagnostics.Add(FString::Printf(TEXT("Rejected layout because %s."), *ReadabilityRegression));
		const FString NewCrossingPair =
			FindFirstNewKey(CandidateReadability.ExecutionWireCrossings, OriginalReadability.ExecutionWireCrossings);
		if (!NewCrossingPair.IsEmpty())
		{
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("First new execution-wire crossing: %s."),
					*DescribeCrossingPair(NewCrossingPair, ReadabilityEdgeRecords)
				)
			);
		}
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectNodeChanges()
{
	NodeChanges.Reset();
	for (const TPair<UEdGraphNode*, FVector2D>& PlannedPosition : FinalNodePositions)
	{
		UEdGraphNode* Node = PlannedPosition.Key;
		if (Node != nullptr
			&& (Node->NodePosX != FMath::RoundToInt(PlannedPosition.Value.X)
				|| Node->NodePosY != FMath::RoundToInt(PlannedPosition.Value.Y)))
		{
			NodeChanges.Add({ Node, PlannedPosition.Value });
		}
	}
	NodeChanges.Sort([this](const FNodePositionChange& Left, const FNodePositionChange& Right)
					 { return MakeStableNodeKey(Graph, *Left.Node) < MakeStableNodeKey(Graph, *Right.Node); });
	return EStep::Continue;
}

// WHY: in a partial selection an unselected comment keeps its rectangle, even when it encloses selected nodes;
// ReportMembersLeavingUnselectedComments names each selected member that ends outside it. Comments inside a
// selected comment count as selected.
FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectAffectedComments()
{
	const ECommentReach Reach = bFormatsWholeGraph ? ECommentReach::Ancestors : ECommentReach::Descendants;
	TSet<UEdGraphNode*> AffectedNodes = Scope;
	bool bDiscoveredComment = false;
	do
	{
		bDiscoveredComment = false;
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNodePointer.Get());
			if (Comment == nullptr || AffectedComments.Contains(Comment)) { continue; }
			if (!Scope.Contains(Comment) && !IsReachedFromAffected(*Comment, AffectedNodes, Reach)) { continue; }

			AffectedComments.Add(Comment);
			AffectedNodes.Add(Comment);
			bDiscoveredComment = true;
		}
	}
	while (bDiscoveredComment);
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::IsReachedFromAffected(
	const UEdGraphNode_Comment& Comment, const TSet<UEdGraphNode*>& AffectedNodes, const ECommentReach Reach
) const
{
	if (Reach == ECommentReach::Descendants)
	{
		for (const UEdGraphNode_Comment* Affected : AffectedComments)
		{
			if (IsCommentMember(*Affected, Comment)) { return true; }
		}
		return false;
	}
	for (const UEdGraphNode* AffectedNode : AffectedNodes)
	{
		if (AffectedNode != nullptr && IsCommentMember(Comment, *AffectedNode)) { return true; }
	}
	return false;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildCommentRecords()
{
	CommentRecords.Reserve(AffectedComments.Num());
	for (UEdGraphNode_Comment* Comment : AffectedComments)
	{
		FCommentRecord& Record = CommentRecords.AddDefaulted_GetRef();
		Record.Comment = Comment;
		Record.Key = MakeStableNodeKey(Graph, *Comment);
		Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
	}
	CommentRecords.Sort([](const FCommentRecord& Left, const FCommentRecord& Right) { return Left.Key < Right.Key; });
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		CommentRecordIndices.Add(CommentRecords[CommentIndex].Comment, CommentIndex);
	}
	for (FCommentRecord& CommentRecord : CommentRecords)
	{
		TSet<UEdGraphNode*> MemberSet;
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode* Candidate = GraphNodePointer.Get();
			if (Candidate != nullptr && !ValidatedGeneratedKnots.Contains(Candidate)
				&& IsOriginalCommentMember(Graph, Geometry, *CommentRecord.Comment, *Candidate))
			{
				MemberSet.Add(Candidate);
			}
		}
		CommentRecord.Members = MemberSet.Array();
		CommentRecord.Members.Sort([this](const UEdGraphNode& Left, const UEdGraphNode& Right)
								   { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanCommentBounds()
{
	bKeepAuthoredFrames = TidyPinnedPositions != nullptr && !TidyPinnedPositions->IsEmpty()
					   && CVarPreserveLayoutKeepsCommentEdges.GetValueOnGameThread() != 0;
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		ComputeCommentBounds(CommentIndex);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::SplitComments()
{
	if (bPreserveHumanLayout) { return EStep::Continue; }
	const FSplitCandidates Candidates = CollectSplitCandidates();
	FSplitCoverage SplitCoverage;
	for (FCommentRecord& Record : CommentRecords)
	{
		TOptional<FCommentClusters> Clusters = SplitRecord(Record, Candidates);
		if (Clusters.IsSet()) { ApplyCommentSplit(Record, MoveTemp(Clusters.GetValue()), SplitCoverage); }
	}
	RefitCommentsAroundSplits(SplitCoverage);
	return EStep::Continue;
}

FBox2D FK2GraphFormatter::FFormatRun::PlannedNodeBox(const UEdGraphNode& Node) const
{
	const FVector2D* Position = FinalNodePositions.Find(&Node);
	const FVector2D* Size = PlannedNodeSizes.Find(&Node);
	return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
												  : ResolveCurrentNodeBounds(Node, Geometry);
}

FK2GraphFormatter::FFormatRun::FSplitCandidates FK2GraphFormatter::FFormatRun::CollectSplitCandidates() const
{
	FSplitCandidates Candidates;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Candidate = Pointer.Get();
		if (Candidate == nullptr) { continue; }
		Candidates.Indices.Add(Candidate, Candidates.Nodes.Add(Candidate));
		Candidates.Boxes.Add(PlannedNodeBox(*Candidate));
		const bool bCounted = !Candidate->IsA<UEdGraphNode_Comment>() && !ValidatedGeneratedKnots.Contains(Candidate);
		Candidates.Counted.Add(bCounted ? EEnclosureCounting::Count : EEnclosureCounting::Ignore);
	}
	return Candidates;
}

TOptional<FK2GraphFormatter::FFormatRun::FCommentClusters> FK2GraphFormatter::FFormatRun::SplitRecord(
	const FCommentRecord& Record, const FSplitCandidates& Candidates
) const
{
	if (Record.Members.Num() < 2 || Record.KeptBlockShift.IsSet() || !IsSplittableRecord(Record, Candidates))
	{
		return {};
	}
	const TArray<TArray<int32>> Slices = SplitCommentSlices(
		Candidates.Boxes, Candidates.Counted, MemberIndicesOf(Record, Candidates), CommentFrameSpacing()
	);
	if (Slices.Num() < 2) { return {}; }
	FCommentClusters Clusters = ClustersOfSlices(Slices, Candidates.Nodes);
	Clusters.WholeEnclosed = CountEnclosedNonMembers(SnapToGrid(Record.PlannedBounds), Record.Members);
	if (Clusters.SplitEnclosed >= Clusters.WholeEnclosed) { return {}; }
	return Clusters;
}

bool FK2GraphFormatter::FFormatRun::IsSplittableRecord(const FCommentRecord& Record, const FSplitCandidates& Candidates) const
{
	return !Record.Members.ContainsByPredicate(
		[this, &Candidates](const UEdGraphNode* Member)
		{
			return Member->IsA<UEdGraphNode_Comment>() || !FinalNodePositions.Contains(Member)
				|| !Candidates.Indices.Contains(Member);
		}
	);
}

TArray<int32> FK2GraphFormatter::FFormatRun::MemberIndicesOf(const FCommentRecord& Record, const FSplitCandidates& Candidates)
{
	TArray<int32> Indices;
	for (const UEdGraphNode* Member : Record.Members)
	{
		Indices.Add(Candidates.Indices.FindChecked(Member));
	}
	return Indices;
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::ClustersOfSlices(
	const TConstArrayView<TArray<int32>> Slices, const TConstArrayView<UEdGraphNode*> Nodes
) const
{
	const double Padding = static_cast<double>(Settings.K2CommentPadding);
	FCommentClusters Clusters;
	for (const TArray<int32>& Slice : Slices)
	{
		TArray<UEdGraphNode*>& Cluster = Clusters.Members.AddDefaulted_GetRef();
		for (const int32 Index : Slice)
		{
			Cluster.Add(Nodes[Index]);
		}
		Clusters.Bounds.Add(SnapToGrid(InflateBox(ContentOf(Cluster), Padding)));
		Clusters.SplitEnclosed += CountEnclosedNonMembers(Clusters.Bounds.Last(), Cluster);
	}
	return Clusters;
}

FBox2D FK2GraphFormatter::FFormatRun::ContentOf(const TConstArrayView<UEdGraphNode*> Members) const
{
	FBox2D Content(EForceInit::ForceInit);
	for (const UEdGraphNode* Member : Members)
	{
		Content += PlannedNodeBox(*Member);
	}
	return Content;
}

int32 FK2GraphFormatter::FFormatRun::CountEnclosedNonMembers(const FBox2D& Bounds, const TArray<UEdGraphNode*>& Members) const
{
	int32 Count = 0;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		const UEdGraphNode* Candidate = Pointer.Get();
		if (Candidate == nullptr || Candidate->IsA<UEdGraphNode_Comment>()
			|| ValidatedGeneratedKnots.Contains(Candidate) || Members.Contains(Candidate))
		{
			continue;
		}
		Count += StrictlyContains(Bounds, PlannedNodeBox(*Candidate)) ? 1 : 0;
	}
	return Count;
}

void FK2GraphFormatter::FFormatRun::ApplyCommentSplit(FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage)
{
	if (Style.bCommentSplitSkipsRerouteOnlyParts)
	{
		Clusters = DropRerouteOnlyClusters(Record, MoveTemp(Clusters), SplitCoverage);
	}
	SplitCoverage.FindOrAdd(Record.Comment, Record.PlannedBounds);
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment split: '%s' became %d comments, one per slice of its members (%d enclosed non-members -> %d)."),
			*Record.Comment->GetName(),
			Clusters.Members.Num(),
			Clusters.WholeEnclosed,
			Clusters.SplitEnclosed
		)
	);
	Record.Members = Clusters.Members[0];
	Record.PlannedBounds = Clusters.Bounds[0];
	AddCommentSplits(Record.Comment, Clusters);
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::DropRerouteOnlyClusters(
	const FCommentRecord& Record, FCommentClusters Clusters, FSplitCoverage& SplitCoverage
)
{
	FCommentClusters Kept = WithoutRerouteOnlyClusters(Clusters);
	if (Kept.Members.IsEmpty() || Kept.Members.Num() >= Clusters.Members.Num()) { return Clusters; }
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Comment split: '%s' dropped %d slice(s) that held only reroutes."),
			*Record.Comment->GetName(),
			Clusters.Members.Num() - Kept.Members.Num()
		)
	);
	MembershipRewrites.Add(Record.Comment);
	FBox2D KeptContent(EForceInit::ForceInit);
	for (const TArray<UEdGraphNode*>& Cluster : Kept.Members)
	{
		KeptContent += ContentOf(Cluster);
	}
	SplitCoverage.Add(Record.Comment, InflateBox(KeptContent, static_cast<double>(Settings.K2CommentPadding)));
	return Kept;
}

FK2GraphFormatter::FFormatRun::FCommentClusters FK2GraphFormatter::FFormatRun::WithoutRerouteOnlyClusters(
	const FCommentClusters& Clusters
)
{
	FCommentClusters Kept;
	Kept.SplitEnclosed = Clusters.SplitEnclosed;
	Kept.WholeEnclosed = Clusters.WholeEnclosed;
	for (int32 Index = 0; Index < Clusters.Members.Num(); ++Index)
	{
		const bool bOnlyReroutes =
			Algo::AllOf(Clusters.Members[Index], [](const UEdGraphNode* Member) { return Member->IsA<UK2Node_Knot>(); });
		if (bOnlyReroutes) { continue; }
		Kept.Members.Add(Clusters.Members[Index]);
		Kept.Bounds.Add(Clusters.Bounds[Index]);
	}
	return Kept;
}

void FK2GraphFormatter::FFormatRun::AddCommentSplits(UEdGraphNode_Comment* Source, const FCommentClusters& Clusters)
{
	for (int32 Index = 1; Index < Clusters.Members.Num(); ++Index)
	{
		FCommentSplit& Split = CommentSplits.Emplace_GetRef();
		Split.Source = Source;
		Split.Members = Clusters.Members[Index];
		Split.Bounds = Clusters.Bounds[Index];
		Split.Name = MakeUniqueObjectName(&Graph, UEdGraphNode_Comment::StaticClass());
	}
}

void FK2GraphFormatter::FFormatRun::RefitCommentsAroundSplits(const FSplitCoverage& SplitCoverage)
{
	TSet<const UEdGraphNode*> Resized;
	for (const UEdGraphNode_Comment* Comment : MembershipRewrites)
	{
		Resized.Add(Comment);
	}
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		if (Resized.IsEmpty()) { break; }
		FCommentRecord& Record = CommentRecords[CommentIndex];
		if (!NeedsRefit(Record, Resized, SplitCoverage)) { continue; }
		const FBox2D Content = RefitContent(Record, SplitCoverage);
		if (!Content.bIsValid) { continue; }
		Record.PlannedBounds = InflateBox(Content, static_cast<double>(Settings.K2CommentPadding));
		Resized.Add(Record.Comment);
	}
}

bool FK2GraphFormatter::FFormatRun::NeedsRefit(
	const FCommentRecord& Record, const TSet<const UEdGraphNode*>& Resized, const FSplitCoverage& SplitCoverage
)
{
	return !SplitCoverage.Contains(Record.Comment) && !Record.KeptBlockShift.IsSet()
		&& Record.Members.ContainsByPredicate([&Resized](const UEdGraphNode* Member) { return Resized.Contains(Member); });
}

FBox2D FK2GraphFormatter::FFormatRun::RefitContent(const FCommentRecord& Record, const FSplitCoverage& SplitCoverage) const
{
	FBox2D Content(EForceInit::ForceInit);
	for (const UEdGraphNode* Member : Record.Members)
	{
		Content += MemberCoverage(*Member, SplitCoverage);
	}
	return Content;
}

FBox2D FK2GraphFormatter::FFormatRun::MemberCoverage(const UEdGraphNode& Member, const FSplitCoverage& SplitCoverage) const
{
	const UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(&Member);
	if (MemberComment == nullptr) { return PlannedNodeBox(Member); }
	if (const FBox2D* Coverage = SplitCoverage.Find(MemberComment)) { return *Coverage; }
	if (const int32* MemberIndex = CommentRecordIndices.Find(MemberComment))
	{
		return CommentRecords[*MemberIndex].PlannedBounds;
	}
	return PlannedNodeBox(Member);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectCommentChanges()
{
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		FCommentRecord& Record = CommentRecords[CommentIndex];
		if (!Record.KeptBlockShift.IsSet())
		{
			Record.PlannedBounds.Min.X = FMath::FloorToDouble(Record.PlannedBounds.Min.X / GridSize) * GridSize;
			Record.PlannedBounds.Min.Y = FMath::FloorToDouble(Record.PlannedBounds.Min.Y / GridSize) * GridSize;
			Record.PlannedBounds.Max.X = FMath::CeilToDouble(Record.PlannedBounds.Max.X / GridSize) * GridSize;
			Record.PlannedBounds.Max.Y = FMath::CeilToDouble(Record.PlannedBounds.Max.Y / GridSize) * GridSize;
		}
		const bool bPositionChanged = Record.Comment->NodePosX != FMath::RoundToInt(Record.PlannedBounds.Min.X)
								   || Record.Comment->NodePosY != FMath::RoundToInt(Record.PlannedBounds.Min.Y);
		const bool bSizeChanged = Record.Comment->NodeWidth != FMath::RoundToInt(Record.PlannedBounds.GetSize().X)
							   || Record.Comment->NodeHeight != FMath::RoundToInt(Record.PlannedBounds.GetSize().Y);
		if (bPositionChanged || bSizeChanged) { CommentChanges.Add({ Record.Comment, Record.PlannedBounds }); }
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::GrowCommentsAroundEnclosed()
{
	CommentPadding = static_cast<double>(Settings.K2CommentPadding);
	if (Style.bNestedCommentsGrowParents)
	{
		TArray<int32> AbsorbOrder = CommentApplicationOrder;
		for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
		{
			AbsorbOrder.AddUnique(CommentIndex);
		}
		for (const int32 CommentIndex : AbsorbOrder)
		{
			FCommentRecord& Record = CommentRecords[CommentIndex];
			for (const UEdGraphNode* Member : Record.Members)
			{
				const UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(Member);
				const int32* MemberIndex = MemberComment != nullptr ? CommentRecordIndices.Find(MemberComment) : nullptr;
				if (MemberIndex != nullptr && *MemberIndex != CommentIndex)
				{
					Record.PlannedBounds = Record.KeptBlockShift.IsSet()
											 ? Record.PlannedBounds + CommentRecords[*MemberIndex].PlannedBounds
											 : SnapToGrid(
												   Record.PlannedBounds
												   + InflateBox(CommentRecords[*MemberIndex].PlannedBounds, CommentPadding)
											   );
				}
			}
			AbsorbEnclosed(Record.Comment, Record.Members, Record.PlannedBounds, Record.NonMembers);
		}
	}
	else
	{
		for (FCommentRecord& Record : CommentRecords)
		{
			AbsorbEnclosed(Record.Comment, Record.Members, Record.PlannedBounds, Record.NonMembers);
		}
	}
	for (FCommentSplit& Split : CommentSplits)
	{
		AbsorbEnclosed(nullptr, Split.Members, Split.Bounds, Split.NonMembers);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RepeatForAbsorbedMembers()
{
	constexpr int32 MaximumMembershipPasses = 4;
	if (MembershipPass < MaximumMembershipPasses)
	{
		FAbsorbedCommentMembers NextAbsorbed = AbsorbedMembers;
		bool bAbsorbedNew = false;
		const auto AddAbsorbed = [&](const UEdGraphNode* Comment, const TArray<const UEdGraphNode*>& NonMembers)
		{
			for (const UEdGraphNode* NonMember : NonMembers)
			{
				bool bAlreadyAbsorbed = false;
				NextAbsorbed.FindOrAdd(Comment).Add(NonMember, &bAlreadyAbsorbed);
				bAbsorbedNew |= !bAlreadyAbsorbed;
			}
		};
		for (const FCommentRecord& Record : CommentRecords)
		{
			AddAbsorbed(Record.Comment, Record.NonMembers);
		}
		for (const FCommentSplit& Split : CommentSplits)
		{
			AddAbsorbed(Split.Source, Split.NonMembers);
		}
		if (bAbsorbedNew)
		{
			FFormatRequest Next = MakeRequest();
			Next.AbsorbedMembers = &NextAbsorbed;
			Next.MembershipPass = MembershipPass + 1;
			Result = FormatInternal(Next);
			return EStep::Finished;
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportCommentGrowth()
{
	{
		TArray<FString> GrowthDiagnostics;
		for (const TPair<const UEdGraphNode*, TSet<const UEdGraphNode*>>& Absorbed : AbsorbedMembers)
		{
			for (const UEdGraphNode* Node : Absorbed.Value)
			{
				GrowthDiagnostics.Add(
					FString::Printf(
						TEXT("Comment growth: comment '%s' now encloses '%s', which was outside it before this format."),
						*Absorbed.Key->GetName(),
						*Node->GetName()
					)
				);
			}
		}
		GrowthDiagnostics.Sort();
		Result.Diagnostics.Append(GrowthDiagnostics);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RecollectCommentChanges()
{
	CommentChanges.Reset();
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		const FCommentRecord& Record = CommentRecords[CommentIndex];
		const FIntRect Current(
			Record.Comment->NodePosX,
			Record.Comment->NodePosY,
			Record.Comment->NodePosX + Record.Comment->NodeWidth,
			Record.Comment->NodePosY + Record.Comment->NodeHeight
		);
		const FIntRect Planned(
			FMath::RoundToInt(Record.PlannedBounds.Min.X),
			FMath::RoundToInt(Record.PlannedBounds.Min.Y),
			FMath::RoundToInt(Record.PlannedBounds.Max.X),
			FMath::RoundToInt(Record.PlannedBounds.Max.Y)
		);
		if (Current != Planned) { CommentChanges.Add({ Record.Comment, Record.PlannedBounds }); }
	}
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
TSet<const UEdGraphNode*> RecordedNodesOf(const FCommentRecord& Record)
{
	TSet<const UEdGraphNode*> Recorded;
	for (const UEdGraphNode* Member : Record.Members)
	{
		Recorded.Add(Member);
	}
	for (const UEdGraphNode* NonMember : Record.NonMembers)
	{
		Recorded.Add(NonMember);
	}
	return Recorded;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReportEnclosedNonMembers()
{
	for (const FCommentRecord& Record : CommentRecords)
	{
		ReportUnabsorbedNonMembers(*Record.Comment, Record.Comment->GetName(), Record.NonMembers);
		ReportPartialCommentOverlaps(Record);
	}
	for (const FCommentSplit& Split : CommentSplits)
	{
		ReportUnabsorbedNonMembers(*Split.Source, Split.Name.ToString(), Split.NonMembers);
	}
	if (!bFormatsWholeGraph) { ReportMembersLeavingUnselectedComments(); }
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::ReportMembersLeavingUnselectedComments()
{
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get());
		if (Comment != nullptr && !AffectedComments.Contains(Comment)) { ReportMembersLeaving(*Comment); }
	}
}

void FK2GraphFormatter::FFormatRun::ReportMembersLeaving(const UEdGraphNode_Comment& Comment)
{
	const FBox2D Bounds = ResolveCurrentNodeBounds(Comment, Geometry);
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Member = Pointer.Get();
		if (Member == nullptr || !Scope.Contains(Member) || !IsOriginalCommentMember(Graph, Geometry, Comment, *Member))
		{
			continue;
		}
		if (StrictlyContains(Bounds, FinalBounds(*Member))) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: selected '%s' leaves unselected comment '%s'; the comment is not resized."),
				*Member->GetName(),
				*Comment.GetName()
			)
		);
	}
}

bool FK2GraphFormatter::FFormatRun::WasAbsorbedInto(const UEdGraphNode& Comment, const UEdGraphNode& Node) const
{
	const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(&Comment);
	return Absorbed != nullptr && Absorbed->Contains(&Node);
}

void FK2GraphFormatter::FFormatRun::ReportUnabsorbedNonMembers(
	const UEdGraphNode& Comment, const FString& CommentName, const TArray<const UEdGraphNode*>& NonMembers
)
{
	for (const UEdGraphNode* NonMember : NonMembers)
	{
		if (WasAbsorbedInto(Comment, *NonMember)) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: comment '%s' encloses non-member '%s'; a later format reads it as a member."),
				*CommentName,
				*NonMember->GetName()
			)
		);
	}
}

void FK2GraphFormatter::FFormatRun::ReportPartialCommentOverlaps(const FCommentRecord& Record)
{
	const TSet<const UEdGraphNode*> Recorded = RecordedNodesOf(Record);
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Other = Cast<UEdGraphNode_Comment>(GraphNodePointer.Get());
		if (Other == nullptr || Other == Record.Comment || Recorded.Contains(Other)) { continue; }
		if (!IsUnreportedPartialOverlap(Record, *Other)) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("C1: comment '%s' partly overlaps comment '%s'."), *Record.Comment->GetName(), *Other->GetName()
			)
		);
	}
}

bool FK2GraphFormatter::FFormatRun::IsUnreportedPartialOverlap(const FCommentRecord& Record, const UEdGraphNode_Comment& Other) const
{
	const FBox2D OtherBounds = FinalBounds(Other);
	const bool bPlannedNested = StrictlyContains(OtherBounds, Record.PlannedBounds);
	const bool bReportedByOther = CommentRecordIndices.Contains(&Other) && Other.GetName() < Record.Comment->GetName();
	return Record.PlannedBounds.Intersect(OtherBounds) && !bPlannedNested && !bReportedByOther;
}
}
