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

enum class EPanelGeometry : uint8
{
	Unusable,
	Usable,
};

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
	const SGraphPanel& Panel, const FGeometry& PanelGeometry, const FGeometry& NodeGeometry, const EPanelGeometry PanelGeometryState
)
{
	if (PanelGeometryState != EPanelGeometry::Usable) { return {}; }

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

struct FVisiblePinWidgets
{
	TSet<TSharedRef<SWidget>> Widgets;
	TMap<TSharedRef<SWidget>, const UEdGraphPin*> PinsByWidget;
};

[[nodiscard]]
FVisiblePinWidgets CollectVisiblePinWidgets(SGraphNode& Widget, const UEdGraphNode& Node)
{
	FVisiblePinWidgets Visible;
	for (const UEdGraphPin* Pin : Node.Pins)
	{
		const TSharedPtr<SGraphPin> PinWidget = Pin != nullptr ? Widget.FindWidgetForPin(const_cast<UEdGraphPin*>(Pin))
															   : nullptr;
		if (!PinWidget.IsValid() || !PinWidget->GetVisibility().IsVisible()) { continue; }
		Visible.Widgets.Add(PinWidget.ToSharedRef());
		Visible.PinsByWidget.Add(PinWidget.ToSharedRef(), Pin);
	}
	return Visible;
}

[[nodiscard]]
TMap<TSharedRef<SWidget>, FArrangedWidget> ArrangePinWidgets(
	const TSharedRef<SWidget>& Widget, const FGeometry& Root, const TSet<TSharedRef<SWidget>>& PinWidgets
)
{
	TMap<TSharedRef<SWidget>, FArrangedWidget> Arranged;
	TArray<FArrangedWidget> Pending{ FArrangedWidget(Widget, Root) };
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
	return Arranged;
}

[[nodiscard]]
FVector2D PinOffsetIn(const FGeometry& Root, const FArrangedWidget& PinWidget, const UEdGraphPin& Pin)
{
	const float HorizontalCoordinate = Pin.Direction == EGPD_Input ? 0.0f : 1.0f;
	const FVector2f Anchor = PinWidget.Geometry.GetAbsolutePositionAtCoordinates(FVector2f{ HorizontalCoordinate, 0.5f });
	return ToVector2D(Root.AbsoluteToLocal(Anchor));
}

// WORKAROUND: SGraphPin::UseLowDetailPinNames shrinks zoomed-out panel nodes; a panel-less widget measures at 1:1.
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
	if (Node.IsA<UK2Node_Knot>()) { return Measure; }
	const FVisiblePinWidgets Visible = CollectVisiblePinWidgets(*Widget, Node);
	Measure.VisiblePinCount = Visible.Widgets.Num();
	const FGeometry Root = FGeometry::MakeRoot(FVector2f(Measure.Size), FSlateLayoutTransform());
	for (const TPair<TSharedRef<SWidget>, FArrangedWidget>& Pair :
		 ArrangePinWidgets(Widget.ToSharedRef(), Root, Visible.Widgets))
	{
		const UEdGraphPin* Pin = Visible.PinsByWidget.FindRef(Pair.Key);
		if (Pin == nullptr) { continue; }
		const FVector2D Offset = PinOffsetIn(Root, Pair.Value, *Pin);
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

struct FPinCaptureContext
{
	FGraphGeometrySnapshot& Snapshot;
	const UEdGraphNode& Node;
	const SGraphNode& NodeWidget;
	const FGeometry& NodeGeometry;
	FVector2D NodePosition = FVector2D::ZeroVector;
	FVector2D NodeSize = FVector2D::ZeroVector;
};

void ReportPinInfo(const FPinCaptureContext& Context, const EGraphGeometryDiagnosticCode Code, const UEdGraphPin& Pin, FString Detail)
{
	AddDiagnostic(Context.Snapshot, Code, EGraphGeometryDiagnosticSeverity::Info, &Context.Node, &Pin, MoveTemp(Detail));
}

void ReportNullPin(const FPinCaptureContext& Context)
{
	AddDiagnostic(
		Context.Snapshot,
		EGraphGeometryDiagnosticCode::NullPin,
		EGraphGeometryDiagnosticSeverity::Error,
		&Context.Node,
		nullptr,
		FString::Printf(TEXT("Node '%s' contains a null pin."), *Context.Node.GetName())
	);
}

[[nodiscard]]
TSharedPtr<SGraphPin> VisiblePinWidget(const FPinCaptureContext& Context, UEdGraphPin& Pin)
{
	const TSharedPtr<SGraphPin> PinWidget = Context.NodeWidget.FindWidgetForPin(&Pin);
	if (!PinWidget.IsValid())
	{
		ReportPinInfo(
			Context,
			EGraphGeometryDiagnosticCode::MissingPinWidget,
			Pin,
			FString::Printf(TEXT("No Slate widget is available for pin '%s'."), *Pin.PinName.ToString())
		);
		return nullptr;
	}
	if (!PinWidget->GetVisibility().IsVisible())
	{
		ReportPinInfo(
			Context,
			EGraphGeometryDiagnosticCode::PinNotVisible,
			Pin,
			FString::Printf(TEXT("Pin '%s' is not visible and has no visual anchor."), *Pin.PinName.ToString())
		);
		return nullptr;
	}
	return PinWidget;
}

[[nodiscard]]
FVector2D PinAnchorInNode(const FGeometry& NodeGeometry, const FGeometry& PinGeometry, const EEdGraphPinDirection Direction)
{
	const float HorizontalCoordinate = Direction == EGPD_Input ? 0.0f : 1.0f;
	const FVector2f PinAnchorAbsolute =
		PinGeometry.GetAbsolutePositionAtCoordinates(FVector2f{ HorizontalCoordinate, 0.5f });
	return ToVector2D(NodeGeometry.AbsoluteToLocal(PinAnchorAbsolute));
}

[[nodiscard]]
TOptional<FVector2D> MeasurePinOffset(const FPinCaptureContext& Context, const UEdGraphPin& Pin, const SGraphPin& PinWidget)
{
	const FGeometry& PinGeometry = PinWidget.GetTickSpaceGeometry();
	if (!IsUsableSize(ToVector2D(PinGeometry.GetLocalSize())))
	{
		ReportPinInfo(
			Context,
			EGraphGeometryDiagnosticCode::PinGeometryUnavailable,
			Pin,
			FString::Printf(TEXT("Pin '%s' has missing or zero tick geometry."), *Pin.PinName.ToString())
		);
		return {};
	}
	const FVector2D NodeOffset = PinAnchorInNode(Context.NodeGeometry, PinGeometry, Pin.Direction);
	if (!IsFinite(NodeOffset) || !IsInsideNodeAllowance(NodeOffset, Context.NodeSize))
	{
		ReportPinInfo(
			Context,
			EGraphGeometryDiagnosticCode::PinAnchorOutsideNode,
			Pin,
			FString::Printf(TEXT("Pin '%s' tick geometry is stale or outside its node."), *Pin.PinName.ToString())
		);
		return {};
	}
	return NodeOffset;
}

void AddPinSnapshot(const FPinCaptureContext& Context, const UEdGraphPin& Pin, const FVector2D& NodeOffset)
{
	FGraphPinGeometrySnapshot PinSnapshot;
	PinSnapshot.PinId = Pin.PinId;
	PinSnapshot.NodeGuid = Context.Node.NodeGuid;
	PinSnapshot.NodeOffset = NodeOffset;
	PinSnapshot.Anchor = Context.NodePosition + NodeOffset;
	Context.Snapshot.Pins.Add(&Pin, MoveTemp(PinSnapshot));
	++Context.Snapshot.CapturedPinCount;
}

void CapturePin(const FPinCaptureContext& Context, UEdGraphPin* Pin)
{
	if (Pin == nullptr)
	{
		ReportNullPin(Context);
		return;
	}
	const TSharedPtr<SGraphPin> PinWidget = VisiblePinWidget(Context, *Pin);
	if (!PinWidget.IsValid()) { return; }
	++Context.Snapshot.RequestedVisiblePinCount;
	const TOptional<FVector2D> NodeOffset = MeasurePinOffset(Context, *Pin, *PinWidget);
	if (!NodeOffset.IsSet()) { return; }
	AddPinSnapshot(Context, *Pin, *NodeOffset);
}

[[nodiscard]]
FGraphNodeGeometrySnapshot PersistedNodeSnapshot(const UEdGraphNode& Node)
{
	FGraphNodeGeometrySnapshot NodeSnapshot;
	NodeSnapshot.NodeGuid = Node.NodeGuid;
	NodeSnapshot.PersistedPosition = FVector2D{ static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY) };
	NodeSnapshot.Position = NodeSnapshot.PersistedPosition;
	return NodeSnapshot;
}

void ReportInvalidNodeGuid(FGraphGeometrySnapshot& Snapshot, const UEdGraphNode& Node)
{
	if (Node.NodeGuid.IsValid()) { return; }
	AddDiagnostic(
		Snapshot,
		EGraphGeometryDiagnosticCode::InvalidNodeGuid,
		EGraphGeometryDiagnosticSeverity::Info,
		&Node,
		nullptr,
		FString::Printf(TEXT("Node '%s' has no valid GUID."), *Node.GetName())
	);
}

void AddPersistedSizeNode(
	FGraphGeometrySnapshot& Snapshot,
	UEdGraphNode& Node,
	FGraphNodeGeometrySnapshot NodeSnapshot,
	const EGraphGeometryDiagnosticCode Code,
	FString Detail
)
{
	const TOptional<FVector2D> PersistedSize = ResolvePersistedNodeSize(Node);
	if (PersistedSize.IsSet())
	{
		NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, PersistedSize.GetValue());
		NodeSnapshot.SizeSource = EGraphNodeSizeSource::PersistedNode;
		++Snapshot.CapturedNodeBoundsCount;
	}
	const EGraphGeometryDiagnosticSeverity Severity = PersistedSize.IsSet() ? EGraphGeometryDiagnosticSeverity::Info
																			: EGraphGeometryDiagnosticSeverity::Retryable;
	AddDiagnostic(Snapshot, Code, Severity, &Node, nullptr, MoveTemp(Detail));
	Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
}

