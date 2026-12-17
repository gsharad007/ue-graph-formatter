// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatRun.h"

namespace GraphFormatter::K2
{
namespace Detail
{
[[nodiscard]]
FString DescribeBoxHit(const TCHAR* ObstacleKind, const FBox2D& Obstacle, const TCHAR* CandidateKind, const FBox2D& Candidate)
{
	return FString::Printf(
		TEXT("%s (%.0f,%.0f)-(%.0f,%.0f) hit by %s (%.0f,%.0f)-(%.0f,%.0f)"),
		ObstacleKind,
		Obstacle.Min.X,
		Obstacle.Min.Y,
		Obstacle.Max.X,
		Obstacle.Max.Y,
		CandidateKind,
		Candidate.Min.X,
		Candidate.Min.Y,
		Candidate.Max.X,
		Candidate.Max.Y
	);
}

[[nodiscard]]
FString DescribeFixedObstacleHit(const FBox2D& Obstacle, const FBox2D& CandidateNode)
{ return DescribeBoxHit(TEXT("fixed obstacle"), Obstacle, TEXT("node box"), CandidateNode); }

[[nodiscard]]
FString DescribeComponentHit(const int32 Blocker, const FBox2D& Obstacle, const FBox2D& Candidate)
{
	const FString ObstacleKind = FString::Printf(TEXT("component %d inflated"), Blocker);
	return DescribeBoxHit(*ObstacleKind, Obstacle, TEXT("component box"), Candidate);
}

[[nodiscard]]
FComponentPlacement NextComponentPlacement(FComponentPlacement Placement, const FComponentPlacementCheck& Check, const double CellSize)
{
	if (Placement.FirstBlocker.IsEmpty()) { Placement.FirstBlocker = Check.FirstBlocker; }
	if (Check.Outcome == EComponentPlacementCheck::AlignedToBlocker)
	{
		Placement.AlignedBlocker = Check.AlignedBlocker;
		Placement.Shift = FVector2D(Check.AlignedHorizontalShift, 0.0);
		return Placement;
	}
	Placement.Shift.Y = SnapUp(FMath::Max(Placement.Shift.Y + CellSize, Check.RequiredVerticalShift), CellSize);
	return Placement;
}

[[nodiscard]]
FString VersionedNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node, const ERouteKeyVersion Version)
{ return Version == ERouteKeyVersion::Legacy ? MakeLegacyStableNodeKey(Graph, Node) : MakeStableNodeKey(Graph, Node); }

[[nodiscard]]
FString VersionedPinKey(const UEdGraphPin& Pin, const int32 PinIndex, const ERouteKeyVersion Version)
{
	return Version == ERouteKeyVersion::Legacy ? MakeLegacyStablePinKey(Pin, PinIndex) : MakeStablePinKey(Pin, PinIndex);
}

[[nodiscard]]
FString RouteEdgeKey(const UEdGraph& Graph, const TCHAR* Kind, const FRouteEndpoints& Ends, const ERouteKeyVersion Version)
{
	return FString::Printf(
		TEXT("%s:%s/%s->%s/%s"),
		Kind,
		*VersionedNodeKey(Graph, *Ends.OutputNode, Version),
		*VersionedPinKey(*Ends.OutputPin, Ends.OutputPinIndex, Version),
		*VersionedNodeKey(Graph, *Ends.InputNode, Version),
		*VersionedPinKey(*Ends.InputPin, Ends.InputPinIndex, Version)
	);
}

[[nodiscard]]
UEdGraphPin* SoleLinkedPin(const UEdGraphPin* Pin)
{ return Pin != nullptr && Pin->LinkedTo.Num() == 1 ? Pin->LinkedTo[0] : nullptr; }

[[nodiscard]]
UEdGraphPin* FindTapReader(const UEdGraph& Graph, UEdGraphPin& OutputPin, const UEdGraphPin& LastOutput, const FString& LogicalEdgeKey)
{
	UEdGraphNode* const SourceNode = OutputPin.GetOwningNodeUnchecked();
	const int32 SourcePinIndex = SourceNode != nullptr ? FindNodePinIndex(*SourceNode, OutputPin) : INDEX_NONE;
	for (UEdGraphPin* Reader : LastOutput.LinkedTo)
	{
		UEdGraphNode* const ReaderNode = Reader != nullptr ? Reader->GetOwningNodeUnchecked() : nullptr;
		const int32 ReaderPinIndex = ReaderNode != nullptr ? FindNodePinIndex(*ReaderNode, *Reader) : INDEX_NONE;
		if (SourcePinIndex == INDEX_NONE || ReaderPinIndex == INDEX_NONE) { continue; }
		const FRouteEndpoints Ends{ SourceNode, &OutputPin, SourcePinIndex, ReaderNode, Reader, ReaderPinIndex };
		if (RouteEdgeKey(Graph, TEXT("D"), Ends, ERouteKeyVersion::Current) == LogicalEdgeKey) { return Reader; }
	}
	return nullptr;
}

[[nodiscard]]
TValueOrError<FValidatedGeneratedRoute, FString> FindRouteKnots(UEdGraph& Graph, const FString& LogicalEdgeKey)
{
	TOptional<FK2RerouteRouter::FGeneratedRoute> Found = FK2RerouteRouter::FindGeneratedRoute(Graph, LogicalEdgeKey);
	if (!Found.IsSet())
	{
		return MakeError(FString::Printf(TEXT("Ignored malformed generated reroute chain '%s'."), *LogicalEdgeKey));
	}
	FValidatedGeneratedRoute Route;
	Route.Knots = MoveTemp(Found->Knots);
	Route.Waypoints = MoveTemp(Found->Waypoints);
	return MakeValue(MoveTemp(Route));
}

[[nodiscard]]
TValueOrError<FValidatedGeneratedRoute, FString> WithRouteEndpoints(
	const UEdGraph& Graph, FValidatedGeneratedRoute Route, const FString& LogicalEdgeKey
)
{
	const UK2Node_Knot* FirstKnot = Cast<UK2Node_Knot>(Route.Knots[0]);
	const UK2Node_Knot* LastKnot = Cast<UK2Node_Knot>(Route.Knots.Last());
	if (FirstKnot == nullptr || LastKnot == nullptr)
	{
		return MakeError(FString::Printf(TEXT("Ignored non-knot generated reroute chain '%s'."), *LogicalEdgeKey));
	}
	const UEdGraphPin* LastOutput = LastKnot->GetOutputPin();
	Route.OutputPin = SoleLinkedPin(FirstKnot->GetInputPin());
	Route.InputPin = SoleLinkedPin(LastOutput);
	const bool bEndsAtTap = Route.InputPin == nullptr && LastOutput != nullptr && Route.OutputPin != nullptr
						 && !FK2RerouteRouter::GetGeneratedTapKeys(LastKnot).IsEmpty();
	if (bEndsAtTap) { Route.InputPin = FindTapReader(Graph, *Route.OutputPin, *LastOutput, LogicalEdgeKey); }
	return MakeValue(MoveTemp(Route));
}

[[nodiscard]]
bool HasUsableEndpointNodes(const FRouteEndpoints& Ends)
{
	return Ends.OutputNode != nullptr && Ends.InputNode != nullptr && Ends.OutputPin->Direction == EGPD_Output
		&& Ends.InputPin->Direction == EGPD_Input && !FK2RerouteRouter::IsGeneratedRerouteNode(Ends.OutputNode)
		&& !FK2RerouteRouter::IsGeneratedRerouteNode(Ends.InputNode);
}

[[nodiscard]]
bool HaveIndexedPinsOfOneKind(const FRouteEndpoints& Ends)
{
	return Ends.OutputPinIndex != INDEX_NONE && Ends.InputPinIndex != INDEX_NONE
		&& IsExecutionPin(*Ends.OutputPin) == IsExecutionPin(*Ends.InputPin);
}

[[nodiscard]]
TValueOrError<FRouteEndpoints, FString> CheckedRouteEndpoints(const FValidatedGeneratedRoute& Route, const FString& LogicalEdgeKey)
{
	FRouteEndpoints Ends;
	Ends.OutputPin = Route.OutputPin;
	Ends.InputPin = Route.InputPin;
	Ends.OutputNode = Route.OutputPin != nullptr ? Route.OutputPin->GetOwningNodeUnchecked() : nullptr;
	Ends.InputNode = Route.InputPin != nullptr ? Route.InputPin->GetOwningNodeUnchecked() : nullptr;
	FAdapterEdgeRecord CandidateEdge;
	CandidateEdge.OutputPin = Route.OutputPin;
	CandidateEdge.InputPin = Route.InputPin;
	if (!HasUsableEndpointNodes(Ends) || !IsGeneratedRouteTopologyValid(CandidateEdge, Route.Knots))
	{
		return MakeError(
			FString::Printf(TEXT("Ignored topologically invalid generated reroute chain '%s'."), *LogicalEdgeKey)
		);
	}
	Ends.OutputPinIndex = FindNodePinIndex(*Ends.OutputNode, *Ends.OutputPin);
	Ends.InputPinIndex = FindNodePinIndex(*Ends.InputNode, *Ends.InputPin);
	if (!HaveIndexedPinsOfOneKind(Ends))
	{
		return MakeError(
			FString::Printf(TEXT("Ignored generated reroute chain with invalid endpoints '%s'."), *LogicalEdgeKey)
		);
	}
	return MakeValue(Ends);
}

[[nodiscard]]
TValueOrError<FString, FString> RouteIdentityKey(const UEdGraph& Graph, const FRouteEndpoints& Ends, const FString& LogicalEdgeKey)
{
	const TCHAR* Kind = IsExecutionPin(*Ends.OutputPin) ? TEXT("E") : TEXT("D");
	FString ExpectedKey = RouteEdgeKey(Graph, Kind, Ends, ERouteKeyVersion::Current);
	const bool bKnownIdentity = ExpectedKey == LogicalEdgeKey
							 || RouteEdgeKey(Graph, Kind, Ends, ERouteKeyVersion::Legacy) == LogicalEdgeKey;
	if (bKnownIdentity) { return MakeValue(MoveTemp(ExpectedKey)); }
	return MakeError(FString::Printf(TEXT("Ignored generated reroute chain with stale identity '%s'."), *LogicalEdgeKey));
}

[[nodiscard]]
TValueOrError<FAcceptedGeneratedRoute, FString> ValidateGeneratedRoute(UEdGraph& Graph, const FString& LogicalEdgeKey)
{
	TValueOrError<FValidatedGeneratedRoute, FString> Found = FindRouteKnots(Graph, LogicalEdgeKey);
	if (Found.HasError()) { return MakeError(Found.StealError()); }
	TValueOrError<FValidatedGeneratedRoute, FString> Linked = WithRouteEndpoints(Graph, Found.StealValue(), LogicalEdgeKey);
	if (Linked.HasError()) { return MakeError(Linked.StealError()); }
	FValidatedGeneratedRoute Route = Linked.StealValue();
	const TValueOrError<FRouteEndpoints, FString> Ends = CheckedRouteEndpoints(Route, LogicalEdgeKey);
	if (Ends.HasError()) { return MakeError(Ends.GetError()); }
	TValueOrError<FString, FString> Identity = RouteIdentityKey(Graph, Ends.GetValue(), LogicalEdgeKey);
	if (Identity.HasError()) { return MakeError(Identity.StealError()); }
	return MakeValue(FAcceptedGeneratedRoute{ Identity.StealValue(), MoveTemp(Route) });
}

[[nodiscard]]
ELogicalPath CombineLogicalPaths(const ELogicalPath A, const ELogicalPath B)
{
	const bool bBothGenerated = A == ELogicalPath::ThroughGeneratedRoute && B == ELogicalPath::ThroughGeneratedRoute;
	return bBothGenerated ? ELogicalPath::ThroughGeneratedRoute : ELogicalPath::Direct;
}

void QueueGeneratedKnotReaders(const UEdGraphNode* Node, TArray<FPendingLogicalLink>& Pending)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr) { return; }
	const UEdGraphPin* KnotOutput = Knot->GetOutputPin();
	if (KnotOutput == nullptr) { return; }
	for (UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
	{
		Pending.Add({ LinkedPin, ELogicalPath::ThroughGeneratedRoute });
	}
}

