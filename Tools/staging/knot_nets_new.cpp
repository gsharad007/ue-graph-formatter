struct FAuthoredKnotNet
{
	TArray<UEdGraphNode*> Knots;
	double Left = TNumericLimits<double>::Max();
	double Right = TNumericLimits<double>::Lowest();
	double PinBottom = TNumericLimits<double>::Lowest();
	double PinTop = TNumericLimits<double>::Max();
	bool bAllTargetsSelf = true;
	bool bHasTarget = false;
	int32 TargetCount = 0;
	double TargetPinY = 0.0;
	double SourcePinX = TNumericLimits<double>::Lowest();
	TArray<const UEdGraphNode*> Ends;
};

using FAuthoredKnotPlacement = TMap<UEdGraphNode*, FVector2D>;

struct FAuthoredKnotNetSearch
{
	FAuthoredKnotNetSearch(const FAuthoredKnotNet& InNet, const TArray<const FAdapterEdgeRecord*>& InWires)
		: Net(InNet)
		, Wires(InWires)
	{ }

	const FAuthoredKnotNet& Net;
	const TArray<const FAdapterEdgeRecord*>& Wires;
	const FKnotNetBand* Band = nullptr;
	TArray<FBox2D> ForeignBoxes;
	bool bAbove = false;
	double Step = 0.0;
	double StartY = 0.0;
	bool bExecNet = false;
	int32 BestDefects = 0;
	TOptional<double> BestY;
	FAuthoredKnotPlacement Best;
};

struct FPlacedKnotWire
{
	UEdGraphNode* Source = nullptr;
	UEdGraphNode* Target = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
};

struct FAuthoredKnotNetInputs
{
	TConstArrayView<FAdapterEdgeRecord> Edges;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const TMap<UEdGraphNode*, FBox2D>& Obstacles;
	const TSet<const UEdGraphNode*>& Excluded;
	double Cell = 0.0;
	ECurrentPositions CurrentPositions = ECurrentPositions::Respect;
	TConstArrayView<FKnotNetBand> Bands;
	const FSliceBoxes* SliceBoxes = nullptr;
};

class FAuthoredKnotNetPlacer
{
public:
	FAuthoredKnotNetPlacer(const FAuthoredKnotNetInputs& InInputs, TArray<FRerouteLane>& InLanes)
		: Inputs(InInputs)
		, Lanes(InLanes)
	{ }

	FAuthoredKnotNetPlacer(const FAuthoredKnotNetPlacer&) = delete;
	FAuthoredKnotNetPlacer& operator=(const FAuthoredKnotNetPlacer&) = delete;

	[[nodiscard]]
	FAuthoredKnotPlacement Place();

private:
	static constexpr int32 MaximumLaneSteps = 256;
	static constexpr int32 LanesTried = 4;
	static constexpr double StraightKnotGap = 16.0;
	static constexpr int32 StraightKnotNudges = 4;
	static constexpr int32 ContainedRows = 32;

	void BuildNets();
	void AddNetKnots();
	void JoinLinkedKnots();
	void GroupKnotsIntoNets();
	void MeasureNetEnds();
	void SortRoots();
	void CollectNetWires();

	[[nodiscard]]
	bool IsNetKnot(UEdGraphNode* Node) const;
	[[nodiscard]]
	UEdGraphNode* FindRoot(UEdGraphNode* Node) const;

	void PlaceNet(UEdGraphNode* Root);
	[[nodiscard]]
	FAuthoredKnotNetSearch StartSearch(const FAuthoredKnotNet& Net, const TArray<const FAdapterEdgeRecord*>& Wires) const;
	void TryStraightRow(FAuthoredKnotNetSearch& Search) const;
	void NudgeKnotOffObstacles(const FAuthoredKnotNet& Net, FVector2D& KnotTopLeft) const;
	void TryRowsBetweenPins(FAuthoredKnotNetSearch& Search) const;
	void TryLanes(FAuthoredKnotNetSearch& Search, double FirstY, double LaneStepY) const;
	void TryOtherSide(FAuthoredKnotNetSearch& Search) const;
	void OfferRow(FAuthoredKnotNetSearch& Search, double Y, FAuthoredKnotPlacement Placement) const;
	void KeepInsideCommentBand(FAuthoredKnotNetSearch& Search) const;
	void ChooseBandRow(FAuthoredKnotNetSearch& Search) const;
	void KeepOutOfForeignSlices(FAuthoredKnotNetSearch& Search) const;
	void MoveToContainedRow(
		FAuthoredKnotNetSearch& Search, TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Kept
	) const;
	void Commit(const FAuthoredKnotNetSearch& Search);