void ApplySlatePosition(
	FGraphGeometrySnapshot& Snapshot,
	const UEdGraphNode& Node,
	FGraphNodeGeometrySnapshot& NodeSnapshot,
	const TOptional<FVector2D>& SlatePosition
)
{
	if (SlatePosition.IsSet() && SlatePosition.GetValue().Equals(NodeSnapshot.PersistedPosition, PositionAgreementTolerance))
	{
		NodeSnapshot.Position = SlatePosition.GetValue();
		NodeSnapshot.PositionSource = EGraphNodePositionSource::SlateGeometry;
		return;
	}
	AddDiagnostic(
		Snapshot,
		EGraphGeometryDiagnosticCode::NodePositionFallback,
		EGraphGeometryDiagnosticSeverity::Info,
		&Node,
		nullptr,
		FString::Printf(TEXT("Node '%s' is using its persisted NodePosX/Y position."), *Node.GetName())
	);
}

[[nodiscard]]
TOptional<FDetachedNodeMeasure> MeasureWhenPinsAreUnfiltered(const SGraphPanel& Panel, UEdGraphNode& Node)
{
	// WHY: SGraphNode::ShouldPinBeHidden reads the owner panel's pin filter, and a detached widget has no panel.
	if (Panel.GetPinVisibility() != SGraphEditor::Pin_Show) { return {}; }
	return MeasureDetachedNode(Node);
}

