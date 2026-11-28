/*---------------------------------------------------------------------------------------------
 * Copyright (c) Howaajin. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/GraphGeometrySnapshot.h"

#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "Framework/Application/SlateApplication.h"
#include "K2Node_Knot.h"
#include "NodeFactory.h"
#include "SGraphNode.h"
#include "SGraphPanel.h"
#include "SGraphPin.h"

namespace GraphFormatter::K2
{
namespace
{
constexpr double MinimumGeometryExtent = 0.01;
constexpr double PositionAgreementTolerance = 0.5;
constexpr double MaximumPinOverflow = 128.0;

[[nodiscard]]
FVector2D ToVector2D(const FVector2f Value) noexcept
{ return FVector2D{ static_cast<double>(Value.X), static_cast<double>(Value.Y) }; }

[[nodiscard]]
bool IsFinite(const FVector2D Value) noexcept
{ return FMath::IsFinite(Value.X) && FMath::IsFinite(Value.Y); }

[[nodiscard]]
bool IsUsableSize(const FVector2D Size) noexcept
{ return IsFinite(Size) && Size.X > MinimumGeometryExtent && Size.Y > MinimumGeometryExtent; }

[[nodiscard]]
bool IsInsideNodeAllowance(const FVector2D Offset, const FVector2D NodeSize) noexcept
{
	return Offset.X >= -MaximumPinOverflow && Offset.Y >= -MaximumPinOverflow
		&& Offset.X <= NodeSize.X + MaximumPinOverflow && Offset.Y <= NodeSize.Y + MaximumPinOverflow;
}

void AddDiagnostic(
	FGraphGeometrySnapshot& Snapshot,
	const EGraphGeometryDiagnosticCode Code,
	const EGraphGeometryDiagnosticSeverity Severity,
	const UEdGraphNode* Node,
	const UEdGraphPin* Pin,
	FString Detail
)
{
	FGraphGeometryDiagnostic Diagnostic;
	Diagnostic.Code = Code;
	Diagnostic.Severity = Severity;
	Diagnostic.NodeGuid = Node != nullptr ? Node->NodeGuid : FGuid{};
	Diagnostic.PinId = Pin != nullptr ? Pin->PinId : FGuid{};
	Diagnostic.Detail = MoveTemp(Detail);
	Snapshot.Diagnostics.Add(MoveTemp(Diagnostic));

	if (Severity == EGraphGeometryDiagnosticSeverity::Error)
	{
		Snapshot.Status = EGraphGeometrySnapshotStatus::InvalidInput;
	}
	else if (Severity == EGraphGeometryDiagnosticSeverity::Retryable && Snapshot.Status == EGraphGeometrySnapshotStatus::Ready)
	{
		Snapshot.Status = EGraphGeometrySnapshotStatus::NeedsRetry;
	}
}

[[nodiscard]]
TOptional<FVector2D> ResolveSlateGraphPosition(
	const SGraphPanel& Panel, const FGeometry& PanelGeometry, const FGeometry& NodeGeometry, const bool bPanelGeometryUsable
)
{
	if (!bPanelGeometryUsable) { return {}; }

	const FVector2f NodeAbsolutePosition = NodeGeometry.GetAbsolutePosition();
	const FVector2f NodePanelPosition = PanelGeometry.AbsoluteToLocal(NodeAbsolutePosition);
	const FVector2D NodeGraphPosition = ToVector2D(Panel.PanelCoordToGraphCoord(NodePanelPosition));
	return IsFinite(NodeGraphPosition) ? TOptional<FVector2D>{ NodeGraphPosition } : TOptional<FVector2D>{};
}

[[nodiscard]]
TOptional<FVector2D> ResolveNodeSize(
	const UEdGraphNode& Node, const SGraphNode& NodeWidget, const FVector2D SlateSize, EGraphNodeSizeSource& OutSource
)
{
	if (IsUsableSize(SlateSize))
	{
		OutSource = EGraphNodeSizeSource::SlateGeometry;
		return SlateSize;
	}

	const FVector2D DesiredSize = ToVector2D(NodeWidget.GetDesiredSize());
	if (IsUsableSize(DesiredSize))
	{
		OutSource = EGraphNodeSizeSource::DesiredSize;
		return DesiredSize;
	}

	const FVector2D PersistedSize{ static_cast<double>(Node.NodeWidth), static_cast<double>(Node.NodeHeight) };
	if (IsUsableSize(PersistedSize))
	{
		OutSource = EGraphNodeSizeSource::PersistedNode;
		return PersistedSize;
	}

	OutSource = EGraphNodeSizeSource::Unavailable;
	return {};
}

struct FDetachedNodeMeasure
{
	FVector2D Size = FVector2D::ZeroVector;
	TMap<const UEdGraphPin*, FVector2D> PinOffsets;
	int32 VisiblePinCount = 0;
};

/**
 * WORKAROUND: panel tick geometry depends on zoom. Below full detail, pin names and add-pin buttons
 * collapse (SGraphPin::UseLowDetailPinNames, SGraphNode::IsAddPinButtonVisible), so a zoomed-out
 * node measures up to ~200 units narrower than it draws at 1:1, and culled nodes keep stale
 * geometry. A widget with no owner panel reports DefaultDetail, so it measures the 1:1 layout.
 */
