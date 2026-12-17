// Copyright Unknown Worlds, Inc. All rights reserved.

#include "Benchmark/GraphFormatterBenchmarkMetrics.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2Geometry.h"
#include "K2/K2InputWire.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node_Knot.h"

namespace GraphFormatter::Benchmark
{
namespace MetricsPrivate
{
constexpr double GeometryEpsilon = 1.0;
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;

struct FLogicalPath
{
	const UEdGraphPin* Target = nullptr;
	TArray<FVector2D> Waypoints;
};

struct FWireSample
{
	const UEdGraphNode* Source = nullptr;
	const UEdGraphNode* Target = nullptr;
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;
	FVector2D Start = FVector2D::ZeroVector;
	FVector2D End = FVector2D::ZeroVector;
	TArray<FVector2D> RenderedPoints;
	int32 BendCount = 0;
	bool bExecution = false;
	bool bPrimaryExecution = false;
};

[[nodiscard]]
FVector2D RectSize(const FSlateRect& Rect)
{ return FVector2D(Rect.Right - Rect.Left, Rect.Bottom - Rect.Top); }

[[nodiscard]]
FVector2D ResolveNodeSize(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry)
{
	if (const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		if (NodeGeometry->Bounds.IsSet()) { return RectSize(NodeGeometry->Bounds.GetValue()); }
	}
	if (Node.IsA<UK2Node_Knot>()) { return FVector2D(K2::RerouteKnotWidth, K2::RerouteKnotHeight); }
	return FVector2D(
		Node.NodeWidth > 0 ? static_cast<double>(Node.NodeWidth) : FallbackNodeWidth,
		Node.NodeHeight > 0 ? static_cast<double>(Node.NodeHeight) : FallbackNodeHeight
	);
}

[[nodiscard]]
int32 DirectionOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return 0; }
	int32 Ordinal = 0;
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == &Pin) { break; }
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++Ordinal; }
	}
	return Ordinal;
}

[[nodiscard]]
FVector2D ResolvePinAnchor(const UEdGraphPin& Pin, const K2::FGraphGeometrySnapshot& Geometry)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return FVector2D::ZeroVector; }
	const FVector2D Position(Node->NodePosX, Node->NodePosY);
	if (const K2::FGraphPinGeometrySnapshot* PinGeometry = Geometry.FindPin(&Pin))
	{
		return Position + PinGeometry->NodeOffset;
	}
	const FVector2D Size = ResolveNodeSize(*Node, Geometry);
	if (Node->IsA<UK2Node_Knot>()) { return Position + Size * 0.5; }
	const double MaximumY = FMath::Max(FallbackPinTop, Size.Y - FallbackPinPitch * 0.5);
	const double Y = FMath::Clamp(
		FallbackPinTop + static_cast<double>(DirectionOrdinal(Pin)) * FallbackPinPitch, FallbackPinTop, MaximumY
	);
	return Position + FVector2D(Pin.Direction == EGPD_Input ? 0.0 : Size.X, Y);
}

[[nodiscard]]
bool IsExecutionPin(const UEdGraphPin& Pin)
{ return Pin.PinType.PinCategory == UEdGraphSchema_K2::PC_Exec; }

[[nodiscard]]
bool IsPrimaryExecutionPin(const UEdGraphPin& Pin)
{
	if (!IsExecutionPin(Pin)) { return false; }
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return false; }
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction && IsExecutionPin(*Candidate))
		{
			return Candidate == &Pin;
		}
	}
	return false;
}

