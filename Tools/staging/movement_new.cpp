struct FAuthoredNodeIndex
{
	TSet<UEdGraphNode*> Nodes;
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> Records;
	TArray<UEdGraphNode*> Roots;
	TArray<double> RootXs;
};

struct FAuthoredMovement
{
	int32 LargeMovementCount = 0;
	double MaximumNormalizedMovement = 0.0;
	const UEdGraphNode* FurthestMovedNode = nullptr;
	bool bLargeMovementsAreForwardWithLocalVerticalDrift = true;
};

enum class ETranslationPass : uint8
{
	NoneAdopted,
	Adopted,
};

enum class EOriginalTangle : uint8
{
	Ordinary,
	Severe,
};

enum class EReadabilityGain : uint8
{
	None,
	Material,
};

[[nodiscard]]
bool IsUnfedExecutionRoot(const UEdGraphNode& Node)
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
bool HasExecutionPin(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate([](const UEdGraphPin* Pin) { return Pin != nullptr && IsExecutionPin(*Pin); });
}

[[nodiscard]]
FAuthoredNodeIndex IndexAuthoredNodes(TConstArrayView<FAdapterNodeRecord> Nodes)
{
	FAuthoredNodeIndex Index;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		if (Node.Node == nullptr) { continue; }
		Index.Nodes.Add(Node.Node);
		Index.Records.Add(Node.Node, &Node);
		if (!IsUnfedExecutionRoot(*Node.Node)) { continue; }
		Index.Roots.Add(Node.Node);
		Index.RootXs.Add(Node.OriginalPosition.X);
	}
	return Index;
}

[[nodiscard]]
double MedianRootColumn(TArray<double> RootXs, const double LayoutCellSize)
{
	RootXs.Sort();
	const int32 Middle = RootXs.Num() / 2;
	const double Median = RootXs.Num() % 2 == 0 ? (RootXs[Middle - 1] + RootXs[Middle]) * 0.5 : RootXs[Middle];
	return FMath::GridSnap(Median, LayoutCellSize);
}

[[nodiscard]]
bool IsTranslatedBy(
	UEdGraphNode* Root,
	const FAdapterNodeRecord& Record,
	const double Translation,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
)
{
	const FVector2D* CandidateRoot = CandidatePositions.Find(Root);
	return CandidateRoot != nullptr
		&& FMath::IsNearlyEqual(CandidateRoot->X - Record.OriginalPosition.X, Translation, ReadabilityEpsilon);
}

void AddExecutionNeighbours(const UEdGraphNode& Node, const TSet<UEdGraphNode*>& AuthoredNodes, TArray<UEdGraphNode*>& Pending)
{
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
		for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked() : nullptr;
			if (LinkedNode != nullptr && AuthoredNodes.Contains(LinkedNode)) { Pending.AddUnique(LinkedNode); }
		}
	}
}

void SpreadTranslationAlongExecution(
	UEdGraphNode& Root,
	const double Translation,
	const TSet<UEdGraphNode*>& AuthoredNodes,
	TMap<UEdGraphNode*, double>& Translations
)
{
	TArray<UEdGraphNode*> Pending{ &Root };
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		UEdGraphNode* Current = Pending[PendingIndex];
		if (Current == nullptr || Translations.Contains(Current)) { continue; }
		Translations.Add(Current, Translation);
		AddExecutionNeighbours(*Current, AuthoredNodes, Pending);
	}
}

[[nodiscard]]
TOptional<double> AgreedNeighbourTranslation(const UEdGraphNode& Node, const TMap<UEdGraphNode*, double>& Translations)
{
	TOptional<double> Agreed;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr) { continue; }
		for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
		{
			UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked() : nullptr;
			const double* LinkedTranslation = Translations.Find(LinkedNode);
			if (LinkedTranslation == nullptr) { continue; }
			if (!Agreed.IsSet()) { Agreed = *LinkedTranslation; }
			else if (!FMath::IsNearlyEqual(*Agreed, *LinkedTranslation, ReadabilityEpsilon)) { return {}; }
		}
	}
	return Agreed;
}

[[nodiscard]]
ETranslationPass AdoptNeighbourTranslationsOnce(
	TConstArrayView<FAdapterNodeRecord> Nodes, TMap<UEdGraphNode*, double>& Translations
)
{
	ETranslationPass Pass = ETranslationPass::NoneAdopted;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		if (Node.Node == nullptr || Translations.Contains(Node.Node) || HasExecutionPin(*Node.Node)) { continue; }
		const TOptional<double> Agreed = AgreedNeighbourTranslation(*Node.Node, Translations);
		if (!Agreed.IsSet()) { continue; }
		Translations.Add(Node.Node, *Agreed);
		Pass = ETranslationPass::Adopted;
	}
	return Pass;
}

