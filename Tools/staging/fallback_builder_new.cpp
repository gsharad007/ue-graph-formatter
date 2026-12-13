enum class EFallbackMove : uint8
{
	Kept,
	Moved,
};

enum class EPositionChange : uint8
{
	Unchanged,
	Changed,
};

enum class EGridTracking : uint8
{
	Off,
	Track,
};

enum class EExecutionKnots : uint8
{
	StayAligned,
	Reset,
};

constexpr int32 MaxFallbackDiagnostics = 8;
constexpr int32 MaxListedRerouteRejections = 4;
constexpr int32 MaxImprovingRightSideRejectionDiagnostics = 4;
constexpr int32 MaxRerouteReconciliationPasses = 4;

[[nodiscard]]
EFallbackMove AnyMoved(const EFallbackMove First, const EFallbackMove Second)
{ return First == EFallbackMove::Moved || Second == EFallbackMove::Moved ? EFallbackMove::Moved : EFallbackMove::Kept; }

struct FGroupMoveText
{
	const TCHAR* CoherentMove = TEXT("");
	const TCHAR* MemberMove = TEXT("");
	const TCHAR* BroadMove = TEXT("");
};

constexpr FGroupMoveText RefinementText{
	TEXT("refinement"),
	TEXT("moving its preferred layout group"),
	TEXT("horizontal spacing refinement"),
};

constexpr FGroupMoveText RightSideShiftText{
	TEXT("right-side shift"),
	TEXT("shifting its right-side column group"),
	TEXT("right-side spacing shift"),
};

struct FGroupMove
{
	ERerouteTradeoffs Tradeoffs = ERerouteTradeoffs::Forbid;
	EReadabilityImprovement Improvement = EReadabilityImprovement::Optional;
	const FGroupMoveText* Text = &RefinementText;
	const UEdGraphNode* RightSideTarget = nullptr;
};

struct FLayeredPositions
{
	const TMap<UEdGraphNode*, FVector2D>* Overlay = nullptr;
	const TMap<UEdGraphNode*, FVector2D>& Base;

	[[nodiscard]]
	const FVector2D* Find(const UEdGraphNode* Node) const
	{
		if (Overlay != nullptr)
		{
			if (const FVector2D* Position = Overlay->Find(Node)) { return Position; }
		}
		return Base.Find(Node);
	}
};

struct FNodePairGap
{
	const FAdapterNodeRecord* Left = nullptr;
	const FAdapterNodeRecord* Right = nullptr;
	double RequiredRightX = 0.0;
};

[[nodiscard]]
bool IsPreferredExecutionEdge(const FAdapterEdgeRecord& Edge)
{ return Edge.bExecution && Edge.bPreferredAlignment && Edge.OutputPin != nullptr && Edge.InputPin != nullptr; }

[[nodiscard]]
bool HasAnyExecutionPin(const UEdGraphNode& Node)
{ return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin != nullptr && IsExecutionPin(*Pin); }); }

[[nodiscard]]
bool IsExecutionRoot(const UEdGraphNode& Node)
{
	bool bHasExecutionOutput = false;
	bool bHasLinkedExecutionInput = false;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
		bHasExecutionOutput |= Pin->Direction == EGPD_Output;
		bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
	}
	return bHasExecutionOutput && !bHasLinkedExecutionInput;
}

[[nodiscard]]
bool IsOneCellForwardStep(const FVector2D& Delta, const double CellSize)
{
	return Delta.X > ReadabilityEpsilon && Delta.X <= CellSize + ReadabilityEpsilon
		&& FMath::Abs(Delta.Y) <= ReadabilityEpsilon;
}

[[nodiscard]]
double ExecutionColumnRight(
	const TConstArrayView<FAdapterNodeRecord> AuthoredNodes,
	const FLayeredPositions& Positions,
	const FVector2D& SourcePosition,
	const double SourceWidth
)
{
	double ColumnRight = SourcePosition.X + SourceWidth;
	for (const FAdapterNodeRecord& ColumnNode : AuthoredNodes)
	{
		const FVector2D* ColumnPosition = Positions.Find(ColumnNode.Node);
		if (ColumnPosition != nullptr && FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition.X, ReadabilityEpsilon))
		{
			ColumnRight = FMath::Max(ColumnRight, ColumnPosition->X + ColumnNode.Size.X);
		}
	}
	return ColumnRight;
}

[[nodiscard]]
double RequiredExecutionTargetX(
	const FReadabilityEvaluationContext& Context,
	const FAdapterEdgeRecord& Edge,
	const FVector2D& SourcePosition,
	const double ColumnRight
)
{
	const double CellSize = Context.LayoutCellSize;
	double UnsnappedTargetX = ColumnRight + CellSize;
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (OutputPin != nullptr && InputPin != nullptr)
	{
		UnsnappedTargetX =
			FMath::Max(UnsnappedTargetX, SourcePosition.X + OutputPin->Offset.X + CellSize - InputPin->Offset.X);
	}
	return FMath::CeilToDouble(UnsnappedTargetX / CellSize) * CellSize;
}

using FFindGlobalRegression =
	TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&, ERerouteTradeoffs, EHorizontalSpacingGrowth)>;

class FConservativeFallbackBuilder
{
public:
	FConservativeFallbackBuilder(
		const FReadabilityEvaluationContext& InContext,
		TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
		const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
		const TSet<const UEdGraphNode*>& InLockedNodes,
		FFindGlobalRegression InFindGlobalRegression
	);
	FConservativeFallbackBuilder(const FConservativeFallbackBuilder&) = delete;
	FConservativeFallbackBuilder& operator=(const FConservativeFallbackBuilder&) = delete;

	[[nodiscard]]
	FConservativeFallbackResult Build();

private:
	void IndexGraph();
	void IndexEdge(const FAdapterEdgeRecord& Edge);

