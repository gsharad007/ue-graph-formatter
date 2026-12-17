// Copyright Unknown Worlds, Inc. All rights reserved.

#include "K2/K2FormatSupport1.h"

namespace GraphFormatter::K2
{
namespace Detail
{
[[nodiscard]]
FEntryIdentity ClassifyEntry(const UK2Node& Node, const UEdGraph& Graph)
{
	if (Node.IsA<UK2Node_FunctionEntry>()) { return FEntryIdentity{ EGraphEntryKind::Function, Graph.GetName() }; }
	if (const UK2Node_CustomEvent* CustomEvent = Cast<UK2Node_CustomEvent>(&Node))
	{
		return FEntryIdentity{ EGraphEntryKind::CustomEvent, CustomEvent->GetFunctionName().ToString() };
	}
	if (const UK2Node_Event* Event = Cast<UK2Node_Event>(&Node))
	{
		return FEntryIdentity{ EGraphEntryKind::Event, Event->GetFunctionName().ToString() };
	}
	return FEntryIdentity{ EGraphEntryKind::Other, Node.GetNodeTitle(ENodeTitleType::ListView).ToString() };
}

[[nodiscard]]
EWireCheckShape WireCheckShapeOf(const FGraphFormattingStyle& Style)
{ return Style.bStraightWireModel ? EWireCheckShape::Straight : EWireCheckShape::Spline; }

[[nodiscard]]
FGuid GetTopTransactionId()
{
	if (GEditor == nullptr || GEditor->Trans == nullptr) { return FGuid(); }
	return GEditor->Trans->GetUndoContext(false).TransactionId;
}

// WHY: UTransBuffer::End drops a transaction that recorded no change, so the top entry can be an earlier edit.
[[nodiscard]]
EOwnUndo UndoOwnTransaction(TOptional<FScopedTransaction>& Transaction, const FGuid& TransactionId)
{
	Transaction.Reset();
	if (GEditor == nullptr || GEditor->Trans == nullptr || !TransactionId.IsValid()) { return EOwnUndo::Failed; }
	if (GetTopTransactionId() != TransactionId) { return EOwnUndo::NothingRecorded; }
	return GEditor->Trans->Undo(false) ? EOwnUndo::Undone : EOwnUndo::Failed;
}

[[nodiscard]]
FString GuidKey(const TCHAR* Prefix, const FGuid& Guid)
{ return FString::Printf(TEXT("%s%s"), Prefix, *Guid.ToString(EGuidFormats::Digits)); }

[[nodiscard]]
int32 FindGraphNodeIndex(const UEdGraph& Graph, const UEdGraphNode& Node)
{
	for (int32 Index = 0; Index < Graph.Nodes.Num(); ++Index)
	{
		if (Graph.Nodes[Index].Get() == &Node) { return Index; }
	}
	return INDEX_NONE;
}

[[nodiscard]]
int32 FindNodePinIndex(const UEdGraphNode& Node, const UEdGraphPin& Pin)
{
	for (int32 Index = 0; Index < Node.Pins.Num(); ++Index)
	{
		if (Node.Pins[Index] == &Pin) { return Index; }
	}
	return INDEX_NONE;
}

[[nodiscard]]
FString MakeLegacyStableNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node)
{
	if (Node.NodeGuid.IsValid()) { return GuidKey(TEXT("N:"), Node.NodeGuid); }

	return FString::Printf(
		TEXT("N:fallback:%s:%08d:%s"), *Graph.GetPathName(), FindGraphNodeIndex(Graph, Node), *Node.GetName()
	);
}

[[nodiscard]]
FString MakeStableNodeKey(const UEdGraph& Graph, const UEdGraphNode& Node)
{ return FString::Printf(TEXT("N:stable:%s|%s"), *Node.GetName(), *MakeLegacyStableNodeKey(Graph, Node)); }

[[nodiscard]]
FString MakeLegacyStablePinKey(const UEdGraphPin& Pin, const int32 PinOrdinal)
{
#if WITH_EDITORONLY_DATA
	if (Pin.PersistentGuid.IsValid()) { return GuidKey(TEXT("P:persistent:"), Pin.PersistentGuid); }
#endif
	if (Pin.PinId.IsValid()) { return GuidKey(TEXT("P:"), Pin.PinId); }

	return FString::Printf(
		TEXT("P:fallback:%d:%08d:%s"), static_cast<int32>(Pin.Direction.GetValue()), PinOrdinal, *Pin.PinName.ToString()
	);
}

[[nodiscard]]
FString MakeStablePinKey(const UEdGraphPin& Pin, const int32 PinOrdinal)
{
	return FString::Printf(
		TEXT("P:stable:%d:%08d:%s|%s"),
		static_cast<int32>(Pin.Direction.GetValue()),
		PinOrdinal,
		*Pin.PinName.ToString(),
		*MakeLegacyStablePinKey(Pin, PinOrdinal)
	);
}

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

[[nodiscard]]
FVector2D RectTopLeft(const FSlateRect& Rect)
{
	const FVector2f Value = Rect.GetTopLeft2f();
	return FVector2D(static_cast<double>(Value.X), static_cast<double>(Value.Y));
}

[[nodiscard]]
FVector2D RectBottomRight(const FSlateRect& Rect)
{
	const FVector2f Value = Rect.GetBottomRight2f();
	return FVector2D(static_cast<double>(Value.X), static_cast<double>(Value.Y));
}

[[nodiscard]]
FBox2D RectToBox(const FSlateRect& Rect)
{ return FBox2D(RectTopLeft(Rect), RectBottomRight(Rect)); }

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry)
{
	if (const FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		if (NodeGeometry->Bounds.IsSet())
		{
			const FVector2D Size = RectBottomRight(NodeGeometry->Bounds.GetValue())
								 - RectTopLeft(NodeGeometry->Bounds.GetValue());
			if (FMath::IsFinite(Size.X) && FMath::IsFinite(Size.Y) && Size.X >= MinimumNodeExtent
				&& Size.Y >= MinimumNodeExtent)
			{
				return Size;
			}
		}
	}
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(RerouteKnotWidth, RerouteKnotHeight); }

	const double PersistedWidth = static_cast<double>(Node.NodeWidth);
	const double PersistedHeight = static_cast<double>(Node.NodeHeight);
	return FVector2D(
		PersistedWidth >= MinimumNodeExtent ? PersistedWidth : FallbackNodeWidth,
		PersistedHeight >= MinimumNodeExtent ? PersistedHeight : FallbackNodeHeight
	);
}

[[nodiscard]]
FVector2D ResolvePinOffset(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const FVector2D NodeSize, const int32 DirectionOrdinal
)
{
	if (const FGraphPinGeometrySnapshot* PinGeometry = Geometry.FindPin(&Pin))
	{
		if (FMath::IsFinite(PinGeometry->NodeOffset.X) && FMath::IsFinite(PinGeometry->NodeOffset.Y))
		{
			return PinGeometry->NodeOffset;
		}
	}
	if (Pin.GetOwningNodeUnchecked() != nullptr && Pin.GetOwningNodeUnchecked()->IsA<UK2Node_Knot>())
	{
		return FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	}

	const double X = Pin.Direction == EGPD_Input ? 0.0 : NodeSize.X;
	const double UnclampedY = FallbackPinTop + static_cast<double>(DirectionOrdinal) * FallbackPinPitch;
	const double MaximumY = FMath::Max(FallbackPinTop, NodeSize.Y - FallbackPinPitch * 0.5);
	return FVector2D(X, FMath::Clamp(UnclampedY, FallbackPinTop, MaximumY));
}

[[nodiscard]]
FBox2D MakeNodeBox(const FVector2D Position, const FVector2D Size)
{ return FBox2D(Position, Position + Size); }

[[nodiscard]]
TOptional<FPlannedEdgeAnchors> PlannedEdgeAnchors(
	const FAdapterEdgeRecord& Edge,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	UEdGraphNode* OutputNode = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	UEdGraphNode* InputNode = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	const FVector2D* OutputPosition = Positions.Find(OutputNode);
	const FVector2D* InputPosition = Positions.Find(InputNode);
	const FAdapterPinRecord* OutputPin = PinRecords.Find(Edge.OutputPin);
	const FAdapterPinRecord* InputPin = PinRecords.Find(Edge.InputPin);
	if (OutputPosition == nullptr || InputPosition == nullptr || OutputPin == nullptr || InputPin == nullptr)
	{
		return {};
	}
	return FPlannedEdgeAnchors{ *OutputPosition + OutputPin->Offset, *InputPosition + InputPin->Offset };
}

[[nodiscard]]
TOptional<FVector2D> PlannedPinAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const FVector2D* Position = Positions.Find(Node);
	if (Position == nullptr) { return {}; }
	if (const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin)) { return *Position + PinRecord->Offset; }
	if (Node != nullptr && Node->IsA<UK2Node_Knot>())
	{
		return *Position + FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	}
	return {};
}

[[nodiscard]]
TOptional<FVector2D> AverageLinkedPlannedAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* LinkedPin : Pin.LinkedTo)
	{
		const TOptional<FVector2D> Anchor = LinkedPin != nullptr ? PlannedPinAnchor(*LinkedPin, PinRecords, Positions)
																 : TOptional<FVector2D>();
		if (!Anchor.IsSet()) { continue; }
		Sum += *Anchor;
		++Count;
	}
	if (Count == 0) { return {}; }
	return Sum / static_cast<double>(Count);
}

[[nodiscard]]
EKnotTangent KnotTangentFromAnchors(
	const TOptional<FVector2D>& AverageLeft, const TOptional<FVector2D>& AverageRight, const TOptional<FVector2D>& Center
)
{
	if (AverageLeft.IsSet() && AverageRight.IsSet())
	{
		return AverageRight->X < AverageLeft->X ? EKnotTangent::Reversed : EKnotTangent::Forward;
	}
	if (!Center.IsSet()) { return EKnotTangent::Forward; }
	if (AverageLeft.IsSet()) { return Center->X < AverageLeft->X ? EKnotTangent::Reversed : EKnotTangent::Forward; }
	return AverageRight.IsSet() && AverageRight->X < Center->X ? EKnotTangent::Reversed : EKnotTangent::Forward;
}

