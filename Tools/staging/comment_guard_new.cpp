
[[nodiscard]]
FBox2D SnapBoxToGrid(FBox2D Box, const double GridSize)
{
	Box.Min.X = FMath::FloorToDouble(Box.Min.X / GridSize) * GridSize;
	Box.Min.Y = FMath::FloorToDouble(Box.Min.Y / GridSize) * GridSize;
	Box.Max.X = FMath::CeilToDouble(Box.Max.X / GridSize) * GridSize;
	Box.Max.Y = FMath::CeilToDouble(Box.Max.Y / GridSize) * GridSize;
	return Box;
}

struct FFallbackComment
{
	const UEdGraphNode_Comment* Comment = nullptr;
	FBox2D OriginalBounds = FBox2D(EForceInit::ForceInit);
	TSet<const UEdGraphNode*> Members;
};

struct FFallbackCommentInputs
{
	const UEdGraph& Graph;
	const FGraphGeometrySnapshot& Geometry;
	const TSet<UEdGraphNode*>& IgnoredKnots;
	TMap<const UEdGraphNode*, FVector2D> NodeSizes;
	double CommentPadding = 0.0;
	double GridSize = 1.0;
};

enum class EViolationScan : uint8
{
	Continue,
	Stop,
};

using FVisitViolation = TFunctionRef<EViolationScan(const FString&)>;

class FFallbackCommentGuard
{
public:
	FFallbackCommentGuard(
		FFallbackCommentInputs InInputs, TArray<FFallbackComment> InComments, const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions
	);
	FFallbackCommentGuard(const FFallbackCommentGuard&) = delete;
	FFallbackCommentGuard& operator=(const FFallbackCommentGuard&) = delete;

	[[nodiscard]]
	FString FindNewViolation(const TMap<UEdGraphNode*, FVector2D>& Positions) const;

private:
	struct FCommentPlan
	{
		const TMap<UEdGraphNode*, FVector2D>& Positions;
		TMap<const UEdGraphNode*, FBox2D> Bounds;
	};

	[[nodiscard]]
	FString FindViolation(const TMap<UEdGraphNode*, FVector2D>& Positions, FVisitViolation Visit) const;
	[[nodiscard]]
	FCommentPlan PlanCommentBounds(const TMap<UEdGraphNode*, FVector2D>& Positions) const;
	[[nodiscard]]
	FString FindCandidateViolation(
		const FFallbackComment& Record, const FCommentPlan& Plan, const UEdGraphNode& Candidate, FVisitViolation Visit
	) const;
	[[nodiscard]]
	FBox2D NodeBounds(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& Positions) const;
	[[nodiscard]]
	bool IsIgnoredCandidate(const FFallbackComment& Record, const UEdGraphNode* Candidate) const;

	const FFallbackCommentInputs Inputs;
	const TArray<FFallbackComment> Comments;
	TSet<FString> AuthoredViolations;
};

FFallbackCommentGuard::FFallbackCommentGuard(
	FFallbackCommentInputs InInputs, TArray<FFallbackComment> InComments, const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions
)
	: Inputs(MoveTemp(InInputs))
	, Comments(MoveTemp(InComments))
{
	(void)FindViolation(
		AuthoredPositions,
		[this](const FString& Violation)
		{
			AuthoredViolations.Add(Violation);
			return EViolationScan::Continue;
		}
	);
}

FString FFallbackCommentGuard::FindNewViolation(const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	return FindViolation(
		Positions,
		[this](const FString& Violation)
		{ return AuthoredViolations.Contains(Violation) ? EViolationScan::Continue : EViolationScan::Stop; }
	);
}