void CaptureLiveNode(
	FGraphGeometrySnapshot& Snapshot, UEdGraphNode& Node, const SGraphNode& NodeWidget, FGraphNodeGeometrySnapshot NodeSnapshot
)
{
	const FGeometry& NodeGeometry = NodeWidget.GetTickSpaceGeometry();
	const FVector2D SlateSize = ToVector2D(NodeGeometry.GetLocalSize());
	const TOptional<FVector2D> NodeSize = ResolveNodeSize(Node, NodeWidget, SlateSize, NodeSnapshot.SizeSource);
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
	if (IsUsableSize(SlateSize))
	{
		const FPinCaptureContext Context{ Snapshot,           Node, NodeWidget, NodeGeometry, NodeSnapshot.Position,
										  NodeSize.GetValue() };
		for (UEdGraphPin* Pin : Node.Pins)
		{
			CapturePin(Context, Pin);
		}
	}
	Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
}

void CaptureNode(
	FGraphGeometrySnapshot& Snapshot,
	const SGraphPanel& Panel,
	const FGeometry& PanelGeometry,
	const EPanelGeometry PanelGeometryState,
	UEdGraphNode& Node
)
{
	FGraphNodeGeometrySnapshot NodeSnapshot = PersistedNodeSnapshot(Node);
	ReportInvalidNodeGuid(Snapshot, Node);
	const TSharedPtr<SGraphNode> NodeWidget = Panel.GetNodeWidgetFromGuid(Node.NodeGuid);
	if (!NodeWidget.IsValid())
	{
		const FString Detail = FString::Printf(TEXT("No Slate widget is available for node '%s'."), *Node.GetName());
		AddPersistedSizeNode(Snapshot, Node, MoveTemp(NodeSnapshot), EGraphGeometryDiagnosticCode::MissingNodeWidget, Detail);
		return;
	}
	if (NodeWidget->GetNodeObj() != &Node)
	{
		const FString Detail =
			FString::Printf(TEXT("The Slate widget for node '%s' references another graph node."), *Node.GetName());
		AddPersistedSizeNode(Snapshot, Node, MoveTemp(NodeSnapshot), EGraphGeometryDiagnosticCode::NodeWidgetMismatch, Detail);
		return;
	}
	const FGeometry& NodeGeometry = NodeWidget->GetTickSpaceGeometry();
	ApplySlatePosition(
		Snapshot, Node, NodeSnapshot, ResolveSlateGraphPosition(Panel, PanelGeometry, NodeGeometry, PanelGeometryState)
	);
	if (const TOptional<FDetachedNodeMeasure> Detached = MeasureWhenPinsAreUnfiltered(Panel, Node))
	{
		AddDetachedNode(Snapshot, Node, MoveTemp(NodeSnapshot), Detached.GetValue());
		return;
	}
	CaptureLiveNode(Snapshot, Node, *NodeWidget, MoveTemp(NodeSnapshot));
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
	const EPanelGeometry PanelGeometryState = bPanelGeometryUsable ? EPanelGeometry::Usable : EPanelGeometry::Unusable;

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

		CaptureNode(Snapshot, Panel, PanelGeometry, PanelGeometryState, *Node);
	}
	return Snapshot;
}