[[nodiscard]]
EKnotTangent KnotTangentOf(
	UEdGraphNode* Node,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr) { return EKnotTangent::Forward; }
	UEdGraphPin* InputPin = Knot->GetInputPin();
	UEdGraphPin* OutputPin = Knot->GetOutputPin();
	if (InputPin == nullptr || OutputPin == nullptr) { return EKnotTangent::Forward; }

	return KnotTangentFromAnchors(
		AverageLinkedPlannedAnchor(*InputPin, PinRecords, Positions),
		AverageLinkedPlannedAnchor(*OutputPin, PinRecords, Positions),
		PlannedPinAnchor(*OutputPin, PinRecords, Positions)
	);
}

[[nodiscard]]
bool PinsShareRenderedTerminal(const UEdGraphPin* First, const UEdGraphPin* Second)
{
	if (First == nullptr || Second == nullptr) { return false; }
	if (First == Second) { return true; }
	UEdGraphNode* FirstNode = First->GetOwningNodeUnchecked();
	return FirstNode != nullptr && FirstNode == Second->GetOwningNodeUnchecked() && FirstNode->IsA<UK2Node_Knot>();
}

[[nodiscard]]
bool IsKnotNode(const UEdGraphNode* Node)
{ return Node != nullptr && Node->IsA<UK2Node_Knot>(); }

[[nodiscard]]
TOptional<FKnotContact> KnotContactPair(const FAdapterNodeRecord& First, const FAdapterNodeRecord& Second)
{
	const bool bFirstKnot = IsKnotNode(First.Node);
	if (!bFirstKnot && !IsKnotNode(Second.Node)) { return {}; }
	const FAdapterNodeRecord& Knot = bFirstKnot ? First : Second;
	const UEdGraphNode* Semantic = bFirstKnot ? Second.Node : First.Node;
	if (Semantic == nullptr || Semantic->IsA<UK2Node_Knot>()) { return {}; }
	return FKnotContact{ &Knot, Semantic };
}

[[nodiscard]]
bool IsOppositePinOn(const UEdGraphPin* LinkedPin, const UEdGraphPin& KnotPin, const UEdGraphNode& Semantic)
{
	return LinkedPin != nullptr && LinkedPin->GetOwningNodeUnchecked() == &Semantic
		&& LinkedPin->Direction != KnotPin.Direction;
}

[[nodiscard]]
bool IsPinAlignedRerouteTerminalContact(
	const FAdapterNodeRecord& First,
	const FAdapterNodeRecord& Second,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	const TOptional<FKnotContact> Contact = KnotContactPair(First, Second);
	return Contact.IsSet() && FKnotContactProbe(PinRecords, Positions).IsPinAligned(*Contact);
}

[[nodiscard]]
bool IsKnotRecord(const FMeasuredNode& Node)
{ return Node.Record->Node->IsA<UK2Node_Knot>(); }

[[nodiscard]]
bool IsKnotCentreInside(const FBox2D& Knot, const FBox2D& Other)
{ return IsStrictlyInsideBox(Knot.GetCenter(), Other); }

[[nodiscard]]
bool IsVisibleNodeOverlap(const FMeasuredNode& First, const FMeasuredNode& Second)
{
	const bool bFirstKnot = IsKnotRecord(First);
	const bool bSecondKnot = IsKnotRecord(Second);
	return (!bFirstKnot && !bSecondKnot) || (bFirstKnot && IsKnotCentreInside(First.Bounds, Second.Bounds))
		|| (bSecondKnot && IsKnotCentreInside(Second.Bounds, First.Bounds));
}

[[nodiscard]]
bool VerticalRangesOverlap(const FBox2D& First, const FBox2D& Second)
{ return First.Min.Y < Second.Max.Y - ReadabilityEpsilon && Second.Min.Y < First.Max.Y - ReadabilityEpsilon; }

[[nodiscard]]
double HorizontalGapBetween(const FBox2D& First, const FBox2D& Second)
{
	if (First.Max.X <= Second.Min.X + ReadabilityEpsilon) { return Second.Min.X - First.Max.X; }
	if (Second.Max.X <= First.Min.X + ReadabilityEpsilon) { return First.Min.X - Second.Max.X; }
	return DBL_MAX;
}

[[nodiscard]]
int32 FindPinOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	return Node != nullptr ? Node->Pins.IndexOfByKey(&Pin) : INDEX_NONE;
}

[[nodiscard]]
TOptional<int32> DirectionOrdinalOf(const UEdGraphPin& Pin, const UEdGraphNode& Node)
{
	int32 DirectionOrdinal = 0;
	for (const UEdGraphPin* Candidate : Node.Pins)
	{
		if (Candidate == &Pin) { return DirectionOrdinal; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++DirectionOrdinal; }
	}
	return {};
}

[[nodiscard]]
TOptional<FVector2D> PhysicalPinAnchor(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const FVector2D* Position = Positions.Find(Node);
	if (Node == nullptr || Position == nullptr) { return {}; }
	const FVector2D NodeSize = ResolveNodeSize(*Node, Geometry);
	if (Node->IsA<UK2Node_Knot>()) { return *Position + NodeSize * 0.5; }
	const TOptional<int32> DirectionOrdinal = DirectionOrdinalOf(Pin, *Node);
	if (!DirectionOrdinal.IsSet()) { return {}; }
	return *Position + ResolvePinOffset(Pin, Geometry, NodeSize, *DirectionOrdinal);
}

[[nodiscard]]
TOptional<FVector2D> AverageLinkedPhysicalAnchor(
	const UEdGraphPin& Pin, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* LinkedPin : Pin.LinkedTo)
	{
		const TOptional<FVector2D> Anchor = LinkedPin != nullptr ? PhysicalPinAnchor(*LinkedPin, Geometry, Positions)
																 : TOptional<FVector2D>();
		if (!Anchor.IsSet()) { continue; }
		Sum += *Anchor;
		++Count;
	}
	if (Count == 0) { return {}; }
	return Sum / static_cast<double>(Count);
}

[[nodiscard]]
EKnotTangent PhysicalKnotTangentOf(
	const UEdGraphNode* Node, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr || Knot->GetInputPin() == nullptr || Knot->GetOutputPin() == nullptr)
	{
		return EKnotTangent::Forward;
	}
	return KnotTangentFromAnchors(
		AverageLinkedPhysicalAnchor(*Knot->GetInputPin(), Geometry, Positions),
		AverageLinkedPhysicalAnchor(*Knot->GetOutputPin(), Geometry, Positions),
		PhysicalPinAnchor(*Knot->GetOutputPin(), Geometry, Positions)
	);
}

