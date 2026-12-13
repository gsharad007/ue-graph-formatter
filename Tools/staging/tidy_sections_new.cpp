FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::DecideTidySections()
{
	if (!bTidyFromDocument || bTidyKeptDecided) { return EStep::Continue; }
	const TMap<int32, TSet<UEdGraphNode*>> SectionNodes = GroupTidySections();
	FTidySectionVerdicts Verdicts;
	for (const TPair<int32, TSet<UEdGraphNode*>>& Section : SectionNodes)
	{
		JudgeTidySection(Section.Key, Section.Value, Verdicts);
	}
	if (Verdicts.Pinned.IsEmpty())
	{
		Result.Diagnostics.Append(Verdicts.Diagnostics);
		return EStep::Continue;
	}
	return ReplanAroundKeptSections(Verdicts, SectionNodes.Num());
}

TMap<int32, TSet<UEdGraphNode*>> FK2GraphFormatter::FFormatRun::GroupTidySections() const
{
	TMap<UEdGraphNode*, int32> SectionOf;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!PlannedNode.Node->IsA<UK2Node_Knot>()) { SectionOf.Add(PlannedNode.Node, PlannedNode.ComponentIndex); }
	}
	for (const FAdapterNodeRecord& Record : NodeRecords)
	{
		if (!Record.Node->IsA<UK2Node_Knot>() || SectionOf.Contains(Record.Node)) { continue; }
		const TOptional<int32> Section = KnotSectionOf(*Record.Node, SectionOf);
		if (Section.IsSet()) { SectionOf.Add(Record.Node, *Section); }
	}
	TMap<int32, TSet<UEdGraphNode*>> SectionNodes;
	for (const TPair<UEdGraphNode*, int32>& Pair : SectionOf)
	{
		SectionNodes.FindOrAdd(Pair.Value).Add(Pair.Key);
	}
	return SectionNodes;
}

TOptional<int32> FK2GraphFormatter::FFormatRun::KnotSectionOf(
	const UEdGraphNode& Knot, const TMap<UEdGraphNode*, int32>& SectionOf
)
{
	TArray<const UEdGraphNode*> Pending{ &Knot };
	TSet<const UEdGraphNode*> Visited{ &Knot };
	int32 Section = INDEX_NONE;
	while (!Pending.IsEmpty())
	{
		const UEdGraphNode* Current = Pending.Pop(EAllowShrinking::No);
		for (const UEdGraphPin* Pin : Current->Pins)
		{
			for (const UEdGraphPin* Linked : Pin != nullptr ? Pin->LinkedTo : TArray<UEdGraphPin*>())
			{
				UEdGraphNode* Other = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
				if (Other == nullptr || Visited.Contains(Other)) { continue; }
				Visited.Add(Other);
				if (Other->IsA<UK2Node_Knot>())
				{
					Pending.Add(Other);
					continue;
				}
				const int32* OtherSection = SectionOf.Find(Other);
				if (OtherSection == nullptr || (Section != INDEX_NONE && Section != *OtherSection)) { return {}; }
				Section = *OtherSection;
			}
		}
	}
	if (Section == INDEX_NONE) { return {}; }
	return Section;
}

void FK2GraphFormatter::FFormatRun::JudgeTidySection(
	const int32 SectionKey, const TSet<UEdGraphNode*>& Members, FTidySectionVerdicts& Verdicts
) const
{
	const TArray<FAdapterNodeRecord> SectionRecords =
		NodeRecords.FilterByPredicate([&Members](const FAdapterNodeRecord& Record) { return Members.Contains(Record.Node); });
	TMap<UEdGraphNode*, FVector2D> SectionPositions = OriginalNodePositions;
	const ETidyPush Push = PushApartOverlaps(SectionRecords, SectionPositions);
	const TArray<FAdapterEdgeRecord> SectionEdges = EdgesWithin(Members);
	const FReadabilityMetrics Authored = MeasureReadability(
		SectionRecords, SectionEdges, PinRecords, SectionPositions, Settings.K2RoutingPlanningWorkBudget, LayoutCellSize
	);
	const FReadabilityMetrics Planned = MeasureReadability(
		SectionRecords, SectionEdges, PinRecords, CandidateReadabilityPositions, Settings.K2RoutingPlanningWorkBudget, LayoutCellSize
	);
	const ETidyVerdict Verdict = TidyVerdictOf(Authored, Planned);
	Verdicts.Diagnostics.Add(DescribeTidySection(SectionKey, Members.Num(), Authored, Planned, Verdict));
	if (Verdict == ETidyVerdict::Rebuild) { return; }
	for (UEdGraphNode* Node : Members)
	{
		Verdicts.Pinned.Add(Node, SectionPositions.FindChecked(Node));
	}
	++(Push == ETidyPush::Pushed ? Verdicts.PushedSections : Verdicts.KeptSections);
}