void ResolveLogicalPaths(
	const UEdGraphPin& CandidateInput,
	const K2::FGraphGeometrySnapshot& Geometry,
	TSet<const UEdGraphPin*>& Traversal,
	TArray<FVector2D>& Waypoints,
	TArray<FLogicalPath>& OutPaths
)
{
	if (Traversal.Contains(&CandidateInput)) { return; }
	Traversal.Add(&CandidateInput);
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(CandidateInput.GetOwningNodeUnchecked());
	if (Knot == nullptr || &CandidateInput != Knot->GetInputPin())
	{
		FLogicalPath& Path = OutPaths.AddDefaulted_GetRef();
		Path.Target = &CandidateInput;
		Path.Waypoints = Waypoints;
		Traversal.Remove(&CandidateInput);
		return;
	}

	Waypoints.Add(ResolvePinAnchor(CandidateInput, Geometry));
	if (const UEdGraphPin* KnotOutput = Knot->GetOutputPin())
	{
		for (const UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
		{
			if (LinkedPin != nullptr) { ResolveLogicalPaths(*LinkedPin, Geometry, Traversal, Waypoints, OutPaths); }
		}
	}
	Waypoints.Pop(EAllowShrinking::No);
	Traversal.Remove(&CandidateInput);
}

[[nodiscard]]
TArray<FLogicalPath> LogicalPathsFromPin(const UEdGraphPin& Input, const K2::FGraphGeometrySnapshot& Geometry)
{
	TSet<const UEdGraphPin*> Traversal;
	TArray<FVector2D> Waypoints;
	TArray<FLogicalPath> Paths;
	ResolveLogicalPaths(Input, Geometry, Traversal, Waypoints, Paths);
	return Paths;
}

[[nodiscard]]
bool IsMeasuredTarget(const FLogicalPath& Path)
{
	return Path.Target != nullptr && Path.Target->GetOwningNodeUnchecked() != nullptr
		&& Path.Target->Direction == EGPD_Input;
}

[[nodiscard]]
bool IsWireSourceNode(const UEdGraphNode& Node)
{ return !Node.IsA<UEdGraphNode_Comment>() && !Node.IsA<UK2Node_Knot>(); }

[[nodiscard]]
FWireSample CaptureWireSample(const UEdGraphPin& OutputPin, const FLogicalPath& Path, const K2::FGraphGeometrySnapshot& Geometry)
{
	const UEdGraphPin& InputPin = *Path.Target;
	FWireSample Wire;
	Wire.Source = OutputPin.GetOwningNodeUnchecked();
	Wire.Target = InputPin.GetOwningNodeUnchecked();
	Wire.OutputPin = &OutputPin;
	Wire.InputPin = &InputPin;
	Wire.Start = ResolvePinAnchor(OutputPin, Geometry);
	Wire.End = ResolvePinAnchor(InputPin, Geometry);
	Wire.BendCount = Path.Waypoints.Num();
	Wire.bExecution = IsExecutionPin(OutputPin) && IsExecutionPin(InputPin);
	Wire.bPrimaryExecution = Wire.bExecution && IsPrimaryExecutionPin(OutputPin) && IsPrimaryExecutionPin(InputPin);
	TArray<FVector2D> LogicalPoints;
	LogicalPoints.Add(Wire.Start);
	LogicalPoints.Append(Path.Waypoints);
	LogicalPoints.Add(Wire.End);
	Wire.RenderedPoints = K2::FK2RerouteRouter::BuildRenderedPolyline(LogicalPoints);
	return Wire;
}

void AppendOutputWires(const UEdGraphPin& OutputPin, const K2::FGraphGeometrySnapshot& Geometry, TArray<FWireSample>& Wires)
{
	for (const UEdGraphPin* LinkedPin : OutputPin.LinkedTo)
	{
		if (LinkedPin == nullptr) { continue; }
		for (const FLogicalPath& Path : LogicalPathsFromPin(*LinkedPin, Geometry))
		{
			if (IsMeasuredTarget(Path)) { Wires.Add(CaptureWireSample(OutputPin, Path, Geometry)); }
		}
	}
}

[[nodiscard]]
TArray<FWireSample> CaptureWires(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	TArray<FWireSample> Wires;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || !IsWireSourceNode(*Node)) { continue; }
		for (const UEdGraphPin* OutputPin : Node->Pins)
		{
			if (OutputPin != nullptr && OutputPin->Direction == EGPD_Output)
			{
				AppendOutputWires(*OutputPin, Geometry, Wires);
			}
		}
	}
	return Wires;
}