	[[nodiscard]]
	FAuthoredKnotPlacement AtRow(const FAuthoredKnotNet& Net, double CentreY) const;
	[[nodiscard]]
	FAuthoredKnotPlacement CurrentPlacement(const FAuthoredKnotNet& Net) const;
	[[nodiscard]]
	FVector2D TopLeftIn(const FAuthoredKnotPlacement& Placement, UEdGraphNode* Node) const;
	[[nodiscard]]
	TOptional<FPlacedKnotWire> PlaceWire(const FAdapterEdgeRecord& Edge, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	bool IsLaneTaken(const FAuthoredKnotNet& Net, double Y) const;
	[[nodiscard]]
	bool IsRowFree(const FAuthoredKnotNet& Net, double Y, double Clearance) const;
	[[nodiscard]]
	bool IsInForeignBox(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	bool LeavesBand(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	bool EntersSlices(
		const FAuthoredKnotNetSearch& Search, TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Placement
	) const;
	[[nodiscard]]
	int32 CountDefects(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountKnotsOnObstacles(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountOverlappingKnots(const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement) const;
	[[nodiscard]]
	int32 CountWiresThroughObstacles(
		const TArray<const FAdapterEdgeRecord*>& Wires, const FAuthoredKnotPlacement& Placement
	) const;

	const FAuthoredKnotNetInputs& Inputs;
	TArray<FRerouteLane>& Lanes;
	TMap<UEdGraphNode*, UEdGraphNode*> Parent;
	TMap<UEdGraphNode*, FAuthoredKnotNet> Nets;
	TArray<UEdGraphNode*> Roots;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> NetEdges;
	FAuthoredKnotPlacement Moved;
	bool bTryOtherSide = CVarAuthoredReroutesTryOtherSide.GetValueOnGameThread() != 0;
	bool bBetweenRows = CVarAuthoredReroutesBetweenPinRows.GetValueOnGameThread() != 0;
};

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::Place()
{
	BuildNets();
	for (UEdGraphNode* Root : Roots)
	{
		PlaceNet(Root);
	}
	return MoveTemp(Moved);
}

void FAuthoredKnotNetPlacer::BuildNets()
{
	AddNetKnots();
	JoinLinkedKnots();
	GroupKnotsIntoNets();
	MeasureNetEnds();
	SortRoots();
	CollectNetWires();
}

bool FAuthoredKnotNetPlacer::IsNetKnot(UEdGraphNode* Node) const
{
	return Node != nullptr && Node->IsA<UK2Node_Knot>() && Inputs.Positions.Contains(Node)
		&& !Inputs.Excluded.Contains(Node);
}

UEdGraphNode* FAuthoredKnotNetPlacer::FindRoot(UEdGraphNode* Node) const
{
	while (Parent.FindChecked(Node) != Node)
	{
		Node = Parent.FindChecked(Node);
	}
	return Node;
}

void FAuthoredKnotNetPlacer::AddNetKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (IsNetKnot(Node) && !Parent.Contains(Node)) { Parent.Add(Node, Node); }
		}
	}
}

void FAuthoredKnotNetPlacer::JoinLinkedKnots()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		if (!IsNetKnot(Source) || !IsNetKnot(Target)) { continue; }
		UEdGraphNode* A = FindRoot(Source);
		UEdGraphNode* B = FindRoot(Target);
		if (A == B) { continue; }
		if (A->GetName() < B->GetName()) { Parent[B] = A; }
		else
		{
			Parent[A] = B;
		}
	}
}

