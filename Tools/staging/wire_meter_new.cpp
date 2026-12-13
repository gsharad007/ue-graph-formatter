enum class EReadabilityBudget : uint8
{
	Within,
	Exhausted,
};

class FWireReadabilityMeter
{
public:
	FWireReadabilityMeter(
		TConstArrayView<FAdapterNodeRecord> InNodes,
		const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
		const TMap<UEdGraphNode*, FVector2D>& InPositions,
		double InMinimumPreferredExecutionGap,
		FReadabilityWorkBudget& InWorkBudget,
		FReadabilityMetrics& InMetrics
	);

	void Measure(TConstArrayView<FAdapterEdgeRecord> Edges, EWirePaths WireRoutes);

private:
	[[nodiscard]] EReadabilityBudget MarkExhausted();
	[[nodiscard]] EReadabilityBudget AddWirePaths(TConstArrayView<FAdapterEdgeRecord> Edges, EWirePaths WireRoutes);
	[[nodiscard]] EReadabilityBudget AddWirePath(
		const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, EWirePaths WireRoutes
	);
	[[nodiscard]] static TArray<FVector2D> LogicalPointsOf(
		const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, EWirePaths WireRoutes
	);
	[[nodiscard]] static double RenderedLengthOf(TConstArrayView<FVector2D> Points);
	void AddLengthMetrics(const FMeasuredWirePath& Path, const FVector2D& OutputAnchor, const FVector2D& InputAnchor);
	void AddExecutionDirectionMetrics(
		const FAdapterEdgeRecord& Edge, double BackwardDistance, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
	);
	void AddPreferredAlignmentMetrics(const FString& Key, const FVector2D& OutputAnchor, const FVector2D& InputAnchor);
	void AddDataDirectionMetrics(const FString& Key, double BackwardDistance);
	[[nodiscard]] EReadabilityBudget FindWiresThroughNodes();
	[[nodiscard]] EReadabilityBudget FindWireThroughNode(const FMeasuredWirePath& Path, const FAdapterNodeRecord& Node);
	void CountCrossings();
	[[nodiscard]] EReadabilityBudget CountCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]] static bool IsTargetWire(const FMeasuredWirePath& Path);
	[[nodiscard]] static bool IsCrossingSkipped(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]] static bool IsSeparated(const FBox2D& First, const FBox2D& Second);
	[[nodiscard]] static bool IsSeparatedOrTouching(const FBox2D& First, const FBox2D& Second);
	[[nodiscard]] EReadabilityBudget ChargeSegmentPairs(const FMeasuredWirePath& First, const FMeasuredWirePath& Second);
	[[nodiscard]] static TArray<FVector2D, TInlineAllocator<2>> SharedTerminals(
		const FMeasuredWirePath& First, const FMeasuredWirePath& Second
	);
	[[nodiscard]] int32 IntersectionsOf(const FMeasuredWirePath& First, const FMeasuredWirePath& Second) const;
	void RecordCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second, int32 IntersectionCount);

	TConstArrayView<FAdapterNodeRecord> Nodes;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& Positions;
	const double MinimumPreferredExecutionGap;
	FReadabilityWorkBudget& WorkBudget;
	FReadabilityMetrics& Metrics;
	const int32 CrossingWeaveDistance;
	TArray<FMeasuredWirePath> WirePaths;
};

FWireReadabilityMeter::FWireReadabilityMeter(
	TConstArrayView<FAdapterNodeRecord> InNodes,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& InPinRecords,
	const TMap<UEdGraphNode*, FVector2D>& InPositions,
	const double InMinimumPreferredExecutionGap,
	FReadabilityWorkBudget& InWorkBudget,
	FReadabilityMetrics& InMetrics
)
	: Nodes(InNodes)
	, PinRecords(InPinRecords)
	, Positions(InPositions)
	, MinimumPreferredExecutionGap(InMinimumPreferredExecutionGap)
	, WorkBudget(InWorkBudget)
	, Metrics(InMetrics)
	, CrossingWeaveDistance(CVarCrossingWeaveDistance.GetValueOnAnyThread())
{
}

void FWireReadabilityMeter::Measure(const TConstArrayView<FAdapterEdgeRecord> Edges, const EWirePaths WireRoutes)
{
	if (AddWirePaths(Edges, WireRoutes) == EReadabilityBudget::Exhausted) { return; }
	Metrics.MeasuredWirePathCount = WirePaths.Num();
	if (FindWiresThroughNodes() == EReadabilityBudget::Exhausted) { return; }
	CountCrossings();
}