[[nodiscard]]
TOptional<FDetachedNodeMeasure> MeasureDetachedNode(UEdGraphNode& Node)
{
	if (Node.IsA<UEdGraphNode_Comment>() || !FSlateApplication::IsInitialized()) { return {}; }
	const TSharedPtr<SGraphNode> Widget = FNodeFactory::CreateNodeWidget(&Node);
	if (!Widget.IsValid()) { return {}; }
	Widget->SlatePrepass(1.0f);
	FDetachedNodeMeasure Measure;
	Measure.Size = ToVector2D(Widget->GetDesiredSize());
	if (!IsUsableSize(Measure.Size)) { return {}; }
	// Both knot pins overlay at the knot centre, which is the formatter's knot wire model; edge
	// anchors of those overlaid pin widgets would misplace every aligned reroute by half a knot.
	if (Node.IsA<UK2Node_Knot>()) { return Measure; }

	TSet<TSharedRef<SWidget>> PinWidgets;
	TMap<TSharedRef<SWidget>, const UEdGraphPin*> PinsByWidget;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		const TSharedPtr<SGraphPin> PinWidget = Pin != nullptr ? Widget->FindWidgetForPin(const_cast<UEdGraphPin*>(Pin))
															   : nullptr;
		if (!PinWidget.IsValid() || !PinWidget->GetVisibility().IsVisible()) { continue; }
		PinWidgets.Add(PinWidget.ToSharedRef());
		PinsByWidget.Add(PinWidget.ToSharedRef(), Pin);
	}
	Measure.VisiblePinCount = PinWidgets.Num();
	const FGeometry Root = FGeometry::MakeRoot(FVector2f(Measure.Size), FSlateLayoutTransform());
	TMap<TSharedRef<SWidget>, FArrangedWidget> Arranged;
	TArray<FArrangedWidget> Pending{ FArrangedWidget(Widget.ToSharedRef(), Root) };
	for (int32 Index = 0; Index < Pending.Num() && Arranged.Num() < PinWidgets.Num(); ++Index)
	{
		FArrangedChildren Children(EVisibility::Visible);
		Pending[Index].Widget->ArrangeChildren(Pending[Index].Geometry, Children);
		for (int32 Child = 0; Child < Children.Num(); ++Child)
		{
			const FArrangedWidget& ChildWidget = Children[Child];
			if (PinWidgets.Contains(ChildWidget.Widget)) { Arranged.Add(ChildWidget.Widget, ChildWidget); }
			else
			{
				Pending.Add(ChildWidget);
			}
		}
	}
	for (const TPair<TSharedRef<SWidget>, FArrangedWidget>& Pair : Arranged)
	{
		const UEdGraphPin* Pin = PinsByWidget.FindRef(Pair.Key);
		if (Pin == nullptr) { continue; }
		const float HorizontalCoordinate = Pin->Direction == EGPD_Input ? 0.0f : 1.0f;
		const FVector2f Anchor =
			Pair.Value.Geometry.GetAbsolutePositionAtCoordinates(FVector2f{ HorizontalCoordinate, 0.5f });
		const FVector2D Offset = ToVector2D(Root.AbsoluteToLocal(Anchor));
		if (IsFinite(Offset) && IsInsideNodeAllowance(Offset, Measure.Size)) { Measure.PinOffsets.Add(Pin, Offset); }
	}
	return Measure;
}