void ResolvePhysicalWirePaths(
	const UEdGraphPin& CandidateInput,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	TSet<const UEdGraphPin*>& Traversal,
	TArray<FVector2D>& Waypoints,
	TArray<FResolvedPhysicalWirePath>& OutPaths,
	EMeasurement& OutMeasurement
)
{
	if (Traversal.Contains(&CandidateInput))
	{
		OutMeasurement = EMeasurement::Incomplete;
		return;
	}
	Traversal.Add(&CandidateInput);

	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(CandidateInput.GetOwningNodeUnchecked());
	if (Knot == nullptr || !FK2RerouteRouter::IsGeneratedRerouteNode(Knot) || &CandidateInput != Knot->GetInputPin())
	{
		if (CandidateInput.Direction == EGPD_Input)
		{
			FResolvedPhysicalWirePath& Path = OutPaths.AddDefaulted_GetRef();
			Path.InputPin = &CandidateInput;
			Path.Waypoints = Waypoints;
		}
		else
		{
			OutMeasurement = EMeasurement::Incomplete;
		}
		Traversal.Remove(&CandidateInput);
		return;
	}

	const TOptional<FVector2D> KnotCenter = PhysicalPinAnchor(CandidateInput, Geometry, Positions);
	if (!KnotCenter.IsSet())
	{
		OutMeasurement = EMeasurement::Incomplete;
		Traversal.Remove(&CandidateInput);
		return;
	}
	Waypoints.Add(*KnotCenter);
	const UEdGraphPin* KnotOutput = Knot->GetOutputPin();
	if (KnotOutput == nullptr || KnotOutput->LinkedTo.IsEmpty()) { OutMeasurement = EMeasurement::Incomplete; }
	else
	{
		for (const UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
		{
			if (LinkedPin == nullptr)
			{
				OutMeasurement = EMeasurement::Incomplete;
				continue;
			}
			ResolvePhysicalWirePaths(*LinkedPin, Geometry, Positions, Traversal, Waypoints, OutPaths, OutMeasurement);
		}
	}
	Waypoints.Pop(EAllowShrinking::No);
	Traversal.Remove(&CandidateInput);
}

[[nodiscard]]
FPhysicalWireNodeMetrics MeasurePhysicalWireNodeIntersections(
	const UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const EWireCheckShape WireCheckShape,
	const int32 WorkBudget,
	const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides
)
{
	return FPhysicalWireNodeMeter(Graph, Geometry, Positions, WireCheckShape, WorkBudget, PlannedRouteOverrides).Measure();
}

[[nodiscard]]
TConstArrayView<FVector2D> PolylineSegment(const TConstArrayView<FVector2D> Polyline, const int32 SegmentEnd)
{ return TConstArrayView<FVector2D>(Polyline.GetData() + SegmentEnd - 1, 2); }

[[nodiscard]]
bool SegmentsCross(const FPolylinePair& Pair, const int32 FirstSegment, const int32 SecondSegment)
{
	return FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(
		PolylineSegment(Pair.First, FirstSegment), PolylineSegment(Pair.Second, SecondSegment), Pair.IgnoredSharedTerminals
	);
}

[[nodiscard]]
int32 CountRenderedPolylineIntersections(
	TConstArrayView<FVector2D> First, TConstArrayView<FVector2D> Second, TConstArrayView<FVector2D> IgnoredSharedTerminals
)
{
	const FPolylinePair Pair{ First, Second, IgnoredSharedTerminals };
	int32 Count = 0;
	for (int32 FirstSegment = 1; FirstSegment < First.Num(); ++FirstSegment)
	{
		for (int32 SecondSegment = 1; SecondSegment < Second.Num(); ++SecondSegment)
		{
			Count += SegmentsCross(Pair, FirstSegment, SecondSegment) ? 1 : 0;
		}
	}
	return Count;
}

[[nodiscard]]
double HitParameterAlong(const TConstArrayView<FVector2D> Segment, const TConstArrayView<FVector2D> OtherSegment)
{
	const FVector2D Delta = Segment[1] - Segment[0];
	const FVector2D Other = OtherSegment[1] - OtherSegment[0];
	const FVector2D Between = OtherSegment[0] - Segment[0];
	const double Denominator = FVector2D::CrossProduct(Delta, Other);
	const double LengthSquared = Delta.SquaredLength();
	double Parameter = 0.0;
	if (!FMath::IsNearlyZero(Denominator)) { Parameter = FVector2D::CrossProduct(Between, Other) / Denominator; }
	else if (LengthSquared > UE_DOUBLE_SMALL_NUMBER)
	{
		const double From = FVector2D::DotProduct(Between, Delta) / LengthSquared;
		Parameter = FMath::Min(From, From + FVector2D::DotProduct(Other, Delta) / LengthSquared);
	}
	return FMath::Clamp(Parameter, 0.0, 1.0);
}

[[nodiscard]]
FPolylineHit MakePolylineHit(const FPolylinePair& Pair, const int32 FirstSegment, const int32 SecondSegment)
{
	const TConstArrayView<FVector2D> Segment = PolylineSegment(Pair.First, FirstSegment);
	const double Parameter = HitParameterAlong(Segment, PolylineSegment(Pair.Second, SecondSegment));
	return FPolylineHit{ FirstSegment, Parameter, Segment[0] + (Segment[1] - Segment[0]) * Parameter };
}

[[nodiscard]]
TArray<FPolylineHit> CollectPolylineHits(const FPolylinePair& Pair)
{
	TArray<FPolylineHit> Hits;
	for (int32 FirstSegment = 1; FirstSegment < Pair.First.Num(); ++FirstSegment)
	{
		for (int32 SecondSegment = 1; SecondSegment < Pair.Second.Num(); ++SecondSegment)
		{
			if (!SegmentsCross(Pair, FirstSegment, SecondSegment)) { continue; }
			Hits.Add(MakePolylineHit(Pair, FirstSegment, SecondSegment));
		}
	}
	return Hits;
}

void SortAndMergeCoincidentHits(TArray<FPolylineHit>& Hits)
{
	Hits.Sort([](const FPolylineHit& A, const FPolylineHit& B)
			  { return A.Segment != B.Segment ? A.Segment < B.Segment : A.Parameter < B.Parameter; });
	for (int32 Hit = Hits.Num() - 1; Hit > 0; --Hit)
	{
		if (Hits[Hit].Point.Equals(Hits[Hit - 1].Point, 0.5)) { Hits.RemoveAt(Hit); }
	}
}

[[nodiscard]]
TArray<FVector2D, TInlineAllocator<8>> PathBetweenHits(
	const TConstArrayView<FVector2D> First, const FPolylineHit& Previous, const FPolylineHit& Current
)
{
	TArray<FVector2D, TInlineAllocator<8>> Path{ Previous.Point };
	for (int32 Vertex = Previous.Segment; Vertex < Current.Segment; ++Vertex)
	{
		Path.Add(First[Vertex]);
	}
	Path.Add(Current.Point);
	return Path;
}

[[nodiscard]]
int32 CountUnwovenHitGroups(const TArray<FPolylineHit>& Hits, const TConstArrayView<FVector2D> First, const FWeaveProbe& Probe)
{
	int32 Count = 0;
	int32 GroupHits = 1;
	for (int32 Hit = 1; Hit < Hits.Num(); ++Hit)
	{
		if (Probe.StaysNearSecond(PathBetweenHits(First, Hits[Hit - 1], Hits[Hit])))
		{
			++GroupHits;
			continue;
		}
		Count += GroupHits % 2;
		GroupHits = 1;
	}
	return Count + GroupHits % 2;
}

[[nodiscard]]
int32 CountWeaveFreePolylineIntersections(
	TConstArrayView<FVector2D> First,
	TConstArrayView<FVector2D> Second,
	TConstArrayView<FVector2D> IgnoredSharedTerminals,
	const double WeaveDistance
)
{
	TArray<FPolylineHit> Hits = CollectPolylineHits(FPolylinePair{ First, Second, IgnoredSharedTerminals });
	SortAndMergeCoincidentHits(Hits);
	if (Hits.Num() < 2) { return Hits.Num(); }
	return CountUnwovenHitGroups(Hits, First, FWeaveProbe(Second, WeaveDistance));
}

FWireReadabilityMeter::FWireReadabilityMeter(
	const FReadabilityLayout& Layout,
	const FReadabilityLimits& Limits,
	FReadabilityWorkBudget& InWorkBudget,
	FReadabilityMetrics& InMetrics
)
	: Nodes(Layout.Nodes)
	, PinRecords(Layout.PinRecords)
	, Positions(Layout.Positions)
	, MinimumPreferredExecutionGap(Limits.MinimumPreferredExecutionGap)
	, WireCheckShape(Limits.WireCheckShape)
	, WorkBudget(InWorkBudget)
	, Metrics(InMetrics)
	, CrossingWeaveDistance(CVarCrossingWeaveDistance.GetValueOnAnyThread())
{
}

void FWireReadabilityMeter::Measure(const TConstArrayView<FAdapterEdgeRecord> Edges, const EWirePaths WireRoutes)
{
	if (AddWirePaths(Edges, WireRoutes) == EReadabilityBudget::Exhausted) { return; }
	Metrics.MeasuredWirePathCount = WirePaths.Num();
	if (FindWiresThroughNodes() == EReadabilityBudget::Exhausted) { return; }
	CountCrossings();
}

EReadabilityBudget FWireReadabilityMeter::MarkExhausted()
{
	Metrics.bWorkBudgetExhausted = true;
	return EReadabilityBudget::Exhausted;
}

EReadabilityBudget FWireReadabilityMeter::AddWirePaths(const TConstArrayView<FAdapterEdgeRecord> Edges, const EWirePaths WireRoutes)
{
	WirePaths.Reserve(Edges.Num());
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		const TOptional<FPlannedEdgeAnchors> Anchors = PlannedEdgeAnchors(Edge, PinRecords, Positions);
		if (!Anchors.IsSet()) { continue; }
		if (AddWirePath(Edge, Anchors->Output, Anchors->Input, WireRoutes) == EReadabilityBudget::Exhausted)
		{
			return EReadabilityBudget::Exhausted;
		}
	}
	return EReadabilityBudget::Within;
}

TArray<FVector2D> FWireReadabilityMeter::LogicalPointsOf(
	const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, const EWirePaths WireRoutes
)
{
	TArray<FVector2D> LogicalPoints{ OutputAnchor };
	if (WireRoutes == EWirePaths::Planned && !Edge.PlannedRouteWaypoints.IsEmpty())
	{
		LogicalPoints.Append(Edge.PlannedRouteWaypoints);
	}
	else if (Edge.bExistingGeneratedRoute) { LogicalPoints.Append(Edge.ExistingRouteWaypoints); }
	LogicalPoints.Add(InputAnchor);
	return LogicalPoints;
}

double FWireReadabilityMeter::RenderedLengthOf(const TConstArrayView<FVector2D> Points)
{
	double Length = 0.0;
	for (int32 PointIndex = 1; PointIndex < Points.Num(); ++PointIndex)
	{
		Length += FVector2D::Distance(Points[PointIndex - 1], Points[PointIndex]);
	}
	return Length;
}

EReadabilityBudget FWireReadabilityMeter::AddWirePath(
	const FAdapterEdgeRecord& Edge, const FVector2D& OutputAnchor, const FVector2D& InputAnchor, const EWirePaths WireRoutes
)
{
	FMeasuredWirePath& Path = WirePaths.AddDefaulted_GetRef();
	Path.Key = Edge.Key;
	Path.LaneNetKey = Edge.TapOfKey.IsEmpty() ? Edge.Key : Edge.TapOfKey;
	Path.OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
	Path.InputNode = Edge.InputPin->GetOwningNodeUnchecked();
	Path.OutputPin = Edge.OutputPin;
	Path.InputPin = Edge.InputPin;
	Path.bExecution = Edge.bExecution;
	Path.bInputWire = IsInputWire(*Edge.OutputPin, *Edge.InputPin);
	Path.RenderedPoints = FK2RerouteRouter::BuildCheckPolyline(
		LogicalPointsOf(Edge, OutputAnchor, InputAnchor, WireRoutes),
		WireCheckShape,
		FWireEndTangents{ KnotTangentOf(Path.OutputNode, PinRecords, Positions),
						  KnotTangentOf(Path.InputNode, PinRecords, Positions) }
	);
	if (WorkBudget.Charge(Path.RenderedPoints.Num()) == EReadabilityBudget::Exhausted) { return MarkExhausted(); }
	for (const FVector2D& Point : Path.RenderedPoints)
	{
		Path.RenderedBounds += Point;
	}
	AddLengthMetrics(Path, OutputAnchor, InputAnchor);
	const double BackwardDistance = FMath::Max(0.0, OutputAnchor.X - InputAnchor.X);
	if (Edge.bExecution) { AddExecutionDirectionMetrics(Edge, BackwardDistance, OutputAnchor, InputAnchor); }
	else if (!Path.bInputWire) { AddDataDirectionMetrics(Edge.Key, BackwardDistance); }
	return EReadabilityBudget::Within;
}

void FWireReadabilityMeter::AddLengthMetrics(const FMeasuredWirePath& Path, const FVector2D& OutputAnchor, const FVector2D& InputAnchor)
{
	const double Cell = FMath::Max(1.0, MinimumPreferredExecutionGap);
	Metrics.LongWireCount += RenderedLengthOf(Path.RenderedPoints) > ReadabilityWeights::LongWireCells * Cell ? 1 : 0;
	if (!Path.bInputWire) { return; }
	Metrics.InputWireExcessDistance +=
		FMath::Max(0.0, FVector2D::Distance(OutputAnchor, InputAnchor) - ReadabilityWeights::InputWireSlackCells * Cell);
}