EReadabilityBudget FWireReadabilityMeter::MarkExhausted()
{
	Metrics.bWorkBudgetExhausted = true;
	return EReadabilityBudget::Exhausted;
}

EReadabilityBudget FWireReadabilityMeter::AddWirePaths(const TConstArrayView<FAdapterEdgeRecord> Edges, const EWirePaths WireRoutes)
{
	WirePaths.Reserve(Edges.Num());
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		FVector2D OutputAnchor;
		FVector2D InputAnchor;
		if (!TryResolveEdgeAnchors(Edge, PinRecords, Positions, OutputAnchor, InputAnchor)) { continue; }
		if (AddWirePath(Edge, OutputAnchor, InputAnchor, WireRoutes) == EReadabilityBudget::Exhausted)
		{
			return EReadabilityBudget::Exhausted;
		}
	}
	return EReadabilityBudget::Within;
}

TArray<FVector2D> FWireReadabilityMeter::LogicalPointsOf(
	const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, const EWirePaths WireRoutes
)
{
	TArray<FVector2D> LogicalPoints{ OutputAnchor };
	if (WireRoutes == EWirePaths::Planned && !Edge.PlannedRouteWaypoints.IsEmpty())
	{
		LogicalPoints.Append(Edge.PlannedRouteWaypoints);
	}
	else if (Edge.bExistingGeneratedRoute) { LogicalPoints.Append(Edge.ExistingRouteWaypoints); }
	LogicalPoints.Add(InputAnchor);
	return LogicalPoints;
}

double FWireReadabilityMeter::RenderedLengthOf(const TConstArrayView<FVector2D> Points)
{
	double Length = 0.0;
	for (int32 PointIndex = 1; PointIndex < Points.Num(); ++PointIndex)
	{
		Length += FVector2D::Distance(Points[PointIndex - 1], Points[PointIndex]);
	}
	return Length;
}

EReadabilityBudget FWireReadabilityMeter::AddWirePath(
	const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, const EWirePaths WireRoutes
)
{
	FMeasuredWirePath& Path = WirePaths.AddDefaulted_GetRef();
	Path.Key = Edge.Key;
	Path.LaneNetKey = Edge.TapOfKey.IsEmpty() ? Edge.Key : Edge.TapOfKey;
	Path.OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	Path.InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	Path.OutputPin = Edge.OutputPin;
	Path.InputPin = Edge.InputPin;
	Path.bExecution = Edge.bExecution;
	Path.bInputWire = IsInputWire(*Edge.OutputPin, *Edge.InputPin);
	Path.RenderedPoints = FK2RerouteRouter::BuildCheckPolyline(
		LogicalPointsOf(Edge, OutputAnchor, InputAnchor, WireRoutes),
		FWireEndTangents{ KnotTangentOf(Path.OutputNode, PinRecords, Positions),
						  KnotTangentOf(Path.InputNode, PinRecords, Positions) }
	);
	if (!WorkBudget.TryConsume(Path.RenderedPoints.Num())) { return MarkExhausted(); }
	for (const FVector2D& Point : Path.RenderedPoints)
	{
		Path.RenderedBounds += Point;
	}
	AddLengthMetrics(Path, OutputAnchor, InputAnchor);
	const double BackwardDistance = FMath::Max(0.0, OutputAnchor.X - InputAnchor.X);
	if (Edge.bExecution) { AddExecutionDirectionMetrics(Edge, BackwardDistance, OutputAnchor, InputAnchor); }
	else if (!Path.bInputWire) { AddDataDirectionMetrics(Edge.Key, BackwardDistance); }
	return EReadabilityBudget::Within;
}

void FWireReadabilityMeter::AddLengthMetrics(
	const FMeasuredWirePath& Path, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
)
{
	const double Cell = FMath::Max(1.0, MinimumPreferredExecutionGap);
	Metrics.LongWireCount += RenderedLengthOf(Path.RenderedPoints) > ReadabilityWeights::LongWireCells * Cell ? 1 : 0;
	if (!Path.bInputWire) { return; }
	Metrics.InputWireExcessDistance +=
		FMath::Max(0.0, FVector2D::Distance(OutputAnchor, InputAnchor) - ReadabilityWeights::InputWireSlackCells * Cell);
}

void FWireReadabilityMeter::AddExecutionDirectionMetrics(
	const FAdapterEdgeRecord& Edge, const double BackwardDistance, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
)
{
	Metrics.BackwardExecutionDistance += BackwardDistance;
	if (BackwardDistance > ReadabilityEpsilon)
	{
		++Metrics.BackwardExecutionEdgeCount;
		Metrics.BackwardExecutionEdges.Add(Edge.Key);
		Metrics.BackwardExecutionDistances.Add(Edge.Key, BackwardDistance);
	}
	if (Edge.bPreferredAlignment) { AddPreferredAlignmentMetrics(Edge.Key, OutputAnchor, InputAnchor); }
}