[[nodiscard]]
TMap<UEdGraphPin*, ELogicalPath> ResolveLogicalInputs(const UEdGraphPin& OutputPin, const TSet<UEdGraphNode*>& GeneratedKnots)
{
	TArray<FPendingLogicalLink> Pending;
	Pending.Reserve(OutputPin.LinkedTo.Num());
	for (UEdGraphPin* LinkedPin : OutputPin.LinkedTo)
	{
		Pending.Add({ LinkedPin, ELogicalPath::Direct });
	}
	TSet<const UEdGraphPin*> VisitedPins;
	TMap<UEdGraphPin*, ELogicalPath> ResolvedInputs;
	for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
	{
		const FPendingLogicalLink Current = Pending[PendingIndex];
		if (Current.Pin == nullptr || VisitedPins.Contains(Current.Pin)) { continue; }
		VisitedPins.Add(Current.Pin);
		UEdGraphNode* OwningNode = Current.Pin->GetOwningNodeUnchecked();
		if (GeneratedKnots.Contains(OwningNode))
		{
			QueueGeneratedKnotReaders(OwningNode, Pending);
			continue;
		}
		if (Current.Pin->Direction != EGPD_Input) { continue; }
		if (ELogicalPath* ExistingPath = ResolvedInputs.Find(Current.Pin))
		{
			*ExistingPath = CombineLogicalPaths(*ExistingPath, Current.Path);
		}
		else
		{
			ResolvedInputs.Add(Current.Pin, Current.Path);
		}
	}
	return ResolvedInputs;
}