TArray<const FAdapterNodeRecord*> FK2GraphFormatter::FFormatRun::AuthoredReadingOrder(
	const TConstArrayView<FAdapterNodeRecord> Records
)
{
	TArray<const FAdapterNodeRecord*> Order;
	for (const FAdapterNodeRecord& Record : Records)
	{
		if (!Record.Node->IsA<UK2Node_Knot>()) { Order.Add(&Record); }
	}
	Order.Sort(
		[](const FAdapterNodeRecord& A, const FAdapterNodeRecord& B)
		{
			if (A.OriginalPosition.Y != B.OriginalPosition.Y) { return A.OriginalPosition.Y < B.OriginalPosition.Y; }
			if (A.OriginalPosition.X != B.OriginalPosition.X) { return A.OriginalPosition.X < B.OriginalPosition.X; }
			return A.Key < B.Key;
		}
	);
	return Order;
}

FVector2D FK2GraphFormatter::FFormatRun::FirstFreeRowBelow(
	FVector2D Position, const FVector2D& Size, const TConstArrayView<FBox2D> PlacedBoxes
) const
{
	const auto Overlaps = [&Position, &Size](const FBox2D& Other)
	{ return HasPositiveAreaIntersection(MakeNodeBox(Position, Size), Other); };
	while (const FBox2D* Hit = PlacedBoxes.FindByPredicate(Overlaps))
	{
		Position.Y = FMath::CeilToDouble((Hit->Max.Y + GridSize) / GridSize) * GridSize;
	}
	return Position;
}

FK2GraphFormatter::FFormatRun::ETidyPush FK2GraphFormatter::FFormatRun::PushApartOverlaps(
	const TConstArrayView<FAdapterNodeRecord> Records, TMap<UEdGraphNode*, FVector2D>& SectionPositions
) const
{
	ETidyPush Push = ETidyPush::Unchanged;
	TArray<FBox2D> PlacedBoxes;
	for (const FAdapterNodeRecord* Record : AuthoredReadingOrder(Records))
	{
		const FVector2D Position = FirstFreeRowBelow(Record->OriginalPosition, Record->Size, PlacedBoxes);
		PlacedBoxes.Add(MakeNodeBox(Position, Record->Size));
		if (Position.Equals(Record->OriginalPosition)) { continue; }
		SectionPositions.FindChecked(Record->Node) = Position;
		Push = ETidyPush::Pushed;
	}
	return Push;
}

TArray<FAdapterEdgeRecord> FK2GraphFormatter::FFormatRun::EdgesWithin(const TSet<UEdGraphNode*>& Members) const
{
	TArray<FAdapterEdgeRecord> SectionEdges;
	for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
	{
		if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr) { continue; }
		const bool bInside = Members.Contains(Edge.OutputPin->GetOwningNodeUnchecked())
						  && Members.Contains(Edge.InputPin->GetOwningNodeUnchecked());
		if (!bInside) { continue; }
		FAdapterEdgeRecord& SectionEdge = SectionEdges.Add_GetRef(Edge);
		SectionEdge.bExistingGeneratedRoute = false;
		SectionEdge.ExistingGeneratedKnots.Reset();
		SectionEdge.ExistingRouteWaypoints.Reset();
	}
	return SectionEdges;
}

int32 FK2GraphFormatter::FFormatRun::TidyDefects(const FReadabilityMetrics& Metrics)
{
	return Metrics.VisibleOverlapPairCount + Metrics.BackwardExecutionEdgeCount
		 + Metrics.NonStraightPreferredExecutionEdgeCount + Metrics.WiresThroughNodes.Num();
}

