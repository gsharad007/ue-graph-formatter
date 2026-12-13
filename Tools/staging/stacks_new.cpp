enum class EReaderChange : uint8
{
	Unchanged,
	Changed,
};

class FLayoutBuilder::FInputStackBuilder
{
public:
	explicit FInputStackBuilder(FLayoutBuilder& InLayout);

	void Build();

private:
	[[nodiscard]]
	bool IsStackedInput(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsExecutionNode(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsKeyLess(int32 A, int32 B) const;
	[[nodiscard]]
	int32 ExecutionOrderOf(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsEarlierExecution(int32 A, int32 B) const;
	[[nodiscard]]
	bool IsCloserReader(int32 Reader, int32 Hops, int32 BestReader, int32 BestHops) const;
	[[nodiscard]]
	int32 SameComponentTarget(int32 NodeIndex, int32 EdgeIndex) const;
	[[nodiscard]]
	int32 PortOrderInto(int32 Source, int32 Target) const;

	void ResetStacks();
	void SeedDirectReaders();
	void SeedDirectReader(int32 NodeIndex);
	void PropagateReaders();
	[[nodiscard]]
	EReaderChange PropagateReadersOnce();
	[[nodiscard]]
	EReaderChange PropagateReaderInto(int32 NodeIndex);

	void AssignChainOwners();
	[[nodiscard]]
	int32 ChainOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	int32 NextStackedOnChain(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsOneStepCloserOnChain(int32 NodeIndex, int32 Target) const;
	[[nodiscard]]
	TArray<int32> CollectUnreadInputs() const;
	void AssignUnreadOwners();
	[[nodiscard]]
	int32 UnreadOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	bool IsOwnedThrough(int32 Start, int32 NodeIndex) const;

	void MoveSharedInputsToFork();
	[[nodiscard]]
	int32 ForkOwnerOf(int32 NodeIndex) const;
	[[nodiscard]]
	TArray<int32> ExecutionReadersThrough(int32 NodeIndex) const;
	[[nodiscard]]
	TArray<int32> SharedSliceKeyPrefix(const TArray<int32>& Readers) const;
	[[nodiscard]]
	bool IsAnyReaderAt(const TArray<int32>& Readers, const TArray<int32>& Prefix) const;
	[[nodiscard]]
	int32 FirstReaderRank(const TArray<int32>& Readers) const;
	[[nodiscard]]
	int32 LatestForkBefore(int32 Component, const TArray<int32>& Prefix, int32 FirstRank) const;
	[[nodiscard]]
	bool IsLaterFork(int32 Candidate, int32 Best) const;
	void ApplyForkOwners(const TArray<int32>& Fork);
	[[nodiscard]]
	bool IsForkedThroughOwner(int32 NodeIndex, const TArray<int32>& Fork) const;

	void LinkStackChildren();
	void SortStackChildren();
	void SizeStackBlocks();
	[[nodiscard]]
	double StackColumnWidth(const TArray<int32>& Layer);
	void PackLayerStacks(const TArray<int32>& Layer, double ColumnWidth);
	void LayoutLooseStacks();

	FLayoutBuilder& Layout;
	TArray<int32> Earliest;
	TArray<int32> Distance;
};

FLayoutBuilder::FInputStackBuilder::FInputStackBuilder(FLayoutBuilder& InLayout)
	: Layout(InLayout)
{
	Earliest.Init(INDEX_NONE, Layout.Nodes.Num());
	Distance.Init(MAX_int32, Layout.Nodes.Num());
}

void FLayoutBuilder::FInputStackBuilder::Build()
{
	ResetStacks();
	SeedDirectReaders();
	PropagateReaders();
	AssignChainOwners();
	AssignUnreadOwners();
	if (Layout.UsesDocumentRule(EDocumentRule::SharedInputsAtFork) && Layout.UsesBranchSlices()) { MoveSharedInputsToFork(); }
	LinkStackChildren();
	SortStackChildren();
	SizeStackBlocks();
	LayoutLooseStacks();
}

bool FLayoutBuilder::FInputStackBuilder::IsStackedInput(const int32 NodeIndex) const
{
	const FNodeState& Node = Layout.Nodes[NodeIndex];
	return Node.Snapshot.bIsPure && !Layout.IsExecutionParticipant(Node);
}

bool FLayoutBuilder::FInputStackBuilder::IsExecutionNode(const int32 NodeIndex) const
{ return Layout.IsExecutionParticipant(Layout.Nodes[NodeIndex]); }

bool FLayoutBuilder::FInputStackBuilder::IsKeyLess(const int32 A, const int32 B) const
{ return StableLess(Layout.Nodes[A].Snapshot.Key.Value, Layout.Nodes[B].Snapshot.Key.Value); }

int32 FLayoutBuilder::FInputStackBuilder::ExecutionOrderOf(const int32 NodeIndex) const
{
	const int32 Vertex = Layout.Nodes[NodeIndex].Vertex;
	return Vertex != INDEX_NONE ? Layout.Vertices[Vertex].Order : MAX_int32;
}

bool FLayoutBuilder::FInputStackBuilder::IsEarlierExecution(const int32 A, const int32 B) const
{
	const int32 RankA = Layout.Nodes[A].Rank;
	const int32 RankB = Layout.Nodes[B].Rank;
	if (RankA != RankB) { return RankA < RankB; }
	const int32 OrderA = ExecutionOrderOf(A);
	const int32 OrderB = ExecutionOrderOf(B);
	if (OrderA != OrderB) { return OrderA < OrderB; }
	return IsKeyLess(A, B);
}

bool FLayoutBuilder::FInputStackBuilder::IsCloserReader(
	const int32 Reader, const int32 Hops, const int32 BestReader, const int32 BestHops
) const
{
	if (BestReader == INDEX_NONE) { return true; }
	if (Reader != BestReader) { return IsEarlierExecution(Reader, BestReader); }
	return Hops < BestHops;
}

int32 FLayoutBuilder::FInputStackBuilder::SameComponentTarget(const int32 NodeIndex, const int32 EdgeIndex) const
{
	const int32 Target = Layout.DataEdges[EdgeIndex].TargetNode;
	const bool bSameComponent = Layout.Nodes[Target].Component == Layout.Nodes[NodeIndex].Component;
	return Target != NodeIndex && bSameComponent ? Target : INDEX_NONE;
}

int32 FLayoutBuilder::FInputStackBuilder::PortOrderInto(const int32 Source, const int32 Target) const
{
	int32 Order = MAX_int32;
	for (const int32 EdgeIndex : Layout.Nodes[Source].DataOut)
	{
		const FDataEdgeState& Edge = Layout.DataEdges[EdgeIndex];
		if (Edge.TargetNode == Target)
		{
			Order = FMath::Min(Order, Layout.GetPort(Edge.TargetNode, Edge.TargetPort).Snapshot.SemanticOrder);
		}
	}
	return Order;
}

void FLayoutBuilder::FInputStackBuilder::ResetStacks()
{
	for (FNodeState& Node : Layout.Nodes)
	{
		Node.StackOwner = INDEX_NONE;
		Node.StackChildren.Reset();
	}
}

void FLayoutBuilder::FInputStackBuilder::SeedDirectReaders()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex)) { SeedDirectReader(NodeIndex); }
	}
}