void AdoptNeighbourTranslations(TConstArrayView<FAdapterNodeRecord> Nodes, TMap<UEdGraphNode*, double>& Translations)
{
	for (int32 Pass = 0; Pass < Nodes.Num(); ++Pass)
	{
		if (AdoptNeighbourTranslationsOnce(Nodes, Translations) == ETranslationPass::NoneAdopted) { return; }
	}
}

[[nodiscard]]
TMap<UEdGraphNode*, double> ExpectedHorizontalTranslationsOf(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const double LayoutCellSize
)
{
	TMap<UEdGraphNode*, double> Translations;
	FAuthoredNodeIndex Index = IndexAuthoredNodes(Nodes);
	if (Index.Roots.IsEmpty()) { return Translations; }
	const double SharedRootColumn = MedianRootColumn(MoveTemp(Index.RootXs), LayoutCellSize);
	for (UEdGraphNode* Root : Index.Roots)
	{
		const FAdapterNodeRecord& Record = *Index.Records.FindChecked(Root);
		const double Translation = SharedRootColumn - Record.OriginalPosition.X;
		if (!IsTranslatedBy(Root, Record, Translation, CandidatePositions)) { continue; }
		SpreadTranslationAlongExecution(*Root, Translation, Index.Nodes, Translations);
	}
	AdoptNeighbourTranslations(Nodes, Translations);
	return Translations;
}

[[nodiscard]]
double NormalizedMovementOf(
	const FAdapterNodeRecord& Node, const FVector2D* CandidatePosition, const TMap<UEdGraphNode*, double>& Translations
)
{
	if (CandidatePosition == nullptr) { return 0.0; }
	FVector2D Normalized = *CandidatePosition;
	if (const double* Translation = Translations.Find(Node.Node)) { Normalized.X -= *Translation; }
	return FVector2D::Distance(Node.OriginalPosition, Normalized);
}

[[nodiscard]]
FAuthoredMovement MeasureAuthoredMovement(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const TMap<UEdGraphNode*, double>& Translations,
	const double LocalMovementRadius
)
{
	FAuthoredMovement Movement;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		const FVector2D* CandidatePosition = CandidatePositions.Find(Node.Node);
		const double Normalized = NormalizedMovementOf(Node, CandidatePosition, Translations);
		if (Normalized > Movement.MaximumNormalizedMovement)
		{
			Movement.MaximumNormalizedMovement = Normalized;
			Movement.FurthestMovedNode = Node.Node;
		}
		if (Normalized <= LocalMovementRadius + ReadabilityEpsilon) { continue; }
		++Movement.LargeMovementCount;
		const FVector2D Delta = CandidatePosition != nullptr ? *CandidatePosition - Node.OriginalPosition : FVector2D::ZeroVector;
		Movement.bLargeMovementsAreForwardWithLocalVerticalDrift &=
			Delta.X >= -ReadabilityEpsilon && FMath::Abs(Delta.Y) <= LocalMovementRadius + ReadabilityEpsilon;
	}
	return Movement;
}

[[nodiscard]]
FVector2D CandidateOrOriginal(const FAdapterNodeRecord& Node, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions)
{
	const FVector2D* Candidate = CandidatePositions.Find(Node.Node);
	return Candidate != nullptr ? *Candidate : Node.OriginalPosition;
}

[[nodiscard]]
bool RowsOverlap(const double FirstTop, const double FirstHeight, const double SecondTop, const double SecondHeight)
{
	return FirstTop < SecondTop + SecondHeight - ReadabilityEpsilon && SecondTop < FirstTop + FirstHeight - ReadabilityEpsilon;
}

[[nodiscard]]
bool IsHorizontalOrderSwapped(
	const FAdapterNodeRecord& Left, const FAdapterNodeRecord& Right, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
)
{
	if (Left.OriginalPosition.X + ReadabilityEpsilon >= Right.OriginalPosition.X) { return false; }
	const FVector2D LeftCandidate = CandidateOrOriginal(Left, CandidatePositions);
	const FVector2D RightCandidate = CandidateOrOriginal(Right, CandidatePositions);
	const bool bAuthoredRowsOverlap =
		RowsOverlap(Left.OriginalPosition.Y, Left.Size.Y, Right.OriginalPosition.Y, Right.Size.Y);
	const bool bCandidateRowsOverlap = RowsOverlap(LeftCandidate.Y, Left.Size.Y, RightCandidate.Y, Right.Size.Y);
	if (!bAuthoredRowsOverlap && !bCandidateRowsOverlap) { return false; }
	return LeftCandidate.X > RightCandidate.X + ReadabilityEpsilon;
}

[[nodiscard]]
bool PreservesAuthoredHorizontalOrder(
	TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
)
{
	for (const FAdapterNodeRecord& Left : Nodes)
	{
		for (const FAdapterNodeRecord& Right : Nodes)
		{
			if (IsHorizontalOrderSwapped(Left, Right, CandidatePositions)) { return false; }
		}
	}
	return true;
}