static_assert(GeometryEpsilon == K2::BoxInteriorMargin && GeometryEpsilon == K2::CrossProductMargin);

[[nodiscard]]
FBox2D BenchmarkNodeBox(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry)
{
	const FVector2D Minimum(Node.NodePosX, Node.NodePosY);
	return FBox2D(Minimum, Minimum + ResolveNodeSize(Node, Geometry));
}

[[nodiscard]]
bool PinsShareTerminal(const UEdGraphPin* First, const UEdGraphPin* Second)
{ return First != nullptr && First == Second; }

double MeasureWireLength(const FWireSample& Wire)
{
	double Length = 0.0;
	for (int32 Index = 1; Index < Wire.RenderedPoints.Num(); ++Index)
	{
		Length += FVector2D::Distance(Wire.RenderedPoints[Index - 1], Wire.RenderedPoints[Index]);
	}
	return Length;
}

struct FQualityInputs
{
	const TArray<const UEdGraphNode*>& Nodes;
	const K2::FGraphGeometrySnapshot& Geometry;
	double GridSize = 0.0;
};

void AddNodeGridMetrics(const FVector2D Position, const double GridSize, FGraphQualityMetrics& Metrics)
{
	if (GridSize > GeometryEpsilon)
	{
		Metrics.OffGridXCount += FMath::Abs(FMath::Fmod(Position.X, GridSize)) > GeometryEpsilon ? 1 : 0;
		Metrics.OffGridYCount += FMath::Abs(FMath::Fmod(Position.Y, GridSize)) > GeometryEpsilon ? 1 : 0;
	}
}

void AddNodeMovementMetrics(const UEdGraphNode& Node, const FGraphBenchmarkBaseline& Baseline, FGraphQualityMetrics& Metrics)
{
	const FVector2D* Before = Baseline.NodePositions.Find(Node.NodeGuid);
	if (Before == nullptr) { return; }
	const double Movement = FVector2D::Distance(*Before, FVector2D(Node.NodePosX, Node.NodePosY));
	Metrics.TotalNodeMovement += Movement;
	Metrics.MaximumNodeMovement = FMath::Max(Metrics.MaximumNodeMovement, Movement);
	Metrics.MovedSemanticNodeCount += Movement > GeometryEpsilon ? 1 : 0;
}

void CountNodeOverlaps(const FQualityInputs& Inputs, FGraphQualityMetrics& Metrics)
{
	const TArray<const UEdGraphNode*>& Nodes = Inputs.Nodes;
	for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			const FBox2D First = BenchmarkNodeBox(*Nodes[FirstIndex], Inputs.Geometry);
			const FBox2D Second = BenchmarkNodeBox(*Nodes[SecondIndex], Inputs.Geometry);
			Metrics.NodeOverlapCount += K2::HasPositiveAreaIntersection(First, Second, GeometryEpsilon) ? 1 : 0;
		}
	}
}

void MeasureNodeMetrics(const FQualityInputs& Inputs, const FGraphBenchmarkBaseline& Baseline, FGraphQualityMetrics& Metrics)
{
	FBox2D DrawingBounds(EForceInit::ForceInit);
	for (const UEdGraphNode* Node : Inputs.Nodes)
	{
		const FVector2D Position(Node->NodePosX, Node->NodePosY);
		DrawingBounds += Position;
		DrawingBounds += Position + ResolveNodeSize(*Node, Inputs.Geometry);
		AddNodeGridMetrics(Position, Inputs.GridSize, Metrics);
		AddNodeMovementMetrics(*Node, Baseline, Metrics);
	}
	if (DrawingBounds.bIsValid) { Metrics.DrawingArea = DrawingBounds.GetSize().X * DrawingBounds.GetSize().Y; }
	CountNodeOverlaps(Inputs, Metrics);
}

[[nodiscard]]
bool IsInputWireSample(const FWireSample& Wire)
{ return Wire.OutputPin != nullptr && Wire.InputPin != nullptr && K2::IsInputWire(*Wire.OutputPin, *Wire.InputPin); }

