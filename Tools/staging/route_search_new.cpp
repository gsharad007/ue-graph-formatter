struct FRouteSearchInputs
{
	const FRerouteEdge& Edge;
	TConstArrayView<FRerouteObstacle> Obstacles;
	TConstArrayView<FRerouteObstacle> DirectObstacles;
	TConstArrayView<FReservedRoute> ReservedRoutes;
	const FRerouteSettings& Settings;
	double GridSize = 0.0;
};

struct FRouteSearchResult
{
	TArray<FVector2D> Waypoints;
	ERouteRequirement Requirement = ERouteRequirement::Optional;
	EDirectWireCondition DirectWire = EDirectWireCondition::ObstructedOrBackward;
	FString Failure;
};

struct FCandidateTerms
{
	int32 Order = 0;
	double Bonus = 0.0;
	ECandidateCleanup Cleanup = ECandidateCleanup::Simplify;
	double Clearance = 0.0;
};

struct FRouteCandidate
{
	TArray<FVector2D> Points;
	FCandidateTerms Terms;
	FRouteGeometry Geometry;
};

enum class ERouteDirection : uint8
{
	Forward,
	Backward
};

enum class ESeen : uint8
{
	First,
	Repeat
};

struct FColumnDrops
{
	double OutputX = 0.0;
	double InputX = 0.0;
};

struct FGutterCorridorFrame
{
	double OutputX = 0.0;
	double InputX = 0.0;
	double LeftLimit = 0.0;
	double Margin = 0.0;
};

struct FGutterPair
{
	double SourceLane = 0.0;
	double TargetLane = 0.0;
};

struct FChannelFrame
{
	ERouteDirection Direction = ERouteDirection::Forward;
	double OutputDirection = 1.0;
	double InputDirection = -1.0;
	double BaseOutputX = 0.0;
	double BaseInputX = 0.0;
	double PortLaneStep = 0.0;
	int32 CandidateCount = 0;
};

struct FChannelLane
{
	double RouteY = 0.0;
	double PortOffset = 0.0;
};

[[nodiscard]]
FString PointsText(TConstArrayView<FVector2D> Points)
{
	FString Text;
	for (const FVector2D& Point : Points)
	{
		Text += FString::Printf(TEXT("(%.0f,%.0f)"), Point.X, Point.Y);
	}
	return Text;
}

[[nodiscard]]
TArray<FVector2D> CleanCandidate(TArray<FVector2D> Points, const ECandidateCleanup Cleanup)
{
	if (Cleanup == ECandidateCleanup::KeepCollinear) { return RemoveRepeatedPoints(MoveTemp(Points)); }
	return SimplifyPolyline(MoveTemp(Points));
}

