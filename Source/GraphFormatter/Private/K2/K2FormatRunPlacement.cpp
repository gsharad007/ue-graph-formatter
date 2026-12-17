// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
namespace
{
[[nodiscard]]
FVector2D PlannedTopLeftOf(const K2Layout::FLayoutPlan& Plan)
{
	FVector2D TopLeft(DBL_MAX, DBL_MAX);
	for (const K2Layout::FPlannedNodePosition& PlannedNode : Plan.Nodes)
	{
		TopLeft.X = FMath::Min(TopLeft.X, PlannedNode.Position.X);
		TopLeft.Y = FMath::Min(TopLeft.Y, PlannedNode.Position.Y);
	}
	return TopLeft;
}

[[nodiscard]]
bool IsEarlierRoot(const FAdapterNodeRecord& Record, const FAdapterNodeRecord* Current)
{
	if (Current == nullptr) { return true; }
	const FVector2D& Position = Record.OriginalPosition;
	const FVector2D& CurrentPosition = Current->OriginalPosition;
	return Position.Y < CurrentPosition.Y
		|| (Position.Y == CurrentPosition.Y
			&& (Position.X < CurrentPosition.X || (Position.X == CurrentPosition.X && Record.Key < Current->Key)));
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ChooseLayoutAnchor()
{
	const FLayoutAnchors Anchors = CanonicalAnchors();
	bFormatsWholeGraph = ScopeCoversWholeGraph();
	const bool bAnchorAtGraphOrigin = Style.bStartAtGraphOrigin && bFormatsWholeGraph && !bTidyFromDocument;
	AnchorOffset = bPreserveHumanLayout || bAnchorAtGraphOrigin ? FVector2D::ZeroVector
																: Anchors.Authored - Anchors.Planned;
	return EStep::Continue;
}

FVector2D FK2GraphFormatter::FFormatRun::AuthoredTopLeft() const
{
	FVector2D TopLeft(DBL_MAX, DBL_MAX);
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		TopLeft.X = FMath::Min(TopLeft.X, Node.OriginalPosition.X);
		TopLeft.Y = FMath::Min(TopLeft.Y, Node.OriginalPosition.Y);
	}
	if (bPreserveHumanLayout) { return TopLeft; }
	return FVector2D(FMath::GridSnap(TopLeft.X, LayoutCellSize), FMath::GridSnap(TopLeft.Y, LayoutCellSize));
}

const FAdapterNodeRecord* FK2GraphFormatter::FFormatRun::RecordForPlannedNode(const K2Layout::FPlannedNodePosition& PlannedNode) const
{
	UEdGraphNode* const* Node = NodesByKey.Find(PlannedNode.Node.Value);
	const int32* RecordIndex = Node != nullptr ? NodeRecordIndices.Find(*Node) : nullptr;
	return RecordIndex != nullptr ? &NodeRecords[*RecordIndex] : nullptr;
}

FK2GraphFormatter::FFormatRun::FLayoutAnchors FK2GraphFormatter::FFormatRun::CanonicalAnchors() const
{
	FLayoutAnchors Anchors{ AuthoredTopLeft(), PlannedTopLeftOf(LayoutPlan) };
	const FAdapterNodeRecord* FirstRootRecord = nullptr;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : LayoutPlan.Nodes)
	{
		if (PlannedNode.ExecutionRank != 0) { continue; }
		const FAdapterNodeRecord* Record = RecordForPlannedNode(PlannedNode);
		if (Record == nullptr || !IsEarlierRoot(*Record, FirstRootRecord)) { continue; }
		FirstRootRecord = Record;
		Anchors.Authored = FVector2D{
			FMath::GridSnap(Record->OriginalPosition.X, LayoutCellSize),
			FMath::GridSnap(Record->OriginalPosition.Y, LayoutCellSize),
		};
		Anchors.Planned = PlannedNode.Position;
	}
	return Anchors;
}

bool FK2GraphFormatter::FFormatRun::ScopeCoversWholeGraph() const
{
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>() && !FK2RerouteRouter::IsGeneratedRerouteNode(Node)
			&& !Scope.Contains(Node))
		{
			return false;
		}
	}
	return true;
}

namespace
{
constexpr int32 DetachedComponentKeyBase = 1000000;

[[nodiscard]]
int32 RawTidyComponent(const K2Layout::FPlannedNodePosition& LayoutNode, const int32 PlannedIndex)
{ return LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : DetachedComponentKeyBase + PlannedIndex; }

[[nodiscard]]
bool HasAnyLinkedPin(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin)
										 { return Pin != nullptr && !Pin->LinkedTo.IsEmpty(); });
}

[[nodiscard]]
bool IsUnwiredLoneNode(const UEdGraphNode& Node, const int32 ComponentSize)
{ return ComponentSize == 1 && !Node.IsA<UK2Node_Knot>() && !HasAnyLinkedPin(Node); }

[[nodiscard]]
double MedianOf(TArray<double>& Values)
{
	Values.Sort();
	const int32 Middle = Values.Num() / 2;
	return Values.Num() % 2 == 1 ? Values[Middle] : 0.5 * (Values[Middle - 1] + Values[Middle]);
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::JoinTidyLoneNodes()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	const FRawTidyComponents Raw = CollectRawTidyComponents();
	for (const TPair<UEdGraphNode*, int32>& Lone : Raw.ByNode)
	{
		if (!IsUnwiredLoneNode(*Lone.Key, Raw.Sizes.FindChecked(Lone.Value))) { continue; }
		const TSet<int32> Hosts = CommentHostsOf(*Lone.Key, Lone.Value, Raw);
		if (Hosts.Num() == 1) { TidyComponentJoins.Add(Lone.Value, *Hosts.CreateConstIterator()); }
	}
	return EStep::Continue;
}

FRawTidyComponents FK2GraphFormatter::FFormatRun::CollectRawTidyComponents() const
{
	FRawTidyComponents Raw;
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		UEdGraphNode* const* Node = NodesByKey.Find(LayoutNode.Node.Value);
		if (Node == nullptr || *Node == nullptr) { continue; }
		const int32 Component = RawTidyComponent(LayoutNode, PlannedIndex);
		Raw.ByNode.Add(*Node, Component);
		++Raw.Sizes.FindOrAdd(Component);
	}
	return Raw;
}

TSet<int32> FK2GraphFormatter::FFormatRun::CommentHostsOf(
	const UEdGraphNode& Lone, const int32 LoneComponent, const FRawTidyComponents& Raw
) const
{
	TSet<int32> Hosts;
	for (const TObjectPtr<UEdGraphNode>& GraphNode : Graph.Nodes)
	{
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode.Get());
		if (Comment == nullptr || !IsCommentMember(*Comment, Lone)) { continue; }
		for (const TPair<UEdGraphNode*, int32>& Member : Raw.ByNode)
		{
			if (Member.Value != LoneComponent && !Member.Key->IsA<UK2Node_Knot>()
				&& Raw.Sizes.FindChecked(Member.Value) > 1 && IsCommentMember(*Comment, *Member.Key))
			{
				Hosts.Add(Member.Value);
			}
		}
	}
	return Hosts;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ComputeTidyOffsets()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	FTidyOffsetSamples Samples = CollectTidyOffsetSamples();
	StoreTidyComponentOffsets(Samples);
	return EStep::Continue;
}