void AddBackwardWireMetrics(const FWireSample& Wire, FGraphQualityMetrics& Metrics)
{
	if (Wire.bExecution && Wire.End.X < Wire.Start.X - GeometryEpsilon) { ++Metrics.BackwardExecutionEdgeCount; }
	if (Wire.bExecution || IsInputWireSample(Wire)) { return; }
	const double BackwardDistance = FMath::Max(0.0, Wire.Start.X - Wire.End.X);
	Metrics.BackwardDataDistance += BackwardDistance;
	Metrics.BackwardDataEdgeCount += BackwardDistance > GeometryEpsilon ? 1 : 0;
}

void AddPrimaryExecutionMetrics(const FWireSample& Wire, const FQualityInputs& Inputs, FGraphQualityMetrics& Metrics)
{
	if (!Wire.bPrimaryExecution) { return; }
	const double VerticalError = FMath::Abs(Wire.End.Y - Wire.Start.Y);
	Metrics.PrimaryExecutionVerticalError += VerticalError;
	Metrics.NonStraightPrimaryExecutionEdgeCount += VerticalError > GeometryEpsilon ? 1 : 0;
	const double SourceRight = Wire.Source->NodePosX + ResolveNodeSize(*Wire.Source, Inputs.Geometry).X;
	const double Gap = static_cast<double>(Wire.Target->NodePosX) - SourceRight;
	const bool bIsStraight = VerticalError <= GeometryEpsilon;
	const bool bIsCloserThanOneCell = Gap >= 0.0 && Gap < Inputs.GridSize - GeometryEpsilon;
	if (bIsStraight && bIsCloserThanOneCell) { ++Metrics.InsufficientExecutionGapCount; }
}

void AddWiresThroughNodes(const FWireSample& Wire, const FQualityInputs& Inputs, FGraphQualityMetrics& Metrics)
{
	if (IsInputWireSample(Wire)) { return; }
	for (const UEdGraphNode* Node : Inputs.Nodes)
	{
		if (Node == Wire.Source || Node == Wire.Target) { continue; }
		const K2::EPolylineBoxContact Contact =
			K2::SegmentsContactWithBoxInterior(Wire.RenderedPoints, BenchmarkNodeBox(*Node, Inputs.Geometry));
		if (Contact == K2::EPolylineBoxContact::EntersInterior) { ++Metrics.WireThroughNodeCount; }
	}
}

void AddWireCrossing(const FWireSample& First, const FWireSample& Second, FGraphQualityMetrics& Metrics)
{
	TArray<FVector2D, TInlineAllocator<2>> IgnoredTerminals;
	if (PinsShareTerminal(First.OutputPin, Second.OutputPin)) { IgnoredTerminals.Add(First.Start); }
	if (PinsShareTerminal(First.InputPin, Second.InputPin)) { IgnoredTerminals.Add(First.End); }
	if (!K2::FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(
			First.RenderedPoints, Second.RenderedPoints, IgnoredTerminals
		))
	{
		return;
	}
	if (First.bExecution || Second.bExecution) { ++Metrics.ExecutionCrossingCount; }
	else
	{
		++Metrics.DataCrossingCount;
	}
}

void AddWirePairCrossings(const TArray<FWireSample>& Wires, FGraphQualityMetrics& Metrics)
{
	for (int32 FirstIndex = 0; FirstIndex < Wires.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Wires.Num(); ++SecondIndex)
		{
			AddWireCrossing(Wires[FirstIndex], Wires[SecondIndex], Metrics);
		}
	}
}

void MeasureWireMetrics(const TArray<FWireSample>& Wires, const FQualityInputs& Inputs, FGraphQualityMetrics& Metrics)
{
	for (const FWireSample& Wire : Wires)
	{
		Metrics.BendCount += Wire.BendCount;
		Metrics.TotalRenderedWireLength += MeasureWireLength(Wire);
		AddBackwardWireMetrics(Wire, Metrics);
		AddPrimaryExecutionMetrics(Wire, Inputs, Metrics);
		AddWiresThroughNodes(Wire, Inputs, Metrics);
	}
	AddWirePairCrossings(Wires, Metrics);
}