	[[nodiscard]]
	FString FindMetricGatedRegression(
		const FCandidateReadabilityEvaluation& Trial,
		ERerouteTradeoffs RerouteTradeoffs,
		EReadabilityImprovement Improvement,
		EHorizontalSpacingGrowth SpacingGrowth
	) const;
	[[nodiscard]]
	EHorizontalSpacingGrowth SpacingGrowthOf(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const;
	[[nodiscard]]
	EFallbackMove TryPosition(UEdGraphNode& Node, FVector2D Position, ERerouteTradeoffs RerouteTradeoffs);
	[[nodiscard]]
	EFallbackMove TryGroupPositions(
		TConstArrayView<UEdGraphNode*> Nodes,
		const TMap<UEdGraphNode*, FVector2D>& Positions,
		ERerouteTradeoffs RerouteTradeoffs,
		EReadabilityImprovement Improvement
	);
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> ApplyGroupPositions(
		TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions
	);
	[[nodiscard]]
	EFallbackMove CommitGroupMove(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions, const FGroupMove& Move);
	void RejectGroupMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMove& Move,
		const FCandidateReadabilityEvaluation& Trial,
		EHorizontalSpacingGrowth SpacingGrowth,
		const FString& Regression
	);
	void ReportImprovingRightSideRejection(
		const UEdGraphNode& Target,
		int32 MovedNodeCount,
		const FCandidateReadabilityEvaluation& Trial,
		EHorizontalSpacingGrowth SpacingGrowth,
		const FString& Regression
	);
	void AcceptGroupMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMove& Move,
		FCandidateReadabilityEvaluation Trial,
		EHorizontalSpacingGrowth SpacingGrowth
	);
	void ReportBroadMove(
		const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
		const FGroupMoveText& Text,
		const FCandidateReadabilityEvaluation& Trial
	);

	[[nodiscard]]
	EFallbackMove TryForwardExecutionShift(const UEdGraphNode& Source, UEdGraphNode& Target, double RequiredTargetX);
	[[nodiscard]]
	TOptional<TSet<const UEdGraphNode*>> CollectExecutionSuffix(const UEdGraphNode& Source, const UEdGraphNode& Target) const;
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> UnlockedPositionsOf(const TSet<const UEdGraphNode*>& Nodes) const;
	void PropagateExecutionGaps(const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EPositionChange PropagateExecutionGap(
		const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	void AttachPureProviders(TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EPositionChange AttachPureProvider(
		UEdGraphNode* Node, TMap<const UEdGraphNode*, double>& Translations, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	[[nodiscard]]
	TOptional<double> AgreedConsumerTranslation(
		const UEdGraphNode& Provider, const TMap<const UEdGraphNode*, double>& Translations
	) const;
	[[nodiscard]]
	TSet<const UEdGraphNode*> CollectAffectedKnots(const TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	void AlignAffectedKnots(const TSet<const UEdGraphNode*>& AffectedKnots, TMap<UEdGraphNode*, FVector2D>& Shifted) const;
	[[nodiscard]]
	EFallbackMove TrySuffixShift(
		UEdGraphNode& Target,
		TConstArrayView<UEdGraphNode*> ShiftedNodes,
		const TSet<const UEdGraphNode*>& AffectedKnots,
		TMap<UEdGraphNode*, FVector2D>& Shifted
	);
	void ResetKnotsToCurrent(
		const TSet<const UEdGraphNode*>& AffectedKnots, EExecutionKnots ExecutionKnots, TMap<UEdGraphNode*, FVector2D>& Shifted
	) const;
	[[nodiscard]]
	EFallbackMove AcceptSuffixShift(const UEdGraphNode& Target);
	void RecordSuffixRejection(
		const UEdGraphNode& Target, const FString& AllReroutesRejection, const FString& ExecutionReroutesRejection
	);

	[[nodiscard]]
	EFallbackMove TryRightSideColumnShift(UEdGraphNode& Target, const UEdGraphNode& Anchor, double RequiredTargetX);
	[[nodiscard]]
	TSet<const UEdGraphNode*> ConnectedComponentOf(const UEdGraphNode& Start) const;
	[[nodiscard]]
	bool AnchorBlocksRightSideShift(
		const UEdGraphNode& Anchor, const TSet<const UEdGraphNode*>& Component, double ThresholdColumnX
	) const;
	[[nodiscard]]
	TMap<UEdGraphNode*, FVector2D> ShiftColumnsRightOf(
		const TSet<const UEdGraphNode*>& Component, double ThresholdColumnX, double ColumnDeltaX
	);
	[[nodiscard]]
	double ColumnXOf(const UEdGraphNode& Node, double X) const;

	void AlignToGridAndExecutionGaps();
	[[nodiscard]]
	EFallbackMove AlignAuthoredPositionsToGrid();
	[[nodiscard]]
	EFallbackMove AlignAuthoredPositionToGrid(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	EFallbackMove WidenExecutionGaps(EGridTracking Tracking);
	[[nodiscard]]
	EFallbackMove WidenExecutionGap(const FAdapterEdgeRecord& Edge);
	[[nodiscard]]
	EFallbackMove ShiftTargetToGap(const UEdGraphNode& Source, UEdGraphNode& Target, FVector2D GapPosition);
	void MarkGridAlignedNodes();

	void BuildMonotonicPreferredPositions();
	void KeepPreferredPositionForward(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	bool HasFullPreferredExecutionGutter(const UEdGraphNode& Target, const FVector2D& TargetPosition) const;
	void AlignPreferredExecutionRows();
	[[nodiscard]]
	EPositionChange AlignPreferredExecutionRow(const FAdapterEdgeRecord& Edge);

	void BuildSemanticGroups();
	void CollectExecutionGroups();
	void AttachDataNodesToGroups();
	[[nodiscard]]
	EPositionChange AttachDataNodeToGroup(const FAdapterNodeRecord& Node);
	[[nodiscard]]
	TOptional<int32> AgreedNeighbourGroup(const UEdGraphNode& Node) const;
	void SortByNodeKey(TArray<UEdGraphNode*>& Nodes) const;
	[[nodiscard]]
	TArray<UEdGraphNode*> SortedNodeKeys(const TMap<UEdGraphNode*, FVector2D>& Positions) const;

	void MovePreferredGroups();
	[[nodiscard]]
	TMap<FString, TArray<UEdGraphNode*>> GroupByPreferredTranslation() const;
	void MoveGroupsToExecutionFixedPoints();
	void MoveGroupToExecutionFixedPoint(const TArray<UEdGraphNode*>& Group);
	[[nodiscard]]
	EPositionChange AlignGroupEdge(
		const FAdapterEdgeRecord& Edge,
		const TSet<const UEdGraphNode*>& GroupNodes,
		TMap<UEdGraphNode*, FVector2D>& FixedPointPositions
	) const;

	void ReconcileAuthoredReroutes();
	void WidenGapsUntilStable();
	[[nodiscard]]
	EFallbackMove SnapPositionsToGrid();
	[[nodiscard]]
	EFallbackMove WidenNodePairGaps();
	[[nodiscard]]
	EFallbackMove WidenNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second);
	[[nodiscard]]
	TOptional<FNodePairGap> FindNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second) const;
	[[nodiscard]]
	FString AlignAuthoredReroutes();
	void MoveAlignedKnotChains(
		const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots
	);
	void MoveAlignedKnotsOneByOne(
		const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots
	);
	[[nodiscard]]
	FString DescribeKeptRerouteColumns(
		const TMap<UEdGraphNode*, FVector2D>& Alignments, TConstArrayView<UEdGraphNode*> OrderedKnots
	) const;
	[[nodiscard]]
	bool HasMovedSince(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const;

	void ReportUnalignedNodes();
	void CountMovedNodes();
	void ReportUnenforcedGaps();
	void ReportUnenforcedGap(const FAdapterEdgeRecord& Edge);

	const FReadabilityEvaluationContext& Context;
	const TConstArrayView<FAdapterEdgeRecord> LayoutEdges;
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions;
	const TSet<const UEdGraphNode*>& LockedNodes;
	const FFindGlobalRegression FindGlobalRegression;
	const int32 MaximumFallbackPasses;

	FConservativeFallbackResult Result;
	FCandidateReadabilityEvaluation Current;
	TMap<const UEdGraphNode*, FString> LastRejectedMoves;
	TMap<const UEdGraphNode*, FString> LastForwardExecutionShiftRejections;
	FString LastRejectedCoherentMove;
	int32 ImprovingRightSideRejectionDiagnosticCount = 0;
	TMap<const UEdGraphNode*, const FAdapterNodeRecord*> NodesByObject;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionSuccessors;
	TSet<const UEdGraphNode*> GridAlignedNodes;
	TMap<UEdGraphNode*, FVector2D> MonotonicPreferredPositions;
	TArray<TArray<UEdGraphNode*>> PreferredSemanticGroups;
	TMap<const UEdGraphNode*, int32> SemanticGroupByNode;
};

FConservativeFallbackBuilder::FConservativeFallbackBuilder(
	const FReadabilityEvaluationContext& InContext,
	const TConstArrayView<FAdapterEdgeRecord> InLayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& InPreferredPositions,
	const TSet<const UEdGraphNode*>& InLockedNodes,
	const FFindGlobalRegression InFindGlobalRegression
)
	: Context(InContext)
	, LayoutEdges(InLayoutEdges)
	, PreferredPositions(InPreferredPositions)
	, LockedNodes(InLockedNodes)
	, FindGlobalRegression(InFindGlobalRegression)
	, MaximumFallbackPasses(FMath::Max(1, InContext.AuthoredNodes.Num() * 2))
{}

FConservativeFallbackResult FConservativeFallbackBuilder::Build()
{
	Result.Positions = Context.OriginalPositions;
	Current = EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current);
	Result.Readability = Current.Metrics;
	if (!Current.Regression.IsEmpty()) { return MoveTemp(Result); }
	IndexGraph();
	AlignToGridAndExecutionGaps();
	BuildMonotonicPreferredPositions();
	BuildSemanticGroups();
	MovePreferredGroups();
	MoveGroupsToExecutionFixedPoints();
	ReconcileAuthoredReroutes();
	ReportUnalignedNodes();
	CountMovedNodes();
	ReportUnenforcedGaps();
	return MoveTemp(Result);
}

void FConservativeFallbackBuilder::IndexGraph()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		NodesByObject.Add(Node.Node, &Node);
	}
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		IndexEdge(Edge);
	}
}

void FConservativeFallbackBuilder::IndexEdge(const FAdapterEdgeRecord& Edge)
{
	const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	if (Source == nullptr || Target == nullptr || !NodesByObject.Contains(Source) || !NodesByObject.Contains(Target)) { return; }
	ConnectedNodes.FindOrAdd(Source).AddUnique(Target);
	ConnectedNodes.FindOrAdd(Target).AddUnique(Source);
	if (!Edge.bExecution) { return; }
	ExecutionConnectedNodes.FindOrAdd(Source).AddUnique(Target);
	ExecutionConnectedNodes.FindOrAdd(Target).AddUnique(Source);
	ExecutionSuccessors.FindOrAdd(Source).AddUnique(Target);
}

FString FConservativeFallbackBuilder::FindMetricGatedRegression(
	const FCandidateReadabilityEvaluation& Trial,
	const ERerouteTradeoffs RerouteTradeoffs,
	const EReadabilityImprovement Improvement,
	const EHorizontalSpacingGrowth SpacingGrowth
) const
{
	if (!Trial.Regression.IsEmpty()) { return Trial.Regression; }
	if (FString StepRegression = FindMonotonicStepRegression(Current.Metrics, Trial.Metrics, Context.LayoutCellSize);
		!StepRegression.IsEmpty())
	{
		return StepRegression;
	}
	const bool bBroadGrowth = SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	const bool bImprovementNeeded = Improvement == EReadabilityImprovement::Required || bBroadGrowth;
	if (bImprovementNeeded && !HasMaterialReadabilityImprovement(Current.Metrics, Trial.Metrics, Context.LayoutCellSize))
	{
		return bBroadGrowth
				 ? FString(TEXT("the broad horizontal spacing expansion would not itself materially improve readability"))
				 : FString(TEXT("it would not materially improve readability"));
	}
	const bool bCumulativeBroadGrowth = Result.bUsedBroadHorizontalSpacingExpansion || bBroadGrowth;
	return FindGlobalRegression(
		Result.Positions,
		RerouteTradeoffs,
		bCumulativeBroadGrowth ? EHorizontalSpacingGrowth::Broad : EHorizontalSpacingGrowth::Limited
	);
}

EHorizontalSpacingGrowth FConservativeFallbackBuilder::SpacingGrowthOf(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions
) const
{
	if (PreviousPositions.Num() <= 1) { return EHorizontalSpacingGrowth::Limited; }
	TOptional<double> AgreedHorizontalDelta;
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		const FVector2D Delta = Result.Positions.FindChecked(Previous.Key) - Previous.Value;
		const bool bDisagrees = AgreedHorizontalDelta.IsSet()
							 && !FMath::IsNearlyEqual(AgreedHorizontalDelta.GetValue(), Delta.X, ReadabilityEpsilon);
		if (!IsOneCellForwardStep(Delta, Context.LayoutCellSize) || bDisagrees) { return EHorizontalSpacingGrowth::Limited; }
		AgreedHorizontalDelta = Delta.X;
	}
	return EHorizontalSpacingGrowth::Broad;
}