int32 FK2GraphFormatter::FFormatRun::TidyCrossings(const FReadabilityMetrics& Metrics)
{
	return Metrics.ExecutionWireCrossingCount + Metrics.DataWireCrossingCount;
}

FK2GraphFormatter::FFormatRun::ETidyVerdict FK2GraphFormatter::FFormatRun::TidyVerdictOf(
	const FReadabilityMetrics& Authored, const FReadabilityMetrics& Planned
)
{
	if (Authored.bWorkBudgetExhausted || Planned.bWorkBudgetExhausted) { return ETidyVerdict::NotMeasured; }
	const bool bFewerDefects = TidyDefects(Planned) < TidyDefects(Authored);
	const bool bNoNewCrossings = TidyCrossings(Planned) <= TidyCrossings(Authored);
	return bFewerDefects && bNoNewCrossings ? ETidyVerdict::Rebuild : ETidyVerdict::Keep;
}

FString FK2GraphFormatter::FFormatRun::DescribeTidySection(
	const int32 SectionKey,
	const int32 NodeCount,
	const FReadabilityMetrics& Authored,
	const FReadabilityMetrics& Planned,
	const ETidyVerdict Verdict
)
{
	const TCHAR* VerdictText = Verdict == ETidyVerdict::NotMeasured ? TEXT("keep (not measured, budget)")
							 : Verdict == ETidyVerdict::Rebuild		? TEXT("rebuild")
																	: TEXT("keep");
	return FString::Printf(
		TEXT("Tidy from Document: section %d (%d nodes) authored defects %d (overlap %d, backward %d, bent %d, under %d) "
			 "crossings %d; document defects %d (overlap %d, backward %d, bent %d, under %d) crossings %d; %s."),
		SectionKey,
		NodeCount,
		TidyDefects(Authored),
		Authored.VisibleOverlapPairCount,
		Authored.BackwardExecutionEdgeCount,
		Authored.NonStraightPreferredExecutionEdgeCount,
		Authored.WiresThroughNodes.Num(),
		TidyCrossings(Authored),
		TidyDefects(Planned),
		Planned.VisibleOverlapPairCount,
		Planned.BackwardExecutionEdgeCount,
		Planned.NonStraightPreferredExecutionEdgeCount,
		Planned.WiresThroughNodes.Num(),
		TidyCrossings(Planned),
		VerdictText
	);
}

bool FK2GraphFormatter::FFormatRun::HasNonCommentInScope() const
{
	for (UEdGraphNode* Node : Scope)
	{
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>()) { return true; }
	}
	return false;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ReplanAroundKeptSections(
	FTidySectionVerdicts& Verdicts, const int32 SectionCount
)
{
	const FString KeptDiagnostic = FString::Printf(
		TEXT("Tidy from Document: kept %d and pushed apart %d of %d subsection(s) in their authored place."),
		Verdicts.KeptSections,
		Verdicts.PushedSections,
		SectionCount
	);
	if (!HasNonCommentInScope())
	{
		FK2FormatResult KeptResult;
		KeptResult.Status = EK2FormatStatus::NoChanges;
		KeptResult.Message = TEXT("Every subsection already meets the Tidy checks; no graph state was changed.");
		KeptResult.Diagnostics.Add(KeptDiagnostic);
		KeptResult.Diagnostics.Append(Verdicts.Diagnostics);
		Result = KeptResult;
		return EStep::Finished;
	}
	TSet<UEdGraphNode*> RemainingScope;
	for (UEdGraphNode* Node : Scope)
	{
		if (Node != nullptr) { RemainingScope.Add(Node); }
	}
	FFormatRequest Replan = MakeRequest();
	Replan.Scope = &RemainingScope;
	Replan.TidyPinnedPositions = &Verdicts.Pinned;
	FK2FormatResult Replanned = FormatInternal(Replan);
	Replanned.Diagnostics.Insert(Verdicts.Diagnostics, 0);
	Replanned.Diagnostics.Insert(KeptDiagnostic, 0);
	Result = Replanned;
	return EStep::Finished;
}