FTidyOffsetSamples FK2GraphFormatter::FFormatRun::CollectTidyOffsetSamples()
{
	FTidyOffsetSamples Samples;
	TMap<int32, const FAdapterNodeRecord*> StartRecords;
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		const FAdapterNodeRecord* Record = RecordForPlannedNode(LayoutNode);
		if (Record == nullptr) { continue; }
		const int32 Component = TidyComponentOf(LayoutNode, PlannedIndex);
		const FVector2D Offset = Record->OriginalPosition - LayoutNode.Position;
		Samples.X.FindOrAdd(Component).Add(Offset.X);
		Samples.Y.FindOrAdd(Component).Add(Offset.Y);
		ExtendAuthoredTopLeft(Component, Record->OriginalPosition);
		if (!IsUnjoinedTidyRoot(LayoutNode, PlannedIndex, *Record)) { continue; }
		const FAdapterNodeRecord*& Start = StartRecords.FindOrAdd(Component, nullptr);
		if (!IsEarlierRoot(*Record, Start)) { continue; }
		Start = Record;
		TidyComponentStarts.Add(Component, Record->Node);
		TidyComponentStartOffsets.Add(Component, Offset);
	}
	return Samples;
}

void FK2GraphFormatter::FFormatRun::ExtendAuthoredTopLeft(const int32 Component, const FVector2D& Position)
{
	FVector2D& TopLeft = TidyComponentAuthoredTopLeft.FindOrAdd(Component, Position);
	TopLeft = FVector2D(FMath::Min(TopLeft.X, Position.X), FMath::Min(TopLeft.Y, Position.Y));
}

bool FK2GraphFormatter::FFormatRun::IsUnjoinedTidyRoot(
	const K2Layout::FPlannedNodePosition& LayoutNode, const int32 PlannedIndex, const FAdapterNodeRecord& Record
) const
{
	const bool bJoined = TidyComponentOf(LayoutNode, PlannedIndex) != RawTidyComponent(LayoutNode, PlannedIndex);
	return LayoutNode.ExecutionRank == 0 && !Record.Node->IsA<UK2Node_Knot>() && !bJoined;
}

void FK2GraphFormatter::FFormatRun::StoreTidyComponentOffsets(FTidyOffsetSamples& Samples)
{
	for (TPair<int32, TArray<double>>& Pair : Samples.X)
	{
		const FVector2D* StartOffset = TidyComponentStartOffsets.Find(Pair.Key);
		const FVector2D Offset = StartOffset != nullptr
								   ? *StartOffset
								   : FVector2D(MedianOf(Pair.Value), MedianOf(Samples.Y.FindChecked(Pair.Key)));
		TidyComponentOffsets.Add(
			Pair.Key, FVector2D(FMath::GridSnap(Offset.X, LayoutCellSize), FMath::GridSnap(Offset.Y, LayoutCellSize))
		);
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceLayoutNodes()
{
	PlannedNodes.Reserve(LayoutPlan.Nodes.Num());
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		UEdGraphNode* const* NodePointer = NodesByKey.Find(LayoutNode.Node.Value);
		if (NodePointer == nullptr)
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("The K2 layout core returned an unknown stable node key.");
			return EStep::Finished;
		}
		UEdGraphNode* Node = *NodePointer;
		const FAdapterNodeRecord& AdapterNode = NodeRecords[*NodeRecordIndices.Find(Node)];

		FPlannedAdapterNode& PlannedNode = PlannedNodes.AddDefaulted_GetRef();
		PlannedNode.Node = Node;
		PlannedNode.bPreserveAuthoredRerouteChannel = bPreserveHumanLayout && Node->IsA<UK2Node_Knot>();
		const int32 PlannedComponent = TidyComponentOf(LayoutNode, PlannedIndex);
		const FVector2D* TidyOffset = TidyComponentOffsets.Find(PlannedComponent);
		const FVector2D* TidyPinned = TidyPinnedPositions != nullptr ? TidyPinnedPositions->Find(Node) : nullptr;
		PlannedNode.Position = PlannedNode.bPreserveAuthoredRerouteChannel ? AdapterNode.OriginalPosition
							 : TidyPinned != nullptr
								 ? *TidyPinned
								 : LayoutNode.Position + (TidyOffset != nullptr ? *TidyOffset : AnchorOffset);
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		PlannedNode.Size = AdapterNode.Size;
		PlannedNode.ComponentIndex = PlannedComponent;
		PlannedNode.ExecutionRank = LayoutNode.ExecutionRank;
		if (!LayoutNode.SliceKey.IsEmpty())
		{
			PlannedNode.SliceKey.Add(LayoutNode.ComponentIndex);
			PlannedNode.SliceKey.Append(LayoutNode.SliceKey);
		}
		PlannedNodeIndices.Add(Node, PlannedIndex);
		if (PlannedNode.bPreserveAuthoredRerouteChannel) { continue; }
		if (bTidyFromDocument && Node->IsA<UK2Node_Knot>()) { continue; }
		const FBox2D NodeBounds = MakeNodeBox(PlannedNode.Position, PlannedNode.Size);
		ComponentNodeBaseBounds.FindOrAdd(PlannedNode.ComponentIndex).Add(NodeBounds);
		if (FBox2D* ComponentBounds = ComponentBaseBounds.Find(PlannedNode.ComponentIndex))
		{
			*ComponentBounds += NodeBounds;
		}
		else
		{
			ComponentBaseBounds.Add(PlannedNode.ComponentIndex, NodeBounds);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectFixedObstacles()
{
	const TSet<UEdGraphNode*> MovableKnots = MovableGeneratedKnots();
	PlacementClearance = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), LayoutCellSize);
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr || MovesWithFormat(*GraphNode, MovableKnots)) { continue; }
		const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode);
		if (Comment != nullptr && EnclosesScopeNode(*Comment)) { continue; }
		if (Comment == nullptr) { StationaryNodes.Emplace(GraphNode, ResolveCurrentNodeBounds(*GraphNode, Geometry)); }
		FixedObstacles.Add(InflateBox(ResolveCurrentNodeBounds(*GraphNode, Geometry), PlacementClearance));
	}
	return EStep::Continue;
}

TSet<UEdGraphNode*> FK2GraphFormatter::FFormatRun::MovableGeneratedKnots() const
{
	TSet<UEdGraphNode*> MovableKnots;
	for (const TPair<FString, FValidatedGeneratedRoute>& RoutePair : ValidatedGeneratedRoutes)
	{
		const FValidatedGeneratedRoute& Route = RoutePair.Value;
		const UEdGraphNode* OutputNode = Route.OutputPin != nullptr ? Route.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* InputNode = Route.InputPin != nullptr ? Route.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (!NodeRecordIndices.Contains(OutputNode) || !NodeRecordIndices.Contains(InputNode)) { continue; }
		MovableKnots.Append(Route.Knots);
	}
	return MovableKnots;
}

bool FK2GraphFormatter::FFormatRun::MovesWithFormat(const UEdGraphNode& Node, const TSet<UEdGraphNode*>& MovableKnots) const
{ return ValidatedGeneratedKnots.Contains(&Node) ? MovableKnots.Contains(&Node) : Scope.Contains(&Node); }