EFallbackMove FConservativeFallbackBuilder::TryPosition(
	UEdGraphNode& Node, const FVector2D Position, const ERerouteTradeoffs RerouteTradeoffs
)
{
	if (LockedNodes.Contains(&Node)) { return EFallbackMove::Kept; }
	FVector2D* Existing = Result.Positions.Find(&Node);
	if (Existing == nullptr || Existing->Equals(Position, ReadabilityEpsilon)) { return EFallbackMove::Kept; }
	const FVector2D Previous = *Existing;
	*Existing = Position;
	FCandidateReadabilityEvaluation Trial =
		EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current, RerouteTradeoffs);
	++Result.EvaluatedStepCount;
	const FString Regression = FindMetricGatedRegression(
		Trial, RerouteTradeoffs, EReadabilityImprovement::Optional, EHorizontalSpacingGrowth::Limited
	);
	if (!Regression.IsEmpty())
	{
		++Result.RejectedStepCount;
		LastRejectedMoves.Add(
			&Node,
			FString::Printf(
				TEXT("moving '%s' to (%.0f, %.0f) was skipped because %s"), *Node.GetName(), Position.X, Position.Y, *Regression
			)
		);
		*Existing = Previous;
		return EFallbackMove::Kept;
	}
	++Result.AcceptedStepCount;
	LastRejectedMoves.Remove(&Node);
	Current = MoveTemp(Trial);
	Result.Readability = Current.Metrics;
	return EFallbackMove::Moved;
}

EFallbackMove FConservativeFallbackBuilder::TryGroupPositions(
	const TConstArrayView<UEdGraphNode*> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const ERerouteTradeoffs RerouteTradeoffs,
	const EReadabilityImprovement Improvement
)
{
	const TMap<UEdGraphNode*, FVector2D> PreviousPositions = ApplyGroupPositions(Nodes, Positions);
	if (PreviousPositions.IsEmpty()) { return EFallbackMove::Kept; }
	return CommitGroupMove(PreviousPositions, FGroupMove{ RerouteTradeoffs, Improvement, &RefinementText, nullptr });
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::ApplyGroupPositions(
	const TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	TMap<UEdGraphNode*, FVector2D> PreviousPositions;
	for (UEdGraphNode* Node : Nodes)
	{
		if (LockedNodes.Contains(Node)) { continue; }
		const FVector2D* DesiredPosition = Positions.Find(Node);
		FVector2D* ExistingPosition = Result.Positions.Find(Node);
		if (Node == nullptr || DesiredPosition == nullptr || ExistingPosition == nullptr
			|| ExistingPosition->Equals(*DesiredPosition, ReadabilityEpsilon))
		{
			continue;
		}
		PreviousPositions.Add(Node, *ExistingPosition);
		*ExistingPosition = *DesiredPosition;
	}
	return PreviousPositions;
}

EFallbackMove FConservativeFallbackBuilder::CommitGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions, const FGroupMove& Move
)
{
	const EHorizontalSpacingGrowth SpacingGrowth = SpacingGrowthOf(PreviousPositions);
	FCandidateReadabilityEvaluation Trial =
		EvaluateReadabilityCandidate(Context, Result.Positions, EWirePaths::Current, Move.Tradeoffs, SpacingGrowth);
	++Result.EvaluatedStepCount;
	const FString Regression = FindMetricGatedRegression(Trial, Move.Tradeoffs, Move.Improvement, SpacingGrowth);
	if (!Regression.IsEmpty())
	{
		RejectGroupMove(PreviousPositions, Move, Trial, SpacingGrowth, Regression);
		return EFallbackMove::Kept;
	}
	AcceptGroupMove(PreviousPositions, Move, MoveTemp(Trial), SpacingGrowth);
	return EFallbackMove::Moved;
}

void FConservativeFallbackBuilder::RejectGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMove& Move,
	const FCandidateReadabilityEvaluation& Trial,
	const EHorizontalSpacingGrowth SpacingGrowth,
	const FString& Regression
)
{
	++Result.RejectedStepCount;
	if (Move.RightSideTarget != nullptr)
	{
		ReportImprovingRightSideRejection(*Move.RightSideTarget, PreviousPositions.Num(), Trial, SpacingGrowth, Regression);
	}
	LastRejectedCoherentMove = FString::Printf(
		TEXT("a coherent %d-node %s was skipped because %s"), PreviousPositions.Num(), Move.Text->CoherentMove, *Regression
	);
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		Result.Positions.FindChecked(Previous.Key) = Previous.Value;
		LastRejectedMoves.Add(
			Previous.Key, FString::Printf(TEXT("%s was skipped because %s"), Move.Text->MemberMove, *Regression)
		);
	}
}

void FConservativeFallbackBuilder::ReportImprovingRightSideRejection(
	const UEdGraphNode& Target,
	const int32 MovedNodeCount,
	const FCandidateReadabilityEvaluation& Trial,
	const EHorizontalSpacingGrowth SpacingGrowth,
	const FString& Regression
)
{
	const int32 CurrentGaps = Current.Metrics.InsufficientHorizontalNodeGaps.Num();
	const int32 TrialGaps = Trial.Metrics.InsufficientHorizontalNodeGaps.Num();
	const bool bReportLimitReached = ImprovingRightSideRejectionDiagnosticCount >= MaxImprovingRightSideRejectionDiagnostics;
	if (bReportLimitReached || TrialGaps >= CurrentGaps) { return; }
	++ImprovingRightSideRejectionDiagnosticCount;
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Rejected an improving %d-node right-side spacing shift for '%s' "
				"(horizontal-gaps=%d->%d, broad=%s) because %s."
			),
			MovedNodeCount,
			*Target.GetName(),
			CurrentGaps,
			TrialGaps,
			SpacingGrowth == EHorizontalSpacingGrowth::Broad ? TEXT("yes") : TEXT("no"),
			*Regression
		)
	);
}

void FConservativeFallbackBuilder::AcceptGroupMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMove& Move,
	FCandidateReadabilityEvaluation Trial,
	const EHorizontalSpacingGrowth SpacingGrowth
)
{
	++Result.AcceptedStepCount;
	const bool bBroadGrowth = SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	Result.bUsedBroadHorizontalSpacingExpansion |= bBroadGrowth;
	if (bBroadGrowth) { ReportBroadMove(PreviousPositions, *Move.Text, Trial); }
	LastRejectedCoherentMove.Reset();
	for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
	{
		LastRejectedMoves.Remove(Previous.Key);
	}
	Current = MoveTemp(Trial);
	Result.Readability = Current.Metrics;
}

void FConservativeFallbackBuilder::ReportBroadMove(
	const TMap<UEdGraphNode*, FVector2D>& PreviousPositions,
	const FGroupMoveText& Text,
	const FCandidateReadabilityEvaluation& Trial
)
{
	const TPair<UEdGraphNode*, FVector2D>& FirstMovedNode = *PreviousPositions.CreateConstIterator();
	const double HorizontalDelta = Result.Positions.FindChecked(FirstMovedNode.Key).X - FirstMovedNode.Value.X;
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT(
				"Accepted a %d-node broad %s by %.0f units: horizontal-gaps=%d->%d, "
				"execution-gaps=%d->%d, wire-under-node=%d->%d."
			),
			PreviousPositions.Num(),
			Text.BroadMove,
			HorizontalDelta,
			Current.Metrics.InsufficientHorizontalNodeGaps.Num(),
			Trial.Metrics.InsufficientHorizontalNodeGaps.Num(),
			Current.Metrics.InsufficientPreferredExecutionGaps.Num(),
			Trial.Metrics.InsufficientPreferredExecutionGaps.Num(),
			Current.Metrics.WiresThroughNodes.Num(),
			Trial.Metrics.WiresThroughNodes.Num()
		)
	);
}