void FLayoutBuilder::FInputStackBuilder::SeedDirectReader(const int32 NodeIndex)
{
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsExecutionNode(Target)) { continue; }
		if (!IsCloserReader(Target, 1, Earliest[NodeIndex], Distance[NodeIndex])) { continue; }
		Earliest[NodeIndex] = Target;
		Distance[NodeIndex] = 1;
	}
}

void FLayoutBuilder::FInputStackBuilder::PropagateReaders()
{
	EReaderChange Change = EReaderChange::Changed;
	while (Change == EReaderChange::Changed)
	{
		Change = PropagateReadersOnce();
	}
}

EReaderChange FLayoutBuilder::FInputStackBuilder::PropagateReadersOnce()
{
	EReaderChange Change = EReaderChange::Unchanged;
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && PropagateReaderInto(NodeIndex) == EReaderChange::Changed) { Change = EReaderChange::Changed; }
	}
	return Change;
}

EReaderChange FLayoutBuilder::FInputStackBuilder::PropagateReaderInto(const int32 NodeIndex)
{
	EReaderChange Change = EReaderChange::Unchanged;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsStackedInput(Target) || Earliest[Target] == INDEX_NONE) { continue; }
		const int32 Hops = Distance[Target] + 1;
		if (!IsCloserReader(Earliest[Target], Hops, Earliest[NodeIndex], Distance[NodeIndex])) { continue; }
		Earliest[NodeIndex] = Earliest[Target];
		Distance[NodeIndex] = Hops;
		Change = EReaderChange::Changed;
	}
	return Change;
}

