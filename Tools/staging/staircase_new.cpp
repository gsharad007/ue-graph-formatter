FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlaceEndNodesOnPinRows()
{
	if (bPreserveHumanLayout || !Style.bEndNodesOnPinRows) { return EStep::Continue; }
	for (UEdGraphNode* Source : StaircaseSources())
	{
		PlaceStaircase(*Source);
	}
	return EStep::Continue;
}

TArray<UEdGraphNode*> FK2GraphFormatter::FFormatRun::StaircaseSources() const
{
	TArray<UEdGraphNode*> Sources;
	for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
	{
		if (!AdapterNode.Node->IsA<UK2Node_Knot>() && FinalNodePositions.Contains(AdapterNode.Node))
		{
			Sources.Add(AdapterNode.Node);
		}
	}
	return Sources;
}

void FK2GraphFormatter::FFormatRun::PlaceStaircase(UEdGraphNode& Source)
{
	TOptional<TArray<FStaircaseGroup>> Groups = CollectStaircaseGroups(Source);
	if (!Groups.IsSet()) { return; }
	Groups->Sort([](const FStaircaseGroup& A, const FStaircaseGroup& B) { return A.Row < B.Row; });
	const TMap<UEdGraphNode*, FVector2D> Placed = StaircasePositions(Source, *Groups);
	if (IsStaircaseBlocked(Placed)) { return; }
	if (CVarEndNodeStepsSkipWireRows.GetValueOnAnyThread() != 0 && HasTerminalOnWireRow(Source, *Groups, Placed))
	{
		Result.Diagnostics.Add(FString::Printf(
			TEXT("Staircase: '%s' kept its column: a terminal would sit on another one's wire."), *Source.GetName()
		));
		return;
	}
	ApplyStaircase(Source, Placed);
	Result.Diagnostics.Add(FString::Printf(
		TEXT("Staircase: '%s' places %d terminal node(s) on their pin rows."), *Source.GetName(), Groups->Num()
	));
}

TOptional<TArray<FK2GraphFormatter::FFormatRun::FStaircaseGroup>> FK2GraphFormatter::FFormatRun::CollectStaircaseGroups(
	const UEdGraphNode& Source
) const
{
	const double SourceY = FinalNodePositions.FindChecked(&Source).Y;
	TArray<FStaircaseGroup> Groups;
	int32 Outputs = 0;
	for (const UEdGraphPin* Pin : Source.Pins)
	{
		if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsExecutionPin(*Pin) || Pin->LinkedTo.IsEmpty()) { continue; }
		++Outputs;
		if (AddStaircaseOutput(*Pin, Source, SourceY, Groups) == EStaircaseFit::DoesNotFit) { return {}; }
	}
	if (Outputs < 3 || Groups.Num() < 2) { return {}; }
	return Groups;
}

FK2GraphFormatter::FFormatRun::EStaircaseFit FK2GraphFormatter::FFormatRun::AddStaircaseOutput(
	const UEdGraphPin& Pin, const UEdGraphNode& Source, const double SourceY, TArray<FStaircaseGroup>& Groups
) const
{
	const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin);
	const TOptional<FStaircaseGroup> Terminal = FollowToTerminal(Pin, Source);
	if (PinRecord == nullptr || !Terminal.IsSet()) { return EStaircaseFit::DoesNotFit; }
	FStaircaseGroup* Group =
		Groups.FindByPredicate([&Terminal](const FStaircaseGroup& Candidate) { return Candidate.Reader == Terminal->Reader; });
	if (Group == nullptr) { Group = &Groups.Add_GetRef(*Terminal); }
	else if (Group->Knot != Terminal->Knot) { return EStaircaseFit::DoesNotFit; }
	Group->Row = FMath::Min(Group->Row, SourceY + PinRecord->Offset.Y);
	return EStaircaseFit::Fits;
}

TOptional<FK2GraphFormatter::FFormatRun::FStaircaseGroup> FK2GraphFormatter::FFormatRun::FollowToTerminal(
	const UEdGraphPin& Pin, const UEdGraphNode& Source
) const
{
	const UEdGraphPin* Next = Pin.LinkedTo.Num() == 1 ? Pin.LinkedTo[0] : nullptr;
	UEdGraphNode* NextNode = Next != nullptr ? Next->GetOwningNodeUnchecked() : nullptr;
	if (NextNode == nullptr) { return {}; }
	UEdGraphNode* Knot = nullptr;
	if (UK2Node_Knot* AsKnot = Cast<UK2Node_Knot>(NextNode))
	{
		if (!IsOwnExecKnot(*AsKnot, Source)) { return {}; }
		Knot = AsKnot;
		Next = AsKnot->GetOutputPin()->LinkedTo[0];
		NextNode = Next->GetOwningNodeUnchecked();
	}
	const bool bPlaced = FinalNodePositions.Contains(NextNode) && PinRecords.Contains(Next);
	if (!bPlaced || !IsStaircaseTerminal(*NextNode, Source, Knot)) { return {}; }
	FStaircaseGroup Terminal;
	Terminal.Reader = NextNode;
	Terminal.ReaderPin = Next;
	Terminal.Knot = Knot;
	return Terminal;
}

