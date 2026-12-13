enum class ERefinementStep : uint8
{
	Continue,
	Stop,
};

using FRebuildPreferredPositions =
	TFunctionRef<TOptional<TMap<UEdGraphNode*, FVector2D>>(const TMap<UEdGraphNode*, FVector2D>&)>;
using FFindAdditionalRegression = TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&)>;

class FConvergedFallbackBuilder
{
public:
	FConvergedFallbackBuilder(
		const FReadabilityEvaluationContext& InOriginalContext,
		TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
		const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
		FRebuildPreferredPositions InRebuildPreferredPositions,
		FFindAdditionalRegression InFindAdditionalRegression
	);
	FConvergedFallbackBuilder(const FConvergedFallbackBuilder&) = delete;
	FConvergedFallbackBuilder& operator=(const FConvergedFallbackBuilder&) = delete;

	[[nodiscard]]
	FConservativeFallbackResult Build();

private:
	[[nodiscard]]
	ERefinementStep RunRefinementPass(int32 Pass);
	[[nodiscard]]
	TOptional<TMap<UEdGraphNode*, FVector2D>> PreferredPositionsForPass(int32 Pass) const;
	[[nodiscard]]
	int32 CountPreferredMoves(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const;
	[[nodiscard]]
	FConservativeFallbackResult RunRefinement(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const;
	[[nodiscard]]
	TArray<FAdapterNodeRecord> RecordsAtAcceptedPositions(TConstArrayView<FAdapterNodeRecord> Nodes) const;
	[[nodiscard]]
	FString FindAuthoredBaselineRegression(
		const TMap<UEdGraphNode*, FVector2D>& Positions, ERerouteTradeoffs RerouteTradeoffs, EHorizontalSpacingGrowth SpacingGrowth
	) const;
	void RecordRefinement(int32 Pass, int32 PreferredMoveCount, const FConservativeFallbackResult& Refined);
	[[nodiscard]]
	ERefinementStep AcceptOrLockRefinement(FConservativeFallbackResult& Refined);
	[[nodiscard]]
	ERefinementStep LockUnsafeMoves(const FConservativeFallbackResult& Refined, const FString& CombinedRegression);
	void ReportUnprovenFixedPoint();
	void ReportStepCounts();
	void CountMovedNodes();
	[[nodiscard]]
	EHorizontalSpacingGrowth AcceptedSpacingGrowth() const;

	const FReadabilityEvaluationContext& OriginalContext;
	const TConstArrayView<FAdapterEdgeRecord> LayoutEdges;
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions;
	const FRebuildPreferredPositions RebuildPreferredPositions;
	const FFindAdditionalRegression FindAdditionalRegression;
	const int32 MaximumRefinementPasses;

	FConservativeFallbackResult Combined;
	TSet<const UEdGraphNode*> LockedNodes;
	bool bReachedFixedPoint = false;
	int32 RefinementPassCount = 0;
};

FConvergedFallbackBuilder::FConvergedFallbackBuilder(
	const FReadabilityEvaluationContext& InOriginalContext,
	const TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
	const FRebuildPreferredPositions InRebuildPreferredPositions,
	const FFindAdditionalRegression InFindAdditionalRegression
)
	: OriginalContext(InOriginalContext)
	, LayoutEdges(InLayoutEdges)
	, PreferredPositions(InPreferredPositions)
	, RebuildPreferredPositions(InRebuildPreferredPositions)
	, FindAdditionalRegression(InFindAdditionalRegression)
	, MaximumRefinementPasses(FMath::Clamp(InOriginalContext.AuthoredNodes.Num() * 4, 8, 128))
{}

FConservativeFallbackResult FConvergedFallbackBuilder::Build()
{
	Combined.Positions = OriginalContext.OriginalPositions;
	Combined.Readability = OriginalContext.OriginalReadability;
	for (int32 Pass = 0; Pass < MaximumRefinementPasses; ++Pass)
	{
		if (RunRefinementPass(Pass) == ERefinementStep::Stop) { break; }
	}
	ReportUnprovenFixedPoint();
	ReportStepCounts();
	Combined.bReachedFixedPoint = bReachedFixedPoint;
	CountMovedNodes();
	return MoveTemp(Combined);
}

ERefinementStep FConvergedFallbackBuilder::RunRefinementPass(const int32 Pass)
{
	++RefinementPassCount;
	const TOptional<TMap<UEdGraphNode*, FVector2D>> RefinedPreferredPositions = PreferredPositionsForPass(Pass);
	if (!RefinedPreferredPositions.IsSet())
	{
		Combined.Diagnostics.Add(TEXT("Could not rebuild the preferred layout while converging the conservative fallback."));
		return ERefinementStep::Stop;
	}
	const int32 PreferredMoveCount = CountPreferredMoves(*RefinedPreferredPositions);
	FConservativeFallbackResult Refined = RunRefinement(*RefinedPreferredPositions);
	RecordRefinement(Pass, PreferredMoveCount, Refined);
	if (Refined.Readability.bWorkBudgetExhausted)
	{
		Combined.Diagnostics.Add(
			TEXT("Could not prove the conservative layout is a fixed point because its refinement budget was exhausted.")
		);
		return ERefinementStep::Stop;
	}
	if (Refined.MovedNodeCount == 0)
	{
		bReachedFixedPoint = true;
		return ERefinementStep::Stop;
	}
	return AcceptOrLockRefinement(Refined);
}

TOptional<TMap<UEdGraphNode*, FVector2D>> FConvergedFallbackBuilder::PreferredPositionsForPass(const int32 Pass) const
{
	if (Pass == 0) { return PreferredPositions; }
	return RebuildPreferredPositions(Combined.Positions);
}

int32 FConvergedFallbackBuilder::CountPreferredMoves(const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions) const
{
	int32 PreferredMoveCount = 0;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* AcceptedPosition = Combined.Positions.Find(Node.Node);
		const FVector2D* PreferredPosition = RefinedPreferredPositions.Find(Node.Node);
		const bool bMoves = AcceptedPosition != nullptr && PreferredPosition != nullptr
						 && !AcceptedPosition->Equals(*PreferredPosition, ReadabilityEpsilon);
		PreferredMoveCount += bMoves ? 1 : 0;
	}
	return PreferredMoveCount;
}

FConservativeFallbackResult FConvergedFallbackBuilder::RunRefinement(
	const TMap<UEdGraphNode*, FVector2D>& RefinedPreferredPositions
) const
{
	const TArray<FAdapterNodeRecord> RefinementReadabilityNodes = RecordsAtAcceptedPositions(OriginalContext.ReadabilityNodes);
	const TArray<FAdapterNodeRecord> RefinementAuthoredNodes = RecordsAtAcceptedPositions(OriginalContext.AuthoredNodes);
	const FReadabilityEvaluationContext RefinementContext{
		RefinementReadabilityNodes,
		RefinementAuthoredNodes,
		OriginalContext.Edges,
		OriginalContext.PinRecords,
		Combined.Positions,
		Combined.Readability,
		OriginalContext.WorkBudget,
		OriginalContext.LayoutCellSize,
		OriginalContext.bPreserveHumanLayout,
	};
	return BuildConservativeFallback(
		RefinementContext,
		LayoutEdges,
		RefinedPreferredPositions,
		LockedNodes,
		[this](
			const TMap<UEdGraphNode*, FVector2D>& Positions,
			const ERerouteTradeoffs RerouteTradeoffs,
			const EHorizontalSpacingGrowth SpacingGrowth
		) { return FindAuthoredBaselineRegression(Positions, RerouteTradeoffs, SpacingGrowth); }
	);
}

TArray<FAdapterNodeRecord> FConvergedFallbackBuilder::RecordsAtAcceptedPositions(const TConstArrayView<FAdapterNodeRecord> Nodes
) const
{
	TArray<FAdapterNodeRecord> Records;
	Records.Reserve(Nodes.Num());
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		FAdapterNodeRecord& Copy = Records.Add_GetRef(Node);
		if (const FVector2D* Position = Combined.Positions.Find(Copy.Node)) { Copy.OriginalPosition = *Position; }
	}
	return Records;
}

