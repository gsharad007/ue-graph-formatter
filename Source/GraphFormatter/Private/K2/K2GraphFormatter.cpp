/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

#include "Algo/AllOf.h"
#include "Algo/NoneOf.h"
#include "Algo/Sort.h"
#include "EdGraph/EdGraph.h"
#include "EdGraph/EdGraphNode.h"
#include "EdGraph/EdGraphPin.h"
#include "EdGraphNode_Comment.h"
#include "EdGraphSchema_K2.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "FormatterSettings.h"
#include "GraphFormattingStyle.h"
#include "UObject/StrongObjectPtr.h"
#include "GraphEditor.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
#include "K2/K2CommentFrames.h"
#include "K2/K2ExecutionSpine.h"
#include "K2/K2InputWire.h"
#include "K2/K2LayoutCore.h"
#include "K2/K2ReadabilityScore.h"
#include "K2/K2RerouteRouter.h"
#include "K2Node.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_Event.h"
#include "K2Node_FunctionEntry.h"
#include "K2Node_Knot.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "SNodePanel.h"
#include "ScopedTransaction.h"
#include "Styling/AppStyle.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

#define LOCTEXT_NAMESPACE "GraphFormatterK2"

namespace GraphFormatter::K2
{
namespace
{

struct FEntryIdentity
{
	EGraphEntryKind Kind{ EGraphEntryKind::None };
	FString Name;
};

/** Names an entry point for EntryOrder matching; nodes that only root a subsection by accident are "Other". */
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

constexpr double MinimumNodeExtent = 1.0;
constexpr double FallbackNodeWidth = 160.0;
constexpr double FallbackNodeHeight = 80.0;
constexpr double FallbackPinTop = 32.0;
constexpr double FallbackPinPitch = 24.0;
constexpr double ReadabilityEpsilon = 1.0;
constexpr double MaterialReadabilityRatio = 1.25;
constexpr int32 MaximumObstacleResolutionPasses = 4096;

struct FAdapterPinRecord
{
	FString Key;
	FVector2D Offset = FVector2D::ZeroVector;
	int32 SemanticOrder = 0;
	int32 KindOrder = 0;
	bool bExecution = false;
	bool bPreferredExecutionPort = false;
};

struct FAdapterNodeRecord
{
	UEdGraphNode* Node = nullptr;
	FString Key;
	FVector2D OriginalPosition = FVector2D::ZeroVector;
	FVector2D Size = FVector2D(FallbackNodeWidth, FallbackNodeHeight);
};

struct FAdapterEdgeRecord
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	FString Key;
	TArray<UEdGraphNode*> ExistingGeneratedKnots;
	TArray<FVector2D> ExistingRouteWaypoints;
	TArray<FVector2D> PlannedRouteWaypoints;
	bool bExecution = false;
	bool bExistingGeneratedRoute = false;
	int32 BranchOrder = INDEX_NONE;
	bool bPreferredAlignment = false;
};

struct FValidatedGeneratedRoute
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	TArray<UEdGraphNode*> Knots;
	TArray<FVector2D> Waypoints;
};

struct FPlannedAdapterNode
{
	UEdGraphNode* Node = nullptr;
	FVector2D Position = FVector2D::ZeroVector;
	FVector2D Size = FVector2D(FallbackNodeWidth, FallbackNodeHeight);
	int32 ComponentIndex = INDEX_NONE;
	int32 ExecutionRank = INDEX_NONE;
	bool bPreserveAuthoredRerouteChannel = false;
};

struct FNodePositionChange
{
	UEdGraphNode* Node = nullptr;
	FVector2D Position = FVector2D::ZeroVector;
};

struct FCommentRecord
{
	UEdGraphNode_Comment* Comment = nullptr;
	FString Key;
	FBox2D OriginalBounds = FBox2D(EForceInit::ForceInit);
	FBox2D PlannedBounds = FBox2D(EForceInit::ForceInit);
	TArray<UEdGraphNode*> Members;
	TArray<const UEdGraphNode*> NonMembers;
	TOptional<FVector2D> KeptBlockShift;
	uint8 VisitState = 0;
};

struct FCommentBoundsChange
{
	UEdGraphNode_Comment* Comment = nullptr;
	FBox2D Bounds = FBox2D(EForceInit::ForceInit);
};

struct FReadabilityMetrics
{
	int32 OverlapPairCount = 0;
	/**
	 * Overlaps a reader sees: two semantic nodes, or a reroute whose drawn centre is inside the other
	 * node. A 42x24 reroute box grazing a node edge is guarded as an overlap but is not a visible gain
	 * worth paying crossings for.
	 */
	int32 VisibleOverlapPairCount = 0;
	TSet<FString> OverlapPairs;
	TSet<FString> InsufficientHorizontalNodeGaps;
	int32 BackwardExecutionEdgeCount = 0;
	TSet<FString> BackwardExecutionEdges;
	TMap<FString, double> BackwardExecutionDistances;
	double BackwardExecutionDistance = 0.0;
	int32 NonStraightPreferredExecutionEdgeCount = 0;
	TSet<FString> NonStraightPreferredExecutionEdges;
	double PreferredExecutionVerticalError = 0.0;
	TSet<FString> InsufficientPreferredExecutionGaps;
	int32 BackwardDataEdgeCount = 0;
	TSet<FString> BackwardDataEdges;
	TMap<FString, double> BackwardDataDistances;
	double BackwardDataDistance = 0.0;
	TSet<FString> WiresThroughNodes;
	TSet<FString> ExecutionWireCrossings;
	TSet<FString> DataWireCrossings;
	/** Includes data-over-exec crossings; ExecutionOnlyWireCrossingCount is the exec-over-exec part. */
	int32 ExecutionWireCrossingCount = 0;
	int32 ExecutionOnlyWireCrossingCount = 0;
	int32 DataWireCrossingCount = 0;
	double MaximumExecutionRootHorizontalDrift = 0.0;
	double MaximumExecutionRootVerticalDrift = 0.0;
	double ExecutionRootColumnDeviationIncrease = 0.0;
	int32 ExecutionRootOrderInversionCount = 0;
	int32 MeasuredNodeCount = 0;
	int32 MeasuredWirePathCount = 0;
	int32 LongWireCount = 0;
	double InputWireExcessDistance = 0.0;
	bool bWorkBudgetExhausted = false;
};

struct FReadabilityWorkBudget
{
	int64 Remaining = 0;

	explicit FReadabilityWorkBudget(const int32 WorkBudget)
		: Remaining(FMath::Max(0, WorkBudget))
	{
	}

	bool TryConsume(const int64 Work)
	{
		if (Work < 0 || Work > Remaining) { return false; }
		Remaining -= Work;
		return true;
	}
};

struct FMeasuredWirePath
{
	FString Key;
	UEdGraphNode* OutputNode = nullptr;
	UEdGraphNode* InputNode = nullptr;
	const UEdGraphPin* OutputPin = nullptr;
	const UEdGraphPin* InputPin = nullptr;
	TArray<FVector2D> RenderedPoints;
	FBox2D RenderedBounds = FBox2D(EForceInit::ForceInit);
	bool bExecution = false;
	bool bInputWire = false;
};

/** One rendered wire passing through an unrelated node, kept so a rejection can explain itself. */
struct FPhysicalWireNodeHit
{
	FString Key;
	const UEdGraphNode* OutputNode = nullptr;
	const UEdGraphNode* InputNode = nullptr;
	const UEdGraphNode* Obstacle = nullptr;
	FVector2D OutputAnchor = FVector2D::ZeroVector;
	FVector2D InputAnchor = FVector2D::ZeroVector;
	FBox2D ObstacleBounds = FBox2D(EForceInit::ForceInit);
	bool bExecution = false;
	bool bRerouted = false;
};

struct FPhysicalWireNodeMetrics
{
	TSet<FString> WiresThroughNodes;
	TArray<FPhysicalWireNodeHit> Hits;
	int32 MeasuredWirePathCount = 0;
	bool bWorkBudgetExhausted = false;
	bool bMeasurementIncomplete = false;
};

struct FResolvedPhysicalWirePath
{
	const UEdGraphPin* InputPin = nullptr;
	TArray<FVector2D> Waypoints;
};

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
{
	// DuplicateObject legitimately regenerates Blueprint node GUIDs. The node UObject name remains
	// unique within its graph, so place it before the persistent identity to keep layout/core
	// tie-breaks deterministic across benchmark copies while retaining the GUID for route ownership.
	return FString::Printf(TEXT("N:stable:%s|%s"), *Node.GetName(), *MakeLegacyStableNodeKey(Graph, Node));
}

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
	// Pin GUIDs can also be reconstructed in transient Blueprint copies. Direction, ordinal, and
	// display name provide a deterministic semantic order; the legacy identity remains as a suffix
	// so generated-route keys still uniquely own a physical pin.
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
bool HasPositiveAreaIntersection(const FBox2D& First, const FBox2D& Second)
{
	return First.Min.X < Second.Max.X - ReadabilityEpsilon && Second.Min.X < First.Max.X - ReadabilityEpsilon
		&& First.Min.Y < Second.Max.Y - ReadabilityEpsilon && Second.Min.Y < First.Max.Y - ReadabilityEpsilon;
}

[[nodiscard]]
bool TryResolveEdgeAnchors(
	const FAdapterEdgeRecord& Edge,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	FVector2D& OutOutputAnchor,
	FVector2D& OutInputAnchor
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
		return false;
	}

	OutOutputAnchor = *OutputPosition + OutputPin->Offset;
	OutInputAnchor = *InputPosition + InputPin->Offset;
	return true;
}

[[nodiscard]]
bool TryResolvePinAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	FVector2D& OutAnchor
)
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const FVector2D* Position = Positions.Find(Node);
	const FAdapterPinRecord* PinRecord = PinRecords.Find(&Pin);
	if (Position == nullptr) { return false; }
	if (PinRecord == nullptr)
	{
		// Validated formatter-generated knots are intentionally absent from semantic pin
		// records, but they still participate in a neighboring manual knot's Kismet tangent
		// average. Both knot pins render at the same physical center.
		if (Node != nullptr && Node->IsA<UK2Node_Knot>())
		{
			OutAnchor = *Position + FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
			return true;
		}
		return false;
	}
	OutAnchor = *Position + PinRecord->Offset;
	return true;
}

[[nodiscard]]
bool TryAverageConnectedPinAnchor(
	const UEdGraphPin& Pin,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	FVector2D& OutAverage
)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* LinkedPin : Pin.LinkedTo)
	{
		FVector2D Anchor;
		if (LinkedPin != nullptr && TryResolvePinAnchor(*LinkedPin, PinRecords, Positions, Anchor))
		{
			Sum += Anchor;
			++Count;
		}
	}
	if (Count == 0) { return false; }
	OutAverage = Sum / static_cast<double>(Count);
	return true;
}

[[nodiscard]]
bool ShouldReverseKnotTangent(
	UEdGraphNode* Node,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr) { return false; }
	UEdGraphPin* InputPin = Knot->GetInputPin();
	UEdGraphPin* OutputPin = Knot->GetOutputPin();
	if (InputPin == nullptr || OutputPin == nullptr) { return false; }

	FVector2D AverageLeft;
	FVector2D AverageRight;
	FVector2D Center;
	const bool bLeftValid = TryAverageConnectedPinAnchor(*InputPin, PinRecords, Positions, AverageLeft);
	const bool bRightValid = TryAverageConnectedPinAnchor(*OutputPin, PinRecords, Positions, AverageRight);
	if (bLeftValid && bRightValid) { return AverageRight.X < AverageLeft.X; }
	if (!TryResolvePinAnchor(*OutputPin, PinRecords, Positions, Center)) { return false; }
	if (bLeftValid) { return Center.X < AverageLeft.X; }
	return bRightValid && AverageRight.X < Center.X;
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
bool IsPinAlignedRerouteTerminalContact(
	const FAdapterNodeRecord& First,
	const FAdapterNodeRecord& Second,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	const FAdapterNodeRecord* KnotRecord = First.Node != nullptr && First.Node->IsA<UK2Node_Knot>() ? &First : nullptr;
	const FAdapterNodeRecord* SemanticRecord = KnotRecord == &First ? &Second : nullptr;
	if (KnotRecord == nullptr && Second.Node != nullptr && Second.Node->IsA<UK2Node_Knot>())
	{
		KnotRecord = &Second;
		SemanticRecord = &First;
	}
	if (KnotRecord == nullptr || SemanticRecord == nullptr || SemanticRecord->Node == nullptr
		|| SemanticRecord->Node->IsA<UK2Node_Knot>())
	{
		return false;
	}

	const FVector2D* KnotPosition = Positions.Find(KnotRecord->Node);
	if (KnotPosition == nullptr) { return false; }
	for (const UEdGraphPin* KnotPin : KnotRecord->Node->Pins)
	{
		if (KnotPin == nullptr) { continue; }
		const FAdapterPinRecord* KnotPinRecord = PinRecords.Find(KnotPin);
		const double KnotAnchorX = KnotPosition->X
								 + (KnotPinRecord != nullptr ? KnotPinRecord->Offset.X : RerouteKnotWidth * 0.5);
		for (const UEdGraphPin* LinkedPin : KnotPin->LinkedTo)
		{
			if (LinkedPin == nullptr || LinkedPin->GetOwningNodeUnchecked() != SemanticRecord->Node
				|| LinkedPin->Direction == KnotPin->Direction)
			{
				continue;
			}
			FVector2D SemanticAnchor;
			if (TryResolvePinAnchor(*LinkedPin, PinRecords, Positions, SemanticAnchor)
				&& FMath::IsNearlyEqual(KnotAnchorX, SemanticAnchor.X, ReadabilityEpsilon))
			{
				// A reroute pin aligned to a directly connected pin can straddle the semantic node
				// boundary with its tiny visual box. This is the intended terminal tangent, not a
				// knot buried under an unrelated node.
				return true;
			}
		}
	}
	return false;
}

void MeasureNodeReadability(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const double MinimumHorizontalGap,
	FReadabilityWorkBudget& WorkBudget,
	FReadabilityMetrics& OutMetrics
)
{
	OutMetrics.MeasuredNodeCount = Nodes.Num();
	for (int32 FirstIndex = 0; FirstIndex < Nodes.Num(); ++FirstIndex)
	{
		const FVector2D* FirstPosition = Positions.Find(Nodes[FirstIndex].Node);
		if (FirstPosition == nullptr) { continue; }
		const FBox2D FirstBounds = MakeNodeBox(*FirstPosition, Nodes[FirstIndex].Size);
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < Nodes.Num(); ++SecondIndex)
		{
			const FVector2D* SecondPosition = Positions.Find(Nodes[SecondIndex].Node);
			if (SecondPosition == nullptr) { continue; }
			if (!WorkBudget.TryConsume(1))
			{
				OutMetrics.bWorkBudgetExhausted = true;
				return;
			}
			const FBox2D SecondBounds = MakeNodeBox(*SecondPosition, Nodes[SecondIndex].Size);
			if (HasPositiveAreaIntersection(FirstBounds, SecondBounds)
				&& !IsPinAlignedRerouteTerminalContact(Nodes[FirstIndex], Nodes[SecondIndex], PinRecords, Positions))
			{
				++OutMetrics.OverlapPairCount;
				OutMetrics.OverlapPairs.Add(Nodes[FirstIndex].Key + TEXT("|") + Nodes[SecondIndex].Key);
				const auto CentreInside = [](const FBox2D& Knot, const FBox2D& Other)
				{
					const FVector2D Centre = Knot.GetCenter();
					return Centre.X > Other.Min.X + ReadabilityEpsilon && Centre.X < Other.Max.X - ReadabilityEpsilon
						&& Centre.Y > Other.Min.Y + ReadabilityEpsilon && Centre.Y < Other.Max.Y - ReadabilityEpsilon;
				};
				const bool bFirstKnot = Nodes[FirstIndex].Node->IsA<UK2Node_Knot>();
				const bool bSecondKnot = Nodes[SecondIndex].Node->IsA<UK2Node_Knot>();
				OutMetrics.VisibleOverlapPairCount += (!bFirstKnot && !bSecondKnot)
														   || (bFirstKnot && CentreInside(FirstBounds, SecondBounds))
														   || (bSecondKnot && CentreInside(SecondBounds, FirstBounds))
														? 1
														: 0;
				continue;
			}
			// A reroute is a wire control point, not a semantic node column. Requiring a complete
			// major-grid gutter beside its 16-pixel body blocks the exact input/output-column
			// alignment the reroute exists to express. Positive-area overlaps remain guarded above.
			if (Nodes[FirstIndex].Node->IsA<UK2Node_Knot>() || Nodes[SecondIndex].Node->IsA<UK2Node_Knot>())
			{
				continue;
			}
			// Rule 6 packs stacked inputs into grid rows one microgrid apart.
			if (IsStackedInputSource(*Nodes[FirstIndex].Node) && IsStackedInputSource(*Nodes[SecondIndex].Node))
			{
				continue;
			}

			const bool bVerticalRangesOverlap = FirstBounds.Min.Y < SecondBounds.Max.Y - ReadabilityEpsilon
											 && SecondBounds.Min.Y < FirstBounds.Max.Y - ReadabilityEpsilon;
			if (!bVerticalRangesOverlap) { continue; }
			double HorizontalGap = DBL_MAX;
			if (FirstBounds.Max.X <= SecondBounds.Min.X + ReadabilityEpsilon)
			{
				HorizontalGap = SecondBounds.Min.X - FirstBounds.Max.X;
			}
			else if (SecondBounds.Max.X <= FirstBounds.Min.X + ReadabilityEpsilon)
			{
				HorizontalGap = FirstBounds.Min.X - SecondBounds.Max.X;
			}
			if (HorizontalGap < MinimumHorizontalGap - ReadabilityEpsilon)
			{
				OutMetrics.InsufficientHorizontalNodeGaps.Add(Nodes[FirstIndex].Key + TEXT("|") + Nodes[SecondIndex].Key);
			}
		}
	}
}

[[nodiscard]]
bool SegmentIntersectsBoxInterior(const FVector2D Start, const FVector2D End, const FBox2D& Box)
{
	if (FMath::Max(Start.X, End.X) <= Box.Min.X || FMath::Min(Start.X, End.X) >= Box.Max.X
		|| FMath::Max(Start.Y, End.Y) <= Box.Min.Y || FMath::Min(Start.Y, End.Y) >= Box.Max.Y)
	{
		return false;
	}

	const auto PointInside = [&Box](const FVector2D Point)
	{
		return Point.X > Box.Min.X + ReadabilityEpsilon && Point.X < Box.Max.X - ReadabilityEpsilon
			&& Point.Y > Box.Min.Y + ReadabilityEpsilon && Point.Y < Box.Max.Y - ReadabilityEpsilon;
	};
	if (PointInside((Start + End) * 0.5)) { return true; }

	const auto Cross = [](const FVector2D A, const FVector2D B, const FVector2D C)
	{ return (B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X); };
	const auto SegmentsCrossProperly = [&Cross](const FVector2D A, const FVector2D B, const FVector2D C, const FVector2D D)
	{
		const double First = Cross(A, B, C);
		const double Second = Cross(A, B, D);
		const double Third = Cross(C, D, A);
		const double Fourth = Cross(C, D, B);
		return ((First > ReadabilityEpsilon && Second < -ReadabilityEpsilon)
				|| (First < -ReadabilityEpsilon && Second > ReadabilityEpsilon))
			&& ((Third > ReadabilityEpsilon && Fourth < -ReadabilityEpsilon)
				|| (Third < -ReadabilityEpsilon && Fourth > ReadabilityEpsilon));
	};

	const FVector2D TopLeft = Box.Min;
	const FVector2D TopRight(Box.Max.X, Box.Min.Y);
	const FVector2D BottomLeft(Box.Min.X, Box.Max.Y);
	const FVector2D BottomRight = Box.Max;
	return SegmentsCrossProperly(Start, End, TopLeft, TopRight)
		|| SegmentsCrossProperly(Start, End, TopRight, BottomRight)
		|| SegmentsCrossProperly(Start, End, BottomRight, BottomLeft)
		|| SegmentsCrossProperly(Start, End, BottomLeft, TopLeft);
}

[[nodiscard]]
int32 FindPinOrdinal(const UEdGraphPin& Pin)
{
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	return Node != nullptr ? Node->Pins.IndexOfByKey(&Pin) : INDEX_NONE;
}

[[nodiscard]]
bool TryResolvePhysicalPinAnchor(
	const UEdGraphPin& Pin,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	FVector2D& OutAnchor
)
{
	UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	const FVector2D* Position = Positions.Find(Node);
	if (Node == nullptr || Position == nullptr) { return false; }

	const FVector2D NodeSize = ResolveNodeSize(*Node, Geometry);
	if (Node->IsA<UK2Node_Knot>())
	{
		OutAnchor = *Position + NodeSize * 0.5;
		return true;
	}

	int32 DirectionOrdinal = 0;
	bool bFoundPin = false;
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == &Pin)
		{
			bFoundPin = true;
			break;
		}
		if (Candidate != nullptr && Candidate->Direction == Pin.Direction) { ++DirectionOrdinal; }
	}
	if (!bFoundPin) { return false; }

	OutAnchor = *Position + ResolvePinOffset(Pin, Geometry, NodeSize, DirectionOrdinal);
	return true;
}

[[nodiscard]]
bool TryAveragePhysicalConnectedPinAnchor(
	const UEdGraphPin& Pin,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	FVector2D& OutAverage
)
{
	FVector2D Sum = FVector2D::ZeroVector;
	int32 Count = 0;
	for (const UEdGraphPin* LinkedPin : Pin.LinkedTo)
	{
		FVector2D Anchor;
		if (LinkedPin != nullptr && TryResolvePhysicalPinAnchor(*LinkedPin, Geometry, Positions, Anchor))
		{
			Sum += Anchor;
			++Count;
		}
	}
	if (Count == 0) { return false; }
	OutAverage = Sum / static_cast<double>(Count);
	return true;
}

[[nodiscard]]
bool ShouldReversePhysicalKnotTangent(
	const UEdGraphNode* Node, const FGraphGeometrySnapshot& Geometry, const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
	if (Knot == nullptr || Knot->GetInputPin() == nullptr || Knot->GetOutputPin() == nullptr) { return false; }

	FVector2D AverageLeft;
	FVector2D AverageRight;
	const bool bLeftValid = TryAveragePhysicalConnectedPinAnchor(*Knot->GetInputPin(), Geometry, Positions, AverageLeft);
	const bool bRightValid = TryAveragePhysicalConnectedPinAnchor(*Knot->GetOutputPin(), Geometry, Positions, AverageRight);
	if (bLeftValid && bRightValid) { return AverageRight.X < AverageLeft.X; }

	FVector2D Center;
	if (!TryResolvePhysicalPinAnchor(*Knot->GetOutputPin(), Geometry, Positions, Center)) { return false; }
	if (bLeftValid) { return Center.X < AverageLeft.X; }
	return bRightValid && AverageRight.X < Center.X;
}

void ResolvePhysicalWirePaths(
	const UEdGraphPin& CandidateInput,
	const FGraphGeometrySnapshot& Geometry,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	TSet<const UEdGraphPin*>& Traversal,
	TArray<FVector2D>& Waypoints,
	TArray<FResolvedPhysicalWirePath>& OutPaths,
	bool& bOutMeasurementIncomplete
)
{
	if (Traversal.Contains(&CandidateInput))
	{
		bOutMeasurementIncomplete = true;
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
			bOutMeasurementIncomplete = true;
		}
		Traversal.Remove(&CandidateInput);
		return;
	}

	FVector2D KnotCenter;
	if (!TryResolvePhysicalPinAnchor(CandidateInput, Geometry, Positions, KnotCenter))
	{
		bOutMeasurementIncomplete = true;
		Traversal.Remove(&CandidateInput);
		return;
	}
	Waypoints.Add(KnotCenter);
	const UEdGraphPin* KnotOutput = Knot->GetOutputPin();
	if (KnotOutput == nullptr || KnotOutput->LinkedTo.IsEmpty()) { bOutMeasurementIncomplete = true; }
	else
	{
		for (const UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
		{
			if (LinkedPin == nullptr)
			{
				bOutMeasurementIncomplete = true;
				continue;
			}
			ResolvePhysicalWirePaths(
				*LinkedPin, Geometry, Positions, Traversal, Waypoints, OutPaths, bOutMeasurementIncomplete
			);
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
	const int32 WorkBudget,
	const TMap<FString, TArray<FVector2D>>* PlannedRouteOverrides = nullptr
)
{
	FPhysicalWireNodeMetrics Metrics;
	FReadabilityWorkBudget RemainingWork(WorkBudget);
	TArray<UEdGraphNode*> Nodes;
	Nodes.Reserve(Graph.Nodes.Num());
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node == nullptr || Node->IsA<UEdGraphNode_Comment>() || FK2RerouteRouter::IsGeneratedRerouteNode(Node))
		{
			continue;
		}
		if (!Positions.Contains(Node))
		{
			Metrics.bMeasurementIncomplete = true;
			continue;
		}
		Nodes.Add(Node);
	}

	TSet<FString> MeasuredWireKeys;
	for (UEdGraphNode* OutputNode : Nodes)
	{
		if (OutputNode == nullptr) { continue; }
		for (const UEdGraphPin* OutputPin : OutputNode->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (const UEdGraphPin* LinkedPin : OutputPin->LinkedTo)
			{
				if (LinkedPin == nullptr)
				{
					Metrics.bMeasurementIncomplete = true;
					continue;
				}

				TSet<const UEdGraphPin*> Traversal;
				TArray<FVector2D> ExistingWaypoints;
				TArray<FResolvedPhysicalWirePath> LogicalPaths;
				ResolvePhysicalWirePaths(
					*LinkedPin, Geometry, Positions, Traversal, ExistingWaypoints, LogicalPaths, Metrics.bMeasurementIncomplete
				);
				for (const FResolvedPhysicalWirePath& LogicalPath : LogicalPaths)
				{
					const UEdGraphPin* InputPin = LogicalPath.InputPin;
					UEdGraphNode* InputNode = InputPin != nullptr ? InputPin->GetOwningNodeUnchecked() : nullptr;
					const int32 OutputPinOrdinal = FindPinOrdinal(*OutputPin);
					const int32 InputPinOrdinal = InputPin != nullptr ? FindPinOrdinal(*InputPin) : INDEX_NONE;
					if (InputPin == nullptr || InputPin->Direction != EGPD_Input || InputNode == nullptr
						|| InputNode->GetGraph() != &Graph || OutputPinOrdinal == INDEX_NONE
						|| InputPinOrdinal == INDEX_NONE)
					{
						Metrics.bMeasurementIncomplete = true;
						continue;
					}

					FVector2D OutputAnchor;
					FVector2D InputAnchor;
					if (!TryResolvePhysicalPinAnchor(*OutputPin, Geometry, Positions, OutputAnchor)
						|| !TryResolvePhysicalPinAnchor(*InputPin, Geometry, Positions, InputAnchor))
					{
						Metrics.bMeasurementIncomplete = true;
						continue;
					}

					const bool bExecution = IsExecutionPin(*OutputPin) && IsExecutionPin(*InputPin);
					const FString EdgeKey = FString::Printf(
						TEXT("%s:%s/%s->%s/%s"),
						bExecution ? TEXT("E") : TEXT("D"),
						*MakeStableNodeKey(Graph, *OutputNode),
						*MakeStablePinKey(*OutputPin, OutputPinOrdinal),
						*MakeStableNodeKey(Graph, *InputNode),
						*MakeStablePinKey(*InputPin, InputPinOrdinal)
					);
					if (MeasuredWireKeys.Contains(EdgeKey)) { continue; }
					MeasuredWireKeys.Add(EdgeKey);

					TArray<FVector2D> LogicalPoints;
					LogicalPoints.Add(OutputAnchor);
					if (PlannedRouteOverrides != nullptr)
					{
						if (const TArray<FVector2D>* Override = PlannedRouteOverrides->Find(EdgeKey))
						{
							LogicalPoints.Append(*Override);
						}
						else
						{
							LogicalPoints.Append(LogicalPath.Waypoints);
						}
					}
					else
					{
						LogicalPoints.Append(LogicalPath.Waypoints);
					}
					LogicalPoints.Add(InputAnchor);
					const TArray<FVector2D> RenderedPoints = FK2RerouteRouter::BuildRenderedPolyline(
						LogicalPoints,
						ShouldReversePhysicalKnotTangent(OutputNode, Geometry, Positions),
						ShouldReversePhysicalKnotTangent(InputNode, Geometry, Positions)
					);
					if (!RemainingWork.TryConsume(RenderedPoints.Num()))
					{
						Metrics.bWorkBudgetExhausted = true;
						return Metrics;
					}
					++Metrics.MeasuredWirePathCount;
					if (IsInputWire(*OutputPin, *InputPin)) { continue; }

					for (UEdGraphNode* ObstacleNode : Nodes)
					{
						if (ObstacleNode == nullptr || ObstacleNode == OutputNode || ObstacleNode == InputNode)
						{
							continue;
						}
						const FVector2D* ObstaclePosition = Positions.Find(ObstacleNode);
						if (ObstaclePosition == nullptr)
						{
							Metrics.bMeasurementIncomplete = true;
							continue;
						}
						const FBox2D ObstacleBounds =
							MakeNodeBox(*ObstaclePosition, ResolveNodeSize(*ObstacleNode, Geometry));
						for (int32 PointIndex = 1; PointIndex < RenderedPoints.Num(); ++PointIndex)
						{
							if (!RemainingWork.TryConsume(1))
							{
								Metrics.bWorkBudgetExhausted = true;
								return Metrics;
							}
							if (SegmentIntersectsBoxInterior(
									RenderedPoints[PointIndex - 1], RenderedPoints[PointIndex], ObstacleBounds
								))
							{
								const FString HitKey = EdgeKey + TEXT("|") + MakeStableNodeKey(Graph, *ObstacleNode);
								Metrics.WiresThroughNodes.Add(HitKey);
								FPhysicalWireNodeHit& Hit = Metrics.Hits.AddDefaulted_GetRef();
								Hit.Key = HitKey;
								Hit.OutputNode = OutputNode;
								Hit.InputNode = InputNode;
								Hit.Obstacle = ObstacleNode;
								Hit.OutputAnchor = OutputAnchor;
								Hit.InputAnchor = InputAnchor;
								Hit.ObstacleBounds = ObstacleBounds;
								Hit.bExecution = bExecution;
								Hit.bRerouted = LogicalPoints.Num() > 2;
								break;
							}
						}
					}
				}
			}
		}
	}
	return Metrics;
}

[[nodiscard]]
int32 CountRenderedPolylineIntersections(
	TConstArrayView<FVector2D> First, TConstArrayView<FVector2D> Second, TConstArrayView<FVector2D> IgnoredSharedTerminals
)
{
	int32 Count = 0;
	for (int32 FirstSegment = 1; FirstSegment < First.Num(); ++FirstSegment)
	{
		const TConstArrayView<FVector2D> FirstPair(First.GetData() + FirstSegment - 1, 2);
		for (int32 SecondSegment = 1; SecondSegment < Second.Num(); ++SecondSegment)
		{
			const TConstArrayView<FVector2D> SecondPair(Second.GetData() + SecondSegment - 1, 2);
			Count += FK2RerouteRouter::RenderedPolylinesIntersectExceptAtSharedTerminals(
						 FirstPair, SecondPair, IgnoredSharedTerminals
					 )
					   ? 1
					   : 0;
		}
	}
	return Count;
}

void MeasureWireReadability(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const double MinimumPreferredExecutionGap,
	const bool bUsePlannedRoutes,
	FReadabilityWorkBudget& WorkBudget,
	FReadabilityMetrics& OutMetrics
)
{
	TArray<FMeasuredWirePath> WirePaths;
	WirePaths.Reserve(Edges.Num());
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		FVector2D OutputAnchor;
		FVector2D InputAnchor;
		if (!TryResolveEdgeAnchors(Edge, PinRecords, Positions, OutputAnchor, InputAnchor)) { continue; }

		TArray<FVector2D> LogicalPoints;
		LogicalPoints.Add(OutputAnchor);
		if (bUsePlannedRoutes && !Edge.PlannedRouteWaypoints.IsEmpty())
		{
			LogicalPoints.Append(Edge.PlannedRouteWaypoints);
		}
		else if (Edge.bExistingGeneratedRoute) { LogicalPoints.Append(Edge.ExistingRouteWaypoints); }
		LogicalPoints.Add(InputAnchor);
		FMeasuredWirePath& Path = WirePaths.AddDefaulted_GetRef();
		Path.Key = Edge.Key;
		Path.OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
		Path.InputNode = Edge.InputPin->GetOwningNodeUnchecked();
		Path.OutputPin = Edge.OutputPin;
		Path.InputPin = Edge.InputPin;
		Path.bExecution = Edge.bExecution;
		Path.bInputWire = IsInputWire(*Edge.OutputPin, *Edge.InputPin);
		Path.RenderedPoints = FK2RerouteRouter::BuildRenderedPolyline(
			LogicalPoints,
			ShouldReverseKnotTangent(Path.OutputNode, PinRecords, Positions),
			ShouldReverseKnotTangent(Path.InputNode, PinRecords, Positions)
		);
		if (!WorkBudget.TryConsume(Path.RenderedPoints.Num()))
		{
			OutMetrics.bWorkBudgetExhausted = true;
			return;
		}
		double RenderedLength = 0.0;
		for (int32 PointIndex = 0; PointIndex < Path.RenderedPoints.Num(); ++PointIndex)
		{
			Path.RenderedBounds += Path.RenderedPoints[PointIndex];
			if (PointIndex > 0)
			{
				RenderedLength += FVector2D::Distance(Path.RenderedPoints[PointIndex - 1], Path.RenderedPoints[PointIndex]);
			}
		}
		// MinimumPreferredExecutionGap is the layout cell; every caller passes it.
		const double Cell = FMath::Max(1.0, MinimumPreferredExecutionGap);
		OutMetrics.LongWireCount += RenderedLength > ReadabilityWeights::LongWireCells * Cell ? 1 : 0;
		if (Path.bInputWire)
		{
			OutMetrics.InputWireExcessDistance += FMath::Max(
				0.0, FVector2D::Distance(OutputAnchor, InputAnchor) - ReadabilityWeights::InputWireSlackCells * Cell
			);
		}

		const double BackwardDistance = FMath::Max(0.0, OutputAnchor.X - InputAnchor.X);
		if (Edge.bExecution)
		{
			OutMetrics.BackwardExecutionDistance += BackwardDistance;
			if (BackwardDistance > ReadabilityEpsilon)
			{
				++OutMetrics.BackwardExecutionEdgeCount;
				OutMetrics.BackwardExecutionEdges.Add(Edge.Key);
				OutMetrics.BackwardExecutionDistances.Add(Edge.Key, BackwardDistance);
			}
			if (Edge.bPreferredAlignment)
			{
				const double VerticalError = FMath::Abs(OutputAnchor.Y - InputAnchor.Y);
				OutMetrics.PreferredExecutionVerticalError += VerticalError;
				if (VerticalError > ReadabilityEpsilon)
				{
					++OutMetrics.NonStraightPreferredExecutionEdgeCount;
					OutMetrics.NonStraightPreferredExecutionEdges.Add(Edge.Key);
				}
				const double HorizontalGap = InputAnchor.X - OutputAnchor.X;
				if (VerticalError <= ReadabilityEpsilon && HorizontalGap >= -ReadabilityEpsilon
					&& HorizontalGap < MinimumPreferredExecutionGap - ReadabilityEpsilon)
				{
					OutMetrics.InsufficientPreferredExecutionGaps.Add(Edge.Key);
				}
			}
		}
		else if (!Path.bInputWire)
		{
			OutMetrics.BackwardDataDistance += BackwardDistance;
			if (BackwardDistance > ReadabilityEpsilon)
			{
				++OutMetrics.BackwardDataEdgeCount;
				OutMetrics.BackwardDataEdges.Add(Edge.Key);
				OutMetrics.BackwardDataDistances.Add(Edge.Key, BackwardDistance);
			}
		}
	}
	OutMetrics.MeasuredWirePathCount = WirePaths.Num();

	for (const FMeasuredWirePath& Path : WirePaths)
	{
		if (Path.bInputWire) { continue; }
		for (const FAdapterNodeRecord& Node : Nodes)
		{
			if (Node.Node == Path.OutputNode || Node.Node == Path.InputNode) { continue; }
			const FVector2D* Position = Positions.Find(Node.Node);
			if (Position == nullptr) { continue; }
			const FBox2D NodeBounds = MakeNodeBox(*Position, Node.Size);
			const bool bBoundsSeparated = Path.RenderedBounds.Max.X <= NodeBounds.Min.X
									   || NodeBounds.Max.X <= Path.RenderedBounds.Min.X
									   || Path.RenderedBounds.Max.Y <= NodeBounds.Min.Y
									   || NodeBounds.Max.Y <= Path.RenderedBounds.Min.Y;
			if (bBoundsSeparated) { continue; }
			for (int32 PointIndex = 1; PointIndex < Path.RenderedPoints.Num(); ++PointIndex)
			{
				if (!WorkBudget.TryConsume(1))
				{
					OutMetrics.bWorkBudgetExhausted = true;
					return;
				}
				if (SegmentIntersectsBoxInterior(
						Path.RenderedPoints[PointIndex - 1], Path.RenderedPoints[PointIndex], NodeBounds
					))
				{
					OutMetrics.WiresThroughNodes.Add(Path.Key + TEXT("|") + Node.Key);
					break;
				}
			}
		}
	}

	// A Target input stacks above its reader (Docs/FORMATTING_STYLES.md, owner conventions), so its
	// wire must cross the other wires entering that reader below the Target pin. That crossing is the
	// convention, measured the same way on the authored and the candidate graph, not a defect.
	const auto IsTargetWire = [](const FMeasuredWirePath& Path)
	{
		return Path.OutputPin != nullptr && Path.InputPin != nullptr && IsTargetInputWire(*Path.OutputPin, *Path.InputPin);
	};
	for (int32 FirstIndex = 0; FirstIndex < WirePaths.Num(); ++FirstIndex)
	{
		const FMeasuredWirePath& First = WirePaths[FirstIndex];
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < WirePaths.Num(); ++SecondIndex)
		{
			const FMeasuredWirePath& Second = WirePaths[SecondIndex];
			if (First.Key == Second.Key) { continue; }
			if (First.InputNode == Second.InputNode && (IsTargetWire(First) || IsTargetWire(Second))) { continue; }
			const bool bBoundsSeparated = First.RenderedBounds.Max.X < Second.RenderedBounds.Min.X
									   || Second.RenderedBounds.Max.X < First.RenderedBounds.Min.X
									   || First.RenderedBounds.Max.Y < Second.RenderedBounds.Min.Y
									   || Second.RenderedBounds.Max.Y < First.RenderedBounds.Min.Y;
			if (bBoundsSeparated) { continue; }
			const int64 FirstSegmentCount = FMath::Max(0, First.RenderedPoints.Num() - 1);
			const int64 SecondSegmentCount = FMath::Max(0, Second.RenderedPoints.Num() - 1);
			if (SecondSegmentCount > 0 && FirstSegmentCount > WorkBudget.Remaining / SecondSegmentCount)
			{
				OutMetrics.bWorkBudgetExhausted = true;
				return;
			}
			if (!WorkBudget.TryConsume(FirstSegmentCount * SecondSegmentCount))
			{
				OutMetrics.bWorkBudgetExhausted = true;
				return;
			}

			TArray<FVector2D, TInlineAllocator<2>> IgnoredSharedTerminals;
			const auto AddIgnoredTerminal = [&IgnoredSharedTerminals](const FVector2D& Terminal)
			{
				if (!IgnoredSharedTerminals.ContainsByPredicate([&Terminal](const FVector2D& Existing)
																{ return Existing.Equals(Terminal); }))
				{
					IgnoredSharedTerminals.Add(Terminal);
				}
			};
			if (!First.RenderedPoints.IsEmpty() && !Second.RenderedPoints.IsEmpty())
			{
				if (PinsShareRenderedTerminal(First.OutputPin, Second.OutputPin))
				{
					AddIgnoredTerminal(First.RenderedPoints[0]);
				}
				if (PinsShareRenderedTerminal(First.OutputPin, Second.InputPin))
				{
					AddIgnoredTerminal(First.RenderedPoints[0]);
				}
				if (PinsShareRenderedTerminal(First.InputPin, Second.OutputPin))
				{
					AddIgnoredTerminal(First.RenderedPoints.Last());
				}
				if (PinsShareRenderedTerminal(First.InputPin, Second.InputPin))
				{
					AddIgnoredTerminal(First.RenderedPoints.Last());
				}
			}
			const int32 IntersectionCount =
				CountRenderedPolylineIntersections(First.RenderedPoints, Second.RenderedPoints, IgnoredSharedTerminals);
			if (IntersectionCount == 0) { continue; }

			const bool bFirstKeyFirst = First.Key.Compare(Second.Key, ESearchCase::CaseSensitive) < 0;
			const FString PairKey = bFirstKeyFirst ? First.Key + TEXT("|") + Second.Key
												   : Second.Key + TEXT("|") + First.Key;
			if (First.bExecution || Second.bExecution)
			{
				OutMetrics.ExecutionWireCrossings.Add(PairKey);
				OutMetrics.ExecutionWireCrossingCount += IntersectionCount;
				if (First.bExecution && Second.bExecution)
				{
					OutMetrics.ExecutionOnlyWireCrossingCount += IntersectionCount;
				}
			}
			else
			{
				OutMetrics.DataWireCrossings.Add(PairKey);
				OutMetrics.DataWireCrossingCount += IntersectionCount;
			}
		}
	}
}

void MeasureExecutionRootMovement(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& OriginalPositions,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const double LayoutCellSize,
	FReadabilityMetrics& OutMetrics
)
{
	TSet<UEdGraphNode*> ExecutionRoots;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		bool bHasExecutionOutput = false;
		bool bHasLinkedExecutionInput = false;
		for (const UEdGraphPin* Pin : Node.Node->Pins)
		{
			if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
			bHasExecutionOutput |= Pin->Direction == EGPD_Output;
			bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
		}
		if (bHasExecutionOutput && !bHasLinkedExecutionInput) { ExecutionRoots.Add(Node.Node); }
	}

	TArray<double> OriginalRootXs;
	OriginalRootXs.Reserve(ExecutionRoots.Num());
	for (UEdGraphNode* Root : ExecutionRoots)
	{
		const FVector2D* OriginalPosition = OriginalPositions.Find(Root);
		const FVector2D* CandidatePosition = CandidatePositions.Find(Root);
		if (OriginalPosition == nullptr || CandidatePosition == nullptr) { continue; }
		OriginalRootXs.Add(OriginalPosition->X);
		OutMetrics.MaximumExecutionRootHorizontalDrift = FMath::Max(
			OutMetrics.MaximumExecutionRootHorizontalDrift, FMath::Abs(OriginalPosition->X - CandidatePosition->X)
		);
		OutMetrics.MaximumExecutionRootVerticalDrift = FMath::Max(
			OutMetrics.MaximumExecutionRootVerticalDrift, FMath::Abs(OriginalPosition->Y - CandidatePosition->Y)
		);
	}
	if (!OriginalRootXs.IsEmpty())
	{
		OriginalRootXs.Sort();
		const int32 Middle = OriginalRootXs.Num() / 2;
		const double MedianRootX = OriginalRootXs.Num() % 2 == 0
									 ? (OriginalRootXs[Middle - 1] + OriginalRootXs[Middle]) * 0.5
									 : OriginalRootXs[Middle];
		const double SharedRootColumn = FMath::GridSnap(MedianRootX, LayoutCellSize);
		double OriginalMaximumDeviation = 0.0;
		double CandidateMaximumDeviation = 0.0;
		for (UEdGraphNode* Root : ExecutionRoots)
		{
			const FVector2D* OriginalPosition = OriginalPositions.Find(Root);
			const FVector2D* CandidatePosition = CandidatePositions.Find(Root);
			if (OriginalPosition == nullptr || CandidatePosition == nullptr) { continue; }
			OriginalMaximumDeviation =
				FMath::Max(OriginalMaximumDeviation, FMath::Abs(OriginalPosition->X - SharedRootColumn));
			CandidateMaximumDeviation =
				FMath::Max(CandidateMaximumDeviation, FMath::Abs(CandidatePosition->X - SharedRootColumn));
		}
		OutMetrics.ExecutionRootColumnDeviationIncrease = CandidateMaximumDeviation - OriginalMaximumDeviation;
	}

	const TArray<UEdGraphNode*> OrderedExecutionRoots = ExecutionRoots.Array();
	for (int32 FirstIndex = 0; FirstIndex < OrderedExecutionRoots.Num(); ++FirstIndex)
	{
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < OrderedExecutionRoots.Num(); ++SecondIndex)
		{
			const double OriginalDelta = OriginalPositions.FindChecked(OrderedExecutionRoots[FirstIndex]).Y
									   - OriginalPositions.FindChecked(OrderedExecutionRoots[SecondIndex]).Y;
			const double CandidateDelta = CandidatePositions.FindChecked(OrderedExecutionRoots[FirstIndex]).Y
										- CandidatePositions.FindChecked(OrderedExecutionRoots[SecondIndex]).Y;
			if (FMath::Abs(OriginalDelta) > ReadabilityEpsilon && OriginalDelta * CandidateDelta < -ReadabilityEpsilon)
			{
				++OutMetrics.ExecutionRootOrderInversionCount;
			}
		}
	}
}

[[nodiscard]]
FReadabilityMetrics MeasureReadability(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const int32 WorkBudget,
	const double MinimumPreferredExecutionGap,
	const bool bUsePlannedRoutes = false
)
{
	FReadabilityMetrics Metrics;
	FReadabilityWorkBudget RemainingWork(WorkBudget);
	MeasureNodeReadability(Nodes, PinRecords, Positions, MinimumPreferredExecutionGap, RemainingWork, Metrics);
	if (!Metrics.bWorkBudgetExhausted)
	{
		MeasureWireReadability(
			Nodes, Edges, PinRecords, Positions, MinimumPreferredExecutionGap, bUsePlannedRoutes, RemainingWork, Metrics
		);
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
	// A row-wrapped execution chain can trade one straight incoming gap for a longer backward
	// continuation. Its source can advance by one spacing cell while both endpoints snap by up to
	// half a cell in opposite directions, so the bounded local correction is at most two cells.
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
FString FindWireThroughNodeRegression(
	const FReadabilityMetrics& Original, const FReadabilityMetrics& Candidate, const bool bAllowRerouteTradeoffs
)
{
	(void)bAllowRerouteTradeoffs;
	if (ContainsNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes))
	{
		return FString::Printf(
			TEXT("the candidate makes a wire pass through a new node (%s)"),
			*FindFirstNewKey(Candidate.WiresThroughNodes, Original.WiresThroughNodes)
		);
	}
	return FString();
}

/**
 * Explains every new wire-under-node pair by wire kind, column span, and obstacle type so a
 * rejected layout says which layout decision produced it, not only the first offending key.
 */
[[nodiscard]]
FString DescribeNewWireNodeHits(
	const FPhysicalWireNodeMetrics& Original,
	const FPhysicalWireNodeMetrics& Candidate,
	const TMap<UEdGraphNode*, int32>& ExecutionRanks,
	const TMap<const UEdGraphNode*, int32>& Components
)
{
	const auto RankOf = [&ExecutionRanks](const UEdGraphNode* Node)
	{
		const int32* Rank = ExecutionRanks.Find(const_cast<UEdGraphNode*>(Node));
		return Rank != nullptr ? *Rank : INDEX_NONE;
	};
	const auto ComponentOf = [&Components](const UEdGraphNode* Node)
	{
		const int32* Component = Components.Find(Node);
		return Component != nullptr ? *Component : INDEX_NONE;
	};
	TMap<FString, int32> Categories;
	TArray<FString> Samples;
	int32 NewHits = 0;
	for (const FPhysicalWireNodeHit& Hit : Candidate.Hits)
	{
		if (Original.WiresThroughNodes.Contains(Hit.Key)) { continue; }
		++NewHits;
		const int32 SourceRank = RankOf(Hit.OutputNode);
		const int32 TargetRank = RankOf(Hit.InputNode);
		const int32 ObstacleRank = RankOf(Hit.Obstacle);
		const bool bSourceProvider = SourceRank == INDEX_NONE;
		const bool bBackward = Hit.InputAnchor.X <= Hit.OutputAnchor.X;
		const bool bCrossComponent = ComponentOf(Hit.OutputNode) != ComponentOf(Hit.InputNode);
		const bool bObstacleBetween = Hit.ObstacleBounds.Min.X >= FMath::Min(Hit.OutputAnchor.X, Hit.InputAnchor.X)
								   && Hit.ObstacleBounds.Max.X <= FMath::Max(Hit.OutputAnchor.X, Hit.InputAnchor.X);
		FString Shape;
		if (bCrossComponent) { Shape = TEXT("cross-subsection"); }
		else if (bBackward) { Shape = TEXT("backward"); }
		else if (bSourceProvider) { Shape = TEXT("from-provider"); }
		else if (TargetRank != INDEX_NONE && TargetRank - SourceRank > 1) { Shape = TEXT("long"); }
		else
		{
			Shape = TEXT("adjacent");
		}
		const FString Category = FString::Printf(
			TEXT("%s %s%s under %s%s"),
			Hit.bExecution ? TEXT("exec") : TEXT("data"),
			*Shape,
			Hit.bRerouted ? TEXT(" rerouted") : TEXT(""),
			ObstacleRank == INDEX_NONE ? TEXT("provider") : TEXT("exec node"),
			bObstacleBetween ? TEXT("") : TEXT(" outside span")
		);
		++Categories.FindOrAdd(Category);
		if (Samples.Num() < 6)
		{
			Samples.Add(
				FString::Printf(
					TEXT("[%s: ranks %d->%d over %d, dx %.0f dy %.0f, obstacle %s at (%.0f,%.0f)-(%.0f,%.0f)]"),
					*Category,
					SourceRank,
					TargetRank,
					ObstacleRank,
					Hit.InputAnchor.X - Hit.OutputAnchor.X,
					Hit.InputAnchor.Y - Hit.OutputAnchor.Y,
					*Hit.Obstacle->GetName(),
					Hit.ObstacleBounds.Min.X,
					Hit.ObstacleBounds.Min.Y,
					Hit.ObstacleBounds.Max.X,
					Hit.ObstacleBounds.Max.Y
				)
			);
		}
	}
	if (NewHits == 0) { return FString(); }
	Categories.ValueSort([](const int32 A, const int32 B) { return A > B; });
	TArray<FString> CategoryText;
	for (const TPair<FString, int32>& Category : Categories)
	{
		CategoryText.Add(FString::Printf(TEXT("%d %s"), Category.Value, *Category.Key));
	}
	return FString::Printf(
		TEXT("Wire-under-node analysis: %d new pair(s): %s; samples %s"),
		NewHits,
		*FString::Join(CategoryText, TEXT(", ")),
		*FString::Join(Samples, TEXT(" "))
	);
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
		// Generated/LLM graphs can begin with nearly every node stacked at one coordinate. In that
		// state a canonical left-to-right redraw may lengthen some data returns while eliminating
		// hundreds of overlaps, execution crossings, and wires under nodes. Treat a 50% aggregate
		// structural cleanup as the dominant readability win; ordinary authored graphs keep the
		// conservative backward-data gate.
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

/** Crossings are a soft cost: a candidate may add them only when the rest of the layout pays. */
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

/** Measurement only, off by default: lets an undecided policy be rendered before it is chosen. */
TAutoConsoleVariable<int32> CVarExperimentBranchSlicesClearOverlapOnly(
	TEXT("GraphFormatter.Experiment.BranchSlicesClearOverlapOnly"),
	1,
	TEXT("A branch arm clears only earlier arms and spine nodes it overlaps in X, not its parent slice's full width. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentJoinLanesTowardSpine(
	TEXT("GraphFormatter.Experiment.JoinLanesTowardSpine"),
	1,
	TEXT("Nodes that join an arm from outside it, and the wires into them, run on the spine side of the arms they pass. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentFloatingStartsBesideReader(
	TEXT("GraphFormatter.Experiment.FloatingStartsBesideReader"),
	1,
	TEXT("A node with an unwired exec input sits one column before its exec reader, not in the first column. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentTerminalStaircase(
	TEXT("GraphFormatter.Experiment.TerminalStaircase"),
	1,
	TEXT("A node whose three or more exec outputs each end at a terminal node puts each terminal on its pin row, stepping right where they would overlap. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentRerouteStaysInComment(
	TEXT("GraphFormatter.Experiment.RerouteStaysInComment"),
	1,
	TEXT("Document: an authored reroute whose wire ends are all in one comment stays in that comment's rows and out of the comments nested in it that hold none of the ends. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentRankLoopBodies(
	TEXT("GraphFormatter.Experiment.RankLoopBodies"),
	0,
	TEXT("Document: the nodes of an execution cycle take columns in exec order from the cycle's entry, so only the edges that close the cycle point backward. 0 (default): a cycle shares one column.")
);

TAutoConsoleVariable<int32> CVarExperimentBranchSlicesMoveTowardSpine(
	TEXT("GraphFormatter.Experiment.BranchSlicesMoveTowardSpine"),
	0,
	TEXT("Document: a branch arm also moves back toward its spine until it is the slice gap clear of what it overlaps in X. 0 (default): arms only move away from the spine.")
);

TAutoConsoleVariable<int32> CVarExperimentExecRerouteInstall(
	TEXT("GraphFormatter.Experiment.ExecRerouteInstall"),
	0,
	TEXT("Routing: install a planned route from an exec output, whose only link is the wire being replaced. 0 (default): the schema's break-others answer for an exec output rejects every such route.")
);

TAutoConsoleVariable<int32> CVarExperimentDeepInputsGrowLeft(
	TEXT("GraphFormatter.Experiment.DeepInputsGrowLeft"),
	0,
	TEXT("Document: for readers whose input tree is at least this many levels deep (own inputs are level 1; values below 2 mean 2), the inputs of a stacked input sit in a column to its left, top-aligned with it, and the gap before the reader's column widens to fit them. 0 (default): inputs of inputs stack below their own reader.")
);

TAutoConsoleVariable<int32> CVarExperimentReadersFollowProviders(
	TEXT("GraphFormatter.Experiment.ReadersFollowProviders"),
	0,
	TEXT("Document: within a lifecycle band, a subsection whose exec nodes read a value from another subsection's exec node comes after it. 1: the provider moves up to just before its first reader. 2: also, readers follow right after their provider. 0 (default): band, then entry name.")
);

TAutoConsoleVariable<int32> CVarExperimentLaneChainsStraightFirst(
	TEXT("GraphFormatter.Experiment.LaneChainsStraightFirst"),
	0,
	TEXT("Document: an authored data reroute chain first tries a run on its reader's pin row (knots evenly spread when the ")
		TEXT("pins share a row, else grouped before the reader) and takes it when its knots sit on no node and its drawn ")
			TEXT("wire passes under none. 0 (default): always a lane below its ends.")
);

TAutoConsoleVariable<int32> CVarExperimentKnotNetOtherSide(
	TEXT("GraphFormatter.Experiment.KnotNetOtherSide"),
	0,
	TEXT("Document: an authored reroute net whose lanes on its side (below; above for Target values) all leave wires under nodes also tries the lanes on the other side, and takes one only with fewer such wires. 0 (default): its side only.")
);

TAutoConsoleVariable<int32> CVarExperimentBoundEventsFollowBinder(
	TEXT("GraphFormatter.Experiment.BoundEventsFollowBinder"),
	0,
	TEXT("Document: an event whose delegate pin feeds a Bind node in another subsection is read right after that subsection and moves right until it ends one cell left of the Bind node. 0 (default): band and name order.")
);

TAutoConsoleVariable<int32> CVarExperimentSharedInputsAtFork(
	TEXT("GraphFormatter.Experiment.SharedInputsAtFork"),
	0,
	TEXT("Document: an input read in two or more slices of one branching node (a Sequence or Branch output each), and not in that node's own slice, stacks under that node instead of its first reader, so its wires run forward into every slice. 0 (default): it stacks under its earliest reader (R6).")
);

TAutoConsoleVariable<int32> CVarExperimentUnwiredNodesShareRow(
	TEXT("GraphFormatter.Experiment.UnwiredNodesShareRow"),
	0,
	TEXT("Document: subsections that follow each other and hold only nodes with no wire share one row, left to right. ")
		TEXT("0 (default): each is its own slice, a subsection gap apart.")
);

TAutoConsoleVariable<int32> CVarExperimentLanesNearerSide(
	TEXT("GraphFormatter.Experiment.LanesNearerSide"),
	0,
	TEXT("Document lanes: a generated lane for a wire that is not a Target wire also tries the rows above its ends. 1: the upper row wins when it needs less travel up and down and passes no more wired pins on the wire's two nodes. 2: the upper row wins when it crosses fewer wires, or as many and needs less travel. 0 (default): such lanes run below the ends.")
);

TAutoConsoleVariable<int32> CVarExperimentTidyKeepsAuthoredFrames(
	TEXT("GraphFormatter.Experiment.TidyKeepsAuthoredFrames"),
	0,
	TEXT("Tidy: a comment whose members all belong to one kept subsection moves with the block, and each side is the tighter of the user's edge and the padded edge, grown only as far as its members need. 0 (default): the box is fitted around its members with the full comment padding, which can overlap a neighbouring box the user drew close.")
);

TAutoConsoleVariable<int32> CVarExperimentNestedCommentsGrowParents(
	TEXT("GraphFormatter.Experiment.NestedCommentsGrowParents"),
	0,
	TEXT("Comments: a nested comment that grows around nodes it encloses is handled before its parent, and the parent keeps its padding around it. 0 (default): comments in key order; a parent can end flush with a grown child until the next format.")
);

TAutoConsoleVariable<int32> CVarExperimentWideInputsGrowLeft(
	TEXT("GraphFormatter.Experiment.WideInputsGrowLeft"),
	0,
	TEXT("Document: a stacked input with at least this many stacked inputs of its own (values below 2 mean 2) puts them in a column to its left, and the gap before the reader's column widens to fit them. 0 (default): off.")
);

TAutoConsoleVariable<int32> CVarExperimentLeftInputsAlignToPins(
	TEXT("GraphFormatter.Experiment.LeftInputsAlignToPins"),
	0,
	TEXT("Document: in a column of inputs left of their reader, each input moves down until its output pin is level with the pin it feeds; inputs sit one microgrid apart. 0 (default): one input per grid line, the first top-aligned.")
);

TAutoConsoleVariable<int32> CVarExperimentLeftInputsExtraGapCells(
	TEXT("GraphFormatter.Experiment.LeftInputsExtraGapCells"),
	0,
	TEXT("Document: extra grid cells before a column whose inputs grow left, for wires that pass it. 0 (default): none.")
);

TAutoConsoleVariable<int32> CVarExperimentStackFootprintAnchors(
	TEXT("GraphFormatter.Experiment.StackFootprintAnchors"),
	0,
	TEXT("Layout: an input that nothing placed reads (an unread value, a pure-data cycle) is placed where its whole input stack is clear of other nodes. 0 (default): only its own box is checked.")
);

TAutoConsoleVariable<int32> CVarExperimentMergeReroutes(
	TEXT("GraphFormatter.Experiment.MergeReroutes"),
	0,
	TEXT("Routing: an exec wire into an input that other wires also reach (a merge) may get reroutes; the other links stay. 0 (default): only inputs with one link are routed.")
);

TAutoConsoleVariable<int32> CVarExperimentLaneRetry(
	TEXT("GraphFormatter.Experiment.LaneRetry"),
	0,
	TEXT("Document: a wire that found no reroute lane tries again after the other wires took theirs, until a pass adds no lane, as a second format would. 0 (default): one pass.")
);

TAutoConsoleVariable<int32> CVarExperimentSplitDropsRerouteOnlyPieces(
	TEXT("GraphFormatter.Experiment.SplitDropsRerouteOnlyPieces"),
	1,
	TEXT("Document: when a comment splits, a slice that holds only reroutes does not become a new comment; those reroutes leave the comment. 0 turns it off.")
);

TAutoConsoleVariable<int32> CVarExperimentTidyFromDocument(
	TEXT("GraphFormatter.Experiment.TidyFromDocument"),
	1,
	TEXT("Tidy (Preserve Human Layout) lays each subsection out by the Document rules and moves it as one block to where the user had it. 1 (default) turns it on; 0 restores the old Tidy; 2 also applies it to Document, for measurement.")
);

TAutoConsoleVariable<float> CVarExperimentBackwardExecStepAllowanceCells(
	TEXT("GraphFormatter.Experiment.BackwardExecStepAllowanceCells"),
	0.0f,
	TEXT(
		"Experiment: a step may lengthen existing backward execution wires by up to this many layout cells when it "
		"adds no backward wire and removes a sub-cell gap. 0 keeps the strict rule."
	)
);

[[nodiscard]]
bool IsAllowedBackwardExecGrowth(const FReadabilityMetrics& Accepted, const FReadabilityMetrics& Candidate, const double LayoutCellSize)
{
	const double AllowanceCells = CVarExperimentBackwardExecStepAllowanceCells.GetValueOnGameThread();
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
FString FindAuthoredMovementRegression(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const FReadabilityMetrics& OriginalReadability,
	const FReadabilityMetrics& CandidateReadability,
	const double LayoutCellSize,
	const bool bAllowBroadHorizontalSpacingExpansion = false
)
{
	TSet<UEdGraphNode*> AuthoredNodeSet;
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> AuthoredRecords;
	TArray<UEdGraphNode*> ExecutionRoots;
	TArray<double> ExecutionRootXs;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		if (Node.Node == nullptr) { continue; }
		AuthoredNodeSet.Add(Node.Node);
		AuthoredRecords.Add(Node.Node, &Node);
		bool bHasExecutionOutput = false;
		bool bHasLinkedExecutionInput = false;
		for (const UEdGraphPin* Pin : Node.Node->Pins)
		{
			if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
			bHasExecutionOutput |= Pin->Direction == EGPD_Output;
			bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
		}
		if (bHasExecutionOutput && !bHasLinkedExecutionInput)
		{
			ExecutionRoots.Add(Node.Node);
			ExecutionRootXs.Add(Node.OriginalPosition.X);
		}
	}

	TMap<UEdGraphNode*, double> ExpectedHorizontalTranslations;
	if (!ExecutionRootXs.IsEmpty())
	{
		ExecutionRootXs.Sort();
		const int32 Middle = ExecutionRootXs.Num() / 2;
		const double MedianRootX = ExecutionRootXs.Num() % 2 == 0
									 ? (ExecutionRootXs[Middle - 1] + ExecutionRootXs[Middle]) * 0.5
									 : ExecutionRootXs[Middle];
		const double SharedRootColumn = FMath::GridSnap(MedianRootX, LayoutCellSize);
		for (UEdGraphNode* Root : ExecutionRoots)
		{
			const FAdapterNodeRecord* const* RootRecord = AuthoredRecords.Find(Root);
			if (RootRecord == nullptr) { continue; }
			const double Translation = SharedRootColumn - (*RootRecord)->OriginalPosition.X;
			const FVector2D* CandidateRootPosition = CandidatePositions.Find(Root);
			if (CandidateRootPosition == nullptr
				|| !FMath::IsNearlyEqual(
					CandidateRootPosition->X - (*RootRecord)->OriginalPosition.X, Translation, ReadabilityEpsilon
				))
			{
				// A paragraph receives the normalization only when its root actually made the
				// canonical column translation. Otherwise a downstream-only shift could masquerade
				// as harmless whole-paragraph movement and repeat on every invocation.
				continue;
			}
			TArray<UEdGraphNode*> Pending{ Root };
			for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
			{
				UEdGraphNode* Current = Pending[PendingIndex];
				if (Current == nullptr || ExpectedHorizontalTranslations.Contains(Current)) { continue; }
				ExpectedHorizontalTranslations.Add(Current, Translation);
				for (const UEdGraphPin* Pin : Current->Pins)
				{
					if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
					for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
					{
						UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked() : nullptr;
						if (LinkedNode != nullptr && AuthoredNodeSet.Contains(LinkedNode))
						{
							Pending.AddUnique(LinkedNode);
						}
					}
				}
			}
		}

		// Pure provider trees visually belong to their execution consumer. Extend the component
		// translation only when every already-assigned neighbour agrees, so a shared provider that
		// bridges two event islands is never dragged arbitrarily with one of them.
		for (int32 Pass = 0; Pass < Nodes.Num(); ++Pass)
		{
			bool bAssignedInPass = false;
			for (const FAdapterNodeRecord& Node : Nodes)
			{
				if (Node.Node == nullptr || ExpectedHorizontalTranslations.Contains(Node.Node)) { continue; }
				bool bHasExecutionPort = false;
				TOptional<double> AgreedTranslation;
				bool bAmbiguous = false;
				for (const UEdGraphPin* Pin : Node.Node->Pins)
				{
					if (Pin == nullptr) { continue; }
					bHasExecutionPort |= IsExecutionPin(*Pin);
					for (const UEdGraphPin* LinkedPin : Pin->LinkedTo)
					{
						UEdGraphNode* LinkedNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked() : nullptr;
						const double* LinkedTranslation = ExpectedHorizontalTranslations.Find(LinkedNode);
						if (LinkedTranslation == nullptr) { continue; }
						if (!AgreedTranslation.IsSet()) { AgreedTranslation = *LinkedTranslation; }
						else if (!FMath::IsNearlyEqual(AgreedTranslation.GetValue(), *LinkedTranslation, ReadabilityEpsilon))
						{
							bAmbiguous = true;
						}
					}
				}
				if (!bHasExecutionPort && AgreedTranslation.IsSet() && !bAmbiguous)
				{
					ExpectedHorizontalTranslations.Add(Node.Node, AgreedTranslation.GetValue());
					bAssignedInPass = true;
				}
			}
			if (!bAssignedInPass) { break; }
		}
	}

	int32 LargeMovementCount = 0;
	double MaximumNormalizedMovement = 0.0;
	const UEdGraphNode* FurthestMovedNode = nullptr;
	bool bLargeMovementsAreForwardWithLocalVerticalDrift = true;
	// A locally authored node can need one full execution-spacing column plus up to half a
	// coarse-grid cell of snap correction. Treat that combined adjustment as local; otherwise a
	// valid 620 -> 768 correction is postponed until a second formatter invocation.
	const double LocalMovementRadius = LayoutCellSize * 1.5;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		const FVector2D* CandidatePosition = CandidatePositions.Find(Node.Node);
		FVector2D TranslationNormalizedPosition = CandidatePosition != nullptr ? *CandidatePosition : Node.OriginalPosition;
		if (const double* Translation = ExpectedHorizontalTranslations.Find(Node.Node))
		{
			TranslationNormalizedPosition.X -= *Translation;
		}
		const double NormalizedMovement = CandidatePosition != nullptr
											? FVector2D::Distance(Node.OriginalPosition, TranslationNormalizedPosition)
											: 0.0;
		if (NormalizedMovement > MaximumNormalizedMovement)
		{
			MaximumNormalizedMovement = NormalizedMovement;
			FurthestMovedNode = Node.Node;
		}
		if (NormalizedMovement > LocalMovementRadius + ReadabilityEpsilon)
		{
			++LargeMovementCount;
			const FVector2D AuthoredDelta = CandidatePosition != nullptr ? *CandidatePosition - Node.OriginalPosition
																		 : FVector2D::ZeroVector;
			bLargeMovementsAreForwardWithLocalVerticalDrift &= AuthoredDelta.X >= -ReadabilityEpsilon
															&& FMath::Abs(AuthoredDelta.Y)
																   <= LocalMovementRadius + ReadabilityEpsilon;
		}
	}
	if (LargeMovementCount == 0) { return FString(); }

	const bool bReadabilityImproved =
		HasMaterialReadabilityImprovement(OriginalReadability, CandidateReadability, LayoutCellSize);
	bool bPreservesHorizontalOrder = bAllowBroadHorizontalSpacingExpansion;
	for (int32 LeftIndex = 0; bAllowBroadHorizontalSpacingExpansion && LeftIndex < Nodes.Num() && bPreservesHorizontalOrder;
		 ++LeftIndex)
	{
		const FAdapterNodeRecord& Left = Nodes[LeftIndex];
		const FVector2D* LeftCandidatePosition = CandidatePositions.Find(Left.Node);
		const FVector2D LeftCandidate = LeftCandidatePosition != nullptr ? *LeftCandidatePosition : Left.OriginalPosition;
		for (int32 RightIndex = 0; RightIndex < Nodes.Num(); ++RightIndex)
		{
			const FAdapterNodeRecord& Right = Nodes[RightIndex];
			if (Left.OriginalPosition.X + ReadabilityEpsilon >= Right.OriginalPosition.X) { continue; }
			const FVector2D* RightCandidatePosition = CandidatePositions.Find(Right.Node);
			const FVector2D RightCandidate = RightCandidatePosition != nullptr ? *RightCandidatePosition
																			   : Right.OriginalPosition;
			const bool bAuthoredRowsOverlap =
				Left.OriginalPosition.Y < Right.OriginalPosition.Y + Right.Size.Y - ReadabilityEpsilon
				&& Right.OriginalPosition.Y < Left.OriginalPosition.Y + Left.Size.Y - ReadabilityEpsilon;
			const bool bCandidateRowsOverlap = LeftCandidate.Y < RightCandidate.Y + Right.Size.Y - ReadabilityEpsilon
											&& RightCandidate.Y < LeftCandidate.Y + Left.Size.Y - ReadabilityEpsilon;
			if (!bAuthoredRowsOverlap && !bCandidateRowsOverlap) { continue; }
			if (LeftCandidate.X > RightCandidate.X + ReadabilityEpsilon)
			{
				bPreservesHorizontalOrder = false;
				break;
			}
		}
	}
	const bool bOrderPreservingHorizontalSpacingExpansion = bAllowBroadHorizontalSpacingExpansion
														 && bReadabilityImproved && bPreservesHorizontalOrder
														 && bLargeMovementsAreForwardWithLocalVerticalDrift;
	const int32 OriginalStructuralDefectCount = OriginalReadability.OverlapPairCount
											  + OriginalReadability.ExecutionWireCrossingCount
											  + OriginalReadability.WiresThroughNodes.Num();
	const bool bDenseCrossingField = OriginalReadability.ExecutionWireCrossingCount * 4 > Nodes.Num()
								  && OriginalReadability.WiresThroughNodes.Num() * 4 > Nodes.Num()
								  && OriginalStructuralDefectCount * 4 >= Nodes.Num() * 3;
	const bool bSeverelyTangled = OriginalReadability.OverlapPairCount > Nodes.Num() * 2
							   || OriginalReadability.ExecutionWireCrossingCount > Nodes.Num() * 2
							   || OriginalReadability.WiresThroughNodes.Num() > Nodes.Num() * 2 || bDenseCrossingField;
	// Preserve mode must not let a small tail of an otherwise hand-authored graph "walk" several
	// columns on every invocation merely because earlier safe moves made the next rank admissible.
	// A checked forward-only suffix expansion is exempt because its total displacement grows with
	// chain length; every admitted cell still has to remove a measured defect without changing order.
	const double MaximumAuthoredMovementRadius = LayoutCellSize * 12.0;
	if (!bSeverelyTangled && !bOrderPreservingHorizontalSpacingExpansion
		&& MaximumNormalizedMovement > MaximumAuthoredMovementRadius + ReadabilityEpsilon)
	{
		return FString::Printf(
			TEXT(
				"the candidate moves authored node '%s' %.0f units beyond its paragraph translation (maximum %.0f; "
				"broad=%s, horizontal-order=%s, local-vertical-drift=%s)"
			),
			FurthestMovedNode != nullptr ? *FurthestMovedNode->GetName() : TEXT("<unknown>"),
			MaximumNormalizedMovement,
			MaximumAuthoredMovementRadius,
			bAllowBroadHorizontalSpacingExpansion ? TEXT("yes") : TEXT("no"),
			bPreservesHorizontalOrder ? TEXT("yes") : TEXT("no"),
			bLargeMovementsAreForwardWithLocalVerticalDrift ? TEXT("yes") : TEXT("no")
		);
	}
	// Preserve mode is deliberately conservative. A small graph may move up to three helper nodes
	// when that straightens execution or removes a concrete readability defect. Larger authored
	// paragraphs must retain most of their mental map; a broad canonical redraw belongs to Reflow.
	// A severely tangled generated graph has no useful spatial mental map to preserve, so allow the
	// complete deterministic cleanup when the ordinary readability gates confirm a real gain.
	const int32 AllowedLargeMovementCount =
		bSeverelyTangled
			? Nodes.Num()
			: (bReadabilityImproved ? FMath::Max(3, FMath::CeilToInt(static_cast<double>(Nodes.Num()) * 0.65))
									: FMath::Max(1, FMath::FloorToInt(static_cast<double>(Nodes.Num()) * 0.35)));
	if (LargeMovementCount > AllowedLargeMovementCount && !bOrderPreservingHorizontalSpacingExpansion)
	{
		return FString::Printf(
			TEXT(
				"the candidate moves %d of %d authored nodes beyond the local %.0f-unit movement radius%s "
				"(broad=%s, horizontal-order=%s, local-vertical-drift=%s)"
			),
			LargeMovementCount,
			Nodes.Num(),
			LocalMovementRadius,
			bReadabilityImproved ? TEXT(" despite its readability gain") : TEXT(" without a material readability gain"),
			bAllowBroadHorizontalSpacingExpansion ? TEXT("yes") : TEXT("no"),
			bPreservesHorizontalOrder ? TEXT("yes") : TEXT("no"),
			bLargeMovementsAreForwardWithLocalVerticalDrift ? TEXT("yes") : TEXT("no")
		);
	}
	return FString();
}

[[nodiscard]]
FString FindReadabilityRegression(
	const FReadabilityMetrics& Original,
	const FReadabilityMetrics& Candidate,
	const double LayoutCellSize,
	const bool bPreserveHumanLayout,
	const bool bAllowRerouteTradeoffs = false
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
	// Routing is best-effort and can be skipped when no safe path exists or its work budget is
	// exhausted. Never accept a layout that depends on a later routing attempt for node clearance.
	if (FString Reason = FindWireThroughNodeRegression(Original, Candidate, bAllowRerouteTradeoffs); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (FString Reason = FindBackwardDataRegression(Original, Candidate, LayoutCellSize); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (FString Reason = FindCrossingTradeoffRegression(Original, Candidate, LayoutCellSize); !Reason.IsEmpty())
	{
		return Reason;
	}
	if (bPreserveHumanLayout)
	{
		if (FString Reason = FindRootPreservationRegression(Candidate); !Reason.IsEmpty()) { return Reason; }
	}
	return FString();
}

struct FReadabilityEvaluationContext
{
	TConstArrayView<FAdapterNodeRecord> ReadabilityNodes;
	TConstArrayView<FAdapterNodeRecord> AuthoredNodes;
	TConstArrayView<FAdapterEdgeRecord> Edges;
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords;
	const TMap<UEdGraphNode*, FVector2D>& OriginalPositions;
	const FReadabilityMetrics& OriginalReadability;
	int32 WorkBudget = 0;
	double LayoutCellSize = 1.0;
	bool bPreserveHumanLayout = false;
};

struct FCandidateReadabilityEvaluation
{
	FReadabilityMetrics Metrics;
	FString Regression;
};

[[nodiscard]]
FCandidateReadabilityEvaluation EvaluateReadabilityCandidate(
	const FReadabilityEvaluationContext& Context,
	const TMap<UEdGraphNode*, FVector2D>& CandidatePositions,
	const bool bUsePlannedRoutes,
	const bool bAllowRerouteTradeoffs = false,
	const bool bAllowBroadHorizontalSpacingExpansion = false
)
{
	FCandidateReadabilityEvaluation Evaluation;
	Evaluation.Metrics = MeasureReadability(
		Context.ReadabilityNodes,
		Context.Edges,
		Context.PinRecords,
		CandidatePositions,
		Context.WorkBudget,
		Context.LayoutCellSize,
		bUsePlannedRoutes
	);
	if (!Context.OriginalReadability.bWorkBudgetExhausted && !Evaluation.Metrics.bWorkBudgetExhausted)
	{
		MeasureExecutionRootMovement(
			Context.ReadabilityNodes, Context.OriginalPositions, CandidatePositions, Context.LayoutCellSize, Evaluation.Metrics
		);
	}
	Evaluation.Regression = FindReadabilityRegression(
		Context.OriginalReadability, Evaluation.Metrics, Context.LayoutCellSize, Context.bPreserveHumanLayout, bAllowRerouteTradeoffs
	);
	if (Evaluation.Regression.IsEmpty() && Context.bPreserveHumanLayout)
	{
		Evaluation.Regression = FindAuthoredMovementRegression(
			Context.AuthoredNodes,
			CandidatePositions,
			Context.OriginalReadability,
			Evaluation.Metrics,
			Context.LayoutCellSize,
			bAllowBroadHorizontalSpacingExpansion
		);
	}
	return Evaluation;
}

/**
 * The conservative fallback interpolates between the authored and the primary layout. Its steps are
 * measured against both, never against the previous step, so no number of accepted steps can carry
 * an input away from its reader or widen the graph past either layout. Slack is added to the primary
 * side only: the next format's authored layout is this one's result, so slack on the authored side
 * would grow the limit by one slack per format and the result would never settle.
 */
struct FFallbackShapeLimits
{
	TMap<FString, double> MaximumInputWireLengths;
	FVector2D MaximumExtent = FVector2D::ZeroVector;
	double LayoutCellSize = 1.0;
};

/** Input wires may grow this much beyond the longer of their authored and primary length. */
constexpr double FallbackInputWireSlackCells = 2.0;
/** The layout may grow this much beyond the larger of its authored and primary extent. */
constexpr double FallbackExtentSlackCells = 8.0;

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
	FVector2D OutputAnchor;
	FVector2D InputAnchor;
	if (!TryResolveEdgeAnchors(Edge, PinRecords, Positions, OutputAnchor, InputAnchor)) { return {}; }
	return FVector2D::Distance(OutputAnchor, InputAnchor);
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

struct FConservativeFallbackResult
{
	TMap<UEdGraphNode*, FVector2D> Positions;
	FReadabilityMetrics Readability;
	TArray<FString> Diagnostics;
	int32 MovedNodeCount = 0;
	int32 EvaluatedStepCount = 0;
	int32 AcceptedStepCount = 0;
	int32 RejectedStepCount = 0;
	bool bReachedFixedPoint = true;
	bool bUsedBroadHorizontalSpacingExpansion = false;
};

/** A plain authored data reroute chain: one link into and out of every knot, semantic ends. */
struct FAuthoredLaneChain
{
	UEdGraphPin* OutputPin = nullptr;
	UEdGraphPin* InputPin = nullptr;
	/** Source to reader. */
	TArray<UEdGraphNode*> Knots;
	FString Key;
};

/** A horizontal reroute run already used by an earlier wire. */
struct FRerouteLane
{
	double Y = 0.0;
	double Left = 0.0;
	double Right = 0.0;
};

/**
 * The rows a comment's member nodes span, widened to just under the comment split gap; reroutes whose
 * wire ends are all members stay in them.
 */
struct FKnotNetBand
{
	TSet<const UEdGraphNode*> Members;
	double Top = 0.0;
	double Bottom = 0.0;
	/** Member node boxes. */
	TArray<FBox2D> MemberBoxes;
	/**
	 * One box per vertical slice of the members (cut where rows are two cells apart, as the comment split
	 * cuts), grown by the comment padding: a knot centre inside one lands in the comment.
	 */
	TArray<FBox2D> Boxes;
};

/**
 * Boxes of the comments nested in Home (every member is Home's) that hold none of Ends; reroutes of
 * those ends stay out of them. Comments outside Home are kept apart by the frame pass.
 */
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

/** The smallest band whose comment holds every one of Ends, or null. */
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

/** One wire to put on a reroute lane, from its output pin anchor to its input pin anchor. */
struct FLaneRequest
{
	FString Key;
	FVector2D Source = FVector2D::ZeroVector;
	FVector2D Target = FVector2D::ZeroVector;
	const UEdGraphNode* SourceNode = nullptr;
	const UEdGraphNode* TargetNode = nullptr;
	const UEdGraphPin* SourcePin = nullptr;
	const UEdGraphPin* TargetPin = nullptr;
	/** The wire carries a Target (`self`) value, so its lane runs above. */
	bool bAbove = false;
	/** An authored chain keeps its knot count, spread evenly; 0 places knots on column edges. */
	int32 KnotCount = 0;
	/** Top and bottom of the comment rows both ends sit in; the lane stays inside them when set. */
	TOptional<FVector2D> Rows;
	/** With Rows: boxes of comments that hold neither end; no knot centre may land in one. */
	TArray<FBox2D> ForeignBoxes;
	/** The drawn paths of the other wires, with their bounds, for counting the crossings of a lane. */
	TArray<TPair<FBox2D, TArray<FVector2D>>> OtherWires;
};

/** Crossings between a drawn path and other drawn paths; segments that only touch do not count. */
[[nodiscard]]
int32 CountPolylineCrossings(TConstArrayView<FVector2D> Path, TConstArrayView<TPair<FBox2D, TArray<FVector2D>>> Others)
{
	const auto Cross = [](const FVector2D A, const FVector2D B, const FVector2D C)
	{ return (B.X - A.X) * (C.Y - A.Y) - (B.Y - A.Y) * (C.X - A.X); };
	const auto Proper = [&Cross](const FVector2D A, const FVector2D B, const FVector2D C, const FVector2D D)
	{
		const double First = Cross(A, B, C);
		const double Second = Cross(A, B, D);
		const double Third = Cross(C, D, A);
		const double Fourth = Cross(C, D, B);
		return ((First > ReadabilityEpsilon && Second < -ReadabilityEpsilon)
				|| (First < -ReadabilityEpsilon && Second > ReadabilityEpsilon))
			&& ((Third > ReadabilityEpsilon && Fourth < -ReadabilityEpsilon)
				|| (Third < -ReadabilityEpsilon && Fourth > ReadabilityEpsilon));
	};
	FBox2D Bounds(EForceInit::ForceInit);
	for (const FVector2D& Point : Path)
	{
		Bounds += Point;
	}
	int32 Count = 0;
	for (const TPair<FBox2D, TArray<FVector2D>>& Other : Others)
	{
		if (!Bounds.Intersect(Other.Key)) { continue; }
		for (int32 Index = 1; Index < Path.Num(); ++Index)
		{
			for (int32 OtherIndex = 1; OtherIndex < Other.Value.Num(); ++OtherIndex)
			{
				Count += Proper(Path[Index - 1], Path[Index], Other.Value[OtherIndex - 1], Other.Value[OtherIndex]) ? 1
																													: 0;
			}
		}
	}
	return Count;
}

/**
 * Document reroute lanes (Docs/FORMATTING_STYLES.md, owner conventions): knot centres on one grid
 * row at least one cell clear of every node the lane spans, endpoints included, below the wire's
 * ends, or above when it feeds a Target pin; never on a row an earlier lane uses over the same
 * span. The last knot sits in the reader's input column. An authored chain's first knot sits just
 * right of its source and the rest evenly between. A generated lane's first knot sits on the input
 * edge of the first column it spans (the next node's input pins), with one knot on each spanned
 * column's output and input edge when `bColumnEdges` is set and the cap allows. When the drawn wire
 * still passes under a node, the last knot steps left, then the lane steps further out. Returns the
 * knot centres, or nothing when no free lane was found; `bOutClear` says whether the drawn wire is
 * clear of every node. The chosen lane is added to `Lanes`.
 */
[[nodiscard]]
TArray<FVector2D> PlanRerouteLane(
	const FLaneRequest& Request,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	TArray<FRerouteLane>& Lanes,
	const double Cell,
	const double Microgrid,
	const bool bColumnEdges,
	const int32 MaxKnots,
	const bool bAcceptUnclear,
	bool& bOutClear,
	const int32 OtherSideMode = 0
)
{
	bOutClear = false;
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	const FVector2D Source = Request.Source;
	const FVector2D Target = Request.Target;
	const double FirstFreeX = FMath::CeilToDouble((Source.X + KnotHalf.X + Microgrid) / Microgrid) * Microgrid;

	// Columns the wire spans: the X extents of the nodes between its pins, merged where they overlap.
	TArray<FVector2D> Columns;
	if (Request.KnotCount == 0)
	{
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
		{
			if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
			const FBox2D& Box = Obstacle.Value;
			if (Box.Max.X <= Source.X || Box.Min.X >= Target.X) { continue; }
			Columns.Add(FVector2D(FMath::Max(Box.Min.X, FirstFreeX), FMath::Min(Box.Max.X, Target.X)));
		}
		Columns.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
		TArray<FVector2D> Merged;
		for (const FVector2D& Column : Columns)
		{
			if (!Merged.IsEmpty() && Column.X <= Merged.Last().Y)
			{
				Merged.Last().Y = FMath::Max(Merged.Last().Y, Column.Y);
			}
			else
			{
				Merged.Add(Column);
			}
		}
		Columns = MoveTemp(Merged);
	}
	const auto KnotCentres = [&](const double LastX, const double Y)
	{
		TArray<double> Xs;
		if (Request.KnotCount > 0)
		{
			const int32 Count = Request.KnotCount;
			const double FirstX = Count == 1 ? LastX : FirstFreeX;
			for (int32 Index = 0; Index < Count; ++Index)
			{
				const double Alpha = Count == 1 ? 1.0 : static_cast<double>(Index) / static_cast<double>(Count - 1);
				Xs.Add(FMath::RoundToDouble(FMath::Lerp(FirstX, LastX, Alpha) / Microgrid) * Microgrid);
			}
			Xs.Last() = LastX;
		}
		else
		{
			TArray<double> Edges;
			for (const FVector2D& Column : Columns)
			{
				Edges.Add(Column.X);
				if (bColumnEdges) { Edges.Add(Column.Y); }
			}
			if (Edges.IsEmpty() || Edges.Num() + 1 > MaxKnots) { Edges = { Edges.IsEmpty() ? FirstFreeX : Edges[0] }; }
			const double MinimumSpacing = RerouteKnotWidth + Microgrid;
			for (const double Edge : Edges)
			{
				const double X = FMath::RoundToDouble(Edge / Microgrid) * Microgrid;
				if (X + MinimumSpacing > LastX) { break; }
				if (!Xs.IsEmpty() && X < Xs.Last() + MinimumSpacing) { continue; }
				Xs.Add(X);
			}
			Xs.Add(LastX);
		}
		TArray<FVector2D> Centres;
		for (const double X : Xs)
		{
			Centres.Add(FVector2D(X, Y));
		}
		return Centres;
	};
	const auto SpanOf = [&](const TArray<FVector2D>& Centres)
	{
		double Left = FMath::Min(Source.X, Target.X);
		double Right = FMath::Max(Source.X, Target.X);
		for (const FVector2D& Centre : Centres)
		{
			Left = FMath::Min(Left, Centre.X - KnotHalf.X);
			Right = FMath::Max(Right, Centre.X + KnotHalf.X);
		}
		return FVector2D(Left, Right);
	};
	const auto LaneIsFree = [&](const double Y, const FVector2D Span)
	{
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
		{
			const FBox2D& Box = Obstacle.Value;
			if (Box.Max.X < Span.X || Box.Min.X > Span.Y) { continue; }
			if (Y < Box.Max.Y + Cell - ReadabilityEpsilon && Y > Box.Min.Y - Cell + ReadabilityEpsilon)
			{
				return false;
			}
		}
		for (const FRerouteLane& Lane : Lanes)
		{
			if (FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Span.X && Lane.Left <= Span.Y) { return false; }
		}
		return true;
	};
	const auto RouteIsClear = [&](const TArray<FVector2D>& Centres)
	{
		TArray<FVector2D> Logical{ Source };
		Logical.Append(Centres);
		Logical.Add(Target);
		const TArray<FVector2D> Rendered = FK2RerouteRouter::BuildRenderedPolyline(Logical);
		for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
		{
			if (Obstacle.Key == Request.SourceNode || Obstacle.Key == Request.TargetNode) { continue; }
			for (int32 Index = 1; Index < Rendered.Num(); ++Index)
			{
				if (SegmentIntersectsBoxInterior(Rendered[Index - 1], Rendered[Index], Obstacle.Value))
				{
					return false;
				}
			}
		}
		return true;
	};

	constexpr int32 MaximumLaneSteps = 256;
	constexpr int32 LanesTried = 4;
	constexpr int32 ColumnSteps = 4;
	const auto SearchSide = [&](const bool bAboveSide, TArray<FVector2D>& OutChosen, TArray<FVector2D>& OutFirstFree)
	{
		const double Step = bAboveSide ? -Cell : Cell;
		const double StartY = bAboveSide ? FMath::FloorToDouble(FMath::Min(Source.Y, Target.Y) / Cell) * Cell
										 : FMath::CeilToDouble(FMath::Max(Source.Y, Target.Y) / Cell) * Cell;
		int32 FreeLanes = 0;
		for (int32 LaneStep = 0; LaneStep < MaximumLaneSteps && FreeLanes < LanesTried && OutChosen.IsEmpty(); ++LaneStep)
		{
			const double Y = StartY + Step * LaneStep;
			bool bLaneFree = false;
			for (int32 Column = 0; Column < ColumnSteps && OutChosen.IsEmpty(); ++Column)
			{
				const double LastX = Target.X - Microgrid * static_cast<double>(1 + 2 * Column);
				TArray<FVector2D> Centres = KnotCentres(LastX, Y);
				if (!LaneIsFree(Y, SpanOf(Centres))) { continue; }
				bLaneFree = true;
				if (OutFirstFree.IsEmpty()) { OutFirstFree = Centres; }
				if (RouteIsClear(Centres)) { OutChosen = MoveTemp(Centres); }
			}
			FreeLanes += bLaneFree ? 1 : 0;
		}
	};
	TArray<FVector2D> Chosen;
	TArray<FVector2D> FirstFree;
	if (Request.KnotCount > 0 && CVarExperimentLaneChainsStraightFirst.GetValueOnAnyThread() != 0)
	{
		const double LastX = FMath::FloorToDouble((Target.X - KnotHalf.X - Microgrid) / Microgrid) * Microgrid;
		TArray<FVector2D> Straight;
		if (FMath::Abs(Source.Y - Target.Y) <= ReadabilityEpsilon) { Straight = KnotCentres(LastX, Target.Y); }
		else
		{
			const double Pitch = FMath::CeilToDouble((RerouteKnotWidth + Microgrid) / Microgrid) * Microgrid;
			for (int32 Index = Request.KnotCount - 1; Index >= 0; --Index)
			{
				Straight.Add(FVector2D(LastX - Pitch * static_cast<double>(Index), Target.Y));
			}
		}
		const bool bFits = !Straight.IsEmpty() && Straight[0].X - KnotHalf.X >= Source.X + Microgrid;
		const FVector2D Span = bFits ? SpanOf(Straight) : FVector2D::ZeroVector;
		const bool bLaneTaken =
			bFits
			&& Lanes.ContainsByPredicate(
				[&Straight, Span](const FRerouteLane& Lane)
				{ return FMath::IsNearlyEqual(Lane.Y, Straight[0].Y) && Lane.Right >= Span.X && Lane.Left <= Span.Y; }
			);
		const bool bOnNode = bFits
						  && Straight.ContainsByPredicate(
							  [&](const FVector2D& Centre)
							  {
								  const FBox2D Knot(Centre - KnotHalf, Centre + KnotHalf);
								  for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
								  {
									  if (Obstacle.Value.Intersect(Knot)) { return true; }
								  }
								  return Request.ForeignBoxes.ContainsByPredicate([&Centre](const FBox2D& Box)
																				  { return Box.IsInside(Centre); });
							  }
						  );
		if (bFits && !bLaneTaken && !bOnNode && RouteIsClear(Straight))
		{
			bOutClear = true;
			Lanes.Add(FRerouteLane{ Straight[0].Y, Span.X, Span.Y });
			return Straight;
		}
	}
	SearchSide(Request.bAbove, Chosen, FirstFree);
	// A clear lane on the other side wins when the wire travels less far up and down to reach it and
	// passes no more wired pins on its two nodes (mode 1), or crosses fewer wires, else as many and
	// travels less (mode 2).
	if (OtherSideMode != 0 && !Request.bAbove && Request.KnotCount == 0)
	{
		TArray<FVector2D> OtherChosen;
		TArray<FVector2D> OtherFirstFree;
		SearchSide(true, OtherChosen, OtherFirstFree);
		const auto Travel = [&Source, &Target](const TArray<FVector2D>& Centres)
		{ return FMath::Abs(Centres[0].Y - Source.Y) + FMath::Abs(Centres[0].Y - Target.Y); };
		// A wire that leaves its pin upward passes in front of the wired pins above it on that node.
		const auto WiredPinsPassed = [](const UEdGraphPin* Pin, const bool bAboveSide)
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
				Count += bBeforePin == bAboveSide ? 1 : 0;
			}
			return Count;
		};
		const auto Crossings = [&](const TArray<FVector2D>& Centres)
		{
			TArray<FVector2D> Logical{ Source };
			Logical.Append(Centres);
			Logical.Add(Target);
			return CountPolylineCrossings(FK2RerouteRouter::BuildRenderedPolyline(Logical), Request.OtherWires);
		};
		bool bTakeOther = !OtherChosen.IsEmpty() && Chosen.IsEmpty();
		if (!OtherChosen.IsEmpty() && !Chosen.IsEmpty() && OtherSideMode == 1)
		{
			const int32 PassedAbove = WiredPinsPassed(Request.SourcePin, true) + WiredPinsPassed(Request.TargetPin, true);
			const int32 PassedBelow = WiredPinsPassed(Request.SourcePin, false) + WiredPinsPassed(Request.TargetPin, false);
			bTakeOther = PassedAbove <= PassedBelow && Travel(OtherChosen) < Travel(Chosen);
		}
		else if (!OtherChosen.IsEmpty() && !Chosen.IsEmpty())
		{
			const int32 Above = Crossings(OtherChosen);
			const int32 Below = Crossings(Chosen);
			bTakeOther = Above < Below || (Above == Below && Travel(OtherChosen) < Travel(Chosen));
		}
		if (bTakeOther) { Chosen = MoveTemp(OtherChosen); }
	}
	// Owner rule: a reroute sits in the comment box of its wire's ends. A lane that leaves the ends'
	// comment rows is replaced by the clear row inside them nearest the ends, else the nearest row whose
	// knots sit on no node.
	const auto InForeignBox = [&Request](const TArray<FVector2D>& Centres)
	{
		return Centres.ContainsByPredicate(
			[&Request](const FVector2D& Centre)
			{
				return Request.ForeignBoxes.ContainsByPredicate([&Centre](const FBox2D& Box)
																{ return Box.IsInside(Centre); });
			}
		);
	};
	const TArray<FVector2D>& Picked = !Chosen.IsEmpty() ? Chosen : FirstFree;
	if (Request.Rows.IsSet()
		&& (Picked.IsEmpty() || Picked[0].Y < Request.Rows->X || Picked[0].Y > Request.Rows->Y || InForeignBox(Picked)))
	{
		const auto LaneTaken = [&Lanes](const double Y, const FVector2D Span)
		{
			return Lanes.ContainsByPredicate(
				[Y, Span](const FRerouteLane& Lane)
				{ return FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Span.X && Lane.Left <= Span.Y; }
			);
		};
		const auto KnotsOnNode = [&Obstacles, &KnotHalf](const TArray<FVector2D>& Centres)
		{
			return Centres.ContainsByPredicate(
				[&](const FVector2D& Centre)
				{
					const FBox2D Knot(Centre - KnotHalf, Centre + KnotHalf);
					for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
					{
						if (Obstacle.Value.Intersect(Knot)) { return true; }
					}
					return false;
				}
			);
		};
		const double Middle = 0.5 * (Source.Y + Target.Y);
		TArray<FVector2D> InsideClear;
		TArray<FVector2D> InsideFree;
		double ClearDistance = TNumericLimits<double>::Max();
		double FreeDistance = TNumericLimits<double>::Max();
		for (double Y = FMath::CeilToDouble(Request.Rows->X / Cell) * Cell; Y <= Request.Rows->Y + ReadabilityEpsilon;
			 Y += Cell)
		{
			const double Distance = FMath::Abs(Y - Middle);
			for (int32 Column = 0; Column < ColumnSteps; ++Column)
			{
				const double LastX = Target.X - Microgrid * static_cast<double>(1 + 2 * Column);
				TArray<FVector2D> Centres = KnotCentres(LastX, Y);
				if (LaneTaken(Y, SpanOf(Centres)) || KnotsOnNode(Centres) || InForeignBox(Centres)) { continue; }
				if (Distance < FreeDistance)
				{
					FreeDistance = Distance;
					InsideFree = Centres;
				}
				if (Distance < ClearDistance && RouteIsClear(Centres))
				{
					ClearDistance = Distance;
					InsideClear = MoveTemp(Centres);
					break;
				}
			}
		}
		if (!InsideClear.IsEmpty() || !InsideFree.IsEmpty())
		{
			Chosen = MoveTemp(InsideClear);
			FirstFree = MoveTemp(InsideFree);
		}
	}
	bOutClear = !Chosen.IsEmpty();
	if (Chosen.IsEmpty())
	{
		if (!bAcceptUnclear || FirstFree.IsEmpty()) { return {}; }
		Chosen = MoveTemp(FirstFree);
	}
	const FVector2D Span = SpanOf(Chosen);
	Lanes.Add(FRerouteLane{ Chosen[0].Y, Span.X, Span.Y });
	return Chosen;
}

/** Places authored lane chains with `PlanRerouteLane`; returns knot top-left positions and fills `OutLanes`. */
[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredLaneChains(
	TConstArrayView<FAuthoredLaneChain> Chains,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	const double Cell,
	const double Microgrid,
	TArray<FRerouteLane>& OutLanes,
	TArray<FString>& OutDiagnostics,
	const TConstArrayView<FKnotNetBand> Bands = {}
)
{
	TMap<UEdGraphNode*, FVector2D> Placed;
	const FVector2D KnotHalf(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
	const auto Anchor = [&PinRecords, &Positions](const UEdGraphPin* Pin, FVector2D& OutAnchor)
	{
		const FVector2D* Position = Positions.Find(Pin->GetOwningNodeUnchecked());
		const FAdapterPinRecord* Record = PinRecords.Find(Pin);
		if (Position == nullptr || Record == nullptr) { return false; }
		OutAnchor = *Position + Record->Offset;
		return true;
	};
	for (const FAuthoredLaneChain& Chain : Chains)
	{
		FLaneRequest Request;
		Request.Key = Chain.Key;
		if (!Anchor(Chain.OutputPin, Request.Source) || !Anchor(Chain.InputPin, Request.Target)) { continue; }
		Request.SourceNode = Chain.OutputPin->GetOwningNodeUnchecked();
		Request.TargetNode = Chain.InputPin->GetOwningNodeUnchecked();
		Request.bAbove = Chain.InputPin->PinName == UEdGraphSchema_K2::PN_Self;
		Request.KnotCount = Chain.Knots.Num();
		const TArray<const UEdGraphNode*> Ends{ Request.SourceNode, Request.TargetNode };
		if (const FKnotNetBand* Band = FindKnotNetBand(Bands, Ends))
		{
			Request.Rows = FVector2D(Band->Top, Band->Bottom);
			Request.ForeignBoxes = ForeignCommentBoxes(Bands, Ends, *Band);
		}
		bool bClear = false;
		const TArray<FVector2D> Chosen =
			PlanRerouteLane(Request, Obstacles, OutLanes, Cell, Microgrid, false, Chain.Knots.Num(), true, bClear);
		if (Chosen.Num() != Chain.Knots.Num()) { continue; }
		if (!bClear)
		{
			OutDiagnostics.Add(
				FString::Printf(
					TEXT("Reroute lane for '%s' passes under a node; no clear lane was found nearby."), *Chain.Key
				)
			);
		}
		for (int32 Index = 0; Index < Chain.Knots.Num(); ++Index)
		{
			const FVector2D TopLeft = Chosen[Index] - KnotHalf;
			Placed.Add(Chain.Knots[Index], FVector2D(FMath::RoundToDouble(TopLeft.X), FMath::RoundToDouble(TopLeft.Y)));
		}
	}
	return Placed;
}

[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> BuildAuthoredRerouteColumnAlignments(
	TConstArrayView<FAdapterNodeRecord> Nodes,
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions
)
{
	TMap<UEdGraphNode*, const FAdapterNodeRecord*> NodeRecords;
	TSet<UEdGraphNode*> Knots;
	for (const FAdapterNodeRecord& Node : Nodes)
	{
		NodeRecords.Add(Node.Node, &Node);
		if (Node.Node != nullptr && Node.Node->IsA<UK2Node_Knot>()) { Knots.Add(Node.Node); }
	}

	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> IncomingEdges;
	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> OutgoingEdges;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotPredecessors;
	TMap<UEdGraphNode*, TArray<UEdGraphNode*>> KnotSuccessors;
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (Knots.Contains(Source)) { OutgoingEdges.FindOrAdd(Source).Add(&Edge); }
		if (Knots.Contains(Target)) { IncomingEdges.FindOrAdd(Target).Add(&Edge); }
		if (Knots.Contains(Source) && Knots.Contains(Target))
		{
			KnotSuccessors.FindOrAdd(Source).AddUnique(Target);
			KnotPredecessors.FindOrAdd(Target).AddUnique(Source);
		}
	}

	const auto StableNodeLess = [&NodeRecords](const UEdGraphNode& Left, const UEdGraphNode& Right)
	{
		const FAdapterNodeRecord* const* LeftRecord = NodeRecords.Find(&Left);
		const FAdapterNodeRecord* const* RightRecord = NodeRecords.Find(&Right);
		const FString LeftKey = LeftRecord != nullptr ? (*LeftRecord)->Key : Left.GetName();
		const FString RightKey = RightRecord != nullptr ? (*RightRecord)->Key : Right.GetName();
		return LeftKey < RightKey;
	};
	for (TPair<UEdGraphNode*, TArray<UEdGraphNode*>>& Pair : KnotPredecessors)
	{
		Pair.Value.Sort([&StableNodeLess](const UEdGraphNode& Left, const UEdGraphNode& Right)
						{ return StableNodeLess(Left, Right); });
	}
	for (TPair<UEdGraphNode*, TArray<UEdGraphNode*>>& Pair : KnotSuccessors)
	{
		Pair.Value.Sort([&StableNodeLess](const UEdGraphNode& Left, const UEdGraphNode& Right)
						{ return StableNodeLess(Left, Right); });
	}
	const auto StableEdgeLess = [](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
	{ return Left.Key < Right.Key; };
	for (TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Pair : IncomingEdges)
	{
		Pair.Value.Sort([&StableEdgeLess](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
						{ return StableEdgeLess(Left, Right); });
	}
	for (TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Pair : OutgoingEdges)
	{
		Pair.Value.Sort([&StableEdgeLess](const FAdapterEdgeRecord& Left, const FAdapterEdgeRecord& Right)
						{ return StableEdgeLess(Left, Right); });
	}

	const auto ResolvePinX = [&PinRecords, &Positions](const UEdGraphPin* Pin, double& OutX)
	{
		if (Pin == nullptr) { return false; }
		UEdGraphNode* Owner = Pin->GetOwningNodeUnchecked();
		const FVector2D* Position = Positions.Find(Owner);
		const FAdapterPinRecord* Record = PinRecords.Find(Pin);
		if (Position == nullptr || Record == nullptr) { return false; }
		OutX = Position->X + Record->Offset.X;
		return true;
	};
	const auto ResolveOutputColumnX = [&NodeRecords, &PinRecords, &Positions](const UEdGraphNode& Node, double& OutX)
	{
		const FVector2D* Position = Positions.Find(&Node);
		if (Position == nullptr) { return false; }
		bool bFoundOutput = false;
		for (const UEdGraphPin* Pin : Node.Pins)
		{
			if (Pin == nullptr || Pin->Direction != EGPD_Output) { continue; }
			if (const FAdapterPinRecord* Record = PinRecords.Find(Pin))
			{
				OutX = bFoundOutput ? FMath::Max(OutX, Position->X + Record->Offset.X) : Position->X + Record->Offset.X;
				bFoundOutput = true;
			}
		}
		if (bFoundOutput) { return true; }
		const FAdapterNodeRecord* const* Record = NodeRecords.Find(&Node);
		if (Record == nullptr) { return false; }
		OutX = Position->X + (*Record)->Size.X;
		return true;
	};
	const auto FindSemanticTargetInputX = [&OutgoingEdges, &Knots, &ResolvePinX](UEdGraphNode& Knot, double& OutX)
	{
		const TArray<const FAdapterEdgeRecord*>* KnotEdges = OutgoingEdges.Find(&Knot);
		if (KnotEdges == nullptr) { return false; }
		bool bFound = false;
		for (const FAdapterEdgeRecord* Edge : *KnotEdges)
		{
			UEdGraphNode* Target = Edge != nullptr && Edge->InputPin != nullptr ? Edge->InputPin->GetOwningNodeUnchecked()
																				: nullptr;
			if (Target == nullptr || Knots.Contains(Target)) { continue; }
			double Candidate = 0.0;
			if (ResolvePinX(Edge->InputPin, Candidate))
			{
				OutX = bFound ? FMath::Min(OutX, Candidate) : Candidate;
				bFound = true;
			}
		}
		return bFound;
	};
	const auto FindSemanticTargetOutputX = [&OutgoingEdges, &Knots, &ResolveOutputColumnX](UEdGraphNode& Knot, double& OutX)
	{
		const TArray<const FAdapterEdgeRecord*>* KnotEdges = OutgoingEdges.Find(&Knot);
		if (KnotEdges == nullptr) { return false; }
		bool bFound = false;
		for (const FAdapterEdgeRecord* Edge : *KnotEdges)
		{
			UEdGraphNode* Target = Edge != nullptr && Edge->InputPin != nullptr ? Edge->InputPin->GetOwningNodeUnchecked()
																				: nullptr;
			if (Target == nullptr || Knots.Contains(Target)) { continue; }
			double Candidate = 0.0;
			if (ResolveOutputColumnX(*Target, Candidate))
			{
				OutX = bFound ? FMath::Max(OutX, Candidate) : Candidate;
				bFound = true;
			}
		}
		return bFound;
	};

	TArray<UEdGraphNode*> Starts;
	for (UEdGraphNode* Knot : Knots)
	{
		const TArray<UEdGraphNode*>* Predecessors = KnotPredecessors.Find(Knot);
		if (Predecessors == nullptr || Predecessors->IsEmpty()) { Starts.Add(Knot); }
	}
	Starts.Sort([&StableNodeLess](const UEdGraphNode& Left, const UEdGraphNode& Right)
				{ return StableNodeLess(Left, Right); });

	TSet<UEdGraphNode*> Visited;
	TMap<UEdGraphNode*, FVector2D> Result;
	for (UEdGraphNode* Start : Starts)
	{
		TArray<UEdGraphNode*> Chain;
		UEdGraphNode* Current = Start;
		while (Current != nullptr && !Visited.Contains(Current))
		{
			Visited.Add(Current);
			Chain.Add(Current);
			const TArray<UEdGraphNode*>* Successors = KnotSuccessors.Find(Current);
			if (Successors == nullptr || Successors->Num() != 1) { break; }
			UEdGraphNode* Next = (*Successors)[0];
			const TArray<UEdGraphNode*>* NextPredecessors = KnotPredecessors.Find(Next);
			if (NextPredecessors == nullptr || NextPredecessors->Num() != 1) { break; }
			Current = Next;
		}
		if (Chain.IsEmpty()) { continue; }

		bool bBranchingBus = false;
		for (int32 Index = 0; Index + 1 < Chain.Num(); ++Index)
		{
			double Unused = 0.0;
			bBranchingBus |= FindSemanticTargetInputX(*Chain[Index], Unused);
		}

		TMap<UEdGraphNode*, double> DesiredAnchors;
		TMap<UEdGraphNode*, EEdGraphPinDirection> DesiredPinDirections;
		if (bBranchingBus)
		{
			double FirstInputX = 0.0;
			if (FindSemanticTargetInputX(*Chain[0], FirstInputX))
			{
				DesiredAnchors.Add(Chain[0], FirstInputX);
				DesiredPinDirections.Add(Chain[0], EGPD_Output);
			}
			for (int32 Index = 1; Index < Chain.Num(); ++Index)
			{
				double PreviousOutputX = 0.0;
				if (FindSemanticTargetOutputX(*Chain[Index - 1], PreviousOutputX))
				{
					DesiredAnchors.Add(Chain[Index], PreviousOutputX);
					DesiredPinDirections.Add(Chain[Index], EGPD_Output);
				}
			}
			// In a branching bus, every knot after the first is the outgoing continuation of the
			// semantic node in the preceding column. That rule also applies to the terminal knot:
			// snapping it to its eventual consumer would erase the final producer-column alignment.
		}
		else
		{
			const TArray<const FAdapterEdgeRecord*>* FirstIncoming = IncomingEdges.Find(Chain[0]);
			if (FirstIncoming != nullptr && Chain.Num() > 1)
			{
				for (const FAdapterEdgeRecord* Edge : *FirstIncoming)
				{
					UEdGraphNode* Source = Edge != nullptr && Edge->OutputPin != nullptr
											 ? Edge->OutputPin->GetOwningNodeUnchecked()
											 : nullptr;
					if (Source == nullptr || Knots.Contains(Source)) { continue; }
					double OutputX = 0.0;
					if (ResolvePinX(Edge->OutputPin, OutputX))
					{
						DesiredAnchors.Add(Chain[0], OutputX);
						DesiredPinDirections.Add(Chain[0], EGPD_Input);
						break;
					}
				}
			}
			double LastInputX = 0.0;
			if (FindSemanticTargetInputX(*Chain.Last(), LastInputX))
			{
				DesiredAnchors.Add(Chain.Last(), LastInputX);
				DesiredPinDirections.Add(Chain.Last(), EGPD_Output);
			}
		}

		for (const TPair<UEdGraphNode*, double>& Alignment : DesiredAnchors)
		{
			const FVector2D* Position = Positions.Find(Alignment.Key);
			if (Position == nullptr) { continue; }
			double KnotPinOffsetX = RerouteKnotWidth * 0.5;
			const EEdGraphPinDirection DesiredDirection = DesiredPinDirections.FindChecked(Alignment.Key);
			for (const UEdGraphPin* Pin : Alignment.Key->Pins)
			{
				if (Pin == nullptr || Pin->Direction != DesiredDirection) { continue; }
				if (const FAdapterPinRecord* PinRecord = PinRecords.Find(Pin))
				{
					KnotPinOffsetX = PinRecord->Offset.X;
					break;
				}
			}
			const FVector2D AlignedPosition(
				static_cast<double>(FMath::RoundToInt(Alignment.Value - KnotPinOffsetX)), Position->Y
			);
			if (!Position->Equals(AlignedPosition, ReadabilityEpsilon)) { Result.Add(Alignment.Key, AlignedPosition); }
		}
	}
	return Result;
}

/**
 * Document puts each remaining authored reroute net (knots joined by knot-to-knot links: buses,
 * execution reroutes, fan-outs) on one lane: every knot centre on one grid row at least one cell
 * clear of every node the net spans, below its pins, or above when every reader is a Target pin,
 * never on a row an earlier lane uses over the same span. X stays as given (pin columns). Returns
 * the knots that moved, with their new top-left positions. `bIgnoreCurrent` always takes a lane, even
 * when the knots' current place is better, and returns every placed knot: a trial independent of
 * where the knots are now.
 */
[[nodiscard]]
TMap<UEdGraphNode*, FVector2D> PlaceAuthoredKnotNets(
	TConstArrayView<FAdapterEdgeRecord> Edges,
	const TMap<const UEdGraphPin*, FAdapterPinRecord>& PinRecords,
	const TMap<UEdGraphNode*, FVector2D>& Positions,
	const TMap<UEdGraphNode*, FBox2D>& Obstacles,
	const TSet<const UEdGraphNode*>& Excluded,
	TArray<FRerouteLane>& Lanes,
	const double Cell,
	const bool bIgnoreCurrent = false,
	const TConstArrayView<FKnotNetBand> Bands = {}
)
{
	TMap<UEdGraphNode*, UEdGraphNode*> Parent;
	const auto IsNetKnot = [&Positions, &Excluded](UEdGraphNode* Node)
	{ return Node != nullptr && Node->IsA<UK2Node_Knot>() && Positions.Contains(Node) && !Excluded.Contains(Node); };
	const auto Find = [&Parent](UEdGraphNode* Node)
	{
		while (Parent.FindChecked(Node) != Node)
		{
			Node = Parent.FindChecked(Node);
		}
		return Node;
	};
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
		{
			if (IsNetKnot(Node) && !Parent.Contains(Node)) { Parent.Add(Node, Node); }
		}
	}
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		if (!IsNetKnot(Source) || !IsNetKnot(Target)) { continue; }
		UEdGraphNode* A = Find(Source);
		UEdGraphNode* B = Find(Target);
		if (A == B) { continue; }
		if (A->GetName() < B->GetName()) { Parent[B] = A; }
		else
		{
			Parent[A] = B;
		}
	}
	struct FNet
	{
		TArray<UEdGraphNode*> Knots;
		double Left = TNumericLimits<double>::Max();
		double Right = TNumericLimits<double>::Lowest();
		double PinBottom = TNumericLimits<double>::Lowest();
		double PinTop = TNumericLimits<double>::Max();
		bool bAllTargetsSelf = true;
		bool bHasTarget = false;
		int32 TargetCount = 0;
		double TargetPinY = 0.0;
		double SourcePinX = TNumericLimits<double>::Lowest();
		TArray<const UEdGraphNode*> Ends;
	};
	TMap<UEdGraphNode*, FNet> Nets;
	for (const TPair<UEdGraphNode*, UEdGraphNode*>& Entry : Parent)
	{
		FNet& Net = Nets.FindOrAdd(Find(Entry.Key));
		Net.Knots.Add(Entry.Key);
		const FVector2D& Position = Positions.FindChecked(Entry.Key);
		Net.Left = FMath::Min(Net.Left, Position.X);
		Net.Right = FMath::Max(Net.Right, Position.X + RerouteKnotWidth);
	}
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		const bool bSourceKnot = Parent.Contains(Source);
		const bool bTargetKnot = Parent.Contains(Target);
		if (bSourceKnot == bTargetKnot) { continue; }
		UEdGraphPin* Pin = bSourceKnot ? Edge.InputPin : Edge.OutputPin;
		UEdGraphNode* Owner = Pin->GetOwningNodeUnchecked();
		const FVector2D* Position = Positions.Find(Owner);
		const FAdapterPinRecord* Record = PinRecords.Find(Pin);
		FNet& Net = Nets.FindChecked(Find(bSourceKnot ? Source : Target));
		if (bSourceKnot)
		{
			Net.bHasTarget = true;
			Net.bAllTargetsSelf &= Pin->PinName == UEdGraphSchema_K2::PN_Self;
		}
		if (Position == nullptr || Record == nullptr) { continue; }
		Net.Ends.AddUnique(Owner);
		const FVector2D Anchor = *Position + Record->Offset;
		if (bSourceKnot)
		{
			++Net.TargetCount;
			Net.TargetPinY = Anchor.Y;
		}
		else
		{
			Net.SourcePinX = FMath::Max(Net.SourcePinX, Anchor.X);
		}
		Net.Left = FMath::Min(Net.Left, Anchor.X);
		Net.Right = FMath::Max(Net.Right, Anchor.X);
		Net.PinBottom = FMath::Max(Net.PinBottom, Anchor.Y);
		Net.PinTop = FMath::Min(Net.PinTop, Anchor.Y);
	}
	TArray<UEdGraphNode*> Roots;
	Nets.GetKeys(Roots);
	Roots.Sort([](const UEdGraphNode& A, const UEdGraphNode& B) { return A.GetName() < B.GetName(); });

	TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> NetEdges;
	for (const FAdapterEdgeRecord& Edge : Edges)
	{
		UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		UEdGraphNode* Knot = Parent.Contains(Source) ? Source : (Parent.Contains(Target) ? Target : nullptr);
		if (Knot != nullptr) { NetEdges.FindOrAdd(Find(Knot)).Add(&Edge); }
	}
	// Knots inside a node, overlapping knots, and net wires under a node, for a placement of the
	// net's knots (current positions where the placement has none).
	using FPlacement = TMap<UEdGraphNode*, FVector2D>;
	const auto AtRow = [&Positions](const FNet& Net, const double CentreY)
	{
		FPlacement Placement;
		for (UEdGraphNode* Knot : Net.Knots)
		{
			Placement.Add(Knot, FVector2D(Positions.FindChecked(Knot).X, CentreY - RerouteKnotHeight * 0.5));
		}
		return Placement;
	};
	const auto CountDefects =
		[&](const FNet& Net, const TArray<const FAdapterEdgeRecord*>& NetWires, const FPlacement& Placement)
	{
		const auto TopLeft = [&](UEdGraphNode* Node)
		{
			const FVector2D* Placed = Placement.Find(Node);
			return Placed != nullptr ? *Placed : Positions.FindChecked(Node);
		};
		int32 Defects = 0;
		for (UEdGraphNode* Knot : Net.Knots)
		{
			const FVector2D KnotMin = TopLeft(Knot);
			const FBox2D KnotBox(KnotMin, KnotMin + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
			for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
			{
				Defects += Obstacle.Value.Intersect(KnotBox) ? 1 : 0;
			}
		}
		for (int32 First = 0; First < Net.Knots.Num(); ++First)
		{
			for (int32 Second = First + 1; Second < Net.Knots.Num(); ++Second)
			{
				const FVector2D A = TopLeft(Net.Knots[First]);
				const FVector2D B = TopLeft(Net.Knots[Second]);
				if (FMath::Abs(A.X - B.X) < RerouteKnotWidth && FMath::Abs(A.Y - B.Y) < RerouteKnotHeight)
				{
					++Defects;
				}
			}
		}
		for (const FAdapterEdgeRecord* Edge : NetWires)
		{
			UEdGraphNode* Source = Edge->OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* Target = Edge->InputPin->GetOwningNodeUnchecked();
			const FAdapterPinRecord* SourcePin = PinRecords.Find(Edge->OutputPin);
			const FAdapterPinRecord* TargetPin = PinRecords.Find(Edge->InputPin);
			if (SourcePin == nullptr || TargetPin == nullptr || !Positions.Contains(Source) || !Positions.Contains(Target))
			{
				continue;
			}
			const TArray<FVector2D> Rendered = FK2RerouteRouter::BuildRenderedPolyline(
				TArray<FVector2D>{ TopLeft(Source) + SourcePin->Offset, TopLeft(Target) + TargetPin->Offset }
			);
			for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
			{
				if (Obstacle.Key == Source || Obstacle.Key == Target) { continue; }
				for (int32 Point = 1; Point < Rendered.Num(); ++Point)
				{
					if (SegmentIntersectsBoxInterior(Rendered[Point - 1], Rendered[Point], Obstacle.Value))
					{
						++Defects;
						break;
					}
				}
			}
		}
		return Defects;
	};

	TMap<UEdGraphNode*, FVector2D> Moved;
	constexpr int32 MaximumLaneSteps = 256;
	constexpr int32 LanesTried = 4;
	const bool bTryOtherSide = CVarExperimentKnotNetOtherSide.GetValueOnGameThread() != 0;
	for (UEdGraphNode* Root : Roots)
	{
		const FNet& Net = Nets.FindChecked(Root);
		if (Net.PinBottom == TNumericLimits<double>::Lowest()) { continue; }
		const TArray<const FAdapterEdgeRecord*>& NetWires = NetEdges.FindChecked(Root);
		const bool bAbove = Net.bHasTarget && Net.bAllTargetsSelf;
		const double Step = bAbove ? -Cell : Cell;
		const double StartY = bAbove ? FMath::FloorToDouble(Net.PinTop / Cell) * Cell
									 : FMath::CeilToDouble(Net.PinBottom / Cell) * Cell;
		// Owner rule: a reroute sits in the comment box of its wire's ends. When every end is a member of one
		// comment, the knots stay in that comment's rows and out of the comments nested in it that hold none
		// of the ends.
		const FKnotNetBand* Band = FindKnotNetBand(Bands, Net.Ends);
		const TArray<FBox2D> ForeignBoxes = Band != nullptr ? ForeignCommentBoxes(Bands, Net.Ends, *Band)
															: TArray<FBox2D>();
		// A lane is taken when it is no worse than where the knots are; the first defect-free lane wins. With a
		// band the lane is chosen without the current spot, which is compared once at the end (stable on a
		// second format: the current spot is then the chosen lane).
		int32 BestDefects = bIgnoreCurrent || Band != nullptr ? TNumericLimits<int32>::Max()
															  : CountDefects(Net, NetWires, FPlacement()) + 1;
		TOptional<double> BestY;
		FPlacement Best;
		// One reader: a run straight into its pin beats a lane when it is defect-free (keeps an exec
		// spine straight). A knot that would sit on a node slides left until it clears it.
		if (Net.TargetCount == 1)
		{
			FPlacement Straight = AtRow(Net, Net.TargetPinY);
			constexpr double KnotGap = 16.0;
			for (TPair<UEdGraphNode*, FVector2D>& Knot : Straight)
			{
				for (int32 Pass = 0; Pass < 4; ++Pass)
				{
					const FBox2D KnotBox(Knot.Value, Knot.Value + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
					const TPair<UEdGraphNode*, FBox2D>* Hit = nullptr;
					for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
					{
						if (Obstacle.Value.Intersect(KnotBox)) { Hit = &Obstacle; }
					}
					if (Hit == nullptr) { break; }
					const double Left = Hit->Value.Min.X - RerouteKnotWidth - KnotGap;
					Knot.Value.X = Left >= Net.SourcePinX ? Left : Hit->Value.Max.X + KnotGap;
				}
			}
			const int32 Defects = CountDefects(Net, NetWires, Straight);
			if (Defects < BestDefects)
			{
				BestDefects = Defects;
				BestY = Net.TargetPinY;
				Best = MoveTemp(Straight);
			}
		}
		const auto TryLanes = [&](const double FirstY, const double LaneStepY)
		{
			int32 FreeLanes = 0;
			for (int32 LaneStep = 0; LaneStep < MaximumLaneSteps && FreeLanes < LanesTried && BestDefects > 0; ++LaneStep)
			{
				const double Y = FirstY + LaneStepY * LaneStep;
				bool bFree = true;
				for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : Obstacles)
				{
					const FBox2D& Box = Obstacle.Value;
					if (Box.Max.X < Net.Left || Box.Min.X > Net.Right) { continue; }
					if (Y < Box.Max.Y + Cell - ReadabilityEpsilon && Y > Box.Min.Y - Cell + ReadabilityEpsilon)
					{
						bFree = false;
						break;
					}
				}
				for (const FRerouteLane& Lane : Lanes)
				{
					bFree &= !(FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Net.Left && Lane.Left <= Net.Right);
				}
				if (!bFree) { continue; }
				++FreeLanes;
				FPlacement Lane = AtRow(Net, Y);
				const int32 Defects = CountDefects(Net, NetWires, Lane);
				if (Defects < BestDefects)
				{
					BestDefects = Defects;
					BestY = Y;
					Best = MoveTemp(Lane);
				}
			}
		};
		TryLanes(StartY, Step);
		// The lanes on the other side win only with fewer defects than every lane on the preferred side. Exec
		// nets keep their side: their lane is the spine's detour.
		const bool bExecNet = NetWires.ContainsByPredicate([](const FAdapterEdgeRecord* Edge)
														   { return IsExecutionPin(*Edge->OutputPin); });
		if (bTryOtherSide && !bExecNet && BestDefects > 0)
		{
			TryLanes(
				bAbove ? FMath::CeilToDouble(Net.PinBottom / Cell) * Cell : FMath::FloorToDouble(Net.PinTop / Cell) * Cell,
				-Step
			);
		}
		// A placement that leaves the band or lands in a foreign comment is replaced by the band row with the
		// fewest defects, then nearest the ends.
		if (Band != nullptr)
		{
			const auto InForeignBox = [&ForeignBoxes](const FPlacement& Placement)
			{
				for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
				{
					const FVector2D Centre = Knot.Value + FVector2D(RerouteKnotWidth * 0.5, RerouteKnotHeight * 0.5);
					if (ForeignBoxes.ContainsByPredicate([&Centre](const FBox2D& Box) { return Box.IsInside(Centre); }))
					{
						return true;
					}
				}
				return false;
			};
			const auto LeavesBand = [&](const FPlacement& Placement)
			{
				for (const TPair<UEdGraphNode*, FVector2D>& Knot : Placement)
				{
					const double CentreY = Knot.Value.Y + RerouteKnotHeight * 0.5;
					if (CentreY < Band->Top - ReadabilityEpsilon || CentreY > Band->Bottom + ReadabilityEpsilon)
					{
						return true;
					}
				}
				return InForeignBox(Placement);
			};
			if (!BestY.IsSet() || LeavesBand(Best))
			{
				const double Middle = 0.5 * (Net.PinTop + Net.PinBottom);
				TOptional<double> BandY;
				FPlacement BandBest;
				int32 BandDefects = TNumericLimits<int32>::Max();
				double BandDistance = TNumericLimits<double>::Max();
				for (double Y = FMath::CeilToDouble(Band->Top / Cell) * Cell; Y <= Band->Bottom + ReadabilityEpsilon;
					 Y += Cell)
				{
					bool bTaken = false;
					for (const FRerouteLane& Lane : Lanes)
					{
						bTaken |= FMath::IsNearlyEqual(Lane.Y, Y) && Lane.Right >= Net.Left && Lane.Left <= Net.Right;
					}
					if (bTaken) { continue; }
					FPlacement Row = AtRow(Net, Y);
					if (InForeignBox(Row)) { continue; }
					const int32 Defects = CountDefects(Net, NetWires, Row);
					const double Distance = FMath::Abs(Y - Middle);
					if (Defects < BandDefects || (Defects == BandDefects && Distance < BandDistance))
					{
						BandDefects = Defects;
						BandDistance = Distance;
						BandY = Y;
						BandBest = MoveTemp(Row);
					}
				}
				if (!BandY.IsSet())
				{
					BandY = Middle;
					BandBest = AtRow(Net, Middle);
				}
				BestY = BandY;
				Best = MoveTemp(BandBest);
			}
			// The knots stay where they are when that is inside the band and no worse.
			if (!bIgnoreCurrent)
			{
				FPlacement Current;
				for (UEdGraphNode* Knot : Net.Knots)
				{
					Current.Add(Knot, Positions.FindChecked(Knot));
				}
				if (!LeavesBand(Current) && CountDefects(Net, NetWires, Current) <= CountDefects(Net, NetWires, Best))
				{
					BestY.Reset();
				}
			}
		}
		if (!BestY.IsSet()) { continue; }
		Lanes.Add(FRerouteLane{ *BestY, Net.Left, Net.Right });
		for (const TPair<UEdGraphNode*, FVector2D>& Placed : Best)
		{
			if (bIgnoreCurrent || !Positions.FindChecked(Placed.Key).Equals(Placed.Value, ReadabilityEpsilon))
			{
				Moved.Add(Placed.Key, Placed.Value);
			}
		}
	}
	return Moved;
}

[[nodiscard]]
FConservativeFallbackResult BuildConservativeFallback(
	const FReadabilityEvaluationContext& ReadabilityContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	const TSet<const UEdGraphNode*>& LockedNodes,
	TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&, bool, bool)> FindGlobalRegression
)
{
	FConservativeFallbackResult Result;
	Result.Positions = ReadabilityContext.OriginalPositions;
	FCandidateReadabilityEvaluation Current = EvaluateReadabilityCandidate(ReadabilityContext, Result.Positions, false);
	Result.Readability = Current.Metrics;
	if (!Current.Regression.IsEmpty()) { return Result; }

	TMap<const UEdGraphNode*, FString> LastRejectedMoves;
	TMap<const UEdGraphNode*, FString> LastForwardExecutionShiftRejections;
	FString LastRejectedCoherentMove;
	int32 ImprovingRightSideRejectionDiagnosticCount = 0;
	const auto FindMetricGatedRegression = [&ReadabilityContext, &Result, &Current, &FindGlobalRegression](
											   const FCandidateReadabilityEvaluation& Trial,
											   const bool bAllowRerouteTradeoffs,
											   const bool bRequireReadabilityImprovement,
											   const bool bAllowBroadHorizontalSpacingExpansion
										   )
	{
		if (!Trial.Regression.IsEmpty()) { return Trial.Regression; }
		if (FString StepRegression =
				FindMonotonicStepRegression(Current.Metrics, Trial.Metrics, ReadabilityContext.LayoutCellSize);
			!StepRegression.IsEmpty())
		{
			return StepRegression;
		}
		if ((bRequireReadabilityImprovement || bAllowBroadHorizontalSpacingExpansion)
			&& !HasMaterialReadabilityImprovement(Current.Metrics, Trial.Metrics, ReadabilityContext.LayoutCellSize))
		{
			return bAllowBroadHorizontalSpacingExpansion
					 ? FString(TEXT("the broad horizontal spacing expansion would not itself materially improve readability"))
					 : FString(TEXT("it would not materially improve readability"));
		}
		return FindGlobalRegression(
			Result.Positions, bAllowRerouteTradeoffs, Result.bUsedBroadHorizontalSpacingExpansion || bAllowBroadHorizontalSpacingExpansion
		);
	};
	const auto IsOneCellForwardHorizontalExpansion =
		[&ReadabilityContext, &Result](const TMap<UEdGraphNode*, FVector2D>& PreviousPositions)
	{
		if (PreviousPositions.Num() <= 1) { return false; }
		TOptional<double> AgreedHorizontalDelta;
		for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
		{
			const FVector2D Delta = Result.Positions.FindChecked(Previous.Key) - Previous.Value;
			if (Delta.X <= ReadabilityEpsilon || Delta.X > ReadabilityContext.LayoutCellSize + ReadabilityEpsilon
				|| FMath::Abs(Delta.Y) > ReadabilityEpsilon
				|| (AgreedHorizontalDelta.IsSet()
					&& !FMath::IsNearlyEqual(AgreedHorizontalDelta.GetValue(), Delta.X, ReadabilityEpsilon)))
			{
				return false;
			}
			AgreedHorizontalDelta = Delta.X;
		}
		return true;
	};
	const auto TryPositionWithPolicy =
		[&ReadabilityContext, &Result, &Current, &LastRejectedMoves, &LockedNodes, &FindMetricGatedRegression](
			UEdGraphNode& Node, const FVector2D Position, const bool bAllowRerouteTradeoffs
		)
	{
		if (LockedNodes.Contains(&Node)) { return false; }
		FVector2D* Existing = Result.Positions.Find(&Node);
		if (Existing == nullptr || Existing->Equals(Position, ReadabilityEpsilon)) { return false; }
		const FVector2D Previous = *Existing;
		*Existing = Position;
		FCandidateReadabilityEvaluation Trial =
			EvaluateReadabilityCandidate(ReadabilityContext, Result.Positions, false, bAllowRerouteTradeoffs);
		++Result.EvaluatedStepCount;
		const FString Regression = FindMetricGatedRegression(Trial, bAllowRerouteTradeoffs, false, false);
		if (!Regression.IsEmpty())
		{
			++Result.RejectedStepCount;
			LastRejectedMoves.Add(
				&Node,
				FString::Printf(
					TEXT("moving '%s' to (%.0f, %.0f) was skipped because %s"), *Node.GetName(), Position.X, Position.Y, *Regression
				)
			);
			*Existing = Previous;
			return false;
		}
		++Result.AcceptedStepCount;
		LastRejectedMoves.Remove(&Node);
		Current = MoveTemp(Trial);
		Result.Readability = Current.Metrics;
		return true;
	};
	const auto TryPosition = [&TryPositionWithPolicy](UEdGraphNode& Node, const FVector2D Position)
	{ return TryPositionWithPolicy(Node, Position, false); };
	const auto TryReroutePosition = [&TryPositionWithPolicy](UEdGraphNode& Node, const FVector2D Position)
	{ return TryPositionWithPolicy(Node, Position, true); };
	const auto TryPositionsWithPolicy = [&ReadabilityContext,
										 &Result,
										 &Current,
										 &LastRejectedMoves,
										 &LastRejectedCoherentMove,
										 &LockedNodes,
										 &FindMetricGatedRegression,
										 &IsOneCellForwardHorizontalExpansion](
											TConstArrayView<UEdGraphNode*> Nodes,
											const TMap<UEdGraphNode*, FVector2D>& Positions,
											const bool bAllowRerouteTradeoffs,
											const bool bRequireReadabilityImprovement
										)
	{
		TMap<UEdGraphNode*, FVector2D> PreviousPositions;
		for (UEdGraphNode* Node : Nodes)
		{
			if (LockedNodes.Contains(Node)) { continue; }
			const FVector2D* DesiredPosition = Positions.Find(Node);
			FVector2D* ExistingPosition = Result.Positions.Find(Node);
			if (Node == nullptr || DesiredPosition == nullptr || ExistingPosition == nullptr
				|| ExistingPosition->Equals(*DesiredPosition, ReadabilityEpsilon))
			{
				continue;
			}
			PreviousPositions.Add(Node, *ExistingPosition);
			*ExistingPosition = *DesiredPosition;
		}
		if (PreviousPositions.IsEmpty()) { return false; }

		const bool bOneCellForwardHorizontalExpansion = IsOneCellForwardHorizontalExpansion(PreviousPositions);
		FCandidateReadabilityEvaluation Trial = EvaluateReadabilityCandidate(
			ReadabilityContext, Result.Positions, false, bAllowRerouteTradeoffs, bOneCellForwardHorizontalExpansion
		);
		++Result.EvaluatedStepCount;
		const FString Regression = FindMetricGatedRegression(
			Trial, bAllowRerouteTradeoffs, bRequireReadabilityImprovement, bOneCellForwardHorizontalExpansion
		);
		if (!Regression.IsEmpty())
		{
			++Result.RejectedStepCount;
			LastRejectedCoherentMove = FString::Printf(
				TEXT("a coherent %d-node refinement was skipped because %s"), PreviousPositions.Num(), *Regression
			);
			for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
			{
				Result.Positions.FindChecked(Previous.Key) = Previous.Value;
				LastRejectedMoves.Add(
					Previous.Key,
					FString::Printf(TEXT("moving its preferred layout group was skipped because %s"), *Regression)
				);
			}
			return false;
		}

		++Result.AcceptedStepCount;
		Result.bUsedBroadHorizontalSpacingExpansion |= bOneCellForwardHorizontalExpansion;
		if (bOneCellForwardHorizontalExpansion)
		{
			const TPair<UEdGraphNode*, FVector2D>& FirstMovedNode = *PreviousPositions.CreateConstIterator();
			const double HorizontalDelta = Result.Positions.FindChecked(FirstMovedNode.Key).X - FirstMovedNode.Value.X;
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT(
						"Accepted a %d-node broad horizontal spacing refinement by %.0f units: horizontal-gaps=%d->%d, "
						"execution-gaps=%d->%d, wire-under-node=%d->%d."
					),
					PreviousPositions.Num(),
					HorizontalDelta,
					Current.Metrics.InsufficientHorizontalNodeGaps.Num(),
					Trial.Metrics.InsufficientHorizontalNodeGaps.Num(),
					Current.Metrics.InsufficientPreferredExecutionGaps.Num(),
					Trial.Metrics.InsufficientPreferredExecutionGaps.Num(),
					Current.Metrics.WiresThroughNodes.Num(),
					Trial.Metrics.WiresThroughNodes.Num()
				)
			);
		}
		LastRejectedCoherentMove.Reset();
		for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
		{
			LastRejectedMoves.Remove(Previous.Key);
		}
		Current = MoveTemp(Trial);
		Result.Readability = Current.Metrics;
		return true;
	};
	const auto TryPositions =
		[&TryPositionsWithPolicy](TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions)
	{ return TryPositionsWithPolicy(Nodes, Positions, false, false); };
	const auto TryImprovingPositions =
		[&TryPositionsWithPolicy](TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions)
	{ return TryPositionsWithPolicy(Nodes, Positions, false, true); };
	const auto TryReroutePositions =
		[&TryPositionsWithPolicy](TConstArrayView<UEdGraphNode*> Nodes, const TMap<UEdGraphNode*, FVector2D>& Positions)
	{ return TryPositionsWithPolicy(Nodes, Positions, true, false); };

	TMap<const UEdGraphNode*, const FAdapterNodeRecord*> NodesByObject;
	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		NodesByObject.Add(Node.Node, &Node);
	}
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionConnectedNodes;
	TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> ExecutionSuccessors;
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (Source == nullptr || Target == nullptr || !NodesByObject.Contains(Source) || !NodesByObject.Contains(Target))
		{
			continue;
		}
		ConnectedNodes.FindOrAdd(Source).AddUnique(Target);
		ConnectedNodes.FindOrAdd(Target).AddUnique(Source);
		if (Edge.bExecution)
		{
			ExecutionConnectedNodes.FindOrAdd(Source).AddUnique(Target);
			ExecutionConnectedNodes.FindOrAdd(Target).AddUnique(Source);
			ExecutionSuccessors.FindOrAdd(Source).AddUnique(Target);
		}
	}
	const auto TryForwardExecutionShift =
		[&ReadabilityContext,
		 &Result,
		 &ExecutionSuccessors,
		 &ConnectedNodes,
		 &LayoutEdges,
		 &NodesByObject,
		 &LastForwardExecutionShiftRejections,
		 &LastRejectedMoves,
		 &LockedNodes,
		 &TryPositionsWithPolicy](const UEdGraphNode& Source, UEdGraphNode& Target, const double RequiredTargetX)
	{
		if (LockedNodes.Contains(&Target)) { return false; }
		const FVector2D* TargetPosition = Result.Positions.Find(&Target);
		if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return false; }

		TArray<const UEdGraphNode*> Pending{ &Target };
		TSet<const UEdGraphNode*> Visited;
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* Node = Pending[PendingIndex];
			if (Node == nullptr || Visited.Contains(Node)) { continue; }
			if (Node == &Source)
			{
				// Do not translate an execution cycle through its own source; the individual and
				// right-side fallbacks below can still admit a smaller safe correction.
				return false;
			}
			Visited.Add(Node);
			if (const TArray<const UEdGraphNode*>* Successors = ExecutionSuccessors.Find(Node))
			{
				Pending.Append(*Successors);
			}
		}
		if (Visited.IsEmpty()) { return false; }

		// Solve every downstream preferred-execution gutter in the same atomic candidate. A
		// uniform suffix translation only fixes the first short gap; each later formatter click
		// would otherwise advance the next suffix by one more cell.
		TMap<UEdGraphNode*, FVector2D> ShiftedPositions;
		for (const UEdGraphNode* Node : Visited)
		{
			if (LockedNodes.Contains(Node)) { continue; }
			if (const FVector2D* Position = Result.Positions.Find(Node))
			{
				ShiftedPositions.Add(const_cast<UEdGraphNode*>(Node), *Position);
			}
		}
		FVector2D* ShiftedTargetPosition = ShiftedPositions.Find(&Target);
		if (ShiftedTargetPosition == nullptr) { return false; }
		ShiftedTargetPosition->X = RequiredTargetX;

		const auto ResolveCandidatePosition = [&Result, &ShiftedPositions](const UEdGraphNode* Node) -> const FVector2D*
		{
			if (const FVector2D* ShiftedPosition = ShiftedPositions.Find(Node)) { return ShiftedPosition; }
			return Result.Positions.Find(Node);
		};
		const int32 MaximumPropagationPasses = FMath::Max(1, Visited.Num() * 2);
		for (int32 Pass = 0; Pass < MaximumPropagationPasses; ++Pass)
		{
			bool bChangedInPass = false;
			for (const FAdapterEdgeRecord& Edge : LayoutEdges)
			{
				if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
				{
					continue;
				}
				const UEdGraphNode* EdgeSource = Edge.OutputPin->GetOwningNodeUnchecked();
				UEdGraphNode* EdgeTarget = Edge.InputPin->GetOwningNodeUnchecked();
				if (EdgeSource == nullptr || EdgeTarget == nullptr || EdgeSource->IsA<UK2Node_Knot>()
					|| EdgeTarget->IsA<UK2Node_Knot>() || !Visited.Contains(EdgeTarget))
				{
					continue;
				}
				const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(EdgeSource);
				const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(EdgeTarget);
				const FVector2D* OriginalSourcePosition = ReadabilityContext.OriginalPositions.Find(EdgeSource);
				const FVector2D* OriginalTargetPosition = ReadabilityContext.OriginalPositions.Find(EdgeTarget);
				const FVector2D* SourcePosition = ResolveCandidatePosition(EdgeSource);
				FVector2D* CandidateTargetPosition = ShiftedPositions.Find(EdgeTarget);
				if (SourceRecord == nullptr || TargetRecord == nullptr || OriginalSourcePosition == nullptr
					|| OriginalTargetPosition == nullptr || SourcePosition == nullptr
					|| CandidateTargetPosition == nullptr || OriginalTargetPosition->X <= OriginalSourcePosition->X)
				{
					continue;
				}

				double SourceColumnRight = SourcePosition->X + (*SourceRecord)->Size.X;
				for (const FAdapterNodeRecord& ColumnNode : ReadabilityContext.AuthoredNodes)
				{
					const FVector2D* ColumnPosition = ResolveCandidatePosition(ColumnNode.Node);
					if (ColumnPosition != nullptr
						&& FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition->X, ReadabilityEpsilon))
					{
						SourceColumnRight = FMath::Max(SourceColumnRight, ColumnPosition->X + ColumnNode.Size.X);
					}
				}

				const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
				const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
				double UnsnappedTargetX = SourceColumnRight + ReadabilityContext.LayoutCellSize;
				if (OutputPin != nullptr && InputPin != nullptr)
				{
					UnsnappedTargetX = FMath::Max(
						UnsnappedTargetX,
						SourcePosition->X + OutputPin->Offset.X + ReadabilityContext.LayoutCellSize - InputPin->Offset.X
					);
				}
				const double PropagatedTargetX = FMath::CeilToDouble(UnsnappedTargetX / ReadabilityContext.LayoutCellSize)
											   * ReadabilityContext.LayoutCellSize;
				if (CandidateTargetPosition->X + ReadabilityEpsilon < PropagatedTargetX)
				{
					CandidateTargetPosition->X = PropagatedTargetX;
					bChangedInPass = true;
				}
			}
			if (!bChangedInPass) { break; }
		}

		// Carry a pure provider tree only when every one of its consumers already belongs to this
		// suffix and those consumers agree on one translation. This keeps local getter/operator
		// wiring attached without dragging shared state or a neighbouring execution paragraph.
		TMap<const UEdGraphNode*, double> TranslationByIncludedNode;
		for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : ShiftedPositions)
		{
			if (const FVector2D* CurrentPosition = Result.Positions.Find(ShiftedPosition.Key))
			{
				TranslationByIncludedNode.Add(ShiftedPosition.Key, ShiftedPosition.Value.X - CurrentPosition->X);
			}
		}
		for (int32 Pass = 0; Pass < ReadabilityContext.AuthoredNodes.Num(); ++Pass)
		{
			bool bAttachedInPass = false;
			for (const FAdapterNodeRecord& NodeRecord : ReadabilityContext.AuthoredNodes)
			{
				UEdGraphNode* Node = NodeRecord.Node;
				if (Node == nullptr || Node->IsA<UK2Node_Knot>() || TranslationByIncludedNode.Contains(Node))
				{
					continue;
				}

				bool bHasExecutionPin = false;
				for (const UEdGraphPin* Pin : Node->Pins)
				{
					bHasExecutionPin |= Pin != nullptr && IsExecutionPin(*Pin);
				}
				if (bHasExecutionPin) { continue; }

				bool bHasConsumer = false;
				bool bSharedOrConflicting = false;
				TOptional<double> AgreedTranslation;
				for (const FAdapterEdgeRecord& Edge : LayoutEdges)
				{
					const UEdGraphNode* Provider = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked()
																			 : nullptr;
					if (Edge.bExecution || Provider != Node || Edge.InputPin == nullptr) { continue; }
					bHasConsumer = true;
					const UEdGraphNode* Consumer = Edge.InputPin->GetOwningNodeUnchecked();
					const double* ConsumerTranslation = TranslationByIncludedNode.Find(Consumer);
					if (ConsumerTranslation == nullptr)
					{
						bSharedOrConflicting = true;
						break;
					}
					if (!AgreedTranslation.IsSet()) { AgreedTranslation = *ConsumerTranslation; }
					else if (!FMath::IsNearlyEqual(AgreedTranslation.GetValue(), *ConsumerTranslation, ReadabilityEpsilon))
					{
						bSharedOrConflicting = true;
						break;
					}
				}
				if (!bHasConsumer || bSharedOrConflicting || !AgreedTranslation.IsSet()
					|| FMath::IsNearlyZero(AgreedTranslation.GetValue(), ReadabilityEpsilon))
				{
					continue;
				}
				const FVector2D* CurrentPosition = Result.Positions.Find(Node);
				if (CurrentPosition == nullptr) { continue; }
				FVector2D ProviderPosition = *CurrentPosition;
				ProviderPosition.X =
					FMath::GridSnap(ProviderPosition.X + AgreedTranslation.GetValue(), ReadabilityContext.LayoutCellSize);
				const double SnappedTranslation = ProviderPosition.X - CurrentPosition->X;
				if (FMath::IsNearlyZero(SnappedTranslation, ReadabilityEpsilon)) { continue; }
				ShiftedPositions.Add(Node, ProviderPosition);
				// Propagate the provider's actual snapped displacement, rather than the consumer's
				// displacement. An upstream provider chain then converges on visible major-grid
				// columns as one atomic candidate without independently snapping into itself.
				TranslationByIncludedNode.Add(Node, SnappedTranslation);
				bAttachedInPass = true;
			}
			if (!bAttachedInPass) { break; }
		}

		// Let affected authored reroute chains follow their semantic terminals inside the same
		// candidate. Unrelated reroutes remain exactly where the author placed them.
		TMap<UEdGraphNode*, FVector2D> CandidatePositions = Result.Positions;
		for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : ShiftedPositions)
		{
			CandidatePositions.FindOrAdd(ShiftedPosition.Key) = ShiftedPosition.Value;
		}
		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments = BuildAuthoredRerouteColumnAlignments(
			ReadabilityContext.AuthoredNodes, LayoutEdges, ReadabilityContext.PinRecords, CandidatePositions
		);
		TSet<const UEdGraphNode*> AffectedKnots;
		Pending.Reset();
		for (const TPair<UEdGraphNode*, FVector2D>& ShiftedPosition : ShiftedPositions)
		{
			Pending.Add(ShiftedPosition.Key);
		}
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* Node = Pending[PendingIndex];
			if (const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Node))
			{
				for (const UEdGraphNode* Neighbour : *Neighbours)
				{
					if (Neighbour != nullptr && Neighbour->IsA<UK2Node_Knot>() && !AffectedKnots.Contains(Neighbour))
					{
						AffectedKnots.Add(Neighbour);
						Pending.Add(Neighbour);
					}
				}
			}
		}
		for (const UEdGraphNode* Knot : AffectedKnots)
		{
			if (const FVector2D* Alignment = RerouteAlignments.Find(Knot))
			{
				ShiftedPositions.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *Alignment;
			}
		}

		TArray<UEdGraphNode*> ShiftedNodes;
		ShiftedPositions.GetKeys(ShiftedNodes);
		ShiftedNodes.Sort(
			[&NodesByObject](const UEdGraphNode& Left, const UEdGraphNode& Right)
			{
				const FAdapterNodeRecord* const* LeftRecord = NodesByObject.Find(&Left);
				const FAdapterNodeRecord* const* RightRecord = NodesByObject.Find(&Right);
				return LeftRecord != nullptr && RightRecord != nullptr ? (*LeftRecord)->Key < (*RightRecord)->Key
																	   : Left.GetName() < Right.GetName();
			}
		);
		// Execution gutters are the primary visual spine. Admit this complete, converged suffix
		// only when it trades at most one additional data wire-under-node defect; because every
		// downstream gutter, owned provider, and affected reroute is included atomically, that
		// bounded allowance cannot accumulate through partial suffix shifts or repeat clicks.
		if (TryPositionsWithPolicy(ShiftedNodes, ShiftedPositions, true, false))
		{
			LastForwardExecutionShiftRejections.Remove(&Target);
			return true;
		}
		const FString AllReroutesRejection = LastRejectedMoves.FindRef(&Target);

		// A data-reroute adjustment may be the only unsafe part of an otherwise complete semantic
		// fixed point. Keep execution knots attached to their shifted branch/merge pins, but retry
		// with data knots authored; the bounded reconciliation phase below will independently admit
		// every safe data-reroute endpoint.
		for (const UEdGraphNode* Knot : AffectedKnots)
		{
			const UK2Node_Knot* TypedKnot = Cast<UK2Node_Knot>(Knot);
			if (TypedKnot != nullptr && TypedKnot->GetInputPin() != nullptr && IsExecutionPin(*TypedKnot->GetInputPin()))
			{
				continue;
			}
			if (const FVector2D* CurrentPosition = Result.Positions.Find(Knot))
			{
				ShiftedPositions.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *CurrentPosition;
			}
		}
		if (TryPositionsWithPolicy(ShiftedNodes, ShiftedPositions, false, false))
		{
			LastForwardExecutionShiftRejections.Remove(&Target);
			return true;
		}
		const FString ExecutionReroutesRejection = LastRejectedMoves.FindRef(&Target);

		// If even an execution-knot alignment is unsafe, leave every reroute authored and retain
		// the semantic move only when it independently clears all strict readability gates.
		for (const UEdGraphNode* Knot : AffectedKnots)
		{
			if (const FVector2D* CurrentPosition = Result.Positions.Find(Knot))
			{
				ShiftedPositions.FindOrAdd(const_cast<UEdGraphNode*>(Knot)) = *CurrentPosition;
			}
		}
		if (TryPositionsWithPolicy(ShiftedNodes, ShiftedPositions, false, false))
		{
			LastForwardExecutionShiftRejections.Remove(&Target);
			return true;
		}
		const FString SemanticOnlyRejection = LastRejectedMoves.FindRef(&Target);
		LastForwardExecutionShiftRejections.Add(
			&Target,
			SemanticOnlyRejection.IsEmpty()
				? TEXT("solving the complete downstream execution suffix was not readability-safe")
				: FString::Printf(
					  TEXT(
						  "solving the complete downstream execution suffix was rejected with all reroutes (%s), "
						  "execution reroutes only (%s), and authored reroutes (%s)"
					  ),
					  AllReroutesRejection.IsEmpty() ? TEXT("unknown") : *AllReroutesRejection,
					  ExecutionReroutesRejection.IsEmpty() ? TEXT("unknown") : *ExecutionReroutesRejection,
					  *SemanticOnlyRejection
				  )
		);
		return false;
	};
	const auto TryRightSideColumnShift = [&ReadabilityContext,
										  &Result,
										  &Current,
										  &LastRejectedMoves,
										  &LastRejectedCoherentMove,
										  &ConnectedNodes,
										  &LockedNodes,
										  &FindMetricGatedRegression,
										  &IsOneCellForwardHorizontalExpansion,
										  &ImprovingRightSideRejectionDiagnosticCount](
											 UEdGraphNode& Target, const UEdGraphNode& Anchor, const double RequiredTargetX
										 )
	{
		if (LockedNodes.Contains(&Target)) { return false; }
		const FVector2D* TargetPosition = Result.Positions.Find(&Target);
		if (TargetPosition == nullptr || TargetPosition->X + ReadabilityEpsilon >= RequiredTargetX) { return false; }
		const double ThresholdColumnX = FMath::GridSnap(TargetPosition->X, ReadabilityContext.LayoutCellSize);
		TSet<const UEdGraphNode*> Component;
		TArray<const UEdGraphNode*> Pending{ &Target };
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* Node = Pending[PendingIndex];
			if (Node == nullptr || Component.Contains(Node)) { continue; }
			Component.Add(Node);
			if (const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Node))
			{
				Pending.Append(*Neighbours);
			}
		}
		// A shift that carries the node the gap is measured from cannot open the gap. Accepting it
		// anyway changes no metric, so the passes below would repeat it without end.
		if (const FVector2D* AnchorPosition = Result.Positions.Find(&Anchor);
			AnchorPosition != nullptr && Component.Contains(&Anchor) && !LockedNodes.Contains(&Anchor)
			&& (Anchor.IsA<UK2Node_Knot>() ? AnchorPosition->X
										   : FMath::GridSnap(AnchorPosition->X, ReadabilityContext.LayoutCellSize))
					   + ReadabilityEpsilon
				   >= ThresholdColumnX)
		{
			return false;
		}

		const double ColumnDeltaX = RequiredTargetX - ThresholdColumnX;
		TMap<UEdGraphNode*, FVector2D> PreviousPositions;
		for (const UEdGraphNode* ComponentNode : Component)
		{
			if (LockedNodes.Contains(ComponentNode)) { continue; }
			UEdGraphNode* Node = const_cast<UEdGraphNode*>(ComponentNode);
			FVector2D* Position = Result.Positions.Find(Node);
			if (Position == nullptr) { continue; }
			const double NodeColumnX = Node->IsA<UK2Node_Knot>()
										 ? Position->X
										 : FMath::GridSnap(Position->X, ReadabilityContext.LayoutCellSize);
			if (NodeColumnX + ReadabilityEpsilon < ThresholdColumnX) { continue; }
			PreviousPositions.Add(Node, *Position);
			Position->X = Node->IsA<UK2Node_Knot>() ? Position->X + ColumnDeltaX : NodeColumnX + ColumnDeltaX;
		}
		if (PreviousPositions.IsEmpty()) { return false; }

		const bool bOneCellForwardHorizontalExpansion = IsOneCellForwardHorizontalExpansion(PreviousPositions);
		FCandidateReadabilityEvaluation Trial = EvaluateReadabilityCandidate(
			ReadabilityContext, Result.Positions, false, false, bOneCellForwardHorizontalExpansion
		);
		++Result.EvaluatedStepCount;
		const FString Regression = FindMetricGatedRegression(Trial, false, false, bOneCellForwardHorizontalExpansion);
		if (!Regression.IsEmpty())
		{
			++Result.RejectedStepCount;
			if (ImprovingRightSideRejectionDiagnosticCount < 4
				&& Trial.Metrics.InsufficientHorizontalNodeGaps.Num()
					   < Current.Metrics.InsufficientHorizontalNodeGaps.Num())
			{
				++ImprovingRightSideRejectionDiagnosticCount;
				Result.Diagnostics.Add(
					FString::Printf(
						TEXT(
							"Rejected an improving %d-node right-side spacing shift for '%s' "
							"(horizontal-gaps=%d->%d, broad=%s) because %s."
						),
						PreviousPositions.Num(),
						*Target.GetName(),
						Current.Metrics.InsufficientHorizontalNodeGaps.Num(),
						Trial.Metrics.InsufficientHorizontalNodeGaps.Num(),
						bOneCellForwardHorizontalExpansion ? TEXT("yes") : TEXT("no"),
						*Regression
					)
				);
			}
			LastRejectedCoherentMove = FString::Printf(
				TEXT("a coherent %d-node right-side shift was skipped because %s"), PreviousPositions.Num(), *Regression
			);
			for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
			{
				Result.Positions.FindChecked(Previous.Key) = Previous.Value;
				LastRejectedMoves.Add(
					Previous.Key,
					FString::Printf(TEXT("shifting its right-side column group was skipped because %s"), *Regression)
				);
			}
			return false;
		}
		++Result.AcceptedStepCount;
		Result.bUsedBroadHorizontalSpacingExpansion |= bOneCellForwardHorizontalExpansion;
		if (bOneCellForwardHorizontalExpansion)
		{
			const TPair<UEdGraphNode*, FVector2D>& FirstMovedNode = *PreviousPositions.CreateConstIterator();
			const double HorizontalDelta = Result.Positions.FindChecked(FirstMovedNode.Key).X - FirstMovedNode.Value.X;
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT(
						"Accepted a %d-node broad right-side spacing shift by %.0f units: horizontal-gaps=%d->%d, "
						"execution-gaps=%d->%d, wire-under-node=%d->%d."
					),
					PreviousPositions.Num(),
					HorizontalDelta,
					Current.Metrics.InsufficientHorizontalNodeGaps.Num(),
					Trial.Metrics.InsufficientHorizontalNodeGaps.Num(),
					Current.Metrics.InsufficientPreferredExecutionGaps.Num(),
					Trial.Metrics.InsufficientPreferredExecutionGaps.Num(),
					Current.Metrics.WiresThroughNodes.Num(),
					Trial.Metrics.WiresThroughNodes.Num()
				)
			);
		}
		LastRejectedCoherentMove.Reset();
		for (const TPair<UEdGraphNode*, FVector2D>& Previous : PreviousPositions)
		{
			LastRejectedMoves.Remove(Previous.Key);
		}
		Current = MoveTemp(Trial);
		Result.Readability = Current.Metrics;
		return true;
	};

	// A move accepted later in a pass can make a previously unsafe grid snap viable. Iterate the
	// grid and preferred-execution constraints together so a single format command reaches the same
	// fixed point that previously required multiple clicks. Once a node has reached the major grid,
	// do not pull it back toward its authored column after execution spacing advances it farther right.
	TSet<const UEdGraphNode*> GridAlignedNodes;
	const int32 MaximumFallbackPasses = FMath::Max(1, ReadabilityContext.AuthoredNodes.Num() * 2);
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		bool bMovedInPass = false;
		for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
		{
			if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || GridAlignedNodes.Contains(Node.Node))
			{
				continue;
			}
			const FVector2D GridPosition(
				FMath::GridSnap(Node.OriginalPosition.X, ReadabilityContext.LayoutCellSize), Node.OriginalPosition.Y
			);
			const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
			if (CurrentPosition != nullptr && CurrentPosition->Equals(GridPosition, ReadabilityEpsilon))
			{
				GridAlignedNodes.Add(Node.Node);
				continue;
			}
			if (TryPosition(*Node.Node, GridPosition))
			{
				GridAlignedNodes.Add(Node.Node);
				bMovedInPass = true;
			}
		}

		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
			{
				continue;
			}
			UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
			if (Source == nullptr || Target == nullptr || Source->IsA<UK2Node_Knot>() || Target->IsA<UK2Node_Knot>())
			{
				continue;
			}
			const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
			const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
			const FVector2D* SourcePosition = Result.Positions.Find(Source);
			const FVector2D* TargetPosition = Result.Positions.Find(Target);
			if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
				|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
			{
				continue;
			}
			double SourceColumnRight = SourcePosition->X + (*SourceRecord)->Size.X;
			for (const FAdapterNodeRecord& ColumnNode : ReadabilityContext.AuthoredNodes)
			{
				const FVector2D* ColumnPosition = Result.Positions.Find(ColumnNode.Node);
				if (ColumnPosition != nullptr
					&& FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition->X, ReadabilityEpsilon))
				{
					SourceColumnRight = FMath::Max(SourceColumnRight, ColumnPosition->X + ColumnNode.Size.X);
				}
			}
			const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
			const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
			double UnsnappedTargetX = SourceColumnRight + ReadabilityContext.LayoutCellSize;
			if (OutputPin != nullptr && InputPin != nullptr)
			{
				// The visible gutter is measured between execution pins, not only between the
				// cached node bounds. Some Slate node styles place their output pin slightly past
				// the measured body, so the body-only rule could still leave a 96-unit wire.
				UnsnappedTargetX = FMath::Max(
					UnsnappedTargetX,
					SourcePosition->X + OutputPin->Offset.X + ReadabilityContext.LayoutCellSize - InputPin->Offset.X
				);
			}
			const double RequiredTargetX = FMath::CeilToDouble(UnsnappedTargetX / ReadabilityContext.LayoutCellSize)
										 * ReadabilityContext.LayoutCellSize;
			const double FinalTargetX = FMath::Max(TargetPosition->X, RequiredTargetX);
			bool bMovedTarget = false;
			if (OutputPin != nullptr && InputPin != nullptr)
			{
				const double StraightExecutionY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
				bMovedTarget = TryPosition(*Target, FVector2D(FinalTargetX, StraightExecutionY));
			}
			if (!bMovedTarget && TargetPosition->X + ReadabilityEpsilon < RequiredTargetX)
			{
				bMovedTarget = TryPosition(*Target, FVector2D(RequiredTargetX, TargetPosition->Y))
							|| TryForwardExecutionShift(*Source, *Target, RequiredTargetX)
							|| TryRightSideColumnShift(*Target, *Source, RequiredTargetX);
			}
			if (bMovedTarget)
			{
				for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
				{
					const FVector2D* Position = Result.Positions.Find(Node.Node);
					if (Node.Node != nullptr && !Node.Node->IsA<UK2Node_Knot>() && Position != nullptr
						&& FMath::IsNearlyZero(FMath::Fmod(Position->X, ReadabilityContext.LayoutCellSize), ReadabilityEpsilon))
					{
						GridAlignedNodes.Add(Node.Node);
					}
				}
				bMovedInPass = true;
			}
		}
		if (!bMovedInPass) { break; }
	}

	// Never let a later semantic-group admission undo a gutter already established by the
	// execution-first fallback. Anchor execution roots at their current authored row, then
	// propagate exact pin alignment through each preferred execution chain. This makes the target
	// independent of which neighbouring paragraph happened to become safe first.
	TMap<UEdGraphNode*, FVector2D> MonotonicPreferredPositions = PreferredPositions;
	const auto HasFullPreferredExecutionGutter = [&ReadabilityContext, &Result, &LayoutEdges, &NodesByObject](
													 const UEdGraphNode& Target, const FVector2D& TargetPosition
												 )
	{
		bool bHasPreferredIncomingEdge = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr
				|| Edge.InputPin->GetOwningNodeUnchecked() != &Target)
			{
				continue;
			}

			const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
			const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
			const FVector2D* SourcePosition = Result.Positions.Find(Source);
			if (Source == nullptr || Source->IsA<UK2Node_Knot>() || SourceRecord == nullptr || SourcePosition == nullptr)
			{
				continue;
			}
			bHasPreferredIncomingEdge = true;

			double SourceColumnRight = SourcePosition->X + (*SourceRecord)->Size.X;
			for (const FAdapterNodeRecord& ColumnNode : ReadabilityContext.AuthoredNodes)
			{
				const FVector2D* ColumnPosition = Result.Positions.Find(ColumnNode.Node);
				if (ColumnPosition != nullptr
					&& FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition->X, ReadabilityEpsilon))
				{
					SourceColumnRight = FMath::Max(SourceColumnRight, ColumnPosition->X + ColumnNode.Size.X);
				}
			}

			const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
			const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
			double RequiredTargetX = SourceColumnRight + ReadabilityContext.LayoutCellSize;
			if (OutputPin != nullptr && InputPin != nullptr)
			{
				RequiredTargetX = FMath::Max(
					RequiredTargetX,
					SourcePosition->X + OutputPin->Offset.X + ReadabilityContext.LayoutCellSize - InputPin->Offset.X
				);
			}
			RequiredTargetX = FMath::CeilToDouble(RequiredTargetX / ReadabilityContext.LayoutCellSize)
							* ReadabilityContext.LayoutCellSize;
			if (TargetPosition.X + ReadabilityEpsilon < RequiredTargetX) { return false; }
		}
		return bHasPreferredIncomingEdge;
	};
	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
		const FVector2D* CurrentPosition = Result.Positions.Find(Node.Node);
		if (Node.Node == nullptr || PreferredPosition == nullptr || CurrentPosition == nullptr) { continue; }
		if (LockedNodes.Contains(Node.Node))
		{
			*PreferredPosition = *CurrentPosition;
			continue;
		}

		bool bHasExecutionOutput = false;
		bool bHasLinkedExecutionInput = false;
		for (const UEdGraphPin* Pin : Node.Node->Pins)
		{
			if (Pin == nullptr || !IsExecutionPin(*Pin)) { continue; }
			bHasExecutionOutput |= Pin->Direction == EGPD_Output;
			bHasLinkedExecutionInput |= Pin->Direction == EGPD_Input && !Pin->LinkedTo.IsEmpty();
		}
		const bool bExecutionRoot = bHasExecutionOutput && !bHasLinkedExecutionInput;
		PreferredPosition->X = bExecutionRoot || HasFullPreferredExecutionGutter(*Node.Node, *CurrentPosition)
								 ? CurrentPosition->X
								 : FMath::Max(PreferredPosition->X, CurrentPosition->X);
		if (bExecutionRoot) { PreferredPosition->Y = CurrentPosition->Y; }
	}
	for (int32 Pass = 0; Pass < ReadabilityContext.AuthoredNodes.Num(); ++Pass)
	{
		bool bAlignedInPass = false;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
			{
				continue;
			}
			UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
			if (LockedNodes.Contains(Target)) { continue; }
			FVector2D* SourcePosition = MonotonicPreferredPositions.Find(Source);
			FVector2D* TargetPosition = MonotonicPreferredPositions.Find(Target);
			const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
			const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
			if (SourcePosition == nullptr || TargetPosition == nullptr || OutputPin == nullptr || InputPin == nullptr)
			{
				continue;
			}
			const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
			if (!FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon))
			{
				TargetPosition->Y = AlignedTargetY;
				bAlignedInPass = true;
			}
		}
		if (!bAlignedInPass) { break; }
	}

	// When the complete semantic layout is unsafe, retain coherent pieces that are safe in the
	// original graph-wide wire field. Execution-connected paragraphs move atomically, including
	// pure provider trees that belong unambiguously to one paragraph. Isolated semantic moves are
	// deliberately not admitted here: accepting only one rank changes the authored rank medians on
	// the next invocation and produces the rightward "stair-step" that used to require repeated
	// formatter clicks.
	TArray<TArray<UEdGraphNode*>> PreferredSemanticGroups;
	TMap<const UEdGraphNode*, int32> SemanticGroupByNode;
	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || SemanticGroupByNode.Contains(Node.Node)
			|| !ExecutionConnectedNodes.Contains(Node.Node))
		{
			continue;
		}

		const int32 GroupIndex = PreferredSemanticGroups.AddDefaulted();
		TArray<const UEdGraphNode*> Pending{ Node.Node };
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const UEdGraphNode* CurrentNode = Pending[PendingIndex];
			if (CurrentNode == nullptr || SemanticGroupByNode.Contains(CurrentNode)) { continue; }
			SemanticGroupByNode.Add(CurrentNode, GroupIndex);
			PreferredSemanticGroups[GroupIndex].Add(const_cast<UEdGraphNode*>(CurrentNode));
			if (const TArray<const UEdGraphNode*>* Neighbours = ExecutionConnectedNodes.Find(CurrentNode))
			{
				Pending.Append(*Neighbours);
			}
		}
	}

	// Attach a pure provider only when all of its already classified neighbours agree on the same
	// execution paragraph. Shared providers that bridge paragraphs stay authored.
	for (int32 Pass = 0; Pass < ReadabilityContext.AuthoredNodes.Num(); ++Pass)
	{
		bool bAssignedInPass = false;
		for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
		{
			if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || SemanticGroupByNode.Contains(Node.Node))
			{
				continue;
			}
			bool bHasExecutionPin = false;
			for (const UEdGraphPin* Pin : Node.Node->Pins)
			{
				bHasExecutionPin |= Pin != nullptr && IsExecutionPin(*Pin);
			}
			if (bHasExecutionPin) { continue; }

			TOptional<int32> AgreedGroup;
			bool bAmbiguous = false;
			if (const TArray<const UEdGraphNode*>* Neighbours = ConnectedNodes.Find(Node.Node))
			{
				for (const UEdGraphNode* Neighbour : *Neighbours)
				{
					const int32* NeighbourGroup = SemanticGroupByNode.Find(Neighbour);
					if (NeighbourGroup == nullptr) { continue; }
					if (!AgreedGroup.IsSet()) { AgreedGroup = *NeighbourGroup; }
					else if (AgreedGroup.GetValue() != *NeighbourGroup) { bAmbiguous = true; }
				}
			}
			if (AgreedGroup.IsSet() && !bAmbiguous)
			{
				SemanticGroupByNode.Add(Node.Node, AgreedGroup.GetValue());
				PreferredSemanticGroups[AgreedGroup.GetValue()].Add(Node.Node);
				bAssignedInPass = true;
			}
		}
		if (!bAssignedInPass) { break; }
	}
	for (TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		Group.Sort(
			[&NodesByObject](const UEdGraphNode& Left, const UEdGraphNode& Right)
			{
				const FAdapterNodeRecord* const* LeftRecord = NodesByObject.Find(&Left);
				const FAdapterNodeRecord* const* RightRecord = NodesByObject.Find(&Right);
				return LeftRecord != nullptr && RightRecord != nullptr ? (*LeftRecord)->Key < (*RightRecord)->Key
																	   : Left.GetName() < Right.GetName();
			}
		);
	}

	// Equal translations are a second safe atomic unit for data-only islands and for a paragraph
	// whose full semantic target is rejected by a data-wire constraint.
	TMap<FString, TArray<UEdGraphNode*>> PreferredTranslationGroups;
	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		const FVector2D* PreferredPosition = MonotonicPreferredPositions.Find(Node.Node);
		if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>() || PreferredPosition == nullptr) { continue; }
		const FVector2D Delta = *PreferredPosition - Node.OriginalPosition;
		const FString TranslationKey =
			FString::Printf(TEXT("%d:%d"), FMath::RoundToInt(Delta.X), FMath::RoundToInt(Delta.Y));
		PreferredTranslationGroups.FindOrAdd(TranslationKey).Add(Node.Node);
	}
	TArray<FString> PreferredTranslationKeys;
	PreferredTranslationGroups.GetKeys(PreferredTranslationKeys);
	PreferredTranslationKeys.Sort();
	for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
	{
		bool bMovedInPass = false;
		for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
		{
			if (Group.Num() > 1) { bMovedInPass |= TryImprovingPositions(Group, MonotonicPreferredPositions); }
		}
		for (const FString& TranslationKey : PreferredTranslationKeys)
		{
			const TArray<UEdGraphNode*>& Group = PreferredTranslationGroups.FindChecked(TranslationKey);
			if (Group.Num() > 1) { bMovedInPass |= TryImprovingPositions(Group, MonotonicPreferredPositions); }
		}
		if (!bMovedInPass) { break; }
	}

	// Solve each accepted execution paragraph to its transitive fixed point and admit that result
	// atomically. Moving A after A->B was checked can otherwise make B->C safe only on the next
	// formatter click, and moving one node at a time can temporarily create a wire-under-node defect
	// that the complete paragraph position does not contain.
	for (const TArray<UEdGraphNode*>& Group : PreferredSemanticGroups)
	{
		if (Group.Num() <= 1) { continue; }
		TSet<const UEdGraphNode*> GroupNodes;
		TMap<UEdGraphNode*, FVector2D> FixedPointPositions;
		for (UEdGraphNode* Node : Group)
		{
			const FVector2D* Position = Result.Positions.Find(Node);
			if (Node != nullptr && Position != nullptr)
			{
				GroupNodes.Add(Node);
				FixedPointPositions.Add(Node, *Position);
			}
		}

		bool bChanged = false;
		for (int32 Pass = 0; Pass < Group.Num(); ++Pass)
		{
			bool bChangedInPass = false;
			for (const FAdapterEdgeRecord& Edge : LayoutEdges)
			{
				if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
				{
					continue;
				}
				UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
				UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
				if (!GroupNodes.Contains(Source) || !GroupNodes.Contains(Target) || Source->IsA<UK2Node_Knot>()
					|| Target->IsA<UK2Node_Knot>() || LockedNodes.Contains(Target))
				{
					continue;
				}
				const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
				const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
				FVector2D* SourcePosition = FixedPointPositions.Find(Source);
				FVector2D* TargetPosition = FixedPointPositions.Find(Target);
				const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
				const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
				if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr
					|| TargetPosition == nullptr || OutputPin == nullptr || InputPin == nullptr
					|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
				{
					continue;
				}

				double SourceColumnRight = SourcePosition->X + (*SourceRecord)->Size.X;
				for (const FAdapterNodeRecord& ColumnNode : ReadabilityContext.AuthoredNodes)
				{
					const FVector2D* ColumnPosition = FixedPointPositions.Find(ColumnNode.Node);
					if (ColumnPosition == nullptr) { ColumnPosition = Result.Positions.Find(ColumnNode.Node); }
					if (ColumnPosition != nullptr
						&& FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition->X, ReadabilityEpsilon))
					{
						SourceColumnRight = FMath::Max(SourceColumnRight, ColumnPosition->X + ColumnNode.Size.X);
					}
				}
				const double UnsnappedTargetX = FMath::Max(
					SourceColumnRight + ReadabilityContext.LayoutCellSize,
					SourcePosition->X + OutputPin->Offset.X + ReadabilityContext.LayoutCellSize - InputPin->Offset.X
				);
				const double RequiredTargetX = FMath::CeilToDouble(UnsnappedTargetX / ReadabilityContext.LayoutCellSize)
											 * ReadabilityContext.LayoutCellSize;
				const double AlignedTargetY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
				if (TargetPosition->X + ReadabilityEpsilon < RequiredTargetX
					|| !FMath::IsNearlyEqual(TargetPosition->Y, AlignedTargetY, ReadabilityEpsilon))
				{
					TargetPosition->X = FMath::Max(TargetPosition->X, RequiredTargetX);
					TargetPosition->Y = AlignedTargetY;
					bChangedInPass = true;
					bChanged = true;
				}
			}
			if (!bChangedInPass) { break; }
		}
		if (bChanged) { TryImprovingPositions(Group, FixedPointPositions); }
	}

	// Stacked inputs follow their reader. A reader that kept its authored position would otherwise
	// leave its inputs either authored (often overlapping) or at their primary positions, beside a
	// reader that is not there. Each input tree takes the primary layout's offsets from its reader's
	// accepted position, as one step; if that is unsafe, each input is tried on its own. Canonical
	// only: Preserve rebuilds its preferred layout from the accepted positions on every format, so the
	// offsets would differ between formats and the result would not settle.
	if (!ReadabilityContext.bPreserveHumanLayout)
	{
		const auto NodeKey = [&NodesByObject](const UEdGraphNode* Node)
		{
			const FAdapterNodeRecord* const* Record = NodesByObject.Find(Node);
			return Record != nullptr ? (*Record)->Key : Node->GetName();
		};
		TMap<UEdGraphNode*, UEdGraphNode*> ReaderByInput;
		for (const FAdapterEdgeRecord& Edge : LayoutEdges)
		{
			if (Edge.bExecution || Edge.OutputPin == nullptr || Edge.InputPin == nullptr
				|| !IsInputWire(*Edge.OutputPin, *Edge.InputPin))
			{
				continue;
			}
			UEdGraphNode* Input = Edge.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* Reader = Edge.InputPin->GetOwningNodeUnchecked();
			const FVector2D* InputPreferred = PreferredPositions.Find(Input);
			const FVector2D* ReaderPreferred = PreferredPositions.Find(Reader);
			if (Input == Reader || Reader->IsA<UK2Node_Knot>() || InputPreferred == nullptr
				|| ReaderPreferred == nullptr || !NodesByObject.Contains(Input) || !NodesByObject.Contains(Reader))
			{
				continue;
			}
			// The reader an input is stacked under is the one the primary layout put it nearest.
			UEdGraphNode*& Chosen = ReaderByInput.FindOrAdd(Input, Reader);
			if (Chosen == Reader) { continue; }
			const double ChosenDistance = FVector2D::DistSquared(*InputPreferred, PreferredPositions.FindChecked(Chosen));
			const double Distance = FVector2D::DistSquared(*InputPreferred, *ReaderPreferred);
			if (Distance < ChosenDistance || (Distance == ChosenDistance && NodeKey(Reader) < NodeKey(Chosen)))
			{
				Chosen = Reader;
			}
		}

		const auto ResolveRoot = [&ReaderByInput](UEdGraphNode* Input)
		{
			UEdGraphNode* Current = Input;
			TSet<UEdGraphNode*> Seen;
			while (UEdGraphNode* const* Reader = ReaderByInput.Find(Current))
			{
				if (Seen.Contains(Current)) { return static_cast<UEdGraphNode*>(nullptr); }
				Seen.Add(Current);
				Current = *Reader;
			}
			return Current;
		};
		const auto ResolveTarget = [&ReaderByInput, &PreferredPositions, &Result](UEdGraphNode* Input)
		{
			FVector2D Offset = FVector2D::ZeroVector;
			UEdGraphNode* Current = Input;
			for (int32 Depth = 0; Depth < ReaderByInput.Num() + 1; ++Depth)
			{
				UEdGraphNode* const* Reader = ReaderByInput.Find(Current);
				if (Reader == nullptr) { return Result.Positions.FindChecked(Current) + Offset; }
				Offset += PreferredPositions.FindChecked(Current) - PreferredPositions.FindChecked(*Reader);
				Current = *Reader;
			}
			return Result.Positions.FindChecked(Input);
		};

		TMap<UEdGraphNode*, TArray<UEdGraphNode*>> InputsByRoot;
		for (const TPair<UEdGraphNode*, UEdGraphNode*>& Pair : ReaderByInput)
		{
			UEdGraphNode* Root = ResolveRoot(Pair.Key);
			if (Root != nullptr && Result.Positions.Contains(Root) && Result.Positions.Contains(Pair.Key))
			{
				InputsByRoot.FindOrAdd(Root).Add(Pair.Key);
			}
		}
		TArray<UEdGraphNode*> Roots;
		InputsByRoot.GetKeys(Roots);
		Roots.Sort([&NodeKey](const UEdGraphNode& Left, const UEdGraphNode& Right)
				   { return NodeKey(&Left) < NodeKey(&Right); });
		for (UEdGraphNode* Root : Roots)
		{
			TArray<UEdGraphNode*>& Inputs = InputsByRoot.FindChecked(Root);
			Inputs.Sort([&NodeKey](const UEdGraphNode& Left, const UEdGraphNode& Right)
						{ return NodeKey(&Left) < NodeKey(&Right); });
			TMap<UEdGraphNode*, FVector2D> Targets;
			for (UEdGraphNode* Input : Inputs)
			{
				Targets.Add(Input, ResolveTarget(Input));
			}
			if (TryPositions(Inputs, Targets)) { continue; }
			for (UEdGraphNode* Input : Inputs)
			{
				TryPosition(*Input, ResolveTarget(Input));
			}
		}
	}

	// Semantic snapping/gutter changes can make a reroute alignment safe, while anchoring a reroute
	// can in turn make a previously rejected semantic snap or gutter safe. Solve both layers as one
	// bounded fixed point so those dependent corrections do not leak into a second formatter click.
	FString DeferredRerouteRejectionDiagnostic;
	constexpr int32 MaximumRerouteReconciliationPasses = 4;
	for (int32 ReconciliationPass = 0; ReconciliationPass < MaximumRerouteReconciliationPasses; ++ReconciliationPass)
	{
		DeferredRerouteRejectionDiagnostic.Reset();
		const TMap<UEdGraphNode*, FVector2D> PositionsBeforeReconciliation = Result.Positions;
		for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
		{
			bool bMovedInPass = false;
			for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
			{
				if (Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>()) { continue; }
				const FVector2D* Position = Result.Positions.Find(Node.Node);
				if (Position == nullptr) { continue; }
				const FVector2D GridPosition(FMath::GridSnap(Position->X, ReadabilityContext.LayoutCellSize), Position->Y);
				bMovedInPass |= TryPosition(*Node.Node, GridPosition);
			}

			// Repair an authored sub-cell semantic gutter even when the primary layout was rejected
			// for an unrelated wire or reroute constraint. Move the complete right-side column
			// suffix first so provider trees and execution paragraphs remain coherent; fall back to
			// the individual right node only when that smaller correction is independently safe.
			for (int32 FirstIndex = 0; FirstIndex < ReadabilityContext.AuthoredNodes.Num(); ++FirstIndex)
			{
				const FAdapterNodeRecord& First = ReadabilityContext.AuthoredNodes[FirstIndex];
				if (First.Node == nullptr || First.Node->IsA<UK2Node_Knot>()) { continue; }
				for (int32 SecondIndex = FirstIndex + 1; SecondIndex < ReadabilityContext.AuthoredNodes.Num(); ++SecondIndex)
				{
					const FAdapterNodeRecord& Second = ReadabilityContext.AuthoredNodes[SecondIndex];
					if (Second.Node == nullptr || Second.Node->IsA<UK2Node_Knot>()) { continue; }
					const FVector2D* FirstPosition = Result.Positions.Find(First.Node);
					const FVector2D* SecondPosition = Result.Positions.Find(Second.Node);
					if (FirstPosition == nullptr || SecondPosition == nullptr) { continue; }
					const bool bVerticalRangesOverlap =
						FirstPosition->Y < SecondPosition->Y + Second.Size.Y - ReadabilityEpsilon
						&& SecondPosition->Y < FirstPosition->Y + First.Size.Y - ReadabilityEpsilon;
					if (!bVerticalRangesOverlap) { continue; }

					const FAdapterNodeRecord* Left = nullptr;
					const FAdapterNodeRecord* Right = nullptr;
					const FVector2D* LeftPosition = nullptr;
					const FVector2D* RightPosition = nullptr;
					if (FirstPosition->X + First.Size.X <= SecondPosition->X + ReadabilityEpsilon)
					{
						Left = &First;
						Right = &Second;
						LeftPosition = FirstPosition;
						RightPosition = SecondPosition;
					}
					else if (SecondPosition->X + Second.Size.X <= FirstPosition->X + ReadabilityEpsilon)
					{
						Left = &Second;
						Right = &First;
						LeftPosition = SecondPosition;
						RightPosition = FirstPosition;
					}
					if (Left == nullptr || Right == nullptr) { continue; }

					const double HorizontalGap = RightPosition->X - (LeftPosition->X + Left->Size.X);
					if (HorizontalGap >= ReadabilityContext.LayoutCellSize - ReadabilityEpsilon) { continue; }
					const double RequiredRightX = FMath::CeilToDouble(
													  (LeftPosition->X + Left->Size.X + ReadabilityContext.LayoutCellSize)
													  / ReadabilityContext.LayoutCellSize
												  )
												* ReadabilityContext.LayoutCellSize;
					if (RightPosition->X + ReadabilityEpsilon >= RequiredRightX) { continue; }
					bMovedInPass |= TryRightSideColumnShift(*Right->Node, *Left->Node, RequiredRightX)
								 || TryPosition(*Right->Node, FVector2D(RequiredRightX, RightPosition->Y));
				}
			}

			for (const FAdapterEdgeRecord& Edge : LayoutEdges)
			{
				if (!Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr || Edge.InputPin == nullptr)
				{
					continue;
				}
				UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
				UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
				if (Source == nullptr || Target == nullptr || Source->IsA<UK2Node_Knot>() || Target->IsA<UK2Node_Knot>())
				{
					continue;
				}
				const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
				const FAdapterNodeRecord* const* TargetRecord = NodesByObject.Find(Target);
				const FVector2D* SourcePosition = Result.Positions.Find(Source);
				const FVector2D* TargetPosition = Result.Positions.Find(Target);
				if (SourceRecord == nullptr || TargetRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr
					|| (*TargetRecord)->OriginalPosition.X <= (*SourceRecord)->OriginalPosition.X)
				{
					continue;
				}

				double SourceColumnRight = SourcePosition->X + (*SourceRecord)->Size.X;
				for (const FAdapterNodeRecord& ColumnNode : ReadabilityContext.AuthoredNodes)
				{
					const FVector2D* ColumnPosition = Result.Positions.Find(ColumnNode.Node);
					if (ColumnPosition != nullptr
						&& FMath::IsNearlyEqual(ColumnPosition->X, SourcePosition->X, ReadabilityEpsilon))
					{
						SourceColumnRight = FMath::Max(SourceColumnRight, ColumnPosition->X + ColumnNode.Size.X);
					}
				}

				const FAdapterPinRecord* OutputPin = ReadabilityContext.PinRecords.Find(Edge.OutputPin);
				const FAdapterPinRecord* InputPin = ReadabilityContext.PinRecords.Find(Edge.InputPin);
				double UnsnappedTargetX = SourceColumnRight + ReadabilityContext.LayoutCellSize;
				if (OutputPin != nullptr && InputPin != nullptr)
				{
					UnsnappedTargetX = FMath::Max(
						UnsnappedTargetX,
						SourcePosition->X + OutputPin->Offset.X + ReadabilityContext.LayoutCellSize - InputPin->Offset.X
					);
				}
				const double RequiredTargetX = FMath::CeilToDouble(UnsnappedTargetX / ReadabilityContext.LayoutCellSize)
											 * ReadabilityContext.LayoutCellSize;
				const double FinalTargetX = FMath::Max(TargetPosition->X, RequiredTargetX);
				bool bMovedTarget = false;
				if (OutputPin != nullptr && InputPin != nullptr)
				{
					const double StraightExecutionY = SourcePosition->Y + OutputPin->Offset.Y - InputPin->Offset.Y;
					bMovedTarget = TryPosition(*Target, FVector2D(FinalTargetX, StraightExecutionY));
				}
				if (!bMovedTarget && TargetPosition->X + ReadabilityEpsilon < RequiredTargetX)
				{
					bMovedTarget = TryPosition(*Target, FVector2D(RequiredTargetX, TargetPosition->Y))
								|| TryForwardExecutionShift(*Source, *Target, RequiredTargetX)
								|| TryRightSideColumnShift(*Target, *Source, RequiredTargetX);
				}
				bMovedInPass |= bMovedTarget;
			}
			if (!bMovedInPass) { break; }
		}

		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments = BuildAuthoredRerouteColumnAlignments(
			ReadabilityContext.AuthoredNodes, LayoutEdges, ReadabilityContext.PinRecords, Result.Positions
		);
		if (!RerouteAlignments.IsEmpty())
		{
			TMap<const UEdGraphNode*, TArray<const UEdGraphNode*>> AlignedKnotNeighbours;
			for (const FAdapterEdgeRecord& Edge : LayoutEdges)
			{
				const UEdGraphNode* Source = Edge.OutputPin != nullptr ? Edge.OutputPin->GetOwningNodeUnchecked() : nullptr;
				const UEdGraphNode* Target = Edge.InputPin != nullptr ? Edge.InputPin->GetOwningNodeUnchecked() : nullptr;
				if (RerouteAlignments.Contains(Source) && RerouteAlignments.Contains(Target))
				{
					AlignedKnotNeighbours.FindOrAdd(Source).AddUnique(Target);
					AlignedKnotNeighbours.FindOrAdd(Target).AddUnique(Source);
				}
			}
			TArray<UEdGraphNode*> OrderedAlignedKnots;
			RerouteAlignments.GetKeys(OrderedAlignedKnots);
			OrderedAlignedKnots.Sort(
				[&NodesByObject](const UEdGraphNode& Left, const UEdGraphNode& Right)
				{
					const FAdapterNodeRecord* const* LeftRecord = NodesByObject.Find(&Left);
					const FAdapterNodeRecord* const* RightRecord = NodesByObject.Find(&Right);
					return LeftRecord != nullptr && RightRecord != nullptr ? (*LeftRecord)->Key < (*RightRecord)->Key
																		   : Left.GetName() < Right.GetName();
				}
			);

			TSet<const UEdGraphNode*> VisitedAlignedKnots;
			for (UEdGraphNode* Start : OrderedAlignedKnots)
			{
				if (VisitedAlignedKnots.Contains(Start)) { continue; }
				TArray<UEdGraphNode*> ChainGroup;
				TArray<const UEdGraphNode*> Pending{ Start };
				for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
				{
					const UEdGraphNode* Knot = Pending[PendingIndex];
					if (Knot == nullptr || VisitedAlignedKnots.Contains(Knot)) { continue; }
					VisitedAlignedKnots.Add(Knot);
					ChainGroup.Add(const_cast<UEdGraphNode*>(Knot));
					if (const TArray<const UEdGraphNode*>* Neighbours = AlignedKnotNeighbours.Find(Knot))
					{
						Pending.Append(*Neighbours);
					}
				}
				TryReroutePositions(ChainGroup, RerouteAlignments);
			}

			// If one member makes a chain-level alignment unsafe, retain every independently safe
			// endpoint/column instead of rolling back all authored reroutes in the graph.
			for (int32 Pass = 0; Pass < MaximumFallbackPasses; ++Pass)
			{
				bool bMovedInPass = false;
				for (UEdGraphNode* Knot : OrderedAlignedKnots)
				{
					bMovedInPass |= TryReroutePosition(*Knot, RerouteAlignments.FindChecked(Knot));
				}
				if (!bMovedInPass) { break; }
			}

			int32 RejectedAlignmentCount = 0;
			TArray<FString> Rejections;
			for (UEdGraphNode* Knot : OrderedAlignedKnots)
			{
				const FVector2D* Position = Result.Positions.Find(Knot);
				if (Position == nullptr || Position->Equals(RerouteAlignments.FindChecked(Knot), ReadabilityEpsilon))
				{
					continue;
				}
				++RejectedAlignmentCount;
				if (Rejections.Num() < 4)
				{
					const FString Rejection = LastRejectedMoves.FindRef(Knot);
					Rejections.Add(
						Rejection.IsEmpty() ? FString::Printf(TEXT("'%s' was not readability-safe"), *Knot->GetName()) : Rejection
					);
				}
			}
			if (RejectedAlignmentCount > 0)
			{
				DeferredRerouteRejectionDiagnostic = FString::Printf(
					TEXT("Kept %d authored reroute column(s): %s%s."),
					RejectedAlignmentCount,
					*FString::Join(Rejections, TEXT("; ")),
					RejectedAlignmentCount > Rejections.Num() ? TEXT("; additional rejections omitted") : TEXT("")
				);
			}
		}
		bool bMovedInReconciliation = PositionsBeforeReconciliation.Num() != Result.Positions.Num();
		if (!bMovedInReconciliation)
		{
			for (const TPair<UEdGraphNode*, FVector2D>& Position : Result.Positions)
			{
				const FVector2D* PreviousPosition = PositionsBeforeReconciliation.Find(Position.Key);
				if (PreviousPosition == nullptr || !PreviousPosition->Equals(Position.Value, ReadabilityEpsilon))
				{
					bMovedInReconciliation = true;
					break;
				}
			}
		}
		if (!bMovedInReconciliation) { break; }
	}
	if (!DeferredRerouteRejectionDiagnostic.IsEmpty())
	{
		Result.Diagnostics.Add(MoveTemp(DeferredRerouteRejectionDiagnostic));
	}
	if (!LastRejectedCoherentMove.IsEmpty()) { Result.Diagnostics.Add(LastRejectedCoherentMove + TEXT(".")); }

	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		if (Result.Diagnostics.Num() >= 8 || Node.Node == nullptr || Node.Node->IsA<UK2Node_Knot>()) { continue; }
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		const FString* Rejection = LastRejectedMoves.Find(Node.Node);
		if (Position == nullptr || Rejection == nullptr) { continue; }
		const double GridX = FMath::GridSnap(Position->X, ReadabilityContext.LayoutCellSize);
		if (!FMath::IsNearlyEqual(Position->X, GridX, ReadabilityEpsilon))
		{
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Could not align '%s' from X %.0f to major-grid X %.0f because %s."),
					*Node.Node->GetName(),
					Position->X,
					GridX,
					**Rejection
				)
			);
		}
	}

	for (const FAdapterNodeRecord& Node : ReadabilityContext.AuthoredNodes)
	{
		const FVector2D* Position = Result.Positions.Find(Node.Node);
		Result.MovedNodeCount += Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1
																													 : 0;
	}
	for (const FAdapterEdgeRecord& Edge : LayoutEdges)
	{
		if (Result.Diagnostics.Num() >= 8 || !Edge.bExecution || !Edge.bPreferredAlignment || Edge.OutputPin == nullptr
			|| Edge.InputPin == nullptr)
		{
			continue;
		}
		const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
		const UEdGraphNode* Target = Edge.InputPin->GetOwningNodeUnchecked();
		const FAdapterNodeRecord* const* SourceRecord = NodesByObject.Find(Source);
		const FVector2D* SourcePosition = Result.Positions.Find(Source);
		const FVector2D* TargetPosition = Result.Positions.Find(Target);
		const FString* Rejection = LastForwardExecutionShiftRejections.Find(Target);
		if (Rejection == nullptr) { Rejection = LastRejectedMoves.Find(Target); }
		if (SourceRecord == nullptr || SourcePosition == nullptr || TargetPosition == nullptr || Rejection == nullptr)
		{
			continue;
		}
		const double Gap = TargetPosition->X - (SourcePosition->X + (*SourceRecord)->Size.X);
		if (Gap + ReadabilityEpsilon < ReadabilityContext.LayoutCellSize)
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Could not enforce the full gap for %s because %s."), *DescribeEdge(Edge), **Rejection)
			);
		}
	}
	return Result;
}

[[nodiscard]]
FConservativeFallbackResult BuildConvergedConservativeFallback(
	const FReadabilityEvaluationContext& OriginalContext,
	TConstArrayView<FAdapterEdgeRecord> LayoutEdges,
	const TMap<UEdGraphNode*, FVector2D>& PreferredPositions,
	TFunctionRef<bool(const TMap<UEdGraphNode*, FVector2D>&, TMap<UEdGraphNode*, FVector2D>&)> RebuildPreferredPositions,
	TFunctionRef<FString(const TMap<UEdGraphNode*, FVector2D>&)> FindAdditionalRegression
)
{
	FConservativeFallbackResult Combined;
	Combined.Positions = OriginalContext.OriginalPositions;
	Combined.Readability = OriginalContext.OriginalReadability;
	Combined.bReachedFixedPoint = false;

	// A locally safe pass can expose another correction which is safe against that pass but unsafe
	// against the authored graph. Lock the rejected refinement moves at their last accepted positions,
	// then continue solving the remaining constraints. This produces a constrained fixed point instead
	// of discarding every useful move because one reroute or semantic column cannot safely converge.
	const int32 MaximumRefinementPasses = FMath::Clamp(OriginalContext.AuthoredNodes.Num() * 4, 8, 128);
	TSet<const UEdGraphNode*> LockedNodes;
	bool bReachedFixedPoint = false;
	int32 RefinementPassCount = 0;
	const auto FindAuthoredBaselineRegression = [&Combined, &OriginalContext, &FindAdditionalRegression](
													const TMap<UEdGraphNode*, FVector2D>& Positions,
													const bool bAllowRerouteTradeoffs,
													const bool bAllowBroadHorizontalSpacingExpansion
												)
	{
		const bool bCumulativeBroadHorizontalSpacingExpansion = Combined.bUsedBroadHorizontalSpacingExpansion
															 || bAllowBroadHorizontalSpacingExpansion;
		const FCandidateReadabilityEvaluation Evaluation = EvaluateReadabilityCandidate(
			OriginalContext, Positions, false, bAllowRerouteTradeoffs, bCumulativeBroadHorizontalSpacingExpansion
		);
		if (!Evaluation.Regression.IsEmpty()) { return Evaluation.Regression; }
		return FindAdditionalRegression(Positions);
	};
	for (int32 Pass = 0; Pass < MaximumRefinementPasses; ++Pass)
	{
		++RefinementPassCount;
		TMap<UEdGraphNode*, FVector2D> RefinedPreferredPositions;
		if (Pass == 0) { RefinedPreferredPositions = PreferredPositions; }
		else if (!RebuildPreferredPositions(Combined.Positions, RefinedPreferredPositions))
		{
			Combined.Diagnostics.Add(
				TEXT("Could not rebuild the preferred layout while converging the conservative fallback.")
			);
			break;
		}
		int32 PreferredMoveCount = 0;
		for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
		{
			const FVector2D* AcceptedPosition = Combined.Positions.Find(Node.Node);
			const FVector2D* PreferredPosition = RefinedPreferredPositions.Find(Node.Node);
			PreferredMoveCount += AcceptedPosition != nullptr && PreferredPosition != nullptr
									   && !AcceptedPosition->Equals(*PreferredPosition, ReadabilityEpsilon)
									? 1
									: 0;
		}

		TArray<FAdapterNodeRecord> RefinementReadabilityNodes;
		RefinementReadabilityNodes.Reserve(OriginalContext.ReadabilityNodes.Num());
		for (const FAdapterNodeRecord& Node : OriginalContext.ReadabilityNodes)
		{
			FAdapterNodeRecord& Copy = RefinementReadabilityNodes.Add_GetRef(Node);
			if (const FVector2D* Position = Combined.Positions.Find(Copy.Node)) { Copy.OriginalPosition = *Position; }
		}

		TArray<FAdapterNodeRecord> RefinementAuthoredNodes;
		RefinementAuthoredNodes.Reserve(OriginalContext.AuthoredNodes.Num());
		for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
		{
			FAdapterNodeRecord& Copy = RefinementAuthoredNodes.Add_GetRef(Node);
			if (const FVector2D* Position = Combined.Positions.Find(Copy.Node)) { Copy.OriginalPosition = *Position; }
		}

		const FReadabilityEvaluationContext RefinementContext{
			RefinementReadabilityNodes,
			RefinementAuthoredNodes,
			OriginalContext.Edges,
			OriginalContext.PinRecords,
			Combined.Positions,
			Combined.Readability,
			OriginalContext.WorkBudget,
			OriginalContext.LayoutCellSize,
			OriginalContext.bPreserveHumanLayout,
		};
		FConservativeFallbackResult Refined = BuildConservativeFallback(
			RefinementContext, LayoutEdges, RefinedPreferredPositions, LockedNodes, FindAuthoredBaselineRegression
		);
		Combined.Diagnostics.Add(
			FString::Printf(
				TEXT("Conservative refinement %d proposed %d preferred move(s), evaluated %d step(s), and retained %d node move(s)."),
				Pass + 1,
				PreferredMoveCount,
				Refined.EvaluatedStepCount,
				Refined.MovedNodeCount
			)
		);
		Combined.EvaluatedStepCount += Refined.EvaluatedStepCount;
		Combined.AcceptedStepCount += Refined.AcceptedStepCount;
		Combined.RejectedStepCount += Refined.RejectedStepCount;
		Combined.bUsedBroadHorizontalSpacingExpansion |= Refined.bUsedBroadHorizontalSpacingExpansion;
		for (const FString& Diagnostic : Refined.Diagnostics)
		{
			Combined.Diagnostics.AddUnique(Diagnostic);
		}
		if (Refined.Readability.bWorkBudgetExhausted)
		{
			Combined.Diagnostics.Add(TEXT(
				"Could not prove the conservative layout is a fixed point because its refinement budget was exhausted."
			));
			break;
		}
		if (Refined.MovedNodeCount == 0)
		{
			bReachedFixedPoint = true;
			break;
		}

		FCandidateReadabilityEvaluation CombinedEvaluation = EvaluateReadabilityCandidate(
			OriginalContext, Refined.Positions, false, true, Combined.bUsedBroadHorizontalSpacingExpansion
		);
		FString CombinedRegression = CombinedEvaluation.Regression;
		if (CombinedRegression.IsEmpty() && !CombinedEvaluation.Metrics.bWorkBudgetExhausted)
		{
			CombinedRegression = FindAdditionalRegression(Refined.Positions);
		}
		if (!CombinedRegression.IsEmpty() || CombinedEvaluation.Metrics.bWorkBudgetExhausted)
		{
			if (CombinedEvaluation.Metrics.bWorkBudgetExhausted)
			{
				Combined.Diagnostics.Add(TEXT(
					"Could not prove the conservative layout is a fixed point because the combined safety check "
					"exhausted its deterministic work budget."
				));
				break;
			}

			TArray<const UEdGraphNode*> ChangedReroutes;
			TArray<const UEdGraphNode*> ChangedSemanticNodes;
			for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
			{
				const FVector2D* AcceptedPosition = Combined.Positions.Find(Node.Node);
				const FVector2D* RefinedPosition = Refined.Positions.Find(Node.Node);
				if (Node.Node == nullptr || AcceptedPosition == nullptr || RefinedPosition == nullptr
					|| AcceptedPosition->Equals(*RefinedPosition, ReadabilityEpsilon))
				{
					continue;
				}
				(Node.Node->IsA<UK2Node_Knot>() ? ChangedReroutes : ChangedSemanticNodes).Add(Node.Node);
			}
			const TArray<const UEdGraphNode*>& RejectedMoves = ChangedReroutes.IsEmpty() ? ChangedSemanticNodes
																						 : ChangedReroutes;
			const int32 PreviousLockedNodeCount = LockedNodes.Num();
			for (const UEdGraphNode* Node : RejectedMoves)
			{
				LockedNodes.Add(Node);
			}
			const int32 NewlyLockedNodeCount = LockedNodes.Num() - PreviousLockedNodeCount;
			if (NewlyLockedNodeCount <= 0)
			{
				Combined.Diagnostics.Add(
					FString::Printf(
						TEXT("Could not constrain an unsafe refinement because it contained no new movable nodes: %s."),
						*CombinedRegression
					)
				);
				break;
			}
			Combined.Diagnostics.Add(
				FString::Printf(
					TEXT(
						"Rejected an unsafe refinement because %s; locked %d %s move(s) at their last accepted "
						"positions and continued toward a fixed point."
					),
					*CombinedRegression,
					NewlyLockedNodeCount,
					ChangedReroutes.IsEmpty() ? TEXT("semantic") : TEXT("reroute")
				)
			);
			continue;
		}

		Combined.Positions = MoveTemp(Refined.Positions);
		Combined.Readability = MoveTemp(CombinedEvaluation.Metrics);
	}
	if (!bReachedFixedPoint && RefinementPassCount >= MaximumRefinementPasses)
	{
		Combined.Diagnostics.Add(
			TEXT("Could not prove the conservative layout is a fixed point within its deterministic refinement-pass limit.")
		);
	}
	if (Combined.EvaluatedStepCount > 0)
	{
		Combined.Diagnostics.Add(
			FString::Printf(
				TEXT(
					"Metric-gated fallback evaluated %d in-memory step candidate(s): accepted %d and skipped %d "
					"unsafe or non-improving candidate(s), then continued."
				),
				Combined.EvaluatedStepCount,
				Combined.AcceptedStepCount,
				Combined.RejectedStepCount
			)
		);
	}
	Combined.bReachedFixedPoint = bReachedFixedPoint;

	Combined.MovedNodeCount = 0;
	for (const FAdapterNodeRecord& Node : OriginalContext.AuthoredNodes)
	{
		const FVector2D* Position = Combined.Positions.Find(Node.Node);
		Combined.MovedNodeCount +=
			Position != nullptr && !Position->Equals(Node.OriginalPosition, ReadabilityEpsilon) ? 1 : 0;
	}
	return Combined;
}

[[nodiscard]]
FBox2D ResolveCurrentNodeBounds(const UEdGraphNode& Node, const FGraphGeometrySnapshot& Geometry)
{
	if (const FGraphNodeGeometrySnapshot* NodeGeometry = Geometry.FindNode(&Node))
	{
		if (NodeGeometry->Bounds.IsSet()) { return RectToBox(NodeGeometry->Bounds.GetValue()); }
	}

	return MakeNodeBox(
		FVector2D(static_cast<double>(Node.NodePosX), static_cast<double>(Node.NodePosY)), ResolveNodeSize(Node, Geometry)
	);
}

[[nodiscard]]
bool StrictlyContains(const FBox2D& Outer, const FBox2D& Inner)
{
	if (!Outer.bIsValid || !Inner.bIsValid) { return false; }
	const bool bContains = Inner.Min.X >= Outer.Min.X && Inner.Max.X <= Outer.Max.X && Inner.Min.Y >= Outer.Min.Y
						&& Inner.Max.Y <= Outer.Max.Y;
	const FVector2D OuterSize = Outer.GetSize();
	const FVector2D InnerSize = Inner.GetSize();
	return bContains && (OuterSize.X > InnerSize.X || OuterSize.Y > InnerSize.Y);
}

// Retired 2026-11-29: stored non-members of a comment. Read nowhere; cleared when a format applies.
const TCHAR* const CommentNonMembersMetadataKey = TEXT("GraphFormatter.CommentNonMembers");
/** On a comment made by splitting another: the source comment's GUID, so both stay one reading group. */
const TCHAR* const CommentSplitOfMetadataKey = TEXT("GraphFormatter.CommentSplitOf");

/** Reading-group key of a comment: its GUID, or its source comment's GUID when it is a split piece. */
[[nodiscard]]
FString ResolveCommentGroupKey(const UEdGraphNode_Comment& Comment, const TSet<FString>& CommentGuids)
{
	FString Key = Comment.NodeGuid.ToString(EGuidFormats::Digits);
	if (UPackage* const Package = Comment.GetOutermost())
	{
		FMetaData& MetaData = Package->GetMetaData();
		if (MetaData.HasValue(&Comment, CommentSplitOfMetadataKey))
		{
			const FString Source = MetaData.GetValue(&Comment, CommentSplitOfMetadataKey);
			if (CommentGuids.Contains(Source)) { Key = Source; }
		}
	}
	return Key;
}

[[nodiscard]]
bool IsOriginalCommentMember(
	const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate
)
{
	// Membership is the graph as it is now (owner, 2026-11-29): a node inside the rectangle is a member.
	if (&Comment == &Candidate || Candidate.GetGraph() != &Graph) { return false; }

	const FBox2D CommentBounds = ResolveCurrentNodeBounds(Comment, Geometry);
	const FBox2D CandidateBounds = ResolveCurrentNodeBounds(Candidate, Geometry);
	if (Candidate.IsA<UEdGraphNode_Comment>())
	{
		// Comment membership must form a strict spatial hierarchy. This prevents overlapping
		// comments (or stale engine membership) from manufacturing a recursive cycle.
		return StrictlyContains(CommentBounds, CandidateBounds);
	}

	for (UObject* MemberObject : Comment.GetNodesUnderComment())
	{
		if (MemberObject == &Candidate) { return true; }
	}
	return StrictlyContains(CommentBounds, CandidateBounds);
}

[[nodiscard]]
bool ArePinsReciprocallyLinked(const UEdGraphPin* First, const UEdGraphPin* Second)
{
	return First != nullptr && Second != nullptr && First->LinkedTo.Contains(Second) && Second->LinkedTo.Contains(First);
}

[[nodiscard]]
bool IsGeneratedRouteTopologyValid(const FAdapterEdgeRecord& Edge, TConstArrayView<UEdGraphNode*> OrderedKnots)
{
	if (Edge.OutputPin == nullptr || Edge.InputPin == nullptr || OrderedKnots.IsEmpty()) { return false; }

	const UEdGraphPin* PreviousOutput = Edge.OutputPin;
	for (int32 KnotIndex = 0; KnotIndex < OrderedKnots.Num(); ++KnotIndex)
	{
		UEdGraphNode* Node = OrderedKnots[KnotIndex];
		const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Node);
		const UEdGraphPin* KnotInput = Knot != nullptr ? Knot->GetInputPin() : nullptr;
		const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
		if (Knot == nullptr || KnotInput == nullptr || KnotOutput == nullptr || PreviousOutput == nullptr
			|| (KnotIndex > 0 && PreviousOutput->LinkedTo.Num() != 1) || KnotInput->LinkedTo.Num() != 1
			|| !ArePinsReciprocallyLinked(PreviousOutput, KnotInput))
		{
			return false;
		}
		PreviousOutput = KnotOutput;
	}
	const bool bMergeInput = CVarExperimentMergeReroutes.GetValueOnAnyThread() != 0 && IsExecutionPin(*Edge.InputPin)
						  && Edge.InputPin->LinkedTo.Num() > 1;
	return PreviousOutput != nullptr && PreviousOutput->LinkedTo.Num() == 1
		&& (Edge.InputPin->LinkedTo.Num() == 1 || bMergeInput)
		&& ArePinsReciprocallyLinked(PreviousOutput, Edge.InputPin);
}

[[nodiscard]]
FBox2D InflateBox(const FBox2D& Bounds, const double Amount)
{ return Bounds.ExpandBy(FMath::Max(0.0, Amount)); }

[[nodiscard]]
double SnapUp(const double Value, const double GridSize)
{
	if (GridSize <= UE_DOUBLE_SMALL_NUMBER) { return Value; }
	return FMath::CeilToDouble(Value / GridSize) * GridSize;
}

[[nodiscard]]
double ResolveLayoutCellSize(const UFormatterSettings& Settings, const double FineGridSize)
{
	return K2Layout::ResolveMajorGridAlignedCellSize(
		static_cast<double>(Settings.K2LayoutCellSize),
		FineGridSize,
		static_cast<double>(FAppStyle::GetFloat(TEXT("Graph.Panel.GridRulePeriod")))
	);
}

[[nodiscard]]
bool SelectionMatches(const SGraphEditor& GraphEditor, const TSet<UEdGraphNode*>& ExpectedSelection)
{
	const TSet<UObject*>& CurrentSelection = GraphEditor.GetSelectedNodes();
	if (CurrentSelection.Num() != ExpectedSelection.Num()) { return false; }
	for (UEdGraphNode* ExpectedNode : ExpectedSelection)
	{
		if (!CurrentSelection.Contains(ExpectedNode)) { return false; }
	}
	return true;
}

void RestoreSelection(SGraphEditor& GraphEditor, const TSet<UEdGraphNode*>& ExpectedSelection)
{
	if (SelectionMatches(GraphEditor, ExpectedSelection)) { return; }

	TArray<UEdGraphNode*> OrderedSelection = ExpectedSelection.Array();
	Algo::Sort(
		OrderedSelection,
		[](const UEdGraphNode* Left, const UEdGraphNode* Right)
		{
			if (Left == nullptr || Right == nullptr) { return Left != nullptr; }
			return Left->NodeGuid.ToString(EGuidFormats::Digits) < Right->NodeGuid.ToString(EGuidFormats::Digits);
		}
	);

	GraphEditor.ClearSelectionSet();
	for (UEdGraphNode* Node : OrderedSelection)
	{
		if (IsValid(Node)) { GraphEditor.SetNodeSelection(Node, true); }
	}
}
} // namespace

bool FK2GraphFormatter::CanFormat(const UEdGraph& Graph, const TSet<UEdGraphNode*>& Scope)
{
	if (Cast<UEdGraphSchema_K2>(Graph.GetSchema()) == nullptr) { return false; }

	int32 RealNodeCount = 0;
	for (UEdGraphNode* Node : Scope)
	{
		if (Node == nullptr || Node->GetGraph() != &Graph) { return false; }
		if (Node->IsA<UEdGraphNode_Comment>()) { continue; }
		if (!Node->IsA<UK2Node>()) { return false; }
		++RealNodeCount;
	}

	return RealNodeCount > 0;
}

FK2FormatResult FK2GraphFormatter::Format(
	SGraphEditor& GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const bool bRouteWires,
	const UFormatterSettings& Settings
)
{ return FormatInternal(&GraphEditor, Graph, Geometry, Scope, bRouteWires, Settings, {}, 0); }

FK2FormatResult FK2GraphFormatter::Format(
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const bool bRouteWires,
	const UFormatterSettings& Settings
)
{ return FormatInternal(nullptr, Graph, Geometry, Scope, bRouteWires, Settings, {}, 0); }

FK2FormatResult FK2GraphFormatter::FormatInternal(
	SGraphEditor* GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const bool bRouteWires,
	const UFormatterSettings& Settings,
	const FAbsorbedCommentMembers& AbsorbedMembers,
	const int32 MembershipPass,
	const TMap<UEdGraphNode*, FVector2D>* TidyPinnedPositions
)
{
	const bool bTidyKeptDecided = TidyPinnedPositions != nullptr;
	const auto IsCommentMember =
		[&Graph, &Geometry, &AbsorbedMembers](const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate)
	{
		if (const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(&Comment))
		{
			if (Absorbed->Contains(&Candidate)) { return true; }
		}
		return IsOriginalCommentMember(Graph, Geometry, Comment, Candidate);
	};
	FK2FormatResult Result;
	FGraphFormattingStyle LoadedStyle = FGraphFormattingStyle::LoadForGraph(Settings, Graph);
	// Tidy from Document (owner, 2026-12-01, "B"): the Document rules lay each subsection out, independent of
	// authored positions; only the block translation reads them, so a second press finds the same layout.
	const int32 TidyFromDocument = CVarExperimentTidyFromDocument.GetValueOnAnyThread();
	const bool bTidyFromDocument =
		(LoadedStyle.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout && TidyFromDocument != 0)
		|| TidyFromDocument == 2;
	// Tidy is chosen by turning the project style off, but its subsections still follow the project's Document
	// style: without it the Document rules would fall back to plugin defaults and differ from Document.
	if (bTidyFromDocument && !Settings.bUseProjectFormattingStyle)
	{
		const TStrongObjectPtr<UFormatterSettings> DocumentSettings(
			NewObject<UFormatterSettings>(
				GetTransientPackage(), NAME_None, RF_Transient, const_cast<UFormatterSettings*>(&Settings)
			)
		);
		DocumentSettings->bUseProjectFormattingStyle = true;
		LoadedStyle = FGraphFormattingStyle::LoadForGraph(*DocumentSettings, Graph);
	}
	if (bTidyFromDocument) { LoadedStyle.LayoutMode = EGraphFormatterK2LayoutMode::FullReflow; }
	const FGraphFormattingStyle& Style = LoadedStyle;
	Result.Diagnostics.Append(Style.Diagnostics);
	if (bTidyFromDocument)
	{
		Result.Diagnostics.Add(TEXT("Tidy from Document: subsections keep their authored place."));
	}
	if (!Style.bIsValid)
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = FString::Printf(
			TEXT("The .graphformatter style at %s is invalid; no graph state was changed."), *Style.SourcePath
		);
		return Result;
	}
	if (Style.bDisableFormat)
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.Message = FString::Printf(
			TEXT("Formatting is disabled for this asset by %s; no graph state was changed."), *Style.SourcePath
		);
		return Result;
	}
	if (!CanFormat(Graph, Scope))
	{
		Result.Status = EK2FormatStatus::UnsupportedGraph;
		Result.Message = TEXT("The semantic formatter supports K2 graphs whose selected non-comment nodes are UK2Nodes.");
		return Result;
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
		return Result;
	}

	TSet<UEdGraphNode*> OriginalSelection;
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

	// Treat generated reroutes as presentation artifacts only after validating the complete maximal
	// chain, its ordinal metadata, exact one-to-one topology, real endpoint directions, and stable
	// logical-edge identity. A stale/copied/malformed marker remains an ordinary K2 knot.
	TSet<FString> GeneratedRouteKeySet;
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (!FK2RerouteRouter::IsGeneratedRerouteNode(GraphNode)) { continue; }
		FString LogicalEdgeKey;
		if (FK2RerouteRouter::TryGetGeneratedRouteKey(GraphNode, LogicalEdgeKey))
		{
			GeneratedRouteKeySet.Add(MoveTemp(LogicalEdgeKey));
		}
		else
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored malformed generated reroute marker on '%s'."), *GraphNode->GetName())
			);
		}
	}
	TArray<FString> GeneratedRouteKeys = GeneratedRouteKeySet.Array();
	GeneratedRouteKeys.Sort();
	TMap<FString, FValidatedGeneratedRoute> ValidatedGeneratedRoutes;
	TSet<UEdGraphNode*> ValidatedGeneratedKnots;
	for (const FString& LogicalEdgeKey : GeneratedRouteKeys)
	{
		FValidatedGeneratedRoute CandidateRoute;
		if (!FK2RerouteRouter::FindGeneratedRoute(Graph, LogicalEdgeKey, CandidateRoute.Knots, CandidateRoute.Waypoints))
		{
			Result.Diagnostics.Add(FString::Printf(TEXT("Ignored malformed generated reroute chain '%s'."), *LogicalEdgeKey));
			continue;
		}

		const UK2Node_Knot* FirstKnot = Cast<UK2Node_Knot>(CandidateRoute.Knots[0]);
		const UK2Node_Knot* LastKnot = Cast<UK2Node_Knot>(CandidateRoute.Knots.Last());
		if (FirstKnot == nullptr || LastKnot == nullptr)
		{
			Result.Diagnostics.Add(FString::Printf(TEXT("Ignored non-knot generated reroute chain '%s'."), *LogicalEdgeKey));
			continue;
		}
		const UEdGraphPin* FirstInput = FirstKnot->GetInputPin();
		const UEdGraphPin* LastOutput = LastKnot->GetOutputPin();
		CandidateRoute.OutputPin = FirstInput != nullptr && FirstInput->LinkedTo.Num() == 1 ? FirstInput->LinkedTo[0]
																							: nullptr;
		CandidateRoute.InputPin = LastOutput != nullptr && LastOutput->LinkedTo.Num() == 1 ? LastOutput->LinkedTo[0]
																						   : nullptr;
		UEdGraphNode* OutputNode =
			CandidateRoute.OutputPin != nullptr ? CandidateRoute.OutputPin->GetOwningNodeUnchecked() : nullptr;
		UEdGraphNode* InputNode = CandidateRoute.InputPin != nullptr ? CandidateRoute.InputPin->GetOwningNodeUnchecked()
																	 : nullptr;
		FAdapterEdgeRecord CandidateEdge;
		CandidateEdge.OutputPin = CandidateRoute.OutputPin;
		CandidateEdge.InputPin = CandidateRoute.InputPin;
		const bool bValidEndpoints = OutputNode != nullptr && InputNode != nullptr
								  && CandidateRoute.OutputPin->Direction == EGPD_Output
								  && CandidateRoute.InputPin->Direction == EGPD_Input
								  && !FK2RerouteRouter::IsGeneratedRerouteNode(OutputNode)
								  && !FK2RerouteRouter::IsGeneratedRerouteNode(InputNode);
		if (!bValidEndpoints || !IsGeneratedRouteTopologyValid(CandidateEdge, CandidateRoute.Knots))
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored topologically invalid generated reroute chain '%s'."), *LogicalEdgeKey)
			);
			continue;
		}

		const int32 OutputPinIndex = FindNodePinIndex(*OutputNode, *CandidateRoute.OutputPin);
		const int32 InputPinIndex = FindNodePinIndex(*InputNode, *CandidateRoute.InputPin);
		const bool bExecution = IsExecutionPin(*CandidateRoute.OutputPin);
		const bool bMatchingKinds = bExecution == IsExecutionPin(*CandidateRoute.InputPin);
		if (OutputPinIndex == INDEX_NONE || InputPinIndex == INDEX_NONE || !bMatchingKinds)
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored generated reroute chain with invalid endpoints '%s'."), *LogicalEdgeKey)
			);
			continue;
		}
		const FString ExpectedKey = FString::Printf(
			TEXT("%s:%s/%s->%s/%s"),
			bExecution ? TEXT("E") : TEXT("D"),
			*MakeStableNodeKey(Graph, *OutputNode),
			*MakeStablePinKey(*CandidateRoute.OutputPin, OutputPinIndex),
			*MakeStableNodeKey(Graph, *InputNode),
			*MakeStablePinKey(*CandidateRoute.InputPin, InputPinIndex)
		);
		const FString LegacyExpectedKey = FString::Printf(
			TEXT("%s:%s/%s->%s/%s"),
			bExecution ? TEXT("E") : TEXT("D"),
			*MakeLegacyStableNodeKey(Graph, *OutputNode),
			*MakeLegacyStablePinKey(*CandidateRoute.OutputPin, OutputPinIndex),
			*MakeLegacyStableNodeKey(Graph, *InputNode),
			*MakeLegacyStablePinKey(*CandidateRoute.InputPin, InputPinIndex)
		);
		if (ExpectedKey != LogicalEdgeKey && LegacyExpectedKey != LogicalEdgeKey)
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored generated reroute chain with stale identity '%s'."), *LogicalEdgeKey)
			);
			continue;
		}

		for (UEdGraphNode* Knot : CandidateRoute.Knots)
		{
			ValidatedGeneratedKnots.Add(Knot);
		}
		// Normalize legacy metadata to the deterministic key in memory. Existing knots remain
		// untouched; if the route is ever rebuilt, the router writes the new identity.
		ValidatedGeneratedRoutes.Add(ExpectedKey, MoveTemp(CandidateRoute));
	}

	TArray<FAdapterNodeRecord> NodeRecords;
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
		return Result;
	}

	K2Layout::FGraphSnapshot LayoutSnapshot;
	LayoutSnapshot.Nodes.Reserve(NodeRecords.Num());
	TMap<const UEdGraphNode*, int32> NodeRecordIndices;
	TMap<const UEdGraphPin*, FAdapterPinRecord> PinRecords;
	TMap<FString, UEdGraphNode*> NodesByKey;
	for (int32 NodeIndex = 0; NodeIndex < NodeRecords.Num(); ++NodeIndex)
	{
		const FAdapterNodeRecord& AdapterNode = NodeRecords[NodeIndex];
		NodeRecordIndices.Add(AdapterNode.Node, NodeIndex);
		NodesByKey.Add(AdapterNode.Key, AdapterNode.Node);

		K2Layout::FNodeSnapshot& LayoutNode = LayoutSnapshot.Nodes.AddDefaulted_GetRef();
		LayoutNode.Key = K2Layout::FNodeKey(AdapterNode.Key);
		LayoutNode.Size = AdapterNode.Size;
		LayoutNode.OriginalPosition = AdapterNode.OriginalPosition;
		LayoutNode.bHasOriginalPosition = true;
		const UK2Node* K2Node = CastChecked<UK2Node>(AdapterNode.Node);
		bool bHasExecutionPin = false;
		bool bHasLinkedExecutionPin = false;
		bool bHasLinkedDataOutput = false;
		for (const UEdGraphPin* Pin : AdapterNode.Node->Pins)
		{
			if (Pin == nullptr) { continue; }
			const bool bExecution = IsExecutionPin(*Pin);
			bHasExecutionPin |= bExecution;
			bHasLinkedExecutionPin |= bExecution && !Pin->LinkedTo.IsEmpty();
			bHasLinkedDataOutput |= !bExecution && Pin->Direction == EGPD_Output && !Pin->LinkedTo.IsEmpty();
		}
		// UK2Node_Knot reports itself pure even after wildcard propagation turns it into an exec reroute.
		// Treating that case as a pure provider makes the layout core reject a graph it routed itself.
		// A node with no exec wire whose values are read is laid out as an input provider. UK2Node::IsNodePure is
		// false by default, so this also covers exec-less nodes such as pure macro instances.
		const bool bUnwiredExecProvider = !bHasLinkedExecutionPin && bHasLinkedDataOutput
									   && !AdapterNode.Node->IsA<UK2Node_Knot>()
									   && Style.LayoutMode != EGraphFormatterK2LayoutMode::PreserveHumanLayout;
		LayoutNode.bIsPure = (K2Node->IsNodePure() && !bHasExecutionPin) || bUnwiredExecProvider;
		const bool bMayRootSubsection = !AdapterNode.Node->Pins.ContainsByPredicate(
			[](const UEdGraphPin* Pin)
			{
				return Pin != nullptr && Pin->Direction == EGPD_Input && IsExecutionPin(*Pin) && !Pin->LinkedTo.IsEmpty();
			}
		);
		if (bMayRootSubsection && (Style.bLifecycleSubsectionOrder || !LayoutNode.bIsPure))
		{
			const FEntryIdentity Entry = ClassifyEntry(*K2Node, Graph);
			LayoutNode.EntryName = Entry.Name;
			if (Style.bLifecycleSubsectionOrder)
			{
				LayoutNode.SubsectionPriority = Style.ResolveEntryPriority(Entry.Kind, Entry.Name);
			}
		}
		LayoutNode.Ports.Reserve(AdapterNode.Node->Pins.Num());

		int32 InputOrdinal = 0;
		int32 OutputOrdinal = 0;
		int32 ExecutionInputOrdinal = 0;
		int32 ExecutionOutputOrdinal = 0;
		for (int32 PinOrdinal = 0; PinOrdinal < AdapterNode.Node->Pins.Num(); ++PinOrdinal)
		{
			UEdGraphPin* Pin = AdapterNode.Node->Pins[PinOrdinal];
			if (Pin == nullptr || (Pin->Direction != EGPD_Input && Pin->Direction != EGPD_Output)) { continue; }

			const bool bInput = Pin->Direction == EGPD_Input;
			const bool bExecution = IsExecutionPin(*Pin);
			const int32 DirectionOrdinal = bInput ? InputOrdinal++ : OutputOrdinal++;
			int32 KindOrdinal = DirectionOrdinal;
			if (bExecution) { KindOrdinal = bInput ? ExecutionInputOrdinal++ : ExecutionOutputOrdinal++; }

			FAdapterPinRecord PinRecord;
			PinRecord.Key = MakeStablePinKey(*Pin, PinOrdinal);
			PinRecord.Offset = ResolvePinOffset(*Pin, Geometry, AdapterNode.Size, DirectionOrdinal);
			PinRecord.SemanticOrder = DirectionOrdinal;
			PinRecord.KindOrder = KindOrdinal;
			PinRecord.bExecution = bExecution;
			PinRecord.bPreferredExecutionPort = IsSpineExecutionPin(*Pin);
			PinRecords.Add(Pin, PinRecord);

			K2Layout::FPortSnapshot& LayoutPort = LayoutNode.Ports.AddDefaulted_GetRef();
			LayoutPort.Key = K2Layout::FPortKey(PinRecord.Key);
			LayoutPort.Direction = bInput ? K2Layout::EPortDirection::Input : K2Layout::EPortDirection::Output;
			LayoutPort.Kind = bExecution ? K2Layout::EPortKind::Execution : K2Layout::EPortKind::Data;
			LayoutPort.Offset = PinRecord.Offset;
			LayoutPort.SemanticOrder = PinRecord.SemanticOrder;
			LayoutPort.bPreferredExecutionPort = PinRecord.bPreferredExecutionPort;
			LayoutPort.bSelfTarget = bInput && !bExecution && Pin->PinName == UEdGraphSchema_K2::PN_Self;
			LayoutPort.bDelegate = !bExecution && Pin->PinType.PinCategory == UEdGraphSchema_K2::PC_Delegate;
		}
	}

	// Comment membership is a layout input (Docs/FORMATTING_STYLES.md): Reflow reads the subsections
	// of one comment consecutively. Same membership the C1 report uses.
	{
		TArray<const UEdGraphNode_Comment*> GroupComments;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get()))
			{
				GroupComments.Add(Comment);
			}
		}
		GroupComments.Sort([&Graph](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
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

	struct FPendingLogicalLink
	{
		UEdGraphPin* Pin = nullptr;
		bool bThroughGeneratedRoute = false;
	};

	// Generated reroutes are presentation artifacts. Collapse every tagged knot chain back to its
	// real endpoint pair for semantic layout, so a second Format + Route pass sees the same graph as
	// the first pass rather than treating its own knots as new ranks/components.
	const auto ResolveLogicalInputs = [&ValidatedGeneratedKnots](UEdGraphPin& OutputPin)
	{
		TArray<FPendingLogicalLink> Pending;
		Pending.Reserve(OutputPin.LinkedTo.Num());
		for (UEdGraphPin* LinkedPin : OutputPin.LinkedTo)
		{
			Pending.Add({ LinkedPin, false });
		}

		TSet<const UEdGraphPin*> VisitedPins;
		TMap<UEdGraphPin*, bool> ResolvedInputs;
		for (int32 PendingIndex = 0; PendingIndex < Pending.Num(); ++PendingIndex)
		{
			const FPendingLogicalLink Current = Pending[PendingIndex];
			if (Current.Pin == nullptr || VisitedPins.Contains(Current.Pin)) { continue; }
			VisitedPins.Add(Current.Pin);

			UEdGraphNode* OwningNode = Current.Pin->GetOwningNodeUnchecked();
			if (ValidatedGeneratedKnots.Contains(OwningNode))
			{
				const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(OwningNode);
				if (Knot != nullptr)
				{
					if (UEdGraphPin* KnotOutput = Knot->GetOutputPin())
					{
						for (UEdGraphPin* LinkedPin : KnotOutput->LinkedTo)
						{
							Pending.Add({ LinkedPin, true });
						}
					}
				}
				continue;
			}

			if (Current.Pin->Direction != EGPD_Input) { continue; }
			if (bool* ExistingPath = ResolvedInputs.Find(Current.Pin))
			{
				// Prefer a real direct link if malformed topology exposes both a direct and routed path.
				*ExistingPath = *ExistingPath && Current.bThroughGeneratedRoute;
			}
			else
			{
				ResolvedInputs.Add(Current.Pin, Current.bThroughGeneratedRoute);
			}
		}
		return ResolvedInputs;
	};

	TArray<FAdapterEdgeRecord> EdgeRecords;
	for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
	{
		for (UEdGraphPin* OutputPin : AdapterNode.Node->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			const FAdapterPinRecord* OutputPinRecord = PinRecords.Find(OutputPin);
			if (OutputPinRecord == nullptr) { continue; }

			const TMap<UEdGraphPin*, bool> LogicalInputs = ResolveLogicalInputs(*OutputPin);
			for (const TPair<UEdGraphPin*, bool>& LogicalInput : LogicalInputs)
			{
				UEdGraphPin* InputPin = LogicalInput.Key;
				if (InputPin == nullptr || InputPin->Direction != EGPD_Input) { continue; }
				UEdGraphNode* InputNode = InputPin->GetOwningNodeUnchecked();
				const int32* InputNodeIndex = NodeRecordIndices.Find(InputNode);
				const FAdapterPinRecord* InputPinRecord = PinRecords.Find(InputPin);
				if (InputNodeIndex == nullptr || InputPinRecord == nullptr) { continue; }

				if (OutputPinRecord->bExecution != InputPinRecord->bExecution)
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

				const FAdapterNodeRecord& InputAdapterNode = NodeRecords[*InputNodeIndex];
				FAdapterEdgeRecord& Edge = EdgeRecords.AddDefaulted_GetRef();
				Edge.OutputPin = OutputPin;
				Edge.InputPin = InputPin;
				Edge.bExecution = OutputPinRecord->bExecution;
				Edge.bExistingGeneratedRoute = LogicalInput.Value;
				Edge.BranchOrder = Edge.bExecution ? OutputPinRecord->KindOrder : INDEX_NONE;
				Edge.bPreferredAlignment = Edge.bExecution && OutputPinRecord->bPreferredExecutionPort
										&& InputPinRecord->bPreferredExecutionPort;
				Edge.Key = FString::Printf(
					TEXT("%s:%s/%s->%s/%s"),
					Edge.bExecution ? TEXT("E") : TEXT("D"),
					*AdapterNode.Key,
					*OutputPinRecord->Key,
					*InputAdapterNode.Key,
					*InputPinRecord->Key
				);
			}
		}
	}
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
		}
	}

	// Document: the layout core sees a plain authored data reroute chain as one edge from its real
	// source to its reader, and the knots go on a lane after the layout settles
	// (PlaceAuthoredLaneChains). A chain from a stacked input source is left to the core: that source
	// moves under its reader, where a lane has nothing to route around. Tidy keeps authored channels.
	TArray<FAuthoredLaneChain> AuthoredLaneChains;
	TSet<const UEdGraphNode*> AuthoredLaneKnots;
	TMap<const UEdGraphNode*, int32> AuthoredLaneChainByHead;
	if (Style.LayoutMode != EGraphFormatterK2LayoutMode::PreserveHumanLayout)
	{
		for (const FAdapterEdgeRecord& Edge : EdgeRecords)
		{
			UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* Head = Edge.InputPin->GetOwningNodeUnchecked();
			if (Edge.bExecution || Edge.bExistingGeneratedRoute || Source == nullptr || Head == nullptr
				|| Source->IsA<UK2Node_Knot>() || !Head->IsA<UK2Node_Knot>() || IsStackedInputSource(*Source))
			{
				continue;
			}
			FAuthoredLaneChain Chain;
			Chain.OutputPin = Edge.OutputPin;
			UEdGraphNode* Current = Head;
			bool bValid = true;
			while (bValid && Chain.InputPin == nullptr)
			{
				const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Current);
				const UEdGraphPin* KnotInput = Knot != nullptr ? Knot->GetInputPin() : nullptr;
				const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
				bValid = KnotInput != nullptr && KnotOutput != nullptr && NodeRecordIndices.Contains(Current)
					  && !AuthoredLaneKnots.Contains(Current) && !Chain.Knots.Contains(Current)
					  && KnotInput->LinkedTo.Num() == 1 && KnotOutput->LinkedTo.Num() == 1
					  && !IsExecutionPin(*KnotInput) && KnotOutput->LinkedTo[0] != nullptr
					  && KnotOutput->LinkedTo[0]->GetOwningNodeUnchecked() != nullptr;
				if (!bValid) { break; }
				Chain.Knots.Add(Current);
				UEdGraphPin* Next = KnotOutput->LinkedTo[0];
				UEdGraphNode* NextNode = Next->GetOwningNodeUnchecked();
				if (NextNode->IsA<UK2Node_Knot>()) { Current = NextNode; }
				else
				{
					Chain.InputPin = Next;
				}
			}
			const UEdGraphNode* Reader = Chain.InputPin != nullptr ? Chain.InputPin->GetOwningNodeUnchecked() : nullptr;
			const int32* ReaderIndex = Reader != nullptr ? NodeRecordIndices.Find(Reader) : nullptr;
			const FAdapterPinRecord* ReaderPin = Chain.InputPin != nullptr ? PinRecords.Find(Chain.InputPin) : nullptr;
			const FAdapterPinRecord* SourcePin = PinRecords.Find(Chain.OutputPin);
			if (!bValid || ReaderIndex == nullptr || ReaderPin == nullptr || SourcePin == nullptr || ReaderPin->bExecution)
			{
				continue;
			}
			Chain.Key = FString::Printf(
				TEXT("D:%s/%s->%s/%s"),
				*NodeRecords[*NodeRecordIndices.Find(Source)].Key,
				*SourcePin->Key,
				*NodeRecords[*ReaderIndex].Key,
				*ReaderPin->Key
			);
			AuthoredLaneChainByHead.Add(Head, AuthoredLaneChains.Num());
			for (const UEdGraphNode* Knot : Chain.Knots)
			{
				AuthoredLaneKnots.Add(Knot);
			}
			AuthoredLaneChains.Add(MoveTemp(Chain));
		}
		const auto IsLaneKnotKey = [&NodesByKey, &AuthoredLaneKnots](const FString& Key)
		{
			UEdGraphNode* const* Node = NodesByKey.Find(Key);
			return Node != nullptr && AuthoredLaneKnots.Contains(*Node);
		};
		LayoutSnapshot.Nodes.RemoveAll([&IsLaneKnotKey](const K2Layout::FNodeSnapshot& Node)
									   { return IsLaneKnotKey(Node.Key.Value); });
		for (K2Layout::FCommentGroupSnapshot& Group : LayoutSnapshot.CommentGroups)
		{
			Group.Members.RemoveAll([&IsLaneKnotKey](const K2Layout::FNodeKey& Member)
									{ return IsLaneKnotKey(Member.Value); });
		}
		LayoutSnapshot.CommentGroups.RemoveAll([](const K2Layout::FCommentGroupSnapshot& Group)
											   { return Group.Members.Num() < 2; });
	}

	// Document (owner, 2026-12-01): an authored exec reroute takes no column. An exec output links one
	// input, so every exec knot leads to one reader; the core sees each wire into the knots as a wire
	// to that reader, and the knots are placed after the layout (column alignment, then knot nets).
	TMap<const UEdGraphNode*, UEdGraphPin*> AuthoredExecKnotReaders;
	if (Style.LayoutMode != EGraphFormatterK2LayoutMode::PreserveHumanLayout)
	{
		for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
		{
			const UK2Node_Knot* First = Cast<UK2Node_Knot>(AdapterNode.Node);
			if (First == nullptr || ValidatedGeneratedKnots.Contains(First) || First->GetInputPin() == nullptr
				|| !IsExecutionPin(*First->GetInputPin()))
			{
				continue;
			}
			TArray<const UEdGraphNode*> Path;
			const UEdGraphNode* Current = First;
			UEdGraphPin* Reader = nullptr;
			while (Reader == nullptr)
			{
				const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Current);
				const UEdGraphPin* KnotOutput = Knot != nullptr ? Knot->GetOutputPin() : nullptr;
				if (Knot == nullptr || KnotOutput == nullptr || KnotOutput->LinkedTo.Num() != 1
					|| KnotOutput->LinkedTo[0] == nullptr || Path.Contains(Knot)
					|| ValidatedGeneratedKnots.Contains(Knot) || !NodeRecordIndices.Contains(Knot))
				{
					break;
				}
				Path.Add(Knot);
				UEdGraphPin* Next = KnotOutput->LinkedTo[0];
				const UEdGraphNode* NextNode = Next->GetOwningNodeUnchecked();
				if (NextNode != nullptr && NextNode->IsA<UK2Node_Knot>()) { Current = NextNode; }
				else if (NextNode != nullptr && NodeRecordIndices.Contains(NextNode) && PinRecords.Contains(Next))
				{
					Reader = Next;
				}
				else
				{
					break;
				}
			}
			if (Reader != nullptr) { AuthoredExecKnotReaders.Add(First, Reader); }
		}
		const auto IsExecKnotKey = [&NodesByKey, &AuthoredExecKnotReaders](const FString& Key)
		{
			UEdGraphNode* const* Node = NodesByKey.Find(Key);
			return Node != nullptr && AuthoredExecKnotReaders.Contains(*Node);
		};
		LayoutSnapshot.Nodes.RemoveAll([&IsExecKnotKey](const K2Layout::FNodeSnapshot& Node)
									   { return IsExecKnotKey(Node.Key.Value); });
		for (K2Layout::FCommentGroupSnapshot& Group : LayoutSnapshot.CommentGroups)
		{
			Group.Members.RemoveAll([&IsExecKnotKey](const K2Layout::FNodeKey& Member)
									{ return IsExecKnotKey(Member.Value); });
		}
		LayoutSnapshot.CommentGroups.RemoveAll([](const K2Layout::FCommentGroupSnapshot& Group)
											   { return Group.Members.Num() < 2; });
	}

	TSet<FString> LogicalExecutionKeys;
	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
		const UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
		if (AuthoredLaneKnots.Contains(OutputNode) || AuthoredExecKnotReaders.Contains(OutputNode)) { continue; }
		const UEdGraphPin* LogicalInputPin = Edge.InputPin;
		const FString* LogicalKey = &Edge.Key;
		if (const int32* ChainIndex = AuthoredLaneChainByHead.Find(InputNode))
		{
			LogicalInputPin = AuthoredLaneChains[*ChainIndex].InputPin;
			LogicalKey = &AuthoredLaneChains[*ChainIndex].Key;
			InputNode = LogicalInputPin->GetOwningNodeUnchecked();
		}
		FString ExecKnotKey;
		if (UEdGraphPin* const* Reader = AuthoredExecKnotReaders.Find(InputNode))
		{
			LogicalInputPin = *Reader;
			InputNode = LogicalInputPin->GetOwningNodeUnchecked();
			ExecKnotKey = FString::Printf(
				TEXT("E:%s/%s->%s/%s"),
				*NodeRecords[*NodeRecordIndices.Find(OutputNode)].Key,
				*PinRecords.FindChecked(Edge.OutputPin).Key,
				*NodeRecords[*NodeRecordIndices.Find(InputNode)].Key,
				*PinRecords.FindChecked(LogicalInputPin).Key
			);
			if (LogicalExecutionKeys.Contains(ExecKnotKey)) { continue; }
			LogicalKey = &ExecKnotKey;
		}
		if (Edge.bExecution) { LogicalExecutionKeys.Add(*LogicalKey); }
		const FAdapterNodeRecord& OutputAdapterNode = NodeRecords[*NodeRecordIndices.Find(OutputNode)];
		const FAdapterNodeRecord& InputAdapterNode = NodeRecords[*NodeRecordIndices.Find(InputNode)];
		const FAdapterPinRecord& OutputPinRecord = *PinRecords.Find(Edge.OutputPin);
		const FAdapterPinRecord& InputPinRecord = *PinRecords.Find(LogicalInputPin);

		if (Edge.bExecution)
		{
			K2Layout::FExecutionEdgeSnapshot& LayoutEdge = LayoutSnapshot.ExecutionEdges.AddDefaulted_GetRef();
			LayoutEdge.Key = K2Layout::FEdgeKey(*LogicalKey);
			LayoutEdge.Source.Node = K2Layout::FNodeKey(OutputAdapterNode.Key);
			LayoutEdge.Source.Port = K2Layout::FPortKey(OutputPinRecord.Key);
			LayoutEdge.Target.Node = K2Layout::FNodeKey(InputAdapterNode.Key);
			LayoutEdge.Target.Port = K2Layout::FPortKey(InputPinRecord.Key);
			LayoutEdge.BranchOrder = Edge.BranchOrder;
			LayoutEdge.bPreferredAlignment = ExecKnotKey.IsEmpty() ? Edge.bPreferredAlignment
																   : OutputPinRecord.bPreferredExecutionPort
																		 && InputPinRecord.bPreferredExecutionPort;
		}
		else
		{
			K2Layout::FDataEdgeSnapshot& LayoutEdge = LayoutSnapshot.DataEdges.AddDefaulted_GetRef();
			LayoutEdge.Key = K2Layout::FEdgeKey(*LogicalKey);
			LayoutEdge.Source.Node = K2Layout::FNodeKey(OutputAdapterNode.Key);
			LayoutEdge.Source.Port = K2Layout::FPortKey(OutputPinRecord.Key);
			LayoutEdge.Target.Node = K2Layout::FNodeKey(InputAdapterNode.Key);
			LayoutEdge.Target.Port = K2Layout::FPortKey(InputPinRecord.Key);
		}
	}

	// Semantic layout edges and rendered physical wires are deliberately separate collections.
	// Rebuild the readability field from the graph's direct pin links below instead of copying the
	// logical layout edges: the latter collapse formatter-owned reroute chains and reject malformed
	// exec/data links, either of which can hide a wire that Slate still renders. Validated generated
	// routes are added once as logical polylines after the direct-link pass.
	TArray<FAdapterEdgeRecord> ReadabilityEdgeRecords;
	TSet<FString> ReadabilityEdgeKeys;
	TMap<UEdGraphNode*, FVector2D> StationaryReadabilityPositions;
	const auto EnsurePinRecord = [&Geometry, &PinRecords](UEdGraphPin& RequiredPin) -> const FAdapterPinRecord*
	{
		if (const FAdapterPinRecord* Existing = PinRecords.Find(&RequiredPin)) { return Existing; }
		UEdGraphNode* Node = RequiredPin.GetOwningNodeUnchecked();
		if (Node == nullptr) { return nullptr; }

		const FVector2D NodeSize = ResolveNodeSize(*Node, Geometry);
		int32 InputOrdinal = 0;
		int32 OutputOrdinal = 0;
		int32 ExecutionInputOrdinal = 0;
		int32 ExecutionOutputOrdinal = 0;
		for (int32 PinOrdinal = 0; PinOrdinal < Node->Pins.Num(); ++PinOrdinal)
		{
			UEdGraphPin* Pin = Node->Pins[PinOrdinal];
			if (Pin == nullptr || (Pin->Direction != EGPD_Input && Pin->Direction != EGPD_Output)) { continue; }
			const bool bInput = Pin->Direction == EGPD_Input;
			const bool bExecution = IsExecutionPin(*Pin);
			const int32 DirectionOrdinal = bInput ? InputOrdinal++ : OutputOrdinal++;
			int32 KindOrdinal = DirectionOrdinal;
			if (bExecution) { KindOrdinal = bInput ? ExecutionInputOrdinal++ : ExecutionOutputOrdinal++; }
			if (Pin != &RequiredPin) { continue; }

			FAdapterPinRecord Record;
			Record.Key = MakeStablePinKey(*Pin, PinOrdinal);
			Record.Offset = ResolvePinOffset(*Pin, Geometry, NodeSize, DirectionOrdinal);
			Record.SemanticOrder = DirectionOrdinal;
			Record.KindOrder = KindOrdinal;
			Record.bExecution = bExecution;
			Record.bPreferredExecutionPort = IsSpineExecutionPin(*Pin);
			PinRecords.Add(Pin, MoveTemp(Record));
			return PinRecords.Find(Pin);
		}
		return nullptr;
	};

	for (const FAdapterNodeRecord& ScopeNode : NodeRecords)
	{
		for (UEdGraphPin* ScopePin : ScopeNode.Node->Pins)
		{
			if (ScopePin == nullptr || (ScopePin->Direction != EGPD_Input && ScopePin->Direction != EGPD_Output))
			{
				continue;
			}
			for (UEdGraphPin* LinkedPin : ScopePin->LinkedTo)
			{
				UEdGraphNode* OutsideNode = LinkedPin != nullptr ? LinkedPin->GetOwningNodeUnchecked() : nullptr;
				if (OutsideNode == nullptr || OutsideNode->GetGraph() != &Graph
					|| NodeRecordIndices.Contains(OutsideNode) || ValidatedGeneratedKnots.Contains(OutsideNode))
				{
					continue;
				}
				UEdGraphPin* OutputPin = ScopePin->Direction == EGPD_Output ? ScopePin : LinkedPin;
				UEdGraphPin* InputPin = ScopePin->Direction == EGPD_Input ? ScopePin : LinkedPin;
				if (OutputPin == nullptr || InputPin == nullptr || OutputPin->Direction != EGPD_Output
					|| InputPin->Direction != EGPD_Input)
				{
					continue;
				}
				if (EnsurePinRecord(*OutputPin) == nullptr || EnsurePinRecord(*InputPin) == nullptr) { continue; }
				// Reacquire both pointers after insertion because TMap growth may relocate values.
				const FAdapterPinRecord* OutputRecord = PinRecords.Find(OutputPin);
				const FAdapterPinRecord* InputRecord = PinRecords.Find(InputPin);
				if (OutputRecord == nullptr || InputRecord == nullptr || OutputRecord->bExecution != InputRecord->bExecution)
				{
					continue;
				}

				FAdapterEdgeRecord BoundaryEdge;
				BoundaryEdge.OutputPin = OutputPin;
				BoundaryEdge.InputPin = InputPin;
				BoundaryEdge.bExecution = OutputRecord->bExecution;
				BoundaryEdge.BranchOrder = BoundaryEdge.bExecution ? OutputRecord->KindOrder : INDEX_NONE;
				// Every execution link crossing an explicit-selection boundary is fixed context.
				// Preserve an authored straight boundary segment even when it is not a primary branch pin.
				BoundaryEdge.bPreferredAlignment = BoundaryEdge.bExecution;
				BoundaryEdge.Key = FString::Printf(
					TEXT("%s:%s/%s->%s/%s"),
					BoundaryEdge.bExecution ? TEXT("E") : TEXT("D"),
					*MakeStableNodeKey(Graph, *OutputPin->GetOwningNodeUnchecked()),
					*OutputRecord->Key,
					*MakeStableNodeKey(Graph, *InputPin->GetOwningNodeUnchecked()),
					*InputRecord->Key
				);
				if (ReadabilityEdgeKeys.Contains(BoundaryEdge.Key)) { continue; }
				ReadabilityEdgeKeys.Add(BoundaryEdge.Key);
				ReadabilityEdgeRecords.Add(MoveTemp(BoundaryEdge));
				StationaryReadabilityPositions.Add(
					OutsideNode,
					FVector2D(static_cast<double>(OutsideNode->NodePosX), static_cast<double>(OutsideNode->NodePosY))
				);
			}
		}
	}
	// A partial selection can also move beneath a completely stationary outside-to-outside wire.
	// Include every remaining direct logical edge in the graph-wide readability field. Validated
	// formatter knots are collapsed separately below; user-authored knots remain ordinary nodes.
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* OutputNode = GraphNodePointer.Get();
		if (OutputNode == nullptr || OutputNode->IsA<UEdGraphNode_Comment>()
			|| ValidatedGeneratedKnots.Contains(OutputNode))
		{
			continue;
		}
		for (UEdGraphPin* OutputPin : OutputNode->Pins)
		{
			if (OutputPin == nullptr || OutputPin->Direction != EGPD_Output) { continue; }
			for (UEdGraphPin* InputPin : OutputPin->LinkedTo)
			{
				UEdGraphNode* InputNode = InputPin != nullptr ? InputPin->GetOwningNodeUnchecked() : nullptr;
				if (InputPin == nullptr || InputPin->Direction != EGPD_Input || InputNode == nullptr
					|| InputNode->GetGraph() != &Graph || InputNode->IsA<UEdGraphNode_Comment>()
					|| ValidatedGeneratedKnots.Contains(InputNode))
				{
					continue;
				}
				if (EnsurePinRecord(*OutputPin) == nullptr || EnsurePinRecord(*InputPin) == nullptr) { continue; }
				const FAdapterPinRecord* OutputRecord = PinRecords.Find(OutputPin);
				const FAdapterPinRecord* InputRecord = PinRecords.Find(InputPin);
				if (OutputRecord == nullptr || InputRecord == nullptr) { continue; }
				// Even malformed or incompletely propagated wildcard links still render as physical
				// wires in Slate. Semantic layout excludes an exec/data mismatch above, but the
				// graph-wide safety field must retain it so a node cannot be moved underneath a wire
				// merely because its endpoint pin categories disagree. Only two exec endpoints make
				// an execution edge; every other physical link is conservatively measured as data.
				const bool bPhysicalExecutionEdge = OutputRecord->bExecution && InputRecord->bExecution;

				const FString EdgeKey = FString::Printf(
					TEXT("%s:%s/%s->%s/%s"),
					bPhysicalExecutionEdge ? TEXT("E") : TEXT("D"),
					*MakeStableNodeKey(Graph, *OutputNode),
					*OutputRecord->Key,
					*MakeStableNodeKey(Graph, *InputNode),
					*InputRecord->Key
				);
				if (ReadabilityEdgeKeys.Contains(EdgeKey)) { continue; }

				FAdapterEdgeRecord& ReadabilityEdge = ReadabilityEdgeRecords.AddDefaulted_GetRef();
				ReadabilityEdge.OutputPin = OutputPin;
				ReadabilityEdge.InputPin = InputPin;
				ReadabilityEdge.Key = EdgeKey;
				ReadabilityEdge.bExecution = bPhysicalExecutionEdge;
				ReadabilityEdge.BranchOrder = ReadabilityEdge.bExecution ? OutputRecord->KindOrder : INDEX_NONE;
				ReadabilityEdge.bPreferredAlignment = ReadabilityEdge.bExecution && OutputRecord->bPreferredExecutionPort
												   && InputRecord->bPreferredExecutionPort;
				ReadabilityEdgeKeys.Add(EdgeKey);
			}
		}
	}
	for (const TPair<FString, FValidatedGeneratedRoute>& RoutePair : ValidatedGeneratedRoutes)
	{
		const FValidatedGeneratedRoute& Route = RoutePair.Value;
		UEdGraphNode* OutputNode = Route.OutputPin != nullptr ? Route.OutputPin->GetOwningNodeUnchecked() : nullptr;
		UEdGraphNode* InputNode = Route.InputPin != nullptr ? Route.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (OutputNode == nullptr || InputNode == nullptr) { continue; }
		const bool bOutputInScope = NodeRecordIndices.Contains(OutputNode);
		const bool bInputInScope = NodeRecordIndices.Contains(InputNode);
		if (ReadabilityEdgeKeys.Contains(RoutePair.Key)) { continue; }
		if (EnsurePinRecord(*Route.OutputPin) == nullptr || EnsurePinRecord(*Route.InputPin) == nullptr) { continue; }
		const FAdapterPinRecord* OutputRecord = PinRecords.Find(Route.OutputPin);
		const FAdapterPinRecord* InputRecord = PinRecords.Find(Route.InputPin);
		if (OutputRecord == nullptr || InputRecord == nullptr || OutputRecord->bExecution != InputRecord->bExecution)
		{
			continue;
		}

		FAdapterEdgeRecord BoundaryEdge;
		BoundaryEdge.OutputPin = Route.OutputPin;
		BoundaryEdge.InputPin = Route.InputPin;
		BoundaryEdge.Key = RoutePair.Key;
		BoundaryEdge.ExistingGeneratedKnots = Route.Knots;
		BoundaryEdge.ExistingRouteWaypoints = Route.Waypoints;
		BoundaryEdge.bExecution = OutputRecord->bExecution;
		BoundaryEdge.bExistingGeneratedRoute = true;
		BoundaryEdge.BranchOrder = BoundaryEdge.bExecution ? OutputRecord->KindOrder : INDEX_NONE;
		BoundaryEdge.bPreferredAlignment = BoundaryEdge.bExecution;
		ReadabilityEdgeKeys.Add(BoundaryEdge.Key);
		ReadabilityEdgeRecords.Add(MoveTemp(BoundaryEdge));
		if (bOutputInScope != bInputInScope)
		{
			UEdGraphNode* OutsideNode = bOutputInScope ? InputNode : OutputNode;
			StationaryReadabilityPositions.Add(
				OutsideNode,
				FVector2D(static_cast<double>(OutsideNode->NodePosX), static_cast<double>(OutsideNode->NodePosY))
			);
		}
	}

	// Stationary graph nodes still matter to readability: a moved selected wire must not
	// start travelling beneath an unselected node, and selected roots must not cross an
	// unselected event root. Keep this graph-wide view separate from the layout scope.
	TArray<FAdapterNodeRecord> ReadabilityNodeRecords = NodeRecords;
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

	const double GridSize = FMath::Max(1.0, static_cast<double>(SNodePanel::GetSnapGridSize()));
	const double LayoutCellSize = ResolveLayoutCellSize(Settings, GridSize);
	const bool bPreserveHumanLayout = Style.LayoutMode == EGraphFormatterK2LayoutMode::PreserveHumanLayout;
	K2Layout::FLayoutSettings LayoutSettings;
	LayoutSettings.HorizontalSpacing = FMath::Max(
		static_cast<double>(Settings.K2HorizontalSpacing), LayoutCellSize * static_cast<double>(Style.MinimumColumnGapCells)
	);
	LayoutSettings.VerticalSpacing = FMath::Max(static_cast<double>(Settings.K2VerticalSpacing), LayoutCellSize);
	LayoutSettings.BranchSpacing = FMath::Max(static_cast<double>(Settings.K2BranchSpacing), LayoutCellSize);
	const double ProviderGap = LayoutCellSize * static_cast<double>(Style.MinimumProviderGapCells);
	LayoutSettings.PureNodeHorizontalSpacing =
		FMath::Max(static_cast<double>(Settings.K2PureHorizontalSpacing), ProviderGap);
	LayoutSettings.PureNodeVerticalSpacing = FMath::Max(static_cast<double>(Settings.K2PureVerticalSpacing), ProviderGap);
	LayoutSettings.CollisionClearance = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), LayoutCellSize);
	const double ComponentSpacing = FMath::Max(
		static_cast<double>(Settings.K2ComponentSpacing), LayoutCellSize * static_cast<double>(Style.SubsectionGapCells)
	);
	LayoutSettings.ComponentSpacing = FVector2D(ComponentSpacing, ComponentSpacing);
	LayoutSettings.GridSize = FVector2D(GridSize, GridSize);
	LayoutSettings.LayoutCellSize = LayoutCellSize;
	LayoutSettings.OrderingSweeps = Settings.K2OrderingSweeps;
	LayoutSettings.AdjacentSwapPasses = FMath::Clamp(Settings.K2OrderingSweeps / 3, 1, 12);
	LayoutSettings.GridPolicy = Settings.bEnableHybridGridSnap ? K2Layout::EGridPolicy::HybridExecution
															   : K2Layout::EGridPolicy::NodeGrid;
	LayoutSettings.LayoutMode = bPreserveHumanLayout ? K2Layout::ELayoutMode::PreserveAuthored
													 : K2Layout::ELayoutMode::Reflow;
	LayoutSettings.bOrderSubsectionsByLifecycle = Style.bLifecycleSubsectionOrder;
	LayoutSettings.bAlignSubsectionBoundsToCell = Style.bAlignSubsectionBounds;
	LayoutSettings.bStackInputsFromConsumerTop = Style.bStackInputsFromConsumerTop;
	LayoutSettings.BranchSliceGapCells = Style.BranchSliceGapCells;
	LayoutSettings.CommentPadding = static_cast<double>(Settings.K2CommentPadding);
	LayoutSettings.bBranchSlicesClearOverlapOnly = CVarExperimentBranchSlicesClearOverlapOnly.GetValueOnAnyThread() != 0;
	LayoutSettings.bJoinLanesTowardSpine = CVarExperimentJoinLanesTowardSpine.GetValueOnAnyThread() != 0;
	LayoutSettings.bFloatingStartsBesideReader = CVarExperimentFloatingStartsBesideReader.GetValueOnAnyThread() != 0;
	LayoutSettings.bRankLoopBodies = CVarExperimentRankLoopBodies.GetValueOnAnyThread() != 0;
	LayoutSettings.bBranchSlicesMoveTowardSpine = CVarExperimentBranchSlicesMoveTowardSpine.GetValueOnAnyThread() != 0;
	LayoutSettings.DeepInputsGrowLeftMinDepth = FMath::Max(0, CVarExperimentDeepInputsGrowLeft.GetValueOnAnyThread());
	LayoutSettings.ReadersFollowProviders = FMath::Clamp(CVarExperimentReadersFollowProviders.GetValueOnAnyThread(), 0, 2);
	LayoutSettings.bStackFootprintAnchors = CVarExperimentStackFootprintAnchors.GetValueOnAnyThread() != 0;
	LayoutSettings.bBoundEventsFollowBinder = CVarExperimentBoundEventsFollowBinder.GetValueOnAnyThread() != 0;
	LayoutSettings.bSharedInputsAtFork = CVarExperimentSharedInputsAtFork.GetValueOnAnyThread() != 0;
	LayoutSettings.bUnwiredNodesShareRow = CVarExperimentUnwiredNodesShareRow.GetValueOnAnyThread() != 0;
	LayoutSettings.WideInputsGrowLeftMinInputs = FMath::Max(0, CVarExperimentWideInputsGrowLeft.GetValueOnAnyThread());
	LayoutSettings.bLeftInputsAlignToPins = CVarExperimentLeftInputsAlignToPins.GetValueOnAnyThread() != 0;
	LayoutSettings.LeftInputsExtraGapCells = FMath::Max(0, CVarExperimentLeftInputsExtraGapCells.GetValueOnAnyThread());
	LayoutSettings.bColumnEdgeRouteWaypoints = Style.bColumnReroutes;
	LayoutSettings.bShiftSubsectionsForDataFlow = Style.bShiftSubsectionsForDataFlow;
	Result.Diagnostics.Add(
		FString::Printf(
			TEXT("Layout settings: grid=%.0f cell=%.0f column-gap=%.0f provider-gap=%.0f subsection-gap=%.0f (style cells %d/%d/%d)."),
			GridSize,
			LayoutCellSize,
			LayoutSettings.HorizontalSpacing,
			LayoutSettings.PureNodeHorizontalSpacing,
			LayoutSettings.ComponentSpacing.Y,
			Style.MinimumColumnGapCells,
			Style.MinimumProviderGapCells,
			Style.SubsectionGapCells
		)
	);

	K2Layout::FLayoutPlan LayoutPlan = K2Layout::BuildLayout(LayoutSnapshot, LayoutSettings);
	if (Style.bRequireFixedPoint && !bPreserveHumanLayout && !LayoutPlan.HasErrors()
		&& LayoutPlan.Nodes.Num() == LayoutSnapshot.Nodes.Num())
	{
		// BuildLayout is pure, so require the complete canonical style to converge before any
		// UObject state can change. Provider shelves and authored-order tie breaks can otherwise
		// expose a different candidate on the next button press.
		constexpr int32 MaximumFixedPointPasses = 8;
		bool bReachedFixedPoint = false;
		for (int32 Pass = 0; Pass < MaximumFixedPointPasses; ++Pass)
		{
			TMap<FString, FVector2D> CurrentPositionsByKey;
			for (const K2Layout::FPlannedNodePosition& PlannedNode : LayoutPlan.Nodes)
			{
				CurrentPositionsByKey.Add(PlannedNode.Node.Value, PlannedNode.Position);
			}

			K2Layout::FGraphSnapshot RefinedSnapshot = LayoutSnapshot;
			bool bCompleteSnapshot = true;
			for (K2Layout::FNodeSnapshot& Node : RefinedSnapshot.Nodes)
			{
				const FVector2D* Position = CurrentPositionsByKey.Find(Node.Key.Value);
				if (Position == nullptr)
				{
					bCompleteSnapshot = false;
					break;
				}
				Node.OriginalPosition = *Position;
				Node.bHasOriginalPosition = true;
			}
			if (!bCompleteSnapshot) { break; }

			K2Layout::FLayoutPlan RefinedPlan = K2Layout::BuildLayout(RefinedSnapshot, LayoutSettings);
			if (RefinedPlan.HasErrors() || RefinedPlan.Nodes.Num() != LayoutPlan.Nodes.Num()) { break; }

			bool bPositionsChanged = false;
			for (const K2Layout::FPlannedNodePosition& PlannedNode : RefinedPlan.Nodes)
			{
				const FVector2D* PreviousPosition = CurrentPositionsByKey.Find(PlannedNode.Node.Value);
				if (PreviousPosition == nullptr || !PreviousPosition->Equals(PlannedNode.Position, ReadabilityEpsilon))
				{
					bPositionsChanged = true;
					break;
				}
			}
			LayoutSnapshot = MoveTemp(RefinedSnapshot);
			LayoutPlan = MoveTemp(RefinedPlan);
			if (!bPositionsChanged)
			{
				bReachedFixedPoint = true;
				break;
			}
		}
		if (!bReachedFixedPoint)
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("Canonical layout did not reach an in-memory fixed point; no graph state was changed.");
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Layout remained unstable after %d deterministic passes."), MaximumFixedPointPasses)
			);
			return Result;
		}
	}
	for (const K2Layout::FLayoutDiagnostic& Diagnostic : LayoutPlan.Diagnostics)
	{
		Result.Diagnostics.Add(Diagnostic.Message);
	}
	if (LayoutPlan.HasErrors()
		|| LayoutPlan.Nodes.Num() != NodeRecords.Num() - AuthoredLaneKnots.Num() - AuthoredExecKnotReaders.Num())
	{
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT("The deterministic K2 layout core rejected part of the graph; no graph state was changed.");
		return Result;
	}
	TMap<FString, TArray<FVector2D>> ExecutionRouteWaypoints;
	for (const K2Layout::FPlannedEdgeRoute& Route : LayoutPlan.ExecutionRoutes)
	{
		ExecutionRouteWaypoints.Add(Route.Edge.Value, Route.Waypoints);
	}

	FVector2D OriginalTopLeft(DBL_MAX, DBL_MAX);
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		OriginalTopLeft.X = FMath::Min(OriginalTopLeft.X, Node.OriginalPosition.X);
		OriginalTopLeft.Y = FMath::Min(OriginalTopLeft.Y, Node.OriginalPosition.Y);
	}
	if (!bPreserveHumanLayout)
	{
		OriginalTopLeft.X = FMath::GridSnap(OriginalTopLeft.X, LayoutCellSize);
		OriginalTopLeft.Y = FMath::GridSnap(OriginalTopLeft.Y, LayoutCellSize);
	}

	FVector2D PlannedTopLeft(DBL_MAX, DBL_MAX);
	for (const K2Layout::FPlannedNodePosition& PlannedNode : LayoutPlan.Nodes)
	{
		PlannedTopLeft.X = FMath::Min(PlannedTopLeft.X, PlannedNode.Position.X);
		PlannedTopLeft.Y = FMath::Min(PlannedTopLeft.Y, PlannedNode.Position.Y);
	}
	// Preserve mode is already expressed in authored graph coordinates by the core. A second global
	// translation would destroy its per-island anchors. Canonical Reflow treats its first execution
	// root as local (0, 0), then translates that root back to its authored major-grid anchor. This
	// keeps graph starts stable even when provider nodes extend above or left of the first root.
	FVector2D CanonicalAuthoredAnchor = OriginalTopLeft;
	FVector2D CanonicalPlannedAnchor = PlannedTopLeft;
	const FAdapterNodeRecord* FirstRootRecord = nullptr;
	for (const K2Layout::FPlannedNodePosition& PlannedNode : LayoutPlan.Nodes)
	{
		if (PlannedNode.ExecutionRank != 0) { continue; }
		UEdGraphNode* const* Node = NodesByKey.Find(PlannedNode.Node.Value);
		const int32* RecordIndex = Node != nullptr ? NodeRecordIndices.Find(*Node) : nullptr;
		if (RecordIndex == nullptr) { continue; }
		const FAdapterNodeRecord& Record = NodeRecords[*RecordIndex];
		const bool bEarlierRoot = FirstRootRecord == nullptr
							   || Record.OriginalPosition.Y < FirstRootRecord->OriginalPosition.Y
							   || (Record.OriginalPosition.Y == FirstRootRecord->OriginalPosition.Y
								   && (Record.OriginalPosition.X < FirstRootRecord->OriginalPosition.X
									   || (Record.OriginalPosition.X == FirstRootRecord->OriginalPosition.X
										   && Record.Key < FirstRootRecord->Key)));
		if (!bEarlierRoot) { continue; }
		FirstRootRecord = &Record;
		CanonicalAuthoredAnchor = FVector2D{
			FMath::GridSnap(Record.OriginalPosition.X, LayoutCellSize),
			FMath::GridSnap(Record.OriginalPosition.Y, LayoutCellSize),
		};
		CanonicalPlannedAnchor = PlannedNode.Position;
	}
	bool bFormatsWholeGraph = true;
	for (const TObjectPtr<UEdGraphNode>& NodePointer : Graph.Nodes)
	{
		UEdGraphNode* Node = NodePointer.Get();
		if (Node != nullptr && !Node->IsA<UEdGraphNode_Comment>() && !FK2RerouteRouter::IsGeneratedRerouteNode(Node)
			&& !Scope.Contains(Node))
		{
			bFormatsWholeGraph = false;
			break;
		}
	}
	// A whole-graph format under DocumentOrigin keeps the core's (0, 0) document start. A partial
	// selection still returns to its authored anchor because stationary nodes surround it.
	const bool bAnchorAtGraphOrigin = Style.bDocumentOrigin && bFormatsWholeGraph && !bTidyFromDocument;
	const FVector2D AnchorOffset = bPreserveHumanLayout || bAnchorAtGraphOrigin
									 ? FVector2D::ZeroVector
									 : CanonicalAuthoredAnchor - CanonicalPlannedAnchor;
	// Tidy from Document: each subsection moves as one block so its start event stays on the cell nearest its
	// authored place (a subsection without one uses the per-axis median of its nodes' authored offsets).
	// Offsets are whole cells so columns stay on grid. Blocks are placed in authored top-to-bottom order.
	TMap<int32, FVector2D> TidyComponentOffsets;
	TMap<int32, FVector2D> TidyComponentAuthoredTopLeft;
	TMap<int32, FVector2D> TidyComponentStartOffsets;
	TMap<int32, UEdGraphNode*> TidyComponentStarts;
	// Tidy from Document: a node without wires is a block of its own. When the user's comment boxes around it hold
	// nodes of exactly one other block, it joins that block, so it moves with its comment-mates and keeps their box.
	TMap<int32, int32> TidyComponentJoins;
	if (bTidyFromDocument)
	{
		TMap<int32, int32> ComponentSizes;
		TMap<UEdGraphNode*, int32> RawComponents;
		for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
		{
			const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
			UEdGraphNode* const* Node = NodesByKey.Find(LayoutNode.Node.Value);
			if (Node == nullptr || *Node == nullptr) { continue; }
			const int32 Component = LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : 1000000 + PlannedIndex;
			RawComponents.Add(*Node, Component);
			++ComponentSizes.FindOrAdd(Component);
		}
		for (const TPair<UEdGraphNode*, int32>& Lone : RawComponents)
		{
			if (ComponentSizes.FindChecked(Lone.Value) != 1 || Lone.Key->IsA<UK2Node_Knot>()) { continue; }
			bool bWired = false;
			for (const UEdGraphPin* Pin : Lone.Key->Pins)
			{
				bWired |= Pin != nullptr && !Pin->LinkedTo.IsEmpty();
			}
			if (bWired) { continue; }
			TSet<int32> Hosts;
			for (const TObjectPtr<UEdGraphNode>& GraphNode : Graph.Nodes)
			{
				const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode.Get());
				if (Comment == nullptr || !IsCommentMember(*Comment, *Lone.Key)) { continue; }
				for (const TPair<UEdGraphNode*, int32>& Member : RawComponents)
				{
					if (Member.Value != Lone.Value && !Member.Key->IsA<UK2Node_Knot>()
						&& ComponentSizes.FindChecked(Member.Value) > 1 && IsCommentMember(*Comment, *Member.Key))
					{
						Hosts.Add(Member.Value);
					}
				}
			}
			if (Hosts.Num() == 1) { TidyComponentJoins.Add(Lone.Value, *Hosts.CreateConstIterator()); }
		}
	}
	const auto TidyComponentOf =
		[&TidyComponentJoins](const K2Layout::FPlannedNodePosition& LayoutNode, const int32 PlannedIndex)
	{
		const int32 Component = LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : 1000000 + PlannedIndex;
		const int32* Host = TidyComponentJoins.Find(Component);
		return Host != nullptr ? *Host : Component;
	};
	if (bTidyFromDocument)
	{
		TMap<int32, TArray<double>> OffsetsX;
		TMap<int32, TArray<double>> OffsetsY;
		TMap<int32, const FAdapterNodeRecord*> StartRecords;
		for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
		{
			const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
			UEdGraphNode* const* Node = NodesByKey.Find(LayoutNode.Node.Value);
			const int32* RecordIndex = Node != nullptr ? NodeRecordIndices.Find(*Node) : nullptr;
			if (RecordIndex == nullptr) { continue; }
			const int32 Component = TidyComponentOf(LayoutNode, PlannedIndex);
			const bool bJoined = Component
							  != (LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : 1000000 + PlannedIndex);
			const FAdapterNodeRecord& Record = NodeRecords[*RecordIndex];
			const FVector2D Offset = Record.OriginalPosition - LayoutNode.Position;
			OffsetsX.FindOrAdd(Component).Add(Offset.X);
			OffsetsY.FindOrAdd(Component).Add(Offset.Y);
			FVector2D& TopLeft = TidyComponentAuthoredTopLeft.FindOrAdd(Component, Record.OriginalPosition);
			TopLeft = FVector2D(
				FMath::Min(TopLeft.X, Record.OriginalPosition.X), FMath::Min(TopLeft.Y, Record.OriginalPosition.Y)
			);
			if (LayoutNode.ExecutionRank != 0 || Record.Node->IsA<UK2Node_Knot>() || bJoined) { continue; }
			const FAdapterNodeRecord*& Start = StartRecords.FindOrAdd(Component, nullptr);
			const bool bEarlier =
				Start == nullptr || Record.OriginalPosition.Y < Start->OriginalPosition.Y
				|| (Record.OriginalPosition.Y == Start->OriginalPosition.Y
					&& (Record.OriginalPosition.X < Start->OriginalPosition.X
						|| (Record.OriginalPosition.X == Start->OriginalPosition.X && Record.Key < Start->Key)));
			if (bEarlier)
			{
				Start = &Record;
				TidyComponentStarts.Add(Component, Record.Node);
				TidyComponentStartOffsets.Add(Component, Offset);
			}
		}
		const auto Median = [](TArray<double>& Values)
		{
			Values.Sort();
			const int32 Middle = Values.Num() / 2;
			return Values.Num() % 2 == 1 ? Values[Middle] : 0.5 * (Values[Middle - 1] + Values[Middle]);
		};
		for (TPair<int32, TArray<double>>& Pair : OffsetsX)
		{
			const FVector2D* StartOffset = TidyComponentStartOffsets.Find(Pair.Key);
			const FVector2D Offset = StartOffset != nullptr
									   ? *StartOffset
									   : FVector2D(Median(Pair.Value), Median(OffsetsY.FindChecked(Pair.Key)));
			TidyComponentOffsets.Add(
				Pair.Key, FVector2D(FMath::GridSnap(Offset.X, LayoutCellSize), FMath::GridSnap(Offset.Y, LayoutCellSize))
			);
		}
	}

	TArray<FPlannedAdapterNode> PlannedNodes;
	PlannedNodes.Reserve(LayoutPlan.Nodes.Num());
	TMap<UEdGraphNode*, int32> PlannedNodeIndices;
	TMap<int32, FBox2D> ComponentBaseBounds;
	TMap<int32, TArray<FBox2D>> ComponentNodeBaseBounds;
	for (int32 PlannedIndex = 0; PlannedIndex < LayoutPlan.Nodes.Num(); ++PlannedIndex)
	{
		const K2Layout::FPlannedNodePosition& LayoutNode = LayoutPlan.Nodes[PlannedIndex];
		UEdGraphNode* const* NodePointer = NodesByKey.Find(LayoutNode.Node.Value);
		if (NodePointer == nullptr)
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("The K2 layout core returned an unknown stable node key.");
			return Result;
		}
		UEdGraphNode* Node = *NodePointer;
		const FAdapterNodeRecord& AdapterNode = NodeRecords[*NodeRecordIndices.Find(Node)];

		FPlannedAdapterNode& PlannedNode = PlannedNodes.AddDefaulted_GetRef();
		PlannedNode.Node = Node;
		// Tidy keeps a user-authored reroute's horizontal channel; after semantic columns settle, a
		// separate pass aligns only its X to the relevant pin column. Document never reads authored
		// positions (Docs/FORMATTING_STYLES.md), so there the core places authored knots like any node.
		// Validated formatter-generated knots were excluded from NodeRecords and remain free to follow
		// their owned logical route.
		PlannedNode.bPreserveAuthoredRerouteChannel = bPreserveHumanLayout && Node->IsA<UK2Node_Knot>();
		const int32 PlannedComponent = TidyComponentOf(LayoutNode, PlannedIndex);
		const FVector2D* TidyOffset = TidyComponentOffsets.Find(PlannedComponent);
		const FVector2D* TidyPinned = TidyPinnedPositions != nullptr ? TidyPinnedPositions->Find(Node) : nullptr;
		PlannedNode.Position = PlannedNode.bPreserveAuthoredRerouteChannel ? AdapterNode.OriginalPosition
							 : TidyPinned != nullptr
								 ? *TidyPinned
								 : LayoutNode.Position + (TidyOffset != nullptr ? *TidyOffset : AnchorOffset);
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		PlannedNode.Size = AdapterNode.Size;
		PlannedNode.ComponentIndex = PlannedComponent;
		PlannedNode.ExecutionRank = LayoutNode.ExecutionRank;
		PlannedNodeIndices.Add(Node, PlannedIndex);
		// A preserved reroute keeps its absolute authored channel, so it neither enlarges its
		// component's placement box nor follows the component's shift. Otherwise a knot above the
		// component pushes it down once, and the next format, finding the knot lower, moves it back.
		if (PlannedNode.bPreserveAuthoredRerouteChannel) { continue; }
		// Tidy from Document: a block is sized by its semantic nodes. A reroute drawn outside it by press one
		// would otherwise enlarge the block on press two and push every later block down.
		if (bTidyFromDocument && Node->IsA<UK2Node_Knot>()) { continue; }
		const FBox2D NodeBounds = MakeNodeBox(PlannedNode.Position, PlannedNode.Size);
		ComponentNodeBaseBounds.FindOrAdd(PlannedNode.ComponentIndex).Add(NodeBounds);
		if (FBox2D* ComponentBounds = ComponentBaseBounds.Find(PlannedNode.ComponentIndex))
		{
			*ComponentBounds += NodeBounds;
		}
		else
		{
			ComponentBaseBounds.Add(PlannedNode.ComponentIndex, NodeBounds);
		}
	}

	TSet<UEdGraphNode*> MovableGeneratedKnots;
	for (const TPair<FString, FValidatedGeneratedRoute>& RoutePair : ValidatedGeneratedRoutes)
	{
		const FValidatedGeneratedRoute& Route = RoutePair.Value;
		const UEdGraphNode* OutputNode = Route.OutputPin != nullptr ? Route.OutputPin->GetOwningNodeUnchecked() : nullptr;
		const UEdGraphNode* InputNode = Route.InputPin != nullptr ? Route.InputPin->GetOwningNodeUnchecked() : nullptr;
		if (NodeRecordIndices.Contains(OutputNode) && NodeRecordIndices.Contains(InputNode))
		{
			for (UEdGraphNode* Knot : Route.Knots)
			{
				MovableGeneratedKnots.Add(Knot);
			}
		}
	}

	TArray<FBox2D> FixedObstacles;
	const double PlacementClearance = FMath::Max(static_cast<double>(Settings.K2ObstacleClearance), LayoutCellSize);
	for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
	{
		UEdGraphNode* GraphNode = GraphNodePointer.Get();
		if (GraphNode == nullptr) { continue; }
		if (ValidatedGeneratedKnots.Contains(GraphNode))
		{
			if (MovableGeneratedKnots.Contains(GraphNode)) { continue; }
		}
		else if (Scope.Contains(GraphNode)) { continue; }
		if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNode))
		{
			bool bEnclosesScope = false;
			for (UEdGraphNode* ScopeNode : Scope)
			{
				if (ScopeNode != nullptr && IsCommentMember(*Comment, *ScopeNode))
				{
					bEnclosesScope = true;
					break;
				}
			}
			// Enclosing comments are resized after layout. Every unrelated comment remains a fixed
			// obstacle so a partial selection cannot accidentally move into a foreign group.
			if (bEnclosesScope) { continue; }
		}
		FixedObstacles.Add(InflateBox(ResolveCurrentNodeBounds(*GraphNode, Geometry), PlacementClearance));
	}

	TArray<int32> ComponentIndices;
	ComponentBaseBounds.GetKeys(ComponentIndices);
	ComponentIndices.Sort();
	if (bTidyFromDocument)
	{
		// Blocks keep the user's top-to-bottom order: earlier placed blocks are the obstacles below.
		ComponentIndices.StableSort(
			[&ComponentBaseBounds, &TidyComponentAuthoredTopLeft](const int32 A, const int32 B)
			{
				const FVector2D* AuthoredA = TidyComponentAuthoredTopLeft.Find(A);
				const FVector2D* AuthoredB = TidyComponentAuthoredTopLeft.Find(B);
				const FVector2D TopLeftA = AuthoredA != nullptr ? *AuthoredA : ComponentBaseBounds.FindChecked(A).Min;
				const FVector2D TopLeftB = AuthoredB != nullptr ? *AuthoredB : ComponentBaseBounds.FindChecked(B).Min;
				return TopLeftA.Y != TopLeftB.Y ? TopLeftA.Y < TopLeftB.Y : TopLeftA.X < TopLeftB.X;
			}
		);
	}
	if (bTidyFromDocument)
	{
		// Reroutes are drawn after the blocks settle: each reroute net (knots joined by knot-to-knot links) takes a
		// grid row one cell clear of the nodes it spans. For a net whose ends all sit in one block, find that row
		// against the block alone and grow the block to it, so the row cannot land inside the next block's box.
		TMap<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>> KnotEdges;
		for (const FAdapterEdgeRecord& Edge : EdgeRecords)
		{
			for (UEdGraphNode* Node : { Edge.OutputPin->GetOwningNodeUnchecked(), Edge.InputPin->GetOwningNodeUnchecked() })
			{
				if (Node != nullptr && Node->IsA<UK2Node_Knot>()) { KnotEdges.FindOrAdd(Node).Add(&Edge); }
			}
		}
		TMap<int32, TArray<UEdGraphNode*>> ComponentNetKnots;
		TSet<UEdGraphNode*> VisitedKnots;
		for (const TPair<UEdGraphNode*, TArray<const FAdapterEdgeRecord*>>& Start : KnotEdges)
		{
			if (VisitedKnots.Contains(Start.Key)) { continue; }
			VisitedKnots.Add(Start.Key);
			TArray<UEdGraphNode*> Pending{ Start.Key };
			TArray<UEdGraphNode*> NetKnots;
			TSet<int32> EndComponents;
			bool bOutsidePlan = false;
			while (!Pending.IsEmpty())
			{
				UEdGraphNode* Knot = Pending.Pop(EAllowShrinking::No);
				NetKnots.Add(Knot);
				bOutsidePlan |= !PlannedNodeIndices.Contains(Knot) && !NodeRecordIndices.Contains(Knot);
				// A kept block's reroutes keep their drawing (restored after every later pass); they need no room.
				bOutsidePlan |= TidyPinnedPositions != nullptr && TidyPinnedPositions->Contains(Knot);
				for (const FAdapterEdgeRecord* Edge : KnotEdges.FindChecked(Knot))
				{
					const bool bKnotIsSource = Edge->OutputPin->GetOwningNodeUnchecked() == Knot;
					const UEdGraphPin* OtherPin = bKnotIsSource ? Edge->InputPin : Edge->OutputPin;
					UEdGraphNode* Other = OtherPin->GetOwningNodeUnchecked();
					if (Other->IsA<UK2Node_Knot>())
					{
						if (!VisitedKnots.Contains(Other))
						{
							VisitedKnots.Add(Other);
							Pending.Add(Other);
						}
						continue;
					}
					const int32* Planned = PlannedNodeIndices.Find(Other);
					if (Planned == nullptr)
					{
						bOutsidePlan = true;
						continue;
					}
					EndComponents.Add(PlannedNodes[*Planned].ComponentIndex);
				}
			}
			if (bOutsidePlan || EndComponents.Num() != 1) { continue; }
			const int32 Component = *EndComponents.CreateConstIterator();
			if (!ComponentBaseBounds.Contains(Component)) { continue; }
			ComponentNetKnots.FindOrAdd(Component).Append(NetKnots);
		}
		for (const TPair<int32, TArray<UEdGraphNode*>>& Nets : ComponentNetKnots)
		{
			TMap<UEdGraphNode*, FVector2D> BlockPositions;
			TMap<UEdGraphNode*, FBox2D> BlockObstacles;
			for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
			{
				if (PlannedNode.ComponentIndex != Nets.Key || PlannedNode.Node->IsA<UK2Node_Knot>()) { continue; }
				BlockPositions.Add(PlannedNode.Node, PlannedNode.Position);
				BlockObstacles.Add(PlannedNode.Node, MakeNodeBox(PlannedNode.Position, PlannedNode.Size));
			}
			for (UEdGraphNode* Knot : Nets.Value)
			{
				const int32* Planned = PlannedNodeIndices.Find(Knot);
				BlockPositions.Add(
					Knot,
					Planned != nullptr ? PlannedNodes[*Planned].Position
									   : NodeRecords[NodeRecordIndices.FindChecked(Knot)].OriginalPosition
				);
			}
			TArray<FRerouteLane> BlockLanes;
			const TMap<UEdGraphNode*, FVector2D> BlockKnots = PlaceAuthoredKnotNets(
				EdgeRecords, PinRecords, BlockPositions, BlockObstacles, TSet<const UEdGraphNode*>(), BlockLanes, LayoutCellSize, true
			);
			FBox2D& Bounds = ComponentBaseBounds.FindChecked(Nets.Key);
			for (const TPair<UEdGraphNode*, FVector2D>& Moved : BlockKnots)
			{
				Bounds += MakeNodeBox(Moved.Value, FVector2D(RerouteKnotWidth, RerouteKnotHeight));
			}
		}
	}
	// Only a real execution start (a linked execution output, no linked execution input) lines blocks up: a lone
	// node or a cut-off chain has no start a reader would look for.
	const auto IsExecutionStart = [](const UEdGraphNode& Node)
	{
		bool bLinkedOutput = false;
		for (const UEdGraphPin* Pin : Node.Pins)
		{
			if (Pin == nullptr || Pin->PinType.PinCategory != UEdGraphSchema_K2::PC_Exec || Pin->LinkedTo.IsEmpty())
			{
				continue;
			}
			if (Pin->Direction == EGPD_Input) { return false; }
			bLinkedOutput = true;
		}
		return bLinkedOutput;
	};
	TMap<int32, double> TidyComponentStartX;
	for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		UEdGraphNode* const* Start = TidyComponentStarts.Find(PlannedNode.ComponentIndex);
		if (Start != nullptr && *Start == PlannedNode.Node && IsExecutionStart(*PlannedNode.Node))
		{
			TidyComponentStartX.Add(PlannedNode.ComponentIndex, PlannedNode.Position.X);
		}
	}
	// Tidy from Document: two kept (pinned) blocks are the user's drawing. Left where they are, they collide only
	// when their nodes overlap; the block clearance would otherwise push an already clear drawing down.
	TSet<int32> PinnedComponents;
	if (TidyPinnedPositions != nullptr)
	{
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			if (TidyPinnedPositions->Contains(PlannedNode.Node)) { PinnedComponents.Add(PlannedNode.ComponentIndex); }
		}
	}
	const auto PinnedBlocksClear = [&](const int32 Component, const int32 Other, const FVector2D OtherShift)
	{
		if (!PinnedComponents.Contains(Component) || !PinnedComponents.Contains(Other) || !OtherShift.IsZero())
		{
			return false;
		}
		const TArray<FBox2D>* OtherNodes = ComponentNodeBaseBounds.Find(Other);
		if (OtherNodes == nullptr) { return false; }
		for (const FBox2D& Node : ComponentNodeBaseBounds.FindChecked(Component))
		{
			for (const FBox2D& OtherNode : *OtherNodes)
			{
				if (HasPositiveAreaIntersection(Node, OtherNode)) { return false; }
			}
		}
		return true;
	};
	TMap<int32, double> ComponentVerticalShifts;
	TMap<int32, double> ComponentHorizontalShifts;
	TMap<int32, FBox2D> ResolvedComponentBounds;
	for (const int32 ComponentIndex : ComponentIndices)
	{
		const FBox2D BaseBounds = ComponentBaseBounds.FindChecked(ComponentIndex);
		double VerticalShift = 0.0;
		double HorizontalShift = 0.0;
		bool bResolved = false;
		FString FirstBlocker;
		int32 FirstBlockingComponent = INDEX_NONE;
		for (int32 Pass = 0; Pass < MaximumObstacleResolutionPasses; ++Pass)
		{
			const FBox2D Candidate = BaseBounds.ShiftBy(FVector2D(HorizontalShift, VerticalShift));
			double RequiredShift = VerticalShift;
			bool bIntersects = false;
			for (const FBox2D& NodeBaseBounds : ComponentNodeBaseBounds.FindChecked(ComponentIndex))
			{
				const FBox2D CandidateNode = NodeBaseBounds.ShiftBy(FVector2D(HorizontalShift, VerticalShift));
				for (const FBox2D& Obstacle : FixedObstacles)
				{
					if (HasPositiveAreaIntersection(CandidateNode, Obstacle))
					{
						bIntersects = true;
						RequiredShift = FMath::Max(RequiredShift, Obstacle.Max.Y + LayoutCellSize - NodeBaseBounds.Min.Y);
						if (FirstBlocker.IsEmpty())
						{
							FirstBlocker = FString::Printf(
								TEXT("fixed obstacle (%.0f,%.0f)-(%.0f,%.0f) hit by node box (%.0f,%.0f)-(%.0f,%.0f)"),
								Obstacle.Min.X,
								Obstacle.Min.Y,
								Obstacle.Max.X,
								Obstacle.Max.Y,
								CandidateNode.Min.X,
								CandidateNode.Min.Y,
								CandidateNode.Max.X,
								CandidateNode.Max.Y
							);
						}
					}
				}
			}
			// Components are processed in authored top-to-bottom order. Only paragraphs that
			// have already been placed are obstacles here; treating a later paragraph's
			// unresolved authored bounds as fixed can push an earlier event graph below it
			// and invert the layout the user authored.
			for (const TPair<int32, FBox2D>& ResolvedComponent : ResolvedComponentBounds)
			{
				const FBox2D Obstacle = InflateBox(ResolvedComponent.Value, PlacementClearance);
				if (HorizontalShift == 0.0 && VerticalShift == 0.0
					&& PinnedBlocksClear(
						ComponentIndex,
						ResolvedComponent.Key,
						FVector2D(
							ComponentHorizontalShifts.FindRef(ResolvedComponent.Key),
							ComponentVerticalShifts.FindRef(ResolvedComponent.Key)
						)
					))
				{
					continue;
				}
				if (HasPositiveAreaIntersection(Candidate, Obstacle))
				{
					bIntersects = true;
					RequiredShift = FMath::Max(RequiredShift, Obstacle.Max.Y + LayoutCellSize - BaseBounds.Min.Y);
					// Tidy from Document: a block pushed below an earlier block lines its start event up with that
					// block's start, once, then is pushed down from its own place again.
					const double* OwnStart = TidyComponentStartX.Find(ComponentIndex);
					const double* BlockerStart = TidyComponentStartX.Find(ResolvedComponent.Key);
					if (bTidyFromDocument && FirstBlockingComponent == INDEX_NONE && OwnStart != nullptr
						&& BlockerStart != nullptr)
					{
						FirstBlockingComponent = ResolvedComponent.Key;
						HorizontalShift = *BlockerStart + ComponentHorizontalShifts.FindRef(ResolvedComponent.Key)
										- *OwnStart;
						RequiredShift = 0.0;
						VerticalShift = -LayoutCellSize;
						break;
					}
					if (FirstBlocker.IsEmpty())
					{
						FirstBlocker = FString::Printf(
							TEXT("component %d inflated (%.0f,%.0f)-(%.0f,%.0f) hit by component box (%.0f,%.0f)-(%.0f,%.0f)"),
							ResolvedComponent.Key,
							Obstacle.Min.X,
							Obstacle.Min.Y,
							Obstacle.Max.X,
							Obstacle.Max.Y,
							Candidate.Min.X,
							Candidate.Min.Y,
							Candidate.Max.X,
							Candidate.Max.Y
						);
					}
				}
			}

			if (!bIntersects)
			{
				bResolved = true;
				break;
			}
			VerticalShift = SnapUp(FMath::Max(VerticalShift + LayoutCellSize, RequiredShift), LayoutCellSize);
		}

		if (!bResolved)
		{
			Result.Status = EK2FormatStatus::LayoutFailed;
			Result.Message = TEXT("A formatted component could not be placed clear of fixed graph nodes.");
			return Result;
		}
		ComponentVerticalShifts.Add(ComponentIndex, VerticalShift);
		ComponentHorizontalShifts.Add(ComponentIndex, HorizontalShift);
		ResolvedComponentBounds.Add(ComponentIndex, BaseBounds.ShiftBy(FVector2D(HorizontalShift, VerticalShift)));
		if (VerticalShift > 0.0)
		{
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Shifted layout component %d downward by %.0f units to avoid fixed nodes (first: %s)."),
					ComponentIndex,
					VerticalShift,
					*FirstBlocker
				)
			);
		}
	}

	TMap<UEdGraphNode*, FVector2D> FinalNodePositions;
	TMap<UEdGraphNode*, FVector2D> PlannedNodeSizes;
	TMap<UEdGraphNode*, int32> ExecutionRanks;
	TArray<FNodePositionChange> NodeChanges;
	for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
	{
		if (!PlannedNode.bPreserveAuthoredRerouteChannel)
		{
			PlannedNode.Position.Y += ComponentVerticalShifts.FindRef(PlannedNode.ComponentIndex);
			PlannedNode.Position.X += ComponentHorizontalShifts.FindRef(PlannedNode.ComponentIndex);
		}
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		FinalNodePositions.Add(PlannedNode.Node, PlannedNode.Position);
		PlannedNodeSizes.Add(PlannedNode.Node, PlannedNode.Size);
		ExecutionRanks.Add(PlannedNode.Node, PlannedNode.ExecutionRank);
	}
	if (bPreserveHumanLayout)
	{
		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
			BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
		for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
		{
			FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value;
		}
	}
	// Per comment reading group (a split piece joins its source, so a second format sees the same groups):
	// the rows its planned member nodes (not reroutes) span.
	const auto BuildCommentBands = [&]()
	{
		if (CVarExperimentRerouteStaysInComment.GetValueOnAnyThread() == 0) { return TArray<FKnotNetBand>(); }
		TArray<const UEdGraphNode_Comment*> BandComments;
		TSet<FString> BandGuids;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get()))
			{
				BandComments.Add(Comment);
				BandGuids.Add(Comment->NodeGuid.ToString(EGuidFormats::Digits));
			}
		}
		BandComments.Sort([&Graph](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
						  { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
		TArray<FKnotNetBand> Bands;
		TMap<FString, int32> BandIndices;
		for (const UEdGraphNode_Comment* Comment : BandComments)
		{
			const FString Key = ResolveCommentGroupKey(*Comment, BandGuids);
			const int32* Existing = BandIndices.Find(Key);
			const int32 Index = Existing != nullptr ? *Existing : Bands.AddDefaulted();
			if (Existing == nullptr)
			{
				BandIndices.Add(Key, Index);
				Bands[Index].Top = TNumericLimits<double>::Max();
				Bands[Index].Bottom = TNumericLimits<double>::Lowest();
			}
			FKnotNetBand& Band = Bands[Index];
			for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
			{
				const FVector2D* Size = PlannedNodeSizes.Find(Planned.Key);
				if (Planned.Key == nullptr || Size == nullptr || Planned.Key->IsA<UK2Node_Knot>()
					|| Planned.Key->IsA<UEdGraphNode_Comment>() || !IsCommentMember(*Comment, *Planned.Key))
				{
					continue;
				}
				Band.Members.Add(Planned.Key);
				Band.Top = FMath::Min(Band.Top, Planned.Value.Y);
				Band.Bottom = FMath::Max(Band.Bottom, Planned.Value.Y + Size->Y);
				Band.MemberBoxes.Add(MakeNodeBox(Planned.Value, *Size));
			}
		}
		Bands.RemoveAll([](const FKnotNetBand& Band) { return Band.Members.IsEmpty(); });
		const double SliceGap = 2.0 * LayoutCellSize;
		for (FKnotNetBand& Band : Bands)
		{
			// A knot less than the split gap from the members stays in their comment piece.
			const double Reach = SliceGap + RerouteKnotHeight * 0.5 - 1.0;
			Band.Top -= Reach;
			Band.Bottom += Reach;
			Band.MemberBoxes.Sort([](const FBox2D& Left, const FBox2D& Right) { return Left.Min.Y < Right.Min.Y; });
			for (const FBox2D& Member : Band.MemberBoxes)
			{
				if (Band.Boxes.IsEmpty() || Member.Min.Y - Band.Boxes.Last().Max.Y >= SliceGap)
				{
					Band.Boxes.Add(Member);
				}
				else
				{
					Band.Boxes.Last() += Member;
				}
			}
			for (FBox2D& Slice : Band.Boxes)
			{
				Slice = Slice.ExpandBy(static_cast<double>(Settings.K2CommentPadding));
			}
		}
		return Bands;
	};
	TArray<FRerouteLane> DocumentLanes;
	if (!AuthoredLaneChains.IsEmpty())
	{
		TMap<UEdGraphNode*, FBox2D> LaneObstacles;
		for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
		{
			if (Planned.Key == nullptr || Planned.Key->IsA<UK2Node_Knot>()) { continue; }
			LaneObstacles.Add(Planned.Key, MakeNodeBox(Planned.Value, PlannedNodeSizes.FindChecked(Planned.Key)));
		}
		for (const FAdapterNodeRecord& Stationary : ReadabilityNodeRecords)
		{
			const FVector2D* Position = StationaryReadabilityPositions.Find(Stationary.Node);
			if (Position == nullptr || Stationary.Node->IsA<UK2Node_Knot>() || LaneObstacles.Contains(Stationary.Node))
			{
				continue;
			}
			LaneObstacles.Add(Stationary.Node, MakeNodeBox(*Position, Stationary.Size));
		}
		AuthoredLaneChains.Sort([](const FAuthoredLaneChain& Left, const FAuthoredLaneChain& Right)
								{ return Left.Key < Right.Key; });
		const TMap<UEdGraphNode*, FVector2D> LaneKnots = PlaceAuthoredLaneChains(
			AuthoredLaneChains,
			PinRecords,
			FinalNodePositions,
			LaneObstacles,
			LayoutCellSize,
			GridSize,
			DocumentLanes,
			Result.Diagnostics,
			BuildCommentBands()
		);
		for (const FAuthoredLaneChain& Chain : AuthoredLaneChains)
		{
			for (UEdGraphNode* Knot : Chain.Knots)
			{
				const FVector2D* Placed = LaneKnots.Find(Knot);
				const FAdapterNodeRecord& Record = NodeRecords[*NodeRecordIndices.Find(Knot)];
				FinalNodePositions.Add(Knot, Placed != nullptr ? *Placed : Record.OriginalPosition);
				PlannedNodeSizes.Add(Knot, Record.Size);
			}
		}
	}
	TSet<const UEdGraphNode*> MergeExecKnots;
	for (const TPair<const UEdGraphNode*, UEdGraphPin*>& ExecKnot : AuthoredExecKnotReaders)
	{
		const FAdapterNodeRecord& Record = NodeRecords[*NodeRecordIndices.Find(ExecKnot.Key)];
		const FVector2D* ReaderPosition = FinalNodePositions.Find(ExecKnot.Value->GetOwningNodeUnchecked());
		const FAdapterPinRecord* ReaderPin = PinRecords.Find(ExecKnot.Value);
		int32 Hops = 1;
		for (const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(ExecKnot.Key); Knot != nullptr && Hops < 64; ++Hops)
		{
			const UEdGraphPin* Output = Knot->GetOutputPin();
			Knot = Output != nullptr && Output->LinkedTo.Num() == 1 && Output->LinkedTo[0] != nullptr
					 ? Cast<UK2Node_Knot>(Output->LinkedTo[0]->GetOwningNodeUnchecked())
					 : nullptr;
			if (Knot == nullptr) { break; }
		}
		FVector2D Start = ReaderPosition != nullptr && ReaderPin != nullptr
							? *ReaderPosition + ReaderPin->Offset
								  - FVector2D((RerouteKnotWidth + GridSize) * Hops, RerouteKnotHeight * 0.5)
							: Record.OriginalPosition;
		// Several exec wires from one node merging here: the knot sits just right of that node, on the
		// reader's row clamped to the source pin rows, so they join there and one wire runs to the reader.
		const UEdGraphPin* KnotInput = Cast<UK2Node_Knot>(ExecKnot.Key)->GetInputPin();
		if (ReaderPosition != nullptr && KnotInput != nullptr && KnotInput->LinkedTo.Num() > 1)
		{
			bool bPlaced = true;
			double Right = TNumericLimits<double>::Lowest();
			double Top = TNumericLimits<double>::Max();
			double Bottom = TNumericLimits<double>::Lowest();
			for (const UEdGraphPin* Source : KnotInput->LinkedTo)
			{
				const FVector2D* SourcePosition =
					Source != nullptr ? FinalNodePositions.Find(Source->GetOwningNodeUnchecked()) : nullptr;
				const FAdapterPinRecord* SourcePin = Source != nullptr ? PinRecords.Find(Source) : nullptr;
				if (SourcePosition == nullptr || SourcePin == nullptr
					|| Source->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()
					|| Source->GetOwningNodeUnchecked() != KnotInput->LinkedTo[0]->GetOwningNodeUnchecked())
				{
					bPlaced = false;
					break;
				}
				const FVector2D Pin = *SourcePosition + SourcePin->Offset;
				Right = FMath::Max(Right, Pin.X);
				Top = FMath::Min(Top, Pin.Y);
				Bottom = FMath::Max(Bottom, Pin.Y);
			}
			const double MergeX = FMath::CeilToDouble((Right + 2.0 * GridSize) / GridSize) * GridSize;
			const double ReaderRow = Start.Y + RerouteKnotHeight * 0.5;
			const FVector2D Merge(
				MergeX, FMath::RoundToDouble(FMath::Clamp(ReaderRow, Top, Bottom) - RerouteKnotHeight * 0.5)
			);
			const FBox2D MergeBox(Merge, Merge + FVector2D(RerouteKnotWidth, RerouteKnotHeight));
			bool bOnNode = false;
			for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
			{
				const FVector2D* Size = Planned.Key != nullptr ? PlannedNodeSizes.Find(Planned.Key) : nullptr;
				if (Size == nullptr || Planned.Key->IsA<UK2Node_Knot>() || Planned.Key->IsA<UEdGraphNode_Comment>())
				{
					continue;
				}
				bOnNode |= MakeNodeBox(Planned.Value, *Size).Intersect(MergeBox);
			}
			if (bPlaced && !bOnNode && MergeX < Start.X)
			{
				Start = Merge;
				MergeExecKnots.Add(ExecKnot.Key);
			}
		}
		UEdGraphNode* KnotNode = Record.Node;
		FinalNodePositions.Add(KnotNode, FVector2D(FMath::RoundToDouble(Start.X), FMath::RoundToDouble(Start.Y)));
		PlannedNodeSizes.Add(KnotNode, Record.Size);
	}
	// Document (owner, 2026-12-01, "B"): a node whose exec outputs each end at a terminal node (no exec
	// output, no wired data input), directly or through a reroute fed only by it, reads as a staircase:
	// each reroute one cell out on its top pin's row, each terminal on that row in the first free spot
	// from the left. Skipped when a placed box would land on another node. Its exec wires stay direct:
	// a routed one would hide the terminal behind a reroute and the next press would not see a staircase.
	TSet<FString> StaircaseExecEdgeKeys;
	if (!bPreserveHumanLayout && CVarExperimentTerminalStaircase.GetValueOnAnyThread() != 0)
	{
		struct FStaircaseGroup
		{
			UEdGraphNode* Reader = nullptr;
			const UEdGraphPin* ReaderPin = nullptr;
			UEdGraphNode* Knot = nullptr;
			double Row = TNumericLimits<double>::Max();
		};
		const auto IsTerminal = [](const UEdGraphNode& Node, const UEdGraphNode& Source, const UEdGraphNode* Knot)
		{
			if (Node.IsA<UK2Node_Knot>() || Node.IsA<UEdGraphNode_Comment>()) { return false; }
			for (const UEdGraphPin* Pin : Node.Pins)
			{
				if (Pin == nullptr || Pin->LinkedTo.IsEmpty()) { continue; }
				if (Pin->Direction == EGPD_Output && IsExecutionPin(*Pin)) { return false; }
				if (Pin->Direction != EGPD_Input) { continue; }
				if (!IsExecutionPin(*Pin)) { return false; }
				for (const UEdGraphPin* Linked : Pin->LinkedTo)
				{
					const UEdGraphNode* Owner = Linked != nullptr ? Linked->GetOwningNodeUnchecked() : nullptr;
					if (Owner != &Source && (Knot == nullptr || Owner != Knot)) { return false; }
				}
			}
			return true;
		};
		TArray<UEdGraphNode*> StaircaseSources;
		for (const FAdapterNodeRecord& AdapterNode : NodeRecords)
		{
			if (!AdapterNode.Node->IsA<UK2Node_Knot>() && FinalNodePositions.Contains(AdapterNode.Node))
			{
				StaircaseSources.Add(AdapterNode.Node);
			}
		}
		for (UEdGraphNode* Source : StaircaseSources)
		{
			const FVector2D SourcePosition = FinalNodePositions.FindChecked(Source);
			TArray<FStaircaseGroup> Groups;
			int32 Outputs = 0;
			bool bFits = true;
			for (const UEdGraphPin* Pin : Source->Pins)
			{
				if (Pin == nullptr || Pin->Direction != EGPD_Output || !IsExecutionPin(*Pin) || Pin->LinkedTo.IsEmpty())
				{
					continue;
				}
				++Outputs;
				const FAdapterPinRecord* PinRecord = PinRecords.Find(Pin);
				const UEdGraphPin* Next = Pin->LinkedTo.Num() == 1 ? Pin->LinkedTo[0] : nullptr;
				UEdGraphNode* NextNode = Next != nullptr ? Next->GetOwningNodeUnchecked() : nullptr;
				if (PinRecord == nullptr || NextNode == nullptr)
				{
					bFits = false;
					break;
				}
				UEdGraphNode* Knot = nullptr;
				if (UK2Node_Knot* AsKnot = Cast<UK2Node_Knot>(NextNode))
				{
					const UEdGraphPin* KnotOutput = AsKnot->GetOutputPin();
					const bool bOwnKnot = AuthoredExecKnotReaders.Contains(AsKnot) && KnotOutput != nullptr
									   && KnotOutput->LinkedTo.Num() == 1 && KnotOutput->LinkedTo[0] != nullptr
									   && !KnotOutput->LinkedTo[0]->GetOwningNodeUnchecked()->IsA<UK2Node_Knot>()
									   && !AsKnot->GetInputPin()->LinkedTo.ContainsByPredicate(
										   [Source](const UEdGraphPin* Linked)
										   { return Linked == nullptr || Linked->GetOwningNodeUnchecked() != Source; }
									   );
					if (!bOwnKnot)
					{
						bFits = false;
						break;
					}
					Knot = AsKnot;
					Next = KnotOutput->LinkedTo[0];
					NextNode = Next->GetOwningNodeUnchecked();
				}
				if (!FinalNodePositions.Contains(NextNode) || !PinRecords.Contains(Next)
					|| !IsTerminal(*NextNode, *Source, Knot))
				{
					bFits = false;
					break;
				}
				FStaircaseGroup* Group = Groups.FindByPredicate([NextNode](const FStaircaseGroup& Candidate)
																{ return Candidate.Reader == NextNode; });
				if (Group == nullptr)
				{
					Group = &Groups.AddDefaulted_GetRef();
					Group->Reader = NextNode;
					Group->ReaderPin = Next;
					Group->Knot = Knot;
				}
				else if (Group->Knot != Knot)
				{
					bFits = false;
					break;
				}
				Group->Row = FMath::Min(Group->Row, SourcePosition.Y + PinRecord->Offset.Y);
			}
			if (!bFits || Outputs < 3 || Groups.Num() < 2) { continue; }
			Groups.Sort([](const FStaircaseGroup& A, const FStaircaseGroup& B) { return A.Row < B.Row; });
			const double SourceRight = SourcePosition.X + PlannedNodeSizes.FindChecked(Source).X;
			const bool bAnyKnot =
				Groups.ContainsByPredicate([](const FStaircaseGroup& Group) { return Group.Knot != nullptr; });
			const double KnotX = FMath::RoundToDouble(SourceRight + LayoutCellSize - RerouteKnotWidth * 0.5);
			const double FirstX = FMath::CeilToDouble((SourceRight + LayoutCellSize * (bAnyKnot ? 2.0 : 1.0)) / GridSize)
								* GridSize;
			const double StepGap = 3.0 * GridSize;
			TMap<UEdGraphNode*, FVector2D> Placed;
			TArray<FBox2D> ReaderBoxes;
			for (const FStaircaseGroup& Group : Groups)
			{
				const FVector2D Size = PlannedNodeSizes.FindChecked(Group.Reader);
				const double Y = FMath::RoundToDouble(Group.Row - PinRecords.FindChecked(Group.ReaderPin).Offset.Y);
				double X = FirstX;
				for (bool bMoved = true; bMoved;)
				{
					bMoved = false;
					const FBox2D Box(FVector2D(X, Y), FVector2D(X, Y) + Size);
					for (const FBox2D& Other : ReaderBoxes)
					{
						if (Box.Min.X < Other.Max.X + StepGap && Other.Min.X < Box.Max.X + StepGap
							&& Box.Min.Y < Other.Max.Y + GridSize && Other.Min.Y < Box.Max.Y + GridSize)
						{
							X = FMath::CeilToDouble((Other.Max.X + StepGap) / GridSize) * GridSize;
							bMoved = true;
						}
					}
				}
				ReaderBoxes.Add(FBox2D(FVector2D(X, Y), FVector2D(X, Y) + Size));
				Placed.Add(Group.Reader, FVector2D(X, Y));
				if (Group.Knot != nullptr)
				{
					Placed.Add(Group.Knot, FVector2D(KnotX, FMath::RoundToDouble(Group.Row - RerouteKnotHeight * 0.5)));
				}
			}
			bool bBlocked = false;
			for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
			{
				const FBox2D Box = MakeNodeBox(Move.Value, PlannedNodeSizes.FindChecked(Move.Key));
				for (const TPair<UEdGraphNode*, FVector2D>& Other : FinalNodePositions)
				{
					const FVector2D* OtherSize = Other.Key != nullptr ? PlannedNodeSizes.Find(Other.Key) : nullptr;
					if (OtherSize == nullptr || Placed.Contains(Other.Key) || Other.Key->IsA<UEdGraphNode_Comment>())
					{
						continue;
					}
					bBlocked |= MakeNodeBox(Other.Value, *OtherSize).Intersect(Box);
				}
			}
			if (bBlocked) { continue; }
			for (const TPair<UEdGraphNode*, FVector2D>& Move : Placed)
			{
				FVector2D& Current = FinalNodePositions.FindChecked(Move.Key);
				if (const int32* PlannedIndex = PlannedNodeIndices.Find(Move.Key))
				{
					PlannedNodes[*PlannedIndex].Position += Move.Value - Current;
				}
				Current = Move.Value;
				if (Move.Key->IsA<UK2Node_Knot>()) { MergeExecKnots.Add(Move.Key); }
			}
			const FString SourcePrefix = FString::Printf(TEXT("E:%s/"), *NodeRecords[*NodeRecordIndices.Find(Source)].Key);
			for (auto Route = ExecutionRouteWaypoints.CreateIterator(); Route; ++Route)
			{
				if (Route.Key().StartsWith(SourcePrefix)) { Route.RemoveCurrent(); }
			}
			for (const FAdapterEdgeRecord& Edge : EdgeRecords)
			{
				const UEdGraphNode* Owner = Edge.OutputPin->GetOwningNodeUnchecked();
				if (Owner == Source || Placed.Contains(Owner))
				{
					ExecutionRouteWaypoints.Remove(Edge.Key);
					if (Edge.bExecution) { StaircaseExecEdgeKeys.Add(Edge.Key); }
				}
			}
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Staircase: '%s' places %d terminal node(s) on their pin rows."), *Source->GetName(), Groups.Num()
				)
			);
		}
	}
	if (!bPreserveHumanLayout)
	{
		// Every other authored reroute: knots on their pin columns, the net on one lane.
		TSet<const UEdGraphNode*> Excluded = AuthoredLaneKnots;
		Excluded.Append(MergeExecKnots);
		for (const UEdGraphNode* Knot : ValidatedGeneratedKnots)
		{
			Excluded.Add(Knot);
		}
		// A plain chain from a stacked input source stays where the core put it, in its reader's stack.
		for (const FAdapterEdgeRecord& Edge : EdgeRecords)
		{
			const UEdGraphNode* Source = Edge.OutputPin->GetOwningNodeUnchecked();
			const UK2Node_Knot* Knot = Cast<UK2Node_Knot>(Edge.InputPin->GetOwningNodeUnchecked());
			if (Edge.bExecution || Source == nullptr || !IsStackedInputSource(*Source)) { continue; }
			while (Knot != nullptr && !Excluded.Contains(Knot) && Knot->GetInputPin() != nullptr
				   && Knot->GetInputPin()->LinkedTo.Num() == 1 && Knot->GetOutputPin() != nullptr
				   && Knot->GetOutputPin()->LinkedTo.Num() == 1 && Knot->GetOutputPin()->LinkedTo[0] != nullptr)
			{
				Excluded.Add(Knot);
				Knot = Cast<UK2Node_Knot>(Knot->GetOutputPin()->LinkedTo[0]->GetOwningNodeUnchecked());
			}
		}
		const TMap<UEdGraphNode*, FVector2D> Columns =
			BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
		for (const TPair<UEdGraphNode*, FVector2D>& Alignment : Columns)
		{
			if (!Excluded.Contains(Alignment.Key)) { FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value; }
		}
		TMap<UEdGraphNode*, FBox2D> NetObstacles;
		for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
		{
			if (Planned.Key == nullptr || Planned.Key->IsA<UK2Node_Knot>()) { continue; }
			NetObstacles.Add(Planned.Key, MakeNodeBox(Planned.Value, PlannedNodeSizes.FindChecked(Planned.Key)));
		}
		for (const FAdapterNodeRecord& Stationary : ReadabilityNodeRecords)
		{
			const FVector2D* Position = StationaryReadabilityPositions.Find(Stationary.Node);
			if (Position == nullptr || Stationary.Node->IsA<UK2Node_Knot>() || NetObstacles.Contains(Stationary.Node))
			{
				continue;
			}
			NetObstacles.Add(Stationary.Node, MakeNodeBox(*Position, Stationary.Size));
		}
		const TArray<FKnotNetBand> NetBands = BuildCommentBands();
		const TMap<UEdGraphNode*, FVector2D> NetKnots = PlaceAuthoredKnotNets(
			EdgeRecords, PinRecords, FinalNodePositions, NetObstacles, Excluded, DocumentLanes, LayoutCellSize, false, NetBands
		);
		for (const TPair<UEdGraphNode*, FVector2D>& Placed : NetKnots)
		{
			FinalNodePositions.FindChecked(Placed.Key) =
				FVector2D(FMath::RoundToDouble(Placed.Value.X), FMath::RoundToDouble(Placed.Value.Y));
		}
	}

	// Reroutes are placed after the layout, so one can stretch its comment's box into another comment's
	// box. When a horizontal line separates the two comments' members, everything from the lower box's
	// top edge down moves down until the boxes are apart; otherwise the right box moves right.
	if (!bPreserveHumanLayout && bFormatsWholeGraph)
	{
		TArray<const UEdGraphNode_Comment*> FrameComments;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get()))
			{
				FrameComments.Add(Comment);
			}
		}
		FrameComments.Sort([&Graph](const UEdGraphNode_Comment& Left, const UEdGraphNode_Comment& Right)
						   { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
		// One group per comment, as the comment bounds below: a split piece is its own comment there.
		const auto FrameKeyOf = [](const UEdGraphNode_Comment& Comment)
		{ return Comment.NodeGuid.ToString(EGuidFormats::Digits); };
		TArray<UEdGraphNode*> FrameNodes;
		TMap<UEdGraphNode*, int32> FrameNodeIndices;
		for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
		{
			if (Planned.Key != nullptr && !Planned.Key->IsA<UEdGraphNode_Comment>()
				&& PlannedNodeSizes.Contains(Planned.Key))
			{
				FrameNodeIndices.Add(Planned.Key, FrameNodes.Add(Planned.Key));
			}
		}
		TArray<FString> FrameKeys;
		TMap<FString, TArray<int32>> FrameMembers;
		for (const UEdGraphNode_Comment* Comment : FrameComments)
		{
			const FString Key = FrameKeyOf(*Comment);
			if (!FrameMembers.Contains(Key)) { FrameKeys.Add(Key); }
			TArray<int32>& Members = FrameMembers.FindOrAdd(Key);
			for (int32 NodeIndex = 0; NodeIndex < FrameNodes.Num(); ++NodeIndex)
			{
				const UEdGraphNode* Node = FrameNodes[NodeIndex];
				if (!ValidatedGeneratedKnots.Contains(Node) && IsCommentMember(*Comment, *Node))
				{
					Members.AddUnique(NodeIndex);
				}
			}
		}
		// The comment split runs after this; a comment holding another comment does not split.
		TSet<FString> UnsplitKeys;
		for (const UEdGraphNode_Comment* Comment : FrameComments)
		{
			for (const UEdGraphNode_Comment* Other : FrameComments)
			{
				if (Other != Comment && IsCommentMember(*Comment, *Other)) { UnsplitKeys.Add(FrameKeyOf(*Comment)); }
			}
		}
		TArray<bool> FrameCounted;
		FrameCounted.Reserve(FrameNodes.Num());
		for (const UEdGraphNode* Node : FrameNodes)
		{
			FrameCounted.Add(!ValidatedGeneratedKnots.Contains(Node));
		}
		TArray<int32> FrameBands;
		FrameBands.Reserve(FrameNodes.Num());
		for (UEdGraphNode* Node : FrameNodes)
		{
			const int32* PlannedIndex = PlannedNodeIndices.Find(Node);
			FrameBands.Add(PlannedIndex != nullptr ? PlannedNodes[*PlannedIndex].ComponentIndex : INDEX_NONE);
		}

		constexpr int32 MaximumFrameShifts = 32;
		for (int32 ShiftIndex = 0; ShiftIndex < MaximumFrameShifts; ++ShiftIndex)
		{
			TArray<FBox2D> FrameNodeBoxes;
			FrameNodeBoxes.Reserve(FrameNodes.Num());
			for (UEdGraphNode* Node : FrameNodes)
			{
				FrameNodeBoxes.Add(MakeNodeBox(FinalNodePositions.FindChecked(Node), PlannedNodeSizes.FindChecked(Node)));
			}
			TArray<TArray<int32>> FrameGroups;
			TArray<FString> FrameGroupKeys;
			for (const FString& Key : FrameKeys)
			{
				const TArray<int32>& Members = FrameMembers.FindChecked(Key);
				const TArray<TArray<int32>> Slices = UnsplitKeys.Contains(Key) || Members.Num() < 2
													   ? TArray<TArray<int32>>{ Members }
													   : SplitCommentSlices(
															 FrameNodeBoxes,
															 FrameCounted,
															 Members,
															 static_cast<double>(Settings.K2CommentPadding),
															 GridSize,
															 2.0 * LayoutCellSize
														 );

				for (const TArray<int32>& Slice : Slices)
				{
					FrameGroups.Add(Slice);
					FrameGroupKeys.Add(Key);
				}
			}
			const TOptional<FCommentFrameShift> Shift = FindCommentFrameShift(
				FrameNodeBoxes, FrameGroups, static_cast<double>(Settings.K2CommentPadding), GridSize, LayoutCellSize
			);
			if (!Shift.IsSet() || Shift->Delta <= 0.0)
			{
				// Side by side: the right comment and everything right of it in the same rows move right.
				const TOptional<FCommentFrameSideShift> Side = FindCommentFrameSideShift(
					FrameNodeBoxes, FrameBands, FrameGroups, static_cast<double>(Settings.K2CommentPadding), GridSize, LayoutCellSize
				);
				if (!Side.IsSet()) { break; }
				const double Delta = Side->Delta;

				Result.Diagnostics.Add(
					FString::Printf(
						TEXT("Comment frames: moved %d node(s) right by %.0f so comment group '%s' clears '%s'."),
						Side->MovedNodes.Num(),
						Delta,
						*FrameGroupKeys[Side->PushedGroup],
						*FrameGroupKeys[Side->KeptGroup]
					)
				);
				const auto InRows = [&Side](const double Y) { return Y >= Side->BandTop && Y <= Side->BandBottom; };
				TSet<const UEdGraphNode*> Moved;
				for (const int32 NodeIndex : Side->MovedNodes)
				{
					UEdGraphNode* Node = FrameNodes[NodeIndex];
					Moved.Add(Node);
					FinalNodePositions.FindChecked(Node).X += Delta;
				}
				for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
				{
					if (Moved.Contains(PlannedNode.Node)) { PlannedNode.Position.X += Delta; }
				}
				for (FRerouteLane& Lane : DocumentLanes)
				{
					if (!InRows(Lane.Y)) { continue; }
					if (Lane.Left >= Side->Line) { Lane.Left += Delta; }
					if (Lane.Right >= Side->Line) { Lane.Right += Delta; }
				}
				for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
				{
					if (Bounds.Value.Max.Y < Side->BandTop || Bounds.Value.Min.Y > Side->BandBottom) { continue; }
					if (Bounds.Value.Min.X >= Side->Line) { Bounds.Value.Min.X += Delta; }
					if (Bounds.Value.Max.X >= Side->Line) { Bounds.Value.Max.X += Delta; }
				}
				TSet<FString> ShiftedSideRoutes;
				for (const FAdapterEdgeRecord& Edge : EdgeRecords)
				{
					TArray<FVector2D>* Waypoints = ExecutionRouteWaypoints.Find(Edge.Key);
					const int32* PlannedIndex = PlannedNodeIndices.Find(Edge.OutputPin->GetOwningNodeUnchecked());
					if (Waypoints == nullptr || PlannedIndex == nullptr || ShiftedSideRoutes.Contains(Edge.Key))
					{
						continue;
					}
					ShiftedSideRoutes.Add(Edge.Key);
					const double OffsetY = AnchorOffset.Y
										 + ComponentVerticalShifts.FindRef(PlannedNodes[*PlannedIndex].ComponentIndex);
					for (FVector2D& Waypoint : *Waypoints)
					{
						if (Waypoint.X + AnchorOffset.X >= Side->Line && InRows(Waypoint.Y + OffsetY))
						{
							Waypoint.X += Delta;
						}
					}
				}
				continue;
			}
			const double Line = Shift->Line;
			const double Delta = Shift->Delta;
			for (TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
			{
				if (Planned.Value.Y >= Line) { Planned.Value.Y += Delta; }
			}
			for (FPlannedAdapterNode& PlannedNode : PlannedNodes)
			{
				if (PlannedNode.Position.Y >= Line) { PlannedNode.Position.Y += Delta; }
			}
			for (FRerouteLane& Lane : DocumentLanes)
			{
				if (Lane.Y >= Line) { Lane.Y += Delta; }
			}
			for (TPair<int32, FBox2D>& Bounds : ResolvedComponentBounds)
			{
				if (Bounds.Value.Min.Y >= Line) { Bounds.Value.Min.Y += Delta; }
				if (Bounds.Value.Max.Y >= Line) { Bounds.Value.Max.Y += Delta; }
			}
			TSet<FString> ShiftedRoutes;
			for (const FAdapterEdgeRecord& Edge : EdgeRecords)
			{
				TArray<FVector2D>* Waypoints = ExecutionRouteWaypoints.Find(Edge.Key);
				const int32* PlannedIndex = PlannedNodeIndices.Find(Edge.OutputPin->GetOwningNodeUnchecked());
				if (Waypoints == nullptr || PlannedIndex == nullptr || ShiftedRoutes.Contains(Edge.Key)) { continue; }
				ShiftedRoutes.Add(Edge.Key);
				const double OffsetY = AnchorOffset.Y
									 + ComponentVerticalShifts.FindRef(PlannedNodes[*PlannedIndex].ComponentIndex);
				for (FVector2D& Waypoint : *Waypoints)
				{
					if (Waypoint.Y + OffsetY >= Line) { Waypoint.Y += Delta; }
				}
			}
		}
	}

	// Generated knots are presentation artifacts and do not participate in semantic ranking. Plan
	// their movement before the readability gate so both the gate and the router inspect the exact
	// endpoint-to-waypoint polyline that will be committed. Interpolating the endpoint deltas keeps
	// a validated authored chain attached without changing pin topology.
	TMap<UEdGraphNode*, FVector2D> PlannedGeneratedKnotPositions;
	TMap<FString, TArray<FVector2D>> PlannedGeneratedRouteWaypoints;
	for (FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		Edge.PlannedRouteWaypoints.Reset();
		if (!Edge.bExistingGeneratedRoute || Edge.ExistingGeneratedKnots.IsEmpty()
			|| Edge.ExistingGeneratedKnots.Num() != Edge.ExistingRouteWaypoints.Num())
		{
			continue;
		}

		UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
		UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
		const int32* OutputNodeIndex = NodeRecordIndices.Find(OutputNode);
		const int32* InputNodeIndex = NodeRecordIndices.Find(InputNode);
		const FAdapterPinRecord* OutputPinRecord = PinRecords.Find(Edge.OutputPin);
		const FAdapterPinRecord* InputPinRecord = PinRecords.Find(Edge.InputPin);
		const FVector2D* FinalOutputPosition = FinalNodePositions.Find(OutputNode);
		const FVector2D* FinalInputPosition = FinalNodePositions.Find(InputNode);
		if (OutputNodeIndex == nullptr || InputNodeIndex == nullptr || OutputPinRecord == nullptr
			|| InputPinRecord == nullptr || FinalOutputPosition == nullptr || FinalInputPosition == nullptr)
		{
			continue;
		}

		const FVector2D OriginalOutputAnchor = NodeRecords[*OutputNodeIndex].OriginalPosition + OutputPinRecord->Offset;
		const FVector2D OriginalInputAnchor = NodeRecords[*InputNodeIndex].OriginalPosition + InputPinRecord->Offset;
		const FVector2D OutputDelta = *FinalOutputPosition + OutputPinRecord->Offset - OriginalOutputAnchor;
		const FVector2D InputDelta = *FinalInputPosition + InputPinRecord->Offset - OriginalInputAnchor;
		Edge.PlannedRouteWaypoints.Reserve(Edge.ExistingGeneratedKnots.Num());
		for (int32 KnotIndex = 0; KnotIndex < Edge.ExistingGeneratedKnots.Num(); ++KnotIndex)
		{
			UEdGraphNode* Knot = Edge.ExistingGeneratedKnots[KnotIndex];
			const FVector2D OriginalKnotTopLeft(static_cast<double>(Knot->NodePosX), static_cast<double>(Knot->NodePosY));
			const FVector2D CenterOffset = Edge.ExistingRouteWaypoints[KnotIndex] - OriginalKnotTopLeft;
			const double Alpha = static_cast<double>(KnotIndex + 1)
							   / static_cast<double>(Edge.ExistingGeneratedKnots.Num() + 1);
			const FVector2D InterpolatedDelta = FMath::Lerp(OutputDelta, InputDelta, Alpha);
			// Preserve the router's exact first-pass waypoint. Snapping the absolute center here can
			// shift an already valid knot on pass two when an endpoint-aligned channel is intentionally
			// off the editor's fine grid. Snap only the displacement caused by endpoint movement.
			const FVector2D SnappedDelta(
				FMath::GridSnap(InterpolatedDelta.X, GridSize), FMath::GridSnap(InterpolatedDelta.Y, GridSize)
			);
			const FVector2D PlannedCenter = Edge.ExistingRouteWaypoints[KnotIndex] + SnappedDelta;
			const FVector2D UnroundedKnotTopLeft = PlannedCenter - CenterOffset;
			const FVector2D PlannedKnotTopLeft{
				static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.X)),
				static_cast<double>(FMath::RoundToInt(UnroundedKnotTopLeft.Y)),
			};
			// NodePos is integer-valued. Derive the measured waypoint from that exact applied
			// top-left so the acceptance gate and the committed graph cannot disagree by a pixel.
			const FVector2D AppliedCenter = PlannedKnotTopLeft + CenterOffset;

			if (const FVector2D* ExistingPosition = PlannedGeneratedKnotPositions.Find(Knot))
			{
				if (!ExistingPosition->Equals(PlannedKnotTopLeft))
				{
					Result.Status = EK2FormatStatus::LayoutFailed;
					Result.Message =
						TEXT("A generated reroute node belonged to conflicting logical routes; no graph state was changed.");
					return Result;
				}
			}
			else
			{
				PlannedGeneratedKnotPositions.Add(Knot, PlannedKnotTopLeft);
				FinalNodePositions.Add(Knot, PlannedKnotTopLeft);
				PlannedNodeSizes.Add(Knot, ResolveNodeSize(*Knot, Geometry));
			}
			Edge.PlannedRouteWaypoints.Add(AppliedCenter);
		}
		PlannedGeneratedRouteWaypoints.Add(Edge.Key, Edge.PlannedRouteWaypoints);
	}
	for (FAdapterEdgeRecord& ReadabilityEdge : ReadabilityEdgeRecords)
	{
		if (const TArray<FVector2D>* PlannedWaypoints = PlannedGeneratedRouteWaypoints.Find(ReadabilityEdge.Key))
		{
			ReadabilityEdge.PlannedRouteWaypoints = *PlannedWaypoints;
		}
	}

	for (const TPair<UEdGraphNode*, FVector2D>& Planned : FinalNodePositions)
	{
		if (Planned.Key != nullptr) { Result.PrimaryCandidatePositions.Add(Planned.Key->GetFName(), Planned.Value); }
	}
	TMap<UEdGraphNode*, FVector2D> OriginalNodePositions;
	OriginalNodePositions.Reserve(NodeRecords.Num() + StationaryReadabilityPositions.Num());
	for (const FAdapterNodeRecord& Node : NodeRecords)
	{
		OriginalNodePositions.Add(Node.Node, Node.OriginalPosition);
	}
	TMap<UEdGraphNode*, FVector2D> CandidateReadabilityPositions = FinalNodePositions;
	for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
	{
		OriginalNodePositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		if (!CandidateReadabilityPositions.Contains(StationaryPosition.Key))
		{
			CandidateReadabilityPositions.Add(StationaryPosition.Key, StationaryPosition.Value);
		}
	}
	// Tidy from Document: a pushed-apart subsection keeps its drawing whatever the later Document passes did,
	// moved only by its block's shift (read from a planned member).
	if (TidyPinnedPositions != nullptr && !TidyPinnedPositions->IsEmpty())
	{
		TMap<UEdGraphNode*, FVector2D> BlockShifts;
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			const FVector2D* PinnedPosition = TidyPinnedPositions->Find(PlannedNode.Node);
			if (PinnedPosition == nullptr) { continue; }
			const FVector2D Shift(
				ComponentHorizontalShifts.FindRef(PlannedNode.ComponentIndex),
				ComponentVerticalShifts.FindRef(PlannedNode.ComponentIndex)
			);
			BlockShifts.Add(PlannedNode.Node, Shift);
		}
		for (const TPair<UEdGraphNode*, FVector2D>& Pin : *TidyPinnedPositions)
		{
			FVector2D* Final = FinalNodePositions.Find(Pin.Key);
			if (Final == nullptr) { continue; }
			const FVector2D* Shift = BlockShifts.Find(Pin.Key);
			if (Shift == nullptr)
			{
				for (const UEdGraphPin* GraphPin : Pin.Key->Pins)
				{
					for (const UEdGraphPin* Linked : GraphPin != nullptr ? GraphPin->LinkedTo : TArray<UEdGraphPin*>())
					{
						if (Shift == nullptr && Linked != nullptr)
						{
							Shift = BlockShifts.Find(Linked->GetOwningNodeUnchecked());
						}
					}
				}
			}
			*Final = Pin.Value + (Shift != nullptr ? *Shift : FVector2D::ZeroVector);
		}
		for (const FAdapterEdgeRecord& Edge : EdgeRecords)
		{
			if (TidyPinnedPositions->Contains(Edge.OutputPin->GetOwningNodeUnchecked())
				|| TidyPinnedPositions->Contains(Edge.InputPin->GetOwningNodeUnchecked()))
			{
				ExecutionRouteWaypoints.Remove(Edge.Key);
			}
		}
		CandidateReadabilityPositions = FinalNodePositions;
		for (const TPair<UEdGraphNode*, FVector2D>& StationaryPosition : StationaryReadabilityPositions)
		{
			CandidateReadabilityPositions.FindOrAdd(StationaryPosition.Key, StationaryPosition.Value);
		}
	}
	// Tidy from Document: a subsection whose authored drawing is no worse than its Document drawing on overlaps,
	// backward exec wires, bent main wires and wires under nodes keeps its authored place. Plan again without it,
	// before any edit, so press one draws what press two would draw.
	if (bTidyFromDocument && !bTidyKeptDecided)
	{
		TMap<UEdGraphNode*, int32> SectionOf;
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			if (!PlannedNode.Node->IsA<UK2Node_Knot>()) { SectionOf.Add(PlannedNode.Node, PlannedNode.ComponentIndex); }
		}
		for (const FAdapterNodeRecord& Record : NodeRecords)
		{
			if (!Record.Node->IsA<UK2Node_Knot>() || SectionOf.Contains(Record.Node)) { continue; }
			TArray<const UEdGraphNode*> Pending{ Record.Node };
			TSet<const UEdGraphNode*> Visited{ Record.Node };
			int32 Section = INDEX_NONE;
			bool bOneSection = true;
			while (!Pending.IsEmpty() && bOneSection)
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
						bOneSection &= OtherSection != nullptr && (Section == INDEX_NONE || Section == *OtherSection);
						if (OtherSection != nullptr) { Section = *OtherSection; }
					}
				}
			}
			if (bOneSection && Section != INDEX_NONE) { SectionOf.Add(Record.Node, Section); }
		}
		TMap<int32, TSet<UEdGraphNode*>> SectionNodes;
		for (const TPair<UEdGraphNode*, int32>& Pair : SectionOf)
		{
			SectionNodes.FindOrAdd(Pair.Value).Add(Pair.Key);
		}
		TSet<UEdGraphNode*> Kept;
		TMap<UEdGraphNode*, FVector2D> Pinned;
		TArray<FString> SectionDiagnostics;
		int32 KeptSections = 0;
		int32 PushedSections = 0;
		for (const TPair<int32, TSet<UEdGraphNode*>>& Section : SectionNodes)
		{
			TArray<FAdapterNodeRecord> SectionRecords;
			for (const FAdapterNodeRecord& Record : NodeRecords)
			{
				if (Section.Value.Contains(Record.Node)) { SectionRecords.Add(Record); }
			}
			// Push apart: top to bottom, a node that overlaps an earlier one moves down just clear of it, on the
			// grid. A kept section is judged and drawn in this pushed state, so press two finds it unchanged.
			TMap<UEdGraphNode*, FVector2D> SectionPositions = OriginalNodePositions;
			bool bPushed = false;
			{
				TArray<const FAdapterNodeRecord*> Order;
				for (const FAdapterNodeRecord& Record : SectionRecords)
				{
					if (!Record.Node->IsA<UK2Node_Knot>()) { Order.Add(&Record); }
				}
				Order.Sort(
					[](const FAdapterNodeRecord& A, const FAdapterNodeRecord& B)
					{
						if (A.OriginalPosition.Y != B.OriginalPosition.Y)
						{
							return A.OriginalPosition.Y < B.OriginalPosition.Y;
						}
						if (A.OriginalPosition.X != B.OriginalPosition.X)
						{
							return A.OriginalPosition.X < B.OriginalPosition.X;
						}
						return A.Key < B.Key;
					}
				);
				TArray<FBox2D> PlacedBoxes;
				for (const FAdapterNodeRecord* Record : Order)
				{
					FVector2D Position = Record->OriginalPosition;
					for (bool bMoved = true; bMoved;)
					{
						bMoved = false;
						const FBox2D Box = MakeNodeBox(Position, Record->Size);
						for (const FBox2D& Other : PlacedBoxes)
						{
							if (HasPositiveAreaIntersection(Box, Other))
							{
								Position.Y = FMath::CeilToDouble((Other.Max.Y + GridSize) / GridSize) * GridSize;
								bMoved = true;
								break;
							}
						}
					}
					PlacedBoxes.Add(MakeNodeBox(Position, Record->Size));
					if (!Position.Equals(Record->OriginalPosition))
					{
						SectionPositions.FindChecked(Record->Node) = Position;
						bPushed = true;
					}
				}
			}
			TArray<FAdapterEdgeRecord> SectionEdges;
			for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
			{
				if (Edge.OutputPin != nullptr && Edge.InputPin != nullptr
					&& Section.Value.Contains(Edge.OutputPin->GetOwningNodeUnchecked())
					&& Section.Value.Contains(Edge.InputPin->GetOwningNodeUnchecked()))
				{
					// Judged as plain wires: the reroutes this formatter generated on press one must not change the
					// decision on press two.
					FAdapterEdgeRecord& SectionEdge = SectionEdges.Add_GetRef(Edge);
					SectionEdge.bExistingGeneratedRoute = false;
					SectionEdge.ExistingGeneratedKnots.Reset();
					SectionEdge.ExistingRouteWaypoints.Reset();
				}
			}
			const FReadabilityMetrics Authored = MeasureReadability(
				SectionRecords, SectionEdges, PinRecords, SectionPositions, Settings.K2RoutingPlanningWorkBudget, LayoutCellSize
			);
			const FReadabilityMetrics Planned = MeasureReadability(
				SectionRecords, SectionEdges, PinRecords, CandidateReadabilityPositions, Settings.K2RoutingPlanningWorkBudget, LayoutCellSize
			);
			// Rebuild only when the Document drawing removes a defect and adds no crossing; otherwise keep.
			const auto Defects = [](const FReadabilityMetrics& Metrics)
			{
				return Metrics.VisibleOverlapPairCount + Metrics.BackwardExecutionEdgeCount
					 + Metrics.NonStraightPreferredExecutionEdgeCount + Metrics.WiresThroughNodes.Num();
			};
			const auto Crossings = [](const FReadabilityMetrics& Metrics)
			{ return Metrics.ExecutionWireCrossingCount + Metrics.DataWireCrossingCount; };
			const bool bMeasured = !Authored.bWorkBudgetExhausted && !Planned.bWorkBudgetExhausted;
			const bool bRebuild = !bMeasured
							   || (Defects(Planned) < Defects(Authored) && Crossings(Planned) <= Crossings(Authored));
			SectionDiagnostics.Add(
				FString::Printf(
					TEXT(
						"Tidy from Document: section %d (%d nodes) authored defects %d (overlap %d, backward %d, bent "
						"%d, under %d) "
						"crossings %d; document defects %d (overlap %d, backward %d, bent %d, under %d) crossings %d; "
						"%s."
					),
					Section.Key,
					Section.Value.Num(),
					Defects(Authored),
					Authored.VisibleOverlapPairCount,
					Authored.BackwardExecutionEdgeCount,
					Authored.NonStraightPreferredExecutionEdgeCount,
					Authored.WiresThroughNodes.Num(),
					Crossings(Authored),
					Defects(Planned),
					Planned.VisibleOverlapPairCount,
					Planned.BackwardExecutionEdgeCount,
					Planned.NonStraightPreferredExecutionEdgeCount,
					Planned.WiresThroughNodes.Num(),
					Crossings(Planned),
					!bMeasured ? TEXT("rebuild (budget)")
					: bRebuild ? TEXT("rebuild")
							   : TEXT("keep")
				)
			);
			// A kept subsection stays in scope as a pinned block: its drawing is fixed, the block may move.
			if (!bRebuild)
			{
				for (UEdGraphNode* Node : Section.Value)
				{
					Pinned.Add(Node, SectionPositions.FindChecked(Node));
				}
				++(bPushed ? PushedSections : KeptSections);
			}
		}
		if (!Kept.IsEmpty() || !Pinned.IsEmpty())
		{
			TSet<UEdGraphNode*> RemainingScope;
			bool bAnyNodeLeft = false;
			for (UEdGraphNode* Node : Scope)
			{
				if (Node == nullptr || Kept.Contains(Node)) { continue; }
				if (const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Node))
				{
					bool bHasMember = false;
					bool bAllKept = true;
					for (UEdGraphNode* Member : Scope)
					{
						if (Member == nullptr || Member == Node || Member->IsA<UEdGraphNode_Comment>()
							|| !IsCommentMember(*Comment, *Member))
						{
							continue;
						}
						bHasMember = true;
						bAllKept &= Kept.Contains(Member);
					}
					if (bHasMember && bAllKept) { continue; }
				}
				else
				{
					bAnyNodeLeft = true;
				}
				RemainingScope.Add(Node);
			}
			const FString KeptDiagnostic = FString::Printf(
				TEXT("Tidy from Document: kept %d and pushed apart %d of %d subsection(s) in their authored place."),
				KeptSections,
				PushedSections,
				SectionNodes.Num()
			);
			if (!bAnyNodeLeft)
			{
				FK2FormatResult KeptResult;
				KeptResult.Status = EK2FormatStatus::NoChanges;
				KeptResult.Message = TEXT("Every subsection already meets the Tidy checks; no graph state was changed.");
				KeptResult.Diagnostics.Add(KeptDiagnostic);
				KeptResult.Diagnostics.Append(SectionDiagnostics);
				return KeptResult;
			}
			FK2FormatResult Replanned = FormatInternal(
				GraphEditor, Graph, Geometry, RemainingScope, bRouteWires, Settings, AbsorbedMembers, MembershipPass, &Pinned
			);
			Replanned.Diagnostics.Insert(SectionDiagnostics, 0);
			Replanned.Diagnostics.Insert(KeptDiagnostic, 0);
			return Replanned;
		}
		Result.Diagnostics.Append(SectionDiagnostics);
	}
	const FReadabilityMetrics OriginalReadability = MeasureReadability(
		ReadabilityNodeRecords, ReadabilityEdgeRecords, PinRecords, OriginalNodePositions, Settings.K2RoutingPlanningWorkBudget, LayoutCellSize
	);
	const FPhysicalWireNodeMetrics OriginalPhysicalWireNodes =
		MeasurePhysicalWireNodeIntersections(Graph, Geometry, OriginalNodePositions, Settings.K2RoutingPlanningWorkBudget);
	const FReadabilityEvaluationContext ReadabilityContext{
		ReadabilityNodeRecords,
		NodeRecords,
		ReadabilityEdgeRecords,
		PinRecords,
		OriginalNodePositions,
		OriginalReadability,
		Settings.K2RoutingPlanningWorkBudget,
		LayoutCellSize,
		bPreserveHumanLayout,
	};
	FCandidateReadabilityEvaluation CandidateEvaluation =
		EvaluateReadabilityCandidate(ReadabilityContext, CandidateReadabilityPositions, true);
	FReadabilityMetrics CandidateReadability = CandidateEvaluation.Metrics;
	FString ReadabilityRegression = CandidateEvaluation.Regression;
	FPhysicalWireNodeMetrics CandidatePhysicalWireNodes = MeasurePhysicalWireNodeIntersections(
		Graph, Geometry, CandidateReadabilityPositions, Settings.K2RoutingPlanningWorkBudget
	);
	if (const FString PhysicalRegression =
			FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, CandidatePhysicalWireNodes);
		!PhysicalRegression.IsEmpty())
	{
		ReadabilityRegression = PhysicalRegression;
	}
	{
		TMap<const UEdGraphNode*, int32> PlannedComponents;
		for (const FPlannedAdapterNode& PlannedNode : PlannedNodes)
		{
			PlannedComponents.Add(PlannedNode.Node, PlannedNode.ComponentIndex);
		}
		if (FString Analysis = DescribeNewWireNodeHits(
				OriginalPhysicalWireNodes, CandidatePhysicalWireNodes, ExecutionRanks, PlannedComponents
			);
			!Analysis.IsEmpty())
		{
			Result.Diagnostics.Add(MoveTemp(Analysis));
		}
		if (CandidateReadability.BackwardDataDistance > OriginalReadability.BackwardDataDistance + LayoutCellSize)
		{
			TArray<TPair<double, FString>> Grown;
			for (const TPair<FString, double>& Edge : CandidateReadability.BackwardDataDistances)
			{
				const double Before = OriginalReadability.BackwardDataDistances.FindRef(Edge.Key);
				if (Edge.Value > Before + ReadabilityEpsilon) { Grown.Emplace(Edge.Value - Before, Edge.Key); }
			}
			Grown.Sort([](const TPair<double, FString>& A, const TPair<double, FString>& B) { return A.Key > B.Key; });
			TArray<FString> Lines;
			for (int32 Index = 0; Index < FMath::Min(4, Grown.Num()); ++Index)
			{
				Lines.Add(FString::Printf(TEXT("+%.0f %s"), Grown[Index].Key, *Grown[Index].Value));
			}
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Backward data analysis: distance %.0f->%.0f; largest growth %s"),
					OriginalReadability.BackwardDataDistance,
					CandidateReadability.BackwardDataDistance,
					*FString::Join(Lines, TEXT(" ; "))
				)
			);
		}
	}
	bool bUsedConservativeFallback = false;
	TArray<FRerouteEdge> RerouteEdges;
	TArray<FRerouteObstacle> RerouteObstacles;
	// Seeds the router from the current candidate positions; it only reads planning state.
	const auto BuildRerouteInputs = [&](const bool bReportDiagnostics)
	{
		RerouteEdges.Reset();
		RerouteObstacles.Reset();
		// Seed routing with the complete graph-wide wire field used by the readability gate.
		// Out-of-scope edges are skipped for mutation by the router, but their rendered paths
		// remain reservations so a newly routed selected wire cannot cross them after acceptance.
		RerouteEdges.Reserve(ReadabilityEdgeRecords.Num() + ValidatedGeneratedRoutes.Num());
		TSet<FString> AddedRerouteKeys;
		for (const FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
		{
			UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
			const FVector2D* OutputPosition = CandidateReadabilityPositions.Find(OutputNode);
			const FVector2D* InputPosition = CandidateReadabilityPositions.Find(InputNode);
			const FAdapterPinRecord* OutputPinRecord = PinRecords.Find(Edge.OutputPin);
			const FAdapterPinRecord* InputPinRecord = PinRecords.Find(Edge.InputPin);
			if (OutputPosition == nullptr || InputPosition == nullptr || OutputPinRecord == nullptr
				|| InputPinRecord == nullptr)
			{
				continue;
			}

			FRerouteEdge& RerouteEdge = RerouteEdges.AddDefaulted_GetRef();
			RerouteEdge.OutputPin = Edge.OutputPin;
			RerouteEdge.InputPin = Edge.InputPin;
			RerouteEdge.OutputAnchor = *OutputPosition + OutputPinRecord->Offset;
			RerouteEdge.InputAnchor = *InputPosition + InputPinRecord->Offset;
			RerouteEdge.StableKey = Edge.Key;
			AddedRerouteKeys.Add(Edge.Key);
			RerouteEdge.bExecution = Edge.bExecution;
			RerouteEdge.bReverseOutputTangent =
				ShouldReverseKnotTangent(OutputNode, PinRecords, CandidateReadabilityPositions);
			RerouteEdge.bReverseInputTangent =
				ShouldReverseKnotTangent(InputNode, PinRecords, CandidateReadabilityPositions);
			RerouteEdge.bExistingGeneratedRoute = Edge.bExistingGeneratedRoute;
			// Input wires may cross nodes, so they get no new reroutes; their paths still reserve space.
			// An authored lane chain was placed on its lane already; the router must not add to it.
			RerouteEdge.bReservationOnly = !Scope.Contains(OutputNode) || !Scope.Contains(InputNode)
										|| (!Edge.bExistingGeneratedRoute && IsInputWire(*Edge.OutputPin, *Edge.InputPin))
										|| AuthoredLaneKnots.Contains(OutputNode) || AuthoredLaneKnots.Contains(InputNode)
										|| StaircaseExecEdgeKeys.Contains(Edge.Key);
			if (Edge.bExistingGeneratedRoute)
			{
				RerouteEdge.PreferredWaypoints = !Edge.PlannedRouteWaypoints.IsEmpty() ? Edge.PlannedRouteWaypoints
																					   : Edge.ExistingRouteWaypoints;
				if (RerouteEdge.PreferredWaypoints.IsEmpty() && bReportDiagnostics)
				{
					Result.Diagnostics.Add(
						FString::Printf(TEXT("Could not validate the generated reroute chain for '%s'."), *Edge.Key)
					);
				}
			}
			else if (Edge.bExecution && !bUsedConservativeFallback)
			{
				if (const TArray<FVector2D>* CoreWaypoints = ExecutionRouteWaypoints.Find(Edge.Key))
				{
					const int32* PlannedOutputIndex = PlannedNodeIndices.Find(OutputNode);
					if (PlannedOutputIndex != nullptr)
					{
						const int32 ComponentIndex = PlannedNodes[*PlannedOutputIndex].ComponentIndex;
						const FVector2D RouteOffset = AnchorOffset
													+ FVector2D(0.0, ComponentVerticalShifts.FindRef(ComponentIndex));
						if (Style.bColumnReroutes && !CoreWaypoints->IsEmpty())
						{
							// The router builds the column-edge chain itself; only the reserved lane is needed.
							RerouteEdge.PreferredLaneY = (*CoreWaypoints)[0].Y + RouteOffset.Y;
						}
						else
						{
							RerouteEdge.PreferredWaypoints.Reserve(CoreWaypoints->Num());
							for (const FVector2D& Waypoint : *CoreWaypoints)
							{
								RerouteEdge.PreferredWaypoints.Add(Waypoint + RouteOffset);
							}
						}
					}
				}
			}
			if (Style.bColumnReroutes && !Edge.bExistingGeneratedRoute && !bUsedConservativeFallback)
			{
				const int32* PlannedOutputIndex = PlannedNodeIndices.Find(OutputNode);
				const int32* PlannedInputIndex = PlannedNodeIndices.Find(InputNode);
				if (PlannedOutputIndex != nullptr && PlannedInputIndex != nullptr)
				{
					// A wire spans the columns of both endpoint subsections that lie strictly between its
					// pins; a backward wire visits the same spans right to left.
					const int32 OutputComponent = PlannedNodes[*PlannedOutputIndex].ComponentIndex;
					const int32 InputComponent = PlannedNodes[*PlannedInputIndex].ComponentIndex;
					const bool bBackwardWire = RerouteEdge.InputAnchor.X <= RerouteEdge.OutputAnchor.X;
					const double SpanLeft = bBackwardWire ? RerouteEdge.InputAnchor.X : RerouteEdge.OutputAnchor.X;
					const double SpanRight = bBackwardWire ? RerouteEdge.OutputAnchor.X : RerouteEdge.InputAnchor.X;
					TArray<FVector2D> Spans;
					for (const K2Layout::FPlannedColumn& Column : LayoutPlan.Columns)
					{
						if (Column.ComponentIndex != OutputComponent && Column.ComponentIndex != InputComponent)
						{
							continue;
						}
						const double Left = Column.Left + AnchorOffset.X;
						const double Right = Column.Right + AnchorOffset.X;
						if (Left > SpanLeft && Right < SpanRight) { Spans.Add(FVector2D(Left, Right)); }
					}
					Spans.Sort([](const FVector2D& A, const FVector2D& B) { return A.X < B.X; });
					for (const FVector2D& Span : Spans)
					{
						// Columns of two subsections can overlap; one knot pair per merged span keeps knots apart.
						if (!RerouteEdge.ColumnSpans.IsEmpty()
							&& Span.X <= RerouteEdge.ColumnSpans.Last().Y + 2.0 * RerouteKnotWidth)
						{
							RerouteEdge.ColumnSpans.Last().Y = FMath::Max(RerouteEdge.ColumnSpans.Last().Y, Span.Y);
						}
						else
						{
							RerouteEdge.ColumnSpans.Add(Span);
						}
					}
					if (bBackwardWire || OutputComponent != InputComponent)
					{
						for (const int32 Component : { InputComponent, OutputComponent })
						{
							if (const FBox2D* Bounds = ResolvedComponentBounds.Find(Component))
							{
								RerouteEdge.GutterLanesY.AddUnique(Bounds->Max.Y + LayoutCellSize);
								RerouteEdge.GutterLanesY.AddUnique(Bounds->Min.Y - LayoutCellSize);
							}
						}
					}
				}
			}
			const int32* OutputRank = ExecutionRanks.Find(OutputNode);
			const int32* InputRank = ExecutionRanks.Find(InputNode);
			if (OutputRank != nullptr && InputRank != nullptr && *OutputRank != INDEX_NONE && *InputRank != INDEX_NONE)
			{
				RerouteEdge.RankSpan = FMath::Abs(*InputRank - *OutputRank);
			}
			else
			{
				const double RankWidth = FMath::Max(1.0, static_cast<double>(Settings.K2HorizontalSpacing));
				RerouteEdge.RankSpan =
					FMath::RoundToInt(FMath::Abs(RerouteEdge.InputAnchor.X - RerouteEdge.OutputAnchor.X) / RankWidth);
			}
		}

		const auto ResolveRoutePinOffset = [&Geometry, &PinRecords](UEdGraphPin& Pin)
		{
			if (const FAdapterPinRecord* Existing = PinRecords.Find(&Pin)) { return Existing->Offset; }
			UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
			const FVector2D NodeSize = ResolveNodeSize(*Node, Geometry);
			int32 DirectionOrdinal = 0;
			for (UEdGraphPin* CandidatePin : Node->Pins)
			{
				if (CandidatePin == &Pin) { break; }
				if (CandidatePin != nullptr && CandidatePin->Direction == Pin.Direction) { ++DirectionOrdinal; }
			}
			return ResolvePinOffset(Pin, Geometry, NodeSize, DirectionOrdinal);
		};
		TArray<FString> ValidatedRouteKeys;
		ValidatedGeneratedRoutes.GetKeys(ValidatedRouteKeys);
		ValidatedRouteKeys.Sort();
		for (const FString& StableKey : ValidatedRouteKeys)
		{
			if (AddedRerouteKeys.Contains(StableKey)) { continue; }
			const FValidatedGeneratedRoute& ExistingRoute = ValidatedGeneratedRoutes.FindChecked(StableKey);
			UEdGraphNode* OutputNode = ExistingRoute.OutputPin->GetOwningNodeUnchecked();
			UEdGraphNode* InputNode = ExistingRoute.InputPin->GetOwningNodeUnchecked();
			const FVector2D OutputPosition =
				FinalNodePositions.Contains(OutputNode)
					? FinalNodePositions.FindChecked(OutputNode)
					: FVector2D(static_cast<double>(OutputNode->NodePosX), static_cast<double>(OutputNode->NodePosY));
			const FVector2D InputPosition =
				FinalNodePositions.Contains(InputNode)
					? FinalNodePositions.FindChecked(InputNode)
					: FVector2D(static_cast<double>(InputNode->NodePosX), static_cast<double>(InputNode->NodePosY));
			FRerouteEdge& Reservation = RerouteEdges.AddDefaulted_GetRef();
			Reservation.OutputPin = ExistingRoute.OutputPin;
			Reservation.InputPin = ExistingRoute.InputPin;
			Reservation.OutputAnchor = OutputPosition + ResolveRoutePinOffset(*ExistingRoute.OutputPin);
			Reservation.InputAnchor = InputPosition + ResolveRoutePinOffset(*ExistingRoute.InputPin);
			Reservation.StableKey = StableKey;
			Reservation.PreferredWaypoints = ExistingRoute.Waypoints;
			Reservation.bExecution = IsExecutionPin(*ExistingRoute.OutputPin);
			Reservation.bReverseOutputTangent =
				ShouldReverseKnotTangent(OutputNode, PinRecords, CandidateReadabilityPositions);
			Reservation.bReverseInputTangent =
				ShouldReverseKnotTangent(InputNode, PinRecords, CandidateReadabilityPositions);
			Reservation.bExistingGeneratedRoute = true;
		}

		RerouteObstacles.Reserve(Graph.Nodes.Num());
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode* GraphNode = GraphNodePointer.Get();
			if (GraphNode == nullptr || GraphNode->IsA<UEdGraphNode_Comment>()) { continue; }
			FRerouteObstacle& Obstacle = RerouteObstacles.AddDefaulted_GetRef();
			Obstacle.Node = GraphNode;
			if (const FVector2D* Position = FinalNodePositions.Find(GraphNode))
			{
				Obstacle.Bounds = MakeNodeBox(*Position, PlannedNodeSizes.FindChecked(GraphNode));
			}
			else
			{
				Obstacle.Bounds = ResolveCurrentNodeBounds(*GraphNode, Geometry);
			}
		}
	};

	const auto MakeRerouteSettings = [&Settings, &Style, bTidyFromDocument]()
	{
		FRerouteSettings RerouteSettings;
		RerouteSettings.ObstacleClearance = static_cast<double>(Settings.K2ObstacleClearance);
		RerouteSettings.ChannelSpacing = static_cast<double>(Settings.K2RoutingChannelSpacing);
		RerouteSettings.MaxKnotsPerWire = Style.MaxRerouteKnotsPerWire > 0 ? Style.MaxRerouteKnotsPerWire
																		   : Settings.K2MaxGeneratedKnots;
		RerouteSettings.LongDataWireRankThreshold = Settings.K2LongDataWireRankThreshold;
		RerouteSettings.PlanningWorkBudget = Settings.K2RoutingPlanningWorkBudget;
		RerouteSettings.bRouteDataWires = Settings.bRouteDataWires;
		RerouteSettings.bColumnReroutes = Style.bColumnReroutes;
		RerouteSettings.bReplaceExclusiveSourceLink = CVarExperimentExecRerouteInstall.GetValueOnAnyThread() != 0;
		// WORKAROUND: Tidy moves these merge lanes one cell on press two (BP_AdvancedInteract, tidy_v2ac).
		RerouteSettings.bAllowMergeInputs = CVarExperimentMergeReroutes.GetValueOnAnyThread() != 0 && !bTidyFromDocument;
		return RerouteSettings;
	};

	// Document has no fallback (Docs/FORMATTING_STYLES.md, Style 1): a comparison with the authored
	// drawing is a report, never a veto. Tidy keeps the authored-graph gate and its fallback.
	if (!bPreserveHumanLayout && !ReadabilityRegression.IsEmpty())
	{
		Result.Diagnostics.Add(FString::Printf(TEXT("Report: compared with the authored graph, %s."), *ReadabilityRegression));
		ReadabilityRegression.Reset();
	}
	const FString PrimaryReadabilityRegression = ReadabilityRegression;
	const bool bPrimaryLayoutRejected = !PrimaryReadabilityRegression.IsEmpty();
	if (bPrimaryLayoutRejected)
	{
		const auto RebuildFallbackPreferredPositions = [&LayoutSnapshot,
														&LayoutSettings,
														&NodesByKey,
														&NodeRecords,
														&EdgeRecords,
														&PinRecords,
														&CandidateReadabilityPositions,
														bPreserveHumanLayout](
														   const TMap<UEdGraphNode*, FVector2D>& AcceptedPositions,
														   TMap<UEdGraphNode*, FVector2D>& OutPreferredPositions
													   )
		{
			if (!bPreserveHumanLayout)
			{
				OutPreferredPositions = CandidateReadabilityPositions;
				return true;
			}

			K2Layout::FGraphSnapshot RefinedSnapshot = LayoutSnapshot;
			for (K2Layout::FNodeSnapshot& Node : RefinedSnapshot.Nodes)
			{
				UEdGraphNode* const* GraphNode = NodesByKey.Find(Node.Key.Value);
				const FVector2D* AcceptedPosition = GraphNode != nullptr ? AcceptedPositions.Find(*GraphNode) : nullptr;
				if (GraphNode == nullptr || AcceptedPosition == nullptr) { return false; }
				Node.OriginalPosition = *AcceptedPosition;
				Node.bHasOriginalPosition = true;
			}

			const K2Layout::FLayoutPlan RefinedPlan = K2Layout::BuildLayout(RefinedSnapshot, LayoutSettings);
			if (RefinedPlan.HasErrors() || RefinedPlan.Nodes.Num() != RefinedSnapshot.Nodes.Num()) { return false; }

			OutPreferredPositions = AcceptedPositions;
			for (const K2Layout::FPlannedNodePosition& PlannedNode : RefinedPlan.Nodes)
			{
				UEdGraphNode* const* GraphNode = NodesByKey.Find(PlannedNode.Node.Value);
				if (GraphNode == nullptr) { return false; }
				if ((*GraphNode)->IsA<UK2Node_Knot>()) { continue; }
				OutPreferredPositions.FindOrAdd(*GraphNode) = FVector2D{
					static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X)),
					static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y)),
				};
			}

			const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
				BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, OutPreferredPositions);
			for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
			{
				OutPreferredPositions.FindOrAdd(Alignment.Key) = Alignment.Value;
			}
			return true;
		};
		const FFallbackShapeLimits FallbackShapeLimits = BuildFallbackShapeLimits(
			NodeRecords, EdgeRecords, PinRecords, OriginalNodePositions, CandidateReadabilityPositions, LayoutCellSize
		);
		// The comment guard below the fallback judges only its final layout and refuses the whole
		// format when a comment would capture a node. Judge every fallback step by the same rule, so a
		// step that would trip it is skipped instead of discarding every other accepted step.
		struct FFallbackComment
		{
			const UEdGraphNode_Comment* Comment = nullptr;
			FBox2D OriginalBounds = FBox2D(EForceInit::ForceInit);
			TSet<const UEdGraphNode*> Members;
		};
		TArray<FFallbackComment> FallbackComments;
		TMap<const UEdGraphNode*, FVector2D> FallbackNodeSizes;
		for (const FAdapterNodeRecord& Node : NodeRecords)
		{
			FallbackNodeSizes.Add(Node.Node, Node.Size);
		}
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			const UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(Pointer.Get());
			if (Comment == nullptr) { continue; }
			FFallbackComment& Record = FallbackComments.AddDefaulted_GetRef();
			Record.Comment = Comment;
			Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
			for (const TObjectPtr<UEdGraphNode>& CandidatePointer : Graph.Nodes)
			{
				const UEdGraphNode* Candidate = CandidatePointer.Get();
				if (Candidate != nullptr && !ValidatedGeneratedKnots.Contains(Candidate)
					&& IsCommentMember(*Comment, *Candidate))
				{
					Record.Members.Add(Candidate);
				}
			}
		}
		// Inner comments first: an outer comment's bounds include its nested comments' bounds.
		FallbackComments.Sort(
			[](const FFallbackComment& Left, const FFallbackComment& Right)
			{
				const double LeftArea = Left.OriginalBounds.GetArea();
				const double RightArea = Right.OriginalBounds.GetArea();
				return LeftArea != RightArea ? LeftArea < RightArea : Left.Comment->GetName() < Right.Comment->GetName();
			}
		);
		const auto FindCommentViolation =
			[&Graph, &Geometry, &Settings, &ValidatedGeneratedKnots, &FallbackComments, &FallbackNodeSizes, GridSize](
				const TMap<UEdGraphNode*, FVector2D>& Positions, const TSet<FString>& Ignored, TSet<FString>* OutAll
			)
		{
			const auto Report = [&Ignored, OutAll](const FString& Violation)
			{
				if (OutAll != nullptr) { OutAll->Add(Violation); }
				return OutAll == nullptr && !Ignored.Contains(Violation);
			};
			const auto NodeBounds = [&Positions, &FallbackNodeSizes, &Geometry](const UEdGraphNode& Node)
			{
				const FVector2D* Position = Positions.Find(const_cast<UEdGraphNode*>(&Node));
				const FVector2D* Size = FallbackNodeSizes.Find(&Node);
				return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
															  : ResolveCurrentNodeBounds(Node, Geometry);
			};
			TMap<const UEdGraphNode*, FBox2D> PlannedCommentBounds;
			for (const FFallbackComment& Record : FallbackComments)
			{
				FBox2D Content(EForceInit::ForceInit);
				for (const UEdGraphNode* Member : Record.Members)
				{
					const FBox2D* Nested = PlannedCommentBounds.Find(Member);
					Content += Nested != nullptr ? *Nested : NodeBounds(*Member);
				}
				FBox2D Planned = Content.bIsValid ? InflateBox(Content, static_cast<double>(Settings.K2CommentPadding))
												  : Record.OriginalBounds;
				Planned.Min.X = FMath::FloorToDouble(Planned.Min.X / GridSize) * GridSize;
				Planned.Min.Y = FMath::FloorToDouble(Planned.Min.Y / GridSize) * GridSize;
				Planned.Max.X = FMath::CeilToDouble(Planned.Max.X / GridSize) * GridSize;
				Planned.Max.Y = FMath::CeilToDouble(Planned.Max.Y / GridSize) * GridSize;
				PlannedCommentBounds.Add(Record.Comment, Planned);
			}
			for (const FFallbackComment& Record : FallbackComments)
			{
				const FBox2D& Planned = PlannedCommentBounds.FindChecked(Record.Comment);
				for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
				{
					const UEdGraphNode* Candidate = Pointer.Get();
					if (Candidate == nullptr || Candidate == Record.Comment || Record.Members.Contains(Candidate)
						|| ValidatedGeneratedKnots.Contains(Candidate))
					{
						continue;
					}
					const FBox2D* CandidateComment = PlannedCommentBounds.Find(Candidate);
					const FBox2D CandidateBounds = CandidateComment != nullptr ? *CandidateComment
																			   : NodeBounds(*Candidate);
					const FBox2D OriginalCandidateBounds = ResolveCurrentNodeBounds(*Candidate, Geometry);
					if (StrictlyContains(Planned, CandidateBounds)
						&& !StrictlyContains(Record.OriginalBounds, OriginalCandidateBounds))
					{
						const FString Violation = FString::Printf(
							TEXT("comment '%s' would capture unrelated node '%s'"),
							*Record.Comment->GetName(),
							*Candidate->GetName()
						);
						if (Report(Violation)) { return Violation; }
					}
					if (CandidateComment == nullptr) { continue; }
					const bool bNested = StrictlyContains(Planned, CandidateBounds)
									  || StrictlyContains(CandidateBounds, Planned);
					if (Planned.Intersect(CandidateBounds) && !bNested
						&& !Record.OriginalBounds.Intersect(OriginalCandidateBounds))
					{
						const FString Violation = FString::Printf(
							TEXT("comment '%s' would overlap comment '%s'"), *Record.Comment->GetName(), *Candidate->GetName()
						);
						if (Report(Violation)) { return Violation; }
					}
				}
			}
			return FString();
		};
		// Only violations the authored layout does not already have count against a step.
		TSet<FString> AuthoredCommentViolations;
		(void)FindCommentViolation(OriginalNodePositions, TSet<FString>(), &AuthoredCommentViolations);
		const auto FindFallbackCommentRegression =
			[&FindCommentViolation, &AuthoredCommentViolations](const TMap<UEdGraphNode*, FVector2D>& Positions)
		{ return FindCommentViolation(Positions, AuthoredCommentViolations, nullptr); };
		const auto FindFallbackPhysicalRegression = [&Graph,
													 &Geometry,
													 &OriginalPhysicalWireNodes,
													 &Settings,
													 &FallbackShapeLimits,
													 &FindFallbackCommentRegression,
													 &NodeRecords,
													 &EdgeRecords,
													 &PinRecords](const TMap<UEdGraphNode*, FVector2D>& Positions)
		{
			if (FString ShapeRegression =
					FindFallbackShapeRegression(FallbackShapeLimits, NodeRecords, EdgeRecords, PinRecords, Positions);
				!ShapeRegression.IsEmpty())
			{
				return ShapeRegression;
			}
			if (FString CommentRegression = FindFallbackCommentRegression(Positions); !CommentRegression.IsEmpty())
			{
				return CommentRegression;
			}
			return FindPhysicalWireNodeRegression(
				OriginalPhysicalWireNodes,
				MeasurePhysicalWireNodeIntersections(Graph, Geometry, Positions, Settings.K2RoutingPlanningWorkBudget)
			);
		};
		const FConservativeFallbackResult Fallback = BuildConvergedConservativeFallback(
			ReadabilityContext, EdgeRecords, CandidateReadabilityPositions, RebuildFallbackPreferredPositions, FindFallbackPhysicalRegression
		);
		const bool bFallbackIsAdmissible = !Style.bRequireFixedPoint || Fallback.bReachedFixedPoint;
		const bool bFallbackNeedsPhysicalEvaluation = Fallback.MovedNodeCount > 0 || bRouteWires;
		FPhysicalWireNodeMetrics FallbackPhysicalWireNodes = OriginalPhysicalWireNodes;
		FString FallbackPhysicalRegression;
		if (bFallbackNeedsPhysicalEvaluation && !Fallback.Readability.bWorkBudgetExhausted && bFallbackIsAdmissible)
		{
			FallbackPhysicalWireNodes = MeasurePhysicalWireNodeIntersections(
				Graph, Geometry, Fallback.Positions, Settings.K2RoutingPlanningWorkBudget
			);
			FallbackPhysicalRegression =
				FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, FallbackPhysicalWireNodes);
		}
		if (!Fallback.Readability.bWorkBudgetExhausted && bFallbackIsAdmissible && FallbackPhysicalRegression.IsEmpty())
		{
			bUsedConservativeFallback = true;
			for (TPair<UEdGraphNode*, FVector2D>& PlannedPosition : FinalNodePositions)
			{
				if (const FVector2D* FallbackPosition = Fallback.Positions.Find(PlannedPosition.Key))
				{
					PlannedPosition.Value = *FallbackPosition;
				}
			}
			for (FAdapterEdgeRecord& Edge : EdgeRecords)
			{
				Edge.PlannedRouteWaypoints.Reset();
			}
			for (FAdapterEdgeRecord& Edge : ReadabilityEdgeRecords)
			{
				Edge.PlannedRouteWaypoints.Reset();
			}
			CandidateReadabilityPositions = Fallback.Positions;
			CandidateReadability = Fallback.Readability;
			CandidatePhysicalWireNodes = MoveTemp(FallbackPhysicalWireNodes);
			ReadabilityRegression.Reset();
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Primary layout was unsafe because %s; retained %d independently safe move(s)."),
					*PrimaryReadabilityRegression,
					Fallback.MovedNodeCount
				)
			);
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT(
						"Accepted safety metrics: overlaps=%d->%d, wire-under-node=%d->%d, "
						"execution-crossings=%d->%d, data-crossings=%d->%d, measured-nodes=%d, "
						"measured-wires=%d, physical-wire-under-node=%d->%d, physical-wires=%d."
					),
					OriginalReadability.OverlapPairCount,
					CandidateReadability.OverlapPairCount,
					OriginalReadability.WiresThroughNodes.Num(),
					CandidateReadability.WiresThroughNodes.Num(),
					OriginalReadability.ExecutionWireCrossingCount,
					CandidateReadability.ExecutionWireCrossingCount,
					OriginalReadability.DataWireCrossingCount,
					CandidateReadability.DataWireCrossingCount,
					CandidateReadability.MeasuredNodeCount,
					CandidateReadability.MeasuredWirePathCount,
					OriginalPhysicalWireNodes.WiresThroughNodes.Num(),
					CandidatePhysicalWireNodes.WiresThroughNodes.Num(),
					CandidatePhysicalWireNodes.MeasuredWirePathCount
				)
			);
			Result.Diagnostics.Append(Fallback.Diagnostics);
		}
		else if (!FallbackPhysicalRegression.IsEmpty())
		{
			Result.Diagnostics.Append(Fallback.Diagnostics);
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("The physical graph safety oracle rejected the conservative fallback because %s."),
					*FallbackPhysicalRegression
				)
			);
		}
		else if (!bFallbackIsAdmissible)
		{
			Result.Diagnostics.Append(Fallback.Diagnostics);
			Result.Diagnostics.Add(
				TEXT("The project style requires a one-click fixed point, so the unstable partial layout was not applied.")
			);
		}
	}
	if (!ReadabilityRegression.IsEmpty() && !bRouteWires)
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.bSafetyRejected = true;
		Result.Message = TEXT("The readability safety gate kept the authored graph unchanged.");
		Result.Diagnostics.Add(FString::Printf(TEXT("Rejected layout because %s."), *ReadabilityRegression));
		const FString NewCrossingPair =
			FindFirstNewKey(CandidateReadability.ExecutionWireCrossings, OriginalReadability.ExecutionWireCrossings);
		if (!NewCrossingPair.IsEmpty())
		{
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("First new execution-wire crossing: %s."),
					*DescribeCrossingPair(NewCrossingPair, ReadabilityEdgeRecords)
				)
			);
		}
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return Result;
	}

	NodeChanges.Reset();
	for (const TPair<UEdGraphNode*, FVector2D>& PlannedPosition : FinalNodePositions)
	{
		UEdGraphNode* Node = PlannedPosition.Key;
		if (Node != nullptr
			&& (Node->NodePosX != FMath::RoundToInt(PlannedPosition.Value.X)
				|| Node->NodePosY != FMath::RoundToInt(PlannedPosition.Value.Y)))
		{
			NodeChanges.Add({ Node, PlannedPosition.Value });
		}
	}
	NodeChanges.Sort([&Graph](const FNodePositionChange& Left, const FNodePositionChange& Right)
					 { return MakeStableNodeKey(Graph, *Left.Node) < MakeStableNodeKey(Graph, *Right.Node); });

	// Formatting a selection can move nodes out of an unselected parent comment. Discover every
	// affected enclosing comment, including nested ancestors, before any graph state is changed.
	TSet<UEdGraphNode*> AffectedNodes = Scope;
	TSet<UEdGraphNode_Comment*> AffectedComments;
	bool bDiscoveredComment = false;
	do
	{
		bDiscoveredComment = false;
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode_Comment* Comment = Cast<UEdGraphNode_Comment>(GraphNodePointer.Get());
			if (Comment == nullptr || AffectedComments.Contains(Comment)) { continue; }

			bool bAffected = Scope.Contains(Comment);
			if (!bAffected)
			{
				for (UEdGraphNode* AffectedNode : AffectedNodes)
				{
					if (AffectedNode != nullptr && IsCommentMember(*Comment, *AffectedNode))
					{
						bAffected = true;
						break;
					}
				}
			}
			if (!bAffected) { continue; }

			AffectedComments.Add(Comment);
			AffectedNodes.Add(Comment);
			bDiscoveredComment = true;
		}
	}
	while (bDiscoveredComment);

	TArray<FCommentRecord> CommentRecords;
	CommentRecords.Reserve(AffectedComments.Num());
	for (UEdGraphNode_Comment* Comment : AffectedComments)
	{
		FCommentRecord& Record = CommentRecords.AddDefaulted_GetRef();
		Record.Comment = Comment;
		Record.Key = MakeStableNodeKey(Graph, *Comment);
		Record.OriginalBounds = ResolveCurrentNodeBounds(*Comment, Geometry);
	}
	CommentRecords.Sort([](const FCommentRecord& Left, const FCommentRecord& Right) { return Left.Key < Right.Key; });
	TMap<UEdGraphNode_Comment*, int32> CommentRecordIndices;
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		CommentRecordIndices.Add(CommentRecords[CommentIndex].Comment, CommentIndex);
	}

	for (FCommentRecord& CommentRecord : CommentRecords)
	{
		TSet<UEdGraphNode*> MemberSet;
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode* Candidate = GraphNodePointer.Get();
			if (Candidate != nullptr && !ValidatedGeneratedKnots.Contains(Candidate)
				&& IsOriginalCommentMember(Graph, Geometry, *CommentRecord.Comment, *Candidate))
			{
				// Stationary members matter too: an affected parent comment must never shrink across
				// an unselected node while it expands around the nodes that were formatted.
				MemberSet.Add(Candidate);
			}
		}
		CommentRecord.Members = MemberSet.Array();
		CommentRecord.Members.Sort([&Graph](const UEdGraphNode& Left, const UEdGraphNode& Right)
								   { return MakeStableNodeKey(Graph, Left) < MakeStableNodeKey(Graph, Right); });
	}

	TArray<int32> CommentApplicationOrder;
	const bool bKeepAuthoredFrames = TidyPinnedPositions != nullptr && !TidyPinnedPositions->IsEmpty()
								  && CVarExperimentTidyKeepsAuthoredFrames.GetValueOnGameThread() != 0;
	TFunction<bool(int32)> ComputeCommentBounds = [&](const int32 CommentIndex)
	{
		FCommentRecord& Record = CommentRecords[CommentIndex];
		if (Record.VisitState == 2) { return true; }
		if (Record.VisitState == 1)
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Ignored cyclic comment membership at '%s'."), *Record.Comment->GetName())
			);
			return false;
		}

		Record.VisitState = 1;
		FBox2D ContentBounds(EForceInit::ForceInit);
		bool bAllKept = bKeepAuthoredFrames && !Record.Members.IsEmpty();
		TOptional<FVector2D> KeptShift;
		const auto NoteKept = [&bAllKept, &KeptShift](const FVector2D& Shift)
		{
			bAllKept &= !KeptShift.IsSet() || KeptShift->Equals(Shift);
			KeptShift = Shift;
		};
		for (UEdGraphNode* Member : Record.Members)
		{
			if (UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(Member))
			{
				if (const int32* MemberCommentIndex = CommentRecordIndices.Find(MemberComment))
				{
					if (ComputeCommentBounds(*MemberCommentIndex))
					{
						ContentBounds += CommentRecords[*MemberCommentIndex].PlannedBounds;
					}
					const TOptional<FVector2D>& ChildShift = CommentRecords[*MemberCommentIndex].KeptBlockShift;
					if (ChildShift.IsSet()) { NoteKept(*ChildShift); }
					else
					{
						bAllKept = false;
					}
					continue;
				}
			}

			const FVector2D* PinnedPosition = bAllKept ? TidyPinnedPositions->Find(Member) : nullptr;
			const FVector2D* FinalPosition = FinalNodePositions.Find(Member);
			if (PinnedPosition != nullptr && FinalPosition != nullptr) { NoteKept(*FinalPosition - *PinnedPosition); }
			else
			{
				bAllKept = false;
			}
			if (const FVector2D* Position = FinalNodePositions.Find(Member))
			{
				const FVector2D* Size = PlannedNodeSizes.Find(Member);
				if (Size != nullptr)
				{
					ContentBounds += MakeNodeBox(*Position, *Size);
					continue;
				}
			}
			ContentBounds += ResolveCurrentNodeBounds(*Member, Geometry);
		}

		Record.PlannedBounds = ContentBounds.bIsValid
								 ? InflateBox(ContentBounds, static_cast<double>(Settings.K2CommentPadding))
								 : Record.OriginalBounds;
		// Tidy: a comment drawn around one kept block moves with the block. Each side is the tighter of the
		// user's edge and the padded edge, so the box is never larger than either; it then grows, to the grid,
		// only where a pushed-apart member left it.
		if (bAllKept && KeptShift.IsSet() && ContentBounds.bIsValid)
		{
			const FBox2D Fitted = Record.PlannedBounds;
			FBox2D Kept = Record.OriginalBounds.ShiftBy(*KeptShift);
			Kept.Min.X = FMath::Max(Kept.Min.X, FMath::FloorToDouble(Fitted.Min.X / GridSize) * GridSize);
			Kept.Min.Y = FMath::Max(Kept.Min.Y, FMath::FloorToDouble(Fitted.Min.Y / GridSize) * GridSize);
			Kept.Max.X = FMath::Min(Kept.Max.X, FMath::CeilToDouble(Fitted.Max.X / GridSize) * GridSize);
			Kept.Max.Y = FMath::Min(Kept.Max.Y, FMath::CeilToDouble(Fitted.Max.Y / GridSize) * GridSize);
			if (ContentBounds.Min.X < Kept.Min.X)
			{
				Kept.Min.X = FMath::FloorToDouble(ContentBounds.Min.X / GridSize) * GridSize;
			}
			if (ContentBounds.Min.Y < Kept.Min.Y)
			{
				Kept.Min.Y = FMath::FloorToDouble(ContentBounds.Min.Y / GridSize) * GridSize;
			}
			if (ContentBounds.Max.X > Kept.Max.X)
			{
				Kept.Max.X = FMath::CeilToDouble(ContentBounds.Max.X / GridSize) * GridSize;
			}
			if (ContentBounds.Max.Y > Kept.Max.Y)
			{
				Kept.Max.Y = FMath::CeilToDouble(ContentBounds.Max.Y / GridSize) * GridSize;
			}
			Record.PlannedBounds = Kept;
			Record.KeptBlockShift = KeptShift;
		}
		Record.VisitState = 2;
		CommentApplicationOrder.Add(CommentIndex);
		return true;
	};
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		ComputeCommentBounds(CommentIndex);
	}

	// Document (owner, 2026-11-29): a comment whose members end up in separate slices, with other
	// nodes between them, becomes one comment per slice when that encloses fewer non-members.
	struct FCommentSplit
	{
		UEdGraphNode_Comment* Source = nullptr;
		TArray<UEdGraphNode*> Members;
		FBox2D Bounds = FBox2D(EForceInit::ForceInit);
		TArray<const UEdGraphNode*> NonMembers;
		FName Name;
	};
	TArray<FCommentSplit> CommentSplits;
	TArray<UEdGraphNode_Comment*> MembershipRewrites;
	TMap<const UEdGraphNode_Comment*, FBox2D> SplitCoverage;
	const bool bDropRerouteOnlyPieces = CVarExperimentSplitDropsRerouteOnlyPieces.GetValueOnGameThread() != 0;
	if (!bPreserveHumanLayout)
	{

		const auto PlannedBox = [&](const UEdGraphNode& Node)
		{
			const FVector2D* Position = FinalNodePositions.Find(&Node);
			const FVector2D* Size = PlannedNodeSizes.Find(&Node);
			return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
														  : ResolveCurrentNodeBounds(Node, Geometry);
		};
		const auto SnapBox = [GridSize](FBox2D Box)
		{
			Box.Min.X = FMath::FloorToDouble(Box.Min.X / GridSize) * GridSize;
			Box.Min.Y = FMath::FloorToDouble(Box.Min.Y / GridSize) * GridSize;
			Box.Max.X = FMath::CeilToDouble(Box.Max.X / GridSize) * GridSize;
			Box.Max.Y = FMath::CeilToDouble(Box.Max.Y / GridSize) * GridSize;
			return Box;
		};
		const auto CountEnclosed = [&](const FBox2D& Bounds, const TArray<UEdGraphNode*>& Members)
		{
			int32 Count = 0;
			for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
			{
				const UEdGraphNode* Candidate = Pointer.Get();
				if (Candidate == nullptr || Candidate->IsA<UEdGraphNode_Comment>()
					|| ValidatedGeneratedKnots.Contains(Candidate) || Members.Contains(Candidate))
				{
					continue;
				}
				Count += StrictlyContains(Bounds, PlannedBox(*Candidate)) ? 1 : 0;
			}
			return Count;
		};
		const double Padding = static_cast<double>(Settings.K2CommentPadding);
		const double SliceGap = 2.0 * LayoutCellSize;
		TArray<UEdGraphNode*> SplitNodes;
		TArray<FBox2D> SplitBoxes;
		TArray<bool> SplitCounted;
		TMap<const UEdGraphNode*, int32> SplitIndices;
		for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
		{
			UEdGraphNode* Candidate = Pointer.Get();
			if (Candidate == nullptr) { continue; }
			SplitIndices.Add(Candidate, SplitNodes.Add(Candidate));
			SplitBoxes.Add(PlannedBox(*Candidate));
			SplitCounted.Add(!Candidate->IsA<UEdGraphNode_Comment>() && !ValidatedGeneratedKnots.Contains(Candidate));
		}
		for (FCommentRecord& Record : CommentRecords)
		{
			// A nested comment may split: its parent's bounds already cover every piece.
			if (Record.Members.Num() < 2 || Record.KeptBlockShift.IsSet()) { continue; }
			const bool bSimple = !Record.Members.ContainsByPredicate(
				[&FinalNodePositions, &SplitIndices](const UEdGraphNode* Member)
				{
					return Member->IsA<UEdGraphNode_Comment>() || !FinalNodePositions.Contains(Member)
						|| !SplitIndices.Contains(Member);
				}
			);
			if (!bSimple) { continue; }
			TArray<int32> MemberIndices;
			for (const UEdGraphNode* Member : Record.Members)
			{
				MemberIndices.Add(SplitIndices.FindChecked(Member));
			}
			const TArray<TArray<int32>> Slices =
				SplitCommentSlices(SplitBoxes, SplitCounted, MemberIndices, Padding, GridSize, SliceGap);

			if (Slices.Num() < 2) { continue; }
			TArray<TArray<UEdGraphNode*>> Clusters;
			for (const TArray<int32>& Slice : Slices)
			{
				TArray<UEdGraphNode*>& Cluster = Clusters.AddDefaulted_GetRef();
				for (const int32 Index : Slice)
				{
					Cluster.Add(SplitNodes[Index]);
				}
			}
			TArray<FBox2D> ClusterBounds;
			int32 SplitEnclosed = 0;
			for (const TArray<UEdGraphNode*>& Cluster : Clusters)
			{
				FBox2D Content(EForceInit::ForceInit);
				for (const UEdGraphNode* Member : Cluster)
				{
					Content += PlannedBox(*Member);
				}
				ClusterBounds.Add(SnapBox(InflateBox(Content, Padding)));
				SplitEnclosed += CountEnclosed(ClusterBounds.Last(), Cluster);
			}
			const int32 WholeEnclosed = CountEnclosed(SnapBox(Record.PlannedBounds), Record.Members);
			if (SplitEnclosed >= WholeEnclosed) { continue; }
			if (bDropRerouteOnlyPieces)
			{
				TArray<TArray<UEdGraphNode*>> KeptClusters;
				TArray<FBox2D> KeptBounds;
				for (int32 Index = 0; Index < Clusters.Num(); ++Index)
				{
					if (Algo::AllOf(
							Clusters[Index], [](const UEdGraphNode* Member) { return Member->IsA<UK2Node_Knot>(); }
						))
					{
						continue;
					}
					KeptClusters.Add(Clusters[Index]);
					KeptBounds.Add(ClusterBounds[Index]);
				}
				if (!KeptClusters.IsEmpty() && KeptClusters.Num() < Clusters.Num())
				{
					Result.Diagnostics.Add(
						FString::Printf(
							TEXT("Comment split: '%s' dropped %d slice(s) that held only reroutes."),
							*Record.Comment->GetName(),
							Clusters.Num() - KeptClusters.Num()
						)
					);
					Clusters = MoveTemp(KeptClusters);
					ClusterBounds = MoveTemp(KeptBounds);
					MembershipRewrites.Add(Record.Comment);
					FBox2D Kept(EForceInit::ForceInit);
					for (const TArray<UEdGraphNode*>& Cluster : Clusters)
					{
						for (const UEdGraphNode* Member : Cluster)
						{
							Kept += PlannedBox(*Member);
						}
					}
					SplitCoverage.Add(Record.Comment, InflateBox(Kept, Padding));
				}
			}
			SplitCoverage.FindOrAdd(Record.Comment, Record.PlannedBounds);
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("Comment split: '%s' became %d comments, one per slice of its members (%d enclosed non-members -> %d)."),
					*Record.Comment->GetName(),
					Clusters.Num(),
					WholeEnclosed,
					SplitEnclosed
				)
			);
			Record.Members = Clusters[0];
			Record.PlannedBounds = ClusterBounds[0];
			for (int32 Index = 1; Index < Clusters.Num(); ++Index)
			{
				FCommentSplit& Split = CommentSplits.Emplace_GetRef();
				Split.Source = Record.Comment;
				Split.Members = Clusters[Index];
				Split.Bounds = ClusterBounds[Index];
				Split.Name = MakeUniqueObjectName(&Graph, UEdGraphNode_Comment::StaticClass());
			}
		}
		// A parent's bounds came from its child's bounds before the split, which still cover the
		// dropped reroutes; size the parents again from what the child's pieces now cover.
		TSet<const UEdGraphNode*> Resized;
		for (const UEdGraphNode_Comment* Comment : MembershipRewrites)
		{
			Resized.Add(Comment);
		}
		for (const int32 CommentIndex : CommentApplicationOrder)
		{
			if (Resized.IsEmpty()) { break; }
			FCommentRecord& Record = CommentRecords[CommentIndex];
			if (SplitCoverage.Contains(Record.Comment) || Record.KeptBlockShift.IsSet()
				|| !Record.Members.ContainsByPredicate([&Resized](const UEdGraphNode* Member)
													   { return Resized.Contains(Member); }))
			{
				continue;
			}
			FBox2D Content(EForceInit::ForceInit);
			for (const UEdGraphNode* Member : Record.Members)
			{
				const UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(Member);
				const int32* MemberIndex = MemberComment != nullptr ? CommentRecordIndices.Find(MemberComment) : nullptr;
				if (const FBox2D* Coverage = MemberComment != nullptr ? SplitCoverage.Find(MemberComment) : nullptr)
				{
					Content += *Coverage;
				}
				else if (MemberIndex != nullptr) { Content += CommentRecords[*MemberIndex].PlannedBounds; }
				else
				{
					Content += PlannedBox(*Member);
				}
			}
			if (Content.bIsValid)
			{
				Record.PlannedBounds = InflateBox(Content, Padding);
				Resized.Add(Record.Comment);
			}
		}
	}

	TArray<FCommentBoundsChange> CommentChanges;
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		FCommentRecord& Record = CommentRecords[CommentIndex];
		if (!Record.KeptBlockShift.IsSet())
		{
			Record.PlannedBounds.Min.X = FMath::FloorToDouble(Record.PlannedBounds.Min.X / GridSize) * GridSize;
			Record.PlannedBounds.Min.Y = FMath::FloorToDouble(Record.PlannedBounds.Min.Y / GridSize) * GridSize;
			Record.PlannedBounds.Max.X = FMath::CeilToDouble(Record.PlannedBounds.Max.X / GridSize) * GridSize;
			Record.PlannedBounds.Max.Y = FMath::CeilToDouble(Record.PlannedBounds.Max.Y / GridSize) * GridSize;
		}
		const bool bPositionChanged = Record.Comment->NodePosX != FMath::RoundToInt(Record.PlannedBounds.Min.X)
								   || Record.Comment->NodePosY != FMath::RoundToInt(Record.PlannedBounds.Min.Y);
		const bool bSizeChanged = Record.Comment->NodeWidth != FMath::RoundToInt(Record.PlannedBounds.GetSize().X)
							   || Record.Comment->NodeHeight != FMath::RoundToInt(Record.PlannedBounds.GetSize().Y);
		if (bPositionChanged || bSizeChanged) { CommentChanges.Add({ Record.Comment, Record.PlannedBounds }); }
	}

	// C1 is a layout constraint, met or reported (Docs/FORMATTING_STYLES.md). Membership is the graph
	// as it is (owner, 2026-11-29), so a node this format leaves inside a comment is a member on the
	// next press. The comment is drawn around it now, as that press would draw it, and press one
	// reports it.
	const auto FinalBounds = [&](const UEdGraphNode& Node)
	{
		if (const UEdGraphNode_Comment* NodeComment = Cast<UEdGraphNode_Comment>(&Node))
		{
			if (const int32* Index = CommentRecordIndices.Find(NodeComment))
			{
				return CommentRecords[*Index].PlannedBounds;
			}
		}
		const FVector2D* Position = FinalNodePositions.Find(&Node);
		const FVector2D* Size = PlannedNodeSizes.Find(&Node);
		return Position != nullptr && Size != nullptr ? MakeNodeBox(*Position, *Size)
													  : ResolveCurrentNodeBounds(Node, Geometry);
	};
	const auto SnapToGrid = [GridSize](FBox2D Box)
	{
		Box.Min.X = FMath::FloorToDouble(Box.Min.X / GridSize) * GridSize;
		Box.Min.Y = FMath::FloorToDouble(Box.Min.Y / GridSize) * GridSize;
		Box.Max.X = FMath::CeilToDouble(Box.Max.X / GridSize) * GridSize;
		Box.Max.Y = FMath::CeilToDouble(Box.Max.Y / GridSize) * GridSize;
		return Box;
	};
	const double CommentPadding = static_cast<double>(Settings.K2CommentPadding);
	const auto AbsorbEnclosed = [&](const UEdGraphNode* Self,
									const TArray<UEdGraphNode*>& Members,
									FBox2D& Bounds,
									TArray<const UEdGraphNode*>& NonMembers)
	{
		for (bool bGrew = true; bGrew;)
		{
			bGrew = false;
			for (const TObjectPtr<UEdGraphNode>& Pointer : Graph.Nodes)
			{
				const UEdGraphNode* Candidate = Pointer.Get();
				if (Candidate == nullptr || Candidate == Self || Members.Contains(Candidate)
					|| NonMembers.Contains(Candidate) || ValidatedGeneratedKnots.Contains(Candidate))
				{
					continue;
				}
				const FBox2D CandidateBounds = FinalBounds(*Candidate);
				if (!StrictlyContains(Bounds, CandidateBounds)) { continue; }
				NonMembers.Add(Candidate);
				const FBox2D Grown = SnapToGrid(Bounds + InflateBox(CandidateBounds, CommentPadding));
				bGrew |= !(Grown == Bounds);
				Bounds = Grown;
			}
		}
	};
	if (CVarExperimentNestedCommentsGrowParents.GetValueOnGameThread() != 0)
	{
		// Inner comments first: a nested comment that grew around enclosed nodes keeps the padding of the
		// comment around it, as the next press would draw it.
		TArray<int32> AbsorbOrder = CommentApplicationOrder;
		for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
		{
			AbsorbOrder.AddUnique(CommentIndex);
		}
		for (const int32 CommentIndex : AbsorbOrder)
		{
			FCommentRecord& Record = CommentRecords[CommentIndex];
			for (const UEdGraphNode* Member : Record.Members)
			{
				const UEdGraphNode_Comment* MemberComment = Cast<UEdGraphNode_Comment>(Member);
				const int32* MemberIndex = MemberComment != nullptr ? CommentRecordIndices.Find(MemberComment) : nullptr;
				if (MemberIndex != nullptr && *MemberIndex != CommentIndex)
				{
					Record.PlannedBounds = Record.KeptBlockShift.IsSet()
											 ? Record.PlannedBounds + CommentRecords[*MemberIndex].PlannedBounds
											 : SnapToGrid(
												   Record.PlannedBounds
												   + InflateBox(CommentRecords[*MemberIndex].PlannedBounds, CommentPadding)
											   );
				}
			}
			AbsorbEnclosed(Record.Comment, Record.Members, Record.PlannedBounds, Record.NonMembers);
		}
	}
	else
	{
		for (FCommentRecord& Record : CommentRecords)
		{
			AbsorbEnclosed(Record.Comment, Record.Members, Record.PlannedBounds, Record.NonMembers);
		}
	}
	for (FCommentSplit& Split : CommentSplits)
	{
		AbsorbEnclosed(nullptr, Split.Members, Split.Bounds, Split.NonMembers);
	}
	// The next press reads every absorbed node as a member and plans with it. Plan again with that
	// membership now, before any edit, so press one draws what press two would draw.
	constexpr int32 MaximumMembershipPasses = 4;
	if (MembershipPass < MaximumMembershipPasses)
	{
		FAbsorbedCommentMembers NextAbsorbed = AbsorbedMembers;
		bool bAbsorbedNew = false;
		const auto AddAbsorbed = [&](const UEdGraphNode* Comment, const TArray<const UEdGraphNode*>& NonMembers)
		{
			for (const UEdGraphNode* NonMember : NonMembers)
			{
				bool bAlreadyAbsorbed = false;
				NextAbsorbed.FindOrAdd(Comment).Add(NonMember, &bAlreadyAbsorbed);
				bAbsorbedNew |= !bAlreadyAbsorbed;
			}
		};
		for (const FCommentRecord& Record : CommentRecords)
		{
			AddAbsorbed(Record.Comment, Record.NonMembers);
		}
		for (const FCommentSplit& Split : CommentSplits)
		{
			AddAbsorbed(Split.Source, Split.NonMembers);
		}
		if (bAbsorbedNew)
		{
			return FormatInternal(
				GraphEditor, Graph, Geometry, Scope, bRouteWires, Settings, NextAbsorbed, MembershipPass + 1, TidyPinnedPositions
			);
		}
	}
	{
		TArray<FString> GrowthDiagnostics;
		for (const TPair<const UEdGraphNode*, TSet<const UEdGraphNode*>>& Absorbed : AbsorbedMembers)
		{
			for (const UEdGraphNode* Node : Absorbed.Value)
			{
				GrowthDiagnostics.Add(
					FString::Printf(
						TEXT("Comment growth: comment '%s' now encloses '%s', which was outside it before this format."),
						*Absorbed.Key->GetName(),
						*Node->GetName()
					)
				);
			}
		}
		GrowthDiagnostics.Sort();
		Result.Diagnostics.Append(GrowthDiagnostics);
	}
	CommentChanges.Reset();
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		const FCommentRecord& Record = CommentRecords[CommentIndex];
		const FIntRect Current(
			Record.Comment->NodePosX,
			Record.Comment->NodePosY,
			Record.Comment->NodePosX + Record.Comment->NodeWidth,
			Record.Comment->NodePosY + Record.Comment->NodeHeight
		);
		const FIntRect Planned(
			FMath::RoundToInt(Record.PlannedBounds.Min.X),
			FMath::RoundToInt(Record.PlannedBounds.Min.Y),
			FMath::RoundToInt(Record.PlannedBounds.Max.X),
			FMath::RoundToInt(Record.PlannedBounds.Max.Y)
		);
		if (Current != Planned) { CommentChanges.Add({ Record.Comment, Record.PlannedBounds }); }
	}
	const auto WasAbsorbed = [&AbsorbedMembers](const UEdGraphNode* Comment, const UEdGraphNode* Node)
	{
		const TSet<const UEdGraphNode*>* Absorbed = AbsorbedMembers.Find(Comment);
		return Absorbed != nullptr && Absorbed->Contains(Node);
	};
	for (FCommentRecord& Record : CommentRecords)
	{
		TSet<const UEdGraphNode*> OriginalMembers;
		for (UEdGraphNode* Member : Record.Members)
		{
			OriginalMembers.Add(Member);
		}
		for (const UEdGraphNode* NonMember : Record.NonMembers)
		{
			OriginalMembers.Add(NonMember);
			if (WasAbsorbed(Record.Comment, NonMember)) { continue; }
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("C1: comment '%s' encloses non-member '%s'; a later format reads it as a member."),
					*Record.Comment->GetName(),
					*NonMember->GetName()
				)
			);
		}
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode* Candidate = GraphNodePointer.Get();
			if (Candidate == nullptr || Candidate == Record.Comment || OriginalMembers.Contains(Candidate)
				|| ValidatedGeneratedKnots.Contains(Candidate))
			{
				continue;
			}
			const FBox2D CandidateBounds = FinalBounds(*Candidate);

			const UEdGraphNode_Comment* OtherComment = Cast<UEdGraphNode_Comment>(Candidate);
			if (OtherComment == nullptr) { continue; }
			const bool bPlannedNested = StrictlyContains(CandidateBounds, Record.PlannedBounds);
			const bool bReportedByOther = CommentRecordIndices.Contains(OtherComment)
									   && OtherComment->GetName() < Record.Comment->GetName();
			if (Record.PlannedBounds.Intersect(CandidateBounds) && !bPlannedNested && !bReportedByOther)
			{
				Result.Diagnostics.Add(
					FString::Printf(
						TEXT("C1: comment '%s' partly overlaps comment '%s'."),
						*Record.Comment->GetName(),
						*OtherComment->GetName()
					)
				);
			}
		}
	}

	for (const FCommentSplit& Split : CommentSplits)
	{
		for (const UEdGraphNode* NonMember : Split.NonMembers)
		{
			if (WasAbsorbed(Split.Source, NonMember)) { continue; }
			Result.Diagnostics.Add(
				FString::Printf(
					TEXT("C1: comment '%s' encloses non-member '%s'; a later format reads it as a member."),
					*Split.Name.ToString(),
					*NonMember->GetName()
				)
			);
		}
	}

	FReroutePlan ReroutePlan;
	int32 SafetySkippedRerouteWireCount = 0;
	const bool bNodeLayoutAcceptedBeforeRouting = ReadabilityRegression.IsEmpty();
	if (bRouteWires) { BuildRerouteInputs(true); }

	if (bRouteWires)
	{
		const FReadabilityMetrics PreRoutingReadability = CandidateReadability;
		const FPhysicalWireNodeMetrics PreRoutingPhysicalWireNodes = CandidatePhysicalWireNodes;
		const FRerouteSettings LaneSettings = MakeRerouteSettings();
		TArray<FPlannedReroute> LaneRoutes;
		if (!bPreserveHumanLayout)
		{
			// Owner reroute rules (Docs/FORMATTING_STYLES.md): a forward wire whose drawn path passes
			// under a node goes onto a lane instead. The router keeps the wires this leaves.
			TMap<UEdGraphNode*, FBox2D> LaneObstacles;
			for (const TPair<UEdGraphNode*, FVector2D>& Planned : CandidateReadabilityPositions)
			{
				UEdGraphNode* Node = Planned.Key;
				if (Node == nullptr || Node->IsA<UK2Node_Knot>() || Node->IsA<UEdGraphNode_Comment>()) { continue; }
				const FVector2D* Size = PlannedNodeSizes.Find(Node);
				LaneObstacles.Add(
					Node, Size != nullptr ? MakeNodeBox(Planned.Value, *Size) : ResolveCurrentNodeBounds(*Node, Geometry)
				);
			}
			TArray<int32> LaneOrder;
			for (int32 Index = 0; Index < RerouteEdges.Num(); ++Index)
			{
				LaneOrder.Add(Index);
			}
			LaneOrder.Sort(
				[&RerouteEdges](const int32 A, const int32 B)
				{
					const FRerouteEdge& Left = RerouteEdges[A];
					const FRerouteEdge& Right = RerouteEdges[B];
					if (Left.bExecution != Right.bExecution) { return Left.bExecution; }
					return Left.StableKey < Right.StableKey;
				}
			);
			// A lane an earlier format placed stays occupied, so a second format picks the same lanes.
			for (const FRerouteEdge& Edge : RerouteEdges)
			{
				if (!Edge.bExistingGeneratedRoute || Edge.PreferredWaypoints.IsEmpty()) { continue; }
				const double LaneY = Edge.PreferredWaypoints[0].Y;
				const bool bOneRow = Algo::AllOf(
					Edge.PreferredWaypoints,
					[LaneY](const FVector2D& Waypoint) { return FMath::IsNearlyEqual(Waypoint.Y, LaneY); }
				);
				if (!bOneRow) { continue; }
				double Left = FMath::Min(Edge.OutputAnchor.X, Edge.InputAnchor.X);
				double Right = FMath::Max(Edge.OutputAnchor.X, Edge.InputAnchor.X);
				for (const FVector2D& Waypoint : Edge.PreferredWaypoints)
				{
					Left = FMath::Min(Left, Waypoint.X - RerouteKnotWidth * 0.5);
					Right = FMath::Max(Right, Waypoint.X + RerouteKnotWidth * 0.5);
				}
				DocumentLanes.Add(FRerouteLane{ LaneY, Left, Right });
			}
			// A request that failed can succeed once later lanes exist, which a second format would do.
			// Retrying until a pass adds no lane makes the first format end where a second one would.
			const bool bRetryFailedLanes = CVarExperimentLaneRetry.GetValueOnAnyThread() != 0;
			const int32 LanesNearerSide = CVarExperimentLanesNearerSide.GetValueOnAnyThread();
			const IConsoleVariable* LaneTraceVariable =
				IConsoleManager::Get().FindConsoleVariable(TEXT("GraphFormatter.Debug.RouteTrace"));
			const FString LaneTraceFilter = LaneTraceVariable != nullptr ? LaneTraceVariable->GetString() : FString();
			TArray<int32> FailedLaneRequests;
			for (int32 LanePass = 0; LanePass <= RerouteEdges.Num(); ++LanePass)
			{
				const TArray<int32> PassOrder = LanePass == 0 ? LaneOrder : FailedLaneRequests;
				FailedLaneRequests.Reset();
				bool bAddedLane = false;
				for (const int32 Index : PassOrder)
				{
					FRerouteEdge& Edge = RerouteEdges[Index];
					if (Edge.bReservationOnly || Edge.bExistingGeneratedRoute || Edge.OutputPin == nullptr
						|| Edge.InputPin == nullptr || (!Edge.bExecution && !LaneSettings.bRouteDataWires)
						|| (Edge.InputPin->LinkedTo.Num() != 1 && !(Edge.bExecution && LaneSettings.bAllowMergeInputs)))
					{
						continue;
					}
					UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
					UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
					if (OutputNode->IsA<UK2Node_Knot>() || InputNode->IsA<UK2Node_Knot>()
						|| Edge.InputAnchor.X < Edge.OutputAnchor.X + 2.0 * LayoutCellSize)
					{
						continue;
					}
					const TArray<FVector2D> Direct =
						FK2RerouteRouter::BuildRenderedPolyline(TArray<FVector2D>{ Edge.OutputAnchor, Edge.InputAnchor });
					bool bUnderNode = false;
					for (const TPair<UEdGraphNode*, FBox2D>& Obstacle : LaneObstacles)
					{
						if (Obstacle.Key == OutputNode || Obstacle.Key == InputNode) { continue; }
						for (int32 Point = 1; Point < Direct.Num() && !bUnderNode; ++Point)
						{
							bUnderNode = SegmentIntersectsBoxInterior(Direct[Point - 1], Direct[Point], Obstacle.Value);
						}
						if (bUnderNode) { break; }
					}

					const bool bTraceLane = !LaneTraceFilter.IsEmpty() && Edge.StableKey.Contains(LaneTraceFilter);
					if (bTraceLane)
					{
						Result.Diagnostics.Add(
							FString::Printf(
								TEXT("Trace lane pass %d: out (%.0f,%.0f) in (%.0f,%.0f) under-node %d, lanes taken %d"),
								LanePass,
								Edge.OutputAnchor.X,
								Edge.OutputAnchor.Y,
								Edge.InputAnchor.X,
								Edge.InputAnchor.Y,
								bUnderNode,
								DocumentLanes.Num()
							)
						);
						for (const FRerouteLane& Lane : DocumentLanes)
						{
							Result.Diagnostics.Add(
								FString::Printf(TEXT("Trace lane taken: y %.0f x %.0f..%.0f"), Lane.Y, Lane.Left, Lane.Right)
							);
						}
					}
					if (!bUnderNode) { continue; }
					FLaneRequest Request;
					Request.Key = Edge.StableKey;
					Request.Source = Edge.OutputAnchor;
					Request.Target = Edge.InputAnchor;
					Request.SourceNode = OutputNode;
					Request.TargetNode = InputNode;
					Request.SourcePin = Edge.OutputPin;
					Request.TargetPin = Edge.InputPin;
					Request.bAbove = Edge.InputPin->PinName == UEdGraphSchema_K2::PN_Self;
					if (LanesNearerSide == 2)
					{
						for (int32 OtherIndex = 0; OtherIndex < RerouteEdges.Num(); ++OtherIndex)
						{
							const FRerouteEdge& Other = RerouteEdges[OtherIndex];
							if (OtherIndex == Index || Other.OutputPin == nullptr || Other.InputPin == nullptr)
							{
								continue;
							}
							TArray<FVector2D> Logical{ Other.OutputAnchor };
							if (Other.bExistingGeneratedRoute) { Logical.Append(Other.PreferredWaypoints); }
							Logical.Add(Other.InputAnchor);
							TArray<FVector2D> Drawn = FK2RerouteRouter::BuildRenderedPolyline(Logical);
							FBox2D Bounds(EForceInit::ForceInit);
							for (const FVector2D& Point : Drawn)
							{
								Bounds += Point;
							}
							Request.OtherWires.Emplace(Bounds, MoveTemp(Drawn));
						}
					}
					bool bClear = false;
					TArray<FVector2D> Centres = PlanRerouteLane(
						Request,
						LaneObstacles,
						DocumentLanes,
						LayoutCellSize,
						GridSize,
						Style.bColumnReroutes,
						LaneSettings.MaxKnotsPerWire,
						false,
						bClear,
						LanesNearerSide
					);

					if (bTraceLane)
					{
						FString Text;
						for (const FVector2D& Centre : Centres)
						{
							Text += FString::Printf(TEXT("(%.0f,%.0f)"), Centre.X, Centre.Y);
						}
						Result.Diagnostics.Add(
							FString::Printf(TEXT("Trace lane result: %s"), Text.IsEmpty() ? TEXT("none") : *Text)
						);
					}
					if (Centres.IsEmpty())
					{
						FailedLaneRequests.Add(Index);
						continue;
					}
					bAddedLane = true;
					FPlannedReroute& Planned = LaneRoutes.AddDefaulted_GetRef();
					Planned.Edge = Edge;
					Planned.Waypoints = Centres;
					Planned.OutputNode = OutputNode;
					Planned.InputNode = InputNode;
					Planned.OutputPinId = Edge.OutputPin->PinId;
					Planned.InputPinId = Edge.InputPin->PinId;
					// The router reserves the lane and leaves this wire alone.
					Edge.bExistingGeneratedRoute = true;
					Edge.PreferredWaypoints = MoveTemp(Centres);
				}
				if (!bRetryFailedLanes || !bAddedLane || FailedLaneRequests.IsEmpty()) { break; }
			}
		}
		ReroutePlan = FK2RerouteRouter::Plan(RerouteEdges, RerouteObstacles, Scope, LaneSettings, GridSize);
		ReroutePlan.Routes.Append(MoveTemp(LaneRoutes));
		for (const FPlannedReroute& PlannedRoute : ReroutePlan.Routes)
		{
			FAdapterEdgeRecord* ReadabilityEdge =
				ReadabilityEdgeRecords.FindByPredicate([&PlannedRoute](const FAdapterEdgeRecord& Edge)
													   { return Edge.Key == PlannedRoute.Edge.StableKey; });
			if (ReadabilityEdge != nullptr) { ReadabilityEdge->PlannedRouteWaypoints = PlannedRoute.Waypoints; }
		}

		CandidateEvaluation = EvaluateReadabilityCandidate(ReadabilityContext, CandidateReadabilityPositions, true, true);
		CandidateReadability = CandidateEvaluation.Metrics;
		ReadabilityRegression = CandidateEvaluation.Regression;
		TMap<FString, TArray<FVector2D>> PhysicalRouteOverrides;
		for (const FAdapterEdgeRecord& ReadabilityEdge : ReadabilityEdgeRecords)
		{
			if (!ReadabilityEdge.PlannedRouteWaypoints.IsEmpty())
			{
				PhysicalRouteOverrides.Add(ReadabilityEdge.Key, ReadabilityEdge.PlannedRouteWaypoints);
			}
		}
		CandidatePhysicalWireNodes = MeasurePhysicalWireNodeIntersections(
			Graph, Geometry, CandidateReadabilityPositions, Settings.K2RoutingPlanningWorkBudget, &PhysicalRouteOverrides
		);
		if (const FString PhysicalRegression =
				FindPhysicalWireNodeRegression(OriginalPhysicalWireNodes, CandidatePhysicalWireNodes);
			!PhysicalRegression.IsEmpty())
		{
			ReadabilityRegression = PhysicalRegression;
		}
		if (!bPreserveHumanLayout && !ReadabilityRegression.IsEmpty())
		{
			Result.Diagnostics.Add(
				FString::Printf(TEXT("Report: compared with the authored graph, the routed layout %s."), *ReadabilityRegression)
			);
			ReadabilityRegression.Reset();
		}
		if (!ReadabilityRegression.IsEmpty())
		{
			Result.Diagnostics.Append(ReroutePlan.Diagnostics);
			Result.Diagnostics.Add(FString::Printf(TEXT("Skipped routed layout because %s."), *ReadabilityRegression));
			const FString NewCrossingPair =
				FindFirstNewKey(CandidateReadability.ExecutionWireCrossings, OriginalReadability.ExecutionWireCrossings);
			if (!NewCrossingPair.IsEmpty())
			{
				Result.Diagnostics.Add(
					FString::Printf(
						TEXT("First new routed execution-wire crossing: %s."),
						*DescribeCrossingPair(NewCrossingPair, ReadabilityEdgeRecords)
					)
				);
			}
			if (bNodeLayoutAcceptedBeforeRouting && (!NodeChanges.IsEmpty() || !CommentChanges.IsEmpty()))
			{
				SafetySkippedRerouteWireCount = ReroutePlan.Routes.Num() + ReroutePlan.SkippedWires;
				ReroutePlan = FReroutePlan();
				CandidateReadability = PreRoutingReadability;
				CandidatePhysicalWireNodes = PreRoutingPhysicalWireNodes;
				ReadabilityRegression.Reset();
				Result.Diagnostics.Add(TEXT("Kept the accepted node layout and discarded only the unsafe reroute plan."));
			}
			else
			{
				Result.Status = EK2FormatStatus::NoChanges;
				Result.bSafetyRejected = true;
				Result.Message =
					TEXT("No safe node-layout or reroute improvement was available; the authored graph was unchanged.");
				if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
				return Result;
			}
		}
	}

	if (NodeChanges.IsEmpty() && CommentChanges.IsEmpty() && !bRouteWires)
	{
		Result.Status = EK2FormatStatus::NoChanges;
		Result.Message = TEXT("The graph is already formatted.");
		return Result;
	}

	const FText TransactionDescription =
		bRouteWires ? LOCTEXT("FormatAndRouteK2GraphTransaction", "Format and Route Blueprint Graph")
					: LOCTEXT("FormatK2GraphTransaction", "Format Blueprint Graph");
	UPackage* const GraphPackage = Graph.GetOutermost();
	const bool bPackageWasDirty = GraphPackage != nullptr && GraphPackage->IsDirty();
	// Rolling back is only safe when this is the outermost transaction; applying a nested one
	// would also revert the caller's earlier edits.
	const bool bOwnsOutermostTransaction = GEditor != nullptr && !GEditor->IsTransactionActive();
	if (bRouteWires && !bOwnsOutermostTransaction)
	{
		// H3: only reroute installation can fail fatally, and inside a caller's transaction that failure
		// could not be rolled back alone. Refuse before editing anything.
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"Format with wire routing was refused because it was called inside another transaction, where a "
			"routing failure could not be rolled back on its own. Nothing was changed."
		);
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return Result;
	}
	TOptional<FScopedTransaction> Transaction;
	Transaction.Emplace(TransactionDescription);
	Graph.Modify(false);
	for (const FNodePositionChange& Change : NodeChanges)
	{
		Change.Node->Modify();
		Change.Node->NodePosX = FMath::RoundToInt(Change.Position.X);
		Change.Node->NodePosY = FMath::RoundToInt(Change.Position.Y);
	}
	for (const FCommentBoundsChange& Change : CommentChanges)
	{
		Change.Comment->Modify();
		Change.Comment->SetBounds(FSlateRect(
			static_cast<float>(Change.Bounds.Min.X),
			static_cast<float>(Change.Bounds.Min.Y),
			static_cast<float>(Change.Bounds.Max.X),
			static_cast<float>(Change.Bounds.Max.Y)
		));
	}
	TSet<UEdGraphNode_Comment*> SplitSources;
	for (UEdGraphNode_Comment* const Source : MembershipRewrites)
	{
		if (SplitSources.Contains(Source)) { continue; }
		SplitSources.Add(Source);
		Source->Modify();
		Source->ClearNodesUnderComment();
		for (UEdGraphNode* Member : CommentRecords[CommentRecordIndices.FindChecked(Source)].Members)
		{
			Source->AddNodeUnderComment(Member);
		}
	}
	for (const FCommentSplit& Split : CommentSplits)
	{
		UEdGraphNode_Comment* const Source = Split.Source;
		if (!SplitSources.Contains(Source))
		{
			SplitSources.Add(Source);
			Source->ClearNodesUnderComment();
			for (UEdGraphNode* Member : CommentRecords[CommentRecordIndices.FindChecked(Source)].Members)
			{
				Source->AddNodeUnderComment(Member);
			}
		}
		EObjectFlags ObjectFlags = RF_Transactional;
		if (Graph.HasAnyFlags(RF_Transient)) { ObjectFlags |= RF_Transient; }
		UEdGraphNode_Comment* Piece = NewObject<UEdGraphNode_Comment>(&Graph, Split.Name, ObjectFlags);
		Graph.Nodes.Add(Piece);
		Piece->CreateNewGuid();
		Piece->PostPlacedNewNode();
		Piece->AllocateDefaultPins();
		Piece->NodeComment = Source->NodeComment;
		Piece->CommentColor = Source->CommentColor;
		Piece->FontSize = Source->FontSize;
		Piece->bCommentBubbleVisible_InDetailsPanel = Source->bCommentBubbleVisible_InDetailsPanel;
		Piece->bColorCommentBubble = Source->bColorCommentBubble;
		Piece->bCommentBubbleVisible = Source->bCommentBubbleVisible;
		Piece->bCommentBubblePinned = Source->bCommentBubblePinned;
		Piece->MoveMode = Source->MoveMode;
		Piece->CommentDepth = Source->CommentDepth;
		Piece->SetBounds(FSlateRect(
			static_cast<float>(Split.Bounds.Min.X),
			static_cast<float>(Split.Bounds.Min.Y),
			static_cast<float>(Split.Bounds.Max.X),
			static_cast<float>(Split.Bounds.Max.Y)
		));
		for (UEdGraphNode* Member : Split.Members)
		{
			Piece->AddNodeUnderComment(Member);
		}
		if (GraphPackage != nullptr)
		{
			FMetaData& MetaData = GraphPackage->GetMetaData();
			MetaData.SetValue(Piece, CommentSplitOfMetadataKey, *Source->NodeGuid.ToString(EGuidFormats::Digits));
		}
	}
	Result.CreatedCommentCount = CommentSplits.Num();

	FRerouteResult RerouteResult;
	if (bRouteWires)
	{
		RerouteResult = FK2RerouteRouter::ApplyPlan(Graph, ReroutePlan);
		Result.RoutedWireCount = RerouteResult.RoutedWires;
		Result.CreatedKnotCount = RerouteResult.CreatedKnots;
		Result.SkippedRerouteWireCount = SafetySkippedRerouteWireCount + RerouteResult.SkippedWires;
		Result.Diagnostics.Append(RerouteResult.Diagnostics);
	}

	if (RerouteResult.HasFatalError() && bOwnsOutermostTransaction && Transaction->IsOutstanding())
	{
		// H3 (Docs/FORMATTING_STYLES.md): apply the recorded transaction in reverse and drop it, so
		// the pre-format graph is back before this command returns and no Redo entry remains.
		Transaction.Reset();
		const bool bRolledBack = GEditor->Trans != nullptr && GEditor->Trans->Undo(false);
		if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
		Graph.NotifyGraphChanged();
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.RoutedWireCount = 0;
		Result.CreatedKnotCount = 0;
		Result.CreatedCommentCount = 0;
		Result.Message =
			bRolledBack
				? TEXT("A reroute boundary failed and its original direct link could not be restored; the whole format was rolled back.")
				: TEXT(
					  "A reroute boundary failed and its original direct link could not be restored, and automatic "
					  "rollback failed. "
					  "Use Undo now."
				  );
		return Result;
	}

	Result.MovedNodeCount = NodeChanges.Num();
	Result.ResizedCommentCount = CommentChanges.Num();
	if (!Result.WasModified() && !RerouteResult.HasFatalError())
	{
		Transaction->Cancel();
		if (GraphPackage != nullptr && !bPackageWasDirty) { GraphPackage->SetDirtyFlag(false); }
		Result.Status = EK2FormatStatus::NoChanges;
		Result.bSafetyRejected = bPrimaryLayoutRejected;
		if (bPrimaryLayoutRejected)
		{
			Result.Message = TEXT("No safe formatting improvement was available; the authored graph was unchanged.");
		}
		else
		{
			Result.Message = bRouteWires ? TEXT("The graph is already formatted and no wires required safe rerouting.")
										 : TEXT("The graph is already formatted.");
		}
		if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
		return Result;
	}

	for (const FCommentRecord& Record : CommentRecords)
	{
		UPackage* const CommentPackage = Record.Comment->GetOutermost();
		if (CommentPackage == nullptr) { continue; }
		// Retired stored non-member sets (written before 2026-11-29) no longer apply.
		FMetaData& MetaData = CommentPackage->GetMetaData();
		if (MetaData.HasValue(Record.Comment, CommentNonMembersMetadataKey))
		{
			MetaData.RemoveValue(Record.Comment, CommentNonMembersMetadataKey);
		}
	}

	if (UBlueprint* Blueprint = FBlueprintEditorUtils::FindBlueprintForGraph(&Graph))
	{
		FBlueprintEditorUtils::MarkBlueprintAsModified(Blueprint);
	}
	else
	{
		Graph.MarkPackageDirty();
	}
	Graph.NotifyGraphChanged();
	if (GraphEditor != nullptr) { RestoreSelection(*GraphEditor, OriginalSelection); }
	if (RerouteResult.HasFatalError())
	{
		// Reached only when the transaction system did not record this format (nested routed formats
		// are refused before editing), so there is nothing to roll back automatically.
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"A reroute boundary failed and its original direct link could not be restored, and no transaction "
			"was recorded to roll back. Check the graph and use Undo if available."
		);
		return Result;
	}

	Result.Status = EK2FormatStatus::Formatted;
	Result.Message = FString::Printf(
		TEXT("Formatted %d node(s), resized %d comment(s), and created %d reroute node(s)."),
		Result.MovedNodeCount,
		Result.ResizedCommentCount,
		Result.CreatedKnotCount
	);
	return Result;
}
} // namespace GraphFormatter::K2

#undef LOCTEXT_NAMESPACE
