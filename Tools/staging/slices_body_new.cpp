class FLayoutBuilder::FBranchSliceSeparator
{
public:
	FBranchSliceSeparator(FLayoutBuilder& InLayout, const FSliceComments& InComments, const FComponentState& Component);

	void SeparateSlices();
	void ClearJoinCollisions();

private:
	[[nodiscard]]
	int32 JoinOf(int32 NodeIndex) const;
	void AddNodeMembers(const FComponentState& Component);
	[[nodiscard]]
	FSliceMember ExecutionNodeMember(int32 NodeIndex) const;
	[[nodiscard]]
	FSliceMember DataNodeMember(int32 NodeIndex) const;
	void AddExecutionEdgeMembers();
	void AddExecutionEdgeVertices(const FExecutionEdgeState& Edge);
	void AddDataChainMembers();
	void AddDataChainVertices(const FDataChainState& Chain);
	[[nodiscard]]
	TArray<FSliceReader> LaterReaders(const FDataChainState& Chain, int32 Vertex) const;
	[[nodiscard]]
	FSliceReader ReaderOf(const TArray<int32>& SourceKey, int32 TargetNode) const;
	void AddFitWires();
	[[nodiscard]]
	FSliceMemberIndex IndexMembers() const;
	void AddFitPath(const FSliceFitPath& Path, const FSliceMemberIndex& Index);
	[[nodiscard]]
	FVector2D VertexAnchorOffset(int32 Vertex, EVertexAnchor Anchor) const;
	[[nodiscard]]
	FVector2D PortOffset(int32 NodeIndex, int32 PortIndex) const;

	[[nodiscard]]
	FRect MemberRect(const FSliceMember& Member) const;
	[[nodiscard]]
	FVector2D MemberOrigin(const FSliceMember& Member) const;
	[[nodiscard]]
	FRect WireRect(const FSliceFitWire& Wire) const;
	void MoveMember(const FSliceMember& Member, double Delta);

	void SeparateChildrenOf(const TArray<int32>& Prefix);
	[[nodiscard]]
	int32 AboveSlotCount(const TArray<int32>& Prefix) const;
	void SeparateSlot(const FSliceSlot& Slot);
	[[nodiscard]]
	FSliceExtent MeasureExtent(const FSliceSlot& Slot) const;
	void AddLeavingWidth(const FSliceMember& Member, FSliceExtent& Extent) const;
	void AddSliceMember(int32 MemberIndex, FSliceExtent& Extent) const;
	void AddMemberGroups(const FSliceMember& Member, TArray<int32>& Groups) const;
	[[nodiscard]]
	FSliceNeighbours CollectNeighbours(const FSliceSlot& Slot, const FSliceExtent& Extent) const;
	[[nodiscard]]
	TMap<int32, FRect> ForeignCommentFrames(const TArray<const FSliceMember*>& Placed, const TArray<int32>& SliceGroups) const;
	void AddForeignFrames(const FSliceMember& Member, const TArray<int32>& SliceGroups, TMap<int32, FRect>& Frames) const;
	[[nodiscard]]
	FSliceNeighbourBox NeighbourBox(const FSliceMember& Member, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	TOptional<double> NeighbourEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	TOptional<double> WholeSliceEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	bool IsClearOfSlice(const FSliceNeighbourBox& Box, const FRect& Slice) const;
	[[nodiscard]]
	TOptional<double> FittedSliceEdge(const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours) const;
	[[nodiscard]]
	FSliceFitItems CollectFitItems(const FSliceExtent& Extent) const;
	[[nodiscard]]
	bool IsSliceItem(int32 MemberIndex, const FSliceExtent& Extent) const;
	[[nodiscard]]
	TOptional<FRect> SliceCommentFrame(int32 Group, const FSliceExtent& Extent) const;
	void FitAgainstItems(FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Slice, const TArray<FRect>& Items) const;
	void FitAgainstSliceFrames(
		FSliceEdge& Edge, const FSliceMember& Member, const FRect& Rect, const FRect& Slice, const TArray<TPair<int32, FRect>>& Frames
	) const;
	void FitPlacedWires(FSliceEdge& Edge, const FSliceNeighbours& Neighbours, const FRect& Slice, const TArray<FRect>& Items) const;
	void AddFitEdge(FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice) const;
	[[nodiscard]]
	TOptional<double> SliceDelta(ESliceSide Side, const FRect& Slice, double Edge) const;
	[[nodiscard]]
	double TargetTopAbove(const FRect& Slice, double Edge) const;
	[[nodiscard]]
	double TargetTopBelow(const FRect& Slice, double Edge) const;
	[[nodiscard]]
	bool IsWantedMove(ESliceSide Side, double Delta) const;
	void MoveSlot(const FSliceSlot& Slot, double Delta);

	[[nodiscard]]
	TArray<int32> JoinHeadsInRankOrder() const;
	void ClearJoinCollision(int32 Head);
	[[nodiscard]]
	bool DoesJoinCollide(int32 Head) const;
	[[nodiscard]]
	bool DoesRectTouchOtherJoin(const FRect& Rect, int32 Head) const;
	void MoveJoin(int32 Head, double Delta);

	[[nodiscard]]
	bool UsesFit() const;
	[[nodiscard]]
	bool MovesTowardSpine() const;
	[[nodiscard]]
	bool RespectsComments() const;
	[[nodiscard]]
	double Cell() const;

	FLayoutBuilder& Layout;
	const FSliceComments& Comments;
	int32 ComponentIndex{ INDEX_NONE };
	double Gap{ 0.0 };
	TMap<int32, int32> JoinHeads;
	TArray<FSliceMember> Members;
	TArray<FSliceFitWire> FitWires;
};

FLayoutBuilder::FBranchSliceSeparator::FBranchSliceSeparator(
	FLayoutBuilder& InLayout, const FSliceComments& InComments, const FComponentState& Component
)
	: Layout(InLayout)
	, Comments(InComments)
	, ComponentIndex(InLayout.Nodes[Component.Nodes[0]].Component)
	, Gap(InLayout.LayoutCell() * static_cast<double>(InLayout.Settings.BranchSliceGapCells))
	, JoinHeads(InLayout.Settings.bBranchSlicesClearOverlapOnly ? InLayout.BuildSliceJoins(Component) : TMap<int32, int32>{})
{
	AddNodeMembers(Component);
	AddExecutionEdgeMembers();
	AddDataChainMembers();
	AddFitWires();
}

int32 FLayoutBuilder::FBranchSliceSeparator::JoinOf(const int32 NodeIndex) const
{
	const int32* Head = JoinHeads.Find(NodeIndex);
	return Head != nullptr ? *Head : INDEX_NONE;
}

void FLayoutBuilder::FBranchSliceSeparator::AddNodeMembers(const FComponentState& Component)
{
	for (const int32 NodeIndex : Component.Nodes)
	{
		const FNodeState& Node = Layout.Nodes[NodeIndex];
		if (Layout.IsExecutionParticipant(Node))
		{
			Members.Add(ExecutionNodeMember(NodeIndex));
			continue;
		}
		if (Node.bPlaced) { Members.Add(DataNodeMember(NodeIndex)); }
	}
}

FSliceMember FLayoutBuilder::FBranchSliceSeparator::ExecutionNodeMember(const int32 NodeIndex) const
{ return FSliceMember{ NodeIndex, INDEX_NONE, Layout.Nodes[NodeIndex].SliceKey, JoinOf(NodeIndex) }; }

FSliceMember FLayoutBuilder::FBranchSliceSeparator::DataNodeMember(const int32 NodeIndex) const
{
	const int32 Owner = Layout.ResolveSliceOwner(NodeIndex);
	if (Owner == INDEX_NONE) { return FSliceMember{ NodeIndex, INDEX_NONE, TArray<int32>{ 0 }, INDEX_NONE }; }
	return FSliceMember{ NodeIndex, INDEX_NONE, Layout.Nodes[Owner].SliceKey, JoinOf(Owner) };
}

void FLayoutBuilder::FBranchSliceSeparator::AddExecutionEdgeMembers()
{
	for (const FExecutionEdgeState& Edge : Layout.ExecutionEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex) { AddExecutionEdgeVertices(Edge); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddExecutionEdgeVertices(const FExecutionEdgeState& Edge)
{
	const TArray<int32>& SourceKey = Layout.Nodes[Edge.SourceNode].SliceKey;
	const TArray<int32>& TargetKey = Layout.Nodes[Edge.TargetNode].SliceKey;
	const ESliceMembership Membership = WireMembership(SourceKey, TargetKey);
	const TArray<int32>& Key = Membership == ESliceMembership::Leaving ? SourceKey : TargetKey;
	for (const int32 Vertex : ChainMiddle(Edge.Chain))
	{
		Members.Add(FSliceMember{ INDEX_NONE, Vertex, Key, JoinOf(Edge.TargetNode), Membership });
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddDataChainMembers()
{
	if (!Layout.UsesDataVirtualChains()) { return; }
	for (const FDataChainState& Chain : Layout.DataChains)
	{
		if (Layout.Nodes[Chain.SourceNode].Component == ComponentIndex) { AddDataChainVertices(Chain); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddDataChainVertices(const FDataChainState& Chain)
{
	for (int32 Index = 1; Index < Chain.Vertices.Num(); ++Index)
	{
		const int32 Vertex = Chain.Vertices[Index];
		Members.Add(MergeReaders(Vertex, LaterReaders(Chain, Vertex)));
	}
}

TArray<FSliceReader> FLayoutBuilder::FBranchSliceSeparator::LaterReaders(const FDataChainState& Chain, const int32 Vertex) const
{
	const TArray<int32>& SourceKey = Layout.Nodes[Chain.SourceNode].SliceKey;
	const int32 Rank = Layout.Vertices[Vertex].Rank;
	TArray<FSliceReader> Readers;
	for (const int32 EdgeIndex : Chain.Edges)
	{
		const int32 TargetNode = Layout.DataEdges[EdgeIndex].TargetNode;
		if (Layout.Nodes[TargetNode].Rank > Rank) { Readers.Add(ReaderOf(SourceKey, TargetNode)); }
	}
	return Readers;
}

FSliceReader FLayoutBuilder::FBranchSliceSeparator::ReaderOf(const TArray<int32>& SourceKey, const int32 TargetNode) const
{
	const TArray<int32>& TargetKey = Layout.Nodes[TargetNode].SliceKey;
	const ESliceMembership Membership = WireMembership(SourceKey, TargetKey);
	const TArray<int32>& Key = Membership == ESliceMembership::Leaving ? SourceKey : TargetKey;
	return FSliceReader{ Key, JoinOf(TargetNode), Membership };
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitWires()
{
	if (Layout.Settings.BranchSlicePacking != EBranchSlicePacking::ColumnsAndWires) { return; }
	const FSliceMemberIndex Index = IndexMembers();
	for (const FExecutionEdgeState& Edge : Layout.ExecutionEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex)
		{
			AddFitPath(MakeFitPath(Edge, EVertexAnchor::Origin), Index);
		}
	}
	for (const FDataEdgeState& Edge : Layout.DataEdges)
	{
		if (Layout.Nodes[Edge.SourceNode].Component == ComponentIndex)
		{
			AddFitPath(MakeFitPath(Edge, EVertexAnchor::Centre), Index);
		}
	}
}

FSliceMemberIndex FLayoutBuilder::FBranchSliceSeparator::IndexMembers() const
{
	FSliceMemberIndex Index;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (Member.Node != INDEX_NONE)
		{
			Index.NodeMembers.Add(Member.Node, MemberIndex);
			continue;
		}
		Index.VertexMembers.Add(Member.Vertex, MemberIndex);
	}
	return Index;
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitPath(const FSliceFitPath& Path, const FSliceMemberIndex& Index)
{
	const int32* SourceMember = Index.NodeMembers.Find(Path.SourceNode);
	const int32* TargetMember = Index.NodeMembers.Find(Path.TargetNode);
	if (SourceMember == nullptr || TargetMember == nullptr) { return; }
	int32 Previous = *SourceMember;
	FVector2D PreviousOffset = PortOffset(Path.SourceNode, Path.SourcePort);
	for (const int32 Vertex : Path.Middle)
	{
		const int32* Member = Index.VertexMembers.Find(Vertex);
		if (Member == nullptr) { return; }
		const FVector2D Offset = VertexAnchorOffset(Vertex, Path.MiddleAnchor);
		FitWires.Add(FSliceFitWire{ Previous, PreviousOffset, *Member, Offset });
		Previous = *Member;
		PreviousOffset = Offset;
	}
	FitWires.Add(FSliceFitWire{ Previous, PreviousOffset, *TargetMember, PortOffset(Path.TargetNode, Path.TargetPort) });
}

FVector2D FLayoutBuilder::FBranchSliceSeparator::VertexAnchorOffset(const int32 Vertex, const EVertexAnchor Anchor) const
{ return Anchor == EVertexAnchor::Centre ? Layout.Vertices[Vertex].Size * 0.5 : FVector2D::ZeroVector; }

FVector2D FLayoutBuilder::FBranchSliceSeparator::PortOffset(const int32 NodeIndex, const int32 PortIndex) const
{ return Layout.GetPort(NodeIndex, PortIndex).Snapshot.Offset; }

FRect FLayoutBuilder::FBranchSliceSeparator::MemberRect(const FSliceMember& Member) const
{
	if (Member.Node != INDEX_NONE)
	{
		const FNodeState& Node = Layout.Nodes[Member.Node];
		return FRect{
			Node.Position.X, Node.Position.Y, Node.Position.X + Node.Snapshot.Size.X, Node.Position.Y + Node.Snapshot.Size.Y
		};
	}
	const FVector2D& Position = Layout.Vertices[Member.Vertex].Position;
	return FRect{ Position.X, Position.Y, Position.X, Position.Y };
}

FVector2D FLayoutBuilder::FBranchSliceSeparator::MemberOrigin(const FSliceMember& Member) const
{ return Member.Node != INDEX_NONE ? Layout.Nodes[Member.Node].Position : Layout.Vertices[Member.Vertex].Position; }

FRect FLayoutBuilder::FBranchSliceSeparator::WireRect(const FSliceFitWire& Wire) const
{
	const FVector2D From = MemberOrigin(Members[Wire.From]) + Wire.FromOffset;
	const FVector2D To = MemberOrigin(Members[Wire.To]) + Wire.ToOffset;
	return FRect{ FMath::Min(From.X, To.X), FMath::Min(From.Y, To.Y), FMath::Max(From.X, To.X), FMath::Max(From.Y, To.Y) };
}

void FLayoutBuilder::FBranchSliceSeparator::MoveMember(const FSliceMember& Member, const double Delta)
{
	if (Member.Node == INDEX_NONE)
	{
		Layout.Vertices[Member.Vertex].Position.Y += Delta;
		return;
	}
	FNodeState& Node = Layout.Nodes[Member.Node];
	Node.Position.Y += Delta;
	if (Node.Vertex != INDEX_NONE) { Layout.Vertices[Node.Vertex].Position.Y += Delta; }
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateSlices()
{
	for (const TArray<int32>& Prefix : CollectSlicePrefixes(Members))
	{
		SeparateChildrenOf(Prefix);
	}
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateChildrenOf(const TArray<int32>& Prefix)
{
	const TArray<int32> ChildIndices = SliceChildIndices(Members, Prefix);
	if (ChildIndices.Num() < 2) { return; }
	const FSlotSides Sides{ AboveSlotCount(Prefix) };
	for (const int32 Child : SliceSlotOrder(ChildIndices, Sides))
	{
		SeparateSlot(FSliceSlot{ Prefix, Child, Sides });
	}
}

int32 FLayoutBuilder::FBranchSliceSeparator::AboveSlotCount(const TArray<int32>& Prefix) const
{
	const int32* AboveCount = Layout.AboveSliceCounts.Find(SliceKeyString(ComponentIndex, Prefix));
	return AboveCount != nullptr ? *AboveCount : 0;
}

void FLayoutBuilder::FBranchSliceSeparator::SeparateSlot(const FSliceSlot& Slot)
{
	const FSliceExtent Extent = MeasureExtent(Slot);
	if (!Extent.Bounds.IsSet()) { return; }
	const FSliceNeighbours Neighbours = CollectNeighbours(Slot, Extent);
	const TOptional<double> Edge = NeighbourEdge(Slot, Extent, Neighbours);
	if (!Edge.IsSet()) { return; }
	const TOptional<double> Delta = SliceDelta(Slot.Side(), Extent.Bounds.GetValue(), Edge.GetValue());
	if (Delta.IsSet()) { MoveSlot(Slot, Delta.GetValue()); }
}

FSliceExtent FLayoutBuilder::FBranchSliceSeparator::MeasureExtent(const FSliceSlot& Slot) const
{
	FSliceExtent Extent;
	Extent.InSlice.Init(false, Members.Num());
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (!IsInChildSlice(Member, Slot)) { continue; }
		if (Member.Membership == ESliceMembership::Leaving)
		{
			AddLeavingWidth(Member, Extent);
			continue;
		}
		AddSliceMember(MemberIndex, Extent);
	}
	Extent.NarrowToOwnWidth();
	return Extent;
}

void FLayoutBuilder::FBranchSliceSeparator::AddLeavingWidth(const FSliceMember& Member, FSliceExtent& Extent) const
{
	if (MovesTowardSpine() && Member.Join == INDEX_NONE) { Extent.AddOwnWidth(MemberRect(Member)); }
}

void FLayoutBuilder::FBranchSliceSeparator::AddSliceMember(const int32 MemberIndex, FSliceExtent& Extent) const
{
	const FSliceMember& Member = Members[MemberIndex];
	Extent.InSlice[MemberIndex] = true;
	AddMemberGroups(Member, Extent.Groups);
	const FRect Rect = MemberRect(Member);
	Extent.AddSliceRect(Rect);
	if (Member.Join == INDEX_NONE) { Extent.AddOwnWidth(Rect); }
}

void FLayoutBuilder::FBranchSliceSeparator::AddMemberGroups(const FSliceMember& Member, TArray<int32>& Groups) const
{
	if (!RespectsComments() || Member.Node == INDEX_NONE) { return; }
	for (const int32 Group : Comments.NodeGroups[Member.Node])
	{
		Groups.AddUnique(Group);
	}
}

FSliceNeighbours FLayoutBuilder::FBranchSliceSeparator::CollectNeighbours(const FSliceSlot& Slot, const FSliceExtent& Extent) const
{
	FSliceNeighbours Neighbours;
	Neighbours.InPlaced.Init(false, Members.Num());
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const FSliceMember& Member = Members[MemberIndex];
		if (!IsSliceNeighbour(Member, Slot)) { continue; }
		Neighbours.Placed.Add(&Member);
		Neighbours.InPlaced[MemberIndex] = true;
	}
	Neighbours.ForeignFrames = ForeignCommentFrames(Neighbours.Placed, Extent.Groups);
	return Neighbours;
}

TMap<int32, FRect> FLayoutBuilder::FBranchSliceSeparator::ForeignCommentFrames(
	const TArray<const FSliceMember*>& Placed, const TArray<int32>& SliceGroups
) const
{
	TMap<int32, FRect> Frames;
	if (!RespectsComments()) { return Frames; }
	for (const FSliceMember* Member : Placed)
	{
		if (Member->Node != INDEX_NONE) { AddForeignFrames(*Member, SliceGroups, Frames); }
	}
	for (TPair<int32, FRect>& Frame : Frames)
	{
		Frame.Value = PadRect(Frame.Value, Comments.Padding);
	}
	return Frames;
}

void FLayoutBuilder::FBranchSliceSeparator::AddForeignFrames(
	const FSliceMember& Member, const TArray<int32>& SliceGroups, TMap<int32, FRect>& Frames
) const
{
	const FRect Rect = MemberRect(Member);
	for (const int32 Group : Comments.NodeGroups[Member.Node])
	{
		if (SliceGroups.Contains(Group)) { continue; }
		if (FRect* Frame = Frames.Find(Group))
		{
			*Frame = UnionRect(*Frame, Rect);
			continue;
		}
		Frames.Add(Group, Rect);
	}
}

FSliceNeighbourBox FLayoutBuilder::FBranchSliceSeparator::NeighbourBox(
	const FSliceMember& Member, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	FSliceNeighbourBox Box{ MemberRect(Member), 0.0 };
	if (!RespectsComments() || Member.Node == INDEX_NONE) { return Box; }
	const TArray<int32>& Groups = Comments.NodeGroups[Member.Node];
	for (const int32 Group : Groups)
	{
		if (const FRect* Frame = Neighbours.ForeignFrames.Find(Group)) { Box.Rect = UnionRect(Box.Rect, *Frame); }
	}
	if (IsOutsideAnySliceComment(Groups, Extent.Groups)) { Box.Reach = Comments.Padding; }
	return Box;
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::NeighbourEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	if (UsesFit()) { return FittedSliceEdge(Slot, Extent, Neighbours); }
	return WholeSliceEdge(Slot, Extent, Neighbours);
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::WholeSliceEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	FSliceEdge Edge{ Slot.Side() };
	for (const FSliceMember* Member : Neighbours.Placed)
	{
		const FSliceNeighbourBox Box = NeighbourBox(*Member, Extent, Neighbours);
		if (!IsClearOfSlice(Box, Extent.Bounds.GetValue())) { Edge.Add(WholeSliceEdgeValue(Edge.Side, Box)); }
	}
	return Edge.Value;
}

bool FLayoutBuilder::FBranchSliceSeparator::IsClearOfSlice(const FSliceNeighbourBox& Box, const FRect& Slice) const
{ return Layout.Settings.bBranchSlicesClearOverlapOnly && IsClearInX(Box, Slice, Cell()); }

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::FittedSliceEdge(
	const FSliceSlot& Slot, const FSliceExtent& Extent, const FSliceNeighbours& Neighbours
) const
{
	const FRect& Slice = Extent.Bounds.GetValue();
	const FSliceFitItems Fit = CollectFitItems(Extent);
	FSliceEdge Edge{ Slot.Side() };
	for (const FSliceMember* Member : Neighbours.Placed)
	{
		const FSliceNeighbourBox Box = NeighbourBox(*Member, Extent, Neighbours);
		FitAgainstItems(Edge, Box, Slice, Fit.Items);
		FitAgainstSliceFrames(Edge, *Member, Box.Rect, Slice, Fit.Frames);
	}
	FitPlacedWires(Edge, Neighbours, Slice, Fit.Items);
	return Edge.Value;
}

FSliceFitItems FLayoutBuilder::FBranchSliceSeparator::CollectFitItems(const FSliceExtent& Extent) const
{
	FSliceFitItems Fit;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		if (IsSliceItem(MemberIndex, Extent)) { Fit.Items.Add(MemberRect(Members[MemberIndex])); }
	}
	for (const FSliceFitWire& Wire : FitWires)
	{
		if (IsSliceItem(Wire.From, Extent) && IsSliceItem(Wire.To, Extent)) { Fit.Items.Add(WireRect(Wire)); }
	}
	for (const int32 Group : Extent.Groups)
	{
		const TOptional<FRect> Frame = SliceCommentFrame(Group, Extent);
		if (Frame.IsSet()) { Fit.Frames.Add({ Group, PadRect(Frame.GetValue(), Comments.Padding) }); }
	}
	return Fit;
}

bool FLayoutBuilder::FBranchSliceSeparator::IsSliceItem(const int32 MemberIndex, const FSliceExtent& Extent) const
{
	const bool bOwnsItsColumns = Members[MemberIndex].Join == INDEX_NONE || !Extent.OwnWidth.IsSet();
	return Extent.InSlice[MemberIndex] && bOwnsItsColumns;
}

TOptional<FRect> FLayoutBuilder::FBranchSliceSeparator::SliceCommentFrame(const int32 Group, const FSliceExtent& Extent) const
{
	TOptional<FRect> Frame;
	for (int32 MemberIndex = 0; MemberIndex < Members.Num(); ++MemberIndex)
	{
		const int32 Node = Members[MemberIndex].Node;
		if (!Extent.InSlice[MemberIndex] || Node == INDEX_NONE || !Comments.NodeGroups[Node].Contains(Group)) { continue; }
		const FRect Rect = MemberRect(Members[MemberIndex]);
		Frame = Frame.IsSet() ? UnionRect(Frame.GetValue(), Rect) : Rect;
	}
	return Frame;
}

void FLayoutBuilder::FBranchSliceSeparator::FitAgainstItems(
	FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Slice, const TArray<FRect>& Items
) const
{
	for (const FRect& Item : Items)
	{
		AddFitEdge(Edge, Other, Item, Slice);
	}
}

void FLayoutBuilder::FBranchSliceSeparator::FitAgainstSliceFrames(
	FSliceEdge& Edge, const FSliceMember& Member, const FRect& Rect, const FRect& Slice, const TArray<TPair<int32, FRect>>& Frames
) const
{
	if (Member.Node == INDEX_NONE) { return; }
	const FSliceNeighbourBox Other{ Rect, 0.0 };
	for (const TPair<int32, FRect>& Frame : Frames)
	{
		if (!Comments.NodeGroups[Member.Node].Contains(Frame.Key)) { AddFitEdge(Edge, Other, Frame.Value, Slice); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::FitPlacedWires(
	FSliceEdge& Edge, const FSliceNeighbours& Neighbours, const FRect& Slice, const TArray<FRect>& Items
) const
{
	for (const FSliceFitWire& Wire : FitWires)
	{
		if (Neighbours.InPlaced[Wire.From] && Neighbours.InPlaced[Wire.To])
		{
			FitAgainstItems(Edge, FSliceNeighbourBox{ WireRect(Wire), 0.0 }, Slice, Items);
		}
	}
}

void FLayoutBuilder::FBranchSliceSeparator::AddFitEdge(
	FSliceEdge& Edge, const FSliceNeighbourBox& Other, const FRect& Own, const FRect& Slice
) const
{
	if (!IsClearInX(Other, Own, Cell())) { Edge.Add(FitEdgeValue(Edge.Side, Other, Own, Slice)); }
}

TOptional<double> FLayoutBuilder::FBranchSliceSeparator::SliceDelta(const ESliceSide Side, const FRect& Slice, const double Edge) const
{
	const double TargetTop = Side == ESliceSide::Above ? TargetTopAbove(Slice, Edge) : TargetTopBelow(Slice, Edge);
	const double Delta = TargetTop - Slice.Top;
	if (!IsWantedMove(Side, Delta)) { return {}; }
	return Delta;
}

double FLayoutBuilder::FBranchSliceSeparator::TargetTopAbove(const FRect& Slice, const double Edge) const
{
	const double Height = Slice.Bottom - Slice.Top;
	const double Nearest = FMath::FloorToDouble((Edge - Gap - Height) / Cell()) * Cell();
	if (MovesTowardSpine()) { return Nearest; }
	return FMath::Min(Nearest, FMath::FloorToDouble(Slice.Top / Cell()) * Cell());
}

double FLayoutBuilder::FBranchSliceSeparator::TargetTopBelow(const FRect& Slice, const double Edge) const
{
	const double Nearest = SnapUp(Edge + Gap, Cell());
	if (MovesTowardSpine()) { return Nearest; }
	return FMath::Max(Nearest, SnapUp(Slice.Top, Cell()));
}

bool FLayoutBuilder::FBranchSliceSeparator::IsWantedMove(const ESliceSide Side, const double Delta) const
{
	if (MovesTowardSpine()) { return !FMath::IsNearlyZero(Delta); }
	return Side == ESliceSide::Above ? Delta < 0.0 : Delta > 0.0;
}

void FLayoutBuilder::FBranchSliceSeparator::MoveSlot(const FSliceSlot& Slot, const double Delta)
{
	for (const FSliceMember& Member : Members)
	{
		if (IsInChildSlice(Member, Slot)) { MoveMember(Member, Delta); }
	}
}

void FLayoutBuilder::FBranchSliceSeparator::ClearJoinCollisions()
{
	for (const int32 Head : JoinHeadsInRankOrder())
	{
		ClearJoinCollision(Head);
	}
}

TArray<int32> FLayoutBuilder::FBranchSliceSeparator::JoinHeadsInRankOrder() const
{
	TArray<int32> Heads;
	for (const TPair<int32, int32>& Pair : JoinHeads)
	{
		Heads.AddUnique(Pair.Value);
	}
	const TArray<FNodeState>& Nodes = Layout.Nodes;
	Heads.Sort(
		[&Nodes](const int32 A, const int32 B)
		{
			if (Nodes[A].Rank != Nodes[B].Rank) { return Nodes[A].Rank < Nodes[B].Rank; }
			return StableLess(Nodes[A].Snapshot.Key.Value, Nodes[B].Snapshot.Key.Value);
		}
	);
	return Heads;
}

void FLayoutBuilder::FBranchSliceSeparator::ClearJoinCollision(const int32 Head)
{
	if (!DoesJoinCollide(Head)) { return; }
	const FNodeState& HeadNode = Layout.Nodes[Head];
	const double Step = Layout.IsSliceAbove(HeadNode.Component, HeadNode.SliceKey) ? -Cell() : Cell();
	int32 Steps = 0;
	do
	{
		MoveJoin(Head, Step);
		++Steps;
	}
	while (Steps < MaxSliceJoinSteps && DoesJoinCollide(Head));
	if (DoesJoinCollide(Head)) { MoveJoin(Head, -Step * static_cast<double>(Steps)); }
}

bool FLayoutBuilder::FBranchSliceSeparator::DoesJoinCollide(const int32 Head) const
{
	for (const FSliceMember& Member : Members)
	{
		if (Member.Node == INDEX_NONE || Member.Join != Head) { continue; }
		if (DoesRectTouchOtherJoin(MemberRect(Member), Head)) { return true; }
	}
	return false;
}

bool FLayoutBuilder::FBranchSliceSeparator::DoesRectTouchOtherJoin(const FRect& Rect, const int32 Head) const
{
	for (const FSliceMember& Other : Members)
	{
		if (Other.Node == INDEX_NONE || Other.Join == Head) { continue; }
		if (!AreRectsApart(Rect, MemberRect(Other), Cell())) { return true; }
	}
	return false;
}

void FLayoutBuilder::FBranchSliceSeparator::MoveJoin(const int32 Head, const double Delta)
{
	for (const FSliceMember& Member : Members)
	{
		if (Member.Join == Head) { MoveMember(Member, Delta); }
	}
}

bool FLayoutBuilder::FBranchSliceSeparator::UsesFit() const
{ return Layout.Settings.BranchSlicePacking != EBranchSlicePacking::WholeSlice; }

bool FLayoutBuilder::FBranchSliceSeparator::MovesTowardSpine() const
{ return Layout.Settings.bBranchSlicesMoveTowardSpine; }

bool FLayoutBuilder::FBranchSliceSeparator::RespectsComments() const
{ return Comments.Mode == ESliceCommentMode::Respect; }

double FLayoutBuilder::FBranchSliceSeparator::Cell() const
{ return Layout.LayoutCell(); }

FSliceComments FLayoutBuilder::CollectSliceComments() const
{
	FSliceComments Comments;
	Comments.Padding = Settings.CommentPadding;
	const bool bRespectComments = Settings.CommentPadding > 0.0 && !Snapshot.CommentGroups.IsEmpty();
	if (!bRespectComments) { return Comments; }
	Comments.Mode = ESliceCommentMode::Respect;
	Comments.NodeGroups.SetNum(Nodes.Num());
	for (int32 GroupIndex = 0; GroupIndex < Snapshot.CommentGroups.Num(); ++GroupIndex)
	{
		for (const FNodeKey& Key : Snapshot.CommentGroups[GroupIndex].Members)
		{
			if (const int32* NodeIndex = NodeByKey.Find(Key)) { Comments.NodeGroups[*NodeIndex].AddUnique(GroupIndex); }
		}
	}
	return Comments;
}

void FLayoutBuilder::SeparateBranchSlices()
{
	if (!UsesBranchSlices()) { return; }
	const FSliceComments Comments = CollectSliceComments();
	for (const FComponentState& Component : Components)
	{
		if (!HasExecutionParticipant(Component)) { continue; }
		FBranchSliceSeparator Separator(*this, Comments, Component);
		Separator.SeparateSlices();
		Separator.ClearJoinCollisions();
	}
}