void AddDetachedNode(
	FGraphGeometrySnapshot& Snapshot, UEdGraphNode& Node, FGraphNodeGeometrySnapshot NodeSnapshot, const FDetachedNodeMeasure& Measure
)
{
	NodeSnapshot.SizeSource = EGraphNodeSizeSource::DetachedWidget;
	NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, Measure.Size);
	++Snapshot.CapturedNodeBoundsCount;
	Snapshot.RequestedVisiblePinCount += Measure.VisiblePinCount;
	for (const TPair<const UEdGraphPin*, FVector2D>& Pin : Measure.PinOffsets)
	{
		FGraphPinGeometrySnapshot PinSnapshot;
		PinSnapshot.PinId = Pin.Key->PinId;
		PinSnapshot.NodeGuid = Node.NodeGuid;
		PinSnapshot.NodeOffset = Pin.Value;
		PinSnapshot.Anchor = NodeSnapshot.Position + Pin.Value;
		Snapshot.Pins.Add(Pin.Key, MoveTemp(PinSnapshot));
		++Snapshot.CapturedPinCount;
	}
	if (Measure.PinOffsets.Num() < Measure.VisiblePinCount)
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::PinGeometryUnavailable,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			nullptr,
			FString::Printf(
				TEXT("Node '%s': %d of %d visible pins could not be arranged in its detached widget."),
				*Node.GetName(),
				Measure.VisiblePinCount - Measure.PinOffsets.Num(),
				Measure.VisiblePinCount
			)
		);
	}
	Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
}

[[nodiscard]]
TOptional<FVector2D> ResolvePersistedNodeSize(const UEdGraphNode& Node) noexcept
{
	const FVector2D Size{ static_cast<double>(Node.NodeWidth), static_cast<double>(Node.NodeHeight) };
	return IsUsableSize(Size) ? TOptional<FVector2D>{ Size } : TOptional<FVector2D>{};
}

void CapturePin(
	FGraphGeometrySnapshot& Snapshot,
	const UEdGraphNode& Node,
	const SGraphNode& NodeWidget,
	const FGeometry& NodeGeometry,
	const FVector2D NodePosition,
	const FVector2D NodeSize,
	UEdGraphPin* Pin
)
{
	if (Pin == nullptr)
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NullPin,
			EGraphGeometryDiagnosticSeverity::Error,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' contains a null pin."), *Node.GetName())
		);
		return;
	}

	const TSharedPtr<SGraphPin> PinWidget = NodeWidget.FindWidgetForPin(Pin);
	if (!PinWidget.IsValid())
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::MissingPinWidget,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			Pin,
			FString::Printf(TEXT("No Slate widget is available for pin '%s'."), *Pin->PinName.ToString())
		);
		return;
	}

	if (!PinWidget->GetVisibility().IsVisible())
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::PinNotVisible,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			Pin,
			FString::Printf(TEXT("Pin '%s' is not visible and has no visual anchor."), *Pin->PinName.ToString())
		);
		return;
	}

	++Snapshot.RequestedVisiblePinCount;
	const FGeometry& PinGeometry = PinWidget->GetTickSpaceGeometry();
	const FVector2D PinSize = ToVector2D(PinGeometry.GetLocalSize());
	if (!IsUsableSize(PinSize))
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::PinGeometryUnavailable,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			Pin,
			FString::Printf(TEXT("Pin '%s' has missing or zero tick geometry."), *Pin->PinName.ToString())
		);
		return;
	}

	const float HorizontalCoordinate = Pin->Direction == EGPD_Input ? 0.0f : 1.0f;
	const FVector2f PinAnchorAbsolute =
		PinGeometry.GetAbsolutePositionAtCoordinates(FVector2f{ HorizontalCoordinate, 0.5f });
	const FVector2D NodeOffset = ToVector2D(NodeGeometry.AbsoluteToLocal(PinAnchorAbsolute));
	if (!IsFinite(NodeOffset) || !IsInsideNodeAllowance(NodeOffset, NodeSize))
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::PinAnchorOutsideNode,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			Pin,
			FString::Printf(TEXT("Pin '%s' tick geometry is stale or outside its node."), *Pin->PinName.ToString())
		);
		return;
	}

	FGraphPinGeometrySnapshot PinSnapshot;
	PinSnapshot.PinId = Pin->PinId;
	PinSnapshot.NodeGuid = Node.NodeGuid;
	PinSnapshot.NodeOffset = NodeOffset;
	PinSnapshot.Anchor = NodePosition + NodeOffset;
	Snapshot.Pins.Add(Pin, MoveTemp(PinSnapshot));
	++Snapshot.CapturedPinCount;
}