void FWireReadabilityMeter::AddExecutionDirectionMetrics(
	const FAdapterEdgeRecord& Edge, const double BackwardDistance, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
)
{
	Metrics.BackwardExecutionDistance += BackwardDistance;
	if (BackwardDistance > ReadabilityEpsilon)
	{
		++Metrics.BackwardExecutionEdgeCount;
		Metrics.BackwardExecutionEdges.Add(Edge.Key);
		Metrics.BackwardExecutionDistances.Add(Edge.Key, BackwardDistance);
	}
	if (Edge.bPreferredAlignment) { AddPreferredAlignmentMetrics(Edge.Key, OutputAnchor, InputAnchor); }
}

void FWireReadabilityMeter::AddPreferredAlignmentMetrics(
	const FString& Key, const FVector2D& OutputAnchor, const FVector2D& InputAnchor
)
{
	const double VerticalError = FMath::Abs(OutputAnchor.Y - InputAnchor.Y);
	Metrics.PreferredExecutionVerticalError += VerticalError;
	const bool bStraight = VerticalError <= ReadabilityEpsilon;
	if (!bStraight)
	{
		++Metrics.NonStraightPreferredExecutionEdgeCount;
		Metrics.NonStraightPreferredExecutionEdges.Add(Key);
	}
	const double HorizontalGap = InputAnchor.X - OutputAnchor.X;
	const bool bForwardButShort = HorizontalGap >= -ReadabilityEpsilon
							   && HorizontalGap < MinimumPreferredExecutionGap - ReadabilityEpsilon;
	if (bStraight && bForwardButShort) { Metrics.InsufficientPreferredExecutionGaps.Add(Key); }
}

void FWireReadabilityMeter::AddDataDirectionMetrics(const FString& Key, const double BackwardDistance)
{
	Metrics.BackwardDataDistance += BackwardDistance;
	if (BackwardDistance <= ReadabilityEpsilon) { return; }
	++Metrics.BackwardDataEdgeCount;
	Metrics.BackwardDataEdges.Add(Key);
	Metrics.BackwardDataDistances.Add(Key, BackwardDistance);
}

bool FWireReadabilityMeter::IsSeparated(const FBox2D& First, const FBox2D& Second)
{
	return First.Max.X < Second.Min.X || Second.Max.X < First.Min.X || First.Max.Y < Second.Min.Y
		|| Second.Max.Y < First.Min.Y;
}

bool FWireReadabilityMeter::IsSeparatedOrTouching(const FBox2D& First, const FBox2D& Second)
{
	return First.Max.X <= Second.Min.X || Second.Max.X <= First.Min.X || First.Max.Y <= Second.Min.Y
		|| Second.Max.Y <= First.Min.Y;
}

EReadabilityBudget FWireReadabilityMeter::FindWiresThroughNodes()
{
	for (const FMeasuredWirePath& Path : WirePaths)
	{
		if (Path.bInputWire) { continue; }
		for (const FAdapterNodeRecord& Node : Nodes)
		{
			if (FindWireThroughNode(Path, Node) == EReadabilityBudget::Exhausted)
			{
				return EReadabilityBudget::Exhausted;
			}
		}
	}
	return EReadabilityBudget::Within;
}

EReadabilityBudget FWireReadabilityMeter::FindWireThroughNode(const FMeasuredWirePath& Path, const FAdapterNodeRecord& Node)
{
	if (Node.Node == Path.OutputNode || Node.Node == Path.InputNode) { return EReadabilityBudget::Within; }
	const FVector2D* Position = Positions.Find(Node.Node);
	if (Position == nullptr) { return EReadabilityBudget::Within; }
	const FBox2D NodeBounds = MakeNodeBox(*Position, Node.Size);
	if (IsSeparatedOrTouching(Path.RenderedBounds, NodeBounds)) { return EReadabilityBudget::Within; }
	for (int32 PointIndex = 1; PointIndex < Path.RenderedPoints.Num(); ++PointIndex)
	{
		if (WorkBudget.Charge(1) == EReadabilityBudget::Exhausted) { return MarkExhausted(); }
		if (SegmentIntersectsBoxInterior(Path.RenderedPoints[PointIndex - 1], Path.RenderedPoints[PointIndex], NodeBounds))
		{
			Metrics.WiresThroughNodes.Add(Path.Key + TEXT("|") + Node.Key);
			break;
		}
	}
	return EReadabilityBudget::Within;
}

void FWireReadabilityMeter::CountCrossings()
{
	for (int32 FirstIndex = 0; FirstIndex < WirePaths.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < WirePaths.Num(); ++SecondIndex)
		{
			if (CountCrossing(WirePaths[FirstIndex], WirePaths[SecondIndex]) == EReadabilityBudget::Exhausted)
			{
				return;
			}
		}
	}
}

bool FWireReadabilityMeter::IsTargetWire(const FMeasuredWirePath& Path)
{ return Path.OutputPin != nullptr && Path.InputPin != nullptr && IsTargetInputWire(*Path.OutputPin, *Path.InputPin); }

bool FWireReadabilityMeter::IsCrossingSkipped(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	if (First.Key == Second.Key || First.LaneNetKey == Second.LaneNetKey) { return true; }
	if (First.InputNode == Second.InputNode && (IsTargetWire(First) || IsTargetWire(Second))) { return true; }
	return IsSeparated(First.RenderedBounds, Second.RenderedBounds);
}

EReadabilityBudget FWireReadabilityMeter::ChargeSegmentPairs(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	const int64 FirstSegmentCount = FMath::Max(0, First.RenderedPoints.Num() - 1);
	const int64 SecondSegmentCount = FMath::Max(0, Second.RenderedPoints.Num() - 1);
	if (SecondSegmentCount > 0 && FirstSegmentCount > WorkBudget.Remaining / SecondSegmentCount)
	{
		return MarkExhausted();
	}
	if (WorkBudget.Charge(FirstSegmentCount * SecondSegmentCount) == EReadabilityBudget::Exhausted)
	{
		return MarkExhausted();
	}
	return EReadabilityBudget::Within;
}

TArray<FVector2D, TInlineAllocator<2>> FWireReadabilityMeter::SharedTerminals(
	const FMeasuredWirePath& First, const FMeasuredWirePath& Second
)
{
	TArray<FVector2D, TInlineAllocator<2>> Terminals;
	if (First.RenderedPoints.IsEmpty() || Second.RenderedPoints.IsEmpty()) { return Terminals; }
	const auto AddTerminal = [&Terminals](const FVector2D& Terminal)
	{
		if (!Terminals.ContainsByPredicate([&Terminal](const FVector2D& Existing) { return Existing.Equals(Terminal); }))
		{
			Terminals.Add(Terminal);
		}
	};
	if (PinsShareRenderedTerminal(First.OutputPin, Second.OutputPin)) { AddTerminal(First.RenderedPoints[0]); }
	if (PinsShareRenderedTerminal(First.OutputPin, Second.InputPin)) { AddTerminal(First.RenderedPoints[0]); }
	if (PinsShareRenderedTerminal(First.InputPin, Second.OutputPin)) { AddTerminal(First.RenderedPoints.Last()); }
	if (PinsShareRenderedTerminal(First.InputPin, Second.InputPin)) { AddTerminal(First.RenderedPoints.Last()); }
	return Terminals;
}

int32 FWireReadabilityMeter::IntersectionsOf(const FMeasuredWirePath& First, const FMeasuredWirePath& Second) const
{
	const TArray<FVector2D, TInlineAllocator<2>> Ignored = SharedTerminals(First, Second);
	if (CrossingWeaveDistance <= 0)
	{
		return CountRenderedPolylineIntersections(First.RenderedPoints, Second.RenderedPoints, Ignored);
	}
	return CountWeaveFreePolylineIntersections(
		First.RenderedPoints, Second.RenderedPoints, Ignored, static_cast<double>(CrossingWeaveDistance)
	);
}

void FWireReadabilityMeter::RecordCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second, const int32 IntersectionCount)
{
	const bool bFirstKeyFirst = First.Key.Compare(Second.Key, ESearchCase::CaseSensitive) < 0;
	const FString PairKey = bFirstKeyFirst ? First.Key + TEXT("|") + Second.Key : Second.Key + TEXT("|") + First.Key;
	if (!First.bExecution && !Second.bExecution)
	{
		Metrics.DataWireCrossings.Add(PairKey);
		Metrics.DataWireCrossingCount += IntersectionCount;
		return;
	}
	Metrics.ExecutionWireCrossings.Add(PairKey);
	Metrics.ExecutionWireCrossingCount += IntersectionCount;
	if (First.bExecution && Second.bExecution) { Metrics.ExecutionOnlyWireCrossingCount += IntersectionCount; }
}

EReadabilityBudget FWireReadabilityMeter::CountCrossing(const FMeasuredWirePath& First, const FMeasuredWirePath& Second)
{
	if (IsCrossingSkipped(First, Second)) { return EReadabilityBudget::Within; }
	if (ChargeSegmentPairs(First, Second) == EReadabilityBudget::Exhausted) { return EReadabilityBudget::Exhausted; }
	const int32 IntersectionCount = IntersectionsOf(First, Second);
	if (IntersectionCount > 0) { RecordCrossing(First, Second, IntersectionCount); }
	return EReadabilityBudget::Within;
}

[[nodiscard]]
TSet<UEdGraphNode*> CollectExecutionRootNodes(const TConstArrayView<FAdapterNodeRecord> Nodes)
{
	TSet<UEdGraphNode*> Roots;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		if (ClassifyExecutionRoot(*Node.Node) == EExecutionRootKind::Root) { Roots.Add(Node.Node); }
	}
	return Roots;
}

void MeasureRootDrift(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions, FReadabilityMetrics& OutMetrics)
{
	for (UEdGraphNode* Root : Roots)
	{
		const TOptional<TPair<FVector2D, FVector2D>> Moved = Positions.Find(Root);
		if (!Moved.IsSet()) { continue; }
		OutMetrics.MaximumExecutionRootHorizontalDrift =
			FMath::Max(OutMetrics.MaximumExecutionRootHorizontalDrift, FMath::Abs(Moved->Key.X - Moved->Value.X));
		OutMetrics.MaximumExecutionRootVerticalDrift =
			FMath::Max(OutMetrics.MaximumExecutionRootVerticalDrift, FMath::Abs(Moved->Key.Y - Moved->Value.Y));
	}
}