void FLayoutBuilder::FInputStackBuilder::AssignChainOwners()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Earliest[NodeIndex] != INDEX_NONE)
		{
			Layout.Nodes[NodeIndex].StackOwner = ChainOwnerOf(NodeIndex);
		}
	}
}

int32 FLayoutBuilder::FInputStackBuilder::ChainOwnerOf(const int32 NodeIndex) const
{ return Distance[NodeIndex] == 1 ? Earliest[NodeIndex] : NextStackedOnChain(NodeIndex); }

int32 FLayoutBuilder::FInputStackBuilder::NextStackedOnChain(const int32 NodeIndex) const
{
	int32 Best = INDEX_NONE;
	int32 BestPort = MAX_int32;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsOneStepCloserOnChain(NodeIndex, Target)) { continue; }
		const int32 Port = PortOrderInto(NodeIndex, Target);
		if (Best == INDEX_NONE || Port < BestPort || (Port == BestPort && IsKeyLess(Target, Best)))
		{
			Best = Target;
			BestPort = Port;
		}
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsOneStepCloserOnChain(const int32 NodeIndex, const int32 Target) const
{
	return IsStackedInput(Target) && Earliest[Target] == Earliest[NodeIndex] && Distance[Target] == Distance[NodeIndex] - 1;
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::CollectUnreadInputs() const
{
	TArray<int32> Unread;
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Earliest[NodeIndex] == INDEX_NONE) { Unread.Add(NodeIndex); }
	}
	Unread.Sort([this](const int32 A, const int32 B) { return IsKeyLess(A, B); });
	return Unread;
}

void FLayoutBuilder::FInputStackBuilder::AssignUnreadOwners()
{
	for (const int32 NodeIndex : CollectUnreadInputs())
	{
		Layout.Nodes[NodeIndex].StackOwner = UnreadOwnerOf(NodeIndex);
	}
}

