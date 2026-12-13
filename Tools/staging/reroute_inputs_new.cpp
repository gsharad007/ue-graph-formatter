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
{
	return RouteSliceLanes != ERoutesAvoidOtherBranchPaths::Off;
}

bool FK2GraphFormatter::FFormatRun::HasPlannedAnchor(const UEdGraphPin& Pin) const
{
	return CandidateReadabilityPositions.Contains(Pin.GetOwningNodeUnchecked()) && PinRecords.Contains(&Pin);
}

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
		TArray<double>& Lanes = Component == OutputComponent ? RerouteEdge.OutputGutterLanesY : RerouteEdge.InputGutterLanesY;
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

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteReservation(
	const FString& StableKey, const FValidatedGeneratedRoute& ExistingRoute
)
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