void CaptureNode(
	FGraphGeometrySnapshot& Snapshot,
	const SGraphPanel& Panel,
	const FGeometry& PanelGeometry,
	const bool bPanelGeometryUsable,
	UEdGraphNode& Node
)
{
	FGraphNodeGeometrySnapshot NodeSnapshot;
	NodeSnapshot.NodeGuid = Node.NodeGuid;
	NodeSnapshot.PersistedPosition = FVector2D{ static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY) };
	NodeSnapshot.Position = NodeSnapshot.PersistedPosition;

	if (!Node.NodeGuid.IsValid())
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::InvalidNodeGuid,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' has no valid GUID."), *Node.GetName())
		);
	}

	const TSharedPtr<SGraphNode> NodeWidget = Panel.GetNodeWidgetFromGuid(Node.NodeGuid);
	if (!NodeWidget.IsValid())
	{
		const TOptional<FVector2D> PersistedSize = ResolvePersistedNodeSize(Node);
		if (PersistedSize.IsSet())
		{
			NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, PersistedSize.GetValue());
			NodeSnapshot.SizeSource = EGraphNodeSizeSource::PersistedNode;
			++Snapshot.CapturedNodeBoundsCount;
		}
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::MissingNodeWidget,
			PersistedSize.IsSet() ? EGraphGeometryDiagnosticSeverity::Info : EGraphGeometryDiagnosticSeverity::Retryable,
			&Node,
			nullptr,
			FString::Printf(TEXT("No Slate widget is available for node '%s'."), *Node.GetName())
		);
		Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
		return;
	}

	if (NodeWidget->GetNodeObj() != &Node)
	{
		const TOptional<FVector2D> PersistedSize = ResolvePersistedNodeSize(Node);
		if (PersistedSize.IsSet())
		{
			NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, PersistedSize.GetValue());
			NodeSnapshot.SizeSource = EGraphNodeSizeSource::PersistedNode;
			++Snapshot.CapturedNodeBoundsCount;
		}
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NodeWidgetMismatch,
			PersistedSize.IsSet() ? EGraphGeometryDiagnosticSeverity::Info : EGraphGeometryDiagnosticSeverity::Retryable,
			&Node,
			nullptr,
			FString::Printf(TEXT("The Slate widget for node '%s' references another graph node."), *Node.GetName())
		);
		Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
		return;
	}

	const FGeometry& NodeGeometry = NodeWidget->GetTickSpaceGeometry();
	const FVector2D SlateSize = ToVector2D(NodeGeometry.GetLocalSize());
	const TOptional<FVector2D> SlatePosition =
		ResolveSlateGraphPosition(Panel, PanelGeometry, NodeGeometry, bPanelGeometryUsable);
	if (SlatePosition.IsSet() && SlatePosition.GetValue().Equals(NodeSnapshot.PersistedPosition, PositionAgreementTolerance))
	{
		NodeSnapshot.Position = SlatePosition.GetValue();
		NodeSnapshot.PositionSource = EGraphNodePositionSource::SlateGeometry;
	}
	else
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NodePositionFallback,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' is using its persisted NodePosX/Y position."), *Node.GetName())
		);
	}

	if (const TOptional<FDetachedNodeMeasure> Detached = MeasureDetachedNode(Node); Detached.IsSet())
	{
		AddDetachedNode(Snapshot, Node, MoveTemp(NodeSnapshot), Detached.GetValue());
		return;
	}

	const TOptional<FVector2D> NodeSize = ResolveNodeSize(Node, *NodeWidget, SlateSize, NodeSnapshot.SizeSource);
	if (!NodeSize.IsSet())
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NodeGeometryUnavailable,
			EGraphGeometryDiagnosticSeverity::Retryable,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' has no usable Slate, desired, or persisted size."), *Node.GetName())
		);
		Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
		return;
	}

	if (NodeSnapshot.SizeSource != EGraphNodeSizeSource::SlateGeometry)
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NodeSizeFallback,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' is using a fallback size."), *Node.GetName())
		);
	}

	NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, NodeSize.GetValue());
	++Snapshot.CapturedNodeBoundsCount;

	const bool bNodeTickGeometryUsable = IsUsableSize(SlateSize);
	if (bNodeTickGeometryUsable)
	{
		for (UEdGraphPin* Pin : Node.Pins)
		{
			CapturePin(Snapshot, Node, *NodeWidget, NodeGeometry, NodeSnapshot.Position, NodeSize.GetValue(), Pin);
		}
	}

	Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
}
} // namespace