[[nodiscard]]
TArray<double> SortedOriginalRootXs(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions)
{
	TArray<double> Xs;
	Xs.Reserve(Roots.Num());
	for (UEdGraphNode* Root : Roots)
	{
		if (const TOptional<TPair<FVector2D, FVector2D>> Moved = Positions.Find(Root)) { Xs.Add(Moved->Key.X); }
	}
	Xs.Sort();
	return Xs;
}

[[nodiscard]]
double MedianOfSorted(const TArray<double>& Sorted)
{
	const int32 Middle = Sorted.Num() / 2;
	return Sorted.Num() % 2 == 0 ? (Sorted[Middle - 1] + Sorted[Middle]) * 0.5 : Sorted[Middle];
}

[[nodiscard]]
double RootColumnDeviationIncrease(const TSet<UEdGraphNode*>& Roots, const FRootPositions& Positions, const double SharedColumn)
{
	double OriginalMaximumDeviation = 0.0;
	double CandidateMaximumDeviation = 0.0;
	for (UEdGraphNode* Root : Roots)
	{
		const TOptional<TPair<FVector2D, FVector2D>> Moved = Positions.Find(Root);
		if (!Moved.IsSet()) { continue; }
		OriginalMaximumDeviation = FMath::Max(OriginalMaximumDeviation, FMath::Abs(Moved->Key.X - SharedColumn));
		CandidateMaximumDeviation = FMath::Max(CandidateMaximumDeviation, FMath::Abs(Moved->Value.X - SharedColumn));
	}
	return CandidateMaximumDeviation - OriginalMaximumDeviation;
}

[[nodiscard]]
int32 CountRootOrderInversions(const TArray<UEdGraphNode*>& Roots, const FRootPositions& Positions)
{
	int32 Inversions = 0;
	for (int32 FirstIndex = 0; FirstIndex < Roots.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Roots.Num(); ++SecondIndex)
		{
			const double OriginalDelta = Positions.Original.FindChecked(Roots[FirstIndex]).Y
									   - Positions.Original.FindChecked(Roots[SecondIndex]).Y;
			const double CandidateDelta = Positions.Candidate.FindChecked(Roots[FirstIndex]).Y
										- Positions.Candidate.FindChecked(Roots[SecondIndex]).Y;
			if (FMath::Abs(OriginalDelta) > ReadabilityEpsilon && OriginalDelta * CandidateDelta < -ReadabilityEpsilon)
			{
				++Inversions;
			}
		}
	}
	return Inversions;
}

void MeasureExecutionRootMovement(
	const TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& OriginalPositions,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const double LayoutCellSize,
	FReadabilityMetrics& OutMetrics
)
{
	const TSet<UEdGraphNode*> Roots = CollectExecutionRootNodes(Nodes);
	const FRootPositions Positions{ OriginalPositions, CandidatePositions };
	MeasureRootDrift(Roots, Positions, OutMetrics);
	const TArray<double> OriginalRootXs = SortedOriginalRootXs(Roots, Positions);
	if (!OriginalRootXs.IsEmpty())
	{
		const double SharedRootColumn = FMath::GridSnap(MedianOfSorted(OriginalRootXs), LayoutCellSize);
		OutMetrics.ExecutionRootColumnDeviationIncrease = RootColumnDeviationIncrease(Roots, Positions, SharedRootColumn);
	}
	OutMetrics.ExecutionRootOrderInversionCount += CountRootOrderInversions(Roots.Array(), Positions);
}

[[nodiscard]]
FReadabilityMetrics MeasureReadability(const FReadabilityLayout& Layout, const FReadabilityLimits& Limits)
{
	FReadabilityMetrics Metrics;
	FReadabilityWorkBudget RemainingWork(Limits.WorkBudget);
	FNodeReadabilityMeter(Layout, Limits.MinimumPreferredExecutionGap, RemainingWork, Metrics).Measure();
	if (!Metrics.bWorkBudgetExhausted)
	{
		FWireReadabilityMeter(Layout, Limits, RemainingWork, Metrics).Measure(Layout.Edges, Limits.WireRoutes);
	}
	return Metrics;
}

[[nodiscard]]
bool IsMateriallyGreater(const double Candidate, const double Original, const double AbsoluteAllowance, const double Ratio)
{ return Candidate > Original * Ratio + AbsoluteAllowance; }

[[nodiscard]]
bool ContainsNewKey(const TSet<FString>& Candidate, const TSet<FString>& Original)
{
	for (const FString& Key : Candidate)
	{
		if (!Original.Contains(Key)) { return true; }
	}
	return false;
}

[[nodiscard]]
FString FindFirstNewKey(const TSet<FString>& Candidate, const TSet<FString>& Original)
{
	TArray<FString> NewKeys;
	for (const FString& Key : Candidate)
	{
		if (!Original.Contains(Key)) { NewKeys.Add(Key); }
	}
	NewKeys.Sort();
	return NewKeys.IsEmpty() ? FString() : NewKeys[0];
}

[[nodiscard]]
FString DescribeEdge(const FAdapterEdgeRecord& Edge)
{
	const UEdGraphNode* OutputNode = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
	const UEdGraphNode* InputNode = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
	return FString::Printf(
		TEXT("%s.%s -> %s.%s"),
		OutputNode != nullptr ? *OutputNode->GetName() : TEXT("<missing>"),
		Edge.OutputPin != nullptr ? *Edge.OutputPin->PinName.ToString() : TEXT("<missing>"),
		InputNode != nullptr ? *InputNode->GetName() : TEXT("<missing>"),
		Edge.InputPin != nullptr ? *Edge.InputPin->PinName.ToString() : TEXT("<missing>")
	);
}

[[nodiscard]]
FString DescribeCrossingPair(const FString& PairKey, TConstArrayView<FAdapterEdgeRecord> Edges)
{
	FString FirstKey;
	FString SecondKey;
	if (!PairKey.Split(TEXT("|"), &FirstKey, &SecondKey)) { return PairKey; }
	const FAdapterEdgeRecord* First =
		Edges.FindByPredicate([&FirstKey](const FAdapterEdgeRecord& Edge) { return Edge.Key == FirstKey; });
	const FAdapterEdgeRecord* Second =
		Edges.FindByPredicate([&SecondKey](const FAdapterEdgeRecord& Edge) { return Edge.Key == SecondKey; });
	if (First == nullptr || Second == nullptr) { return PairKey; }
	return FString::Printf(TEXT("'%s' crosses '%s'"), *DescribeEdge(*First), *DescribeEdge(*Second));
}

[[nodiscard]]
FString FindHardReadabilityRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	const double LocalSpacingCorrection = LayoutCellSize * 2.0;
	if (ContainsNewKey(Candidate.OverlapPairs, Original.OverlapPairs))
	{
		return FString::Printf(
			TEXT("the candidate creates a new node overlap (%s)"),
			*FindFirstNewKey(Candidate.OverlapPairs, Original.OverlapPairs)
		);
	}
	if (ContainsNewKey(Candidate.InsufficientHorizontalNodeGaps, Original.InsufficientHorizontalNodeGaps))
	{
		return FString::Printf(
			TEXT("the candidate creates a sub-cell horizontal node gap (%s)"),
			*FindFirstNewKey(Candidate.InsufficientHorizontalNodeGaps, Original.InsufficientHorizontalNodeGaps)
		);
	}
	if (ContainsNewKey(Candidate.BackwardExecutionEdges, Original.BackwardExecutionEdges))
	{
		return TEXT("the candidate makes execution flow run farther backward");
	}
	for (const TPair<FString, double>& CandidateDistance : Candidate.BackwardExecutionDistances)
	{
		const double* OriginalDistance = Original.BackwardExecutionDistances.Find(CandidateDistance.Key);
		if (OriginalDistance != nullptr && CandidateDistance.Value > *OriginalDistance + LocalSpacingCorrection)
		{
			return TEXT("the candidate makes execution flow run farther backward");
		}
	}
	if (ContainsNewKey(Candidate.NonStraightPreferredExecutionEdges, Original.NonStraightPreferredExecutionEdges)
		|| Candidate.PreferredExecutionVerticalError > Original.PreferredExecutionVerticalError + LayoutCellSize)
	{
		return TEXT("the candidate bends a preferred straight execution connection");
	}
	if (ContainsNewKey(Candidate.InsufficientPreferredExecutionGaps, Original.InsufficientPreferredExecutionGaps))
	{
		return TEXT("the candidate creates a sub-cell gap on a straight execution connection");
	}
	return FString();
}

[[nodiscard]]
FString FindWireThroughNodeRegression(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate)
{
	if (ContainsNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes))
	{
		return FString::Printf(
			TEXT("the candidate makes a wire pass through a new node (%s)"),
			*FindFirstNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes)
		);
	}
	return FString();
}

[[nodiscard]]
FString DescribeNewWireNodeHits(
	const FPhysicalWireNodeMetrics& Original,
	const FPhysicalWireNodeMetrics& Candidate,
	const TMap<UEdGraphNode*, int32>& ExecutionRanks,
	const TMap<const UEdGraphNode*, int32>& Components
)
{
	FWireNodeHitReport Report(ExecutionRanks, Components);
	for (const FPhysicalWireNodeHit& Hit : Candidate.Hits)
	{
		if (!Original.WiresThroughNodes.Contains(Hit.Key)) { Report.Add(Hit); }
	}
	return Report.Describe();
}

[[nodiscard]]
FString FindPhysicalWireNodeRegression(const FPhysicalWireNodeMetrics& Original, const FPhysicalWireNodeMetrics& Candidate)
{
	if (Original.bWorkBudgetExhausted || Candidate.bWorkBudgetExhausted)
	{
		return TEXT("the physical wire/node safety oracle exhausted its deterministic work budget");
	}
	if (Original.bMeasurementIncomplete || Candidate.bMeasurementIncomplete)
	{
		return TEXT("the physical wire/node safety oracle could not measure every real graph link");
	}
	if (ContainsNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes))
	{
		return FString::Printf(
			TEXT("the physical graph gains a new wire-under-node pair (%s)"),
			*FindFirstNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes)
		);
	}
	return FString();
}

