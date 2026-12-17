// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
FK2GraphFormatter::FFormatRun::FFormatRun(const FFormatRequest& Request)
	: GraphEditor(Request.GraphEditor)
	, Graph(*Request.Graph)
	, Geometry(*Request.Geometry)
	, Scope(*Request.Scope)
	, WireRouting(Request.WireRouting)
	, AbsorbedMembers(*Request.AbsorbedMembers)
	, MembershipPass(Request.MembershipPass)
	, TidyPinnedPositions(Request.TidyPinnedPositions)
	, RequestedStyle(*Request.Style)
	, TransactionOwner(Request.TransactionOwner)
{
}

FK2FormatResult FK2GraphFormatter::FFormatRun::Execute()
{
	static constexpr FStep Steps[] = {
		&FFormatRun::PrepareStyle,
		&FFormatRun::CheckFormatPreconditions,
		&FFormatRun::RememberSelection,
		&FFormatRun::CollectGeneratedRouteKeys,
		&FFormatRun::ValidateGeneratedRoutes,
		&FFormatRun::AddSharedLaneTaps,
		&FFormatRun::BuildNodeRecords,
		&FFormatRun::BuildLayoutNodes,
		&FFormatRun::BuildCommentGroups,
		&FFormatRun::BuildEdgeRecords,
		&FFormatRun::AttachGeneratedRoutes,
		&FFormatRun::CollectAuthoredLaneChains,
		&FFormatRun::CollectAuthoredExecKnots,
		&FFormatRun::AddLayoutEdges,
		&FFormatRun::CollectBoundaryEdges,
		&FFormatRun::CollectOutsideEdges,
		&FFormatRun::CollectGeneratedRouteEdges,
		&FFormatRun::BuildReadabilityNodeRecords,
		&FFormatRun::BuildLayoutSettings,
		&FFormatRun::PlanLayout,
		&FFormatRun::CollectCoreRouteWaypoints,
		&FFormatRun::ChooseLayoutAnchor,
		&FFormatRun::JoinTidyLoneNodes,
		&FFormatRun::ComputeTidyOffsets,
		&FFormatRun::PlaceLayoutNodes,
		&FFormatRun::CollectFixedObstacles,
		&FFormatRun::OrderComponents,
		&FFormatRun::PlaceTidyKnotNets,
		&FFormatRun::FindTidyStarts,
		&FFormatRun::FindPinnedComponents,
		&FFormatRun::ResolveComponentCollisions,
		&FFormatRun::ApplyComponentShifts,
		&FFormatRun::AlignPreservedReroutes,
		&FFormatRun::PlaceLaneChainKnots,
		&FFormatRun::PlaceExecKnots,
		&FFormatRun::PlaceEndNodesOnPinRows,
		&FFormatRun::PlaceKnotNets,
		&FFormatRun::SeparateCommentFrames,
		&FFormatRun::PlanGeneratedKnots,
		&FFormatRun::CollectCandidatePositions,
		&FFormatRun::ApplyTidyPins,
		&FFormatRun::DecideTidySections,
		&FFormatRun::MeasureCandidate,
		&FFormatRun::ReportCandidateAnalysis,
		&FFormatRun::ReportPrimaryRegression,
		&FFormatRun::TryConservativeFallback,
		&FFormatRun::RejectUnsafeLayout,
		&FFormatRun::CollectNodeChanges,
		&FFormatRun::CollectAffectedComments,
		&FFormatRun::BuildCommentRecords,
		&FFormatRun::PlanCommentBounds,
		&FFormatRun::SplitComments,
		&FFormatRun::CollectCommentChanges,
		&FFormatRun::GrowCommentsAroundEnclosed,
		&FFormatRun::RepeatForAbsorbedMembers,
		&FFormatRun::ReportCommentGrowth,
		&FFormatRun::RecollectCommentChanges,
		&FFormatRun::ReportEnclosedNonMembers,
		&FFormatRun::PrepareRouting,
		&FFormatRun::PlanRoutedLayout,
		&FFormatRun::StopWhenUnchanged,
		&FFormatRun::ScoreResult,
		&FFormatRun::BeginTransaction,
		&FFormatRun::ApplyNodeAndCommentMoves,
		&FFormatRun::ApplyCommentSplits,
		&FFormatRun::ApplyReroutes,
		&FFormatRun::RollBackFailedReroutes,
		&FFormatRun::ScoreAppliedLayout,
		&FFormatRun::FinishWhenUnmodified,
		&FFormatRun::ClearCommentMetadata,
		&FFormatRun::MarkGraphModified,
		&FFormatRun::ReportOutcome,
	};
	for (const FStep Step : Steps)
	{
		if ((this->*Step)() == EStep::Finished) { break; }
	}
	return MoveTemp(Result);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PrepareStyle()
{
	bTidyKeptDecided = TidyPinnedPositions != nullptr;
	bTidyFromDocument = LoadedStyle.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout
					 && LoadedStyle.bPreserveRebuildsEachGroup;
	if (bTidyFromDocument) { LoadedStyle.LayoutMode = EGraphFormatterK2LayoutMode::FullReflow; }
	Style.ApplyTo(*StyleSettings);
	Result.Diagnostics.Append(Style.Diagnostics);
	if (bTidyFromDocument)
	{
		Result.Diagnostics.Add(TEXT("Tidy from Document: subsections keep their authored place."));
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CheckFormatPreconditions()
{
	if (!Style.bIsValid)
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = FString::Printf(
			TEXT("The .graph-format style at %s is invalid; no graph state was changed."), *Style.SourcePath
		);
		return EStep::Finished;
	}
	if (Style.bDisableFormat)
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.Message = FString::Printf(
			TEXT("Formatting is disabled for this asset by %s; no graph state was changed."), *Style.SourcePath
		);
		return EStep::Finished;
	}
	if (!CanFormat(Graph, Scope))
	{
		Result.Status = EK2FormatStatus::UnsupportedGraph;
		Result.Message = TEXT("The semantic formatter supports K2 graphs whose selected non-comment nodes are UK2Nodes.");
		return EStep::Finished;
	}
	if (!Geometry.IsReady())
	{
		Result.Status = EK2FormatStatus::InvalidGeometry;
		Result.Message = Geometry.ShouldRetry()
						   ? TEXT("Graph geometry is not ready; retry after the graph panel receives a Slate tick.")
						   : TEXT("Graph geometry could not be captured safely.");
		for (const FGraphGeometryDiagnostic& Diagnostic : Geometry.Diagnostics)
		{
			Result.Diagnostics.Add(Diagnostic.ToString());
		}
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::RememberSelection()
{
	if (GraphEditor != nullptr)
	{
		for (UObject* SelectedObject : GraphEditor->GetSelectedNodes())
		{
			if (UEdGraphNode* SelectedNode = Cast<UEdGraphNode>(SelectedObject))
			{
				OriginalSelection.Add(SelectedNode);
			}
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectGeneratedRouteKeys()
{
	TSet<FString> GeneratedRouteKeySet;
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (!FK2RerouteRouter::IsGeneratedRerouteNode(GraphNode)) { continue; }
		if (TOptional<FString> LogicalEdgeKey = FK2RerouteRouter::GeneratedRouteKeyOf(GraphNode))
		{
			GeneratedRouteKeySet.Add(MoveTemp(*LogicalEdgeKey));
		}
		else
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored malformed generated reroute marker on '%s'."), *GraphNode->GetName())
			);
		}
	}
	GeneratedRouteKeys = GeneratedRouteKeySet.Array();
	GeneratedRouteKeys.Sort();
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::ValidateGeneratedRoutes()
{
	for (const FString& LogicalEdgeKey : GeneratedRouteKeys)
	{
		TValueOrError<FAcceptedGeneratedRoute, FString> Validated = ValidateGeneratedRoute(Graph, LogicalEdgeKey);
		if (Validated.HasError())
		{
			Result.Diagnostics.Add(Validated.StealError());
			continue;
		}
		FAcceptedGeneratedRoute Accepted = Validated.StealValue();
		ValidatedGeneratedKnots.Append(Accepted.Route.Knots);
		ValidatedGeneratedRoutes.Add(MoveTemp(Accepted.Key), MoveTemp(Accepted.Route));
	}
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
bool IsDirectDataReader(const UEdGraphPin* Reader)
{
	const UEdGraphNode* ReaderNode = Reader != nullptr ? Reader->GetOwningNodeUnchecked() : nullptr;
	return ReaderNode != nullptr && !ReaderNode->IsA<UK2Node_Knot>() && Reader->Direction == EGPD_Input
		&& Reader->LinkedTo.Num() == 1 && !IsExecutionPin(*Reader);
}

[[nodiscard]]
FValidatedGeneratedRoute TapRouteAlong(
	const FString& TrunkKey, const FValidatedGeneratedRoute& Trunk, UEdGraphPin& Reader, const int32 KnotIndex
)
{
	FValidatedGeneratedRoute Tap;
	Tap.OutputPin = Trunk.OutputPin;
	Tap.InputPin = &Reader;
	Tap.Knots.Append(Trunk.Knots.GetData(), KnotIndex + 1);
	Tap.Waypoints.Append(Trunk.Waypoints.GetData(), KnotIndex + 1);
	Tap.TapOfKey = TrunkKey;
	return Tap;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::AddSharedLaneTaps()
{
	FRoutePairs TapRoutes;
	for (const TPair<FString, FValidatedGeneratedRoute>& Trunk : ValidatedGeneratedRoutes)
	{
		if (IsExecutionPin(*Trunk.Value.OutputPin)) { continue; }
		for (int32 KnotIndex = 0; KnotIndex < Trunk.Value.Knots.Num(); ++KnotIndex)
		{
			CollectKnotTaps(Trunk.Key, Trunk.Value, KnotIndex, TapRoutes);
		}
	}
	for (TPair<FString, FValidatedGeneratedRoute>& Tap : TapRoutes)
	{
		if (!ValidatedGeneratedRoutes.Contains(Tap.Key)) { ValidatedGeneratedRoutes.Add(Tap.Key, MoveTemp(Tap.Value)); }
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::CollectKnotTaps(
	const FString& TrunkKey, const FValidatedGeneratedRoute& Trunk, const int32 KnotIndex, FRoutePairs& TapRoutes
)
{
	const TArray<FString> TapKeys = FK2RerouteRouter::GetGeneratedTapKeys(Trunk.Knots[KnotIndex]);
	if (TapKeys.IsEmpty()) { return; }
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Trunk.Knots[KnotIndex]);
	int32 FoundTaps = 0;
	for (UEdGraphPin* Reader : Knot->GetOutputPin()->LinkedTo)
	{
		const TOptional<FString> TapKey = DataTapKey(*Trunk.OutputPin, Reader);
		if (!TapKey.IsSet() || !TapKeys.Contains(*TapKey)) { continue; }
		++FoundTaps;
		TapRoutes.Emplace(*TapKey, TapRouteAlong(TrunkKey, Trunk, *Reader, KnotIndex));
	}
	if (FoundTaps == TapKeys.Num()) { return; }
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Ignored %d stale shared-lane tap(s) on '%s'."), TapKeys.Num() - FoundTaps, *TrunkKey)
	);
}

TOptional<FString> FK2GraphFormatter::FFormatRun::DataTapKey(const UEdGraphPin& SourcePin, const UEdGraphPin* Reader) const
{
	if (!IsDirectDataReader(Reader)) { return {}; }
	const UEdGraphNode& ReaderNode = *Reader->GetOwningNodeUnchecked();
	const int32 ReaderPinIndex = FindNodePinIndex(ReaderNode, *Reader);
	if (ReaderPinIndex == INDEX_NONE) { return {}; }
	const UEdGraphNode& SourceNode = *SourcePin.GetOwningNodeUnchecked();
	return FString::Printf(
		TEXT("D:%s/%s->%s/%s"),
		*MakeStableNodeKey(Graph, SourceNode),
		*MakeStablePinKey(SourcePin, FindNodePinIndex(SourceNode, SourcePin)),
		*MakeStableNodeKey(Graph, ReaderNode),
		*MakeStablePinKey(*Reader, ReaderPinIndex)
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildNodeRecords()
{
	NodeRecords.Reserve(Scope.Num());
	for (UEdGraphNode* Node : Scope)
	{
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>() && !ValidatedGeneratedKnots.Contains(Node))
		{
			FAdapterNodeRecord& Record = NodeRecords.AddDefaulted_GetRef();
			Record.Node = Node;
			Record.Key = MakeStableNodeKey(Graph, *Node);
			Record.OriginalPosition = FVector2D(static_cast<double>(Node->NodePosX), static_cast<double>(Node->NodePosY));
			Record.Size = ResolveNodeSize(*Node, Geometry);
		}
	}
	NodeRecords.Sort([](const FAdapterNodeRecord& Left, const FAdapterNodeRecord& Right) { return Left.Key < Right.Key; });
	if (NodeRecords.IsEmpty())
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.Message = TEXT("The selection contains no semantic K2 nodes to format.");
		return EStep::Finished;
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildLayoutNodes()
{
	LayoutSnapshot.Nodes.Reserve(NodeRecords.Num());
	for (int32 NodeIndex = 0; NodeIndex < NodeRecords.Num(); ++NodeIndex)
	{
		AddLayoutNode(NodeIndex);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::AddLayoutNode(const int32 NodeIndex)
{
	const FAdapterNodeRecord& AdapterNode = NodeRecords[NodeIndex];
	NodeRecordIndices.Add(AdapterNode.Node, NodeIndex);
	NodesByKey.Add(AdapterNode.Key, AdapterNode.Node);
	K2Layout::FNodeSnapshot& LayoutNode = LayoutSnapshot.Nodes.AddDefaulted_GetRef();
	LayoutNode.Key = K2Layout::FNodeKey(AdapterNode.Key);
	LayoutNode.Size = AdapterNode.Size;
	LayoutNode.OriginalPosition = AdapterNode.OriginalPosition;
	LayoutNode.bHasOriginalPosition = true;
	LayoutNode.bIsPure = IsLayoutPure(AdapterNode);
	AssignEntryIdentity(AdapterNode, LayoutNode);
	AddLayoutPorts(AdapterNode, LayoutNode);
}

bool FK2GraphFormatter::FFormatRun::IsLayoutPure(const FAdapterNodeRecord& AdapterNode) const
{
	const FNodePinSummary Pins = SummarizePins(*AdapterNode.Node);
	const bool bPureWithoutExecution = CastChecked<UK2Node>(AdapterNode.Node)->IsNodePure() && !Pins.bHasExecutionPin;
	const bool bUnwiredExecProvider = !Pins.bHasLinkedExecutionPin && Pins.bHasLinkedDataOutput
								   && !AdapterNode.Node->IsA<UK2Node_Knot>()
								   && Style.LayoutMode != EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	return bPureWithoutExecution || bUnwiredExecProvider;
}

void FK2GraphFormatter::FFormatRun::AssignEntryIdentity(const FAdapterNodeRecord& AdapterNode, K2Layout::FNodeSnapshot& LayoutNode) const
{
	const bool bNeedsEntry = Style.bLifecycleEventGroupOrder || !LayoutNode.bIsPure;
	if (!bNeedsEntry || HasLinkedExecutionInput(*AdapterNode.Node)) { return; }
	const FEntryIdentity Entry = ClassifyEntry(*CastChecked<UK2Node>(AdapterNode.Node), Graph);
	LayoutNode.EntryName = Entry.Name;
	if (Style.bLifecycleEventGroupOrder)
	{
		LayoutNode.SubsectionPriority = Style.ResolveEntryPriority(Entry.Kind, Entry.Name);
	}
}

void FK2GraphFormatter::FFormatRun::AddLayoutPorts(const FAdapterNodeRecord& AdapterNode, K2Layout::FNodeSnapshot& LayoutNode)
{
	LayoutNode.Ports.Reserve(AdapterNode.Node->Pins.Num());
	FPinOrdinals Ordinals;
	const UEdGraphPin* SpineOutput = FindSpineExecutionOutput(*AdapterNode.Node);
	for (int32 PinIndex = 0; PinIndex < AdapterNode.Node->Pins.Num(); ++PinIndex)
	{
		UEdGraphPin* Pin = AdapterNode.Node->Pins[PinIndex];
		if (!IsInputOrOutputPin(Pin)) { continue; }
		const FAdapterPinRecord PinRecord = MakePinRecord(AdapterNode, *Pin, Ordinals.Assign(*Pin, PinIndex), SpineOutput);
		PinRecords.Add(Pin, PinRecord);
		LayoutNode.Ports.Add(MakeLayoutPort(PinRecord, *Pin));
	}
}

FAdapterPinRecord FK2GraphFormatter::FFormatRun::MakePinRecord(
	const FAdapterNodeRecord& AdapterNode, const UEdGraphPin& Pin, const FPinOrder& Order, const UEdGraphPin* SpineOutput
) const
{
	FAdapterPinRecord PinRecord;
	PinRecord.Key = MakeStablePinKey(Pin, Order.PinIndex);
	PinRecord.Offset = ResolvePinOffset(Pin, Geometry, AdapterNode.Size, Order.Direction);
	PinRecord.SemanticOrder = Order.Direction;
	PinRecord.KindOrder = Order.Kind;
	PinRecord.bExecution = IsExecutionPin(Pin);
	PinRecord.bPreferredExecutionPort = IsSpineExecutionPin(Pin, SpineOutput);
	return PinRecord;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildCommentGroups()
{
	{
		TArray<const UEdGraphNode_Comment*> GroupComments;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get()))
			{
				GroupComments.Add(Comment);
			}
		}
		GroupComments.Sort([this](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
						   { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
		TSet<FString> CommentGuids;
		for (const UEdGraphNode_Comment* Comment : GroupComments)
		{
			CommentGuids.Add(Comment->NodeGuid.ToString(EGuidFormats::Digits));
		}
		TArray<FString> GroupKeys;
		TMap<FString, K2Layout::FCommentGroupSnapshot> GroupsByKey;
		for (const UEdGraphNode_Comment* Comment : GroupComments)
		{
			const FString Key = ResolveCommentGroupKey(*Comment, CommentGuids);
			if (!GroupsByKey.Contains(Key)) { GroupKeys.Add(Key); }
			K2Layout::FCommentGroupSnapshot& Group = GroupsByKey.FindOrAdd(Key);
			for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
			{
				if (IsCommentMember(*Comment, *AdapterNode.Node))
				{
					Group.Members.AddUnique(K2Layout::FNodeKey(AdapterNode.Key));
				}
			}
		}
		for (const FString& Key : GroupKeys)
		{
			K2Layout::FCommentGroupSnapshot& Group = GroupsByKey.FindChecked(Key);
			if (Group.Members.Num() > 1) { LayoutSnapshot.CommentGroups.Add(MoveTemp(Group)); }
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildEdgeRecords()
{
	for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
	{
		for (UEdGraphPin* OutputPin : AdapterNode.Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			const FAdapterPinRecord* OutputPinRecord = PinRecords.Find(OutputPin);
			if (OutputPinRecord == nullptr) { continue; }
			AddEdgeRecordsFrom(AdapterNode, *OutputPin, *OutputPinRecord);
		}
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::AddEdgeRecordsFrom(
	const FAdapterNodeRecord& AdapterNode, UEdGraphPin& OutputPin, const FAdapterPinRecord& OutputPinRecord
)
{
	const TMap<UEdGraphPin*, ELogicalPath> LogicalInputs = ResolveLogicalInputs(OutputPin, ValidatedGeneratedKnots);
	for (const TPair<UEdGraphPin*, ELogicalPath>& LogicalInput : LogicalInputs)
	{
		UEdGraphPin* InputPin = LogicalInput.Key;
		if (InputPin == nullptr || InputPin->Direction != EGPD_Input) { continue; }
		UEdGraphNode* InputNode = InputPin->GetOwningNodeUnchecked();
		const int32* InputNodeIndex = NodeRecordIndices.Find(InputNode);
		const FAdapterPinRecord* InputPinRecord = PinRecords.Find(InputPin);
		if (InputNodeIndex == nullptr || InputPinRecord == nullptr) { continue; }
		if (OutputPinRecord.bExecution != InputPinRecord->bExecution)
		{
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Skipped invalid exec/data link from '%s' to '%s'."),
					*AdapterNode.Node->GetName(),
					*InputNode->GetName()
				)
			);
			continue;
		}
		const FEdgeRecordEnd Output{ &AdapterNode, &OutputPin, &OutputPinRecord };
		const FEdgeRecordEnd Input{ &NodeRecords[*InputNodeIndex], InputPin, InputPinRecord };
		AddEdgeRecord(Output, Input, LogicalInput.Value);
	}
}

void FK2GraphFormatter::FFormatRun::AddEdgeRecord(const FEdgeRecordEnd& Output, const FEdgeRecordEnd& Input, const ELogicalPath Path)
{
	FAdapterEdgeRecord& Edge = EdgeRecords.AddDefaulted_GetRef();
	Edge.OutputPin = Output.Pin;
	Edge.InputPin = Input.Pin;
	Edge.bExecution = Output.PinRecord->bExecution;
	Edge.bExistingGeneratedRoute = Path == ELogicalPath::ThroughGeneratedRoute;
	Edge.BranchOrder = Edge.bExecution ? Output.PinRecord->KindOrder : INDEX_NONE;
	Edge.bPreferredAlignment = Edge.bExecution && Output.PinRecord->bPreferredExecutionPort
							&& Input.PinRecord->bPreferredExecutionPort;
	Edge.Key = FString::Printf(
		TEXT("%s:%s/%s->%s/%s"),
		Edge.bExecution ? TEXT("E") : TEXT("D"),
		*Output.Node->Key,
		*Output.PinRecord->Key,
		*Input.Node->Key,
		*Input.PinRecord->Key
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::AttachGeneratedRoutes()
{
	EdgeRecords.Sort([](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right) { return Left.Key < Right.Key; });
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (!Edge.bExistingGeneratedRoute) { continue; }
		const FValidatedGeneratedRoute* ExistingRoute = ValidatedGeneratedRoutes.Find(Edge.Key);
		if (ExistingRoute == nullptr || ExistingRoute->OutputPin != Edge.OutputPin
			|| ExistingRoute->InputPin != Edge.InputPin)
		{
			Edge.ExistingGeneratedKnots.Reset();
			Edge.ExistingRouteWaypoints.Reset();
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Could not validate the generated reroute chain for '%s'."), *Edge.Key)
			);
		}
		else
		{
			Edge.ExistingGeneratedKnots = ExistingRoute->Knots;
			Edge.ExistingRouteWaypoints = ExistingRoute->Waypoints;
			Edge.TapOfKey = ExistingRoute->TapOfKey;
		}
	}
	return EStep::Continue;
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectAuthoredLaneChains()
{
	if (Style.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout) { return EStep::Continue; }
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (!StartsAuthoredDataLane(Edge)) { continue; }
		TOptional<FAuthoredLaneChain> Chain = TraceAuthoredLaneChain(Edge);
		if (Chain.IsSet()) { RegisterAuthoredLaneChain(MoveTemp(*Chain)); }
	}
	RemoveLaneKnotsFromLayoutSnapshot();
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::StartsAuthoredDataLane(const FAdapterEdgeRecord& Edge) const
{
	const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* Head = Edge.InputPin->GetOwningNodeUnchecked();
	if (Edge.bExecution || Edge.bExistingGeneratedRoute || Source == nullptr || Head == nullptr) { return false; }
	return !Source->IsA<UK2Node_Knot>() && Head->IsA<UK2Node_Knot>() && !IsStackedInputSource(*Source);
}

TOptional<FAuthoredLaneChain> FK2GraphFormatter::FFormatRun::TraceAuthoredLaneChain(const FAdapterEdgeRecord& Edge) const
{
	FAuthoredLaneChain Chain;
	Chain.OutputPin = Edge.OutputPin;
	UEdGraphNode* Current = Edge.InputPin->GetOwningNodeUnchecked();
	while (Chain.InputPin == nullptr)
	{
		UEdGraphPin* Next = LaneChainKnotExit(Current, Chain);
		if (Next == nullptr) { return {}; }
		Chain.Knots.Add(Current);
		UEdGraphNode* NextNode = Next->GetOwningNodeUnchecked();
		if (NextNode->IsA<UK2Node_Knot>()) { Current = NextNode; }
		else
		{
			Chain.InputPin = Next;
		}
	}
	if (!HasRecordedDataReader(Chain)) { return {}; }
	Chain.Key = AuthoredLaneChainKey(Chain);
	return MoveTemp(Chain);
}

UEdGraphPin* FK2GraphFormatter::FFormatRun::LaneChainKnotExit(UEdGraphNode* Current, const FAuthoredLaneChain& Chain) const
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Current);
	const UEdGraphPin* KnotInput = Knot != nullptr ? Knot->GetInputPin() : nullptr;
	const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
	if (KnotInput == nullptr || KnotOutput == nullptr) { return nullptr; }
	const bool bUnclaimed = NodeRecordIndices.Contains(Current) && !AuthoredLaneKnots.Contains(Current)
						 && !Chain.Knots.Contains(Current);
	const bool bSingleDataLink = KnotInput->LinkedTo.Num() == 1 && KnotOutput->LinkedTo.Num() == 1
							  && !IsExecutionPin(*KnotInput);
	if (!bUnclaimed || !bSingleDataLink) { return nullptr; }
	UEdGraphPin* Next = KnotOutput->LinkedTo[0];
	if (Next == nullptr || Next->GetOwningNodeUnchecked() == nullptr) { return nullptr; }
	return Next;
}

bool FK2GraphFormatter::FFormatRun::HasRecordedDataReader(const FAuthoredLaneChain& Chain) const
{
	const UEdGraphNode* Reader = Chain.InputPin->GetOwningNodeUnchecked();
	const FAdapterPinRecord* ReaderPin = PinRecords.Find(Chain.InputPin);
	const bool bRecorded = NodeRecordIndices.Contains(Reader) && ReaderPin != nullptr
						&& PinRecords.Contains(Chain.OutputPin);
	return bRecorded && !ReaderPin->bExecution;
}

FString FK2GraphFormatter::FFormatRun::AuthoredLaneChainKey(const FAuthoredLaneChain& Chain) const
{
	const UEdGraphNode* Source = Chain.OutputPin->GetOwningNodeUnchecked();
	const UEdGraphNode* Reader = Chain.InputPin->GetOwningNodeUnchecked();
	return FString::Printf(
		TEXT("D:%s/%s->%s/%s"),
		*NodeRecords[NodeRecordIndices.FindChecked(Source)].Key,
		*PinRecords.FindChecked(Chain.OutputPin).Key,
		*NodeRecords[NodeRecordIndices.FindChecked(Reader)].Key,
		*PinRecords.FindChecked(Chain.InputPin).Key
	);
}

void FK2GraphFormatter::FFormatRun::RegisterAuthoredLaneChain(FAuthoredLaneChain Chain)
{
	AuthoredLaneChainByHead.Add(Chain.Knots[0], AuthoredLaneChains.Num());
	for (const UEdGraphNode* Knot : Chain.Knots)
	{
		AuthoredLaneKnots.Add(Knot);
	}
	AuthoredLaneChains.Add(MoveTemp(Chain));
}

namespace
{
template<typename TIsRemovedKey>
void RemoveKeysFromLayoutSnapshot(K2Layout::FGraphSnapshot& Snapshot, const TIsRemovedKey& IsRemovedKey)
{
	Snapshot.Nodes.RemoveAll([&IsRemovedKey](const K2Layout::FNodeSnapshot& Node)
							 { return IsRemovedKey(Node.Key.Value); });
	for (K2Layout::FCommentGroupSnapshot& Group : Snapshot.CommentGroups)
	{
		Group.Members.RemoveAll([&IsRemovedKey](const K2Layout::FNodeKey& Member) { return IsRemovedKey(Member.Value); });
	}
	Snapshot.CommentGroups.RemoveAll([](const K2Layout::FCommentGroupSnapshot& Group) { return Group.Members.Num() < 2; });
}
} // namespace

void FK2GraphFormatter::FFormatRun::RemoveLaneKnotsFromLayoutSnapshot()
{
	RemoveKeysFromLayoutSnapshot(LayoutSnapshot, [this](const FString& Key) { return IsLaneKnotKey(Key); });
}

bool FK2GraphFormatter::FFormatRun::IsLaneKnotKey(const FString& Key) const
{
	UEdGraphNode* const* Node = NodesByKey.Find(Key);
	return Node != nullptr && AuthoredLaneKnots.Contains(*Node);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectAuthoredExecKnots()
{
	if (Style.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout) { return EStep::Continue; }
	for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
	{
		const UK2Node_Knot* First = Cast<UK2Node_Knot>(AdapterNode.Node);
		if (!IsAuthoredExecKnotStart(First)) { continue; }
		if (UEdGraphPin* Reader = ExecKnotChainReader(*First)) { AuthoredExecKnotReaders.Add(First, Reader); }
	}
	RemoveKeysFromLayoutSnapshot(LayoutSnapshot, [this](const FString& Key) { return IsExecKnotReaderKey(Key); });
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::IsAuthoredExecKnotStart(const UK2Node_Knot* First) const
{
	return First != nullptr && !ValidatedGeneratedKnots.Contains(First) && First->GetInputPin() != nullptr
		&& IsExecutionPin(*First->GetInputPin());
}

UEdGraphPin* FK2GraphFormatter::FFormatRun::ExecKnotChainReader(const UK2Node_Knot& First) const
{
	TArray<const UEdGraphNode*> Path;
	const UEdGraphNode* Current = &First;
	for (int32 Step = 0; Step <= NodeRecords.Num(); ++Step)
	{
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Current);
		UEdGraphPin* Next = SoleRecordedKnotExit(Knot, Path);
		if (Next == nullptr) { return nullptr; }
		Path.Add(Knot);
		const UEdGraphNode* NextNode = Next->GetOwningNodeUnchecked();
		if (NextNode == nullptr || !NextNode->IsA<UK2Node_Knot>())
		{
			return IsRecordedReaderPin(*Next) ? Next : nullptr;
		}
		Current = NextNode;
	}
	return nullptr;
}

UEdGraphPin* FK2GraphFormatter::FFormatRun::SoleRecordedKnotExit(
	const UK2Node_Knot* Knot, const TArray<const UEdGraphNode*>& Path
) const
{
	const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
	if (Knot == nullptr || KnotOutput == nullptr || KnotOutput->LinkedTo.Num() != 1 || KnotOutput->LinkedTo[0] == nullptr
		|| Path.Contains(Knot) || ValidatedGeneratedKnots.Contains(Knot) || !NodeRecordIndices.Contains(Knot))
	{
		return nullptr;
	}
	return KnotOutput->LinkedTo[0];
}

bool FK2GraphFormatter::FFormatRun::IsRecordedReaderPin(const UEdGraphPin& Pin) const
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	return Node != nullptr && NodeRecordIndices.Contains(Node) && PinRecords.Contains(&Pin);
}

bool FK2GraphFormatter::FFormatRun::IsExecKnotReaderKey(const FString& Key) const
{
	UEdGraphNode* const* Node = NodesByKey.Find(Key);
	return Node != nullptr && AuthoredExecKnotReaders.Contains(*Node);
}

namespace
{
[[nodiscard]]
K2Layout::FPortReference PortReferenceOf(const FAdapterNodeRecord& Node, const FAdapterPinRecord& Pin)
{ return { K2Layout::FNodeKey(Node.Key), K2Layout::FPortKey(Pin.Key) }; }
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::AddLayoutEdges()
{
	TSet<FString> LogicalExecutionKeys;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		if (IsHiddenLaneSource(Edge)) { continue; }
		const FLogicalLayoutEdge Logical = LogicalLayoutEdgeOf(Edge);
		if (Logical.bThroughExecKnot && LogicalExecutionKeys.Contains(Logical.Key)) { continue; }
		if (Edge.bExecution) { LogicalExecutionKeys.Add(Logical.Key); }
		AddLogicalLayoutEdge(Edge, Logical);
	}
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::IsHiddenLaneSource(const FAdapterEdgeRecord& Edge) const
{
	const UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	return AuthoredLaneKnots.Contains(OutputNode) || AuthoredExecKnotReaders.Contains(OutputNode);
}

FLogicalLayoutEdge FK2GraphFormatter::FFormatRun::LogicalLayoutEdgeOf(const FAdapterEdgeRecord& Edge) const
{
	FLogicalLayoutEdge Logical{ Edge.InputPin, Edge.Key };
	if (const int32* ChainIndex = AuthoredLaneChainByHead.Find(Edge.InputPin->GetOwningNodeUnchecked()))
	{
		const FAuthoredLaneChain& Chain = AuthoredLaneChains[*ChainIndex];
		Logical = { Chain.InputPin, Chain.Key };
	}
	if (UEdGraphPin* const* Reader = AuthoredExecKnotReaders.Find(Logical.InputPin->GetOwningNodeUnchecked()))
	{
		Logical = { *Reader, ExecKnotEdgeKey(*Edge.OutputPin, **Reader), true };
	}
	return Logical;
}

const FAdapterNodeRecord& FK2GraphFormatter::FFormatRun::NodeRecordOfPin(const UEdGraphPin& Pin) const
{ return NodeRecords[NodeRecordIndices.FindChecked(Pin.GetOwningNodeUnchecked())]; }

FString FK2GraphFormatter::FFormatRun::ExecKnotEdgeKey(const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin) const
{
	return FString::Printf(
		TEXT("E:%s/%s->%s/%s"),
		*NodeRecordOfPin(OutputPin).Key,
		*PinRecords.FindChecked(&OutputPin).Key,
		*NodeRecordOfPin(InputPin).Key,
		*PinRecords.FindChecked(&InputPin).Key
	);
}

void FK2GraphFormatter::FFormatRun::AddLogicalLayoutEdge(const FAdapterEdgeRecord& Edge, const FLogicalLayoutEdge& Logical)
{
	const FAdapterPinRecord& OutputPinRecord = PinRecords.FindChecked(Edge.OutputPin);
	const FAdapterPinRecord& InputPinRecord = PinRecords.FindChecked(Logical.InputPin);
	const K2Layout::FPortReference Source = PortReferenceOf(NodeRecordOfPin(*Edge.OutputPin), OutputPinRecord);
	const K2Layout::FPortReference Target = PortReferenceOf(NodeRecordOfPin(*Logical.InputPin), InputPinRecord);
	if (!Edge.bExecution)
	{
		LayoutSnapshot.DataEdges.Add({ K2Layout::FEdgeKey(Logical.Key), Source, Target });
		return;
	}
	const bool bPreferredAlignment = Logical.bThroughExecKnot
									   ? OutputPinRecord.bPreferredExecutionPort && InputPinRecord.bPreferredExecutionPort
									   : Edge.bPreferredAlignment;
	LayoutSnapshot.ExecutionEdges.Add(
		{ K2Layout::FEdgeKey(Logical.Key), Source, Target, Edge.BranchOrder, bPreferredAlignment }
	);
}

namespace
{
[[nodiscard]]
FVector2D AuthoredPositionOf(const UEdGraphNode& Node)
{ return FVector2D(static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY)); }

[[nodiscard]]
UEdGraphNode* OwningNodeOf(const UEdGraphPin* Pin)
{ return Pin != nullptr ? Pin->GetOwningNodeUnchecked() : nullptr; }

[[nodiscard]]
bool IsDirectedPin(const UEdGraphPin* Pin)
{ return Pin != nullptr && (Pin->Direction == EGPD_Input || Pin->Direction == EGPD_Output); }

[[nodiscard]]
bool IsOutputToInput(const UEdGraphPin* OutputPin, const UEdGraphPin* InputPin)
{
	return OutputPin != nullptr && InputPin != nullptr && OutputPin->Direction == EGPD_Output
		&& InputPin->Direction == EGPD_Input;
}

[[nodiscard]]
FAdapterEdgeRecord ReadabilityEdgeBetween(UEdGraphPin& OutputPin, UEdGraphPin& InputPin, const FPinRecordPair& Records)
{
	FAdapterEdgeRecord Edge;
	Edge.OutputPin = &OutputPin;
	Edge.InputPin = &InputPin;
	Edge.bExecution = Records.AreBothExecution();
	Edge.BranchOrder = Edge.bExecution ? Records.Output->KindOrder : INDEX_NONE;
	return Edge;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectBoundaryEdges()
{
	for (const FAdapterNodeRecord& ScopeNode : NodeRecords)
	{
		for (UEdGraphPin* ScopePin : ScopeNode.Node->Pins)
		{
			if (!IsDirectedPin(ScopePin)) { continue; }
			for (UEdGraphPin* LinkedPin : ScopePin->LinkedTo)
			{
				AddBoundaryEdge(*ScopePin, LinkedPin);
			}
		}
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::AddBoundaryEdge(UEdGraphPin& ScopePin, UEdGraphPin* LinkedPin)
{
	UEdGraphNode* OutsideNode = OutsideNodeOf(LinkedPin);
	if (OutsideNode == nullptr) { return; }
	UEdGraphPin* OutputPin = ScopePin.Direction == EGPD_Output ? &ScopePin : LinkedPin;
	UEdGraphPin* InputPin = ScopePin.Direction == EGPD_Input ? &ScopePin : LinkedPin;
	if (!IsOutputToInput(OutputPin, InputPin)) { return; }
	const TOptional<FPinRecordPair> Records = EnsurePinRecordPair(*OutputPin, *InputPin);
	if (!Records.IsSet() || !Records->HaveSameKind()) { return; }
	FAdapterEdgeRecord Edge = ReadabilityEdgeBetween(*OutputPin, *InputPin, *Records);
	Edge.bPreferredAlignment = Edge.bExecution;
	Edge.Key = PhysicalEdgeKey(*OutputPin, *InputPin, *Records);
	if (ReadabilityEdgeKeys.Contains(Edge.Key)) { return; }
	ReadabilityEdgeKeys.Add(Edge.Key);
	ReadabilityEdgeRecords.Add(MoveTemp(Edge));
	StationaryReadabilityPositions.Add(OutsideNode, AuthoredPositionOf(*OutsideNode));
}

UEdGraphNode* FK2GraphFormatter::FFormatRun::OutsideNodeOf(const UEdGraphPin* LinkedPin) const
{
	UEdGraphNode* Node = OwningNodeOf(LinkedPin);
	if (Node == nullptr || Node->GetGraph() != &Graph || NodeRecordIndices.Contains(Node)
		|| ValidatedGeneratedKnots.Contains(Node))
	{
		return nullptr;
	}
	return Node;
}

TOptional<FPinRecordPair> FK2GraphFormatter::FFormatRun::EnsurePinRecordPair(UEdGraphPin& OutputPin, UEdGraphPin& InputPin)
{
	if (EnsurePinRecord(OutputPin) == nullptr || EnsurePinRecord(InputPin) == nullptr) { return {}; }
	const FAdapterPinRecord* Output = PinRecords.Find(&OutputPin);
	const FAdapterPinRecord* Input = PinRecords.Find(&InputPin);
	if (Output == nullptr || Input == nullptr) { return {}; }
	return FPinRecordPair{ Output, Input };
}

FString FK2GraphFormatter::FFormatRun::PhysicalEdgeKey(
	const UEdGraphPin& OutputPin, const UEdGraphPin& InputPin, const FPinRecordPair& Records
) const
{
	return FString::Printf(
		TEXT("%s:%s/%s->%s/%s"),
		Records.AreBothExecution() ? TEXT("E") : TEXT("D"),
		*MakeStableNodeKey(Graph, *OutputPin.GetOwningNodeUnchecked()),
		*Records.Output->Key,
		*MakeStableNodeKey(Graph, *InputPin.GetOwningNodeUnchecked()),
		*Records.Input->Key
	);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectOutsideEdges()
{
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* OutputNode = GraphNodePointer.Get();
		if (!IsReadabilityWireNode(OutputNode)) { continue; }
		for (UEdGraphPin* OutputPin : OutputNode->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (UEdGraphPin* InputPin : OutputPin->LinkedTo)
			{
				AddOutsideEdge(*OutputPin, InputPin);
			}
		}
	}
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::IsReadabilityWireNode(const UEdGraphNode* Node) const
{ return Node != nullptr && !Node->IsA<UEdGraphNode_Comment>() && !ValidatedGeneratedKnots.Contains(Node); }

bool FK2GraphFormatter::FFormatRun::IsReadabilityInput(const UEdGraphPin* InputPin) const
{
	const UEdGraphNode* InputNode = OwningNodeOf(InputPin);
	return InputPin != nullptr && InputPin->Direction == EGPD_Input && InputNode != nullptr
		&& InputNode->GetGraph() == &Graph && IsReadabilityWireNode(InputNode);
}

void FK2GraphFormatter::FFormatRun::AddOutsideEdge(UEdGraphPin& OutputPin, UEdGraphPin* InputPin)
{
	if (!IsReadabilityInput(InputPin)) { return; }
	const TOptional<FPinRecordPair> Records = EnsurePinRecordPair(OutputPin, *InputPin);
	if (!Records.IsSet()) { return; }
	const FString EdgeKey = PhysicalEdgeKey(OutputPin, *InputPin, *Records);
	if (ReadabilityEdgeKeys.Contains(EdgeKey)) { return; }
	FAdapterEdgeRecord Edge = ReadabilityEdgeBetween(OutputPin, *InputPin, *Records);
	Edge.Key = EdgeKey;
	Edge.bPreferredAlignment = Edge.bExecution && Records->AreBothPreferredExecutionPorts();
	ReadabilityEdgeRecords.Add(MoveTemp(Edge));
	ReadabilityEdgeKeys.Add(EdgeKey);
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectGeneratedRouteEdges()
{
	for (const TPair<FString, FValidatedGeneratedRoute>& RoutePair : ValidatedGeneratedRoutes)
	{
		AddGeneratedRouteEdge(RoutePair.Key, RoutePair.Value);
	}
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::AddGeneratedRouteEdge(const FString& Key, const FValidatedGeneratedRoute& Route)
{
	UEdGraphNode* OutputNode = OwningNodeOf(Route.OutputPin);
	UEdGraphNode* InputNode = OwningNodeOf(Route.InputPin);
	if (OutputNode == nullptr || InputNode == nullptr || ReadabilityEdgeKeys.Contains(Key)) { return; }
	const TOptional<FPinRecordPair> Records = EnsurePinRecordPair(*Route.OutputPin, *Route.InputPin);
	if (!Records.IsSet() || !Records->HaveSameKind()) { return; }
	FAdapterEdgeRecord Edge = ReadabilityEdgeBetween(*Route.OutputPin, *Route.InputPin, *Records);
	Edge.Key = Key;
	Edge.ExistingGeneratedKnots = Route.Knots;
	Edge.ExistingRouteWaypoints = Route.Waypoints;
	Edge.TapOfKey = Route.TapOfKey;
	Edge.bExistingGeneratedRoute = true;
	Edge.bPreferredAlignment = Edge.bExecution;
	ReadabilityEdgeKeys.Add(Edge.Key);
	ReadabilityEdgeRecords.Add(MoveTemp(Edge));
	KeepOutsideEndStationary(*OutputNode, *InputNode);
}

void FK2GraphFormatter::FFormatRun::KeepOutsideEndStationary(UEdGraphNode& OutputNode, UEdGraphNode& InputNode)
{
	const bool bOutputInScope = NodeRecordIndices.Contains(&OutputNode);
	const bool bInputInScope = NodeRecordIndices.Contains(&InputNode);
	if (bOutputInScope == bInputInScope) { return; }
	UEdGraphNode& OutsideNode = bOutputInScope ? InputNode : OutputNode;
	StationaryReadabilityPositions.Add(&OutsideNode, AuthoredPositionOf(OutsideNode));
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildReadabilityNodeRecords()
{
	ReadabilityNodeRecords = NodeRecords;
	TSet<UEdGraphNode*> ReadabilityNodes;
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		ReadabilityNodes.Add(Node.Node);
	}
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr || GraphNode->IsA<UEdGraphNode_Comment>() || ReadabilityNodes.Contains(GraphNode))
		{
			continue;
		}
		FAdapterNodeRecord& Record = ReadabilityNodeRecords.AddDefaulted_GetRef();
		Record.Node = GraphNode;
		Record.Key = MakeStableNodeKey(Graph, *GraphNode);
		Record.OriginalPosition =
			FVector2D(static_cast<double>(GraphNode->NodePosX), static_cast<double>(GraphNode->NodePosY));
		Record.Size = ResolveNodeSize(*GraphNode, Geometry);
		StationaryReadabilityPositions.Add(GraphNode, Record.OriginalPosition);
	}
	ReadabilityNodeRecords.Sort([](const FAdapterNodeRecord& Left, const FAdapterNodeRecord& Right)
								{ return Left.Key < Right.Key; });
	ReadabilityEdgeRecords.Sort([](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
								{ return Left.Key < Right.Key; });
	return EStep::Continue;
}

namespace
{
[[nodiscard]]
double SnappedLaneRowSpacing(const double RequestedPitch, const double GridSize)
{
	return RequestedPitch > 0.0 ? FMath::Max(GridSize, FMath::RoundToDouble(RequestedPitch / GridSize) * GridSize) : 0.0;
}
} // namespace

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::BuildLayoutSettings()
{
	ResolveGridSizes();
	ApplySpacingSettings();
	ApplyStyleRuleSettings();
	ApplySwitchSettings();
	ApplyDataLaneSettings();
	ReportLayoutSettings();
	return EStep::Continue;
}

void FK2GraphFormatter::FFormatRun::ResolveGridSizes()
{
	GridSize = FMath::Max(1.0, static_cast<double>(SNodePanel::GetSnapGridSize()));
	LayoutCellSize = ResolveLayoutCellSize(Settings, GridSize);
	bPreserveHumanLayout = Style.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	LayoutSettings.GridSize = FVector2D(GridSize, GridSize);
	LayoutSettings.LayoutCellSize = LayoutCellSize;
	LayoutSettings.GridPolicy = Settings.bEnableHybridGridSnap ? K2Layout::EGridPolicy::HybridExecution
															   : K2Layout::EGridPolicy::NodeGrid;
	LayoutSettings.LayoutMode = bPreserveHumanLayout ? K2Layout::ELayoutMode::PreserveAuthored
													 : K2Layout::ELayoutMode::Reflow;
}

void FK2GraphFormatter::FFormatRun::ApplySpacingSettings()
{
	LayoutSettings.HorizontalSpacing = FMath::Max(static_cast<double>(Settings.K2HorizontalSpacing), LayoutCellSize);
	LayoutSettings.VerticalSpacing = LayoutCellSize;
	LayoutSettings.BranchSpacing = LayoutCellSize;
	const double ProviderGap = LayoutCellSize * static_cast<double>(Style.DataNodeGapCells);
	LayoutSettings.PureNodeHorizontalSpacing = ProviderGap;
	LayoutSettings.PureNodeVerticalSpacing = ProviderGap;
	LayoutSettings.CollisionClearance = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), LayoutCellSize);
	const double ComponentSpacing = LayoutCellSize * static_cast<double>(Style.EventGroupGridCells);
	LayoutSettings.ComponentSpacing = FVector2D(ComponentSpacing, ComponentSpacing);
	LayoutSettings.OrderingSweeps = Settings.K2OrderingSweeps;
	LayoutSettings.AdjacentSwapPasses = FMath::Clamp(Settings.K2OrderingSweeps / 3, 1, 12);
	LayoutSettings.CommentPadding = static_cast<double>(Settings.K2CommentPadding);
}

void FK2GraphFormatter::FFormatRun::ApplyStyleRuleSettings()
{
	LayoutSettings.bOrderSubsectionsByLifecycle = Style.bLifecycleEventGroupOrder;
	LayoutSettings.bAlignSubsectionBoundsToCell = Style.AlignEventGroupBounds != GraphFormatter::EGraphEventGroupAlignment::Off;
	LayoutSettings.bAnchorNodeOnCell = Style.AlignEventGroupBounds == GraphFormatter::EGraphEventGroupAlignment::EventNode;
	LayoutSettings.bStackInputsBelowReader = Style.bStackInputsBelowReader;
	LayoutSettings.BranchPathGapCells = Style.BranchPathGapCells;
	LayoutSettings.bBranchSlicesClearOverlapOnly = Style.bBranchPathClearsOverlapsOnly;
	LayoutSettings.bJoinLanesTowardSpine = Style.bJoinedNodesOnMainLineSide;
	LayoutSettings.bFloatingStartsBesideReader = Style.bUnwiredExecInputBesideReader;
	LayoutSettings.BranchSlicePacking = ToBranchSlicePacking(Style.BranchPathPacking);
	LayoutSettings.bEventGroupDataFlowShiftsRight = Style.bEventGroupDataFlowShiftsRight;
	LayoutSettings.EventGroupMinGapCells = Style.EventGroupMinGapCells;
	LayoutSettings.bBoundEventsBeforeBinder = Style.bBoundEventsBeforeBinder;
	LayoutSettings.bBoundEventsFollowBinder = Style.bBoundEventsFollowBinder;
}

void FK2GraphFormatter::FFormatRun::ApplySwitchSettings()
{
	LayoutSettings.bRankLoopBodies = CVarLoopNodesOwnColumns.GetValueOnAnyThread() != 0;
	LayoutSettings.bBranchSlicesMoveTowardSpine = CVarBranchPathPullsTowardMainLine.GetValueOnAnyThread() != 0;
	LayoutSettings.OrderGroupsByDataFlow = static_cast<K2Layout::EOrderGroupsByDataFlow>(
		ReadChoiceSwitch(CVarOrderGroupsByDataFlow, OrderGroupsByDataFlowChoices, 0)
	);
	LayoutSettings.bStackFootprintAnchors = CVarUnreadInputNeedsClearStack.GetValueOnAnyThread() != 0;

	LayoutSettings.bSharedInputsAtFork = CVarSharedInputUnderBranchNode.GetValueOnAnyThread() != 0;
	LayoutSettings.bUnwiredNodesShareRow = CVarUnwiredGroupsShareRow.GetValueOnAnyThread() != 0;
	LayoutSettings.bAuthoredRootOrder = CVarKeepAuthoredEventOrder.GetValueOnAnyThread() != 0;
	LayoutSettings.bSharedArmMajoritySide = CVarSharedTargetMajoritySide.GetValueOnAnyThread() != 0;
}

void FK2GraphFormatter::FFormatRun::ApplyDataLaneSettings()
{
	bDataWirePlaceholders = Style.ReserveRowsForDataWires != EGraphReservedRows::Off;
	LayoutSettings.bDataVirtualChains = bDataWirePlaceholders;
	LaneRowSpacing = SnappedLaneRowSpacing(Style.LaneRowSpacing, GridSize);
	LayoutSettings.DataLaneRowSpacing = LaneRowSpacing;
	LayoutSettings.bColumnEdgeRouteWaypoints = Style.bColumnReroutes;
}

void FK2GraphFormatter::FFormatRun::ReportLayoutSettings()
{
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Layout settings: grid=%.0f cell=%.0f column-gap=%.0f data-node-gap=%.0f event-group-grid=%.0f (cells %d/%d)."),
			GridSize,
			LayoutCellSize,
			LayoutSettings.HorizontalSpacing,
			LayoutSettings.PureNodeHorizontalSpacing,
			LayoutSettings.ComponentSpacing.Y,
			Style.DataNodeGapCells,
			Style.EventGroupGridCells
		)
	);
}

namespace
{
constexpr int32 MaximumFixedPointPasses = 8;

using FPlannedPositions = TMap<K2Layout::FNodeKey, FVector2D>;

[[nodiscard]]
FPlannedPositions PlannedPositionsByKey(const K2Layout::FLayoutPlan& Plan)
{
	FPlannedPositions Positions;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : Plan.Nodes)
	{
		Positions.Add(PlannedNode.Node, PlannedNode.Position);
	}
	return Positions;
}

[[nodiscard]]
TOptional<K2Layout::FGraphSnapshot> SnapshotAtPlannedKeys(const K2Layout::FGraphSnapshot& Snapshot, const FPlannedPositions& Positions)
{
	K2Layout::FGraphSnapshot Refined = Snapshot;
	for (K2Layout::FNodeSnapshot& Node : Refined.Nodes)
	{
		const FVector2D* Position = Positions.Find(Node.Key);
		if (Position == nullptr) { return {}; }
		Node.OriginalPosition = *Position;
		Node.bHasOriginalPosition = true;
	}
	return Refined;
}

[[nodiscard]]
EPositionChange PlannedPositionChange(const K2Layout::FLayoutPlan& Plan, const FPlannedPositions& Previous)
{
	const bool bMoved = Plan.Nodes.ContainsByPredicate(
		[&Previous](const K2Layout::FPlannedNodePosition& PlannedNode)
		{
			const FVector2D* PreviousPosition = Previous.Find(PlannedNode.Node);
			return PreviousPosition == nullptr || !PreviousPosition->Equals(PlannedNode.Position, ReadabilityEpsilon);
		}
	);
	return bMoved ? EPositionChange::Changed : EPositionChange::Unchanged;
}
} // namespace

TOptional<K2Layout::FGraphSnapshot> SnapshotAtPlannedPositions(
	const K2Layout::FGraphSnapshot& Snapshot, const K2Layout::FLayoutPlan& Plan
)
{ return SnapshotAtPlannedKeys(Snapshot, PlannedPositionsByKey(Plan)); }

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::PlanLayout()
{
	LayoutPlan = K2Layout::BuildLayout(LayoutSnapshot, LayoutSettings);
	if (NeedsFixedPoint() && RefineToFixedPoint() == EFixedPoint::NotReached)
	{
		ReportUnstableLayout();
		return EStep::Finished;
	}
	for (const K2Layout::FLayoutDiagnostic& Diagnostic : LayoutPlan.Diagnostics)
	{
		Result.Diagnostics.Add(Diagnostic.Message);
	}
	if (IsLayoutPlanRejected())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT("The deterministic K2 layout core rejected part of the graph; no graph state was changed.");
		return EStep::Finished;
	}
	return EStep::Continue;
}

bool FK2GraphFormatter::FFormatRun::NeedsFixedPoint() const
{
	return Style.bRequireStableResult && !bPreserveHumanLayout && !LayoutPlan.HasErrors()
		&& LayoutPlan.Nodes.Num() == LayoutSnapshot.Nodes.Num();
}

FK2GraphFormatter::FFormatRun::EFixedPoint FK2GraphFormatter::FFormatRun::RefineToFixedPoint()
{
	for (int32 Pass = 0; Pass < MaximumFixedPointPasses; ++Pass)
	{
		const ERefinePass Outcome = RefineOnce();
		if (Outcome == ERefinePass::Stable) { return EFixedPoint::Reached; }
		if (Outcome == ERefinePass::Stopped) { return EFixedPoint::NotReached; }
	}
	return EFixedPoint::NotReached;
}

FK2GraphFormatter::FFormatRun::ERefinePass FK2GraphFormatter::FFormatRun::RefineOnce()
{
	const FPlannedPositions Current = PlannedPositionsByKey(LayoutPlan);
	TOptional<K2Layout::FGraphSnapshot> Refined = SnapshotAtPlannedKeys(LayoutSnapshot, Current);
	if (!Refined.IsSet()) { return ERefinePass::Stopped; }
	K2Layout::FLayoutPlan RefinedPlan = K2Layout::BuildLayout(*Refined, LayoutSettings);
	if (RefinedPlan.HasErrors() || RefinedPlan.Nodes.Num() != LayoutPlan.Nodes.Num()) { return ERefinePass::Stopped; }
	const EPositionChange Change = PlannedPositionChange(RefinedPlan, Current);
	LayoutSnapshot = MoveTemp(*Refined);
	LayoutPlan = MoveTemp(RefinedPlan);
	return Change == EPositionChange::Changed ? ERefinePass::Changed : ERefinePass::Stable;
}

void FK2GraphFormatter::FFormatRun::ReportUnstableLayout()
{
	Result.Status = EK2FormatStatus::LayoutFailed;
	Result.Message = TEXT("Canonical layout did not reach an in-memory fixed point; no graph state was changed.");
	Result.Diagnostics.Add(
		FString::Printf(TEXT("Layout remained unstable after %d deterministic passes."), MaximumFixedPointPasses)
	);
}

bool FK2GraphFormatter::FFormatRun::IsLayoutPlanRejected() const
{
	return LayoutPlan.HasErrors()
		|| LayoutPlan.Nodes.Num() != NodeRecords.Num() - AuthoredLaneKnots.Num() - AuthoredExecKnotReaders.Num();
}

FK2GraphFormatter::FFormatRun::EStep FK2GraphFormatter::FFormatRun::CollectCoreRouteWaypoints()
{
	for (const K2Layout::FPlannedEdgeRoute& Route : LayoutPlan.ExecutionRoutes)
	{
		ExecutionRouteWaypoints.Add(Route.Edge.Value, Route.Waypoints);
	}
	if (bDataWirePlaceholders)
	{
		for (const K2Layout::FPlannedEdgeRoute& Route : LayoutPlan.DataRoutes)
		{
			DataRouteWaypoints.Add(Route.Edge.Value, Route.Waypoints);
		}
	}
	return EStep::Continue;
}
}