EFallbackMove FConservativeFallbackBuilder::TryForwardExecutionShift(
	const UEdGraphNode& Source, UEdGraphNode& Target, const double RequiredTargetX
)
{
	if (LockedNodes.Contains(&Target)) { return EFallbackMove::Kept; }
	const FVector2D* TargetPosition = Result.Positions.Find(&Target);
	if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return EFallbackMove::Kept; }
	const TOptional<TSet<const UEdGraphNode*>> Suffix = CollectExecutionSuffix(Source, Target);
	if (!Suffix.IsSet()) { return EFallbackMove::Kept; }
	TMap<UEdGraphNode*, FVector2D> Shifted = UnlockedPositionsOf(*Suffix);
	FVector2D* ShiftedTargetPosition = Shifted.Find(&Target);
	if (ShiftedTargetPosition == nullptr) { return EFallbackMove::Kept; }
	ShiftedTargetPosition->X = RequiredTargetX;
	PropagateExecutionGaps(*Suffix, Shifted);
	AttachPureProviders(Shifted);
	const TSet<const UEdGraphNode*> AffectedKnots = CollectAffectedKnots(Shifted);
	AlignAffectedKnots(AffectedKnots, Shifted);
	const TArray<UEdGraphNode*> ShiftedNodes = SortedNodeKeys(Shifted);
	return TrySuffixShift(Target, ShiftedNodes, AffectedKnots, Shifted);
}

TOptional<TSet<const UEdGraphNode*>> FConservativeFallbackBuilder::CollectExecutionSuffix(
	const UEdGraphNode& Source, const UEdGraphNode& Target
) const
{
	TSet<const UEdGraphNode*> Suffix;
	TArray<const UEdGraphNode*> Pending{ &Target };
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const UEdGraphNode* Node = Pending[PendingIndex];
		if (Node == nullptr || Suffix.Contains(Node)) { continue; }
		if (Node == &Source) { return {}; }
		Suffix.Add(Node);
		if (const TArray<const UEdGraphNode*>* Successors = ExecutionSuccessors.Find(Node)) { Pending.Append(*Successors); }
	}
	return Suffix;
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::UnlockedPositionsOf(const TSet<const UEdGraphNode*>& Nodes) const
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	for (const UEdGraphNode* Node : Nodes)
	{
		if (LockedNodes.Contains(Node)) { continue; }
		if (const FVector2D* Position = Result.Positions.Find(Node))
		{
			Positions.Add(const_cast<UEdGraphNode*>(Node), *Position);
		}
	}
	return Positions;
}

void FConservativeFallbackBuilder::PropagateExecutionGaps(
	const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	const int32 MaximumPropagationPasses = FMath::Max(1, Suffix.Num() * 2);
	for (int32 Pass = 0; Pass < MaximumPropagationPasses; ++Pass)
	{
		bool bChangedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bChangedInPass |= PropagateExecutionGap(Edge, Suffix, Shifted) == EPositionChange::Changed;
		}
		if (!bChangedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::PropagateExecutionGap(
	const FAdapterEdgeRecord& Edge, const TSet<const UEdGraphNode*>& Suffix, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	if (!IsPreferredExecutionEdge(Edge)) { return EPositionChange::Unchanged; }
	const UEdGraphNode* EdgeSource = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* EdgeTarget = Edge.InputPin->GetOwningNodeUnchecked();
	if (EdgeSource == nullptr || EdgeTarget == nullptr || EdgeSource->IsA<UK2Node_Knot>() || EdgeTarget->IsA<UK2Node_Knot>()
		|| !Suffix.Contains(EdgeTarget))
	{
		return EPositionChange::Unchanged;
	}
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(EdgeSource);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(EdgeTarget);
	const FVector2D* OriginalSourcePosition = Context.OriginalPositions.Find(EdgeSource);
	const FVector2D* OriginalTargetPosition = Context.OriginalPositions.Find(EdgeTarget);
	const FLayeredPositions Positions{ &Shifted, Result.Positions };
	const FVector2D* SourcePosition = Positions.Find(EdgeSource);
	FVector2D* CandidateTargetPosition = Shifted.Find(EdgeTarget);
	if (SourceRecord == nullptr || TargetRecord == nullptr || OriginalSourcePosition == nullptr
		|| OriginalTargetPosition == nullptr || SourcePosition == nullptr || CandidateTargetPosition == nullptr
		|| OriginalTargetPosition->X <= OriginalSourcePosition->X)
	{
		return EPositionChange::Unchanged;
	}
	const double ColumnRight =
		ExecutionColumnRight(Context.AuthoredNodes, Positions, *SourcePosition, (*SourceRecord)->Size.X);
	const double PropagatedTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	if (CandidateTargetPosition->X + ReadabilityEpsilon >= PropagatedTargetX) { return EPositionChange::Unchanged; }
	CandidateTargetPosition->X = PropagatedTargetX;
	return EPositionChange::Changed;
}

void FConservativeFallbackBuilder::AttachPureProviders(TMap<UEdGraphNode*, FVector2D>& Shifted) const
{
	TMap<const UEdGraphNode*, double> Translations;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		if (const FVector2D* CurrentPosition = Result.Positions.Find(ShiftedPosition.Key))
		{
			Translations.Add(ShiftedPosition.Key, ShiftedPosition.Value.X - CurrentPosition->X);
		}
	}
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAttachedInPass = false;
		for (const FAdapterNodeRecord& NodeRecord : Context.AuthoredNodes)
		{
			bAttachedInPass |= AttachPureProvider(NodeRecord.Node, Translations, Shifted) == EPositionChange::Changed;
		}
		if (!bAttachedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AttachPureProvider(
	UEdGraphNode* Node, TMap<const UEdGraphNode*, double>& Translations, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Translations.Contains(Node) || HasAnyExecutionPin(*Node))
	{
		return EPositionChange::Unchanged;
	}
	const TOptional<double> Translation = AgreedConsumerTranslation(*Node, Translations);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node);
	if (!Translation.IsSet() || CurrentPosition == nullptr) { return EPositionChange::Unchanged; }
	FVector2D ProviderPosition = *CurrentPosition;
	ProviderPosition.X = FMath::GridSnap(ProviderPosition.X + Translation.GetValue(), Context.LayoutCellSize);
	const double SnappedTranslation = ProviderPosition.X - CurrentPosition->X;
	if (FMath::IsNearlyZero(SnappedTranslation, ReadabilityEpsilon)) { return EPositionChange::Unchanged; }
	Shifted.Add(Node, ProviderPosition);
	Translations.Add(Node, SnappedTranslation);
	return EPositionChange::Changed;
}

TOptional<double> FConservativeFallbackBuilder::AgreedConsumerTranslation(
	const UEdGraphNode& Provider, const TMap<const UEdGraphNode*, double>& Translations
) const
{
	TOptional<double> AgreedTranslation;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const UEdGraphNode* EdgeProvider = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		if (Edge.bExecution || EdgeProvider != &Provider || Edge.InputPin == nullptr) { continue; }
		const double* ConsumerTranslation = Translations.Find(Edge.InputPin->GetOwningNodeUnchecked());
		if (ConsumerTranslation == nullptr) { return {}; }
		if (!AgreedTranslation.IsSet()) { AgreedTranslation = *ConsumerTranslation; }
		else if (!FMath::IsNearlyEqual(AgreedTranslation.GetValue(), *ConsumerTranslation, ReadabilityEpsilon)) { return {}; }
	}
	if (!AgreedTranslation.IsSet() || FMath::IsNearlyZero(AgreedTranslation.GetValue(), ReadabilityEpsilon)) { return {}; }
	return AgreedTranslation;
}

TSet<const UEdGraphNode*> FConservativeFallbackBuilder::CollectAffectedKnots(const TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	TSet<const UEdGraphNode*> AffectedKnots;
	TArray<const UEdGraphNode*> Pending;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		Pending.Add(ShiftedPosition.Key);
	}
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Pending[PendingIndex]);
		if (Neighbours == nullptr) { continue; }
		for (const UEdGraphNode* Neighbour : *Neighbours)
		{
			if (Neighbour == nullptr || !Neighbour->IsA<UK2Node_Knot>() || AffectedKnots.Contains(Neighbour)) { continue; }
			AffectedKnots.Add(Neighbour);
			Pending.Add(Neighbour);
		}
	}
	return AffectedKnots;
}