bool FK2GraphFormatter::FFormatRun::IsOwnExecKnot(UK2Node_Knot& Knot, const UEdGraphNode& Source) const
{
	if (!AuthoredExecKnotReaders.Contains(&Knot)) { return false; }
	const UEdGraphPin* KnotOutput = Knot.GetOutputPin();
	if (KnotOutput == nullptr || KnotOutput->LinkedTo.Num() != 1 || KnotOutput->LinkedTo[0] == nullptr) { return false; }
	if (KnotOutput->LinkedTo[0]->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()) { return false; }
	return !Knot.GetInputPin()->LinkedTo.ContainsByPredicate(
		[&Source](const UEdGraphPin* Linked) { return Linked == nullptr || Linked->GetOwningNodeUnchecked() != &Source; }
	);
}

bool FK2GraphFormatter::FFormatRun::IsLinkedOnlyTo(
	const UEdGraphPin& Pin, const UEdGraphNode& Source, const UEdGraphNode* Knot
)
{
	for (const UEdGraphPin* Linked : Pin.LinkedTo)
	{
		const UEdGraphNode* Owner = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
		if (Owner != &Source && (Knot == nullptr || Owner != Knot)) { return false; }
	}
	return true;
}

bool FK2GraphFormatter::FFormatRun::IsStaircaseTerminal(
	const UEdGraphNode& Node, const UEdGraphNode& Source, const UEdGraphNode* Knot
)
{
	if (Node.IsA<UK2Node_Knot>() || Node.IsA<UEdGraphNode_Comment>()) { return false; }
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->LinkedTo.IsEmpty()) { continue; }
		if (Pin->Direction == EGPD_Output && IsExecutionPin(*Pin)) { return false; }
		if (Pin->Direction != EGPD_Input) { continue; }
		if (!IsExecutionPin(*Pin) || !IsLinkedOnlyTo(*Pin, Source, Knot)) { return false; }
	}
	return true;
}

double FK2GraphFormatter::FFormatRun::StaircaseSourceRight(const UEdGraphNode& Source) const
{
	return FinalNodePositions.FindChecked(&Source).X + PlannedNodeSizes.FindChecked(&Source).X;
}

TMap<UEdGraphNode*, FVector2D> FK2GraphFormatter::FFormatRun::StaircasePositions(
	const UEdGraphNode& Source, const TConstArrayView<FStaircaseGroup> Groups
) const
{
	const double SourceRight = StaircaseSourceRight(Source);
	const bool bAnyKnot = Groups.ContainsByPredicate([](const FStaircaseGroup& Group) { return Group.Knot != nullptr; });
	const double KnotX = FMath::RoundToDouble(SourceRight + LayoutCellSize - RerouteKnotWidth * 0.5);
	const double FirstX = FMath::CeilToDouble((SourceRight + LayoutCellSize * (bAnyKnot ? 2.0 : 1.0)) / GridSize) * GridSize;
	TMap<UEdGraphNode*, FVector2D> Placed;
	TArray<FBox2D> ReaderBoxes;
	for (const FStaircaseGroup& Group : Groups)
	{
		const FVector2D Size = PlannedNodeSizes.FindChecked(Group.Reader);
		const double Y = FMath::RoundToDouble(Group.Row - PinRecords.FindChecked(Group.ReaderPin).Offset.Y);
		const double X = FirstFreeStaircaseX(FirstX, Y, Size, ReaderBoxes);
		ReaderBoxes.Add(FBox2D(FVector2D(X, Y), FVector2D(X, Y) + Size));
		Placed.Add(Group.Reader, FVector2D(X, Y));
		if (Group.Knot != nullptr)
		{
			Placed.Add(Group.Knot, FVector2D(KnotX, FMath::RoundToDouble(Group.Row - RerouteKnotHeight * 0.5)));
		}
	}
	return Placed;
}