bool FK2GraphFormatter::FFormatRun::EnclosesScopeNode(const UEdGraphNode_Comment& Comment) const
{
	return Algo::AnyOf(
		Scope,
		[this, &Comment](const UEdGraphNode* ScopeNode)
		{ return ScopeNode != nullptr && IsCommentMember(Comment, *ScopeNode); }
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::OrderComponents()
{
	ComponentBaseBounds.GetKeys(ComponentIndices);
	ComponentIndices.Sort();
	if (bTidyFromDocument)
	{
		ComponentIndices.StableSort(
			[this](const int32 A, const int32 B)
			{
				const FVector2D* AuthoredA = TidyComponentAuthoredTopLeft.Find(A);
				const FVector2D* AuthoredB = TidyComponentAuthoredTopLeft.Find(B);
				const FVector2D TopLeftA = AuthoredA != nullptr ? *AuthoredA : ComponentBaseBounds.FindChecked(A).Min;
				const FVector2D TopLeftB = AuthoredB != nullptr ? *AuthoredB : ComponentBaseBounds.FindChecked(B).Min;
				return TopLeftA.Y != TopLeftB.Y ? TopLeftA.Y < TopLeftB.Y : TopLeftA.X < TopLeftB.X;
			}
		);
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceTidyKnotNets()
{
	if (!bTidyFromDocument) { return EStep::Continue; }
	const TMap<int32, TArray<UEdGraphNode*>> ComponentNetKnots = GroupKnotNetsByComponent(CollectKnotEdges());
	for (const TPair<int32, TArray<UEdGraphNode*>>& Nets : ComponentNetKnots)
	{
		ReserveKnotNetSpace(Nets.Key, Nets.Value);
	}
	return EStep::Continue;
}

FKnotEdgeMap FK2GraphFormatter::FFormatRun::CollectKnotEdges() const
{
	FKnotEdgeMap KnotEdges;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (Node != nullptr && Node->IsA<UK2Node_Knot>()) { KnotEdges.FindOrAdd(Node).Add(&Edge); }
		}
	}
	return KnotEdges;
}

TMap<int32, TArray<UEdGraphNode*>> FK2GraphFormatter::FFormatRun::GroupKnotNetsByComponent(const FKnotEdgeMap& KnotEdges) const
{
	TMap<int32, TArray<UEdGraphNode*>> ComponentNetKnots;
	TSet<UEdGraphNode*> VisitedKnots;
	for (const TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Start : KnotEdges)
	{
		if (VisitedKnots.Contains(Start.Key)) { continue; }
		VisitedKnots.Add(Start.Key);
		const FTidyKnotNet Net = WalkKnotNet(Start.Key, KnotEdges, VisitedKnots);
		const TOptional<int32> Component = TidyNetComponent(Net);
		if (Component.IsSet()) { ComponentNetKnots.FindOrAdd(*Component).Append(Net.Knots); }
	}
	return ComponentNetKnots;
}

FTidyKnotNet FK2GraphFormatter::FFormatRun::WalkKnotNet(
	UEdGraphNode* Start, const FKnotEdgeMap& KnotEdges, TSet<UEdGraphNode*>& VisitedKnots
) const
{
	FKnotNetWalk Walk{ { Start }, VisitedKnots, {} };
	while (!Walk.Pending.IsEmpty())
	{
		UEdGraphNode* Knot = Walk.Pending.Pop(EAllowShrinking::No);
		Walk.Net.Knots.Add(Knot);
		Walk.Net.bOutsidePlan |= IsKnotOutsideTidyPlan(Knot);
		for (const FAdapterEdgeRecord* Edge : KnotEdges.FindChecked(Knot))
		{
			FollowKnotNetEdge(Knot, *Edge, Walk);
		}
	}
	return MoveTemp(Walk.Net);
}

bool FK2GraphFormatter::FFormatRun::IsKnotOutsideTidyPlan(UEdGraphNode* Knot) const
{
	const bool bUnknown = !PlannedNodeIndices.Contains(Knot) && !NodeRecordIndices.Contains(Knot);
	const bool bPinned = TidyPinnedPositions != nullptr && TidyPinnedPositions->Contains(Knot);
	return bUnknown || bPinned;
}

void FK2GraphFormatter::FFormatRun::FollowKnotNetEdge(
	const UEdGraphNode* Knot, const FAdapterEdgeRecord& Edge, FKnotNetWalk& Walk
) const
{
	const bool bKnotIsSource = Edge.OutputPin->GetOwningNodeUnchecked() == Knot;
	const UEdGraphPin* OtherPin = bKnotIsSource ? Edge.InputPin : Edge.OutputPin;
	UEdGraphNode* Other = OtherPin->GetOwningNodeUnchecked();
	if (Other->IsA<UK2Node_Knot>())
	{
		QueueUnvisitedKnot(Other, Walk);
		return;
	}
	const int32* Planned = PlannedNodeIndices.Find(Other);
	if (Planned == nullptr)
	{
		Walk.Net.bOutsidePlan = true;
		return;
	}
	Walk.Net.EndComponents.Add(PlannedNodes[*Planned].ComponentIndex);
}

TOptional<int32> FK2GraphFormatter::FFormatRun::TidyNetComponent(const FTidyKnotNet& Net) const
{
	if (Net.bOutsidePlan || Net.EndComponents.Num() != 1) { return {}; }
	const int32 Component = *Net.EndComponents.CreateConstIterator();
	if (!ComponentBaseBounds.Contains(Component)) { return {}; }
	return Component;
}

void FK2GraphFormatter::FFormatRun::ReserveKnotNetSpace(const int32 Component, const TArray<UEdGraphNode*>& Knots)
{
	const FKnotNetBlock Block = BuildKnotNetBlock(Component, Knots);
	TArray<FRerouteLane> BlockLanes;
	const TSet<const UEdGraphNode*> NoExcludedKnots;
	const FAuthoredKnotNetInputs Inputs{
		EdgeRecords,
		PinRecords,
		Block.Positions,
		Block.Obstacles,
		NoExcludedKnots,
		LayoutCellSize,
		ECurrentPositions::Ignore,
		{},
		nullptr,
		WireCheckShapeOf(Style),
	};
	const TMap<UEdGraphNode*, FVector2D> BlockKnots = PlaceAuthoredKnotNets(Inputs, BlockLanes);
	GrowComponentBounds(Component, BlockKnots);
}

FKnotNetBlock FK2GraphFormatter::FFormatRun::BuildKnotNetBlock(const int32 Component, const TArray<UEdGraphNode*>& Knots) const
{
	FKnotNetBlock Block;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (PlannedNode.ComponentIndex != Component || PlannedNode.Node->IsA<UK2Node_Knot>()) { continue; }
		Block.Positions.Add(PlannedNode.Node, PlannedNode.Position);
		Block.Obstacles.Add(PlannedNode.Node, MakeNodeBox(PlannedNode.Position, PlannedNode.Size));
	}
	for (UEdGraphNode* Knot : Knots)
	{
		Block.Positions.Add(Knot, KnotStartPosition(Knot));
	}
	return Block;
}

FVector2D FK2GraphFormatter::FFormatRun::KnotStartPosition(UEdGraphNode* Knot) const
{
	const int32* Planned = PlannedNodeIndices.Find(Knot);
	return Planned != nullptr ? PlannedNodes[*Planned].Position
							  : NodeRecords[NodeRecordIndices.FindChecked(Knot)].OriginalPosition;
}

void FK2GraphFormatter::FFormatRun::GrowComponentBounds(const int32 Component, const TMap<UEdGraphNode*, FVector2D>& Knots)
{
	FBox2D& Bounds = ComponentBaseBounds.FindChecked(Component);
	for (const TPair<UEdGraphNode*, FVector2D>& Moved : Knots)
	{
		Bounds += MakeNodeBox(Moved.Value, FVector2D(RerouteKnotWidth, RerouteKnotHeight));
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FindTidyStarts()
{
	const auto IsExecutionStart = [](const UEdGraphNode& Node)
	{
		bool bLinkedOutput = false;
		for (const UEdGraphPin* Pin : Node.Pins)
		{
			if (Pin == nullptr || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec || Pin->LinkedTo.IsEmpty())
			{
				continue;
			}
			if (Pin->Direction == EGPD_Input) { return false; }
			bLinkedOutput = true;
		}
		return bLinkedOutput;
	};
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		UEdGraphNode* const* Start = TidyComponentStarts.Find(PlannedNode.ComponentIndex);
		if (Start != nullptr && *Start == PlannedNode.Node && IsExecutionStart(*PlannedNode.Node))
		{
			TidyComponentStartX.Add(PlannedNode.ComponentIndex, PlannedNode.Position.X);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::FindPinnedComponents()
{
	if (TidyPinnedPositions != nullptr)
	{
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			if (TidyPinnedPositions->Contains(PlannedNode.Node)) { PinnedComponents.Add(PlannedNode.ComponentIndex); }
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ResolveComponentCollisions()
{
	for (const int32 ComponentIndex : ComponentIndices)
	{
		const TOptional<FComponentPlacement> Placement = PlaceComponentClear(ComponentIndex);
		if (!Placement.IsSet())
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("A formatted component could not be placed clear of fixed graph nodes.");
			return EStep::Finished;
		}
		CommitComponentPlacement(*Placement);
	}
	return EStep::Continue;
}

TOptional<FComponentPlacement> FK2GraphFormatter::FFormatRun::PlaceComponentClear(const int32 ComponentIndex) const
{
	FComponentPlacement Placement;
	Placement.ComponentIndex = ComponentIndex;
	Placement.BaseBounds = ComponentBaseBounds.FindChecked(ComponentIndex);
	for (int32 Pass = 0; Pass < MaximumObstacleResolutionPasses; ++Pass)
	{
		const FComponentPlacementCheck Check = CheckPlacedComponents(Placement, CheckFixedObstacles(Placement));
		if (Check.Outcome == EComponentPlacementCheck::Clear) { return Placement; }
		Placement = NextComponentPlacement(MoveTemp(Placement), Check, LayoutCellSize);
	}
	return {};
}

FComponentPlacementCheck FK2GraphFormatter::FFormatRun::CheckFixedObstacles(const FComponentPlacement& Placement) const
{
	FComponentPlacementCheck Check;
	Check.RequiredVerticalShift = Placement.Shift.Y;
	for (const FBox2D& NodeBaseBounds : ComponentNodeBaseBounds.FindChecked(Placement.ComponentIndex))
	{
		const FBox2D CandidateNode = NodeBaseBounds.ShiftBy(Placement.Shift);
		for (const FBox2D& Obstacle : FixedObstacles)
		{
			if (!HasPositiveAreaIntersection(CandidateNode, Obstacle, ReadabilityEpsilon)) { continue; }
			Check.Block(Obstacle.Max.Y + LayoutCellSize - NodeBaseBounds.Min.Y);
			if (Check.NeedsFirstBlocker(Placement))
			{
				Check.FirstBlocker = DescribeFixedObstacleHit(Obstacle, CandidateNode);
			}
		}
	}
	return Check;
}

FComponentPlacementCheck FK2GraphFormatter::FFormatRun::CheckPlacedComponents(
	const FComponentPlacement& Placement, FComponentPlacementCheck Check
) const
{
	const FBox2D Candidate = Placement.BaseBounds.ShiftBy(Placement.Shift);
	for (const TPair<int32, FBox2D>& Placed : ResolvedComponentBounds)
	{
		if (Placement.IsUnshifted() && ArePinnedComponentsApart(Placement.ComponentIndex, Placed.Key)) { continue; }
		const FBox2D Obstacle = InflateBox(Placed.Value, PlacementClearance);
		if (!HasPositiveAreaIntersection(Candidate, Obstacle, ReadabilityEpsilon)) { continue; }
		Check.Block(Obstacle.Max.Y + LayoutCellSize - Placement.BaseBounds.Min.Y);
		if (const TOptional<double> AlignedShift = BlockerAlignedShift(Placement, Placed.Key))
		{
			Check.AlignTo(Placed.Key, *AlignedShift);
			return Check;
		}
		if (Check.NeedsFirstBlocker(Placement))
		{
			Check.FirstBlocker = DescribeComponentHit(Placed.Key, Obstacle, Candidate);
		}
	}
	return Check;
}

TOptional<double> FK2GraphFormatter::FFormatRun::BlockerAlignedShift(const FComponentPlacement& Placement, const int32 Blocker) const
{
	if (!bTidyFromDocument || Placement.AlignedBlocker != INDEX_NONE) { return {}; }
	const double* OwnStart = TidyComponentStartX.Find(Placement.ComponentIndex);
	const double* BlockerStart = TidyComponentStartX.Find(Blocker);
	if (OwnStart == nullptr || BlockerStart == nullptr) { return {}; }
	return *BlockerStart + ComponentHorizontalShifts.FindRef(Blocker) - *OwnStart;
}

bool FK2GraphFormatter::FFormatRun::ArePinnedComponentsApart(const int32 Component, const int32 Other) const
{
	if (!PinnedComponents.Contains(Component) || !PinnedComponents.Contains(Other)) { return false; }
	const FVector2D OtherShift(ComponentHorizontalShifts.FindRef(Other), ComponentVerticalShifts.FindRef(Other));
	if (!OtherShift.IsZero()) { return false; }
	const TArray<FBox2D>* OtherNodes = ComponentNodeBaseBounds.Find(Other);
	if (OtherNodes == nullptr) { return false; }
	for (const FBox2D& Node : ComponentNodeBaseBounds.FindChecked(Component))
	{
		for (const FBox2D& OtherNode : *OtherNodes)
		{
			if (HasPositiveAreaIntersection(Node, OtherNode, ReadabilityEpsilon)) { return false; }
		}
	}
	return true;
}

void FK2GraphFormatter::FFormatRun::CommitComponentPlacement(const FComponentPlacement& Placement)
{
	ComponentVerticalShifts.Add(Placement.ComponentIndex, Placement.Shift.Y);
	ComponentHorizontalShifts.Add(Placement.ComponentIndex, Placement.Shift.X);
	ResolvedComponentBounds.Add(Placement.ComponentIndex, Placement.BaseBounds.ShiftBy(Placement.Shift));
	if (Placement.Shift.Y > 0.0)
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Shifted layout component %d downward by %.0f units to avoid fixed nodes (first: %s)."),
				Placement.ComponentIndex,
				Placement.Shift.Y,
				*Placement.FirstBlocker
			)
		);
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ApplyComponentShifts()
{
	const bool bReroutesStayInSlice = !bPreserveHumanLayout
								   && CVarAuthoredReroutesAvoidOtherBranchPaths.GetValueOnAnyThread() != 0;
	RouteSliceLanes = bPreserveHumanLayout ? ERoutesAvoidOtherBranchPaths::Off : ReadRoutesAvoidOtherBranchPaths();
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!PlannedNode.bPreserveAuthoredRerouteChannel)
		{
			PlannedNode.Position.Y += ComponentVerticalShifts.FindRef(PlannedNode.ComponentIndex);
			PlannedNode.Position.X += ComponentHorizontalShifts.FindRef(PlannedNode.ComponentIndex);
		}
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		FinalNodePositions.Add(PlannedNode.Node, PlannedNode.Position);
		PlannedNodeSizes.Add(PlannedNode.Node, PlannedNode.Size);
		ExecutionRanks.Add(PlannedNode.Node, PlannedNode.ExecutionRank);
		if (bReroutesStayInSlice && !PlannedNode.SliceKey.IsEmpty() && !PlannedNode.Node->IsA<UK2Node_Knot>())
		{
			SliceKeys.Add(PlannedNode.Node, PlannedNode.SliceKey);
		}
		if (AvoidsOtherBranchPaths() && !PlannedNode.SliceKey.IsEmpty() && !PlannedNode.Node->IsA<UK2Node_Knot>())
		{
			RouteSliceKeys.Add(PlannedNode.Node, PlannedNode.SliceKey);
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::AlignPreservedReroutes()
{
	if (bPreserveHumanLayout)
	{
		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
			BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
		for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
		{
			FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value;
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceLaneChainKnots()
{
	if (AuthoredLaneChains.IsEmpty()) { return EStep::Continue; }
	const TMap<UEdGraphNode*, FBox2D> LaneObstacles = BuildLaneChainObstacles();
	AuthoredLaneChains.Sort([](const FAuthoredLaneChain& Left, const FAuthoredLaneChain& Right)
							{ return Left.Key < Right.Key; });
	const bool bAuthoredLanesNearerSide = CVarAuthoredReroutesMayGoAbove.GetValueOnAnyThread() != 0;
	const TArray<TPair<FBox2D, TArray<FVector2D>>> ChainOtherWires =
		bAuthoredLanesNearerSide ? BuildDirectWireChecks() : TArray<TPair<FBox2D, TArray<FVector2D>>>();
	const FSliceBoxes ChainSlices = BuildSliceBoxes();
	const TArray<FKnotNetBand> ChainBands = BuildCommentBands();
	const FAuthoredLaneChainInputs Inputs{
		AuthoredLaneChains, PinRecords,
		FinalNodePositions, LaneObstacles,
		LayoutCellSize,     GridSize,
		ChainBands,         bAuthoredLanesNearerSide ? &ChainOtherWires : nullptr,
		&ChainSlices,       WireCheckShapeOf(Style),
	};
	ApplyLaneChainKnots(PlaceAuthoredLaneChains(Inputs, FAuthoredLaneChainOutputs{ DocumentLanes, Result.Diagnostics }));
	return EStep::Continue;
}

TMap<UEdGraphNode*, FBox2D> FK2GraphFormatter::FFormatRun::BuildLaneChainObstacles() const
{
	TMap<UEdGraphNode*, FBox2D> LaneObstacles;
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key == nullptr || Planned.Key->IsA<UK2Node_Knot>()) { continue; }
		LaneObstacles.Add(Planned.Key, MakeNodeBox(Planned.Value, PlannedNodeSizes.FindChecked(Planned.Key)));
	}
	for (const FAdapterNodeRecord& Stationary : ReadabilityNodeRecords)
	{
		const FVector2D* Position = StationaryReadabilityPositions.Find(Stationary.Node);
		if (Position == nullptr || Stationary.Node->IsA<UK2Node_Knot>() || LaneObstacles.Contains(Stationary.Node))
		{
			continue;
		}
		LaneObstacles.Add(Stationary.Node, MakeNodeBox(*Position, Stationary.Size));
	}
	return LaneObstacles;
}

TArray<TPair<FBox2D, TArray<FVector2D>>> FK2GraphFormatter::FFormatRun::BuildDirectWireChecks() const
{
	TArray<TPair<FBox2D, TArray<FVector2D>>> Wires;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const TOptional<TArray<FVector2D>> Endpoints = PlannedDirectWireEndpoints(Edge);
		if (!Endpoints.IsSet()) { continue; }
		Wires.Add(MakeCheckedWire(FK2RerouteRouter::BuildCheckPolyline(*Endpoints, WireCheckShapeOf(Style))));
	}
	return Wires;
}

TOptional<TArray<FVector2D>> FK2GraphFormatter::FFormatRun::PlannedDirectWireEndpoints(const FAdapterEdgeRecord& Edge) const
{
	if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr) { return {}; }
	const FVector2D* From = FinalNodePositions.Find(Edge.OutputPin->GetOwningNodeUnchecked());
	const FVector2D* To = FinalNodePositions.Find(Edge.InputPin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* FromPin = PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* ToPin = PinRecords.Find(Edge.InputPin);
	if (From == nullptr || To == nullptr || FromPin == nullptr || ToPin == nullptr) { return {}; }
	return TArray<FVector2D>{ *From + FromPin->Offset, *To + ToPin->Offset };
}

void FK2GraphFormatter::FFormatRun::ApplyLaneChainKnots(const TMap<UEdGraphNode*, FVector2D>& LaneKnots)
{
	for (const FAuthoredLaneChain& Chain : AuthoredLaneChains)
	{
		for (UEdGraphNode* Knot : Chain.Knots)
		{
			const FVector2D* Placed = LaneKnots.Find(Knot);
			const FAdapterNodeRecord& Record = NodeRecords[*NodeRecordIndices.Find(Knot)];
			FinalNodePositions.Add(Knot, Placed != nullptr ? *Placed : Record.OriginalPosition);
			PlannedNodeSizes.Add(Knot, Record.Size);
		}
	}
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceExecKnots()
{
	for (const TPair<const UEdGraphNode*, UEdGraphPin*>& ExecKnot : AuthoredExecKnotReaders)
	{
		PlaceExecKnot(*ExecKnot.Key, *ExecKnot.Value);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::PlaceExecKnot(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin)
{
	const FAdapterNodeRecord& Record = NodeRecords[NodeRecordIndices.FindChecked(&Knot)];
	FVector2D Start = ExecKnotLaneStart(Knot, ReaderPin).Get(Record.OriginalPosition);
	const TOptional<FVector2D> Merge = ExecMergePosition(Knot, ReaderPin, Start);
	if (Merge.IsSet())
	{
		Start = *Merge;
		MergeExecKnots.Add(&Knot);
	}
	FinalNodePositions.Add(Record.Node, FVector2D(FMath::RoundToDouble(Start.X), FMath::RoundToDouble(Start.Y)));
	PlannedNodeSizes.Add(Record.Node, Record.Size);
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::ExecKnotLaneStart(const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin) const
{
	const FVector2D* ReaderPosition = FinalNodePositions.Find(ReaderPin.GetOwningNodeUnchecked());
	const FAdapterPinRecord* ReaderRecord = PinRecords.Find(&ReaderPin);
	if (ReaderPosition == nullptr || ReaderRecord == nullptr) { return {}; }
	const int32 Hops = KnotChainLength(Knot);
	return *ReaderPosition + ReaderRecord->Offset
		 - FVector2D((RerouteKnotWidth + GridSize) * Hops, RerouteKnotHeight * 0.5);
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::ExecMergePosition(
	const UEdGraphNode& Knot, const UEdGraphPin& ReaderPin, const FVector2D& Start
) const
{
	const UEdGraphPin* KnotInput = CastChecked<UK2Node_Knot>(&Knot)->GetInputPin();
	const bool bReaderPlaced = FinalNodePositions.Contains(ReaderPin.GetOwningNodeUnchecked());
	if (!bReaderPlaced || KnotInput == nullptr || KnotInput->LinkedTo.Num() <= 1) { return {}; }
	const TOptional<FPinSpan> Sources = SingleSourcePinSpan(*KnotInput);
	if (!Sources.IsSet()) { return {}; }
	const FVector2D Merge = MergeKnotPosition(*Sources, Start.Y);
	const bool bLeftOfLane = Merge.X < Start.X;
	if (!bLeftOfLane || MergeKnotHitsNode(Merge)) { return {}; }
	return Merge;
}

TOptional<FPinSpan> FK2GraphFormatter::FFormatRun::SingleSourcePinSpan(const UEdGraphPin& KnotInput) const
{
	if (KnotInput.LinkedTo[0] == nullptr) { return {}; }
	const UEdGraphNode* SourceNode = KnotInput.LinkedTo[0]->GetOwningNodeUnchecked();
	FPinSpan Span;
	for (const UEdGraphPin* Source : KnotInput.LinkedTo)
	{
		const TOptional<FVector2D> Pin = MergeSourceAnchor(Source, SourceNode);
		if (!Pin.IsSet()) { return {}; }
		Span.Right = FMath::Max(Span.Right, Pin->X);
		Span.Top = FMath::Min(Span.Top, Pin->Y);
		Span.Bottom = FMath::Max(Span.Bottom, Pin->Y);
	}
	return Span;
}

TOptional<FVector2D> FK2GraphFormatter::FFormatRun::MergeSourceAnchor(const UEdGraphPin* Source, const UEdGraphNode* ExpectedNode) const
{
	if (Source == nullptr) { return {}; }
	UEdGraphNode* Node = Source->GetOwningNodeUnchecked();
	const FVector2D* SourcePosition = FinalNodePositions.Find(Node);
	const FAdapterPinRecord* SourcePin = PinRecords.Find(Source);
	if (SourcePosition == nullptr || SourcePin == nullptr) { return {}; }
	if (Node->IsA<UK2Node_Knot>() || Node != ExpectedNode) { return {}; }
	return *SourcePosition + SourcePin->Offset;
}

FVector2D FK2GraphFormatter::FFormatRun::MergeKnotPosition(const FPinSpan& Sources, const double LaneTop) const
{
	const double MergeX = FMath::CeilToDouble((Sources.Right + 2.0 * GridSize) / GridSize) * GridSize;
	const double ReaderRow = LaneTop + RerouteKnotHeight * 0.5;
	const double MergeY =
		FMath::RoundToDouble(FMath::Clamp(ReaderRow, Sources.Top, Sources.Bottom) - RerouteKnotHeight * 0.5);
	return FVector2D(MergeX, MergeY);
}

bool FK2GraphFormatter::FFormatRun::MergeKnotHitsNode(const FVector2D& Merge) const
{
	const FBox2D MergeBox(Merge, Merge + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
	return MergeBoxHitsPlannedNode(MergeBox) || MergeBoxHitsStationaryNode(MergeBox);
}

bool FK2GraphFormatter::FFormatRun::MergeBoxHitsPlannedNode(const FBox2D& MergeBox) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		const FVector2D* Size = Planned.Key != nullptr ? PlannedNodeSizes.Find(Planned.Key) : nullptr;
		if (Size == nullptr || Planned.Key->IsA<UK2Node_Knot>() || Planned.Key->IsA<UEdGraphNode_Comment>())
		{
			continue;
		}
		if (MakeNodeBox(Planned.Value, *Size).Intersect(MergeBox)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::MergeBoxHitsStationaryNode(const FBox2D& MergeBox) const
{
	return StationaryNodes.ContainsByPredicate(
		[&MergeBox](const TPair<const UEdGraphNode*, FBox2D>& Stationary)
		{ return !Stationary.Key->IsA<UK2Node_Knot>() && Stationary.Value.Intersect(MergeBox); }
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceEndNodesOnPinRows()
{
	if (bPreserveHumanLayout || !Style.bEndNodesOnPinRows) { return EStep::Continue; }
	for (UEdGraphNode* Source : StaircaseSources())
	{
		PlaceStaircase(*Source);
	}
	return EStep::Continue;
}

TArray<UEdGraphNode*> FK2GraphFormatter::FFormatRun::StaircaseSources() const
{
	TArray<UEdGraphNode*> Sources;
	for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
	{
		if (!AdapterNode.Node->IsA<UK2Node_Knot>() && FinalNodePositions.Contains(AdapterNode.Node))
		{
			Sources.Add(AdapterNode.Node);
		}
	}
	return Sources;
}

void FK2GraphFormatter::FFormatRun::PlaceStaircase(UEdGraphNode& Source)
{
	TOptional<TArray<FStaircaseGroup>> Groups = CollectStaircaseGroups(Source);
	if (!Groups.IsSet()) { return; }
	Groups->Sort([](const FStaircaseGroup& A, const FStaircaseGroup& B) { return A.Row < B.Row; });
	const TMap<UEdGraphNode*, FVector2D> Placed = StaircasePositions(Source, *Groups);
	if (IsStaircaseBlocked(Placed)) { return; }
	if (CVarEndNodeStepsSkipWireRows.GetValueOnAnyThread() != 0 && HasTerminalOnWireRow(Source, *Groups, Placed))
	{
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Staircase: '%s' kept its column: a terminal would sit on another one's wire."), *Source.GetName()
			)
		);
		return;
	}
	ApplyStaircase(Source, Placed);
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Staircase: '%s' places %d terminal node(s) on their pin rows."), *Source.GetName(), Groups->Num())
	);
}

TOptional<TArray<FK2GraphFormatter::FFormatRun::FStaircaseGroup>> FK2GraphFormatter::FFormatRun::CollectStaircaseGroups(
	const UEdGraphNode& Source
) const
{
	const double SourceY = FinalNodePositions.FindChecked(&Source).Y;
	TArray<FStaircaseGroup> Groups;
	int32 Outputs = 0;
	for (const UEdGraphPin* Pin : Source.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsExecutionPin(*Pin) || Pin->LinkedTo.IsEmpty())
		{
			continue;
		}
		++Outputs;
		if (AddStaircaseOutput(*Pin, Source, SourceY, Groups) == EStaircaseFit::DoesNotFit) { return {}; }
	}
	if (Outputs < 3 || Groups.Num() < 2) { return {}; }
	return Groups;
}

FK2GraphFormatter::FFormatRun::EStaircaseFit FK2GraphFormatter::FFormatRun::AddStaircaseOutput(
	const UEdGraphPin& Pin, const UEdGraphNode& Source, const double SourceY, TArray<FStaircaseGroup>& Groups
) const
{
	const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin);
	const TOptional<FStaircaseGroup> Terminal = FollowToTerminal(Pin, Source);
	if (PinRecord == nullptr || !Terminal.IsSet()) { return EStaircaseFit::DoesNotFit; }
	FStaircaseGroup* Group = Groups.FindByPredicate([&Terminal](const FStaircaseGroup& Candidate)
													{ return Candidate.Reader == Terminal->Reader; });
	if (Group == nullptr) { Group = &Groups.Add_GetRef(*Terminal); }
	else if (Group->Knot != Terminal->Knot) { return EStaircaseFit::DoesNotFit; }
	Group->Row = FMath::Min(Group->Row, SourceY + PinRecord->Offset.Y);
	return EStaircaseFit::Fits;
}

TOptional<FK2GraphFormatter::FFormatRun::FStaircaseGroup> FK2GraphFormatter::FFormatRun::FollowToTerminal(
	const UEdGraphPin& Pin, const UEdGraphNode& Source
) const
{
	const UEdGraphPin* Next = Pin.LinkedTo.Num() == 1 ? Pin.LinkedTo[0] : nullptr;
	UEdGraphNode* NextNode = Next != nullptr ? Next->GetOwningNodeUnchecked() : nullptr;
	if (NextNode == nullptr) { return {}; }
	UEdGraphNode* Knot = nullptr;
	if (UK2Node_Knot* AsKnot = Cast<UK2Node_Knot>(NextNode))
	{
		if (!IsOwnExecKnot(*AsKnot, Source)) { return {}; }
		Knot = AsKnot;
		Next = AsKnot->GetOutputPin()->LinkedTo[0];
		NextNode = Next->GetOwningNodeUnchecked();
	}
	const bool bPlaced = FinalNodePositions.Contains(NextNode) && PinRecords.Contains(Next);
	if (!bPlaced || !IsStaircaseTerminal(*NextNode, Source, Knot)) { return {}; }
	FStaircaseGroup Terminal;
	Terminal.Reader = NextNode;
	Terminal.ReaderPin = Next;
	Terminal.Knot = Knot;
	return Terminal;
}

bool FK2GraphFormatter::FFormatRun::IsOwnExecKnot(UK2Node_Knot& Knot, const UEdGraphNode& Source) const
{
	if (!AuthoredExecKnotReaders.Contains(&Knot)) { return false; }
	const UEdGraphPin* KnotOutput = Knot.GetOutputPin();
	if (KnotOutput == nullptr || KnotOutput->LinkedTo.Num() != 1 || KnotOutput->LinkedTo[0] == nullptr)
	{
		return false;
	}
	if (KnotOutput->LinkedTo[0]->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()) { return false; }
	return !Knot.GetInputPin()->LinkedTo.ContainsByPredicate(
		[&Source](const UEdGraphPin* Linked) { return Linked == nullptr || Linked->GetOwningNodeUnchecked() != &Source; }
	);
}

bool FK2GraphFormatter::FFormatRun::IsLinkedOnlyTo(const UEdGraphPin& Pin, const UEdGraphNode& Source, const UEdGraphNode* Knot)
{
	for (const UEdGraphPin* Linked : Pin.LinkedTo)
	{
		const UEdGraphNode* Owner = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
		if (Owner != &Source && (Knot == nullptr || Owner != Knot)) { return false; }
	}
	return true;
}

bool FK2GraphFormatter::FFormatRun::IsStaircaseTerminal(
	const UEdGraphNode& Node, const UEdGraphNode& Source, const UEdGraphNode* Knot
)
{
	if (Node.IsA<UK2Node_Knot>() || Node.IsA<UEdGraphNode_Comment>()) { return false; }
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->LinkedTo.IsEmpty()) { continue; }
		if (Pin->Direction == EGPD_Output && IsExecutionPin(*Pin)) { return false; }
		if (Pin->Direction != EGPD_Input) { continue; }
		if (!IsExecutionPin(*Pin) || !IsLinkedOnlyTo(*Pin, Source, Knot)) { return false; }
	}
	return true;
}

double FK2GraphFormatter::FFormatRun::StaircaseSourceRight(const UEdGraphNode& Source) const
{ return FinalNodePositions.FindChecked(&Source).X + PlannedNodeSizes.FindChecked(&Source).X; }

TMap<UEdGraphNode*, FVector2D> FK2GraphFormatter::FFormatRun::StaircasePositions(
	const UEdGraphNode& Source, const TConstArrayView<FStaircaseGroup> Groups
) const
{
	const double SourceRight = StaircaseSourceRight(Source);
	const bool bAnyKnot = Groups.ContainsByPredicate([](const FStaircaseGroup& Group) { return Group.Knot != nullptr; });
	const double KnotX = FMath::RoundToDouble(SourceRight + LayoutCellSize - RerouteKnotWidth * 0.5);
	const double FirstX = FMath::CeilToDouble((SourceRight + LayoutCellSize * (bAnyKnot ? 2.0 : 1.0)) / GridSize) * GridSize;
	TMap<UEdGraphNode*, FVector2D> Placed;
	TArray<FBox2D> ReaderBoxes;
	for (const FStaircaseGroup& Group : Groups)
	{
		const FVector2D Size = PlannedNodeSizes.FindChecked(Group.Reader);
		const double Y = FMath::RoundToDouble(Group.Row - PinRecords.FindChecked(Group.ReaderPin).Offset.Y);
		const double X = FirstFreeStaircaseX(FirstX, Y, Size, ReaderBoxes);
		ReaderBoxes.Add(FBox2D(FVector2D(X, Y), FVector2D(X, Y) + Size));
		Placed.Add(Group.Reader, FVector2D(X, Y));
		if (Group.Knot != nullptr)
		{
			Placed.Add(Group.Knot, FVector2D(KnotX, FMath::RoundToDouble(Group.Row - RerouteKnotHeight * 0.5)));
		}
	}
	return Placed;
}

double FK2GraphFormatter::FFormatRun::FirstFreeStaircaseX(
	double X, const double Y, const FVector2D& Size, const TConstArrayView<FBox2D> ReaderBoxes
) const
{
	const double StepGap = 3.0 * GridSize;
	for (bool bMoved = true; bMoved;)
	{
		bMoved = false;
		const FBox2D Box(FVector2D(X, Y), FVector2D(X, Y) + Size);
		for (const FBox2D& Other : ReaderBoxes)
		{
			const bool bTooClose = Box.Min.X < Other.Max.X + StepGap && Other.Min.X < Box.Max.X + StepGap
								&& Box.Min.Y < Other.Max.Y + GridSize && Other.Min.Y < Box.Max.Y + GridSize;
			if (!bTooClose) { continue; }
			X = FMath::CeilToDouble((Other.Max.X + StepGap) / GridSize) * GridSize;
			bMoved = true;
		}
	}
	return X;
}

bool FK2GraphFormatter::FFormatRun::OverlapsUnplacedNode(const FBox2D& Box, const TMap<UEdGraphNode*, FVector2D>& Placed) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Other : FinalNodePositions)
	{
		const FVector2D* OtherSize = Other.Key != nullptr ? PlannedNodeSizes.Find(Other.Key) : nullptr;
		if (OtherSize == nullptr || Placed.Contains(Other.Key) || Other.Key->IsA<UEdGraphNode_Comment>()) { continue; }
		if (MakeNodeBox(Other.Value, *OtherSize).Intersect(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::OverlapsStationaryNode(const FBox2D& Box) const
{
	for (const TPair<const UEdGraphNode*, FBox2D>& Stationary : StationaryNodes)
	{
		if (Stationary.Value.Intersect(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::IsStaircaseBlocked(const TMap<UEdGraphNode*, FVector2D>& Placed) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
	{
		const FBox2D Box = MakeNodeBox(Move.Value, PlannedNodeSizes.FindChecked(Move.Key));
		if (OverlapsUnplacedNode(Box, Placed) || OverlapsStationaryNode(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::HasTerminalOnWireRow(
	const UEdGraphNode& Source, const TConstArrayView<FStaircaseGroup> Groups, const TMap<UEdGraphNode*, FVector2D>& Placed
) const
{
	const double SourceRight = StaircaseSourceRight(Source);
	for (const FStaircaseGroup& Group : Groups)
	{
		const double ReaderX = Placed.FindChecked(Group.Reader).X;
		for (const FStaircaseGroup& Other : Groups)
		{
			if (Other.Reader == Group.Reader) { continue; }
			const FBox2D Box = MakeNodeBox(Placed.FindChecked(Other.Reader), PlannedNodeSizes.FindChecked(Other.Reader));
			const bool bAcrossWire = Box.Min.X < ReaderX && Box.Max.X > SourceRight;
			if (bAcrossWire && Box.Min.Y < Group.Row && Box.Max.Y > Group.Row) { return true; }
		}
	}
	return false;
}

void FK2GraphFormatter::FFormatRun::ApplyStaircase(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed)
{
	for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
	{
		MoveStaircaseNode(*Move.Key, Move.Value);
	}
	ForgetStaircaseRoutes(Source, Placed);
}

void FK2GraphFormatter::FFormatRun::MoveStaircaseNode(UEdGraphNode& Node, const FVector2D& Position)
{
	FVector2D& Current = FinalNodePositions.FindChecked(&Node);
	if (const int32* PlannedIndex = PlannedNodeIndices.Find(&Node))
	{
		PlannedNodes[*PlannedIndex].Position += Position - Current;
	}
	Current = Position;
	if (Node.IsA<UK2Node_Knot>()) { MergeExecKnots.Add(&Node); }
}

void FK2GraphFormatter::FFormatRun::ForgetStaircaseRoutes(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed)
{
	const FString SourcePrefix = FString::Printf(TEXT("E:%s/"), *NodeRecords[*NodeRecordIndices.Find(&Source)].Key);
	for (auto Route = ExecutionRouteWaypoints.CreateIterator(); Route; ++Route)
	{
		if (Route.Key().StartsWith(SourcePrefix)) { Route.RemoveCurrent(); }
	}
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const UEdGraphNode* Owner = Edge.OutputPin->GetOwningNodeUnchecked();
		if (Owner != &Source && !Placed.Contains(Owner)) { continue; }
		ExecutionRouteWaypoints.Remove(Edge.Key);
		if (Edge.bExecution) { StaircaseExecEdgeKeys.Add(Edge.Key); }
	}
}

namespace
{
[[nodiscard]]
bool IsSingleLinkKnot(const UK2Node_Knot& Knot)
{
	const UEdGraphPin* Input = Knot.GetInputPin();
	const UEdGraphPin* Output = Knot.GetOutputPin();
	return Input != nullptr && Input->LinkedTo.Num() == 1 && Output != nullptr && Output->LinkedTo.Num() == 1
		&& Output->LinkedTo[0] != nullptr;
}

void ExcludeStackedInputKnotChain(const FAdapterEdgeRecord& Edge, TSet<const UEdGraphNode*>& Excluded)
{
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	if (Edge.bExecution || Source == nullptr || !IsStackedInputSource(*Source)) { return; }
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Edge.InputPin->GetOwningNodeUnchecked());
	while (Knot != nullptr && !Excluded.Contains(Knot) && IsSingleLinkKnot(*Knot))
	{
		Excluded.Add(Knot);
		Knot = Cast<UK2Node_Knot>(Knot->GetOutputPin()->LinkedTo[0]->GetOwningNodeUnchecked());
	}
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceKnotNets()
{
	if (bPreserveHumanLayout) { return EStep::Continue; }
	const TSet<const UEdGraphNode*> Excluded = KnotsExcludedFromNets();
	AlignAuthoredRerouteColumns(Excluded);
	const TMap<UEdGraphNode*, FBox2D> NetObstacles = KnotNetObstacles();
	const TArray<FKnotNetBand> NetBands = BuildCommentBands();
	const FSliceBoxes NetSlices = BuildSliceBoxes();
	const FAuthoredKnotNetInputs Inputs{
		EdgeRecords,
		PinRecords,
		FinalNodePositions,
		NetObstacles,
		Excluded,
		LayoutCellSize,
		ECurrentPositions::Respect,
		NetBands,
		&NetSlices,
		WireCheckShapeOf(Style),
	};
	const TMap<UEdGraphNode*, FVector2D> NetKnots = PlaceAuthoredKnotNets(Inputs, DocumentLanes);
	for (const TPair<UEdGraphNode*, FVector2D>& Placed : NetKnots)
	{
		FinalNodePositions.FindChecked(Placed.Key) =
			FVector2D(FMath::RoundToDouble(Placed.Value.X), FMath::RoundToDouble(Placed.Value.Y));
	}
	return EStep::Continue;
}

TSet<const UEdGraphNode*> FK2GraphFormatter::FFormatRun::KnotsExcludedFromNets() const
{
	TSet<const UEdGraphNode*> Excluded = AuthoredLaneKnots;
	Excluded.Append(MergeExecKnots);
	for (const UEdGraphNode* Knot : ValidatedGeneratedKnots)
	{
		Excluded.Add(Knot);
	}
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		ExcludeStackedInputKnotChain(Edge, Excluded);
	}
	return Excluded;
}

void FK2GraphFormatter::FFormatRun::AlignAuthoredRerouteColumns(const TSet<const UEdGraphNode*>& Excluded)
{
	const TMap<UEdGraphNode*, FVector2D> Columns =
		BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
	for (const TPair<UEdGraphNode*, FVector2D>& Alignment : Columns)
	{
		if (!Excluded.Contains(Alignment.Key)) { FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value; }
	}
}

TMap<UEdGraphNode*, FBox2D> FK2GraphFormatter::FFormatRun::KnotNetObstacles() const
{
	TMap<UEdGraphNode*, FBox2D> Obstacles;
	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key == nullptr || Planned.Key->IsA<UK2Node_Knot>()) { continue; }
		Obstacles.Add(Planned.Key, MakeNodeBox(Planned.Value, PlannedNodeSizes.FindChecked(Planned.Key)));
	}
	for (const FAdapterNodeRecord& Stationary : ReadabilityNodeRecords)
	{
		const FVector2D* Position = StationaryReadabilityPositions.Find(Stationary.Node);
		if (Position == nullptr || Stationary.Node->IsA<UK2Node_Knot>() || Obstacles.Contains(Stationary.Node))
		{
			continue;
		}
		Obstacles.Add(Stationary.Node, MakeNodeBox(*Position, Stationary.Size));
	}
	return Obstacles;
}

int32 FK2GraphFormatter::FFormatRun::TidyComponentOf(const K2Layout::FPlannedNodePosition& LayoutNode, int32 PlannedIndex) const
{
	const int32 Component = RawTidyComponent(LayoutNode, PlannedIndex);
	const int32* Host = TidyComponentJoins.Find(Component);
	return Host != nullptr ? *Host : Component;
}
}