void FConservativeFallbackBuilder::AlignAffectedKnots(
	const TSet<const UEdGraphNode*>& AffectedKnots, TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	TMap<UEdGraphNode*, FVector2D> CandidatePositions = Result.Positions;
	for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : Shifted)
	{
		CandidatePositions.FindOrAdd(ShiftedPosition.Key) = ShiftedPosition.Value;
	}
	const TMap<UEdGraphNode*, FVector2D> RerouteAlignments = BuildAuthoredRerouteColumnAlignments(
		Context.AuthoredNodes, LayoutEdges, Context.PinRecords, CandidatePositions
	);
	for (const UEdGraphNode* Knot : AffectedKnots)
	{
		if (const FVector2D* Alignment = RerouteAlignments.Find(Knot))
		{
			Shifted.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *Alignment;
		}
	}
}

EFallbackMove FConservativeFallbackBuilder::TrySuffixShift(
	UEdGraphNode& Target,
	const TConstArrayView<UEdGraphNode*> ShiftedNodes,
	const TSet<const UEdGraphNode*>& AffectedKnots,
	TMap<UEdGraphNode*, FVector2D>& Shifted
)
{
	if (TryGroupPositions(ShiftedNodes, Shifted, ERerouteTradeoffs::Allow, EReadabilityImprovement::Optional)
		== EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	const FString AllReroutesRejection = LastRejectedMoves.FindRef(&Target);
	ResetKnotsToCurrent(AffectedKnots, EExecutionKnots::StayAligned, Shifted);
	if (TryGroupPositions(ShiftedNodes, Shifted, ERerouteTradeoffs::Forbid, EReadabilityImprovement::Optional)
		== EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	const FString ExecutionReroutesRejection = LastRejectedMoves.FindRef(&Target);
	ResetKnotsToCurrent(AffectedKnots, EExecutionKnots::Reset, Shifted);
	if (TryGroupPositions(ShiftedNodes, Shifted, ERerouteTradeoffs::Forbid, EReadabilityImprovement::Optional)
		== EFallbackMove::Moved)
	{
		return AcceptSuffixShift(Target);
	}
	RecordSuffixRejection(Target, AllReroutesRejection, ExecutionReroutesRejection);
	return EFallbackMove::Kept;
}

void FConservativeFallbackBuilder::ResetKnotsToCurrent(
	const TSet<const UEdGraphNode*>& AffectedKnots,
	const EExecutionKnots ExecutionKnots,
	TMap<UEdGraphNode*, FVector2D>& Shifted
) const
{
	for (const UEdGraphNode* Knot : AffectedKnots)
	{
		const UK2Node_Knot* TypedKnot = Cast<UK2Node_Knot>(Knot);
		const bool bExecutionKnot =
			TypedKnot != nullptr && TypedKnot->GetInputPin() != nullptr && IsExecutionPin(*TypedKnot->GetInputPin());
		if (bExecutionKnot && ExecutionKnots == EExecutionKnots::StayAligned) { continue; }
		if (const FVector2D* CurrentPosition = Result.Positions.Find(Knot))
		{
			Shifted.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *CurrentPosition;
		}
	}
}

EFallbackMove FConservativeFallbackBuilder::AcceptSuffixShift(const UEdGraphNode& Target)
{
	LastForwardExecutionShiftRejections.Remove(&Target);
	return EFallbackMove::Moved;
}

void FConservativeFallbackBuilder::RecordSuffixRejection(
	const UEdGraphNode& Target, const FString& AllReroutesRejection, const FString& ExecutionReroutesRejection
)
{
	const FString SemanticOnlyRejection = LastRejectedMoves.FindRef(&Target);
	LastForwardExecutionShiftRejections.Add(
		&Target,
		SemanticOnlyRejection.IsEmpty()
			? TEXT("solving the complete downstream execution suffix was not readability-safe")
			: FString::Printf(
				  TEXT(
					  "solving the complete downstream execution suffix was rejected with all reroutes (%s), "
					  "execution reroutes only (%s), and authored reroutes (%s)"
				  ),
				  AllReroutesRejection.IsEmpty() ? TEXT("unknown") : *AllReroutesRejection,
				  ExecutionReroutesRejection.IsEmpty() ? TEXT("unknown") : *ExecutionReroutesRejection,
				  *SemanticOnlyRejection
			  )
	);
}

EFallbackMove FConservativeFallbackBuilder::TryRightSideColumnShift(
	UEdGraphNode& Target, const UEdGraphNode& Anchor, const double RequiredTargetX
)
{
	if (LockedNodes.Contains(&Target)) { return EFallbackMove::Kept; }
	const FVector2D* TargetPosition = Result.Positions.Find(&Target);
	if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return EFallbackMove::Kept; }
	const double ThresholdColumnX = FMath::GridSnap(TargetPosition->X, Context.LayoutCellSize);
	const TSet<const UEdGraphNode*> Component = ConnectedComponentOf(Target);
	if (AnchorBlocksRightSideShift(Anchor, Component, ThresholdColumnX)) { return EFallbackMove::Kept; }
	const TMap<UEdGraphNode*, FVector2D> PreviousPositions =
		ShiftColumnsRightOf(Component, ThresholdColumnX, RequiredTargetX - ThresholdColumnX);
	if (PreviousPositions.IsEmpty()) { return EFallbackMove::Kept; }
	return CommitGroupMove(
		PreviousPositions,
		FGroupMove{ ERerouteTradeoffs::Forbid, EReadabilityImprovement::Optional, &RightSideShiftText, &Target }
	);
}

TSet<const UEdGraphNode*> FConservativeFallbackBuilder::ConnectedComponentOf(const UEdGraphNode& Start) const
{
	TSet<const UEdGraphNode*> Component;
	TArray<const UEdGraphNode*> Pending{ &Start };
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const UEdGraphNode* Node = Pending[PendingIndex];
		if (Node == nullptr || Component.Contains(Node)) { continue; }
		Component.Add(Node);
		if (const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Node)) { Pending.Append(*Neighbours); }
	}
	return Component;
}

bool FConservativeFallbackBuilder::AnchorBlocksRightSideShift(
	const UEdGraphNode& Anchor, const TSet<const UEdGraphNode*>& Component, const double ThresholdColumnX
) const
{
	const FVector2D* AnchorPosition = Result.Positions.Find(&Anchor);
	return AnchorPosition != nullptr && Component.Contains(&Anchor) && !LockedNodes.Contains(&Anchor)
		&& ColumnXOf(Anchor, AnchorPosition->X) + ReadabilityEpsilon >= ThresholdColumnX;
}

TMap<UEdGraphNode*, FVector2D> FConservativeFallbackBuilder::ShiftColumnsRightOf(
	const TSet<const UEdGraphNode*>& Component, const double ThresholdColumnX, const double ColumnDeltaX
)
{
	TMap<UEdGraphNode*, FVector2D> PreviousPositions;
	for (const UEdGraphNode* ComponentNode : Component)
	{
		if (LockedNodes.Contains(ComponentNode)) { continue; }
		UEdGraphNode* Node = const_cast<UEdGraphNode*>(ComponentNode);
		FVector2D* Position = Result.Positions.Find(Node);
		if (Position == nullptr) { continue; }
		const double NodeColumnX = ColumnXOf(*Node, Position->X);
		if (NodeColumnX + ReadabilityEpsilon < ThresholdColumnX) { continue; }
		PreviousPositions.Add(Node, *Position);
		Position->X = NodeColumnX + ColumnDeltaX;
	}
	return PreviousPositions;
}

double FConservativeFallbackBuilder::ColumnXOf(const UEdGraphNode& Node, const double X) const
{ return Node.IsA<UK2Node_Knot>() ? X : FMath::GridSnap(X, Context.LayoutCellSize); }

void FConservativeFallbackBuilder::AlignToGridAndExecutionGaps()
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		const EFallbackMove GridMove = AlignAuthoredPositionsToGrid();
		const EFallbackMove GapMove = WidenExecutionGaps(EGridTracking::Track);
		if (AnyMoved(GridMove, GapMove) == EFallbackMove::Kept) { break; }
	}
}

EFallbackMove FConservativeFallbackBuilder::AlignAuthoredPositionsToGrid()
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		Any = AnyMoved(Any, AlignAuthoredPositionToGrid(Node));
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::AlignAuthoredPositionToGrid(const FAdapterNodeRecord& Node)
{
	if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || GridAlignedNodes.Contains(Node.Node))
	{
		return EFallbackMove::Kept;
	}
	const FVector2D GridPosition(
		FMath::GridSnap(Node.OriginalPosition.X, Context.LayoutCellSize), Node.OriginalPosition.Y
	);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
	if (CurrentPosition != nullptr && CurrentPosition->Equals(GridPosition, ReadabilityEpsilon))
	{
		GridAlignedNodes.Add(Node.Node);
		return EFallbackMove::Kept;
	}
	if (TryPosition(*Node.Node, GridPosition, ERerouteTradeoffs::Forbid) == EFallbackMove::Kept) { return EFallbackMove::Kept; }
	GridAlignedNodes.Add(Node.Node);
	return EFallbackMove::Moved;
}