void FAuthoredKnotNetPlacer::GroupKnotsIntoNets()
{
	for (const TPair<UEdGraphNode*, UEdGraphNode*>& Entry : Parent)
	{
		FAuthoredKnotNet& Net = Nets.FindOrAdd(FindRoot(Entry.Key));
		Net.Knots.Add(Entry.Key);
		const FVector2D& Position = Inputs.Positions.FindChecked(Entry.Key);
		Net.Left = FMath::Min(Net.Left, Position.X);
		Net.Right = FMath::Max(Net.Right, Position.X + RerouteKnotWidth);
	}
}

void FAuthoredKnotNetPlacer::MeasureNetEnds()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		const bool bSourceKnot = Parent.Contains(Source);
		const bool bTargetKnot = Parent.Contains(Target);
		if (bSourceKnot == bTargetKnot) { continue; }
		UEdGraphPin* Pin = bSourceKnot ? Edge.InputPin : Edge.OutputPin;
		UEdGraphNode* Owner = Pin->GetOwningNodeUnchecked();
		const FVector2D* Position = Inputs.Positions.Find(Owner);
		const FAdapterPinRecord* Record = Inputs.PinRecords.Find(Pin);
		FAuthoredKnotNet& Net = Nets.FindChecked(FindRoot(bSourceKnot ? Source : Target));
		if (bSourceKnot)
		{
			Net.bHasTarget = true;
			Net.bAllTargetsSelf &= Pin->PinName == UEdGraphSchema_K2::PN_Self;
		}
		if (Position == nullptr || Record == nullptr) { continue; }
		Net.Ends.AddUnique(Owner);
		const FVector2D Anchor = *Position + Record->Offset;
		if (bSourceKnot)
		{
			++Net.TargetCount;
			Net.TargetPinY = Anchor.Y;
		}
		else
		{
			Net.SourcePinX = FMath::Max(Net.SourcePinX, Anchor.X);
		}
		Net.Left = FMath::Min(Net.Left, Anchor.X);
		Net.Right = FMath::Max(Net.Right, Anchor.X);
		Net.PinBottom = FMath::Max(Net.PinBottom, Anchor.Y);
		Net.PinTop = FMath::Min(Net.PinTop, Anchor.Y);
	}
}

void FAuthoredKnotNetPlacer::SortRoots()
{
	Nets.GetKeys(Roots);
	Roots.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });
}

void FAuthoredKnotNetPlacer::CollectNetWires()
{
	for (const FAdapterEdgeRecord& Edge : Inputs.Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Knot = Parent.Contains(Source) ? Source : (Parent.Contains(Target) ? Target : nullptr);
		if (Knot != nullptr) { NetEdges.FindOrAdd(FindRoot(Knot)).Add(&Edge); }
	}
}

void FAuthoredKnotNetPlacer::PlaceNet(UEdGraphNode* Root)
{
	const FAuthoredKnotNet& Net = Nets.FindChecked(Root);
	if (Net.PinBottom == TNumericLimits<double>::Lowest()) { return; }
	FAuthoredKnotNetSearch Search = StartSearch(Net, NetEdges.FindChecked(Root));
	TryStraightRow(Search);
	TryRowsBetweenPins(Search);
	TryLanes(Search, Search.StartY, Search.Step);
	TryOtherSide(Search);
	KeepInsideCommentBand(Search);
	KeepOutOfForeignSlices(Search);
	Commit(Search);
}

FAuthoredKnotNetSearch FAuthoredKnotNetPlacer::StartSearch(
	const FAuthoredKnotNet& Net, const TArray<const FAdapterEdgeRecord*>& Wires
) const
{
	const double Cell = Inputs.Cell;
	FAuthoredKnotNetSearch Search(Net, Wires);
	Search.bAbove = Net.bHasTarget && Net.bAllTargetsSelf;
	Search.Step = Search.bAbove ? -Cell : Cell;
	Search.StartY = Search.bAbove ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
								  : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
	Search.Band = FindKnotNetBand(Inputs.Bands, Net.Ends);
	Search.ForeignBoxes = Search.Band != nullptr ? ForeignCommentBoxes(Inputs.Bands, Net.Ends, *Search.Band)
												 : TArray<FBox2D>();
	Search.BestDefects = Inputs.CurrentPositions == ECurrentPositions::Ignore || Search.Band != nullptr
						   ? TNumericLimits<int32>::Max()
						   : CountDefects(Search, FAuthoredKnotPlacement()) + 1;
	Search.bExecNet = Wires.ContainsByPredicate([](const FAdapterEdgeRecord* Edge)
												{ return IsExecutionPin(*Edge->OutputPin); });
	return Search;
}