int32 FLayoutBuilder::FInputStackBuilder::UnreadOwnerOf(const int32 NodeIndex) const
{
	int32 Best = INDEX_NONE;
	for (const int32 EdgeIndex : Layout.Nodes[NodeIndex].DataOut)
	{
		const int32 Target = SameComponentTarget(NodeIndex, EdgeIndex);
		if (Target == INDEX_NONE || !IsStackedInput(Target) || IsOwnedThrough(Target, NodeIndex)) { continue; }
		if (Best == INDEX_NONE || IsKeyLess(Target, Best)) { Best = Target; }
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsOwnedThrough(const int32 Start, const int32 NodeIndex) const
{
	int32 Current = Start;
	for (int32 Step = 0; Current != INDEX_NONE && Step < Layout.Nodes.Num(); ++Step)
	{
		if (Current == NodeIndex) { return true; }
		Current = Layout.Nodes[Current].StackOwner;
	}
	return false;
}

void FLayoutBuilder::FInputStackBuilder::MoveSharedInputsToFork()
{
	TArray<int32> Fork;
	Fork.Init(INDEX_NONE, Layout.Nodes.Num());
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		Fork[NodeIndex] = ForkOwnerOf(NodeIndex);
	}
	ApplyForkOwners(Fork);
}

int32 FLayoutBuilder::FInputStackBuilder::ForkOwnerOf(const int32 NodeIndex) const
{
	if (!IsStackedInput(NodeIndex) || Earliest[NodeIndex] == INDEX_NONE) { return INDEX_NONE; }
	const TArray<int32> Readers = ExecutionReadersThrough(NodeIndex);
	if (Readers.Num() < 2) { return INDEX_NONE; }
	const TArray<int32> Prefix = SharedSliceKeyPrefix(Readers);
	if (Prefix.IsEmpty() || IsAnyReaderAt(Readers, Prefix)) { return INDEX_NONE; }
	return LatestForkBefore(Layout.Nodes[NodeIndex].Component, Prefix, FirstReaderRank(Readers));
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::ExecutionReadersThrough(const int32 NodeIndex) const
{
	TArray<int32> Readers;
	TArray<int32> Pending{ NodeIndex };
	TSet<int32> Seen{ NodeIndex };
	while (!Pending.IsEmpty())
	{
		const int32 Current = Pending.Pop(EAllowShrinking::No);
		for (const int32 EdgeIndex : Layout.Nodes[Current].DataOut)
		{
			const int32 Target = SameComponentTarget(Current, EdgeIndex);
			if (Target == INDEX_NONE || Seen.Contains(Target)) { continue; }
			Seen.Add(Target);
			if (IsExecutionNode(Target)) { Readers.Add(Target); }
			else if (IsStackedInput(Target)) { Pending.Add(Target); }
		}
	}
	return Readers;
}

TArray<int32> FLayoutBuilder::FInputStackBuilder::SharedSliceKeyPrefix(const TArray<int32>& Readers) const
{
	TArray<int32> Prefix = Layout.Nodes[Readers[0]].SliceKey;
	for (const int32 Reader : Readers)
	{
		Prefix.SetNum(SharedPrefixLength(Prefix, Layout.Nodes[Reader].SliceKey));
	}
	return Prefix;
}

bool FLayoutBuilder::FInputStackBuilder::IsAnyReaderAt(const TArray<int32>& Readers, const TArray<int32>& Prefix) const
{
	return Readers.ContainsByPredicate([this, &Prefix](const int32 Reader) { return Layout.Nodes[Reader].SliceKey == Prefix; });
}

int32 FLayoutBuilder::FInputStackBuilder::FirstReaderRank(const TArray<int32>& Readers) const
{
	int32 FirstRank = MAX_int32;
	for (const int32 Reader : Readers)
	{
		FirstRank = FMath::Min(FirstRank, Layout.Nodes[Reader].Rank);
	}
	return FirstRank;
}

int32 FLayoutBuilder::FInputStackBuilder::LatestForkBefore(
	const int32 Component, const TArray<int32>& Prefix, const int32 FirstRank
) const
{
	int32 Best = INDEX_NONE;
	for (const int32 Candidate : Layout.Components[Component].Nodes)
	{
		const FNodeState& Node = Layout.Nodes[Candidate];
		if (!Layout.IsExecutionParticipant(Node) || Node.SliceKey != Prefix || Node.Rank >= FirstRank) { continue; }
		if (Best == INDEX_NONE || IsLaterFork(Candidate, Best)) { Best = Candidate; }
	}
	return Best;
}

bool FLayoutBuilder::FInputStackBuilder::IsLaterFork(const int32 Candidate, const int32 Best) const
{
	const int32 CandidateRank = Layout.Nodes[Candidate].Rank;
	const int32 BestRank = Layout.Nodes[Best].Rank;
	return CandidateRank > BestRank || (CandidateRank == BestRank && IsKeyLess(Candidate, Best));
}

void FLayoutBuilder::FInputStackBuilder::ApplyForkOwners(const TArray<int32>& Fork)
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (Fork[NodeIndex] != INDEX_NONE && !IsForkedThroughOwner(NodeIndex, Fork))
		{
			Layout.Nodes[NodeIndex].StackOwner = Fork[NodeIndex];
		}
	}
}