EFallbackMove FConservativeFallbackBuilder::WidenExecutionGaps(const EGridTracking Tracking)
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const EFallbackMove EdgeMove = WidenExecutionGap(Edge);
		if (EdgeMove == EFallbackMove::Moved && Tracking == EGridTracking::Track) { MarkGridAlignedNodes(); }
		Any = AnyMoved(Any, EdgeMove);
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenExecutionGap(const FAdapterEdgeRecord& Edge)
{
	if (!IsPreferredExecutionEdge(Edge)) { return EFallbackMove::Kept; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	if (Source == nullptr || Target == nullptr || Source->IsA<UK2Node_Knot>() || Target->IsA<UK2Node_Knot>())
	{
		return EFallbackMove::Kept;
	}
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
	const FVector2D* SourcePosition = Result.Positions.Find(Source);
	const FVector2D* TargetPosition = Result.Positions.Find(Target);
	if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
		|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
	{
		return EFallbackMove::Kept;
	}
	const double ColumnRight = ExecutionColumnRight(
		Context.AuthoredNodes, FLayeredPositions{ nullptr, Result.Positions }, *SourcePosition, (*SourceRecord)->Size.X
	);
	const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (OutputPin != nullptr && InputPin != nullptr)
	{
		const double StraightExecutionY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
		const FVector2D StraightPosition(FMath::Max(TargetPosition->X, RequiredTargetX), StraightExecutionY);
		if (TryPosition(*Target, StraightPosition, ERerouteTradeoffs::Forbid) == EFallbackMove::Moved)
		{
			return EFallbackMove::Moved;
		}
	}
	if (TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return EFallbackMove::Kept; }
	return ShiftTargetToGap(*Source, *Target, FVector2D(RequiredTargetX, TargetPosition->Y));
}

EFallbackMove FConservativeFallbackBuilder::ShiftTargetToGap(
	const UEdGraphNode& Source, UEdGraphNode& Target, const FVector2D GapPosition
)
{
	if (TryPosition(Target, GapPosition, ERerouteTradeoffs::Forbid) == EFallbackMove::Moved) { return EFallbackMove::Moved; }
	if (TryForwardExecutionShift(Source, Target, GapPosition.X) == EFallbackMove::Moved) { return EFallbackMove::Moved; }
	return TryRightSideColumnShift(Target, Source, GapPosition.X);
}

void FConservativeFallbackBuilder::MarkGridAlignedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		if (Node.Node != nullptr && !Node.Node->IsA<UK2Node_Knot>() && Position != nullptr
			&& FMath::IsNearlyZero(FMath::Fmod(Position->X, Context.LayoutCellSize), ReadabilityEpsilon))
		{
			GridAlignedNodes.Add(Node.Node);
		}
	}
}

void FConservativeFallbackBuilder::BuildMonotonicPreferredPositions()
{
	MonotonicPreferredPositions = PreferredPositions;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		KeepPreferredPositionForward(Node);
	}
	AlignPreferredExecutionRows();
}

void FConservativeFallbackBuilder::KeepPreferredPositionForward(const FAdapterNodeRecord& Node)
{
	FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
	const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
	if (Node.Node == nullptr || PreferredPosition == nullptr || CurrentPosition == nullptr) { return; }
	if (LockedNodes.Contains(Node.Node))
	{
		*PreferredPosition = *CurrentPosition;
		return;
	}
	const bool bExecutionRoot = IsExecutionRoot(*Node.Node);
	PreferredPosition->X = bExecutionRoot || HasFullPreferredExecutionGutter(*Node.Node, *CurrentPosition)
							 ? CurrentPosition->X
							 : FMath::Max(PreferredPosition->X, CurrentPosition->X);
	if (bExecutionRoot) { PreferredPosition->Y = CurrentPosition->Y; }
}

bool FConservativeFallbackBuilder::HasFullPreferredExecutionGutter(
	const UEdGraphNode& Target, const FVector2D& TargetPosition
) const
{
	bool bHasPreferredIncomingEdge = false;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		if (!IsPreferredExecutionEdge(Edge) || Edge.InputPin->GetOwningNodeUnchecked() != &Target) { continue; }
		const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
		const FVector2D* SourcePosition = Result.Positions.Find(Source);
		if (Source == nullptr || Source->IsA<UK2Node_Knot>() || SourceRecord == nullptr || SourcePosition == nullptr)
		{
			continue;
		}
		bHasPreferredIncomingEdge = true;
		const double ColumnRight = ExecutionColumnRight(
			Context.AuthoredNodes, FLayeredPositions{ nullptr, Result.Positions }, *SourcePosition, (*SourceRecord)->Size.X
		);
		const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
		if (TargetPosition.X + ReadabilityEpsilon < RequiredTargetX) { return false; }
	}
	return bHasPreferredIncomingEdge;
}

void FConservativeFallbackBuilder::AlignPreferredExecutionRows()
{
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAlignedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bAlignedInPass |= AlignPreferredExecutionRow(Edge) == EPositionChange::Changed;
		}
		if (!bAlignedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AlignPreferredExecutionRow(const FAdapterEdgeRecord& Edge)
{
	if (!IsPreferredExecutionEdge(Edge)) { return EPositionChange::Unchanged; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	if (LockedNodes.Contains(Target)) { return EPositionChange::Unchanged; }
	const FVector2D* SourcePosition = MonotonicPreferredPositions.Find(Source);
	FVector2D* TargetPosition = MonotonicPreferredPositions.Find(Target);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (SourcePosition == nullptr || TargetPosition == nullptr || OutputPin == nullptr || InputPin == nullptr)
	{
		return EPositionChange::Unchanged;
	}
	const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
	if (FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon)) { return EPositionChange::Unchanged; }
	TargetPosition->Y = AlignedTargetY;
	return EPositionChange::Changed;
}

void FConservativeFallbackBuilder::BuildSemanticGroups()
{
	CollectExecutionGroups();
	AttachDataNodesToGroups();
	for (TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		SortByNodeKey(Group);
	}
}

void FConservativeFallbackBuilder::CollectExecutionGroups()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || SemanticGroupByNode.Contains(Node.Node)
			|| !ExecutionConnectedNodes.Contains(Node.Node))
		{
			continue;
		}
		const int32 GroupIndex = PreferredSemanticGroups.AddDefaulted();
		TArray<const UEdGraphNode*> Pending{ Node.Node };
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* CurrentNode = Pending[PendingIndex];
			if (CurrentNode == nullptr || SemanticGroupByNode.Contains(CurrentNode)) { continue; }
			SemanticGroupByNode.Add(CurrentNode, GroupIndex);
			PreferredSemanticGroups[GroupIndex].Add(const_cast<UEdGraphNode*>(CurrentNode));
			if (const TArray<const UEdGraphNode*>* Neighbours = ExecutionConnectedNodes.Find(CurrentNode))
			{
				Pending.Append(*Neighbours);
			}
		}
	}
}

void FConservativeFallbackBuilder::AttachDataNodesToGroups()
{
	for (int32 Pass = 0; Pass < Context.AuthoredNodes.Num(); ++Pass)
	{
		bool bAssignedInPass = false;
		for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
		{
			bAssignedInPass |= AttachDataNodeToGroup(Node) == EPositionChange::Changed;
		}
		if (!bAssignedInPass) { break; }
	}
}

EPositionChange FConservativeFallbackBuilder::AttachDataNodeToGroup(const FAdapterNodeRecord& Node)
{
	if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || SemanticGroupByNode.Contains(Node.Node)
		|| HasAnyExecutionPin(*Node.Node))
	{
		return EPositionChange::Unchanged;
	}
	const TOptional<int32> Group = AgreedNeighbourGroup(*Node.Node);
	if (!Group.IsSet()) { return EPositionChange::Unchanged; }
	SemanticGroupByNode.Add(Node.Node, Group.GetValue());
	PreferredSemanticGroups[Group.GetValue()].Add(Node.Node);
	return EPositionChange::Changed;
}

TOptional<int32> FConservativeFallbackBuilder::AgreedNeighbourGroup(const UEdGraphNode& Node) const
{
	const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(&Node);
	if (Neighbours == nullptr) { return {}; }
	TOptional<int32> AgreedGroup;
	for (const UEdGraphNode* Neighbour : *Neighbours)
	{
		const int32* NeighbourGroup = SemanticGroupByNode.Find(Neighbour);
		if (NeighbourGroup == nullptr) { continue; }
		if (!AgreedGroup.IsSet()) { AgreedGroup = *NeighbourGroup; }
		else if (AgreedGroup.GetValue() != *NeighbourGroup) { return {}; }
	}
	return AgreedGroup;
}