namespace
{
void AddUnmeasuredDetachedNode(FGraphGeometrySnapshot& Snapshot, UEdGraphNode& Node, FGraphNodeGeometrySnapshot NodeSnapshot)
{
	if (const TOptional<FVector2D> PersistedSize = ResolvePersistedNodeSize(Node); PersistedSize.IsSet())
	{
		NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, PersistedSize.GetValue());
		NodeSnapshot.SizeSource = EGraphNodeSizeSource::PersistedNode;
		++Snapshot.CapturedNodeBoundsCount;
	}
	else
	{
		AddDiagnostic(
			Snapshot,
			EGraphGeometryDiagnosticCode::NodeGeometryUnavailable,
			EGraphGeometryDiagnosticSeverity::Info,
			&Node,
			nullptr,
			FString::Printf(TEXT("Node '%s' has no measurable widget and no stored size."), *Node.GetName())
		);
	}
	Snapshot.Nodes.Add(&Node, MoveTemp(NodeSnapshot));
}
} // namespace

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
		}
		else
		{
			AddUnmeasuredDetachedNode(Snapshot, *Node, MoveTemp(NodeSnapshot));
		}
	}
	return Snapshot;
}

EGraphGeometryCoverage FGraphGeometrySnapshot::GetCoverage() const noexcept
{
	const bool bComplete = IsReady() && CapturedNodeBoundsCount == RequestedNodeCount
						&& CapturedPinCount == RequestedVisiblePinCount;
	return bComplete ? EGraphGeometryCoverage::Complete : EGraphGeometryCoverage::Incomplete;
}

const FGraphNodeGeometrySnapshot* FGraphGeometrySnapshot::FindNode(const UEdGraphNode* Node) const noexcept
{ return Nodes.Find(Node); }

const FGraphPinGeometrySnapshot* FGraphGeometrySnapshot::FindPin(const UEdGraphPin* Pin) const noexcept
{ return Pins.Find(Pin); }

namespace
{
class FTargetNodeIndex
{
public:
	explicit FTargetNodeIndex(const UEdGraph& TargetGraph)
	{
		TSet<FGuid> SharedGuids;
		for (const TObjectPtr<UEdGraphNode>& TargetNodePointer : TargetGraph.Nodes)
		{
			UEdGraphNode* TargetNode = TargetNodePointer.Get();
			if (TargetNode == nullptr) { continue; }
			ByName.Add(TargetNode->GetFName(), TargetNode);
			if (!TargetNode->NodeGuid.IsValid()) { continue; }
			if (ByGuid.Contains(TargetNode->NodeGuid)) { SharedGuids.Add(TargetNode->NodeGuid); }
			else
			{
				ByGuid.Add(TargetNode->NodeGuid, TargetNode);
			}
		}
		for (const FGuid& SharedGuid : SharedGuids)
		{
			ByGuid.Remove(SharedGuid);
		}
	}