const TCHAR* DescribeGraphGeometryDiagnostic(const EGraphGeometryDiagnosticCode Code) noexcept
{
	switch (Code)
	{
		case EGraphGeometryDiagnosticCode::MissingPanelGraph:
			return TEXT("The graph panel has no graph object");
		case EGraphGeometryDiagnosticCode::PanelGeometryUnavailable:
			return TEXT("The graph panel has missing or zero tick geometry");
		case EGraphGeometryDiagnosticCode::NullNode:
			return TEXT("The capture request contains a null node");
		case EGraphGeometryDiagnosticCode::NodeOutsidePanelGraph:
			return TEXT("The requested node does not belong to the panel graph");
		case EGraphGeometryDiagnosticCode::InvalidNodeGuid:
			return TEXT("The requested node has no valid GUID");
		case EGraphGeometryDiagnosticCode::MissingNodeWidget:
			return TEXT("The requested node has no Slate widget");
		case EGraphGeometryDiagnosticCode::NodeWidgetMismatch:
			return TEXT("The node GUID resolved to a widget for another node");
		case EGraphGeometryDiagnosticCode::NodePositionFallback:
			return TEXT("The node is using its persisted position");
		case EGraphGeometryDiagnosticCode::NodeSizeFallback:
			return TEXT("The node is using a fallback size");
		case EGraphGeometryDiagnosticCode::NodeGeometryUnavailable:
			return TEXT("The node has no usable size");
		case EGraphGeometryDiagnosticCode::NullPin:
			return TEXT("The node contains a null pin");
		case EGraphGeometryDiagnosticCode::MissingPinWidget:
			return TEXT("The pin has no Slate widget");
		case EGraphGeometryDiagnosticCode::PinNotVisible:
			return TEXT("The pin is not visible");
		case EGraphGeometryDiagnosticCode::PinGeometryUnavailable:
			return TEXT("The pin has missing or zero tick geometry");
		case EGraphGeometryDiagnosticCode::PinAnchorOutsideNode:
			return TEXT("The pin anchor is stale or outside its node");
	}
	return TEXT("Unknown graph geometry diagnostic");
}

FString FGraphGeometryDiagnostic::ToString() const
{
	const FString Description{ DescribeGraphGeometryDiagnostic(Code) };
	return Detail.IsEmpty() ? Description : FString::Printf(TEXT("%s: %s"), *Description, *Detail);
}

FGraphGeometrySnapshot FGraphGeometrySnapshot::Capture(const SGraphPanel& Panel)
{
	const UEdGraph* const Graph = Panel.GetGraphObj();
	if (Graph == nullptr)
	{
		FGraphGeometrySnapshot Snapshot;
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::MissingPanelGraph,
			EGraphGeometryDiagnosticSeverity::Error,
			nullptr,
			nullptr,
			TEXT("Cannot capture graph geometry without a graph object.")
		);
		return Snapshot;
	}

	TArray<UEdGraphNode*> GraphNodes;
	GraphNodes.Reserve(Graph->Nodes.Num());
	for (const TObjectPtr<UEdGraphNode>& Node : Graph->Nodes)
	{
		GraphNodes.Add(Node.Get());
	}
	return Capture(Panel, GraphNodes);
}