FString FFallbackCommentGuard::FindViolation(const TMap<UEdGraphNode*, FVector2D>& Positions, const FVisitViolation Visit) const
{
	const FCommentPlan Plan = PlanCommentBounds(Positions);
	for (const FFallbackComment& Record : Comments)
	{
		for (const TObjectPtr<UEdGraphNode>& Pointer : Inputs.Graph.Nodes)
		{
			const UEdGraphNode* Candidate = Pointer.Get();
			if (IsIgnoredCandidate(Record, Candidate)) { continue; }
			FString Violation = FindCandidateViolation(Record, Plan, *Candidate, Visit);
			if (!Violation.IsEmpty()) { return Violation; }
		}
	}
	return FString();
}

FFallbackCommentGuard::FCommentPlan FFallbackCommentGuard::PlanCommentBounds(const TMap<UEdGraphNode*, FVector2D>& Positions
) const
{
	FCommentPlan Plan{ Positions, {} };
	for (const FFallbackComment& Record : Comments)
	{
		FBox2D Content(EForceInit::ForceInit);
		for (const UEdGraphNode* Member : Record.Members)
		{
			const FBox2D* Nested = Plan.Bounds.Find(Member);
			Content += Nested != nullptr ? *Nested : NodeBounds(*Member, Positions);
		}
		const FBox2D Planned = Content.bIsValid ? InflateBox(Content, Inputs.CommentPadding) : Record.OriginalBounds;
		Plan.Bounds.Add(Record.Comment, SnapBoxToGrid(Planned, Inputs.GridSize));
	}
	return Plan;
}

FString FFallbackCommentGuard::FindCandidateViolation(
	const FFallbackComment& Record, const FCommentPlan& Plan, const UEdGraphNode& Candidate, const FVisitViolation Visit
) const
{
	const FBox2D& Planned = Plan.Bounds.FindChecked(Record.Comment);
	const FBox2D* CandidateComment = Plan.Bounds.Find(&Candidate);
	const FBox2D CandidateBounds = CandidateComment != nullptr ? *CandidateComment : NodeBounds(Candidate, Plan.Positions);
	const FBox2D OriginalCandidateBounds = ResolveCurrentNodeBounds(Candidate, Inputs.Geometry);
	const bool bCapturesNewNode =
		StrictlyContains(Planned, CandidateBounds) && !StrictlyContains(Record.OriginalBounds, OriginalCandidateBounds);
	if (bCapturesNewNode)
	{
		const FString Violation = FString::Printf(
			TEXT("comment '%s' would capture unrelated node '%s'"), *Record.Comment->GetName(), *Candidate.GetName()
		);
		if (Visit(Violation) == EViolationScan::Stop) { return Violation; }
	}
	if (CandidateComment == nullptr) { return FString(); }
	const bool bNested = StrictlyContains(Planned, CandidateBounds) || StrictlyContains(CandidateBounds, Planned);
	const bool bNewOverlap =
		Planned.Intersect(CandidateBounds) && !bNested && !Record.OriginalBounds.Intersect(OriginalCandidateBounds);
	if (!bNewOverlap) { return FString(); }
	const FString Violation = FString::Printf(
		TEXT("comment '%s' would overlap comment '%s'"), *Record.Comment->GetName(), *Candidate.GetName()
	);
	return Visit(Violation) == EViolationScan::Stop ? Violation : FString();
}

FBox2D FFallbackCommentGuard::NodeBounds(const UEdGraphNode& Node, const TMap<UEdGraphNode*, FVector2D>& Positions) const
{
	const FVector2D* Position = Positions.Find(const_cast<UEdGraphNode*>(&Node));
	const FVector2D* Size = Inputs.NodeSizes.Find(&Node);
	return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size) : ResolveCurrentNodeBounds(Node, Inputs.Geometry);
}

bool FFallbackCommentGuard::IsIgnoredCandidate(const FFallbackComment& Record, const UEdGraphNode* Candidate) const
{
	return Candidate == nullptr || Candidate == Record.Comment || Record.Members.Contains(Candidate)
		|| Inputs.IgnoredKnots.Contains(Candidate);
}