void FWireReadabilityMeter::AddPreferredAlignmentMetrics(
	const FString& Key, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
)
{
	const double VerticalError = FMath::Abs(OutputAnchor.Y - InputAnchor.Y);
	Metrics.PreferredExecutionVerticalError += VerticalError;
	const bool bStraight = VerticalError <= ReadabilityEpsilon;
	if (!bStraight)
	{
		++Metrics.NonStraightPreferredExecutionEdgeCount;
		Metrics.NonStraightPreferredExecutionEdges.Add(Key);
	}
	const double HorizontalGap = InputAnchor.X - OutputAnchor.X;
	const bool bForwardButShort =
		HorizontalGap >= -ReadabilityEpsilon && HorizontalGap < MinimumPreferredExecutionGap - ReadabilityEpsilon;
	if (bStraight && bForwardButShort) { Metrics.InsufficientPreferredExecutionGaps.Add(Key); }
}

void FWireReadabilityMeter::AddDataDirectionMetrics(const FString& Key, const double BackwardDistance)
{
	Metrics.BackwardDataDistance += BackwardDistance;
	if (BackwardDistance <= ReadabilityEpsilon) { return; }
	++Metrics.BackwardDataEdgeCount;
	Metrics.BackwardDataEdges.Add(Key);
	Metrics.BackwardDataDistances.Add(Key, BackwardDistance);
}

bool FWireReadabilityMeter::IsSeparated(const FBox2D& First, const FBox2D& Second)
{
	return First.Max.X < Second.Min.X || Second.Max.X < First.Min.X || First.Max.Y < Second.Min.Y
		|| Second.Max.Y < First.Min.Y;
}

bool FWireReadabilityMeter::IsSeparatedOrTouching(const FBox2D& First, const FBox2D& Second)
{
	return First.Max.X <= Second.Min.X || Second.Max.X <= First.Min.X || First.Max.Y <= Second.Min.Y
		|| Second.Max.Y <= First.Min.Y;
}

EReadabilityBudget FWireReadabilityMeter::FindWiresThroughNodes()
{
	for (const FMeasuredWirePath& Path : WirePaths)
	{
		if (Path.bInputWire) { continue; }
		for (const FAdapterNodeRecord& Node : Nodes)
		{
			if (FindWireThroughNode(Path, Node) == EReadabilityBudget::Exhausted) { return EReadabilityBudget::Exhausted; }
		}
	}
	return EReadabilityBudget::Within;
}

EReadabilityBudget FWireReadabilityMeter::FindWireThroughNode(const FMeasuredWirePath& Path, const FAdapterNodeRecord& Node)
{
	if (Node.Node == Path.OutputNode || Node.Node == Path.InputNode) { return EReadabilityBudget::Within; }
	const FVector2D* Position = Positions.Find(Node.Node);
	if (Position == nullptr) { return EReadabilityBudget::Within; }
	const FBox2D NodeBounds = MakeNodeBox(*Position, Node.Size);
	if (IsSeparatedOrTouching(Path.RenderedBounds, NodeBounds)) { return EReadabilityBudget::Within; }
	for (int32 PointIndex = 1; PointIndex < Path.RenderedPoints.Num(); ++PointIndex)
	{
		if (!WorkBudget.TryConsume(1)) { return MarkExhausted(); }
		if (SegmentIntersectsBoxInterior(Path.RenderedPoints[PointIndex - 1], Path.RenderedPoints[PointIndex], NodeBounds))
		{
			Metrics.WiresThroughNodes.Add(Path.Key + TEXT("|") + Node.Key);
			break;
		}
	}
	return EReadabilityBudget::Within;
}

void FWireReadabilityMeter::CountCrossings()
{
	for (int32 FirstIndex = 0; FirstIndex < WirePaths.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < WirePaths.Num(); ++SecondIndex)
		{
			if (CountCrossing(WirePaths[FirstIndex], WirePaths[SecondIndex]) == EReadabilityBudget::Exhausted) { return; }
		}
	}
}

bool FWireReadabilityMeter::IsTargetWire(const FMeasuredWirePath& Path)
{
	return Path.OutputPin != nullptr && Path.InputPin != nullptr && IsTargetInputWire(*Path.OutputPin, *Path.InputPin);
}