FGraphGeometrySnapshot FGraphGeometrySnapshot::Capture(const SGraphPanel& Panel, const TConstArrayView<UEdGraphNode*> NodesToCapture)
{
	FGraphGeometrySnapshot Snapshot;
	Snapshot.RequestedNodeCount = NodesToCapture.Num();

	const UEdGraph* const PanelGraph = Panel.GetGraphObj();
	if (PanelGraph == nullptr)
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::MissingPanelGraph,
			EGraphGeometryDiagnosticSeverity::Error,
			nullptr,
			nullptr,
			TEXT("Cannot capture graph geometry without a graph object.")
		);
		return Snapshot;
	}

	const FGeometry& PanelGeometry = Panel.GetTickSpaceGeometry();
	const bool bPanelGeometryUsable = IsUsableSize(ToVector2D(PanelGeometry.GetLocalSize()));
	if (!bPanelGeometryUsable)
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::PanelGeometryUnavailable,
			EGraphGeometryDiagnosticSeverity::Retryable,
			nullptr,
			nullptr,
			TEXT("Capture may be retried after the graph panel receives a Slate tick.")
		);
	}

	TSet<const UEdGraphNode*> VisitedNodes;
	for (UEdGraphNode* Node : NodesToCapture)
	{
		if (Node == nullptr)
		{
			AddDiagnostic(
				Snapshot,
				EGraphGeometryDiagnosticCode::NullNode,
				EGraphGeometryDiagnosticSeverity::Error,
				nullptr,
				nullptr,
				TEXT("The node list passed to Capture contains a null entry.")
			);
			continue;
		}
		if (VisitedNodes.Contains(Node)) { continue; }
		VisitedNodes.Add(Node);
		if (Node->GetGraph() != PanelGraph)
		{
			AddDiagnostic(
				Snapshot,
				EGraphGeometryDiagnosticCode::NodeOutsidePanelGraph,
				EGraphGeometryDiagnosticSeverity::Error,
				Node,
				nullptr,
				FString::Printf(TEXT("Node '%s' belongs to another graph."), *Node->GetName())
			);
			continue;
		}

		CaptureNode(Snapshot, Panel, PanelGeometry, bPanelGeometryUsable, *Node);
	}
	return Snapshot;
}

FGraphGeometrySnapshot FGraphGeometrySnapshot::CaptureDetached(const UEdGraph& Graph)
{
	FGraphGeometrySnapshot Snapshot;
	for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
	{
		UEdGraphNode* Node = Pointer.Get();
		if (Node == nullptr) { continue; }
		++Snapshot.RequestedNodeCount;
		FGraphNodeGeometrySnapshot NodeSnapshot;
		NodeSnapshot.NodeGuid = Node->NodeGuid;
		NodeSnapshot.PersistedPosition =
			FVector2D{ static_cast<double>(Node->NodePosX), static_cast<double>(Node->NodePosY) };
		NodeSnapshot.Position = NodeSnapshot.PersistedPosition;
		if (const TOptional<FDetachedNodeMeasure> Detached = MeasureDetachedNode(*Node); Detached.IsSet())
		{
			AddDetachedNode(Snapshot, *Node, MoveTemp(NodeSnapshot), Detached.GetValue());
			continue;
		}
		if (const TOptional<FVector2D> PersistedSize = ResolvePersistedNodeSize(*Node); PersistedSize.IsSet())
		{
			NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, PersistedSize.GetValue());
			NodeSnapshot.SizeSource = EGraphNodeSizeSource::PersistedNode;
			++Snapshot.CapturedNodeBoundsCount;
		}
		Snapshot.Nodes.Add(Node, MoveTemp(NodeSnapshot));
	}
	return Snapshot;
}

const FGraphNodeGeometrySnapshot* FGraphGeometrySnapshot::FindNode(const UEdGraphNode* Node) const noexcept
{ return Nodes.Find(Node); }

const FGraphPinGeometrySnapshot* FGraphGeometrySnapshot::FindPin(const UEdGraphPin* Pin) const noexcept
{ return Pins.Find(Pin); }