	[[nodiscard]]
	UEdGraphNode* Find(const UEdGraphNode& SourceNode) const
	{
		UEdGraphNode* TargetNode = SourceNode.NodeGuid.IsValid() ? ByGuid.FindRef(SourceNode.NodeGuid) : nullptr;
		return TargetNode != nullptr ? TargetNode : ByName.FindRef(SourceNode.GetFName());
	}

private:
	TMap<FGuid, UEdGraphNode*> ByGuid;
	TMap<FName, UEdGraphNode*> ByName;
};

[[nodiscard]]
FGraphNodeGeometrySnapshot RemapNodeSnapshot(const FGraphNodeGeometrySnapshot& Source, const UEdGraphNode& TargetNode)
{
	FGraphNodeGeometrySnapshot NodeSnapshot = Source;
	NodeSnapshot.NodeGuid = TargetNode.NodeGuid;
	NodeSnapshot.PersistedPosition = FVector2D(TargetNode.NodePosX, TargetNode.NodePosY);
	NodeSnapshot.Position = NodeSnapshot.PersistedPosition;
	NodeSnapshot.PositionSource = EGraphNodePositionSource::PersistedNode;
	if (!Source.Bounds.IsSet()) { return NodeSnapshot; }
	const FSlateRect& SourceBounds = Source.Bounds.GetValue();
	const FVector2D Size(SourceBounds.Right - SourceBounds.Left, SourceBounds.Bottom - SourceBounds.Top);
	NodeSnapshot.Bounds = FSlateRect::FromPointAndExtent(NodeSnapshot.Position, Size);
	return NodeSnapshot;
}

[[nodiscard]]
UEdGraphPin* FindUniquePinWithGuid(const UEdGraphNode& Node, const FGuid& Guid, FGuid UEdGraphPin::* Field)
{
	if (!Guid.IsValid()) { return nullptr; }
	UEdGraphPin* Found = nullptr;
	for (UEdGraphPin* Candidate : Node.Pins)
	{
		if (Candidate == nullptr || Candidate->*Field != Guid) { continue; }
		if (Found != nullptr) { return nullptr; }
		Found = Candidate;
	}
	return Found;
}

[[nodiscard]]
UEdGraphPin* FindPinAtCheckedOrdinal(const UEdGraphPin& SourcePin, const UEdGraphNode& TargetNode)
{
	const UEdGraphNode* SourceNode = SourcePin.GetOwningNodeUnchecked();
	const int32 SourcePinIndex = SourceNode != nullptr ? SourceNode->Pins.IndexOfByKey(&SourcePin) : INDEX_NONE;
	UEdGraphPin* Candidate = TargetNode.Pins.IsValidIndex(SourcePinIndex) ? TargetNode.Pins[SourcePinIndex] : nullptr;
	const bool bSamePin = Candidate != nullptr && Candidate->Direction == SourcePin.Direction
					   && Candidate->PinName == SourcePin.PinName;
	return bSamePin ? Candidate : nullptr;
}

[[nodiscard]]
UEdGraphPin* FindTargetPin(const UEdGraphPin& SourcePin, const UEdGraphNode& TargetNode)
{
	if (UEdGraphPin* ById = FindUniquePinWithGuid(TargetNode, SourcePin.PinId, &UEdGraphPin::PinId)) { return ById; }
	if (UEdGraphPin* ByGuid = FindUniquePinWithGuid(TargetNode, SourcePin.PersistentGuid, &UEdGraphPin::PersistentGuid))
	{
		return ByGuid;
	}
	return FindPinAtCheckedOrdinal(SourcePin, TargetNode);
}

template<typename SourceType, typename TargetType, typename ValueType, typename ResolverType>
[[nodiscard]]
TMap<const SourceType*, TargetType*> KeepUniqueRemapTargets(const TMap<const SourceType*, ValueType>& Entries, ResolverType&& Resolve)
{
	TMap<const SourceType*, TargetType*> Matches;
	TMap<TargetType*, int32> Claims;
	for (const TPair<const SourceType*, ValueType>& Entry : Entries)
	{
		TargetType* Target = Resolve(Entry.Key);
		if (Target == nullptr) { continue; }
		Matches.Add(Entry.Key, Target);
		++Claims.FindOrAdd(Target);
	}
	for (auto It = Matches.CreateIterator(); It; ++It)
	{
		if (Claims.FindChecked(It.Value()) > 1) { It.RemoveCurrent(); }
	}
	return Matches;
}

[[nodiscard]]
FGraphPinGeometrySnapshot RemapPinSnapshot(
	const FGraphPinGeometrySnapshot& Source, const UEdGraphPin& TargetPin, const UEdGraphNode& TargetNode
)
{
	FGraphPinGeometrySnapshot PinSnapshot = Source;
	PinSnapshot.PinId = TargetPin.PinId;
	PinSnapshot.NodeGuid = TargetNode.NodeGuid;
	PinSnapshot.Anchor = FVector2D(TargetNode.NodePosX, TargetNode.NodePosY) + PinSnapshot.NodeOffset;
	return PinSnapshot;
}

class FGeometryRemapper
{
public:
	FGeometryRemapper(const UEdGraph& InSourceGraph, const UEdGraph& TargetGraph)
		: SourceGraph(InSourceGraph)
		, Targets(TargetGraph)
	{
	}

