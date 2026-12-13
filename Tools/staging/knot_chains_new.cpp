class FAuthoredKnotChains
{
public:
	FAuthoredKnotChains(
		TConstArrayView<FAdapterNodeRecord> Nodes,
		TConstArrayView<FAdapterEdgeRecord> Edges,
		const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
		const TMap<UEdGraphNode*, FVector2D>& InPositions
	);

	[[nodiscard]] TMap<UEdGraphNode*, FVector2D> AlignToReaderColumns() const;

private:
	struct FKnotAnchor
	{
		UEdGraphNode* Knot = nullptr;
		double PinX = 0.0;
		EEdGraphPinDirection KnotPin = EGPD_Output;
	};

	void IndexEdge(const FAdapterEdgeRecord& Edge);
	[[nodiscard]] bool IsKnot(UEdGraphNode* Node) const { return Knots.Contains(Node); }
	[[nodiscard]] bool IsStablyBefore(const UEdGraphNode& Left, const UEdGraphNode& Right) const;
	[[nodiscard]] bool IsReaderEdge(const FAdapterEdgeRecord& Edge) const;
	[[nodiscard]] bool HasReaderBeforeLastKnot(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]] FString StableKeyOf(const UEdGraphNode& Node) const;
	[[nodiscard]] TOptional<double> PinX(const UEdGraphPin* Pin) const;
	[[nodiscard]] TOptional<double> RightmostOutputPinX(const UEdGraphNode& Node, double NodeX) const;
	[[nodiscard]] TOptional<double> RightEdgeX(const UEdGraphNode& Node, double NodeX) const;
	[[nodiscard]] TOptional<double> OutputColumnX(const UEdGraphNode& Node) const;
	[[nodiscard]] TArray<const FAdapterEdgeRecord*> ReaderEdges(UEdGraphNode& Knot) const;
	[[nodiscard]] TOptional<double> LeftmostReaderInputX(UEdGraphNode& Knot) const;
	[[nodiscard]] TOptional<double> RightmostReaderOutputX(UEdGraphNode& Knot) const;
	[[nodiscard]] TOptional<double> SourceOutputX(UEdGraphNode& Knot) const;
	[[nodiscard]] TArray<UEdGraphNode*> ChainStarts() const;
	[[nodiscard]] UEdGraphNode* SoleNextKnot(UEdGraphNode& Knot) const;
	[[nodiscard]] TArray<UEdGraphNode*> WalkChain(UEdGraphNode& Start, TSet<UEdGraphNode*>& Visited) const;
	[[nodiscard]] TArray<FKnotAnchor> BranchingAnchors(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]] TArray<FKnotAnchor> PassThroughAnchors(TConstArrayView<UEdGraphNode*> Chain) const;
	[[nodiscard]] double KnotPinOffsetX(const UEdGraphNode& Knot, EEdGraphPinDirection Direction) const;
	void AddAlignedPosition(const FKnotAnchor& Anchor, TMap<UEdGraphNode*, FVector2D>& Moved) const;

	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> NodeRecords;
	TSet<UEdGraphNode*> Knots;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> IncomingEdges;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> OutgoingEdges;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotPredecessors;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotSuccessors;
};

FAuthoredKnotChains::FAuthoredKnotChains(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
	const TMap<UEdGraphNode*, FVector2D>& InPositions
)
	: PinRecords(InPinRecords)
	, Positions(InPositions)
{
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		NodeRecords.Add(Node.Node, &Node);
		if (Node.Node != nullptr && Node.Node->IsA<UK2Node_Knot>()) { Knots.Add(Node.Node); }
	}
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		IndexEdge(Edge);
	}
	for (TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Pair : IncomingEdges)
	{
		Pair.Value.Sort([](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right) { return Left.Key < Right.Key; });
	}
}

void FAuthoredKnotChains::IndexEdge(const FAdapterEdgeRecord& Edge)
{
	UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	if (IsKnot(Source)) { OutgoingEdges.FindOrAdd(Source).Add(&Edge); }
	if (IsKnot(Target)) { IncomingEdges.FindOrAdd(Target).Add(&Edge); }
	if (IsKnot(Source) && IsKnot(Target))
	{
		KnotSuccessors.FindOrAdd(Source).AddUnique(Target);
		KnotPredecessors.FindOrAdd(Target).AddUnique(Source);
	}
}