FGraphGeometrySnapshot FGraphGeometrySnapshot::RemapToGraph(const UEdGraph& SourceGraph, UEdGraph& TargetGraph) const
{
	FGraphGeometrySnapshot Remapped;
	Remapped.Status = Status;
	Remapped.Diagnostics = Diagnostics;
	Remapped.RequestedNodeCount = RequestedNodeCount;
	Remapped.CapturedNodeBoundsCount = CapturedNodeBoundsCount;
	Remapped.RequestedVisiblePinCount = RequestedVisiblePinCount;
	Remapped.CapturedPinCount = CapturedPinCount;

	TMap<FGuid, UEdGraphNode*> TargetNodesByGuid;
	TMap<FName, UEdGraphNode*> TargetNodesByName;
	for (const TObjectPtr<UEdGraphNode>& TargetNodePointer : TargetGraph.Nodes)
	{
		UEdGraphNode* TargetNode = TargetNodePointer.Get();
		if (TargetNode == nullptr) { continue; }
		if (TargetNode->NodeGuid.IsValid()) { TargetNodesByGuid.Add(TargetNode->NodeGuid, TargetNode); }
		TargetNodesByName.Add(TargetNode->GetFName(), TargetNode);
	}

	TMap<const UEdGraphNode*, UEdGraphNode*> NodeRemap;
	for (const TPair<const UEdGraphNode*, FGraphNodeGeometrySnapshot>& Pair : Nodes)
	{
		const UEdGraphNode* SourceNode = Pair.Key;
		if (SourceNode == nullptr || SourceNode->GetGraph() != &SourceGraph) { continue; }
		UEdGraphNode* TargetNode = SourceNode->NodeGuid.IsValid() ? TargetNodesByGuid.FindRef(SourceNode->NodeGuid)
																  : nullptr;
		if (TargetNode == nullptr) { TargetNode = TargetNodesByName.FindRef(SourceNode->GetFName()); }
		if (TargetNode == nullptr) { continue; }

		FGraphNodeGeometrySnapshot NodeSnapshot = Pair.Value;
		NodeSnapshot.NodeGuid = TargetNode->NodeGuid;
		NodeSnapshot.PersistedPosition = FVector2D(TargetNode->NodePosX, TargetNode->NodePosY);
		NodeSnapshot.Position = NodeSnapshot.PersistedPosition;
		NodeSnapshot.PositionSource = EGraphNodePositionSource::PersistedNode;
		if (Pair.Value.Bounds.IsSet())
		{
			const FSlateRect& SourceBounds = Pair.Value.Bounds.GetValue();
			const FVector2D Size(SourceBounds.Right - SourceBounds.Left, SourceBounds.Bottom - SourceBounds.Top);
			NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, Size);
		}
		Remapped.Nodes.Add(TargetNode, MoveTemp(NodeSnapshot));
		NodeRemap.Add(SourceNode, TargetNode);
	}

	for (const TPair<const UEdGraphPin*, FGraphPinGeometrySnapshot>& Pair : Pins)
	{
		const UEdGraphPin* SourcePin = Pair.Key;
		const UEdGraphNode* SourceNode = SourcePin != nullptr ? SourcePin->GetOwningNodeUnchecked() : nullptr;
		UEdGraphNode* const* TargetNodePointer = SourceNode != nullptr ? NodeRemap.Find(SourceNode) : nullptr;
		UEdGraphNode* TargetNode = TargetNodePointer != nullptr ? *TargetNodePointer : nullptr;
		if (SourcePin == nullptr || TargetNode == nullptr) { continue; }

		UEdGraphPin* TargetPin = nullptr;
		for (UEdGraphPin* Candidate : TargetNode->Pins)
		{
			if (Candidate != nullptr && Candidate->PinId == SourcePin->PinId)
			{
				TargetPin = Candidate;
				break;
			}
		}
		if (TargetPin == nullptr && SourcePin->PersistentGuid.IsValid())
		{
			for (UEdGraphPin* Candidate : TargetNode->Pins)
			{
				if (Candidate != nullptr && Candidate->PersistentGuid == SourcePin->PersistentGuid)
				{
					TargetPin = Candidate;
					break;
				}
			}
		}
		if (TargetPin == nullptr)
		{
			const int32 SourcePinIndex = SourceNode->Pins.IndexOfByKey(SourcePin);
			if (TargetNode->Pins.IsValidIndex(SourcePinIndex)) { TargetPin = TargetNode->Pins[SourcePinIndex]; }
		}
		if (TargetPin == nullptr) { continue; }

		FGraphPinGeometrySnapshot PinSnapshot = Pair.Value;
		PinSnapshot.PinId = TargetPin->PinId;
		PinSnapshot.NodeGuid = TargetNode->NodeGuid;
		PinSnapshot.Anchor = FVector2D(TargetNode->NodePosX, TargetNode->NodePosY) + PinSnapshot.NodeOffset;
		Remapped.Pins.Add(TargetPin, MoveTemp(PinSnapshot));
	}
	return Remapped;
}
} // namespace GraphFormatter::K2