void QueueUnvisitedKnot(UEdGraphNode* Knot, FKnotNetWalk& Walk)
{
	if (Walk.VisitedKnots.Contains(Knot)) { return; }
	Walk.VisitedKnots.Add(Knot);
	Walk.Pending.Add(Knot);
}

[[nodiscard]]
FNodePinSummary SummarizePins(const UEdGraphNode& Node)
{
	FNodePinSummary Summary;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr) { continue; }
		const bool bExecution = IsExecutionPin(*Pin);
		const bool bLinked = !Pin->LinkedTo.IsEmpty();
		Summary.bHasExecutionPin |= bExecution;
		Summary.bHasLinkedExecutionPin |= bExecution && bLinked;
		Summary.bHasLinkedDataOutput |= !bExecution && Pin->Direction == EGPD_Output && bLinked;
	}
	return Summary;
}

[[nodiscard]]
bool HasLinkedExecutionInput(const UEdGraphNode& Node)
{
	return Node.Pins.ContainsByPredicate(
		[](const UEdGraphPin* Pin)
		{ return Pin != nullptr && Pin->Direction == EGPD_Input && IsExecutionPin(*Pin) && !Pin->LinkedTo.IsEmpty(); }
	);
}

[[nodiscard]]
bool IsInputOrOutputPin(const UEdGraphPin* Pin)
{ return Pin != nullptr && (Pin->Direction == EGPD_Input || Pin->Direction == EGPD_Output); }

