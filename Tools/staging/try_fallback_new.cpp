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
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositions = PreferredPositionsFromPlan(RefinedPlan, AcceptedPositions);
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
		Graph, Geometry, ValidatedGeneratedKnots, MoveTemp(NodeSizes), static_cast<double>(Settings.K2CommentPadding), GridSize,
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
	return FindPhysicalWireNodeRegression(
		OriginalPhysicalWireNodes,
		MeasurePhysicalWireNodeIntersections(Graph, Geometry, Positions, Settings.K2RoutingPlanningWorkBudget)
	);
}

bool FK2GraphFormatter::FFormatRun::IsFallbackAdmissible(const FConservativeFallbackResult& Fallback) const
{ return !Style.bRequireFixedPoint || Fallback.bReachedFixedPoint; }

bool FK2GraphFormatter::FFormatRun::NeedsFallbackPhysicalCheck(const FConservativeFallbackResult& Fallback) const
{
	const bool bChangesWires = Fallback.MovedNodeCount > 0 || RoutesWires();
	return bChangesWires && !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback);
}

void FK2GraphFormatter::FFormatRun::ApplyConservativeFallback(const FConservativeFallbackResult& Fallback)
{
	FPhysicalWireNodeMetrics FallbackPhysicalWireNodes = OriginalPhysicalWireNodes;
	FString FallbackPhysicalRegression;
	if (NeedsFallbackPhysicalCheck(Fallback))
	{
		FallbackPhysicalWireNodes =
			MeasurePhysicalWireNodeIntersections(Graph, Geometry, Fallback.Positions, Settings.K2RoutingPlanningWorkBudget);
		FallbackPhysicalRegression = FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, FallbackPhysicalWireNodes);
	}
	const bool bAcceptable = !Fallback.Readability.bWorkBudgetExhausted && IsFallbackAdmissible(Fallback)
						  && FallbackPhysicalRegression.IsEmpty();
	if (bAcceptable)
	{
		AdoptConservativeFallback(Fallback, MoveTemp(FallbackPhysicalWireNodes));
		return;
	}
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
	if (IsFallbackAdmissible(Fallback)) { return; }
	Result.Diagnostics.Append(Fallback.Diagnostics);
	Result.Diagnostics.Add(
		TEXT("The project style requires a one-click fixed point, so the unstable partial layout was not applied.")
	);
}