FString FConvergedFallbackBuilder::FindAuthoredBaselineRegression(
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const ERerouteTradeoffs RerouteTradeoffs,
	const EHorizontalSpacingGrowth SpacingGrowth
) const
{
	const bool bCumulativeBroadGrowth =
		Combined.bUsedBroadHorizontalSpacingExpansion || SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	const FCandidateReadabilityEvaluation Evaluation = EvaluateReadabilityCandidate(
		OriginalContext,
		Positions,
		EWirePaths::Current,
		RerouteTradeoffs,
		bCumulativeBroadGrowth ? EHorizontalSpacingGrowth::Broad : EHorizontalSpacingGrowth::Limited
	);
	if (!Evaluation.Regression.IsEmpty()) { return Evaluation.Regression; }
	return FindAdditionalRegression(Positions);
}

void FConvergedFallbackBuilder::RecordRefinement(
	const int32 Pass, const int32 PreferredMoveCount, const FConservativeFallbackResult& Refined
)
{
	Combined.Diagnostics.Add(
		FString::Printf(
			TEXT("Conservative refinement %d proposed %d preferred move(s), evaluated %d step(s), and retained %d node move(s)."),
			Pass + 1,
			PreferredMoveCount,
			Refined.EvaluatedStepCount,
			Refined.MovedNodeCount
		)
	);
	Combined.EvaluatedStepCount += Refined.EvaluatedStepCount;
	Combined.AcceptedStepCount += Refined.AcceptedStepCount;
	Combined.RejectedStepCount += Refined.RejectedStepCount;
	Combined.bUsedBroadHorizontalSpacingExpansion |= Refined.bUsedBroadHorizontalSpacingExpansion;
	for (const FString& Diagnostic : Refined.Diagnostics)
	{
		Combined.Diagnostics.AddUnique(Diagnostic);
	}
}