[[nodiscard]]
K2Layout::FPortSnapshot MakeLayoutPort(const FAdapterPinRecord& PinRecord, const UEdGraphPin& Pin)
{
	const bool bInput = Pin.Direction == EGPD_Input;
	K2Layout::FPortSnapshot LayoutPort;
	LayoutPort.Key = K2Layout::FPortKey(PinRecord.Key);
	LayoutPort.Direction = bInput ? K2Layout::EPortDirection::Input : K2Layout::EPortDirection::Output;
	LayoutPort.Kind = PinRecord.bExecution ? K2Layout::EPortKind::Execution : K2Layout::EPortKind::Data;
	LayoutPort.Offset = PinRecord.Offset;
	LayoutPort.SemanticOrder = PinRecord.SemanticOrder;
	LayoutPort.bPreferredExecutionPort = PinRecord.bPreferredExecutionPort;
	LayoutPort.bSelfTarget = bInput && !PinRecord.bExecution && Pin.PinName == UEdGraphSchema_K2::PN_Self;
	LayoutPort.bDelegate = !PinRecord.bExecution && Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate;
	return LayoutPort;
}

[[nodiscard]]
const UK2Node_Knot* NextKnotInChain(const UK2Node_Knot& Knot)
{
	const UEdGraphPin* Output = Knot.GetOutputPin();
	const bool bSingleLink = Output != nullptr && Output->LinkedTo.Num() == 1 && Output->LinkedTo[0] != nullptr;
	return bSingleLink ? Cast<UK2Node_Knot>(Output->LinkedTo[0]->GetOwningNodeUnchecked()) : nullptr;
}