[[nodiscard]]
FString FindBackwardDataRegression(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize)
{
	const int32 AllowedBackwardDataIncrease = FMath::Max(1, Original.BackwardDataEdgeCount / 4);
	if (Candidate.BackwardDataEdgeCount > Original.BackwardDataEdgeCount + AllowedBackwardDataIncrease
		|| IsMateriallyGreater(
			Candidate.BackwardDataDistance, Original.BackwardDataDistance, LayoutCellSize * 2.0, MaterialReadabilityRatio
		))
	{
		const bool bImprovesRequiredSpacing =
			Candidate.InsufficientHorizontalNodeGaps.Num() < Original.InsufficientHorizontalNodeGaps.Num()
			|| Candidate.InsufficientPreferredExecutionGaps.Num() < Original.InsufficientPreferredExecutionGaps.Num();
		if (bImprovesRequiredSpacing
			&& Candidate.BackwardDataEdgeCount <= Original.BackwardDataEdgeCount + AllowedBackwardDataIncrease)
		{
			return FString();
		}
		const int32 OriginalStructuralDefects = Original.OverlapPairCount + Original.ExecutionWireCrossingCount
											  + Original.WiresThroughNodes.Num();
		const int32 CandidateStructuralDefects = Candidate.OverlapPairCount + Candidate.ExecutionWireCrossingCount
											   + Candidate.WiresThroughNodes.Num();
		if (OriginalStructuralDefects < 8 || CandidateStructuralDefects * 2 > OriginalStructuralDefects)
		{
			const FString FirstNewEdge = FindFirstNewKey(Candidate.BackwardDataEdges, Original.BackwardDataEdges);
			return FString::Printf(
				TEXT(
					"the candidate introduces materially worse backward data wiring "
					"(edges %d->%d, distance %.0f->%.0f%s%s)"
				),
				Original.BackwardDataEdgeCount,
				Candidate.BackwardDataEdgeCount,
				Original.BackwardDataDistance,
				Candidate.BackwardDataDistance,
				FirstNewEdge.IsEmpty() ? TEXT("") : TEXT(", first new edge "),
				*FirstNewEdge
			);
		}
	}
	return FString();
}

[[nodiscard]]
FReadabilityScoreTerms MakeReadabilityScoreTerms(const FReadabilityMetrics& Metrics)
{
	FReadabilityScoreTerms Terms;
	Terms.ExecutionExecutionCrossings = Metrics.ExecutionOnlyWireCrossingCount;
	Terms.DataExecutionCrossings = Metrics.ExecutionWireCrossingCount - Metrics.ExecutionOnlyWireCrossingCount;
	Terms.DataDataCrossings = Metrics.DataWireCrossingCount;
	Terms.OverlapPairs = Metrics.VisibleOverlapPairCount;
	Terms.WiresThroughNodes = Metrics.WiresThroughNodes.Num();
	Terms.BackwardExecutionEdges = Metrics.BackwardExecutionEdgeCount;
	Terms.NonStraightPreferredExecutionEdges = Metrics.NonStraightPreferredExecutionEdgeCount;
	Terms.InsufficientGaps = Metrics.InsufficientHorizontalNodeGaps.Num()
						   + Metrics.InsufficientPreferredExecutionGaps.Num();
	Terms.BackwardDataEdges = Metrics.BackwardDataEdgeCount;
	Terms.BackwardDataDistance = Metrics.BackwardDataDistance;
	Terms.LongWires = Metrics.LongWireCount;
	Terms.InputWireExcessDistance = Metrics.InputWireExcessDistance;
	return Terms;
}

[[nodiscard]]
int32 CountNewKeys(const TSet<FString>& Candidate, const TSet<FString>& Original)
{
	int32 Count = 0;
	for (const FString& Key : Candidate)
	{
		Count += Original.Contains(Key) ? 0 : 1;
	}
	return Count;
}

[[nodiscard]]
FCrossingTradeoff EvaluateCrossingTradeoff(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	const int32 NewCrossingPairs = CountNewKeys(Candidate.ExecutionWireCrossings, Original.ExecutionWireCrossings)
								 + CountNewKeys(Candidate.DataWireCrossings, Original.DataWireCrossings);
	return EvaluateCrossingTradeoff(
		MakeReadabilityScoreTerms(Original), MakeReadabilityScoreTerms(Candidate), NewCrossingPairs, LayoutCellSize
	);
}

[[nodiscard]]
FString FindCrossingTradeoffRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	const FCrossingTradeoff Tradeoff = EvaluateCrossingTradeoff(Original, Candidate, LayoutCellSize);
	return Tradeoff.IsAccepted()
			 ? FString()
			 : FString::Printf(TEXT("the candidate's crossings are not paid for: %s"), *Tradeoff.Describe());
}

[[nodiscard]]
ERoutesAvoidOtherBranchPaths ReadRoutesAvoidOtherBranchPaths()
{
	return static_cast<ERoutesAvoidOtherBranchPaths>(
		ReadChoiceSwitch(CVarRoutesAvoidOtherBranchPaths, RoutesAvoidOtherBranchPathsChoices, 0)
	);
}

[[nodiscard]]
bool IsAllowedBackwardExecGrowth(const FReadabilityMetrics& Accepted, const FReadabilityMetrics& Candidate, const double LayoutCellSize)
{
	const double AllowanceCells = CVarBackwardExecGrowthAllowanceCells.GetValueOnGameThread();
	if (AllowanceCells <= 0.0 || Candidate.BackwardExecutionEdgeCount > Accepted.BackwardExecutionEdgeCount)
	{
		return false;
	}
	const int32 AcceptedGaps = Accepted.InsufficientHorizontalNodeGaps.Num()
							 + Accepted.InsufficientPreferredExecutionGaps.Num();
	const int32 CandidateGaps = Candidate.InsufficientHorizontalNodeGaps.Num()
							  + Candidate.InsufficientPreferredExecutionGaps.Num();
	return CandidateGaps < AcceptedGaps
		&& Candidate.BackwardExecutionDistance
			   <= Accepted.BackwardExecutionDistance + AllowanceCells * LayoutCellSize + ReadabilityEpsilon;
}

[[nodiscard]]
FString FindMonotonicStepRegression(
	const FReadabilityMetrics& Accepted, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	if ((Candidate.BackwardExecutionEdgeCount > Accepted.BackwardExecutionEdgeCount
		 || Candidate.BackwardExecutionDistance > Accepted.BackwardExecutionDistance + ReadabilityEpsilon)
		&& !IsAllowedBackwardExecGrowth(Accepted, Candidate, LayoutCellSize))
	{
		return FString::Printf(
			TEXT("the step would increase backward execution wiring (edges %d->%d, distance %.0f->%.0f)"),
			Accepted.BackwardExecutionEdgeCount,
			Candidate.BackwardExecutionEdgeCount,
			Accepted.BackwardExecutionDistance,
			Candidate.BackwardExecutionDistance
		);
	}
	if (Candidate.NonStraightPreferredExecutionEdgeCount > Accepted.NonStraightPreferredExecutionEdgeCount
		|| Candidate.PreferredExecutionVerticalError > Accepted.PreferredExecutionVerticalError + ReadabilityEpsilon)
	{
		return FString::Printf(
			TEXT("the step would bend execution wiring (bends %d->%d, error %.0f->%.0f)"),
			Accepted.NonStraightPreferredExecutionEdgeCount,
			Candidate.NonStraightPreferredExecutionEdgeCount,
			Accepted.PreferredExecutionVerticalError,
			Candidate.PreferredExecutionVerticalError
		);
	}
	if (const FCrossingTradeoff Tradeoff = EvaluateCrossingTradeoff(Accepted, Candidate, LayoutCellSize);
		!Tradeoff.IsAccepted())
	{
		return FString::Printf(TEXT("the step's crossings are not paid for: %s"), *Tradeoff.Describe());
	}
	if (Candidate.BackwardDataEdgeCount > Accepted.BackwardDataEdgeCount
		|| Candidate.BackwardDataDistance > Accepted.BackwardDataDistance + ReadabilityEpsilon)
	{
		const bool bImprovesRequiredSpacing =
			Candidate.InsufficientHorizontalNodeGaps.Num() < Accepted.InsufficientHorizontalNodeGaps.Num()
			|| Candidate.InsufficientPreferredExecutionGaps.Num() < Accepted.InsufficientPreferredExecutionGaps.Num();
		if (bImprovesRequiredSpacing && Candidate.BackwardDataEdgeCount <= Accepted.BackwardDataEdgeCount)
		{
			return FString();
		}
		return FString::Printf(
			TEXT("the step would increase backward data wiring (edges %d->%d, distance %.0f->%.0f)"),
			Accepted.BackwardDataEdgeCount,
			Candidate.BackwardDataEdgeCount,
			Accepted.BackwardDataDistance,
			Candidate.BackwardDataDistance
		);
	}
	return FString();
}

[[nodiscard]]
FString FindRootPreservationRegression(const FReadabilityMetrics& Candidate)
{
	if (Candidate.ExecutionRootColumnDeviationIncrease > ReadabilityEpsilon)
	{
		return TEXT("the candidate moves execution graph starts farther from their shared major-grid column");
	}
	if (Candidate.ExecutionRootOrderInversionCount > 0)
	{
		return TEXT("the candidate changes the authored top-to-bottom order of execution graph starts");
	}
	return FString();
}