[[nodiscard]]
TArray<FVector2D> MergeSpans(TArray<FVector2D> Spans)
{
	Spans.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
	TArray<FVector2D> Merged;
	for (const FVector2D& Span : Spans)
	{
		if (!Merged.IsEmpty() && Span.X <= Merged.Last().Y)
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

[[nodiscard]]
TOptional<double> NearestValue(TConstArrayView<double> Values, const double Target)
{
	double Best = TNumericLimits<double>::Max();
	for (const double Value : Values)
	{
		if (FMath::Abs(Value - Target) < FMath::Abs(Best - Target)) { Best = Value; }
	}
	if (Best < TNumericLimits<double>::Max()) { return Best; }
	return {};
}

[[nodiscard]]
bool IsStrictlyBetween(const double Value, const double Low, const double High)
{ return Value > Low && Value < High; }

template <typename ValueType>
[[nodiscard]]
ESeen MarkSeen(TSet<ValueType>& Seen, const ValueType& Value)
{
	bool bAlreadySeen = false;
	Seen.Add(Value, &bAlreadySeen);
	return bAlreadySeen ? ESeen::Repeat : ESeen::First;
}

[[nodiscard]]
const UEdGraphNode* PinOwnerNode(const UEdGraphPin* Pin)
{ return Pin != nullptr ? Pin->GetOwningNodeUnchecked() : nullptr; }

[[nodiscard]]
bool ShouldTraceEdge(const FRerouteEdge& Edge, const TArray<FString>* Trace)
{
	const FString TraceFilter = CVarDebugRouteTrace.GetValueOnAnyThread();
	return Trace != nullptr && !TraceFilter.IsEmpty() && Edge.StableKey.Contains(TraceFilter);
}

class FRouteSearch
{
public:
	FRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget& InBudget, TArray<FString>* InTrace);
	FRouteSearch(const FRouteSearch&) = delete;
	FRouteSearch& operator=(const FRouteSearch&) = delete;

	[[nodiscard]]
	FRouteSearchResult Run();

private:
	enum class EStep : uint8
	{
		Continue,
		Finished,
	};
	using FStep = EStep (FRouteSearch::*)();

	static constexpr int32 GutterCorridorFirstOrder = 2000;
	static constexpr int32 ColumnLaneFirstOrder = -1000;
	static constexpr int32 HomeChannelFirstOrder = -600;
	static constexpr int32 PreferredRouteOrder = -1;
	static constexpr int32 GutterRingLimit = 3;
	static constexpr int32 HomeLanesHugNodes = 2;

	EStep StartTrace();
	EStep SkipUnroutedDataWire();
	EStep MeasureEndpointBounds();
	EStep CheckDirectWireObstruction();
	EStep CheckDirectWireNearMiss();
	EStep RecordDirectWireCondition();
	EStep CheckDirectWireConflicts();
	EStep ChooseRouteFamilies();
	EStep SkipWhenNoRouteNeeded();
	EStep RecordRouteRequirement();
	EStep KeepAmbiguousManualKnots();
	EStep CountBaselineCrossings();
	EStep FindOuterLanes();
	EStep CollectLaneRunsForColoring();
	EStep TryGutterCorridors();
	EStep TryColumnRule();
	EStep TryPreferredRoute();
	EStep TryChannels();
	EStep StopWhenCandidatesExhaustedBudget();
	EStep TakeBestRoute();
	EStep DescribeFailure();

	[[nodiscard]]
	EStep StopIfExhausted() const;

	[[nodiscard]]
	bool IsDirectWireObstructed();
	[[nodiscard]]
	bool IsDirectWireNearMiss();
	[[nodiscard]]
	TArray<FVector2D> BuildPreferredRoute() const;
	[[nodiscard]]
	bool IsStraightExecution() const;
	[[nodiscard]]
	bool OverlapsWireCorridor(const FBox2D& InflatedObstacle) const;

	[[nodiscard]]
	double ClearOfOutputNode(double X) const;
	[[nodiscard]]
	double ClearOfInputNode(double X) const;
	[[nodiscard]]
	double ClearOutputDrop(double X) const;
	[[nodiscard]]
	double ClearInputDrop(double X) const;
	[[nodiscard]]
	double ColorLane(double Lane, double FromX, double ToX, double Direction) const;
	[[nodiscard]]
	double SideOfMiddle(double Lane) const;
	[[nodiscard]]
	bool IsHomeLane(double Lane) const;
	[[nodiscard]]
	bool IsAnchorRow(double Lane) const;
	[[nodiscard]]
	bool IsReservedLane(int32 LaneIndex) const;
	[[nodiscard]]
	FCandidateTerms DefaultTerms(int32 Order) const;

	[[nodiscard]]
	bool CanUseGutterCorridors() const;
	[[nodiscard]]
	FGutterCorridorFrame MakeGutterCorridorFrame() const;
	[[nodiscard]]
	int32 TryGutterPair(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, int32 FirstOrder);
	[[nodiscard]]
	TArray<FVector2D> CollectBlockedSpans(const FGutterPair& Pair, double Margin);
	[[nodiscard]]
	TArray<double> PickCorridors(const FGutterCorridorFrame& Frame, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TArray<double> FindCorridorCentres(double LeftLimit, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TOptional<double> CorridorCentre(double LeftLimit, double From, double To) const;
	[[nodiscard]]
	double RightOfSpans(double LeftLimit, TConstArrayView<FVector2D> Merged) const;
	[[nodiscard]]
	TArray<FVector2D> GutterCandidate(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, double Corridor) const;

	[[nodiscard]]
	int32 ColumnRingCount() const;
	void AddPreferredLane(TArray<double>& Lanes) const;
	void AddHomeLanes(TArray<double>& Lanes) const;
	void AddGutterRings(TArray<double>& Lanes, int32 RingCount) const;
	void AddSnappedGutters(TArray<double>& Lanes) const;
	void AddOuterRings(TArray<double>& Lanes, int32 RingCount) const;
	[[nodiscard]]
	TArray<double> BackwardColumnLanes() const;
	[[nodiscard]]
	TArray<double> ForwardColumnLanes() const;
	[[nodiscard]]
	FColumnDrops BackwardColumnDrops() const;
	[[nodiscard]]
	FColumnDrops ForwardColumnDrops() const;
	void TryColumnLanes(TConstArrayView<double> Lanes, FColumnDrops Drops, ERouteDirection Direction);
	[[nodiscard]]
	TOptional<double> ResolveColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops, ERouteDirection Direction) const;
	[[nodiscard]]
	TOptional<double> ResolveBackwardColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops) const;
	[[nodiscard]]
	double ResolveForwardColumnLane(double RawLane, int32 LaneIndex, FColumnDrops Drops) const;
	[[nodiscard]]
	FCandidateTerms ColumnTerms(double RawLane, int32 LaneIndex) const;
	[[nodiscard]]
	TArray<FVector2D> ColumnCandidate(double Lane, FColumnDrops Drops, ERouteDirection Direction) const;
	[[nodiscard]]
	TArray<FVector2D> BackwardColumnCandidate(double Lane, FColumnDrops Drops) const;
	[[nodiscard]]
	TArray<FVector2D> ForwardColumnCandidate(double Lane, FColumnDrops Drops) const;

	[[nodiscard]]
	FChannelFrame MakeChannelFrame() const;
	[[nodiscard]]
	double ChannelTerminalStub(ERouteDirection Direction) const;
	void TryHomeSliceChannels(const FChannelFrame& Frame);
	void TryOuterChannels(const FChannelFrame& Frame);
	[[nodiscard]]
	FChannelLane OuterChannelLane(const FChannelFrame& Frame, int32 CandidateIndex) const;
	void ConsiderChannel(const FChannelFrame& Frame, const FChannelLane& Lane, const FCandidateTerms& Terms);

	void Consider(TArray<FVector2D> Points, const FCandidateTerms& Terms);
	void JudgeCrossings(FRouteCandidate Candidate);
	void Score(FRouteCandidate Candidate, int32 AddedCrossings);
	void RecordClearRoute(const FRouteCandidate& Candidate);
	void KeepIfBest(FRouteCandidate Candidate, double CandidateScore);
	[[nodiscard]]
	bool HasRoutableShape(TConstArrayView<FVector2D> Points) const;
	[[nodiscard]]
	bool ExceedsKnotLimit(const FRouteCandidate& Candidate) const;
	[[nodiscard]]
	TOptional<FString> FindCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindSliceOrSelfCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindKnotCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	TOptional<FString> FindNodeCollision(const FRouteCandidate& Candidate);
	[[nodiscard]]
	int32 CountAddedCrossings(const TMap<FString, int32>& CandidateCounts) const;
	[[nodiscard]]
	int32 CountRemovedCrossings(const TMap<FString, int32>& CandidateCounts) const;
	[[nodiscard]]
	bool AddsCrossingsToUnobstructedWire(int32 AddedCrossings) const;
	[[nodiscard]]
	double RouteCost(const FRouteCandidate& Candidate, int32 AddedCrossings);
	[[nodiscard]]
	bool IsBetterThanBest(double CandidateScore, int32 Order) const;
	[[nodiscard]]
	FString FailureText() const;

	void TraceBudget(const TCHAR* Stage);
	void TraceEdge();
	void TraceLanes();
	void TraceReject(const FRouteCandidate& Candidate, const TCHAR* Reason);
	void TraceClear(const FRouteCandidate& Candidate, double CandidateScore, int32 AddedCrossings);

	const FRerouteEdge& Edge;
	TConstArrayView<FRerouteObstacle> Obstacles;
	TConstArrayView<FRerouteObstacle> DirectObstacles;
	TConstArrayView<FReservedRoute> ReservedRoutes;
	const FRerouteSettings& Settings;
	const double GridSize;
	FRoutePlanningBudget& Budget;
	TArray<FString>* Trace;
	const bool bTrace;
	const UEdGraphNode* const OutputNode;
	const UEdGraphNode* const InputNode;
	const double Clearance;
	const double Channel;
	const double GridStep;
	const bool bBackward;
	const bool bSliceLanes;
	const double HomeLaneClearance;
	const double MiddleY;
	const TArray<FVector2D> Baseline;

	FRouteSearchResult Result;
	FBox2D OutputBounds = FBox2D(EForceInit::ForceInit);
	FBox2D InputBounds = FBox2D(EForceInit::ForceInit);
	FRouteGeometry BaselineGeometry;
	bool bObstructed = false;
	bool bNearMiss = false;
	bool bWireConflict = false;
	bool bLongData = false;
	TArray<FVector2D> PreferredRoute;
	bool bHasPreferredRoute = false;
	bool bColumnRule = false;
	bool bDefectRoute = false;
	bool bNearMissOnly = false;
	bool bSearchRoutes = false;
	TMap<FString, int32> BaselineIntersectionCounts;
	double TopCandidate = 0.0;
	double BottomCandidate = 0.0;
	FLaneRuns LaneRuns;
	TArray<FVector2D> BestRoute;
	double BestScore = TNumericLimits<double>::Max();
	int32 BestOrder = MAX_int32;
	int32 MinimumRequiredKnots = MAX_int32;
	bool bFoundObstacleClearRoute = false;
	bool bRejectedCrossingRegression = false;
};

FRouteSearch::FRouteSearch(const FRouteSearchInputs& Inputs, FRoutePlanningBudget& InBudget, TArray<FString>* InTrace)
	: Edge(Inputs.Edge)
	, Obstacles(Inputs.Obstacles)
	, DirectObstacles(Inputs.DirectObstacles)
	, ReservedRoutes(Inputs.ReservedRoutes)
	, Settings(Inputs.Settings)
	, GridSize(Inputs.GridSize)
	, Budget(InBudget)
	, Trace(InTrace)
	, bTrace(ShouldTraceEdge(Inputs.Edge, InTrace))
	, OutputNode(PinOwnerNode(Inputs.Edge.OutputPin))
	, InputNode(PinOwnerNode(Inputs.Edge.InputPin))
	, Clearance(Inputs.Settings.ObstacleClearance)
	, Channel(FMath::Max(Inputs.Settings.ChannelSpacing, Inputs.GridSize))
	, GridStep(Inputs.GridSize > UE_DOUBLE_SMALL_NUMBER ? Inputs.GridSize : 1.0)
	, bBackward(IsBackwardRerouteEdge(Inputs.Edge, Inputs.Settings, Inputs.GridSize))
	, bSliceLanes(Inputs.Settings.SliceLaneMode > 0)
	, HomeLaneClearance(
		  Inputs.Settings.SliceLaneMode == HomeLanesHugNodes ? FMath::Max(0.0, GridStep - 1.0) : Inputs.Settings.ObstacleClearance
	  )
	, MiddleY((Inputs.Edge.OutputAnchor.Y + Inputs.Edge.InputAnchor.Y) * 0.5)
	, Baseline({ Inputs.Edge.OutputAnchor, Inputs.Edge.InputAnchor })
{ }

FRouteSearchResult FRouteSearch::Run()
{
	static constexpr FStep Steps[] = {
		&FRouteSearch::StartTrace,
		&FRouteSearch::SkipUnroutedDataWire,
		&FRouteSearch::MeasureEndpointBounds,
		&FRouteSearch::CheckDirectWireObstruction,
		&FRouteSearch::CheckDirectWireNearMiss,
		&FRouteSearch::RecordDirectWireCondition,
		&FRouteSearch::CheckDirectWireConflicts,
		&FRouteSearch::ChooseRouteFamilies,
		&FRouteSearch::SkipWhenNoRouteNeeded,
		&FRouteSearch::RecordRouteRequirement,
		&FRouteSearch::KeepAmbiguousManualKnots,
		&FRouteSearch::CountBaselineCrossings,
		&FRouteSearch::FindOuterLanes,
		&FRouteSearch::CollectLaneRunsForColoring,
		&FRouteSearch::TryGutterCorridors,
		&FRouteSearch::TryColumnRule,
		&FRouteSearch::TryPreferredRoute,
		&FRouteSearch::TryChannels,
		&FRouteSearch::StopWhenCandidatesExhaustedBudget,
		&FRouteSearch::TakeBestRoute,
		&FRouteSearch::DescribeFailure,
	};
	for (const FStep Step : Steps)
	{
		if ((this->*Step)() == EStep::Finished) { break; }
	}
	return MoveTemp(Result);
}

FRouteSearch::EStep FRouteSearch::StartTrace()
{
	TraceBudget(TEXT("start"));
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::SkipUnroutedDataWire()
{
	if (!Edge.bExecution && !Settings.bRouteDataWires) { return EStep::Finished; }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::MeasureEndpointBounds()
{
	if (!Settings.bDropsClearEndpoints && !Settings.bGutterCorridorRoutes) { return EStep::Continue; }
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (Obstacle.Node == OutputNode && Obstacle.Bounds.bIsValid) { OutputBounds = Obstacle.Bounds; }
		if (Obstacle.Node == InputNode && Obstacle.Bounds.bIsValid) { InputBounds = Obstacle.Bounds; }
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireObstruction()
{
	BaselineGeometry = MakeRouteGeometry(Baseline, Edge.Tangents);
	bObstructed = IsDirectWireObstructed();
	TraceBudget(TEXT("direct wire vs nodes"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireNearMiss()
{
	bNearMiss = IsDirectWireNearMiss();
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::RecordDirectWireCondition()
{
	Result.DirectWire = bBackward || bObstructed ? EDirectWireCondition::ObstructedOrBackward
												 : EDirectWireCondition::ForwardAndClear;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CheckDirectWireConflicts()
{
	bWireConflict = BaselineHasBlockingInteraction(BaselineGeometry, Edge, ReservedRoutes, Budget);
	TraceBudget(TEXT("direct wire vs wires"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::ChooseRouteFamilies()
{
	bLongData = !Edge.bExecution && Settings.bRouteDataWires && Edge.RankSpan >= Settings.LongDataWireRankThreshold;
	PreferredRoute = BuildPreferredRoute();
	bHasPreferredRoute = PreferredRoute.Num() >= 3 && IsOrthogonalPolyline(PreferredRoute);
	bColumnRule = Settings.bColumnReroutes && !Edge.ColumnSpans.IsEmpty() && !IsStraightExecution();
	bDefectRoute = bBackward || bObstructed || bWireConflict || bLongData || bHasPreferredRoute;
	TraceEdge();
	bNearMissOnly = bNearMiss && !bDefectRoute;
	bSearchRoutes = bDefectRoute || bNearMiss;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::SkipWhenNoRouteNeeded()
{
	if (!bSearchRoutes && !bColumnRule) { return EStep::Finished; }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::RecordRouteRequirement()
{
	Result.Requirement = bDefectRoute ? ERouteRequirement::Required : ERouteRequirement::Optional;
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::KeepAmbiguousManualKnots()
{
	if (!KnotHasAdditionalConnections(OutputNode) && !KnotHasAdditionalConnections(InputNode)) { return EStep::Continue; }
	Result.Failure = TEXT("A multi-link manual reroute endpoint was preserved because its post-route tangent is ambiguous.");
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::CountBaselineCrossings()
{
	BaselineIntersectionCounts = CollectRouteIntersectionCounts(BaselineGeometry, Edge, ReservedRoutes, Budget);
	TraceBudget(TEXT("direct wire crossings"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::FindOuterLanes()
{
	TopCandidate = FMath::Min(Edge.OutputAnchor.Y, Edge.InputAnchor.Y) - Channel;
	BottomCandidate = FMath::Max(Edge.OutputAnchor.Y, Edge.InputAnchor.Y) + Channel;
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid) { continue; }
		const FBox2D Inflated = Inflate(Obstacle.Bounds, Clearance);
		if (!OverlapsWireCorridor(Inflated)) { continue; }
		TopCandidate = FMath::Min(TopCandidate, Inflated.Min.Y - Channel);
		BottomCandidate = FMath::Max(BottomCandidate, Inflated.Max.Y + Channel);
	}
	TopCandidate = Snap(TopCandidate, GridSize);
	BottomCandidate = Snap(BottomCandidate, GridSize);
	TraceLanes();
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::CollectLaneRunsForColoring()
{
	if (Settings.bLaneIntervalColoring) { LaneRuns = CollectLaneRuns(ReservedRoutes); }
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryGutterCorridors()
{
	if (!CanUseGutterCorridors()) { return EStep::Continue; }
	const FGutterCorridorFrame Frame = MakeGutterCorridorFrame();
	int32 Order = GutterCorridorFirstOrder;
	for (const double SourceLane : Edge.OutputGutterLanesY)
	{
		for (const double TargetLane : Edge.InputGutterLanesY)
		{
			if (Budget.bExhausted || FMath::IsNearlyEqual(SourceLane, TargetLane)) { continue; }
			Order += TryGutterPair(Frame, FGutterPair{ SourceLane, TargetLane }, Order);
		}
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryColumnRule()
{
	if (!bColumnRule) { return EStep::Continue; }
	if (bBackward)
	{
		TryColumnLanes(BackwardColumnLanes(), BackwardColumnDrops(), ERouteDirection::Backward);
	}
	else
	{
		TryColumnLanes(ForwardColumnLanes(), ForwardColumnDrops(), ERouteDirection::Forward);
	}
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryPreferredRoute()
{
	if (!bHasPreferredRoute) { return EStep::Continue; }
	FCandidateTerms Terms = DefaultTerms(PreferredRouteOrder);
	Terms.Bonus = PreferredRouteBonus;
	Consider(MoveTemp(PreferredRoute), Terms);
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::TryChannels()
{
	if (Edge.bValidatePreferredWaypointsOnly || !bSearchRoutes) { return EStep::Continue; }
	const FChannelFrame Frame = MakeChannelFrame();
	TryHomeSliceChannels(Frame);
	TryOuterChannels(Frame);
	return EStep::Continue;
}

FRouteSearch::EStep FRouteSearch::StopWhenCandidatesExhaustedBudget()
{
	TraceBudget(TEXT("candidates"));
	return StopIfExhausted();
}

FRouteSearch::EStep FRouteSearch::TakeBestRoute()
{
	if (BestRoute.Num() < 2) { return EStep::Continue; }
	BestRoute.RemoveAt(BestRoute.Num() - 1);
	BestRoute.RemoveAt(0);
	Result.Waypoints = MoveTemp(BestRoute);
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::DescribeFailure()
{
	Result.Failure = FailureText();
	return EStep::Finished;
}

FRouteSearch::EStep FRouteSearch::StopIfExhausted() const
{ return Budget.bExhausted ? EStep::Finished : EStep::Continue; }

bool FRouteSearch::IsDirectWireObstructed()
{
	if (Settings.bObstructionLikeScorecard)
	{
		return RenderedPolylineEntersNodeInterior(BaselineGeometry, DirectObstacles, OutputNode, InputNode, Budget);
	}
	return RenderedPolylineIntersectsAnyObstacle(
		BaselineGeometry, Baseline, DirectObstacles, OutputNode, InputNode, Edge.Tangents, Clearance, Budget
	);
}

bool FRouteSearch::IsDirectWireNearMiss()
{
	if (!Settings.bObstructionLikeScorecard || !Settings.bNearMissNeedsFewerCrossings || bObstructed) { return false; }
	return RenderedPolylineIntersectsAnyObstacle(
		BaselineGeometry, Baseline, DirectObstacles, OutputNode, InputNode, Edge.Tangents, Clearance, Budget
	);
}

TArray<FVector2D> FRouteSearch::BuildPreferredRoute() const
{
	if (Edge.PreferredWaypoints.IsEmpty()) { return {}; }
	TArray<FVector2D> Route;
	Route.Reserve(Edge.PreferredWaypoints.Num() + 2);
	Route.Add(Edge.OutputAnchor);
	Route.Append(Edge.PreferredWaypoints);
	Route.Add(Edge.InputAnchor);
	return SimplifyPolyline(MoveTemp(Route));
}

bool FRouteSearch::IsStraightExecution() const
{
	return Edge.bExecution && Settings.bReplaceExclusiveSourceLink
		&& FMath::IsNearlyEqual(Edge.OutputAnchor.Y, Edge.InputAnchor.Y, 1.0);
}

bool FRouteSearch::OverlapsWireCorridor(const FBox2D& InflatedObstacle) const
{
	const double CorridorMinX = FMath::Min(Edge.OutputAnchor.X, Edge.InputAnchor.X) - Channel;
	const double CorridorMaxX = FMath::Max(Edge.OutputAnchor.X, Edge.InputAnchor.X) + Channel;
	return InflatedObstacle.Max.X >= CorridorMinX && InflatedObstacle.Min.X <= CorridorMaxX;
}

double FRouteSearch::ClearOfOutputNode(const double X) const
{
	if (!OutputBounds.bIsValid || X < OutputBounds.Min.X) { return X; }
	const double Minimum = OutputBounds.Max.X + RerouteKnotWidth * 0.5;
	return X >= Minimum ? X : FMath::CeilToDouble(Minimum / GridStep) * GridStep;
}

double FRouteSearch::ClearOfInputNode(const double X) const
{
	if (!InputBounds.bIsValid || X > InputBounds.Max.X) { return X; }
	const double Maximum = InputBounds.Min.X - RerouteKnotWidth * 0.5;
	return X <= Maximum ? X : FMath::FloorToDouble(Maximum / GridStep) * GridStep;
}

double FRouteSearch::ClearOutputDrop(const double X) const
{ return Settings.bDropsClearEndpoints ? ClearOfOutputNode(X) : X; }

double FRouteSearch::ClearInputDrop(const double X) const
{ return Settings.bDropsClearEndpoints ? ClearOfInputNode(X) : X; }

double FRouteSearch::ColorLane(const double Lane, const double FromX, const double ToX, const double Direction) const
{
	if (!Settings.bLaneIntervalColoring) { return Lane; }
	return FirstFreeLane(LaneRuns, Lane, FromX, ToX, Channel, Direction, Edge.OutputPin);
}

double FRouteSearch::SideOfMiddle(const double Lane) const
{ return Lane < MiddleY ? -1.0 : 1.0; }

bool FRouteSearch::IsHomeLane(const double Lane) const
{
	return bSliceLanes && Edge.HomeSliceLanesY.ContainsByPredicate([Lane](const double Home) { return Home == Lane; });
}

bool FRouteSearch::IsAnchorRow(const double Lane) const
{ return FMath::IsNearlyEqual(Lane, Edge.OutputAnchor.Y) || FMath::IsNearlyEqual(Lane, Edge.InputAnchor.Y); }

bool FRouteSearch::IsReservedLane(const int32 LaneIndex) const
{ return Edge.PreferredLaneY.IsSet() && LaneIndex == 0; }

FCandidateTerms FRouteSearch::DefaultTerms(const int32 Order) const
{
	FCandidateTerms Terms;
	Terms.Order = Order;
	Terms.Clearance = Clearance;
	return Terms;
}

bool FRouteSearch::CanUseGutterCorridors() const
{
	return Settings.bGutterCorridorRoutes && bSearchRoutes && !Edge.bValidatePreferredWaypointsOnly
		&& !Edge.OutputGutterLanesY.IsEmpty() && !Edge.InputGutterLanesY.IsEmpty()
		&& Edge.Tangents.Output != EKnotTangent::Reversed && Edge.Tangents.Input != EKnotTangent::Reversed;
}

FGutterCorridorFrame FRouteSearch::MakeGutterCorridorFrame() const
{
	FGutterCorridorFrame Frame;
	Frame.OutputX = ClearOfOutputNode(Snap(Edge.OutputAnchor.X + Channel, GridSize));
	Frame.InputX = ClearOfInputNode(Snap(Edge.InputAnchor.X - Channel, GridSize));
	Frame.LeftLimit = FMath::Min(Frame.OutputX, Frame.InputX);
	Frame.Margin = Clearance + SplineFlatteningTolerance + ApartMargin;
	return Frame;
}

int32 FRouteSearch::TryGutterPair(const FGutterCorridorFrame& Frame, const FGutterPair& Pair, const int32 FirstOrder)
{
	TArray<FVector2D> Blocked = CollectBlockedSpans(Pair, Frame.Margin);
	if (Budget.bExhausted) { return 0; }
	const TArray<double> Picks = PickCorridors(Frame, MergeSpans(MoveTemp(Blocked)));
	int32 Order = FirstOrder;
	for (const double Corridor : Picks)
	{
		Consider(GutterCandidate(Frame, Pair, Corridor), DefaultTerms(Order++));
	}
	return Picks.Num();
}

TArray<FVector2D> FRouteSearch::CollectBlockedSpans(const FGutterPair& Pair, const double Margin)
{
	const double Low = FMath::Min(Pair.SourceLane, Pair.TargetLane);
	const double High = FMath::Max(Pair.SourceLane, Pair.TargetLane);
	TArray<FVector2D> Blocked;
	for (const FRerouteObstacle& Obstacle : Obstacles)
	{
		if (!Obstacle.Bounds.bIsValid) { continue; }
		if (!Budget.TryConsume()) { break; }
		const FBox2D Box = Inflate(Obstacle.Bounds, Margin);
		if (Box.Max.Y < Low || Box.Min.Y > High) { continue; }
		Blocked.Add(FVector2D(Box.Min.X, Box.Max.X));
	}
	return Blocked;
}

TArray<double> FRouteSearch::PickCorridors(const FGutterCorridorFrame& Frame, TConstArrayView<FVector2D> Merged) const
{
	const TArray<double> Corridors = FindCorridorCentres(Frame.LeftLimit, Merged);
	TArray<double> Picks;
	for (const double Near : { Frame.InputX, Frame.OutputX })
	{
		const TOptional<double> Nearest = NearestValue(Corridors, Near);
		if (Nearest.IsSet()) { Picks.AddUnique(Nearest.GetValue()); }
	}
	Picks.AddUnique(RightOfSpans(Frame.LeftLimit, Merged));
	return Picks;
}

TArray<double> FRouteSearch::FindCorridorCentres(const double LeftLimit, TConstArrayView<FVector2D> Merged) const
{
	TArray<double> Corridors;
	double Previous = LeftLimit;
	for (const FVector2D& Span : Merged)
	{
		const TOptional<double> Centre = CorridorCentre(LeftLimit, Previous, Span.X);
		if (Centre.IsSet()) { Corridors.Add(Centre.GetValue()); }
		Previous = FMath::Max(Previous, Span.Y);
	}
	return Corridors;
}

TOptional<double> FRouteSearch::CorridorCentre(const double LeftLimit, const double From, const double To) const
{
	const double Left = FMath::Max(From, LeftLimit);
	if (To - Left < 2.0 * GridStep) { return {}; }
	const double Centre = FMath::RoundToDouble((Left + To) * 0.5 / GridStep) * GridStep;
	if (!IsStrictlyBetween(Centre, Left, To)) { return {}; }
	return Centre;
}

double FRouteSearch::RightOfSpans(const double LeftLimit, TConstArrayView<FVector2D> Merged) const
{
	double Right = LeftLimit;
	for (const FVector2D& Span : Merged)
	{
		Right = FMath::Max(Right, Span.Y);
	}
	return FMath::CeilToDouble((FMath::Max(Right, LeftLimit) + GridStep) / GridStep) * GridStep;
}

TArray<FVector2D> FRouteSearch::GutterCandidate(
	const FGutterCorridorFrame& Frame, const FGutterPair& Pair, const double Corridor
) const
{
	return TArray<FVector2D>{
		Edge.OutputAnchor,
		FVector2D(Frame.OutputX, Edge.OutputAnchor.Y),
		FVector2D(Frame.OutputX, Pair.SourceLane),
		FVector2D(Corridor, Pair.SourceLane),
		FVector2D(Corridor, Pair.TargetLane),
		FVector2D(Frame.InputX, Pair.TargetLane),
		FVector2D(Frame.InputX, Edge.InputAnchor.Y),
		Edge.InputAnchor,
	};
}

int32 FRouteSearch::ColumnRingCount() const
{ return FMath::Clamp(1 + ReservedRoutes.Num(), 1, MaxChannelCandidateCount / 2); }

void FRouteSearch::AddPreferredLane(TArray<double>& Lanes) const
{
	if (Edge.PreferredLaneY.IsSet()) { Lanes.AddUnique(Edge.PreferredLaneY.GetValue()); }
}

void FRouteSearch::AddHomeLanes(TArray<double>& Lanes) const
{
	if (!bSliceLanes) { return; }
	for (const double Home : Edge.HomeSliceLanesY)
	{
		Lanes.AddUnique(Home);
	}
}

void FRouteSearch::AddGutterRings(TArray<double>& Lanes, const int32 RingCount) const
{
	for (const double Gutter : Edge.GutterLanesY)
	{
		for (int32 Ring = 0; Ring < RingCount; ++Ring)
		{
			Lanes.AddUnique(Snap(Gutter + Ring * Channel, GridSize));
			Lanes.AddUnique(Snap(Gutter - Ring * Channel, GridSize));
		}
	}
}

void FRouteSearch::AddSnappedGutters(TArray<double>& Lanes) const
{
	for (const double Gutter : Edge.GutterLanesY)
	{
		Lanes.AddUnique(Snap(Gutter, GridSize));
	}
}

void FRouteSearch::AddOuterRings(TArray<double>& Lanes, const int32 RingCount) const
{
	for (int32 Ring = 0; Ring < RingCount; ++Ring)
	{
		Lanes.AddUnique(TopCandidate - Ring * Channel);
		Lanes.AddUnique(BottomCandidate + Ring * Channel);
	}
}

TArray<double> FRouteSearch::BackwardColumnLanes() const
{
	TArray<double> Lanes;
	AddPreferredLane(Lanes);
	AddHomeLanes(Lanes);
	AddGutterRings(Lanes, FMath::Min(ColumnRingCount(), GutterRingLimit));
	AddOuterRings(Lanes, ColumnRingCount());
	return Lanes;
}

TArray<double> FRouteSearch::ForwardColumnLanes() const
{
	TArray<double> Lanes;
	AddPreferredLane(Lanes);
	Lanes.AddUnique(Edge.OutputAnchor.Y);
	Lanes.AddUnique(Edge.InputAnchor.Y);
	AddHomeLanes(Lanes);
	AddSnappedGutters(Lanes);
	AddOuterRings(Lanes, ColumnRingCount());
	return Lanes;
}

FColumnDrops FRouteSearch::BackwardColumnDrops() const
{
	FColumnDrops Drops;
	Drops.OutputX = ClearOutputDrop(Snap(Edge.OutputAnchor.X + Channel, GridSize));
	Drops.InputX = ClearInputDrop(Snap(Edge.InputAnchor.X - Channel, GridSize));
	return Drops;
}

FColumnDrops FRouteSearch::ForwardColumnDrops() const
{
	const double FirstColumnLeft = Edge.ColumnSpans[0].X;
	const double LastColumnRight = Edge.ColumnSpans.Last().Y;
	const double OutputGap = FMath::Max(0.0, FirstColumnLeft - Edge.OutputAnchor.X);
	const double InputGap = FMath::Max(0.0, Edge.InputAnchor.X - LastColumnRight);
	const double OutputStubX = Snap(Edge.OutputAnchor.X + FMath::Min(Channel, OutputGap * 0.5), GridSize);
	const double InputStubX = Snap(Edge.InputAnchor.X - FMath::Min(Channel, InputGap * 0.5), GridSize);
	const double ClearedOutputX = ClearOutputDrop(OutputStubX);
	const double ClearedInputX = ClearInputDrop(InputStubX);
	FColumnDrops Drops;
	Drops.OutputX = ClearedOutputX <= FirstColumnLeft ? ClearedOutputX : OutputStubX;
	Drops.InputX = ClearedInputX >= LastColumnRight ? ClearedInputX : InputStubX;
	return Drops;
}

void FRouteSearch::TryColumnLanes(TConstArrayView<double> Lanes, const FColumnDrops Drops, const ERouteDirection Direction)
{
	TSet<double> TriedLanes;
	for (int32 LaneIndex = 0; LaneIndex < Lanes.Num() && !Budget.bExhausted; ++LaneIndex)
	{
		const TOptional<double> Lane = ResolveColumnLane(Lanes[LaneIndex], LaneIndex, Drops, Direction);
		if (!Lane.IsSet() || MarkSeen(TriedLanes, Lane.GetValue()) == ESeen::Repeat) { continue; }
		Consider(ColumnCandidate(Lane.GetValue(), Drops, Direction), ColumnTerms(Lanes[LaneIndex], LaneIndex));
	}
}

TOptional<double> FRouteSearch::ResolveColumnLane(
	const double RawLane, const int32 LaneIndex, const FColumnDrops Drops, const ERouteDirection Direction
) const
{
	if (Direction == ERouteDirection::Backward) { return ResolveBackwardColumnLane(RawLane, LaneIndex, Drops); }
	return ResolveForwardColumnLane(RawLane, LaneIndex, Drops);
}

TOptional<double> FRouteSearch::ResolveBackwardColumnLane(
	const double RawLane, const int32 LaneIndex, const FColumnDrops Drops
) const
{
	const double Lane =
		IsReservedLane(LaneIndex) ? RawLane : ColorLane(RawLane, Drops.InputX, Drops.OutputX, SideOfMiddle(RawLane));
	if (IsAnchorRow(Lane)) { return {}; }
	return Lane;
}

double FRouteSearch::ResolveForwardColumnLane(const double RawLane, const int32 LaneIndex, const FColumnDrops Drops) const
{
	if (IsReservedLane(LaneIndex) || IsAnchorRow(RawLane)) { return RawLane; }
	return ColorLane(RawLane, Drops.OutputX, Drops.InputX, SideOfMiddle(RawLane));
}

FCandidateTerms FRouteSearch::ColumnTerms(const double RawLane, const int32 LaneIndex) const
{
	FCandidateTerms Terms = DefaultTerms(LaneIndex + ColumnLaneFirstOrder);
	Terms.Bonus = IsReservedLane(LaneIndex) ? 2.0 * PreferredRouteBonus : PreferredRouteBonus;
	Terms.Cleanup = ECandidateCleanup::KeepCollinear;
	Terms.Clearance = IsHomeLane(RawLane) ? HomeLaneClearance : Clearance;
	return Terms;
}

TArray<FVector2D> FRouteSearch::ColumnCandidate(const double Lane, const FColumnDrops Drops, const ERouteDirection Direction) const
{
	if (Direction == ERouteDirection::Backward) { return BackwardColumnCandidate(Lane, Drops); }
	return ForwardColumnCandidate(Lane, Drops);
}

TArray<FVector2D> FRouteSearch::BackwardColumnCandidate(const double Lane, const FColumnDrops Drops) const
{
	TArray<FVector2D> Candidate{
		Edge.OutputAnchor,
		FVector2D(Drops.OutputX, Edge.OutputAnchor.Y),
		FVector2D(Drops.OutputX, Lane),
	};
	for (int32 SpanIndex = Edge.ColumnSpans.Num() - 1; SpanIndex >= 0; --SpanIndex)
	{
		Candidate.Add(FVector2D(Edge.ColumnSpans[SpanIndex].Y, Lane));
		Candidate.Add(FVector2D(Edge.ColumnSpans[SpanIndex].X, Lane));
	}
	Candidate.Add(FVector2D(Drops.InputX, Lane));
	Candidate.Add(FVector2D(Drops.InputX, Edge.InputAnchor.Y));
	Candidate.Add(Edge.InputAnchor);
	return Candidate;
}

TArray<FVector2D> FRouteSearch::ForwardColumnCandidate(const double Lane, const FColumnDrops Drops) const
{
	TArray<FVector2D> Candidate{ Edge.OutputAnchor };
	if (!FMath::IsNearlyEqual(Lane, Edge.OutputAnchor.Y))
	{
		Candidate.Add(FVector2D(Drops.OutputX, Edge.OutputAnchor.Y));
		Candidate.Add(FVector2D(Drops.OutputX, Lane));
	}
	for (const FVector2D& Span : Edge.ColumnSpans)
	{
		Candidate.Add(FVector2D(Span.X, Lane));
		Candidate.Add(FVector2D(Span.Y, Lane));
	}
	if (!FMath::IsNearlyEqual(Lane, Edge.InputAnchor.Y))
	{
		Candidate.Add(FVector2D(Drops.InputX, Lane));
		Candidate.Add(FVector2D(Drops.InputX, Edge.InputAnchor.Y));
	}
	Candidate.Add(Edge.InputAnchor);
	return Candidate;
}

FChannelFrame FRouteSearch::MakeChannelFrame() const
{
	FChannelFrame Frame;
	Frame.Direction = Edge.InputAnchor.X <= Edge.OutputAnchor.X ? ERouteDirection::Backward : ERouteDirection::Forward;
	const double TerminalStub = ChannelTerminalStub(Frame.Direction);
	Frame.OutputDirection = Edge.Tangents.Output == EKnotTangent::Reversed ? -1.0 : 1.0;
	Frame.InputDirection = Edge.Tangents.Input == EKnotTangent::Reversed ? 1.0 : -1.0;
	const double OutputStubX = Snap(Edge.OutputAnchor.X + Frame.OutputDirection * TerminalStub, GridSize);
	const double InputStubX = Snap(Edge.InputAnchor.X + Frame.InputDirection * TerminalStub, GridSize);
	Frame.BaseOutputX = Edge.Tangents.Output == EKnotTangent::Reversed ? OutputStubX : ClearOutputDrop(OutputStubX);
	Frame.BaseInputX = Edge.Tangents.Input == EKnotTangent::Reversed ? InputStubX : ClearInputDrop(InputStubX);
	Frame.PortLaneStep = FMath::Max(Channel, Snap(RerouteKnotWidth + Channel, GridSize));
	Frame.CandidateCount = FMath::Clamp(2 + ReservedRoutes.Num() * 2, 2, MaxChannelCandidateCount);
	return Frame;
}

double FRouteSearch::ChannelTerminalStub(const ERouteDirection Direction) const
{
	if (Direction == ERouteDirection::Backward) { return Channel; }
	const double HalfAvailableGap = (Edge.InputAnchor.X - Edge.OutputAnchor.X - GridSize) * 0.5;
	return FMath::Min(Channel, FMath::Max(0.0, FMath::FloorToDouble(HalfAvailableGap / GridSize) * GridSize));
}

void FRouteSearch::TryHomeSliceChannels(const FChannelFrame& Frame)
{
	if (!bSliceLanes) { return; }
	for (int32 HomeIndex = 0; HomeIndex < Edge.HomeSliceLanesY.Num() && !Budget.bExhausted; ++HomeIndex)
	{
		FCandidateTerms Terms = DefaultTerms(HomeIndex + HomeChannelFirstOrder);
		Terms.Clearance = HomeLaneClearance;
		ConsiderChannel(Frame, FChannelLane{ Edge.HomeSliceLanesY[HomeIndex], 0.0 }, Terms);
	}
}

void FRouteSearch::TryOuterChannels(const FChannelFrame& Frame)
{
	TSet<FVector2D> TriedChannels;
	for (int32 CandidateIndex = 0; CandidateIndex < Frame.CandidateCount && !Budget.bExhausted; ++CandidateIndex)
	{
		const FChannelLane Lane = OuterChannelLane(Frame, CandidateIndex);
		if (MarkSeen(TriedChannels, FVector2D(Lane.RouteY, Lane.PortOffset)) == ESeen::Repeat) { continue; }
		ConsiderChannel(Frame, Lane, DefaultTerms(CandidateIndex));
	}
}

FChannelLane FRouteSearch::OuterChannelLane(const FChannelFrame& Frame, const int32 CandidateIndex) const
{
	const bool bTop = CandidateIndex % 2 == 0;
	const int32 ChannelRing = CandidateIndex / 2;
	FChannelLane Lane;
	Lane.PortOffset = Frame.Direction == ERouteDirection::Backward ? CandidateIndex * Frame.PortLaneStep : 0.0;
	const double RawY = bTop ? TopCandidate - ChannelRing * Channel : BottomCandidate + ChannelRing * Channel;
	const double FromX = Frame.BaseOutputX + Frame.OutputDirection * Lane.PortOffset;
	const double ToX = Frame.BaseInputX + Frame.InputDirection * Lane.PortOffset;
	Lane.RouteY = ColorLane(RawY, FromX, ToX, bTop ? -1.0 : 1.0);
	return Lane;
}

void FRouteSearch::ConsiderChannel(const FChannelFrame& Frame, const FChannelLane& Lane, const FCandidateTerms& Terms)
{
	const double OutputChannelX = Frame.BaseOutputX + Frame.OutputDirection * Lane.PortOffset;
	const double InputChannelX = Frame.BaseInputX + Frame.InputDirection * Lane.PortOffset;
	if (Frame.Direction == ERouteDirection::Forward && OutputChannelX >= InputChannelX) { return; }
	TArray<FVector2D> Candidate{
		Edge.OutputAnchor,
		FVector2D(OutputChannelX, Edge.OutputAnchor.Y),
		FVector2D(OutputChannelX, Lane.RouteY),
		FVector2D(InputChannelX, Lane.RouteY),
		FVector2D(InputChannelX, Edge.InputAnchor.Y),
		Edge.InputAnchor,
	};
	Consider(MoveTemp(Candidate), Terms);
}

void FRouteSearch::Consider(TArray<FVector2D> Points, const FCandidateTerms& Terms)
{
	if (Budget.bExhausted) { return; }
	FRouteCandidate Candidate{ CleanCandidate(MoveTemp(Points), Terms.Cleanup), Terms, {} };
	if (!HasRoutableShape(Candidate.Points))
	{
		TraceReject(Candidate, TEXT("shape"));
		return;
	}
	Candidate.Geometry = MakeRouteGeometry(Candidate.Points, Edge.Tangents);
	const TOptional<FString> Collision = FindCollision(Candidate);
	if (Collision.IsSet())
	{
		TraceReject(Candidate, *Collision.GetValue());
		return;
	}
	RecordClearRoute(Candidate);
	if (ExceedsKnotLimit(Candidate))
	{
		TraceReject(Candidate, TEXT("too-many-knots"));
		return;
	}
	JudgeCrossings(MoveTemp(Candidate));
}

void FRouteSearch::JudgeCrossings(FRouteCandidate Candidate)
{
	const TMap<FString, int32> CandidateCounts =
		CollectRouteIntersectionCounts(Candidate.Geometry, Edge, ReservedRoutes, Budget);
	if (Budget.bExhausted) { return; }
	const int32 AddedCrossings = CountAddedCrossings(CandidateCounts);
	if (AddsCrossingsToUnobstructedWire(AddedCrossings))
	{
		TraceReject(Candidate, TEXT("adds-crossings"));
		bRejectedCrossingRegression = true;
		return;
	}
	if (bNearMissOnly && CountRemovedCrossings(CandidateCounts) == 0)
	{
		TraceReject(Candidate, TEXT("near-miss-no-gain"));
		return;
	}
	Score(MoveTemp(Candidate), AddedCrossings);
}

void FRouteSearch::Score(FRouteCandidate Candidate, const int32 AddedCrossings)
{
	double CandidateScore = RouteCost(Candidate, AddedCrossings);
	if (Budget.bExhausted) { return; }
	CandidateScore -= Candidate.Terms.Bonus;
	TraceClear(Candidate, CandidateScore, AddedCrossings);
	KeepIfBest(MoveTemp(Candidate), CandidateScore);
}

void FRouteSearch::RecordClearRoute(const FRouteCandidate& Candidate)
{
	bFoundObstacleClearRoute = true;
	MinimumRequiredKnots = FMath::Min(MinimumRequiredKnots, Candidate.Points.Num() - 2);
}

void FRouteSearch::KeepIfBest(FRouteCandidate Candidate, const double CandidateScore)
{
	if (!IsBetterThanBest(CandidateScore, Candidate.Terms.Order)) { return; }
	BestScore = CandidateScore;
	BestOrder = Candidate.Terms.Order;
	BestRoute = MoveTemp(Candidate.Points);
}

bool FRouteSearch::ExceedsKnotLimit(const FRouteCandidate& Candidate) const
{ return Candidate.Points.Num() - 2 > Settings.MaxKnotsPerWire; }

bool FRouteSearch::HasRoutableShape(TConstArrayView<FVector2D> Points) const
{
	return Points.Num() >= 3 && IsOrthogonalPolyline(Points)
		&& CandidatePreservesEndpointKnotTangents(Points, Edge, OutputNode, InputNode);
}

TOptional<FString> FRouteSearch::FindCollision(const FRouteCandidate& Candidate)
{
	TOptional<FString> Collision = FindSliceOrSelfCollision(Candidate);
	if (!Collision.IsSet()) { Collision = FindKnotCollision(Candidate); }
	if (!Collision.IsSet()) { Collision = FindNodeCollision(Candidate); }
	return Collision;
}

TOptional<FString> FRouteSearch::FindSliceOrSelfCollision(const FRouteCandidate& Candidate)
{
	if (bSliceLanes && RenderedPolylineEntersBoxes(Candidate.Geometry, Edge.ForeignSliceBoxes))
	{
		return FString(TEXT("foreign-slice"));
	}
	if (RenderedPolylineSelfIntersects(Candidate.Geometry, Budget) || Budget.bExhausted)
	{
		return FString(TEXT("self-crossing"));
	}
	return {};
}

TOptional<FString> FRouteSearch::FindKnotCollision(const FRouteCandidate& Candidate)
{
	FString KnotHit;
	if (!CandidateKnotBoundsCollide(Candidate.Geometry, Obstacles, ReservedRoutes, Budget, bTrace ? &KnotHit : nullptr)
		&& !Budget.bExhausted)
	{
		return {};
	}
	return FString::Printf(TEXT("knot-collision %s"), *KnotHit);
}

TOptional<FString> FRouteSearch::FindNodeCollision(const FRouteCandidate& Candidate)
{
	const UEdGraphNode* HitNode = nullptr;
	if (!RenderedPolylineIntersectsAnyObstacle(
			Candidate.Geometry,
			Candidate.Points,
			Obstacles,
			OutputNode,
			InputNode,
			Edge.Tangents,
			Candidate.Terms.Clearance,
			Budget,
			&HitNode
		)
		&& !Budget.bExhausted)
	{
		return {};
	}
	return FString::Printf(TEXT("hits %s"), HitNode != nullptr ? *HitNode->GetName() : TEXT("?"));
}

int32 FRouteSearch::CountAddedCrossings(const TMap<FString, int32>& CandidateCounts) const
{
	int32 AddedCrossings = 0;
	for (const TPair<FString, int32>& CandidateIntersection : CandidateCounts)
	{
		AddedCrossings +=
			FMath::Max(0, CandidateIntersection.Value - BaselineIntersectionCounts.FindRef(CandidateIntersection.Key));
	}
	return AddedCrossings;
}

int32 FRouteSearch::CountRemovedCrossings(const TMap<FString, int32>& CandidateCounts) const
{
	int32 RemovedCrossings = 0;
	for (const TPair<FString, int32>& BaselineIntersection : BaselineIntersectionCounts)
	{
		RemovedCrossings +=
			FMath::Max(0, BaselineIntersection.Value - CandidateCounts.FindRef(BaselineIntersection.Key));
	}
	return RemovedCrossings;
}

bool FRouteSearch::AddsCrossingsToUnobstructedWire(const int32 AddedCrossings) const
{ return AddedCrossings > 0 && !bObstructed; }

double FRouteSearch::RouteCost(const FRouteCandidate& Candidate, const int32 AddedCrossings)
{
	const ESegmentPairs SegmentPairs = Settings.bLaneIntervalColoring ? ESegmentPairs::Skip : ESegmentPairs::Check;
	double Cost = Candidate.Geometry.RenderedLength
				+ RouteInteractionCost(Candidate.Geometry, ReservedRoutes, Channel, Budget, SegmentPairs)
				+ AddedCrossingCost(AddedCrossings);
	if (Settings.bLaneIntervalColoring) { Cost += LaneRunCost(Candidate.Points, LaneRuns, Channel, Edge.OutputPin); }
	return Cost;
}

bool FRouteSearch::IsBetterThanBest(const double CandidateScore, const int32 Order) const
{
	return CandidateScore < BestScore - UE_DOUBLE_SMALL_NUMBER
		|| (FMath::IsNearlyEqual(CandidateScore, BestScore) && Order < BestOrder);
}

FString FRouteSearch::FailureText() const
{
	if (bRejectedCrossingRegression)
	{
		return TEXT("Every route within the configured knot limit would add a crossing, and the direct wire is clear of nodes.");
	}
	if (bFoundObstacleClearRoute && MinimumRequiredKnots != MAX_int32)
	{
		return FString::Printf(
			TEXT("The safe route needs %d knots, exceeding the configured limit of %d."), MinimumRequiredKnots, Settings.MaxKnotsPerWire
		);
	}
	return TEXT("No deterministic routing channel clears the measured node and reserved wire obstacles.");
}

void FRouteSearch::TraceBudget(const TCHAR* Stage)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace budget after %s: %d left%s"),
			Stage,
			Budget.RemainingComparisons,
			Budget.bExhausted ? TEXT(", exhausted") : TEXT("")
		)
	);
}

void FRouteSearch::TraceEdge()
{
	if (!bTrace) { return; }
	const FString PreferredLane =
		Edge.PreferredLaneY.IsSet() ? FString::Printf(TEXT("%.0f"), Edge.PreferredLaneY.GetValue()) : FString(TEXT("-"));
	Trace->Add(
		FString::Printf(
			TEXT("Trace %s: out (%.0f,%.0f) in (%.0f,%.0f) backward %d obstructed %d wire-conflict %d long-data %d preferred %d column-rule %d spans %d gutters %d lane %s"),
			*Edge.StableKey.Right(60),
			Edge.OutputAnchor.X,
			Edge.OutputAnchor.Y,
			Edge.InputAnchor.X,
			Edge.InputAnchor.Y,
			bBackward,
			bObstructed,
			bWireConflict,
			bLongData,
			bHasPreferredRoute,
			bColumnRule,
			Edge.ColumnSpans.Num(),
			Edge.GutterLanesY.Num(),
			*PreferredLane
		)
	);
}

void FRouteSearch::TraceLanes()
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace lanes: top %.0f bottom %.0f channel %.0f reserved %d"),
			TopCandidate,
			BottomCandidate,
			Channel,
			ReservedRoutes.Num()
		)
	);
}

void FRouteSearch::TraceReject(const FRouteCandidate& Candidate, const TCHAR* Reason)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace order %d: %s %s (budget %d left)"),
			Candidate.Terms.Order,
			Reason,
			*PointsText(Candidate.Points),
			Budget.RemainingComparisons
		)
	);
}

void FRouteSearch::TraceClear(const FRouteCandidate& Candidate, const double CandidateScore, const int32 AddedCrossings)
{
	if (!bTrace) { return; }
	Trace->Add(
		FString::Printf(
			TEXT("Trace order %d: clear, score %.0f, crossings +%d %s"),
			Candidate.Terms.Order,
			CandidateScore,
			AddedCrossings,
			*PointsText(Candidate.Points)
		)
	);
}