void FConservativeFallbackBuilder::SortByNodeKey(TArray<UEdGraphNode*>& Nodes) const
{
	Nodes.Sort(
		[this](const UEdGraphNode& Left, const UEdGraphNode& Right)
		{
			const FAdapterNodeRecord* const* LeftRecord = NodesByObject.Find(&Left);
			const FAdapterNodeRecord* const* RightRecord = NodesByObject.Find(&Right);
			return LeftRecord != nullptr && RightRecord != nullptr ? (*LeftRecord)->Key < (*RightRecord)->Key
																   : Left.GetName() < Right.GetName();
		}
	);
}

TArray<UEdGraphNode*> FConservativeFallbackBuilder::SortedNodeKeys(const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	TArray<UEdGraphNode*> Nodes;
	Positions.GetKeys(Nodes);
	SortByNodeKey(Nodes);
	return Nodes;
}

void FConservativeFallbackBuilder::MovePreferredGroups()
{
	const TMap<FString, TArray<UEdGraphNode*>> TranslationGroups = GroupByPreferredTranslation();
	TArray<FString> TranslationKeys;
	TranslationGroups.GetKeys(TranslationKeys);
	TranslationKeys.Sort();
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		EFallbackMove Any = EFallbackMove::Kept;
		for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
		{
			if (Group.Num() <= 1) { continue; }
			Any = AnyMoved(
				Any,
				TryGroupPositions(Group, MonotonicPreferredPositions, ERerouteTradeoffs::Forbid, EReadabilityImprovement::Required)
			);
		}
		for (const FString& TranslationKey : TranslationKeys)
		{
			const TArray<UEdGraphNode*>& Group = TranslationGroups.FindChecked(TranslationKey);
			if (Group.Num() <= 1) { continue; }
			Any = AnyMoved(
				Any,
				TryGroupPositions(Group, MonotonicPreferredPositions, ERerouteTradeoffs::Forbid, EReadabilityImprovement::Required)
			);
		}
		if (Any == EFallbackMove::Kept) { break; }
	}
}

TMap<FString, TArray<UEdGraphNode*>> FConservativeFallbackBuilder::GroupByPreferredTranslation() const
{
	TMap<FString, TArray<UEdGraphNode*>> TranslationGroups;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || PreferredPosition == nullptr) { continue; }
		const FVector2D Delta = *PreferredPosition - Node.OriginalPosition;
		const FString TranslationKey = FString::Printf(TEXT("%d:%d"), FMath::RoundToInt(Delta.X), FMath::RoundToInt(Delta.Y));
		TranslationGroups.FindOrAdd(TranslationKey).Add(Node.Node);
	}
	return TranslationGroups;
}

void FConservativeFallbackBuilder::MoveGroupsToExecutionFixedPoints()
{
	for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		if (Group.Num() > 1) { MoveGroupToExecutionFixedPoint(Group); }
	}
}

void FConservativeFallbackBuilder::MoveGroupToExecutionFixedPoint(const TArray<UEdGraphNode*>& Group)
{
	TSet<const UEdGraphNode*> GroupNodes;
	TMap<UEdGraphNode*, FVector2D> FixedPointPositions;
	for (UEdGraphNode* Node : Group)
	{
		const FVector2D* Position = Result.Positions.Find(Node);
		if (Node == nullptr || Position == nullptr) { continue; }
		GroupNodes.Add(Node);
		FixedPointPositions.Add(Node, *Position);
	}
	bool bChanged = false;
	for (int32 Pass = 0; Pass < Group.Num(); ++Pass)
	{
		bool bChangedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			bChangedInPass |= AlignGroupEdge(Edge, GroupNodes, FixedPointPositions) == EPositionChange::Changed;
		}
		bChanged |= bChangedInPass;
		if (!bChangedInPass) { break; }
	}
	if (bChanged)
	{
		(void)TryGroupPositions(Group, FixedPointPositions, ERerouteTradeoffs::Forbid, EReadabilityImprovement::Required);
	}
}

EPositionChange FConservativeFallbackBuilder::AlignGroupEdge(
	const FAdapterEdgeRecord& Edge,
	const TSet<const UEdGraphNode*>& GroupNodes,
	TMap<UEdGraphNode*, FVector2D>& FixedPointPositions
) const
{
	if (!IsPreferredExecutionEdge(Edge)) { return EPositionChange::Unchanged; }
	UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	if (!GroupNodes.Contains(Source) || !GroupNodes.Contains(Target) || Source->IsA<UK2Node_Knot>()
		|| Target->IsA<UK2Node_Knot>() || LockedNodes.Contains(Target))
	{
		return EPositionChange::Unchanged;
	}
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
	FVector2D* SourcePosition = FixedPointPositions.Find(Source);
	FVector2D* TargetPosition = FixedPointPositions.Find(Target);
	const FAdapterPinRecord* OutputPin = Context.PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = Context.PinRecords.Find(Edge.InputPin);
	if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
		|| OutputPin == nullptr || InputPin == nullptr
		|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
	{
		return EPositionChange::Unchanged;
	}
	const double ColumnRight = ExecutionColumnRight(
		Context.AuthoredNodes,
		FLayeredPositions{ &FixedPointPositions, Result.Positions },
		*SourcePosition,
		(*SourceRecord)->Size.X
	);
	const double RequiredTargetX = RequiredExecutionTargetX(Context, Edge, *SourcePosition, ColumnRight);
	const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
	const bool bGapIsFull = TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX;
	const bool bRowIsAligned = FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon);
	if (bGapIsFull && bRowIsAligned) { return EPositionChange::Unchanged; }
	TargetPosition->X = FMath::Max(TargetPosition->X, RequiredTargetX);
	TargetPosition->Y = AlignedTargetY;
	return EPositionChange::Changed;
}

void FConservativeFallbackBuilder::ReconcileAuthoredReroutes()
{
	FString DeferredRerouteRejectionDiagnostic;
	for (int32 ReconciliationPass = 0; ReconciliationPass < MaxRerouteReconciliationPasses; ++ReconciliationPass)
	{
		const TMap<UEdGraphNode*, FVector2D> PositionsBeforeReconciliation = Result.Positions;
		WidenGapsUntilStable();
		DeferredRerouteRejectionDiagnostic = AlignAuthoredReroutes();
		if (!HasMovedSince(PositionsBeforeReconciliation)) { break; }
	}
	if (!DeferredRerouteRejectionDiagnostic.IsEmpty()) { Result.Diagnostics.Add(MoveTemp(DeferredRerouteRejectionDiagnostic)); }
	if (!LastRejectedCoherentMove.IsEmpty()) { Result.Diagnostics.Add(LastRejectedCoherentMove + TEXT(".")); }
}

void FConservativeFallbackBuilder::WidenGapsUntilStable()
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		const EFallbackMove GridMove = SnapPositionsToGrid();
		const EFallbackMove PairMove = WidenNodePairGaps();
		const EFallbackMove GapMove = WidenExecutionGaps(EGridTracking::Off);
		if (AnyMoved(AnyMoved(GridMove, PairMove), GapMove) == EFallbackMove::Kept) { break; }
	}
}

EFallbackMove FConservativeFallbackBuilder::SnapPositionsToGrid()
{
	EFallbackMove Any = EFallbackMove::Kept;
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>()) { continue; }
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		if (Position == nullptr) { continue; }
		const FVector2D GridPosition(FMath::GridSnap(Position->X, Context.LayoutCellSize), Position->Y);
		Any = AnyMoved(Any, TryPosition(*Node.Node, GridPosition, ERerouteTradeoffs::Forbid));
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenNodePairGaps()
{
	EFallbackMove Any = EFallbackMove::Kept;
	const TConstArrayView<FAdapterNodeRecord> Nodes = Context.AuthoredNodes;
	for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
	{
		if (Nodes[FirstIndex].Node == nullptr || Nodes[FirstIndex].Node->IsA<UK2Node_Knot>()) { continue; }
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			Any = AnyMoved(Any, WidenNodePairGap(Nodes[FirstIndex], Nodes[SecondIndex]));
		}
	}
	return Any;
}

EFallbackMove FConservativeFallbackBuilder::WidenNodePairGap(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second)
{
	const TOptional<FNodePairGap> Gap = FindNodePairGap(First, Second);
	if (!Gap.IsSet()) { return EFallbackMove::Kept; }
	if (TryRightSideColumnShift(*Gap->Right->Node, *Gap->Left->Node, Gap->RequiredRightX) == EFallbackMove::Moved)
	{
		return EFallbackMove::Moved;
	}
	const FVector2D& RightPosition = Result.Positions.FindChecked(Gap->Right->Node);
	return TryPosition(*Gap->Right->Node, FVector2D(Gap->RequiredRightX, RightPosition.Y), ERerouteTradeoffs::Forbid);
}