void AddRerouteNodeMetrics(const UEdGraphNode& Knot, const FGraphBenchmarkBaseline& Baseline, FGraphQualityMetrics& Metrics)
{
	++Metrics.RerouteNodeCount;
	const FVector2D* Before = Baseline.NodePositions.Find(Knot.NodeGuid);
	if (Before == nullptr) { return; }
	const double Movement = FVector2D::Distance(*Before, FVector2D(Knot.NodePosX, Knot.NodePosY));
	Metrics.TotalRerouteNodeMovement += Movement;
	Metrics.MaximumRerouteNodeMovement = FMath::Max(Metrics.MaximumRerouteNodeMovement, Movement);
	Metrics.MovedRerouteNodeCount += Movement > GeometryEpsilon ? 1 : 0;
}

double CalculateCompositePenalty(const FGraphQualityMetrics& Metrics)
{
	return Metrics.NodeOverlapCount * 5000.0 + Metrics.BackwardExecutionEdgeCount * 1500.0
		 + Metrics.WireThroughNodeCount * 1000.0 + Metrics.ExecutionCrossingCount * 750.0 + Metrics.DataCrossingCount * 250.0
		 + Metrics.NonStraightPrimaryExecutionEdgeCount * 175.0 + Metrics.InsufficientExecutionGapCount * 125.0
		 + Metrics.BackwardDataEdgeCount * 100.0 + Metrics.OffGridXCount * 25.0 + Metrics.OffGridYCount * 10.0
		 + Metrics.PrimaryExecutionVerticalError * 0.5 + Metrics.BackwardDataDistance * 0.1 + Metrics.BendCount * 5.0
		 + Metrics.AddedRerouteNodeCount * 750.0 + Metrics.TotalRenderedWireLength * 0.001
		 + Metrics.TotalNodeMovement * 0.05 + Metrics.TotalRerouteNodeMovement * 0.025;
}
} // namespace MetricsPrivate

FGraphBenchmarkBaseline CaptureBaseline(const UEdGraph& Graph)
{
	FGraphBenchmarkBaseline Baseline;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && Node->IsA<UK2Node_Knot>()) { ++Baseline.RerouteNodeCount; }
		if (Node != nullptr && Node->NodeGuid.IsValid())
		{
			Baseline.NodePositions.Add(Node->NodeGuid, FVector2D(Node->NodePosX, Node->NodePosY));
		}
	}
	return Baseline;
}

FGraphQualityMetrics MeasureGraphQuality(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry, const FGraphBenchmarkBaseline& Baseline, const double GridSize
)
{
	FGraphQualityMetrics Metrics;
	TArray<const UEdGraphNode*> Nodes;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>()) { continue; }
		if (Node->IsA<UK2Node_Knot>()) { MetricsPrivate::AddRerouteNodeMetrics(*Node, Baseline, Metrics); }
		else
		{
			Nodes.Add(Node);
		}
	}
	Metrics.SemanticNodeCount = Nodes.Num();
	Metrics.AddedRerouteNodeCount = FMath::Max(0, Metrics.RerouteNodeCount - Baseline.RerouteNodeCount);
	const TArray<MetricsPrivate::FWireSample> Wires = MetricsPrivate::CaptureWires(Graph, Geometry);
	Metrics.LogicalWireCount = Wires.Num();
	const MetricsPrivate::FQualityInputs Inputs{ Nodes, Geometry, GridSize };
	MetricsPrivate::MeasureNodeMetrics(Inputs, Baseline, Metrics);
	MetricsPrivate::MeasureWireMetrics(Wires, Inputs, Metrics);
	Metrics.CompositePenalty = MetricsPrivate::CalculateCompositePenalty(Metrics);
	return Metrics;
}