void FAuthoredKnotNetPlacer::TryStraightRow(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Net.TargetCount != 1) { return; }
	FAuthoredKnotPlacement Straight = AtRow(Search.Net, Search.Net.TargetPinY);
	for (TPair<UEdGraphNode*, FVector2D>& Knot : Straight)
	{
		NudgeKnotOffObstacles(Search.Net, Knot.Value);
	}
	OfferRow(Search, Search.Net.TargetPinY, MoveTemp(Straight));
}

void FAuthoredKnotNetPlacer::NudgeKnotOffObstacles(const FAuthoredKnotNet& Net, FVector2D& KnotTopLeft) const
{
	for (int32 Pass = 0; Pass < StraightKnotNudges; ++Pass)
	{
		const FBox2D KnotBox(KnotTopLeft, KnotTopLeft + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		const TPair<UEdGraphNode*, FBox2D>* Hit = nullptr;
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Value.Intersect(KnotBox)) { Hit = &Obstacle; }
		}
		if (Hit == nullptr) { return; }
		const double Left = Hit->Value.Min.X - RerouteKnotWidth - StraightKnotGap;
		KnotTopLeft.X = Left >= Net.SourcePinX ? Left : Hit->Value.Max.X + StraightKnotGap;
	}
}

void FAuthoredKnotNetPlacer::TryRowsBetweenPins(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	if (!bBetweenRows || Net.TargetCount <= 1 || Net.PinBottom - Net.PinTop <= Cell) { return; }
	const double Clearance = Cell * 0.5;
	const double TopY = FMath::CeilToDouble((Net.PinTop + Clearance) / Cell) * Cell;
	const double BottomY = FMath::FloorToDouble((Net.PinBottom - Clearance) / Cell) * Cell;
	for (double Y = Search.bAbove ? TopY : BottomY; Search.BestDefects > 0 && Y >= TopY && Y <= BottomY;
		 Y += Search.bAbove ? Cell : -Cell)
	{
		if (!IsRowFree(Net, Y, Clearance)) { continue; }
		OfferRow(Search, Y, AtRow(Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryLanes(FAuthoredKnotNetSearch& Search, const double FirstY, const double LaneStepY) const
{
	int32 FreeLanes = 0;
	for (int32 LaneStep = 0; LaneStep < MaximumLaneSteps && FreeLanes < LanesTried && Search.BestDefects > 0; ++LaneStep)
	{
		const double Y = FirstY + LaneStepY * LaneStep;
		if (!IsRowFree(Search.Net, Y, Inputs.Cell)) { continue; }
		++FreeLanes;
		OfferRow(Search, Y, AtRow(Search.Net, Y));
	}
}

void FAuthoredKnotNetPlacer::TryOtherSide(FAuthoredKnotNetSearch& Search) const
{
	if (!bTryOtherSide || Search.bExecNet || Search.BestDefects <= 0) { return; }
	const double Cell = Inputs.Cell;
	const FAuthoredKnotNet& Net = Search.Net;
	TryLanes(
		Search,
		Search.bAbove ? FMath::CeilToDouble(Net.PinBottom / Cell) * Cell : FMath::FloorToDouble(Net.PinTop / Cell) * Cell,
		-Search.Step
	);
}

void FAuthoredKnotNetPlacer::OfferRow(FAuthoredKnotNetSearch& Search, const double Y, FAuthoredKnotPlacement Placement) const
{
	const int32 Defects = CountDefects(Search, Placement);
	if (Defects >= Search.BestDefects) { return; }
	Search.BestDefects = Defects;
	Search.BestY = Y;
	Search.Best = MoveTemp(Placement);
}

void FAuthoredKnotNetPlacer::KeepInsideCommentBand(FAuthoredKnotNetSearch& Search) const
{
	if (Search.Band == nullptr) { return; }
	if (!Search.BestY.IsSet() || LeavesBand(Search, Search.Best)) { ChooseBandRow(Search); }
	if (Inputs.CurrentPositions == ECurrentPositions::Ignore) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	if (!LeavesBand(Search, Current) && CountDefects(Search, Current) <= CountDefects(Search, Search.Best))
	{
		Search.BestY.Reset();
	}
}

void FAuthoredKnotNetPlacer::ChooseBandRow(FAuthoredKnotNetSearch& Search) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const double Middle = 0.5 * (Net.PinTop + Net.PinBottom);
	TOptional<double> BandY;
	FAuthoredKnotPlacement BandBest;
	int32 BandDefects = TNumericLimits<int32>::Max();
	double BandDistance = TNumericLimits<double>::Max();
	for (double Y = FMath::CeilToDouble(Search.Band->Top / Cell) * Cell; Y <= Search.Band->Bottom + ReadabilityEpsilon;
		 Y += Cell)
	{
		if (IsLaneTaken(Net, Y)) { continue; }
		FAuthoredKnotPlacement Row = AtRow(Net, Y);
		if (IsInForeignBox(Search, Row)) { continue; }
		const int32 Defects = CountDefects(Search, Row);
		const double Distance = FMath::Abs(Y - Middle);
		if (Defects < BandDefects || (Defects == BandDefects && Distance < BandDistance))
		{
			BandDefects = Defects;
			BandDistance = Distance;
			BandY = Y;
			BandBest = MoveTemp(Row);
		}
	}
	if (!BandY.IsSet())
	{
		BandY = Middle;
		BandBest = AtRow(Net, Middle);
	}
	Search.BestY = BandY;
	Search.Best = MoveTemp(BandBest);
}

void FAuthoredKnotNetPlacer::KeepOutOfForeignSlices(FAuthoredKnotNetSearch& Search) const
{
	const TArray<FBox2D> SliceForeign = ForeignSliceBoxes(Inputs.SliceBoxes, Search.Net.Ends);
	if (SliceForeign.IsEmpty()) { return; }
	const FAuthoredKnotPlacement Current = CurrentPlacement(Search.Net);
	const FAuthoredKnotPlacement& Kept = Search.BestY.IsSet() ? Search.Best : Current;
	if (EntersSlices(Search, SliceForeign, Kept)) { MoveToContainedRow(Search, SliceForeign, Kept); }
}

void FAuthoredKnotNetPlacer::MoveToContainedRow(
	FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Kept
) const
{
	const FAuthoredKnotNet& Net = Search.Net;
	const double Cell = Inputs.Cell;
	const auto TravelAt = [&Net](const double Y) { return FMath::Abs(Y - Net.PinTop) + FMath::Abs(Y - Net.PinBottom); };
	double MaximumTravel = 0.0;
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Kept)
	{
		MaximumTravel = FMath::Max(MaximumTravel, TravelAt(Knot.Value.Y + RerouteKnotHeight * 0.5) + 2.0 * Cell);
	}
	const int32 KeptDefects = CountDefects(Search, Kept);
	TOptional<double> ContainedY;
	FAuthoredKnotPlacement Contained;
	double ContainedTravel = TNumericLimits<double>::Max();
	for (const bool bAboveSide : { Search.bAbove, !Search.bAbove })
	{
		if (Search.bExecNet && bAboveSide != Search.bAbove) { continue; }
		const double FirstY = bAboveSide ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
										 : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
		for (int32 LaneStep = 0; LaneStep < ContainedRows; ++LaneStep)
		{
			const double Y = FirstY + (bAboveSide ? -Cell : Cell) * LaneStep;
			const double Travel = TravelAt(Y);
			if (Travel > MaximumTravel) { break; }
			if (!IsRowFree(Net, Y, Cell)) { continue; }
			FAuthoredKnotPlacement Row = AtRow(Net, Y);
			if (LeavesBand(Search, Row) || EntersSlices(Search, SliceForeign, Row) || CountDefects(Search, Row) > KeptDefects)
			{
				continue;
			}
			if (Travel < ContainedTravel)
			{
				ContainedTravel = Travel;
				ContainedY = Y;
				Contained = MoveTemp(Row);
			}
			break;
		}
	}
	if (!ContainedY.IsSet()) { return; }
	Search.BestY = ContainedY;
	Search.Best = MoveTemp(Contained);
}

void FAuthoredKnotNetPlacer::Commit(const FAuthoredKnotNetSearch& Search)
{
	if (!Search.BestY.IsSet()) { return; }
	Lanes.Add(FRerouteLane{ *Search.BestY, Search.Net.Left, Search.Net.Right });
	for (const TPair<UEdGraphNode*, FVector2D>& Placed : Search.Best)
	{
		if (Inputs.CurrentPositions == ECurrentPositions::Ignore
			|| !Inputs.Positions.FindChecked(Placed.Key).Equals(Placed.Value, ReadabilityEpsilon))
		{
			Moved.Add(Placed.Key, Placed.Value);
		}
	}
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::AtRow(const FAuthoredKnotNet& Net, const double CentreY) const
{
	FAuthoredKnotPlacement Placement;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Placement.Add(Knot, FVector2D(Inputs.Positions.FindChecked(Knot).X, CentreY - RerouteKnotHeight * 0.5));
	}
	return Placement;
}

FAuthoredKnotPlacement FAuthoredKnotNetPlacer::CurrentPlacement(const FAuthoredKnotNet& Net) const
{
	FAuthoredKnotPlacement Current;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		Current.Add(Knot, Inputs.Positions.FindChecked(Knot));
	}
	return Current;
}

FVector2D FAuthoredKnotNetPlacer::TopLeftIn(const FAuthoredKnotPlacement& Placement, UEdGraphNode* Node) const
{
	const FVector2D* Placed = Placement.Find(Node);
	return Placed != nullptr ? *Placed : Inputs.Positions.FindChecked(Node);
}

TOptional<FPlacedKnotWire> FAuthoredKnotNetPlacer::PlaceWire(
	const FAdapterEdgeRecord& Edge, const FAuthoredKnotPlacement& Placement
) const
{
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterPinRecord* SourcePin = Inputs.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* TargetPin = Inputs.PinRecords.Find(Edge.InputPin);
	if (SourcePin == nullptr || TargetPin == nullptr || !Inputs.Positions.Contains(Source)
		|| !Inputs.Positions.Contains(Target))
	{
		return {};
	}
	return FPlacedKnotWire{
		Source, Target, TopLeftIn(Placement, Source) + SourcePin->Offset, TopLeftIn(Placement, Target) + TargetPin->Offset
	};
}

bool FAuthoredKnotNetPlacer::IsLaneTaken(const FAuthoredKnotNet& Net, const double Y) const
{
	return Lanes.ContainsByPredicate(
		[&Net, Y](const FRerouteLane& Lane)
		{ return FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Net.Left && Lane.Left <= Net.Right; }
	);
}

bool FAuthoredKnotNetPlacer::IsRowFree(const FAuthoredKnotNet& Net, const double Y, const double Clearance) const
{
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
	{
		const FBox2D& Box = Obstacle.Value;
		if (Box.Max.X < Net.Left || Box.Min.X > Net.Right) { continue; }
		if (Y < Box.Max.Y + Clearance - ReadabilityEpsilon && Y > Box.Min.Y - Clearance + ReadabilityEpsilon)
		{
			return false;
		}
	}
	return !IsLaneTaken(Net, Y);
}

bool FAuthoredKnotNetPlacer::IsInForeignBox(
	const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement
) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
	{
		const FVector2D Centre = Knot.Value + FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
		if (Search.ForeignBoxes.ContainsByPredicate([&Centre](const FBox2D& Box) { return Box.IsInside(Centre); }))
		{
			return true;
		}
	}
	return false;
}