[[nodiscard]]
int32 KnotChainLength(const UEdGraphNode& First)
{
	int32 Hops = 1;
	for (const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(&First); Knot != nullptr && Hops < MaxExecKnotChainHops; ++Hops)
	{
		Knot = NextKnotInChain(*Knot);
		if (Knot == nullptr) { break; }
	}
	return Hops;
}

[[nodiscard]]
bool IsPlannableGeneratedTrunk(const FAdapterEdgeRecord& Edge)
{
	const bool bHasGeneratedKnots = Edge.bExistingGeneratedRoute && !Edge.ExistingGeneratedKnots.IsEmpty();
	const bool bOneWaypointPerKnot = Edge.ExistingGeneratedKnots.Num() == Edge.ExistingRouteWaypoints.Num();
	return bHasGeneratedKnots && bOneWaypointPerKnot && Edge.TapOfKey.IsEmpty();
}

[[nodiscard]]
TSet<const UEdGraphNode*> KnotsInGraph(const UEdGraph& Graph)
{
	TSet<const UEdGraphNode*> Knots;
	for (const TObjectPtr<UEdGraphNode>& Node : Graph.Nodes)
	{
		if (Node != nullptr && Node->IsA<UK2Node_Knot>()) { Knots.Add(Node.Get()); }
	}
	return Knots;
}

[[nodiscard]]
ERouteInstall RouteInstallOf(const FPlannedReroute& Route, const TSet<const UEdGraphNode*>& KnotsBeforeApply)
{
	const UEdGraphNode* InputNode = Route.InputNode.Get();
	const UEdGraphPin* InputPin = InputNode != nullptr ? InputNode->FindPinById(Route.InputPinId) : nullptr;
	if (InputPin == nullptr) { return ERouteInstall::Skipped; }
	const bool bFedByNewKnot = Algo::AnyOf(
		InputPin->LinkedTo,
		[&KnotsBeforeApply](const UEdGraphPin* Linked)
		{
			const UEdGraphNode* Owner = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
			return Owner != nullptr && Owner->IsA<UK2Node_Knot>() && !KnotsBeforeApply.Contains(Owner);
		}
	);
	return bFedByNewKnot ? ERouteInstall::Installed : ERouteInstall::Skipped;
}
}
}