FString FAuthoredKnotChains::StableKeyOf(const UEdGraphNode& Node) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	return Record != nullptr ? (*Record)->Key : Node.GetName();
}

bool FAuthoredKnotChains::IsStablyBefore(const UEdGraphNode& Left, const UEdGraphNode& Right) const
{
	return StableKeyOf(Left) < StableKeyOf(Right);
}

bool FAuthoredKnotChains::IsReaderEdge(const FAdapterEdgeRecord& Edge) const
{
	UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	return Target != nullptr && !IsKnot(Target);
}

TOptional<double> FAuthoredKnotChains::PinX(const UEdGraphPin* Pin) const
{
	if (Pin == nullptr) { return {}; }
	const FVector2D* Position = Positions.Find(Pin->GetOwningNodeUnchecked());
	const FAdapterPinRecord* Record = PinRecords.Find(Pin);
	if (Position == nullptr || Record == nullptr) { return {}; }
	return Position->X + Record->Offset.X;
}

TOptional<double> FAuthoredKnotChains::RightmostOutputPinX(const UEdGraphNode& Node, const double NodeX) const
{
	TOptional<double> Rightmost;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin))
		{
			const double X = NodeX + Record->Offset.X;
			Rightmost = FMath::Max(Rightmost.Get(X), X);
		}
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::RightEdgeX(const UEdGraphNode& Node, const double NodeX) const
{
	const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
	if (Record == nullptr) { return {}; }
	return NodeX + (*Record)->Size.X;
}

TOptional<double> FAuthoredKnotChains::OutputColumnX(const UEdGraphNode& Node) const
{
	const FVector2D* Position = Positions.Find(&Node);
	if (Position == nullptr) { return {}; }
	const TOptional<double> PinColumn = RightmostOutputPinX(Node, Position->X);
	return PinColumn.IsSet() ? PinColumn : RightEdgeX(Node, Position->X);
}

TArray<const FAdapterEdgeRecord*> FAuthoredKnotChains::ReaderEdges(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* KnotEdges = OutgoingEdges.Find(&Knot);
	if (KnotEdges == nullptr) { return {}; }
	return KnotEdges->FilterByPredicate([this](const FAdapterEdgeRecord* Edge) { return IsReaderEdge(*Edge); });
}

TOptional<double> FAuthoredKnotChains::LeftmostReaderInputX(UEdGraphNode& Knot) const
{
	TOptional<double> Leftmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = PinX(Edge->InputPin);
		if (X.IsSet()) { Leftmost = FMath::Min(Leftmost.Get(*X), *X); }
	}
	return Leftmost;
}

TOptional<double> FAuthoredKnotChains::RightmostReaderOutputX(UEdGraphNode& Knot) const
{
	TOptional<double> Rightmost;
	for (const FAdapterEdgeRecord* Edge : ReaderEdges(Knot))
	{
		const TOptional<double> X = OutputColumnX(*Edge->InputPin->GetOwningNodeUnchecked());
		if (X.IsSet()) { Rightmost = FMath::Max(Rightmost.Get(*X), *X); }
	}
	return Rightmost;
}

TOptional<double> FAuthoredKnotChains::SourceOutputX(UEdGraphNode& Knot) const
{
	const TArray<const FAdapterEdgeRecord*>* Incoming = IncomingEdges.Find(&Knot);
	if (Incoming == nullptr) { return {}; }
	for (const FAdapterEdgeRecord* Edge : *Incoming)
	{
		UEdGraphNode* Source = Edge->OutputPin != nullptr ? Edge->OutputPin->GetOwningNodeUnchecked() : nullptr;
		if (Source == nullptr || IsKnot(Source)) { continue; }
		const TOptional<double> X = PinX(Edge->OutputPin);
		if (X.IsSet()) { return X; }
	}
	return {};
}

TArray<UEdGraphNode*> FAuthoredKnotChains::ChainStarts() const
{
	TArray<UEdGraphNode*> Starts;
	for (UEdGraphNode* Knot : Knots)
	{
		if (!KnotPredecessors.Contains(Knot)) { Starts.Add(Knot); }
	}
	Starts.Sort([this](const UEdGraphNode& Left, const UEdGraphNode& Right) { return IsStablyBefore(Left, Right); });
	return Starts;
}