bool FLayoutBuilder::FInputStackBuilder::IsForkedThroughOwner(const int32 NodeIndex, const TArray<int32>& Fork) const
{
	const int32 Owner = Layout.Nodes[NodeIndex].StackOwner;
	return Owner != INDEX_NONE && !IsExecutionNode(Owner) && Fork[Owner] != INDEX_NONE;
}

void FLayoutBuilder::FInputStackBuilder::LinkStackChildren()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		const int32 Owner = Layout.Nodes[NodeIndex].StackOwner;
		if (Owner != INDEX_NONE) { Layout.Nodes[Owner].StackChildren.Add(NodeIndex); }
	}
}

void FLayoutBuilder::FInputStackBuilder::SortStackChildren()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		Layout.Nodes[NodeIndex].StackChildren.Sort(
			[this, NodeIndex](const int32 A, const int32 B)
			{
				const int32 Left = PortOrderInto(A, NodeIndex);
				const int32 Right = PortOrderInto(B, NodeIndex);
				return Left != Right ? Left < Right : IsKeyLess(A, B);
			}
		);
	}
}

void FLayoutBuilder::FInputStackBuilder::SizeStackBlocks()
{
	for (const FComponentState& Component : Layout.Components)
	{
		for (const TArray<int32>& Layer : Component.Layers)
		{
			PackLayerStacks(Layer, StackColumnWidth(Layer));
		}
	}
}

double FLayoutBuilder::FInputStackBuilder::StackColumnWidth(const TArray<int32>& Layer)
{
	double ColumnWidth = 0.0;
	for (const int32 VertexIndex : Layer)
	{
		const FVertexState& Vertex = Layout.Vertices[VertexIndex];
		ColumnWidth = FMath::Max(ColumnWidth, Vertex.Size.X);
		if (Vertex.bVirtual) { continue; }
		for (const int32 Child : Layout.Nodes[Vertex.Node].StackChildren)
		{
			ColumnWidth = FMath::Max(ColumnWidth, Layout.LayoutStackNaturally(Child).X);
		}
	}
	return ColumnWidth;
}

void FLayoutBuilder::FInputStackBuilder::PackLayerStacks(const TArray<int32>& Layer, const double ColumnWidth)
{
	for (const int32 VertexIndex : Layer)
	{
		FVertexState& Vertex = Layout.Vertices[VertexIndex];
		if (Vertex.bVirtual || Layout.Nodes[Vertex.Node].StackChildren.IsEmpty()) { continue; }
		const FVector2D Block = Layout.PackStackChildren(Vertex.Node, ColumnWidth);
		FNodeState& Node = Layout.Nodes[Vertex.Node];
		Node.StackBlock = Block;
		Vertex.Above = Node.StackAbove;
		Vertex.Size = FVector2D{ Block.X, Block.Y - Vertex.Above };
	}
}

void FLayoutBuilder::FInputStackBuilder::LayoutLooseStacks()
{
	for (int32 NodeIndex = 0; NodeIndex < Layout.Nodes.Num(); ++NodeIndex)
	{
		if (IsStackedInput(NodeIndex) && Layout.Nodes[NodeIndex].StackOwner == INDEX_NONE)
		{
			(void)Layout.LayoutStackNaturally(NodeIndex);
		}
	}
}

void FLayoutBuilder::BuildInputStacks()
{
	if (!UsesInputStacks()) { return; }
	FInputStackBuilder(*this).Build();
}