bool FAuthoredKnotNetPlacer::LeavesBand(const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement) const
{
	if (Search.Band == nullptr) { return false; }
	for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
	{
		const double CentreY = Knot.Value.Y + RerouteKnotHeight * 0.5;
		if (CentreY < Search.Band->Top - ReadabilityEpsilon || CentreY > Search.Band->Bottom + ReadabilityEpsilon)
		{
			return true;
		}
	}
	return IsInForeignBox(Search, Placement);
}

bool FAuthoredKnotNetPlacer::EntersSlices(
	const FAuthoredKnotNetSearch& Search, const TConstArrayView<FBox2D> SliceForeign, const FAuthoredKnotPlacement& Placement
) const
{
	for (const FAdapterEdgeRecord* Edge : Search.Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const FVector2D Wire[] = { Placed->Start, Placed->End };
		if (EntersSliceBoxes(Wire, SliceForeign)) { return true; }
	}
	return false;
}

int32 FAuthoredKnotNetPlacer::CountDefects(
	const FAuthoredKnotNetSearch& Search, const FAuthoredKnotPlacement& Placement
) const
{
	return CountKnotsOnObstacles(Search.Net, Placement) + CountOverlappingKnots(Search.Net, Placement)
		 + CountWiresThroughObstacles(Search.Wires, Placement);
}