	void RemapNodes(const TMap<const UEdGraphNode*, FGraphNodeGeometrySnapshot>& Nodes, FGraphGeometrySnapshot& Remapped)
	{
		NodeRemap = KeepUniqueRemapTargets<UEdGraphNode, UEdGraphNode>(
			Nodes, [this](const UEdGraphNode* SourceNode) { return TargetFor(SourceNode); }
		);
		for (const TPair<const UEdGraphNode*, UEdGraphNode*>& Match : NodeRemap)
		{
			const FGraphNodeGeometrySnapshot& Source = Nodes.FindChecked(Match.Key);
			Remapped.CapturedNodeBoundsCount += Source.HasBounds() ? 1 : 0;
			Remapped.Nodes.Add(Match.Value, RemapNodeSnapshot(Source, *Match.Value));
		}
	}

	void RemapPins(const TMap<const UEdGraphPin*, FGraphPinGeometrySnapshot>& Pins, FGraphGeometrySnapshot& Remapped) const
	{
		const TMap<const UEdGraphPin*, UEdGraphPin*> PinRemap = KeepUniqueRemapTargets<UEdGraphPin, UEdGraphPin>(
			Pins, [this](const UEdGraphPin* SourcePin) { return TargetPinFor(SourcePin); }
		);
		for (const TPair<const UEdGraphPin*, UEdGraphPin*>& Match : PinRemap)
		{
			const UEdGraphNode& TargetNode = *Match.Value->GetOwningNode();
			Remapped.Pins.Add(Match.Value, RemapPinSnapshot(Pins.FindChecked(Match.Key), *Match.Value, TargetNode));
			++Remapped.CapturedPinCount;
		}
	}

private:
	[[nodiscard]]
	UEdGraphPin* TargetPinFor(const UEdGraphPin* SourcePin) const
	{
		const UEdGraphNode* TargetNode = RemappedOwner(SourcePin);
		return TargetNode != nullptr ? FindTargetPin(*SourcePin, *TargetNode) : nullptr;
	}
	[[nodiscard]]
	UEdGraphNode* TargetFor(const UEdGraphNode* SourceNode) const
	{
		if (SourceNode == nullptr || SourceNode->GetGraph() != &SourceGraph) { return nullptr; }
		return Targets.Find(*SourceNode);
	}

	[[nodiscard]]
	UEdGraphNode* RemappedOwner(const UEdGraphPin* SourcePin) const
	{
		const UEdGraphNode* SourceNode = SourcePin != nullptr ? SourcePin->GetOwningNodeUnchecked() : nullptr;
		UEdGraphNode* const* Found = SourceNode != nullptr ? NodeRemap.Find(SourceNode) : nullptr;
		return Found != nullptr ? *Found : nullptr;
	}

	const UEdGraph& SourceGraph;
	FTargetNodeIndex Targets;
	TMap<const UEdGraphNode*, UEdGraphNode*> NodeRemap;
};
} // namespace

FGraphGeometrySnapshot FGraphGeometrySnapshot::RemapToGraph(const UEdGraph& SourceGraph, UEdGraph& TargetGraph) const
{
	FGraphGeometrySnapshot Remapped;
	Remapped.Status = Status;
	Remapped.Diagnostics = Diagnostics;
	Remapped.RequestedNodeCount = RequestedNodeCount;
	Remapped.RequestedVisiblePinCount = RequestedVisiblePinCount;
	FGeometryRemapper Remapper(SourceGraph, TargetGraph);
	Remapper.RemapNodes(Nodes, Remapped);
	Remapper.RemapPins(Pins, Remapped);
	return Remapped;
}
} // namespace GraphFormatter::K2