TOptional<FNodePairGap> FConservativeFallbackBuilder::FindNodePairGap(
	const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second
) const
{
	if (Second.Node == nullptr || Second.Node->IsA<UK2Node_Knot>()) { return {}; }
	const FVector2D* FirstPosition = Result.Positions.Find(First.Node);
	const FVector2D* SecondPosition = Result.Positions.Find(Second.Node);
	if (FirstPosition == nullptr || SecondPosition == nullptr) { return {}; }
	const bool bVerticalRangesOverlap = FirstPosition->Y < SecondPosition->Y + Second.Size.Y - ReadabilityEpsilon
									 && SecondPosition->Y < FirstPosition->Y + First.Size.Y - ReadabilityEpsilon;
	if (!bVerticalRangesOverlap) { return {}; }
	const bool bFirstIsLeft = FirstPosition->X + First.Size.X <= SecondPosition->X + ReadabilityEpsilon;
	const bool bSecondIsLeft = !bFirstIsLeft && SecondPosition->X + Second.Size.X <= FirstPosition->X + ReadabilityEpsilon;
	if (!bFirstIsLeft && !bSecondIsLeft) { return {}; }
	const FAdapterNodeRecord& Left = bFirstIsLeft ? First : Second;
	const FAdapterNodeRecord& Right = bFirstIsLeft ? Second : First;
	const FVector2D& LeftPosition = bFirstIsLeft ? *FirstPosition : *SecondPosition;
	const FVector2D& RightPosition = bFirstIsLeft ? *SecondPosition : *FirstPosition;
	const double CellSize = Context.LayoutCellSize;
	const double HorizontalGap = RightPosition.X - (LeftPosition.X + Left.Size.X);
	if (HorizontalGap >= CellSize - ReadabilityEpsilon) { return {}; }
	const double RequiredRightX = FMath::CeilToDouble((LeftPosition.X + Left.Size.X + CellSize) / CellSize) * CellSize;
	if (RightPosition.X + ReadabilityEpsilon >= RequiredRightX) { return {}; }
	return FNodePairGap{ &Left, &Right, RequiredRightX };
}

FString FConservativeFallbackBuilder::AlignAuthoredReroutes()
{
	const TMap<UEdGraphNode*, FVector2D> Alignments = BuildAuthoredRerouteColumnAlignments(
		Context.AuthoredNodes, LayoutEdges, Context.PinRecords, Result.Positions
	);
	if (Alignments.IsEmpty()) { return FString(); }
	const TArray<UEdGraphNode*> OrderedKnots = SortedNodeKeys(Alignments);
	MoveAlignedKnotChains(Alignments, OrderedKnots);
	MoveAlignedKnotsOneByOne(Alignments, OrderedKnots);
	return DescribeKeptRerouteColumns(Alignments, OrderedKnots);
}

void FConservativeFallbackBuilder::MoveAlignedKnotChains(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
)
{
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> AlignedKnotNeighbours;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (!Alignments.Contains(Source) || !Alignments.Contains(Target)) { continue; }
		AlignedKnotNeighbours.FindOrAdd(Source).AddUnique(Target);
		AlignedKnotNeighbours.FindOrAdd(Target).AddUnique(Source);
	}
	TSet<const UEdGraphNode*> VisitedAlignedKnots;
	for (UEdGraphNode* Start : OrderedKnots)
	{
		if (VisitedAlignedKnots.Contains(Start)) { continue; }
		TArray<UEdGraphNode*> ChainGroup;
		TArray<const UEdGraphNode*> Pending{ Start };
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* Knot = Pending[PendingIndex];
			if (Knot == nullptr || VisitedAlignedKnots.Contains(Knot)) { continue; }
			VisitedAlignedKnots.Add(Knot);
			ChainGroup.Add(const_cast<UEdGraphNode*>(Knot));
			if (const TArray<const UEdGraphNode*>* Neighbours = AlignedKnotNeighbours.Find(Knot)) { Pending.Append(*Neighbours); }
		}
		(void)TryGroupPositions(ChainGroup, Alignments, ERerouteTradeoffs::Allow, EReadabilityImprovement::Optional);
	}
}

void FConservativeFallbackBuilder::MoveAlignedKnotsOneByOne(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
)
{
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		EFallbackMove Any = EFallbackMove::Kept;
		for (UEdGraphNode* Knot : OrderedKnots)
		{
			Any = AnyMoved(Any, TryPosition(*Knot, Alignments.FindChecked(Knot), ERerouteTradeoffs::Allow));
		}
		if (Any == EFallbackMove::Kept) { break; }
	}
}

FString FConservativeFallbackBuilder::DescribeKeptRerouteColumns(
	const TMap<UEdGraphNode*, FVector2D>& Alignments, const TConstArrayView<UEdGraphNode*> OrderedKnots
) const
{
	int32 RejectedAlignmentCount = 0;
	TArray<FString> Rejections;
	for (UEdGraphNode* Knot : OrderedKnots)
	{
		const FVector2D* Position = Result.Positions.Find(Knot);
		if (Position == nullptr || Position->Equals(Alignments.FindChecked(Knot), ReadabilityEpsilon)) { continue; }
		++RejectedAlignmentCount;
		if (Rejections.Num() >= MaxListedRerouteRejections) { continue; }
		const FString Rejection = LastRejectedMoves.FindRef(Knot);
		Rejections.Add(Rejection.IsEmpty() ? FString::Printf(TEXT("'%s' was not readability-safe"), *Knot->GetName()) : Rejection);
	}
	if (RejectedAlignmentCount == 0) { return FString(); }
	return FString::Printf(
		TEXT("Kept %d authored reroute column(s): %s%s."),
		RejectedAlignmentCount,
		*FString::Join(Rejections, TEXT("; ")),
		RejectedAlignmentCount > Rejections.Num() ? TEXT("; additional rejections omitted") : TEXT("")
	);
}

bool FConservativeFallbackBuilder::HasMovedSince(const TMap<UEdGraphNode*, FVector2D>& PreviousPositions) const
{
	if (PreviousPositions.Num() != Result.Positions.Num()) { return true; }
	for (const TPair<UEdGraphNode*, FVector2D>& Position : Result.Positions)
	{
		const FVector2D* PreviousPosition = PreviousPositions.Find(Position.Key);
		if (PreviousPosition == nullptr || !PreviousPosition->Equals(Position.Value, ReadabilityEpsilon)) { return true; }
	}
	return false;
}

void FConservativeFallbackBuilder::ReportUnalignedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		if (Result.Diagnostics.Num() >= MaxFallbackDiagnostics || Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>())
		{
			continue;
		}
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		const FString* Rejection = LastRejectedMoves.Find(Node.Node);
		if (Position == nullptr || Rejection == nullptr) { continue; }
		const double GridX = FMath::GridSnap(Position->X, Context.LayoutCellSize);
		if (FMath::IsNearlyEqual(Position->X, GridX, ReadabilityEpsilon)) { continue; }
		Result.Diagnostics.Add(
			FString::Printf(
				TEXT("Could not align '%s' from X %.0f to major-grid X %.0f because %s."),
				*Node.Node->GetName(),
				Position->X,
				GridX,
				**Rejection
			)
		);
	}
}

void FConservativeFallbackBuilder::CountMovedNodes()
{
	for (const FAdapterNodeRecord& Node : Context.AuthoredNodes)
	{
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		Result.MovedNodeCount += Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1 : 0;
	}
}

void FConservativeFallbackBuilder::ReportUnenforcedGaps()
{
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		if (Result.Diagnostics.Num() >= MaxFallbackDiagnostics || !IsPreferredExecutionEdge(Edge)) { continue; }
		ReportUnenforcedGap(Edge);
	}
}

void FConservativeFallbackBuilder::ReportUnenforcedGap(const FAdapterEdgeRecord& Edge)
{
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
	const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
	const FVector2D* SourcePosition = Result.Positions.Find(Source);
	const FVector2D* TargetPosition = Result.Positions.Find(Target);
	const FString* Rejection = LastForwardExecutionShiftRejections.Find(Target);
	if (Rejection == nullptr) { Rejection = LastRejectedMoves.Find(Target); }
	if (SourceRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr || Rejection == nullptr) { return; }
	const double Gap = TargetPosition->X - (SourcePosition->X + (*SourceRecord)->Size.X);
	if (Gap + ReadabilityEpsilon >= Context.LayoutCellSize) { return; }
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Could not enforce the full gap for %s because %s."), *DescribeEdge(Edge), **Rejection)
	);
}

[[nodiscard]]
FConservativeFallbackResult BuildConservativeFallback(
	const FReadabilityEvaluationContext& ReadabilityContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	const TSet<const UEdGraphNode*>& LockedNodes,
	FFindGlobalRegression FindGlobalRegression
)
{ return FConservativeFallbackBuilder(ReadabilityContext, LayoutEdges, PreferredPositions, LockedNodes, FindGlobalRegression).Build(); }