[[nodiscard]]
bool HasMaterialReadabilityImprovement(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize
)
{
	return Candidate.OverlapPairCount < Original.OverlapPairCount
		|| Candidate.InsufficientHorizontalNodeGaps.Num() < Original.InsufficientHorizontalNodeGaps.Num()
		|| Candidate.BackwardExecutionEdgeCount < Original.BackwardExecutionEdgeCount
		|| Candidate.BackwardExecutionDistance + LayoutCellSize < Original.BackwardExecutionDistance
		|| Candidate.NonStraightPreferredExecutionEdgeCount < Original.NonStraightPreferredExecutionEdgeCount
		|| Candidate.PreferredExecutionVerticalError + LayoutCellSize < Original.PreferredExecutionVerticalError
		|| Candidate.InsufficientPreferredExecutionGaps.Num() < Original.InsufficientPreferredExecutionGaps.Num()
		|| Candidate.BackwardDataEdgeCount < Original.BackwardDataEdgeCount
		|| Candidate.BackwardDataDistance + LayoutCellSize < Original.BackwardDataDistance
		|| Candidate.WiresThroughNodes.Num() < Original.WiresThroughNodes.Num()
		|| Candidate.ExecutionWireCrossingCount < Original.ExecutionWireCrossingCount
		|| Candidate.DataWireCrossingCount < Original.DataWireCrossingCount;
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
		if (ClassifyExecutionRoot(*Node.Node) == EExecutionRootKind::NotRoot) { continue; }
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
	UEdGraphNode* Root, const FAdapterNodeRecord& Record, const double Translation, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions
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
	UEdGraphNode& Root, const double Translation, const TSet<UEdGraphNode*>& AuthoredNodes, TMap<UEdGraphNode*, double>& Translations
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
ETranslationPass AdoptNeighbourTranslationsOnce(TConstArrayView<FAdapterNodeRecord> Nodes, TMap<UEdGraphNode*, double>& Translations)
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
	TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions, const double LayoutCellSize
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
		const FVector2D Delta = CandidatePosition != nullptr ? *CandidatePosition - Node.OriginalPosition
															 : FVector2D::ZeroVector;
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
	return FirstTop < SecondTop + SecondHeight - ReadabilityEpsilon
		&& SecondTop < FirstTop + FirstHeight - ReadabilityEpsilon;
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
bool PreservesAuthoredHorizontalOrder(TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& CandidatePositions)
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
	const int32 StructuralDefects = Original.OverlapPairCount + Original.ExecutionWireCrossingCount
								  + Original.WiresThroughNodes.Num();
	const bool bDenseCrossingField = Original.ExecutionWireCrossingCount * 4 > NodeCount
								  && Original.WiresThroughNodes.Num() * 4 > NodeCount
								  && StructuralDefects * 4 >= NodeCount * 3;
	const bool bSevere = Original.OverlapPairCount > NodeCount * 2 || Original.ExecutionWireCrossingCount > NodeCount * 2
					  || Original.WiresThroughNodes.Num() > NodeCount * 2 || bDenseCrossingField;
	return bSevere ? EOriginalTangle::Severe : EOriginalTangle::Ordinary;
}

[[nodiscard]]
EReadabilityGain ReadabilityGainOf(const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize)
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
	const EHorizontalSpacingGrowth SpacingGrowth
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
	const bool bSpacingExpansion = bBroad && Gain == EReadabilityGain::Material && bPreservesHorizontalOrder
								&& bForwardDrift;
	if (bSpacingExpansion) { return FString(); }
	const FString Flags = FString::Printf(
		TEXT("broad=%s, horizontal-order=%s, local-vertical-drift=%s"),
		bBroad ? TEXT("yes") : TEXT("no"),
		bPreservesHorizontalOrder ? TEXT("yes") : TEXT("no"),
		bForwardDrift ? TEXT("yes") : TEXT("no")
	);
	const EOriginalTangle Tangle = TangleOf(OriginalReadability, Nodes.Num());
	const double MaximumAuthoredMovementRadius = LayoutCellSize * 12.0;
	if (Tangle == EOriginalTangle::Ordinary
		&& Movement.MaximumNormalizedMovement > MaximumAuthoredMovementRadius + ReadabilityEpsilon)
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
		Gain == EReadabilityGain::Material ? TEXT(" despite its readability gain")
										   : TEXT(" without a material readability gain"),
		*Flags
	);
}

[[nodiscard]]
FString FindReadabilityRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const double LayoutCellSize, const ELayoutIntent LayoutIntent
)
{
	if (Original.bWorkBudgetExhausted || Candidate.bWorkBudgetExhausted)
	{
		return TEXT("the graph-wide readability safety check exhausted its deterministic work budget");
	}
	if (FString Reason = FindHardReadabilityRegression(Original, Candidate, LayoutCellSize); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (FString Reason = FindWireThroughNodeRegression(Original, Candidate); !Reason.IsEmpty()) { return Reason; }
	if (FString Reason = FindBackwardDataRegression(Original, Candidate, LayoutCellSize); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (FString Reason = FindCrossingTradeoffRegression(Original, Candidate, LayoutCellSize); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (LayoutIntent == ELayoutIntent::PreserveHuman)
	{
		if (FString Reason = FindRootPreservationRegression(Candidate); !Reason.IsEmpty()) { return Reason; }
	}
	return FString();
}

[[nodiscard]]
FReadabilityLimits LimitsFor(const FReadabilityRules& Rules, const EWirePaths WireRoutes)
{ return { Rules.WorkBudget, Rules.LayoutCellSize, WireRoutes, Rules.WireCheckShape }; }

[[nodiscard]]
FCandidateReadabilityEvaluation EvaluateReadabilityCandidate(
	const FReadabilityEvaluationContext& Context,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const EWirePaths WireRoutes,
	const EHorizontalSpacingGrowth SpacingGrowth
)
{
	FCandidateReadabilityEvaluation Evaluation;
	const FReadabilityRules& Rules = Context.Rules;
	Evaluation.Metrics = MeasureReadability(
		{ Context.ReadabilityNodes, Context.Edges, Context.PinRecords, CandidatePositions }, LimitsFor(Rules, WireRoutes)
	);
	if (!Context.OriginalReadability.bWorkBudgetExhausted && !Evaluation.Metrics.bWorkBudgetExhausted)
	{
		MeasureExecutionRootMovement(
			Context.ReadabilityNodes, Context.OriginalPositions, CandidatePositions, Rules.LayoutCellSize, Evaluation.Metrics
		);
	}
	Evaluation.Regression =
		FindReadabilityRegression(Context.OriginalReadability, Evaluation.Metrics, Rules.LayoutCellSize, Rules.Intent);
	if (Evaluation.Regression.IsEmpty() && Rules.Intent == ELayoutIntent::PreserveHuman)
	{
		Evaluation.Regression = FindAuthoredMovementRegression(
			Context.AuthoredNodes, CandidatePositions, Context.OriginalReadability, Evaluation.Metrics, Rules.LayoutCellSize, SpacingGrowth
		);
	}
	return Evaluation;
}

[[nodiscard]]
TOptional<double> MeasureInputWireLength(
	const FAdapterEdgeRecord& Edge,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	if (Edge.bExecution || Edge.OutputPin == nullptr || Edge.InputPin == nullptr
		|| !IsInputWire(*Edge.OutputPin, *Edge.InputPin))
	{
		return {};
	}
	const TOptional<FPlannedEdgeAnchors> Anchors = PlannedEdgeAnchors(Edge, PinRecords, Positions);
	if (!Anchors.IsSet()) { return {}; }
	return FVector2D::Distance(Anchors->Output, Anchors->Input);
}

[[nodiscard]]
TOptional<FVector2D> MeasureSemanticExtent(TConstArrayView<FAdapterNodeRecord> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions)
{
	FBox2D Bounds(EForceInit::ForceInit);
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>()) { continue; }
		if (const FVector2D* Position = Positions.Find(Node.Node)) { Bounds += MakeNodeBox(*Position, Node.Size); }
	}
	if (!Bounds.bIsValid) { return {}; }
	return Bounds.GetSize();
}

[[nodiscard]]
FFallbackShapeLimits BuildFallbackShapeLimits(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& AuthoredPositions,
	const TMap<UEdGraphNode*, FVector2D>& PrimaryPositions,
	const double LayoutCellSize
)
{
	FFallbackShapeLimits Limits;
	Limits.LayoutCellSize = FMath::Max(1.0, LayoutCellSize);
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		const TOptional<double> Authored = MeasureInputWireLength(Edge, PinRecords, AuthoredPositions);
		const TOptional<double> Primary = MeasureInputWireLength(Edge, PinRecords, PrimaryPositions);
		if (!Authored.IsSet() && !Primary.IsSet()) { continue; }
		Limits.MaximumInputWireLengths.Add(
			Edge.Key, FMath::Max(Authored.Get(0.0), Primary.Get(0.0) + FallbackInputWireSlackCells * Limits.LayoutCellSize)
		);
	}
	const FVector2D AuthoredExtent = MeasureSemanticExtent(Nodes, AuthoredPositions).Get(FVector2D::ZeroVector);
	const FVector2D PrimaryExtent = MeasureSemanticExtent(Nodes, PrimaryPositions).Get(FVector2D::ZeroVector);
	Limits.MaximumExtent =
		FVector2D::Max(AuthoredExtent, PrimaryExtent + FVector2D(FallbackExtentSlackCells * Limits.LayoutCellSize));
	return Limits;
}

[[nodiscard]]
FString FindFallbackShapeRegression(
	const FFallbackShapeLimits& Limits,
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		const double* MaximumLength = Limits.MaximumInputWireLengths.Find(Edge.Key);
		const TOptional<double> Length = MaximumLength != nullptr ? MeasureInputWireLength(Edge, PinRecords, Positions)
																  : TOptional<double>();
		if (Length.IsSet() && Length.GetValue() > *MaximumLength + ReadabilityEpsilon)
		{
			return FString::Printf(
				TEXT(
					"the input wire %s would be %.0f units long, more than the %.0f its authored and formatted "
					"layouts allow"
				),
				*DescribeEdge(Edge),
				Length.GetValue(),
				*MaximumLength
			);
		}
	}
	if (const TOptional<FVector2D> Extent = MeasureSemanticExtent(Nodes, Positions);
		Extent.IsSet()
		&& (Extent->X > Limits.MaximumExtent.X + ReadabilityEpsilon
			|| Extent->Y > Limits.MaximumExtent.Y + ReadabilityEpsilon))
	{
		return FString::Printf(
			TEXT("the layout would grow to %.0f x %.0f, past the %.0f x %.0f its authored and formatted layouts allow"),
			Extent->X,
			Extent->Y,
			Limits.MaximumExtent.X,
			Limits.MaximumExtent.Y
		);
	}
	return FString();
}

[[nodiscard]]
EK2FallbackOutcome RejectedFallbackOutcome(const FConservativeFallbackResult& Fallback)
{
	return Fallback.Readability.bWorkBudgetExhausted ? EK2FallbackOutcome::BudgetExhausted : EK2FallbackOutcome::Rejected;
}

[[nodiscard]]
ELaneRow LaneRowAt(const TConstArrayView<FRerouteLane> Lanes, const double Y, const FVector2D Span)
{
	const bool bTaken = Lanes.ContainsByPredicate(
		[Y, Span](const FRerouteLane& Lane)
		{ return FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Span.X && Lane.Left <= Span.Y; }
	);
	return bTaken ? ELaneRow::Taken : ELaneRow::Free;
}