UEdGraphNode* FAuthoredKnotChains::SoleNextKnot(UEdGraphNode& Knot) const
{
	const TArray<UEdGraphNode*>* Successors = KnotSuccessors.Find(&Knot);
	if (Successors == nullptr || Successors->Num() != 1) { return nullptr; }
	UEdGraphNode* Next = (*Successors)[0];
	const TArray<UEdGraphNode*>* NextPredecessors = KnotPredecessors.Find(Next);
	if (NextPredecessors == nullptr || NextPredecessors->Num() != 1) { return nullptr; }
	return Next;
}

TArray<UEdGraphNode*> FAuthoredKnotChains::WalkChain(UEdGraphNode& Start, TSet<UEdGraphNode*>& Visited) const
{
	TArray<UEdGraphNode*> Chain;
	for (UEdGraphNode* Current = &Start; Current != nullptr && !Visited.Contains(Current); Current = SoleNextKnot(*Current))
	{
		Visited.Add(Current);
		Chain.Add(Current);
	}
	return Chain;
}

bool FAuthoredKnotChains::HasReaderBeforeLastKnot(const TConstArrayView<UEdGraphNode*> Chain) const
{
	for (int32 Index = 0; Index + 1 < Chain.Num(); ++Index)
	{
		if (LeftmostReaderInputX(*Chain[Index]).IsSet()) { return true; }
	}
	return false;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::BranchingAnchors(const TConstArrayView<UEdGraphNode*> Chain) const
{
	TArray<FKnotAnchor> Anchors;
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Output }); }
	for (int32 Index = 1; Index < Chain.Num(); ++Index)
	{
		if (const TOptional<double> X = RightmostReaderOutputX(*Chain[Index - 1]))
		{
			Anchors.Add({ Chain[Index], *X, EGPD_Output });
		}
	}
	return Anchors;
}

TArray<FAuthoredKnotChains::FKnotAnchor> FAuthoredKnotChains::PassThroughAnchors(
	const TConstArrayView<UEdGraphNode*> Chain
) const
{
	TArray<FKnotAnchor> Anchors;
	if (Chain.Num() > 1)
	{
		if (const TOptional<double> X = SourceOutputX(*Chain[0])) { Anchors.Add({ Chain[0], *X, EGPD_Input }); }
	}
	if (const TOptional<double> X = LeftmostReaderInputX(*Chain.Last()))
	{
		Anchors.Add({ Chain.Last(), *X, EGPD_Output });
	}
	return Anchors;
}

double FAuthoredKnotChains::KnotPinOffsetX(const UEdGraphNode& Knot, const EEdGraphPinDirection Direction) const
{
	for (const UEdGraphPin* Pin : Knot.Pins)
	{
		if (Pin == nullptr || Pin->Direction != Direction) { continue; }
		if (const FAdapterPinRecord* Record = PinRecords.Find(Pin)) { return Record->Offset.X; }
	}
	return RerouteKnotWidth * 0.5;
}

void FAuthoredKnotChains::AddAlignedPosition(const FKnotAnchor& Anchor, TMap<UEdGraphNode*, FVector2D>& Moved) const
{
	const FVector2D* Position = Positions.Find(Anchor.Knot);
	if (Position == nullptr) { return; }
	const double KnotX = Anchor.PinX - KnotPinOffsetX(*Anchor.Knot, Anchor.KnotPin);
	const FVector2D Aligned(static_cast<double>(FMath::RoundToInt(KnotX)), Position->Y);
	if (!Position->Equals(Aligned, ReadabilityEpsilon)) { Moved.Add(Anchor.Knot, Aligned); }
}

TMap<UEdGraphNode*, FVector2D> FAuthoredKnotChains::AlignToReaderColumns() const
{
	TMap<UEdGraphNode*, FVector2D> Moved;
	TSet<UEdGraphNode*> Visited;
	for (UEdGraphNode* Start : ChainStarts())
	{
		const TArray<UEdGraphNode*> Chain = WalkChain(*Start, Visited);
		if (Chain.IsEmpty()) { continue; }
		const TArray<FKnotAnchor> Anchors = HasReaderBeforeLastKnot(Chain) ? BranchingAnchors(Chain) : PassThroughAnchors(Chain);
		for (const FKnotAnchor& Anchor : Anchors)
		{
			AddAlignedPosition(Anchor, Moved);
		}
	}
	return Moved;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> BuildAuthoredRerouteColumnAlignments(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	return FAuthoredKnotChains(Nodes, Edges, PinRecords, Positions).AlignToReaderColumns();
}