double FK2GraphFormatter::FFormatRun::FirstFreeStaircaseX(
	double X, const double Y, const FVector2D& Size, const TConstArrayView<FBox2D> ReaderBoxes
) const
{
	const double StepGap = 3.0 * GridSize;
	for (bool bMoved = true; bMoved;)
	{
		bMoved = false;
		const FBox2D Box(FVector2D(X, Y), FVector2D(X, Y) + Size);
		for (const FBox2D& Other : ReaderBoxes)
		{
			const bool bTooClose = Box.Min.X < Other.Max.X + StepGap && Other.Min.X < Box.Max.X + StepGap
								&& Box.Min.Y < Other.Max.Y + GridSize && Other.Min.Y < Box.Max.Y + GridSize;
			if (!bTooClose) { continue; }
			X = FMath::CeilToDouble((Other.Max.X + StepGap) / GridSize) * GridSize;
			bMoved = true;
		}
	}
	return X;
}

bool FK2GraphFormatter::FFormatRun::OverlapsUnplacedNode(
	const FBox2D& Box, const TMap<UEdGraphNode*, FVector2D>& Placed
) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Other : FinalNodePositions)
	{
		const FVector2D* OtherSize = Other.Key != nullptr ? PlannedNodeSizes.Find(Other.Key) : nullptr;
		if (OtherSize == nullptr || Placed.Contains(Other.Key) || Other.Key->IsA<UEdGraphNode_Comment>()) { continue; }
		if (MakeNodeBox(Other.Value, *OtherSize).Intersect(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::OverlapsStationaryNode(const FBox2D& Box) const
{
	for (const TPair<const UEdGraphNode*, FBox2D>& Stationary : StationaryNodes)
	{
		if (Stationary.Value.Intersect(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::IsStaircaseBlocked(const TMap<UEdGraphNode*, FVector2D>& Placed) const
{
	for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
	{
		const FBox2D Box = MakeNodeBox(Move.Value, PlannedNodeSizes.FindChecked(Move.Key));
		if (OverlapsUnplacedNode(Box, Placed) || OverlapsStationaryNode(Box)) { return true; }
	}
	return false;
}

bool FK2GraphFormatter::FFormatRun::HasTerminalOnWireRow(
	const UEdGraphNode& Source, const TConstArrayView<FStaircaseGroup> Groups, const TMap<UEdGraphNode*, FVector2D>& Placed
) const
{
	const double SourceRight = StaircaseSourceRight(Source);
	for (const FStaircaseGroup& Group : Groups)
	{
		const double ReaderX = Placed.FindChecked(Group.Reader).X;
		for (const FStaircaseGroup& Other : Groups)
		{
			if (Other.Reader == Group.Reader) { continue; }
			const FBox2D Box = MakeNodeBox(Placed.FindChecked(Other.Reader), PlannedNodeSizes.FindChecked(Other.Reader));
			const bool bAcrossWire = Box.Min.X < ReaderX && Box.Max.X > SourceRight;
			if (bAcrossWire && Box.Min.Y < Group.Row && Box.Max.Y > Group.Row) { return true; }
		}
	}
	return false;
}

void FK2GraphFormatter::FFormatRun::ApplyStaircase(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed)
{
	for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
	{
		MoveStaircaseNode(*Move.Key, Move.Value);
	}
	ForgetStaircaseRoutes(Source, Placed);
}

void FK2GraphFormatter::FFormatRun::MoveStaircaseNode(UEdGraphNode& Node, const FVector2D& Position)
{
	FVector2D& Current = FinalNodePositions.FindChecked(&Node);
	if (const int32* PlannedIndex = PlannedNodeIndices.Find(&Node))
	{
		PlannedNodes[*PlannedIndex].Position += Position - Current;
	}
	Current = Position;
	if (Node.IsA<UK2Node_Knot>()) { MergeExecKnots.Add(&Node); }
}

void FK2GraphFormatter::FFormatRun::ForgetStaircaseRoutes(UEdGraphNode& Source, const TMap<UEdGraphNode*, FVector2D>& Placed)
{
	const FString SourcePrefix = FString::Printf(TEXT("E:%s/"), *NodeRecords[*NodeRecordIndices.Find(&Source)].Key);
	for (auto Route = ExecutionRouteWaypoints.CreateIterator(); Route; ++Route)
	{
		if (Route.Key().StartsWith(SourcePrefix)) { Route.RemoveCurrent(); }
	}
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const UEdGraphNode* Owner = Edge.OutputPin->GetOwningNodeUnchecked();
		if (Owner != &Source && !Placed.Contains(Owner)) { continue; }
		ExecutionRouteWaypoints.Remove(Edge.Key);
		if (Edge.bExecution) { StaircaseExecEdgeKeys.Add(Edge.Key); }
	}
}
