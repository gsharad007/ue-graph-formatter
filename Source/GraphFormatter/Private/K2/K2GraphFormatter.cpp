/*---------------------------------------------------------------------------------------------
 * Copyright (c) GraphFormatter contributors. All rights reserved.
 * Licensed under the MIT License. See License in the project root for license information.
 *--------------------------------------------------------------------------------------------*/

#include "K2/K2GraphFormatter.h"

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
#include "GraphEditor.h"
#include "HAL/IConsoleManager.h"
#include "K2/GraphGeometrySnapshot.h"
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
bool IsFirstLinkedExecutionPin(const UEdGraphPin& Pin)
{
	if (!IsExecutionPin(Pin) || Pin.LinkedTo.IsEmpty()) { return false; }
	const UEdGraphNode* Node = Pin.GetOwningNodeUnchecked();
	if (Node == nullptr) { return false; }
	for (const UEdGraphPin* Candidate : Node->Pins)
	{
		if (Candidate == nullptr || Candidate->Direction != Pin.Direction || !IsExecutionPin(*Candidate)
			|| Candidate->LinkedTo.IsEmpty())
		{
			continue;
		}
		return Candidate == &Pin;
	}
	return false;
}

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

	for (int32 FirstIndex = 0; FirstIndex < WirePaths.Num(); ++FirstIndex)
	{
		const FMeasuredWirePath& First = WirePaths[FirstIndex];
		for (int32 SecondIndex = FirstIndex + 1; SecondIndex < WirePaths.Num(); ++SecondIndex)
		{
			const FMeasuredWirePath& Second = WirePaths[SecondIndex];
			if (First.Key == Second.Key) { continue; }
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

[[nodiscard]]
bool IsOriginalCommentMember(
	const UEdGraph& Graph, const FGraphGeometrySnapshot& Geometry, const UEdGraphNode_Comment& Comment, const UEdGraphNode& Candidate
)
{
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
	return PreviousOutput != nullptr && PreviousOutput->LinkedTo.Num() == 1 && Edge.InputPin->LinkedTo.Num() == 1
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
{ return FormatInternal(&GraphEditor, Graph, Geometry, Scope, bRouteWires, Settings); }

FK2FormatResult FK2GraphFormatter::Format(
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const bool bRouteWires,
	const UFormatterSettings& Settings
)
{ return FormatInternal(nullptr, Graph, Geometry, Scope, bRouteWires, Settings); }

FK2FormatResult FK2GraphFormatter::FormatInternal(
	SGraphEditor* GraphEditor,
	UEdGraph& Graph,
	const FGraphGeometrySnapshot& Geometry,
	const TSet<UEdGraphNode*>& Scope,
	const bool bRouteWires,
	const UFormatterSettings& Settings
)
{
	FK2FormatResult Result;
	const FGraphFormattingStyle Style = FGraphFormattingStyle::LoadForGraph(Settings, Graph);
	Result.Diagnostics.Append(Style.Diagnostics);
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
		for (const UEdGraphPin* Pin : AdapterNode.Node->Pins)
		{
			bHasExecutionPin |= Pin != nullptr && IsExecutionPin(*Pin);
		}
		// UK2Node_Knot reports itself pure even after wildcard propagation turns it into an exec reroute.
		// Treating that case as a pure provider makes the layout core reject a graph it routed itself.
		LayoutNode.bIsPure = K2Node->IsNodePure() && !bHasExecutionPin;
		const bool bMayRootSubsection = !AdapterNode.Node->Pins.ContainsByPredicate(
			[](const UEdGraphPin* Pin)
			{
				return Pin != nullptr && Pin->Direction == EGPD_Input && IsExecutionPin(*Pin) && !Pin->LinkedTo.IsEmpty();
			}
		);
		if (Style.bLifecycleSubsectionOrder && bMayRootSubsection)
		{
			const FEntryIdentity Entry = ClassifyEntry(*K2Node, Graph);
			LayoutNode.SubsectionPriority = Style.ResolveEntryPriority(Entry.Kind, Entry.Name);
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
			PinRecord.bPreferredExecutionPort = IsFirstLinkedExecutionPin(*Pin);
			PinRecords.Add(Pin, PinRecord);

			K2Layout::FPortSnapshot& LayoutPort = LayoutNode.Ports.AddDefaulted_GetRef();
			LayoutPort.Key = K2Layout::FPortKey(PinRecord.Key);
			LayoutPort.Direction = bInput ? K2Layout::EPortDirection::Input : K2Layout::EPortDirection::Output;
			LayoutPort.Kind = bExecution ? K2Layout::EPortKind::Execution : K2Layout::EPortKind::Data;
			LayoutPort.Offset = PinRecord.Offset;
			LayoutPort.SemanticOrder = PinRecord.SemanticOrder;
			LayoutPort.bPreferredExecutionPort = PinRecord.bPreferredExecutionPort;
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

	for (const FAdapterEdgeRecord& Edge : EdgeRecords)
	{
		const UEdGraphNode* OutputNode = Edge.OutputPin->GetOwningNodeUnchecked();
		const UEdGraphNode* InputNode = Edge.InputPin->GetOwningNodeUnchecked();
		const FAdapterNodeRecord& OutputAdapterNode = NodeRecords[*NodeRecordIndices.Find(OutputNode)];
		const FAdapterNodeRecord& InputAdapterNode = NodeRecords[*NodeRecordIndices.Find(InputNode)];
		const FAdapterPinRecord& OutputPinRecord = *PinRecords.Find(Edge.OutputPin);
		const FAdapterPinRecord& InputPinRecord = *PinRecords.Find(Edge.InputPin);

		if (Edge.bExecution)
		{
			K2Layout::FExecutionEdgeSnapshot& LayoutEdge = LayoutSnapshot.ExecutionEdges.AddDefaulted_GetRef();
			LayoutEdge.Key = K2Layout::FEdgeKey(Edge.Key);
			LayoutEdge.Source.Node = K2Layout::FNodeKey(OutputAdapterNode.Key);
			LayoutEdge.Source.Port = K2Layout::FPortKey(OutputPinRecord.Key);
			LayoutEdge.Target.Node = K2Layout::FNodeKey(InputAdapterNode.Key);
			LayoutEdge.Target.Port = K2Layout::FPortKey(InputPinRecord.Key);
			LayoutEdge.BranchOrder = Edge.BranchOrder;
			LayoutEdge.bPreferredAlignment = Edge.bPreferredAlignment;
		}
		else
		{
			K2Layout::FDataEdgeSnapshot& LayoutEdge = LayoutSnapshot.DataEdges.AddDefaulted_GetRef();
			LayoutEdge.Key = K2Layout::FEdgeKey(Edge.Key);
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
			Record.bPreferredExecutionPort = IsFirstLinkedExecutionPin(*Pin);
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
	if (LayoutPlan.HasErrors() || LayoutPlan.Nodes.Num() != NodeRecords.Num())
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
	const bool bAnchorAtGraphOrigin = Style.bDocumentOrigin && bFormatsWholeGraph;
	const FVector2D AnchorOffset = bPreserveHumanLayout || bAnchorAtGraphOrigin
									 ? FVector2D::ZeroVector
									 : CanonicalAuthoredAnchor - CanonicalPlannedAnchor;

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
		// User-authored reroutes are routing controls, not semantic providers. Preserve their selected
		// horizontal channel in both layout modes; after semantic columns settle, a separate
		// deterministic pass aligns only their X coordinate to the relevant input/output pin column.
		// Validated formatter-generated knots were excluded from NodeRecords and remain free to follow
		// their owned logical route.
		PlannedNode.bPreserveAuthoredRerouteChannel = Node->IsA<UK2Node_Knot>();
		PlannedNode.Position = PlannedNode.bPreserveAuthoredRerouteChannel ? AdapterNode.OriginalPosition
																		   : LayoutNode.Position + AnchorOffset;
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		PlannedNode.Size = AdapterNode.Size;
		PlannedNode.ComponentIndex = LayoutNode.ComponentIndex >= 0 ? LayoutNode.ComponentIndex : 1000000 + PlannedIndex;
		PlannedNode.ExecutionRank = LayoutNode.ExecutionRank;
		PlannedNodeIndices.Add(Node, PlannedIndex);
		// A preserved reroute keeps its absolute authored channel, so it neither enlarges its
		// component's placement box nor follows the component's shift. Otherwise a knot above the
		// component pushes it down once, and the next format, finding the knot lower, moves it back.
		if (PlannedNode.bPreserveAuthoredRerouteChannel) { continue; }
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
				if (ScopeNode != nullptr && IsOriginalCommentMember(Graph, Geometry, *Comment, *ScopeNode))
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
	TMap<int32, double> ComponentVerticalShifts;
	TMap<int32, FBox2D> ResolvedComponentBounds;
	for (const int32 ComponentIndex : ComponentIndices)
	{
		const FBox2D BaseBounds = ComponentBaseBounds.FindChecked(ComponentIndex);
		double VerticalShift = 0.0;
		bool bResolved = false;
		FString FirstBlocker;
		for (int32 Pass = 0; Pass < MaximumObstacleResolutionPasses; ++Pass)
		{
			const FBox2D Candidate = BaseBounds.ShiftBy(FVector2D(0.0, VerticalShift));
			double RequiredShift = VerticalShift;
			bool bIntersects = false;
			for (const FBox2D& NodeBaseBounds : ComponentNodeBaseBounds.FindChecked(ComponentIndex))
			{
				const FBox2D CandidateNode = NodeBaseBounds.ShiftBy(FVector2D(0.0, VerticalShift));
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
				if (HasPositiveAreaIntersection(Candidate, Obstacle))
				{
					bIntersects = true;
					RequiredShift = FMath::Max(RequiredShift, Obstacle.Max.Y + LayoutCellSize - BaseBounds.Min.Y);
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
		ResolvedComponentBounds.Add(ComponentIndex, BaseBounds.ShiftBy(FVector2D(0.0, VerticalShift)));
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
			PlannedNode.Position.Y += ComponentVerticalShifts.FindChecked(PlannedNode.ComponentIndex);
		}
		PlannedNode.Position.X = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.X));
		PlannedNode.Position.Y = static_cast<double>(FMath::RoundToInt(PlannedNode.Position.Y));
		FinalNodePositions.Add(PlannedNode.Node, PlannedNode.Position);
		PlannedNodeSizes.Add(PlannedNode.Node, PlannedNode.Size);
		ExecutionRanks.Add(PlannedNode.Node, PlannedNode.ExecutionRank);
	}
	{
		const TMap<UEdGraphNode*, FVector2D> RerouteAlignments =
			BuildAuthoredRerouteColumnAlignments(NodeRecords, EdgeRecords, PinRecords, FinalNodePositions);
		for (const TPair<UEdGraphNode*, FVector2D>& Alignment : RerouteAlignments)
		{
			FinalNodePositions.FindChecked(Alignment.Key) = Alignment.Value;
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
			RerouteEdge.bReservationOnly = !Scope.Contains(OutputNode) || !Scope.Contains(InputNode)
										|| (!Edge.bExistingGeneratedRoute && IsInputWire(*Edge.OutputPin, *Edge.InputPin));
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

	const auto MakeRerouteSettings = [&Settings, &Style]()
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
		return RerouteSettings;
	};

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
					&& IsOriginalCommentMember(Graph, Geometry, *Comment, *Candidate))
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
					if (AffectedNode != nullptr && IsOriginalCommentMember(Graph, Geometry, *Comment, *AffectedNode))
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
					continue;
				}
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
		Record.VisitState = 2;
		CommentApplicationOrder.Add(CommentIndex);
		return true;
	};
	for (int32 CommentIndex = 0; CommentIndex < CommentRecords.Num(); ++CommentIndex)
	{
		ComputeCommentBounds(CommentIndex);
	}

	TArray<FCommentBoundsChange> CommentChanges;
	for (const int32 CommentIndex : CommentApplicationOrder)
	{
		FCommentRecord& Record = CommentRecords[CommentIndex];
		Record.PlannedBounds.Min.X = FMath::FloorToDouble(Record.PlannedBounds.Min.X / GridSize) * GridSize;
		Record.PlannedBounds.Min.Y = FMath::FloorToDouble(Record.PlannedBounds.Min.Y / GridSize) * GridSize;
		Record.PlannedBounds.Max.X = FMath::CeilToDouble(Record.PlannedBounds.Max.X / GridSize) * GridSize;
		Record.PlannedBounds.Max.Y = FMath::CeilToDouble(Record.PlannedBounds.Max.Y / GridSize) * GridSize;
		const bool bPositionChanged = Record.Comment->NodePosX != FMath::RoundToInt(Record.PlannedBounds.Min.X)
								   || Record.Comment->NodePosY != FMath::RoundToInt(Record.PlannedBounds.Min.Y);
		const bool bSizeChanged = Record.Comment->NodeWidth != FMath::RoundToInt(Record.PlannedBounds.GetSize().X)
							   || Record.Comment->NodeHeight != FMath::RoundToInt(Record.PlannedBounds.GetSize().Y);
		if (bPositionChanged || bSizeChanged) { CommentChanges.Add({ Record.Comment, Record.PlannedBounds }); }
	}

	// A group comment's membership is geometric and Unreal refreshes it from containment. Reject a
	// plan that would silently capture unrelated nodes or manufacture a new non-nested comment
	// overlap. This is evaluated before the transaction, so unsafe comment layouts are atomic no-ops.
	for (const FCommentRecord& Record : CommentRecords)
	{
		TSet<const UEdGraphNode*> OriginalMembers;
		for (UEdGraphNode* Member : Record.Members)
		{
			OriginalMembers.Add(Member);
		}
		for (const TObjectPtr<UEdGraphNode>& GraphNodePointer : Graph.Nodes)
		{
			UEdGraphNode* Candidate = GraphNodePointer.Get();
			if (Candidate == nullptr || Candidate == Record.Comment || OriginalMembers.Contains(Candidate)
				|| ValidatedGeneratedKnots.Contains(Candidate))
			{
				continue;
			}

			FBox2D CandidateBounds = ResolveCurrentNodeBounds(*Candidate, Geometry);
			if (const FVector2D* Position = FinalNodePositions.Find(Candidate))
			{
				if (const FVector2D* Size = PlannedNodeSizes.Find(Candidate))
				{
					CandidateBounds = MakeNodeBox(*Position, *Size);
				}
			}
			if (const UEdGraphNode_Comment* CandidateComment = Cast<UEdGraphNode_Comment>(Candidate))
			{
				if (const int32* CandidateIndex = CommentRecordIndices.Find(CandidateComment))
				{
					CandidateBounds = CommentRecords[*CandidateIndex].PlannedBounds;
				}
			}

			const FBox2D OriginalCandidateBounds = ResolveCurrentNodeBounds(*Candidate, Geometry);
			const bool bNewCapture = StrictlyContains(Record.PlannedBounds, CandidateBounds)
								  && !StrictlyContains(Record.OriginalBounds, OriginalCandidateBounds);
			if (bNewCapture)
			{
				Result.Status = EK2FormatStatus::LayoutFailed;
				Result.Message = FString::Printf(
					TEXT("Formatting '%s' would capture unrelated node '%s'; no graph state was changed."),
					*Record.Comment->GetName(),
					*Candidate->GetName()
				);
				return Result;
			}

			const UEdGraphNode_Comment* OtherComment = Cast<UEdGraphNode_Comment>(Candidate);
			if (OtherComment == nullptr) { continue; }
			const bool bPlannedNested = StrictlyContains(Record.PlannedBounds, CandidateBounds)
									 || StrictlyContains(CandidateBounds, Record.PlannedBounds);
			const bool bOriginallyOverlapped = Record.OriginalBounds.Intersect(OriginalCandidateBounds);
			if (Record.PlannedBounds.Intersect(CandidateBounds) && !bPlannedNested && !bOriginallyOverlapped)
			{
				Result.Status = EK2FormatStatus::LayoutFailed;
				Result.Message = FString::Printf(
					TEXT("Formatting '%s' would create an ambiguous overlap with comment '%s'; no graph state was changed."),
					*Record.Comment->GetName(),
					*OtherComment->GetName()
				);
				return Result;
			}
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
		ReroutePlan = FK2RerouteRouter::Plan(RerouteEdges, RerouteObstacles, Scope, MakeRerouteSettings(), GridSize);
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
		// Nested inside a caller's transaction (or no transaction system): rolling back here would
		// revert the caller's work too, so the caller's single Undo remains the recovery path.
		Result.Status = EK2FormatStatus::LayoutFailed;
		Result.Message = TEXT(
			"A reroute boundary failed and its original direct link could not be restored. "
			"The format ran inside another transaction and was not rolled back; undo it immediately."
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