[[nodiscard]]
ELaneRow RowBesideBox(const double Y, const FBox2D& Box, const double Clearance)
{
	const bool bTooClose = Y < Box.Max.Y + Clearance - ReadabilityEpsilon && Y > Box.Min.Y - Clearance + ReadabilityEpsilon;
	return bTooClose ? ELaneRow::Taken : ELaneRow::Free;
}

[[nodiscard]]
ELaneRow RowBesideObstacles(const TMap<UEdGraphNode*, FBox2D>& Obstacles, const double Y, const FVector2D Span, const double Clearance)
{
	for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
	{
		const FBox2D& Box = Obstacle.Value;
		if (Box.Max.X < Span.X || Box.Min.X > Span.Y) { continue; }
		if (RowBesideBox(Y, Box, Clearance) == ELaneRow::Taken) { return ELaneRow::Taken; }
	}
	return ELaneRow::Free;
}

[[nodiscard]]
EPointInBoxes PointInsideAnyBox(const FVector2D Point, const TConstArrayView<FBox2D> Boxes)
{
	const bool bInside = Boxes.ContainsByPredicate([&Point](const FBox2D& Box) { return Box.IsInside(Point); });
	return bInside ? EPointInBoxes::Inside : EPointInBoxes::Outside;
}

[[nodiscard]]
TArray<FBox2D> ForeignCommentBoxes(
	const TConstArrayView<FKnotNetBand> Bands, const TConstArrayView<const UEdGraphNode*> Ends, const FKnotNetBand& Home
)
{
	TArray<FBox2D> Boxes;
	for (const FKnotNetBand& Band : Bands)
	{
		if (&Band == &Home
			|| !Algo::AllOf(Band.Members, [&Home](const UEdGraphNode* Member) { return Home.Members.Contains(Member); }))
		{
			continue;
		}
		if (Algo::NoneOf(Ends, [&Band](const UEdGraphNode* End) { return Band.Members.Contains(End); }))
		{
			Boxes.Append(Band.Boxes);
		}
	}
	return Boxes;
}

[[nodiscard]]
const FKnotNetBand* FindKnotNetBand(const TConstArrayView<FKnotNetBand> Bands, const TConstArrayView<const UEdGraphNode*> Ends)
{
	const FKnotNetBand* Found = nullptr;
	if (Ends.IsEmpty()) { return Found; }
	for (const FKnotNetBand& Band : Bands)
	{
		const bool bHoldsEnds = Algo::AllOf(Ends, [&Band](const UEdGraphNode* End) { return Band.Members.Contains(End); });
		if (bHoldsEnds && (Found == nullptr || Band.Bottom - Band.Top < Found->Bottom - Found->Top)) { Found = &Band; }
	}
	return Found;
}

[[nodiscard]]
bool IsSlicePrefix(const TConstArrayView<int32> Prefix, const TConstArrayView<int32> Key)
{
	if (Prefix.Num() > Key.Num()) { return false; }
	for (int32 Index = 0; Index < Prefix.Num(); ++Index)
	{
		if (Prefix[Index] != Key[Index]) { return false; }
	}
	return true;
}

[[nodiscard]]
TArray<FBox2D> ForeignSliceBoxes(const FSliceBoxes* Slices, const TConstArrayView<const UEdGraphNode*> Ends)
{
	TArray<FBox2D> Boxes;
	if (Slices == nullptr || Ends.IsEmpty()) { return Boxes; }
	TArray<const TArray<int32>*> EndKeys;
	for (const UEdGraphNode* End : Ends)
	{
		const TArray<int32>* Key = Slices->Keys.Find(End);
		if (Key == nullptr || Key->IsEmpty() || (*Key)[0] != (*Slices->Keys.Find(Ends[0]))[0]) { return Boxes; }
		EndKeys.Add(Key);
	}
	const auto Holds = [&EndKeys](const TConstArrayView<int32> Slice)
	{ return EndKeys.ContainsByPredicate([Slice](const TArray<int32>* Key) { return IsSlicePrefix(Slice, *Key); }); };
	for (const FSliceBox& Slice : Slices->Slices)
	{
		const TConstArrayView<int32> Key(Slice.Key);
		if (!Holds(Key) && Holds(Key.Slice(0, Key.Num() - 1))) { Boxes.Add(Slice.Box); }
	}
	return Boxes;
}

[[nodiscard]]
FSliceBoxes MakeSliceBoxesAt(
	const TMap<const UEdGraphNode*, TArray<int32>>& Keys,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const TMap<UEdGraphNode*, FVector2D>& Sizes
)
{
	FSliceBoxes Boxes;
	Boxes.Keys = Keys;
	for (const TPair<const UEdGraphNode*, TArray<int32>>& Entry : Keys)
	{
		UEdGraphNode* Node = const_cast<UEdGraphNode*>(Entry.Key);
		const FVector2D* Position = Positions.Find(Node);
		const FVector2D* Size = Sizes.Find(Node);
		if (Position == nullptr || Size == nullptr) { continue; }
		const FBox2D NodeBox = MakeNodeBox(*Position, *Size);
		for (int32 Depth = 1; Depth <= Entry.Value.Num(); ++Depth)
		{
			const TConstArrayView<int32> Prefix = MakeArrayView(Entry.Value).Slice(0, Depth);
			FSliceBox* Slice =
				Boxes.Slices.FindByPredicate([Prefix](const FSliceBox& Box)
											 { return Box.Key.Num() == Prefix.Num() && IsSlicePrefix(Box.Key, Prefix); });
			if (Slice == nullptr)
			{
				Slice = &Boxes.Slices.AddDefaulted_GetRef();
				Slice->Key = TArray<int32>(Prefix);
			}
			Slice->Box += NodeBox;
		}
	}
	return Boxes;
}

[[nodiscard]]
FBox2D HomeSliceBox(const FSliceBoxes& Slices, const UEdGraphNode* First, const UEdGraphNode* Second)
{
	const TArray<int32>* FirstKey = Slices.Keys.Find(First);
	const TArray<int32>* SecondKey = Slices.Keys.Find(Second);
	if (FirstKey == nullptr || SecondKey == nullptr || FirstKey->IsEmpty() || SecondKey->IsEmpty()
		|| (*FirstKey)[0] != (*SecondKey)[0])
	{
		return FBox2D(EForceInit::ForceInit);
	}
	int32 Common = 0;
	while (Common < FMath::Min(FirstKey->Num(), SecondKey->Num()) && (*FirstKey)[Common] == (*SecondKey)[Common])
	{
		++Common;
	}
	const TConstArrayView<int32> Prefix = MakeArrayView(*FirstKey).Slice(0, Common);
	for (const FSliceBox& Slice : Slices.Slices)
	{
		if (Slice.Key.Num() == Common && IsSlicePrefix(Slice.Key, Prefix)) { return Slice.Box; }
	}
	return FBox2D(EForceInit::ForceInit);
}

[[nodiscard]]
EPolylineBoxContact SliceBoxesContact(
	const TConstArrayView<FVector2D> Logical, const TConstArrayView<FBox2D> Boxes, const EWireCheckShape Shape
)
{
	if (Boxes.IsEmpty()) { return EPolylineBoxContact::Clear; }
	const TArray<FVector2D> Rendered = FK2RerouteRouter::BuildCheckPolyline(Logical, Shape);
	const FBoundedPolyline Checked = MakeBoundedPolyline(Rendered);
	const bool bEnters =
		Boxes.ContainsByPredicate([&Checked](const FBox2D& Box)
								  { return BoundedPolylineContact(Checked, Box) == EPolylineBoxContact::EntersInterior; });
	return bEnters ? EPolylineBoxContact::EntersInterior : EPolylineBoxContact::Clear;
}

[[nodiscard]]
bool LaneEndsWithCorner(TConstArrayView<FVector2D> Centres)
{
	return Centres.Num() >= 2 && !FMath::IsNearlyEqual(Centres.Last().Y, Centres[0].Y)
		&& FMath::IsNearlyEqual(Centres.Last().X, Centres[Centres.Num() - 2].X);
}

[[nodiscard]]
TArray<FVector2D> KeepLaneEnds(const TArray<FVector2D>& Centres)
{
	if (LaneEndsWithCorner(Centres))
	{
		return Centres.Num() > 3 ? TArray<FVector2D>{ Centres[0], Centres[Centres.Num() - 2], Centres.Last() } : Centres;
	}
	return Centres.Num() > 2 ? TArray<FVector2D>{ Centres[0], Centres.Last() } : Centres;
}

[[nodiscard]]
int32 CountPolylineCrossings(TConstArrayView<FVector2D> Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>> Others)
{
	const FBox2D Bounds = PolylineBounds(Path);
	int32 Count = 0;
	for (const TPair<FBox2D, TArray<FVector2D>>& Other : Others)
	{
		if (!Bounds.Intersect(Other.Key)) { continue; }
		for (int32 Index = 1; Index < Path.Num(); ++Index)
		{
			for (int32 OtherIndex = 1; OtherIndex < Other.Value.Num(); ++OtherIndex)
			{
				const bool bCrosses = SegmentsCrossStrictly(
					Path[Index - 1], Path[Index], Other.Value[OtherIndex - 1], Other.Value[OtherIndex]
				);
				Count += bCrosses ? 1 : 0;
			}
		}
	}
	return Count;
}

[[nodiscard]]
int32 CountWiredPinsPassed(const UEdGraphPin* Pin, const ELaneSide Side)
{
	const UEdGraphNode* Node = Pin != nullptr ? Pin->GetOwningNodeUnchecked() : nullptr;
	if (Node == nullptr) { return 0; }
	int32 Count = 0;
	bool bBeforePin = true;
	for (const UEdGraphPin* Other : Node->Pins)
	{
		if (Other == Pin)
		{
			bBeforePin = false;
			continue;
		}
		if (Other == nullptr || Other->Direction != Pin->Direction || Other->bHidden || Other->LinkedTo.IsEmpty())
		{
			continue;
		}
		Count += bBeforePin == (Side == ELaneSide::Above) ? 1 : 0;
	}
	return Count;
}
}
}