[[nodiscard]]
EOriginalTangle TangleOf(const FReadabilityMetrics& Original, const int32 NodeCount)
{
	const int32 StructuralDefects =
		Original.OverlapPairCount + Original.ExecutionWireCrossingCount + Original.WiresThroughNodes.Num();
	const bool bDenseCrossingField = Original.ExecutionWireCrossingCount * 4 > NodeCount
								  && Original.WiresThroughNodes.Num() * 4 > NodeCount
								  && StructuralDefects * 4 >= NodeCount * 3;
	const bool bSevere = Original.OverlapPairCount > NodeCount * 2 || Original.ExecutionWireCrossingCount > NodeCount * 2
					  || Original.WiresThroughNodes.Num() > NodeCount * 2 || bDenseCrossingField;
	return bSevere ? EOriginalTangle::Severe : EOriginalTangle::Ordinary;
}

[[nodiscard]]
EReadabilityGain ReadabilityGainOf(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	return HasMaterialReadabilityImprovement(Original, Candidate, LayoutCellSize) ? EReadabilityGain::Material
																				  : EReadabilityGain::None;
}

[[nodiscard]]
int32 LargeMovementAllowance(const int32 NodeCount, const EOriginalTangle Tangle, const EReadabilityGain Gain)
{
	if (Tangle == EOriginalTangle::Severe) { return NodeCount; }
	if (Gain == EReadabilityGain::Material)
	{
		return FMath::Max(3, FMath::CeilToInt(static_cast<double>(NodeCount) * 0.65));
	}
	return FMath::Max(1, FMath::FloorToInt(static_cast<double>(NodeCount) * 0.35));
}

[[nodiscard]]
FString FindAuthoredMovementRegression(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const FReadabilityMetrics& OriginalReadability,
	const FReadabilityMetrics& CandidateReadability,
	const double LayoutCellSize,
	const EHorizontalSpacingGrowth SpacingGrowth = EHorizontalSpacingGrowth::Limited
)
{
	const double LocalMovementRadius = LayoutCellSize * 1.5;
	const FAuthoredMovement Movement = MeasureAuthoredMovement(
		Nodes, CandidatePositions, ExpectedHorizontalTranslationsOf(Nodes, CandidatePositions, LayoutCellSize), LocalMovementRadius
	);
	if (Movement.LargeMovementCount == 0) { return FString(); }
	const EReadabilityGain Gain = ReadabilityGainOf(OriginalReadability, CandidateReadability, LayoutCellSize);
	const bool bBroad = SpacingGrowth == EHorizontalSpacingGrowth::Broad;
	const bool bPreservesHorizontalOrder = bBroad && PreservesAuthoredHorizontalOrder(Nodes, CandidatePositions);
	const bool bForwardDrift = Movement.bLargeMovementsAreForwardWithLocalVerticalDrift;
	const bool bSpacingExpansion = bBroad && Gain == EReadabilityGain::Material && bPreservesHorizontalOrder && bForwardDrift;
	if (bSpacingExpansion) { return FString(); }
	const FString Flags = FString::Printf(
		TEXT("broad=%s, horizontal-order=%s, local-vertical-drift=%s"),
		bBroad ? TEXT("yes") : TEXT("no"),
		bPreservesHorizontalOrder ? TEXT("yes") : TEXT("no"),
		bForwardDrift ? TEXT("yes") : TEXT("no")
	);
	const EOriginalTangle Tangle = TangleOf(OriginalReadability, Nodes.Num());
	const double MaximumAuthoredMovementRadius = LayoutCellSize * 12.0;
	if (Tangle == EOriginalTangle::Ordinary && Movement.MaximumNormalizedMovement > MaximumAuthoredMovementRadius + ReadabilityEpsilon)
	{
		return FString::Printf(
			TEXT("the candidate moves authored node '%s' %.0f units beyond its paragraph translation (maximum %.0f; %s)"),
			Movement.FurthestMovedNode != nullptr ? *Movement.FurthestMovedNode->GetName() : TEXT("<unknown>"),
			Movement.MaximumNormalizedMovement,
			MaximumAuthoredMovementRadius,
			*Flags
		);
	}
	if (Movement.LargeMovementCount <= LargeMovementAllowance(Nodes.Num(), Tangle, Gain)) { return FString(); }
	return FString::Printf(
		TEXT("the candidate moves %d of %d authored nodes beyond the local %.0f-unit movement radius%s (%s)"),
		Movement.LargeMovementCount,
		Nodes.Num(),
		LocalMovementRadius,
		Gain == EReadabilityGain::Material ? TEXT(" despite its readability gain") : TEXT(" without a material readability gain"),
		*Flags
	);
}