bool FWireReadabilityMeter::IsCrossingSkipped(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	if (First.Key == Second.Key || First.LaneNetKey == Second.LaneNetKey) { return true; }
	if (First.InputNode == Second.InputNode && (IsTargetWire(First) || IsTargetWire(Second))) { return true; }
	return IsSeparated(First.RenderedBounds, Second.RenderedBounds);
}

EReadabilityBudget FWireReadabilityMeter::ChargeSegmentPairs(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	const int64 FirstSegmentCount = FMath::Max(0, First.RenderedPoints.Num() - 1);
	const int64 SecondSegmentCount = FMath::Max(0, Second.RenderedPoints.Num() - 1);
	if (SecondSegmentCount > 0 && FirstSegmentCount > WorkBudget.Remaining / SecondSegmentCount) { return MarkExhausted(); }
	if (!WorkBudget.TryConsume(FirstSegmentCount * SecondSegmentCount)) { return MarkExhausted(); }
	return EReadabilityBudget::Within;
}

TArray<FVector2D, TInlineAllocator<2>> FWireReadabilityMeter::SharedTerminals(
	const FMeasuredWirePath& First, const FMeasuredWirePath& Second
)
{
	TArray<FVector2D, TInlineAllocator<2>> Terminals;
	if (First.RenderedPoints.IsEmpty() || Second.RenderedPoints.IsEmpty()) { return Terminals; }
	const auto AddTerminal = [&Terminals](const FVector2D& Terminal)
	{
		if (!Terminals.ContainsByPredicate([&Terminal](const FVector2D& Existing) { return Existing.Equals(Terminal); }))
		{
			Terminals.Add(Terminal);
		}
	};
	if (PinsShareRenderedTerminal(First.OutputPin, Second.OutputPin)) { AddTerminal(First.RenderedPoints[0]); }
	if (PinsShareRenderedTerminal(First.OutputPin, Second.InputPin)) { AddTerminal(First.RenderedPoints[0]); }
	if (PinsShareRenderedTerminal(First.InputPin, Second.OutputPin)) { AddTerminal(First.RenderedPoints.Last()); }
	if (PinsShareRenderedTerminal(First.InputPin, Second.InputPin)) { AddTerminal(First.RenderedPoints.Last()); }
	return Terminals;
}

int32 FWireReadabilityMeter::IntersectionsOf(const FMeasuredWirePath& First, const FMeasuredWirePath& Second) const
{
	const TArray<FVector2D, TInlineAllocator<2>> Ignored = SharedTerminals(First, Second);
	if (CrossingWeaveDistance <= 0)
	{
		return CountRenderedPolylineIntersections(First.RenderedPoints, Second.RenderedPoints, Ignored);
	}
	return CountWeaveFreePolylineIntersections(
		First.RenderedPoints, Second.RenderedPoints, Ignored, static_cast<double>(CrossingWeaveDistance)
	);
}

void FWireReadabilityMeter::RecordCrossing(
	const FMeasuredWirePath& First, const FMeasuredWirePath& Second, const int32 IntersectionCount
)
{
	const bool bFirstKeyFirst = First.Key.Compare(Second.Key, ESearchCase::CaseSensitive) < 0;
	const FString PairKey = bFirstKeyFirst ? First.Key + TEXT("|") + Second.Key : Second.Key + TEXT("|") + First.Key;
	if (!First.bExecution && !Second.bExecution)
	{
		Metrics.DataWireCrossings.Add(PairKey);
		Metrics.DataWireCrossingCount += IntersectionCount;
		return;
	}
	Metrics.ExecutionWireCrossings.Add(PairKey);
	Metrics.ExecutionWireCrossingCount += IntersectionCount;
	if (First.bExecution && Second.bExecution) { Metrics.ExecutionOnlyWireCrossingCount += IntersectionCount; }
}

EReadabilityBudget FWireReadabilityMeter::CountCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	if (IsCrossingSkipped(First, Second)) { return EReadabilityBudget::Within; }
	if (ChargeSegmentPairs(First, Second) == EReadabilityBudget::Exhausted) { return EReadabilityBudget::Exhausted; }
	const int32 IntersectionCount = IntersectionsOf(First, Second);
	if (IntersectionCount > 0) { RecordCrossing(First, Second, IntersectionCount); }
	return EReadabilityBudget::Within;
}

void MeasureWireReadability(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const double MinimumPreferredExecutionGap,
	const EWirePaths WireRoutes,
	FReadabilityWorkBudget& WorkBudget,
	FReadabilityMetrics& OutMetrics
)
{
	FWireReadabilityMeter(Nodes, PinRecords, Positions, MinimumPreferredExecutionGap, WorkBudget, OutMetrics)
		.Measure(Edges, WireRoutes);
}