int32 FAuthoredKnotNetPlacer::CountKnotsOnObstacles(
	const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement
) const
{
	int32 Defects = 0;
	for (UEdGraphNode* Knot : Net.Knots)
	{
		const FVector2D KnotMin = TopLeftIn(Placement, Knot);
		const FBox2D KnotBox(KnotMin, KnotMin + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			Defects += Obstacle.Value.Intersect(KnotBox) ? 1 : 0;
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountOverlappingKnots(
	const FAuthoredKnotNet& Net, const FAuthoredKnotPlacement& Placement
) const
{
	int32 Defects = 0;
	for (int32 First = 0; First < Net.Knots.Num(); ++First)
	{
		for (int32 Second = First + 1; Second < Net.Knots.Num(); ++Second)
		{
			const FVector2D A = TopLeftIn(Placement, Net.Knots[First]);
			const FVector2D B = TopLeftIn(Placement, Net.Knots[Second]);
			if (FMath::Abs(A.X - B.X) < RerouteKnotWidth && FMath::Abs(A.Y - B.Y) < RerouteKnotHeight) { ++Defects; }
		}
	}
	return Defects;
}

int32 FAuthoredKnotNetPlacer::CountWiresThroughObstacles(
	const TArray<const FAdapterEdgeRecord*>& Wires, const FAuthoredKnotPlacement& Placement
) const
{
	int32 Defects = 0;
	for (const FAdapterEdgeRecord* Edge : Wires)
	{
		const TOptional<FPlacedKnotWire> Placed = PlaceWire(*Edge, Placement);
		if (!Placed.IsSet()) { continue; }
		const TArray<FVector2D> Rendered =
			FK2RerouteRouter::BuildCheckPolyline(TArray<FVector2D>{ Placed->Start, Placed->End });
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Inputs.Obstacles)
		{
			if (Obstacle.Key == Placed->Source || Obstacle.Key == Placed->Target) { continue; }
			for (int32 Point = 1; Point < Rendered.Num(); ++Point)
			{
				if (SegmentIntersectsBoxInterior(Rendered[Point - 1], Rendered[Point], Obstacle.Value))
				{
					++Defects;
					break;
				}
			}
		}
	}
	return Defects;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredKnotNets(
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	const TSet<const UEdGraphNode*>& Excluded,
	TArray<FRerouteLane>& Lanes,
	const double Cell,
	const ECurrentPositions CurrentPositions = ECurrentPositions::Respect,
	const TConstArrayView<FKnotNetBand> Bands = {},
	const FSliceBoxes* SliceBoxes = nullptr
)
{
	const FAuthoredKnotNetInputs Inputs{ Edges, PinRecords, Positions, Obstacles, Excluded,
										 Cell,  CurrentPositions, Bands, SliceBoxes };
	return FAuthoredKnotNetPlacer(Inputs, Lanes).Place();
}