namespace
{
struct FComparisonGeometryCounts
{
	int32 MeasurableNodes = 0;
	int32 MeasuredNodes = 0;
	int32 SlateSizedNodes = 0;
	int32 LinkedPins = 0;
	int32 UnanchoredLinkedPins = 0;
};

enum class EComparisonGeometry : uint8
{
	Ready,
	Incomplete,
};

void CountLinkedPinAnchors(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FComparisonGeometryCounts& Counts)
{
	// WHY: ResolvePinAnchor places knot pins at the knot centre, and detached capture records no knot pin anchors.
	if (Node.IsA<UK2Node_Knot>()) { return; }
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		if (Pin == nullptr || Pin->bHidden || Pin->LinkedTo.IsEmpty()) { continue; }
		++Counts.LinkedPins;
		Counts.UnanchoredLinkedPins += Geometry.FindPin(Pin) == nullptr ? 1 : 0;
	}
}

void CountComparisonNode(const UEdGraphNode& Node, const K2::FGraphGeometrySnapshot& Geometry, FComparisonGeometryCounts& Counts)
{
	++Counts.MeasurableNodes;
	if (const K2::FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		const K2::EGraphNodeSizeSource SizeSource = NodeGeometry->SizeSource;
		Counts.MeasuredNodes += NodeGeometry->HasBounds() ? 1 : 0;
		Counts.SlateSizedNodes += SizeSource == K2::EGraphNodeSizeSource::SlateGeometry
									   || SizeSource == K2::EGraphNodeSizeSource::DetachedWidget
									? 1
									: 0;
	}
	CountLinkedPinAnchors(Node, Geometry, Counts);
}

[[nodiscard]]
FComparisonGeometryCounts CountComparisonGeometry(const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry)
{
	FComparisonGeometryCounts Counts;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		const UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>()) { CountComparisonNode(*Node, Geometry, Counts); }
	}
	return Counts;
}

[[nodiscard]]
EComparisonGeometry JudgeComparisonGeometry(const FComparisonGeometryCounts& Counts, const K2::FGraphGeometrySnapshot& Geometry)
{
	const bool bReady = Geometry.IsReady() && Counts.MeasuredNodes == Counts.MeasurableNodes
					 && Counts.SlateSizedNodes > 0 && Counts.UnanchoredLinkedPins == 0;
	return bReady ? EComparisonGeometry::Ready : EComparisonGeometry::Incomplete;
}

[[nodiscard]]
const TCHAR* DescribeSnapshotStatus(const K2::EGraphGeometrySnapshotStatus Status) noexcept
{
	switch (Status)
	{
		case K2::EGraphGeometrySnapshotStatus::Ready:
			return TEXT("ready");
		case K2::EGraphGeometrySnapshotStatus::NeedsRetry:
			return TEXT("waiting for Slate geometry");
		case K2::EGraphGeometrySnapshotStatus::InvalidInput:
			return TEXT("invalid input");
	}
	return TEXT("unknown");
}
} // namespace

TValueOrError<void, FString> ValidateGeometryForComparison(
	const UEdGraph& Graph, const K2::FGraphGeometrySnapshot& Geometry
)
{
	const FComparisonGeometryCounts Counts = CountComparisonGeometry(Graph, Geometry);
	if (JudgeComparisonGeometry(Counts, Geometry) == EComparisonGeometry::Ready) { return MakeValue(); }
	return MakeError(
		FString::Printf(
			TEXT(
				"Benchmark geometry is not ready (snapshot %s): %d/%d graph nodes have bounds, %d use current Slate "
				"tick "
				"geometry, and %d of %d linked pins have no captured anchor. Wait for one editor frame and retry."
			),
			DescribeSnapshotStatus(Geometry.Status),
			Counts.MeasuredNodes,
			Counts.MeasurableNodes,
			Counts.SlateSizedNodes,
			Counts.UnanchoredLinkedPins,
			Counts.LinkedPins
		)
	);
}
} // namespace GraphFormatter::Benchmark