ERefinementStep FConvergedFallbackBuilder::AcceptOrLockRefinement(FConservativeFallbackResult& Refined)
{
	FCandidateReadabilityEvaluation CombinedEvaluation = EvaluateReadabilityCandidate(
		OriginalContext, Refined.Positions, EWirePaths::Current, ERerouteTradeoffs::Allow, AcceptedSpacingGrowth()
	);
	const bool bBudgetExhausted = CombinedEvaluation.Metrics.bWorkBudgetExhausted;
	FString CombinedRegression = CombinedEvaluation.Regression;
	if (CombinedRegression.IsEmpty() && !bBudgetExhausted) { CombinedRegression = FindAdditionalRegression(Refined.Positions); }
	if (bBudgetExhausted)
	{
		Combined.Diagnostics.Add(TEXT(
			"Could not prove the conservative layout is a fixed point because the combined safety check "
			"exhausted its deterministic work budget."
		));
		return ERefinementStep::Stop;
	}
	if (!CombinedRegression.IsEmpty()) { return LockUnsafeMoves(Refined, CombinedRegression); }
	Combined.Positions = MoveTemp(Refined.Positions);
	Combined.Readability = MoveTemp(CombinedEvaluation.Metrics);
	return ERefinementStep::Continue;
}

ERefinementStep FConvergedFallbackBuilder::LockUnsafeMoves(
	const FConservativeFallbackResult& Refined, const FString& CombinedRegression
)
{
	TArray<const UEdGraphNode*> ChangedReroutes;
	TArray<const UEdGraphNode*> ChangedSemanticNodes;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* AcceptedPosition = Combined.Positions.Find(Node.Node);
		const FVector2D* RefinedPosition = Refined.Positions.Find(Node.Node);
		if (Node.Node == nullptr || AcceptedPosition == nullptr || RefinedPosition == nullptr
			|| AcceptedPosition->Equals(*RefinedPosition, ReadabilityEpsilon))
		{
			continue;
		}
		(Node.Node->IsA<UK2Node_Knot>() ? ChangedReroutes : ChangedSemanticNodes).Add(Node.Node);
	}
	const TArray<const UEdGraphNode*>& RejectedMoves = ChangedReroutes.IsEmpty() ? ChangedSemanticNodes : ChangedReroutes;
	const int32 PreviousLockedNodeCount = LockedNodes.Num();
	LockedNodes.Append(RejectedMoves);
	const int32 NewlyLockedNodeCount = LockedNodes.Num() - PreviousLockedNodeCount;
	if (NewlyLockedNodeCount <= 0)
	{
		Combined.Diagnostics.Add(
			FString::Printf(
				TEXT("Could not constrain an unsafe refinement because it contained no new movable nodes: %s."),
				*CombinedRegression
			)
		);
		return ERefinementStep::Stop;
	}
	Combined.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Rejected an unsafe refinement because %s; locked %d %s move(s) at their last accepted "
				"positions and continued toward a fixed point."
			),
			*CombinedRegression,
			NewlyLockedNodeCount,
			ChangedReroutes.IsEmpty() ? TEXT("semantic") : TEXT("reroute")
		)
	);
	return ERefinementStep::Continue;
}

void FConvergedFallbackBuilder::ReportUnprovenFixedPoint()
{
	if (bReachedFixedPoint || RefinementPassCount < MaximumRefinementPasses) { return; }
	Combined.Diagnostics.Add(
		TEXT("Could not prove the conservative layout is a fixed point within its deterministic refinement-pass limit.")
	);
}

void FConvergedFallbackBuilder::ReportStepCounts()
{
	if (Combined.EvaluatedStepCount <= 0) { return; }
	Combined.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Metric-gated fallback evaluated %d in-memory step candidate(s): accepted %d and skipped %d "
				"unsafe or non-improving candidate(s), then continued."
			),
			Combined.EvaluatedStepCount,
			Combined.AcceptedStepCount,
			Combined.RejectedStepCount
		)
	);
}

void FConvergedFallbackBuilder::CountMovedNodes()
{
	Combined.MovedNodeCount = 0;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* Position = Combined.Positions.Find(Node.Node);
		Combined.MovedNodeCount += Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1 : 0;
	}
}

EHorizontalSpacingGrowth FConvergedFallbackBuilder::AcceptedSpacingGrowth() const
{
	return Combined.bUsedBroadHorizontalSpacingExpansion ? EHorizontalSpacingGrowth::Broad : EHorizontalSpacingGrowth::Limited;
}

[[nodiscard]]
FConservativeFallbackResult BuildConvergedConservativeFallback(
	const FReadabilityEvaluationContext& OriginalContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	FRebuildPreferredPositions RebuildPreferredPositions,
	FFindAdditionalRegression FindAdditionalRegression
)
{
	return FConvergedFallbackBuilder(
			   OriginalContext, LayoutEdges, PreferredPositions, RebuildPreferredPositions, FindAdditionalRegression
	)
		.Build();
}
